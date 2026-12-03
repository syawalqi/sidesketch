#include "ld.h"
#include "xdg-shell-client-protocol.h"
#include <errno.h>
#include <fcntl.h>
#include <glib-unix.h>
#include <linux/input-event-codes.h>
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wayland-cursor.h>
#include <xkbcommon/xkbcommon.h>

typedef struct {
  struct wl_buffer *buffer;
  void *data;
  size_t size;
  int width, height, stride;
  gboolean busy;
} ShmBuf;

typedef struct {
  const char *id;
  const char *label;
  double x, y, w, h;
} HudButton;

typedef struct {
  App app;
  struct wl_display *display;
  struct wl_registry *registry;
  struct wl_compositor *compositor;
  struct wl_shm *shm;
  struct xdg_wm_base *wm_base;
  struct wl_seat *seat;
  struct wl_pointer *pointer;
  struct wl_keyboard *keyboard;
  struct wl_surface *surface;
  struct xdg_surface *xdg_surface;
  struct xdg_toplevel *xdg_toplevel;
  struct wl_callback *frame_cb;

  struct wl_cursor_theme *cursor_theme;
  struct wl_surface *cursor_surface;
  struct wl_cursor *cursor_default;
  struct wl_cursor *cursor_crosshair;
  struct wl_cursor *cursor_grabbing;
  uint32_t pointer_enter_serial;

  struct xkb_context *xkb_ctx;
  struct xkb_keymap *xkb_keymap;
  struct xkb_state *xkb_state;
  gboolean mod_ctrl, mod_shift;

  ShmBuf bufs[2];
  int scale;
  gboolean configured, dirty, frame_pending, light, should_quit;
  char *status_msg;
  guint status_timer;

  double drag_start_wx, drag_start_wy;
  double drag_dx, drag_dy;
  gboolean pointer_down;
  uint32_t down_button;

  HudButton buttons[5];
  int button_count;
  int hover_btn;
} Viewer;

static Viewer *G_V = NULL;

static void viewer_request_redraw(Viewer *v);
static void viewer_update_title(Viewer *v);

static void shm_buf_destroy(ShmBuf *b) {
  if (b->buffer) {
    wl_buffer_destroy(b->buffer);
    b->buffer = NULL;
  }
  if (b->data && b->data != MAP_FAILED) {
    munmap(b->data, b->size);
    b->data = NULL;
  }
  b->size = 0;
  b->width = b->height = b->stride = 0;
  b->busy = FALSE;
}

static void buffer_release(void *data, struct wl_buffer *buffer) {
  (void)buffer;
  ShmBuf *b = data;
  b->busy = FALSE;
}

static const struct wl_buffer_listener buffer_listener = {
    .release = buffer_release,
};

static gboolean shm_buf_ensure(Viewer *v, ShmBuf *b, int pw, int ph) {
  if (b->buffer && b->width == pw && b->height == ph)
    return TRUE;
  shm_buf_destroy(b);
  int stride = pw * 4;
  size_t size = (size_t)stride * (size_t)ph;
  int fd = memfd_create("sidesketch-viewer", MFD_CLOEXEC);
  if (fd < 0)
    return FALSE;
  if (ftruncate(fd, (off_t)size) < 0) {
    close(fd);
    return FALSE;
  }
  void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (data == MAP_FAILED) {
    close(fd);
    return FALSE;
  }
  struct wl_shm_pool *pool = wl_shm_create_pool(v->shm, fd, (int)size);
  b->buffer =
      wl_shm_pool_create_buffer(pool, 0, pw, ph, stride, WL_SHM_FORMAT_ARGB8888);
  wl_shm_pool_destroy(pool);
  close(fd);
  if (!b->buffer) {
    munmap(data, size);
    return FALSE;
  }
  wl_buffer_add_listener(b->buffer, &buffer_listener, b);
  b->data = data;
  b->size = size;
  b->width = pw;
  b->height = ph;
  b->stride = stride;
  b->busy = FALSE;
  return TRUE;
}

static void viewer_set_status(Viewer *v, const char *msg) {
  g_free(v->status_msg);
  v->status_msg = msg ? g_strdup(msg) : NULL;
  viewer_request_redraw(v);
}

static void viewer_set_cursor(Viewer *v, struct wl_cursor *cur) {
  if (!v->pointer || !v->cursor_surface || !cur || !cur->image_count)
    return;
  struct wl_cursor_image *img = cur->images[0];
  struct wl_buffer *buf = wl_cursor_image_get_buffer(img);
  if (!buf)
    return;
  wl_pointer_set_cursor(v->pointer, v->pointer_enter_serial, v->cursor_surface,
                        (int)img->hotspot_x, (int)img->hotspot_y);
  wl_surface_attach(v->cursor_surface, buf, 0, 0);
  wl_surface_damage_buffer(v->cursor_surface, 0, 0, (int)img->width,
                           (int)img->height);
  wl_surface_commit(v->cursor_surface);
}

static void viewer_refresh_cursor(Viewer *v) {
  if (v->app.panning)
    viewer_set_cursor(v, v->cursor_grabbing ? v->cursor_grabbing
                                            : v->cursor_default);
  else if (v->app.tool && !strcmp(v->app.tool, "freehand"))
    viewer_set_cursor(v, v->cursor_crosshair ? v->cursor_crosshair
                                             : v->cursor_default);
  else
    viewer_set_cursor(v, v->cursor_default);
}

static double screen_to_world_x(App *a, double sx) {
  return (sx - a->pan_x) / a->zoom;
}

static double screen_to_world_y(App *a, double sy) {
  return (sy - a->pan_y) / a->zoom;
}

static void viewer_zoom_at(Viewer *v, double new_zoom, double sx, double sy) {
  App *a = &v->app;
  new_zoom = CLAMP(new_zoom, LD_MIN_ZOOM, LD_MAX_ZOOM);
  double wx = screen_to_world_x(a, sx);
  double wy = screen_to_world_y(a, sy);
  a->zoom = new_zoom;
  a->pan_x = CLAMP(sx - wx * a->zoom, -LD_MAX_CAMERA, LD_MAX_CAMERA);
  a->pan_y = CLAMP(sy - wy * a->zoom, -LD_MAX_CAMERA, LD_MAX_CAMERA);
  viewer_request_redraw(v);
}

static gboolean autosave_cb(gpointer data) {
  Viewer *v = data;
  v->app.save_timer = 0;
  app_save(&v->app);
  return G_SOURCE_REMOVE;
}

static void schedule_autosave(Viewer *v) {
  if (v->app.save_timer)
    g_source_remove(v->app.save_timer);
  v->app.save_timer = g_timeout_add(500, autosave_cb, v);
}

static gboolean cleanup_cb(gpointer data) {
  Viewer *v = data;
  v->app.cleanup_timer = 0;
  malloc_trim(0);
  return G_SOURCE_REMOVE;
}

/* --- Bridge / App callbacks required by src/bridge.c --- */

const char *prototype_active(App *a) {
  (void)a;
  return NULL;
}

gboolean ui_start_is_visible(App *a) {
  (void)a;
  return FALSE;
}

void app_schedule_cleanup(App *a) {
  if (!a)
    return;
  if (a->cleanup_timer)
    g_source_remove(a->cleanup_timer);
  a->cleanup_timer = g_timeout_add(3000, cleanup_cb, G_V);
}

void app_fit(App *a) {
  if (!a || !a->doc)
    return;
  double x, y, w, h;
  doc_bounds(a->doc, &x, &y, &w, &h);
  int vw = MAX(a->width, 320);
  int vh = MAX(a->height, 240);
  if (a->doc->shapes->len == 0) {
    a->zoom = 1.0;
    a->pan_x = vw / 2.0;
    a->pan_y = vh / 2.0;
  } else {
    double pad = 48.0;
    double zx = (vw - pad * 2) / MAX(w, 1.0);
    double zy = (vh - pad * 2) / MAX(h, 1.0);
    a->zoom = CLAMP(MIN(zx, zy), LD_MIN_ZOOM, 2.0);
    a->pan_x = vw / 2.0 - (x + w / 2.0) * a->zoom;
    a->pan_y = vh / 2.0 - (y + h / 2.0) * a->zoom;
  }
  if (G_V)
    viewer_request_redraw(G_V);
}

void app_refresh(App *a) {
  (void)a;
  if (!G_V)
    return;
  viewer_update_title(G_V);
  viewer_request_redraw(G_V);
}

void app_reveal_editor(App *a, gboolean fit_or_explicit) {
  if (fit_or_explicit)
    app_fit(a);
  if (G_V)
    viewer_request_redraw(G_V);
}

gboolean app_save(App *a) {
  if (!a || !a->doc || !a->doc->path)
    return FALSE;
  GError *err = NULL;
  if (!doc_save(a->doc, &err)) {
    a->save_failed = TRUE;
    if (G_V)
      viewer_set_status(G_V, err ? err->message : "Save failed");
    g_clear_error(&err);
    return FALSE;
  }
  a->save_failed = FALSE;
  if (G_V) {
    viewer_set_status(G_V, NULL);
    viewer_update_title(G_V);
    viewer_request_redraw(G_V);
  }
  return TRUE;
}

void app_changed(App *a, const char *actor) {
  if (!a || !G_V)
    return;
  g_free(a->last_actor);
  a->last_actor = g_strdup(actor ? actor : "human");
  /* Prune deleted IDs from selection. */
  if (a->selection && a->doc) {
    GHashTableIter it;
    gpointer k;
    g_hash_table_iter_init(&it, a->selection);
    while (g_hash_table_iter_next(&it, &k, NULL)) {
      if (!doc_find(a->doc, k))
        g_hash_table_iter_remove(&it);
    }
  }
  if (a->bridge)
    bridge_changed(a->bridge, "changed", a->last_actor);
  schedule_autosave(G_V);
  app_schedule_cleanup(a);
  viewer_update_title(G_V);
  viewer_request_redraw(G_V);
}

gboolean app_apply(App *a, JsonArray *commands, const char *actor,
                   GError **error) {
  if (!doc_apply(a->doc, commands, actor, error))
    return FALSE;
  app_changed(a, actor);
  return TRUE;
}

/* --- Drawing --- */

static void draw_rounded_rect(cairo_t *cr, double x, double y, double w,
                              double h, double r) {
  r = MIN(r, MIN(w, h) / 2.0);
  cairo_new_sub_path(cr);
  cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2, 0);
  cairo_arc(cr, x + w - r, y + h - r, r, 0, G_PI / 2);
  cairo_arc(cr, x + r, y + h - r, r, G_PI / 2, G_PI);
  cairo_arc(cr, x + r, y + r, r, G_PI, 3 * G_PI / 2);
  cairo_close_path(cr);
}

static void draw_hud(Viewer *v, cairo_t *cr) {
  App *a = &v->app;
  gboolean light = v->light;

  const char *labels[5] = {"Select (V)", "Draw (D)", "Fit (F)",
                           light ? "Dark (T)" : "Light (T)", "Save"};
  const char *ids[5] = {"select", "freehand", "fit", "theme", "save"};

  PangoLayout *layout = pango_cairo_create_layout(cr);
  PangoFontDescription *desc =
      pango_font_description_from_string("Sans Medium 9.5");
  pango_layout_set_font_description(layout, desc);

  double pad_x = 10.0, gap = 4.0, btn_h = 26.0;
  double cur_x = 12.0, bar_y = 10.0;

  double widths[5];
  double total_w = 8.0;
  for (int i = 0; i < 5; i++) {
    pango_layout_set_text(layout, labels[i], -1);
    int tw, th;
    pango_layout_get_pixel_size(layout, &tw, &th);
    widths[i] = tw + pad_x * 2;
    total_w += widths[i] + gap;
  }

  /* Zoom + state readout */
  char info[128];
  const char *state_tag =
      v->status_msg ? v->status_msg : (a->doc->dirty ? "unsaved" : "saved");
  snprintf(info, sizeof info, "%d%% · %u obj · %s",
           (int)lround(a->zoom * 100.0), a->doc->shapes->len, state_tag);
  pango_layout_set_text(layout, info, -1);
  int info_w, info_h;
  pango_layout_get_pixel_size(layout, &info_w, &info_h);
  total_w += info_w + 18.0;

  /* Translucent pill container */
  draw_rounded_rect(cr, cur_x - 4, bar_y - 4, total_w, btn_h + 8, 9.0);
  if (light)
    cairo_set_source_rgba(cr, 0.96, 0.97, 0.99, 0.90);
  else
    cairo_set_source_rgba(cr, 0.11, 0.14, 0.18, 0.88);
  cairo_fill_preserve(cr);
  if (light)
    cairo_set_source_rgba(cr, 0.72, 0.77, 0.84, 0.9);
  else
    cairo_set_source_rgba(cr, 0.30, 0.36, 0.45, 0.75);
  cairo_set_line_width(cr, 1.0);
  cairo_stroke(cr);

  v->button_count = 5;
  double x = cur_x;
  for (int i = 0; i < 5; i++) {
    v->buttons[i] = (HudButton){ids[i], labels[i], x, bar_y, widths[i], btn_h};
    gboolean active =
        (i == 0 && a->tool && !strcmp(a->tool, "select")) ||
        (i == 1 && a->tool && !strcmp(a->tool, "freehand"));
    gboolean hover = (v->hover_btn == i);

    if (active) {
      draw_rounded_rect(cr, x, bar_y, widths[i], btn_h, 6.0);
      cairo_set_source_rgba(cr, 0.24, 0.52, 0.96, 0.92);
      cairo_fill(cr);
    } else if (hover) {
      draw_rounded_rect(cr, x, bar_y, widths[i], btn_h, 6.0);
      if (light)
        cairo_set_source_rgba(cr, 0.85, 0.89, 0.95, 0.9);
      else
        cairo_set_source_rgba(cr, 0.22, 0.27, 0.35, 0.9);
      cairo_fill(cr);
    }

    pango_layout_set_text(layout, labels[i], -1);
    int tw, th;
    pango_layout_get_pixel_size(layout, &tw, &th);
    if (active)
      cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
    else if (light)
      cairo_set_source_rgb(cr, 0.12, 0.16, 0.22);
    else
      cairo_set_source_rgb(cr, 0.88, 0.92, 0.97);
    cairo_move_to(cr, x + (widths[i] - tw) / 2.0, bar_y + (btn_h - th) / 2.0);
    pango_cairo_show_layout(cr, layout);
    x += widths[i] + gap;
  }

  /* Info text */
  pango_layout_set_text(layout, info, -1);
  if (light)
    cairo_set_source_rgba(cr, 0.30, 0.36, 0.44, 0.95);
  else
    cairo_set_source_rgba(cr, 0.62, 0.69, 0.78, 0.95);
  cairo_move_to(cr, x + 8.0, bar_y + (btn_h - info_h) / 2.0);
  pango_cairo_show_layout(cr, layout);

  pango_font_description_free(desc);
  g_object_unref(layout);
}

static void viewer_render(Viewer *v) {
  if (!v->configured || !v->shm || v->app.width <= 0 || v->app.height <= 0)
    return;

  ShmBuf *b = !v->bufs[0].busy ? &v->bufs[0]
              : !v->bufs[1].busy ? &v->bufs[1]
                                 : NULL;
  if (!b)
    return;

  int scale = MAX(1, v->scale);
  int pw = v->app.width * scale;
  int ph = v->app.height * scale;
  if (!shm_buf_ensure(v, b, pw, ph))
    return;

  cairo_surface_t *surf = cairo_image_surface_create_for_data(
      b->data, CAIRO_FORMAT_ARGB32, pw, ph, b->stride);
  cairo_surface_set_device_scale(surf, scale, scale);
  cairo_t *cr = cairo_create(surf);

  App *a = &v->app;
  const char *bg_hex = v->light ? "#f5f7fb" : "#191e26";
  if (v->light)
    cairo_set_source_rgb(cr, 0.961, 0.969, 0.984);
  else
    cairo_set_source_rgb(cr, 0.098, 0.118, 0.149);
  cairo_paint(cr);
  render_background(cr, bg_hex);

  if (a->scene) {
    scene_cache_set_light(a->scene, v->light);
    scene_cache_set_target_scale(a->scene, scale);
    scene_cache_set_interactive(a->scene, a->panning || a->dragging);
    GHashTable *hidden =
        (a->dragging && a->drag_kind == 1) ? a->selection : NULL;
    scene_cache_paint(a->scene, cr, a->doc, hidden, a->zoom, a->pan_x, a->pan_y,
                      a->width, a->height, FALSE, a->grid);
  } else {
    if (a->grid)
      draw_grid(cr, a->width, a->height, a->zoom, a->pan_x, a->pan_y);
    cairo_save(cr);
    cairo_translate(cr, a->pan_x, a->pan_y);
    cairo_scale(cr, a->zoom, a->zoom);
    draw_document(cr, a->doc);
    cairo_restore(cr);
  }

  /* World-space overlays: dragged shapes, live draw preview, selection, agent */
  cairo_save(cr);
  cairo_translate(cr, a->pan_x, a->pan_y);
  cairo_scale(cr, a->zoom, a->zoom);

  if (a->dragging && a->drag_kind == 1 && a->selection) {
    cairo_save(cr);
    cairo_translate(cr, v->drag_dx, v->drag_dy);
    for (guint i = 0; i < a->doc->shapes->len; i++) {
      Shape *s = a->doc->shapes->pdata[i];
      if (g_hash_table_contains(a->selection, s->id))
        draw_shape(cr, a->doc, s);
    }
    cairo_restore(cr);
  }

  if (a->preview)
    draw_shape(cr, a->doc, a->preview);

  /* Selection outlines */
  if (a->selection && g_hash_table_size(a->selection) > 0) {
    double pad = 4.0 / a->zoom;
    cairo_set_source_rgba(cr, 0.35, 0.65, 1.0, 0.95);
    cairo_set_line_width(cr, 1.5 / a->zoom);
    double ox = (a->dragging && a->drag_kind == 1) ? v->drag_dx : 0.0;
    double oy = (a->dragging && a->drag_kind == 1) ? v->drag_dy : 0.0;
    GHashTableIter it;
    gpointer k;
    g_hash_table_iter_init(&it, a->selection);
    while (g_hash_table_iter_next(&it, &k, NULL)) {
      Shape *s = doc_find(a->doc, k);
      if (!s)
        continue;
      double bx, by, bw, bh;
      shape_bounds(a->doc, s, &bx, &by, &bw, &bh);
      cairo_rectangle(cr, bx + ox - pad, by + oy - pad, bw + pad * 2,
                      bh + pad * 2);
      cairo_stroke(cr);
    }
  }

  /* Agent highlight */
  if (a->highlight) {
    Shape *hs = doc_find(a->doc, a->highlight);
    if (hs) {
      double bx, by, bw, bh;
      shape_bounds(a->doc, hs, &bx, &by, &bw, &bh);
      double pad = 6.0 / a->zoom;
      cairo_set_source_rgba(cr, 0.35, 0.85, 0.65, 0.95);
      cairo_set_line_width(cr, 2.0 / a->zoom);
      cairo_rectangle(cr, bx - pad, by - pad, bw + pad * 2, bh + pad * 2);
      cairo_stroke(cr);
    }
  }

  /* Agent presence cursor (active within last 4 seconds) */
  if (a->agent_actor && a->last_presence > 0 &&
      (g_get_monotonic_time() - a->last_presence) < 4 * G_USEC_PER_SEC) {
    double r = 5.0 / a->zoom;
    cairo_set_source_rgba(cr, 0.35, 0.85, 0.65, 0.95);
    cairo_arc(cr, a->agent_cursor.x, a->agent_cursor.y, r, 0, 2 * G_PI);
    cairo_fill(cr);
  }

  cairo_restore(cr);

  draw_hud(v, cr);

  cairo_destroy(cr);
  cairo_surface_destroy(surf);

  b->busy = TRUE;
  v->dirty = FALSE;
  wl_surface_set_buffer_scale(v->surface, scale);
  wl_surface_attach(v->surface, b->buffer, 0, 0);
  wl_surface_damage_buffer(v->surface, 0, 0, pw, ph);
  wl_surface_commit(v->surface);
  wl_display_flush(v->display);
}

static void frame_done(void *data, struct wl_callback *cb, uint32_t time);
static const struct wl_callback_listener frame_listener = {
    .done = frame_done,
};

static void frame_done(void *data, struct wl_callback *cb, uint32_t time) {
  (void)time;
  Viewer *v = data;
  wl_callback_destroy(cb);
  v->frame_cb = NULL;
  v->frame_pending = FALSE;
  if (v->dirty)
    viewer_render(v);
}

static void viewer_request_redraw(Viewer *v) {
  v->dirty = TRUE;
  if (!v->configured || !v->surface)
    return;
  if (!v->frame_pending) {
    v->frame_pending = TRUE;
    v->frame_cb = wl_surface_frame(v->surface);
    wl_callback_add_listener(v->frame_cb, &frame_listener, v);
    viewer_render(v);
  }
}

static void viewer_update_title(Viewer *v) {
  if (!v->xdg_toplevel || !v->app.doc)
    return;
  char *title = g_strdup_printf("%s%s — SideSketch Viewer",
                                v->app.doc->name ? v->app.doc->name : "Untitled",
                                v->app.doc->dirty ? " *" : "");
  xdg_toplevel_set_title(v->xdg_toplevel, title);
  g_free(title);
}

/* --- Tool actions --- */

static void viewer_set_tool(Viewer *v, const char *tool) {
  g_free(v->app.tool);
  v->app.tool = g_strdup(tool);
  if (v->app.preview) {
    shape_free(v->app.preview);
    v->app.preview = NULL;
  }
  v->app.dragging = FALSE;
  viewer_refresh_cursor(v);
  viewer_request_redraw(v);
}

static void viewer_delete_selection(Viewer *v) {
  App *a = &v->app;
  if (!a->selection || g_hash_table_size(a->selection) == 0)
    return;
  JsonArray *cmds = commands_new();
  GHashTableIter it;
  gpointer k;
  g_hash_table_iter_init(&it, a->selection);
  while (g_hash_table_iter_next(&it, &k, NULL)) {
    JsonNode *n = json_object_node();
    JsonObject *o = json_node_get_object(n);
    json_object_set_string_member(o, "op", "delete");
    json_object_set_string_member(o, "id", k);
    commands_add(cmds, n);
  }
  GError *err = NULL;
  if (!app_apply(a, cmds, "human", &err)) {
    viewer_set_status(v, err ? err->message : "Delete failed");
    g_clear_error(&err);
  }
  json_array_unref(cmds);
  g_hash_table_remove_all(a->selection);
  viewer_request_redraw(v);
}

static void viewer_undo(Viewer *v, gboolean redo) {
  GError *err = NULL;
  if (doc_undo(v->app.doc, redo, &err))
    app_changed(&v->app, "human");
  else
    g_clear_error(&err);
}

static int hud_hit(Viewer *v, double sx, double sy) {
  for (int i = 0; i < v->button_count; i++) {
    HudButton *b = &v->buttons[i];
    if (sx >= b->x && sx <= b->x + b->w && sy >= b->y && sy <= b->y + b->h)
      return i;
  }
  return -1;
}

static Shape *hit_top_shape(App *a, double wx, double wy) {
  double tol = 8.0 / a->zoom;
  for (gint i = (gint)a->doc->shapes->len - 1; i >= 0; i--) {
    Shape *s = a->doc->shapes->pdata[i];
    if (shape_hit(a->doc, s, wx, wy, tol))
      return s;
  }
  return NULL;
}

static void commit_drag_move(Viewer *v) {
  App *a = &v->app;
  if (fabs(v->drag_dx) < 1e-6 && fabs(v->drag_dy) < 1e-6)
    return;
  JsonArray *cmds = commands_new();
  GHashTableIter it;
  gpointer k;
  g_hash_table_iter_init(&it, a->selection);
  while (g_hash_table_iter_next(&it, &k, NULL)) {
    Shape *s = doc_find(a->doc, k);
    if (!s)
      continue;
    Shape *copy = shape_clone(s);
    copy->x += v->drag_dx;
    copy->y += v->drag_dy;
    if (copy->points) {
      for (guint j = 0; j < copy->points->len; j++) {
        Point *pt = &g_array_index(copy->points, Point, j);
        pt->x += v->drag_dx;
        pt->y += v->drag_dy;
      }
    }
    commands_add(cmds, command_update(copy));
    shape_free(copy);
  }
  GError *err = NULL;
  if (!app_apply(a, cmds, "human", &err)) {
    viewer_set_status(v, err ? err->message : "Move failed");
    g_clear_error(&err);
  }
  json_array_unref(cmds);
}

/* --- Wayland pointer / keyboard listeners --- */

static void ptr_enter(void *data, struct wl_pointer *ptr, uint32_t serial,
                      struct wl_surface *surface, wl_fixed_t sx,
                      wl_fixed_t sy) {
  (void)ptr;
  (void)surface;
  Viewer *v = data;
  v->pointer_enter_serial = serial;
  v->app.mouse_x = wl_fixed_to_double(sx);
  v->app.mouse_y = wl_fixed_to_double(sy);
  viewer_refresh_cursor(v);
}

static void ptr_leave(void *data, struct wl_pointer *ptr, uint32_t serial,
                      struct wl_surface *surface) {
  (void)ptr;
  (void)serial;
  (void)surface;
  Viewer *v = data;
  if (v->hover_btn != -1) {
    v->hover_btn = -1;
    viewer_request_redraw(v);
  }
}

static void ptr_motion(void *data, struct wl_pointer *ptr, uint32_t time,
                       wl_fixed_t sx, wl_fixed_t sy) {
  (void)ptr;
  (void)time;
  Viewer *v = data;
  App *a = &v->app;
  double mx = wl_fixed_to_double(sx);
  double my = wl_fixed_to_double(sy);
  a->mouse_x = mx;
  a->mouse_y = my;

  if (!v->pointer_down) {
    int h = hud_hit(v, mx, my);
    if (h != v->hover_btn) {
      v->hover_btn = h;
      viewer_request_redraw(v);
    }
    return;
  }

  if (a->panning) {
    a->pan_x = CLAMP(a->drag_pan_x + (mx - a->start_x), -LD_MAX_CAMERA,
                     LD_MAX_CAMERA);
    a->pan_y = CLAMP(a->drag_pan_y + (my - a->start_y), -LD_MAX_CAMERA,
                     LD_MAX_CAMERA);
    viewer_request_redraw(v);
    return;
  }

  double wx = screen_to_world_x(a, mx);
  double wy = screen_to_world_y(a, my);
  if (a->dragging && a->drag_kind == 1) {
    v->drag_dx = wx - v->drag_start_wx;
    v->drag_dy = wy - v->drag_start_wy;
    viewer_request_redraw(v);
  } else if (a->dragging && a->drag_kind == 2 && a->preview &&
             a->preview->points) {
    if (a->preview->points->len > 0) {
      Point last = g_array_index(a->preview->points, Point,
                                 a->preview->points->len - 1);
      double dist = hypot(wx - last.x, wy - last.y);
      if (dist * a->zoom < 2.5)
        return;
    }
    Point pt = {wx, wy};
    g_array_append_val(a->preview->points, pt);
    viewer_request_redraw(v);
  }
}

static void ptr_button(void *data, struct wl_pointer *ptr, uint32_t serial,
                       uint32_t time, uint32_t button, uint32_t state) {
  (void)ptr;
  (void)serial;
  (void)time;
  Viewer *v = data;
  App *a = &v->app;
  double mx = a->mouse_x, my = a->mouse_y;

  if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
    if (button == BTN_LEFT) {
      int h = hud_hit(v, mx, my);
      if (h >= 0) {
        const char *id = v->buttons[h].id;
        if (!strcmp(id, "select") || !strcmp(id, "freehand"))
          viewer_set_tool(v, id);
        else if (!strcmp(id, "fit"))
          app_fit(a);
        else if (!strcmp(id, "theme")) {
          v->light = !v->light;
          viewer_request_redraw(v);
        } else if (!strcmp(id, "save"))
          app_save(a);
        return;
      }
    }

    v->pointer_down = TRUE;
    v->down_button = button;
    a->start_x = mx;
    a->start_y = my;

    if (button == BTN_MIDDLE || button == BTN_RIGHT || a->space) {
      a->panning = TRUE;
      a->drag_pan_x = a->pan_x;
      a->drag_pan_y = a->pan_y;
      viewer_refresh_cursor(v);
      return;
    }

    if (button == BTN_LEFT) {
      double wx = screen_to_world_x(a, mx);
      double wy = screen_to_world_y(a, my);
      if (a->tool && !strcmp(a->tool, "freehand")) {
        if (a->preview)
          shape_free(a->preview);
        a->preview = shape_new("freehand", wx, wy, 0, 0);
        shape_string_set(&a->preview->stroke,
                         v->light ? "#1d4ed8" : "#83baff");
        a->preview->width = a->line_width;
        a->preview->points = g_array_new(FALSE, FALSE, sizeof(Point));
        Point pt = {wx, wy};
        g_array_append_val(a->preview->points, pt);
        a->dragging = TRUE;
        a->drag_kind = 2;
        viewer_request_redraw(v);
      } else {
        Shape *hit = hit_top_shape(a, wx, wy);
        if (hit) {
          if (v->mod_shift) {
            if (g_hash_table_contains(a->selection, hit->id))
              g_hash_table_remove(a->selection, hit->id);
            else
              g_hash_table_add(a->selection, g_strdup(hit->id));
          } else if (!g_hash_table_contains(a->selection, hit->id)) {
            g_hash_table_remove_all(a->selection);
            g_hash_table_add(a->selection, g_strdup(hit->id));
          }
          a->dragging = TRUE;
          a->drag_kind = 1;
          v->drag_start_wx = wx;
          v->drag_start_wy = wy;
          v->drag_dx = 0;
          v->drag_dy = 0;
          viewer_request_redraw(v);
        } else {
          if (!v->mod_shift)
            g_hash_table_remove_all(a->selection);
          a->panning = TRUE;
          a->drag_pan_x = a->pan_x;
          a->drag_pan_y = a->pan_y;
          viewer_refresh_cursor(v);
          viewer_request_redraw(v);
        }
      }
    }
  } else if (state == WL_POINTER_BUTTON_STATE_RELEASED && v->pointer_down &&
             button == v->down_button) {
    v->pointer_down = FALSE;
    if (a->panning) {
      a->panning = FALSE;
      viewer_refresh_cursor(v);
      viewer_request_redraw(v);
    } else if (a->dragging && a->drag_kind == 1) {
      a->dragging = FALSE;
      a->drag_kind = 0;
      commit_drag_move(v);
      v->drag_dx = v->drag_dy = 0;
      viewer_request_redraw(v);
    } else if (a->dragging && a->drag_kind == 2) {
      a->dragging = FALSE;
      a->drag_kind = 0;
      if (a->preview && a->preview->points && a->preview->points->len >= 2) {
        JsonArray *cmds = commands_new();
        commands_add(cmds, command_create(a->preview));
        GError *err = NULL;
        if (!app_apply(a, cmds, "human", &err)) {
          viewer_set_status(v, err ? err->message : "Draw failed");
          g_clear_error(&err);
        }
        json_array_unref(cmds);
      }
      if (a->preview) {
        shape_free(a->preview);
        a->preview = NULL;
      }
      viewer_request_redraw(v);
    }
  }
}

static void ptr_axis(void *data, struct wl_pointer *ptr, uint32_t time,
                     uint32_t axis, wl_fixed_t value) {
  (void)ptr;
  (void)time;
  Viewer *v = data;
  if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL)
    return;
  double delta = wl_fixed_to_double(value);
  double factor = delta < 0 ? 1.12 : (1.0 / 1.12);
  viewer_zoom_at(v, v->app.zoom * factor, v->app.mouse_x, v->app.mouse_y);
}

static void ptr_frame(void *data, struct wl_pointer *ptr) {
  (void)data;
  (void)ptr;
}
static void ptr_axis_source(void *data, struct wl_pointer *ptr, uint32_t src) {
  (void)data;
  (void)ptr;
  (void)src;
}
static void ptr_axis_stop(void *data, struct wl_pointer *ptr, uint32_t time,
                          uint32_t axis) {
  (void)data;
  (void)ptr;
  (void)time;
  (void)axis;
}
static void ptr_axis_discrete(void *data, struct wl_pointer *ptr, uint32_t axis,
                              int32_t discrete) {
  (void)data;
  (void)ptr;
  (void)axis;
  (void)discrete;
}

static const struct wl_pointer_listener pointer_listener = {
    .enter = ptr_enter,
    .leave = ptr_leave,
    .motion = ptr_motion,
    .button = ptr_button,
    .axis = ptr_axis,
    .frame = ptr_frame,
    .axis_source = ptr_axis_source,
    .axis_stop = ptr_axis_stop,
    .axis_discrete = ptr_axis_discrete,
};

static void kb_keymap(void *data, struct wl_keyboard *kb, uint32_t format,
                      int32_t fd, uint32_t size) {
  (void)kb;
  Viewer *v = data;
  if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) {
    close(fd);
    return;
  }
  char *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
  close(fd);
  if (map == MAP_FAILED)
    return;
  if (v->xkb_state)
    xkb_state_unref(v->xkb_state);
  if (v->xkb_keymap)
    xkb_keymap_unref(v->xkb_keymap);
  v->xkb_keymap = xkb_keymap_new_from_string(v->xkb_ctx, map,
                                             XKB_KEYMAP_FORMAT_TEXT_V1,
                                             XKB_KEYMAP_COMPILE_NO_FLAGS);
  munmap(map, size);
  v->xkb_state = v->xkb_keymap ? xkb_state_new(v->xkb_keymap) : NULL;
}

static void kb_enter(void *data, struct wl_keyboard *kb, uint32_t serial,
                     struct wl_surface *surface, struct wl_array *keys) {
  (void)data;
  (void)kb;
  (void)serial;
  (void)surface;
  (void)keys;
}
static void kb_leave(void *data, struct wl_keyboard *kb, uint32_t serial,
                     struct wl_surface *surface) {
  (void)kb;
  (void)serial;
  (void)surface;
  Viewer *v = data;
  v->app.space = FALSE;
  v->mod_ctrl = FALSE;
  v->mod_shift = FALSE;
}

static void kb_key(void *data, struct wl_keyboard *kb, uint32_t serial,
                   uint32_t time, uint32_t key, uint32_t state) {
  (void)kb;
  (void)serial;
  (void)time;
  Viewer *v = data;
  if (!v->xkb_state)
    return;
  xkb_keysym_t sym = xkb_state_key_get_one_sym(v->xkb_state, key + 8);

  if (sym == XKB_KEY_space) {
    v->app.space = (state == WL_KEYBOARD_KEY_STATE_PRESSED);
    return;
  }
  if (state != WL_KEYBOARD_KEY_STATE_PRESSED)
    return;

  if (v->mod_ctrl) {
    if (sym == XKB_KEY_s || sym == XKB_KEY_S) {
      app_save(&v->app);
      return;
    }
    if (sym == XKB_KEY_z) {
      viewer_undo(v, v->mod_shift);
      return;
    }
    if (sym == XKB_KEY_Z || sym == XKB_KEY_y || sym == XKB_KEY_Y) {
      viewer_undo(v, TRUE);
      return;
    }
    if (sym == XKB_KEY_q || sym == XKB_KEY_Q) {
      v->should_quit = TRUE;
      if (v->app.loop)
        g_main_loop_quit(v->app.loop);
      return;
    }
    return;
  }

  switch (sym) {
  case XKB_KEY_v:
  case XKB_KEY_V:
    viewer_set_tool(v, "select");
    break;
  case XKB_KEY_d:
  case XKB_KEY_D:
    viewer_set_tool(v, "freehand");
    break;
  case XKB_KEY_f:
  case XKB_KEY_F:
  case XKB_KEY_0:
    app_fit(&v->app);
    break;
  case XKB_KEY_1:
    viewer_zoom_at(v, 1.0, v->app.width / 2.0, v->app.height / 2.0);
    break;
  case XKB_KEY_plus:
  case XKB_KEY_equal:
    viewer_zoom_at(v, v->app.zoom * 1.2, v->app.width / 2.0,
                   v->app.height / 2.0);
    break;
  case XKB_KEY_minus:
    viewer_zoom_at(v, v->app.zoom / 1.2, v->app.width / 2.0,
                   v->app.height / 2.0);
    break;
  case XKB_KEY_t:
  case XKB_KEY_T:
    v->light = !v->light;
    viewer_request_redraw(v);
    break;
  case XKB_KEY_g:
  case XKB_KEY_G:
    v->app.grid = !v->app.grid;
    viewer_request_redraw(v);
    break;
  case XKB_KEY_Delete:
  case XKB_KEY_BackSpace:
    viewer_delete_selection(v);
    break;
  case XKB_KEY_Escape:
    g_hash_table_remove_all(v->app.selection);
    viewer_set_tool(v, "select");
    break;
  default:
    break;
  }
}

static void kb_modifiers(void *data, struct wl_keyboard *kb, uint32_t serial,
                         uint32_t mods_depressed, uint32_t mods_latched,
                         uint32_t mods_locked, uint32_t group) {
  (void)kb;
  (void)serial;
  Viewer *v = data;
  if (!v->xkb_state)
    return;
  xkb_state_update_mask(v->xkb_state, mods_depressed, mods_latched, mods_locked,
                        0, 0, group);
  v->mod_ctrl = xkb_state_mod_name_is_active(v->xkb_state, XKB_MOD_NAME_CTRL,
                                             XKB_STATE_MODS_EFFECTIVE);
  v->mod_shift = xkb_state_mod_name_is_active(v->xkb_state, XKB_MOD_NAME_SHIFT,
                                              XKB_STATE_MODS_EFFECTIVE);
}

static void kb_repeat_info(void *data, struct wl_keyboard *kb, int32_t rate,
                           int32_t delay) {
  (void)data;
  (void)kb;
  (void)rate;
  (void)delay;
}

static const struct wl_keyboard_listener keyboard_listener = {
    .keymap = kb_keymap,
    .enter = kb_enter,
    .leave = kb_leave,
    .key = kb_key,
    .modifiers = kb_modifiers,
    .repeat_info = kb_repeat_info,
};

static void seat_capabilities(void *data, struct wl_seat *seat, uint32_t caps) {
  Viewer *v = data;
  if ((caps & WL_SEAT_CAPABILITY_POINTER) && !v->pointer) {
    v->pointer = wl_seat_get_pointer(seat);
    wl_pointer_add_listener(v->pointer, &pointer_listener, v);
  }
  if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !v->keyboard) {
    v->keyboard = wl_seat_get_keyboard(seat);
    wl_keyboard_add_listener(v->keyboard, &keyboard_listener, v);
  }
}

static void seat_name(void *data, struct wl_seat *seat, const char *name) {
  (void)data;
  (void)seat;
  (void)name;
}

static const struct wl_seat_listener seat_listener = {
    .capabilities = seat_capabilities,
    .name = seat_name,
};

static void wm_base_ping(void *data, struct xdg_wm_base *wm, uint32_t serial) {
  (void)data;
  xdg_wm_base_pong(wm, serial);
}

static const struct xdg_wm_base_listener wm_base_listener = {
    .ping = wm_base_ping,
};

static void xdg_surface_configure(void *data, struct xdg_surface *xs,
                                  uint32_t serial) {
  Viewer *v = data;
  xdg_surface_ack_configure(xs, serial);
  gboolean first = !v->configured;
  v->configured = TRUE;
  if (first)
    app_fit(&v->app);
  viewer_render(v);
}

static const struct xdg_surface_listener xdg_surface_listener = {
    .configure = xdg_surface_configure,
};

static void xdg_toplevel_configure(void *data, struct xdg_toplevel *tl,
                                   int32_t w, int32_t h,
                                   struct wl_array *states) {
  (void)tl;
  (void)states;
  Viewer *v = data;
  if (w > 0 && h > 0) {
    v->app.width = w;
    v->app.height = h;
    v->dirty = TRUE;
  }
}

static void xdg_toplevel_close(void *data, struct xdg_toplevel *tl) {
  (void)tl;
  Viewer *v = data;
  v->should_quit = TRUE;
  if (v->app.loop)
    g_main_loop_quit(v->app.loop);
}

static const struct xdg_toplevel_listener xdg_toplevel_listener = {
    .configure = xdg_toplevel_configure,
    .close = xdg_toplevel_close,
};

static void output_geometry(void *d, struct wl_output *o, int32_t x, int32_t y,
                            int32_t pw, int32_t ph, int32_t sp,
                            const char *make, const char *model, int32_t tr) {
  (void)d;
  (void)o;
  (void)x;
  (void)y;
  (void)pw;
  (void)ph;
  (void)sp;
  (void)make;
  (void)model;
  (void)tr;
}
static void output_mode(void *d, struct wl_output *o, uint32_t f, int32_t w,
                        int32_t h, int32_t r) {
  (void)d;
  (void)o;
  (void)f;
  (void)w;
  (void)h;
  (void)r;
}
static void output_done(void *d, struct wl_output *o) {
  (void)d;
  (void)o;
}
static void output_scale(void *data, struct wl_output *o, int32_t factor) {
  (void)o;
  Viewer *v = data;
  if (factor >= 1 && factor <= 4 && factor != v->scale) {
    v->scale = factor;
    viewer_request_redraw(v);
  }
}

static const struct wl_output_listener output_listener = {
    .geometry = output_geometry,
    .mode = output_mode,
    .done = output_done,
    .scale = output_scale,
};

static void registry_global(void *data, struct wl_registry *reg, uint32_t name,
                            const char *iface, uint32_t ver) {
  Viewer *v = data;
  if (!strcmp(iface, wl_compositor_interface.name))
    v->compositor = wl_registry_bind(reg, name, &wl_compositor_interface,
                                     MIN(ver, 4));
  else if (!strcmp(iface, wl_shm_interface.name))
    v->shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
  else if (!strcmp(iface, xdg_wm_base_interface.name)) {
    v->wm_base =
        wl_registry_bind(reg, name, &xdg_wm_base_interface, MIN(ver, 2));
    xdg_wm_base_add_listener(v->wm_base, &wm_base_listener, v);
  } else if (!strcmp(iface, wl_seat_interface.name) && !v->seat) {
    v->seat = wl_registry_bind(reg, name, &wl_seat_interface, MIN(ver, 5));
    wl_seat_add_listener(v->seat, &seat_listener, v);
  } else if (!strcmp(iface, wl_output_interface.name)) {
    struct wl_output *out =
        wl_registry_bind(reg, name, &wl_output_interface, MIN(ver, 2));
    wl_output_add_listener(out, &output_listener, v);
  }
}

static void registry_remove(void *data, struct wl_registry *reg,
                            uint32_t name) {
  (void)data;
  (void)reg;
  (void)name;
}

static const struct wl_registry_listener registry_listener = {
    .global = registry_global,
    .global_remove = registry_remove,
};

/* --- GLib GSource wrapping wl_display fd (0% idle CPU) --- */

typedef struct {
  GSource base;
  Viewer *v;
  GPollFD pfd;
  gboolean reading;
} WlSource;

static gboolean wl_src_prepare(GSource *src, gint *timeout) {
  WlSource *ws = (WlSource *)src;
  *timeout = -1;
  wl_display_dispatch_pending(ws->v->display);
  wl_display_flush(ws->v->display);
  if (!ws->reading) {
    while (wl_display_prepare_read(ws->v->display) != 0)
      wl_display_dispatch_pending(ws->v->display);
    ws->reading = TRUE;
  }
  return FALSE;
}

static gboolean wl_src_check(GSource *src) {
  WlSource *ws = (WlSource *)src;
  if (ws->pfd.revents & (G_IO_IN | G_IO_ERR | G_IO_HUP)) {
    if (ws->reading) {
      wl_display_read_events(ws->v->display);
      ws->reading = FALSE;
    }
    return TRUE;
  }
  if (ws->reading) {
    wl_display_cancel_read(ws->v->display);
    ws->reading = FALSE;
  }
  return FALSE;
}

static gboolean wl_src_dispatch(GSource *src, GSourceFunc cb, gpointer ud) {
  (void)cb;
  (void)ud;
  WlSource *ws = (WlSource *)src;
  if (wl_display_dispatch_pending(ws->v->display) < 0 ||
      wl_display_get_error(ws->v->display) != 0) {
    ws->v->should_quit = TRUE;
    if (ws->v->app.loop)
      g_main_loop_quit(ws->v->app.loop);
    return G_SOURCE_REMOVE;
  }
  return G_SOURCE_CONTINUE;
}

static void wl_src_finalize(GSource *src) {
  WlSource *ws = (WlSource *)src;
  if (ws->reading) {
    wl_display_cancel_read(ws->v->display);
    ws->reading = FALSE;
  }
}

static GSourceFuncs wl_source_funcs = {
    .prepare = wl_src_prepare,
    .check = wl_src_check,
    .dispatch = wl_src_dispatch,
    .finalize = wl_src_finalize,
};

static gboolean on_signal(gpointer data) {
  Viewer *v = data;
  v->should_quit = TRUE;
  if (v->app.loop)
    g_main_loop_quit(v->app.loop);
  return G_SOURCE_REMOVE;
}

static void open_startup_report(const char *message) {
  JsonNode *n = json_object_node();
  JsonObject *o = json_node_get_object(n);
  json_object_set_boolean_member(o, "ready", !message);
  if (message) {
    char *bounded = g_strndup(message, 512);
    char *valid = g_utf8_make_valid(bounded, -1);
    json_object_set_string_member(o, "message", valid);
    g_free(valid);
    g_free(bounded);
  }
  char *text = json_string(n, FALSE);
  fputs(text, stdout);
  fputc('\n', stdout);
  fflush(stdout);
  g_free(text);
  json_node_free(n);
}

static char *default_draft_path(Doc *d) {
  char *dir =
      g_build_filename(g_get_user_data_dir(), LD_STORAGE_ID, "drawings", NULL);
  g_mkdir_with_parents(dir, 0700);
  char *path = g_strdup_printf("%s/untitled-%s.ldv.json", dir, d->id);
  g_free(dir);
  return path;
}

int main(int argc, char **argv) {
  const char *open_path = NULL;
  const char *new_name = NULL;
  gboolean open_existing = FALSE;

  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
      puts("Usage: sidesketch-viewer [--new NAME | --open-existing FILE | FILE]");
      return 0;
    } else if (!strcmp(argv[i], "--new") && i + 1 < argc) {
      new_name = argv[++i];
    } else if (!strcmp(argv[i], "--open-existing") && i + 1 < argc) {
      open_existing = TRUE;
      open_path = argv[++i];
    } else if (argv[i][0] != '-') {
      open_path = argv[i];
    }
  }

  Viewer v = {0};
  G_V = &v;
  v.scale = 1;
  v.hover_btn = -1;
  v.app.zoom = 1.0;
  v.app.width = 1100;
  v.app.height = 720;
  v.app.line_width = 2.5;
  v.app.grid = TRUE;
  v.app.tool = g_strdup("select");
  v.app.stroke = g_strdup("#83baff");
  v.app.fill = g_strdup("none");
  v.app.selection = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  v.app.locked = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  v.app.scene = scene_cache_new();

  /* Connect Wayland first so headless/no-display fails cleanly. */
  v.display = wl_display_connect(NULL);
  if (!v.display) {
    const char *msg = "STARTUP_FAILED: Cannot connect to Wayland display";
    if (open_existing)
      open_startup_report(msg);
    else
      fprintf(stderr, "%s\n", msg);
    return 1;
  }

  v.xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
  v.registry = wl_display_get_registry(v.display);
  wl_registry_add_listener(v.registry, &registry_listener, &v);
  wl_display_roundtrip(v.display);
  wl_display_roundtrip(v.display);

  if (!v.compositor || !v.shm || !v.wm_base) {
    const char *msg = "STARTUP_FAILED: Missing Wayland compositor/shm/xdg_wm_base";
    if (open_existing)
      open_startup_report(msg);
    else
      fprintf(stderr, "%s\n", msg);
    return 1;
  }

  /* Open or create document */
  GError *err = NULL;
  if (open_path) {
    v.app.doc = doc_new("Untitled");
    if (!doc_lock(v.app.doc, open_path, &err)) {
      char *msg = g_strdup_printf("LOCKED: %s", err ? err->message : "busy");
      if (open_existing)
        open_startup_report(msg);
      else
        fprintf(stderr, "%s\n", msg);
      g_free(msg);
      g_clear_error(&err);
      return 1;
    }
    if (!doc_load(v.app.doc, open_path, &err)) {
      if (open_existing) {
        char *msg = g_strdup_printf("LOAD_FAILED: %s",
                                    err ? err->message : "unreadable");
        open_startup_report(msg);
        g_free(msg);
      } else {
        fprintf(stderr, "Cannot open %s: %s\n", open_path,
                err ? err->message : "error");
      }
      g_clear_error(&err);
      return 1;
    }
  } else {
    v.app.doc = doc_new(new_name && *new_name ? new_name : "Untitled");
    char *dp = default_draft_path(v.app.doc);
    if (doc_lock(v.app.doc, dp, NULL)) {
      if (doc_save(v.app.doc, NULL))
        doc_mark_owned_draft(v.app.doc, NULL);
    }
    g_free(dp);
  }

  /* Start live agent bridge */
  v.app.bridge = bridge_start(&v.app, &err);
  if (!v.app.bridge) {
    char *msg = g_strdup_printf("STARTUP_FAILED: %s",
                                err ? err->message : "bridge failed");
    if (open_existing)
      open_startup_report(msg);
    else
      fprintf(stderr, "%s\n", msg);
    g_free(msg);
    g_clear_error(&err);
    return 1;
  }

  /* Cursors */
  v.cursor_theme = wl_cursor_theme_load(NULL, 24, v.shm);
  if (v.cursor_theme) {
    v.cursor_default = wl_cursor_theme_get_cursor(v.cursor_theme, "left_ptr");
    v.cursor_crosshair = wl_cursor_theme_get_cursor(v.cursor_theme, "crosshair");
    v.cursor_grabbing = wl_cursor_theme_get_cursor(v.cursor_theme, "grabbing");
  }
  v.cursor_surface = wl_compositor_create_surface(v.compositor);

  /* Create XDG toplevel window */
  v.surface = wl_compositor_create_surface(v.compositor);
  v.xdg_surface = xdg_wm_base_get_xdg_surface(v.wm_base, v.surface);
  xdg_surface_add_listener(v.xdg_surface, &xdg_surface_listener, &v);
  v.xdg_toplevel = xdg_surface_get_toplevel(v.xdg_surface);
  xdg_toplevel_add_listener(v.xdg_toplevel, &xdg_toplevel_listener, &v);
  xdg_toplevel_set_app_id(v.xdg_toplevel, "sidesketch-viewer");
  viewer_update_title(&v);
  wl_surface_commit(v.surface);
  wl_display_flush(v.display);

  if (open_existing)
    open_startup_report(NULL);

  v.app.loop = g_main_loop_new(NULL, FALSE);
  WlSource *ws =
      (WlSource *)g_source_new(&wl_source_funcs, sizeof(WlSource));
  ws->v = &v;
  ws->pfd.fd = wl_display_get_fd(v.display);
  ws->pfd.events = G_IO_IN | G_IO_ERR | G_IO_HUP;
  g_source_add_poll(&ws->base, &ws->pfd);
  g_source_attach(&ws->base, NULL);

  g_unix_signal_add(SIGINT, on_signal, &v);
  g_unix_signal_add(SIGTERM, on_signal, &v);

  g_main_loop_run(v.app.loop);

  /* Clean shutdown */
  if (v.app.save_timer)
    g_source_remove(v.app.save_timer);
  if (v.app.cleanup_timer)
    g_source_remove(v.app.cleanup_timer);
  if (v.app.doc && v.app.doc->dirty && v.app.doc->path)
    doc_save(v.app.doc, NULL);

  g_source_destroy(&ws->base);
  g_source_unref(&ws->base);
  g_main_loop_unref(v.app.loop);

  if (v.app.bridge)
    bridge_stop(v.app.bridge);
  if (v.app.scene)
    scene_cache_free(v.app.scene);
  if (v.app.preview)
    shape_free(v.app.preview);
  if (v.app.doc)
    doc_free(v.app.doc);
  g_hash_table_destroy(v.app.selection);
  g_hash_table_destroy(v.app.locked);
  g_free(v.app.tool);
  g_free(v.app.stroke);
  g_free(v.app.fill);
  g_free(v.app.last_actor);
  g_free(v.app.agent_actor);
  g_free(v.app.highlight);
  g_free(v.status_msg);

  shm_buf_destroy(&v.bufs[0]);
  shm_buf_destroy(&v.bufs[1]);
  if (v.frame_cb)
    wl_callback_destroy(v.frame_cb);
  if (v.xdg_toplevel)
    xdg_toplevel_destroy(v.xdg_toplevel);
  if (v.xdg_surface)
    xdg_surface_destroy(v.xdg_surface);
  if (v.surface)
    wl_surface_destroy(v.surface);
  if (v.cursor_surface)
    wl_surface_destroy(v.cursor_surface);
  if (v.cursor_theme)
    wl_cursor_theme_destroy(v.cursor_theme);
  if (v.pointer)
    wl_pointer_destroy(v.pointer);
  if (v.keyboard)
    wl_keyboard_destroy(v.keyboard);
  if (v.seat)
    wl_seat_destroy(v.seat);
  if (v.wm_base)
    xdg_wm_base_destroy(v.wm_base);
  if (v.shm)
    wl_shm_destroy(v.shm);
  if (v.compositor)
    wl_compositor_destroy(v.compositor);
  if (v.registry)
    wl_registry_destroy(v.registry);
  if (v.xkb_state)
    xkb_state_unref(v.xkb_state);
  if (v.xkb_keymap)
    xkb_keymap_unref(v.xkb_keymap);
  if (v.xkb_ctx)
    xkb_context_unref(v.xkb_ctx);
  wl_display_disconnect(v.display);
  return 0;
}
