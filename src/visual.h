#pragma once
#include <cairo.h>
#include <glib.h>
#include <json-glib/json-glib.h>

/* Immutable, lazily allocated native visual properties. No DOM or bitmap. */
typedef struct Visual Visual;
typedef struct {
  double r, g, b, a;
} VisualColor;
#define VISUAL_MAX_PATHS 128u
#define VISUAL_MAX_COMMANDS 4096u
#define VISUAL_MAX_BYTES 65536u

gboolean visual_color_parse(const char *text, VisualColor *color);
char *visual_color_string(VisualColor color);
JsonNode *visual_gradient_css(const char *css, GError **error);
Visual *visual_parse(JsonObject *shape, GError **error);
Visual *visual_ref(Visual *visual);
void visual_unref(Visual *visual);
gboolean visual_equal(const Visual *a, const Visual *b);
void visual_json(const Visual *visual, JsonObject *shape);
gboolean visual_has_vector(const Visual *visual);
gboolean visual_has_gradient(const Visual *visual);
double visual_stroke_opacity(const Visual *visual);
double visual_radius(const Visual *visual, double fallback);
void visual_fill(const Visual *visual, cairo_t *cr, double x, double y,
                 double w, double h, double opacity);
void visual_vector_draw(const Visual *visual, cairo_t *cr, double x, double y,
                        double w, double h, double opacity);
gboolean visual_vector_hit(const Visual *visual, double x, double y, double w,
                           double h, double px, double py, double tolerance);
void visual_vector_bounds(const Visual *visual, double x, double y, double w,
                          double h, double *bx, double *by, double *bw,
                          double *bh);
VisualColor visual_center_color(const Visual *visual);

gboolean visual_vector_anchor(const Visual *visual, double x, double y,
                              double w, double h, double tx, double ty,
                              double *ax, double *ay);
