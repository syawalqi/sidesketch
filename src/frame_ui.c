#include "ui_internal.h"

GtkWidget *frame_ui_build_menu_box(App *a, GtkWidget *popover) {
  (void)a;
  (void)popover;
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  gtk_widget_set_margin_start(box, 12);
  gtk_widget_set_margin_end(box, 12);
  gtk_widget_set_margin_top(box, 12);
  gtk_widget_set_margin_bottom(box, 12);
  GtkWidget *lbl = gtk_label_new("Frame actions complete in G5.");
  gtk_widget_add_css_class(lbl, "muted");
  gtk_box_append(GTK_BOX(box), lbl);
  return box;
}

void frame_ui_create(App *a) {
  if (!a || !a->title_label)
    return;
  GtkWidget *btn = gtk_menu_button_new();
  gtk_menu_button_set_label(GTK_MENU_BUTTON(btn), "Screens");
  gtk_widget_set_sensitive(btn, FALSE);
  gtk_widget_set_tooltip_text(btn, "Screens actions complete in G5");
  GtkWidget *pop = gtk_popover_new();
  gtk_popover_set_child(GTK_POPOVER(pop), frame_ui_build_menu_box(a, pop));
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(btn), pop);
  gtk_header_bar_pack_end(GTK_HEADER_BAR(a->title_label), btn);
  ui_shell_register_module_button(a, "screens", btn);
}

void frame_ui_draw(App *a, cairo_t *cr) {
  (void)a;
  (void)cr;
}

void frame_drag_expand(App *a) { (void)a; }

void frame_drop(App *a, JsonArray *commands) {
  (void)a;
  (void)commands;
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
  return ids;
}

void frame_assign(App *a, const char *screen) {
  (void)a;
  (void)screen;
}
