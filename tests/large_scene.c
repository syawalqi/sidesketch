/* Optional local benchmark. Always copies an input drawing; never edits it. */
#include "ld.h"
#include <glib/gstdio.h>
#include <unistd.h>
static double clock_ms(void) { return g_get_monotonic_time() / 1000.; }
static int compare_double(const void *a, const void *b) {
  double x = *(const double *)a, y = *(const double *)b;
  return (x > y) - (x < y);
}
static double p95(double *values, guint count) {
  qsort(values, count, sizeof(double), compare_double);
  return values[(count * 95 - 1) / 100];
}
int main(int argc, char **argv) {
  if (argc != 2) {
    g_printerr("Usage: %s DRAWING\n", argv[0]);
    return 2;
  }
  char *bytes = NULL, *path = NULL;
  gsize length;
  GError *error = NULL;
  g_assert_true(g_file_get_contents(argv[1], &bytes, &length, &error));
  int fd = g_file_open_tmp("sidesketch-large-XXXXXX", &path, &error);
  g_assert_cmpint(fd, >=, 0);
  close(fd);
  g_assert_true(g_file_set_contents(path, bytes, length, &error));
  g_free(bytes);
  Doc *d = doc_new("Benchmark");
  g_assert_true(doc_load(d, path, &error));
  SceneCache *cache = scene_cache_new();
  cairo_surface_t *surface =
      cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 764, 751);
  double frames[40], hits[40], edits[20];
  for (int i = 0; i < 44; i++) {
    cairo_t *c = cairo_create(surface);
    double start = clock_ms();
    scene_cache_paint(cache, c, d, NULL, .1, -5385.885370685925 * .1 - i * .5,
                      -2281.321032449573 * .1, 764, 751, TRUE, FALSE);
    double elapsed = clock_ms() - start;
    if (i >= 4)
      frames[i - 4] = elapsed;
    cairo_destroy(c);
    while (scene_cache_warm(cache, d)) {}
  }
  for (int i = 0; i < 40; i++) {
    double start = clock_ms();
    GPtrArray *near =
        scene_cache_query(cache, d, 5500 + i * 10, 2500, 120, 120);
    for (gint j = near->len - 1; j >= 0; j--)
      if (shape_hit(d, g_ptr_array_index(near, j), 5500 + i * 10, 2500, 60))
        break;
    hits[i] = clock_ms() - start;
    g_ptr_array_unref(near);
  }
  Shape *target = g_ptr_array_index(d->shapes, 0);
  char *id = g_strdup(target->id);
  /* Warm serialization separately: this cost belongs to initial cache fill. */
  char *snapshot = doc_serialize(d, &error);
  g_assert_nonnull(snapshot);
  g_free(snapshot);
  for (int i = 0; i < 20; i++) {
    char *command =
        g_strdup_printf("[{\"op\":\"move\",\"id\":\"%s\",\"dx\":1}]", id);
    JsonNode *n = json_parse(command, &error);
    double start = clock_ms();
    g_assert_true(doc_apply(d, json_node_get_array(n), "benchmark", &error));
    edits[i] = clock_ms() - start;
    json_node_free(n);
    g_free(command);
    cairo_t *c = cairo_create(surface);
    scene_cache_paint(cache, c, d, NULL, .1, -5385.885370685925 * .1,
                      -2281.321032449573 * .1, 764, 751, FALSE, FALSE);
    cairo_destroy(c);
    while (scene_cache_warm(cache, d)) {}
  }
  double start = clock_ms();
  snapshot = doc_serialize(d, &error);
  double serialize = clock_ms() - start;
  g_free(snapshot);
  g_print("{\"objects\":%u,\"redraw_p95_ms\":%.3f,\"hit_p95_ms\":%.3f,\"edit_"
          "p95_ms\":%.3f,\"serialize_ms\":%.3f}\n",
          d->shapes->len, p95(frames, 40), p95(hits, 40), p95(edits, 20),
          serialize);
  g_free(id);
  scene_cache_free(cache);
  cairo_surface_destroy(surface);
  doc_free(d);
  g_unlink(path);
  char *lock = g_strconcat(path, ".lock", NULL);
  g_unlink(lock);
  g_free(lock);
  g_free(path);
  return 0;
}
