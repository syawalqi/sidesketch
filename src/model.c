#include "ld.h"
#include <errno.h>
#include <fcntl.h>
#include <glib/gstdio.h>
#include <stdarg.h>
#include <sys/file.h>
#include <unistd.h>

GQuark ld_error_quark(void) { return g_quark_from_static_string("sidesketch"); }
gboolean fail(GError **error, const char *format, ...) {
  va_list ap;
  va_start(ap, format);
  char *s = g_strdup_vprintf(format, ap);
  va_end(ap);
  g_set_error_literal(error, LD_ERROR, 1, s);
  g_free(s);
  return FALSE;
}
JsonNode *json_object_node(void) {
  JsonNode *n = json_node_new(JSON_NODE_OBJECT);
  json_node_take_object(n, json_object_new());
  return n;
}
JsonNode *json_array_node(void) {
  JsonNode *n = json_node_new(JSON_NODE_ARRAY);
  json_node_take_array(n, json_array_new());
  return n;
}
JsonNode *json_parse(const char *text, GError **error) {
  JsonParser *p = json_parser_new();
  JsonNode *n = NULL;
  if (json_parser_load_from_data(p, text, -1, error)) {
    JsonNode *root = json_parser_get_root(p);
    if (root)
      n = json_node_ref(root);
    else
      fail(error, "Empty JSON input");
  }
  g_object_unref(p);
  return n;
}
char *json_string(JsonNode *n, gboolean pretty) {
  JsonGenerator *g = json_generator_new();
  json_generator_set_root(g, n);
  json_generator_set_pretty(g, pretty);
  char *s = json_generator_to_data(g, NULL);
  g_object_unref(g);
  return s;
}
static JsonNode *member(JsonObject *o, const char *k) {
  return json_object_has_member(o, k) ? json_object_get_member(o, k) : NULL;
}
/* Parse/validate the complete input, but discard large array payloads as each
 * element arrives. Used only where callers need metadata, never document data.
 * String arrays remain available for deleted IDs and selection metadata. */
static void metadata_element(JsonParser *parser, JsonArray *array, gint index,
                             gpointer data) {
  guint length = json_array_get_length(array);
  if (!length)
    return;
  JsonNode *node = json_array_get_element(array, length - 1);
  if (JSON_NODE_HOLDS_VALUE(node) &&
      json_node_get_value_type(node) == G_TYPE_STRING)
    return;
  GHashTable *revisions = data;
  if (revisions && JSON_NODE_HOLDS_OBJECT(node)) {
    JsonObject *o = json_node_get_object(node);
    if (json_object_has_member(o, "id") &&
        json_object_has_member(o, "revision")) {
      JsonNode *id = json_object_get_member(o, "id"),
               *revision = json_object_get_member(o, "revision");
      if (JSON_NODE_HOLDS_VALUE(id) &&
          json_node_get_value_type(id) == G_TYPE_STRING &&
          JSON_NODE_HOLDS_VALUE(revision) &&
          (json_node_get_value_type(revision) == G_TYPE_INT64 ||
           json_node_get_value_type(revision) == G_TYPE_DOUBLE)) {
        guint64 *value = g_new(guint64, 1);
        *value = json_node_get_int(revision);
        g_hash_table_replace(revisions, g_strdup(json_node_get_string(id)),
                             value);
      }
    }
  }
  json_array_remove_element(array, length - 1);
}
JsonNode *json_parse_metadata(const char *text, GHashTable *revisions,
                              GError **error) {
  JsonParser *parser = json_parser_new();
  g_signal_connect(parser, "array-element", G_CALLBACK(metadata_element),
                   revisions);
  JsonNode *result = NULL;
  if (json_parser_load_from_data(parser, text, -1, error)) {
    JsonNode *root = json_parser_get_root(parser);
    if (root)
      result = json_node_ref(root);
    else
      fail(error, "Empty JSON input");
  }
  g_object_unref(parser);
  return result;
}
const char *jstr(JsonObject *o, const char *k, const char *f) {
  JsonNode *n = member(o, k);
  return n && JSON_NODE_HOLDS_VALUE(n) &&
                 json_node_get_value_type(n) == G_TYPE_STRING
             ? json_node_get_string(n)
             : f;
}
double jnum(JsonObject *o, const char *k, double f) {
  JsonNode *n = member(o, k);
  if (!n || !JSON_NODE_HOLDS_VALUE(n))
    return f;
  GType t = json_node_get_value_type(n);
  return t == G_TYPE_DOUBLE || t == G_TYPE_INT64 ? json_node_get_double(n) : f;
}
gboolean jbool(JsonObject *o, const char *k, gboolean f) {
  JsonNode *n = member(o, k);
  return n && JSON_NODE_HOLDS_VALUE(n) &&
                 json_node_get_value_type(n) == G_TYPE_BOOLEAN
             ? json_node_get_boolean(n)
             : f;
}
void shape_string_set(char **field, const char *value) {
  char *next = g_ref_string_new_intern(value);
  if (*field)
    g_ref_string_release(*field);
  *field = next;
}
void shape_string_take(char **field, char *value) {
  shape_string_set(field, value);
  g_free(value);
}
ShapeLayout *shape_layout_ref(ShapeLayout *l) {
  if (l)
    g_atomic_int_inc(&l->refs);
  return l;
}
void shape_layout_unref(ShapeLayout *l) {
  if (!l || !g_atomic_int_dec_and_test(&l->refs))
    return;
  if (l->photo_id)
    g_ref_string_release(l->photo_id);
  if (l->title_id)
    g_ref_string_release(l->title_id);
  if (l->price_id)
    g_ref_string_release(l->price_id);
  if (l->quantity_id)
    g_ref_string_release(l->quantity_id);
  if (l->badge_id)
    g_ref_string_release(l->badge_id);
  if (l->template_id)
    g_ref_string_release(l->template_id);
  g_free(l);
}
ShapeLayout *shape_layout_card_new(double padding, double gap,
                                   const char *photo_id, const char *title_id,
                                   const char *price_id,
                                   const char *quantity_id,
                                   const char *badge_id, double badge_offset_x,
                                   double badge_offset_y) {
  ShapeLayout *l = g_new0(ShapeLayout, 1);
  l->refs = 1;
  l->kind = SHAPE_LAYOUT_CARD_STACK;
  l->padding = padding;
  l->gap = gap;
  shape_string_set(&l->photo_id, photo_id ? photo_id : "");
  shape_string_set(&l->title_id, title_id ? title_id : "");
  shape_string_set(&l->price_id, price_id ? price_id : "");
  shape_string_set(&l->quantity_id, quantity_id ? quantity_id : "");
  shape_string_set(&l->badge_id, badge_id ? badge_id : "");
  l->badge_offset_x = badge_offset_x;
  l->badge_offset_y = badge_offset_y;
  shape_string_set(&l->template_id, "");
  return l;
}
ShapeLayout *shape_layout_shared_new(const char *template_id) {
  ShapeLayout *l = g_new0(ShapeLayout, 1);
  l->refs = 1;
  l->kind = SHAPE_LAYOUT_SHARED_INSTANCE;
  shape_string_set(&l->photo_id, "");
  shape_string_set(&l->title_id, "");
  shape_string_set(&l->price_id, "");
  shape_string_set(&l->quantity_id, "");
  shape_string_set(&l->badge_id, "");
  shape_string_set(&l->template_id, template_id ? template_id : "");
  return l;
}
gboolean shape_layout_equal(const ShapeLayout *a, const ShapeLayout *b) {
  if (a == b)
    return TRUE;
  if (!a || !b || a->kind != b->kind)
    return FALSE;
  if (a->kind == SHAPE_LAYOUT_CARD_STACK)
    return a->padding == b->padding && a->gap == b->gap &&
           a->badge_offset_x == b->badge_offset_x &&
           a->badge_offset_y == b->badge_offset_y &&
           !strcmp(a->photo_id, b->photo_id) &&
           !strcmp(a->title_id, b->title_id) &&
           !strcmp(a->price_id, b->price_id) &&
           !strcmp(a->quantity_id, b->quantity_id) &&
           !strcmp(a->badge_id, b->badge_id);
  if (a->kind == SHAPE_LAYOUT_SHARED_INSTANCE)
    return !strcmp(a->template_id, b->template_id);
  return TRUE;
}
static void shape_layout_json(const ShapeLayout *l, JsonObject *o) {
  if (!l)
    return;
  JsonObject *lo = json_object_new();
  if (l->kind == SHAPE_LAYOUT_CARD_STACK) {
    json_object_set_string_member(lo, "kind", "card_stack");
    json_object_set_double_member(lo, "padding", l->padding);
    json_object_set_double_member(lo, "gap", l->gap);
    JsonObject *m = json_object_new();
    json_object_set_string_member(m, "photo", l->photo_id);
    json_object_set_string_member(m, "title", l->title_id);
    json_object_set_string_member(m, "price", l->price_id);
    json_object_set_string_member(m, "quantity", l->quantity_id);
    if (*l->badge_id)
      json_object_set_string_member(m, "badge", l->badge_id);
    json_object_set_object_member(lo, "members", m);
    if (*l->badge_id) {
      json_object_set_double_member(lo, "badge_offset_x", l->badge_offset_x);
      json_object_set_double_member(lo, "badge_offset_y", l->badge_offset_y);
    }
  } else if (l->kind == SHAPE_LAYOUT_SHARED_INSTANCE) {
    json_object_set_string_member(lo, "kind", "shared_instance");
    json_object_set_string_member(lo, "template_id", l->template_id);
  }
  json_object_set_object_member(o, "layout", lo);
}
static gboolean strict_num_member(JsonObject *o, const char *key,
                                  double fallback, double *out,
                                  GError **error) {
  JsonNode *n = member(o, key);
  if (!n) {
    *out = fallback;
    return TRUE;
  }
  if (!JSON_NODE_HOLDS_VALUE(n) ||
      (json_node_get_value_type(n) != G_TYPE_DOUBLE &&
       json_node_get_value_type(n) != G_TYPE_INT64))
    return fail(error, "layout.%s must be a number", key);
  double v = json_node_get_double(n);
  if (!isfinite(v))
    return fail(error, "layout.%s must be finite", key);
  *out = v;
  return TRUE;
}
static gboolean shape_layout_parse(JsonNode *node, ShapeLayout **out,
                                   GError **error) {
  *out = NULL;
  if (!node || JSON_NODE_HOLDS_NULL(node))
    return TRUE;
  if (!JSON_NODE_HOLDS_OBJECT(node))
    return fail(error, "layout must be an object or null");
  JsonObject *lo = json_node_get_object(node);
  const char *kind = jstr(lo, "kind", "");
  if (!strcmp(kind, "card_stack")) {
    double padding = 0, gap = 0, bx = 8, by = 8;
    if (!strict_num_member(lo, "padding", 12, &padding, error) ||
        !strict_num_member(lo, "gap", 8, &gap, error) ||
        !strict_num_member(lo, "badge_offset_x", 8, &bx, error) ||
        !strict_num_member(lo, "badge_offset_y", 8, &by, error))
      return FALSE;
    if (padding < 0 || padding > 200 || gap < 0 || gap > 200 || bx < -200 ||
        bx > 200 || by < -200 || by > 200)
      return fail(error,
                  "card_stack padding/gap must be in [0, 200] and badge "
                  "offsets in [-200, 200]");
    JsonNode *mn = member(lo, "members");
    if (!mn || !JSON_NODE_HOLDS_OBJECT(mn))
      return fail(error, "card_stack requires a members object");
    JsonObject *m = json_node_get_object(mn);
    const char *photo = jstr(m, "photo", ""), *title = jstr(m, "title", ""),
               *price = jstr(m, "price", ""),
               *quantity = jstr(m, "quantity", ""),
               *badge = jstr(m, "badge", "");
    if (!*photo || !*title || !*price || !*quantity || strlen(photo) > 128 ||
        strlen(title) > 128 || strlen(price) > 128 || strlen(quantity) > 128 ||
        strlen(badge) > 128)
      return fail(error,
                  "card_stack requires non-empty photo, title, price, and "
                  "quantity member IDs");
    *out = shape_layout_card_new(padding, gap, photo, title, price, quantity,
                                 badge, bx, by);
    return TRUE;
  }
  if (!strcmp(kind, "shared_instance")) {
    const char *tid = jstr(lo, "template_id", "");
    if (!*tid || strlen(tid) > 128)
      return fail(error, "shared_instance requires non-empty template_id");
    *out = shape_layout_shared_new(tid);
    return TRUE;
  }
  return fail(error, "Unknown layout kind: %s", kind);
}
Shape *shape_new(const char *type, double x, double y, double w, double h) {
  Shape *s = g_new0(Shape, 1);
  shape_string_take(&s->id, g_uuid_string_random());
  shape_string_set(&s->type, type);
  shape_string_set(&s->label, "");
  shape_string_set(&s->stroke, "#83baff");
  shape_string_set(&s->fill, !strcmp(type, "frame") ? "#ffffff" : "none");
  shape_string_set(&s->parent, "");
  shape_string_set(&s->screen, "");
  shape_string_set(&s->action, "");
  shape_string_set(&s->target, "");
  shape_string_set(&s->role, "");
  shape_string_set(&s->from, "");
  shape_string_set(&s->to, "");
  s->x = x;
  s->y = y;
  s->w = w;
  s->h = h;
  s->width = 2;
  s->rev = 1;
  shape_string_set(&s->font, "Sans");
  shape_string_set(&s->text_color, "auto");
  shape_string_set(&s->align, !strcmp(type, "text") ? "left" : "center");
  shape_string_set(&s->valign, !strcmp(type, "text") ? "top" : "center");
  shape_string_set(&s->fit, !strcmp(type, "text") ? "wrap" : "shrink");
  s->font_size = 14;
  s->padding = !strcmp(type, "text") ? 0 : 4;
  s->fill_opacity = !strcmp(type, "frame") ? 1 : .16;
  s->line_height = 1;
  s->points = g_array_new(FALSE, FALSE, sizeof(Point));
  return s;
}
void shape_free(Shape *s) {
  if (!s)
    return;
  g_clear_pointer(&s->encoded, g_bytes_unref);
  g_clear_pointer(&s->encoded_source, g_bytes_unref);
  visual_unref(s->visual);
  visual_unref(s->encoded_visual);
  shape_layout_unref(s->layout);
  shape_layout_unref(s->encoded_layout);
  g_ref_string_release(s->id);
  g_ref_string_release(s->type);
  g_ref_string_release(s->label);
  g_ref_string_release(s->stroke);
  g_ref_string_release(s->fill);
  g_ref_string_release(s->parent);
  g_ref_string_release(s->screen);
  g_ref_string_release(s->action);
  g_ref_string_release(s->target);
  g_ref_string_release(s->role);
  g_ref_string_release(s->from);
  g_ref_string_release(s->to);
  g_ref_string_release(s->font);
  g_ref_string_release(s->text_color);
  g_ref_string_release(s->align);
  g_ref_string_release(s->valign);
  g_ref_string_release(s->fit);
  g_array_unref(s->points);
  g_free(s);
}
static void shape_style(JsonObject *o, const Shape *s, gboolean defaults) {
#define OPTIONAL_STR(k, default_value)                                         \
  if (defaults || strcmp(s->k, default_value))                                 \
  json_object_set_string_member(o, #k, s->k)
#define OPTIONAL_NUM(k, default_value)                                         \
  if (defaults || s->k != (default_value))                                     \
  json_object_set_double_member(o, #k, s->k)
  OPTIONAL_STR(font, "Sans");
  OPTIONAL_STR(text_color, "auto");
  OPTIONAL_STR(align, !strcmp(s->type, "text") ? "left" : "center");
  OPTIONAL_STR(valign, !strcmp(s->type, "text") ? "top" : "center");
  OPTIONAL_STR(fit, !strcmp(s->type, "text") ? "wrap" : "shrink");
  OPTIONAL_NUM(font_size, 14);
  OPTIONAL_NUM(padding, !strcmp(s->type, "text") ? 0 : 4);
  OPTIONAL_NUM(fill_opacity, .16);
  OPTIONAL_NUM(line_height, 1);
  if (defaults || s->bold)
    json_object_set_boolean_member(o, "bold", s->bold);
#undef OPTIONAL_STR
#undef OPTIONAL_NUM
}
static void shape_prototype_json(JsonObject *o, const Shape *s, gboolean defaults) {
  if (defaults || *s->screen)
    json_object_set_string_member(o, "screen", s->screen);
  if (defaults || s->prototype_start)
    json_object_set_boolean_member(o, "prototype_start", s->prototype_start);
  if (*s->action) {
    JsonObject *interaction = json_object_new();
    json_object_set_string_member(interaction, "action", s->action);
    if (*s->target)
      json_object_set_string_member(interaction, "target", s->target);
    json_object_set_object_member(o, "interaction", interaction);
  } else if (defaults)
    json_object_set_null_member(o, "interaction");
}
JsonNode *shape_json(const Shape *s) {
  JsonNode *n = json_object_node();
  JsonObject *o = json_node_get_object(n);
#define STR(k) json_object_set_string_member(o, #k, s->k)
#define NUM(k) json_object_set_double_member(o, #k, s->k)
  STR(id);
  STR(type);
  STR(label);
  STR(stroke);
  STR(fill);
  STR(parent);
  STR(from);
  STR(to);
  shape_style(o, s, FALSE);
  shape_prototype_json(o, s, FALSE);
  if (*s->role)
    json_object_set_string_member(o, "role", s->role);
  shape_layout_json(s->layout, o);
  visual_json(s->visual, o);
  NUM(x);
  NUM(y);
  NUM(w);
  NUM(h);
  NUM(width);
#undef STR
#undef NUM
  json_object_set_int_member(o, "revision", s->rev);
  json_object_set_boolean_member(o, "dashed", s->dashed);
  json_object_set_boolean_member(o, "elbow", s->elbow);
  JsonArray *a = json_array_new();
  for (guint i = 0; i < s->points->len; i++) {
    Point p = g_array_index(s->points, Point, i);
    JsonArray *pnt = json_array_new();
    json_array_add_double_element(pnt, p.x);
    json_array_add_double_element(pnt, p.y);
    json_array_add_array_element(a, pnt);
  }
  json_object_set_array_member(o, "points", a);
  return n;
}
static gboolean color_valid(const char *c, gboolean fill) {
  if (fill && !strcmp(c, "none"))
    return TRUE;
  if (strlen(c) != 7 || c[0] != '#')
    return FALSE;
  for (int i = 1; i < 7; i++)
    if (!g_ascii_isxdigit(c[i]))
      return FALSE;
  return TRUE;
}
static gboolean coord(double x) { return isfinite(x) && fabs(x) <= 1000000; }
Shape *shape_parse(JsonObject *o, GError **error) {
  const char *numbers[] = {"x",           "y",       "w",
                           "h",           "width",   "revision",
                           "font_size",   "padding", "fill_opacity",
                           "line_height", NULL};
  for (int k = 0; numbers[k]; k++) {
    JsonNode *n = member(o, numbers[k]);
    if (n && (!JSON_NODE_HOLDS_VALUE(n) ||
              (json_node_get_value_type(n) != G_TYPE_DOUBLE &&
               json_node_get_value_type(n) != G_TYPE_INT64))) {
      fail(error, "%s must be a number", numbers[k]);
      return NULL;
    }
  }
  const char *booleans[] = {"dashed", "elbow", "bold", "prototype_start", NULL};
  for (int i = 0; booleans[i]; i++) {
    JsonNode *n = member(o, booleans[i]);
    if (n && (!JSON_NODE_HOLDS_VALUE(n) ||
              json_node_get_value_type(n) != G_TYPE_BOOLEAN)) {
      fail(error, "%s must be boolean", booleans[i]);
      return NULL;
    }
  }
  const char *strings[] = {"id",     "label", "stroke", "fill",       "parent",
                           "from",   "to",    "font",   "text_color", "align",
                           "valign", "fit", "screen", "role", NULL};
  for (int i = 0; strings[i]; i++) {
    JsonNode *n = member(o, strings[i]);
    if (n && (!JSON_NODE_HOLDS_VALUE(n) ||
              json_node_get_value_type(n) != G_TYPE_STRING)) {
      fail(error, "%s must be a string", strings[i]);
      return NULL;
    }
  }
  const char *type = jstr(o, "type", "");
  const char *types[] = {"rectangle", "rounded", "ellipse", "triangle",
                         "diamond",   "hexagon", "line",    "arrow",
                         "pen",       "text",    "vector", "frame", NULL};
  gboolean valid = FALSE;
  for (int i = 0; types[i]; i++)
    if (!strcmp(type, types[i]))
      valid = TRUE;
  if (!valid) {
    fail(error, "Unknown shape type: %s", type);
    return NULL;
  }
  Shape *s = shape_new(type, jnum(o, "x", 0), jnum(o, "y", 0),
                       jnum(o, "w", 160), jnum(o, "h", 100));
  const char *id = jstr(o, "id", NULL);
  if (id) {
    shape_string_set(&s->id, id);
  }
#undef READ
#define READ(k, f)                                                             \
  do {                                                                         \
    g_ref_string_release(s->k);                                                \
    s->k = g_ref_string_new_intern(jstr(o, #k, f));                            \
  } while (0)
  READ(label, "");
  READ(stroke, "#83baff");
  READ(fill, !strcmp(type, "frame") ? "#ffffff" : "none");
  READ(parent, "");
  READ(screen, "");
  READ(role, "");
  READ(from, "");
  READ(to, "");
  READ(font, "Sans");
  READ(text_color, "auto");
  READ(align, !strcmp(type, "text") ? "left" : "center");
  READ(valign, !strcmp(type, "text") ? "top" : "center");
  READ(fit, !strcmp(type, "text") ? "wrap" : "shrink");
#undef READ
  if (!isfinite(jnum(o, "revision", 1)) || jnum(o, "revision", 1) < 1 ||
      jnum(o, "revision", 1) > 9007199254740991. ||
      floor(jnum(o, "revision", 1)) != jnum(o, "revision", 1)) {
    shape_free(s);
    fail(error, "Invalid object revision");
    return NULL;
  }
  s->font_size = jnum(o, "font_size", 14);
  s->padding = jnum(o, "padding", !strcmp(type, "text") ? 0 : 4);
  s->fill_opacity = jnum(o, "fill_opacity", !strcmp(type, "frame") ? 1 : .16);
  s->line_height = jnum(o, "line_height", 1);
  s->bold = jbool(o, "bold", FALSE);
  s->prototype_start = jbool(o, "prototype_start", FALSE);
  JsonNode *interaction = member(o, "interaction");
  if (interaction && !JSON_NODE_HOLDS_NULL(interaction)) {
    if (!JSON_NODE_HOLDS_OBJECT(interaction)) {
      fail(error, "interaction must be an object or null");
      goto bad;
    }
    JsonObject *io = json_node_get_object(interaction);
    JsonNode *action = member(io, "action"), *target = member(io, "target");
    if (!action || !JSON_NODE_HOLDS_VALUE(action) ||
        json_node_get_value_type(action) != G_TYPE_STRING ||
        (target && (!JSON_NODE_HOLDS_VALUE(target) ||
                    json_node_get_value_type(target) != G_TYPE_STRING)) ||
        (strcmp(jstr(io, "action", ""), "navigate") &&
         strcmp(jstr(io, "action", ""), "back")) ||
        (!strcmp(jstr(io, "action", ""), "navigate") &&
         !*jstr(io, "target", "")) ||
        (!strcmp(jstr(io, "action", ""), "back") &&
         *jstr(io, "target", "")) || strlen(jstr(io, "target", "")) > 128) {
      fail(error, "Invalid click interaction");
      goto bad;
    }
    shape_string_set(&s->action, jstr(io, "action", ""));
    shape_string_set(&s->target, jstr(io, "target", ""));
  }
  if (strlen(s->screen) > 128) {
    fail(error, "screen id exceeds 128 bytes");
    goto bad;
  }
  if (strlen(s->role) > 64 || !g_utf8_validate(s->role, -1, NULL)) {
    fail(error, "role must be valid UTF-8 of at most 64 bytes");
    goto bad;
  }
  if (!shape_layout_parse(member(o, "layout"), &s->layout, error))
    goto bad;
  if (shape_is_frame(s) && s->layout) {
    fail(error, "frame shapes cannot carry a layout relationship");
    goto bad;
  }
  if (shape_is_frame(s)) {
    if (*s->screen) {
      fail(error, "frame shapes cannot set screen (frames cannot nest)");
      goto bad;
    }
    if (*s->parent) {
      fail(error, "frame shapes cannot set parent (frames cannot be grouped)");
      goto bad;
    }
    if (*s->action) {
      fail(error,
           "frame shapes cannot set interaction (attach interactions to "
           "controls inside a screen)");
      goto bad;
    }
  } else if (s->prototype_start) {
    fail(error, "prototype_start is only allowed on frame shapes (not %s)",
         s->type);
    goto bad;
  }
  if (!isfinite(s->font_size) || s->font_size < 10 || s->font_size > 200 ||
      !isfinite(s->padding) || s->padding < 0 || s->padding > 100 ||
      !isfinite(s->fill_opacity) || s->fill_opacity < 0 ||
      s->fill_opacity > 1 || !isfinite(s->line_height) || s->line_height < .5 ||
      s->line_height > 4 || !*s->font || strlen(s->font) > 128 ||
      !g_utf8_validate(s->font, -1, NULL) ||
      (strcmp(s->text_color, "auto") && !color_valid(s->text_color, FALSE)) ||
      (strcmp(s->align, "left") && strcmp(s->align, "center") &&
       strcmp(s->align, "right")) ||
      (strcmp(s->valign, "top") && strcmp(s->valign, "center") &&
       strcmp(s->valign, "bottom")) ||
      (strcmp(s->fit, "wrap") && strcmp(s->fit, "shrink"))) {
    shape_free(s);
    fail(error, "Invalid typography or fill opacity");
    return NULL;
  }
  s->width = jnum(o, "width", 2);
  s->rev = (guint64)MAX(1, jnum(o, "revision", 1));
  s->dashed = jbool(o, "dashed", FALSE);
  s->elbow = jbool(o, "elbow", FALSE);
  if (!coord(s->x) || !coord(s->y) || !coord(s->w) || !coord(s->h) ||
      !coord(s->x + s->w) || !coord(s->y + s->h) || !isfinite(s->width) ||
      s->width < .5 || s->width > 32 || !color_valid(s->stroke, FALSE) ||
      !color_valid(s->fill, TRUE) || !g_utf8_validate(s->label, -1, NULL) ||
      strlen(s->label) > 16384 || !*s->id || strlen(s->id) > 128 ||
      strlen(s->parent) > 128 || strlen(s->from) > 128 || strlen(s->to) > 128) {
    fail(error, "Invalid shape geometry, color, label, or identifier");
    goto bad;
  }
  if (strcmp(type, "line") && strcmp(type, "arrow") && strcmp(type, "pen") &&
      (s->w < 1 || s->h < 1)) {
    fail(error, "Shape width and height must be positive");
    goto bad;
  }
  JsonNode *pts = member(o, "points");
  if (pts) {
    if (!JSON_NODE_HOLDS_ARRAY(pts) ||
        json_array_get_length(json_node_get_array(pts)) > 10000) {
      fail(error, "points must be an array of at most 10000 points");
      goto bad;
    }
    JsonArray *a = json_node_get_array(pts);
    for (guint i = 0; i < json_array_get_length(a); i++) {
      JsonNode *pn = json_array_get_element(a, i);
      if (!JSON_NODE_HOLDS_ARRAY(pn) ||
          json_array_get_length(json_node_get_array(pn)) != 2) {
        fail(error, "Each point requires two numbers");
        goto bad;
      }
      JsonArray *p = json_node_get_array(pn);
      JsonNode *nx = json_array_get_element(p, 0),
               *ny = json_array_get_element(p, 1);
      if (!JSON_NODE_HOLDS_VALUE(nx) || !JSON_NODE_HOLDS_VALUE(ny) ||
          (json_node_get_value_type(nx) != G_TYPE_DOUBLE &&
           json_node_get_value_type(nx) != G_TYPE_INT64) ||
          (json_node_get_value_type(ny) != G_TYPE_DOUBLE &&
           json_node_get_value_type(ny) != G_TYPE_INT64)) {
        fail(error, "Point coordinates must be numbers");
        goto bad;
      }
      Point v = {json_node_get_double(nx), json_node_get_double(ny)};
      if (!coord(v.x) || !coord(v.y)) {
        fail(error, "Point outside coordinate limits");
        goto bad;
      }
      g_array_append_val(s->points, v);
    }
  }
  GError *visual_error = NULL;
  s->visual = visual_parse(o, &visual_error);
  if (visual_error) {
    g_propagate_error(error, visual_error);
    goto bad;
  }
  if (!strcmp(type, "vector") && !visual_has_vector(s->visual)) {
    fail(error, "Vector shape requires geometry");
    goto bad;
  }
  if (visual_has_vector(s->visual)) {
    if (*s->label) {
      fail(error, "Vector icons use separate text objects for labels");
      goto bad;
    }
    double x, y, w, h;
    visual_vector_bounds(s->visual, s->x, s->y, s->w, s->h, &x, &y, &w, &h);
    if (!coord(x) || !coord(y) || !coord(x + w) || !coord(y + h)) {
      fail(error, "Vector ink exceeds native coordinate limits");
      goto bad;
    }
  }
  return s;
bad:
  shape_free(s);
  return NULL;
}
Shape *shape_clone(const Shape *s) {
  Shape *r = g_memdup2(s, sizeof(*s));
  r->encoded = NULL;
  r->encoded_source = NULL;
  r->encoded_visual = NULL;
  r->encoded_layout = NULL;
  r->visual = visual_ref(s->visual);
  r->layout = shape_layout_ref(s->layout);
#define COPY(k) r->k = g_ref_string_acquire(s->k)
  COPY(id);
  COPY(type);
  COPY(label);
  COPY(stroke);
  COPY(fill);
  COPY(parent);
  COPY(screen);
  COPY(action);
  COPY(target);
  COPY(role);
  COPY(from);
  COPY(to);
  COPY(font);
  COPY(text_color);
  COPY(align);
  COPY(valign);
  COPY(fit);
#undef COPY
  r->points = g_array_sized_new(FALSE, FALSE, sizeof(Point), s->points->len);
  g_array_append_vals(r->points, s->points->data, s->points->len);
  return r;
}
void shape_detach_geometry(Doc *d, Shape *s) {
  if (!strcmp(s->type, "line") || !strcmp(s->type, "arrow")) {
    Point a, b;
    shape_endpoints(d, s, &a, &b);
    s->x = a.x;
    s->y = a.y;
    s->w = b.x - a.x;
    s->h = b.y - a.y;
  }
}
static void history_free(History *h) {
  g_free(h->before);
  g_free(h->after);
  g_free(h->actor);
  g_clear_pointer(&h->html_before, g_hash_table_unref);
  g_clear_pointer(&h->html_after, g_hash_table_unref);
  g_free(h);
}
static void clear_queue(GQueue *q) {
  while (!g_queue_is_empty(q))
    history_free(g_queue_pop_head(q));
}
Doc *doc_new(const char *name) {
  Doc *d = g_new0(Doc, 1);
  d->id = g_uuid_string_random();
  d->name = g_strdup(name);
  GDateTime *now = g_date_time_new_now_utc();
  d->created = g_date_time_format_iso8601(now);
  g_date_time_unref(now);
  d->shapes = g_ptr_array_new_with_free_func((GDestroyNotify)shape_free);
  d->runtime_owner = d;
  d->lock_fd = -1;
  d->format = 1;
  return d;
}
void doc_free(Doc *d) {
  if (!d)
    return;
  if (d->lock_fd >= 0)
    close(d->lock_fd);
  g_free(d->id);
  g_free(d->name);
  g_free(d->path);
  g_free(d->created);
  g_clear_pointer(&d->html_pages, g_hash_table_unref);
  g_clear_pointer(&d->frames, g_ptr_array_unref);
  g_clear_pointer(&d->explicit_geometry, g_hash_table_unref);
  g_clear_pointer(&d->deleted, g_hash_table_unref);
  if (d->staged)
    g_hash_table_unref(d->staged);
  if (d->reordered)
    g_hash_table_unref(d->reordered);
  if (d->by_id)
    g_hash_table_unref(d->by_id);
  if (d->positions)
    g_hash_table_unref(d->positions);
  if (d->groups)
    g_hash_table_unref(d->groups);
  g_clear_pointer(&d->layout_by_member, g_hash_table_unref);
  g_clear_pointer(&d->layout_by_group, g_hash_table_unref);
  g_clear_pointer(&d->shared_by_template, g_hash_table_unref);
  g_clear_pointer(&d->shared_by_template_group, g_hash_table_unref);
  g_ptr_array_unref(d->shapes);
  clear_queue(&d->undo);
  clear_queue(&d->redo);
  g_free(d);
}
static void layout_index_add_list(GHashTable *tbl, const char *key, Shape *val) {
  GPtrArray *arr = g_hash_table_lookup(tbl, key);
  if (!arr) {
    arr = g_ptr_array_new();
    g_hash_table_insert(tbl, (gpointer)key, arr);
  }
  g_ptr_array_add(arr, val);
}
void doc_reindex(Doc *d) {
  if (d->runtime_owner != d)
    return;
  if (!d->by_id)
    d->by_id = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  if (!d->positions)
    d->positions = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  if (!d->groups)
    d->groups = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                                      (GDestroyNotify)g_ptr_array_unref);
  g_hash_table_remove_all(d->by_id);
  g_hash_table_remove_all(d->positions);
  g_hash_table_remove_all(d->groups);
  d->frame_count = 0;
  if (d->frames)
    g_ptr_array_set_size(d->frames, 0);
  gboolean any_layout = FALSE;
  for (guint i = 0; i < d->shapes->len; i++) {
    Shape *shape = g_ptr_array_index(d->shapes, i);
    if (shape->layout)
      any_layout = TRUE;
    if (shape_is_frame(shape)) {
      d->frame_count++;
      if (!d->frames)
        d->frames = g_ptr_array_new();
      g_ptr_array_add(d->frames, shape);
    }
    g_hash_table_insert(d->by_id, g_strdup(shape->id), shape);
    g_hash_table_insert(d->positions, g_strdup(shape->id),
                        GUINT_TO_POINTER(i + 1));
    if (*shape->parent) {
      GPtrArray *members = g_hash_table_lookup(d->groups, shape->parent);
      if (!members) {
        members = g_ptr_array_new();
        g_hash_table_insert(d->groups, g_strdup(shape->parent), members);
      }
      g_ptr_array_add(members, shape);
    }
  }
  d->has_layouts = any_layout;
  if (any_layout && !d->staged) {
    if (!d->layout_by_member)
      d->layout_by_member = g_hash_table_new(g_str_hash, g_str_equal);
    else
      g_hash_table_remove_all(d->layout_by_member);
    if (!d->layout_by_group)
      d->layout_by_group = g_hash_table_new(g_str_hash, g_str_equal);
    else
      g_hash_table_remove_all(d->layout_by_group);
    if (!d->shared_by_template)
      d->shared_by_template = g_hash_table_new_full(
          g_str_hash, g_str_equal, NULL, (GDestroyNotify)g_ptr_array_unref);
    else
      g_hash_table_remove_all(d->shared_by_template);
    if (!d->shared_by_template_group)
      d->shared_by_template_group = g_hash_table_new_full(
          g_str_hash, g_str_equal, NULL, (GDestroyNotify)g_ptr_array_unref);
    else
      g_hash_table_remove_all(d->shared_by_template_group);
    for (guint i = 0; i < d->shapes->len; i++) {
      Shape *s = d->shapes->pdata[i];
      if (!s->layout)
        continue;
      if (s->layout->kind == SHAPE_LAYOUT_CARD_STACK) {
        const ShapeLayout *l = s->layout;
        g_hash_table_insert(d->layout_by_member, s->id, s);
        const char *mids[5] = {l->photo_id, l->title_id, l->price_id,
                               l->quantity_id, l->badge_id};
        for (int k = 0; k < 5; k++)
          if (*mids[k])
            g_hash_table_insert(d->layout_by_member, (gpointer)mids[k], s);
        if (*s->parent)
          g_hash_table_insert(d->layout_by_group, s->parent, s);
      } else if (s->layout->kind == SHAPE_LAYOUT_SHARED_INSTANCE) {
        g_hash_table_insert(d->layout_by_member, s->id, s);
        if (*s->parent) {
          g_hash_table_insert(d->layout_by_group, s->parent, s);
          GPtrArray *ig = g_hash_table_lookup(d->groups, s->parent);
          for (guint j = 0; ig && j < ig->len; j++)
            g_hash_table_insert(d->layout_by_member,
                                ((Shape *)ig->pdata[j])->id, s);
        }
        if (*s->layout->template_id) {
          layout_index_add_list(d->shared_by_template, s->layout->template_id,
                                s);
          Shape *tpl = g_hash_table_lookup(d->by_id, s->layout->template_id);
          if (tpl && *tpl->parent)
            layout_index_add_list(d->shared_by_template_group, tpl->parent, s);
        }
      }
    }
  } else {
    if (d->layout_by_member)
      g_hash_table_remove_all(d->layout_by_member);
    if (d->layout_by_group)
      g_hash_table_remove_all(d->layout_by_group);
    if (d->shared_by_template)
      g_hash_table_remove_all(d->shared_by_template);
    if (d->shared_by_template_group)
      g_hash_table_remove_all(d->shared_by_template_group);
  }
  d->indexed_shapes = d->shapes;
  d->indexed_count = d->shapes->len;
}
static void ensure_index(Doc *d) {
  if (d->runtime_owner == d && (!d->by_id || d->indexed_shapes != d->shapes ||
                                d->indexed_count != d->shapes->len))
    doc_reindex(d);
}
Shape *doc_find(Doc *d, const char *id) {
  if (!d || !id || !*id)
    return NULL;
  if (d->runtime_owner == d) {
    ensure_index(d);
    return g_hash_table_lookup(d->by_id, id);
  }
  /* Non-owning export/drag views must not borrow their parent's index. */
  for (guint i = 0; i < d->shapes->len; i++) {
    Shape *shape = g_ptr_array_index(d->shapes, i);
    if (!strcmp(shape->id, id))
      return shape;
  }
  return NULL;
}
GPtrArray *doc_group(Doc *d, const char *id) {
  ensure_index(d);
  return d->runtime_owner == d ? g_hash_table_lookup(d->groups, id) : NULL;
}
static gboolean shape_equal(const Shape *a, const Shape *b) {
  if (a == b)
    return TRUE;
  if (!a || !b)
    return FALSE;
  if (!visual_equal(a->visual, b->visual) ||
      !shape_layout_equal(a->layout, b->layout))
    return FALSE;
#define SAME(k)                                                                \
  if (a->k != b->k)                                                            \
  return FALSE
  SAME(x);
  SAME(y);
  SAME(w);
  SAME(h);
  SAME(width);
  SAME(rev);
  SAME(dashed);
  SAME(elbow);
  SAME(font_size);
  SAME(padding);
  SAME(fill_opacity);
  SAME(line_height);
  SAME(bold);
  SAME(prototype_start);
#undef SAME
#define SAME(k)                                                                \
  if (strcmp(a->k, b->k))                                                      \
  return FALSE
  SAME(id);
  SAME(type);
  SAME(label);
  SAME(stroke);
  SAME(fill);
  SAME(parent);
  SAME(screen);
  SAME(action);
  SAME(target);
  SAME(role);
  SAME(from);
  SAME(to);
  SAME(font);
  SAME(text_color);
  SAME(align);
  SAME(valign);
  SAME(fit);
#undef SAME
  return a->points->len == b->points->len &&
         (!a->points->len || !memcmp(a->points->data, b->points->data,
                                     a->points->len * sizeof(Point)));
}
/* An exact packed snapshot avoids a second Shape, thirteen string allocations
 * and another GArray per serialized object. Compare without allocating, and
 * retain direct-mutation detection instead of trusting revision counters. */
static gboolean snapshot_part(GByteArray *out, const guint8 **cursor,
                              gsize *remaining, const void *data, gsize size) {
  if (out) {
    g_byte_array_append(out, data, size);
    return TRUE;
  }
  if (*remaining < size || memcmp(*cursor, data, size))
    return FALSE;
  *cursor += size;
  *remaining -= size;
  return TRUE;
}
static gboolean shape_snapshot(const Shape *s, GByteArray *out) {
  gsize remaining = 0;
  const guint8 *cursor = s->encoded_source
                             ? g_bytes_get_data(s->encoded_source, &remaining)
                             : NULL;
#define PART(k)                                                                \
  if (!snapshot_part(out, &cursor, &remaining, &s->k, sizeof(s->k)))           \
  return FALSE
  PART(x);
  PART(y);
  PART(w);
  PART(h);
  PART(width);
  PART(rev);
  PART(dashed);
  PART(elbow);
  PART(font_size);
  PART(padding);
  PART(fill_opacity);
  PART(line_height);
  PART(bold);
  PART(visual);
  PART(layout);
  PART(prototype_start);
#undef PART
#define PART(k)                                                                \
  if (!snapshot_part(out, &cursor, &remaining, s->k, strlen(s->k) + 1))        \
  return FALSE
  PART(id);
  PART(type);
  PART(label);
  PART(stroke);
  PART(fill);
  PART(parent);
  PART(screen);
  PART(action);
  PART(target);
  PART(role);
  PART(from);
  PART(to);
  PART(font);
  PART(text_color);
  PART(align);
  PART(valign);
  PART(fit);
#undef PART
  return snapshot_part(out, &cursor, &remaining, &s->points->len,
                       sizeof(s->points->len)) &&
         (!s->points->len ||
          snapshot_part(out, &cursor, &remaining, s->points->data,
                        s->points->len * sizeof(Point))) &&
         (out || !remaining);
}

GBytes *shape_encoded(Shape *shape) {
  if (!shape->encoded || !shape_snapshot(shape, NULL)) {
    g_clear_pointer(&shape->encoded, g_bytes_unref);
    g_clear_pointer(&shape->encoded_source, g_bytes_unref);
    visual_unref(shape->encoded_visual);
    shape->encoded_visual = visual_ref(shape->visual);
    shape_layout_unref(shape->encoded_layout);
    shape->encoded_layout = shape_layout_ref(shape->layout);
    JsonNode *node = shape_json(shape);
    char *text = json_string(node, FALSE);
    shape->encoded = g_bytes_new_take(text, strlen(text));
    json_node_free(node);
    GByteArray *snapshot = g_byte_array_new();
    shape_snapshot(shape, snapshot);
    shape->encoded_source = g_byte_array_free_to_bytes(snapshot);
  }
  return shape->encoded;
}
void doc_snapshot_free(DocSnapshot *snapshot) {
  if (!snapshot)
    return;
  g_ptr_array_unref(snapshot->parts);
  g_free(snapshot->doc_id);
  g_free(snapshot);
}
DocSnapshot *doc_snapshot(Doc *d, GError **error) {
  Doc header = *d;
  header.shapes = g_ptr_array_new();
  JsonNode *node = doc_json(&header);
  g_ptr_array_unref(header.shapes);
  json_object_remove_member(json_node_get_object(node), "objects");
  char *head = json_string(node, FALSE);
  json_node_free(node);
  head[strlen(head) - 1] = 0;
  char *prefix = g_strconcat(head, ",\"objects\":[", NULL);
  g_free(head);
  DocSnapshot *snapshot = g_new0(DocSnapshot, 1);
  snapshot->parts =
      g_ptr_array_new_with_free_func((GDestroyNotify)g_bytes_unref);
  snapshot->size = strlen(prefix) + 2;
  snapshot->format = MAX(d->format, doc_required_format(d));
  snapshot->preserve_backup = d->preserve_backup;
  snapshot->doc_id = g_strdup(d->id);
  g_ptr_array_add(snapshot->parts, g_bytes_new_take(prefix, strlen(prefix)));
  GBytes *comma = g_bytes_new_static(",", 1);
  for (guint i = 0; i < d->shapes->len; i++) {
    GBytes *bytes = shape_encoded(g_ptr_array_index(d->shapes, i));
    snapshot->size += g_bytes_get_size(bytes) + (i > 0);
    if (snapshot->size > LD_MAX_DOCUMENT) {
      g_bytes_unref(comma);
      doc_snapshot_free(snapshot);
      fail(error, "Document exceeds 32 MiB limit");
      return NULL;
    }
    if (i)
      g_ptr_array_add(snapshot->parts, g_bytes_ref(comma));
    g_ptr_array_add(snapshot->parts, g_bytes_ref(bytes));
  }
  g_bytes_unref(comma);
  g_ptr_array_add(snapshot->parts, g_bytes_new_static("]}", 2));
  return snapshot;
}
char *doc_serialize(Doc *d, GError **error) {
  DocSnapshot *snapshot = doc_snapshot(d, error);
  if (!snapshot)
    return NULL;
  GString *out = g_string_sized_new(snapshot->size);
  for (guint i = 0; i < snapshot->parts->len; i++) {
    gsize size;
    const char *data =
        g_bytes_get_data(g_ptr_array_index(snapshot->parts, i), &size);
    g_string_append_len(out, data, size);
  }
  doc_snapshot_free(snapshot);
  return g_string_free(out, FALSE);
}
int doc_required_format(Doc *d) {
  for (guint i = 0; i < d->shapes->len; i++) {
    Shape *s = d->shapes->pdata[i];
    if (s->layout || *s->role)
      return 6;
  }
  for (guint i = 0; i < d->shapes->len; i++) {
    Shape *s = d->shapes->pdata[i];
    if (shape_is_frame(s) || *s->screen || *s->action || s->prototype_start)
      return 5;
  }
  for (guint i = 0; i < d->shapes->len; i++)
    if (((Shape *)d->shapes->pdata[i])->visual)
      return 4;
  if (d->html_pages) {
    GHashTableIter it;
    gpointer value;
    g_hash_table_iter_init(&it, d->html_pages);
    while (g_hash_table_iter_next(&it, NULL, &value))
      if (((HtmlPage *)value)->profile == 2)
        return 4;
    return 3;
  }
  return 2;
}
JsonNode *doc_json(Doc *d) {
  JsonNode *n = json_object_node();
  JsonObject *o = json_node_get_object(n);
  json_object_set_int_member(o, "version", d->format);
  json_object_set_string_member(o, "id", d->id);
  json_object_set_string_member(o, "name", d->name);
  json_object_set_string_member(o, "created", d->created);
  json_object_set_int_member(o, "revision", d->rev);
  JsonArray *a = json_array_new();
  for (guint i = 0; i < d->shapes->len; i++)
    json_array_add_element(a, shape_json(g_ptr_array_index(d->shapes, i)));
  json_object_set_array_member(o, "objects", a);
  if (d->html_pages)
    json_object_set_member(o, "html_pages",
                           html_pages_json(d->html_pages, TRUE));
  return n;
}
gboolean doc_lock(Doc *d, const char *path, GError **error) {
  char *dir = g_path_get_dirname(path);
  gboolean ready = file_make_parents(dir, error);
  g_free(dir);
  if (!ready)
    return FALSE;
  char *lp = g_strconcat(path, ".lock", NULL);
  int fd = open(lp, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
  g_free(lp);
  if (fd < 0)
    return fail(error, "Cannot lock document: %s", g_strerror(errno));
  if (flock(fd, LOCK_EX | LOCK_NB) < 0) {
    int saved_errno = errno;
    close(fd);
    return fail(error,
                saved_errno == EWOULDBLOCK ? "Document is already open"
                                           : "Cannot lock document: %s",
                g_strerror(saved_errno));
  }
  if (d->lock_fd >= 0)
    close(d->lock_fd);
  d->lock_fd = fd;
  g_free(d->path);
  d->path = g_strdup(path);
  return TRUE;
}
typedef struct {
  GPtrArray *shapes;
  GError *error;
  guint count;
} LoadArray;
typedef struct {
  GHashTable *arrays;
  guint array_depth, object_depth;
} LoadContext;
static void load_array_free(LoadArray *a) {
  g_ptr_array_unref(a->shapes);
  g_clear_error(&a->error);
  g_free(a);
}
static void load_array_start(JsonParser *p, LoadContext *c) {
  c->array_depth++;
}
static void load_array_end(JsonParser *p, JsonArray *a, LoadContext *c) {
  c->array_depth--;
}
static void load_object_start(JsonParser *p, LoadContext *c) {
  c->object_depth++;
}
static void load_object_end(JsonParser *p, JsonObject *o, LoadContext *c) {
  c->object_depth--;
}
static void load_element(JsonParser *p, JsonArray *array, gint index,
                         LoadContext *c) {
  if (c->array_depth != 1 || c->object_depth != 1)
    return;
  LoadArray *slot = g_hash_table_lookup(c->arrays, array);
  if (!slot) {
    slot = g_new0(LoadArray, 1);
    slot->shapes = g_ptr_array_new_with_free_func((GDestroyNotify)shape_free);
    g_hash_table_insert(c->arrays, json_array_ref(array), slot);
  }
  guint last = json_array_get_length(array) - 1;
  JsonNode *node = json_array_get_element(array, last);
  slot->count++;
  if (!slot->error && slot->count <= LD_MAX_OBJECTS) {
    Shape *shape = JSON_NODE_HOLDS_OBJECT(node)
                       ? shape_parse(json_node_get_object(node), &slot->error)
                       : NULL;
    if (shape)
      g_ptr_array_add(slot->shapes, shape);
    else if (!slot->error)
      fail(&slot->error, "Invalid shape");
  }
  if (slot->count > LD_MAX_OBJECTS && !slot->error)
    fail(&slot->error, "Unsupported document version or object count");
  json_array_remove_element(array, last);
}
GQuark ld_doc_error_quark(void) {
  return g_quark_from_static_string("sidesketch-doc-error");
}
gboolean shape_layout_geometry_supported(const Shape *s) {
  if (!s || !s->type)
    return FALSE;
  return !strcmp(s->type, "rectangle") || !strcmp(s->type, "rounded") ||
         !strcmp(s->type, "ellipse") || !strcmp(s->type, "triangle") ||
         !strcmp(s->type, "diamond") || !strcmp(s->type, "hexagon") ||
         !strcmp(s->type, "text") || !strcmp(s->type, "vector");
}
static gboolean doc_validate_layouts_array(GPtrArray *a, GError **error) {
  gboolean any = FALSE;
  for (guint i = 0; i < a->len; i++) {
    if (((Shape *)a->pdata[i])->layout) {
      any = TRUE;
      break;
    }
  }
  if (!any)
    return TRUE;
  GHashTable *ids_map = g_hash_table_new(g_str_hash, g_str_equal);
  GHashTable *groups_map = g_hash_table_new_full(
      g_str_hash, g_str_equal, NULL, (GDestroyNotify)g_ptr_array_unref);
  for (guint i = 0; i < a->len; i++) {
    Shape *sh = a->pdata[i];
    g_hash_table_insert(ids_map, sh->id, sh);
    if (*sh->parent) {
      GPtrArray *g = g_hash_table_lookup(groups_map, sh->parent);
      if (!g) {
        g = g_ptr_array_new();
        g_hash_table_insert(groups_map, sh->parent, g);
      }
      g_ptr_array_add(g, sh);
    }
  }
  GHashTable *claimed = g_hash_table_new(g_str_hash, g_str_equal);
  gboolean ok = TRUE;
  for (guint i = 0; ok && i < a->len; i++) {
    Shape *root = a->pdata[i];
    if (!root->layout || root->layout->kind != SHAPE_LAYOUT_CARD_STACK)
      continue;
    const ShapeLayout *l = root->layout;
    if ((strcmp(root->type, "rectangle") && strcmp(root->type, "rounded")) ||
        !*root->parent || root->w - 2 * l->padding < 1) {
      ok = fail(error, "Invalid card_stack root '%s'", root->id);
      break;
    }
    if (g_hash_table_contains(claimed, root->id)) {
      ok = fail(error, "Nested or overlapping card_stack '%s'", root->id);
      break;
    }
    g_hash_table_add(claimed, root->id);
    const char *mids[5] = {l->photo_id, l->title_id, l->price_id,
                           l->quantity_id, l->badge_id};
    for (int k = 0; k < 5 && ok; k++) {
      if (k == 4 && !*mids[k])
        continue;
      Shape *m = g_hash_table_lookup(ids_map, mids[k]);
      if (!m || m == root || shape_is_frame(m) ||
          !shape_layout_geometry_supported(m) || m->layout ||
          g_hash_table_contains(claimed, m->id) ||
          strcmp(m->parent, root->parent) != 0 ||
          strcmp(m->screen, root->screen) != 0) {
        ok = fail(error, "Invalid or unsupported card_stack member '%s' on '%s'",
                  mids[k], root->id);
        break;
      }
      if (k == 1 &&
          (strcmp(m->type, "text") != 0 || strcmp(m->fit, "wrap") != 0)) {
        ok = fail(error, "card_stack title '%s' must be wrapping text", m->id);
        break;
      }
      g_hash_table_add(claimed, m->id);
    }
  }
  GHashTable *inst_parents = g_hash_table_new(g_str_hash, g_str_equal);
  for (guint i = 0; ok && i < a->len; i++) {
    Shape *inst = a->pdata[i];
    if (!inst->layout || inst->layout->kind != SHAPE_LAYOUT_SHARED_INSTANCE)
      continue;
    Shape *tpl = g_hash_table_lookup(ids_map, inst->layout->template_id);
    if (!tpl || tpl == inst || shape_is_frame(inst) || shape_is_frame(tpl) ||
        !shape_layout_geometry_supported(inst) ||
        !shape_layout_geometry_supported(tpl) ||
        !*inst->parent || !*tpl->parent ||
        !strcmp(inst->parent, tpl->parent) || tpl->layout) {
      ok = fail(error, "Invalid shared_instance '%s' template '%s'", inst->id,
                inst->layout->template_id);
      break;
    }
    if (g_hash_table_contains(inst_parents, inst->parent)) {
      ok = fail(error, "Group '%s' already has a shared_instance root",
                inst->parent);
      break;
    }
    g_hash_table_add(inst_parents, inst->parent);
    GPtrArray *tg = g_hash_table_lookup(groups_map, tpl->parent);
    GPtrArray *ig = g_hash_table_lookup(groups_map, inst->parent);
    GHashTable *tpl_roles = g_hash_table_new(g_str_hash, g_str_equal);
    GHashTable *inst_roles = g_hash_table_new(g_str_hash, g_str_equal);
    for (guint j = 0; ok && tg && j < tg->len; j++) {
      Shape *s = tg->pdata[j];
      if (shape_is_frame(s) || !shape_layout_geometry_supported(s) ||
          strcmp(s->screen, tpl->screen) != 0 || (s != tpl && s->layout)) {
        ok = fail(error, "Invalid or unsupported shared template group member '%s'",
                  s->id);
        break;
      }
      if (s != tpl) {
        if (!*s->role || g_hash_table_contains(tpl_roles, s->role)) {
          ok = fail(error, "Template '%s' requires unique non-empty roles",
                    tpl->id);
          break;
        }
        g_hash_table_insert(tpl_roles, s->role, s);
      }
    }
    for (guint j = 0; ok && ig && j < ig->len; j++) {
      Shape *s = ig->pdata[j];
      if (shape_is_frame(s) || !shape_layout_geometry_supported(s) ||
          strcmp(s->screen, inst->screen) != 0 || (s != inst && s->layout)) {
        ok = fail(error, "Invalid or unsupported shared instance group member '%s'",
                  s->id);
        break;
      }
      if (s != inst) {
        if (!*s->role || g_hash_table_contains(inst_roles, s->role)) {
          ok = fail(error, "Instance '%s' requires unique non-empty roles",
                    inst->id);
          break;
        }
        g_hash_table_insert(inst_roles, s->role, s);
      }
    }
    if (ok) {
      if (g_hash_table_size(tpl_roles) == 0 ||
          g_hash_table_size(tpl_roles) != g_hash_table_size(inst_roles)) {
        ok = fail(error, "Shared instance '%s' roles do not match template '%s'",
                  inst->id, tpl->id);
      } else {
        GHashTableIter rit;
        gpointer rkey;
        g_hash_table_iter_init(&rit, tpl_roles);
        while (g_hash_table_iter_next(&rit, &rkey, NULL)) {
          if (!g_hash_table_contains(inst_roles, rkey)) {
            ok = fail(error,
                      "Shared instance '%s' missing role '%s' from template '%s'",
                      inst->id, (const char *)rkey, tpl->id);
            break;
          }
        }
      }
    }
    g_hash_table_unref(tpl_roles);
    g_hash_table_unref(inst_roles);
  }
  g_hash_table_unref(inst_parents);
  g_hash_table_unref(claimed);
  g_hash_table_unref(groups_map);
  g_hash_table_unref(ids_map);
  return ok;
}
static gboolean shape_in_active_layout(Doc *d, const Shape *s) {
  if (!d || !s)
    return FALSE;
  if (s->layout)
    return TRUE;
  ensure_index(d);
  if (!d->has_layouts)
    return FALSE;
  if (d->layout_by_member && g_hash_table_contains(d->layout_by_member, s->id))
    return TRUE;
  if (*s->parent &&
      ((d->layout_by_group &&
        g_hash_table_contains(d->layout_by_group, s->parent)) ||
       (d->shared_by_template_group &&
        g_hash_table_contains(d->shared_by_template_group, s->parent))))
    return TRUE;
  return FALSE;
}

static gboolean doc_load_bytes_internal(Doc *d, const char *data, gsize len,
                                        char **take_data, const char *path,
                                        gboolean acquire_lock, GError **error) {
  if (!data)
    return fail(error, "Empty JSON input");
  if (len > LD_MAX_DOCUMENT) {
    if (take_data)
      g_clear_pointer(take_data, g_free);
    return fail(error, "Document exceeds 32 MiB limit");
  }
  LoadContext context = {
      .arrays = g_hash_table_new_full(g_direct_hash, g_direct_equal,
                                      (GDestroyNotify)json_array_unref,
                                      (GDestroyNotify)load_array_free)};
  JsonParser *parser = json_parser_new();
  g_signal_connect(parser, "array-start", G_CALLBACK(load_array_start),
                   &context);
  g_signal_connect(parser, "array-end", G_CALLBACK(load_array_end), &context);
  g_signal_connect(parser, "object-start", G_CALLBACK(load_object_start),
                   &context);
  g_signal_connect(parser, "object-end", G_CALLBACK(load_object_end), &context);
  g_signal_connect(parser, "array-element", G_CALLBACK(load_element), &context);
  JsonNode *n = NULL;
  if (json_parser_load_from_data(parser, data, len, error)) {
    JsonNode *root = json_parser_get_root(parser);
    if (root)
      n = json_node_ref(root);
    else
      fail(error, "Empty JSON input");
  }
  g_object_unref(parser);
  if (take_data)
    g_clear_pointer(take_data, g_free);
  /* Retain only the selected root objects array; other arrays are unknown
   * metadata. */
  LoadArray *loaded = NULL;
  if (n && JSON_NODE_HOLDS_OBJECT(n)) {
    JsonNode *objects = member(json_node_get_object(n), "objects");
    if (objects && JSON_NODE_HOLDS_ARRAY(objects)) {
      LoadArray *found =
          g_hash_table_lookup(context.arrays, json_node_get_array(objects));
      loaded = g_new0(LoadArray, 1);
      loaded->shapes =
          found ? g_ptr_array_ref(found->shapes)
                : g_ptr_array_new_with_free_func((GDestroyNotify)shape_free);
      if (found && found->error)
        loaded->error = g_error_copy(found->error);
    }
  }
  g_hash_table_unref(context.arrays);
  if (!n) {
    if (loaded)
      load_array_free(loaded);
    return FALSE;
  }
  if (!JSON_NODE_HOLDS_OBJECT(n)) {
    if (loaded)
      load_array_free(loaded);
    json_node_free(n);
    return fail(error, "Invalid document");
  }
  JsonObject *o = json_node_get_object(n);
  JsonNode *on = member(o, "objects");
  double ver = jnum(o, "version", 0);
  if (isfinite(ver) && floor(ver) == ver && ver > 6 && on &&
      JSON_NODE_HOLDS_ARRAY(on)) {
    if (loaded)
      load_array_free(loaded);
    json_node_free(n);
    g_clear_error(error);
    if (ver <= 9007199254740990.)
      g_set_error(
          error, LD_DOC_ERROR, LD_DOC_ERROR_UNSUPPORTED_VERSION,
          "UNSUPPORTED_VERSION: Drawing uses newer format version %.0f (this "
          "SideSketch supports formats 1-6); upgrade SideSketch to open it",
          ver);
    else
      g_set_error(
          error, LD_DOC_ERROR, LD_DOC_ERROR_UNSUPPORTED_VERSION,
          "UNSUPPORTED_VERSION: Drawing uses newer format version %.6g (this "
          "SideSketch supports formats 1-6); upgrade SideSketch to open it",
          ver);
    return FALSE;
  }
  if (loaded && loaded->error) {
    if (error && !*error)
      *error = g_error_copy(loaded->error);
    load_array_free(loaded);
    json_node_free(n);
    return FALSE;
  }
  if ((ver != 1 && ver != 2 && ver != 3 && ver != 4 && ver != 5 && ver != 6) ||
      !loaded || !on || !JSON_NODE_HOLDS_ARRAY(on) ||
      json_array_get_length(json_node_get_array(on)) > LD_MAX_OBJECTS) {
    if (loaded)
      load_array_free(loaded);
    json_node_free(n);
    return fail(error, "Unsupported document version or object count");
  }
  double revision = jnum(o, "revision", 0);
  if (!isfinite(revision) || revision < 0 || revision > 9007199254740990. ||
      floor(revision) != revision || strlen(jstr(o, "id", "document")) > 128 ||
      strlen(jstr(o, "name", "Untitled")) > 4096 ||
      strlen(jstr(o, "created", "")) > 128) {
    if (loaded)
      load_array_free(loaded);
    json_node_free(n);
    return fail(error, "Invalid document metadata");
  }
  GPtrArray *a = loaded->shapes;
  loaded->shapes = g_ptr_array_new_with_free_func((GDestroyNotify)shape_free);
  load_array_free(loaded);
  GHashTable *ids = g_hash_table_new(g_str_hash, g_str_equal);
  for (guint i = 0; i < a->len; i++) {
    Shape *shape = g_ptr_array_index(a, i);
    if (g_hash_table_contains(ids, shape->id)) {
      g_hash_table_unref(ids);
      g_ptr_array_unref(a);
      json_node_free(n);
      return fail(error, "Duplicate object identifier");
    }
    g_hash_table_insert(ids, shape->id, shape);
  }
  for (guint i = 0; i < a->len; i++) {
    Shape *s = g_ptr_array_index(a, i);
    if ((*s->from &&
         (!g_hash_table_lookup(ids, s->from) || !strcmp(s->from, s->id))) ||
        (*s->to &&
         (!g_hash_table_lookup(ids, s->to) || !strcmp(s->to, s->id)))) {
      g_ptr_array_unref(a);
      json_node_free(n);
      g_hash_table_unref(ids);
      return fail(error, "Invalid connector references in document");
    }
  }
  g_hash_table_unref(ids);
  GHashTable *pages = NULL;
  JsonNode *page_node = member(o, "html_pages");
  if ((page_node && jnum(o, "version", 0) < 3) ||
      !html_pages_parse(page_node, &pages, error)) {
    g_ptr_array_unref(a);
    json_node_free(n);
    if (!error || !*error)
      fail(error, "HTML metadata requires drawing version 3");
    return FALSE;
  }
  if (pages) {
    GHashTable *present = g_hash_table_new(g_str_hash, g_str_equal);
    for (guint i = 0; i < a->len; i++)
      g_hash_table_add(present, ((Shape *)a->pdata[i])->id);
    GHashTableIter it;
    gpointer value;
    g_hash_table_iter_init(&it, pages);
    while (g_hash_table_iter_next(&it, NULL, &value)) {
      HtmlPage *page = value;
      GHashTableIter members;
      gpointer id;
      g_hash_table_iter_init(&members, page->members);
      while (g_hash_table_iter_next(&members, &id, NULL))
        if (!page->paused && !g_hash_table_contains(present, id)) {
          g_hash_table_unref(present);
          g_hash_table_unref(pages);
          g_ptr_array_unref(a);
          json_node_free(n);
          return fail(error,
                      "Synchronized HTML page references a missing object");
        }
    }
    g_hash_table_unref(present);
  }
  Doc features = {.shapes = a, .html_pages = pages};
  if (!frames_validate(&features, error)) {
    g_clear_pointer(&pages, g_hash_table_unref);
    g_ptr_array_unref(a);
    json_node_free(n);
    return FALSE;
  }
  frames_order(&features);
  if (doc_required_format(&features) > jnum(o, "version", 0) &&
      doc_required_format(&features) >= 3) {
    g_clear_pointer(&pages, g_hash_table_unref);
    g_ptr_array_unref(a);
    json_node_free(n);
    return fail(error, "Drawing features require a newer format version");
  }
  /* Validate loaded format-6 layout relationships via shared validator. */
  if (!doc_validate_layouts_array(a, error)) {
    g_clear_pointer(&pages, g_hash_table_unref);
    g_ptr_array_unref(a);
    json_node_free(n);
    return FALSE;
  }
  /* Strict startup acquires the same-path lock before reading, so a writer
   * cannot save between our read and publication of the loaded document. */
  if (acquire_lock && !(d->lock_fd >= 0 && !g_strcmp0(d->path, path)) &&
      !doc_lock(d, path, error)) {
    g_clear_pointer(&pages, g_hash_table_unref);
    g_ptr_array_unref(a);
    json_node_free(n);
    return FALSE;
  }
  g_ptr_array_unref(d->shapes);
  d->shapes = a;
  g_clear_pointer(&d->html_pages, g_hash_table_unref);
  d->html_pages = pages;
  g_free(d->id);
  d->id = g_strdup(jstr(o, "id", "document"));
  g_free(d->name);
  d->name = g_strdup(jstr(o, "name", "Untitled"));
  g_free(d->created);
  d->created = g_strdup(jstr(o, "created", ""));
  d->rev = (guint64)revision;
  for (guint i = 0; i < a->len; i++)
    d->rev = MAX(d->rev, ((Shape *)g_ptr_array_index(a, i))->rev);
  d->format = jnum(o, "version", 1);
  d->last_change = NULL;
  d->dirty = FALSE;
  d->preserve_backup = FALSE;
  clear_queue(&d->undo);
  clear_queue(&d->redo);
  d->history_bytes = 0;
  doc_reindex(d);
  json_node_free(n);
  return TRUE;
}
static gboolean doc_load_internal(Doc *d, const char *path,
                                  gboolean acquire_lock, GError **error) {
  GStatBuf info;
  if (g_stat(path, &info) == 0 && info.st_size > LD_MAX_DOCUMENT)
    return fail(error, "Document exceeds 32 MiB limit");
  gchar *data = NULL;
  gsize len = 0;
  if (!g_file_get_contents(path, &data, &len, error))
    return FALSE;
  gboolean ok = doc_load_bytes_internal(d, data, len, &data, path,
                                        acquire_lock, error);
  g_free(data);
  return ok;
}
gboolean doc_load(Doc *d, const char *path, GError **error) {
  return doc_load_internal(d, path, TRUE, error);
}
gboolean doc_load_unlocked(Doc *d, const char *path, GError **error) {
  return doc_load_internal(d, path, FALSE, error);
}
gboolean doc_load_bytes(Doc *d, const char *data, gsize len, GError **error) {
  return doc_load_bytes_internal(d, data, len, NULL, NULL, FALSE, error);
}
JsonArray *commands_new(void) { return json_array_new(); }
void commands_add(JsonArray *a, JsonNode *n) { json_array_add_element(a, n); }
JsonNode *command_create(Shape *s) {
  JsonNode *n = json_object_node();
  JsonObject *o = json_node_get_object(n);
  json_object_set_string_member(o, "op", "create");
  json_object_set_member(o, "shape", shape_json(s));
  return n;
}
JsonNode *command_update(Shape *s) {
  JsonNode *n = json_object_node();
  JsonObject *o = json_node_get_object(n);
  json_object_set_string_member(o, "op", "update");
  json_object_set_string_member(o, "id", s->id);
  JsonNode *sn = shape_json(s);
  JsonObject *so = json_node_get_object(sn);
  shape_style(so, s, TRUE);
  shape_prototype_json(so, s, TRUE);
  json_object_set_string_member(so, "role", s->role);
  if (!s->layout)
    json_object_set_null_member(so, "layout");
  json_object_remove_member(so, "id");
  json_object_remove_member(so, "revision");
  json_object_remove_member(so, "type");
  json_object_set_member(o, "changes", sn);
  return n;
}
static void stage_replace(Doc *d, guint index, Shape *next) {
  Shape *old = g_ptr_array_index(d->shapes, index);
  if (d->staged)
    g_hash_table_replace(d->staged, g_strdup(next->id), next);
  else
    shape_free(old);
  g_ptr_array_index(d->shapes, index) = next;
  if (d->by_id)
    g_hash_table_replace(d->by_id, g_strdup(next->id), next);
}
static Shape *stage_write(Doc *d, guint index) {
  Shape *shape = g_ptr_array_index(d->shapes, index);
  if (d->staged && g_hash_table_lookup(d->staged, shape->id) != shape) {
    Shape *next = shape_clone(shape);
    stage_replace(d, index, next);
    shape = next;
  }
  return shape;
}
static void remove_id(Doc *d, const char *id) {
  for (guint i = 0; i < d->shapes->len; i++) {
    Shape *s = g_ptr_array_index(d->shapes, i);
    if (!strcmp(s->id, id)) {
      char *key = g_strdup(s->id);
      g_ptr_array_remove_index(d->shapes, i);
      if (d->staged)
        g_hash_table_remove(d->staged, key);
      if (d->by_id)
        g_hash_table_remove(d->by_id, key);
      d->indexed_count = 0;
      g_free(key);
      return;
    }
  }
}
static void translate_shape(Shape *s, double dx, double dy) {
  s->x += dx;
  s->y += dy;
  for (guint k = 0; k < s->points->len; k++) {
    Point *p = &g_array_index(s->points, Point, k);
    p->x += dx; p->y += dy;
  }
}
static void translate_contents(Doc *d, const char *frame, double dx, double dy) {
  if (!dx && !dy) return;
  for (guint i = 0; i < d->shapes->len; i++) {
    Shape *s = d->shapes->pdata[i];
    if (!strcmp(s->screen, frame) &&
        (!d->explicit_geometry || !g_hash_table_contains(d->explicit_geometry, s->id))) {
      s = stage_write(d, i);
      translate_shape(s, dx, dy);
    }
  }
}
static gboolean execute(Doc *d, JsonObject *c, GError **error);
static gboolean delete_frame(Doc *d, Shape *frame, gboolean keep, GError **error) {
  char *frame_id = g_strdup(frame->id);
  GPtrArray *remove = g_ptr_array_new_with_free_func(g_free);
  for (guint i = 0; i < d->shapes->len; i++) {
    Shape *s = d->shapes->pdata[i];
    if (!strcmp(s->screen, frame_id)) {
      if (!keep) g_ptr_array_add(remove, g_strdup(s->id));
      else {
        s = stage_write(d, i);
        shape_string_set(&s->screen, "");
        shape_string_set(&s->action, "");
        shape_string_set(&s->target, "");
      }
    }
  }
  gboolean ok = TRUE;
  for (guint i = 0; ok && i < remove->len; i++) {
    JsonObject *command = json_object_new();
    json_object_set_string_member(command, "op", "delete");
    json_object_set_string_member(command, "id", remove->pdata[i]);
    ok = execute(d, command, error);
    json_object_unref(command);
  }
  g_ptr_array_unref(remove);
  for (guint i = 0; ok && i < d->shapes->len; i++) {
    Shape *s = d->shapes->pdata[i];
    if (!strcmp(s->target, frame_id)) {
      s = stage_write(d, i);
      shape_string_set(&s->action, "");
      shape_string_set(&s->target, "");
    }
  }
  g_free(frame_id);
  return ok;
}
static gboolean move_delta(JsonObject *o, const char *k, double *out,
                           GError **error) {
  JsonNode *n = member(o, k);
  if (!n) {
    *out = 0;
    return TRUE;
  }
  if (!JSON_NODE_HOLDS_VALUE(n) ||
      (json_node_get_value_type(n) != G_TYPE_DOUBLE &&
       json_node_get_value_type(n) != G_TYPE_INT64))
    return fail(error, "%s must be a number", k);
  *out = json_node_get_double(n);
  return TRUE;
}
static gboolean execute(Doc *d, JsonObject *c, GError **error) {
  const char *op = jstr(c, "op", "");
  if (!strcmp(op, "create")) {
    JsonNode *n = member(c, "shape");
    if (!n || !JSON_NODE_HOLDS_OBJECT(n))
      return fail(error, "create requires shape");
    Shape *s = shape_parse(json_node_get_object(n), error);
    if (!s)
      return FALSE;
    if (doc_find(d, s->id) || d->shapes->len >= LD_MAX_OBJECTS) {
      shape_free(s);
      return fail(error, "Duplicate id or %u-object limit",
                  (guint)LD_MAX_OBJECTS);
    }
    g_ptr_array_add(d->shapes, s);
    if (d->staged)
      g_hash_table_insert(d->staged, g_strdup(s->id), s);
    if (d->by_id) {
      g_hash_table_insert(d->by_id, g_strdup(s->id), s);
      d->indexed_count = d->shapes->len;
    }
    return TRUE;
  }
  const char *id = jstr(c, "id", "");
  Shape *s = doc_find(d, id);
  if (!s) {
    if (!strcmp(op, "delete") && d->deleted && g_hash_table_contains(d->deleted, id))
      return TRUE;
    return fail(error, "Object not found: %s", id);
  }
  if (json_object_has_member(c, "expected_revision") &&
      jnum(c, "expected_revision", -1) != (double)s->rev)
    return fail(error, "CONFLICT: object revision changed: %s", id);
  if (!strcmp(op, "unframe") && !shape_is_frame(s))
    return fail(error, "unframe requires a frame");
  if (!strcmp(op, "delete") || !strcmp(op, "unframe")) {
    if (shape_is_frame(s) && !delete_frame(d, s, !strcmp(op, "unframe"), error))
      return FALSE;
    /* preserve attached connector endpoints before
                                  detaching */
    for (guint i = 0; i < d->shapes->len; i++) {
      Shape *k = g_ptr_array_index(d->shapes, i);
      if (!strcmp(k->from, id) || !strcmp(k->to, id)) {
        k = stage_write(d, i);
        Point a, b;
        shape_endpoints(d, k, &a, &b);
        k->x = a.x;
        k->y = a.y;
        k->w = b.x - a.x;
        k->h = b.y - a.y;
        if (!strcmp(k->from, id)) {
          shape_string_set(&k->from, "");
        }
        if (!strcmp(k->to, id)) {
          shape_string_set(&k->to, "");
        }
      }
    }
    if (d->deleted) g_hash_table_add(d->deleted, g_strdup(id));
    remove_id(d, id);
    return TRUE;
  }
  if (!strcmp(op, "move")) {
    double dx = 0, dy = 0;
    if (!move_delta(c, "dx", &dx, error) || !move_delta(c, "dy", &dy, error))
      return FALSE;
    if (!coord(dx) || !coord(dy) || !coord(s->x + dx) || !coord(s->y + dy) ||
        !coord(s->x + s->w + dx) || !coord(s->y + s->h + dy))
      return fail(error, "Invalid movement");
    if (visual_has_vector(s->visual)) {
      double x, y, w, h;
      visual_vector_bounds(s->visual, s->x + dx, s->y + dy, s->w, s->h, &x, &y,
                           &w, &h);
      if (!coord(x) || !coord(y) || !coord(x + w) || !coord(y + h))
        return fail(error, "Vector movement exceeds native ink limits");
    }
    for (guint i = 0; i < s->points->len; i++) {
      Point p = g_array_index(s->points, Point, i);
      if (!coord(p.x + dx) || !coord(p.y + dy))
        return fail(error, "Invalid stroke movement");
    }
    for (guint i = 0; i < d->shapes->len; i++)
      if (g_ptr_array_index(d->shapes, i) == s) {
        s = stage_write(d, i);
        break;
      }
    if (shape_is_frame(s)) translate_contents(d, s->id, dx, dy);
    s->x += dx;
    s->y += dy;
    for (guint i = 0; i < s->points->len; i++) {
      Point *p = &g_array_index(s->points, Point, i);
      p->x += dx;
      p->y += dy;
    }
    return TRUE;
  }
  if (!strcmp(op, "reorder")) {
    double value = jnum(c, "index", -1);
    if (!isfinite(value) || value < 0 || value >= d->shapes->len ||
        floor(value) != value)
      return fail(error, "Invalid stacking index");
    for (guint i = 0; i < d->shapes->len; i++)
      if (g_ptr_array_index(d->shapes, i) == s) {
        g_ptr_array_steal_index(d->shapes, i);
        g_ptr_array_insert(d->shapes, (guint)value, s);
        if (d->reordered)
          g_hash_table_add(d->reordered, g_strdup(s->id));
        d->indexed_count = 0;
        break;
      }
    return TRUE;
  }
  if (!strcmp(op, "update") || !strcmp(op, "resize") ||
      !strcmp(op, "connect") || !strcmp(op, "group")) {
    JsonNode *n = shape_json(s);
    JsonObject *o = json_node_get_object(n);
    JsonNode *ch = member(c, "changes");
    if (!ch || !JSON_NODE_HOLDS_OBJECT(ch)) {
      json_node_free(n);
      return fail(error, "%s requires changes object", op);
    }
    if (json_object_has_member(json_node_get_object(ch), "fill") &&
        !json_object_has_member(json_node_get_object(ch), "fill_gradient"))
      json_object_remove_member(o, "fill_gradient");
    GList *keys = json_object_get_members(json_node_get_object(ch));
    for (GList *l = keys; l; l = l->next) {
      const char *k = l->data;
      if (!strcmp(k, "id") || !strcmp(k, "revision") || !strcmp(k, "type")) {
        g_list_free(keys);
        json_node_free(n);
        return fail(error, "id, revision, and type cannot be changed");
      }
      json_object_set_member(
          o, k,
          json_node_copy(json_object_get_member(json_node_get_object(ch), k)));
    }
    g_list_free(keys);
    Shape *next = shape_parse(o, error);
    json_node_free(n);
    if (!next) {
      if (error && *error)
        g_prefix_error(error, "object '%s' (%s): ", s->id, s->type);
      return FALSE;
    }
    if (shape_is_frame(s) && next->w == s->w && next->h == s->h)
      translate_contents(d, s->id, next->x - s->x, next->y - s->y);
    if (!strcmp(next->type, "text")) {
      double h = next->h;
      shape_text_autosize(next);
      next->h = MAX(h, next->h);
    }
    for (guint i = 0; i < d->shapes->len; i++)
      if (g_ptr_array_index(d->shapes, i) == s) {
        stage_replace(d, i, next);
        break;
      }
    return TRUE;
  }
  if (!strcmp(op, "layout")) {
    const char *act = jstr(c, "action", "");
    guint idx = 0;
    gboolean found = FALSE;
    for (guint i = 0; i < d->shapes->len; i++) {
      if (g_ptr_array_index(d->shapes, i) == s) {
        idx = i;
        found = TRUE;
        break;
      }
    }
    if (!found)
      return fail(error, "Object not found: %s", id);
    if (!strcmp(act, "detach") || !strcmp(act, "unlink")) {
      if (!s->layout)
        return TRUE;
      if (!strcmp(act, "unlink") &&
          s->layout->kind != SHAPE_LAYOUT_SHARED_INSTANCE)
        return fail(error, "Object '%s' is not a linked shared header instance",
                    id);
      s = stage_write(d, idx);
      g_clear_pointer(&s->layout, shape_layout_unref);
      return TRUE;
    }
    if (!strcmp(act, "attach") || !strcmp(act, "update")) {
      const char *kind = jstr(c, "kind", "card_stack");
      if (strcmp(kind, "card_stack") != 0)
        return fail(error, "Unsupported layout kind for %s: %s", act, kind);
      const ShapeLayout *prev =
          (s->layout && s->layout->kind == SHAPE_LAYOUT_CARD_STACK) ? s->layout
                                                                    : NULL;
      if (!strcmp(act, "update") && !prev)
        return fail(error, "Object '%s' does not have an active card_stack layout",
                    id);
      double padding = prev ? prev->padding : 12;
      double gap = prev ? prev->gap : 8;
      double bx = prev ? prev->badge_offset_x : 8;
      double by = prev ? prev->badge_offset_y : 8;
      if (!strict_num_member(c, "padding", padding, &padding, error) ||
          !strict_num_member(c, "gap", gap, &gap, error) ||
          !strict_num_member(c, "badge_offset_x", bx, &bx, error) ||
          !strict_num_member(c, "badge_offset_y", by, &by, error))
        return FALSE;
      if (padding < 0 || padding > 200 || gap < 0 || gap > 200 || bx < -200 ||
          bx > 200 || by < -200 || by > 200)
        return fail(error,
                    "card_stack padding/gap must be in [0, 200] and badge "
                    "offsets in [-200, 200]");
      const char *photo = prev ? prev->photo_id : "";
      const char *title = prev ? prev->title_id : "";
      const char *price = prev ? prev->price_id : "";
      const char *quantity = prev ? prev->quantity_id : "";
      const char *badge = prev ? prev->badge_id : "";
      JsonNode *mn = member(c, "members");
      if (mn) {
        if (!JSON_NODE_HOLDS_OBJECT(mn))
          return fail(error, "layout members must be an object");
        JsonObject *m = json_node_get_object(mn);
        if (json_object_has_member(m, "photo"))
          photo = jstr(m, "photo", "");
        if (json_object_has_member(m, "title"))
          title = jstr(m, "title", "");
        if (json_object_has_member(m, "price"))
          price = jstr(m, "price", "");
        if (json_object_has_member(m, "quantity"))
          quantity = jstr(m, "quantity", "");
        if (json_object_has_member(m, "badge")) {
          JsonNode *bn = json_object_get_member(m, "badge");
          badge = JSON_NODE_HOLDS_NULL(bn) ? "" : jstr(m, "badge", "");
        }
      } else if (!strcmp(act, "attach")) {
        return fail(error, "layout attach requires members object");
      }
      if (!*photo || !*title || !*price || !*quantity)
        return fail(error,
                    "card_stack requires photo, title, price, and quantity "
                    "member IDs");
      ShapeLayout *next = shape_layout_card_new(
          padding, gap, photo, title, price, quantity, badge, bx, by);
      s = stage_write(d, idx);
      shape_layout_unref(s->layout);
      s->layout = next;
      return TRUE;
    }
    if (!strcmp(act, "link")) {
      const char *tid = jstr(c, "template_id", "");
      if (!*tid || strlen(tid) > 128)
        return fail(error, "layout link requires non-empty template_id");
      ShapeLayout *next = shape_layout_shared_new(tid);
      s = stage_write(d, idx);
      shape_layout_unref(s->layout);
      s->layout = next;
      return TRUE;
    }
    return fail(error, "Unknown layout action: %s", act);
  }
  return fail(error, "Unknown operation: %s", op);
}
static JsonNode *diff_side(Doc *a, Doc *b, GHashTable *reordered) {
  JsonNode *n = json_array_node();
  JsonArray *arr = json_node_get_array(n);
  ensure_index(b);
  for (guint i = 0; i < a->shapes->len; i++) {
    Shape *shape = g_ptr_array_index(a->shapes, i),
          *other = doc_find(b, shape->id);
    gboolean order_change =
        reordered && g_hash_table_contains(reordered, shape->id) &&
        GPOINTER_TO_UINT(g_hash_table_lookup(b->positions, shape->id)) != i + 1;
    if (!shape_equal(shape, other) || order_change) {
      JsonNode *sn = shape_json(shape);
      json_object_set_int_member(json_node_get_object(sn), "_index", i);
      json_array_add_element(arr, sn);
    }
  }
  return n;
}
static gboolean html_stage(Doc *copy, Doc *d, const char *id, HtmlPage *page,
                           JsonArray *objects, GError **error) {
  HtmlPage *old = d->html_pages ? g_hash_table_lookup(d->html_pages, id) : NULL;
  html_page_share(page, old);
  if (page && d->html_pages) {
    GHashTableIter pages;
    gpointer value;
    g_hash_table_iter_init(&pages, d->html_pages);
    while (g_hash_table_iter_next(&pages, NULL, &value))
      html_page_share(page, value);
  }
  if (objects) {
    const char *inherited_screen = NULL;
    gboolean mixed_screens = FALSE;
    if (old) {
      GHashTableIter it; gpointer key;
      g_hash_table_iter_init(&it, old->members);
      while (g_hash_table_iter_next(&it, &key, NULL)) {
        Shape *s = doc_find(d, key);
        if (!s) continue;
        if (inherited_screen && strcmp(inherited_screen, s->screen)) mixed_screens = TRUE;
        inherited_screen = s->screen;
      }
    }
    GHashTable *wanted = g_hash_table_new(g_str_hash, g_str_equal);
    for (guint i = 0; i < json_array_get_length(objects); i++) {
      JsonNode *node = json_array_get_element(objects, i);
      if (!JSON_NODE_HOLDS_OBJECT(node)) {
        g_hash_table_unref(wanted);
        return fail(error, "Invalid compiled object");
      }
      const char *key = jstr(json_node_get_object(node), "id", "");
      if (!*key || g_hash_table_contains(wanted, key) ||
          (doc_find(d, key) &&
           (!old || !g_hash_table_contains(old->members, key)))) {
        g_hash_table_unref(wanted);
        return fail(error, "HTML ID collides with another object");
      }
      g_hash_table_add(wanted, (gpointer)key);
    }
    guint anchor = d->shapes->len;
    if (old) {
      for (guint i = 0; i < d->shapes->len; i++)
        if (g_hash_table_contains(old->members,
                                  ((Shape *)d->shapes->pdata[i])->id)) {
          anchor = i;
          break;
        }
      GHashTableIter it;
      gpointer key;
      g_hash_table_iter_init(&it, old->members);
      while (g_hash_table_iter_next(&it, &key, NULL))
        if (!g_hash_table_contains(wanted, key) && doc_find(copy, key)) {
          JsonNode *cmd = json_object_node();
          JsonObject *o = json_node_get_object(cmd);
          json_object_set_string_member(o, "op", "delete");
          json_object_set_string_member(o, "id", key);
          gboolean ok = execute(copy, o, error);
          json_node_free(cmd);
          if (!ok) {
            g_hash_table_unref(wanted);
            return FALSE;
          }
        }
    }
    for (guint i = 0; i < json_array_get_length(objects); i++) {
      Shape *next =
          shape_parse(json_array_get_object_element(objects, i), error);
      if (!next) {
        g_hash_table_unref(wanted);
        return FALSE;
      }
      Shape *previous = doc_find(copy, next->id);
      if (previous) {
        shape_string_set(&next->screen, previous->screen);
        shape_string_set(&next->action, previous->action);
        shape_string_set(&next->target, previous->target);
        if (!*next->role && *previous->role)
          shape_string_set(&next->role, previous->role);
        if (!next->layout && previous->layout)
          next->layout = shape_layout_ref(previous->layout);
        if (shape_in_active_layout(d, previous))
          shape_string_set(&next->parent, previous->parent);
        next->rev = previous->rev;
        if (shape_equal(next, previous)) {
          shape_free(next);
          continue;
        }
        for (guint j = 0; j < copy->shapes->len; j++)
          if (copy->shapes->pdata[j] == previous) {
            stage_replace(copy, j, next);
            break;
          }
      } else {
        if (inherited_screen && !mixed_screens)
          shape_string_set(&next->screen, inherited_screen);
        if (copy->shapes->len >= LD_MAX_OBJECTS) {
          shape_free(next);
          g_hash_table_unref(wanted);
          return fail(error, "HTML page exceeds object limit");
        }
        g_ptr_array_add(copy->shapes, next);
        g_hash_table_insert(copy->staged, g_strdup(next->id), next);
        copy->indexed_count = 0;
      }
    }
    GPtrArray *ordered = g_ptr_array_new();
    guint outside = 0;
    gboolean inserted = FALSE;
    for (guint i = 0; i < copy->shapes->len; i++) {
      Shape *shape = copy->shapes->pdata[i];
      if (g_hash_table_contains(wanted, shape->id))
        continue;
      if (!inserted && outside >= anchor) {
        for (guint j = 0; j < json_array_get_length(objects); j++)
          g_ptr_array_add(
              ordered,
              doc_find(copy, jstr(json_array_get_object_element(objects, j),
                                  "id", "")));
        inserted = TRUE;
      }
      g_ptr_array_add(ordered, shape);
      outside++;
    }
    if (!inserted)
      for (guint j = 0; j < json_array_get_length(objects); j++)
        g_ptr_array_add(
            ordered,
            doc_find(copy, jstr(json_array_get_object_element(objects, j), "id",
                                "")));
    g_ptr_array_unref(copy->shapes);
    copy->shapes = ordered;
    copy->indexed_count = 0;
    GHashTableIter it;
    gpointer key;
    g_hash_table_iter_init(&it, wanted);
    while (g_hash_table_iter_next(&it, &key, NULL))
      g_hash_table_add(copy->reordered, g_strdup(key));
    g_hash_table_unref(wanted);
  }
  GHashTable *change = g_hash_table_new(g_str_hash, g_str_equal);
  g_hash_table_insert(change, (gpointer)id, page);
  html_pages_restore(copy, change);
  g_hash_table_unref(change);
  if (copy->html_pages) {
    if (g_hash_table_size(copy->html_pages) > 32)
      return fail(error, "HTML page limit is 32");
    gsize total = 0;
    GHashTableIter it;
    gpointer value;
    g_hash_table_iter_init(&it, copy->html_pages);
    while (g_hash_table_iter_next(&it, NULL, &value))
      total += g_bytes_get_size(((HtmlPage *)value)->source) - 1;
    if (total > LD_MAX_HTML_TOTAL)
      return fail(error, "HTML sources exceed 1 MiB total");
  }
  return TRUE;
}
static gboolean html_shape_equal(const Shape *a, const Shape *b) {
  if (!a || !b) return a == b;
  Shape view = *b;
  view.screen = a->screen; view.action = a->action; view.target = a->target;
  view.prototype_start = a->prototype_start;
  return shape_equal(a, &view);
}
typedef struct {
  Doc *orig;
  Doc *copy;
  GHashTable *pos_cache; /* lazy fallback: borrowed id -> GUINT_TO_POINTER(idx+1) */
} LayoutCopyLookup;

static gboolean layout_copy_find_index(LayoutCopyLookup *cl, const char *id,
                                       guint *out_idx) {
  if (!id || !*id)
    return FALSE;
  if (!cl->pos_cache && cl->orig && cl->orig->positions) {
    gpointer p = g_hash_table_lookup(cl->orig->positions, id);
    if (p) {
      guint i = GPOINTER_TO_UINT(p) - 1;
      if (i < cl->copy->shapes->len &&
          !strcmp(((Shape *)cl->copy->shapes->pdata[i])->id, id)) {
        *out_idx = i;
        return TRUE;
      }
    }
    if ((!cl->copy->deleted || g_hash_table_size(cl->copy->deleted) == 0) &&
        (!cl->copy->reordered || g_hash_table_size(cl->copy->reordered) == 0) &&
        cl->copy->shapes->len == cl->orig->shapes->len)
      return FALSE;
  }
  if (!cl->pos_cache) {
    cl->pos_cache = g_hash_table_new(g_str_hash, g_str_equal);
    for (guint i = 0; i < cl->copy->shapes->len; i++)
      g_hash_table_insert(cl->pos_cache,
                          ((Shape *)cl->copy->shapes->pdata[i])->id,
                          GUINT_TO_POINTER(i + 1));
  }
  gpointer p = g_hash_table_lookup(cl->pos_cache, id);
  if (!p)
    return FALSE;
  *out_idx = GPOINTER_TO_UINT(p) - 1;
  return TRUE;
}

static GArray *layout_copy_group_indices(LayoutCopyLookup *cl,
                                         const char *parent) {
  GArray *out = g_array_new(FALSE, FALSE, sizeof(guint));
  if (!parent || !*parent)
    return out;
  GHashTable *seen = g_hash_table_new(g_str_hash, g_str_equal);
  GPtrArray *og =
      cl->orig->groups ? g_hash_table_lookup(cl->orig->groups, parent) : NULL;
  for (guint i = 0; og && i < og->len; i++) {
    Shape *os = og->pdata[i];
    guint idx = 0;
    if (layout_copy_find_index(cl, os->id, &idx)) {
      Shape *ns = cl->copy->shapes->pdata[idx];
      if (!strcmp(ns->parent, parent) && !g_hash_table_contains(seen, ns->id)) {
        g_hash_table_add(seen, ns->id);
        g_array_append_val(out, idx);
      }
    }
  }
  if (cl->copy->staged) {
    GHashTableIter it;
    gpointer val;
    g_hash_table_iter_init(&it, cl->copy->staged);
    while (g_hash_table_iter_next(&it, NULL, &val)) {
      Shape *ns = val;
      if (!strcmp(ns->parent, parent) && !g_hash_table_contains(seen, ns->id)) {
        guint idx = 0;
        if (layout_copy_find_index(cl, ns->id, &idx)) {
          g_hash_table_add(seen, ns->id);
          g_array_append_val(out, idx);
        }
      }
    }
  }
  g_hash_table_unref(seen);
  return out;
}

static void layout_add_affected(Shape *r, GHashTable *ac_set, GPtrArray *ac_list,
                                GHashTable *as_set, GPtrArray *as_list) {
  if (!r || !r->layout)
    return;
  if (r->layout->kind == SHAPE_LAYOUT_CARD_STACK) {
    if (!g_hash_table_contains(ac_set, r->id)) {
      g_hash_table_add(ac_set, r->id);
      g_ptr_array_add(ac_list, r->id);
    }
  } else if (r->layout->kind == SHAPE_LAYOUT_SHARED_INSTANCE) {
    if (!g_hash_table_contains(as_set, r->id)) {
      g_hash_table_add(as_set, r->id);
      g_ptr_array_add(as_list, r->id);
    }
  }
}

static void layout_mark_dependency(Doc *orig, const char *id, const char *parent,
                                   GHashTable *ac_set, GPtrArray *ac_list,
                                   GHashTable *as_set, GPtrArray *as_list) {
  if (id && *id && orig->layout_by_member)
    layout_add_affected(g_hash_table_lookup(orig->layout_by_member, id), ac_set,
                        ac_list, as_set, as_list);
  if (parent && *parent && orig->layout_by_group)
    layout_add_affected(g_hash_table_lookup(orig->layout_by_group, parent),
                        ac_set, ac_list, as_set, as_list);
  if (id && *id && orig->shared_by_template) {
    GPtrArray *insts = g_hash_table_lookup(orig->shared_by_template, id);
    for (guint i = 0; insts && i < insts->len; i++)
      layout_add_affected(insts->pdata[i], ac_set, ac_list, as_set, as_list);
  }
  if (parent && *parent && orig->shared_by_template_group) {
    GPtrArray *insts =
        g_hash_table_lookup(orig->shared_by_template_group, parent);
    for (guint i = 0; insts && i < insts->len; i++)
      layout_add_affected(insts->pdata[i], ac_set, ac_list, as_set, as_list);
  }
}

static gboolean layout_apply_rect(Doc *copy, guint idx, double nx, double ny,
                                  double nw, double nh, GError **error) {
  Shape *s = copy->shapes->pdata[idx];
  if (!coord(nx) || !coord(ny) || !coord(nw) || !coord(nh) ||
      !coord(nx + nw) || !coord(ny + nh) || nw < 1 || nh < 1)
    return fail(error, "Layout reflow on '%s' exceeds native geometry limits",
                s->id);
  if (visual_has_vector(s->visual)) {
    double vx, vy, vw, vh;
    visual_vector_bounds(s->visual, nx, ny, nw, nh, &vx, &vy, &vw, &vh);
    if (!coord(vx) || !coord(vy) || !coord(vx + vw) || !coord(vy + vh))
      return fail(error, "Layout reflow on vector '%s' exceeds ink limits",
                  s->id);
  }
  if (fabs(s->x - nx) <= 1e-9 && fabs(s->y - ny) <= 1e-9 &&
      fabs(s->w - nw) <= 1e-9 && fabs(s->h - nh) <= 1e-9)
    return TRUE;
  double dx = nx - s->x, dy = ny - s->y;
  s = stage_write(copy, idx);
  s->x = nx;
  s->y = ny;
  s->w = nw;
  s->h = nh;
  for (guint k = 0; k < s->points->len; k++) {
    Point *p = &g_array_index(s->points, Point, k);
    p->x += dx;
    p->y += dy;
    if (!coord(p->x) || !coord(p->y))
      return fail(error, "Layout reflow point on '%s' exceeds coordinate limits",
                  s->id);
  }
  return TRUE;
}
typedef struct {
  Shape *root;
  Shape *orig_root;
  int role; /* 0=root, 1=photo, 2=title, 3=price, 4=quantity, 5=badge */
} LayoutMemberRef;
static gboolean doc_layout_process(Doc *orig, Doc *copy, JsonArray *cmds,
                                   gboolean from_html,
                                   gboolean *out_touched_layouts,
                                   GError **error) {
  if (out_touched_layouts)
    *out_touched_layouts = FALSE;
  ensure_index(orig);
  if (!orig->has_layouts) {
    gboolean staged_layout = FALSE;
    if (copy->staged) {
      GHashTableIter it;
      gpointer val;
      g_hash_table_iter_init(&it, copy->staged);
      while (g_hash_table_iter_next(&it, NULL, &val)) {
        if (((Shape *)val)->layout) {
          staged_layout = TRUE;
          break;
        }
      }
    }
    if (!staged_layout)
      return TRUE;
  }

  GHashTable *affected_cards = g_hash_table_new(g_str_hash, g_str_equal);
  GPtrArray *card_ids = g_ptr_array_new();
  GHashTable *affected_shared = g_hash_table_new(g_str_hash, g_str_equal);
  GPtrArray *shared_ids = g_ptr_array_new();
  GHashTable *explicit_layout = g_hash_table_new(g_str_hash, g_str_equal);

  for (guint i = 0; i < json_array_get_length(cmds); i++) {
    JsonNode *n = json_array_get_element(cmds, i);
    if (!JSON_NODE_HOLDS_OBJECT(n))
      continue;
    JsonObject *c = json_node_get_object(n);
    if (!strcmp(jstr(c, "op", ""), "layout")) {
      const char *cid = jstr(c, "id", "");
      g_hash_table_add(explicit_layout, (gpointer)cid);
      Shape *os = doc_find(orig, cid);
      if (os)
        layout_add_affected(os, affected_cards, card_ids, affected_shared,
                            shared_ids);
    }
  }
  if (copy->staged) {
    GHashTableIter it;
    gpointer val;
    g_hash_table_iter_init(&it, copy->staged);
    while (g_hash_table_iter_next(&it, NULL, &val)) {
      Shape *ns = val;
      if (ns->layout)
        layout_add_affected(ns, affected_cards, card_ids, affected_shared,
                            shared_ids);
      layout_mark_dependency(orig, ns->id, ns->parent, affected_cards, card_ids,
                             affected_shared, shared_ids);
      Shape *os = doc_find(orig, ns->id);
      if (os) {
        if (os->layout)
          layout_add_affected(os, affected_cards, card_ids, affected_shared,
                              shared_ids);
        layout_mark_dependency(orig, os->id, os->parent, affected_cards,
                               card_ids, affected_shared, shared_ids);
      }
    }
  }
  if (copy->deleted) {
    GHashTableIter it;
    gpointer key;
    g_hash_table_iter_init(&it, copy->deleted);
    while (g_hash_table_iter_next(&it, &key, NULL)) {
      Shape *os = doc_find(orig, key);
      layout_mark_dependency(orig, key, os ? os->parent : "", affected_cards,
                             card_ids, affected_shared, shared_ids);
    }
  }

  /* Fast exit: unrelated edits touch zero layouts -> zero scans, zero Pango. */
  if (card_ids->len == 0 && shared_ids->len == 0) {
    g_hash_table_unref(explicit_layout);
    g_ptr_array_unref(shared_ids);
    g_hash_table_unref(affected_shared);
    g_ptr_array_unref(card_ids);
    g_hash_table_unref(affected_cards);
    return TRUE;
  }
  if (out_touched_layouts)
    *out_touched_layouts = TRUE;

  LayoutCopyLookup cl = {.orig = orig, .copy = copy, .pos_cache = NULL};
  gboolean ok = TRUE;

  /* Pass 1: Auto-detach pre-existing affected card_stack roots when an explicit
   * native delete or ungroup breaks membership. HTML replacement never silently
   * detaches; incompatible HTML changes reject atomically in Pass 3. */
  for (guint ci = 0; !from_html && ci < card_ids->len; ci++) {
    const char *rid = card_ids->pdata[ci];
    guint idx = 0;
    if (!layout_copy_find_index(&cl, rid, &idx))
      continue;
    Shape *root = copy->shapes->pdata[idx];
    if (!root->layout || root->layout->kind != SHAPE_LAYOUT_CARD_STACK)
      continue;
    if (g_hash_table_contains(explicit_layout, root->id))
      continue;
    Shape *orig_root = doc_find(orig, root->id);
    if (!orig_root || !orig_root->layout ||
        orig_root->layout->kind != SHAPE_LAYOUT_CARD_STACK)
      continue;
    gboolean broken = !*root->parent;
    const ShapeLayout *l = root->layout;
    const char *req[4] = {l->photo_id, l->title_id, l->price_id,
                          l->quantity_id};
    for (int k = 0; k < 4 && !broken; k++) {
      guint midx = 0;
      if (!layout_copy_find_index(&cl, req[k], &midx))
        broken = TRUE;
      else {
        Shape *m = copy->shapes->pdata[midx];
        if (strcmp(m->parent, root->parent) != 0)
          broken = TRUE;
      }
    }
    if (broken) {
      root = stage_write(copy, idx);
      g_clear_pointer(&root->layout, shape_layout_unref);
      continue;
    }
    if (*l->badge_id) {
      guint bidx = 0;
      Shape *b = layout_copy_find_index(&cl, l->badge_id, &bidx)
                     ? copy->shapes->pdata[bidx]
                     : NULL;
      if (!b || strcmp(b->parent, root->parent) != 0) {
        ShapeLayout *next = shape_layout_card_new(
            l->padding, l->gap, l->photo_id, l->title_id, l->price_id,
            l->quantity_id, "", l->badge_offset_x, l->badge_offset_y);
        root = stage_write(copy, idx);
        shape_layout_unref(root->layout);
        root->layout = next;
      }
    }
  }

  /* Pass 2: Reject direct edits to stack-owned axes on surviving pre-existing
   * affected card_stack layouts unless they match whole-group translation. */
  if (card_ids->len > 0) {
    GHashTable *owned =
        g_hash_table_new_full(g_str_hash, g_str_equal, NULL, g_free);
    for (guint ci = 0; ci < card_ids->len; ci++) {
      const char *rid = card_ids->pdata[ci];
      guint idx = 0;
      if (!layout_copy_find_index(&cl, rid, &idx))
        continue;
      Shape *root = copy->shapes->pdata[idx];
      if (!root->layout || root->layout->kind != SHAPE_LAYOUT_CARD_STACK)
        continue;
      Shape *orig_root = doc_find(orig, root->id);
      if (!orig_root || !orig_root->layout ||
          orig_root->layout->kind != SHAPE_LAYOUT_CARD_STACK)
        continue;
      const ShapeLayout *l = root->layout;
      const char *ids[6] = {root->id, l->photo_id, l->title_id,
                            l->price_id, l->quantity_id, l->badge_id};
      for (int r = 0; r < 6; r++) {
        if (r == 5 && !*ids[r])
          continue;
        LayoutMemberRef *ref = g_new(LayoutMemberRef, 1);
        ref->root = root;
        ref->orig_root = orig_root;
        ref->role = r;
        g_hash_table_replace(owned, (gpointer)ids[r], ref);
      }
    }
    for (guint i = 0; ok && i < json_array_get_length(cmds); i++) {
      JsonNode *n = json_array_get_element(cmds, i);
      if (!JSON_NODE_HOLDS_OBJECT(n))
        continue;
      JsonObject *c = json_node_get_object(n);
      const char *op = jstr(c, "op", "");
      const char *cid = jstr(c, "id", "");
      LayoutMemberRef *ref = g_hash_table_lookup(owned, cid);
      if (!ref)
        continue;
      Shape *orig_s = doc_find(orig, cid);
      if (!orig_s)
        continue;
      double root_dx = ref->root->x - ref->orig_root->x;
      double root_dy = ref->root->y - ref->orig_root->y;
      if (ref->role == 0) {
        if (!strcmp(op, "update") || !strcmp(op, "resize")) {
          JsonNode *chn = member(c, "changes");
          JsonObject *ch = chn && JSON_NODE_HOLDS_OBJECT(chn)
                               ? json_node_get_object(chn)
                               : NULL;
          if (ch && json_object_has_member(ch, "h") &&
              fabs(jnum(ch, "h", orig_s->h) - orig_s->h) > 1e-6) {
            ok = fail(
                error,
                "Cannot directly edit stack-owned height on card_stack root "
                "'%s'; edit photo height/title content or detach with "
                "{\"op\":\"layout\",\"action\":\"detach\",\"id\":\"%s\"}",
                ref->root->id, ref->root->id);
          }
        }
      } else {
        if (!strcmp(op, "move")) {
          double dx = jnum(c, "dx", 0), dy = jnum(c, "dy", 0);
          if (fabs(dx - root_dx) > 1e-6 || fabs(dy - root_dy) > 1e-6) {
            ok = fail(
                error,
                "Cannot directly move stack-owned member '%s' in card_stack "
                "'%s'; move root '%s' or detach with "
                "{\"op\":\"layout\",\"action\":\"detach\",\"id\":\"%s\"}",
                cid, ref->root->id, ref->root->id, ref->root->id);
          }
        } else if (!strcmp(op, "update") || !strcmp(op, "resize")) {
          JsonNode *chn = member(c, "changes");
          JsonObject *ch = chn && JSON_NODE_HOLDS_OBJECT(chn)
                               ? json_node_get_object(chn)
                               : NULL;
          if (ch) {
            const char *bad_axis = NULL;
            if (json_object_has_member(ch, "x") &&
                fabs(jnum(ch, "x", orig_s->x) - (orig_s->x + root_dx)) > 1e-6)
              bad_axis = "x";
            else if (json_object_has_member(ch, "y") &&
                     fabs(jnum(ch, "y", orig_s->y) - (orig_s->y + root_dy)) >
                         1e-6)
              bad_axis = "y";
            else if (ref->role != 5 && json_object_has_member(ch, "w") &&
                     fabs(jnum(ch, "w", orig_s->w) - orig_s->w) > 1e-6)
              bad_axis = "w";
            else if (ref->role == 2 && json_object_has_member(ch, "h") &&
                     fabs(jnum(ch, "h", orig_s->h) - orig_s->h) > 1e-6)
              bad_axis = "h";
            if (bad_axis) {
              ok = fail(
                  error,
                  "Cannot directly edit stack-owned '%s' on '%s' in card_stack "
                  "'%s'; edit root/photo height/title content or detach with "
                  "{\"op\":\"layout\",\"action\":\"detach\",\"id\":\"%s\"}",
                  bad_axis, cid, ref->root->id, ref->root->id);
            }
          }
        }
      }
    }
    g_hash_table_unref(owned);
  }

  /* Pass 3: Validate and reflow only affected active card_stack layouts. */
  if (ok && card_ids->len > 0) {
    GHashTable *claimed = g_hash_table_new(g_str_hash, g_str_equal);
    for (guint ci = 0; ok && ci < card_ids->len; ci++) {
      const char *rid = card_ids->pdata[ci];
      guint root_idx = 0;
      if (!layout_copy_find_index(&cl, rid, &root_idx))
        continue;
      Shape *root = copy->shapes->pdata[root_idx];
      if (!root->layout || root->layout->kind != SHAPE_LAYOUT_CARD_STACK)
        continue;
      const ShapeLayout *l = root->layout;
      if (strcmp(root->type, "rectangle") && strcmp(root->type, "rounded")) {
        ok = fail(error, "card_stack root '%s' must be rectangle or rounded",
                  root->id);
        break;
      }
      if (!*root->parent) {
        ok = fail(error, "card_stack root '%s' must belong to a group",
                  root->id);
        break;
      }
      double cw = root->w - 2 * l->padding;
      if (!coord(cw) || cw < 1) {
        ok = fail(error,
                  "card_stack root '%s' width %.1f is too narrow for padding "
                  "%.1f",
                  root->id, root->w, l->padding);
        break;
      }
      Shape *prev_owner =
          orig->layout_by_member
              ? g_hash_table_lookup(orig->layout_by_member, root->id)
              : NULL;
      if (g_hash_table_contains(claimed, root->id) ||
          (prev_owner && strcmp(prev_owner->id, root->id) != 0 &&
           !g_hash_table_contains(affected_cards, prev_owner->id) &&
           !g_hash_table_contains(affected_shared, prev_owner->id))) {
        ok = fail(error, "Nested or overlapping card_stack on '%s'", root->id);
        break;
      }
      g_hash_table_add(claimed, root->id);
      const char *mids[5] = {l->photo_id, l->title_id, l->price_id,
                             l->quantity_id, l->badge_id};
      guint idxs[5] = {0};
      Shape *ms[5] = {NULL};
      for (int k = 0; k < 5 && ok; k++) {
        if (k == 4 && !*mids[k])
          continue;
        if (!layout_copy_find_index(&cl, mids[k], &idxs[k])) {
          ok = fail(error, "card_stack '%s' references missing member '%s'",
                    root->id, mids[k]);
          break;
        }
        Shape *m = copy->shapes->pdata[idxs[k]];
        if (!shape_layout_geometry_supported(m)) {
          ok = fail(error,
                    "Unsupported shape type '%s' on '%s' in card_stack '%s'; "
                    "pen, line, arrow, and frame shapes cannot participate in "
                    "card_stack layouts",
                    m->type, m->id, root->id);
          break;
        }
        Shape *m_owner = orig->layout_by_member
                             ? g_hash_table_lookup(orig->layout_by_member, m->id)
                             : NULL;
        gboolean owned_elsewhere =
            m_owner && strcmp(m_owner->id, root->id) != 0 &&
            !g_hash_table_contains(affected_cards, m_owner->id) &&
            !g_hash_table_contains(affected_shared, m_owner->id);
        if (m == root || shape_is_frame(m) || m->layout ||
            g_hash_table_contains(claimed, m->id) || owned_elsewhere) {
          ok = fail(error,
                    "Invalid, nested, or duplicate card_stack member '%s' on "
                    "'%s'",
                    m->id, root->id);
          break;
        }
        if (strcmp(m->parent, root->parent) != 0) {
          ok = fail(
              error,
              "card_stack member '%s' must be in the same group as root '%s'",
              m->id, root->id);
          break;
        }
        if (strcmp(m->screen, root->screen) != 0) {
          ok = fail(error,
                    "card_stack member '%s' must be on the same screen as root "
                    "'%s'; detach layout first",
                    m->id, root->id);
          break;
        }
        if (k == 1 &&
            (strcmp(m->type, "text") != 0 || strcmp(m->fit, "wrap") != 0)) {
          ok = fail(error, "card_stack title '%s' must be wrapping text", m->id);
          break;
        }
        g_hash_table_add(claimed, m->id);
        ms[k] = m;
      }
      if (!ok)
        break;
      double x = root->x + l->padding;
      double cur_y = root->y + l->padding;
      double photo_y = cur_y;
      double photo_h = ms[0]->h;
      double title_h = shape_text_measure_height(ms[1], cw);
      double price_h = ms[2]->h;
      double qty_h = ms[3]->h;
      double title_y = photo_y + photo_h + l->gap;
      double price_y = title_y + title_h + l->gap;
      double qty_y = price_y + price_h + l->gap;
      double root_h = (qty_y + qty_h + l->padding) - root->y;
      if (!layout_apply_rect(copy, idxs[0], x, photo_y, cw, photo_h, error) ||
          !layout_apply_rect(copy, idxs[1], x, title_y, cw, title_h, error) ||
          !layout_apply_rect(copy, idxs[2], x, price_y, cw, price_h, error) ||
          !layout_apply_rect(copy, idxs[3], x, qty_y, cw, qty_h, error) ||
          !layout_apply_rect(copy, root_idx, root->x, root->y, root->w, root_h,
                             error)) {
        ok = FALSE;
        break;
      }
      if (ms[4]) {
        double bx = x + cw - ms[4]->w - l->badge_offset_x;
        double by = photo_y + l->badge_offset_y;
        if (!layout_apply_rect(copy, idxs[4], bx, by, ms[4]->w, ms[4]->h,
                               error)) {
          ok = FALSE;
          break;
        }
      }
    }
    g_hash_table_unref(claimed);
  }

  /* Pass 4 (shared_instance): Auto-detach pre-existing affected instances when
   * an explicit native delete/ungroup breaks template or member membership. */
  for (guint si = 0; ok && !from_html && si < shared_ids->len; si++) {
    const char *sid = shared_ids->pdata[si];
    guint idx = 0;
    if (!layout_copy_find_index(&cl, sid, &idx))
      continue;
    Shape *inst = copy->shapes->pdata[idx];
    if (!inst->layout || inst->layout->kind != SHAPE_LAYOUT_SHARED_INSTANCE)
      continue;
    if (g_hash_table_contains(explicit_layout, inst->id))
      continue;
    Shape *orig_inst = doc_find(orig, inst->id);
    if (!orig_inst || !orig_inst->layout ||
        orig_inst->layout->kind != SHAPE_LAYOUT_SHARED_INSTANCE)
      continue;
    guint tidx = 0;
    Shape *tpl = layout_copy_find_index(&cl, inst->layout->template_id, &tidx)
                     ? copy->shapes->pdata[tidx]
                     : NULL;
    if (!tpl || !*tpl->parent || !*inst->parent) {
      inst = stage_write(copy, idx);
      g_clear_pointer(&inst->layout, shape_layout_unref);
      continue;
    }
    gboolean part_lost = FALSE;
    GPtrArray *orig_grp =
        orig->groups ? g_hash_table_lookup(orig->groups, orig_inst->parent)
                     : NULL;
    for (guint j = 0; orig_grp && j < orig_grp->len && !part_lost; j++) {
      Shape *os = orig_grp->pdata[j];
      if (os == orig_inst)
        continue;
      guint nidx = 0;
      if (!layout_copy_find_index(&cl, os->id, &nidx) ||
          strcmp(((Shape *)copy->shapes->pdata[nidx])->parent, inst->parent) !=
              0)
        part_lost = TRUE;
    }
    if (part_lost) {
      inst = stage_write(copy, idx);
      g_clear_pointer(&inst->layout, shape_layout_unref);
    }
  }

  /* Pass 5 (shared_instance): Guard direct geometry edits on inherited parts
   * and instance root width/height for pre-existing affected instances. */
  if (ok && shared_ids->len > 0) {
    typedef struct {
      Shape *inst_root;
      Shape *orig_inst_root;
      gboolean is_root;
    } SharedMemberRef;
    GHashTable *shared_owned =
        g_hash_table_new_full(g_str_hash, g_str_equal, NULL, g_free);
    for (guint si = 0; si < shared_ids->len; si++) {
      const char *sid = shared_ids->pdata[si];
      guint idx = 0;
      if (!layout_copy_find_index(&cl, sid, &idx))
        continue;
      Shape *inst = copy->shapes->pdata[idx];
      if (!inst->layout || inst->layout->kind != SHAPE_LAYOUT_SHARED_INSTANCE)
        continue;
      Shape *orig_inst = doc_find(orig, inst->id);
      if (!orig_inst || !orig_inst->layout ||
          orig_inst->layout->kind != SHAPE_LAYOUT_SHARED_INSTANCE)
        continue;
      SharedMemberRef *rref = g_new(SharedMemberRef, 1);
      rref->inst_root = inst;
      rref->orig_inst_root = orig_inst;
      rref->is_root = TRUE;
      g_hash_table_replace(shared_owned, (gpointer)inst->id, rref);
      GArray *ig = layout_copy_group_indices(&cl, inst->parent);
      for (guint j = 0; j < ig->len; j++) {
        Shape *m = copy->shapes->pdata[g_array_index(ig, guint, j)];
        if (m == inst)
          continue;
        SharedMemberRef *mref = g_new(SharedMemberRef, 1);
        mref->inst_root = inst;
        mref->orig_inst_root = orig_inst;
        mref->is_root = FALSE;
        g_hash_table_replace(shared_owned, (gpointer)m->id, mref);
      }
      g_array_unref(ig);
    }
    for (guint i = 0; ok && i < json_array_get_length(cmds); i++) {
      JsonNode *n = json_array_get_element(cmds, i);
      if (!JSON_NODE_HOLDS_OBJECT(n))
        continue;
      JsonObject *c = json_node_get_object(n);
      const char *op = jstr(c, "op", "");
      const char *cid = jstr(c, "id", "");
      SharedMemberRef *ref = g_hash_table_lookup(shared_owned, cid);
      if (!ref)
        continue;
      Shape *orig_s = doc_find(orig, cid);
      if (!orig_s)
        continue;
      double rdx = ref->inst_root->x - ref->orig_inst_root->x;
      double rdy = ref->inst_root->y - ref->orig_inst_root->y;
      const char *tid = ref->inst_root->layout->template_id;
      if (ref->is_root) {
        if (!strcmp(op, "update") || !strcmp(op, "resize")) {
          JsonNode *chn = member(c, "changes");
          JsonObject *ch = chn && JSON_NODE_HOLDS_OBJECT(chn)
                               ? json_node_get_object(chn)
                               : NULL;
          if (ch && ((json_object_has_member(ch, "w") &&
                      fabs(jnum(ch, "w", orig_s->w) - orig_s->w) > 1e-6) ||
                     (json_object_has_member(ch, "h") &&
                      fabs(jnum(ch, "h", orig_s->h) - orig_s->h) > 1e-6))) {
            ok = fail(
                error,
                "Cannot directly resize inherited shared header root '%s'; "
                "edit template '%s' or unlink with "
                "{\"op\":\"layout\",\"action\":\"unlink\",\"id\":\"%s\"}",
                ref->inst_root->id, tid, ref->inst_root->id);
          }
        }
      } else {
        if (!strcmp(op, "move")) {
          double dx = jnum(c, "dx", 0), dy = jnum(c, "dy", 0);
          if (fabs(dx - rdx) > 1e-6 || fabs(dy - rdy) > 1e-6) {
            ok = fail(
                error,
                "Cannot directly move inherited shared header part '%s' "
                "(linked to template '%s'); move root '%s', edit template, or "
                "unlink with "
                "{\"op\":\"layout\",\"action\":\"unlink\",\"id\":\"%s\"}",
                cid, tid, ref->inst_root->id, ref->inst_root->id);
          }
        } else if (!strcmp(op, "update") || !strcmp(op, "resize")) {
          JsonNode *chn = member(c, "changes");
          JsonObject *ch = chn && JSON_NODE_HOLDS_OBJECT(chn)
                               ? json_node_get_object(chn)
                               : NULL;
          if (ch) {
            const char *bad_axis = NULL;
            if (json_object_has_member(ch, "x") &&
                fabs(jnum(ch, "x", orig_s->x) - (orig_s->x + rdx)) > 1e-6)
              bad_axis = "x";
            else if (json_object_has_member(ch, "y") &&
                     fabs(jnum(ch, "y", orig_s->y) - (orig_s->y + rdy)) > 1e-6)
              bad_axis = "y";
            else if (json_object_has_member(ch, "w") &&
                     fabs(jnum(ch, "w", orig_s->w) - orig_s->w) > 1e-6)
              bad_axis = "w";
            else if (json_object_has_member(ch, "h") &&
                     fabs(jnum(ch, "h", orig_s->h) - orig_s->h) > 1e-6)
              bad_axis = "h";
            if (bad_axis) {
              ok = fail(
                  error,
                  "Cannot directly edit inherited '%s' on shared header part "
                  "'%s' (linked to template '%s'); edit template or unlink "
                  "with {\"op\":\"layout\",\"action\":\"unlink\",\"id\":\"%s\"}",
                  bad_axis, cid, tid, ref->inst_root->id);
            }
          }
        }
      }
    }
    g_hash_table_unref(shared_owned);
  }

  /* Pass 6 (shared_instance): Validate only affected active shared_instance
   * links and propagate template relative geometry atomically with caps. */
  if (ok && shared_ids->len > 0) {
    GHashTable *tpl_inst_counts =
        g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    GHashTable *inst_parents = g_hash_table_new(g_str_hash, g_str_equal);
    guint cascade_changes = 0;
    for (guint si = 0; ok && si < shared_ids->len; si++) {
      const char *sid = shared_ids->pdata[si];
      guint inst_idx = 0;
      if (!layout_copy_find_index(&cl, sid, &inst_idx))
        continue;
      Shape *inst = copy->shapes->pdata[inst_idx];
      if (!inst->layout || inst->layout->kind != SHAPE_LAYOUT_SHARED_INSTANCE)
        continue;
      const char *tid = inst->layout->template_id;
      guint tpl_idx = 0;
      if (!layout_copy_find_index(&cl, tid, &tpl_idx)) {
        ok = fail(error, "Shared header template '%s' not found for '%s'", tid,
                  inst->id);
        break;
      }
      Shape *tpl = copy->shapes->pdata[tpl_idx];
      if (tpl == inst || !strcmp(inst->parent, tpl->parent)) {
        ok = fail(error,
                  "Shared header '%s' cannot link to itself or its own group",
                  inst->id);
        break;
      }
      if (shape_is_frame(inst) || shape_is_frame(tpl) ||
          !shape_layout_geometry_supported(inst) ||
          !shape_layout_geometry_supported(tpl)) {
        ok = fail(error,
                  "Unsupported shape type for shared header root '%s' or "
                  "template '%s'; pen, line, arrow, and frame shapes cannot "
                  "participate in shared layouts",
                  inst->id, tpl->id);
        break;
      }
      if (!*inst->parent || !*tpl->parent) {
        ok = fail(
            error,
            "Shared header instance '%s' and template '%s' must be flat groups",
            inst->id, tpl->id);
        break;
      }
      if (tpl->layout) {
        ok = fail(error,
                  "Shared header template '%s' cannot itself be a linked "
                  "instance or card_stack (no chained templates or cycles)",
                  tpl->id);
        break;
      }
      Shape *existing_group_owner =
          orig->layout_by_group
              ? g_hash_table_lookup(orig->layout_by_group, inst->parent)
              : NULL;
      if (g_hash_table_contains(inst_parents, inst->parent) ||
          (existing_group_owner &&
           strcmp(existing_group_owner->id, inst->id) != 0 &&
           !g_hash_table_contains(affected_shared, existing_group_owner->id) &&
           !g_hash_table_contains(affected_cards, existing_group_owner->id))) {
        ok = fail(error, "Group '%s' already has a shared_instance root",
                  inst->parent);
        break;
      }
      g_hash_table_add(inst_parents, inst->parent);
      guint cnt = 0;
      if (!g_hash_table_contains(tpl_inst_counts, tpl->id)) {
        GPtrArray *orig_insts =
            orig->shared_by_template
                ? g_hash_table_lookup(orig->shared_by_template, tpl->id)
                : NULL;
        for (guint oi = 0; orig_insts && oi < orig_insts->len; oi++) {
          Shape *oi_s = orig_insts->pdata[oi];
          if (!g_hash_table_contains(affected_shared, oi_s->id) &&
              (!copy->deleted || !g_hash_table_contains(copy->deleted, oi_s->id)))
            cnt++;
        }
      } else {
        cnt = GPOINTER_TO_UINT(g_hash_table_lookup(tpl_inst_counts, tpl->id));
      }
      cnt++;
      if (cnt > 200) {
        ok = fail(error,
                  "Shared header template '%s' exceeds the 200-instance "
                  "cascade limit",
                  tpl->id);
        break;
      }
      g_hash_table_replace(tpl_inst_counts, g_strdup(tpl->id),
                           GUINT_TO_POINTER(cnt));

      GArray *tg_idx = layout_copy_group_indices(&cl, tpl->parent);
      GArray *ig_idx = layout_copy_group_indices(&cl, inst->parent);
      GHashTable *tpl_roles = g_hash_table_new(g_str_hash, g_str_equal);
      GHashTable *inst_role_idx = g_hash_table_new(g_str_hash, g_str_equal);
      for (guint j = 0; ok && j < tg_idx->len; j++) {
        Shape *s = copy->shapes->pdata[g_array_index(tg_idx, guint, j)];
        if (!shape_layout_geometry_supported(s)) {
          ok = fail(error,
                    "Unsupported shape type '%s' on '%s' in shared header "
                    "template '%s'; pen, line, arrow, and frame shapes cannot "
                    "participate in shared layouts",
                    s->type, s->id, tpl->id);
          break;
        }
        if (shape_is_frame(s) || strcmp(s->screen, tpl->screen) != 0 ||
            (s != tpl && s->layout)) {
          ok = fail(error,
                    "Shared header template group '%s' must stay on one screen "
                    "with no nested layouts (object '%s')",
                    tpl->parent, s->id);
          break;
        }
        if (s != tpl) {
          if (!*s->role || g_hash_table_contains(tpl_roles, s->role)) {
            ok = fail(error,
                      "Shared header template '%s' member '%s' requires a "
                      "unique non-empty role",
                      tpl->id, s->id);
            break;
          }
          g_hash_table_insert(tpl_roles, s->role, s);
        }
      }
      for (guint j = 0; ok && j < ig_idx->len; j++) {
        guint cur_idx = g_array_index(ig_idx, guint, j);
        Shape *s = copy->shapes->pdata[cur_idx];
        if (!shape_layout_geometry_supported(s)) {
          ok = fail(error,
                    "Unsupported shape type '%s' on '%s' in shared header "
                    "instance '%s'; pen, line, arrow, and frame shapes cannot "
                    "participate in shared layouts",
                    s->type, s->id, inst->id);
          break;
        }
        if (shape_is_frame(s) || strcmp(s->screen, inst->screen) != 0 ||
            (s != inst && s->layout)) {
          ok = fail(error,
                    "Shared header instance group '%s' must stay on one screen "
                    "with no nested layouts (object '%s')",
                    inst->parent, s->id);
          break;
        }
        if (s != inst) {
          if (!*s->role || g_hash_table_contains(inst_role_idx, s->role)) {
            ok = fail(error,
                      "Shared header instance '%s' member '%s' requires a "
                      "unique non-empty role",
                      inst->id, s->id);
            break;
          }
          g_hash_table_insert(inst_role_idx, s->role,
                              GUINT_TO_POINTER(cur_idx + 1));
        }
      }
      if (ok &&
          (g_hash_table_size(tpl_roles) == 0 ||
           g_hash_table_size(tpl_roles) != g_hash_table_size(inst_role_idx))) {
        ok = fail(error,
                  "Shared header instance '%s' has incomplete or mismatched "
                  "role count against template '%s'",
                  inst->id, tpl->id);
      }
      if (ok) {
        gboolean root_changed = fabs(inst->w - tpl->w) > 1e-9 ||
                                fabs(inst->h - tpl->h) > 1e-9;
        if (!layout_apply_rect(copy, inst_idx, inst->x, inst->y, tpl->w, tpl->h,
                               error)) {
          ok = FALSE;
        } else if (root_changed) {
          cascade_changes++;
        }
        inst = copy->shapes->pdata[inst_idx];
        GHashTableIter rit;
        gpointer rkey, rval;
        g_hash_table_iter_init(&rit, tpl_roles);
        while (ok && g_hash_table_iter_next(&rit, &rkey, &rval)) {
          gpointer idx_ptr = g_hash_table_lookup(inst_role_idx, rkey);
          if (!idx_ptr) {
            ok = fail(error,
                      "Shared header instance '%s' is missing role '%s' "
                      "required by template '%s'",
                      inst->id, (const char *)rkey, tpl->id);
            break;
          }
          guint midx = GPOINTER_TO_UINT(idx_ptr) - 1;
          Shape *tp = rval;
          Shape *ip = copy->shapes->pdata[midx];
          double nx = inst->x + (tp->x - tpl->x);
          double ny = inst->y + (tp->y - tpl->y);
          double nw = tp->w;
          double nh = tp->h;
          gboolean p_changed = fabs(ip->x - nx) > 1e-9 ||
                               fabs(ip->y - ny) > 1e-9 ||
                               fabs(ip->w - nw) > 1e-9 ||
                               fabs(ip->h - nh) > 1e-9;
          if (!layout_apply_rect(copy, midx, nx, ny, nw, nh, error)) {
            ok = FALSE;
            break;
          }
          if (p_changed) {
            cascade_changes++;
            if (cascade_changes > 1000) {
              ok = fail(
                  error,
                  "Shared header cascade exceeds the 1000 changed-object "
                  "budget");
              break;
            }
          }
        }
      }
      g_hash_table_unref(tpl_roles);
      g_hash_table_unref(inst_role_idx);
      g_array_unref(tg_idx);
      g_array_unref(ig_idx);
    }
    g_hash_table_unref(inst_parents);
    g_hash_table_unref(tpl_inst_counts);
  }

  g_clear_pointer(&cl.pos_cache, g_hash_table_unref);
  g_hash_table_unref(explicit_layout);
  g_ptr_array_unref(shared_ids);
  g_hash_table_unref(affected_shared);
  g_ptr_array_unref(card_ids);
  g_hash_table_unref(affected_cards);
  return ok;
}
static gboolean doc_apply_internal(Doc *d, JsonArray *cmds, const char *actor,
                                   const char *html_id, HtmlPage *html_page,
                                   JsonArray *desired, gboolean dry_run,
                                   Doc **out_staged, GPtrArray **out_changed_ids,
                                   GError **error) {
  if (json_array_get_length(cmds) > 10000)
    return fail(error, "Edit exceeds 10000 commands");
  Doc *copy = doc_new(d->name);
  g_ptr_array_unref(copy->shapes);
  copy->shapes = g_ptr_array_new();
  copy->html_pages = html_pages_copy(d->html_pages);
  copy->explicit_geometry = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  copy->deleted = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  for (guint i = 0; i < json_array_get_length(cmds); i++) {
    JsonNode *n = json_array_get_element(cmds, i);
    if (!JSON_NODE_HOLDS_OBJECT(n)) continue;
    JsonObject *c = json_node_get_object(n);
    const char *op = jstr(c, "op", "");
    JsonNode *changes = member(c, "changes");
    gboolean geometry = !strcmp(op, "move");
    if (changes && JSON_NODE_HOLDS_OBJECT(changes)) {
      JsonObject *ch = json_node_get_object(changes);
      geometry |= json_object_has_member(ch, "x") || json_object_has_member(ch, "y");
    }
    if (geometry)
      g_hash_table_add(copy->explicit_geometry, g_strdup(jstr(c, "id", "")));
  }
  copy->staged = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                                       (GDestroyNotify)shape_free);
  copy->reordered =
      g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  for (guint i = 0; i < d->shapes->len; i++)
    g_ptr_array_add(copy->shapes, g_ptr_array_index(d->shapes, i));
  for (guint i = 0; i < json_array_get_length(cmds); i++) {
    JsonNode *n = json_array_get_element(cmds, i);
    if (!JSON_NODE_HOLDS_OBJECT(n) ||
        !execute(copy, json_node_get_object(n), error)) {
      if (!error || !*error)
        fail(error, "Commands must be objects");
      if (error && *error)
        g_prefix_error(error, "command[%u]: ", i);
      doc_free(copy);
      return FALSE;
    }
  }
  if (html_id) {
    if (!html_stage(copy, d, html_id, html_page, desired, error)) {
      doc_free(copy);
      return FALSE;
    }
  }
  gboolean touched_layouts = FALSE;
  if (!doc_layout_process(d, copy, cmds, html_id != NULL, &touched_layouts,
                          error)) {
    doc_free(copy);
    return FALSE;
  }
  if (html_id && !doc_validate_layouts_array(copy->shapes, error)) {
    doc_free(copy);
    return FALSE;
  }
  if (!html_id && d->html_pages) {
    GHashTableIter it;
    gpointer key, value;
    g_hash_table_iter_init(&it, d->html_pages);
    while (g_hash_table_iter_next(&it, &key, &value)) {
      HtmlPage *page = value;
      if (page->paused)
        continue;
      gboolean changed = FALSE;
      GHashTableIter members;
      gpointer id;
      g_hash_table_iter_init(&members, page->members);
      while (g_hash_table_iter_next(&members, &id, NULL)) {
        Shape *before = doc_find(d, id), *after = doc_find(copy, id);
        if (!html_shape_equal(before, after) ||
            (g_hash_table_contains(copy->reordered, id) &&
             g_hash_table_lookup(d->positions, id) !=
                 g_hash_table_lookup(copy->positions, id))) {
          changed = TRUE;
          break;
        }
      }
      if (changed)
        g_hash_table_replace(copy->html_pages, g_strdup(key),
                             html_page_pause(page));
    }
  }
  for (guint i = 0; i < copy->shapes->len; i++) {
    Shape *s = g_ptr_array_index(copy->shapes, i);
    if (g_hash_table_lookup(copy->staged, s->id) == s) {
      JsonNode *validated = shape_json(s);
      Shape *valid = shape_parse(json_node_get_object(validated), error);
      json_node_free(validated);
      if (!valid) {
        doc_free(copy);
        return FALSE;
      }
      shape_free(valid);
    }
    if ((*s->from && (!doc_find(copy, s->from) || !strcmp(s->from, s->id))) ||
        (*s->to && (!doc_find(copy, s->to) || !strcmp(s->to, s->id)))) {
      doc_free(copy);
      return fail(error, "Connector references missing or self object");
    }
  }
  if (!frames_validate(copy, error)) {
    doc_free(copy);
    return FALSE;
  }
  frames_order(copy);
  if (d->rev >= 9007199254740990ULL) {
    doc_free(copy);
    return fail(error, "Revision limit reached");
  }
  JsonNode *before = diff_side(d, copy, copy->reordered),
           *after = diff_side(copy, d, copy->reordered);
  GHashTable *html_before = html_pages_delta(d->html_pages, copy->html_pages),
             *html_after = html_pages_delta(copy->html_pages, d->html_pages);
  if (html_id) {
    GHashTable *changes = g_hash_table_new(g_str_hash, g_str_equal);
    JsonArray *sides[] = {json_node_get_array(before),
                          json_node_get_array(after)};
    for (guint j = 0; j < 2; j++)
      for (guint i = 0; i < json_array_get_length(sides[j]); i++)
        g_hash_table_add(
            changes, (gpointer)jstr(json_array_get_object_element(sides[j], i),
                                    "id", ""));
    gboolean too_many = g_hash_table_size(changes) > 1000;
    g_hash_table_unref(changes);
    if (too_many) {
      g_clear_pointer(&html_before, g_hash_table_unref);
      g_clear_pointer(&html_after, g_hash_table_unref);
      json_node_free(before);
      json_node_free(after);
      doc_free(copy);
      return fail(error, "Expanded HTML action exceeds 1000 changed objects");
    }
  }
  if (!json_array_get_length(json_node_get_array(before)) &&
      !json_array_get_length(json_node_get_array(after)) && !html_before &&
      !html_after) {
    json_node_free(before);
    json_node_free(after);
    if (dry_run && out_staged) {
      doc_reindex(copy);
      *out_staged = copy;
      if (out_changed_ids)
        *out_changed_ids = g_ptr_array_new_with_free_func(g_free);
    } else {
      doc_free(copy);
    }
    return TRUE;
  }
  for (guint i = 0; i < json_array_get_length(json_node_get_array(after));
       i++) {
    JsonObject *o =
        json_array_get_object_element(json_node_get_array(after), i);
    Shape *s = doc_find(copy, jstr(o, "id", "")), *old = doc_find(d, s->id);
    for (guint j = 0; j < copy->shapes->len; j++)
      if (g_ptr_array_index(copy->shapes, j) == s) {
        s = stage_write(copy, j);
        break;
      }
    s->rev = MAX(d->rev + 1, old ? old->rev + 1 : 1);
    json_object_set_int_member(o, "revision", s->rev);
  }
  Doc measure = *d;
  measure.shapes = copy->shapes;
  measure.rev = d->rev + 1;
  measure.html_pages = copy->html_pages;
  measure.format = doc_required_format(copy);
  DocSnapshot *serialized = doc_snapshot(&measure, error);
  if (!serialized) {
    g_clear_pointer(&html_before, g_hash_table_unref);
    g_clear_pointer(&html_after, g_hash_table_unref);
    json_node_free(before);
    json_node_free(after);
    doc_free(copy);
    return FALSE;
  }
  doc_snapshot_free(serialized);
  History *h = g_new0(History, 1);
  h->html_before = html_before;
  h->html_after = html_after;
  h->before = json_string(before, FALSE);
  h->after = json_string(after, FALSE);
  json_node_free(before);
  json_node_free(after);
  h->actor = g_strdup(actor);
  h->timestamp = g_get_real_time();
  h->revision_before = d->rev;
  h->revision_after = d->rev + 1;
  h->bytes = strlen(h->before) + strlen(h->after) + strlen(h->actor) +
             sizeof(*h) + 3 + html_pages_bytes(h->html_before) +
             html_pages_bytes(h->html_after) -
             html_pages_shared_bytes(h->html_before, h->html_after);
  if (h->bytes > LD_MAX_HISTORY) {
    history_free(h);
    doc_free(copy);
    return fail(
        error,
        "Edit exceeds the 8 MiB undo budget; split it into smaller edits");
  }
  if (dry_run) {
    if (out_changed_ids) {
      GPtrArray *ids = g_ptr_array_new_with_free_func(g_free);
      GHashTable *seen = g_hash_table_new(g_str_hash, g_str_equal);
      JsonNode *bn = json_parse(h->before, NULL);
      JsonNode *an = json_parse(h->after, NULL);
      JsonArray *sides[2] = {an ? json_node_get_array(an) : NULL,
                             bn ? json_node_get_array(bn) : NULL};
      for (int sidx = 0; sidx < 2; sidx++) {
        for (guint i = 0; sides[sidx] && i < json_array_get_length(sides[sidx]);
             i++) {
          const char *cid =
              jstr(json_array_get_object_element(sides[sidx], i), "id", "");
          if (*cid && !g_hash_table_contains(seen, cid)) {
            char *dup = g_strdup(cid);
            g_hash_table_add(seen, dup);
            g_ptr_array_add(ids, dup);
          }
        }
      }
      g_hash_table_unref(seen);
      if (bn)
        json_node_free(bn);
      if (an)
        json_node_free(an);
      *out_changed_ids = ids;
    }
    history_free(h);
    if (out_staged) {
      doc_reindex(copy);
      *out_staged = copy;
    } else {
      doc_free(copy);
    }
    return TRUE;
  }
  for (GList *l = d->redo.head; l; l = l->next)
    d->history_bytes -= ((History *)l->data)->bytes;
  clear_queue(&d->redo);
  g_queue_push_tail(&d->undo, h);
  d->history_bytes += h->bytes;
  while (d->undo.length > 100 || d->history_bytes > LD_MAX_HISTORY) {
    History *old = g_queue_pop_head(&d->undo);
    d->history_bytes -= old->bytes;
    history_free(old);
  }
  GPtrArray *previous = d->shapes;
  for (guint i = 0; i < previous->len; i++) {
    Shape *old = g_ptr_array_index(previous, i);
    if (doc_find(copy, old->id) == old)
      g_ptr_array_index(previous, i) = NULL;
  }
  d->shapes = copy->shapes;
  g_ptr_array_set_free_func(d->shapes, (GDestroyNotify)shape_free);
  copy->shapes = g_ptr_array_new();
  GHashTableIter owned;
  gpointer key;
  g_hash_table_iter_init(&owned, copy->staged);
  while (g_hash_table_iter_next(&owned, &key, NULL)) {
    g_hash_table_iter_steal(&owned);
    g_free(key);
  }
  g_ptr_array_unref(previous);
  g_clear_pointer(&d->html_pages, g_hash_table_unref);
  d->html_pages = copy->html_pages;
  copy->html_pages = NULL;
  doc_free(copy);
  doc_reindex(d);
  d->rev++;
  d->format = doc_required_format(d);
  d->change_revision = d->rev;
  d->last_change = h;
  d->last_reverse = FALSE;
  d->dirty = TRUE;
  return TRUE;
}
gboolean doc_apply(Doc *d, JsonArray *cmds, const char *actor, GError **error) {
  return doc_apply_internal(d, cmds, actor, NULL, NULL, NULL, FALSE, NULL, NULL,
                            error);
}
gboolean doc_apply_html(Doc *d, const char *id, HtmlPage *page,
                        JsonArray *objects, const char *actor, gboolean dry_run,
                        GError **error) {
  if (!id || !*id || strlen(id) > 128 || (page && strcmp(page->id, id)))
    return fail(error, "Invalid HTML page identity");
  if (objects && (!page || json_array_get_length(objects) !=
                               g_hash_table_size(page->members)))
    return fail(error, "HTML objects and member registry differ");
  if (objects)
    for (guint i = 0; i < json_array_get_length(objects); i++) {
      JsonNode *node = json_array_get_element(objects, i);
      if (!JSON_NODE_HOLDS_OBJECT(node) ||
          !g_hash_table_contains(page->members,
                                 jstr(json_node_get_object(node), "id", "")))
        return fail(error, "HTML member is missing from registry");
    }
  if (objects) {
    JsonNode *n = json_node_new(JSON_NODE_ARRAY);
    json_node_set_array(n, objects);
    char *encoded = json_string(n, FALSE);
    gboolean large = strlen(encoded) > LD_MAX_REQUEST;
    g_free(encoded);
    json_node_free(n);
    if (large)
      return fail(error, "Expanded HTML page exceeds 256 KiB");
  }
  JsonArray *empty = json_array_new();
  gboolean ok = doc_apply_internal(d, empty, actor, id, page, objects, dry_run,
                                   NULL, NULL, error);
  json_array_unref(empty);
  return ok;
}
gboolean doc_undo(Doc *d, gboolean redo, GError **error) {
  GQueue *src = redo ? &d->redo : &d->undo, *dst = redo ? &d->undo : &d->redo;
  History *h = g_queue_pop_tail(src);
  if (!h)
    return fail(error, "Nothing to %s", redo ? "redo" : "undo");
  JsonNode *bn = json_parse(h->before, NULL), *an = json_parse(h->after, NULL);
  JsonArray *remove = json_node_get_array(redo ? bn : an),
            *restore = json_node_get_array(redo ? an : bn);
  for (guint i = 0; i < json_array_get_length(remove); i++)
    remove_id(d, jstr(json_array_get_object_element(remove, i), "id", ""));
  for (guint i = 0; i < json_array_get_length(restore); i++) {
    JsonObject *o = json_array_get_object_element(restore, i);
    Shape *s = shape_parse(o, NULL);
    s->rev = ++d->rev;
    guint index = MIN(d->shapes->len, (guint)jnum(o, "_index", d->shapes->len));
    g_ptr_array_insert(d->shapes, index, s);
  }
  html_pages_restore(d, redo ? h->html_after : h->html_before);
  doc_reindex(d);
  json_node_free(bn);
  json_node_free(an);
  g_queue_push_tail(dst, h);
  d->change_revision = d->rev;
  d->last_change = h;
  d->last_reverse = !redo;
  d->format = doc_required_format(d);
  d->rev++;
  d->change_revision = d->rev;
  d->dirty = TRUE;
  return TRUE;
}
void doc_bounds(Doc *d, double *x, double *y, double *w, double *h) {
  double l = 0, t = 0, r = 1, b = 1;
  gboolean first = TRUE;
  for (guint i = 0; i < d->shapes->len; i++) {
    Shape *s = g_ptr_array_index(d->shapes, i);
    double sl = MIN(s->x, s->x + s->w), st = MIN(s->y, s->y + s->h),
           sr = MAX(s->x, s->x + s->w), sb = MAX(s->y, s->y + s->h);
    if (!strcmp(s->type, "line") || !strcmp(s->type, "arrow")) {
      Point a, z;
      shape_endpoints(d, s, &a, &z);
      sl = MIN(a.x, z.x);
      st = MIN(a.y, z.y);
      sr = MAX(a.x, z.x);
      sb = MAX(a.y, z.y);
    }
    if (*s->label && (!strcmp(s->type, "text") || !strcmp(s->type, "line") ||
                      !strcmp(s->type, "arrow") || !strcmp(s->type, "pen"))) {
      double tx, ty, tw, th;
      shape_bounds(d, s, &tx, &ty, &tw, &th);
      sl = MIN(sl, tx);
      st = MIN(st, ty);
      sr = MAX(sr, tx + tw);
      sb = MAX(sb, ty + th);
    }
    if (visual_has_vector(s->visual)) {
      double x, y, w, h;
      visual_vector_bounds(s->visual, s->x, s->y, s->w, s->h, &x, &y, &w, &h);
      sl = MIN(sl, x);
      st = MIN(st, y);
      sr = MAX(sr, x + w);
      sb = MAX(sb, y + h);
    }
    for (guint k = 0; k < s->points->len; k++) {
      Point p = g_array_index(s->points, Point, k);
      sl = MIN(sl, p.x);
      st = MIN(st, p.y);
      sr = MAX(sr, p.x);
      sb = MAX(sb, p.y);
    }
    if (first) {
      l = sl;
      t = st;
      r = sr;
      b = sb;
      first = FALSE;
    } else {
      l = MIN(l, sl);
      t = MIN(t, st);
      r = MAX(r, sr);
      b = MAX(b, sb);
    }
  }
  *x = l;
  *y = t;
  *w = MAX(1, r - l);
  *h = MAX(1, b - t);
}

/* Save the copy before releasing the original lock. Failure leaves d unchanged.
 */
gboolean doc_save_as(Doc *d, const char *path, GError **error) {
  if (d->path && !strcmp(path, d->path))
    return doc_save(d, error);
  Doc *copy = doc_new(d->name);
  g_free(copy->created);
  copy->created = g_strdup(d->created);
  copy->rev = d->rev;
  copy->format = d->format;
  copy->html_pages = html_pages_copy(d->html_pages);
  for (guint i = 0; i < d->shapes->len; i++) {
    Shape *s = shape_clone(g_ptr_array_index(d->shapes, i));
    copy->rev = MAX(copy->rev, s->rev);
    g_ptr_array_add(copy->shapes, s);
  }
  gboolean ok = doc_lock(copy, path, error) && doc_save(copy, error);
  if (ok) {
    if (d->lock_fd >= 0)
      close(d->lock_fd);
    d->lock_fd = copy->lock_fd;
    copy->lock_fd = -1;
    g_free(d->path);
    d->path = g_strdup(copy->path);
    g_free(d->id);
    d->id = g_strdup(copy->id);
    d->rev = copy->rev;
    d->dirty = FALSE;
    d->preserve_backup = FALSE;
    d->generation++;
  }
  doc_free(copy);
  return ok;
}
gboolean doc_validate(Doc *d, JsonArray *commands, const char *actor,
                      GError **error) {
  return doc_apply_internal(d, commands, actor, NULL, NULL, NULL, TRUE, NULL,
                            NULL, error);
}
gboolean doc_stage_preview(Doc *d, JsonArray *commands, const char *actor,
                           Doc **out_staged, GPtrArray **out_changed_ids,
                           GError **error) {
  return doc_apply_internal(d, commands, actor, NULL, NULL, NULL, TRUE,
                            out_staged, out_changed_ids, error);
}
