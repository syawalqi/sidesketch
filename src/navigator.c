#include "ld.h"
#include "ui_internal.h"
#include <math.h>
#include <string.h>

#define NAV_REBUILD_CHUNK 512

typedef struct {
  guint64 revision, generation;
  char *document, *query;
  gboolean screens_only, active;
  guint index, count;
  GHashTable *groups, *frames, *matches, *needed;
} NavRebuild;

/* GtkTreeView reuses cell renderers: one shared GtkTreeStore serves both
 * Objects and Screens tabs and releases all rows/timers when closed. */
struct Navigator {
  App *app;
  GtkWidget *panel, *search, *tree, *count;
  GtkWidget *close_btn, *tab_objects, *tab_screens;
  GtkWidget *focus_btn, *start_btn, *add_btn, *add_popover;
  GtkTreeStore *store;
  guint timer;
  guint64 revision, generation;
  guint last_frame_count;
  gboolean frame_count_valid;
  char *document, *selected;
  guint selected_count;
  gboolean syncing, selected_valid, screens_only, built_screens_only;
  NavRebuild rebuild;
};

enum { NAV_ID, NAV_TEXT, NAV_GROUP, NAV_TOOLTIP, NAV_COLUMNS };

static void rebuild_reset(Navigator *n) {
  g_clear_pointer(&n->rebuild.document, g_free);
  g_clear_pointer(&n->rebuild.query, g_free);
  g_clear_pointer(&n->rebuild.groups, g_hash_table_unref);
  g_clear_pointer(&n->rebuild.frames, g_hash_table_unref);
  g_clear_pointer(&n->rebuild.matches, g_hash_table_unref);
  g_clear_pointer(&n->rebuild.needed, g_hash_table_unref);
  n->rebuild.active = FALSE;
  n->rebuild.index = 0;
  n->rebuild.count = 0;
}

static void sanitize_line(char *text) {
  for (char *p = text; p && *p; p++)
    if (*p == '\n' || *p == '\r')
      *p = ' ';
}

static Shape *single_selected(App *a) {
  if (!a || !a->doc || !a->selection || g_hash_table_size(a->selection) != 1)
    return NULL;
  GHashTableIter it;
  gpointer id;
  g_hash_table_iter_init(&it, a->selection);
  return g_hash_table_iter_next(&it, &id, NULL) ? doc_find(a->doc, id) : NULL;
}

static void update_chrome(Navigator *n) {
  if (!n || !n->app)
    return;
  App *a = n->app;
  guint frames = a->doc ? a->doc->frame_count : 0;
  if (!n->frame_count_valid || n->last_frame_count != frames) {
    char *lbl = g_strdup_printf("Screens %u", frames);
    gtk_button_set_label(GTK_BUTTON(n->tab_screens), lbl);
    g_free(lbl);
    n->last_frame_count = frames;
    n->frame_count_valid = TRUE;
  }

  GtkStyleContext *octx = gtk_widget_get_style_context(n->tab_objects);
  GtkStyleContext *sctx = gtk_widget_get_style_context(n->tab_screens);
  if (n->screens_only) {
    gtk_style_context_remove_class(octx, "active");
    gtk_style_context_add_class(sctx, "active");
  } else {
    gtk_style_context_add_class(octx, "active");
    gtk_style_context_remove_class(sctx, "active");
  }
  gtk_entry_set_placeholder_text(
      GTK_ENTRY(n->search),
      n->screens_only ? "Search screens" : "Search objects");

  gboolean can_focus = a->doc && !a->playing && !a->dragging && a->selection &&
                       g_hash_table_size(a->selection) > 0;
  Shape *sel = single_selected(a);
  gboolean can_start =
      sel && !a->playing && !a->dragging &&
      (shape_is_frame(sel) || shape_screen(a->doc, sel) != NULL);

  if (n->focus_btn)
    gtk_widget_set_sensitive(n->focus_btn, can_focus);
  if (n->start_btn) {
    gtk_widget_set_visible(n->start_btn, n->screens_only);
    gtk_widget_set_sensitive(n->start_btn, can_start);
  }
  if (n->add_btn)
    gtk_widget_set_sensitive(n->add_btn, a->doc && !a->playing && !a->dragging);
}

gboolean navigator_visible(App *a) {
  return a && a->navigator && gtk_widget_get_visible(a->navigator->panel);
}

gboolean navigator_has_pending_update(App *a) {
  return a && a->navigator &&
         (a->navigator->timer != 0 || a->navigator->rebuild.active);
}

gboolean navigator_is_screens_tab(App *a) {
  return a && a->navigator && a->navigator->screens_only;
}

void navigator_focus(App *a, const char *id) {
  if (!a || a->playing || !a->doc)
    return;
  Shape *s = doc_find(a->doc, id);
  if (!s || a->dragging || a->panning)
    return;
  double x, y, w, h;
  shape_bounds(a->doc, s, &x, &y, &w, &h);
  double left = 24;
  double width = MAX(32, a->width - left - 24),
         height = MAX(32, a->height - 140);
  a->zoom = CLAMP(MIN(width / MAX(32, w + 48), height / MAX(32, h + 48)),
                  LD_MIN_ZOOM, LD_MAX_ZOOM);
  a->pan_x = left + width / 2 - (x + w / 2) * a->zoom;
  a->pan_y = 100 + height / 2 - (y + h / 2) * a->zoom;
  app_navigation_changed(a);
  app_refresh(a);
}

static void selected(GtkTreeSelection *selection, gpointer data) {
  Navigator *n = data;
  App *a = n->app;
  if (n->syncing)
    return;
  n->selected_valid = FALSE;
  if (a->dragging || a->panning)
    return;
  GtkTreeIter row;
  GtkTreeModel *model;
  if (!gtk_tree_selection_get_selected(selection, &model, &row))
    return;
  char *id = NULL;
  gboolean group = FALSE;
  gtk_tree_model_get(model, &row, NAV_ID, &id, NAV_GROUP, &group, -1);
  g_hash_table_remove_all(a->selection);
  if (group) {
    GPtrArray *members = doc_group(a->doc, id);
    for (guint i = 0; members && i < members->len; i++)
      g_hash_table_add(a->selection,
                       g_strdup(((Shape *)members->pdata[i])->id));
  } else if (id && doc_find(a->doc, id))
    g_hash_table_add(a->selection, g_strdup(id));
  g_free(id);
  app_refresh(a);
}

static void activated(GtkTreeView *tree, GtkTreePath *path,
                      GtkTreeViewColumn *column, gpointer data) {
  (void)tree;
  (void)column;
  Navigator *n = data;
  GtkTreeIter row;
  if (gtk_tree_model_get_iter(GTK_TREE_MODEL(n->store), &row, path)) {
    char *id = NULL;
    gtk_tree_model_get(GTK_TREE_MODEL(n->store), &row, NAV_ID, &id, -1);
    if (id)
      navigator_focus(n->app, id);
    g_free(id);
  }
}

static gboolean match(Shape *s, const char *query) {
  if (!*query)
    return TRUE;
  char *text = g_utf8_casefold(s->label, -1), *id = g_utf8_casefold(s->id, -1);
  gboolean found = strstr(text, query) || strstr(id, query);
  g_free(text);
  g_free(id);
  return found;
}

static gboolean sync_row(GtkTreeModel *model, GtkTreePath *path,
                         GtkTreeIter *row, gpointer data) {
  Navigator *n = data;
  char *id = NULL;
  gboolean group = FALSE;
  gtk_tree_model_get(model, row, NAV_ID, &id, NAV_GROUP, &group, -1);
  if (!group && id && g_hash_table_contains(n->app->selection, id)) {
    GtkTreeSelection *selection =
        gtk_tree_view_get_selection(GTK_TREE_VIEW(n->tree));
    gtk_tree_view_expand_to_path(GTK_TREE_VIEW(n->tree), path);
    gtk_tree_selection_select_iter(selection, row);
    g_free(id);
    return TRUE;
  }
  g_free(id);
  return FALSE;
}

static void append_frame_row(Navigator *n, Shape *s) {
  const char *label = *s->label ? s->label : "Screen";
  const char *prefix = s->prototype_start ? "▶ " : "";
  int iw = (int)lround(s->w), ih = (int)lround(s->h);
  char *name = n->rebuild.screens_only
                   ? g_strdup_printf("%s%s  (%d×%d)", prefix, label, iw, ih)
                   : g_strdup_printf("%s%s", prefix, label);
  sanitize_line(name);
  char *tip = g_strdup_printf("%s · %d×%d · %s",
                              s->prototype_start ? "Starting screen" : "Screen",
                              iw, ih, s->id);
  GtkTreeIter *row = g_new(GtkTreeIter, 1);
  gtk_tree_store_append(n->store, row, NULL);
  gtk_tree_store_set(n->store, row, NAV_ID, s->id, NAV_TEXT, name, NAV_GROUP,
                     FALSE, NAV_TOOLTIP, tip, -1);
  g_free(name);
  g_free(tip);
  g_hash_table_insert(n->rebuild.frames, g_strdup(s->id), row);
}

static void rebuild_step(Navigator *n) {
  Doc *doc = n->app->doc;
  if (!doc || n->rebuild.screens_only)
    return;
  guint end = MIN(doc->shapes->len, n->rebuild.index + NAV_REBUILD_CHUNK);
  gboolean has_query = *n->rebuild.query != '\0';
  n->syncing = TRUE;
  for (; n->rebuild.index < end; n->rebuild.index++) {
    Shape *s = doc->shapes->pdata[n->rebuild.index];
    if (shape_is_frame(s)) {
      if (!has_query || g_hash_table_contains(n->rebuild.matches, s->id))
        n->rebuild.count++;
      continue;
    }
    if (has_query && !g_hash_table_contains(n->rebuild.matches, s->id) &&
        !g_hash_table_contains(n->rebuild.matches, s->screen))
      continue;
    GtkTreeIter *screen_row =
                    *s->screen ? g_hash_table_lookup(n->rebuild.frames, s->screen)
                               : NULL,
                *parent = screen_row, row;
    if (*s->parent) {
      parent = g_hash_table_lookup(n->rebuild.groups, s->parent);
      if (!parent) {
        parent = g_new(GtkTreeIter, 1);
        gtk_tree_store_append(n->store, parent, screen_row);
        char *gname = g_strdup_printf("Group · %s", s->parent);
        gtk_tree_store_set(n->store, parent, NAV_ID, s->parent, NAV_TEXT, gname,
                           NAV_GROUP, TRUE, NAV_TOOLTIP, gname, -1);
        g_free(gname);
        g_hash_table_insert(n->rebuild.groups, g_strdup(s->parent), parent);
      }
    }
    char *name = *s->label ? g_strdup(s->label)
                           : g_strdup_printf("%s · %s", s->type, s->id);
    sanitize_line(name);
    char *tip = *s->screen
                    ? g_strdup_printf("%s · %s · %s · %s",
                                      *s->label ? s->label : s->type, s->type,
                                      s->id, s->screen)
                    : g_strdup_printf("%s · %s · %s",
                                      *s->label ? s->label : s->type, s->type,
                                      s->id);
    gtk_tree_store_append(n->store, &row, parent);
    gtk_tree_store_set(n->store, &row, NAV_ID, s->id, NAV_TEXT, name, NAV_GROUP,
                       FALSE, NAV_TOOLTIP, tip, -1);
    g_free(name);
    g_free(tip);
    n->rebuild.count++;
  }
  n->syncing = FALSE;
}

static void rebuild_finish(Navigator *n) {
  Doc *doc = n->app->doc;
  n->syncing = TRUE;
  if (*n->rebuild.query && n->rebuild.count <= 500)
    gtk_tree_view_expand_all(GTK_TREE_VIEW(n->tree));
  char *count_text;
  if (n->rebuild.screens_only)
    count_text = *n->rebuild.query
                     ? g_strdup_printf("%u matching screens", n->rebuild.count)
                     : g_strdup_printf(
                           n->rebuild.count == 1 ? "1 screen" : "%u screens",
                           n->rebuild.count);
  else
    count_text = *n->rebuild.query
                     ? g_strdup_printf("%u matching objects", n->rebuild.count)
                     : g_strdup_printf(
                           n->rebuild.count == 1 ? "1 object" : "%u objects",
                           n->rebuild.count);
  gtk_label_set_text(GTK_LABEL(n->count), count_text);
  g_free(count_text);

  n->revision = doc->rev;
  n->generation = doc->generation;
  n->built_screens_only = n->rebuild.screens_only;
  g_free(n->document);
  n->document = g_strdup(doc->id);
  rebuild_reset(n);
  n->syncing = FALSE;
  update_chrome(n);
  navigator_refresh(n->app);
}

static void rebuild_begin(Navigator *n) {
  rebuild_reset(n);
  if (!navigator_visible(n->app) || !n->app->doc)
    return;
  Doc *doc = n->app->doc;
  n->syncing = TRUE;
  n->selected_valid = FALSE;
  gtk_tree_store_clear(n->store);

  n->rebuild.active = TRUE;
  n->rebuild.revision = doc->rev;
  n->rebuild.generation = doc->generation;
  n->rebuild.document = g_strdup(doc->id);
  n->rebuild.screens_only = n->screens_only;
  n->rebuild.query = g_utf8_casefold(gtk_entry_get_text(GTK_ENTRY(n->search)), -1);
  n->rebuild.index = 0;
  n->rebuild.count = 0;
  n->rebuild.frames =
      g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
  n->rebuild.groups =
      g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);

  gboolean has_query = *n->rebuild.query != '\0';
  if (n->rebuild.screens_only) {
    GPtrArray *frames = doc->frames;
    if (frames) {
      for (guint i = 0; i < frames->len; i++) {
        Shape *s = frames->pdata[i];
        if (!has_query || match(s, n->rebuild.query)) {
          append_frame_row(n, s);
          n->rebuild.count++;
        }
      }
    } else {
      for (guint i = 0; i < doc->shapes->len; i++) {
        Shape *s = doc->shapes->pdata[i];
        if (shape_is_frame(s) && (!has_query || match(s, n->rebuild.query))) {
          append_frame_row(n, s);
          n->rebuild.count++;
        }
      }
    }
    n->rebuild.index = doc->shapes->len;
  } else if (has_query) {
    n->rebuild.matches =
        g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    n->rebuild.needed =
        g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    for (guint i = 0; i < doc->shapes->len; i++) {
      Shape *s = doc->shapes->pdata[i];
      if (match(s, n->rebuild.query)) {
        g_hash_table_add(n->rebuild.matches, g_strdup(s->id));
        if (*s->screen)
          g_hash_table_add(n->rebuild.needed, g_strdup(s->screen));
        if (shape_is_frame(s))
          g_hash_table_add(n->rebuild.needed, g_strdup(s->id));
      }
    }
    GPtrArray *frames = doc->frames;
    if (frames) {
      for (guint i = 0; i < frames->len; i++) {
        Shape *s = frames->pdata[i];
        if (g_hash_table_contains(n->rebuild.needed, s->id))
          append_frame_row(n, s);
      }
    } else {
      for (guint i = 0; i < doc->shapes->len; i++) {
        Shape *s = doc->shapes->pdata[i];
        if (shape_is_frame(s) && g_hash_table_contains(n->rebuild.needed, s->id))
          append_frame_row(n, s);
      }
    }
  } else {
    GPtrArray *frames = doc->frames;
    if (frames) {
      for (guint i = 0; i < frames->len; i++)
        append_frame_row(n, frames->pdata[i]);
    } else {
      for (guint i = 0; i < doc->shapes->len; i++) {
        Shape *s = doc->shapes->pdata[i];
        if (shape_is_frame(s))
          append_frame_row(n, s);
      }
    }
  }
  n->syncing = FALSE;

  rebuild_step(n);
  if (n->rebuild.index >= doc->shapes->len)
    rebuild_finish(n);
  else {
    char *loading = g_strdup_printf("Loading objects (%u)…", n->rebuild.index);
    gtk_label_set_text(GTK_LABEL(n->count), loading);
    g_free(loading);
  }
}

static gboolean rebuild_tick(gpointer data) {
  Navigator *n = data;
  if (!navigator_visible(n->app) || !n->app->doc || n->app->playing) {
    rebuild_reset(n);
    n->timer = 0;
    return G_SOURCE_REMOVE;
  }
  Doc *doc = n->app->doc;
  if (!n->rebuild.active || n->rebuild.revision != doc->rev ||
      n->rebuild.generation != doc->generation ||
      g_strcmp0(n->rebuild.document, doc->id) ||
      n->rebuild.screens_only != n->screens_only) {
    rebuild_begin(n);
    if (!n->rebuild.active) {
      n->timer = 0;
      return G_SOURCE_REMOVE;
    }
    return G_SOURCE_CONTINUE;
  }
  rebuild_step(n);
  if (n->rebuild.index >= doc->shapes->len) {
    rebuild_finish(n);
    n->timer = 0;
    return G_SOURCE_REMOVE;
  }
  return G_SOURCE_CONTINUE;
}

static gboolean rebuild_idle(gpointer data) {
  Navigator *n = data;
  n->timer = 0;
  rebuild_begin(n);
  if (n->rebuild.active)
    n->timer = g_idle_add(rebuild_tick, n);
  return G_SOURCE_REMOVE;
}

static void search_changed(GtkEditable *entry, gpointer data) {
  (void)entry;
  Navigator *n = data;
  if (n->syncing || !navigator_visible(n->app))
    return;
  if (n->timer) {
    g_source_remove(n->timer);
    n->timer = 0;
  }
  rebuild_reset(n);
  n->timer = g_timeout_add(150, rebuild_idle, n);
}

void navigator_refresh(App *a) {
  Navigator *n = a ? a->navigator : NULL;
  if (!n || n->syncing || !navigator_visible(a))
    return;
  update_chrome(n);
  if (n->rebuild.active)
    return;
  if (g_strcmp0(n->document, a->doc->id) || n->revision != a->doc->rev ||
      n->generation != a->doc->generation ||
      n->built_screens_only != n->screens_only) {
    if (!n->timer)
      n->timer = g_idle_add(rebuild_idle, n);
    return;
  }
  guint count = MIN(2, g_hash_table_size(a->selection));
  const char *selected_id = NULL;
  if (count == 1) {
    GHashTableIter it;
    gpointer id;
    g_hash_table_iter_init(&it, a->selection);
    if (g_hash_table_iter_next(&it, &id, NULL))
      selected_id = id;
  }
  if (n->selected_valid && n->selected_count == count &&
      !g_strcmp0(n->selected, selected_id))
    return;
  n->selected_valid = TRUE;
  n->selected_count = count;
  g_free(n->selected);
  n->selected = g_strdup(selected_id);
  n->syncing = TRUE;
  gtk_tree_selection_unselect_all(
      gtk_tree_view_get_selection(GTK_TREE_VIEW(n->tree)));
  if (g_hash_table_size(a->selection) == 1)
    gtk_tree_model_foreach(GTK_TREE_MODEL(n->store), sync_row, n);
  n->syncing = FALSE;
}

void navigator_close_cleanup(App *a) {
  Navigator *n = a ? a->navigator : NULL;
  if (!n)
    return;
  if (n->add_popover)
    gtk_popover_popdown(GTK_POPOVER(n->add_popover));
  gtk_widget_hide(n->panel);
  if (n->timer) {
    g_source_remove(n->timer);
    n->timer = 0;
  }
  rebuild_reset(n);
  n->syncing = TRUE;
  gtk_entry_set_text(GTK_ENTRY(n->search), "");
  gtk_tree_store_clear(n->store);
  g_clear_pointer(&n->document, g_free);
  g_clear_pointer(&n->selected, g_free);
  n->selected_valid = FALSE;
  n->syncing = FALSE;
}

void navigator_toggle(App *a, gboolean search) {
  if (!a || a->playing)
    return;
  Navigator *n = a->navigator;
  if (!n)
    return;
  if (!search && navigator_visible(a)) {
    navigator_close_cleanup(a);
    gtk_widget_grab_focus(a->area);
    ui_shell_on_navigator_changed(a, FALSE, TRUE);
  } else {
    gtk_widget_show(n->panel);
    ui_shell_on_navigator_changed(a, TRUE, TRUE);
    if (navigator_visible(a)) {
      update_chrome(n);
      navigator_refresh(a);
      gtk_widget_grab_focus(n->search);
    }
  }
  app_refresh(a);
}

static void toggle(GtkButton *button, gpointer data) {
  (void)button;
  navigator_toggle(data, FALSE);
}

static void on_close_clicked(GtkButton *button, gpointer data) {
  (void)button;
  Navigator *n = data;
  navigator_toggle(n->app, FALSE);
}

static void on_tab_clicked(GtkButton *button, gpointer data) {
  Navigator *n = data;
  gboolean want_screens = (GTK_WIDGET(button) == n->tab_screens);
  if (n->screens_only == want_screens)
    return;
  n->screens_only = want_screens;
  update_chrome(n);
  if (n->timer) {
    g_source_remove(n->timer);
    n->timer = 0;
  }
  if (navigator_visible(n->app)) {
    rebuild_begin(n);
    if (n->rebuild.active)
      n->timer = g_idle_add(rebuild_tick, n);
  }
}

static void on_start_screen_clicked(GtkButton *button, gpointer data) {
  (void)button;
  Navigator *n = data;
  if (n && n->app)
    prototype_set_start(n->app);
}

static void zoom_selected(GtkButton *button, gpointer data) {
  (void)button;
  App *a = data;
  GHashTableIter it;
  gpointer id;
  g_hash_table_iter_init(&it, a->selection);
  if (g_hash_table_iter_next(&it, &id, NULL))
    navigator_focus(a, id);
}

void navigator_create(App *a, GtkWidget *host) {
  Navigator *n = g_new0(Navigator, 1);
  a->navigator = n;
  n->app = a;

  n->panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_name(n->panel, "object-navigator");
  gtk_style_context_add_class(gtk_widget_get_style_context(n->panel),
                              "quiet-drawer");
  gtk_style_context_add_class(gtk_widget_get_style_context(n->panel), "left");
  gtk_widget_set_size_request(n->panel, 248, -1);
  gtk_widget_set_valign(n->panel, GTK_ALIGN_FILL);

  /* Matching quiet drawer header with title and Close button (F2). */
  GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_style_context_add_class(gtk_widget_get_style_context(head),
                              "quiet-drawer-head");
  GtkWidget *title = gtk_label_new("Objects");
  gtk_label_set_xalign(GTK_LABEL(title), 0);
  gtk_style_context_add_class(gtk_widget_get_style_context(title),
                              "quiet-drawer-title");
  gtk_box_pack_start(GTK_BOX(head), title, TRUE, TRUE, 0);

  n->close_btn = gtk_button_new_with_label("×");
  gtk_widget_set_tooltip_text(n->close_btn, "Close Objects (F2)");
  atk_object_set_name(gtk_widget_get_accessible(n->close_btn), "Close Objects");
  gtk_style_context_add_class(gtk_widget_get_style_context(n->close_btn),
                              "quiet-close");
  g_signal_connect(n->close_btn, "clicked", G_CALLBACK(on_close_clicked), n);
  gtk_box_pack_end(GTK_BOX(head), n->close_btn, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(n->panel), head, FALSE, FALSE, 0);

  GtkWidget *body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_container_set_border_width(GTK_CONTAINER(body), 10);

  GtkWidget *tabs = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_style_context_add_class(gtk_widget_get_style_context(tabs),
                              "quiet-nav-tabs");
  n->tab_objects = gtk_button_new_with_label("Objects");
  gtk_widget_set_tooltip_text(n->tab_objects,
                              "Show frames, groups, and objects");
  atk_object_set_name(gtk_widget_get_accessible(n->tab_objects), "Objects tab");
  gtk_style_context_add_class(gtk_widget_get_style_context(n->tab_objects),
                              "active");
  g_signal_connect(n->tab_objects, "clicked", G_CALLBACK(on_tab_clicked), n);

  n->tab_screens = gtk_button_new_with_label("Screens 0");
  gtk_widget_set_tooltip_text(n->tab_screens,
                              "Show screen frames and screen actions");
  atk_object_set_name(gtk_widget_get_accessible(n->tab_screens), "Screens tab");
  g_signal_connect(n->tab_screens, "clicked", G_CALLBACK(on_tab_clicked), n);
  gtk_box_pack_start(GTK_BOX(tabs), n->tab_objects, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(tabs), n->tab_screens, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(body), tabs, FALSE, FALSE, 0);

  n->search = gtk_search_entry_new();
  gtk_widget_set_name(n->search, "object-search");
  gtk_entry_set_placeholder_text(GTK_ENTRY(n->search), "Search objects");
  gtk_box_pack_start(GTK_BOX(body), n->search, FALSE, FALSE, 0);

  GtkWidget *sep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
  gtk_box_pack_start(GTK_BOX(body), sep, FALSE, FALSE, 0);

  n->store = gtk_tree_store_new(NAV_COLUMNS, G_TYPE_STRING, G_TYPE_STRING,
                                G_TYPE_BOOLEAN, G_TYPE_STRING);
  n->tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(n->store));
  gtk_widget_set_name(n->tree, "object-tree");
  gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(n->tree), FALSE);
  gtk_tree_view_set_tooltip_column(GTK_TREE_VIEW(n->tree), NAV_TOOLTIP);
  GtkCellRenderer *cell = gtk_cell_renderer_text_new();
  g_object_set(cell, "ellipsize", PANGO_ELLIPSIZE_END, "width-chars", 22, NULL);
  gtk_tree_view_insert_column_with_attributes(
      GTK_TREE_VIEW(n->tree), -1, "Objects", cell, "text", NAV_TEXT, NULL);
  GtkTreeViewColumn *column =
      gtk_tree_view_get_column(GTK_TREE_VIEW(n->tree), 0);
  gtk_tree_view_column_set_sizing(column, GTK_TREE_VIEW_COLUMN_FIXED);
  gtk_tree_view_set_fixed_height_mode(GTK_TREE_VIEW(n->tree), TRUE);

  GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER,
                                 GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(scroll),
                                                  FALSE);
  gtk_container_add(GTK_CONTAINER(scroll), n->tree);
  gtk_box_pack_start(GTK_BOX(body), scroll, TRUE, TRUE, 0);

  GtkWidget *footer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  GtkWidget *status_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  n->count = gtk_label_new("");
  gtk_label_set_xalign(GTK_LABEL(n->count), 0);
  gtk_label_set_ellipsize(GTK_LABEL(n->count), PANGO_ELLIPSIZE_END);
  gtk_style_context_add_class(gtk_widget_get_style_context(n->count),
                              "quiet-nav-count");
  gtk_box_pack_start(GTK_BOX(status_row), n->count, TRUE, TRUE, 0);

  n->focus_btn = gtk_button_new_with_label("Focus");
  gtk_widget_set_tooltip_text(n->focus_btn, "Zoom to selected object");
  atk_object_set_name(gtk_widget_get_accessible(n->focus_btn),
                      "Focus selected");
  gtk_style_context_add_class(gtk_widget_get_style_context(n->focus_btn),
                              "quiet-ghost-btn");
  g_signal_connect(n->focus_btn, "clicked", G_CALLBACK(zoom_selected), a);
  gtk_box_pack_end(GTK_BOX(status_row), n->focus_btn, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(footer), status_row, FALSE, FALSE, 0);

  n->start_btn = gtk_button_new_with_label("Make starting screen");
  gtk_widget_set_tooltip_text(
      n->start_btn, "Mark selected screen as starting screen for Prototype");
  atk_object_set_name(gtk_widget_get_accessible(n->start_btn),
                      "Make starting screen");
  gtk_style_context_add_class(gtk_widget_get_style_context(n->start_btn),
                              "quiet-ghost-btn");
  g_signal_connect(n->start_btn, "clicked",
                   G_CALLBACK(on_start_screen_clicked), n);
  gtk_box_pack_start(GTK_BOX(footer), n->start_btn, FALSE, FALSE, 0);

  n->add_btn = gtk_menu_button_new();
  gtk_button_set_label(GTK_BUTTON(n->add_btn), "+ Add screen");
  gtk_widget_set_tooltip_text(n->add_btn,
                              "Create a screen frame or assign objects");
  atk_object_set_name(gtk_widget_get_accessible(n->add_btn), "Add screen");
  gtk_style_context_add_class(gtk_widget_get_style_context(n->add_btn),
                              "quiet-nav-add");
  n->add_popover = gtk_popover_new(n->add_btn);
  GtkWidget *add_box = frame_ui_build_menu_box(a, n->add_popover);
  gtk_container_add(GTK_CONTAINER(n->add_popover), add_box);
  gtk_widget_show_all(add_box);
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(n->add_btn), n->add_popover);
  gtk_box_pack_start(GTK_BOX(footer), n->add_btn, FALSE, FALSE, 0);

  gtk_box_pack_start(GTK_BOX(body), footer, FALSE, FALSE, 0);
  gtk_box_pack_start(GTK_BOX(n->panel), body, TRUE, TRUE, 0);

  g_signal_connect(n->search, "changed", G_CALLBACK(search_changed), n);
  g_signal_connect(n->tree, "row-activated", G_CALLBACK(activated), n);
  g_signal_connect(gtk_tree_view_get_selection(GTK_TREE_VIEW(n->tree)),
                   "changed", G_CALLBACK(selected), n);

  gtk_box_pack_start(GTK_BOX(host), n->panel, FALSE, TRUE, 0);
  gtk_widget_show_all(n->panel);
  gtk_widget_set_no_show_all(n->start_btn, TRUE);
  gtk_widget_hide(n->start_btn);
  gtk_widget_set_no_show_all(n->panel, TRUE);
  gtk_widget_hide(n->panel);

  GtkWidget *button = gtk_button_new_with_label("Objects");
  g_object_set_data(G_OBJECT(button), "editor-control", GINT_TO_POINTER(1));
  gtk_widget_set_tooltip_text(button, "Find and navigate objects (Ctrl+F)");
  gtk_header_bar_pack_start(GTK_HEADER_BAR(a->title_label), button);
  g_signal_connect(button, "clicked", G_CALLBACK(toggle), a);
}

void navigator_free(App *a) {
  Navigator *n = a->navigator;
  if (!n)
    return;
  if (n->timer)
    g_source_remove(n->timer);
  rebuild_reset(n);
  g_signal_handlers_disconnect_by_data(n->search, n);
  g_signal_handlers_disconnect_by_data(n->tree, n);
  g_signal_handlers_disconnect_by_data(
      gtk_tree_view_get_selection(GTK_TREE_VIEW(n->tree)), n);
  g_signal_handlers_disconnect_by_data(n->close_btn, n);
  g_signal_handlers_disconnect_by_data(n->tab_objects, n);
  g_signal_handlers_disconnect_by_data(n->tab_screens, n);
  g_signal_handlers_disconnect_by_data(n->start_btn, n);
  g_object_unref(n->store);
  g_free(n->document);
  g_free(n->selected);
  /* Signals disappear with the window immediately after this call. */
  g_free(n);
  a->navigator = NULL;
}
