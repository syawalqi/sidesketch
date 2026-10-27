#include "ld.h"
#include <string.h>

/* Runtime-only geometry and bounded raster tiles. Shapes and text are painted
 * together at their destination transform, without recording-surface replay. */
#define TILE 512
#define GUTTER 2
#define RASTER_LIMIT                                                           \
  (127u * 1024 * 1024) /* Reserve 1 MiB for the grid pattern. */
typedef struct {
  int x, y;
  guint64 used;
  cairo_surface_t *image;
} Tile;
typedef struct {
  char *id;
  Shape *shape, *from, *to;
  guint64 rev, from_rev, to_rev, seen;
  guint order;
  double x, y, w, h;
} Entry;
struct SceneCache {
  Doc *doc;
  char *document;
  guint64 revision, generation, serial;
  GPtrArray *array, *ordered, *large;
  GHashTable *entries, *cells, *hidden;
  guint count;
  GHashTable *tiles;
  gsize bytes;
  guint64 clock;
  double zoom, scale, phase_x, phase_y;
  double view_x, view_y;
  int view_w, view_h;
  gboolean warming, raster_grid;
  cairo_pattern_t *grid;
  double grid_zoom, grid_scale, grid_period;
  cairo_surface_t *drag_image;
  GPtrArray *drag_token;
  GHashTable *drag_members;
  gsize drag_bytes;
  guint64 drag_revision, drag_generation;
  double drag_zoom, drag_scale, drag_x, drag_y, drag_dx, drag_dy;
};
static void tile_free(Tile *t) {
  cairo_surface_destroy(t->image);
  g_free(t);
}
static void clear_tiles(SceneCache *c) {
  g_hash_table_remove_all(c->tiles);
  c->bytes = 0;
  c->warming = FALSE;
}
static void invalidate(SceneCache *c, Entry *e) {
  if (!c->zoom || !g_hash_table_size(c->tiles))
    return;
  GHashTableIter it;
  gpointer value;
  g_hash_table_iter_init(&it, c->tiles);
  while (g_hash_table_iter_next(&it, NULL, &value)) {
    Tile *t = value;
    double unit = c->zoom * c->scale;
    double x = (t->x * (double)TILE - GUTTER - c->phase_x) / unit,
           y = (t->y * (double)TILE - GUTTER - c->phase_y) / unit,
           size = (TILE + 2 * GUTTER) / unit;
    if (e->x + e->w >= x && e->x <= x + size && e->y + e->h >= y &&
        e->y <= y + size) {
      c->bytes -= (gsize)cairo_image_surface_get_stride(t->image) *
                  cairo_image_surface_get_height(t->image);
      g_hash_table_iter_remove(&it);
    }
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
  c->tiles = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free,
                                   (GDestroyNotify)tile_free);
  return c;
}
void scene_cache_free(SceneCache *c) {
  if (!c)
    return;
  scene_cache_end_drag(c);
  g_ptr_array_unref(c->ordered);
  g_ptr_array_unref(c->large);
  g_hash_table_unref(c->entries);
  g_hash_table_unref(c->cells);
  g_hash_table_unref(c->hidden);
  g_hash_table_unref(c->tiles);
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
  gboolean reset = c->doc != d || g_strcmp0(c->document, d->id) ||
                   c->generation != d->generation;
  if (!reset && c->array == d->shapes && c->count == d->shapes->len &&
      c->revision == d->rev)
    return;
  if (reset) {
    clear_tiles(c);
    scene_cache_end_drag(c);
    g_hash_table_remove_all(c->entries);
    g_free(c->document);
    c->document = g_strdup(d->id);
  }
  c->doc = d;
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
    if (!e) {
      e = g_new0(Entry, 1);
      e->id = g_strdup(s->id);
      g_hash_table_insert(c->entries, e->id, e);
    }
    gboolean changed = e->shape != s || e->rev != s->rev || e->from != from ||
                       e->to != to || e->from_rev != (from ? from->rev : 0) ||
                       e->to_rev != (to ? to->rev : 0);
    if (changed)
      invalidate(c, e);
    if (changed) {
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
  for (guint i = 0; i < c->ordered->len; i++) {
    Entry *e = g_ptr_array_index(c->ordered, i);
    if (g_hash_table_contains(c->hidden, e->id) !=
        (hidden && g_hash_table_contains(hidden, e->id)))
      invalidate(c, e);
  }
  g_hash_table_remove_all(c->hidden);
  if (hidden) {
    GHashTableIter it;
    gpointer id;
    g_hash_table_iter_init(&it, hidden);
    while (g_hash_table_iter_next(&it, &id, NULL))
      g_hash_table_add(c->hidden, g_strdup(id));
  }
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
      draw_shape(cr, d, shape);
  }
  g_ptr_array_unref(visible);
}
void scene_cache_draw(SceneCache *c, cairo_t *cr, Doc *d, GHashTable *hidden) {
  prepare(c, d, hidden);
  render_layout_cache_begin();
  direct_shapes(c, cr, d);
  render_layout_cache_end();
}

static gboolean make_room(SceneCache *c, gsize bytes) {
  if (bytes > RASTER_LIMIT - c->drag_bytes)
    return FALSE;
  while (c->bytes + c->drag_bytes + bytes > RASTER_LIMIT) {
    GHashTableIter it;
    gpointer value, oldest_key = NULL, owned;
    Tile *oldest = NULL;
    g_hash_table_iter_init(&it, c->tiles);
    while (g_hash_table_iter_next(&it, &owned, &value)) {
      Tile *candidate = value;
      if (!oldest || candidate->used < oldest->used) {
        oldest = candidate;
        oldest_key = owned;
      }
    }
    if (!oldest)
      return FALSE;
    c->bytes -= (gsize)cairo_image_surface_get_stride(oldest->image) *
                cairo_image_surface_get_height(oldest->image);
    g_hash_table_remove(c->tiles, oldest_key);
  }
  return TRUE;
}
static void grid_prepare(SceneCache *c, double zoom, double scale);
static Tile *get_tile(SceneCache *c, Doc *d, int x, int y) {
  gint64 key = cell_key(x, y);
  Tile *t = g_hash_table_lookup(c->tiles, &key);
  if (t) {
    t->used = ++c->clock;
    return t;
  }
  const gsize bytes = (TILE + 2 * GUTTER) * (TILE + 2 * GUTTER) * 4;
  if (!make_room(c, bytes))
    return NULL;
  t = g_new0(Tile, 1);
  t->x = x;
  t->y = y;
  t->used = ++c->clock;
  t->image = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, TILE + 2 * GUTTER,
                                        TILE + 2 * GUTTER);
  if (cairo_surface_status(t->image) != CAIRO_STATUS_SUCCESS) {
    tile_free(t);
    return NULL;
  }
  cairo_t *cr = cairo_create(t->image);
  cairo_set_source_rgb(cr, 25 / 255., 30 / 255., 38 / 255.);
  cairo_paint(cr);
  if (c->raster_grid) {
    grid_prepare(c, c->zoom, c->scale);
    cairo_save(cr);
    cairo_scale(cr, c->scale, c->scale);
    grid_pattern_paint(cr, c->grid, c->grid_period,
                       (int)ceil((TILE + 2 * GUTTER) / c->scale),
                       (int)ceil((TILE + 2 * GUTTER) / c->scale),
                       (GUTTER - x * (double)TILE + c->phase_x) / c->scale,
                       (GUTTER - y * (double)TILE + c->phase_y) / c->scale);
    cairo_restore(cr);
  }
  cairo_translate(cr, GUTTER - x * (double)TILE + c->phase_x,
                  GUTTER - y * (double)TILE + c->phase_y);
  cairo_scale(cr, c->zoom * c->scale, c->zoom * c->scale);
  direct_shapes(c, cr, d);
  cairo_destroy(cr);
  gint64 *owned = g_new(gint64, 1);
  *owned = key;
  g_hash_table_insert(c->tiles, owned, t);
  c->bytes += bytes;
  return t;
}
static void paint_tile(SceneCache *c, cairo_t *cr, Tile *t, double zoom,
                       double px, double py) {
  double ratio = zoom / c->zoom, unit = ratio / c->scale;
  double x = px + (t->x * (double)TILE - c->phase_x) * unit,
         y = py + (t->y * (double)TILE - c->phase_y) * unit;
  cairo_save(cr);
  cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
  cairo_rectangle(cr, x, y, TILE * unit, TILE * unit);
  cairo_clip(cr);
  cairo_translate(cr, x - GUTTER * unit, y - GUTTER * unit);
  cairo_scale(cr, unit, unit);
  cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
  cairo_set_source_surface(cr, t->image, 0, 0);
  cairo_pattern_set_filter(cairo_get_source(cr), ratio == 1
                                                     ? CAIRO_FILTER_BILINEAR
                                                     : CAIRO_FILTER_FAST);
  cairo_paint(cr);
  cairo_restore(cr);
}
static void uncached_region(SceneCache *c, cairo_t *cr, Doc *d, double zoom,
                            double px, double py, int w, int h, gboolean grid) {
  double x, y, right, bottom;
  cairo_clip_extents(cr, &x, &y, &right, &bottom);
  if (right <= x || bottom <= y)
    return;
  cairo_set_source_rgb(cr, 25 / 255., 30 / 255., 38 / 255.);
  cairo_paint(cr);
  if (grid)
    scene_cache_grid(c, cr, w, h, zoom, px, py);
  cairo_translate(cr, px, py);
  cairo_scale(cr, zoom, zoom);
  direct_shapes(c, cr, d);
}
/* Screen coordinates; the caller keeps selection/presence/drag overlays live.
 */
static void paint_tiles(SceneCache *c, cairo_t *cr, Doc *d, GHashTable *hidden,
                        double zoom, double px, double py, int w, int h,
                        gboolean approximate, gboolean grid) {
  if (c->raster_grid != grid) {
    clear_tiles(c);
    c->raster_grid = grid;
  }
  double sx, sy;
  cairo_surface_get_device_scale(cairo_get_target(cr), &sx, &sy);
  double scale = MAX(sx, sy);
  if (!isfinite(scale) || scale <= 0)
    scale = 1;
  c->view_x = px;
  c->view_y = py;
  c->view_w = w;
  c->view_h = h;
  if (approximate && c->zoom && c->scale == scale &&
      g_hash_table_size(c->tiles) && c->zoom != zoom) {
    double unit = zoom / c->zoom / c->scale;
    int x0 = floor((-px / unit + c->phase_x) / TILE),
        y0 = floor((-py / unit + c->phase_y) / TILE),
        x1 = floor(((w - px) / unit + c->phase_x) / TILE),
        y1 = floor(((h - py) / unit + c->phase_y) / TILE);
    if ((gint64)(x1 - x0 + 1) * (y1 - y0 + 1) <= 256) {
      /* Query only genuinely missing cells. Cairo's even-odd clip extents can
       * still cover the whole canvas when all its pixels cancel out; relying
       * on those extents would lay out every label on otherwise cached frames.
       */
      for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) {
          gint64 key = cell_key(x, y);
          if (g_hash_table_contains(c->tiles, &key))
            continue;
          cairo_save(cr);
          cairo_rectangle(cr, 0, 0, w, h);
          cairo_clip(cr);
          cairo_antialias_t antialias = cairo_get_antialias(cr);
          cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
          cairo_rectangle(cr, px + (x * (double)TILE - c->phase_x) * unit,
                          py + (y * (double)TILE - c->phase_y) * unit,
                          TILE * unit, TILE * unit);
          cairo_clip(cr);
          cairo_set_antialias(cr, antialias);
          uncached_region(c, cr, d, zoom, px, py, w, h, grid);
          cairo_restore(cr);
        }
    } else {
      /* A very large zoom jump must not iterate an unbounded tile range. */
      cairo_save(cr);
      cairo_rectangle(cr, 0, 0, w, h);
      GHashTableIter it;
      gpointer value;
      g_hash_table_iter_init(&it, c->tiles);
      while (g_hash_table_iter_next(&it, NULL, &value)) {
        Tile *t = value;
        cairo_rectangle(cr, px + (t->x * (double)TILE - c->phase_x) * unit,
                        py + (t->y * (double)TILE - c->phase_y) * unit,
                        TILE * unit, TILE * unit);
      }
      cairo_antialias_t antialias = cairo_get_antialias(cr);
      cairo_fill_rule_t fill_rule = cairo_get_fill_rule(cr);
      cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
      cairo_set_fill_rule(cr, CAIRO_FILL_RULE_EVEN_ODD);
      cairo_clip(cr);
      cairo_set_antialias(cr, antialias);
      cairo_set_fill_rule(cr, fill_rule);
      uncached_region(c, cr, d, zoom, px, py, w, h, grid);
      cairo_restore(cr);
    }
    GHashTableIter it;
    gpointer value;
    g_hash_table_iter_init(&it, c->tiles);
    while (g_hash_table_iter_next(&it, NULL, &value))
      paint_tile(c, cr, value, zoom, px, py);
    c->warming = FALSE;
    return;
  }
  double phase_x = px * scale - floor(px * scale),
         phase_y = py * scale - floor(py * scale);
  if (c->zoom != zoom || c->scale != scale ||
      (!approximate && (fabs(c->phase_x - phase_x) > 1e-6 ||
                        fabs(c->phase_y - phase_y) > 1e-6))) {
    clear_tiles(c);
    c->zoom = zoom;
    c->scale = scale;
    c->phase_x = phase_x;
    c->phase_y = phase_y;
  }
  int x0 = floor((-px * scale + c->phase_x) / TILE),
      y0 = floor((-py * scale + c->phase_y) / TILE),
      x1 = floor(((w - px) * scale + c->phase_x) / TILE),
      y1 = floor(((h - py) * scale + c->phase_y) / TILE);
  for (int y = y0; y <= y1; y++)
    for (int x = x0; x <= x1; x++) {
      Tile *t = get_tile(c, d, x, y);
      if (t)
        paint_tile(c, cr, t, zoom, px, py);
      else {
        /* Allocation failure retains a correct vector fallback. */
        cairo_save(cr);
        cairo_rectangle(cr, px + (x * (double)TILE - c->phase_x) / scale,
                        py + (y * (double)TILE - c->phase_y) / scale,
                        TILE / scale, TILE / scale);
        cairo_clip(cr);
        if (grid)
          scene_cache_grid(c, cr, w, h, zoom, px, py);
        cairo_translate(cr, px, py);
        cairo_scale(cr, zoom, zoom);
        direct_shapes(c, cr, d);
        cairo_restore(cr);
      }
    }
  c->warming = TRUE;
}
void scene_cache_paint(SceneCache *c, cairo_t *cr, Doc *d, GHashTable *hidden,
                       double zoom, double px, double py, int w, int h,
                       gboolean approximate, gboolean grid) {
  prepare(c, d, hidden);
  render_layout_cache_begin();
  paint_tiles(c, cr, d, hidden, zoom, px, py, w, h, approximate, grid);
  render_layout_cache_end();
}
static gboolean warm_tiles(SceneCache *c, Doc *d) {
  if (!c || !c->warming || c->doc != d || c->revision != d->rev ||
      c->generation != d->generation)
    return FALSE;
  int x0 = floor((-c->view_x * c->scale + c->phase_x) / TILE) - 1,
      y0 = floor((-c->view_y * c->scale + c->phase_y) / TILE) - 1,
      x1 = floor(((c->view_w - c->view_x) * c->scale + c->phase_x) / TILE) + 1,
      y1 = floor(((c->view_h - c->view_y) * c->scale + c->phase_y) / TILE) + 1;
  /* Do not churn when the requested ring is larger than the cache budget. */
  if ((guint64)(x1 - x0 + 1) * (y1 - y0 + 1) * (TILE + 2 * GUTTER) *
          (TILE + 2 * GUTTER) * 4 >
      RASTER_LIMIT - c->drag_bytes)
    return c->warming = FALSE;
  gint64 end = g_get_monotonic_time() + 8000;
  for (int y = y0; y <= y1; y++)
    for (int x = x0; x <= x1; x++) {
      gint64 key = cell_key(x, y);
      if (!g_hash_table_contains(c->tiles, &key)) {
        if (!get_tile(c, d, x, y))
          return c->warming = FALSE;
        if (g_get_monotonic_time() >= end)
          return TRUE;
      }
    }
  c->warming = FALSE;
  return FALSE;
}
gboolean scene_cache_warm(SceneCache *c, Doc *d) {
  render_layout_cache_begin();
  gboolean more = warm_tiles(c, d);
  render_layout_cache_end();
  return more;
}
gsize scene_cache_bytes(SceneCache *c) {
  if (!c)
    return 0;
  gsize bytes = c->bytes + c->drag_bytes;
  if (c->grid) {
    cairo_surface_t *image;
    cairo_pattern_get_surface(c->grid, &image);
    bytes += (gsize)cairo_image_surface_get_stride(image) *
             cairo_image_surface_get_height(image);
  }
  return bytes;
}
static void grid_prepare(SceneCache *c, double zoom, double scale) {
  if (!c->grid || c->grid_zoom != zoom || c->grid_scale != scale) {
    if (c->grid)
      cairo_pattern_destroy(c->grid);
    c->grid = grid_pattern_new(zoom, scale, &c->grid_period);
    c->grid_zoom = zoom;
    c->grid_scale = scale;
  }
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
      draw_shape(cr, view, moving);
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
      double visible = (ceil(c->view_w * scale / TILE) + 1) *
                       (ceil(c->view_h * scale / TILE) + 1) *
                       (TILE + 2 * GUTTER) * (TILE + 2 * GUTTER) * 4;
      if (isfinite(pw) && isfinite(ph) && pw > 0 && ph > 0 &&
          pw * ph * 4 + visible <= RASTER_LIMIT &&
          make_room(c, (gsize)(pw * ph * 4))) {
        cairo_surface_t *image =
            cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)pw, (int)ph);
        if (cairo_surface_status(image) == CAIRO_STATUS_SUCCESS) {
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
          c->drag_bytes = (gsize)cairo_image_surface_get_stride(image) *
                          cairo_image_surface_get_height(image);
          c->drag_x = left / scale;
          c->drag_y = top / scale;
          cairo_device_to_user(cr, &c->drag_x, &c->drag_y);
        } else
          cairo_surface_destroy(image);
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
