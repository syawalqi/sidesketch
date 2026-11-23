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
  void (*responsive_legacy)(App *a, int width, int height);
  gboolean (*switch_new_drawing)(App *a, const char *frame_label, double w,
                                 double h);
  void (*open_path)(App *a, const char *path);
  void (*toggle_theme)(App *a);
  void (*fit_drawing)(App *a);
  void (*cancel_inline_edit)(App *a);
} UiHooks;

typedef enum {
  UI_RENDERER_AUTO = 0,
  UI_RENDERER_VULKAN = 1,
  UI_RENDERER_OPENGL = 2,
  UI_RENDERER_CAIRO = 3,
} UiRendererPref;

typedef enum {
  UI_RENDERER_SRC_DEFAULT = 0,
  UI_RENDERER_SRC_SETTINGS = 1,
  UI_RENDERER_SRC_ENV = 2,
  UI_RENDERER_SRC_CLI = 3,
} UiRendererSource;

const char *ui_renderer_key(int pref);
int ui_renderer_from_key(const char *key, gboolean *valid);

typedef enum {
  UI_SIDE_OBJECTS = 0,
  UI_SIDE_PROPERTIES = 1,
} UiSidePanel;

/* Shared bounded 4 KiB JSON header name reader for Home/menu recents. */
char *ui_drawing_title_from_header(const char *path, const char *fallback);

/* Theme palette and GTK CSS. */
void ui_theme_init(App *a, const char *theme_name);
void ui_theme_apply(App *a);
void ui_theme_free(App *a);
const char *ui_theme_name(App *a);
gboolean ui_theme_is_light(App *a);
void ui_theme_set(App *a, const char *theme_name);

/* Start / Home screen and recents manager. */
void ui_start_init(App *a, gboolean show_start_screen);
void ui_start_free(App *a);
gboolean ui_start_pref(App *a);
void ui_start_set_pref(App *a, gboolean show_start_screen);
void ui_start_set_recent_paths(App *a, GPtrArray *paths);
const GPtrArray *ui_start_recent_paths(App *a);
void ui_start_set_removed_paths(App *a, GPtrArray *paths);
const GPtrArray *ui_start_removed_paths(App *a);
void ui_start_record_recent(App *a, const char *path);
void ui_start_unremove_recent(App *a, const char *path);
void ui_start_remove_recent(App *a, const char *path);
void ui_start_forget_recent(App *a, const char *path);
GtkWidget *ui_start_build(App *a, const UiHooks *hooks);
void ui_start_show(App *a, gboolean initial_startup);
void ui_start_show_editor(App *a, gboolean explicit_camera);
gboolean ui_start_is_visible(App *a);
void ui_start_refresh(App *a);
void ui_start_on_editor_allocated(App *a);
gboolean ui_start_needs_initial_fit(App *a);
gboolean ui_start_has_discovery_pending(App *a);
void ui_start_discovery_counts(App *a, guint *queued, guint *candidates);
guint ui_start_recent_count(App *a);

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
gboolean ui_inspector_has_pending(App *a);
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
void ui_shell_close_popovers(App *a);
void ui_shell_sync_dock(App *a);

void ui_shell_prototype_enter(App *a);
void ui_shell_prototype_exit(App *a);
void ui_shell_set_controls_sensitive(App *a, gboolean enabled);
void ui_shell_refresh(App *a);

void ui_shell_on_window_allocate(App *a, int width, int height);
void ui_shell_on_area_allocate(App *a, int width, int height);
void ui_shell_flush_layout(App *a);
void ui_shell_register_module_button(App *a, const char *role, GtkWidget *btn);
void ui_shell_register_navigator_panel(App *a, GtkWidget *panel);
void ui_start_on_window_width(App *a, int width);
void ui_shell_on_navigator_changed(App *a, gboolean open,
                                   gboolean explicit_user);
void navigator_close_cleanup(App *a);
gboolean navigator_has_pending_update(App *a);
gboolean navigator_is_screens_tab(App *a);
GtkWidget *frame_ui_build_menu_box(App *a, GtkWidget *popover);
void prototype_set_start(App *a);
void prototype_edit_interaction(App *a);

/* Widget accessors for focus, integration, and tests. */
void ui_shell_select_page(App *a, const char *name);
GtkWidget *ui_shell_return_button(App *a);
GtkWidget *ui_shell_home_theme_button(App *a);
GtkWidget *ui_start_search_entry(App *a);
GtkWidget *ui_start_new_button(App *a);
GtkWidget *ui_start_open_button(App *a);
GtkWidget *ui_start_templates_button(App *a);
GtkWidget *ui_start_recover_button(App *a);
GtkWidget *ui_shell_app_menu_button(App *a);
GtkWidget *ui_shell_properties_button(App *a);
GtkWidget *ui_shell_objects_button(App *a);
GtkWidget *ui_shell_status_properties_button(App *a);
GtkWidget *ui_shell_restore_button(App *a);
GtkWidget *ui_shell_overflow_button(App *a);
GtkWidget *ui_shell_more_button(App *a);
GtkWidget *ui_shell_save_badge(App *a);

typedef struct {
  double x;
  double y;
  unsigned int button;
  unsigned int state;
  int n_press;
} UiPointerEvent;

typedef struct {
  double dx;
  double dy;
  unsigned int state;
  gboolean is_surface;
} UiScrollEvent;

typedef struct {
  unsigned int keyval;
  unsigned int keycode;
  unsigned int state;
  gboolean is_release;
} UiKeyEvent;

typedef void (*UiAlertCallback)(App *a, int choice, gpointer user_data);
typedef void (*UiFileCallback)(App *a, const char *path, gpointer user_data);

void ui_async_alert(App *a, guint64 doc_generation, const char *message,
                    const char *detail, const char *const *buttons,
                    int cancel_button, int default_button,
                    UiAlertCallback cb, gpointer user_data,
                    GDestroyNotify destroy_data);
void ui_async_file_open(App *a, guint64 doc_generation, const char *title,
                        const char *accept_label, const char *initial_folder,
                        gboolean ldv_filter, UiFileCallback cb,
                        gpointer user_data, GDestroyNotify destroy_data);
void ui_async_file_save(App *a, guint64 doc_generation, const char *title,
                        const char *initial_folder, const char *initial_name,
                        gboolean ldv_filter, UiFileCallback cb,
                        gpointer user_data, GDestroyNotify destroy_data);
void ui_ops_cancel_all(App *a);

gboolean ui_input_pointer_press(App *a, const UiPointerEvent *ev);
void ui_input_pointer_motion(App *a, const UiPointerEvent *ev);
void ui_input_pointer_release(App *a, const UiPointerEvent *ev);
gboolean ui_input_scroll(App *a, const UiScrollEvent *ev);
void ui_input_pinch_begin(App *a);
void ui_input_pinch_scale(App *a, double scale);
gboolean ui_input_key_press(App *a, const UiKeyEvent *ev);
gboolean ui_input_key_release(App *a, const UiKeyEvent *ev);
void ui_input_focus_leave(App *a);

gboolean prototype_press(App *a, const UiPointerEvent *ev);
gboolean prototype_motion(App *a, const UiPointerEvent *ev);
gboolean prototype_release(App *a, const UiPointerEvent *ev);
gboolean prototype_scroll(App *a, const UiScrollEvent *ev);
gboolean prototype_key(App *a, const UiKeyEvent *ev);

#endif
