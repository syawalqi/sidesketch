#include "ld.h"
#include "text.h"
static void source(cairo_t *c, const char *hex, double alpha) {
  GdkRGBA color;
  if (!gdk_rgba_parse(&color, hex))
    gdk_rgba_parse(&color, "#83baff");
  cairo_set_source_rgba(c, color.red, color.green, color.blue, alpha);
}
static Point anchor(Shape *s, Point toward) {
  Point vector;
  if (visual_vector_anchor(s->visual, s->x, s->y, s->w, s->h, toward.x,
                           toward.y, &vector.x, &vector.y))
    return vector;
  double cx = s->x + s->w / 2, cy = s->y + s->h / 2, dx = toward.x - cx,
         dy = toward.y - cy;
  double rw = MAX(1, s->w / 2), rh = MAX(1, s->h / 2), scale;
  if (!strcmp(s->type, "ellipse"))
    scale = 1 / sqrt(dx * dx / (rw * rw) + dy * dy / (rh * rh) + 1e-12);
  else if (!strcmp(s->type, "diamond"))
    scale = 1 / (fabs(dx) / rw + fabs(dy) / rh + 1e-12);
  else
    scale = MIN(rw / MAX(fabs(dx), 1e-9), rh / MAX(fabs(dy), 1e-9));
  if (!strcmp(s->type, "triangle") || !strcmp(s->type, "hexagon")) {
    Point vertices[6];
    int count;
    if (!strcmp(s->type, "triangle")) {
      vertices[0] = (Point){cx, s->y};
      vertices[1] = (Point){s->x + s->w, s->y + s->h};
      vertices[2] = (Point){s->x, s->y + s->h};
      count = 3;
    } else {
      vertices[0] = (Point){s->x + s->w * .25, s->y};
      vertices[1] = (Point){s->x + s->w * .75, s->y};
      vertices[2] = (Point){s->x + s->w, cy};
      vertices[3] = (Point){s->x + s->w * .75, s->y + s->h};
      vertices[4] = (Point){s->x + s->w * .25, s->y + s->h};
      vertices[5] = (Point){s->x, cy};
      count = 6;
    }
    double nearest = G_MAXDOUBLE;
    for (int i = 0; i < count; i++) {
      Point p = vertices[i], q = vertices[(i + 1) % count];
      double ex = q.x - p.x, ey = q.y - p.y, den = dx * ey - dy * ex;
      if (fabs(den) < 1e-12)
        continue;
      double t = ((p.x - cx) * ey - (p.y - cy) * ex) / den,
             u = ((p.x - cx) * dy - (p.y - cy) * dx) / den;
      if (t >= 0 && u >= -1e-9 && u <= 1 + 1e-9)
        nearest = MIN(nearest, t);
    }
    if (nearest < G_MAXDOUBLE)
      scale = nearest;
  }
  if (!strcmp(s->type, "rounded") ||
      (!strcmp(s->type, "rectangle") && visual_radius(s->visual, 0) > 0)) {
    double radius = MIN(
               visual_radius(s->visual, !strcmp(s->type, "rounded") ? 16 : 0),
               MIN(s->w, s->h) / 2),
           px = cx + dx * scale, py = cy + dy * scale;
    if ((px < s->x + radius || px > s->x + s->w - radius) &&
        (py < s->y + radius || py > s->y + s->h - radius)) {
      double kx = px < cx ? s->x + radius : s->x + s->w - radius,
             ky = py < cy ? s->y + radius : s->y + s->h - radius;
      double aa = dx * dx + dy * dy, bb = 2 * ((cx - kx) * dx + (cy - ky) * dy),
             cc = (cx - kx) * (cx - kx) + (cy - ky) * (cy - ky) -
                  radius * radius;
      double disc = bb * bb - 4 * aa * cc;
      if (aa > 1e-12 && disc >= 0)
        scale = MIN(scale, (-bb + sqrt(disc)) / (2 * aa));
    }
  }
  return (Point){cx + dx * scale, cy + dy * scale};
}
void shape_endpoints(Doc *d, Shape *s, Point *a, Point *b) {
  *a = (Point){s->x, s->y};
  *b = (Point){s->x + s->w, s->y + s->h};
  Shape *from = d ? doc_find(d, s->from) : NULL,
        *to = d ? doc_find(d, s->to) : NULL;
  if (from)
    *a = (Point){from->x + from->w / 2, from->y + from->h / 2};
  if (to)
    *b = (Point){to->x + to->w / 2, to->y + to->h / 2};
  Point ca = *a, cb = *b;
  if (from)
    *a = anchor(from, cb);
  if (to)
    *b = anchor(to, ca);
}
static void rounded(cairo_t *c, double x, double y, double w, double h,
                    double r) {
  r = MIN(r, MIN(w, h) / 2);
  cairo_new_sub_path(c);
  cairo_arc(c, x + w - r, y + r, r, -G_PI / 2, 0);
  cairo_arc(c, x + w - r, y + h - r, r, 0, G_PI / 2);
  cairo_arc(c, x + r, y + h - r, r, G_PI / 2, G_PI);
  cairo_arc(c, x + r, y + r, r, G_PI, 3 * G_PI / 2);
  cairo_close_path(c);
}
static void shape_path(cairo_t *c, Doc *d, Shape *s) {
  double x = s->x, y = s->y, w = s->w, h = s->h;
  if (!strcmp(s->type, "ellipse")) {
    cairo_save(c);
    cairo_translate(c, x + w / 2, y + h / 2);
    cairo_scale(c, MAX(.01, w / 2), MAX(.01, h / 2));
    cairo_arc(c, 0, 0, 1, 0, 2 * G_PI);
    cairo_restore(c);
  } else if (!strcmp(s->type, "rounded") ||
             (!strcmp(s->type, "rectangle") && visual_radius(s->visual, 0) > 0))
    rounded(c, x, y, w, h,
            visual_radius(s->visual, !strcmp(s->type, "rounded") ? 16 : 0));
  else if (!strcmp(s->type, "triangle")) {
    cairo_move_to(c, x + w / 2, y);
    cairo_line_to(c, x + w, y + h);
    cairo_line_to(c, x, y + h);
    cairo_close_path(c);
  } else if (!strcmp(s->type, "diamond")) {
    cairo_move_to(c, x + w / 2, y);
    cairo_line_to(c, x + w, y + h / 2);
    cairo_line_to(c, x + w / 2, y + h);
    cairo_line_to(c, x, y + h / 2);
    cairo_close_path(c);
  } else if (!strcmp(s->type, "hexagon")) {
    cairo_move_to(c, x + w * .25, y);
    cairo_line_to(c, x + w * .75, y);
    cairo_line_to(c, x + w, y + h * .5);
    cairo_line_to(c, x + w * .75, y + h);
    cairo_line_to(c, x + w * .25, y + h);
    cairo_line_to(c, x, y + h * .5);
    cairo_close_path(c);
  } else if (!strcmp(s->type, "line") || !strcmp(s->type, "arrow")) {
    Point a, b;
    shape_endpoints(d, s, &a, &b);
    cairo_move_to(c, a.x, a.y);
    if (s->elbow) {
      cairo_line_to(c, (a.x + b.x) / 2, a.y);
      cairo_line_to(c, (a.x + b.x) / 2, b.y);
    }
    cairo_line_to(c, b.x, b.y);
  } else if (!strcmp(s->type, "pen")) {
    for (guint i = 0; i < s->points->len; i++) {
      Point p = g_array_index(s->points, Point, i);
      if (i)
        cairo_line_to(c, p.x, p.y);
      else
        cairo_move_to(c, p.x, p.y);
    }
  } else if (strcmp(s->type, "text"))
    cairo_rectangle(c, x, y, w, h);
}
gboolean shape_hit(Doc *d, Shape *s, double x, double y, double tolerance) {
  Shape *frame = shape_screen(d, s);
  if (frame && (x < frame->x || y < frame->y || x > frame->x + frame->w ||
                y > frame->y + frame->h)) return FALSE;
  if (visual_has_vector(s->visual))
    return visual_vector_hit(s->visual, s->x, s->y, s->w, s->h, x, y,
                             tolerance);
  cairo_surface_t *surface =
      cairo_recording_surface_create(CAIRO_CONTENT_COLOR_ALPHA, NULL);
  cairo_t *c = cairo_create(surface);
  shape_path(c, d, s);
  cairo_set_line_width(c, MAX(s->width, tolerance * 2));
  gboolean hit = cairo_in_stroke(c, x, y);
  if (*s->label && (!strcmp(s->type, "line") || !strcmp(s->type, "arrow"))) {
    TextMetrics m;
    PangoLayout *l = shape_layout(c, d, s, &m);
    PangoRectangle ink, logical;
    pango_layout_get_pixel_extents(l, &ink, &logical);
    hit |= x >= m.x + MIN(logical.x, ink.x) &&
           x <= m.x + MAX(logical.x + logical.width, ink.x + ink.width) &&
           y >= m.y + MIN(logical.y, ink.y) &&
           y <= m.y + MAX(logical.y + logical.height, ink.y + ink.height);
    g_object_unref(l);
  }
  if (strcmp(s->type, "line") && strcmp(s->type, "arrow") &&
      strcmp(s->type, "pen")) {
    if (!strcmp(s->type, "text")) {
      double tx, ty, tw, th;
      shape_bounds(d, s, &tx, &ty, &tw, &th);
      hit |= x >= tx && x <= tx + tw && y >= ty && y <= ty + th;
    } else
      hit |= cairo_in_fill(c, x, y);
  }
  cairo_destroy(c);
  cairo_surface_destroy(surface);
  return hit;
}
static cairo_user_data_key_t background_key;
void render_background(cairo_t *c, const char *background) {
  cairo_set_user_data(c, &background_key, (void *)background, NULL);
}
static double luminance(GdkRGBA color) {
  double rgb[] = {color.red, color.green, color.blue};
  for (int i = 0; i < 3; i++)
    rgb[i] =
        rgb[i] <= .04045 ? rgb[i] / 12.92 : pow((rgb[i] + .055) / 1.055, 2.4);
  return .2126 * rgb[0] + .7152 * rgb[1] + .0722 * rgb[2];
}
static const char *label_color(cairo_t *c, Shape *s) {
  if (strcmp(s->text_color, "auto"))
    return s->text_color;
  const char *background = cairo_get_user_data(c, &background_key);
  if (!background)
    background = "#191e26";
  GdkRGBA bg, fill;
  gdk_rgba_parse(&bg, background);
  if (visual_has_gradient(s->visual)) {
    VisualColor c = visual_center_color(s->visual);
    double alpha = c.a * s->fill_opacity;
    bg.red = bg.red * (1 - alpha) + c.r * alpha;
    bg.green = bg.green * (1 - alpha) + c.g * alpha;
    bg.blue = bg.blue * (1 - alpha) + c.b * alpha;
  } else if (strcmp(s->fill, "none") && gdk_rgba_parse(&fill, s->fill)) {
    bg.red = bg.red * (1 - s->fill_opacity) + fill.red * s->fill_opacity;
    bg.green = bg.green * (1 - s->fill_opacity) + fill.green * s->fill_opacity;
    bg.blue = bg.blue * (1 - s->fill_opacity) + fill.blue * s->fill_opacity;
  }
  double value = luminance(bg);
  if (!strcmp(s->type, "text")) {
    GdkRGBA stroke;
    gdk_rgba_parse(&stroke, s->stroke);
    double foreground = luminance(stroke);
    if ((MAX(value, foreground) + .05) / (MIN(value, foreground) + .05) >= 4.5)
      return s->stroke;
  }
  GdkRGBA dark, light;
  gdk_rgba_parse(&dark, "#191e26");
  gdk_rgba_parse(&light, "#edf2f8");
  double dark_contrast =
      (MAX(value, luminance(dark)) + .05) / (MIN(value, luminance(dark)) + .05);
  double light_contrast = (MAX(value, luminance(light)) + .05) /
                          (MIN(value, luminance(light)) + .05);
  return dark_contrast >= light_contrast ? "#191e26" : "#edf2f8";
}
static gboolean measure_layout(PangoLayout *l, PangoFontDescription *f,
                               double size, double w, double h,
                               PangoRectangle *ink, PangoRectangle *logical) {
  pango_font_description_set_size(f, lround(size * PANGO_SCALE));
  pango_layout_set_font_description(l, f);
  pango_layout_get_pixel_extents(l, ink, logical);
  return MAX(logical->width, ink->x + ink->width) - MIN(0, ink->x) <= w &&
         MAX(logical->height, ink->y + ink->height) - MIN(0, ink->y) <= h;
}
static RenderStats counters;
RenderStats render_stats(void) { return counters; }
PangoLayout *canvas_text_layout(cairo_t *c) {
  counters.layouts++;
  /* Layout uses canvas units, independent of view/export scale. In particular,
   * Pango's line-spacing metrics must not inherit the drawing transform. */
  cairo_save(c);
  cairo_identity_matrix(c);
  PangoLayout *layout = pango_cairo_create_layout(c);
  cairo_restore(c);
  return layout;
}
static void connector_label_position(Doc *d, Shape *s, PangoLayout *layout,
                                     TextMetrics *m) {
  Point a, b;
  shape_endpoints(d, s, &a, &b);
  Point path[] = {a, {(a.x + b.x) / 2, a.y}, {(a.x + b.x) / 2, b.y}, b};
  int count = s->elbow ? 4 : 2;
  if (!s->elbow)
    path[1] = b;
  double length = 0;
  for (int i = 1; i < count; i++)
    length += hypot(path[i].x - path[i - 1].x, path[i].y - path[i - 1].y);
  Point midpoint = a, normal = {0, -1};
  double remaining = length / 2;
  for (int i = 1; i < count; i++) {
    double dx = path[i].x - path[i - 1].x, dy = path[i].y - path[i - 1].y,
           segment = hypot(dx, dy);
    if (segment < 1e-9)
      continue;
    if (remaining <= segment) {
      midpoint = (Point){path[i - 1].x + dx * remaining / segment,
                         path[i - 1].y + dy * remaining / segment};
      normal = (Point){-dy / segment, dx / segment};
      /* Keep captions above horizontal paths and right of vertical paths,
       * including when the arrow direction is reversed. */
      if (normal.y > 1e-9 || (fabs(normal.y) <= 1e-9 && normal.x < 0)) {
        normal.x = -normal.x;
        normal.y = -normal.y;
      }
      break;
    }
    remaining -= segment;
  }
  PangoRectangle ink, logical;
  pango_layout_get_pixel_extents(layout, &ink, &logical);
  double left = MIN(ink.x, logical.x), top = MIN(ink.y, logical.y),
         right = MAX(ink.x + ink.width, logical.x + logical.width),
         bottom = MAX(ink.y + ink.height, logical.y + logical.height);
  double offset = 8 + fabs(normal.x) * (right - left) / 2 +
                  fabs(normal.y) * (bottom - top) / 2;
  m->x = midpoint.x + normal.x * offset - (left + right) / 2;
  m->y = midpoint.y + normal.y * offset - (top + bottom) / 2;
}
typedef struct {
  PangoLayout *layout;
  TextMetrics metrics;
} LayoutEntry;
typedef struct LayoutScope {
  GHashTable *variants[2];
  struct LayoutScope *previous;
} LayoutScope;
static GPrivate layout_scope = G_PRIVATE_INIT(NULL);
static void layout_entry_free(LayoutEntry *entry) {
  g_object_unref(entry->layout);
  g_free(entry);
}
void render_layout_cache_begin(void) {
  LayoutScope *scope = g_new0(LayoutScope, 1);
  scope->previous = g_private_get(&layout_scope);
  for (int i = 0; i < 2; i++)
    scope->variants[i] = g_hash_table_new_full(
        g_direct_hash, g_direct_equal, NULL, (GDestroyNotify)layout_entry_free);
  g_private_set(&layout_scope, scope);
}
void render_layout_cache_end(void) {
  LayoutScope *scope = g_private_get(&layout_scope);
  if (!scope)
    return;
  g_private_set(&layout_scope, scope->previous);
  for (int i = 0; i < 2; i++)
    g_hash_table_unref(scope->variants[i]);
  g_free(scope);
}
PangoLayout *shape_layout(cairo_t *c, Doc *d, Shape *s, TextMetrics *m) {
  LayoutScope *scope = g_private_get(&layout_scope);
  GHashTable *variant =
      scope ? scope->variants[cairo_surface_get_type(cairo_get_target(c)) ==
                                      CAIRO_SURFACE_TYPE_IMAGE
                                  ? 0
                                  : 1]
            : NULL;
  LayoutEntry *cached = variant ? g_hash_table_lookup(variant, s) : NULL;
  if (cached) {
    *m = cached->metrics;
    return g_object_ref(cached->layout);
  }
  gboolean floating = !strcmp(s->type, "line") || !strcmp(s->type, "arrow") ||
                      !strcmp(s->type, "pen");
  double box_width = floating ? MAX(80, fabs(s->w)) : s->w;
  PangoLayout *l = canvas_text_layout(c);
  PangoFontDescription *f =
      native_text_setup(l, s->label, s->font, s->font_size, s->bold, s->align,
                        s->line_height, MAX(1, box_width - 2 * s->padding));
  double size = s->font_size;
  PangoRectangle ink, logical;
  double w = MAX(1, box_width - 2 * s->padding),
         h = floating ? G_MAXDOUBLE : MAX(1, s->h - 2 * s->padding);
  gboolean fits = measure_layout(l, f, size, w, h, &ink, &logical);
  if (*s->label && !strcmp(s->fit, "shrink") && !fits && size > 10) {
    int low = 10, high = ceil(size);
    if (measure_layout(l, f, 10, w, h, &ink, &logical)) {
      /* Integer sizes bound both the search and the number of font-cache
       * entries. */
      while (high - low > 1) {
        int middle = (low + high) / 2;
        if (measure_layout(l, f, middle, w, h, &ink, &logical))
          low = middle;
        else
          high = middle;
      }
    }
    size = low;
    fits = measure_layout(l, f, size, w, h, &ink, &logical);
  }
  pango_font_description_free(f);
  m->width = *s->label ? MAX(logical.x + logical.width, ink.x + ink.width) -
                             MIN(logical.x, ink.x)
                       : 0;
  m->height = *s->label ? MAX(logical.y + logical.height, ink.y + ink.height) -
                              MIN(logical.y, ink.y)
                        : 0;
  m->font_size = size;
  m->x = s->x + s->padding;
  m->y = s->y + s->padding;
  if (strcmp(s->type, "text")) {
    double extra = MAX(0, s->h - 2 * s->padding - m->height);
    if (!strcmp(s->valign, "center"))
      m->y += extra / 2;
    else if (!strcmp(s->valign, "bottom"))
      m->y += extra;
  }
  m->overflow = *s->label && !fits;
  if (*s->label && (!strcmp(s->type, "line") || !strcmp(s->type, "arrow")))
    connector_label_position(d, s, l, m);
  if (variant) {
    LayoutEntry *entry = g_new(LayoutEntry, 1);
    entry->layout = g_object_ref(l);
    entry->metrics = *m;
    g_hash_table_insert(variant, s, entry);
  }
  return l;
}
double shape_text_measure_height(const Shape *s, double width) {
  if (!s)
    return 28;
  cairo_surface_t *surface =
      cairo_recording_surface_create(CAIRO_CONTENT_COLOR_ALPHA, NULL);
  cairo_t *c = cairo_create(surface);
  TextMetrics m;
  Shape measure = *s;
  measure.w = MAX(1, width);
  measure.h = G_MAXDOUBLE;
  PangoLayout *l = shape_layout(c, NULL, &measure, &m);
  double out = MAX(28, ceil(m.height + 2 * s->padding));
  g_object_unref(l);
  cairo_destroy(c);
  cairo_surface_destroy(surface);
  return out;
}
void shape_text_autosize(Shape *s) {
  if (strcmp(s->type, "text"))
    return;
  s->h = shape_text_measure_height(s, s->w);
}
gboolean shape_text_ink_bounds(Doc *d, Shape *s, double *x, double *y,
                               double *w, double *h) {
  if (!s || !*s->label)
    return FALSE;
  cairo_surface_t *surface =
      cairo_recording_surface_create(CAIRO_CONTENT_COLOR_ALPHA, NULL);
  cairo_t *c = cairo_create(surface);
  TextMetrics m;
  PangoLayout *l = shape_layout(c, d, s, &m);
  PangoRectangle ink;
  pango_layout_get_extents(l, &ink, NULL);
  gboolean has_ink = ink.width > 0 && ink.height > 0;
  if (has_ink) {
    if (x)
      *x = m.x + (double)ink.x / PANGO_SCALE;
    if (y)
      *y = m.y + (double)ink.y / PANGO_SCALE;
    if (w)
      *w = (double)ink.width / PANGO_SCALE;
    if (h)
      *h = (double)ink.height / PANGO_SCALE;
  }
  g_object_unref(l);
  cairo_destroy(c);
  cairo_surface_destroy(surface);
  return has_ink;
}
JsonNode *shape_render_facts_ex(Doc *d, Shape *s, gboolean detailed) {
  JsonNode *n = json_object_node();
  JsonObject *o = json_node_get_object(n);
  cairo_surface_t *surface =
      cairo_recording_surface_create(CAIRO_CONTENT_COLOR_ALPHA, NULL);
  cairo_t *c = cairo_create(surface);
  TextMetrics m;
  PangoLayout *l = shape_layout(c, d, s, &m);
  json_object_set_double_member(o, "text_width", m.width);
  json_object_set_double_member(o, "text_height", m.height);
  json_object_set_double_member(o, "effective_font_size", m.font_size);
  json_object_set_boolean_member(o, "overflow", m.overflow);
  json_object_set_boolean_member(o, "ellipsized", FALSE);
  json_object_set_double_member(o, "fill_opacity", s->fill_opacity);
  json_object_set_string_member(o, "text_color", label_color(c, s));
  json_object_set_double_member(o, "line_height", s->line_height);
  if (detailed) {
    json_object_set_int_member(o, "line_count",
                               *s->label ? pango_layout_get_line_count(l) : 0);
    PangoRectangle ink;
    pango_layout_get_extents(l, &ink, NULL);
    if (*s->label && ink.width > 0 && ink.height > 0) {
      JsonObject *ib = json_object_new();
      json_object_set_double_member(ib, "x",
                                    m.x + (double)ink.x / PANGO_SCALE);
      json_object_set_double_member(ib, "y",
                                    m.y + (double)ink.y / PANGO_SCALE);
      json_object_set_double_member(ib, "w", (double)ink.width / PANGO_SCALE);
      json_object_set_double_member(ib, "h", (double)ink.height / PANGO_SCALE);
      json_object_set_object_member(o, "text_ink", ib);
    } else {
      json_object_set_null_member(o, "text_ink");
    }
    json_object_set_string_member(o, "requested_font", s->font);
    JsonArray *resolved = json_array_new();
    JsonArray *runs = json_array_new();
    GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    if (*s->label) {
      PangoLayoutIter *it = pango_layout_get_iter(l);
      guint run_count = 0;
      do {
        PangoLayoutRun *run = pango_layout_iter_get_run_readonly(it);
        if (!run || !run->item || !run->item->analysis.font)
          continue;
        PangoFontDescription *fd = pango_font_describe(run->item->analysis.font);
        const char *fam = fd ? pango_font_description_get_family(fd) : NULL;
        if (fam && *fam) {
          if (!g_hash_table_contains(seen, fam)) {
            g_hash_table_add(seen, g_strdup(fam));
            json_array_add_string_element(resolved, fam);
          }
          if (run_count < 64) {
            JsonObject *ro = json_object_new();
            json_object_set_string_member(ro, "family", fam);
            json_object_set_int_member(ro, "bytes", run->item->length);
            json_array_add_object_element(runs, ro);
            run_count++;
          }
        }
        if (fd)
          pango_font_description_free(fd);
      } while (pango_layout_iter_next_run(it));
      pango_layout_iter_free(it);
    }
    g_hash_table_unref(seen);
    json_object_set_array_member(o, "resolved_fonts", resolved);
    json_object_set_array_member(o, "font_runs", runs);
  }
  g_object_unref(l);
  cairo_destroy(c);
  cairo_surface_destroy(surface);
  return n;
}
JsonNode *shape_render_facts(Doc *d, Shape *s) {
  return shape_render_facts_ex(d, s, FALSE);
}
void shape_bounds(Doc *d, Shape *s, double *x, double *y, double *w,
                  double *h) {
  *x = MIN(s->x, s->x + s->w);
  *y = MIN(s->y, s->y + s->h);
  *w = fabs(s->w);
  *h = fabs(s->h);
  if (visual_has_vector(s->visual)) {
    visual_vector_bounds(s->visual, s->x, s->y, s->w, s->h, x, y, w, h);
    return;
  }
  if (!strcmp(s->type, "line") || !strcmp(s->type, "arrow")) {
    Point a, b;
    shape_endpoints(d, s, &a, &b);
    *x = MIN(a.x, b.x);
    *y = MIN(a.y, b.y);
    *w = fabs(b.x - a.x);
    *h = fabs(b.y - a.y);
  }
  if (!strcmp(s->type, "pen")) {
    double right = *x + *w, bottom = *y + *h;
    for (guint i = 0; i < s->points->len; i++) {
      Point p = g_array_index(s->points, Point, i);
      *x = MIN(*x, p.x);
      *y = MIN(*y, p.y);
      right = MAX(right, p.x);
      bottom = MAX(bottom, p.y);
    }
    *w = right - *x;
    *h = bottom - *y;
  }
  if (*s->label && (!strcmp(s->type, "text") || !strcmp(s->type, "line") ||
                    !strcmp(s->type, "arrow") || !strcmp(s->type, "pen"))) {
    cairo_surface_t *surface =
        cairo_recording_surface_create(CAIRO_CONTENT_COLOR_ALPHA, NULL);
    cairo_t *c = cairo_create(surface);
    TextMetrics m;
    PangoLayout *l = shape_layout(c, d, s, &m);
    PangoRectangle ink, logical;
    pango_layout_get_pixel_extents(l, &ink, &logical);
    double right =
        MAX(*x + *w, m.x + MAX(logical.x + logical.width, ink.x + ink.width));
    double bottom =
        MAX(*y + *h, m.y + MAX(logical.y + logical.height, ink.y + ink.height));
    *x = MIN(*x, m.x + MIN(logical.x, ink.x));
    *y = MIN(*y, m.y + MIN(logical.y, ink.y));
    *w = right - *x;
    *h = bottom - *y;
    g_object_unref(l);
    cairo_destroy(c);
    cairo_surface_destroy(surface);
  }
}
void draw_shape_detail(cairo_t *c, Doc *d, Shape *s, gboolean text,
                       gboolean bars, double min_width) {
  cairo_save(c);
  Shape *frame = shape_screen(d, s);
  if (frame) {
    cairo_rectangle(c, frame->x, frame->y, frame->w, frame->h);
    cairo_clip(c);
  }
  if (visual_has_vector(s->visual)) {
    visual_vector_draw(s->visual, c, s->x, s->y, s->w, s->h, s->fill_opacity);
    cairo_restore(c);
    return;
  }
  cairo_new_path(c);
  shape_path(c, d, s);
  cairo_set_line_width(c, MAX(s->width, min_width));
  cairo_set_line_cap(c, CAIRO_LINE_CAP_ROUND);
  cairo_set_line_join(c, CAIRO_LINE_JOIN_ROUND);
  double dash[] = {8, 6};
  if (s->dashed)
    cairo_set_dash(c, dash, 2, 0);
  if (visual_has_gradient(s->visual))
    visual_fill(s->visual, c, s->x, s->y, s->w, s->h, s->fill_opacity);
  else if (strcmp(s->fill, "none") && strcmp(s->type, "line") &&
           strcmp(s->type, "arrow") && strcmp(s->type, "pen")) {
    source(c, s->fill, s->fill_opacity);
    cairo_fill_preserve(c);
  }
  source(c, s->stroke, visual_stroke_opacity(s->visual));
  cairo_stroke(c);
  if (!strcmp(s->type, "arrow")) {
    Point a, b;
    shape_endpoints(d, s, &a, &b);
    double angle = s->elbow && fabs(b.x - a.x) > .1
                       ? (b.x > a.x ? 0 : G_PI)
                       : atan2(b.y - a.y, b.x - a.x);
    double len = 10 + s->width;
    cairo_set_dash(c, NULL, 0, 0);
    cairo_move_to(c, b.x - len * cos(angle - .45),
                  b.y - len * sin(angle - .45));
    cairo_line_to(c, b.x, b.y);
    cairo_line_to(c, b.x - len * cos(angle + .45),
                  b.y - len * sin(angle + .45));
    cairo_stroke(c);
  }
  if (*s->label && !text && bars && !strcmp(s->type, "text")) {
    counters.placeholders++;
    /* A placement hint, not a text layout. Keep it inside the saved rectangle.
     */
    source(c, label_color(c, s), .35);
    const char *line = s->label;
    for (int row = 0; row < 3 && *line; row++) {
      const char *end = strchr(line, '\n');
      gsize bytes = end ? (gsize)(end - line) : strlen(line);
      double y = s->y + s->padding + row * s->font_size * s->line_height;
      if (y >= s->y + s->h)
        break;
      double width = MIN(MAX(0, s->w - 2 * s->padding),
                         g_utf8_strlen(line, bytes) * s->font_size * .55);
      cairo_rectangle(c, s->x + s->padding, y, width,
                      MIN(MAX(min_width, s->font_size * .12), s->y + s->h - y));
      cairo_fill(c);
      if (!end)
        break;
      line = end + 1;
    }
  }
  if (*s->label && text && !shape_is_frame(s)) {
    TextMetrics m;
    PangoLayout *l = shape_layout(c, d, s, &m);
    source(c, label_color(c, s), 1);
    cairo_save(c);
    gboolean box_label = strcmp(s->type, "text") && strcmp(s->type, "line") &&
                         strcmp(s->type, "arrow") && strcmp(s->type, "pen");
    if (box_label) {
      cairo_rectangle(c, s->x, s->y, s->w, s->h);
      cairo_clip(c);
    }
    cairo_move_to(c, m.x, m.y);
    counters.glyph_draws++;
    pango_cairo_show_layout(c, l);
    cairo_restore(c);
    if (m.overflow && box_label) {
      cairo_set_source_rgb(c, 1, .65, .25);
      cairo_move_to(c, s->x + s->w - 7, s->y);
      cairo_line_to(c, s->x + s->w, s->y);
      cairo_line_to(c, s->x + s->w, s->y + 7);
      cairo_close_path(c);
      cairo_fill(c);
    }
    g_object_unref(l);
  }
  cairo_restore(c);
}
void draw_shape(cairo_t *c, Doc *d, Shape *s) {
  draw_shape_detail(c, d, s, TRUE, FALSE, 0);
}
void draw_document(cairo_t *c, Doc *d) {
  double left, top, right, bottom;
  cairo_clip_extents(c, &left, &top, &right, &bottom);
  for (guint i = 0; i < d->shapes->len; i++) {
    Shape *s = g_ptr_array_index(d->shapes, i);
    double x, y, w, h;
    shape_bounds(d, s, &x, &y, &w, &h);
    double margin = s->width + 12;
    if (x + w + margin < left || x - margin > right || y + h + margin < top ||
        y - margin > bottom)
      continue;
    draw_shape(c, d, s);
  }
}
cairo_pattern_t *grid_pattern_new_tinted(double zoom, double scale,
                                         double *period, double r, double g,
                                         double b, double a) {
  double step = 24 * zoom;
  while (step < 12)
    step *= 2;
  while (step > 60)
    step /= 2;
  *period = step;
  int pixels = CLAMP((int)ceil(step * scale), 1, 512);
  cairo_surface_t *tile =
      cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pixels, pixels);
  cairo_t *dot = cairo_create(tile);
  cairo_scale(dot, pixels / step, pixels / step);
  cairo_set_source_rgba(dot, r, g, b, a);
  cairo_arc(dot, step / 2, step / 2, .7, 0, 2 * G_PI);
  cairo_fill(dot);
  cairo_destroy(dot);
  cairo_pattern_t *pattern = cairo_pattern_create_for_surface(tile);
  cairo_pattern_set_extend(pattern, CAIRO_EXTEND_REPEAT);
  cairo_pattern_set_filter(pattern, CAIRO_FILTER_BILINEAR);
  cairo_surface_destroy(tile);
  return pattern;
}
cairo_pattern_t *grid_pattern_new(double zoom, double scale, double *period) {
  return grid_pattern_new_tinted(zoom, scale, period, .52, .6, .7, .16);
}
void grid_pattern_paint(cairo_t *c, cairo_pattern_t *pattern, double period,
                        int w, int h, double px, double py) {
  cairo_surface_t *tile;
  cairo_pattern_get_surface(pattern, &tile);
  double pixels = cairo_image_surface_get_width(tile), ratio = pixels / period;
  cairo_matrix_t matrix;
  cairo_matrix_init(&matrix, ratio, 0, 0, ratio,
                    pixels / 2 - fmod(px, period) * ratio,
                    pixels / 2 - fmod(py, period) * ratio);
  cairo_pattern_set_matrix(pattern, &matrix);
  cairo_save(c);
  cairo_set_source(c, pattern);
  cairo_rectangle(c, 0, 0, w, h);
  cairo_fill(c);
  cairo_restore(c);
}
void draw_grid(cairo_t *c, int w, int h, double zoom, double px, double py) {
  double sx, sy, step;
  cairo_surface_get_device_scale(cairo_get_target(c), &sx, &sy);
  cairo_pattern_t *pattern = grid_pattern_new(zoom, MAX(sx, sy), &step);
  grid_pattern_paint(c, pattern, step, w, h, px, py);
  cairo_pattern_destroy(pattern);
}
