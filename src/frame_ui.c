#include "ui_internal.h"
#include <math.h>
#include <string.h>

static void apply(App *a, JsonArray *commands) {
  GError *error = NULL;
  if (!app_apply(a, commands, "human", &error)) {
    const char *buttons[] = {"Close", NULL};
    if (a->window && !g_test_initialized())
      ui_async_alert(a, a->doc ? a->doc->generation : 0, "Screen Action Failed",
                     error->message, buttons, 0, 0, NULL, NULL, NULL);
    else if (a->status)
      gtk_label_set_text(GTK_LABEL(a->status), error->message);
    g_error_free(error);
  }
  json_array_unref(commands);
}

GHashTable *frame_selection(App *a) {
  GHashTable *ids =
      g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  if (!a || !a->selection)
    return ids;
  GHashTableIter it;
  gpointer id;
  g_hash_table_iter_init(&it, a->selection);
  while (g_hash_table_iter_next(&it, &id, NULL))
    g_hash_table_add(ids, g_strdup(id));
  if (!a->doc)
    return ids;
  for (guint i = 0; i < a->doc->shapes->len; i++) {
    Shape *s = a->doc->shapes->pdata[i];
    if (*s->screen && g_hash_table_contains(a->selection, s->screen))
      g_hash_table_add(ids, g_strdup(s->id));
  }
  return ids;
}

static GHashTable *group_selection(App *a) {
  GHashTable *ids = frame_selection(a);
  if (!a || !a->doc)
    return ids;
  GHashTable *groups = g_hash_table_new(g_str_hash, g_str_equal);
  for (guint i = 0; i < a->doc->shapes->len; i++) {
    Shape *s = a->doc->shapes->pdata[i];
    if (*s->parent && g_hash_table_contains(ids, s->id))
      g_hash_table_add(groups, s->parent);
  }
  for (guint i = 0; i < a->doc->shapes->len; i++) {
    Shape *s = a->doc->shapes->pdata[i];
    if (*s->parent && g_hash_table_contains(groups, s->parent))
      g_hash_table_add(ids, g_strdup(s->id));
  }
  g_hash_table_unref(groups);
  return ids;
}

void frame_drag_expand(App *a) {
  if (!a || !a->doc || !a->drag_shapes || a->drag_kind != 1)
    return;
  GHashTable *ids = group_selection(a),
             *present = g_hash_table_new(g_str_hash, g_str_equal);
  for (guint i = 0; i < a->drag_shapes->len; i++)
    g_hash_table_add(present, ((Shape *)a->drag_shapes->pdata[i])->id);
  for (guint i = 0; i < a->doc->shapes->len; i++) {
    Shape *s = a->doc->shapes->pdata[i];
    if (g_hash_table_contains(ids, s->id) &&
        !g_hash_table_contains(present, s->id)) {
      g_ptr_array_add(a->drag_shapes, shape_clone(s));
      g_hash_table_add(a->locked, g_strdup(s->id));
    }
  }
  g_hash_table_unref(present);
  g_hash_table_unref(ids);
}

static JsonNode *membership(Shape *s, const char *screen) {
  JsonNode *n = json_object_node();
  JsonObject *o = json_node_get_object(n), *changes = json_object_new();
  json_object_set_string_member(o, "op", "update");
  json_object_set_string_member(o, "id", s->id);
  json_object_set_string_member(changes, "screen", screen);
  if (!*screen)
    json_object_set_null_member(changes, "interaction");
  json_object_set_object_member(o, "changes", changes);
  return n;
}

void frame_assign(App *a, const char *screen) {
  if (!a || !a->doc || a->playing || a->dragging ||
      g_hash_table_size(a->locked))
    return;
  GHashTable *ids = group_selection(a);
  JsonArray *cmds = commands_new();
  for (guint i = 0; i < a->doc->shapes->len; i++) {
    Shape *s = a->doc->shapes->pdata[i];
    if (g_hash_table_contains(ids, s->id) && !shape_is_frame(s))
      commands_add(cmds, membership(s, screen));
  }
  g_hash_table_unref(ids);
  apply(a, cmds);
}

/* Reparent at drop, never on every pointer-motion event. A moved frame keeps
 * all of its contents even if it crosses another frame. */
void frame_drop(App *a, JsonArray *commands) {
  if (!a || !a->doc || !commands || a->drag_kind == 3)
    return;
  GPtrArray *moving = a->drag_shapes;
  gboolean single = !moving && a->preview && !shape_is_frame(a->preview);
  GHashTable *groups =
      g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
  for (guint i = 0; moving && i < moving->len; i++) {
    Shape *s = moving->pdata[i];
    if (!*s->parent)
      continue;
    double *bounds = g_hash_table_lookup(groups, s->parent);
    if (!bounds) {
      bounds = g_new(double, 4);
      bounds[0] = s->x;
      bounds[1] = s->y;
      bounds[2] = s->x + s->w;
      bounds[3] = s->y + s->h;
      g_hash_table_insert(groups, g_strdup(s->parent), bounds);
    } else {
      bounds[0] = MIN(bounds[0], s->x);
      bounds[1] = MIN(bounds[1], s->y);
      bounds[2] = MAX(bounds[2], s->x + s->w);
      bounds[3] = MAX(bounds[3], s->y + s->h);
    }
  }
  for (guint i = 0; i < (single ? 1 : moving ? moving->len : 0); i++) {
    Shape *s = single ? a->preview : moving->pdata[i];
    if (shape_is_frame(s) ||
        (*s->screen && g_hash_table_contains(a->selection, s->screen)))
      continue;
    double *b = *s->parent ? g_hash_table_lookup(groups, s->parent) : NULL;
    Shape *frame = frame_at(a->doc, b ? (b[0] + b[2]) / 2 : s->x + s->w / 2,
                            b ? (b[1] + b[3]) / 2 : s->y + s->h / 2);
    if (single)
      shape_string_set(&s->screen, frame ? frame->id : "");
    else if (strcmp(s->screen, frame ? frame->id : ""))
      commands_add(commands, membership(s, frame ? frame->id : ""));
  }
  g_hash_table_unref(groups);
}

static gboolean on_frame_modal_key(GtkEventControllerKey *ctrl, guint keyval,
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

static void on_frame_modal_cancel(GtkButton *b, gpointer data) {
  (void)b;
  if (data)
    gtk_window_destroy(GTK_WINDOW(data));
}

static GtkWidget *frame_modal_create(App *a, const char *title, int width,
                                     int height, const char *ok_label,
                                     GtkWidget **out_body,
                                     GtkWidget **out_ok) {
  GtkWidget *win = gtk_window_new();
  gtk_window_set_title(GTK_WINDOW(win), title);
  if (a->window)
    gtk_window_set_transient_for(GTK_WINDOW(win), GTK_WINDOW(a->window));
  gtk_window_set_modal(GTK_WINDOW(win), TRUE);
  gtk_window_set_destroy_with_parent(GTK_WINDOW(win), TRUE);
  gtk_window_set_default_size(GTK_WINDOW(win), width, height);

  GtkWidget *outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  GtkWidget *body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_vexpand(body, TRUE);
  gtk_box_append(GTK_BOX(outer), body);

  GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_set_halign(actions, GTK_ALIGN_END);
  gtk_widget_set_margin_start(actions, 16);
  gtk_widget_set_margin_end(actions, 16);
  gtk_widget_set_margin_top(actions, 10);
  gtk_widget_set_margin_bottom(actions, 14);
  GtkWidget *cancel = gtk_button_new_with_label("Cancel");
  g_signal_connect(cancel, "clicked", G_CALLBACK(on_frame_modal_cancel), win);
  gtk_box_append(GTK_BOX(actions), cancel);
  GtkWidget *ok = gtk_button_new_with_label(ok_label);
  gtk_widget_add_css_class(ok, "suggested-action");
  gtk_box_append(GTK_BOX(actions), ok);
  gtk_window_set_default_widget(GTK_WINDOW(win), ok);

  gtk_box_append(GTK_BOX(outer), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
  gtk_box_append(GTK_BOX(outer), actions);
  gtk_window_set_child(GTK_WINDOW(win), outer);

  GtkEventController *keys = gtk_event_controller_key_new();
  gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
  g_signal_connect(keys, "key-pressed", G_CALLBACK(on_frame_modal_key), win);
  gtk_widget_add_controller(win, keys);

  if (out_body)
    *out_body = body;
  if (out_ok)
    *out_ok = ok;
  return win;
}

typedef struct {
  App *app;
  guint64 doc_generation;
  int preset;
  double x, y;
  GHashTable *ids;
  GtkWidget *win;
  GtkWidget *name;
  GtkWidget *width;
  GtkWidget *height;
} CreateFrameState;

static void on_create_frame_destroy(GtkWidget *w, gpointer data) {
  (void)w;
  CreateFrameState *st = data;
  if (st->ids)
    g_hash_table_unref(st->ids);
  g_free(st);
}

static void on_create_frame_confirm(GtkButton *b, gpointer data) {
  (void)b;
  CreateFrameState *st = data;
  App *a = st->app;
  if (a && a->doc && a->doc->generation == st->doc_generation && !a->playing &&
      !a->dragging && g_hash_table_size(a->locked) == 0) {
    Shape *frame =
        shape_new("frame", st->x, st->y,
                  gtk_spin_button_get_value(GTK_SPIN_BUTTON(st->width)),
                  gtk_spin_button_get_value(GTK_SPIN_BUTTON(st->height)));
    shape_string_set(&frame->label, gtk_editable_get_text(GTK_EDITABLE(st->name)));
    shape_string_set(&frame->fill, "#ffffff");
    frame->fill_opacity = 1;
    JsonArray *commands = commands_new();
    commands_add(commands, command_create(frame));
    if (st->preset == 3 && st->ids) {
      for (guint i = 0; i < a->doc->shapes->len; i++) {
        Shape *s = a->doc->shapes->pdata[i];
        if (g_hash_table_contains(st->ids, s->id))
          commands_add(commands, membership(s, frame->id));
      }
    }
    char *id = g_strdup(frame->id);
    apply(a, commands);
    g_hash_table_remove_all(a->selection);
    if (doc_find(a->doc, id))
      g_hash_table_add(a->selection, g_strdup(id));
    navigator_focus(a, id);
    g_free(id);
    shape_free(frame);
  }
  gtk_window_destroy(GTK_WINDOW(st->win));
}

static void create_frame(App *a, int preset) {
  if (!a || !a->doc || a->dragging || a->panning ||
      g_hash_table_size(a->locked))
    return;
  GHashTable *ids = group_selection(a);
  double x = (a->width / 2.0 - a->pan_x) / a->zoom,
         y = (a->height / 2.0 - a->pan_y) / a->zoom,
         w = preset == 2 ? 1440 : 390, h = preset == 2 ? 900 : 844;
  if (preset == 3) {
    gboolean first = TRUE;
    for (guint i = 0; i < a->doc->shapes->len; i++) {
      Shape *s = a->doc->shapes->pdata[i];
      if (!g_hash_table_contains(ids, s->id))
        continue;
      if (shape_is_frame(s)) {
        g_hash_table_unref(ids);
        return;
      }
      double sx, sy, sw, sh;
      shape_bounds(a->doc, s, &sx, &sy, &sw, &sh);
      double right = first ? sx + sw : MAX(x + w, sx + sw),
             bottom = first ? sy + sh : MAX(y + h, sy + sh);
      x = first ? sx : MIN(x, sx);
      y = first ? sy : MIN(y, sy);
      w = right - x;
      h = bottom - y;
      first = FALSE;
    }
    if (first) {
      g_hash_table_unref(ids);
      return;
    }
    x -= 24;
    y -= 24;
    w += 48;
    h += 48;
  }

  CreateFrameState *st = g_new0(CreateFrameState, 1);
  st->app = a;
  st->doc_generation = a->doc->generation;
  st->preset = preset;
  st->x = x;
  st->y = y;
  st->ids = ids;

  GtkWidget *body = NULL, *ok = NULL;
  st->win =
      frame_modal_create(a, "Screen frame", 320, 210, "Create", &body, &ok);
  GtkWidget *grid = gtk_grid_new();
  gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
  gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
  gtk_widget_set_margin_start(grid, 16);
  gtk_widget_set_margin_end(grid, 16);
  gtk_widget_set_margin_top(grid, 16);
  gtk_widget_set_margin_bottom(grid, 16);

  st->name = gtk_entry_new();
  gtk_editable_set_text(GTK_EDITABLE(st->name), "Screen");
  gtk_entry_set_activates_default(GTK_ENTRY(st->name), TRUE);
  st->width = gtk_spin_button_new_with_range(1, 1000000, 1);
  st->height = gtk_spin_button_new_with_range(1, 1000000, 1);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(st->width), w);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(st->height), h);

  const char *labels[] = {"Name", "Width", "Height"};
  GtkWidget *fields[] = {st->name, st->width, st->height};
  for (int i = 0; i < 3; i++) {
    GtkWidget *lbl = gtk_label_new(labels[i]);
    gtk_widget_set_halign(lbl, GTK_ALIGN_START);
    gtk_widget_set_hexpand(fields[i], TRUE);
    gtk_grid_attach(GTK_GRID(grid), lbl, 0, i, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), fields[i], 1, i, 1, 1);
  }
  gtk_box_append(GTK_BOX(body), grid);

  g_signal_connect(ok, "clicked", G_CALLBACK(on_create_frame_confirm), st);
  g_signal_connect(st->win, "destroy", G_CALLBACK(on_create_frame_destroy), st);
  gtk_window_present(GTK_WINDOW(st->win));
}

typedef struct {
  App *app;
  guint64 doc_generation;
  GtkWidget *win;
  GtkWidget *dropdown;
  GPtrArray *frame_ids;
} MoveScreenState;

static void on_move_screen_destroy(GtkWidget *w, gpointer data) {
  (void)w;
  MoveScreenState *st = data;
  if (st->frame_ids)
    g_ptr_array_free(st->frame_ids, TRUE);
  g_free(st);
}

static void on_move_screen_confirm(GtkButton *b, gpointer data) {
  (void)b;
  MoveScreenState *st = data;
  App *a = st->app;
  if (a && a->doc && a->doc->generation == st->doc_generation && !a->playing &&
      !a->dragging && g_hash_table_size(a->locked) == 0 && st->frame_ids) {
    guint sel = gtk_drop_down_get_selected(GTK_DROP_DOWN(st->dropdown));
    if (sel < st->frame_ids->len) {
      const char *id = g_ptr_array_index(st->frame_ids, sel);
      frame_assign(a, id ? id : "");
    }
  }
  gtk_window_destroy(GTK_WINDOW(st->win));
}

static void screen_action(GtkButton *button, gpointer data) {
  App *a = data;
  if (!a || !a->doc || a->playing || a->dragging ||
      g_hash_table_size(a->locked))
    return;
  int kind =
      GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "screen-action"));
  GtkWidget *popover =
      gtk_widget_get_ancestor(GTK_WIDGET(button), GTK_TYPE_POPOVER);
  if (popover)
    gtk_popover_popdown(GTK_POPOVER(popover));
  if (kind < 4) {
    create_frame(a, kind);
    return;
  }
  if (kind == 5) {
    JsonArray *commands = commands_new();
    GHashTableIter it;
    gpointer id;
    g_hash_table_iter_init(&it, a->selection);
    while (g_hash_table_iter_next(&it, &id, NULL)) {
      if (shape_is_frame(doc_find(a->doc, id))) {
        JsonObject *o = json_object_new();
        json_object_set_string_member(o, "op", "unframe");
        json_object_set_string_member(o, "id", id);
        json_array_add_object_element(commands, o);
      }
    }
    apply(a, commands);
    return;
  }

  GPtrArray *labels = g_ptr_array_new_with_free_func(g_free);
  GPtrArray *ids = g_ptr_array_new_with_free_func(g_free);
  g_ptr_array_add(labels, g_strdup("Outside all screens"));
  g_ptr_array_add(ids, g_strdup(""));
  for (guint i = 0; i < a->doc->shapes->len; i++) {
    Shape *s = a->doc->shapes->pdata[i];
    if (shape_is_frame(s)) {
      g_ptr_array_add(labels, g_strdup(*s->label ? s->label : "Screen"));
      g_ptr_array_add(ids, g_strdup(s->id));
    }
  }
  g_ptr_array_add(labels, NULL);

  MoveScreenState *st = g_new0(MoveScreenState, 1);
  st->app = a;
  st->doc_generation = a->doc->generation;
  st->frame_ids = ids;

  GtkWidget *body = NULL, *ok = NULL;
  st->win =
      frame_modal_create(a, "Move to screen", 320, 160, "Move", &body, &ok);
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_widget_set_margin_start(box, 16);
  gtk_widget_set_margin_end(box, 16);
  gtk_widget_set_margin_top(box, 16);
  gtk_widget_set_margin_bottom(box, 16);
  st->dropdown =
      gtk_drop_down_new_from_strings((const char *const *)labels->pdata);
  gtk_drop_down_set_selected(GTK_DROP_DOWN(st->dropdown), 0);
  gtk_box_append(GTK_BOX(box), st->dropdown);
  gtk_box_append(GTK_BOX(body), box);
  g_ptr_array_free(labels, TRUE);

  g_signal_connect(ok, "clicked", G_CALLBACK(on_move_screen_confirm), st);
  g_signal_connect(st->win, "destroy", G_CALLBACK(on_move_screen_destroy), st);
  gtk_window_present(GTK_WINDOW(st->win));
}

GtkWidget *frame_ui_build_menu_box(App *a, GtkWidget *popover) {
  (void)popover;
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
  const char *names[] = {"Custom screen…",
                         "Phone · 390 × 844…",
                         "Desktop · 1440 × 900…",
                         "Frame selection…",
                         "Move selection to screen…",
                         "Unframe (keep contents)"};
  gtk_widget_set_margin_start(box, 10);
  gtk_widget_set_margin_end(box, 10);
  gtk_widget_set_margin_top(box, 10);
  gtk_widget_set_margin_bottom(box, 10);
  for (int i = 0; i < 6; i++) {
    GtkWidget *b = gtk_button_new_with_label(names[i]);
    g_object_set_data(G_OBJECT(b), "screen-action", GINT_TO_POINTER(i));
    g_signal_connect(b, "clicked", G_CALLBACK(screen_action), a);
    gtk_box_append(GTK_BOX(box), b);
  }
  return box;
}

void frame_ui_create(App *a) {
  if (!a || !a->title_label)
    return;
  GtkWidget *menu = gtk_menu_button_new();
  gtk_menu_button_set_label(GTK_MENU_BUTTON(menu), "Screens");
  gtk_widget_set_tooltip_text(menu, "Screens");
  GtkWidget *popover = gtk_popover_new();
  gtk_popover_set_child(GTK_POPOVER(popover),
                        frame_ui_build_menu_box(a, popover));
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(menu), popover);
  gtk_header_bar_pack_start(GTK_HEADER_BAR(a->title_label), menu);
  ui_shell_register_module_button(a, "screens", menu);
}

void frame_ui_draw(App *a, cairo_t *cr) {
  if (!a || !a->doc || !cr || a->playing || !a->doc->frame_count ||
      a->zoom < .03)
    return;
  /* Frames are indexed once per document edit, without querying every visible
   * child during navigation. */
  PangoLayout *layout = NULL;
  for (guint i = 0; a->doc->frames && i < a->doc->frames->len; i++) {
    Shape *s = a->doc->frames->pdata[i];
    if (a->drag_shapes && g_hash_table_contains(a->selection, s->id)) {
      for (guint k = 0; k < a->drag_shapes->len; k++) {
        Shape *moving = a->drag_shapes->pdata[k];
        if (!strcmp(moving->id, s->id)) {
          s = moving;
          break;
        }
      }
    }
    double sx = s->x * a->zoom + a->pan_x, sy = s->y * a->zoom + a->pan_y;
    if (sx + s->w * a->zoom < 0 || sx > a->width || sy < 0 ||
        sy > a->height + 24)
      continue;
    if (!layout) {
      layout = pango_cairo_create_layout(cr);
      PangoFontDescription *font =
          pango_font_description_from_string("Sans 10");
      pango_layout_set_font_description(layout, font);
      pango_font_description_free(font);
      pango_layout_set_ellipsize(layout, PANGO_ELLIPSIZE_END);
    }
    pango_layout_set_width(layout, MIN(400, s->w * a->zoom) * PANGO_SCALE);
    char *name = g_strdup_printf("%s%s", s->prototype_start ? "▶ " : "",
                                 *s->label ? s->label : "Screen");
    pango_layout_set_text(layout, name, -1);
    g_free(name);
    if (ui_theme_is_light(a))
      cairo_set_source_rgb(cr, 0.32, 0.39, 0.38);
    else
      cairo_set_source_rgb(cr, 0.69, 0.71, 0.70);
    cairo_move_to(cr, sx, sy - 22);
    pango_cairo_show_layout(cr, layout);
  }
  if (layout)
    g_object_unref(layout);
}
