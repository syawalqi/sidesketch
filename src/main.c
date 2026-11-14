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
    Doc view = {0};
    Doc *render = d;
    if (ok && id) {
      view = doc_export_view(d, id, NULL);
      render = &view;
      if (!view.shapes->len)
        ok = fail(&error, "Object not found: %s", id);
      Shape *frame = doc_find(d, id);
      if (shape_is_frame(frame) && !options.region) {
        options.region = TRUE;
        options.x = frame->x;
        options.y = frame->y;
        options.w = frame->w;
        options.h = frame->h;
      }
    }
    if (ok && !strcmp(options.format, "text")) {
      char *text = export_text_region(render, columns, unicode, wrapper, fenced,
                                      &options, &error);
      ok =
          text && file_write_contents(out, d->path, text, strlen(text), &error);
      g_free(text);
    } else if (ok)
      ok = export_image_options(render, out, &options, &error);
    if (ok && !strcmp(options.format, "png")) {
      guint32 width, height;
      if (export_png_size(out, &width, &height))
        g_print("Exported %u × %u pixels\n", width, height);
    }
    if (!ok)
      g_printerr("%s\n", error ? error->message : "Export failed");
    g_clear_error(&error);
    if (view.shapes)
      g_ptr_array_unref(view.shapes);
    doc_free(d);
    return ok ? 0 : 1;
  invalid:
    g_printerr("Invalid export arguments; use sidesketch export --help\n");
    return 2;
  }

  const char *cli_renderer = NULL;
  GPtrArray *rem = g_ptr_array_new();
  g_ptr_array_add(rem, argv[0]);
  for (int i = 1; i < argc; i++) {
    const char *arg = argv[i];
    if (!strcmp(arg, "--renderer")) {
      g_printerr("Missing value for --renderer (expected auto, vulkan, opengl, "
                 "or cairo)\n");
      g_ptr_array_unref(rem);
      return 2;
    }
    if (g_str_has_prefix(arg, "--renderer=")) {
      const char *val = arg + strlen("--renderer=");
      if (strcmp(val, "auto") && strcmp(val, "vulkan") &&
          strcmp(val, "opengl") && strcmp(val, "cairo")) {
        g_printerr("Invalid --renderer value '%s' (expected auto, vulkan, "
                   "opengl, or cairo)\n",
                   val);
        g_ptr_array_unref(rem);
        return 2;
      }
      cli_renderer = val;
      continue;
    }
    g_ptr_array_add(rem, argv[i]);
  }
  int rargc = (int)rem->len;
  g_ptr_array_add(rem, NULL);
  char **rargv = (char **)rem->pdata;

  int rc = 0;
  if (rargc > 1 && !strcmp(rargv[1], "--version")) {
    puts(LD_VERSION);
  } else if (rargc > 1 && (!strcmp(rargv[1], "--help") || !strcmp(rargv[1], "-h"))) {
    puts("SideSketch " LD_VERSION "\n"
         "Usage: sidesketch [--renderer=auto|vulkan|opengl|cairo] "
         "[drawing.ldv.json]\n"
         "  sidesketch [--renderer=auto|vulkan|opengl|cairo] --new [NAME]\n"
         "  sidesketch mcp\n"
         "  sidesketch bridge COMMAND --help\n  sidesketch export FILE "
         "--output FILE [OPTIONS]\n"
         "Export options: --format svg|png|text --background "
         "canvas|transparent|HEX\n"
         "  --theme dark|light --scale 1|2 --region X Y W H --id ID\n"
         "  --title TEXT --legend TEXT --frame --columns 40..240 --ascii "
         "--fenced --wrapper NAME");
  } else if (rargc > 1 && !strcmp(rargv[1], "--new")) {
    if (rargc > 3 || (rargc == 3 && (!*rargv[2] || strlen(rargv[2]) > 4096)))
      rc = 2;
    else {
      app_set_cli_renderer(cli_renderer);
      rc = app_new(1, rargv, rargc == 3 ? rargv[2] : "Untitled");
    }
  } else if (rargc > 1 && !strcmp(rargv[1], "--open-existing")) {
    if (rargc != 3 || !g_path_is_absolute(rargv[2]))
      rc = 2;
    else {
      app_set_cli_renderer(cli_renderer);
      rc = app_open_existing(1, rargv, rargv[2]);
    }
  } else if (rargc > 2) {
    g_printerr("Unexpected argument: %s\n", rargv[2]);
    rc = 2;
  } else {
    app_set_cli_renderer(cli_renderer);
    rc = app_run(1, rargv, rargc > 1 ? rargv[1] : NULL);
  }
  g_ptr_array_unref(rem);
  return rc;
}
