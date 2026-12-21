#define _GNU_SOURCE
#include "dock.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <glib.h>

#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "menu.h"

#include <linux/input-event-codes.h>

/* ---------------- shm buffer helpers ---------------- */

/* Compositor tells us when it is done reading a wl_buffer; only then may we
 * overwrite that buffer slot again. */
static void dock_buffer_release(void *data, struct wl_buffer *buffer) {
    (void)buffer;
    if (data) *(bool *)data = false;
}

static const struct wl_buffer_listener dock_buffer_listener = {
    .release = dock_buffer_release,
};

/* Create an anonymous shared-memory fd using memfd_create (no filesystem
 * write needed), falling back to a temp file under /tmp. */
static int create_shm_file(size_t size) {
#ifdef SYS_memfd_create
    int fd = (int)syscall(SYS_memfd_create, "waydock", 0);
    if (fd >= 0) {
        if (ftruncate(fd, (off_t)size) == 0) return fd;
        close(fd);
    }
#endif
    const char *tmpdir = getenv("TMPDIR");
    if (!tmpdir || !*tmpdir) tmpdir = "/tmp";
    char name[512];
    snprintf(name, sizeof(name), "%s/waydock-XXXXXX", tmpdir);
    int tfd = mkstemp(name);
    if (tfd < 0) return -1;
    unlink(name);
    if (ftruncate(tfd, (off_t)size) < 0) {
        close(tfd);
        return -1;
    }
    return tfd;
}

/* ---------------- layer surface ---------------- */

static int dock_scale(const Dock *dock);

static void layer_configure(void *data, struct zwlr_layer_surface_v1 *ls,
                            uint32_t serial, uint32_t width, uint32_t height) {
    (void)ls;
    Dock *dock = data;
    dock->configured = true;
    dock->width = width;
    dock->height = height;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    dock_render(dock);
}

static void layer_closed(void *data, struct zwlr_layer_surface_v1 *ls) {
    (void)data;
    zwlr_layer_surface_v1_destroy(ls);
}

static const struct zwlr_layer_surface_v1_listener layer_listener = {
    .configure = layer_configure,
    .closed = layer_closed,
};

static void surface_enter(void *data, struct wl_surface *s, struct wl_output *o) {
    (void)data; (void)s; (void)o;
}

static void surface_leave(void *data, struct wl_surface *s, struct wl_output *o) {
    (void)data; (void)s; (void)o;
}

static const struct wl_surface_listener surface_listener = {
    .enter = surface_enter,
    .leave = surface_leave,
};

/* ---------------- dock lifecycle ---------------- */

static void dock_apply_size(Dock *dock);

static void dock_free_item(WdDockItem *it) {
    if (it->icon) cairo_surface_destroy(it->icon);
    if (it->app) {
        app_free(it->app);
        free(it->app);
    }
    free(it->match_id);
    free(it->pin_entry);
    free(it->launch_cmd);
    free(it->launcher_name);
}

static void dock_clear_items(Dock *dock) {
    for (int i = 0; i < dock->item_count; i++) dock_free_item(&dock->items[i]);
    free(dock->items);
    dock->items = NULL;
    dock->item_count = 0;
}

/* Return the app_id used to match a running toplevel against an app.
 * Prefer the raw match_id (for running items), else StartupWMClass, else the
 * desktop id. Returns NULL if nothing is available. */
static const char *item_match_id(const WdDockItem *it) {
    if (it->match_id) return it->match_id;
    if (!it->app) return NULL;
    return it->app->wm_class ? it->app->wm_class : it->app->id;
}

/* Output scale factor (HiDPI), >= 1. */
static int dock_scale(const Dock *dock) {
    if (dock->output) return dock->output->scale > 0 ? dock->output->scale : 1;
    return dock->wl->output_scale > 0 ? dock->wl->output_scale : 1;
}

/* Parse a pinned entry string into a WdApp, or NULL on failure. */
static WdApp *dock_parse_pinned(const char *entry) {
    char *desktop = app_resolve_desktop(entry);
    if (!desktop)
        return NULL;
    WdApp *app = calloc(1, sizeof(*app));
    if (!app_parse(desktop, app)) {
        fprintf(stderr, "waydock: failed to parse '%s'\n", desktop);
        free(app);
        app = NULL;
    }
    free(desktop);
    return app;
}

/* Load the icon for an app at the configured size. The icon is rendered at
 * `icon_size * scale` so it stays crisp on HiDPI displays; the surface is
 * drawn scaled down to the logical size later. */
static cairo_surface_t *dock_load_icon(Dock *dock, const WdApp *app) {
    int scale = dock_scale(dock);
    return icon_load_or_fallback(&dock->theme, dock->cfg, app_icon_name(app),
                                 dock->cfg->icon_size * scale);
}

/* Load an icon for an app_id that has no resolvable .desktop entry. Many
 * apps (Electron, some GTK apps) report a window class that matches the icon
 * theme name even when the .desktop file is missing or differently named, so
 * try the app_id itself as an icon name before giving up. */
static cairo_surface_t *dock_load_icon_by_app_id(Dock *dock, const char *app_id) {
    int scale = dock_scale(dock);
    return icon_load_or_fallback(&dock->theme, dock->cfg, app_id,
                                 dock->cfg->icon_size * scale);
}

/* Copy a slice of a string into dst (bounded, NUL-terminated). */
static void copy_slice(char *dst, size_t n, const char *s, size_t len) {
    if (n == 0) return;
    if (len >= n) len = n - 1;
    memcpy(dst, s, len);
    dst[len] = '\0';
}

/* Split a launcher entry "name|icon|command" into its fields. One- and
 * two-field forms are accepted as convenience ("command" or "name|command"). */
static void dock_split_launcher(const char *entry, char *name, size_t name_sz,
                                char *icon, size_t icon_sz,
                                char *cmd, size_t cmd_sz) {
    if (name_sz) name[0] = '\0';
    if (icon_sz) icon[0] = '\0';
    if (cmd_sz) cmd[0] = '\0';
    if (!entry) return;
    const char *p1 = strchr(entry, '|');
    if (!p1) {
        g_strlcpy(cmd, entry, cmd_sz);
        return;
    }
    const char *p2 = strchr(p1 + 1, '|');
    if (!p2) {
        copy_slice(name, name_sz, entry, (size_t)(p1 - entry));
        g_strlcpy(cmd, p1 + 1, cmd_sz);
        return;
    }
    copy_slice(name, name_sz, entry, (size_t)(p1 - entry));
    copy_slice(icon, icon_sz, p1 + 1, (size_t)(p2 - (p1 + 1)));
    g_strlcpy(cmd, p2 + 1, cmd_sz);
}

/* Load an icon for a launcher item: a path or an icon name. */
static cairo_surface_t *dock_load_launcher_icon(Dock *dock,
                                                const char *icon_name) {
    if (!icon_name || !*icon_name) return NULL;
    int scale = dock_scale(dock);
    int sz = dock->cfg->icon_size * scale;
    if (strchr(icon_name, '/') || g_str_has_suffix(icon_name, ".png") ||
        g_str_has_suffix(icon_name, ".svg") ||
        g_str_has_suffix(icon_name, ".xpm")) {
        cairo_surface_t *s = icon_load_path(icon_name, sz);
        if (s) return s;
    }
    return icon_load_or_fallback(&dock->theme, dock->cfg, icon_name, sz);
}

int dock_find_item_by_app_id(Dock *dock, const char *app_id) {
    if (!app_id) return -1;
    for (int i = 0; i < dock->item_count; i++) {
        const char *id = item_match_id(&dock->items[i]);
        if (id && !strcasecmp(id, app_id)) return i;
    }
    return -1;
}

/* Add a running application (from a toplevel) to the dock if not present. */
static void dock_add_running_item(Dock *dock, const char *app_id) {
    if (dock_find_item_by_app_id(dock, app_id) >= 0) return;

    /* Try to resolve a .desktop file for this app_id to get name/icon. If the
     * app_id does not map to a desktop file (very common: app_id is the
     * StartupWMClass or a vendor-specific id), we still show the item with an
     * icon looked up from the app_id itself. */
    WdApp *app = dock_parse_pinned(app_id);

    dock->items = realloc(dock->items, (dock->item_count + 1) * sizeof(WdDockItem));
    WdDockItem *it = &dock->items[dock->item_count++];
    memset(it, 0, sizeof(*it));
    it->app = app;
    it->match_id = strdup(app_id);
    it->source = WD_ITEM_RUNNING;
    if (app) {
        it->icon = dock_load_icon(dock, app);
    } else if (app_id) {
        it->icon = dock_load_icon_by_app_id(dock, app_id);
    }
}

/* Rebuild the item list from launcher + pinned config + current running
 * windows. The order is: launcher entries first (in config order), then
 * pinned apps, then running apps that are not already listed. */
void dock_rebuild_items(Dock *dock) {
    WaydockConfig *cfg = dock->cfg;
    dock_clear_items(dock);

    /* 0. Custom launcher ("program dock") entries at the start. */
    for (int i = 0; i < cfg->launcher_count; i++) {
        char name[128], icon[256], cmd[512];
        dock_split_launcher(cfg->launchers[i], name, sizeof(name),
                            icon, sizeof(icon), cmd, sizeof(cmd));
        if (!cmd[0]) continue;
        if (!name[0] || !icon[0]) {
            char dn[128] = "", di[256] = "";
            if (app_detect_command(cmd, dn, sizeof(dn), di, sizeof(di))) {
                if (!name[0]) g_strlcpy(name, dn, sizeof(name));
                if (!icon[0]) g_strlcpy(icon, di, sizeof(icon));
            }
        }
        if (!name[0]) g_strlcpy(name, cmd, sizeof(name));
        dock->items = realloc(dock->items,
                              (dock->item_count + 1) * sizeof(WdDockItem));
        WdDockItem *it = &dock->items[dock->item_count++];
        memset(it, 0, sizeof(*it));
        it->source = WD_ITEM_LAUNCHER;
        it->launch_cmd = strdup(cmd);
        it->launcher_name = strdup(name);
        it->icon = dock_load_launcher_icon(dock, icon);
    }

    /* 1. Pinned apps (only if show_pinned). */
    if (cfg->show_pinned) {
        for (int i = 0; i < cfg->pinned_count; i++) {
            WdApp *app = dock_parse_pinned(cfg->pinned[i]);
            dock->items = realloc(dock->items, (dock->item_count + 1) * sizeof(WdDockItem));
            WdDockItem *it = &dock->items[dock->item_count++];
            memset(it, 0, sizeof(*it));
            it->app = app;
            /* Even when no .desktop file resolves, keep the pinned item
             * visible (matching running windows by its raw id / icon name). */
            const char *mid = item_match_id(it);
            it->match_id = strdup(mid ? mid : cfg->pinned[i]);
            it->pin_entry = strdup(cfg->pinned[i]);
            it->source = WD_ITEM_PINNED;
            if (app)
                it->icon = dock_load_icon(dock, app);
            else
                it->icon = dock_load_icon_by_app_id(dock, cfg->pinned[i]);
        }
    }

    /* 2. Running apps not already listed. */
    if (cfg->show_running) {
        WdToplevelState *ts = dock->toplevels;
        for (WdToplevel *t = ts->list; t; t = t->next) {
            if (t->closed || !t->app_id) continue;
            if (dock_find_item_by_app_id(dock, t->app_id) < 0)
                dock_add_running_item(dock, t->app_id);
        }
    }

    /* 3. Refresh running flags and window counts for every item. */
    for (int i = 0; i < dock->item_count; i++) {
        WdDockItem *it = &dock->items[i];
        const char *appid = item_match_id(it);
        it->window_count = appid ? toplevel_count_matching(dock->toplevels, appid) : 0;
        it->running = it->window_count > 0;
    }

    dock_layout(dock);
    dock_apply_size(dock);
}

/* Apply the current dock width/height to the layer surface. dock_layout has
 * already stored the logical x/y size in dock->width/height (width = x-axis
 * extent, height = y-axis extent), which is exactly what layer-shell expects
 * regardless of the anchor, so no transposing here. */
static void dock_apply_size(Dock *dock) {
    if (!dock->layer_surface) return;
    zwlr_layer_surface_v1_set_size(dock->layer_surface,
                                   (uint32_t)dock->width,
                                   (uint32_t)dock->height);
    /* Reserve the dock's thickness so the compositor pushes tiled windows out
     * of the way instead of letting the dock cover them. The compositor adds
     * the margin itself (the exclusive zone includes the margin), so only
     * the surface thickness is passed. */
    WaydockConfig *cfg = dock->cfg;
    bool horiz = (cfg->position == WD_POS_BOTTOM ||
                  cfg->position == WD_POS_TOP);
    int zone = horiz ? dock->strip_h : dock->strip_w;
    zwlr_layer_surface_v1_set_exclusive_zone(dock->layer_surface, zone);

    /* Only the visible strip should receive input; the transparent animation
     * headroom must let clicks pass through to windows below. */
    if (dock->surface && dock->wl && dock->wl->compositor) {
        struct wl_region *reg =
            wl_compositor_create_region(dock->wl->compositor);
        if (reg) {
            wl_region_add(reg, dock->strip_x, dock->strip_y, dock->strip_w,
                          dock->strip_h);
            wl_surface_set_input_region(dock->surface, reg);
            wl_region_destroy(reg);
        }
    }
}

bool dock_create(Dock *dock, WaylandState *wl, WaydockConfig *cfg,
                 WdToplevelState *toplevels, WdOutput *output) {
    memset(dock, 0, sizeof(*dock));
    dock->wl = wl;
    dock->cfg = cfg;
    dock->toplevels = toplevels;
    dock->output = output;
    dock->hover_index = -1;

    dock->theme = icon_theme_resolve(cfg);
    dock_rebuild_items(dock);

    /* Create the surface. */
    dock->surface = wl_compositor_create_surface(wl->compositor);
    wl_surface_add_listener(dock->surface, &surface_listener, dock);

    struct wl_output *out = output ? output->output :
                            (wl->focused ? wl->focused->output :
                             (wl->output_count > 0 ? wl->outputs[0].output : NULL));
    dock->layer_surface = zwlr_layer_shell_v1_get_layer_surface(
        wl->layer_shell, dock->surface, out,
        wayland_layer_value(cfg->layer), "waydock");
    zwlr_layer_surface_v1_add_listener(dock->layer_surface, &layer_listener, dock);

    zwlr_layer_surface_v1_set_anchor(dock->layer_surface,
                                     wayland_anchor_value(cfg->position,
                                                          cfg->alignment));
    zwlr_layer_surface_v1_set_margin(dock->layer_surface, cfg->margin,
                                     cfg->margin, cfg->margin, cfg->margin);

    /* Keyboard interactivity is required to receive click activation focus. */
    zwlr_layer_surface_v1_set_keyboard_interactivity(dock->layer_surface, 0);

    dock_layout(dock);
    dock_apply_size(dock);

    wl_surface_commit(dock->surface);
    wl_display_roundtrip(wl->display);

    /* Allocate buffer at the configured (or initial) size. */
    if (!dock->configured) {
        dock->width = dock->width ? dock->width : 1;
        dock->height = dock->height ? dock->height : 1;
    }
    dock->dirty = true;
    dock_render(dock);
    return true;
}

void dock_destroy(Dock *dock) {
    for (int b = 0; b < 2; b++) {
        if (dock->buffers[b]) wl_buffer_destroy(dock->buffers[b]);
        if (dock->shm_data[b]) munmap(dock->shm_data[b], dock->shm_size);
    }
    if (dock->layer_surface) zwlr_layer_surface_v1_destroy(dock->layer_surface);
    if (dock->surface) wl_surface_destroy(dock->surface);

    dock_clear_items(dock);
    icon_theme_free(&dock->theme);
    memset(dock, 0, sizeof(*dock));
}

/* Re-apply a new configuration without destroying the layer surface:
 * re-resolve the icon theme, update anchor/margin, rebuild items and
 * request the new size. The caller must hide any open popup first. */
void dock_reload(Dock *dock, WaydockConfig *new_cfg) {
    dock->cfg = new_cfg;

    icon_theme_free(&dock->theme);
    dock->theme = icon_theme_resolve(new_cfg);

    if (dock->layer_surface) {
        zwlr_layer_surface_v1_set_anchor(
            dock->layer_surface,
            wayland_anchor_value(new_cfg->position, new_cfg->alignment));
        zwlr_layer_surface_v1_set_margin(dock->layer_surface, new_cfg->margin,
                                         new_cfg->margin, new_cfg->margin,
                                         new_cfg->margin);
    }

    dock_rebuild_items(dock);
    dock->dirty = true;
}

/* ---------------- layout ---------------- */

void dock_layout(Dock *dock) {
    WaydockConfig *cfg = dock->cfg;
    bool horiz = (cfg->position == WD_POS_BOTTOM || cfg->position == WD_POS_TOP);
    dock->has_divider = false;

    /* Transparent headroom (towards the screen interior) for the hover
     * magnification and launch bounce. */
    int icon = cfg->icon_size;
    int anim_pad = cfg->animations ? (icon * 48 / 100 + 4) : 0;
    int sx = (cfg->position == WD_POS_RIGHT) ? anim_pad : 0;
    int sy = (cfg->position == WD_POS_BOTTOM) ? anim_pad : 0;

    int n = dock->item_count;
    if (n == 0) {
        int s = cfg->padding * 2 + cfg->border_width * 2;
        dock->strip_x = sx;
        dock->strip_y = sy;
        dock->strip_w = horiz ? s : s;
        dock->strip_h = horiz ? s : s;
        dock->width = dock->strip_w + (horiz ? 0 : anim_pad);
        dock->height = dock->strip_h + (horiz ? anim_pad : 0);
        return;
    }

    int spacing = cfg->icon_spacing;
    int pad = cfg->padding;

    /* Launcher items are always placed first; separate them from the app
     * icons with a divider when both groups exist. */
    int launcher_n = 0;
    for (int i = 0; i < n && dock->items[i].source == WD_ITEM_LAUNCHER; i++)
        launcher_n++;
    bool has_sep = (launcher_n > 0 && launcher_n < n);
    int sep = has_sep ? 16 : 0;

    /* total content length */
    int content = n * icon + (n - 1) * spacing + sep;
    int len = content + pad * 2 + cfg->border_width * 2;
    int thick = icon + pad * 2 + cfg->border_width * 2;

    if (cfg->width > 0) len = cfg->width;
    if (cfg->thickness > 0) thick = cfg->thickness;

    int strip_w = horiz ? len : thick;
    int strip_h = horiz ? thick : len;
    dock->strip_x = sx;
    dock->strip_y = sy;
    dock->strip_w = strip_w;
    dock->strip_h = strip_h;
    dock->width = strip_w + (horiz ? 0 : anim_pad);
    dock->height = strip_h + (horiz ? anim_pad : 0);

    /* Position items. */
    int start = pad + cfg->border_width;
    if (cfg->width > 0) {
        int inner = cfg->width - pad * 2 - cfg->border_width * 2;
        int total = content;
        if (total < inner) {
            /* align within fixed width */
            if (cfg->alignment == WD_ALIGN_END)
                start = pad + cfg->border_width + (inner - total);
            else if (cfg->alignment == WD_ALIGN_CENTER)
                start = pad + cfg->border_width + (inner - total) / 2;
        }
    }

    int pos = start;
    int line_len = icon * 7 / 10;
    if (line_len < 12) line_len = 12;
    for (int i = 0; i < n; i++) {
        WdDockItem *it = &dock->items[i];
        if (has_sep && i == launcher_n) {
            dock->has_divider = true;
            if (horiz) {
                dock->divider_x = sx + pos + sep / 2;
                dock->divider_y = sy + strip_h / 2;
            } else {
                dock->divider_x = sx + strip_w / 2;
                dock->divider_y = sy + pos + sep / 2;
            }
            dock->divider_len = line_len;
            pos += sep;
        }
        if (horiz) {
            it->x = sx + pos;
            it->y = sy + pad + cfg->border_width;
        } else {
            it->x = sx + pad + cfg->border_width;
            it->y = sy + pos;
        }
        it->w = icon;
        it->h = icon;
        pos += icon + spacing;
    }
}

/* ---------------- rendering ---------------- */

static uint64_t dock_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void dock_rounded_path(cairo_t *cr, double w, double h, double r) {
    double maxr = (w < h ? w : h) / 2.0;
    if (r > maxr) r = maxr;
    if (r < 0) r = 0;
    cairo_new_sub_path(cr);
    cairo_arc(cr, w - r, r, r, -M_PI_2, 0);
    cairo_arc(cr, w - r, h - r, r, 0, M_PI_2);
    cairo_arc(cr, r, h - r, r, M_PI_2, M_PI);
    cairo_arc(cr, r, r, r, M_PI, 3 * M_PI_2);
    cairo_close_path(cr);
}

/* Small tiling grain texture used by the glass effects. */
static cairo_surface_t *dock_noise_surface(void) {
    static cairo_surface_t *noise = NULL;
    if (noise) return noise;
    const int n = 64;
    noise = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, n, n);
    if (cairo_surface_status(noise) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(noise);
        noise = NULL;
        return NULL;
    }
    unsigned char *data = cairo_image_surface_get_data(noise);
    int stride = cairo_image_surface_get_stride(noise);
    uint32_t seed = 0x9e3779b9u;
    for (int y = 0; y < n; y++) {
        uint32_t *row = (uint32_t *)(data + y * stride);
        for (int x = 0; x < n; x++) {
            seed = seed * 1664525u + 1013904223u;
            unsigned a = 10 + ((seed >> 24) & 0x1F); /* 10..41 */
            /* premultiplied white pixel */
            row[x] = a | (a << 8) | (a << 16) | (a << 24);
        }
    }
    cairo_surface_mark_dirty(noise);
    return noise;
}

static void dock_paint_noise(cairo_t *cr, double alpha) {
    cairo_surface_t *noise = dock_noise_surface();
    if (!noise) return;
    cairo_pattern_t *np = cairo_pattern_create_for_surface(noise);
    cairo_pattern_set_extend(np, CAIRO_EXTEND_REPEAT);
    cairo_set_source(cr, np);
    cairo_paint_with_alpha(cr, alpha);
    cairo_pattern_destroy(np);
}

/* Paint the dock background: base color + optional visual effect layer
 * (acrylic, frosted glass, liquid glass) + user border. */
static void dock_paint_background(Dock *dock, cairo_t *cr, int w, int h) {
    WaydockConfig *cfg = dock->cfg;
    double r = cfg->corner_radius;
    if (r > w / 2.0) r = w / 2.0;
    if (r > h / 2.0) r = h / 2.0;

    double bg_r = ((cfg->bg_color >> 24) & 0xFF) / 255.0;
    double bg_g = ((cfg->bg_color >> 16) & 0xFF) / 255.0;
    double bg_b = ((cfg->bg_color >> 8) & 0xFF) / 255.0;
    double bg_a = (cfg->bg_color & 0xFF) / 255.0;

    /* Base fill. */
    dock_rounded_path(cr, (double)w, (double)h, r);
    cairo_set_source_rgba(cr, bg_r, bg_g, bg_b, bg_a);
    cairo_fill(cr);

    if (cfg->effect != WD_EFFECT_NONE) {
        cairo_save(cr);
        dock_rounded_path(cr, (double)w, (double)h, r);
        cairo_clip(cr);

        if (cfg->effect == WD_EFFECT_ACRYLIC) {
            /* Soft top sheen fading into a darker bottom. */
            cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, 0, h);
            cairo_pattern_add_color_stop_rgba(g, 0.0, 1, 1, 1, 0.16);
            cairo_pattern_add_color_stop_rgba(g, 0.35, 1, 1, 1, 0.03);
            cairo_pattern_add_color_stop_rgba(g, 1.0, 0, 0, 0, 0.22);
            cairo_set_source(cr, g);
            cairo_paint(cr);
            cairo_pattern_destroy(g);
            dock_paint_noise(cr, 0.28);

            /* Inner rim highlight. */
            cairo_save(cr);
            cairo_translate(cr, 1, 1);
            dock_rounded_path(cr, w - 2.0, h - 2.0, r > 1 ? r - 1 : 1);
            cairo_set_source_rgba(cr, 1, 1, 1, 0.24);
            cairo_set_line_width(cr, 1.2);
            cairo_stroke(cr);
            cairo_restore(cr);
        } else if (cfg->effect == WD_EFFECT_FROSTED) {
            /* Milky diagonal sheen. */
            cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, w, h);
            cairo_pattern_add_color_stop_rgba(g, 0.0, 1, 1, 1, 0.24);
            cairo_pattern_add_color_stop_rgba(g, 0.45, 1, 1, 1, 0.07);
            cairo_pattern_add_color_stop_rgba(g, 1.0, 1, 1, 1, 0.14);
            cairo_set_source(cr, g);
            cairo_paint(cr);
            cairo_pattern_destroy(g);
            dock_paint_noise(cr, 0.36);

            cairo_save(cr);
            cairo_translate(cr, 1, 1);
            dock_rounded_path(cr, w - 2.0, h - 2.0, r > 1 ? r - 1 : 1);
            cairo_set_source_rgba(cr, 1, 1, 1, 0.32);
            cairo_set_line_width(cr, 1.2);
            cairo_stroke(cr);
            cairo_restore(cr);
        } else if (cfg->effect == WD_EFFECT_LIQUID) {
            /* Glossy vertical gradient. */
            cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, 0, h);
            cairo_pattern_add_color_stop_rgba(g, 0.0, 1, 1, 1, 0.28);
            cairo_pattern_add_color_stop_rgba(g, 0.45, 1, 1, 1, 0.02);
            cairo_pattern_add_color_stop_rgba(g, 0.85, 1, 1, 1, 0.04);
            cairo_pattern_add_color_stop_rgba(g, 1.0, 1, 1, 1, 0.15);
            cairo_set_source(cr, g);
            cairo_paint(cr);
            cairo_pattern_destroy(g);

            /* Specular highlight band at the top. */
            double band_h = h * 0.46;
            cairo_save(cr);
            cairo_translate(cr, 3, 3);
            dock_rounded_path(cr, w - 6.0, band_h, r > 3 ? r - 3 : 1);
            g = cairo_pattern_create_linear(0, 0, 0, band_h);
            cairo_pattern_add_color_stop_rgba(g, 0.0, 1, 1, 1, 0.34);
            cairo_pattern_add_color_stop_rgba(g, 1.0, 1, 1, 1, 0.0);
            cairo_set_source(cr, g);
            cairo_fill(cr);
            cairo_pattern_destroy(g);
            cairo_restore(cr);

            /* Colored glass glow at the bottom (tinted by border color). */
            double br = ((cfg->border_color >> 24) & 0xFF) / 255.0;
            double bgc = ((cfg->border_color >> 16) & 0xFF) / 255.0;
            double bbc = ((cfg->border_color >> 8) & 0xFF) / 255.0;
            g = cairo_pattern_create_linear(0, h * 0.55, 0, h);
            cairo_pattern_add_color_stop_rgba(g, 0.0, br, bgc, bbc, 0.0);
            cairo_pattern_add_color_stop_rgba(g, 1.0, br, bgc, bbc, 0.24);
            cairo_set_source(cr, g);
            cairo_paint(cr);
            cairo_pattern_destroy(g);
            dock_paint_noise(cr, 0.10);

            /* Specular rim stroke. */
            g = cairo_pattern_create_linear(0, 0, w, h);
            cairo_pattern_add_color_stop_rgba(g, 0.0, 1, 1, 1, 0.78);
            cairo_pattern_add_color_stop_rgba(g, 0.5, 1, 1, 1, 0.16);
            cairo_pattern_add_color_stop_rgba(g, 1.0, 1, 1, 1, 0.46);
            cairo_save(cr);
            cairo_translate(cr, 0.8, 0.8);
            dock_rounded_path(cr, w - 1.6, h - 1.6, r > 1 ? r - 1 : 1);
            cairo_set_source(cr, g);
            cairo_set_line_width(cr, 1.5);
            cairo_stroke(cr);
            cairo_restore(cr);
            cairo_pattern_destroy(g);
        }

        cairo_restore(cr); /* clip */
    }

    if (cfg->border_width > 0) {
        double br = ((cfg->border_color >> 24) & 0xFF) / 255.0;
        double bg = ((cfg->border_color >> 16) & 0xFF) / 255.0;
        double bb = ((cfg->border_color >> 8) & 0xFF) / 255.0;
        double ba = (cfg->border_color & 0xFF) / 255.0;
        dock_rounded_path(cr, (double)w, (double)h, r);
        cairo_set_source_rgba(cr, br, bg, bb, ba);
        cairo_set_line_width(cr, cfg->border_width);
        cairo_stroke(cr);
    }
}

/* Launch-bounce offset for an item (direction: away from the screen edge). */
static void dock_bounce_offset(const Dock *dock, const WdDockItem *it,
                               uint64_t now, double *bx, double *by) {
    *bx = 0;
    *by = 0;
    if (!it->bounce_start_ms || now < it->bounce_start_ms) return;
    double t = (double)(now - it->bounce_start_ms) / 900.0;
    if (t >= 1.0) return;
    double amp = it->w * 0.36 * fabs(sin(t * M_PI * 3.0)) * (1.0 - 0.35 * t);
    switch (dock->cfg->position) {
    case WD_POS_BOTTOM: *by = -amp; break;
    case WD_POS_TOP:    *by =  amp; break;
    case WD_POS_LEFT:   *bx =  amp; break;
    case WD_POS_RIGHT:  *bx = -amp; break;
    }
}

static void dock_paint(Dock *dock, cairo_t *cr) {
    WaydockConfig *cfg = dock->cfg;

    /* Clear to transparent, then paint the themed background. */
    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_restore(cr);

    /* Paint the visible strip at its offset inside the (possibly larger)
     * surface that includes the transparent animation headroom. */
    cairo_save(cr);
    cairo_translate(cr, dock->strip_x, dock->strip_y);
    dock_paint_background(dock, cr, dock->strip_w, dock->strip_h);
    cairo_restore(cr);

    /* Vertical (or horizontal, for side docks) divider between launcher
     * items and app icons. */
    if (dock->has_divider) {
        bool horiz = (cfg->position == WD_POS_BOTTOM ||
                      cfg->position == WD_POS_TOP);
        cairo_save(cr);
        cairo_set_source_rgba(cr, 1, 1, 1, 0.30);
        cairo_set_line_width(cr, 1.5);
        if (horiz) {
            double x = dock->divider_x + 0.5;
            double y0 = dock->divider_y - dock->divider_len / 2.0;
            double y1 = dock->divider_y + dock->divider_len / 2.0;
            cairo_move_to(cr, x, y0);
            cairo_line_to(cr, x, y1);
        } else {
            double y = dock->divider_y + 0.5;
            double x0 = dock->divider_x - dock->divider_len / 2.0;
            double x1 = dock->divider_x + dock->divider_len / 2.0;
            cairo_move_to(cr, x0, y);
            cairo_line_to(cr, x1, y);
        }
        cairo_stroke(cr);
        cairo_restore(cr);
    }

    /* icons */
    int scale = dock_scale(dock);
    uint64_t now = dock_now_ms();
    for (int i = 0; i < dock->item_count; i++) {
        WdDockItem *it = &dock->items[i];

        bool hovered = (i == dock->hover_index) && dock->has_pointer;
        double as = (cfg->animations && it->anim_scale > 0.001)
                        ? it->anim_scale
                        : 1.0;
        double bx = 0, by = 0;
        if (cfg->animations) dock_bounce_offset(dock, it, now, &bx, &by);

        /* Hover magnification + launch bounce, pivoting around the icon. */
        cairo_save(cr);
        double cx = it->x + it->w / 2.0, cy = it->y + it->h / 2.0;
        cairo_translate(cr, cx + bx, cy + by);
        cairo_scale(cr, as, as);
        cairo_translate(cr, -cx, -cy);

        /* hover highlight */
        if (hovered) {
            cairo_save(cr);
            cairo_set_source_rgba(cr, 1, 1, 1, 0.15);
            cairo_new_sub_path(cr);
            cairo_arc(cr, cx, cy, it->w / 2.0 + 4, 0, 2 * M_PI);
            cairo_fill(cr);
            cairo_restore(cr);
        }

        if (it->icon) {
            /* The icon surface is rendered at `icon_size * scale`, so scale it
             * down to the logical size for a crisp result. */
            cairo_save(cr);
            cairo_translate(cr, it->x, it->y);
            cairo_scale(cr, 1.0 / scale, 1.0 / scale);
            cairo_set_source_surface(cr, it->icon, 0, 0);
            cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
            cairo_paint(cr);
            cairo_restore(cr);
        } else {
            /* No icon available: draw a neutral placeholder with the first
             * letter of the app id, so the running app is still visible and
             * the layout stays stable. */
            cairo_save(cr);
            cairo_set_source_rgba(cr, 0.45, 0.5, 0.6, 0.9);
            cairo_new_sub_path(cr);
            cairo_arc(cr, cx, cy, it->w / 2.0 - 4, 0, 2 * M_PI);
            cairo_fill(cr);

            const char *label = it->launcher_name ? it->launcher_name
                                                  : item_match_id(it);
            char ch[2] = {0, 0};
            if (label && *label) ch[0] = (char)g_ascii_toupper(label[0]);
            if (!ch[0]) ch[0] = '?';
            cairo_set_source_rgba(cr, 1, 1, 1, 1.0);
            cairo_select_font_face(cr, "sans", CAIRO_FONT_SLANT_NORMAL,
                                   CAIRO_FONT_WEIGHT_BOLD);
            cairo_set_font_size(cr, it->w * 0.55);
            cairo_text_extents_t te;
            cairo_text_extents(cr, ch, &te);
            cairo_move_to(cr, cx - te.width / 2 - te.x_bearing,
                          cy - te.height / 2 - te.y_bearing);
            cairo_show_text(cr, ch);
            cairo_restore(cr);
        }
        cairo_restore(cr); /* end animation transform */

        /* Window-count badge (replaces the old single running dot). */
        if (it->running && cfg->show_window_count) {
            cairo_save(cr);
            cairo_set_source_rgba(cr, 0.5, 0.7, 1.0, 0.95);
            double badge_r = 8.0;
            double bx, by;
            if (cfg->position == WD_POS_BOTTOM) {
                bx = it->x + it->w - badge_r;
                by = it->y + it->h - badge_r;
            } else if (cfg->position == WD_POS_TOP) {
                bx = it->x + it->w - badge_r;
                by = it->y + badge_r;
            } else if (cfg->position == WD_POS_LEFT) {
                bx = it->x + it->w - badge_r;
                by = it->y + badge_r;
            } else { /* RIGHT */
                bx = it->x + badge_r;
                by = it->y + it->h - badge_r;
            }
            cairo_new_sub_path(cr);
            cairo_arc(cr, bx, by, badge_r, 0, 2 * M_PI);
            cairo_fill(cr);

            /* draw the count number if > 1 (cap display at 4+ for many windows) */
            if (it->window_count > 1) {
                char num[8];
                if (it->window_count > 4)
                    snprintf(num, sizeof(num), "4+");
                else
                    snprintf(num, sizeof(num), "%d", it->window_count);
                cairo_set_source_rgba(cr, 1, 1, 1, 1.0);
                cairo_select_font_face(cr, "sans", CAIRO_FONT_SLANT_NORMAL,
                                       CAIRO_FONT_WEIGHT_BOLD);
                cairo_set_font_size(cr, 11.0);
                cairo_text_extents_t te;
                cairo_text_extents(cr, num, &te);
                cairo_move_to(cr, bx - te.width / 2 - te.x_bearing,
                              by - te.height / 2 - te.y_bearing);
                cairo_show_text(cr, num);
            }
            cairo_restore(cr);
        }
    }
}

bool dock_render(Dock *dock) {
    /* Logical size. */
    int w = dock->width > 0 ? dock->width : 1;
    int h = dock->height > 0 ? dock->height : 1;

    /* Physical size: multiply by the output scale for HiDPI crispness. */
    int scale = dock_scale(dock);
    int pw = w * scale;
    int ph = h * scale;
    int stride = pw * 4;
    size_t size = (size_t)stride * ph;

    /* (Re)create the shm buffers when their dimensions change. Comparing only
     * shm_size is not enough: switching between horizontal and vertical
     * layouts swaps width/height, which keeps the pixel count identical but
     * changes the stride and row count. Reusing the old buffer then renders
     * garbage (and keeps the old orientation). */
    if (!dock->buffers[0] || !dock->buffers[1] || dock->shm_size != size ||
        dock->buf_pw != pw || dock->buf_ph != ph) {
        for (int b = 0; b < 2; b++) {
            if (dock->buffers[b]) {
                wl_buffer_destroy(dock->buffers[b]);
                dock->buffers[b] = NULL;
            }
            if (dock->shm_data[b]) {
                munmap(dock->shm_data[b], dock->shm_size);
                dock->shm_data[b] = NULL;
            }
        }
        dock->shm_size = size;
        for (int b = 0; b < 2; b++) {
            int fd = create_shm_file(size);
            if (fd < 0) {
                fprintf(stderr, "waydock: failed to create shm file\n");
                return false;
            }
            void *data =
                mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (data == MAP_FAILED) {
                fprintf(stderr, "waydock: mmap failed\n");
                close(fd);
                return false;
            }
            struct wl_shm_pool *pool = wl_shm_create_pool(dock->wl->shm, fd, size);
            dock->buffers[b] = wl_shm_pool_create_buffer(
                pool, 0, pw, ph, stride, WL_SHM_FORMAT_ARGB8888);
            wl_shm_pool_destroy(pool);
            close(fd);
            dock->shm_data[b] = data;
            dock->buf_busy[b] = false;
            if (dock->buffers[b]) {
                wl_buffer_add_listener(dock->buffers[b], &dock_buffer_listener,
                                       &dock->buf_busy[b]);
            }
        }
        dock->buf_pw = pw;
        dock->buf_ph = ph;
        dock->buf_index = 0;
    }

    /* Pick a slot the compositor has released. If both slots are still busy
     * (compositor hasn't finished the previous frame), skip this frame
     * instead of overwriting a buffer that may be scanned out (which shows a
     * half-drawn dock / blinking). */
    int bi = -1;
    for (int k = 0; k < 2; k++) {
        int cand = (dock->buf_index + k) & 1;
        if (!dock->buf_busy[cand]) {
            bi = cand;
            break;
        }
    }
    if (bi < 0) return false;
    dock->buf_index = bi ^ 1;
    dock->buf_busy[bi] = true;
    cairo_surface_t *surf = cairo_image_surface_create_for_data(
        dock->shm_data[bi], CAIRO_FORMAT_ARGB32, pw, ph, stride);
    cairo_t *cr = cairo_create(surf);
    /* Work in logical coordinates; the buffer is scale-times larger. */
    cairo_scale(cr, scale, scale);
    dock_paint(dock, cr);
    cairo_destroy(cr);
    cairo_surface_destroy(surf);

    wl_surface_set_buffer_scale(dock->surface, scale);
    wl_surface_attach(dock->surface, dock->buffers[bi], 0, 0);
    wl_surface_damage(dock->surface, 0, 0, w, h);
    wl_surface_commit(dock->surface);
    return true;
}

/* ---------------- input ---------------- */

/* Absolute position (in output-local logical pixels, along the dock's free
 * axis) of an item's center. The dock is placed by layer-shell with
 * anchor + margins; recompute the same geometry the compositor uses. */
static int dock_icon_anchor(const Dock *dock, const WdDockItem *it) {
    int ow = dock->output ? dock->output->logical_width
                          : dock->wl->output_width_logical;
    int oh = dock->output ? dock->output->logical_height
                          : dock->wl->output_height_logical;
    if (ow <= 0) ow = 1700;
    if (oh <= 0) oh = 1000;
    bool horiz = (dock->cfg->position == WD_POS_BOTTOM ||
                  dock->cfg->position == WD_POS_TOP);
    if (horiz) {
        int dock_left;
        if (dock->cfg->alignment == WD_ALIGN_START)
            dock_left = dock->cfg->margin;
        else if (dock->cfg->alignment == WD_ALIGN_END)
            dock_left = ow - dock->width - dock->cfg->margin;
        else
            dock_left = (ow - dock->width) / 2;
        return dock_left + it->x + it->w / 2;
    }
    int dock_top;
    if (dock->cfg->alignment == WD_ALIGN_START)
        dock_top = dock->cfg->margin;
    else if (dock->cfg->alignment == WD_ALIGN_END)
        dock_top = oh - dock->height - dock->cfg->margin;
    else
        dock_top = (oh - dock->height) / 2;
    return dock_top + it->y + it->h / 2;
}

/* Build and show the right-click context menu for an item. The cookie is
 * the item pointer; it stays valid for the synchronous callback. */
static void dock_show_context_menu(Dock *dock, WdDockItem *it) {
    if (!dock->menu) return;
    WdCtxItem items[WD_CTX_MAX_ITEMS];
    int n = 0;

    /* Launcher items have a short menu (launch / settings / quit). */
    if (it->source == WD_ITEM_LAUNCHER) {
        items[n++] = (WdCtxItem){"启动", WD_CTX_LAUNCH, true};
        items[n++] = (WdCtxItem){"设置", WD_CTX_SETTINGS, true};
        items[n++] = (WdCtxItem){"退出 Waydock", WD_CTX_QUIT, true};
        if (dock->menu->output != dock->output)
            dock->menu->output = dock->output;
        menu_show_context(dock->menu, dock_icon_anchor(dock, it), 0, items, n,
                          it);
        return;
    }

    bool pinned = (it->source == WD_ITEM_PINNED);

    if (!it->running)
        items[n++] = (WdCtxItem){"启动", WD_CTX_LAUNCH, true};
    else
        items[n++] = (WdCtxItem){"关闭软件", WD_CTX_CLOSE_ALL, true};
    items[n++] = pinned ? (WdCtxItem){"取消固定", WD_CTX_UNPIN, true}
                        : (WdCtxItem){"固定到 Dock", WD_CTX_PIN, true};
    items[n++] = (WdCtxItem){"设置", WD_CTX_SETTINGS, true};
    items[n++] = (WdCtxItem){"退出 Waydock", WD_CTX_QUIT, true};

    /* Show on this dock's monitor. */
    if (dock->menu->output != dock->output)
        dock->menu->output = dock->output;
    menu_show_context(dock->menu, dock_icon_anchor(dock, it), 0, items, n, it);
}

void dock_handle_click(Dock *dock, int x, int y, uint32_t button) {
    for (int i = 0; i < dock->item_count; i++) {
        WdDockItem *it = &dock->items[i];
        if (x >= it->x && x < it->x + it->w && y >= it->y && y < it->y + it->h) {
            if (button == BTN_RIGHT) {
                dock_show_context_menu(dock, it);
                return;
            }
            if (it->source == WD_ITEM_LAUNCHER) {
                if (it->launch_cmd && *it->launch_cmd)
                    app_launch_command(it->launch_cmd);
                dock_animate_launch(dock, it);
                return;
            }
            const char *appid = item_match_id(it);
            if (dock->cfg->click_activate && it->running && appid) {
                /* Multiple windows -> let the user pick via a popup menu. */
                if (it->window_count > 1 && dock->menu) {
                    /* Show the selector on this dock's monitor. */
                    if (dock->menu->output != dock->output)
                        dock->menu->output = dock->output;
                    menu_show(dock->menu, appid,
                              dock_icon_anchor(dock, it), 0);
                } else {
                    toplevel_activate_by_app_id(dock->toplevels, appid);
                }
            } else if (it->app) {
                app_launch(it->app);
            }
            dock_animate_launch(dock, it);
            return;
        }
    }
}

void dock_handle_motion(Dock *dock, int x, int y) {
    int hover = -1;
    for (int i = 0; i < dock->item_count; i++) {
        WdDockItem *it = &dock->items[i];
        if (x >= it->x && x < it->x + it->w && y >= it->y && y < it->y + it->h) {
            hover = i;
            break;
        }
    }
    if (hover != dock->hover_index) {
        dock->hover_index = hover;
        dock->dirty = true;
    }
}

void dock_handle_leave(Dock *dock) {
    if (dock->hover_index != -1) {
        dock->hover_index = -1;
        dock->dirty = true;
    }
}

void dock_handle_configure(Dock *dock, uint32_t serial, uint32_t width,
                           uint32_t height) {
    dock->configured = true;
    dock->width = width;
    dock->height = height;
    zwlr_layer_surface_v1_ack_configure(dock->layer_surface, serial);
    dock_render(dock);
}

/* ---------------- animations ---------------- */

void dock_animate_launch(Dock *dock, WdDockItem *it) {
    if (!dock || !it || !dock->cfg || !dock->cfg->animations) return;
    it->bounce_start_ms = dock_now_ms();
    dock->dirty = true;
}

bool dock_tick(Dock *dock) {
    if (!dock || !dock->cfg) return false;
    uint64_t now = dock_now_ms();
    double dt = dock->anim_last_ms
                    ? (double)(now - dock->anim_last_ms) / 1000.0
                    : 0.016;
    if (dt > 0.1) dt = 0.1;
    if (dt < 0.001) dt = 0.001;
    dock->anim_last_ms = now;

    bool changed = false;
    bool active = false;
    for (int i = 0; i < dock->item_count; i++) {
        WdDockItem *it = &dock->items[i];

        /* Hover magnification: hovered icon grows, neighbours slightly. */
        double target = 1.0;
        if (dock->cfg->animations && dock->has_pointer &&
            dock->hover_index >= 0) {
            int d = i - dock->hover_index;
            if (d < 0) d = -d;
            if (d == 0)
                target = 1.22;
            else if (d == 1)
                target = 1.08;
        }
        double cur = it->anim_scale > 0.001 ? it->anim_scale : 1.0;
        double diff = target - cur;
        if (fabs(diff) > 0.002) {
            double k = 1.0 - exp(-dt * 16.0);
            cur += diff * k;
            if (fabs(target - cur) <= 0.002) cur = target;
            active = true;
        } else if (cur != target) {
            cur = target;
        }
        if (cur != it->anim_scale) {
            it->anim_scale = cur;
            changed = true;
        }

        /* Launch bounce lasts 900 ms. */
        if (it->bounce_start_ms) {
            if (now < it->bounce_start_ms ||
                (now - it->bounce_start_ms) >= 900) {
                it->bounce_start_ms = 0;
                changed = true;
            } else {
                active = true;
            }
        }
    }
    return changed || active;
}
