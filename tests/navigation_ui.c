/* Continuous, actually displayed GTK frames. Run through fullscreen_ui.py
 * with SIDESKETCH_FULLSCREEN_BIN=build/test-navigation-ui; private files only. */
#include "../src/ld.h"
#include <stdio.h>
#define SAMPLES 2048
static double slices[SAMPLES];
static guint slice_count;
static gboolean measured_step(SceneCache *c, Doc *d, gint64 deadline,
                               gboolean *changed) {
  gint64 start = g_get_monotonic_time();
  gboolean pending = scene_cache_step(c, d, deadline, changed);
  if (slice_count < SAMPLES)
    slices[slice_count++] = (g_get_monotonic_time() - start) / 1000.;
  return pending;
}
#include "../src/bridge.c"
#define scene_cache_step measured_step
#include "../src/ui.c"
#undef scene_cache_step
static JsonArray *reports;
static guint stage, frames, draws;
static double intervals[SAMPLES], durations[SAMPLES];
static gint64 previous_tick, ready_at, idle_start;
static guint idle_draws;
static GPtrArray *timings;
static App *app;
static double origin_x = 10291.532362621145, origin_y = 7372.7023196963728,
              initial_zoom = .43383773466456316;
static Shape *drag_pick;
static char *edit_id;
static guint dragged_objects;
static void begin_drag(void) {
  guint best = 0;
  for (guint i = 0; i < app->doc->shapes->len; i++) {
    Shape *s = g_ptr_array_index(app->doc->shapes, i);
    GPtrArray *group = *s->parent ? doc_group(app->doc, s->parent) : NULL;
    double x = s->x * app->zoom + app->pan_x,
           y = s->y * app->zoom + app->pan_y;
    if (group && group->len > best && x > 0 && y > 0 &&
        x < app->width && y < app->height) {
      drag_pick = s; best = group->len;
    }
  }
  g_assert_nonnull(drag_pick);
  select_group(app, drag_pick);
  app->drag_shapes = g_ptr_array_new_with_free_func((GDestroyNotify)shape_free);
  GHashTableIter it; gpointer id;
  g_hash_table_iter_init(&it, app->selection);
  while (g_hash_table_iter_next(&it, &id, NULL))
    g_ptr_array_add(app->drag_shapes, shape_clone(doc_find(app->doc, id)));
  app->drag_kind = 1; app->dragging = TRUE;
  app->start_x = drag_pick->x; app->start_y = drag_pick->y;
  dragged_objects = best;
}
static int compare(const void *a, const void *b) {
  double x = *(double *)a, y = *(double *)b;
  return (x > y) - (x < y);
}
static void stats(JsonObject *o, const char *key, double *v, guint n) {
  if (!n)
    return;
  qsort(v, n, sizeof(double), compare);
  char *name = g_strconcat(key, "_p95_ms", NULL);
  json_object_set_double_member(o, name, v[(n * 95 - 1) / 100]);
  g_free(name);
  name = g_strconcat(key, "_max_ms", NULL);
  json_object_set_double_member(o, name, v[n - 1]);
  g_free(name);
}
static gboolean measured_draw(GtkWidget *w, cairo_t *cr, gpointer data) {
  gint64 start = g_get_monotonic_time();
  gboolean result = draw(w, cr, data);
  if (idle_start)
    idle_draws++;
  if (previous_tick && draws < SAMPLES)
    durations[draws++] = (g_get_monotonic_time() - start) / 1000.;
  return result;
}
static void after_paint(GdkFrameClock *clock, gpointer data) {
  if (!previous_tick)
    return;
  GdkFrameTimings *t = gdk_frame_clock_get_current_timings(clock);
  if (t)
    g_ptr_array_add(timings, gdk_frame_timings_ref(t));
}
static void report(void) {
  JsonObject *o = json_object_new();
  const char *names[] = {"half-pan", "fullscreen-pan", "rapid-zoom",
                         "zoom-with-pauses", "fullscreen-pan-repeat",
                         "selection-drag", "edits-undo-redo"};
  json_object_set_string_member(o, "scenario", names[stage]);
  json_object_set_int_member(o, "objects", app->doc->shapes->len);
  if (stage == 5)
    json_object_set_int_member(o, "dragged_objects", dragged_objects);
  json_object_set_int_member(o, "width", app->width);
  json_object_set_int_member(o, "height", app->height);
  json_object_set_int_member(o, "scale", gtk_widget_get_scale_factor(app->area));
  stats(o, "frame_interval", intervals, frames ? frames - 1 : 0);
  stats(o, "draw", durations, draws);
  stats(o, "work_slice", slices, slice_count);
  double presented[SAMPLES];
  guint count = 0;
  gint64 last = 0;
  for (guint i = 0; i < timings->len; i++) {
    GdkFrameTimings *t = g_ptr_array_index(timings, i);
    if (!gdk_frame_timings_get_complete(t))
      continue;
    gint64 p = gdk_frame_timings_get_presentation_time(t);
    if (p && last && p > last && count < SAMPLES)
      presented[count++] = (p - last) / 1000.;
    if (p)
      last = p;
  }
  stats(o, "presentation_interval", presented, count);
  json_object_set_int_member(o, "presentation_samples", count);
  json_object_set_double_member(o, "raster_MiB",
                                scene_cache_bytes(app->scene) / 1048576.);
  char *memory;
  if (g_file_get_contents("/proc/self/smaps_rollup", &memory, NULL, NULL)) {
    char **lines = g_strsplit(memory, "\n", -1);
    for (guint i = 0; lines[i]; i++) {
      long kb;
      if (sscanf(lines[i], "Rss: %ld kB", &kb) == 1)
        json_object_set_double_member(o, "rss_MiB", kb / 1024.);
      if (sscanf(lines[i], "Pss: %ld kB", &kb) == 1)
        json_object_set_double_member(o, "pss_MiB", kb / 1024.);
    }
    g_strfreev(lines);
    g_free(memory);
  }
  static RenderStats previous;
  RenderStats stats = render_stats();
  json_object_set_int_member(o, "text_layouts",
                             stats.layouts - previous.layouts);
  json_object_set_int_member(o, "glyph_draws",
                             stats.glyph_draws - previous.glyph_draws);
  json_object_set_int_member(o, "placeholders",
                             stats.placeholders - previous.placeholders);
  previous = stats;
  gsize packed = 0, encoded = 0, geometry = 0, strings = 0;
  GHashTable *unique = g_hash_table_new(g_direct_hash, g_direct_equal);
  for (guint i = 0; i < app->doc->shapes->len; i++) {
    Shape *shape = g_ptr_array_index(app->doc->shapes, i);
    if (shape->encoded)
      encoded += g_bytes_get_size(shape->encoded);
    if (shape->encoded_source)
      packed += g_bytes_get_size(shape->encoded_source);
    geometry += shape->points->len * sizeof(Point);
    const char *values[] = {shape->id,         shape->type,  shape->label,
                            shape->stroke,     shape->fill,  shape->parent,
                            shape->from,       shape->to,    shape->font,
                            shape->text_color, shape->align, shape->valign,
                            shape->fit};
    for (guint j = 0; j < G_N_ELEMENTS(values); j++)
      if (g_hash_table_add(unique, (gpointer)values[j]))
        strings += strlen(values[j]) + 1;
  }
  g_hash_table_unref(unique);
  json_object_set_int_member(o, "model_struct_bytes",
                             app->doc->shapes->len * sizeof(Shape));
  json_object_set_int_member(o, "unique_string_payload_bytes", strings);
  json_object_set_int_member(o, "point_payload_bytes", geometry);
  json_object_set_int_member(o, "encoded_cache_bytes", encoded);
  json_object_set_int_member(o, "exact_snapshot_bytes", packed);
  json_array_add_object_element(reports, o);
}
static gboolean finish(gpointer data) {
  if (app->raster_timer || app->view_timer || app->saving || app->save_timer)
    return G_SOURCE_CONTINUE;
  if (!idle_start) {
    idle_start = g_get_monotonic_time();
    draws = 0;
    return G_SOURCE_CONTINUE;
  }
  if (g_get_monotonic_time() - idle_start < 2000000)
    return G_SOURCE_CONTINUE;
  JsonObject *last = json_array_get_object_element(
      reports, json_array_get_length(reports) - 1);
  json_object_set_int_member(last, "idle_draws", idle_draws);
  json_object_set_double_member(last, "settled_raster_MiB",
                                scene_cache_bytes(app->scene) / 1048576.);
  JsonNode *n = json_array_node();
  json_node_take_array(n, reports);
  char *out = json_string(n, TRUE);
  g_assert_true(g_file_set_contents(g_getenv("SIDESKETCH_BENCH_OUTPUT"), out,
                                    -1, NULL));
  g_print("%s\n", out);
  g_free(out);
  json_node_free(n);
  g_free(edit_id);
  g_ptr_array_unref(timings);
  closing(app->window, NULL, app);
  return G_SOURCE_REMOVE;
}
static gboolean tick(GtkWidget *w, GdkFrameClock *clock, gpointer data) {
  gint64 now = g_get_monotonic_time();
  if (now < ready_at)
    return G_SOURCE_CONTINUE;
  if (stage && !(gdk_window_get_state(gtk_widget_get_window(app->window)) &
                 GDK_WINDOW_STATE_FULLSCREEN))
    return G_SOURCE_CONTINUE;
  if (frames == 180) {
    report();
    if (stage == 5) {
      edit_id = g_strdup(drag_pick->id);
      end_gesture(app);
      g_hash_table_remove_all(app->selection);
    }
    stage++;
    frames = draws = slice_count = 0;
    previous_tick = 0;
    g_ptr_array_set_size(timings, 0);
    if (stage == 7) {
      g_timeout_add(100, finish, NULL);
      return G_SOURCE_REMOVE;
    }
    if (stage == 1)
      gtk_window_fullscreen(GTK_WINDOW(app->window));
    if (stage == 4) {
      app->zoom = initial_zoom;
      app->pan_x = -origin_x * app->zoom;
      app->pan_y = -origin_y * app->zoom;
      app_refresh(app);
    }
    if (stage == 5) {
      app->zoom = .1;
      app->pan_x = -5385.885370685925 * app->zoom;
      app->pan_y = -2281.321032449573 * app->zoom;
      app_refresh(app);
    }
    ready_at = now + 1500000;
    return G_SOURCE_CONTINUE;
  }
  if (!frames) {
    draws = slice_count = 0;
    if (stage == 5) begin_drag();
  }
  gint64 time = gdk_frame_clock_get_frame_time(clock);
  if (previous_tick)
    intervals[frames - 1] = (time - previous_tick) / 1000.;
  previous_tick = time;
  if (stage == 0 || stage == 1 || stage == 4) {
    double dx = g_getenv("SIDESKETCH_BENCH_LONG_PAN") ? 32 : .8,
           dy = g_getenv("SIDESKETCH_BENCH_LONG_PAN") ? 8 : .6;
    app->pan_x += frames % 80 < 40 ? dx : -dx;
    app->pan_y += frames % 80 < 40 ? dy : -dy;
    view_changed(app);
    gtk_widget_queue_draw(app->area);
  } else if (stage == 5) {
    GdkEventMotion event = {.x = (app->start_x + frames % 40 * 2) * app->zoom + app->pan_x,
                            .y = (app->start_y + frames % 40) * app->zoom + app->pan_y};
    motion(app->area, &event, app);
  } else if (stage == 6) {
    if (frames % 12 == 0) {
      JsonNode *n = json_parse("[{\"op\":\"move\",\"id\":\"placeholder\",\"dx\":1}]",NULL);
      JsonArray *commands = json_node_get_array(n);
      json_object_set_string_member(json_array_get_object_element(commands,0),"id",edit_id);
      commit(app,json_array_ref(commands)); json_node_free(n);
    } else if (frames % 12 == 4 || frames % 12 == 8) {
      g_assert_true(doc_undo(app->doc,frames % 12 == 8,NULL));
      app_changed(app,"human");
    }
    gtk_widget_queue_draw(app->area);
  } else if (stage == 2 || frames % 16 < 6) {
    double ratio = stage == 2 ? 1.2 : 1.15;
    zoom_at(app, app->zoom * (frames % 32 < 16 ? ratio : 1 / ratio),
            app->width / 2., app->height / 2.);
  } else
    gtk_widget_queue_draw(app->area);
  frames++;
  return G_SOURCE_CONTINUE;
}
static gboolean start(gpointer data) {
  GList *windows = gtk_window_list_toplevels();
  for (GList *l = windows; l; l = l->next)
    if ((app = g_object_get_data(G_OBJECT(l->data), "ld-app")))
      break;
  g_list_free(windows);
  g_assert_nonnull(app);
  if (g_getenv("SIDESKETCH_BENCH_X"))
    origin_x = g_ascii_strtod(g_getenv("SIDESKETCH_BENCH_X"), NULL);
  if (g_getenv("SIDESKETCH_BENCH_Y"))
    origin_y = g_ascii_strtod(g_getenv("SIDESKETCH_BENCH_Y"), NULL);
  if (g_getenv("SIDESKETCH_BENCH_ZOOM"))
    initial_zoom = g_ascii_strtod(g_getenv("SIDESKETCH_BENCH_ZOOM"), NULL);
  app->zoom = initial_zoom;
  app->pan_x = -origin_x * app->zoom;
  app->pan_y = -origin_y * app->zoom;
  app_refresh(app);
  g_signal_handlers_disconnect_by_func(app->area, draw, app);
  g_signal_connect(app->area, "draw", G_CALLBACK(measured_draw), app);
  g_signal_connect(gtk_widget_get_frame_clock(app->area), "after-paint",
                   G_CALLBACK(after_paint), NULL);
  ready_at = g_get_monotonic_time() + 2000000;
  gtk_widget_add_tick_callback(app->area, tick, NULL, NULL);
  return G_SOURCE_REMOVE;
}
int main(int argc, char **argv) {
  g_assert_cmpint(argc, ==, 2);
  reports = json_array_new();
  timings = g_ptr_array_new_with_free_func((GDestroyNotify)gdk_frame_timings_unref);
  g_timeout_add(1200, start, NULL);
  return app_run(1, argv, argv[1]);
}
