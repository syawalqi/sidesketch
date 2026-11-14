/* Native fullscreen/drag benchmark. The Python driver supplies a private copy.
 */
#include "../src/bridge.c"
#include "../src/ui.c"
#include <time.h>
static guint stage;
static JsonArray *reports;
static double idle_start, idle_cpu;
static guint idle_draws;
static double cpu_ms(void);
static void count_draw(GtkDrawingArea *area, cairo_t *c, int w, int h,
                       gpointer data) {
  if (idle_start > 0)
    idle_draws++;
  draw_scene(area, c, w, h, data);
}
static gboolean start_idle(gpointer data) {
  App *a = data;
  if (a->raster_timer || a->save_timer || a->saving || a->view_timer)
    return G_SOURCE_CONTINUE;
  idle_start = g_get_monotonic_time() / 1000.;
  idle_cpu = cpu_ms();
  idle_draws = 0;
  return G_SOURCE_REMOVE;
}
static void screenshot(App *a, const char *prefix, const char *suffix) {
  int w = gtk_widget_get_width(a->window),
      h = gtk_widget_get_height(a->window);
  g_assert_cmpint(w, >, 0);
  g_assert_cmpint(h, >, 0);
  GdkPaintable *paintable = gtk_widget_paintable_new(a->window);
  GtkSnapshot *snap = gtk_snapshot_new();
  gdk_paintable_snapshot(paintable, snap, w, h);
  GskRenderNode *node = gtk_snapshot_free_to_node(snap);
  GskRenderer *renderer = gsk_cairo_renderer_new();
  g_assert_true(gsk_renderer_realize_for_display(
      renderer, gtk_widget_get_display(a->window), NULL));
  graphene_rect_t bounds = GRAPHENE_RECT_INIT(0, 0, (float)w, (float)h);
  GdkTexture *tex = gsk_renderer_render_texture(renderer, node, &bounds);
  char *path = g_strdup_printf("%s-%s.png", prefix, suffix);
  g_assert_true(gdk_texture_save_to_png(tex, path));
  g_free(path);
  g_object_unref(tex);
  gsk_renderer_unrealize(renderer);
  g_object_unref(renderer);
  if (node)
    gsk_render_node_unref(node);
  g_object_unref(paintable);
}
static double cpu_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
  return t.tv_sec * 1000. + t.tv_nsec / 1e6;
}
static double now(void) { return g_get_monotonic_time() / 1000.; }
static int compare(const void *a, const void *b) {
  double x = *(double *)a, y = *(double *)b;
  return (x > y) - (x < y);
}
static double p95(double *values, int count) {
  qsort(values, count, sizeof(double), compare);
  return values[(count * 95 - 1) / 100];
}
static App *find_app(void) {
  GList *windows = gtk_window_list_toplevels();
  App *a = NULL;
  for (GList *l = windows; l; l = l->next) {
    a = g_object_get_data(G_OBJECT(l->data), "ld-app");
    if (a)
      break;
  }
  g_list_free(windows);
  return a;
}
static void memory(JsonObject *o) {
  char *data;
  if (!g_file_get_contents("/proc/self/smaps_rollup", &data, NULL, NULL))
    return;
  char **lines = g_strsplit(data, "\n", -1);
  for (int i = 0; lines[i]; i++) {
    long kb;
    if (sscanf(lines[i], "Rss: %ld kB", &kb) == 1)
      json_object_set_double_member(o, "rss_MiB", kb / 1024.);
    if (sscanf(lines[i], "Pss: %ld kB", &kb) == 1)
      json_object_set_double_member(o, "pss_MiB", kb / 1024.);
    if (sscanf(lines[i], "Swap: %ld kB", &kb) == 1)
      json_object_set_double_member(o, "swap_MiB", kb / 1024.);
  }
  g_strfreev(lines);
  g_free(data);
}
static void measure(App *a, gboolean full) {
  int w = gtk_widget_get_width(a->area),
      h = gtk_widget_get_height(a->area),
      scale = gtk_widget_get_scale_factor(a->area);
  cairo_surface_t *image =
      cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w * scale, h * scale);
  cairo_surface_set_device_scale(image, scale, scale);
  a->zoom = .1;
  a->pan_x = -5385.885370685925 * a->zoom;
  a->pan_y = -2281.321032449573 * a->zoom;
  if (a->view_timer) {
    g_source_remove(a->view_timer);
    a->view_timer = 0;
  }
  cairo_t *c = cairo_create(image);
  draw_scene(GTK_DRAWING_AREA(a->area), c, w, h, a);
  cairo_destroy(c);
  while (scene_cache_warm(a->scene, a->doc)) {
  }
  double frames[40], drags[40], edits[12];
  a->panning = TRUE;
  for (int i = 0; i < 40; i++) {
    a->pan_x -= 2;
    c = cairo_create(image);
    double t = now();
    draw_scene(GTK_DRAWING_AREA(a->area), c, w, h, a);
    frames[i] = now() - t;
    cairo_destroy(c);
    while (scene_cache_warm(a->scene, a->doc)) {
    }
  }
  a->panning = FALSE;
  Shape *pick = NULL;
  guint best = 0;
  for (guint i = 0; i < a->doc->shapes->len; i++) {
    Shape *s = g_ptr_array_index(a->doc->shapes, i);
    GPtrArray *group = *s->parent ? doc_group(a->doc, s->parent) : NULL;
    double sx = s->x * a->zoom + a->pan_x, sy = s->y * a->zoom + a->pan_y;
    if (group && group->len > best && sx > 0 && sy > 0 && sx < w && sy < h) {
      pick = s;
      best = group->len;
    }
  }
  g_assert_nonnull(pick);
  select_group(a, pick);
  a->drag_shapes = g_ptr_array_new_with_free_func((GDestroyNotify)shape_free);
  GHashTableIter it;
  gpointer id;
  g_hash_table_iter_init(&it, a->selection);
  while (g_hash_table_iter_next(&it, &id, NULL))
    g_ptr_array_add(a->drag_shapes, shape_clone(doc_find(a->doc, id)));
  a->drag_kind = 1;
  a->dragging = TRUE;
  a->start_x = pick->x;
  a->start_y = pick->y;
  c = cairo_create(image);
  draw_scene(GTK_DRAWING_AREA(a->area), c, w, h, a);
  cairo_destroy(c);
  for (int i = 0; i < 40; i++) {
    UiPointerEvent event = {.x = (a->start_x + i * 2) * a->zoom + a->pan_x,
                            .y = (a->start_y + i) * a->zoom + a->pan_y};
    double t = now();
    ui_input_pointer_motion(a, &event);
    c = cairo_create(image);
    draw_scene(GTK_DRAWING_AREA(a->area), c, w, h, a);
    cairo_destroy(c);
    drags[i] = now() - t;
  }
  end_gesture(a);
  g_hash_table_remove_all(a->selection);
  double serialization = now();
  char *snapshot = doc_serialize(a->doc, NULL);
  g_free(snapshot);
  serialization = now() - serialization;
  char *target = g_strdup(pick->id);
  for (int i = 0; i < 12; i++) {
    char *data = g_strdup_printf("[{\"op\":\"move\",\"id\":\"%s\",\"dx\":%d}]",
                                 target, i % 2 ? -1 : 1);
    JsonNode *node = json_parse(data, NULL);
    double t = now();
    g_assert_true(app_apply(a, json_node_get_array(node), "benchmark", NULL));
    edits[i] = now() - t;
    c = cairo_create(image);
    draw_scene(GTK_DRAWING_AREA(a->area), c, w, h, a);
    cairo_destroy(c);
    json_node_free(node);
    g_free(data);
  }
  g_free(target);
  JsonNode *report = json_object_node();
  JsonObject *o = json_node_get_object(report);
  json_object_set_boolean_member(o, "fullscreen", full);
  json_object_set_double_member(o, "serialization_cold_ms", serialization);
  json_object_set_int_member(o, "width", w);
  json_object_set_int_member(o, "height", h);
  json_object_set_int_member(o, "scale", scale);
  json_object_set_int_member(o, "dragged_objects", best);
  json_object_set_double_member(o, "pan_p95_ms", p95(frames, 40));
  json_object_set_double_member(o, "drag_p95_ms", p95(drags, 40));
  json_object_set_double_member(o, "edit_p95_ms", p95(edits, 12));
  json_object_set_double_member(o, "raster_MiB",
                                scene_cache_bytes(a->scene) / 1048576.);
  memory(o);
  json_array_add_element(reports, report);
  cairo_surface_destroy(image);
}
static gboolean run(gpointer unused) {
  App *a = find_app();
  if (!a || !gtk_widget_get_mapped(a->area) || !a->width)
    return G_SOURCE_CONTINUE;
  if (stage == 0) {
    measure(a, FALSE);
    gtk_window_fullscreen(GTK_WINDOW(a->window));
  } else if (stage <= 3) {
    if (!gtk_window_is_fullscreen(GTK_WINDOW(a->window)))
      return G_SOURCE_CONTINUE;
    measure(a, TRUE);
  } else if (stage == 4) {
    /* Install the spy draw_func before start_idle so GTK 4's automatic
     * queue_draw inside gtk_drawing_area_set_draw_func settles beforehand. */
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(a->area), count_draw, a,
                                   NULL);
    g_timeout_add(1500, start_idle, a);
  } else {
    if (!idle_start || now() - idle_start < 10000)
      return G_SOURCE_CONTINUE;
    JsonObject *last = json_array_get_object_element(
        reports, json_array_get_length(reports) - 1);
    if (stage == 5) {
      json_object_set_double_member(last, "idle_cpu_percent_one_core",
                                    100 * (cpu_ms() - idle_cpu) /
                                        (now() - idle_start));
      json_object_set_int_member(last, "idle_draws", idle_draws);
      json_object_set_boolean_member(last, "pending_save", a->saving != NULL);
      json_object_set_boolean_member(last, "pending_warm",
                                     a->raster_timer != 0);
    }
    const char *snapshot = g_getenv("SIDESKETCH_BENCH_SNAPSHOT");
    if (snapshot) {
      if (stage == 5) {
        if (a->toolbar_hidden)
          toggle_toolbar(a);
        screenshot(a, snapshot, "shown");
        toggle_toolbar(a);
        stage++;
        return G_SOURCE_CONTINUE;
      }
      screenshot(a, snapshot, "hidden");
    }
    JsonNode *out = json_array_node();
    json_node_take_array(out, reports);
    char *data = json_string(out, TRUE);
    g_assert_true(g_file_set_contents(g_getenv("SIDESKETCH_BENCH_OUTPUT"), data,
                                      -1, NULL));
    g_print("%s\n", data);
    g_free(data);
    json_node_free(out);
    gtk_window_close(GTK_WINDOW(a->window));
    return G_SOURCE_REMOVE;
  }
  stage++;
  return G_SOURCE_CONTINUE;
}
int main(int argc, char **argv) {
  g_assert_cmpint(argc, ==, 2);
  reports = json_array_new();
  g_timeout_add(1200, run, NULL);
  return app_run(1, argv, argv[1]);
}
