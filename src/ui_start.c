#include "ui_internal.h"

struct UiStart {
  gboolean show_start_screen;
  GPtrArray *recent_paths;
};

void ui_start_init(App *a, gboolean show_start_screen) {
  if (!a || a->start)
    return;
  UiStart *st = g_new0(UiStart, 1);
  st->show_start_screen = show_start_screen;
  st->recent_paths = g_ptr_array_new_with_free_func(g_free);
  a->start = st;
}

void ui_start_free(App *a) {
  if (!a || !a->start)
    return;
  if (a->start->recent_paths)
    g_ptr_array_unref(a->start->recent_paths);
  g_free(a->start);
  a->start = NULL;
}

gboolean ui_start_pref(App *a) {
  return a && a->start ? a->start->show_start_screen : TRUE;
}

void ui_start_set_pref(App *a, gboolean show_start_screen) {
  if (a && a->start)
    a->start->show_start_screen = show_start_screen;
}

void ui_start_set_recent_paths(App *a, GPtrArray *paths) {
  if (!a || !a->start)
    return;
  g_ptr_array_set_size(a->start->recent_paths, 0);
  if (!paths)
    return;
  for (guint i = 0; i < paths->len && i < 16; i++) {
    const char *p = g_ptr_array_index(paths, i);
    if (p && *p)
      g_ptr_array_add(a->start->recent_paths, g_strdup(p));
  }
}

const GPtrArray *ui_start_recent_paths(App *a) {
  return a && a->start ? a->start->recent_paths : NULL;
}
