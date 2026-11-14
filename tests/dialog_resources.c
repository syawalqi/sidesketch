/* Test-only native driver: repeated export dialogs and allocator diagnostics. */
#ifndef UI_SOURCE
#define UI_SOURCE "../src/ui.c"
#endif
#include UI_SOURCE
#include "../src/bridge.c"
#include <malloc.h>
#include <sys/resource.h>
static App *current;
static int cycle, step;
static GtkWidget *find_widget(GtkWidget *w, GType type) {
  if (!w)
    return NULL;
  if (G_TYPE_CHECK_INSTANCE_TYPE(w, type))
    return w;
  for (GtkWidget *c = gtk_widget_get_first_child(w); c;
       c = gtk_widget_get_next_sibling(c)) {
    GtkWidget *found = find_widget(c, type);
    if (found)
      return found;
  }
  return NULL;
}
static void sample(void) {
  char *text = NULL;
  g_file_get_contents("/proc/self/smaps_rollup", &text, NULL, NULL);
  guint64 rss = 0, pss = 0;
  char **lines = g_strsplit(text, "\n", -1);
  for (int i = 0; lines[i]; i++) {
    if (g_str_has_prefix(lines[i], "Rss:"))
      rss = g_ascii_strtoull(lines[i] + 4, NULL, 10);
    if (g_str_has_prefix(lines[i], "Pss:"))
      pss = g_ascii_strtoull(lines[i] + 4, NULL, 10);
  }
  struct mallinfo2 heap = mallinfo2();
  struct rusage usage;
  getrusage(RUSAGE_SELF, &usage);
  g_print("{\"cycle\":%d,\"Rss\":%.3f,\"Pss\":%.3f,\"allocated\":%.3f,\"reserved\":%.3f,\"Peak_Rss\":%.3f}\n",
          cycle, rss / 1024., pss / 1024.,
          (heap.uordblks + heap.hblkhd) / 1048576.,
          (heap.arena + heap.hblkhd) / 1048576., usage.ru_maxrss / 1024.);
  g_strfreev(lines);
  g_free(text);
}
static gboolean close_dialog(gpointer unused) {
  (void)unused;
  GList *windows = gtk_window_list_toplevels();
  for (GList *l = windows; l; l = l->next) {
    if (!GTK_IS_WINDOW(l->data) || !gtk_widget_get_visible(l->data))
      continue;
    if (g_strcmp0(gtk_window_get_title(GTK_WINDOW(l->data)), "Export drawing"))
      continue;
    GtkWidget *combo = find_widget(l->data, GTK_TYPE_DROP_DOWN);
    GtkWidget *advanced = find_widget(l->data, GTK_TYPE_EXPANDER);
    if (step < 6) {
      const char *formats[] = {"svg", "png", "text"};
      dropdown_set_id(combo, formats[step / 2]);
      if (advanced)
        gtk_expander_set_expanded(GTK_EXPANDER(advanced), step % 2);
      step++;
      g_list_free(windows);
      return G_SOURCE_CONTINUE;
    }
    gtk_window_close(GTK_WINDOW(l->data));
    break;
  }
  g_list_free(windows);
  return G_SOURCE_REMOVE;
}
static gboolean run_cycle(gpointer unused) {
  (void)unused;
  if (!current) {
    GList *windows = gtk_window_list_toplevels();
    for (GList *l = windows; l; l = l->next)
      if ((current = g_object_get_data(G_OBJECT(l->data), "ld-app")))
        break;
    g_list_free(windows);
    g_assert_nonnull(current);
  }
  if (current->cleanup_timer || current->raster_timer || current->saving)
    return G_SOURCE_CONTINUE;
  for (GList *w = gtk_window_list_toplevels(); w; w = g_list_delete_link(w, w)) {
    if (w->data != current->window && GTK_IS_WINDOW(w->data) &&
        gtk_widget_get_visible(w->data)) {
      g_list_free(w);
      return G_SOURCE_CONTINUE;
    }
  }
  sample();
  if (cycle++ == 8) {
    gtk_window_close(GTK_WINDOW(current->window));
    return G_SOURCE_REMOVE;
  }
  step = 0;
  g_timeout_add(120, close_dialog, NULL);
  export_dialog(current);
  if (g_getenv("SIDESKETCH_TRIM_PROBE")) {
    gint64 started = g_get_monotonic_time();
    malloc_trim(0);
    g_print("trim_us=%" G_GINT64_FORMAT "\n", g_get_monotonic_time() - started);
  }
  return G_SOURCE_CONTINUE;
}
int main(int argc, char **argv) {
  g_timeout_add(700, run_cycle, NULL);
  return app_run(1, argv, g_getenv("SIDESKETCH_USAGE_DRAWING"));
}
