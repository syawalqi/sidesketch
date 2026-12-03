#include "fractional-scale-v1-client-protocol.h"
#include "ld.h"
#include "viewporter-client-protocol.h"
#include "xdg-shell-client-protocol.h"
#include <errno.h>
#include <fcntl.h>
#include <glib-unix.h>
#include <glib/gstdio.h>
#include <linux/input-event-codes.h>
#include <malloc.h>
#include <signal.h>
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
  struct wp_viewporter *viewporter;
  struct wp_fractional_scale_manager_v1 *frac_mgr;
  struct wl_seat *seat;
  struct wl_pointer *pointer;
  struct wl_keyboard *keyboard;
  struct wl_surface *surface;
  struct wp_viewport *viewport;
  struct wp_fractional_scale_v1 *frac_scale_obj;
  struct xdg_surface *xdg_surface;
  struct xdg_toplevel *xdg_toplevel;
  struct wl_callback *frame_cb;
  GPtrArray *outputs;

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
  int int_scale;
  double frac_scale;
  gboolean configured, dirty, frame_pending, waiting_for_buffer;
  gboolean light, should_quit, open_existing, startup_reported;
  char *status_msg;
  char *verify_ppm_path;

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
static void viewer_render(Viewer *v);
static void viewer_update_title(Viewer *v);
static const struct wl_callback_listener frame_listener;

static double viewer_effective_scale(const Viewer *v) {
  if (v->viewport && v->frac_scale > 0.0)
    return v->frac_scale;
  return (double)MAX(1, v->int_scale);
}

static gboolean viewer_is_approximate(const Viewer *v) {
  return v->app.view_timer != 0 || v->app.panning ||
         (v->app.dragging && v->app.drag_kind == 1);
}

static gboolean settle_view_cb(gpointer data) {
  Viewer *v = data;
  v->app.view_timer = 0;
  viewer_request_redraw(v);
  return G_SOURCE_REMOVE;
}

static void viewer_navigation_changed(Viewer *v) {
  gint64 now = g_get_monotonic_time();
  v->app.last_activity = v->app.navigation.last_motion = now;
  GSource *src = v->app.view_timer
                     ? g_main_context_find_source_by_id(NULL, v->app.view_timer)
                     : NULL;
  if (src)
    g_source_set_ready_time(src, now + 100000);
  else
    v->app.view_timer = g_timeout_add(100, settle_view_cb, v);
}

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
  if (G_V && G_V->waiting_for_buffer && G_V->dirty && !G_V->frame_pending) {
    G_V->waiting_for_buffer = FALSE;
    viewer_render(G_V);
  }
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
  else if (v->app.tool && !strcmp(v->app.tool, "pen"))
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
  if (!isfinite(new_zoom))
    return;
  new_zoom = CLAMP(new_zoom, LD_MIN_ZOOM, LD_MAX_ZOOM);
  if (new_zoom == a->zoom)
    return;
  double wx = screen_to_world_x(a, sx);
  double wy = screen_to_world_y(a, sy);
  a->zoom = new_zoom;
  a->pan_x = CLAMP(sx - wx * a->zoom, -LD_MAX_CAMERA, LD_MAX_CAMERA);
  a->pan_y = CLAMP(sy - wy * a->zoom, -LD_MAX_CAMERA, LD_MAX_CAMERA);
  viewer_navigation_changed(v);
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

static gboolean preview_cb(gpointer data) {
  Viewer *v = data;
  v->app.preview_timer = 0;
  if (v->app.bridge)
    bridge_preview(v->app.bridge);
  return G_SOURCE_REMOVE;
}

static void schedule_bridge_preview(Viewer *v) {
  if (!v->app.preview_timer && v->app.bridge)
    v->app.preview_timer = g_timeout_add(50, preview_cb, v);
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
  if (!a || !G_V)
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
  int vw = a->width > 0 ? a->width : 640;
  int vh = a->height > 0 ? a->height : 400;
  double left = MIN(50.0, vw * 0.1);
  double top = MIN(68.0, vh * 0.15);
  double available_w = MAX(1.0, vw - left - MIN(50.0, vw * 0.08));
  double available_h = MAX(1.0, vh - top - MIN(40.0, vh * 0.08));
  if (a->doc->shapes->len == 0) {
    a->zoom = 1.0;
    a->pan_x = vw / 2.0;
    a->pan_y = vh / 2.0;
  } else {
    a->zoom = CLAMP(MIN(available_w / (w + 60.0), available_h / (h + 60.0)),
                    LD_MIN_ZOOM, LD_MAX_ZOOM);
    a->pan_x = left + available_w / 2.0 - (x + w / 2.0) * a->zoom;
    a->pan_y = top + available_h / 2.0 - (y + h / 2.0) * a->zoom;
  }
  if (G_V) {
    if (a->view_timer) {
      g_source_remove(a->view_timer);
      a->view_timer = 0;
    }
    viewer_request_redraw(G_V);
  }
}

void app_refresh(App *a) {
  (void)a;
  if (!G_V)
    return;
  viewer_update_title(G_V);
  viewer_request_redraw(G_V);
}

void app_reveal_editor(App *a, gboolean fit_or_explicit) {
  (void)a;
  (void)fit_or_explicit;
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

/* --- Drawing helpers --- */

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

static void draw_frame_headers(Viewer *v, cairo_t *cr) {
  App *a = &v->app;
  if (!a->doc || !a->doc->frames || a->doc->frames->len == 0)
    return;
  double font_pts = CLAMP(12.0 / a->zoom, 12.0, 96.0);
  if (font_pts * a->zoom < 7.0)
    return;

  PangoLayout *layout = pango_cairo_create_layout(cr);
  PangoFontDescription *desc = pango_font_description_new();
  pango_font_description_set_family(desc, "Sans");
  pango_font_description_set_weight(desc, PANGO_WEIGHT_BOLD);
  pango_font_description_set_size(desc, lround(font_pts * PANGO_SCALE));
  pango_layout_set_font_description(layout, desc);

  for (guint i = 0; i < a->doc->frames->len; i++) {
    Shape *s = a->doc->frames->pdata[i];
    const char *label = (s->label && *s->label) ? s->label : s->id;
    pango_layout_set_text(layout, label, -1);
    int tw = 0, th = 0;
    pango_layout_get_pixel_size(layout, &tw, &th);
    double ty = s->y - th - 6.0 / a->zoom;
    if (v->light)
      cairo_set_source_rgba(cr, 0.22, 0.28, 0.36, 0.92);
    else
      cairo_set_source_rgba(cr, 0.72, 0.78, 0.87, 0.92);
    cairo_move_to(cr, s->x, ty);
    pango_cairo_show_layout(cr, layout);

    if (s->prototype_start) {
      double bx = s->x + tw + 10.0 / a->zoom;
      double bw = 48.0 / a->zoom;
      double bh = th;
      draw_rounded_rect(cr, bx, ty, bw, bh, 4.0 / a->zoom);
      cairo_set_source_rgba(cr, 0.06, 0.72, 0.51, 0.92);
      cairo_fill(cr);
    }
  }

  pango_font_description_free(desc);
  g_object_unref(layout);
}

static void draw_hud(Viewer *v, cairo_t *cr) {
  App *a = &v->app;
  gboolean light = v->light;

  const char *labels[5] = {"Select (V)", "Draw (D)", "Fit (F)",
                           light ? "Dark (T)" : "Light (T)", "Save"};
  const char *ids[5] = {"select", "pen", "fit", "theme", "save"};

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

  char info[128];
  const char *state_tag =
      v->status_msg ? v->status_msg : (a->doc->dirty ? "unsaved" : "saved");
  if (a->zoom < 0.01)
    snprintf(info, sizeof info, "%.2g%% · %u obj · %s", a->zoom * 100.0,
             a->doc->shapes->len, state_tag);
  else
    snprintf(info, sizeof info, "%d%% · %u obj · %s",
             (int)lround(a->zoom * 100.0), a->doc->shapes->len, state_tag);
  pango_layout_set_text(layout, info, -1);
  int info_w, info_h;
  pango_layout_get_pixel_size(layout, &info_w, &info_h);
  total_w += info_w + 18.0;

  draw_rounded_rect(cr, cur_x - 4, bar_y - 4, total_w, btn_h + 8, 9.0);
  if (light)
    cairo_set_source_rgba(cr, 0.96, 0.97, 0.99, 0.92);
  else
    cairo_set_source_rgba(cr, 0.11, 0.14, 0.18, 0.90);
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
        (i == 1 && a->tool && !strcmp(a->tool, "pen"));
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

static gboolean write_verify_ppm(const char *path, const ShmBuf *b) {
  char *tmp = g_strconcat(path, ".tmp", NULL);
  FILE *f = fopen(tmp, "wb");
  if (!f) {
    g_free(tmp);
    return FALSE;
  }
  fprintf(f, "P6\n%d %d\n255\n", b->width, b->height);
  guint8 *row = g_malloc((size_t)b->width * 3);
  const guint8 *src = b->data;
  for (int y = 0; y < b->height; y++) {
    const guint8 *line = src + (size_t)y * (size_t)b->stride;
    for (int x = 0; x < b->width; x++) {
      row[x * 3 + 0] = line[x * 4 + 2];
      row[x * 3 + 1] = line[x * 4 + 1];
      row[x * 3 + 2] = line[x * 4 + 0];
    }
    fwrite(row, 1, (size_t)b->width * 3, f);
  }
  g_free(row);
  gboolean ok = (fclose(f) == 0);
  if (ok)
    ok = (g_rename(tmp, path) == 0);
  if (!ok)
    g_unlink(tmp);
  g_free(tmp);
  return ok;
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
  char *json = json_string(n, FALSE),
       *line = g_strconcat(json, "\n", NULL);
  const char *ptr = line, *end = line + strlen(line);
  while (ptr < end) {
    ssize_t count = write(STDOUT_FILENO, ptr, (size_t)(end - ptr));
    if (count < 0 && errno == EINTR)
      continue;
    if (count <= 0)
      break;
    ptr += count;
  }
  close(STDOUT_FILENO);
  g_free(line);
  g_free(json);
  json_node_free(n);
}

static void viewer_render(Viewer *v) {
  if (!v->configured || !v->shm || v->app.width <= 0 || v->app.height <= 0)
    return;

  ShmBuf *b = !v->bufs[0].busy ? &v->bufs[0]
              : !v->bufs[1].busy ? &v->bufs[1]
                                 : NULL;
  if (!b) {
    v->waiting_for_buffer = TRUE;
    return;
  }
  v->waiting_for_buffer = FALSE;

  double eff = viewer_effective_scale(v);
  int pw = MAX(1, (int)lround(v->app.width * eff));
  int ph = MAX(1, (int)lround(v->app.height * eff));
  if (!shm_buf_ensure(v, b, pw, ph))
    return;

  double sx = (double)pw / (double)v->app.width;
  double sy = (double)ph / (double)v->app.height;
  cairo_surface_t *surf = cairo_image_surface_create_for_data(
      b->data, CAIRO_FORMAT_ARGB32, pw, ph, b->stride);
  cairo_surface_set_device_scale(surf, sx, sy);
  cairo_t *cr = cairo_create(surf);

  App *a = &v->app;
  Doc view = *a->doc;
  gboolean translate_drag = a->drag_shapes != NULL;
  if (a->drag_shapes) {
    view.shapes = g_ptr_array_new();
    view.by_id = g_hash_table_new(g_str_hash, g_str_equal);
    GHashTable *overrides = g_hash_table_new(g_str_hash, g_str_equal);
    for (guint i = 0; i < a->drag_shapes->len; i++) {
      Shape *s = g_ptr_array_index(a->drag_shapes, i);
      g_hash_table_insert(overrides, s->id, s);
    }
    for (guint i = 0; i < a->drag_shapes->len; i++) {
      Shape *s = g_ptr_array_index(a->drag_shapes, i);
      if ((*s->from && !g_hash_table_contains(overrides, s->from)) ||
          (*s->to && !g_hash_table_contains(overrides, s->to)))
        translate_drag = FALSE;
    }
    for (guint i = 0; i < a->doc->shapes->len; i++) {
      Shape *s = g_ptr_array_index(a->doc->shapes, i);
      Shape *moving = g_hash_table_lookup(overrides, s->id);
      if (moving)
        s = moving;
      g_ptr_array_add(view.shapes, s);
      g_hash_table_insert(view.by_id, s->id, s);
    }
    view.indexed_shapes = view.shapes;
    view.indexed_count = view.shapes->len;
    g_hash_table_unref(overrides);
  }

  GHashTable *hidden = NULL;
  GPtrArray *dependent = g_ptr_array_new();
  if (a->drag_shapes) {
    hidden = g_hash_table_new(g_str_hash, g_str_equal);
    for (guint i = 0; i < a->drag_shapes->len; i++)
      g_hash_table_add(hidden, ((Shape *)a->drag_shapes->pdata[i])->id);
    for (guint i = 0; i < a->doc->shapes->len; i++) {
      Shape *shape = g_ptr_array_index(a->doc->shapes, i);
      if (!g_hash_table_contains(hidden, shape->id) &&
          (g_hash_table_contains(hidden, shape->from) ||
           g_hash_table_contains(hidden, shape->to))) {
        g_hash_table_add(hidden, shape->id);
        g_ptr_array_add(dependent, shape);
      }
    }
  }

  const char *bg_hex = v->light ? "#f5f7fb" : "#191e26";
  if (v->light)
    cairo_set_source_rgb(cr, 0.961, 0.969, 0.984);
  else
    cairo_set_source_rgb(cr, 0.098, 0.118, 0.149);
  cairo_paint(cr);
  render_background(cr, bg_hex);

  gboolean approx = viewer_is_approximate(v);
  gboolean pending = FALSE;
  if (a->scene) {
    scene_cache_set_light(a->scene, v->light);
    scene_cache_set_target_scale(a->scene, MAX(sx, sy));
    scene_cache_set_interactive(a->scene, a->panning || a->dragging);
    scene_cache_paint(a->scene, cr, a->doc, hidden, a->zoom, a->pan_x, a->pan_y,
                      a->width, a->height, approx, a->grid);
    if (scene_cache_pending(a->scene)) {
      gint64 budget = approx ? 2000 : 8000;
      gboolean changed = FALSE;
      pending = scene_cache_step(a->scene, a->doc,
                                 g_get_monotonic_time() + budget, &changed);
      if (changed) {
        scene_cache_paint(a->scene, cr, a->doc, hidden, a->zoom, a->pan_x,
                          a->pan_y, a->width, a->height, approx, a->grid);
      }
      if (!pending)
        app_schedule_cleanup(a);
    }
  } else {
    if (a->grid)
      draw_grid(cr, a->width, a->height, a->zoom, a->pan_x, a->pan_y);
    cairo_save(cr);
    cairo_translate(cr, a->pan_x, a->pan_y);
    cairo_scale(cr, a->zoom, a->zoom);
    draw_document(cr, a->doc);
    cairo_restore(cr);
  }

  /* World-space overlays */
  cairo_save(cr);
  cairo_translate(cr, a->pan_x, a->pan_y);
  cairo_scale(cr, a->zoom, a->zoom);

  draw_frame_headers(v, cr);

  for (guint i = 0; i < dependent->len; i++)
    scene_cache_draw_shape(a->scene, cr, &view,
                           g_ptr_array_index(dependent, i));
  if (a->drag_shapes && a->drag_shapes->len && translate_drag) {
    Shape *first = g_ptr_array_index(a->drag_shapes, 0),
          *original = doc_find(a->doc, first->id);
    double dx = original ? first->x - original->x : 0.0;
    double dy = original ? first->y - original->y : 0.0;
    if (!a->scene || !scene_cache_drag(a->scene, cr, &view, a->drag_shapes,
                                       a->zoom, dx, dy)) {
      for (guint i = 0; i < a->drag_shapes->len; i++)
        draw_shape(cr, &view, g_ptr_array_index(a->drag_shapes, i));
    }
  } else if (a->drag_shapes) {
    for (guint i = 0; i < a->drag_shapes->len; i++)
      draw_shape(cr, &view, g_ptr_array_index(a->drag_shapes, i));
  }

  if (a->preview)
    draw_shape(cr, &view, a->preview);

  if (a->selection && g_hash_table_size(a->selection) > 0 && !a->dragging) {
    double pad = 4.0 / a->zoom;
    if (v->light)
      cairo_set_source_rgba(cr, 0.18, 0.36, 0.72, 0.95);
    else
      cairo_set_source_rgba(cr, 0.45, 0.72, 1.0, 0.95);
    cairo_set_line_width(cr, 1.2 / a->zoom);
    double dash[] = {4.0 / a->zoom, 4.0 / a->zoom};
    cairo_set_dash(cr, dash, 2, 0);
    GHashTableIter it;
    gpointer k;
    g_hash_table_iter_init(&it, a->selection);
    while (g_hash_table_iter_next(&it, &k, NULL)) {
      Shape *s = doc_find(a->doc, k);
      if (!s)
        continue;
      double bx, by, bw, bh;
      shape_bounds(a->doc, s, &bx, &by, &bw, &bh);
      cairo_rectangle(cr, bx - pad, by - pad, bw + pad * 2, bh + pad * 2);
      cairo_stroke(cr);
    }
    cairo_set_dash(cr, NULL, 0, 0);
  }

  if (a->agent_actor && a->last_presence > 0 &&
      (g_get_monotonic_time() - a->last_presence) < 3 * G_USEC_PER_SEC) {
    Shape *hs = a->highlight ? doc_find(a->doc, a->highlight) : NULL;
    if (hs) {
      double bx, by, bw, bh;
      shape_bounds(a->doc, hs, &bx, &by, &bw, &bh);
      double pad = 5.0 / a->zoom;
      cairo_set_source_rgba(cr, 0.25, 0.82, 0.62, 0.16);
      cairo_rectangle(cr, bx - pad, by - pad, bw + pad * 2, bh + pad * 2);
      cairo_fill(cr);
    }
    double r = 5.0 / a->zoom;
    cairo_set_source_rgba(cr, 0.35, 0.85, 0.65, 0.95);
    cairo_arc(cr, a->agent_cursor.x, a->agent_cursor.y, r, 0, 2 * G_PI);
    cairo_fill(cr);
  }

  cairo_restore(cr);

  g_ptr_array_unref(dependent);
  if (hidden)
    g_hash_table_unref(hidden);
  if (a->drag_shapes) {
    g_ptr_array_unref(view.shapes);
    g_hash_table_unref(view.by_id);
  }

  draw_hud(v, cr);

  cairo_destroy(cr);
  cairo_surface_destroy(surf);

  if (v->verify_ppm_path && !pending && !approx) {
    if (write_verify_ppm(v->verify_ppm_path, b))
      g_clear_pointer(&v->verify_ppm_path, g_free);
  }

  b->busy = TRUE;
  v->dirty = pending;
  if (v->viewport) {
    wl_surface_set_buffer_scale(v->surface, 1);
    wp_viewport_set_destination(v->viewport, v->app.width, v->app.height);
  } else {
    wl_surface_set_buffer_scale(v->surface, MAX(1, v->int_scale));
  }
  wl_surface_attach(v->surface, b->buffer, 0, 0);
  wl_surface_damage_buffer(v->surface, 0, 0, pw, ph);
  if (!v->frame_pending) {
    v->frame_pending = TRUE;
    v->frame_cb = wl_surface_frame(v->surface);
    wl_callback_add_listener(v->frame_cb, &frame_listener, v);
  }
  wl_surface_commit(v->surface);
  wl_display_flush(v->display);

  if (v->open_existing && !v->startup_reported && v->configured) {
    v->app.opening = FALSE;
    v->startup_reported = TRUE;
    open_startup_report(NULL);
  }
}

static void frame_done(void *data, struct wl_callback *cb, uint32_t time) {
  (void)time;
  Viewer *v = data;
  wl_callback_destroy(cb);
  v->frame_cb = NULL;
  v->frame_pending = FALSE;
  if (v->dirty)
    viewer_render(v);
}

static const struct wl_callback_listener frame_listener = {
    .done = frame_done,
};

static void viewer_request_redraw(Viewer *v) {
  v->dirty = TRUE;
  if (!v->configured || !v->surface)
    return;
  if (!v->frame_pending)
    viewer_render(v);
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

/* --- Drag / Selection / Tool helpers --- */

static void viewer_end_gesture(Viewer *v) {
  App *a = &v->app;
  if (a->drag_shapes) {
    g_ptr_array_unref(a->drag_shapes);
    a->drag_shapes = NULL;
  }
  if (a->preview) {
    shape_free(a->preview);
    a->preview = NULL;
  }
  if (a->preview_timer) {
    g_source_remove(a->preview_timer);
    a->preview_timer = 0;
  }
  g_hash_table_remove_all(a->locked);
  if (a->bridge)
    bridge_preview(a->bridge);
  a->dragging = FALSE;
  a->drag_kind = 0;
  v->drag_dx = 0;
  v->drag_dy = 0;
  if (a->scene)
    scene_cache_end_drag(a->scene);
}

static void viewer_set_tool(Viewer *v, const char *tool) {
  g_free(v->app.tool);
  v->app.tool = g_strdup(tool);
  viewer_end_gesture(v);
  viewer_refresh_cursor(v);
  viewer_request_redraw(v);
}

static void viewer_collect_drag_ids(App *a, GHashTable *out) {
  GHashTableIter it;
  gpointer k;
  g_hash_table_iter_init(&it, a->selection);
  while (g_hash_table_iter_next(&it, &k, NULL))
    g_hash_table_add(out, g_strdup(k));
  for (guint i = 0; i < a->doc->shapes->len; i++) {
    Shape *s = a->doc->shapes->pdata[i];
    if (*s->screen && g_hash_table_contains(a->selection, s->screen))
      g_hash_table_add(out, g_strdup(s->id));
  }
  GHashTable *groups = g_hash_table_new(g_str_hash, g_str_equal);
  for (guint i = 0; i < a->doc->shapes->len; i++) {
    Shape *s = a->doc->shapes->pdata[i];
    if (*s->parent && g_hash_table_contains(out, s->id))
      g_hash_table_add(groups, s->parent);
  }
  for (guint i = 0; i < a->doc->shapes->len; i++) {
    Shape *s = a->doc->shapes->pdata[i];
    if (*s->parent && g_hash_table_contains(groups, s->parent))
      g_hash_table_add(out, g_strdup(s->id));
  }
  g_hash_table_unref(groups);
}

static void viewer_begin_drag(Viewer *v, double wx, double wy) {
  App *a = &v->app;
  viewer_end_gesture(v);
  GHashTable *ids = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  viewer_collect_drag_ids(a, ids);
  if (g_hash_table_size(ids) == 0) {
    g_hash_table_unref(ids);
    return;
  }
  a->drag_shapes = g_ptr_array_new_with_free_func((GDestroyNotify)shape_free);
  for (guint i = 0; i < a->doc->shapes->len; i++) {
    Shape *s = a->doc->shapes->pdata[i];
    if (g_hash_table_contains(ids, s->id)) {
      g_ptr_array_add(a->drag_shapes, shape_clone(s));
      g_hash_table_add(a->locked, g_strdup(s->id));
    }
  }
  g_hash_table_unref(ids);
  a->dragging = TRUE;
  a->drag_kind = 1;
  v->drag_start_wx = wx;
  v->drag_start_wy = wy;
  v->drag_dx = 0;
  v->drag_dy = 0;
}

static void viewer_update_drag(Viewer *v, double wx, double wy) {
  App *a = &v->app;
  if (!a->drag_shapes)
    return;
  v->drag_dx = wx - v->drag_start_wx;
  v->drag_dy = wy - v->drag_start_wy;
  for (guint i = 0; i < a->drag_shapes->len; i++) {
    Shape *copy = a->drag_shapes->pdata[i];
    Shape *orig = doc_find(a->doc, copy->id);
    if (!orig)
      continue;
    copy->x = orig->x + v->drag_dx;
    copy->y = orig->y + v->drag_dy;
    if (copy->points && orig->points &&
        copy->points->len == orig->points->len) {
      for (guint j = 0; j < orig->points->len; j++) {
        Point op = g_array_index(orig->points, Point, j);
        Point *cp = &g_array_index(copy->points, Point, j);
        cp->x = op.x + v->drag_dx;
        cp->y = op.y + v->drag_dy;
      }
    }
  }
  viewer_navigation_changed(v);
  schedule_bridge_preview(v);
  viewer_request_redraw(v);
}

static void viewer_commit_drag(Viewer *v) {
  App *a = &v->app;
  gboolean moved = fabs(v->drag_dx) > 1e-6 || fabs(v->drag_dy) > 1e-6;
  if (moved && a->drag_shapes && a->drag_shapes->len > 0) {
    JsonArray *cmds = commands_new();
    for (guint i = 0; i < a->drag_shapes->len; i++)
      commands_add(cmds, command_update(a->drag_shapes->pdata[i]));
    GError *err = NULL;
    if (!app_apply(a, cmds, "human", &err)) {
      viewer_set_status(v, err ? err->message : "Move failed");
      g_clear_error(&err);
    }
    json_array_unref(cmds);
  }
  viewer_end_gesture(v);
  viewer_request_redraw(v);
}

static void viewer_delete_selection(Viewer *v) {
  App *a = &v->app;
  if (!a->selection || g_hash_table_size(a->selection) == 0 || a->dragging)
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
  if (v->app.dragging || g_hash_table_size(v->app.locked) > 0)
    return;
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
  Shape *frame_fallback = NULL;
  for (gint i = (gint)a->doc->shapes->len - 1; i >= 0; i--) {
    Shape *s = a->doc->shapes->pdata[i];
    if (shape_hit(a->doc, s, wx, wy, tol)) {
      if (shape_is_frame(s)) {
        if (!frame_fallback)
          frame_fallback = s;
        continue;
      }
      return s;
    }
  }
  return frame_fallback;
}

/* --- Wayland pointer / keyboard / seat / output / protocol listeners --- */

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
    viewer_navigation_changed(v);
    viewer_request_redraw(v);
    return;
  }

  double wx = screen_to_world_x(a, mx);
  double wy = screen_to_world_y(a, my);
  if (a->dragging && a->drag_kind == 1) {
    viewer_update_drag(v, wx, wy);
  } else if (a->dragging && a->drag_kind == 3 && a->preview &&
             a->preview->points) {
    if (a->preview->points->len > 0 && a->preview->points->len < 10000) {
      Point last = g_array_index(a->preview->points, Point,
                                 a->preview->points->len - 1);
      if (hypot(wx - last.x, wy - last.y) > 1.5 / a->zoom) {
        Point pt = {wx, wy};
        g_array_append_val(a->preview->points, pt);
        a->preview->x = MIN(a->preview->x, wx);
        a->preview->y = MIN(a->preview->y, wy);
        a->preview->w = MAX(a->preview->w, wx - a->preview->x);
        a->preview->h = MAX(a->preview->h, wy - a->preview->y);
        schedule_bridge_preview(v);
        viewer_request_redraw(v);
      }
    }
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
        if (!strcmp(id, "select") || !strcmp(id, "pen"))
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
      viewer_navigation_changed(v);
      viewer_refresh_cursor(v);
      return;
    }

    if (button == BTN_LEFT) {
      double wx = screen_to_world_x(a, mx);
      double wy = screen_to_world_y(a, my);
      if (a->tool && !strcmp(a->tool, "pen")) {
        viewer_end_gesture(v);
        a->preview = shape_new("pen", wx, wy, 0, 0);
        shape_string_set(&a->preview->stroke,
                         v->light ? "#1d4ed8" : "#83baff");
        a->preview->width = a->line_width;
        a->preview->points = g_array_new(FALSE, FALSE, sizeof(Point));
        Point pt = {wx, wy};
        g_array_append_val(a->preview->points, pt);
        a->dragging = TRUE;
        a->drag_kind = 3;
        schedule_bridge_preview(v);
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
          viewer_begin_drag(v, wx, wy);
          viewer_request_redraw(v);
        } else {
          if (!v->mod_shift)
            g_hash_table_remove_all(a->selection);
          a->panning = TRUE;
          a->drag_pan_x = a->pan_x;
          a->drag_pan_y = a->pan_y;
          viewer_navigation_changed(v);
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
      viewer_commit_drag(v);
    } else if (a->dragging && a->drag_kind == 3) {
      Shape *s = a->preview;
      if (s && s->points && s->points->len >= 2) {
        Shape *frame = frame_at(a->doc, s->x + s->w / 2.0, s->y + s->h / 2.0);
        if (frame)
          shape_string_set(&s->screen, frame->id);
        JsonArray *cmds = commands_new();
        commands_add(cmds, command_create(s));
        GError *err = NULL;
        if (!app_apply(a, cmds, "human", &err)) {
          viewer_set_status(v, err ? err->message : "Draw failed");
          g_clear_error(&err);
        }
        json_array_unref(cmds);
      }
      viewer_end_gesture(v);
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
  double factor = pow(1.12, -delta / 15.0);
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
  v->xkb_keymap = xkb_keymap_new_from_string(
      v->xkb_ctx, map, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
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
    viewer_refresh_cursor(v);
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
  case XKB_KEY_p:
  case XKB_KEY_P:
    viewer_set_tool(v, "pen");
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
    v->pointer_down = FALSE;
    v->app.panning = FALSE;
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
  } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && v->pointer) {
    wl_pointer_destroy(v->pointer);
    v->pointer = NULL;
  }
  if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !v->keyboard) {
    v->keyboard = wl_seat_get_keyboard(seat);
    wl_keyboard_add_listener(v->keyboard, &keyboard_listener, v);
  } else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && v->keyboard) {
    wl_keyboard_destroy(v->keyboard);
    v->keyboard = NULL;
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

static void frac_preferred_scale(void *data,
                                 struct wp_fractional_scale_v1 *obj,
                                 uint32_t scale) {
  (void)obj;
  Viewer *v = data;
  double next = CLAMP(scale / 120.0, 1.0, 4.0);
  if (fabs(next - v->frac_scale) > 1e-4) {
    v->frac_scale = next;
    viewer_request_redraw(v);
  }
}

static const struct wp_fractional_scale_v1_listener frac_scale_listener = {
    .preferred_scale = frac_preferred_scale,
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
  if (w > 0 && h > 0 && (w != v->app.width || h != v->app.height)) {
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
  if (factor >= 1 && factor <= 4 && factor != v->int_scale) {
    v->int_scale = factor;
    if (!v->frac_mgr)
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
    v->compositor =
        wl_registry_bind(reg, name, &wl_compositor_interface, MIN(ver, 4));
  else if (!strcmp(iface, wl_shm_interface.name))
    v->shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
  else if (!strcmp(iface, xdg_wm_base_interface.name)) {
    v->wm_base =
        wl_registry_bind(reg, name, &xdg_wm_base_interface, MIN(ver, 2));
    xdg_wm_base_add_listener(v->wm_base, &wm_base_listener, v);
  } else if (!strcmp(iface, wp_viewporter_interface.name) && !v->viewporter) {
    v->viewporter = wl_registry_bind(reg, name, &wp_viewporter_interface, 1);
  } else if (!strcmp(iface, wp_fractional_scale_manager_v1_interface.name) &&
             !v->frac_mgr) {
    v->frac_mgr = wl_registry_bind(
        reg, name, &wp_fractional_scale_manager_v1_interface, 1);
  } else if (!strcmp(iface, wl_seat_interface.name) && !v->seat) {
    v->seat = wl_registry_bind(reg, name, &wl_seat_interface, MIN(ver, 5));
    wl_seat_add_listener(v->seat, &seat_listener, v);
  } else if (!strcmp(iface, wl_output_interface.name)) {
    struct wl_output *out =
        wl_registry_bind(reg, name, &wl_output_interface, MIN(ver, 2));
    wl_output_add_listener(out, &output_listener, v);
    g_ptr_array_add(v->outputs, out);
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
  return G_SOURCE_CONTINUE;
}

static void load_viewer_settings(Viewer *v) {
  char *settings_path = g_build_filename(g_get_user_config_dir(), LD_STORAGE_ID,
                                         "settings.json", NULL);
  char *raw = NULL;
  if (g_file_get_contents(settings_path, &raw, NULL, NULL)) {
    JsonNode *n = json_parse(raw, NULL);
    if (n && JSON_NODE_HOLDS_OBJECT(n)) {
      JsonObject *o = json_node_get_object(n);
      v->app.grid = jbool(o, "grid", TRUE);
      v->light = !strcmp(jstr(o, "ui_theme", "dark"), "light");
    }
    if (n)
      json_node_free(n);
    g_free(raw);
  }
  g_free(settings_path);
}

static char *default_draft_path(Doc *d) {
  char *dir =
      g_build_filename(g_get_user_data_dir(), LD_STORAGE_ID, "drawings", NULL);
  g_mkdir_with_parents(dir, 0700);
  char *path = g_strdup_printf("%s/untitled-%s.ldv.json", dir, d->id);
  g_free(dir);
  return path;
}

static void cleanup_wayland(Viewer *v) {
  shm_buf_destroy(&v->bufs[0]);
  shm_buf_destroy(&v->bufs[1]);
  if (v->frame_cb)
    wl_callback_destroy(v->frame_cb);
  if (v->frac_scale_obj)
    wp_fractional_scale_v1_destroy(v->frac_scale_obj);
  if (v->viewport)
    wp_viewport_destroy(v->viewport);
  if (v->xdg_toplevel)
    xdg_toplevel_destroy(v->xdg_toplevel);
  if (v->xdg_surface)
    xdg_surface_destroy(v->xdg_surface);
  if (v->surface)
    wl_surface_destroy(v->surface);
  if (v->cursor_surface)
    wl_surface_destroy(v->cursor_surface);
  if (v->cursor_theme)
    wl_cursor_theme_destroy(v->cursor_theme);
  if (v->pointer)
    wl_pointer_destroy(v->pointer);
  if (v->keyboard)
    wl_keyboard_destroy(v->keyboard);
  if (v->seat)
    wl_seat_destroy(v->seat);
  if (v->outputs) {
    for (guint i = 0; i < v->outputs->len; i++)
      wl_output_destroy(v->outputs->pdata[i]);
    g_ptr_array_unref(v->outputs);
  }
  if (v->frac_mgr)
    wp_fractional_scale_manager_v1_destroy(v->frac_mgr);
  if (v->viewporter)
    wp_viewporter_destroy(v->viewporter);
  if (v->wm_base)
    xdg_wm_base_destroy(v->wm_base);
  if (v->shm)
    wl_shm_destroy(v->shm);
  if (v->compositor)
    wl_compositor_destroy(v->compositor);
  if (v->registry)
    wl_registry_destroy(v->registry);
  if (v->xkb_state)
    xkb_state_unref(v->xkb_state);
  if (v->xkb_keymap)
    xkb_keymap_unref(v->xkb_keymap);
  if (v->xkb_ctx)
    xkb_context_unref(v->xkb_ctx);
  if (v->display)
    wl_display_disconnect(v->display);
}

static void cleanup_app(Viewer *v) {
  if (v->app.save_timer)
    g_source_remove(v->app.save_timer);
  if (v->app.preview_timer)
    g_source_remove(v->app.preview_timer);
  if (v->app.view_timer)
    g_source_remove(v->app.view_timer);
  if (v->app.cleanup_timer)
    g_source_remove(v->app.cleanup_timer);
  if (v->app.bridge)
    bridge_stop(v->app.bridge);
  if (v->app.scene)
    scene_cache_free(v->app.scene);
  if (v->app.drag_shapes)
    g_ptr_array_unref(v->app.drag_shapes);
  if (v->app.preview)
    shape_free(v->app.preview);
  if (v->app.doc)
    doc_free(v->app.doc);
  if (v->app.selection)
    g_hash_table_destroy(v->app.selection);
  if (v->app.locked)
    g_hash_table_destroy(v->app.locked);
  g_free(v->app.tool);
  g_free(v->app.stroke);
  g_free(v->app.fill);
  g_free(v->app.last_actor);
  g_free(v->app.agent_actor);
  g_free(v->app.highlight);
  g_free(v->status_msg);
  g_free(v->verify_ppm_path);
}

int main(int argc, char **argv) {
  signal(SIGPIPE, SIG_IGN);
  const char *open_path = NULL;
  const char *new_name = NULL;
  const char *verify_ppm = NULL;
  gboolean open_existing = FALSE;

  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
      puts("Usage: sidesketch-viewer [--new NAME | --open-existing FILE | "
           "--verify-render-ppm PATH | FILE]");
      return 0;
    } else if (!strcmp(argv[i], "--new") && i + 1 < argc) {
      new_name = argv[++i];
    } else if (!strcmp(argv[i], "--open-existing") && i + 1 < argc) {
      open_existing = TRUE;
      open_path = argv[++i];
    } else if (!strcmp(argv[i], "--verify-render-ppm") && i + 1 < argc) {
      verify_ppm = argv[++i];
    } else if (argv[i][0] != '-') {
      open_path = argv[i];
    }
  }

  Viewer v = {0};
  G_V = &v;
  v.open_existing = open_existing;
  v.int_scale = 1;
  v.hover_btn = -1;
  v.outputs = g_ptr_array_new();
  v.verify_ppm_path = verify_ppm ? g_strdup(verify_ppm) : NULL;
  v.app.opening = open_existing;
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
  load_viewer_settings(&v);

  /* Strict file validation + lock + load before opening display on
   * --open-existing (matches src/ui.c:5002-5025). */
  GError *err = NULL;
  if (open_existing) {
    GStatBuf info;
    if (!open_path || g_stat(open_path, &info) < 0 || !S_ISREG(info.st_mode)) {
      open_startup_report(
          "FILE_ACCESS: Drawing must be an accessible existing regular file");
      cleanup_wayland(&v);
      cleanup_app(&v);
      return 1;
    }
    v.app.doc = doc_new("Untitled");
    gboolean locked = doc_lock(v.app.doc, open_path, &err);
    if (!locked || !doc_load(v.app.doc, open_path, &err)) {
      const char *code = locked ? "LOAD_FAILED"
                         : (err && strstr(err->message, "already open"))
                             ? "LOCKED"
                             : "FILE_ACCESS";
      char *message = g_strdup_printf("%s: %s", code,
                                      err ? err->message : "unreadable");
      open_startup_report(message);
      g_free(message);
      g_clear_error(&err);
      cleanup_wayland(&v);
      cleanup_app(&v);
      return 1;
    }
  } else if (open_path) {
    v.app.doc = doc_new("Untitled");
    if (!doc_lock(v.app.doc, open_path, &err)) {
      fprintf(stderr, "LOCKED: %s\n", err ? err->message : "busy");
      g_clear_error(&err);
      cleanup_wayland(&v);
      cleanup_app(&v);
      return 1;
    }
    if (!doc_load(v.app.doc, open_path, &err)) {
      GError *rec_err = NULL;
      gboolean rec_saved = FALSE;
      Doc *rec = doc_recover(open_path, &rec_saved, &rec_err);
      if (rec) {
        g_clear_error(&err);
        doc_free(v.app.doc);
        v.app.doc = rec;
        viewer_set_status(&v, "Recovered from backup");
      } else {
        fprintf(stderr, "Cannot open %s: %s\n", open_path,
                err ? err->message : (rec_err ? rec_err->message : "error"));
        g_clear_error(&err);
        g_clear_error(&rec_err);
        cleanup_wayland(&v);
        cleanup_app(&v);
        return 1;
      }
      g_clear_error(&rec_err);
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

  /* Connect Wayland display */
  v.display = wl_display_connect(NULL);
  if (!v.display) {
    const char *msg = "DISPLAY_UNAVAILABLE: Cannot connect to the desktop display";
    if (open_existing)
      open_startup_report(msg);
    else
      fprintf(stderr, "%s\n", msg);
    cleanup_wayland(&v);
    cleanup_app(&v);
    return 1;
  }

  v.xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
  v.registry = wl_display_get_registry(v.display);
  wl_registry_add_listener(v.registry, &registry_listener, &v);
  wl_display_roundtrip(v.display);
  wl_display_roundtrip(v.display);

  if (!v.compositor || !v.shm || !v.wm_base) {
    const char *msg =
        "DISPLAY_UNAVAILABLE: Missing Wayland compositor/shm/xdg_wm_base";
    if (open_existing)
      open_startup_report(msg);
    else
      fprintf(stderr, "%s\n", msg);
    cleanup_wayland(&v);
    cleanup_app(&v);
    return 1;
  }

  v.app.scene = scene_cache_new();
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
    cleanup_wayland(&v);
    cleanup_app(&v);
    return 1;
  }

  v.cursor_theme = wl_cursor_theme_load(NULL, 24, v.shm);
  if (v.cursor_theme) {
    v.cursor_default = wl_cursor_theme_get_cursor(v.cursor_theme, "left_ptr");
    v.cursor_crosshair = wl_cursor_theme_get_cursor(v.cursor_theme, "crosshair");
    v.cursor_grabbing = wl_cursor_theme_get_cursor(v.cursor_theme, "grabbing");
  }
  v.cursor_surface = wl_compositor_create_surface(v.compositor);

  v.surface = wl_compositor_create_surface(v.compositor);
  if (v.viewporter)
    v.viewport = wp_viewporter_get_viewport(v.viewporter, v.surface);
  if (v.frac_mgr) {
    v.frac_scale_obj = wp_fractional_scale_manager_v1_get_fractional_scale(
        v.frac_mgr, v.surface);
    wp_fractional_scale_v1_add_listener(v.frac_scale_obj, &frac_scale_listener,
                                        &v);
  }
  v.xdg_surface = xdg_wm_base_get_xdg_surface(v.wm_base, v.surface);
  xdg_surface_add_listener(v.xdg_surface, &xdg_surface_listener, &v);
  v.xdg_toplevel = xdg_surface_get_toplevel(v.xdg_surface);
  xdg_toplevel_add_listener(v.xdg_toplevel, &xdg_toplevel_listener, &v);
  xdg_toplevel_set_app_id(v.xdg_toplevel, "sidesketch-viewer");
  viewer_update_title(&v);
  wl_surface_commit(v.surface);
  wl_display_flush(v.display);

  v.app.loop = g_main_loop_new(NULL, FALSE);
  WlSource *ws = (WlSource *)g_source_new(&wl_source_funcs, sizeof(WlSource));
  ws->v = &v;
  ws->pfd.fd = wl_display_get_fd(v.display);
  ws->pfd.events = G_IO_IN | G_IO_ERR | G_IO_HUP;
  g_source_add_poll(&ws->base, &ws->pfd);
  g_source_attach(&ws->base, NULL);

  guint sigint_id = g_unix_signal_add(SIGINT, on_signal, &v);
  guint sigterm_id = g_unix_signal_add(SIGTERM, on_signal, &v);

  g_main_loop_run(v.app.loop);

  g_source_remove(sigint_id);
  g_source_remove(sigterm_id);

  if (v.app.doc && v.app.doc->dirty && v.app.doc->path)
    doc_save(v.app.doc, NULL);

  g_source_destroy(&ws->base);
  g_source_unref(&ws->base);
  g_main_loop_unref(v.app.loop);

  cleanup_app(&v);
  cleanup_wayland(&v);
  return 0;
}

