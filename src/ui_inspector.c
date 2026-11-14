#include "ui_internal.h"

struct UiInspector {
  App *app;
  UiHooks hooks;
  GtkWidget *panel;
  gboolean built;
};

static void on_close_clicked(GtkButton *b, gpointer data) {
  (void)b;
  App *a = data;
  if (a)
    ui_shell_set_properties(a, FALSE, TRUE);
}

static void ensure_built(UiInspector *ui) {
  if (!ui || ui->built || !ui->panel)
    return;
  ui->built = TRUE;

  GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_add_css_class(head, "quiet-drawer-head");
  GtkWidget *title = gtk_label_new("Properties");
  gtk_widget_add_css_class(title, "quiet-drawer-title");
  gtk_widget_set_hexpand(title, TRUE);
  gtk_label_set_xalign(GTK_LABEL(title), 0);
  gtk_box_append(GTK_BOX(head), title);

  GtkWidget *close_btn = gtk_button_new_with_label("×");
  gtk_widget_add_css_class(close_btn, "quiet-close");
  gtk_accessible_update_property(GTK_ACCESSIBLE(close_btn),
                                 GTK_ACCESSIBLE_PROPERTY_LABEL,
                                 "Close properties", -1);
  g_signal_connect(close_btn, "clicked", G_CALLBACK(on_close_clicked), ui->app);
  gtk_box_append(GTK_BOX(head), close_btn);
  gtk_box_append(GTK_BOX(ui->panel), head);

  GtkWidget *note = gtk_label_new(
      "Properties & typography inspector completes in G4.\n"
      "Select shapes cleanly once G2 editing & G4 controls land.");
  gtk_label_set_wrap(GTK_LABEL(note), TRUE);
  gtk_label_set_xalign(GTK_LABEL(note), 0);
  gtk_widget_add_css_class(note, "quiet-insp-muted");
  gtk_widget_set_margin_start(note, 12);
  gtk_widget_set_margin_end(note, 12);
  gtk_widget_set_margin_top(note, 12);
  gtk_box_append(GTK_BOX(ui->panel), note);
}

GtkWidget *ui_inspector_create(App *a, const UiHooks *hooks) {
  if (!a || a->inspector)
    return a && a->inspector ? a->inspector->panel : NULL;
  UiInspector *ui = g_new0(UiInspector, 1);
  ui->app = a;
  if (hooks)
    ui->hooks = *hooks;
  ui->panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_add_css_class(ui->panel, "quiet-drawer");
  gtk_widget_add_css_class(ui->panel, "right");
  gtk_widget_set_visible(ui->panel, FALSE);
  a->inspector = ui;
  return ui->panel;
}

void ui_inspector_free(App *a) {
  if (!a || !a->inspector)
    return;
  g_free(a->inspector);
  a->inspector = NULL;
}

GtkWidget *ui_inspector_panel(App *a) {
  return a && a->inspector ? a->inspector->panel : NULL;
}

gboolean ui_inspector_is_built(App *a) {
  return a && a->inspector ? a->inspector->built : FALSE;
}

void ui_inspector_set_visible(App *a, gboolean visible, int drawer_width) {
  if (!a || !a->inspector || !a->inspector->panel)
    return;
  UiInspector *ui = a->inspector;
  if (drawer_width > 0)
    gtk_widget_set_size_request(ui->panel, drawer_width, -1);
  if (visible) {
    ensure_built(ui);
    gtk_widget_set_visible(ui->panel, TRUE);
  } else {
    gtk_widget_set_visible(ui->panel, FALSE);
  }
}

void ui_inspector_refresh(App *a) { (void)a; }

void ui_inspector_set_sensitive(App *a, gboolean enabled) {
  if (a && a->inspector && a->inspector->panel)
    gtk_widget_set_sensitive(a->inspector->panel, enabled);
}

gboolean ui_inspector_owns_widget(App *a, GtkWidget *w) {
  if (!a || !a->inspector || !a->inspector->panel || !w)
    return FALSE;
  return w == a->inspector->panel ||
         gtk_widget_is_ancestor(w, a->inspector->panel);
}

gboolean ui_inspector_commit_focused(App *a) {
  (void)a;
  return TRUE;
}

gboolean ui_inspector_revert_focused(App *a) {
  (void)a;
  return FALSE;
}

void ui_inspector_cancel_pending(App *a, const char *status_msg) {
  (void)a;
  (void)status_msg;
}

const char *ui_inspector_error_text(App *a) {
  (void)a;
  return "";
}
