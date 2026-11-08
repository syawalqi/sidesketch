#include "ld.h"

/* Navigation owns its sources. No polling source survives a complete viewport;
 * a tick requests another frame only while a resumable patch needs work. */
static gboolean settle_view(gpointer data) {
  App *a = data;
  a->view_timer = 0;
  gtk_widget_queue_draw(a->area);
  return G_SOURCE_REMOVE;
}
void app_navigation_changed(App *a) {
  gint64 now = g_get_monotonic_time();
  a->last_activity = a->navigation.last_motion = now;
  GSource *source = a->view_timer
                        ? g_main_context_find_source_by_id(NULL, a->view_timer)
                        : NULL;
  if (source)
    g_source_set_ready_time(source, now + 100000);
  else
    a->view_timer = g_timeout_add(100, settle_view, a);
}
gboolean app_navigation_approximate(App *a) {
  return a->view_timer || a->dragging;
}
static gboolean refine_frame(GtkWidget *widget, GdkFrameClock *clock,
                             gpointer data) {
  App *a = data;
  gint64 frame = gdk_frame_clock_get_frame_counter(clock);
  if (a->navigation.last_frame == frame)
    return G_SOURCE_CONTINUE;
  a->navigation.last_frame = frame;
  gint64 start = g_get_monotonic_time();
  gint64 budget = app_navigation_approximate(a) ? 1500 : 4000;
  if (!app_navigation_approximate(a) && a->navigation.last_motion &&
      start - a->navigation.last_motion >= 200000)
    budget = 8000;
  gboolean changed;
  gboolean pending =
      scene_cache_step(a->scene, a->doc, start + budget, &changed);
  gint64 elapsed = g_get_monotonic_time() - start;
  a->navigation.stats.slices++;
  a->navigation.stats.work_us += elapsed;
  a->navigation.stats.max_slice_us =
      MAX(a->navigation.stats.max_slice_us, elapsed);
  if (changed) {
    GdkRectangle damage;
    if (scene_cache_damage(a->scene, a->zoom, a->pan_x, a->pan_y, a->width,
                           a->height, &damage))
      gtk_widget_queue_draw_area(a->area, damage.x, damage.y, damage.width,
                                 damage.height);
    else
      gtk_widget_queue_draw(a->area);
  }
  if (pending)
    return G_SOURCE_CONTINUE;
  a->raster_timer = 0;
  if (changed)
    app_schedule_cleanup(a);
  return G_SOURCE_REMOVE;
}
void app_navigation_schedule(App *a) {
  if (!a->raster_timer && gtk_widget_get_mapped(a->area) &&
      scene_cache_pending(a->scene))
    a->raster_timer =
        gtk_widget_add_tick_callback(a->area, refine_frame, a, NULL);
}
void app_navigation_stop(App *a) {
  if (a->view_timer) {
    g_source_remove(a->view_timer);
    a->view_timer = 0;
  }
  if (a->raster_timer) {
    gtk_widget_remove_tick_callback(a->area, a->raster_timer);
    a->raster_timer = 0;
  }
}
static void navigation_unmap(GtkWidget *widget, gpointer data) {
  app_navigation_stop(data);
}
static void navigation_map(GtkWidget *widget, gpointer data) {
  gtk_widget_queue_draw(widget);
}
void app_navigation_init(App *a) {
  a->navigation.last_frame = -1;
  g_signal_connect(a->area, "unmap", G_CALLBACK(navigation_unmap), a);
  g_signal_connect(a->area, "map", G_CALLBACK(navigation_map), a);
}
void app_navigation_refresh(App *a) {
  if (a->zoom_label) {
    char text[40];
    g_snprintf(text, sizeof text, a->zoom < .01 ? "%.3g%%" : "%.0f%%",
               a->zoom * 100);
    if (g_strcmp0(gtk_label_get_text(GTK_LABEL(a->zoom_label)), text))
      gtk_label_set_text(GTK_LABEL(a->zoom_label), text);
  }
}
void app_navigation_zoom_at(App *a, double zoom, double x, double y) {
  if (a->playing || a->dragging || isnan(zoom))
    return;
  zoom = CLAMP(zoom, LD_MIN_ZOOM, LD_MAX_ZOOM);
  if (zoom == a->zoom)
    return;
  double wx = (x - a->pan_x) / a->zoom, wy = (y - a->pan_y) / a->zoom;
  a->zoom = zoom;
  a->pan_x = x - wx * zoom;
  a->pan_y = y - wy * zoom;
  app_navigation_changed(a);
  app_navigation_refresh(a);
  gtk_widget_queue_draw(a->area);
}
void app_navigation_finish_pan(App *a) {
  if (!a->panning)
    return;
  a->panning = FALSE;
  /* Release is not movement: keep the original settle deadline and avoid
   * replacing an already sharp stationary viewport with a coarse one. */
  gtk_widget_queue_draw(a->area);
}
void app_fit(App *a) {
  if (a->playing)
    return;
  double x, y, w, h;
  doc_bounds(a->doc, &x, &y, &w, &h);
  int width = a->width > 0 ? a->width : 640;
  int height = a->height > 0 ? a->height : 400;
  double left = MIN(a->appearance && gtk_widget_get_visible(a->appearance) ? 280 : 50,
                    width * .35);
  double top = MIN(100, height * .2);
  double available_w = MAX(1, width - left - MIN(80, width * .1));
  double available_h = MAX(1, height - top - MIN(80, height * .15));
  a->zoom = CLAMP(MIN(available_w / (w + 60), available_h / (h + 60)),
                  LD_MIN_ZOOM, LD_MAX_ZOOM);
  if (!a->doc->shapes->len)
    a->zoom = 1;
  a->pan_x = left + available_w / 2 - (x + w / 2) * a->zoom;
  a->pan_y = top + available_h / 2 - (y + h / 2) * a->zoom;
  app_refresh(a);
}
NavigationStats app_navigation_stats(App *a) { return a->navigation.stats; }
void app_navigation_reset_stats(App *a) {
  a->navigation.stats = (NavigationStats){0};
}
