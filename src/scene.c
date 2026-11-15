#include "ld.h"
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

/* Viewport-only pixels: a sharp visible image at rest, a quarter-resolution
 * image while navigating, and one resumable scratch patch. No offscreen bank.
 */
#define TILE 512
#define GUTTER 2
#define TILE_BYTES ((gsize)(TILE + 2 * GUTTER) * (TILE + 2 * GUTTER) * 4)
#define RASTER_LIMIT (LD_MAX_RASTER - 1024u * 1024u) /* grid reserve */
typedef struct {
  cairo_surface_t *image;
  cairo_region_t *valid;
  double zoom, scale, requested_scale, px, py, left, top;
  int width, height;
  gboolean coarse;
} View;
typedef struct {
  char *id;
  Shape *shape, *from, *to, *frame;
  guint64 rev, from_rev, to_rev, frame_rev, seen;
  guint order;
  double x, y, w, h;
  double fitted_font;
  gboolean label_visible, detail_set;
} Entry;
struct SceneCache {
  Doc *doc;
  char *document;
  guint64 revision, generation, serial, detail_serial;
  GPtrArray *array, *ordered, *large;
  GHashTable *entries, *cells, *hidden;
  guint count;
  View *current, *preview;
  cairo_surface_t *building;
  cairo_rectangle_int_t build_rect;
  cairo_t *build_cr;
  GPtrArray *build_shapes;
  guint build_index;
  cairo_rectangle_int_t damage;
  gboolean damaged;
  gsize bytes;
  double scale, target_scale, font_dpi;
  gboolean interactive, overview;
  double detail_zoom, detail_scale, font_pixels;
  gboolean raster_grid, light_theme;
  cairo_pattern_t *grid;
  double grid_zoom, grid_scale, grid_period;
  cairo_surface_t *drag_image;
  GPtrArray *drag_token;
  GHashTable *drag_members;
  gsize drag_bytes;
  guint64 drag_revision, drag_generation;
  double drag_zoom, drag_scale, drag_x, drag_y, drag_dx, drag_dy;
};
typedef struct {
  void *data;
  gsize length;
} MappedPixels;
static cairo_user_data_key_t pixels_key;
static void unmap_pixels(void *data) {
  MappedPixels *p = data;
  munmap(p->data, p->length);
  g_free(p);
}
static gsize image_bytes(cairo_surface_t *image) {
  MappedPixels *p = cairo_surface_get_user_data(image, &pixels_key);
  return p ? p->length
           : (gsize)cairo_image_surface_get_stride(image) *
                 cairo_image_surface_get_height(image);
}
static cairo_surface_t *new_image(int w, int h) {
  if (w <= 0 || h <= 0 || w > 32767 || h > 32767)
    return NULL;
  int stride = cairo_format_stride_for_width(CAIRO_FORMAT_ARGB32, w);
  gsize page = sysconf(_SC_PAGESIZE), size = (gsize)stride * h;
  size = (size + page - 1) / page * page;
  if (size > RASTER_LIMIT)
    return NULL;
  void *pixels = mmap(NULL, size, PROT_READ | PROT_WRITE,
                      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (pixels == MAP_FAILED)
    return NULL;
  cairo_surface_t *image = cairo_image_surface_create_for_data(
      pixels, CAIRO_FORMAT_ARGB32, w, h, stride);
  MappedPixels *owned = g_new(MappedPixels, 1);
  *owned = (MappedPixels){pixels, size};
  if (cairo_surface_status(image) != CAIRO_STATUS_SUCCESS ||
      cairo_surface_set_user_data(image, &pixels_key, owned, unmap_pixels) !=
          CAIRO_STATUS_SUCCESS) {
    cairo_surface_destroy(image);
    unmap_pixels(owned);
    return NULL;
  }
  return image;
}
static gboolean make_room(SceneCache *c, gsize bytes) {
  return c->bytes + c->drag_bytes + bytes <= RASTER_LIMIT;
}
static cairo_surface_t *cache_image(SceneCache *c, int w, int h) {
  gsize bytes = (gsize)MAX(0, w) * MAX(0, h) * 4 + 4096;
  if (!make_room(c, bytes))
    return NULL;
  cairo_surface_t *image = new_image(w, h);
  if (image)
    c->bytes += image_bytes(image);
  return image;
}
static void free_image(SceneCache *c, cairo_surface_t *image) {
  if (!image)
    return;
  c->bytes -= image_bytes(image);
  cairo_surface_destroy(image);
}
static void free_view(SceneCache *c, View **view) {
  View *v = *view;
  if (!v)
    return;
  free_image(c, v->image);
  cairo_region_destroy(v->valid);
  g_free(v);
  *view = NULL;
}
static void cancel_build(SceneCache *c) {
  if (!c->building)
    return;
  cairo_destroy(c->build_cr);
  g_ptr_array_unref(c->build_shapes);
  free_image(c, c->building);
  c->building = NULL;
}
static void clear_views(SceneCache *c) {
  cancel_build(c);
  free_view(c, &c->current);
  free_view(c, &c->preview);
}
void scene_cache_set_interactive(SceneCache *c, gboolean enabled) {
  if (c->interactive != enabled) {
    clear_views(c);
    scene_cache_end_drag(c);
    c->interactive = enabled;
    c->overview = FALSE;
  }
}
static cairo_rectangle_int_t view_bounds(View *v) {
  return (cairo_rectangle_int_t){0, 0, v->width, v->height};
}
static gboolean view_complete(View *v) {
  cairo_rectangle_int_t bounds = view_bounds(v);
  return cairo_region_contains_rectangle(v->valid, &bounds) ==
         CAIRO_REGION_OVERLAP_IN;
}
static void invalidate(SceneCache *c, Entry *e) {
  View *views[] = {c->current, c->preview};
  for (guint i = 0; i < G_N_ELEMENTS(views); i++) {
    View *v = views[i];
    if (!v)
      continue;
    double unit = v->zoom * v->scale;
    double x = floor(e->x * unit + (v->px - v->left) * v->scale),
           y = floor(e->y * unit + (v->py - v->top) * v->scale),
           right = ceil((e->x + e->w) * unit + (v->px - v->left) * v->scale),
           bottom = ceil((e->y + e->h) * unit + (v->py - v->top) * v->scale);
    int left = CLAMP(x, 0, v->width), top = CLAMP(y, 0, v->height);
    cairo_rectangle_int_t r = {left, top,
                               MAX(0, CLAMP(right, 0, v->width) - left),
                               MAX(0, CLAMP(bottom, 0, v->height) - top)};
    cairo_region_subtract_rectangle(v->valid, &r);
  }
}
static void entry_free(Entry *e) {
  g_free(e->id);
  g_free(e);
}
SceneCache *scene_cache_new(void) {
  SceneCache *c = g_new0(SceneCache, 1);
  c->entries = g_hash_table_new_full(g_str_hash, g_str_equal, NULL,
                                     (GDestroyNotify)entry_free);
  c->cells = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free,
                                   (GDestroyNotify)g_ptr_array_unref);
  c->hidden = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  c->ordered = g_ptr_array_new();
  c->large = g_ptr_array_new();
  return c;
}
void scene_cache_set_target_scale(SceneCache *c, double scale) {
  if (c)
    c->target_scale = isfinite(scale) && scale > 0 ? scale : 0;
}
void scene_cache_free(SceneCache *c) {
  if (!c)
    return;
  scene_cache_end_drag(c);
  clear_views(c);
  g_ptr_array_unref(c->ordered);
  g_ptr_array_unref(c->large);
  g_hash_table_unref(c->entries);
  g_hash_table_unref(c->cells);
  g_hash_table_unref(c->hidden);
  if (c->grid)
    cairo_pattern_destroy(c->grid);
  g_free(c->document);
  g_free(c);
}
static gboolean intersects(double x, double y, double w, double h, double a,
                           double b, double aw, double ah) {
  return x + w >= a && x <= a + aw && y + h >= b && y <= b + ah;
}
static gint64 cell_key(int x, int y) {
  return (gint64)(((guint64)(guint32)x << 32) | (guint32)y);
}
static void grid_add(SceneCache *c, Entry *e) {
  int x0 = floor(e->x / 512), y0 = floor(e->y / 512),
      x1 = floor((e->x + e->w) / 512), y1 = floor((e->y + e->h) / 512);
  if ((gint64)(x1 - x0 + 1) * (y1 - y0 + 1) > 64) {
    g_ptr_array_add(c->large, e);
    return;
  }
  for (int y = y0; y <= y1; y++)
    for (int x = x0; x <= x1; x++) {
      gint64 key = cell_key(x, y);
      GPtrArray *bucket = g_hash_table_lookup(c->cells, &key);
      if (!bucket) {
        gint64 *owned = g_new(gint64, 1);
        *owned = key;
        bucket = g_ptr_array_new();
        g_hash_table_insert(c->cells, owned, bucket);
      }
      g_ptr_array_add(bucket, e);
    }
}
static void sync_scene(SceneCache *c, Doc *d) {
  double dpi = pango_cairo_font_map_get_resolution(
      PANGO_CAIRO_FONT_MAP(pango_cairo_font_map_get_default()));
  gboolean reset = c->doc != d || g_strcmp0(c->document, d->id) ||
                       c->generation != d->generation || c->font_dpi != dpi;
  if (!reset && c->array == d->shapes && c->count == d->shapes->len &&
      c->revision == d->rev)
    return;
  cancel_build(c);
  if (reset) {
    clear_views(c);
    scene_cache_end_drag(c);
    g_hash_table_remove_all(c->entries);
    g_free(c->document);
    c->document = g_strdup(d->id);
  }
  c->doc = d;
  c->font_dpi = dpi;
  c->array = d->shapes;
  c->revision = d->rev;
  c->generation = d->generation;
  c->count = d->shapes->len;
  c->serial++;
  g_ptr_array_set_size(c->ordered, 0);
  for (guint i = 0; i < d->shapes->len; i++) {
    Shape *s = g_ptr_array_index(d->shapes, i);
    Entry *e = g_hash_table_lookup(c->entries, s->id);
    Shape *from = doc_find(d, s->from), *to = doc_find(d, s->to);
    Shape *frame = shape_screen(d, s);
    if (!e) {
      e = g_new0(Entry, 1);
      e->id = g_strdup(s->id);
      g_hash_table_insert(c->entries, e->id, e);
    }
    gboolean changed = e->shape != s || e->rev != s->rev || e->from != from ||
                       e->to != to || e->from_rev != (from ? from->rev : 0) ||
                       e->to_rev != (to ? to->rev : 0) ||
                       e->frame != frame || e->frame_rev != (frame ? frame->rev : 0);
    if (changed || e->order != i)
      invalidate(c, e);
    if (changed) {
      e->fitted_font = !strcmp(s->fit, "shrink") ? 0 : s->font_size;
      e->detail_set = FALSE;
      shape_bounds(d, s, &e->x, &e->y, &e->w, &e->h);
      double margin = s->width + 12;
      e->x -= margin;
      e->y -= margin;
      e->w += 2 * margin;
      e->h += 2 * margin;
    }
    if (changed)
      invalidate(c, e);
    e->shape = s;
    e->rev = s->rev;
    e->from = from;
    e->to = to;
    e->frame = frame;
    e->frame_rev = frame ? frame->rev : 0;
    e->from_rev = from ? from->rev : 0;
    e->to_rev = to ? to->rev : 0;
    e->order = i;
    e->seen = c->serial;
    g_ptr_array_add(c->ordered, e);
  }
  GHashTableIter iter;
  gpointer value;
  g_hash_table_iter_init(&iter, c->entries);
  while (g_hash_table_iter_next(&iter, NULL, &value))
    if (((Entry *)value)->seen != c->serial) {
      invalidate(c, value);
      g_hash_table_iter_remove(&iter);
    }
  g_hash_table_remove_all(c->cells);
  g_ptr_array_set_size(c->large, 0);
  for (guint i = 0; i < c->ordered->len; i++)
    grid_add(c, g_ptr_array_index(c->ordered, i));
}
/* Screen readability is independent of the raster's reduced sampling scale. */
static void detail_prepare(SceneCache *c, double zoom, double scale) {
  if (!c->interactive)
    return;
  gboolean overview = c->overview ? zoom < .25 : zoom <= .20;
  if (overview != c->overview) {
    clear_views(c);
    scene_cache_end_drag(c);
    c->overview = overview;
  }
  double font_pixels = (c->font_dpi > 0 ? c->font_dpi : 96) / 72.;
  double detail_scale = scale * (overview ? .5 : 1);
  if (c->detail_serial == c->serial && c->detail_zoom == zoom &&
      c->detail_scale == detail_scale && c->font_pixels == font_pixels)
    return;
  c->detail_serial = c->serial;
  c->detail_zoom = zoom;
  c->detail_scale = detail_scale;
  c->font_pixels = font_pixels;
  for (guint i = 0; i < c->ordered->len; i++) {
    Entry *e = g_ptr_array_index(c->ordered, i);
    double size =
        (e->fitted_font > 0 ? e->fitted_font : e->shape->font_size) * zoom * c->font_pixels;
    gboolean show = e->detail_set && e->label_visible ? size >= 5 : size >= 6;
    if (e->detail_set && show != e->label_visible) {
      cancel_build(c);
      invalidate(c, e);
      scene_cache_end_drag(c);
    }
    e->label_visible = show;
    e->detail_set = TRUE;
  }
}
static const char *scene_bg_hex(const SceneCache *c) {
  return c && c->light_theme ? "#E9EAE6" : "#1B1D1E";
}
static void scene_set_bg_color(const SceneCache *c, cairo_t *cr) {
  if (c && c->light_theme)
    cairo_set_source_rgb(cr, 233 / 255., 234 / 255., 230 / 255.);
  else
    cairo_set_source_rgb(cr, 27 / 255., 29 / 255., 30 / 255.);
}
void scene_cache_draw_shape(SceneCache *c, cairo_t *cr, Doc *d, Shape *s) {
  render_background(cr, scene_bg_hex(c));
  if (!c->interactive || c->detail_zoom <= 0) {
    draw_shape(cr, d, s);
    return;
  }
  Entry *e = g_hash_table_lookup(c->entries, s->id);
  gboolean original = e && e->shape == s;
  Shape *base = e ? e->shape : NULL;
  gboolean same_text =
      base && base->w == s->w && base->h == s->h &&
      base->font_size == s->font_size && base->padding == s->padding &&
      base->line_height == s->line_height && base->bold == s->bold &&
      !strcmp(base->label, s->label) && !strcmp(base->font, s->font) &&
      !strcmp(base->fit, s->fit);
  gboolean show =
      same_text ? e->label_visible : s->font_size * c->detail_zoom * c->font_pixels >= 6;
  if (show && *s->label && !strcmp(s->fit, "shrink") &&
      (!same_text || e->fitted_font == 0)) {
    TextMetrics metrics;
    PangoLayout *layout = shape_layout(cr, d, s, &metrics);
    g_object_unref(layout);
    show = metrics.font_size * c->detail_zoom * c->font_pixels >= 6;
    if (original) {
      e->fitted_font = metrics.font_size;
      e->label_visible = show;
    }
  }
  double minimum = c->overview ? 1 / (c->detail_zoom * c->detail_scale) : 0;
  draw_shape_detail(cr, d, s, show, TRUE, minimum);
}
static gint entry_order(gconstpointer a, gconstpointer b) {
  const Entry *x = *(Entry *const *)a, *y = *(Entry *const *)b;
  return (x->order > y->order) - (x->order < y->order);
}
static void query_add(GPtrArray *out, GHashTable *seen, Entry *e, double x,
                      double y, double w, double h) {
  if (!g_hash_table_contains(seen, e) &&
      intersects(e->x, e->y, e->w, e->h, x, y, w, h)) {
    g_hash_table_add(seen, e);
    g_ptr_array_add(out, e);
  }
}
GPtrArray *scene_cache_query(SceneCache *c, Doc *d, double x, double y,
                             double w, double h) {
  sync_scene(c, d);
  GPtrArray *entries = g_ptr_array_new(), *out = g_ptr_array_new();
  GHashTable *seen = g_hash_table_new(g_direct_hash, g_direct_equal);
  int x0 = floor(x / 512), y0 = floor(y / 512), x1 = floor((x + w) / 512),
      y1 = floor((y + h) / 512);
  if ((gint64)(x1 - x0 + 1) * (y1 - y0 + 1) > 4096) {
    for (guint i = 0; i < c->ordered->len; i++)
      query_add(entries, seen, g_ptr_array_index(c->ordered, i), x, y, w, h);
  } else {
    for (int yy = y0; yy <= y1; yy++)
      for (int xx = x0; xx <= x1; xx++) {
        gint64 key = cell_key(xx, yy);
        GPtrArray *bucket = g_hash_table_lookup(c->cells, &key);
        for (guint i = 0; bucket && i < bucket->len; i++)
          query_add(entries, seen, g_ptr_array_index(bucket, i), x, y, w, h);
      }
    for (guint i = 0; i < c->large->len; i++)
      query_add(entries, seen, g_ptr_array_index(c->large, i), x, y, w, h);
  }
  g_ptr_array_sort(entries, entry_order);
  for (guint i = 0; i < entries->len; i++)
    g_ptr_array_add(out, ((Entry *)g_ptr_array_index(entries, i))->shape);
  g_hash_table_unref(seen);
  g_ptr_array_unref(entries);
  return out;
}
static void prepare(SceneCache *c, Doc *d, GHashTable *hidden) {
  sync_scene(c, d);
  if (hidden == c->hidden ||
      (!g_hash_table_size(c->hidden) &&
       (!hidden || !g_hash_table_size(hidden))))
    return;
  /* Only members of the symmetric difference can change pixels. An ordinary
   * camera frame has no hidden objects and never visits the document here. */
  GHashTableIter it;
  gpointer id;
  g_hash_table_iter_init(&it, c->hidden);
  while (g_hash_table_iter_next(&it, &id, NULL)) {
    if (!hidden || !g_hash_table_contains(hidden, id)) {
      Entry *e = g_hash_table_lookup(c->entries, id);
      cancel_build(c);
      if (e)
        invalidate(c, e);
    }
  }
  if (hidden) {
    g_hash_table_iter_init(&it, hidden);
    while (g_hash_table_iter_next(&it, &id, NULL))
      if (!g_hash_table_contains(c->hidden, id)) {
        Entry *e = g_hash_table_lookup(c->entries, id);
        cancel_build(c);
        if (e)
          invalidate(c, e);
      }
  }
  g_hash_table_remove_all(c->hidden);
  if (hidden) {
    g_hash_table_iter_init(&it, hidden);
    while (g_hash_table_iter_next(&it, &id, NULL))
      g_hash_table_add(c->hidden, g_strdup(id));
  }
}
static gboolean has_visible(SceneCache *c, double x, double y, double w,
                             double h) {
  int x0 = floor(x / 512), y0 = floor(y / 512), x1 = floor((x + w) / 512),
      y1 = floor((y + h) / 512);
  if ((gint64)(x1 - x0 + 1) * (y1 - y0 + 1) > 4096) {
    for (guint i = 0; i < c->ordered->len; i++) {
      Entry *e = g_ptr_array_index(c->ordered, i);
      if (intersects(e->x, e->y, e->w, e->h, x, y, w, h))
        return TRUE;
    }
  } else {
    for (int yy = y0; yy <= y1; yy++)
      for (int xx = x0; xx <= x1; xx++) {
        gint64 key = cell_key(xx, yy);
        GPtrArray *bucket = g_hash_table_lookup(c->cells, &key);
        for (guint i = 0; bucket && i < bucket->len; i++) {
          Entry *e = g_ptr_array_index(bucket, i);
          if (intersects(e->x, e->y, e->w, e->h, x, y, w, h))
            return TRUE;
        }
      }
    for (guint i = 0; i < c->large->len; i++) {
      Entry *e = g_ptr_array_index(c->large, i);
      if (intersects(e->x, e->y, e->w, e->h, x, y, w, h))
        return TRUE;
    }
  }
  return FALSE;
}
static void direct_shapes(SceneCache *c, cairo_t *cr, Doc *d) {
  double x, y, right, bottom;
  cairo_clip_extents(cr, &x, &y, &right, &bottom);
  if (right <= x || bottom <= y)
    return;
  GPtrArray *visible = scene_cache_query(c, d, x, y, right - x, bottom - y);
  for (guint i = 0; i < visible->len; i++) {
    Shape *shape = g_ptr_array_index(visible, i);
    if (!g_hash_table_contains(c->hidden, shape->id))
      scene_cache_draw_shape(c, cr, d, shape);
  }
  g_ptr_array_unref(visible);
}
void scene_cache_draw(SceneCache *c, cairo_t *cr, Doc *d, GHashTable *hidden) {
  prepare(c, d, hidden);
  render_layout_cache_begin();
  direct_shapes(c, cr, d);
  render_layout_cache_end();
}

static void grid_prepare(SceneCache *c, double zoom, double scale);
static View *new_view(SceneCache *c, double zoom, double px, double py, int w,
                      int h, double scale, double left, double top,
                      gboolean coarse) {
  double requested_scale = scale;
  double available =
      (double)RASTER_LIMIT - c->bytes - c->drag_bytes - TILE_BYTES - 4096;
  if (coarse)
    available = MIN(available, RASTER_LIMIT / 3.);
  if (available < 4096)
    return NULL;
  while ((ceil((w - left) * scale) + 1) * (ceil((h - top) * scale) + 1) * 4 >
             available &&
         scale > 1e-5)
    scale /= 2;
  int width = ceil((w - left) * scale), height = ceil((h - top) * scale);
  cairo_surface_t *image = cache_image(c, width, height);
  if (!image)
    return NULL;
  View *v = g_new0(View, 1);
  *v = (View){.image = image,
              .valid = cairo_region_create(),
              .zoom = zoom,
              .scale = scale,
              .requested_scale = requested_scale,
              .px = px,
              .py = py,
              .left = left,
              .top = top,
              .width = width,
              .height = height,
              .coarse = coarse};
  return v;
}
static void clip_valid(cairo_t *cr, View *v) {
  cairo_new_path(cr);
  int count = cairo_region_num_rectangles(v->valid);
  for (int i = 0; i < count; i++) {
    cairo_rectangle_int_t r;
    cairo_region_get_rectangle(v->valid, i, &r);
    cairo_rectangle(cr, r.x, r.y, r.width, r.height);
  }
  cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
  cairo_clip(cr);
}
static gboolean view_needs_resample(cairo_t *cr, View *v, double ratio) {
  cairo_surface_t *target = cairo_get_target(cr);
  if (cairo_surface_get_type(target) == CAIRO_SURFACE_TYPE_RECORDING)
    return TRUE;
  double sx = 1, sy = 1;
  cairo_surface_get_device_scale(target, &sx, &sy);
  return fabs(ratio - 1.0) > 1e-6 || fabs(sx - v->scale) > 1e-6 ||
         fabs(sy - v->scale) > 1e-6;
}
static void paint_view(cairo_t *cr, View *v, double zoom, double px,
                       double py, gboolean allow_smooth) {
  if (!v || cairo_region_is_empty(v->valid))
    return;
  double ratio = zoom / v->zoom;
  gboolean smooth = allow_smooth && !v->coarse &&
                    view_needs_resample(cr, v, ratio);
  cairo_save(cr);
  cairo_translate(cr, px + (v->left - v->px) * ratio,
                  py + (v->top - v->py) * ratio);
  cairo_scale(cr, ratio / v->scale, ratio / v->scale);
  clip_valid(cr, v);
  cairo_set_operator(cr, smooth ? CAIRO_OPERATOR_OVER : CAIRO_OPERATOR_SOURCE);
  cairo_set_source_surface(cr, v->image, 0, 0);
  if (smooth)
    cairo_pattern_set_extend(cairo_get_source(cr), CAIRO_EXTEND_PAD);
  cairo_pattern_set_filter(cairo_get_source(cr),
                           smooth ? CAIRO_FILTER_BILINEAR : CAIRO_FILTER_NEAREST);
  cairo_paint(cr);
  cairo_restore(cr);
}
static void exclude_view(cairo_t *cr, View *v, double zoom, double px,
                         double py, int w, int h) {
  if (!v)
    return;
  double ratio = zoom / v->zoom, unit = ratio / v->scale;
  cairo_new_path(cr);
  cairo_rectangle(cr, 0, 0, w, h);
  for (int i = 0; i < cairo_region_num_rectangles(v->valid); i++) {
    cairo_rectangle_int_t r;
    cairo_region_get_rectangle(v->valid, i, &r);
    cairo_rectangle(cr, px + (v->left - v->px) * ratio + r.x * unit,
                    py + (v->top - v->py) * ratio + r.y * unit, r.width * unit,
                    r.height * unit);
  }
  cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
  cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
  cairo_clip(cr);
}
/* Snapshot only native pixels, never a previously resampled preview. Missing
 * parts retain the old world-anchored fallback until they are rendered anew. */
static View *coarsen(SceneCache *c, View *source) {
  double scale = source->scale / 4;
  View *v = new_view(c, source->zoom, source->px, source->py,
                     ceil(source->width / source->scale + source->left),
                     ceil(source->height / source->scale + source->top), scale,
                     source->left, source->top, TRUE);
  if (!v)
    return NULL;
  v->requested_scale = c->scale / 4;
  cairo_t *cr = cairo_create(v->image);
  cairo_scale(cr, v->scale, v->scale);
  cairo_translate(cr, -v->left, -v->top);
  paint_view(cr, source, v->zoom, v->px, v->py, FALSE);
  cairo_destroy(cr);
  double factor = v->scale / source->scale;
  for (int i = 0; i < cairo_region_num_rectangles(source->valid); i++) {
    cairo_rectangle_int_t r;
    cairo_region_get_rectangle(source->valid, i, &r);
    int left = ceil(r.x * factor), top = ceil(r.y * factor),
        right = floor((r.x + r.width) * factor),
        bottom = floor((r.y + r.height) * factor);
    cairo_rectangle_int_t dest = {left, top, MAX(0, right - left),
                                  MAX(0, bottom - top)};
    cairo_region_union_rectangle(v->valid, &dest);
  }
  return v;
}
/* Integer shifts preserve the original sample lattice. Newly exposed strips
 * become invalid; no interpolation error accumulates through repeated pans. */
static void shift_view(SceneCache *c, View *v, int dx, int dy) {
  if (!dx && !dy)
    return;
  if (abs(dx) >= v->width || abs(dy) >= v->height) {
    cancel_build(c);
    cairo_region_destroy(v->valid);
    v->valid = cairo_region_create();
  } else {
    cairo_surface_flush(v->image);
    guint8 *pixels = cairo_image_surface_get_data(v->image);
    int stride = cairo_image_surface_get_stride(v->image),
        start = dy > 0 ? v->height - 1 : 0, end = dy > 0 ? -1 : v->height,
        step = dy > 0 ? -1 : 1;
    for (int y = start; y != end; y += step) {
      int from = y - dy;
      if (from < 0 || from >= v->height)
        continue;
      memmove(pixels + y * stride + MAX(0, dx) * 4,
              pixels + from * stride + MAX(0, -dx) * 4,
              (v->width - abs(dx)) * 4);
    }
    cairo_surface_mark_dirty(v->image);
    cairo_region_translate(v->valid, dx, dy);
    cairo_rectangle_int_t bounds = view_bounds(v);
    cairo_region_intersect_rectangle(v->valid, &bounds);
    if (c->building) {
      c->build_rect.x += dx;
      c->build_rect.y += dy;
      if (c->build_rect.x + c->build_rect.width <= 0 ||
          c->build_rect.y + c->build_rect.height <= 0 ||
          c->build_rect.x >= v->width || c->build_rect.y >= v->height)
        cancel_build(c);
    }
  }
  v->px += dx / v->scale;
  v->py += dy / v->scale;
}
static gboolean same_view(View *v, double zoom, double px, double py, int w,
                          int h, double scale, double left, double top) {
  return v && !v->coarse && v->zoom == zoom && v->requested_scale == scale &&
         fabs(v->px - px) < 1e-9 && fabs(v->py - py) < 1e-9 &&
         fabs(v->left - left) < 1e-9 && fabs(v->top - top) < 1e-9 &&
         v->width == (int)ceil((w - left) * v->scale) &&
         v->height == (int)ceil((h - top) * v->scale);
}
void scene_cache_paint(SceneCache *c, cairo_t *cr, Doc *d, GHashTable *hidden,
                       double zoom, double px, double py, int w, int h,
                       gboolean approximate, gboolean grid) {
  prepare(c, d, hidden);
  double sx, sy;
  cairo_surface_get_device_scale(cairo_get_target(cr), &sx, &sy);
  double scale = c->target_scale > 0 ? c->target_scale : MAX(sx, sy);
  if (!isfinite(scale) || scale <= 0)
    scale = 1;
  cairo_matrix_t matrix;
  cairo_get_matrix(cr, &matrix);
  double left = -(matrix.x0 * scale - floor(matrix.x0 * scale)) / scale,
         top = -(matrix.y0 * scale - floor(matrix.y0 * scale)) / scale;
  c->scale = scale;
  detail_prepare(c, zoom, scale);
  double settled_scale = c->overview ? scale / 2 : scale;
  if (c->raster_grid != grid) {
    clear_views(c);
    c->raster_grid = grid;
  }
  gboolean empty = !has_visible(c, -px / zoom, -py / zoom, w / zoom, h / zoom);
  if (empty) {
    clear_views(c);
    if (grid) {
      grid_prepare(c, zoom, scale);
      cairo_save(cr);
      cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
      cairo_pattern_set_filter(c->grid, approximate ? CAIRO_FILTER_NEAREST
                                                    : CAIRO_FILTER_BILINEAR);
      grid_pattern_paint(cr, c->grid, c->grid_period, w, h, px, py);
      cairo_pattern_set_filter(c->grid, CAIRO_FILTER_BILINEAR);
      cairo_restore(cr);
    } else {
      scene_set_bg_color(c, cr);
      cairo_paint(cr);
    }
    return;
  }
  if (approximate) {
    if (c->current && !c->current->coarse) {
      cancel_build(c);
      View *small = coarsen(c, c->current);
      if (small) {
        if (view_complete(c->current))
          free_view(c, &c->preview);
        free_view(c, &c->current);
        c->current = small;
      } else {
        free_view(c, &c->current);
      }
    }
    View *v = c->current;
    gboolean resize = v && (v->requested_scale != scale / 4 ||
                            abs(v->width - (int)ceil(w * v->scale)) > 2 ||
                            abs(v->height - (int)ceil(h * v->scale)) > 2);
    if (v && (zoom / v->zoom < .8 || zoom / v->zoom > 1.25 || resize)) {
      cancel_build(c);
      if (view_complete(v) || !c->preview) {
        free_view(c, &c->preview);
        c->preview = v;
        c->current = NULL;
      } else
        free_view(c, &c->current);
    }
    if (!c->current)
      c->current = new_view(c, zoom, px, py, w, h, scale / 4, 0, 0, TRUE);
    v = c->current;
    if (v) {
      double wx = (w / 2. - px) / zoom, wy = (h / 2. - py) / zoom;
      double want_x = v->left + v->width / (2 * v->scale) - wx * v->zoom,
             want_y = v->top + v->height / (2 * v->scale) - wy * v->zoom;
      double dx = round((want_x - v->px) * v->scale),
             dy = round((want_y - v->py) * v->scale);
      /* Clamp huge camera jumps before converting to integer coordinates. */
      shift_view(c, v, CLAMP(dx, -v->width, v->width),
                 CLAMP(dy, -v->height, v->height));
      if (fabs(dx) > v->width || fabs(dy) > v->height) {
        v->px = want_x;
        v->py = want_y;
      }
    }
  } else if (!same_view(c->current, zoom, px, py, w, h, settled_scale, left,
                        top)) {
    cancel_build(c);
    if (c->current) {
      View *small = c->current->coarse ? c->current : coarsen(c, c->current);
      if (small) {
        free_view(c, &c->preview);
        c->preview = small;
        if (c->current == small)
          c->current = NULL;
      }
      free_view(c, &c->current);
    }
    c->current =
        new_view(c, zoom, px, py, w, h, settled_scale, left, top, FALSE);
  }
  /* Background only where neither image is valid, avoiding a full extra pass.
   */
  cairo_save(cr);
  exclude_view(cr, c->current, zoom, px, py, w, h);
  exclude_view(cr, c->preview, zoom, px, py, w, h);
  scene_set_bg_color(c, cr);
  cairo_paint(cr);
  cairo_restore(cr);
  cairo_save(cr);
  exclude_view(cr, c->current, zoom, px, py, w, h);
  paint_view(cr, c->preview, zoom, px, py, TRUE);
  cairo_restore(cr);
  paint_view(cr, c->current, zoom, px, py, TRUE);
}
static gboolean begin_patch(SceneCache *c, Doc *d) {
  View *v = c->current;
  cairo_rectangle_int_t bounds = view_bounds(v);
  cairo_region_t *missing = cairo_region_create_rectangle(&bounds);
  cairo_region_subtract(missing, v->valid);
  if (cairo_region_is_empty(missing)) {
    cairo_region_destroy(missing);
    return FALSE;
  }
  cairo_rectangle_int_t r;
  cairo_region_get_rectangle(missing, 0, &r);
  cairo_region_destroy(missing);
  r.width = MIN(r.width, TILE);
  r.height = MIN(r.height, TILE);
  cairo_surface_t *image =
      cache_image(c, r.width + 2 * GUTTER, r.height + 2 * GUTTER);
  if (!image)
    return FALSE;
  c->building = image;
  c->build_rect = r;
  c->build_index = 0;
  cairo_t *cr = c->build_cr = cairo_create(image);
  render_background(cr, scene_bg_hex(c));
  scene_set_bg_color(c, cr);
  cairo_paint(cr);
  if (c->raster_grid) {
    grid_prepare(c, v->zoom, v->scale);
    cairo_save(cr);
    cairo_scale(cr, v->scale, v->scale);
    grid_pattern_paint(cr, c->grid, c->grid_period,
                       ceil((r.width + 2 * GUTTER) / v->scale),
                       ceil((r.height + 2 * GUTTER) / v->scale),
                       v->px - v->left + (GUTTER - r.x) / v->scale,
                       v->py - v->top + (GUTTER - r.y) / v->scale);
    cairo_restore(cr);
  }
  cairo_translate(cr, GUTTER - r.x + (v->px - v->left) * v->scale,
                  GUTTER - r.y + (v->py - v->top) * v->scale);
  cairo_scale(cr, v->zoom * v->scale, v->zoom * v->scale);
  double x, y, right, bottom;
  cairo_clip_extents(cr, &x, &y, &right, &bottom);
  c->build_shapes = scene_cache_query(c, d, x, y, right - x, bottom - y);
  return TRUE;
}
gboolean scene_cache_step(SceneCache *c, Doc *d, gint64 deadline,
                          gboolean *changed) {
  *changed = FALSE;
  if (c)
    c->damaged = FALSE;
  if (!c || c->doc != d || !c->current)
    return FALSE;
  sync_scene(c, d);
  if (!c->current)
    return FALSE;
  render_layout_cache_begin();
  gboolean pending = TRUE;
  while (g_get_monotonic_time() < deadline) {
    if (!c->building && !begin_patch(c, d)) {
      pending = FALSE;
      break;
    }
    while (c->build_index < c->build_shapes->len &&
           g_get_monotonic_time() < deadline) {
      Shape *s = g_ptr_array_index(c->build_shapes, c->build_index++);
      if (!g_hash_table_contains(c->hidden, s->id))
        scene_cache_draw_shape(c, c->build_cr, d, s);
    }
    if (c->build_index == c->build_shapes->len) {
      cairo_destroy(c->build_cr);
      g_ptr_array_unref(c->build_shapes);
      View *v = c->current;
      cairo_rectangle_int_t r = c->build_rect;
      cairo_t *cr = cairo_create(v->image);
      cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
      cairo_rectangle(cr, r.x, r.y, r.width, r.height);
      cairo_clip(cr);
      cairo_set_source_surface(cr, c->building, r.x - GUTTER, r.y - GUTTER);
      cairo_paint(cr);
      cairo_destroy(cr);
      free_image(c, c->building);
      c->building = NULL;
      cairo_region_union_rectangle(v->valid, &r);
      cairo_rectangle_int_t bounds = view_bounds(v);
      cairo_region_intersect_rectangle(v->valid, &bounds);
      if (!c->damaged)
        c->damage = r;
      else {
        int right = MAX(c->damage.x + c->damage.width, r.x + r.width),
            bottom = MAX(c->damage.y + c->damage.height, r.y + r.height);
        c->damage.x = MIN(c->damage.x, r.x);
        c->damage.y = MIN(c->damage.y, r.y);
        c->damage.width = right - c->damage.x;
        c->damage.height = bottom - c->damage.y;
      }
      c->damaged = TRUE;
      *changed = TRUE;
    }
  }
  if (c->current && view_complete(c->current)) {
    free_view(c, &c->preview);
    pending = FALSE;
  }
  render_layout_cache_end();
  return pending;
}
gboolean scene_cache_warm(SceneCache *c, Doc *d) {
  gboolean changed;
  return scene_cache_step(c, d, g_get_monotonic_time() + 4000, &changed);
}
gboolean scene_cache_pending(SceneCache *c) {
  return c && c->current && (c->building || !view_complete(c->current));
}
gboolean scene_cache_damage(SceneCache *c, double zoom, double px, double py,
                            int width, int height, GdkRectangle *damage) {
  View *v = c ? c->current : NULL;
  /* Moving/coarse views can be resampled or shifted by the next draw. Only
   * narrow damage when these are native pixels at the exact displayed camera. */
  if (!v || !c->damaged || v->coarse || v->zoom != zoom ||
      v->px != px || v->py != py)
    return FALSE;
  double left = v->left + c->damage.x / v->scale,
         top = v->top + c->damage.y / v->scale;
  int x = CLAMP(floor(left) - 1, 0, width),
      y = CLAMP(floor(top) - 1, 0, height),
      right = CLAMP(ceil(left + c->damage.width / v->scale) + 1, 0, width),
      bottom = CLAMP(ceil(top + c->damage.height / v->scale) + 1, 0, height);
  *damage = (GdkRectangle){x, y, right - x, bottom - y};
  return right > x && bottom > y;
}
gsize scene_cache_bytes(SceneCache *c) {
  if (!c)
    return 0;
  gsize grid = 0;
  if (c->grid) {
    cairo_surface_t *image;
    cairo_pattern_get_surface(c->grid, &image);
    grid = image_bytes(image);
  }
  return c->bytes + c->drag_bytes + grid;
}
static void grid_prepare(SceneCache *c, double zoom, double scale) {
  if (!c->grid || c->grid_zoom != zoom || c->grid_scale != scale) {
    if (c->grid)
      cairo_pattern_destroy(c->grid);
    c->grid = c->light_theme
                  ? grid_pattern_new_tinted(zoom, scale, &c->grid_period, .36,
                                            .42, .45, .20)
                  : grid_pattern_new_tinted(zoom, scale, &c->grid_period, .52,
                                            .60, .70, .16);
    /* Empty viewports need only one opaque fill, rather than a background
     * fill followed by a full-window transparent grid composition. */
    cairo_surface_t *tile;
    cairo_pattern_get_surface(c->grid, &tile);
    cairo_t *cr = cairo_create(tile);
    cairo_set_operator(cr, CAIRO_OPERATOR_DEST_OVER);
    scene_set_bg_color(c, cr);
    cairo_paint(cr);
    cairo_destroy(cr);
    c->grid_zoom = zoom;
    c->grid_scale = scale;
  }
}
void scene_cache_set_light(SceneCache *c, gboolean light) {
  gboolean next = !!light;
  if (!c || c->light_theme == next)
    return;
  c->light_theme = next;
  if (c->grid) {
    cairo_pattern_destroy(c->grid);
    c->grid = NULL;
  }
  clear_views(c);
  scene_cache_end_drag(c);
}
void scene_cache_grid(SceneCache *c, cairo_t *cr, int w, int h, double zoom,
                      double px, double py) {
  double sx, sy;
  cairo_surface_get_device_scale(cairo_get_target(cr), &sx, &sy);
  grid_prepare(c, zoom, MAX(sx, sy));
  grid_pattern_paint(cr, c->grid, c->grid_period, w, h, px, py);
}

void scene_cache_end_drag(SceneCache *c) {
  if (!c)
    return;
  if (c->drag_image)
    cairo_surface_destroy(c->drag_image);
  if (c->drag_members)
    g_hash_table_unref(c->drag_members);
  c->drag_image = NULL;
  c->drag_members = NULL;
  c->drag_token = NULL;
  c->drag_bytes = 0;
}
gsize scene_cache_drag_bytes(SceneCache *c) { return c ? c->drag_bytes : 0; }
static void selected_shapes(SceneCache *c, cairo_t *cr, Doc *view, double dx,
                            double dy) {
  double x, y, right, bottom;
  cairo_clip_extents(cr, &x, &y, &right, &bottom);
  if (right <= x || bottom <= y)
    return;
  GPtrArray *visible =
      scene_cache_query(c, c->doc, x - dx, y - dy, right - x, bottom - y);
  for (guint i = 0; i < visible->len; i++) {
    Shape *original = g_ptr_array_index(visible, i);
    Shape *moving = g_hash_table_lookup(c->drag_members, original->id);
    if (moving)
      scene_cache_draw_shape(c, cr, view, moving);
  }
  g_ptr_array_unref(visible);
}
/* Called with the live world transform. Cache only the immutable appearance of
 * a translated selection, never a recording surface with separate text paths.
 */
gboolean scene_cache_drag(SceneCache *c, cairo_t *cr, Doc *view,
                          GPtrArray *shapes, double zoom, double dx,
                          double dy) {
  if (!c || !c->doc || !shapes->len)
    return FALSE;
  double sx, sy;
  cairo_surface_get_device_scale(cairo_get_target(cr), &sx, &sy);
  double scale = MAX(sx, sy);
  if (c->drag_token != shapes || c->drag_zoom != zoom ||
      c->drag_scale != scale || c->drag_revision != view->rev ||
      c->drag_generation != view->generation) {
    scene_cache_end_drag(c);
    c->drag_token = shapes;
    c->drag_zoom = zoom;
    c->drag_scale = scale;
    c->drag_revision = view->rev;
    c->drag_generation = view->generation;
    c->drag_dx = dx;
    c->drag_dy = dy;
    c->drag_members = g_hash_table_new(g_str_hash, g_str_equal);
    for (guint i = 0; i < shapes->len; i++) {
      Shape *shape = g_ptr_array_index(shapes, i);
      g_hash_table_insert(c->drag_members, shape->id, shape);
    }
    double x = G_MAXDOUBLE, y = G_MAXDOUBLE, right = -G_MAXDOUBLE,
           bottom = -G_MAXDOUBLE;
    for (guint i = 0; i < shapes->len; i++) {
      Shape *shape = g_ptr_array_index(shapes, i);
      Entry *e = g_hash_table_lookup(c->entries, shape->id);
      double bx, by, bw, bh;
      if (e) {
        bx = e->x + dx;
        by = e->y + dy;
        bw = e->w;
        bh = e->h;
      } else {
        shape_bounds(view, shape, &bx, &by, &bw, &bh);
        double margin = shape->width + 12;
        bx -= margin;
        by -= margin;
        bw += margin * 2;
        bh += margin * 2;
      }
      x = MIN(x, bx);
      y = MIN(y, by);
      right = MAX(right, bx + bw);
      bottom = MAX(bottom, by + bh);
    }
    cairo_matrix_t matrix;
    cairo_get_matrix(cr, &matrix);
    if (fabs(matrix.xx - zoom) < 1e-9 && fabs(matrix.yy - zoom) < 1e-9 &&
        fabs(matrix.xy) < 1e-9 && fabs(matrix.yx) < 1e-9 && scale > 0) {
      cairo_user_to_device(cr, &x, &y);
      cairo_user_to_device(cr, &right, &bottom);
      double left = floor(x * scale) - GUTTER, top = floor(y * scale) - GUTTER;
      double pw = ceil(right * scale) + GUTTER - left,
             ph = ceil(bottom * scale) + GUTTER - top;
      double visible = c->bytes + TILE_BYTES;
      if (isfinite(pw) && isfinite(ph) && pw > 0 && ph > 0 &&
          pw * ph * 4 + visible <= RASTER_LIMIT &&
          make_room(c, (gsize)(pw * ph * 4))) {
        cairo_surface_t *image = new_image((int)pw, (int)ph);
        if (image) {
          cairo_t *paint = cairo_create(image);
          cairo_matrix_t pixels;
          cairo_matrix_init(&pixels, scale * matrix.xx, scale * matrix.yx,
                            scale * matrix.xy, scale * matrix.yy,
                            scale * matrix.x0 - left, scale * matrix.y0 - top);
          cairo_set_matrix(paint, &pixels);
          render_layout_cache_begin();
          selected_shapes(c, paint, view, dx, dy);
          render_layout_cache_end();
          cairo_destroy(paint);
          c->drag_image = image;
          c->drag_bytes = image_bytes(image);
          c->drag_x = left / scale;
          c->drag_y = top / scale;
          cairo_device_to_user(cr, &c->drag_x, &c->drag_y);
        }
      }
    }
  }
  if (c->drag_image) {
    cairo_save(cr);
    cairo_translate(cr, c->drag_x + dx - c->drag_dx,
                    c->drag_y + dy - c->drag_dy);
    cairo_scale(cr, 1 / (zoom * scale), 1 / (zoom * scale));
    cairo_set_source_surface(cr, c->drag_image, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
    cairo_paint(cr);
    cairo_restore(cr);
  } else {
    render_layout_cache_begin();
    selected_shapes(c, cr, view, dx, dy);
    render_layout_cache_end();
  }
  return TRUE;
}
