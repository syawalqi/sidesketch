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
    g_free(edge->from);
    edge->from = g_strdup(node->id);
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
    g_free(s->label);
    s->label = g_strdup(types[i]);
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
    g_free(shape->label);
    shape->label = g_strdup(label);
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
  g_free(s->label);
  s->label = g_strdup("Line 1\nLine 2\nLine 3\nLine 4\nLine 5\nLine 6\nLine "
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
  g_free(box->label);
  box->label = g_strdup("Lihat Semua");
  JsonNode *facts = shape_render_facts(box);
  g_assert_false(jbool(json_node_get_object(facts), "ellipsized", TRUE));
  g_assert_cmpfloat(jnum(json_node_get_object(facts), "effective_font_size", 0),
                    >=, 10);
  json_node_free(facts);
  Shape *clone = shape_clone(box);
  g_free(box->font);
  box->font = g_strdup("Serif");
  g_assert_cmpstr(clone->font, ==, "Sans");
  g_free(box->label);
  box->label = g_strdup("X");
  box->w = 200;
  box->h = 100;
  facts = shape_render_facts(box);
  g_assert_cmpfloat(jnum(json_node_get_object(facts), "text_width", 1000), <,
                    30);
  json_node_free(facts);
  g_free(box->label);
  box->label = g_strdup("");
  box->h = 1;
  facts = shape_render_facts(box);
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
  g_free(s->fill);
  s->fill = g_strdup("#ffffff");
  s->fill_opacity = 1;
  g_free(s->stroke);
  s->stroke = g_strdup("#ffffff");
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
  g_free(box->fill);
  box->fill = g_strdup("#79e3bd");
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
static void connector_label_bounds(void) {
  Doc *d = doc_new("Edge label");
  Shape *s = shape_new("arrow", 0, 20, 200, 0);
  g_free(s->label);
  s->label = g_strdup("edge");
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
  g_assert_cmpfloat(by + bh, >=, y + h - 1);
  JsonNode *facts = shape_render_facts(s);
  g_assert_false(jbool(json_node_get_object(facts), "overflow", TRUE));
  g_assert_cmpfloat(jnum(json_node_get_object(facts), "effective_font_size", 0),
                    ==, 14);
  json_node_free(facts);
  cairo_surface_destroy(surface);
  doc_free(d);
}
int main(int argc, char **argv) {
  g_test_init(&argc, &argv, NULL);
  g_test_add_func("/model/atomic", atomic);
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
  g_test_add_func("/render/connector-label-bounds", connector_label_bounds);
  return g_test_run();
}
