/* Exercise the actual native widgets and event handlers in an isolated
 * document. */
#include "../src/ld.h"
static gint hold_save, save_started;
static gboolean delayed_snapshot(const char *path, DocSnapshot *data,
                                 GError **error);
#define doc_write_segments delayed_snapshot
#include "../src/ui.c"
#undef doc_write_segments
#include "../src/bridge.c"
static gboolean delayed_snapshot(const char *path, DocSnapshot *data,
                                 GError **error) {
  g_atomic_int_set(&save_started, 1);
  while (g_atomic_int_get(&hold_save))
    g_usleep(1000);
  return doc_write_segments(path, data, error);
}
static void pump_gtk(void) {
  while (g_main_context_iteration(NULL, FALSE)) {
  }
}

static GtkWidget *find_type(GtkWidget *w, GType type);
static GtkWidget *find_accessible(GtkWidget *w, const char *name);
static GtkWidget *find_named_widget(GtkWidget *root, const char *name);
static GtkWidget *find_button_by_label(GtkWidget *root, const char *text);

static gboolean press_key(App *a, guint keyval, guint state) {
  UiKeyEvent ev = {.keyval = keyval, .state = state, .is_release = FALSE};
  return ui_input_key_press(a, &ev);
}

static gboolean release_key(App *a, guint keyval, guint state) {
  UiKeyEvent ev = {.keyval = keyval, .state = state, .is_release = TRUE};
  return ui_input_key_release(a, &ev);
}

static void click_button(GtkWidget *w) {
  g_assert_nonnull(w);
  if (GTK_IS_CHECK_BUTTON(w))
    gtk_check_button_set_active(
        GTK_CHECK_BUTTON(w),
        !gtk_check_button_get_active(GTK_CHECK_BUTTON(w)));
  else if (GTK_IS_TOGGLE_BUTTON(w))
    gtk_toggle_button_set_active(
        GTK_TOGGLE_BUTTON(w),
        !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(w)));
  else
    g_signal_emit_by_name(w, "clicked");
}

static void menu_set_open(GtkWidget *btn, gboolean open) {
  g_assert_nonnull(btn);
  if (open)
    gtk_menu_button_popup(GTK_MENU_BUTTON(btn));
  else
    gtk_menu_button_popdown(GTK_MENU_BUTTON(btn));
}

static void wait_until_unlocked(App *a) {
  gint64 deadline = g_get_monotonic_time() + 5000000;
  while (g_hash_table_size(a->locked) > 0 &&
         g_get_monotonic_time() < deadline) {
    if (!g_main_context_iteration(NULL, FALSE))
      g_usleep(1000);
  }
  pump_gtk();
  g_assert_cmpuint(g_hash_table_size(a->locked), ==, 0);
}

static void wait_until_flag(const gboolean *flag) {
  gint64 deadline = g_get_monotonic_time() + 5000000;
  while (!*flag && g_get_monotonic_time() < deadline) {
    if (!g_main_context_iteration(NULL, FALSE))
      g_usleep(1000);
  }
  pump_gtk();
  g_assert_true(*flag);
}

static void wait_until_transient_closed(App *a, const char *name_or_title) {
  gint64 deadline = g_get_monotonic_time() + 5000000;
  while (g_get_monotonic_time() < deadline) {
    gboolean found = FALSE;
    GList *windows = gtk_window_list_toplevels();
    for (GList *l = windows; l; l = l->next) {
      GtkWidget *w = l->data;
      if (!GTK_IS_WINDOW(w) || w == a->window || !gtk_widget_get_visible(w))
        continue;
      if (!name_or_title ||
          !g_strcmp0(gtk_widget_get_name(w), name_or_title) ||
          !g_strcmp0(gtk_window_get_title(GTK_WINDOW(w)), name_or_title)) {
        found = TRUE;
        break;
      }
    }
    g_list_free(windows);
    if (!found)
      break;
    if (!g_main_context_iteration(NULL, FALSE))
      g_usleep(1000);
  }
  pump_gtk();
}

static gboolean widget_pos_in(GtkWidget *src, GtkWidget *dst, double *out_x,
                              double *out_y) {
  graphene_point_t src_pt = GRAPHENE_POINT_INIT(0, 0), dst_pt = {0};
  if (!gtk_widget_compute_point(src, dst, &src_pt, &dst_pt))
    return FALSE;
  if (out_x)
    *out_x = dst_pt.x;
  if (out_y)
    *out_y = dst_pt.y;
  return TRUE;
}

static const char *dropdown_get_id_test(GtkWidget *dd) {
  if (!dd)
    return "";
  char **ids = g_object_get_data(G_OBJECT(dd), "ld-ids");
  guint sel = gtk_drop_down_get_selected(GTK_DROP_DOWN(dd));
  if (!ids)
    return "";
  guint len = g_strv_length(ids);
  return sel < len ? ids[sel] : "";
}

static void snapshot_widget_png(GtkWidget *w, const char *path) {
  int width = gtk_widget_get_width(w);
  int height = gtk_widget_get_height(w);
  g_assert_cmpint(width, >, 0);
  g_assert_cmpint(height, >, 0);
  GdkPaintable *paintable = gtk_widget_paintable_new(w);
  GtkSnapshot *snap = gtk_snapshot_new();
  gdk_paintable_snapshot(paintable, snap, width, height);
  GskRenderNode *node = gtk_snapshot_free_to_node(snap);
  GskRenderer *renderer = gsk_cairo_renderer_new();
  g_assert_true(gsk_renderer_realize(renderer, NULL, NULL));
  graphene_rect_t bounds = GRAPHENE_RECT_INIT(0, 0, (float)width, (float)height);
  GdkTexture *tex = gsk_renderer_render_texture(renderer, node, &bounds);
  g_assert_nonnull(tex);
  g_assert_true(gdk_texture_save_to_png(tex, path));
  g_object_unref(tex);
  gsk_renderer_unrealize(renderer);
  g_object_unref(renderer);
  if (node)
    gsk_render_node_unref(node);
  g_object_unref(paintable);
}

typedef struct {
  gboolean done;
  char *text;
  GBytes *bytes;
  GInputStream *stream;
  GByteArray *arr;
} ClipboardWait;

static void on_cb_read_text(GObject *src, GAsyncResult *res, gpointer data) {
  ClipboardWait *cw = data;
  cw->text = gdk_clipboard_read_text_finish(GDK_CLIPBOARD(src), res, NULL);
  cw->done = TRUE;
}

static void on_cb_read_chunk(GObject *src, GAsyncResult *res, gpointer data) {
  ClipboardWait *cw = data;
  GBytes *chunk =
      g_input_stream_read_bytes_finish(G_INPUT_STREAM(src), res, NULL);
  if (chunk && g_bytes_get_size(chunk) > 0) {
    g_byte_array_append(cw->arr, g_bytes_get_data(chunk, NULL),
                        (guint)g_bytes_get_size(chunk));
    g_bytes_unref(chunk);
    g_input_stream_read_bytes_async(cw->stream, 65536, G_PRIORITY_DEFAULT, NULL,
                                    on_cb_read_chunk, cw);
    return;
  }
  if (chunk)
    g_bytes_unref(chunk);
  g_clear_object(&cw->stream);
  cw->bytes = g_byte_array_free_to_bytes(cw->arr);
  cw->arr = NULL;
  cw->done = TRUE;
}

static void on_cb_read_stream(GObject *src, GAsyncResult *res, gpointer data) {
  ClipboardWait *cw = data;
  cw->stream = gdk_clipboard_read_finish(GDK_CLIPBOARD(src), res, NULL, NULL);
  if (cw->stream) {
    cw->arr = g_byte_array_new();
    g_input_stream_read_bytes_async(cw->stream, 65536, G_PRIORITY_DEFAULT, NULL,
                                    on_cb_read_chunk, cw);
    return;
  }
  cw->done = TRUE;
}

static char *clipboard_wait_text(App *a) {
  GdkClipboard *cb = gtk_widget_get_clipboard(a->window);
  ClipboardWait cw = {0};
  gdk_clipboard_read_text_async(cb, NULL, on_cb_read_text, &cw);
  gint64 deadline = g_get_monotonic_time() + 2000000;
  while (!cw.done && g_get_monotonic_time() < deadline)
    g_main_context_iteration(NULL, FALSE);
  return cw.text;
}

static GBytes *clipboard_wait_mime(App *a, const char *mime) {
  GdkClipboard *cb = gtk_widget_get_clipboard(a->window);
  ClipboardWait cw = {0};
  const char *mimes[] = {mime, NULL};
  gdk_clipboard_read_async(cb, mimes, G_PRIORITY_DEFAULT, NULL,
                           on_cb_read_stream, &cw);
  gint64 deadline = g_get_monotonic_time() + 2000000;
  while (!cw.done && g_get_monotonic_time() < deadline)
    g_main_context_iteration(NULL, FALSE);
  g_clear_object(&cw.stream);
  if (cw.arr)
    g_byte_array_unref(cw.arr);
  return cw.bytes;
}

static void clipboard_set_text_sync(App *a, const char *text) {
  GdkClipboard *cb = gtk_widget_get_clipboard(a->window);
  gdk_clipboard_set_text(cb, text);
  pump_gtk();
}

static void clipboard_clear_sync(App *a) {
  GdkClipboard *cb = gtk_widget_get_clipboard(a->window);
  gdk_clipboard_set_content(cb, NULL);
  pump_gtk();
}

static guint nav_tree_root_count(GtkWidget *tree) {
  GtkSelectionModel *sel = gtk_list_view_get_model(GTK_LIST_VIEW(tree));
  if (!sel || !GTK_IS_SINGLE_SELECTION(sel))
    return 0;
  GListModel *tm = gtk_single_selection_get_model(GTK_SINGLE_SELECTION(sel));
  if (!tm || !GTK_IS_TREE_LIST_MODEL(tm))
    return 0;
  GListModel *root = gtk_tree_list_model_get_model(GTK_TREE_LIST_MODEL(tm));
  return root ? g_list_model_get_n_items(root) : 0;
}

static guint count_nav_store_rows(GListModel *store) {
  if (!store)
    return 0;
  guint n = g_list_model_get_n_items(store);
  guint total = n;
  for (guint i = 0; i < n; i++) {
    GObject *node = g_list_model_get_item(store, i);
    /* NavNode stores children via a GtkTreeListRow or let's query tree_model */
    g_object_unref(node);
  }
  return total;
}

static guint count_nav_rows(GtkWidget *tree) {
  GtkSelectionModel *sel = gtk_list_view_get_model(GTK_LIST_VIEW(tree));
  if (!sel || !GTK_IS_SINGLE_SELECTION(sel))
    return 0;
  GListModel *tm = gtk_single_selection_get_model(GTK_SINGLE_SELECTION(sel));
  if (!tm || !GTK_IS_TREE_LIST_MODEL(tm))
    return 0;
  GListModel *root = gtk_tree_list_model_get_model(GTK_TREE_LIST_MODEL(tm));
  (void)count_nav_store_rows;
  (void)root;
  /* Expand any collapsed container rows to count all descendants recursively. */
  GtkTreeListModel *tlm = GTK_TREE_LIST_MODEL(tm);
  for (guint i = 0; i < g_list_model_get_n_items(tm); i++) {
    GtkTreeListRow *row = gtk_tree_list_model_get_row(tlm, i);
    if (row) {
      if (gtk_tree_list_row_is_expandable(row) &&
          !gtk_tree_list_row_get_expanded(row))
        gtk_tree_list_row_set_expanded(row, TRUE);
      g_object_unref(row);
    }
  }
  return g_list_model_get_n_items(tm);
}

static void navigator_interactions(App *a) {
  g_assert_false(navigator_visible(a));
  navigator_toggle(a, TRUE);
  pump_gtk();
  g_assert_true(navigator_visible(a));
  int actual_w = gtk_widget_get_width(a->area),
      actual_h = gtk_widget_get_height(a->area);
  ui_shell_on_area_allocate(a, 468, actual_h);
  g_assert_cmpint(a->compact, ==, 3);
  g_assert_true(gtk_widget_has_css_class(a->toolbar, "compact"));
  int dock_min = 0, dock_nat = 0;
  gtk_widget_measure(a->toolbar, GTK_ORIENTATION_HORIZONTAL, -1, &dock_min,
                     &dock_nat, NULL, NULL);
  g_assert_cmpint(dock_nat, <=, 468);
  for (GtkWidget *c = gtk_widget_get_first_child(a->toolbar); c;
       c = gtk_widget_get_next_sibling(c)) {
    const char *tool = g_object_get_data(G_OBJECT(c), "tool");
    if (tool)
      g_assert_true(gtk_widget_get_visible(c));
  }
  ui_shell_on_area_allocate(a, actual_w, actual_h);
  GtkWidget *tree = find_named_widget(a->window, "object-tree");
  GtkWidget *search = find_named_widget(a->window, "object-search");
  GtkWidget *panel = find_named_widget(a->window, "object-navigator");
  g_assert_nonnull(panel);
  g_assert_nonnull(tree);
  g_assert_nonnull(search);
  gtk_editable_set_text(GTK_EDITABLE(search), "QuEsTiOn");
  gint64 deadline = g_get_monotonic_time() + 180000;
  while (g_get_monotonic_time() < deadline) {
    g_main_context_iteration(NULL, FALSE);
    g_usleep(1000);
  }
  GtkSelectionModel *sel = gtk_list_view_get_model(GTK_LIST_VIEW(tree));
  g_assert_nonnull(sel);
  guint rows = count_nav_rows(tree);
  g_assert_cmpuint(rows, >, 0);
  guint leaf_idx = rows - 1;
  GtkTreeListModel *tlm = GTK_TREE_LIST_MODEL(
      gtk_single_selection_get_model(GTK_SINGLE_SELECTION(sel)));
  GtkTreeListRow *row = gtk_tree_list_model_get_row(tlm, leaf_idx);
  g_assert_nonnull(row);
  GObject *node = gtk_tree_list_row_get_item(row);
  g_assert_nonnull(node);
  const char *id_ref = g_object_get_data(node, "ld-nav-id");
  char *id = g_strdup(id_ref ? id_ref : "");
  g_object_unref(node);
  g_object_unref(row);
  gtk_single_selection_set_selected(GTK_SINGLE_SELECTION(sel), leaf_idx);
  pump_gtk();
  g_assert_true(g_hash_table_contains(a->selection, id));
  navigator_focus(a, id);
  g_assert_cmpfloat(a->zoom, >, 0);
  g_free(id);
  navigator_toggle(a, FALSE);
  g_assert_false(navigator_visible(a));
  g_assert_cmpuint(nav_tree_root_count(tree), ==, 0);
}
static int scenario;
static char *rect_id, *ellipse_id;
static const char *dialog_label = "Question";
static App *test_app(void) {
  GList *windows = gtk_window_list_toplevels();
  App *a = NULL;
  for (GList *l = windows; l; l = l->next) {
    a = g_object_get_data(G_OBJECT(l->data), "ld-app");
    if (a)
      break;
  }
  g_list_free(windows);
  g_assert_nonnull(a);
  return a;
}
static void mouse(App *a, double x, double y, int kind, guint state) {
  double sx = x * a->zoom + a->pan_x, sy = y * a->zoom + a->pan_y;
  UiPointerEvent ev = {
      .x = sx, .y = sy, .button = 1, .state = state, .n_press = 1};
  if (kind == 1)
    ui_input_pointer_press(a, &ev);
  else if (kind == 2)
    ui_input_pointer_motion(a, &ev);
  else
    ui_input_pointer_release(a, &ev);
}
static void drag(App *a, const char *tool, double x, double y, double xx,
                 double yy, guint state) {
  set_tool(a, tool);
  mouse(a, x, y, 1, state);
  mouse(a, xx, yy, 2, state);
  mouse(a, xx, yy, 3, state);
}

static void frame_native_interactions(App *a) {
  gboolean saved_snap=a->snap; a->snap=FALSE;
  JsonNode *n=json_parse("[{\"op\":\"create\",\"shape\":{\"id\":\"screen-a\",\"type\":\"frame\",\"label\":\"Login\",\"x\":2000,\"y\":2000,\"w\":500,\"h\":800,\"fill\":\"#ffffff\",\"fill_opacity\":1}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"screen-b\",\"type\":\"frame\",\"label\":\"Register\",\"x\":2700,\"y\":2000,\"w\":500,\"h\":1600}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"screen-button\",\"type\":\"rounded\",\"screen\":\"screen-a\",\"label\":\"Continue\",\"x\":2050,\"y\":2020,\"w\":120,\"h\":44}}]",NULL);
  g_assert_true(app_apply(a,json_node_get_array(n),"test",NULL));json_node_free(n);
  navigator_focus(a,"screen-a");
  drag(a,"select",2050,1990,2150,2090,0);
  g_assert_cmpfloat_with_epsilon(doc_find(a->doc, "screen-a")->x, 2100, 1e-6);
  g_assert_cmpfloat_with_epsilon(doc_find(a->doc, "screen-button")->x, 2150,
                                 1e-6);
  drag(a,"select",2170,2140,2770,2040,0);
  g_assert_cmpstr(doc_find(a->doc,"screen-button")->screen,==,"screen-b");
  g_hash_table_remove_all(a->selection);selection_add(a,"screen-b");
  copy_selection(a,FALSE);
  char *text=clipboard_wait_text(a);
  g_assert_nonnull(text);g_assert_nonnull(strstr(text,"\"sidesketch\":3"));
  guint before=a->doc->shapes->len;
  paste_text(a,text);g_assert_cmpuint(a->doc->shapes->len,==,before+2);
  App other={.doc=doc_new("Foreign"),.selection=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL)};
  paste_text(&other,text);g_assert_cmpuint(other.doc->shapes->len,==,2);
  Shape *frame=other.doc->shapes->pdata[0], *child=other.doc->shapes->pdata[1];
  g_assert_true(shape_is_frame(frame));g_assert_cmpstr(child->screen,==,frame->id);
  if(other.save_timer)g_source_remove(other.save_timer);
  if(other.cleanup_timer)g_source_remove(other.cleanup_timer);
  if(other.view_timer)g_source_remove(other.view_timer);
  if(other.raster_timer)g_source_remove(other.raster_timer);
  doc_free(other.doc);g_hash_table_unref(other.selection);g_free(other.last_actor);g_free(text);a->snap=saved_snap;
}
static JsonNode *req(const char *method, const char *actor) {
  JsonNode *n = json_object_node();
  JsonObject *o = json_node_get_object(n);
  json_object_set_string_member(o, "id", "test");
  json_object_set_string_member(o, "method", method);
  json_object_set_string_member(o, "actor", actor);
  return n;
}
static JsonNode *agent(App *a, const char *cmd, GError **error) {
  JsonNode *n = req("apply", "test-agent");
  JsonObject *o = json_node_get_object(n);
  json_object_set_string_member(o, "document", a->doc->id);
  json_object_set_int_member(o, "generation", a->doc->generation);
  JsonNode *cn = json_parse(cmd, NULL);
  json_object_set_member(o, "commands", cn);
  Client c = {.bridge = a->bridge};
  JsonNode *out = handle(&c, o, error);
  g_free(c.actor);
  json_node_free(n);
  return out;
}

static GtkWidget *find_accessible(GtkWidget *w, const char *name);
static void prototype_native_interactions(App *a) {
  JsonNode *n = json_parse(
      "[{\"op\":\"create\",\"shape\":{\"id\":\"screen-c\",\"type\":\"frame\","
      "\"label\":\"Dashboard\",\"x\":3400,\"y\":2000,\"w\":500,\"h\":700}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"login-next\",\"type\":"
      "\"rounded\",\"screen\":\"screen-a\",\"x\":2140,\"y\":2150,\"w\":120,"
      "\"h\":44}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"login-label\",\"type\":\"text\","
      "\"label\":\"Next\",\"screen\":\"screen-a\",\"x\":2150,\"y\":2155,\"w\":"
      "80,\"h\":30}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"register-next\",\"type\":"
      "\"rounded\",\"screen\":\"screen-b\",\"x\":2740,\"y\":2300,\"w\":120,"
      "\"h\":44,\"interaction\":{\"action\":\"navigate\",\"target\":\"screen-"
      "c\"}}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"dashboard-back\",\"type\":"
      "\"rounded\",\"screen\":\"screen-c\",\"x\":3440,\"y\":2050,\"w\":120,"
      "\"h\":44,\"interaction\":{\"action\":\"back\"}}}]",
      NULL);
  g_assert_true(app_apply(a, json_node_get_array(n), "test", NULL));
  json_node_free(n);
  g_hash_table_remove_all(a->selection);
  selection_add(a, "login-next");
  navigator_focus(a, "screen-a");
  GtkWidget *prototype_toggle = find_accessible(a->window, "Prototype");
  g_assert_nonnull(prototype_toggle);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(prototype_toggle), TRUE);
  g_assert_true(a->prototype_editing);
  double hx = 2260 * a->zoom + a->pan_x + 14, hy = 2172 * a->zoom + a->pan_y;
  UiPointerEvent press = {.button = 1, .x = hx, .y = hy, .n_press = 1};
  ui_input_pointer_press(a, &press);
  g_assert_true(a->dragging);
  GError *locked_error = NULL;
  JsonNode *locked_result = agent(
      a, "[{\"op\":\"move\",\"id\":\"screen-a\",\"dx\":1}]", &locked_error);
  g_assert_null(locked_result);
  g_assert_nonnull(strstr(locked_error->message, "BUSY"));
  g_clear_error(&locked_error);
  UiPointerEvent move = {.x = 2705 * a->zoom + a->pan_x,
                         .y = 2005 * a->zoom + a->pan_y,
                         .n_press = 1};
  ui_input_pointer_motion(a, &move);
  UiPointerEvent release = {
      .button = 1, .x = move.x, .y = move.y, .n_press = 1};
  ui_input_pointer_release(a, &release);
  g_assert_false(a->dragging);
  g_assert_cmpstr(doc_find(a->doc, "login-next")->target, ==, "screen-b");
  g_hash_table_remove_all(a->selection);
  selection_add(a, "screen-a");
  GtkWidget *start_button = find_accessible(a->window, "Set starting screen");
  g_assert_nonnull(start_button);
  g_hash_table_remove_all(a->selection);
  selection_add(a, "screen-b");
  click_button(start_button);
  g_assert_true(doc_find(a->doc, "screen-b")->prototype_start);
  g_hash_table_remove_all(a->selection);
  selection_add(a, "screen-a");
  navigator_toggle(a, TRUE);
  double z = a->zoom, px = a->pan_x, py = a->pan_y;
  char *tool = g_strdup(a->tool);
  guint64 revision = a->doc->rev;
  g_assert_true(prototype_play(a));
  g_assert_true(a->playing);
  g_assert_cmpstr(prototype_active(a), ==, "screen-a");
  g_assert_false(press_key(a, GDK_KEY_Tab, 0));
  g_assert_true(press_key(a, GDK_KEY_s, GDK_CONTROL_MASK));
  g_assert_false(a->doc->dirty);
  JsonNode *state = app_state(a);
  g_assert_cmpstr(jstr(json_node_get_object(state), "mode", ""), ==, "preview");
  json_node_free(state);
  GError *error = NULL;
  JsonNode *result =
      agent(a, "[{\"op\":\"delete\",\"id\":\"login-next\"}]", &error);
  g_assert_null(result);
  g_assert_nonnull(strstr(error->message, "BUSY"));
  g_clear_error(&error);
  mouse(a, 2160, 2165, 1, 0);
  mouse(a, 2160, 2165, 3, 0);
  g_assert_cmpstr(prototype_active(a), ==, "screen-b");
  UiScrollEvent wheel = {.dx = 0, .dy = 1.0, .state = 0, .is_surface = FALSE};
  ui_input_scroll(a, &wheel);
  double scrolled_y = a->pan_y;
  g_assert_cmpfloat(scrolled_y, <, 56 - 2000 * a->zoom);
  mouse(a, 2760, 2310, 1, 0);
  mouse(a, 2760, 2310, 3, 0);
  g_assert_cmpstr(prototype_active(a), ==, "screen-c");
  mouse(a, 3460, 2060, 1, 0);
  mouse(a, 3460, 2060, 3, 0);
  g_assert_cmpstr(prototype_active(a), ==, "screen-b");
  g_assert_cmpfloat(a->pan_y, ==, scrolled_y);
  prototype_restart(a);
  g_assert_cmpstr(prototype_active(a), ==, "screen-a");
  prototype_back(a);
  g_assert_cmpstr(prototype_active(a), ==, "screen-a");
  press_key(a, GDK_KEY_Escape, 0);
  g_assert_false(a->playing);
  g_assert_true(navigator_visible(a));
  g_assert_cmpfloat(a->zoom, ==, z);
  g_assert_cmpfloat(a->pan_x, ==, px);
  g_assert_cmpfloat(a->pan_y, ==, py);
  g_assert_true(g_hash_table_contains(a->selection, "screen-a"));
  g_assert_cmpstr(a->tool, ==, tool);
  g_assert_cmpuint(a->doc->rev, ==, revision);
  g_free(tool);
  g_hash_table_remove_all(a->selection);
  g_assert_true(prototype_play(a));
  g_assert_cmpstr(prototype_active(a), ==, "screen-b");
  /* Verify CP1 transient preview_revision, pending pointer activation guard,
   * and scroll restoration through prototype_*_checked helpers. */
  guint64 pv_rev = prototype_revision(a);
  g_assert_cmpuint(pv_rev, >, 0);
  UiPointerEvent hold = {.button = 1,
                         .x = 2760 * a->zoom + a->pan_x,
                         .y = 2310 * a->zoom + a->pan_y,
                         .n_press = 1};
  ui_input_pointer_press(a, &hold);
  GError *busy_err = NULL;
  gboolean pv_changed = FALSE;
  g_assert_false(
      prototype_activate_control(a, "register-next", pv_rev, &pv_changed,
                                 &busy_err));
  g_assert_nonnull(busy_err);
  g_assert_nonnull(strstr(busy_err->message, "BUSY"));
  g_clear_error(&busy_err);
  g_assert_cmpstr(prototype_active(a), ==, "screen-b");
  g_assert_cmpuint(prototype_revision(a), ==, pv_rev);
  /* Cancel pointer press by releasing away from control. */
  UiPointerEvent cancel_rel = {.button = 1, .x = 5, .y = 5, .n_press = 1};
  ui_input_pointer_release(a, &cancel_rel);
  /* Scroll on B, activate control to C via API, then Back via API restores scroll. */
  UiScrollEvent wheel2 = {.dx = 0, .dy = 1.0, .state = 0, .is_surface = FALSE};
  ui_input_scroll(a, &wheel2);
  double b_scroll_pan_y = a->pan_y;
  g_assert_true(
      prototype_activate_control(a, "register-next", pv_rev, &pv_changed,
                                 &busy_err));
  g_assert_true(pv_changed);
  g_assert_cmpstr(prototype_active(a), ==, "screen-c");
  guint64 pv_rev_c = prototype_revision(a);
  g_assert_cmpuint(pv_rev_c, >, pv_rev);
  g_assert_true(prototype_back_checked(a, pv_rev_c, &pv_changed, &busy_err));
  g_assert_true(pv_changed);
  g_assert_cmpstr(prototype_active(a), ==, "screen-b");
  g_assert_cmpfloat(a->pan_y, ==, b_scroll_pan_y);
  guint64 pv_rev_b2 = prototype_revision(a);
  g_assert_cmpuint(pv_rev_b2, >, pv_rev_c);
  g_assert_true(prototype_exit_checked(a, pv_rev_b2, &pv_changed, &busy_err));
  g_assert_true(pv_changed);
  g_assert_false(a->playing);
  g_assert_cmpuint(prototype_revision(a), >, pv_rev_b2);
  /* Active gesture blocks start_preview without changing state. */
  a->dragging = TRUE;
  g_assert_false(prototype_start_frame(a, "screen-a", &pv_changed, &busy_err));
  g_assert_nonnull(busy_err);
  g_assert_nonnull(strstr(busy_err->message, "BUSY"));
  g_clear_error(&busy_err);
  a->dragging = FALSE;
  navigator_toggle(a, FALSE);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(prototype_toggle), FALSE);
  g_test_message("Prototype linking, scrolling, Back, BUSY guards and editor "
                 "restoration passed");
}
static GtkWidget *find_type(GtkWidget *w, GType type) {
  if (!w)
    return NULL;
  if (G_TYPE_CHECK_INSTANCE_TYPE(w, type))
    return w;
  for (GtkWidget *c = gtk_widget_get_first_child(w); c;
       c = gtk_widget_get_next_sibling(c)) {
    GtkWidget *found = find_type(c, type);
    if (found)
      return found;
  }
  return NULL;
}
static GtkWidget *find_accessible(GtkWidget *w, const char *name) {
  if (!w || !name)
    return NULL;
  const char *acc = g_object_get_data(G_OBJECT(w), "ld-acc-name");
  if (acc && !strcmp(acc, name))
    return w;
  const char *wname = gtk_widget_get_name(w);
  if (wname && !strcmp(wname, name))
    return w;
  if (GTK_IS_BUTTON(w)) {
    const char *lbl = gtk_button_get_label(GTK_BUTTON(w));
    if (lbl && !strcmp(lbl, name))
      return w;
  } else if (GTK_IS_MENU_BUTTON(w)) {
    const char *lbl = gtk_menu_button_get_label(GTK_MENU_BUTTON(w));
    if (lbl && !strcmp(lbl, name))
      return w;
  }
  for (GtkWidget *c = gtk_widget_get_first_child(w); c;
       c = gtk_widget_get_next_sibling(c)) {
    GtkWidget *found = find_accessible(c, name);
    if (found)
      return found;
  }
  if (GTK_IS_MENU_BUTTON(w)) {
    GtkPopover *pop = gtk_menu_button_get_popover(GTK_MENU_BUTTON(w));
    if (pop) {
      GtkWidget *found = find_accessible(GTK_WIDGET(pop), name);
      if (found)
        return found;
    }
  }
  return NULL;
}
static gboolean close_export(gpointer data) {
  (void)data;
  static int step, resize_wait;
  GList *windows = gtk_window_list_toplevels();
  for (GList *l = windows; l; l = l->next) {
    GtkWidget *win = l->data;
    if (!GTK_IS_WINDOW(win) ||
        g_strcmp0(gtk_widget_get_name(win), "export-dialog") ||
        !gtk_widget_get_visible(win))
      continue;
    GtkWidget *dd = find_named_widget(win, "export-format");
    g_assert_nonnull(dd);
    GtkWidget *advanced = find_type(win, GTK_TYPE_EXPANDER);
    g_assert_nonnull(advanced);
    GtkWidget *view = find_named_widget(win, "export-text");
    g_assert_nonnull(view);
    if (g_strcmp0(dropdown_get_id_test(dd), "text"))
      g_assert_cmpint(gtk_text_buffer_get_char_count(
                          gtk_text_view_get_buffer(GTK_TEXT_VIEW(view))),
                      ==, 0);
    if (step == 0)
      g_assert_false(gtk_expander_get_expanded(GTK_EXPANDER(advanced)));
    GdkSurface *surf = gtk_native_get_surface(GTK_NATIVE(win));
    GdkMonitor *monitor =
        surf ? gdk_display_get_monitor_at_surface(gtk_widget_get_display(win),
                                                  surf)
             : NULL;
    int width = gtk_widget_get_width(win), height = gtk_widget_get_height(win);
    if (monitor) {
      GdkRectangle work;
      gdk_monitor_get_geometry(monitor, &work);
      g_assert_cmpint(width, <=, work.width - 32);
      g_assert_cmpint(height, <=, work.height - 64);
    }
    if (step > 6 && (width > 440 || height > 320) && resize_wait < 20) {
      resize_wait++;
      g_list_free(windows);
      return G_SOURCE_CONTINUE;
    }
    if (step > 7) {
      g_assert_cmpint(width, <=, 440);
      g_assert_cmpint(height, <=, 320);
    }
    const char *snapshot = g_getenv("SIDESKETCH_EXPORT_SNAPSHOT");
    if (snapshot && (step == 0 || step == 8)) {
      char *path =
          g_strdup_printf("%s-%s.png", snapshot, step ? "small" : "normal");
      snapshot_widget_png(win, path);
      g_free(path);
    }
    const char *btn_labels[] = {"Cancel", "Copy text", "Export…"};
    for (guint i = 0; i < G_N_ELEMENTS(btn_labels); i++) {
      GtkWidget *button = find_button_by_label(win, btn_labels[i]);
      g_assert_nonnull(button);
      double x = 0, y = 0;
      g_assert_true(widget_pos_in(button, win, &x, &y));
      g_assert_cmpfloat(x, >=, 0);
      g_assert_cmpfloat(y, >=, 0);
      g_assert_cmpint((int)x + gtk_widget_get_width(button), <=, width);
      g_assert_cmpint((int)y + gtk_widget_get_height(button), <=, height);
      gtk_widget_grab_focus(button);
      /* Check dialog focus even when the user is working in another window. */
      g_assert_true(gtk_window_get_focus(GTK_WINDOW(win)) == button);
    }
    if (step < 12) {
      const char *formats[] = {"svg", "png", "text"};
      dropdown_set_id(dd, formats[(step / 2) % 3]);
      gtk_expander_set_expanded(GTK_EXPANDER(advanced), step % 2);
      if (step == 6) {
        gtk_widget_set_visible(win, FALSE);
        gtk_window_set_default_size(GTK_WINDOW(win), 420, 300);
        gtk_window_present(GTK_WINDOW(win));
        resize_wait = 0;
      }
      step++;
      g_list_free(windows);
      return G_SOURCE_CONTINUE;
    }
    g_assert_cmpint(gtk_text_buffer_get_char_count(
                        gtk_text_view_get_buffer(GTK_TEXT_VIEW(view))),
                    >, 30);
    GtkWidget *cancel_btn = find_button_by_label(win, "Cancel");
    g_assert_nonnull(cancel_btn);
    click_button(cancel_btn);
    step = 0;
    resize_wait = 0;
    break;
  }
  g_list_free(windows);
  return G_SOURCE_REMOVE;
}
static gboolean type_label(gpointer data) {
  g_print("Typing label callback\n");
  App *a = data;
  g_assert_cmpuint(g_hash_table_size(a->locked), >, 0);
  GList *windows = gtk_window_list_toplevels();
  for (GList *l = windows; l; l = l->next) {
    GtkWidget *win = l->data;
    if (!GTK_IS_WINDOW(win) || win == a->window || !gtk_widget_get_visible(win))
      continue;
    GtkWidget *view = find_type(win, GTK_TYPE_TEXT_VIEW);
    if (!view)
      continue;
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)),
                             dialog_label, -1);
    GtkWidget *done_btn = find_button_by_label(win, "Done");
    g_assert_nonnull(done_btn);
    click_button(done_btn);
    break;
  }
  g_list_free(windows);
  return G_SOURCE_REMOVE;
}
static gboolean set_typography(gpointer data) {
  App *a = data;
  g_assert_cmpuint(g_hash_table_size(a->locked), >, 0);
  GList *windows = gtk_window_list_toplevels();
  for (GList *l = windows; l; l = l->next) {
    GtkWidget *win = l->data;
    if (!GTK_IS_WINDOW(win) || win == a->window || !gtk_widget_get_visible(win) ||
        g_strcmp0(gtk_window_get_title(GTK_WINDOW(win)), "Text and fill"))
      continue;
    GtkWidget *grid = find_type(win, GTK_TYPE_GRID);
    g_assert_nonnull(grid);
    GtkWidget *spin = gtk_grid_get_child_at(GTK_GRID(grid), 1, 1);
    g_assert_nonnull(spin);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(spin), 18);
    GtkWidget *apply_btn = find_button_by_label(win, "Apply");
    g_assert_nonnull(apply_btn);
    click_button(apply_btn);
    break;
  }
  g_list_free(windows);
  return G_SOURCE_REMOVE;
}
static void check_note_edits(App *a) {
  JsonNode *reply = agent(
      a,
      "[{\"op\":\"create\",\"shape\":{\"id\":\"width-note\",\"type\":\"text\","
      "\"x\":20,\"y\":20,\"w\":173,\"h\":60,\"font_size\":25,"
      "\"line_height\":1.3,\"label\":\"Question\"}}]",
      NULL);
  g_assert_nonnull(reply);
  json_node_free(reply);
  const char *labels[] = {"Question", "Q",
                          "Longer text wraps within the "
                          "chosen note width without silently resizing it.",
                          "One\nTwo\nThree"};
  for (guint i = 0; i < G_N_ELEMENTS(labels); i++) {
    dialog_label = labels[i];
    g_timeout_add(50, type_label, a);
    text_edit(a, doc_find(a->doc, "width-note"), 0, 0);
    wait_until_unlocked(a);
    Shape *s = doc_find(a->doc, "width-note");
    g_assert_cmpstr(s->label, ==, labels[i]);
    g_assert_cmpfloat(s->w, ==, 173);
    g_assert_cmpfloat(s->font_size, ==, 25);
    g_assert_cmpfloat(s->line_height, ==, 1.3);
    JsonNode *facts = shape_render_facts(a->doc, s);
    g_assert_false(jbool(json_node_get_object(facts), "overflow", TRUE));
    json_node_free(facts);
  }
  dialog_label = "Question";
  char *deletion =
      g_strdup_printf("[{\"op\":\"delete\",\"id\":\"width-note\",\"expected_"
                      "revision\":%" G_GUINT64_FORMAT "}]",
                      doc_find(a->doc, "width-note")->rev);
  reply = agent(a, deletion, NULL);
  g_free(deletion);
  g_assert_nonnull(reply);
  json_node_free(reply);
  g_hash_table_remove_all(a->selection);
  selection_add(a, rect_id);
}
static void check_background_save(App *a) {
  g_assert_true(app_save(a));
  g_atomic_int_set(&hold_save, 1);
  g_atomic_int_set(&save_started, 0);
  JsonNode *commands = json_parse(
      "[{\"op\":\"move\",\"id\":\"width-save-probe\",\"dx\":1}]", NULL);
  /* Use the existing rectangle's ID rather than changing the fixture inventory.
   */
  JsonObject *command =
      json_array_get_object_element(json_node_get_array(commands), 0);
  json_object_set_string_member(command, "id", rect_id);
  g_assert_true(app_apply(a, json_node_get_array(commands), "save-test", NULL));
  if (a->save_timer) {
    g_source_remove(a->save_timer);
    a->save_timer = 0;
  }
  autosave(a);
  g_assert_nonnull(a->saving);
  for (int i = 0; i < 1000 && !g_atomic_int_get(&save_started); i++)
    g_usleep(1000);
  g_assert_true(g_atomic_int_get(&save_started));
  guint64 first_revision = a->saving->revision;
  gint64 started = g_get_monotonic_time();
  g_assert_true(app_apply(a, json_node_get_array(commands), "save-test", NULL));
  g_assert_cmpint(g_get_monotonic_time() - started, <, 100000);
  if (a->save_timer) {
    g_source_remove(a->save_timer);
    a->save_timer = 0;
  }
  autosave(a);
  g_assert_true(a->save_pending);
  g_atomic_int_set(&hold_save, 0);
  g_source_remove(a->saving->timer);
  a->saving->timer = 0;
  finish_save(a, FALSE);
  g_assert_true(a->doc->dirty);
  g_assert_cmpuint(a->doc->rev, >, first_revision);
  char *bytes = NULL;
  g_assert_true(g_file_get_contents(a->doc->path, &bytes, NULL, NULL));
  JsonNode *saved = json_parse(bytes, NULL);
  g_free(bytes);
  g_assert_cmpuint(jnum(json_node_get_object(saved), "revision", 0), ==,
                   first_revision);
  json_node_free(saved);
  g_assert_true(app_save(a));
  g_assert_false(a->doc->dirty);
  /* A failed background save retains dirty state and can be recovered. */
  g_assert_true(app_apply(a, json_node_get_array(commands), "save-test", NULL));
  char *path = a->doc->path;
  a->doc->path = g_strdup("/proc/sidesketch-save-test-denied");
  if (a->save_timer) {
    g_source_remove(a->save_timer);
    a->save_timer = 0;
  }
  autosave(a);
  g_assert_nonnull(a->saving);
  g_source_remove(a->saving->timer);
  a->saving->timer = 0;
  g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*Save:*");
  finish_save(a, TRUE);
  g_test_assert_expected_messages();
  g_assert_true(a->doc->dirty);
  g_assert_true(a->save_failed);
  g_free(a->doc->path);
  a->doc->path = path;
  json_object_set_int_member(command, "dx", -3);
  g_assert_true(app_apply(a, json_node_get_array(commands), "save-test", NULL));
  g_assert_true(app_save(a));
  g_assert_false(a->save_failed);
  json_node_free(commands);
}

static void check_toolbar(App *a) {
  gboolean original = a->toolbar_hidden;
  g_assert_cmpint(original, ==,
                  g_getenv("SIDESKETCH_TEST_TOOLBAR_HIDDEN") != NULL);
  g_assert_cmpint(gtk_widget_get_visible(a->toolbar), ==, !original);
  g_assert_true(gtk_widget_get_visible(a->toolbar_toggle));
  guint64 revision = a->doc->rev;
  double zoom = a->zoom, px = a->pan_x, py = a->pan_y;
  gboolean dirty = a->doc->dirty;
  if (a->toolbar_hidden)
    toggle_toolbar(a);
  GtkWidget *first_btn = gtk_widget_get_first_child(a->toolbar);
  g_assert_nonnull(first_btn);
  g_assert_true(gtk_widget_get_visible(first_btn));
  gtk_popover_popup(GTK_POPOVER(a->popover));
  click_button(a->toolbar_toggle);
  g_assert_true(a->toolbar_hidden);
  g_assert_false(gtk_widget_get_visible(a->toolbar));
  g_assert_false(gtk_widget_get_visible(a->popover));
  int orig_w = gtk_widget_get_width(a->area),
      orig_h = gtk_widget_get_height(a->area);
  ui_shell_on_area_allocate(a, 640, 480);
  int minimum = 0, natural = 0;
  gtk_widget_set_visible(a->toolbar, TRUE);
  gtk_widget_measure(a->toolbar, GTK_ORIENTATION_HORIZONTAL, -1, &minimum,
                     &natural, NULL, NULL);
  gtk_widget_set_visible(a->toolbar, FALSE);
  g_assert_cmpint(minimum, >, 0);
  g_test_message("compact toolbar preferred=%d/%d", minimum, natural);
  g_assert_cmpint(natural, <=, 640);
  ui_shell_on_area_allocate(a, orig_w, orig_h);
  g_assert_cmpfloat_with_epsilon(a->pan_x, px, 1e-6);
  g_assert_cmpfloat_with_epsilon(a->pan_y, py, 1e-6);
  app_refresh(a);
  gtk_widget_set_visible(a->window, TRUE);
  g_assert_false(gtk_widget_get_visible(a->toolbar));
  g_assert_true(gtk_widget_get_visible(a->toolbar_toggle));
  char *settings = NULL;
  g_assert_true(g_file_get_contents(a->settings_path, &settings, NULL, NULL));
  JsonNode *node = json_parse(settings, NULL);
  g_assert_true(jbool(json_node_get_object(node), "toolbar_hidden", FALSE));
  json_node_free(node);
  g_free(settings);
  gtk_widget_grab_focus(a->area);
  g_assert_true(press_key(a, GDK_KEY_backslash, GDK_CONTROL_MASK));
  g_assert_false(a->toolbar_hidden);
  g_assert_true(gtk_widget_get_visible(a->toolbar));
  g_assert_cmpuint(a->doc->rev, ==, revision);
  g_assert_cmpint(a->doc->dirty, ==, dirty);
  g_assert_cmpfloat(a->zoom, ==, zoom);
  g_assert_cmpfloat(a->pan_x, ==, px);
  g_assert_cmpfloat(a->pan_y, ==, py);
  if (original)
    toggle_toolbar(a);
  orig_w = gtk_widget_get_width(a->area);
  orig_h = gtk_widget_get_height(a->area);
  a->compact = -1;
  ui_shell_on_area_allocate(a, orig_w, orig_h);
}

static GtkWidget *find_named_widget(GtkWidget *root, const char *name) {
  if (!root || !name)
    return NULL;
  GQueue q = G_QUEUE_INIT;
  g_queue_push_tail(&q, root);
  GtkWidget *found = NULL;
  while (!g_queue_is_empty(&q)) {
    GtkWidget *w = g_queue_pop_head(&q);
    if (!g_strcmp0(gtk_widget_get_name(w), name)) {
      found = w;
      break;
    }
    for (GtkWidget *c = gtk_widget_get_first_child(w); c;
         c = gtk_widget_get_next_sibling(c))
      g_queue_push_tail(&q, c);
  }
  g_queue_clear(&q);
  return found;
}

static int count_active_style_buttons(GtkWidget *panel) {
  if (!panel)
    return 0;
  int active = 0;
  GQueue q = G_QUEUE_INIT;
  g_queue_push_tail(&q, panel);
  while (!g_queue_is_empty(&q)) {
    GtkWidget *w = g_queue_pop_head(&q);
    if (GTK_IS_BUTTON(w) && gtk_widget_has_css_class(w, "active"))
      active++;
    for (GtkWidget *c = gtk_widget_get_first_child(w); c;
         c = gtk_widget_get_next_sibling(c))
      g_queue_push_tail(&q, c);
  }
  g_queue_clear(&q);
  return active;
}

static void settle_layout_until(App *a, int expected_w) {
  gint64 deadline = g_get_monotonic_time() + 1500000;
  int win_w = gtk_widget_get_width(a->window);
  while (g_get_monotonic_time() < deadline) {
    pump_gtk();
    win_w = gtk_widget_get_width(a->window);
    if (expected_w < 0 ? (a->width > 0 && a->width < win_w)
                       : (a->width == expected_w && a->width > 0))
      break;
    g_usleep(2000);
  }
  gint64 tail = g_get_monotonic_time() + 50000;
  while (g_get_monotonic_time() < tail) {
    pump_gtk();
    g_usleep(2000);
  }
}

static void cp1_shell_interactions(App *a, const char *target_id) {
  ui_shell_set_objects(a, FALSE, TRUE, FALSE);
  ui_shell_set_properties(a, FALSE, TRUE);
  ui_shell_on_window_allocate(a, 1280, 800);
  pump_gtk();
  if (gtk_widget_get_width(a->window) < 900)
    ui_shell_on_window_allocate(a, 1280, 800);

  /* 1. Sidebars start/remain closed and selection never auto-opens Properties. */
  g_assert_false(ui_shell_objects_visible(a));
  g_assert_false(ui_shell_properties_visible(a));
  g_hash_table_remove_all(a->selection);
  selection_add(a, target_id);
  app_refresh(a);
  g_assert_false(ui_shell_properties_visible(a));
  g_assert_true(gtk_widget_get_visible(ui_shell_status_properties_button(a)));

  /* Clicking status Properties pill opens Properties lazily AND immediately
   * synchronizes active style controls for the current selection. */
  click_button(ui_shell_status_properties_button(a));
  pump_gtk();
  g_assert_true(ui_shell_properties_visible(a));
  g_assert_true(ui_inspector_is_built(a));
  g_assert_nonnull(ui_inspector_panel(a));
  g_assert_true(gtk_widget_get_visible(ui_inspector_panel(a)));
  g_assert_cmpint(count_active_style_buttons(ui_inspector_panel(a)), >=, 4);
  g_assert_false(gtk_widget_get_visible(ui_shell_status_properties_button(a)));

  /* 2. Camera center invariance & pointer hit accuracy when opening Objects via F2. */
  double cx0 = (a->width / 2.0 - a->pan_x) / a->zoom;
  double cy0 = (a->height / 2.0 - a->pan_y) / a->zoom;
  double z0 = a->zoom;
  gtk_widget_grab_focus(a->area);
  g_assert_true(press_key(a, GDK_KEY_F2, 0));
  pump_gtk();
  g_assert_true(ui_shell_objects_visible(a));
  g_assert_true(ui_shell_properties_visible(a));
  double cx1 = (a->width / 2.0 - a->pan_x) / a->zoom;
  double cy1 = (a->height / 2.0 - a->pan_y) / a->zoom;
  g_assert_cmpfloat_with_epsilon(a->zoom, z0, 1e-9);
  g_assert_cmpfloat_with_epsilon(cx1, cx0, 1.0);
  g_assert_cmpfloat_with_epsilon(cy1, cy0, 1.0);

  /* Closing Objects through the shell must clear navigator tree rows. */
  GtkWidget *nav_tree = find_named_widget(a->window, "object-tree");
  g_assert_nonnull(nav_tree);
  g_assert_cmpuint(nav_tree_root_count(nav_tree), >, 0);
  ui_shell_set_objects(a, FALSE, TRUE, FALSE);
  pump_gtk();
  g_assert_false(ui_shell_objects_visible(a));
  g_assert_false(navigator_visible(a));
  g_assert_cmpuint(nav_tree_root_count(nav_tree), ==, 0);
  ui_shell_set_objects(a, TRUE, TRUE, FALSE);
  pump_gtk();
  g_assert_cmpuint(nav_tree_root_count(nav_tree), >, 0);

  Shape *target = doc_find(a->doc, target_id);
  g_assert_nonnull(target);
  set_tool(a, "select");
  g_hash_table_remove_all(a->selection);
  double sx = (target->x + target->w / 2.0) * a->zoom + a->pan_x;
  double sy = (target->y + target->h / 2.0) * a->zoom + a->pan_y;
  UiPointerEvent down = {.button = 1, .x = sx, .y = sy, .n_press = 1};
  UiPointerEvent up = {.button = 1, .x = sx, .y = sy, .n_press = 1};
  ui_input_pointer_press(a, &down);
  ui_input_pointer_release(a, &up);
  g_assert_true(g_hash_table_contains(a->selection, target_id));

  /* Verify explicit preferences saved to settings.json. */
  char *settings = NULL;
  g_assert_true(g_file_get_contents(a->settings_path, &settings, NULL, NULL));
  JsonNode *node = json_parse(settings, NULL);
  JsonObject *so = json_node_get_object(node);
  g_assert_true(jbool(so, "objects_panel_open", FALSE));
  g_assert_true(jbool(so, "properties_panel_open", FALSE));
  g_assert_cmpstr(jstr(so, "last_side_panel", ""), ==, "objects");
  g_assert_cmpstr(jstr(so, "ui_theme", ""), ==, "dark");
  json_node_free(node);
  g_free(settings);

  /* 3. Narrow (<740 px) and <360 px canvas rules collapse transiently without
   * overwriting requested panel preferences, then restore on widen.
   * Pump pending compositor events first so no stale resize clobbers tests. */
  pump_gtk();
  ui_shell_on_window_allocate(a, 680, 760);
  ui_shell_flush_layout(a);
  g_assert_true(ui_shell_objects_visible(a));
  g_assert_false(ui_shell_properties_visible(a));
  g_assert_true(gtk_widget_get_visible(ui_shell_overflow_button(a)));

  ui_shell_on_window_allocate(a, 760, 760);
  ui_shell_flush_layout(a);
  g_assert_true(ui_shell_objects_visible(a));
  g_assert_false(ui_shell_properties_visible(a));

  settings = NULL;
  g_assert_true(g_file_get_contents(a->settings_path, &settings, NULL, NULL));
  node = json_parse(settings, NULL);
  so = json_node_get_object(node);
  g_assert_true(jbool(so, "objects_panel_open", FALSE));
  g_assert_true(jbool(so, "properties_panel_open", FALSE));
  json_node_free(node);
  g_free(settings);

  ui_shell_on_window_allocate(a, 1280, 800);
  ui_shell_flush_layout(a);
  pump_gtk();
  g_assert_true(ui_shell_objects_visible(a));
  g_assert_true(ui_shell_properties_visible(a));
  g_assert_false(gtk_widget_get_visible(ui_shell_overflow_button(a)));

  /* 4. Keyboard focus safety: Tab does not hide UI inside entries, buttons,
   * or with modifiers; only plain Tab on canvas toggles Hide/Restore. */
  ui_shell_set_objects(a, TRUE, TRUE, TRUE);
  GtkWidget *focused = gtk_window_get_focus(GTK_WINDOW(a->window));
  g_assert_nonnull(focused);
  g_assert_true(GTK_IS_TEXT(focused) || GTK_IS_EDITABLE(focused));
  g_assert_false(press_key(a, GDK_KEY_Tab, 0));
  g_assert_false(ui_shell_interface_hidden(a));

  gtk_widget_grab_focus(ui_shell_properties_button(a));
  g_assert_false(press_key(a, GDK_KEY_Tab, 0));
  g_assert_false(ui_shell_interface_hidden(a));

  gtk_widget_grab_focus(a->area);
  press_key(a, GDK_KEY_Tab, GDK_SHIFT_MASK);
  g_assert_false(ui_shell_interface_hidden(a));

  g_assert_true(press_key(a, GDK_KEY_Tab, 0));
  pump_gtk();
  g_assert_true(ui_shell_interface_hidden(a));
  g_assert_false(gtk_widget_get_visible(a->title_label));
  g_assert_false(gtk_widget_get_visible(a->toolbar));
  g_assert_false(gtk_widget_get_visible(a->toolbar_toggle));
  g_assert_false(ui_shell_objects_visible(a));
  g_assert_false(ui_shell_properties_visible(a));
  g_assert_true(gtk_widget_get_visible(ui_shell_restore_button(a)));

  /* Escape restores interface before clearing selection. */
  selection_add(a, target_id);
  g_assert_true(press_key(a, GDK_KEY_Escape, 0));
  pump_gtk();
  g_assert_false(ui_shell_interface_hidden(a));
  g_assert_true(g_hash_table_contains(a->selection, target_id));
  g_assert_true(ui_shell_objects_visible(a));
  g_assert_true(ui_shell_properties_visible(a));
  g_assert_true(press_key(a, GDK_KEY_Escape, 0));
  g_assert_cmpuint(g_hash_table_size(a->selection), ==, 0);

  /* Clicking Show interface pill restores interface. */
  gtk_widget_grab_focus(a->area);
  g_assert_true(press_key(a, GDK_KEY_Tab, 0));
  g_assert_true(ui_shell_interface_hidden(a));
  click_button(ui_shell_restore_button(a));
  g_assert_false(ui_shell_interface_hidden(a));

  /* 5. Prototype Play hides shell chrome/panels and restores exact panels AND
   * exact pre-Play camera even after real GTK layout events settle. */
  ui_shell_set_objects(a, FALSE, TRUE, FALSE);
  ui_shell_set_properties(a, TRUE, TRUE);
  int win_w = gtk_widget_get_width(a->window);
  settle_layout_until(a, -1);
  int before_play_area_w = a->width;
  int before_play_area_h = a->height;
  g_assert_cmpint(before_play_area_w, <, win_w);
  a->pan_x = 123.0;
  a->pan_y = 87.0;
  a->zoom = 0.75;
  app_navigation_changed(a);

  g_assert_true(prototype_play(a));
  g_assert_true(a->playing);
  g_assert_false(ui_shell_objects_visible(a));
  g_assert_false(ui_shell_properties_visible(a));
  g_assert_false(gtk_widget_get_visible(ui_shell_restore_button(a)));
  g_assert_false(press_key(a, GDK_KEY_Tab, 0));
  settle_layout_until(a, win_w);
  g_assert_cmpint(a->width, >, before_play_area_w);

  prototype_exit(a);
  g_assert_false(a->playing);
  g_assert_cmpfloat_with_epsilon(a->pan_x, 123.0, 1e-6);
  g_assert_cmpfloat_with_epsilon(a->pan_y, 87.0, 1e-6);
  g_assert_cmpfloat_with_epsilon(a->zoom, 0.75, 1e-9);
  settle_layout_until(a, before_play_area_w);
  g_assert_cmpint(a->width, ==, before_play_area_w);
  g_assert_cmpint(a->height, ==, before_play_area_h);
  g_assert_cmpfloat_with_epsilon(a->pan_x, 123.0, 1e-6);
  g_assert_cmpfloat_with_epsilon(a->pan_y, 87.0, 1e-6);
  g_assert_cmpfloat_with_epsilon(a->zoom, 0.75, 1e-9);
  g_assert_false(ui_shell_objects_visible(a));
  g_assert_true(ui_shell_properties_visible(a));

  /* 6. Save failure visibility badge in header & status bar. */
  a->save_failed = TRUE;
  app_refresh(a);
  g_assert_cmpstr(
      gtk_label_get_text(GTK_LABEL(ui_shell_save_badge(a))), ==, "SAVE FAILED");
  g_assert_true(gtk_widget_has_css_class(ui_shell_save_badge(a), "error"));
  a->save_failed = FALSE;
  app_refresh(a);

  ui_shell_set_objects(a, FALSE, TRUE, FALSE);
  ui_shell_set_properties(a, FALSE, TRUE);
}

static void pump_navigator(App *a) {
  gint64 deadline = g_get_monotonic_time() + 5000000;
  do {
    pump_gtk();
    if (!navigator_has_pending_update(a))
      break;
    g_usleep(1000);
  } while (g_get_monotonic_time() < deadline);
  g_assert_false(navigator_has_pending_update(a));
}

static void cp2_objects_screens(App *a) {
  GtkWidget *nav_tree = find_named_widget(a->window, "object-tree");
  GtkWidget *nav_search = find_named_widget(a->window, "object-search");
  GtkWidget *tab_obj = find_accessible(a->window, "Objects tab");
  GtkWidget *tab_scr = find_accessible(a->window, "Screens tab");
  GtkWidget *close_btn = find_accessible(a->window, "Close Objects");
  GtkWidget *start_btn = find_accessible(a->window, "Make starting screen");
  GtkWidget *add_btn = find_accessible(a->window, "Add screen");
  g_assert_nonnull(nav_tree);
  g_assert_nonnull(nav_search);
  g_assert_nonnull(tab_obj);
  g_assert_nonnull(tab_scr);
  g_assert_nonnull(close_btn);
  g_assert_nonnull(start_btn);
  g_assert_nonnull(add_btn);

  g_assert_false(navigator_visible(a));
  g_assert_cmpuint(count_nav_rows(nav_tree), ==, 0);
  g_assert_false(navigator_has_pending_update(a));

  /* Open Objects tab and verify shared list view population + Screens count. */
  ui_shell_set_objects(a, TRUE, TRUE, FALSE);
  pump_navigator(a);
  g_assert_true(navigator_visible(a));
  g_assert_false(navigator_is_screens_tab(a));
  g_assert_false(gtk_widget_get_visible(start_btn));
  char *expected_scr_lbl = g_strdup_printf("Screens %u", a->doc->frame_count);
  g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(tab_scr)), ==, expected_scr_lbl);
  g_free(expected_scr_lbl);
  guint all_rows = count_nav_rows(nav_tree);
  g_assert_cmpuint(all_rows, >=, a->doc->frame_count);

  /* Switch to Screens tab on the same list view: only root frame rows remain. */
  click_button(tab_scr);
  pump_navigator(a);
  g_assert_true(navigator_is_screens_tab(a));
  g_assert_nonnull(gtk_list_view_get_model(GTK_LIST_VIEW(nav_tree)));
  g_assert_true(gtk_widget_get_visible(start_btn));
  g_assert_cmpuint(nav_tree_root_count(nav_tree), ==, a->doc->frame_count);
  g_assert_cmpuint(count_nav_rows(nav_tree), ==, a->doc->frame_count);

  /* Select first screen row and toggle starting screen cleanly from Screens tab. */
  GtkSelectionModel *sel = gtk_list_view_get_model(GTK_LIST_VIEW(nav_tree));
  GtkTreeListModel *tlm = GTK_TREE_LIST_MODEL(
      gtk_single_selection_get_model(GTK_SINGLE_SELECTION(sel)));
  GtkTreeListRow *first_scr = gtk_tree_list_model_get_row(tlm, 0);
  g_assert_nonnull(first_scr);
  GObject *first_node = gtk_tree_list_row_get_item(first_scr);
  g_assert_nonnull(first_node);
  char *first_id = g_strdup(g_object_get_data(first_node, "ld-nav-id"));
  g_object_unref(first_node);
  g_object_unref(first_scr);
  g_assert_nonnull(first_id);
  gtk_single_selection_set_selected(GTK_SINGLE_SELECTION(sel), 0);
  pump_gtk();
  g_assert_true(g_hash_table_contains(a->selection, first_id));
  g_assert_true(gtk_widget_get_sensitive(start_btn));
  click_button(start_btn);
  pump_navigator(a);
  g_assert_true(doc_find(a->doc, first_id)->prototype_start);
  sel = gtk_list_view_get_model(GTK_LIST_VIEW(nav_tree));
  tlm = GTK_TREE_LIST_MODEL(
      gtk_single_selection_get_model(GTK_SINGLE_SELECTION(sel)));
  first_scr = gtk_tree_list_model_get_row(tlm, 0);
  g_assert_nonnull(first_scr);
  first_node = gtk_tree_list_row_get_item(first_scr);
  const char *first_text = g_object_get_data(first_node, "ld-nav-label");
  g_assert_nonnull(first_text);
  g_assert_true(g_str_has_prefix(first_text, "▶ "));
  g_object_unref(first_node);
  g_object_unref(first_scr);
  g_free(first_id);

  /* Verify + Add screen popover contains frame/preset/assign/unframe actions. */
  menu_set_open(add_btn, TRUE);
  pump_gtk();
  GtkPopover *add_pop = gtk_menu_button_get_popover(GTK_MENU_BUTTON(add_btn));
  g_assert_nonnull(add_pop);
  g_assert_true(gtk_widget_get_visible(GTK_WIDGET(add_pop)));
  g_assert_nonnull(find_accessible(GTK_WIDGET(add_pop), "Phone · 390 × 844…"));
  g_assert_nonnull(
      find_accessible(GTK_WIDGET(add_pop), "Move selection to screen…"));
  menu_set_open(add_btn, FALSE);
  pump_gtk();

  /* Case-insensitive label & ID search inside Screens tab, then return to Objects. */
  gtk_editable_set_text(GTK_EDITABLE(nav_search), "screen-b");
  gint64 search_wait = g_get_monotonic_time() + 250000;
  while (g_get_monotonic_time() < search_wait) {
    pump_gtk();
    g_usleep(1000);
  }
  pump_navigator(a);
  g_assert_cmpuint(nav_tree_root_count(nav_tree), ==, 1);
  gtk_editable_set_text(GTK_EDITABLE(nav_search), "");
  search_wait = g_get_monotonic_time() + 250000;
  while (g_get_monotonic_time() < search_wait) {
    pump_gtk();
    g_usleep(1000);
  }
  pump_navigator(a);
  click_button(tab_obj);
  pump_navigator(a);
  g_assert_false(navigator_is_screens_tab(a));

  /* External create/update/delete synchronization including selected deletion. */
  JsonNode *ext = agent(
      a,
      "[{\"op\":\"create\",\"shape\":{\"id\":\"cp2-ext-item\",\"type\":\"rounded\","
      "\"x\":90,\"y\":90,\"w\":120,\"h\":50,\"label\":\"CP2 Initial\"}}]",
      NULL);
  g_assert_nonnull(ext);
  json_node_free(ext);
  g_hash_table_remove_all(a->selection);
  selection_add(a, "cp2-ext-item");
  pump_navigator(a);
  char *upd_cmd = g_strdup_printf(
      "[{\"op\":\"update\",\"id\":\"cp2-ext-item\",\"expected_revision\":%" G_GUINT64_FORMAT ","
      "\"changes\":{\"label\":\"CP2 Renamed\"}}]",
      doc_find(a->doc, "cp2-ext-item")->rev);
  ext = agent(a, upd_cmd, NULL);
  g_free(upd_cmd);
  g_assert_nonnull(ext);
  json_node_free(ext);
  pump_navigator(a);
  char *del_cmd = g_strdup_printf(
      "[{\"op\":\"delete\",\"id\":\"cp2-ext-item\",\"expected_revision\":%" G_GUINT64_FORMAT "}]",
      doc_find(a->doc, "cp2-ext-item")->rev);
  ext = agent(a, del_cmd, NULL);
  g_free(del_cmd);
  g_assert_nonnull(ext);
  json_node_free(ext);
  pump_navigator(a);
  g_assert_false(g_hash_table_contains(a->selection, "cp2-ext-item"));

  /* Arm search debounce timer, then close via drawer × button:
   * assert 0 retained rows, 0 timers, and focus restored to canvas. */
  gtk_widget_grab_focus(nav_search);
  gtk_editable_set_text(GTK_EDITABLE(nav_search), "Question");
  g_assert_true(navigator_has_pending_update(a));
  click_button(close_btn);
  pump_gtk();
  g_assert_false(navigator_visible(a));
  g_assert_cmpuint(count_nav_rows(nav_tree), ==, 0);
  g_assert_false(navigator_has_pending_update(a));
  g_assert_true(gtk_window_get_focus(GTK_WINDOW(a->window)) == a->area);

  /* Switch to an isolated second document with 10,000 shapes across 4 screens.
   * Keep Objects closed during document switch & initial edits: prove 0 rows/timers. */
  Doc *big = doc_new("CP2 Ten Thousand");
  big->path = g_build_filename(g_get_user_data_dir(), "cp2-10k.ldv.json", NULL);
  JsonArray *batch = commands_new();
  for (int f = 0; f < 4; f++) {
    char *fid = g_strdup_printf("cp2-scr-%d", f);
    char *flbl = g_strdup_printf("Screen %d", f);
    Shape *fr = shape_new("frame", f * 480.0, 0, 390, 844);
    shape_string_set(&fr->id, fid);
    shape_string_set(&fr->label, flbl);
    commands_add(batch, command_create(fr));
    shape_free(fr);
    g_free(fid);
    g_free(flbl);
  }
  for (int i = 0; i < 9995; i++) {
    char *sid = g_strdup_printf("cp2-item-%05d", i);
    char *lbl = g_strdup_printf(i == 9876 ? "Needle10kTarget" : "Item %05d", i);
    char *scr = g_strdup_printf("cp2-scr-%d", i % 4);
    Shape *r = shape_new("rounded", (i % 4) * 480.0 + 20.0, (i / 4) * 12.0, 80, 10);
    shape_string_set(&r->id, sid);
    shape_string_set(&r->label, lbl);
    shape_string_set(&r->screen, scr);
    if ((i % 4) == 0 && i < 100)
      shape_string_set(&r->parent, "cp2-grp");
    commands_add(batch, command_create(r));
    shape_free(r);
    g_free(sid);
    g_free(lbl);
    g_free(scr);
  }
  g_assert_true(doc_apply(big, batch, "test", NULL));
  json_array_unref(batch);

  gtk_editable_set_text(GTK_EDITABLE(nav_search), "");
  g_assert_true(switch_doc(a, big));
  pump_gtk();
  g_assert_false(navigator_visible(a));
  g_assert_cmpuint(count_nav_rows(nav_tree), ==, 0);
  g_assert_false(navigator_has_pending_update(a));

  /* Open Objects on 10k doc, inject an external edit mid-chunked rebuild,
   * verify bounded completion and exact count (4 screens + 1 group + 9996 items). */
  ui_shell_set_objects(a, TRUE, TRUE, FALSE);
  g_main_context_iteration(NULL, FALSE);
  JsonNode *mid = agent(
      a,
      "[{\"op\":\"create\",\"shape\":{\"id\":\"cp2-mid-rebuild\",\"type\":\"rectangle\","
      "\"screen\":\"cp2-scr-0\",\"x\":30,\"y\":30,\"w\":40,\"h\":20,\"label\":\"MidAdd\"}}]",
      NULL);
  g_assert_nonnull(mid);
  json_node_free(mid);
  pump_navigator(a);
  /* Top-level rows are the 4 screens; total rows include 4 screens + 1 group + 9996 items. */
  g_assert_cmpuint(nav_tree_root_count(nav_tree), ==, 4);
  g_assert_cmpuint(count_nav_rows(nav_tree), ==, 4 + 1 + 9996);

  /* Search in 10k doc finds Needle10kTarget under its screen, then closes cleanly. */
  gtk_editable_set_text(GTK_EDITABLE(nav_search), "Needle10k");
  search_wait = g_get_monotonic_time() + 250000;
  while (g_get_monotonic_time() < search_wait) {
    pump_gtk();
    g_usleep(1000);
  }
  pump_navigator(a);
  g_assert_cmpuint(nav_tree_root_count(nav_tree), ==, 1);
  g_assert_cmpuint(count_nav_rows(nav_tree), ==, 2);

  gtk_editable_set_text(GTK_EDITABLE(nav_search), "");
  search_wait = g_get_monotonic_time() + 250000;
  while (g_get_monotonic_time() < search_wait) {
    pump_gtk();
    g_usleep(1000);
  }
  pump_navigator(a);

  click_button(tab_scr);
  pump_navigator(a);
  g_assert_cmpuint(nav_tree_root_count(nav_tree), ==, 4);
  g_assert_cmpuint(count_nav_rows(nav_tree), ==, 4);

  click_button(close_btn);
  pump_gtk();
  g_assert_false(navigator_visible(a));
  g_assert_cmpuint(count_nav_rows(nav_tree), ==, 0);
  g_assert_false(navigator_has_pending_update(a));
}

static gboolean set_visual(gpointer data) {
  App *a = data;
  g_assert_cmpuint(g_hash_table_size(a->locked), >, 0);
  GList *windows = gtk_window_list_toplevels();
  for (GList *l = windows; l; l = l->next) {
    GtkWidget *win = l->data;
    if (!GTK_IS_WINDOW(win) || win == a->window || !gtk_widget_get_visible(win) ||
        g_strcmp0(gtk_window_get_title(GTK_WINDOW(win)), "Shape and paint"))
      continue;
    GtkWidget *grid = find_type(win, GTK_TYPE_GRID);
    g_assert_nonnull(grid);
    gtk_spin_button_set_value(
        GTK_SPIN_BUTTON(gtk_grid_get_child_at(GTK_GRID(grid), 1, 0)), 24);
    gtk_check_button_set_active(
        GTK_CHECK_BUTTON(gtk_grid_get_child_at(GTK_GRID(grid), 0, 5)), TRUE);
    GtkWidget *apply_btn = find_button_by_label(win, "Apply");
    g_assert_nonnull(apply_btn);
    click_button(apply_btn);
    break;
  }
  g_list_free(windows);
  return G_SOURCE_REMOVE;
}
static void visual_native_interactions(App *a) {
  JsonNode *reply =
      agent(a,
            "[{\"op\":\"create\",\"shape\":{\"id\":\"visual-ui-box\",\"type\":"
            "\"rounded\",\"x\":3000,\"y\":3000,\"w\":180,\"h\":60}},{\"op\":"
            "\"create\",\"shape\":{\"id\":\"visual-ui-icon\",\"type\":"
            "\"vector\",\"x\":3200,\"y\":3000,\"w\":48,\"h\":48,\"vector\":{"
            "\"view_box\":[0,0,24,24],\"paths\":[{\"commands\":[[\"M\",2,2],["
            "\"L\",22,22]],\"stroke\":\"#00ff00\",\"stroke_width\":2}]}}},{"
            "\"op\":\"create\",\"shape\":{\"id\":\"visual-ui-edge\",\"type\":"
            "\"arrow\",\"from\":\"visual-ui-box\",\"to\":\"visual-ui-icon\"}}]",
            NULL);
  g_assert_nonnull(reply);
  json_node_free(reply);
  g_hash_table_remove_all(a->selection);
  selection_add(a, "visual-ui-box");
  g_timeout_add(50, set_visual, a);
  visual_dialog(a);
  wait_until_unlocked(a);
  Shape *box = doc_find(a->doc, "visual-ui-box");
  g_assert_true(visual_has_gradient(box->visual));
  g_assert_cmpfloat(visual_radius(box->visual, 0), ==, 24);
  g_timeout_add(50, set_typography, a);
  typography_dialog(a);
  wait_until_unlocked(a);
  g_assert_true(visual_has_gradient(doc_find(a->doc, "visual-ui-box")->visual));
  selection_add(a, "visual-ui-icon");
  selection_add(a, "visual-ui-edge");
  copy_selection(a, FALSE);
  GBytes *data = clipboard_wait_mime(a, SHAPE_MIME);
  g_assert_nonnull(data);
  g_assert_cmpuint(g_bytes_get_size(data), >, 0);
  g_bytes_unref(data);
  char *legacy = clipboard_wait_text(a);
  g_assert_nonnull(legacy);
  g_assert_null(strstr(legacy, "fill_gradient"));
  g_assert_null(strstr(legacy, "\"vector\""));
  g_free(legacy);
  guint before = a->doc->shapes->len;
  paste_selection(a);
  gint64 deadline = g_get_monotonic_time() + 2000000;
  while (a->doc->shapes->len == before && g_get_monotonic_time() < deadline)
    g_main_context_iteration(NULL, FALSE);
  g_assert_cmpuint(a->doc->shapes->len, ==, before + 3);
  Shape *edge = NULL;
  guint vectors = 0, gradients = 0;
  for (guint i = before; i < a->doc->shapes->len; i++) {
    Shape *s = a->doc->shapes->pdata[i];
    if (!strcmp(s->type, "arrow"))
      edge = s;
    if (visual_has_vector(s->visual))
      vectors++;
    if (visual_has_gradient(s->visual))
      gradients++;
  }
  g_assert_cmpuint(vectors, ==, 1);
  g_assert_cmpuint(gradients, ==, 1);
  g_assert_nonnull(edge);
  g_assert_cmpstr(edge->from, !=, "visual-ui-box");
  g_assert_nonnull(doc_find(a->doc, edge->from));
  g_assert_nonnull(doc_find(a->doc, edge->to));
  g_assert_true(doc_undo(a->doc, FALSE, NULL));
  g_assert_cmpuint(a->doc->shapes->len, ==, before);
  g_assert_true(doc_undo(a->doc, TRUE, NULL));
  clipboard_clear_sync(a);
  app_changed(a, "human");
}

static void wait_ui_op_count(App *a, guint count) {
  UiLifeToken *life = ui_life_ensure(a);
  gint64 deadline = g_get_monotonic_time() + 5000000;
  while (life->ops->len != count && g_get_monotonic_time() < deadline) {
    if (!g_main_context_iteration(NULL, FALSE))
      g_usleep(1000);
  }
  g_assert_cmpuint(life->ops->len, ==, count);
}

static UiOpContext *find_edit_op(App *a, const char *title) {
  UiLifeToken *life = ui_life_ensure(a);
  for (guint i = 0; i < life->ops->len; i++) {
    UiOpContext *op = g_ptr_array_index(life->ops, i);
    if (op->dialog_win &&
        !g_strcmp0(gtk_window_get_title(GTK_WINDOW(op->dialog_win)), title))
      return op;
  }
  g_assert_not_reached();
}

static void clipboard_modal_races(App *a) {
  g_print("Clipboard completion guards and owned modal targets\n");
  JsonNode *n = json_parse(
      "[{\"op\":\"create\",\"shape\":{\"id\":\"race-a\",\"type\":\"rectangle\","
      "\"font_size\":14,\"label\":\"Original A\"}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"race-b\",\"type\":\"rectangle\","
      "\"font_size\":14,\"label\":\"Original B\"}}]", NULL);
  g_assert_true(app_apply(a, json_node_get_array(n), "test", NULL));
  json_node_free(n);
  wait_ui_op_count(a, 0);
  /* Start real GDK reads, then change busy state before dispatching callbacks.
   * Native bytes and ordinary text both go through asynchronous stream reads. */
  for (guint native = 0; native < 3; native++) {
    for (guint busy = 0; busy < 4; busy++) {
      g_hash_table_remove_all(a->selection);
      selection_add(a, "race-a");
      if (native == 1)
        copy_selection(a, FALSE);
      else
        clipboard_set_text_sync(a, "Delayed text");
      pump_gtk();
      guint count = a->doc->shapes->len, undo = a->doc->undo.length,
            redo = a->doc->redo.length;
      guint64 rev = a->doc->rev;
      gsize history = a->doc->history_bytes;
      if (native == 2) {
        /* Exercise the text fallback callback with a real async GDK read. */
        UiOpContext *read = ui_op_new(a, a->doc->generation, NULL, NULL);
        gdk_clipboard_read_text_async(app_clipboard(a), read->cancel,
                                      on_clipboard_text_done, read);
      } else
        paste_selection(a);
      g_assert_cmpuint(ui_life_ensure(a)->ops->len, ==, 1);
      UiOpContext *modal = NULL;
      if (busy == 0) {
        typography_dialog(a);
        modal = find_edit_op(a, "Text and fill");
      } else if (busy == 1)
        a->dragging = TRUE;
      else if (busy == 2)
        a->panning = TRUE;
      else
        a->playing = TRUE;
      wait_ui_op_count(a, modal ? 1 : 0);
      g_assert_cmpuint(a->doc->shapes->len, ==, count);
      g_assert_cmpuint(a->doc->rev, ==, rev);
      g_assert_cmpuint(a->doc->undo.length, ==, undo);
      g_assert_cmpuint(a->doc->redo.length, ==, redo);
      g_assert_cmpuint(a->doc->history_bytes, ==, history);
      g_assert_cmpuint(g_hash_table_size(a->selection), ==, 1);
      g_assert_true(g_hash_table_contains(a->selection, "race-a"));
      g_assert_nonnull(strstr(gtk_label_get_text(GTK_LABEL(a->status)),
                              "Paste cancelled"));
      if (modal) {
        g_assert_true(g_hash_table_contains(a->locked, "race-a"));
        gtk_window_destroy(GTK_WINDOW(modal->dialog_win));
      }
      a->dragging = a->panning = a->playing = FALSE;
      g_assert_cmpuint(g_hash_table_size(a->locked), ==, 0);
    }
  }
  /* A cancelled transfer does not poison subsequent paste or undo/redo. */
  guint count = a->doc->shapes->len;
  paste_selection(a);
  wait_ui_op_count(a, 0);
  g_assert_cmpuint(a->doc->shapes->len, ==, count + 1);
  action(a, "undo");
  g_assert_cmpuint(a->doc->shapes->len, ==, count);
  action(a, "redo");
  g_assert_cmpuint(a->doc->shapes->len, ==, count + 1);
  action(a, "undo");

  for (guint paint = 0; paint < 2; paint++) {
    g_hash_table_remove_all(a->selection);
    selection_add(a, "race-a");
    if (paint)
      visual_dialog(a);
    else
      typography_dialog(a);
    UiOpContext *op = find_edit_op(a, paint ? "Shape and paint" : "Text and fill");
    GtkWidget *control = paint ? ((VisualState *)op->user_data)->radius
                              : ((TypographyState *)op->user_data)->size;
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(control), paint ? 27 : 31);
    g_hash_table_remove_all(a->selection);
    selection_add(a, "race-b");
    app_refresh(a);
    click_button(find_button_by_label(op->dialog_win, "Apply"));
    wait_ui_op_count(a, 0);
    Shape *sa = doc_find(a->doc, "race-a"), *sb = doc_find(a->doc, "race-b");
    if (paint) {
      g_assert_cmpfloat(visual_radius(sa->visual, 0), ==, 27);
      g_assert_cmpfloat(visual_radius(sb->visual, 0), ==, 0);
    } else {
      g_assert_cmpfloat(sa->font_size, ==, 31);
      g_assert_cmpfloat(sb->font_size, ==, 14);
    }
    g_assert_cmpuint(g_hash_table_size(a->locked), ==, 0);

    /* Changed/deleted targets fail atomically and retain the modal draft. */
    g_hash_table_remove_all(a->selection);
    selection_add(a, "race-a");
    selection_add(a, "race-b");
    if (paint)
      visual_dialog(a);
    else
      typography_dialog(a);
    op = find_edit_op(a, paint ? "Shape and paint" : "Text and fill");
    GtkWidget *win = op->dialog_win;
    control = paint ? ((VisualState *)op->user_data)->radius
                    : ((TypographyState *)op->user_data)->size;
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(control), 43);
    n = json_parse(paint ? "[{\"op\":\"delete\",\"id\":\"race-b\"}]"
                         : "[{\"op\":\"update\",\"id\":\"race-b\","
                           "\"changes\":{\"label\":\"External edit\"}}]", NULL);
    /* Simulate an external revision change underneath the modal. */
    g_assert_true(app_apply(a, json_node_get_array(n), "test", NULL));
    json_node_free(n);
    char *before = doc_serialize(a->doc, NULL);
    guint undo = a->doc->undo.length;
    click_button(find_button_by_label(win, "Apply"));
    char *after = doc_serialize(a->doc, NULL);
    g_assert_cmpstr(before, ==, after);
    g_assert_cmpuint(a->doc->undo.length, ==, undo);
    g_free(before);
    g_free(after);
    g_assert_true(gtk_widget_get_visible(win));
    g_assert_cmpfloat(gtk_spin_button_get_value(GTK_SPIN_BUTTON(control)), ==, 43);
    pump_gtk();
    GList *windows = gtk_window_list_toplevels();
    gboolean dismissed = FALSE;
    for (GList *l = windows; l; l = l->next)
      if (gtk_window_get_transient_for(GTK_WINDOW(l->data)) == GTK_WINDOW(win)) {
        gtk_window_close(GTK_WINDOW(l->data));
        dismissed = TRUE;
      }
    g_list_free(windows);
    g_assert_true(dismissed);
    wait_ui_op_count(a, 1);
    gtk_window_destroy(GTK_WINDOW(win));
    wait_ui_op_count(a, 0);
    g_assert_cmpuint(g_hash_table_size(a->locked), ==, 0);
  }
  app_refresh(a);
}

static void svg_clipboard_interactions(App *a) {
  JsonNode *reply = agent(
      a,
      "[{\"op\":\"create\",\"shape\":{\"id\":\"svg-ui-a\",\"type\":\"rounded\","
      "\"x\":-400,\"y\":-200,\"w\":120,\"h\":70,\"fill\":\"#2563eb\",\"label\":"
      "\"Copy\",\"text_color\":\"#ffffff\"}},{\"op\":\"create\",\"shape\":{"
      "\"id\":\"svg-ui-b\",\"type\":\"ellipse\",\"x\":-100,\"y\":-200,\"w\":70,"
      "\"h\":70,\"label\":\"Unselected\"}},{\"op\":\"create\",\"shape\":{"
      "\"id\":\"svg-ui-edge\",\"type\":\"arrow\",\"from\":\"svg-ui-a\",\"to\":"
      "\"svg-ui-b\",\"width\":4,\"label\":\"link\"}}]",
      NULL);
  g_assert_nonnull(reply);
  json_node_free(reply);
  clipboard_set_text_sync(a, "keep previous clipboard");
  g_hash_table_remove_all(a->selection);
  action(a, "copy-svg");
  char *text = clipboard_wait_text(a);
  g_assert_cmpstr(text, ==, "keep previous clipboard");
  g_free(text);
  selection_add(a, "svg-ui-a");
  selection_add(a, "svg-ui-edge");
  a->dragging = TRUE;
  copy_svg_selection(a);
  a->dragging = FALSE;
  text = clipboard_wait_text(a);
  g_assert_cmpstr(text, ==, "keep previous clipboard");
  g_free(text);
  char *before = doc_serialize(a->doc, NULL);
  double z = a->zoom, px = a->pan_x, py = a->pan_y;
  g_assert_true(
      press_key(a, GDK_KEY_C, GDK_CONTROL_MASK | GDK_SHIFT_MASK));
  char *after = doc_serialize(a->doc, NULL);
  g_assert_cmpstr(before, ==, after);
  g_free(before);
  g_free(after);
  g_assert_cmpfloat(a->zoom, ==, z);
  g_assert_cmpfloat(a->pan_x, ==, px);
  g_assert_cmpfloat(a->pan_y, ==, py);
  GBytes *data = clipboard_wait_mime(a, SVG_MIME);
  g_assert_nonnull(data);
  gsize length = g_bytes_get_size(data);
  g_assert_cmpuint(length, >, 0);
  g_assert_cmpuint(length, <=, LD_MAX_CLIPBOARD);
  text = clipboard_wait_text(a);
  g_assert_nonnull(strstr(text, "<svg"));
  g_assert_null(strstr(text, "<text"));
  g_assert_null(strstr(text, "<image"));
  g_assert_cmpuint(strlen(text), ==, length);
  g_assert_cmpmem(text, length, g_bytes_get_data(data, NULL), length);
  GBytes *plain = clipboard_wait_mime(a, "text/plain;charset=utf-8");
  g_assert_nonnull(plain);
  g_assert_cmpuint(g_bytes_get_size(plain), ==, length);
  g_assert_cmpmem(text, length, g_bytes_get_data(plain, NULL), length);
  g_bytes_unref(plain);
  const char *artifact = g_getenv("SIDESKETCH_SVG_COPY_UI_ARTIFACT");
  if (artifact)
    g_assert_true(g_file_set_contents(artifact, text, length, NULL));
  g_free(text);
  g_bytes_unref(data);
  data = clipboard_wait_mime(a, SHAPE_MIME);
  g_assert_nonnull(data);
  gsize nlen = 0;
  const char *ndata = g_bytes_get_data(data, &nlen);
  char *native = g_strndup(ndata, nlen);
  g_bytes_unref(data);
  JsonNode *packet = json_parse(native, NULL);
  g_free(native);
  g_assert_nonnull(packet);
  JsonArray *objects =
      json_object_get_array_member(json_node_get_object(packet), "objects");
  g_assert_cmpuint(json_array_get_length(objects), ==, 2);
  g_assert_cmpstr(jstr(json_array_get_object_element(objects, 0), "id", ""), ==,
                  "svg-ui-a");
  JsonObject *edge = json_array_get_object_element(objects, 1);
  g_assert_cmpstr(jstr(edge, "to", ""), ==, "svg-ui-b");
  double x = jnum(edge, "x", 0), y = jnum(edge, "y", 0), w = jnum(edge, "w", 0),
         h = jnum(edge, "h", 0);
  json_node_free(packet);
  guint count = a->doc->shapes->len;
  paste_selection(a);
  gint64 deadline = g_get_monotonic_time() + 2000000;
  while (a->doc->shapes->len == count && g_get_monotonic_time() < deadline)
    g_main_context_iteration(NULL, FALSE);
  g_assert_cmpuint(a->doc->shapes->len, ==, count + 2);
  Shape *pasted = a->doc->shapes->pdata[count + 1];
  g_assert_cmpstr(pasted->type, ==, "arrow");
  g_assert_cmpstr(pasted->from, !=, "svg-ui-a");
  g_assert_cmpstr(pasted->from, !=, "");
  g_assert_cmpstr(pasted->to, ==, "");
  g_assert_cmpfloat(pasted->x, ==, x + 24);
  g_assert_cmpfloat(pasted->y, ==, y + 24);
  g_assert_cmpfloat(pasted->w, ==, w);
  g_assert_cmpfloat(pasted->h, ==, h);
  g_assert_true(doc_undo(a->doc, FALSE, NULL));
  g_assert_cmpuint(a->doc->shapes->len, ==, count);
  /* Ordinary Ctrl+C remains native JSON, including after an SVG copy. */
  g_hash_table_remove_all(a->selection);
  selection_add(a, "svg-ui-a");
  g_assert_true(press_key(a, GDK_KEY_C, GDK_CONTROL_MASK));
  text = clipboard_wait_text(a);
  g_assert_nonnull(strstr(text, "\"sidesketch\""));
  g_assert_null(strstr(text, "<svg"));
  g_free(text);
  /* Stop before rendering if the native representation alone exceeds 4 MiB. */
  clipboard_set_text_sync(a, "keep previous clipboard");
  g_hash_table_remove_all(a->selection);
  char *long_label = g_strnfill(16384, 'x');
  for (guint i = 0; i < 270; i++) {
    Shape *s = shape_new("text", 0, 0, 100, 100);
    shape_string_set(&s->label, long_label);
    g_ptr_array_add(a->doc->shapes, s);
    selection_add(a, s->id);
  }
  g_free(long_label);
  copy_svg_selection(a);
  text = clipboard_wait_text(a);
  g_assert_cmpstr(text, ==, "keep previous clipboard");
  g_free(text);
  g_assert_nonnull(strstr(gtk_label_get_text(GTK_LABEL(a->status)), "4 MiB"));
  g_ptr_array_set_size(a->doc->shapes, count);
  g_hash_table_remove_all(a->selection);
  clipboard_clear_sync(a);
  app_changed(a, "human");
}
static void html_native_interactions(App *a) {
  JsonNode *objects = json_parse(
      "[{\"id\":\"html-ui-a\",\"_html_element\":\"#a\",\"type\":\"rounded\","
      "\"label\":\"Editable\",\"x\":2000,\"y\":2000,\"w\":160,\"h\":60},{"
      "\"id\":\"html-ui-b\",\"_html_element\":\"#b\",\"type\":\"text\","
      "\"label\":\"Native text\",\"x\":2000,\"y\":2080,\"w\":160,\"h\":40}]",
      NULL);
  HtmlPage *page = html_page_new("ui-page", "<html><body>UI test</body></html>",
                                 json_node_get_array(objects), 2000, 2000, 360,
                                 160, 96, NULL);
  g_assert_nonnull(page);
  g_assert_true(doc_apply_html(a->doc, page->id, page,
                               json_node_get_array(objects), "agent", FALSE,
                               NULL));
  app_changed(a, "agent");
  a->zoom = 1;
  a->pan_x = -1900;
  a->pan_y = -1900;
  a->snap = FALSE;
  g_hash_table_remove_all(a->selection);
  set_tool(a, "select");
  mouse(a, 2060, 2020, 1, 0);
  mouse(a, 2060, 2020, 3, 0);
  g_assert_cmpuint(g_hash_table_size(a->selection), ==, 1);
  g_assert_true(gtk_widget_get_visible(a->html_status));
  g_assert_cmpstr(gtk_menu_button_get_label(GTK_MENU_BUTTON(a->html_status)),
                  ==, "HTML page");
  drag(a, "select", 2060, 2020, 2080, 2030, 0);
  g_assert_true(
      ((HtmlPage *)g_hash_table_lookup(a->doc->html_pages, "ui-page"))->paused);
  g_assert_cmpstr(gtk_menu_button_get_label(GTK_MENU_BUTTON(a->html_status)),
                  ==, "HTML paused");
  action(a, "html-select");
  g_assert_cmpuint(g_hash_table_size(a->selection), ==, 2);
  action(a, "html-detach");
  g_assert_null(a->doc->html_pages);
  g_assert_nonnull(doc_find(a->doc, "html-ui-a"));
  g_assert_false(gtk_widget_get_visible(a->html_status));
  g_assert_true(doc_undo(a->doc, FALSE, NULL));
  g_assert_nonnull(a->doc->html_pages);
  g_assert_true(doc_undo(a->doc, TRUE, NULL));
  g_assert_null(a->doc->html_pages);
  app_changed(a, "human");
  html_page_unref(page);
  json_node_free(objects);
  app_fit(a);
}
typedef struct {
  const char *folder;
  guint attempts;
  guint settle;
  gboolean checked;
} SaveFolderCheck;
static gboolean check_save_folder(gpointer data) {
  SaveFolderCheck *check = data;
  g_assert_cmpuint(check->attempts++, <, 80);
  GList *windows = gtk_window_list_toplevels();
  for (GList *l = windows; l; l = l->next) {
    GtkWidget *w = l->data;
    if (!GTK_IS_WINDOW(w) || !gtk_widget_get_visible(w))
      continue;
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    GtkWidget *fc = find_type(w, GTK_TYPE_FILE_CHOOSER);
    if (fc) {
      GFile *gf = gtk_file_chooser_get_current_folder(GTK_FILE_CHOOSER(fc));
      char *folder = gf ? g_file_get_path(gf) : NULL;
      g_clear_object(&gf);
      G_GNUC_END_IGNORE_DEPRECATIONS
      gboolean matches = !g_strcmp0(folder, check->folder);
      g_free(folder);
      if (matches) {
        if (!gtk_widget_get_mapped(w) || check->settle++ < 6) {
          g_list_free(windows);
          return G_SOURCE_CONTINUE;
        }
        check->checked = TRUE;
        GtkWidget *cancel_btn = find_button_by_label(w, "Cancel");
        if (cancel_btn)
          click_button(cancel_btn);
        else
          gtk_window_close(GTK_WINDOW(w));
        g_list_free(windows);
        return G_SOURCE_REMOVE;
      }
      continue;
    }
    G_GNUC_END_IGNORE_DEPRECATIONS
  }
  g_list_free(windows);
  return G_SOURCE_CONTINUE;
}
static void test_save_folder(App *a) {
  const char *documents = g_get_user_special_dir(G_USER_DIRECTORY_DOCUMENTS);
  g_assert_nonnull(documents);
  /* run-ui.py isolates Documents as well as data/config directories. */
  g_assert_true(g_str_has_prefix(documents, "/tmp/ld-ui-test-"));
  char *folder = g_build_filename(documents, "SideSketch", NULL);
  SaveFolderCheck check = {.folder = folder};
  char *original = a->doc->path;
  g_timeout_add(25, check_save_folder, &check);
  action(a, "saveas");
  wait_until_flag(&check.checked);
  wait_until_transient_closed(a, NULL);
  g_assert_true(check.checked);
  g_assert_true(a->doc->path == original);
  g_assert_true(g_file_test(folder, G_FILE_TEST_IS_DIR));
  g_free(folder);
  folder = g_build_filename(g_get_user_data_dir(), "project", NULL);
  g_assert_cmpint(g_mkdir_with_parents(folder, 0700), ==, 0);
  a->doc->path = g_build_filename(folder, "drawing.ldv.json", NULL);
  check = (SaveFolderCheck){.folder = folder};
  g_timeout_add(25, check_save_folder, &check);
  action(a, "saveas");
  wait_until_flag(&check.checked);
  wait_until_transient_closed(a, NULL);
  g_assert_true(check.checked);
  g_free(a->doc->path);
  a->doc->path = original;
  g_free(folder);
}
typedef struct {
  App *app;
  gboolean painted;
} NavigationWait;
static void navigation_painted(GdkFrameClock *clock, gpointer data) {
  NavigationWait *wait = data;
  if (!wait->app->view_timer)
    wait->painted = TRUE;
}
static void wait_navigation(App *a) {
  gtk_widget_queue_draw(a->area);
  NavigationWait wait = {.app = a};
  GdkFrameClock *clock = gtk_widget_get_frame_clock(a->area);
  gulong handler = g_signal_connect(clock, "after-paint",
                                    G_CALLBACK(navigation_painted), &wait);
  gint64 deadline = g_get_monotonic_time() + 3000000;
  while ((!wait.painted || a->view_timer || a->raster_timer) &&
         g_get_monotonic_time() < deadline) {
    g_main_context_iteration(NULL, FALSE);
    g_usleep(1000);
  }
  g_signal_handler_disconnect(clock, handler);
  g_assert_true(wait.painted);
  g_assert_cmpuint(a->view_timer, ==, 0);
  g_assert_cmpuint(a->raster_timer, ==, 0);
}
static void check_navigation(App *a) {
  double old_zoom = a->zoom, old_x = a->pan_x, old_y = a->pan_y;
  zoom_at(a, 1, 400, 300);
  wait_navigation(a);
  /* No-op zooms do not create a new coarse interval. A burst moves the
   * deadline of one existing source, rather than allocating one per event. */
  zoom_at(a, a->zoom, 400, 300);
  g_assert_cmpuint(a->view_timer, ==, 0);
  app_navigation_changed(a);
  guint source = a->view_timer;
  gint64 deadline = g_source_get_ready_time(
      g_main_context_find_source_by_id(NULL, source));
  g_usleep(2000);
  app_navigation_changed(a);
  g_assert_cmpuint(a->view_timer, ==, source);
  g_assert_cmpint(g_source_get_ready_time(
      g_main_context_find_source_by_id(NULL, source)), >, deadline);
  wait_navigation(a);
  a->space = TRUE;
  a->panning = TRUE;
  app_navigation_changed(a);
  gtk_widget_queue_draw(a->area);
  wait_navigation(a);
  /* A stationary held pan must already have rebuilt a sharp viewport. */
  g_assert_true(a->panning);
  g_assert_cmpuint(scene_cache_bytes(a->scene), >=,
                   (gsize)a->width * a->height * 4);
  release_key(a, GDK_KEY_space, 0);
  g_assert_false(a->panning);
  g_assert_cmpuint(a->view_timer, ==, 0);
  wait_navigation(a);
  a->panning = TRUE;
  ui_input_focus_leave(a);
  g_assert_false(a->panning);
  g_assert_cmpuint(a->view_timer, ==, 0);
  wait_navigation(a);
  double wx = (400 - a->pan_x) / a->zoom;
  zoom_at(a, 0, 400, 300);
  g_assert_cmpfloat(a->zoom, ==, LD_MIN_ZOOM);
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(a->zoom_label)), ==, "0.001%");
  g_assert_cmpfloat_with_epsilon((400 - a->pan_x) / a->zoom, wx, 1e-5);
  wait_navigation(a);
  g_assert_cmpuint(scene_cache_bytes(a->scene), <=, LD_MAX_RASTER);
  zoom_at(a, 100, 400, 300);
  g_assert_cmpfloat(a->zoom, ==, LD_MAX_ZOOM);
  gtk_widget_set_visible(a->area, FALSE);
  g_assert_cmpuint(a->view_timer, ==, 0);
  g_assert_cmpuint(a->raster_timer, ==, 0);
  gtk_widget_set_visible(a->area, TRUE);
  wait_navigation(a);
  Doc *original = a->doc, *wide = doc_new("Wide navigation fixture");
  g_ptr_array_add(wide->shapes,
                  shape_new("rectangle", -900000, -900000, 100, 100));
  g_ptr_array_add(wide->shapes,
                  shape_new("rectangle", 900000, 900000, 100, 100));
  for (guint i = 0; i < 9998; i++)
    g_ptr_array_add(wide->shapes, shape_new("rectangle", (i % 100) * 1000,
                                            (i / 100) * 1000, 100, 100));
  a->doc = wide;
  app_fit(a);
  wait_navigation(a);
  g_assert_cmpuint(scene_cache_bytes(a->scene), <=, LD_MAX_RASTER);
  g_print("10k overview raster bytes: %zu\n", scene_cache_bytes(a->scene));
  g_assert_cmpfloat(a->zoom, <, .001);
  for (guint i = 0; i < wide->shapes->len; i++) {
    Shape *shape = g_ptr_array_index(wide->shapes, i);
    g_assert_cmpfloat(shape->x * a->zoom + a->pan_x, >=, 0);
    g_assert_cmpfloat(shape->y * a->zoom + a->pan_y, >=, 0);
    g_assert_cmpfloat((shape->x + shape->w) * a->zoom + a->pan_x, <=, a->width);
    g_assert_cmpfloat((shape->y + shape->h) * a->zoom + a->pan_y, <=,
                      a->height);
  }
  a->doc = original;
  a->zoom = old_zoom;
  a->pan_x = old_x;
  a->pan_y = old_y;
  app_refresh(a);
  wait_navigation(a);
  doc_free(wide);
}
static GtkWidget *insp_entry(App *a, const char *name) {
  GtkWidget *w = find_named_widget(ui_inspector_panel(a), name);
  g_assert_nonnull(w);
  return w;
}
static void cp3_properties_inspector(App *a) {
  g_print("CP3 Properties inspector tests\n");
  Doc *cp3 = doc_new("CP3 Properties");
  cp3->path = g_build_filename(g_get_user_data_dir(), "cp3-props.ldv.json", NULL);
  g_assert_true(switch_doc(a, cp3));
  ui_shell_on_window_allocate(a, 1320, 840);
  pump_gtk();

  /* Repeated open/close builds lazily and leaves no stale locks or errors. */
  ui_shell_set_properties(a, FALSE, TRUE);
  pump_gtk();
  g_assert_false(ui_shell_properties_visible(a));
  ui_shell_set_objects(a, FALSE, TRUE, FALSE);
  pump_gtk();

  /* No-selection canvas state: Grid and Snap toggles work without dirtying doc. */
  g_hash_table_remove_all(a->selection);
  app_refresh(a);
  ui_shell_set_properties(a, TRUE, TRUE);
  pump_gtk();
  g_assert_true(ui_shell_properties_visible(a));
  g_assert_true(ui_inspector_is_built(a));
  gboolean orig_grid = a->grid, orig_snap = a->snap;
  gboolean orig_dirty = a->doc->dirty;
  guint64 orig_rev = a->doc->rev;
  GtkWidget *grid_chk =
      find_accessible(ui_inspector_panel(a), "Property show grid");
  GtkWidget *snap_chk =
      find_accessible(ui_inspector_panel(a), "Property snap grid");
  g_assert_nonnull(grid_chk);
  g_assert_nonnull(snap_chk);
  gtk_check_button_set_active(GTK_CHECK_BUTTON(grid_chk), !orig_grid);
  gtk_check_button_set_active(GTK_CHECK_BUTTON(snap_chk), !orig_snap);
  pump_gtk();
  g_assert_cmpint(a->grid, ==, !orig_grid);
  g_assert_cmpint(a->snap, ==, !orig_snap);
  g_assert_cmpuint(a->doc->rev, ==, orig_rev);
  g_assert_cmpint(a->doc->dirty, ==, orig_dirty);
  gtk_check_button_set_active(GTK_CHECK_BUTTON(grid_chk), orig_grid);
  gtk_check_button_set_active(GTK_CHECK_BUTTON(snap_chk), orig_snap);
  pump_gtk();

  /* Create controlled fixtures covering frame+child, connector, pen, and multi-select. */
  GError *e = NULL;
  JsonNode *reply = agent(
      a,
      "[{\"op\":\"create\",\"shape\":{\"id\":\"cp3-frame\",\"type\":\"frame\","
      "\"label\":\"Login Frame\",\"x\":1800,\"y\":1200,\"w\":390,\"h\":844}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"cp3-child\",\"type\":\"rounded\","
      "\"screen\":\"cp3-frame\",\"label\":\"CTA\",\"x\":1840,\"y\":1280,\"w\":160,\"h\":48,"
      "\"stroke\":\"#83baff\",\"fill\":\"#1e293b\"}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"cp3-other\",\"type\":\"ellipse\","
      "\"label\":\"Badge\",\"x\":2060,\"y\":1280,\"w\":80,\"h\":80,"
      "\"stroke\":\"#79e3bd\",\"fill\":\"#0f172a\"}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"cp3-conn\",\"type\":\"arrow\","
      "\"from\":\"cp3-child\",\"to\":\"cp3-other\"}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"cp3-pen\",\"type\":\"pen\","
      "\"points\":[[1900,1500],[1940,1520],[1980,1510]]}}]",
      &e);
  g_assert_no_error(e);
  g_assert_nonnull(reply);
  json_node_free(reply);

  Shape *ch = doc_find(a->doc, "cp3-child");
  g_assert_nonnull(ch);
  g_hash_table_remove_all(a->selection);
  selection_add(a, "cp3-child");
  app_refresh(a);
  pump_gtk();

  /* Single selection: Enter commit + Undo/Redo on X, Radius, Fill opacity, Label. */
  GtkWidget *ex = insp_entry(a, "prop-x");
  GtkWidget *er = insp_entry(a, "prop-radius");
  GtkWidget *eo = insp_entry(a, "prop-opacity");
  GtkWidget *el = insp_entry(a, "prop-label");
  g_assert_true(gtk_widget_get_sensitive(ex));
  g_assert_cmpstr(gtk_editable_get_text(GTK_EDITABLE(el)), ==, "CTA");

  gtk_widget_grab_focus(ex);
  gtk_editable_set_text(GTK_EDITABLE(ex), "1860");
  g_signal_emit_by_name(ex, "activate");
  pump_gtk();
  g_assert_cmpfloat_with_epsilon(doc_find(a->doc, "cp3-child")->x, 1860.0,
                                 1e-6);
  g_assert_cmpstr(ui_inspector_error_text(a), ==, "");

  /* Undo and redo restore and re-apply. */
  guint64 rev_after_x = a->doc->rev;
  g_assert_true(doc_undo(a->doc, FALSE, &e));
  app_changed(a, "human");
  g_assert_cmpfloat_with_epsilon(doc_find(a->doc, "cp3-child")->x, 1840.0,
                                 1e-6);
  g_assert_true(doc_undo(a->doc, TRUE, &e));
  app_changed(a, "human");
  g_assert_cmpfloat_with_epsilon(doc_find(a->doc, "cp3-child")->x, 1860.0,
                                 1e-6);

  /* No-op Enter (same numeric value "1860.0") emits zero rev/undo churn. */
  guint undo_before_noop = a->doc->undo.length;
  rev_after_x = a->doc->rev;
  gtk_widget_grab_focus(ex);
  gtk_editable_set_text(GTK_EDITABLE(ex), "1860.0");
  g_signal_emit_by_name(ex, "activate");
  pump_gtk();
  g_assert_cmpuint(a->doc->rev, ==, rev_after_x);
  g_assert_cmpuint(a->doc->undo.length, ==, undo_before_noop);

  /* Blur (focus-out) commits dirty Radius and Opacity. */
  gtk_widget_grab_focus(er);
  gtk_editable_set_text(GTK_EDITABLE(er), "20");
  gtk_widget_grab_focus(eo);
  pump_gtk();
  g_assert_cmpfloat_with_epsilon(
      visual_radius(doc_find(a->doc, "cp3-child")->visual, 0), 20.0, 1e-6);

  gtk_editable_set_text(GTK_EDITABLE(eo), "65");
  gtk_widget_grab_focus(el);
  pump_gtk();
  g_assert_cmpfloat_with_epsilon(doc_find(a->doc, "cp3-child")->fill_opacity,
                                 0.65, 1e-4);

  /* Escape reverts focused dirty entry without revising the document. */
  guint64 rev_before_esc = a->doc->rev;
  gtk_widget_grab_focus(el);
  gtk_editable_set_text(GTK_EDITABLE(el), "Abandoned Label");
  g_assert_true(press_key(a, GDK_KEY_Escape, 0));
  pump_gtk();
  g_assert_cmpstr(gtk_editable_get_text(GTK_EDITABLE(el)), ==, "CTA");
  g_assert_cmpstr(doc_find(a->doc, "cp3-child")->label, ==, "CTA");
  g_assert_cmpuint(a->doc->rev, ==, rev_before_esc);

  /* Invalid input keeps focus, shows inline error, blocks Ctrl+S save; Ctrl+S
   * with valid dirty edit commits first AND saves. */
  GtkWidget *ew = insp_entry(a, "prop-w");
  char *saved_path = a->doc->path;
  char *cp3_tmp =
      g_build_filename(g_get_tmp_dir(), "sidesketch-cp3-insp.ldv.json", NULL);
  a->doc->path = cp3_tmp;
  double orig_w = doc_find(a->doc, "cp3-child")->w;
  guint64 rev_before_bad = a->doc->rev;
  gtk_widget_grab_focus(ew);
  gtk_editable_set_text(GTK_EDITABLE(ew), "-25");
  g_signal_emit_by_name(ew, "activate");
  pump_gtk();
  g_assert_cmpstr(ui_inspector_error_text(a), !=, "");
  g_assert_nonnull(gtk_window_get_focus(GTK_WINDOW(a->window)));
  g_assert_true(gtk_widget_is_ancestor(gtk_window_get_focus(GTK_WINDOW(a->window)), ew) ||
                gtk_window_get_focus(GTK_WINDOW(a->window)) == ew);
  g_assert_cmpfloat_with_epsilon(doc_find(a->doc, "cp3-child")->w, orig_w, 1e-6);
  g_assert_cmpuint(a->doc->rev, ==, rev_before_bad);

  g_assert_true(press_key(a, GDK_KEY_s, GDK_CONTROL_MASK));
  pump_gtk();
  g_assert_true(gtk_widget_is_ancestor(gtk_window_get_focus(GTK_WINDOW(a->window)), ew) ||
                gtk_window_get_focus(GTK_WINDOW(a->window)) == ew);
  g_assert_cmpuint(a->doc->rev, ==, rev_before_bad);

  gtk_editable_set_text(GTK_EDITABLE(ew), "210");
  g_assert_true(press_key(a, GDK_KEY_s, GDK_CONTROL_MASK));
  pump_gtk();
  g_assert_cmpfloat_with_epsilon(doc_find(a->doc, "cp3-child")->w, 210.0, 1e-6);
  g_assert_false(a->doc->dirty);
  g_unlink(cp3_tmp);
  g_free(cp3_tmp);
  a->doc->path = saved_path;

  /* Frame move preserves child relative offset; frame resize does not scale children. */
  Shape *fr = doc_find(a->doc, "cp3-frame");
  g_assert_nonnull(fr);
  ch = doc_find(a->doc, "cp3-child");
  double child_dx_before = ch->x - fr->x;
  double child_w_before = ch->w;
  g_hash_table_remove_all(a->selection);
  selection_add(a, "cp3-frame");
  app_refresh(a);
  pump_gtk();
  ex = insp_entry(a, "prop-x");
  ew = insp_entry(a, "prop-w");
  gtk_widget_grab_focus(ex);
  gtk_editable_set_text(GTK_EDITABLE(ex), "1850");
  g_signal_emit_by_name(ex, "activate");
  pump_gtk();
  fr = doc_find(a->doc, "cp3-frame");
  ch = doc_find(a->doc, "cp3-child");
  g_assert_cmpfloat_with_epsilon(fr->x, 1850.0, 1e-6);
  g_assert_cmpfloat_with_epsilon(ch->x - fr->x, child_dx_before, 1e-6);

  gtk_widget_grab_focus(ew);
  gtk_editable_set_text(GTK_EDITABLE(ew), "430");
  g_signal_emit_by_name(ew, "activate");
  pump_gtk();
  fr = doc_find(a->doc, "cp3-frame");
  ch = doc_find(a->doc, "cp3-child");
  g_assert_cmpfloat_with_epsilon(fr->w, 430.0, 1e-6);
  g_assert_cmpfloat_with_epsilon(ch->w, child_w_before, 1e-6);

  /* Read-only geometry for pen & arrow + connector routing buttons. */
  g_hash_table_remove_all(a->selection);
  selection_add(a, "cp3-pen");
  app_refresh(a);
  pump_gtk();
  g_assert_false(gtk_widget_get_sensitive(insp_entry(a, "prop-x")));
  g_assert_false(gtk_widget_get_sensitive(insp_entry(a, "prop-w")));

  g_hash_table_remove_all(a->selection);
  selection_add(a, "cp3-conn");
  app_refresh(a);
  pump_gtk();
  g_assert_false(gtk_widget_get_sensitive(insp_entry(a, "prop-x")));
  GtkWidget *elbow_btn =
      find_accessible(ui_inspector_panel(a), "Elbow routing");
  g_assert_nonnull(elbow_btn);
  click_button(elbow_btn);
  pump_gtk();
  g_assert_true(doc_find(a->doc, "cp3-conn")->elbow);

  /* Mixed multi-selection disables X/Y/W/H, keeps blanks, updates only edited Stroke. */
  ch = doc_find(a->doc, "cp3-child");
  Shape *other = doc_find(a->doc, "cp3-other");
  char *orig_child_fill = g_strdup(ch->fill);
  char *orig_other_fill = g_strdup(other->fill);
  g_hash_table_remove_all(a->selection);
  selection_add(a, "cp3-child");
  selection_add(a, "cp3-other");
  app_refresh(a);
  pump_gtk();
  g_assert_false(gtk_widget_get_sensitive(insp_entry(a, "prop-x")));
  g_assert_false(gtk_widget_get_sensitive(insp_entry(a, "prop-y")));
  g_assert_false(gtk_widget_get_sensitive(insp_entry(a, "prop-w")));
  g_assert_false(gtk_widget_get_sensitive(insp_entry(a, "prop-h")));
  GtkWidget *efill = insp_entry(a, "prop-fill");
  GtkWidget *estroke = insp_entry(a, "prop-stroke");
  g_assert_cmpstr(gtk_editable_get_text(GTK_EDITABLE(efill)), ==, "");
  g_assert_cmpstr(gtk_entry_get_placeholder_text(GTK_ENTRY(efill)), ==, "Mixed");
  gtk_widget_grab_focus(estroke);
  gtk_editable_set_text(GTK_EDITABLE(estroke), "#b5a4ff");
  g_signal_emit_by_name(estroke, "activate");
  pump_gtk();
  ch = doc_find(a->doc, "cp3-child");
  other = doc_find(a->doc, "cp3-other");
  g_assert_cmpstr(ch->stroke, ==, "#b5a4ff");
  g_assert_cmpstr(other->stroke, ==, "#b5a4ff");
  g_assert_cmpstr(ch->fill, ==, orig_child_fill);
  g_assert_cmpstr(other->fill, ==, orig_other_fill);
  g_free(orig_child_fill);
  g_free(orig_other_fill);

  /* Expected-revision live-agent conflict reloads without clobbering agent edit. */
  g_hash_table_remove_all(a->selection);
  selection_add(a, "cp3-child");
  app_refresh(a);
  pump_gtk();
  el = insp_entry(a, "prop-label");
  gtk_widget_grab_focus(el);
  gtk_editable_set_text(GTK_EDITABLE(el), "Stale Human Edit");
  char *ag_cmd = g_strdup_printf(
      "[{\"op\":\"update\",\"id\":\"cp3-child\",\"expected_revision\":%"
      G_GUINT64_FORMAT ",\"changes\":{\"label\":\"Agent Live\"}}]",
      doc_find(a->doc, "cp3-child")->rev);
  JsonNode *ag_up = agent(a, ag_cmd, &e);
  g_free(ag_cmd);
  g_assert_no_error(e);
  json_node_free(ag_up);
  g_signal_emit_by_name(el, "activate");
  pump_gtk();
  g_assert_cmpstr(doc_find(a->doc, "cp3-child")->label, ==, "Agent Live");
  g_assert_nonnull(strstr(ui_inspector_error_text(a), "Conflict: modified externally"));

  /* Selection switch while dirty cancels pending edit cleanly. */
  gtk_widget_grab_focus(el);
  gtk_editable_set_text(GTK_EDITABLE(el), "Abandoned On Switch");
  g_hash_table_remove_all(a->selection);
  selection_add(a, "cp3-other");
  app_refresh(a);
  pump_gtk();
  g_assert_cmpstr(doc_find(a->doc, "cp3-child")->label, ==, "Agent Live");
  g_assert_cmpstr(doc_find(a->doc, "cp3-other")->label, ==, "Badge");
  g_assert_cmpstr(gtk_editable_get_text(GTK_EDITABLE(el)), ==, "Badge");

  /* Modal, gesture, and Play gates disable inspector editing. */
  a->dragging = TRUE;
  app_refresh(a);
  g_assert_false(gtk_widget_is_sensitive(insp_entry(a, "prop-x")));
  a->dragging = FALSE;
  a->playing = TRUE;
  app_refresh(a);
  g_assert_false(gtk_widget_is_sensitive(insp_entry(a, "prop-x")));
  a->playing = FALSE;
  g_hash_table_add(a->locked, g_strdup("cp3-lock"));
  app_refresh(a);
  g_assert_false(gtk_widget_is_sensitive(insp_entry(a, "prop-x")));
  g_hash_table_remove(a->locked, "cp3-lock");
  app_refresh(a);
  g_assert_true(gtk_widget_is_sensitive(insp_entry(a, "prop-stroke")));

  /* Preserved modal dialogs (Shape and paint / Text and fill) reachable from inspector. */
  g_hash_table_remove_all(a->selection);
  selection_add(a, "cp3-child");
  app_refresh(a);
  pump_gtk();
  GtkWidget *paint_btn =
      find_accessible(ui_inspector_panel(a), "Shape and paint");
  g_assert_nonnull(paint_btn);
  g_timeout_add(50, set_visual, a);
  click_button(paint_btn);
  wait_until_unlocked(a);
  g_assert_true(visual_has_gradient(doc_find(a->doc, "cp3-child")->visual));
  GtkWidget *typo_btn =
      find_accessible(ui_inspector_panel(a), "Text and fill");
  g_assert_nonnull(typo_btn);
  g_timeout_add(50, set_typography, a);
  click_button(typo_btn);
  wait_until_unlocked(a);
  g_assert_cmpfloat_with_epsilon(doc_find(a->doc, "cp3-child")->font_size, 18.0,
                                 1e-6);

  /* Switching documents while an inspector field is dirty cancels cleanly. */
  el = insp_entry(a, "prop-label");
  gtk_widget_grab_focus(el);
  gtk_editable_set_text(GTK_EDITABLE(el), "Abandoned On Doc Switch");
  Doc *cp3_next = doc_new("CP3 Next Doc");
  cp3_next->path =
      g_build_filename(g_get_user_data_dir(), "cp3-next.ldv.json", NULL);
  g_assert_true(switch_doc(a, cp3_next));
  pump_gtk();
  g_assert_cmpstr(ui_inspector_error_text(a), ==, "");
  g_assert_cmpstr(gtk_editable_get_text(GTK_EDITABLE(insp_entry(a, "prop-label"))),
                  ==, "");

  for (int i = 0; i < 3; i++) {
    ui_shell_set_properties(a, FALSE, TRUE);
    pump_gtk();
    ui_shell_set_properties(a, TRUE, TRUE);
    pump_gtk();
  }
  ui_shell_set_properties(a, FALSE, TRUE);
  pump_gtk();
  g_assert_cmpuint(g_hash_table_size(a->locked), ==, 0);
}
static gboolean settings_prefers_dark(void) {
#if GTK_CHECK_VERSION(4, 20, 0)
  GtkInterfaceColorScheme scheme = GTK_INTERFACE_COLOR_SCHEME_UNSUPPORTED;
  g_object_get(gtk_settings_get_default(), "gtk-interface-color-scheme",
               &scheme, NULL);
  return scheme == GTK_INTERFACE_COLOR_SCHEME_DARK;
#else
  gboolean prefer_dark = FALSE;
  g_object_get(gtk_settings_get_default(), "gtk-application-prefer-dark-theme",
               &prefer_dark, NULL);
  return prefer_dark;
#endif
}

static void cp4_themes(App *a) {
  g_assert_cmpstr(ui_theme_name(a), ==, "dark");
  g_assert_false(ui_theme_is_light(a));
  g_assert_true(settings_prefers_dark());

  GError *err = NULL;
  JsonNode *n = agent(
      a,
      "[{\"op\":\"create\",\"shape\":{\"id\":\"cp4-fr\",\"type\":\"frame\","
      "\"x\":40,\"y\":40,\"w\":320,\"h\":220,\"label\":\"Login Screen\"}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"cp4-auto\",\"type\":\"text"
      "\",\"x\":70,\"y\":80,\"w\":180,\"h\":60,\"fill\":\"none\",\"stroke\":"
      "\"#83baff\",\"text_color\":\"auto\",\"font_size\":18,\"label\":\"Auto\","
      "\"screen\":\"cp4-fr\"}}]",
      &err);
  g_assert_no_error(err);
  g_assert_nonnull(n);
  json_node_free(n);
  g_assert_true(app_save(a));
  app_fit(a);
  pump_gtk();

  guint64 rev_before = a->doc->rev;
  gboolean dirty_before = a->doc->dirty;
  char *stroke_before = g_strdup(a->stroke);
  char *fill_before = g_strdup(a->fill);

  char *exp_before =
      g_build_filename(g_get_user_data_dir(), "cp4-export-before.png", NULL);
  char *exp_after =
      g_build_filename(g_get_user_data_dir(), "cp4-export-after.png", NULL);
  ExportOptions exp_opts = {
      .theme = "dark", .scale = 1, .background = "canvas"};
  g_assert_true(export_image_options(a->doc, exp_before, &exp_opts, NULL));

  /* Open Application menu and switch Appearance -> Light. */
  GtkWidget *menu_btn = ui_shell_app_menu_button(a);
  g_assert_nonnull(menu_btn);
  GtkPopover *pop = gtk_menu_button_get_popover(GTK_MENU_BUTTON(menu_btn));
  g_assert_nonnull(pop);
  menu_set_open(menu_btn, TRUE);
  pump_gtk();
  GtkWidget *light_btn = find_accessible(GTK_WIDGET(pop), "Light theme");
  g_assert_nonnull(light_btn);
  click_button(light_btn);
  menu_set_open(menu_btn, FALSE);
  pump_gtk();

  g_assert_cmpstr(ui_theme_name(a), ==, "light");
  g_assert_true(ui_theme_is_light(a));
  g_assert_false(settings_prefers_dark());
  g_assert_cmpuint(a->doc->rev, ==, rev_before);
  g_assert_true(a->doc->dirty == dirty_before);
  g_assert_cmpstr(a->stroke, ==, stroke_before);
  g_assert_cmpstr(a->fill, ==, fill_before);

  /* Verify settings.json persisted ui_theme = "light". */
  char *sdata = NULL;
  g_assert_true(g_file_get_contents(a->settings_path, &sdata, NULL, NULL));
  JsonNode *sn = json_parse(sdata, NULL);
  g_assert_nonnull(sn);
  g_assert_cmpstr(jstr(json_node_get_object(sn), "ui_theme", ""), ==, "light");
  json_node_free(sn);
  g_free(sdata);

  /* Open Properties, Play, and narrow viewport cleanly in Light mode. */
  g_hash_table_remove_all(a->selection);
  selection_add(a, "cp4-auto");
  ui_shell_set_properties(a, TRUE, TRUE);
  app_refresh(a);
  pump_gtk();
  cairo_surface_t *shot = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
                                                     a->width, a->height);
  cairo_t *cr = cairo_create(shot);
  draw_scene(GTK_DRAWING_AREA(a->area), cr, a->width, a->height, a);
  cairo_destroy(cr);
  cairo_surface_destroy(shot);

  g_assert_true(prototype_play(a));
  pump_gtk();
  g_assert_true(a->playing);
  cairo_surface_t *pshot = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
                                                      a->width, a->height);
  cairo_t *pcr = cairo_create(pshot);
  draw_scene(GTK_DRAWING_AREA(a->area), pcr, a->width, a->height, a);
  cairo_destroy(pcr);
  cairo_surface_destroy(pshot);
  prototype_exit(a);
  pump_gtk();
  g_assert_false(a->playing);

  ui_shell_on_window_allocate(a, 680, 760);
  pump_gtk();
  g_assert_true(ui_shell_properties_visible(a));
  ui_shell_set_properties(a, FALSE, TRUE);
  ui_shell_on_window_allocate(a, 1280, 800);
  pump_gtk();

  /* Switch back to Dark and confirm export output & document invariance. */
  menu_set_open(menu_btn, TRUE);
  pump_gtk();
  GtkWidget *dark_btn = find_accessible(GTK_WIDGET(pop), "Dark theme");
  g_assert_nonnull(dark_btn);
  click_button(dark_btn);
  menu_set_open(menu_btn, FALSE);
  pump_gtk();

  g_assert_cmpstr(ui_theme_name(a), ==, "dark");
  g_assert_false(ui_theme_is_light(a));
  g_assert_true(settings_prefers_dark());
  g_assert_cmpuint(a->doc->rev, ==, rev_before);
  g_assert_true(a->doc->dirty == dirty_before);

  g_assert_true(export_image_options(a->doc, exp_after, &exp_opts, NULL));
  gchar *b1 = NULL, *b2 = NULL;
  gsize l1 = 0, l2 = 0;
  g_assert_true(g_file_get_contents(exp_before, &b1, &l1, NULL));
  g_assert_true(g_file_get_contents(exp_after, &b2, &l2, NULL));
  g_assert_cmpuint(l1, ==, l2);
  g_assert_cmpmem(b1, l1, b2, l2);
  g_free(b1);
  g_free(b2);
  g_free(exp_before);
  g_free(exp_after);
  g_free(stroke_before);
  g_free(fill_before);
  g_hash_table_remove_all(a->selection);
  g_print("CP4 theme switching, persistence, and export invariance passed.\n");
}
typedef struct {
  const char *button_label;
  gboolean is_chooser;
  gboolean *wait_for;
  gboolean done;
  int attempts;
  int settle;
} DialogAuto;
static gboolean label_matches_text(const char *lbl, const char *text) {
  if (!lbl || !text)
    return FALSE;
  if (!strcmp(lbl, text))
    return TRUE;
  const char *a = lbl, *b = text;
  while (*a || *b) {
    if (*a == '_') {
      a++;
      continue;
    }
    if (*a != *b)
      return FALSE;
    a++;
    b++;
  }
  return TRUE;
}
static gboolean auto_respond_dialog(gpointer data) {
  DialogAuto *d = data;
  if (d->wait_for && !*d->wait_for)
    return G_SOURCE_CONTINUE;
  if (++d->attempts > 80)
    return G_SOURCE_REMOVE;
  GList *wins = gtk_window_list_toplevels();
  for (GList *l = wins; l; l = l->next) {
    GtkWidget *w = l->data;
    if (!GTK_IS_WINDOW(w) || !gtk_widget_get_visible(w) ||
        gtk_window_get_transient_for(GTK_WINDOW(w)) == NULL)
      continue;
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    gboolean has_chooser = find_type(w, GTK_TYPE_FILE_CHOOSER) != NULL;
    G_GNUC_END_IGNORE_DEPRECATIONS
    if (d->is_chooser != has_chooser)
      continue;
    if (d->is_chooser && (!gtk_widget_get_mapped(w) || d->settle++ < 6))
      continue;
    GtkWidget *btn =
        d->button_label ? find_button_by_label(w, d->button_label) : NULL;
    if (!btn)
      continue;
    d->done = TRUE;
    click_button(btn);
    g_list_free(wins);
    return G_SOURCE_REMOVE;
  }
  g_list_free(wins);
  return G_SOURCE_CONTINUE;
}
static guint count_list_rows(GtkWidget *root) {
  if (!root)
    return 0;
  guint count = 0;
  GQueue q = G_QUEUE_INIT;
  g_queue_push_tail(&q, root);
  while (!g_queue_is_empty(&q)) {
    GtkWidget *w = g_queue_pop_head(&q);
    if (GTK_IS_LIST_BOX_ROW(w) && gtk_widget_get_visible(w))
      count++;
    for (GtkWidget *c = gtk_widget_get_first_child(w); c;
         c = gtk_widget_get_next_sibling(c))
      g_queue_push_tail(&q, c);
  }
  return count;
}
static GtkWidget *find_button_by_label(GtkWidget *root, const char *text) {
  if (!root || !text)
    return NULL;
  GQueue q = G_QUEUE_INIT;
  g_queue_push_tail(&q, root);
  while (!g_queue_is_empty(&q)) {
    GtkWidget *w = g_queue_pop_head(&q);
    if (GTK_IS_BUTTON(w)) {
      const char *lbl = gtk_button_get_label(GTK_BUTTON(w));
      if (label_matches_text(lbl, text)) {
        g_queue_clear(&q);
        return w;
      }
      GtkWidget *child = gtk_button_get_child(GTK_BUTTON(w));
      if (GTK_IS_LABEL(child) &&
          label_matches_text(gtk_label_get_text(GTK_LABEL(child)), text)) {
        g_queue_clear(&q);
        return w;
      }
    }
    for (GtkWidget *c = gtk_widget_get_first_child(w); c;
         c = gtk_widget_get_next_sibling(c))
      g_queue_push_tail(&q, c);
  }
  return NULL;
}
static void cp5_home_and_recents(App *a) {
  char *orig_path = g_strdup(a->doc->path);
  /* 1. Camera preservation and chrome hiding across Editor <-> Home. */
  ui_shell_set_objects(a, TRUE, TRUE, FALSE);
  pump_gtk();
  g_assert_true(ui_shell_objects_visible(a));
  a->pan_x = -125.0;
  a->pan_y = -64.0;
  a->zoom = 1.75;

  action(a, "home");
  pump_gtk();
  g_assert_true(ui_start_is_visible(a));
  g_assert_false(ui_shell_objects_visible(a));
  g_assert_false(ui_shell_properties_visible(a));
  GtkWidget *ret = ui_shell_return_button(a);
  GtkWidget *home_theme = ui_shell_home_theme_button(a);
  g_assert_nonnull(ret);
  g_assert_nonnull(home_theme);
  g_assert_true(gtk_widget_get_visible(ret));
  g_assert_true(gtk_widget_get_visible(home_theme));

  /* Theme toggle on Home stays synchronized and leaves doc clean/camera ready. */
  gboolean was_light = ui_theme_is_light(a);
  click_button(home_theme);
  pump_gtk();
  g_assert_true(ui_theme_is_light(a) == !was_light);
  click_button(home_theme);
  pump_gtk();
  g_assert_true(ui_theme_is_light(a) == was_light);

  click_button(ret);
  pump_gtk();
  g_assert_false(ui_start_is_visible(a));
  g_assert_true(ui_shell_objects_visible(a));
  g_assert_cmpfloat_with_epsilon(a->pan_x, -125.0, 1e-6);
  g_assert_cmpfloat_with_epsilon(a->pan_y, -64.0, 1e-6);
  g_assert_cmpfloat_with_epsilon(a->zoom, 1.75, 1e-6);
  ui_shell_set_objects(a, FALSE, TRUE, FALSE);
  pump_gtk();

  /* 2. Discovery caps, symlink deduplication, search filter, non-destructive remove. */
  char *draw_dir = g_build_filename(g_get_user_data_dir(), LD_STORAGE_ID,
                                    "drawings", NULL);
  g_mkdir_with_parents(draw_dir, 0700);
  GPtrArray *created_files = g_ptr_array_new_with_free_func(g_free);
  for (int i = 0; i < 80; i++) {
    char *fp = g_strdup_printf("%s/cp5-disc-%02d.ldv.json", draw_dir, i);
    char *content = g_strdup_printf(
        "{\"version\":5,\"id\":\"cp5-%02d\",\"name\":\"CP5 Disc %02d\","
        "\"revision\":1,\"objects\":[]}\n",
        i, i);
    g_assert_true(g_file_set_contents(fp, content, -1, NULL));
    g_free(content);
    g_ptr_array_add(created_files, fp);
  }
  char *ext_dir = g_build_filename(g_get_user_data_dir(), "cp5-external", NULL);
  g_mkdir_with_parents(ext_dir, 0700);
  char *sym_path = g_build_filename(ext_dir, "alias-disc-00.ldv.json", NULL);
  unlink(sym_path);
  g_assert_cmpint(
      symlink(g_ptr_array_index(created_files, 0), sym_path), ==, 0);

  GPtrArray *seed_recents = g_ptr_array_new_with_free_func(g_free);
  g_ptr_array_add(seed_recents, g_strdup(orig_path));
  g_ptr_array_add(seed_recents, g_strdup(sym_path));
  for (int i = 0; i < 24; i++)
    g_ptr_array_add(seed_recents, g_strdup(g_ptr_array_index(created_files, i)));
  char *missing_path = g_build_filename(ext_dir, "cp5-missing.ldv.json", NULL);
  unlink(missing_path);
  g_ptr_array_add(seed_recents, g_strdup(missing_path));
  ui_start_set_recent_paths(a, seed_recents);
  g_ptr_array_unref(seed_recents);
  g_assert_cmpuint(ui_start_recent_paths(a)->len, <=, 20);

  /* Inject missing_path directly at head so remove test can exercise it. */
  GPtrArray *with_missing = g_ptr_array_new_with_free_func(g_free);
  g_ptr_array_add(with_missing, g_strdup(missing_path));
  for (int i = 0; i < 19; i++)
    g_ptr_array_add(with_missing, g_strdup(g_ptr_array_index(created_files, i)));
  ui_start_set_recent_paths(a, with_missing);
  g_ptr_array_unref(with_missing);
  ui_start_record_recent(a, g_ptr_array_index(created_files, 1));

  action(a, "home");
  guint peak_queued = 0, peak_cands = 0;
  for (int i = 0; i < 400 && ui_start_has_discovery_pending(a); i++) {
    guint q = 0, c = 0;
    ui_start_discovery_counts(a, &q, &c);
    peak_queued = MAX(peak_queued, q);
    peak_cands = MAX(peak_cands, c);
    g_assert_cmpuint(q, <=, 50);
    g_assert_cmpuint(c, <=, 50);
    g_main_context_iteration(NULL, FALSE);
  }
  pump_gtk();
  g_assert_false(ui_start_has_discovery_pending(a));
  g_assert_cmpuint(peak_queued, <=, 50);
  g_assert_cmpuint(peak_cands, <=, 50);

  GtkWidget *home_root = gtk_widget_get_parent(ui_start_search_entry(a));
  while (home_root && !GTK_IS_STACK(gtk_widget_get_parent(home_root)))
    home_root = gtk_widget_get_parent(home_root);
  g_assert_nonnull(home_root);
  guint total_rows = count_list_rows(home_root);
  g_assert_cmpuint(total_rows, >, 0);
  g_assert_cmpuint(total_rows, <=, 50);

  /* Verify symlink dedup + non-destructive Remove button & persistence. */
  GtkWidget *rem_btn = find_button_by_label(home_root, "×");
  g_assert_nonnull(rem_btn);
  click_button(rem_btn);
  pump_gtk();
  const char *real0 = g_ptr_array_index(created_files, 0);
  const char *removed1 = g_ptr_array_index(created_files, 1);
  ui_start_remove_recent(a, removed1);
  g_assert_true(g_file_test(real0, G_FILE_TEST_EXISTS));
  g_assert_true(g_file_test(removed1, G_FILE_TEST_EXISTS));
  pump_gtk();

  /* Reopening Home must keep the removed drawing excluded even though it is on disk. */
  ui_start_show_editor(a, FALSE);
  pump_gtk();
  action(a, "home");
  for (int i = 0; i < 400 && ui_start_has_discovery_pending(a); i++)
    g_main_context_iteration(NULL, FALSE);
  pump_gtk();
  g_assert_false(ui_start_has_discovery_pending(a));
  GtkWidget *search_check = ui_start_search_entry(a);
  gtk_editable_set_text(GTK_EDITABLE(search_check), "CP5 Disc 01");
  pump_gtk();
  g_assert_cmpuint(count_list_rows(home_root), ==, 0);
  gtk_editable_set_text(GTK_EDITABLE(search_check), "");
  pump_gtk();
  char *sjson = NULL;
  g_assert_true(g_file_get_contents(a->settings_path, &sjson, NULL, NULL));
  g_assert_nonnull(strstr(sjson, "removed_recent_paths"));
  g_assert_nonnull(strstr(sjson, "cp5-disc-01.ldv.json"));
  g_free(sjson);
  ui_start_unremove_recent(a, removed1);
  ui_start_unremove_recent(a, real0);

  /* In-memory search filters rows without re-reading disk. */
  GtkWidget *search = ui_start_search_entry(a);
  gtk_editable_set_text(GTK_EDITABLE(search), "CP5 Disc 12");
  pump_gtk();
  guint filtered_rows = count_list_rows(home_root);
  g_assert_cmpuint(filtered_rows, ==, 1);
  gtk_editable_set_text(GTK_EDITABLE(search), "");
  pump_gtk();
  g_assert_cmpuint(count_list_rows(home_root), >=, filtered_rows);

  /* 3. Templates popover creates 390x844 Phone wireframe cleanly. */
  GtkWidget *tmpl_btn = ui_start_templates_button(a);
  g_assert_nonnull(tmpl_btn);
  menu_set_open(tmpl_btn, TRUE);
  pump_gtk();
  GtkPopover *tpop = gtk_menu_button_get_popover(GTK_MENU_BUTTON(tmpl_btn));
  g_assert_nonnull(tpop);
  GtkWidget *phone_btn = find_button_by_label(GTK_WIDGET(tpop),
                                              "Phone frame (390 × 844)");
  g_assert_nonnull(phone_btn);
  click_button(phone_btn);
  pump_gtk();
  g_assert_false(ui_start_is_visible(a));
  g_assert_cmpuint(a->doc->shapes->len, ==, 1);
  Shape *fr = g_ptr_array_index(a->doc->shapes, 0);
  g_assert_true(shape_is_frame(fr));
  g_assert_cmpfloat_with_epsilon(fr->w, 390.0, 1e-6);
  g_assert_cmpfloat_with_epsilon(fr->h, 844.0, 1e-6);

  /* 4. Corrupt primary + valid .bak recovery via Home Recover button. */
  char *rec_path = g_build_filename(ext_dir, "cp5-recover.ldv.json", NULL);
  char *rec_bak = g_strconcat(rec_path, ".bak", NULL);
  g_assert_true(g_file_set_contents(rec_path, "{broken json", -1, NULL));
  g_assert_true(g_file_set_contents(
      rec_bak,
      "{\"version\":5,\"id\":\"cp5-rec\",\"name\":\"Recovered Doc\","
      "\"revision\":2,\"objects\":[{\"id\":\"r1\",\"type\":\"rectangle\","
      "\"x\":10,\"y\":20,\"w\":120,\"h\":80}]}\n",
      -1, NULL));
  action(a, "home");
  pump_gtk();
  DialogAuto rec_info = {.button_label = "Choose drawing…",
                         .is_chooser = FALSE};
  DialogAuto pick_cancel = {.button_label = "Cancel",
                            .is_chooser = TRUE,
                            .wait_for = &rec_info.done};
  g_timeout_add(20, auto_respond_dialog, &rec_info);
  g_timeout_add(40, auto_respond_dialog, &pick_cancel);
  click_button(ui_start_recover_button(a));
  wait_until_flag(&rec_info.done);
  wait_until_flag(&pick_cancel.done);
  wait_until_transient_closed(a, NULL);

  DialogAuto rec_confirm = {.button_label = "Recover", .is_chooser = FALSE};
  g_timeout_add(20, auto_respond_dialog, &rec_confirm);
  open_doc(a, rec_path);
  wait_until_flag(&rec_confirm.done);
  wait_until_transient_closed(a, NULL);
  g_assert_false(ui_start_is_visible(a));
  g_assert_cmpstr(a->doc->name, ==, "Recovered Doc");
  g_assert_cmpuint(a->doc->shapes->len, ==, 1);

  /* 5. Dirty retention and save-failure safety before switching away. */
  a->doc->dirty = TRUE;
  g_free(a->doc->name);
  a->doc->name = g_strdup("Dirty Before Switch");
  open_doc(a, orig_path);
  pump_gtk();
  g_assert_cmpstr(a->doc->path, ==, orig_path);
  Doc *check_rec = doc_new("tmp");
  g_assert_true(doc_load(check_rec, rec_path, NULL));
  g_assert_cmpstr(check_rec->name, ==, "Dirty Before Switch");
  doc_free(check_rec);

  char *saved_path = a->doc->path;
  a->doc->path = g_strdup("/proc/sidesketch-unwritable.ldv.json");
  a->doc->dirty = TRUE;
  g_test_expect_message(G_LOG_DOMAIN, G_LOG_LEVEL_WARNING, "Save:*");
  g_assert_false(app_save(a));
  g_test_assert_expected_messages();
  g_assert_true(a->save_failed);
  g_assert_true(a->doc->dirty);

  /* Save failure must stay visible on Home AND when interface is hidden. */
  ui_start_show(a, FALSE);
  pump_gtk();
  GtkWidget *home_badge = ui_shell_save_badge(a);
  g_assert_nonnull(home_badge);
  g_assert_true(gtk_widget_get_visible(home_badge));
  g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(home_badge)), ==, "SAVE FAILED");
  g_assert_true(gtk_widget_has_css_class(home_badge, "error"));

  ui_start_show_editor(a, FALSE);
  ui_shell_set_interface_hidden(a, TRUE);
  pump_gtk();
  GtkWidget *restore_btn = ui_shell_restore_button(a);
  g_assert_nonnull(restore_btn);
  g_assert_true(gtk_widget_get_visible(restore_btn));
  g_assert_true(gtk_widget_has_css_class(restore_btn, "error"));
  g_assert_nonnull(strstr(gtk_button_get_label(GTK_BUTTON(restore_btn)),
                          "SAVE FAILED"));

  g_free(a->doc->path);
  a->doc->path = saved_path;
  a->save_failed = FALSE;
  g_assert_true(app_save(a));
  g_assert_false(a->doc->dirty);
  pump_gtk();
  g_assert_false(gtk_widget_has_css_class(restore_btn, "error"));
  g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(restore_btn)), ==,
                  "Show interface · Tab");
  ui_shell_set_interface_hidden(a, FALSE);
  pump_gtk();

  /* Labeled pen and vector shapes expose Typography controls while keeping X/Y/W/H read-only. */
  JsonNode *pv_node = json_parse(
      "[{\"op\":\"create\",\"shape\":{\"id\":\"ui-pen-typo\",\"type\":\"pen\","
      "\"x\":20,\"y\":20,\"w\":90,\"h\":50,\"points\":[[20,20],[110,70]],"
      "\"label\":\"Pen label\",\"font_size\":19}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"ui-vec-typo\",\"type\":\"vector\","
      "\"x\":140,\"y\":20,\"w\":48,\"h\":48,"
      "\"vector\":{\"view_box\":[0,0,24,24],\"paths\":[{\"stroke\":\"#222222\","
      "\"stroke_width\":2,\"commands\":[[\"M\",4,4],[\"L\",20,20]]}]}}}]",
      NULL);
  g_assert_true(app_apply(a, json_node_get_array(pv_node), "review", NULL));
  json_node_free(pv_node);
  const char *pv_ids[2] = {"ui-pen-typo", "ui-vec-typo"};
  for (int i = 0; i < 2; i++) {
    g_hash_table_remove_all(a->selection);
    selection_add(a, pv_ids[i]);
    ui_shell_set_properties(a, TRUE, TRUE);
    app_refresh(a);
    pump_gtk();
    GtkWidget *panel = ui_inspector_panel(a);
    g_assert_true(gtk_widget_get_visible(find_named_widget(panel, "prop-label")));
    g_assert_true(gtk_widget_get_visible(find_named_widget(panel, "prop-font")));
    g_assert_true(
        gtk_widget_get_visible(find_named_widget(panel, "prop-font-size")));
    g_assert_nonnull(find_accessible(panel, "Text and fill"));
    g_assert_true(
        gtk_widget_get_visible(find_accessible(panel, "Text and fill")));
    g_assert_false(
        gtk_widget_get_sensitive(find_named_widget(panel, "prop-x")));
  }
  ui_shell_set_properties(a, FALSE, TRUE);
  g_hash_table_remove_all(a->selection);
  selection_add(a, "ui-pen-typo");
  selection_add(a, "ui-vec-typo");
  delete_selection(a);
  pump_gtk();
  ui_start_set_pref(a, TRUE);

  unlink(sym_path);
  unlink(rec_path);
  unlink(rec_bak);
  for (guint i = 0; i < created_files->len; i++)
    unlink(g_ptr_array_index(created_files, i));
  rmdir(ext_dir);
  g_ptr_array_unref(created_files);
  g_free(sym_path);
  g_free(missing_path);
  g_free(rec_path);
  g_free(rec_bak);
  g_free(ext_dir);
  g_free(draw_dir);
  g_free(orig_path);
  g_print("CP5 Home, recents, templates, recovery, and dirty safety passed.\n");
}
static void wait_fullscreen_state(App *a, gboolean want_fs) {
  GtkWindow *win = GTK_WINDOW(a->window);
  gint64 deadline = g_get_monotonic_time() + 3000000;
  while (gtk_window_is_fullscreen(win) != want_fs &&
         g_get_monotonic_time() < deadline) {
    if (!g_main_context_iteration(NULL, FALSE))
      g_usleep(1000);
  }
  g_assert_true(gtk_window_is_fullscreen(win) == want_fs);
  pump_gtk();
  ui_shell_flush_layout(a);
  pump_gtk();
}

static void assert_header_usable(App *a, gboolean expect_visible) {
  GtkWidget *hdr = a->title_label;
  g_assert_nonnull(hdr);
  g_assert_true(gtk_widget_get_visible(hdr) == expect_visible);
  if (expect_visible)
    g_assert_true(gtk_widget_get_child_visible(hdr));
  g_assert_true(gtk_widget_get_mapped(hdr) == expect_visible);
  GtkWidget *titlebar = gtk_window_get_titlebar(GTK_WINDOW(a->window));
  g_assert_nonnull(titlebar);
  g_assert_cmpint(gtk_widget_get_height(titlebar), ==, 0);
  g_assert_true(gtk_window_get_resizable(GTK_WINDOW(a->window)));
  if (!expect_visible)
    return;

  /* Mapping precedes the frame that allocates a newly revealed header. Wait
   * for that frame, keeping the original geometry assertions below intact. */
  gint64 allocation_deadline = g_get_monotonic_time() + 1000000;
  while ((gtk_widget_get_width(hdr) <= 200 ||
          gtk_widget_get_height(hdr) < 32) &&
         g_get_monotonic_time() < allocation_deadline) {
    if (!g_main_context_iteration(NULL, FALSE))
      g_usleep(1000);
  }
  int hw = gtk_widget_get_width(hdr);
  int hh = gtk_widget_get_height(hdr);
  g_assert_cmpint(hw, >, 200);
  g_assert_cmpint(hh, >=, 32);

  graphene_rect_t hb = {0}, ab = {0};
  g_assert_true(gtk_widget_compute_bounds(hdr, a->window, &hb));
  g_assert_cmpfloat(hb.size.width, >, 200.0f);
  g_assert_cmpfloat(hb.size.height, >=, 32.0f);
  g_assert_cmpfloat(hb.origin.y, >=, -0.5f);

  if (!ui_start_is_visible(a)) {
    g_assert_true(gtk_widget_compute_bounds(a->area, a->window, &ab));
    g_assert_cmpfloat(ab.origin.y, >=, hb.origin.y + hb.size.height - 1.0f);
  }

  /* Verify header retains internal GtkWindowHandle for CSD dragging and has an
   * unobscured pick target in its empty center area. */
  g_assert_nonnull(find_type(hdr, GTK_TYPE_WINDOW_HANDLE));
  GtkWidget *picked =
      gtk_widget_pick(hdr, hw * 0.5, hh * 0.5, GTK_PICK_DEFAULT);
  g_assert_nonnull(picked);
  g_assert_true(picked == hdr || gtk_widget_is_ancestor(picked, hdr));
  g_assert_null(gtk_widget_get_ancestor(picked, GTK_TYPE_BUTTON));
}

static void assert_window_buttons_configured(App *a) {
  char *layout = NULL;
  g_object_get(gtk_settings_get_default(), "gtk-decoration-layout", &layout,
               NULL);
  g_assert_nonnull(find_accessible(a->title_label, "Close"));
  if (layout && strstr(layout, "minimize"))
    g_assert_nonnull(find_accessible(a->title_label, "Minimize"));
  if (layout && strstr(layout, "maximize"))
    g_assert_nonnull(find_accessible(a->title_label, "Maximize or restore"));
  g_free(layout);
}

static void assert_popover_opens_unobscured(App *a, GtkWidget *btn) {
  g_assert_nonnull(btn);
  g_assert_true(gtk_widget_get_visible(btn));
  g_assert_true(gtk_widget_get_child_visible(btn));
  g_assert_true(gtk_widget_get_mapped(btn));
  graphene_rect_t bb = {0};
  g_assert_true(gtk_widget_compute_bounds(btn, a->window, &bb));
  g_assert_cmpfloat(bb.size.width, >, 8.0f);
  g_assert_cmpfloat(bb.size.height, >, 8.0f);
  GtkWidget *picked = gtk_widget_pick(a->window, bb.origin.x + bb.size.width * 0.5,
                                      bb.origin.y + bb.size.height * 0.5,
                                      GTK_PICK_DEFAULT);
  g_assert_nonnull(picked);
  g_assert_true(picked == btn || gtk_widget_is_ancestor(picked, btn));

  menu_set_open(btn, TRUE);
  pump_gtk();
  GtkWidget *pop =
      GTK_WIDGET(gtk_menu_button_get_popover(GTK_MENU_BUTTON(btn)));
  g_assert_nonnull(pop);
  g_assert_true(gtk_widget_get_mapped(pop));
  menu_set_open(btn, FALSE);
  pump_gtk();
  g_assert_false(gtk_widget_get_mapped(pop));
}

static void cp4_card_stack_native_ui(App *a);
static void cp6_shared_header_native_ui(App *a);

static void cp6_fullscreen_toolbar(App *a) {
  GtkWindow *win = GTK_WINDOW(a->window);
  ui_start_show_editor(a, FALSE);
  ui_shell_set_interface_hidden(a, FALSE);
  ui_shell_set_objects(a, FALSE, TRUE, FALSE);
  ui_shell_set_properties(a, FALSE, TRUE);
  pump_gtk();

  assert_header_usable(a, TRUE);
  assert_window_buttons_configured(a);

  /* Repeated half-screen -> fullscreen -> half-screen -> fullscreen cycles. */
  gtk_window_fullscreen(win);
  wait_fullscreen_state(a, TRUE);
  g_assert_false(ui_shell_interface_hidden(a));
  assert_header_usable(a, TRUE);

  gtk_window_unfullscreen(win);
  wait_fullscreen_state(a, FALSE);
  g_assert_false(ui_shell_interface_hidden(a));
  assert_header_usable(a, TRUE);

  gtk_window_fullscreen(win);
  wait_fullscreen_state(a, TRUE);
  g_assert_false(ui_shell_interface_hidden(a));
  assert_header_usable(a, TRUE);
  g_assert_cmpint(gtk_widget_get_width(a->title_label), >=, a->width - 32);

  /* Header and dock menus open cleanly through visible fullscreen controls. */
  assert_popover_opens_unobscured(a, ui_shell_app_menu_button(a));
  assert_popover_opens_unobscured(a, find_accessible(a->window, "Screens"));
  assert_popover_opens_unobscured(a, ui_shell_more_button(a));

  /* Objects and Properties toggles work in fullscreen and preserve camera
   * world center & zoom across panel allocation changes. */
  double zoom_before = a->zoom;
  double cx_before = (a->width * 0.5 - a->pan_x) / a->zoom;
  double cy_before = (a->height * 0.5 - a->pan_y) / a->zoom;

  click_button(ui_shell_objects_button(a));
  pump_gtk();
  ui_shell_flush_layout(a);
  pump_gtk();
  g_assert_true(ui_shell_objects_visible(a));
  assert_header_usable(a, TRUE);

  click_button(ui_shell_properties_button(a));
  pump_gtk();
  ui_shell_flush_layout(a);
  pump_gtk();
  g_assert_true(ui_shell_properties_visible(a));
  assert_header_usable(a, TRUE);

  double cx_after = (a->width * 0.5 - a->pan_x) / a->zoom;
  double cy_after = (a->height * 0.5 - a->pan_y) / a->zoom;
  g_assert_cmpfloat_with_epsilon(a->zoom, zoom_before, 1e-6);
  g_assert_cmpfloat(fabs(cx_after - cx_before), <=, 2.0 / a->zoom);
  g_assert_cmpfloat(fabs(cy_after - cy_before), <=, 2.0 / a->zoom);

  /* Play enter/exit in fullscreen preserves header & restores panels/camera. */
  g_assert_true(prototype_play(a));
  pump_gtk();
  g_assert_true(a->playing);
  assert_header_usable(a, TRUE);
  prototype_exit(a);
  pump_gtk();
  g_assert_false(a->playing);
  assert_header_usable(a, TRUE);
  g_assert_true(ui_shell_objects_visible(a));
  g_assert_true(ui_shell_properties_visible(a));

  /* Home <-> Editor transitions in fullscreen keep the single header mapped. */
  action(a, "home");
  pump_gtk();
  g_assert_true(ui_start_is_visible(a));
  assert_header_usable(a, TRUE);
  g_assert_true(gtk_widget_get_mapped(ui_shell_return_button(a)));
  g_assert_true(gtk_widget_get_mapped(ui_shell_home_theme_button(a)));
  click_button(ui_shell_return_button(a));
  pump_gtk();
  g_assert_false(ui_start_is_visible(a));
  assert_header_usable(a, TRUE);

  /* Deliberate Hide interface / restore in fullscreen, and preserve
   * interface_hidden across fullscreen transitions. */
  gtk_widget_grab_focus(a->area);
  pump_gtk();
  g_assert_true(press_key(a, GDK_KEY_Tab, 0));
  pump_gtk();
  g_assert_true(ui_shell_interface_hidden(a));
  assert_header_usable(a, FALSE);
  g_assert_true(gtk_widget_get_mapped(ui_shell_restore_button(a)));

  gtk_window_unfullscreen(win);
  wait_fullscreen_state(a, FALSE);
  g_assert_true(ui_shell_interface_hidden(a));
  assert_header_usable(a, FALSE);

  gtk_window_fullscreen(win);
  wait_fullscreen_state(a, TRUE);
  g_assert_true(ui_shell_interface_hidden(a));
  assert_header_usable(a, FALSE);

  click_button(ui_shell_restore_button(a));
  pump_gtk();
  ui_shell_flush_layout(a);
  gint64 restore_deadline = g_get_monotonic_time() + 1000000;
  while (gtk_widget_get_width(a->title_label) <= 0 &&
         g_get_monotonic_time() < restore_deadline) {
    if (!g_main_context_iteration(NULL, FALSE))
      g_usleep(1000);
  }
  pump_gtk();
  g_assert_false(ui_shell_interface_hidden(a));
  assert_header_usable(a, TRUE);

  /* Cleanly restore half-screen state for downstream teardown test. */
  ui_shell_set_objects(a, FALSE, TRUE, FALSE);
  ui_shell_set_properties(a, FALSE, TRUE);
  gtk_window_unfullscreen(win);
  wait_fullscreen_state(a, FALSE);
  assert_header_usable(a, TRUE);
  g_print("CP6 fullscreen toolbar visibility and interactions passed.\n");
}
typedef struct {
  const char *folder;
  const char *filename;
  gboolean cancel;
  gboolean configured;
  guint attempts;
  guint settle;
  gboolean done;
} SaveAsChooserAuto;
static gboolean respond_save_as_chooser(gpointer data) {
  SaveAsChooserAuto *r = data;
  g_assert_cmpuint(r->attempts++, <, 120);
  GList *windows = gtk_window_list_toplevels();
  for (GList *l = windows; l; l = l->next) {
    GtkWidget *w = l->data;
    if (!GTK_IS_WINDOW(w) || !gtk_widget_get_visible(w) ||
        gtk_window_get_transient_for(GTK_WINDOW(w)) == NULL)
      continue;
    GtkWidget *fc = NULL;
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    fc = find_type(w, GTK_TYPE_FILE_CHOOSER);
    G_GNUC_END_IGNORE_DEPRECATIONS
    if (!fc)
      continue;
    if (!gtk_widget_get_mapped(w) || r->settle++ < 4) {
      g_list_free(windows);
      return G_SOURCE_CONTINUE;
    }
    if (r->cancel) {
      r->done = TRUE;
      GtkWidget *cancel_btn = find_button_by_label(w, "Cancel");
      if (cancel_btn)
        click_button(cancel_btn);
      else
        gtk_window_close(GTK_WINDOW(w));
      g_list_free(windows);
      return G_SOURCE_REMOVE;
    }
    if (!r->configured) {
      G_GNUC_BEGIN_IGNORE_DEPRECATIONS
      if (r->folder && *r->folder) {
        GFile *gf = g_file_new_for_path(r->folder);
        gtk_file_chooser_set_current_folder(GTK_FILE_CHOOSER(fc), gf, NULL);
        g_object_unref(gf);
      }
      if (r->filename && *r->filename)
        gtk_file_chooser_set_current_name(GTK_FILE_CHOOSER(fc), r->filename);
      G_GNUC_END_IGNORE_DEPRECATIONS
      r->configured = TRUE;
      g_list_free(windows);
      return G_SOURCE_CONTINUE;
    }
    GtkWidget *save_btn = find_button_by_label(w, "Save");
    g_assert_nonnull(save_btn);
    r->done = TRUE;
    click_button(save_btn);
    g_list_free(windows);
    return G_SOURCE_REMOVE;
  }
  g_list_free(windows);
  return G_SOURCE_CONTINUE;
}
static void run_save_as_action(App *a, const char *act, const char *folder,
                               const char *filename, gboolean cancel) {
  SaveAsChooserAuto resp = {
      .folder = folder, .filename = filename, .cancel = cancel};
  g_timeout_add(25, respond_save_as_chooser, &resp);
  action(a, act);
  wait_until_flag(&resp.done);
  wait_until_transient_closed(a, NULL);
  pump_gtk();
}
static gboolean ptr_array_has_path(const GPtrArray *arr, const char *path) {
  if (!arr || !path)
    return FALSE;
  for (guint i = 0; i < arr->len; i++) {
    const char *cur = g_ptr_array_index(arr, i);
    if (!g_strcmp0(cur, path) || same_doc_path(cur, path))
      return TRUE;
  }
  return FALSE;
}
static gboolean widget_has_label_text(GtkWidget *root, const char *text) {
  if (GTK_IS_LABEL(root) && strstr(gtk_label_get_text(GTK_LABEL(root)), text))
    return TRUE;
  for (GtkWidget *child = gtk_widget_get_first_child(root); child;
       child = gtk_widget_get_next_sibling(child))
    if (widget_has_label_text(child, text))
      return TRUE;
  return FALSE;
}

static void assert_draft_cleanup_details(App *a, const char *text) {
  gint64 deadline = g_get_monotonic_time() + 3000000;
  gboolean found = FALSE;
  while (!found && g_get_monotonic_time() < deadline) {
    pump_gtk();
    GList *windows = gtk_window_list_toplevels();
    for (GList *l = windows; l; l = l->next) {
      GtkWidget *w = l->data;
      if (GTK_IS_WINDOW(w) && gtk_widget_get_mapped(w) &&
          gtk_window_get_transient_for(GTK_WINDOW(w)) ==
              GTK_WINDOW(a->window) &&
          widget_has_label_text(w, text)) {
        found = TRUE;
        click_button(find_button_by_label(w, "OK"));
        break;
      }
    }
    g_list_free(windows);
    if (!found)
      g_usleep(1000);
  }
  g_assert_true(found);
  wait_until_transient_closed(a, NULL);
}

static void cp7_draft_save_promotion(App *a) {
  char *saved_before = g_strdup(a->doc->path);
  gboolean saved_ok = app_save(a);
  g_assert_true(saved_ok);

  const char *documents = g_get_user_special_dir(G_USER_DIRECTORY_DOCUMENTS);
  g_assert_nonnull(documents);
  char *dest_dir = g_build_filename(documents, "SideSketch", NULL);
  g_assert_cmpint(g_mkdir_with_parents(dest_dir, 0700), ==, 0);
  char *draw_dir =
      g_build_filename(g_get_user_data_dir(), LD_STORAGE_ID, "drawings", NULL);

  /* 1. New internal draft gets ownership marker; Save As with .bak promotes
   * to destination and deletes draft + .bak + .draft without touching
   * removed_recent_paths. */
  action(a, "new");
  pump_gtk();
  g_assert_nonnull(a->doc->path);
  char *draft1 = g_strdup(a->doc->path);
  char *draft1_id = g_strdup(a->doc->id);
  char *draft1_bak = g_strconcat(draft1, ".bak", NULL);
  char *draft1_marker = g_strconcat(draft1, ".draft", NULL);
  g_assert_true(doc_is_owned_draft(draft1, draft1_id));
  g_assert_true(g_file_test(draft1_marker, G_FILE_TEST_IS_REGULAR));

  drag(a, "rectangle", 240, 180, 400, 260, 0);
  g_assert_cmpuint(a->doc->shapes->len, ==, 1);
  g_assert_true(app_save(a));
  g_assert_true(g_file_test(draft1_bak, G_FILE_TEST_IS_REGULAR));

  char *dest1 = g_build_filename(dest_dir, "My Design.ldv.json", NULL);
  char *dest1_bak = g_strconcat(dest1, ".bak", NULL);
  g_unlink(dest1);
  g_unlink(dest1_bak);
  run_save_as_action(a, "saveas", dest_dir, "My Design.ldv.json", FALSE);

  g_assert_true(same_doc_path(a->doc->path, dest1));
  g_assert_false(a->doc->dirty);
  g_assert_true(g_file_test(dest1, G_FILE_TEST_IS_REGULAR));
  g_assert_false(g_file_test(draft1, G_FILE_TEST_EXISTS));
  g_assert_false(g_file_test(draft1_bak, G_FILE_TEST_EXISTS));
  g_assert_false(g_file_test(draft1_marker, G_FILE_TEST_EXISTS));

  /* Subsequent edits and saves target destination and build dest1.bak cleanly. */
  drag(a, "ellipse", 480, 180, 580, 260, 0);
  g_assert_true(app_save(a));
  g_assert_true(g_file_test(dest1_bak, G_FILE_TEST_IS_REGULAR));
  g_assert_false(g_file_test(draft1, G_FILE_TEST_EXISTS));

  /* Home discovery & settings recents exclude deleted draft without putting it
   * into user removed_recent_paths. */
  action(a, "home");
  pump_gtk();
  for (int i = 0; i < 400 && ui_start_has_discovery_pending(a); i++) {
    g_main_context_iteration(NULL, FALSE);
    g_usleep(1000);
  }
  pump_gtk();
  g_assert_false(ui_start_has_discovery_pending(a));
  g_assert_true(ptr_array_has_path(ui_start_recent_paths(a), dest1));
  g_assert_false(ptr_array_has_path(ui_start_recent_paths(a), draft1));
  g_assert_false(ptr_array_has_path(ui_start_removed_paths(a), draft1));
  char *settings_json = NULL;
  g_assert_true(
      g_file_get_contents(a->settings_path, &settings_json, NULL, NULL));
  g_assert_nonnull(strstr(settings_json, "My Design.ldv.json"));
  g_assert_null(strstr(settings_json, draft1));
  g_free(settings_json);
  click_button(ui_shell_return_button(a));
  pump_gtk();

  /* 2. Save As on existing named drawing preserves dest1 and dest1.bak. */
  char *dest2 = g_build_filename(dest_dir, "My Design Copy.ldv.json", NULL);
  g_unlink(dest2);
  g_assert_true(save_doc_to_path(a, dest2, TRUE));
  pump_gtk();
  g_assert_true(same_doc_path(a->doc->path, dest2));
  g_assert_true(g_file_test(dest1, G_FILE_TEST_IS_REGULAR));
  g_assert_true(g_file_test(dest1_bak, G_FILE_TEST_IS_REGULAR));

  /* 3. Duplicate on an owned draft keeps both original draft and copy. */
  action(a, "new");
  pump_gtk();
  char *draft2 = g_strdup(a->doc->path);
  char *draft2_bak = g_strconcat(draft2, ".bak", NULL);
  char *draft2_marker = g_strconcat(draft2, ".draft", NULL);
  drag(a, "rectangle", 240, 180, 360, 250, 0);
  g_assert_true(app_save(a));
  g_assert_true(g_file_test(draft2_bak, G_FILE_TEST_IS_REGULAR));
  g_assert_true(g_file_test(draft2_marker, G_FILE_TEST_IS_REGULAR));

  char *dup_dest = g_build_filename(dest_dir, "Duplicated Draft.ldv.json", NULL);
  g_unlink(dup_dest);
  run_save_as_action(a, "duplicate", dest_dir, "Duplicated Draft.ldv.json",
                     FALSE);
  g_assert_true(same_doc_path(a->doc->path, dup_dest));
  g_assert_true(g_file_test(dup_dest, G_FILE_TEST_IS_REGULAR));
  g_assert_true(g_file_test(draft2, G_FILE_TEST_IS_REGULAR));
  g_assert_true(g_file_test(draft2_bak, G_FILE_TEST_IS_REGULAR));
  g_assert_true(g_file_test(draft2_marker, G_FILE_TEST_IS_REGULAR));

  /* 4. Cancelled Save As preserves owned draft, .bak, and .draft. */
  open_doc(a, draft2);
  pump_gtk();
  g_assert_true(same_doc_path(a->doc->path, draft2));
  run_save_as_action(a, "saveas", dest_dir, "Never Created.ldv.json", TRUE);
  g_assert_true(same_doc_path(a->doc->path, draft2));
  g_assert_true(g_file_test(draft2, G_FILE_TEST_IS_REGULAR));
  g_assert_true(g_file_test(draft2_bak, G_FILE_TEST_IS_REGULAR));
  g_assert_true(g_file_test(draft2_marker, G_FILE_TEST_IS_REGULAR));

  /* 5. Unmarked legacy Untitled file in drawings/ stays intact after Save As. */
  char *legacy = g_build_filename(draw_dir, "untitled-legacy-ui.ldv.json", NULL);
  g_assert_true(g_file_set_contents(
      legacy,
      "{\"version\":5,\"id\":\"legacy-ui-doc\",\"name\":\"Untitled\","
      "\"revision\":1,\"objects\":[]}\n",
      -1, NULL));
  open_doc(a, legacy);
  pump_gtk();
  char *legacy_copy = g_build_filename(dest_dir, "Legacy Copy.ldv.json", NULL);
  g_unlink(legacy_copy);
  g_assert_true(save_doc_to_path(a, legacy_copy, TRUE));
  pump_gtk();
  g_assert_true(same_doc_path(a->doc->path, legacy_copy));
  g_assert_true(g_file_test(legacy, G_FILE_TEST_IS_REGULAR));
  g_free(legacy_copy);
  g_free(legacy);

  /* 6. Cleanup failure after successful Save As keeps destination active and
   * displays the non-fatal notice. */
  if (geteuid() != 0) {
    open_doc(a, draft2);
    pump_gtk();
    g_assert_true(doc_is_owned_draft(draft2, a->doc->id));
    g_assert_cmpint(chmod(draw_dir, 0500), ==, 0);
    char *fail_dest =
        g_build_filename(dest_dir, "After Cleanup Fail.ldv.json", NULL);
    g_unlink(fail_dest);
    g_assert_true(save_doc_to_path(a, fail_dest, TRUE));
    pump_gtk();
    g_assert_true(same_doc_path(a->doc->path, fail_dest));
    g_assert_true(g_file_test(fail_dest, G_FILE_TEST_IS_REGULAR));
    g_assert_false(a->doc->dirty);
    g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(a->status)), ==,
                    "Drawing saved; the previous draft could not be removed.");
    g_assert_cmpint(chmod(draw_dir, 0700), ==, 0);
    g_assert_true(g_file_test(draft2, G_FILE_TEST_IS_REGULAR));
    g_assert_true(g_file_test(draft2_bak, G_FILE_TEST_IS_REGULAR));
    g_assert_true(g_file_test(draft2_marker, G_FILE_TEST_IS_REGULAR));
    assert_draft_cleanup_details(a, "Cannot claim");

    /* Recovery mappings must remain visible after the originating GError is
     * freed, without making the successfully saved destination dirty. */
    GError *recovery_error = g_error_new_literal(
        LD_ERROR, 1, "Original: /original/draft.ldv.json\n"
                     "Recovery file: /retained/.sidesketch-claim-test--draft.ldv.json.held");
    show_draft_cleanup_warning(a, recovery_error);
    g_clear_error(&recovery_error);
    assert_draft_cleanup_details(
        a, "Recovery file: /retained/.sidesketch-claim-test--draft.ldv.json.held");
    g_assert_true(same_doc_path(a->doc->path, fail_dest));
    g_assert_false(a->doc->dirty);
    g_free(fail_dest);
  }

  open_doc(a, saved_before);
  pump_gtk();
  g_free(draft2_marker);
  g_free(draft2_bak);
  g_free(draft2);
  g_free(dup_dest);
  g_free(dest2);
  g_free(dest1_bak);
  g_free(dest1);
  g_free(draft1_marker);
  g_free(draft1_bak);
  g_free(draft1_id);
  g_free(draft1);
  g_free(draw_dir);
  g_free(dest_dir);
  g_free(saved_before);
  g_print("CP7 draft save promotion and preservation passed.\n");
}
static gboolean run_scenario(gpointer unused) {
  App *a = test_app();
  static gboolean verified_initial_home = FALSE;
  if (!verified_initial_home) {
    if (!gtk_widget_get_mapped(a->window))
      return G_SOURCE_CONTINUE;
    if (ui_start_is_visible(a)) {
      /* CP3 S1111: realized window renderer must be captured on Home before
       * entering the editor, and preference changes show restart semantics
       * without changing the active backend. */
      g_assert_nonnull(a->actual_renderer);
      g_assert_true(g_str_has_prefix(a->actual_renderer, "Gsk"));
      char *initial_actual = g_strdup(a->actual_renderer);
      GtkWidget *home_menu_btn = ui_shell_app_menu_button(a);
      g_assert_nonnull(home_menu_btn);
      menu_set_open(home_menu_btn, TRUE);
      pump_gtk();
      GtkPopover *hpop =
          gtk_menu_button_get_popover(GTK_MENU_BUTTON(home_menu_btn));
      g_assert_nonnull(hpop);
      GtkWidget *rexp =
          find_named_widget(GTK_WIDGET(hpop), "advanced-rendering-expander");
      if (rexp) {
        gtk_expander_set_expanded(GTK_EXPANDER(rexp), TRUE);
        pump_gtk();
      }
      GtkWidget *rinfo = g_object_get_data(G_OBJECT(hpop), "renderer-info");
      GtkWidget *rdd = g_object_get_data(G_OBJECT(hpop), "renderer-dropdown");
      GtkWidget *rbanner = g_object_get_data(G_OBJECT(hpop), "renderer-restart");
      g_assert_nonnull(rinfo);
      g_assert_nonnull(rdd);
      g_assert_nonnull(rbanner);
      const char *info_txt = gtk_label_get_text(GTK_LABEL(rinfo));
      g_assert_nonnull(strstr(info_txt, initial_actual));
      g_assert_null(strstr(info_txt, "pending"));
      g_assert_nonnull(strstr(info_txt, "Saved preference:"));
      g_assert_false(gtk_widget_get_visible(rbanner));
      /* Switch saved preference -> restart banner shows, active backend unchanged. */
      gtk_drop_down_set_selected(GTK_DROP_DOWN(rdd), UI_RENDERER_CAIRO);
      pump_gtk();
      g_assert_true(gtk_widget_get_visible(rbanner));
      g_assert_cmpstr(a->actual_renderer, ==, initial_actual);
      g_assert_nonnull(strstr(gtk_label_get_text(GTK_LABEL(rinfo)),
                              "Saved preference: cairo"));
      /* Switch back to launch preference -> restart banner hides when not overridden. */
      gtk_drop_down_set_selected(GTK_DROP_DOWN(rdd),
                                 (guint)a->launch_renderer_pref);
      pump_gtk();
      if (a->renderer_source != UI_RENDERER_SRC_CLI &&
          a->renderer_source != UI_RENDERER_SRC_ENV)
        g_assert_false(gtk_widget_get_visible(rbanner));
      menu_set_open(home_menu_btn, FALSE);
      pump_gtk();
      g_free(initial_actual);

      GtkWidget *ret = ui_shell_return_button(a);
      g_assert_nonnull(ret);
      g_assert_true(gtk_widget_get_visible(ret));
      g_assert_false(ui_shell_objects_visible(a));
      g_assert_false(ui_shell_properties_visible(a));
      click_button(ret);
      pump_gtk();
      g_assert_false(ui_start_is_visible(a));
      g_print("CP3 Home realized renderer (%s) and restart semantics passed.\n",
              a->actual_renderer ? a->actual_renderer : "null");
    }
    verified_initial_home = TRUE;
    return G_SOURCE_CONTINUE;
  }
  /* Sanitized startup may reach the timer before the first canvas draw. */
  if (!gtk_widget_get_mapped(a->area) || a->width < 1)
    return G_SOURCE_CONTINUE;
  GError *e = NULL;
  g_print("Scenario %d\n", scenario);
  if (scenario == 0) {
    g_assert_cmpint(a->width, >, 500);
    g_assert_cmpint(a->height, >, 400);
    check_toolbar(a);
    test_save_folder(a);
    g_print("Create rectangle\n");
    drag(a, "rectangle", 300, 200, 480, 310, 0);
    g_assert_cmpuint(a->doc->shapes->len, ==, 1);
    rect_id = g_strdup(((Shape *)g_ptr_array_index(a->doc->shapes, 0))->id);
    drag(a, "ellipse", 650, 200, 740, 260, GDK_SHIFT_MASK);
    g_assert_cmpuint(a->doc->shapes->len, ==, 2);
    Shape *ellipse = g_ptr_array_index(a->doc->shapes, 1);
    ellipse_id = g_strdup(ellipse->id);
    g_assert_cmpfloat(ellipse->w, ==, ellipse->h);
    drag(a, "arrow", 390, 250, 690, 240, 0);
    Shape *edge = g_ptr_array_index(a->doc->shapes, 2);
    g_assert_cmpstr(edge->from, ==, rect_id);
    g_assert_cmpstr(edge->to, ==, ellipse_id);
    g_print("Move and conflicts\n");
    set_tool(a, "select");
    g_hash_table_remove_all(a->selection);
    selection_add(a, rect_id);
    double rectangle_x = doc_find(a->doc, rect_id)->x;
    mouse(a, 350, 250, 1, 0);
    mouse(a, 390, 280, 2, 0);
    g_assert_cmpuint(g_hash_table_size(a->locked), ==, 1);
    g_assert_cmpfloat(doc_find(a->doc, rect_id)->x, ==, rectangle_x);
    char *cmd = g_strdup_printf(
        "[{\"op\":\"move\",\"id\":\"%s\",\"dx\":100,\"expected_revision\":1}]",
        rect_id);
    JsonNode *n = agent(a, cmd, &e);
    g_assert_null(n);
    g_assert_nonnull(strstr(e->message, "BUSY"));
    g_clear_error(&e);
    g_free(cmd);
    /* Typed helper calls share the same human gesture locks. */
    JsonNode *typed = req("agent", "test-agent");
    JsonObject *to = json_node_get_object(typed), *args = json_object_new();
    json_object_set_string_member(to, "tool", "style");
    JsonObject *canvas = json_object_new();
    json_object_set_string_member(canvas, "session", a->bridge->session);
    json_object_set_string_member(canvas, "document", a->doc->id);
    json_object_set_int_member(canvas, "generation", a->doc->generation);
    json_object_set_int_member(canvas, "revision", a->doc->rev);
    json_object_set_object_member(args, "canvas", canvas);
    JsonArray *targets = json_array_new();
    JsonObject *target = json_object_new();
    json_object_set_string_member(target, "id", rect_id);
    json_array_add_object_element(targets, target);
    json_object_set_array_member(args, "targets", targets);
    JsonObject *changes = json_object_new();
    json_object_set_boolean_member(changes, "bold", TRUE);
    json_object_set_object_member(args, "changes", changes);
    json_object_set_boolean_member(args, "include_image", FALSE);
    json_object_set_object_member(to, "arguments", args);
    Client typed_client = {.bridge = a->bridge};
    JsonNode *typed_result = handle(&typed_client, to, &e);
    g_assert_null(typed_result);
    g_assert_nonnull(strstr(e->message, "BUSY"));
    g_clear_error(&e);
    g_free(typed_client.actor);
    typed_client.actor = NULL;
    cmd = g_strdup_printf(
        "[{\"op\":\"move\",\"id\":\"%s\",\"dy\":20,\"expected_revision\":1}]",
        ellipse_id);
    JsonNode *adjust = json_parse(cmd, NULL);
    json_object_set_int_member(
        json_array_get_object_element(json_node_get_array(adjust), 0),
        "expected_revision", doc_find(a->doc, ellipse_id)->rev);
    g_free(cmd);
    cmd = json_string(adjust, FALSE);
    json_node_free(adjust);
    n = agent(a, cmd, &e);
    g_assert_no_error(e);
    g_assert_nonnull(n);
    json_node_free(n);
    g_free(cmd);
    mouse(a, 390, 280, 3, 0);
    g_assert_cmpfloat_with_epsilon(doc_find(a->doc, rect_id)->x, 340, 1e-8);
    g_assert_cmpfloat_with_epsilon(doc_find(a->doc, ellipse_id)->y, 220, 1e-8);
    g_assert_cmpuint(g_hash_table_size(a->locked), ==, 0);
    /* A failed image after commit must not report the mutation as failed. */
    char *preview_path = a->bridge->preview_path;
    a->bridge->preview_path =
        g_strdup("/proc/sidesketch-preview-unwritable.png");
    json_object_set_int_member(canvas, "revision", a->doc->rev);
    json_object_set_boolean_member(args, "include_image", TRUE);
    guint64 before_preview = a->doc->rev;
    typed_result = handle(&typed_client, to, &e);
    g_assert_no_error(e);
    g_assert_nonnull(typed_result);
    g_assert_true(
        jbool(json_node_get_object(typed_result), "committed", FALSE));
    g_assert_nonnull(
        strstr(jstr(json_node_get_object(typed_result), "preview_warning", ""),
               "PNG"));
    g_assert_cmpuint(a->doc->rev, ==, before_preview + 1);
    json_node_free(typed_result);
    json_node_free(typed);
    g_free(typed_client.actor);
    g_free(a->bridge->preview_path);
    a->bridge->preview_path = preview_path;
    Shape *s = doc_find(a->doc, rect_id);
    double old = s->w;
    mouse(a, s->x + s->w, s->y + s->h, 1, 0);
    mouse(a, 560, 380, 2, 0);
    mouse(a, 560, 380, 3, 0);
    g_assert_cmpfloat(doc_find(a->doc, rect_id)->w, >, old);
    g_print("Text entry\n");
    g_timeout_add(50, type_label, a);
    text_edit(a, doc_find(a->doc, rect_id), 0, 0);
    wait_until_unlocked(a);
    g_assert_cmpstr(doc_find(a->doc, rect_id)->label, ==, "Question");
    check_note_edits(a);
    check_background_save(a);
    check_navigation(a);
    rectangle_x = doc_find(a->doc, rect_id)->x;
    double wx = (450 - a->pan_x) / a->zoom, wy = (350 - a->pan_y) / a->zoom;
    zoom_at(a, .5, 450, 350);
    g_assert_cmpfloat_with_epsilon((450 - a->pan_x) / a->zoom, wx, 1e-8);
    g_assert_cmpfloat_with_epsilon((350 - a->pan_y) / a->zoom, wy, 1e-8);
    g_assert_cmpfloat(doc_find(a->doc, rect_id)->x, ==, rectangle_x);
    zoom_at(a, 1, 450, 350);
    drag(a, "pen", 450, 450, 470, 480, 0);
    g_assert_cmpuint(a->doc->shapes->len, ==, 4);
    Shape *pen = g_ptr_array_index(a->doc->shapes, 3);
    g_assert_cmpuint(pen->points->len, >, 1);
    g_hash_table_remove_all(a->selection);
    selection_add(a, rect_id);
    selection_add(a, ellipse_id);
    group_selection(a, FALSE);
    g_assert_cmpstr(doc_find(a->doc, rect_id)->parent, ==,
                    doc_find(a->doc, ellipse_id)->parent);
    g_assert_cmpstr(doc_find(a->doc, rect_id)->parent, !=, "");
    group_selection(a, TRUE);
    g_assert_cmpstr(doc_find(a->doc, rect_id)->parent, ==, "");
    guint count = a->doc->shapes->len;
    g_print("Clipboard\n");
    copy_selection(a, FALSE);
    char *copied = clipboard_wait_text(a);
    g_assert_nonnull(copied);
    paste_text(a, copied);
    g_free(copied);
    g_assert_cmpuint(a->doc->shapes->len, ==, count + 2);
    delete_selection(a);
    g_assert_cmpuint(a->doc->shapes->len, ==, count);
    action(a, "undo");
    g_assert_cmpuint(a->doc->shapes->len, ==, count + 2);
    action(a, "redo");
    g_assert_cmpuint(a->doc->shapes->len, ==, count);
    /* Copy an attached connector after its endpoints have moved. */
    Shape *connector = NULL;
    for (guint i = 0; i < a->doc->shapes->len; i++) {
      Shape *candidate = g_ptr_array_index(a->doc->shapes, i);
      if (!strcmp(candidate->type, "arrow")) {
        connector = candidate;
        break;
      }
    }
    g_assert_nonnull(connector);
    Point ca, cb;
    shape_endpoints(a->doc, connector, &ca, &cb);
    g_hash_table_remove_all(a->selection);
    selection_add(a, connector->id);
    /* A connector with fixed endpoints cannot share the translated overlay. */
    a->drag_shapes = g_ptr_array_new_with_free_func((GDestroyNotify)shape_free);
    Shape *moving_edge = shape_clone(connector);
    moving_edge->x += 20;
    g_ptr_array_add(a->drag_shapes, moving_edge);
    a->drag_kind = 1;
    a->dragging = TRUE;
    cairo_surface_t *drag_surface =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 900, 700);
    cairo_t *drag_context = cairo_create(drag_surface);
    draw_scene(GTK_DRAWING_AREA(a->area), drag_context, 900, 700, a);
    g_assert_cmpuint(scene_cache_drag_bytes(a->scene), ==, 0);
    cairo_destroy(drag_context);
    cairo_surface_destroy(drag_surface);
    end_gesture(a);
    copy_selection(a, FALSE);
    char *edge_clip = clipboard_wait_text(a);
    paste_text(a, edge_clip);
    g_free(edge_clip);
    Shape *pasted_edge = selected_one(a);
    g_assert_nonnull(pasted_edge);
    g_assert_cmpfloat_with_epsilon(pasted_edge->x, ca.x + 24, .01);
    g_assert_cmpfloat_with_epsilon(pasted_edge->y, ca.y + 24, .01);
    g_assert_cmpstr(pasted_edge->from, ==, "");
    g_assert_cmpstr(pasted_edge->to, ==, "");
    delete_selection(a);
    paste_text(a, "one\ntwo\nthree\nfour\nfive\nsix\nseven\neight\nnine\nten\ne"
                  "leven\ntwelve");
    g_assert_cmpfloat(selected_one(a)->h, >, 200);
    delete_selection(a);
    g_hash_table_remove_all(a->selection);
    selection_add(a, rect_id);
    g_timeout_add(50, set_typography, a);
    typography_dialog(a);
    wait_until_unlocked(a);
    g_assert_cmpfloat(doc_find(a->doc, rect_id)->font_size, ==, 18);
    char *original_path = a->doc->path;
    a->doc->path = g_strconcat(original_path, "/blocked.ldv.json", NULL);
    a->doc->dirty = TRUE;
    g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*Save:*");
    g_assert_false(app_save(a));
    g_test_assert_expected_messages();
    g_assert_true(a->save_failed);
    g_assert_true(a->doc->dirty);
    g_free(a->doc->path);
    a->doc->path = original_path;
    g_assert_true(app_save(a));
    g_assert_false(a->save_failed);
    g_assert_false(a->doc->dirty);
    g_hash_table_remove_all(a->selection);
    selection_add(a, rect_id);
    app_refresh(a);
    g_assert_false(ui_shell_properties_visible(a));
    g_assert_false(ui_inspector_is_built(a));
    g_assert_true(gtk_widget_get_visible(ui_shell_status_properties_button(a)));
    g_print("Export dialog\n");
    g_timeout_add(120, close_export, NULL);
    export_dialog(a);
    wait_until_transient_closed(a, "export-dialog");
    GtkWidget *menu = ui_shell_app_menu_button(a);
    menu_set_open(menu, TRUE);
    g_assert_true(gtk_widget_get_visible(
        GTK_WIDGET(gtk_menu_button_get_popover(GTK_MENU_BUTTON(menu)))));
    menu_set_open(menu, FALSE);
    app_fit(a);
  } else if (scenario == 1) {
    char *render =
        g_build_filename(g_get_user_data_dir(), "native-ui.png", NULL);
    snapshot_widget_png(a->window, render);
    g_free(render);
    gtk_window_set_default_size(GTK_WINDOW(a->window), 800, 600);
    ui_shell_on_window_allocate(a, 800, 600);
  } else {
    g_assert_cmpint(a->width, >=, 500);
    g_assert_cmpint(gtk_widget_get_width(a->toolbar), <=, a->width - 16);
    int toggle_w = gtk_widget_get_width(a->toolbar_toggle);
    int toolbar_w = gtk_widget_get_width(a->toolbar);
    double tx = 0, ty = 0, bx = 0, by = 0;
    g_assert_true(widget_pos_in(a->toolbar_toggle, a->area, &tx, &ty));
    g_assert_true(widget_pos_in(a->toolbar, a->area, &bx, &by));
    g_test_message("allocated canvas=%d toolbar=%d+%d toggle=%d+%d", a->width,
                   (int)bx, toolbar_w, (int)tx, toggle_w);
    const char *snapshot = g_getenv("SIDESKETCH_TOOLBAR_SNAPSHOT");
    if (snapshot)
      snapshot_widget_png(a->window, snapshot);
    g_assert_cmpint((int)tx + toggle_w, <=, a->width);
    g_assert_cmpfloat(tx, >=, 0);
    if (!a->toolbar_hidden)
      g_assert_cmpint((int)bx + toolbar_w, <=, (int)tx - 4);
    navigator_interactions(a);
    html_native_interactions(a);
    visual_native_interactions(a);
    svg_clipboard_interactions(a);
    clipboard_modal_races(a);
    frame_native_interactions(a);
    prototype_native_interactions(a);
    cp1_shell_interactions(a, rect_id);
    char *st = json_string(app_state(a), FALSE);
    g_assert_nonnull(strstr(st, "Question"));
    g_free(st);
    g_free(rect_id);
    g_free(ellipse_id);
    cp2_objects_screens(a);
    cp3_properties_inspector(a);
    cp4_themes(a);
    cp5_home_and_recents(a);
    cp6_fullscreen_toolbar(a);
    cp7_draft_save_promotion(a);
    cp4_card_stack_native_ui(a);
    cp6_shared_header_native_ui(a);
    /* Closing a fullscreen parent must unmap its popup first. GDK warnings
     * are fatal in this native suite, so this also guards teardown ordering. */
    gtk_window_fullscreen(GTK_WINDOW(a->window));
    gint64 close_deadline = g_get_monotonic_time() + 3000000;
    while (!gtk_window_is_fullscreen(GTK_WINDOW(a->window)) &&
           g_get_monotonic_time() < close_deadline) {
      if (!g_main_context_iteration(NULL, FALSE))
        g_usleep(1000);
    }
    g_assert_true(gtk_window_is_fullscreen(GTK_WINDOW(a->window)));
    ui_shell_flush_layout(a);
    GtkWidget *screens = find_accessible(a->window, "Screens");
    g_assert_nonnull(screens);
    menu_set_open(screens, TRUE);
    pump_gtk();
    GtkWidget *popup = GTK_WIDGET(gtk_menu_button_get_popover(GTK_MENU_BUTTON(screens)));
    g_assert_true(gtk_widget_get_mapped(popup));
    GtkWidget *close = find_accessible(a->title_label, "Close");
    g_assert_nonnull(close);
    click_button(close);
    g_print("Native interactions, conflicts, text entry, clipboard, export "
            "controls, zoom, grouping, and rendering passed.\n");
    return G_SOURCE_REMOVE;
  }
  scenario++;
  return G_SOURCE_CONTINUE;
}
static void cp4_card_stack_native_ui(App *a) {
  ui_start_show_editor(a, FALSE);
  ui_shell_set_interface_hidden(a, FALSE);
  ui_shell_set_properties(a, TRUE, TRUE);
  pump_gtk();

  JsonNode *cn = json_parse(
      "[{\"op\":\"create\",\"shape\":{\"id\":\"ui-dp-frame\",\"type\":\"frame\","
      "\"label\":\"UI Card Screen\",\"x\":4200,\"y\":100,\"w\":390,\"h\":560,"
      "\"fill\":\"#faf7f2\",\"fill_opacity\":1}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"ui-dp-root\",\"type\":\"rounded\","
      "\"parent\":\"ui-dp-grp\",\"screen\":\"ui-dp-frame\",\"x\":4224,\"y\":140,"
      "\"w\":220,\"h\":260,\"fill\":\"#ffffff\",\"fill_opacity\":1,\"corner_radius\":12}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"ui-dp-photo\",\"type\":\"rounded\","
      "\"parent\":\"ui-dp-grp\",\"screen\":\"ui-dp-frame\",\"x\":4236,\"y\":152,"
      "\"w\":196,\"h\":110,\"fill\":\"#f2e6d8\",\"fill_opacity\":1,\"label\":\"Photo\"}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"ui-dp-title\",\"type\":\"text\","
      "\"parent\":\"ui-dp-grp\",\"screen\":\"ui-dp-frame\",\"x\":4236,\"y\":270,"
      "\"w\":196,\"h\":28,\"fill\":\"none\",\"stroke\":\"#2b2118\","
      "\"text_color\":\"#2b2118\",\"font_size\":15,\"bold\":true,"
      "\"align\":\"left\",\"fit\":\"wrap\",\"label\":\"Croissant Mini\"}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"ui-dp-price\",\"type\":\"text\","
      "\"parent\":\"ui-dp-grp\",\"screen\":\"ui-dp-frame\",\"x\":4236,\"y\":306,"
      "\"w\":196,\"h\":24,\"fill\":\"none\",\"stroke\":\"#8a5a2b\","
      "\"text_color\":\"#8a5a2b\",\"font_size\":13,\"label\":\"Rp 18.000\"}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"ui-dp-qty\",\"type\":\"rounded\","
      "\"parent\":\"ui-dp-grp\",\"screen\":\"ui-dp-frame\",\"x\":4236,\"y\":338,"
      "\"w\":196,\"h\":36,\"fill\":\"#f5efe6\",\"fill_opacity\":1,\"label\":\"- 1 +\"}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"ui-dp-badge\",\"type\":\"rounded\","
      "\"parent\":\"ui-dp-grp\",\"screen\":\"ui-dp-frame\",\"x\":4376,\"y\":160,"
      "\"w\":48,\"h\":22,\"fill\":\"#c86d3b\",\"fill_opacity\":1,\"label\":\"Best\"}}]",
      NULL);
  g_assert_nonnull(cn);
  commit(a, json_array_ref(json_node_get_array(cn)));
  json_node_free(cn);

  g_hash_table_remove_all(a->selection);
  selection_add(a, "ui-dp-root");
  app_refresh(a);
  pump_gtk();

  GtkWidget *panel = ui_inspector_panel(a);
  GtkWidget *attach_btn = find_named_widget(panel, "layout-attach-btn");
  g_assert_nonnull(attach_btn);
  g_assert_true(gtk_widget_get_visible(attach_btn));
  click_button(attach_btn);
  pump_gtk();

  Shape *root = doc_find(a->doc, "ui-dp-root");
  g_assert_nonnull(root->layout);
  g_assert_cmpint(root->layout->kind, ==, SHAPE_LAYOUT_CARD_STACK);
  double h_1line = root->h;

  /* Edit padding and gap via Properties drawer entries. */
  GtkWidget *pad_e = find_named_widget(panel, "prop-layout-padding");
  GtkWidget *gap_e = find_named_widget(panel, "prop-layout-gap");
  g_assert_nonnull(pad_e);
  g_assert_nonnull(gap_e);
  gtk_editable_set_text(GTK_EDITABLE(pad_e), "16");
  g_signal_emit_by_name(pad_e, "activate");
  pump_gtk();
  gtk_editable_set_text(GTK_EDITABLE(gap_e), "12");
  g_signal_emit_by_name(gap_e, "activate");
  pump_gtk();
  root = doc_find(a->doc, "ui-dp-root");
  g_assert_cmpfloat_with_epsilon(root->layout->padding, 16, 1e-6);
  g_assert_cmpfloat_with_epsilon(root->layout->gap, 12, 1e-6);

  /* Replace title with 2-line wrapping text via Properties drawer. */
  g_hash_table_remove_all(a->selection);
  selection_add(a, "ui-dp-title");
  app_refresh(a);
  pump_gtk();
  GtkWidget *lbl_e = find_named_widget(panel, "prop-label");
  g_assert_nonnull(lbl_e);
  double h_before_wrap = doc_find(a->doc, "ui-dp-root")->h;
  gtk_editable_set_text(GTK_EDITABLE(lbl_e),
                        "Croissant Mini Butter Almond Premium");
  g_signal_emit_by_name(lbl_e, "activate");
  pump_gtk();
  g_assert_cmpfloat(doc_find(a->doc, "ui-dp-root")->h, >, h_before_wrap);

  /* Resize photo height via Properties drawer. */
  g_hash_table_remove_all(a->selection);
  selection_add(a, "ui-dp-photo");
  app_refresh(a);
  pump_gtk();
  GtkWidget *h_e = find_named_widget(panel, "prop-h");
  g_assert_nonnull(h_e);
  double h_before_photo = doc_find(a->doc, "ui-dp-root")->h;
  gtk_editable_set_text(GTK_EDITABLE(h_e), "150");
  g_signal_emit_by_name(h_e, "activate");
  pump_gtk();
  g_assert_cmpfloat_with_epsilon(doc_find(a->doc, "ui-dp-root")->h,
                                 h_before_photo + 40, 1e-6);
  Shape *photo = doc_find(a->doc, "ui-dp-photo");
  Shape *badge = doc_find(a->doc, "ui-dp-badge");
  g_assert_cmpfloat_with_epsilon(badge->x,
                                 photo->x + photo->w - badge->w - 8, 1e-6);
  g_assert_cmpfloat_with_epsilon(badge->y, photo->y + 8, 1e-6);

  /* Undo restores photo height in one step; redo reapplies. */
  action(a, "undo");
  g_assert_cmpfloat_with_epsilon(doc_find(a->doc, "ui-dp-root")->h,
                                 h_before_photo, 1e-6);
  action(a, "redo");
  g_assert_cmpfloat_with_epsilon(doc_find(a->doc, "ui-dp-root")->h,
                                 h_before_photo + 40, 1e-6);

  /* Complete card copy/paste remaps card_stack layout to new IDs. */
  g_hash_table_remove_all(a->selection);
  const char *all_ids[] = {"ui-dp-root", "ui-dp-photo", "ui-dp-title",
                           "ui-dp-price", "ui-dp-qty", "ui-dp-badge"};
  for (int i = 0; i < 6; i++)
    selection_add(a, all_ids[i]);
  char *full_clip = serialize_selection_json(a, TRUE);
  g_assert_nonnull(full_clip);
  paste_text(a, full_clip);
  g_free(full_clip);
  Shape *copied_root = NULL;
  GHashTableIter it;
  gpointer kid;
  g_hash_table_iter_init(&it, a->selection);
  while (g_hash_table_iter_next(&it, &kid, NULL)) {
    Shape *cs = doc_find(a->doc, kid);
    if (cs && cs->layout && cs->layout->kind == SHAPE_LAYOUT_CARD_STACK)
      copied_root = cs;
  }
  g_assert_nonnull(copied_root);
  g_assert_cmpstr(copied_root->id, !=, "ui-dp-root");
  g_assert_cmpstr(copied_root->layout->photo_id, !=, "ui-dp-photo");
  g_assert_nonnull(doc_find(a->doc, copied_root->layout->photo_id));

  /* Incomplete copy/paste (root + photo only) flattens layout cleanly. */
  g_hash_table_remove_all(a->selection);
  selection_add(a, "ui-dp-root");
  selection_add(a, "ui-dp-photo");
  char *part_clip = serialize_selection_json(a, TRUE);
  g_assert_nonnull(part_clip);
  paste_text(a, part_clip);
  g_free(part_clip);
  g_hash_table_iter_init(&it, a->selection);
  while (g_hash_table_iter_next(&it, &kid, NULL)) {
    Shape *ps = doc_find(a->doc, kid);
    g_assert_nonnull(ps);
    g_assert_null(ps->layout);
  }

  /* Detach via Properties drawer leaves current geometry intact. */
  g_hash_table_remove_all(a->selection);
  selection_add(a, "ui-dp-root");
  app_refresh(a);
  pump_gtk();
  double h_before_detach = doc_find(a->doc, "ui-dp-root")->h;
  GtkWidget *detach_btn = find_named_widget(panel, "layout-detach-btn");
  g_assert_nonnull(detach_btn);
  g_assert_true(gtk_widget_get_visible(detach_btn));
  click_button(detach_btn);
  pump_gtk();
  g_assert_null(doc_find(a->doc, "ui-dp-root")->layout);
  g_assert_cmpfloat_with_epsilon(doc_find(a->doc, "ui-dp-root")->h,
                                 h_before_detach, 1e-6);
  g_assert_cmpfloat(h_before_detach, >, h_1line);

  ui_shell_set_properties(a, FALSE, TRUE);
  pump_gtk();
  g_print("CP4 native card stack Properties, reflow, undo/redo, and clipboard passed.\n");
}

static void cp6_shared_header_native_ui(App *a) {
  ui_start_show_editor(a, FALSE);
  ui_shell_set_interface_hidden(a, FALSE);
  ui_shell_set_properties(a, TRUE, TRUE);
  pump_gtk();

  JsonNode *cn = json_parse(
      "[{\"op\":\"create\",\"shape\":{\"id\":\"ui-sh-f1\",\"type\":\"frame\","
      "\"label\":\"Hdr 1\",\"x\":5200,\"y\":100,\"w\":500,\"h\":240,\"fill\":\"#faf7f2\",\"fill_opacity\":1}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"ui-sh-f2\",\"type\":\"frame\","
      "\"label\":\"Hdr 2\",\"x\":5800,\"y\":100,\"w\":500,\"h\":240,\"fill\":\"#faf7f2\",\"fill_opacity\":1}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"ui-sh-r1\",\"type\":\"rectangle\","
      "\"parent\":\"ui-sh-g1\",\"screen\":\"ui-sh-f1\",\"x\":5220,\"y\":120,\"w\":460,\"h\":48,\"fill\":\"#ffffff\",\"fill_opacity\":1}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"ui-sh-t1\",\"type\":\"text\","
      "\"parent\":\"ui-sh-g1\",\"screen\":\"ui-sh-f1\",\"role\":\"hdr-brand\","
      "\"x\":5236,\"y\":130,\"w\":120,\"h\":28,\"fill\":\"none\",\"stroke\":\"#2b2118\",\"label\":\"Brand\"}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"ui-sh-b1\",\"type\":\"rounded\","
      "\"parent\":\"ui-sh-g1\",\"screen\":\"ui-sh-f1\",\"role\":\"hdr-cta\","
      "\"x\":5560,\"y\":126,\"w\":100,\"h\":36,\"fill\":\"#c86d3b\",\"fill_opacity\":1,\"label\":\"CTA\"}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"ui-sh-r2\",\"type\":\"rectangle\","
      "\"parent\":\"ui-sh-g2\",\"screen\":\"ui-sh-f2\",\"x\":5820,\"y\":120,\"w\":400,\"h\":48,\"fill\":\"#ffffff\",\"fill_opacity\":1}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"ui-sh-t2\",\"type\":\"text\","
      "\"parent\":\"ui-sh-g2\",\"screen\":\"ui-sh-f2\",\"role\":\"hdr-brand\","
      "\"x\":5836,\"y\":130,\"w\":100,\"h\":28,\"fill\":\"none\",\"stroke\":\"#2b2118\",\"label\":\"Brand 2\"}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"ui-sh-b2\",\"type\":\"rounded\","
      "\"parent\":\"ui-sh-g2\",\"screen\":\"ui-sh-f2\",\"role\":\"hdr-cta\","
      "\"x\":6060,\"y\":126,\"w\":80,\"h\":36,\"fill\":\"#f5efe6\",\"fill_opacity\":1,\"label\":\"CTA 2\"}}]",
      NULL);
  g_assert_nonnull(cn);
  commit(a, json_array_ref(json_node_get_array(cn)));
  json_node_free(cn);

  g_hash_table_remove_all(a->selection);
  selection_add(a, "ui-sh-r2");
  app_refresh(a);
  pump_gtk();

  GtkWidget *panel = ui_inspector_panel(a);
  GtkWidget *link_btn = find_named_widget(panel, "layout-link-btn");
  g_assert_nonnull(link_btn);
  g_assert_true(gtk_widget_get_visible(link_btn));
  click_button(link_btn);
  pump_gtk();

  Shape *r2 = doc_find(a->doc, "ui-sh-r2");
  g_assert_nonnull(r2->layout);
  g_assert_cmpint(r2->layout->kind, ==, SHAPE_LAYOUT_SHARED_INSTANCE);
  g_assert_cmpstr(r2->layout->template_id, ==, "ui-sh-r1");
  g_assert_cmpfloat_with_epsilon(r2->w, 460, 1e-6);

  /* Copying a linked shared_instance flattens layout on paste. */
  g_hash_table_remove_all(a->selection);
  selection_add(a, "ui-sh-r2");
  selection_add(a, "ui-sh-t2");
  selection_add(a, "ui-sh-b2");
  char *sh_clip = serialize_selection_json(a, TRUE);
  g_assert_nonnull(sh_clip);
  paste_text(a, sh_clip);
  g_free(sh_clip);
  GHashTableIter it;
  gpointer kid;
  g_hash_table_iter_init(&it, a->selection);
  while (g_hash_table_iter_next(&it, &kid, NULL)) {
    Shape *ps = doc_find(a->doc, kid);
    g_assert_nonnull(ps);
    g_assert_null(ps->layout);
  }

  /* Unlink via Properties preserves current geometry. */
  g_hash_table_remove_all(a->selection);
  selection_add(a, "ui-sh-r2");
  app_refresh(a);
  pump_gtk();
  GtkWidget *unlink_btn = find_named_widget(panel, "layout-unlink-btn");
  g_assert_nonnull(unlink_btn);
  g_assert_true(gtk_widget_get_visible(unlink_btn));
  click_button(unlink_btn);
  pump_gtk();
  g_assert_null(doc_find(a->doc, "ui-sh-r2")->layout);
  g_assert_cmpfloat_with_epsilon(doc_find(a->doc, "ui-sh-r2")->w, 460, 1e-6);

  /* R3: groups containing unsupported pen/arrow shapes must not offer attach or link. */
  JsonNode *unsup = json_parse(
      "[{\"op\":\"create\",\"shape\":{\"id\":\"ui-pen-troot\",\"type\":\"rectangle\","
      "\"parent\":\"ui-pen-tg\",\"x\":6600,\"y\":100,\"w\":200,\"h\":60}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"ui-pen-tmark\",\"type\":\"pen\","
      "\"parent\":\"ui-pen-tg\",\"role\":\"mark\",\"x\":6610,\"y\":110,\"w\":60,\"h\":20,"
      "\"points\":[[6610,110],[6670,130]]}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"ui-pen-iroot\",\"type\":\"rectangle\","
      "\"parent\":\"ui-pen-ig\",\"x\":6900,\"y\":100,\"w\":200,\"h\":60}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"ui-pen-imark\",\"type\":\"pen\","
      "\"parent\":\"ui-pen-ig\",\"role\":\"mark\",\"x\":6910,\"y\":110,\"w\":20,\"h\":20,"
      "\"points\":[[6910,110],[6930,130]]}}]",
      NULL);
  g_assert_nonnull(unsup);
  commit(a, json_array_ref(json_node_get_array(unsup)));
  json_node_free(unsup);
  g_hash_table_remove_all(a->selection);
  selection_add(a, "ui-pen-iroot");
  app_refresh(a);
  pump_gtk();
  g_assert_false(gtk_widget_get_visible(link_btn));

  ui_shell_set_properties(a, FALSE, TRUE);
  pump_gtk();
  g_print("CP6 native shared header link/unlink and clipboard flattening passed.\n");
}

int main(int argc, char **argv) {
  const char *prev_dbg = g_getenv("GDK_DEBUG");
  if (!prev_dbg || !strstr(prev_dbg, "no-portals")) {
    char *next = prev_dbg && *prev_dbg
                     ? g_strconcat(prev_dbg, ",no-portals", NULL)
                     : g_strdup("no-portals");
    g_setenv("GDK_DEBUG", next, TRUE);
    g_free(next);
  }
  g_test_init(&argc, &argv, NULL);
  g_timeout_add(500, run_scenario, NULL);
  return app_run(1, argv, NULL);
}
