#include "ld.h"
#include <stdio.h>
static gboolean number(const char *text, double *value) {
  char *end = NULL;
  *value = g_ascii_strtod(text, &end);
  return *text && !*end && isfinite(*value);
}
int main(int argc, char **argv) {
  g_set_prgname("sidesketch");
  g_set_application_name("SideSketch");
  if (argc > 1 && !strcmp(argv[1], "bridge"))
    return bridge_cli(argc - 2, argv + 2);
  if (argc > 1 && !strcmp(argv[1], "mcp")) {
    if (argc > 2) {
      if (!strcmp(argv[2], "--help")) {
        puts("sidesketch mcp — local MCP server over stdin/stdout; no GUI "
             "initialization");
        return 0;
      }
      return 2;
    }
    return mcp_run();
  }
  if (argc > 1 && !strcmp(argv[1], "--new")) {
    if (argc > 3 || (argc == 3 && (!*argv[2] || strlen(argv[2]) > 4096)))
      return 2;
    return app_new(1, argv, argc == 3 ? argv[2] : "Untitled");
  }
  /* Connector startup: stdout is a private, bounded readiness pipe. */
  if (argc > 1 && !strcmp(argv[1], "--open-existing")) {
    if (argc != 3 || !g_path_is_absolute(argv[2]))
      return 2;
    return app_open_existing(1, argv, argv[2]);
  }
  if (argc > 1 && !strcmp(argv[1], "--version")) {
    puts(LD_VERSION);
    return 0;
  }
  if (argc > 1 && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h"))) {
    puts("SideSketch " LD_VERSION "\nUsage: sidesketch [drawing.ldv.json]\n"
         "  sidesketch --new [NAME]\n  sidesketch mcp\n"
         "  sidesketch bridge COMMAND --help\n  sidesketch export FILE "
         "--output FILE [OPTIONS]\n"
         "Export options: --format svg|png|text --background "
         "canvas|transparent|HEX\n"
         "  --theme dark|light --scale 1|2 --region X Y W H --id ID\n"
         "  --title TEXT --legend TEXT --frame --columns 40..240 --ascii "
         "--fenced --wrapper NAME");
    return 0;
  }
  if (argc > 1 && !strcmp(argv[1], "export")) {
    if (argc < 3 || !strcmp(argv[2], "--help")) {
      puts("sidesketch export FILE --output FILE [--format svg|png|text]\n"
           "  --background canvas|transparent|HEX --theme dark|light --scale "
           "1|2\n"
           "  --region X Y W H --id ID --title TEXT --legend TEXT --frame\n"
           "  --columns 40..240 --ascii --fenced --wrapper NAME");
      return argc < 3 ? 2 : 0;
    }
    ExportOptions options = {
        .format = "svg", .background = "canvas", .theme = "dark", .scale = 1};
    const char *out = NULL, *wrapper = "none", *id = NULL;
    int columns = 100;
    gboolean unicode = TRUE, fenced = FALSE;
    for (int i = 3; i < argc; i++) {
      const char *arg = argv[i];
      if (!strcmp(arg, "--format") && i + 1 < argc)
        options.format = argv[++i];
      else if (!strcmp(arg, "--output") && i + 1 < argc)
        out = argv[++i];
      else if (!strcmp(arg, "--background") && i + 1 < argc)
        options.background = argv[++i];
      else if (!strcmp(arg, "--theme") && i + 1 < argc)
        options.theme = argv[++i];
      else if (!strcmp(arg, "--title") && i + 1 < argc)
        options.title = argv[++i];
      else if (!strcmp(arg, "--legend") && i + 1 < argc)
        options.legend = argv[++i];
      else if (!strcmp(arg, "--id") && i + 1 < argc)
        id = argv[++i];
      else if (!strcmp(arg, "--wrapper") && i + 1 < argc)
        wrapper = argv[++i];
      else if (!strcmp(arg, "--frame"))
        options.frame = TRUE;
      else if (!strcmp(arg, "--ascii"))
        unicode = FALSE;
      else if (!strcmp(arg, "--fenced"))
        fenced = TRUE;
      else if (!strcmp(arg, "--columns") && i + 1 < argc) {
        double n;
        if (!number(argv[++i], &n) || n < 40 || n > 240 || floor(n) != n)
          goto invalid;
        columns = n;
      } else if (!strcmp(arg, "--scale") && i + 1 < argc) {
        double n;
        if (!number(argv[++i], &n) || (n != 1 && n != 2))
          goto invalid;
        options.scale = n;
      } else if (!strcmp(arg, "--region") && i + 4 < argc) {
        options.region = TRUE;
        if (!number(argv[++i], &options.x) || !number(argv[++i], &options.y) ||
            !number(argv[++i], &options.w) || !number(argv[++i], &options.h) ||
            options.w <= 0 || options.h <= 0)
          goto invalid;
      } else
        goto invalid;
    }
    if (!out)
      goto invalid;
    Doc *d = doc_new("Export");
    GError *error = NULL;
    gboolean ok = doc_load(d, argv[2], &error);
    if (ok && id) {
      Shape *shape = doc_find(d, id);
      if (!shape)
        ok = fail(&error, "Object not found: %s", id);
      else {
        Shape *copy = shape_clone(shape);
        shape_detach_geometry(d, copy);
        shape_string_set(&copy->from, "");
        shape_string_set(&copy->to, "");
        g_ptr_array_set_size(d->shapes, 0);
        g_ptr_array_add(d->shapes, copy);
      }
    }
    if (ok) {
      char *a = g_canonicalize_filename(out, NULL),
           *b = g_canonicalize_filename(d->path, NULL);
      if (!strcmp(a, b))
        ok = fail(&error, "Export must not overwrite the editable drawing");
      g_free(a);
      g_free(b);
    }
    if (ok && !strcmp(options.format, "text")) {
      char *text = export_text_region(d, columns, unicode, wrapper, fenced,
                                      &options, &error);
      ok = text && g_file_set_contents(out, text, -1, &error);
      g_free(text);
    } else if (ok)
      ok = export_image_options(d, out, &options, &error);
    if (ok && !strcmp(options.format, "png")) {
      guint32 width, height;
      if (export_png_size(out, &width, &height))
        g_print("Exported %u × %u pixels\n", width, height);
    }
    if (!ok)
      g_printerr("%s\n", error ? error->message : "Export failed");
    g_clear_error(&error);
    doc_free(d);
    return ok ? 0 : 1;
  invalid:
    g_printerr("Invalid export arguments; use sidesketch export --help\n");
    return 2;
  }
  return app_run(argc, argv, argc > 1 ? argv[1] : NULL);
}
