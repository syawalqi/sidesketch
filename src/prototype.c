#include "ld.h"
#include "ui_internal.h"

typedef struct {
  char *screen;
  double scroll;
} Visit;
struct Prototype {
  App *app;
  GtkWidget *toggle, *inspector, *controls, *title, *back, *scrollbar;
  GtkAdjustment *adjustment;
  char *active, *start, *link_source, *pressed;
  double scroll, zoom, px, py, link_x, link_y, press_x, press_y;
  GHashTable *hidden, *selection;
  GQueue history;
  gboolean toolbar_hidden, sidebar, editing, syncing, hand;
};
static Shape *selected_shape(App *a) {
  if (g_hash_table_size(a->selection) != 1)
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
  return a->playing && a->prototype && a->prototype->active
             ? a->prototype->active
             : "";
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
  if (!shape_is_frame(doc_find(a->doc, screen)))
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
  Shape *s = doc_find(a->doc, screen);
  gtk_label_set_text(GTK_LABEL(p->title), *s->label ? s->label : "Screen");
  gtk_widget_set_sensitive(p->back, !g_queue_is_empty(&p->history));
  layout(a);
  app_navigation_changed(a);
  app_refresh(a);
}
void prototype_back(App *a) {
  Prototype *p = a->prototype;
  if (!a->playing || !p || g_queue_is_empty(&p->history))
    return;
  Visit *v = g_queue_pop_tail(&p->history);
  go(a, v->screen, v->scroll, FALSE);
  visit_free(v);
}
void prototype_restart(App *a) {
  Prototype *p = a->prototype;
  if (!a->playing || !p)
    return;
  history_clear(p);
  go(a, p->start, 0, FALSE);
}
static void editor_controls(App *a, gboolean enabled) {
  ui_shell_set_controls_sensitive(a, enabled);
  GList *children = gtk_container_get_children(GTK_CONTAINER(a->title_label));
  for (GList *l = children; l; l = l->next)
    if (g_object_get_data(G_OBJECT(l->data), "editor-control"))
      gtk_widget_set_sensitive(l->data, enabled);
  g_list_free(children);
}
gboolean prototype_play(App *a) {
  Prototype *p = a->prototype;
  if (!p || a->playing || a->dragging || a->panning ||
      g_hash_table_size(a->locked))
    return FALSE;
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
  if (!start) {
    gtk_label_set_text(GTK_LABEL(a->status),
                       "Create a screen frame before playing a prototype.");
    return FALSE;
  }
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
  p->start = g_strdup(start->id);
  a->playing = TRUE;
  editor_controls(a, FALSE);
  a->space = FALSE;
  ui_shell_prototype_enter(a);
  gtk_widget_hide(p->inspector);
  gtk_widget_show(p->controls);
  go(a, p->start, 0, FALSE);
  gtk_widget_grab_focus(a->area);
  return TRUE;
}
static void cursor(App *a, gboolean hand) {
  Prototype *p = a->prototype;
  if (p->hand == hand)
    return;
  p->hand = hand;
  GdkWindow *window = gtk_widget_get_window(a->area);
  if (!window)
    return;
  GdkCursor *c =
      hand
          ? gdk_cursor_new_from_name(gtk_widget_get_display(a->area), "pointer")
          : NULL;
  gdk_window_set_cursor(window, c);
  if (c)
    g_object_unref(c);
}
void prototype_exit(App *a) {
  Prototype *p = a->prototype;
  if (!p || !a->playing)
    return;
  a->playing = FALSE;
  editor_controls(a, TRUE);
  app_navigation_stop(a);
  a->zoom = p->zoom;
  a->pan_x = p->px;
  a->pan_y = p->py;
  g_hash_table_remove_all(a->selection);
  GHashTableIter it;
  gpointer id;
  g_hash_table_iter_init(&it, p->selection);
  while (g_hash_table_iter_next(&it, &id, NULL))
    if (doc_find(a->doc, id))
      g_hash_table_add(a->selection, g_strdup(id));
  g_clear_pointer(&p->selection, g_hash_table_unref);
  g_hash_table_remove_all(p->hidden);
  history_clear(p);
  g_clear_pointer(&p->active, g_free);
  g_clear_pointer(&p->start, g_free);
  g_clear_pointer(&p->pressed, g_free);
  gtk_widget_hide(p->controls);
  gtk_widget_hide(p->scrollbar);
  gtk_widget_set_visible(p->inspector, p->editing);
  ui_shell_prototype_exit(a);
  cursor(a, FALSE);
  app_refresh(a);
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
  for (gint i = near->len - 1; i >= 0; i--) {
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
  if (a->prototype)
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
  } else
    json_object_set_null_member(changes, "interaction");
  json_object_set_object_member(o, "changes", changes);
  json_array_add_object_element(commands, o);
  GError *error = NULL;
  gboolean ok = app_apply(a, commands, "human", &error);
  if (error) {
    gtk_label_set_text(GTK_LABEL(a->status), error->message);
    g_error_free(error);
  }
  json_array_unref(commands);
  return ok;
}
gboolean prototype_press(App *a, GdkEventButton *e) {
  Prototype *p = a->prototype;
  if (!p)
    return FALSE;
  if (a->playing) {
    g_clear_pointer(&p->pressed, g_free);
    Shape *s = e->button == 1 ? action_at(a, e->x, e->y) : NULL;
    if (s)
      p->pressed = g_strdup(s->id);
    p->press_x = e->x;
    p->press_y = e->y;
    return TRUE;
  }
  Shape *s = selected_shape(a);
  if (!a->prototype_editing || a->dragging || e->button != 1 || !s ||
      !*s->screen)
    return FALSE;
  double x, y;
  link_handle(a, s, &x, &y);
  if (hypot(e->x - x, e->y - y) > 10)
    return FALSE;
  p->link_source = g_strdup(s->id);
  p->link_x = e->x;
  p->link_y = e->y;
  a->dragging = TRUE;
  a->drag_kind = 5;
  g_hash_table_add(a->locked, g_strdup(s->id));
  app_refresh(a);
  return TRUE;
}
gboolean prototype_motion(App *a, GdkEventMotion *e) {
  Prototype *p = a->prototype;
  if (!p)
    return FALSE;
  if (a->playing) {
    cursor(a, action_at(a, e->x, e->y) != NULL);
    return TRUE;
  }
  if (!p->link_source)
    return FALSE;
  p->link_x = e->x;
  p->link_y = e->y;
  gtk_widget_queue_draw(a->area);
  return TRUE;
}
gboolean prototype_release(App *a, GdkEventButton *e) {
  Prototype *p = a->prototype;
  if (!p)
    return FALSE;
  if (a->playing) {
    Shape *s = e->button == 1 && hypot(e->x - p->press_x, e->y - p->press_y) < 6
                   ? action_at(a, e->x, e->y)
                   : NULL;
    if (s && !g_strcmp0(s->id, p->pressed)) {
      if (!strcmp(s->action, "back"))
        prototype_back(a);
      else
        go(a, s->target, 0, TRUE);
    }
    g_clear_pointer(&p->pressed, g_free);
    return TRUE;
  }
  if (!p->link_source)
    return FALSE;
  Shape *frame = frame_at(a->doc, (e->x - a->pan_x) / a->zoom,
                          (e->y - a->pan_y) / a->zoom);
  char *source = g_steal_pointer(&p->link_source),
       *target = frame ? g_strdup(frame->id) : NULL;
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
    gtk_widget_queue_draw(a->area);
  }
}
gboolean prototype_scroll(App *a, GdkEventScroll *e) {
  if (!a->playing)
    return FALSE;
  double dx = 0, dy = 0;
  if (!gdk_event_get_scroll_deltas((GdkEvent *)e, &dx, &dy))
    dy = e->direction == GDK_SCROLL_UP     ? -3
         : e->direction == GDK_SCROLL_DOWN ? 3
                                           : 0;
  scroll_to(a, a->prototype->scroll + dy * 40 / a->zoom);
  return TRUE;
}
gboolean prototype_key(App *a, GdkEventKey *e) {
  if (!a->playing)
    return FALSE;
  guint key = gdk_keyval_to_lower(e->keyval);
  GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(a->window));
  if (key == GDK_KEY_Tab || key == GDK_KEY_ISO_Left_Tab ||
      (focus && focus != a->area &&
       (key == GDK_KEY_Return || key == GDK_KEY_KP_Enter ||
        key == GDK_KEY_space)))
    return FALSE; /* GTK owns keyboard activation of preview controls. */
  if ((e->state & GDK_CONTROL_MASK) && key == GDK_KEY_s &&
      !(e->state & GDK_SHIFT_MASK)) {
    app_save(a);
    return TRUE;
  }
  if ((e->state & GDK_CONTROL_MASK) && key == GDK_KEY_q) {
    gtk_window_close(GTK_WINDOW(a->window));
    return TRUE;
  }
  if (key == GDK_KEY_Escape)
    prototype_exit(a);
  else if (key == GDK_KEY_BackSpace ||
           ((e->state & GDK_MOD1_MASK) && key == GDK_KEY_Left))
    prototype_back(a);
  else if (key == GDK_KEY_r && !(e->state & GDK_CONTROL_MASK))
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
  if (!a->playing)
    return;
  layout(a);
  app_navigation_changed(a);
}
gboolean prototype_draw(App *a, cairo_t *cr) {
  if (!a->playing)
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
  cairo_save(cr);
  cairo_rectangle(cr, 24, 56, MAX(1, a->width - 48), MAX(1, a->height - 80));
  cairo_clip(cr);
  cairo_rectangle(cr, s->x * a->zoom + a->pan_x, s->y * a->zoom + a->pan_y,
                  s->w * a->zoom, s->h * a->zoom);
  cairo_clip(cr);
  scene_cache_paint(a->scene, cr, a->doc, a->prototype->hidden, a->zoom,
                    a->pan_x, a->pan_y, a->width, a->height,
                    app_navigation_approximate(a), FALSE);
  cairo_restore(cr);
  app_navigation_schedule(a);
  return TRUE;
}
void prototype_overlay(App *a, cairo_t *cr) {
  if (!a->prototype_editing || a->playing)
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
    double tx = p->link_source ? p->link_x : target->x * a->zoom + a->pan_x,
           ty = p->link_source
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
static void edit_interaction(App *a) {
  Shape *s = selected_shape(a);
  if (!s || !*s->screen || a->dragging) {
    gtk_label_set_text(GTK_LABEL(a->status),
                       "Select one object inside a screen to connect it.");
    return;
  }
  char *id = g_strdup(s->id);
  GtkWidget *d = gtk_dialog_new_with_buttons(
                "Click interaction", GTK_WINDOW(a->window), GTK_DIALOG_MODAL,
                "Cancel", GTK_RESPONSE_CANCEL, "Apply", GTK_RESPONSE_OK, NULL),
            *combo = gtk_combo_box_text_new();
  gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), "none",
                            "No interaction");
  gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), "back", "Go back");
  for (guint i = 0; i < a->doc->shapes->len; i++) {
    Shape *f = a->doc->shapes->pdata[i];
    if (!shape_is_frame(f))
      continue;
    char *key = g_strconcat("navigate:", f->id, NULL),
         *label = g_strdup_printf("Navigate to %s · %.12s", f->label, f->id);
    gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), key, label);
    g_free(key);
    g_free(label);
  }
  char *active = !strcmp(s->action, "navigate")
                     ? g_strconcat("navigate:", s->target, NULL)
                     : g_strdup(*s->action ? s->action : "none");
  gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo), active);
  g_free(active);
  gtk_container_set_border_width(
      GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(d))), 16);
  gtk_container_add(GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(d))),
                    combo);
  gtk_widget_show_all(d);
  g_hash_table_add(a->locked, g_strdup(id));
  if (gtk_dialog_run(GTK_DIALOG(d)) == GTK_RESPONSE_OK) {
    const char *value = gtk_combo_box_get_active_id(GTK_COMBO_BOX(combo));
    if (value)
      set_action(a, id,
                 g_str_has_prefix(value, "navigate:") ? "navigate"
                 : !strcmp(value, "back")             ? "back"
                                                      : "",
                 g_str_has_prefix(value, "navigate:") ? value + 9 : "");
  }
  g_hash_table_remove_all(a->locked);
  g_free(id);
  gtk_widget_destroy(d);
}
void prototype_edit_interaction(App *a) {
  if (!a || a->playing || a->dragging || g_hash_table_size(a->locked))
    return;
  edit_interaction(a);
}
void prototype_set_start(App *a) {
  if (!a || a->playing || a->dragging || g_hash_table_size(a->locked))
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
  if (a->playing && !a->prototype->syncing)
    scroll_to(a, gtk_adjustment_get_value(adjustment));
}
void prototype_create(App *a, GtkWidget *overlay) {
  Prototype *p = g_new0(Prototype, 1);
  a->prototype = p;
  p->app = a;
  p->hidden = g_hash_table_new(g_str_hash, g_str_equal);
  p->toggle = gtk_toggle_button_new_with_label("Prototype");
  g_object_set_data(G_OBJECT(p->toggle), "editor-control", GINT_TO_POINTER(1));
  gtk_header_bar_pack_start(GTK_HEADER_BAR(a->title_label), p->toggle);
  g_signal_connect(p->toggle, "toggled", G_CALLBACK(toggled), a);
  GtkWidget *play = button(a, "Play", 1);
  g_object_set_data(G_OBJECT(play), "editor-control", GINT_TO_POINTER(1));
  gtk_header_bar_pack_start(GTK_HEADER_BAR(a->title_label), play);
  p->inspector = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_style_context_add_class(gtk_widget_get_style_context(p->inspector),
                              "toolbar");
  gtk_widget_set_halign(p->inspector, GTK_ALIGN_END);
  gtk_widget_set_valign(p->inspector, GTK_ALIGN_START);
  gtk_widget_set_margin_top(p->inspector, 80);
  gtk_widget_set_margin_end(p->inspector, 12);
  GtkWidget *hint = gtk_label_new("Select an object inside a screen.\nDrag its "
                                  "blue dot to another screen.");
  gtk_label_set_line_wrap(GTK_LABEL(hint), TRUE);
  gtk_label_set_max_width_chars(GTK_LABEL(hint), 28);
  gtk_box_pack_start(GTK_BOX(p->inspector), hint, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(p->inspector), button(a, "Click interaction…", 5),
                     FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(p->inspector), button(a, "Set starting screen", 6),
                     FALSE, FALSE, 0);
  p->controls = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_style_context_add_class(gtk_widget_get_style_context(p->controls),
                              "toolbar");
  gtk_widget_set_halign(p->controls, GTK_ALIGN_CENTER);
  gtk_widget_set_valign(p->controls, GTK_ALIGN_START);
  gtk_widget_set_margin_top(p->controls, 4);
  p->back = button(a, "Back", 2);
  gtk_box_pack_start(GTK_BOX(p->controls), p->back, FALSE, FALSE, 0);
  p->title = gtk_label_new("");
  gtk_label_set_ellipsize(GTK_LABEL(p->title), PANGO_ELLIPSIZE_END);
  gtk_label_set_max_width_chars(GTK_LABEL(p->title), 20);
  gtk_box_pack_start(GTK_BOX(p->controls), p->title, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(p->controls), button(a, "Restart", 3), FALSE,
                     FALSE, 0);
  gtk_box_pack_start(GTK_BOX(p->controls), button(a, "Exit · Esc", 4), FALSE,
                     FALSE, 0);
  p->adjustment = gtk_adjustment_new(0, 0, 1, 1, 1, 1);
  p->scrollbar = gtk_scrollbar_new(GTK_ORIENTATION_VERTICAL, p->adjustment);
  gtk_widget_set_halign(p->scrollbar, GTK_ALIGN_END);
  gtk_widget_set_valign(p->scrollbar, GTK_ALIGN_FILL);
  gtk_widget_set_margin_top(p->scrollbar, 56);
  gtk_widget_set_margin_bottom(p->scrollbar, 24);
  g_signal_connect(p->adjustment, "value-changed", G_CALLBACK(adjusted), a);
  GtkWidget *widgets[] = {p->inspector, p->controls, p->scrollbar};
  for (guint i = 0; i < G_N_ELEMENTS(widgets); i++) {
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), widgets[i]);
    gtk_widget_show_all(widgets[i]);
    gtk_widget_set_no_show_all(widgets[i], TRUE);
    gtk_widget_hide(widgets[i]);
  }
}
void prototype_free(App *a) {
  Prototype *p = a->prototype;
  if (!p)
    return;
  if (a->playing)
    prototype_exit(a);
  history_clear(p);
  g_hash_table_unref(p->hidden);
  g_free(p->link_source);
  g_free(p->pressed);
  g_free(p);
  a->prototype = NULL;
}
