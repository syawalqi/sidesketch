#include "ld.h"
#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
typedef struct Client Client;
typedef struct NativeHtmlJob NativeHtmlJob;
static void html_job_cancel(NativeHtmlJob *job);
static JsonNode *html_page_action(Client *c, const char *tool, JsonObject *args,
                                  GError **error);
struct Bridge {
  App *app;
  GSocketService *service;
  GList *clients;
  char *session, *path;
  guint64 sent_revision, sent_generation;
  char *preview_path;
  GHashTable *frozen_arrays;
  gboolean freeze_state;
  NativeHtmlJob *html_job;
};
struct Client {
  Bridge *bridge;
  GSocketConnection *connection;
  GSocket *socket;
  GSource *input, *output;
  GByteArray *pending;
  GQueue queued;
  gsize queued_bytes, offset;
  gboolean watching, handling, closing;
  char *actor;
  NativeHtmlJob *html_job;
};
static void html_client_cancel(Client *c);
static void client_close(Client *c) {
  html_client_cancel(c);
  Bridge *b = c->bridge;
  b->clients = g_list_remove(b->clients, c);
  if (c->input) {
    g_source_destroy(c->input);
    g_source_unref(c->input);
  }
  if (c->output) {
    g_source_destroy(c->output);
    g_source_unref(c->output);
  }
  g_io_stream_close(G_IO_STREAM(c->connection), NULL, NULL);
  g_object_unref(c->connection);
  g_byte_array_unref(c->pending);
  g_queue_clear_full(&c->queued, (GDestroyNotify)g_bytes_unref);
  g_free(c->actor);
  g_free(c);
}
static gboolean flush(Client *c) {
  gsize budget = 128 * 1024;
  while (c->queued_bytes && budget) {
    GOutputVector vectors[128];
    int count = 0;
    gsize bytes = 0;
    for (GList *item = c->queued.head; item && count < 128 && bytes < budget;
         item = item->next) {
      gsize size;
      const char *data = g_bytes_get_data(item->data, &size);
      gsize offset = item == c->queued.head ? c->offset : 0;
      gsize length = MIN(size - offset, budget - bytes);
      if (length) {
        vectors[count++] = (GOutputVector){data + offset, length};
        bytes += length;
      }
    }
    GError *error = NULL;
    gssize sent = g_socket_send_message(c->socket, NULL, vectors, count, NULL,
                                        0, 0, NULL, &error);
    if (sent < 0) {
      gboolean again =
          g_error_matches(error, G_IO_ERROR, G_IO_ERROR_WOULD_BLOCK);
      g_clear_error(&error);
      return again;
    }
    if (!sent)
      return FALSE;
    budget -= sent;
    c->queued_bytes -= sent;
    gsize remaining = sent;
    while (remaining) {
      GBytes *part = g_queue_peek_head(&c->queued);
      gsize available = g_bytes_get_size(part) - c->offset;
      if (remaining < available) {
        c->offset += remaining;
        break;
      }
      remaining -= available;
      c->offset = 0;
      g_bytes_unref(g_queue_pop_head(&c->queued));
    }
  }
  return TRUE;
}
static gboolean output_ready(GSocket *socket, GIOCondition condition,
                             gpointer data) {
  Client *c = data;
  if (condition & (G_IO_ERR | G_IO_HUP) || !flush(c)) {
    client_close(c);
    return G_SOURCE_REMOVE;
  }
  if (!c->queued_bytes) {
    GSource *s = c->output;
    c->output = NULL;
    g_source_unref(s);
    return G_SOURCE_REMOVE;
  }
  return G_SOURCE_CONTINUE;
}
static void encoded_part(GPtrArray *parts, const char *text) {
  g_ptr_array_add(parts, g_bytes_new(text, strlen(text)));
}
static void encode_frozen(Bridge *b, JsonNode *node, GPtrArray *parts) {
  if (JSON_NODE_HOLDS_OBJECT(node)) {
    encoded_part(parts, "{");
    JsonObject *o = json_node_get_object(node);
    GList *keys = json_object_get_members(o);
    for (GList *k = keys; k; k = k->next) {
      if (k != keys)
        encoded_part(parts, ",");
      JsonNode *key = json_node_new(JSON_NODE_VALUE);
      json_node_set_string(key, k->data);
      char *text = json_string(key, FALSE);
      json_node_free(key);
      g_ptr_array_add(parts, g_bytes_new_take(text, strlen(text)));
      encoded_part(parts, ":");
      encode_frozen(b, json_object_get_member(o, k->data), parts);
    }
    g_list_free(keys);
    encoded_part(parts, "}");
  } else if (JSON_NODE_HOLDS_ARRAY(node)) {
    JsonArray *array = json_node_get_array(node);
    GPtrArray *frozen = g_hash_table_lookup(b->frozen_arrays, array);
    encoded_part(parts, "[");
    if (frozen) {
      GBytes *comma = g_bytes_new_static(",", 1);
      for (guint i = 0; i < frozen->len; i++) {
        if (i)
          g_ptr_array_add(parts, g_bytes_ref(comma));
        g_ptr_array_add(parts, g_bytes_ref(g_ptr_array_index(frozen, i)));
      }
      g_bytes_unref(comma);
    } else
      for (guint i = 0; i < json_array_get_length(array); i++) {
        if (i)
          encoded_part(parts, ",");
        encode_frozen(b, json_array_get_element(array, i), parts);
      }
    encoded_part(parts, "]");
  } else {
    char *text = json_string(node, FALSE);
    g_ptr_array_add(parts, g_bytes_new_take(text, strlen(text)));
  }
}
static gboolean send_node(Client *c, JsonNode *node) {
  GPtrArray *parts =
      g_ptr_array_new_with_free_func((GDestroyNotify)g_bytes_unref);
  if (c->bridge->frozen_arrays && g_hash_table_size(c->bridge->frozen_arrays))
    encode_frozen(c->bridge, node, parts);
  else {
    char *text = json_string(node, FALSE);
    g_ptr_array_add(parts, g_bytes_new_take(text, strlen(text)));
  }
  encoded_part(parts, "\n");
  gsize len = 0;
  for (guint i = 0; i < parts->len; i++)
    len += g_bytes_get_size(g_ptr_array_index(parts, i));
  if (len + c->queued_bytes > 8 * 1024 * 1024) {
    g_ptr_array_unref(parts);
    return FALSE;
  }
  for (guint i = 0; i < parts->len; i++) {
    GBytes *bytes = g_ptr_array_index(parts, i);
    if (g_bytes_get_size(bytes))
      g_queue_push_tail(&c->queued, g_bytes_ref(bytes));
  }
  c->queued_bytes += len;
  g_ptr_array_unref(parts);
  if (len > LD_MAX_REQUEST)
    app_schedule_cleanup(c->bridge->app);

  if (!flush(c))
    return FALSE;
  if (c->queued_bytes && !c->output) {
    c->output =
        g_socket_create_source(c->socket, G_IO_OUT | G_IO_ERR | G_IO_HUP, NULL);
    g_source_set_callback(c->output, G_SOURCE_FUNC(output_ready), c, NULL);
    g_source_attach(c->output, NULL);
  }
  return TRUE;
}
static JsonNode *state_page(App *a, guint offset, guint limit, gboolean facts,
                            gboolean revisions_only) {
  Doc header = *a->doc;
  header.shapes = g_ptr_array_new();
  header.html_pages = NULL;
  JsonNode *n = doc_json(&header);
  g_ptr_array_unref(header.shapes);
  JsonArray *objects =
      json_object_get_array_member(json_node_get_object(n), "objects");
  guint end = MIN(a->doc->shapes->len, (guint64)offset + limit);
  gboolean freeze = a->bridge && a->bridge->freeze_state && !facts &&
                    !revisions_only && end > offset;
  GPtrArray *frozen =
      freeze ? g_ptr_array_new_with_free_func((GDestroyNotify)g_bytes_unref)
             : NULL;
  if (frozen)
    g_hash_table_insert(a->bridge->frozen_arrays, json_array_ref(objects),
                        frozen);
  for (guint i = offset; i < end; i++) {
    Shape *s = g_ptr_array_index(a->doc->shapes, i);
    if (frozen) {
      g_ptr_array_add(frozen, g_bytes_ref(shape_encoded(s)));
      continue;
    }
    JsonNode *sn = revisions_only ? json_object_node() : shape_json(s);
    if (revisions_only) {
      json_object_set_string_member(json_node_get_object(sn), "id", s->id);
      json_object_set_int_member(json_node_get_object(sn), "revision", s->rev);
    }
    if (facts)
      json_object_set_member(json_node_get_object(sn), "render",
                             shape_render_facts(a->doc, s));
    json_array_add_element(objects, sn);
  }
  JsonObject *o = json_node_get_object(n);
  if (a->doc->html_pages)
    json_object_set_member(o, "html_pages", html_pages_summary(a->doc));
  json_object_set_int_member(o, "object_count", a->doc->shapes->len);
  json_object_set_int_member(o, "offset", offset);
  json_object_set_int_member(
      o, "next_offset", end < a->doc->shapes->len && limit ? (gint64)end : -1);
  json_object_set_int_member(o, "protocol", 1);
  json_object_set_string_member(o, "editor_version", LD_VERSION);
  json_object_set_boolean_member(o, "can_undo",
                                 !g_queue_is_empty(&a->doc->undo));
  json_object_set_boolean_member(o, "can_redo",
                                 !g_queue_is_empty(&a->doc->redo));
  History *undo = g_queue_peek_tail(&a->doc->undo),
          *redo = g_queue_peek_tail(&a->doc->redo);
  json_object_set_string_member(o, "undo_actor", undo ? undo->actor : "");
  json_object_set_string_member(o, "redo_actor", redo ? redo->actor : "");
  json_object_set_string_member(o, "path", a->doc->path ? a->doc->path : "");
  json_object_set_boolean_member(o, "opening", a->opening);
  json_object_set_int_member(o, "generation", a->doc->generation);
  json_object_set_double_member(o, "zoom", a->zoom);
  JsonObject *v = json_object_new();
  json_object_set_double_member(v, "x", -a->pan_x / a->zoom);
  json_object_set_double_member(v, "y", -a->pan_y / a->zoom);
  json_object_set_double_member(v, "width", a->width / a->zoom);
  json_object_set_double_member(v, "height", a->height / a->zoom);
  json_object_set_object_member(o, "viewport", v);
  json_object_set_string_member(o, "tool", a->tool);
  json_object_set_boolean_member(o, "dirty", a->doc->dirty);
  json_object_set_boolean_member(o, "save_failed", a->save_failed);
  JsonArray *sel = json_array_new();
  GHashTableIter it;
  gpointer id;
  g_hash_table_iter_init(&it, a->selection);
  while (g_hash_table_iter_next(&it, &id, NULL))
    json_array_add_string_element(sel, id);
  json_object_set_array_member(o, "selection", sel);
  JsonArray *locks = json_array_new();
  g_hash_table_iter_init(&it, a->locked);
  while (g_hash_table_iter_next(&it, &id, NULL))
    json_array_add_string_element(locks, id);
  json_object_set_array_member(o, "locked", locks);
  JsonArray *pre = json_array_new();
  if (a->preview)
    json_array_add_element(pre, shape_json(a->preview));
  if (a->drag_shapes)
    for (guint i = 0; i < a->drag_shapes->len; i++)
      json_array_add_element(pre,
                             shape_json(g_ptr_array_index(a->drag_shapes, i)));
  json_object_set_array_member(o, "preview", pre);
  if (a->bridge) {
    json_object_set_string_member(o, "session", a->bridge->session);
    json_object_set_int_member(o, "pid", getpid());
  }
  return n;
}
JsonNode *app_state(App *a) {
  return state_page(a, 0, LD_MAX_OBJECTS, FALSE, FALSE);
}
static JsonNode *reply_state(App *a, JsonObject *request) {
  gboolean compact = jbool(request, "compact", FALSE);
  JsonNode *n = state_page(a, 0, compact ? 0 : LD_MAX_OBJECTS, FALSE, FALSE);
  const char *method = jstr(request, "method", "");
  if (compact &&
      (!strcmp(method, "apply") || !strcmp(method, "undo") ||
       !strcmp(method, "redo")) &&
      !jbool(request, "dry_run", FALSE) && a->doc->last_change &&
      a->doc->change_revision == a->doc->rev) {
    History *h = a->doc->last_change;
    JsonNode *before =
                 json_parse(a->doc->last_reverse ? h->after : h->before, NULL),
             *after =
                 json_parse(a->doc->last_reverse ? h->before : h->after, NULL);
    JsonArray *revisions = json_array_new(), *deleted = json_array_new();
    JsonArray *ba = json_node_get_array(before),
              *aa = json_node_get_array(after);
    for (guint i = 0; i < json_array_get_length(aa); i++) {
      const char *id = jstr(json_array_get_object_element(aa, i), "id", "");
      Shape *s = doc_find(a->doc, id);
      if (s) {
        JsonNode *item = json_object_node();
        json_object_set_string_member(json_node_get_object(item), "id", id);
        json_object_set_int_member(json_node_get_object(item), "revision",
                                   s->rev);
        json_array_add_element(revisions, item);
      }
    }
    for (guint i = 0; i < json_array_get_length(ba); i++) {
      const char *id = jstr(json_array_get_object_element(ba, i), "id", "");
      if (!doc_find(a->doc, id))
        json_array_add_string_element(deleted, id);
    }
    json_object_set_array_member(json_node_get_object(n), "revisions",
                                 revisions);
    json_object_set_array_member(json_node_get_object(n), "deleted", deleted);
    json_node_free(before);
    json_node_free(after);
  }
  return n;
}
static gboolean matches(Doc *doc, Shape *s, JsonObject *o) {
  const char *id = jstr(o, "object_id", ""), *type = jstr(o, "type", ""),
             *color = jstr(o, "color", "");
  if ((*id && strcmp(s->id, id)) || (*type && strcmp(s->type, type)) ||
      (*color && g_ascii_strcasecmp(s->stroke, color) &&
       g_ascii_strcasecmp(s->fill, color)) ||
      s->rev < jnum(o, "since_revision", 0))
    return FALSE;
  if (json_object_has_member(o, "x")) {
    double x = jnum(o, "x", 0), y = jnum(o, "y", 0), w = jnum(o, "w", 0),
           h = jnum(o, "h", 0);
    double sx, sy, sw, sh;
    shape_bounds(doc, s, &sx, &sy, &sw, &sh);
    if (sx + sw < x || sx > x + w || sy + sh < y || sy > y + h)
      return FALSE;
  }
  char *q = g_utf8_casefold(jstr(o, "label", ""), -1),
       *label = g_utf8_casefold(s->label, -1);
  gboolean yes = strstr(label, q) != NULL;
  g_free(q);
  g_free(label);
  return yes;
}
static JsonNode *history_state(App *a, JsonObject *request) {
  gboolean diff = jbool(request, "diff", FALSE);
  guint offset = jnum(request, "offset", 0),
        limit = MIN(100, jnum(request, "limit", diff ? 1 : 100)), position = 0;
  JsonNode *n = json_array_node();
  JsonArray *arr = json_node_get_array(n);
  GQueue *queues[] = {&a->doc->undo, &a->doc->redo};
  for (int k = 0; k < 2; k++)
    for (GList *l = queues[k]->head; l; l = l->next) {
      if (position++ < offset || position > offset + limit)
        continue;
      History *h = l->data;
      JsonNode *item = json_object_node();
      JsonObject *o = json_node_get_object(item);
      json_object_set_string_member(o, "actor", h->actor);
      json_object_set_string_member(o, "stack", k ? "redo" : "undo");
      json_object_set_int_member(o, "timestamp_us", h->timestamp);
      json_object_set_int_member(o, "revision_before", h->revision_before);
      json_object_set_int_member(o, "revision_after", h->revision_after);
      json_object_set_int_member(o, "bytes", h->bytes);
      if (h->html_before || h->html_after) {
        JsonArray *pages = json_array_new();
        GHashTable *changes = h->html_after ? h->html_after : h->html_before;
        GHashTableIter it;
        gpointer id;
        g_hash_table_iter_init(&it, changes);
        while (g_hash_table_iter_next(&it, &id, NULL)) {
          JsonObject *page = json_object_new();
          json_object_set_string_member(page, "id", id);
          HtmlPage *before =
              h->html_before ? g_hash_table_lookup(h->html_before, id) : NULL;
          HtmlPage *after =
              h->html_after ? g_hash_table_lookup(h->html_after, id) : NULL;
          if (before)
            json_object_set_member(page, "before",
                                   html_page_json(before, FALSE));
          else
            json_object_set_null_member(page, "before");
          if (after)
            json_object_set_member(page, "after", html_page_json(after, FALSE));
          else
            json_object_set_null_member(page, "after");
          json_array_add_object_element(pages, page);
        }
        json_object_set_array_member(o, "html_changes", pages);
      }
      if (diff) {
        json_object_set_member(o, "before", json_parse(h->before, NULL));
        json_object_set_member(o, "after", json_parse(h->after, NULL));
      }
      json_array_add_element(arr, item);
    }
  return n;
}
static gboolean touches_locked(App *a, JsonArray *cmds, guint *index) {
  for (guint i = 0; i < json_array_get_length(cmds); i++) {
    JsonNode *n = json_array_get_element(cmds, i);
    if (!JSON_NODE_HOLDS_OBJECT(n))
      continue;
    JsonObject *o = json_node_get_object(n);
    const char *id = jstr(o, "id", "");
    if (g_hash_table_contains(a->locked, id)) {
      if (index)
        *index = i;
      return TRUE;
    }
    /* Moving/deleting a node also changes connectors attached to that node. */
    GHashTableIter locked;
    gpointer locked_id;
    g_hash_table_iter_init(&locked, a->locked);
    while (g_hash_table_iter_next(&locked, &locked_id, NULL)) {
      Shape *dependent = doc_find(a->doc, locked_id);
      if (dependent &&
          (!strcmp(dependent->from, id) || !strcmp(dependent->to, id))) {
        if (index)
          *index = i;
        return TRUE;
      }
    }
    Shape *s = doc_find(a->doc, id);
    if (s && (g_hash_table_contains(a->locked, s->from) ||
              g_hash_table_contains(a->locked, s->to))) {
      if (index)
        *index = i;
      return TRUE;
    }
    JsonNode *changes = json_object_has_member(o, "changes")
                            ? json_object_get_member(o, "changes")
                            : NULL;
    if (!changes && json_object_has_member(o, "shape"))
      changes = json_object_get_member(o, "shape");
    if (changes && JSON_NODE_HOLDS_OBJECT(changes)) {
      JsonObject *ch = json_node_get_object(changes);
      if (g_hash_table_contains(a->locked, jstr(ch, "from", "")) ||
          g_hash_table_contains(a->locked, jstr(ch, "to", ""))) {
        if (index)
          *index = i;
        return TRUE;
      }
    }
  }
  return FALSE;
}
static gboolean valid_options(JsonObject *o, GError **error) {
  const struct {
    const char *name;
    double min, max;
    gboolean integer;
  } numbers[] = {{"offset", 0, LD_MAX_OBJECTS, TRUE},
                 {"limit", 0, LD_MAX_OBJECTS, TRUE},
                 {"scale", 1, 2, TRUE},
                 {"columns", 40, 240, TRUE},
                 {"x", -1000000, 1000000, FALSE},
                 {"y", -1000000, 1000000, FALSE},
                 {"w", .000001, 2000000, FALSE},
                 {"h", .000001, 2000000, FALSE},
                 {"zoom", LD_MIN_ZOOM, LD_MAX_ZOOM, FALSE},
                 {"since_revision", 0, 9007199254740991., TRUE},
                 {"generation", 0, 9007199254740991., TRUE}};
  for (guint i = 0; i < G_N_ELEMENTS(numbers); i++)
    if (json_object_has_member(o, numbers[i].name)) {
      JsonNode *n = json_object_get_member(o, numbers[i].name);
      GType t = JSON_NODE_HOLDS_VALUE(n) ? json_node_get_value_type(n)
                                         : G_TYPE_INVALID;
      double value = jnum(o, numbers[i].name, NAN);
      gboolean camera =
          !strcmp(jstr(o, "method", ""), "viewport") &&
          (!strcmp(numbers[i].name, "x") || !strcmp(numbers[i].name, "y"));
      double minimum = camera ? -LD_MAX_CAMERA : numbers[i].min;
      double maximum = camera ? LD_MAX_CAMERA : numbers[i].max;
      if ((t != G_TYPE_DOUBLE && t != G_TYPE_INT64) || !isfinite(value) ||
          value < minimum || value > maximum ||
          (numbers[i].integer && floor(value) != value))
        return fail(error, "Invalid numeric option: %s", numbers[i].name);
    }
  return TRUE;
}
static JsonNode *agent_handle(Client *c, JsonObject *o, GError **error);
static JsonNode *handle(Client *c, JsonObject *o, GError **error) {
  App *a = c->bridge->app;
  if (!valid_options(o, error))
    return NULL;
  const char *method = jstr(o, "method", "");
  if (!strcmp(method, "agent"))
    return agent_handle(c, o, error);
  const char *actor = jstr(o, "actor", "agent");
  if (strlen(actor) > 64) {
    fail(error, "Actor name exceeds 64 characters");
    return NULL;
  }
  g_free(c->actor);
  c->actor = g_strdup(actor);
  if (!strcmp(method, "state")) {
    if (json_object_has_member(o, "document") &&
        (strcmp(jstr(o, "document", ""), a->doc->id) ||
         jnum(o, "generation", -1) != a->doc->generation)) {
      fail(error, "DRAWING_CHANGED: inspect state before paging");
      return NULL;
    }
    double offset = jnum(o, "offset", 0),
           limit = jnum(o, "limit",
                        jbool(o, "compact", FALSE) ? 0 : LD_MAX_OBJECTS);
    if (offset < 0 || offset > LD_MAX_OBJECTS || limit < 0 ||
        limit > LD_MAX_OBJECTS || floor(offset) != offset ||
        floor(limit) != limit) {
      fail(error, "Invalid page bounds");
      return NULL;
    }
    if (json_object_has_member(o, "expected_document_revision") &&
        jnum(o, "expected_document_revision", -1) != a->doc->rev) {
      fail(error, "CONFLICT: drawing changed between pages");
      return NULL;
    }
    return state_page(a, offset, limit, jbool(o, "facts", FALSE),
                      jbool(o, "revisions_only", FALSE));
  }
  if (!strcmp(method, "history"))
    return history_state(a, o);
  if (!strcmp(method, "capabilities")) {
    JsonNode *n = json_object_node();
    JsonObject *r = json_node_get_object(n);
    json_object_set_string_member(r, "editor_version", LD_VERSION);
    json_object_set_boolean_member(r, "agent_tools", TRUE);
    json_object_set_int_member(r, "max_request_bytes", LD_MAX_REQUEST);
    json_object_set_int_member(r, "max_document_bytes", LD_MAX_DOCUMENT);
    json_object_set_int_member(r, "max_history_bytes", LD_MAX_HISTORY);
    json_object_set_int_member(r, "max_batch_commands", 1000);
    json_object_set_int_member(r, "max_objects", LD_MAX_OBJECTS);
    json_object_set_string_member(r, "html_profile", "native-2");
    json_object_set_member(r, "html_profiles",
                           json_parse("[\"native-1\",\"native-2\"]", NULL));
    json_object_set_int_member(r, "max_vector_paths", VISUAL_MAX_PATHS);
    json_object_set_int_member(r, "max_vector_commands", VISUAL_MAX_COMMANDS);
    json_object_set_int_member(r, "max_vector_bytes", VISUAL_MAX_BYTES);
    json_object_set_int_member(r, "max_gradient_stops", 8);
    json_object_set_int_member(r, "max_html_source_bytes", LD_MAX_HTML_SOURCE);
    json_object_set_int_member(r, "max_html_total_bytes", LD_MAX_HTML_TOTAL);
    json_object_set_int_member(r, "max_html_pages", 32);
    json_object_set_int_member(r, "max_html_nodes", 2048);
    json_object_set_int_member(r, "max_html_depth", 32);
    json_object_set_int_member(r, "max_html_css_rules", 256);
    json_object_set_int_member(r, "html_timeout_ms", 10000);
    json_object_set_int_member(r, "max_preview_pixels", 1000000);
    json_object_set_string_member(
        r, "methods",
        "state find watch apply validate undo redo save export render history "
        "viewport highlight capabilities");
    return n;
  }
  if (!strcmp(method, "watch")) {
    c->watching = TRUE;
    return reply_state(a, o);
  }
  if (!strcmp(method, "find")) {
    JsonNode *n = json_array_node();
    for (guint i = 0; i < a->doc->shapes->len; i++) {
      Shape *s = g_ptr_array_index(a->doc->shapes, i);
      if (matches(a->doc, s, o)) {
        JsonNode *sn = shape_json(s);
        if (jbool(o, "facts", FALSE))
          json_object_set_member(json_node_get_object(sn), "render",
                                 shape_render_facts(a->doc, s));
        json_array_add_element(json_node_get_array(n), sn);
      }
    }
    return n;
  }
  if (strcmp(jstr(o, "document", ""), a->doc->id) ||
      jnum(o, "generation", -1) != (double)a->doc->generation) {
    fail(error, "DRAWING_CHANGED: inspect state before editing");
    return NULL;
  }
  if (!strcmp(method, "save")) {
    if (!app_save(a)) {
      fail(error, "Drawing could not be saved");
      return NULL;
    }
    return reply_state(a, o);
  }
  if (!strcmp(method, "viewport")) {
    if (a->dragging || a->panning || g_hash_table_size(a->locked)) {
      fail(error, "BUSY: finish current interaction");
      return NULL;
    }
    const char *id = jstr(o, "object_id", "");
    if (*id) {
      Shape *s = doc_find(a->doc, id);
      if (!s) {
        fail(error, "Object not found");
        return NULL;
      }
      double x, y, w, h;
      shape_bounds(a->doc, s, &x, &y, &w, &h);
      a->zoom = CLAMP(MIN(MAX(1, a->width - 80) / (w + 40),
                          MAX(1, a->height - 160) / (h + 40)),
                      LD_MIN_ZOOM, LD_MAX_ZOOM);
      a->pan_x = a->width / 2. - (x + w / 2) * a->zoom;
      a->pan_y = a->height / 2. - (y + h / 2) * a->zoom;
    } else if (jbool(o, "fit", FALSE))
      app_fit(a);
    else {
      double z = jnum(o, "zoom", a->zoom),
             x = jnum(o, "x", -a->pan_x / a->zoom),
             y = jnum(o, "y", -a->pan_y / a->zoom);
      if (!isfinite(z) || z < LD_MIN_ZOOM || z > LD_MAX_ZOOM || !isfinite(x) ||
          !isfinite(y) || fabs(x) > LD_MAX_CAMERA || fabs(y) > LD_MAX_CAMERA) {
        fail(error, "Invalid viewport");
        return NULL;
      }
      a->zoom = z;
      a->pan_x = -x * z;
      a->pan_y = -y * z;
    }
    app_refresh(a);
    return reply_state(a, o);
  }
  if (!strcmp(method, "highlight")) {
    const char *id = jstr(o, "object_id", "");
    Shape *s = doc_find(a->doc, id);
    if (*id && !s) {
      fail(error, "Object not found");
      return NULL;
    }
    g_free(a->highlight);
    a->highlight = g_strdup(id);
    if (s) {
      a->agent_cursor = (Point){s->x + s->w, s->y + s->h};
      a->last_presence = g_get_monotonic_time();
      g_free(a->agent_actor);
      a->agent_actor = g_strdup(actor);
    }
    app_refresh(a);
    return reply_state(a, o);
  }
  if (!strcmp(method, "export") || !strcmp(method, "render")) {
    gboolean preview = !strcmp(method, "render");
    const char *path = jstr(o, "output", NULL);
    if (preview) {
      if (!c->bridge->preview_path)
        c->bridge->preview_path =
            g_strconcat(c->bridge->path, ".preview.png", NULL);
      path = c->bridge->preview_path;
    }
    if (!path) {
      fail(error, "Export requires output");
      return NULL;
    }
    ExportOptions opts = {.format = jstr(o, "format", preview ? "png" : "svg"),
                          .background = jstr(o, "background", "canvas"),
                          .theme = jstr(o, "theme", "dark"),
                          .title = jstr(o, "title", ""),
                          .legend = jstr(o, "legend", ""),
                          .frame = jbool(o, "frame", FALSE),
                          .scale = jnum(o, "scale", 1),
                          .max_pixels = preview ? 1000000 : 24000000};
    if (preview)
      opts.format = "png";
    Doc view = *a->doc;
    view.shapes = g_ptr_array_new();
    const char *id = jstr(o, "object_id", "");
    gboolean filtered = *id || jbool(o, "selection", FALSE);
    for (guint i = 0; filtered && i < a->doc->shapes->len; i++) {
      Shape *s = g_ptr_array_index(a->doc->shapes, i);
      if ((*id && strcmp(s->id, id)) ||
          (jbool(o, "selection", FALSE) &&
           !g_hash_table_contains(a->selection, s->id)))
        continue;
      Shape *copy = shape_clone(s);
      shape_detach_geometry(a->doc, copy);
      shape_string_set(&copy->from, "");
      shape_string_set(&copy->to, "");
      g_ptr_array_add(view.shapes, copy);
    }
    g_ptr_array_set_free_func(view.shapes, (GDestroyNotify)shape_free);
    if ((*id || jbool(o, "selection", FALSE)) && !view.shapes->len) {
      g_ptr_array_unref(view.shapes);
      fail(error, "No objects selected for export");
      return NULL;
    }
    if (json_object_has_member(o, "w")) {
      opts.region = TRUE;
      opts.x = jnum(o, "x", 0);
      opts.y = jnum(o, "y", 0);
      opts.w = jnum(o, "w", 0);
      opts.h = jnum(o, "h", 0);
    } else if (jbool(o, "viewport", FALSE)) {
      opts.region = TRUE;
      opts.x = -a->pan_x / a->zoom;
      opts.y = -a->pan_y / a->zoom;
      opts.w = a->width / a->zoom;
      opts.h = a->height / a->zoom;
    }
    if (!filtered) {
      g_ptr_array_unref(view.shapes);
      view.shapes = g_ptr_array_ref(a->doc->shapes);
    }
    gboolean ok;
    char *target = g_canonicalize_filename(path, NULL),
         *source =
             a->doc->path ? g_canonicalize_filename(a->doc->path, NULL) : NULL;
    gboolean overwrite = source && !strcmp(target, source);
    g_free(target);
    g_free(source);
    if (overwrite) {
      g_ptr_array_unref(view.shapes);
      fail(error, "Export must not overwrite the editable drawing");
      return NULL;
    }
    if (!strcmp(opts.format, "text")) {
      char *text = export_text_region(
          &view, jnum(o, "columns", 100), !jbool(o, "ascii", FALSE),
          jstr(o, "wrapper", "none"), jbool(o, "fenced", FALSE), &opts, error);
      ok = text && g_file_set_contents(path, text, -1, error);
      g_free(text);
    } else
      ok = export_image_options(&view, path, &opts, error);
    g_ptr_array_unref(view.shapes);
    if (!ok)
      return NULL;
    if (preview)
      g_chmod(path, 0600);
    JsonNode *n = json_object_node();
    JsonObject *r = json_node_get_object(n);
    json_object_set_string_member(r, "path", path);
    json_object_set_int_member(r, "revision", a->doc->rev);
    if (strcmp(opts.format, "text") && strcmp(opts.format, "svg")) {
      /* PNG header contains the actual downscaled dimensions; no second bitmap.
       */
      FILE *f = fopen(path, "rb");
      guint8 header[24];
      if (f) {
        if (fread(header, 1, 24, f) == 24) {
          guint32 w, h;
          memcpy(&w, header + 16, 4);
          memcpy(&h, header + 20, 4);
          json_object_set_int_member(r, "width", GUINT32_FROM_BE(w));
          json_object_set_int_member(r, "height", GUINT32_FROM_BE(h));
        }
        fclose(f);
      }
    }
    return n;
  }
  if (!strcmp(method, "undo") || !strcmp(method, "redo")) {
    if (g_hash_table_size(a->locked) || a->dragging) {
      fail(error, "BUSY: finish the active gesture or text entry");
      return NULL;
    }
    if (!doc_undo(a->doc, !strcmp(method, "redo"), error))
      return NULL;
    app_changed(a, actor);
    return reply_state(a, o);
  }
  if (!strcmp(method, "apply") || !strcmp(method, "validate")) {
    JsonNode *n = json_object_has_member(o, "commands")
                      ? json_object_get_member(o, "commands")
                      : NULL;
    if (!n || !JSON_NODE_HOLDS_ARRAY(n)) {
      fail(error, "apply requires commands array");
      return NULL;
    }
    JsonArray *cmds = json_node_get_array(n);
    if (json_array_get_length(cmds) > 1000) {
      fail(error, "Batch exceeds 1000 commands");
      return NULL;
    }
    guint locked_index = 0;
    if (touches_locked(a, cmds, &locked_index)) {
      fail(error, "command[%u]: BUSY: requested objects are being edited",
           locked_index);
      return NULL;
    }
    for (guint i = 0; i < json_array_get_length(cmds); i++) {
      JsonNode *cmd = json_array_get_element(cmds, i);
      if (!JSON_NODE_HOLDS_OBJECT(cmd))
        continue;
      JsonObject *co = json_node_get_object(cmd);
      if (strcmp(jstr(co, "op", ""), "create") &&
          !json_object_has_member(co, "expected_revision")) {
        fail(
            error,
            "command[%u]: CONFLICT: existing objects require expected_revision",
            i);
        return NULL;
      }
    }
    if (!strcmp(method, "validate") || jbool(o, "dry_run", FALSE)) {
      if (!doc_validate(a->doc, cmds, actor, error))
        return NULL;
      return reply_state(a, o);
    }
    if (!app_apply(a, cmds, actor, error))
      return NULL; /* presence uses the most recently affected object */
    if (json_array_get_length(cmds)) {
      JsonObject *last =
          json_array_get_object_element(cmds, json_array_get_length(cmds) - 1);
      Shape *s = doc_find(a->doc, jstr(last, "id", ""));
      if (!s && a->doc->shapes->len)
        s = g_ptr_array_index(a->doc->shapes, a->doc->shapes->len - 1);
      if (s) {
        a->agent_cursor = (Point){s->x + s->w, s->y + s->h};
        a->last_presence = g_get_monotonic_time();
        g_free(a->agent_actor);
        a->agent_actor = g_strdup(actor);
      }
    }
    if (jbool(o, "reveal", FALSE) && !a->dragging && !a->panning)
      app_fit(a);
    app_refresh(a);
    return reply_state(a, o);
  }
  fail(error, "Unknown bridge method: %s", method);
  return NULL;
}
static JsonNode *agent_handle(Client *c, JsonObject *request, GError **error) {
  App *a = c->bridge->app;
  const char *tool = jstr(request, "tool", "");
  if (!json_object_has_member(request, "arguments") ||
      !JSON_NODE_HOLDS_OBJECT(json_object_get_member(request, "arguments"))) {
    fail(error, "Agent call requires arguments object");
    return NULL;
  }
  JsonObject *args = json_object_get_object_member(request, "arguments");
  if (!agent_validate(tool, args, error))
    return NULL;
  if (!json_object_has_member(args, "canvas")) {
    fail(error, "This tool is handled by the native client");
    return NULL;
  }
  JsonObject *canvas = json_object_get_object_member(args, "canvas");
  if (strcmp(jstr(canvas, "session", ""), c->bridge->session) ||
      strcmp(jstr(canvas, "document", ""), a->doc->id) ||
      jnum(canvas, "generation", -1) != a->doc->generation) {
    fail(error,
         "DRAWING_CHANGED: list canvases and inspect the intended document");
    return NULL;
  }
  gboolean inspect = !strcmp(tool, "inspect_canvas"),
           history = !strcmp(tool, "get_history");
  if ((!inspect && !history) || jnum(args, "offset", 0) > 0) {
    if (jnum(canvas, "revision", -1) != a->doc->rev) {
      fail(error, "CONFLICT: canvas revision changed; inspect before editing "
                  "or continuing pages");
      return NULL;
    }
  }
  if (!strcmp(tool, "inspect_html") || !strcmp(tool, "detach_html") ||
      !strcmp(tool, "compose_html"))
    return html_page_action(c, tool, args, error);
  if (!c->bridge->preview_path)
    c->bridge->preview_path =
        g_strconcat(c->bridge->path, ".preview.png", NULL);
  JsonNode *state = state_page(a, 0, 0, FALSE, FALSE);
  if (inspect) {
    JsonNode *result =
        agent_inspect(a, args, state, c->bridge->preview_path, error);
    json_node_free(state);
    return result;
  }
  json_node_free(state);
  JsonNode *base = json_object_node();
  JsonObject *o = json_node_get_object(base);
  GList *keys = json_object_get_members(args);
  for (GList *l = keys; l; l = l->next)
    if (strcmp(l->data, "canvas"))
      json_object_set_member(
          o, l->data, json_node_copy(json_object_get_member(args, l->data)));
  g_list_free(keys);
  json_object_set_string_member(o, "actor", jstr(args, "actor", "agent"));
  json_object_set_string_member(o, "document", a->doc->id);
  json_object_set_int_member(o, "generation", a->doc->generation);
  json_object_set_boolean_member(o, "compact", TRUE);
  const char *method = NULL;
  gboolean edit = !strcmp(tool, "apply_edits") || !strcmp(tool, "compose") ||
                  !strcmp(tool, "arrange") || !strcmp(tool, "style");
  if (edit) {
    JsonArray *commands = agent_compile(a->doc, tool, args, error);
    if (!commands) {
      json_node_free(base);
      return NULL;
    }
    json_object_set_array_member(o, "commands", commands);
    char *expanded = json_string(base, FALSE);
    gboolean oversized = strlen(expanded) > LD_MAX_REQUEST;
    g_free(expanded);
    if (oversized) {
      json_node_free(base);
      fail(error,
           "Expanded action exceeds 256 KiB; split into explicit transactions");
      return NULL;
    }
    method = "apply";
  } else if (history)
    method = "history";
  else if (!strcmp(tool, "save_canvas"))
    method = "save";
  else if (!strcmp(tool, "export_canvas"))
    method = "export";
  else if (!strcmp(tool, "undo") || !strcmp(tool, "redo"))
    method = tool;
  else if (!strcmp(tool, "focus_canvas"))
    method = "viewport";
  if (!method) {
    json_node_free(base);
    fail(error, "Unknown canvas action");
    return NULL;
  }
  if (!strcmp(method, "export") || !strcmp(method, "viewport")) {
    ExportOptions opts = {0};
    if (!agent_scope(a, args, &opts, error)) {
      json_node_free(base);
      return NULL;
    }
    if (!strcmp(method, "viewport")) {
      if (!opts.region)
        json_object_set_boolean_member(o, "fit", TRUE);
      else {
        double zoom = CLAMP(MIN(MAX(1, a->width - 80) / opts.w,
                                MAX(1, a->height - 80) / opts.h),
                            LD_MIN_ZOOM, LD_MAX_ZOOM);
        json_object_set_double_member(o, "zoom", zoom);
        json_object_set_double_member(o, "x",
                                      opts.x - (a->width / zoom - opts.w) / 2);
        json_object_set_double_member(o, "y",
                                      opts.y - (a->height / zoom - opts.h) / 2);
      }
    } else if (opts.region) {
      json_object_set_double_member(o, "x", opts.x);
      json_object_set_double_member(o, "y", opts.y);
      json_object_set_double_member(o, "w", opts.w);
      json_object_set_double_member(o, "h", opts.h);
    }
  }
  json_object_set_string_member(o, "method", method);
  guint64 before = a->doc->rev;
  JsonNode *result = handle(c, o, error);
  json_node_free(base);
  if (!result)
    return NULL;
  if (edit && before == a->doc->rev) {
    JsonObject *ro = json_node_get_object(result);
    json_object_set_array_member(ro, "revisions", json_array_new());
    json_object_set_array_member(ro, "deleted", json_array_new());
  }
  if (history) {
    JsonArray *entries = json_node_get_array(result);
    gsize diff_bytes = 0;
    for (guint i = 0; i < json_array_get_length(entries); i++) {
      JsonNode *item = json_array_get_element(entries, i);
      char *encoded = json_string(item, FALSE);
      gsize length = strlen(encoded);
      g_free(encoded);
      if (length + diff_bytes > 512 * 1024) {
        JsonObject *entry = json_node_get_object(item);
        json_object_remove_member(entry, "before");
        json_object_remove_member(entry, "after");
        json_object_set_boolean_member(entry, "diff_omitted", TRUE);
      } else
        diff_bytes += length;
    }
    return result;
  }
  JsonNode *compact = state_page(a, 0, 0, FALSE, FALSE);
  /* Same main-loop turn: edits, measured facts and PNG share one revision. */
  JsonNode *feedback = json_object_node();
  JsonObject *fo = json_node_get_object(feedback);
  json_object_set_boolean_member(fo, "include_image",
                                 jbool(args, "include_image", TRUE));
  JsonNode *snapshot =
      agent_inspect(a, fo, compact, c->bridge->preview_path, NULL);
  json_node_free(feedback);
  json_node_free(compact);
  if (!snapshot)
    snapshot = json_object_node();
  JsonObject *so = json_node_get_object(snapshot);
  json_object_set_boolean_member(so, "committed",
                                 !jbool(args, "dry_run", FALSE));
  json_object_set_boolean_member(so, "changed", before != a->doc->rev);
  json_object_set_boolean_member(so, "dry_run", jbool(args, "dry_run", FALSE));
  json_object_set_member(so, "result", result);
  return snapshot;
}
#include "html_bridge.inc"
static void html_client_cancel(Client *c) {
  if (c->html_job) {
    c->html_job->client = NULL;
    html_job_cancel(c->html_job);
    c->html_job = NULL;
  }
}
static gboolean process_line(Client *c, const char *line) {
  c->handling = TRUE;
  GError *error = NULL;
  JsonNode *request = json_parse(line, &error), *result = NULL;
  const char *id = NULL;
  if (request && JSON_NODE_HOLDS_OBJECT(request)) {
    JsonObject *o = json_node_get_object(request);
    id = jstr(o, "id", NULL);
    if (id && strlen(id) <= 64) {
      const char *method = jstr(o, "method", "");
      c->bridge->freeze_state =
          !strcmp(method, "state") || !strcmp(method, "apply") ||
          !strcmp(method, "validate") || !strcmp(method, "undo") ||
          !strcmp(method, "redo") || !strcmp(method, "save") ||
          !strcmp(method, "viewport") || !strcmp(method, "highlight") ||
          !strcmp(method, "watch");
      if (c->bridge->freeze_state)
        c->bridge->frozen_arrays = g_hash_table_new_full(
            g_direct_hash, g_direct_equal, (GDestroyNotify)json_array_unref,
            (GDestroyNotify)g_ptr_array_unref);
      if (!strcmp(method, "agent") &&
          !strcmp(jstr(o, "tool", ""), "compose_html")) {
        if (html_start(c, request, &result, &error)) {
          c->handling = FALSE;
          return TRUE; /* the compiler job owns request */
        }
      } else
        result = handle(c, o, &error);
      c->bridge->freeze_state = FALSE;
    } else
      fail(&error, "Request needs a string id of at most 64 characters");
  } else if (!error)
    fail(&error, "Request must be an object");
  JsonNode *response = json_object_node();
  JsonObject *r = json_node_get_object(response);
  if (id)
    json_object_set_string_member(r, "id", id);
  else
    json_object_set_null_member(r, "id");
  json_object_set_boolean_member(r, "ok", result != NULL);
  if (result)
    json_object_set_member(r, "result", result);
  else {
    const char *message = error ? error->message : "Invalid request";
    const char *code = strstr(message, "BUSY:")              ? "BUSY"
                       : strstr(message, "CONFLICT:")        ? "CONFLICT"
                       : strstr(message, "DRAWING_CHANGED:") ? "DRAWING_CHANGED"
                                                             : "INVALID";
    json_object_set_string_member(r, "code", code);
    json_object_set_string_member(r, "error", message);
    guint index;
    if (sscanf(message, "command[%u]:", &index) == 1)
      json_object_set_int_member(r, "command_index", index);
  }
  c->handling = FALSE;
  gboolean ok = !c->closing && send_node(c, response);
  json_node_free(response);
  g_clear_pointer(&c->bridge->frozen_arrays, g_hash_table_unref);
  if (request)
    json_node_free(request);
  g_clear_error(&error);
  return ok;
}
static gboolean input_ready(GSocket *socket, GIOCondition condition,
                            gpointer data) {
  Client *c = data;
  if (condition & (G_IO_ERR | G_IO_HUP)) {
    client_close(c);
    return G_SOURCE_REMOVE;
  }
  guint8 buffer[8192];
  for (;;) {
    GError *e = NULL;
    gssize n =
        g_socket_receive(socket, (char *)buffer, sizeof buffer, NULL, &e);
    if (n < 0) {
      gboolean wait = g_error_matches(e, G_IO_ERROR, G_IO_ERROR_WOULD_BLOCK);
      g_clear_error(&e);
      if (wait)
        break;
      client_close(c);
      return G_SOURCE_REMOVE;
    }
    if (!n) {
      client_close(c);
      return G_SOURCE_REMOVE;
    }
    g_byte_array_append(c->pending, buffer, n);
    for (;;) {
      guint8 *end = memchr(c->pending->data, '\n', c->pending->len);
      if (!end)
        break;
      gsize len = end - c->pending->data;
      if (len > LD_MAX_REQUEST) {
        client_close(c);
        return G_SOURCE_REMOVE;
      }
      char *line = g_strndup((char *)c->pending->data, len);
      g_byte_array_remove_range(c->pending, 0, len + 1);
      gboolean ok = strlen(line) == len && g_utf8_validate(line, -1, NULL) &&
                    process_line(c, line);
      g_free(line);
      if (!ok) {
        client_close(c);
        return G_SOURCE_REMOVE;
      }
    }
    if (c->pending->len > LD_MAX_REQUEST) {
      client_close(c);
      return G_SOURCE_REMOVE;
    }
  }
  return G_SOURCE_CONTINUE;
}
static gboolean incoming(GSocketService *service, GSocketConnection *conn,
                         GObject *source, gpointer data) {
  Bridge *b = data;
  if (g_list_length(b->clients) >= 16) {
    g_io_stream_close(G_IO_STREAM(conn), NULL, NULL);
    return TRUE;
  }
  Client *c = g_new0(Client, 1);
  c->bridge = b;
  c->connection = g_object_ref(conn);
  c->socket = g_socket_connection_get_socket(conn);
  g_socket_set_blocking(c->socket, FALSE);
  c->pending = g_byte_array_new();
  g_queue_init(&c->queued);
  c->input =
      g_socket_create_source(c->socket, G_IO_IN | G_IO_ERR | G_IO_HUP, NULL);
  g_source_set_callback(c->input, G_SOURCE_FUNC(input_ready), c, NULL);
  g_source_set_priority(c->input, G_PRIORITY_DEFAULT_IDLE);
  g_source_attach(c->input, NULL);
  b->clients = g_list_prepend(b->clients, c);
  return TRUE;
}
/* Only old, user-owned socket files with an explicit refused connection are
 * stale. */
static void prune_sockets(const char *directory) {
  struct stat st;
  if (lstat(directory, &st) || !S_ISDIR(st.st_mode) || st.st_uid != getuid())
    return;
  GDir *dir = g_dir_open(directory, 0, NULL);
  if (!dir)
    return;
  const char *name;
  while ((name = g_dir_read_name(dir))) {
    if (!g_str_has_prefix(name, "live-") || !g_str_has_suffix(name, ".sock"))
      continue;
    char *path = g_build_filename(directory, name, NULL);
    if (!lstat(path, &st) && S_ISSOCK(st.st_mode) && st.st_uid == getuid() &&
        time(NULL) - st.st_mtime > 60) {
      GError *error = NULL;
      GSocket *socket = g_socket_new(G_SOCKET_FAMILY_UNIX, G_SOCKET_TYPE_STREAM,
                                     G_SOCKET_PROTOCOL_DEFAULT, &error);
      if (socket) {
        g_socket_set_blocking(socket, FALSE);
        GSocketAddress *address = g_unix_socket_address_new(path);
        if (!g_socket_connect(socket, address, NULL, &error) &&
            g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CONNECTION_REFUSED)) {
          g_unlink(path);
          char *preview = g_strconcat(path, ".preview.png", NULL);
          if (!lstat(preview, &st) && S_ISREG(st.st_mode) &&
              st.st_uid == getuid())
            g_unlink(preview);
          g_free(preview);
        }
        g_object_unref(address);
        g_object_unref(socket);
      }
      g_clear_error(&error);
    }
    g_free(path);
  }
  g_dir_close(dir);
}
Bridge *bridge_start(App *a, GError **error) {
  const char *runtime = g_getenv("XDG_RUNTIME_DIR");
  if (!runtime || !*runtime) {
    fail(error, "XDG_RUNTIME_DIR is required for the bridge");
    return NULL;
  }
  char *dir = g_build_filename(runtime, "sidesketch", NULL);
  if (g_mkdir_with_parents(dir, 0700) < 0) {
    g_free(dir);
    fail(error, "Cannot create socket directory");
    return NULL;
  }
  struct stat st;
  if (lstat(dir, &st) || !S_ISDIR(st.st_mode) || st.st_uid != getuid()) {
    g_free(dir);
    fail(error, "Socket directory must belong to the local user");
    return NULL;
  }
  g_chmod(dir, 0700);
  prune_sockets(dir);
  char *legacy = g_build_filename(runtime, "lazydraw-desktop", NULL);
  prune_sockets(legacy);
  g_free(legacy);
  Bridge *b = g_new0(Bridge, 1);
  b->app = a;
  b->session = g_uuid_string_random();
  char *name = g_strdup_printf("live-%s.sock", b->session);
  b->path = g_build_filename(dir, name, NULL);
  g_free(name);
  g_free(dir);
  b->service = g_socket_service_new();
  GSocketAddress *addr = g_unix_socket_address_new(b->path);
  gboolean ok = g_socket_listener_add_address(
      G_SOCKET_LISTENER(b->service), addr, G_SOCKET_TYPE_STREAM,
      G_SOCKET_PROTOCOL_DEFAULT, NULL, NULL, error);
  g_object_unref(addr);
  if (!ok) {
    bridge_stop(b);
    return NULL;
  }
  g_chmod(b->path, 0600);
  g_signal_connect(b->service, "incoming", G_CALLBACK(incoming), b);
  g_socket_service_start(b->service);
  b->sent_revision = a->doc->rev;
  b->sent_generation = a->doc->generation;
  return b;
}
void bridge_stop(Bridge *b) {
  if (!b)
    return;
  while (b->clients)
    client_close(b->clients->data);
  if (b->html_job)
    html_job_cancel(b->html_job);
  while (b->html_job)
    g_main_context_iteration(NULL, TRUE);
  if (b->service) {
    g_socket_service_stop(b->service);
    g_socket_listener_close(G_SOCKET_LISTENER(b->service));
    g_object_unref(b->service);
  }
  if (b->path)
    g_unlink(b->path);
  if (b->preview_path)
    g_unlink(b->preview_path);
  g_free(b->preview_path);
  g_free(b->session);
  g_free(b->path);
  g_free(b);
}
static JsonObject *find_json(JsonArray *a, const char *id) {
  for (guint i = 0; i < json_array_get_length(a); i++) {
    JsonObject *o = json_array_get_object_element(a, i);
    if (!strcmp(jstr(o, "id", ""), id))
      return o;
  }
  return NULL;
}
void bridge_changed(Bridge *b, const char *event, const char *actor) {
  if (!b)
    return;
  if (b->html_job && (strcmp(b->html_job->document, b->app->doc->id) ||
                      b->html_job->generation != b->app->doc->generation ||
                      b->html_job->revision != b->app->doc->rev))
    html_job_cancel(b->html_job);
  gboolean watching = FALSE;
  for (GList *l = b->clients; l; l = l->next)
    if (((Client *)l->data)->watching) {
      watching = TRUE;
      break;
    }
  if (!watching) {
    if (b->sent_generation != b->app->doc->generation && b->preview_path)
      g_unlink(b->preview_path);
    b->sent_revision = b->app->doc->rev;
    b->sent_generation = b->app->doc->generation;
    return;
  }
  JsonNode *n = json_object_node();
  JsonObject *o = json_node_get_object(n);
  json_object_set_string_member(o, "event", event);
  json_object_set_string_member(o, "actor", actor);
  json_object_set_string_member(o, "document", b->app->doc->id);
  json_object_set_int_member(o, "generation", b->app->doc->generation);
  json_object_set_int_member(o, "revision", b->app->doc->rev);
  json_object_set_boolean_member(o, "dirty", b->app->doc->dirty);
  Doc *d = b->app->doc;
  JsonArray *created = json_array_new(), *updated = json_array_new(),
            *deleted = json_array_new();
  gboolean reset =
      b->sent_generation != d->generation || !strcmp(event, "document_changed");
  json_object_set_boolean_member(o, "reset", reset);
  if (reset && b->preview_path)
    g_unlink(b->preview_path);
  json_object_set_string_member(o, "name", d->name);
  json_object_set_int_member(o, "version", d->format);
  json_object_set_member(o, "html_pages", html_pages_summary(d));
  if (!reset && d->last_change && d->change_revision == d->rev &&
      b->sent_revision != d->rev && !strcmp(event, "changed")) {
    History *h = d->last_change;
    JsonNode *before = json_parse(d->last_reverse ? h->after : h->before, NULL),
             *after = json_parse(d->last_reverse ? h->before : h->after, NULL);
    JsonArray *ba = json_node_get_array(before),
              *aa = json_node_get_array(after);
    json_object_set_string_member(o, "transaction_actor", h->actor);
    for (guint i = 0; i < json_array_get_length(ba); i++) {
      JsonObject *old = json_array_get_object_element(ba, i);
      const char *id = jstr(old, "id", "");
      if (!doc_find(d, id))
        json_array_add_string_element(deleted, id);
    }
    for (guint i = 0; i < json_array_get_length(aa); i++) {
      JsonObject *saved = json_array_get_object_element(aa, i);
      Shape *shape = doc_find(d, jstr(saved, "id", ""));
      if (!shape)
        continue;
      JsonNode *sn = json_node_ref(json_array_get_element(aa, i));
      json_object_set_int_member(json_node_get_object(sn), "revision",
                                 shape->rev);
      json_object_set_int_member(json_node_get_object(sn), "_index",
                                 jnum(saved, "_index", 0));
      json_array_add_element(find_json(ba, shape->id) ? updated : created, sn);
    }
    json_node_free(before);
    json_node_free(after);
  }
  json_object_set_array_member(o, "created", created);
  json_object_set_array_member(o, "updated", updated);
  json_object_set_array_member(o, "deleted", deleted);
  b->sent_revision = d->rev;
  b->sent_generation = d->generation;
  for (GList *l = b->clients, *next; l; l = next) {
    next = l->next;
    Client *c = l->data;
    if (c->watching && !send_node(c, n)) {
      if (c->handling)
        c->closing = TRUE;
      else
        client_close(c);
    }
  }
  json_node_free(n);
}
void bridge_preview(Bridge *b) {
  if (!b)
    return;
  gboolean any = FALSE;
  for (GList *l = b->clients; l; l = l->next)
    if (((Client *)l->data)->watching)
      any = TRUE;
  if (!any)
    return;
  JsonNode *n = json_object_node();
  JsonObject *o = json_node_get_object(n);
  json_object_set_string_member(o, "event", "preview");
  json_object_set_string_member(o, "actor", "human");
  json_object_set_int_member(o, "revision", b->app->doc->rev);
  JsonArray *pre = json_array_new();
  App *a = b->app;
  if (a->preview)
    json_array_add_element(pre, shape_json(a->preview));
  if (a->drag_shapes)
    for (guint i = 0; i < a->drag_shapes->len; i++)
      json_array_add_element(pre,
                             shape_json(g_ptr_array_index(a->drag_shapes, i)));
  json_object_set_array_member(o, "objects", pre);
  for (GList *l = b->clients, *next; l; l = next) {
    next = l->next;
    Client *c = l->data;
    if (c->watching && !send_node(c, n)) {
      if (c->handling)
        c->closing = TRUE;
      else
        client_close(c);
    }
  }
  json_node_free(n);
}

/* The command client only initializes GLib/GIO, never GTK or a window. */
typedef struct {
  GSocketConnection *conn;
  GDataInputStream *in;
  GOutputStream *out;
} Link;
static GPrivate client_cancel = G_PRIVATE_INIT(NULL);
void bridge_client_cancel(GCancellable *c) { g_private_set(&client_cancel, c); }
static void link_close(Link *l) {
  if (l->in)
    g_object_unref(l->in);
  if (l->conn) {
    g_io_stream_close(G_IO_STREAM(l->conn), NULL, NULL);
    g_object_unref(l->conn);
  }
  memset(l, 0, sizeof *l);
}
static gboolean link_open(Link *l, const char *path, GError **error) {
  GSocketClient *c = g_socket_client_new();
  g_socket_client_set_timeout(c, 5);
  GSocketAddress *addr = g_unix_socket_address_new(path);
  l->conn = g_socket_client_connect(c, G_SOCKET_CONNECTABLE(addr),
                                    g_private_get(&client_cancel), error);
  g_object_unref(addr);
  g_object_unref(c);
  if (!l->conn)
    return FALSE;
  l->in = g_data_input_stream_new(
      g_io_stream_get_input_stream(G_IO_STREAM(l->conn)));
  l->out = g_io_stream_get_output_stream(G_IO_STREAM(l->conn));
  return TRUE;
}
static char *request_text(Link *l, JsonNode *n, GError **error) {
  char *s = json_string(n, FALSE);
  gsize len = strlen(s);
  if (len > LD_MAX_REQUEST) {
    g_free(s);
    fail(error, "Request exceeds 256 KiB");
    return NULL;
  }
  char *line = g_strconcat(s, "\n", NULL);
  g_free(s);
  gboolean ok = g_output_stream_write_all(l->out, line, strlen(line), NULL,
                                          g_private_get(&client_cancel), error);
  g_free(line);
  if (!ok)
    return NULL;
  char *r = g_data_input_stream_read_line_utf8(
      l->in, &len, g_private_get(&client_cancel), error);
  if (!r) {
    if (!error || !*error)
      fail(error, "Disconnected: last edit may have committed; inspect state "
                  "before retrying");
    return NULL;
  }
  return r;
}
static JsonNode *request(Link *l, JsonNode *n, GError **error) {
  char *r = request_text(l, n, error);
  if (!r)
    return NULL;
  JsonNode *out = json_parse(r, error);
  g_free(r);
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
  char *dir = g_build_filename(g_get_user_runtime_dir(), "sidesketch", NULL);
  GDir *directory = g_dir_open(dir, 0, NULL);
  Link chosen = {0};
  JsonNode *state = NULL;
  int count = 0;
  if (directory) {
    const char *name;
    while ((name = g_dir_read_name(directory))) {
      if (!g_str_has_prefix(name, "live-") || !g_str_has_suffix(name, ".sock"))
        continue;
      char *path = g_build_filename(dir, name, NULL);
      Link link = {0};
      GError *e = NULL;
      if (link_open(&link, path, &e)) {
        JsonNode *n = req("state", actor);
        json_object_set_boolean_member(json_node_get_object(n), "compact",
                                       TRUE);
        JsonNode *r = request(&link, n, &e);
        json_node_free(n);
        if (r && jbool(json_node_get_object(r), "ok", FALSE)) {
          JsonObject *rs =
              json_object_get_object_member(json_node_get_object(r), "result");
          const char *uuid = jstr(rs, "session", "");
          if (!session || !strcmp(session, jstr(rs, "name", "")) ||
              g_str_has_prefix(uuid, session)) {
            if (!strcmp(action, "list")) {
              JsonNode *summary = json_object_node();
              JsonObject *so = json_node_get_object(summary);
              const char *keys[] = {"session",     "name",         "path",
                                    "pid",         "revision",     "dirty",
                                    "save_failed", "object_count", NULL};
              for (int k = 0; keys[k]; k++)
                if (json_object_has_member(rs, keys[k]))
                  json_object_set_member(
                      so, keys[k],
                      json_node_copy(json_object_get_member(rs, keys[k])));
              print_json(summary);
              json_node_free(summary);
            }
            count++;
            if (count == 1) {
              chosen = link;
              memset(&link, 0, sizeof link);
              state = json_node_copy(
                  json_object_get_member(json_node_get_object(r), "result"));
            }
          }
        }
        if (r)
          json_node_free(r);
      }
      link_close(&link);
      g_clear_error(&e);
      g_free(path);
    }
    g_dir_close(directory);
  }
  g_free(dir);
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
        g_socket_set_timeout(g_socket_connection_get_socket(chosen.conn), 0);
        for (;;) {
          gsize len;
          char *line =
              g_data_input_stream_read_line_utf8(chosen.in, &len, NULL, &error);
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
JsonNode *bridge_discover(GError **error) {
  JsonNode *out = json_array_node();
  char *dir = g_build_filename(g_get_user_runtime_dir(), "sidesketch", NULL);
  GDir *d = g_dir_open(dir, 0, NULL);
  g_free(dir);
  if (!d)
    return out;
  const char *name;
  while ((name = g_dir_read_name(d))) {
    GCancellable *cancel = g_private_get(&client_cancel);
    if (cancel && g_cancellable_is_cancelled(cancel))
      break;
    if (!g_str_has_prefix(name, "live-") || !g_str_has_suffix(name, ".sock"))
      continue;
    char *path =
        g_build_filename(g_get_user_runtime_dir(), "sidesketch", name, NULL);
    Link link = {0};
    GError *local = NULL;
    if (link_open(&link, path, &local)) {
      JsonNode *n = req("state", "agent");
      json_object_set_boolean_member(json_node_get_object(n), "compact", TRUE);
      JsonNode *r = request(&link, n, &local);
      json_node_free(n);
      if (r) {
        if (jbool(json_node_get_object(r), "ok", FALSE)) {
          JsonNode *item = json_node_copy(
              json_object_get_member(json_node_get_object(r), "result"));
          JsonObject *io = json_node_get_object(item), *ref = json_object_new();
          json_object_set_string_member(ref, "session",
                                        jstr(io, "session", ""));
          json_object_set_string_member(ref, "document", jstr(io, "id", ""));
          json_object_set_int_member(ref, "generation",
                                     jnum(io, "generation", 0));
          json_object_set_int_member(ref, "revision", jnum(io, "revision", 0));
          json_object_set_object_member(io, "canvas", ref);
          json_array_add_element(json_node_get_array(out), item);
        }
        json_node_free(r);
      }
    }
    link_close(&link);
    g_clear_error(&local);
    g_free(path);
  }
  g_dir_close(d);
  return out;
}
JsonNode *bridge_call(const char *session, JsonNode *n, GError **error) {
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
/* Reuse only an exact resolved file, never merely a matching document ID or
 * name: copied drawings may deliberately share those. No navigation occurs. */
static JsonNode *open_canvas_find(const char *path, GPid pid, GError **error) {
  JsonNode *sessions = bridge_discover(error), *out = NULL;
  JsonArray *items = json_node_get_array(sessions);
  for (guint i = 0; i < json_array_get_length(items); i++) {
    JsonObject *s = json_array_get_object_element(items, i);
    if (jbool(s, "opening", FALSE))
      continue;
    char *resolved = realpath(jstr(s, "path", ""), NULL);
    gboolean matches = resolved && !strcmp(resolved, path);
    free(resolved);
    if (!matches)
      continue;
    out = json_object_node();
    JsonObject *o = json_node_get_object(out);
    json_object_set_member(o, "canvas",
                           json_node_copy(json_object_get_member(s, "canvas")));
    json_object_set_int_member(o, "pid", jnum(s, "pid", 0));
    json_object_set_string_member(o, "name", jstr(s, "name", ""));
    json_object_set_string_member(o, "path", path);
    json_object_set_boolean_member(o, "reused",
                                   !pid || jnum(s, "pid", 0) != pid);
    break;
  }
  json_node_free(sessions);
  return out;
}
static gboolean open_canvas_cancelled(void) {
  GCancellable *cancel = g_private_get(&client_cancel);
  return cancel && g_cancellable_is_cancelled(cancel);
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
  if (out || open_canvas_cancelled())
    goto done;
  char *exe = g_file_read_link("/proc/self/exe", error);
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
  gint64 deadline = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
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
      if (!out)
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
JsonNode *agent_remote(const char *tool, JsonObject *args, GError **error) {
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
    char *exe = g_file_read_link("/proc/self/exe", error);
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
    for (int i = 0; i < 100; i++) {
      GCancellable *cancel = g_private_get(&client_cancel);
      if (cancel && g_cancellable_is_cancelled(cancel)) {
        g_spawn_close_pid(pid);
        fail(error, "Creation cancelled; list canvases before retrying because "
                    "the window may already exist");
        return NULL;
      }
      JsonNode *sessions = bridge_discover(NULL);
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
    fail(error,
         "Canvas did not become available; check desktop display access. "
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
      g_prefix_error(error, "DISCONNECTED: inspect the canvas before retrying; "
                            "an edit may have committed. ");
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
