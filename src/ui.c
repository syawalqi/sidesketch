#include "ld.h"
#include <errno.h>
#include <glib-unix.h>
#include <glib/gstdio.h>
#include <stdio.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __GLIBC__
#include <malloc.h>
#endif

static const char *palette[] = {"#83baff", "#79e3bd", "#b5a4ff", "#f3c381",
                                "#edf2f8"};
static const char *css =
    "window,dialog{background:#191e26;color:#edf2f8;} "
    "headerbar{background:#202630;border:0;box-shadow:none;min-height:32px;}"
    "headerbar label{color:#edf2f8;} "
    ".toolbar,.appearance{background:#252c37;border:1px solid "
    "#3a4452;border-radius:12px;padding:8px;}"
    "button{color:#b0bdcd;background:#29323e;border:1px solid "
    "transparent;border-radius:7px;box-shadow:none;text-shadow:none;padding:"
    "7px 10px;min-height:20px;}"
    "button:hover{background:#364252;color:#edf2f8;} "
    "button:checked,.active{background:#344e69;border-color:#567a9f;color:#"
    "a1cdff;}"
    "button:disabled{color:#647083;} .tool{background:transparent;padding:5px "
    "6px;min-width:45px;} .tool label{font-size:11px;}"
    ".compact .tool{min-width:26px;padding:4px;} .compact button{padding:5px "
    "7px;}"
    ".appearance{padding:16px;} .appearance label{color:#a2afbf;} "
    ".heading{font-size:16px;font-weight:bold;color:#edf2f8;}"
    ".status{background:#202630;padding:5px 12px;border-top:1px solid "
    "#3a4452;} .status label{font-size:11px;color:#a2afbf;}"
    ".muted{color:#a2afbf;font-size:12px;} "
    ".primary{background:#79e3bd;color:#17362a;font-weight:bold;} "
    ".primary:hover{background:#a5f2d6;color:#17362a;}"
    "popover{background:#252c37;color:#edf2f8;border:1px solid "
    "#3a4452;box-shadow:none;} popover contents{background:#252c37;}"
    "entry,textview,textview "
    "text,spinbutton,combobox{background:#202630;color:#edf2f8;caret-color:#"
    "83baff;}"
    "separator{background:#3a4452;min-width:1px;min-height:1px;} "
    ".error{color:#ff9a9a;}";

static void error_dialog(App *a, const char *s) {
  if (g_test_initialized())
    g_error("UI error: %s", s);
  GtkWidget *d =
      gtk_message_dialog_new(GTK_WINDOW(a->window), GTK_DIALOG_MODAL,
                             GTK_MESSAGE_ERROR, GTK_BUTTONS_CLOSE, "%s", s);
  gtk_dialog_run(GTK_DIALOG(d));
  gtk_widget_destroy(d);
}
static void report_error(App *a, GError *e) {
  if (e) {
    error_dialog(a, e->message);
    g_error_free(e);
  }
}
static gboolean confirm(App *a, const char *s) {
  GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(a->window), GTK_DIALOG_MODAL,
                                        GTK_MESSAGE_QUESTION,
                                        GTK_BUTTONS_OK_CANCEL, "%s", s);
  gboolean yes = gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK;
  gtk_widget_destroy(d);
  return yes;
}
static GtkWidget *label_new(const char *s, const char *style) {
  GtkWidget *w = gtk_label_new(s);
  gtk_label_set_xalign(GTK_LABEL(w), 0);
  if (style)
    gtk_style_context_add_class(gtk_widget_get_style_context(w), style);
  return w;
}
static void box_add(GtkWidget *box, GtkWidget *child, gboolean expand) {
  gtk_box_pack_start(GTK_BOX(box), child, expand, expand, 0);
}
static void selection_add(App *a, const char *id) {
  g_hash_table_add(a->selection, g_strdup(id));
}
static Shape *selected_one(App *a) {
  if (g_hash_table_size(a->selection) != 1)
    return NULL;
  GHashTableIter it;
  gpointer id;
  g_hash_table_iter_init(&it, a->selection);
  g_hash_table_iter_next(&it, &id, NULL);
  return doc_find(a->doc, id);
}
static Shape *hit(App *a, double x, double y) {
  if (!a->scene)
    a->scene = scene_cache_new();
  scene_cache_set_interactive(a->scene, TRUE);
  if (a->doc->frame_count && a->zoom >= .03) {
    GPtrArray *frames = scene_cache_query(a->scene, a->doc, x - 1, y - 1,
                                         2, 26 / a->zoom);
    Shape *title = NULL;
    for (gint i = frames->len - 1; i >= 0; i--) {
      Shape *f = frames->pdata[i];
      if (shape_is_frame(f) && x >= f->x && x <= f->x + f->w &&
          y >= f->y - 24 / a->zoom && y < f->y) { title = f; break; }
    }
    g_ptr_array_unref(frames);
    if (title) return title;
  }
  double tolerance = 6 / a->zoom;
  GPtrArray *near =
      scene_cache_query(a->scene, a->doc, x - tolerance, y - tolerance,
                        2 * tolerance, 2 * tolerance);
  Shape *found = NULL;
  for (gint i = near->len - 1; i >= 0; i--) {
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
  selection_add(a, s->id);
  if (*s->parent) {
    GPtrArray *members = doc_group(a->doc, s->parent);
    for (guint i = 0; members && i < members->len; i++)
      selection_add(a, ((Shape *)g_ptr_array_index(members, i))->id);
  }
}
static void set_tool(App *a, const char *tool) {
  if (a->dragging)
    return;
  g_free(a->tool);
  a->tool = g_strdup(tool);
  app_refresh(a);
}
static void save_settings(App *a) {
  JsonNode *n = json_object_node();
  JsonObject *o = json_node_get_object(n);
  json_object_set_string_member(o, "last", a->doc->path ? a->doc->path : "");
  json_object_set_boolean_member(o, "grid", a->grid);
  json_object_set_boolean_member(o, "snap", a->snap);
  json_object_set_boolean_member(o, "toolbar_hidden", a->toolbar_hidden);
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
/* Keep normal window chrome on Cairo's existing path. Loading just a symbolic
 * SVG can otherwise start an image-decoder sandbox for the life of the app. */
typedef struct {
  App *app;
  int kind;
} ChromeIcon;
static gboolean chrome_draw(GtkWidget *w, cairo_t *cr, gpointer data) {
  ChromeIcon *icon = data;
  GdkRGBA color;
  gtk_style_context_get_color(gtk_widget_get_style_context(w),
                              gtk_widget_get_state_flags(w), &color);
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
    } else
      cairo_rectangle(cr, 4, 4, 8, 8);
  }
  cairo_stroke(cr);
  return FALSE;
}
static GtkWidget *chrome_icon(App *a, int kind) {
  GtkWidget *w = gtk_drawing_area_new();
  ChromeIcon *icon = g_new(ChromeIcon, 1);
  *icon = (ChromeIcon){a, kind};
  gtk_widget_set_size_request(w, 16, 16);
  g_object_set_data_full(G_OBJECT(w), "chrome-icon", icon, g_free);
  g_signal_connect(w, "draw", G_CALLBACK(chrome_draw), icon);
  return w;
}
static void chrome_clicked(GtkButton *button, gpointer data) {
  App *a = data;
  int kind =
      GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "chrome-kind"));
  if (kind == 2)
    gtk_window_close(GTK_WINDOW(a->window));
  else if (kind == 3)
    gtk_window_iconify(GTK_WINDOW(a->window));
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
    int count = g_strv_length(tokens);
    for (int i = 0; i < count; i++) {
      const char *name = tokens[side ? count - 1 - i : i];
      int kind = !strcmp(name, "close")      ? 2
                 : !strcmp(name, "minimize") ? 3
                 : !strcmp(name, "maximize") ? 4
                                             : 0;
      if (!kind)
        continue;
      GtkWidget *b = gtk_button_new();
      gtk_button_set_image(GTK_BUTTON(b), chrome_icon(a, kind));
      gtk_style_context_add_class(gtk_widget_get_style_context(b),
                                  "titlebutton");
      gtk_style_context_add_class(gtk_widget_get_style_context(b), name);
      const char *tip = kind == 2   ? "Close"
                        : kind == 3 ? "Minimize"
                                    : "Maximize or restore";
      gtk_widget_set_tooltip_text(b, tip);
      atk_object_set_name(gtk_widget_get_accessible(b), tip);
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
static void icon_round(cairo_t *cr, double x, double y, double w, double h,
                       double r) {
  cairo_new_sub_path(cr);
  cairo_arc(cr, x + w - r, y + r, r, -G_PI / 2, 0);
  cairo_arc(cr, x + w - r, y + h - r, r, 0, G_PI / 2);
  cairo_arc(cr, x + r, y + h - r, r, G_PI / 2, G_PI);
  cairo_arc(cr, x + r, y + r, r, G_PI, 3 * G_PI / 2);
  cairo_close_path(cr);
}
static void icon_color(cairo_t *cr, const char *value) {
  GdkRGBA color;
  gdk_rgba_parse(&color, value);
  gdk_cairo_set_source_rgba(cr, &color);
}
static void app_icon(App *a) {
  /* Same paths/colors as icon.svg, rendered into pixels without a decoder. */
  cairo_surface_t *image =
      cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 128, 128);
  cairo_t *cr = cairo_create(image);
  icon_round(cr, 0, 0, 128, 128, 26);
  icon_color(cr, "#191e26");
  cairo_fill(cr);
  cairo_arc(cr, 42, 48, 22, 0, 2 * G_PI);
  icon_color(cr, "#243950");
  cairo_fill_preserve(cr);
  icon_color(cr, "#83baff");
  cairo_set_line_width(cr, 5);
  cairo_stroke(cr);
  icon_round(cr, 70, 67, 37, 37, 7);
  icon_color(cr, "#233d35");
  cairo_fill_preserve(cr);
  icon_color(cr, "#79e3bd");
  cairo_stroke(cr);
  cairo_move_to(cr, 58, 63);
  cairo_line_to(cr, 74, 78);
  cairo_move_to(cr, 65, 78);
  cairo_line_to(cr, 74, 78);
  cairo_line_to(cr, 74, 69);
  cairo_set_line_width(cr, 4);
  cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
  cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
  icon_color(cr, "#b5a4ff");
  cairo_stroke(cr);
  cairo_destroy(cr);
  GdkPixbuf *pixels = gdk_pixbuf_get_from_surface(image, 0, 0, 128, 128);
  gtk_window_set_icon(GTK_WINDOW(a->window), pixels);
  g_object_unref(pixels);
  cairo_surface_destroy(image);
}
static void toolbar_sync(App *a) {
  gtk_widget_set_visible(a->toolbar, !a->toolbar_hidden);
  GtkWidget *image = chrome_icon(a, a->toolbar_hidden ? 0 : 1);
  gtk_button_set_image(GTK_BUTTON(a->toolbar_toggle), image);
  gtk_widget_set_tooltip_text(a->toolbar_toggle,
                              a->toolbar_hidden ? "Show toolbar (Ctrl+\\)"
                                                : "Hide toolbar (Ctrl+\\)");
  atk_object_set_name(gtk_widget_get_accessible(a->toolbar_toggle),
                      a->toolbar_hidden ? "Show toolbar" : "Hide toolbar");
}
static void toggle_toolbar(App *a) {
  GList *children = gtk_container_get_children(GTK_CONTAINER(a->toolbar));
  for (GList *l = children; l; l = l->next)
    if (GTK_IS_MENU_BUTTON(l->data)) {
      GtkPopover *p = gtk_menu_button_get_popover(GTK_MENU_BUTTON(l->data));
      if (p)
        gtk_popover_popdown(p);
    }
  g_list_free(children);
  a->toolbar_hidden = !a->toolbar_hidden;
  toolbar_sync(a);
  save_settings(a);
  gtk_widget_grab_focus(a->area);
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
  a->last_activity = g_get_monotonic_time();
  if (!a->cleanup_timer)
    a->cleanup_timer =
        g_timeout_add_full(G_PRIORITY_LOW, 500, cleanup_idle, a, NULL);
}
/* Thin input adapters; scheduling and camera math live in navigation.c. */
static void view_changed(App *a) { app_navigation_changed(a); }
static void finish_pan(App *a) { app_navigation_finish_pan(a); }
static gboolean approximate_view(App *a) { return app_navigation_approximate(a); }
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
  if (a->save_timer)
    g_source_remove(a->save_timer);
  a->save_timer = g_timeout_add(500, autosave, a);
  bridge_changed(a->bridge, "changed", actor);
  app_refresh(a);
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
static void style_sync(App *a);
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
      "%s%s  ·  %u objects  ·  %s%s%s", a->tool,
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
      gtk_button_set_label(GTK_BUTTON(a->html_status),
                           page->paused ? "HTML paused" : "HTML page");
  }
  app_navigation_refresh(a);
  s = g_strdup_printf("SideSketch  /  %s%s", a->doc->name,
                      a->doc->dirty ? " •" : "");
  gtk_header_bar_set_title(GTK_HEADER_BAR(a->title_label), s);
  g_free(s);
  GHashTableIter it;
  gpointer id;
  g_hash_table_iter_init(&it, a->selection);
  while (g_hash_table_iter_next(&it, &id, NULL))
    if (!doc_find(a->doc, id))
      g_hash_table_iter_remove(&it);
  gboolean show = g_hash_table_size(a->selection) > 0 && !a->dragging &&
                  !navigator_visible(a) && !a->playing && !a->prototype_editing;
  gtk_widget_set_visible(a->appearance, show);
  style_sync(a);
  navigator_refresh(a);
  GList *children = gtk_container_get_children(GTK_CONTAINER(a->toolbar));
  for (GList *l = children; l; l = l->next) {
    const char *tool = g_object_get_data(G_OBJECT(l->data), "tool");
    const char *act = g_object_get_data(G_OBJECT(l->data), "action");
    if (act && !strcmp(act, "undo")) {
      gtk_widget_set_sensitive(l->data, !g_queue_is_empty(&a->doc->undo));
      History *h = g_queue_peek_tail(&a->doc->undo);
      char *tip = g_strdup_printf("Undo%s%s (Ctrl+Z)", h ? " · " : "",
                                  h ? h->actor : "");
      gtk_widget_set_tooltip_text(l->data, tip);
      g_free(tip);
    }
    if (act && !strcmp(act, "redo"))
      gtk_widget_set_sensitive(l->data, !g_queue_is_empty(&a->doc->redo));
    if (tool) {
      GtkStyleContext *ctx = gtk_widget_get_style_context(l->data);
      if (!strcmp(tool, a->tool))
        gtk_style_context_add_class(ctx, "active");
      else
        gtk_style_context_remove_class(ctx, "active");
    }
  }
  g_list_free(children);
  gtk_widget_queue_draw(a->area);
}
static void zoom_at(App *a, double z, double sx, double sy) {
  app_navigation_zoom_at(a, z, sx, sy);
}
static gboolean draw(GtkWidget *w, cairo_t *c, gpointer data) {
  App *a = data;
  a->width = gtk_widget_get_allocated_width(w);
  a->height = gtk_widget_get_allocated_height(w);
  if (!a->scene)
    a->scene = scene_cache_new();
  scene_cache_set_interactive(a->scene, TRUE);
  if (prototype_draw(a, c))
    return TRUE;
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
  scene_cache_paint(a->scene, c, a->doc, hidden, a->zoom, a->pan_x, a->pan_y,
                    a->width, a->height, approximate_view(a), a->grid);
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
    cairo_set_source_rgb(c, .51, .73, 1);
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
        cairo_set_source_rgb(c, .098, .118, .149);
        cairo_fill_preserve(c);
        cairo_set_source_rgb(c, .51, .73, 1);
        cairo_stroke(c);
      }
    }
  }
  if (a->agent_actor && g_get_monotonic_time() - a->last_presence < 3000000) {
    Shape *highlight = a->highlight ? doc_find(a->doc, a->highlight) : NULL;
    if (highlight) {
      double x, y, w, h;
      shape_bounds(a->doc, highlight, &x, &y, &w, &h);
      cairo_set_source_rgba(c, .47, .89, .74, .2);
      cairo_rectangle(c, x - 5, y - 5, w + 10, h + 10);
      cairo_fill(c);
    }
    double x = a->agent_cursor.x, y = a->agent_cursor.y;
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
    cairo_set_source_rgba(c, .64, .7, .78, .75);
    cairo_move_to(c, (a->width - tw) / 2., (a->height - th) / 2.);
    pango_cairo_show_layout(c, l);
    g_object_unref(l);
  }
  if (a->drag_shapes) {
    g_hash_table_unref(view.by_id);
    g_ptr_array_unref(view.shapes);
  }
  return FALSE;
}
static double snap(App *a, double x) {
  return a->snap ? round(x / 24) * 24 : x;
}
static gboolean preview_tick(gpointer data) {
  App *a = data;
  a->preview_timer = 0;
  bridge_preview(a->bridge);
  return G_SOURCE_REMOVE;
}
static void preview_schedule(App *a) {
  if (!a->preview_timer)
    a->preview_timer = g_timeout_add(50, preview_tick, a);
  gtk_widget_queue_draw(a->area);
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
  g_hash_table_remove_all(a->locked);
  if (a->preview_timer) {
    g_source_remove(a->preview_timer);
    a->preview_timer = 0;
  }
  bridge_preview(a->bridge);
  app_refresh(a);
}
static void text_edit(App *a, Shape *target, double x, double y) {
  gboolean existing = target != NULL;
  Shape *s = target ? shape_clone(target) : shape_new("text", x, y, 240, 64);
  if (!existing) {
    shape_string_set(&s->stroke, a->stroke);
  }
  g_hash_table_add(a->locked, g_strdup(s->id));
  GtkWidget *d = gtk_dialog_new_with_buttons(
      existing ? "Edit text" : "Add text", GTK_WINDOW(a->window),
      GTK_DIALOG_MODAL, "Cancel", GTK_RESPONSE_CANCEL, "Done", GTK_RESPONSE_OK,
      NULL);
  gtk_window_set_default_size(GTK_WINDOW(d), 420, 240);
  GtkWidget *view = gtk_text_view_new();
  gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(view), GTK_WRAP_WORD_CHAR);
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
  gtk_text_buffer_set_text(buffer, s->label, -1);
  GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
  gtk_container_add(GTK_CONTAINER(scroll), view);
  gtk_widget_set_margin_start(scroll, 16);
  gtk_widget_set_margin_end(scroll, 16);
  gtk_widget_set_margin_top(scroll, 16);
  box_add(gtk_dialog_get_content_area(GTK_DIALOG(d)), scroll, TRUE);
  gtk_widget_show_all(d);
  gtk_widget_grab_focus(view);
  int result = gtk_dialog_run(GTK_DIALOG(d));
  if (result == GTK_RESPONSE_OK) {
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds(buffer, &start, &end);
    shape_string_take(&s->label,
                      gtk_text_buffer_get_text(buffer, &start, &end, FALSE));
    if (!strcmp(s->type, "text"))
      shape_text_autosize(s);
    if (*s->label || existing) {
      JsonArray *cmds = commands_new();
      if (!existing) {
        Shape *frame = frame_at(a->doc, s->x + s->w / 2, s->y + s->h / 2);
        shape_string_set(&s->screen, frame ? frame->id : "");
      }
      commands_add(cmds, existing ? command_update(s) : command_create(s));
      commit(a, cmds);
      g_hash_table_remove_all(a->selection);
      selection_add(a, s->id);
    }
  }
  gtk_widget_destroy(d);
  g_hash_table_remove_all(a->locked);
  shape_free(s);
  app_refresh(a);
}
static gboolean button_press(GtkWidget *w, GdkEventButton *e, gpointer data) {
  App *a = data;
  a->last_activity = g_get_monotonic_time();
  gtk_widget_grab_focus(w);
  if (prototype_press(a, e))
    return TRUE;
  if (e->button == 2 || (e->button == 1 && a->space)) {
    a->panning = TRUE;
    a->start_x = e->x;
    a->start_y = e->y;
    a->drag_pan_x = a->pan_x;
    a->drag_pan_y = a->pan_y;
    return TRUE;
  }
  if (e->button != 1)
    return FALSE;
  double x = snap(a, (e->x - a->pan_x) / a->zoom),
         y = snap(a, (e->y - a->pan_y) / a->zoom);
  Shape *s = hit(a, (e->x - a->pan_x) / a->zoom,
                    (e->y - a->pan_y) / a->zoom);
  if (e->type == GDK_2BUTTON_PRESS && s && !strcmp(a->tool, "select")) {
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
        strcmp(single->type, "arrow") && strcmp(single->type, "pen"))
      for (int k = 0; k < 4; k++)
        if (hypot(x - (single->x + ((k & 1) ? single->w : 0)),
                  y - (single->y + ((k & 2) ? single->h : 0))) < 9 / a->zoom)
          a->resize_handle = k;
    if (a->resize_handle >= 0) {
      a->drag_kind = 3;
    } else if (s) {
      if (!(e->state & GDK_SHIFT_MASK) &&
          !g_hash_table_contains(a->selection, s->id))
        g_hash_table_remove_all(a->selection);
      select_group(a, s);
      a->drag_kind = 1;
    } else {
      if (!(e->state & GDK_SHIFT_MASK))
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
static gboolean motion(GtkWidget *w, GdkEventMotion *e, gpointer data) {
  App *a = data;
  if (prototype_motion(a, e))
    return TRUE;
  a->last_activity = g_get_monotonic_time();
  a->mouse_x = e->x;
  a->mouse_y = e->y;
  if (a->panning) {
    double px = a->drag_pan_x + e->x - a->start_x,
           py = a->drag_pan_y + e->y - a->start_y;
    if (px == a->pan_x && py == a->pan_y)
      return TRUE;
    a->pan_x = px;
    a->pan_y = py;
    view_changed(a);
    gtk_widget_queue_draw(w);
    return TRUE;
  }
  if (!a->dragging)
    return FALSE;
  double x = snap(a, (e->x - a->pan_x) / a->zoom),
         y = snap(a, (e->y - a->pan_y) / a->zoom), dx = x - a->start_x,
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
        if (e->state & GDK_SHIFT_MASK)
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
      if (e->state & GDK_SHIFT_MASK) {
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
      if (e->state & GDK_SHIFT_MASK) {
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
  return TRUE;
}
static gboolean button_release(GtkWidget *w, GdkEventButton *e, gpointer data) {
  App *a = data;
  if (prototype_release(a, e))
    return TRUE;
  a->last_activity = g_get_monotonic_time();
  if (a->panning) {
    finish_pan(a);
    return TRUE;
  }
  if (!a->dragging)
    return FALSE;
  JsonArray *cmds = commands_new();
  if (a->drag_kind == 1 || a->drag_kind == 3) {
    for (guint i = 0; i < a->drag_shapes->len; i++)
      commands_add(cmds, command_update(g_ptr_array_index(a->drag_shapes, i)));
    frame_drop(a, cmds);
  } else if (a->drag_kind == 2) {
    Shape *box = a->preview;
    for (guint i = 0; i < a->doc->shapes->len; i++) {
      Shape *s = g_ptr_array_index(a->doc->shapes, i);
      if (s->x >= box->x && s->y >= box->y && s->x + s->w <= box->x + box->w &&
          s->y + s->h <= box->y + box->h)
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
  return TRUE;
}
static gboolean scroll(GtkWidget *w, GdkEventScroll *e, gpointer data) {
  App *a = data;
  if (prototype_scroll(a, e))
    return TRUE;
  a->last_activity = g_get_monotonic_time();
  double dx = 0, dy = 0;
  if (e->direction == GDK_SCROLL_SMOOTH)
    gdk_event_get_scroll_deltas((GdkEvent *)e, &dx, &dy);
  else if (e->direction == GDK_SCROLL_UP)
    dy = -1;
  else if (e->direction == GDK_SCROLL_DOWN)
    dy = 1;
  else if (e->direction == GDK_SCROLL_LEFT)
    dx = -1;
  else
    dx = 1;
  if (e->state & GDK_CONTROL_MASK)
    zoom_at(a, a->zoom * pow(1.15, -dy), e->x, e->y);
  else if (!a->dragging) {
    double px = a->pan_x, py = a->pan_y;
    if (e->state & GDK_SHIFT_MASK) {
      a->pan_x -= dy * 40;
    } else {
      a->pan_x -= dx * 40;
      a->pan_y -= dy * 40;
    }
    if (px == a->pan_x && py == a->pan_y)
      return TRUE;
    view_changed(a);
    gtk_widget_queue_draw(w);
  }
  return TRUE;
}
static void delete_selection(App *a) {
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
typedef struct {
  char *rich, *text;
  GBytes *svg;
} ShapeClipboard;
#define SHAPE_MIME "application/x-sidesketch-objects;version=3"
#define SVG_MIME "image/svg+xml"
static void clipboard_get(GtkClipboard *cb, GtkSelectionData *data, guint info,
                          gpointer user) {
  ShapeClipboard *clip = user;
  if (info == 0)
    gtk_selection_data_set(data, gtk_selection_data_get_target(data), 8,
                           (guchar *)clip->rich, strlen(clip->rich));
  else if (clip->svg) {
    gsize length;
    const char *svg = g_bytes_get_data(clip->svg, &length);
    if (info == 2)
      gtk_selection_data_set(data, gtk_selection_data_get_target(data), 8,
                             (const guchar *)svg, length);
    else
      gtk_selection_data_set_text(data, svg, length);
  } else
    gtk_selection_data_set_text(data, clip->text, -1);
}
static void clipboard_clear(GtkClipboard *cb, gpointer user) {
  ShapeClipboard *clip = user;
  g_free(clip->rich);
  g_free(clip->text);
  g_clear_pointer(&clip->svg, g_bytes_unref);
  g_free(clip);
}

static void copy_svg_selection(App *a) {
  if (a->dragging || g_hash_table_size(a->locked)) {
    gtk_label_set_text(GTK_LABEL(a->status),
                       "Finish the current edit before copying as SVG.");
    return;
  }
  if (!g_hash_table_size(a->selection)) {
    gtk_label_set_text(GTK_LABEL(a->status),
                       "Select objects before copying as SVG.");
    return;
  }
  Doc view = {.frame_context = a->doc, .shapes =
                  g_ptr_array_new_with_free_func((GDestroyNotify)shape_free)};
  JsonNode *header = json_object_node();
  json_object_set_int_member(json_node_get_object(header), "sidesketch", 3);
  json_object_set_string_member(json_node_get_object(header), "source_document", a->doc->id);
  char *header_text = json_string(header, FALSE);
  GString *native = g_string_new_len(header_text, strlen(header_text) - 1);
  g_string_append(native, ",\"objects\":[");
  g_free(header_text); json_node_free(header);
  GHashTable *copied_ids = frame_selection(a);
  GError *error = NULL;
  for (guint i = 0; i < a->doc->shapes->len; i++) {
    Shape *s = a->doc->shapes->pdata[i];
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
      fail(&error, "Native data exceeds the 4 MiB clipboard limit; select "
                   "fewer objects.");
      break;
    }
    if (view.shapes->len)
      g_string_append_c(native, ',');
    g_string_append_len(native, encoded, length);
    g_free(encoded);
    /* The native payload keeps links for SS-to-SS remapping. SVG has no
     * connector semantics and must not resolve against unselected originals. */
    shape_string_set(&copy->from, "");
    shape_string_set(&copy->to, "");
    g_ptr_array_add(view.shapes, copy);
  }
  g_hash_table_unref(copied_ids);
  g_string_append(native, "]}");
  GBytes *svg = error ? NULL : export_svg_clipboard(&view, &error);
  g_ptr_array_unref(view.shapes);
  if (!svg) {
    gtk_label_set_text(GTK_LABEL(a->status),
                       error ? error->message
                             : "Could not copy selection as SVG.");
    g_clear_error(&error);
    g_string_free(native, TRUE);
    return;
  }
  ShapeClipboard *clip = g_new0(ShapeClipboard, 1);
  clip->rich = g_string_free(native, FALSE);
  clip->svg = svg;
  GtkTargetEntry targets[] = {{SHAPE_MIME, 0, 0},
                              {SVG_MIME, 0, 2},
                              {"text/plain;charset=utf-8", 0, 2},
                              {"text/plain", 0, 2},
                              {"UTF8_STRING", 0, 1},
                              {"TEXT", 0, 1},
                              {"STRING", 0, 1}};
  if (!gtk_clipboard_set_with_data(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD),
                                   targets, G_N_ELEMENTS(targets),
                                   clipboard_get, clipboard_clear, clip)) {
    clipboard_clear(NULL, clip);
    gtk_label_set_text(GTK_LABEL(a->status),
                       "Could not acquire the clipboard.");
    return;
  }
  gtk_label_set_text(
      GTK_LABEL(a->status),
      "Copied SVG for Figma Design · labels are vector outlines");
}
static void copy_selection(App *a, gboolean cut) {
  if (!g_hash_table_size(a->selection))
    return;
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
  }
  if (extended || prototype) {
    ShapeClipboard *clip = g_new0(ShapeClipboard, 1);
    json_object_set_int_member(o, "sidesketch", prototype ? 3 : 2);
    clip->rich = json_string(n, FALSE);
    json_object_set_int_member(o, "sidesketch", prototype ? 3 : 1);
    for (guint i = 0; i < json_array_get_length(objects); i++) {
      JsonObject *shape = json_array_get_object_element(objects, i);
      if (!prototype && json_object_has_member(shape, "vector"))
        json_object_set_string_member(shape, "type", "rectangle");
      const char *keys[] = {"corner_radius", "vector", "fill_gradient",
                            "icon_color", "stroke_opacity"};
      for (int k = 0; !prototype && k < 5; k++)
        json_object_remove_member(shape, keys[k]);
    }
    clip->text = json_string(n, FALSE);
    GtkTargetEntry targets[] = {{SHAPE_MIME, 0, 0},
                                {"UTF8_STRING", 0, 1},
                                {"TEXT", 0, 1},
                                {"STRING", 0, 1}};
    if (!gtk_clipboard_set_with_data(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD),
                                     targets, G_N_ELEMENTS(targets),
                                     clipboard_get, clipboard_clear, clip))
      clipboard_clear(NULL, clip);
  } else {
    char *text = json_string(n, FALSE);
    gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD), text,
                           -1);
    g_free(text);
  }
  json_node_free(n);
  if (cut)
    delete_selection(a);
}
static void paste_text(App *a, const char *text) {
  if (a->playing)
    return;
  if (!text || strlen(text) > 4 * 1024 * 1024)
    return;
  JsonNode *n = json_parse(text, NULL);
  JsonArray *objects = NULL;
  if (n && JSON_NODE_HOLDS_OBJECT(n) &&
      (jnum(json_node_get_object(n), "sidesketch", 0) == 1 ||
       jnum(json_node_get_object(n), "sidesketch", 0) == 2 ||
       jnum(json_node_get_object(n), "sidesketch", 0) == 3 ||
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
    for (guint i = 0; i < copies->len; i++) {
      Shape *s = g_ptr_array_index(copies, i);
      char *from = g_strdup(g_hash_table_lookup(ids, s->from)),
           *to = g_strdup(g_hash_table_lookup(ids, s->to));
      shape_string_take(&s->from, from ? from : g_strdup(""));
      shape_string_take(&s->to, to ? to : g_strdup(""));
      gboolean same_document = !strcmp(jstr(json_node_get_object(n), "source_document", ""), a->doc->id);
      const char *screen = g_hash_table_lookup(ids, s->screen),
                 *target = g_hash_table_lookup(ids, s->target);
      if (screen) shape_string_set(&s->screen, screen);
      else if (!same_document || !shape_is_frame(doc_find(a->doc, s->screen)))
        shape_string_set(&s->screen, "");
      if (target) shape_string_set(&s->target, target);
      else if (!same_document || !shape_is_frame(doc_find(a->doc, s->target)))
        shape_string_set(&s->target, "");
      if (!*s->screen || (!strcmp(s->action, "navigate") && !*s->target)) {
        shape_string_set(&s->action, ""); shape_string_set(&s->target, "");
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
      commands_add(cmds, command_create(s));
      selection_add(a, s->id);
    }
    g_ptr_array_unref(copies);
    g_hash_table_unref(ids);
    g_hash_table_unref(groups);
  } else {
    Shape *s = shape_new("text", (a->width / 2. - a->pan_x) / a->zoom,
                         (a->height / 2. - a->pan_y) / a->zoom, 300, 100);
    const char *end = text + MIN(strlen(text), (gsize)16384);
    while (end > text && !g_utf8_validate(text, end - text, NULL))
      end--;
    shape_string_take(&s->label, g_strndup(text, end - text));
    shape_text_autosize(s);
    commands_add(cmds, command_create(s));
    selection_add(a, s->id);
    shape_free(s);
  }
  if (n)
    json_node_free(n);
  commit(a, cmds);
}
static void pasted(GtkClipboard *clipboard, const gchar *text, gpointer data) {
  paste_text(data, text);
}
static void pasted_objects(GtkClipboard *cb, GtkSelectionData *data,
                           gpointer user) {
  gint len = gtk_selection_data_get_length(data);
  const guchar *bytes = gtk_selection_data_get_data(data);
  if (len > 0 && len <= 4 * 1024 * 1024 &&
      g_utf8_validate((const char *)bytes, len, NULL)) {
    char *text = g_strndup((const char *)bytes, len);
    paste_text(user, text);
    g_free(text);
  } else
    gtk_clipboard_request_text(cb, pasted, user);
}
static void paste_selection(App *a) {
  gtk_clipboard_request_contents(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD),
                                 gdk_atom_intern_static_string(SHAPE_MIME),
                                 pasted_objects, a);
}
static void group_selection(App *a, gboolean ungroup) {
  const char *screen = NULL;
  for (guint i = 0; i < a->doc->shapes->len; i++) {
    Shape *s = a->doc->shapes->pdata[i];
    if (!g_hash_table_contains(a->selection, s->id)) continue;
    if (shape_is_frame(s) || (screen && strcmp(screen, s->screen))) {
      gtk_label_set_text(GTK_LABEL(a->status), "Group objects within one screen.");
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
static void action(App *a, const char *name);
static gboolean key_press(GtkWidget *w, GdkEventKey *e, gpointer data) {
  App *a = data;
  if (prototype_key(a, e))
    return TRUE;
  if (a->playing)
    return FALSE;
  a->last_activity = g_get_monotonic_time();
  gboolean ctrl = e->state & GDK_CONTROL_MASK,
           shift = e->state & GDK_SHIFT_MASK;
  guint key = gdk_keyval_to_lower(e->keyval);
  GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(a->window));
  if (ctrl && key == GDK_KEY_f) {
    navigator_toggle(a, TRUE);
    return TRUE;
  }
  if (focus && (GTK_IS_ENTRY(focus) || GTK_IS_TEXT_VIEW(focus))) {
    if (key == GDK_KEY_Escape && navigator_visible(a)) {
      navigator_toggle(a, FALSE);
      return TRUE;
    }
    return FALSE;
  }
  if (ctrl && key == GDK_KEY_backslash && focus &&
      (focus == a->area || focus == a->toolbar_toggle ||
       gtk_widget_is_ancestor(focus, a->toolbar))) {
    toggle_toolbar(a);
    return TRUE;
  }
  if (key == GDK_KEY_space) {
    a->space = TRUE;
    return TRUE;
  }
  if (key == GDK_KEY_Escape) {
    if (a->dragging)
      end_gesture(a);
    else {
      g_hash_table_remove_all(a->selection);
      gtk_widget_hide(a->appearance);
      app_refresh(a);
    }
    return TRUE;
  }
  if (a->dragging) {
    if (ctrl && shift && key == GDK_KEY_c) {
      copy_svg_selection(a);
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
    case GDK_KEY_o:
      action(a, "open");
      return TRUE;
    case GDK_KEY_n:
      action(a, "new");
      return TRUE;
    case GDK_KEY_e:
      action(a, "export");
      return TRUE;
    case GDK_KEY_c:
      if (shift)
        copy_svg_selection(a);
      else
        copy_selection(a, FALSE);
      return TRUE;
    case GDK_KEY_x:
      copy_selection(a, TRUE);
      return TRUE;
    case GDK_KEY_v:
      paste_selection(a);
      return TRUE;
    case GDK_KEY_a:
      g_hash_table_remove_all(a->selection);
      for (guint i = 0; i < a->doc->shapes->len; i++)
        selection_add(a, ((Shape *)g_ptr_array_index(a->doc->shapes, i))->id);
      app_refresh(a);
      return TRUE;
    case GDK_KEY_d:
      copy_selection(a, FALSE);
      paste_selection(a);
      return TRUE;
    case GDK_KEY_g:
      group_selection(a, shift);
      return TRUE;
    case GDK_KEY_q:
      gtk_window_close(GTK_WINDOW(a->window));
      return TRUE;
    default:
      break;
    }
  }
  if (key == GDK_KEY_Delete || key == GDK_KEY_BackSpace) {
    delete_selection(a);
    return TRUE;
  }
  if (key == GDK_KEY_plus || key == GDK_KEY_equal) {
    zoom_at(a, a->zoom * 1.2, a->width / 2., a->height / 2.);
    return TRUE;
  }
  if (key == GDK_KEY_minus) {
    zoom_at(a, a->zoom / 1.2, a->width / 2., a->height / 2.);
    return TRUE;
  }
  if (key == GDK_KEY_0) {
    zoom_at(a, 1, a->width / 2., a->height / 2.);
    return TRUE;
  }
  if (key == GDK_KEY_1) {
    app_fit(a);
    return TRUE;
  }
  if (key == GDK_KEY_Left || key == GDK_KEY_Right || key == GDK_KEY_Up ||
      key == GDK_KEY_Down) {
    double dx = (key == GDK_KEY_Right  ? 1
                 : key == GDK_KEY_Left ? -1
                                       : 0) *
                (shift ? 10 : 1),
           dy = (key == GDK_KEY_Down ? 1
                 : key == GDK_KEY_Up ? -1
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
  if (key == GDK_KEY_question) {
    action(a, "help");
    return TRUE;
  }
  if (key == GDK_KEY_Return) {
    Shape *s = selected_one(a);
    if (s)
      text_edit(a, s, s->x, s->y);
    return TRUE;
  }
  return FALSE;
}
static gboolean key_release(GtkWidget *w, GdkEventKey *e, gpointer data) {
  App *a = data;
  if (e->keyval == GDK_KEY_space) {
    a->space = FALSE;
    finish_pan(a);
  }
  return FALSE;
}
static gboolean focus_out(GtkWidget *w, GdkEventFocus *event, gpointer data) {
  App *a = data;
  a->space = FALSE;
  finish_pan(a);
  if (a->dragging)
    end_gesture(a);
  return FALSE;
}

/* Native export controls; the preview always reads the current committed
 * document. */
typedef struct {
  App *app;
  GtkWidget *format, *scale, *columns, *unicode, *fence, *wrapper, *background,
      *preview, *text, *text_options, *image_options;
  char *cached;
  GtkWidget *scope, *theme, *title, *legend, *frame;
} Export;
static Doc export_view(Export *e) {
  if (gtk_combo_box_get_active(GTK_COMBO_BOX(e->scope)) == 1)
    return doc_export_view(e->app->doc, NULL, e->app->selection);
  Doc view = *e->app->doc;
  view.shapes = g_ptr_array_ref(e->app->doc->shapes);
  return view;
}
static ExportOptions export_options(Export *e) {
  ExportOptions options = {
      .format = gtk_combo_box_get_active_id(GTK_COMBO_BOX(e->format)),
      .background =
          gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(e->background))
              ? "canvas"
              : "transparent",
      .theme = gtk_combo_box_get_active_id(GTK_COMBO_BOX(e->theme)),
      .title = gtk_entry_get_text(GTK_ENTRY(e->title)),
      .legend = gtk_entry_get_text(GTK_ENTRY(e->legend)),
      .frame = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(e->frame)),
      .scale = gtk_combo_box_get_active(GTK_COMBO_BOX(e->scale)) + 1};
  if (gtk_combo_box_get_active(GTK_COMBO_BOX(e->scope)) == 2) {
    options.region = TRUE;
    options.x = -e->app->pan_x / e->app->zoom;
    options.y = -e->app->pan_y / e->app->zoom;
    options.w = e->app->width / e->app->zoom;
    options.h = e->app->height / e->app->zoom;
  }
  return options;
}
static gboolean export_preview_draw(GtkWidget *w, cairo_t *c, gpointer data) {
  Export *e = data;
  Doc view = export_view(e);
  ExportOptions options = export_options(e);
  export_draw_preview(c, &view, &options, gtk_widget_get_allocated_width(w),
                      gtk_widget_get_allocated_height(w));
  g_ptr_array_unref(view.shapes);
  return FALSE;
}
static void export_refresh(GtkWidget *w, gpointer data) {
  Export *e = data;
  int format = gtk_combo_box_get_active(GTK_COMBO_BOX(e->format));
  gtk_widget_set_visible(e->text_options, format == 2);
  gtk_widget_set_visible(e->image_options, format != 2);
  gtk_widget_set_visible(e->scale, format == 1);
  gtk_widget_set_visible(e->theme, format != 2);
  gtk_widget_set_visible(e->title, format != 2);
  gtk_widget_set_visible(e->legend, format != 2);
  gtk_widget_set_visible(e->frame, format != 2);
  gtk_widget_set_visible(e->preview, format != 2);
  gtk_widget_set_visible(gtk_widget_get_parent(e->text), format == 2);
  g_free(e->cached);
  e->cached = NULL;
  GtkTextBuffer *buffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(e->text));
  if (format == 2) {
    GError *error = NULL;
    Doc view = export_view(e);
    ExportOptions options = export_options(e);
    e->cached = export_text_region(
        &view, gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(e->columns)),
        gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(e->unicode)),
        gtk_combo_box_get_active_id(GTK_COMBO_BOX(e->wrapper)),
        gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(e->fence)), &options,
        &error);
    g_ptr_array_unref(view.shapes);
    gtk_text_buffer_set_text(buffer,
                             e->cached ? e->cached
                             : error   ? error->message
                                       : "",
                             -1);
    g_clear_error(&error);
  } else if (gtk_text_buffer_get_char_count(buffer))
    gtk_text_buffer_set_text(buffer, "", 0);
  gtk_widget_queue_draw(e->preview);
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
static char *choose_path(App *a, const char *title, GtkFileChooserAction mode,
                         const char *name, const char *folder) {
  GtkWidget *d = gtk_file_chooser_dialog_new(
      title, GTK_WINDOW(a->window), mode, "Cancel", GTK_RESPONSE_CANCEL,
      mode == GTK_FILE_CHOOSER_ACTION_SAVE ? "Save" : "Open",
      GTK_RESPONSE_ACCEPT, NULL);
  if (folder)
    gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(d), folder);
  if (mode == GTK_FILE_CHOOSER_ACTION_SAVE) {
    gtk_file_chooser_set_do_overwrite_confirmation(GTK_FILE_CHOOSER(d), TRUE);
    gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(d),
                                      name ? name : "drawing.ldv.json");
  }
  char *out = NULL;
  if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_ACCEPT)
    out = gtk_file_chooser_get_filename(GTK_FILE_CHOOSER(d));
  gtk_widget_destroy(d);
  return out;
}
static void export_dialog(App *a) {
  Export e = {.app = a};
  GtkWidget *d = gtk_dialog_new_with_buttons(
      "Export drawing", GTK_WINDOW(a->window), GTK_DIALOG_MODAL, "Cancel",
      GTK_RESPONSE_CANCEL, "Copy text", 10, "Export…", GTK_RESPONSE_ACCEPT,
      NULL);
  GdkMonitor *monitor = gdk_display_get_monitor_at_window(
      gtk_widget_get_display(a->window), gtk_widget_get_window(a->window));
  GdkRectangle work = {0, 0, 800, 600};
  if (monitor)
    gdk_monitor_get_workarea(monitor, &work);
  /* Leave room for compositor decorations. The body can shrink and scroll;
   * the action area is outside it and always remains reachable. */
  GdkGeometry limits = {.max_width = MAX(1, work.width - 32),
                        .max_height = MAX(1, work.height - 64)};
  gtk_window_set_geometry_hints(GTK_WINDOW(d), NULL, &limits,
                                GDK_HINT_MAX_SIZE);
  gtk_window_set_default_size(GTK_WINDOW(d), MIN(560, limits.max_width),
                              MIN(420, limits.max_height));
  GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(d));
  GtkWidget *body = gtk_scrolled_window_new(NULL, NULL);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(body),
                                 GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
  box_add(content, body, TRUE);
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
  gtk_container_add(GTK_CONTAINER(body), box);
  gtk_box_set_spacing(GTK_BOX(box), 12);
  gtk_widget_set_margin_start(box, 20);
  gtk_widget_set_margin_end(box, 20);
  gtk_widget_set_margin_top(box, 16);
  e.format = gtk_combo_box_text_new();
  gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(e.format), "svg",
                            "SVG — sharp at any size");
  gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(e.format), "png",
                            "PNG — easy to share");
  gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(e.format), "text",
                            "Text — ASCII / Unicode / Markdown");
  gtk_combo_box_set_active(GTK_COMBO_BOX(e.format), 0);
  box_add(box, e.format, FALSE);
  e.scope = gtk_combo_box_text_new();
  const char *scope_names[] = {"Whole drawing", "Selection",
                               "Current viewport"};
  for (int i = 0; i < 3; i++)
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(e.scope), scope_names[i]);
  gtk_combo_box_set_active(GTK_COMBO_BOX(e.scope), 0);
  box_add(box, e.scope, FALSE);
  e.preview = gtk_drawing_area_new();
  /* A stable preview height avoids generating new raster font sizes whenever
   * Advanced expands or the format changes. Small dialogs scroll the body. */
  gtk_widget_set_size_request(e.preview, 1, 160);
  box_add(box, e.preview, FALSE);
  g_signal_connect(e.preview, "draw", G_CALLBACK(export_preview_draw), &e);
  e.text = gtk_text_view_new();
  gtk_text_view_set_monospace(GTK_TEXT_VIEW(e.text), TRUE);
  gtk_text_view_set_editable(GTK_TEXT_VIEW(e.text), FALSE);
  GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
  gtk_widget_set_size_request(scroll, 1, 120);
  gtk_container_add(GTK_CONTAINER(scroll), e.text);
  box_add(box, scroll, TRUE);
  GtkWidget *advanced = gtk_expander_new("Advanced");
  GtkWidget *options = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_widget_set_margin_top(options, 8);
  gtk_container_add(GTK_CONTAINER(advanced), options);
  box_add(box, advanced, FALSE);
  e.theme = gtk_combo_box_text_new();
  gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(e.theme), "dark", "Dark canvas");
  gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(e.theme), "light",
                            "Light canvas");
  gtk_combo_box_set_active(GTK_COMBO_BOX(e.theme), 0);
  box_add(options, e.theme, FALSE);
  e.title = gtk_entry_new();
  gtk_entry_set_placeholder_text(GTK_ENTRY(e.title), "Optional export title");
  e.legend = gtk_entry_new();
  gtk_entry_set_placeholder_text(GTK_ENTRY(e.legend), "Optional legend");
  gtk_entry_set_max_length(GTK_ENTRY(e.title), 256);
  gtk_entry_set_max_length(GTK_ENTRY(e.legend), 512);
  box_add(options, e.title, FALSE);
  box_add(options, e.legend, FALSE);
  e.frame = gtk_check_button_new_with_label("Add frame");
  box_add(options, e.frame, FALSE);
  e.image_options = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
  e.background = gtk_check_button_new_with_label("Canvas background");
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(e.background), TRUE);
  e.scale = gtk_combo_box_text_new();
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(e.scale), "1× resolution");
  gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(e.scale), "2× resolution");
  gtk_combo_box_set_active(GTK_COMBO_BOX(e.scale), 0);
  box_add(e.image_options, e.background, FALSE);
  box_add(e.image_options, e.scale, FALSE);
  box_add(options, e.image_options, FALSE);
  e.text_options = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
  e.columns = gtk_spin_button_new_with_range(40, 240, 10);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(e.columns), 100);
  e.unicode = gtk_check_button_new_with_label("Unicode lines");
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(e.unicode), TRUE);
  e.fence = gtk_check_button_new_with_label("Markdown fence");
  box_add(row, label_new("Columns", NULL), FALSE);
  box_add(row, e.columns, FALSE);
  box_add(row, e.unicode, FALSE);
  box_add(row, e.fence, FALSE);
  box_add(e.text_options, row, FALSE);
  e.wrapper = gtk_combo_box_text_new();
  const char *ids[] = {"none",          "star",        "star-filled",
                       "triple-quotes", "hash",        "slash",
                       "three-slashes", "dash",        "apostrophe",
                       "backticks",     "four-spaces", "semicolon"};
  const char *names[] = {"No comment wrapper",
                         "/* … */",
                         "/* * … */",
                         "Triple quotes",
                         "# hash",
                         "// slash",
                         "/// triple slash",
                         "-- dash",
                         "' apostrophe",
                         "``` backticks",
                         "Four-space indent",
                         "; semicolon"};
  for (int i = 0; i < 12; i++)
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(e.wrapper), ids[i], names[i]);
  gtk_combo_box_set_active(GTK_COMBO_BOX(e.wrapper), 0);
  box_add(e.text_options, e.wrapper, FALSE);
  box_add(e.text_options,
          label_new("Curves become character approximations; colors and fills "
                    "are omitted.",
                    "muted"),
          FALSE);
  box_add(options, e.text_options, FALSE);
  box_add(box, label_new("Your original drawing stays editable.", "muted"),
          FALSE);
  g_signal_connect(e.title, "changed", G_CALLBACK(export_refresh), &e);
  g_signal_connect(e.legend, "changed", G_CALLBACK(export_refresh), &e);
  g_signal_connect(e.frame, "toggled", G_CALLBACK(export_refresh), &e);
  g_signal_connect(e.scope, "changed", G_CALLBACK(export_refresh), &e);
  g_signal_connect(e.theme, "changed", G_CALLBACK(export_refresh), &e);
  g_signal_connect(e.background, "toggled", G_CALLBACK(export_refresh), &e);
  g_signal_connect(e.format, "changed", G_CALLBACK(export_refresh), &e);
  g_signal_connect(e.columns, "value-changed", G_CALLBACK(export_refresh), &e);
  g_signal_connect(e.unicode, "toggled", G_CALLBACK(export_refresh), &e);
  g_signal_connect(e.fence, "toggled", G_CALLBACK(export_refresh), &e);
  g_signal_connect(e.wrapper, "changed", G_CALLBACK(export_refresh), &e);
  gtk_widget_show_all(content);
  export_refresh(NULL, &e);
  gtk_widget_show(d);
  for (;;) {
    int result = gtk_dialog_run(GTK_DIALOG(d));
    if (result == 10) {
      gtk_combo_box_set_active(GTK_COMBO_BOX(e.format), 2);
      export_refresh(NULL, &e);
      if (e.cached)
        gtk_clipboard_set_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD),
                               e.cached, -1);
      continue;
    }
    if (result != GTK_RESPONSE_ACCEPT)
      break;
    const char *format = gtk_combo_box_get_active_id(GTK_COMBO_BOX(e.format));
    char *filename = g_strdup_printf("%s.%s", a->doc->name,
                                     !strcmp(format, "text") ? "txt" : format),
         *path = choose_path(a, "Export drawing", GTK_FILE_CHOOSER_ACTION_SAVE,
                             filename, NULL);
    g_free(filename);
    if (!path)
      continue;
    GError *error = NULL;
    gboolean ok;
    Doc view = export_view(&e);
    ExportOptions options = export_options(&e);
    if (gtk_combo_box_get_active(GTK_COMBO_BOX(e.scope)) == 1 &&
        !view.shapes->len) {
      g_ptr_array_unref(view.shapes);
      g_free(path);
      error_dialog(a, "Select objects before exporting a selection.");
      continue;
    }
    if (!strcmp(format, "text")) {
      export_refresh(NULL, &e);
      ok = e.cached && file_write_contents(path, a->doc->path, e.cached,
                                           strlen(e.cached), &error);
      if (!ok && !error)
        fail(&error, "Text export could not be generated");
    } else {
      ok = export_image_options(&view, path, &options, &error);
    }
    g_ptr_array_unref(view.shapes);
    if (ok && !strcmp(format, "png")) {
      guint32 width, height;
      if (export_png_size(path, &width, &height)) {
        char *message =
            g_strdup_printf("Exported PNG · %u × %u pixels", width, height);
        gtk_label_set_text(GTK_LABEL(a->status), message);
        g_free(message);
      }
    }
    g_free(path);
    if (ok)
      break;
    report_error(a, error);
  }
  g_free(e.cached);
  gtk_widget_destroy(d);
  app_schedule_cleanup(a);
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
    error_dialog(a, "The current drawing could not be saved. Fix its location "
                    "before switching.");
    return FALSE;
  }
  end_gesture(a);
  app_navigation_stop(a);
  scene_cache_free(a->scene);
  a->scene = NULL;
  doc_free(a->doc);
  a->doc = next;
  next->generation = ++a->next_generation;
  g_hash_table_remove_all(a->selection);
  bridge_changed(a->bridge, "document_changed", "human");
  save_settings(a);
  app_fit(a);
  return TRUE;
}
static char *ask_name(App *a, const char *title, const char *initial) {
  GtkWidget *d = gtk_dialog_new_with_buttons(
      title, GTK_WINDOW(a->window), GTK_DIALOG_MODAL, "Cancel",
      GTK_RESPONSE_CANCEL, "Done", GTK_RESPONSE_OK, NULL);
  GtkWidget *entry = gtk_entry_new();
  gtk_entry_set_max_length(GTK_ENTRY(entry), 128);
  gtk_entry_set_text(GTK_ENTRY(entry), initial);
  gtk_widget_set_margin_start(entry, 16);
  gtk_widget_set_margin_end(entry, 16);
  gtk_widget_set_margin_top(entry, 16);
  gtk_widget_set_margin_bottom(entry, 16);
  box_add(gtk_dialog_get_content_area(GTK_DIALOG(d)), entry, FALSE);
  gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
  gtk_dialog_set_default_response(GTK_DIALOG(d), GTK_RESPONSE_OK);
  gtk_widget_show_all(d);
  char *name = NULL;
  if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK) {
    name = g_strdup(gtk_entry_get_text(GTK_ENTRY(entry)));
    g_strstrip(name);
    if (!*name) {
      g_free(name);
      name = NULL;
    }
  }
  gtk_widget_destroy(d);
  return name;
}
static void open_doc(App *a, const char *path) {
  Doc *d = doc_new("Untitled");
  GError *error = NULL;
  if (!doc_load(d, path, &error)) {
    char *bak = g_strconcat(path, ".bak", NULL);
    if (g_file_test(bak, G_FILE_TEST_IS_REGULAR) &&
        confirm(a, "This drawing could not be opened. Recover its previous "
                   "saved version?")) {
      g_clear_error(&error);
      gboolean saved;
      doc_free(d);
      d = doc_recover(path, &saved, &error);
      if (d) {
        if (switch_doc(a, d)) {
          a->save_failed = !saved;
          app_refresh(a);
          if (error)
            report_error(a, error);
        } else
          g_clear_error(&error);
        g_free(bak);
        return;
      }
    }
    g_free(bak);
    doc_free(d);
    report_error(a, error);
    return;
  }
  switch_doc(a, d);
}
static GtkWidget *text_option(GtkWidget *grid, int row, const char *label,
                              const char *value) {
  GtkWidget *entry = gtk_entry_new();
  gtk_entry_set_text(GTK_ENTRY(entry), value);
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
  GtkWidget *combo = gtk_combo_box_text_new();
  char **values = g_strsplit(choices, " ", -1);
  for (int i = 0; values[i]; i++)
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), values[i], values[i]);
  g_strfreev(values);
  gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo), value);
  gtk_grid_attach(GTK_GRID(grid), label_new(label, NULL), 0, row, 1, 1);
  gtk_grid_attach(GTK_GRID(grid), combo, 1, row, 1, 1);
  return combo;
}
static void typography_dialog(App *a) {
  if (!g_hash_table_size(a->selection) || a->dragging)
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
  GtkWidget *d = gtk_dialog_new_with_buttons(
      "Text and fill", GTK_WINDOW(a->window), GTK_DIALOG_MODAL, "Cancel",
      GTK_RESPONSE_CANCEL, "Apply", GTK_RESPONSE_OK, NULL);
  GtkWidget *grid = gtk_grid_new();
  gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
  gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
  gtk_container_set_border_width(GTK_CONTAINER(grid), 16);
  GtkWidget *font = text_option(grid, 0, "Font family", s->font),
            *size = number_option(grid, 1, "Font size (points)", s->font_size,
                                  10, 200, 1),
            *weight = choice_option(grid, 2, "Weight",
                                    s->bold ? "bold" : "normal", "normal bold"),
            *color = text_option(grid, 3, "Label color / auto", s->text_color),
            *align = choice_option(grid, 4, "Alignment", s->align,
                                   "left center right"),
            *valign = choice_option(grid, 5, "Vertical alignment", s->valign,
                                    "top center bottom"),
            *padding = number_option(grid, 6, "Padding", s->padding, 0, 100, 1),
            *fit =
                choice_option(grid, 7, "Text fitting", s->fit, "shrink wrap"),
            *height = number_option(grid, 8, "Line height", s->line_height, .5,
                                    4, .1),
            *fill = text_option(grid, 9, "Fill color / none", s->fill),
            *opacity = number_option(grid, 10, "Fill opacity", s->fill_opacity,
                                     0, 1, .05);
  GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
  gtk_container_add(GTK_CONTAINER(scroll), grid);
  gtk_widget_set_size_request(scroll, 390, 400);
  box_add(gtk_dialog_get_content_area(GTK_DIALOG(d)), scroll, TRUE);
  gtk_widget_show_all(d);
  if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK) {
    JsonNode *changes = json_object_node();
    JsonObject *co = json_node_get_object(changes);
    json_object_set_string_member(co, "font",
                                  gtk_entry_get_text(GTK_ENTRY(font)));
    json_object_set_string_member(co, "text_color",
                                  gtk_entry_get_text(GTK_ENTRY(color)));
    if (strcmp(gtk_entry_get_text(GTK_ENTRY(fill)), s->fill))
      json_object_set_string_member(co, "fill",
                                    gtk_entry_get_text(GTK_ENTRY(fill)));
    json_object_set_boolean_member(
        co, "bold",
        !strcmp(gtk_combo_box_get_active_id(GTK_COMBO_BOX(weight)), "bold"));
    const char *keys[] = {"align", "valign", "fit"};
    GtkWidget *choices[] = {align, valign, fit};
    for (int i = 0; i < 3; i++)
      json_object_set_string_member(
          co, keys[i], gtk_combo_box_get_active_id(GTK_COMBO_BOX(choices[i])));
    const char *nk[] = {"font_size", "padding", "line_height", "fill_opacity"};
    GtkWidget *numbers[] = {size, padding, height, opacity};
    for (int i = 0; i < 4; i++)
      json_object_set_double_member(
          co, nk[i], gtk_spin_button_get_value(GTK_SPIN_BUTTON(numbers[i])));
    JsonArray *commands = commands_new();
    g_hash_table_iter_init(&it, a->selection);
    while (g_hash_table_iter_next(&it, &id, NULL)) {
      JsonNode *n = json_object_node();
      JsonObject *o = json_node_get_object(n);
      json_object_set_string_member(o, "op", "update");
      json_object_set_string_member(o, "id", id);
      json_object_set_member(o, "changes", json_node_copy(changes));
      commands_add(commands, n);
    }
    commit(a, commands);
    json_node_free(changes);
  }
  gtk_widget_destroy(d);
  g_hash_table_remove_all(a->locked);
  app_refresh(a);
}
static void original_icon(GtkButton *button, gpointer entry) {
  gtk_entry_set_text(GTK_ENTRY(entry), "original");
}
static gboolean gradient_eligible(Shape *s) {
  return strcmp(s->type, "vector") && strcmp(s->type, "text") &&
         strcmp(s->type, "line") && strcmp(s->type, "arrow") &&
         strcmp(s->type, "pen");
}
static void visual_dialog(App *a) {
  if (!g_hash_table_size(a->selection) || a->dragging)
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
  JsonNode *initial = shape_json(s);
  JsonObject *io = json_node_get_object(initial);
  GtkWidget *dialog = gtk_dialog_new_with_buttons(
      "Shape and paint", GTK_WINDOW(a->window), GTK_DIALOG_MODAL, "Cancel",
      GTK_RESPONSE_CANCEL, "Apply", GTK_RESPONSE_OK, NULL);
  GtkWidget *grid = gtk_grid_new();
  gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
  gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
  gtk_container_set_border_width(GTK_CONTAINER(grid), 16);
  GtkWidget *radius = number_option(
      grid, 0, "Corner radius (rectangles)",
      visual_radius(s->visual, !strcmp(s->type, "rounded") ? 16 : 0), 0, 10000,
      1);
  GtkWidget *alpha =
      number_option(grid, 1, "Fill opacity", s->fill_opacity, 0, 1, .05);
  GtkWidget *outline = number_option(
      grid, 2, "Outline opacity", visual_stroke_opacity(s->visual), 0, 1, .05);
  GtkWidget *icon = text_option(grid, 3, "Icon color / original",
                                jstr(io, "icon_color", "original"));
  GtkWidget *reset = gtk_button_new_with_label("Original icon colors");
  gtk_grid_attach(GTK_GRID(grid), reset, 1, 4, 1, 1);
  g_signal_connect(reset, "clicked", G_CALLBACK(original_icon), icon);
  GtkWidget *enabled =
      gtk_check_button_new_with_label("Linear gradient (filled shapes)");
  gtk_grid_attach(GTK_GRID(grid), enabled, 0, 5, 2, 1);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(enabled),
                               visual_has_gradient(s->visual));
  JsonObject *gradient =
      json_object_has_member(io, "fill_gradient")
          ? json_object_get_object_member(io, "fill_gradient")
          : NULL;
  JsonArray *stops =
      gradient ? json_object_get_array_member(gradient, "stops") : NULL;
  GtkWidget *angle = number_option(
      grid, 6, "Gradient angle (degrees)",
      gradient ? jnum(gradient, "angle", 180) : 180, -360000, 360000, 1);
  GtkWidget *count =
      number_option(grid, 7, "Number of stops",
                    stops ? json_array_get_length(stops) : 2, 2, 8, 1);
  GtkWidget *colors[8], *positions[8];
  for (int k = 0; k < 8; k++) {
    JsonObject *stop = stops && k < (int)json_array_get_length(stops)
                           ? json_array_get_object_element(stops, k)
                           : NULL;
    char *label = g_strdup_printf("Stop %d · color / alpha", k + 1);
    colors[k] = text_option(grid, 8 + 2 * k, label,
                            stop ? jstr(stop, "color", "#ffffff")
                            : k  ? "#000000"
                                 : "#ffffff");
    g_free(label);
    positions[k] = number_option(grid, 9 + 2 * k, "Position (%)",
                                 stop ? 100 * jnum(stop, "offset", 0)
                                 : k  ? 100
                                      : 0,
                                 0, 100, 1);
  }
  gtk_widget_set_name(radius, "visual-radius");
  gtk_widget_set_name(enabled, "visual-gradient");
  gtk_widget_set_name(icon, "visual-icon-color");
  gtk_widget_set_name(count, "visual-stop-count");
  GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
  gtk_container_add(GTK_CONTAINER(scroll), grid);
  gtk_widget_set_size_request(scroll, 440, 460);
  box_add(gtk_dialog_get_content_area(GTK_DIALOG(dialog)), scroll, TRUE);
  gtk_widget_show_all(dialog);
  while (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_OK) {
    gboolean use = gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(enabled)),
             valid = TRUE;
    JsonNode *gn = json_object_node();
    JsonObject *go = json_node_get_object(gn);
    JsonArray *sa = json_array_new();
    json_object_set_double_member(
        go, "angle", gtk_spin_button_get_value(GTK_SPIN_BUTTON(angle)));
    json_object_set_array_member(go, "stops", sa);
    double previous = -1;
    int total = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(count));
    for (int k = 0; k < total; k++) {
      const char *text = gtk_entry_get_text(GTK_ENTRY(colors[k]));
      VisualColor color;
      double offset =
          gtk_spin_button_get_value(GTK_SPIN_BUTTON(positions[k])) / 100;
      if (!visual_color_parse(text, &color) || offset < previous)
        valid = FALSE;
      previous = offset;
      JsonObject *stop = json_object_new();
      json_object_set_string_member(stop, "color", text);
      json_object_set_double_member(stop, "offset", offset);
      json_array_add_object_element(sa, stop);
    }
    const char *color = gtk_entry_get_text(GTK_ENTRY(icon));
    VisualColor parsed;
    if (strcmp(color, "original") && !visual_color_parse(color, &parsed))
      valid = FALSE;
    if (!valid && (use || strcmp(color, "original"))) {
      json_node_free(gn);
      error_dialog(a, "Use valid colors and increasing gradient positions.");
      continue;
    }
    JsonArray *cmds = commands_new();
    g_hash_table_iter_init(&it, a->selection);
    while (g_hash_table_iter_next(&it, &id, NULL)) {
      Shape *shape = doc_find(a->doc, id);
      if (!shape)
        continue;
      JsonNode *n = json_object_node();
      JsonObject *o = json_node_get_object(n), *changes = json_object_new();
      json_object_set_string_member(o, "op", "update");
      json_object_set_string_member(o, "id", id);
      json_object_set_object_member(o, "changes", changes);
      json_object_set_double_member(
          changes, "fill_opacity",
          gtk_spin_button_get_value(GTK_SPIN_BUTTON(alpha)));
      json_object_set_double_member(
          changes, "stroke_opacity",
          gtk_spin_button_get_value(GTK_SPIN_BUTTON(outline)));
      if (!strcmp(shape->type, "rectangle") || !strcmp(shape->type, "rounded"))
        json_object_set_double_member(
            changes, "corner_radius",
            gtk_spin_button_get_value(GTK_SPIN_BUTTON(radius)));
      if (!strcmp(shape->type, "vector"))
        json_object_set_string_member(changes, "icon_color", color);
      if (gradient_eligible(shape)) {
        if (use)
          json_object_set_member(changes, "fill_gradient", json_node_copy(gn));
        else
          json_object_set_null_member(changes, "fill_gradient");
      }
      commands_add(cmds, n);
    }
    json_node_free(gn);
    commit(a, cmds);
    break;
  }
  json_node_free(initial);
  gtk_widget_destroy(dialog);
  g_hash_table_remove_all(a->locked);
  app_refresh(a);
}
static void history_dialog(App *a) {
  GtkWidget *d = gtk_dialog_new_with_buttons(
      "Shared history", GTK_WINDOW(a->window), GTK_DIALOG_MODAL, "Close",
      GTK_RESPONSE_CLOSE, NULL);
  GtkWidget *view = gtk_text_view_new();
  gtk_text_view_set_editable(GTK_TEXT_VIEW(view), FALSE);
  GString *text = g_string_new(
      "Original transaction authors; undo/redo remains chronological.\n\n");
  GQueue *queues[] = {&a->doc->undo, &a->doc->redo};
  for (int k = 0; k < 2; k++)
    for (GList *l = queues[k]->tail; l; l = l->prev) {
      History *h = l->data;
      GDateTime *time = g_date_time_new_from_unix_local(h->timestamp / 1000000);
      char *stamp = g_date_time_format(time, "%H:%M:%S");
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
  gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)),
                           text->str, -1);
  g_string_free(text, TRUE);
  GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
  gtk_container_add(GTK_CONTAINER(scroll), view);
  gtk_widget_set_size_request(scroll, 550, 350);
  box_add(gtk_dialog_get_content_area(GTK_DIALOG(d)), scroll, TRUE);
  gtk_widget_show_all(d);
  gtk_dialog_run(GTK_DIALOG(d));
  gtk_widget_destroy(d);
}
static void action(App *a, const char *name) {
  if (a->playing && strcmp(name, "save"))
    return;
  if (!strcmp(name, "copy-svg")) {
    copy_svg_selection(a);
    return;
  }
  if (a->popover)
    gtk_widget_hide(a->popover);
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
  if (!strcmp(name, "visual")) {
    visual_dialog(a);
    return;
  }
  if (!strcmp(name, "typography")) {
    typography_dialog(a);
    return;
  }
  if (!strcmp(name, "history")) {
    history_dialog(a);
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
  } else if (!strcmp(name, "save")) {
    if (!app_save(a))
      error_dialog(a, "The drawing could not be saved. Use Save as to choose "
                      "another location.");
  } else if (!strcmp(name, "new")) {
    Doc *d = doc_new("Untitled");
    char *path = data_path();
    GError *e = NULL;
    if (doc_lock(d, path, &e)) {
      d->dirty = TRUE;
      if (doc_save(d, &e))
        switch_doc(a, d);
      else {
        doc_free(d);
        report_error(a, e);
      }
    } else {
      doc_free(d);
      report_error(a, e);
    }
    g_free(path);
  } else if (!strcmp(name, "open")) {
    char *p = choose_path(a, "Open drawing", GTK_FILE_CHOOSER_ACTION_OPEN, NULL,
                          NULL);
    if (p) {
      open_doc(a, p);
      g_free(p);
    }
  } else if (!strcmp(name, "saveas") || !strcmp(name, "duplicate")) {
    GError *e = NULL;
    char *folder = drawing_save_folder(a->doc, &e);
    if (!folder) {
      report_error(a, e);
      return;
    }
    char *p =
        choose_path(a, "Save editable drawing", GTK_FILE_CHOOSER_ACTION_SAVE,
                    "drawing.ldv.json", folder);
    g_free(folder);
    if (!p)
      return;
    if (a->doc->path && !strcmp(p, a->doc->path)) {
      app_save(a);
      g_free(p);
      return;
    }
    /* Finish the old-path writer before save-as releases its document lock.
     * A failed old-path write must still allow recovery at the new location. */
    if (a->saving) {
      if (a->saving->timer)
        g_source_remove(a->saving->timer);
      finish_save(a, TRUE);
    }
    if (doc_save_as(a->doc, p, &e)) {
      a->doc->generation = ++a->next_generation;
      a->save_failed = FALSE;
      if (a->save_timer) {
        g_source_remove(a->save_timer);
        a->save_timer = 0;
      }
      bridge_changed(a->bridge, "document_changed", "human");
      save_settings(a);
      app_refresh(a);
    } else
      report_error(a, e);
    g_free(p);
  } else if (!strcmp(name, "rename")) {
    char *s = ask_name(a, "Drawing name", a->doc->name);
    if (s) {
      g_free(a->doc->name);
      a->doc->name = s;
      a->doc->rev++;
      a->doc->dirty = TRUE;
      app_changed(a, "human");
    }
  } else if (!strcmp(name, "clear")) {
    if (a->doc->shapes->len &&
        confirm(a, "Clear this drawing? You can undo this action.")) {
      g_hash_table_remove_all(a->selection);
      for (guint i = 0; i < a->doc->shapes->len; i++)
        selection_add(a, ((Shape *)g_ptr_array_index(a->doc->shapes, i))->id);
      delete_selection(a);
    }
  } else if (!strcmp(name, "export"))
    export_dialog(a);
  else if (!strcmp(name, "fit"))
    app_fit(a);
  else if (!strcmp(name, "reset"))
    zoom_at(a, 1, a->width / 2., a->height / 2.);
  else if (!strcmp(name, "in"))
    zoom_at(a, a->zoom * 1.2, a->width / 2., a->height / 2.);
  else if (!strcmp(name, "out"))
    zoom_at(a, a->zoom / 1.2, a->width / 2., a->height / 2.);
  else if (!strcmp(name, "help")) {
    GtkWidget *d = gtk_message_dialog_new(
        GTK_WINDOW(a->window), GTK_DIALOG_MODAL, GTK_MESSAGE_INFO,
        GTK_BUTTONS_CLOSE,
        "Tools: V select · R rectangle · C ellipse · A arrow\nL line · P pen · "
        "T text · E erase\n\nShift: square/circle or constrained "
        "line\nDouble-click a shape, or Enter: edit its label\nDrag corner "
        "handles: resize\nCtrl+C / X / V: copy / cut / paste\n"
        "Ctrl+Shift+C: copy SVG for Figma Design (outlined labels)\nCtrl+D: "
        "duplicate · Ctrl+G / Shift+G: group / ungroup\nDelete: remove · "
        "Arrows: nudge · Shift: 10 units\nCtrl+Z / Shift+Z: undo / redo "
        "(shared history)\nSpace+drag / middle drag: pan · wheel: "
        "pan\nCtrl+wheel or + / −: zoom · 0: reset · 1: fit\nCtrl+N / O / S / "
        "E: new / open / save / export\nCtrl+\\: show / hide toolbar\nEsc: "
        "cancel gesture or "
        "deselect\n\nLocal agents can connect through the built-in "
        "bridge.\nEach agent transaction is one shared undo step.");
    gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
  } else if (!strcmp(name, "quit"))
    gtk_window_close(GTK_WINDOW(a->window));
}
static void clicked(GtkButton *button, gpointer data) {
  App *a = data;
  const char *tool = g_object_get_data(G_OBJECT(button), "tool"),
             *act = g_object_get_data(G_OBJECT(button), "action");
  if (tool) {
    set_tool(a, tool);
    GtkWidget *pop = g_object_get_data(G_OBJECT(button), "popover");
    if (pop)
      gtk_widget_hide(pop);
  } else if (act)
    action(a, act);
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
static gboolean icon_draw(GtkWidget *w, cairo_t *c, gpointer data) {
  const char *type = data;
  cairo_set_source_rgb(c, .69, .76, .85);
  cairo_set_line_width(c, 1.7);
  cairo_set_line_join(c, CAIRO_LINE_JOIN_ROUND);
  cairo_set_line_cap(c, CAIRO_LINE_CAP_ROUND);
  if (!strcmp(type, "select")) {
    cairo_move_to(c, 6, 3);
    cairo_line_to(c, 21, 13);
    cairo_line_to(c, 13, 14);
    cairo_line_to(c, 9, 22);
    cairo_close_path(c);
  } else if (!strcmp(type, "text")) {
    cairo_move_to(c, 5, 5);
    cairo_line_to(c, 21, 5);
    cairo_move_to(c, 13, 5);
    cairo_line_to(c, 13, 22);
    cairo_move_to(c, 8, 22);
    cairo_line_to(c, 18, 22);
  } else if (!strcmp(type, "pen")) {
    cairo_move_to(c, 4, 22);
    cairo_line_to(c, 7, 15);
    cairo_line_to(c, 18, 4);
    cairo_line_to(c, 23, 9);
    cairo_line_to(c, 12, 20);
    cairo_close_path(c);
  } else if (!strcmp(type, "erase")) {
    cairo_move_to(c, 4, 14);
    cairo_line_to(c, 14, 4);
    cairo_line_to(c, 23, 13);
    cairo_line_to(c, 14, 22);
    cairo_line_to(c, 11, 22);
    cairo_close_path(c);
    cairo_move_to(c, 8, 10);
    cairo_line_to(c, 18, 18);
  } else {
    Shape *s = shape_new(type, 4, 5, 19, 16);
    Doc *d = doc_new("icon");
    if (!strcmp(type, "line") || !strcmp(type, "arrow")) {
      s->y = 21;
      s->h = -16;
    }
    draw_shape(c, d, s);
    shape_free(s);
    doc_free(d);
  }
  cairo_stroke(c);
  return FALSE;
}
static GtkWidget *tool_button(App *a, const char *name, const char *tool,
                              const char *tip) {
  GtkWidget *b = gtk_button_new(),
            *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3),
            *icon = gtk_drawing_area_new();
  gtk_widget_set_size_request(icon, 27, 27);
  gtk_widget_set_halign(icon, GTK_ALIGN_CENTER);
  g_signal_connect(icon, "draw", G_CALLBACK(icon_draw), (gpointer)tool);
  box_add(box, icon, FALSE);
  GtkWidget *caption = gtk_label_new(name);
  box_add(box, caption, FALSE);
  g_object_set_data(G_OBJECT(b), "caption", caption);
  gtk_container_add(GTK_CONTAINER(b), box);
  gtk_style_context_add_class(gtk_widget_get_style_context(b), "tool");
  gtk_widget_set_tooltip_text(b, tip);
  g_object_set_data(G_OBJECT(b), "tool", (gpointer)tool);
  g_signal_connect(b, "clicked", G_CALLBACK(clicked), a);
  return b;
}
static void style_apply(App *a, const char *key, const char *value,
                        double number, gboolean boolean) {
  if (a->syncing)
    return;
  JsonArray *cmds = commands_new();
  GHashTableIter it;
  gpointer id;
  g_hash_table_iter_init(&it, a->selection);
  while (g_hash_table_iter_next(&it, &id, NULL)) {
    JsonNode *n = json_object_node(), *ch = json_object_node();
    JsonObject *o = json_node_get_object(n), *co = json_node_get_object(ch);
    json_object_set_string_member(o, "op", "update");
    json_object_set_string_member(o, "id", id);
    if (value)
      json_object_set_string_member(co, key, value);
    else if (!strcmp(key, "width"))
      json_object_set_double_member(co, key, number);
    else
      json_object_set_boolean_member(co, key, boolean);
    json_object_set_member(o, "changes", ch);
    commands_add(cmds, n);
  }
  if (json_array_get_length(cmds))
    commit(a, cmds);
  else
    json_array_unref(cmds);
}
static void color_clicked(GtkButton *b, gpointer data) {
  App *a = data;
  const char *c = g_object_get_data(G_OBJECT(b), "color");
  g_free(a->stroke);
  a->stroke = g_strdup(c);
  style_apply(a, "stroke", c, 0, FALSE);
}
static void fill_clicked(GtkButton *b, gpointer data) {
  App *a = data;
  gboolean tinted = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "tinted"));
  g_free(a->fill);
  a->fill = g_strdup(tinted ? a->stroke : "none");
  style_apply(a, "fill", a->fill, 0, FALSE);
}
static void width_clicked(GtkButton *b, gpointer data) {
  App *a = data;
  a->line_width = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "width"));
  style_apply(a, "width", NULL, a->line_width, FALSE);
}
static void dashed_clicked(GtkButton *b, gpointer data) {
  App *a = data;
  a->dashed = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "dashed"));
  style_apply(a, "dashed", NULL, 0, a->dashed);
}
static void style_sync(App *a) {
  Shape *s = selected_one(a);
  if (!s || !a->appearance)
    return;
  a->syncing = TRUE;
  g_free(a->stroke);
  a->stroke = g_strdup(s->stroke);
  g_free(a->fill);
  a->fill = g_strdup(s->fill);
  a->line_width = s->width;
  a->dashed = s->dashed;
  GList *children = gtk_container_get_children(GTK_CONTAINER(a->appearance));
  for (GList *l = children; l; l = l->next) {
    if (GTK_IS_BOX(l->data)) {
      GList *buttons = gtk_container_get_children(GTK_CONTAINER(l->data));
      for (GList *k = buttons; k; k = k->next) {
        GtkWidget *b = k->data;
        const char *color = g_object_get_data(G_OBJECT(b), "color");
        gboolean active = color ? !strcmp(color, s->stroke) : FALSE;
        if (g_object_get_data(G_OBJECT(b), "isfill"))
          active = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "tinted"))
                       ? strcmp(s->fill, "none") != 0
                       : !strcmp(s->fill, "none");
        if (g_object_get_data(G_OBJECT(b), "width"))
          active = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "width")) ==
                   s->width;
        if (g_object_get_data(G_OBJECT(b), "isdash"))
          active = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "dashed")) ==
                   s->dashed;
        GtkStyleContext *ctx = gtk_widget_get_style_context(b);
        if (active)
          gtk_style_context_add_class(ctx, "active");
        else
          gtk_style_context_remove_class(ctx, "active");
      }
      g_list_free(buttons);
    }
  }
  g_list_free(children);
  a->syncing = FALSE;
}
static GtkWidget *appearance(App *a) {
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
  gtk_widget_set_size_request(box, 218, -1);
  gtk_style_context_add_class(gtk_widget_get_style_context(box), "appearance");
  box_add(box, label_new("Appearance", "heading"), FALSE);
  box_add(box, label_new("Outline color", NULL), FALSE);
  GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 5);
  for (int i = 0; i < 5; i++) {
    GtkWidget *b = gtk_button_new();
    GtkWidget *dot = gtk_label_new("●");
    char *markup = g_strdup_printf(
        "<span foreground='%s' size='19000'>●</span>", palette[i]);
    gtk_label_set_markup(GTK_LABEL(dot), markup);
    g_free(markup);
    gtk_container_add(GTK_CONTAINER(b), dot);
    gtk_widget_set_tooltip_text(b, palette[i]);
    g_object_set_data(G_OBJECT(b), "color", (gpointer)palette[i]);
    g_signal_connect(b, "clicked", G_CALLBACK(color_clicked), a);
    box_add(row, b, TRUE);
  }
  box_add(box, row, FALSE);
  box_add(box, label_new("Fill", NULL), FALSE);
  row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  for (int i = 0; i < 2; i++) {
    GtkWidget *b = gtk_button_new_with_label(i ? "Tinted" : "None");
    g_object_set_data(G_OBJECT(b), "isfill", GINT_TO_POINTER(1));
    g_object_set_data(G_OBJECT(b), "tinted", GINT_TO_POINTER(i));
    g_signal_connect(b, "clicked", G_CALLBACK(fill_clicked), a);
    box_add(row, b, TRUE);
  }
  box_add(box, row, FALSE);
  box_add(box, label_new("Line thickness", NULL), FALSE);
  row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  for (int i = 1; i <= 4; i *= 2) {
    char *s = g_strdup_printf("%d px", i);
    GtkWidget *b = gtk_button_new_with_label(s);
    g_free(s);
    g_object_set_data(G_OBJECT(b), "width", GINT_TO_POINTER(i));
    g_signal_connect(b, "clicked", G_CALLBACK(width_clicked), a);
    box_add(row, b, TRUE);
  }
  box_add(box, row, FALSE);
  box_add(box, label_new("Line style", NULL), FALSE);
  row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  for (int i = 0; i < 2; i++) {
    GtkWidget *b = gtk_button_new_with_label(i ? "Dashed" : "Solid");
    g_object_set_data(G_OBJECT(b), "isdash", GINT_TO_POINTER(1));
    g_object_set_data(G_OBJECT(b), "dashed", GINT_TO_POINTER(i));
    g_signal_connect(b, "clicked", G_CALLBACK(dashed_clicked), a);
    box_add(row, b, TRUE);
  }
  box_add(box, row, FALSE);
  box_add(box,
          button(a, "Text and fill…", "typography",
                 "Typography, label color, padding, and opacity"),
          FALSE);
  box_add(box,
          button(a, "Shape and paint…", "visual",
                 "Corner radius, gradients, opacity, and icon colors"),
          FALSE);
  box_add(box, label_new("Changes apply to selected shapes.", "muted"), FALSE);
  return box;
}
static void grid_changed(GtkToggleButton *b, gpointer data) {
  App *a = data;
  a->grid = gtk_toggle_button_get_active(b);
  save_settings(a);
  app_refresh(a);
}
static void snap_changed(GtkToggleButton *b, gpointer data) {
  App *a = data;
  a->snap = gtk_toggle_button_get_active(b);
  save_settings(a);
}
static GtkWidget *settings_popover(App *a, GtkWidget *anchor) {
  GtkWidget *p = gtk_popover_new(anchor),
            *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
  gtk_container_set_border_width(GTK_CONTAINER(box), 16);
  box_add(box, label_new("Canvas", "heading"), FALSE);
  GtkWidget *b = gtk_check_button_new_with_label("Show dot grid");
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(b), a->grid);
  g_signal_connect(b, "toggled", G_CALLBACK(grid_changed), a);
  box_add(box, b, FALSE);
  b = gtk_check_button_new_with_label("Snap to grid (24 units)");
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(b), a->snap);
  g_signal_connect(b, "toggled", G_CALLBACK(snap_changed), a);
  box_add(box, b, FALSE);
  box_add(box, button(a, "Fit drawing", "fit", NULL), FALSE);
  gtk_container_add(GTK_CONTAINER(p), box);
  gtk_widget_show_all(box);
  return p;
}
static void recent_clicked(GtkButton *b, gpointer data) {
  App *a = data;
  if (a->popover)
    gtk_widget_hide(a->popover);
  open_doc(a, g_object_get_data(G_OBJECT(b), "path"));
}
/* Our serialized header precedes objects. Read only that header for the menu.
 */
static char *drawing_title(const char *path, const char *fallback) {
  char header[4097];
  FILE *file = fopen(path, "r");
  if (!file)
    return g_strdup(fallback);
  size_t len = fread(header, 1, sizeof(header) - 1, file);
  fclose(file);
  header[len] = 0;
  char *key = strstr(header, "\"name\""),
       *start = key ? strchr(key, ':') : NULL;
  if (!start)
    return g_strdup(fallback);
  start++;
  while (g_ascii_isspace(*start))
    start++;
  if (*start != '"')
    return g_strdup(fallback);
  gboolean escaped = FALSE;
  for (char *end = start + 1; *end; end++) {
    if (!escaped && *end == '"') {
      char *token = g_strndup(start, end - start + 1);
      JsonNode *value = json_parse(token, NULL);
      g_free(token);
      char *title = value && JSON_NODE_HOLDS_VALUE(value) &&
                            json_node_get_value_type(value) == G_TYPE_STRING
                        ? g_strdup(json_node_get_string(value))
                        : g_strdup(fallback);
      if (value)
        json_node_free(value);
      return title;
    }
    escaped = !escaped && *end == '\\';
  }
  return g_strdup(fallback);
}
static void menu_recent_refresh(GtkWidget *popover, gpointer data) {
  App *a = data;
  GtkWidget *box = g_object_get_data(G_OBJECT(popover), "recent-list");
  GList *children = gtk_container_get_children(GTK_CONTAINER(box));
  for (GList *l = children; l; l = l->next)
    gtk_widget_destroy(l->data);
  g_list_free(children);
  char *dir =
      g_build_filename(g_get_user_data_dir(), LD_STORAGE_ID, "drawings", NULL);
  GDir *gd = g_dir_open(dir, 0, NULL);
  if (gd) {
    box_add(box, gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE);
    box_add(box, label_new("Recent drawings", "muted"), FALSE);
    const char *name;
    int count = 0;
    while ((name = g_dir_read_name(gd)) && count < 8)
      if (g_str_has_suffix(name, ".ldv.json")) {
        char *path = g_build_filename(dir, name, NULL);
        char *title = drawing_title(path, name);
        GtkWidget *b = gtk_button_new_with_label(title);
        g_object_set_data_full(G_OBJECT(b), "path", path, g_free);
        g_signal_connect(b, "clicked", G_CALLBACK(recent_clicked), a);
        box_add(box, b, FALSE);
        g_free(title);
        count++;
      }
    g_dir_close(gd);
  }
  g_free(dir);
  gtk_widget_show_all(box);
}
static GtkWidget *menu_popover(App *a, GtkWidget *anchor) {
  GtkWidget *p = gtk_popover_new(anchor),
            *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
  gtk_container_set_border_width(GTK_CONTAINER(box), 12);
  const char *names[] = {"New drawing",   "Open…",   "Save",
                         "Save as…",      "Rename…", "Duplicate…",
                         "Clear drawing", "Export…", "Copy as SVG",
                         "Help",          "Quit"},
             *acts[] = {"new",      "open",      "save",  "saveas",
                        "rename",   "duplicate", "clear", "export",
                        "copy-svg", "help",      "quit"};
  for (guint i = 0; i < G_N_ELEMENTS(names); i++)
    box_add(box, button(a, names[i], acts[i], NULL), FALSE);
  box_add(box, button(a, "Shared history…", "history", NULL), FALSE);
  GtkWidget *recent = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
  box_add(box, recent, FALSE);
  g_object_set_data(G_OBJECT(p), "recent-list", recent);
  GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER,
                                 GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(scroll), 230);
  gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), 520);
  gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll),
                                                   TRUE);
  gtk_container_add(GTK_CONTAINER(scroll), box);
  gtk_container_add(GTK_CONTAINER(p), scroll);
  g_signal_connect(p, "show", G_CALLBACK(menu_recent_refresh), a);
  gtk_widget_show_all(scroll);
  a->popover = p;
  return p;
}
static gboolean closing(GtkWidget *w, GdkEvent *event, gpointer data) {
  App *a = data;
  if (a->dragging)
    end_gesture(a);
  if (!app_save(a)) {
    if (!confirm(a, "Saving failed. Close anyway and discard unsaved changes?"))
      return TRUE;
  }
  save_settings(a);
  gtk_main_quit();
  return TRUE;
}
static gboolean first_fit(gpointer data) {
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
          g_timeout_add((3000000 - age) / 1000 + 1, presence_expired, a);
      return G_SOURCE_REMOVE;
    }
  }
  gtk_widget_queue_draw(a->area);
  return G_SOURCE_REMOVE;
}
static void responsive(GtkWidget *widget, GtkAllocation *allocation,
                       gpointer data) {
  App *a = data;
  if (a->width != allocation->width || a->height != allocation->height) {
    a->width = allocation->width;
    a->height = allocation->height;
    prototype_resize(a);
  }
  int available = allocation->width - 128;
  int mode = allocation->width < 650 ? 3
             : available < 820       ? 2
             : available < 1080      ? 1
                                     : 0;
  if (a->compact == mode)
    return;
  a->compact = mode;
  gtk_widget_set_halign(a->toolbar,
                        mode == 3 ? GTK_ALIGN_START : GTK_ALIGN_CENTER);
  gtk_widget_set_margin_start(a->toolbar, mode == 3 ? 8 : 64);
  GtkStyleContext *context = gtk_widget_get_style_context(a->toolbar);
  if (mode)
    gtk_style_context_add_class(context, "compact");
  else
    gtk_style_context_remove_class(context, "compact");
  GList *children = gtk_container_get_children(GTK_CONTAINER(a->toolbar));
  for (GList *l = children; l; l = l->next) {
    GtkWidget *b = l->data,
              *caption = g_object_get_data(G_OBJECT(b), "caption");
    if (caption)
      gtk_widget_set_visible(caption, !mode);
    const char *tool = g_object_get_data(G_OBJECT(b), "tool");
    if (tool && strcmp(tool, "select"))
      gtk_widget_set_visible(b, mode < 3);
    const char *act = g_object_get_data(G_OBJECT(b), "action");
    if (act && (!strcmp(act, "redo") || !strcmp(act, "help") ||
                !strcmp(act, "export")))
      gtk_widget_set_visible(b, mode < 2);
    if (g_object_get_data(G_OBJECT(b), "shapes"))
      gtk_button_set_label(GTK_BUTTON(b), mode == 3 ? "Tools ▾" : "Shapes ▾");
  }
  g_list_free(children);
}

/* Only strict connector startup writes here. The parent owns the read end;
 * cancellation can close it at any time, so this editor ignores SIGPIPE. */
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
  char *json = json_string(n, FALSE), *line = g_strconcat(json, "\n", NULL);
  gsize len = strlen(line), sent = 0;
  while (sent < len) {
    ssize_t count = write(STDOUT_FILENO, line + sent, len - sent);
    if (count < 0 && errno == EINTR)
      continue;
    if (count <= 0)
      break;
    sent += count;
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
static int app_run_full(int argc, char **argv, const char *path,
                        const char *new_name, gboolean strict) {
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
    if (!gtk_init_check(&argc, &argv)) {
      open_startup_report(
          "DISPLAY_UNAVAILABLE: Cannot connect to the desktop display");
      doc_free(opened);
      return 1;
    }
  } else
    gtk_init(&argc, &argv);
  g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme",
               TRUE, "gtk-enable-animations", FALSE, NULL);
  GtkCssProvider *provider = gtk_css_provider_new();
  gtk_css_provider_load_from_data(provider, css, -1, NULL);
  gtk_style_context_add_provider_for_screen(
      gdk_screen_get_default(), GTK_STYLE_PROVIDER(provider),
      GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  g_object_unref(provider);
  App a = {0};
  a.opening = strict;
  guint sigterm = 0, sigint = 0;
  guint fit_timer = 0;
  int exit_code = 0;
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
  char *settings = NULL,
       *initial = path ? g_canonicalize_filename(path, NULL) : NULL;
  if (g_file_get_contents(a.settings_path, &settings, NULL, NULL)) {
    JsonNode *n = json_parse(settings, NULL);
    if (n && JSON_NODE_HOLDS_OBJECT(n)) {
      JsonObject *o = json_node_get_object(n);
      a.grid = jbool(o, "grid", TRUE);
      a.snap = jbool(o, "snap", FALSE);
      a.toolbar_hidden = jbool(o, "toolbar_hidden", FALSE);
      if (!initial && !new_name && *jstr(o, "last", ""))
        initial = g_strdup(jstr(o, "last", ""));
    }
    if (n)
      json_node_free(n);
    g_free(settings);
  }
  a.doc = opened ? opened : doc_new(new_name ? new_name : "Untitled");
  GError *startup_error = NULL;
  if (!strict && initial && g_file_test(initial, G_FILE_TEST_EXISTS)) {
    if (!doc_load(a.doc, initial, &startup_error)) {
      char *bak = g_strconcat(initial, ".bak", NULL);
      if (g_file_test(bak, G_FILE_TEST_IS_REGULAR)) {
        GError *e = NULL;
        gboolean saved;
        Doc *recovered = doc_recover(initial, &saved, &e);
        if (recovered) {
          doc_free(a.doc);
          a.doc = recovered;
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
  a.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
  g_object_set_data(G_OBJECT(a.window), "ld-app", &a);
  gtk_window_set_default_size(GTK_WINDOW(a.window), 1280, 800);
  gtk_widget_set_size_request(a.window, 640, 480);
  gtk_window_set_title(GTK_WINDOW(a.window), "SideSketch");
  app_icon(&a);
  a.title_label = gtk_header_bar_new();
  gtk_header_bar_set_show_close_button(GTK_HEADER_BAR(a.title_label), FALSE);
  chrome_controls(&a);
  gtk_window_set_titlebar(GTK_WINDOW(a.window), a.title_label);
  GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0),
            *workspace = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0),
            *overlay = gtk_overlay_new();
  gtk_container_add(GTK_CONTAINER(a.window), root);
  box_add(root, workspace, TRUE);
  a.area = gtk_drawing_area_new();
  app_navigation_init(&a);
  gtk_widget_set_can_focus(a.area, TRUE);
  gtk_widget_set_hexpand(a.area, TRUE);
  gtk_widget_set_vexpand(a.area, TRUE);
  gtk_widget_add_events(a.area, GDK_BUTTON_PRESS_MASK |
                                    GDK_BUTTON_RELEASE_MASK |
                                    GDK_POINTER_MOTION_MASK | GDK_SCROLL_MASK |
                                    GDK_SMOOTH_SCROLL_MASK);
  gtk_container_add(GTK_CONTAINER(overlay), a.area);
  navigator_create(&a, workspace);
  box_add(workspace, overlay, TRUE);
  frame_ui_create(&a);
  prototype_create(&a, overlay);
  a.toolbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 3);
  gtk_style_context_add_class(gtk_widget_get_style_context(a.toolbar),
                              "toolbar");
  gtk_widget_set_halign(a.toolbar, GTK_ALIGN_CENTER);
  gtk_widget_set_valign(a.toolbar, GTK_ALIGN_START);
  gtk_widget_set_margin_top(a.toolbar, 20);
  gtk_widget_set_margin_start(a.toolbar, 64);
  gtk_widget_set_margin_end(a.toolbar, 64);
  GtkWidget *menu = gtk_menu_button_new();
  gtk_button_set_label(GTK_BUTTON(menu), "☰");
  gtk_widget_set_tooltip_text(menu, "Drawings and files");
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(menu), menu_popover(&a, menu));
  box_add(a.toolbar, menu, FALSE);
  box_add(a.toolbar, tool_button(&a, "Select", "select", "Select and move (V)"),
          FALSE);
  GtkWidget *shapes = gtk_menu_button_new();
  g_object_set_data(G_OBJECT(shapes), "shapes", GINT_TO_POINTER(1));
  gtk_button_set_label(GTK_BUTTON(shapes), "Shapes ▾");
  gtk_widget_set_tooltip_text(shapes, "Drawing shapes and tools");
  GtkWidget *pop = gtk_popover_new(shapes),
            *list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
  gtk_container_set_border_width(GTK_CONTAINER(list), 10);
  const char *types[] = {"rectangle", "rounded", "ellipse", "triangle",
                         "diamond",   "hexagon", "arrow",   "line",
                         "pen",       "text",    "erase"},
             *names[] = {
                 "Rectangle  R", "Rounded rectangle", "Circle / ellipse  C",
                 "Triangle",     "Diamond",           "Hexagon",
                 "Arrow  A",     "Line  L",           "Pen  P",
                 "Text  T",      "Erase  E"};
  for (guint i = 0; i < G_N_ELEMENTS(types); i++) {
    GtkWidget *b = gtk_button_new_with_label(names[i]);
    g_object_set_data(G_OBJECT(b), "tool", (gpointer)types[i]);
    g_object_set_data(G_OBJECT(b), "popover", pop);
    g_signal_connect(b, "clicked", G_CALLBACK(clicked), &a);
    box_add(list, b, FALSE);
  }
  gtk_container_add(GTK_CONTAINER(pop), list);
  gtk_widget_show_all(list);
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(shapes), pop);
  box_add(a.toolbar, shapes, FALSE);
  box_add(a.toolbar,
          tool_button(&a, "Circle", "ellipse",
                      "Ellipse (C); hold Shift for a circle"),
          FALSE);
  box_add(
      a.toolbar,
      tool_button(&a, "Arrow", "arrow", "Arrow (A); F toggles elbow routing"),
      FALSE);
  box_add(a.toolbar,
          tool_button(&a, "Line", "line", "Line (L); F toggles elbow routing"),
          FALSE);
  box_add(a.toolbar, tool_button(&a, "Pen", "pen", "Freehand drawing (P)"),
          FALSE);
  box_add(a.toolbar,
          tool_button(&a, "Text", "text",
                      "Text (T); click a shape to edit its label"),
          FALSE);
  box_add(
      a.toolbar,
      tool_button(&a, "Erase", "erase", "Erase whole objects or strokes (E)"),
      FALSE);
  box_add(a.toolbar, gtk_separator_new(GTK_ORIENTATION_VERTICAL), FALSE);
  box_add(a.toolbar, button(&a, "↶", "undo", "Undo (Ctrl+Z)"), FALSE);
  box_add(a.toolbar, button(&a, "↷", "redo", "Redo (Ctrl+Shift+Z)"), FALSE);
  GtkWidget *exp =
      button(&a, "Export", "export", "Export SVG, PNG, or text (Ctrl+E)");
  gtk_style_context_add_class(gtk_widget_get_style_context(exp), "primary");
  box_add(a.toolbar, exp, FALSE);
  GtkWidget *settings_button = gtk_menu_button_new();
  gtk_button_set_label(GTK_BUTTON(settings_button), "⚙");
  gtk_widget_set_tooltip_text(settings_button, "Canvas settings");
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(settings_button),
                              settings_popover(&a, settings_button));
  box_add(a.toolbar, settings_button, FALSE);
  box_add(a.toolbar, button(&a, "?", "help", "Help and keyboard shortcuts"),
          FALSE);
  gtk_widget_show_all(a.toolbar);
  gtk_widget_set_no_show_all(a.toolbar, TRUE);
  gtk_overlay_add_overlay(GTK_OVERLAY(overlay), a.toolbar);
  a.toolbar_toggle = button(&a, NULL, "toggle-toolbar", NULL);
  gtk_widget_set_size_request(a.toolbar_toggle, 40, 40);
  gtk_widget_set_halign(a.toolbar_toggle, GTK_ALIGN_END);
  gtk_widget_set_valign(a.toolbar_toggle, GTK_ALIGN_START);
  gtk_widget_set_margin_top(a.toolbar_toggle, 20);
  gtk_widget_set_margin_end(a.toolbar_toggle, 12);
  gtk_overlay_add_overlay(GTK_OVERLAY(overlay), a.toolbar_toggle);
  a.appearance = appearance(&a);
  gtk_widget_set_halign(a.appearance, GTK_ALIGN_START);
  gtk_widget_set_valign(a.appearance, GTK_ALIGN_START);
  gtk_widget_set_margin_start(a.appearance, 18);
  gtk_widget_set_margin_top(a.appearance, 115);
  gtk_overlay_add_overlay(GTK_OVERLAY(overlay), a.appearance);
  gtk_widget_show_all(a.appearance);
  gtk_widget_set_no_show_all(a.appearance, TRUE);
  gtk_widget_hide(a.appearance);
  GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_style_context_add_class(gtk_widget_get_style_context(bar), "status");
  a.status = label_new("", NULL);
  gtk_label_set_ellipsize(GTK_LABEL(a.status), PANGO_ELLIPSIZE_END);
  box_add(bar, a.status, TRUE);
  a.html_status = gtk_menu_button_new();
  gtk_button_set_label(GTK_BUTTON(a.html_status), "HTML page");
  gtk_widget_set_no_show_all(a.html_status, TRUE);
  GtkWidget *html_popover = gtk_popover_new(a.html_status),
            *html_actions = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_container_set_border_width(GTK_CONTAINER(html_actions), 12);
  box_add(html_actions,
          label_new("Canvas revisions pause HTML replacement.", "muted"),
          FALSE);
  box_add(html_actions, button(&a, "Select page", "html-select", NULL), FALSE);
  box_add(html_actions,
          button(&a, "Keep shapes, detach HTML", "html-detach", NULL), FALSE);
  gtk_container_add(GTK_CONTAINER(html_popover), html_actions);
  gtk_widget_show_all(html_actions);
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(a.html_status), html_popover);
  box_add(bar, a.html_status, FALSE);
  box_add(bar, button(&a, "−", "out", "Zoom out"), FALSE);
  a.zoom_label = gtk_label_new("100%");
  gtk_widget_set_size_request(a.zoom_label, 55, -1);
  box_add(bar, a.zoom_label, FALSE);
  box_add(bar, button(&a, "+", "in", "Zoom in"), FALSE);
  box_add(bar, button(&a, "Reset", "reset", "Reset zoom (0)"), FALSE);
  box_add(bar, button(&a, "Fit drawing", "fit", "Fit drawing (1)"), FALSE);
  box_add(root, bar, FALSE);
  g_signal_connect(a.area, "draw", G_CALLBACK(draw), &a);
  g_signal_connect(a.area, "size-allocate", G_CALLBACK(responsive), &a);
  g_signal_connect(a.area, "button-press-event", G_CALLBACK(button_press), &a);
  g_signal_connect(a.area, "button-release-event", G_CALLBACK(button_release),
                   &a);
  g_signal_connect(a.area, "motion-notify-event", G_CALLBACK(motion), &a);
  g_signal_connect(a.area, "scroll-event", G_CALLBACK(scroll), &a);
  g_signal_connect(a.window, "key-press-event", G_CALLBACK(key_press), &a);
  g_signal_connect(a.window, "key-release-event", G_CALLBACK(key_release), &a);
  g_signal_connect(a.window, "focus-out-event", G_CALLBACK(focus_out), &a);
  g_signal_connect(a.window, "delete-event", G_CALLBACK(closing), &a);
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
  gtk_widget_show_all(a.window);
  toolbar_sync(&a);
  gtk_widget_hide(a.appearance);
  app_refresh(&a);
  gtk_widget_grab_focus(a.area);
  fit_timer = g_timeout_add(100, strict ? open_startup_ready : first_fit, &a);
  sigterm = g_unix_signal_add(SIGTERM, signal_quit, &a);
  sigint = g_unix_signal_add(SIGINT, signal_quit, &a);
  if (startup_error)
    report_error(&a, startup_error);
  if (bridge_error)
    report_error(&a, bridge_error);
  save_settings(&a);
  gtk_main();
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
  prototype_free(&a);
  bridge_stop(a.bridge);
  scene_cache_free(a.scene);
  a.bridge = NULL;
  navigator_free(&a);
  gtk_widget_destroy(a.window);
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
