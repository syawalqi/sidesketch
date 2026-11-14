/* Minimal GTK 4 evaluation viewer using SideSketch's real document loader,
 * SceneCache, and Cairo renderer. Not a full editor port. */
#include "ld.h"
#include "bench_route.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define VIEWER_SAMPLES 8192

typedef struct {
  GMainLoop *loop;
  GtkWidget *window;
  GtkWidget *area;
  Doc *doc;
  SceneCache *scene;
  double zoom, pan_x, pan_y;
  double mouse_x, mouse_y;
  double drag_pan_x, drag_pan_y;
  int width, height;
  gboolean grid, light;
  guint view_timer, raster_timer;
  gint64 last_motion;
  gint64 last_frame;
  NavigationStats nav_stats;

  /* Benchmark state (active when SIDESKETCH_BENCH_OUTPUT is set). */
  gboolean bench;
  gboolean bench_measured;
  int stage;
  int stage_limit;
  int frame_limit;
  double origin_x, origin_y, initial_zoom, stage_zoom;
  double input_pan_x, input_pan_y;
  double query_ms, stage_cpu, stage_wall, first_paint_duration;
  double idle_cpu;
  gint64 launched, first_paint, first_complete, ready_at, stage_finished;
  gint64 finishing, raster_settled, idle_start, previous_tick, input_started;
  gint64 first_input_frame;
  double intervals[VIEWER_SAMPLES];
  double durations[VIEWER_SAMPLES];
  double slices[VIEWER_SAMPLES];
  guint8 moving_frames[VIEWER_SAMPLES];
  guint frames, draws, slice_count, idle_draws, camera_updates;
  guint visible_min, visible_max, visible_samples;
  GPtrArray *timings;
  JsonArray *reports;
  JsonObject *settling_report;
  double observed_cairo_scale_x, observed_cairo_scale_y;
  char *renderer_name;
  int prev_area_w, prev_area_h;
  gboolean have_area_alloc;
  int bench_fs_w, bench_fs_h;
  gboolean canonical;
  BenchRouteState route;
} ViewerApp;

static double cpu_ms(void) {
  struct timespec t;
  clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
  return t.tv_sec * 1000. + t.tv_nsec / 1e6;
}

static int compare_doubles(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return (x > y) - (x < y);
}

static void record_stats(JsonObject *o, const char *key, double *v, guint n) {
  if (!n)
    return;
  qsort(v, n, sizeof(double), compare_doubles);
  char *name = g_strconcat(key, "_p95_ms", NULL);
  json_object_set_double_member(o, name, v[(n * 95 - 1) / 100]);
  g_free(name);
  name = g_strconcat(key, "_max_ms", NULL);
  json_object_set_double_member(o, name, v[n - 1]);
  g_free(name);
}

static gboolean viewer_approximate(ViewerApp *v) {
  return v->view_timer != 0;
}

static gboolean settle_view(gpointer data) {
  ViewerApp *v = data;
  v->view_timer = 0;
  if (v->area)
    gtk_widget_queue_draw(v->area);
  return G_SOURCE_REMOVE;
}

static void viewer_changed(ViewerApp *v) {
  gint64 now = g_get_monotonic_time();
  v->last_motion = now;
  GSource *source = v->view_timer
                        ? g_main_context_find_source_by_id(NULL, v->view_timer)
                        : NULL;
  if (source)
    g_source_set_ready_time(source, now + 100000);
  else
    v->view_timer = g_timeout_add(100, settle_view, v);
}

static void viewer_refresh(ViewerApp *v) {
  v->zoom = CLAMP(v->zoom, LD_MIN_ZOOM, LD_MAX_ZOOM);
  v->pan_x = CLAMP(v->pan_x, -LD_MAX_CAMERA, LD_MAX_CAMERA);
  v->pan_y = CLAMP(v->pan_y, -LD_MAX_CAMERA, LD_MAX_CAMERA);
  if (v->area)
    gtk_widget_queue_draw(v->area);
}

static void viewer_zoom_at(ViewerApp *v, double z, double sx, double sy) {
  double prev = v->zoom;
  z = CLAMP(z, LD_MIN_ZOOM, LD_MAX_ZOOM);
  if (z == prev)
    return;
  double wx = (sx - v->pan_x) / prev;
  double wy = (sy - v->pan_y) / prev;
  v->zoom = z;
  v->pan_x = sx - wx * z;
  v->pan_y = sy - wy * z;
  viewer_changed(v);
  viewer_refresh(v);
}

static void viewer_fit(ViewerApp *v) {
  if (!v->doc)
    return;
  double x, y, w, h;
  doc_bounds(v->doc, &x, &y, &w, &h);
  int width = v->width > 0 ? v->width : 1280;
  int height = v->height > 0 ? v->height : 800;
  double left = MIN(50, width * .35);
  double top = MIN(100, height * .2);
  double available_w = MAX(1, width - left - MIN(80, width * .1));
  double available_h = MAX(1, height - top - MIN(80, height * .15));
  v->zoom = CLAMP(MIN(available_w / (w + 60), available_h / (h + 60)),
                  LD_MIN_ZOOM, LD_MAX_ZOOM);
  if (!v->doc->shapes->len)
    v->zoom = 1;
  v->pan_x = left + available_w / 2 - (x + w / 2) * v->zoom;
  v->pan_y = top + available_h / 2 - (y + h / 2) * v->zoom;
  viewer_refresh(v);
}

static gboolean refine_frame(GtkWidget *widget, GdkFrameClock *clock,
                             gpointer data) {
  ViewerApp *v = data;
  gint64 frame = gdk_frame_clock_get_frame_counter(clock);
  if (v->last_frame == frame)
    return G_SOURCE_CONTINUE;
  v->last_frame = frame;
  gint64 start = g_get_monotonic_time();
  gint64 budget = viewer_approximate(v) ? 1500 : 4000;
  if (!viewer_approximate(v) && v->last_motion &&
      start - v->last_motion >= 200000)
    budget = 8000;
  gboolean changed = FALSE;
  gboolean pending =
      scene_cache_step(v->scene, v->doc, start + budget, &changed);
  gint64 elapsed = g_get_monotonic_time() - start;
  v->nav_stats.slices++;
  v->nav_stats.work_us += elapsed;
  v->nav_stats.max_slice_us = MAX(v->nav_stats.max_slice_us, elapsed);
  if (v->bench && v->bench_measured && v->previous_tick &&
      v->slice_count < VIEWER_SAMPLES)
    v->slices[v->slice_count++] = elapsed / 1000.;
  if (changed) {
    /* GTK 4 GtkDrawingArea snapshots the widget via queue_draw. */
    gtk_widget_queue_draw(v->area);
  }
  if (pending)
    return G_SOURCE_CONTINUE;
  v->raster_timer = 0;
  if (v->bench && !v->first_complete)
    v->first_complete = g_get_monotonic_time();
  return G_SOURCE_REMOVE;
}

static void viewer_schedule(ViewerApp *v) {
  if (!v->raster_timer && gtk_widget_get_mapped(v->area) &&
      scene_cache_pending(v->scene))
    v->raster_timer =
        gtk_widget_add_tick_callback(v->area, refine_frame, v, NULL);
}

static void viewer_stop_timers(ViewerApp *v) {
  if (v->view_timer) {
    g_source_remove(v->view_timer);
    v->view_timer = 0;
  }
  if (v->raster_timer && v->area) {
    gtk_widget_remove_tick_callback(v->area, v->raster_timer);
    v->raster_timer = 0;
  }
}

static void draw_scene(GtkDrawingArea *area, cairo_t *cr, int width, int height,
                       gpointer data) {
  ViewerApp *v = data;
  gint64 start = g_get_monotonic_time();
  v->width = width;
  v->height = height;
  if (!v->scene) {
    v->scene = scene_cache_new();
    scene_cache_set_interactive(v->scene, TRUE);
    scene_cache_set_light(v->scene, v->light);
  }
  if (!v->renderer_name) {
    GtkNative *native = gtk_widget_get_native(GTK_WIDGET(area));
    GskRenderer *renderer = native ? gtk_native_get_renderer(native) : NULL;
    v->renderer_name = g_strdup(renderer ? G_OBJECT_TYPE_NAME(renderer) : "unknown");
  }
  cairo_surface_get_device_scale(cairo_get_target(cr),
                                 &v->observed_cairo_scale_x,
                                 &v->observed_cairo_scale_y);
  int widget_scale = gtk_widget_get_scale_factor(GTK_WIDGET(area));
  double target_scale = g_getenv("SIDESKETCH_GTK4_IGNORE_SCALE") ? 0 : widget_scale;
  scene_cache_set_target_scale(v->scene, target_scale);
  scene_cache_set_light(v->scene, v->light);
  scene_cache_paint(v->scene, cr, v->doc, NULL, v->zoom, v->pan_x, v->pan_y,
                    v->width, v->height, viewer_approximate(v), v->grid);
  viewer_schedule(v);
  if (v->bench && !v->first_paint) {
    v->first_paint = g_get_monotonic_time();
    v->first_paint_duration = (v->first_paint - start) / 1000.;
  }
  if (v->bench && v->bench_measured) {
    if (v->idle_start)
      v->idle_draws++;
    if (v->previous_tick && v->draws < VIEWER_SAMPLES)
      v->durations[v->draws++] = (g_get_monotonic_time() - start) / 1000.;
    if (v->previous_tick && v->draws % 30 == 0) {
      gint64 qstart = g_get_monotonic_time();
      GPtrArray *near = scene_cache_query(v->scene, v->doc, -v->pan_x / v->zoom,
                                          -v->pan_y / v->zoom,
                                          v->width / v->zoom,
                                          v->height / v->zoom);
      v->visible_min = MIN(v->visible_min, near->len);
      v->visible_max = MAX(v->visible_max, near->len);
      v->visible_samples++;
      g_ptr_array_unref(near);
      v->query_ms += (g_get_monotonic_time() - qstart) / 1000.;
    }
  }
}

static void after_paint(GdkFrameClock *clock, gpointer data) {
  ViewerApp *v = data;
  if (!v->previous_tick)
    return;
  GdkFrameTimings *t = gdk_frame_clock_get_current_timings(clock);
  if (t)
    g_ptr_array_add(v->timings, gdk_frame_timings_ref(t));
}

static gboolean moving_interval(ViewerApp *v, gint64 from, gint64 to) {
  gint64 a = from - v->first_input_frame, b = to - v->first_input_frame;
  if (a < 0 || b >= VIEWER_SAMPLES || v->moving_frames[a] != 2 ||
      v->moving_frames[b] != 2)
    return FALSE;
  for (gint64 i = a + 1; i < b; i++)
    if (v->moving_frames[i] == 1)
      return FALSE;
  return TRUE;
}

static void bench_report(ViewerApp *v) {
  double cpu = cpu_ms() - v->stage_cpu;
  double wall = g_get_monotonic_time() / 1000. - v->stage_wall;
  JsonObject *o = json_object_new();
  const char *names[] = {"half-pan", "fullscreen-pan", "rapid-zoom",
                         "zoom-with-pauses", "fullscreen-pan-repeat"};
  json_object_set_string_member(o, "scenario", names[v->stage]);
  json_object_set_string_member(o, "toolkit", "gtk4");
  json_object_set_string_member(o, "gsk_renderer",
                                v->renderer_name ? v->renderer_name : "unknown");
  json_object_set_string_member(o, "draw_callback_role", "cairo_recording_only");
  json_object_set_double_member(o, "cairo_target_device_scale",
                                MAX(v->observed_cairo_scale_x,
                                    v->observed_cairo_scale_y));
  json_object_set_boolean_member(o, "hi_dpi_target_scale_applied",
                                 g_getenv("SIDESKETCH_GTK4_IGNORE_SCALE") == NULL);
  json_object_set_int_member(o, "objects", v->doc->shapes->len);
  json_object_set_int_member(o, "compiled_object_limit", LD_MAX_OBJECTS);
  json_object_set_double_member(o, "requested_initial_zoom", v->initial_zoom);
  json_object_set_double_member(o, "stage_start_zoom", v->stage_zoom);
  json_object_set_double_member(o, "stage_end_zoom", v->zoom);
  if (v->canonical)
    bench_route_write_json(o, &v->route);
  json_object_set_int_member(o, "visible_candidates_min_sampled",
                             v->visible_samples ? v->visible_min : 0);
  json_object_set_int_member(o, "visible_candidates_max_sampled",
                             v->visible_max);
  json_object_set_int_member(o, "visibility_samples", v->visible_samples);
  json_object_set_double_member(o, "visibility_query_overhead_ms", v->query_ms);
  json_object_set_double_member(o, "cpu_percent_one_core",
                                wall > 0 ? 100 * cpu / wall : 0);
  json_object_set_double_member(o, "cpu_ms", cpu);
  json_object_set_double_member(o, "wall_ms", wall);
  json_object_set_double_member(o, "cold_first_canvas_ms",
                                (v->first_paint - v->launched) / 1000.);
  json_object_set_double_member(o, "cold_first_paint_duration_ms",
                                v->first_paint_duration);
  if (v->first_complete)
    json_object_set_double_member(o, "first_raster_completion_ms",
                                  (v->first_complete - v->launched) / 1000.);
  json_object_set_int_member(o, "width", v->width);
  json_object_set_int_member(o, "height", v->height);
  json_object_set_int_member(o, "scale",
                             gtk_widget_get_scale_factor(v->area));
  record_stats(o, "frame_interval", v->intervals,
               v->frames ? v->frames - 1 : 0);
  record_stats(o, "draw", v->durations, v->draws);
  record_stats(o, "work_slice", v->slices, v->slice_count);
  json_object_set_int_member(o, "work_slices", v->nav_stats.slices);
  json_object_set_double_member(o, "work_slice_total_ms",
                                v->nav_stats.work_us / 1000.);
  json_object_set_double_member(o, "work_slice_max_ms",
                                v->nav_stats.max_slice_us / 1000.);
  json_object_set_int_member(o, "draw_calls", v->draws);
  json_object_set_int_member(o, "input_frames", v->frames);
  json_object_set_int_member(o, "camera_updates", v->camera_updates);

  double presented[VIEWER_SAMPLES];
  guint count = 0;
  gint64 last = 0, last_frame = 0;
  for (guint i = 0; i < v->timings->len; i++) {
    GdkFrameTimings *t = g_ptr_array_index(v->timings, i);
    if (!gdk_frame_timings_get_complete(t))
      continue;
    gint64 p = gdk_frame_timings_get_presentation_time(t);
    gint64 frame = gdk_frame_timings_get_frame_counter(t);
    if (p && last && p > last && count < VIEWER_SAMPLES &&
        (!g_getenv("SIDESKETCH_BENCH_SHORT") ||
         moving_interval(v, last_frame, frame)))
      presented[count++] = (p - last) / 1000.;
    if (p) {
      last = p;
      last_frame = frame;
    }
  }
  record_stats(o, "presentation_interval", presented, count);
  json_object_set_int_member(o, "presentation_samples", count);
  json_object_set_double_member(o, "raster_MiB",
                                scene_cache_bytes(v->scene) / 1048576.);

  char *memory = NULL;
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
  RenderStats rstats = render_stats();
  json_object_set_int_member(o, "text_layouts", rstats.layouts - previous.layouts);
  json_object_set_int_member(o, "glyph_draws",
                             rstats.glyph_draws - previous.glyph_draws);
  json_object_set_int_member(o, "placeholders",
                             rstats.placeholders - previous.placeholders);
  previous = rstats;

  json_array_add_object_element(v->reports, o);
  JsonNode *partial = json_array_node();
  json_node_take_array(partial, json_array_ref(v->reports));
  char *text = json_string(partial, TRUE);
  g_assert_true(
      g_file_set_contents(g_getenv("SIDESKETCH_BENCH_OUTPUT"), text, -1, NULL));
  g_free(text);
  json_node_free(partial);
}

static gboolean finish_bench(gpointer data) {
  ViewerApp *v = data;
  if (!v->raster_settled && !v->raster_timer && !v->view_timer)
    v->raster_settled = g_get_monotonic_time();
  if (v->raster_timer || v->view_timer)
    return G_SOURCE_CONTINUE;
  if (!v->idle_start) {
    v->idle_start = g_get_monotonic_time();
    v->idle_cpu = cpu_ms();
    v->draws = 0;
    return G_SOURCE_CONTINUE;
  }
  gint64 idle_time =
      g_getenv("SIDESKETCH_BENCH_IDLE_SECONDS")
          ? MAX(2, atoi(g_getenv("SIDESKETCH_BENCH_IDLE_SECONDS"))) *
                G_USEC_PER_SEC
          : 2000000;
  if (g_get_monotonic_time() - v->idle_start < idle_time)
    return G_SOURCE_CONTINUE;

  JsonObject *last = json_array_get_object_element(
      v->reports, json_array_get_length(v->reports) - 1);
  json_object_set_int_member(last, "idle_draws", v->idle_draws);
  json_object_set_double_member(
      last, "idle_cpu_percent_one_core",
      100 * (cpu_ms() - v->idle_cpu) /
          ((g_get_monotonic_time() - v->idle_start) / 1000.));
  json_object_set_double_member(last, "final_raster_settle_ms",
                                (v->raster_settled - v->finishing) / 1000.);
  json_object_set_double_member(last, "settle_ms",
                                (v->raster_settled - v->finishing) / 1000.);
  json_object_set_double_member(last, "final_settle_save_cleanup_ms",
                                (v->idle_start - v->finishing) / 1000.);
  json_object_set_double_member(last, "process_cpu_seconds", cpu_ms() / 1000.);
  json_object_set_double_member(last, "settled_raster_MiB",
                                scene_cache_bytes(v->scene) / 1048576.);

  JsonNode *n = json_array_node();
  json_node_take_array(n, v->reports);
  v->reports = NULL;
  char *out = json_string(n, TRUE);
  g_assert_true(
      g_file_set_contents(g_getenv("SIDESKETCH_BENCH_OUTPUT"), out, -1, NULL));
  g_print("%s\n", out);
  g_free(out);
  json_node_free(n);
  viewer_stop_timers(v);
  gtk_window_destroy(GTK_WINDOW(v->window));
  v->window = NULL;
  v->area = NULL;
  g_main_loop_quit(v->loop);
  return G_SOURCE_REMOVE;
}

static gboolean window_is_fullscreen(ViewerApp *v) {
  GtkNative *native = gtk_widget_get_native(v->window);
  GdkSurface *surface = native ? gtk_native_get_surface(native) : NULL;
  if (!surface || !GDK_IS_TOPLEVEL(surface))
    return FALSE;
  return (gdk_toplevel_get_state(GDK_TOPLEVEL(surface)) &
          GDK_TOPLEVEL_STATE_FULLSCREEN) != 0;
}

static gboolean bench_tick(GtkWidget *w, GdkFrameClock *clock, gpointer data) {
  ViewerApp *v = data;
  gint64 now = g_get_monotonic_time();
  if (v->settling_report && !v->view_timer && !v->raster_timer) {
    json_object_set_double_member(v->settling_report, "settle_ms",
                                  (now - v->stage_finished) / 1000.);
    v->settling_report = NULL;
  }
  if (now < v->ready_at)
    return G_SOURCE_CONTINUE;
  if (v->stage && !window_is_fullscreen(v))
    return G_SOURCE_CONTINUE;
  gboolean short_run = g_getenv("SIDESKETCH_BENCH_SHORT") != NULL;
  if ((v->canonical || short_run)
          ? v->frames && now - v->input_started >= BENCH_CANONICAL_STAGE_US
          : (int)v->frames == v->frame_limit) {
    if (v->canonical) {
      BenchCamera cam = bench_route_eval(
          v->stage, v->initial_zoom, v->origin_x, v->origin_y,
          v->route.stage0_w, v->route.stage0_h, v->width, v->height,
          g_getenv("SIDESKETCH_BENCH_LONG_PAN") != NULL, 1.0);
      gboolean zoom_changed = cam.zoom != v->zoom;
      gboolean moved =
          zoom_changed || cam.pan_x != v->pan_x || cam.pan_y != v->pan_y;
      v->zoom = cam.zoom;
      v->pan_x = cam.pan_x;
      v->pan_y = cam.pan_y;
      if (moved) {
        viewer_changed(v);
        if (zoom_changed)
          viewer_refresh(v);
        else
          gtk_widget_queue_draw(v->area);
      }
      bench_route_record_progress(&v->route, 1.0, cam);
      v->camera_updates += moved;
      v->frames++;
    }
    bench_report(v);
    v->settling_report = json_array_get_object_element(
        v->reports, json_array_get_length(v->reports) - 1);
    v->stage_finished = now;
    v->stage++;
    v->frames = v->draws = v->slice_count = 0;
    v->previous_tick = 0;
    g_ptr_array_set_size(v->timings, 0);
    if (v->stage == v->stage_limit) {
      v->finishing = g_get_monotonic_time();
      g_timeout_add(100, finish_bench, v);
      return G_SOURCE_REMOVE;
    }
    if (v->stage == 1) {
      if (v->bench_fs_w > 0 && v->bench_fs_h > 0)
        gtk_widget_set_size_request(v->area, v->bench_fs_w, v->bench_fs_h);
      gtk_window_fullscreen(GTK_WINDOW(v->window));
    }
    if (v->stage == 4) {
      v->zoom = v->initial_zoom;
      v->pan_x = -v->origin_x * v->zoom;
      v->pan_y = -v->origin_y * v->zoom;
      viewer_refresh(v);
    }
    v->ready_at = now + 1500000;
    return G_SOURCE_CONTINUE;
  }

  if (!v->frames) {
    memset(v->moving_frames, 0, sizeof v->moving_frames);
    v->camera_updates = 0;
    v->first_input_frame = gdk_frame_clock_get_frame_counter(clock);
    v->nav_stats = (NavigationStats){0};
    v->draws = v->slice_count = 0;
    v->visible_min = G_MAXUINT;
    v->visible_max = v->visible_samples = 0;
    v->query_ms = 0;
    v->stage_cpu = cpu_ms();
    v->stage_wall = g_get_monotonic_time() / 1000.;
    v->input_started = now;
    if (v->canonical) {
      bench_route_begin_stage(&v->route, v->stage, v->initial_zoom, v->origin_x,
                              v->origin_y, v->width, v->height,
                              g_getenv("SIDESKETCH_BENCH_LONG_PAN") != NULL);
      v->zoom = v->route.stage_start.zoom;
      v->pan_x = v->route.stage_start.pan_x;
      v->pan_y = v->route.stage_start.pan_y;
    }
    v->stage_zoom = v->zoom;
    v->input_pan_x = v->pan_x;
    v->input_pan_y = v->pan_y;
  }
  if (v->stage == 0 || v->stage == 1 || v->stage == 4)
    g_assert_cmpfloat_with_epsilon(v->zoom, v->initial_zoom, 1e-9);
  gint64 time = gdk_frame_clock_get_frame_time(clock);
  if (v->previous_tick)
    v->intervals[v->frames - 1] = (time - v->previous_tick) / 1000.;
  v->previous_tick = time;

  double position = (now - v->input_started) * 60. / G_USEC_PER_SEC;
  double previous_zoom = v->zoom, previous_x = v->pan_x, previous_y = v->pan_y;
  if (v->canonical) {
    double u =
        CLAMP((now - v->input_started) / BENCH_CANONICAL_STAGE_US, 0.0, 1.0);
    BenchCamera cam = bench_route_eval(
        v->stage, v->initial_zoom, v->origin_x, v->origin_y,
        v->route.stage0_w, v->route.stage0_h, v->width, v->height,
        g_getenv("SIDESKETCH_BENCH_LONG_PAN") != NULL, u);
    v->zoom = cam.zoom;
    v->pan_x = cam.pan_x;
    v->pan_y = cam.pan_y;
    bench_route_record_progress(&v->route, u, cam);
    if (v->zoom != previous_zoom) {
      viewer_changed(v);
      viewer_refresh(v);
    } else {
      if (v->stage == 0 || v->stage == 1 || v->stage == 4 ||
          v->pan_x != previous_x || v->pan_y != previous_y)
        viewer_changed(v);
      gtk_widget_queue_draw(v->area);
    }
  } else if (v->stage == 0 || v->stage == 1 || v->stage == 4) {
    double dx = g_getenv("SIDESKETCH_BENCH_LONG_PAN") ? 32 : .8,
           dy = g_getenv("SIDESKETCH_BENCH_LONG_PAN") ? 8 : .6;
    if (short_run) {
      double phase = fmod(position, 80), distance = MIN(phase, 80 - phase);
      v->pan_x = v->input_pan_x + distance * dx;
      v->pan_y = v->input_pan_y + distance * dy;
    } else {
      v->pan_x += v->frames % 80 < 40 ? dx : -dx;
      v->pan_y += v->frames % 80 < 40 ? dy : -dy;
    }
    viewer_changed(v);
    gtk_widget_queue_draw(v->area);
  } else if (short_run && (v->stage == 2 || v->stage == 3)) {
    double phase = fmod(position, 32), exponent;
    if (v->stage == 2)
      exponent = MIN(phase, 32 - phase);
    else
      exponent = phase < 16 ? MIN(phase, 6) : 6 - MIN(phase - 16, 6);
    double target = CLAMP(v->stage_zoom * pow(v->stage == 2 ? 1.2 : 1.15, exponent),
                          LD_MIN_ZOOM, LD_MAX_ZOOM);
    if (target != v->zoom)
      viewer_zoom_at(v, target, v->width / 2., v->height / 2.);
  } else if (v->stage == 2 || v->frames % 16 < 6) {
    double ratio = v->stage == 2 ? 1.2 : 1.15;
    viewer_zoom_at(v, v->zoom * (v->frames % 32 < 16 ? ratio : 1 / ratio),
                   v->width / 2., v->height / 2.);
  } else {
    gtk_widget_queue_draw(v->area);
  }
  gboolean moved = v->zoom != previous_zoom || v->pan_x != previous_x ||
                   v->pan_y != previous_y;
  v->camera_updates += moved;
  gint64 index = gdk_frame_clock_get_frame_counter(clock) - v->first_input_frame;
  if (index >= 0 && index < VIEWER_SAMPLES)
    v->moving_frames[index] = moved ? 2 : 1;
  v->frames++;
  return G_SOURCE_CONTINUE;
}

static gboolean start_measurement(gpointer data) {
  ViewerApp *v = data;
  if (!v->window || !v->area)
    return G_SOURCE_REMOVE;
  if (g_getenv("SIDESKETCH_BENCH_X"))
    v->origin_x = g_ascii_strtod(g_getenv("SIDESKETCH_BENCH_X"), NULL);
  if (g_getenv("SIDESKETCH_BENCH_Y"))
    v->origin_y = g_ascii_strtod(g_getenv("SIDESKETCH_BENCH_Y"), NULL);
  if (g_getenv("SIDESKETCH_BENCH_ZOOM"))
    v->initial_zoom = g_ascii_strtod(g_getenv("SIDESKETCH_BENCH_ZOOM"), NULL);
  v->zoom = v->initial_zoom;
  v->pan_x = -v->origin_x * v->zoom;
  v->pan_y = -v->origin_y * v->zoom;
  v->bench_measured = TRUE;
  viewer_refresh(v);
  GdkFrameClock *clock = gtk_widget_get_frame_clock(v->area);
  if (clock)
    g_signal_connect(clock, "after-paint", G_CALLBACK(after_paint), v);
  v->ready_at = g_get_monotonic_time() + 2000000;
  gtk_widget_add_tick_callback(v->area, bench_tick, v, NULL);
  return G_SOURCE_REMOVE;
}

static void on_drag_begin(GtkGestureDrag *g, double sx, double sy, gpointer data) {
  ViewerApp *v = data;
  v->drag_pan_x = v->pan_x;
  v->drag_pan_y = v->pan_y;
}

static void on_drag_update(GtkGestureDrag *g, double dx, double dy,
                           gpointer data) {
  ViewerApp *v = data;
  v->pan_x = v->drag_pan_x + dx;
  v->pan_y = v->drag_pan_y + dy;
  viewer_changed(v);
  viewer_refresh(v);
}

static void on_motion(GtkEventControllerMotion *ctrl, double x, double y,
                      gpointer data) {
  ViewerApp *v = data;
  v->mouse_x = x;
  v->mouse_y = y;
}

static gboolean on_scroll(GtkEventControllerScroll *ctrl, double dx, double dy,
                          gpointer data) {
  ViewerApp *v = data;
  double cx = v->mouse_x > 0 ? v->mouse_x : v->width / 2.;
  double cy = v->mouse_y > 0 ? v->mouse_y : v->height / 2.;
  double factor = pow(1.15, -dy);
  viewer_zoom_at(v, v->zoom * factor, cx, cy);
  return TRUE;
}

static gboolean on_key(GtkEventControllerKey *ctrl, guint keyval, guint keycode,
                       GdkModifierType state, gpointer data) {
  ViewerApp *v = data;
  if (keyval == GDK_KEY_0 || keyval == GDK_KEY_KP_0) {
    viewer_fit(v);
    return TRUE;
  }
  if (keyval == GDK_KEY_plus || keyval == GDK_KEY_equal) {
    viewer_zoom_at(v, v->zoom * 1.2, v->width / 2., v->height / 2.);
    return TRUE;
  }
  if (keyval == GDK_KEY_minus) {
    viewer_zoom_at(v, v->zoom / 1.2, v->width / 2., v->height / 2.);
    return TRUE;
  }
  if (keyval == GDK_KEY_g) {
    v->grid = !v->grid;
    viewer_refresh(v);
    return TRUE;
  }
  if (keyval == GDK_KEY_t) {
    v->light = !v->light;
    viewer_refresh(v);
    return TRUE;
  }
  if (keyval == GDK_KEY_f) {
    if (window_is_fullscreen(v))
      gtk_window_unfullscreen(GTK_WINDOW(v->window));
    else
      gtk_window_fullscreen(GTK_WINDOW(v->window));
    return TRUE;
  }
  if (keyval == GDK_KEY_q || keyval == GDK_KEY_Escape) {
    viewer_stop_timers(v);
    gtk_window_destroy(GTK_WINDOW(v->window));
    v->window = NULL;
    v->area = NULL;
    g_main_loop_quit(v->loop);
    return TRUE;
  }
  return FALSE;
}

static gboolean on_close_request(GtkWindow *window, gpointer data) {
  ViewerApp *v = data;
  viewer_stop_timers(v);
  v->window = NULL;
  v->area = NULL;
  g_main_loop_quit(v->loop);
  return FALSE;
}

static void on_area_resize(GtkDrawingArea *area, int width, int height,
                           gpointer data) {
  (void)area;
  ViewerApp *v = data;
  if (v->have_area_alloc &&
      (width != v->prev_area_w || height != v->prev_area_h)) {
    double world_cx = (v->prev_area_w / 2. - v->pan_x) / v->zoom;
    double world_cy = (v->prev_area_h / 2. - v->pan_y) / v->zoom;
    v->pan_x = width / 2. - world_cx * v->zoom;
    v->pan_y = height / 2. - world_cy * v->zoom;
    v->prev_area_w = width;
    v->prev_area_h = height;
  } else {
    v->prev_area_w = width;
    v->prev_area_h = height;
    v->have_area_alloc = TRUE;
  }
}

static gboolean parse_bench_canvas(const char *env_name, int *w, int *h) {
  const char *val = g_getenv(env_name);
  if (!val || !*val)
    return FALSE;
  int parsed_w = 0, parsed_h = 0;
  if (sscanf(val, "%dx%d", &parsed_w, &parsed_h) != 2 || parsed_w <= 0 ||
      parsed_h <= 0)
    return FALSE;
  *w = parsed_w;
  *h = parsed_h;
  return TRUE;
}

static gboolean initial_fit_cb(gpointer data) {
  ViewerApp *v = data;
  if (!v->bench_measured && v->area)
    viewer_fit(v);
  return G_SOURCE_REMOVE;
}

int main(int argc, char **argv) {
  gint64 launched = g_get_monotonic_time();
  if (argc != 2) {
    g_printerr("Usage: %s <drawing.ldv.json>\n", argv[0]);
    return 2;
  }

  gtk_init();
  g_object_set(gtk_settings_get_default(), "gtk-enable-animations", FALSE,
               NULL);

  ViewerApp app = {0};
  app.launched = launched;
  app.zoom = 1.0;
  app.grid = TRUE;
  app.light = g_getenv("SIDESKETCH_BENCH_LIGHT") != NULL;
  app.last_frame = -1;
  app.origin_x = 10291.532362621145;
  app.origin_y = 7372.7023196963728;
  app.initial_zoom = .43383773466456316;
  app.frame_limit = 90;
  app.stage_limit = 5;

  app.doc = doc_new("GTK4 Viewer");
  GError *error = NULL;
  if (!doc_load(app.doc, argv[1], &error)) {
    g_printerr("Failed to open %s: %s\n", argv[1],
               error ? error->message : "unknown error");
    g_clear_error(&error);
    doc_free(app.doc);
    return 1;
  }

  app.loop = g_main_loop_new(NULL, FALSE);
  app.window = gtk_window_new();
  gtk_window_set_default_size(GTK_WINDOW(app.window), 1280, 800);
  gtk_widget_set_size_request(app.window, 640, 480);
  gtk_window_set_title(GTK_WINDOW(app.window), "SideSketch GTK4 Viewer");

  app.area = gtk_drawing_area_new();
  int bench_s0_w = 0, bench_s0_h = 0;
  gboolean has_s0 =
      parse_bench_canvas("SIDESKETCH_BENCH_CANVAS_STAGE0", &bench_s0_w,
                         &bench_s0_h);
  gboolean has_fs =
      parse_bench_canvas("SIDESKETCH_BENCH_CANVAS_FS", &app.bench_fs_w,
                         &app.bench_fs_h);
  if (has_s0 || has_fs) {
    gtk_widget_set_hexpand(app.area, FALSE);
    gtk_widget_set_vexpand(app.area, FALSE);
    gtk_widget_set_halign(app.area, GTK_ALIGN_START);
    gtk_widget_set_valign(app.area, GTK_ALIGN_END);
    if (has_s0)
      gtk_widget_set_size_request(app.area, bench_s0_w, bench_s0_h);
  } else {
    gtk_widget_set_hexpand(app.area, TRUE);
    gtk_widget_set_vexpand(app.area, TRUE);
  }
  gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(app.area), draw_scene, &app,
                                 NULL);
  g_signal_connect(app.area, "resize", G_CALLBACK(on_area_resize), &app);
  gtk_window_set_child(GTK_WINDOW(app.window), app.area);

  GtkGesture *drag = gtk_gesture_drag_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(drag), 0);
  g_signal_connect(drag, "drag-begin", G_CALLBACK(on_drag_begin), &app);
  g_signal_connect(drag, "drag-update", G_CALLBACK(on_drag_update), &app);
  gtk_widget_add_controller(app.area, GTK_EVENT_CONTROLLER(drag));

  GtkEventController *motion = gtk_event_controller_motion_new();
  g_signal_connect(motion, "motion", G_CALLBACK(on_motion), &app);
  gtk_widget_add_controller(app.area, motion);

  GtkEventController *scroll =
      gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_VERTICAL);
  g_signal_connect(scroll, "scroll", G_CALLBACK(on_scroll), &app);
  gtk_widget_add_controller(app.area, scroll);

  GtkEventController *key = gtk_event_controller_key_new();
  g_signal_connect(key, "key-pressed", G_CALLBACK(on_key), &app);
  gtk_widget_add_controller(app.window, key);

  g_signal_connect(app.window, "close-request", G_CALLBACK(on_close_request),
                   &app);

  if (g_getenv("SIDESKETCH_BENCH_OUTPUT")) {
    app.bench = TRUE;
    app.canonical = g_getenv("SIDESKETCH_BENCH_CANONICAL") != NULL;
    app.reports = json_array_new();
    app.timings =
        g_ptr_array_new_with_free_func((GDestroyNotify)gdk_frame_timings_unref);
    g_timeout_add(1400, start_measurement, &app);
  }
  g_timeout_add(100, initial_fit_cb, &app);

  gtk_window_present(GTK_WINDOW(app.window));
  g_main_loop_run(app.loop);

  viewer_stop_timers(&app);
  if (app.timings)
    g_ptr_array_unref(app.timings);
  if (app.reports)
    json_array_unref(app.reports);
  g_free(app.renderer_name);
  if (app.scene)
    scene_cache_free(app.scene);
  doc_free(app.doc);
  g_main_loop_unref(app.loop);
  return 0;
}
