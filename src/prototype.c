#include "ui_internal.h"

struct Prototype {
  App *app;
  GtkWidget *proto_btn;
  GtkWidget *play_btn;
};

void prototype_create(App *a, GtkWidget *overlay) {
  (void)overlay;
  if (!a || a->prototype)
    return;
  Prototype *p = g_new0(Prototype, 1);
  p->app = a;

  p->proto_btn = gtk_toggle_button_new_with_label("Prototype");
  gtk_widget_set_sensitive(p->proto_btn, FALSE);
  gtk_widget_set_tooltip_text(p->proto_btn, "Prototype mode completes in G5");
  gtk_header_bar_pack_end(GTK_HEADER_BAR(a->title_label), p->proto_btn);
  ui_shell_register_module_button(a, "prototype", p->proto_btn);

  p->play_btn = gtk_button_new_with_label("Play");
  gtk_widget_set_sensitive(p->play_btn, FALSE);
  gtk_widget_set_tooltip_text(p->play_btn, "Prototype Play completes in G5");
  gtk_header_bar_pack_end(GTK_HEADER_BAR(a->title_label), p->play_btn);
  ui_shell_register_module_button(a, "play", p->play_btn);

  a->prototype = p;
}

void prototype_free(App *a) {
  if (!a || !a->prototype)
    return;
  g_free(a->prototype);
  a->prototype = NULL;
}

gboolean prototype_play(App *a) {
  (void)a;
  return FALSE;
}

void prototype_exit(App *a) { (void)a; }
void prototype_back(App *a) { (void)a; }
void prototype_restart(App *a) { (void)a; }
const char *prototype_active(App *a) {
  (void)a;
  return "";
}
void prototype_resize(App *a) { (void)a; }
gboolean prototype_draw(App *a, cairo_t *cr) {
  (void)a;
  (void)cr;
  return FALSE;
}
void prototype_overlay(App *a, cairo_t *cr) {
  (void)a;
  (void)cr;
}
void prototype_cancel_link(App *a) { (void)a; }
void prototype_set_start(App *a) { (void)a; }
void prototype_edit_interaction(App *a) { (void)a; }
