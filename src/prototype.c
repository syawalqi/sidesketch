#include "ui_internal.h"
#include <math.h>
#include <string.h>

typedef struct {
  char *screen;
  double scroll;
} Visit;

struct Prototype {
  App *app;
  GtkWidget *toggle;
  GtkWidget *play_btn;
  GtkWidget *inspector;
  GtkWidget *controls;
  GtkWidget *title;
  GtkWidget *back;
  GtkWidget *scrollbar;
  GtkWidget *interaction_win;
  GtkAdjustment *adjustment;
  char *active;
  char *start;
  char *link_source;
  char *pressed;
  double scroll;
  double zoom;
  double px;
  double py;
  double link_x;
  double link_y;
  double press_x;
  double press_y;
  GHashTable *hidden;
  GHashTable *selection;
  GQueue history;
  guint64 preview_revision;
  gboolean toolbar_hidden;
  gboolean sidebar;
  gboolean editing;
  gboolean syncing;
  gboolean hand;
};

static Shape *selected_shape(App *a) {
  if (!a || !a->doc || !a->selection || g_hash_table_size(a->selection) != 1)
    return NULL;
  GHashTableIter it;
  gpointer id;
  g_hash_table_iter_init(&it, a->selection);
  return g_hash_table_iter_next(&it, &id, NULL) ? doc_find(a->doc, id) : NULL;
}

static void visit_free(Visit *v) {
  g_free(v->screen);
  g_free(v);
}

static void history_clear(Prototype *p) {
  g_queue_clear_full(&p->history, (GDestroyNotify)visit_free);
}

const char *prototype_active(App *a) {
  return a && a->playing && a->prototype && a->prototype->active
             ? a->prototype->active
             : "";
}

guint64 prototype_revision(App *a) {
  return a && a->prototype ? a->prototype->preview_revision : 0;
}

gboolean prototype_can_go_back(App *a) {
  return a && a->playing && a->prototype &&
         !g_queue_is_empty(&a->prototype->history);
}

gboolean prototype_busy(App *a) {
  if (!a)
    return FALSE;
  Prototype *p = a->prototype;
  return a->dragging || a->panning ||
         (a->locked && g_hash_table_size(a->locked) > 0) ||
         ui_inspector_has_pending(a) ||
         (p && (p->pressed != NULL || p->interaction_win != NULL ||
                p->link_source != NULL));
}

static void layout(App *a) {
  Prototype *p = a->prototype;
  Shape *s = doc_find(a->doc, p->active);
  if (!s)
    return;
  a->zoom = MIN(1., MAX(1, a->width - 48) / s->w);
  double page = MAX(1, a->height - 80) / a->zoom;
  p->scroll = CLAMP(p->scroll, 0, MAX(0, s->h - page));
  a->pan_x = a->width / 2. - (s->x + s->w / 2) * a->zoom;
  a->pan_y = 56 - (s->y + p->scroll) * a->zoom;
  p->syncing = TRUE;
  if (gtk_adjustment_get_value(p->adjustment) != p->scroll ||
      gtk_adjustment_get_upper(p->adjustment) != MAX(page, s->h) ||
      gtk_adjustment_get_page_size(p->adjustment) != page ||
      gtk_adjustment_get_step_increment(p->adjustment) != 40 / a->zoom ||
      gtk_adjustment_get_page_increment(p->adjustment) != page * .9)
    gtk_adjustment_configure(p->adjustment, p->scroll, 0, MAX(page, s->h),
                             40 / a->zoom, page * .9, page);
  p->syncing = FALSE;
  gtk_widget_set_visible(p->scrollbar, s->h > page);
}

static void go(App *a, const char *screen, double scroll, gboolean remember) {
  Prototype *p = a->prototype;
  Shape *target = doc_find(a->doc, screen);
  if (!shape_is_frame(target))
    return;
  if (remember) {
    Visit *visit = g_new0(Visit, 1);
    visit->screen = g_strdup(p->active);
    visit->scroll = p->scroll;
    g_queue_push_tail(&p->history, visit);
    if (p->history.length > 100)
      visit_free(g_queue_pop_head(&p->history));
  }
  g_free(p->active);
  p->active = g_strdup(screen);
  p->scroll = scroll;
  g_clear_pointer(&p->pressed, g_free);
  g_hash_table_remove_all(p->hidden);
  for (guint i = 0; i < a->doc->shapes->len; i++) {
    Shape *s = a->doc->shapes->pdata[i];
    if (strcmp(s->id, screen) && strcmp(s->screen, screen))
      g_hash_table_add(p->hidden,
                       s->id); /* borrowed while preview blocks edits */
  }
  gtk_label_set_text(GTK_LABEL(p->title),
                     *target->label ? target->label : "Screen");
  gtk_widget_set_sensitive(p->back, !g_queue_is_empty(&p->history));
  p->preview_revision++;
  layout(a);
  app_navigation_changed(a);
  app_refresh(a);
}

static gboolean prototype_activate_shape(App *a, Shape *s, gboolean *changed,
                                         GError **error) {
  Prototype *p = a ? a->prototype : NULL;
  if (changed)
    *changed = FALSE;
  if (!p || !a->playing || !s || !*s->action)
    return fail(error, "Control has no authored interaction");
  if (!strcmp(s->action, "back")) {
    if (g_queue_is_empty(&p->history))
      return TRUE;
    prototype_back(a);
    if (changed)
      *changed = TRUE;
    return TRUE;
  }
  if (!strcmp(s->action, "navigate")) {
    Shape *target = doc_find(a->doc, s->target);
    if (!shape_is_frame(target))
      return fail(error, "Interaction destination is not a frame: %s",
                  s->target);
    go(a, s->target, 0, TRUE);
    if (changed)
      *changed = TRUE;
    return TRUE;
  }
  return fail(error, "Unsupported control interaction: %s", s->action);
}

void prototype_back(App *a) {
  Prototype *p = a ? a->prototype : NULL;
  if (!a || !a->playing || !p || g_queue_is_empty(&p->history))
    return;
  Visit *v = g_queue_pop_tail(&p->history);
  go(a, v->screen, v->scroll, FALSE);
  visit_free(v);
}

void prototype_restart(App *a) {
  Prototype *p = a ? a->prototype : NULL;
  if (!a || !a->playing || !p)
    return;
  history_clear(p);
  go(a, p->start, 0, FALSE);
}

static void editor_controls(App *a, gboolean enabled) {
  Prototype *p = a->prototype;
  ui_shell_set_controls_sensitive(a, enabled);
  if (p && p->play_btn)
    gtk_widget_set_sensitive(p->play_btn, enabled);
}

static Shape *prototype_resolve_default_start(App *a) {
  Shape *start = selected_shape(a), *first = NULL, *marked = NULL;
  for (guint i = 0; i < a->doc->shapes->len; i++) {
    Shape *s = a->doc->shapes->pdata[i];
    if (!shape_is_frame(s))
      continue;
    if (!first)
      first = s;
    if (s->prototype_start)
      marked = s;
  }
  if (!shape_is_frame(start))
    start = marked ? marked : first;
  return start;
}

static gboolean prototype_enter(App *a, Shape *start) {
  Prototype *p = a ? a->prototype : NULL;
  if (!p || !a->doc || !shape_is_frame(start) || a->playing)
    return FALSE;
  p->zoom = a->zoom;
  p->px = a->pan_x;
  p->py = a->pan_y;
  p->toolbar_hidden = a->toolbar_hidden;
  p->sidebar = navigator_visible(a);
  p->editing = a->prototype_editing;
  p->selection = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  GHashTableIter it;
  gpointer id;
  g_hash_table_iter_init(&it, a->selection);
  while (g_hash_table_iter_next(&it, &id, NULL))
    g_hash_table_add(p->selection, g_strdup(id));
  g_hash_table_remove_all(a->selection);
  g_free(p->start);
  p->start = g_strdup(start->id);
  a->playing = TRUE;
  editor_controls(a, FALSE);
  a->space = FALSE;
  ui_shell_prototype_enter(a);
  gtk_widget_set_visible(p->inspector, FALSE);
  gtk_widget_set_visible(p->controls, TRUE);
  go(a, p->start, 0, FALSE);
  if (a->area)
    gtk_widget_grab_focus(a->area);
  return TRUE;
}

gboolean prototype_play(App *a) {
  Prototype *p = a ? a->prototype : NULL;
  if (!p || !a->doc || a->playing || prototype_busy(a))
    return FALSE;
  Shape *start = prototype_resolve_default_start(a);
  if (!start) {
    if (a->status)
      gtk_label_set_text(GTK_LABEL(a->status),
                         "Create a screen frame before playing a prototype.");
    return FALSE;
  }
  return prototype_enter(a, start);
}

gboolean prototype_start_frame(App *a, const char *frame_id, gboolean *changed,
                               GError **error) {
  if (changed)
    *changed = FALSE;
  Prototype *p = a ? a->prototype : NULL;
  if (!p || !a->doc)
    return fail(error, "Prototype preview is unavailable");
  if (prototype_busy(a))
    return fail(error,
                "BUSY: finish the active gesture, modal edit, or pointer "
                "activation before starting preview");
  if (a->playing)
    return fail(error,
                "CONFLICT: prototype preview is already active; exit_preview "
                "before starting again");
  Shape *start = NULL;
  if (frame_id) {
    if (!*frame_id)
      return fail(error, "frame_id must not be empty");
    start = doc_find(a->doc, frame_id);
    if (!shape_is_frame(start))
      return fail(error, "Frame not found: %s", frame_id);
  } else {
    start = prototype_resolve_default_start(a);
    if (!start)
      return fail(error, "Create a screen frame before playing a prototype");
  }
  app_reveal_editor(a, FALSE);
  if (!prototype_enter(a, start))
    return fail(error, "Could not enter prototype preview");
  if (changed)
    *changed = TRUE;
  return TRUE;
}

gboolean prototype_activate_control(App *a, const char *control_id,
                                    guint64 expected_preview_rev,
                                    gboolean *changed, GError **error) {
  if (changed)
    *changed = FALSE;
  Prototype *p = a ? a->prototype : NULL;
  if (!p || !a->doc)
    return fail(error, "Prototype preview is unavailable");
  if (prototype_busy(a))
    return fail(error,
                "BUSY: finish the active gesture, modal edit, or pointer "
                "activation before activating a preview control");
  if (!a->playing || !p->active)
    return fail(error, "CONFLICT: prototype preview is not active");
  if (expected_preview_rev != p->preview_revision)
    return fail(error,
                "CONFLICT: preview_revision mismatch (expected %" G_GUINT64_FORMAT
                ", current %" G_GUINT64_FORMAT "); inspect_canvas to refresh",
                expected_preview_rev, p->preview_revision);
  if (!control_id || !*control_id)
    return fail(error, "control_id must not be empty");
  Shape *s = doc_find(a->doc, control_id);
  if (!s)
    return fail(error, "Object not found: %s", control_id);
  if (shape_is_frame(s) || strcmp(s->screen, p->active) != 0)
    return fail(error, "Control %s is not on the active screen %s", control_id,
                p->active);
  if (!*s->action)
    return fail(error, "Control %s has no authored interaction", control_id);
  return prototype_activate_shape(a, s, changed, error);
}

gboolean prototype_back_checked(App *a, guint64 expected_preview_rev,
                                gboolean *changed, GError **error) {
  if (changed)
    *changed = FALSE;
  Prototype *p = a ? a->prototype : NULL;
  if (!p || !a->doc)
    return fail(error, "Prototype preview is unavailable");
  if (prototype_busy(a))
    return fail(error,
                "BUSY: finish the active gesture, modal edit, or pointer "
                "activation before navigating back");
  if (!a->playing || !p->active)
    return fail(error, "CONFLICT: prototype preview is not active");
  if (expected_preview_rev != p->preview_revision)
    return fail(error,
                "CONFLICT: preview_revision mismatch (expected %" G_GUINT64_FORMAT
                ", current %" G_GUINT64_FORMAT "); inspect_canvas to refresh",
                expected_preview_rev, p->preview_revision);
  if (g_queue_is_empty(&p->history))
    return TRUE;
  prototype_back(a);
  if (changed)
    *changed = TRUE;
  return TRUE;
}

gboolean prototype_exit_checked(App *a, guint64 expected_preview_rev,
                                gboolean *changed, GError **error) {
  if (changed)
    *changed = FALSE;
  Prototype *p = a ? a->prototype : NULL;
  if (!p || !a->doc)
    return fail(error, "Prototype preview is unavailable");
  if (prototype_busy(a))
    return fail(error,
                "BUSY: finish the active gesture, modal edit, or pointer "
                "activation before exiting preview");
  if (!a->playing || !p->active)
    return fail(error, "CONFLICT: prototype preview is not active");
  if (expected_preview_rev != p->preview_revision)
    return fail(error,
                "CONFLICT: preview_revision mismatch (expected %" G_GUINT64_FORMAT
                ", current %" G_GUINT64_FORMAT "); inspect_canvas to refresh",
                expected_preview_rev, p->preview_revision);
  prototype_exit(a);
  if (changed)
    *changed = TRUE;
  return TRUE;
}

static void cursor(App *a, gboolean hand) {
  Prototype *p = a->prototype;
  if (!p || p->hand == hand)
    return;
  p->hand = hand;
  if (a->area)
    gtk_widget_set_cursor_from_name(a->area, hand ? "pointer" : NULL);
}

void prototype_exit(App *a) {
  Prototype *p = a ? a->prototype : NULL;
  if (!p || !a->playing)
    return;
  a->playing = FALSE;
  editor_controls(a, TRUE);
  app_navigation_stop(a);
  a->zoom = p->zoom;
  a->pan_x = p->px;
  a->pan_y = p->py;
  g_hash_table_remove_all(a->selection);
  if (p->selection && a->doc) {
    GHashTableIter it;
    gpointer id;
    g_hash_table_iter_init(&it, p->selection);
    while (g_hash_table_iter_next(&it, &id, NULL))
      if (doc_find(a->doc, id))
        g_hash_table_add(a->selection, g_strdup(id));
  }
  g_clear_pointer(&p->selection, g_hash_table_unref);
  g_hash_table_remove_all(p->hidden);
  history_clear(p);
  g_clear_pointer(&p->active, g_free);
  g_clear_pointer(&p->start, g_free);
  g_clear_pointer(&p->pressed, g_free);
  p->preview_revision++;
  gtk_widget_set_visible(p->controls, FALSE);
  gtk_widget_set_visible(p->scrollbar, FALSE);
  gtk_widget_set_visible(p->inspector, p->editing);
  ui_shell_prototype_exit(a);
  cursor(a, FALSE);
  app_refresh(a);
  if (a->area)
    gtk_widget_grab_focus(a->area);
}

static Shape *action_at(App *a, double sx, double sy) {
  Prototype *p = a->prototype;
  Shape *frame = doc_find(a->doc, p->active);
  double x = (sx - a->pan_x) / a->zoom, y = (sy - a->pan_y) / a->zoom;
  if (!frame || x < frame->x || x > frame->x + frame->w || y < frame->y ||
      y > frame->y + frame->h || sy < 56 || sy > a->height - 24)
    return NULL;
  GPtrArray *near = scene_cache_query(a->scene, a->doc, x - 1, y - 1, 2, 2);
  Shape *found = NULL;
  for (gint i = (gint)near->len - 1; i >= 0; i--) {
    Shape *s = near->pdata[i];
    if (*s->action && !strcmp(s->screen, p->active) &&
        shape_hit(a->doc, s, x, y, 0)) {
      found = s;
      break;
    }
  }
  g_ptr_array_unref(near);
  return found;
}

static void link_handle(App *a, Shape *s, double *x, double *y) {
  *x = (s->x + s->w) * a->zoom + a->pan_x + 14;
  *y = (s->y + s->h / 2) * a->zoom + a->pan_y;
}

void prototype_cancel_link(App *a) {
  if (a && a->prototype)
    g_clear_pointer(&a->prototype->link_source, g_free);
}

static gboolean set_action(App *a, const char *id, const char *action,
                           const char *target) {
  JsonArray *commands = commands_new();
  JsonObject *o = json_object_new(), *changes = json_object_new();
  json_object_set_string_member(o, "op", "update");
  json_object_set_string_member(o, "id", id);
  if (*action) {
    JsonObject *io = json_object_new();
    json_object_set_string_member(io, "action", action);
    if (*target)
      json_object_set_string_member(io, "target", target);
    json_object_set_object_member(changes, "interaction", io);
  } else {
    json_object_set_null_member(changes, "interaction");
  }
  json_object_set_object_member(o, "changes", changes);
  json_array_add_object_element(commands, o);
  GError *error = NULL;
  gboolean ok = app_apply(a, commands, "human", &error);
  if (error) {
    if (a->status)
      gtk_label_set_text(GTK_LABEL(a->status), error->message);
    g_error_free(error);
  }
  json_array_unref(commands);
  return ok;
}

gboolean prototype_press(App *a, const UiPointerEvent *ev) {
  Prototype *p = a ? a->prototype : NULL;
  if (!p || !a->doc || !ev)
    return FALSE;
  if (a->playing) {
    g_clear_pointer(&p->pressed, g_free);
    Shape *s = ev->button == 1 ? action_at(a, ev->x, ev->y) : NULL;
    if (s)
      p->pressed = g_strdup(s->id);
    p->press_x = ev->x;
    p->press_y = ev->y;
    return TRUE;
  }
  Shape *s = selected_shape(a);
  if (!a->prototype_editing || a->dragging || ev->button != 1 || !s ||
      !*s->screen)
    return FALSE;
  double x, y;
  link_handle(a, s, &x, &y);
  if (hypot(ev->x - x, ev->y - y) > 10)
    return FALSE;
  p->link_source = g_strdup(s->id);
  p->link_x = ev->x;
  p->link_y = ev->y;
  a->dragging = TRUE;
  a->drag_kind = 5;
  g_hash_table_add(a->locked, g_strdup(s->id));
  app_refresh(a);
  return TRUE;
}

gboolean prototype_motion(App *a, const UiPointerEvent *ev) {
  Prototype *p = a ? a->prototype : NULL;
  if (!p || !a->doc || !ev)
    return FALSE;
  if (a->playing) {
    cursor(a, action_at(a, ev->x, ev->y) != NULL);
    return TRUE;
  }
  if (!p->link_source)
    return FALSE;
  p->link_x = ev->x;
  p->link_y = ev->y;
  if (a->area)
    gtk_widget_queue_draw(a->area);
  return TRUE;
}

gboolean prototype_release(App *a, const UiPointerEvent *ev) {
  Prototype *p = a ? a->prototype : NULL;
  if (!p || !a->doc || !ev)
    return FALSE;
  if (a->playing) {
    Shape *s = ev->button == 1 && hypot(ev->x - p->press_x, ev->y - p->press_y) < 6
                   ? action_at(a, ev->x, ev->y)
                   : NULL;
    if (s && !g_strcmp0(s->id, p->pressed)) {
      g_clear_pointer(&p->pressed, g_free);
      prototype_activate_shape(a, s, NULL, NULL);
    } else {
      g_clear_pointer(&p->pressed, g_free);
    }
    return TRUE;
  }
  if (!p->link_source)
    return FALSE;
  Shape *frame = frame_at(a->doc, (ev->x - a->pan_x) / a->zoom,
                          (ev->y - a->pan_y) / a->zoom);
  char *source = g_steal_pointer(&p->link_source);
  char *target = frame ? g_strdup(frame->id) : NULL;
  a->dragging = FALSE;
  a->drag_kind = 0;
  g_hash_table_remove_all(a->locked);
  if (target)
    set_action(a, source, "navigate", target);
  g_free(source);
  g_free(target);
  app_refresh(a);
  return TRUE;
}

static void scroll_to(App *a, double value) {
  Prototype *p = a->prototype;
  g_clear_pointer(&p->pressed, g_free);
  double old = p->scroll;
  p->scroll = value;
  layout(a);
  if (old != p->scroll) {
    app_navigation_changed(a);
    if (a->area)
      gtk_widget_queue_draw(a->area);
  }
}

gboolean prototype_scroll(App *a, const UiScrollEvent *ev) {
  if (!a || !a->playing || !a->prototype || !ev)
    return FALSE;
  double step = ev->is_surface ? ev->dy / 24.0 : ev->dy;
  scroll_to(a, a->prototype->scroll + step * 40 / a->zoom);
  return TRUE;
}

gboolean prototype_key(App *a, const UiKeyEvent *ev) {
  if (!a || !a->playing || !ev)
    return FALSE;
  guint key = gdk_keyval_to_lower(ev->keyval);
  GtkWidget *focus = a->window ? gtk_window_get_focus(GTK_WINDOW(a->window))
                               : NULL;
  if (key == GDK_KEY_Tab || key == GDK_KEY_ISO_Left_Tab ||
      (focus && focus != a->area &&
       (key == GDK_KEY_Return || key == GDK_KEY_KP_Enter ||
        key == GDK_KEY_space)))
    return FALSE; /* GTK owns keyboard activation of preview controls. */
  if ((ev->state & GDK_CONTROL_MASK) && key == GDK_KEY_s &&
      !(ev->state & GDK_SHIFT_MASK)) {
    app_save(a);
    return TRUE;
  }
  if ((ev->state & GDK_CONTROL_MASK) && key == GDK_KEY_q) {
    if (a->window)
      gtk_window_close(GTK_WINDOW(a->window));
    return TRUE;
  }
  if (key == GDK_KEY_Escape)
    prototype_exit(a);
  else if (key == GDK_KEY_BackSpace ||
           ((ev->state & GDK_ALT_MASK) && key == GDK_KEY_Left))
    prototype_back(a);
  else if (key == GDK_KEY_r && !(ev->state & GDK_CONTROL_MASK))
    prototype_restart(a);
  else if (key == GDK_KEY_Home)
    scroll_to(a, 0);
  else if (key == GDK_KEY_End)
    scroll_to(a, G_MAXDOUBLE);
  else if (key == GDK_KEY_Down || key == GDK_KEY_Page_Down ||
           key == GDK_KEY_space)
    scroll_to(a, a->prototype->scroll +
                     (key == GDK_KEY_Down ? 40 : a->height * .9) / a->zoom);
  else if (key == GDK_KEY_Up || key == GDK_KEY_Page_Up)
    scroll_to(a, a->prototype->scroll -
                     (key == GDK_KEY_Up ? 40 : a->height * .9) / a->zoom);
  return TRUE;
}

void prototype_resize(App *a) {
  if (!a || !a->playing || !a->prototype)
    return;
  layout(a);
  app_navigation_changed(a);
}

gboolean prototype_draw(App *a, cairo_t *cr) {
  if (!a || !a->playing || !a->prototype || !a->doc)
    return FALSE;
  gboolean light = ui_theme_is_light(a);
  if (a->scene)
    scene_cache_set_light(a->scene, light);
  Shape *s = doc_find(a->doc, a->prototype->active);
  if (light)
    cairo_set_source_rgb(cr, .84, .85, .82);
  else
    cairo_set_source_rgb(cr, .085, .092, .096);
  cairo_paint(cr);
  if (s) {
    cairo_save(cr);
    cairo_rectangle(cr, 24, 56, MAX(1, a->width - 48),
                    MAX(1, a->height - 80));
    cairo_clip(cr);
    cairo_rectangle(cr, s->x * a->zoom + a->pan_x, s->y * a->zoom + a->pan_y,
                    s->w * a->zoom, s->h * a->zoom);
    cairo_clip(cr);
    scene_cache_paint(a->scene, cr, a->doc, a->prototype->hidden, a->zoom,
                      a->pan_x, a->pan_y, a->width, a->height,
                      app_navigation_approximate(a), FALSE);
    cairo_restore(cr);
  }
  app_navigation_schedule(a);
  return TRUE;
}

void prototype_overlay(App *a, cairo_t *cr) {
  if (!a || !a->prototype_editing || a->playing || !a->prototype || !a->doc)
    return;
  Shape *s = selected_shape(a);
  if (!s || !*s->screen)
    return;
  if (a->drag_shapes)
    for (guint i = 0; i < a->drag_shapes->len; i++) {
      Shape *moving = a->drag_shapes->pdata[i];
      if (!strcmp(moving->id, s->id)) {
        s = moving;
        break;
      }
    }
  double x, y;
  link_handle(a, s, &x, &y);
  Prototype *p = a->prototype;
  Shape *target = *s->target ? doc_find(a->doc, s->target) : NULL;
  if (ui_theme_is_light(a))
    cairo_set_source_rgb(cr, .32, .42, .47);
  else
    cairo_set_source_rgb(cr, .62, .69, .73);
  cairo_set_line_width(cr, 2);
  if (p->link_source || target) {
    double tx = p->link_source ? p->link_x : target->x * a->zoom + a->pan_x;
    double ty = p->link_source
                    ? p->link_y
                    : (target->y + target->h / 2) * a->zoom + a->pan_y;
    cairo_move_to(cr, x, y);
    cairo_curve_to(cr, x + 60, y, tx - 60, ty, tx, ty);
    cairo_stroke(cr);
    cairo_move_to(cr, tx - 8, ty - 5);
    cairo_line_to(cr, tx, ty);
    cairo_line_to(cr, tx - 8, ty + 5);
    cairo_stroke(cr);
  }
  cairo_arc(cr, x, y, 6, 0, 2 * G_PI);
  cairo_fill(cr);
}

typedef struct {
  App *app;
  guint64 doc_generation;
  char *shape_id;
  GtkWidget *win;
  GtkWidget *dropdown;
  GPtrArray *values;
} InteractionState;

static void on_interaction_destroy(GtkWidget *w, gpointer data) {
  InteractionState *st = data;
  App *a = st->app;
  if (a && a->prototype && a->prototype->interaction_win == w)
    a->prototype->interaction_win = NULL;
  if (a && a->doc && a->doc->generation == st->doc_generation && a->locked)
    g_hash_table_remove_all(a->locked);
  g_free(st->shape_id);
  if (st->values)
    g_ptr_array_free(st->values, TRUE);
  g_free(st);
}

static gboolean on_interaction_key(GtkEventControllerKey *ctrl, guint keyval,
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

static void on_interaction_cancel(GtkButton *b, gpointer data) {
  (void)b;
  if (data)
    gtk_window_destroy(GTK_WINDOW(data));
}

static void on_interaction_apply(GtkButton *b, gpointer data) {
  (void)b;
  InteractionState *st = data;
  App *a = st->app;
  if (a && a->doc && a->doc->generation == st->doc_generation && !a->playing &&
      !a->dragging && st->values) {
    guint sel = gtk_drop_down_get_selected(GTK_DROP_DOWN(st->dropdown));
    if (sel < st->values->len) {
      const char *value = g_ptr_array_index(st->values, sel);
      if (value) {
        g_hash_table_remove_all(a->locked);
        set_action(a, st->shape_id,
                   g_str_has_prefix(value, "navigate:") ? "navigate"
                   : !strcmp(value, "back")             ? "back"
                                                        : "",
                   g_str_has_prefix(value, "navigate:") ? value + 9 : "");
      }
    }
  }
  gtk_window_destroy(GTK_WINDOW(st->win));
}

static void edit_interaction(App *a) {
  Shape *s = selected_shape(a);
  if (!s || !*s->screen || a->dragging) {
    if (a->status)
      gtk_label_set_text(GTK_LABEL(a->status),
                         "Select one object inside a screen to connect it.");
    return;
  }
  Prototype *p = a->prototype;
  if (p->interaction_win)
    gtk_window_destroy(GTK_WINDOW(p->interaction_win));

  GPtrArray *labels = g_ptr_array_new_with_free_func(g_free);
  GPtrArray *values = g_ptr_array_new_with_free_func(g_free);
  g_ptr_array_add(labels, g_strdup("No interaction"));
  g_ptr_array_add(values, g_strdup("none"));
  g_ptr_array_add(labels, g_strdup("Go back"));
  g_ptr_array_add(values, g_strdup("back"));
  for (guint i = 0; i < a->doc->shapes->len; i++) {
    Shape *f = a->doc->shapes->pdata[i];
    if (!shape_is_frame(f))
      continue;
    g_ptr_array_add(labels,
                    g_strdup_printf("Navigate to %s · %.12s", f->label, f->id));
    g_ptr_array_add(values, g_strconcat("navigate:", f->id, NULL));
  }
  g_ptr_array_add(labels, NULL);

  char *active = !strcmp(s->action, "navigate")
                     ? g_strconcat("navigate:", s->target, NULL)
                     : g_strdup(*s->action ? s->action : "none");
  guint sel = 0;
  for (guint i = 0; i < values->len; i++) {
    if (!strcmp(g_ptr_array_index(values, i), active)) {
      sel = i;
      break;
    }
  }
  g_free(active);

  InteractionState *st = g_new0(InteractionState, 1);
  st->app = a;
  st->doc_generation = a->doc->generation;
  st->shape_id = g_strdup(s->id);
  st->values = values;

  GtkWidget *win = gtk_window_new();
  st->win = win;
  p->interaction_win = win;
  gtk_window_set_title(GTK_WINDOW(win), "Click interaction");
  if (a->window)
    gtk_window_set_transient_for(GTK_WINDOW(win), GTK_WINDOW(a->window));
  gtk_window_set_modal(GTK_WINDOW(win), TRUE);
  gtk_window_set_destroy_with_parent(GTK_WINDOW(win), TRUE);
  gtk_window_set_default_size(GTK_WINDOW(win), 340, 150);

  GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  GtkWidget *body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_widget_set_margin_start(body, 16);
  gtk_widget_set_margin_end(body, 16);
  gtk_widget_set_margin_top(body, 16);
  gtk_widget_set_margin_bottom(body, 16);
  gtk_widget_set_vexpand(body, TRUE);
  st->dropdown =
      gtk_drop_down_new_from_strings((const char *const *)labels->pdata);
  gtk_drop_down_set_selected(GTK_DROP_DOWN(st->dropdown), sel);
  g_ptr_array_free(labels, TRUE);
  gtk_box_append(GTK_BOX(body), st->dropdown);
  gtk_box_append(GTK_BOX(outer), body);

  GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_set_halign(actions, GTK_ALIGN_END);
  gtk_widget_set_margin_start(actions, 16);
  gtk_widget_set_margin_end(actions, 16);
  gtk_widget_set_margin_top(actions, 10);
  gtk_widget_set_margin_bottom(actions, 14);
  GtkWidget *cancel = gtk_button_new_with_label("Cancel");
  g_signal_connect(cancel, "clicked", G_CALLBACK(on_interaction_cancel), win);
  gtk_box_append(GTK_BOX(actions), cancel);
  GtkWidget *apply = gtk_button_new_with_label("Apply");
  gtk_widget_add_css_class(apply, "suggested-action");
  g_signal_connect(apply, "clicked", G_CALLBACK(on_interaction_apply), st);
  gtk_box_append(GTK_BOX(actions), apply);
  gtk_window_set_default_widget(GTK_WINDOW(win), apply);

  gtk_box_append(GTK_BOX(outer), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
  gtk_box_append(GTK_BOX(outer), actions);
  gtk_window_set_child(GTK_WINDOW(win), outer);

  GtkEventController *keys = gtk_event_controller_key_new();
  gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
  g_signal_connect(keys, "key-pressed", G_CALLBACK(on_interaction_key), win);
  gtk_widget_add_controller(win, keys);

  g_hash_table_add(a->locked, g_strdup(st->shape_id));
  g_signal_connect(win, "destroy", G_CALLBACK(on_interaction_destroy), st);
  gtk_window_present(GTK_WINDOW(win));
}

void prototype_edit_interaction(App *a) {
  if (!a || !a->prototype || a->playing || a->dragging ||
      g_hash_table_size(a->locked))
    return;
  edit_interaction(a);
}

void prototype_set_start(App *a) {
  if (!a || !a->doc || a->playing || a->dragging ||
      g_hash_table_size(a->locked))
    return;
  Shape *s = selected_shape(a);
  if (!shape_is_frame(s))
    s = shape_screen(a->doc, s);
  if (!s)
    return;
  JsonArray *commands = commands_new();
  for (guint i = 0; i < a->doc->shapes->len; i++) {
    Shape *f = a->doc->shapes->pdata[i];
    if (!shape_is_frame(f) || f->prototype_start == (f == s))
      continue;
    Shape *copy = shape_clone(f);
    copy->prototype_start = f == s;
    commands_add(commands, command_update(copy));
    shape_free(copy);
  }
  GError *error = NULL;
  if (!app_apply(a, commands, "human", &error)) {
    if (a->status)
      gtk_label_set_text(GTK_LABEL(a->status), error->message);
    g_error_free(error);
  }
  json_array_unref(commands);
}

static void clicked(GtkButton *b, gpointer data) {
  App *a = data;
  int op = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "prototype-action"));
  if (op == 1)
    prototype_play(a);
  else if (op == 2)
    prototype_back(a);
  else if (op == 3)
    prototype_restart(a);
  else if (op == 4)
    prototype_exit(a);
  else if (!a->playing && op == 5)
    edit_interaction(a);
  else if (!a->playing && op == 6)
    prototype_set_start(a);
}

static GtkWidget *button(App *a, const char *label, int op) {
  GtkWidget *b = gtk_button_new_with_label(label);
  g_object_set_data(G_OBJECT(b), "prototype-action", GINT_TO_POINTER(op));
  g_signal_connect(b, "clicked", G_CALLBACK(clicked), a);
  return b;
}

static void toggled(GtkToggleButton *b, gpointer data) {
  App *a = data;
  Prototype *p = a->prototype;
  if (!p || p->syncing)
    return;
  if (a->playing || a->dragging) {
    p->syncing = TRUE;
    gtk_toggle_button_set_active(b, a->prototype_editing);
    p->syncing = FALSE;
    return;
  }
  a->prototype_editing = gtk_toggle_button_get_active(b);
  gtk_widget_set_visible(p->inspector, a->prototype_editing);
  app_refresh(a);
}

static void adjusted(GtkAdjustment *adjustment, gpointer data) {
  App *a = data;
  if (a->playing && a->prototype && !a->prototype->syncing)
    scroll_to(a, gtk_adjustment_get_value(adjustment));
}

void prototype_create(App *a, GtkWidget *overlay) {
  Prototype *p = g_new0(Prototype, 1);
  a->prototype = p;
  p->app = a;
  p->hidden = g_hash_table_new(g_str_hash, g_str_equal);

  p->toggle = gtk_toggle_button_new_with_label("Prototype");
  g_signal_connect(p->toggle, "toggled", G_CALLBACK(toggled), a);
  p->play_btn = button(a, "Play", 1);
  if (a->title_label) {
    gtk_header_bar_pack_start(GTK_HEADER_BAR(a->title_label), p->toggle);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(a->title_label), p->play_btn);
  }
  ui_shell_register_module_button(a, "prototype", p->toggle);
  ui_shell_register_module_button(a, "play", p->play_btn);

  p->inspector = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_widget_add_css_class(p->inspector, "toolbar");
  gtk_widget_set_halign(p->inspector, GTK_ALIGN_END);
  gtk_widget_set_valign(p->inspector, GTK_ALIGN_START);
  gtk_widget_set_margin_top(p->inspector, 80);
  gtk_widget_set_margin_end(p->inspector, 12);
  GtkWidget *hint = gtk_label_new("Select an object inside a screen.\nDrag its "
                                  "blue dot to another screen.");
  gtk_label_set_wrap(GTK_LABEL(hint), TRUE);
  gtk_label_set_max_width_chars(GTK_LABEL(hint), 28);
  gtk_box_append(GTK_BOX(p->inspector), hint);
  gtk_box_append(GTK_BOX(p->inspector), button(a, "Click interaction…", 5));
  gtk_box_append(GTK_BOX(p->inspector), button(a, "Set starting screen", 6));

  p->controls = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_widget_add_css_class(p->controls, "toolbar");
  gtk_widget_set_halign(p->controls, GTK_ALIGN_CENTER);
  gtk_widget_set_valign(p->controls, GTK_ALIGN_START);
  gtk_widget_set_margin_top(p->controls, 4);
  p->back = button(a, "Back", 2);
  gtk_box_append(GTK_BOX(p->controls), p->back);
  p->title = gtk_label_new("");
  gtk_label_set_ellipsize(GTK_LABEL(p->title), PANGO_ELLIPSIZE_END);
  gtk_label_set_max_width_chars(GTK_LABEL(p->title), 20);
  gtk_box_append(GTK_BOX(p->controls), p->title);
  gtk_box_append(GTK_BOX(p->controls), button(a, "Restart", 3));
  gtk_box_append(GTK_BOX(p->controls), button(a, "Exit · Esc", 4));

  p->adjustment = gtk_adjustment_new(0, 0, 1, 1, 1, 1);
  p->scrollbar = gtk_scrollbar_new(GTK_ORIENTATION_VERTICAL, p->adjustment);
  gtk_widget_set_halign(p->scrollbar, GTK_ALIGN_END);
  gtk_widget_set_valign(p->scrollbar, GTK_ALIGN_FILL);
  gtk_widget_set_margin_top(p->scrollbar, 56);
  gtk_widget_set_margin_bottom(p->scrollbar, 24);
  g_signal_connect(p->adjustment, "value-changed", G_CALLBACK(adjusted), a);

  if (overlay) {
    GtkWidget *widgets[] = {p->inspector, p->controls, p->scrollbar};
    for (guint i = 0; i < G_N_ELEMENTS(widgets); i++) {
      gtk_overlay_add_overlay(GTK_OVERLAY(overlay), widgets[i]);
      gtk_widget_set_visible(widgets[i], FALSE);
    }
  }
}

void prototype_free(App *a) {
  Prototype *p = a ? a->prototype : NULL;
  if (!p)
    return;
  if (p->interaction_win)
    gtk_window_destroy(GTK_WINDOW(p->interaction_win));
  if (a->playing)
    prototype_exit(a);
  history_clear(p);
  g_hash_table_unref(p->hidden);
  g_free(p->link_source);
  g_free(p->pressed);
  g_free(p);
  a->prototype = NULL;
}
