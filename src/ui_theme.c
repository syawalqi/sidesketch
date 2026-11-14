#include "ui_internal.h"
#include <string.h>

struct UiTheme {
  char *name;
  GtkCssProvider *provider;
};

/* Quiet workspace chrome rules matching the frozen Codex dark/light surface
 * hierarchy while preserving legacy dialog/control styling until CP4. */
static const char *quiet_dark_css =
    "headerbar.quiet-header{"
    "  min-height:48px;padding:4px 10px;"
    "  background:#181c22;color:#d6dce6;"
    "  border-bottom:1px solid #2b323d;box-shadow:none;"
    "}"
    "headerbar.quiet-header button,headerbar.quiet-header togglebutton{"
    "  min-height:30px;padding:4px 7px;border-radius:8px;"
    "  background:transparent;border:1px solid transparent;color:#b8c1cf;"
    "  box-shadow:none;font-size:12.5px;"
    "}"
    "headerbar.quiet-header button.quiet-icon-btn,"
    "headerbar.quiet-header togglebutton.quiet-icon-btn{"
    "  font-size:15px;padding:2px 6px;min-width:24px;"
    "}"
    "headerbar.quiet-header button:hover,"
    "headerbar.quiet-header togglebutton:hover{"
    "  background:#222832;border-color:#303846;color:#eef2f7;"
    "}"
    "headerbar.quiet-header togglebutton:checked,"
    "headerbar.quiet-header button.active{"
    "  background:#24354f;border-color:#4f8ef7;color:#eef5ff;"
    "}"
    "headerbar.quiet-header button.quiet-play{"
    "  background:#203657;border-color:#3f72c9;color:#e8f1ff;"
    "  font-weight:600;padding:4px 11px;"
    "}"
    "headerbar.quiet-header button.quiet-play:hover{"
    "  background:#27446e;border-color:#5996fb;"
    "}"
    "headerbar.quiet-header .quiet-doc-title{"
    "  color:#e7ecf4;font-weight:600;font-size:13px;"
    "}"
    ".quiet-badge{"
    "  min-height:0;padding:2px 8px;border-radius:999px;font-size:11px;"
    "  font-weight:500;background:#20252e;border:1px solid #2d3542;"
    "  color:#939fae;"
    "}"
    ".quiet-badge.dirty{background:#2d261a;border-color:#685226;color:#e4c07a;}"
    ".quiet-badge.error{background:#4b1d23;border-color:#d84c4c;color:#ffd5d5;font-weight:700;}"
    "box.quiet-drawer{"
    "  background:#181c22;border-color:#2b323d;color:#d6dce6;"
    "}"
    "box.quiet-drawer.left{border-right:1px solid #2b323d;}"
    "box.quiet-drawer.right{border-left:1px solid #2b323d;}"
    "box.quiet-drawer .swatch{min-width:24px;min-height:24px;padding:0;border-radius:6px;}"
    ".quiet-insp-title{font-size:15px;font-weight:700;color:#eef2f7;}"
    ".quiet-insp-sub{font-size:12px;color:#939fae;}"
    ".quiet-insp-sec{font-size:12px;font-weight:700;color:#9ca7b8;margin-top:2px;}"
    ".quiet-insp-muted{font-size:11.5px;color:#8a96a6;}"
    ".quiet-insp-error{font-size:11.5px;color:#ff9b9b;background:#3a1c21;border:1px solid #8a3a43;border-radius:6px;padding:5px 8px;}"
    ".quiet-field-box{"
    "  min-height:28px;padding:1px 6px;border-radius:5px;"
    "  background:#14171d;border:1px solid #2b323d;"
    "}"
    ".quiet-field-box:focus-within{border-color:#4f8ef7;}"
    ".quiet-field-box.invalid{border-color:#e05a67;}"
    ".quiet-field-tag{font-size:11.5px;color:#8a96a6;font-weight:600;min-width:12px;}"
    ".quiet-field-box entry{"
    "  background:transparent;border:none;box-shadow:none;padding:2px 2px;"
    "  min-height:22px;color:#e7ecf4;font-size:12.5px;"
    "}"
    ".quiet-field-box entry:disabled{color:#6a7585;}"
    "entry.quiet-insp-entry{"
    "  min-height:28px;padding:2px 8px;border-radius:5px;"
    "  background:#14171d;border:1px solid #2b323d;color:#e7ecf4;font-size:12.5px;"
    "}"
    "entry.quiet-insp-entry:focus{border-color:#4f8ef7;}"
    "entry.quiet-insp-entry.invalid{border-color:#e05a67;}"
    "entry.quiet-insp-entry:disabled{color:#6a7585;}"
    ".quiet-seg button,.quiet-seg togglebutton{"
    "  min-height:26px;padding:2px 6px;border-radius:5px;"
    "  background:transparent;border:1px solid #2b323d;color:#a5b0be;"
    "  font-size:12px;box-shadow:none;"
    "}"
    ".quiet-seg button:hover,.quiet-seg togglebutton:hover{background:#222832;color:#eef2f7;}"
    ".quiet-seg button.active,.quiet-seg togglebutton.active{"
    "  background:#24354f;border-color:#3f72c9;color:#eef5ff;font-weight:600;"
    "}"
    ".quiet-seg button:disabled,.quiet-seg togglebutton:disabled{color:#5b6575;border-color:#232831;}"
    "button.swatch.active{background:#24354f;border:1px solid #4f8ef7;}"
    "button.quiet-insp-btn{"
    "  min-height:28px;padding:4px 8px;border-radius:6px;"
    "  background:#1d222b;border:1px solid #2e3642;color:#dce3ed;"
    "  font-size:12px;box-shadow:none;"
    "}"
    "button.quiet-insp-btn:hover{background:#242b36;border-color:#414c5e;color:#ffffff;}"
    "button.quiet-insp-btn:disabled{color:#5b6575;border-color:#232831;background:#181c22;}"
    ".quiet-drawer-head{"
    "  padding:10px 12px;border-bottom:1px solid #262c36;"
    "}"
    ".quiet-drawer-title{font-weight:600;font-size:12px;color:#aeb7c5;}"
    "button.quiet-close{min-width:24px;min-height:24px;padding:0 6px;border-radius:6px;}"
    ".quiet-nav-tabs button{"
    "  min-height:28px;padding:4px 10px;border-radius:6px;"
    "  background:transparent;border:1px solid transparent;color:#939fae;"
    "  font-size:12.5px;box-shadow:none;"
    "}"
    ".quiet-nav-tabs button:hover{background:#222832;color:#eef2f7;}"
    ".quiet-nav-tabs button.active{"
    "  background:#24354f;border-color:#3f72c9;color:#eef5ff;font-weight:600;"
    "}"
    "entry#object-search{"
    "  min-height:30px;padding:2px 8px;border-radius:6px;"
    "  background:#14171d;border:1px solid #2b323d;color:#e7ecf4;font-size:12.5px;"
    "}"
    "entry#object-search:focus{border-color:#4f8ef7;}"
    "treeview#object-tree{background:transparent;color:#cfd6e0;font-size:12.5px;}"
    "treeview#object-tree:selected{background:#24354f;color:#eef5ff;}"
    ".quiet-nav-count{font-size:11.5px;color:#939fae;}"
    "button.quiet-ghost-btn{"
    "  min-height:26px;padding:2px 8px;border-radius:6px;"
    "  background:transparent;border:1px solid #2b323d;color:#b8c1cf;"
    "  font-size:11.5px;box-shadow:none;"
    "}"
    "button.quiet-ghost-btn:hover{background:#222832;border-color:#3a4454;color:#eef2f7;}"
    "button.quiet-ghost-btn:disabled{color:#5b6575;border-color:#232831;}"
    "button.quiet-nav-add{"
    "  min-height:32px;padding:4px 10px;border-radius:8px;"
    "  background:#1d222b;border:1px solid #2e3642;color:#dce3ed;"
    "  font-size:12.5px;box-shadow:none;"
    "}"
    "button.quiet-nav-add:hover{background:#242b36;border-color:#414c5e;color:#ffffff;}"
    "box.toolbar.quiet-dock{"
    "  background:rgba(24,28,34,0.96);border:1px solid #2e3642;"
    "  border-radius:12px;padding:4px 6px;"
    "  box-shadow:0 8px 24px rgba(0,0,0,0.42);"
    "}"
    "box.toolbar.quiet-dock button,box.toolbar.quiet-dock togglebutton{"
    "  min-height:30px;padding:4px 10px;border-radius:8px;"
    "  background:transparent;border:1px solid transparent;color:#b8c1cf;"
    "  font-size:13px;box-shadow:none;"
    "}"
    "box.toolbar.quiet-dock.compact{padding:3px 4px;}"
    "box.toolbar.quiet-dock.compact button,"
    "box.toolbar.quiet-dock.compact togglebutton{"
    "  min-height:28px;padding:3px 6px;font-size:12px;"
    "}"
    "box.toolbar.quiet-dock button:hover{"
    "  background:#222832;color:#eef2f7;"
    "}"
    "box.toolbar.quiet-dock button.active{"
    "  background:#24354f;border-color:#4f8ef7;color:#eef5ff;"
    "}"
    "box.toolbar.quiet-dock togglebutton.quiet-icon-btn{"
    "  font-size:15px;padding:4px 8px;"
    "}"
    "box.quiet-statusbar{"
    "  min-height:32px;padding:2px 12px;"
    "  background:#15181e;border-top:1px solid #262c36;color:#939fae;"
    "  font-size:12px;"
    "}"
    "box.quiet-statusbar label.status{"
    "  background:transparent;padding:0;border:none;"
    "  font-size:12px;color:#939fae;"
    "}"
    "box.quiet-statusbar.error label.status{color:#ff9b9b;font-weight:700;}"
    "box.quiet-statusbar button{"
    "  min-height:22px;padding:1px 8px;border-radius:6px;"
    "  background:transparent;border:1px solid transparent;color:#adb6c4;"
    "  font-size:12px;box-shadow:none;"
    "}"
    "box.quiet-statusbar button:hover{background:#222832;border-color:#303846;color:#eef2f7;}"
    "box.quiet-statusbar button.quiet-props-pill{"
    "  background:#1f2735;border-color:#374966;color:#cfe0ff;"
    "}"
    "button.quiet-restore{"
    "  background:rgba(24,28,34,0.92);border:1px solid #333c4a;"
    "  border-radius:999px;padding:6px 14px;color:#dbe2ec;"
    "  font-size:12px;font-weight:500;"
    "  box-shadow:0 6px 18px rgba(0,0,0,0.4);"
    "}"
    "button.quiet-restore:hover{background:#222832;border-color:#4f8ef7;color:#ffffff;}"
    "button.quiet-dock-toggle{"
    "  min-width:28px;min-height:28px;padding:2px 8px;"
    "  background:rgba(24,28,34,0.88);border:1px solid #2e3642;"
    "  border-radius:8px;color:#9ca7b8;"
    "}"
    "button.quiet-dock-toggle:hover{background:#222832;color:#eef2f7;}"
    ".quiet-vsep{min-width:1px;background:#2b323d;margin:6px 2px;}"
    "button:focus,togglebutton:focus{"
    "  outline:2px solid #5996fb;outline-offset:1px;"
    "}";

void ui_theme_init(App *a, const char *theme_name) {
  if (!a || a->theme)
    return;
  UiTheme *t = g_new0(UiTheme, 1);
  t->name = g_strdup(theme_name && !strcmp(theme_name, "light") ? "light" : "dark");
  t->provider = gtk_css_provider_new();
  gtk_css_provider_load_from_data(t->provider, quiet_dark_css, -1, NULL);
  GdkScreen *screen = gdk_screen_get_default();
  if (screen)
    gtk_style_context_add_provider_for_screen(
        screen, GTK_STYLE_PROVIDER(t->provider),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
  a->theme = t;
}

void ui_theme_apply(App *a) {
  if (!a || !a->theme)
    return;
  gtk_css_provider_load_from_data(a->theme->provider, quiet_dark_css, -1, NULL);
}

void ui_theme_free(App *a) {
  if (!a || !a->theme)
    return;
  UiTheme *t = a->theme;
  GdkScreen *screen = gdk_screen_get_default();
  if (screen && t->provider)
    gtk_style_context_remove_provider_for_screen(
        screen, GTK_STYLE_PROVIDER(t->provider));
  g_clear_object(&t->provider);
  g_free(t->name);
  g_free(t);
  a->theme = NULL;
}

const char *ui_theme_name(App *a) {
  return a && a->theme && a->theme->name ? a->theme->name : "dark";
}

void ui_theme_set(App *a, const char *theme_name) {
  if (!a || !a->theme)
    return;
  const char *norm = theme_name && !strcmp(theme_name, "light") ? "light" : "dark";
  g_free(a->theme->name);
  a->theme->name = g_strdup(norm);
  ui_theme_apply(a);
}
