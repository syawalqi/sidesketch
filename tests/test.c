#include "ld.h"
#include <glib/gstdio.h>
#include <unistd.h>
static void apply(Doc *d, const char *json) {
  GError *e = NULL;
  JsonNode *n = json_parse(json, &e);
  g_assert_no_error(e);
  g_assert_true(doc_apply(d, json_node_get_array(n), "test", &e));
  g_assert_no_error(e);
  json_node_free(n);
}
static Doc *fixture(void) {
  Doc *d = doc_new("Fixture");
  apply(d,
        "[{\"op\":\"create\",\"shape\":{\"id\":\"box\",\"type\":\"rectangle\","
        "\"x\":0,\"y\":0,\"w\":160,\"h\":100,\"label\":\"Hello\"}},{\"op\":"
        "\"create\",\"shape\":{\"id\":\"circle\",\"type\":\"ellipse\",\"x\":"
        "300,\"y\":0,\"w\":100,\"h\":100,\"label\":\"World\"}},{\"op\":"
        "\"create\",\"shape\":{\"id\":\"edge\",\"type\":\"arrow\",\"from\":"
        "\"box\",\"to\":\"circle\",\"x\":160,\"y\":50,\"w\":140,\"h\":0}}]");
  return d;
}
static void atomic(void) {
  Doc *d = fixture();
  guint64 rev = d->rev;
  GError *e = NULL;
  JsonNode *n = json_parse("[{\"op\":\"move\",\"id\":\"box\",\"dx\":40},{"
                           "\"op\":\"delete\",\"id\":\"missing\"}]",
                           NULL);
  g_assert_false(doc_apply(d, json_node_get_array(n), "agent", &e));
  g_assert_nonnull(e);
  g_clear_error(&e);
  g_assert_cmpfloat(doc_find(d, "box")->x, ==, 0);
  g_assert_cmpuint(d->rev, ==, rev);
  json_node_free(n);
  doc_free(d);
}
static void movement_validation(void) {
  Doc *d = fixture();
  const char *bad_values[] = {"\"10\"", "\"bad\"", "true", "false",
                              "null", "[]",      "{}",   "1000001", "-1000001"};
  const char *axes[] = {"dx", "dy"};
  for (guint a = 0; a < G_N_ELEMENTS(axes); a++) {
    for (guint v = 0; v < G_N_ELEMENTS(bad_values); v++) {
      guint64 doc_rev = d->rev, box_rev = doc_find(d, "box")->rev;
      char *payload = g_strdup_printf("[{\"op\":\"move\",\"id\":\"box\",\"%s\":%s}]",
                                      axes[a], bad_values[v]);
      JsonNode *n = json_parse(payload, NULL);
      g_assert_nonnull(n);
      GError *e = NULL;
      g_assert_false(doc_validate(d, json_node_get_array(n), "agent", &e));
      g_assert_nonnull(e);
      g_clear_error(&e);
      g_assert_false(doc_apply(d, json_node_get_array(n), "agent", &e));
      g_assert_nonnull(e);
      g_clear_error(&e);
      g_assert_cmpfloat(doc_find(d, "box")->x, ==, 0);
      g_assert_cmpfloat(doc_find(d, "box")->y, ==, 0);
      g_assert_cmpuint(d->rev, ==, doc_rev);
      g_assert_cmpuint(doc_find(d, "box")->rev, ==, box_rev);
      json_node_free(n);
      g_free(payload);
    }
  }
  const char *limit_exceeded[] = {
      "[{\"op\":\"move\",\"id\":\"box\",\"dx\":999900}]",
      "[{\"op\":\"move\",\"id\":\"box\",\"dy\":999950}]"};
  for (guint i = 0; i < G_N_ELEMENTS(limit_exceeded); i++) {
    JsonNode *n = json_parse(limit_exceeded[i], NULL);
    GError *e = NULL;
    g_assert_false(doc_apply(d, json_node_get_array(n), "agent", &e));
    g_assert_nonnull(e);
    g_clear_error(&e);
    json_node_free(n);
  }
  /* Valid integers and fractions */
  apply(d, "[{\"op\":\"move\",\"id\":\"box\",\"dx\":15,\"dy\":-8}]");
  g_assert_cmpfloat(doc_find(d, "box")->x, ==, 15);
  g_assert_cmpfloat(doc_find(d, "box")->y, ==, -8);
  apply(d, "[{\"op\":\"move\",\"id\":\"box\",\"dx\":1.5,\"dy\":-2.25}]");
  g_assert_cmpfloat_with_epsilon(doc_find(d, "box")->x, 16.5, 1e-9);
  g_assert_cmpfloat_with_epsilon(doc_find(d, "box")->y, -10.25, 1e-9);
  /* Omitted axes default to zero */
  apply(d, "[{\"op\":\"move\",\"id\":\"box\",\"dx\":3.5}]");
  g_assert_cmpfloat_with_epsilon(doc_find(d, "box")->x, 20, 1e-9);
  g_assert_cmpfloat_with_epsilon(doc_find(d, "box")->y, -10.25, 1e-9);
  apply(d, "[{\"op\":\"move\",\"id\":\"box\",\"dy\":4.25}]");
  g_assert_cmpfloat_with_epsilon(doc_find(d, "box")->x, 20, 1e-9);
  g_assert_cmpfloat_with_epsilon(doc_find(d, "box")->y, -6, 1e-9);
  guint64 noop_doc_rev = d->rev, noop_box_rev = doc_find(d, "box")->rev;
  guint noop_undo_len = d->undo.length;
  apply(d, "[{\"op\":\"move\",\"id\":\"box\"}]");
  g_assert_cmpfloat_with_epsilon(doc_find(d, "box")->x, 20, 1e-9);
  g_assert_cmpfloat_with_epsilon(doc_find(d, "box")->y, -6, 1e-9);
  g_assert_cmpuint(d->rev, ==, noop_doc_rev);
  g_assert_cmpuint(doc_find(d, "box")->rev, ==, noop_box_rev);
  g_assert_cmpuint(d->undo.length, ==, noop_undo_len);
  /* Atomic rollback preserves geometry, revisions, and undo/redo history */
  apply(d, "[{\"op\":\"move\",\"id\":\"circle\",\"dx\":10,\"dy\":12}]");
  g_assert_true(doc_undo(d, FALSE, NULL));
  g_assert_cmpuint(d->undo.length, >, 0);
  g_assert_cmpuint(d->redo.length, ==, 1);
  const char *rollback_batches[] = {
      "[{\"op\":\"move\",\"id\":\"box\",\"dx\":25},"
      "{\"op\":\"move\",\"id\":\"circle\",\"dy\":\"bad\"}]",
      "[{\"op\":\"move\",\"id\":\"box\",\"dy\":-15},"
      "{\"op\":\"move\",\"id\":\"circle\",\"dx\":null}]",
      "[{\"op\":\"move\",\"id\":\"box\",\"dx\":25},"
      "{\"op\":\"move\",\"id\":\"circle\",\"dx\":1000001}]"};
  for (guint i = 0; i < G_N_ELEMENTS(rollback_batches); i++) {
    double bx = doc_find(d, "box")->x, by = doc_find(d, "box")->y;
    double cx = doc_find(d, "circle")->x, cy = doc_find(d, "circle")->y;
    guint64 doc_rev = d->rev, box_rev = doc_find(d, "box")->rev,
            circle_rev = doc_find(d, "circle")->rev;
    guint undo_len = d->undo.length, redo_len = d->redo.length;
    gsize history_bytes = d->history_bytes;
    JsonNode *n = json_parse(rollback_batches[i], NULL);
    GError *e = NULL;
    g_assert_false(doc_apply(d, json_node_get_array(n), "agent", &e));
    g_assert_nonnull(e);
    g_assert_true(g_str_has_prefix(e->message, "command[1]: "));
    g_clear_error(&e);
    json_node_free(n);
    g_assert_cmpfloat_with_epsilon(doc_find(d, "box")->x, bx, 1e-9);
    g_assert_cmpfloat_with_epsilon(doc_find(d, "box")->y, by, 1e-9);
    g_assert_cmpfloat_with_epsilon(doc_find(d, "circle")->x, cx, 1e-9);
    g_assert_cmpfloat_with_epsilon(doc_find(d, "circle")->y, cy, 1e-9);
    g_assert_cmpuint(d->rev, ==, doc_rev);
    g_assert_cmpuint(doc_find(d, "box")->rev, ==, box_rev);
    g_assert_cmpuint(doc_find(d, "circle")->rev, ==, circle_rev);
    g_assert_cmpuint(d->undo.length, ==, undo_len);
    g_assert_cmpuint(d->redo.length, ==, redo_len);
    g_assert_cmpuint(d->history_bytes, ==, history_bytes);
  }
  g_assert_true(doc_undo(d, TRUE, NULL));
  g_assert_cmpfloat_with_epsilon(doc_find(d, "circle")->x, 310, 1e-9);
  g_assert_cmpfloat_with_epsilon(doc_find(d, "circle")->y, 12, 1e-9);
  g_assert_true(doc_undo(d, FALSE, NULL));
  g_assert_cmpfloat_with_epsilon(doc_find(d, "circle")->x, 300, 1e-9);
  g_assert_cmpfloat_with_epsilon(doc_find(d, "circle")->y, 0, 1e-9);
  doc_free(d);
}
static void revisions(void) {
  Doc *d = fixture();
  guint64 rev = doc_find(d, "box")->rev;
  apply(d,
        "[{\"op\":\"move\",\"id\":\"box\",\"dx\":12,\"expected_revision\":1}]");
  g_assert_cmpuint(doc_find(d, "box")->rev, >, rev);
  GError *e = NULL;
  JsonNode *n = json_parse(
      "[{\"op\":\"move\",\"id\":\"box\",\"dx\":50,\"expected_revision\":1}]",
      NULL);
  g_assert_false(doc_apply(d, json_node_get_array(n), "agent", &e));
  g_assert_nonnull(strstr(e->message, "CONFLICT"));
  g_clear_error(&e);
  g_assert_cmpfloat(doc_find(d, "box")->x, ==, 12);
  json_node_free(n);
  doc_free(d);
}
static void undo(void) {
  Doc *d = fixture();
  apply(d, "[{\"op\":\"move\",\"id\":\"box\",\"dx\":40},{\"op\":\"move\","
           "\"id\":\"circle\",\"dy\":20}]");
  GError *e = NULL;
  g_assert_true(doc_undo(d, FALSE, &e));
  g_assert_cmpfloat(doc_find(d, "box")->x, ==, 0);
  g_assert_cmpfloat(doc_find(d, "circle")->y, ==, 0);
  g_assert_true(doc_undo(d, TRUE, &e));
  g_assert_cmpfloat(doc_find(d, "box")->x, ==, 40);
  g_assert_cmpfloat(doc_find(d, "circle")->y, ==, 20);
  g_assert_no_error(e);
  doc_free(d);
}
static void undo_limits(void) {
  Doc *d = fixture();
  for (int i = 0; i < 130; i++)
    apply(d, "[{\"op\":\"move\",\"id\":\"box\",\"dx\":1}]");
  g_assert_cmpuint(d->undo.length, ==, 100);
  g_assert_cmpuint(d->history_bytes, <=, LD_MAX_HISTORY);
  for (int i = 0; i < 20; i++)
    g_assert_true(doc_undo(d, FALSE, NULL));
  apply(d, "[{\"op\":\"move\",\"id\":\"box\",\"dx\":3}]");
  g_assert_cmpuint(d->redo.length, ==, 0);
  doc_free(d);
}
static void connector(void) {
  Doc *d = fixture();
  Point a, b;
  shape_endpoints(d, doc_find(d, "edge"), &a, &b);
  g_assert_cmpfloat_with_epsilon(a.x, 160, .01);
  g_assert_cmpfloat_with_epsilon(b.x, 300, .01);
  apply(d, "[{\"op\":\"move\",\"id\":\"box\",\"dx\":20}]");
  shape_endpoints(d, doc_find(d, "edge"), &a, &b);
  g_assert_cmpfloat_with_epsilon(a.x, 180, .01);
  apply(d, "[{\"op\":\"delete\",\"id\":\"box\"}]");
  g_assert_null(doc_find(d, "box"));
  g_assert_cmpstr(doc_find(d, "edge")->from, ==, "");
  shape_endpoints(d, doc_find(d, "edge"), &a, &b);
  g_assert_cmpfloat_with_epsilon(a.x, 180, .01);
  g_assert_true(doc_undo(d, FALSE, NULL));
  g_assert_cmpstr(doc_find(d, "edge")->from, ==, "box");
  doc_free(d);
}
static void validate(void) {
  const char *bad[] = {"{\"type\":\"circle\"}",
                       "{\"type\":\"ellipse\",\"w\":-1}",
                       "{\"type\":\"rectangle\",\"x\":1000001}",
                       "{\"type\":\"rectangle\",\"stroke\":\"red\"}",
                       "{\"type\":\"pen\",\"points\":[[1,\"bad\"]]}",
                       "{\"type\":\"pen\",\"points\":[[1]]}"};
  for (guint i = 0; i < G_N_ELEMENTS(bad); i++) {
    JsonNode *n = json_parse(bad[i], NULL);
    GError *e = NULL;
    Shape *s = shape_parse(json_node_get_object(n), &e);
    g_assert_null(s);
    g_assert_nonnull(e);
    g_clear_error(&e);
    json_node_free(n);
  }
}
static void hit_test(void) {
  Doc *d = fixture();
  g_assert_true(shape_hit(d, doc_find(d, "circle"), 350, 50, 3));
  g_assert_false(shape_hit(d, doc_find(d, "circle"), 300, 0, 1));
  g_assert_true(shape_hit(d, doc_find(d, "edge"), 220, 50, 5));
  g_assert_false(shape_hit(d, doc_find(d, "edge"), 220, 85, 5));
  doc_free(d);
}
static void polygon_anchors(void) {
  const char *types[] = {"rectangle", "rounded", "ellipse",
                         "triangle",  "diamond", "hexagon"};
  for (guint i = 0; i < G_N_ELEMENTS(types); i++) {
    Doc *d = doc_new("Anchor");
    Shape *node = shape_new(types[i], 0, 0, 160, 100),
          *edge = shape_new("arrow", 80, 50, 300, 120);
    shape_string_set(&edge->from, node->id);
    g_ptr_array_add(d->shapes, node);
    g_ptr_array_add(d->shapes, edge);
    Point a, b;
    shape_endpoints(d, edge, &a, &b);
    g_assert_true(shape_hit(d, node, a.x, a.y, .1));
    double len = hypot(b.x - a.x, b.y - a.y);
    g_assert_false(shape_hit(d, node, a.x + 8 * (b.x - a.x) / len,
                             a.y + 8 * (b.y - a.y) / len, .1));
    doc_free(d);
  }
}
static void identifier_reuse(void) {
  Doc *d = fixture();
  guint64 original = doc_find(d, "box")->rev;
  apply(d, "[{\"op\":\"delete\",\"id\":\"box\"}]");
  apply(
      d,
      "[{\"op\":\"create\",\"shape\":{\"id\":\"box\",\"type\":\"ellipse\"}}]");
  g_assert_cmpuint(doc_find(d, "box")->rev, >, original);
  GError *e = NULL;
  JsonNode *n = json_parse(
      "[{\"op\":\"move\",\"id\":\"box\",\"dx\":20,\"expected_revision\":1}]",
      NULL);
  g_assert_false(doc_apply(d, json_node_get_array(n), "stale-agent", &e));
  g_assert_nonnull(e);
  g_clear_error(&e);
  json_node_free(n);
  doc_free(d);
}
static void text_export(void) {
  Doc *d = fixture();
  GError *e = NULL;
  char *s = export_text(d, 100, TRUE, "none", TRUE, &e);
  g_assert_no_error(e);
  g_assert_true(g_str_has_prefix(s, "```text\n"));
  g_assert_nonnull(strstr(s, "Hello"));
  g_assert_nonnull(strstr(s, "World"));
  g_assert_nonnull(strstr(s, "┌"));
  g_assert_nonnull(strstr(s, "►"));
  g_free(s);
  s = export_text(d, 80, FALSE, "hash", FALSE, &e);
  g_assert_true(g_str_has_prefix(s, "# "));
  g_assert_nonnull(strstr(s, "+"));
  g_assert_nonnull(strstr(s, ">"));
  g_free(s);
  const char *wrappers[] = {"star",        "star-filled", "triple-quotes",
                            "hash",        "slash",       "three-slashes",
                            "dash",        "apostrophe",  "backticks",
                            "four-spaces", "semicolon"};
  for (guint i = 0; i < G_N_ELEMENTS(wrappers); i++) {
    s = export_text(d, 100, TRUE, wrappers[i], TRUE, &e);
    g_assert_no_error(e);
    g_assert_nonnull(s);
    g_free(s);
  }
  s = export_text(d, 300, TRUE, "none", FALSE, &e);
  g_assert_null(s);
  g_assert_nonnull(e);
  g_clear_error(&e);
  doc_free(d);
}
static void shapes_export(void) {
  Doc *d = doc_new("Shapes");
  const char *types[] = {"rectangle", "rounded", "ellipse", "triangle",
                         "diamond",   "hexagon", "line",    "arrow",
                         "pen",       "text"};
  JsonArray *cmds = commands_new();
  for (int i = 0; i < 10; i++) {
    Shape *s = shape_new(types[i], i * 200, 0, 120, 80);
    if (i == 8) {
      Point a = {1600, 0}, b = {1620, 70};
      g_array_append_val(s->points, a);
      g_array_append_val(s->points, b);
    }
    shape_string_set(&s->label, types[i]);
    commands_add(cmds, command_create(s));
    shape_free(s);
  }
  g_assert_true(doc_apply(d, cmds, "test", NULL));
  json_array_unref(cmds);
  GError *e = NULL;
  char *s = export_text(d, 240, TRUE, "none", FALSE, &e);
  g_assert_no_error(e);
  g_assert_nonnull(strstr(s, "diamond"));
  g_free(s);
  char *dir = g_dir_make_tmp("ld-export-XXXXXX", &e),
       *svg = g_build_filename(dir, "test.svg", NULL),
       *png = g_build_filename(dir, "test.png", NULL);
  g_assert_true(export_image(d, svg, "svg", 1, FALSE, &e));
  g_assert_true(export_image(d, png, "png", 1, FALSE, &e));
  g_assert_no_error(e);
  gchar *contents;
  gsize len;
  g_assert_true(g_file_get_contents(svg, &contents, &len, &e));
  g_assert_nonnull(strstr(contents, "<svg"));
  g_free(contents);
  cairo_surface_t *surface = cairo_image_surface_create_from_png(png);
  g_assert_cmpint(cairo_surface_status(surface), ==, CAIRO_STATUS_SUCCESS);
  g_assert_cmpint(cairo_image_surface_get_width(surface), >, 1800);
  cairo_surface_destroy(surface);
  g_unlink(svg);
  g_unlink(png);
  g_rmdir(dir);
  g_free(svg);
  g_free(png);
  g_free(dir);
  doc_free(d);
}
static void persistence(void) {
  GError *e = NULL;
  char *dir = g_dir_make_tmp("ld-save-XXXXXX", &e),
       *path = g_build_filename(dir, "test.ldv.json", NULL),
       *bak = g_strconcat(path, ".bak", NULL),
       *lock = g_strconcat(path, ".lock", NULL);
  Doc *d = fixture();
  g_assert_true(doc_lock(d, path, &e));
  g_assert_true(doc_save(d, &e));
  apply(d, "[{\"op\":\"move\",\"id\":\"box\",\"dx\":12}]");
  g_assert_true(doc_save(d, &e));
  g_assert_true(g_file_test(bak, G_FILE_TEST_EXISTS));
  Doc *other = doc_new("Other");
  g_assert_false(doc_load(other, path, &e));
  g_assert_nonnull(e);
  g_clear_error(&e);
  doc_free(d);
  g_assert_true(doc_load(other, path, &e));
  g_assert_cmpfloat(doc_find(other, "box")->x, ==, 12);
  g_assert_cmpuint(other->shapes->len, ==, 3);
  doc_free(other);
  Doc *previous = doc_new("Previous");
  g_assert_true(doc_load(previous, bak, &e));
  g_assert_cmpfloat(doc_find(previous, "box")->x, ==, 0);
  doc_free(previous);
  char *bl = g_strconcat(bak, ".lock", NULL);
  g_unlink(path);
  g_unlink(bak);
  g_unlink(lock);
  g_unlink(bl);
  g_rmdir(dir);
  g_free(bl);
  g_free(lock);
  g_free(bak);
  g_free(path);
  g_free(dir);
  g_assert_no_error(e);
}
static void oversized(void) {
  Doc *d = doc_new("Tall");
  Shape *s = shape_new("rectangle", 0, 0, 1, 1000000);
  JsonArray *a = commands_new();
  commands_add(a, command_create(s));
  g_assert_true(doc_apply(d, a, "test", NULL));
  json_array_unref(a);
  shape_free(s);
  GError *e = NULL;
  char *text = export_text(d, 240, TRUE, "none", FALSE, &e);
  g_assert_null(text);
  g_assert_nonnull(e);
  g_clear_error(&e);
  g_assert_false(export_image(d, "/tmp/ld-never.png", "png", 2, FALSE, &e));
  g_assert_nonnull(e);
  g_clear_error(&e);
  doc_free(d);
}

static void save_as_recovery(void) {
  GError *e = NULL;
  char *dir = g_dir_make_tmp("ss-saveas-XXXXXX", &e);
  char *original = g_build_filename(dir, "original.ldv.json", NULL),
       *copy = g_build_filename(dir, "copy.ldv.json", NULL);
  Doc *d = fixture();
  g_assert_true(doc_lock(d, original, &e));
  g_assert_true(doc_save(d, &e));
  apply(d, "[{\"op\":\"move\",\"id\":\"box\",\"dx\":12}]");
  guint64 revision = doc_find(d, "box")->rev;
  g_free(d->path);
  d->path = g_build_filename(original, "blocked.ldv.json", NULL);
  g_assert_false(doc_save(d, &e));
  g_clear_error(&e);
  g_assert_true(doc_save_as(d, copy, &e));
  g_assert_no_error(e);
  g_assert_cmpstr(d->path, ==, copy);
  g_assert_false(d->dirty);
  g_assert_cmpuint(d->rev, >=, revision);
  apply(d, "[{\"op\":\"delete\",\"id\":\"box\"}]");
  apply(
      d,
      "[{\"op\":\"create\",\"shape\":{\"id\":\"box\",\"type\":\"ellipse\"}}]");
  g_assert_cmpuint(doc_find(d, "box")->rev, >, revision);
  JsonNode *n = json_parse(
      "[{\"op\":\"move\",\"id\":\"box\",\"dx\":99,\"expected_revision\":2}]",
      NULL);
  g_assert_false(doc_apply(d, json_node_get_array(n), "stale", &e));
  g_clear_error(&e);
  json_node_free(n);
  g_assert_true(doc_save(d, &e));
  doc_free(d);
  d = doc_new("Reload");
  g_assert_true(doc_load(d, copy, &e));
  g_assert_cmpuint(d->format, ==, 2);
  doc_free(d);
  const char *paths[] = {original, copy};
  for (guint i = 0; i < 2; i++) {
    char *lock = g_strconcat(paths[i], ".lock", NULL),
         *bak = g_strconcat(paths[i], ".bak", NULL);
    g_unlink(paths[i]);
    g_unlink(lock);
    g_unlink(bak);
    g_free(lock);
    g_free(bak);
  }
  g_rmdir(dir);
  g_free(original);
  g_free(copy);
  g_free(dir);
}
static void document_size_guard(void) {
  GError *e = NULL;
  char *dir = g_dir_make_tmp("ss-size-XXXXXX", &e),
       *path = g_build_filename(dir, "drawing.ldv.json", NULL);
  Doc *d = fixture();
  g_assert_true(doc_lock(d, path, &e));
  g_assert_true(doc_save(d, &e));
  char *before = NULL;
  g_file_get_contents(path, &before, NULL, &e);
  char *label = g_strnfill(16384, 'a');
  for (int i = 0; i < 2100; i++) {
    Shape *shape = shape_new("rectangle", 0, 0, 160, 100);
    shape_string_set(&shape->label, label);
    g_ptr_array_add(d->shapes, shape);
  }
  guint64 revision = d->rev;
  JsonNode *n = json_parse("[{\"op\":\"move\",\"id\":\"box\",\"dx\":1}]", NULL);
  g_assert_false(doc_apply(d, json_node_get_array(n), "too big", &e));
  g_assert_nonnull(strstr(e->message, "32 MiB"));
  g_clear_error(&e);
  g_assert_cmpuint(d->rev, ==, revision);
  g_assert_cmpfloat(doc_find(d, "box")->x, ==, 0);
  json_node_free(n);
  g_assert_false(doc_save(d, &e));
  g_clear_error(&e);
  char *after = NULL;
  g_file_get_contents(path, &after, NULL, &e);
  g_assert_cmpstr(before, ==, after);
  doc_free(d);
  d = doc_new("Existing");
  g_assert_true(doc_load(d, path, &e));
  doc_free(d);
  g_free(label);
  g_free(before);
  g_free(after);
  g_unlink(path);
  char *lock = g_strconcat(path, ".lock", NULL);
  g_unlink(lock);
  g_free(lock);
  g_rmdir(dir);
  g_free(path);
  g_free(dir);
  g_assert_no_error(e);
}
static void text_layout_bounds(void) {
  Shape *s = shape_new("text", 0, 0, 300, 100);
  shape_string_set(&s->label,
                   "Line 1\nLine 2\nLine 3\nLine 4\nLine 5\nLine 6\nLine "
                   "7\nLine 8\nLine 9\nLine 10\nLine 11\nLine 12");
  shape_text_autosize(s);
  g_assert_cmpfloat(s->h, >, 200);
  Doc *d = doc_new("Text");
  g_ptr_array_add(d->shapes, s);
  cairo_surface_t *surface =
      cairo_recording_surface_create(CAIRO_CONTENT_COLOR_ALPHA, NULL);
  cairo_t *c = cairo_create(surface);
  draw_document(c, d);
  cairo_destroy(c);
  double ix, iy, iw, ih, x, y, w, h;
  cairo_recording_surface_ink_extents(surface, &ix, &iy, &iw, &ih);
  doc_bounds(d, &x, &y, &w, &h);
  g_assert_cmpfloat(iy + ih, <=, y + h + 1);
  cairo_surface_destroy(surface);
  Shape *box = shape_new("rectangle", 0, 0, 80, 30);
  shape_string_set(&box->label, "Lihat Semua");
  JsonNode *facts = shape_render_facts(NULL, box);
  g_assert_false(jbool(json_node_get_object(facts), "ellipsized", TRUE));
  g_assert_cmpfloat(jnum(json_node_get_object(facts), "effective_font_size", 0),
                    >=, 10);
  json_node_free(facts);
  Shape *clone = shape_clone(box);
  shape_string_set(&box->font, "Serif");
  g_assert_cmpstr(clone->font, ==, "Sans");
  shape_string_set(&box->label, "X");
  box->w = 200;
  box->h = 100;
  facts = shape_render_facts(NULL, box);
  g_assert_cmpfloat(jnum(json_node_get_object(facts), "text_width", 1000), <,
                    30);
  json_node_free(facts);
  shape_string_set(&box->label, "");
  box->h = 1;
  facts = shape_render_facts(NULL, box);
  g_assert_false(jbool(json_node_get_object(facts), "overflow", TRUE));
  g_assert_cmpfloat(jnum(json_node_get_object(facts), "text_height", 1000), ==,
                    0);
  json_node_free(facts);
  shape_free(clone);
  shape_free(box);
  doc_free(d);
}
static void dry_run_and_reorder(void) {
  Doc *d = fixture();
  JsonNode *n =
      json_parse("[{\"op\":\"reorder\",\"id\":\"box\",\"index\":2}]", NULL);
  guint64 revision = d->rev;
  g_assert_true(doc_validate(d, json_node_get_array(n), "dry", NULL));
  g_assert_cmpuint(d->rev, ==, revision);
  g_assert_cmpstr(((Shape *)g_ptr_array_index(d->shapes, 0))->id, ==, "box");
  g_assert_true(doc_apply(d, json_node_get_array(n), "reorder", NULL));
  g_assert_cmpstr(((Shape *)g_ptr_array_index(d->shapes, 2))->id, ==, "box");
  g_assert_true(doc_undo(d, FALSE, NULL));
  g_assert_cmpstr(((Shape *)g_ptr_array_index(d->shapes, 0))->id, ==, "box");
  g_assert_true(doc_undo(d, TRUE, NULL));
  g_assert_cmpstr(((Shape *)g_ptr_array_index(d->shapes, 2))->id, ==, "box");
  json_node_free(n);
  doc_free(d);
}
static void style_defaults_and_contrast(void) {
  Doc *d = fixture();
  apply(d, "[{\"op\":\"update\",\"id\":\"box\",\"changes\":{\"font_size\":18,"
           "\"bold\":true,\"padding\":8}}]");
  Shape *s = shape_clone(doc_find(d, "box"));
  s->font_size = 14;
  s->bold = FALSE;
  s->padding = 4;
  JsonArray *commands = commands_new();
  commands_add(commands, command_update(s));
  shape_free(s);
  g_assert_true(doc_apply(d, commands, "reset", NULL));
  json_array_unref(commands);
  s = doc_find(d, "box");
  g_assert_cmpfloat(s->font_size, ==, 14);
  g_assert_false(s->bold);
  g_assert_cmpfloat(s->padding, ==, 4);
  JsonNode *encoded = shape_json(s);
  g_assert_false(
      json_object_has_member(json_node_get_object(encoded), "font_size"));
  json_node_free(encoded);
  shape_string_set(&s->fill, "#ffffff");
  s->fill_opacity = 1;
  shape_string_set(&s->stroke, "#ffffff");
  cairo_surface_t *surface =
      cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 160, 100);
  cairo_t *c = cairo_create(surface);
  draw_shape(c, d, s);
  cairo_destroy(c);
  cairo_surface_flush(surface);
  unsigned char *pixels = cairo_image_surface_get_data(surface);
  int stride = cairo_image_surface_get_stride(surface), dark = 0;
  for (int y = 25; y < 75; y++)
    for (int x = 25; x < 135; x++) {
      guint32 pixel;
      memcpy(&pixel, pixels + y * stride + x * 4, 4);
      if ((pixel & 0xffffff) < 0x444444)
        dark++;
    }
  g_assert_cmpint(dark, >, 0);
  cairo_surface_destroy(surface);
  doc_free(d);
}
static void streamed_png_pixels(void) {
  Doc *d = fixture();
  GError *e = NULL;
  char *dir = g_dir_make_tmp("ss-png-XXXXXX", &e),
       *path = g_build_filename(dir, "strips.png", NULL);
  Shape *box = doc_find(d, "box");
  shape_string_set(&box->fill, "#79e3bd");
  ExportOptions options = {.format = "png", .background = "canvas", .scale = 1};
  g_assert_true(export_image_options(d, path, &options, &e));
  cairo_surface_t *actual = cairo_image_surface_create_from_png(path);
  g_assert_cmpint(cairo_surface_status(actual), ==, CAIRO_STATUS_SUCCESS);
  double x, y, w, h;
  doc_bounds(d, &x, &y, &w, &h);
  int width = ceil(w + 48), height = ceil(h + 48);
  cairo_surface_t *reference =
      cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
  cairo_t *c = cairo_create(reference);
  GdkRGBA bg;
  gdk_rgba_parse(&bg, "#191e26");
  cairo_set_source_rgb(c, bg.red, bg.green, bg.blue);
  cairo_paint(c);
  cairo_translate(c, 24 - x, 24 - y);
  draw_document(c, d);
  cairo_destroy(c);
  cairo_surface_flush(reference);
  cairo_surface_flush(actual);
  g_assert_cmpint(cairo_image_surface_get_width(actual), ==, width);
  g_assert_cmpint(cairo_image_surface_get_height(actual), ==, height);
  guint8 *a = cairo_image_surface_get_data(actual),
         *b = cairo_image_surface_get_data(reference);
  int as = cairo_image_surface_get_stride(actual),
      bs = cairo_image_surface_get_stride(reference);
  for (int row = 0; row < height; row++)
    g_assert_cmpmem(a + row * as, width * 4, b + row * bs, width * 4);
  cairo_surface_destroy(actual);
  cairo_surface_destroy(reference);
  options.background = "transparent";
  g_assert_true(export_image_options(d, path, &options, &e));
  actual = cairo_image_surface_create_from_png(path);
  g_assert_cmpint(cairo_surface_status(actual), ==, CAIRO_STATUS_SUCCESS);
  reference = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
  c = cairo_create(reference);
  cairo_translate(c, 24 - x, 24 - y);
  draw_document(c, d);
  cairo_destroy(c);
  cairo_surface_flush(actual);
  cairo_surface_flush(reference);
  a = cairo_image_surface_get_data(actual);
  b = cairo_image_surface_get_data(reference);
  as = cairo_image_surface_get_stride(actual);
  bs = cairo_image_surface_get_stride(reference);
  for (int row = 0; row < height; row++)
    for (int column = 0; column < width * 4; column++)
      g_assert_cmpint(abs(a[row * as + column] - b[row * bs + column]), <=, 1);
  cairo_surface_destroy(reference);
  cairo_surface_destroy(actual);
  doc_free(d);
  g_unlink(path);
  g_rmdir(dir);
  g_free(path);
  g_free(dir);
  g_assert_no_error(e);
}
static void scaled_export_text(void) {
  Doc *d = doc_new("Scaled export");
  Shape *s = shape_new("text", 20, 30, 300, 240);
  shape_string_set(&s->label, "One\nTwo\nThree\nFour\nFive");
  s->font_size = 20;
  s->line_height = 1.3;
  shape_string_set(&s->text_color, "#808080");
  g_ptr_array_add(d->shapes, s);
  char *directory = g_dir_make_tmp("ss-scaled-export-XXXXXX", NULL),
       *path = g_build_filename(directory, "text.png", NULL);
  double x, y, w, h;
  doc_bounds(d, &x, &y, &w, &h);
  for (int mode = 0; mode < 5; mode++) {
    ExportOptions o = {.format = "png",
                       .background = "transparent",
                       .scale = mode ? 2 : 1,
                       .max_pixels = mode == 2 ? 6000 : 24000000};
    GError *error = NULL;
    g_assert_true(export_image_options(d, path, &o, &error));
    g_assert_no_error(error);
    double scale = MIN(o.scale, sqrt(o.max_pixels / ((w + 48) * (h + 48))));
    cairo_surface_t *actual = cairo_image_surface_create_from_png(path);
    int width = cairo_image_surface_get_width(actual),
        height = cairo_image_surface_get_height(actual);
    g_assert_cmpint(width, ==, (int)floor((w + 48) * scale));
    g_assert_cmpint(height, ==, (int)floor((h + 48) * scale));
    cairo_surface_t *reference =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, width, height);
    cairo_t *c = cairo_create(reference);
    /* The reference lays out at unit scale before changing the output CTM.
     * Before the fix, export itself laid out at its output scale instead. */
    TextMetrics m;
    PangoLayout *layout = shape_layout(c, d, s, &m);
    cairo_scale(c, scale, scale);
    cairo_translate(c, 24 - x, 24 - y);
    cairo_set_source_rgb(c, 128 / 255., 128 / 255., 128 / 255.);
    cairo_move_to(c, m.x, m.y);
    pango_cairo_show_layout(c, layout);
    g_object_unref(layout);
    cairo_destroy(c);
    cairo_surface_flush(actual);
    cairo_surface_flush(reference);
    guint8 *a = cairo_image_surface_get_data(actual),
           *b = cairo_image_surface_get_data(reference);
    int as = cairo_image_surface_get_stride(actual),
        bs = cairo_image_surface_get_stride(reference);
    guint64 difference = 0, coverage = 0;
    for (int row = 0; row < height; row++)
      for (int column = 0; column < width * 4; column++) {
        difference += abs(a[row * as + column] - b[row * bs + column]);
        coverage += b[row * bs + column];
      }
    /* Strip boundaries and fractional rasterization can change antialiasing;
     * compare against text coverage, not the mostly empty image area. */
    g_test_message("export scale=%g relative pixel error=%g", scale,
                   (double)difference / MAX(1, coverage));
    g_assert_cmpfloat((double)difference / MAX(1, coverage), <, .05);
    cairo_surface_destroy(actual);
    cairo_surface_destroy(reference);
  }
  doc_free(d);
  g_unlink(path);
  g_rmdir(directory);
  g_free(path);
  g_free(directory);
}
static void zoom_text_layout(void) {
  const double zooms[] = {.1, .25, .5, .6333333333, 1, 1.25, 2, 4, 8};
  const char *types[] = {"rounded", "text", "arrow"};
  for (guint type = 0; type < G_N_ELEMENTS(types); type++) {
    Shape *s = shape_new(types[type], 40, 60, 320, 240);
    shape_string_set(&s->label,
                     "Pengolahan data\nBuang nama kosong dan duplikat\n"
                     "Saring kategori jarang\nPython / PySpark");
    s->font_size = 17;
    s->line_height = 1.25;
    for (int shrink = 0; shrink < 2; shrink++) {
      shape_string_set(&s->fit, shrink ? "shrink" : "wrap");
      s->h = shrink ? 70 : 240;
      cairo_surface_t *base =
          cairo_recording_surface_create(CAIRO_CONTENT_COLOR_ALPHA, NULL);
      cairo_t *bc = cairo_create(base);
      TextMetrics expected;
      PangoLayout *reference = shape_layout(bc, NULL, s, &expected);
      cairo_move_to(bc, 0, 0);
      pango_cairo_show_layout(bc, reference);
      double bx, by, bw, bh;
      cairo_recording_surface_ink_extents(base, &bx, &by, &bw, &bh);
      for (int device = 1; device <= 2; device++) {
        for (guint z = 0; z < G_N_ELEMENTS(zooms); z++) {
          cairo_surface_t *surface =
              cairo_recording_surface_create(CAIRO_CONTENT_COLOR_ALPHA, NULL);
          cairo_surface_set_device_scale(surface, device, device);
          cairo_t *c = cairo_create(surface);
          cairo_translate(c, 37.25, -19.5);
          cairo_scale(c, zooms[z], zooms[z]);
          TextMetrics actual;
          PangoLayout *layout = shape_layout(c, NULL, s, &actual);
          g_test_message("type=%s fit=%s zoom=%g device=%d", s->type, s->fit,
                         zooms[z], device);
          g_assert_cmpfloat(actual.width, ==, expected.width);
          g_assert_cmpfloat(actual.height, ==, expected.height);
          g_assert_cmpfloat(actual.font_size, ==, expected.font_size);
          g_assert_cmpint(actual.overflow, ==, expected.overflow);
          g_assert_cmpint(pango_layout_get_line_count(layout), ==,
                          pango_layout_get_line_count(reference));
          PangoLayoutIter *a = pango_layout_get_iter(layout),
                          *b = pango_layout_get_iter(reference);
          do {
            g_assert_cmpint(pango_layout_iter_get_baseline(a), ==,
                            pango_layout_iter_get_baseline(b));
            PangoLayoutLine *al = pango_layout_iter_get_line_readonly(a),
                            *bl = pango_layout_iter_get_line_readonly(b);
            g_assert_cmpint(al->start_index, ==, bl->start_index);
            g_assert_cmpint(al->length, ==, bl->length);
            pango_layout_iter_next_line(b);
          } while (pango_layout_iter_next_line(a));
          pango_layout_iter_free(a);
          pango_layout_iter_free(b);
          cairo_move_to(c, 0, 0);
          pango_cairo_show_layout(c, layout);
          double x, y, w, h, scale = zooms[z] * device;
          cairo_recording_surface_ink_extents(surface, &x, &y, &w, &h);
          /* Raster hinting may move an edge by a few device pixels; it must
           * not change the layout or scale line spacing a second time. */
          g_assert_cmpfloat(fabs(w - bw * scale), <=, 4 + 2 * scale);
          g_assert_cmpfloat(fabs(h - bh * scale), <=, 4 + 2 * scale);
          g_object_unref(layout);
          cairo_destroy(c);
          cairo_surface_destroy(surface);
        }
      }
      g_object_unref(reference);
      cairo_destroy(bc);
      cairo_surface_destroy(base);
    }
    shape_free(s);
  }
}
static TextMetrics label_metrics(Doc *d, Shape *s) {
  cairo_surface_t *surface =
      cairo_recording_surface_create(CAIRO_CONTENT_COLOR_ALPHA, NULL);
  cairo_t *c = cairo_create(surface);
  TextMetrics m;
  PangoLayout *l = shape_layout(c, d, s, &m);
  PangoRectangle ink, logical;
  pango_layout_get_pixel_extents(l, &ink, &logical);
  double left = MIN(ink.x, logical.x), top = MIN(ink.y, logical.y);
  m.x += left;
  m.y += top;
  m.width = MAX(ink.x + ink.width, logical.x + logical.width) - left;
  m.height = MAX(ink.y + ink.height, logical.y + logical.height) - top;
  g_object_unref(l);
  cairo_destroy(c);
  cairo_surface_destroy(surface);
  return m;
}
static void attached_connector_labels(void) {
  Doc *d = fixture();
  apply(
      d,
      "[{\"op\":\"update\",\"id\":\"edge\",\"changes\":{\"label\":\"next\"}}]");
  Shape *edge = doc_find(d, "edge");
  TextMetrics initial = label_metrics(d, edge);
  Point a, b;
  shape_endpoints(d, edge, &a, &b);
  g_assert_cmpfloat_with_epsilon(initial.x + initial.width / 2, (a.x + b.x) / 2,
                                 1);
  g_assert_cmpfloat(initial.y + initial.height, <=, a.y - 8);
  g_assert_true(shape_hit(d, edge, initial.x + initial.width / 2,
                          initial.y + initial.height / 2, 1));
  apply(d, "[{\"op\":\"move\",\"id\":\"box\",\"dx\":40,\"dy\":70},"
           "{\"op\":\"move\",\"id\":\"circle\",\"dx\":40,\"dy\":70}]");
  TextMetrics moved = label_metrics(d, doc_find(d, "edge"));
  g_assert_cmpfloat_with_epsilon(moved.x - initial.x, 40, 1e-6);
  g_assert_cmpfloat_with_epsilon(moved.y - initial.y, 70, 1e-6);
  GError *error = NULL;
  g_assert_true(doc_undo(d, FALSE, &error));
  g_assert_no_error(error);
  TextMetrics undone = label_metrics(d, doc_find(d, "edge"));
  g_assert_cmpfloat_with_epsilon(undone.x, initial.x, 1e-6);
  g_assert_cmpfloat_with_epsilon(undone.y, initial.y, 1e-6);
  apply(d, "[{\"op\":\"move\",\"id\":\"circle\",\"dy\":250},"
           "{\"op\":\"update\",\"id\":\"edge\",\"changes\":{\"elbow\":true}}]");
  edge = doc_find(d, "edge");
  shape_endpoints(d, edge, &a, &b);
  TextMetrics elbow = label_metrics(d, edge);
  g_assert_cmpfloat_with_epsilon(elbow.x, (a.x + b.x) / 2 + 8, 1);
  g_assert_cmpfloat_with_epsilon(elbow.y + elbow.height / 2, (a.y + b.y) / 2,
                                 1);
  double x, y, w, h;
  shape_bounds(d, edge, &x, &y, &w, &h);
  g_assert_cmpfloat(x + w, >=, elbow.x + elbow.width);
  g_assert_cmpfloat(y + h, >=, elbow.y + elbow.height);
  apply(d, "[{\"op\":\"delete\",\"id\":\"circle\"}]");
  TextMetrics detached = label_metrics(d, doc_find(d, "edge"));
  g_assert_cmpfloat_with_epsilon(detached.x, elbow.x, 1);
  g_assert_cmpfloat_with_epsilon(detached.y, elbow.y, 1);
  g_assert_true(doc_undo(d, FALSE, &error));
  g_assert_no_error(error);
  TextMetrics restored = label_metrics(d, doc_find(d, "edge"));
  g_assert_cmpfloat_with_epsilon(restored.x, elbow.x, 1e-6);
  g_assert_cmpfloat_with_epsilon(restored.y, elbow.y, 1e-6);
  /* Reversing direction must keep a vertical caption on the same side. */
  apply(d, "[{\"op\":\"update\",\"id\":\"edge\",\"changes\":{"
           "\"from\":\"circle\",\"to\":\"box\"}}]");
  TextMetrics reversed = label_metrics(d, doc_find(d, "edge"));
  g_assert_cmpfloat_with_epsilon(reversed.x, elbow.x, 1e-6);
  g_assert_cmpfloat_with_epsilon(reversed.y, elbow.y, 1e-6);
  doc_free(d);
}
static void note_width_and_height(void) {
  Shape *s = shape_new("text", 0, 0, 173, 28);
  s->font_size = 25;
  s->line_height = 1.3;
  const char *labels[] = {
      "One", "One",
      "A longer note that wraps over several "
      "lines while keeping its custom width.",
      "One\nTwo\nThree",
      "ABCDEFGHIJKLMNOPQRSTUVWXYZABCDEFGHIJKLMNOPQRSTUVWXYZ"};
  for (guint i = 0; i < G_N_ELEMENTS(labels); i++) {
    shape_string_set(&s->label, labels[i]);
    shape_text_autosize(s);
    g_assert_cmpfloat(s->w, ==, 173);
    TextMetrics m = label_metrics(NULL, s);
    g_assert_cmpfloat(s->h, >=, m.height);
    g_assert_cmpfloat(m.font_size, ==, 25);
    g_assert_cmpint(m.overflow, ==, i == G_N_ELEMENTS(labels) - 1);
  }
  shape_string_set(&s->label, "One\nTwo\nThree\nFour");
  shape_string_set(&s->fit, "shrink");
  s->h = 28;
  shape_text_autosize(s);
  g_assert_cmpfloat(label_metrics(NULL, s).font_size, ==, 25);
  char *directory = g_dir_make_tmp("sidesketch-note-XXXXXX", NULL);
  char *path = g_build_filename(directory, "note.ldv.json", NULL);
  Doc *d = doc_new("Note");
  g_ptr_array_add(d->shapes, s);
  GError *error = NULL;
  g_assert_true(doc_save_as(d, path, &error));
  g_assert_no_error(error);
  double height = s->h;
  doc_free(d);
  d = doc_new("Reloaded");
  g_assert_true(doc_load(d, path, &error));
  g_assert_no_error(error);
  s = g_ptr_array_index(d->shapes, 0);
  g_assert_cmpfloat(s->w, ==, 173);
  g_assert_cmpfloat(s->h, ==, height);
  doc_free(d);
  g_unlink(path);
  char *lock = g_strconcat(path, ".lock", NULL);
  g_unlink(lock);
  g_rmdir(directory);
  g_free(lock);
  g_free(path);
  g_free(directory);
}
static void connector_label_bounds(void) {
  Doc *d = doc_new("Edge label");
  Shape *s = shape_new("arrow", 0, 20, 200, 0);
  shape_string_set(&s->label, "edge");
  g_ptr_array_add(d->shapes, s);
  cairo_surface_t *surface =
      cairo_recording_surface_create(CAIRO_CONTENT_COLOR_ALPHA, NULL);
  cairo_t *c = cairo_create(surface);
  draw_shape(c, d, s);
  cairo_destroy(c);
  double x, y, w, h;
  cairo_recording_surface_ink_extents(surface, &x, &y, &w, &h);
  g_assert_cmpfloat(h, >, 20);
  double bx, by, bw, bh;
  doc_bounds(d, &bx, &by, &bw, &bh);
  /* Connector bounds describe the path and caption; drawing/export add a
   * stroke/arrowhead margin around them. */
  g_assert_cmpfloat(by + bh + s->width + 12, >=, y + h - 1);
  JsonNode *facts = shape_render_facts(d, s);
  g_assert_false(jbool(json_node_get_object(facts), "overflow", TRUE));
  g_assert_cmpfloat(jnum(json_node_get_object(facts), "effective_font_size", 0),
                    ==, 14);
  json_node_free(facts);
  cairo_surface_destroy(surface);
  doc_free(d);
}

static void indexed_atomic_edits(void) {
  Doc *d = fixture();
  Shape *unchanged = doc_find(d, "circle"), *original = doc_find(d, "box");
  char *warm = doc_serialize(d, NULL);
  g_free(warm);
  JsonNode *bad = json_parse("[{\"op\":\"move\",\"id\":\"box\",\"dx\":7},{"
                             "\"op\":\"delete\",\"id\":\"missing\"}]",
                             NULL);
  GError *error = NULL;
  g_assert_false(doc_apply(d, json_node_get_array(bad), "failed", &error));
  g_clear_error(&error);
  json_node_free(bad);
  g_assert_true(doc_find(d, "box") == original);
  g_assert_cmpfloat(original->x, ==, 0);
  apply(d, "[{\"op\":\"move\",\"id\":\"box\",\"dx\":7}]");
  g_assert_true(doc_find(d, "circle") == unchanged);
  g_assert_true(doc_find(d, "box") != original);
  /* Cached serialization also detects direct property changes in callers. */
  shape_string_set(&unchanged->label, "Updated outside transaction");
  char *serialized = doc_serialize(d, NULL);
  g_assert_nonnull(strstr(serialized, "Updated outside transaction"));
  g_free(serialized);
  Doc view = *d;
  view.shapes = g_ptr_array_new();
  Shape *clone = shape_clone(unchanged);
  clone->x = 999;
  g_ptr_array_add(view.shapes, clone);
  g_assert_true(doc_find(&view, "circle") == clone);
  g_assert_true(doc_find(d, "circle") == unchanged);
  shape_free(clone);
  g_ptr_array_unref(view.shapes);
  apply(d, "[{\"op\":\"group\",\"id\":\"circle\",\"changes\":{\"parent\":"
           "\"group\"}}]");
  g_assert_cmpuint(doc_group(d, "group")->len, ==, 1);
  apply(d, "[{\"op\":\"reorder\",\"id\":\"box\",\"index\":2}]");
  g_assert_cmpstr(((Shape *)g_ptr_array_index(d->shapes, 2))->id, ==, "box");
  g_assert_true(doc_undo(d, FALSE, NULL));
  g_assert_cmpstr(((Shape *)g_ptr_array_index(d->shapes, 0))->id, ==, "box");
  apply(d, "[{\"op\":\"delete\",\"id\":\"box\"}]");
  g_assert_null(doc_find(d, "box"));
  g_assert_true(doc_undo(d, FALSE, NULL));
  g_assert_nonnull(doc_find(d, "box"));
  doc_free(d);
}
static void spatial_visibility(void) {
  Doc *d = fixture();
  SceneCache *cache = scene_cache_new();
  apply(d,
        "[{\"op\":\"create\",\"shape\":{\"id\":\"outside\",\"type\":\"text\","
        "\"x\":5000,\"y\":5000,\"label\":\"Offscreen\"}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"giant\",\"type\":\"rectangle\","
        "\"x\":-10000,\"y\":-10000,\"w\":20000,\"h\":20000}}]");
  GPtrArray *near = scene_cache_query(cache, d, 0, 0, 160, 100);
  gboolean giant = FALSE;
  for (guint i = 0; i < near->len; i++) {
    Shape *shape = g_ptr_array_index(near, i);
    g_assert_cmpstr(shape->id, !=, "outside");
    if (!strcmp(shape->id, "giant"))
      giant = TRUE;
  }
  g_assert_true(giant);
  g_ptr_array_unref(near);
  apply(d, "[{\"op\":\"move\",\"id\":\"outside\",\"dx\":-5000,\"dy\":-5000}]");
  near = scene_cache_query(cache, d, 0, 0, 160, 100);
  gboolean moved = FALSE;
  for (guint i = 0; i < near->len; i++)
    if (!strcmp(((Shape *)g_ptr_array_index(near, i))->id, "outside"))
      moved = TRUE;
  g_assert_true(moved);
  g_ptr_array_unref(near);
  g_assert_true(doc_undo(d, FALSE, NULL));
  near = scene_cache_query(cache, d, 0, 0, 160, 100);
  for (guint i = 0; i < near->len; i++)
    g_assert_cmpstr(((Shape *)g_ptr_array_index(near, i))->id, !=, "outside");
  g_ptr_array_unref(near);
  scene_cache_free(cache);
  doc_free(d);
}
static void metadata_parsing(void) {
  const char *text =
      "{\"version\":2,\"objects\":[{\"id\":\"a\",\"revision\":3,"
      "\"points\":[[1,2],[3,4]],\"extra\":{\"values\":[{},5,null]}},"
      "{\"id\":\"b\",\"revision\":7}],\"deleted\":[\"old\"],\"result\":{\"ok\":"
      "true}}";
  GHashTable *revisions =
      g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
  JsonNode *n = json_parse_metadata(text, revisions, NULL);
  g_assert_nonnull(n);
  JsonObject *o = json_node_get_object(n);
  g_assert_cmpint(jnum(o, "version", 0), ==, 2);
  g_assert_cmpuint(
      json_array_get_length(json_object_get_array_member(o, "objects")), ==, 0);
  g_assert_cmpstr(json_array_get_string_element(
                      json_object_get_array_member(o, "deleted"), 0),
                  ==, "old");
  g_assert_cmpuint(*(guint64 *)g_hash_table_lookup(revisions, "a"), ==, 3);
  g_assert_cmpuint(*(guint64 *)g_hash_table_lookup(revisions, "b"), ==, 7);
  json_node_free(n);
  GError *error = NULL;
  n = json_parse_metadata("{\"version\":2,\"objects\":[{}, {\"points\":[1,2]]}",
                          NULL, &error);
  g_assert_null(n);
  g_assert_nonnull(error);
  g_clear_error(&error);
  g_hash_table_unref(revisions);
}
static void packed_snapshot_mutations(void) {
  Doc *d = doc_new("Packed snapshot");
  apply(d,
        "[{\"op\":\"create\",\"shape\":{\"id\":\"ink\",\"type\":\"pen\","
        "\"x\":0,\"y\":0,\"w\":100,\"h\":100,\"points\":[[0,0],[100,100]]}}]");
  char *before = doc_serialize(d, NULL);
  Shape *s = doc_find(d, "ink");
  /* These changes intentionally bypass revision/transaction bookkeeping. */
  g_array_index(s->points, Point, 0).x = 7;
  s->bold = TRUE;
  s->font_size = 23;
  shape_string_set(&s->font, "Serif");
  char *after = doc_serialize(d, NULL);
  g_assert_cmpstr(before, !=, after);
  JsonNode *n = json_parse(after, NULL);
  JsonObject *o = json_array_get_object_element(
      json_object_get_array_member(json_node_get_object(n), "objects"), 0);
  JsonArray *point = json_array_get_array_element(
      json_object_get_array_member(o, "points"), 0);
  g_assert_cmpfloat(json_array_get_double_element(point, 0), ==, 7);
  g_assert_true(jbool(o, "bold", FALSE));
  g_assert_cmpfloat(jnum(o, "font_size", 0), ==, 23);
  g_assert_cmpstr(jstr(o, "font", ""), ==, "Serif");
  Shape *clone = shape_clone(s);
  shape_free(clone);
  char *again = doc_serialize(d, NULL);
  g_assert_cmpstr(after, ==, again);
  g_free(before);
  g_free(after);
  g_free(again);
  json_node_free(n);
  doc_free(d);
}
static void cached_scene_pixels(void) {
  Doc *d = fixture();
  SceneCache *cache = scene_cache_new();
  for (int i = 0; i < 270; i++) {
    Shape *shape = shape_new(i % 3 ? "rounded" : "text", (i % 15) * 60,
                             (i / 15) * 30, 100, 50);
    if (i % 3) {
      shape_string_set(&shape->fill, "#79e3bd");
      shape->fill_opacity = .4;
    } else {
      shape_string_set(&shape->label, "Two\nlines");
      shape->h = 70;
      shape->line_height = 1.3;
    }
    g_ptr_array_add(d->shapes, shape);
  }
  const double zooms[] = {.1, .6333333333, 1, 2};
  for (int mutation = 0; mutation < 4; mutation++) {
    if (mutation == 1)
      apply(d, "[{\"op\":\"move\",\"id\":\"box\",\"dx\":50,\"dy\":40}]");
    if (mutation == 2)
      apply(d, "[{\"op\":\"delete\",\"id\":\"circle\"}]");
    if (mutation == 3)
      g_assert_true(doc_undo(d, FALSE, NULL));
    for (guint z = 0; z < G_N_ELEMENTS(zooms); z++)
      for (int device = 1; device <= 2; device++) {
        cairo_surface_t *surfaces[2];
        for (int mode = 0; mode < 2; mode++) {
          surfaces[mode] = cairo_image_surface_create(
              CAIRO_FORMAT_ARGB32, 640 * device, 480 * device);
          cairo_surface_set_device_scale(surfaces[mode], device, device);
          cairo_t *c = cairo_create(surfaces[mode]);
          cairo_set_source_rgb(c, 25 / 255., 30 / 255., 38 / 255.);
          cairo_paint(c);
          cairo_scale(c, zooms[z], zooms[z]);
          cairo_translate(c, -10, -5);
          if (mode)
            scene_cache_draw(cache, c, d, NULL);
          else
            draw_document(c, d);
          cairo_destroy(c);
          cairo_surface_flush(surfaces[mode]);
        }
        guint8 *a = cairo_image_surface_get_data(surfaces[0]),
               *b = cairo_image_surface_get_data(surfaces[1]);
        int stride = cairo_image_surface_get_stride(surfaces[0]);
        guint64 difference = 0, contrast = 0;
        const int bg[] = {38, 30, 25, 255};
        for (int y = 0; y < 480 * device; y++)
          for (int x = 0; x < 640 * device * 4; x++) {
            difference += abs(a[y * stride + x] - b[y * stride + x]);
            contrast += abs(a[y * stride + x] - bg[x % 4]);
          }
        g_test_message("cached render mutation=%d zoom=%g scale=%d error=%g",
                       mutation, zooms[z], device,
                       (double)difference / MAX(1, contrast));
        /* Recording surfaces may rasterize fractional edges differently.
         * Require agreement within one device pixel, while still rejecting
         * stale/missing geometry and visible changes away from antialiased
         * edges. Subpixel strokes at overview scale have proportionally larger
         * coverage error. */
        guint64 edge_error = 0;
        for (int y = 0; y < 480 * device; y++)
          for (int x = 0; x < 640 * device; x++) {
            int direct = 0;
            for (int k = 0; k < 3; k++)
              direct +=
                  abs(a[y * stride + x * 4 + k] - b[y * stride + x * 4 + k]);
            if (direct <= 12)
              continue;
            int forward = direct, reverse = direct;
            for (int yy = MAX(0, y - 1); yy <= MIN(480 * device - 1, y + 1);
                 yy++)
              for (int xx = MAX(0, x - 1); xx <= MIN(640 * device - 1, x + 1);
                   xx++) {
                int f = 0, r = 0;
                for (int k = 0; k < 3; k++) {
                  f += abs(a[y * stride + x * 4 + k] -
                           b[yy * stride + xx * 4 + k]);
                  r += abs(b[y * stride + x * 4 + k] -
                           a[yy * stride + xx * 4 + k]);
                }
                forward = MIN(forward, f);
                reverse = MIN(reverse, r);
              }
            edge_error += MAX(forward, reverse);
          }
        g_test_message("edge-aware error=%g",
                       (double)edge_error / MAX(1, contrast));
        g_assert_cmpfloat((double)edge_error / MAX(1, contrast), <,
                          MAX(.05, .01 / zooms[z]));
        cairo_surface_destroy(surfaces[0]);
        cairo_surface_destroy(surfaces[1]);
      }
  }
  scene_cache_free(cache);
  doc_free(d);
}

/* Pixel comparisons explicitly await progressive completion. Interactive
 * frames themselves must never secretly drain tile construction. */
static void settled_paint(SceneCache *cache, cairo_t *cr, Doc *d,
                          GHashTable *hidden, double zoom, double px, double py,
                          int w, int h, gboolean approximate, gboolean grid) {
  scene_cache_paint(cache, cr, d, hidden, zoom, px, py, w, h, approximate,
                    grid);
  guint steps = 0;
  while (scene_cache_warm(cache, d))
    g_assert_cmpuint(++steps, <, 10000);
  scene_cache_paint(cache, cr, d, hidden, zoom, px, py, w, h, approximate,
                    grid);
}
static void progressive_tiles(void) {
  Doc *d = doc_new("Progressive cancellation");
  for (int i = 0; i < 250; i++) {
    Shape *s = shape_new("rectangle", 20, 20, 220, 100);
    shape_string_set(&s->label, "A centred label\nwith another line");
    g_ptr_array_add(d->shapes, s);
  }
  SceneCache *cache = scene_cache_new();
  cairo_surface_t *surface =
      cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 512, 512);
  cairo_t *cr = cairo_create(surface);
  cairo_set_source_rgb(cr, 25 / 255., 30 / 255., 38 / 255.);
  cairo_paint(cr);
  scene_cache_paint(cache, cr, d, NULL, 1, 0, 0, 512, 512, FALSE, FALSE);
  /* The viewport is mapped lazily; an expired deadline paints no patches. */
  gsize mapped = scene_cache_bytes(cache);
  g_assert_cmpuint(mapped, ==, 512u * 512u * 4);
  gboolean changed;
  g_assert_true(scene_cache_step(cache, d, g_get_monotonic_time(), &changed));
  g_assert_false(changed);
  g_assert_cmpuint(scene_cache_bytes(cache), ==, mapped);
  scene_cache_step(cache, d, g_get_monotonic_time() + 1000, &changed);
  g_assert_cmpuint(scene_cache_bytes(cache), >, 0);
  /* Cancel a partially drawn tile whose shape pointers an edit can replace. */
  Shape *first = g_ptr_array_index(d->shapes, 0);
  char *command =
      g_strdup_printf("[{\"op\":\"delete\",\"id\":\"%s\"}]", first->id);
  apply(d, command);
  g_free(command);
  scene_cache_step(cache, d, g_get_monotonic_time() + 1000, &changed);
  /* Rapid reversals retain only bounded generations, including staging. */
  for (int i = 0; i < 30; i++) {
    scene_cache_paint(cache, cr, d, NULL, i % 2 ? 8 : .1, .33, -.17, 512, 512,
                      TRUE, FALSE);
    scene_cache_step(cache, d, g_get_monotonic_time() + 300, &changed);
    g_assert_cmpuint(scene_cache_bytes(cache), <=, LD_MAX_RASTER);
  }
  cairo_destroy(cr);
  cairo_surface_destroy(surface);
  scene_cache_free(cache);
  doc_free(d);
}

static guint32 pixel(cairo_surface_t *surface, int x, int y) {
  cairo_surface_flush(surface);
  guint32 *data = (guint32 *)cairo_image_surface_get_data(surface);
  return data[y * cairo_image_surface_get_stride(surface) / 4 + x] & 0xffffff;
}
static void progressive_preview(void) {
  Doc *d = doc_new("Preview coverage");
  apply(d, "[{\"op\":\"create\",\"shape\":{\"id\":\"near\",\"type\":"
           "\"rectangle\",\"x\":100,\"y\":100,\"w\":200,\"h\":100,\"fill\":"
           "\"#ff0000\",\"fill_opacity\":1}},{\"op\":\"create\",\"shape\":"
           "{\"id\":\"far\",\"type\":\"rectangle\",\"x\":2500,\"y\":100,"
           "\"w\":200,\"h\":100,\"fill\":\"#0000ff\",\"fill_opacity\":1}}]");
  SceneCache *cache = scene_cache_new();
  cairo_surface_t *surface =
      cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 800, 500);
  cairo_t *cr = cairo_create(surface);
  settled_paint(cache, cr, d, NULL, 1, 0, 0, 800, 500, FALSE, FALSE);
  scene_cache_paint(cache, cr, d, NULL, .1, 0, 0, 800, 500, TRUE, FALSE);
  /* Old pixels move immediately; newly revealed content waits for a job. */
  g_assert_cmphex(pixel(surface, 15, 15), ==, 0xff0000);
  g_assert_cmphex(pixel(surface, 260, 15), ==, 0x1b1d1e);
  apply(d, "[{\"op\":\"delete\",\"id\":\"near\"}]");
  scene_cache_paint(cache, cr, d, NULL, .1, 0, 0, 800, 500, TRUE, FALSE);
  /* Invalidated preview pixels must be erased before fresh tiles arrive. */
  g_assert_cmphex(pixel(surface, 15, 15), ==, 0x1b1d1e);
  settled_paint(cache, cr, d, NULL, .1, 0, 0, 800, 500, FALSE, FALSE);
  g_assert_cmphex(pixel(surface, 260, 15), ==, 0x0000ff);
  GHashTable *hidden = g_hash_table_new(g_str_hash, g_str_equal);
  g_hash_table_add(hidden, "far");
  scene_cache_paint(cache, cr, d, hidden, .1, 0, 0, 800, 500, TRUE, FALSE);
  g_assert_cmphex(pixel(surface, 260, 15), ==, 0x1b1d1e);
  g_hash_table_unref(hidden);
  d->generation++;
  scene_cache_paint(cache, cr, d, NULL, .1, 0, 0, 800, 500, FALSE, FALSE);
  g_assert_cmpuint(scene_cache_bytes(cache), >=, 800u * 500u * 4);
  g_assert_cmpuint(scene_cache_bytes(cache), <, 800u * 500u * 4 + 4096);
  g_assert_cmphex(pixel(surface, 260, 15), ==, 0x1b1d1e);
  cairo_destroy(cr);
  cairo_surface_destroy(surface);
  scene_cache_free(cache);
  doc_free(d);
}
static void raster_compare(SceneCache *tiles, SceneCache *reference, Doc *d,
                           GHashTable *hidden, double zoom, double px,
                           double py, int scale, gboolean grid) {
  cairo_surface_t *surfaces[2];
  for (int mode = 0; mode < 2; mode++) {
    surfaces[mode] = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
                                                800 * scale, 500 * scale);
    cairo_surface_set_device_scale(surfaces[mode], scale, scale);
    cairo_t *c = cairo_create(surfaces[mode]);
    cairo_set_source_rgb(c, 27 / 255., 29 / 255., 30 / 255.);
    cairo_paint(c);
    if (mode) {
      settled_paint(tiles, c, d, hidden, zoom, px, py, 800, 500, FALSE, grid);
    } else {
      if (grid)
        scene_cache_grid(reference, c, 800, 500, zoom, px, py);
      cairo_translate(c, px, py);
      cairo_scale(c, zoom, zoom);
      for (guint i = 0; i < d->shapes->len; i++) {
        Shape *shape = g_ptr_array_index(d->shapes, i);
        if (!hidden || !g_hash_table_contains(hidden, shape->id))
          draw_shape(c, d, shape);
      }
    }
    cairo_destroy(c);
    cairo_surface_flush(surfaces[mode]);
  }
  const guint8 *a = cairo_image_surface_get_data(surfaces[0]),
               *b = cairo_image_surface_get_data(surfaces[1]);
  int stride = cairo_image_surface_get_stride(surfaces[0]);
  guint64 difference = 0, contrast = 0;
  const int bg[] = {30, 29, 27, 255};
  for (int y = 0; y < 500 * scale; y++)
    for (int x = 0; x < 800 * scale * 4; x++) {
      difference += abs(a[y * stride + x] - b[y * stride + x]);
      contrast += abs(a[y * stride + x] - bg[x % 4]);
    }
  double error = (double)difference / MAX(1, contrast);
  g_test_message("raster zoom=%g scale=%d pixel error=%g", zoom, scale, error);
  if (error >= .005) {
    cairo_surface_write_to_png(surfaces[0], "build/raster-reference.png");
    cairo_surface_write_to_png(surfaces[1], "build/raster-result.png");
  }
  g_assert_cmpfloat(error, <, .005);
  cairo_surface_destroy(surfaces[0]);
  cairo_surface_destroy(surfaces[1]);
}
static void preview_sharpens(void) {
  Doc *d = fixture();
  SceneCache *cache = scene_cache_new(), *reference = scene_cache_new();
  for (int scale = 1; scale <= 2; scale++) {
    cairo_surface_t *image = cairo_image_surface_create(
        CAIRO_FORMAT_ARGB32, 800 * scale, 500 * scale);
    cairo_surface_set_device_scale(image, scale, scale);
    cairo_t *cr = cairo_create(image);
    settled_paint(cache, cr, d, NULL, 1, 50.33, 80.125, 800, 500, FALSE, FALSE);
    gsize sharp = scene_cache_bytes(cache);
    settled_paint(cache, cr, d, NULL, 1, 50.33, 80.125, 800, 500, TRUE, FALSE);
    g_assert_cmpuint(scene_cache_bytes(cache), <, sharp / 8 + 4096);
    double px = 50.33, py = 80.125;
    for (int i = 0; i < 80; i++) {
      px -= .8;
      py += .6;
      scene_cache_paint(cache, cr, d, NULL, 1, px, py, 800, 500, TRUE, FALSE);
      gboolean changed;
      scene_cache_step(cache, d, g_get_monotonic_time() + 500, &changed);
      g_assert_cmpuint(scene_cache_bytes(cache), <=, LD_MAX_RASTER);
    }
    cairo_destroy(cr);
    cairo_surface_destroy(image);
    /* Native sharpness and positioning must return after the coarse pans. */
    raster_compare(cache, reference, d, NULL, 1, px, py, scale, FALSE);
  }
  scene_cache_free(cache);
  scene_cache_free(reference);
  doc_free(d);
}
static double surface_norm_diff(cairo_surface_t *ref, cairo_surface_t *test,
                                int pw, int ph) {
  cairo_surface_flush(ref);
  cairo_surface_flush(test);
  const guint8 *a = cairo_image_surface_get_data(ref),
               *b = cairo_image_surface_get_data(test);
  int sa = cairo_image_surface_get_stride(ref),
      sb = cairo_image_surface_get_stride(test);
  guint64 diff = 0, contrast = 0;
  const int bg[] = {30, 29, 27, 255};
  for (int y = 0; y < ph; y++)
    for (int x = 0; x < pw * 4; x++) {
      diff += abs(a[y * sa + x] - b[y * sb + x]);
      contrast += abs(a[y * sa + x] - bg[x % 4]);
    }
  return (double)diff / MAX(1, contrast);
}
static cairo_surface_t *replay_recording(cairo_surface_t *rec, int lw, int lh,
                                         double dest_scale) {
  int pw = (int)lround(lw * dest_scale), ph = (int)lround(lh * dest_scale);
  cairo_surface_t *img = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pw, ph);
  cairo_surface_set_device_scale(img, dest_scale, dest_scale);
  cairo_t *cr = cairo_create(img);
  cairo_set_source_rgb(cr, 27 / 255., 29 / 255., 30 / 255.);
  cairo_paint(cr);
  cairo_set_source_surface(cr, rec, 0, 0);
  cairo_paint(cr);
  cairo_destroy(cr);
  return img;
}
static void fractional_recording_presentation(void) {
  Doc *d = doc_new("Fractional");
  apply(d,
        "[{\"op\":\"create\",\"shape\":{\"id\":\"diag\",\"type\":\"line\","
        "\"x\":24,\"y\":24,\"w\":320,\"h\":210,\"stroke\":\"#e5e7eb\"}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"card\",\"type\":\"rectangle\","
        "\"x\":90,\"y\":70,\"w\":240,\"h\":130,\"stroke\":\"#ffffff\","
        "\"label\":\"Dashboard Sharpness\"}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"oval\",\"type\":\"ellipse\","
        "\"x\":390,\"y\":50,\"w\":170,\"h\":170,\"stroke\":\"#60a5fa\"}}]");
  SceneCache *cache = scene_cache_new();
  scene_cache_set_target_scale(cache, 2.0);
  cairo_rectangle_t ext = {0, 0, 800, 500};
  cairo_surface_t *rec = cairo_recording_surface_create(CAIRO_CONTENT_COLOR_ALPHA, &ext);
  cairo_t *rcr = cairo_create(rec);
  settled_paint(cache, rcr, d, NULL, 1.0, 20.0, 15.0, 800, 500, FALSE, FALSE);
  cairo_destroy(rcr);
  gsize settled_bytes = scene_cache_bytes(cache);
  g_assert_cmpuint(settled_bytes, >=, 1600u * 1000u * 4);

  /* Interactive preview stays coarse, then rapid zoom/resize recovers crispness. */
  cairo_surface_t *move_rec = cairo_recording_surface_create(CAIRO_CONTENT_COLOR_ALPHA, &ext);
  cairo_t *mcr = cairo_create(move_rec);
  scene_cache_paint(cache, mcr, d, NULL, 0.5, 45.0, 30.0, 800, 500, TRUE, FALSE);
  cairo_destroy(mcr);
  cairo_surface_destroy(move_rec);
  g_assert_cmpuint(scene_cache_bytes(cache), <, settled_bytes / 8 + 4096);

  cairo_surface_t *settled_rec = cairo_recording_surface_create(CAIRO_CONTENT_COLOR_ALPHA, &ext);
  cairo_t *scr = cairo_create(settled_rec);
  settled_paint(cache, scr, d, NULL, 1.0, 20.0, 15.0, 800, 500, FALSE, FALSE);
  cairo_destroy(scr);

  /* Smooth 2x -> 1.25x reference vs replayed GTK4-style recording surface. */
  cairo_surface_t *vec2 = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1600, 1000);
  cairo_surface_set_device_scale(vec2, 2.0, 2.0);
  cairo_t *v2cr = cairo_create(vec2);
  cairo_set_source_rgb(v2cr, 27 / 255., 29 / 255., 30 / 255.);
  cairo_paint(v2cr);
  cairo_translate(v2cr, 20.0, 15.0);
  for (guint i = 0; i < d->shapes->len; i++)
    draw_shape(v2cr, d, g_ptr_array_index(d->shapes, i));
  cairo_destroy(v2cr);

  cairo_surface_t *vec125 = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1000, 625);
  cairo_surface_set_device_scale(vec125, 1.25, 1.25);
  cairo_t *v125 = cairo_create(vec125);
  cairo_set_source_rgb(v125, 27 / 255., 29 / 255., 30 / 255.);
  cairo_paint(v125);
  cairo_translate(v125, 20.0, 15.0);
  for (guint i = 0; i < d->shapes->len; i++)
    draw_shape(v125, d, g_ptr_array_index(d->shapes, i));
  cairo_destroy(v125);

  cairo_surface_t *nearest125 = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1000, 625);
  cairo_surface_set_device_scale(nearest125, 1.25, 1.25);
  cairo_t *n125 = cairo_create(nearest125);
  cairo_set_source_surface(n125, vec2, 0, 0);
  cairo_pattern_set_filter(cairo_get_source(n125), CAIRO_FILTER_NEAREST);
  cairo_paint(n125);
  cairo_destroy(n125);

  cairo_surface_t *ref125 = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1000, 625);
  cairo_surface_set_device_scale(ref125, 1.25, 1.25);
  cairo_t *r125 = cairo_create(ref125);
  cairo_set_source_surface(r125, vec2, 0, 0);
  cairo_pattern_set_filter(cairo_get_source(r125), CAIRO_FILTER_BILINEAR);
  cairo_paint(r125);
  cairo_destroy(r125);

  cairo_surface_t *got125 = replay_recording(settled_rec, 800, 500, 1.25);
  double err_smooth_ref = surface_norm_diff(ref125, got125, 1000, 625);
  double err_vec125 = surface_norm_diff(vec125, got125, 1000, 625);
  double err_nearest_vec125 = surface_norm_diff(vec125, nearest125, 1000, 625);
  double err_vs_nearest = surface_norm_diff(nearest125, got125, 1000, 625);
  g_test_message("fractional 1.25x: vs smooth ref=%g, vs direct vec=%g (nearest=%g), diff from nearest=%g",
                 err_smooth_ref, err_vec125, err_nearest_vec125, err_vs_nearest);
  g_assert_cmpfloat(err_smooth_ref, <, .005);
  g_assert_cmpfloat(err_vec125, <, err_nearest_vec125 * 0.7);
  g_assert_cmpfloat(err_vs_nearest, >, .02);

  /* Replaying the 2x recording at integer 2x also stays faithful to vector. */
  cairo_surface_t *got200 = replay_recording(settled_rec, 800, 500, 2.0);
  double err_int200 = surface_norm_diff(vec2, got200, 1600, 1000);
  g_test_message("integer 2.0x replay vs 2x vector error=%g", err_int200);
  g_assert_cmpfloat(err_int200, <, .005);

  /* Rapid zoom + resize also settles within the raster cap and stays smooth. */
  cairo_rectangle_t wide_ext = {0, 0, 1200, 700};
  cairo_surface_t *wide_rec =
      cairo_recording_surface_create(CAIRO_CONTENT_COLOR_ALPHA, &wide_ext);
  cairo_t *wcr = cairo_create(wide_rec);
  settled_paint(cache, wcr, d, NULL, 0.5, 45.0, 30.0, 1200, 700, FALSE, FALSE);
  cairo_destroy(wcr);
  g_assert_cmpuint(scene_cache_bytes(cache), <=, LD_MAX_RASTER);
  cairo_surface_t *wvec2 = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 2400, 1400);
  cairo_surface_set_device_scale(wvec2, 2.0, 2.0);
  cairo_t *wv2 = cairo_create(wvec2);
  cairo_set_source_rgb(wv2, 27 / 255., 29 / 255., 30 / 255.);
  cairo_paint(wv2);
  cairo_translate(wv2, 45.0, 30.0);
  cairo_scale(wv2, 0.5, 0.5);
  for (guint i = 0; i < d->shapes->len; i++)
    draw_shape(wv2, d, g_ptr_array_index(d->shapes, i));
  cairo_destroy(wv2);
  cairo_surface_t *wref125 = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1500, 875);
  cairo_surface_set_device_scale(wref125, 1.25, 1.25);
  cairo_t *wr125 = cairo_create(wref125);
  cairo_set_source_surface(wr125, wvec2, 0, 0);
  cairo_pattern_set_filter(cairo_get_source(wr125), CAIRO_FILTER_BILINEAR);
  cairo_paint(wr125);
  cairo_destroy(wr125);
  cairo_surface_t *wgot125 = replay_recording(wide_rec, 1200, 700, 1.25);
  g_assert_cmpfloat(surface_norm_diff(wref125, wgot125, 1500, 875), <, .005);

  cairo_surface_destroy(wgot125);
  cairo_surface_destroy(wref125);
  cairo_surface_destroy(wvec2);
  cairo_surface_destroy(wide_rec);
  cairo_surface_destroy(got200);
  cairo_surface_destroy(got125);
  cairo_surface_destroy(ref125);
  cairo_surface_destroy(nearest125);
  cairo_surface_destroy(vec125);
  cairo_surface_destroy(vec2);
  cairo_surface_destroy(settled_rec);
  cairo_surface_destroy(rec);
  scene_cache_free(cache);
  doc_free(d);
}
static void raster_invalidation(void) {
  Doc *d = fixture();
  apply(
      d,
      "[{\"op\":\"create\",\"shape\":{\"id\":\"overlap\",\"type\":\"ellipse\","
      "\"x\":-60,\"y\":40,\"w\":900,\"h\":140,\"fill\":\"#79e3bd\",\"fill_"
      "opacity\":0.4,\"label\":\"Tiles and transparency\"}}]");
  SceneCache *tiles = scene_cache_new(), *reference = scene_cache_new();
  GHashTable *hidden = g_hash_table_new(g_str_hash, g_str_equal);
  double zooms[] = {.1, .43383773466456316, 1, 2};
  for (guint z = 0; z < G_N_ELEMENTS(zooms); z++)
    for (int scale = 1; scale <= 2; scale++) {
      double zoom = zooms[z], px = 100.33, py = 80.125;
      for (int op = 0; op < 13; op++) {
        if (op == 1)
          apply(d, "[{\"op\":\"move\",\"id\":\"box\",\"dx\":31,\"dy\":19}]");
        if (op == 2)
          apply(d, "[{\"op\":\"reorder\",\"id\":\"overlap\",\"index\":0}]");
        if (op == 3)
          apply(d, "[{\"op\":\"delete\",\"id\":\"circle\"}]");
        if (op == 4)
          g_assert_true(doc_undo(d, FALSE, NULL));
        if (op == 5)
          g_assert_true(doc_undo(d, TRUE, NULL));
        if (op == 6)
          g_assert_true(doc_undo(d, FALSE, NULL));
        if (op == 7) {
          g_hash_table_add(hidden, "box");
          g_hash_table_add(hidden, "edge");
        }
        if (op == 8)
          g_hash_table_remove_all(hidden);
        if (op == 9) {
          px -= 512.5;
          py -= 211.25;
        }
        if (op == 10)
          apply(d, "[{\"op\":\"create\",\"shape\":{\"id\":\"spawn\",\"type\":"
                   "\"rectangle\",\"x\":200,\"y\":50,\"w\":120,\"h\":90,"
                   "\"fill\":\"#83baff\"}}]");
        if (op == 11)
          apply(d, "[{\"op\":\"delete\",\"id\":\"spawn\"}]");
        if (op == 12)
          apply(d, "[{\"op\":\"update\",\"id\":\"overlap\",\"changes\":{"
                   "\"label\":\"A changed label\",\"font_size\":22}}]");
        raster_compare(tiles, reference, d, hidden, zoom, px, py, scale, FALSE);
      }
    }
  d->generation++;
  raster_compare(tiles, reference, d, hidden, 1, 100.33, 80.125, 2, FALSE);
  g_hash_table_unref(hidden);
  scene_cache_free(reference);
  scene_cache_free(tiles);
  doc_free(d);
}
static void interactive_invalidation(void) {
  Doc *d = fixture();
  SceneCache *cached = scene_cache_new();
  scene_cache_set_interactive(cached, TRUE);
  GHashTable *hidden = g_hash_table_new(g_str_hash, g_str_equal);
  PangoCairoFontMap *fonts = PANGO_CAIRO_FONT_MAP(pango_cairo_font_map_get_default());
  double original_dpi = pango_cairo_font_map_get_resolution(fonts);
  for (guint op = 0; op < 9; op++) {
    if (op == 1) g_hash_table_add(hidden, "box");
    if (op == 2) {
      g_hash_table_remove_all(hidden);
      g_hash_table_add(hidden, "edge");
    }
    if (op == 3) g_hash_table_remove_all(hidden);
    if (op == 4)
      apply(d, "[{\"op\":\"update\",\"id\":\"box\",\"changes\":{\"font_size\":10}}]");
    if (op == 5)
      apply(d, "[{\"op\":\"update\",\"id\":\"box\",\"changes\":{\"font_size\":30,\"label\":\"New label\"}}]");
    if (op == 6) g_assert_true(doc_undo(d, FALSE, NULL));
    if (op == 7) pango_cairo_font_map_set_resolution(fonts, 144);
    if (op == 8) d->generation++;
    SceneCache *fresh = scene_cache_new();
    scene_cache_set_interactive(fresh, TRUE);
    cairo_surface_t *images[2];
    for (int i = 0; i < 2; i++) {
      images[i] = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1600, 1000);
      cairo_surface_set_device_scale(images[i], 2, 2);
      cairo_t *cr = cairo_create(images[i]);
      SceneCache *cache = i ? cached : fresh;
      if (!i)
        settled_paint(cache, cr, d, hidden, .4, 100.33, 80.125,
                      800, 500, FALSE, FALSE);
      else {
        scene_cache_paint(cache, cr, d, hidden, .4, 100.33, 80.125,
                          800, 500, FALSE, FALSE);
        for (guint work = 0; scene_cache_pending(cache) && work < 1000; work++) {
          gboolean changed;
          scene_cache_step(cache, d, g_get_monotonic_time() + 200, &changed);
          if (changed) {
            cairo_save(cr);
            GdkRectangle damage;
            g_assert_true(scene_cache_damage(cache, .4, 100.33, 80.125, 800, 500, &damage));
            cairo_rectangle(cr, damage.x, damage.y, damage.width, damage.height);
            cairo_clip(cr);
            scene_cache_paint(cache, cr, d, hidden, .4, 100.33, 80.125,
                              800, 500, FALSE, FALSE);
            cairo_restore(cr);
          }
        }
      }
      g_assert_false(scene_cache_pending(i ? cached : fresh));
      cairo_destroy(cr);
      cairo_surface_flush(images[i]);
    }
    guint8 *a = cairo_image_surface_get_data(images[0]),
           *b = cairo_image_surface_get_data(images[1]);
    gsize bytes = cairo_image_surface_get_stride(images[0]) * 1000;
    guint64 difference = 0;
    for (gsize i = 0; i < bytes; i++) difference += abs(a[i] - b[i]);
    g_test_message("interactive mutation=%u mean pixel difference=%g", op,
                   (double)difference / bytes);
    g_assert_cmpfloat((double)difference / bytes, <, .01);
    for (int i = 0; i < 2; i++) cairo_surface_destroy(images[i]);
    scene_cache_free(fresh);
  }
  pango_cairo_font_map_set_resolution(fonts, original_dpi);
  scene_cache_free(cached);
  g_hash_table_unref(hidden);
  doc_free(d);
}
static void raster_budget(void) {
  Doc *d = doc_new("Raster budget");
  g_ptr_array_add(d->shapes, shape_new("rectangle", 0, 0, 200000, 512));
  SceneCache *cache = scene_cache_new();
  cairo_surface_t *surface =
      cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 512, 512);
  for (int i = 0; i < 80; i++) {
    cairo_t *c = cairo_create(surface);
    settled_paint(cache, c, d, NULL, 1, -1024 * i, 0, 512, 512, FALSE, FALSE);
    cairo_destroy(c);
    g_assert_cmpuint(scene_cache_bytes(cache), <=, LD_MAX_RASTER);
  }
  /* Moving through eighty separate world regions retains one viewport. */
  g_assert_cmpuint(scene_cache_bytes(cache), ==, 512u * 512u * 4);
  d->generation++;
  cairo_t *c = cairo_create(surface);
  settled_paint(cache, c, d, NULL, 1, 0, 0, 512, 512, FALSE, FALSE);
  cairo_destroy(c);
  g_assert_cmpuint(scene_cache_bytes(cache), <, 20u * 1024 * 1024);
  for (int i = 0; i < 100 && scene_cache_warm(cache, d); i++)
    g_assert_cmpint(i, <, 99);
  g_assert_false(scene_cache_warm(cache, d));
  c = cairo_create(surface);
  scene_cache_paint(cache, c, d, NULL, 1, -300000, 0, 512, 512, TRUE, FALSE);
  g_assert_cmpuint(scene_cache_bytes(cache), ==, 0);
  cairo_destroy(c);
  scene_cache_free(cache);
  cairo_surface_destroy(surface);
  doc_free(d);
}

static void raster_zoom_grid(void) {
  Doc *d = doc_new("Zoom fallback");
  apply(d, "[{\"op\":\"create\",\"shape\":{\"id\":\"near\",\"type\":"
           "\"rectangle\",\"x\":100,\"y\":100,\"w\":200,\"h\":100,\"fill\":\"#"
           "ff0000\",\"fill_opacity\":1}},{\"op\":\"create\",\"shape\":{\"id\":"
           "\"far\",\"type\":\"rectangle\",\"x\":2500,\"y\":100,\"w\":200,"
           "\"h\":100,\"fill\":\"#0000ff\",\"fill_opacity\":1}}]");
  SceneCache *cache = scene_cache_new(), *reference = scene_cache_new();
  cairo_surface_t *image =
      cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 800, 500);
  cairo_t *c = cairo_create(image);
  settled_paint(cache, c, d, NULL, 1, 0, 0, 800, 500, FALSE, TRUE);
  cairo_destroy(c);
  c = cairo_create(image);
  settled_paint(cache, c, d, NULL, .1, 0, 0, 800, 500, TRUE, TRUE);
  cairo_destroy(c);
  cairo_surface_flush(image);
  guint32 *pixels = (guint32 *)cairo_image_surface_get_data(image);
  int stride = cairo_image_surface_get_stride(image) / 4;
  g_assert_cmphex(pixels[15 * stride + 20] & 0xffffff, ==, 0xff0000);
  g_assert_cmphex(pixels[15 * stride + 260] & 0xffffff, ==, 0x0000ff);
  /* Large jumps use a bounded direct fallback rather than thousands of cells.
   */
  c = cairo_create(image);
  settled_paint(cache, c, d, NULL, 8, 0, 0, 800, 500, FALSE, TRUE);
  cairo_destroy(c);
  c = cairo_create(image);
  settled_paint(cache, c, d, NULL, .1, 0, 0, 800, 500, TRUE, TRUE);
  cairo_destroy(c);
  cairo_surface_flush(image);
  pixels = (guint32 *)cairo_image_surface_get_data(image);
  g_assert_cmphex(pixels[15 * stride + 20] & 0xffffff, ==, 0xff0000);
  g_assert_cmphex(pixels[15 * stride + 260] & 0xffffff, ==, 0x0000ff);
  /* A settled zoom drops the preview and matches the vector path again. */
  raster_compare(cache, reference, d, NULL, .1, 0, 0, 1, FALSE);
  raster_compare(cache, reference, d, NULL, .43383773466456316, 7.25, 8.5, 2,
                 TRUE);
  /* Grid toggling must invalidate opaque canvas tiles without editing data. */
  guint64 revision = d->rev;
  c = cairo_create(image);
  settled_paint(cache, c, d, NULL, 1, 7.25, 8.5, 800, 500, FALSE, TRUE);
  cairo_destroy(c);
  c = cairo_create(image);
  settled_paint(cache, c, d, NULL, 1, 7.25, 8.5, 800, 500, FALSE, FALSE);
  cairo_destroy(c);
  cairo_surface_flush(image);
  pixels = (guint32 *)cairo_image_surface_get_data(image);
  g_assert_cmphex(pixels[8 * stride + 7] & 0xffffff, ==, 0x1b1d1e);
  g_assert_cmpuint(d->rev, ==, revision);
  Doc *empty = doc_new("Empty grid");
  for (int scale = 1; scale <= 2; scale++)
    raster_compare(cache, reference, empty, NULL, .43383773466456316, -37.25,
                   21.125, scale, TRUE);
  doc_free(empty);
  scene_cache_free(cache);
  scene_cache_free(reference);
  cairo_surface_destroy(image);
  doc_free(d);
}
static void grid_alignment(void) {
  const double zooms[] = {.1, .43383773466456316, 1, 2};
  for (guint z = 0; z < G_N_ELEMENTS(zooms); z++)
    for (int scale = 1; scale <= 2; scale++) {
      double step = 24 * zooms[z], px = -37.25, py = 21.125;
      while (step < 12)
        step *= 2;
      while (step > 60)
        step /= 2;
      cairo_surface_t *image = cairo_image_surface_create(
          CAIRO_FORMAT_ARGB32, 1536 * scale, 864 * scale);
      cairo_surface_set_device_scale(image, scale, scale);
      cairo_t *c = cairo_create(image);
      draw_grid(c, 1536, 864, zooms[z], px, py);
      cairo_destroy(c);
      cairo_surface_flush(image);
      guint32 *pixels = (guint32 *)cairo_image_surface_get_data(image);
      int stride = cairo_image_surface_get_stride(image) / 4;
      for (double y = fmod(py, step) + step; y < 862; y += step)
        for (double x = fmod(px, step) + step; x < 1534; x += step) {
          int alpha = 0;
          for (int yy = (int)(y * scale) - 1; yy <= (int)(y * scale) + 1; yy++)
            for (int xx = (int)(x * scale) - 1; xx <= (int)(x * scale) + 1;
                 xx++)
              alpha += pixels[yy * stride + xx] >> 24;
          g_assert_cmpint(alpha, >, 0);
        }
      cairo_surface_destroy(image);
    }
}

static void embedded_label_position(void) {
  const double zooms[] = {.43383773466456316, .633333333333, 1, 1.731};
  for (int sign = -1; sign <= 1; sign += 2)
    for (int scale = 1; scale <= 2; scale++)
      for (guint z = 0; z < G_N_ELEMENTS(zooms); z++) {
        Doc *d = doc_new("Embedded label position");
        Shape *s = shape_new("rounded", sign * 9699.333333333334, sign * 5660.,
                             211.33333333333334, 44);
        shape_string_set(&s->font, "Liberation Sans");
        shape_string_set(&s->label, "Tambah");
        shape_string_set(&s->fill, "#0047ab");
        shape_string_set(&s->stroke, "#0047ab");
        shape_string_set(&s->text_color, "#ffffff");
        s->font_size = 10.5;
        s->padding = 8;
        s->bold = TRUE;
        s->fill_opacity = 1;
        g_ptr_array_add(d->shapes, s);
        double zoom = zooms[z], px = 170.375 - s->x * zoom,
               py = 80.125 - s->y * zoom;
        SceneCache *cache = scene_cache_new();
        double offsets[5][4];
        for (int mode = 0; mode < 5; mode++) {
          cairo_surface_t *image = cairo_image_surface_create(
              CAIRO_FORMAT_ARGB32, 800 * scale, 400 * scale);
          cairo_surface_set_device_scale(image, scale, scale);
          cairo_t *c = cairo_create(image);
          cairo_set_source_rgb(c, 27 / 255., 29 / 255., 30 / 255.);
          cairo_paint(c);
          /* Match the native widget's incoming translation as well as pan. */
          cairo_translate(c, 20, 38);
          if (mode == 0) {
            cairo_translate(c, px, py);
            cairo_scale(c, zoom, zoom);
            draw_document(c, d);
          } else if (mode >= 3) {
            cairo_translate(c, px, py);
            cairo_scale(c, zoom, zoom);
            double dx = mode == 4 ? 9 / (zoom * scale) : 0,
                   dy = mode == 4 ? -7 / (zoom * scale) : 0;
            g_assert_true(
                scene_cache_drag(cache, c, d, d->shapes, zoom, dx, dy));
            g_assert_cmpuint(scene_cache_drag_bytes(cache), >, 0);
            g_assert_cmpuint(scene_cache_bytes(cache), <=, LD_MAX_RASTER);
          } else {
            if (mode == 2) {
              settled_paint(cache, c, d, NULL, zoom * 1.3, px, py, 760, 350,
                            FALSE, FALSE);
              settled_paint(cache, c, d, NULL, zoom, px, py, 760, 350, TRUE,
                            FALSE);
            }
            settled_paint(cache, c, d, NULL, zoom, px, py, 760, 350, FALSE,
                          FALSE);
          }
          cairo_destroy(c);
          cairo_surface_flush(image);
          guint32 *pixels = (guint32 *)cairo_image_surface_get_data(image);
          int stride = cairo_image_surface_get_stride(image) / 4;
          int bx0 = G_MAXINT, by0 = G_MAXINT, bx1 = -1, by1 = -1;
          int tx0 = G_MAXINT, ty0 = G_MAXINT, tx1 = -1, ty1 = -1;
          for (int y = 0; y < 400 * scale; y++)
            for (int x = 0; x < 800 * scale; x++) {
              guint32 rgb = pixels[y * stride + x] & 0xffffff;
              if (rgb == 0x0047ab) {
                bx0 = MIN(bx0, x);
                by0 = MIN(by0, y);
                bx1 = MAX(bx1, x);
                by1 = MAX(by1, y);
              }
              if (((rgb >> 16) & 255) > 64 && ((rgb >> 8) & 255) > 100 &&
                  (rgb & 255) > 190) {
                tx0 = MIN(tx0, x);
                ty0 = MIN(ty0, y);
                tx1 = MAX(tx1, x);
                ty1 = MAX(ty1, y);
              }
            }
          g_assert_cmpint(bx1, >, bx0);
          g_assert_cmpint(tx1, >, tx0);
          offsets[mode][0] = (tx0 + tx1 - bx0 - bx1) / 2.;
          offsets[mode][1] = (ty0 + ty1 - by0 - by1) / 2.;
          offsets[mode][2] = (bx0 + bx1) / 2.;
          offsets[mode][3] = (by0 + by1) / 2.;
          if (mode == 4) {
            offsets[mode][2] -= 9;
            offsets[mode][3] += 7;
          }
          if (mode) {
            g_test_message("label origin=%d scale=%d zoom=%g mode=%d "
                           "offset=%g,%g ref=%g,%g",
                           sign, scale, zoom, mode, offsets[mode][0],
                           offsets[mode][1], offsets[0][0], offsets[0][1]);
            for (int k = 0; k < 4; k++)
              g_assert_cmpfloat_with_epsilon(offsets[mode][k], offsets[0][k],
                                             1.);
          }
          cairo_surface_destroy(image);
        }
        scene_cache_end_drag(cache);
        g_assert_cmpuint(scene_cache_drag_bytes(cache), ==, 0);
        scene_cache_free(cache);
        doc_free(d);
      }
}
static void oversized_drag_fallback(void) {
  Doc *d = doc_new("Oversized translated selection");
  Shape *shape = shape_new("rectangle", -1000, -1000, 40000, 40000);
  shape_string_set(&shape->fill, "#0047ab");
  shape->fill_opacity = 1;
  g_ptr_array_add(d->shapes, shape);
  SceneCache *cache = scene_cache_new();
  cairo_surface_t *surface =
      cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 640, 480);
  cairo_t *c = cairo_create(surface);
  GHashTable *hidden = g_hash_table_new(g_str_hash, g_str_equal);
  g_hash_table_add(hidden, shape->id);
  settled_paint(cache, c, d, hidden, 1, 0, 0, 640, 480, FALSE, FALSE);
  gsize before = scene_cache_bytes(cache);
  g_assert_true(scene_cache_drag(cache, c, d, d->shapes, 1, 0, 0));
  g_assert_cmpuint(scene_cache_drag_bytes(cache), ==, 0);
  g_assert_cmpuint(scene_cache_bytes(cache), ==, before);
  cairo_destroy(c);
  cairo_surface_flush(surface);
  guint32 *pixels = (guint32 *)cairo_image_surface_get_data(surface);
  int stride = cairo_image_surface_get_stride(surface) / 4;
  g_assert_cmphex(pixels[240 * stride + 320] & 0xffffff, ==, 0x0047ab);
  scene_cache_end_drag(cache);
  g_hash_table_unref(hidden);
  cairo_surface_destroy(surface);
  scene_cache_free(cache);
  doc_free(d);
}
static void shared_snapshot_lifetime(void) {
  Doc *d = fixture();
  Shape *s = doc_find(d, "box"), *clone = shape_clone(s);
  g_assert_true(clone->label == s->label);
  shape_string_set(&clone->label, "Changed independently");
  g_assert_cmpstr(s->label, ==, "Hello");
  shape_free(clone);
  DocSnapshot *snapshot = doc_snapshot(d, NULL);
  char *before = doc_serialize(d, NULL);
  shape_string_set(&s->label, "New value, old revision");
  char *after = doc_serialize(d, NULL);
  g_assert_cmpstr(before, !=, after);
  doc_free(d);
  char *path = NULL;
  int fd = g_file_open_tmp("ss-frozen-XXXXXX", &path, NULL);
  close(fd);
  g_assert_true(doc_write_segments(path, snapshot, NULL));
  doc_snapshot_free(snapshot);
  char *saved = NULL;
  g_file_get_contents(path, &saved, NULL, NULL);
  g_assert_cmpstr(saved, ==, before);
  g_free(before);
  g_free(after);
  g_free(saved);
  g_unlink(path);
  g_free(path);
}
static void incremental_load_atomic(void) {
  Doc *d = fixture();
  char *path = NULL;
  int fd = g_file_open_tmp("ss-load-XXXXXX", &path, NULL);
  close(fd);
  const char *valid =
      "{\"unknown\":[{},3,\"ignored\"],\"version\":2,\"obj\\u0065cts\":[{"
      "\"id\":\"ink\",\"type\":\"pen\",\"points\":[[0,0],[10,20]]}]}";
  g_file_set_contents(path, valid, -1, NULL);
  g_assert_true(doc_load(d, path, NULL));
  g_assert_cmpuint(d->shapes->len, ==, 1);
  g_assert_cmpuint(doc_find(d, "ink")->points->len, ==, 2);
  char *before = doc_serialize(d, NULL);
  const char *invalid[] = {
      "{\"version\":2,\"objects\":[{\"type\":\"text\",\"label\":\"ok\"}],",
      "{\"version\":2,\"objects\":[{\"type\":\"no-such-type\"}]}",
      "{\"version\":2,\"objects\":[{\"id\":\"same\",\"type\":\"text\"},{\"id\":"
      "\"same\",\"type\":\"text\"}]}",
      "{\"version\":2,\"objects\":[{\"type\":\"line\",\"to\":\"missing\"}]}"};
  for (guint i = 0; i < G_N_ELEMENTS(invalid); i++) {
    g_file_set_contents(path, invalid[i], -1, NULL);
    GError *error = NULL;
    g_assert_false(doc_load(d, path, &error));
    g_assert_nonnull(error);
    g_clear_error(&error);
    char *after = doc_serialize(d, NULL);
    g_assert_cmpstr(after, ==, before);
    g_free(after);
  }
  /* Check document version before shape validation so format-7 drawings with
   * unfamiliar shapes report UNSUPPORTED_VERSION rather than shape errors. */
  const char *future_shapes[] = {
      "{\"version\":7,\"id\":\"f7\",\"objects\":[{\"id\":\"u1\",\"type\":"
      "\"future_chart\",\"rows\":3}]}",
      "{\"objects\":[{\"id\":\"u2\",\"type\":\"quantum_table\",\"bad\":true}],"
      "\"version\":8,\"id\":\"f8\"}",
      "{\"objects\":[{\"id\":\"u3\",\"type\":\"future_table\",\"rows\":2}],"
      "\"version\":1000001,\"id\":\"f1m1\"}",
      "{\"objects\":[{\"id\":\"u4\",\"type\":\"future_table\",\"rows\":2}],"
      "\"version\":3000000000,\"id\":\"f3b\"}",
  };
  for (guint i = 0; i < G_N_ELEMENTS(future_shapes); i++) {
    g_file_set_contents(path, future_shapes[i], -1, NULL);
    GError *error = NULL;
    g_assert_false(doc_load(d, path, &error));
    g_assert_true(
        g_error_matches(error, LD_DOC_ERROR, LD_DOC_ERROR_UNSUPPORTED_VERSION));
    g_assert_nonnull(strstr(error->message, "upgrade"));
    g_clear_error(&error);
    char *after = doc_serialize(d, NULL);
    g_assert_cmpstr(after, ==, before);
    g_free(after);
  }
  g_free(before);
  doc_free(d);
  g_unlink(path);
  char *lock = g_strconcat(path, ".lock", NULL);
  g_unlink(lock);
  g_free(lock);
  g_free(path);
}
static void overview_detail(void) {
  Doc *d = doc_new("Overview");
  Shape *shape = shape_new("text", 40, 40, 180, 80);
  shape_string_set(&shape->label, "Overview\nlabel");
  shape->font_size = 10;
  g_ptr_array_add(d->shapes, shape);
  double em = 10 *
              pango_cairo_font_map_get_resolution(
                  PANGO_CAIRO_FONT_MAP(pango_cairo_font_map_get_default())) /
              72.;
  const double zooms[] = {5 / em,   6 / em, 5.5 / em, 4.9 / em,
                          5.5 / em, 6 / em, 1};
  const gboolean shown[] = {FALSE, TRUE, TRUE, FALSE, FALSE, TRUE, TRUE};
  for (int scale = 1; scale <= 2; scale++) {
    SceneCache *cache = scene_cache_new();
    scene_cache_set_interactive(cache, TRUE);
    for (guint i = 0; i < G_N_ELEMENTS(zooms); i++) {
      RenderStats before = render_stats();
      cairo_surface_t *images[2];
      for (int mode = 0; mode < 2; mode++) {
        images[mode] = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
                                                  640 * scale, 300 * scale);
        cairo_surface_set_device_scale(images[mode], scale, scale);
        cairo_t *cr = cairo_create(images[mode]);
        cairo_set_source_rgb(cr, 27 / 255., 29 / 255., 30 / 255.);
        cairo_paint(cr);
        if (mode)
          settled_paint(cache, cr, d, NULL, zooms[i], 0, 0, 640, 300, FALSE,
                        FALSE);
        else {
          cairo_scale(cr, zooms[i], zooms[i]);
          draw_shape_detail(cr, d, shape, shown[i], TRUE, 0);
        }
        cairo_destroy(cr);
        cairo_surface_flush(images[mode]);
      }
      guint8 *a = cairo_image_surface_get_data(images[0]),
             *b = cairo_image_surface_get_data(images[1]);
      gsize bytes = cairo_image_surface_get_stride(images[0]) * 300 * scale;
      guint64 error = 0;
      for (gsize j = 0; j < bytes; j++)
        error += abs(a[j] - b[j]);
      g_assert_cmpfloat((double)error / bytes, <, .01);
      cairo_surface_destroy(images[0]);
      cairo_surface_destroy(images[1]);
      RenderStats after = render_stats();
      if (i > 0 && !shown[i])
        g_assert_cmpuint(after.layouts, ==, before.layouts);
    }
    cairo_surface_t *image = cairo_image_surface_create(
        CAIRO_FORMAT_ARGB32, 640 * scale, 300 * scale);
    cairo_surface_set_device_scale(image, scale, scale);
    cairo_t *cr = cairo_create(image);
    const double far[] = {.20, .22, .249, .25, .22, .20};
    const gboolean coarse[] = {TRUE, TRUE, TRUE, FALSE, FALSE, TRUE};
    for (guint i = 0; i < G_N_ELEMENTS(far); i++) {
      settled_paint(cache, cr, d, NULL, far[i], 0, 0, 640, 300, FALSE, FALSE);
      gsize native = 640u * 300u * scale * scale * 4;
      g_assert_cmpuint(scene_cache_bytes(cache), >=,
                       coarse[i] ? native / 4 : native);
      g_assert_cmpuint(scene_cache_bytes(cache), <,
                       (coarse[i] ? native / 4 : native) + 4096);
    }
    cairo_destroy(cr);
    cairo_surface_destroy(image);
    scene_cache_free(cache);
  }
  g_assert_cmpstr(shape->label, ==, "Overview\nlabel");
  doc_free(d);
}
static void object_count_limit(void) {
  Doc *d = doc_new("Object limit");
  for (guint i = 0; i < LD_MAX_OBJECTS; i++) {
    Shape *shape = shape_new("rectangle", i % 100, i / 100, 10, 10);
    shape_string_take(&shape->id, g_strdup_printf("limit-%u", i));
    g_ptr_array_add(d->shapes, shape);
  }
  char *path = NULL;
  int fd = g_file_open_tmp("ss-object-limit-XXXXXX", &path, NULL);
  close(fd);
  g_assert_true(doc_lock(d, path, NULL));
  g_assert_true(doc_save(d, NULL));
  doc_free(d);
  d = doc_new("Loaded limit");
  g_assert_true(doc_load(d, path, NULL));
  g_assert_cmpuint(d->shapes->len, ==, LD_MAX_OBJECTS);
  char *before = doc_serialize(d, NULL);
  GError *error = NULL;
  JsonNode *command = json_parse("[{\"op\":\"create\",\"shape\":{\"id\":\"one-"
                                 "too-many\",\"type\":\"rectangle\"}}]",
                                 NULL);
  g_assert_false(
      doc_apply(d, json_node_get_array(command), "boundary", &error));
  g_assert_nonnull(error);
  g_assert_nonnull(strstr(error->message, "limit"));
  g_clear_error(&error);
  json_node_free(command);
  char *after = doc_serialize(d, NULL);
  g_assert_cmpstr(before, ==, after);
  g_free(after);
  g_free(before);
  /* Deliberately bypass creation only to manufacture an invalid input file. */
  g_ptr_array_add(d->shapes, shape_new("rectangle", 0, 0, 10, 10));
  g_assert_true(doc_save(d, NULL));
  doc_free(d);
  d = fixture();
  before = doc_serialize(d, NULL);
  g_assert_false(doc_load(d, path, &error));
  g_assert_nonnull(error);
  g_clear_error(&error);
  after = doc_serialize(d, NULL);
  g_assert_cmpstr(before, ==, after);
  g_free(before);
  g_free(after);
  doc_free(d);
  const char *suffixes[] = {"", ".lock", ".bak"};
  for (guint i = 0; i < G_N_ELEMENTS(suffixes); i++) {
    char *file = g_strconcat(path, suffixes[i], NULL);
    g_unlink(file);
    g_free(file);
  }
  g_free(path);
}

static JsonNode *html_objects(void) {
  return json_parse(
      "[{\"id\":\"html-a\",\"_html_element\":\"#a\",\"type\":\"rectangle\","
      "\"x\":500,\"y\":100,\"w\":200,\"h\":60,\"label\":\"Continue\"},{\"id\":"
      "\"html-b\",\"_html_element\":\"#b\",\"type\":\"text\",\"x\":500,\"y\":"
      "180,\"w\":200,\"h\":40,\"label\":\"Saved source\"}]",
      NULL);
}
static HtmlPage *html_test_page(const char *source, JsonNode *objects) {
  HtmlPage *page = html_page_new("page", source, json_node_get_array(objects),
                                 500, 100, 360, 300, 96, NULL);
  g_assert_nonnull(page);
  return page;
}
static void html_model_lifecycle(void) {
  Doc *d = fixture();
  JsonNode *n = html_objects();
  HtmlPage *p = html_test_page("<html><body>First</body></html>", n);
  guint64 rev = d->rev;
  guint history = d->undo.length;
  g_assert_true(doc_apply_html(d, "page", p, json_node_get_array(n), "agent",
                               TRUE, NULL));
  g_assert_null(d->html_pages);
  g_assert_cmpuint(d->rev, ==, rev);
  g_assert_cmpuint(d->undo.length, ==, history);
  g_assert_true(doc_apply_html(d, "page", p, json_node_get_array(n), "agent",
                               FALSE, NULL));
  g_assert_cmpint(d->format, ==, 3);
  g_assert_cmpuint(d->shapes->len, ==, 5);
  g_assert_true(g_hash_table_lookup(d->html_pages, "page") == p);
  rev = d->rev;
  g_assert_true(doc_apply_html(d, "page", p, json_node_get_array(n), "agent",
                               FALSE, NULL));
  g_assert_cmpuint(d->rev, ==, rev);
  char *before = doc_serialize(d, NULL);
  JsonNode *cmd =
      json_parse("[{\"op\":\"move\",\"id\":\"html-a\",\"dx\":10}]", NULL);
  g_assert_true(doc_validate(d, json_node_get_array(cmd), "agent", NULL));
  char *after = doc_serialize(d, NULL);
  g_assert_cmpstr(before, ==, after);
  g_free(before);
  g_free(after);
  g_assert_true(doc_apply(d, json_node_get_array(cmd), "human", NULL));
  json_node_free(cmd);
  g_assert_true(
      ((HtmlPage *)g_hash_table_lookup(d->html_pages, "page"))->paused);
  g_assert_false(p->paused); /* immutable history/source snapshot */
  g_assert_true(doc_undo(d, FALSE, NULL));
  g_assert_false(
      ((HtmlPage *)g_hash_table_lookup(d->html_pages, "page"))->paused);
  g_assert_cmpfloat(doc_find(d, "html-a")->x, ==, 500);
  g_assert_true(doc_undo(d, TRUE, NULL));
  g_assert_true(
      ((HtmlPage *)g_hash_table_lookup(d->html_pages, "page"))->paused);
  g_assert_true(doc_apply_html(d, "page", NULL, NULL, "human", FALSE, NULL));
  g_assert_null(d->html_pages);
  g_assert_cmpint(d->format, ==, 2);
  g_assert_nonnull(doc_find(d, "html-a"));
  g_assert_true(doc_undo(d, FALSE, NULL));
  g_assert_true(
      ((HtmlPage *)g_hash_table_lookup(d->html_pages, "page"))->paused);
  g_assert_cmpint(d->format, ==, 3);
  html_page_unref(p);
  json_node_free(n);
  doc_free(d);
}
static void html_model_updates(void) {
  Doc *d = fixture();
  JsonNode *n = html_objects();
  HtmlPage *p = html_test_page("first", n);
  g_assert_true(doc_apply_html(d, "page", p, json_node_get_array(n), "agent",
                               FALSE, NULL));
  apply(d, "[{\"op\":\"create\",\"shape\":{\"id\":\"external-edge\",\"type\":"
           "\"arrow\",\"from\":\"html-a\",\"to\":\"box\"}}]");
  g_assert_false(
      ((HtmlPage *)g_hash_table_lookup(d->html_pages, "page"))->paused);
  JsonObject *a = json_array_get_object_element(json_node_get_array(n), 0);
  json_object_set_string_member(a, "type", "rounded");
  HtmlPage *next = html_test_page("second", n);
  g_assert_true(doc_apply_html(d, "page", next, json_node_get_array(n), "agent",
                               FALSE, NULL));
  g_assert_true(next->members == p->members);
  g_assert_cmpstr(doc_find(d, "external-edge")->from, ==, "html-a");
  g_assert_cmpstr(doc_find(d, "html-a")->type, ==, "rounded");
  guint64 revision = doc_find(d, "html-a")->rev;
  HtmlPage *comment = html_test_page("second<!-- source-only change -->", n);
  g_assert_true(doc_apply_html(d, "page", comment, json_node_get_array(n),
                               "agent", FALSE, NULL));
  g_assert_cmpuint(doc_find(d, "html-a")->rev, ==, revision);
  g_assert_true(doc_undo(d, FALSE, NULL));
  g_assert_cmpstr(html_page_source(g_hash_table_lookup(d->html_pages, "page")),
                  ==, "second");
  g_assert_true(doc_undo(d, FALSE, NULL));
  g_assert_cmpstr(doc_find(d, "html-a")->type, ==, "rectangle");
  g_assert_cmpstr(doc_find(d, "external-edge")->from, ==, "html-a");
  char *before = doc_serialize(d, NULL);
  json_object_set_string_member(a, "id", "box");
  HtmlPage *bad = html_test_page("bad", n);
  GError *error = NULL;
  g_assert_false(doc_apply_html(d, "page", bad, json_node_get_array(n), "agent",
                                FALSE, &error));
  g_assert_nonnull(error);
  g_clear_error(&error);
  char *after = doc_serialize(d, NULL);
  g_assert_cmpstr(before, ==, after);
  g_free(before);
  g_free(after);
  html_page_unref(bad);
  html_page_unref(comment);
  html_page_unref(next);
  html_page_unref(p);
  json_node_free(n);
  doc_free(d);
}
static void html_storage(void) {
  Doc *d = fixture();
  JsonNode *n = html_objects();
  HtmlPage *p =
      html_test_page("<html><body>Unicode ☃ \\\" text</body></html>", n);
  g_assert_true(doc_apply_html(d, "page", p, json_node_get_array(n), "agent",
                               FALSE, NULL));
  DocSnapshot *snapshot = doc_snapshot(d, NULL);
  g_assert_nonnull(snapshot);
  g_assert_true(doc_apply_html(d, "page", NULL, NULL, "human", FALSE, NULL));
  char *path = NULL;
  int fd = g_file_open_tmp("ss-html-storage-XXXXXX", &path, NULL);
  close(fd);
  g_assert_true(doc_write_segments(path, snapshot, NULL));
  doc_snapshot_free(snapshot);
  Doc *loaded = doc_new("loaded");
  g_assert_true(doc_load(loaded, path, NULL));
  HtmlPage *restored = g_hash_table_lookup(loaded->html_pages, "page");
  g_assert_nonnull(restored);
  g_assert_cmpstr(html_page_source(restored), ==, html_page_source(p));
  g_assert_false(restored->paused);
  g_assert_cmpuint(g_hash_table_size(restored->members), ==, 2);
  char *copy = g_strconcat(path, "-copy", NULL);
  g_assert_true(doc_save_as(loaded, copy, NULL));
  Doc *other = doc_new("other");
  g_assert_true(doc_load(other, path, NULL));
  g_assert_nonnull(other->html_pages);
  doc_free(other);
  char *before = doc_serialize(d, NULL);
  gchar *file = NULL;
  g_file_get_contents(path, &file, NULL, NULL);
  JsonNode *invalid = json_parse(file, NULL);
  g_free(file);
  JsonObject *root = json_node_get_object(invalid);
  json_object_set_int_member(root, "version", 2);
  char *bad = json_string(invalid, FALSE);
  g_file_set_contents(path, bad, -1, NULL);
  g_free(bad);
  json_node_free(invalid);
  GError *error = NULL;
  g_assert_false(doc_load(d, path, &error));
  g_assert_nonnull(error);
  g_clear_error(&error);
  char *after = doc_serialize(d, NULL);
  g_assert_cmpstr(before, ==, after);
  g_free(before);
  g_free(after);
  doc_free(loaded);
  doc_free(d);
  html_page_unref(p);
  json_node_free(n);
  const char *suffixes[] = {"", ".lock", ".bak"};
  for (guint i = 0; i < G_N_ELEMENTS(suffixes); i++) {
    char *f = g_strconcat(path, suffixes[i], NULL);
    g_unlink(f);
    g_free(f);
    f = g_strconcat(copy, suffixes[i], NULL);
    g_unlink(f);
    g_free(f);
  }
  g_free(path);
  g_free(copy);
}
static void visual_model(void) {
  Doc *d = fixture();
  apply(d, "[{\"op\":\"update\",\"id\":\"box\",\"changes\":{\"corner_radius\":"
           "35,\"stroke_opacity\":0,\"fill_gradient\":{\"angle\":90,\"stops\":["
           "{\"offset\":0,\"color\":\"#ff000080\"},{\"offset\":1,\"color\":\"#"
           "0000ff\"}]}}}]");
  g_assert_cmpint(d->format, ==, 4);
  g_assert_true(visual_has_gradient(doc_find(d, "box")->visual));
  GBytes *snapshot = shape_encoded(doc_find(d, "box"));
  g_bytes_ref(snapshot);
  apply(d, "[{\"op\":\"update\",\"id\":\"box\",\"changes\":{\"fill\":\"#"
           "00ff00\"}}]");
  g_assert_false(visual_has_gradient(doc_find(d, "box")->visual));
  g_assert_true(doc_undo(d, FALSE, NULL));
  g_assert_true(visual_has_gradient(doc_find(d, "box")->visual));
  g_bytes_unref(snapshot);
  char *path = NULL;
  int fd = g_file_open_tmp("ss-visual-XXXXXX", &path, NULL);
  close(fd);
  g_unlink(path);
  g_assert_true(doc_save_as(d, path, NULL));
  Visual *expected = visual_ref(doc_find(d, "box")->visual);
  doc_free(d);
  Doc *loaded = doc_new("Visual");
  g_assert_true(doc_load(loaded, path, NULL));
  g_assert_true(visual_equal(doc_find(loaded, "box")->visual, expected));
  visual_unref(expected);
  char *saved = doc_serialize(loaded, NULL);
  JsonNode *n = json_parse(saved, NULL);
  g_free(saved);
  json_object_set_int_member(json_node_get_object(n), "version", 3);
  char *old = json_string(n, FALSE);
  json_node_free(n);
  g_file_set_contents(path, old, -1, NULL);
  g_free(old);
  GError *e = NULL;
  g_assert_false(doc_load(loaded, path, &e));
  g_assert_nonnull(e);
  g_clear_error(&e);
  g_assert_true(visual_has_gradient(doc_find(loaded, "box")->visual));
  doc_free(loaded);
  const char *suffixes[] = {"", ".lock", ".bak"};
  for (int i = 0; i < 3; i++) {
    char *p = g_strconcat(path, suffixes[i], NULL);
    g_unlink(p);
    g_free(p);
  }
  g_free(path);
}

typedef struct {
  double width, height;
  guint paths, gradients, texts, images, patterns, markers;
} ClipboardSvgFacts;
static void clipboard_svg_element(GMarkupParseContext *context, const char *name,
                                  const char **keys, const char **values,
                                  gpointer data, GError **error) {
  ClipboardSvgFacts *facts=data;
  if (!strcmp(name,"svg")) {
    for(guint i=0;keys[i];i++) if(!strcmp(keys[i],"width") || !strcmp(keys[i],"height")) {
      char *end;double value=g_ascii_strtod(values[i],&end);
      g_assert_cmpstr(end,==,"px");
      if(!strcmp(keys[i],"width"))facts->width=value;else facts->height=value;
    }
  }
  if(!strcmp(name,"path"))facts->paths++;
  if (!strcmp(name, "linearGradient"))
    facts->gradients++;
  if (!strcmp(name, "text"))
    facts->texts++;
  if (!strcmp(name, "image"))
    facts->images++;
  if (!strcmp(name, "pattern"))
    facts->patterns++;
  if (!strcmp(name, "marker"))
    facts->markers++;
}
static ClipboardSvgFacts clipboard_svg_facts(GBytes *bytes) {
  ClipboardSvgFacts facts = {0};
  GMarkupParser parser = {.start_element = clipboard_svg_element};
  GMarkupParseContext *context =
      g_markup_parse_context_new(&parser, 0, &facts, NULL);
  gsize length;
  const char *svg = g_bytes_get_data(bytes, &length);
  GError *error = NULL;
  g_assert_cmpuint(length, <=, LD_MAX_CLIPBOARD);
  g_assert_true(g_markup_parse_context_parse(context, svg, length, &error));
  g_assert_no_error(error);
  g_assert_true(g_markup_parse_context_end_parse(context, &error));
  g_assert_no_error(error);
  g_markup_parse_context_free(context);
  g_assert_cmpuint(facts.paths, >, 0);
  g_assert_cmpuint(facts.texts, ==, 0);
  g_assert_cmpuint(facts.images + facts.patterns + facts.markers, ==, 0);
  return facts;
}
static void clipboard_svg_artwork(void) {
  Doc *d = fixture();
  apply(d, "[{\"op\":\"update\",\"id\":\"box\",\"changes\":{\"corner_radius\":"
           "22,\"fill_opacity\":0.6,\"text_color\":\"#ffffff\",\"label\":"
           "\"Héllo\\nWorld\",\"fill_gradient\":{\"angle\":110,\"stops\":[{"
           "\"offset\":0,\"color\":\"#2563eb\"},{\"offset\":1,\"color\":\"#"
           "7c3aed80\"}]}}}]");
  char *before = doc_serialize(d, NULL);
  GError *error = NULL;
  GBytes *bytes = export_svg_clipboard(d, &error);
  g_assert_no_error(error);
  g_assert_nonnull(bytes);
  ClipboardSvgFacts facts = clipboard_svg_facts(bytes);
  g_assert_cmpuint(facts.gradients, >, 0);
  g_assert_cmpfloat(facts.width, >, 400);
  g_assert_cmpfloat(facts.height, >, 100);
  const char *path = g_getenv("SIDESKETCH_SVG_COPY_TEST_ARTIFACT");
  if (path) {
    gsize len;
    const char *svg = g_bytes_get_data(bytes, &len);
    g_assert_true(g_file_set_contents(path, svg, len, NULL));
  }
  char *after = doc_serialize(d, NULL);
  g_assert_cmpstr(before, ==, after);
  g_free(before);
  g_free(after);
  g_bytes_unref(bytes);
  doc_free(d);
}
static void clipboard_svg_ink_bounds(void) {
  Doc *d = doc_new("Arrow ink");
  Shape *arrow = shape_new("arrow", -250, -100, 100, 0);
  arrow->width = 32;
  g_ptr_array_add(d->shapes, arrow);
  GError *error = NULL;
  GBytes *bytes = export_svg_clipboard(d, &error);
  g_assert_no_error(error);
  ClipboardSvgFacts facts = clipboard_svg_facts(bytes);
  /* Stroke caps extend 16 units; arrow wings extend farther vertically. */
  g_assert_cmpfloat(facts.width, >=, 136);
  g_assert_cmpfloat(facts.height, >=, 72);
  g_assert_cmpfloat(facts.width, <, 140);
  g_assert_cmpfloat(facts.height, <, 80);
  g_bytes_unref(bytes);
  doc_free(d);
  d = doc_new("Empty");
  g_assert_null(export_svg_clipboard(d, &error));
  g_assert_nonnull(error);
  g_clear_error(&error);
  doc_free(d);
}
static void clipboard_svg_limit(void) {
  Doc *d = doc_new("Clipboard bound");
  GArray *points = g_array_new(FALSE, FALSE, sizeof(Point));
  for (guint i = 0; i < 1000; i++) {
    Point p = {(i * 187 % 997) * .713, (i * 431 % 991) * .719};
    g_array_append_val(points, p);
  }
  for (guint i = 0; i < 400; i++) {
    Shape *s = shape_new("pen", 0, 0, 720, 720);
    g_array_unref(s->points);
    s->points = g_array_ref(points);
    g_ptr_array_add(d->shapes, s);
  }
  g_array_unref(points);
  GError *error = NULL;
  g_assert_null(export_svg_clipboard(d, &error));
  g_assert_nonnull(error);
  g_assert_nonnull(strstr(error->message, "4 MiB"));
  g_clear_error(&error);
  doc_free(d);
}

static Doc *frame_fixture(void) {
  Doc *d = doc_new("Frames");
  apply(d, "[{\"op\":\"create\",\"shape\":{\"id\":\"login\",\"type\":\"frame\",\"x\":0,\"y\":0,\"w\":100,\"h\":200,\"fill\":\"#ffffff\",\"fill_opacity\":1,\"prototype_start\":true}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"register\",\"type\":\"frame\",\"x\":300,\"y\":0,\"w\":100,\"h\":200}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"button\",\"type\":\"rectangle\",\"screen\":\"login\",\"x\":80,\"y\":20,\"w\":60,\"h\":40,\"fill\":\"#ff0000\",\"fill_opacity\":1,\"interaction\":{\"action\":\"navigate\",\"target\":\"register\"}}}]");
  return d;
}
static void frame_transactions(void) {
  Doc *d = frame_fixture();
  g_assert_cmpint(d->format, ==, 5);
  g_assert_cmpstr(((Shape *)d->shapes->pdata[1])->id, ==, "button");
  apply(d, "[{\"op\":\"move\",\"id\":\"login\",\"dx\":10,\"dy\":5}]");
  g_assert_cmpfloat(doc_find(d,"button")->x, ==, 90);
  apply(d, "[{\"op\":\"move\",\"id\":\"login\",\"dx\":10},{\"op\":\"move\",\"id\":\"button\",\"dx\":10}]");
  g_assert_cmpfloat(doc_find(d,"button")->x, ==, 100);
  apply(d, "[{\"op\":\"update\",\"id\":\"login\",\"changes\":{\"x\":0,\"w\":200}}]");
  g_assert_cmpfloat(doc_find(d,"button")->x, ==, 100);
  apply(d, "[{\"op\":\"delete\",\"id\":\"register\"}]");
  g_assert_cmpstr(doc_find(d,"button")->action, ==, "");
  g_assert_true(doc_undo(d,FALSE,NULL));
  g_assert_cmpstr(doc_find(d,"button")->target, ==, "register");
  apply(d, "[{\"op\":\"delete\",\"id\":\"login\"},{\"op\":\"delete\",\"id\":\"button\"}]");
  g_assert_null(doc_find(d,"button"));
  g_assert_true(doc_undo(d,FALSE,NULL));
  g_assert_nonnull(doc_find(d,"button"));
  g_assert_cmpstr(doc_find(d,"button")->screen, ==, "login");
  apply(d, "[{\"op\":\"unframe\",\"id\":\"login\"}]");
  g_assert_nonnull(doc_find(d,"button"));
  g_assert_cmpstr(doc_find(d,"button")->screen, ==, "");
  g_assert_true(doc_undo(d,FALSE,NULL));
  char *before = doc_serialize(d, NULL);
  const char *bad[] = {
    "[{\"op\":\"update\",\"id\":\"login\",\"changes\":{\"screen\":\"register\"}}]",
    "[{\"op\":\"update\",\"id\":\"button\",\"changes\":{\"screen\":\"missing\"}}]",
    "[{\"op\":\"update\",\"id\":\"register\",\"changes\":{\"prototype_start\":true}}]",
    "[{\"op\":\"update\",\"id\":\"button\",\"changes\":{\"interaction\":{\"action\":\"navigate\",\"target\":\"button\"}}}]"
  };
  for (guint i=0;i<G_N_ELEMENTS(bad);i++) {
    JsonNode *n=json_parse(bad[i],NULL); GError *e=NULL;
    g_assert_false(doc_apply(d,json_node_get_array(n),"test",&e));
    g_assert_nonnull(e); g_clear_error(&e); json_node_free(n);
    char *after=doc_serialize(d,NULL); g_assert_cmpstr(before,==,after); g_free(after);
  }
  g_free(before); doc_free(d);
}
static void frame_storage(void) {
  Doc *d=frame_fixture();
  char *dir=g_dir_make_tmp("ss-frames-XXXXXX",NULL), *path=g_build_filename(dir,"frames.ldv.json",NULL);
  g_assert_true(doc_lock(d,path,NULL)); g_assert_true(doc_save(d,NULL));
  apply(d,"[{\"op\":\"move\",\"id\":\"login\",\"dx\":10}]");
  g_assert_true(doc_save(d,NULL)); doc_free(d);
  Doc *loaded=doc_new("Loaded"); g_assert_true(doc_load(loaded,path,NULL));
  g_assert_cmpint(loaded->format,==,5);
  g_assert_cmpstr(doc_find(loaded,"button")->target,==,"register");
  g_assert_cmpuint(loaded->frame_count,==,2); doc_free(loaded);
  char *backup=g_strconcat(path,".bak",NULL), *lock=g_strconcat(path,".lock",NULL), *backlock=g_strconcat(backup,".lock",NULL);
  loaded=doc_new("Backup"); g_assert_true(doc_load(loaded,backup,NULL));
  g_assert_cmpfloat(doc_find(loaded,"login")->x,==,0); doc_free(loaded);
  g_assert_true(g_file_set_contents(path,"broken",-1,NULL));
  gboolean saved=FALSE; loaded=doc_recover(path,&saved,NULL);
  g_assert_nonnull(loaded); g_assert_true(saved);
  g_assert_cmpstr(doc_find(loaded,"button")->screen,==,"login"); doc_free(loaded);
  g_unlink(path);g_unlink(backup);g_unlink(lock);g_unlink(backlock);g_rmdir(dir);
  g_free(path);g_free(backup);g_free(lock);g_free(backlock);g_free(dir);
}
static void frame_clipping(void) {
  Doc *d=frame_fixture();
  cairo_surface_t *image=cairo_image_surface_create(CAIRO_FORMAT_ARGB32,200,220);
  cairo_t *cr=cairo_create(image); SceneCache *cache=scene_cache_new();
  cairo_set_source_rgb(cr,0,0,0);cairo_paint(cr);
  scene_cache_draw(cache,cr,d,NULL); cairo_surface_flush(image);
  guint32 *pixels=(guint32 *)cairo_image_surface_get_data(image);
  int stride=cairo_image_surface_get_stride(image)/4;
  g_assert_cmphex(pixels[40*stride+90],==,0xffff0000);
  g_assert_cmphex(pixels[40*stride+120],==,0xff000000);
  g_assert_false(shape_hit(d,doc_find(d,"button"),120,40,1));
  apply(d,"[{\"op\":\"resize\",\"id\":\"login\",\"changes\":{\"w\":160}}]");
  cairo_set_source_rgb(cr,0,0,0);cairo_paint(cr);
  scene_cache_draw(cache,cr,d,NULL);cairo_surface_flush(image);
  g_assert_cmphex(pixels[40*stride+120],==,0xffff0000);
  g_assert_true(doc_undo(d,FALSE,NULL));
  cairo_set_source_rgb(cr,0,0,0);cairo_paint(cr);
  scene_cache_draw(cache,cr,d,NULL);cairo_surface_flush(image);
  g_assert_cmphex(pixels[40*stride+120],==,0xff000000);
  scene_cache_free(cache);cairo_destroy(cr);cairo_surface_destroy(image);doc_free(d);
}

static void frame_export_contents(void) {
  Doc *d = frame_fixture();
  apply(d, "[{\"op\":\"update\",\"id\":\"register\",\"changes\":{\"x\":0,"
           "\"fill\":\"#0000ff\",\"fill_opacity\":1}}]");
  Doc view = doc_export_view(d, "login", NULL);
  g_assert_cmpuint(view.shapes->len, ==, 2);
  cairo_surface_t *image =
      cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 200, 220);
  cairo_t *cr = cairo_create(image);
  cairo_set_source_rgb(cr, 0, 0, 0);
  cairo_paint(cr);
  draw_document(cr, &view);
  cairo_surface_flush(image);
  guint32 *pixels = (guint32 *)cairo_image_surface_get_data(image);
  int stride = cairo_image_surface_get_stride(image) / 4;
  g_assert_cmphex(pixels[40 * stride + 90], ==, 0xffff0000);
  g_assert_cmphex(pixels[40 * stride + 120], ==, 0xff000000);
  g_ptr_array_unref(view.shapes);
  view = doc_export_view(d, "button", NULL);
  g_assert_cmpuint(view.shapes->len, ==, 1);
  g_assert_false(shape_hit(&view, view.shapes->pdata[0], 120, 40, 1));
  g_ptr_array_unref(view.shapes);
  GHashTable *selection = g_hash_table_new(g_str_hash, g_str_equal);
  g_hash_table_add(selection, "login");
  view = doc_export_view(d, NULL, selection);
  g_assert_cmpuint(view.shapes->len, ==, 2);
  g_ptr_array_unref(view.shapes);
  g_hash_table_unref(selection);
  cairo_destroy(cr);
  cairo_surface_destroy(image);
  doc_free(d);
}
static void frame_html_metadata(void) {
  Doc *d=frame_fixture();
  JsonNode *objects=json_parse("[{\"id\":\"compiled\",\"type\":\"rectangle\",\"x\":10,\"y\":80,\"w\":70,\"h\":30,\"_html_element\":\"button\"}]",NULL);
  HtmlPage *page=html_page_new("page","<button>Next</button>",json_node_get_array(objects),0,0,100,200,96,NULL);
  g_assert_nonnull(page);
  g_assert_true(doc_apply_html(d,"page",page,json_node_get_array(objects),"test",FALSE,NULL));
  html_page_unref(page);json_node_free(objects);
  apply(d,"[{\"op\":\"update\",\"id\":\"compiled\",\"changes\":{\"screen\":\"login\",\"interaction\":{\"action\":\"navigate\",\"target\":\"register\"}}}]");
  g_assert_false(((HtmlPage *)g_hash_table_lookup(d->html_pages,"page"))->paused);
  objects=json_parse("[{\"id\":\"compiled\",\"type\":\"rectangle\",\"x\":10,\"y\":80,\"w\":70,\"h\":30,\"label\":\"Updated\",\"_html_element\":\"button\"},{\"id\":\"new-member\",\"type\":\"text\",\"x\":10,\"y\":120,\"w\":70,\"h\":30,\"_html_element\":\"label\"}]",NULL);
  page=html_page_new("page","<button>Updated</button><p>New</p>",json_node_get_array(objects),0,0,100,200,96,NULL);
  g_assert_true(doc_apply_html(d,"page",page,json_node_get_array(objects),"test",FALSE,NULL));
  html_page_unref(page);json_node_free(objects);
  g_assert_cmpstr(doc_find(d,"compiled")->screen,==,"login");
  g_assert_cmpstr(doc_find(d,"compiled")->target,==,"register");
  g_assert_cmpstr(doc_find(d,"new-member")->screen,==,"login");
  apply(d,"[{\"op\":\"move\",\"id\":\"login\",\"dx\":5}]");
  g_assert_true(((HtmlPage *)g_hash_table_lookup(d->html_pages,"page"))->paused);
  doc_free(d);
}
static void theme_light_canvas_and_auto_contrast(void) {
  Doc *d = doc_new("Theme Contrast");
  apply(d, "[{\"op\":\"create\",\"shape\":{\"id\":\"auto-txt\",\"type\":"
           "\"text\",\"x\":40,\"y\":40,\"w\":160,\"h\":60,\"fill\":"
           "\"none\",\"stroke\":\"#83baff\",\"text_color\":\"auto\",\"font_size"
           "\":28,\"bold\":true,\"label\":\"MMMM\"}}]");
  guint64 rev_before = d->rev;
  gboolean dirty_before = d->dirty;

  char *tmp = g_dir_make_tmp("sidesketch-cp4-XXXXXX", NULL);
  g_assert_nonnull(tmp);
  char *exp_dark_before = g_build_filename(tmp, "before.png", NULL);
  char *exp_dark_after = g_build_filename(tmp, "after.png", NULL);
  ExportOptions opts = {.theme = "dark", .scale = 1, .background = "canvas"};
  g_assert_true(
      export_image_options(d, exp_dark_before, &opts, NULL));

  SceneCache *cache = scene_cache_new();
  scene_cache_set_interactive(cache, TRUE);

  cairo_surface_t *dark_img =
      cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 320, 200);
  cairo_t *cr = cairo_create(dark_img);
  settled_paint(cache, cr, d, NULL, 1, 0, 0, 320, 200, FALSE, FALSE);
  cairo_destroy(cr);
  cairo_surface_flush(dark_img);
  g_assert_cmphex(pixel(dark_img, 10, 10), ==, 0x1b1d1e);

  scene_cache_set_light(cache, TRUE);
  g_assert_cmpuint(d->rev, ==, rev_before);
  g_assert_true(d->dirty == dirty_before);

  cairo_surface_t *light_img =
      cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 320, 200);
  cr = cairo_create(light_img);
  settled_paint(cache, cr, d, NULL, 1, 0, 0, 320, 200, FALSE, FALSE);
  cairo_destroy(cr);
  cairo_surface_flush(light_img);
  g_assert_cmphex(pixel(light_img, 10, 10), ==, 0xe9eae6);

  /* Verify auto-contrast text flips bright on dark canvas vs dark on light. */
  int dark_text_luma = -1, light_text_luma = 999;
  for (int y = 45; y < 95; y++)
    for (int x = 50; x < 190; x++) {
      guint32 dp = pixel(dark_img, x, y);
      if (dp != 0x1b1d1e) {
        int l = ((dp >> 16) & 255) + ((dp >> 8) & 255) + (dp & 255);
        dark_text_luma = MAX(dark_text_luma, l);
      }
      guint32 lp = pixel(light_img, x, y);
      if (lp != 0xe9eae6) {
        int l = ((lp >> 16) & 255) + ((lp >> 8) & 255) + (lp & 255);
        light_text_luma = MIN(light_text_luma, l);
      }
    }
  g_assert_cmpint(dark_text_luma, >, 550);
  g_assert_cmpint(light_text_luma, <, 200);

  /* Switching to Light canvas + drag cache invalidation leaves exports untouched. */
  g_assert_true(scene_cache_drag(cache, cr = cairo_create(light_img), d,
                                 d->shapes, 1, 12, 8));
  cairo_destroy(cr);
  g_assert_cmpuint(scene_cache_drag_bytes(cache), >, 0);
  scene_cache_set_light(cache, FALSE);
  g_assert_cmpuint(scene_cache_drag_bytes(cache), ==, 0);

  g_assert_true(export_image_options(d, exp_dark_after, &opts, NULL));
  gchar *b1 = NULL, *b2 = NULL;
  gsize l1 = 0, l2 = 0;
  g_assert_true(g_file_get_contents(exp_dark_before, &b1, &l1, NULL));
  g_assert_true(g_file_get_contents(exp_dark_after, &b2, &l2, NULL));
  g_assert_cmpuint(l1, ==, l2);
  g_assert_cmpmem(b1, l1, b2, l2);
  g_free(b1);
  g_free(b2);
  g_unlink(exp_dark_before);
  g_unlink(exp_dark_after);
  g_rmdir(tmp);
  g_free(exp_dark_before);
  g_free(exp_dark_after);
  g_free(tmp);

  cairo_surface_destroy(dark_img);
  cairo_surface_destroy(light_img);
  scene_cache_free(cache);
  doc_free(d);
}
static Doc *card_stack_fixture(void) {
  Doc *d = doc_new("Doux Paradis Card");
  apply(d,
        "[{\"op\":\"create\",\"shape\":{\"id\":\"menu\",\"type\":\"frame\","
        "\"label\":\"Menu\",\"x\":0,\"y\":0,\"w\":390,\"h\":844,"
        "\"fill\":\"#faf7f2\",\"fill_opacity\":1,\"prototype_start\":true}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"card-root\",\"type\":\"rounded\","
        "\"parent\":\"grp-card\",\"screen\":\"menu\",\"x\":24,\"y\":80,"
        "\"w\":220,\"h\":260,\"fill\":\"#ffffff\",\"fill_opacity\":1,"
        "\"stroke\":\"#e5ddd3\",\"width\":1,\"corner_radius\":12}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"card-photo\",\"type\":\"rounded\","
        "\"parent\":\"grp-card\",\"screen\":\"menu\",\"x\":36,\"y\":92,"
        "\"w\":196,\"h\":110,\"fill\":\"#f2e6d8\",\"fill_opacity\":1,"
        "\"stroke\":\"#d9c7b2\",\"width\":1,\"corner_radius\":8,\"label\":\"Photo\"}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"card-title\",\"type\":\"text\","
        "\"parent\":\"grp-card\",\"screen\":\"menu\",\"x\":36,\"y\":210,"
        "\"w\":196,\"h\":28,\"fill\":\"none\",\"stroke\":\"#2b2118\","
        "\"text_color\":\"#2b2118\",\"font_size\":15,\"bold\":true,"
        "\"align\":\"left\",\"fit\":\"wrap\",\"label\":\"Croissant Mini\"}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"card-price\",\"type\":\"text\","
        "\"parent\":\"grp-card\",\"screen\":\"menu\",\"x\":36,\"y\":246,"
        "\"w\":196,\"h\":24,\"fill\":\"none\",\"stroke\":\"#8a5a2b\","
        "\"text_color\":\"#8a5a2b\",\"font_size\":13,\"align\":\"left\","
        "\"label\":\"Rp 18.000\"}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"card-qty\",\"type\":\"rounded\","
        "\"parent\":\"grp-card\",\"screen\":\"menu\",\"x\":36,\"y\":278,"
        "\"w\":196,\"h\":36,\"fill\":\"#f5efe6\",\"fill_opacity\":1,"
        "\"stroke\":\"#d9c7b2\",\"width\":1,\"corner_radius\":8,\"label\":\"-  1  +\"}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"card-badge\",\"type\":\"rounded\","
        "\"parent\":\"grp-card\",\"screen\":\"menu\",\"x\":176,\"y\":100,"
        "\"w\":48,\"h\":22,\"fill\":\"#c86d3b\",\"fill_opacity\":1,"
        "\"stroke\":\"#c86d3b\",\"width\":1,\"corner_radius\":11,"
        "\"text_color\":\"#ffffff\",\"font_size\":11,\"label\":\"Best\"}}]");
  return d;
}

static void layout_card_stack_reflow_and_guards(void) {
  Doc *d = card_stack_fixture();
  g_assert_cmpint(d->format, ==, 5);
  apply(d,
        "[{\"op\":\"layout\",\"action\":\"attach\",\"kind\":\"card_stack\","
        "\"id\":\"card-root\",\"padding\":12,\"gap\":8,\"badge_offset_x\":8,"
        "\"badge_offset_y\":8,\"members\":{\"photo\":\"card-photo\","
        "\"title\":\"card-title\",\"price\":\"card-price\","
        "\"quantity\":\"card-qty\",\"badge\":\"card-badge\"}}]");
  g_assert_cmpint(d->format, ==, 6);
  Shape *root = doc_find(d, "card-root");
  Shape *photo = doc_find(d, "card-photo");
  Shape *title = doc_find(d, "card-title");
  Shape *price = doc_find(d, "card-price");
  Shape *qty = doc_find(d, "card-qty");
  Shape *badge = doc_find(d, "card-badge");
  g_assert_nonnull(root->layout);
  g_assert_cmpint(root->layout->kind, ==, SHAPE_LAYOUT_CARD_STACK);
  g_assert_cmpfloat_with_epsilon(photo->x, 36, 1e-6);
  g_assert_cmpfloat_with_epsilon(photo->y, 92, 1e-6);
  g_assert_cmpfloat_with_epsilon(photo->w, 196, 1e-6);
  g_assert_cmpfloat_with_epsilon(title->y, photo->y + photo->h + 8, 1e-6);
  g_assert_cmpfloat_with_epsilon(price->y, title->y + title->h + 8, 1e-6);
  g_assert_cmpfloat_with_epsilon(qty->y, price->y + price->h + 8, 1e-6);
  g_assert_cmpfloat_with_epsilon(root->h,
                                 (qty->y + qty->h + 12) - root->y, 1e-6);
  g_assert_cmpfloat_with_epsilon(badge->x,
                                 photo->x + photo->w - badge->w - 8, 1e-6);
  g_assert_cmpfloat_with_epsilon(badge->y, photo->y + 8, 1e-6);

  double h_1line = title->h, root_h_1line = root->h;
  /* Two-line wrapped title replacement grows title and pushes price/qty/root. */
  apply(d,
        "[{\"op\":\"update\",\"id\":\"card-title\",\"changes\":{\"label\":"
        "\"Croissant Mini Butter Almond Premium\"}}]");
  root = doc_find(d, "card-root");
  photo = doc_find(d, "card-photo");
  title = doc_find(d, "card-title");
  price = doc_find(d, "card-price");
  qty = doc_find(d, "card-qty");
  badge = doc_find(d, "card-badge");
  g_assert_cmpfloat(title->h, >, h_1line);
  g_assert_cmpfloat_with_epsilon(price->y, title->y + title->h + 8, 1e-6);
  g_assert_cmpfloat_with_epsilon(qty->y, price->y + price->h + 8, 1e-6);
  g_assert_cmpfloat_with_epsilon(root->h,
                                 root_h_1line + (title->h - h_1line), 1e-6);
  g_assert_cmpfloat_with_epsilon(badge->x,
                                 photo->x + photo->w - badge->w - 8, 1e-6);
  g_assert_cmpfloat_with_epsilon(badge->y, photo->y + 8, 1e-6);

  /* Single undo restores both label and reflowed geometry; redo reapplies. */
  g_assert_true(doc_undo(d, FALSE, NULL));
  g_assert_cmpstr(doc_find(d, "card-title")->label, ==, "Croissant Mini");
  g_assert_cmpfloat_with_epsilon(doc_find(d, "card-root")->h, root_h_1line,
                                 1e-6);
  g_assert_true(doc_undo(d, TRUE, NULL));
  g_assert_cmpstr(doc_find(d, "card-title")->label, ==,
                  "Croissant Mini Butter Almond Premium");
  g_assert_cmpfloat(doc_find(d, "card-root")->h, >, root_h_1line);

  /* Resize photo height (+40) reflows title/price/qty/root and keeps badge. */
  double before_root_h = doc_find(d, "card-root")->h;
  apply(d, "[{\"op\":\"resize\",\"id\":\"card-photo\",\"changes\":{\"h\":150}}]");
  root = doc_find(d, "card-root");
  photo = doc_find(d, "card-photo");
  title = doc_find(d, "card-title");
  price = doc_find(d, "card-price");
  qty = doc_find(d, "card-qty");
  badge = doc_find(d, "card-badge");
  g_assert_cmpfloat_with_epsilon(photo->h, 150, 1e-6);
  g_assert_cmpfloat_with_epsilon(root->h, before_root_h + 40, 1e-6);
  g_assert_cmpfloat_with_epsilon(title->y, photo->y + 150 + 8, 1e-6);
  g_assert_cmpfloat_with_epsilon(price->y, title->y + title->h + 8, 1e-6);
  g_assert_cmpfloat_with_epsilon(qty->y, price->y + price->h + 8, 1e-6);
  g_assert_cmpfloat_with_epsilon(badge->x,
                                 photo->x + photo->w - badge->w - 8, 1e-6);
  g_assert_cmpfloat_with_epsilon(badge->y, photo->y + 8, 1e-6);

  /* Root move + screen frame move translate all card parts consistently. */
  apply(d, "[{\"op\":\"move\",\"id\":\"card-root\",\"dx\":10,\"dy\":15}]");
  g_assert_cmpfloat_with_epsilon(doc_find(d, "card-photo")->x, 46, 1e-6);
  g_assert_cmpfloat_with_epsilon(doc_find(d, "card-photo")->y, 107, 1e-6);
  apply(d, "[{\"op\":\"move\",\"id\":\"menu\",\"dx\":20,\"dy\":5}]");
  g_assert_cmpfloat_with_epsilon(doc_find(d, "card-root")->x, 54, 1e-6);
  g_assert_cmpfloat_with_epsilon(doc_find(d, "card-photo")->x, 66, 1e-6);
  g_assert_cmpfloat_with_epsilon(doc_find(d, "card-badge")->y, 120, 1e-6);

  /* Direct edits to stack-owned axes reject atomically with detach guidance. */
  char *snap = doc_serialize(d, NULL);
  const char *bad_axis[] = {
      "[{\"op\":\"resize\",\"id\":\"card-root\",\"changes\":{\"h\":500}}]",
      "[{\"op\":\"move\",\"id\":\"card-price\",\"dx\":0,\"dy\":20}]",
      "[{\"op\":\"update\",\"id\":\"card-title\",\"changes\":{\"w\":120}}]",
      "[{\"op\":\"update\",\"id\":\"card-title\",\"changes\":{\"h\":90}}]",
      "[{\"op\":\"update\",\"id\":\"card-badge\",\"changes\":{\"x\":10}}]",
      "[{\"op\":\"resize\",\"id\":\"card-root\",\"changes\":{\"w\":20}}]",
  };
  for (guint i = 0; i < G_N_ELEMENTS(bad_axis); i++) {
    JsonNode *n = json_parse(bad_axis[i], NULL);
    GError *err = NULL;
    g_assert_false(doc_apply(d, json_node_get_array(n), "test", &err));
    g_assert_nonnull(err);
    if (i < 5)
      g_assert_nonnull(strstr(err->message, "detach"));
    g_clear_error(&err);
    json_node_free(n);
    char *after = doc_serialize(d, NULL);
    g_assert_cmpstr(snap, ==, after);
    g_free(after);
  }
  g_free(snap);

  /* Deleting optional badge keeps 4-part card_stack active; undo restores. */
  apply(d, "[{\"op\":\"delete\",\"id\":\"card-badge\"}]");
  g_assert_nonnull(doc_find(d, "card-root")->layout);
  g_assert_cmpstr(doc_find(d, "card-root")->layout->badge_id, ==, "");
  g_assert_true(doc_undo(d, FALSE, NULL));
  g_assert_cmpstr(doc_find(d, "card-root")->layout->badge_id, ==, "card-badge");

  /* Ungrouping or deleting a required member auto-detaches, keeping geometry. */
  double kept_y = doc_find(d, "card-qty")->y;
  apply(d, "[{\"op\":\"update\",\"id\":\"card-price\",\"changes\":{\"parent\":\"\"}}]");
  g_assert_null(doc_find(d, "card-root")->layout);
  g_assert_cmpfloat_with_epsilon(doc_find(d, "card-qty")->y, kept_y, 1e-6);
  g_assert_true(doc_undo(d, FALSE, NULL));
  g_assert_nonnull(doc_find(d, "card-root")->layout);

  apply(d, "[{\"op\":\"delete\",\"id\":\"card-qty\"}]");
  g_assert_null(doc_find(d, "card-root")->layout);
  g_assert_true(doc_undo(d, FALSE, NULL));
  g_assert_nonnull(doc_find(d, "card-root")->layout);

  /* Unframe preserves card_stack outside screens. */
  apply(d, "[{\"op\":\"unframe\",\"id\":\"menu\"}]");
  g_assert_nonnull(doc_find(d, "card-root")->layout);
  g_assert_cmpstr(doc_find(d, "card-root")->screen, ==, "");
  g_assert_true(doc_undo(d, FALSE, NULL));

  doc_free(d);
}

static void layout_card_stack_persistence_format6(void) {
  Doc *d = card_stack_fixture();
  apply(d,
        "[{\"op\":\"layout\",\"action\":\"attach\",\"kind\":\"card_stack\","
        "\"id\":\"card-root\",\"padding\":12,\"gap\":8,\"badge_offset_x\":8,"
        "\"badge_offset_y\":8,\"members\":{\"photo\":\"card-photo\","
        "\"title\":\"card-title\",\"price\":\"card-price\","
        "\"quantity\":\"card-qty\",\"badge\":\"card-badge\"}}]");
  char *dir = g_dir_make_tmp("ss-cp4-XXXXXX", NULL);
  char *path = g_build_filename(dir, "card.ldv.json", NULL);
  char *copy_path = g_build_filename(dir, "card-copy.ldv.json", NULL);
  g_assert_true(doc_lock(d, path, NULL));
  g_assert_true(doc_save(d, NULL));
  /* Second save exercises format-6 backup rotation. */
  apply(d, "[{\"op\":\"resize\",\"id\":\"card-photo\",\"changes\":{\"h\":132}}]");
  g_assert_true(doc_save(d, NULL));
  /* Save As preserves format-6 layout. */
  g_assert_true(doc_save_as(d, copy_path, NULL));
  doc_free(d);

  Doc *loaded = doc_new("Reload");
  g_assert_true(doc_load(loaded, copy_path, NULL));
  g_assert_cmpint(loaded->format, ==, 6);
  g_assert_nonnull(doc_find(loaded, "card-root")->layout);
  g_assert_cmpfloat_with_epsilon(doc_find(loaded, "card-photo")->h, 132, 1e-6);
  /* Verify reopened card still reflows on edit. */
  double h_before = doc_find(loaded, "card-root")->h;
  apply(loaded, "[{\"op\":\"resize\",\"id\":\"card-photo\",\"changes\":{\"h\":152}}]");
  g_assert_cmpfloat_with_epsilon(doc_find(loaded, "card-root")->h,
                                 h_before + 20, 1e-6);
  doc_free(loaded);

  /* Corrupt main file -> backup recovery restores format-6 card cleanly. */
  g_assert_true(g_file_set_contents(path, "{corrupt", -1, NULL));
  gboolean saved = FALSE;
  Doc *rec = doc_recover(path, &saved, NULL);
  g_assert_nonnull(rec);
  g_assert_true(saved);
  g_assert_cmpint(rec->format, ==, 6);
  g_assert_nonnull(doc_find(rec, "card-root")->layout);
  doc_free(rec);

  /* Downgrading version to 5 with layout metadata must be rejected clearly. */
  gchar *raw = NULL;
  g_assert_true(g_file_get_contents(copy_path, &raw, NULL, NULL));
  JsonNode *jn = json_parse(raw, NULL);
  g_free(raw);
  json_object_set_int_member(json_node_get_object(jn), "version", 5);
  char *bad_v5 = json_string(jn, FALSE);
  json_node_free(jn);
  char *v5_path = g_build_filename(dir, "bad-v5.ldv.json", NULL);
  g_assert_true(g_file_set_contents(v5_path, bad_v5, -1, NULL));
  g_free(bad_v5);
  Doc *reject = doc_new("Reject");
  GError *err = NULL;
  g_assert_false(doc_load(reject, v5_path, &err));
  g_assert_nonnull(err);
  g_clear_error(&err);
  doc_free(reject);

  const char *paths[] = {path, copy_path, v5_path};
  for (int i = 0; i < 3; i++) {
    const char *suf[] = {"", ".bak", ".v6.bak", ".pre-v6.bak", ".lock", ".bak.lock", ".v6.bak.lock"};
    for (int j = 0; j < 7; j++) {
      char *p = g_strconcat(paths[i], suf[j], NULL);
      g_unlink(p);
      g_free(p);
    }
  }
  g_rmdir(dir);
  g_free(path);
  g_free(copy_path);
  g_free(v5_path);
  g_free(dir);
}

static void render_detailed_text_metrics_and_staged_preview(void) {
  Doc *d = card_stack_fixture();
  apply(d,
        "[{\"op\":\"layout\",\"action\":\"attach\",\"kind\":\"card_stack\","
        "\"id\":\"card-root\",\"padding\":12,\"gap\":8,\"badge_offset_x\":8,"
        "\"badge_offset_y\":8,\"members\":{\"photo\":\"card-photo\","
        "\"title\":\"card-title\",\"price\":\"card-price\","
        "\"quantity\":\"card-qty\",\"badge\":\"card-badge\"}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"fb-text\",\"type\":\"text\","
        "\"screen\":\"menu\",\"x\":24,\"y\":400,\"w\":220,\"h\":40,"
        "\"fill\":\"none\",\"stroke\":\"#2b2118\",\"text_color\":\"#2b2118\","
        "\"font\":\"NonExistentFontXYZ\",\"font_size\":14,\"fit\":\"wrap\","
        "\"label\":\"Café 日本語 18.000\"}}]");
  Shape *fb = doc_find(d, "fb-text");
  JsonNode *facts = shape_render_facts_ex(d, fb, TRUE);
  JsonObject *fo = json_node_get_object(facts);
  g_assert_cmpint((int)jnum(fo, "line_count", 0), >=, 1);
  g_assert_cmpstr(jstr(fo, "requested_font", ""), ==, "NonExistentFontXYZ");
  g_assert_true(json_object_has_member(fo, "text_ink"));
  JsonObject *ink = json_object_get_object_member(fo, "text_ink");
  g_assert_nonnull(ink);
  g_assert_cmpfloat(jnum(ink, "w", 0), >, 10);
  g_assert_cmpfloat(jnum(ink, "h", 0), >, 5);
  JsonArray *rf = json_object_get_array_member(fo, "resolved_fonts");
  g_assert_cmpuint(json_array_get_length(rf), >=, 1);
  JsonArray *runs = json_object_get_array_member(fo, "font_runs");
  g_assert_cmpuint(json_array_get_length(runs), >=, 1);
  double ix = 0, iy = 0, iw = 0, ih = 0;
  g_assert_true(shape_text_ink_bounds(d, fb, &ix, &iy, &iw, &ih));
  g_assert_cmpfloat_with_epsilon(ix, jnum(ink, "x", 0), 1e-6);
  g_assert_cmpfloat_with_epsilon(iy, jnum(ink, "y", 0), 1e-6);
  json_node_free(facts);

  /* Staged preview computes card reflow without mutating live doc/history. */
  guint64 rev_before = d->rev;
  guint undo_before = d->undo.length;
  double root_h_before = doc_find(d, "card-root")->h;
  JsonNode *cn = json_parse(
      "[{\"op\":\"update\",\"id\":\"card-title\",\"changes\":{\"label\":"
      "\"Croissant Mini Butter Almond Premium\"}}]",
      NULL);
  Doc *staged = NULL;
  GPtrArray *cids = NULL;
  g_assert_true(doc_stage_preview(d, json_node_get_array(cn), "test", &staged,
                                  &cids, NULL));
  g_assert_nonnull(staged);
  g_assert_nonnull(cids);
  g_assert_cmpuint(d->rev, ==, rev_before);
  g_assert_cmpuint(d->undo.length, ==, undo_before);
  g_assert_cmpfloat_with_epsilon(doc_find(d, "card-root")->h, root_h_before,
                                 1e-6);
  double proposed_root_h = doc_find(staged, "card-root")->h;
  double proposed_price_y = doc_find(staged, "card-price")->y;
  g_assert_cmpfloat(proposed_root_h, >, root_h_before);
  g_ptr_array_unref(cids);
  doc_free(staged);

  /* Commit exact same command and verify committed matches staged exactly. */
  g_assert_true(doc_apply(d, json_node_get_array(cn), "test", NULL));
  json_node_free(cn);
  g_assert_cmpfloat_with_epsilon(doc_find(d, "card-root")->h, proposed_root_h,
                                 1e-6);
  g_assert_cmpfloat_with_epsilon(doc_find(d, "card-price")->y, proposed_price_y,
                                 1e-6);
  doc_free(d);
}

static void layout_shared_header_and_ten_screen_scale(void) {
  Doc *d = doc_new("Shared Headers");
  apply(d,
        "[{\"op\":\"create\",\"shape\":{\"id\":\"scr-1\",\"type\":\"frame\","
        "\"label\":\"Orders\",\"x\":0,\"y\":0,\"w\":600,\"h\":400,"
        "\"fill\":\"#faf7f2\",\"fill_opacity\":1,\"prototype_start\":true}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"scr-2\",\"type\":\"frame\","
        "\"label\":\"New Order\",\"x\":700,\"y\":0,\"w\":600,\"h\":400,"
        "\"fill\":\"#faf7f2\",\"fill_opacity\":1}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"hdr1-root\",\"type\":\"rectangle\","
        "\"parent\":\"hdr1\",\"screen\":\"scr-1\",\"x\":20,\"y\":20,\"w\":560,\"h\":56,"
        "\"fill\":\"#ffffff\",\"fill_opacity\":1}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"hdr1-title\",\"type\":\"text\","
        "\"parent\":\"hdr1\",\"screen\":\"scr-1\",\"role\":\"brand\","
        "\"x\":36,\"y\":34,\"w\":160,\"h\":28,\"fill\":\"none\",\"stroke\":\"#2b2118\","
        "\"label\":\"Doux Paradis\"}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"hdr1-list\",\"type\":\"rounded\","
        "\"parent\":\"hdr1\",\"screen\":\"scr-1\",\"role\":\"nav-list\","
        "\"x\":280,\"y\":30,\"w\":120,\"h\":36,\"fill\":\"#c86d3b\",\"fill_opacity\":1,"
        "\"label\":\"Daftar Pesanan\"}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"hdr1-new\",\"type\":\"rounded\","
        "\"parent\":\"hdr1\",\"screen\":\"scr-1\",\"role\":\"nav-new\","
        "\"x\":412,\"y\":30,\"w\":140,\"h\":36,\"fill\":\"#f5efe6\",\"fill_opacity\":1,"
        "\"label\":\"+ Pesanan Baru\",\"interaction\":{\"action\":\"navigate\",\"target\":\"scr-2\"}}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"hdr2-root\",\"type\":\"rectangle\","
        "\"parent\":\"hdr2\",\"screen\":\"scr-2\",\"x\":720,\"y\":20,\"w\":500,\"h\":56,"
        "\"fill\":\"#ffffff\",\"fill_opacity\":1}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"hdr2-title\",\"type\":\"text\","
        "\"parent\":\"hdr2\",\"screen\":\"scr-2\",\"role\":\"brand\","
        "\"x\":730,\"y\":34,\"w\":120,\"h\":28,\"fill\":\"none\",\"stroke\":\"#2b2118\","
        "\"label\":\"Doux Paradis\"}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"hdr2-list\",\"type\":\"rounded\","
        "\"parent\":\"hdr2\",\"screen\":\"scr-2\",\"role\":\"nav-list\","
        "\"x\":900,\"y\":30,\"w\":100,\"h\":36,\"fill\":\"#f5efe6\",\"fill_opacity\":1,"
        "\"label\":\"Daftar Pesanan\",\"interaction\":{\"action\":\"navigate\",\"target\":\"scr-1\"}}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"hdr2-new\",\"type\":\"rounded\","
        "\"parent\":\"hdr2\",\"screen\":\"scr-2\",\"role\":\"nav-new\","
        "\"x\":1010,\"y\":30,\"w\":100,\"h\":36,\"fill\":\"#c86d3b\",\"fill_opacity\":1,"
        "\"label\":\"+ Pesanan Baru\"}}]");
  apply(d,
        "[{\"op\":\"layout\",\"action\":\"link\",\"kind\":\"shared_instance\","
        "\"id\":\"hdr2-root\",\"template_id\":\"hdr1-root\"}]");
  g_assert_cmpint(d->format, ==, 6);
  g_assert_cmpfloat_with_epsilon(doc_find(d, "hdr2-root")->w, 560, 1e-6);
  g_assert_cmpfloat_with_epsilon(doc_find(d, "hdr2-list")->x, 720 + (280 - 20), 1e-6);
  g_assert_cmpfloat_with_epsilon(doc_find(d, "hdr2-new")->x, 720 + (412 - 20), 1e-6);
  /* Instance values (active colors, screen, Play interaction) remain distinct. */
  g_assert_cmpstr(doc_find(d, "hdr2-list")->fill, ==, "#f5efe6");
  g_assert_cmpstr(doc_find(d, "hdr2-new")->fill, ==, "#c86d3b");
  g_assert_cmpstr(doc_find(d, "hdr2-list")->target, ==, "scr-1");

  /* Edit template width & 24px gap between buttons -> propagates atomically. */
  apply(d,
        "[{\"op\":\"resize\",\"id\":\"hdr1-root\",\"changes\":{\"w\":580}},"
        "{\"op\":\"update\",\"id\":\"hdr1-list\",\"changes\":{\"x\":264,\"w\":132}},"
        "{\"op\":\"update\",\"id\":\"hdr1-new\",\"changes\":{\"x\":420,\"w\":144}}]");
  g_assert_cmpfloat_with_epsilon(doc_find(d, "hdr2-root")->w, 580, 1e-6);
  g_assert_cmpfloat_with_epsilon(doc_find(d, "hdr2-list")->x, 720 + 244, 1e-6);
  g_assert_cmpfloat_with_epsilon(doc_find(d, "hdr2-new")->x, 720 + 400, 1e-6);
  g_assert_cmpfloat_with_epsilon(
      doc_find(d, "hdr2-new")->x -
          (doc_find(d, "hdr2-list")->x + doc_find(d, "hdr2-list")->w),
      24, 1e-6);
  /* Single undo restores both template and instance. */
  g_assert_true(doc_undo(d, FALSE, NULL));
  g_assert_cmpfloat_with_epsilon(doc_find(d, "hdr2-root")->w, 560, 1e-6);
  g_assert_true(doc_undo(d, TRUE, NULL));
  g_assert_cmpfloat_with_epsilon(doc_find(d, "hdr2-root")->w, 580, 1e-6);

  /* Direct geometry edit on inherited part rejects with unlink hint; style edit succeeds. */
  GError *err = NULL;
  JsonNode *bad_geo = json_parse(
      "[{\"op\":\"move\",\"id\":\"hdr2-list\",\"dx\":10}]", NULL);
  g_assert_false(doc_apply(d, json_node_get_array(bad_geo), "test", &err));
  g_assert_nonnull(err);
  g_assert_nonnull(strstr(err->message, "unlink"));
  g_clear_error(&err);
  json_node_free(bad_geo);
  apply(d, "[{\"op\":\"update\",\"id\":\"hdr2-title\",\"changes\":{\"label\":\"Doux Paradis · Baru\"}}]");
  g_assert_cmpstr(doc_find(d, "hdr2-title")->label, ==, "Doux Paradis · Baru");

  /* Invalid links rejected atomically: self-link & chained template. */
  JsonNode *self_link = json_parse(
      "[{\"op\":\"layout\",\"action\":\"link\",\"id\":\"hdr1-root\",\"template_id\":\"hdr1-root\"}]",
      NULL);
  g_assert_false(doc_apply(d, json_node_get_array(self_link), "test", &err));
  g_assert_nonnull(err);
  g_clear_error(&err);
  json_node_free(self_link);

  /* Save As + reload preserves format-6 shared link. */
  char *dir = g_dir_make_tmp("ss-cp6-XXXXXX", NULL);
  char *path = g_build_filename(dir, "headers.ldv.json", NULL);
  char *path2 = g_build_filename(dir, "headers-2.ldv.json", NULL);
  g_assert_true(doc_save_as(d, path, NULL));
  /* Move d's lock to path2 so path can be loaded cleanly by another Doc. */
  g_assert_true(doc_save_as(d, path2, NULL));
  Doc *reloaded = doc_new("Reload");
  GError *load_err = NULL;
  g_assert_true(doc_load(reloaded, path, &load_err));
  g_assert_no_error(load_err);
  g_assert_cmpint(reloaded->format, ==, 6);
  g_assert_nonnull(doc_find(reloaded, "hdr2-root")->layout);
  g_assert_cmpstr(doc_find(reloaded, "hdr2-root")->layout->template_id, ==,
                  "hdr1-root");
  doc_free(reloaded);

  /* Deleting template detaches instances while preserving their geometry. */
  double kept_w = doc_find(d, "hdr2-root")->w;
  apply(d, "[{\"op\":\"delete\",\"id\":\"hdr1-root\"}]");
  g_assert_null(doc_find(d, "hdr2-root")->layout);
  g_assert_cmpfloat_with_epsilon(doc_find(d, "hdr2-root")->w, kept_w, 1e-6);
  g_assert_true(doc_undo(d, FALSE, NULL));
  g_assert_nonnull(doc_find(d, "hdr2-root")->layout);

  /* Ten-screen bounded scale test: 1 template + 9 linked instances. */
  GString *ten = g_string_new("[");
  for (int i = 3; i <= 10; i++) {
    double ox = (i - 1) * 700.0;
    if (i > 3)
      g_string_append_c(ten, ',');
    g_string_append_printf(
        ten,
        "{\"op\":\"create\",\"shape\":{\"id\":\"scr-%d\",\"type\":\"frame\","
        "\"label\":\"Screen %d\",\"x\":%.0f,\"y\":0,\"w\":600,\"h\":400,"
        "\"fill\":\"#faf7f2\",\"fill_opacity\":1}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"hdr%d-root\",\"type\":\"rectangle\","
        "\"parent\":\"hdr%d\",\"screen\":\"scr-%d\",\"x\":%.0f,\"y\":20,\"w\":400,\"h\":56,"
        "\"fill\":\"#ffffff\",\"fill_opacity\":1}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"hdr%d-title\",\"type\":\"text\","
        "\"parent\":\"hdr%d\",\"screen\":\"scr-%d\",\"role\":\"brand\","
        "\"x\":%.0f,\"y\":34,\"w\":120,\"h\":28,\"fill\":\"none\",\"stroke\":\"#2b2118\","
        "\"label\":\"Screen %d\"}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"hdr%d-list\",\"type\":\"rounded\","
        "\"parent\":\"hdr%d\",\"screen\":\"scr-%d\",\"role\":\"nav-list\","
        "\"x\":%.0f,\"y\":30,\"w\":100,\"h\":36,\"fill\":\"#f5efe6\",\"fill_opacity\":1,"
        "\"label\":\"Daftar\"}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"hdr%d-new\",\"type\":\"rounded\","
        "\"parent\":\"hdr%d\",\"screen\":\"scr-%d\",\"role\":\"nav-new\","
        "\"x\":%.0f,\"y\":30,\"w\":100,\"h\":36,\"fill\":\"#f5efe6\",\"fill_opacity\":1,"
        "\"label\":\"+ Baru\"}},"
        "{\"op\":\"layout\",\"action\":\"link\",\"kind\":\"shared_instance\","
        "\"id\":\"hdr%d-root\",\"template_id\":\"hdr1-root\"}",
        i, i, ox, i, i, i, ox + 20, i, i, i, ox + 36, i, i, i, i, ox + 200,
        i, i, i, ox + 310, i);
  }
  g_string_append_c(ten, ']');
  apply(d, ten->str);
  g_string_free(ten, TRUE);
  apply(d, "[{\"op\":\"resize\",\"id\":\"hdr1-root\",\"changes\":{\"w\":592}}]");
  for (int i = 2; i <= 10; i++) {
    char *rid = g_strdup_printf("hdr%d-root", i);
    g_assert_cmpfloat_with_epsilon(doc_find(d, rid)->w, 592, 1e-6);
    g_free(rid);
  }
  g_assert_true(doc_undo(d, FALSE, NULL));
  g_assert_cmpfloat_with_epsilon(doc_find(d, "hdr10-root")->w, 580, 1e-6);

  doc_free(d);
  const char *paths[] = {path, path2};
  const char *suf[] = {"", ".bak", ".lock"};
  for (int k = 0; k < 2; k++) {
    for (int i = 0; i < 3; i++) {
      char *p = g_strconcat(paths[k], suf[i], NULL);
      g_unlink(p);
      g_free(p);
    }
  }
  g_rmdir(dir);
  g_free(path);
  g_free(path2);
  g_free(dir);
}

static void layout_html_replacement_invariants(void) {
  Doc *d = card_stack_fixture();
  /* 1. HTML-owned photo attached to card_stack */
  JsonNode *objs1 = json_parse(
      "[{\"id\":\"html-photo\",\"type\":\"rounded\",\"x\":36,\"y\":92,"
      "\"w\":196,\"h\":80,\"fill\":\"#ff0000\",\"fill_opacity\":1,"
      "\"_html_element\":\"#photo\"}]",
      NULL);
  HtmlPage *p1 = html_page_new("card-html", "<div id=\"photo\"></div>",
                               json_node_get_array(objs1), 36, 92, 196, 80, 96,
                               NULL);
  g_assert_nonnull(p1);
  g_assert_true(doc_apply_html(d, "card-html", p1, json_node_get_array(objs1),
                               "test", FALSE, NULL));
  html_page_unref(p1);
  json_node_free(objs1);

  apply(d,
        "[{\"op\":\"update\",\"id\":\"html-photo\",\"changes\":{\"parent\":"
        "\"grp-card\",\"screen\":\"menu\"}},"
        "{\"op\":\"layout\",\"action\":\"attach\",\"kind\":\"card_stack\","
        "\"id\":\"card-root\",\"padding\":12,\"gap\":8,\"badge_offset_x\":8,"
        "\"badge_offset_y\":8,\"members\":{\"photo\":\"html-photo\","
        "\"title\":\"card-title\",\"price\":\"card-price\","
        "\"quantity\":\"card-qty\",\"badge\":\"card-badge\"}}]");
  double root_h_before = doc_find(d, "card-root")->h;

  /* Compatible HTML resume: update photo height 80 -> 130 reflows card + undoable. */
  JsonNode *objs_ok = json_parse(
      "[{\"id\":\"html-photo\",\"type\":\"rounded\",\"x\":36,\"y\":92,"
      "\"w\":196,\"h\":130,\"fill\":\"#00ff00\",\"fill_opacity\":1,"
      "\"_html_element\":\"#photo\"}]",
      NULL);
  HtmlPage *p_ok = html_page_new("card-html", "<div id=\"photo\" class=\"tall\"></div>",
                                 json_node_get_array(objs_ok), 36, 92, 196, 130,
                                 96, NULL);
  g_assert_nonnull(p_ok);
  g_assert_true(doc_apply_html(d, "card-html", p_ok, json_node_get_array(objs_ok),
                               "test", TRUE, NULL));
  g_assert_true(doc_apply_html(d, "card-html", p_ok, json_node_get_array(objs_ok),
                               "test", FALSE, NULL));
  html_page_unref(p_ok);
  json_node_free(objs_ok);
  g_assert_cmpfloat_with_epsilon(doc_find(d, "card-root")->h,
                                 root_h_before + 50, 1e-6);
  g_assert_true(doc_undo(d, FALSE, NULL));
  g_assert_cmpfloat_with_epsilon(doc_find(d, "card-root")->h, root_h_before,
                                 1e-6);
  g_assert_true(doc_undo(d, TRUE, NULL));
  g_assert_cmpfloat_with_epsilon(doc_find(d, "card-root")->h,
                                 root_h_before + 50, 1e-6);

  /* Incompatible HTML resume deleting html-photo rejects atomically on dry-run & commit. */
  guint64 rev_before = d->rev;
  guint undo_before = d->undo.length;
  char *snap_before = doc_serialize(d, NULL);
  JsonNode *objs_bad = json_parse(
      "[{\"id\":\"html-caption\",\"type\":\"text\",\"x\":36,\"y\":92,"
      "\"w\":196,\"h\":28,\"label\":\"Photo removed\",\"_html_element\":\"#cap\"}]",
      NULL);
  HtmlPage *p_bad = html_page_new("card-html", "<p id=\"cap\">Photo removed</p>",
                                  json_node_get_array(objs_bad), 36, 92, 196, 28,
                                  96, NULL);
  g_assert_nonnull(p_bad);
  GError *err = NULL;
  g_assert_false(doc_apply_html(d, "card-html", p_bad,
                                json_node_get_array(objs_bad), "test", TRUE,
                                &err));
  g_assert_nonnull(err);
  g_clear_error(&err);
  g_assert_false(doc_apply_html(d, "card-html", p_bad,
                                json_node_get_array(objs_bad), "test", FALSE,
                                &err));
  g_assert_nonnull(err);
  g_clear_error(&err);
  html_page_unref(p_bad);
  json_node_free(objs_bad);
  g_assert_cmpuint(d->rev, ==, rev_before);
  g_assert_cmpuint(d->undo.length, ==, undo_before);
  char *snap_after = doc_serialize(d, NULL);
  g_assert_cmpstr(snap_before, ==, snap_after);
  g_free(snap_before);
  g_free(snap_after);

  /* 2. HTML-owned shared_instance template part: compatible resize propagates, deletion rejects. */
  JsonNode *h_objs = json_parse(
      "[{\"id\":\"tpl-btn\",\"type\":\"rounded\",\"x\":180,\"y\":20,"
      "\"w\":90,\"h\":36,\"fill\":\"#c86d3b\",\"fill_opacity\":1,"
      "\"label\":\"Orders\",\"_html_element\":\"#orders\"}]",
      NULL);
  HtmlPage *hp = html_page_new("hdr-html", "<button id=\"orders\">Orders</button>",
                               json_node_get_array(h_objs), 180, 20, 90, 36, 96,
                               NULL);
  g_assert_true(doc_apply_html(d, "hdr-html", hp, json_node_get_array(h_objs),
                               "test", FALSE, NULL));
  html_page_unref(hp);
  json_node_free(h_objs);
  apply(d,
        "[{\"op\":\"create\",\"shape\":{\"id\":\"s2\",\"type\":\"frame\","
        "\"label\":\"S2\",\"x\":500,\"y\":0,\"w\":390,\"h\":400}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"th-root\",\"type\":\"rectangle\","
        "\"parent\":\"th-g\",\"screen\":\"menu\",\"x\":16,\"y\":16,\"w\":350,\"h\":48}},"
        "{\"op\":\"update\",\"id\":\"tpl-btn\",\"changes\":{\"parent\":\"th-g\","
        "\"screen\":\"menu\",\"role\":\"cta\"}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"ih-root\",\"type\":\"rectangle\","
        "\"parent\":\"ih-g\",\"screen\":\"s2\",\"x\":516,\"y\":16,\"w\":300,\"h\":48}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"ih-btn\",\"type\":\"rounded\","
        "\"parent\":\"ih-g\",\"screen\":\"s2\",\"role\":\"cta\",\"x\":600,\"y\":20,"
        "\"w\":60,\"h\":36,\"label\":\"Orders\"}},"
        "{\"op\":\"layout\",\"action\":\"link\",\"kind\":\"shared_instance\","
        "\"id\":\"ih-root\",\"template_id\":\"th-root\"}]");
  g_assert_cmpfloat_with_epsilon(doc_find(d, "ih-btn")->w, 90, 1e-6);

  /* Compatible HTML update resizes tpl-btn 90 -> 120 and propagates to ih-btn. */
  JsonNode *h_ok = json_parse(
      "[{\"id\":\"tpl-btn\",\"type\":\"rounded\",\"x\":180,\"y\":20,"
      "\"w\":120,\"h\":36,\"fill\":\"#c86d3b\",\"fill_opacity\":1,"
      "\"label\":\"Orders\",\"_html_element\":\"#orders\"}]",
      NULL);
  HtmlPage *hp_ok = html_page_new("hdr-html", "<button id=\"orders\" class=\"w\">Orders</button>",
                                  json_node_get_array(h_ok), 180, 20, 120, 36,
                                  96, NULL);
  g_assert_true(doc_apply_html(d, "hdr-html", hp_ok, json_node_get_array(h_ok),
                               "test", FALSE, NULL));
  html_page_unref(hp_ok);
  json_node_free(h_ok);
  g_assert_cmpfloat_with_epsilon(doc_find(d, "ih-btn")->w, 120, 1e-6);

  /* Incompatible HTML update deleting tpl-btn rejects atomically. */
  guint64 rev2 = d->rev;
  JsonNode *h_bad = json_parse(
      "[{\"id\":\"other-el\",\"type\":\"text\",\"x\":180,\"y\":20,"
      "\"w\":90,\"h\":28,\"label\":\"Gone\",\"_html_element\":\"#gone\"}]",
      NULL);
  HtmlPage *hp_bad = html_page_new("hdr-html", "<span id=\"gone\">Gone</span>",
                                   json_node_get_array(h_bad), 180, 20, 90, 28,
                                   96, NULL);
  g_assert_false(doc_apply_html(d, "hdr-html", hp_bad, json_node_get_array(h_bad),
                                "test", FALSE, &err));
  g_assert_nonnull(err);
  g_clear_error(&err);
  html_page_unref(hp_bad);
  json_node_free(h_bad);
  g_assert_cmpuint(d->rev, ==, rev2);

  /* Save and reopen verifies final file passes doc_load cleanly. */
  char *dir = g_dir_make_tmp("ss-r1-XXXXXX", NULL);
  char *path = g_build_filename(dir, "r1.ldv.json", NULL);
  g_assert_true(doc_save_as(d, path, NULL));
  doc_free(d);
  Doc *reopen = doc_new("Reopen");
  g_assert_true(doc_load(reopen, path, &err));
  g_assert_no_error(err);
  g_assert_cmpfloat_with_epsilon(doc_find(reopen, "ih-btn")->w, 120, 1e-6);
  doc_free(reopen);
  const char *suf[] = {"", ".bak", ".v6.bak", ".pre-v6.bak", ".lock"};
  for (int i = 0; i < 5; i++) {
    char *p = g_strconcat(path, suf[i], NULL);
    g_unlink(p);
    g_free(p);
  }
  g_rmdir(dir);
  g_free(path);
  g_free(dir);
}

static int count_non_white_ink(Doc *d, Shape *s, int surf_w, int surf_h,
                               int rx, int ry, int rw, int rh) {
  cairo_surface_t *surface =
      cairo_image_surface_create(CAIRO_FORMAT_ARGB32, surf_w, surf_h);
  cairo_t *cr = cairo_create(surface);
  cairo_set_source_rgb(cr, 1, 1, 1);
  cairo_paint(cr);
  draw_shape(cr, d, s);
  cairo_destroy(cr);
  cairo_surface_flush(surface);
  unsigned char *px = cairo_image_surface_get_data(surface);
  int stride = cairo_image_surface_get_stride(surface);
  int count = 0;
  for (int y = MAX(0, ry); y < MIN(surf_h, ry + rh); y++)
    for (int x = MAX(0, rx); x < MIN(surf_w, rx + rw); x++) {
      guint32 pixel;
      memcpy(&pixel, px + y * stride + x * 4, 4);
      if ((pixel & 0xffffff) != 0xffffff)
        count++;
    }
  cairo_surface_destroy(surface);
  return count;
}

static void layout_geometry_type_boundaries_and_ink(void) {
  Doc *d = doc_new("R3 Geometry Boundaries");
  GError *err = NULL;

  /* 1. Reject pen, unattached line, unattached arrow, and attached arrow in
   * card_stack attach and shared_instance link. */
  apply(d,
        "[{\"op\":\"create\",\"shape\":{\"id\":\"anchor-a\",\"type\":\"rectangle\",\"x\":10,\"y\":400,\"w\":40,\"h\":40}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"anchor-b\",\"type\":\"rectangle\",\"x\":200,\"y\":400,\"w\":40,\"h\":40}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"cs-root\",\"type\":\"rounded\",\"parent\":\"cg\",\"x\":20,\"y\":20,\"w\":200,\"h\":240}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"cs-title\",\"type\":\"text\",\"parent\":\"cg\",\"x\":32,\"y\":120,\"w\":176,\"h\":24,\"fit\":\"wrap\",\"label\":\"Title\"}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"cs-price\",\"type\":\"text\",\"parent\":\"cg\",\"x\":32,\"y\":150,\"w\":176,\"h\":24,\"label\":\"$5\"}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"cs-qty\",\"type\":\"rounded\",\"parent\":\"cg\",\"x\":32,\"y\":180,\"w\":176,\"h\":32}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"cs-pen\",\"type\":\"pen\",\"parent\":\"cg\",\"x\":32,\"y\":32,\"w\":60,\"h\":40,\"points\":[[32,32],[92,72]]}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"cs-line\",\"type\":\"line\",\"parent\":\"cg\",\"x\":32,\"y\":32,\"w\":60,\"h\":40}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"cs-arr\",\"type\":\"arrow\",\"parent\":\"cg\",\"x\":32,\"y\":32,\"w\":60,\"h\":40}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"cs-att\",\"type\":\"arrow\",\"parent\":\"cg\",\"from\":\"anchor-a\",\"to\":\"anchor-b\"}}]");
  const char *bad_card_photos[] = {"cs-pen", "cs-line", "cs-arr", "cs-att"};
  for (guint i = 0; i < G_N_ELEMENTS(bad_card_photos); i++) {
    char *cmd = g_strdup_printf(
        "[{\"op\":\"layout\",\"action\":\"attach\",\"kind\":\"card_stack\","
        "\"id\":\"cs-root\",\"padding\":12,\"gap\":8,\"members\":{"
        "\"photo\":\"%s\",\"title\":\"cs-title\",\"price\":\"cs-price\",\"quantity\":\"cs-qty\"}}]",
        bad_card_photos[i]);
    JsonNode *cn = json_parse(cmd, NULL);
    g_free(cmd);
    g_assert_false(doc_apply(d, json_node_get_array(cn), "test", &err));
    g_assert_nonnull(err);
    g_assert_nonnull(strstr(err->message, "Unsupported shape type"));
    g_clear_error(&err);
    json_node_free(cn);
  }

  /* Reject pen, line, unattached arrow, attached arrow in shared_instance link. */
  const char *bad_shared_cmds[] = {
      "[{\"op\":\"create\",\"shape\":{\"id\":\"st-p\",\"type\":\"rectangle\",\"parent\":\"sp1\",\"x\":0,\"y\":0,\"w\":200,\"h\":60}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"st-pm\",\"type\":\"pen\",\"parent\":\"sp1\",\"role\":\"m\",\"x\":10,\"y\":10,\"w\":100,\"h\":20,\"points\":[[10,10],[110,30]]}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"si-p\",\"type\":\"rectangle\",\"parent\":\"sp2\",\"x\":300,\"y\":0,\"w\":200,\"h\":60}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"si-pm\",\"type\":\"pen\",\"parent\":\"sp2\",\"role\":\"m\",\"x\":310,\"y\":10,\"w\":20,\"h\":20,\"points\":[[310,10],[330,30]]}},"
      "{\"op\":\"layout\",\"action\":\"link\",\"kind\":\"shared_instance\",\"id\":\"si-p\",\"template_id\":\"st-p\"}]",
      "[{\"op\":\"create\",\"shape\":{\"id\":\"st-l\",\"type\":\"rectangle\",\"parent\":\"sl1\",\"x\":0,\"y\":0,\"w\":200,\"h\":60}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"st-lm\",\"type\":\"line\",\"parent\":\"sl1\",\"role\":\"m\",\"x\":10,\"y\":10,\"w\":80,\"h\":10}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"si-l\",\"type\":\"rectangle\",\"parent\":\"sl2\",\"x\":300,\"y\":0,\"w\":200,\"h\":60}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"si-lm\",\"type\":\"line\",\"parent\":\"sl2\",\"role\":\"m\",\"x\":310,\"y\":10,\"w\":20,\"h\":10}},"
      "{\"op\":\"layout\",\"action\":\"link\",\"kind\":\"shared_instance\",\"id\":\"si-l\",\"template_id\":\"st-l\"}]",
      "[{\"op\":\"create\",\"shape\":{\"id\":\"st-a\",\"type\":\"rectangle\",\"parent\":\"sa1\",\"x\":0,\"y\":0,\"w\":200,\"h\":60}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"st-am\",\"type\":\"arrow\",\"parent\":\"sa1\",\"role\":\"m\",\"from\":\"anchor-a\",\"to\":\"anchor-b\"}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"si-a\",\"type\":\"rectangle\",\"parent\":\"sa2\",\"x\":300,\"y\":0,\"w\":200,\"h\":60}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"si-am\",\"type\":\"arrow\",\"parent\":\"sa2\",\"role\":\"m\",\"from\":\"anchor-a\",\"to\":\"anchor-b\"}},"
      "{\"op\":\"layout\",\"action\":\"link\",\"kind\":\"shared_instance\",\"id\":\"si-a\",\"template_id\":\"st-a\"}]",
  };
  for (guint i = 0; i < G_N_ELEMENTS(bad_shared_cmds); i++) {
    JsonNode *cn = json_parse(bad_shared_cmds[i], NULL);
    g_assert_false(doc_apply(d, json_node_get_array(cn), "test", &err));
    g_assert_nonnull(err);
    g_assert_nonnull(strstr(err->message, "Unsupported shape type"));
    g_clear_error(&err);
    json_node_free(cn);
  }

  /* 2. Reject pen/arrow in doc_load() as well (shared final-state validator). */
  char *dir = g_dir_make_tmp("ss-r3-load-XXXXXX", NULL);
  char *bad_path = g_build_filename(dir, "bad-pen-shared.ldv.json", NULL);
  const char *bad_json =
      "{\"version\":6,\"id\":\"b6\",\"name\":\"Bad\",\"revision\":1,\"objects\":["
      "{\"id\":\"t\",\"type\":\"rectangle\",\"parent\":\"tg\",\"x\":0,\"y\":0,\"w\":200,\"h\":60},"
      "{\"id\":\"tm\",\"type\":\"pen\",\"parent\":\"tg\",\"role\":\"m\",\"x\":10,\"y\":10,\"w\":100,\"h\":20,\"points\":[[10,10],[110,30]]},"
      "{\"id\":\"i\",\"type\":\"rectangle\",\"parent\":\"ig\",\"x\":300,\"y\":0,\"w\":200,\"h\":60,"
      "\"layout\":{\"kind\":\"shared_instance\",\"template_id\":\"t\"}},"
      "{\"id\":\"im\",\"type\":\"pen\",\"parent\":\"ig\",\"role\":\"m\",\"x\":310,\"y\":10,\"w\":100,\"h\":20,\"points\":[[310,10],[410,30]]}"
      "]}";
  g_assert_true(g_file_set_contents(bad_path, bad_json, -1, NULL));
  Doc *bad_loaded = doc_new("BadLoad");
  g_assert_false(doc_load(bad_loaded, bad_path, &err));
  g_assert_nonnull(err);
  g_clear_error(&err);
  doc_free(bad_loaded);
  g_unlink(bad_path);
  g_rmdir(dir);
  g_free(bad_path);
  g_free(dir);
  doc_free(d);

  /* 3. Verify supported shapes (rounded, ellipse, text, vector SVG icon) in
   * shared_instance: assert serialized dims, shape_bounds, rendered Cairo ink,
   * and shape_hit all match inherited geometry and leave stale location empty! */
  Doc *okd = doc_new("R3 Supported Ink");
  const char *vec_json =
      "{\"view_box\":[0,0,24,24],\"paths\":[{\"fill\":\"#c86d3b\",\"stroke\":\"none\","
      "\"stroke_width\":0,\"commands\":[[\"M\",2,2],[\"L\",22,2],[\"L\",22,22],[\"L\",2,22],[\"Z\"]]}]}";
  char *setup = g_strdup_printf(
      "[{\"op\":\"create\",\"shape\":{\"id\":\"t-root\",\"type\":\"rounded\",\"parent\":\"tg\",\"x\":20,\"y\":20,\"w\":240,\"h\":80,\"fill\":\"#ffffff\",\"fill_opacity\":1,\"stroke\":\"#2b2118\"}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"t-dot\",\"type\":\"ellipse\",\"parent\":\"tg\",\"role\":\"dot\",\"x\":140,\"y\":36,\"w\":48,\"h\":48,\"fill\":\"#2b6cb0\",\"fill_opacity\":1,\"stroke\":\"#2b6cb0\"}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"t-ico\",\"type\":\"vector\",\"parent\":\"tg\",\"role\":\"icon\",\"x\":200,\"y\":40,\"w\":40,\"h\":40,\"vector\":%s}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"t-lbl\",\"type\":\"text\",\"parent\":\"tg\",\"role\":\"lbl\",\"x\":36,\"y\":44,\"w\":90,\"h\":28,\"fill\":\"none\",\"stroke\":\"#2b2118\",\"text_color\":\"#2b2118\",\"label\":\"Menu\"}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"i-root\",\"type\":\"rounded\",\"parent\":\"ig\",\"x\":20,\"y\":160,\"w\":120,\"h\":50,\"fill\":\"#ffffff\",\"fill_opacity\":1,\"stroke\":\"#2b2118\"}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"i-dot\",\"type\":\"ellipse\",\"parent\":\"ig\",\"role\":\"dot\",\"x\":30,\"y\":170,\"w\":20,\"h\":20,\"fill\":\"#2b6cb0\",\"fill_opacity\":1,\"stroke\":\"#2b6cb0\"}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"i-ico\",\"type\":\"vector\",\"parent\":\"ig\",\"role\":\"icon\",\"x\":60,\"y\":170,\"w\":16,\"h\":16,\"vector\":%s}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"i-lbl\",\"type\":\"text\",\"parent\":\"ig\",\"role\":\"lbl\",\"x\":80,\"y\":170,\"w\":40,\"h\":20,\"fill\":\"none\",\"stroke\":\"#2b2118\",\"text_color\":\"#2b2118\",\"label\":\"Order\"}},"
      "{\"op\":\"layout\",\"action\":\"link\",\"kind\":\"shared_instance\",\"id\":\"i-root\",\"template_id\":\"t-root\"}]",
      vec_json, vec_json);
  apply(okd, setup);
  g_free(setup);

  /* Expected inherited positions on instance (root at 20,160):
   * i-dot: x=20+(140-20)=140, y=160+(36-20)=176, w=48, h=48
   * i-ico: x=20+(200-20)=200, y=160+(40-20)=180, w=40, h=40 */
  Shape *idot = doc_find(okd, "i-dot");
  Shape *iico = doc_find(okd, "i-ico");
  g_assert_cmpfloat_with_epsilon(idot->x, 140, 1e-6);
  g_assert_cmpfloat_with_epsilon(idot->y, 176, 1e-6);
  g_assert_cmpfloat_with_epsilon(idot->w, 48, 1e-6);
  g_assert_cmpfloat_with_epsilon(idot->h, 48, 1e-6);
  g_assert_cmpfloat_with_epsilon(iico->x, 200, 1e-6);
  g_assert_cmpfloat_with_epsilon(iico->y, 180, 1e-6);
  g_assert_cmpfloat_with_epsilon(iico->w, 40, 1e-6);
  g_assert_cmpfloat_with_epsilon(iico->h, 40, 1e-6);

  double bx, by, bw, bh;
  shape_bounds(okd, idot, &bx, &by, &bw, &bh);
  g_assert_cmpfloat_with_epsilon(bx, 140, 1e-6);
  g_assert_cmpfloat_with_epsilon(bw, 48, 1e-6);
  shape_bounds(okd, iico, &bx, &by, &bw, &bh);
  g_assert_cmpfloat_with_epsilon(bx, 200, 5.0);
  g_assert_cmpfloat_with_epsilon(bw, 40, 8.0);

  /* Hit behavior matches inherited bounds and misses stale pre-link bounds. */
  g_assert_true(shape_hit(okd, idot, 164, 200, 2));
  g_assert_false(shape_hit(okd, idot, 40, 180, 2));
  g_assert_true(shape_hit(okd, iico, 220, 200, 2));
  g_assert_false(shape_hit(okd, iico, 68, 178, 2));

  /* Actual Cairo pixel ink is rendered inside inherited bounds and absent at stale bounds. */
  g_assert_cmpint(count_non_white_ink(okd, idot, 300, 260, 140, 176, 48, 48), >, 500);
  g_assert_cmpint(count_non_white_ink(okd, idot, 300, 260, 25, 165, 30, 30), ==, 0);
  g_assert_cmpint(count_non_white_ink(okd, iico, 300, 260, 200, 180, 40, 40), >, 500);
  g_assert_cmpint(count_non_white_ink(okd, iico, 300, 260, 55, 165, 25, 25), ==, 0);

  doc_free(okd);
}

static void layout_bounded_work_and_dependency_invalidation(void) {
  Doc *d = doc_new("R4 Bounded Layout");
  /* Build 200 cards + 1 unrelated box + 1 shared template with 5 instances. */
  GString *init = g_string_new(
      "[{\"op\":\"create\",\"shape\":{\"id\":\"unrel\",\"type\":\"rectangle\","
      "\"x\":0,\"y\":0,\"w\":60,\"h\":40}}");
  for (int i = 0; i < 200; i++) {
    double x = (i % 20) * 260.0, y = 200.0 + (i / 20) * 300.0;
    g_string_append_printf(
        init,
        ",{\"op\":\"create\",\"shape\":{\"id\":\"c%d-r\",\"type\":\"rounded\","
        "\"parent\":\"cg%d\",\"x\":%.0f,\"y\":%.0f,\"w\":220,\"h\":220}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"c%d-p\",\"type\":\"rectangle\","
        "\"parent\":\"cg%d\",\"x\":%.0f,\"y\":%.0f,\"w\":196,\"h\":80}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"c%d-t\",\"type\":\"text\","
        "\"parent\":\"cg%d\",\"x\":%.0f,\"y\":%.0f,\"w\":196,\"h\":24,"
        "\"fit\":\"wrap\",\"label\":\"Short\"}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"c%d-pr\",\"type\":\"text\","
        "\"parent\":\"cg%d\",\"x\":%.0f,\"y\":%.0f,\"w\":196,\"h\":24,\"label\":\"$9\"}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"c%d-q\",\"type\":\"rounded\","
        "\"parent\":\"cg%d\",\"x\":%.0f,\"y\":%.0f,\"w\":196,\"h\":32}},"
        "{\"op\":\"layout\",\"action\":\"attach\",\"kind\":\"card_stack\","
        "\"id\":\"c%d-r\",\"padding\":12,\"gap\":8,\"members\":{"
        "\"photo\":\"c%d-p\",\"title\":\"c%d-t\",\"price\":\"c%d-pr\",\"quantity\":\"c%d-q\"}}",
        i, i, x, y, i, i, x + 12, y + 12, i, i, x + 12, y + 100, i, i, x + 12,
        y + 132, i, i, x + 12, y + 164, i, i, i, i, i);
  }
  g_string_append(
      init,
      ",{\"op\":\"create\",\"shape\":{\"id\":\"ht-r\",\"type\":\"rectangle\","
      "\"parent\":\"hg0\",\"x\":0,\"y\":4000,\"w\":400,\"h\":56}},"
      "{\"op\":\"create\",\"shape\":{\"id\":\"ht-b\",\"type\":\"rounded\","
      "\"parent\":\"hg0\",\"role\":\"cta\",\"x\":280,\"y\":4010,\"w\":100,\"h\":36}}");
  for (int i = 1; i <= 5; i++) {
    double x = i * 500.0;
    g_string_append_printf(
        init,
        ",{\"op\":\"create\",\"shape\":{\"id\":\"hi%d-r\",\"type\":\"rectangle\","
        "\"parent\":\"hg%d\",\"x\":%.0f,\"y\":4000,\"w\":300,\"h\":56}},"
        "{\"op\":\"create\",\"shape\":{\"id\":\"hi%d-b\",\"type\":\"rounded\","
        "\"parent\":\"hg%d\",\"role\":\"cta\",\"x\":%.0f,\"y\":4010,\"w\":80,\"h\":36}},"
        "{\"op\":\"layout\",\"action\":\"link\",\"kind\":\"shared_instance\","
        "\"id\":\"hi%d-r\",\"template_id\":\"ht-r\"}",
        i, i, x, i, i, x + 20, i);
  }
  g_string_append_c(init, ']');
  apply(d, init->str);
  g_string_free(init, TRUE);

  /* 1. Unrelated move must not touch any card or shared header revision. */
  guint64 c0_rev = doc_find(d, "c0-r")->rev;
  guint64 c199_rev = doc_find(d, "c199-r")->rev;
  guint64 hi1_rev = doc_find(d, "hi1-r")->rev;
  apply(d, "[{\"op\":\"move\",\"id\":\"unrel\",\"dx\":10}]");
  g_assert_cmpuint(doc_find(d, "c0-r")->rev, ==, c0_rev);
  g_assert_cmpuint(doc_find(d, "c199-r")->rev, ==, c199_rev);
  g_assert_cmpuint(doc_find(d, "hi1-r")->rev, ==, hi1_rev);

  /* 2. Affected card title wrap reflows ONLY card 0; card 199 & headers stay untouched. */
  double c0_h0 = doc_find(d, "c0-r")->h;
  apply(d, "[{\"op\":\"update\",\"id\":\"c0-t\",\"changes\":{\"label\":\"Croissant Mini Butter Almond Premium Edition\"}}]");
  g_assert_cmpfloat(doc_find(d, "c0-r")->h, >, c0_h0);
  g_assert_cmpuint(doc_find(d, "c0-r")->rev, >, c0_rev);
  g_assert_cmpuint(doc_find(d, "c199-r")->rev, ==, c199_rev);
  g_assert_cmpuint(doc_find(d, "hi1-r")->rev, ==, hi1_rev);
  g_assert_true(doc_undo(d, FALSE, NULL));
  g_assert_cmpfloat_with_epsilon(doc_find(d, "c0-r")->h, c0_h0, 1e-6);

  /* 3. Shared template edit cascades ONLY to its 5 linked instances; cards untouched. */
  guint64 c0_rev2 = doc_find(d, "c0-r")->rev;
  apply(d, "[{\"op\":\"resize\",\"id\":\"ht-r\",\"changes\":{\"w\":460}},"
           "{\"op\":\"update\",\"id\":\"ht-b\",\"changes\":{\"x\":330,\"w\":110}}]");
  for (int i = 1; i <= 5; i++) {
    char *rid = g_strdup_printf("hi%d-r", i);
    char *bid = g_strdup_printf("hi%d-b", i);
    g_assert_cmpfloat_with_epsilon(doc_find(d, rid)->w, 460, 1e-6);
    g_assert_cmpfloat_with_epsilon(doc_find(d, bid)->w, 110, 1e-6);
    g_free(rid);
    g_free(bid);
  }
  g_assert_cmpuint(doc_find(d, "c0-r")->rev, ==, c0_rev2);
  g_assert_cmpuint(doc_find(d, "c199-r")->rev, ==, c199_rev);

  /* 4. Structure change: adding duplicate role to template group rejects atomically. */
  GError *err = NULL;
  JsonNode *dup_role = json_parse(
      "[{\"op\":\"create\",\"shape\":{\"id\":\"ht-bad\",\"type\":\"rounded\","
      "\"parent\":\"hg0\",\"role\":\"cta\",\"x\":10,\"y\":4010,\"w\":40,\"h\":36}}]",
      NULL);
  g_assert_false(doc_apply(d, json_node_get_array(dup_role), "test", &err));
  g_assert_nonnull(err);
  g_clear_error(&err);
  json_node_free(dup_role);

  /* 5. Structure change: deleting a card member auto-detaches ONLY that card. */
  apply(d, "[{\"op\":\"delete\",\"id\":\"c1-p\"}]");
  g_assert_null(doc_find(d, "c1-r")->layout);
  g_assert_nonnull(doc_find(d, "c0-r")->layout);
  g_assert_true(doc_undo(d, FALSE, NULL));
  g_assert_nonnull(doc_find(d, "c1-r")->layout);

  doc_free(d);
}

int main(int argc, char **argv) {
  g_test_init(&argc, &argv, NULL);
  g_test_add_func("/export/clipboard-svg-artwork", clipboard_svg_artwork);
  g_test_add_func("/export/clipboard-svg-ink", clipboard_svg_ink_bounds);
  g_test_add_func("/export/clipboard-svg-limit", clipboard_svg_limit);
  g_test_add_func("/model/native-visual-storage-undo", visual_model);
  g_test_add_func("/html/model-lifecycle", html_model_lifecycle);
  g_test_add_func("/html/model-updates", html_model_updates);
  g_test_add_func("/html/storage", html_storage);
  g_test_add_func("/render/embedded-label-position", embedded_label_position);
  g_test_add_func("/render/oversized-drag-fallback", oversized_drag_fallback);
  g_test_add_func("/render/raster-invalidation", raster_invalidation);
  g_test_add_func("/render/interactive-invalidation", interactive_invalidation);
  g_test_add_func("/render/raster-budget", raster_budget);
  g_test_add_func("/render/raster-zoom-grid", raster_zoom_grid);
  g_test_add_func("/render/grid-alignment", grid_alignment);
  g_test_add_func("/model/atomic", atomic);
  g_test_add_func("/model/movement-validation", movement_validation);
  g_test_add_func("/model/revisions", revisions);
  g_test_add_func("/model/undo", undo);
  g_test_add_func("/model/undo-limits", undo_limits);
  g_test_add_func("/model/connectors", connector);
  g_test_add_func("/model/validation", validate);
  g_test_add_func("/model/hit", hit_test);
  g_test_add_func("/model/polygon-anchors", polygon_anchors);
  g_test_add_func("/model/id-reuse-conflict", identifier_reuse);
  g_test_add_func("/storage/persistence-lock-recovery", persistence);
  g_test_add_func("/export/text", text_export);
  g_test_add_func("/export/shapes-images", shapes_export);
  g_test_add_func("/export/size-limits", oversized);
  g_test_add_func("/storage/save-as-recovery-revisions", save_as_recovery);
  g_test_add_func("/storage/document-size-guard", document_size_guard);
  g_test_add_func("/render/text-layout-bounds", text_layout_bounds);
  g_test_add_func("/model/dry-run-reorder", dry_run_and_reorder);
  g_test_add_func("/render/style-defaults-contrast",
                  style_defaults_and_contrast);
  g_test_add_func("/export/streamed-png-pixels", streamed_png_pixels);
  g_test_add_func("/export/scaled-text", scaled_export_text);
  g_test_add_func("/render/connector-label-bounds", connector_label_bounds);
  g_test_add_func("/render/zoom-text-layout", zoom_text_layout);
  g_test_add_func("/render/attached-connector-labels",
                  attached_connector_labels);
  g_test_add_func("/render/note-width-height", note_width_and_height);
  g_test_add_func("/model/indexed-atomic-edits", indexed_atomic_edits);
  g_test_add_func("/model/packed-snapshot-mutations",
                  packed_snapshot_mutations);
  g_test_add_func("/storage/metadata-parsing", metadata_parsing);
  g_test_add_func("/render/preview-sharpens", preview_sharpens);
  g_test_add_func("/render/fractional-recording-presentation",
                  fractional_recording_presentation);
  g_test_add_func("/render/progressive-cancellation", progressive_tiles);
  g_test_add_func("/render/progressive-preview", progressive_preview);
  g_test_add_func("/render/spatial-visibility", spatial_visibility);
  g_test_add_func("/render/cached-scene-pixels", cached_scene_pixels);
  g_test_add_func("/storage/frozen-lifetime", shared_snapshot_lifetime);
  g_test_add_func("/storage/incremental-atomic", incremental_load_atomic);
  g_test_add_func("/render/overview-detail", overview_detail);
  g_test_add_func("/storage/object-count-limit", object_count_limit);
  g_test_add_func("/frames/transactions",frame_transactions);
  g_test_add_func("/frames/storage-recovery",frame_storage);
  g_test_add_func("/frames/clipping-cache",frame_clipping);
  g_test_add_func("/frames/html-metadata",frame_html_metadata);
  g_test_add_func("/frames/export-contents", frame_export_contents);
  g_test_add_func("/render/theme-light-auto-contrast",
                  theme_light_canvas_and_auto_contrast);
  g_test_add_func("/layout/card-stack-reflow-and-guards",
                  layout_card_stack_reflow_and_guards);
  g_test_add_func("/layout/card-stack-persistence-format6",
                  layout_card_stack_persistence_format6);
  g_test_add_func("/render/detailed-text-metrics-and-staged-preview",
                  render_detailed_text_metrics_and_staged_preview);
  g_test_add_func("/layout/shared-header-and-ten-screen-scale",
                  layout_shared_header_and_ten_screen_scale);
  g_test_add_func("/layout/html-replacement-invariants",
                  layout_html_replacement_invariants);
  g_test_add_func("/layout/geometry-type-boundaries-and-ink",
                  layout_geometry_type_boundaries_and_ink);
  g_test_add_func("/layout/bounded-work-and-dependency-invalidation",
                  layout_bounded_work_and_dependency_invalidation);
  int status = g_test_run();
  /* Headless test teardown only: release library globals before leak checks.
   * The running application deliberately retains its live font map. */
  pango_cairo_font_map_set_default(NULL);
  cairo_debug_reset_static_data();
  return status;
}
