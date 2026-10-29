#include "text.h"
#include <math.h>
#include <string.h>
PangoFontDescription *native_text_setup(PangoLayout *l, const char *text,
                                        const char *family, double points,
                                        gboolean bold, const char *align,
                                        double line_height, double width) {
  PangoFontDescription *f = pango_font_description_new();
  pango_font_description_set_family(f, family);
  pango_font_description_set_weight(f, bold ? PANGO_WEIGHT_BOLD
                                            : PANGO_WEIGHT_NORMAL);
  pango_font_description_set_size(f, lround(points * PANGO_SCALE));
  pango_layout_set_font_description(l, f);
  pango_layout_set_text(l, text, -1);
  pango_layout_set_width(l, MAX(1, width) * PANGO_SCALE);
  pango_layout_set_wrap(l, PANGO_WRAP_WORD);
  pango_layout_set_alignment(l, !strcmp(align, "left")    ? PANGO_ALIGN_LEFT
                                : !strcmp(align, "right") ? PANGO_ALIGN_RIGHT
                                                          : PANGO_ALIGN_CENTER);
  pango_layout_set_line_spacing(l, line_height);
  return f;
}
