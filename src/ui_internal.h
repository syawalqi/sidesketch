#ifndef SIDESKETCH_UI_INTERNAL_H
#define SIDESKETCH_UI_INTERNAL_H

#include "ld.h"

/* Internal hooks bridging static ui.c action/builder helpers to split GUI
 * modules without disturbing existing ui.c compilation by test harnesses. */
typedef struct {
  void (*trigger_action)(App *a, const char *name);
  void (*set_tool)(App *a, const char *tool);
  void (*save_settings)(App *a);
  GtkWidget *(*build_menu_popover)(App *a, GtkWidget *anchor);
  GtkWidget *(*build_settings_popover)(App *a, GtkWidget *anchor);
  void (*build_chrome)(App *a);
  void (*zoom_step)(App *a, int delta);
  void (*responsive_legacy)(App *a, GtkAllocation *alloc);
} UiHooks;

typedef enum {
  UI_SIDE_OBJECTS = 0,
  UI_SIDE_PROPERTIES = 1,
} UiSidePanel;

/* Theme scaffold (full Dark/Light theme switching in CP4). */
void ui_theme_init(App *a, const char *theme_name);
void ui_theme_apply(App *a);
void ui_theme_free(App *a);
const char *ui_theme_name(App *a);
gboolean ui_theme_is_light(App *a);
void ui_theme_set(App *a, const char *theme_name);

/* Start / Home preference scaffold (full Home view in CP5). */
void ui_start_init(App *a, gboolean show_start_screen);
void ui_start_free(App *a);
gboolean ui_start_pref(App *a);
void ui_start_set_pref(App *a, gboolean show_start_screen);
void ui_start_set_recent_paths(App *a, GPtrArray *paths);
const GPtrArray *ui_start_recent_paths(App *a);

/* Lazy Properties right-drawer inspector. */
GtkWidget *ui_inspector_create(App *a, const UiHooks *hooks);
void ui_inspector_free(App *a);
GtkWidget *ui_inspector_panel(App *a);
gboolean ui_inspector_is_built(App *a);
void ui_inspector_set_visible(App *a, gboolean visible, int drawer_width);
void ui_inspector_refresh(App *a);
void ui_inspector_set_sensitive(App *a, gboolean enabled);
gboolean ui_inspector_owns_widget(App *a, GtkWidget *w);
gboolean ui_inspector_commit_focused(App *a);
gboolean ui_inspector_revert_focused(App *a);
void ui_inspector_cancel_pending(App *a, const char *status_msg);
const char *ui_inspector_error_text(App *a);

/* Editor shell and visibility state controller. */
void ui_shell_create(App *a, const UiHooks *hooks, GtkWidget **out_workspace,
                     GtkWidget **out_overlay);
void ui_shell_finalize(App *a);
void ui_shell_free(App *a);

void ui_shell_apply_prefs(App *a, gboolean objects_open, gboolean props_open,
                          const char *last_side);
gboolean ui_shell_objects_pref(App *a);
gboolean ui_shell_properties_pref(App *a);
const char *ui_shell_last_side_pref(App *a);

gboolean ui_shell_objects_visible(App *a);
gboolean ui_shell_properties_visible(App *a);
gboolean ui_shell_interface_hidden(App *a);

void ui_shell_set_objects(App *a, gboolean open, gboolean explicit_user,
                          gboolean focus_search);
void ui_shell_toggle_objects(App *a, gboolean explicit_user,
                             gboolean focus_search);
void ui_shell_set_properties(App *a, gboolean open, gboolean explicit_user);
void ui_shell_toggle_properties(App *a, gboolean explicit_user);
void ui_shell_set_interface_hidden(App *a, gboolean hidden);
void ui_shell_toggle_dock(App *a);
void ui_shell_sync_dock(App *a);

void ui_shell_prototype_enter(App *a);
void ui_shell_prototype_exit(App *a);
void ui_shell_set_controls_sensitive(App *a, gboolean enabled);
void ui_shell_refresh(App *a);

void ui_shell_on_window_allocate(App *a, GtkAllocation *alloc);
void ui_shell_on_area_allocate(App *a, GtkAllocation *alloc);
void ui_shell_on_navigator_changed(App *a, gboolean open,
                                   gboolean explicit_user);
void navigator_close_cleanup(App *a);
gboolean navigator_has_pending_update(App *a);
gboolean navigator_is_screens_tab(App *a);
GtkWidget *frame_ui_build_menu_box(App *a, GtkWidget *popover);
void prototype_set_start(App *a);
void prototype_edit_interaction(App *a);

/* Widget accessors for focus, integration, and tests. */
GtkWidget *ui_shell_app_menu_button(App *a);
GtkWidget *ui_shell_properties_button(App *a);
GtkWidget *ui_shell_objects_button(App *a);
GtkWidget *ui_shell_status_properties_button(App *a);
GtkWidget *ui_shell_restore_button(App *a);
GtkWidget *ui_shell_overflow_button(App *a);
GtkWidget *ui_shell_more_button(App *a);
GtkWidget *ui_shell_save_badge(App *a);

#endif
