#include "ui_internal.h"
#include <string.h>

#define UI_NARROW_THRESHOLD 740
#define UI_MIN_CANVAS_WIDTH 360
#define UI_LEFT_WIDE 248
#define UI_LEFT_NARROW 232
#define UI_RIGHT_WIDE 264
#define UI_RIGHT_NARROW 244

struct UiShell {
  App *app;
  UiHooks hooks;

  /* Requested user preferences vs runtime effective visibility. */
  gboolean req_objects;
  gboolean req_properties;
  UiSidePanel last_side;
  gboolean eff_objects;
  gboolean eff_properties;
  gboolean interface_hidden;

  /* Play mode snapshot so entering Play never overwrites user prefs. */
  gboolean play_saved;
  gboolean play_had_interface_hidden;
  gboolean play_had_toolbar_hidden;
  gboolean play_saved_have_area;
  int play_saved_area_w, play_saved_area_h;

  /* Re-entrancy and layout/camera preservation state. */
  gboolean syncing;
  int last_win_w, last_win_h;
  gboolean have_area_alloc;
  int prev_area_w, prev_area_h;
  guint layout_idle_id;
  gboolean pending_effective_state;
  gboolean pending_dock_margins;
  int pending_dock_w;

  /* Registered module chrome & panels (set before ui_shell_finalize). */
  GtkWidget *nav_panel;
  GtkWidget *mod_objects_btn;
  GtkWidget *mod_screens_btn;
  GtkWidget *mod_prototype_btn;
  GtkWidget *mod_play_btn;
  GtkWidget *screens_detached_pop;

  /* Header & cluster containers */
  GtkWidget *app_stack;
  GtkWidget *home_page;
  GtkWidget *root;
  GtkWidget *workspace;
  GtkWidget *overlay;
  GtkWidget *header_left;
  GtkWidget *header_right;
  GtkWidget *app_menu_btn;
  GtkWidget *left_sep1;
  GtkWidget *home_brand_lbl;
  GtkWidget *doc_title_label;
  GtkWidget *save_badge;
  GtkWidget *left_sep2;
  GtkWidget *undo_btn;
  GtkWidget *redo_btn;
  GtkWidget *home_return_btn;
  GtkWidget *home_theme_btn;
  GtkWidget *objects_btn;
  GtkWidget *properties_btn;
  GtkWidget *screens_btn;
  GtkWidget *prototype_btn;
  GtkWidget *right_play_sep;
  GtkWidget *play_btn;
  GtkWidget *right_end_sep;
  GtkWidget *overflow_btn;
  GtkWidget *overflow_popover;
  GtkWidget *overflow_redo_btn;
  GtkWidget *overflow_screens_box;
  GtkWidget *overflow_proto_btn;

  /* Bottom dock & popovers */
  GtkWidget *shapes_btn;
  GtkWidget *shapes_popover;
  GtkWidget *more_btn;
  GtkWidget *more_popover;
  GtkWidget *more_grid_check;
  GtkWidget *more_snap_check;

  /* Bottom status bar & overlays */
  GtkWidget *status_bar;
  GtkWidget *status_props_btn;
  GtkWidget *zoom_out_btn;
  GtkWidget *zoom_reset_btn;
  GtkWidget *zoom_in_btn;
  GtkWidget *fit_btn;
  GtkWidget *settings_btn;
  GtkWidget *settings_popover;
  GtkWidget *restore_btn;
};

static void set_class(GtkWidget *w, const char *cls, gboolean on) {
  if (!w || !cls)
    return;
  if (on)
    gtk_widget_add_css_class(w, cls);
  else
    gtk_widget_remove_css_class(w, cls);
}

static void set_acc_name(GtkWidget *w, const char *name) {
  if (!w || !name)
    return;
  g_object_set_data_full(G_OBJECT(w), "ld-acc-name", g_strdup(name), g_free);
  gtk_accessible_update_property(GTK_ACCESSIBLE(w),
                                 GTK_ACCESSIBLE_PROPERTY_LABEL, name, -1);
}

static void set_margins(GtkWidget *w, int m) {
  gtk_widget_set_margin_start(w, m);
  gtk_widget_set_margin_end(w, m);
  gtk_widget_set_margin_top(w, m);
  gtk_widget_set_margin_bottom(w, m);
}

static GtkWidget *make_vsep(void) {
  GtkWidget *sep = gtk_separator_new(GTK_ORIENTATION_VERTICAL);
  gtk_widget_add_css_class(sep, "quiet-vsep");
  gtk_widget_set_margin_start(sep, 2);
  gtk_widget_set_margin_end(sep, 2);
  return sep;
}

static void popdown_all(UiShell *s) {
  if (!s)
    return;
  if (s->app && s->app->popover)
    gtk_popover_popdown(GTK_POPOVER(s->app->popover));
  if (s->overflow_popover)
    gtk_popover_popdown(GTK_POPOVER(s->overflow_popover));
  if (s->shapes_popover)
    gtk_popover_popdown(GTK_POPOVER(s->shapes_popover));
  if (s->more_popover)
    gtk_popover_popdown(GTK_POPOVER(s->more_popover));
  if (s->settings_popover)
    gtk_popover_popdown(GTK_POPOVER(s->settings_popover));
  if (s->screens_detached_pop)
    gtk_popover_popdown(GTK_POPOVER(s->screens_detached_pop));
  if (s->screens_btn && GTK_IS_MENU_BUTTON(s->screens_btn)) {
    GtkPopover *p = gtk_menu_button_get_popover(GTK_MENU_BUTTON(s->screens_btn));
    if (p)
      gtk_popover_popdown(p);
  }
  if (s->app && s->app->html_status && GTK_IS_MENU_BUTTON(s->app->html_status)) {
    GtkPopover *p =
        gtk_menu_button_get_popover(GTK_MENU_BUTTON(s->app->html_status));
    if (p)
      gtk_popover_popdown(p);
  }
}

static int effective_window_width(UiShell *s) {
  if (s->last_win_w > 0)
    return s->last_win_w;
  if (s->app && s->app->window) {
    int w = gtk_widget_get_width(s->app->window);
    if (w > 1)
      return w;
  }
  return 1280;
}

static void sync_save_failure_chrome(App *a, UiShell *s, gboolean on_home) {
  if (!a || !s)
    return;
  if (s->save_badge && a->doc) {
    set_class(s->save_badge, "dirty", FALSE);
    set_class(s->save_badge, "error", FALSE);
    if (a->save_failed) {
      gtk_label_set_text(GTK_LABEL(s->save_badge), "SAVE FAILED");
      set_class(s->save_badge, "error", TRUE);
      gtk_widget_set_tooltip_text(
          s->save_badge,
          "Current drawing failed to save — fix its location or use Save As");
    } else if (a->doc->dirty) {
      gtk_label_set_text(GTK_LABEL(s->save_badge), "Saving…");
      set_class(s->save_badge, "dirty", TRUE);
      gtk_widget_set_tooltip_text(s->save_badge, NULL);
    } else {
      gtk_label_set_text(GTK_LABEL(s->save_badge), "Saved");
      gtk_widget_set_tooltip_text(s->save_badge, NULL);
    }
    gtk_widget_set_visible(s->save_badge, !on_home || a->save_failed);
  }
  if (s->status_bar)
    set_class(s->status_bar, "error", a->save_failed);
  if (s->restore_btn) {
    if (a->save_failed) {
      gtk_button_set_label(GTK_BUTTON(s->restore_btn),
                           "SAVE FAILED · Show interface · Tab");
      set_class(s->restore_btn, "error", TRUE);
      set_acc_name(s->restore_btn, "Save failed, Show interface");
      gtk_widget_set_tooltip_text(
          s->restore_btn,
          "Save failed — restore workspace controls to check or Save As (Tab)");
    } else {
      gtk_button_set_label(GTK_BUTTON(s->restore_btn), "Show interface · Tab");
      set_class(s->restore_btn, "error", FALSE);
      set_acc_name(s->restore_btn, "Show interface");
      gtk_widget_set_tooltip_text(s->restore_btn,
                                  "Restore workspace controls (Tab)");
    }
  }
}

static void apply_effective_state(UiShell *s) {
  if (!s || !s->app)
    return;
  App *a = s->app;
  int win_w = effective_window_width(s);
  gboolean narrow = win_w < UI_NARROW_THRESHOLD;
  int left_w = narrow ? UI_LEFT_NARROW : UI_LEFT_WIDE;
  int right_w = narrow ? UI_RIGHT_NARROW : UI_RIGHT_WIDE;

  gboolean on_home = ui_start_is_visible(a);
  gboolean want_obj = s->req_objects;
  gboolean want_prop = s->req_properties;

  if (a->playing || s->interface_hidden || on_home) {
    want_obj = FALSE;
    want_prop = FALSE;
  } else if (want_obj && want_prop) {
    if (narrow || (win_w - left_w - right_w) < UI_MIN_CANVAS_WIDTH) {
      if (s->last_side == UI_SIDE_PROPERTIES)
        want_obj = FALSE;
      else
        want_prop = FALSE;
    }
  } else if (want_obj && (win_w - left_w) < UI_MIN_CANVAS_WIDTH) {
    want_obj = FALSE;
  } else if (want_prop && (win_w - right_w) < UI_MIN_CANVAS_WIDTH) {
    want_prop = FALSE;
  }

  s->eff_objects = want_obj;
  s->eff_properties = want_prop;

  s->syncing = TRUE;
  if (s->nav_panel) {
    gtk_widget_set_size_request(s->nav_panel, left_w, -1);
    if (want_obj) {
      gtk_widget_set_visible(s->nav_panel, TRUE);
      navigator_refresh(a);
    } else {
      GtkWidget *focus =
          a->window ? gtk_window_get_focus(GTK_WINDOW(a->window)) : NULL;
      gboolean had_focus =
          focus &&
          (focus == s->nav_panel || gtk_widget_is_ancestor(focus, s->nav_panel));
      navigator_close_cleanup(a);
      if (had_focus && a->area && !a->playing && !on_home)
        gtk_widget_grab_focus(a->area);
      gtk_widget_set_visible(s->nav_panel, FALSE);
    }
  }
  if (s->objects_btn) {
    set_class(s->objects_btn, "active", want_obj);
    if (GTK_IS_TOGGLE_BUTTON(s->objects_btn))
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(s->objects_btn), want_obj);
  }

  ui_inspector_set_visible(a, want_prop, right_w);
  if (s->properties_btn) {
    set_class(s->properties_btn, "active", want_prop);
    if (GTK_IS_TOGGLE_BUTTON(s->properties_btn))
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(s->properties_btn),
                                   want_prop);
  }

  /* Header, dock, status bar, Home vs Editor chrome, and restore control. */
  gboolean hide_chrome = !on_home && s->interface_hidden && !a->playing;
  gboolean show_editor_chrome = !on_home && !a->playing && !hide_chrome;
  if (a->title_label)
    gtk_widget_set_visible(a->title_label, on_home || !hide_chrome);
  if (s->home_brand_lbl)
    gtk_widget_set_visible(s->home_brand_lbl, on_home);
  if (s->doc_title_label)
    gtk_widget_set_visible(s->doc_title_label, !on_home);
  sync_save_failure_chrome(a, s, on_home);
  if (s->left_sep2)
    gtk_widget_set_visible(s->left_sep2, !on_home);
  if (s->undo_btn)
    gtk_widget_set_visible(s->undo_btn, !on_home);

  if (s->home_return_btn)
    gtk_widget_set_visible(s->home_return_btn, on_home);
  if (s->home_theme_btn)
    gtk_widget_set_visible(s->home_theme_btn, on_home);
  if (s->objects_btn)
    gtk_widget_set_visible(s->objects_btn, !on_home);
  if (s->properties_btn)
    gtk_widget_set_visible(s->properties_btn, !on_home);
  if (s->right_play_sep)
    gtk_widget_set_visible(s->right_play_sep, !on_home);
  if (s->play_btn)
    gtk_widget_set_visible(s->play_btn, !on_home);
  if (s->right_end_sep)
    gtk_widget_set_visible(s->right_end_sep, !on_home);

  if (s->status_bar)
    gtk_widget_set_visible(s->status_bar, show_editor_chrome);
  if (a->toolbar)
    gtk_widget_set_visible(a->toolbar,
                           show_editor_chrome && !a->toolbar_hidden);
  if (a->toolbar_toggle)
    gtk_widget_set_visible(a->toolbar_toggle, show_editor_chrome);
  if (s->restore_btn)
    gtk_widget_set_visible(s->restore_btn, hide_chrome);

  /* Responsive header overflow below 740 px (editor mode only). */
  if (s->redo_btn)
    gtk_widget_set_visible(s->redo_btn, !on_home && !narrow);
  if (s->screens_btn)
    gtk_widget_set_visible(s->screens_btn, !on_home && !narrow);
  if (s->prototype_btn)
    gtk_widget_set_visible(s->prototype_btn, !on_home && !narrow);
  if (s->overflow_btn)
    gtk_widget_set_visible(s->overflow_btn, !on_home && narrow);

  ui_start_on_window_width(a, win_w);
  s->syncing = FALSE;
}

static void on_action_clicked(GtkButton *b, gpointer data) {
  UiShell *s = data;
  const char *act = g_object_get_data(G_OBJECT(b), "action");
  GtkWidget *pop = g_object_get_data(G_OBJECT(b), "popover");
  if (pop)
    gtk_popover_popdown(GTK_POPOVER(pop));
  if (s && s->app && act && s->hooks.trigger_action)
    s->hooks.trigger_action(s->app, act);
}

static void on_tool_clicked(GtkButton *b, gpointer data) {
  UiShell *s = data;
  const char *tool = g_object_get_data(G_OBJECT(b), "tool");
  GtkWidget *pop = g_object_get_data(G_OBJECT(b), "popover");
  if (pop)
    gtk_popover_popdown(GTK_POPOVER(pop));
  if (s && s->app && tool && s->hooks.set_tool)
    s->hooks.set_tool(s->app, tool);
}

static void on_properties_toggled(GtkToggleButton *b, gpointer data) {
  UiShell *s = data;
  if (!s || s->syncing)
    return;
  ui_shell_set_properties(s->app, gtk_toggle_button_get_active(b), TRUE);
}

static void on_status_props_clicked(GtkButton *b, gpointer data) {
  (void)b;
  UiShell *s = data;
  if (s && s->app)
    ui_shell_set_properties(s->app, TRUE, TRUE);
}

static void on_restore_clicked(GtkButton *b, gpointer data) {
  (void)b;
  UiShell *s = data;
  if (s && s->app) {
    ui_shell_set_interface_hidden(s->app, FALSE);
    if (s->app->area)
      gtk_widget_grab_focus(s->app->area);
  }
}

static void on_zoom_out(GtkButton *b, gpointer data) {
  (void)b;
  UiShell *s = data;
  if (s && s->app && s->hooks.zoom_step)
    s->hooks.zoom_step(s->app, -1);
}

static void on_zoom_in(GtkButton *b, gpointer data) {
  (void)b;
  UiShell *s = data;
  if (s && s->app && s->hooks.zoom_step)
    s->hooks.zoom_step(s->app, 1);
}

static void on_zoom_reset(GtkButton *b, gpointer data) {
  (void)b;
  UiShell *s = data;
  if (s && s->app && s->hooks.zoom_step)
    s->hooks.zoom_step(s->app, 0);
}

static void on_hide_dock_clicked(GtkButton *b, gpointer data) {
  (void)b;
  UiShell *s = data;
  if (s && s->more_popover)
    gtk_popover_popdown(GTK_POPOVER(s->more_popover));
  if (s && s->app && s->hooks.trigger_action)
    s->hooks.trigger_action(s->app, "toggle-toolbar");
}

static void on_hide_interface_clicked(GtkButton *b, gpointer data) {
  (void)b;
  UiShell *s = data;
  if (s && s->more_popover)
    gtk_popover_popdown(GTK_POPOVER(s->more_popover));
  if (s && s->app) {
    ui_shell_set_interface_hidden(s->app, TRUE);
    if (s->app->area)
      gtk_widget_grab_focus(s->app->area);
  }
}

static void on_grid_toggled(GtkCheckButton *b, gpointer data) {
  UiShell *s = data;
  if (!s || !s->app || s->syncing)
    return;
  s->app->grid = gtk_check_button_get_active(b);
  if (s->hooks.save_settings)
    s->hooks.save_settings(s->app);
  app_refresh(s->app);
}

static void on_snap_toggled(GtkCheckButton *b, gpointer data) {
  UiShell *s = data;
  if (!s || !s->app || s->syncing)
    return;
  s->app->snap = gtk_check_button_get_active(b);
  if (s->hooks.save_settings)
    s->hooks.save_settings(s->app);
}

static void on_more_popover_show(GtkWidget *w, gpointer data) {
  (void)w;
  UiShell *s = data;
  if (!s || !s->app)
    return;
  s->syncing = TRUE;
  if (s->more_grid_check)
    gtk_check_button_set_active(GTK_CHECK_BUTTON(s->more_grid_check),
                                s->app->grid);
  if (s->more_snap_check)
    gtk_check_button_set_active(GTK_CHECK_BUTTON(s->more_snap_check),
                                s->app->snap);
  s->syncing = FALSE;
}

static void on_overflow_redo_clicked(GtkButton *b, gpointer data) {
  (void)b;
  UiShell *s = data;
  if (s && s->overflow_popover)
    gtk_popover_popdown(GTK_POPOVER(s->overflow_popover));
  if (s && s->app && s->hooks.trigger_action)
    s->hooks.trigger_action(s->app, "redo");
}

static void on_overflow_screens_clicked(GtkButton *b, gpointer data) {
  (void)b;
  UiShell *s = data;
  if (s && s->overflow_popover)
    gtk_popover_popdown(GTK_POPOVER(s->overflow_popover));
  if (s && s->screens_btn && GTK_IS_MENU_BUTTON(s->screens_btn)) {
    GtkPopover *p = gtk_menu_button_get_popover(GTK_MENU_BUTTON(s->screens_btn));
    if (p && s->overflow_btn) {
      g_object_ref(p);
      gtk_menu_button_set_popover(GTK_MENU_BUTTON(s->screens_btn), NULL);
      gtk_widget_set_parent(GTK_WIDGET(p), s->overflow_btn);
      s->screens_detached_pop = GTK_WIDGET(p);
      gtk_popover_popup(p);
    }
  }
}

static void on_overflow_proto_clicked(GtkButton *b, gpointer data) {
  (void)b;
  UiShell *s = data;
  if (s && s->overflow_popover)
    gtk_popover_popdown(GTK_POPOVER(s->overflow_popover));
  if (s && s->prototype_btn && GTK_IS_TOGGLE_BUTTON(s->prototype_btn))
    gtk_toggle_button_set_active(
        GTK_TOGGLE_BUTTON(s->prototype_btn),
        !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(s->prototype_btn)));
}

static void on_overflow_show(GtkWidget *w, gpointer data) {
  (void)w;
  UiShell *s = data;
  if (!s || !s->app)
    return;
  if (s->overflow_redo_btn && s->app->doc)
    gtk_widget_set_sensitive(s->overflow_redo_btn,
                             !g_queue_is_empty(&s->app->doc->redo));
  if (s->overflow_proto_btn && s->prototype_btn &&
      GTK_IS_TOGGLE_BUTTON(s->prototype_btn)) {
    gboolean active =
        gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(s->prototype_btn));
    gtk_button_set_label(GTK_BUTTON(s->overflow_proto_btn),
                         active ? "Exit prototype mode" : "Prototype mode");
  }
}

static void on_screens_closed(GtkPopover *p, gpointer data) {
  UiShell *s = data;
  if (!s || !s->screens_detached_pop || s->screens_detached_pop != GTK_WIDGET(p))
    return;
  gtk_widget_unparent(GTK_WIDGET(p));
  if (s->screens_btn && GTK_IS_MENU_BUTTON(s->screens_btn))
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(s->screens_btn), GTK_WIDGET(p));
  g_object_unref(p);
  s->screens_detached_pop = NULL;
}

static void on_history_icon_draw(GtkDrawingArea *area, cairo_t *cr, int width,
                                 int height, gpointer data) {
  gboolean redo = GPOINTER_TO_INT(data);
  GdkRGBA fg;
  gtk_widget_get_color(GTK_WIDGET(area), &fg);
  gdk_cairo_set_source_rgba(cr, &fg);
  cairo_set_line_width(cr, 1.5);
  cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
  cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
  double cx = width / 2.0, cy = height / 2.0;
  cairo_save(cr);
  cairo_translate(cr, cx, cy);
  if (redo)
    cairo_scale(cr, -1.0, 1.0);
  /* Curved undo arrow pointing top-left. */
  cairo_arc(cr, 0.5, 1.5, 4.5, -2.55, 0.45);
  cairo_stroke(cr);
  cairo_move_to(cr, -4.5, -4.2);
  cairo_line_to(cr, -3.5, -1.0);
  cairo_line_to(cr, -0.3, -1.8);
  cairo_stroke(cr);
  cairo_restore(cr);
}

static GtkWidget *make_history_btn(UiShell *s, gboolean redo,
                                   const char *action, const char *tip) {
  GtkWidget *b = gtk_button_new();
  GtkWidget *area = gtk_drawing_area_new();
  gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(area), 16);
  gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(area), 16);
  gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(area), on_history_icon_draw,
                                 GINT_TO_POINTER(redo), NULL);
  gtk_button_set_child(GTK_BUTTON(b), area);
  gtk_widget_add_css_class(b, "quiet-icon-btn");
  if (tip)
    gtk_widget_set_tooltip_text(b, tip);
  if (action)
    g_object_set_data(G_OBJECT(b), "action", (gpointer)action);
  g_signal_connect(b, "clicked", G_CALLBACK(on_action_clicked), s);
  return b;
}

static GtkWidget *make_header_btn(UiShell *s, const char *label,
                                  const char *action, const char *tip) {
  GtkWidget *b = label ? gtk_button_new_with_label(label) : gtk_button_new();
  if (tip)
    gtk_widget_set_tooltip_text(b, tip);
  if (action)
    g_object_set_data(G_OBJECT(b), "action", (gpointer)action);
  g_signal_connect(b, "clicked", G_CALLBACK(on_action_clicked), s);
  return b;
}

static GtkWidget *make_dock_tool(UiShell *s, const char *label, const char *tool,
                                 const char *tip, GtkWidget *popover) {
  GtkWidget *b = gtk_button_new_with_label(label);
  if (tip)
    gtk_widget_set_tooltip_text(b, tip);
  g_object_set_data(G_OBJECT(b), "tool", (gpointer)tool);
  if (popover)
    g_object_set_data(G_OBJECT(b), "popover", popover);
  g_signal_connect(b, "clicked", G_CALLBACK(on_tool_clicked), s);
  return b;
}

static GtkWidget *make_pop_action(UiShell *s, const char *label,
                                  const char *action, GtkWidget *popover) {
  GtkWidget *b = gtk_button_new_with_label(label);
  g_object_set_data(G_OBJECT(b), "action", (gpointer)action);
  g_object_set_data(G_OBJECT(b), "popover", popover);
  g_signal_connect(b, "clicked", G_CALLBACK(on_action_clicked), s);
  return b;
}

static void on_home_return_clicked(GtkButton *b, gpointer data) {
  (void)b;
  UiShell *s = data;
  if (s && s->app)
    ui_start_show_editor(s->app, FALSE);
}

static void on_home_theme_clicked(GtkButton *b, gpointer data) {
  (void)b;
  UiShell *s = data;
  if (s && s->app && s->hooks.toggle_theme)
    s->hooks.toggle_theme(s->app);
}

void ui_shell_register_module_button(App *a, const char *role, GtkWidget *btn) {
  if (!a || !a->shell || !role || !btn)
    return;
  UiShell *s = a->shell;
  if (!strcmp(role, "objects"))
    s->mod_objects_btn = btn;
  else if (!strcmp(role, "screens"))
    s->mod_screens_btn = btn;
  else if (!strcmp(role, "prototype"))
    s->mod_prototype_btn = btn;
  else if (!strcmp(role, "play"))
    s->mod_play_btn = btn;
}

void ui_shell_register_navigator_panel(App *a, GtkWidget *panel) {
  if (!a || !a->shell)
    return;
  a->shell->nav_panel = panel;
}

void ui_shell_create(App *a, const UiHooks *hooks, GtkWidget **out_workspace,
                     GtkWidget **out_overlay) {
  UiShell *s = g_new0(UiShell, 1);
  s->app = a;
  if (hooks)
    s->hooks = *hooks;
  s->last_side = UI_SIDE_OBJECTS;
  a->shell = s;

  /* 1. Compact HeaderBar (`a->title_label`) */
  GtkWidget *hbar = gtk_header_bar_new();
  gtk_header_bar_set_show_title_buttons(GTK_HEADER_BAR(hbar), FALSE);
  gtk_widget_add_css_class(hbar, "quiet-header");
  a->title_label = hbar;
  if (s->hooks.build_chrome)
    s->hooks.build_chrome(a);

  /* Replace GTK centered title widget with zero-width spacer so narrow headers
   * never reserve dead space between left and right tool clusters. */
  GtkWidget *empty_title = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_header_bar_set_title_widget(GTK_HEADER_BAR(hbar), empty_title);

  GtkWidget *left = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  GtkWidget *app_menu = gtk_menu_button_new();
  gtk_menu_button_set_label(GTK_MENU_BUTTON(app_menu), "☰");
  gtk_widget_add_css_class(app_menu, "quiet-icon-btn");
  gtk_widget_set_tooltip_text(app_menu, "Drawings and files");
  set_acc_name(app_menu, "Application menu");
  if (s->hooks.build_menu_popover)
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(app_menu),
                                s->hooks.build_menu_popover(a, app_menu));
  gtk_box_append(GTK_BOX(left), app_menu);
  GtkWidget *left_sep1 = make_vsep();
  gtk_box_append(GTK_BOX(left), left_sep1);

  GtkWidget *home_brand = gtk_label_new("SideSketch");
  gtk_widget_add_css_class(home_brand, "quiet-doc-title");
  gtk_widget_set_visible(home_brand, FALSE);
  gtk_box_append(GTK_BOX(left), home_brand);

  GtkWidget *doc_title = gtk_label_new("Untitled");
  gtk_label_set_ellipsize(GTK_LABEL(doc_title), PANGO_ELLIPSIZE_END);
  gtk_label_set_width_chars(GTK_LABEL(doc_title), 6);
  gtk_label_set_max_width_chars(GTK_LABEL(doc_title), 22);
  gtk_widget_add_css_class(doc_title, "quiet-doc-title");
  gtk_box_append(GTK_BOX(left), doc_title);

  GtkWidget *badge = gtk_label_new("Saved");
  gtk_widget_set_valign(badge, GTK_ALIGN_CENTER);
  gtk_widget_set_margin_start(badge, 2);
  gtk_widget_set_margin_end(badge, 2);
  gtk_widget_add_css_class(badge, "quiet-badge");
  gtk_box_append(GTK_BOX(left), badge);
  GtkWidget *left_sep2 = make_vsep();
  gtk_box_append(GTK_BOX(left), left_sep2);

  GtkWidget *undo = make_history_btn(s, FALSE, "undo", "Undo (Ctrl+Z)");
  set_acc_name(undo, "Undo");
  GtkWidget *redo = make_history_btn(s, TRUE, "redo", "Redo (Ctrl+Shift+Z)");
  set_acc_name(redo, "Redo");
  gtk_box_append(GTK_BOX(left), undo);
  gtk_box_append(GTK_BOX(left), redo);
  gtk_header_bar_pack_start(GTK_HEADER_BAR(hbar), left);

  /* Empty, non-height-reserving titlebar scaffold preserves GTK CSD resizing
   * without letting GTK auto-hide app controls in fullscreen or spawn a
   * duplicate default headerbar. */
  GtkWidget *titlebar_scaffold = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_add_css_class(titlebar_scaffold, "quiet-titlebar-scaffold");
  gtk_widget_set_size_request(titlebar_scaffold, 0, 0);
  gtk_window_set_titlebar(GTK_WINDOW(a->window), titlebar_scaffold);

  s->header_left = left;
  s->app_menu_btn = app_menu;
  s->left_sep1 = left_sep1;
  s->home_brand_lbl = home_brand;
  s->doc_title_label = doc_title;
  s->save_badge = badge;
  s->left_sep2 = left_sep2;
  s->undo_btn = undo;
  s->redo_btn = redo;

  /* 2. Persistent vertical window-content container (`hbar` above `stack`) */
  GtkWidget *shell_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_hexpand(shell_box, TRUE);
  gtk_widget_set_vexpand(shell_box, TRUE);

  GtkWidget *stack = gtk_stack_new();
  gtk_stack_set_transition_type(GTK_STACK(stack), GTK_STACK_TRANSITION_TYPE_NONE);
  gtk_stack_set_hhomogeneous(GTK_STACK(stack), FALSE);
  gtk_stack_set_vhomogeneous(GTK_STACK(stack), FALSE);
  gtk_widget_set_hexpand(stack, TRUE);
  gtk_widget_set_vexpand(stack, TRUE);
  GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  GtkWidget *workspace = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_set_hexpand(workspace, TRUE);
  gtk_widget_set_vexpand(workspace, TRUE);
  GtkWidget *overlay = gtk_overlay_new();
  gtk_widget_set_hexpand(overlay, TRUE);
  gtk_widget_set_vexpand(overlay, TRUE);

  gtk_box_append(GTK_BOX(shell_box), hbar);
  gtk_box_append(GTK_BOX(shell_box), stack);
  gtk_window_set_child(GTK_WINDOW(a->window), shell_box);
  gtk_stack_add_named(GTK_STACK(stack), root, "editor");
  GtkWidget *home_page = ui_start_build(a, &s->hooks);
  if (home_page)
    gtk_stack_add_named(GTK_STACK(stack), home_page, "home");
  gtk_stack_set_visible_child_name(GTK_STACK(stack), "editor");
  gtk_box_append(GTK_BOX(root), workspace);

  s->app_stack = stack;
  s->home_page = home_page;
  s->root = root;
  s->workspace = workspace;
  s->overlay = overlay;

  a->area = gtk_drawing_area_new();
  app_navigation_init(a);
  gtk_widget_set_focusable(a->area, TRUE);
  gtk_widget_set_hexpand(a->area, TRUE);
  gtk_widget_set_vexpand(a->area, TRUE);
  gtk_overlay_set_child(GTK_OVERLAY(overlay), a->area);

  /* 3. Bottom compact floating dock (`a->toolbar`) */
  GtkWidget *dock = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 3);
  gtk_widget_add_css_class(dock, "toolbar");
  gtk_widget_add_css_class(dock, "quiet-dock");
  gtk_widget_set_halign(dock, GTK_ALIGN_CENTER);
  gtk_widget_set_valign(dock, GTK_ALIGN_END);
  gtk_widget_set_margin_bottom(dock, 12);
  gtk_widget_set_margin_start(dock, 12);
  gtk_widget_set_margin_end(dock, 52);

  gtk_box_append(
      GTK_BOX(dock),
      make_dock_tool(s, "Select", "select", "Select and move (V)", NULL));

  GtkWidget *shapes = gtk_menu_button_new();
  g_object_set_data(G_OBJECT(shapes), "shapes", GINT_TO_POINTER(1));
  gtk_menu_button_set_label(GTK_MENU_BUTTON(shapes), "Shapes ▾");
  gtk_widget_set_tooltip_text(shapes, "Drawing shapes and secondary tools");
  GtkWidget *spop = gtk_popover_new(),
            *slist = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
  set_margins(slist, 10);
  const char *types[] = {"rectangle", "rounded", "ellipse", "triangle",
                         "diamond",   "hexagon", "arrow",   "line",
                         "pen",       "text",    "erase"},
             *names[] = {"Rectangle  R", "Rounded rectangle",
                         "Circle / ellipse  C", "Triangle",
                         "Diamond", "Hexagon",
                         "Arrow  A", "Line  L",
                         "Pen  P", "Text  T",
                         "Erase  E"};
  for (guint i = 0; i < G_N_ELEMENTS(types); i++)
    gtk_box_append(GTK_BOX(slist),
                   make_dock_tool(s, names[i], types[i], NULL, spop));
  gtk_popover_set_child(GTK_POPOVER(spop), slist);
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(shapes), spop);
  gtk_box_append(GTK_BOX(dock), shapes);

  gtk_box_append(
      GTK_BOX(dock),
      make_dock_tool(s, "Arrow", "arrow",
                     "Arrow (A); F toggles elbow routing", NULL));
  gtk_box_append(GTK_BOX(dock),
                 make_dock_tool(s, "Pen", "pen", "Freehand drawing (P)", NULL));
  gtk_box_append(GTK_BOX(dock),
                 make_dock_tool(s, "Text", "text", "Text (T)", NULL));

  GtkWidget *more = gtk_menu_button_new();
  gtk_menu_button_set_label(GTK_MENU_BUTTON(more), "⋯");
  gtk_widget_add_css_class(more, "quiet-icon-btn");
  gtk_widget_set_tooltip_text(more, "More tools, canvas, and view actions");
  set_acc_name(more, "More tools");
  GtkWidget *mpop = gtk_popover_new(),
            *mlist = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
  set_margins(mlist, 10);
  gtk_box_append(GTK_BOX(mlist),
                 make_dock_tool(s, "Line  L", "line", NULL, mpop));
  gtk_box_append(GTK_BOX(mlist),
                 make_dock_tool(s, "Erase  E", "erase", NULL, mpop));
  gtk_box_append(GTK_BOX(mlist), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
  GtkWidget *grid_chk = gtk_check_button_new_with_label("Show dot grid");
  gtk_check_button_set_active(GTK_CHECK_BUTTON(grid_chk), a->grid);
  g_signal_connect(grid_chk, "toggled", G_CALLBACK(on_grid_toggled), s);
  gtk_box_append(GTK_BOX(mlist), grid_chk);
  GtkWidget *snap_chk =
      gtk_check_button_new_with_label("Snap to grid (24 units)");
  gtk_check_button_set_active(GTK_CHECK_BUTTON(snap_chk), a->snap);
  g_signal_connect(snap_chk, "toggled", G_CALLBACK(on_snap_toggled), s);
  gtk_box_append(GTK_BOX(mlist), snap_chk);
  gtk_box_append(GTK_BOX(mlist),
                 make_pop_action(s, "Fit drawing  1", "fit", mpop));
  gtk_box_append(GTK_BOX(mlist),
                 make_pop_action(s, "Text and fill…", "typography", mpop));
  gtk_box_append(GTK_BOX(mlist),
                 make_pop_action(s, "Shape and paint…", "visual", mpop));
  gtk_box_append(GTK_BOX(mlist),
                 make_pop_action(s, "Shared history…", "history", mpop));
  gtk_box_append(GTK_BOX(mlist), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
  GtkWidget *hide_dock_btn = gtk_button_new_with_label("Hide dock  Ctrl+\\");
  g_signal_connect(hide_dock_btn, "clicked", G_CALLBACK(on_hide_dock_clicked),
                   s);
  gtk_box_append(GTK_BOX(mlist), hide_dock_btn);
  GtkWidget *hide_ui_btn = gtk_button_new_with_label("Hide interface  Tab");
  g_signal_connect(hide_ui_btn, "clicked", G_CALLBACK(on_hide_interface_clicked),
                   s);
  gtk_box_append(GTK_BOX(mlist), hide_ui_btn);
  gtk_box_append(GTK_BOX(mlist),
                 make_pop_action(s, "Help & shortcuts  ?", "help", mpop));
  gtk_popover_set_child(GTK_POPOVER(mpop), mlist);
  g_signal_connect(mpop, "show", G_CALLBACK(on_more_popover_show), s);
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(more), mpop);
  gtk_box_append(GTK_BOX(dock), more);

  a->toolbar = dock;
  s->shapes_btn = shapes;
  s->shapes_popover = spop;
  s->more_btn = more;
  s->more_popover = mpop;
  s->more_grid_check = grid_chk;
  s->more_snap_check = snap_chk;

  gtk_overlay_add_overlay(GTK_OVERLAY(overlay), dock);

  /* Dock visibility button kept subtle at bottom-right of overlay. */
  GtkWidget *ttog = make_header_btn(s, NULL, "toggle-toolbar",
                                    "Hide toolbar (Ctrl+\\)");
  gtk_widget_set_size_request(ttog, 32, 32);
  gtk_widget_add_css_class(ttog, "quiet-dock-toggle");
  gtk_widget_set_halign(ttog, GTK_ALIGN_END);
  gtk_widget_set_valign(ttog, GTK_ALIGN_END);
  gtk_widget_set_margin_end(ttog, 12);
  gtk_widget_set_margin_bottom(ttog, 12);
  a->toolbar_toggle = ttog;
  gtk_overlay_add_overlay(GTK_OVERLAY(overlay), ttog);

  /* Upper-right restore pill shown when interface-hidden (`Tab`). */
  GtkWidget *restore = gtk_button_new_with_label("Show interface · Tab");
  gtk_widget_add_css_class(restore, "quiet-restore");
  set_acc_name(restore, "Show interface");
  gtk_widget_set_tooltip_text(restore, "Restore workspace controls (Tab)");
  gtk_widget_set_halign(restore, GTK_ALIGN_END);
  gtk_widget_set_valign(restore, GTK_ALIGN_START);
  gtk_widget_set_margin_top(restore, 14);
  gtk_widget_set_margin_end(restore, 14);
  g_signal_connect(restore, "clicked", G_CALLBACK(on_restore_clicked), s);
  gtk_widget_set_visible(restore, FALSE);
  s->restore_btn = restore;
  gtk_overlay_add_overlay(GTK_OVERLAY(overlay), restore);

  /* 4. Bottom status bar */
  GtkWidget *sbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_add_css_class(sbar, "quiet-statusbar");
  gtk_widget_set_size_request(sbar, -1, 32);

  a->status = gtk_label_new("Ready");
  gtk_label_set_xalign(GTK_LABEL(a->status), 0);
  gtk_label_set_ellipsize(GTK_LABEL(a->status), PANGO_ELLIPSIZE_END);
  gtk_widget_set_hexpand(a->status, TRUE);
  gtk_widget_add_css_class(a->status, "status");
  gtk_box_append(GTK_BOX(sbar), a->status);

  GtkWidget *status_props = gtk_button_new_with_label("Properties");
  gtk_widget_add_css_class(status_props, "quiet-props-pill");
  gtk_widget_set_tooltip_text(status_props,
                              "Open Properties inspector for selection (F3)");
  g_signal_connect(status_props, "clicked", G_CALLBACK(on_status_props_clicked),
                   s);
  gtk_widget_set_visible(status_props, FALSE);
  s->status_props_btn = status_props;
  gtk_box_append(GTK_BOX(sbar), status_props);

  a->html_status = gtk_menu_button_new();
  gtk_menu_button_set_label(GTK_MENU_BUTTON(a->html_status), "HTML page");
  gtk_widget_set_visible(a->html_status, FALSE);
  gtk_box_append(GTK_BOX(sbar), a->html_status);

  GtkWidget *zout = gtk_button_new_with_label("−");
  gtk_widget_set_tooltip_text(zout, "Zoom out (-)");
  set_acc_name(zout, "Zoom out");
  g_signal_connect(zout, "clicked", G_CALLBACK(on_zoom_out), s);
  gtk_box_append(GTK_BOX(sbar), zout);

  a->zoom_label = gtk_label_new("100%");
  gtk_widget_set_size_request(a->zoom_label, 52, -1);
  GtkWidget *zbtn = gtk_button_new();
  gtk_button_set_child(GTK_BUTTON(zbtn), a->zoom_label);
  gtk_widget_set_tooltip_text(zbtn, "Reset zoom to 100% (0)");
  set_acc_name(zbtn, "Reset zoom");
  g_signal_connect(zbtn, "clicked", G_CALLBACK(on_zoom_reset), s);
  gtk_box_append(GTK_BOX(sbar), zbtn);

  GtkWidget *zin = gtk_button_new_with_label("+");
  gtk_widget_set_tooltip_text(zin, "Zoom in (+)");
  set_acc_name(zin, "Zoom in");
  g_signal_connect(zin, "clicked", G_CALLBACK(on_zoom_in), s);
  gtk_box_append(GTK_BOX(sbar), zin);

  GtkWidget *fit = make_header_btn(s, "Fit", "fit", "Fit drawing (1)");
  gtk_box_append(GTK_BOX(sbar), fit);

  GtkWidget *set_btn = gtk_menu_button_new();
  gtk_menu_button_set_label(GTK_MENU_BUTTON(set_btn), "Grid ▾");
  gtk_widget_set_tooltip_text(set_btn, "Grid and snap settings");
  if (s->hooks.build_settings_popover) {
    s->settings_popover = s->hooks.build_settings_popover(a, set_btn);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(set_btn), s->settings_popover);
  }
  gtk_box_append(GTK_BOX(sbar), set_btn);

  gtk_box_append(GTK_BOX(root), sbar);

  s->status_bar = sbar;
  s->zoom_out_btn = zout;
  s->zoom_reset_btn = zbtn;
  s->zoom_in_btn = zin;
  s->fit_btn = fit;
  s->settings_btn = set_btn;

  if (out_workspace)
    *out_workspace = workspace;
  if (out_overlay)
    *out_overlay = overlay;
}

static void adopt_header_widget(GtkHeaderBar *hbar, GtkBox *dest, GtkWidget *w) {
  if (!w)
    return;
  g_object_ref(w);
  gtk_header_bar_remove(hbar, w);
  gtk_box_append(dest, w);
  g_object_unref(w);
}

void ui_shell_finalize(App *a) {
  if (!a || !a->shell)
    return;
  UiShell *s = a->shell;
  GtkHeaderBar *hbar = GTK_HEADER_BAR(a->title_label);

  GtkWidget *obj_btn = s->mod_objects_btn;
  GtkWidget *scr_btn = s->mod_screens_btn;
  GtkWidget *proto_btn = s->mod_prototype_btn;
  GtkWidget *play_btn = s->mod_play_btn;

  GtkWidget *right = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  adopt_header_widget(hbar, GTK_BOX(right), obj_btn);

  GtkWidget *props_btn = gtk_toggle_button_new_with_label("Properties");
  gtk_widget_set_tooltip_text(props_btn, "Show or hide Properties (F3)");
  set_acc_name(props_btn, "Properties");
  g_signal_connect(props_btn, "toggled", G_CALLBACK(on_properties_toggled), s);
  gtk_box_append(GTK_BOX(right), props_btn);

  adopt_header_widget(hbar, GTK_BOX(right), scr_btn);
  adopt_header_widget(hbar, GTK_BOX(right), proto_btn);

  /* Header overflow menu for <740 px viewports (Redo, Screens, Prototype). */
  GtkWidget *over = gtk_menu_button_new();
  gtk_menu_button_set_label(GTK_MENU_BUTTON(over), "⋯");
  gtk_widget_add_css_class(over, "quiet-icon-btn");
  gtk_widget_set_tooltip_text(over, "More header controls");
  set_acc_name(over, "Overflow controls");
  GtkWidget *opop = gtk_popover_new(),
            *olist = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
  set_margins(olist, 10);
  GtkWidget *oredo = gtk_button_new_with_label("Redo  Ctrl+Shift+Z");
  g_signal_connect(oredo, "clicked", G_CALLBACK(on_overflow_redo_clicked), s);
  gtk_box_append(GTK_BOX(olist), oredo);
  GtkWidget *oscr = gtk_button_new_with_label("Screens…");
  g_signal_connect(oscr, "clicked", G_CALLBACK(on_overflow_screens_clicked), s);
  gtk_box_append(GTK_BOX(olist), oscr);
  GtkWidget *oproto = gtk_button_new_with_label("Prototype mode");
  g_signal_connect(oproto, "clicked", G_CALLBACK(on_overflow_proto_clicked), s);
  gtk_box_append(GTK_BOX(olist), oproto);
  gtk_popover_set_child(GTK_POPOVER(opop), olist);
  g_signal_connect(opop, "show", G_CALLBACK(on_overflow_show), s);
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(over), opop);
  gtk_widget_set_visible(over, FALSE);
  gtk_box_append(GTK_BOX(right), over);

  if (scr_btn && GTK_IS_MENU_BUTTON(scr_btn)) {
    GtkPopover *sp = gtk_menu_button_get_popover(GTK_MENU_BUTTON(scr_btn));
    if (sp)
      g_signal_connect(sp, "closed", G_CALLBACK(on_screens_closed), s);
  }

  GtkWidget *right_play_sep = make_vsep();
  gtk_box_append(GTK_BOX(right), right_play_sep);
  adopt_header_widget(hbar, GTK_BOX(right), play_btn);
  if (play_btn)
    gtk_widget_add_css_class(play_btn, "quiet-play");

  GtkWidget *home_ret = gtk_button_new_with_label("Return to drawing");
  gtk_widget_set_tooltip_text(home_ret, "Return to the open canvas");
  set_acc_name(home_ret, "Return to drawing");
  g_signal_connect(home_ret, "clicked", G_CALLBACK(on_home_return_clicked), s);
  gtk_widget_set_visible(home_ret, FALSE);
  gtk_box_append(GTK_BOX(right), home_ret);

  GtkWidget *home_theme = gtk_button_new_with_label("Light theme");
  gtk_widget_set_tooltip_text(home_theme, "Switch light or dark theme");
  set_acc_name(home_theme, "Toggle theme");
  g_signal_connect(home_theme, "clicked", G_CALLBACK(on_home_theme_clicked), s);
  gtk_widget_set_visible(home_theme, FALSE);
  gtk_box_append(GTK_BOX(right), home_theme);

  GtkWidget *right_end_sep = NULL;
  if (g_object_get_data(G_OBJECT(hbar), "has-end-chrome")) {
    right_end_sep = make_vsep();
    gtk_box_append(GTK_BOX(right), right_end_sep);
  }

  gtk_header_bar_pack_end(hbar, right);

  s->header_right = right;
  s->home_return_btn = home_ret;
  s->home_theme_btn = home_theme;
  s->objects_btn = obj_btn;
  s->properties_btn = props_btn;
  s->screens_btn = scr_btn;
  s->prototype_btn = proto_btn;
  s->right_play_sep = right_play_sep;
  s->play_btn = play_btn;
  s->right_end_sep = right_end_sep;
  s->overflow_btn = over;
  s->overflow_popover = opop;
  s->overflow_redo_btn = oredo;
  s->overflow_proto_btn = oproto;

  /* Style navigator panel and ensure closed-by-default clean startup. */
  if (s->nav_panel) {
    gtk_widget_add_css_class(s->nav_panel, "quiet-drawer");
    gtk_widget_add_css_class(s->nav_panel, "left");
    gtk_widget_set_visible(s->nav_panel, FALSE);
  }

  /* Pack lazy right Properties drawer at end of workspace. */
  GtkWidget *insp_panel = ui_inspector_create(a, &s->hooks);
  if (insp_panel)
    gtk_box_append(GTK_BOX(s->workspace), insp_panel);

  apply_effective_state(s);
}

void ui_shell_close_popovers(App *a) {
  if (a)
    popdown_all(a->shell);
}

void ui_shell_free(App *a) {
  if (!a)
    return;
  if (a->shell) {
    UiShell *s = a->shell;
    popdown_all(s);
    if (s->layout_idle_id) {
      g_source_remove(s->layout_idle_id);
      s->layout_idle_id = 0;
    }
    if (s->screens_detached_pop) {
      gtk_widget_unparent(s->screens_detached_pop);
      g_clear_object(&s->screens_detached_pop);
    }
  }
  ui_inspector_free(a);
  ui_start_free(a);
  ui_theme_free(a);
  g_free(a->shell);
  a->shell = NULL;
}

void ui_shell_apply_prefs(App *a, gboolean objects_open, gboolean props_open,
                          const char *last_side) {
  if (!a || !a->shell)
    return;
  UiShell *s = a->shell;
  s->req_objects = objects_open;
  s->req_properties = props_open;
  s->last_side = (last_side && !strcmp(last_side, "properties"))
                     ? UI_SIDE_PROPERTIES
                     : UI_SIDE_OBJECTS;
  apply_effective_state(s);
}

gboolean ui_shell_objects_pref(App *a) {
  return a && a->shell ? a->shell->req_objects : FALSE;
}

gboolean ui_shell_properties_pref(App *a) {
  return a && a->shell ? a->shell->req_properties : FALSE;
}

const char *ui_shell_last_side_pref(App *a) {
  if (a && a->shell && a->shell->last_side == UI_SIDE_PROPERTIES)
    return "properties";
  return "objects";
}

gboolean ui_shell_objects_visible(App *a) {
  return a && a->shell ? a->shell->eff_objects : FALSE;
}

gboolean ui_shell_properties_visible(App *a) {
  return a && a->shell ? a->shell->eff_properties : FALSE;
}

gboolean ui_shell_interface_hidden(App *a) {
  return a && a->shell ? a->shell->interface_hidden : FALSE;
}

void ui_shell_set_objects(App *a, gboolean open, gboolean explicit_user,
                          gboolean focus_search) {
  if (!a || !a->shell || a->playing)
    return;
  UiShell *s = a->shell;
  if (explicit_user) {
    s->req_objects = open;
    if (open)
      s->last_side = UI_SIDE_OBJECTS;
    if (s->interface_hidden && open)
      s->interface_hidden = FALSE;
  }
  apply_effective_state(s);
  if (s->eff_objects && focus_search)
    navigator_toggle(a, TRUE);
  if (explicit_user && s->hooks.save_settings)
    s->hooks.save_settings(a);
}

void ui_shell_toggle_objects(App *a, gboolean explicit_user,
                             gboolean focus_search) {
  if (!a || !a->shell)
    return;
  UiShell *s = a->shell;
  if (focus_search)
    ui_shell_set_objects(a, TRUE, explicit_user, TRUE);
  else
    ui_shell_set_objects(a, !s->eff_objects, explicit_user, FALSE);
}

void ui_shell_set_properties(App *a, gboolean open, gboolean explicit_user) {
  if (!a || !a->shell || a->playing)
    return;
  UiShell *s = a->shell;
  if (explicit_user) {
    s->req_properties = open;
    if (open)
      s->last_side = UI_SIDE_PROPERTIES;
    if (s->interface_hidden && open)
      s->interface_hidden = FALSE;
  }
  apply_effective_state(s);
  ui_shell_refresh(a);
  if (explicit_user && s->hooks.save_settings)
    s->hooks.save_settings(a);
}

void ui_shell_toggle_properties(App *a, gboolean explicit_user) {
  if (!a || !a->shell)
    return;
  ui_shell_set_properties(a, !a->shell->eff_properties, explicit_user);
}

void ui_shell_on_navigator_changed(App *a, gboolean open,
                                   gboolean explicit_user) {
  if (!a || !a->shell)
    return;
  UiShell *s = a->shell;
  if (s->syncing)
    return;
  if (explicit_user) {
    s->req_objects = open;
    if (open)
      s->last_side = UI_SIDE_OBJECTS;
  }
  apply_effective_state(s);
  if (explicit_user && s->hooks.save_settings)
    s->hooks.save_settings(a);
}

void ui_shell_set_interface_hidden(App *a, gboolean hidden) {
  if (!a || !a->shell || a->playing)
    return;
  UiShell *s = a->shell;
  if (s->interface_hidden == hidden)
    return;
  popdown_all(s);
  s->interface_hidden = hidden;
  apply_effective_state(s);
}

void ui_shell_toggle_dock(App *a) {
  if (!a || !a->shell || a->playing)
    return;
  UiShell *s = a->shell;
  popdown_all(s);
  a->toolbar_hidden = !a->toolbar_hidden;
  ui_shell_sync_dock(a);
  if (s->hooks.save_settings)
    s->hooks.save_settings(a);
  if (a->area)
    gtk_widget_grab_focus(a->area);
}

void ui_shell_sync_dock(App *a) {
  if (!a || !a->shell)
    return;
  apply_effective_state(a->shell);
}

void ui_shell_prototype_enter(App *a) {
  if (!a || !a->shell)
    return;
  UiShell *s = a->shell;
  popdown_all(s);
  if (!s->play_saved) {
    s->play_saved = TRUE;
    s->play_had_interface_hidden = s->interface_hidden;
    s->play_had_toolbar_hidden = a->toolbar_hidden;
    s->play_saved_have_area = s->have_area_alloc;
    s->play_saved_area_w = s->prev_area_w;
    s->play_saved_area_h = s->prev_area_h;
  }
  a->toolbar_hidden = TRUE;
  apply_effective_state(s);
}

void ui_shell_prototype_exit(App *a) {
  if (!a || !a->shell)
    return;
  UiShell *s = a->shell;
  if (s->play_saved) {
    s->interface_hidden = s->play_had_interface_hidden;
    a->toolbar_hidden = s->play_had_toolbar_hidden;
    s->have_area_alloc = s->play_saved_have_area;
    s->prev_area_w = s->play_saved_area_w;
    s->prev_area_h = s->play_saved_area_h;
    if (s->play_saved_have_area && s->play_saved_area_w > 0 &&
        s->play_saved_area_h > 0) {
      a->width = s->play_saved_area_w;
      a->height = s->play_saved_area_h;
    }
    s->play_saved = FALSE;
  }
  apply_effective_state(s);
  ui_shell_refresh(a);
}

void ui_shell_set_controls_sensitive(App *a, gboolean enabled) {
  if (!a || !a->shell)
    return;
  UiShell *s = a->shell;
  GtkWidget *list[] = {s->header_left, s->objects_btn, s->properties_btn,
                       s->screens_btn, s->prototype_btn, s->overflow_btn,
                       s->status_props_btn};
  for (guint i = 0; i < G_N_ELEMENTS(list); i++)
    if (list[i])
      gtk_widget_set_sensitive(list[i], enabled);
  if (a->toolbar)
    gtk_widget_set_sensitive(a->toolbar, enabled);
  if (a->toolbar_toggle)
    gtk_widget_set_sensitive(a->toolbar_toggle, enabled);
  ui_inspector_set_sensitive(a, enabled);
}

static void mark_active_tool_recursive(GtkWidget *w, const char *tool) {
  if (!w)
    return;
  const char *t = g_object_get_data(G_OBJECT(w), "tool");
  if (t)
    set_class(w, "active", tool && !strcmp(t, tool));
  for (GtkWidget *c = gtk_widget_get_first_child(w); c;
       c = gtk_widget_get_next_sibling(c))
    mark_active_tool_recursive(c, tool);
}

void ui_shell_refresh(App *a) {
  if (!a || !a->shell || !a->window)
    return;
  UiShell *s = a->shell;

  /* Document title, save status badge, and interface-hidden/Home error notice. */
  if (s->doc_title_label && a->doc)
    gtk_label_set_text(GTK_LABEL(s->doc_title_label),
                       a->doc->name ? a->doc->name : "Untitled");

  sync_save_failure_chrome(a, s, ui_start_is_visible(a));

  /* Undo / redo header state. */
  if (s->undo_btn && a->doc) {
    gtk_widget_set_sensitive(s->undo_btn, !g_queue_is_empty(&a->doc->undo));
    History *h = g_queue_peek_tail(&a->doc->undo);
    char *tip =
        g_strdup_printf("Undo%s%s (Ctrl+Z)", h ? " · " : "", h ? h->actor : "");
    gtk_widget_set_tooltip_text(s->undo_btn, tip);
    g_free(tip);
  }
  if (s->redo_btn && a->doc)
    gtk_widget_set_sensitive(s->redo_btn, !g_queue_is_empty(&a->doc->redo));

  if (s->home_theme_btn)
    gtk_button_set_label(GTK_BUTTON(s->home_theme_btn),
                         ui_theme_is_light(a) ? "Dark theme" : "Light theme");

  /* Contextual status-bar Properties affordance when selection > 0 & closed. */
  if (s->status_props_btn) {
    guint sel = a->selection ? g_hash_table_size(a->selection) : 0;
    gtk_widget_set_visible(s->status_props_btn,
                           sel > 0 && !s->eff_properties && !a->playing &&
                               !s->interface_hidden && !ui_start_is_visible(a));
  }

  /* Highlight active tool in bottom dock + Shapes/More popovers. */
  if (a->toolbar)
    mark_active_tool_recursive(a->toolbar, a->tool);
  if (s->shapes_popover)
    mark_active_tool_recursive(gtk_popover_get_child(GTK_POPOVER(s->shapes_popover)),
                               a->tool);
  if (s->more_popover)
    mark_active_tool_recursive(gtk_popover_get_child(GTK_POPOVER(s->more_popover)),
                               a->tool);

  ui_inspector_refresh(a);
}

static gboolean flush_layout_idle_cb(gpointer data) {
  UiShell *s = data;
  if (!s)
    return G_SOURCE_REMOVE;
  s->layout_idle_id = 0;
  if (s->pending_effective_state) {
    s->pending_effective_state = FALSE;
    apply_effective_state(s);
  }
  if (s->pending_dock_margins) {
    s->pending_dock_margins = FALSE;
    App *a = s->app;
    if (a && a->toolbar && s->pending_dock_w > 1) {
      if (s->pending_dock_w < 500) {
        gtk_widget_set_halign(a->toolbar, GTK_ALIGN_START);
        gtk_widget_set_margin_start(a->toolbar, 8);
        gtk_widget_set_margin_end(a->toolbar, 48);
      } else {
        gtk_widget_set_halign(a->toolbar, GTK_ALIGN_CENTER);
        gtk_widget_set_margin_start(a->toolbar, 12);
        gtk_widget_set_margin_end(a->toolbar, 52);
      }
    }
  }
  return G_SOURCE_REMOVE;
}

static void schedule_layout_sync(UiShell *s, gboolean effective,
                                 gboolean dock_margins, int dock_w) {
  if (!s)
    return;
  if (effective)
    s->pending_effective_state = TRUE;
  if (dock_margins) {
    s->pending_dock_margins = TRUE;
    s->pending_dock_w = dock_w;
  }
  if (!s->layout_idle_id)
    s->layout_idle_id =
        g_idle_add_full(G_PRIORITY_HIGH_IDLE, flush_layout_idle_cb, s, NULL);
}

void ui_shell_flush_layout(App *a) {
  if (!a || !a->shell)
    return;
  if (a->shell->layout_idle_id) {
    g_source_remove(a->shell->layout_idle_id);
    a->shell->layout_idle_id = 0;
  }
  flush_layout_idle_cb(a->shell);
}

void ui_shell_on_window_allocate(App *a, int width, int height) {
  if (!a || !a->shell || width <= 1 || height <= 1)
    return;
  UiShell *s = a->shell;
  if (width == s->last_win_w && height == s->last_win_h)
    return;
  s->last_win_w = width;
  s->last_win_h = height;
  schedule_layout_sync(s, TRUE, FALSE, 0);
}

void ui_shell_on_area_allocate(App *a, int new_w, int new_h) {
  if (!a || !a->shell)
    return;
  UiShell *s = a->shell;
  gboolean size_changed = (a->width != new_w || a->height != new_h);

  /* Preserve world coordinate at the visual canvas center when dock/panel/window
   * resize changes a->area allocation, leaving zoom untouched. */
  if (s->have_area_alloc && !ui_start_is_visible(a) && !a->opening &&
      !a->playing && !a->panning && !a->dragging && a->zoom > 0 &&
      s->prev_area_w > 1 && s->prev_area_h > 1 && new_w > 1 && new_h > 1 &&
      (new_w != s->prev_area_w || new_h != s->prev_area_h)) {
    double world_cx = (s->prev_area_w / 2.0 - a->pan_x) / a->zoom;
    double world_cy = (s->prev_area_h / 2.0 - a->pan_y) / a->zoom;
    a->pan_x = new_w / 2.0 - world_cx * a->zoom;
    a->pan_y = new_h / 2.0 - world_cy * a->zoom;
    app_navigation_changed(a);
  }

  if (new_w > 1 && new_h > 1) {
    s->have_area_alloc = TRUE;
    s->prev_area_w = new_w;
    s->prev_area_h = new_h;
  }

  if (size_changed) {
    a->width = new_w;
    a->height = new_h;
    prototype_resize(a);
    app_navigation_refresh(a);
  }

  /* Keep dock clear of bottom-right toggle button and left edge even in
   * narrow half-screen split widths (~380-460 px canvas). */
  if (a->toolbar && new_w > 1)
    schedule_layout_sync(s, FALSE, TRUE, new_w);

  if (s->hooks.responsive_legacy && new_w > 1 && new_h > 1)
    s->hooks.responsive_legacy(a, new_w, new_h);
}

void ui_shell_select_page(App *a, const char *name) {
  if (!a || !a->shell || !a->shell->app_stack || !name)
    return;
  gtk_stack_set_visible_child_name(GTK_STACK(a->shell->app_stack), name);
  apply_effective_state(a->shell);
  ui_shell_refresh(a);
}
GtkWidget *ui_shell_return_button(App *a) {
  return a && a->shell ? a->shell->home_return_btn : NULL;
}
GtkWidget *ui_shell_home_theme_button(App *a) {
  return a && a->shell ? a->shell->home_theme_btn : NULL;
}
GtkWidget *ui_shell_app_menu_button(App *a) {
  return a && a->shell ? a->shell->app_menu_btn : NULL;
}
GtkWidget *ui_shell_properties_button(App *a) {
  return a && a->shell ? a->shell->properties_btn : NULL;
}
GtkWidget *ui_shell_objects_button(App *a) {
  return a && a->shell ? a->shell->objects_btn : NULL;
}
GtkWidget *ui_shell_status_properties_button(App *a) {
  return a && a->shell ? a->shell->status_props_btn : NULL;
}
GtkWidget *ui_shell_restore_button(App *a) {
  return a && a->shell ? a->shell->restore_btn : NULL;
}
GtkWidget *ui_shell_overflow_button(App *a) {
  return a && a->shell ? a->shell->overflow_btn : NULL;
}
GtkWidget *ui_shell_more_button(App *a) {
  return a && a->shell ? a->shell->more_btn : NULL;
}
GtkWidget *ui_shell_save_badge(App *a) {
  return a && a->shell ? a->shell->save_badge : NULL;
}
