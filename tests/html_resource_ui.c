/* Test-only window control, no polling or production bridge methods. */
#include "../src/bridge.c"
#include "../src/ld.h"
#include "../src/ui.c"
#include <glib-unix.h>
#include <signal.h>
static gboolean size_window(gpointer full) {
  GList *windows = gtk_window_list_toplevels();
  for (GList *l = windows; l; l = l->next) {
    App *a = g_object_get_data(G_OBJECT(l->data), "ld-app");
    if (!a)
      continue;
    if (full)
      gtk_window_fullscreen(GTK_WINDOW(a->window));
    else {
      gtk_window_unfullscreen(GTK_WINDOW(a->window));
      gtk_window_set_default_size(GTK_WINDOW(a->window), 764, 800);
    }
    break;
  }
  g_list_free(windows);
  return G_SOURCE_CONTINUE;
}
int main(int argc, char **argv) {
  g_set_prgname("sidesketch");
  g_set_application_name("SideSketch");
  if (argc > 1 && !strcmp(argv[1], "bridge"))
    return bridge_cli(argc - 2, argv + 2);
  guint full = g_unix_signal_add(SIGUSR1, size_window, GINT_TO_POINTER(1));
  guint half = g_unix_signal_add(SIGUSR2, size_window, NULL);
  int result = app_run(1, argv, argc > 1 ? argv[1] : NULL);
  g_source_remove(full);
  g_source_remove(half);
  return result;
}
