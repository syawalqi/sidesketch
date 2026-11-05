#include "ld.h"
#include <cairo-svg.h>
#include <errno.h>
#include <glib/gstdio.h>
#include <stdio.h>
#include <zlib.h>

typedef struct {
  GByteArray *bytes;
  gboolean oversized;
} SvgClipboard;

static cairo_status_t svg_clipboard_write(void *closure,
                                          const unsigned char *data,
                                          unsigned int length) {
  SvgClipboard *out = closure;
  if (length > LD_MAX_CLIPBOARD - out->bytes->len) {
    out->oversized = TRUE;
    return CAIRO_STATUS_WRITE_ERROR;
  }
  g_byte_array_append(out->bytes, data, length);
  return CAIRO_STATUS_SUCCESS;
}

/* The caller supplies a detached selection in stacking order. Measure one
 * object's actual paint at a time: glyph bearings, wide arrowheads and vector
 * ink need not fit its layout box. Never retain a recording of the whole scene.
 */
GBytes *export_svg_clipboard(Doc *selection, GError **error) {
  if (!selection || !selection->shapes || !selection->shapes->len) {
    fail(error, "Select objects before copying as SVG.");
    return NULL;
  }
  double left = G_MAXDOUBLE, top = G_MAXDOUBLE, right = -G_MAXDOUBLE,
         bottom = -G_MAXDOUBLE;
  for (guint i = 0; i < selection->shapes->len; i++) {
    cairo_surface_t *ink =
        cairo_recording_surface_create(CAIRO_CONTENT_COLOR_ALPHA, NULL);
    cairo_t *cr = cairo_create(ink);
    render_background(cr, "#ffffff");
    draw_shape(cr, selection, selection->shapes->pdata[i]);
    cairo_status_t status = cairo_status(cr);
    cairo_destroy(cr);
    double x, y, w, h;
    cairo_recording_surface_ink_extents(ink, &x, &y, &w, &h);
    if (status == CAIRO_STATUS_SUCCESS)
      status = cairo_surface_status(ink);
    cairo_surface_destroy(ink);
    if (status != CAIRO_STATUS_SUCCESS || !isfinite(x + y + w + h)) {
      fail(error, "Cannot measure SVG selection.");
      return NULL;
    }
    if (w > 0 && h > 0) {
      left = MIN(left, x);
      top = MIN(top, y);
      right = MAX(right, x + w);
      bottom = MAX(bottom, y + h);
    }
  }
  if (left == G_MAXDOUBLE) {
    fail(error, "The selection has no visible artwork to copy.");
    return NULL;
  }
  left -= 2;
  top -= 2;
  double width = right - left + 2, height = bottom - top + 2;
  SvgClipboard out = {.bytes = g_byte_array_new()};
  cairo_surface_t *svg = cairo_svg_surface_create_for_stream(
      svg_clipboard_write, &out, width, height);
  cairo_svg_surface_restrict_to_version(svg, CAIRO_SVG_VERSION_1_1);
  cairo_svg_surface_set_document_unit(svg, CAIRO_SVG_UNIT_PX);
  cairo_t *cr = cairo_create(svg);
  render_background(cr, "#ffffff");
  cairo_translate(cr, -left, -top);
  for (guint i = 0; i < selection->shapes->len; i++)
    draw_shape(cr, selection, selection->shapes->pdata[i]);
  cairo_status_t status = cairo_status(cr);
  cairo_destroy(cr);
  cairo_surface_finish(svg);
  if (status == CAIRO_STATUS_SUCCESS)
    status = cairo_surface_status(svg);
  cairo_surface_destroy(svg);
  if (status != CAIRO_STATUS_SUCCESS) {
    fail(error, "%s",
         out.oversized
             ? "SVG exceeds the 4 MiB clipboard limit; select fewer objects."
             : "Could not render the SVG selection.");
    g_byte_array_unref(out.bytes);
    return NULL;
  }
  /* Color bitmap fonts or future surface paints may make Cairo fall back to
   * raster images/patterns. Do not silently turn vector-copy into image-copy.
   * Figma also drops SVG patterns and markers on import. */
  const char *data = (const char *)out.bytes->data;
  if (g_strstr_len(data, out.bytes->len, "<image") ||
      g_strstr_len(data, out.bytes->len, "<pattern") ||
      g_strstr_len(data, out.bytes->len, "<marker")) {
    fail(error, "This selection needs an SVG image/pattern fallback; try a "
                "different font or selection.");
    g_byte_array_unref(out.bytes);
    return NULL;
  }
  return g_byte_array_free_to_bytes(out.bytes);
}

static void paint_export(cairo_t *c, Doc *d, ExportOptions *o, double x,
                         double y, double w, double h) {
  double title = o->title && *o->title ? 32 : 0,
         legend = o->legend && *o->legend ? 28 : 0, total = h + title + legend;
  const char *background = o->background ? o->background : "canvas";
  const char *color =
      o->theme && !strcmp(o->theme, "light") ? "#ffffff" : "#191e26";
  if (strcmp(background, "canvas") && strcmp(background, "transparent"))
    color = background;
  GdkRGBA bg;
  if (!gdk_rgba_parse(&bg, color))
    gdk_rgba_parse(&bg, "#191e26");
  render_background(c, color);
  if (strcmp(background, "transparent")) {
    cairo_set_source_rgb(c, bg.red, bg.green, bg.blue);
    cairo_paint(c);
  }
  if (o->frame) {
    cairo_set_source_rgb(c, .4, .5, .6);
    cairo_set_line_width(c, 1);
    cairo_rectangle(c, 8, 8, w - 16, total - 16);
    cairo_stroke(c);
  }
  const char *labels[] = {o->title, o->legend};
  for (int i = 0; i < 2; i++)
    if (labels[i] && *labels[i]) {
      PangoLayout *l = canvas_text_layout(c);
      pango_layout_set_text(l, labels[i], -1);
      pango_layout_set_width(l, MAX(1, w - 48) * PANGO_SCALE);
      pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
      cairo_set_source_rgb(c, bg.red > .5 ? .1 : .94, bg.red > .5 ? .1 : .95,
                           bg.red > .5 ? .1 : .97);
      cairo_move_to(c, 24, i ? total - legend : 8);
      pango_cairo_show_layout(c, l);
      g_object_unref(l);
    }
  cairo_rectangle(c, 0, title, w, h);
  cairo_clip(c);
  cairo_translate(c, -x, -y + title);
  draw_document(c, d);
}
void export_draw_preview(cairo_t *c, Doc *d, ExportOptions *o, double width,
                         double height) {
  double x, y, w, h;
  doc_bounds(d, &x, &y, &w, &h);
  if (o->region) {
    x = o->x;
    y = o->y;
    w = o->w;
    h = o->h;
  }
  double total = h + 48 + (o->title && *o->title ? 32 : 0) +
                 (o->legend && *o->legend ? 28 : 0);
  double z = MIN(MAX(1, width - 16) / (w + 48), MAX(1, height - 16) / total);
  cairo_save(c);
  cairo_set_source_rgb(c, .8, .8, .8);
  cairo_paint(c);
  cairo_translate(c, (width - (w + 48) * z) / 2, (height - total * z) / 2);
  cairo_scale(c, z, z);
  paint_export(c, d, o, x - 24, y - 24, w + 48, h + 48);
  cairo_restore(c);
}
gboolean export_png_size(const char *path, guint32 *width, guint32 *height) {
  FILE *file = fopen(path, "rb");
  if (!file)
    return FALSE;
  guint8 header[24];
  gboolean ok = fread(header, 1, 24, file) == 24;
  fclose(file);
  if (!ok || memcmp(header, "\211PNG\r\n\032\n", 8))
    return FALSE;
  guint32 w, h;
  memcpy(&w, header + 16, 4);
  memcpy(&h, header + 20, 4);
  *width = GUINT32_FROM_BE(w);
  *height = GUINT32_FROM_BE(h);
  return TRUE;
}

static gboolean png_chunk(FILE *file, const char *type, const guint8 *data,
                          guint32 length) {
  guint32 size = GUINT32_TO_BE(length);
  uLong crc = crc32(0, (const Bytef *)type, 4);
  if (length)
    crc = crc32(crc, data, length);
  guint32 checksum = GUINT32_TO_BE((guint32)crc);
  return fwrite(&size, 1, 4, file) == 4 && fwrite(type, 1, 4, file) == 4 &&
         (!length || fwrite(data, 1, length, file) == length) &&
         fwrite(&checksum, 1, 4, file) == 4;
}
static gboolean png_deflate(FILE *file, z_stream *stream, guint8 *data,
                            guint length, int mode) {
  guint8 output[16384];
  stream->next_in = data;
  stream->avail_in = length;
  int status;
  do {
    stream->next_out = output;
    stream->avail_out = sizeof(output);
    status = deflate(stream, mode);
    if (status == Z_BUF_ERROR && !stream->avail_in && mode == Z_NO_FLUSH)
      return TRUE;
    if (status != Z_OK && status != Z_STREAM_END)
      return FALSE;
    guint count = sizeof(output) - stream->avail_out;
    if (count && !png_chunk(file, "IDAT", output, count))
      return FALSE;
  } while (stream->avail_in || stream->avail_out == 0 ||
           (mode == Z_FINISH && status != Z_STREAM_END));
  return TRUE;
}
/* Cairo renders a bounded strip. The existing zlib library streams PNG rows;
 * neither transparent nor opaque exports need a full-document bitmap. */
static gboolean png_stream(Doc *d, const char *path, ExportOptions *o, double x,
                           double y, double w, double h, double scale, int pw,
                           int ph, GError **error) {
  if (pw < 1 || ph < 1 || pw > 16384 || ph > 16384)
    return fail(error, "Invalid PNG dimensions");
  FILE *file = fopen(path, "wb");
  if (!file)
    return fail(error, "Cannot create PNG: %s", g_strerror(errno));
  guint8 header[13] = {0};
  guint32 width = GUINT32_TO_BE(pw), height = GUINT32_TO_BE(ph);
  memcpy(header, &width, 4);
  memcpy(header + 4, &height, 4);
  header[8] = 8;
  header[9] = 6;
  gboolean ok = fwrite("\211PNG\r\n\032\n", 1, 8, file) == 8 &&
                png_chunk(file, "IHDR", header, 13);
  z_stream stream = {0};
  gboolean initialized = deflateInit(&stream, Z_DEFAULT_COMPRESSION) == Z_OK;
  ok = ok && initialized;
  guint length = pw * 4;
  guint8 *previous = g_malloc0(length), *row = g_malloc0(length),
         *filtered = g_malloc(length + 1);
  cairo_surface_t *surface =
      cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pw, MIN(64, ph));
  if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS)
    ok = FALSE;
  render_layout_cache_begin();
  for (int top = 0; ok && top < ph; top += 64) {
    cairo_t *c = cairo_create(surface);
    cairo_set_operator(c, CAIRO_OPERATOR_CLEAR);
    cairo_paint(c);
    cairo_set_operator(c, CAIRO_OPERATOR_OVER);
    cairo_translate(c, 0, -top);
    cairo_scale(c, scale, scale);
    paint_export(c, d, o, x, y, w, h);
    if (cairo_status(c) != CAIRO_STATUS_SUCCESS)
      ok = FALSE;
    cairo_destroy(c);
    cairo_surface_flush(surface);
    guint8 *pixels = cairo_image_surface_get_data(surface);
    int stride = cairo_image_surface_get_stride(surface);
    for (int line = 0; ok && line < MIN(64, ph - top); line++) {
      for (int column = 0; column < pw; column++) {
        guint32 pixel;
        memcpy(&pixel, pixels + line * stride + column * 4, 4);
        guint alpha = pixel >> 24, red = (pixel >> 16) & 255,
              green = (pixel >> 8) & 255, blue = pixel & 255;
        row[column * 4] = alpha ? MIN(255, (red * 255 + alpha / 2) / alpha) : 0;
        row[column * 4 + 1] =
            alpha ? MIN(255, (green * 255 + alpha / 2) / alpha) : 0;
        row[column * 4 + 2] =
            alpha ? MIN(255, (blue * 255 + alpha / 2) / alpha) : 0;
        row[column * 4 + 3] = alpha;
      }
      filtered[0] = 2; /* PNG Up filter, including across strip boundaries. */
      for (guint i = 0; i < length; i++)
        filtered[i + 1] = row[i] - previous[i];
      ok = png_deflate(file, &stream, filtered, length + 1, Z_NO_FLUSH);
      guint8 *swap = previous;
      previous = row;
      row = swap;
    }
  }
  if (ok)
    ok = png_deflate(file, &stream, NULL, 0, Z_FINISH) &&
         png_chunk(file, "IEND", NULL, 0);
  if (initialized)
    deflateEnd(&stream);
  cairo_surface_destroy(surface);
  render_layout_cache_end();
  g_free(previous);
  g_free(row);
  g_free(filtered);
  if (fclose(file))
    ok = FALSE;
  if (!ok)
    fail(error, "PNG export failed");
  return ok;
}
static gboolean region_valid(const ExportOptions *o) {
  return !o || !o->region ||
         (isfinite(o->x) && isfinite(o->y) && isfinite(o->w) &&
          isfinite(o->h) && fabs(o->x) <= 1000000 && fabs(o->y) <= 1000000 &&
          o->w > 0 && o->h > 0 && o->w <= 2000000 && o->h <= 2000000);
}
gboolean export_image_options(Doc *d, const char *path, ExportOptions *o,
                              GError **error) {
  const char *format = o->format ? o->format : "png";
  if ((o->title && strlen(o->title) > 256) ||
      (o->legend && strlen(o->legend) > 512))
    return fail(error, "Export title/legend too long");
  if (!region_valid(o))
    return fail(error, "Invalid export region");
  if (o->theme && strcmp(o->theme, "light") && strcmp(o->theme, "dark"))
    return fail(error, "Theme must be dark or light");
  if (strcmp(format, "svg") && strcmp(format, "png"))
    return fail(error, "Image format must be svg or png");
  char *canonical = g_canonicalize_filename(path, NULL),
       *document = d->path ? g_canonicalize_filename(d->path, NULL) : NULL;
  gboolean same = document && !strcmp(canonical, document);
  g_free(canonical);
  g_free(document);
  if (same)
    return fail(error, "Export must not overwrite the editable drawing");
  double x, y, w, h;
  doc_bounds(d, &x, &y, &w, &h);
  if (o->region) {
    x = o->x;
    y = o->y;
    w = o->w;
    h = o->h;
  }
  if (!isfinite(x) || !isfinite(y) || !isfinite(w) || !isfinite(h) || w <= 0 ||
      h <= 0)
    return fail(error, "Invalid export region");
  double title = o->title && *o->title ? 32 : 0,
         legend = o->legend && *o->legend ? 28 : 0;
  x -= 24;
  y -= 24;
  w += 48;
  h += 48;
  double total = h + title + legend, scale = o->scale ? o->scale : 1;
  if (scale < 1 || scale > 2)
    return fail(error, "Scale must be 1 or 2");
  int max_pixels = o->max_pixels > 0 ? MIN(o->max_pixels, 24000000) : 24000000;
  if (!strcmp(format, "png"))
    scale = MIN(scale, MIN(sqrt(max_pixels / (w * total)),
                           MIN(16384 / w, 16384 / total)));
  int pw = MAX(1, (int)floor(w * scale)),
      ph = MAX(1, (int)floor(total * scale));
  if ((guint64)pw * ph > (guint)max_pixels && !strcmp(format, "png"))
    return fail(error, "Raster allocation limit exceeded");
  const char *background = o->background ? o->background : "canvas";
  const char *color =
      !strcmp(o->theme ? o->theme : "dark", "light") ? "#ffffff" : "#191e26";
  if (strcmp(background, "canvas") && strcmp(background, "transparent"))
    color = background;
  GdkRGBA bg;
  if (!gdk_rgba_parse(&bg, color))
    return fail(error, "Invalid export background");
  char *tmp = g_strconcat(path, ".tmp", NULL);
  if (!strcmp(format, "png")) {
    gboolean ok = png_stream(d, tmp, o, x, y, w, h, scale, pw, ph, error);
    if (ok && g_rename(tmp, path) < 0)
      ok = fail(error, "Cannot save export: %s", g_strerror(errno));
    if (!ok)
      g_unlink(tmp);
    g_free(tmp);
    return ok;
  }
  cairo_surface_t *surface =
      !strcmp(format, "svg")
          ? cairo_svg_surface_create(tmp, w, total)
          : cairo_image_surface_create(CAIRO_FORMAT_ARGB32, pw, ph);
  cairo_t *c = cairo_create(surface);
  if (strcmp(format, "svg"))
    cairo_scale(c, scale, scale);
  paint_export(c, d, o, x, y, w, h);
  cairo_destroy(c);
  cairo_status_t status = cairo_surface_status(surface);
  if (!strcmp(format, "png") && status == CAIRO_STATUS_SUCCESS)
    status = cairo_surface_write_to_png(surface, tmp);
  cairo_surface_finish(surface);
  if (status == CAIRO_STATUS_SUCCESS)
    status = cairo_surface_status(surface);
  cairo_surface_destroy(surface);
  gboolean ok = status == CAIRO_STATUS_SUCCESS;
  if (!ok)
    fail(error, "Export failed: %s", cairo_status_to_string(status));
  else if (g_rename(tmp, path) < 0)
    ok = fail(error, "Cannot save export: %s", g_strerror(errno));
  if (!ok)
    g_unlink(tmp);
  g_free(tmp);
  return ok;
}
gboolean export_image(Doc *d, const char *path, const char *format, int scale,
                      gboolean bg, GError **error) {
  /* Keep the legacy API's strict allocation rejection for callers that request
   * it. */
  if (scale < 1 || scale > 2)
    return fail(error, "Scale must be 1 or 2");
  double x, y, w, h;
  doc_bounds(d, &x, &y, &w, &h);
  if (!strcmp(format, "png") &&
      ((w + 48) * scale > 16384 || (h + 48) * scale > 16384 ||
       (w + 48) * (h + 48) * scale * scale > 24000000))
    return fail(error, "Export is too large (maximum 24 megapixels)");
  ExportOptions o = {.format = format,
                     .scale = scale,
                     .background = bg ? "canvas" : "transparent"};
  return export_image_options(d, path, &o, error);
}
typedef struct {
  gunichar ch;
  unsigned char mask;
} Cell;
typedef struct {
  Cell *cells;
  int w, h;
  double x, y, sx, sy;
  gboolean unicode;
} TextGrid;
static void cell(TextGrid *g, int x, int y, gunichar ch, int mask) {
  if (x < 0 || y < 0 || x >= g->w || y >= g->h)
    return;
  Cell *c = &g->cells[y * g->w + x];
  if (mask) {
    c->mask |= mask;
    if (!c->ch || c->ch == '-' || c->ch == '|' || c->ch == '+')
      c->ch = 0;
  } else {
    c->ch = ch;
    c->mask = 0;
  }
}
static void segment(TextGrid *g, double ax, double ay, double bx, double by) {
  double dxw = bx - ax, dyw = by - ay, lo = 0, hi = 1;
  double p[] = {-dxw, dxw, -dyw, dyw};
  double q[] = {ax - g->x, g->x + (g->w - 1) * g->sx - ax, ay - g->y,
                g->y + (g->h - 1) * g->sy - ay};
  for (int i = 0; i < 4; i++) {
    if (fabs(p[i]) < 1e-12) {
      if (q[i] < 0)
        return;
      continue;
    }
    double t = q[i] / p[i];
    if (p[i] < 0)
      lo = MAX(lo, t);
    else
      hi = MIN(hi, t);
    if (lo > hi)
      return;
  }
  bx = ax + hi * dxw;
  by = ay + hi * dyw;
  ax += lo * dxw;
  ay += lo * dyw;
  int x0 = lround((ax - g->x) / g->sx), y0 = lround((ay - g->y) / g->sy),
      x1 = lround((bx - g->x) / g->sx), y1 = lround((by - g->y) / g->sy);
  int dx = abs(x1 - x0), dy = abs(y1 - y0), steps = MAX(dx, dy);
  if (!steps) {
    cell(g, x0, y0, 'o', 0);
    return;
  }
  for (int i = 0; i <= steps; i++) {
    int x = lround(x0 + (x1 - x0) * (double)i / steps),
        y = lround(y0 + (y1 - y0) * (double)i / steps);
    if (y0 == y1)
      cell(g, x, y, 0, 10);
    else if (x0 == x1)
      cell(g, x, y, 0, 5);
    else
      cell(g, x, y, (x1 - x0) * (y1 - y0) > 0 ? '\\' : '/', 0);
  }
}
static void poly(TextGrid *g, Point *p, int n, gboolean close) {
  for (int i = 1; i < n; i++)
    segment(g, p[i - 1].x, p[i - 1].y, p[i].x, p[i].y);
  if (close)
    segment(g, p[n - 1].x, p[n - 1].y, p[0].x, p[0].y);
}
static void label(TextGrid *g, Shape *s) {
  if (!*s->label)
    return;
  gchar **lines = g_strsplit(s->label, "\n", -1);
  int rows = g_strv_length(lines);
  gboolean standalone = !strcmp(s->type, "text");
  int y = lround((s->y + (standalone ? 0 : s->h / 2) - g->y) / g->sy) -
          (standalone ? 0 : rows / 2);
  for (int r = 0; lines[r]; r++) {
    int width = 0;
    for (const char *p = lines[r]; *p; p = g_utf8_next_char(p)) {
      gunichar ch = g_utf8_get_char(p);
      if (!g_unichar_combining_class(ch))
        width += g_unichar_iswide(ch) ? 2 : 1;
    }
    int x = lround((s->x + (standalone ? 0 : s->w / 2) - g->x) / g->sx) -
            (standalone ? 0 : width / 2);
    for (const char *p = lines[r]; *p; p = g_utf8_next_char(p)) {
      gunichar ch = g_utf8_get_char(p);
      if (g_unichar_combining_class(ch))
        continue;
      if (g_unichar_iscntrl(ch))
        ch = ' ';
      cell(g, x++, y + r, ch, 0);
      if (g_unichar_iswide(ch))
        cell(g, x++, y + r, 0xFFFF, 0);
    }
  }
  g_strfreev(lines);
}
char *export_text_region(Doc *d, int columns, gboolean unicode,
                         const char *wrapper, gboolean fenced,
                         const ExportOptions *options, GError **error) {
  if (!region_valid(options)) {
    fail(error, "Invalid text export region");
    return NULL;
  }
  if (columns < 40 || columns > 240) {
    fail(error, "Text width must be 40–240 columns");
    return NULL;
  }
  if (!d->shapes->len)
    return g_strdup("");
  double x, y, w, h;
  doc_bounds(d, &x, &y, &w, &h);
  if (options && options->region) {
    x = options->x;
    y = options->y;
    w = options->w;
    h = options->h;
  }
  if (!isfinite(x) || !isfinite(y) || !isfinite(w) || !isfinite(h) || w <= 0 ||
      h <= 0) {
    fail(error, "Invalid text export region");
    return NULL;
  }

  TextGrid g = {0};
  g.w = columns;
  g.sx = MAX(.1, w / (columns - 5));
  g.sy = g.sx * 2;
  g.x = x - g.sx * 2;
  g.y = y - g.sy;
  g.h = ceil(h / g.sy) + 4;
  g.unicode = unicode;
  if (g.h > 1000000 / g.w) {
    fail(error, "Text export exceeds one million cells; use fewer columns or a "
                "smaller drawing");
    return NULL;
  }
  g.cells = g_new0(Cell, g.w * g.h);
  for (guint i = 0; i < d->shapes->len; i++) {
    Shape *s = g_ptr_array_index(d->shapes, i);
    double l = s->x, t = s->y, r = l + s->w, b = t + s->h;
    if (!strcmp(s->type, "text"))
      continue;
    if (!strcmp(s->type, "line") || !strcmp(s->type, "arrow")) {
      Point a, z;
      shape_endpoints(d, s, &a, &z);
      Point pts[] = {a, {(a.x + z.x) / 2, a.y}, {(a.x + z.x) / 2, z.y}, z};
      if (s->elbow)
        poly(&g, pts, 4, FALSE);
      else
        segment(&g, a.x, a.y, z.x, z.y);
      if (!strcmp(s->type, "arrow")) {
        double dx = z.x - a.x, dy = z.y - a.y;
        gunichar ch = fabs(dx) > fabs(dy) ? (dx > 0 ? (unicode ? 0x25BA : '>')
                                                    : (unicode ? 0x25C4 : '<'))
                                          : (dy > 0 ? (unicode ? 0x25BC : 'v')
                                                    : (unicode ? 0x25B2 : '^'));
        cell(&g, lround((z.x - g.x) / g.sx), lround((z.y - g.y) / g.sy), ch, 0);
      }
    } else if (!strcmp(s->type, "pen")) {
      for (guint k = 1; k < s->points->len; k++) {
        Point a = g_array_index(s->points, Point, k - 1),
              z = g_array_index(s->points, Point, k);
        segment(&g, a.x, a.y, z.x, z.y);
      }
    } else if (!strcmp(s->type, "ellipse")) {
      Point p[65];
      for (int k = 0; k <= 64; k++)
        p[k] = (Point){l + s->w / 2 + cos(k * 2 * G_PI / 64) * s->w / 2,
                       t + s->h / 2 + sin(k * 2 * G_PI / 64) * s->h / 2};
      poly(&g, p, 65, FALSE);
    } else if (!strcmp(s->type, "triangle")) {
      Point p[] = {{(l + r) / 2, t}, {r, b}, {l, b}};
      poly(&g, p, 3, TRUE);
    } else if (!strcmp(s->type, "diamond")) {
      Point p[] = {{(l + r) / 2, t},
                   {r, (t + b) / 2},
                   {(l + r) / 2, b},
                   {l, (t + b) / 2}};
      poly(&g, p, 4, TRUE);
    } else if (!strcmp(s->type, "hexagon")) {
      Point p[] = {{l + s->w * .25, t}, {l + s->w * .75, t}, {r, (t + b) / 2},
                   {l + s->w * .75, b}, {l + s->w * .25, b}, {l, (t + b) / 2}};
      poly(&g, p, 6, TRUE);
    } else {
      int x0 = lround((l - g.x) / g.sx), x1 = lround((r - g.x) / g.sx),
          y0 = lround((t - g.y) / g.sy), y1 = lround((b - g.y) / g.sy);
      for (int xx = MAX(0, x0 + 1); xx < MIN(g.w, x1); xx++) {
        cell(&g, xx, y0, 0, 10);
        cell(&g, xx, y1, 0, 10);
      }
      for (int yy = MAX(0, y0 + 1); yy < MIN(g.h, y1); yy++) {
        cell(&g, x0, yy, 0, 5);
        cell(&g, x1, yy, 0, 5);
      }
      cell(&g, x0, y0, 0, 6);
      cell(&g, x1, y0, 0, 12);
      cell(&g, x0, y1, 0, 3);
      cell(&g, x1, y1, 0, 9);
    }
  }
  for (guint i = 0; i < d->shapes->len; i++)
    label(&g, g_ptr_array_index(d->shapes, i));
  const gunichar masks[] = {0,      '|',    '-',    0x2514, '|', '|',
                            0x250C, 0x251C, '-',    0x2518, '-', 0x2534,
                            0x2510, 0x2524, 0x252C, 0x253C};
  GString *out = g_string_new(NULL);
  for (int yy = 0; yy < g.h; yy++) {
    GString *row = g_string_new(NULL);
    for (int xx = 0; xx < g.w; xx++) {
      Cell c = g.cells[yy * g.w + xx];
      gunichar ch = c.ch;
      if (ch == 0xFFFF)
        continue;
      if (!ch && c.mask) {
        ch = unicode ? masks[c.mask]
                     : (c.mask == 5    ? '|'
                        : c.mask == 10 ? '-'
                                       : '+');
        if (unicode && c.mask == 5)
          ch = 0x2502;
        if (unicode && c.mask == 10)
          ch = 0x2500;
      }
      g_string_append_unichar(row, ch ? ch : ' ');
    }
    while (row->len && row->str[row->len - 1] == ' ')
      g_string_truncate(row, row->len - 1);
    g_string_append(out, row->str);
    g_string_append_c(out, '\n');
    g_string_free(row, TRUE);
  }
  while (out->len && out->str[out->len - 1] == '\n')
    g_string_truncate(out, out->len - 1);
  g_free(g.cells);
  GString *wrapped = g_string_new(NULL);
  char **lines = g_strsplit(out->str, "\n", -1);
  const char *prefix = "";
  if (!strcmp(wrapper, "hash"))
    prefix = "# ";
  else if (!strcmp(wrapper, "slash"))
    prefix = "// ";
  else if (!strcmp(wrapper, "three-slashes"))
    prefix = "/// ";
  else if (!strcmp(wrapper, "dash"))
    prefix = "-- ";
  else if (!strcmp(wrapper, "apostrophe"))
    prefix = "' ";
  else if (!strcmp(wrapper, "semicolon"))
    prefix = "; ";
  else if (!strcmp(wrapper, "four-spaces"))
    prefix = "    ";
  else if (!strcmp(wrapper, "star-filled"))
    prefix = " * ";
  if (!strcmp(wrapper, "star") || !strcmp(wrapper, "star-filled"))
    g_string_append(wrapped, "/*\n");
  else if (!strcmp(wrapper, "triple-quotes"))
    g_string_append(wrapped, "\"\"\"\n");
  else if (!strcmp(wrapper, "backticks"))
    g_string_append(wrapped, "```\n");
  for (int i = 0; lines[i]; i++) {
    if (i)
      g_string_append_c(wrapped, '\n');
    g_string_append(wrapped, prefix);
    g_string_append(wrapped, lines[i]);
  }
  if (!strcmp(wrapper, "star") || !strcmp(wrapper, "star-filled"))
    g_string_append(wrapped, "\n */");
  else if (!strcmp(wrapper, "triple-quotes"))
    g_string_append(wrapped, "\n\"\"\"");
  else if (!strcmp(wrapper, "backticks"))
    g_string_append(wrapped, "\n```");
  g_strfreev(lines);
  g_string_free(out, TRUE);
  if (fenced) {
    int longest = 0, run = 0;
    for (const char *p = wrapped->str; *p; p++) {
      run = *p == '`' ? run + 1 : 0;
      longest = MAX(longest, run);
    }
    char *f = g_strnfill(MAX(3, longest + 1), '`');
    char *result = g_strdup_printf("%stext\n%s\n%s", f, wrapped->str, f);
    g_free(f);
    g_string_free(wrapped, TRUE);
    return result;
  }
  return g_string_free(wrapped, FALSE);
}

char *export_text(Doc *d, int columns, gboolean unicode, const char *wrapper,
                  gboolean fenced, GError **error) {
  return export_text_region(d, columns, unicode, wrapper, fenced, NULL, error);
}
