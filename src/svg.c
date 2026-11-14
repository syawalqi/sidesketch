/* SVG native icon subset. XML validation belongs here, not in the adapted
 * geometry routines. No file/network loading, DOM retention, or rasterizer.
 * Arc/quadratic normalization is adapted from NanoSVG; see THIRD_PARTY.md. */
#include "svg.h"
#include <math.h>
#include <stdarg.h>
#include <string.h>
typedef struct {
  VisualColor fill, stroke, current;
  double width, fill_alpha, stroke_alpha;
  const char *rule, *cap, *join;
  gboolean fill_current, stroke_current;
  cairo_matrix_t matrix;
} Paint;
typedef struct {
  JsonArray *paths, *commands;
  guint count;
  double x, y, sx, sy, cx, cy;
  char previous;
  GError **error;
} Svg;
static gboolean fail_svg(Svg *s, const char *fmt, ...) G_GNUC_PRINTF(2, 3);
static gboolean fail_svg(Svg *s, const char *fmt, ...) {
  if (s->error && *s->error)
    return FALSE;
  va_list ap;
  va_start(ap, fmt);
  char *m = g_strdup_vprintf(fmt, ap);
  va_end(ap);
  g_set_error_literal(s->error, g_quark_from_static_string("sidesketch-svg"), 1,
                      m);
  g_free(m);
  return FALSE;
}
static char *prop(xmlNode *n, const char *name) {
  xmlChar *v = xmlGetProp(n, BAD_CAST name);
  char *s = v ? g_strdup((char *)v) : NULL;
  xmlFree(v);
  return s;
}
static void skip(const char **p) {
  while (g_ascii_isspace(**p) || **p == ',')
    (*p)++;
}
static gboolean scalar(const char **p, double *v) {
  skip(p);
  char *end;
  *v = g_ascii_strtod(*p, &end);
  if (end == *p || !isfinite(*v) || fabs(*v) > 1000000)
    return FALSE;
  *p = end;
  return TRUE;
}
static gboolean value(Svg *s, xmlNode *n, const char *name, double fallback,
                      double *out) {
  char *str = prop(n, name);
  *out = fallback;
  if (!str)
    return TRUE;
  const char *p = str;
  gboolean ok = scalar(&p, out);
  if (!strcmp(p, "px"))
    p += 2;
  while (g_ascii_isspace(*p))
    p++;
  ok = ok && !*p;
  g_free(str);
  return ok || fail_svg(s, "Invalid SVG numeric attribute %s", name);
}
static gboolean emit(Svg *s, char op, const double *p, guint count) {
  if (++s->count > VISUAL_MAX_COMMANDS)
    return fail_svg(s, "SVG exceeds 4096 normalized commands");
  JsonArray *a = json_array_new();
  char name[2] = {op, 0};
  json_array_add_string_element(a, name);
  for (guint i = 0; i < count; i++) {
    if (!isfinite(p[i]) || fabs(p[i]) > 1000000) {
      json_array_unref(a);
      return fail_svg(s, "SVG coordinate outside native limits");
    }
    json_array_add_double_element(a, p[i]);
  }
  json_array_add_array_element(s->commands, a);
  return TRUE;
}
static gboolean move(Svg *s, double x, double y) {
  double p[] = {x, y};
  s->sx = s->x = x;
  s->sy = s->y = y;
  return emit(s, 'M', p, 2);
}
static gboolean line(Svg *s, double x, double y) {
  double p[] = {x, y};
  s->x = x;
  s->y = y;
  return emit(s, 'L', p, 2);
}
static gboolean cubic(Svg *s, double x1, double y1, double x2, double y2,
                      double x, double y) {
  double p[] = {x1, y1, x2, y2, x, y};
  s->cx = x2;
  s->cy = y2;
  s->x = x;
  s->y = y;
  return emit(s, 'C', p, 6);
}
static gboolean close_path(Svg *s) {
  s->x = s->sx;
  s->y = s->sy;
  return emit(s, 'Z', NULL, 0);
}
/* Altered NanoSVG arc normalization: doubles, atan2, strict flags, finite
 * limits, explicit no-op coincident endpoints, and bounded command emission. */
static gboolean arc(Svg *s, double rx, double ry, double degrees, int large,
                    int sweep, double x2, double y2) {
  double x1 = s->x, y1 = s->y;
  rx = fabs(rx);
  ry = fabs(ry);
  if (x1 == x2 && y1 == y2)
    return TRUE;
  if (rx < 1e-12 || ry < 1e-12)
    return line(s, x2, y2);
  double phi = fmod(degrees, 360) * G_PI / 180, co = cos(phi), si = sin(phi),
         dx = (x1 - x2) / 2, dy = (y1 - y2) / 2;
  double xp = co * dx + si * dy, yp = -si * dx + co * dy,
         lambda = xp * xp / (rx * rx) + yp * yp / (ry * ry);
  if (lambda > 1) {
    double scale = sqrt(lambda);
    rx *= scale;
    ry *= scale;
  }
  double top = rx * rx * ry * ry - rx * rx * yp * yp - ry * ry * xp * xp,
         bottom = rx * rx * yp * yp + ry * ry * xp * xp;
  double k = bottom > 0 ? sqrt(MAX(0, top / bottom)) : 0;
  if (large == sweep)
    k = -k;
  double cxp = k * rx * yp / ry, cyp = -k * ry * xp / rx,
         cx = (x1 + x2) / 2 + co * cxp - si * cyp,
         cy = (y1 + y2) / 2 + si * cxp + co * cyp;
  double ux = (xp - cxp) / rx, uy = (yp - cyp) / ry, vx = (-xp - cxp) / rx,
         vy = (-yp - cyp) / ry;
  double start = atan2(uy, ux),
         delta = atan2(ux * vy - uy * vx, ux * vx + uy * vy);
  if (!sweep && delta > 0)
    delta -= 2 * G_PI;
  else if (sweep && delta < 0)
    delta += 2 * G_PI;
  guint pieces = MAX(1, (guint)ceil(fabs(delta) / (G_PI / 2)));
  if (pieces > 4)
    return fail_svg(s, "Invalid SVG arc sweep");
  double step = delta / pieces, t = 4. / 3 * tan(step / 4);
  for (guint i = 0; i < pieces; i++) {
    double a = start + i * step, b = a + step, ax = cos(a), ay = sin(a),
           bx = cos(b), by = sin(b);
    double p1x = ax - t * ay, p1y = ay + t * ax, p2x = bx + t * by,
           p2y = by - t * bx;
    double endx = cx + co * rx * bx - si * ry * by,
           endy = cy + si * rx * bx + co * ry * by;
    if (i + 1 == pieces) {
      endx = x2;
      endy = y2;
    }
    if (!cubic(s, cx + co * rx * p1x - si * ry * p1y,
               cy + si * rx * p1x + co * ry * p1y,
               cx + co * rx * p2x - si * ry * p2y,
               cy + si * rx * p2x + co * ry * p2y, endx, endy))
      return FALSE;
  }
  return TRUE;
}
static gboolean path_data(Svg *s, const char *data) {
  const char *p = data;
  char command = 0;
  s->previous = 0;
  gboolean first = TRUE;
  for (;;) {
    skip(&p);
    if (!*p)
      return !first || fail_svg(s, "Empty SVG path");
    if (g_ascii_isalpha(*p))
      command = *p++;
    if (!command)
      return fail_svg(s, "Expected SVG path command");
    char op = g_ascii_toupper(command);
    gboolean relative = g_ascii_islower(command);
    guint n = op == 'M' || op == 'L' || op == 'T' ? 2
              : op == 'H' || op == 'V'            ? 1
              : op == 'C'                         ? 6
              : op == 'S' || op == 'Q'            ? 4
              : op == 'A'                         ? 7
              : op == 'Z'                         ? 0
                                                  : 99;
    if (n == 99 || (first && op != 'M'))
      return fail_svg(s, "Unsupported or misplaced SVG path command");
    if (op == 'Z') {
      if (!close_path(s))
        return FALSE;
      s->previous = 'Z';
      command = 0;
      continue;
    }
    double a[7];
    for (guint i = 0; i < n; i++) {
      if (op == 'A' && (i == 3 || i == 4)) {
        skip(&p);
        if (*p != '0' && *p != '1')
          return fail_svg(s, "SVG arc flags must be 0 or 1");
        a[i] = *p++ - '0';
      } else if (!scalar(&p, &a[i]))
        return fail_svg(s, "Invalid SVG path number");
    }
    double x = s->x, y = s->y;
    gboolean ok = FALSE;
    if (relative && op != 'A' && op != 'H' && op != 'V')
      for (guint i = 0; i < n; i++)
        a[i] += i % 2 ? y : x;
    if (op == 'M') {
      ok = move(s, a[0], a[1]);
      command = relative ? 'l' : 'L';
      first = FALSE;
    } else if (op == 'L')
      ok = line(s, a[0], a[1]);
    else if (op == 'H')
      ok = line(s, relative ? x + a[0] : a[0], y);
    else if (op == 'V')
      ok = line(s, x, relative ? y + a[0] : a[0]);
    else if (op == 'C')
      ok = cubic(s, a[0], a[1], a[2], a[3], a[4], a[5]);
    else if (op == 'S') {
      double cx =
                 (s->previous == 'C' || s->previous == 'S') ? 2 * x - s->cx : x,
             cy =
                 (s->previous == 'C' || s->previous == 'S') ? 2 * y - s->cy : y;
      ok = cubic(s, cx, cy, a[0], a[1], a[2], a[3]);
    } else if (op == 'Q' || op == 'T') {
      double qx, qy, ex, ey;
      if (op == 'Q') {
        qx = a[0];
        qy = a[1];
        ex = a[2];
        ey = a[3];
      } else {
        qx = (s->previous == 'Q' || s->previous == 'T') ? 2 * x - s->cx : x;
        qy = (s->previous == 'Q' || s->previous == 'T') ? 2 * y - s->cy : y;
        ex = a[0];
        ey = a[1];
      }
      ok = cubic(s, x + 2. / 3 * (qx - x), y + 2. / 3 * (qy - y),
                 ex + 2. / 3 * (qx - ex), ey + 2. / 3 * (qy - ey), ex, ey);
      s->cx = qx;
      s->cy = qy;
    } else if (op == 'A')
      ok = arc(s, a[0], a[1], a[2], (int)a[3], (int)a[4],
               a[5] + (relative ? x : 0), a[6] + (relative ? y : 0));
    if (!ok)
      return FALSE;
    s->previous = op;
  }
}
static gboolean transform(Svg *s, const char *text, cairo_matrix_t *matrix) {
  const char *p = text;
  while (1) {
    skip(&p);
    if (!*p)
      return TRUE;
    const char *begin = p;
    while (g_ascii_isalpha(*p))
      p++;
    char *name = g_strndup(begin, p - begin);
    while (g_ascii_isspace(*p))
      p++;
    if (*p++ != '(') {
      g_free(name);
      return fail_svg(s, "Malformed SVG transform");
    }
    double a[6];
    guint n = 0;
    skip(&p);
    while (*p && *p != ')') {
      if (n == 6 || !scalar(&p, &a[n++])) {
        g_free(name);
        return fail_svg(s, "Invalid SVG transform arguments");
      }
      skip(&p);
    }
    if (*p++ != ')') {
      g_free(name);
      return fail_svg(s, "Unclosed SVG transform");
    }
    cairo_matrix_t m;
    cairo_matrix_init_identity(&m);
    gboolean ok = TRUE;
    if (!strcmp(name, "matrix") && n == 6)
      cairo_matrix_init(&m, a[0], a[1], a[2], a[3], a[4], a[5]);
    else if (!strcmp(name, "translate") && (n == 1 || n == 2))
      cairo_matrix_translate(&m, a[0], n == 2 ? a[1] : 0);
    else if (!strcmp(name, "scale") && (n == 1 || n == 2))
      cairo_matrix_scale(&m, a[0], n == 2 ? a[1] : a[0]);
    else if (!strcmp(name, "rotate") && (n == 1 || n == 3)) {
      if (n == 3)
        cairo_matrix_translate(&m, a[1], a[2]);
      cairo_matrix_rotate(&m, fmod(a[0], 360) * G_PI / 180);
      if (n == 3)
        cairo_matrix_translate(&m, -a[1], -a[2]);
    } else
      ok = FALSE;
    g_free(name);
    if (!ok)
      return fail_svg(s, "Unsupported SVG transform");
    cairo_matrix_t combined;
    cairo_matrix_multiply(&combined, &m, matrix);
    *matrix = combined;
    const double values[] = {matrix->xx, matrix->yx, matrix->xy,
                             matrix->yy, matrix->x0, matrix->y0};
    for (guint i = 0; i < 6; i++)
      if (!isfinite(values[i]) || fabs(values[i]) > 1000000)
        return fail_svg(s, "SVG transform outside native limits");
    if (fabs(matrix->xx * matrix->yy - matrix->xy * matrix->yx) < 1e-12)
      return fail_svg(s, "Singular SVG transform is unsupported");
  }
}
static gboolean attributes(Svg *s, xmlNode *n, Paint *p, gboolean root) {
  const char *allowed =
      "|id|class|xmlns|width|height|viewbox|viewBox|preserveaspectratio|"
      "preserveAspectRatio|version|role|aria-label|focusable|fill|stroke|color|"
      "fill-opacity|stroke-opacity|stroke-width|stroke-linecap|stroke-linejoin|"
      "stroke-miterlimit|fill-rule|transform|d|x|y|x1|x2|y1|y2|cx|cy|r|rx|ry|"
      "points|";
  for (xmlAttr *a = n->properties; a; a = a->next) {
    char *needle = g_strdup_printf("|%s|", (char *)a->name);
    gboolean known = strstr(allowed, needle) != NULL ||
                     (root && !strcmp((char *)a->name, "style"));
    g_free(needle);
    if (!known)
      return fail_svg(s, "Unsupported SVG attribute: %s", a->name);
  }
  char *color = prop(n, "color");
  if (color) {
    gboolean ok = visual_color_parse(color, &p->current);
    g_free(color);
    if (!ok)
      return fail_svg(s, "Invalid SVG color");
  }
  const char *keys[] = {"fill", "stroke"};
  VisualColor *paints[] = {&p->fill, &p->stroke};
  gboolean *bindings[] = {&p->fill_current, &p->stroke_current};
  for (guint i = 0; i < 2; i++) {
    char *v = prop(n, keys[i]);
    if (v) {
      gboolean ok;
      *bindings[i] = !strcmp(v, "currentColor");
      if (*bindings[i]) {
        *paints[i] = p->current;
        ok = TRUE;
      } else
        ok = visual_color_parse(v, paints[i]);
      g_free(v);
      if (!ok)
        return fail_svg(
            s,
            "Unsupported SVG paint; use a solid color, none or currentColor");
    }
  }
  if (p->fill_current)
    p->fill = p->current;
  if (p->stroke_current)
    p->stroke = p->current;
  if (!value(s, n, "stroke-width", p->width, &p->width) || p->width < 0 ||
      p->width > 10000 ||
      !value(s, n, "fill-opacity", p->fill_alpha, &p->fill_alpha) ||
      !value(s, n, "stroke-opacity", p->stroke_alpha, &p->stroke_alpha) ||
      p->fill_alpha < 0 || p->fill_alpha > 1 || p->stroke_alpha < 0 ||
      p->stroke_alpha > 1)
    return fail_svg(s, "Invalid SVG stroke/opacity");
  const char *attrs[] = {"fill-rule", "stroke-linecap", "stroke-linejoin"};
  const char **dest[] = {&p->rule, &p->cap, &p->join};
  const char *choices[] = {"nonzero|evenodd", "butt|round|square",
                           "miter|round|bevel"};
  for (guint i = 0; i < 3; i++) {
    char *v = prop(n, attrs[i]);
    if (v) {
      char **values = g_strsplit(choices[i], "|", -1);
      const char *found = NULL;
      for (guint j = 0; values[j]; j++)
        if (!strcmp(v, values[j]))
          found = i == 0   ? (!j ? "nonzero" : "evenodd")
                  : i == 1 ? (!j       ? "butt"
                              : j == 1 ? "round"
                                       : "square")
                           : (!j       ? "miter"
                              : j == 1 ? "round"
                                       : "bevel");
      g_strfreev(values);
      g_free(v);
      if (!found)
        return fail_svg(s, "Unsupported SVG stroke/fill rule");
      *dest[i] = found;
    }
  }
  double miter;
  if (!value(s, n, "stroke-miterlimit", 4, &miter) || miter != 4)
    return fail_svg(s, "SVG miter limit currently supports 4");
  char *t = prop(n, "transform");
  if (t) {
    gboolean ok = transform(s, t, &p->matrix);
    g_free(t);
    if (!ok)
      return FALSE;
  }
  return TRUE;
}
static gboolean element(Svg *s, xmlNode *n, Paint paint, guint depth,
                        gboolean root) {
  if (depth > 32)
    return fail_svg(s, "SVG nesting exceeds 32");
  if (n->type == XML_COMMENT_NODE)
    return TRUE;
  if (n->type == XML_TEXT_NODE) {
    for (const xmlChar *p = n->content; *p; p++)
      if (!g_ascii_isspace(*p))
        return fail_svg(s, "SVG text is unsupported");
    return TRUE;
  }
  if (n->type != XML_ELEMENT_NODE)
    return fail_svg(s, "Unsupported SVG node");
  const char *tag = (char *)n->name;
  if (!attributes(s, n, &paint, root))
    return FALSE;
  if (!strcmp(tag, "g") || (root && !strcmp(tag, "svg"))) {
    for (xmlNode *c = n->children; c; c = c->next)
      if (!element(s, c, paint, depth + 1, FALSE))
        return FALSE;
    return TRUE;
  }
  if (json_array_get_length(s->paths) >= VISUAL_MAX_PATHS)
    return fail_svg(s, "SVG exceeds 128 paths");
  s->commands = json_array_new();
  s->x = s->y = s->sx = s->sy = 0;
  gboolean ok = TRUE;
  if (!strcmp(tag, "path")) {
    char *d = prop(n, "d");
    ok = d && path_data(s, d);
    g_free(d);
  } else if (!strcmp(tag, "line")) {
    double x1, y1, x2, y2;
    ok = value(s, n, "x1", 0, &x1) && value(s, n, "y1", 0, &y1) &&
         value(s, n, "x2", 0, &x2) && value(s, n, "y2", 0, &y2) &&
         move(s, x1, y1) && line(s, x2, y2);
  } else if (!strcmp(tag, "polyline") || !strcmp(tag, "polygon")) {
    char *points = prop(n, "points");
    if (!points)
      ok = FALSE;
    else {
      const char *p = points;
      guint i = 0;
      while (ok) {
        skip(&p);
        if (!*p)
          break;
        double x, y;
        ok = scalar(&p, &x) && scalar(&p, &y) &&
             (i++ ? line(s, x, y) : move(s, x, y));
      }
      if (!i)
        ok = FALSE;
      if (ok && !strcmp(tag, "polygon"))
        ok = close_path(s);
    }
    g_free(points);
  } else if (!strcmp(tag, "circle") || !strcmp(tag, "ellipse")) {
    double cx, cy, rx, ry;
    ok = value(s, n, "cx", 0, &cx) && value(s, n, "cy", 0, &cy);
    if (ok && !strcmp(tag, "circle")) {
      ok = value(s, n, "r", 0, &rx);
      ry = rx;
    } else if (ok)
      ok = value(s, n, "rx", 0, &rx) && value(s, n, "ry", 0, &ry);
    if (ok && (rx <= 0 || ry <= 0))
      ok = FALSE;
    if (ok)
      ok = move(s, cx + rx, cy) && arc(s, rx, ry, 0, 0, 1, cx - rx, cy) &&
           arc(s, rx, ry, 0, 0, 1, cx + rx, cy) && close_path(s);
  } else if (!strcmp(tag, "rect")) {
    double x = 0, y = 0, w = 0, h = 0, rx = 0, ry = 0;
    ok = value(s, n, "x", 0, &x) && value(s, n, "y", 0, &y) &&
         value(s, n, "width", 0, &w) && value(s, n, "height", 0, &h) &&
         value(s, n, "rx", 0, &rx) && value(s, n, "ry", rx, &ry);
    char *has_rx = prop(n, "rx");
    if (!has_rx)
      rx = ry;
    g_free(has_rx);
    if (ok && (w <= 0 || h <= 0 || rx < 0 || ry < 0))
      ok = FALSE;
    rx = MIN(rx, w / 2);
    ry = MIN(ry, h / 2);
    if (ok && rx > 0 && ry > 0)
      ok = move(s, x + rx, y) && line(s, x + w - rx, y) &&
           arc(s, rx, ry, 0, 0, 1, x + w, y + ry) &&
           line(s, x + w, y + h - ry) &&
           arc(s, rx, ry, 0, 0, 1, x + w - rx, y + h) &&
           line(s, x + rx, y + h) && arc(s, rx, ry, 0, 0, 1, x, y + h - ry) &&
           line(s, x, y + ry) && arc(s, rx, ry, 0, 0, 1, x + rx, y) &&
           close_path(s);
    else if (ok)
      ok = move(s, x, y) && line(s, x + w, y) && line(s, x + w, y + h) &&
           line(s, x, y + h) && close_path(s);
  } else
    ok = fail_svg(s, "Unsupported SVG element <%s>", tag);
  if (n->children) {
    for (xmlNode *c = n->children; c; c = c->next)
      if (c->type == XML_ELEMENT_NODE)
        ok = fail_svg(s, "SVG geometry cannot contain child elements");
  }
  if (!ok) {
    json_array_unref(s->commands);
    s->commands = NULL;
    return fail_svg(s, "Invalid SVG <%s> geometry", tag);
  }
  JsonObject *part = json_object_new();
  json_object_set_array_member(part, "commands", s->commands);
  s->commands = NULL;
  paint.fill.a *= paint.fill_alpha;
  paint.stroke.a *= paint.stroke_alpha;
  char *fill = visual_color_string(paint.fill),
       *stroke = visual_color_string(paint.stroke);
  json_object_set_string_member(part, "fill", fill);
  json_object_set_string_member(part, "stroke", stroke);
  g_free(fill);
  g_free(stroke);
  json_object_set_double_member(part, "stroke_width", paint.width);
  json_object_set_string_member(part, "fill_rule", paint.rule);
  json_object_set_string_member(part, "line_cap", paint.cap);
  json_object_set_string_member(part, "line_join", paint.join);
  JsonArray *matrix = json_array_new();
  double m[] = {paint.matrix.xx, paint.matrix.yx, paint.matrix.xy,
                paint.matrix.yy, paint.matrix.x0, paint.matrix.y0};
  for (guint i = 0; i < 6; i++)
    json_array_add_double_element(matrix, m[i]);
  json_object_set_array_member(part, "transform", matrix);
  json_array_add_object_element(s->paths, part);
  return TRUE;
}
JsonNode *svg_native(xmlNode *root, VisualColor current_color, GError **error) {
  Svg s = {.paths = json_array_new(), .error = error};
  char *view = prop(root, "viewBox");
  if (!view)
    view = prop(root, "viewbox");
  double b[4];
  gboolean ok = view != NULL;
  if (view) {
    const char *p = view;
    for (guint i = 0; i < 4 && ok; i++)
      ok = scalar(&p, &b[i]);
    skip(&p);
    ok = ok && !*p && b[2] > 0 && b[3] > 0;
    g_free(view);
  }
  char *aspect = prop(root, "preserveAspectRatio");
  if (!aspect)
    aspect = prop(root, "preserveaspectratio");
  if (aspect && strcmp(aspect, "xMidYMid meet") && strcmp(aspect, "xMidYMid"))
    ok = FALSE;
  g_free(aspect);
  if (!ok) {
    json_array_unref(s.paths);
    fail_svg(&s, "SVG requires a finite positive viewBox and xMidYMid meet "
                 "aspect ratio");
    return NULL;
  }
  Paint p = {.fill = {0, 0, 0, 1},
             .stroke = {0, 0, 0, 0},
             .current = current_color,
             .width = 1,
             .fill_alpha = 1,
             .stroke_alpha = 1,
             .rule = "nonzero",
             .cap = "butt",
             .join = "miter"};
  cairo_matrix_init_identity(&p.matrix);
  if (!element(&s, root, p, 0, TRUE) || !json_array_get_length(s.paths)) {
    json_array_unref(s.paths);
    fail_svg(&s, "SVG icon requires visible geometry");
    return NULL;
  }
  JsonObject *o = json_object_new();
  JsonArray *box = json_array_new();
  for (guint i = 0; i < 4; i++)
    json_array_add_double_element(box, b[i]);
  json_object_set_array_member(o, "view_box", box);
  json_object_set_array_member(o, "paths", s.paths);
  JsonNode *n = json_node_new(JSON_NODE_OBJECT);
  json_node_take_object(n, o);
  JsonObject *shape = json_object_new();
  json_object_set_string_member(shape, "type", "vector");
  json_object_set_member(shape, "vector", json_node_copy(n));
  Visual *v = visual_parse(shape, error);
  json_object_unref(shape);
  if (!v) {
    json_node_free(n);
    return NULL;
  }
  visual_unref(v);
  return n;
}
