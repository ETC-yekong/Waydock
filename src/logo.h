#ifndef WAYDOCK_LOGO_H
#define WAYDOCK_LOGO_H

#include <cairo/cairo.h>

/* Draw the Waydock app mark inside the square (x, y, size). The mark is a
 * blue gradient tile with a white wave-shaped "W" above a small dock shelf. */
void waydock_logo_draw(cairo_t *cr, double x, double y, double size);

/* Built-in default icon for launcher items: a rounded tile with an app-grid
 * pattern. */
void waydock_launcher_icon_draw(cairo_t *cr, double x, double y, double size);

#endif
