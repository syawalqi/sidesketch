#include "ld.h"
#include "ui_internal.h"
#include <errno.h>
#include <glib-unix.h>
#include <glib/gstdio.h>
#include <signal.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __GLIBC__
#include <malloc.h>
#endif

static const char *palette[] = {"#83baff", "#79e3bd", "#b5a4ff", "#f3c381",
                                "#edf2f8"};
static char g_cli_renderer[32] = "";

const char *ui_renderer_key(int pref) {
  switch (pref) {
  case UI_RENDERER_VULKAN:
    return "vulkan";
  case UI_RENDERER_OPENGL:
    return "opengl";
  case UI_RENDERER_CAIRO:
    return "cairo";
  case UI_RENDERER_AUTO:
  default:
    return "auto";
  }
}

int ui_renderer_from_key(const char *key, gboolean *valid) {
  if (valid)
    *valid = TRUE;
  if (!key || !*key || !strcmp(key, "auto"))
    return UI_RENDERER_AUTO;
  if (!strcmp(key, "vulkan"))
    return UI_RENDERER_VULKAN;
  if (!strcmp(key, "opengl"))
    return UI_RENDERER_OPENGL;
  if (!strcmp(key, "cairo"))
    return UI_RENDERER_CAIRO;
  if (valid)
    *valid = FALSE;
  return UI_RENDERER_AUTO;
}

void app_set_cli_renderer(const char *name) {
  if (!name || !*name) {
    g_cli_renderer[0] = '\0';
    return;
  }
  g_strlcpy(g_cli_renderer, name, sizeof(g_cli_renderer));
}

static void report_status_error(App *a, const char *s) {
  if (g_test_initialized())
    g_error("UI error: %s", s);
  if (a && a->status)
    gtk_label_set_text(GTK_LABEL(a->status), s);
  else
    g_warning("UI error: %s", s);
}

static void report_error(App *a, GError *e) {
  if (e) {
    report_status_error(a, e->message);
    g_error_free(e);
  }
}

static GtkWidget *label_new(const char *s, const char *style) {
  GtkWidget *w = gtk_label_new(s);
  gtk_label_set_xalign(GTK_LABEL(w), 0);
  if (style)
    gtk_widget_add_css_class(w, style);
  return w;
}

static void box_add(GtkWidget *box, GtkWidget *child, gboolean expand) {
  gtk_widget_set_hexpand(child, expand &&
                                      gtk_orientable_get_orientation(
                                          GTK_ORIENTABLE(box)) ==
                                          GTK_ORIENTATION_HORIZONTAL);
  gtk_widget_set_vexpand(child, expand &&
                                      gtk_orientable_get_orientation(
                                          GTK_ORIENTABLE(box)) ==
                                          GTK_ORIENTATION_VERTICAL);
  gtk_box_append(GTK_BOX(box), child);
}

static void box_clear(GtkWidget *box) {
  if (!box)
    return;
  GtkWidget *child = gtk_widget_get_first_child(box);
  while (child) {
    GtkWidget *next = gtk_widget_get_next_sibling(child);
    gtk_box_remove(GTK_BOX(box), child);
    child = next;
  }
}

static void selection_add(App *a, const char *id) {
  g_hash_table_add(a->selection, g_strdup(id));
}

static void set_tool(App *a, const char *tool) {
  if (a->dragging)
    return;
  g_free(a->tool);
  a->tool = g_strdup(tool);
  app_refresh(a);
}

static void save_settings(App *a) {
  if (!a || !a->settings_path)
    return;
  JsonNode *n = json_object_node();
  JsonObject *o = json_node_get_object(n);
  json_object_set_string_member(o, "last",
                                (a->doc && a->doc->path) ? a->doc->path : "");
  json_object_set_boolean_member(o, "grid", a->grid);
  json_object_set_boolean_member(o, "snap", a->snap);
  json_object_set_boolean_member(o, "toolbar_hidden", a->toolbar_hidden);
  json_object_set_string_member(o, "ui_theme", ui_theme_name(a));
  json_object_set_boolean_member(o, "objects_panel_open",
                                 ui_shell_objects_pref(a));
  json_object_set_boolean_member(o, "properties_panel_open",
                                 ui_shell_properties_pref(a));
  json_object_set_string_member(o, "last_side_panel",
                                ui_shell_last_side_pref(a));
  json_object_set_boolean_member(o, "show_start_screen", ui_start_pref(a));
  /* Persist only user preference; never overwrite it with CLI/env overrides. */
  json_object_set_string_member(o, "renderer_preference",
                                ui_renderer_key(a->renderer_pref));
  const GPtrArray *recents = ui_start_recent_paths(a);
  if (recents && recents->len) {
    JsonArray *arr = json_array_new();
    for (guint i = 0; i < recents->len; i++)
      json_array_add_string_element(arr, g_ptr_array_index(recents, i));
    json_object_set_array_member(o, "recent_paths", arr);
  }
  const GPtrArray *removed = ui_start_removed_paths(a);
  if (removed && removed->len) {
    JsonArray *arr = json_array_new();
    for (guint i = 0; i < removed->len; i++)
      json_array_add_string_element(arr, g_ptr_array_index(removed, i));
    json_object_set_array_member(o, "removed_recent_paths", arr);
  }
  char *s = json_string(n, TRUE);
  char *dir = g_path_get_dirname(a->settings_path);
  g_mkdir_with_parents(dir, 0700);
  GError *error = NULL;
  if (!g_file_set_contents_full(a->settings_path, s, -1,
                                G_FILE_SET_CONTENTS_CONSISTENT, 0600, &error)) {
    g_warning("Settings: %s", error->message);
    g_clear_error(&error);
  }
  g_free(dir);
  g_free(s);
  json_node_free(n);
}

/* Keep normal window chrome on Cairo's existing path to avoid spawning SVG
 * image-decoder processes just for window buttons. */
typedef struct {
  App *app;
  int kind;
} ChromeIcon;

static void chrome_draw(GtkDrawingArea *area, cairo_t *cr, int width,
                        int height, gpointer data) {
  (void)width;
  (void)height;
  ChromeIcon *icon = data;
  GdkRGBA color = {0};
  gtk_widget_get_color(GTK_WIDGET(area), &color);
  gdk_cairo_set_source_rgba(cr, &color);
  cairo_set_line_width(cr, 1.7);
  cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
  if (icon->kind < 2) {
    double y = icon->kind ? 10 : 6, other = icon->kind ? 6 : 10;
    cairo_move_to(cr, 4, y);
    cairo_line_to(cr, 8, other);
    cairo_line_to(cr, 12, y);
  } else if (icon->kind == 2) {
    cairo_move_to(cr, 4, 4);
    cairo_line_to(cr, 12, 12);
    cairo_move_to(cr, 12, 4);
    cairo_line_to(cr, 4, 12);
  } else if (icon->kind == 3) {
    cairo_move_to(cr, 4, 11);
    cairo_line_to(cr, 12, 11);
  } else {
    if (gtk_window_is_maximized(GTK_WINDOW(icon->app->window))) {
      cairo_rectangle(cr, 6, 3, 7, 7);
      cairo_rectangle(cr, 3, 6, 7, 7);
    } else {
      cairo_rectangle(cr, 4, 4, 8, 8);
    }
  }
  cairo_stroke(cr);
}

static GtkWidget *chrome_icon(App *a, int kind) {
  GtkWidget *w = gtk_drawing_area_new();
  ChromeIcon *icon = g_new(ChromeIcon, 1);
  *icon = (ChromeIcon){a, kind};
  gtk_widget_set_size_request(w, 16, 16);
  g_object_set_data_full(G_OBJECT(w), "chrome-icon", icon, g_free);
  gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(w), chrome_draw, icon, NULL);
  return w;
}

static void chrome_clicked(GtkButton *button, gpointer data) {
  App *a = data;
  int kind =
      GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "chrome-kind"));
  if (kind == 2)
    gtk_window_close(GTK_WINDOW(a->window));
  else if (kind == 3)
    gtk_window_minimize(GTK_WINDOW(a->window));
  else if (gtk_window_is_maximized(GTK_WINDOW(a->window)))
    gtk_window_unmaximize(GTK_WINDOW(a->window));
  else
    gtk_window_maximize(GTK_WINDOW(a->window));
}

static void chrome_controls(App *a) {
  char *layout = NULL;
  g_object_get(gtk_settings_get_default(), "gtk-decoration-layout", &layout,
               NULL);
  char **sides = g_strsplit(layout ? layout : ":close", ":", 2);
  for (int side = 0; sides[side]; side++) {
    char **tokens = g_strsplit(sides[side], ",", -1);
    int count = (int)g_strv_length(tokens);
    for (int i = 0; i < count; i++) {
      const char *name = tokens[side ? count - 1 - i : i];
      int kind = !strcmp(name, "close")      ? 2
                 : !strcmp(name, "minimize") ? 3
                 : !strcmp(name, "maximize") ? 4
                                             : 0;
      if (!kind)
        continue;
      GtkWidget *b = gtk_button_new();
      gtk_button_set_child(GTK_BUTTON(b), chrome_icon(a, kind));
      gtk_widget_add_css_class(b, "titlebutton");
      gtk_widget_add_css_class(b, name);
      const char *tip = kind == 2   ? "Close"
                        : kind == 3 ? "Minimize"
                                    : "Maximize or restore";
      gtk_widget_set_tooltip_text(b, tip);
      gtk_accessible_update_property(GTK_ACCESSIBLE(b),
                                     GTK_ACCESSIBLE_PROPERTY_LABEL, tip, -1);
      g_object_set_data(G_OBJECT(b), "chrome-kind", GINT_TO_POINTER(kind));
      g_signal_connect(b, "clicked", G_CALLBACK(chrome_clicked), a);
      if (side)
        gtk_header_bar_pack_end(GTK_HEADER_BAR(a->title_label), b);
      else
        gtk_header_bar_pack_start(GTK_HEADER_BAR(a->title_label), b);
    }
    g_strfreev(tokens);
  }
  g_strfreev(sides);
  g_free(layout);
}

static void toolbar_sync(App *a) {
  ui_shell_sync_dock(a);
  if (!a->toolbar_toggle)
    return;
  gtk_button_set_child(GTK_BUTTON(a->toolbar_toggle),
                       chrome_icon(a, a->toolbar_hidden ? 0 : 1));
  gtk_widget_set_tooltip_text(a->toolbar_toggle,
                              a->toolbar_hidden ? "Show toolbar (Ctrl+\\)"
                                                : "Hide toolbar (Ctrl+\\)");
  gtk_accessible_update_property(
      GTK_ACCESSIBLE(a->toolbar_toggle), GTK_ACCESSIBLE_PROPERTY_LABEL,
      a->toolbar_hidden ? "Show toolbar" : "Hide toolbar", -1);
}

static void toggle_toolbar(App *a) {
  ui_shell_toggle_dock(a);
  toolbar_sync(a);
}

static gboolean cleanup_idle(gpointer data) {
  App *a = data;
  if (g_get_monotonic_time() - a->last_activity < 500000 || a->view_timer ||
      a->raster_timer || a->panning || a->dragging || a->saving ||
      a->save_timer)
    return G_SOURCE_CONTINUE;
#ifdef __GLIBC__
  malloc_trim(0);
#endif
  a->cleanup_timer = 0;
  return G_SOURCE_REMOVE;
}

void app_schedule_cleanup(App *a) {
  if (!a->cleanup_timer)
    a->cleanup_timer = g_timeout_add(700, cleanup_idle, a);
}

struct SaveJob {
  GThread *thread;
  char *path, *document;
  DocSnapshot *data;
  guint64 generation, revision;
  gint done;
  gboolean ok;
  GError *error;
  guint timer;
};

static gboolean autosave(gpointer data);

static gpointer save_worker(gpointer data) {
  SaveJob *job = data;
  job->ok = doc_write_segments(job->path, job->data, &job->error);
  g_atomic_int_set(&job->done, 1);
  return NULL;
}

static void finish_save(App *a, gboolean flushing) {
  SaveJob *job = a->saving;
  g_thread_join(job->thread);
  a->saving = NULL;
  if (!g_strcmp0(a->doc->id, job->document) &&
      a->doc->generation == job->generation &&
      !g_strcmp0(a->doc->path, job->path)) {
    a->save_failed = !job->ok;
    if (job->ok)
      a->doc->preserve_backup = FALSE;
    if (job->ok && a->doc->rev == job->revision)
      a->doc->dirty = FALSE;
    if (!job->ok || a->doc->rev == job->revision)
      bridge_changed(a->bridge, job->ok ? "saved" : "save_failed", "human");
  }
  if (job->error) {
    g_warning("Save: %s", job->error->message);
    g_error_free(job->error);
  }
  g_free(job->path);
  doc_snapshot_free(job->data);
  g_free(job->document);
  g_free(job);
  if (!flushing && a->save_pending && a->doc->dirty && !a->save_timer)
    a->save_timer = g_timeout_add(1, autosave, a);
  a->save_pending = FALSE;
  app_refresh(a);
}

static gboolean save_ready(gpointer data) {
  App *a = data;
  if (!g_atomic_int_get(&a->saving->done))
    return G_SOURCE_CONTINUE;
  a->saving->timer = 0;
  finish_save(a, FALSE);
  return G_SOURCE_REMOVE;
}

gboolean app_save(App *a) {
  if (a->save_timer) {
    g_source_remove(a->save_timer);
    a->save_timer = 0;
  }
  if (a->saving) {
    if (a->saving->timer)
      g_source_remove(a->saving->timer);
    finish_save(a, TRUE);
  }
  a->save_pending = FALSE;
  if (!a->doc->dirty)
    return TRUE;
  GError *error = NULL;
  gboolean ok = doc_save(a->doc, &error);
  a->save_failed = !ok;
  if (error) {
    g_warning("Save: %s", error->message);
    g_error_free(error);
  }
  bridge_changed(a->bridge, ok ? "saved" : "save_failed", "human");
  app_refresh(a);
  return ok;
}

static gboolean autosave(gpointer data) {
  App *a = data;
  a->save_timer = 0;
  if (!a->doc->dirty)
    return G_SOURCE_REMOVE;
  if (a->saving) {
    a->save_pending = TRUE;
    return G_SOURCE_REMOVE;
  }
  GError *error = NULL;
  DocSnapshot *snapshot = doc_snapshot(a->doc, &error);
  if (!snapshot || !a->doc->path) {
    doc_snapshot_free(snapshot);
    g_clear_error(&error);
    a->save_failed = TRUE;
    app_refresh(a);
    return G_SOURCE_REMOVE;
  }
  SaveJob *job = g_new0(SaveJob, 1);
  job->path = g_strdup(a->doc->path);
  job->document = g_strdup(a->doc->id);
  job->generation = a->doc->generation;
  job->revision = a->doc->rev;
  job->data = snapshot;
  a->saving = job;
  job->thread = g_thread_new("sidesketch-save", save_worker, job);
  job->timer = g_timeout_add(20, save_ready, a);
  return G_SOURCE_REMOVE;
}

void app_changed(App *a, const char *actor) {
  a->last_activity = g_get_monotonic_time();
  g_free(a->last_actor);
  a->last_actor = g_strdup(actor);
  a->save_failed = FALSE;
  if (a->save_timer)
    g_source_remove(a->save_timer);
  a->save_timer = g_timeout_add(500, autosave, a);
  if (a->bridge) {
    const char *ev = a->doc->last_reverse ? "undo" : "commit";
    bridge_changed(a->bridge, ev, actor);
  }
  app_refresh(a);
  app_schedule_cleanup(a);
}

gboolean app_apply(App *a, JsonArray *cmds, const char *actor, GError **error) {
  guint64 rev = a->doc->rev;
  if (!doc_apply(a->doc, cmds, actor, error))
    return FALSE;
  if (rev != a->doc->rev)
    app_changed(a, actor);
  return TRUE;
}

static gboolean presence_expired(gpointer data);

static HtmlPage *selected_html(App *a) {
  HtmlPage *page = NULL;
  GHashTableIter it;
  gpointer id;
  g_hash_table_iter_init(&it, a->selection);
  while (g_hash_table_iter_next(&it, &id, NULL)) {
    if (!doc_find(a->doc, id))
      continue;
    HtmlPage *found = html_page_for_shape(a->doc, id);
    if (found && page && found != page)
      return NULL;
    if (found)
      page = found;
  }
  return page;
}

void app_refresh(App *a) {
  if (a->agent_actor && !a->presence_timer &&
      g_get_monotonic_time() - a->last_presence < 3000000)
    a->presence_timer = g_timeout_add(3001, presence_expired, a);
  if (!a->window)
    return;
  char *s = g_strdup_printf(
      "%s%s  ·  %u objects  ·  %s%s%s", a->tool ? a->tool : "select",
      a->save_failed  ? "  ·  SAVE FAILED"
      : a->doc->dirty ? "  ·  Saving…"
                      : "  ·  Saved",
      a->doc->shapes->len, a->bridge ? "Live" : "Bridge unavailable",
      a->last_actor ? " · " : "", a->last_actor ? a->last_actor : "");
  gtk_label_set_text(GTK_LABEL(a->status), s);
  g_free(s);
  if (a->html_status) {
    HtmlPage *page = selected_html(a);
    gtk_widget_set_visible(a->html_status, page != NULL);
    if (page)
      gtk_menu_button_set_label(GTK_MENU_BUTTON(a->html_status),
                                page->paused ? "HTML paused" : "HTML page");
  }
  app_navigation_refresh(a);
  s = g_strdup_printf("SideSketch  /  %s%s", a->doc->name,
                      a->doc->dirty ? " •" : "");
  gtk_window_set_title(GTK_WINDOW(a->window), s);
  g_free(s);
  GHashTableIter it;
  gpointer id;
  g_hash_table_iter_init(&it, a->selection);
  while (g_hash_table_iter_next(&it, &id, NULL))
    if (!doc_find(a->doc, id))
      g_hash_table_iter_remove(&it);
  navigator_refresh(a);
  ui_shell_refresh(a);
  if (a->scene)
    scene_cache_set_light(a->scene, ui_theme_is_light(a));
  if (a->popover) {
    GtkWidget *d = g_object_get_data(G_OBJECT(a->popover), "theme-dark");
    GtkWidget *l = g_object_get_data(G_OBJECT(a->popover), "theme-light");
    gboolean light = ui_theme_is_light(a);
    if (d) {
      if (light)
        gtk_widget_remove_css_class(d, "active");
      else
        gtk_widget_add_css_class(d, "active");
    }
    if (l) {
      if (light)
        gtk_widget_add_css_class(l, "active");
      else
        gtk_widget_remove_css_class(l, "active");
    }
  }
  gtk_widget_queue_draw(a->area);
}

static void zoom_at(App *a, double z, double sx, double sy) {
  app_navigation_zoom_at(a, z, sx, sy);
}

static void capture_actual_renderer(App *a, GtkWidget *w) {
  GtkNative *native = gtk_widget_get_native(w);
  GskRenderer *renderer = native ? gtk_native_get_renderer(native) : NULL;
  if (!renderer)
    return;
  const char *name = G_OBJECT_TYPE_NAME(renderer);
  if (name && g_strcmp0(a->actual_renderer, name)) {
    g_free(a->actual_renderer);
    a->actual_renderer = g_strdup(name);
  }
}

static void draw_scene(GtkDrawingArea *area, cairo_t *c, int width, int height,
                       gpointer data) {
  App *a = data;
  a->width = width;
  a->height = height;
  capture_actual_renderer(a, GTK_WIDGET(area));
  if (!a->scene)
    a->scene = scene_cache_new();
  int scale = gtk_widget_get_scale_factor(GTK_WIDGET(area));
  double target_scale =
      g_getenv("SIDESKETCH_GTK4_IGNORE_SCALE") ? 0.0 : (double)scale;
  scene_cache_set_target_scale(a->scene, target_scale);
  scene_cache_set_interactive(a->scene, TRUE);
  if (prototype_draw(a, c))
    return;

  Doc view = *a->doc;
  gboolean translate_drag = a->drag_kind == 1;
  if (a->drag_shapes) {
    view.runtime_owner = &view;
    view.by_id = g_hash_table_new(g_str_hash, g_str_equal);
    view.positions = NULL;
    view.groups = NULL;
    view.shapes = g_ptr_array_new();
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
  if (a->drag_shapes || (a->drag_kind == 4 && a->dragging)) {
    hidden = g_hash_table_new(g_str_hash, g_str_equal);
    GHashTableIter selected;
    gpointer id;
    g_hash_table_iter_init(&selected, a->selection);
    while (g_hash_table_iter_next(&selected, &id, NULL))
      g_hash_table_add(hidden, id);
    for (guint i = 0; a->drag_shapes && i < a->drag_shapes->len; i++)
      g_hash_table_add(hidden, ((Shape *)a->drag_shapes->pdata[i])->id);
    if (a->drag_shapes)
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

  gboolean light = ui_theme_is_light(a);
  scene_cache_set_light(a->scene, light);
  scene_cache_paint(a->scene, c, a->doc, hidden, a->zoom, a->pan_x, a->pan_y,
                    a->width, a->height, app_navigation_approximate(a), a->grid);
  app_navigation_schedule(a);

  cairo_save(c);
  cairo_translate(c, a->pan_x, a->pan_y);
  cairo_scale(c, a->zoom, a->zoom);
  for (guint i = 0; i < dependent->len; i++)
    scene_cache_draw_shape(a->scene, c, &view, g_ptr_array_index(dependent, i));
  g_ptr_array_unref(dependent);
  if (hidden)
    g_hash_table_unref(hidden);
  if (a->drag_shapes && a->drag_shapes->len && translate_drag) {
    Shape *first = g_ptr_array_index(a->drag_shapes, 0),
          *original = doc_find(a->doc, first->id);
    double dx = first->x - original->x, dy = first->y - original->y;
    if (!scene_cache_drag(a->scene, c, &view, a->drag_shapes, a->zoom, dx,
                          dy)) {
      for (guint i = 0; i < a->drag_shapes->len; i++)
        scene_cache_draw_shape(a->scene, c, &view,
                               g_ptr_array_index(a->drag_shapes, i));
    }
  } else if (a->drag_shapes) {
    for (guint i = 0; i < a->drag_shapes->len; i++)
      scene_cache_draw_shape(a->scene, c, &view,
                             g_ptr_array_index(a->drag_shapes, i));
  }
  if (a->preview)
    scene_cache_draw_shape(a->scene, c, &view, a->preview);

  GHashTableIter it;
  gpointer id;
  g_hash_table_iter_init(&it, a->selection);
  while (g_hash_table_iter_next(&it, &id, NULL)) {
    Shape *s = doc_find(a->doc, id);
    if (!s || a->dragging)
      continue;
    double x, y, ww, hh;
    shape_bounds(a->doc, s, &x, &y, &ww, &hh);
    if (light)
      cairo_set_source_rgb(c, .3216, .4196, .4745);
    else
      cairo_set_source_rgb(c, .6235, .6902, .7294);
    cairo_set_line_width(c, 1 / a->zoom);
    double dash[] = {4 / a->zoom, 5 / a->zoom};
    cairo_set_dash(c, dash, 2, 0);
    cairo_rectangle(c, x - 5 / a->zoom, y - 5 / a->zoom, ww + 10 / a->zoom,
                    hh + 10 / a->zoom);
    cairo_stroke(c);
    cairo_set_dash(c, NULL, 0, 0);
    if (g_hash_table_size(a->selection) == 1) {
      for (int k = 0; k < 4; k++) {
        double hx = x + ((k & 1) ? ww : 0), hy = y + ((k & 2) ? hh : 0);
        cairo_rectangle(c, hx - 3 / a->zoom, hy - 3 / a->zoom, 6 / a->zoom,
                        6 / a->zoom);
        if (light)
          cairo_set_source_rgb(c, .9804, .9804, .9686);
        else
          cairo_set_source_rgb(c, .1059, .1137, .1176);
        cairo_fill_preserve(c);
        if (light)
          cairo_set_source_rgb(c, .3216, .4196, .4745);
        else
          cairo_set_source_rgb(c, .6235, .6902, .7294);
        cairo_stroke(c);
      }
    }
  }

  if (a->agent_actor && g_get_monotonic_time() - a->last_presence < 3000000) {
    Shape *highlight = a->highlight ? doc_find(a->doc, a->highlight) : NULL;
    if (highlight) {
      double x, y, w, h;
      shape_bounds(a->doc, highlight, &x, &y, &w, &h);
      if (light)
        cairo_set_source_rgba(c, .18, .48, .39, .18);
      else
        cairo_set_source_rgba(c, .47, .89, .74, .2);
      cairo_rectangle(c, x - 5, y - 5, w + 10, h + 10);
      cairo_fill(c);
    }
    double x = a->agent_cursor.x, y = a->agent_cursor.y;
    if (light)
      cairo_set_source_rgb(c, .18, .48, .39);
    else
      cairo_set_source_rgb(c, .47, .89, .74);
    cairo_set_line_width(c, 2 / a->zoom);
    cairo_move_to(c, x, y);
    cairo_line_to(c, x + 5 / a->zoom, y + 21 / a->zoom);
    cairo_line_to(c, x + 11 / a->zoom, y + 14 / a->zoom);
    cairo_line_to(c, x + 20 / a->zoom, y + 13 / a->zoom);
    cairo_close_path(c);
    cairo_stroke(c);
    PangoLayout *l = pango_cairo_create_layout(c);
    pango_layout_set_text(l, a->agent_actor, -1);
    PangoFontDescription *f = pango_font_description_from_string("Sans 10");
    pango_layout_set_font_description(l, f);
    pango_font_description_free(f);
    cairo_save(c);
    cairo_translate(c, x + 18 / a->zoom, y + 20 / a->zoom);
    cairo_scale(c, 1 / a->zoom, 1 / a->zoom);
    pango_cairo_show_layout(c, l);
    cairo_restore(c);
    g_object_unref(l);
  }
  cairo_restore(c);

  frame_ui_draw(a, c);
  prototype_overlay(a, c);
  if (!a->doc->shapes->len && !a->dragging) {
    PangoLayout *l = pango_cairo_create_layout(c);
    pango_layout_set_text(
        l,
        "Start with a shape.\n\nUse the toolbar, or press R, C, A, P, or "
        "T.\nSpace + drag to pan · Ctrl + wheel to zoom",
        -1);
    pango_layout_set_alignment(l, PANGO_ALIGN_CENTER);
    PangoFontDescription *f = pango_font_description_from_string("Sans 14");
    pango_layout_set_font_description(l, f);
    pango_font_description_free(f);
    int tw, th;
    pango_layout_get_pixel_size(l, &tw, &th);
    if (light)
      cairo_set_source_rgba(c, .380, .420, .404, .85);
    else
      cairo_set_source_rgba(c, .686, .710, .702, .80);
    cairo_move_to(c, (a->width - tw) / 2., (a->height - th) / 2.);
    pango_cairo_show_layout(c, l);
    g_object_unref(l);
  }
  if (a->drag_shapes) {
    g_hash_table_unref(view.by_id);
    g_ptr_array_unref(view.shapes);
  }
}

static void end_gesture(App *a) {
  prototype_cancel_link(a);
  scene_cache_end_drag(a->scene);
  a->dragging = FALSE;
  a->panning = FALSE;
  a->drag_kind = 0;
  if (a->preview) {
    shape_free(a->preview);
    a->preview = NULL;
  }
  if (a->drag_shapes) {
    g_ptr_array_unref(a->drag_shapes);
    a->drag_shapes = NULL;
  }
}

static char *data_path(void) {
  char *dir =
      g_build_filename(g_get_user_data_dir(), LD_STORAGE_ID, "drawings", NULL);
  g_mkdir_with_parents(dir, 0700);
  char *id = g_uuid_string_random(),
       *name = g_strdup_printf("untitled-%s.ldv.json", id),
       *path = g_build_filename(dir, name, NULL);
  g_free(id);
  g_free(name);
  g_free(dir);
  return path;
}

static gboolean switch_doc(App *a, Doc *next) {
  if (a->playing) {
    doc_free(next);
    return FALSE;
  }
  if (!app_save(a)) {
    doc_free(next);
    report_status_error(a,
                        "The current drawing could not be saved before switching.");
    return FALSE;
  }
  ui_inspector_cancel_pending(
      a, "Pending property edit cancelled (document changed)");
  end_gesture(a);
  app_navigation_stop(a);
  scene_cache_free(a->scene);
  a->scene = NULL;
  doc_free(a->doc);
  a->doc = next;
  next->generation = ++a->next_generation;
  g_hash_table_remove_all(a->selection);
  bridge_changed(a->bridge, "document_changed", "human");
  if (a->doc && a->doc->path)
    ui_start_record_recent(a, a->doc->path);
  save_settings(a);
  if (ui_start_is_visible(a))
    ui_start_show_editor(a, TRUE);
  app_fit(a);
  return TRUE;
}

static void open_doc(App *a, const char *path) {
  Doc *d = doc_new("Untitled");
  GError *error = NULL;
  if (!doc_load(d, path, &error)) {
    doc_free(d);
    report_error(a, error);
    return;
  }
  ui_start_unremove_recent(a, path);
  switch_doc(a, d);
}

static gboolean switch_new_drawing(App *a, const char *frame_label, double w,
                                   double h) {
  Doc *d = doc_new("Untitled");
  char *path = data_path();
  GError *e = NULL;
  if (!doc_lock(d, path, &e)) {
    g_free(path);
    doc_free(d);
    report_error(a, e);
    return FALSE;
  }
  g_free(path);
  if (frame_label && *frame_label && w > 0 && h > 0) {
    Shape *fr = shape_new("frame", 0, 0, w, h);
    shape_string_set(&fr->label, frame_label);
    JsonArray *cmds = commands_new();
    commands_add(cmds, command_create(fr));
    GError *ae = NULL;
    doc_apply(d, cmds, "human", &ae);
    g_clear_error(&ae);
    json_array_unref(cmds);
    shape_free(fr);
  }
  d->dirty = TRUE;
  if (!doc_save(d, &e)) {
    doc_free(d);
    report_error(a, e);
    return FALSE;
  }
  return switch_doc(a, d);
}

static void hook_open_path(App *a, const char *path) {
  if (!a || !path || !*path)
    return;
  open_doc(a, path);
}

static void hook_toggle_theme(App *a) {
  if (!a)
    return;
  ui_theme_set(a, ui_theme_is_light(a) ? "dark" : "light");
  save_settings(a);
  app_refresh(a);
}

static void hook_fit_drawing(App *a) {
  if (a)
    app_fit(a);
}

static void hook_cancel_inline_edit(App *a) {
  if (!a)
    return;
  ui_inspector_cancel_pending(a, NULL);
  if (a->dragging)
    end_gesture(a);
}

void app_reveal_editor(App *a, gboolean fit_or_explicit) {
  if (!a || !ui_start_is_visible(a))
    return;
  if (a->width <= 1 || a->height <= 1) {
    int ww = a->window ? gtk_widget_get_width(a->window) : 1280;
    int wh = a->window ? gtk_widget_get_height(a->window) : 800;
    if (ww <= 1)
      ww = 1280;
    if (wh <= 1)
      wh = 800;
    a->width = MAX(320, ww);
    a->height = MAX(240, wh - 78);
  }
  ui_start_show_editor(a, fit_or_explicit);
}

static void action(App *a, const char *name) {
  if (a->playing && strcmp(name, "save"))
    return;
  if (a->popover)
    gtk_popover_popdown(GTK_POPOVER(a->popover));
  if (!strcmp(name, "html-select") || !strcmp(name, "html-detach")) {
    HtmlPage *page = selected_html(a);
    if (!page || a->dragging || g_hash_table_size(a->locked))
      return;
    if (a->html_status)
      gtk_popover_popdown(
          gtk_menu_button_get_popover(GTK_MENU_BUTTON(a->html_status)));
    if (!strcmp(name, "html-select")) {
      g_hash_table_remove_all(a->selection);
      GHashTableIter it;
      gpointer id;
      g_hash_table_iter_init(&it, page->members);
      while (g_hash_table_iter_next(&it, &id, NULL))
        if (doc_find(a->doc, id))
          selection_add(a, id);
      app_refresh(a);
    } else {
      GError *e = NULL;
      char *id = g_strdup(page->id);
      if (doc_apply_html(a->doc, id, NULL, NULL, "human", FALSE, &e))
        app_changed(a, "human");
      else
        report_error(a, e);
      g_free(id);
      app_schedule_cleanup(a);
    }
    return;
  }
  if (!strcmp(name, "toggle-toolbar")) {
    toggle_toolbar(a);
    return;
  }
  if (!strcmp(name, "toggle-interface")) {
    ui_shell_set_interface_hidden(a, !ui_shell_interface_hidden(a));
    if (a->area)
      gtk_widget_grab_focus(a->area);
    return;
  }
  if (!strcmp(name, "home")) {
    ui_start_show(a, FALSE);
    return;
  }
  if (!strcmp(name, "undo") || !strcmp(name, "redo")) {
    if (a->dragging || g_hash_table_size(a->locked))
      return;
    GError *e = NULL;
    if (doc_undo(a->doc, !strcmp(name, "redo"), &e))
      app_changed(a, "human");
    else
      g_clear_error(&e);
    return;
  }
  if (!strcmp(name, "save")) {
    if (!app_save(a))
      report_status_error(a, "The drawing could not be saved.");
    return;
  }
  if (!strcmp(name, "new")) {
    switch_new_drawing(a, NULL, 0, 0);
    return;
  }
  if (!strcmp(name, "fit")) {
    app_fit(a);
    return;
  }
  if (!strcmp(name, "reset")) {
    zoom_at(a, 1, a->width / 2., a->height / 2.);
    return;
  }
  if (!strcmp(name, "in")) {
    zoom_at(a, a->zoom * 1.2, a->width / 2., a->height / 2.);
    return;
  }
  if (!strcmp(name, "out")) {
    zoom_at(a, a->zoom / 1.2, a->width / 2., a->height / 2.);
    return;
  }
  if (!strcmp(name, "quit")) {
    gtk_window_close(GTK_WINDOW(a->window));
    return;
  }
}

static void clicked(GtkButton *button, gpointer data) {
  App *a = data;
  const char *tool = g_object_get_data(G_OBJECT(button), "tool"),
             *act = g_object_get_data(G_OBJECT(button), "action");
  if (tool) {
    set_tool(a, tool);
    GtkWidget *pop = g_object_get_data(G_OBJECT(button), "popover");
    if (pop)
      gtk_popover_popdown(GTK_POPOVER(pop));
  } else if (act) {
    action(a, act);
  }
}

static GtkWidget *button(App *a, const char *label, const char *act,
                         const char *tip) {
  GtkWidget *b = label ? gtk_button_new_with_label(label) : gtk_button_new();
  g_object_set_data_full(G_OBJECT(b), "action", g_strdup(act), g_free);
  if (tip)
    gtk_widget_set_tooltip_text(b, tip);
  g_signal_connect(b, "clicked", G_CALLBACK(clicked), a);
  return b;
}

static void grid_changed(GtkCheckButton *b, gpointer data) {
  App *a = data;
  a->grid = gtk_check_button_get_active(b);
  save_settings(a);
  app_refresh(a);
}

static void snap_changed(GtkCheckButton *b, gpointer data) {
  App *a = data;
  a->snap = gtk_check_button_get_active(b);
  save_settings(a);
}

static GtkWidget *settings_popover(App *a, GtkWidget *anchor) {
  (void)anchor;
  GtkWidget *p = gtk_popover_new(),
            *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
  gtk_widget_set_margin_start(box, 16);
  gtk_widget_set_margin_end(box, 16);
  gtk_widget_set_margin_top(box, 16);
  gtk_widget_set_margin_bottom(box, 16);
  box_add(box, label_new("Canvas", "heading"), FALSE);
  GtkWidget *b = gtk_check_button_new_with_label("Show dot grid");
  gtk_check_button_set_active(GTK_CHECK_BUTTON(b), a->grid);
  g_signal_connect(b, "toggled", G_CALLBACK(grid_changed), a);
  box_add(box, b, FALSE);
  b = gtk_check_button_new_with_label("Snap to grid (24 units)");
  gtk_check_button_set_active(GTK_CHECK_BUTTON(b), a->snap);
  g_signal_connect(b, "toggled", G_CALLBACK(snap_changed), a);
  box_add(box, b, FALSE);
  box_add(box, button(a, "Fit drawing", "fit", NULL), FALSE);
  gtk_popover_set_child(GTK_POPOVER(p), box);
  return p;
}

static void recent_clicked(GtkButton *b, gpointer data) {
  App *a = data;
  if (a->popover)
    gtk_popover_popdown(GTK_POPOVER(a->popover));
  open_doc(a, g_object_get_data(G_OBJECT(b), "path"));
}

static void show_start_pref_toggled(GtkCheckButton *b, gpointer data) {
  App *a = data;
  gboolean active = gtk_check_button_get_active(b);
  if (active == ui_start_pref(a))
    return;
  ui_start_set_pref(a, active);
  save_settings(a);
}

static void menu_recent_refresh(GtkWidget *popover, gpointer data) {
  App *a = data;
  GtkWidget *start_chk = g_object_get_data(G_OBJECT(popover), "start-pref");
  if (start_chk)
    gtk_check_button_set_active(GTK_CHECK_BUTTON(start_chk),
                                ui_start_pref(a));
  GtkWidget *box = g_object_get_data(G_OBJECT(popover), "recent-list");
  box_clear(box);
  char *dir =
      g_build_filename(g_get_user_data_dir(), LD_STORAGE_ID, "drawings", NULL);
  GDir *gd = g_dir_open(dir, 0, NULL);
  if (gd) {
    box_add(box, gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE);
    box_add(box, label_new("Recent drawings", "muted"), FALSE);
    const char *name;
    int count = 0;
    while ((name = g_dir_read_name(gd)) && count < 8) {
      if (g_str_has_suffix(name, ".ldv.json")) {
        char *path = g_build_filename(dir, name, NULL);
        char *title = ui_drawing_title_from_header(path, name);
        GtkWidget *b = gtk_button_new_with_label(title);
        g_object_set_data_full(G_OBJECT(b), "path", path, g_free);
        g_signal_connect(b, "clicked", G_CALLBACK(recent_clicked), a);
        box_add(box, b, FALSE);
        g_free(title);
        count++;
      }
    }
    g_dir_close(gd);
  }
  g_free(dir);
}

static void appearance_clicked(GtkButton *b, gpointer data) {
  App *a = data;
  const char *theme = g_object_get_data(G_OBJECT(b), "theme-name");
  ui_theme_set(a, theme);
  save_settings(a);
  app_refresh(a);
}

static GtkWidget *menu_popover(App *a, GtkWidget *anchor) {
  (void)anchor;
  GtkWidget *p = gtk_popover_new(),
            *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
  gtk_widget_set_margin_start(box, 12);
  gtk_widget_set_margin_end(box, 12);
  gtk_widget_set_margin_top(box, 12);
  gtk_widget_set_margin_bottom(box, 12);
  const char *names[] = {"Your drawings (Home)",
                         "New drawing",
                         "Open…",
                         "Save",
                         "Save as…",
                         "Rename…",
                         "Duplicate…",
                         "Clear drawing",
                         "Export…",
                         "Copy as SVG",
                         "Hide interface",
                         "Help",
                         "Quit"},
             *acts[] = {"home",   "new",      "open",  "save",     "saveas",
                        "rename", "duplicate", "clear", "export",  "copy-svg",
                        "toggle-interface", "help", "quit"};
  for (guint i = 0; i < G_N_ELEMENTS(names); i++) {
    GtkWidget *item = button(a, names[i], acts[i], NULL);
    const char *act = acts[i];
    if (strcmp(act, "home") && strcmp(act, "new") && strcmp(act, "save") &&
        strcmp(act, "toggle-interface") && strcmp(act, "quit")) {
      gtk_widget_set_sensitive(item, FALSE);
      gtk_widget_set_tooltip_text(item, "Available in later G2–G4 checkpoints");
    }
    box_add(box, item, FALSE);
  }
  GtkWidget *hist = button(a, "Shared history…", "history",
                           "Available in later G4 checkpoint");
  gtk_widget_set_sensitive(hist, FALSE);
  box_add(box, hist, FALSE);
  box_add(box, gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE);
  box_add(box, label_new("Appearance", "muted"), FALSE);
  GtkWidget *trow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  gtk_box_set_homogeneous(GTK_BOX(trow), TRUE);
  gtk_widget_add_css_class(trow, "quiet-seg");
  GtkWidget *dark_btn = gtk_button_new_with_label("Dark");
  GtkWidget *light_btn = gtk_button_new_with_label("Light");
  gtk_accessible_update_property(GTK_ACCESSIBLE(dark_btn),
                                 GTK_ACCESSIBLE_PROPERTY_LABEL, "Dark theme",
                                 -1);
  gtk_accessible_update_property(GTK_ACCESSIBLE(light_btn),
                                 GTK_ACCESSIBLE_PROPERTY_LABEL, "Light theme",
                                 -1);
  g_object_set_data(G_OBJECT(dark_btn), "theme-name", "dark");
  g_object_set_data(G_OBJECT(light_btn), "theme-name", "light");
  g_signal_connect(dark_btn, "clicked", G_CALLBACK(appearance_clicked), a);
  g_signal_connect(light_btn, "clicked", G_CALLBACK(appearance_clicked), a);
  box_add(trow, dark_btn, TRUE);
  box_add(trow, light_btn, TRUE);
  box_add(box, trow, FALSE);
  GtkWidget *start_chk =
      gtk_check_button_new_with_label("Show Home on startup");
  gtk_check_button_set_active(GTK_CHECK_BUTTON(start_chk), ui_start_pref(a));
  g_signal_connect(start_chk, "toggled", G_CALLBACK(show_start_pref_toggled),
                   a);
  box_add(box, start_chk, FALSE);
  g_object_set_data(G_OBJECT(p), "start-pref", start_chk);
  g_object_set_data(G_OBJECT(p), "theme-dark", dark_btn);
  g_object_set_data(G_OBJECT(p), "theme-light", light_btn);
  GtkWidget *recent = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
  box_add(box, recent, FALSE);
  g_object_set_data(G_OBJECT(p), "recent-list", recent);
  GtkWidget *scroll = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER,
                                 GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(scroll), 230);
  gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), 520);
  gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll),
                                                   TRUE);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), box);
  gtk_popover_set_child(GTK_POPOVER(p), scroll);
  g_signal_connect(p, "show", G_CALLBACK(menu_recent_refresh), a);
  a->popover = p;
  return p;
}

static gboolean on_close_request(GtkWindow *w, gpointer data) {
  (void)w;
  App *a = data;
  ui_inspector_cancel_pending(a, NULL);
  if (a->dragging)
    end_gesture(a);
  app_save(a);
  save_settings(a);
  if (a->loop && g_main_loop_is_running(a->loop))
    g_main_loop_quit(a->loop);
  return TRUE;
}

static gboolean first_fit(gpointer data) {
  if (!ui_start_is_visible(data))
    app_fit(data);
  return G_SOURCE_REMOVE;
}

static gboolean signal_quit(gpointer data) {
  gtk_window_close(GTK_WINDOW(((App *)data)->window));
  return G_SOURCE_CONTINUE;
}

static gboolean presence_expired(gpointer data) {
  App *a = data;
  a->presence_timer = 0;
  if (a->agent_actor) {
    gint64 age = g_get_monotonic_time() - a->last_presence;
    if (age < 3000000) {
      a->presence_timer =
          g_timeout_add((guint)((3000000 - age) / 1000 + 1), presence_expired, a);
      return G_SOURCE_REMOVE;
    }
  }
  gtk_widget_queue_draw(a->area);
  return G_SOURCE_REMOVE;
}

static gboolean on_key_pressed(GtkEventControllerKey *controller, guint keyval,
                               guint keycode, GdkModifierType state,
                               gpointer data) {
  (void)controller;
  (void)keycode;
  App *a = data;
  GdkModifierType mod = gtk_accelerator_get_default_mod_mask();
  gboolean ctrl = (state & GDK_CONTROL_MASK) != 0;
  gboolean shift = (state & GDK_SHIFT_MASK) != 0;

  if (ctrl && keyval == GDK_KEY_q) {
    action(a, "quit");
    return TRUE;
  }
  if (ctrl && keyval == GDK_KEY_n) {
    action(a, "new");
    return TRUE;
  }
  if (ctrl && keyval == GDK_KEY_s) {
    action(a, "save");
    return TRUE;
  }
  if (ui_start_is_visible(a))
    return FALSE;
  if (keyval == GDK_KEY_Escape && ui_shell_interface_hidden(a)) {
    action(a, "toggle-interface");
    return TRUE;
  }
  if ((keyval == GDK_KEY_Tab && !(state & mod)) ||
      (ctrl && keyval == GDK_KEY_backslash) ||
      (ctrl && shift && (keyval == GDK_KEY_H || keyval == GDK_KEY_h))) {
    if (keyval == GDK_KEY_backslash)
      action(a, "toggle-toolbar");
    else
      action(a, "toggle-interface");
    return TRUE;
  }
  if (keyval == GDK_KEY_F2 ||
      (ctrl && (keyval == GDK_KEY_f || keyval == GDK_KEY_F))) {
    ui_shell_toggle_objects(a, TRUE,
                            keyval == GDK_KEY_f || keyval == GDK_KEY_F);
    return TRUE;
  }
  if (keyval == GDK_KEY_F3) {
    ui_shell_toggle_properties(a, TRUE);
    return TRUE;
  }
  if (keyval == GDK_KEY_equal || keyval == GDK_KEY_plus ||
      keyval == GDK_KEY_KP_Add) {
    action(a, "in");
    return TRUE;
  }
  if (keyval == GDK_KEY_minus || keyval == GDK_KEY_KP_Subtract) {
    action(a, "out");
    return TRUE;
  }
  if (keyval == GDK_KEY_0 || keyval == GDK_KEY_KP_0) {
    action(a, "reset");
    return TRUE;
  }
  if (keyval == GDK_KEY_1 || keyval == GDK_KEY_KP_1) {
    action(a, "fit");
    return TRUE;
  }
  return FALSE;
}

static void hook_trigger_action(App *a, const char *name) {
  if (a && name)
    action(a, name);
}

static void hook_set_tool(App *a, const char *tool) {
  if (a && tool)
    set_tool(a, tool);
}

static void hook_zoom_step(App *a, int delta) {
  if (!a || delta == 0)
    return;
  action(a, delta > 0 ? "in" : "out");
}

static void responsive_legacy(App *a, int width, int height) {
  (void)height;
  static int last = 1280;
  if (!a || !a->toolbar_toggle || width <= 0)
    return;
  if (width < 740 && last >= 740 && !a->toolbar_hidden) {
    ui_shell_sync_dock(a);
    toolbar_sync(a);
  }
  last = width;
}

static void on_area_resize(GtkDrawingArea *area, int width, int height,
                           gpointer data) {
  (void)area;
  App *a = data;
  a->width = width;
  a->height = height;
  ui_shell_on_area_allocate(a, width, height);
  ui_start_on_editor_allocated(a);
}

static void on_surface_size_changed(GdkSurface *surface, GParamSpec *pspec,
                                    gpointer data) {
  (void)surface;
  (void)pspec;
  GtkWidget *win = GTK_WIDGET(data);
  App *a = win ? g_object_get_data(G_OBJECT(win), "ld-app") : NULL;
  if (!a || !a->window)
    return;
  int w = gtk_widget_get_width(a->window);
  int h = gtk_widget_get_height(a->window);
  if (w > 0 && h > 0)
    ui_shell_on_window_allocate(a, w, h);
}

static void on_window_size_notify(GObject *obj, GParamSpec *pspec,
                                  gpointer data) {
  (void)obj;
  (void)pspec;
  App *a = data;
  if (!a || !a->window)
    return;
  int w = gtk_widget_get_width(a->window);
  int h = gtk_widget_get_height(a->window);
  if (w > 0 && h > 0)
    ui_shell_on_window_allocate(a, w, h);
}

static void on_window_realize(GtkWidget *w, gpointer data) {
  App *a = data;
  GtkNative *native = GTK_NATIVE(w);
  GdkSurface *surface = native ? gtk_native_get_surface(native) : NULL;
  if (surface) {
    g_signal_connect_object(surface, "notify::width",
                            G_CALLBACK(on_surface_size_changed), a->window, 0);
    g_signal_connect_object(surface, "notify::height",
                            G_CALLBACK(on_surface_size_changed), a->window, 0);
  }
}

static void open_startup_report(const char *error_text) {
  JsonNode *n = json_object_node();
  JsonObject *o = json_node_get_object(n);
  json_object_set_boolean_member(o, "ok", error_text == NULL);
  if (error_text)
    json_object_set_string_member(o, "error", error_text);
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

static gboolean open_startup_ready(gpointer data) {
  App *a = data;
  app_fit(a);
  a->opening = FALSE;
  open_startup_report(NULL);
  return G_SOURCE_REMOVE;
}

static void load_settings_file(App *a, gboolean *pref_objects,
                               gboolean *pref_properties,
                               gboolean *pref_show_start, char **pref_last_side,
                               char **pref_theme, GPtrArray *pref_recents,
                               GPtrArray *pref_removed) {
  char *settings = NULL;
  a->renderer_pref = UI_RENDERER_AUTO;
  if (!g_file_get_contents(a->settings_path, &settings, NULL, NULL))
    return;
  JsonNode *n = json_parse(settings, NULL);
  if (n && JSON_NODE_HOLDS_OBJECT(n)) {
    JsonObject *o = json_node_get_object(n);
    a->grid = jbool(o, "grid", TRUE);
    a->snap = jbool(o, "snap", FALSE);
    a->toolbar_hidden = jbool(o, "toolbar_hidden", FALSE);
    *pref_objects = jbool(o, "objects_panel_open", FALSE);
    *pref_properties = jbool(o, "properties_panel_open", FALSE);
    *pref_show_start = jbool(o, "show_start_screen", TRUE);
    const char *ls = jstr(o, "last_side_panel", "objects");
    if (*ls) {
      g_free(*pref_last_side);
      *pref_last_side = g_strdup(ls);
    }
    const char *th = jstr(o, "ui_theme", "dark");
    if (*th) {
      g_free(*pref_theme);
      *pref_theme = g_strdup(th);
    }
    const char *rp = jstr(o, "renderer_preference", "auto");
    gboolean valid = FALSE;
    int parsed = ui_renderer_from_key(rp, &valid);
    a->renderer_pref = valid ? parsed : UI_RENDERER_AUTO;
    if (json_object_has_member(o, "recent_paths")) {
      JsonNode *rn = json_object_get_member(o, "recent_paths");
      if (JSON_NODE_HOLDS_ARRAY(rn)) {
        JsonArray *arr = json_node_get_array(rn);
        for (guint i = 0; i < json_array_get_length(arr) && i < 20; i++) {
          const char *rp_item = json_array_get_string_element(arr, i);
          if (rp_item && *rp_item)
            g_ptr_array_add(pref_recents, g_strdup(rp_item));
        }
      }
    }
    if (json_object_has_member(o, "removed_recent_paths")) {
      JsonNode *rmn = json_object_get_member(o, "removed_recent_paths");
      if (JSON_NODE_HOLDS_ARRAY(rmn)) {
        JsonArray *arr = json_node_get_array(rmn);
        for (guint i = 0; i < json_array_get_length(arr) && i < 200; i++) {
          const char *rm_item = json_array_get_string_element(arr, i);
          if (rm_item && *rm_item)
            g_ptr_array_add(pref_removed, g_strdup(rm_item));
        }
      }
    }
  }
  if (n)
    json_node_free(n);
  g_free(settings);
}

static void apply_startup_renderer(App *a) {
  if (g_cli_renderer[0]) {
    a->renderer_source = UI_RENDERER_SRC_CLI;
    if (!strcmp(g_cli_renderer, "auto"))
      g_unsetenv("GSK_RENDERER");
    else
      g_setenv("GSK_RENDERER", g_cli_renderer, TRUE);
    return;
  }
  const char *env_renderer = g_getenv("GSK_RENDERER");
  if (env_renderer && *env_renderer) {
    a->renderer_source = UI_RENDERER_SRC_ENV;
    return;
  }
  if (a->renderer_pref != UI_RENDERER_AUTO) {
    a->renderer_source = UI_RENDERER_SRC_SETTINGS;
    g_setenv("GSK_RENDERER", ui_renderer_key(a->renderer_pref), TRUE);
    return;
  }
  a->renderer_source = UI_RENDERER_SRC_DEFAULT;
}

static int app_run_full(int argc, char **argv, const char *path,
                        const char *new_name, gboolean strict) {
  (void)argc;
  (void)argv;
  Doc *opened = NULL;
  if (strict) {
    signal(SIGPIPE, SIG_IGN);
    GStatBuf info;
    GError *error = NULL;
    if (g_stat(path, &info) < 0 || !S_ISREG(info.st_mode)) {
      open_startup_report(
          "FILE_ACCESS: Drawing must be an accessible existing regular file");
      return 1;
    }
    opened = doc_new("Untitled");
    gboolean locked = doc_lock(opened, path, &error);
    if (!locked || !doc_load(opened, path, &error)) {
      const char *code = locked ? "LOAD_FAILED"
                         : strstr(error->message, "already open")
                             ? "LOCKED"
                             : "FILE_ACCESS";
      char *message = g_strdup_printf("%s: %s", code, error->message);
      open_startup_report(message);
      g_free(message);
      g_clear_error(&error);
      doc_free(opened);
      return 1;
    }
  }

  App a = {0};
  a.opening = strict;
  a.tool = g_strdup("select");
  a.stroke = g_strdup(palette[0]);
  a.fill = g_strdup("none");
  a.line_width = 2;
  a.zoom = 1;
  a.grid = TRUE;
  a.selection = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  a.locked = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  a.settings_path = g_build_filename(g_get_user_config_dir(), LD_STORAGE_ID,
                                     "settings.json", NULL);
  char *initial = path ? g_canonicalize_filename(path, NULL) : NULL;
  gboolean pref_objects = FALSE, pref_properties = FALSE, pref_show_start = TRUE;
  char *pref_last_side = g_strdup("objects");
  char *pref_theme = g_strdup("dark");
  GPtrArray *pref_recents = g_ptr_array_new_with_free_func(g_free);
  GPtrArray *pref_removed = g_ptr_array_new_with_free_func(g_free);
  load_settings_file(&a, &pref_objects, &pref_properties, &pref_show_start,
                     &pref_last_side, &pref_theme, pref_recents, pref_removed);
  apply_startup_renderer(&a);

  if (strict) {
    if (!gtk_init_check()) {
      open_startup_report(
          "DISPLAY_UNAVAILABLE: Cannot connect to the desktop display");
      doc_free(opened);
      g_ptr_array_unref(pref_recents);
      g_ptr_array_unref(pref_removed);
      g_free(pref_last_side);
      g_free(pref_theme);
      g_free(initial);
      g_hash_table_unref(a.selection);
      g_hash_table_unref(a.locked);
      g_free(a.tool);
      g_free(a.stroke);
      g_free(a.fill);
      g_free(a.settings_path);
      return 1;
    }
  } else {
    gtk_init();
  }

  GtkSettings *gtk_settings = gtk_settings_get_default();
  if (gtk_settings)
    g_object_set(gtk_settings, "gtk-enable-animations", FALSE, NULL);

  ui_theme_init(&a, pref_theme);
  g_free(pref_theme);
  ui_theme_apply(&a);
  ui_start_init(&a, pref_show_start);
  ui_start_set_recent_paths(&a, pref_recents);
  ui_start_set_removed_paths(&a, pref_removed);
  g_ptr_array_unref(pref_recents);
  g_ptr_array_unref(pref_removed);

  guint sigterm = 0, sigint = 0, fit_timer = 0;
  int exit_code = 0;
  GError *startup_error = NULL;
  a.doc = opened ? opened
                 : doc_new(new_name && *new_name ? new_name : "Untitled");
  a.next_generation = 1;
  a.doc->generation = a.next_generation;
  if (!strict && initial && g_file_test(initial, G_FILE_TEST_EXISTS)) {
    if (!doc_lock(a.doc, initial, &startup_error) ||
        !doc_load(a.doc, initial, &startup_error)) {
      char *bak = g_strconcat(initial, ".bak", NULL);
      if (g_file_test(bak, G_FILE_TEST_IS_REGULAR)) {
        GError *e = NULL;
        gboolean saved = FALSE;
        Doc *rec = doc_recover(initial, &saved, &e);
        if (rec) {
          doc_free(a.doc);
          a.doc = rec;
          a.doc->generation = a.next_generation;
          a.save_failed = !saved;
          g_clear_error(&startup_error);
          startup_error = e;
          e = NULL;
        }
        g_clear_error(&e);
      }
      g_free(bak);
    }
  } else if (!strict && initial) {
    if (doc_lock(a.doc, initial, &startup_error)) {
      a.doc->dirty = TRUE;
      doc_save(a.doc, &startup_error);
    }
  }
  if (!a.doc->path) {
    char *p = data_path();
    GError *e = NULL;
    if (doc_lock(a.doc, p, &e)) {
      a.doc->dirty = TRUE;
      doc_save(a.doc, &e);
    }
    if (e) {
      g_printerr("%s\n", e->message);
      g_clear_error(&e);
    }
    g_free(p);
  }
  g_free(initial);

  a.loop = g_main_loop_new(NULL, FALSE);
  a.window = gtk_window_new();
  g_object_set_data(G_OBJECT(a.window), "ld-app", &a);
  gtk_window_set_default_size(GTK_WINDOW(a.window), 1280, 800);
  gtk_widget_set_size_request(a.window, 640, 480);
  gtk_window_set_title(GTK_WINDOW(a.window), "SideSketch");
  gtk_window_set_default_icon_name("sidesketch");

  UiHooks hooks = {
      .trigger_action = hook_trigger_action,
      .set_tool = hook_set_tool,
      .save_settings = save_settings,
      .build_menu_popover = menu_popover,
      .build_settings_popover = settings_popover,
      .build_chrome = chrome_controls,
      .zoom_step = hook_zoom_step,
      .responsive_legacy = responsive_legacy,
      .switch_new_drawing = switch_new_drawing,
      .open_path = hook_open_path,
      .toggle_theme = hook_toggle_theme,
      .fit_drawing = hook_fit_drawing,
      .cancel_inline_edit = hook_cancel_inline_edit,
  };
  GtkWidget *workspace = NULL, *overlay = NULL;
  ui_shell_create(&a, &hooks, &workspace, &overlay);
  navigator_create(&a, workspace);
  box_add(workspace, overlay, TRUE);
  frame_ui_create(&a);
  prototype_create(&a, overlay);

  GtkWidget *html_popover = gtk_popover_new(),
            *html_actions = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_widget_set_margin_start(html_actions, 12);
  gtk_widget_set_margin_end(html_actions, 12);
  gtk_widget_set_margin_top(html_actions, 12);
  gtk_widget_set_margin_bottom(html_actions, 12);
  box_add(html_actions,
          label_new("Canvas revisions pause HTML replacement.", "muted"),
          FALSE);
  box_add(html_actions, button(&a, "Select page", "html-select", NULL), FALSE);
  box_add(html_actions,
          button(&a, "Keep shapes, detach HTML", "html-detach", NULL), FALSE);
  gtk_popover_set_child(GTK_POPOVER(html_popover), html_actions);
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(a.html_status), html_popover);

  ui_shell_finalize(&a);
  gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(a.area), draw_scene, &a,
                                 NULL);
  g_signal_connect(a.area, "resize", G_CALLBACK(on_area_resize), &a);
  g_signal_connect(a.window, "realize", G_CALLBACK(on_window_realize), &a);
  g_signal_connect(a.window, "notify::default-width",
                   G_CALLBACK(on_window_size_notify), &a);
  g_signal_connect(a.window, "notify::default-height",
                   G_CALLBACK(on_window_size_notify), &a);
  g_signal_connect(a.window, "close-request", G_CALLBACK(on_close_request), &a);

  GtkEventController *keys = gtk_event_controller_key_new();
  g_signal_connect(keys, "key-pressed", G_CALLBACK(on_key_pressed), &a);
  gtk_widget_add_controller(a.window, keys);

  GError *bridge_error = NULL;
  a.bridge = bridge_start(&a, &bridge_error);
  if (strict && !a.bridge) {
    char *message =
        g_strdup_printf("STARTUP_FAILED: %s", bridge_error->message);
    open_startup_report(message);
    a.opening = FALSE;
    g_free(message);
    g_clear_error(&bridge_error);
    exit_code = 1;
    goto finish;
  }

  gtk_window_present(GTK_WINDOW(a.window));
  ui_shell_apply_prefs(&a, pref_objects, pref_properties, pref_last_side);
  g_clear_pointer(&pref_last_side, g_free);
  toolbar_sync(&a);
  if (!strict && a.doc && a.doc->path) {
    if (path != NULL)
      ui_start_unremove_recent(&a, a.doc->path);
    ui_start_record_recent(&a, a.doc->path);
  }
  gboolean explicit_editor = (path != NULL || new_name != NULL || strict);
  if (!explicit_editor && ui_start_pref(&a)) {
    ui_start_show(&a, TRUE);
    app_refresh(&a);
    GtkWidget *search = ui_start_search_entry(&a);
    if (search)
      gtk_widget_grab_focus(search);
  } else {
    ui_shell_select_page(&a, "editor");
    app_refresh(&a);
    gtk_widget_grab_focus(a.area);
    fit_timer = g_timeout_add(100, strict ? open_startup_ready : first_fit, &a);
  }
  sigterm = g_unix_signal_add(SIGTERM, signal_quit, &a);
  sigint = g_unix_signal_add(SIGINT, signal_quit, &a);
  if (startup_error)
    report_error(&a, startup_error);
  if (bridge_error)
    report_error(&a, bridge_error);
  save_settings(&a);
  g_main_loop_run(a.loop);

finish:
  if (fit_timer) {
    GSource *fit = g_main_context_find_source_by_id(NULL, fit_timer);
    if (fit)
      g_source_destroy(fit);
  }
  if (a.opening)
    open_startup_report("STARTUP_FAILED: Editor closed before readiness");
  if (a.save_timer)
    g_source_remove(a.save_timer);
  if (a.preview_timer)
    g_source_remove(a.preview_timer);
  if (a.presence_timer)
    g_source_remove(a.presence_timer);
  app_navigation_stop(&a);
  if (a.cleanup_timer)
    g_source_remove(a.cleanup_timer);
  if (sigterm)
    g_source_remove(sigterm);
  if (sigint)
    g_source_remove(sigint);
  if (a.saving)
    app_save(&a);
  if (a.window)
    g_object_set_data(G_OBJECT(a.window), "ld-app", NULL);
  prototype_free(&a);
  bridge_stop(a.bridge);
  scene_cache_free(a.scene);
  a.bridge = NULL;
  navigator_free(&a);
  ui_inspector_cancel_pending(&a, NULL);
  ui_shell_free(&a);
  ui_start_free(&a);
  ui_theme_free(&a);
  g_free(pref_last_side);
  if (a.window)
    gtk_window_destroy(GTK_WINDOW(a.window));
  g_clear_pointer(&a.loop, g_main_loop_unref);
  doc_free(a.doc);
  g_hash_table_unref(a.selection);
  g_hash_table_unref(a.locked);
  g_free(a.tool);
  g_free(a.stroke);
  g_free(a.fill);
  g_free(a.last_actor);
  g_free(a.agent_actor);
  g_free(a.highlight);
  g_free(a.settings_path);
  g_free(a.actual_renderer);
  return exit_code;
}

int app_run(int argc, char **argv, const char *path) {
  return app_run_full(argc, argv, path, NULL, FALSE);
}

int app_new(int argc, char **argv, const char *name) {
  return app_run_full(argc, argv, NULL, name, FALSE);
}

int app_open_existing(int argc, char **argv, const char *path) {
  return app_run_full(argc, argv, path, NULL, TRUE);
}
