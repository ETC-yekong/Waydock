#include "icon.h"
#include "logo.h"

#include <glib.h>
#include <librsvg/rsvg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---------------- helpers ---------------- */

static char *xdg_config_home_path(const char *rel) {
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && *xdg) return g_build_filename(xdg, rel, NULL);
    const char *home = getenv("HOME");
    if (home && *home) return g_build_filename(home, ".config", rel, NULL);
    return NULL;
}

static char *read_file_string(const char *path) {
    char *contents = NULL;
    gsize len = 0;
    if (g_file_get_contents(path, &contents, &len, NULL)) return contents;
    return NULL;
}

/* Read the default icon theme from GTK settings (settings.ini or gsettings). */
static char *system_icon_theme(void) {
    char *theme = NULL;

    /* gsettings override (common on GNOME) */
    char *path = xdg_config_home_path("gtk-3.0/settings.ini");
    if (path) {
        char *txt = read_file_string(path);
        if (txt) {
            char **lines = g_strsplit(txt, "\n", -1);
            bool in_settings = false;
            for (int i = 0; lines[i]; i++) {
                char *l = g_strstrip(lines[i]);
                if (l[0] == '[') {
                    in_settings = !strcmp(l, "[Settings]");
                    continue;
                }
                if (in_settings && g_str_has_prefix(l, "gtk-icon-theme-name")) {
                    char *eq = strchr(l, '=');
                    if (eq) {
                        char *v = g_strstrip(eq + 1);
                        if (*v) theme = g_strdup(v);
                    }
                }
            }
            g_strfreev(lines);
            g_free(txt);
        }
        g_free(path);
    }
    return theme;
}

static char *theme_index_path(const char *dir, const char *name) {
    return g_build_filename(dir, name, "index.theme", NULL);
}

static bool dir_exists(const char *p) {
    return g_file_test(p, G_FILE_TEST_IS_DIR);
}

/* Check whether `<dir>/<theme>/index.theme` exists, freeing the built path. */
static bool theme_dir_exists(const char *dir, const char *name) {
    char *p = theme_index_path(dir, name);
    bool ok = g_file_test(p, G_FILE_TEST_IS_REGULAR);
    g_free(p);
    return ok;
}

static void add_icon_base_dir(char **dirs, int *n, int cap, const char *path) {
    if (!path || !*path || !dirs || *n >= cap) return;
    for (int i = 0; i < *n; i++)
        if (!strcmp(dirs[i], path)) return;
    dirs[(*n)++] = g_strdup(path);
}

WdIconTheme icon_theme_resolve(const WaydockConfig *cfg) {
    WdIconTheme t = {0};

    const char *name = cfg->icon_theme && *cfg->icon_theme ? cfg->icon_theme : NULL;
    char *sys = NULL;
    if (!name) sys = system_icon_theme();
    if (!name) name = sys;
    if (!name) name = "hicolor";

    /* Search base dirs. */
    const char *xdg_home = getenv("XDG_DATA_HOME");
    const char *xdg_dirs = getenv("XDG_DATA_DIRS");
    const char *home = getenv("HOME");

    char **icon_dirs = g_new0(char *, 48);
    int ndirs = 0;

    /* User icons first ($XDG_DATA_HOME/icons or ~/.local/share/icons). */
    if (xdg_home && *xdg_home) {
        char *p = g_build_filename(xdg_home, "icons", NULL);
        add_icon_base_dir(icon_dirs, &ndirs, 48, p);
        g_free(p);
    } else if (home && *home) {
        char *p = g_build_filename(home, ".local", "share", "icons", NULL);
        add_icon_base_dir(icon_dirs, &ndirs, 48, p);
        g_free(p);
    }

    /* Flatpak exports: flatpak apps install their icons into a separate
     * hicolor tree. Add the per-user and system exports before the regular
     * XDG data dirs so flatpak app icons resolve even when waydock is started
     * from the compositor without Flatpak's environment variables. */
    if (xdg_home && *xdg_home) {
        char *p = g_build_filename(xdg_home, "flatpak", "exports", "share",
                                   "icons", NULL);
        add_icon_base_dir(icon_dirs, &ndirs, 48, p);
        g_free(p);
    }
    if (home && *home) {
        char *p = g_build_filename(home, ".local", "share", "flatpak",
                                   "exports", "share", "icons", NULL);
        add_icon_base_dir(icon_dirs, &ndirs, 48, p);
        g_free(p);
    }
    add_icon_base_dir(icon_dirs, &ndirs, 48,
                      "/var/lib/flatpak/exports/share/icons");

    /* $XDG_DATA_DIRS/icons. */
    const char *dirs = (xdg_dirs && *xdg_dirs) ? xdg_dirs : "/usr/local/share:/usr/share";
    char **parts = g_strsplit(dirs, ":", -1);
    for (int i = 0; parts[i]; i++) {
        if (*parts[i] == '\0') continue;
        char *p = g_build_filename(parts[i], "icons", NULL);
        add_icon_base_dir(icon_dirs, &ndirs, 48, p);
        g_free(p);
    }

    /* Choose the first base dir that contains the theme. */
    for (int i = 0; i < ndirs; i++) {
        if (theme_dir_exists(icon_dirs[i], name)) {
            t.base_dir = g_strdup(icon_dirs[i]);
            t.theme = g_strdup(name);
            break;
        }
    }

    /* Fallback: hicolor in any dir. */
    if (!t.base_dir) {
        for (int i = 0; i < ndirs; i++) {
            if (theme_dir_exists(icon_dirs[i], "hicolor")) {
                t.base_dir = g_strdup(icon_dirs[i]);
                t.theme = g_strdup("hicolor");
                break;
            }
        }
    }
    if (!t.base_dir) {
        for (int i = 0; i < ndirs; i++) {
            if (dir_exists(icon_dirs[i])) {
                t.base_dir = g_strdup(icon_dirs[i]);
                t.theme = g_strdup(name);
                break;
            }
        }
    }

    /* Keep the complete list so icon_load can search every tree, not only
     * the one holding the requested theme. */
    t.n_base_dirs = ndirs;
    t.base_dirs = ndirs > 0 ? g_new0(char *, (size_t)ndirs) : NULL;
    for (int i = 0; i < ndirs; i++) t.base_dirs[i] = g_strdup(icon_dirs[i]);

    g_strfreev(parts);
    for (int i = 0; i < ndirs; i++) g_free(icon_dirs[i]);
    g_free(icon_dirs);
    g_free(sys);
    return t;
}

void icon_theme_free(WdIconTheme *theme) {
    g_free(theme->theme);
    g_free(theme->base_dir);
    for (int i = 0; i < theme->n_base_dirs; i++) g_free(theme->base_dirs[i]);
    g_free(theme->base_dirs);
    theme->theme = NULL;
    theme->base_dir = NULL;
    theme->base_dirs = NULL;
    theme->n_base_dirs = 0;
}

/* ---------------- icon lookup ---------------- */

/* Read a .theme file's `key = value` pairs. Returns a GKeyFile-like lookup. */
static GKeyFile *read_index_theme(const char *path) {
    GKeyFile *kf = g_key_file_new();
    GError *err = NULL;
    if (!g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, &err)) {
        g_clear_error(&err);
        g_key_file_free(kf);
        return NULL;
    }
    return kf;
}

static char *theme_get(GKeyFile *kf, const char *group, const char *key) {
    return g_key_file_get_string(kf, group, key, NULL);
}

static bool gkf_has(GKeyFile *kf, const char *group, const char *key) {
    return g_key_file_has_key(kf, group, key, NULL);
}

/* Parse the effective pixel size of an icon theme directory. Reads the
 * `Size` and `Scale` keys from index.theme when available, falling back to
 * parsing the directory name (e.g. "48x48@2"). Returns 0 if unknown. */
static int parse_dir_size(const char *d, GKeyFile *kf) {
    int size = 0;
    if (kf) {
        char *s = g_key_file_get_string(kf, d, "Size", NULL);
        if (s) {
            size = atoi(s);
            g_free(s);
        }
    }
    if (size > 0 && kf) {
        char *scale = g_key_file_get_string(kf, d, "Scale", NULL);
        if (scale) {
            size *= atoi(scale);
            g_free(scale);
        }
    }
    if (size <= 0) {
        /* Fallback: parse a leading dimension from the dir name. */
        const char *p = d;
        int n = 0;
        while (*p >= '0' && *p <= '9') {
            n = n * 10 + (*p - '0');
            p++;
        }
        if (n > 0) {
            size = n;
            if (*p == '@' && p[1] == '2') size *= 2;
        }
    }
    return size > 0 ? size : 0;
}

/* Score an icon candidate against the requested size. Higher is better:
 *   - scalable/vector (SVG) is always best (infinitely sharp),
 *   - raster at or above the target size beats anything smaller,
 *   - among those, the closest to the target wins,
 *   - if everything is smaller, the largest available wins. */
static int score_icon_candidate(const char *path, int dir_size, int target_size) {
    if (g_str_has_suffix(path, ".svg")) return 1000000;
    if (dir_size <= 0) return 1; /* unknown size: lowest priority */
    if (dir_size >= target_size) return 1000 - (dir_size - target_size);
    return dir_size;
}

/* Recursively resolve an icon file path per the freedesktop icon theme spec,
 * choosing the best-sized variant for `target_size` instead of the first
 * match. `dir` = base icon directory (contains index.theme). */
static char *lookup_icon_file(const char *dir, const char *theme, const char *name,
                              const WaydockConfig *cfg, int target_size,
                              int depth) {
    if (depth > 10) return NULL;

    /* If name is an absolute path, use it directly. */
    if (g_path_is_absolute(name)) {
        return g_file_test(name, G_FILE_TEST_IS_REGULAR) ? g_strdup(name) : NULL;
    }

    /* If name has a recognized extension, don't try variant suffixes. */
    char *ext = strrchr(name, '.');
    bool has_ext = ext && (strcmp(ext, ".png") == 0 || strcmp(ext, ".svg") == 0 ||
                           strcmp(ext, ".xpm") == 0);

    char *index_path = theme_index_path(dir, theme);
    GKeyFile *kf = read_index_theme(index_path);
    g_free(index_path);

    char *directories = kf ? theme_get(kf, "Icon Theme", "Directories") : NULL;
    if (!directories) {
        if (kf) g_key_file_free(kf);
        return NULL;
    }

    char **dirs = g_strsplit(directories, ",", -1);
    char *result = NULL;
    int best_score = -1;

    /* Build the candidate suffixes. For symbolic, prefer -symbolic. */
    const char *suffixes[4];
    int nsuf = 0;
    if (cfg->icon_style == WD_ICON_STYLE_SYMBOLIC && !has_ext) {
        suffixes[nsuf++] = "-symbolic";
    }
    suffixes[nsuf++] = "";

    for (int i = 0; dirs[i]; i++) {
        char *d = g_strstrip(dirs[i]);
        int dir_size = parse_dir_size(d, kf);

        for (int s = 0; s < nsuf; s++) {
            const char *suffix = suffixes[s];
            char *base = g_strdup_printf("%s%s", name, suffix);

            if (has_ext) {
                char *cand = g_build_filename(dir, theme, d, base, NULL);
                if (g_file_test(cand, G_FILE_TEST_IS_REGULAR)) {
                    int score = score_icon_candidate(cand, dir_size, target_size);
                    /* A preferred (symbolic) suffix wins ties. */
                    if (s == 0) score += 1;
                    if (score > best_score) {
                        if (result) g_free(result);
                        result = cand;
                        best_score = score;
                    } else {
                        g_free(cand);
                    }
                } else {
                    g_free(cand);
                }
            } else {
                const char *exts[] = {".svg", ".png", ".xpm", NULL};
                for (int e = 0; exts[e]; e++) {
                    char *fn = g_strdup_printf("%s%s", base, exts[e]);
                    char *cand = g_build_filename(dir, theme, d, fn, NULL);
                    if (g_file_test(cand, G_FILE_TEST_IS_REGULAR)) {
                        int score = score_icon_candidate(cand, dir_size, target_size);
                        /* A preferred (symbolic) suffix wins ties. */
                        if (s == 0) score += 1;
                        if (score > best_score) {
                            if (result) g_free(result);
                            result = cand;
                            best_score = score;
                        } else {
                            g_free(cand);
                        }
                    } else {
                        g_free(cand);
                    }
                    g_free(fn);
                }
            }
            g_free(base);
        }
    }

    g_strfreev(dirs);
    g_free(directories);

    /* Inherit from parent theme. */
    if (!result && kf && gkf_has(kf, "Icon Theme", "Inherits")) {
        char *inherits = theme_get(kf, "Icon Theme", "Inherits");
        char **parents = g_strsplit(inherits, ",", -1);
        for (int i = 0; parents[i] && !result; i++) {
            char *p = g_strstrip(parents[i]);
            if (strcmp(p, theme) == 0) continue;
            result = lookup_icon_file(dir, p, name, cfg, target_size, depth + 1);
        }
        g_strfreev(parents);
        g_free(inherits);
    }

    /* Fall back to hicolor. */
    if (!result && strcmp(theme, "hicolor") != 0) {
        result = lookup_icon_file(dir, "hicolor", name, cfg, target_size, depth + 1);
    }

    if (kf) g_key_file_free(kf);
    return result;
}

/* ---------------- loading ---------------- */

static cairo_surface_t *load_svg_at(const char *path, int size) {
    GError *err = NULL;
    RsvgHandle *h = rsvg_handle_new_from_file(path, &err);
    if (!h) {
        if (err) g_clear_error(&err);
        return NULL;
    }

    double w = size, hh = size;
    if (!rsvg_handle_get_intrinsic_size_in_pixels(h, &w, &hh)) {
        /* keep square default */
        w = hh = size;
    }

    cairo_surface_t *surf =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size);
    cairo_t *cr = cairo_create(surf);
    cairo_scale(cr, (double)size / w, (double)size / hh);

    RsvgRectangle viewport = {
        .x = 0, .y = 0, .width = w, .height = hh,
    };
    GError *rerr = NULL;
    bool ok = rsvg_handle_render_document(h, cr, &viewport, &rerr);
    if (rerr) g_clear_error(&rerr);

    cairo_destroy(cr);
    g_object_unref(h);
    if (!ok) {
        cairo_surface_destroy(surf);
        return NULL;
    }
    return surf;
}

static cairo_surface_t *load_png_at(const char *path, int size) {
    cairo_surface_t *src = cairo_image_surface_create_from_png(path);
    if (cairo_surface_status(src) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(src);
        return NULL;
    }
    int w = cairo_image_surface_get_width(src);
    int h = cairo_image_surface_get_height(src);

    cairo_surface_t *dst =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size);
    cairo_t *cr = cairo_create(dst);
    double scale = (double)size / (w > h ? w : h);
    cairo_translate(cr, (size - w * scale) / 2.0, (size - h * scale) / 2.0);
    cairo_scale(cr, scale, scale);
    cairo_set_source_surface(cr, src, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BEST);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_destroy(src);
    return dst;
}

cairo_surface_t *icon_load_path(const char *path, int size) {
    if (!path || !*path) return NULL;
    if (g_str_has_suffix(path, ".svg")) return load_svg_at(path, size);
    if (g_str_has_suffix(path, ".png")) return load_png_at(path, size);
    /* try both */
    cairo_surface_t *s = load_svg_at(path, size);
    if (!s) s = load_png_at(path, size);
    return s;
}

cairo_surface_t *icon_load_builtin(const char *name, int size) {
    if (!name || strcmp(name, "waydock-launcher") != 0 || size <= 0)
        return NULL;
    cairo_surface_t *surf =
        cairo_image_surface_create(CAIRO_FORMAT_ARGB32, size, size);
    if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surf);
        return NULL;
    }
    cairo_t *cr = cairo_create(surf);
    waydock_launcher_icon_draw(cr, 0, 0, size);
    cairo_destroy(cr);
    cairo_surface_flush(surf);
    return surf;
}

/* ---------------- custom icon pack ---------------- */

static bool pack_name_matches(const char *filename, const char *base) {
    const char *ext = strrchr(filename, '.');
    if (!ext) return false;
    if (g_ascii_strcasecmp(ext, ".png") != 0 &&
        g_ascii_strcasecmp(ext, ".svg") != 0 &&
        g_ascii_strcasecmp(ext, ".xpm") != 0)
        return false;
    size_t stem_len = (size_t)(ext - filename);
    size_t base_len = strlen(base);
    if (stem_len == base_len &&
        g_ascii_strncasecmp(filename, base, stem_len) == 0)
        return true;
    /* Accept "<base>-symbolic" variants too. */
    const char *suffix = "-symbolic";
    size_t sl = strlen(suffix);
    return stem_len == base_len + sl &&
           g_ascii_strncasecmp(filename, base, base_len) == 0 &&
           g_ascii_strncasecmp(filename + base_len, suffix, sl) == 0;
}

static int pack_icon_score(const char *path) {
    if (g_str_has_suffix(path, ".svg")) return 1000;
    if (g_str_has_suffix(path, ".png")) return 500;
    if (g_str_has_suffix(path, ".xpm")) return 100;
    return 0;
}

/* Recursively search a pack directory for an icon file named <base>.*.
 * Prefers SVG, then PNG, then shallower paths. */
static char *pack_search_dir(const char *dir, const char *base, int depth) {
    if (depth > 8) return NULL;
    GDir *gd = g_dir_open(dir, 0, NULL);
    if (!gd) return NULL;
    char *best = NULL;
    int best_score = -1;
    const char *fn;
    while ((fn = g_dir_read_name(gd)) != NULL) {
        if (fn[0] == '.') continue;
        char *full = g_build_filename(dir, fn, NULL);
        if (g_file_test(full, G_FILE_TEST_IS_DIR)) {
            char *sub = pack_search_dir(full, base, depth + 1);
            if (sub) {
                int sc = pack_icon_score(sub) - depth * 5;
                if (sc > best_score) {
                    g_free(best);
                    best = sub;
                    best_score = sc;
                } else {
                    g_free(sub);
                }
            }
        } else if (g_file_test(full, G_FILE_TEST_IS_REGULAR)) {
            if (pack_name_matches(fn, base)) {
                int sc = pack_icon_score(full) - depth * 5;
                if (sc > best_score) {
                    g_free(best);
                    best = full;
                    best_score = sc;
                    full = NULL; /* ownership moved to best */
                }
            }
        }
        g_free(full);
    }
    g_dir_close(gd);
    return best;
}

static char *lookup_icon_in_pack(const char *packdir, const char *name) {
    if (!packdir || !*packdir || !name || !*name) return NULL;
    if (g_path_is_absolute(name)) {
        return g_file_test(name, G_FILE_TEST_IS_REGULAR) ? g_strdup(name)
                                                         : NULL;
    }
    if (!dir_exists(packdir)) return NULL;
    char *base = g_strdup(name);
    char *dot = strrchr(base, '.');
    if (dot && (g_ascii_strcasecmp(dot, ".png") == 0 ||
                g_ascii_strcasecmp(dot, ".svg") == 0 ||
                g_ascii_strcasecmp(dot, ".xpm") == 0))
        *dot = '\0';
    char *res = pack_search_dir(packdir, base, 0);
    g_free(base);
    return res;
}

cairo_surface_t *icon_load(const WdIconTheme *theme, const WaydockConfig *cfg,
                           const char *name, int size) {
    if (!theme || !name || !*name) return NULL;
    cairo_surface_t *builtin = icon_load_builtin(name, size);
    if (builtin) return builtin;
    if (!theme->base_dir && theme->n_base_dirs <= 0) return NULL;

    /* A user-selected icon pack overrides the system theme. */
    if (cfg->icon_pack && *cfg->icon_pack) {
        char *packfile = lookup_icon_in_pack(cfg->icon_pack, name);
        if (packfile) {
            cairo_surface_t *ps = icon_load_path(packfile, size);
            g_free(packfile);
            if (ps) return ps;
        }
    }

    /* Look up the icon at the requested (already scale-adjusted) size so a
     * sufficiently large variant is chosen instead of a small one being
     * stretched. Search every base directory (Flatpak exports have their own
     * hicolor tree), trying the configured theme and then hicolor in each. */
    int n = theme->n_base_dirs;
    for (int i = 0; i < n; i++) {
        const char *dir = theme->base_dirs[i];
        char *file = NULL;
        if (theme->theme && theme_dir_exists(dir, theme->theme))
            file = lookup_icon_file(dir, theme->theme, name, cfg, size, 0);
        if (!file && (!theme->theme || strcmp(theme->theme, "hicolor") != 0) &&
            theme_dir_exists(dir, "hicolor"))
            file = lookup_icon_file(dir, "hicolor", name, cfg, size, 0);
        if (file) {
            cairo_surface_t *s = icon_load_path(file, size);
            g_free(file);
            return s;
        }
    }
    if (n == 0 && theme->base_dir) {
        char *file = lookup_icon_file(theme->base_dir, theme->theme, name, cfg,
                                      size, 0);
        if (!file) return NULL;
        cairo_surface_t *s = icon_load_path(file, size);
        g_free(file);
        return s;
    }
    return NULL;
}

cairo_surface_t *icon_load_or_fallback(const WdIconTheme *theme,
                                       const WaydockConfig *cfg, const char *name,
                                       int size) {
    cairo_surface_t *s = icon_load(theme, cfg, name, size);
    if (s) return s;
    if (name && *name) {
        /* Try without extension. */
        char *base = g_strdup(name);
        char *dot = strrchr(base, '.');
        if (dot) *dot = '\0';
        s = icon_load(theme, cfg, base, size);
        g_free(base);
    }
    if (s) return s;
    /* Generic fallback icon. */
    s = icon_load(theme, cfg, "application-x-executable", size);
    if (s) return s;
    s = icon_load(theme, cfg, "application-default-icon", size);
    if (s) return s;
    s = icon_load(theme, cfg, "text-x-generic", size);
    if (s) return s;
    return NULL;
}
