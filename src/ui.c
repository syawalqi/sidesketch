#include "ld.h"
#include "ui_internal.h"
#include <errno.h>
#include <fcntl.h>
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

static Shape *selected_one(App *a) {
  if (!a || !a->doc || !a->selection || g_hash_table_size(a->selection) != 1)
    return NULL;
  GHashTableIter it;
  gpointer id;
  g_hash_table_iter_init(&it, a->selection);
  g_hash_table_iter_next(&it, &id, NULL);
  return doc_find(a->doc, id);
}

static Shape *hit(App *a, double x, double y) {
  if (!a || !a->doc)
    return NULL;
  if (!a->scene)
    a->scene = scene_cache_new();
  scene_cache_set_interactive(a->scene, TRUE);
  if (a->doc->frame_count && a->zoom >= .03) {
    GPtrArray *frames =
        scene_cache_query(a->scene, a->doc, x - 1, y - 1, 2, 26 / a->zoom);
    Shape *title = NULL;
    for (gint i = (gint)frames->len - 1; i >= 0; i--) {
      Shape *f = frames->pdata[i];
      if (shape_is_frame(f) && x >= f->x && x <= f->x + f->w &&
          y >= f->y - 24 / a->zoom && y < f->y) {
        title = f;
        break;
      }
    }
    g_ptr_array_unref(frames);
    if (title)
      return title;
  }
  double tolerance = 6 / a->zoom;
  GPtrArray *near = scene_cache_query(a->scene, a->doc, x - tolerance,
                                      y - tolerance, 2 * tolerance,
                                      2 * tolerance);
  Shape *found = NULL;
  for (gint i = (gint)near->len - 1; i >= 0; i--) {
    Shape *s = g_ptr_array_index(near, i);
    if (shape_hit(a->doc, s, x, y, tolerance)) {
      found = s;
      break;
    }
  }
  g_ptr_array_unref(near);
  return found;
}

static void select_group(App *a, Shape *s) {
  if (!a || !s)
    return;
  selection_add(a, s->id);
  if (*s->parent) {
    GPtrArray *members = doc_group(a->doc, s->parent);
    for (guint i = 0; members && i < members->len; i++)
      selection_add(a, ((Shape *)g_ptr_array_index(members, i))->id);
  }
}

static double snap(App *a, double x) {
  return a && a->snap ? round(x / 24) * 24 : x;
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
      g_object_set_data_full(G_OBJECT(b), "ld-acc-name", g_strdup(tip), g_free);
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
  if (a->bridge)
    bridge_changed(a->bridge, "changed", actor);
  app_refresh(a);
  app_schedule_cleanup(a);
}

gboolean app_apply(App *a, JsonArray *cmds, const char *actor, GError **error) {
  if (a->playing)
    return fail(error, "BUSY: exit prototype preview before editing");
  guint64 rev = a->doc->rev;
  if (!doc_apply(a->doc, cmds, actor, error))
    return FALSE;
  if (rev != a->doc->rev)
    app_changed(a, actor);
  return TRUE;
}

static void commit(App *a, JsonArray *cmds) {
  GError *e = NULL;
  if (!app_apply(a, cmds, "human", &e))
    report_error(a, e);
  json_array_unref(cmds);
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

static gboolean preview_tick(gpointer data) {
  App *a = data;
  a->preview_timer = 0;
  bridge_preview(a->bridge);
  return G_SOURCE_REMOVE;
}

static void preview_schedule(App *a) {
  if (!a)
    return;
  if (!a->preview_timer)
    a->preview_timer = g_timeout_add(50, preview_tick, a);
  if (a->area)
    gtk_widget_queue_draw(a->area);
}

static void end_gesture(App *a) {
  if (!a)
    return;
  prototype_cancel_link(a);
  scene_cache_end_drag(a->scene);
  a->dragging = FALSE;
  a->panning = FALSE;
  a->drag_kind = 0;
  a->resize_handle = -1;
  if (a->preview) {
    shape_free(a->preview);
    a->preview = NULL;
  }
  if (a->drag_shapes) {
    g_ptr_array_unref(a->drag_shapes);
    a->drag_shapes = NULL;
  }
  if (a->locked)
    g_hash_table_remove_all(a->locked);
  if (a->preview_timer) {
    g_source_remove(a->preview_timer);
    a->preview_timer = 0;
  }
  bridge_preview(a->bridge);
  app_refresh(a);
}

typedef struct {
  App *app;
  Shape *shape;
  GtkWidget *dialog;
  GtkWidget *view;
  gboolean existing;
  guint64 doc_generation;
} TextEditSession;

static void text_edit_finish(App *a, gboolean apply, gboolean grab_focus) {
  if (!a || !a->window)
    return;
  TextEditSession *s = g_object_get_data(G_OBJECT(a->window), "ld-text-edit");
  if (!s)
    return;
  g_object_set_data(G_OBJECT(a->window), "ld-text-edit", NULL);

  if (apply && a->doc && a->doc->generation == s->doc_generation && !a->playing &&
      (!s->existing || doc_find(a->doc, s->shape->id) != NULL)) {
    GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(s->view));
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    shape_string_take(&s->shape->label,
                      gtk_text_buffer_get_text(buffer, &start, &end, FALSE));
    if (!strcmp(s->shape->type, "text"))
      shape_text_autosize(s->shape);
    if (*s->shape->label || s->existing) {
      JsonArray *cmds = commands_new();
      if (!s->existing) {
        Shape *frame = frame_at(a->doc, s->shape->x + s->shape->w / 2,
                                s->shape->y + s->shape->h / 2);
        shape_string_set(&s->shape->screen, frame ? frame->id : "");
      }
      commands_add(cmds,
                   s->existing ? command_update(s->shape)
                               : command_create(s->shape));
      commit(a, cmds);
      g_hash_table_remove_all(a->selection);
      selection_add(a, s->shape->id);
    }
  }

  if (a->locked)
    g_hash_table_remove(a->locked, s->shape->id);
  GtkWidget *dlg = s->dialog;
  s->dialog = NULL;
  shape_free(s->shape);
  g_free(s);
  if (dlg)
    gtk_window_destroy(GTK_WINDOW(dlg));
  app_refresh(a);
  if (grab_focus && a->area && gtk_widget_get_visible(a->area))
    gtk_widget_grab_focus(a->area);
}

static void text_edit_cancel(App *a) { text_edit_finish(a, FALSE, FALSE); }

static void text_edit_done_clicked(GtkButton *btn, gpointer data) {
  (void)btn;
  text_edit_finish(data, TRUE, TRUE);
}

static void text_edit_cancel_clicked(GtkButton *btn, gpointer data) {
  (void)btn;
  text_edit_finish(data, FALSE, TRUE);
}

static gboolean text_edit_close_request(GtkWindow *win, gpointer data) {
  (void)win;
  text_edit_finish(data, FALSE, TRUE);
  return TRUE;
}

static gboolean text_edit_key_pressed(GtkEventControllerKey *ctrl, guint keyval,
                                      guint keycode, GdkModifierType state,
                                      gpointer data) {
  (void)ctrl;
  (void)keycode;
  if (keyval == GDK_KEY_Escape) {
    text_edit_finish(data, FALSE, TRUE);
    return TRUE;
  }
  if ((keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter) &&
      (state & GDK_CONTROL_MASK)) {
    text_edit_finish(data, TRUE, TRUE);
    return TRUE;
  }
  return FALSE;
}

static void text_edit(App *a, Shape *target, double x, double y) {
  if (!a || !a->window || !a->doc || a->playing)
    return;
  TextEditSession *existing_session =
      g_object_get_data(G_OBJECT(a->window), "ld-text-edit");
  if (existing_session) {
    if (existing_session->dialog)
      gtk_window_present(GTK_WINDOW(existing_session->dialog));
    return;
  }
  gboolean existing = target != NULL;
  Shape *s = target ? shape_clone(target) : shape_new("text", x, y, 240, 64);
  if (!existing)
    shape_string_set(&s->stroke, a->stroke);
  g_hash_table_add(a->locked, g_strdup(s->id));

  GtkWidget *d = gtk_window_new();
  gtk_window_set_title(GTK_WINDOW(d), existing ? "Edit text" : "Add text");
  gtk_window_set_transient_for(GTK_WINDOW(d), GTK_WINDOW(a->window));
  gtk_window_set_modal(GTK_WINDOW(d), TRUE);
  gtk_window_set_destroy_with_parent(GTK_WINDOW(d), TRUE);
  gtk_window_set_default_size(GTK_WINDOW(d), 420, 240);

  GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
  GtkWidget *view = gtk_text_view_new();
  gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR);
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
  gtk_text_buffer_set_text(buffer, s->label ? s->label : "", -1);
  GtkWidget *scroll = gtk_scrolled_window_new();
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), view);
  gtk_widget_set_margin_start(scroll, 16);
  gtk_widget_set_margin_end(scroll, 16);
  gtk_widget_set_margin_top(scroll, 16);
  box_add(root, scroll, TRUE);

  GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_set_halign(actions, GTK_ALIGN_END);
  gtk_widget_set_margin_start(actions, 16);
  gtk_widget_set_margin_end(actions, 16);
  gtk_widget_set_margin_bottom(actions, 16);
  GtkWidget *cancel_btn = gtk_button_new_with_label("Cancel");
  GtkWidget *done_btn = gtk_button_new_with_label("Done");
  gtk_widget_add_css_class(done_btn, "suggested-action");
  g_signal_connect(cancel_btn, "clicked", G_CALLBACK(text_edit_cancel_clicked),
                   a);
  g_signal_connect(done_btn, "clicked", G_CALLBACK(text_edit_done_clicked), a);
  gtk_box_append(GTK_BOX(actions), cancel_btn);
  gtk_box_append(GTK_BOX(actions), done_btn);
  box_add(root, actions, FALSE);
  gtk_window_set_child(GTK_WINDOW(d), root);

  TextEditSession *session = g_new0(TextEditSession, 1);
  session->app = a;
  session->shape = s;
  session->dialog = d;
  session->view = view;
  session->existing = existing;
  session->doc_generation = a->doc->generation;
  g_object_set_data(G_OBJECT(a->window), "ld-text-edit", session);

  GtkEventController *keys = gtk_event_controller_key_new();
  gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
  g_signal_connect(keys, "key-pressed", G_CALLBACK(text_edit_key_pressed), a);
  gtk_widget_add_controller(d, keys);
  g_signal_connect(d, "close-request", G_CALLBACK(text_edit_close_request), a);

  gtk_window_present(GTK_WINDOW(d));
  gtk_widget_grab_focus(view);
}

static void delete_selection(App *a) {
  if (!a || !a->doc || !a->selection || !g_hash_table_size(a->selection))
    return;
  JsonArray *cmds = commands_new();
  GHashTableIter it;
  gpointer id;
  g_hash_table_iter_init(&it, a->selection);
  while (g_hash_table_iter_next(&it, &id, NULL)) {
    JsonNode *n = json_object_node();
    JsonObject *o = json_node_get_object(n);
    json_object_set_string_member(o, "op", "delete");
    json_object_set_string_member(o, "id", id);
    commands_add(cmds, n);
  }
  commit(a, cmds);
  g_hash_table_remove_all(a->selection);
  app_refresh(a);
}

static void group_selection(App *a, gboolean ungroup) {
  if (!a || !a->doc || !a->selection)
    return;
  const char *screen = NULL;
  for (guint i = 0; i < a->doc->shapes->len; i++) {
    Shape *s = a->doc->shapes->pdata[i];
    if (!g_hash_table_contains(a->selection, s->id))
      continue;
    if (shape_is_frame(s) || (screen && strcmp(screen, s->screen))) {
      if (a->status)
        gtk_label_set_text(GTK_LABEL(a->status),
                           "Group objects within one screen.");
      return;
    }
    screen = s->screen;
  }
  if (!g_hash_table_size(a->selection))
    return;
  char *group = ungroup ? g_strdup("") : g_uuid_string_random();
  JsonArray *cmds = commands_new();
  GHashTableIter it;
  gpointer id;
  g_hash_table_iter_init(&it, a->selection);
  while (g_hash_table_iter_next(&it, &id, NULL)) {
    Shape *s = doc_find(a->doc, id);
    if (s) {
      Shape *k = shape_clone(s);
      shape_string_set(&k->parent, group);
      commands_add(cmds, command_update(k));
      shape_free(k);
    }
  }
  g_free(group);
  commit(a, cmds);
}

static char *serialize_selection_json(App *a, gboolean rich_format) {
  if (!a || !a->doc || !a->selection || !g_hash_table_size(a->selection))
    return NULL;
  JsonNode *n = json_object_node();
  JsonObject *o = json_node_get_object(n);
  json_object_set_int_member(o, "sidesketch", 1);
  json_object_set_string_member(o, "source_document", a->doc->id);
  GHashTable *copied_ids = frame_selection(a);
  JsonArray *objects = json_array_new();
  for (guint i = 0; i < a->doc->shapes->len; i++) {
    Shape *s = g_ptr_array_index(a->doc->shapes, i);
    if (g_hash_table_contains(copied_ids, s->id)) {
      Shape *copy = shape_clone(s);
      shape_detach_geometry(a->doc, copy);
      json_array_add_element(objects, shape_json(copy));
      shape_free(copy);
    }
  }
  g_hash_table_unref(copied_ids);
  json_object_set_array_member(o, "objects", objects);
  gboolean prototype = FALSE;
  gboolean extended = FALSE;
  gboolean layout_meta = FALSE;
  for (guint i = 0; i < json_array_get_length(objects); i++) {
    JsonObject *shape = json_array_get_object_element(objects, i);
    prototype |= !strcmp(jstr(shape, "type", ""), "frame") ||
                 json_object_has_member(shape, "screen") ||
                 json_object_has_member(shape, "interaction");
    if (json_object_has_member(shape, "corner_radius") ||
        json_object_has_member(shape, "vector") ||
        json_object_has_member(shape, "fill_gradient") ||
        json_object_has_member(shape, "stroke_opacity"))
      extended = TRUE;
    if (json_object_has_member(shape, "layout") ||
        json_object_has_member(shape, "role"))
      layout_meta = TRUE;
  }
  if (rich_format && (layout_meta || extended || prototype)) {
    json_object_set_int_member(o, "sidesketch",
                               layout_meta ? 4 : (prototype ? 3 : 2));
  } else if (!rich_format && (extended || layout_meta) && !prototype) {
    json_object_set_int_member(o, "sidesketch", 1);
    for (guint i = 0; i < json_array_get_length(objects); i++) {
      JsonObject *shape = json_array_get_object_element(objects, i);
      if (json_object_has_member(shape, "vector"))
        json_object_set_string_member(shape, "type", "rectangle");
      const char *keys[] = {"corner_radius", "vector", "fill_gradient",
                            "icon_color", "stroke_opacity", "layout", "role"};
      for (int k = 0; k < 7; k++)
        json_object_remove_member(shape, keys[k]);
    }
  } else if (prototype) {
    json_object_set_int_member(o, "sidesketch", 3);
    if (!rich_format && layout_meta) {
      for (guint i = 0; i < json_array_get_length(objects); i++) {
        JsonObject *shape = json_array_get_object_element(objects, i);
        json_object_remove_member(shape, "layout");
        json_object_remove_member(shape, "role");
      }
    }
  }
  char *text = json_string(n, FALSE);
  json_node_free(n);
  if (text && strlen(text) > LD_MAX_CLIPBOARD) {
    g_free(text);
    return NULL;
  }
  return text;
}

static void paste_text(App *a, const char *text) {
  if (!a || !a->doc || a->playing)
    return;
  if (!text || !*text || strlen(text) > LD_MAX_CLIPBOARD)
    return;
  JsonNode *n = json_parse(text, NULL);
  JsonArray *objects = NULL;
  if (n && JSON_NODE_HOLDS_OBJECT(n) &&
      (jnum(json_node_get_object(n), "sidesketch", 0) == 1 ||
       jnum(json_node_get_object(n), "sidesketch", 0) == 2 ||
       jnum(json_node_get_object(n), "sidesketch", 0) == 3 ||
       jnum(json_node_get_object(n), "sidesketch", 0) == 4 ||
       jnum(json_node_get_object(n), "lazydraw", 0) == 1)) {
    JsonNode *on = json_object_get_member(json_node_get_object(n), "objects");
    if (on && JSON_NODE_HOLDS_ARRAY(on))
      objects = json_node_get_array(on);
  }
  JsonArray *cmds = commands_new();
  g_hash_table_remove_all(a->selection);
  if (objects) {
    GHashTable *ids = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                                            g_free),
               *groups = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
                                               g_free);
    GPtrArray *copies =
        g_ptr_array_new_with_free_func((GDestroyNotify)shape_free);
    for (guint i = 0; i < json_array_get_length(objects); i++) {
      JsonNode *on = json_array_get_element(objects, i);
      if (!JSON_NODE_HOLDS_OBJECT(on))
        continue;
      Shape *s = shape_parse(json_node_get_object(on), NULL);
      if (!s)
        continue;
      char *newid = g_uuid_string_random();
      g_hash_table_insert(ids, g_strdup(s->id), g_strdup(newid));
      shape_string_take(&s->id, newid);
      s->x += 24;
      s->y += 24;
      for (guint k = 0; k < s->points->len; k++) {
        Point *p = &g_array_index(s->points, Point, k);
        p->x += 24;
        p->y += 24;
      }
      g_ptr_array_add(copies, s);
    }
    GHashTable *by_new = g_hash_table_new(g_str_hash, g_str_equal);
    for (guint i = 0; i < copies->len; i++) {
      Shape *s = g_ptr_array_index(copies, i);
      g_hash_table_insert(by_new, s->id, s);
      char *from = g_strdup(g_hash_table_lookup(ids, s->from)),
           *to = g_strdup(g_hash_table_lookup(ids, s->to));
      shape_string_take(&s->from, from ? from : g_strdup(""));
      shape_string_take(&s->to, to ? to : g_strdup(""));
      gboolean same_document =
          !strcmp(jstr(json_node_get_object(n), "source_document", ""),
                  a->doc->id);
      const char *screen = g_hash_table_lookup(ids, s->screen),
                 *target = g_hash_table_lookup(ids, s->target);
      if (screen)
        shape_string_set(&s->screen, screen);
      else if (!same_document || !shape_is_frame(doc_find(a->doc, s->screen)))
        shape_string_set(&s->screen, "");
      if (target)
        shape_string_set(&s->target, target);
      else if (!same_document || !shape_is_frame(doc_find(a->doc, s->target)))
        shape_string_set(&s->target, "");
      if (!*s->screen || (!strcmp(s->action, "navigate") && !*s->target)) {
        shape_string_set(&s->action, "");
        shape_string_set(&s->target, "");
      }
      s->prototype_start = FALSE;
      if (*s->parent) {
        char *p = g_hash_table_lookup(groups, s->parent);
        if (!p) {
          p = g_uuid_string_random();
          g_hash_table_insert(groups, g_strdup(s->parent), p);
        }
        shape_string_set(&s->parent, p);
      }
    }
    for (guint i = 0; i < copies->len; i++) {
      Shape *s = g_ptr_array_index(copies, i);
      if (s->layout) {
        if (s->layout->kind == SHAPE_LAYOUT_SHARED_INSTANCE) {
          /* Always flatten shared template links on paste to avoid accidental
           * linkage to existing templates. */
          g_clear_pointer(&s->layout, shape_layout_unref);
        } else if (s->layout->kind == SHAPE_LAYOUT_CARD_STACK) {
          const ShapeLayout *l = s->layout;
          const char *np = g_hash_table_lookup(ids, l->photo_id);
          const char *nt = g_hash_table_lookup(ids, l->title_id);
          const char *npr = g_hash_table_lookup(ids, l->price_id);
          const char *nq = g_hash_table_lookup(ids, l->quantity_id);
          const char *nb = *l->badge_id ? g_hash_table_lookup(ids, l->badge_id)
                                        : NULL;
          Shape *sp = np ? g_hash_table_lookup(by_new, np) : NULL;
          Shape *st = nt ? g_hash_table_lookup(by_new, nt) : NULL;
          Shape *spr = npr ? g_hash_table_lookup(by_new, npr) : NULL;
          Shape *sq = nq ? g_hash_table_lookup(by_new, nq) : NULL;
          Shape *sb = nb ? g_hash_table_lookup(by_new, nb) : NULL;
          gboolean complete = *s->parent && sp && st && spr && sq &&
                              !strcmp(sp->parent, s->parent) &&
                              !strcmp(st->parent, s->parent) &&
                              !strcmp(spr->parent, s->parent) &&
                              !strcmp(sq->parent, s->parent) &&
                              !strcmp(sp->screen, s->screen) &&
                              !strcmp(st->screen, s->screen) &&
                              !strcmp(spr->screen, s->screen) &&
                              !strcmp(sq->screen, s->screen);
          if (complete) {
            const char *badge_ok =
                (sb && !strcmp(sb->parent, s->parent) &&
                 !strcmp(sb->screen, s->screen))
                    ? nb
                    : "";
            ShapeLayout *remapped = shape_layout_card_new(
                l->padding, l->gap, np, nt, npr, nq, badge_ok,
                l->badge_offset_x, l->badge_offset_y);
            shape_layout_unref(s->layout);
            s->layout = remapped;
          } else {
            g_clear_pointer(&s->layout, shape_layout_unref);
          }
        }
      }
      commands_add(cmds, command_create(s));
      selection_add(a, s->id);
    }
    g_hash_table_unref(by_new);
    g_ptr_array_unref(copies);
    g_hash_table_unref(ids);
    g_hash_table_unref(groups);
  } else {
    double vw = a->width > 0 ? a->width : 640;
    double vh = a->height > 0 ? a->height : 400;
    double z = a->zoom > 0 ? a->zoom : 1;
    Shape *s = shape_new("text", (vw / 2. - a->pan_x) / z,
                         (vh / 2. - a->pan_y) / z, 300, 100);
    const char *end = text + MIN(strlen(text), (gsize)16384);
    while (end > text && !g_utf8_validate(text, (gssize)(end - text), NULL))
      end--;
    shape_string_take(&s->label, g_strndup(text, (gsize)(end - text)));
    shape_text_autosize(s);
    commands_add(cmds, command_create(s));
    selection_add(a, s->id);
    shape_free(s);
  }
  if (n)
    json_node_free(n);
  if (json_array_get_length(cmds))
    commit(a, cmds);
  else
    json_array_unref(cmds);
}

static void duplicate_selection(App *a) {
  char *json = serialize_selection_json(a, TRUE);
  if (json) {
    paste_text(a, json);
    g_free(json);
  }
}

static void on_close_dialog_done(App *a, int choice, gpointer user_data) {
  (void)user_data;
  if (!a || !a->window)
    return;
  g_object_set_data(G_OBJECT(a->window), "ld-close-prompt", NULL);
  if (choice != 1)
    return;
  save_settings(a);
  if (a->loop && g_main_loop_is_running(a->loop))
    g_main_loop_quit(a->loop);
}

typedef struct {
  gint refs;
  gboolean alive;
  App *app;
  GPtrArray *ops;
} UiLifeToken;

typedef struct {
  char *id;
  guint64 revision;
} UiEditTarget;

typedef struct {
  UiLifeToken *life;
  GCancellable *cancel;
  guint64 doc_generation;
  GPtrArray *targets;
  GtkWidget *dialog_win;
  UiAlertCallback alert_cb;
  UiFileCallback file_cb;
  gpointer user_data;
  GDestroyNotify destroy_data;
} UiOpContext;

static void ui_edit_target_free(gpointer data) {
  UiEditTarget *target = data;
  g_free(target->id);
  g_free(target);
}

static void ui_op_capture_selection(UiOpContext *op, App *a) {
  op->targets = g_ptr_array_new_with_free_func(ui_edit_target_free);
  GHashTableIter it;
  gpointer id;
  g_hash_table_iter_init(&it, a->selection);
  while (g_hash_table_iter_next(&it, &id, NULL)) {
    Shape *shape = doc_find(a->doc, id);
    UiEditTarget *target = g_new(UiEditTarget, 1);
    target->id = g_strdup(id);
    target->revision = shape ? shape->rev : 0;
    g_ptr_array_add(op->targets, target);
  }
}

static UiLifeToken *ui_life_ref(UiLifeToken *life) {
  g_atomic_int_inc(&life->refs);
  return life;
}

static void ui_life_unref(UiLifeToken *life) {
  if (!life)
    return;
  if (g_atomic_int_dec_and_test(&life->refs)) {
    g_clear_pointer(&life->ops, g_ptr_array_unref);
    g_free(life);
  }
}

static void ui_life_destroy_notify(gpointer data) {
  UiLifeToken *life = data;
  if (!life)
    return;
  life->alive = FALSE;
  life->app = NULL;
  if (life->ops && life->ops->len) {
    GPtrArray *snap = g_ptr_array_new();
    for (guint i = 0; i < life->ops->len; i++)
      g_ptr_array_add(snap, g_ptr_array_index(life->ops, i));
    for (guint i = 0; i < snap->len; i++) {
      UiOpContext *op = g_ptr_array_index(snap, i);
      if (op->cancel)
        g_cancellable_cancel(op->cancel);
      if (op->dialog_win) {
        GtkWidget *dw = op->dialog_win;
        op->dialog_win = NULL;
        gtk_window_destroy(GTK_WINDOW(dw));
      }
    }
    g_ptr_array_unref(snap);
    /* Drain ready cancellation idles (e.g. GtkAlertDialog GTask cleanup)
     * before destroying the parent GtkWindow so transient child windows are
     * finished cleanly in order. */
    UiLifeToken *ref = ui_life_ref(life);
    for (int i = 0; i < 64 && ref->ops->len > 0; i++) {
      if (!g_main_context_iteration(NULL, FALSE))
        break;
    }
    ui_life_unref(ref);
  }
  ui_life_unref(life);
}

static UiLifeToken *ui_life_ensure(App *a) {
  if (!a || !a->window)
    return NULL;
  UiLifeToken *life = g_object_get_data(G_OBJECT(a->window), "ld-life");
  if (!life) {
    life = g_new0(UiLifeToken, 1);
    life->refs = 1;
    life->alive = TRUE;
    life->app = a;
    life->ops = g_ptr_array_new();
    g_object_set_data_full(G_OBJECT(a->window), "ld-life", life,
                           ui_life_destroy_notify);
  }
  return life;
}

static UiOpContext *ui_op_new(App *a, guint64 doc_generation,
                              gpointer user_data, GDestroyNotify destroy_data) {
  UiLifeToken *life = ui_life_ensure(a);
  if (!life || !life->alive) {
    if (destroy_data && user_data)
      destroy_data(user_data);
    return NULL;
  }
  UiOpContext *op = g_new0(UiOpContext, 1);
  op->life = ui_life_ref(life);
  op->cancel = g_cancellable_new();
  op->doc_generation = doc_generation;
  op->user_data = user_data;
  op->destroy_data = destroy_data;
  g_ptr_array_add(life->ops, op);
  return op;
}

static void ui_op_free(UiOpContext *op) {
  if (!op)
    return;
  if (op->life && op->life->ops)
    g_ptr_array_remove_fast(op->life->ops, op);
  if (op->destroy_data && op->user_data)
    op->destroy_data(op->user_data);
  op->user_data = NULL;
  op->destroy_data = NULL;
  g_clear_pointer(&op->targets, g_ptr_array_unref);
  g_clear_object(&op->cancel);
  ui_life_unref(op->life);
  g_free(op);
}

static gboolean ui_op_valid(const UiOpContext *op) {
  if (!op || !op->life || !op->life->alive || !op->life->app)
    return FALSE;
  if (op->cancel && g_cancellable_is_cancelled(op->cancel))
    return FALSE;
  App *a = op->life->app;
  if (op->doc_generation != 0 &&
      (!a->doc || a->doc->generation != op->doc_generation))
    return FALSE;
  return TRUE;
}

static void ui_ops_cancel_doc(App *a) {
  if (!a || !a->window)
    return;
  UiLifeToken *life = g_object_get_data(G_OBJECT(a->window), "ld-life");
  if (!life || !life->ops || !life->ops->len)
    return;
  GPtrArray *snap = g_ptr_array_new();
  for (guint i = 0; i < life->ops->len; i++) {
    UiOpContext *op = g_ptr_array_index(life->ops, i);
    if (op->doc_generation != 0)
      g_ptr_array_add(snap, op);
  }
  for (guint i = 0; i < snap->len; i++) {
    UiOpContext *op = g_ptr_array_index(snap, i);
    if (op->cancel)
      g_cancellable_cancel(op->cancel);
    if (op->dialog_win) {
      GtkWidget *dw = op->dialog_win;
      op->dialog_win = NULL;
      gtk_window_destroy(GTK_WINDOW(dw));
    }
  }
  g_ptr_array_unref(snap);
}

void ui_ops_cancel_all(App *a) {
  if (!a || !a->window)
    return;
  UiLifeToken *life = g_object_get_data(G_OBJECT(a->window), "ld-life");
  if (!life)
    return;
  life->alive = FALSE;
  life->app = NULL;
  if (life->ops && life->ops->len) {
    GPtrArray *snap = g_ptr_array_new();
    for (guint i = 0; i < life->ops->len; i++)
      g_ptr_array_add(snap, g_ptr_array_index(life->ops, i));
    for (guint i = 0; i < snap->len; i++) {
      UiOpContext *op = g_ptr_array_index(snap, i);
      if (op->cancel)
        g_cancellable_cancel(op->cancel);
      if (op->dialog_win) {
        GtkWidget *dw = op->dialog_win;
        op->dialog_win = NULL;
        gtk_window_destroy(GTK_WINDOW(dw));
      }
    }
    g_ptr_array_unref(snap);
    /* Drain ready cancellation idles (e.g. GtkAlertDialog GTask cleanup)
     * before destroying the parent GtkWindow so transient child windows are
     * finished cleanly in order. */
    UiLifeToken *ref = ui_life_ref(life);
    for (int i = 0; i < 64 && ref->ops->len > 0; i++) {
      if (!g_main_context_iteration(NULL, FALSE))
        break;
    }
    ui_life_unref(ref);
  }
}

static void on_ui_alert_done(GObject *src, GAsyncResult *res, gpointer data) {
  UiOpContext *op = data;
  GError *err = NULL;
  int choice = gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(src), res, &err);
  if (ui_op_valid(op) && !err && op->alert_cb) {
    App *a = op->life->app;
    op->alert_cb(a, choice, op->user_data);
  }
  g_clear_error(&err);
  ui_op_free(op);
}

static void ui_async_alert_parent(App *a, GtkWindow *parent,
                                  guint64 doc_generation, const char *message,
                                  const char *detail, const char *const *buttons,
                                  int cancel_button, int default_button,
                                  UiAlertCallback cb, gpointer user_data,
                                  GDestroyNotify destroy_data) {
  UiOpContext *op = ui_op_new(a, doc_generation, user_data, destroy_data);
  if (!op)
    return;
  op->alert_cb = cb;
  GtkAlertDialog *dlg = gtk_alert_dialog_new("%s", message ? message : "");
  if (detail && *detail)
    gtk_alert_dialog_set_detail(dlg, detail);
  if (buttons)
    gtk_alert_dialog_set_buttons(dlg, buttons);
  gtk_alert_dialog_set_cancel_button(dlg, cancel_button);
  gtk_alert_dialog_set_default_button(dlg, default_button);
  gtk_alert_dialog_set_modal(dlg, TRUE);
  gtk_alert_dialog_choose(dlg, parent ? parent : GTK_WINDOW(a->window),
                          op->cancel, on_ui_alert_done, op);
  g_object_unref(dlg);
}

void ui_async_alert(App *a, guint64 doc_generation, const char *message,
                    const char *detail, const char *const *buttons,
                    int cancel_button, int default_button,
                    UiAlertCallback cb, gpointer user_data,
                    GDestroyNotify destroy_data) {
  ui_async_alert_parent(a, a ? GTK_WINDOW(a->window) : NULL, doc_generation,
                        message, detail, buttons, cancel_button,
                        default_button, cb, user_data, destroy_data);
}

static GListModel *build_ldv_filters(void) {
  GListStore *store = g_list_store_new(GTK_TYPE_FILE_FILTER);
  GtkFileFilter *ldv = gtk_file_filter_new();
  gtk_file_filter_set_name(ldv, "SideSketch drawings (*.ldv.json)");
  gtk_file_filter_add_pattern(ldv, "*.ldv.json");
  g_list_store_append(store, ldv);
  g_object_unref(ldv);

  GtkFileFilter *all = gtk_file_filter_new();
  gtk_file_filter_set_name(all, "All files");
  gtk_file_filter_add_pattern(all, "*");
  g_list_store_append(store, all);
  g_object_unref(all);
  return G_LIST_MODEL(store);
}

static void on_ui_file_open_done(GObject *src, GAsyncResult *res, gpointer data) {
  UiOpContext *op = data;
  GError *err = NULL;
  GFile *file = gtk_file_dialog_open_finish(GTK_FILE_DIALOG(src), res, &err);
  if (ui_op_valid(op)) {
    App *a = op->life->app;
    if (file) {
      char *path = g_file_get_path(file);
      if (path) {
        if (op->file_cb)
          op->file_cb(a, path, op->user_data);
        g_free(path);
      } else {
        report_status_error(a, "Only local filesystem paths are supported.");
      }
    } else if (err && !g_error_matches(err, GTK_DIALOG_ERROR,
                                       GTK_DIALOG_ERROR_DISMISSED) &&
               !g_error_matches(err, GTK_DIALOG_ERROR,
                                GTK_DIALOG_ERROR_CANCELLED) &&
               !g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
      report_error(a, g_steal_pointer(&err));
    }
  }
  g_clear_object(&file);
  g_clear_error(&err);
  ui_op_free(op);
}

void ui_async_file_open(App *a, guint64 doc_generation, const char *title,
                        const char *accept_label, const char *initial_folder,
                        gboolean ldv_filter, UiFileCallback cb,
                        gpointer user_data, GDestroyNotify destroy_data) {
  UiOpContext *op = ui_op_new(a, doc_generation, user_data, destroy_data);
  if (!op)
    return;
  op->file_cb = cb;
  GtkFileDialog *dlg = gtk_file_dialog_new();
  gtk_file_dialog_set_title(dlg, title ? title : "Open");
  gtk_file_dialog_set_modal(dlg, TRUE);
  if (accept_label)
    gtk_file_dialog_set_accept_label(dlg, accept_label);
  if (initial_folder && *initial_folder &&
      g_file_test(initial_folder, G_FILE_TEST_IS_DIR)) {
    GFile *gf = g_file_new_for_path(initial_folder);
    gtk_file_dialog_set_initial_folder(dlg, gf);
    g_object_unref(gf);
  }
  if (ldv_filter) {
    GListModel *filters = build_ldv_filters();
    gtk_file_dialog_set_filters(dlg, filters);
    GtkFileFilter *def = g_list_model_get_item(filters, 0);
    if (def) {
      gtk_file_dialog_set_default_filter(dlg, def);
      g_object_unref(def);
    }
    g_object_unref(filters);
  }
  gtk_file_dialog_open(dlg, GTK_WINDOW(a->window), op->cancel,
                       on_ui_file_open_done, op);
  g_object_unref(dlg);
}

static void on_ui_file_save_done(GObject *src, GAsyncResult *res, gpointer data) {
  UiOpContext *op = data;
  GError *err = NULL;
  GFile *file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(src), res, &err);
  if (ui_op_valid(op)) {
    App *a = op->life->app;
    if (file) {
      char *path = g_file_get_path(file);
      if (path) {
        if (op->file_cb)
          op->file_cb(a, path, op->user_data);
        g_free(path);
      } else {
        report_status_error(a, "Only local filesystem paths are supported.");
      }
    } else if (err && !g_error_matches(err, GTK_DIALOG_ERROR,
                                       GTK_DIALOG_ERROR_DISMISSED) &&
               !g_error_matches(err, GTK_DIALOG_ERROR,
                                GTK_DIALOG_ERROR_CANCELLED) &&
               !g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
      report_error(a, g_steal_pointer(&err));
    }
  }
  g_clear_object(&file);
  g_clear_error(&err);
  ui_op_free(op);
}

void ui_async_file_save(App *a, guint64 doc_generation, const char *title,
                        const char *initial_folder, const char *initial_name,
                        gboolean ldv_filter, UiFileCallback cb,
                        gpointer user_data, GDestroyNotify destroy_data) {
  UiOpContext *op = ui_op_new(a, doc_generation, user_data, destroy_data);
  if (!op)
    return;
  op->file_cb = cb;
  GtkFileDialog *dlg = gtk_file_dialog_new();
  gtk_file_dialog_set_title(dlg, title ? title : "Save");
  gtk_file_dialog_set_modal(dlg, TRUE);
  if (initial_folder && *initial_folder &&
      g_file_test(initial_folder, G_FILE_TEST_IS_DIR)) {
    GFile *gf = g_file_new_for_path(initial_folder);
    gtk_file_dialog_set_initial_folder(dlg, gf);
    g_object_unref(gf);
  }
  if (initial_name && *initial_name)
    gtk_file_dialog_set_initial_name(dlg, initial_name);
  if (ldv_filter) {
    GListModel *filters = build_ldv_filters();
    gtk_file_dialog_set_filters(dlg, filters);
    GtkFileFilter *def = g_list_model_get_item(filters, 0);
    if (def) {
      gtk_file_dialog_set_default_filter(dlg, def);
      g_object_unref(def);
    }
    g_object_unref(filters);
  }
  gtk_file_dialog_save(dlg, GTK_WINDOW(a->window), op->cancel,
                       on_ui_file_save_done, op);
  g_object_unref(dlg);
}

static gboolean same_doc_path(const char *a_path, const char *b_path) {
  if (!a_path || !b_path || !*a_path || !*b_path)
    return FALSE;
  char *ra = realpath(a_path, NULL);
  char *rb = realpath(b_path, NULL);
  char *ca = ra ? ra : g_canonicalize_filename(a_path, NULL);
  char *cb = rb ? rb : g_canonicalize_filename(b_path, NULL);
  gboolean eq = !strcmp(ca, cb);
  g_free(ca);
  g_free(cb);
  return eq;
}

static char *drawing_save_folder(Doc *doc, GError **error) {
  char *current = doc->path ? g_path_get_dirname(doc->path) : NULL;
  char *internal =
      g_build_filename(g_get_user_data_dir(), LD_STORAGE_ID, "drawings", NULL);
  gboolean managed = !current || !g_strcmp0(current, internal);
  g_free(internal);
  if (!managed)
    return current;
  g_free(current);
  const char *documents = g_get_user_special_dir(G_USER_DIRECTORY_DOCUMENTS);
  char *fallback =
      documents ? NULL : g_build_filename(g_get_home_dir(), "Documents", NULL);
  char *folder =
      g_build_filename(documents ? documents : fallback, "SideSketch", NULL);
  g_free(fallback);
  if (g_mkdir_with_parents(folder, 0700) < 0) {
    fail(error, "Cannot create SideSketch drawings folder: %s",
         g_strerror(errno));
    g_free(folder);
    return NULL;
  }
  return folder;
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

static void switch_doc_commit(App *a, Doc *next, gboolean recovered_unsaved) {
  ui_inspector_cancel_pending(
      a, "Pending property edit cancelled (document changed)");
  text_edit_cancel(a);
  ui_ops_cancel_doc(a);
  end_gesture(a);
  app_navigation_stop(a);
  scene_cache_free(a->scene);
  a->scene = NULL;
  doc_free(a->doc);
  a->doc = next;
  next->generation = ++a->next_generation;
  a->save_failed = recovered_unsaved;
  g_hash_table_remove_all(a->selection);
  bridge_changed(a->bridge, "document_changed", "human");
  if (a->doc && a->doc->path && !recovered_unsaved)
    ui_start_record_recent(a, a->doc->path);
  save_settings(a);
  if (ui_start_is_visible(a))
    ui_start_show_editor(a, TRUE);
  app_fit(a);
}

typedef struct {
  Doc *next;
  gboolean recovered_unsaved;
  GError *recovered_error;
} PendingSwitch;

static void pending_switch_free(gpointer data) {
  PendingSwitch *ps = data;
  if (!ps)
    return;
  if (ps->next)
    doc_free(ps->next);
  g_clear_error(&ps->recovered_error);
  g_free(ps);
}

static void on_switch_discard_choice(App *a, int choice, gpointer user_data) {
  PendingSwitch *ps = user_data;
  if (choice != 1 || !ps || !ps->next)
    return;
  Doc *next = ps->next;
  ps->next = NULL;
  gboolean rec_unsaved = ps->recovered_unsaved;
  GError *rec_err = ps->recovered_error;
  ps->recovered_error = NULL;
  if (next->path)
    ui_start_unremove_recent(a, next->path);
  switch_doc_commit(a, next, rec_unsaved);
  if (rec_err)
    report_error(a, rec_err);
}

static gboolean switch_doc_with_recovery(App *a, Doc *next,
                                         gboolean recovered_unsaved,
                                         GError *recovered_error) {
  if (a->playing) {
    doc_free(next);
    g_clear_error(&recovered_error);
    return FALSE;
  }
  if (!app_save(a)) {
    if (a->window && !g_test_initialized()) {
      PendingSwitch *ps = g_new0(PendingSwitch, 1);
      ps->next = next;
      ps->recovered_unsaved = recovered_unsaved;
      ps->recovered_error = recovered_error;
      const char *buttons[] = {"Keep editing", "Discard & switch", NULL};
      ui_async_alert(
          a, a->doc ? a->doc->generation : 0,
          "The current drawing could not be saved.",
          "Fix its location before switching, or discard unsaved changes?",
          buttons, 0, 0, on_switch_discard_choice, ps, pending_switch_free);
      return FALSE;
    }
    doc_free(next);
    g_clear_error(&recovered_error);
    report_status_error(a,
                        "The current drawing could not be saved before switching.");
    return FALSE;
  }
  if (next->path)
    ui_start_unremove_recent(a, next->path);
  switch_doc_commit(a, next, recovered_unsaved);
  if (recovered_error)
    report_error(a, recovered_error);
  return TRUE;
}

static gboolean switch_doc(App *a, Doc *next) {
  return switch_doc_with_recovery(a, next, FALSE, NULL);
}

static void on_open_recover_confirmed(App *a, int choice, gpointer user_data) {
  const char *path = user_data;
  if (choice != 1 || !path || !*path)
    return;
  GError *e = NULL;
  gboolean saved = FALSE;
  Doc *rec = doc_recover(path, &saved, &e);
  if (rec) {
    switch_doc_with_recovery(a, rec, !saved, e);
  } else {
    report_error(a, e);
  }
}

static void open_doc(App *a, const char *path) {
  if (!a || !path || !*path)
    return;
  if (a->doc && same_doc_path(a->doc->path, path)) {
    ui_start_unremove_recent(a, a->doc->path);
    ui_start_record_recent(a, a->doc->path);
    save_settings(a);
    if (ui_start_is_visible(a))
      ui_start_show_editor(a, FALSE);
    return;
  }
  Doc *d = doc_new("Untitled");
  GError *error = NULL;
  if (!doc_load(d, path, &error)) {
    gboolean locked_err =
        error && error->message && strstr(error->message, "already open");
    gboolean unsupported_ver =
        g_error_matches(error, LD_DOC_ERROR, LD_DOC_ERROR_UNSUPPORTED_VERSION);
    if (!locked_err && !unsupported_ver && doc_has_backup(path) && a->window) {
      const char *buttons[] = {"Cancel", "Recover", NULL};
      ui_async_alert(
          a, 0,
          "This drawing could not be opened. Recover its previous saved "
          "version?",
          error ? error->message : NULL, buttons, 0, 1,
          on_open_recover_confirmed, g_strdup(path), g_free);
      g_clear_error(&error);
      doc_free(d);
      return;
    }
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
  if (!doc_save(d, &e) || !doc_mark_owned_draft(d, &e)) {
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
  text_edit_cancel(a);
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

static void on_clear_confirmed(App *a, int choice, gpointer user_data) {
  (void)user_data;
  if (choice == 1 && a->doc && !a->playing && !a->dragging &&
      !g_hash_table_size(a->locked) && a->doc->shapes->len) {
    g_hash_table_remove_all(a->selection);
    for (guint i = 0; i < a->doc->shapes->len; i++)
      selection_add(a, ((Shape *)g_ptr_array_index(a->doc->shapes, i))->id);
    delete_selection(a);
  }
}

static void on_open_file_chosen(App *a, const char *path, gpointer user_data) {
  (void)user_data;
  open_doc(a, path);
}

static void on_recover_action_done(App *a, int choice, gpointer user_data) {
  (void)user_data;
  if (choice != 1 || !a->window)
    return;
  char *folder = a->doc ? drawing_save_folder(a->doc, NULL) : NULL;
  ui_async_file_open(a, 0, "Choose drawing to recover", "Check", folder, TRUE,
                     on_open_file_chosen, NULL, NULL);
  g_free(folder);
}

static void show_draft_cleanup_warning(App *a, const GError *error) {
  const char *message =
      "Drawing saved; the previous draft could not be removed.";
  if (a->status)
    gtk_label_set_text(GTK_LABEL(a->status), message);
  const char *buttons[] = {"OK", NULL};
  ui_async_alert(a, a->doc ? a->doc->generation : 0, message,
                 error ? error->message : "The saved destination is safe.",
                 buttons, 0, 0, NULL, NULL, NULL);
}

static gboolean save_doc_to_path(App *a, const char *p,
                                 gboolean promote_owned_draft) {
  if (!a || !a->doc || !p || !*p)
    return FALSE;
  if (a->doc->path && same_doc_path(a->doc->path, p))
    return app_save(a);
  /* Finish the old-path writer before save-as releases its document lock.
   * A failed old-path write must still allow recovery at the new location. */
  if (a->saving) {
    if (a->saving->timer)
      g_source_remove(a->saving->timer);
    finish_save(a, TRUE);
  }
  char *old_path = NULL;
  char *old_doc_id = NULL;
  int retained_lock_fd = -1;
  gboolean cleanup_draft = FALSE;
  if (promote_owned_draft && a->doc->path && a->doc->id &&
      doc_is_owned_draft(a->doc->path, a->doc->id)) {
    old_path = g_strdup(a->doc->path);
    old_doc_id = g_strdup(a->doc->id);
    cleanup_draft = TRUE;
    if (a->doc->lock_fd >= 0)
      retained_lock_fd = fcntl(a->doc->lock_fd, F_DUPFD_CLOEXEC, 0);
  }
  GError *e = NULL;
  if (doc_save_as(a->doc, p, &e)) {
    a->doc->generation = ++a->next_generation;
    a->save_failed = FALSE;
    if (a->save_timer) {
      g_source_remove(a->save_timer);
      a->save_timer = 0;
    }
    bridge_changed(a->bridge, "document_changed", "human");
    GError *cleanup_error = NULL;
    gboolean cleanup_ok = TRUE;
    if (cleanup_draft && a->doc->path && !same_doc_path(old_path, a->doc->path)) {
      cleanup_ok = doc_remove_owned_draft(old_path, old_doc_id, a->doc->path,
                                          &cleanup_error);
      if (cleanup_ok || !g_file_test(old_path, G_FILE_TEST_EXISTS))
        ui_start_forget_recent(a, old_path);
    }
    if (retained_lock_fd >= 0)
      close(retained_lock_fd);
    g_free(old_path);
    g_free(old_doc_id);
    if (a->doc->path) {
      ui_start_unremove_recent(a, a->doc->path);
      ui_start_record_recent(a, a->doc->path);
    }
    save_settings(a);
    app_refresh(a);
    if (!cleanup_ok)
      show_draft_cleanup_warning(a, cleanup_error);
    g_clear_error(&cleanup_error);
    return TRUE;
  }
  if (retained_lock_fd >= 0)
    close(retained_lock_fd);
  g_free(old_path);
  g_free(old_doc_id);
  report_error(a, e);
  return FALSE;
}

static void on_save_as_file_chosen(App *a, const char *path,
                                   gpointer user_data) {
  save_doc_to_path(a, path, GPOINTER_TO_INT(user_data) != 0);
}

static gboolean apply_doc_rename(App *a, const char *raw) {
  if (!a || !a->doc || !raw)
    return FALSE;
  char *trimmed = g_strdup(raw);
  g_strstrip(trimmed);
  if (!*trimmed) {
    g_free(trimmed);
    return FALSE;
  }
  g_free(a->doc->name);
  a->doc->name = trimmed;
  a->doc->rev++;
  a->doc->dirty = TRUE;
  app_changed(a, "human");
  return TRUE;
}

static void on_rename_dialog_destroy(GtkWidget *w, gpointer data) {
  (void)w;
  UiOpContext *op = data;
  if (!op)
    return;
  op->dialog_win = NULL;
  ui_op_free(op);
}

static void on_rename_cancel(GtkWidget *btn, gpointer data) {
  (void)btn;
  UiOpContext *op = data;
  if (op && op->dialog_win)
    gtk_window_destroy(GTK_WINDOW(op->dialog_win));
}

static void on_rename_done(GtkWidget *btn, gpointer data) {
  (void)btn;
  UiOpContext *op = data;
  if (!op)
    return;
  GtkWidget *w = op->dialog_win;
  GtkWidget *entry =
      w ? g_object_get_data(G_OBJECT(w), "ld-rename-entry") : NULL;
  App *a = ui_op_valid(op) ? op->life->app : NULL;
  char *text =
      entry ? g_strdup(gtk_editable_get_text(GTK_EDITABLE(entry))) : NULL;
  if (w)
    gtk_window_destroy(GTK_WINDOW(w));
  if (a && text)
    apply_doc_rename(a, text);
  g_free(text);
}

static gboolean on_rename_key_pressed(GtkEventControllerKey *ctrl, guint keyval,
                                      guint keycode, GdkModifierType state,
                                      gpointer data) {
  (void)ctrl;
  (void)keycode;
  (void)state;
  if (keyval == GDK_KEY_Escape) {
    on_rename_cancel(NULL, data);
    return TRUE;
  }
  return FALSE;
}

static void open_rename_dialog(App *a) {
  if (!a || !a->window || !a->doc)
    return;
  UiOpContext *op = ui_op_new(a, a->doc->generation, NULL, NULL);
  if (!op)
    return;
  GtkWidget *win = gtk_window_new();
  op->dialog_win = win;
  gtk_window_set_title(GTK_WINDOW(win), "Drawing name");
  gtk_window_set_transient_for(GTK_WINDOW(win), GTK_WINDOW(a->window));
  gtk_window_set_modal(GTK_WINDOW(win), TRUE);
  gtk_window_set_resizable(GTK_WINDOW(win), FALSE);
  gtk_window_set_default_size(GTK_WINDOW(win), 320, -1);

  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
  gtk_widget_set_margin_start(box, 16);
  gtk_widget_set_margin_end(box, 16);
  gtk_widget_set_margin_top(box, 16);
  gtk_widget_set_margin_bottom(box, 16);

  GtkWidget *entry = gtk_entry_new();
  gtk_entry_set_max_length(GTK_ENTRY(entry), 128);
  gtk_editable_set_text(GTK_EDITABLE(entry), a->doc->name ? a->doc->name : "");
  gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
  gtk_accessible_update_property(GTK_ACCESSIBLE(entry),
                                 GTK_ACCESSIBLE_PROPERTY_LABEL, "Drawing name",
                                 -1);
  box_add(box, entry, FALSE);

  GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_set_halign(actions, GTK_ALIGN_END);
  GtkWidget *cancel_btn = gtk_button_new_with_label("Cancel");
  GtkWidget *done_btn = gtk_button_new_with_label("Done");
  gtk_widget_add_css_class(done_btn, "suggested-action");
  box_add(actions, cancel_btn, FALSE);
  box_add(actions, done_btn, FALSE);
  box_add(box, actions, FALSE);

  g_object_set_data(G_OBJECT(win), "ld-rename-entry", entry);
  g_signal_connect(cancel_btn, "clicked", G_CALLBACK(on_rename_cancel), op);
  g_signal_connect(done_btn, "clicked", G_CALLBACK(on_rename_done), op);
  g_signal_connect(entry, "activate", G_CALLBACK(on_rename_done), op);
  g_signal_connect(win, "destroy", G_CALLBACK(on_rename_dialog_destroy), op);

  GtkEventController *keys = gtk_event_controller_key_new();
  gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
  g_signal_connect(keys, "key-pressed", G_CALLBACK(on_rename_key_pressed), op);
  gtk_widget_add_controller(win, keys);

  gtk_window_set_child(GTK_WINDOW(win), box);
  gtk_window_set_default_widget(GTK_WINDOW(win), done_btn);
  gtk_window_present(GTK_WINDOW(win));
  gtk_widget_grab_focus(entry);
}

static gboolean focus_is_editable(GtkWidget *focus) {
  return focus &&
         (GTK_IS_EDITABLE(focus) || GTK_IS_TEXT_VIEW(focus) ||
          gtk_widget_get_ancestor(focus, GTK_TYPE_EDITABLE) != NULL ||
          gtk_widget_get_ancestor(focus, GTK_TYPE_TEXT_VIEW) != NULL);
}

static gboolean commit_focused_inspector_before_save(App *a) {
  if (!a || !a->window)
    return TRUE;
  GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(a->window));
  if (focus_is_editable(focus) && ui_inspector_owns_widget(a, focus))
    return ui_inspector_commit_focused(a);
  return TRUE;
}

#define SHAPE_MIME "application/x-sidesketch-objects;version=3"
#define SVG_MIME "image/svg+xml"

static GdkClipboard *app_clipboard(App *a) {
  if (a && a->window)
    return gtk_widget_get_clipboard(a->window);
  GdkDisplay *d = gdk_display_get_default();
  return d ? gdk_display_get_clipboard(d) : NULL;
}

static void clipboard_set_union(GdkClipboard *cb, GdkContentProvider **providers,
                                gsize n) {
  GdkContentProvider *u = gdk_content_provider_new_union(providers, n);
  if (cb)
    gdk_clipboard_set_content(cb, u);
  g_object_unref(u);
}

static void copy_svg_selection(App *a) {
  if (!a || !a->doc)
    return;
  if (a->dragging || g_hash_table_size(a->locked)) {
    if (a->status)
      gtk_label_set_text(GTK_LABEL(a->status),
                         "Finish the current edit before copying as SVG.");
    return;
  }
  if (!g_hash_table_size(a->selection)) {
    if (a->status)
      gtk_label_set_text(GTK_LABEL(a->status),
                         "Select objects before copying as SVG.");
    return;
  }
  Doc view = {.frame_context = a->doc,
              .shapes =
                  g_ptr_array_new_with_free_func((GDestroyNotify)shape_free)};
  JsonNode *header = json_object_node();
  json_object_set_int_member(json_node_get_object(header), "sidesketch", 4);
  json_object_set_string_member(json_node_get_object(header), "source_document",
                                a->doc->id);
  char *header_text = json_string(header, FALSE);
  GString *native = g_string_new_len(header_text, strlen(header_text) - 1);
  g_string_append(native, ",\"objects\":[");
  g_free(header_text);
  json_node_free(header);
  GHashTable *copied_ids = frame_selection(a);
  GError *error = NULL;
  for (guint i = 0; i < a->doc->shapes->len; i++) {
    Shape *s = g_ptr_array_index(a->doc->shapes, i);
    if (!g_hash_table_contains(copied_ids, s->id))
      continue;
    Shape *copy = shape_clone(s);
    shape_detach_geometry(a->doc, copy);
    JsonNode *node = shape_json(copy);
    char *encoded = json_string(node, FALSE);
    json_node_free(node);
    gsize length = strlen(encoded);
    if (native->len + length + (view.shapes->len ? 1 : 0) + 2 >
        LD_MAX_CLIPBOARD) {
      g_free(encoded);
      shape_free(copy);
      fail(&error,
           "Native data exceeds the 4 MiB clipboard limit; select fewer objects.");
      break;
    }
    if (view.shapes->len)
      g_string_append_c(native, ',');
    g_string_append_len(native, encoded, length);
    g_free(encoded);
    /* Native payload keeps links for SS-to-SS remapping; SVG clears them. */
    shape_string_set(&copy->from, "");
    shape_string_set(&copy->to, "");
    g_ptr_array_add(view.shapes, copy);
  }
  g_hash_table_unref(copied_ids);
  g_string_append(native, "]}");
  GBytes *svg = error ? NULL : export_svg_clipboard(&view, &error);
  g_ptr_array_unref(view.shapes);
  if (!svg) {
    if (a->status)
      gtk_label_set_text(GTK_LABEL(a->status),
                         error ? error->message
                               : "Could not copy selection as SVG.");
    g_clear_error(&error);
    g_string_free(native, TRUE);
    return;
  }
  GdkClipboard *cb = app_clipboard(a);
  if (!cb) {
    g_bytes_unref(svg);
    g_string_free(native, TRUE);
    if (a->status)
      gtk_label_set_text(GTK_LABEL(a->status),
                         "Could not acquire the clipboard.");
    return;
  }
  GBytes *native_bytes = g_string_free_to_bytes(native);
  GdkContentProvider *providers[4] = {
      gdk_content_provider_new_for_bytes(SHAPE_MIME, native_bytes),
      gdk_content_provider_new_for_bytes(SVG_MIME, svg),
      gdk_content_provider_new_for_bytes("text/plain;charset=utf-8", svg),
      gdk_content_provider_new_for_bytes("text/plain", svg)};
  clipboard_set_union(cb, providers, G_N_ELEMENTS(providers));
  g_bytes_unref(native_bytes);
  g_bytes_unref(svg);
  if (a->status)
    gtk_label_set_text(
        GTK_LABEL(a->status),
        "Copied SVG for Figma Design · labels are vector outlines");
}

static void copy_selection(App *a, gboolean cut) {
  if (!a || !a->doc || !g_hash_table_size(a->selection) ||
      g_hash_table_size(a->locked))
    return;
  char *rich = serialize_selection_json(a, TRUE);
  if (!rich) {
    if (a->status)
      gtk_label_set_text(
          GTK_LABEL(a->status),
          "Selection exceeds the 4 MiB clipboard limit; select fewer objects.");
    return;
  }
  char *plain = serialize_selection_json(a, FALSE);
  GdkClipboard *cb = app_clipboard(a);
  if (!cb) {
    g_free(rich);
    g_free(plain);
    if (a->status)
      gtk_label_set_text(GTK_LABEL(a->status),
                         "Could not acquire the clipboard.");
    return;
  }
  GBytes *rb = g_bytes_new_take(rich, strlen(rich));
  GBytes *pb =
      (plain && strcmp(plain, rich) != 0) ? g_bytes_new_take(plain, strlen(plain))
                                         : (g_free(plain), g_bytes_ref(rb));
  GdkContentProvider *providers[3] = {
      gdk_content_provider_new_for_bytes(SHAPE_MIME, rb),
      gdk_content_provider_new_for_bytes("text/plain;charset=utf-8", pb),
      gdk_content_provider_new_for_bytes("text/plain", pb)};
  clipboard_set_union(cb, providers, G_N_ELEMENTS(providers));
  g_bytes_unref(rb);
  g_bytes_unref(pb);
  if (cut)
    delete_selection(a);
}

typedef struct {
  GInputStream *stream;
  GByteArray *buf;
} ClipboardReadState;

static void clipboard_read_state_free(gpointer data) {
  ClipboardReadState *st = data;
  if (!st)
    return;
  g_clear_object(&st->stream);
  if (st->buf)
    g_byte_array_unref(st->buf);
  g_free(st);
}

static void apply_clipboard_text(UiOpContext *op, const char *text) {
  if (!ui_op_valid(op))
    return;
  App *a = op->life->app;
  if (a->playing || a->dragging || a->panning ||
      g_hash_table_size(a->locked)) {
    if (a->status)
      gtk_label_set_text(GTK_LABEL(a->status),
                         "Paste cancelled: finish the current edit and paste again.");
    return;
  }
  paste_text(a, text);
}

static void on_clipboard_chunk_read(GObject *src, GAsyncResult *res,
                                    gpointer data) {
  UiOpContext *op = data;
  GError *err = NULL;
  GBytes *chunk = g_input_stream_read_bytes_finish(G_INPUT_STREAM(src), res, &err);
  if (!ui_op_valid(op) || err || !chunk) {
    g_clear_pointer(&chunk, g_bytes_unref);
    g_clear_error(&err);
    ui_op_free(op);
    return;
  }
  App *a = op->life->app;
  ClipboardReadState *st = op->user_data;
  gsize n = 0;
  const guint8 *bytes = g_bytes_get_data(chunk, &n);
  if (st->buf->len + n > LD_MAX_CLIPBOARD) {
    if (a->status)
      gtk_label_set_text(GTK_LABEL(a->status),
                         "Clipboard data exceeds the 4 MiB limit.");
    g_bytes_unref(chunk);
    ui_op_free(op);
    return;
  }
  if (n == 0) {
    if (st->buf->len > 0 &&
        g_utf8_validate((const char *)st->buf->data, st->buf->len, NULL)) {
      g_byte_array_append(st->buf, (const guint8 *)"", 1);
      apply_clipboard_text(op, (const char *)st->buf->data);
    }
    g_bytes_unref(chunk);
    ui_op_free(op);
    return;
  }
  g_byte_array_append(st->buf, bytes, (guint)n);
  g_bytes_unref(chunk);
  g_input_stream_read_bytes_async(st->stream, 65536, G_PRIORITY_DEFAULT,
                                  op->cancel, on_clipboard_chunk_read, op);
}

static void on_clipboard_text_done(GObject *src, GAsyncResult *res,
                                   gpointer data) {
  UiOpContext *op = data;
  GError *err = NULL;
  char *text = gdk_clipboard_read_text_finish(GDK_CLIPBOARD(src), res, &err);
  if (text && *text)
    apply_clipboard_text(op, text);
  g_free(text);
  g_clear_error(&err);
  ui_op_free(op);
}

static void on_clipboard_read_ready(GObject *src, GAsyncResult *res,
                                    gpointer data) {
  UiOpContext *op = data;
  GError *err = NULL;
  const char *out_mime = NULL;
  GInputStream *stream =
      gdk_clipboard_read_finish(GDK_CLIPBOARD(src), res, &out_mime, &err);
  if (!ui_op_valid(op)) {
    g_clear_object(&stream);
    g_clear_error(&err);
    ui_op_free(op);
    return;
  }
  if (!stream) {
    gboolean cancelled =
        err && g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED);
    g_clear_error(&err);
    if (!cancelled) {
      gdk_clipboard_read_text_async(GDK_CLIPBOARD(src), op->cancel,
                                    on_clipboard_text_done, op);
      return;
    }
    ui_op_free(op);
    return;
  }
  ClipboardReadState *st = g_new0(ClipboardReadState, 1);
  st->stream = stream;
  st->buf = g_byte_array_new();
  op->user_data = st;
  op->destroy_data = clipboard_read_state_free;
  g_input_stream_read_bytes_async(st->stream, 65536, G_PRIORITY_DEFAULT,
                                  op->cancel, on_clipboard_chunk_read, op);
}

static void paste_selection(App *a) {
  if (!a || !a->doc || a->playing || a->dragging || a->panning ||
      g_hash_table_size(a->locked))
    return;
  GdkClipboard *cb = app_clipboard(a);
  if (!cb)
    return;
  UiOpContext *op = ui_op_new(a, a->doc->generation, NULL, NULL);
  if (!op)
    return;
  const char *mimes[] = {SHAPE_MIME, "text/plain;charset=utf-8", "text/plain",
                         NULL};
  gdk_clipboard_read_async(cb, mimes, G_PRIORITY_DEFAULT, op->cancel,
                           on_clipboard_read_ready, op);
}

/* Shared GTK 4 modal/form helpers for typography, visual and export dialogs. */
static GtkWidget *dropdown_new(const char *const *ids, const char *const *labels,
                               const char *active) {
  GtkWidget *dd = gtk_drop_down_new_from_strings(labels ? labels : ids);
  g_object_set_data_full(G_OBJECT(dd), "ld-ids", g_strdupv((char **)ids),
                         (GDestroyNotify)g_strfreev);
  guint idx = 0;
  if (active) {
    for (guint i = 0; ids[i]; i++) {
      if (!strcmp(ids[i], active)) {
        idx = i;
        break;
      }
    }
  }
  gtk_drop_down_set_selected(GTK_DROP_DOWN(dd), idx);
  return dd;
}

static const char *dropdown_id(GtkWidget *dd) {
  if (!dd)
    return "";
  char **ids = g_object_get_data(G_OBJECT(dd), "ld-ids");
  guint sel = gtk_drop_down_get_selected(GTK_DROP_DOWN(dd));
  if (!ids)
    return "";
  guint len = g_strv_length(ids);
  return sel < len ? ids[sel] : "";
}

static void dropdown_set_id(GtkWidget *dd, const char *id) {
  if (!dd || !id)
    return;
  char **ids = g_object_get_data(G_OBJECT(dd), "ld-ids");
  if (!ids)
    return;
  for (guint i = 0; ids[i]; i++) {
    if (!strcmp(ids[i], id)) {
      gtk_drop_down_set_selected(GTK_DROP_DOWN(dd), i);
      return;
    }
  }
}

static GtkWidget *text_option(GtkWidget *grid, int row, const char *label,
                              const char *value) {
  GtkWidget *entry = gtk_entry_new();
  gtk_editable_set_text(GTK_EDITABLE(entry), value ? value : "");
  gtk_grid_attach(GTK_GRID(grid), label_new(label, NULL), 0, row, 1, 1);
  gtk_grid_attach(GTK_GRID(grid), entry, 1, row, 1, 1);
  return entry;
}

static GtkWidget *number_option(GtkWidget *grid, int row, const char *label,
                                double value, double min, double max,
                                double step) {
  GtkWidget *spin = gtk_spin_button_new_with_range(min, max, step);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(spin), value);
  gtk_grid_attach(GTK_GRID(grid), label_new(label, NULL), 0, row, 1, 1);
  gtk_grid_attach(GTK_GRID(grid), spin, 1, row, 1, 1);
  return spin;
}

static GtkWidget *choice_option(GtkWidget *grid, int row, const char *label,
                                const char *value, const char *choices) {
  char **values = g_strsplit(choices, " ", -1);
  GtkWidget *dd = dropdown_new((const char *const *)values, NULL, value);
  g_strfreev(values);
  gtk_grid_attach(GTK_GRID(grid), label_new(label, NULL), 0, row, 1, 1);
  gtk_grid_attach(GTK_GRID(grid), dd, 1, row, 1, 1);
  return dd;
}

static gboolean on_modal_key_pressed(GtkEventControllerKey *ctrl, guint keyval,
                                     guint keycode, GdkModifierType state,
                                     gpointer data) {
  (void)ctrl;
  (void)keycode;
  (void)state;
  GtkWidget *win = data;
  if (keyval == GDK_KEY_Escape && win) {
    gtk_window_destroy(GTK_WINDOW(win));
    return TRUE;
  }
  return FALSE;
}

static void on_modal_cancel_clicked(GtkButton *b, gpointer data) {
  (void)b;
  if (data)
    gtk_window_destroy(GTK_WINDOW(data));
}

static GtkWidget *modal_dialog_create(App *a, UiOpContext *op, const char *title,
                                      int width, int height,
                                      const char *cancel_lbl,
                                      const char *ok_lbl, GtkWidget **out_body,
                                      GtkWidget **out_actions,
                                      GtkWidget **out_ok) {
  GtkWidget *win = gtk_window_new();
  op->dialog_win = win;
  gtk_window_set_title(GTK_WINDOW(win), title);
  gtk_window_set_transient_for(GTK_WINDOW(win), GTK_WINDOW(a->window));
  gtk_window_set_modal(GTK_WINDOW(win), TRUE);
  gtk_window_set_destroy_with_parent(GTK_WINDOW(win), FALSE);
  gtk_window_set_default_size(GTK_WINDOW(win), width, height);

  GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  GtkWidget *body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  box_add(outer, body, TRUE);

  GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_set_halign(actions, GTK_ALIGN_END);
  gtk_widget_set_margin_start(actions, 16);
  gtk_widget_set_margin_end(actions, 16);
  gtk_widget_set_margin_top(actions, 10);
  gtk_widget_set_margin_bottom(actions, 14);
  if (cancel_lbl) {
    GtkWidget *cb = gtk_button_new_with_label(cancel_lbl);
    g_signal_connect(cb, "clicked", G_CALLBACK(on_modal_cancel_clicked), win);
    box_add(actions, cb, FALSE);
  }
  GtkWidget *ok = NULL;
  if (ok_lbl) {
    ok = gtk_button_new_with_label(ok_lbl);
    gtk_widget_add_css_class(ok, "suggested-action");
    box_add(actions, ok, FALSE);
    gtk_window_set_default_widget(GTK_WINDOW(win), ok);
  }
  box_add(outer, gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE);
  box_add(outer, actions, FALSE);
  gtk_window_set_child(GTK_WINDOW(win), outer);

  GtkEventController *keys = gtk_event_controller_key_new();
  gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
  g_signal_connect(keys, "key-pressed", G_CALLBACK(on_modal_key_pressed), win);
  gtk_widget_add_controller(win, keys);

  if (out_body)
    *out_body = body;
  if (out_actions)
    *out_actions = actions;
  if (out_ok)
    *out_ok = ok;
  return win;
}

static void release_op_locks(UiOpContext *op, gboolean refresh) {
  if (!op || !op->life || !op->life->alive || !op->life->app)
    return;
  App *a = op->life->app;
  if (a->doc && a->doc->generation == op->doc_generation) {
    for (guint i = 0; op->targets && i < op->targets->len; i++) {
      UiEditTarget *target = g_ptr_array_index(op->targets, i);
      g_hash_table_remove(a->locked, target->id);
    }
    if (refresh && ui_op_valid(op))
      app_refresh(a);
  }
}

/* A modal owns its edit targets even if another callback changes selection. */
static gboolean commit_modal(UiOpContext *op, JsonArray *commands) {
  GError *error = NULL;
  App *a = op->life->app;
  gboolean ok = app_apply(a, commands, "human", &error);
  json_array_unref(commands);
  if (!ok) {
    const char *buttons[] = {"OK", NULL};
    ui_async_alert_parent(a, GTK_WINDOW(op->dialog_win), op->doc_generation,
                          "The selected objects could not be updated.",
                          error ? error->message : "Please reopen the editor.",
                          buttons, 0, 0, NULL, NULL, NULL);
    g_clear_error(&error);
  }
  return ok;
}

typedef struct {
  GtkWidget *win;
  GtkWidget *font, *size, *weight, *color, *align, *valign, *padding, *fit,
      *height, *fill, *opacity;
  char *initial_fill;
} TypographyState;

static void typography_state_free(gpointer data) {
  TypographyState *st = data;
  if (!st)
    return;
  g_free(st->initial_fill);
  g_free(st);
}

static void on_locked_modal_destroy(GtkWidget *w, gpointer data) {
  UiOpContext *op = data;
  if (!op)
    return;
  if (op->dialog_win == w)
    op->dialog_win = NULL;
  release_op_locks(op, TRUE);
  ui_op_free(op);
}

static void on_typography_apply(GtkButton *b, gpointer data) {
  (void)b;
  UiOpContext *op = data;
  if (!ui_op_valid(op))
    return;
  TypographyState *st = op->user_data;
  JsonNode *changes = json_object_node();
  JsonObject *co = json_node_get_object(changes);
  json_object_set_string_member(co, "font",
                                gtk_editable_get_text(GTK_EDITABLE(st->font)));
  json_object_set_string_member(co, "text_color",
                                gtk_editable_get_text(GTK_EDITABLE(st->color)));
  const char *fill = gtk_editable_get_text(GTK_EDITABLE(st->fill));
  if (g_strcmp0(fill, st->initial_fill ? st->initial_fill : ""))
    json_object_set_string_member(co, "fill", fill);
  json_object_set_boolean_member(co, "bold",
                                 !strcmp(dropdown_id(st->weight), "bold"));
  const char *keys[] = {"align", "valign", "fit"};
  GtkWidget *choices[] = {st->align, st->valign, st->fit};
  for (int i = 0; i < 3; i++)
    json_object_set_string_member(co, keys[i], dropdown_id(choices[i]));
  const char *nk[] = {"font_size", "padding", "line_height", "fill_opacity"};
  GtkWidget *numbers[] = {st->size, st->padding, st->height, st->opacity};
  for (int i = 0; i < 4; i++)
    json_object_set_double_member(
        co, nk[i], gtk_spin_button_get_value(GTK_SPIN_BUTTON(numbers[i])));
  JsonArray *commands = commands_new();
  for (guint i = 0; i < op->targets->len; i++) {
    UiEditTarget *target = g_ptr_array_index(op->targets, i);
    JsonNode *n = json_object_node();
    JsonObject *o = json_node_get_object(n);
    json_object_set_string_member(o, "op", "update");
    json_object_set_string_member(o, "id", target->id);
    json_object_set_int_member(o, "expected_revision", target->revision);
    json_object_set_member(o, "changes", json_node_copy(changes));
    commands_add(commands, n);
  }
  json_node_free(changes);
  if (!commit_modal(op, commands))
    return;
  GtkWidget *win = st->win;
  if (win)
    gtk_window_destroy(GTK_WINDOW(win));
}

static void typography_dialog(App *a) {
  if (!a || !a->window || !a->doc || !g_hash_table_size(a->selection) ||
      a->dragging || g_hash_table_size(a->locked))
    return;
  Shape *s = NULL;
  GHashTableIter it;
  gpointer id;
  g_hash_table_iter_init(&it, a->selection);
  while (g_hash_table_iter_next(&it, &id, NULL)) {
    if (!s)
      s = doc_find(a->doc, id);
    g_hash_table_add(a->locked, g_strdup(id));
  }
  if (!s) {
    g_hash_table_remove_all(a->locked);
    return;
  }
  TypographyState *st = g_new0(TypographyState, 1);
  st->initial_fill = g_strdup(s->fill);
  UiOpContext *op =
      ui_op_new(a, a->doc->generation, st, typography_state_free);
  if (!op) {
    g_hash_table_remove_all(a->locked);
    return;
  }
  ui_op_capture_selection(op, a);
  GtkWidget *body = NULL, *apply_btn = NULL;
  GtkWidget *win = modal_dialog_create(a, op, "Text and fill", 420, 460,
                                       "Cancel", "Apply", &body, NULL,
                                       &apply_btn);
  st->win = win;
  GtkWidget *grid = gtk_grid_new();
  gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
  gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
  gtk_widget_set_margin_start(grid, 16);
  gtk_widget_set_margin_end(grid, 16);
  gtk_widget_set_margin_top(grid, 16);
  gtk_widget_set_margin_bottom(grid, 16);
  st->font = text_option(grid, 0, "Font family", s->font);
  st->size = number_option(grid, 1, "Font size (points)", s->font_size, 10, 200,
                           1);
  st->weight = choice_option(grid, 2, "Weight", s->bold ? "bold" : "normal",
                             "normal bold");
  st->color = text_option(grid, 3, "Label color / auto", s->text_color);
  st->align =
      choice_option(grid, 4, "Alignment", s->align, "left center right");
  st->valign = choice_option(grid, 5, "Vertical alignment", s->valign,
                             "top center bottom");
  st->padding = number_option(grid, 6, "Padding", s->padding, 0, 100, 1);
  st->fit = choice_option(grid, 7, "Text fitting", s->fit, "shrink wrap");
  st->height =
      number_option(grid, 8, "Line height", s->line_height, .5, 4, .1);
  st->fill = text_option(grid, 9, "Fill color / none", s->fill);
  st->opacity =
      number_option(grid, 10, "Fill opacity", s->fill_opacity, 0, 1, .05);

  GtkWidget *scroll = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                 GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(scroll),
                                                  FALSE);
  gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll),
                                                   FALSE);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), grid);
  box_add(body, scroll, TRUE);

  g_signal_connect(apply_btn, "clicked", G_CALLBACK(on_typography_apply), op);
  g_signal_connect(win, "destroy", G_CALLBACK(on_locked_modal_destroy), op);
  gtk_window_present(GTK_WINDOW(win));
}

static void original_icon(GtkButton *b, gpointer entry) {
  (void)b;
  gtk_editable_set_text(GTK_EDITABLE(entry), "original");
}

static gboolean gradient_eligible(Shape *s) {
  return strcmp(s->type, "vector") && strcmp(s->type, "text") &&
         strcmp(s->type, "line") && strcmp(s->type, "arrow") &&
         strcmp(s->type, "pen");
}

typedef struct {
  GtkWidget *win;
  GtkWidget *radius, *alpha, *outline, *icon, *enabled, *angle, *count;
  GtkWidget *colors[8], *positions[8];
} VisualState;

static void on_visual_apply(GtkButton *b, gpointer data) {
  (void)b;
  UiOpContext *op = data;
  if (!ui_op_valid(op))
    return;
  App *a = op->life->app;
  VisualState *st = op->user_data;
  gboolean use = gtk_check_button_get_active(GTK_CHECK_BUTTON(st->enabled));
  gboolean valid = TRUE;
  JsonNode *gn = json_object_node();
  JsonObject *go = json_node_get_object(gn);
  JsonArray *sa = json_array_new();
  json_object_set_double_member(
      go, "angle", gtk_spin_button_get_value(GTK_SPIN_BUTTON(st->angle)));
  json_object_set_array_member(go, "stops", sa);
  double previous = -1;
  int total = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(st->count));
  for (int k = 0; k < total; k++) {
    const char *text = gtk_editable_get_text(GTK_EDITABLE(st->colors[k]));
    VisualColor color;
    double offset =
        gtk_spin_button_get_value(GTK_SPIN_BUTTON(st->positions[k])) / 100.;
    if (!visual_color_parse(text, &color) || offset < previous)
      valid = FALSE;
    previous = offset;
    JsonObject *stop = json_object_new();
    json_object_set_string_member(stop, "color", text);
    json_object_set_double_member(stop, "offset", offset);
    json_array_add_object_element(sa, stop);
  }
  const char *icon_col = gtk_editable_get_text(GTK_EDITABLE(st->icon));
  VisualColor parsed;
  if (strcmp(icon_col, "original") && !visual_color_parse(icon_col, &parsed))
    valid = FALSE;
  if (!valid && (use || strcmp(icon_col, "original"))) {
    json_node_free(gn);
    const char *buttons[] = {"OK", NULL};
    ui_async_alert_parent(a, GTK_WINDOW(st->win), a->doc->generation,
                          "Use valid colors and increasing gradient positions.",
                          NULL, buttons, 0, 0, NULL, NULL, NULL);
    return;
  }
  JsonArray *cmds = commands_new();
  for (guint i = 0; i < op->targets->len; i++) {
    UiEditTarget *target = g_ptr_array_index(op->targets, i);
    Shape *shape = doc_find(a->doc, target->id);
    JsonNode *n = json_object_node();
    JsonObject *o = json_node_get_object(n), *changes = json_object_new();
    json_object_set_string_member(o, "op", "update");
    json_object_set_string_member(o, "id", target->id);
    json_object_set_int_member(o, "expected_revision", target->revision);
    json_object_set_object_member(o, "changes", changes);
    json_object_set_double_member(
        changes, "fill_opacity",
        gtk_spin_button_get_value(GTK_SPIN_BUTTON(st->alpha)));
    json_object_set_double_member(
        changes, "stroke_opacity",
        gtk_spin_button_get_value(GTK_SPIN_BUTTON(st->outline)));
    if (shape && (!strcmp(shape->type, "rectangle") ||
                  !strcmp(shape->type, "rounded")))
      json_object_set_double_member(
          changes, "corner_radius",
          gtk_spin_button_get_value(GTK_SPIN_BUTTON(st->radius)));
    if (shape && !strcmp(shape->type, "vector"))
      json_object_set_string_member(changes, "icon_color", icon_col);
    if (shape && gradient_eligible(shape)) {
      if (use)
        json_object_set_member(changes, "fill_gradient", json_node_copy(gn));
      else
        json_object_set_null_member(changes, "fill_gradient");
    }
    commands_add(cmds, n);
  }
  json_node_free(gn);
  if (!commit_modal(op, cmds))
    return;
  if (st->win)
    gtk_window_destroy(GTK_WINDOW(st->win));
}

static void visual_dialog(App *a) {
  if (!a || !a->window || !a->doc || !g_hash_table_size(a->selection) ||
      a->dragging || g_hash_table_size(a->locked))
    return;
  Shape *s = NULL;
  GHashTableIter it;
  gpointer id;
  g_hash_table_iter_init(&it, a->selection);
  while (g_hash_table_iter_next(&it, &id, NULL)) {
    if (!s)
      s = doc_find(a->doc, id);
    g_hash_table_add(a->locked, g_strdup(id));
  }
  if (!s) {
    g_hash_table_remove_all(a->locked);
    return;
  }
  VisualState *st = g_new0(VisualState, 1);
  UiOpContext *op = ui_op_new(a, a->doc->generation, st, g_free);
  if (!op) {
    g_hash_table_remove_all(a->locked);
    return;
  }
  ui_op_capture_selection(op, a);
  JsonNode *initial = shape_json(s);
  JsonObject *io = json_node_get_object(initial);
  GtkWidget *body = NULL, *apply_btn = NULL;
  GtkWidget *win = modal_dialog_create(a, op, "Shape and paint", 470, 520,
                                       "Cancel", "Apply", &body, NULL,
                                       &apply_btn);
  st->win = win;
  GtkWidget *grid = gtk_grid_new();
  gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
  gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
  gtk_widget_set_margin_start(grid, 16);
  gtk_widget_set_margin_end(grid, 16);
  gtk_widget_set_margin_top(grid, 16);
  gtk_widget_set_margin_bottom(grid, 16);
  st->radius = number_option(
      grid, 0, "Corner radius (rectangles)",
      visual_radius(s->visual, !strcmp(s->type, "rounded") ? 16 : 0), 0, 10000,
      1);
  st->alpha =
      number_option(grid, 1, "Fill opacity", s->fill_opacity, 0, 1, .05);
  st->outline = number_option(grid, 2, "Outline opacity",
                              visual_stroke_opacity(s->visual), 0, 1, .05);
  st->icon = text_option(grid, 3, "Icon color / original",
                         jstr(io, "icon_color", "original"));
  GtkWidget *reset = gtk_button_new_with_label("Original icon colors");
  gtk_grid_attach(GTK_GRID(grid), reset, 1, 4, 1, 1);
  g_signal_connect(reset, "clicked", G_CALLBACK(original_icon), st->icon);
  st->enabled =
      gtk_check_button_new_with_label("Linear gradient (filled shapes)");
  gtk_grid_attach(GTK_GRID(grid), st->enabled, 0, 5, 2, 1);
  gtk_check_button_set_active(GTK_CHECK_BUTTON(st->enabled),
                              visual_has_gradient(s->visual));
  JsonObject *gradient =
      json_object_has_member(io, "fill_gradient")
          ? json_object_get_object_member(io, "fill_gradient")
          : NULL;
  JsonArray *stops =
      gradient ? json_object_get_array_member(gradient, "stops") : NULL;
  st->angle = number_option(
      grid, 6, "Gradient angle (degrees)",
      gradient ? jnum(gradient, "angle", 180) : 180, -360000, 360000, 1);
  st->count = number_option(grid, 7, "Number of stops",
                            stops ? json_array_get_length(stops) : 2, 2, 8, 1);
  for (int k = 0; k < 8; k++) {
    JsonObject *stop = stops && k < (int)json_array_get_length(stops)
                           ? json_array_get_object_element(stops, k)
                           : NULL;
    char *label = g_strdup_printf("Stop %d · color / alpha", k + 1);
    st->colors[k] = text_option(grid, 8 + 2 * k, label,
                                stop ? jstr(stop, "color", "#ffffff")
                                : k  ? "#000000"
                                     : "#ffffff");
    g_free(label);
    st->positions[k] = number_option(grid, 9 + 2 * k, "Position (%)",
                                     stop ? 100 * jnum(stop, "offset", 0)
                                     : k  ? 100
                                          : 0,
                                     0, 100, 1);
  }
  json_node_free(initial);
  gtk_widget_set_name(st->radius, "visual-radius");
  gtk_widget_set_name(st->enabled, "visual-gradient");
  gtk_widget_set_name(st->icon, "visual-icon-color");
  gtk_widget_set_name(st->count, "visual-stop-count");

  GtkWidget *scroll = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                 GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(scroll),
                                                  FALSE);
  gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll),
                                                   FALSE);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), grid);
  box_add(body, scroll, TRUE);

  g_signal_connect(apply_btn, "clicked", G_CALLBACK(on_visual_apply), op);
  g_signal_connect(win, "destroy", G_CALLBACK(on_locked_modal_destroy), op);
  gtk_window_present(GTK_WINDOW(win));
}

/* Native asynchronous Export dialog; previews and exports from the committed
 * document rather than reduced-detail viewport caches. */
typedef struct {
  gint refs;
  gboolean closed;
  UiOpContext *op;
  App *app;
  GtkWidget *win;
  GtkWidget *format, *scale, *columns, *unicode, *fence, *wrapper, *background,
      *preview, *text, *text_scroll, *text_options, *image_options;
  GtkWidget *scope, *theme, *title, *legend, *frame;
  char *cached;
} ExportState;

static ExportState *export_state_ref(ExportState *e) {
  g_atomic_int_inc(&e->refs);
  return e;
}

static void export_state_unref(ExportState *e) {
  if (!e)
    return;
  if (g_atomic_int_dec_and_test(&e->refs)) {
    g_free(e->cached);
    g_free(e);
  }
}

static void export_state_destroy_notify(gpointer data) {
  export_state_unref(data);
}

static Doc export_view(ExportState *e) {
  if (gtk_drop_down_get_selected(GTK_DROP_DOWN(e->scope)) == 1)
    return doc_export_view(e->app->doc, NULL, e->app->selection);
  Doc view = *e->app->doc;
  view.shapes = g_ptr_array_ref(e->app->doc->shapes);
  return view;
}

static ExportOptions export_options(ExportState *e) {
  ExportOptions options = {
      .format = dropdown_id(e->format),
      .background =
          gtk_check_button_get_active(GTK_CHECK_BUTTON(e->background))
              ? "canvas"
              : "transparent",
      .theme = dropdown_id(e->theme),
      .title = gtk_editable_get_text(GTK_EDITABLE(e->title)),
      .legend = gtk_editable_get_text(GTK_EDITABLE(e->legend)),
      .frame = gtk_check_button_get_active(GTK_CHECK_BUTTON(e->frame)),
      .scale = (int)gtk_drop_down_get_selected(GTK_DROP_DOWN(e->scale)) + 1};
  if (gtk_drop_down_get_selected(GTK_DROP_DOWN(e->scope)) == 2) {
    options.region = TRUE;
    options.x = -e->app->pan_x / e->app->zoom;
    options.y = -e->app->pan_y / e->app->zoom;
    options.w = e->app->width / e->app->zoom;
    options.h = e->app->height / e->app->zoom;
  }
  return options;
}

static void export_preview_draw(GtkDrawingArea *area, cairo_t *c, int width,
                                int height, gpointer data) {
  (void)area;
  ExportState *e = data;
  if (!e || e->closed || !e->op || !ui_op_valid(e->op))
    return;
  Doc view = export_view(e);
  ExportOptions options = export_options(e);
  export_draw_preview(c, &view, &options, width, height);
  g_ptr_array_unref(view.shapes);
}

static void export_refresh(ExportState *e) {
  if (!e || e->closed || !e->op || !ui_op_valid(e->op))
    return;
  guint format = gtk_drop_down_get_selected(GTK_DROP_DOWN(e->format));
  gtk_widget_set_visible(e->text_options, format == 2);
  gtk_widget_set_visible(e->image_options, format != 2);
  gtk_widget_set_visible(e->scale, format == 1);
  gtk_widget_set_visible(e->theme, format != 2);
  gtk_widget_set_visible(e->title, format != 2);
  gtk_widget_set_visible(e->legend, format != 2);
  gtk_widget_set_visible(e->frame, format != 2);
  gtk_widget_set_visible(e->preview, format != 2);
  gtk_widget_set_visible(e->text_scroll, format == 2);
  g_free(e->cached);
  e->cached = NULL;
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(e->text));
  if (format == 2) {
    GError *error = NULL;
    Doc view = export_view(e);
    ExportOptions options = export_options(e);
    e->cached = export_text_region(
        &view, gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(e->columns)),
        gtk_check_button_get_active(GTK_CHECK_BUTTON(e->unicode)),
        dropdown_id(e->wrapper),
        gtk_check_button_get_active(GTK_CHECK_BUTTON(e->fence)), &options,
        &error);
    g_ptr_array_unref(view.shapes);
    gtk_text_buffer_set_text(buffer,
                             e->cached ? e->cached
                             : error   ? error->message
                                       : "",
                             -1);
    g_clear_error(&error);
  } else if (gtk_text_buffer_get_char_count(buffer)) {
    gtk_text_buffer_set_text(buffer, "", 0);
  }
  gtk_widget_queue_draw(e->preview);
}

static void on_export_changed(GtkWidget *w, gpointer data) {
  (void)w;
  export_refresh(data);
}

static void on_export_param(GObject *obj, GParamSpec *pspec, gpointer data) {
  (void)obj;
  (void)pspec;
  export_refresh(data);
}

static void on_export_copy_text(GtkButton *b, gpointer data) {
  (void)b;
  ExportState *e = data;
  if (!e || e->closed || !e->op || !ui_op_valid(e->op))
    return;
  dropdown_set_id(e->format, "text");
  export_refresh(e);
  if (e->cached) {
    GdkClipboard *cb = app_clipboard(e->app);
    if (cb)
      gdk_clipboard_set_text(cb, e->cached);
  }
}

static void on_export_save_file_done(GObject *src, GAsyncResult *res,
                                     gpointer data) {
  ExportState *e = data;
  GError *err = NULL;
  GFile *file = gtk_file_dialog_save_finish(GTK_FILE_DIALOG(src), res, &err);
  if (!e->closed && e->op && ui_op_valid(e->op)) {
    App *a = e->app;
    if (file) {
      char *path = g_file_get_path(file);
      if (path) {
        const char *format = dropdown_id(e->format);
        GError *write_err = NULL;
        gboolean ok;
        Doc view = export_view(e);
        ExportOptions options = export_options(e);
        if (!strcmp(format, "text")) {
          export_refresh(e);
          ok = e->cached && file_write_contents(path, a->doc->path, e->cached,
                                                strlen(e->cached), &write_err);
          if (!ok && !write_err)
            fail(&write_err, "Text export could not be generated");
        } else {
          ok = export_image_options(&view, path, &options, &write_err);
        }
        g_ptr_array_unref(view.shapes);
        if (ok && !strcmp(format, "png")) {
          guint32 width = 0, height = 0;
          if (export_png_size(path, &width, &height) && a->status) {
            char *message =
                g_strdup_printf("Exported PNG · %u × %u pixels", width, height);
            gtk_label_set_text(GTK_LABEL(a->status), message);
            g_free(message);
          }
        }
        g_free(path);
        if (ok) {
          GtkWidget *win = e->win;
          if (win)
            gtk_window_destroy(GTK_WINDOW(win));
        } else {
          report_error(a, write_err);
        }
      } else {
        report_status_error(a, "Only local filesystem paths are supported.");
      }
    } else if (err && !g_error_matches(err, GTK_DIALOG_ERROR,
                                       GTK_DIALOG_ERROR_DISMISSED) &&
               !g_error_matches(err, GTK_DIALOG_ERROR,
                                GTK_DIALOG_ERROR_CANCELLED) &&
               !g_error_matches(err, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
      report_error(a, g_steal_pointer(&err));
    }
  }
  g_clear_object(&file);
  g_clear_error(&err);
  export_state_unref(e);
}

static void on_export_clicked(GtkButton *b, gpointer data) {
  (void)b;
  ExportState *e = data;
  if (!e || e->closed || !e->op || !ui_op_valid(e->op))
    return;
  App *a = e->app;
  if (gtk_drop_down_get_selected(GTK_DROP_DOWN(e->scope)) == 1) {
    Doc view = export_view(e);
    guint n = view.shapes->len;
    g_ptr_array_unref(view.shapes);
    if (!n) {
      const char *buttons[] = {"OK", NULL};
      ui_async_alert_parent(a, GTK_WINDOW(e->win), a->doc->generation,
                            "Select objects before exporting a selection.",
                            NULL, buttons, 0, 0, NULL, NULL, NULL);
      return;
    }
  }
  const char *format = dropdown_id(e->format);
  char *filename = g_strdup_printf("%s.%s", a->doc->name ? a->doc->name : "drawing",
                                   !strcmp(format, "text") ? "txt" : format);
  GtkFileDialog *dlg = gtk_file_dialog_new();
  gtk_file_dialog_set_title(dlg, "Export drawing");
  gtk_file_dialog_set_modal(dlg, TRUE);
  gtk_file_dialog_set_initial_name(dlg, filename);
  gtk_file_dialog_save(dlg, GTK_WINDOW(e->win), e->op->cancel,
                       on_export_save_file_done, export_state_ref(e));
  g_object_unref(dlg);
  g_free(filename);
}

static void on_export_dialog_destroy(GtkWidget *w, gpointer data) {
  ExportState *e = data;
  if (!e)
    return;
  e->closed = TRUE;
  e->win = NULL;
  UiOpContext *op = e->op;
  e->op = NULL;
  if (op) {
    if (op->dialog_win == w)
      op->dialog_win = NULL;
    if (op->cancel)
      g_cancellable_cancel(op->cancel);
    ui_op_free(op);
  }
}

static void export_workarea(App *a, int *out_w, int *out_h) {
  GdkRectangle geom = {0, 0, 800, 600};
  GdkDisplay *disp = a && a->window ? gtk_widget_get_display(a->window)
                                    : gdk_display_get_default();
  GdkSurface *surf = a && a->window ? gtk_native_get_surface(GTK_NATIVE(a->window))
                                    : NULL;
  GdkMonitor *mon = (disp && surf) ? gdk_display_get_monitor_at_surface(disp, surf)
                                   : NULL;
  if (!mon && disp) {
    GListModel *mons = gdk_display_get_monitors(disp);
    if (mons && g_list_model_get_n_items(mons) > 0) {
      mon = g_list_model_get_item(mons, 0);
      if (mon)
        gdk_monitor_get_geometry(mon, &geom);
      g_clear_object(&mon);
    }
  } else if (mon) {
    gdk_monitor_get_geometry(mon, &geom);
  }
  *out_w = MAX(1, geom.width - 32);
  *out_h = MAX(1, geom.height - 64);
}

static void export_dialog(App *a) {
  if (!a || !a->window || !a->doc || a->dragging || g_hash_table_size(a->locked))
    return;
  ExportState *e = g_new0(ExportState, 1);
  e->refs = 1;
  e->app = a;
  UiOpContext *op =
      ui_op_new(a, a->doc->generation, e, export_state_destroy_notify);
  if (!op)
    return;
  e->op = op;
  int max_w = 800, max_h = 600;
  export_workarea(a, &max_w, &max_h);
  GtkWidget *body_host = NULL, *actions = NULL, *export_btn = NULL;
  GtkWidget *win = modal_dialog_create(
      a, op, "Export drawing", MIN(560, max_w), MIN(420, max_h), "Cancel",
      "Export…", &body_host, &actions, &export_btn);
  e->win = win;
  gtk_widget_set_name(win, "export-dialog");

  GtkWidget *copy_btn = gtk_button_new_with_label("Copy text");
  gtk_box_insert_child_after(GTK_BOX(actions), copy_btn,
                             gtk_widget_get_first_child(actions));

  GtkWidget *body = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(body),
                                 GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(body),
                                                  FALSE);
  gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(body),
                                                   FALSE);
  box_add(body_host, body, TRUE);

  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(body), box);
  gtk_widget_set_margin_start(box, 20);
  gtk_widget_set_margin_end(box, 20);
  gtk_widget_set_margin_top(box, 16);
  gtk_widget_set_margin_bottom(box, 12);

  static const char *const fmt_ids[] = {"svg", "png", "text", NULL};
  static const char *const fmt_names[] = {
      "SVG — sharp at any size", "PNG — easy to share",
      "Text — ASCII / Unicode / Markdown", NULL};
  e->format = dropdown_new(fmt_ids, fmt_names, "svg");
  gtk_widget_set_name(e->format, "export-format");
  box_add(box, e->format, FALSE);

  static const char *const scope_ids[] = {"whole", "selection", "viewport", NULL};
  static const char *const scope_names[] = {"Whole drawing", "Selection",
                                            "Current viewport", NULL};
  e->scope = dropdown_new(scope_ids, scope_names, "whole");
  gtk_widget_set_name(e->scope, "export-scope");
  box_add(box, e->scope, FALSE);

  e->preview = gtk_drawing_area_new();
  gtk_widget_set_name(e->preview, "export-preview");
  gtk_widget_set_size_request(e->preview, 1, 160);
  gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(e->preview),
                                 export_preview_draw, e, NULL);
  box_add(box, e->preview, FALSE);

  e->text = gtk_text_view_new();
  gtk_widget_set_name(e->text, "export-text");
  gtk_text_view_set_monospace(GTK_TEXT_VIEW(e->text), TRUE);
  gtk_text_view_set_editable(GTK_TEXT_VIEW(e->text), FALSE);
  e->text_scroll = gtk_scrolled_window_new();
  gtk_widget_set_size_request(e->text_scroll, 1, 120);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(e->text_scroll), e->text);
  box_add(box, e->text_scroll, TRUE);

  GtkWidget *advanced = gtk_expander_new("Advanced");
  GtkWidget *options = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_widget_set_margin_top(options, 8);
  gtk_expander_set_child(GTK_EXPANDER(advanced), options);
  box_add(box, advanced, FALSE);

  static const char *const theme_ids[] = {"dark", "light", NULL};
  static const char *const theme_names[] = {"Dark canvas", "Light canvas", NULL};
  e->theme = dropdown_new(theme_ids, theme_names, "dark");
  box_add(options, e->theme, FALSE);

  e->title = gtk_entry_new();
  gtk_entry_set_placeholder_text(GTK_ENTRY(e->title), "Optional export title");
  e->legend = gtk_entry_new();
  gtk_entry_set_placeholder_text(GTK_ENTRY(e->legend), "Optional legend");
  gtk_entry_set_max_length(GTK_ENTRY(e->title), 256);
  gtk_entry_set_max_length(GTK_ENTRY(e->legend), 512);
  box_add(options, e->title, FALSE);
  box_add(options, e->legend, FALSE);

  e->frame = gtk_check_button_new_with_label("Add frame");
  box_add(options, e->frame, FALSE);

  e->image_options = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
  e->background = gtk_check_button_new_with_label("Canvas background");
  gtk_check_button_set_active(GTK_CHECK_BUTTON(e->background), TRUE);
  static const char *const scale_ids[] = {"1", "2", NULL};
  static const char *const scale_names[] = {"1× resolution", "2× resolution",
                                            NULL};
  e->scale = dropdown_new(scale_ids, scale_names, "1");
  box_add(e->image_options, e->background, FALSE);
  box_add(e->image_options, e->scale, FALSE);
  box_add(options, e->image_options, FALSE);

  e->text_options = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
  e->columns = gtk_spin_button_new_with_range(40, 240, 10);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(e->columns), 100);
  e->unicode = gtk_check_button_new_with_label("Unicode lines");
  gtk_check_button_set_active(GTK_CHECK_BUTTON(e->unicode), TRUE);
  e->fence = gtk_check_button_new_with_label("Markdown fence");
  box_add(row, label_new("Columns", NULL), FALSE);
  box_add(row, e->columns, FALSE);
  box_add(row, e->unicode, FALSE);
  box_add(row, e->fence, FALSE);
  box_add(e->text_options, row, FALSE);

  static const char *const wrap_ids[] = {
      "none",          "star",        "star-filled", "triple-quotes",
      "hash",          "slash",       "three-slashes", "dash",
      "apostrophe",    "backticks",   "four-spaces", "semicolon",
      NULL};
  static const char *const wrap_names[] = {
      "No comment wrapper", "/* … */",         "/* * … */",
      "Triple quotes",      "# hash",          "// slash",
      "/// triple slash",   "-- dash",         "' apostrophe",
      "``` backticks",      "Four-space indent", "; semicolon",
      NULL};
  e->wrapper = dropdown_new(wrap_ids, wrap_names, "none");
  box_add(e->text_options, e->wrapper, FALSE);
  box_add(e->text_options,
          label_new("Curves become character approximations; colors and fills "
                    "are omitted.",
                    "muted"),
          FALSE);
  box_add(options, e->text_options, FALSE);
  box_add(box, label_new("Your original drawing stays editable.", "muted"),
          FALSE);

  g_signal_connect(e->title, "changed", G_CALLBACK(on_export_changed), e);
  g_signal_connect(e->legend, "changed", G_CALLBACK(on_export_changed), e);
  g_signal_connect(e->frame, "toggled", G_CALLBACK(on_export_changed), e);
  g_signal_connect(e->scope, "notify::selected", G_CALLBACK(on_export_param), e);
  g_signal_connect(e->theme, "notify::selected", G_CALLBACK(on_export_param), e);
  g_signal_connect(e->scale, "notify::selected", G_CALLBACK(on_export_param), e);
  g_signal_connect(e->background, "toggled", G_CALLBACK(on_export_changed), e);
  g_signal_connect(e->format, "notify::selected", G_CALLBACK(on_export_param), e);
  g_signal_connect(e->columns, "value-changed", G_CALLBACK(on_export_changed), e);
  g_signal_connect(e->unicode, "toggled", G_CALLBACK(on_export_changed), e);
  g_signal_connect(e->fence, "toggled", G_CALLBACK(on_export_changed), e);
  g_signal_connect(e->wrapper, "notify::selected", G_CALLBACK(on_export_param),
                   e);

  g_signal_connect(copy_btn, "clicked", G_CALLBACK(on_export_copy_text), e);
  g_signal_connect(export_btn, "clicked", G_CALLBACK(on_export_clicked), e);
  g_signal_connect(win, "destroy", G_CALLBACK(on_export_dialog_destroy), e);

  export_refresh(e);
  gtk_window_present(GTK_WINDOW(win));
}

static void on_history_dialog_destroy(GtkWidget *w, gpointer data) {
  UiOpContext *op = data;
  if (!op)
    return;
  if (op->dialog_win == w)
    op->dialog_win = NULL;
  ui_op_free(op);
}

static void history_dialog(App *a) {
  if (!a || !a->window || !a->doc)
    return;
  UiOpContext *op = ui_op_new(a, a->doc->generation, NULL, NULL);
  if (!op)
    return;
  GtkWidget *body = NULL;
  GtkWidget *win = modal_dialog_create(a, op, "Shared history", 560, 380,
                                       "Close", NULL, &body, NULL, NULL);
  GtkWidget *view = gtk_text_view_new();
  gtk_text_view_set_editable(GTK_TEXT_VIEW(view), FALSE);
  gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(view), FALSE);
  gtk_text_view_set_monospace(GTK_TEXT_VIEW(view), TRUE);
  gtk_widget_set_margin_start(view, 10);
  gtk_widget_set_margin_end(view, 10);
  gtk_widget_set_margin_top(view, 10);
  gtk_widget_set_margin_bottom(view, 10);

  GString *text = g_string_new(
      "Original transaction authors; undo/redo remains chronological.\n\n");
  GQueue *queues[] = {&a->doc->undo, &a->doc->redo};
  for (int k = 0; k < 2; k++) {
    for (GList *l = queues[k]->tail; l; l = l->prev) {
      History *h = l->data;
      GDateTime *time = g_date_time_new_from_unix_local(h->timestamp / 1000000);
      char *stamp = time ? g_date_time_format(time, "%H:%M:%S") : g_strdup("--:--:--");
      if (time)
        g_date_time_unref(time);
      g_string_append_printf(text,
                             "%s  %s  %s  revisions %" G_GUINT64_FORMAT
                             "–%" G_GUINT64_FORMAT "  (%zu bytes)\n",
                             stamp, k ? "redo" : "undo", h->actor,
                             h->revision_before, h->revision_after, h->bytes);
      if (h->html_before || h->html_after)
        g_string_append(text, "    HTML source / page state changed\n");
      g_free(stamp);
    }
  }
  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)),
                           text->str, -1);
  g_string_free(text, TRUE);

  GtkWidget *scroll = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                 GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_propagate_natural_width(
      GTK_SCROLLED_WINDOW(scroll), FALSE);
  gtk_scrolled_window_set_propagate_natural_height(
      GTK_SCROLLED_WINDOW(scroll), FALSE);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), view);
  box_add(body, scroll, TRUE);

  g_signal_connect(win, "destroy", G_CALLBACK(on_history_dialog_destroy), op);
  gtk_window_present(GTK_WINDOW(win));
}

static void action(App *a, const char *name) {
  if (a->playing && strcmp(name, "save"))
    return;
  if (!strcmp(name, "copy-svg")) {
    if (a->popover)
      gtk_popover_popdown(GTK_POPOVER(a->popover));
    copy_svg_selection(a);
    return;
  }
  if (a->popover)
    gtk_popover_popdown(GTK_POPOVER(a->popover));
  if (!strcmp(name, "copy")) {
    copy_selection(a, FALSE);
    return;
  }
  if (!strcmp(name, "cut")) {
    copy_selection(a, TRUE);
    return;
  }
  if (!strcmp(name, "paste")) {
    paste_selection(a);
    return;
  }
  if (!strcmp(name, "duplicate-selection")) {
    duplicate_selection(a);
    return;
  }
  if (!strcmp(name, "visual")) {
    visual_dialog(a);
    return;
  }
  if (!strcmp(name, "typography")) {
    typography_dialog(a);
    return;
  }
  if (!strcmp(name, "export")) {
    export_dialog(a);
    return;
  }
  if (!strcmp(name, "history")) {
    history_dialog(a);
    return;
  }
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
    if (!commit_focused_inspector_before_save(a))
      return;
    if (!app_save(a)) {
      const char *msg = "The drawing could not be saved. Use Save as to "
                        "choose another location.";
      report_status_error(a, msg);
      if (a->window && !g_test_initialized()) {
        const char *buttons[] = {"OK", NULL};
        ui_async_alert(a, a->doc ? a->doc->generation : 0,
                       "Could not save drawing", msg, buttons, 0, 0, NULL,
                       NULL, NULL);
      }
    }
    return;
  }
  if (!strcmp(name, "new")) {
    switch_new_drawing(a, NULL, 0, 0);
    return;
  }
  if (!strcmp(name, "open")) {
    if (!a->window)
      return;
    char *folder = a->doc ? drawing_save_folder(a->doc, NULL) : NULL;
    ui_async_file_open(a, 0, "Open drawing", "Open", folder, TRUE,
                       on_open_file_chosen, NULL, NULL);
    g_free(folder);
    return;
  }
  if (!strcmp(name, "recover")) {
    if (!a->window)
      return;
    const char *buttons[] = {"Cancel", "Choose drawing…", NULL};
    ui_async_alert(
        a, 0,
        "Select the original .ldv.json drawing file that failed to load.\n"
        "SideSketch will check its validated .bak backup and ask before "
        "restoring.",
        NULL, buttons, 0, 1, on_recover_action_done, NULL, NULL);
    return;
  }
  if (!strcmp(name, "saveas") || !strcmp(name, "duplicate")) {
    if (!commit_focused_inspector_before_save(a) || !a->window || !a->doc)
      return;
    GError *e = NULL;
    char *folder = drawing_save_folder(a->doc, &e);
    if (!folder) {
      report_error(a, e);
      return;
    }
    gboolean promote = !strcmp(name, "saveas");
    ui_async_file_save(a, a->doc->generation, "Save editable drawing", folder,
                       "drawing.ldv.json", TRUE, on_save_as_file_chosen,
                       GINT_TO_POINTER(promote), NULL);
    g_free(folder);
    return;
  }
  if (!strcmp(name, "rename")) {
    open_rename_dialog(a);
    return;
  }
  if (!strcmp(name, "clear")) {
    if (!a->window || !a->doc || !a->doc->shapes->len || a->dragging ||
        g_hash_table_size(a->locked))
      return;
    const char *buttons[] = {"Cancel", "Clear", NULL};
    ui_async_alert(a, a->doc->generation,
                   "Clear this drawing? You can undo this action.", NULL,
                   buttons, 0, 0, on_clear_confirmed, NULL, NULL);
    return;
  }
  if (!strcmp(name, "help")) {
    if (!a->window)
      return;
    const char *buttons[] = {"Close", NULL};
    ui_async_alert(
        a, 0, "SideSketch Help",
        "Tools: V select · R rectangle · C ellipse · A arrow\n"
        "L line · P pen · T text · E erase (more tools in Shapes / More)\n\n"
        "Shift: square/circle or constrained line\n"
        "Double-click a shape, or Enter: edit its label\n"
        "Drag corner handles: resize\n"
        "Ctrl+C / X / V: copy / cut / paste\n"
        "Ctrl+Shift+C: copy SVG for Figma Design (outlined labels)\n"
        "Ctrl+D: duplicate · Ctrl+G / Shift+G: group / ungroup\n"
        "Delete: remove · Arrows: nudge · Shift: 10 units\n"
        "Ctrl+Z / Shift+Z: undo / redo (shared history)\n"
        "Space+drag / middle drag: pan · wheel: pan\n"
        "Ctrl+wheel or + / −: zoom · 0: reset · 1: fit\n"
        "Ctrl+N / O / S / E: new / open / save / export\n"
        "F2 / Ctrl+F: Objects & Screens · F3: Properties\n"
        "Ctrl+\\ or Ctrl+Shift+H (Tab): hide / restore interface\n"
        "Esc: cancel gesture or deselect · Theme, Renderer & Home in ☰ menu\n"
        "CLI --renderer=auto|vulkan|opengl|cairo picks graphics backend\n\n"
        "Local agents can connect through the built-in bridge.\n"
        "Each agent transaction is one shared undo step.",
        buttons, 0, 0, NULL, NULL, NULL);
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

static const char *renderer_source_desc(int src) {
  switch (src) {
  case UI_RENDERER_SRC_CLI:
    return "CLI --renderer";
  case UI_RENDERER_SRC_ENV:
    return "GSK_RENDERER env";
  case UI_RENDERER_SRC_SETTINGS:
    return "saved setting";
  default:
    return "automatic";
  }
}

static void menu_renderer_sync(App *a, GtkWidget *popover) {
  if (!a || !popover)
    return;
  if (a->window)
    capture_actual_renderer(a, a->window);
  GtkWidget *dd = g_object_get_data(G_OBJECT(popover), "renderer-dropdown");
  GtkWidget *info = g_object_get_data(G_OBJECT(popover), "renderer-info");
  GtkWidget *restart = g_object_get_data(G_OBJECT(popover), "renderer-restart");
  if (dd) {
    g_object_set_data(G_OBJECT(dd), "ld-syncing", GINT_TO_POINTER(1));
    guint target = (guint)CLAMP(a->renderer_pref, UI_RENDERER_AUTO,
                                UI_RENDERER_CAIRO);
    if (gtk_drop_down_get_selected(GTK_DROP_DOWN(dd)) != target)
      gtk_drop_down_set_selected(GTK_DROP_DOWN(dd), target);
    g_object_set_data(G_OBJECT(dd), "ld-syncing", NULL);
  }
  if (info) {
    const char *actual =
        (a->actual_renderer && *a->actual_renderer) ? a->actual_renderer
                                                    : "pending";
    const char *saved_key = ui_renderer_key(a->renderer_pref);
    const char *override_val =
        a->renderer_source == UI_RENDERER_SRC_CLI
            ? (g_cli_renderer[0] ? g_cli_renderer : "auto")
        : a->renderer_source == UI_RENDERER_SRC_ENV
            ? (g_getenv("GSK_RENDERER") ? g_getenv("GSK_RENDERER") : "")
            : NULL;
    char *msg = NULL;
    if (override_val)
      msg = g_strdup_printf("Active: %s\nOverride: %s (%s)\nSaved preference: %s",
                            actual, renderer_source_desc(a->renderer_source),
                            override_val, saved_key);
    else
      msg = g_strdup_printf("Active: %s (%s)\nSaved preference: %s", actual,
                            renderer_source_desc(a->renderer_source),
                            saved_key);
    gtk_label_set_text(GTK_LABEL(info), msg);
    g_free(msg);
  }
  if (restart)
    gtk_widget_set_visible(restart, a->renderer_restart_required);
}

static void on_renderer_pref_selected(GObject *obj, GParamSpec *pspec,
                                      gpointer data) {
  (void)pspec;
  App *a = data;
  if (!a || g_object_get_data(obj, "ld-syncing"))
    return;
  int sel = (int)gtk_drop_down_get_selected(GTK_DROP_DOWN(obj));
  sel = CLAMP(sel, UI_RENDERER_AUTO, UI_RENDERER_CAIRO);
  if (sel == a->renderer_pref)
    return;
  a->renderer_pref = sel;
  gboolean overridden = (a->renderer_source == UI_RENDERER_SRC_CLI ||
                         a->renderer_source == UI_RENDERER_SRC_ENV);
  a->renderer_restart_required =
      overridden || (a->renderer_pref != a->launch_renderer_pref);
  save_settings(a);
  if (a->popover)
    menu_renderer_sync(a, a->popover);
}

static void menu_recent_refresh(GtkWidget *popover, gpointer data) {
  App *a = data;
  menu_renderer_sync(a, popover);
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
    box_add(box, item, FALSE);
  }
  GtkWidget *hist = button(a, "Shared history…", "history", NULL);
  box_add(box, hist, FALSE);
  box_add(box, gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE);
  box_add(box, label_new("Appearance", "muted"), FALSE);
  GtkWidget *trow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  gtk_box_set_homogeneous(GTK_BOX(trow), TRUE);
  gtk_widget_add_css_class(trow, "quiet-seg");
  GtkWidget *dark_btn = gtk_button_new_with_label("Dark");
  GtkWidget *light_btn = gtk_button_new_with_label("Light");
  g_object_set_data_full(G_OBJECT(dark_btn), "ld-acc-name",
                         g_strdup("Dark theme"), g_free);
  g_object_set_data_full(G_OBJECT(light_btn), "ld-acc-name",
                         g_strdup("Light theme"), g_free);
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
  GtkWidget *rend_exp = gtk_expander_new("Advanced Rendering");
  gtk_widget_set_name(rend_exp, "advanced-rendering-expander");
  GtkWidget *rend_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  gtk_widget_set_margin_top(rend_box, 4);
  gtk_widget_set_margin_start(rend_box, 4);
  static const char *const rend_labels[] = {
      "Automatic", "Vulkan", "OpenGL", "Software (Cairo)", NULL};
  GtkWidget *rend_dd = gtk_drop_down_new_from_strings(rend_labels);
  gtk_widget_set_name(rend_dd, "renderer-preference");
  gtk_accessible_update_property(GTK_ACCESSIBLE(rend_dd),
                                 GTK_ACCESSIBLE_PROPERTY_LABEL,
                                 "Rendering backend preference", -1);
  gtk_drop_down_set_selected(
      GTK_DROP_DOWN(rend_dd),
      (guint)CLAMP(a->renderer_pref, UI_RENDERER_AUTO, UI_RENDERER_CAIRO));
  g_signal_connect(rend_dd, "notify::selected",
                   G_CALLBACK(on_renderer_pref_selected), a);
  GtkWidget *rend_info = label_new("", "muted");
  gtk_label_set_wrap(GTK_LABEL(rend_info), TRUE);
  gtk_widget_set_name(rend_info, "renderer-active-info");
  GtkWidget *rend_restart =
      label_new("Restart SideSketch to apply renderer change.", "muted");
  gtk_label_set_wrap(GTK_LABEL(rend_restart), TRUE);
  gtk_widget_set_name(rend_restart, "renderer-restart-banner");
  gtk_widget_set_visible(rend_restart, a->renderer_restart_required);
  box_add(rend_box, rend_dd, FALSE);
  box_add(rend_box, rend_info, FALSE);
  box_add(rend_box, rend_restart, FALSE);
  gtk_expander_set_child(GTK_EXPANDER(rend_exp), rend_box);
  box_add(box, rend_exp, FALSE);
  g_object_set_data(G_OBJECT(p), "renderer-dropdown", rend_dd);
  g_object_set_data(G_OBJECT(p), "renderer-info", rend_info);
  g_object_set_data(G_OBJECT(p), "renderer-restart", rend_restart);
  g_object_set_data(G_OBJECT(p), "start-pref", start_chk);
  g_object_set_data(G_OBJECT(p), "theme-dark", dark_btn);
  g_object_set_data(G_OBJECT(p), "theme-light", light_btn);
  menu_renderer_sync(a, p);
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
  ui_shell_close_popovers(a);
  ui_inspector_cancel_pending(a, NULL);
  text_edit_cancel(a);
  if (a->dragging)
    end_gesture(a);
  if (!app_save(a) && a->window && !g_test_initialized()) {
    if (g_object_get_data(G_OBJECT(a->window), "ld-close-prompt"))
      return TRUE;
    g_object_set_data(G_OBJECT(a->window), "ld-close-prompt",
                      GINT_TO_POINTER(1));
    const char *buttons[] = {"Cancel", "Discard & close", NULL};
    ui_async_alert(
        a, 0, "Saving failed. Close anyway and discard unsaved changes?", NULL,
        buttons, 0, 0, on_close_dialog_done, NULL, NULL);
    return TRUE;
  }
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

gboolean ui_input_pointer_press(App *a, const UiPointerEvent *ev) {
  if (!a || !a->doc || !ev)
    return FALSE;
  a->last_activity = g_get_monotonic_time();
  a->mouse_x = ev->x;
  a->mouse_y = ev->y;
  if (prototype_press(a, ev))
    return TRUE;
  if (a->playing)
    return FALSE;
  if (a->area)
    gtk_widget_grab_focus(a->area);
  if (ev->button == 2 || (ev->button == 1 && a->space)) {
    a->panning = TRUE;
    a->start_x = ev->x;
    a->start_y = ev->y;
    a->drag_pan_x = a->pan_x;
    a->drag_pan_y = a->pan_y;
    return TRUE;
  }
  if (ev->button != 1)
    return FALSE;
  double wx = (ev->x - a->pan_x) / a->zoom, wy = (ev->y - a->pan_y) / a->zoom;
  double x = snap(a, wx), y = snap(a, wy);
  Shape *s = hit(a, wx, wy);
  if (ev->n_press == 2 && s && !strcmp(a->tool, "select")) {
    end_gesture(a);
    text_edit(a, s, x, y);
    return TRUE;
  }
  if (!strcmp(a->tool, "text")) {
    text_edit(a,
              s && strcmp(s->type, "line") && strcmp(s->type, "arrow") &&
                      strcmp(s->type, "pen")
                  ? s
                  : NULL,
              x, y);
    return TRUE;
  }
  a->start_x = x;
  a->start_y = y;
  a->dragging = TRUE;
  if (!strcmp(a->tool, "select")) {
    a->resize_handle = -1;
    Shape *single = selected_one(a);
    if (single && strcmp(single->type, "line") &&
        strcmp(single->type, "arrow") && strcmp(single->type, "pen")) {
      for (int k = 0; k < 4; k++) {
        if (hypot(x - (single->x + ((k & 1) ? single->w : 0)),
                  y - (single->y + ((k & 2) ? single->h : 0))) < 9 / a->zoom)
          a->resize_handle = k;
      }
    }
    if (a->resize_handle >= 0) {
      a->drag_kind = 3;
    } else if (s) {
      if (!(ev->state & GDK_SHIFT_MASK) &&
          !g_hash_table_contains(a->selection, s->id))
        g_hash_table_remove_all(a->selection);
      select_group(a, s);
      a->drag_kind = 1;
    } else {
      if (!(ev->state & GDK_SHIFT_MASK))
        g_hash_table_remove_all(a->selection);
      a->drag_kind = 2;
      a->preview = shape_new("rectangle", x, y, 1, 1);
      a->preview->dashed = TRUE;
    }
    if (a->drag_kind == 1 || a->drag_kind == 3) {
      a->drag_shapes =
          g_ptr_array_new_with_free_func((GDestroyNotify)shape_free);
      GHashTableIter it;
      gpointer id;
      g_hash_table_iter_init(&it, a->selection);
      while (g_hash_table_iter_next(&it, &id, NULL)) {
        Shape *k = doc_find(a->doc, id);
        if (k) {
          g_ptr_array_add(a->drag_shapes, shape_clone(k));
          g_hash_table_add(a->locked, g_strdup(id));
        }
      }
      frame_drag_expand(a);
    }
  } else if (!strcmp(a->tool, "erase")) {
    a->drag_kind = 4;
    g_hash_table_remove_all(a->selection);
    if (s) {
      selection_add(a, s->id);
      g_hash_table_add(a->locked, g_strdup(s->id));
    }
  } else {
    g_hash_table_remove_all(a->selection);
    a->drag_kind = 0;
    a->preview = shape_new(a->tool, x, y, 1, 1);
    shape_string_set(&a->preview->stroke, a->stroke);
    shape_string_set(&a->preview->fill, a->fill);
    a->preview->width = a->line_width;
    a->preview->dashed = a->dashed;
    if (!strcmp(a->tool, "line") || !strcmp(a->tool, "arrow")) {
      if (s && strcmp(s->type, "line") && strcmp(s->type, "arrow") &&
          strcmp(s->type, "pen")) {
        shape_string_set(&a->preview->from, s->id);
        g_hash_table_add(a->locked, g_strdup(s->id));
      }
    }
    if (!strcmp(a->tool, "pen")) {
      Point p = {x, y};
      g_array_append_val(a->preview->points, p);
    }
  }
  app_refresh(a);
  preview_schedule(a);
  return TRUE;
}

void ui_input_pointer_motion(App *a, const UiPointerEvent *ev) {
  if (!a || !a->doc || !ev)
    return;
  a->last_activity = g_get_monotonic_time();
  a->mouse_x = ev->x;
  a->mouse_y = ev->y;
  if (prototype_motion(a, ev))
    return;
  if (a->playing)
    return;
  if (a->panning) {
    double px = a->drag_pan_x + ev->x - a->start_x,
           py = a->drag_pan_y + ev->y - a->start_y;
    if (px == a->pan_x && py == a->pan_y)
      return;
    a->pan_x = px;
    a->pan_y = py;
    app_navigation_changed(a);
    if (a->area)
      gtk_widget_queue_draw(a->area);
    return;
  }
  if (!a->dragging)
    return;
  double x = snap(a, (ev->x - a->pan_x) / a->zoom),
         y = snap(a, (ev->y - a->pan_y) / a->zoom), dx = x - a->start_x,
         dy = y - a->start_y;
  if (a->drag_kind == 1 || a->drag_kind == 3) {
    for (guint i = 0; i < a->drag_shapes->len; i++) {
      Shape *s = g_ptr_array_index(a->drag_shapes, i),
            *original = doc_find(a->doc, s->id);
      if (!original)
        continue;
      if (a->drag_kind == 3) {
        double left = original->x, top = original->y,
               right = left + original->w, bottom = top + original->h;
        if (a->resize_handle & 1)
          right = MAX(left + 8, x);
        else
          left = MIN(right - 8, x);
        if (a->resize_handle & 2)
          bottom = MAX(top + 8, y);
        else
          top = MIN(bottom - 8, y);
        s->x = left;
        s->y = top;
        s->w = right - left;
        s->h = bottom - top;
        if (ev->state & GDK_SHIFT_MASK)
          s->h = s->w;
      } else {
        s->x = original->x + dx;
        s->y = original->y + dy;
        g_array_set_size(s->points, 0);
        for (guint k = 0; k < original->points->len; k++) {
          Point p = g_array_index(original->points, Point, k);
          p.x += dx;
          p.y += dy;
          g_array_append_val(s->points, p);
        }
      }
    }
  } else if (a->drag_kind == 4) {
    Shape *s = hit(a, x, y);
    if (s) {
      selection_add(a, s->id);
      g_hash_table_add(a->locked, g_strdup(s->id));
    }
  } else if (a->preview) {
    Shape *s = a->preview;
    if (!strcmp(s->type, "pen")) {
      if (s->points->len < 10000) {
        Point last = g_array_index(s->points, Point, s->points->len - 1);
        if (hypot(last.x - x, last.y - y) > 1.5 / a->zoom) {
          Point p = {x, y};
          g_array_append_val(s->points, p);
          s->x = MIN(s->x, x);
          s->y = MIN(s->y, y);
          s->w = MAX(s->w, x - s->x);
          s->h = MAX(s->h, y - s->y);
        }
      }
    } else if (!strcmp(s->type, "line") || !strcmp(s->type, "arrow")) {
      if (ev->state & GDK_SHIFT_MASK) {
        if (fabs(dx) > fabs(dy))
          y = a->start_y;
        else
          x = a->start_x;
      }
      s->w = x - s->x;
      s->h = y - s->y;
      Shape *end = hit(a, x, y);
      shape_string_set(&s->to, end && strcmp(end->id, s->from) &&
                                       strcmp(end->type, "line") &&
                                       strcmp(end->type, "arrow") &&
                                       strcmp(end->type, "pen")
                                   ? end->id
                                   : "");
      if (*s->to)
        g_hash_table_add(a->locked, g_strdup(s->to));
    } else {
      if (ev->state & GDK_SHIFT_MASK) {
        double size = MAX(fabs(dx), fabs(dy));
        dx = copysign(size, dx);
        dy = copysign(size, dy);
      }
      s->x = MIN(a->start_x, a->start_x + dx);
      s->y = MIN(a->start_y, a->start_y + dy);
      s->w = MAX(1, fabs(dx));
      s->h = MAX(1, fabs(dy));
    }
  }
  preview_schedule(a);
}

void ui_input_pointer_release(App *a, const UiPointerEvent *ev) {
  if (!a || !a->doc || !ev)
    return;
  a->last_activity = g_get_monotonic_time();
  if (prototype_release(a, ev))
    return;
  if (a->playing)
    return;
  if (a->panning) {
    app_navigation_finish_pan(a);
    return;
  }
  if (!a->dragging)
    return;
  JsonArray *cmds = commands_new();
  if (a->drag_kind == 1 || a->drag_kind == 3) {
    for (guint i = 0; i < a->drag_shapes->len; i++)
      commands_add(cmds, command_update(g_ptr_array_index(a->drag_shapes, i)));
    frame_drop(a, cmds);
  } else if (a->drag_kind == 2) {
    Shape *box = a->preview;
    for (guint i = 0; i < a->doc->shapes->len; i++) {
      Shape *s = g_ptr_array_index(a->doc->shapes, i);
      if (s->x >= box->x && s->y >= box->y &&
          s->x + s->w <= box->x + box->w && s->y + s->h <= box->y + box->h)
        select_group(a, s);
    }
  } else if (a->drag_kind == 4) {
    GHashTableIter it;
    gpointer id;
    g_hash_table_iter_init(&it, a->selection);
    while (g_hash_table_iter_next(&it, &id, NULL)) {
      JsonNode *n = json_object_node();
      JsonObject *o = json_node_get_object(n);
      json_object_set_string_member(o, "op", "delete");
      json_object_set_string_member(o, "id", id);
      commands_add(cmds, n);
    }
  } else if (a->preview) {
    Shape *s = a->preview;
    gboolean pen = !strcmp(s->type, "pen");
    if ((pen && s->points->len > 1) || (!pen && hypot(s->w, s->h) > 4)) {
      frame_drop(a, cmds);
      commands_add(cmds, command_create(s));
      selection_add(a, s->id);
    }
  }
  if (json_array_get_length(cmds))
    commit(a, cmds);
  else
    json_array_unref(cmds);
  end_gesture(a);
}

gboolean ui_input_scroll(App *a, const UiScrollEvent *ev) {
  if (!a || !a->doc || !ev)
    return FALSE;
  a->last_activity = g_get_monotonic_time();
  if (prototype_scroll(a, ev))
    return TRUE;
  if (a->playing)
    return FALSE;
  if (ev->state & GDK_CONTROL_MASK) {
    double step = ev->is_surface ? ev->dy / 24.0 : ev->dy;
    zoom_at(a, a->zoom * pow(1.15, -step), a->mouse_x, a->mouse_y);
  } else if (!a->dragging) {
    double scale = ev->is_surface ? 1.0 : 40.0;
    double px = a->pan_x, py = a->pan_y;
    if (ev->state & GDK_SHIFT_MASK) {
      a->pan_x -= ev->dy * scale;
    } else {
      a->pan_x -= ev->dx * scale;
      a->pan_y -= ev->dy * scale;
    }
    if (px == a->pan_x && py == a->pan_y)
      return TRUE;
    app_navigation_changed(a);
    if (a->area)
      gtk_widget_queue_draw(a->area);
  }
  return TRUE;
}

void ui_input_pinch_begin(App *a) {
  if (a)
    a->pinch_zoom = a->zoom;
}

void ui_input_pinch_scale(App *a, double scale) {
  if (!a || a->playing || a->dragging || a->pinch_zoom <= 0 || scale <= 0)
    return;
  zoom_at(a, a->pinch_zoom * scale, a->mouse_x, a->mouse_y);
}

gboolean ui_input_key_press(App *a, const UiKeyEvent *ev) {
  if (!a || !a->doc || !ev)
    return FALSE;
  if (prototype_key(a, ev))
    return TRUE;
  if (a->playing)
    return FALSE;
  guint mods = ev->state & gtk_accelerator_get_default_mod_mask();
  gboolean ctrl = (mods & GDK_CONTROL_MASK) != 0;
  gboolean shift = (mods & GDK_SHIFT_MASK) != 0;
  guint key = gdk_keyval_to_lower(ev->keyval);
  GtkWidget *focus = a->window ? gtk_window_get_focus(GTK_WINDOW(a->window))
                               : NULL;

  if (ui_start_is_visible(a)) {
    if (ctrl && key == GDK_KEY_n) {
      action(a, "new");
      return TRUE;
    }
    if (ctrl && key == GDK_KEY_o) {
      action(a, "open");
      return TRUE;
    }
    if (ctrl && key == GDK_KEY_q) {
      action(a, "quit");
      return TRUE;
    }
    if (!focus_is_editable(focus)) {
      GtkWidget *search = ui_start_search_entry(a);
      if (ev->keyval == GDK_KEY_Escape && search &&
          *gtk_editable_get_text(GTK_EDITABLE(search))) {
        gtk_editable_set_text(GTK_EDITABLE(search), "");
        return TRUE;
      }
    }
    return FALSE;
  }

  a->last_activity = g_get_monotonic_time();
  if (focus && gtk_widget_get_ancestor(focus, GTK_TYPE_POPOVER) != NULL)
    return FALSE;

  if (ctrl && key == GDK_KEY_f) {
    ui_shell_set_objects(a, TRUE, TRUE, TRUE);
    return TRUE;
  }
  if (focus_is_editable(focus)) {
    if (ui_inspector_owns_widget(a, focus)) {
      if (ctrl && key == GDK_KEY_s) {
        if (!ui_inspector_commit_focused(a))
          return TRUE;
        action(a, shift ? "saveas" : "save");
        return TRUE;
      }
      if (ev->keyval == GDK_KEY_Escape && !ctrl && !shift &&
          !(mods & GDK_ALT_MASK)) {
        ui_inspector_revert_focused(a);
        return TRUE;
      }
      return FALSE;
    }
    if (ev->keyval == GDK_KEY_Escape && navigator_visible(a)) {
      ui_shell_set_objects(a, FALSE, TRUE, FALSE);
      return TRUE;
    }
    return FALSE;
  }

  if (ev->keyval == GDK_KEY_F2 &&
      !(mods & (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK))) {
    if (!a->dragging)
      ui_shell_toggle_objects(a, TRUE, FALSE);
    return TRUE;
  }
  if (ev->keyval == GDK_KEY_F3 &&
      !(mods & (GDK_CONTROL_MASK | GDK_ALT_MASK | GDK_SUPER_MASK))) {
    if (!a->dragging)
      ui_shell_toggle_properties(a, TRUE);
    return TRUE;
  }
  if (ev->keyval == GDK_KEY_Tab && mods == 0 && !a->dragging &&
      !a->prototype_editing && a->area &&
      (focus == NULL || focus == a->area ||
       (ui_shell_interface_hidden(a) && focus == ui_shell_restore_button(a)))) {
    if (!a->popover || !gtk_widget_get_visible(a->popover)) {
      ui_shell_set_interface_hidden(a, !ui_shell_interface_hidden(a));
      gtk_widget_grab_focus(a->area);
      return TRUE;
    }
  }
  if (ctrl && key == GDK_KEY_backslash &&
      (focus == NULL || focus == a->area || focus == a->toolbar_toggle ||
       (a->toolbar && gtk_widget_is_ancestor(focus, a->toolbar)))) {
    toggle_toolbar(a);
    return TRUE;
  }

  gboolean in_button =
      focus && gtk_widget_get_ancestor(focus, GTK_TYPE_BUTTON) != NULL &&
      focus != a->area;

  if (ev->keyval == GDK_KEY_space && !in_button) {
    a->space = TRUE;
    return TRUE;
  }
  if (ev->keyval == GDK_KEY_Escape) {
    if (a->dragging)
      end_gesture(a);
    else if (ui_shell_interface_hidden(a)) {
      ui_shell_set_interface_hidden(a, FALSE);
      if (a->area)
        gtk_widget_grab_focus(a->area);
    } else {
      g_hash_table_remove_all(a->selection);
      app_refresh(a);
    }
    return TRUE;
  }
  if (a->dragging) {
    if (ctrl && shift && key == GDK_KEY_c) {
      action(a, "copy-svg");
      return TRUE;
    }
    if (key == GDK_KEY_f && a->preview) {
      a->preview->elbow = !a->preview->elbow;
      preview_schedule(a);
      return TRUE;
    }
    return FALSE;
  }
  if (ctrl) {
    switch (key) {
    case GDK_KEY_z:
      action(a, shift ? "redo" : "undo");
      return TRUE;
    case GDK_KEY_y:
      action(a, "redo");
      return TRUE;
    case GDK_KEY_s:
      action(a, shift ? "saveas" : "save");
      return TRUE;
    case GDK_KEY_n:
      action(a, "new");
      return TRUE;
    case GDK_KEY_o:
      action(a, "open");
      return TRUE;
    case GDK_KEY_e:
      action(a, "export");
      return TRUE;
    case GDK_KEY_c:
      action(a, shift ? "copy-svg" : "copy");
      return TRUE;
    case GDK_KEY_x:
      action(a, "cut");
      return TRUE;
    case GDK_KEY_v:
      action(a, "paste");
      return TRUE;
    case GDK_KEY_a:
      g_hash_table_remove_all(a->selection);
      for (guint i = 0; i < a->doc->shapes->len; i++)
        selection_add(a,
                      ((Shape *)g_ptr_array_index(a->doc->shapes, i))->id);
      app_refresh(a);
      return TRUE;
    case GDK_KEY_d:
      duplicate_selection(a);
      return TRUE;
    case GDK_KEY_g:
      group_selection(a, shift);
      return TRUE;
    case GDK_KEY_q:
      action(a, "quit");
      return TRUE;
    default:
      break;
    }
    return FALSE;
  }
  if (ev->keyval == GDK_KEY_question && !in_button) {
    action(a, "help");
    return TRUE;
  }
  if (ev->keyval == GDK_KEY_Delete || ev->keyval == GDK_KEY_BackSpace) {
    delete_selection(a);
    return TRUE;
  }
  if (ev->keyval == GDK_KEY_plus || ev->keyval == GDK_KEY_equal ||
      ev->keyval == GDK_KEY_KP_Add) {
    action(a, "in");
    return TRUE;
  }
  if (ev->keyval == GDK_KEY_minus || ev->keyval == GDK_KEY_KP_Subtract) {
    action(a, "out");
    return TRUE;
  }
  if (ev->keyval == GDK_KEY_0 || ev->keyval == GDK_KEY_KP_0) {
    action(a, "reset");
    return TRUE;
  }
  if (ev->keyval == GDK_KEY_1 || ev->keyval == GDK_KEY_KP_1) {
    action(a, "fit");
    return TRUE;
  }
  if (ev->keyval == GDK_KEY_Left || ev->keyval == GDK_KEY_Right ||
      ev->keyval == GDK_KEY_Up || ev->keyval == GDK_KEY_Down) {
    if (!g_hash_table_size(a->selection))
      return TRUE;
    double dx = (ev->keyval == GDK_KEY_Right ? 1
                 : ev->keyval == GDK_KEY_Left ? -1
                                              : 0) *
                (shift ? 10 : 1),
           dy = (ev->keyval == GDK_KEY_Down ? 1
                 : ev->keyval == GDK_KEY_Up ? -1
                                            : 0) *
                (shift ? 10 : 1);
    JsonArray *cmds = commands_new();
    GHashTableIter it;
    gpointer id;
    g_hash_table_iter_init(&it, a->selection);
    while (g_hash_table_iter_next(&it, &id, NULL)) {
      JsonNode *n = json_object_node();
      JsonObject *o = json_node_get_object(n);
      json_object_set_string_member(o, "op", "move");
      json_object_set_string_member(o, "id", id);
      json_object_set_double_member(o, "dx", dx);
      json_object_set_double_member(o, "dy", dy);
      commands_add(cmds, n);
    }
    commit(a, cmds);
    return TRUE;
  }
  const char *tool = key == GDK_KEY_v   ? "select"
                     : key == GDK_KEY_r ? "rectangle"
                     : key == GDK_KEY_c ? "ellipse"
                     : key == GDK_KEY_a ? "arrow"
                     : key == GDK_KEY_l ? "line"
                     : key == GDK_KEY_p ? "pen"
                     : key == GDK_KEY_t ? "text"
                     : key == GDK_KEY_e ? "erase"
                                        : NULL;
  if (tool) {
    set_tool(a, tool);
    return TRUE;
  }
  if ((ev->keyval == GDK_KEY_Return || ev->keyval == GDK_KEY_KP_Enter) &&
      !in_button) {
    Shape *s = selected_one(a);
    if (s)
      text_edit(a, s, s->x, s->y);
    return TRUE;
  }
  return FALSE;
}

gboolean ui_input_key_release(App *a, const UiKeyEvent *ev) {
  if (!a || !ev)
    return FALSE;
  if (ev->keyval == GDK_KEY_space) {
    a->space = FALSE;
    app_navigation_finish_pan(a);
  }
  return FALSE;
}

void ui_input_focus_leave(App *a) {
  if (!a)
    return;
  a->space = FALSE;
  app_navigation_finish_pan(a);
  if (a->dragging)
    end_gesture(a);
}

static void on_gesture_pressed(GtkGestureClick *gesture, int n_press, double x,
                               double y, gpointer data) {
  App *a = data;
  UiPointerEvent ev = {
      .x = x,
      .y = y,
      .button = gtk_gesture_single_get_current_button(
          GTK_GESTURE_SINGLE(gesture)),
      .state = gtk_event_controller_get_current_event_state(
          GTK_EVENT_CONTROLLER(gesture)),
      .n_press = n_press,
  };
  if (ui_input_pointer_press(a, &ev))
    gtk_gesture_set_state(GTK_GESTURE(gesture), GTK_EVENT_SEQUENCE_CLAIMED);
}

static void on_gesture_released(GtkGestureClick *gesture, int n_press, double x,
                                double y, gpointer data) {
  App *a = data;
  UiPointerEvent ev = {
      .x = x,
      .y = y,
      .button = gtk_gesture_single_get_current_button(
          GTK_GESTURE_SINGLE(gesture)),
      .state = gtk_event_controller_get_current_event_state(
          GTK_EVENT_CONTROLLER(gesture)),
      .n_press = n_press,
  };
  ui_input_pointer_release(a, &ev);
}

static void on_gesture_cancel(GtkGesture *gesture, GdkEventSequence *seq,
                              gpointer data) {
  (void)gesture;
  (void)seq;
  ui_input_focus_leave(data);
}

static void on_pointer_enter(GtkEventControllerMotion *ctrl, double x, double y,
                             gpointer data) {
  (void)ctrl;
  App *a = data;
  if (a) {
    a->mouse_x = x;
    a->mouse_y = y;
  }
}

static void on_pointer_motion(GtkEventControllerMotion *ctrl, double x,
                              double y, gpointer data) {
  UiPointerEvent ev = {
      .x = x,
      .y = y,
      .button = 0,
      .state = gtk_event_controller_get_current_event_state(
          GTK_EVENT_CONTROLLER(ctrl)),
      .n_press = 0,
  };
  ui_input_pointer_motion(data, &ev);
}

static gboolean on_scroll(GtkEventControllerScroll *ctrl, double dx, double dy,
                          gpointer data) {
  UiScrollEvent ev = {
      .dx = dx,
      .dy = dy,
      .state = gtk_event_controller_get_current_event_state(
          GTK_EVENT_CONTROLLER(ctrl)),
      .is_surface =
          gtk_event_controller_scroll_get_unit(ctrl) == GDK_SCROLL_UNIT_SURFACE,
  };
  return ui_input_scroll(data, &ev);
}

static void on_pinch_begin(GtkGesture *gesture, GdkEventSequence *seq,
                           gpointer data) {
  (void)seq;
  App *a = data;
  double cx = 0, cy = 0;
  if (gtk_gesture_get_bounding_box_center(gesture, &cx, &cy)) {
    a->mouse_x = cx;
    a->mouse_y = cy;
  }
  ui_input_pinch_begin(a);
}

static void on_pinch_scale_changed(GtkGestureZoom *gesture, double scale,
                                   gpointer data) {
  App *a = data;
  double cx = 0, cy = 0;
  if (gtk_gesture_get_bounding_box_center(GTK_GESTURE(gesture), &cx, &cy)) {
    a->mouse_x = cx;
    a->mouse_y = cy;
  }
  ui_input_pinch_scale(a, scale);
}

static gboolean on_key_pressed(GtkEventControllerKey *controller, guint keyval,
                               guint keycode, GdkModifierType state,
                               gpointer data) {
  (void)controller;
  UiKeyEvent ev = {
      .keyval = keyval,
      .keycode = keycode,
      .state = state,
      .is_release = FALSE,
  };
  return ui_input_key_press(data, &ev);
}

static void on_key_released(GtkEventControllerKey *controller, guint keyval,
                            guint keycode, GdkModifierType state,
                            gpointer data) {
  (void)controller;
  UiKeyEvent ev = {
      .keyval = keyval,
      .keycode = keycode,
      .state = state,
      .is_release = TRUE,
  };
  ui_input_key_release(data, &ev);
}

static void on_area_focus_leave(GtkEventControllerFocus *ctrl, gpointer data) {
  (void)ctrl;
  ui_input_focus_leave(data);
}

static void on_window_active_notify(GObject *obj, GParamSpec *pspec,
                                    gpointer data) {
  (void)pspec;
  if (!gtk_window_is_active(GTK_WINDOW(obj)))
    ui_input_focus_leave(data);
}

static void on_area_scale_notify(GObject *obj, GParamSpec *pspec,
                                 gpointer data) {
  (void)obj;
  (void)pspec;
  App *a = data;
  if (a && a->area)
    gtk_widget_queue_draw(a->area);
}

static void on_settings_dpi_notify(GObject *obj, GParamSpec *pspec,
                                   gpointer data) {
  (void)obj;
  (void)pspec;
  GtkWidget *win = GTK_WIDGET(data);
  App *a = win ? g_object_get_data(G_OBJECT(win), "ld-app") : NULL;
  if (a && a->area)
    gtk_widget_queue_draw(a->area);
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
  if (!a || !a->toolbar || width <= 0)
    return;
  int available = width - 128;
  int mode = width < 650      ? 3
             : available < 820  ? 2
             : available < 1080 ? 1
                                : 0;
  if (a->compact == mode)
    return;
  a->compact = mode;
  if (mode)
    gtk_widget_add_css_class(a->toolbar, "compact");
  else
    gtk_widget_remove_css_class(a->toolbar, "compact");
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
  capture_actual_renderer(a, w);
  if (a->popover)
    menu_renderer_sync(a, a->popover);
  GtkNative *native = GTK_NATIVE(w);
  GdkSurface *surface = native ? gtk_native_get_surface(native) : NULL;
  if (surface) {
    g_signal_connect_object(surface, "notify::width",
                            G_CALLBACK(on_surface_size_changed), a->window, 0);
    g_signal_connect_object(surface, "notify::height",
                            G_CALLBACK(on_surface_size_changed), a->window, 0);
  }
}

static void on_window_map(GtkWidget *w, gpointer data) {
  App *a = data;
  capture_actual_renderer(a, w);
  if (a->popover)
    menu_renderer_sync(a, a->popover);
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
                               GPtrArray *pref_removed, char **last_path) {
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
    if (last_path && !*last_path) {
      const char *lp = jstr(o, "last", "");
      if (lp && *lp) {
        if (g_file_test(lp, G_FILE_TEST_EXISTS) || doc_has_backup(lp))
          *last_path = g_strdup(lp);
      }
    }
  }
  if (n)
    json_node_free(n);
  g_free(settings);
}

static void apply_startup_renderer(App *a) {
  a->launch_renderer_pref = a->renderer_pref;
  a->renderer_restart_required = FALSE;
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
      const char *code =
          !locked ? (strstr(error->message, "already open") ? "LOCKED"
                                                            : "FILE_ACCESS")
                  : g_error_matches(error, LD_DOC_ERROR,
                                    LD_DOC_ERROR_UNSUPPORTED_VERSION)
                        ? "UNSUPPORTED_VERSION"
                        : "LOAD_FAILED";
      char *message =
          g_str_has_prefix(error->message, "UNSUPPORTED_VERSION:")
              ? g_strdup(error->message)
              : g_strdup_printf("%s: %s", code, error->message);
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
  char *last_path = NULL;
  gboolean pref_objects = FALSE, pref_properties = FALSE, pref_show_start = TRUE;
  char *pref_last_side = g_strdup("objects");
  char *pref_theme = g_strdup("dark");
  GPtrArray *pref_recents = g_ptr_array_new_with_free_func(g_free);
  GPtrArray *pref_removed = g_ptr_array_new_with_free_func(g_free);
  load_settings_file(&a, &pref_objects, &pref_properties, &pref_show_start,
                     &pref_last_side, &pref_theme, pref_recents, pref_removed,
                     &last_path);
  if (!strict && !initial && !new_name)
    initial = last_path;
  else
    g_free(last_path);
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
    if (!doc_load(a.doc, initial, &startup_error) &&
        !g_error_matches(startup_error, LD_DOC_ERROR,
                         LD_DOC_ERROR_UNSUPPORTED_VERSION) &&
        doc_has_backup(initial)) {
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
  } else if (!strict && initial) {
    if (doc_has_backup(initial)) {
      GError *e = NULL;
      gboolean saved = FALSE;
      Doc *rec = doc_recover(initial, &saved, &e);
      if (rec) {
        doc_free(a.doc);
        a.doc = rec;
        a.doc->generation = a.next_generation;
        a.save_failed = !saved;
        startup_error = e;
        e = NULL;
      }
      g_clear_error(&e);
    } else if (doc_lock(a.doc, initial, &startup_error)) {
      a.doc->dirty = TRUE;
      doc_save(a.doc, &startup_error);
    }
  }
  if (!a.doc->path) {
    char *p = data_path();
    GError *e = NULL;
    if (doc_lock(a.doc, p, &e)) {
      a.doc->dirty = TRUE;
      if (doc_save(a.doc, &e))
        doc_mark_owned_draft(a.doc, &e);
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
  ui_life_ensure(&a);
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
  app_navigation_init(&a);
  gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(a.area), draw_scene, &a,
                                 NULL);
  g_signal_connect(a.area, "resize", G_CALLBACK(on_area_resize), &a);
  g_signal_connect(a.area, "notify::scale-factor",
                   G_CALLBACK(on_area_scale_notify), &a);
  if (gtk_settings)
    g_signal_connect_object(gtk_settings, "notify::gtk-xft-dpi",
                            G_CALLBACK(on_settings_dpi_notify), a.window, 0);
  g_signal_connect_after(a.window, "realize", G_CALLBACK(on_window_realize), &a);
  g_signal_connect_after(a.window, "map", G_CALLBACK(on_window_map), &a);
  g_signal_connect(a.window, "notify::default-width",
                   G_CALLBACK(on_window_size_notify), &a);
  g_signal_connect(a.window, "notify::default-height",
                   G_CALLBACK(on_window_size_notify), &a);
  g_signal_connect(a.window, "notify::is-active",
                   G_CALLBACK(on_window_active_notify), &a);
  g_signal_connect(a.window, "close-request", G_CALLBACK(on_close_request), &a);

  GtkGesture *click = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(click), 0);
  g_signal_connect(click, "pressed", G_CALLBACK(on_gesture_pressed), &a);
  g_signal_connect(click, "released", G_CALLBACK(on_gesture_released), &a);
  g_signal_connect(click, "cancel", G_CALLBACK(on_gesture_cancel), &a);
  gtk_widget_add_controller(a.area, GTK_EVENT_CONTROLLER(click));

  GtkEventController *motion = gtk_event_controller_motion_new();
  g_signal_connect(motion, "enter", G_CALLBACK(on_pointer_enter), &a);
  g_signal_connect(motion, "motion", G_CALLBACK(on_pointer_motion), &a);
  gtk_widget_add_controller(a.area, motion);

  GtkEventController *scroll =
      gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_BOTH_AXES);
  g_signal_connect(scroll, "scroll", G_CALLBACK(on_scroll), &a);
  gtk_widget_add_controller(a.area, scroll);

  GtkGesture *pinch = gtk_gesture_zoom_new();
  g_signal_connect(pinch, "begin", G_CALLBACK(on_pinch_begin), &a);
  g_signal_connect(pinch, "scale-changed",
                   G_CALLBACK(on_pinch_scale_changed), &a);
  gtk_widget_add_controller(a.area, GTK_EVENT_CONTROLLER(pinch));

  GtkEventController *focus_ctrl = gtk_event_controller_focus_new();
  g_signal_connect(focus_ctrl, "leave", G_CALLBACK(on_area_focus_leave), &a);
  gtk_widget_add_controller(a.area, focus_ctrl);

  GtkEventController *keys = gtk_event_controller_key_new();
  gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
  g_signal_connect(keys, "key-pressed", G_CALLBACK(on_key_pressed), &a);
  g_signal_connect(keys, "key-released", G_CALLBACK(on_key_released), &a);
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
  ui_ops_cancel_all(&a);
  if (a.window)
    g_object_set_data(G_OBJECT(a.window), "ld-app", NULL);
  prototype_free(&a);
  bridge_stop(a.bridge);
  scene_cache_free(a.scene);
  a.bridge = NULL;
  navigator_free(&a);
  ui_inspector_cancel_pending(&a, NULL);
  text_edit_cancel(&a);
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
