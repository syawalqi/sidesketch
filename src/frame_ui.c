#include "ld.h"
#include "ui_internal.h"

static void apply(App *a, JsonArray *commands) {
  GError *error = NULL;
  if (!app_apply(a, commands, "human", &error)) {
    GtkWidget *d = gtk_message_dialog_new(
        GTK_WINDOW(a->window), GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR,
        GTK_BUTTONS_CLOSE, "%s", error->message);
    gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
    g_error_free(error);
  }
  json_array_unref(commands);
}
GHashTable *frame_selection(App *a) {
  GHashTable *ids =
      g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  GHashTableIter it;
  gpointer id;
  g_hash_table_iter_init(&it, a->selection);
  while (g_hash_table_iter_next(&it, &id, NULL))
    g_hash_table_add(ids, g_strdup(id));
  for (guint i = 0; i < a->doc->shapes->len; i++) {
    Shape *s = a->doc->shapes->pdata[i];
    if (*s->screen && g_hash_table_contains(a->selection, s->screen))
      g_hash_table_add(ids, g_strdup(s->id));
  }
  return ids;
}
static GHashTable *group_selection(App *a) {
  GHashTable *ids = frame_selection(a),
             *groups = g_hash_table_new(g_str_hash, g_str_equal);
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
  if (!a->drag_shapes || a->drag_kind != 1)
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
  if (a->drag_kind == 3)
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
static void create_frame(App *a, int preset) {
  if (a->dragging || a->panning)
    return;
  GHashTable *ids = group_selection(a);
  double x = (a->width / 2 - a->pan_x) / a->zoom,
         y = (a->height / 2 - a->pan_y) / a->zoom, w = preset == 2 ? 1440 : 390,
         h = preset == 2 ? 900 : 844;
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
  GtkWidget *dialog = gtk_dialog_new_with_buttons(
      "Screen frame", GTK_WINDOW(a->window), GTK_DIALOG_MODAL, "Cancel",
      GTK_RESPONSE_CANCEL, "Create", GTK_RESPONSE_OK, NULL);
  GtkWidget *grid = gtk_grid_new(), *name = gtk_entry_new(),
            *width = gtk_spin_button_new_with_range(1, 1000000, 1),
            *height = gtk_spin_button_new_with_range(1, 1000000, 1);
  gtk_container_set_border_width(GTK_CONTAINER(grid), 16);
  gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
  gtk_entry_set_text(GTK_ENTRY(name), "Screen");
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(width), w);
  gtk_spin_button_set_value(GTK_SPIN_BUTTON(height), h);
  const char *labels[] = {"Name", "Width", "Height"};
  GtkWidget *fields[] = {name, width, height};
  for (int i = 0; i < 3; i++) {
    gtk_grid_attach(GTK_GRID(grid), gtk_label_new(labels[i]), 0, i, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), fields[i], 1, i, 1, 1);
  }
  gtk_container_add(
      GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), grid);
  gtk_widget_show_all(dialog);
  if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_OK) {
    Shape *frame = shape_new(
        "frame", x, y, gtk_spin_button_get_value(GTK_SPIN_BUTTON(width)),
        gtk_spin_button_get_value(GTK_SPIN_BUTTON(height)));
    shape_string_set(&frame->label, gtk_entry_get_text(GTK_ENTRY(name)));
    shape_string_set(&frame->fill, "#ffffff");
    frame->fill_opacity = 1;
    JsonArray *commands = commands_new();
    commands_add(commands, command_create(frame));
    if (preset == 3)
      for (guint i = 0; i < a->doc->shapes->len; i++) {
        Shape *s = a->doc->shapes->pdata[i];
        if (g_hash_table_contains(ids, s->id))
          commands_add(commands, membership(s, frame->id));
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
  gtk_widget_destroy(dialog);
  g_hash_table_unref(ids);
}
static void screen_action(GtkButton *button, gpointer data) {
  App *a = data;
  if (a->playing)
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
    while (g_hash_table_iter_next(&it, &id, NULL))
      if (shape_is_frame(doc_find(a->doc, id))) {
        JsonObject *o = json_object_new();
        json_object_set_string_member(o, "op", "unframe");
        json_object_set_string_member(o, "id", id);
        json_array_add_object_element(commands, o);
      }
    apply(a, commands);
    return;
  }
  GtkWidget *dialog = gtk_dialog_new_with_buttons(
      "Move to screen", GTK_WINDOW(a->window), GTK_DIALOG_MODAL, "Cancel",
      GTK_RESPONSE_CANCEL, "Move", GTK_RESPONSE_OK, NULL);
  GtkWidget *combo = gtk_combo_box_text_new();
  gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), "",
                            "Outside all screens");
  for (guint i = 0; i < a->doc->shapes->len; i++) {
    Shape *s = a->doc->shapes->pdata[i];
    if (shape_is_frame(s))
      gtk_combo_box_text_append(GTK_COMBO_BOX_TEXT(combo), s->id, s->label);
  }
  gtk_combo_box_set_active(GTK_COMBO_BOX(combo), 0);
  gtk_container_add(
      GTK_CONTAINER(gtk_dialog_get_content_area(GTK_DIALOG(dialog))), combo);
  gtk_widget_show_all(dialog);
  if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_OK)
    frame_assign(a, gtk_combo_box_get_active_id(GTK_COMBO_BOX(combo)));
  gtk_widget_destroy(dialog);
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
  gtk_container_set_border_width(GTK_CONTAINER(box), 10);
  for (int i = 0; i < 6; i++) {
    GtkWidget *b = gtk_button_new_with_label(names[i]);
    g_object_set_data(G_OBJECT(b), "screen-action", GINT_TO_POINTER(i));
    g_signal_connect(b, "clicked", G_CALLBACK(screen_action), a);
    gtk_box_pack_start(GTK_BOX(box), b, FALSE, FALSE, 0);
  }
  return box;
}
void frame_ui_create(App *a) {
  GtkWidget *menu = gtk_menu_button_new(), *popover = gtk_popover_new(menu),
            *box = frame_ui_build_menu_box(a, popover);
  gtk_button_set_label(GTK_BUTTON(menu), "Screens");
  g_object_set_data(G_OBJECT(menu), "editor-control", GINT_TO_POINTER(1));
  gtk_container_add(GTK_CONTAINER(popover), box);
  gtk_widget_show_all(box);
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(menu), popover);
  gtk_header_bar_pack_start(GTK_HEADER_BAR(a->title_label), menu);
}
void frame_ui_draw(App *a, cairo_t *cr) {
  if (!a->doc->frame_count || a->zoom < .03)
    return;
  /* Frames are indexed once per document edit, without querying every visible
   * child during navigation. */
  PangoLayout *layout = NULL;
  for (guint i = 0; a->doc->frames && i < a->doc->frames->len; i++) {
    Shape *s = a->doc->frames->pdata[i];
    if (a->drag_shapes && g_hash_table_contains(a->selection, s->id))
      for (guint k = 0; k < a->drag_shapes->len; k++) {
        Shape *moving = a->drag_shapes->pdata[k];
        if (!strcmp(moving->id, s->id)) {
          s = moving;
          break;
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
    cairo_move_to(cr, s->x * a->zoom + a->pan_x,
                  s->y * a->zoom + a->pan_y - 22);
    pango_cairo_show_layout(cr, layout);
  }
  if (layout)
    g_object_unref(layout);
}
