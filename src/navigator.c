#include "ui_internal.h"
#include <math.h>
#include <string.h>

#define NAV_REBUILD_CHUNK 512

G_DECLARE_FINAL_TYPE(NavNode, nav_node, LD, NAV_NODE, GObject)

struct _NavNode {
  GObject parent_instance;
  char *id;
  char *parent_id;
  char *label;
  char *tooltip;
  gboolean is_group;
  GListStore *children;
};

G_DEFINE_FINAL_TYPE(NavNode, nav_node, G_TYPE_OBJECT)

static void nav_node_dispose(GObject *obj) {
  NavNode *self = (NavNode *)obj;
  g_clear_object(&self->children);
  G_OBJECT_CLASS(nav_node_parent_class)->dispose(obj);
}

static void nav_node_finalize(GObject *obj) {
  NavNode *self = (NavNode *)obj;
  g_free(self->id);
  g_free(self->parent_id);
  g_free(self->label);
  g_free(self->tooltip);
  G_OBJECT_CLASS(nav_node_parent_class)->finalize(obj);
}

static void nav_node_class_init(NavNodeClass *klass) {
  GObjectClass *oc = G_OBJECT_CLASS(klass);
  oc->dispose = nav_node_dispose;
  oc->finalize = nav_node_finalize;
}

static void nav_node_init(NavNode *self) { (void)self; }

static NavNode *nav_node_new(const char *id, const char *parent_id,
                             const char *label, const char *tooltip,
                             gboolean is_group) {
  NavNode *n = g_object_new(nav_node_get_type(), NULL);
  n->id = g_strdup(id ? id : "");
  n->parent_id = g_strdup(parent_id ? parent_id : "");
  n->label = g_strdup(label ? label : "");
  n->tooltip = g_strdup(tooltip ? tooltip : "");
  n->is_group = is_group;
  g_object_set_data(G_OBJECT(n), "ld-nav-id", n->id);
  g_object_set_data(G_OBJECT(n), "ld-nav-label", n->label);
  return n;
}

static void nav_node_append_child(NavNode *parent, NavNode *child) {
  if (!parent || !child)
    return;
  if (!parent->children)
    parent->children = g_list_store_new(nav_node_get_type());
  g_list_store_append(parent->children, child);
}

typedef struct {
  GListStore *root_store;
  GHashTable *nodes_by_id; /* char *id -> NavNode * (unowned) */
  GHashTable *group_nodes; /* char *key -> NavNode * (unowned) */
  GPtrArray *shapes;
  guint64 rev;
  guint64 generation;
  guint index;
  guint count;
  gboolean screens;
  char *query;
  GHashTable *matches;
  GHashTable *screen_keep;
} NavRebuild;

struct Navigator {
  App *app;
  GtkWidget *panel;
  GtkWidget *toggle_btn;
  GtkWidget *close_btn;
  GtkWidget *objects_btn;
  GtkWidget *screens_btn;
  GtkWidget *search;
  GtkWidget *count_label;
  GtkWidget *scroll;
  GtkWidget *list_view;
  GtkWidget *empty_box;
  GtkWidget *empty_label;
  GtkWidget *focus_btn;
  GtkWidget *start_btn;
  GtkWidget *add_btn;
  GtkWidget *add_popover;
  GListStore *root_store;
  GtkTreeListModel *tree_model;
  GtkSingleSelection *selection_model;
  GHashTable *nodes_by_id;
  gboolean syncing;
  gboolean screens_tab;
  guint last_count;
  char *last_focus;
  guint search_timer;
  guint rebuild_source;
  guint64 last_doc_gen;
  guint64 last_doc_rev;
  gboolean built;
  NavRebuild *rebuild;
};

static void nav_rebuild_free(NavRebuild *r) {
  if (!r)
    return;
  g_clear_object(&r->root_store);
  g_clear_pointer(&r->nodes_by_id, g_hash_table_unref);
  g_clear_pointer(&r->group_nodes, g_hash_table_unref);
  g_clear_pointer(&r->shapes, g_ptr_array_unref);
  g_clear_pointer(&r->matches, g_hash_table_unref);
  g_clear_pointer(&r->screen_keep, g_hash_table_unref);
  g_free(r->query);
  g_free(r);
}

static void nav_stop_rebuild(Navigator *n) {
  if (!n)
    return;
  if (n->rebuild_source) {
    g_source_remove(n->rebuild_source);
    n->rebuild_source = 0;
  }
  g_clear_pointer(&n->rebuild, nav_rebuild_free);
}

static GListModel *create_child_model(gpointer item, gpointer user_data) {
  (void)user_data;
  NavNode *node = (NavNode *)item;
  if (!node || !node->children ||
      g_list_model_get_n_items(G_LIST_MODEL(node->children)) == 0)
    return NULL;
  return G_LIST_MODEL(g_object_ref(node->children));
}

static void on_item_setup(GtkSignalListItemFactory *f, GtkListItem *item,
                          gpointer data) {
  (void)f;
  (void)data;
  GtkWidget *exp = gtk_tree_expander_new();
  GtkWidget *lbl = gtk_label_new(NULL);
  gtk_label_set_xalign(GTK_LABEL(lbl), 0);
  gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
  gtk_widget_set_hexpand(lbl, TRUE);
  gtk_tree_expander_set_child(GTK_TREE_EXPANDER(exp), lbl);
  gtk_list_item_set_child(item, exp);
}

static void on_item_bind(GtkSignalListItemFactory *f, GtkListItem *item,
                         gpointer data) {
  (void)f;
  (void)data;
  GtkTreeListRow *row = gtk_list_item_get_item(item);
  GtkWidget *exp = gtk_list_item_get_child(item);
  if (!row || !exp)
    return;
  GtkWidget *lbl = gtk_tree_expander_get_child(GTK_TREE_EXPANDER(exp));
  NavNode *node = (NavNode *)gtk_tree_list_row_get_item(row);
  gtk_tree_expander_set_list_row(GTK_TREE_EXPANDER(exp), row);
  if (node) {
    if (lbl)
      gtk_label_set_text(GTK_LABEL(lbl), node->label);
    gtk_widget_set_tooltip_text(
        exp, (node->tooltip && *node->tooltip) ? node->tooltip : NULL);
    g_object_unref(node);
  }
}

static void on_item_unbind(GtkSignalListItemFactory *f, GtkListItem *item,
                           gpointer data) {
  (void)f;
  (void)data;
  GtkWidget *exp = gtk_list_item_get_child(item);
  if (!exp)
    return;
  gtk_tree_expander_set_list_row(GTK_TREE_EXPANDER(exp), NULL);
  gtk_widget_set_tooltip_text(exp, NULL);
}

static const char *query_text(Navigator *n) {
  if (!n || !n->search)
    return "";
  return gtk_editable_get_text(GTK_EDITABLE(n->search));
}

static void sanitize_line(char *s) {
  if (!s)
    return;
  g_strdelimit(s, "\n\r\t", ' ');
  g_strstrip(s);
}

static char *frame_title(const Shape *s, gboolean screens_only) {
  const char *label = *s->label ? s->label : "Screen";
  const char *prefix = s->prototype_start ? "▶ " : "";
  int iw = (int)lround(s->w), ih = (int)lround(s->h);
  char *name = screens_only
                   ? g_strdup_printf("%s%s  (%d×%d)", prefix, label, iw, ih)
                   : g_strdup_printf("%s%s", prefix, label);
  sanitize_line(name);
  return name;
}

static char *shape_title(const Shape *s) {
  char *name = *s->label ? g_strdup(s->label)
                         : g_strdup_printf("%s · %s", s->type, s->id);
  sanitize_line(name);
  if (!*name) {
    g_free(name);
    return g_strdup_printf("%s · %s", s->type, s->id);
  }
  return name;
}

static gboolean match(const Shape *s, const char *q) {
  if (!q || !*q)
    return TRUE;
  char *nq = g_utf8_casefold(q, -1);
  const char *fields[] = {s->label, s->type, s->id, s->parent, s->action};
  gboolean found = FALSE;
  for (guint i = 0; i < G_N_ELEMENTS(fields) && !found; i++) {
    if (!*fields[i])
      continue;
    char *nf = g_utf8_casefold(fields[i], -1);
    found = strstr(nf, nq) != NULL;
    g_free(nf);
  }
  g_free(nq);
  return found;
}

static Shape *current_screen(App *a) {
  if (!a || !a->doc || !a->selection)
    return NULL;
  GHashTableIter it;
  gpointer id;
  g_hash_table_iter_init(&it, a->selection);
  while (g_hash_table_iter_next(&it, &id, NULL)) {
    Shape *s = doc_find(a->doc, id);
    if (s)
      return shape_is_frame(s) ? s : shape_screen(a->doc, s);
  }
  return NULL;
}

static guint screen_count(Doc *d) { return d ? d->frame_count : 0; }

static void zoom_to_shape(App *a, const Shape *s) {
  if (!a || !s || !a->area)
    return;
  double w = MAX(a->width, gtk_widget_get_width(a->area));
  double h = MAX(a->height, gtk_widget_get_height(a->area));
  double sw = MAX(1, s->w), sh = MAX(1, s->h);
  a->zoom = CLAMP(MIN((w - 120) / sw, (h - 120) / sh), 0.2, 2.5);
  a->pan_x = w / 2 - (s->x + s->w / 2) * a->zoom;
  a->pan_y = h / 2 - (s->y + s->h / 2) * a->zoom;
  app_navigation_refresh(a);
  if (a->area)
    gtk_widget_grab_focus(a->area);
}

static void update_count_label(Navigator *n) {
  if (!n || !n->count_label)
    return;
  const char *q = query_text(n);
  char *text;
  if (n->screens_tab)
    text = (q && *q) ? g_strdup_printf("%u matching screens", n->last_count)
           : n->last_count == 1 ? g_strdup("1 screen")
                                : g_strdup_printf("%u screens", n->last_count);
  else
    text = (q && *q) ? g_strdup_printf("%u matching objects", n->last_count)
           : n->last_count == 1 ? g_strdup("1 object")
                                : g_strdup_printf("%u objects", n->last_count);
  gtk_label_set_text(GTK_LABEL(n->count_label), text);
  g_free(text);
}

static void update_chrome(Navigator *n) {
  App *a = n->app;
  if (!a || !a->doc)
    return;
  char *tab = g_strdup_printf("Screens %u", screen_count(a->doc));
  gtk_button_set_label(GTK_BUTTON(n->screens_btn), tab);
  g_free(tab);

  n->syncing = TRUE;
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(n->objects_btn),
                               !n->screens_tab);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(n->screens_btn),
                               n->screens_tab);
  if (n->toggle_btn) {
    gboolean shown = ui_shell_objects_visible(a);
    if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(n->toggle_btn)) != shown)
      gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(n->toggle_btn), shown);
  }
  n->syncing = FALSE;

  gboolean has_sel = a->selection && g_hash_table_size(a->selection) > 0;
  gtk_widget_set_sensitive(n->focus_btn, !a->playing && has_sel);
  Shape *screen = current_screen(a);
  gtk_widget_set_visible(n->start_btn, n->screens_tab);
  gtk_widget_set_sensitive(n->start_btn,
                           !a->playing && screen && !screen->prototype_start);
  gtk_widget_set_visible(n->add_btn, n->screens_tab);
  gtk_widget_set_sensitive(n->add_btn, !a->playing);
  update_count_label(n);

  guint root_count =
      n->root_store ? g_list_model_get_n_items(G_LIST_MODEL(n->root_store)) : 0;
  gboolean empty = n->built && !n->rebuild && root_count == 0;
  gtk_widget_set_visible(n->empty_box, empty);
  gtk_widget_set_visible(n->scroll, !empty);
  if (empty) {
    const char *q = query_text(n);
    gtk_label_set_text(GTK_LABEL(n->empty_label),
                       (q && *q)        ? "No matching objects or screens"
                       : n->screens_tab ? "No screens yet. Add one above."
                                        : "This drawing has no objects yet.");
  }
}

static void select_current(Navigator *n);

static void on_selection_changed(GtkSingleSelection *sel, GParamSpec *pspec,
                                 gpointer data) {
  (void)pspec;
  Navigator *n = data;
  if (!n || n->syncing || !n->app || !n->app->doc)
    return;
  App *a = n->app;
  if (a->dragging || a->playing)
    return;
  GtkTreeListRow *row = gtk_single_selection_get_selected_item(sel);
  if (!row)
    return;
  NavNode *node = (NavNode *)gtk_tree_list_row_get_item(row);
  if (!node)
    return;
  if (!node->id || !*node->id) {
    g_object_unref(node);
    return;
  }
  g_free(n->last_focus);
  n->last_focus = g_strdup(node->id);
  g_hash_table_remove_all(a->selection);
  if (node->is_group && node->children) {
    guint k = g_list_model_get_n_items(G_LIST_MODEL(node->children));
    for (guint i = 0; i < k; i++) {
      NavNode *ch = g_list_model_get_item(G_LIST_MODEL(node->children), i);
      if (ch) {
        if (*ch->id && doc_find(a->doc, ch->id))
          g_hash_table_add(a->selection, g_strdup(ch->id));
        g_object_unref(ch);
      }
    }
  } else if (doc_find(a->doc, node->id)) {
    g_hash_table_add(a->selection, g_strdup(node->id));
  }
  g_object_unref(node);
  if (a->area)
    gtk_widget_grab_focus(a->area);
  app_refresh(a);
  update_chrome(n);
}

static void on_list_activated(GtkListView *lv, guint pos, gpointer data) {
  (void)lv;
  Navigator *n = data;
  if (!n || !n->app || !n->app->doc || !n->selection_model)
    return;
  App *a = n->app;
  if (a->playing)
    return;
  GtkTreeListRow *row =
      g_list_model_get_item(G_LIST_MODEL(n->selection_model), pos);
  if (!row)
    return;
  NavNode *node = (NavNode *)gtk_tree_list_row_get_item(row);
  if (node) {
    if (*node->id) {
      Shape *s = doc_find(a->doc, node->id);
      if (s)
        zoom_to_shape(a, s);
    }
    g_object_unref(node);
  }
  g_object_unref(row);
}

static void nav_attach_model(Navigator *n, GListStore *root,
                             GHashTable *nodes_by_id) {
  g_clear_object(&n->selection_model);
  g_clear_object(&n->tree_model);
  g_clear_object(&n->root_store);
  g_clear_pointer(&n->nodes_by_id, g_hash_table_unref);

  n->root_store = g_object_ref(root);
  n->nodes_by_id = g_hash_table_ref(nodes_by_id);
  n->tree_model = gtk_tree_list_model_new(
      G_LIST_MODEL(g_object_ref(n->root_store)), FALSE, FALSE,
      create_child_model, NULL, NULL);
  n->selection_model =
      gtk_single_selection_new(G_LIST_MODEL(g_object_ref(n->tree_model)));
  gtk_single_selection_set_autoselect(n->selection_model, FALSE);
  gtk_single_selection_set_can_unselect(n->selection_model, TRUE);
  g_signal_connect(n->selection_model, "notify::selected-item",
                   G_CALLBACK(on_selection_changed), n);
  gtk_list_view_set_model(GTK_LIST_VIEW(n->list_view),
                          GTK_SELECTION_MODEL(n->selection_model));
  n->built = TRUE;
}

static const char *target_selection_id(Navigator *n) {
  App *a = n->app;
  if (!a || !a->selection || !g_hash_table_size(a->selection))
    return NULL;
  if (n->last_focus && g_hash_table_contains(a->selection, n->last_focus))
    return n->last_focus;
  GHashTableIter it;
  gpointer id;
  g_hash_table_iter_init(&it, a->selection);
  return g_hash_table_iter_next(&it, &id, NULL) ? id : NULL;
}

static gboolean expand_and_select_id(Navigator *n, const char *id,
                                     gboolean scroll) {
  if (!n || !n->tree_model || !n->selection_model || !n->nodes_by_id || !id ||
      !*id)
    return FALSE;
  NavNode *target = g_hash_table_lookup(n->nodes_by_id, id);
  if (!target)
    return FALSE;

  GPtrArray *chain = g_ptr_array_new();
  for (NavNode *cur = target; cur;) {
    g_ptr_array_add(chain, cur);
    cur = (*cur->parent_id)
              ? g_hash_table_lookup(n->nodes_by_id, cur->parent_id)
              : NULL;
  }

  for (int i = (int)chain->len - 1; i >= 1; i--) {
    NavNode *anc = g_ptr_array_index(chain, i);
    guint total = g_list_model_get_n_items(G_LIST_MODEL(n->tree_model));
    for (guint pos = 0; pos < total; pos++) {
      GtkTreeListRow *row = gtk_tree_list_model_get_row(n->tree_model, pos);
      if (!row)
        continue;
      NavNode *row_node = (NavNode *)gtk_tree_list_row_get_item(row);
      if (row_node == anc && !gtk_tree_list_row_get_expanded(row))
        gtk_tree_list_row_set_expanded(row, TRUE);
      if (row_node)
        g_object_unref(row_node);
      g_object_unref(row);
      if (row_node == anc)
        break;
    }
  }
  g_ptr_array_free(chain, TRUE);

  guint total = g_list_model_get_n_items(G_LIST_MODEL(n->selection_model));
  for (guint pos = 0; pos < total; pos++) {
    GtkTreeListRow *row = gtk_tree_list_model_get_row(n->tree_model, pos);
    if (!row)
      continue;
    NavNode *row_node = (NavNode *)gtk_tree_list_row_get_item(row);
    gboolean match_id = row_node && !strcmp(row_node->id, id);
    if (row_node)
      g_object_unref(row_node);
    g_object_unref(row);
    if (match_id) {
      n->syncing = TRUE;
      gtk_single_selection_set_selected(n->selection_model, pos);
      n->syncing = FALSE;
      if (scroll && n->list_view)
        gtk_list_view_scroll_to(GTK_LIST_VIEW(n->list_view), pos,
                                GTK_LIST_SCROLL_NONE, NULL);
      return TRUE;
    }
  }
  return FALSE;
}

static void select_current(Navigator *n) {
  if (!n || !n->selection_model)
    return;
  const char *target = target_selection_id(n);
  if (!target || !expand_and_select_id(n, target, FALSE)) {
    n->syncing = TRUE;
    gtk_single_selection_set_selected(n->selection_model,
                                      GTK_INVALID_LIST_POSITION);
    n->syncing = FALSE;
  }
}

static gboolean nav_rebuild_step(gpointer data) {
  App *a = data;
  Navigator *n = a ? a->navigator : NULL;
  if (!n || !n->rebuild)
    return G_SOURCE_REMOVE;
  NavRebuild *r = n->rebuild;
  if (!a->doc || !navigator_visible(a) || a->doc->rev != r->rev ||
      a->doc->generation != r->generation || n->screens_tab != r->screens ||
      g_strcmp0(query_text(n), r->query) != 0) {
    n->rebuild_source = 0;
    nav_stop_rebuild(n);
    if (a->doc && navigator_visible(a))
      navigator_refresh(a);
    else
      update_chrome(n);
    return G_SOURCE_REMOVE;
  }

  guint processed = 0;
  gboolean has_query = *r->query != '\0';
  while (r->index < r->shapes->len && processed < NAV_REBUILD_CHUNK) {
    Shape *s = g_ptr_array_index(r->shapes, r->index++);
    processed++;
    if (r->screens) {
      if (!shape_is_frame(s) || !match(s, r->query))
        continue;
      int iw = (int)lround(s->w), ih = (int)lround(s->h);
      char *label = frame_title(s, TRUE);
      char *tip = g_strdup_printf(
          "%s · %d×%d · %s",
          s->prototype_start ? "Starting screen" : "Screen", iw, ih, s->id);
      NavNode *node = nav_node_new(s->id, "", label, tip, FALSE);
      g_list_store_append(r->root_store, node);
      g_hash_table_insert(r->nodes_by_id, node->id, node);
      g_object_unref(node);
      g_free(label);
      g_free(tip);
      r->count++;
      continue;
    }

    if (shape_is_frame(s)) {
      if (has_query && !g_hash_table_contains(r->screen_keep, s->id))
        continue;
      if (g_hash_table_contains(r->nodes_by_id, s->id))
        continue;
      int iw = (int)lround(s->w), ih = (int)lround(s->h);
      char *label = frame_title(s, FALSE);
      char *tip = g_strdup_printf(
          "%s · %d×%d · %s",
          s->prototype_start ? "Starting screen" : "Screen", iw, ih, s->id);
      NavNode *node = nav_node_new(s->id, "", label, tip, FALSE);
      g_list_store_append(r->root_store, node);
      g_hash_table_insert(r->nodes_by_id, node->id, node);
      g_object_unref(node);
      g_free(label);
      g_free(tip);
      if (!has_query || g_hash_table_contains(r->matches, s->id))
        r->count++;
      continue;
    }

    if (has_query && !g_hash_table_contains(r->matches, s->id) &&
        !g_hash_table_contains(r->matches, s->screen))
      continue;

    const char *parent_id = "";
    NavNode *parent_node = NULL;
    if (*s->screen) {
      parent_node = g_hash_table_lookup(r->nodes_by_id, s->screen);
      if (parent_node)
        parent_id = parent_node->id;
    }
    if (*s->parent) {
      char *key =
          g_strdup_printf("%s\x1f%s", *s->screen ? s->screen : "", s->parent);
      NavNode *gnode = g_hash_table_lookup(r->group_nodes, key);
      if (!gnode) {
        char *gname = g_strdup_printf("Group · %s", s->parent);
        char *gid = g_strdup_printf("group:%s", key);
        gnode = nav_node_new(gid, parent_id, gname, gname, TRUE);
        if (parent_node)
          nav_node_append_child(parent_node, gnode);
        else
          g_list_store_append(r->root_store, gnode);
        g_hash_table_insert(r->group_nodes, key, gnode);
        g_hash_table_insert(r->nodes_by_id, gnode->id, gnode);
        g_object_unref(gnode);
        g_free(gid);
        g_free(gname);
      } else {
        g_free(key);
      }
      parent_node = gnode;
      parent_id = gnode->id;
    }

    char *label = shape_title(s);
    char *tip = *s->screen
                    ? g_strdup_printf("%s · %s · %s · %s",
                                      *s->label ? s->label : s->type, s->type,
                                      s->id, s->screen)
                    : g_strdup_printf("%s · %s · %s",
                                      *s->label ? s->label : s->type, s->type,
                                      s->id);
    NavNode *leaf = nav_node_new(s->id, parent_id, label, tip, FALSE);
    if (parent_node)
      nav_node_append_child(parent_node, leaf);
    else
      g_list_store_append(r->root_store, leaf);
    g_hash_table_insert(r->nodes_by_id, leaf->id, leaf);
    g_object_unref(leaf);
    g_free(label);
    g_free(tip);
    r->count++;
  }

  if (r->index < r->shapes->len)
    return G_SOURCE_CONTINUE;

  n->last_doc_gen = r->generation;
  n->last_doc_rev = r->rev;
  n->last_count = r->count;
  nav_attach_model(n, r->root_store, r->nodes_by_id);
  n->rebuild_source = 0;
  g_clear_pointer(&n->rebuild, nav_rebuild_free);
  select_current(n);
  update_chrome(n);
  return G_SOURCE_REMOVE;
}

static void nav_start_rebuild(Navigator *n) {
  App *a = n->app;
  if (!a || !a->doc)
    return;
  nav_stop_rebuild(n);

  NavRebuild *r = g_new0(NavRebuild, 1);
  r->root_store = g_list_store_new(nav_node_get_type());
  r->nodes_by_id = g_hash_table_new(g_str_hash, g_str_equal);
  r->group_nodes = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  r->shapes = g_ptr_array_new();
  r->rev = a->doc->rev;
  r->generation = a->doc->generation;
  r->screens = n->screens_tab;
  r->query = g_strdup(query_text(n));
  r->matches = g_hash_table_new(g_str_hash, g_str_equal);
  r->screen_keep = g_hash_table_new(g_str_hash, g_str_equal);

  if (r->screens) {
    if (a->doc->frames) {
      for (guint i = 0; i < a->doc->frames->len; i++)
        g_ptr_array_add(r->shapes, g_ptr_array_index(a->doc->frames, i));
    }
  } else {
    if (a->doc->frames) {
      for (guint i = 0; i < a->doc->frames->len; i++)
        g_ptr_array_add(r->shapes, g_ptr_array_index(a->doc->frames, i));
    }
    for (guint i = 0; i < a->doc->shapes->len; i++) {
      Shape *s = g_ptr_array_index(a->doc->shapes, i);
      if (shape_is_frame(s))
        continue;
      if (*r->query && match(s, r->query)) {
        g_hash_table_add(r->matches, s->id);
        if (*s->screen)
          g_hash_table_add(r->screen_keep, s->screen);
      }
      g_ptr_array_add(r->shapes, s);
    }
    if (*r->query && a->doc->frames) {
      for (guint i = 0; i < a->doc->frames->len; i++) {
        Shape *f = g_ptr_array_index(a->doc->frames, i);
        if (match(f, r->query)) {
          g_hash_table_add(r->matches, f->id);
          g_hash_table_add(r->screen_keep, f->id);
        }
      }
    }
  }

  n->rebuild = r;
  if (r->shapes->len <= NAV_REBUILD_CHUNK) {
    nav_rebuild_step(a);
    return;
  }
  n->rebuild_source = g_idle_add(nav_rebuild_step, a);
}

static void tab_clicked(GtkToggleButton *b, gpointer data) {
  Navigator *n = data;
  if (!n || n->syncing)
    return;
  gboolean want_screens = GTK_WIDGET(b) == n->screens_btn;
  if (!gtk_toggle_button_get_active(b)) {
    if (n->screens_tab == want_screens) {
      n->syncing = TRUE;
      gtk_toggle_button_set_active(b, TRUE);
      n->syncing = FALSE;
    }
    return;
  }
  n->screens_tab = want_screens;
  nav_start_rebuild(n);
  update_chrome(n);
}

static gboolean search_debounced(gpointer data) {
  App *a = data;
  Navigator *n = a ? a->navigator : NULL;
  if (!n)
    return G_SOURCE_REMOVE;
  n->search_timer = 0;
  if (navigator_visible(a))
    nav_start_rebuild(n);
  else
    update_chrome(n);
  return G_SOURCE_REMOVE;
}

static void search_changed(GtkEditable *e, gpointer data) {
  (void)e;
  Navigator *n = data;
  if (!n || n->syncing)
    return;
  if (n->search_timer)
    g_source_remove(n->search_timer);
  n->search_timer = g_timeout_add(150, search_debounced, n->app);
}

static void search_stopped(GtkSearchEntry *e, gpointer data) {
  Navigator *n = data;
  if (!n || !n->app)
    return;
  const char *txt = gtk_editable_get_text(GTK_EDITABLE(e));
  if (txt && *txt) {
    gtk_editable_set_text(GTK_EDITABLE(e), "");
    return;
  }
  ui_shell_set_objects(n->app, FALSE, TRUE, FALSE);
}

static void focus_clicked(GtkButton *b, gpointer data) {
  (void)b;
  Navigator *n = data;
  App *a = n->app;
  if (!a || !a->doc || a->playing)
    return;
  const char *id = target_selection_id(n);
  Shape *s = id ? doc_find(a->doc, id) : NULL;
  if (s)
    zoom_to_shape(a, s);
}

static void start_clicked(GtkButton *b, gpointer data) {
  (void)b;
  Navigator *n = data;
  if (n && n->app)
    prototype_set_start(n->app);
}

static void on_header_toggle_clicked(GtkToggleButton *b, gpointer data) {
  App *a = data;
  Navigator *n = a ? a->navigator : NULL;
  if (!n || n->syncing || a->playing)
    return;
  gboolean want = gtk_toggle_button_get_active(b);
  if (want == ui_shell_objects_visible(a))
    return;
  ui_shell_set_objects(a, want, TRUE, FALSE);
}

static void nav_set_acc_name(GtkWidget *w, const char *name) {
  if (!w || !name)
    return;
  g_object_set_data_full(G_OBJECT(w), "ld-acc-name", g_strdup(name), g_free);
  gtk_accessible_update_property(GTK_ACCESSIBLE(w),
                                 GTK_ACCESSIBLE_PROPERTY_LABEL, name, -1);
}

static void on_close_clicked(GtkButton *b, gpointer data) {
  (void)b;
  Navigator *n = data;
  if (n && n->app)
    ui_shell_set_objects(n->app, FALSE, TRUE, FALSE);
}

void navigator_create(App *a, GtkWidget *host) {
  Navigator *n = g_new0(Navigator, 1);
  n->app = a;
  a->navigator = n;

  n->toggle_btn = gtk_toggle_button_new_with_label("Objects");
  gtk_widget_set_tooltip_text(n->toggle_btn, "Objects & Screens (F2)");
  nav_set_acc_name(n->toggle_btn, "Objects");
  g_signal_connect(n->toggle_btn, "toggled",
                   G_CALLBACK(on_header_toggle_clicked), a);
  if (a->title_label)
    gtk_header_bar_pack_start(GTK_HEADER_BAR(a->title_label), n->toggle_btn);
  ui_shell_register_module_button(a, "objects", n->toggle_btn);

  n->panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  gtk_widget_set_name(n->panel, "object-navigator");
  gtk_widget_set_hexpand(n->panel, FALSE);
  gtk_widget_set_size_request(n->panel, 250, -1);
  gtk_widget_set_margin_start(n->panel, 8);
  gtk_widget_set_margin_end(n->panel, 8);
  gtk_widget_set_margin_top(n->panel, 8);
  gtk_widget_set_margin_bottom(n->panel, 8);

  GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  GtkWidget *title = gtk_label_new("Objects");
  gtk_label_set_xalign(GTK_LABEL(title), 0);
  gtk_widget_set_hexpand(title, TRUE);
  gtk_widget_add_css_class(title, "quiet-drawer-title");
  n->close_btn = gtk_button_new_with_label("×");
  gtk_widget_set_tooltip_text(n->close_btn, "Close Objects (F2)");
  nav_set_acc_name(n->close_btn, "Close Objects");
  gtk_widget_add_css_class(n->close_btn, "quiet-close");
  g_signal_connect(n->close_btn, "clicked", G_CALLBACK(on_close_clicked), n);
  gtk_box_append(GTK_BOX(head), title);
  gtk_box_append(GTK_BOX(head), n->close_btn);
  gtk_box_append(GTK_BOX(n->panel), head);

  GtkWidget *tabs = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  gtk_box_set_homogeneous(GTK_BOX(tabs), TRUE);
  n->objects_btn = gtk_toggle_button_new_with_label("Objects");
  nav_set_acc_name(n->objects_btn, "Objects tab");
  n->screens_btn = gtk_toggle_button_new_with_label("Screens 0");
  nav_set_acc_name(n->screens_btn, "Screens tab");
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(n->objects_btn), TRUE);
  g_signal_connect(n->objects_btn, "toggled", G_CALLBACK(tab_clicked), n);
  g_signal_connect(n->screens_btn, "toggled", G_CALLBACK(tab_clicked), n);
  gtk_box_append(GTK_BOX(tabs), n->objects_btn);
  gtk_box_append(GTK_BOX(tabs), n->screens_btn);
  gtk_box_append(GTK_BOX(n->panel), tabs);

  n->search = gtk_search_entry_new();
  gtk_widget_set_name(n->search, "object-search");
  gtk_editable_set_width_chars(GTK_EDITABLE(n->search), 8);
  gtk_widget_set_tooltip_text(n->search, "Filter objects and screens");
  g_signal_connect(n->search, "changed", G_CALLBACK(search_changed), n);
  g_signal_connect(n->search, "stop-search", G_CALLBACK(search_stopped), n);
  gtk_box_append(GTK_BOX(n->panel), n->search);

  n->count_label = gtk_label_new("0 objects");
  gtk_label_set_xalign(GTK_LABEL(n->count_label), 0);
  gtk_widget_add_css_class(n->count_label, "muted");
  gtk_box_append(GTK_BOX(n->panel), n->count_label);

  GtkWidget *tools = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  n->focus_btn = gtk_button_new_with_label("Focus");
  gtk_widget_set_tooltip_text(n->focus_btn, "Center canvas on selection");
  nav_set_acc_name(n->focus_btn, "Focus selected");
  g_signal_connect(n->focus_btn, "clicked", G_CALLBACK(focus_clicked), n);
  n->start_btn = gtk_button_new_with_label("Make starting screen");
  gtk_widget_set_tooltip_text(n->start_btn, "Make selected screen start");
  nav_set_acc_name(n->start_btn, "Make starting screen");
  g_signal_connect(n->start_btn, "clicked", G_CALLBACK(start_clicked), n);
  n->add_btn = gtk_menu_button_new();
  gtk_menu_button_set_label(GTK_MENU_BUTTON(n->add_btn), "+ Add screen");
  nav_set_acc_name(n->add_btn, "Add screen");
  n->add_popover = gtk_popover_new();
  gtk_popover_set_child(GTK_POPOVER(n->add_popover),
                        frame_ui_build_menu_box(a, n->add_popover));
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(n->add_btn), n->add_popover);
  gtk_box_append(GTK_BOX(tools), n->focus_btn);
  gtk_box_append(GTK_BOX(tools), n->start_btn);
  gtk_box_append(GTK_BOX(tools), n->add_btn);
  gtk_box_append(GTK_BOX(n->panel), tools);

  n->scroll = gtk_scrolled_window_new();
  gtk_widget_set_vexpand(n->scroll, TRUE);
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(n->scroll),
                                 GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
  gtk_scrolled_window_set_propagate_natural_width(
      GTK_SCROLLED_WINDOW(n->scroll), FALSE);

  GtkListItemFactory *factory = gtk_signal_list_item_factory_new();
  g_signal_connect(factory, "setup", G_CALLBACK(on_item_setup), NULL);
  g_signal_connect(factory, "bind", G_CALLBACK(on_item_bind), NULL);
  g_signal_connect(factory, "unbind", G_CALLBACK(on_item_unbind), NULL);
  n->list_view = gtk_list_view_new(NULL, factory);
  gtk_widget_set_name(n->list_view, "object-tree");
  gtk_list_view_set_single_click_activate(GTK_LIST_VIEW(n->list_view), FALSE);
  g_signal_connect(n->list_view, "activate", G_CALLBACK(on_list_activated), n);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(n->scroll), n->list_view);
  gtk_box_append(GTK_BOX(n->panel), n->scroll);

  n->empty_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  gtk_widget_set_valign(n->empty_box, GTK_ALIGN_CENTER);
  gtk_widget_set_vexpand(n->empty_box, TRUE);
  n->empty_label = gtk_label_new("This drawing has no objects yet.");
  gtk_label_set_wrap(GTK_LABEL(n->empty_label), TRUE);
  gtk_widget_add_css_class(n->empty_label, "muted");
  gtk_box_append(GTK_BOX(n->empty_box), n->empty_label);
  gtk_box_append(GTK_BOX(n->panel), n->empty_box);

  if (host)
    gtk_box_append(GTK_BOX(host), n->panel);
  ui_shell_register_navigator_panel(a, n->panel);
  update_chrome(n);
}

void navigator_toggle(App *a, gboolean search) {
  if (!a || !a->navigator || a->playing)
    return;
  if (search)
    ui_shell_set_objects(a, TRUE, TRUE, FALSE);
  else
    ui_shell_toggle_objects(a, TRUE, FALSE);
  if (search && a->navigator->search && ui_shell_objects_visible(a))
    gtk_widget_grab_focus(a->navigator->search);
}

void navigator_refresh(App *a) {
  if (!a || !a->navigator || !a->doc)
    return;
  Navigator *n = a->navigator;
  if (!navigator_visible(a)) {
    nav_stop_rebuild(n);
    update_chrome(n);
    return;
  }
  if (!n->built || n->last_doc_gen != a->doc->generation ||
      n->last_doc_rev != a->doc->rev) {
    nav_start_rebuild(n);
  } else {
    select_current(n);
  }
  update_chrome(n);
}

void navigator_free(App *a) {
  if (!a || !a->navigator)
    return;
  Navigator *n = a->navigator;
  navigator_close_cleanup(a);
  if (n->search_timer)
    g_source_remove(n->search_timer);
  g_free(n->last_focus);
  g_free(n);
  a->navigator = NULL;
}

gboolean navigator_visible(App *a) {
  return a && ui_shell_objects_visible(a);
}

void navigator_focus(App *a, const char *id) {
  if (!a || !a->navigator || !id || !*id)
    return;
  Navigator *n = a->navigator;
  g_free(n->last_focus);
  n->last_focus = g_strdup(id);
  if (!navigator_visible(a))
    ui_shell_set_objects(a, TRUE, TRUE, FALSE);
  if ((!n->built || !n->root_store) && !n->rebuild)
    nav_start_rebuild(n);
  expand_and_select_id(n, id, TRUE);
  update_chrome(n);
}

void navigator_close_cleanup(App *a) {
  if (!a || !a->navigator)
    return;
  Navigator *n = a->navigator;
  nav_stop_rebuild(n);
  if (n->search_timer) {
    g_source_remove(n->search_timer);
    n->search_timer = 0;
  }
  if (n->search) {
    n->syncing = TRUE;
    gtk_editable_set_text(GTK_EDITABLE(n->search), "");
    n->syncing = FALSE;
  }
  if (n->list_view)
    gtk_list_view_set_model(GTK_LIST_VIEW(n->list_view), NULL);
  g_clear_object(&n->selection_model);
  g_clear_object(&n->tree_model);
  g_clear_object(&n->root_store);
  g_clear_pointer(&n->nodes_by_id, g_hash_table_unref);
  n->built = FALSE;
  n->last_doc_gen = 0;
  n->last_doc_rev = 0;
  n->last_count = 0;
}

gboolean navigator_has_pending_update(App *a) {
  return a && a->navigator &&
         (a->navigator->rebuild != NULL || a->navigator->rebuild_source != 0 ||
          a->navigator->search_timer != 0);
}

gboolean navigator_is_screens_tab(App *a) {
  return a && a->navigator && a->navigator->screens_tab;
}
