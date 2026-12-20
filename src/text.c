#include "text.h"

#include <fontconfig/fontconfig.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Cache the chosen family name (static; never freed). */
static char s_family[128] = {0};

const char *text_init(void) {
    if (s_family[0]) return s_family;

    /* Prefer a CJK-capable family, then a generic fallback, then "sans".
     * Fontconfig matches by descending preference and handles per-string
     * substitution at draw time via Cairo's fontconfig backend. */
    const char *preferred[] = {
        "Noto Sans CJK SC", "Noto Sans CJK SC Regular",
        "WenQuanYi Micro Hei", "WenQuanYi Zen Hei", "Droid Sans Fallback",
        "Source Han Sans CN", "PingFang SC", "Microsoft YaHei",
        "AR PL UMing CN", "AR PL UKai CN", NULL
    };

    FcConfig *cfg = FcInitLoadConfigAndFonts();
    if (cfg) {
        for (int i = 0; preferred[i]; i++) {
            FcPattern *pat = FcNameParse((const FcChar8 *)preferred[i]);
            if (!pat) continue;
            FcConfigSubstitute(cfg, pat, FcMatchPattern);
            FcDefaultSubstitute(pat);
            FcResult res;
            FcPattern *match = FcFontMatch(cfg, pat, &res);
            FcPatternDestroy(pat);
            if (match) {
                FcChar8 *fam = NULL;
                if (FcPatternGetString(match, FC_FAMILY, 0, &fam) ==
                        FcResultMatch &&
                    fam && *fam) {
                    snprintf(s_family, sizeof(s_family), "%s", fam);
                    FcPatternDestroy(match);
                    goto done;
                }
                FcPatternDestroy(match);
            }
        }
    done:
        FcConfigDestroy(cfg);
    }
    if (!s_family[0]) {
        /* Fallback: "sans" -- Cairo will pick an available sans family. */
        strncpy(s_family, "sans", sizeof(s_family) - 1);
        s_family[sizeof(s_family) - 1] = '\0';
    }
    return s_family;
}

void text_set_font(cairo_t *cr, double size, int bold) {
    const char *fam = text_init();
    cairo_select_font_face(cr, fam, CAIRO_FONT_SLANT_NORMAL,
                           bold ? CAIRO_FONT_WEIGHT_BOLD
                                : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, size);
}

void text_draw(cairo_t *cr, double x, double y, const char *str) {
    cairo_move_to(cr, x, y);
    cairo_show_text(cr, str);
}

double text_width(double size, const char *str) {
    cairo_surface_t *tmp =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    cairo_t *cr = cairo_create(tmp);
    text_set_font(cr, size, 0);
    cairo_text_extents_t te;
    cairo_text_extents(cr, str, &te);
    double w = te.width;
    cairo_destroy(cr);
    cairo_surface_destroy(tmp);
    return w;
}