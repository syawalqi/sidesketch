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
static void navigator_interactions(App *a) {
  g_assert_false(navigator_visible(a));
  navigator_toggle(a, TRUE);
  while (g_main_context_iteration(NULL, FALSE)) {}
  g_assert_true(navigator_visible(a));
  GtkAllocation actual, narrow;
  gtk_widget_get_allocation(a->area, &actual);
  narrow = actual;
  narrow.width = 468;
  responsive(a->area, &narrow, a);
  g_assert_cmpint(a->compact, ==, 3);
  g_assert_true(gtk_style_context_has_class(
      gtk_widget_get_style_context(a->toolbar), "compact"));
  int dock_min = 0, dock_nat = 0;
  gtk_widget_get_preferred_width(a->toolbar, &dock_min, &dock_nat);
  g_assert_cmpint(dock_nat, <=, narrow.width);
  GList *tools = gtk_container_get_children(GTK_CONTAINER(a->toolbar));
  for (GList *l = tools; l; l = l->next) {
    const char *tool = g_object_get_data(G_OBJECT(l->data), "tool");
    if (tool)
      g_assert_true(gtk_widget_get_visible(l->data));
  }
  g_list_free(tools);
  responsive(a->area, &actual, a);
  GtkWidget *tree = NULL, *search = NULL;
  GList *all = gtk_container_get_children(GTK_CONTAINER(a->window));
  g_list_free(all);
  /* Locate the real panel's widgets, independently of its private struct. */
  GtkWidget *panel = NULL;
  GQueue queue = G_QUEUE_INIT;
  g_queue_push_tail(&queue, a->window);
  while (!g_queue_is_empty(&queue)) {
    GtkWidget *w = g_queue_pop_head(&queue);
    if (!strcmp(gtk_widget_get_name(w), "object-tree")) tree = w;
    if (!strcmp(gtk_widget_get_name(w), "object-search")) search = w;
    if (!strcmp(gtk_widget_get_name(w), "object-navigator")) panel = w;
    if (GTK_IS_CONTAINER(w)) {
      GList *children = gtk_container_get_children(GTK_CONTAINER(w));
      for (GList *l = children; l; l = l->next) g_queue_push_tail(&queue,l->data);
      g_list_free(children);
    }
  }
  g_assert_nonnull(panel); g_assert_nonnull(tree); g_assert_nonnull(search);
  gtk_entry_set_text(GTK_ENTRY(search), "QuEsTiOn");
  gint64 deadline = g_get_monotonic_time() + 180000;
  while (g_get_monotonic_time() < deadline) {
    g_main_context_iteration(NULL, FALSE); g_usleep(1000);
  }
  GtkTreeModel *model = gtk_tree_view_get_model(GTK_TREE_VIEW(tree));
  GtkTreeIter row;
  g_assert_true(gtk_tree_model_get_iter_first(model, &row));
  /* A matching object may appear beneath its group. */
  GtkTreeIter child;
  while (gtk_tree_model_iter_children(model, &child, &row)) row = child;
  gtk_tree_selection_select_iter(gtk_tree_view_get_selection(GTK_TREE_VIEW(tree)), &row);
  char *id = NULL; gtk_tree_model_get(model, &row, 0, &id, -1);
  g_assert_true(g_hash_table_contains(a->selection, id));
  navigator_focus(a, id);
  g_assert_cmpfloat(a->zoom, >, 0);
  g_free(id);
  navigator_toggle(a, FALSE);
  g_assert_false(navigator_visible(a));
  g_assert_cmpint(gtk_tree_model_iter_n_children(model, NULL), ==, 0);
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
  if (kind == 1) {
    GdkEventButton e = {.type = GDK_BUTTON_PRESS,
                        .button = 1,
                        .x = sx,
                        .y = sy,
                        .state = state};
    button_press(a->area, &e, a);
  } else if (kind == 2) {
    GdkEventMotion e = {.x = sx, .y = sy, .state = state};
    motion(a->area, &e, a);
  } else {
    GdkEventButton e = {.button = 1, .x = sx, .y = sy, .state = state};
    button_release(a->area, &e, a);
  }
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
  g_assert_cmpfloat(doc_find(a->doc,"screen-a")->x,==,2100);
  g_assert_cmpfloat(doc_find(a->doc,"screen-button")->x,==,2150);
  drag(a,"select",2170,2140,2770,2040,0);
  g_assert_cmpstr(doc_find(a->doc,"screen-button")->screen,==,"screen-b");
  g_hash_table_remove_all(a->selection);selection_add(a,"screen-b");
  copy_selection(a,FALSE);
  char *text=gtk_clipboard_wait_for_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD));
  g_assert_nonnull(text);g_assert_nonnull(strstr(text,"\"sidesketch\":3"));
  guint before=a->doc->shapes->len;
  paste_text(a,text);g_assert_cmpuint(a->doc->shapes->len,==,before+2);
  App other={.doc=doc_new("Foreign"),.selection=g_hash_table_new_full(g_str_hash,g_str_equal,g_free,NULL)};
  paste_text(&other,text);g_assert_cmpuint(other.doc->shapes->len,==,2);
  Shape *frame=other.doc->shapes->pdata[0], *child=other.doc->shapes->pdata[1];
  g_assert_true(shape_is_frame(frame));g_assert_cmpstr(child->screen,==,frame->id);
  if(other.save_timer)g_source_remove(other.save_timer);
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
  GdkEventButton press = {
      .type = GDK_BUTTON_PRESS, .button = 1, .x = hx, .y = hy};
  button_press(a->area, &press, a);
  g_assert_true(a->dragging);
  GError *locked_error = NULL;
  JsonNode *locked_result = agent(
      a, "[{\"op\":\"move\",\"id\":\"screen-a\",\"dx\":1}]", &locked_error);
  g_assert_null(locked_result);
  g_assert_nonnull(strstr(locked_error->message, "BUSY"));
  g_clear_error(&locked_error);
  GdkEventMotion move = {.x = 2705 * a->zoom + a->pan_x,
                         .y = 2005 * a->zoom + a->pan_y};
  motion(a->area, &move, a);
  GdkEventButton release = {
      .type = GDK_BUTTON_RELEASE, .button = 1, .x = move.x, .y = move.y};
  button_release(a->area, &release, a);
  g_assert_false(a->dragging);
  g_assert_cmpstr(doc_find(a->doc, "login-next")->target, ==, "screen-b");
  g_hash_table_remove_all(a->selection);
  selection_add(a, "screen-a");
  GtkWidget *start_button = find_accessible(a->window, "Set starting screen");
  g_assert_nonnull(start_button);
  g_hash_table_remove_all(a->selection);
  selection_add(a, "screen-b");
  gtk_button_clicked(GTK_BUTTON(start_button));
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
  GdkEventKey tab = {.keyval = GDK_KEY_Tab};
  g_assert_false(key_press(a->window, &tab, a));
  GdkEventKey save = {.keyval = GDK_KEY_s, .state = GDK_CONTROL_MASK};
  g_assert_true(key_press(a->window, &save, a));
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
  GdkEventScroll wheel = {.type = GDK_SCROLL, .direction = GDK_SCROLL_DOWN};
  scroll(a->area, &wheel, a);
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
  GdkEventKey escape = {.keyval = GDK_KEY_Escape};
  key_press(a->window, &escape, a);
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
  prototype_exit(a);
  navigator_toggle(a, FALSE);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(prototype_toggle), FALSE);
  g_test_message("Prototype linking, scrolling, Back, BUSY guards and editor "
                 "restoration passed");
}
static GtkWidget *find_type(GtkWidget *w, GType type) {
  if (G_TYPE_CHECK_INSTANCE_TYPE(w, type))
    return w;
  if (GTK_IS_CONTAINER(w)) {
    GList *children = gtk_container_get_children(GTK_CONTAINER(w));
    for (GList *l = children; l; l = l->next) {
      GtkWidget *found = find_type(l->data, type);
      if (found) {
        g_list_free(children);
        return found;
      }
    }
    g_list_free(children);
  }
  return NULL;
}
static GtkWidget *find_accessible(GtkWidget *w, const char *name) {
  const char *actual = atk_object_get_name(gtk_widget_get_accessible(w));
  if (actual && !strcmp(actual, name))
    return w;
  if (GTK_IS_CONTAINER(w)) {
    GList *children = gtk_container_get_children(GTK_CONTAINER(w));
    for (GList *l = children; l; l = l->next) {
      GtkWidget *found = find_accessible(l->data, name);
      if (found) {
        g_list_free(children);
        return found;
      }
    }
    g_list_free(children);
  }
  return NULL;
}
static gboolean close_export(gpointer data) {
  static int step, resize_wait;
  GList *windows = gtk_window_list_toplevels();
  for (GList *l = windows; l; l = l->next)
    if (GTK_IS_DIALOG(l->data) && gtk_widget_get_visible(l->data)) {
      GtkWidget *combo = find_type(l->data, GTK_TYPE_COMBO_BOX_TEXT);
      g_assert_nonnull(combo);
      GtkWidget *advanced = find_type(l->data, GTK_TYPE_EXPANDER);
      g_assert_nonnull(advanced);
      GtkWidget *view = find_type(l->data, GTK_TYPE_TEXT_VIEW);
      g_assert_nonnull(view);
      if (gtk_combo_box_get_active(GTK_COMBO_BOX(combo)) != 2)
        g_assert_cmpint(gtk_text_buffer_get_char_count(
                            gtk_text_view_get_buffer(GTK_TEXT_VIEW(view))),
                        ==, 0);
      if (step == 0)
        g_assert_false(gtk_expander_get_expanded(GTK_EXPANDER(advanced)));
      GdkMonitor *monitor = gdk_display_get_monitor_at_window(
          gtk_widget_get_display(l->data), gtk_widget_get_window(l->data));
      GdkRectangle work;
      gdk_monitor_get_workarea(monitor, &work);
      int width = gtk_widget_get_allocated_width(l->data),
          height = gtk_widget_get_allocated_height(l->data);
      g_assert_cmpint(width, <=, work.width - 32);
      g_assert_cmpint(height, <=, work.height - 64);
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
        cairo_surface_t *surface =
            cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
        cairo_t *c = cairo_create(surface);
        gtk_widget_draw(l->data, c);
        cairo_destroy(c);
        char *path =
            g_strdup_printf("%s-%s.png", snapshot, step ? "small" : "normal");
        g_assert_cmpint(cairo_surface_write_to_png(surface, path), ==,
                        CAIRO_STATUS_SUCCESS);
        cairo_surface_destroy(surface);
        g_free(path);
      }
      const int responses[] = {GTK_RESPONSE_CANCEL, 10, GTK_RESPONSE_ACCEPT};
      for (guint i = 0; i < G_N_ELEMENTS(responses); i++) {
        GtkWidget *button =
            gtk_dialog_get_widget_for_response(l->data, responses[i]);
        int x, y;
        g_assert_true(
            gtk_widget_translate_coordinates(button, l->data, 0, 0, &x, &y));
        g_assert_cmpint(x, >=, 0);
        g_assert_cmpint(y, >=, 0);
        g_assert_cmpint(x + gtk_widget_get_allocated_width(button), <=, width);
        g_assert_cmpint(y + gtk_widget_get_allocated_height(button), <=,
                        height);
        gtk_widget_grab_focus(button);
        /* Check dialog focus even when the user is working in another window.
         */
        g_assert_true(gtk_window_get_focus(GTK_WINDOW(l->data)) == button);
      }
      if (step < 12) {
        const char *formats[] = {"svg", "png", "text"};
        gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo),
                                    formats[(step / 2) % 3]);
        gtk_expander_set_expanded(GTK_EXPANDER(advanced), step % 2);
        if (step == 6) {
          GdkGeometry small = {.max_width = 420, .max_height = 300};
          gtk_window_set_geometry_hints(GTK_WINDOW(l->data), NULL, &small,
                                        GDK_HINT_MAX_SIZE);
          gtk_window_set_default_size(GTK_WINDOW(l->data), 420, 300);
          gtk_window_resize(GTK_WINDOW(l->data), 420, 300);
          gtk_widget_queue_resize(l->data);
          resize_wait = 0;
        }
        step++;
        g_list_free(windows);
        return G_SOURCE_CONTINUE;
      }
      g_assert_cmpint(gtk_text_buffer_get_char_count(
                          gtk_text_view_get_buffer(GTK_TEXT_VIEW(view))),
                      >, 30);
      gtk_dialog_response(l->data, GTK_RESPONSE_CANCEL);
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
  for (GList *l = windows; l; l = l->next)
    if (GTK_IS_DIALOG(l->data) && gtk_widget_get_visible(l->data)) {
      GtkWidget *view = find_type(l->data, GTK_TYPE_TEXT_VIEW);
      g_assert_nonnull(view);
      gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)),
                               dialog_label, -1);
      gtk_dialog_response(l->data, GTK_RESPONSE_OK);
      break;
    }
  g_list_free(windows);
  return G_SOURCE_REMOVE;
}
static gboolean set_typography(gpointer data) {
  App *a = data;
  g_assert_cmpuint(g_hash_table_size(a->locked), >, 0);
  GList *windows = gtk_window_list_toplevels();
  for (GList *l = windows; l; l = l->next)
    if (GTK_IS_DIALOG(l->data) && gtk_widget_get_visible(l->data)) {
      GtkWidget *grid = find_type(l->data, GTK_TYPE_GRID);
      g_assert_nonnull(grid);
      GtkWidget *spin = gtk_grid_get_child_at(GTK_GRID(grid), 1, 1);
      g_assert_nonnull(spin);
      gtk_spin_button_set_value(GTK_SPIN_BUTTON(spin), 18);
      gtk_dialog_response(l->data, GTK_RESPONSE_OK);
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
  GList *buttons = gtk_container_get_children(GTK_CONTAINER(a->toolbar));
  g_assert_true(gtk_widget_get_visible(buttons->data));
  g_list_free(buttons);
  gtk_popover_popup(GTK_POPOVER(a->popover));
  gtk_button_clicked(GTK_BUTTON(a->toolbar_toggle));
  g_assert_true(a->toolbar_hidden);
  g_assert_false(gtk_widget_get_visible(a->toolbar));
  g_assert_false(gtk_widget_get_visible(a->popover));
  GtkAllocation orig_alloc, small = {.width = 640, .height = 480};
  gtk_widget_get_allocation(a->area, &orig_alloc);
  responsive(a->area, &small, a);
  int minimum, natural;
  gtk_widget_show(a->toolbar);
  gtk_widget_get_preferred_width(a->toolbar, &minimum, &natural);
  gtk_widget_hide(a->toolbar);
  g_assert_cmpint(minimum, >, 0);
  g_test_message("compact toolbar preferred=%d/%d", minimum, natural);
  g_assert_cmpint(natural, <=, 640);
  responsive(a->area, &orig_alloc, a);
  g_assert_cmpfloat_with_epsilon(a->pan_x, px, 1e-6);
  g_assert_cmpfloat_with_epsilon(a->pan_y, py, 1e-6);
  app_refresh(a);
  gtk_widget_show_all(a->window);
  g_assert_false(gtk_widget_get_visible(a->toolbar));
  g_assert_true(gtk_widget_get_visible(a->toolbar_toggle));
  char *settings = NULL;
  g_assert_true(g_file_get_contents(a->settings_path, &settings, NULL, NULL));
  JsonNode *node = json_parse(settings, NULL);
  g_assert_true(jbool(json_node_get_object(node), "toolbar_hidden", FALSE));
  json_node_free(node);
  g_free(settings);
  gtk_widget_grab_focus(a->area);
  GdkEventKey event = {.keyval = GDK_KEY_backslash, .state = GDK_CONTROL_MASK};
  g_assert_true(key_press(a->window, &event, a));
  g_assert_false(a->toolbar_hidden);
  g_assert_true(gtk_widget_get_visible(a->toolbar));
  g_assert_cmpuint(a->doc->rev, ==, revision);
  g_assert_cmpint(a->doc->dirty, ==, dirty);
  g_assert_cmpfloat(a->zoom, ==, zoom);
  g_assert_cmpfloat(a->pan_x, ==, px);
  g_assert_cmpfloat(a->pan_y, ==, py);
  if (original)
    toggle_toolbar(a);
  GtkAllocation allocation;
  gtk_widget_get_allocation(a->area, &allocation);
  a->compact = -1;
  responsive(a->area, &allocation, a);
}

static void pump_gtk(void) {
  while (gtk_events_pending())
    gtk_main_iteration();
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
    if (GTK_IS_CONTAINER(w)) {
      GList *children = gtk_container_get_children(GTK_CONTAINER(w));
      for (GList *l = children; l; l = l->next)
        g_queue_push_tail(&q, l->data);
      g_list_free(children);
    }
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
    if (GTK_IS_BUTTON(w) &&
        gtk_style_context_has_class(gtk_widget_get_style_context(w), "active"))
      active++;
    if (GTK_IS_CONTAINER(w)) {
      GList *children = gtk_container_get_children(GTK_CONTAINER(w));
      for (GList *l = children; l; l = l->next)
        g_queue_push_tail(&q, l->data);
      g_list_free(children);
    }
  }
  g_queue_clear(&q);
  return active;
}

static void settle_layout_until(App *a, int expected_w) {
  gint64 deadline = g_get_monotonic_time() + 1500000;
  int win_w = gtk_widget_get_allocated_width(a->window);
  while (g_get_monotonic_time() < deadline) {
    while (gtk_events_pending())
      gtk_main_iteration();
    if (expected_w < 0 ? (a->width > 0 && a->width < win_w)
                       : (a->width == expected_w && a->width > 0))
      break;
    g_usleep(2000);
  }
  gint64 tail = g_get_monotonic_time() + 50000;
  while (g_get_monotonic_time() < tail) {
    while (gtk_events_pending())
      gtk_main_iteration();
    g_usleep(2000);
  }
}

static void cp1_shell_interactions(App *a, const char *target_id) {
  ui_shell_set_objects(a, FALSE, TRUE, FALSE);
  ui_shell_set_properties(a, FALSE, TRUE);
  GtkAllocation actual_win;
  gtk_widget_get_allocation(a->window, &actual_win);
  GtkAllocation wide = {.width = 1280, .height = 800};
  window_size_allocate(a->window, &wide, a);
  pump_gtk();
  if (gtk_widget_get_allocated_width(a->window) < 900)
    window_size_allocate(a->window, &wide, a);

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
  gtk_button_clicked(GTK_BUTTON(ui_shell_status_properties_button(a)));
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
  GdkEventKey f2 = {.keyval = GDK_KEY_F2, .state = 0};
  g_assert_true(key_press(a->window, &f2, a));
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
  GtkTreeModel *nav_model = gtk_tree_view_get_model(GTK_TREE_VIEW(nav_tree));
  g_assert_cmpint(gtk_tree_model_iter_n_children(nav_model, NULL), >, 0);
  ui_shell_set_objects(a, FALSE, TRUE, FALSE);
  pump_gtk();
  g_assert_false(ui_shell_objects_visible(a));
  g_assert_false(navigator_visible(a));
  g_assert_cmpint(gtk_tree_model_iter_n_children(nav_model, NULL), ==, 0);
  ui_shell_set_objects(a, TRUE, TRUE, FALSE);
  pump_gtk();
  g_assert_cmpint(gtk_tree_model_iter_n_children(nav_model, NULL), >, 0);

  Shape *target = doc_find(a->doc, target_id);
  g_assert_nonnull(target);
  set_tool(a, "select");
  g_hash_table_remove_all(a->selection);
  double sx = (target->x + target->w / 2.0) * a->zoom + a->pan_x;
  double sy = (target->y + target->h / 2.0) * a->zoom + a->pan_y;
  GdkEventButton down = {.type = GDK_BUTTON_PRESS, .button = 1, .x = sx, .y = sy};
  GdkEventButton up = {.type = GDK_BUTTON_RELEASE, .button = 1, .x = sx, .y = sy};
  button_press(a->area, &down, a);
  button_release(a->area, &up, a);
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
  GtkAllocation narrow = {.width = 680, .height = 760};
  window_size_allocate(a->window, &narrow, a);
  ui_shell_flush_layout(a);
  g_assert_true(ui_shell_objects_visible(a));
  g_assert_false(ui_shell_properties_visible(a));
  g_assert_true(gtk_widget_get_visible(ui_shell_overflow_button(a)));

  GtkAllocation mid = {.width = 760, .height = 760};
  window_size_allocate(a->window, &mid, a);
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

  window_size_allocate(a->window, &wide, a);
  ui_shell_flush_layout(a);
  pump_gtk();
  g_assert_true(ui_shell_objects_visible(a));
  g_assert_true(ui_shell_properties_visible(a));
  g_assert_false(gtk_widget_get_visible(ui_shell_overflow_button(a)));
  (void)actual_win;

  /* 4. Keyboard focus safety: Tab does not hide UI inside entries, buttons,
   * or with modifiers; only plain Tab on canvas toggles Hide/Restore. */
  ui_shell_set_objects(a, TRUE, TRUE, TRUE);
  g_assert_true(GTK_IS_ENTRY(gtk_window_get_focus(GTK_WINDOW(a->window))));
  GdkEventKey tab = {.keyval = GDK_KEY_Tab, .state = 0};
  g_assert_false(key_press(a->window, &tab, a));
  g_assert_false(ui_shell_interface_hidden(a));

  gtk_widget_grab_focus(ui_shell_properties_button(a));
  g_assert_false(key_press(a->window, &tab, a));
  g_assert_false(ui_shell_interface_hidden(a));

  gtk_widget_grab_focus(a->area);
  GdkEventKey mod_tab = {.keyval = GDK_KEY_Tab, .state = GDK_SHIFT_MASK};
  key_press(a->window, &mod_tab, a);
  g_assert_false(ui_shell_interface_hidden(a));

  g_assert_true(key_press(a->window, &tab, a));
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
  GdkEventKey esc = {.keyval = GDK_KEY_Escape, .state = 0};
  g_assert_true(key_press(a->window, &esc, a));
  pump_gtk();
  g_assert_false(ui_shell_interface_hidden(a));
  g_assert_true(g_hash_table_contains(a->selection, target_id));
  g_assert_true(ui_shell_objects_visible(a));
  g_assert_true(ui_shell_properties_visible(a));
  g_assert_true(key_press(a->window, &esc, a));
  g_assert_cmpuint(g_hash_table_size(a->selection), ==, 0);

  /* Clicking Show interface pill restores interface. */
  gtk_widget_grab_focus(a->area);
  g_assert_true(key_press(a->window, &tab, a));
  g_assert_true(ui_shell_interface_hidden(a));
  gtk_button_clicked(GTK_BUTTON(ui_shell_restore_button(a)));
  g_assert_false(ui_shell_interface_hidden(a));

  /* 5. Prototype Play hides shell chrome/panels and restores exact panels AND
   * exact pre-Play camera even after real GTK layout events settle. */
  ui_shell_set_objects(a, FALSE, TRUE, FALSE);
  ui_shell_set_properties(a, TRUE, TRUE);
  int win_w = gtk_widget_get_allocated_width(a->window);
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
  g_assert_false(key_press(a->window, &tab, a));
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
  g_assert_true(gtk_style_context_has_class(
      gtk_widget_get_style_context(ui_shell_save_badge(a)), "error"));
  a->save_failed = FALSE;
  app_refresh(a);

  ui_shell_set_objects(a, FALSE, TRUE, FALSE);
  ui_shell_set_properties(a, FALSE, TRUE);
}

static guint count_tree_rows(GtkTreeModel *model, GtkTreeIter *parent) {
  guint total = 0;
  GtkTreeIter iter;
  if (!gtk_tree_model_iter_children(model, &iter, parent))
    return 0;
  do {
    total += 1 + count_tree_rows(model, &iter);
  } while (gtk_tree_model_iter_next(model, &iter));
  return total;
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

  GtkTreeModel *model = gtk_tree_view_get_model(GTK_TREE_VIEW(nav_tree));
  g_assert_nonnull(model);
  g_assert_false(navigator_visible(a));
  g_assert_cmpuint(count_tree_rows(model, NULL), ==, 0);
  g_assert_false(navigator_has_pending_update(a));

  /* Open Objects tab and verify shared single-model population + Screens count. */
  ui_shell_set_objects(a, TRUE, TRUE, FALSE);
  pump_navigator(a);
  g_assert_true(navigator_visible(a));
  g_assert_false(navigator_is_screens_tab(a));
  g_assert_false(gtk_widget_get_visible(start_btn));
  char *expected_scr_lbl = g_strdup_printf("Screens %u", a->doc->frame_count);
  g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(tab_scr)), ==, expected_scr_lbl);
  g_free(expected_scr_lbl);
  guint all_rows = count_tree_rows(model, NULL);
  g_assert_cmpuint(all_rows, >=, a->doc->frame_count);

  /* Switch to Screens tab on the same model: only root frame rows remain. */
  gtk_button_clicked(GTK_BUTTON(tab_scr));
  pump_navigator(a);
  g_assert_true(navigator_is_screens_tab(a));
  g_assert_true(gtk_tree_view_get_model(GTK_TREE_VIEW(nav_tree)) == model);
  g_assert_true(gtk_widget_get_visible(start_btn));
  g_assert_cmpint(gtk_tree_model_iter_n_children(model, NULL), ==,
                  (gint)a->doc->frame_count);
  g_assert_cmpuint(count_tree_rows(model, NULL), ==, a->doc->frame_count);

  /* Select first screen row and toggle starting screen cleanly from Screens tab. */
  GtkTreeIter first_scr;
  g_assert_true(gtk_tree_model_get_iter_first(model, &first_scr));
  char *first_id = NULL, *first_text = NULL;
  gtk_tree_model_get(model, &first_scr, 0, &first_id, 1, &first_text, -1);
  g_assert_nonnull(first_id);
  gtk_tree_selection_select_iter(
      gtk_tree_view_get_selection(GTK_TREE_VIEW(nav_tree)), &first_scr);
  pump_gtk();
  g_assert_true(g_hash_table_contains(a->selection, first_id));
  g_assert_true(gtk_widget_get_sensitive(start_btn));
  gtk_button_clicked(GTK_BUTTON(start_btn));
  pump_navigator(a);
  g_assert_true(doc_find(a->doc, first_id)->prototype_start);
  g_assert_true(gtk_tree_model_get_iter_first(model, &first_scr));
  g_free(first_text);
  gtk_tree_model_get(model, &first_scr, 1, &first_text, -1);
  g_assert_true(g_str_has_prefix(first_text, "▶ "));
  g_free(first_text);
  g_free(first_id);

  /* Verify + Add screen popover contains frame/preset/assign/unframe actions. */
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(add_btn), TRUE);
  pump_gtk();
  GtkPopover *add_pop = gtk_menu_button_get_popover(GTK_MENU_BUTTON(add_btn));
  g_assert_nonnull(add_pop);
  g_assert_true(gtk_widget_get_visible(GTK_WIDGET(add_pop)));
  g_assert_nonnull(find_accessible(GTK_WIDGET(add_pop), "Phone · 390 × 844…"));
  g_assert_nonnull(
      find_accessible(GTK_WIDGET(add_pop), "Move selection to screen…"));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(add_btn), FALSE);
  pump_gtk();

  /* Case-insensitive label & ID search inside Screens tab, then return to Objects. */
  gtk_entry_set_text(GTK_ENTRY(nav_search), "screen-b");
  gint64 search_wait = g_get_monotonic_time() + 250000;
  while (g_get_monotonic_time() < search_wait) {
    pump_gtk();
    g_usleep(1000);
  }
  pump_navigator(a);
  g_assert_cmpint(gtk_tree_model_iter_n_children(model, NULL), ==, 1);
  gtk_entry_set_text(GTK_ENTRY(nav_search), "");
  search_wait = g_get_monotonic_time() + 250000;
  while (g_get_monotonic_time() < search_wait) {
    pump_gtk();
    g_usleep(1000);
  }
  pump_navigator(a);
  gtk_button_clicked(GTK_BUTTON(tab_obj));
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
  gtk_entry_set_text(GTK_ENTRY(nav_search), "Question");
  g_assert_true(navigator_has_pending_update(a));
  gtk_button_clicked(GTK_BUTTON(close_btn));
  pump_gtk();
  g_assert_false(navigator_visible(a));
  g_assert_cmpuint(count_tree_rows(model, NULL), ==, 0);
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

  gtk_entry_set_text(GTK_ENTRY(nav_search), "");
  g_assert_true(switch_doc(a, big));
  pump_gtk();
  g_assert_false(navigator_visible(a));
  g_assert_cmpuint(count_tree_rows(model, NULL), ==, 0);
  g_assert_false(navigator_has_pending_update(a));

  /* Open Objects on 10k doc, inject an external edit mid-chunked rebuild,
   * verify bounded completion and exact count (4 screens + 1 group + 10001 items). */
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
  g_assert_cmpint(gtk_tree_model_iter_n_children(model, NULL), ==, 4);
  g_assert_cmpuint(count_tree_rows(model, NULL), ==, 4 + 1 + 9996);

  /* Search in 10k doc finds Needle10kTarget under its screen, then closes cleanly. */
  gtk_entry_set_text(GTK_ENTRY(nav_search), "Needle10k");
  search_wait = g_get_monotonic_time() + 250000;
  while (g_get_monotonic_time() < search_wait) {
    pump_gtk();
    g_usleep(1000);
  }
  pump_navigator(a);
  g_assert_cmpint(gtk_tree_model_iter_n_children(model, NULL), ==, 1);
  g_assert_cmpuint(count_tree_rows(model, NULL), ==, 2);

  gtk_entry_set_text(GTK_ENTRY(nav_search), "");
  search_wait = g_get_monotonic_time() + 250000;
  while (g_get_monotonic_time() < search_wait) {
    pump_gtk();
    g_usleep(1000);
  }
  pump_navigator(a);

  gtk_button_clicked(GTK_BUTTON(tab_scr));
  pump_navigator(a);
  g_assert_cmpint(gtk_tree_model_iter_n_children(model, NULL), ==, 4);
  g_assert_cmpuint(count_tree_rows(model, NULL), ==, 4);

  gtk_button_clicked(GTK_BUTTON(close_btn));
  pump_gtk();
  g_assert_false(navigator_visible(a));
  g_assert_cmpuint(count_tree_rows(model, NULL), ==, 0);
  g_assert_false(navigator_has_pending_update(a));
}

static gboolean set_visual(gpointer data) {
  App *a = data;
  g_assert_cmpuint(g_hash_table_size(a->locked), >, 0);
  GList *windows = gtk_window_list_toplevels();
  for (GList *l = windows; l; l = l->next)
    if (GTK_IS_DIALOG(l->data) && gtk_widget_get_visible(l->data)) {
      GtkWidget *grid = find_type(l->data, GTK_TYPE_GRID);
      g_assert_nonnull(grid);
      gtk_spin_button_set_value(
          GTK_SPIN_BUTTON(gtk_grid_get_child_at(GTK_GRID(grid), 1, 0)), 24);
      gtk_toggle_button_set_active(
          GTK_TOGGLE_BUTTON(gtk_grid_get_child_at(GTK_GRID(grid), 0, 5)), TRUE);
      gtk_dialog_response(l->data, GTK_RESPONSE_OK);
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
  Shape *box = doc_find(a->doc, "visual-ui-box");
  g_assert_true(visual_has_gradient(box->visual));
  g_assert_cmpfloat(visual_radius(box->visual, 0), ==, 24);
  g_timeout_add(50, set_typography, a);
  typography_dialog(a);
  g_assert_true(visual_has_gradient(doc_find(a->doc, "visual-ui-box")->visual));
  selection_add(a, "visual-ui-icon");
  selection_add(a, "visual-ui-edge");
  copy_selection(a, FALSE);
  GtkClipboard *cb = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
  GtkSelectionData *data = gtk_clipboard_wait_for_contents(
      cb, gdk_atom_intern_static_string(SHAPE_MIME));
  g_assert_nonnull(data);
  g_assert_cmpint(gtk_selection_data_get_length(data), >, 0);
  gtk_selection_data_free(data);
  char *legacy = gtk_clipboard_wait_for_text(cb);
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
  gtk_clipboard_clear(cb);
  app_changed(a, "human");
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
  GtkClipboard *cb = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
  gtk_clipboard_set_text(cb, "keep previous clipboard", -1);
  g_hash_table_remove_all(a->selection);
  action(a, "copy-svg");
  char *text = gtk_clipboard_wait_for_text(cb);
  g_assert_cmpstr(text, ==, "keep previous clipboard");
  g_free(text);
  selection_add(a, "svg-ui-a");
  selection_add(a, "svg-ui-edge");
  a->dragging = TRUE;
  copy_svg_selection(a);
  a->dragging = FALSE;
  text = gtk_clipboard_wait_for_text(cb);
  g_assert_cmpstr(text, ==, "keep previous clipboard");
  g_free(text);
  char *before = doc_serialize(a->doc, NULL);
  double z = a->zoom, px = a->pan_x, py = a->pan_y;
  GdkEventKey key = {.keyval = GDK_KEY_C,
                     .state = GDK_CONTROL_MASK | GDK_SHIFT_MASK};
  g_assert_true(key_press(a->window, &key, a));
  char *after = doc_serialize(a->doc, NULL);
  g_assert_cmpstr(before, ==, after);
  g_free(before);
  g_free(after);
  g_assert_cmpfloat(a->zoom, ==, z);
  g_assert_cmpfloat(a->pan_x, ==, px);
  g_assert_cmpfloat(a->pan_y, ==, py);
  GtkSelectionData *data = gtk_clipboard_wait_for_contents(
      cb, gdk_atom_intern_static_string(SVG_MIME));
  g_assert_nonnull(data);
  gint length = gtk_selection_data_get_length(data);
  g_assert_cmpint(length, >, 0);
  g_assert_cmpuint(length, <=, LD_MAX_CLIPBOARD);
  text = gtk_clipboard_wait_for_text(cb);
  g_assert_nonnull(strstr(text, "<svg"));
  g_assert_null(strstr(text, "<text"));
  g_assert_null(strstr(text, "<image"));
  g_assert_cmpuint(strlen(text), ==, (gsize)length);
  g_assert_cmpmem(text, length, gtk_selection_data_get_data(data), length);
  GtkSelectionData *plain = gtk_clipboard_wait_for_contents(
      cb, gdk_atom_intern_static_string("text/plain;charset=utf-8"));
  g_assert_nonnull(plain);
  g_assert_cmpint(gtk_selection_data_get_length(plain), ==, length);
  g_assert_cmpmem(text, length, gtk_selection_data_get_data(plain), length);
  gtk_selection_data_free(plain);
  const char *artifact = g_getenv("SIDESKETCH_SVG_COPY_UI_ARTIFACT");
  if (artifact)
    g_assert_true(g_file_set_contents(artifact, text, length, NULL));
  g_free(text);
  gtk_selection_data_free(data);
  data = gtk_clipboard_wait_for_contents(
      cb, gdk_atom_intern_static_string(SHAPE_MIME));
  g_assert_nonnull(data);
  char *native = g_strndup((const char *)gtk_selection_data_get_data(data),
                           gtk_selection_data_get_length(data));
  gtk_selection_data_free(data);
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
  key.state = GDK_CONTROL_MASK;
  g_assert_true(key_press(a->window, &key, a));
  text = gtk_clipboard_wait_for_text(cb);
  g_assert_nonnull(strstr(text, "\"sidesketch\""));
  g_assert_null(strstr(text, "<svg"));
  g_free(text);
  /* Stop before rendering if the native representation alone exceeds 4 MiB. */
  gtk_clipboard_set_text(cb, "keep previous clipboard", -1);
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
  text = gtk_clipboard_wait_for_text(cb);
  g_assert_cmpstr(text, ==, "keep previous clipboard");
  g_free(text);
  g_assert_nonnull(strstr(gtk_label_get_text(GTK_LABEL(a->status)), "4 MiB"));
  g_ptr_array_set_size(a->doc->shapes, count);
  g_hash_table_remove_all(a->selection);
  gtk_clipboard_clear(cb);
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
  g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(a->html_status)), ==,
                  "HTML page");
  drag(a, "select", 2060, 2020, 2080, 2030, 0);
  g_assert_true(
      ((HtmlPage *)g_hash_table_lookup(a->doc->html_pages, "ui-page"))->paused);
  g_assert_cmpstr(gtk_button_get_label(GTK_BUTTON(a->html_status)), ==,
                  "HTML paused");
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
  gboolean checked;
} SaveFolderCheck;
static gboolean check_save_folder(gpointer data) {
  SaveFolderCheck *check = data;
  g_assert_cmpuint(check->attempts++, <, 80);
  GList *windows = gtk_window_list_toplevels();
  for (GList *l = windows; l; l = l->next) {
    if (!GTK_IS_FILE_CHOOSER(l->data) || !gtk_widget_get_visible(l->data))
      continue;
    char *folder =
        gtk_file_chooser_get_current_folder(GTK_FILE_CHOOSER(l->data));
    gboolean matches = !g_strcmp0(folder, check->folder);
    g_free(folder);
    if (matches) {
      check->checked = TRUE;
      gtk_dialog_response(GTK_DIALOG(l->data), GTK_RESPONSE_CANCEL);
      g_list_free(windows);
      return G_SOURCE_REMOVE;
    }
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
  view_changed(a);
  guint source = a->view_timer;
  gint64 deadline = g_source_get_ready_time(
      g_main_context_find_source_by_id(NULL, source));
  g_usleep(2000);
  view_changed(a);
  g_assert_cmpuint(a->view_timer, ==, source);
  g_assert_cmpint(g_source_get_ready_time(
      g_main_context_find_source_by_id(NULL, source)), >, deadline);
  wait_navigation(a);
  a->space = TRUE;
  a->panning = TRUE;
  view_changed(a);
  gtk_widget_queue_draw(a->area);
  wait_navigation(a);
  /* A stationary held pan must already have rebuilt a sharp viewport. */
  g_assert_true(a->panning);
  g_assert_cmpuint(scene_cache_bytes(a->scene), >=,
                   (gsize)a->width * a->height * 4);
  GdkEventKey release = {.keyval = GDK_KEY_space};
  key_release(a->window, &release, a);
  g_assert_false(a->panning);
  g_assert_cmpuint(a->view_timer, ==, 0);
  wait_navigation(a);
  a->panning = TRUE;
  focus_out(a->window, NULL, a);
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
  gtk_widget_hide(a->area);
  g_assert_cmpuint(a->view_timer, ==, 0);
  g_assert_cmpuint(a->raster_timer, ==, 0);
  gtk_widget_show(a->area);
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
  GtkAllocation wide = {.width = 1320, .height = 840};
  window_size_allocate(a->window, &wide, a);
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
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(grid_chk), !orig_grid);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(snap_chk), !orig_snap);
  pump_gtk();
  g_assert_cmpint(a->grid, ==, !orig_grid);
  g_assert_cmpint(a->snap, ==, !orig_snap);
  g_assert_cmpuint(a->doc->rev, ==, orig_rev);
  g_assert_cmpint(a->doc->dirty, ==, orig_dirty);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(grid_chk), orig_grid);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(snap_chk), orig_snap);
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
  g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(el)), ==, "CTA");

  gtk_widget_grab_focus(ex);
  gtk_entry_set_text(GTK_ENTRY(ex), "1860");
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
  gtk_entry_set_text(GTK_ENTRY(ex), "1860.0");
  g_signal_emit_by_name(ex, "activate");
  pump_gtk();
  g_assert_cmpuint(a->doc->rev, ==, rev_after_x);
  g_assert_cmpuint(a->doc->undo.length, ==, undo_before_noop);

  /* Blur (focus-out) commits dirty Radius and Opacity. */
  gtk_widget_grab_focus(er);
  gtk_entry_set_text(GTK_ENTRY(er), "20");
  gtk_widget_grab_focus(eo);
  pump_gtk();
  g_assert_cmpfloat_with_epsilon(
      visual_radius(doc_find(a->doc, "cp3-child")->visual, 0), 20.0, 1e-6);

  gtk_entry_set_text(GTK_ENTRY(eo), "65");
  gtk_widget_grab_focus(el);
  pump_gtk();
  g_assert_cmpfloat_with_epsilon(doc_find(a->doc, "cp3-child")->fill_opacity,
                                 0.65, 1e-4);

  /* Escape reverts focused dirty entry without revising the document. */
  guint64 rev_before_esc = a->doc->rev;
  gtk_widget_grab_focus(el);
  gtk_entry_set_text(GTK_ENTRY(el), "Abandoned Label");
  GdkEventKey esc = {.keyval = GDK_KEY_Escape, .state = 0};
  g_assert_true(key_press(a->window, &esc, a));
  pump_gtk();
  g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(el)), ==, "CTA");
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
  gtk_entry_set_text(GTK_ENTRY(ew), "-25");
  g_signal_emit_by_name(ew, "activate");
  pump_gtk();
  g_assert_cmpstr(ui_inspector_error_text(a), !=, "");
  g_assert_true(gtk_window_get_focus(GTK_WINDOW(a->window)) == ew);
  g_assert_cmpfloat_with_epsilon(doc_find(a->doc, "cp3-child")->w, orig_w, 1e-6);
  g_assert_cmpuint(a->doc->rev, ==, rev_before_bad);

  GdkEventKey ctrl_s = {.keyval = GDK_KEY_s, .state = GDK_CONTROL_MASK};
  g_assert_true(key_press(a->window, &ctrl_s, a));
  pump_gtk();
  g_assert_true(gtk_window_get_focus(GTK_WINDOW(a->window)) == ew);
  g_assert_cmpuint(a->doc->rev, ==, rev_before_bad);

  gtk_entry_set_text(GTK_ENTRY(ew), "210");
  g_assert_true(key_press(a->window, &ctrl_s, a));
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
  gtk_entry_set_text(GTK_ENTRY(ex), "1850");
  g_signal_emit_by_name(ex, "activate");
  pump_gtk();
  fr = doc_find(a->doc, "cp3-frame");
  ch = doc_find(a->doc, "cp3-child");
  g_assert_cmpfloat_with_epsilon(fr->x, 1850.0, 1e-6);
  g_assert_cmpfloat_with_epsilon(ch->x - fr->x, child_dx_before, 1e-6);

  gtk_widget_grab_focus(ew);
  gtk_entry_set_text(GTK_ENTRY(ew), "430");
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
  gtk_button_clicked(GTK_BUTTON(elbow_btn));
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
  g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(efill)), ==, "");
  g_assert_cmpstr(gtk_entry_get_placeholder_text(GTK_ENTRY(efill)), ==, "Mixed");
  gtk_widget_grab_focus(estroke);
  gtk_entry_set_text(GTK_ENTRY(estroke), "#b5a4ff");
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
  gtk_entry_set_text(GTK_ENTRY(el), "Stale Human Edit");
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
  gtk_entry_set_text(GTK_ENTRY(el), "Abandoned On Switch");
  g_hash_table_remove_all(a->selection);
  selection_add(a, "cp3-other");
  app_refresh(a);
  pump_gtk();
  g_assert_cmpstr(doc_find(a->doc, "cp3-child")->label, ==, "Agent Live");
  g_assert_cmpstr(doc_find(a->doc, "cp3-other")->label, ==, "Badge");
  g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(el)), ==, "Badge");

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
  gtk_button_clicked(GTK_BUTTON(paint_btn));
  pump_gtk();
  g_assert_true(visual_has_gradient(doc_find(a->doc, "cp3-child")->visual));
  GtkWidget *typo_btn =
      find_accessible(ui_inspector_panel(a), "Text and fill");
  g_assert_nonnull(typo_btn);
  g_timeout_add(50, set_typography, a);
  gtk_button_clicked(GTK_BUTTON(typo_btn));
  pump_gtk();
  g_assert_cmpfloat_with_epsilon(doc_find(a->doc, "cp3-child")->font_size, 18.0,
                                 1e-6);

  /* Switching documents while an inspector field is dirty cancels cleanly. */
  el = insp_entry(a, "prop-label");
  gtk_widget_grab_focus(el);
  gtk_entry_set_text(GTK_ENTRY(el), "Abandoned On Doc Switch");
  Doc *cp3_next = doc_new("CP3 Next Doc");
  cp3_next->path =
      g_build_filename(g_get_user_data_dir(), "cp3-next.ldv.json", NULL);
  g_assert_true(switch_doc(a, cp3_next));
  pump_gtk();
  g_assert_cmpstr(ui_inspector_error_text(a), ==, "");
  g_assert_cmpstr(gtk_entry_get_text(GTK_ENTRY(insp_entry(a, "prop-label"))),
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
static void cp4_themes(App *a) {
  g_assert_cmpstr(ui_theme_name(a), ==, "dark");
  g_assert_false(ui_theme_is_light(a));
  gboolean prefer_dark = FALSE;
  g_object_get(gtk_settings_get_default(), "gtk-application-prefer-dark-theme",
               &prefer_dark, NULL);
  g_assert_true(prefer_dark);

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
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(menu_btn), TRUE);
  pump_gtk();
  GtkWidget *light_btn = find_accessible(GTK_WIDGET(pop), "Light theme");
  g_assert_nonnull(light_btn);
  gtk_button_clicked(GTK_BUTTON(light_btn));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(menu_btn), FALSE);
  pump_gtk();

  g_assert_cmpstr(ui_theme_name(a), ==, "light");
  g_assert_true(ui_theme_is_light(a));
  g_object_get(gtk_settings_get_default(), "gtk-application-prefer-dark-theme",
               &prefer_dark, NULL);
  g_assert_false(prefer_dark);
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
  gtk_widget_draw(a->area, cr);
  cairo_destroy(cr);
  cairo_surface_destroy(shot);

  g_assert_true(prototype_play(a));
  pump_gtk();
  g_assert_true(a->playing);
  cairo_surface_t *pshot = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
                                                      a->width, a->height);
  cairo_t *pcr = cairo_create(pshot);
  gtk_widget_draw(a->area, pcr);
  cairo_destroy(pcr);
  cairo_surface_destroy(pshot);
  prototype_exit(a);
  pump_gtk();
  g_assert_false(a->playing);

  gtk_window_resize(GTK_WINDOW(a->window), 680, 760);
  pump_gtk();
  g_assert_true(ui_shell_properties_visible(a));
  ui_shell_set_properties(a, FALSE, TRUE);
  gtk_window_resize(GTK_WINDOW(a->window), 1280, 800);
  pump_gtk();

  /* Switch back to Dark and confirm export output & document invariance. */
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(menu_btn), TRUE);
  pump_gtk();
  GtkWidget *dark_btn = find_accessible(GTK_WIDGET(pop), "Dark theme");
  g_assert_nonnull(dark_btn);
  gtk_button_clicked(GTK_BUTTON(dark_btn));
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(menu_btn), FALSE);
  pump_gtk();

  g_assert_cmpstr(ui_theme_name(a), ==, "dark");
  g_assert_false(ui_theme_is_light(a));
  g_object_get(gtk_settings_get_default(), "gtk-application-prefer-dark-theme",
               &prefer_dark, NULL);
  g_assert_true(prefer_dark);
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
  int response;
  gboolean is_chooser;
  const char *choose_path;
  gboolean *wait_for;
  gboolean done;
  int attempts;
} DialogAuto;
static gboolean auto_respond_dialog(gpointer data) {
  DialogAuto *d = data;
  if (++d->attempts > 80)
    return G_SOURCE_REMOVE;
  if (d->wait_for && !*d->wait_for)
    return G_SOURCE_CONTINUE;
  GList *wins = gtk_window_list_toplevels();
  for (GList *l = wins; l; l = l->next) {
    if (!GTK_IS_DIALOG(l->data) || !gtk_widget_get_visible(l->data))
      continue;
    if (d->is_chooser && !GTK_IS_FILE_CHOOSER(l->data))
      continue;
    if (!d->is_chooser && GTK_IS_FILE_CHOOSER(l->data))
      continue;
    if (d->is_chooser && d->choose_path)
      gtk_file_chooser_set_filename(GTK_FILE_CHOOSER(l->data), d->choose_path);
    d->done = TRUE;
    gtk_dialog_response(GTK_DIALOG(l->data), d->response);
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
    if (GTK_IS_CONTAINER(w)) {
      GList *ch = gtk_container_get_children(GTK_CONTAINER(w));
      for (GList *l = ch; l; l = l->next)
        g_queue_push_tail(&q, l->data);
      g_list_free(ch);
    }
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
      if (lbl && !strcmp(lbl, text)) {
        g_queue_clear(&q);
        return w;
      }
    }
    if (GTK_IS_CONTAINER(w)) {
      GList *ch = gtk_container_get_children(GTK_CONTAINER(w));
      for (GList *l = ch; l; l = l->next)
        g_queue_push_tail(&q, l->data);
      g_list_free(ch);
    }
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
  gtk_button_clicked(GTK_BUTTON(home_theme));
  pump_gtk();
  g_assert_true(ui_theme_is_light(a) == !was_light);
  gtk_button_clicked(GTK_BUTTON(home_theme));
  pump_gtk();
  g_assert_true(ui_theme_is_light(a) == was_light);

  gtk_button_clicked(GTK_BUTTON(ret));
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
  gtk_button_clicked(GTK_BUTTON(rem_btn));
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
  gtk_entry_set_text(GTK_ENTRY(search_check), "CP5 Disc 01");
  pump_gtk();
  g_assert_cmpuint(count_list_rows(home_root), ==, 0);
  gtk_entry_set_text(GTK_ENTRY(search_check), "");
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
  gtk_entry_set_text(GTK_ENTRY(search), "CP5 Disc 12");
  pump_gtk();
  guint filtered_rows = count_list_rows(home_root);
  g_assert_cmpuint(filtered_rows, ==, 1);
  gtk_entry_set_text(GTK_ENTRY(search), "");
  pump_gtk();
  g_assert_cmpuint(count_list_rows(home_root), >=, filtered_rows);

  /* 3. Templates popover creates 390x844 Phone wireframe cleanly. */
  GtkWidget *tmpl_btn = ui_start_templates_button(a);
  g_assert_nonnull(tmpl_btn);
  gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(tmpl_btn), TRUE);
  pump_gtk();
  GtkPopover *tpop = gtk_menu_button_get_popover(GTK_MENU_BUTTON(tmpl_btn));
  g_assert_nonnull(tpop);
  GtkWidget *phone_btn = find_button_by_label(GTK_WIDGET(tpop),
                                              "Phone frame (390 × 844)");
  g_assert_nonnull(phone_btn);
  gtk_button_clicked(GTK_BUTTON(phone_btn));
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
  DialogAuto rec_info = {.response = GTK_RESPONSE_ACCEPT, .is_chooser = FALSE};
  DialogAuto pick_cancel = {.response = GTK_RESPONSE_CANCEL,
                            .is_chooser = TRUE,
                            .wait_for = &rec_info.done};
  g_timeout_add(20, auto_respond_dialog, &rec_info);
  g_timeout_add(40, auto_respond_dialog, &pick_cancel);
  gtk_button_clicked(GTK_BUTTON(ui_start_recover_button(a)));
  g_assert_true(rec_info.done);
  g_assert_true(pick_cancel.done);

  DialogAuto rec_confirm = {.response = GTK_RESPONSE_OK, .is_chooser = FALSE};
  g_timeout_add(20, auto_respond_dialog, &rec_confirm);
  open_doc(a, rec_path);
  pump_gtk();
  g_assert_true(rec_confirm.done);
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
  g_assert_true(gtk_style_context_has_class(
      gtk_widget_get_style_context(home_badge), "error"));

  ui_start_show_editor(a, FALSE);
  ui_shell_set_interface_hidden(a, TRUE);
  pump_gtk();
  GtkWidget *restore_btn = ui_shell_restore_button(a);
  g_assert_nonnull(restore_btn);
  g_assert_true(gtk_widget_get_visible(restore_btn));
  g_assert_true(gtk_style_context_has_class(
      gtk_widget_get_style_context(restore_btn), "error"));
  g_assert_nonnull(strstr(gtk_button_get_label(GTK_BUTTON(restore_btn)),
                          "SAVE FAILED"));

  g_free(a->doc->path);
  a->doc->path = saved_path;
  a->save_failed = FALSE;
  g_assert_true(app_save(a));
  g_assert_false(a->doc->dirty);
  pump_gtk();
  g_assert_false(gtk_style_context_has_class(
      gtk_widget_get_style_context(restore_btn), "error"));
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
static gboolean run_scenario(gpointer unused) {
  App *a = test_app();
  static gboolean verified_initial_home = FALSE;
  if (!verified_initial_home) {
    if (!gtk_widget_get_mapped(a->window))
      return G_SOURCE_CONTINUE;
    if (ui_start_is_visible(a)) {
      GtkWidget *ret = ui_shell_return_button(a);
      g_assert_nonnull(ret);
      g_assert_true(gtk_widget_get_visible(ret));
      g_assert_false(ui_shell_objects_visible(a));
      g_assert_false(ui_shell_properties_visible(a));
      gtk_button_clicked(GTK_BUTTON(ret));
      pump_gtk();
      g_assert_false(ui_start_is_visible(a));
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
    char *copied =
        gtk_clipboard_wait_for_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD));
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
    draw(a->area, drag_context, a);
    g_assert_cmpuint(scene_cache_drag_bytes(a->scene), ==, 0);
    cairo_destroy(drag_context);
    cairo_surface_destroy(drag_surface);
    end_gesture(a);
    copy_selection(a, FALSE);
    char *edge_clip =
        gtk_clipboard_wait_for_text(gtk_clipboard_get(GDK_SELECTION_CLIPBOARD));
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
    GtkWidget *menu = ui_shell_app_menu_button(a);
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(menu), TRUE);
    g_assert_true(gtk_widget_get_visible(
        GTK_WIDGET(gtk_menu_button_get_popover(GTK_MENU_BUTTON(menu)))));
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(menu), FALSE);
    app_fit(a);
  } else if (scenario == 1) {
    int width = gtk_widget_get_allocated_width(a->window),
        height = gtk_widget_get_allocated_height(a->window);
    cairo_surface_t *surface =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
    cairo_t *c = cairo_create(surface);
    gtk_widget_draw(a->window, c);
    cairo_destroy(c);
    char *render =
        g_build_filename(g_get_user_data_dir(), "native-ui.png", NULL);
    g_assert_cmpint(cairo_surface_write_to_png(surface, render), ==,
                    CAIRO_STATUS_SUCCESS);
    g_free(render);
    cairo_surface_destroy(surface);
    gtk_window_resize(GTK_WINDOW(a->window), 800, 600);
  } else {
    g_assert_cmpint(a->width, >=, 500);
    g_assert_cmpint(gtk_widget_get_allocated_width(a->toolbar), <=,
                    a->width - 16);
    GtkAllocation toggle, toolbar;
    gtk_widget_get_allocation(a->toolbar_toggle, &toggle);
    gtk_widget_get_allocation(a->toolbar, &toolbar);
    int tx, ty, bx, by;
    g_assert_true(gtk_widget_translate_coordinates(a->toolbar_toggle, a->area,
                                                   0, 0, &tx, &ty));
    g_assert_true(
        gtk_widget_translate_coordinates(a->toolbar, a->area, 0, 0, &bx, &by));
    g_test_message("allocated canvas=%d toolbar=%d+%d toggle=%d+%d", a->width,
                   bx, toolbar.width, tx, toggle.width);
    const char *snapshot = g_getenv("SIDESKETCH_TOOLBAR_SNAPSHOT");
    if (snapshot) {
      int w = gtk_widget_get_allocated_width(a->window),
          h = gtk_widget_get_allocated_height(a->window);
      cairo_surface_t *image =
          cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
      cairo_t *c = cairo_create(image);
      gtk_widget_draw(a->window, c);
      cairo_destroy(c);
      cairo_surface_write_to_png(image, snapshot);
      cairo_surface_destroy(image);
    }
    g_assert_cmpint(tx + toggle.width, <=, a->width);
    g_assert_cmpint(tx, >=, 0);
    if (!a->toolbar_hidden)
      g_assert_cmpint(bx + toolbar.width, <=, tx - 4);
    navigator_interactions(a);
    html_native_interactions(a);
    visual_native_interactions(a);
    svg_clipboard_interactions(a);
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
    GtkWidget *close = find_accessible(a->title_label, "Close");
    g_assert_nonnull(close);
    gtk_button_clicked(GTK_BUTTON(close));
    g_print("Native interactions, conflicts, text entry, clipboard, export "
            "controls, zoom, grouping, and rendering passed.\n");
    return G_SOURCE_REMOVE;
  }
  scenario++;
  return G_SOURCE_CONTINUE;
}
int main(int argc, char **argv) {
  g_test_init(&argc, &argv, NULL);
  g_timeout_add(500, run_scenario, NULL);
  return app_run(1, argv, NULL);
}
