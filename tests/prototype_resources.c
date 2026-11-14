/* Optional resource exercise. The Python runner supplies an isolated drawing.
 */
#include "../src/bridge.c"
#include "../src/ui.c"
#include <time.h>

static App *app;
static guint phase, cycles, draws, idle_draws;
static gint64 ready_at, idle_started;
static double cpu_started;
static JsonArray *samples;
static gboolean preview_idle_measured;
static double preview_idle_cpu;
static guint preview_idle_draws;
static double cpu_seconds(void) {
  struct timespec t;
  clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
  return t.tv_sec + t.tv_nsec / 1e9;
}
static void counted_draw(GtkDrawingArea *area, cairo_t *cr, int width, int height,
                         gpointer data) {
  draws++;
  draw_scene(area, cr, width, height, data);
}
static GtkWidget *named(GtkWidget *w, const char *name) {
  if (!w)
    return NULL;
  if (!g_strcmp0(gtk_widget_get_name(w), name))
    return w;
  for (GtkWidget *c = gtk_widget_get_first_child(w); c;
       c = gtk_widget_get_next_sibling(c)) {
    GtkWidget *found = named(c, name);
    if (found)
      return found;
  }
  return NULL;
}
static void sample(const char *name) {
  char *statm = NULL;
  g_file_get_contents("/proc/self/statm", &statm, NULL, NULL);
  unsigned long size = 0, resident = 0;
  if (statm)
    sscanf(statm, "%lu %lu", &size, &resident);
  g_free(statm);
  JsonObject *o = json_object_new();
  json_object_set_string_member(o, "phase", name);
  json_object_set_int_member(o, "rss_bytes", resident * sysconf(_SC_PAGESIZE));
  json_object_set_int_member(o, "raster_bytes", scene_cache_bytes(app->scene));
  json_array_add_object_element(samples, o);
}
static gboolean step(gpointer unused) {
  if (!app) {
    GList *windows = gtk_window_list_toplevels();
    for (GList *l = windows; l; l = l->next) {
      app = g_object_get_data(G_OBJECT(l->data), "ld-app");
      if (app)
        break;
    }
    g_list_free(windows);
    if (!app)
      return G_SOURCE_CONTINUE;
    samples = json_array_new();
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(app->area), counted_draw,
                                   app, NULL);
    ready_at = g_get_monotonic_time() + 1000000;
  }
  if (g_get_monotonic_time() < ready_at || app->view_timer ||
      app->raster_timer || scene_cache_pending(app->scene))
    return G_SOURCE_CONTINUE;
  if (phase == 0) {
    sample("closed");
    navigator_toggle(app, TRUE);
    ready_at = g_get_monotonic_time() + 750000;
    phase++;
  } else if (phase == 1) {
    sample("open");
    gtk_editable_set_text(GTK_EDITABLE(named(app->window, "object-search")),
                          "__sidesketch_absent_query__");
    ready_at = g_get_monotonic_time() + 750000;
    phase++;
  } else if (phase == 2) {
    GtkWidget *tree = named(app->window, "object-tree");
    GtkSelectionModel *sel = gtk_list_view_get_model(GTK_LIST_VIEW(tree));
    g_assert_cmpuint(sel ? g_list_model_get_n_items(G_LIST_MODEL(sel)) : 0, ==,
                     0);
    sample("filtered");
    gtk_editable_set_text(GTK_EDITABLE(named(app->window, "object-search")),
                          "");
    ready_at = g_get_monotonic_time() + 750000;
    phase++;
  } else if (phase == 3) {
    g_assert_cmpuint(app->doc->frame_count, ==, 3);
    g_hash_table_remove_all(app->selection);
    Shape *frame = app->doc->frames->pdata[cycles % 3];
    selection_add(app, frame->id);
    g_assert_true(prototype_play(app));
    ready_at = g_get_monotonic_time() + 100000;
    phase++;
  } else if (phase == 7) {
    double elapsed = (g_get_monotonic_time() - idle_started) / 1e6;
    preview_idle_cpu = 100 * (cpu_seconds() - cpu_started) / elapsed;
    preview_idle_draws = draws - idle_draws;
    preview_idle_measured = TRUE;
    phase = 4;
  } else if (phase == 4) {
    if (!preview_idle_measured) {
      idle_started = g_get_monotonic_time();
      cpu_started = cpu_seconds();
      idle_draws = draws;
      ready_at = idle_started + 5000000;
      phase = 7;
      return G_SOURCE_CONTINUE;
    }
    sample("preview");
    prototype_restart(app);
    prototype_exit(app);
    cycles++;
    if (cycles < 20)
      phase = 3;
    else {
      navigator_toggle(app, FALSE);
      phase = 5;
    }
    ready_at = g_get_monotonic_time() + 100000;
  } else if (phase == 5) {
    sample("closed-after-cycles");
    idle_started = g_get_monotonic_time();
    cpu_started = cpu_seconds();
    idle_draws = draws;
    ready_at = idle_started + 5000000;
    phase++;
  } else {
    double elapsed = (g_get_monotonic_time() - idle_started) / 1e6;
    JsonNode *result = json_object_node();
    JsonObject *o = json_node_get_object(result);
    json_object_set_array_member(o, "samples", samples);
    json_object_set_int_member(o, "objects", app->doc->shapes->len);
    json_object_set_int_member(o, "cycles", cycles);
    json_object_set_double_member(o, "preview_idle_cpu_percent_one_core",
                                  preview_idle_cpu);
    json_object_set_int_member(o, "preview_idle_draws", preview_idle_draws);
    json_object_set_double_member(o, "idle_cpu_percent_one_core",
                                  100 * (cpu_seconds() - cpu_started) /
                                      elapsed);
    json_object_set_int_member(o, "idle_draws", draws - idle_draws);
    char *text = json_string(result, TRUE);
    g_assert_true(g_file_set_contents(
        g_getenv("SIDESKETCH_PROTOTYPE_RESOURCE_OUTPUT"), text, -1, NULL));
    g_free(text);
    json_node_free(result);
    gtk_window_close(GTK_WINDOW(app->window));
    return G_SOURCE_REMOVE;
  }
  return G_SOURCE_CONTINUE;
}
int main(int argc, char **argv) {
  g_timeout_add(50, step, NULL);
  return app_run(argc, argv, argc > 1 ? argv[1] : NULL);
}
