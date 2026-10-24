#include <gtk/gtk.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
static gboolean paint(GtkWidget *w, cairo_t *c, gpointer unused) {
  (void)unused;
  int width = gtk_widget_get_allocated_width(w),
      height = gtk_widget_get_allocated_height(w);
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
  return FALSE;
}
int main(int argc, char **argv) {
  gtk_init(&argc, &argv);
  GtkWidget *window = gtk_window_new(GTK_WINDOW_TOPLEVEL),
            *area = gtk_drawing_area_new();
  gtk_window_set_title(GTK_WINDOW(window),
                       "SideSketch — resource prototype");
  gtk_window_set_default_size(GTK_WINDOW(window), 1280, 800);
  gtk_container_add(GTK_CONTAINER(window), area);
  g_signal_connect(area, "draw", G_CALLBACK(paint), NULL);
  g_signal_connect(window, "destroy", G_CALLBACK(gtk_main_quit), NULL);
  int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  gtk_widget_show_all(window);
  gtk_main();
  close(fd);
  return 0;
}
