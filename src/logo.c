#define _GNU_SOURCE
#include "logo.h"

#include <math.h>

static void logo_round_rect(cairo_t *cr, double x, double y, double w,
                            double h, double r) {
    if (r > w / 2.0) r = w / 2.0;
    if (r > h / 2.0) r = h / 2.0;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI_2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI_2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI_2, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI_2);
    cairo_close_path(cr);
}

void waydock_logo_draw(cairo_t *cr, double x, double y, double size) {
    if (size <= 0) return;
    double s = size;
    double u = s / 56.0; /* design grid is 56x56 */

    cairo_save(cr);

    /* Rounded-square tile with a blue diagonal gradient. */
    logo_round_rect(cr, x, y, s, s, s * 0.26);
    cairo_pattern_t *g = cairo_pattern_create_linear(x, y, x + s, y + s);
    cairo_pattern_add_color_stop_rgba(g, 0.0, 0.38, 0.69, 1.0, 1.0);
    cairo_pattern_add_color_stop_rgba(g, 0.55, 0.20, 0.49, 0.97, 1.0);
    cairo_pattern_add_color_stop_rgba(g, 1.0, 0.09, 0.29, 0.80, 1.0);
    cairo_set_source(cr, g);
    cairo_fill_preserve(cr);
    cairo_pattern_destroy(g);
    double rim = s * 0.022;
    if (rim < 0.8) rim = 0.8;
    cairo_set_source_rgba(cr, 1, 1, 1, 0.22);
    cairo_set_line_width(cr, rim);
    cairo_stroke(cr);

    /* Soft top-left highlight and bottom shade, clipped to the tile. */
    cairo_save(cr);
    logo_round_rect(cr, x, y, s, s, s * 0.26);
    cairo_clip(cr);
    cairo_pattern_t *hl = cairo_pattern_create_radial(
        x + s * 0.22, y + s * 0.12, 0, x + s * 0.22, y + s * 0.12, s * 0.85);
    cairo_pattern_add_color_stop_rgba(hl, 0.0, 1, 1, 1, 0.22);
    cairo_pattern_add_color_stop_rgba(hl, 1.0, 1, 1, 1, 0.0);
    cairo_set_source(cr, hl);
    cairo_paint(cr);
    cairo_pattern_destroy(hl);
    cairo_pattern_t *sh = cairo_pattern_create_linear(
        x, y + s * 0.55, x, y + s);
    cairo_pattern_add_color_stop_rgba(sh, 0.0, 0, 0, 0, 0.0);
    cairo_pattern_add_color_stop_rgba(sh, 1.0, 0, 0, 0, 0.16);
    cairo_set_source(cr, sh);
    cairo_paint(cr);
    cairo_pattern_destroy(sh);
    cairo_restore(cr);

    /* Wave-like white "W". */
    cairo_save(cr);
    cairo_set_line_width(cr, 4.2 * u);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.98);
    cairo_move_to(cr, x + 15.0 * u, y + 20.5 * u);
    cairo_curve_to(cr, x + 17.0 * u, y + 26.5 * u,
                   x + 19.5 * u, y + 32.5 * u,
                   x + 21.5 * u, y + 32.5 * u);
    cairo_curve_to(cr, x + 23.5 * u, y + 32.5 * u,
                   x + 26.0 * u, y + 22.5 * u,
                   x + 28.0 * u, y + 22.5 * u);
    cairo_curve_to(cr, x + 30.0 * u, y + 22.5 * u,
                   x + 32.5 * u, y + 32.5 * u,
                   x + 34.5 * u, y + 32.5 * u);
    cairo_curve_to(cr, x + 36.5 * u, y + 32.5 * u,
                   x + 39.0 * u, y + 26.5 * u,
                   x + 41.0 * u, y + 20.5 * u);
    cairo_stroke(cr);

    /* Small dock shelf with three "app" dots. */
    logo_round_rect(cr, x + 15.0 * u, y + 38.0 * u, 26.0 * u, 6.0 * u,
                    3.0 * u);
    cairo_pattern_t *dg = cairo_pattern_create_linear(
        0, y + 38.0 * u, 0, y + 44.0 * u);
    cairo_pattern_add_color_stop_rgba(dg, 0.0, 1, 1, 1, 0.99);
    cairo_pattern_add_color_stop_rgba(dg, 1.0, 0.80, 0.88, 1.0, 0.96);
    cairo_set_source(cr, dg);
    cairo_fill_preserve(cr);
    cairo_pattern_destroy(dg);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.45);
    cairo_set_line_width(cr, 0.7 * u);
    cairo_stroke(cr);
    cairo_set_source_rgba(cr, 0.13, 0.35, 0.82, 1.0);
    double dots[3] = { 21.0, 28.0, 35.0 };
    for (int i = 0; i < 3; i++) {
        cairo_new_sub_path(cr);
        cairo_arc(cr, x + dots[i] * u, y + 41.0 * u, 1.6 * u, 0, 2 * M_PI);
        cairo_fill(cr);
    }
    cairo_restore(cr);

    cairo_restore(cr);
}

void waydock_launcher_icon_draw(cairo_t *cr, double x, double y, double size) {
    if (size <= 0) return;
    double s = size;
    double u = s / 56.0;

    cairo_save(cr);
    logo_round_rect(cr, x, y, s, s, s * 0.26);
    cairo_pattern_t *g = cairo_pattern_create_linear(x, y, x + s, y + s);
    cairo_pattern_add_color_stop_rgba(g, 0.0, 0.30, 0.56, 0.96, 1.0);
    cairo_pattern_add_color_stop_rgba(g, 0.55, 0.12, 0.36, 0.78, 1.0);
    cairo_pattern_add_color_stop_rgba(g, 1.0, 0.06, 0.20, 0.55, 1.0);
    cairo_set_source(cr, g);
    cairo_fill_preserve(cr);
    cairo_pattern_destroy(g);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.22);
    cairo_set_line_width(cr, s * 0.022 > 0.8 ? s * 0.022 : 0.8);
    cairo_stroke(cr);

    /* Soft highlight. */
    cairo_save(cr);
    logo_round_rect(cr, x, y, s, s, s * 0.26);
    cairo_clip(cr);
    cairo_pattern_t *hl = cairo_pattern_create_radial(
        x + s * 0.25, y + s * 0.15, 0, x + s * 0.25, y + s * 0.15, s * 0.8);
    cairo_pattern_add_color_stop_rgba(hl, 0.0, 1, 1, 1, 0.22);
    cairo_pattern_add_color_stop_rgba(hl, 1.0, 1, 1, 1, 0.0);
    cairo_set_source(cr, hl);
    cairo_paint(cr);
    cairo_pattern_destroy(hl);
    cairo_restore(cr);

    /* 3x3 app-grid glyph. */
    double cell = 7.6 * u, gap = 4.6 * u;
    double grid = 3 * cell + 2 * gap;
    double gx = x + (s - grid) / 2.0;
    double gy = y + (s - grid) / 2.0;
    for (int r = 0; r < 3; r++) {
        for (int c = 0; c < 3; c++) {
            double px = gx + c * (cell + gap);
            double py = gy + r * (cell + gap);
            logo_round_rect(cr, px, py, cell, cell, cell * 0.30);
            double alpha = (r == 1 && c == 1) ? 1.0 : 0.92;
            cairo_set_source_rgba(cr, 1, 1, 1, alpha);
            cairo_fill(cr);
        }
    }
    cairo_restore(cr);
}
