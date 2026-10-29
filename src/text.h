#pragma once
#include <pango/pangocairo.h>
/* Shared canvas-coordinate text setup. Caller owns the returned description. */
PangoFontDescription *native_text_setup(PangoLayout *layout, const char *text,
                                        const char *family, double points,
                                        gboolean bold, const char *align,
                                        double line_height, double width);
