/* Optional benchmark: direct spatial drawing versus interactive raster tiles.
 * Always uses an isolated input copy. */
#include "ld.h"
#include <glib/gstdio.h>
#include <time.h>
#include <unistd.h>
static double now(void) { return g_get_monotonic_time() / 1000.; }
static double cpu(void) {
  struct timespec t;
  clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
  return t.tv_sec * 1000. + t.tv_nsec / 1e6;
}
static int compare(const void *a, const void *b) {
  double x = *(double *)a, y = *(double *)b;
  return (x > y) - (x < y);
}
static double p95(double *values, int count) {
  qsort(values, count, sizeof(double), compare);
  return values[(count * 95 - 1) / 100];
}
static void frame(SceneCache *cache, cairo_t *c, Doc *d, int w, int h,
                  double zoom, double px, double py, gboolean raster,
                  gboolean approximate, GHashTable *hidden) {
  if (raster)
    scene_cache_paint(cache, c, d, hidden, zoom, px, py, w, h, approximate,
                      TRUE);
  else {
    cairo_set_source_rgb(c, 25 / 255., 30 / 255., 38 / 255.);
    cairo_paint(c);
    scene_cache_grid(cache, c, w, h, zoom, px, py);
    cairo_save(c);
    cairo_translate(c, px, py);
    cairo_scale(c, zoom, zoom);
    scene_cache_draw(cache, c, d, hidden);
    cairo_restore(c);
  }
}
int main(int argc, char **argv) {
  if (argc != 2) {
    g_printerr("Usage: %s DRAWING\n", argv[0]);
    return 2;
  }
  char *data = NULL, *path = NULL;
  gsize length;
  GError *error = NULL;
  g_assert_true(g_file_get_contents(argv[1], &data, &length, &error));
  int fd = g_file_open_tmp("ss-fullscreen-XXXXXX", &path, &error);
  g_assert_cmpint(fd, >=, 0);
  close(fd);
  g_assert_true(g_file_set_contents(path, data, length, &error));
  g_free(data);
  Doc *d = doc_new("Fullscreen benchmark");
  g_assert_true(doc_load(d, path, &error));
  for (int scale = 1; scale <= 2; scale++)
    for (int size = 0; size < 2; size++)
      for (int z = 0; z < 2; z++)
        for (int raster = 0; raster <= 1; raster++)
          for (int motion = 0; motion < 3; motion++) {
            if (!raster && motion != 2)
              continue;
            int w = size ? 1536 : 764, h = size ? 864 : 751;
            double zoom = z ? .43383773466456316 : .1;
            double ox = z ? 10291.532362621145 : 5385.885370685925,
                   oy = z ? 7372.7023196963728 : 2281.321032449573;
            double px = -ox * zoom, py = -oy * zoom;
            SceneCache *cache = scene_cache_new();
            cairo_surface_t *image = cairo_image_surface_create(
                CAIRO_FORMAT_ARGB32, w * scale, h * scale);
            cairo_surface_set_device_scale(image, scale, scale);
            double frames[40], previews[48], grids[40];
            double dx = motion ? .8 : 2, dy = motion == 2 ? .6 : 0;
            double cold_start = now(), first = cold_start;
            cairo_t *c = cairo_create(image);
            frame(cache, c, d, w, h, zoom, px, py, raster, FALSE, NULL);
            cairo_destroy(c);
            first = now() - first;
            while (raster && scene_cache_warm(cache, d)) {
            }
            double ready = now() - cold_start;
            double started = cpu();
            for (int i = 0; i < 40; i++) {
              c = cairo_create(image);
              double t = now();
              frame(cache, c, d, w, h, zoom, px - i * dx, py - i * dy,
                    raster, TRUE, NULL);
              cairo_destroy(c);
              if (raster) {
                gboolean changed;
                scene_cache_step(cache, d, g_get_monotonic_time() + 4000, &changed);
              }
              frames[i] = now() - t;
            }
            double cpu_frame = (cpu() - started) / 40;
            for (int i = 0; i < 48; i++) {
              c = cairo_create(image);
              double t = now();
              double ratio = pow(1.008, i < 24 ? i : -(i - 24));
              double zx = w / 2. - (w / 2. - (px - 39 * dx)) * ratio,
                     zy = h / 2. - (h / 2. - (py - 39 * dy)) * ratio;
              frame(cache, c, d, w, h, zoom * ratio, zx, zy, raster, TRUE, NULL);
              cairo_destroy(c);
              if (raster) {
                gboolean changed;
                scene_cache_step(cache, d, g_get_monotonic_time() + 4000, &changed);
              }
              previews[i] = now() - t;
            }
            for (int i = 0; i < 40; i++) {
              c = cairo_create(image);
              double t = now();
              scene_cache_grid(cache, c, w, h, zoom, px - i * 2, py);
              grids[i] = now() - t;
              cairo_destroy(c);
            }
            g_print("{\"width\":%d,\"height\":%d,\"scale\":%d,\"zoom\":%g,"
                    "\"raster\":%s,\"pan_dx\":%g,\"pan_dy\":%g,"
                    "\"cold_paint_ms\":%.3f,\"cold_ready_ms\":%.3f,\"pan_p95_ms\":%.3f,\"zoom_"
                    "p95_ms\":%.3f,\"grid_p95_ms\":%.3f,\"cpu_ms_per_pan_frame\":"
                    "%.3f,\"raster_MiB\":%.3f}\n",
                    w, h, scale, zoom, raster ? "true" : "false", dx, dy, first, ready,
                    p95(frames, 40), p95(previews, 48), p95(grids, 40), cpu_frame,
                    scene_cache_bytes(cache) / 1048576.);
            scene_cache_free(cache);
            cairo_surface_destroy(image);
          }
  doc_free(d);
  g_unlink(path);
  char *lock = g_strconcat(path, ".lock", NULL);
  g_unlink(lock);
  g_free(lock);
  g_free(path);
}
