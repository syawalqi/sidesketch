#include <gtk/gtk.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
static void paint(GtkDrawingArea *area, cairo_t *c, int width, int height,
                  gpointer unused) {
  (void)area;
  (void)unused;
  cairo_set_source_rgb(c, .098, .118, .149);
  cairo_paint(c);
  cairo_set_source_rgba(c, .5, .6, .7, .16);
  for (int y = 12; y < height; y += 24)
    for (int x = 12; x < width; x += 24) {
      cairo_arc(c, x, y, .8, 0, 6.283185);
      cairo_fill(c);
    }
  cairo_set_source_rgb(c, .145, .173, .216);
  cairo_rectangle(c, 150, 20, width - 300, 70);
  cairo_fill(c);
  cairo_set_source_rgb(c, .51, .73, 1);
  cairo_set_line_width(c, 2);
  cairo_arc(c, width * .4, height * .5, 80, 0, 6.283185);
  cairo_stroke(c);
  cairo_rectangle(c, width * .65, height * .4, 200, 130);
  cairo_stroke(c);
  PangoLayout *layout = pango_cairo_create_layout(c);
  pango_layout_set_text(
      layout,
      "SideSketch   Select   Rectangle   Circle   Arrow   Text   Export",
      -1);
  cairo_move_to(c, 175, 45);
  pango_cairo_show_layout(c, layout);
  g_object_unref(layout);
}
static gboolean on_close_req(GtkWindow *w, gpointer data) {
  (void)w;
  GMainLoop *loop = data;
  g_main_loop_quit(loop);
  return FALSE;
}
int main(int argc, char **argv) {
  (void)argc;
  (void)argv;
  gtk_init();
  GMainLoop *loop = g_main_loop_new(NULL, FALSE);
  GtkWidget *window = gtk_window_new(),
            *area = gtk_drawing_area_new();
  gtk_window_set_title(GTK_WINDOW(window),
                       "SideSketch — resource prototype");
  gtk_window_set_default_size(GTK_WINDOW(window), 1280, 800);
  gtk_window_set_child(GTK_WINDOW(window), area);
  gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(area), paint, NULL, NULL);
  g_signal_connect(window, "close-request", G_CALLBACK(on_close_req), loop);
  int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  gtk_window_present(GTK_WINDOW(window));
  g_main_loop_run(loop);
  g_main_loop_unref(loop);
  close(fd);
  return 0;
}
