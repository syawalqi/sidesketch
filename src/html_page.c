#include "ld.h"
static GHashTable *registry(void) {
  return g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                               (GDestroyNotify)html_page_unref);
}
HtmlPage *html_page_ref(HtmlPage *p) {
  if (p)
    g_atomic_int_inc(&p->refs);
  return p;
}
void html_page_unref(HtmlPage *p) {
  if (!p || !g_atomic_int_dec_and_test(&p->refs))
    return;
  g_free(p->id);
  g_free(p->hash);
  g_bytes_unref(p->source);
  g_hash_table_unref(p->members);
  g_free(p);
}
const char *html_page_source(HtmlPage *p) {
  return g_bytes_get_data(p->source, NULL);
}
HtmlPage *html_page_new(const char *id, const char *source, JsonArray *objects,
                        double x, double y, double width, double height,
                        double dpi, GError **error) {
  if (!id || !*id || strlen(id) > 128 || !source ||
      strlen(source) > LD_MAX_HTML_SOURCE ||
      !g_utf8_validate(source, -1, NULL) || !isfinite(x) || !isfinite(y) ||
      fabs(x) > 1000000 || fabs(y) > 1000000 || !isfinite(width) ||
      width <= 0 || width > 10000 || !isfinite(height) || height <= 0 ||
      height > 1000000 || !isfinite(dpi) || dpi < 36 || dpi > 600 ||
      json_array_get_length(objects) > 1000) {
    fail(error, "Invalid HTML page metadata");
    return NULL;
  }
  HtmlPage *p = g_new0(HtmlPage, 1);
  p->refs = 1;
  p->profile = 1;
  p->id = g_strdup(id);
  p->source = g_bytes_new(source, strlen(source) + 1);
  p->hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, source, -1);
  p->x = x;
  p->y = y;
  p->width = width;
  p->height = height;
  p->dpi = dpi;
  p->members = g_hash_table_new_full(g_str_hash, g_str_equal,
                                     (GDestroyNotify)g_ref_string_release,
                                     (GDestroyNotify)g_ref_string_release);
  for (guint i = 0; i < json_array_get_length(objects); i++) {
    JsonNode *node = json_array_get_element(objects, i);
    if (!JSON_NODE_HOLDS_OBJECT(node)) {
      html_page_unref(p);
      fail(error, "Invalid HTML member");
      return NULL;
    }
    JsonObject *o = json_node_get_object(node);
    const char *key = jstr(o, "id", ""),
               *element = jstr(o, "_html_element", "");
    if (!*key || strlen(key) > 128 || !*element || strlen(element) > 256 ||
        g_hash_table_contains(p->members, key)) {
      html_page_unref(p);
      fail(error, "Invalid or duplicate HTML member");
      return NULL;
    }
    g_hash_table_insert(p->members, g_ref_string_new_intern(key),
                        g_ref_string_new_intern(element));
  }
  return p;
}
void html_page_share(HtmlPage *p, HtmlPage *old) {
  if (!p || !old || p == old || g_atomic_int_get(&p->refs) != 1)
    return;
  if (g_bytes_equal(p->source, old->source)) {
    g_bytes_unref(p->source);
    p->source = g_bytes_ref(old->source);
  }
  if (g_hash_table_size(p->members) != g_hash_table_size(old->members))
    return;
  GHashTableIter it;
  gpointer key, value;
  g_hash_table_iter_init(&it, p->members);
  while (g_hash_table_iter_next(&it, &key, &value))
    if (g_strcmp0(value, g_hash_table_lookup(old->members, key)))
      return;
  g_hash_table_unref(p->members);
  p->members = g_hash_table_ref(old->members);
}
HtmlPage *html_page_pause(HtmlPage *p) {
  HtmlPage *n = g_memdup2(p, sizeof(*p));
  n->refs = 1;
  n->id = g_strdup(p->id);
  n->hash = g_strdup(p->hash);
  n->source = g_bytes_ref(p->source);
  n->members = g_hash_table_ref(p->members);
  n->paused = TRUE;
  return n;
}
HtmlPage *html_page_for_shape(Doc *d, const char *id) {
  if (!d->html_pages)
    return NULL;
  GHashTableIter it;
  gpointer value;
  g_hash_table_iter_init(&it, d->html_pages);
  while (g_hash_table_iter_next(&it, NULL, &value)) {
    HtmlPage *p = value;
    if (g_hash_table_contains(p->members, id))
      return p;
  }
  return NULL;
}
guint html_page_count(Doc *d, HtmlPage *p) {
  guint count = 0;
  GHashTableIter it;
  gpointer id;
  g_hash_table_iter_init(&it, p->members);
  while (g_hash_table_iter_next(&it, &id, NULL))
    count += doc_find(d, id) != NULL;
  return count;
}
gboolean html_page_equal(HtmlPage *a, HtmlPage *b) {
  if (a == b)
    return TRUE;
  if (!a || !b || a->paused != b->paused || a->profile != b->profile ||
      a->x != b->x || a->y != b->y || a->width != b->width ||
      a->height != b->height || a->dpi != b->dpi || strcmp(a->id, b->id) ||
      strcmp(a->hash, b->hash) || !g_bytes_equal(a->source, b->source) ||
      g_hash_table_size(a->members) != g_hash_table_size(b->members))
    return FALSE;
  GHashTableIter it;
  gpointer key, value;
  g_hash_table_iter_init(&it, a->members);
  while (g_hash_table_iter_next(&it, &key, &value))
    if (g_strcmp0(value, g_hash_table_lookup(b->members, key)))
      return FALSE;
  return TRUE;
}
GHashTable *html_pages_copy(GHashTable *pages) {
  if (!pages)
    return NULL;
  GHashTable *copy = registry();
  GHashTableIter it;
  gpointer key, value;
  g_hash_table_iter_init(&it, pages);
  while (g_hash_table_iter_next(&it, &key, &value))
    g_hash_table_insert(copy, g_strdup(key), html_page_ref(value));
  return copy;
}
GHashTable *html_pages_delta(GHashTable *a, GHashTable *b) {
  GHashTable *delta = NULL;
  GHashTableIter it;
  gpointer key, value;
  if (a) {
    g_hash_table_iter_init(&it, a);
    while (g_hash_table_iter_next(&it, &key, &value))
      if (!html_page_equal(value, b ? g_hash_table_lookup(b, key) : NULL)) {
        if (!delta)
          delta = registry();
        g_hash_table_insert(delta, g_strdup(key), html_page_ref(value));
      }
  }
  if (b) {
    g_hash_table_iter_init(&it, b);
    while (g_hash_table_iter_next(&it, &key, &value))
      if (!a || !g_hash_table_contains(a, key)) {
        if (!delta)
          delta = registry();
        g_hash_table_insert(delta, g_strdup(key), NULL);
      }
  }
  return delta;
}
void html_pages_restore(Doc *d, GHashTable *changes) {
  if (!changes)
    return;
  if (!d->html_pages)
    d->html_pages = registry();
  GHashTableIter it;
  gpointer key, value;
  g_hash_table_iter_init(&it, changes);
  while (g_hash_table_iter_next(&it, &key, &value)) {
    if (value)
      g_hash_table_replace(d->html_pages, g_strdup(key), html_page_ref(value));
    else
      g_hash_table_remove(d->html_pages, key);
  }
  if (!g_hash_table_size(d->html_pages))
    g_clear_pointer(&d->html_pages, g_hash_table_unref);
}
gsize html_pages_bytes(GHashTable *pages) {
  gsize bytes = 0;
  if (!pages)
    return 0;
  GHashTableIter it;
  gpointer key, value;
  g_hash_table_iter_init(&it, pages);
  while (g_hash_table_iter_next(&it, &key, &value)) {
    HtmlPage *p = value;
    bytes += strlen(key) + 1 + sizeof(gpointer) * 4;
    if (!p)
      continue;
    bytes += sizeof(*p) + g_bytes_get_size(p->source) + strlen(p->hash) +
             strlen(p->id) + 2;
    GHashTableIter members;
    gpointer id, element;
    g_hash_table_iter_init(&members, p->members);
    while (g_hash_table_iter_next(&members, &id, &element))
      bytes += strlen(id) + strlen(element) + 2 + sizeof(gpointer) * 4;
  }
  return bytes;
}
gsize html_pages_shared_bytes(GHashTable *before, GHashTable *after) {
  if (!before || !after)
    return 0;
  gsize bytes = 0;
  GHashTableIter it;
  gpointer key, value;
  g_hash_table_iter_init(&it, before);
  while (g_hash_table_iter_next(&it, &key, &value)) {
    HtmlPage *a = value, *b = g_hash_table_lookup(after, key);
    if (!a || !b)
      continue;
    if (a->source == b->source)
      bytes += g_bytes_get_size(a->source);
    if (a->members == b->members) {
      GHashTableIter members;
      gpointer id, element;
      g_hash_table_iter_init(&members, a->members);
      while (g_hash_table_iter_next(&members, &id, &element))
        bytes += strlen(id) + strlen(element) + 2 + sizeof(gpointer) * 4;
    }
  }
  return bytes;
}
JsonNode *html_page_json(HtmlPage *p, gboolean source) {
  JsonNode *n = json_object_node();
  JsonObject *o = json_node_get_object(n);
  json_object_set_string_member(o, "id", p->id);
  json_object_set_string_member(o, "profile",
                                p->profile == 2 ? "native-2" : "native-1");
  json_object_set_string_member(o, "source_hash", p->hash);
  json_object_set_boolean_member(o, "paused", p->paused);
  json_object_set_double_member(o, "x", p->x);
  json_object_set_double_member(o, "y", p->y);
  json_object_set_double_member(o, "width", p->width);
  json_object_set_double_member(o, "height", p->height);
  json_object_set_double_member(o, "dpi", p->dpi);
  json_object_set_int_member(o, "generated_object_count",
                             g_hash_table_size(p->members));
  if (source) {
    json_object_set_string_member(o, "source", html_page_source(p));
    JsonObject *members = json_object_new();
    GList *keys = g_hash_table_get_keys(p->members);
    keys = g_list_sort(keys, (GCompareFunc)g_strcmp0);
    for (GList *l = keys; l; l = l->next)
      json_object_set_string_member(members, l->data,
                                    g_hash_table_lookup(p->members, l->data));
    g_list_free(keys);
    json_object_set_object_member(o, "members", members);
  }
  return n;
}
JsonNode *html_pages_summary(Doc *d) {
  JsonNode *n = html_pages_json(d->html_pages, FALSE);
  JsonObject *o = json_node_get_object(n);
  if (d->html_pages) {
    GHashTableIter it;
    gpointer key, value;
    g_hash_table_iter_init(&it, d->html_pages);
    while (g_hash_table_iter_next(&it, &key, &value))
      json_object_set_int_member(json_object_get_object_member(o, key),
                                 "object_count", html_page_count(d, value));
  }
  return n;
}
JsonNode *html_pages_json(GHashTable *pages, gboolean source) {
  JsonNode *n = json_object_node();
  if (!pages)
    return n;
  JsonObject *o = json_node_get_object(n);
  GList *keys = g_hash_table_get_keys(pages);
  keys = g_list_sort(keys, (GCompareFunc)g_strcmp0);
  for (GList *l = keys; l; l = l->next)
    json_object_set_member(
        o, l->data,
        html_page_json(g_hash_table_lookup(pages, l->data), source));
  g_list_free(keys);
  return n;
}
gboolean html_pages_parse(JsonNode *node, GHashTable **out, GError **error) {
  *out = NULL;
  if (!node)
    return TRUE;
  if (!JSON_NODE_HOLDS_OBJECT(node) ||
      json_object_get_size(json_node_get_object(node)) > 32)
    return fail(error, "Invalid HTML pages registry");
  GHashTable *pages = registry(),
             *all = g_hash_table_new(g_str_hash, g_str_equal);
  gsize total = 0;
  JsonObject *o = json_node_get_object(node);
  GList *keys = json_object_get_members(o);
  for (GList *l = keys; l; l = l->next) {
    JsonNode *pn = json_object_get_member(o, l->data);
    if (!JSON_NODE_HOLDS_OBJECT(pn))
      goto invalid;
    JsonObject *p = json_node_get_object(pn);
    JsonNode *mn = json_object_has_member(p, "members")
                       ? json_object_get_member(p, "members")
                       : NULL;
    if ((strcmp(jstr(p, "profile", ""), "native-1") &&
         strcmp(jstr(p, "profile", ""), "native-2")) ||
        !mn || !JSON_NODE_HOLDS_OBJECT(mn) ||
        strcmp(jstr(p, "id", ""), l->data))
      goto invalid;
    JsonArray *objects = json_array_new();
    JsonObject *members = json_node_get_object(mn);
    GList *ids = json_object_get_members(members);
    for (GList *m = ids; m; m = m->next) {
      JsonObject *object = json_object_new();
      json_object_set_string_member(object, "id", m->data);
      json_object_set_string_member(object, "_html_element",
                                    jstr(members, m->data, ""));
      json_array_add_object_element(objects, object);
    }
    g_list_free(ids);
    HtmlPage *page = html_page_new(
        l->data, jstr(p, "source", NULL), objects, jnum(p, "x", NAN),
        jnum(p, "y", NAN), jnum(p, "width", NAN), jnum(p, "height", NAN),
        jnum(p, "dpi", NAN), error);
    json_array_unref(objects);
    if (!page)
      goto invalid;
    page->profile = !strcmp(jstr(p, "profile", ""), "native-2") ? 2 : 1;
    page->paused = jbool(p, "paused", FALSE);
    total += g_bytes_get_size(page->source) - 1;
    if (total > LD_MAX_HTML_TOTAL) {
      html_page_unref(page);
      goto invalid;
    }
    GHashTableIter it;
    gpointer id;
    g_hash_table_iter_init(&it, page->members);
    while (g_hash_table_iter_next(&it, &id, NULL)) {
      if (g_hash_table_contains(all, id)) {
        html_page_unref(page);
        goto invalid;
      }
      g_hash_table_add(all, id);
    }
    GHashTableIter previous;
    gpointer other;
    g_hash_table_iter_init(&previous, pages);
    while (g_hash_table_iter_next(&previous, NULL, &other))
      html_page_share(page, other);
    g_hash_table_insert(pages, g_strdup(l->data), page);
  }
  g_list_free(keys);
  g_hash_table_unref(all);
  if (g_hash_table_size(pages))
    *out = pages;
  else
    g_hash_table_unref(pages);
  return TRUE;
invalid:
  g_list_free(keys);
  g_hash_table_unref(all);
  g_hash_table_unref(pages);
  if (!error || !*error)
    fail(error, "Invalid HTML page metadata");
  return FALSE;
}
