#include "ld.h"
#include <errno.h>
#include <fcntl.h>
#include <glib-unix.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

typedef struct Server Server;
typedef struct {
  Server *server;
  JsonNode *id, *args;
  char *name, *key;
  gboolean modern;
  gint cancelled;
  GCancellable *cancellable;
} Job;
struct Server {
  GMainLoop *loop;
  GByteArray *input, *output;
  GQueue jobs;
  Job *active;
  guint stdout_source, stdin_source;
  gboolean initialized, ready, stopping;
};
static const char *instructions =
    "SideSketch is a local editable canvas. First list_canvases or "
    "create_canvas for a new drawing, or open_canvas with an absolute path "
    "to resume a saved drawing, then inspect_canvas. "
    "Copy the returned canvas reference into calls; revision conflicts require "
    "a fresh inspection. "
    "Use compose_html for saved native-2 HTML/CSS pages (existing native-1 "
    "pages retain their profile), inspect_html to read source, and detach_html "
    "to keep shapes without source. Canvas edits pause HTML replacement; "
    "preserve human revisions with native edits unless explicitly resuming. "
    "Use compose for primitives or button/input/card recipes, arrange for "
    "layout, and style for shared styles. "
    "Recipe members share parent=id: target {group:id} to move a whole recipe. "
    "Inspect scoped images and text overflow. "
    "Edits are atomic, one shared undo step, and preserve the human viewport. "
    "Only focus_canvas navigates. "
    "Use start_preview, activate_preview_control, preview_back, and "
    "exit_preview to exercise native Play navigation using preview_revision. "
    "Never blindly retry a disconnected/cancelled write: it may have "
    "committed. "
    "Coordinate units are canvas units; font_size is points. Layout gap "
    "defaults to 16. "
    "Tool results include image content unless include_image=false; "
    "clients/models without vision can use measured facts. "
    "Example compose items: [{id:'submit',kind:'button',label:'Sign "
    "in'},{id:'email',kind:'input',label:'Email'}], layout:{mode:'column'}.";
static void job_free(Job *j) {
  g_object_unref(j->cancellable);
  json_node_free(j->id);
  json_node_free(j->args);
  g_free(j->name);
  g_free(j->key);
  g_free(j);
}
static void shutdown_server(Server *s) {
  if (s->stopping)
    return;
  s->stopping = TRUE;
  while (!g_queue_is_empty(&s->jobs))
    job_free(g_queue_pop_head(&s->jobs));
  if (s->active) {
    g_atomic_int_set(&s->active->cancelled, 1);
    g_cancellable_cancel(s->active->cancellable);
  } else
    g_main_loop_quit(s->loop);
}
static gboolean flush_output(gpointer data) {
  Server *s = data;
  while (s->output->len) {
    ssize_t n = write(STDOUT_FILENO, s->output->data, s->output->len);
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
      return TRUE;
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0) {
      shutdown_server(s);
      return FALSE;
    }
    g_byte_array_remove_range(s->output, 0, n);
  }
  return FALSE;
}
static gboolean output_ready(gint fd, GIOCondition condition, gpointer data) {
  Server *s = data;
  if (condition & (G_IO_HUP | G_IO_ERR)) {
    s->stdout_source = 0;
    shutdown_server(s);
    return G_SOURCE_REMOVE;
  }
  if (!flush_output(s)) {
    s->stdout_source = 0;
    return G_SOURCE_REMOVE;
  }
  return G_SOURCE_CONTINUE;
}
static void emit(Server *s, JsonNode *n) {
  char *text = json_string(n, FALSE);
  gsize length = strlen(text);
  if (length + 1 + s->output->len > 8 * 1024 * 1024) {
    g_printerr("MCP output/backpressure limit exceeded; inspect before "
               "retrying writes\n");
    g_free(text);
    shutdown_server(s);
    return;
  }
  g_byte_array_append(s->output, (guchar *)text, length);
  g_byte_array_append(s->output, (guchar *)"\n", 1);
  g_free(text);
  if (flush_output(s) && !s->stdout_source)
    s->stdout_source = g_unix_fd_add(
        STDOUT_FILENO, G_IO_OUT | G_IO_HUP | G_IO_ERR, output_ready, s);
}
static void respond(Server *s, JsonNode *id, JsonNode *result, int code,
                    const char *message, JsonNode *details) {
  JsonNode *n = json_object_node();
  JsonObject *o = json_node_get_object(n);
  json_object_set_string_member(o, "jsonrpc", "2.0");
  if (id)
    json_object_set_member(o, "id", json_node_copy(id));
  else
    json_object_set_null_member(o, "id");
  if (code) {
    JsonObject *error = json_object_new();
    json_object_set_int_member(error, "code", code);
    json_object_set_string_member(error, "message", message);
    if (details)
      json_object_set_member(error, "data", details);
    json_object_set_object_member(o, "error", error);
  } else
    json_object_set_member(o, "result", result);
  emit(s, n);
  json_node_free(n);
}
static JsonObject *object_member(JsonObject *o, const char *name) {
  if (!o || !json_object_has_member(o, name))
    return NULL;
  JsonNode *n = json_object_get_member(o, name);
  return JSON_NODE_HOLDS_OBJECT(n) ? json_node_get_object(n) : NULL;
}
static const char *safe_string(JsonObject *o, const char *name) {
  if (!o || !json_object_has_member(o, name))
    return "";
  JsonNode *n = json_object_get_member(o, name);
  return JSON_NODE_HOLDS_VALUE(n) &&
                 json_node_get_value_type(n) == G_TYPE_STRING
             ? json_node_get_string(n)
             : "";
}
static JsonNode *server_info(void) {
  JsonNode *n = json_object_node();
  JsonObject *o = json_node_get_object(n);
  json_object_set_string_member(o, "name", "sidesketch");
  json_object_set_string_member(o, "version", LD_VERSION);
  return n;
}
static void capabilities(JsonObject *o) {
  JsonObject *caps = json_object_new();
  json_object_set_object_member(caps, "tools", json_object_new());
  json_object_set_object_member(o, "capabilities", caps);
  json_object_set_string_member(o, "instructions", instructions);
}
static JsonNode *versions(void) {
  JsonNode *n = json_array_node();
  JsonArray *a = json_node_get_array(n);
  json_array_add_string_element(a, "2026-07-28");
  json_array_add_string_element(a, "2025-11-25");
  json_array_add_string_element(a, "2025-06-18");
  return n;
}
static const char *execution_code(const char *message) {
  const char *codes[] = {"BUSY",
                         "CONFLICT",
                         "DRAWING_CHANGED",
                         "EXPANDED_SIZE_LIMIT",
                         "UPGRADE_REQUIRED",
                         "UNSUPPORTED_VERSION",
                         "DISCONNECTED",
                         "FILE_NOT_FOUND",
                         "FILE_ACCESS",
                         "LOAD_FAILED",
                         "LOCKED",
                         "DISPLAY_UNAVAILABLE",
                         "STARTUP_FAILED",
                         "CANCELLED",
                         "TIMEOUT",
                         NULL};
  for (int i = 0; codes[i]; i++)
    if (strstr(message, codes[i]))
      return codes[i];
  return "INVALID";
}
static JsonNode *tool_result(JsonNode *data, GError *error, gboolean modern) {
  JsonNode *n = json_object_node();
  JsonObject *o = json_node_get_object(n);
  if (modern)
    json_object_set_string_member(o, "resultType", "complete");
  json_object_set_boolean_member(o, "isError", error != NULL);
  JsonArray *content = json_array_new();
  JsonNode *structured = json_object_node();
  JsonObject *so = json_node_get_object(structured);
  JsonNode *image = NULL;
  if (error) {
    const char *code = execution_code(error->message);
    gboolean opening_error =
        !strcmp(code, "FILE_NOT_FOUND") || !strcmp(code, "FILE_ACCESS") ||
        !strcmp(code, "LOAD_FAILED") || !strcmp(code, "LOCKED") ||
        !strcmp(code, "DISPLAY_UNAVAILABLE") ||
        !strcmp(code, "STARTUP_FAILED") || !strcmp(code, "TIMEOUT") ||
        !strcmp(code, "CANCELLED") || !strcmp(code, "UNSUPPORTED_VERSION");
    json_object_set_string_member(so, "code", code);
    json_object_set_string_member(so, "message", error->message);
    json_object_set_string_member(
        so, "recovery",
        opening_error
            ? "Check the requested file and connector access. Discover "
              "canvases "
              "before retrying an uncertain open; a window may still appear."
            : "Inspect the current canvas before retrying. Disconnected or "
              "cancelled "
              "writes may have committed; never replay automatically.");
    const char *index = strstr(error->message, "command[");
    unsigned command;
    if (index && sscanf(index, "command[%u]", &command) == 1)
      json_object_set_int_member(so, "command_index", command);
    unsigned long long obs_bytes = 0, lim_bytes = 0;
    unsigned obs_cmds = 0;
    const char *sz = strstr(error->message, "Expanded action is ");
    if (sz && sscanf(sz,
                     "Expanded action is %llu UTF-8 bytes across %u commands, "
                     "exceeding the %llu-byte",
                     &obs_bytes, &obs_cmds, &lim_bytes) == 3) {
      json_object_set_int_member(so, "expanded_bytes", (gint64)obs_bytes);
      json_object_set_int_member(so, "expanded_bytes_limit", (gint64)lim_bytes);
      json_object_set_int_member(so, "command_count", obs_cmds);
      json_object_set_int_member(so, "command_count_limit", 1000);
    }
  } else if (data) {
    if (JSON_NODE_HOLDS_OBJECT(data)) {
      json_node_free(structured);
      structured = json_node_copy(data);
      so = json_node_get_object(structured);
      if (json_object_has_member(so, "image")) {
        image = json_node_copy(json_object_get_member(so, "image"));
        JsonObject *im = json_node_get_object(image);
        json_object_set_int_member(so, "image_revision",
                                   jnum(im, "revision", 0));
        json_object_set_int_member(so, "image_width", jnum(im, "width", 0));
        json_object_set_int_member(so, "image_height", jnum(im, "height", 0));
        if (json_object_has_member(im, "preview_status"))
          json_object_set_string_member(so, "image_preview_status",
                                        jstr(im, "preview_status", ""));
        if (json_object_has_member(im, "base_revision"))
          json_object_set_int_member(so, "image_base_revision",
                                     jnum(im, "base_revision", 0));
        json_object_remove_member(so, "image");
      }
    } else
      json_object_set_member(so, "items", json_node_copy(data));
  }
  char *text = json_string(structured, FALSE);
  JsonObject *text_content = json_object_new();
  json_object_set_string_member(text_content, "type", "text");
  json_object_set_string_member(text_content, "text", text);
  json_array_add_object_element(content, text_content);
  g_free(text);
  json_object_set_member(o, "structuredContent", structured);
  if (image) {
    JsonObject *im = json_node_get_object(image);
    json_object_remove_member(im, "width");
    json_object_remove_member(im, "height");
    json_object_remove_member(im, "revision");
    json_object_set_string_member(im, "type", "image");
    json_array_add_element(content, image);
  }
  json_object_set_array_member(o, "content", content);
  return n;
}
static void start_next(Server *s);
static void worker(GTask *task, gpointer source, gpointer data,
                   GCancellable *cancel) {
  Job *j = data;
  GError *error = NULL;
  JsonNode *result = NULL;
  bridge_client_cancel(j->cancellable);
  if (!g_atomic_int_get(&j->cancelled))
    result = agent_remote(j->name, json_node_get_object(j->args), &error);
  bridge_client_cancel(NULL);
  if (error)
    g_task_return_error(task, error);
  else
    g_task_return_pointer(task, result, (GDestroyNotify)json_node_free);
}
static void worker_done(GObject *source, GAsyncResult *task, gpointer data) {
  Server *s = data;
  Job *j = s->active;
  GError *error = NULL;
  JsonNode *result = g_task_propagate_pointer(G_TASK(task), &error);
  if (!s->stopping && !g_atomic_int_get(&j->cancelled))
    respond(s, j->id, tool_result(result, error, j->modern), 0, NULL, NULL);
  if (result)
    json_node_free(result);
  g_clear_error(&error);
  s->active = NULL;
  job_free(j);
  if (s->stopping)
    g_main_loop_quit(s->loop);
  else
    start_next(s);
}
static void start_next(Server *s) {
  if (s->active || g_queue_is_empty(&s->jobs))
    return;
  s->active = g_queue_pop_head(&s->jobs);
  GTask *task = g_task_new(NULL, NULL, worker_done, s);
  g_task_set_task_data(task, s->active, NULL);
  g_task_run_in_thread(task, worker);
  g_object_unref(task);
}
static void cancel_job(Server *s, JsonNode *id) {
  if (!id)
    return;
  char *key = json_string(id, FALSE);
  if (s->active && !strcmp(s->active->key, key)) {
    g_atomic_int_set(&s->active->cancelled, 1);
    g_cancellable_cancel(s->active->cancellable);
  }
  for (GList *l = s->jobs.head; l;) {
    GList *next = l->next;
    Job *j = l->data;
    if (!strcmp(j->key, key)) {
      g_queue_delete_link(&s->jobs, l);
      job_free(j);
    }
    l = next;
  }
  g_free(key);
}
static void message(Server *s, const char *text, gsize length) {
  GError *error = NULL;
  JsonNode *n = NULL;
  if (strlen(text) == length)
    n = json_parse(text, &error);
  if (!n) {
    respond(s, NULL, NULL, -32700, "Invalid JSON", NULL);
    g_clear_error(&error);
    return;
  }
  if (!JSON_NODE_HOLDS_OBJECT(n)) {
    respond(s, NULL, NULL, -32600, "Expected one JSON-RPC object", NULL);
    json_node_free(n);
    return;
  }
  JsonObject *o = json_node_get_object(n);
  JsonNode *id =
      json_object_has_member(o, "id") ? json_object_get_member(o, "id") : NULL;
  if (strcmp(safe_string(o, "jsonrpc"), "2.0") ||
      (id && (!JSON_NODE_HOLDS_VALUE(id) ||
              (json_node_get_value_type(id) != G_TYPE_STRING &&
               json_node_get_value_type(id) != G_TYPE_INT64 &&
               json_node_get_value_type(id) != G_TYPE_DOUBLE)))) {
    respond(s, NULL, NULL, -32600, "Invalid JSON-RPC envelope or id", NULL);
    json_node_free(n);
    return;
  }
  const char *method = safe_string(o, "method");
  if (!*method) {
    respond(s, id, NULL, -32600, "A string method is required", NULL);
    json_node_free(n);
    return;
  }
  JsonObject *params = object_member(o, "params");
  if (!id) {
    if (!strcmp(method, "notifications/initialized") && s->initialized)
      s->ready = TRUE;
    else if (!strcmp(method, "notifications/cancelled") && params &&
             json_object_has_member(params, "requestId"))
      cancel_job(s, json_object_get_member(params, "requestId"));
    json_node_free(n);
    return;
  }
  JsonObject *meta = object_member(params, "_meta");
  const char *version =
      safe_string(meta, "io.modelcontextprotocol/protocolVersion");
  gboolean modern = *version != 0;
  if (modern && strcmp(version, "2026-07-28")) {
    JsonNode *details = json_object_node();
    JsonObject *d = json_node_get_object(details);
    json_object_set_member(d, "supported", versions());
    json_object_set_string_member(d, "requested", version);
    respond(s, id, NULL, -32022, "Unsupported protocol version", details);
    goto done;
  }
  if (modern &&
      (!object_member(meta, "io.modelcontextprotocol/clientInfo") ||
       !object_member(meta, "io.modelcontextprotocol/clientCapabilities"))) {
    respond(
        s, id, NULL, -32602,
        "Modern requests require clientInfo and clientCapabilities metadata",
        NULL);
    goto done;
  }
  if (!strcmp(method, "server/discover")) {
    if (!modern) {
      respond(s, id, NULL, -32602,
              "server/discover requires per-request protocol metadata", NULL);
      goto done;
    }
    JsonNode *result = json_object_node();
    JsonObject *r = json_node_get_object(result), *m = json_object_new();
    json_object_set_string_member(r, "resultType", "complete");
    json_object_set_member(r, "supportedVersions", versions());
    capabilities(r);
    json_object_set_member(m, "io.modelcontextprotocol/serverInfo",
                           server_info());
    json_object_set_object_member(r, "_meta", m);
    respond(s, id, result, 0, NULL, NULL);
    goto done;
  }
  if (!strcmp(method, "initialize")) {
    if (modern || s->initialized) {
      respond(s, id, NULL, -32600,
              "Already initialized, or modern clients must use server/discover",
              NULL);
      goto done;
    }
    const char *requested = safe_string(params, "protocolVersion");
    if (!*requested || !object_member(params, "capabilities") ||
        !object_member(params, "clientInfo")) {
      respond(
          s, id, NULL, -32602,
          "initialize requires protocolVersion, capabilities and clientInfo",
          NULL);
      goto done;
    }
    JsonNode *result = json_object_node();
    JsonObject *r = json_node_get_object(result);
    json_object_set_string_member(
        r, "protocolVersion",
        !strcmp(requested, "2025-06-18") ? requested : "2025-11-25");
    json_object_set_member(r, "serverInfo", server_info());
    capabilities(r);
    s->initialized = TRUE;
    respond(s, id, result, 0, NULL, NULL);
    goto done;
  }
  if (!strcmp(method, "ping")) {
    respond(s, id, json_object_node(), 0, NULL, NULL);
    goto done;
  }
  if (!modern && !s->ready) {
    respond(s, id, NULL, -32000,
            "Initialize and send notifications/initialized before using tools",
            NULL);
    goto done;
  }
  if (!strcmp(method, "tools/list")) {
    if (params && *safe_string(params, "cursor")) {
      respond(s, id, NULL, -32602, "Unknown tool cursor", NULL);
      goto done;
    }
    JsonNode *result = json_object_node();
    JsonObject *r = json_node_get_object(result);
    if (modern)
      json_object_set_string_member(r, "resultType", "complete");
    json_object_set_member(r, "tools", agent_catalog());
    respond(s, id, result, 0, NULL, NULL);
    goto done;
  }
  if (!strcmp(method, "tools/call")) {
    const char *name = safe_string(params, "name");
    /* MCP permits omitted arguments for tools with no required parameters. */
    if (params && !json_object_has_member(params, "arguments"))
      json_object_set_object_member(params, "arguments", json_object_new());
    JsonObject *args = object_member(params, "arguments");
    if (!args) {
      respond(s, id, NULL, -32602,
              "tools/call requires name and arguments object", NULL);
      goto done;
    }
    if (!agent_validate(name, args, &error)) {
      if (g_str_has_prefix(error->message, "Unknown tool:"))
        respond(s, id, NULL, -32602, error->message, NULL);
      else
        respond(s, id, tool_result(NULL, error, modern), 0, NULL, NULL);
      g_clear_error(&error);
      goto done;
    }
    if (s->jobs.length + (s->active ? 1 : 0) >= 16) {
      respond(s, id, NULL, -32000, "At most 16 pending tool calls", NULL);
      goto done;
    }
    char *key = json_string(id, FALSE);
    gboolean duplicate = s->active && !strcmp(key, s->active->key);
    for (GList *l = s->jobs.head; l; l = l->next)
      if (!strcmp(key, ((Job *)l->data)->key))
        duplicate = TRUE;
    if (duplicate) {
      g_free(key);
      respond(s, id, NULL, -32600, "Duplicate in-flight request id", NULL);
      goto done;
    }
    Job *j = g_new0(Job, 1);
    j->server = s;
    j->id = json_node_copy(id);
    j->name = g_strdup(name);
    j->key = key;
    j->modern = modern;
    j->cancellable = g_cancellable_new();
    j->args = json_node_copy(json_object_get_member(params, "arguments"));
    g_queue_push_tail(&s->jobs, j);
    start_next(s);
    goto done;
  }
  respond(s, id, NULL, -32601, "Unknown MCP method", NULL);
done:
  json_node_free(n);
}
static gboolean input_ready(gint fd, GIOCondition condition, gpointer data) {
  Server *s = data;
  guchar buffer[8192];
  for (;;) {
    ssize_t count = read(fd, buffer, sizeof buffer);
    if (count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
      break;
    if (count < 0 && errno == EINTR)
      continue;
    if (count <= 0) {
      s->stdin_source = 0;
      shutdown_server(s);
      return G_SOURCE_REMOVE;
    }
    for (ssize_t i = 0; i < count; i++) {
      if (buffer[i] == '\n') {
        char *text = g_strndup((char *)s->input->data, s->input->len);
        message(s, text, s->input->len);
        g_free(text);
        g_byte_array_set_size(s->input, 0);
        if (s->stopping) {
          s->stdin_source = 0;
          return G_SOURCE_REMOVE;
        }
      } else {
        g_byte_array_append(s->input, buffer + i, 1);
        if (s->input->len > LD_MAX_REQUEST) {
          respond(s, NULL, NULL, -32600, "MCP request exceeds 256 KiB", NULL);
          s->stdin_source = 0;
          shutdown_server(s);
          return G_SOURCE_REMOVE;
        }
      }
    }
  }
  return G_SOURCE_CONTINUE;
}
static gboolean stop(gpointer data) {
  shutdown_server(data);
  return G_SOURCE_CONTINUE;
}
int mcp_run(void) {
  signal(SIGPIPE, SIG_IGN);
  Server s = {0};
  s.loop = g_main_loop_new(NULL, FALSE);
  s.input = g_byte_array_new();
  s.output = g_byte_array_new();
  g_queue_init(&s.jobs);
  int in_flags = fcntl(STDIN_FILENO, F_GETFL),
      out_flags = fcntl(STDOUT_FILENO, F_GETFL);
  if (in_flags < 0 || out_flags < 0 ||
      fcntl(STDIN_FILENO, F_SETFL, in_flags | O_NONBLOCK) < 0 ||
      fcntl(STDOUT_FILENO, F_SETFL, out_flags | O_NONBLOCK) < 0) {
    g_printerr("MCP requires usable stdin/stdout streams\n");
    return 1;
  }
  s.stdin_source = g_unix_fd_add(STDIN_FILENO, G_IO_IN | G_IO_HUP | G_IO_ERR,
                                 input_ready, &s);
  guint term = g_unix_signal_add(SIGTERM, stop, &s),
        interrupt = g_unix_signal_add(SIGINT, stop, &s);
  g_main_loop_run(s.loop);
  if (s.stdin_source)
    g_source_remove(s.stdin_source);
  if (s.stdout_source)
    g_source_remove(s.stdout_source);
  g_source_remove(term);
  g_source_remove(interrupt);
  while (!g_queue_is_empty(&s.jobs))
    job_free(g_queue_pop_head(&s.jobs));
  /* Pending worker completion belongs to the process, never to the GUI. */
  if (s.active)
    g_atomic_int_set(&s.active->cancelled, 1);
  g_byte_array_unref(s.input);
  g_byte_array_unref(s.output);
  g_main_loop_unref(s.loop);
  fcntl(STDIN_FILENO, F_SETFL, in_flags);
  fcntl(STDOUT_FILENO, F_SETFL, out_flags);
  return 0;
}
