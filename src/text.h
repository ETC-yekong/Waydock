#ifndef WAYDOCK_TEXT_H
#define WAYDOCK_TEXT_H

#include <cairo/cairo.h>
#include <stdbool.h>

/* Tiny text helper: pick a fontconfig font family that covers CJK (falling
 * back to "sans" when none is found) and draw UTF-8 strings with it.
 * Cairo's fontconfig backend resolves the family to a real font, so Chinese
 * labels render properly instead of empty boxes. */

/* Initialize the text subsystem and return the chosen family name
 * (static storage, do not free). Safe to call once during startup. */
const char *text_init(void);

/* Select the CJK-capable family at the given size on `cr`.
 * bold: 0 = normal weight, 1 = bold. */
void text_set_font(cairo_t *cr, double size, int bold);

/* Draw a UTF-8 string at (x, y) baseline position with the current color. */
void text_draw(cairo_t *cr, double x, double y, const char *str);

/* Measure the rendered width of a UTF-8 string at the given size. */
double text_width(double size, const char *str);

#endif