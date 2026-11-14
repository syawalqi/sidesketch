#include "ui_internal.h"
#include <string.h>

struct UiInspector {
  App *app;
  UiHooks hooks;
  GtkWidget *panel;
  GtkWidget *header;
  GtkWidget *close_btn;
  GtkWidget *placeholder;
  GtkWidget *scroll;
  GtkWidget *content;
  GtkWidget *summary;
  GtkWidget *empty_hint;
  GtkWidget *dialogs_row;
  GtkWidget *proto_link_btn;
  GtkWidget *proto_start_btn;
  gboolean built;
  gboolean sensitive;
};

static void on_close_clicked(GtkButton *b, gpointer data) {
  (void)b;
  UiInspector *insp = data;
  if (insp && insp->app)
    ui_shell_set_properties(insp->app, FALSE, TRUE);
}

static void on_action_btn(GtkButton *b, gpointer data) {
  UiInspector *insp = data;
  const char *act = g_object_get_data(G_OBJECT(b), "action");
  if (insp && insp->app && act && insp->hooks.trigger_action)
    insp->hooks.trigger_action(insp->app, act);
}

static GtkWidget *inspector_action_btn(UiInspector *insp, const char *label,
                                       const char *action_name,
                                       const char *tip) {
  GtkWidget *b = gtk_button_new_with_label(label);
  if (tip)
    gtk_widget_set_tooltip_text(b, tip);
  g_object_set_data(G_OBJECT(b), "action", (gpointer)action_name);
  g_signal_connect(b, "clicked", G_CALLBACK(on_action_btn), insp);
  return b;
}

static void on_proto_start_clicked(GtkButton *b, gpointer data) {
  (void)b;
  UiInspector *insp = data;
  if (insp && insp->app)
    ui_shell_set_objects(insp->app, TRUE, TRUE, FALSE);
}

static void ensure_built(UiInspector *insp) {
  if (!insp || insp->built)
    return;
  insp->built = TRUE;

  if (insp->placeholder) {
    gtk_widget_destroy(insp->placeholder);
    insp->placeholder = NULL;
  }

  GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER,
                                 GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(scroll),
                                                  FALSE);

  GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_container_set_border_width(GTK_CONTAINER(content), 10);

  GtkWidget *summary = gtk_label_new("No selection");
  gtk_label_set_xalign(GTK_LABEL(summary), 0);
  gtk_label_set_ellipsize(GTK_LABEL(summary), PANGO_ELLIPSIZE_END);
  gtk_style_context_add_class(gtk_widget_get_style_context(summary), "heading");
  gtk_box_pack_start(GTK_BOX(content), summary, FALSE, FALSE, 0);

  GtkWidget *hint =
      gtk_label_new("Select objects on canvas to edit style and geometry.");
  gtk_label_set_xalign(GTK_LABEL(hint), 0);
  gtk_label_set_line_wrap(GTK_LABEL(hint), TRUE);
  gtk_style_context_add_class(gtk_widget_get_style_context(hint), "muted");
  gtk_box_pack_start(GTK_BOX(content), hint, FALSE, FALSE, 0);

  GtkWidget *body =
      insp->hooks.build_inspector_body ? insp->hooks.build_inspector_body(insp->app)
                                       : NULL;
  if (body) {
    insp->app->appearance = body;
    gtk_box_pack_start(GTK_BOX(content), body, FALSE, FALSE, 0);
  }

  GtkWidget *sep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
  gtk_box_pack_start(GTK_BOX(content), sep, FALSE, FALSE, 4);

  GtkWidget *proto_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  GtkWidget *proto_lbl = gtk_label_new("Navigation & framing");
  gtk_label_set_xalign(GTK_LABEL(proto_lbl), 0);
  gtk_style_context_add_class(gtk_widget_get_style_context(proto_lbl), "muted");
  gtk_box_pack_start(GTK_BOX(proto_box), proto_lbl, FALSE, FALSE, 0);
  GtkWidget *screens_btn = inspector_action_btn(
      insp, "Show Objects / Screens…", "show-objects",
      "Open Objects & Screens drawer to frame or configure screens (F2)");
  g_signal_connect(screens_btn, "clicked", G_CALLBACK(on_proto_start_clicked),
                   insp);
  gtk_box_pack_start(GTK_BOX(proto_box), screens_btn, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(content), proto_box, FALSE, FALSE, 0);

  gtk_container_add(GTK_CONTAINER(scroll), content);
  gtk_box_pack_start(GTK_BOX(insp->panel), scroll, TRUE, TRUE, 0);

  insp->scroll = scroll;
  insp->content = content;
  insp->summary = summary;
  insp->empty_hint = hint;
  insp->dialogs_row = proto_box;
  insp->proto_start_btn = screens_btn;
  gtk_widget_show_all(scroll);
  gtk_widget_set_sensitive(insp->content, insp->sensitive);
}

GtkWidget *ui_inspector_create(App *a, const UiHooks *hooks) {
  if (!a)
    return NULL;
  UiInspector *insp = g_new0(UiInspector, 1);
  insp->app = a;
  if (hooks)
    insp->hooks = *hooks;
  insp->sensitive = TRUE;

  GtkWidget *panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_name(panel, "properties-drawer");
  gtk_style_context_add_class(gtk_widget_get_style_context(panel), "quiet-drawer");
  gtk_style_context_add_class(gtk_widget_get_style_context(panel), "right");
  gtk_widget_set_size_request(panel, 264, -1);

  GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_style_context_add_class(gtk_widget_get_style_context(head),
                              "quiet-drawer-head");
  GtkWidget *title = gtk_label_new("Properties");
  gtk_label_set_xalign(GTK_LABEL(title), 0);
  gtk_style_context_add_class(gtk_widget_get_style_context(title),
                              "quiet-drawer-title");
  gtk_box_pack_start(GTK_BOX(head), title, TRUE, TRUE, 0);

  GtkWidget *close_btn = gtk_button_new_with_label("×");
  gtk_widget_set_tooltip_text(close_btn, "Close Properties (F3)");
  atk_object_set_name(gtk_widget_get_accessible(close_btn), "Close Properties");
  gtk_style_context_add_class(gtk_widget_get_style_context(close_btn),
                              "quiet-close");
  g_signal_connect(close_btn, "clicked", G_CALLBACK(on_close_clicked), insp);
  gtk_box_pack_end(GTK_BOX(head), close_btn, FALSE, FALSE, 0);

  gtk_box_pack_start(GTK_BOX(panel), head, FALSE, FALSE, 0);
  gtk_widget_show_all(head);
  gtk_widget_set_no_show_all(panel, TRUE);
  gtk_widget_hide(panel);

  insp->panel = panel;
  insp->header = head;
  insp->close_btn = close_btn;
  a->inspector = insp;
  return panel;
}

void ui_inspector_free(App *a) {
  if (!a || !a->inspector)
    return;
  a->appearance = NULL;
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
  UiInspector *insp = a->inspector;
  gboolean was_visible = gtk_widget_get_visible(insp->panel);
  if (visible)
    ensure_built(insp);
  if (drawer_width > 0)
    gtk_widget_set_size_request(insp->panel, drawer_width, -1);
  gtk_widget_set_visible(insp->panel, visible);
  if (visible) {
    ui_inspector_refresh(a);
    if (!was_visible && insp->hooks.sync_inspector)
      insp->hooks.sync_inspector(a);
  }
}

void ui_inspector_refresh(App *a) {
  if (!a || !a->inspector)
    return;
  UiInspector *insp = a->inspector;
  if (!insp->built || !gtk_widget_get_visible(insp->panel))
    return;

  guint count = a->selection ? g_hash_table_size(a->selection) : 0;
  if (insp->summary) {
    if (count == 0)
      gtk_label_set_text(GTK_LABEL(insp->summary), "No selection");
    else if (count == 1)
      gtk_label_set_text(GTK_LABEL(insp->summary), "Selected object");
    else {
      char *text = g_strdup_printf("%u objects selected", count);
      gtk_label_set_text(GTK_LABEL(insp->summary), text);
      g_free(text);
    }
  }
  if (insp->empty_hint)
    gtk_widget_set_visible(insp->empty_hint, count == 0);
  if (a->appearance)
    gtk_widget_set_visible(a->appearance, count > 0);
}

void ui_inspector_set_sensitive(App *a, gboolean enabled) {
  if (!a || !a->inspector)
    return;
  a->inspector->sensitive = enabled;
  if (a->inspector->content)
    gtk_widget_set_sensitive(a->inspector->content, enabled);
  if (a->inspector->close_btn)
    gtk_widget_set_sensitive(a->inspector->close_btn, enabled);
}
