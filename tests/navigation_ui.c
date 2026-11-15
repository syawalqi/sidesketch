/* Continuous, actually displayed GTK frames. Run through fullscreen_ui.py
 * with SIDESKETCH_FULLSCREEN_BIN=build/test-navigation-ui; private files only. */
#include "../src/ld.h"
#include "../src/bench_route.h"
#include <stdio.h>
#include <time.h>
static BenchRouteState route_state;
static gboolean canonical_mode;
#define SAMPLES 2048
static gint64 launched, first_paint, first_complete, finishing, raster_settled;
static double first_paint_duration;
static guint visible_min, visible_max, visible_samples;
static double query_ms, stage_cpu, stage_wall, stage_zoom;
static double cpu_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
  return t.tv_sec * 1000. + t.tv_nsec / 1e6;
}
static void measured_paint(SceneCache *c, cairo_t *cr, Doc *d,
                           GHashTable *hidden, double z, double px, double py,
                           int w, int h, gboolean approx, gboolean grid) {
  gint64 start = g_get_monotonic_time();
  scene_cache_paint(c, cr, d, hidden, z, px, py, w, h, approx, grid);
  if (!first_paint) {
    first_paint = start;
    first_paint_duration = (g_get_monotonic_time() - start) / 1000.;
  }
}
static double slices[SAMPLES];
static guint slice_count;
#ifndef LD_FRAME_NAVIGATION
static gboolean measured_step(SceneCache *c, Doc *d, gint64 deadline,
                               gboolean *changed) {
  gint64 start = g_get_monotonic_time();
  gboolean pending = scene_cache_step(c, d, deadline, changed);
  if (!pending && *changed && !first_complete)
    first_complete = g_get_monotonic_time();
  if (slice_count < SAMPLES)
    slices[slice_count++] = (g_get_monotonic_time() - start) / 1000.;
  return pending;
}
#endif
#include "../src/bridge.c"
#ifndef LD_FRAME_NAVIGATION
#define scene_cache_step measured_step
#endif
#define scene_cache_paint measured_paint
#include "../src/ui.c"
#undef scene_cache_step
#undef scene_cache_paint
static JsonArray *reports;
static guint stage, frames, draws;
static guint frame_limit = 180, stage_limit = 7;
static guint camera_updates;
static gint64 first_input_frame;
static guint8 moving_frames[SAMPLES]; /* 0 unknown, 1 stationary, 2 moving */
static double idle_cpu;
static gint64 input_started;
static double input_pan_x, input_pan_y;
static double intervals[SAMPLES], durations[SAMPLES];
static gint64 previous_tick, ready_at, idle_start;
static gint64 stage_finished;
static JsonObject *settling_report;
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
static void measured_draw(GtkDrawingArea *area, cairo_t *cr, int width,
                          int height, gpointer data) {
  gint64 start = g_get_monotonic_time();
  draw_scene(area, cr, width, height, data);
  if (idle_start)
    idle_draws++;
  if (previous_tick && draws < SAMPLES)
    durations[draws++] = (g_get_monotonic_time() - start) / 1000.;
  if (previous_tick && draws % 30 == 0) {
    App *a = data;
    gint64 start = g_get_monotonic_time();
    GPtrArray *near = scene_cache_query(a->scene, a->doc, -a->pan_x / a->zoom,
                                        -a->pan_y / a->zoom, a->width / a->zoom,
                                        a->height / a->zoom);
    visible_min = MIN(visible_min, near->len);
    visible_max = MAX(visible_max, near->len);
    visible_samples++;
    g_ptr_array_unref(near);
    query_ms += (g_get_monotonic_time() - start) / 1000.;
  }
}
static void after_paint(GdkFrameClock *clock, gpointer data) {
  if (!previous_tick)
    return;
  GdkFrameTimings *t = gdk_frame_clock_get_current_timings(clock);
  if (t)
    g_ptr_array_add(timings, gdk_frame_timings_ref(t));
}
static gboolean moving_interval(gint64 from, gint64 to) {
  gint64 a = from - first_input_frame, b = to - first_input_frame;
  if (a < 0 || b >= SAMPLES || moving_frames[a] != 2 || moving_frames[b] != 2)
    return FALSE;
  for (gint64 i = a + 1; i < b; i++)
    if (moving_frames[i] == 1)
      return FALSE; /* deliberate pause; unknown/missed frames still count */
  return TRUE;
}
static void report(void) {
  double cpu = cpu_ms() - stage_cpu,
         wall = g_get_monotonic_time() / 1000. - stage_wall;
  JsonObject *o = json_object_new();
  const char *names[] = {"half-pan", "fullscreen-pan", "rapid-zoom",
                         "zoom-with-pauses", "fullscreen-pan-repeat",
                         "selection-drag", "edits-undo-redo"};
  json_object_set_string_member(o, "scenario", names[stage]);
  json_object_set_string_member(o, "toolkit", "gtk4");
  json_object_set_string_member(o, "gsk_renderer",
                                app->actual_renderer ? app->actual_renderer : "unavailable");
  json_object_set_string_member(o, "draw_callback_role", "cairo_recording_only");
  json_object_set_int_member(o, "objects", app->doc->shapes->len);
  json_object_set_int_member(o, "compiled_object_limit", LD_MAX_OBJECTS);
  json_object_set_double_member(o, "requested_initial_zoom", initial_zoom);
  json_object_set_double_member(o, "stage_start_zoom", stage_zoom);
  json_object_set_double_member(o, "stage_end_zoom", app->zoom);
  if (canonical_mode)
    bench_route_write_json(o, &route_state);
  json_object_set_int_member(o, "visible_candidates_min_sampled",
                             visible_samples ? visible_min : 0);
  json_object_set_int_member(o, "visible_candidates_max_sampled", visible_max);
  json_object_set_int_member(o, "visibility_samples", visible_samples);
  json_object_set_double_member(o, "visibility_query_overhead_ms", query_ms);
  json_object_set_double_member(o, "cpu_percent_one_core",
                                wall > 0 ? 100 * cpu / wall : 0);
  json_object_set_double_member(o, "cpu_ms", cpu);
  json_object_set_double_member(o, "wall_ms", wall);
  json_object_set_double_member(o, "cold_first_canvas_ms",
                                (first_paint - launched) / 1000.);
  json_object_set_double_member(o, "cold_first_paint_duration_ms",
                                first_paint_duration);
  if (first_complete)
    json_object_set_double_member(o, "first_raster_completion_ms",
                                  (first_complete - launched) / 1000.);
  if (stage == 5)
    json_object_set_int_member(o, "dragged_objects", dragged_objects);
  json_object_set_int_member(o, "width", app->width);
  json_object_set_int_member(o, "height", app->height);
  json_object_set_int_member(o, "scale", gtk_widget_get_scale_factor(app->area));
  stats(o, "frame_interval", intervals, frames ? frames - 1 : 0);
  stats(o, "draw", durations, draws);
  stats(o, "work_slice", slices, slice_count);
#ifdef LD_FRAME_NAVIGATION
  NavigationStats work = app_navigation_stats(app);
  json_object_set_int_member(o, "work_slices", work.slices);
  json_object_set_double_member(o, "work_slice_total_ms", work.work_us / 1000.);
  json_object_set_double_member(o, "work_slice_max_ms", work.max_slice_us / 1000.);
#else
  double total = 0;
  for (guint i = 0; i < slice_count; i++) total += slices[i];
  json_object_set_int_member(o, "work_slices", slice_count);
  json_object_set_double_member(o, "work_slice_total_ms", total);
#endif
  json_object_set_int_member(o, "draw_calls", draws);
  json_object_set_int_member(o, "input_frames", frames);
  json_object_set_int_member(o, "camera_updates", camera_updates);
  double presented[SAMPLES];
  guint count = 0;
  gint64 last = 0, last_frame = 0;
  for (guint i = 0; i < timings->len; i++) {
    GdkFrameTimings *t = g_ptr_array_index(timings, i);
    if (!gdk_frame_timings_get_complete(t))
      continue;
    gint64 p = gdk_frame_timings_get_presentation_time(t);
    gint64 frame = gdk_frame_timings_get_frame_counter(t);
    if (p && last && p > last && count < SAMPLES &&
        ((!g_getenv("SIDESKETCH_BENCH_SHORT") && !canonical_mode) ||
         moving_interval(last_frame, frame)))
      presented[count++] = (p - last) / 1000.;
    if (p) {
      last = p;
      last_frame = frame;
    }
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
  /* Preserve completed stages even if a later workload times out. */
  JsonNode *partial = json_array_node();
  json_node_take_array(partial, json_array_ref(reports));
  char *text = json_string(partial, TRUE);
  g_assert_true(
      g_file_set_contents(g_getenv("SIDESKETCH_BENCH_OUTPUT"), text, -1, NULL));
  g_free(text);
  json_node_free(partial);
}
static gboolean finish(gpointer data) {
  if (!raster_settled && !app->raster_timer && !app->view_timer)
    raster_settled = g_get_monotonic_time();
  if (app->raster_timer || app->view_timer || app->saving || app->save_timer ||
      app->cleanup_timer)
    return G_SOURCE_CONTINUE;
  if (!idle_start) {
    idle_start = g_get_monotonic_time();
    idle_cpu = cpu_ms();
    draws = 0;
    return G_SOURCE_CONTINUE;
  }
  gint64 idle_time = g_getenv("SIDESKETCH_BENCH_IDLE_SECONDS")
      ? MAX(2, atoi(g_getenv("SIDESKETCH_BENCH_IDLE_SECONDS"))) * G_USEC_PER_SEC
      : 2000000;
  if (g_get_monotonic_time() - idle_start < idle_time)
    return G_SOURCE_CONTINUE;
  JsonObject *last = json_array_get_object_element(
      reports, json_array_get_length(reports) - 1);
  json_object_set_int_member(last, "idle_draws", idle_draws);
  json_object_set_double_member(last, "idle_cpu_percent_one_core",
      100 * (cpu_ms() - idle_cpu) /
      ((g_get_monotonic_time() - idle_start) / 1000.));
  json_object_set_double_member(last, "final_raster_settle_ms",
                                (raster_settled - finishing) / 1000.);
  json_object_set_double_member(last, "settle_ms",
                                (raster_settled - finishing) / 1000.);
  json_object_set_double_member(last, "final_settle_save_cleanup_ms",
                                (idle_start - finishing) / 1000.);
  json_object_set_double_member(last, "process_cpu_seconds", cpu_ms() / 1000.);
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
  gtk_window_close(GTK_WINDOW(app->window));
  return G_SOURCE_REMOVE;
}
static gboolean tick(GtkWidget *w, GdkFrameClock *clock, gpointer data) {
  gint64 now = g_get_monotonic_time();
  if (settling_report && !app->view_timer && !app->raster_timer) {
    json_object_set_double_member(settling_report, "settle_ms",
                                  (now - stage_finished) / 1000.);
    settling_report = NULL;
  }
  if (now < ready_at)
    return G_SOURCE_CONTINUE;
  if (stage && !gtk_window_is_fullscreen(GTK_WINDOW(app->window)))
    return G_SOURCE_CONTINUE;
  gboolean short_run = g_getenv("SIDESKETCH_BENCH_SHORT") != NULL;
  if ((canonical_mode || short_run)
          ? frames && now - input_started >= BENCH_CANONICAL_STAGE_US
          : frames == frame_limit) {
    if (canonical_mode) {
      BenchCamera cam = bench_route_eval(
          stage, initial_zoom, origin_x, origin_y,
          route_state.stage0_w, route_state.stage0_h, app->width, app->height,
          g_getenv("SIDESKETCH_BENCH_LONG_PAN") != NULL, 1.0);
      gboolean zoom_changed = cam.zoom != app->zoom;
      gboolean moved =
          zoom_changed || cam.pan_x != app->pan_x || cam.pan_y != app->pan_y;
      app->zoom = cam.zoom;
      app->pan_x = cam.pan_x;
      app->pan_y = cam.pan_y;
      if (moved) {
        app_navigation_changed(app);
        if (zoom_changed)
          app_navigation_refresh(app);
        gtk_widget_queue_draw(app->area);
      }
      bench_route_record_progress(&route_state, 1.0, cam);
      camera_updates += moved;
      frames++;
    }
    report();
    settling_report = json_array_get_object_element(
        reports, json_array_get_length(reports) - 1);
    stage_finished = now;
    if (stage == 5) {
      edit_id = g_strdup(drag_pick->id);
      end_gesture(app);
      g_hash_table_remove_all(app->selection);
    }
    stage++;
    frames = draws = slice_count = 0;
    previous_tick = 0;
    g_ptr_array_set_size(timings, 0);
    if (stage == stage_limit) {
      finishing = g_get_monotonic_time();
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
    memset(moving_frames, 0, sizeof moving_frames);
    camera_updates = 0;
    first_input_frame = gdk_frame_clock_get_frame_counter(clock);
#ifdef LD_FRAME_NAVIGATION
    app_navigation_reset_stats(app);
#endif
    draws = slice_count = 0;
    visible_min = G_MAXUINT;
    visible_max = visible_samples = 0;
    query_ms = 0;
    stage_cpu = cpu_ms();
    stage_wall = g_get_monotonic_time() / 1000.;
    input_started = now;
    if (canonical_mode) {
      bench_route_begin_stage(&route_state, stage, initial_zoom, origin_x,
                              origin_y, app->width, app->height,
                              g_getenv("SIDESKETCH_BENCH_LONG_PAN") != NULL);
      app->zoom = route_state.stage_start.zoom;
      app->pan_x = route_state.stage_start.pan_x;
      app->pan_y = route_state.stage_start.pan_y;
    }
    stage_zoom = app->zoom;
    input_pan_x = app->pan_x;
    input_pan_y = app->pan_y;
    if (stage == 5) begin_drag();
  }
  if (stage == 0 || stage == 1 || stage == 4)
    g_assert_cmpfloat_with_epsilon(app->zoom, initial_zoom, 1e-9);
  gint64 time = gdk_frame_clock_get_frame_time(clock);
  if (previous_tick)
    intervals[frames - 1] = (time - previous_tick) / 1000.;
  previous_tick = time;
  double position = (now - input_started) * 60. / G_USEC_PER_SEC;
  double previous_zoom = app->zoom, previous_x = app->pan_x, previous_y = app->pan_y;
  if (canonical_mode) {
    double u =
        CLAMP((now - input_started) / BENCH_CANONICAL_STAGE_US, 0.0, 1.0);
    BenchCamera cam = bench_route_eval(
        stage, initial_zoom, origin_x, origin_y,
        route_state.stage0_w, route_state.stage0_h, app->width, app->height,
        g_getenv("SIDESKETCH_BENCH_LONG_PAN") != NULL, u);
    app->zoom = cam.zoom;
    app->pan_x = cam.pan_x;
    app->pan_y = cam.pan_y;
    bench_route_record_progress(&route_state, u, cam);
    if (app->zoom != previous_zoom) {
      app_navigation_changed(app);
      app_navigation_refresh(app);
      gtk_widget_queue_draw(app->area);
    } else {
      if (stage == 0 || stage == 1 || stage == 4 ||
          app->pan_x != previous_x || app->pan_y != previous_y)
        app_navigation_changed(app);
      gtk_widget_queue_draw(app->area);
    }
  } else if (stage == 0 || stage == 1 || stage == 4) {
    double dx = g_getenv("SIDESKETCH_BENCH_LONG_PAN") ? 32 : .8,
           dy = g_getenv("SIDESKETCH_BENCH_LONG_PAN") ? 8 : .6;
    if (short_run) {
      double phase = fmod(position, 80), distance = MIN(phase, 80 - phase);
      app->pan_x = input_pan_x + distance * dx;
      app->pan_y = input_pan_y + distance * dy;
    } else {
      app->pan_x += frames % 80 < 40 ? dx : -dx;
      app->pan_y += frames % 80 < 40 ? dy : -dy;
    }
    app_navigation_changed(app);
    gtk_widget_queue_draw(app->area);
  } else if (stage == 5) {
    UiPointerEvent event = {
        .x = (app->start_x + frames % 40 * 2) * app->zoom + app->pan_x,
        .y = (app->start_y + frames % 40) * app->zoom + app->pan_y};
    ui_input_pointer_motion(app, &event);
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
  } else if (short_run && (stage == 2 || stage == 3)) {
    double phase = fmod(position, 32), exponent;
    if (stage == 2)
      exponent = MIN(phase, 32 - phase);
    else
      exponent = phase < 16 ? MIN(phase, 6) : 6 - MIN(phase - 16, 6);
    double target = CLAMP(stage_zoom * pow(stage == 2 ? 1.2 : 1.15, exponent),
                          LD_MIN_ZOOM, LD_MAX_ZOOM);
    if (target != app->zoom)
      zoom_at(app, target, app->width / 2., app->height / 2.);
  } else if (stage == 2 || frames % 16 < 6) {
    double ratio = stage == 2 ? 1.2 : 1.15;
    zoom_at(app, app->zoom * (frames % 32 < 16 ? ratio : 1 / ratio),
            app->width / 2., app->height / 2.);
  } else
    gtk_widget_queue_draw(app->area);
  gboolean moved = app->zoom != previous_zoom || app->pan_x != previous_x || app->pan_y != previous_y;
  camera_updates += moved;
  gint64 index = gdk_frame_clock_get_frame_counter(clock) - first_input_frame;
  if (index >= 0 && index < SAMPLES)
    moving_frames[index] = moved ? 2 : 1;
  frames++;
  return G_SOURCE_CONTINUE;
}
static gboolean start_measurement(gpointer data) {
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
  gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(app->area), measured_draw,
                                 app, NULL);
  g_signal_connect(gtk_widget_get_frame_clock(app->area), "after-paint",
                   G_CALLBACK(after_paint), NULL);
  ready_at = g_get_monotonic_time() + 2000000;
  gtk_widget_add_tick_callback(app->area, tick, NULL, NULL);
  return G_SOURCE_REMOVE;
}
static gboolean start(gpointer data) {
  GList *windows = gtk_window_list_toplevels();
  for (GList *l = windows; l; l = l->next)
    if ((app = g_object_get_data(G_OBJECT(l->data), "ld-app")))
      break;
  g_list_free(windows);
  g_assert_nonnull(app);
#ifdef LD_OBJECT_NAVIGATOR
  if (g_getenv("SIDESKETCH_BENCH_PANEL"))
    navigator_toggle(app, TRUE);
#endif
  /* Startup schedules first_fit 100 ms after UI construction. On a slow
   * load the original 1200 ms benchmark timer can run before that callback.
   * Set the benchmark view only after the already queued initial fit. */
  g_timeout_add(200, start_measurement, NULL);
  return G_SOURCE_REMOVE;
}
int main(int argc, char **argv) {
  launched = g_get_monotonic_time();
  g_assert_cmpint(argc, ==, 2);
  canonical_mode = g_getenv("SIDESKETCH_BENCH_CANONICAL") != NULL;
  if (g_getenv("SIDESKETCH_BENCH_SHORT") || canonical_mode) {
    frame_limit = 90;
    stage_limit = 5;
  }
  reports = json_array_new();
  timings = g_ptr_array_new_with_free_func((GDestroyNotify)gdk_frame_timings_unref);
  g_timeout_add(1200, start, NULL);
  return app_run(1, argv, argv[1]);
}
