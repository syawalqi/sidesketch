#include "ld.h"
#include "ui_internal.h"

/* GtkTreeView reuses cell renderers: the model contains IDs, not widgets or
 * shape copies. No rows are retained while the panel is closed. */
struct Navigator {
  App *app;
  GtkWidget *panel, *search, *tree, *count;
  GtkTreeStore *store;
  guint timer;
  guint64 revision, generation;
  char *document, *selected;
  guint selected_count;
  gboolean syncing, selected_valid;
};
enum { NAV_ID, NAV_TEXT, NAV_GROUP, NAV_COLUMNS };

gboolean navigator_visible(App *a) {
  return a->navigator && gtk_widget_get_visible(a->navigator->panel);
}
void navigator_focus(App *a, const char *id) {
  if (a->playing)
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
  char *id;
  gboolean group;
  gtk_tree_model_get(model, &row, NAV_ID, &id, NAV_GROUP, &group, -1);
  g_hash_table_remove_all(a->selection);
  if (group) {
    GPtrArray *members = doc_group(a->doc, id);
    for (guint i = 0; members && i < members->len; i++)
      g_hash_table_add(a->selection,
                       g_strdup(((Shape *)members->pdata[i])->id));
  } else if (doc_find(a->doc, id))
    g_hash_table_add(a->selection, g_strdup(id));
  g_free(id);
  app_refresh(a);
}
static void activated(GtkTreeView *tree, GtkTreePath *path,
                      GtkTreeViewColumn *column, gpointer data) {
  Navigator *n = data;
  GtkTreeIter row;
  if (gtk_tree_model_get_iter(GTK_TREE_MODEL(n->store), &row, path)) {
    char *id;
    gtk_tree_model_get(GTK_TREE_MODEL(n->store), &row, NAV_ID, &id, -1);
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
  char *id;
  gboolean group;
  gtk_tree_model_get(model, row, NAV_ID, &id, NAV_GROUP, &group, -1);
  if (!group && g_hash_table_contains(n->app->selection, id)) {
    GtkTreeSelection *selection =
        gtk_tree_view_get_selection(GTK_TREE_VIEW(n->tree));
    gtk_tree_view_expand_to_path(GTK_TREE_VIEW(n->tree), path);
    gtk_tree_selection_select_iter(selection, row);
  }
  g_free(id);
  return FALSE;
}
static gboolean rebuild(gpointer data) {
  Navigator *n = data;
  n->timer = 0;
  if (!navigator_visible(n->app))
    return G_SOURCE_REMOVE;
  n->syncing = TRUE;
  n->selected_valid = FALSE;
  gtk_tree_store_clear(n->store);
  char *query = g_utf8_casefold(gtk_entry_get_text(GTK_ENTRY(n->search)), -1);
  GHashTable *groups =
                 g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free),
             *frames =
                 g_hash_table_new_full(g_str_hash, g_str_equal, NULL, g_free),
             *matches = g_hash_table_new(g_str_hash, g_str_equal),
             *needed = g_hash_table_new(g_str_hash, g_str_equal);
  for (guint i = 0; i < n->app->doc->shapes->len; i++) {
    Shape *s = n->app->doc->shapes->pdata[i];
    if (match(s, query)) {
      g_hash_table_add(matches, s->id);
      if (*s->screen)
        g_hash_table_add(needed, s->screen);
      if (shape_is_frame(s))
        g_hash_table_add(needed, s->id);
    }
  }
  for (guint i = 0; i < n->app->doc->shapes->len; i++) {
    Shape *s = n->app->doc->shapes->pdata[i];
    if (!shape_is_frame(s) || !g_hash_table_contains(needed, s->id))
      continue;
    GtkTreeIter *row = g_new(GtkTreeIter, 1);
    gtk_tree_store_append(n->store, row, NULL);
    gtk_tree_store_set(n->store, row, NAV_ID, s->id, NAV_TEXT,
                       *s->label ? s->label : "Screen", NAV_GROUP, FALSE, -1);
    g_hash_table_insert(frames, s->id, row);
  }
  guint count = 0;
  for (guint i = 0; i < n->app->doc->shapes->len; i++) {
    Shape *s = n->app->doc->shapes->pdata[i];
    if (shape_is_frame(s)) {
      count += g_hash_table_contains(matches, s->id);
      continue;
    }
    if (!g_hash_table_contains(matches, s->id) &&
        !g_hash_table_contains(matches, s->screen))
      continue;
    GtkTreeIter *screen_row = g_hash_table_lookup(frames, s->screen),
                *parent = screen_row, row;
    if (*s->parent) {
      parent = g_hash_table_lookup(groups, s->parent);
      if (!parent) {
        parent = g_new(GtkTreeIter, 1);
        gtk_tree_store_append(n->store, parent, screen_row);
        char *name = g_strdup_printf("Group · %s", s->parent);
        gtk_tree_store_set(n->store, parent, NAV_ID, s->parent, NAV_TEXT, name,
                           NAV_GROUP, TRUE, -1);
        g_free(name);
        g_hash_table_insert(groups, g_strdup(s->parent), parent);
      }
    }
    char *name =
        g_strdup_printf("%s · %s", *s->label ? s->label : s->type, s->id);
    /* One fixed-height renderer keeps geometry work bounded while scrolling. */
    for (char *p = name; *p; p++)
      if (*p == '\n' || *p == '\r')
        *p = ' ';
    gtk_tree_store_append(n->store, &row, parent);
    gtk_tree_store_set(n->store, &row, NAV_ID, s->id, NAV_TEXT, name, NAV_GROUP,
                       FALSE, -1);
    g_free(name);
    count++;
  }
  g_hash_table_unref(groups);
  g_hash_table_unref(frames);
  g_hash_table_unref(matches);
  g_hash_table_unref(needed);
  g_free(query);
  if (*gtk_entry_get_text(GTK_ENTRY(n->search)))
    gtk_tree_view_expand_all(GTK_TREE_VIEW(n->tree));
  char *count_text = g_strdup_printf("%u matching objects", count);
  gtk_label_set_text(GTK_LABEL(n->count), count_text);
  g_free(count_text);
  n->revision = n->app->doc->rev;
  n->generation = n->app->doc->generation;
  g_free(n->document);
  n->document = g_strdup(n->app->doc->id);
  n->syncing = FALSE;
  navigator_refresh(n->app);
  return G_SOURCE_REMOVE;
}
static void search_changed(GtkEditable *entry, gpointer data) {
  Navigator *n = data;
  if (n->timer)
    g_source_remove(n->timer);
  n->timer = g_timeout_add(150, rebuild, n);
}
void navigator_refresh(App *a) {
  Navigator *n = a->navigator;
  if (!n || n->syncing || !navigator_visible(a))
    return;
  if (g_strcmp0(n->document, a->doc->id) || n->revision != a->doc->rev ||
      n->generation != a->doc->generation) {
    if (!n->timer)
      n->timer = g_idle_add(rebuild, n);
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
  gtk_widget_hide(n->panel);
  if (n->timer) {
    g_source_remove(n->timer);
    n->timer = 0;
  }
  n->syncing = TRUE;
  gtk_tree_store_clear(n->store);
  g_clear_pointer(&n->document, g_free);
  g_clear_pointer(&n->selected, g_free);
  n->selected_valid = FALSE;
  n->syncing = FALSE;
}
void navigator_toggle(App *a, gboolean search) {
  if (a->playing)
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
      navigator_refresh(a);
      gtk_widget_grab_focus(n->search);
    }
  }
  app_refresh(a);
}
static void toggle(GtkButton *button, gpointer data) {
  navigator_toggle(data, FALSE);
}
static void zoom_selected(GtkButton *button, gpointer data) {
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
  n->panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_widget_set_name(n->panel, "object-navigator");
  gtk_style_context_add_class(gtk_widget_get_style_context(n->panel),
                              "toolbar");
  gtk_widget_set_size_request(n->panel, 280, -1);
  gtk_widget_set_halign(n->panel, GTK_ALIGN_START);
  gtk_widget_set_valign(n->panel, GTK_ALIGN_FILL);
  gtk_widget_set_margin_top(n->panel, 8);
  gtk_widget_set_margin_bottom(n->panel, 8);
  gtk_widget_set_margin_end(n->panel, 8);
  gtk_widget_set_margin_start(n->panel, 8);
  n->search = gtk_search_entry_new();
  gtk_widget_set_name(n->search, "object-search");
  gtk_entry_set_placeholder_text(GTK_ENTRY(n->search), "Search labels or IDs");
  gtk_box_pack_start(GTK_BOX(n->panel), n->search, FALSE, FALSE, 0);
  n->store = gtk_tree_store_new(NAV_COLUMNS, G_TYPE_STRING, G_TYPE_STRING,
                                G_TYPE_BOOLEAN);
  n->tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(n->store));
  gtk_widget_set_name(n->tree, "object-tree");
  gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(n->tree), FALSE);
  GtkCellRenderer *cell = gtk_cell_renderer_text_new();
  g_object_set(cell, "ellipsize", PANGO_ELLIPSIZE_END, "width-chars", 28, NULL);
  gtk_tree_view_insert_column_with_attributes(
      GTK_TREE_VIEW(n->tree), -1, "Objects", cell, "text", NAV_TEXT, NULL);
  GtkTreeViewColumn *column =
      gtk_tree_view_get_column(GTK_TREE_VIEW(n->tree), 0);
  gtk_tree_view_column_set_sizing(column, GTK_TREE_VIEW_COLUMN_FIXED);
  gtk_tree_view_set_fixed_height_mode(GTK_TREE_VIEW(n->tree), TRUE);
  GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER,
                                 GTK_POLICY_AUTOMATIC);
  gtk_container_add(GTK_CONTAINER(scroll), n->tree);
  gtk_box_pack_start(GTK_BOX(n->panel), scroll, TRUE, TRUE, 0);
  n->count = gtk_label_new("");
  gtk_box_pack_start(GTK_BOX(n->panel), n->count, FALSE, FALSE, 0);
  GtkWidget *zoom = gtk_button_new_with_label("Zoom to object");
  gtk_box_pack_start(GTK_BOX(n->panel), zoom, FALSE, FALSE, 0);
  g_signal_connect(zoom, "clicked", G_CALLBACK(zoom_selected), a);
  g_signal_connect(n->search, "changed", G_CALLBACK(search_changed), n);
  g_signal_connect(n->tree, "row-activated", G_CALLBACK(activated), n);
  g_signal_connect(gtk_tree_view_get_selection(GTK_TREE_VIEW(n->tree)),
                   "changed", G_CALLBACK(selected), n);
  gtk_box_pack_start(GTK_BOX(host), n->panel, FALSE, TRUE, 0);
  gtk_widget_show_all(n->panel);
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
  g_signal_handlers_disconnect_by_data(n->search, n);
  g_signal_handlers_disconnect_by_data(n->tree, n);
  g_signal_handlers_disconnect_by_data(
      gtk_tree_view_get_selection(GTK_TREE_VIEW(n->tree)), n);
  g_object_unref(n->store);
  g_free(n->document);
  g_free(n->selected);
  /* Signals disappear with the window immediately after this call. */
  g_free(n);
  a->navigator = NULL;
}
