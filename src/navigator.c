#include "ui_internal.h"

struct Navigator {
  App *app;
  GtkWidget *panel;
  GtkWidget *toggle_btn;
};

static void on_toggle_clicked(GtkToggleButton *b, gpointer data) {
  App *a = data;
  if (a)
    ui_shell_on_navigator_changed(a, gtk_toggle_button_get_active(b), TRUE);
}

static void on_close_clicked(GtkButton *b, gpointer data) {
  (void)b;
  App *a = data;
  if (a)
    ui_shell_set_objects(a, FALSE, TRUE, FALSE);
}

void navigator_create(App *a, GtkWidget *host) {
  if (!a || a->navigator)
    return;
  Navigator *n = g_new0(Navigator, 1);
  n->app = a;
  n->panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_visible(n->panel, FALSE);

  GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_add_css_class(head, "quiet-drawer-head");
  GtkWidget *title = gtk_label_new("Objects & Screens");
  gtk_widget_add_css_class(title, "quiet-drawer-title");
  gtk_widget_set_hexpand(title, TRUE);
  gtk_label_set_xalign(GTK_LABEL(title), 0);
  gtk_box_append(GTK_BOX(head), title);

  GtkWidget *close_btn = gtk_button_new_with_label("×");
  gtk_widget_add_css_class(close_btn, "quiet-close");
  gtk_accessible_update_property(GTK_ACCESSIBLE(close_btn),
                                 GTK_ACCESSIBLE_PROPERTY_LABEL,
                                 "Close objects panel", -1);
  g_signal_connect(close_btn, "clicked", G_CALLBACK(on_close_clicked), a);
  gtk_box_append(GTK_BOX(head), close_btn);
  gtk_box_append(GTK_BOX(n->panel), head);

  GtkWidget *note = gtk_label_new(
      "Virtualized GtkListView Objects/Screens navigator completes in G5.");
  gtk_label_set_wrap(GTK_LABEL(note), TRUE);
  gtk_label_set_xalign(GTK_LABEL(note), 0);
  gtk_widget_add_css_class(note, "quiet-insp-muted");
  gtk_widget_set_margin_start(note, 12);
  gtk_widget_set_margin_end(note, 12);
  gtk_widget_set_margin_top(note, 12);
  gtk_box_append(GTK_BOX(n->panel), note);

  gtk_box_append(GTK_BOX(host), n->panel);
  ui_shell_register_navigator_panel(a, n->panel);

  n->toggle_btn = gtk_toggle_button_new_with_label("Objects");
  gtk_widget_set_tooltip_text(n->toggle_btn,
                              "Show or hide Objects & Screens (F2)");
  gtk_accessible_update_property(GTK_ACCESSIBLE(n->toggle_btn),
                                 GTK_ACCESSIBLE_PROPERTY_LABEL, "Objects", -1);
  g_signal_connect(n->toggle_btn, "toggled", G_CALLBACK(on_toggle_clicked), a);
  gtk_header_bar_pack_end(GTK_HEADER_BAR(a->title_label), n->toggle_btn);
  ui_shell_register_module_button(a, "objects", n->toggle_btn);

  a->navigator = n;
}

void navigator_toggle(App *a, gboolean search) {
  (void)search;
  if (a)
    ui_shell_toggle_objects(a, TRUE, search);
}

void navigator_refresh(App *a) { (void)a; }

void navigator_free(App *a) {
  if (!a || !a->navigator)
    return;
  g_free(a->navigator);
  a->navigator = NULL;
}

gboolean navigator_visible(App *a) {
  return ui_shell_objects_visible(a);
}

void navigator_focus(App *a, const char *id) {
  (void)a;
  (void)id;
}

void navigator_close_cleanup(App *a) { (void)a; }

gboolean navigator_has_pending_update(App *a) {
  (void)a;
  return FALSE;
}

gboolean navigator_is_screens_tab(App *a) {
  (void)a;
  return FALSE;
}
