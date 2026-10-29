#include "svg.h"
#include <libxml/parser.h>
#include <math.h>
#include <string.h>
static Visual *style(JsonObject *o) {
  GError *e = NULL;
  Visual *v = visual_parse(o, &e);
  g_assert_no_error(e);
  g_assert_nonnull(v);
  return v;
}
static JsonNode *svg(const char *text, GError **error) {
  xmlDoc *doc = xmlReadMemory(text, strlen(text), NULL, NULL, XML_PARSE_NONET);
  g_assert_nonnull(doc);
  JsonNode *n = svg_native(xmlDocGetRootElement(doc),
                           (VisualColor){.2, .4, .6, 1}, error);
  xmlFreeDoc(doc);
  return n;
}
static Visual *icon(const char *text) {
  GError *e = NULL;
  JsonNode *n = svg(text, &e);
  g_assert_no_error(e);
  g_assert_nonnull(n);
  JsonObject *o = json_object_new();
  json_object_set_string_member(o, "type", "vector");
  json_object_set_member(o, "vector", n);
  Visual *v = style(o);
  json_object_unref(o);
  return v;
}
static void colors(void) {
  VisualColor c;
  g_assert_true(visual_color_parse("rgba(255, 0, 128, 0.5)", &c));
  g_assert_cmpfloat(c.a, ==, .5);
  g_assert_true(visual_color_parse("#abcd", &c));
  g_assert_cmpfloat_with_epsilon(c.a, 221 / 255., 1e-9);
  const char *bad[] = {"rgba(256,0,0,1)",
                       "rgba(0,0,0,nan)",
                       "rgba(0,0,0,2)",
                       "#12345",
                       "red",
                       NULL};
  for (int i = 0; bad[i]; i++)
    g_assert_false(visual_color_parse(bad[i], &c));
}
static void gradients(void) {
  GError *e = NULL;
  JsonNode *n = visual_gradient_css("linear-gradient(450deg, #ff0000, rgba(0, "
                                    "255, 0, 0.5), #0000ff 80%, #000000 60%)",
                                    &e);
  g_assert_no_error(e);
  g_assert_nonnull(n);
  JsonObject *g = json_node_get_object(n);
  g_assert_cmpfloat(json_object_get_double_member(g, "angle"), ==, 90);
  JsonArray *stops = json_object_get_array_member(g, "stops");
  double offsets[] = {0, .4, .8, .8};
  for (guint i = 0; i < 4; i++)
    g_assert_cmpfloat_with_epsilon(
        json_object_get_double_member(json_array_get_object_element(stops, i),
                                      "offset"),
        offsets[i], 1e-9);
  JsonObject *o = json_object_new();
  json_object_set_string_member(o, "type", "rounded");
  json_object_set_member(o, "fill_gradient", n);
  Visual *v = style(o);
  g_assert_true(visual_has_gradient(v));
  visual_unref(v);
  json_object_unref(o);
  const char *bad[] = {"linear-gradient(1e300turn,#fff,#000)",
                       "linear-gradient(#fff)",
                       "linear-gradient(#fff -5%,#000)",
                       "linear-gradient(#fff,#000 101%)",
                       "linear-gradient(to nowhere,#fff,#000)",
                       "linear-gradient(#fff,rgba(1,2,3,4))",
                       NULL};
  for (int i = 0; bad[i]; i++) {
    n = visual_gradient_css(bad[i], &e);
    g_assert_null(n);
    g_assert_nonnull(e);
    g_clear_error(&e);
  }
}
static void pixels(void) {
  GError *e = NULL;
  JsonNode *n =
      visual_gradient_css("linear-gradient(90deg,#ff0000,rgba(255,0,0,0))", &e);
  g_assert_no_error(e);
  JsonObject *o = json_object_new();
  json_object_set_string_member(o, "type", "rectangle");
  json_object_set_member(o, "fill_gradient", n);
  Visual *v = style(o);
  cairo_surface_t *surface =
      cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 100, 10);
  cairo_t *cr = cairo_create(surface);
  cairo_set_source_rgb(cr, 1, 1, 1);
  cairo_paint(cr);
  cairo_rectangle(cr, 0, 0, 100, 10);
  visual_fill(v, cr, 0, 0, 100, 10, 1);
  cairo_surface_flush(surface);
  guint32 *data = (guint32 *)cairo_image_surface_get_data(surface);
  guint32 middle = data[50];
  g_assert_cmpuint((middle >> 16) & 255, ==, 255);
  g_assert_cmpuint((middle >> 8) & 255, >, 120);
  g_assert_cmpuint((middle >> 8) & 255, <, 140);
  cairo_destroy(cr);
  cairo_surface_destroy(surface);
  visual_unref(v);
  json_object_unref(o);
  n = visual_gradient_css("linear-gradient(90deg,#ff0000 50%,#0000ff 50%)", &e);
  g_assert_no_error(e);
  o = json_object_new();
  json_object_set_string_member(o, "type", "rectangle");
  json_object_set_member(o, "fill_gradient", n);
  v = style(o);
  surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 100, 1);
  cr = cairo_create(surface);
  cairo_rectangle(cr, 0, 0, 100, 1);
  visual_fill(v, cr, 0, 0, 100, 1, 1);
  cairo_surface_flush(surface);
  data = (guint32 *)cairo_image_surface_get_data(surface);
  g_assert_cmphex(data[49], ==, 0xffff0000);
  g_assert_cmphex(data[50], ==, 0xff0000ff);
  cairo_destroy(cr);
  cairo_surface_destroy(surface);
  visual_unref(v);
  json_object_unref(o);
}
static void paths(void) {
  Visual *v =
      icon("<svg viewBox='0 0 24 24'><circle cx='12' cy='12' r='8' fill='none' "
           "stroke='currentColor' stroke-width='2'/></svg>");
  g_assert_true(visual_vector_hit(v, 0, 0, 240, 240, 200, 120, .5));
  g_assert_false(visual_vector_hit(v, 0, 0, 240, 240, 120, 120, .5));
  g_assert_false(visual_vector_hit(v, 0, 0, 240, 240, 5, 5, .5));
  visual_unref(v);
  v = icon("<svg viewBox='0 0 24 24'><g transform='translate(2 3)'><path d='M0 "
           "0h10v10h-10z'/></g></svg>");
  g_assert_true(visual_vector_hit(v, 0, 0, 24, 24, 5, 5, 0));
  g_assert_false(visual_vector_hit(v, 0, 0, 24, 24, 1, 1, 0));
  JsonObject *o = json_object_new();
  json_object_set_string_member(o, "type", "vector");
  visual_json(v, o);
  Visual *copy = style(o);
  g_assert_true(visual_equal(v, copy));
  visual_unref(copy);
  json_object_set_string_member(o, "icon_color", "#ff0000");
  copy = style(o);
  g_assert_false(visual_equal(v, copy));
  g_assert_true(visual_vector_hit(copy, 0, 0, 24, 24, 5, 5, 0));
  visual_unref(copy);
  json_object_unref(o);
  visual_unref(v);
}
static void curves(void) {
  const char *cases[] = {
      "<svg viewBox='0 0 30 30'><path d='M2 3 Q10 20 20 3 T28 3' fill='none' "
      "stroke='#000000'/></svg>",
      "<svg viewBox='0 0 30 30'><path d='M2 3 C4 10 8 10 10 3 S20 -4 22 3' "
      "fill='none' stroke='#000000'/></svg>",
      "<svg viewBox='0 0 30 30'><path d='M2 3 A0 10 0 0 1 20 3 A10 10 30 0 0 "
      "20 3' fill='none' stroke='#000000'/></svg>",
      "<svg viewBox='0 0 30 30'><rect x='2' y='3' width='20' height='20' "
      "rx='4'/></svg>",
      "<svg viewBox='0 0 30 30'><g transform='translate(2 3) "
      "scale(2)'><polygon points='0 0, 5 0, 5 5'/></g></svg>",
      NULL};
  for (int i = 0; cases[i]; i++) {
    Visual *v = icon(cases[i]);
    double x, y, w, h;
    visual_vector_bounds(v, 0, 0, 30, 30, &x, &y, &w, &h);
    g_assert_true(isfinite(x + y + w + h));
    visual_unref(v);
  }
}
static void geometry_reference(void) {
  /* Analytic SVG reference: a quarter-circle has the standard cubic control
   * coefficient 4/3*tan(pi/8). The endpoint and tangent must agree. */
  GError *e = NULL;
  JsonNode *n = svg(
      "<svg viewBox='0 0 20 20'><path d='M20 10 A10 10 0 0 1 10 20'/></svg>",
      &e);
  g_assert_no_error(e);
  JsonArray *parts =
      json_object_get_array_member(json_node_get_object(n), "paths");
  JsonArray *commands = json_object_get_array_member(
      json_array_get_object_element(parts, 0), "commands");
  JsonArray *c = json_array_get_array_element(commands, 1);
  double k = 4. / 3 * tan(G_PI / 8);
  double expected[] = {20, 10 + 10 * k, 10 + 10 * k, 20, 10, 20};
  for (int i = 0; i < 6; i++)
    g_assert_cmpfloat_with_epsilon(json_array_get_double_element(c, i + 1),
                                   expected[i], 1e-8);
  json_node_free(n);
  Visual *v = icon("<svg viewBox='0 0 30 30'><g transform='translate(2 3) "
                   "scale(2)'><rect width='5' height='5'/></g></svg>");
  g_assert_true(visual_vector_hit(v, 0, 0, 30, 30, 2.1, 3.1, 0));
  g_assert_false(visual_vector_hit(v, 0, 0, 30, 30, 3, 13.1, 0));
  visual_unref(v);
  v = icon("<svg viewBox='0 0 24 24'><circle cx='12' cy='12' r='8'/></svg>");
  double x, y;
  g_assert_true(visual_vector_anchor(v, 0, 0, 240, 240, 300, 120, &x, &y));
  g_assert_cmpfloat_with_epsilon(x, 200, 1e-6);
  g_assert_cmpfloat_with_epsilon(y, 120, 1e-6);
  g_assert_true(visual_vector_anchor(v, 0, 0, 240, 240, 300, 300, &x, &y));
  g_assert_cmpfloat_with_epsilon(x, 120 + 80 / sqrt(2), .03);
  visual_unref(v);
}
static void asymmetric_connector(void) {
  Visual *v = icon("<svg viewBox='0 0 24 24'><path d='M0 2h8v8h-8z'/></svg>");
  double x, y;
  g_assert_true(visual_vector_anchor(v, 0, 0, 240, 240, 300, 120, &x, &y));
  g_assert_cmpfloat_with_epsilon(x, 80, 1e-8);
  g_assert_cmpfloat_with_epsilon(y, 100, 1e-8);
  visual_unref(v);
  GError *e = NULL;
  JsonNode *n =
      svg("<svg viewBox='0 0 24 24'><path d='M0 0L10 10'/></svg>", &e);
  g_assert_no_error(e);
  JsonObject *part = json_array_get_object_element(
      json_object_get_array_member(json_node_get_object(n), "paths"), 0);
  json_object_set_int_member(part, "fill", 123);
  JsonObject *shape = json_object_new();
  json_object_set_string_member(shape, "type", "vector");
  json_object_set_member(shape, "vector", n);
  g_assert_null(visual_parse(shape, &e));
  g_assert_nonnull(e);
  g_clear_error(&e);
  json_object_unref(shape);
}
static void transparent_middle(void) {
  GError *e = NULL;
  JsonObject *o = json_object_new();
  json_object_set_string_member(o, "type", "rectangle");
  json_object_set_member(
      o, "fill_gradient",
      visual_gradient_css("linear-gradient(90deg,#ff0000,transparent,#0000ff)",
                          &e));
  g_assert_no_error(e);
  Visual *v = style(o);
  cairo_surface_t *surface =
      cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 100, 1);
  cairo_t *cr = cairo_create(surface);
  cairo_set_source_rgb(cr, 1, 1, 1);
  cairo_paint(cr);
  cairo_rectangle(cr, 0, 0, 100, 1);
  visual_fill(v, cr, 0, 0, 100, 1, 1);
  cairo_surface_flush(surface);
  guint32 *data = (guint32 *)cairo_image_surface_get_data(surface);
  g_assert_cmpuint((data[25] >> 16) & 255, ==, 255);
  g_assert_cmpuint(data[75] & 255, ==, 255);
  cairo_destroy(cr);
  cairo_surface_destroy(surface);
  visual_unref(v);
  json_object_unref(o);
}
static void invalid_svg(void) {
  const char *bad[] = {
      "<svg><path d='M0 0L1 1'/></svg>",
      "<svg viewBox='0 0 24 24'><script/></svg>",
      "<svg viewBox='0 0 24 24'><path d='M0 0A5 5 0 2 1 10 10'/></svg>",
      "<svg viewBox='0 0 24 24'><path d='L0 0'/></svg>",
      "<svg viewBox='0 0 24 24'><path d='M0 0Lnan 1'/></svg>",
      "<svg viewBox='0 0 24 24'><rect width='10' height='10' "
      "filter='url(#x)'/></svg>",
      "<svg viewBox='0 0 24 24'><g transform='scale(0)'><circle "
      "r='5'/></g></svg>",
      NULL};
  for (int i = 0; bad[i]; i++) {
    GError *e = NULL;
    JsonNode *n = svg(bad[i], &e);
    g_assert_null(n);
    g_assert_nonnull(e);
    g_clear_error(&e);
  }
  GString *s = g_string_new("<svg viewBox='0 0 24 24'><path d='M0 0");
  for (int i = 0; i < 4100; i++)
    g_string_append(s, "L1 1");
  g_string_append(s, "'/></svg>");
  GError *e = NULL;
  g_assert_null(svg(s->str, &e));
  g_assert_nonnull(e);
  g_clear_error(&e);
  g_string_free(s, TRUE);
}
int main(int argc, char **argv) {
  g_test_init(&argc, &argv, NULL);
  g_test_add_func("/visual/color", colors);
  g_test_add_func("/visual/geometry-reference", geometry_reference);
  g_test_add_func("/visual/transparent-middle", transparent_middle);
  g_test_add_func("/visual/asymmetric-connector-and-paint-validation",
                  asymmetric_connector);
  g_test_add_func("/visual/gradient-normalization", gradients);
  g_test_add_func("/visual/gradient-pixels", pixels);
  g_test_add_func("/visual/svg-picking-sharing", paths);
  g_test_add_func("/visual/svg-curves", curves);
  g_test_add_func("/visual/svg-invalid-bounds", invalid_svg);
  int r = g_test_run();
  xmlCleanupParser();
  return r;
}
