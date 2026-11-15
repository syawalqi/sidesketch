#include "ui_internal.h"
#include <string.h>

struct UiTheme {
  char *name;
  GtkCssProvider *provider;
};

typedef struct {
  const char *canvas;
  const char *chrome;
  const char *surface;
  const char *surface_hover;
  const char *border;
  const char *border_hover;
  const char *text;
  const char *muted;
  const char *disabled;
  const char *disabled_border;
  const char *accent;
  const char *selected;
  const char *play_bg;
  const char *play_hover;
  const char *play_border;
  const char *primary_bg;
  const char *primary_fg;
  const char *primary_hover;
  const char *dirty_bg;
  const char *dirty_border;
  const char *dirty_fg;
  const char *err_fg;
  const char *err_bg;
  const char *err_border;
  const char *err_badge_fg;
  const char *dock_bg;
  const char *dock_shadow;
} ThemePalette;

static const ThemePalette dark_palette = {
    .canvas = "#1B1D1E",
    .chrome = "#252728",
    .surface = "#2D3031",
    .surface_hover = "#343839",
    .border = "#414647",
    .border_hover = "#565E60",
    .text = "#E9E9E4",
    .muted = "#AFB5B3",
    .disabled = "#737A78",
    .disabled_border = "#323637",
    .accent = "#9FB0BA",
    .selected = "#39454B",
    .play_bg = "#39454B",
    .play_hover = "#44535A",
    .play_border = "#7B8E99",
    .primary_bg = "#9FB0BA",
    .primary_fg = "#1B1D1E",
    .primary_hover = "#B5C4CD",
    .dirty_bg = "#383123",
    .dirty_border = "#7A6436",
    .dirty_fg = "#E5C687",
    .err_fg = "#FFA4A9",
    .err_bg = "#3B1E22",
    .err_border = "#94444D",
    .err_badge_fg = "#FFD9DC",
    .dock_bg = "#252728",
    .dock_shadow = "none",
};

static const ThemePalette light_palette = {
    .canvas = "#E9EAE6",
    .chrome = "#F5F5F1",
    .surface = "#FAFAF7",
    .surface_hover = "#ECEEE9",
    .border = "#CFD4CF",
    .border_hover = "#9FA9A6",
    .text = "#292F2E",
    .muted = "#616B67",
    .disabled = "#8D9692",
    .disabled_border = "#DEE1DC",
    .accent = "#526B79",
    .selected = "#DFE7E8",
    .play_bg = "#DFE7E8",
    .play_hover = "#CFDBE0",
    .play_border = "#526B79",
    .primary_bg = "#526B79",
    .primary_fg = "#FAFAF7",
    .primary_hover = "#435A67",
    .dirty_bg = "#F6EDD9",
    .dirty_border = "#C29B47",
    .dirty_fg = "#63480F",
    .err_fg = "#9D202C",
    .err_bg = "#FCEBEC",
    .err_border = "#D1707A",
    .err_badge_fg = "#7A1721",
    .dock_bg = "#F5F5F1",
    .dock_shadow = "none",
};

static char *theme_build_css(const ThemePalette *p) {
  GString *g = g_string_sized_new(4096);
  g_string_append_printf(
      g,
      "window,dialog{background:%s;color:%s;}"
      "dialog label,checkbutton,radiobutton{color:%s;}"
      ".heading{font-size:16px;font-weight:bold;color:%s;}"
      ".muted{color:%s;font-size:12px;}"
      ".error{color:%s;}"
      "button,togglebutton{color:%s;background:%s;border:1px solid %s;"
      "border-radius:7px;box-shadow:none;text-shadow:none;padding:6px 10px;"
      "min-height:20px;}"
      "button:hover,togglebutton:hover{background:%s;border-color:%s;color:%s;}"
      "button:checked,togglebutton:checked,.active{background:%s;border-color:%s;color:%s;}"
      "button:disabled,togglebutton:disabled{color:%s;background:%s;border-color:%s;}"
      ".primary{background:%s;border-color:%s;color:%s;font-weight:600;}"
      ".primary:hover{background:%s;border-color:%s;color:%s;}"
      "popover > contents{background:%s;color:%s;border:1px solid %s;box-shadow:none;}"
      "entry,textview,textview text,spinbutton{background:%s;color:%s;border-color:%s;caret-color:%s;}"
      "separator,.quiet-vsep{background:%s;min-width:1px;min-height:1px;}"
      ".quiet-vsep{margin:6px 2px;}",
      p->canvas, p->text, p->text, p->text, p->muted, p->err_fg, p->text,
      p->surface, p->border, p->surface_hover, p->border_hover, p->text,
      p->selected, p->accent, p->text, p->disabled, p->chrome,
      p->disabled_border, p->primary_bg, p->primary_bg, p->primary_fg,
      p->primary_hover, p->primary_hover, p->primary_fg, p->chrome, p->text,
      p->border, p->surface, p->text, p->border, p->accent, p->border);
  g_string_append_printf(
      g,
      "box.quiet-titlebar-scaffold,box.quiet-titlebar-scaffold.titlebar{"
      "min-height:0;min-width:0;padding:0;margin:0;border:none;"
      "background:transparent;box-shadow:none;}"
      "headerbar,headerbar.quiet-header{min-height:48px;padding:4px 10px;"
      "background:%s;color:%s;border-bottom:1px solid %s;box-shadow:none;}"
      "headerbar label{color:%s;}"
      "headerbar.quiet-header button,headerbar.quiet-header togglebutton{"
      "min-height:30px;padding:4px 7px;border-radius:8px;"
      "background:transparent;border:1px solid transparent;color:%s;"
      "box-shadow:none;font-size:12.5px;}"
      "headerbar.quiet-header button.quiet-icon-btn,"
      "headerbar.quiet-header togglebutton.quiet-icon-btn{"
      "font-size:15px;padding:2px 6px;min-width:24px;}"
      "headerbar.quiet-header button:hover,"
      "headerbar.quiet-header togglebutton:hover{"
      "background:%s;border-color:%s;color:%s;}"
      "headerbar.quiet-header togglebutton:checked,"
      "headerbar.quiet-header button.active{"
      "background:%s;border-color:%s;color:%s;}"
      "headerbar.quiet-header button:disabled,"
      "headerbar.quiet-header togglebutton:disabled{"
      "background:transparent;border-color:transparent;color:%s;}"
      "headerbar.quiet-header button.quiet-play{"
      "background:%s;border-color:%s;color:%s;font-weight:600;padding:4px 11px;}"
      "headerbar.quiet-header button.quiet-play:hover{"
      "background:%s;border-color:%s;}"
      "headerbar.quiet-header .quiet-doc-title{color:%s;font-weight:600;font-size:13px;}"
      ".quiet-badge{min-height:0;padding:2px 8px;border-radius:999px;font-size:11px;"
      "font-weight:500;background:%s;border:1px solid %s;color:%s;}"
      ".quiet-badge.dirty{background:%s;border-color:%s;color:%s;}"
      ".quiet-badge.error{background:%s;border-color:%s;color:%s;font-weight:700;}",
      p->chrome, p->text, p->border, p->text, p->muted, p->surface, p->border,
      p->text, p->selected, p->accent, p->text, p->disabled, p->play_bg,
      p->play_border, p->text, p->play_hover, p->accent, p->text, p->surface,
      p->border, p->muted, p->dirty_bg, p->dirty_border, p->dirty_fg, p->err_bg,
      p->err_border, p->err_badge_fg);
  g_string_append_printf(
      g,
      "box.quiet-drawer{background:%s;border-color:%s;color:%s;}"
      "box.quiet-drawer.left{border-right:1px solid %s;}"
      "box.quiet-drawer.right{border-left:1px solid %s;}"
      "box.quiet-drawer .swatch{min-width:24px;min-height:24px;padding:0;border-radius:6px;}"
      ".quiet-insp-title{font-size:15px;font-weight:700;color:%s;}"
      ".quiet-insp-sub{font-size:12px;color:%s;}"
      ".quiet-insp-sec{font-size:12px;font-weight:700;color:%s;margin-top:2px;}"
      ".quiet-insp-muted{font-size:11.5px;color:%s;}"
      ".quiet-insp-error{font-size:11.5px;color:%s;background:%s;border:1px solid %s;border-radius:6px;padding:5px 8px;}"
      ".quiet-field-box{min-height:28px;padding:1px 6px;border-radius:5px;background:%s;border:1px solid %s;}"
      ".quiet-field-box:focus-within{border-color:%s;}"
      ".quiet-field-box.invalid{border-color:%s;}"
      ".quiet-field-tag{font-size:11.5px;color:%s;font-weight:600;min-width:12px;}"
      ".quiet-field-box entry{background:transparent;border:none;box-shadow:none;padding:2px 2px;min-height:22px;color:%s;font-size:12.5px;}"
      ".quiet-field-box entry:focus{outline:none;}"
      ".quiet-field-box entry:disabled{color:%s;}"
      "entry.quiet-insp-entry{min-height:28px;padding:2px 8px;border-radius:5px;background:%s;border:1px solid %s;color:%s;font-size:12.5px;}"
      "entry.quiet-insp-entry:focus{border-color:%s;}"
      "entry.quiet-insp-entry.invalid{border-color:%s;}"
      "entry.quiet-insp-entry:disabled{color:%s;}",
      p->chrome, p->border, p->text, p->border, p->border, p->text, p->muted,
      p->muted, p->muted, p->err_fg, p->err_bg, p->err_border, p->surface,
      p->border, p->accent, p->err_border, p->muted, p->text, p->disabled,
      p->surface, p->border, p->text, p->accent, p->err_border, p->disabled);
  g_string_append_printf(
      g,
      ".quiet-seg button,.quiet-seg togglebutton{min-height:26px;padding:2px 6px;border-radius:5px;"
      "background:transparent;border:1px solid %s;color:%s;font-size:12px;box-shadow:none;}"
      ".quiet-seg button:hover,.quiet-seg togglebutton:hover{background:%s;color:%s;}"
      ".quiet-seg button.active,.quiet-seg togglebutton.active{background:%s;border-color:%s;color:%s;font-weight:600;}"
      ".quiet-seg button:disabled,.quiet-seg togglebutton:disabled{color:%s;border-color:%s;}"
      "button.swatch.active{background:%s;border:1px solid %s;}"
      "button.quiet-insp-btn{min-height:28px;padding:4px 8px;border-radius:6px;background:%s;border:1px solid %s;color:%s;font-size:12px;box-shadow:none;}"
      "button.quiet-insp-btn:hover{background:%s;border-color:%s;color:%s;}"
      "button.quiet-insp-btn:disabled{color:%s;border-color:%s;background:%s;}"
      ".quiet-drawer-head{padding:10px 12px;border-bottom:1px solid %s;}"
      ".quiet-drawer-title{font-weight:600;font-size:12px;color:%s;}"
      "button.quiet-close{min-width:24px;min-height:24px;padding:0 6px;border-radius:6px;}"
      ".quiet-nav-tabs button{min-height:28px;padding:4px 10px;border-radius:6px;background:transparent;border:1px solid transparent;color:%s;font-size:12.5px;box-shadow:none;}"
      ".quiet-nav-tabs button:hover{background:%s;color:%s;}"
      ".quiet-nav-tabs button.active{background:%s;border-color:%s;color:%s;font-weight:600;}"
      "entry#object-search{min-height:30px;padding:2px 8px;border-radius:6px;background:%s;border:1px solid %s;color:%s;font-size:12.5px;}"
      "entry#object-search:focus{border-color:%s;}"
      "listview#object-tree{background:transparent;color:%s;font-size:12.5px;}"
      "listview#object-tree row:selected{background:%s;color:%s;}"
      ".quiet-nav-count{font-size:11.5px;color:%s;}"
      "button.quiet-ghost-btn{min-height:26px;padding:2px 8px;border-radius:6px;background:transparent;border:1px solid %s;color:%s;font-size:11.5px;box-shadow:none;}"
      "button.quiet-ghost-btn:hover{background:%s;border-color:%s;color:%s;}"
      "button.quiet-ghost-btn:disabled{color:%s;border-color:%s;}"
      "button.quiet-nav-add{min-height:32px;padding:4px 10px;border-radius:8px;background:%s;border:1px solid %s;color:%s;font-size:12.5px;box-shadow:none;}"
      "button.quiet-nav-add:hover{background:%s;border-color:%s;color:%s;}",
      p->border, p->muted, p->surface_hover, p->text, p->selected, p->accent,
      p->text, p->disabled, p->disabled_border, p->selected, p->accent,
      p->surface, p->border, p->text, p->surface_hover, p->border_hover,
      p->text, p->disabled, p->disabled_border, p->chrome, p->border, p->muted,
      p->muted, p->surface, p->text, p->selected, p->accent, p->text,
      p->surface, p->border, p->text, p->accent, p->text, p->selected, p->text,
      p->muted, p->border, p->muted, p->surface, p->border_hover, p->text,
      p->disabled, p->disabled_border, p->surface, p->border, p->text,
      p->surface_hover, p->border_hover, p->text);
  g_string_append_printf(
      g,
      "box.toolbar.quiet-dock{background:%s;border:1px solid %s;border-radius:12px;padding:4px 6px;box-shadow:%s;}"
      "box.toolbar.quiet-dock button,box.toolbar.quiet-dock togglebutton{"
      "min-height:30px;padding:4px 10px;border-radius:8px;background:transparent;border:1px solid transparent;color:%s;font-size:13px;box-shadow:none;}"
      "box.toolbar.quiet-dock.compact{padding:3px 4px;}"
      "box.toolbar.quiet-dock.compact button,box.toolbar.quiet-dock.compact togglebutton{min-height:28px;padding:3px 6px;font-size:12px;}"
      "box.toolbar.quiet-dock button:hover,box.toolbar.quiet-dock togglebutton:hover{background:%s;color:%s;}"
      "box.toolbar.quiet-dock button.active{background:%s;border-color:%s;color:%s;}"
      "box.toolbar.quiet-dock button:disabled{color:%s;background:transparent;border-color:transparent;}"
      "box.toolbar.quiet-dock togglebutton.quiet-icon-btn{font-size:15px;padding:4px 8px;}"
      "box.quiet-statusbar{min-height:32px;padding:2px 12px;background:%s;border-top:1px solid %s;color:%s;font-size:12px;}"
      "box.quiet-statusbar label.status{background:transparent;padding:0;border:none;font-size:12px;color:%s;}"
      "box.quiet-statusbar.error label.status{color:%s;font-weight:700;}"
      "box.quiet-statusbar button{min-height:22px;padding:1px 8px;border-radius:6px;background:transparent;border:1px solid transparent;color:%s;font-size:12px;box-shadow:none;}"
      "box.quiet-statusbar button:hover{background:%s;border-color:%s;color:%s;}"
      "box.quiet-statusbar button.quiet-props-pill{background:%s;border-color:%s;color:%s;}"
      "button.quiet-restore{background:%s;border:1px solid %s;border-radius:999px;padding:6px 14px;color:%s;font-size:12px;font-weight:500;box-shadow:%s;}"
      "button.quiet-restore:hover{background:%s;border-color:%s;color:%s;}"
      "button.quiet-restore.error{background:%s;border-color:%s;color:%s;font-weight:700;}"
      "button.quiet-restore.error:hover{background:%s;border-color:%s;color:%s;}"
      "button.quiet-dock-toggle{min-width:28px;min-height:28px;padding:2px 8px;background:%s;border:1px solid %s;border-radius:8px;color:%s;}"
      "button.quiet-dock-toggle:hover{background:%s;color:%s;}"
      ".quiet-start-page,.quiet-start-page viewport{background:%s;color:%s;}"
      ".quiet-start-title{font-size:24px;font-weight:700;color:%s;}"
      "button.quiet-start-primary{background:%s;color:%s;border:1px solid %s;border-radius:5px;padding:7px 14px;font-weight:600;}"
      "button.quiet-start-primary:hover{background:%s;}"
      "button.quiet-start-secondary{background:%s;color:%s;border:1px solid %s;border-radius:5px;padding:7px 14px;}"
      "button.quiet-start-secondary:hover{background:%s;border-color:%s;}"
      "list.quiet-start-list{background:transparent;border-top:1px solid %s;}"
      "row.quiet-start-row{background:transparent;border-bottom:1px solid %s;padding:10px 8px;border-radius:0;}"
      "row.quiet-start-row:hover{background:%s;}"
      "row.quiet-start-row:selected{background:%s;color:%s;}"
      ".quiet-start-row-title{font-size:14px;font-weight:600;color:%s;}"
      ".quiet-start-row-title.missing{color:%s;}"
      "button.quiet-start-link{background:transparent;border:none;color:%s;padding:4px 8px;border-radius:4px;font-weight:500;}"
      "button.quiet-start-link:hover{background:%s;color:%s;}"
      "button.quiet-start-remove{background:transparent;border:none;color:%s;min-width:24px;min-height:24px;padding:2px 6px;border-radius:4px;}"
      "button.quiet-start-remove:hover{background:%s;color:%s;}"
      "button:focus,togglebutton:focus,checkbutton:focus,entry:focus,listview:focus,row:focus{outline:2px solid %s;outline-offset:1px;}",
      p->dock_bg, p->border, p->dock_shadow, p->muted, p->surface, p->text,
      p->selected, p->accent, p->text, p->disabled, p->chrome, p->border,
      p->muted, p->muted, p->err_fg, p->muted, p->surface, p->border, p->text,
      p->selected, p->accent, p->text, p->dock_bg, p->border, p->text,
      p->dock_shadow, p->surface_hover, p->accent, p->text, p->err_bg,
      p->err_border, p->err_badge_fg, p->err_bg, p->err_border, p->err_badge_fg,
      p->dock_bg,
      p->border, p->muted, p->surface_hover, p->text,
      p->canvas, p->text, p->text,
      p->text, p->canvas, p->text, p->primary_hover,
      p->surface, p->text, p->border, p->surface_hover, p->border_hover,
      p->border, p->border, p->surface, p->selected, p->text,
      p->text, p->err_fg,
      p->muted, p->surface, p->text,
      p->muted, p->surface_hover, p->text,
      p->accent);
  return g_string_free(g, FALSE);
}

void ui_theme_init(App *a, const char *theme_name) {
  if (!a || a->theme)
    return;
  UiTheme *t = g_new0(UiTheme, 1);
  t->name =
      g_strdup(theme_name && !strcmp(theme_name, "light") ? "light" : "dark");
  t->provider = gtk_css_provider_new();
  GdkDisplay *display = gdk_display_get_default();
  if (display)
    gtk_style_context_add_provider_for_display(
        display, GTK_STYLE_PROVIDER(t->provider),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  a->theme = t;
  ui_theme_apply(a);
}

void ui_theme_apply(App *a) {
  if (!a || !a->theme)
    return;
  gboolean light = ui_theme_is_light(a);
  GtkSettings *settings = gtk_settings_get_default();
  if (settings)
#if GTK_CHECK_VERSION(4, 20, 0)
    g_object_set(settings, "gtk-interface-color-scheme",
                 light ? GTK_INTERFACE_COLOR_SCHEME_LIGHT
                       : GTK_INTERFACE_COLOR_SCHEME_DARK,
                 NULL);
#else
    g_object_set(settings, "gtk-application-prefer-dark-theme", !light, NULL);
#endif
  char *built = theme_build_css(light ? &light_palette : &dark_palette);
  gtk_css_provider_load_from_string(a->theme->provider, built);
  g_free(built);
  if (a->window)
    gtk_widget_queue_draw(a->window);
}

void ui_theme_free(App *a) {
  if (!a || !a->theme)
    return;
  UiTheme *t = a->theme;
  GdkDisplay *display = gdk_display_get_default();
  if (display && t->provider)
    gtk_style_context_remove_provider_for_display(
        display, GTK_STYLE_PROVIDER(t->provider));
  g_clear_object(&t->provider);
  g_free(t->name);
  g_free(t);
  a->theme = NULL;
}

const char *ui_theme_name(App *a) {
  return a && a->theme && a->theme->name ? a->theme->name : "dark";
}

gboolean ui_theme_is_light(App *a) {
  return a && a->theme && a->theme->name && !strcmp(a->theme->name, "light");
}

void ui_theme_set(App *a, const char *theme_name) {
  if (!a || !a->theme)
    return;
  const char *norm =
      theme_name && !strcmp(theme_name, "light") ? "light" : "dark";
  if (!strcmp(ui_theme_name(a), norm))
    return;
  g_free(a->theme->name);
  a->theme->name = g_strdup(norm);
  if (a->scene)
    scene_cache_set_light(a->scene, ui_theme_is_light(a));
  ui_theme_apply(a);
}
