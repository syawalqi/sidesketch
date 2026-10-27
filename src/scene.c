#include "ld.h"
#include <string.h>

/* Runtime-only geometry/indexes and vector command batches. No cached pixels,
 * document ownership, or viewport-dependent text metrics. */
typedef struct {
  char *id;
  Shape *shape, *from, *to;
  guint64 rev, from_rev, to_rev, stamp, seen;
  guint order;
  double x, y, w, h;
} Entry;
typedef struct {
  GPtrArray *members;
  GArray *stamps;
  cairo_surface_t *record;
  gboolean reused;
  double x, y, w, h;
} Chunk;
struct SceneCache {
  Doc *doc;
  char *document;
  guint64 revision, generation, serial;
  GPtrArray *array, *ordered, *chunks, *large;
  GHashTable *entries, *cells, *hidden;
  guint count;
};
static void entry_free(Entry *e) {
  g_free(e->id);
  g_free(e);
}
static void chunk_free(Chunk *c) {
  if (c->record)
    cairo_surface_destroy(c->record);
  g_ptr_array_unref(c->members);
  g_array_unref(c->stamps);
  g_free(c);
}
SceneCache *scene_cache_new(void) {
  SceneCache *c = g_new0(SceneCache, 1);
  c->entries = g_hash_table_new_full(g_str_hash, g_str_equal, NULL,
                                     (GDestroyNotify)entry_free);
  c->cells = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free,
                                   (GDestroyNotify)g_ptr_array_unref);
  c->hidden = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  c->ordered = g_ptr_array_new();
  c->chunks = g_ptr_array_new_with_free_func((GDestroyNotify)chunk_free);
  c->large = g_ptr_array_new();
  return c;
}
void scene_cache_free(SceneCache *c) {
  if (!c)
    return;
  g_ptr_array_unref(c->chunks);
  g_ptr_array_unref(c->ordered);
  g_ptr_array_unref(c->large);
  g_hash_table_unref(c->entries);
  g_hash_table_unref(c->cells);
  g_hash_table_unref(c->hidden);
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
static void chunk_bounds(Chunk *chunk) {
  double right = 0, bottom = 0;
  for (guint i = 0; i < chunk->members->len; i++) {
    Entry *e = g_ptr_array_index(chunk->members, i);
    if (!i) {
      chunk->x = e->x;
      chunk->y = e->y;
      right = e->x + e->w;
      bottom = e->y + e->h;
    } else {
      chunk->x = MIN(chunk->x, e->x);
      chunk->y = MIN(chunk->y, e->y);
      right = MAX(right, e->x + e->w);
      bottom = MAX(bottom, e->y + e->h);
    }
  }
  chunk->w = right - chunk->x;
  chunk->h = bottom - chunk->y;
}
static void sync_scene(SceneCache *c, Doc *d) {
  gboolean reset = c->doc != d || g_strcmp0(c->document, d->id) ||
                   c->generation != d->generation;
  if (!reset && c->array == d->shapes && c->count == d->shapes->len &&
      c->revision == d->rev)
    return;
  if (reset) {
    g_ptr_array_set_size(c->chunks, 0);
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
    if (e->shape != s || e->rev != s->rev || e->from != from || e->to != to ||
        e->from_rev != (from ? from->rev : 0) ||
        e->to_rev != (to ? to->rev : 0)) {
      shape_bounds(d, s, &e->x, &e->y, &e->w, &e->h);
      double margin = s->width + 12;
      e->x -= margin;
      e->y -= margin;
      e->w += 2 * margin;
      e->h += 2 * margin;
      e->stamp = c->serial;
    }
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
  /* Preserve unaffected runs across insertion/deletion instead of shifting all
   * subsequent 256-object batch boundaries. Entries outlive old chunk teardown.
   */
  GHashTable *starts = g_hash_table_new(g_str_hash, g_str_equal);
  for (guint i = 0; i < c->chunks->len; i++) {
    Chunk *chunk = g_ptr_array_index(c->chunks, i);
    chunk->reused = FALSE;
    g_hash_table_insert(
        starts, ((Entry *)g_ptr_array_index(chunk->members, 0))->id, chunk);
  }
  GPtrArray *next = g_ptr_array_new_with_free_func((GDestroyNotify)chunk_free);
  for (guint i = 0; i < c->ordered->len;) {
    Entry *first = g_ptr_array_index(c->ordered, i);
    Chunk *old = g_hash_table_lookup(starts, first->id);
    gboolean reuse = old && i + old->members->len <= c->ordered->len;
    for (guint j = 0; reuse && j < old->members->len; j++) {
      Entry *e = g_ptr_array_index(c->ordered, i + j);
      reuse = e == g_ptr_array_index(old->members, j) &&
              e->stamp == g_array_index(old->stamps, guint64, j);
    }
    if (reuse) {
      old->reused = TRUE;
      g_ptr_array_add(next, old);
      i += old->members->len;
      continue;
    }
    Chunk *chunk = g_new0(Chunk, 1);
    chunk->members = g_ptr_array_new();
    chunk->stamps = g_array_new(FALSE, FALSE, sizeof(guint64));
    do {
      Entry *e = g_ptr_array_index(c->ordered, i++);
      g_ptr_array_add(chunk->members, e);
      g_array_append_val(chunk->stamps, e->stamp);
    } while (i < c->ordered->len && chunk->members->len < 256 &&
             !g_hash_table_contains(
                 starts, ((Entry *)g_ptr_array_index(c->ordered, i))->id));
    chunk_bounds(chunk);
    g_ptr_array_add(next, chunk);
  }
  g_hash_table_unref(starts);
  for (guint i = 0; i < c->chunks->len; i++) {
    Chunk *chunk = g_ptr_array_index(c->chunks, i);
    if (!chunk->reused)
      chunk_free(chunk);
  }
  g_ptr_array_set_free_func(c->chunks, NULL);
  g_ptr_array_unref(c->chunks);
  c->chunks = next;
  GHashTableIter iter;
  gpointer value;
  g_hash_table_iter_init(&iter, c->entries);
  while (g_hash_table_iter_next(&iter, NULL, &value))
    if (((Entry *)value)->seen != c->serial)
      g_hash_table_iter_remove(&iter);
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
void scene_cache_draw(SceneCache *c, cairo_t *cr, Doc *d, GHashTable *hidden) {
  sync_scene(c, d);
  for (guint i = 0; i < c->chunks->len; i++) {
    Chunk *chunk = g_ptr_array_index(c->chunks, i);
    for (guint j = 0; j < chunk->members->len; j++) {
      Entry *e = g_ptr_array_index(chunk->members, j);
      if (g_hash_table_contains(c->hidden, e->id) !=
          (hidden && g_hash_table_contains(hidden, e->id))) {
        if (chunk->record)
          cairo_surface_destroy(chunk->record);
        chunk->record = NULL;
        break;
      }
    }
  }
  g_hash_table_remove_all(c->hidden);
  if (hidden) {
    GHashTableIter it;
    gpointer id;
    g_hash_table_iter_init(&it, hidden);
    while (g_hash_table_iter_next(&it, &id, NULL))
      g_hash_table_add(c->hidden, g_strdup(id));
  }
  double x, y, right, bottom;
  cairo_clip_extents(cr, &x, &y, &right, &bottom);
  for (guint i = 0; i < c->chunks->len; i++) {
    Chunk *chunk = g_ptr_array_index(c->chunks, i);
    if (!intersects(chunk->x, chunk->y, chunk->w, chunk->h, x, y, right - x,
                    bottom - y))
      continue;
    if (!chunk->record) {
      chunk->record =
          cairo_recording_surface_create(CAIRO_CONTENT_COLOR_ALPHA, NULL);
      cairo_t *record = cairo_create(chunk->record);
      render_background(record, "#191e26");
      for (guint j = 0; j < chunk->members->len; j++) {
        Entry *e = g_ptr_array_index(chunk->members, j);
        if (!g_hash_table_contains(c->hidden, e->id))
          draw_shape(record, d, e->shape);
      }
      cairo_destroy(record);
    }
    cairo_save(cr);
    cairo_set_source_surface(cr, chunk->record, 0, 0);
    cairo_paint(cr);
    cairo_restore(cr);
  }
}
