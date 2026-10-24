/* Test-only allocator probe. Cache resets below diagnose font retention;
 * they are deliberately absent from the application. Input is copied first. */
#include "ld.h"
#include <dlfcn.h>
#include <glib/gstdio.h>
#include <malloc.h>
#include <unistd.h>
static void sample(const char *stage) {
  struct mallinfo2 m = mallinfo2();
  g_print("%s allocated=%.2f MiB heap_reserved=%.2f MiB\n", stage,
          (m.uordblks + m.hblkhd) / 1048576.,
          (m.arena + m.hblkhd) / 1048576.);
}
int main(int argc, char **argv) {
  if (argc != 2) {
    g_printerr("Usage: %s DRAWING\n", argv[0]);
    return 2;
  }
  char *data = NULL, *path = NULL;
  gsize length = 0;
  GError *error = NULL;
  g_assert_true(g_file_get_contents(argv[1], &data, &length, &error));
  int fd = g_file_open_tmp("ss-font-probe-XXXXXX", &path, &error);
  g_assert_cmpint(fd, >=, 0);
  close(fd);
  g_assert_true(g_file_set_contents(path, data, length, &error));
  g_free(data);
  Doc *d = doc_new("Probe");
  g_assert_true(doc_load(d, path, &error));
  sample("loaded");
  for (int round = 0; round < 3; round++) {
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1100, 715);
    for (int i = 0; i < 24; i++) {
      cairo_t *c = cairo_create(s);
      double z = .3 + i * .065;
      cairo_scale(c, z, z);
      cairo_translate(c, 400 - i * 25, 100 - i * 8);
      draw_document(c, d);
      cairo_destroy(c);
    }
    cairo_surface_destroy(s);
    sample("zoomed");
  }
  void (*clear)(void *) = dlsym(RTLD_DEFAULT, "pango_fc_font_map_cache_clear");
  if (!clear) {
    g_printerr("This diagnostic requires the loaded Fontconfig Pango backend.\n");
    return 2;
  }
  clear(pango_cairo_font_map_get_default());
  sample("fontmap cache cleared (diagnostic only)");
  pango_cairo_font_map_set_default(NULL);
  sample("fontmap released (diagnostic only)");
  doc_free(d);
  char *lock = g_strconcat(path, ".lock", NULL);
  g_unlink(lock);
  g_unlink(path);
  g_free(lock);
  g_free(path);
}
