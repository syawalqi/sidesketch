#include "ld.h"
#include <string.h>

gboolean shape_is_frame(const Shape *s) {
  return s && !strcmp(s->type, "frame");
}
Shape *shape_screen(Doc *d, const Shape *s) {
  if (!s || !*s->screen)
    return NULL;
  Shape *frame = doc_find(d, s->screen);
  return frame                   ? frame
         : d && d->frame_context ? doc_find(d->frame_context, s->screen)
                                 : NULL;
}
Shape *frame_at(Doc *d, double x, double y) {
  for (gint i = d->shapes->len - 1; i >= 0; i--) {
    Shape *s = d->shapes->pdata[i];
    if (shape_is_frame(s) && x >= s->x && y >= s->y && x <= s->x + s->w &&
        y <= s->y + s->h)
      return s;
  }
  return NULL;
}
Doc doc_export_view(Doc *source, const char *id, GHashTable *selection) {
  Doc view = *source;
  view.runtime_owner = NULL;
  view.frame_context = source;
  view.shapes = g_ptr_array_new_with_free_func((GDestroyNotify)shape_free);
  gboolean frame = id && shape_is_frame(doc_find(source, id));
  for (guint i = 0; i < source->shapes->len; i++) {
    Shape *s = source->shapes->pdata[i];
    if (id && strcmp(s->id, id) && !(frame && !strcmp(s->screen, id)))
      continue;
    if (selection && !g_hash_table_contains(selection, s->id) &&
        !(*s->screen && g_hash_table_contains(selection, s->screen)))
      continue;
    Shape *copy = shape_clone(s);
    shape_detach_geometry(source, copy);
    shape_string_set(&copy->from, "");
    shape_string_set(&copy->to, "");
    g_ptr_array_add(view.shapes, copy);
  }
  return view;
}
gboolean frames_validate(Doc *d, GError **error) {
  GHashTable *ids = g_hash_table_new(g_str_hash, g_str_equal),
             *groups = g_hash_table_new(g_str_hash, g_str_equal);
  for (guint i = 0; i < d->shapes->len; i++) {
    Shape *s = d->shapes->pdata[i];
    g_hash_table_insert(ids, s->id, s);
  }
  gboolean ok = TRUE;
  guint starts = 0;
  for (guint i = 0; ok && i < d->shapes->len; i++) {
    Shape *s = d->shapes->pdata[i];
    if (shape_is_frame(s)) {
      if (*s->screen || *s->parent || *s->action || s->w < 1 || s->h < 1)
        ok = fail(error, "Frames cannot be nested, grouped, or interactive");
      starts += s->prototype_start;
    } else {
      if (s->prototype_start)
        ok = fail(error, "Only a frame can be a starting screen");
      if (*s->screen && !shape_is_frame(g_hash_table_lookup(ids, s->screen)))
        ok = fail(error, "Screen references a missing frame: %s", s->screen);
      if (*s->action && !*s->screen)
        ok = fail(error, "Interactive objects must belong to a screen");
      if (*s->target && !shape_is_frame(g_hash_table_lookup(ids, s->target)))
        ok = fail(error, "Interaction destination is not a frame: %s",
                  s->target);
      if (*s->parent) {
        const char *screen = g_hash_table_lookup(groups, s->parent);
        if (screen && strcmp(screen, s->screen))
          ok = fail(error, "A group cannot span multiple screens");
        g_hash_table_insert(groups, s->parent, s->screen);
      }
    }
  }
  if (ok && starts > 1)
    ok = fail(error, "Only one starting screen is allowed");
  g_hash_table_unref(ids);
  g_hash_table_unref(groups);
  return ok;
}
/* One flattening pass per document edit, never per displayed frame. Root
 * stacking follows document order; each screen is a contiguous stacking unit.
 */
void frames_order(Doc *d) {
  GHashTable *members = NULL;
  for (guint i = 0; i < d->shapes->len; i++) {
    Shape *s = d->shapes->pdata[i];
    if (!*s->screen)
      continue;
    if (!members)
      members = g_hash_table_new_full(g_str_hash, g_str_equal, NULL,
                                      (GDestroyNotify)g_ptr_array_unref);
    GPtrArray *list = g_hash_table_lookup(members, s->screen);
    if (!list) {
      list = g_ptr_array_new();
      g_hash_table_insert(members, s->screen, list);
    }
    g_ptr_array_add(list, s);
  }
  if (!members)
    return;
  GPtrArray *order = g_ptr_array_sized_new(d->shapes->len);
  for (guint i = 0; i < d->shapes->len; i++) {
    Shape *s = d->shapes->pdata[i];
    if (*s->screen)
      continue;
    g_ptr_array_add(order, s);
    GPtrArray *list = g_hash_table_lookup(members, s->id);
    for (guint k = 0; list && k < list->len; k++)
      g_ptr_array_add(order, list->pdata[k]);
  }
  g_assert(order->len == d->shapes->len);
  for (guint i = 0; i < order->len; i++) {
    Shape *s = order->pdata[i];
    if (d->shapes->pdata[i] != s && d->reordered)
      g_hash_table_add(d->reordered, g_strdup(s->id));
    d->shapes->pdata[i] = s;
  }
  d->indexed_count = 0;
  g_ptr_array_unref(order);
  g_hash_table_unref(members);
}
