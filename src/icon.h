#ifndef WAYDOCK_ICON_H
#define WAYDOCK_ICON_H

#include <cairo/cairo.h>
#include <stdbool.h>
#include <stdint.h>

#include "config.h"

/* A loaded icon as a cairo ARGB32 surface at the requested size. */
typedef struct {
    cairo_surface_t *surface;
    int size;
} WdIcon;

typedef struct {
    char *theme;        /* resolved theme name (owned) */
    char *base_dir;     /* first base icon theme directory (owned) */
    /* All candidate base icon directories (home, XDG dirs, Flatpak
     * exports). Flatpak installs its icons into a separate hicolor tree, so
     * a single base directory is not enough to resolve flatpak app icons. */
    char **base_dirs;
    int n_base_dirs;
} WdIconTheme;

/* Resolve the effective icon theme: config->icon_theme if set, else the
 * XDG system default from ~/.config/gtk-3.0/settings.ini / gsettings. */
WdIconTheme icon_theme_resolve(const WaydockConfig *cfg);

/* Load an icon for `name` at `size` pixels, honoring the theme lookup.
 * Returns NULL if not found. Caller owns the returned surface. */
cairo_surface_t *icon_load(const WdIconTheme *theme, const WaydockConfig *cfg,
                           const char *name, int size);

/* Convenience: try icon_load, then fall back to a generic icon. */
cairo_surface_t *icon_load_or_fallback(const WdIconTheme *theme,
                                       const WaydockConfig *cfg, const char *name,
                                       int size);

void icon_theme_free(WdIconTheme *theme);

/* Load an image from an arbitrary path (PNG or SVG), scaled to `size`. */
cairo_surface_t *icon_load_path(const char *path, int size);

/* Load a built-in vector icon by name (e.g. "waydock-launcher"). */
cairo_surface_t *icon_load_builtin(const char *name, int size);

#endif
