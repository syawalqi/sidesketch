#include "visual.h"
#include <math.h>
#include <stdarg.h>
#include <string.h>

typedef struct {
  double offset;
  VisualColor color;
} Stop;
typedef struct {
  guint count;
  double angle;
  Stop stops[8];
} Gradient;
typedef struct {
  char op;
  double p[6];
} Command;
typedef struct {
  GArray *commands;
  VisualColor fill, stroke;
  double width;
  cairo_fill_rule_t rule;
  cairo_line_cap_t cap;
  cairo_line_join_t join;
  cairo_matrix_t matrix;
} Path;
typedef struct {
  guint refs;
  char *key;
  double box[4], ink[4];
  GPtrArray *paths;
} Vector;
struct Visual {
  guint refs;
  double radius, stroke_opacity;
  Gradient *gradient;
  Vector *vector;
  gboolean override;
  VisualColor color;
};
/* Weak interning: the last owner removes the entry, including after undo
 * eviction. Access is confined to the model/compiler thread, like Shape
 * parsing. */
static GHashTable *vectors;
static gboolean bad(GError **error, const char *fmt, ...) G_GNUC_PRINTF(2, 3);
static gboolean bad(GError **error, const char *fmt, ...) {
  va_list args;
  va_start(args, fmt);
  char *message = g_strdup_vprintf(fmt, args);
  va_end(args);
  g_set_error_literal(error, g_quark_from_static_string("sidesketch-visual"), 1,
                      message);
  g_free(message);
  return FALSE;
}
static gboolean numeric(JsonNode *n, double *value) {
  if (!n || !JSON_NODE_HOLDS_VALUE(n) ||
      (json_node_get_value_type(n) != G_TYPE_INT64 &&
       json_node_get_value_type(n) != G_TYPE_DOUBLE))
    return FALSE;
  *value = json_node_get_double(n);
  return isfinite(*value);
}
static gboolean number(JsonObject *o, const char *name, double *value) {
  return json_object_has_member(o, name) &&
         numeric(json_object_get_member(o, name), value);
}
static const char *string(JsonObject *o, const char *key,
                          const char *fallback) {
  JsonNode *n =
      json_object_has_member(o, key) ? json_object_get_member(o, key) : NULL;
  return n && JSON_NODE_HOLDS_VALUE(n) &&
                 json_node_get_value_type(n) == G_TYPE_STRING
             ? json_node_get_string(n)
             : fallback;
}
static void space(const char **p) {
  while (g_ascii_isspace(**p))
    (*p)++;
}
gboolean visual_color_parse(const char *text, VisualColor *c) {
  if (!text)
    return FALSE;
  *c = (VisualColor){0, 0, 0, 1};
  if (!strcmp(text, "none") || !strcmp(text, "transparent")) {
    c->a = 0;
    return TRUE;
  }
  if (*text == '#') {
    gsize len = strlen(text + 1);
    if (len != 3 && len != 4 && len != 6 && len != 8)
      return FALSE;
    for (gsize i = 1; text[i]; i++)
      if (!g_ascii_isxdigit(text[i]))
        return FALSE;
    guint8 bytes[4] = {0, 0, 0, 255};
    for (gsize i = 0; i < (len <= 4 ? len : len / 2); i++) {
      bytes[i] = g_ascii_xdigit_value(text[1 + (len <= 4 ? i : i * 2)]);
      bytes[i] = len <= 4
                     ? bytes[i] * 17
                     : bytes[i] * 16 + g_ascii_xdigit_value(text[2 + i * 2]);
    }
    *c = (VisualColor){bytes[0] / 255., bytes[1] / 255., bytes[2] / 255.,
                       bytes[3] / 255.};
    return TRUE;
  }
  if (!g_str_has_prefix(text, "rgba("))
    return FALSE;
  const char *p = text + 5;
  double values[4];
  for (int i = 0; i < 4; i++) {
    space(&p);
    char *end;
    values[i] = g_ascii_strtod(p, &end);
    if (end == p || !isfinite(values[i]) || values[i] < 0 ||
        values[i] > (i == 3 ? 1 : 255))
      return FALSE;
    p = end;
    space(&p);
    if (*p++ != (i == 3 ? ')' : ','))
      return FALSE;
  }
  space(&p);
  if (*p)
    return FALSE;
  *c = (VisualColor){values[0] / 255, values[1] / 255, values[2] / 255,
                     values[3]};
  return TRUE;
}
char *visual_color_string(VisualColor c) {
  return g_strdup_printf("#%02x%02x%02x%02x", (int)lround(c.r * 255),
                         (int)lround(c.g * 255), (int)lround(c.b * 255),
                         (int)lround(c.a * 255));
}
static JsonNode *gradient_json(const Gradient *g) {
  JsonObject *o = json_object_new();
  json_object_set_double_member(o, "angle", g->angle);
  JsonArray *a = json_array_new();
  for (guint i = 0; i < g->count; i++) {
    JsonObject *stop = json_object_new();
    json_object_set_double_member(stop, "offset", g->stops[i].offset);
    char *color = visual_color_string(g->stops[i].color);
    json_object_set_string_member(stop, "color", color);
    g_free(color);
    json_array_add_object_element(a, stop);
  }
  json_object_set_array_member(o, "stops", a);
  JsonNode *n = json_node_new(JSON_NODE_OBJECT);
  json_node_take_object(n, o);
  return n;
}
JsonNode *visual_gradient_css(const char *css, GError **error) {
  if (!g_str_has_prefix(css, "linear-gradient(") ||
      css[strlen(css) - 1] != ')') {
    bad(error, "Expected non-repeating linear-gradient()");
    return NULL;
  }
  char *body = g_strndup(css + 16, strlen(css) - 17);
  GPtrArray *parts = g_ptr_array_new_with_free_func(g_free);
  int depth = 0;
  char *start = body;
  for (char *p = body;; p++) {
    if (*p == '(')
      depth++;
    else if (*p == ')')
      depth--;
    if (depth < 0)
      break;
    if ((!*p || (*p == ',' && !depth))) {
      g_ptr_array_add(parts, g_strstrip(g_strndup(start, p - start)));
      start = p + 1;
    }
    if (!*p)
      break;
  }
  Gradient g = {.angle = 180};
  guint first = 0;
  gboolean ok = depth == 0;
  if (parts->len) {
    const char *p = parts->pdata[0];
    char *end;
    double angle = g_ascii_strtod(p, &end);
    if (end != p) {
      if (!isfinite(angle) || fabs(angle) > 1000000)
        ok = FALSE;
      if (!strcmp(end, "deg"))
        g.angle = angle;
      else if (!strcmp(end, "turn"))
        g.angle = angle * 360;
      else if (!strcmp(end, "rad"))
        g.angle = angle * 180 / G_PI;
      else if (!strcmp(end, "grad"))
        g.angle = angle * .9;
      else
        ok = FALSE;
      first = 1;
    } else if (g_str_has_prefix(p, "to ")) {
      if (!strcmp(p, "to top"))
        g.angle = 0;
      else if (!strcmp(p, "to right"))
        g.angle = 90;
      else if (!strcmp(p, "to bottom"))
        g.angle = 180;
      else if (!strcmp(p, "to left"))
        g.angle = 270;
      else
        ok = FALSE;
      first = 1;
    }
  }
  if (parts->len < first + 2 || parts->len > first + 8)
    ok = FALSE;
  if (ok)
    for (guint i = first; i < parts->len; i++) {
      char *p = parts->pdata[i], *end = NULL;
      if (g_str_has_prefix(p, "rgba(")) {
        end = strchr(p, ')');
        if (end)
          end++;
      } else {
        end = p;
        while (*end && !g_ascii_isspace(*end))
          end++;
      }
      if (!end) {
        ok = FALSE;
        break;
      }
      char saved = *end;
      *end = 0;
      Stop stop = {.offset = NAN};
      ok = visual_color_parse(p, &stop.color);
      *end = saved;
      const char *tail = end;
      space(&tail);
      if (*tail) {
        char *number_end;
        stop.offset = g_ascii_strtod(tail, &number_end) / 100;
        if (number_end == tail || strcmp(number_end, "%") ||
            !isfinite(stop.offset) || stop.offset < 0 || stop.offset > 1)
          ok = FALSE;
      }
      if (!ok)
        break;
      g.stops[g.count++] = stop;
    }
  /* CSS color-stop fix-up adapted from litehtml's prepare_color_points:
   * pinned provenance and upstream notices are in THIRD_PARTY.md. */
  if (ok) {
    if (isnan(g.stops[0].offset))
      g.stops[0].offset = 0;
    if (isnan(g.stops[g.count - 1].offset))
      g.stops[g.count - 1].offset = 1;
    double previous = g.stops[0].offset;
    for (guint i = 1; i < g.count; i++)
      if (!isnan(g.stops[i].offset)) {
        g.stops[i].offset = MAX(previous, g.stops[i].offset);
        previous = g.stops[i].offset;
      }
    for (guint i = 0; i < g.count - 1;) {
      guint j = i + 1;
      while (j < g.count && isnan(g.stops[j].offset))
        j++;
      for (guint k = i + 1; k < j; k++)
        g.stops[k].offset =
            g.stops[i].offset +
            (g.stops[j].offset - g.stops[i].offset) * (k - i) / (j - i);
      i = j;
    }
    g.angle = fmod(fmod(g.angle, 360) + 360, 360);
  }
  g_free(body);
  g_ptr_array_unref(parts);
  if (!ok) {
    bad(error,
        "Invalid linear gradient: use 2-8 colors, an angle, and 0-100%% stops");
    return NULL;
  }
  return gradient_json(&g);
}
static Gradient *gradient_parse(JsonNode *n, GError **error) {
  if (!n || JSON_NODE_HOLDS_NULL(n))
    return NULL;
  if (!JSON_NODE_HOLDS_OBJECT(n)) {
    bad(error, "fill_gradient must be an object or null");
    return NULL;
  }
  JsonObject *o = json_node_get_object(n);
  double angle;
  JsonNode *sn = json_object_has_member(o, "stops")
                     ? json_object_get_member(o, "stops")
                     : NULL;
  if (json_object_get_size(o) != 2 || !number(o, "angle", &angle) ||
      fabs(angle) > 1e9 || !sn || !JSON_NODE_HOLDS_ARRAY(sn)) {
    bad(error, "Invalid gradient angle/stops");
    return NULL;
  }
  JsonArray *a = json_node_get_array(sn);
  guint count = json_array_get_length(a);
  if (count < 2 || count > 8) {
    bad(error, "Gradient requires 2-8 stops");
    return NULL;
  }
  Gradient *g = g_new0(Gradient, 1);
  g->count = count;
  g->angle = fmod(fmod(angle, 360) + 360, 360);
  double previous = -1;
  for (guint i = 0; i < count; i++) {
    JsonNode *entry = json_array_get_element(a, i);
    if (!JSON_NODE_HOLDS_OBJECT(entry))
      goto invalid;
    JsonObject *s = json_node_get_object(entry);
    if (json_object_get_size(s) != 2 ||
        !number(s, "offset", &g->stops[i].offset) || g->stops[i].offset < 0 ||
        g->stops[i].offset < previous || g->stops[i].offset > 1 ||
        !visual_color_parse(string(s, "color", NULL), &g->stops[i].color))
      goto invalid;
    previous = g->stops[i].offset;
  }
  return g;
invalid:
  g_free(g);
  bad(error, "Invalid gradient stop");
  return NULL;
}
static void path_free(gpointer data) {
  Path *p = data;
  g_array_unref(p->commands);
  g_free(p);
}
static void vector_unref(Vector *v) {
  if (!v || --v->refs)
    return;
  g_hash_table_remove(vectors, v->key);
  if (!g_hash_table_size(vectors))
    g_clear_pointer(&vectors, g_hash_table_unref);
  g_free(v->key);
  g_ptr_array_unref(v->paths);
  g_free(v);
}
static JsonNode *canonical(JsonNode *node) {
  if (JSON_NODE_HOLDS_OBJECT(node)) {
    JsonObject *source = json_node_get_object(node), *out = json_object_new();
    GList *keys =
        g_list_sort(json_object_get_members(source), (GCompareFunc)strcmp);
    for (GList *l = keys; l; l = l->next)
      json_object_set_member(
          out, l->data, canonical(json_object_get_member(source, l->data)));
    g_list_free(keys);
    JsonNode *n = json_node_new(JSON_NODE_OBJECT);
    json_node_take_object(n, out);
    return n;
  }
  if (JSON_NODE_HOLDS_ARRAY(node)) {
    JsonArray *source = json_node_get_array(node), *out = json_array_new();
    for (guint i = 0; i < json_array_get_length(source); i++)
      json_array_add_element(out, canonical(json_array_get_element(source, i)));
    JsonNode *n = json_node_new(JSON_NODE_ARRAY);
    json_node_take_array(n, out);
    return n;
  }
  return json_node_copy(node);
}
static char *encode(JsonNode *node) {
  JsonGenerator *g = json_generator_new();
  json_generator_set_root(g, node);
  char *s = json_generator_to_data(g, NULL);
  g_object_unref(g);
  return s;
}
static void vector_ink(Vector *v);
static Vector *vector_parse(JsonNode *node, GError **error) {
  if (!node || !JSON_NODE_HOLDS_OBJECT(node)) {
    bad(error, "vector requires view_box and paths");
    return NULL;
  }
  JsonNode *ordered = canonical(node);
  char *key = encode(ordered);
  json_node_free(ordered);
  if (strlen(key) > VISUAL_MAX_BYTES) {
    g_free(key);
    bad(error, "Vector geometry exceeds 64 KiB");
    return NULL;
  }
  Vector *old = vectors ? g_hash_table_lookup(vectors, key) : NULL;
  if (old) {
    old->refs++;
    g_free(key);
    return old;
  }
  Vector *v = g_new0(Vector, 1);
  v->refs = 1;
  v->key = key;
  v->paths = g_ptr_array_new_with_free_func(path_free);
  JsonObject *o = json_node_get_object(node);
  JsonNode *bn = json_object_has_member(o, "view_box")
                     ? json_object_get_member(o, "view_box")
                     : NULL,
           *pn = json_object_has_member(o, "paths")
                     ? json_object_get_member(o, "paths")
                     : NULL;
  if (json_object_get_size(o) != 2 || !bn || !pn ||
      !JSON_NODE_HOLDS_ARRAY(bn) || !JSON_NODE_HOLDS_ARRAY(pn))
    goto invalid;
  JsonArray *box = json_node_get_array(bn), *paths = json_node_get_array(pn);
  if (json_array_get_length(box) != 4 || !json_array_get_length(paths) ||
      json_array_get_length(paths) > VISUAL_MAX_PATHS)
    goto invalid;
  for (guint i = 0; i < 4; i++)
    if (!numeric(json_array_get_element(box, i), &v->box[i]) ||
        fabs(v->box[i]) > 1000000)
      goto invalid;
  if (v->box[2] <= 0 || v->box[3] <= 0)
    goto invalid;
  guint total = 0;
  for (guint i = 0; i < json_array_get_length(paths); i++) {
    JsonNode *n = json_array_get_element(paths, i);
    if (!JSON_NODE_HOLDS_OBJECT(n))
      goto invalid;
    JsonObject *part = json_node_get_object(n);
    const char *allowed = "|commands|fill|stroke|stroke_width|fill_rule|line_"
                          "cap|line_join|transform|";
    GList *keys = json_object_get_members(part);
    gboolean known = TRUE;
    for (GList *l = keys; l; l = l->next) {
      char *key = g_strdup_printf("|%s|", (char *)l->data);
      if (!strstr(allowed, key))
        known = FALSE;
      g_free(key);
    }
    g_list_free(keys);
    const char *strings[] = {"fill", "stroke", "fill_rule", "line_cap",
                             "line_join"};
    for (guint k = 0; k < G_N_ELEMENTS(strings); k++)
      if (json_object_has_member(part, strings[k]) &&
          !string(part, strings[k], NULL))
        known = FALSE;
    if (!known)
      goto invalid;
    Path *p = g_new0(Path, 1);
    p->commands = g_array_new(FALSE, FALSE, sizeof(Command));
    g_ptr_array_add(v->paths, p);
    if (!visual_color_parse(string(part, "fill", "none"), &p->fill) ||
        !visual_color_parse(string(part, "stroke", "none"), &p->stroke) ||
        !number(part, "stroke_width", &p->width) || p->width < 0 ||
        p->width > 10000)
      goto invalid;
    const char *rule = string(part, "fill_rule", "nonzero"),
               *cap = string(part, "line_cap", "butt"),
               *join = string(part, "line_join", "miter");
    if (strcmp(rule, "nonzero") && strcmp(rule, "evenodd"))
      goto invalid;
    p->rule = !strcmp(rule, "evenodd") ? CAIRO_FILL_RULE_EVEN_ODD
                                       : CAIRO_FILL_RULE_WINDING;
    if (strcmp(cap, "butt") && strcmp(cap, "round") && strcmp(cap, "square"))
      goto invalid;
    p->cap = !strcmp(cap, "round")    ? CAIRO_LINE_CAP_ROUND
             : !strcmp(cap, "square") ? CAIRO_LINE_CAP_SQUARE
                                      : CAIRO_LINE_CAP_BUTT;
    if (strcmp(join, "miter") && strcmp(join, "round") && strcmp(join, "bevel"))
      goto invalid;
    p->join = !strcmp(join, "round")   ? CAIRO_LINE_JOIN_ROUND
              : !strcmp(join, "bevel") ? CAIRO_LINE_JOIN_BEVEL
                                       : CAIRO_LINE_JOIN_MITER;
    cairo_matrix_init_identity(&p->matrix);
    if (json_object_has_member(part, "transform")) {
      JsonNode *tn = json_object_get_member(part, "transform");
      if (!JSON_NODE_HOLDS_ARRAY(tn) ||
          json_array_get_length(json_node_get_array(tn)) != 6)
        goto invalid;
      double m[6];
      for (guint k = 0; k < 6; k++)
        if (!numeric(json_array_get_element(json_node_get_array(tn), k),
                     &m[k]) ||
            fabs(m[k]) > 1000000)
          goto invalid;
      cairo_matrix_init(&p->matrix, m[0], m[1], m[2], m[3], m[4], m[5]);
      if (fabs(m[0] * m[3] - m[1] * m[2]) < 1e-12)
        goto invalid;
    }

    JsonNode *cn = json_object_has_member(part, "commands")
                       ? json_object_get_member(part, "commands")
                       : NULL;
    if (!cn || !JSON_NODE_HOLDS_ARRAY(cn))
      goto invalid;
    JsonArray *commands = json_node_get_array(cn);
    gboolean moved = FALSE;
    for (guint j = 0; j < json_array_get_length(commands); j++) {
      if (++total > VISUAL_MAX_COMMANDS)
        goto invalid;
      JsonNode *entry = json_array_get_element(commands, j);
      if (!JSON_NODE_HOLDS_ARRAY(entry))
        goto invalid;
      JsonArray *a = json_node_get_array(entry);
      if (!json_array_get_length(a))
        goto invalid;
      JsonNode *op = json_array_get_element(a, 0);
      if (!JSON_NODE_HOLDS_VALUE(op) ||
          json_node_get_value_type(op) != G_TYPE_STRING)
        goto invalid;
      const char *s = json_node_get_string(op);
      Command c = {.op = *s};
      guint len = c.op == 'M' || c.op == 'L' ? 3
                  : c.op == 'C'              ? 7
                  : c.op == 'Z'              ? 1
                                             : 0;
      if (s[1] || !len || json_array_get_length(a) != len ||
          (!moved && c.op != 'M'))
        goto invalid;
      if (c.op == 'M')
        moved = TRUE;
      for (guint k = 1; k < len; k++)
        if (!numeric(json_array_get_element(a, k), &c.p[k - 1]) ||
            fabs(c.p[k - 1]) > 1000000)
          goto invalid;
      for (guint k = 1; k < len; k += 2) {
        double x = c.p[k - 1], y = c.p[k];
        cairo_matrix_transform_point(&p->matrix, &x, &y);
        if (!isfinite(x) || !isfinite(y) || fabs(x) > 1000000 ||
            fabs(y) > 1000000)
          goto invalid;
      }
      g_array_append_val(p->commands, c);
    }
    if (!moved)
      goto invalid;
  }
  if (!vectors)
    vectors = g_hash_table_new(g_str_hash, g_str_equal);
  vector_ink(v);
  g_hash_table_insert(vectors, v->key, v);
  return v;
invalid:
  g_free(v->key);
  g_ptr_array_unref(v->paths);
  g_free(v);
  bad(error, "Invalid or oversized native vector geometry");
  return NULL;
}
Visual *visual_parse(JsonObject *o, GError **error) {
  gboolean outline = json_object_has_member(o, "stroke_opacity");
  gboolean radius = json_object_has_member(o, "corner_radius"),
           gradient = json_object_has_member(o, "fill_gradient") &&
                      !JSON_NODE_HOLDS_NULL(
                          json_object_get_member(o, "fill_gradient")),
           vector = json_object_has_member(o, "vector"),
           icon = json_object_has_member(o, "icon_color");
  if (!outline && !radius && !gradient && !vector && !icon)
    return NULL;
  const char *type = string(o, "type", "");
  if (radius && strcmp(type, "rectangle") && strcmp(type, "rounded")) {
    bad(error,
        "corner_radius only applies to rectangle and rounded shapes (not %s)",
        *type ? type : "unknown");
    return NULL;
  }
  if (gradient && (!strcmp(type, "vector") || !strcmp(type, "text") ||
                   !strcmp(type, "line") || !strcmp(type, "arrow") ||
                   !strcmp(type, "pen"))) {
    bad(error, "fill_gradient does not apply to %s shapes", type);
    return NULL;
  }
  if (vector && strcmp(type, "vector")) {
    bad(error, "vector geometry only applies to vector shapes (not %s)",
        *type ? type : "unknown");
    return NULL;
  }
  if (icon && strcmp(type, "vector")) {
    bad(error, "icon_color only applies to vector shapes (not %s)",
        *type ? type : "unknown");
    return NULL;
  }
  Visual *v = g_new0(Visual, 1);
  v->refs = 1;
  v->radius = NAN;
  v->stroke_opacity = 1;
  if (outline && (!number(o, "stroke_opacity", &v->stroke_opacity) ||
                  v->stroke_opacity < 0 || v->stroke_opacity > 1)) {
    bad(error, "stroke_opacity must be a number between 0 and 1");
    goto invalid;
  }
  if (radius && (!number(o, "corner_radius", &v->radius) || v->radius < 0 ||
                 v->radius > 10000)) {
    bad(error, "corner_radius must be a number between 0 and 10000");
    goto invalid;
  }
  if (gradient) {
    v->gradient =
        gradient_parse(json_object_get_member(o, "fill_gradient"), error);
    if (!v->gradient)
      goto invalid;
  }
  if (vector) {
    v->vector = vector_parse(json_object_get_member(o, "vector"), error);
    if (!v->vector)
      goto invalid;
  }
  if (icon) {
    const char *s = string(o, "icon_color", NULL);
    if (!s) {
      bad(error, "icon_color must be a string ('original' or a color)");
      goto invalid;
    }
    if (strcmp(s, "original")) {
      if (!visual_color_parse(s, &v->color)) {
        bad(error, "icon_color must be 'original' or a valid color");
        goto invalid;
      }
      v->override = TRUE;
    }
  }
  if (!strcmp(type, "vector") && !v->vector)
    goto invalid;
  if (isnan(v->radius) && v->stroke_opacity == 1 && !v->gradient &&
      !v->vector && !v->override) {
    visual_unref(v);
    return NULL;
  }
  return v;
invalid:
  visual_unref(v);
  if (!error || !*error)
    bad(error, "Invalid native visual properties");
  return NULL;
}
Visual *visual_ref(Visual *v) {
  if (v)
    v->refs++;
  return v;
}
void visual_unref(Visual *v) {
  if (!v || --v->refs)
    return;
  g_free(v->gradient);
  vector_unref(v->vector);
  g_free(v);
}
gboolean visual_equal(const Visual *a, const Visual *b) {
  if (a == b)
    return TRUE;
  if (!a || !b)
    return FALSE;
  return (a->radius == b->radius || (isnan(a->radius) && isnan(b->radius))) &&
         a->stroke_opacity == b->stroke_opacity && a->override == b->override &&
         (!a->override || !memcmp(&a->color, &b->color, sizeof a->color)) &&
         a->vector == b->vector &&
         ((!a->gradient && !b->gradient) ||
          (a->gradient && b->gradient &&
           !memcmp(a->gradient, b->gradient, sizeof(Gradient))));
}
void visual_json(const Visual *v, JsonObject *o) {
  if (!v)
    return;
  if (!isnan(v->radius))
    json_object_set_double_member(o, "corner_radius", v->radius);
  if (v->stroke_opacity != 1)
    json_object_set_double_member(o, "stroke_opacity", v->stroke_opacity);
  if (v->gradient)
    json_object_set_member(o, "fill_gradient", gradient_json(v->gradient));
  if (v->vector) {
    JsonParser *p = json_parser_new();
    json_parser_load_from_data(p, v->vector->key, -1, NULL);
    json_object_set_member(o, "vector",
                           json_node_copy(json_parser_get_root(p)));
    g_object_unref(p);
  }
  if (v->override) {
    char *s = visual_color_string(v->color);
    json_object_set_string_member(o, "icon_color", s);
    g_free(s);
  }
}
gboolean visual_has_vector(const Visual *v) { return v && v->vector; }
gboolean visual_has_gradient(const Visual *v) { return v && v->gradient; }
double visual_stroke_opacity(const Visual *v) {
  return v ? v->stroke_opacity : 1;
}
double visual_radius(const Visual *v, double fallback) {
  return v && !isnan(v->radius) ? v->radius : fallback;
}
void visual_fill(const Visual *v, cairo_t *cr, double x, double y, double w,
                 double h, double opacity) {
  const Gradient *g = v->gradient;
  double angle = g->angle * G_PI / 180, dx = sin(angle), dy = -cos(angle),
         len = fabs(w * dx) + fabs(h * dy);
  /* Gradient box endpoint projection follows litehtml's gradient line geometry.
   */
  cairo_pattern_t *pattern = cairo_pattern_create_linear(
      x + w / 2 - dx * len / 2, y + h / 2 - dy * len / 2,
      x + w / 2 + dx * len / 2, y + h / 2 + dy * len / 2);
  for (guint i = 0; i < g->count; i++) {
    VisualColor c = g->stops[i].color;
    /* litehtml's transparent fix: a middle zero-alpha stop has two hues,
     * one for each adjoining interval, at the same offset. */
    if (c.a == 0) {
      VisualColor left = g->stops[i ? i - 1 : i + 1].color;
      cairo_pattern_add_color_stop_rgba(pattern, g->stops[i].offset, left.r,
                                        left.g, left.b, 0);
      if (i && i + 1 < g->count) {
        VisualColor right = g->stops[i + 1].color;
        cairo_pattern_add_color_stop_rgba(pattern, g->stops[i].offset, right.r,
                                          right.g, right.b, 0);
      }
      continue;
    }
    cairo_pattern_add_color_stop_rgba(pattern, g->stops[i].offset, c.r, c.g,
                                      c.b, c.a * opacity);
  }
  cairo_set_source(cr, pattern);
  cairo_fill_preserve(cr);
  cairo_pattern_destroy(pattern);
}
VisualColor visual_center_color(const Visual *v) {
  if (!v || !v->gradient)
    return (VisualColor){0, 0, 0, 0};
  const Gradient *g = v->gradient;
  for (guint i = 1; i < g->count; i++)
    if (g->stops[i].offset >= .5) {
      Stop a = g->stops[i - 1], b = g->stops[i];
      double t = b.offset > a.offset
                     ? CLAMP((.5 - a.offset) / (b.offset - a.offset), 0, 1)
                     : 1;
      return (VisualColor){a.color.r + (b.color.r - a.color.r) * t,
                           a.color.g + (b.color.g - a.color.g) * t,
                           a.color.b + (b.color.b - a.color.b) * t,
                           a.color.a + (b.color.a - a.color.a) * t};
    }
  return g->stops[g->count - 1].color;
}
static void vector_transform(Vector *v, cairo_t *cr, double x, double y,
                             double w, double h) {
  double scale = MIN(w / v->box[2], h / v->box[3]);
  cairo_translate(cr, x + (w - v->box[2] * scale) / 2,
                  y + (h - v->box[3] * scale) / 2);
  cairo_scale(cr, scale, scale);
  cairo_translate(cr, -v->box[0], -v->box[1]);
}
static void path_append(cairo_t *cr, Path *p) {
  cairo_new_path(cr);
  for (guint i = 0; i < p->commands->len; i++) {
    Command *c = &g_array_index(p->commands, Command, i);
    if (c->op == 'M')
      cairo_move_to(cr, c->p[0], c->p[1]);
    else if (c->op == 'L')
      cairo_line_to(cr, c->p[0], c->p[1]);
    else if (c->op == 'C')
      cairo_curve_to(cr, c->p[0], c->p[1], c->p[2], c->p[3], c->p[4], c->p[5]);
    else
      cairo_close_path(cr);
  }
  cairo_set_fill_rule(cr, p->rule);
  cairo_set_line_cap(cr, p->cap);
  cairo_set_line_join(cr, p->join);
  cairo_set_line_width(cr, p->width);
  cairo_set_miter_limit(cr, 4);
}

static void vector_paint(const Vector *vector, const Visual *v, cairo_t *cr,
                         double opacity) {
  for (guint i = 0; i < vector->paths->len; i++) {
    Path *p = vector->paths->pdata[i];
    cairo_save(cr);
    cairo_transform(cr, &p->matrix);
    path_append(cr, p);
    VisualColor f = v && v->override ? v->color : p->fill,
                s = v && v->override ? v->color : p->stroke;
    if (p->fill.a > 0) {
      cairo_set_source_rgba(cr, f.r, f.g, f.b,
                            p->fill.a * (v && v->override ? f.a : 1) * opacity);
      cairo_fill_preserve(cr);
    }
    if (p->stroke.a > 0 && p->width > 0) {
      cairo_set_source_rgba(cr, s.r, s.g, s.b,
                            p->stroke.a * (v && v->override ? s.a : 1) *
                                (v ? v->stroke_opacity : 1) * opacity);
      cairo_stroke(cr);
    } else
      cairo_new_path(cr);
    cairo_restore(cr);
  }
}
static void vector_ink(Vector *v) {
  cairo_surface_t *surface =
      cairo_recording_surface_create(CAIRO_CONTENT_COLOR_ALPHA, NULL);
  cairo_t *cr = cairo_create(surface);
  vector_paint(v, NULL, cr, 1);
  cairo_destroy(cr);
  cairo_recording_surface_ink_extents(surface, &v->ink[0], &v->ink[1],
                                      &v->ink[2], &v->ink[3]);
  cairo_surface_destroy(surface);
}
void visual_vector_draw(const Visual *v, cairo_t *cr, double x, double y,
                        double w, double h, double opacity) {
  if (!visual_has_vector(v))
    return;
  cairo_save(cr);
  vector_transform(v->vector, cr, x, y, w, h);
  vector_paint(v->vector, v, cr, opacity);
  cairo_restore(cr);
}
gboolean visual_vector_hit(const Visual *v, double x, double y, double w,
                           double h, double px, double py, double tolerance) {
  if (!visual_has_vector(v))
    return FALSE;
  cairo_surface_t *surface =
      cairo_recording_surface_create(CAIRO_CONTENT_ALPHA, NULL);
  cairo_t *cr = cairo_create(surface);
  vector_transform(v->vector, cr, x, y, w, h);
  gboolean hit = FALSE;
  for (guint i = 0; i < v->vector->paths->len && !hit; i++) {
    Path *p = v->vector->paths->pdata[i];
    cairo_save(cr);
    cairo_transform(cr, &p->matrix);
    path_append(cr, p);
    double tx = px, ty = py;
    cairo_device_to_user(cr, &tx, &ty);
    if (p->fill.a > 0 && cairo_in_fill(cr, tx, ty))
      hit = TRUE;
    double dx = tolerance, dy = tolerance;
    cairo_device_to_user_distance(cr, &dx, &dy);
    cairo_set_line_width(cr, MAX(p->width, 2 * MAX(fabs(dx), fabs(dy))));
    if (p->stroke.a > 0 && cairo_in_stroke(cr, tx, ty))
      hit = TRUE;
    cairo_restore(cr);
  }
  cairo_destroy(cr);
  cairo_surface_destroy(surface);
  return hit;
}
void visual_vector_bounds(const Visual *v, double x, double y, double w,
                          double h, double *bx, double *by, double *bw,
                          double *bh) {
  *bx = x;
  *by = y;
  *bw = w;
  *bh = h;
  if (!visual_has_vector(v))
    return;
  Vector *a = v->vector;
  double scale = MIN(w / a->box[2], h / a->box[3]),
         ox = x + (w - a->box[2] * scale) / 2 - a->box[0] * scale,
         oy = y + (h - a->box[3] * scale) / 2 - a->box[1] * scale;
  double right = MAX(x + w, ox + (a->ink[0] + a->ink[2]) * scale),
         bottom = MAX(y + h, oy + (a->ink[1] + a->ink[3]) * scale);
  *bx = MIN(x, ox + a->ink[0] * scale);
  *by = MIN(y, oy + a->ink[1] * scale);
  *bw = right - *bx;
  *bh = bottom - *by;
}

/* Intersect a ray with the actual paths. Cubic roots are isolated using their
 * derivative, keeping work bounded independently of zoom and curve scale. */
static double polynomial(const double p[4], double t) {
  return ((p[0] * t + p[1]) * t + p[2]) * t + p[3];
}
static void ray_curve(const double xy[8], double cx, double cy, double dx,
                      double dy, double *best) {
  double px[4] = {-xy[0] + 3 * xy[2] - 3 * xy[4] + xy[6],
                  3 * xy[0] - 6 * xy[2] + 3 * xy[4], 3 * (xy[2] - xy[0]),
                  xy[0]};
  double py[4] = {-xy[1] + 3 * xy[3] - 3 * xy[5] + xy[7],
                  3 * xy[1] - 6 * xy[3] + 3 * xy[5], 3 * (xy[3] - xy[1]),
                  xy[1]};
  double p[4];
  for (int i = 0; i < 4; i++)
    p[i] = px[i] * dy - py[i] * dx;
  p[3] += cy * dx - cx * dy;
  double bounds[4] = {0, 1, 0, 0};
  int count = 2;
  double a = 3 * p[0], b = 2 * p[1], c = p[2], disc = b * b - 4 * a * c;
  if (fabs(a) > 1e-12 && disc >= 0) {
    double roots[2] = {(-b - sqrt(disc)) / (2 * a),
                       (-b + sqrt(disc)) / (2 * a)};
    for (int i = 0; i < 2; i++)
      if (roots[i] > 0 && roots[i] < 1)
        bounds[count++] = roots[i];
  } else if (fabs(b) > 1e-12 && -c / b > 0 && -c / b < 1)
    bounds[count++] = -c / b;
  for (int i = 0; i < count; i++)
    for (int j = i + 1; j < count; j++)
      if (bounds[j] < bounds[i]) {
        double t = bounds[i];
        bounds[i] = bounds[j];
        bounds[j] = t;
      }
  for (int i = 0; i < count; i++) {
    double t = bounds[i], value = polynomial(p, t);
    if (i + 1 < count && value * polynomial(p, bounds[i + 1]) < 0) {
      double lo = t, hi = bounds[i + 1];
      for (int k = 0; k < 48; k++) {
        double mid = (lo + hi) / 2;
        if (value * polynomial(p, mid) > 0)
          lo = mid;
        else
          hi = mid;
      }
      t = (lo + hi) / 2;
    } else if (fabs(value) > 1e-7)
      continue;
    double u = ((polynomial(px, t) - cx) * dx + (polynomial(py, t) - cy) * dy) /
               (dx * dx + dy * dy);
    if (u >= 0)
      *best = MAX(*best, u);
  }
}
static void ray_line(double ax, double ay, double bx, double by, double cx,
                     double cy, double dx, double dy, double *best) {
  double p[8] = {ax,
                 ay,
                 ax + (bx - ax) / 3,
                 ay + (by - ay) / 3,
                 ax + 2 * (bx - ax) / 3,
                 ay + 2 * (by - ay) / 3,
                 bx,
                 by};
  ray_curve(p, cx, cy, dx, dy, best);
}
gboolean visual_vector_anchor(const Visual *v, double x, double y, double w,
                              double h, double tx, double ty, double *ax,
                              double *ay) {
  if (!visual_has_vector(v))
    return FALSE;
  double cx = x + w / 2, cy = y + h / 2, dx = tx - cx, dy = ty - cy, best = -1;
  double nearest = G_MAXDOUBLE, nx = 0, ny = 0;
  if (dx * dx + dy * dy < 1e-12)
    return FALSE;
  Vector *vector = v->vector;
  double scale = MIN(w / vector->box[2], h / vector->box[3]);
  for (guint i = 0; i < vector->paths->len; i++) {
    Path *p = vector->paths->pdata[i];
    if (p->fill.a <= 0 && (p->stroke.a <= 0 || p->width <= 0))
      continue;
    double firstx = 0, firsty = 0, lastx = 0, lasty = 0;
    gboolean started = FALSE;
    for (guint j = 0; j < p->commands->len; j++) {
      Command *c = &g_array_index(p->commands, Command, j);
      double coords[6];
      int count = c->op == 'C' ? 6 : c->op == 'Z' ? 0 : 2;
      for (int k = 0; k < count; k += 2) {
        double a = c->p[k], b = c->p[k + 1];
        cairo_matrix_transform_point(&p->matrix, &a, &b);
        coords[k] =
            x + (w - vector->box[2] * scale) / 2 + (a - vector->box[0]) * scale;
        coords[k + 1] =
            y + (h - vector->box[3] * scale) / 2 + (b - vector->box[1]) * scale;
      }
      if (c->op != 'M') {
        double ends[4] = {lastx, lasty,
                          c->op == 'Z' ? firstx : coords[count - 2],
                          c->op == 'Z' ? firsty : coords[count - 1]};
        for (int k = 0; k < 4; k += 2) {
          double distance = (ends[k] - tx) * (ends[k] - tx) +
                            (ends[k + 1] - ty) * (ends[k + 1] - ty);
          if (distance < nearest) {
            nearest = distance;
            nx = ends[k];
            ny = ends[k + 1];
          }
        }
      }
      if (c->op == 'M') {
        if (started && p->fill.a > 0)
          ray_line(lastx, lasty, firstx, firsty, cx, cy, dx, dy, &best);
        firstx = lastx = coords[0];
        firsty = lasty = coords[1];
        started = TRUE;
      } else if (c->op == 'C') {
        double curve[8] = {lastx,     lasty,     coords[0], coords[1],
                           coords[2], coords[3], coords[4], coords[5]};
        ray_curve(curve, cx, cy, dx, dy, &best);
        lastx = coords[4];
        lasty = coords[5];
      } else {
        double a = c->op == 'Z' ? firstx : coords[0],
               b = c->op == 'Z' ? firsty : coords[1];
        ray_line(lastx, lasty, a, b, cx, cy, dx, dy, &best);
        lastx = a;
        lasty = b;
      }
    }
    if (started && p->fill.a > 0)
      ray_line(lastx, lasty, firstx, firsty, cx, cy, dx, dy, &best);
  }
  if (best < 0) {
    /* An asymmetric/open icon need not cross a ray from its layout center.
     * Attach to a real path endpoint instead of an empty frame edge. */
    if (nearest == G_MAXDOUBLE)
      return FALSE;
    *ax = nx;
    *ay = ny;
    return TRUE;
  }
  *ax = cx + dx * best;
  *ay = cy + dy * best;
  return TRUE;
}
