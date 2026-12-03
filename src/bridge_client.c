#include "ld.h"
#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

/* The command client only initializes GLib/GIO, never GTK or a window. */
typedef struct {
  GSocketConnection *conn;
  GByteArray *pending;
  gint64 deadline;
} Link;
typedef struct {
  GCancellable *cancel; /* borrowed for this worker call */
  gint64 deadline;
} ClientContext;
static GPrivate client_context = G_PRIVATE_INIT(g_free);
static ClientContext *context(void) {
  ClientContext *c = g_private_get(&client_context);
  if (!c) {
    c = g_new0(ClientContext, 1);
    g_private_set(&client_context, c);
  }
  return c;
}
void bridge_client_cancel(GCancellable *cancel) { context()->cancel = cancel; }
static gint64 deadline_enter(void) {
  gint64 previous = context()->deadline;
  if (!previous)
    context()->deadline = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
  return previous;
}
static gboolean cancelled(void) {
  return context()->cancel && g_cancellable_is_cancelled(context()->cancel);
}
static gboolean deadline_done(void) {
  return context()->deadline && g_get_monotonic_time() >= context()->deadline;
}
static void link_close(Link *l) {
  g_clear_pointer(&l->pending, g_byte_array_unref);
  if (l->conn) {
    g_io_stream_close(G_IO_STREAM(l->conn), NULL, NULL);
    g_object_unref(l->conn);
  }
  memset(l, 0, sizeof *l);
}
static gboolean link_wait(Link *l, GIOCondition condition, GError **error) {
  gint64 remaining = l->deadline ? l->deadline - g_get_monotonic_time() : -1;
  if (l->deadline && remaining <= 0) {
    g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT,
                        "TIMEOUT: Canvas request deadline exceeded");
    return FALSE;
  }
  GError *local = NULL;
  gboolean ready = g_socket_condition_timed_wait(
      g_socket_connection_get_socket(l->conn), condition, remaining,
      context()->cancel, &local);
  if (local) {
    if (g_error_matches(local, G_IO_ERROR, G_IO_ERROR_TIMED_OUT))
      g_prefix_error(&local, "TIMEOUT: Canvas request deadline exceeded: ");
    g_propagate_error(error, local);
  }
  return ready;
}
static gboolean link_open(Link *l, const char *path, GError **error) {
  l->deadline = context()->deadline
                    ? context()->deadline
                    : g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
  GSocket *socket = g_socket_new(G_SOCKET_FAMILY_UNIX, G_SOCKET_TYPE_STREAM,
                                 G_SOCKET_PROTOCOL_DEFAULT, error);
  if (!socket)
    return FALSE;
  g_socket_set_blocking(socket, FALSE);
  l->conn = g_socket_connection_factory_create_connection(socket);
  l->pending = g_byte_array_new();
  GSocketAddress *address = g_unix_socket_address_new(path);
  GError *local = NULL;
  gboolean ok = g_socket_connect(socket, address, context()->cancel, &local);
  if (!ok && (g_error_matches(local, G_IO_ERROR, G_IO_ERROR_PENDING) ||
              g_error_matches(local, G_IO_ERROR, G_IO_ERROR_WOULD_BLOCK))) {
    g_clear_error(&local);
    ok = link_wait(l, G_IO_OUT, &local) &&
         g_socket_check_connect_result(socket, &local);
  }
  if (local)
    g_propagate_error(error, local);
  g_object_unref(address);
  g_object_unref(socket);
  return ok;
}
static char *link_read_line(Link *l, GError **error) {
  GSocket *socket = g_socket_connection_get_socket(l->conn);
  for (;;) {
    guint8 *newline = l->pending->len
                          ? memchr(l->pending->data, '\n', l->pending->len)
                          : NULL;
    if (newline) {
      gsize length = newline - l->pending->data;
      if (memchr(l->pending->data, 0, length) ||
          !g_utf8_validate((char *)l->pending->data, length, NULL)) {
        fail(error, "Invalid UTF-8 canvas response");
        return NULL;
      }
      char *line;
      if (length + 1 == l->pending->len) {
        l->pending->data[length] = 0;
        line = (char *)g_byte_array_steal(l->pending, NULL);
      } else {
        line = g_strndup((char *)l->pending->data, length);
        g_byte_array_remove_range(l->pending, 0, length + 1);
      }
      return line;
    }
    if (!link_wait(l, G_IO_IN, error))
      return NULL;
    char buffer[16384];
    GError *local = NULL;
    gssize count = g_socket_receive(socket, buffer, sizeof buffer,
                                    context()->cancel, &local);
    if (count < 0 &&
        g_error_matches(local, G_IO_ERROR, G_IO_ERROR_WOULD_BLOCK)) {
      g_clear_error(&local);
      continue;
    }
    if (count < 0) {
      g_propagate_error(error, local);
      return NULL;
    }
    if (!count) {
      if (l->deadline)
        fail(error, "Disconnected: last edit may have committed; inspect "
                    "before retrying");
      return NULL;
    }
    if (l->pending->len + count > 64u * 1024 * 1024) {
      fail(error, "Canvas response exceeds the bounded transport buffer");
      return NULL;
    }
    g_byte_array_append(l->pending, (guint8 *)buffer, count);
  }
}
static char *request_text(Link *l, JsonNode *n, GError **error) {
  if (context()->deadline)
    l->deadline = context()->deadline;
  else
    l->deadline = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
  char *json = json_string(n, FALSE);
  gsize length = strlen(json);
  if (length > LD_MAX_REQUEST) {
    g_free(json);
    fail(error, "Request exceeds 256 KiB");
    return NULL;
  }
  char *line = g_strconcat(json, "\n", NULL);
  g_free(json);
  gsize sent = 0;
  gboolean ok = TRUE;
  while (sent < length + 1) {
    if (!link_wait(l, G_IO_OUT, error)) {
      ok = FALSE;
      break;
    }
    GError *local = NULL;
    gssize count =
        g_socket_send(g_socket_connection_get_socket(l->conn), line + sent,
                      length + 1 - sent, context()->cancel, &local);
    if (count < 0 &&
        g_error_matches(local, G_IO_ERROR, G_IO_ERROR_WOULD_BLOCK)) {
      g_clear_error(&local);
      continue;
    }
    if (count <= 0) {
      if (local)
        g_propagate_error(error, local);
      else
        fail(error, "Disconnected while sending a canvas request");
      ok = FALSE;
      break;
    }
    sent += count;
  }
  g_free(line);
  return ok ? link_read_line(l, error) : NULL;
}
static JsonNode *request(Link *l, JsonNode *n, GError **error) {
  char *line = request_text(l, n, error);
  if (!line)
    return NULL;
  JsonNode *out = json_parse(line, error);
  g_free(line);
  if (out && !JSON_NODE_HOLDS_OBJECT(out)) {
    json_node_free(out);
    out = NULL;
    fail(error, "Invalid bridge response");
  }
  return out;
}
static JsonNode *req(const char *method, const char *actor) {
  JsonNode *n = json_object_node();
  JsonObject *o = json_node_get_object(n);
  json_object_set_string_member(o, "id", "cli");
  json_object_set_string_member(o, "method", method);
  json_object_set_string_member(o, "actor", actor);
  return n;
}
static void print_json(JsonNode *n) {
  char *s = json_string(n, FALSE);
  puts(s);
  fflush(stdout);
  g_free(s);
}
/* The server emits literal protocol keys. After full JSON validation, locate
 * its top-level result without constructing a document-sized DOM just to
 * remove the response envelope for `bridge state`. Strings may contain escaped
 * quotes, delimiters, and the word "result" at any nesting depth. */
static const char *wire_string_end(const char *p) {
  for (p++; *p; p++) {
    if (*p == '\\' && p[1])
      p++;
    else if (*p == '"')
      return p + 1;
  }
  return p;
}
static const char *wire_value_end(const char *p) {
  int depth = 0;
  while (*p) {
    if (*p == '"') {
      p = wire_string_end(p);
      continue;
    }
    if ((*p == ',' || *p == '}' || *p == ']') && !depth)
      break;
    if (*p == '{' || *p == '[')
      depth++;
    else if (*p == '}' || *p == ']')
      depth--;
    p++;
  }
  return p;
}
static gboolean print_wire_result(const char *p) {
  int depth = 0;
  while (*p) {
    if (*p == '"') {
      const char *end = wire_string_end(p), *value = end;
      while (g_ascii_isspace(*value))
        value++;
      if (depth == 1 && end - p == 8 && !memcmp(p, "\"result\"", 8) &&
          *value == ':') {
        do {
          value++;
        } while (g_ascii_isspace(*value));
        fwrite(value, 1, wire_value_end(value) - value, stdout);
        putchar('\n');
        fflush(stdout);
        return TRUE;
      }
      p = end;
      continue;
    }
    if (*p == '{' || *p == '[')
      depth++;
    else if (*p == '}' || *p == ']')
      depth--;
    p++;
  }
  return FALSE;
}

static const char *methods =
    "list state watch find apply validate undo redo save export render history "
    "viewport highlight capabilities";
static void bridge_help(const char *action) {
  g_print(
      "SideSketch bridge %s\nMethods: %s\n"
      "Agent helpers: tools (offline schemas), agent TOOL < JSON; "
      "inspect/compose/arrange/style < JSON\n"
      "Session: --session UUID|PREFIX|NAME --actor NAME\n"
      "Reads: --compact|--summary --offset N --limit N --facts --diff\n"
      "Pinned reads: --document ID --generation N --revision N\n"
      "Find: [TEXT] --label TEXT --id ID --type TYPE --color HEX "
      "--since-revision N\n"
      "Edits: JSON object/array input (JSONL and multiline supported), "
      "--dry-run --quiet --delay MS --reveal\n"
      "Export/render: --output FILE --format svg|png|text --background "
      "canvas|transparent|HEX\n"
      "  --theme dark|light --scale 1|2 --selection --viewport --region X Y W "
      "H\n"
      "  --title TEXT --legend TEXT --frame --columns N --ascii --fenced "
      "--wrapper NAME\n"
      "Viewport: --id ID | --fit | --x X --y Y --zoom Z\n"
      "Highlight: --id ID (omit ID to clear); history: --diff\n"
      "Limits: 256 KiB/request, 1000 commands/batch, %u objects, 32 "
      "MiB/document,\n"
      "  100 undo steps / 8 MiB; preview 1 megapixel, images 24 megapixels.\n",
      action, methods, (guint)LD_MAX_OBJECTS);
}
/* Read one complete object/array, without retaining a complete input stream. */
static JsonNode *read_command(GError **error) {
  GString *s = g_string_new(NULL);
  int depth = 0, ch;
  gboolean quoted = FALSE, escape = FALSE;
  while ((ch = fgetc(stdin)) != EOF) {
    if (!s->len && g_ascii_isspace(ch))
      continue;
    g_string_append_c(s, ch);
    if (s->len > LD_MAX_REQUEST) {
      fail(error, "Command exceeds 256 KiB");
      break;
    }
    if (s->len == 1 && ch != '{' && ch != '[') {
      fail(error, "Command must be object or array");
      break;
    }
    if (quoted) {
      if (escape)
        escape = FALSE;
      else if (ch == '\\')
        escape = TRUE;
      else if (ch == '"')
        quoted = FALSE;
    } else if (ch == '"')
      quoted = TRUE;
    else if (ch == '{' || ch == '[')
      depth++;
    else if (ch == '}' || ch == ']')
      depth--;
    if (!depth && !quoted) {
      JsonNode *n = json_parse(s->str, error);
      g_string_free(s, TRUE);
      return n;
    }
  }
  if (s->len && (!error || !*error))
    fail(error, "Incomplete JSON command");
  g_string_free(s, TRUE);
  return NULL;
}
static gboolean cli_number(JsonObject *o, const char *key, const char *value) {
  char *end = NULL;
  double n = g_ascii_strtod(value, &end);
  if (!*value || *end || !isfinite(n))
    return FALSE;
  json_object_set_double_member(o, key, n);
  return TRUE;
}
static JsonNode *cli_message(const char *method, const char *actor,
                             JsonObject *options, JsonNode *state) {
  JsonNode *n = req(method, actor);
  JsonObject *o = json_node_get_object(n);
  GList *keys = json_object_get_members(options);
  for (GList *k = keys; k; k = k->next)
    json_object_set_member(
        o, k->data, json_node_copy(json_object_get_member(options, k->data)));
  g_list_free(keys);
  if (state) {
    JsonObject *st = json_node_get_object(state);
    json_object_set_string_member(
        o, "document", jstr(options, "document", jstr(st, "id", "")));
    json_object_set_int_member(
        o, "generation",
        jnum(options, "generation", jnum(st, "generation", 0)));
  }
  return n;
}
static JsonNode *cli_request(Link *l, const char *method, const char *actor,
                             JsonObject *options, JsonNode *state,
                             GError **error) {
  JsonNode *n = cli_message(method, actor, options, state);
  JsonNode *r = request(l, n, error);
  json_node_free(n);
  return r;
}
/* Preserve the complete wire response for stdout without retaining a second
 * document-sized JSON tree. The CLI only needs status, pinning and revisions.
 */
static JsonNode *cli_response(Link *l, const char *method, const char *actor,
                              JsonObject *options, JsonNode *state,
                              GHashTable *revisions, char **wire,
                              GError **error) {
  JsonNode *n = cli_message(method, actor, options, state);
  *wire = request_text(l, n, error);
  json_node_free(n);
  if (!*wire)
    return NULL;
  JsonNode *r = json_parse_metadata(*wire, revisions, error);
  if (r && !JSON_NODE_HOLDS_OBJECT(r)) {
    json_node_free(r);
    r = NULL;
    fail(error, "Invalid bridge response");
  }
  return r;
}
static void cache_revisions(GHashTable *cache, JsonObject *o, const char *key) {
  if (!json_object_has_member(o, key))
    return;
  JsonArray *array = json_object_get_array_member(o, key);
  for (guint i = 0; i < json_array_get_length(array); i++) {
    JsonObject *object = json_array_get_object_element(array, i);
    guint64 *value = g_new(guint64, 1);
    *value = jnum(object, "revision", 0);
    g_hash_table_replace(cache, g_strdup(jstr(object, "id", "")), value);
  }
}
int bridge_cli(int argc, char **argv) {
  const char *helper = argc ? argv[0] : "";
  if (!strcmp(helper, "tools")) {
    if (argc > 1) {
      g_print("sidesketch bridge tools — offline tool schemas\n");
      return !strcmp(argv[1], "--help") ? 0 : 2;
    }
    JsonNode *catalog = agent_catalog();
    print_json(catalog);
    json_node_free(catalog);
    return 0;
  }
  if (!strcmp(helper, "agent")) {
    if (argc != 2 || !strcmp(argv[1], "--help")) {
      g_print("sidesketch bridge agent TOOL < arguments.json; discover with "
              "bridge tools\n");
      return argc == 2 ? 0 : 2;
    }
    GError *e = NULL;
    JsonNode *input = read_command(&e), *result = NULL;
    if (input && JSON_NODE_HOLDS_OBJECT(input))
      result = agent_remote(argv[1], json_node_get_object(input), &e);
    else if (!e)
      fail(&e, "Tool requires one JSON arguments object");
    if (result) {
      print_json(result);
      json_node_free(result);
    } else
      g_printerr("%s\n", e ? e->message : "Invalid request");
    if (input)
      json_node_free(input);
    g_clear_error(&e);
    return result ? 0 : 1;
  }

  if (!strcmp(helper, "inspect") || !strcmp(helper, "compose") ||
      !strcmp(helper, "arrange") || !strcmp(helper, "style") ||
      !strcmp(helper, "compose-html") || !strcmp(helper, "inspect-html") ||
      !strcmp(helper, "detach-html")) {
    if (argc > 1) {
      g_print("sidesketch bridge %s < arguments.json (same arguments as the "
              "MCP tool; canvas reference required)\n",
              helper);
      return !strcmp(argv[1], "--help") ? 0 : 2;
    }
    GError *e = NULL;
    JsonNode *input = read_command(&e), *result = NULL;
    if (input && JSON_NODE_HOLDS_OBJECT(input))
      result = agent_remote(!strcmp(helper, "compose-html")   ? "compose_html"
                            : !strcmp(helper, "inspect-html") ? "inspect_html"
                            : !strcmp(helper, "detach-html")  ? "detach_html"
                            : !strcmp(helper, "inspect")      ? "inspect_canvas"
                                                              : helper,
                            json_node_get_object(input), &e);
    else if (!e)
      fail(&e, "Helper requires one JSON arguments object");
    if (result) {
      print_json(result);
      json_node_free(result);
    } else
      g_printerr("%s\n", e ? e->message : "Invalid helper request");
    if (input)
      json_node_free(input);
    g_clear_error(&e);
    return result ? 0 : 1;
  }

  const char *action = argc ? argv[0] : "list", *session = NULL,
             *actor = "agent";
  if (!strcmp(action, "--help") || !strcmp(action, "-h")) {
    bridge_help("list");
    return 0;
  }
  gboolean quiet = FALSE;
  double delay = 0;
  JsonNode *opts = json_object_node();
  JsonObject *o = json_node_get_object(opts);
  for (int i = 1; i < argc; i++) {
    const char *arg = argv[i];
    if (!strcmp(arg, "--help") || !strcmp(arg, "-h")) {
      bridge_help(action);
      json_node_free(opts);
      return 0;
    }
    if (!strcmp(arg, "--session") && i + 1 < argc) {
      session = argv[++i];
      continue;
    }
    if (!strcmp(arg, "--actor") && i + 1 < argc) {
      actor = argv[++i];
      continue;
    }
    if (!strcmp(arg, "--quiet")) {
      quiet = TRUE;
      continue;
    }
    if (!strcmp(arg, "--delay") && i + 1 < argc) {
      if (!cli_number(o, "delay", argv[++i]))
        goto invalid;
      delay = jnum(o, "delay", 0);
      continue;
    }
    if (!strcmp(arg, "--region") && i + 4 < argc) {
      const char *keys[] = {"x", "y", "w", "h"};
      for (int k = 0; k < 4; k++)
        if (!cli_number(o, keys[k], argv[++i]))
          goto invalid;
      continue;
    }
    const char *strings[] = {
        "--label",   "--id",         "--type",  "--color", "--output",
        "--format",  "--background", "--theme", "--title", "--legend",
        "--wrapper", "--document",   NULL};
    const char *names[] = {"label",  "object_id", "type",       "color",
                           "output", "format",    "background", "theme",
                           "title",  "legend",    "wrapper",    "document"};
    gboolean handled = FALSE;
    for (int k = 0; strings[k]; k++)
      if (!strcmp(arg, strings[k]) && i + 1 < argc) {
        json_object_set_string_member(o, names[k], argv[++i]);
        handled = TRUE;
        break;
      }
    if (handled)
      continue;
    const char *numbers[] = {
        "--offset", "--limit", "--since-revision", "--revision",   "--x", "--y",
        "--zoom",   "--scale", "--columns",        "--generation", NULL};
    const char *nkeys[] = {
        "offset",  "limit",     "since_revision", "expected_document_revision",
        "x",       "y",         "zoom",           "scale",
        "columns", "generation"};
    for (int k = 0; numbers[k]; k++)
      if (!strcmp(arg, numbers[k]) && i + 1 < argc) {
        if (!cli_number(o, nkeys[k], argv[++i]))
          goto invalid;
        handled = TRUE;
        break;
      }
    if (handled)
      continue;
    const char *flags[] = {
        "--compact", "--summary",   "--facts",    "--diff", "--reveal",
        "--dry-run", "--selection", "--viewport", "--fit",  "--frame",
        "--ascii",   "--fenced",    NULL};
    const char *fkeys[] = {"compact", "compact", "facts",     "diff",
                           "reveal",  "dry_run", "selection", "viewport",
                           "fit",     "frame",   "ascii",     "fenced"};
    for (int k = 0; flags[k]; k++)
      if (!strcmp(arg, flags[k])) {
        json_object_set_boolean_member(o, fkeys[k], TRUE);
        handled = TRUE;
        break;
      }
    if (handled)
      continue;
    if (!strcmp(action, "find") && arg[0] != '-') {
      json_object_set_string_member(o, "label", arg);
      continue;
    }
    goto invalid;
  }
  if (delay < 0 || delay > 60000)
    goto invalid;
  gboolean known = FALSE;
  char **names = g_strsplit(methods, " ", -1);
  for (int i = 0; names[i]; i++)
    if (!strcmp(names[i], action))
      known = TRUE;
  g_strfreev(names);
  if (!known)
    goto invalid;
  Link chosen = {0};
  JsonNode *state = NULL;
  int count = 0;
  GError *discovery_error = NULL;
  JsonNode *sessions = NULL;
  if (session && g_uuid_string_is_valid(session)) {
    gint64 previous = deadline_enter();
    char *name = g_strdup_printf("live-%s.sock", session);
    char *path =
        g_build_filename(g_get_user_runtime_dir(), "sidesketch", name, NULL);
    if (link_open(&chosen, path, &discovery_error)) {
      JsonNode *probe = req("state", actor);
      json_object_set_boolean_member(json_node_get_object(probe), "compact",
                                     TRUE);
      JsonNode *reply = request(&chosen, probe, &discovery_error);
      json_node_free(probe);
      if (reply && jbool(json_node_get_object(reply), "ok", FALSE)) {
        sessions = json_array_node();
        json_array_add_element(json_node_get_array(sessions),
                               json_node_copy(json_object_get_member(
                                   json_node_get_object(reply), "result")));
      } else if (!discovery_error)
        fail(&discovery_error, "Canvas rejected the discovery request");
      if (reply)
        json_node_free(reply);
    }
    /* Names may themselves look like UUIDs. If no live exact-ID endpoint
     * exists, retain the legacy name/prefix lookup within this same budget. */
    if (!sessions &&
        (g_error_matches(discovery_error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND) ||
         g_error_matches(discovery_error, G_IO_ERROR,
                         G_IO_ERROR_CONNECTION_REFUSED))) {
      g_clear_error(&discovery_error);
      link_close(&chosen);
      sessions = bridge_discover(&discovery_error);
    }
    g_free(name);
    g_free(path);
    context()->deadline = previous;
  } else
    sessions = bridge_discover(&discovery_error);
  if (!sessions) {
    link_close(&chosen);
    g_printerr("%s\n", discovery_error ? discovery_error->message
                                      : "Canvas discovery failed");
    g_clear_error(&discovery_error);
    json_node_free(opts);
    return 1;
  }
  JsonArray *items = json_node_get_array(sessions);
  for (guint i = 0; i < json_array_get_length(items); i++) {
    JsonObject *rs = json_array_get_object_element(items, i);
    const char *uuid = jstr(rs, "session", "");
    if (session && strcmp(session, jstr(rs, "name", "")) &&
        !g_str_has_prefix(uuid, session))
      continue;
    count++;
    if (!strcmp(action, "list")) {
      JsonNode *summary = json_object_node();
      JsonObject *so = json_node_get_object(summary);
      const char *keys[] = {"session",     "name",         "path",
                            "pid",         "revision",     "dirty",
                            "save_failed", "object_count", NULL};
      for (int k = 0; keys[k]; k++)
        if (json_object_has_member(rs, keys[k]))
          json_object_set_member(
              so, keys[k], json_node_copy(json_object_get_member(rs, keys[k])));
      print_json(summary);
      json_node_free(summary);
    }
    if (count == 1)
      state = json_node_copy(json_array_get_element(items, i));
  }
  json_node_free(sessions);
  if (count == 1 && strcmp(action, "list") && !chosen.conn) {
    char *name = g_strdup_printf(
        "live-%s.sock", jstr(json_node_get_object(state), "session", ""));
    char *path =
        g_build_filename(g_get_user_runtime_dir(), "sidesketch", name, NULL);
    gboolean connected = link_open(&chosen, path, &discovery_error);
    g_free(name);
    g_free(path);
    if (!connected) {
      g_printerr("%s\n", discovery_error->message);
      g_clear_error(&discovery_error);
      link_close(&chosen);
      json_node_free(state);
      json_node_free(opts);
      return 1;
    }
  }
  if (!strcmp(action, "list")) {
    link_close(&chosen);
    if (state)
      json_node_free(state);
    json_node_free(opts);
    return 0;
  }
  if (count != 1) {
    g_printerr(
        count ? "Multiple sessions; pass an unambiguous --session ID or name\n"
              : "No live desktop session found\n");
    link_close(&chosen);
    if (state)
      json_node_free(state);
    json_node_free(opts);
    return 1;
  }
  int rc = 0;
  GError *error = NULL;
  if (!strcmp(action, "apply") || !strcmp(action, "validate")) {
    GHashTable *revisions =
        g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    JsonNode *read = json_object_node();
    json_object_set_boolean_member(json_node_get_object(read), "revisions_only",
                                   TRUE);
    JsonNode *snapshot = cli_request(&chosen, "state", actor,
                                     json_node_get_object(read), state, &error);
    json_node_free(read);
    if (snapshot && jbool(json_node_get_object(snapshot), "ok", FALSE)) {
      JsonObject *initial = json_object_get_object_member(
          json_node_get_object(snapshot), "result");
      cache_revisions(revisions, initial, "objects");
    } else if (snapshot) {
      print_json(snapshot);
      rc = 1;
    }
    if (snapshot)
      json_node_free(snapshot);
    else
      rc = 1;
    for (; !rc;) {
      JsonNode *cmd = read_command(&error);
      if (!cmd) {
        if (error)
          rc = 1;
        break;
      }
      JsonArray *commands = JSON_NODE_HOLDS_ARRAY(cmd)
                                ? json_array_ref(json_node_get_array(cmd))
                                : json_array_new();
      if (JSON_NODE_HOLDS_OBJECT(cmd))
        json_array_add_element(commands, json_node_copy(cmd));
      for (guint k = 0; k < json_array_get_length(commands); k++) {
        JsonNode *cn = json_array_get_element(commands, k);
        if (!JSON_NODE_HOLDS_OBJECT(cn))
          continue;
        JsonObject *co = json_node_get_object(cn);
        if (!strcmp(jstr(co, "op", ""), "create") ||
            json_object_has_member(co, "expected_revision"))
          continue;
        guint64 *revision = g_hash_table_lookup(revisions, jstr(co, "id", ""));
        if (revision)
          json_object_set_int_member(co, "expected_revision", *revision);
        else
          for (guint j = 0; j < k; j++) {
            JsonNode *prior = json_array_get_element(commands, j);
            if (!JSON_NODE_HOLDS_OBJECT(prior))
              continue;
            JsonObject *po = json_node_get_object(prior);
            JsonNode *shape = json_object_has_member(po, "shape")
                                  ? json_object_get_member(po, "shape")
                                  : NULL;
            if (!strcmp(jstr(po, "op", ""), "create") && shape &&
                JSON_NODE_HOLDS_OBJECT(shape) &&
                !strcmp(jstr(json_node_get_object(shape), "id", ""),
                        jstr(co, "id", "")))
              json_object_set_int_member(
                  co, "expected_revision",
                  jnum(json_node_get_object(shape), "revision", 1));
          }
      }
      json_object_set_array_member(o, "commands", commands);
      json_node_free(cmd);
      if (error) {
        rc = 1;
        break;
      }
      if (!jbool(o, "compact", FALSE))
        g_hash_table_remove_all(revisions);
      char *wire = NULL;
      JsonNode *r = cli_response(&chosen, action, actor, o, state, revisions,
                                 &wire, &error);
      if (!r) {
        g_free(wire);
        rc = 1;
        break;
      }
      gboolean ok = jbool(json_node_get_object(r), "ok", FALSE);
      if (!quiet || !ok) {
        puts(wire);
        fflush(stdout);
      }
      g_free(wire);
      if (ok) {
        JsonObject *updated =
            json_object_get_object_member(json_node_get_object(r), "result");
        if (json_object_has_member(updated, "deleted")) {
          JsonArray *deleted = json_object_get_array_member(updated, "deleted");
          for (guint i = 0; i < json_array_get_length(deleted); i++)
            g_hash_table_remove(revisions,
                                json_array_get_string_element(deleted, i));
        }
        json_node_free(state);
        state = json_node_copy(
            json_object_get_member(json_node_get_object(r), "result"));
      }
      json_node_free(r);
      if (!ok) {
        rc = 1;
        break;
      }
      if (delay)
        g_usleep(delay * 1000);
    }
    g_hash_table_unref(revisions);
  } else {
    char *wire = NULL;
    JsonNode *r =
        cli_response(&chosen, action, actor, o, state, NULL, &wire, &error);
    if (!r)
      rc = 1;
    else {
      gboolean ok = jbool(json_node_get_object(r), "ok", FALSE);
      if (!quiet || !ok) {
        if (!strcmp(action, "state") && ok) {
          if (!print_wire_result(wire)) {
            fail(&error, "Bridge response has no result");
            rc = 1;
          }
        } else {
          puts(wire);
          fflush(stdout);
        }
      }
      if (!ok)
        rc = 1;
      json_node_free(r);
      if (ok && !strcmp(action, "watch")) {
        chosen.deadline = 0;
        for (;;) {
          char *line = link_read_line(&chosen, &error);
          if (!line)
            break;
          puts(line);
          fflush(stdout);
          g_free(line);
        }
        if (error)
          rc = 1;
      }
    }
    g_free(wire);
  }
  if (error) {
    g_printerr("%s\n", error->message);
    g_clear_error(&error);
  }
  json_node_free(state);
  json_node_free(opts);
  link_close(&chosen);
  return rc;
invalid:
  g_printerr("Invalid bridge argument; use sidesketch bridge %s --help\n",
             action);
  json_node_free(opts);
  return 2;
}

/* Shared native client transport, also used by the MCP adapter. */
static JsonNode *discover(const char *wanted_path, GPid wanted_pid,
                          GError **error) {
  JsonNode *out = json_array_node();
  char *dir = g_build_filename(g_get_user_runtime_dir(), "sidesketch", NULL);
  GError *directory_error = NULL;
  GDir *directory = g_dir_open(dir, 0, &directory_error);
  if (!directory) {
    gboolean absent =
        g_error_matches(directory_error, G_FILE_ERROR, G_FILE_ERROR_NOENT);
    if (!absent)
      fail(error, "FILE_ACCESS: Cannot discover canvases: %s",
           directory_error->message);
    g_clear_error(&directory_error);
    g_free(dir);
    if (!absent) {
      json_node_free(out);
      return NULL;
    }
    return out;
  }
  gboolean incomplete = FALSE, found = FALSE;
  const char *name;
  while ((name = g_dir_read_name(directory))) {
    if (cancelled() || deadline_done()) {
      incomplete = TRUE;
      break;
    }
    if (!g_str_has_prefix(name, "live-") || !g_str_has_suffix(name, ".sock"))
      continue;
    char *uuid = g_strndup(name + 5, strlen(name) - 10);
    gboolean valid = g_uuid_string_is_valid(uuid);
    g_free(uuid);
    if (!valid)
      continue;
    char *path = g_build_filename(dir, name, NULL);
    Link link = {0};
    GError *local = NULL;
    gint64 overall = context()->deadline;
    context()->deadline = MIN(overall, g_get_monotonic_time() + G_USEC_PER_SEC);
    JsonNode *reply = NULL;
    if (link_open(&link, path, &local)) {
      JsonNode *n = req("state", "agent");
      json_object_set_boolean_member(json_node_get_object(n), "compact", TRUE);
      reply = request(&link, n, &local);
      json_node_free(n);
    }
    context()->deadline = overall;
    if (reply && jbool(json_node_get_object(reply), "ok", FALSE)) {
      JsonNode *result =
          json_object_get_member(json_node_get_object(reply), "result");
      if (!result || !JSON_NODE_HOLDS_OBJECT(result))
        incomplete = TRUE;
      else {
        JsonNode *item = json_node_copy(result);
        JsonObject *s = json_node_get_object(item), *ref = json_object_new();
        json_object_set_string_member(ref, "session", jstr(s, "session", ""));
        json_object_set_string_member(ref, "document", jstr(s, "id", ""));
        json_object_set_int_member(ref, "generation", jnum(s, "generation", 0));
        json_object_set_int_member(ref, "revision", jnum(s, "revision", 0));
        json_object_set_object_member(s, "canvas", ref);
        json_array_add_element(json_node_get_array(out), item);
        if (wanted_pid && jnum(s, "pid", 0) == wanted_pid)
          found = TRUE;
        if (wanted_path) {
          char *resolved = realpath(jstr(s, "path", ""), NULL);
          found = resolved && !strcmp(resolved, wanted_path);
          free(resolved);
        }
      }
    } else if (!local ||
               (!g_error_matches(local, G_IO_ERROR,
                                 G_IO_ERROR_CONNECTION_REFUSED) &&
                !g_error_matches(local, G_IO_ERROR, G_IO_ERROR_NOT_FOUND)))
      incomplete = TRUE;
    if (reply)
      json_node_free(reply);
    g_clear_error(&local);
    link_close(&link);
    g_free(path);
    if (found)
      break;
  }
  g_dir_close(directory);
  g_free(dir);
  if (incomplete && !found) {
    json_node_free(out);
    fail(error,
         "%s: Canvas discovery is incomplete; inspect/list before retrying; do "
         "not launch duplicates",
         cancelled() ? "CANCELLED" : "TIMEOUT");
    return NULL;
  }
  return out;
}
JsonNode *bridge_discover(GError **error) {
  gint64 previous = deadline_enter();
  JsonNode *result = discover(NULL, 0, error);
  context()->deadline = previous;
  return result;
}
static JsonNode *bridge_call_inner(const char *session, JsonNode *n,
                                   GError **error) {
  /* Full UUID only: never interpolate arbitrary path fragments. */
  if (!g_uuid_string_is_valid(session)) {
    fail(error, "Invalid full canvas session UUID");
    return NULL;
  }
  char *name = g_strdup_printf("live-%s.sock", session),
       *path =
           g_build_filename(g_get_user_runtime_dir(), "sidesketch", name, NULL);
  g_free(name);
  Link link = {0};
  JsonNode *result = NULL;
  if (link_open(&link, path, error))
    result = request(&link, n, error);
  link_close(&link);
  g_free(path);
  return result;
}
JsonNode *bridge_call(const char *session, JsonNode *n, GError **error) {
  gint64 previous = deadline_enter();
  JsonNode *result = bridge_call_inner(session, n, error);
  context()->deadline = previous;
  return result;
}
/* Reuse only an exact resolved file, never merely a matching document ID or
 * name: copied drawings may deliberately share those. No navigation occurs. */
static JsonNode *open_canvas_find(const char *path, GPid pid, GError **error) {
  for (;;) {
    GError *local = NULL;
    JsonNode *sessions = discover(path, 0, &local), *out = NULL;
    gboolean opening = FALSE;
    if (!sessions) {
      if (pid && !deadline_done() && !cancelled()) {
        g_clear_error(&local);
        g_usleep(50000);
        continue;
      }
      g_propagate_error(error, local);
      return NULL;
    }
    JsonArray *items = json_node_get_array(sessions);
    for (guint i = 0; i < json_array_get_length(items); i++) {
      JsonObject *s = json_array_get_object_element(items, i);
      char *resolved = realpath(jstr(s, "path", ""), NULL);
      gboolean matches = resolved && !strcmp(resolved, path);
      free(resolved);
      if (!matches)
        continue;
      if (jbool(s, "opening", FALSE)) {
        opening = TRUE;
        break;
      }
      out = json_object_node();
      JsonObject *o = json_node_get_object(out);
      json_object_set_member(
          o, "canvas", json_node_copy(json_object_get_member(s, "canvas")));
      json_object_set_int_member(o, "pid", jnum(s, "pid", 0));
      json_object_set_string_member(o, "name", jstr(s, "name", ""));
      json_object_set_string_member(o, "path", path);
      json_object_set_boolean_member(o, "reused",
                                     !pid || jnum(s, "pid", 0) != pid);
      break;
    }
    json_node_free(sessions);
    if (!opening || out)
      return out;
    if (deadline_done() || cancelled()) {
      fail(error, "%s: Editor is still opening; list before retrying",
           cancelled() ? "CANCELLED" : "TIMEOUT");
      return NULL;
    }
    g_usleep(50000);
  }
}
static gboolean open_canvas_cancelled(void) { return cancelled(); }
static char *resolve_canvas_executable(GError **error) {
  char *self = g_file_read_link("/proc/self/exe", error);
  if (!self)
    return NULL;
  const char *force_full = g_getenv("SIDESKETCH_FULL_EDITOR");
  if (force_full && !strcmp(force_full, "1"))
    return self;
  const char *override = g_getenv("SIDESKETCH_VIEWER_BIN");
  if (override && *override && access(override, X_OK) == 0) {
    g_free(self);
    return g_strdup(override);
  }
  char *base = g_path_get_basename(self);
  gboolean is_san = g_str_has_suffix(base, "-sanitize");
  g_free(base);
  const char *wl = g_getenv("WAYLAND_DISPLAY");
  if (!is_san && wl && *wl) {
    char *dir = g_path_get_dirname(self);
    char *viewer = g_build_filename(dir, "sidesketch-viewer", NULL);
    g_free(dir);
    if (access(viewer, X_OK) == 0) {
      g_free(self);
      return viewer;
    }
    g_free(viewer);
  }
  return self;
}

static JsonNode *open_canvas_remote(JsonObject *args, GError **error) {
  const char *input = jstr(args, "path", "");
  if (!g_path_is_absolute(input)) {
    fail(error, "FILE_ACCESS: Use an absolute path to an existing drawing");
    return NULL;
  }
  char *path = realpath(input, NULL);
  if (!path) {
    fail(error, "%s: %s", errno == ENOENT ? "FILE_NOT_FOUND" : "FILE_ACCESS",
         g_strerror(errno));
    return NULL;
  }
  GStatBuf info;
  if (g_stat(path, &info) < 0 || !S_ISREG(info.st_mode) ||
      access(path, R_OK) < 0) {
    fail(error, "FILE_ACCESS: Drawing must be a readable regular file");
    free(path);
    return NULL;
  }
  JsonNode *out = open_canvas_find(path, 0, error);
  if (out || open_canvas_cancelled() || (error && *error))
    goto done;
  if (deadline_done()) {
    fail(error, "TIMEOUT: Opening deadline expired before launch; list before "
                "retrying");
    goto done;
  }
  char *exe = resolve_canvas_executable(error);
  if (!exe)
    goto done;
  gchar *argv[] = {exe, "--open-existing", path, NULL};
  GPid pid = 0;
  int status_fd = -1;
  gboolean spawned =
      g_spawn_async_with_pipes(NULL, argv, NULL, G_SPAWN_STDERR_TO_DEV_NULL,
                               NULL, NULL, &pid, NULL, &status_fd, NULL, error);
  g_free(exe);
  if (!spawned)
    goto done;
  fcntl(status_fd, F_SETFD, FD_CLOEXEC);
  int flags = fcntl(status_fd, F_GETFL);
  if (flags < 0 || fcntl(status_fd, F_SETFL, flags | O_NONBLOCK) < 0) {
    fail(error, "STARTUP_FAILED: Cannot read editor startup status; list "
                "canvases before retrying");
    close(status_fd);
    g_spawn_close_pid(pid);
    goto done;
  }
  GString *status = g_string_sized_new(512);
  gint64 deadline = context()->deadline;
  gboolean complete = FALSE;
  while (!open_canvas_cancelled() && g_get_monotonic_time() < deadline) {
    char chunk[512];
    ssize_t count = read(status_fd, chunk, sizeof chunk);
    if (count > 0) {
      g_string_append_len(status, chunk, count);
      if (status->len > 4096) {
        fail(error, "STARTUP_FAILED: Invalid editor startup response");
        break;
      }
      if (strchr(status->str, '\n')) {
        complete = TRUE;
        break;
      }
    } else if (count == 0 || (errno != EAGAIN && errno != EINTR)) {
      fail(error, "STARTUP_FAILED: Editor exited without readiness; check "
                  "desktop access and editor version");
      break;
    } else
      g_usleep(10000);
  }
  close(status_fd);
  g_spawn_close_pid(pid);
  if (complete) {
    JsonNode *reply = json_parse(status->str, NULL);
    if (!reply || !JSON_NODE_HOLDS_OBJECT(reply))
      fail(error, "STARTUP_FAILED: Invalid editor startup response");
    else {
      JsonObject *o = json_node_get_object(reply);
      const char *message =
          jstr(o, "message", "STARTUP_FAILED: Editor did not become ready");
      if (jbool(o, "ready", FALSE))
        out = open_canvas_find(path, pid, error);
      else if (g_str_has_prefix(message, "LOCKED:")) {
        /* The competing opener may still be parsing/building its window. */
        do {
          out = open_canvas_find(path, pid, error);
          if (out || open_canvas_cancelled() || (error && *error))
            break;
          g_usleep(50000);
        } while (g_get_monotonic_time() < deadline);
      }
      if (!out && (!error || !*error))
        fail(error, "%s",
             jbool(o, "ready", FALSE)
                 ? "STARTUP_FAILED: Opened canvas is unavailable; list "
                   "canvases before retrying"
                 : message);
    }
    if (reply)
      json_node_free(reply);
  } else if (!error || !*error)
    fail(error, "%s: Opening may still finish; list canvases before retrying",
         open_canvas_cancelled() ? "CANCELLED" : "TIMEOUT");
  g_string_free(status, TRUE);
done:
  if (!out && open_canvas_cancelled() && (!error || !*error))
    fail(error, "CANCELLED: List canvases before retrying; opening may already "
                "have finished");
  free(path);
  return out;
}
static JsonNode *agent_remote_inner(const char *tool, JsonObject *args,
                                    GError **error) {
  if (!agent_validate(tool, args, error))
    return NULL;
  if (!strcmp(tool, "list_canvases"))
    return bridge_discover(error);
  if (!strcmp(tool, "open_canvas"))
    return open_canvas_remote(args, error);
  if (!strcmp(tool, "create_canvas")) {
    const char *name = jstr(args, "name", "Untitled");
    if (!*name) {
      fail(error, "Canvas name must not be empty");
      return NULL;
    }
    char *exe = resolve_canvas_executable(error);
    if (!exe)
      return NULL;
    gchar *argv[] = {exe, "--new", (char *)name, NULL};
    GPid pid = 0;
    gboolean ok =
        g_spawn_async(NULL, argv, NULL,
                      G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
                      NULL, NULL, &pid, error);
    g_free(exe);
    if (!ok)
      return NULL;
    while (!deadline_done()) {
      if (cancelled()) {
        g_spawn_close_pid(pid);
        fail(error, "Creation cancelled; list canvases before retrying because "
                    "the window may already exist");
        return NULL;
      }
      JsonNode *sessions = discover(NULL, pid, error);
      if (!sessions) {
        if (!deadline_done() && !cancelled()) {
          g_clear_error(error);
          g_usleep(50000);
          continue;
        }
        g_spawn_close_pid(pid);
        if (error && *error)
          g_prefix_error(error,
                         "Creation may still finish; list before retrying. ");
        return NULL;
      }
      JsonArray *a = json_node_get_array(sessions);
      for (guint k = 0; k < json_array_get_length(a); k++) {
        JsonObject *s = json_array_get_object_element(a, k);
        if (jnum(s, "pid", 0) == pid) {
          JsonNode *out = json_object_node();
          JsonObject *o = json_node_get_object(out), *ref = json_object_new();
          json_object_set_string_member(ref, "session", jstr(s, "session", ""));
          json_object_set_string_member(ref, "document", jstr(s, "id", ""));
          json_object_set_int_member(ref, "generation",
                                     jnum(s, "generation", 0));
          json_object_set_int_member(ref, "revision", jnum(s, "revision", 0));
          json_object_set_object_member(o, "canvas", ref);
          json_object_set_int_member(o, "pid", pid);
          json_object_set_string_member(o, "name", jstr(s, "name", ""));
          json_node_free(sessions);
          g_spawn_close_pid(pid);
          return out;
        }
      }
      json_node_free(sessions);
      g_usleep(50000);
    }
    g_spawn_close_pid(pid);
    fail(error, "TIMEOUT: Canvas did not become available; check desktop "
                "display access. "
                "Creation may still finish: list canvases before retrying.");
    return NULL;
  }
  JsonObject *canvas = json_object_get_object_member(args, "canvas");
  JsonNode *n = req("agent", jstr(args, "actor", "agent"));
  JsonObject *o = json_node_get_object(n);
  json_object_set_string_member(o, "tool", tool);
  json_object_set_object_member(o, "arguments", json_object_ref(args));
  JsonNode *r = bridge_call(jstr(canvas, "session", ""), n, error);
  json_node_free(n);
  if (!r) {
    if (error && *error)
      g_prefix_error(
          error,
          g_error_matches(*error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT)
              ? "TIMEOUT: Inspect before retrying; an edit may have committed. "
              : "DISCONNECTED: Inspect before retrying; an edit may have "
                "committed. ");
    return NULL;
  }
  JsonObject *response = json_node_get_object(r);
  JsonNode *out = NULL;
  if (jbool(response, "ok", FALSE))
    out = json_node_copy(json_object_get_member(response, "result"));
  else {
    const char *message = jstr(response, "error", "Bridge operation failed");
    if (strstr(message, "Unknown bridge method") ||
        (strstr(tool, "html") && strstr(message, "Unknown tool")))
      fail(error, "UPGRADE_REQUIRED: Reopen this canvas with SideSketch 0.4 to "
                  "use MCP tools");
    else
      fail(error, "%s: %s", jstr(response, "code", "INVALID"), message);
  }
  json_node_free(r);
  return out;
}

JsonNode *agent_remote(const char *tool, JsonObject *args, GError **error) {
  gint64 previous = deadline_enter();
  GError *local = NULL;
  JsonNode *result = agent_remote_inner(tool, args, &local);
  context()->deadline = previous;
  if (local)
    g_propagate_error(error, local);
  return result;
}
