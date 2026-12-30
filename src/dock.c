#define _GNU_SOURCE
#include "dock.h"

#include <glob.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <glib.h>

#include <dirent.h>
#include <sys/mman.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "menu.h"
#include "text.h"
#include "update.h"

#include <linux/input-event-codes.h>

#define DOCK_DIVIDER_W 12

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
    free(it->layout_spec);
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

/* Load an icon from a file path or an icon name (icon pack / theme). */
static cairo_surface_t *dock_load_icon_spec(Dock *dock, const char *spec) {
    if (!spec || !*spec) return NULL;
    int scale = dock_scale(dock);
    int sz = dock->cfg->icon_size * scale;
    if (strchr(spec, '/') || g_str_has_suffix(spec, ".png") ||
        g_str_has_suffix(spec, ".svg") || g_str_has_suffix(spec, ".xpm")) {
        cairo_surface_t *s = icon_load_path(spec, sz);
        if (s) return s;
    }
    return icon_load_or_fallback(&dock->theme, dock->cfg, spec, sz);
}

/* Per-app custom icon override (settings "图标" page). */
static cairo_surface_t *dock_load_override_icon(Dock *dock, const char *key) {
    const char *ov = config_icon_override(dock->cfg, key);
    if (!ov) return NULL;
    return dock_load_icon_spec(dock, ov);
}

/* Load the icon for an app at the configured size. The icon is rendered at
 * `icon_size * scale` so it stays crisp on HiDPI displays; the surface is
 * drawn scaled down to the logical size later. */
static cairo_surface_t *dock_load_icon(Dock *dock, const WdApp *app) {
    if (app && app->id) {
        cairo_surface_t *ov = dock_load_override_icon(dock, app->id);
        if (ov) return ov;
    }
    if (app && app->wm_class) {
        cairo_surface_t *ov = dock_load_override_icon(dock, app->wm_class);
        if (ov) return ov;
    }
    int scale = dock_scale(dock);
    return icon_load_or_fallback(&dock->theme, dock->cfg, app_icon_name(app),
                                 dock->cfg->icon_size * scale);
}

/* Load an icon for an app_id that has no resolvable .desktop entry. Many
 * apps (Electron, some GTK apps) report a window class that matches the icon
 * theme name even when the .desktop file is missing or differently named, so
 * try the app_id itself as an icon name before giving up. */
static cairo_surface_t *dock_load_icon_by_app_id(Dock *dock, const char *app_id) {
    cairo_surface_t *ov = dock_load_override_icon(dock, app_id);
    if (ov) return ov;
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
    /* All launchers share the built-in launcher mark by default. Only an
     * explicit image path (or a filename with an image extension) overrides
     * it; auto-detected icon-theme names are intentionally ignored. */
    if (icon_name && *icon_name &&
        (strchr(icon_name, '/') || g_str_has_suffix(icon_name, ".png") ||
         g_str_has_suffix(icon_name, ".svg") ||
         g_str_has_suffix(icon_name, ".xpm"))) {
        cairo_surface_t *custom = dock_load_icon_spec(dock, icon_name);
        if (custom) return custom;
    }
    return icon_load_builtin("waydock-launcher",
                             dock->cfg->icon_size * dock_scale(dock));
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
    it->layout_index = -1;
    it->app = app;
    it->match_id = strdup(app_id);
    it->source = WD_ITEM_RUNNING;
    if (app) {
        it->icon = dock_load_icon(dock, app);
    } else if (app_id) {
        it->icon = dock_load_icon_by_app_id(dock, app_id);
    }
}

/* Allocate and zero a new item at the end of the dock's item list. */
static WdDockItem *dock_new_item(Dock *dock) {
    dock->items = realloc(
        dock->items, (size_t)(dock->item_count + 1) * sizeof(WdDockItem));
    WdDockItem *it = &dock->items[dock->item_count++];
    memset(it, 0, sizeof(*it));
    return it;
}

static int widget_kind_from_name(const char *name) {
    if (!name) return -1;
    if (!strcmp(name, "clock")) return WD_WIDGET_CLOCK;
    if (!strcmp(name, "date")) return WD_WIDGET_DATE;
    if (!strcmp(name, "cpu")) return WD_WIDGET_CPU;
    if (!strcmp(name, "mem")) return WD_WIDGET_MEM;
    if (!strcmp(name, "disk")) return WD_WIDGET_DISK;
    if (!strcmp(name, "net")) return WD_WIDGET_NET;
    if (!strcmp(name, "uptime")) return WD_WIDGET_UPTIME;
    if (!strcmp(name, "battery")) return WD_WIDGET_BATTERY;
    if (!strcmp(name, "trash")) return WD_WIDGET_TRASH;
    if (!strcmp(name, "settings")) return WD_WIDGET_SETTINGS;
    if (!strcmp(name, "downloads")) return WD_WIDGET_DOWNLOADS;
    if (!strcmp(name, "datetime")) return WD_WIDGET_DATETIME;
    if (!strcmp(name, "sysmon")) return WD_WIDGET_SYSMON;
    return -1;
}

/* Rebuild the item list from the unified layout entries + current running
 * windows. Running apps not referenced by the layout are appended at the
 * end (when show_running is enabled). */
void dock_rebuild_items(Dock *dock) {
    WaydockConfig *cfg = dock->cfg;
    dock_clear_items(dock);
    dock->press_index = -1;
    dock->drag_index = -1;
    dock->item_dragging = false;

    /* The settings widget is a rightmost section by default. When it is the
     * last layout entry, add it after dynamic running apps so they never
     * push it out of the right edge. If the user reorders it manually it is
     * no longer the last entry and keeps that chosen position. */
    int settings_index = -1;
    if (cfg->layout_count > 0 && cfg->layout[cfg->layout_count - 1] &&
        !strcmp(cfg->layout[cfg->layout_count - 1], "widget|settings"))
        settings_index = cfg->layout_count - 1;

    for (int i = 0; i < cfg->layout_count; i++) {
        if (i == settings_index) continue;
        const char *spec = cfg->layout[i];
        if (!spec || !*spec) continue;

        if (!strncmp(spec, "app|", 4)) {
            const char *id = spec + 4;
            if (!*id) continue;
            WdApp *app = dock_parse_pinned(id);
            WdDockItem *it = dock_new_item(dock);
            it->layout_index = i;
            it->app = app;
            const char *mid = NULL;
            if (app)
                mid = (app->wm_class && *app->wm_class) ? app->wm_class
                                                        : app->id;
            it->match_id = strdup((mid && *mid) ? mid : id);
            it->pin_entry = strdup(id);
            it->layout_spec = strdup(spec);
            it->source = WD_ITEM_PINNED;
            if (app)
                it->icon = dock_load_icon(dock, app);
            else
                it->icon = dock_load_icon_by_app_id(dock, id);
        } else if (!strncmp(spec, "launcher|", 9)) {
            const char *raw = spec + 9;
            if (!*raw) continue;
            char name[128], icon[256], cmd[512];
            dock_split_launcher(raw, name, sizeof(name), icon, sizeof(icon),
                                cmd, sizeof(cmd));
            if (!cmd[0]) continue;
            if (!name[0] || !icon[0]) {
                char dn[128] = "", di[256] = "";
                if (app_detect_command(cmd, dn, sizeof(dn), di, sizeof(di))) {
                    if (!name[0]) g_strlcpy(name, dn, sizeof(name));
                    /* Launchers use the built-in launcher icon by default;
                     * only an explicit image path in the config overrides it. */
                }
            }
            if (!name[0]) g_strlcpy(name, cmd, sizeof(name));
            WdDockItem *it = dock_new_item(dock);
            it->layout_index = i;
            it->source = WD_ITEM_LAUNCHER;
            it->launch_cmd = strdup(cmd);
            it->launcher_name = strdup(name);
            it->layout_spec = strdup(spec);
            it->icon = dock_load_launcher_icon(dock, icon);
        } else if (!strncmp(spec, "widget|", 7)) {
            int wk = widget_kind_from_name(spec + 7);
            if (wk < 0) continue;
            WdDockItem *it = dock_new_item(dock);
            it->layout_index = i;
            it->source = WD_ITEM_WIDGET;
            it->widget_kind = wk;
            it->layout_spec = strdup(spec);
        } else if (!strcmp(spec, "divider")) {
            WdDockItem *it = dock_new_item(dock);
            it->layout_index = i;
            it->source = WD_ITEM_DIVIDER;
            it->layout_spec = strdup(spec);
        }
    }

    /* Running apps not present in the layout (appended at the end). */
    if (cfg->show_running && dock->toplevels) {
        WdToplevelState *ts = dock->toplevels;
        for (WdToplevel *t = ts->list; t; t = t->next) {
            if (t->closed || !t->app_id) continue;
            if (dock_find_item_by_app_id(dock, t->app_id) < 0)
                dock_add_running_item(dock, t->app_id);
        }
    }

    if (settings_index >= 0) {
        WdDockItem *it = dock_new_item(dock);
        it->layout_index = settings_index;
        it->source = WD_ITEM_WIDGET;
        it->widget_kind = WD_WIDGET_SETTINGS;
        it->layout_spec = strdup("widget|settings");
    }

    /* Refresh running flags and window counts for app items. */
    for (int i = 0; i < dock->item_count; i++) {
        WdDockItem *it = &dock->items[i];
        if (it->source == WD_ITEM_WIDGET || it->source == WD_ITEM_DIVIDER ||
            it->source == WD_ITEM_LAUNCHER) {
            it->window_count = 0;
            it->running = false;
            continue;
        }
        const char *appid = item_match_id(it);
        it->window_count = (appid && dock->toplevels)
                               ? toplevel_count_matching(dock->toplevels, appid)
                               : 0;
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

    /* Transparent headroom (towards the screen interior) for the hover
     * magnification and launch bounce. */
    int icon = cfg->icon_size;
    int anim_pad = cfg->animations ? (icon * 48 / 100 + 4) : 0;
    int sx = (cfg->position == WD_POS_RIGHT) ? anim_pad : 0;
    int sy = (cfg->position == WD_POS_BOTTOM) ? anim_pad : 0;

    int n = dock->item_count;
    if (n == 0) {
        int s = cfg->padding * 2;
        dock->strip_x = sx;
        dock->strip_y = sy;
        dock->strip_w = s;
        dock->strip_h = s;
        dock->width = dock->strip_w + (horiz ? 0 : anim_pad);
        dock->height = dock->strip_h + (horiz ? anim_pad : 0);
        return;
    }

    int spacing = cfg->icon_spacing;
    int pad = cfg->padding;

    /* Item sizes: dividers are narrow; most widgets are square, while the
     * merged text widgets get a longer edge so their content is readable. */
    for (int i = 0; i < n; i++) {
        WdDockItem *it = &dock->items[i];
        if (it->source == WD_ITEM_DIVIDER) {
            it->w = horiz ? DOCK_DIVIDER_W : icon;
            it->h = horiz ? icon : DOCK_DIVIDER_W;
        } else if (it->source == WD_ITEM_WIDGET &&
                   (it->widget_kind == WD_WIDGET_DATETIME ||
                    it->widget_kind == WD_WIDGET_SYSMON)) {
            int long_side =
                icon * (it->widget_kind == WD_WIDGET_SYSMON ? 3 : 2);
            it->w = horiz ? long_side : icon;
            it->h = horiz ? icon : long_side;
        } else {
            it->w = icon;
            it->h = icon;
        }
    }

    /* total content length */
    int content = (n - 1) * spacing;
    for (int i = 0; i < n; i++)
        content += horiz ? dock->items[i].w : dock->items[i].h;
    int len = content + pad * 2;
    int thick = icon + pad * 2;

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
    int start = pad;
    if (cfg->width > 0) {
        int inner = cfg->width - pad * 2;
        if (content < inner) {
            /* align within fixed width */
            if (cfg->alignment == WD_ALIGN_END)
                start = pad + (inner - content);
            else if (cfg->alignment == WD_ALIGN_CENTER)
                start = pad + (inner - content) / 2;
        }
    }

    int pos = start;
    for (int i = 0; i < n; i++) {
        WdDockItem *it = &dock->items[i];
        if (horiz) {
            it->x = sx + pos;
            it->y = sy + pad + (icon - it->h) / 2;
        } else {
            it->x = sx + pad + (icon - it->w) / 2;
            it->y = sy + pos;
        }
        pos += (horiz ? it->w : it->h) + spacing;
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

    /* No user border: the dock relies on its background effect and rounded
     * corners only (the old blue outline was removed in 0.0.6). */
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

/* ---------------- built-in dock widgets ---------------- */

static int widget_cpu_percent(void) {
    static long prev_total = -1, prev_idle = -1;
    FILE *f = fopen("/proc/stat", "r");
    if (!f) return -1;
    char line[512];
    int pct = -1;
    if (fgets(line, sizeof(line), f)) {
        long long user = 0, nice = 0, sys = 0, idle = 0, iowait = 0, irq = 0,
                   softirq = 0, steal = 0;
        if (sscanf(line, "cpu %lld %lld %lld %lld %lld %lld %lld %lld",
                   &user, &nice, &sys, &idle, &iowait, &irq, &softirq,
                   &steal) >= 4) {
            long total =
                (long)(user + nice + sys + idle + iowait + irq + softirq +
                       steal);
            long idl = (long)(idle + iowait);
            if (prev_total >= 0 && total > prev_total) {
                long dt = total - prev_total;
                long di = idl - prev_idle;
                if (di < 0) di = 0;
                if (di > dt) di = dt;
                pct = (int)(100 * (dt - di) / dt);
                if (pct < 0) pct = 0;
                if (pct > 100) pct = 100;
            } else {
                pct = 0;
            }
            prev_total = total;
            prev_idle = idl;
        }
    }
    fclose(f);
    return pct;
}

static int widget_mem_percent(void) {
    FILE *f = fopen("/proc/meminfo", "r");
    if (!f) return -1;
    char line[256];
    long total = 0, avail = 0, freev = 0, buffers = 0, cached = 0;
    while (fgets(line, sizeof(line), f)) {
        sscanf(line, "MemTotal: %ld kB", &total);
        sscanf(line, "MemAvailable: %ld kB", &avail);
        sscanf(line, "MemFree: %ld kB", &freev);
        sscanf(line, "Buffers: %ld kB", &buffers);
        sscanf(line, "Cached: %ld kB", &cached);
    }
    fclose(f);
    if (total <= 0) return -1;
    if (avail <= 0) avail = freev + buffers + cached;
    int used = (int)((total - avail) * 100 / total);
    if (used < 0) used = 0;
    if (used > 100) used = 100;
    return used;
}

static int widget_battery_percent(void) {
    glob_t g;
    memset(&g, 0, sizeof(g));
    int pct = -1;
    if (glob("/sys/class/power_supply/BAT*/capacity", 0, NULL, &g) == 0) {
        for (size_t i = 0; i < g.gl_pathc && pct < 0; i++) {
            FILE *f = fopen(g.gl_pathv[i], "r");
            if (!f) continue;
            int v = -1;
            if (fscanf(f, "%d", &v) == 1 && v >= 0 && v <= 100) pct = v;
            fclose(f);
        }
    }
    globfree(&g);
    return pct;
}

static int widget_disk_percent(void) {
    struct statvfs st;
    if (statvfs("/", &st) != 0 || st.f_blocks == 0) return -1;
    unsigned long long total = (unsigned long long)st.f_blocks;
    unsigned long long used = total - (unsigned long long)st.f_bfree;
    int pct = (int)(used * 100ULL / total);
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    return pct;
}

/* Combined RX+TX bytes/second over all non-loopback interfaces. */
static unsigned long long widget_net_rate(void) {
    static unsigned long long prev_bytes = 0;
    static uint64_t prev_ms = 0;
    FILE *f = fopen("/proc/net/dev", "r");
    if (!f) return 0;
    char line[512];
    if (!fgets(line, sizeof(line), f)) {
        /* skip header */
    }
    unsigned long long total = 0;
    while (fgets(line, sizeof(line), f)) {
        char *colon = strchr(line, ':');
        if (!colon) continue;
        char *name = line;
        while (*name == ' ' || *name == '\t') name++;
        if (!strncmp(name, "lo:", 3)) continue;
        unsigned long long rx = 0, tx = 0;
        if (sscanf(colon + 1,
                   "%llu %*s %*s %*s %*s %*s %*s %*s %llu", &rx,
                   &tx) == 2)
            total += rx + tx;
    }
    fclose(f);
    uint64_t now = dock_now_ms();
    unsigned long long rate = 0;
    if (prev_ms && now > prev_ms && total >= prev_bytes)
        rate = (total - prev_bytes) * 1000ULL / (now - prev_ms);
    prev_bytes = total;
    prev_ms = now;
    return rate;
}

static long long widget_uptime_seconds(void) {
    FILE *f = fopen("/proc/uptime", "r");
    if (!f) return -1;
    double up = 0;
    long long secs = -1;
    if (fscanf(f, "%lf", &up) == 1) secs = (long long)up;
    fclose(f);
    return secs;
}

/* Number of entries in the user's freedesktop trash. The trash can icon
 * switches to its "full" look when this is non-zero (macOS-style). */
static int widget_trash_count(void) {
    const char *xdg = getenv("XDG_DATA_HOME");
    const char *home = getenv("HOME");
    char path[1024];
    if (xdg && *xdg)
        snprintf(path, sizeof(path), "%s/Trash/files", xdg);
    else if (home && *home)
        snprintf(path, sizeof(path), "%s/.local/share/Trash/files", home);
    else
        return 0;
    DIR *dir = opendir(path);
    if (!dir) return 0;
    int count = 0;
    struct dirent *ent;
    while ((ent = readdir(dir))) {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..")) continue;
        if (++count > 0) break;
    }
    closedir(dir);
    return count;
}

bool dock_downloads_dir(char *buf, size_t n) {
    if (!buf || n == 0) return false;
    const char *dir = g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD);
    const char *home = g_get_home_dir();
    if (dir && *dir && (!home || strcmp(dir, home) != 0)) {
        snprintf(buf, n, "%s", dir);
        return true;
    }
    if (home && *home) {
        snprintf(buf, n, "%s/Downloads", home);
        return true;
    }
    return false;
}

void dock_get_system_info(WdSystemInfo *out) {
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->cpu_percent = widget_cpu_percent();
    out->mem_percent = widget_mem_percent();
    out->disk_percent = widget_disk_percent();
    out->battery_percent = widget_battery_percent();
    out->battery_present = out->battery_percent >= 0;
    out->net_rate = widget_net_rate();
    out->uptime_seconds = widget_uptime_seconds();
    out->cpu_count = (int)sysconf(_SC_NPROCESSORS_ONLN);
    if (out->cpu_count < 1) out->cpu_count = 1;

    FILE *f = fopen("/proc/loadavg", "r");
    if (f) {
        int parsed = fscanf(f, "%lf %lf %lf", &out->load1, &out->load5,
                            &out->load15);
        (void)parsed;
        fclose(f);
    }

    FILE *mf = fopen("/proc/meminfo", "r");
    if (mf) {
        char line[256];
        double total_kb = 0, avail_kb = 0, free_kb = 0, buffers_kb = 0,
               cached_kb = 0;
        while (fgets(line, sizeof(line), mf)) {
            double v = 0;
            if (sscanf(line, "MemTotal: %lf kB", &v) == 1) total_kb = v;
            else if (sscanf(line, "MemAvailable: %lf kB", &v) == 1)
                avail_kb = v;
            else if (sscanf(line, "MemFree: %lf kB", &v) == 1) free_kb = v;
            else if (sscanf(line, "Buffers: %lf kB", &v) == 1) buffers_kb = v;
            else if (sscanf(line, "Cached: %lf kB", &v) == 1) cached_kb = v;
        }
        fclose(mf);
        if (avail_kb <= 0) avail_kb = free_kb + buffers_kb + cached_kb;
        out->mem_total_gb = total_kb / (1024.0 * 1024.0);
        out->mem_used_gb =
            total_kb > avail_kb ? (total_kb - avail_kb) / (1024.0 * 1024.0)
                                : 0.0;
    }

    struct statvfs st;
    if (statvfs("/", &st) == 0 && st.f_blocks > 0) {
        double frsize = st.f_frsize > 0 ? (double)st.f_frsize : 4096.0;
        out->disk_total_gb =
            (double)st.f_blocks * frsize / (1024.0 * 1024.0 * 1024.0);
        out->disk_used_gb =
            (double)(st.f_blocks - st.f_bfree) * frsize /
            (1024.0 * 1024.0 * 1024.0);
    }

    glob_t bg;
    memset(&bg, 0, sizeof(bg));
    if (glob("/sys/class/power_supply/BAT*/status", 0, NULL, &bg) == 0) {
        for (size_t i = 0; i < bg.gl_pathc && !out->battery_status[0]; i++) {
            FILE *bf = fopen(bg.gl_pathv[i], "r");
            if (!bf) continue;
            if (fgets(out->battery_status, sizeof(out->battery_status), bf)) {
                char *nl = strchr(out->battery_status, '\n');
                if (nl) *nl = '\0';
            }
            fclose(bf);
        }
    }
    globfree(&bg);
    if (out->battery_status[0])
        out->battery_present = true;
}

bool dock_open_downloads(void) {
    char dir[1024];
    if (!dock_downloads_dir(dir, sizeof(dir))) return false;
    if (access(dir, F_OK) != 0) return false;
    char *q = g_shell_quote(dir);
    char *cmd = g_strdup_printf("xdg-open %s", q);
    bool ok = app_launch_command(cmd);
    g_free(cmd);
    if (!ok) {
        cmd = g_strdup_printf("gio open %s", q);
        ok = app_launch_command(cmd);
        g_free(cmd);
    }
    g_free(q);
    return ok;
}

void dock_set_open_settings(Dock *dock, void (*cb)(void *), void *userdata) {
    if (!dock) return;
    dock->open_settings = cb;
    dock->open_settings_data = userdata;
}

static void dock_icon_round_rect(cairo_t *cr, double x, double y, double w,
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

/* Small polished-metal bar used for the trash can's rim and lid. */
static void dock_trash_metal_bar(cairo_t *cr, double x, double y, double w,
                                 double h) {
    dock_icon_round_rect(cr, x, y, w, h, h / 2.0);
    cairo_pattern_t *g = cairo_pattern_create_linear(0, y, 0, y + h);
    cairo_pattern_add_color_stop_rgba(g, 0.0, 1.0, 1.0, 1.0, 1.0);
    cairo_pattern_add_color_stop_rgba(g, 0.48, 0.88, 0.90, 0.94, 0.98);
    cairo_pattern_add_color_stop_rgba(g, 1.0, 0.61, 0.64, 0.71, 0.98);
    cairo_set_source(cr, g);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.48);
    cairo_set_line_width(cr, 0.7);
    cairo_stroke(cr);
    cairo_pattern_destroy(g);
}

static void dock_trash_body_path(cairo_t *cr, double cx, double ty, double by,
                                 double top_hw, double bot_hw, double br) {
    cairo_new_path(cr);
    cairo_move_to(cr, cx - top_hw, ty);
    cairo_line_to(cr, cx - bot_hw, by - br);
    cairo_curve_to(cr, cx - bot_hw, by, cx - bot_hw + br, by,
                   cx - bot_hw + br, by);
    cairo_line_to(cr, cx + bot_hw - br, by);
    cairo_curve_to(cr, cx + bot_hw, by, cx + bot_hw, by - br, cx + bot_hw,
                   by - br);
    cairo_line_to(cr, cx + top_hw, ty);
    cairo_close_path(cr);
}

/* macOS-inspired trash can: silver tapered body with vertical ribs, a rim,
 * a lid with an arched handle, and a shadow. When the trash is non-empty the
 * lid tilts open and crumpled paper peeks out. */
static void dock_paint_trash_icon(cairo_t *cr, double x, double y, double w,
                                  double h, bool full) {
    double s = w < h ? w : h;
    double cx = x + w / 2.0;
    double cy = y + h / 2.0 + 0.005 * s;
    double ty = cy - 0.185 * s, by = cy + 0.325 * s;
    double top_hw = 0.245 * s, bot_hw = 0.185 * s, br = 0.055 * s;

    cairo_save(cr);

    /* Soft shadow under the can. */
    cairo_save(cr);
    cairo_translate(cr, cx, by + 0.07 * s);
    cairo_scale(cr, 1.0, 0.24);
    cairo_arc(cr, 0, 0, 0.30 * s, 0, 2 * M_PI);
    cairo_set_source_rgba(cr, 0, 0, 0, 0.30);
    cairo_fill(cr);
    cairo_restore(cr);

    /* Papers sticking out of a full bin. */
    if (full) {
        cairo_pattern_t *pg = cairo_pattern_create_linear(
            0, ty - 0.16 * s, 0, ty + 0.02 * s);
        cairo_pattern_add_color_stop_rgba(pg, 0.0, 1.0, 0.995, 0.98, 1.0);
        cairo_pattern_add_color_stop_rgba(pg, 1.0, 0.80, 0.80, 0.78, 1.0);
        cairo_new_path(cr);
        cairo_move_to(cr, cx - 0.17 * s, ty + 0.02 * s);
        cairo_line_to(cr, cx - 0.19 * s, ty - 0.07 * s);
        cairo_line_to(cr, cx - 0.11 * s, ty - 0.13 * s);
        cairo_line_to(cr, cx - 0.02 * s, ty - 0.09 * s);
        cairo_line_to(cr, cx + 0.07 * s, ty - 0.15 * s);
        cairo_line_to(cr, cx + 0.15 * s, ty - 0.08 * s);
        cairo_line_to(cr, cx + 0.18 * s, ty + 0.02 * s);
        cairo_close_path(cr);
        cairo_set_source(cr, pg);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 0.35, 0.36, 0.38, 0.45);
        cairo_set_line_width(cr, 0.8);
        cairo_stroke(cr);
        cairo_set_source_rgba(cr, 0.50, 0.50, 0.48, 0.55);
        cairo_set_line_width(cr, 0.65);
        cairo_move_to(cr, cx - 0.11 * s, ty - 0.08 * s);
        cairo_line_to(cr, cx - 0.01 * s, ty - 0.015 * s);
        cairo_move_to(cr, cx + 0.04 * s, ty - 0.10 * s);
        cairo_line_to(cr, cx + 0.10 * s, ty - 0.03 * s);
        cairo_stroke(cr);
        cairo_pattern_destroy(pg);
    }

    /* Tapered bin body. */
    dock_trash_body_path(cr, cx, ty, by, top_hw, bot_hw, br);
    cairo_pattern_t *g = cairo_pattern_create_linear(0, ty, 0, by);
    cairo_pattern_add_color_stop_rgba(g, 0.0, 0.97, 0.98, 1.0, 0.97);
    cairo_pattern_add_color_stop_rgba(g, 0.40, 0.84, 0.86, 0.92, 0.96);
    cairo_pattern_add_color_stop_rgba(g, 0.75, 0.66, 0.69, 0.76, 0.94);
    cairo_pattern_add_color_stop_rgba(g, 1.0, 0.50, 0.53, 0.60, 0.94);
    cairo_set_source(cr, g);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.42);
    cairo_set_line_width(cr, 0.8);
    cairo_stroke(cr);

    /* Ribs, top inner shadow and cylindrical side shading, clipped to body. */
    cairo_save(cr);
    dock_trash_body_path(cr, cx, ty, by, top_hw, bot_hw, br);
    cairo_clip(cr);
    for (int i = -2; i <= 2; i++) {
        double t = (i / 2.0) * 0.84;
        double xt = cx + top_hw * t;
        double xb = cx + bot_hw * t;
        cairo_move_to(cr, xt, ty + 0.025 * s);
        cairo_line_to(cr, xb, by - 0.035 * s);
        cairo_set_source_rgba(cr, 0.28, 0.31, 0.37, 0.32);
        cairo_set_line_width(cr, 0.75);
        cairo_stroke(cr);
    }
    cairo_pattern_t *sg =
        cairo_pattern_create_linear(0, ty, 0, ty + 0.13 * s);
    cairo_pattern_add_color_stop_rgba(sg, 0.0, 0, 0, 0, 0.24);
    cairo_pattern_add_color_stop_rgba(sg, 1.0, 0, 0, 0, 0.0);
    cairo_set_source(cr, sg);
    cairo_rectangle(cr, cx - top_hw - 1, ty, top_hw * 2 + 2, 0.13 * s);
    cairo_fill(cr);
    cairo_pattern_destroy(sg);
    cairo_pattern_t *sh = cairo_pattern_create_linear(
        cx - top_hw, 0, cx + top_hw, 0);
    cairo_pattern_add_color_stop_rgba(sh, 0.0, 0, 0, 0, 0.26);
    cairo_pattern_add_color_stop_rgba(sh, 0.22, 0, 0, 0, 0.0);
    cairo_pattern_add_color_stop_rgba(sh, 0.78, 0, 0, 0, 0.0);
    cairo_pattern_add_color_stop_rgba(sh, 1.0, 0, 0, 0, 0.28);
    cairo_set_source(cr, sh);
    cairo_rectangle(cr, cx - top_hw - 1, ty - 1, top_hw * 2 + 2,
                    by - ty + 2);
    cairo_fill(cr);
    cairo_pattern_destroy(sh);
    cairo_restore(cr);
    cairo_pattern_destroy(g);

    /* Rim. */
    dock_trash_metal_bar(cr, cx - 0.275 * s, ty - 0.035 * s, 0.55 * s,
                         0.07 * s);

    /* Lid + arched handle (tilted when full). */
    double lid_cy = ty - (full ? 0.095 : 0.075) * s;
    cairo_save(cr);
    cairo_translate(cr, cx, lid_cy);
    if (full) cairo_rotate(cr, -0.26);
    cairo_set_source_rgba(cr, 0.86, 0.88, 0.93, 0.97);
    cairo_set_line_width(cr, 0.04 * s);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_new_sub_path(cr);
    cairo_arc(cr, 0, -0.02 * s, 0.07 * s, M_PI, 2 * M_PI);
    cairo_stroke(cr);
    dock_trash_metal_bar(cr, -0.30 * s, -0.035 * s, 0.60 * s, 0.07 * s);
    cairo_restore(cr);

    cairo_restore(cr);
}

static void dock_paint_widget_tile(cairo_t *cr, double x, double y,
                                   double w, double h) {
    double r = 9, xx = x + 2, yy = y + 2, ww = w - 4, hh = h - 4;
    cairo_save(cr);
    cairo_new_sub_path(cr);
    cairo_arc(cr, xx + ww - r, yy + r, r, -M_PI_2, 0);
    cairo_arc(cr, xx + ww - r, yy + hh - r, r, 0, M_PI_2);
    cairo_arc(cr, xx + r, yy + hh - r, r, M_PI_2, M_PI);
    cairo_arc(cr, xx + r, yy + r, r, M_PI, 3 * M_PI_2);
    cairo_close_path(cr);
    cairo_set_source_rgba(cr, 0.157, 0.165, 0.169, 0.88);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 0.267, 0.278, 0.275, 0.85);
    cairo_set_line_width(cr, 1);
    cairo_stroke(cr);
    cairo_restore(cr);
}

static void dock_paint_settings_icon(cairo_t *cr, double x, double y,
                                     double w, double h) {
    dock_paint_widget_tile(cr, x, y, w, h);
    double s = w < h ? w : h;
    double cx = x + w / 2.0, cy = y + h / 2.0;
    cairo_save(cr);
    cairo_set_source_rgba(cr, 0.92, 0.94, 0.97, 1.0);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_width(cr, s * 0.095);
    for (int i = 0; i < 8; i++) {
        double a = i * M_PI / 4.0;
        cairo_move_to(cr, cx + cos(a) * s * 0.205, cy + sin(a) * s * 0.205);
        cairo_line_to(cr, cx + cos(a) * s * 0.315, cy + sin(a) * s * 0.315);
        cairo_stroke(cr);
    }
    cairo_set_line_width(cr, s * 0.105);
    cairo_new_sub_path(cr);
    cairo_arc(cr, cx, cy, s * 0.175, 0, 2 * M_PI);
    cairo_stroke(cr);
    cairo_set_source_rgba(cr, 0.157, 0.165, 0.169, 0.96);
    cairo_new_sub_path(cr);
    cairo_arc(cr, cx, cy, s * 0.062, 0, 2 * M_PI);
    cairo_fill(cr);
    cairo_restore(cr);
}

static void dock_paint_downloads_icon(cairo_t *cr, double x, double y,
                                      double w, double h) {
    dock_paint_widget_tile(cr, x, y, w, h);
    double s = w < h ? w : h;
    double cx = x + w / 2.0, cy = y + h / 2.0;
    double fw = s * 0.56, fh = s * 0.40;
    double fx = cx - fw / 2.0, fy = cy - fh / 2.0 + s * 0.045;
    cairo_save(cr);
    /* Folder tab, then rounded body. */
    dock_icon_round_rect(cr, fx + s * 0.015, fy - s * 0.085, fw * 0.44,
                         s * 0.14, s * 0.035);
    cairo_set_source_rgba(cr, 0.30, 0.56, 0.96, 1.0);
    cairo_fill(cr);
    cairo_pattern_t *g = cairo_pattern_create_linear(fx, fy, fx + fw,
                                                      fy + fh);
    cairo_pattern_add_color_stop_rgba(g, 0.0, 0.38, 0.64, 1.0, 1.0);
    cairo_pattern_add_color_stop_rgba(g, 1.0, 0.16, 0.40, 0.84, 1.0);
    dock_icon_round_rect(cr, fx, fy, fw, fh, s * 0.065);
    cairo_set_source(cr, g);
    cairo_fill_preserve(cr);
    cairo_pattern_destroy(g);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.28);
    cairo_set_line_width(cr, 1);
    cairo_stroke(cr);

    /* Downward arrow. */
    cairo_set_source_rgba(cr, 1, 1, 1, 0.96);
    cairo_set_line_width(cr, s * 0.065);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_move_to(cr, cx, fy + fh * 0.20);
    cairo_line_to(cr, cx, fy + fh * 0.66);
    cairo_stroke(cr);
    cairo_move_to(cr, cx - fw * 0.16, fy + fh * 0.49);
    cairo_line_to(cr, cx, fy + fh * 0.69);
    cairo_line_to(cr, cx + fw * 0.16, fy + fh * 0.49);
    cairo_stroke(cr);
    cairo_restore(cr);
}

static void dock_paint_datetime_icon(cairo_t *cr, double x, double y,
                                     double w, double h) {
    dock_paint_widget_tile(cr, x, y, w, h);
    time_t now = time(NULL);
    struct tm tmv;
    localtime_r(&now, &tmv);
    static const char *wdays[7] = { "周日", "周一", "周二", "周三",
                                    "周四", "周五", "周六" };
    char top[64], bottom[16];
    snprintf(top, sizeof(top), "%02d/%02d %s", tmv.tm_mon + 1, tmv.tm_mday,
             wdays[tmv.tm_wday % 7]);
    strftime(bottom, sizeof(bottom), "%H:%M", &tmv);

    double cx = x + w / 2.0;
    double base = w < h ? w : h;
    double top_sz = w > h ? base * 0.22 : base * 0.18;
    double bottom_sz = base * 0.34;
    cairo_set_source_rgba(cr, 0.769, 0.780, 0.773, 0.95);
    text_set_font(cr, top_sz, 0);
    double tw = text_width(top_sz, top);
    text_draw(cr, cx - tw / 2.0, y + h * 0.36, top);
    cairo_set_source_rgba(cr, 0.890, 0.890, 0.890, 1.0);
    text_set_font(cr, bottom_sz, 1);
    tw = text_width(bottom_sz, bottom);
    text_draw(cr, cx - tw / 2.0, y + h * 0.76, bottom);
}

/* Fill the compact label/value pair for a system metric. Used by both the
 * legacy single-metric tiles and the merged 3x2 system monitor tile. */
static void dock_widget_metric_text(int kind, char *top, size_t tn,
                                    char *bottom, size_t bn) {
    int value = -1;
    bool percent = false;
    if (tn) top[0] = '\0';
    if (bn) bottom[0] = '\0';
    switch (kind) {
    case WD_WIDGET_CPU:
        value = widget_cpu_percent();
        snprintf(top, tn, "%s", "CPU");
        percent = true;
        break;
    case WD_WIDGET_MEM:
        value = widget_mem_percent();
        snprintf(top, tn, "%s", "MEM");
        percent = true;
        break;
    case WD_WIDGET_DISK:
        value = widget_disk_percent();
        snprintf(top, tn, "%s", "DISK");
        percent = true;
        break;
    case WD_WIDGET_NET: {
        unsigned long long rate = widget_net_rate();
        snprintf(top, tn, "%s", "NET");
        if (rate >= 1048576ULL)
            snprintf(bottom, bn, "%.1fM", (double)rate / 1048576.0);
        else if (rate >= 1024ULL)
            snprintf(bottom, bn, "%lluK", rate / 1024ULL);
        else
            snprintf(bottom, bn, "%lluB", rate);
        break;
    }
    case WD_WIDGET_UPTIME: {
        long long up = widget_uptime_seconds();
        snprintf(top, tn, "%s", "UP");
        if (up < 0)
            snprintf(bottom, bn, "%s", "--");
        else if (up >= 86400)
            snprintf(bottom, bn, "%lldd%lldh", up / 86400,
                     (up % 86400) / 3600);
        else if (up >= 3600)
            snprintf(bottom, bn, "%lldh%lldm", up / 3600,
                     (up % 3600) / 60);
        else
            snprintf(bottom, bn, "%lldm", up / 60);
        break;
    }
    case WD_WIDGET_BATTERY:
        value = widget_battery_percent();
        snprintf(top, tn, "%s", "BAT");
        percent = true;
        break;
    default:
        break;
    }
    if (percent) {
        if (value >= 0)
            snprintf(bottom, bn, "%d%%", value);
        else
            snprintf(bottom, bn, "%s", "--");
    }
}

static void dock_paint_sysmon_icon(cairo_t *cr, double x, double y, double w,
                                   double h) {
    static const int kinds[6] = { WD_WIDGET_CPU,     WD_WIDGET_MEM,
                                  WD_WIDGET_DISK,    WD_WIDGET_NET,
                                  WD_WIDGET_UPTIME,  WD_WIDGET_BATTERY };
    dock_paint_widget_tile(cr, x, y, w, h);
    bool wide = w >= h;
    int cols = wide ? 3 : 1;
    int rows = wide ? 2 : 6;
    double pad_x = 4, pad_y = 3;
    double inner_w = w - pad_x * 2, inner_h = h - pad_y * 2;
    double cell_w = inner_w / cols, cell_h = inner_h / rows;
    double base = w < h ? w : h;
    double label_sz = base * 0.16;
    double value_sz = base * 0.22;
    if (label_sz < 5.5) label_sz = 5.5;
    if (value_sz < 7.5) value_sz = 7.5;

    /* Thin separators keep the mini grid readable. */
    cairo_set_source_rgba(cr, 1, 1, 1, 0.075);
    for (int c = 1; c < cols; c++) {
        double lx = x + pad_x + c * cell_w;
        cairo_rectangle(cr, lx, y + pad_y + 2, 1, inner_h - 4);
        cairo_fill(cr);
    }
    for (int r = 1; r < rows; r++) {
        double ly = y + pad_y + r * cell_h;
        cairo_rectangle(cr, x + pad_x + 2, ly, inner_w - 4, 1);
        cairo_fill(cr);
    }

    for (int i = 0; i < 6; i++) {
        int col = i % cols, row = i / cols;
        double ccx = x + pad_x + col * cell_w + cell_w / 2.0;
        double top_y = y + pad_y + row * cell_h;
        char top[32], bottom[32];
        dock_widget_metric_text(kinds[i], top, sizeof(top), bottom,
                                sizeof(bottom));
        cairo_set_source_rgba(cr, 0.740, 0.752, 0.752, 0.95);
        text_set_font(cr, label_sz, 0);
        double tw = text_width(label_sz, top);
        text_draw(cr, ccx - tw / 2.0, top_y + cell_h * 0.34, top);
        cairo_set_source_rgba(cr, 0.900, 0.900, 0.900, 1.0);
        text_set_font(cr, value_sz, 1);
        tw = text_width(value_sz, bottom);
        text_draw(cr, ccx - tw / 2.0, top_y + cell_h * 0.90, bottom);
    }
}

static void dock_paint_widget(cairo_t *cr, const WdDockItem *it) {
    double x = it->x, y = it->y, w = it->w, h = it->h;
    if (it->widget_kind == WD_WIDGET_TRASH) {
        dock_paint_trash_icon(cr, x, y, w, h, widget_trash_count() > 0);
        return;
    }
    if (it->widget_kind == WD_WIDGET_SETTINGS) {
        dock_paint_settings_icon(cr, x, y, w, h);
        return;
    }
    if (it->widget_kind == WD_WIDGET_DOWNLOADS) {
        dock_paint_downloads_icon(cr, x, y, w, h);
        return;
    }
    if (it->widget_kind == WD_WIDGET_DATETIME) {
        dock_paint_datetime_icon(cr, x, y, w, h);
        return;
    }
    if (it->widget_kind == WD_WIDGET_SYSMON) {
        dock_paint_sysmon_icon(cr, x, y, w, h);
        return;
    }
    dock_paint_widget_tile(cr, x, y, w, h);

    char top[64] = "", bottom[64] = "";
    switch (it->widget_kind) {
    case WD_WIDGET_CLOCK: {
        time_t now = time(NULL);
        struct tm tmv;
        localtime_r(&now, &tmv);
        strftime(top, sizeof(top), "%m/%d", &tmv);
        strftime(bottom, sizeof(bottom), "%H:%M", &tmv);
        break;
    }
    case WD_WIDGET_DATE: {
        time_t now = time(NULL);
        struct tm tmv;
        localtime_r(&now, &tmv);
        static const char *wdays[7] = { "周日", "周一", "周二", "周三",
                                        "周四", "周五", "周六" };
        snprintf(top, sizeof(top), "%s", wdays[tmv.tm_wday % 7]);
        strftime(bottom, sizeof(bottom), "%m/%d", &tmv);
        break;
    }
    case WD_WIDGET_CPU:
    case WD_WIDGET_MEM:
    case WD_WIDGET_DISK:
    case WD_WIDGET_NET:
    case WD_WIDGET_UPTIME:
    case WD_WIDGET_BATTERY:
        dock_widget_metric_text(it->widget_kind, top, sizeof(top), bottom,
                                sizeof(bottom));
        break;
    default:
        break;
    }
    double cx = x + w / 2.0;
    cairo_set_source_rgba(cr, 0.769, 0.780, 0.773, 0.95);
    text_set_font(cr, 9.0, 0);
    double tw = text_width(9.0, top);
    text_draw(cr, cx - tw / 2.0, y + h * 0.36, top);
    cairo_set_source_rgba(cr, 0.890, 0.890, 0.890, 1.0);
    text_set_font(cr, 12.5, 1);
    tw = text_width(12.5, bottom);
    text_draw(cr, cx - tw / 2.0, y + h * 0.76, bottom);
}

void dock_paint_widget_preview(cairo_t *cr, int kind, double x, double y,
                               double w, double h) {
    WdDockItem tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.source = WD_ITEM_WIDGET;
    tmp.widget_kind = kind;
    tmp.x = (int)x;
    tmp.y = (int)y;
    tmp.w = (int)w;
    tmp.h = (int)h;
    dock_paint_widget(cr, &tmp);
}

static const char *widget_kind_label(int kind) {
    switch (kind) {
    case WD_WIDGET_CLOCK:   return "时钟";
    case WD_WIDGET_DATE:    return "日期";
    case WD_WIDGET_CPU:     return "CPU";
    case WD_WIDGET_MEM:     return "内存";
    case WD_WIDGET_DISK:    return "磁盘";
    case WD_WIDGET_NET:     return "网络";
    case WD_WIDGET_UPTIME:  return "运行时间";
    case WD_WIDGET_BATTERY: return "电池";
    case WD_WIDGET_TRASH:   return "回收站";
    case WD_WIDGET_SETTINGS: return "设置";
    case WD_WIDGET_DOWNLOADS: return "下载文件夹";
    case WD_WIDGET_DATETIME: return "时间日期";
    case WD_WIDGET_SYSMON: return "系统监视";
    default:                return "小组件";
    }
}

static const char *dock_item_label(const WdDockItem *it) {
    if (!it) return NULL;
    if (it->source == WD_ITEM_LAUNCHER)
        return it->launcher_name ? it->launcher_name : it->launch_cmd;
    if (it->source == WD_ITEM_WIDGET)
        return widget_kind_label(it->widget_kind);
    if (it->app && it->app->name && *it->app->name) return it->app->name;
    return item_match_id(it);
}

/* Items that can be removed from the dock (backed by a [layout] entry). */
static bool dock_item_removable(const WdDockItem *it) {
    return it && it->layout_index >= 0 &&
           it->source != WD_ITEM_DIVIDER && it->source != WD_ITEM_RUNNING;
}

static void dock_remove_badge_center(const WdDockItem *it, double *cx,
                                     double *cy) {
    *cx = it->x + 5.0;
    *cy = it->y + 5.0;
}

static bool dock_edit_badge_hit(const Dock *dock, const WdDockItem *it, int x,
                                int y) {
    if (!dock->edit_mode || !dock_item_removable(it)) return false;
    double cx, cy;
    dock_remove_badge_center(it, &cx, &cy);
    double dx = x - cx, dy = y - cy;
    return dx * dx + dy * dy <= 13.0 * 13.0;
}

/* Paint the glyph/content of one item (divider, widget, icon, placeholder). */
static void dock_paint_item_glyph(Dock *dock, cairo_t *cr,
                                  const WdDockItem *it, int scale) {
    WaydockConfig *cfg = dock->cfg;
    double x = it->x, y = it->y, w = it->w, h = it->h;
    double cx = x + w / 2.0, cy = y + h / 2.0;
    if (it->source == WD_ITEM_DIVIDER) {
        bool horiz = (cfg->position == WD_POS_BOTTOM ||
                      cfg->position == WD_POS_TOP);
        cairo_save(cr);
        cairo_set_source_rgba(cr, 1, 1, 1, 0.30);
        cairo_set_line_width(cr, 1.5);
        if (horiz) {
            cairo_move_to(cr, cx + 0.5, cy - h * 0.35);
            cairo_line_to(cr, cx + 0.5, cy + h * 0.35);
        } else {
            cairo_move_to(cr, cx - w * 0.35, cy + 0.5);
            cairo_line_to(cr, cx + w * 0.35, cy + 0.5);
        }
        cairo_stroke(cr);
        cairo_restore(cr);
        return;
    }
    if (it->source == WD_ITEM_WIDGET) {
        dock_paint_widget(cr, it);
        return;
    }
    if (it->icon) {
        cairo_save(cr);
        cairo_translate(cr, it->x, it->y);
        cairo_scale(cr, 1.0 / scale, 1.0 / scale);
        cairo_set_source_surface(cr, it->icon, 0, 0);
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
        cairo_paint(cr);
        cairo_restore(cr);
        return;
    }
    /* No icon available: neutral placeholder with the first letter. */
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

static void dock_paint_edit_badge(cairo_t *cr, const WdDockItem *it) {
    double cx, cy;
    dock_remove_badge_center(it, &cx, &cy);
    cairo_save(cr);
    cairo_new_sub_path(cr);
    cairo_arc(cr, cx, cy, 8.5, 0, 2 * M_PI);
    cairo_set_source_rgba(cr, 0, 0, 0, 0.35);
    cairo_fill(cr);
    cairo_new_sub_path(cr);
    cairo_arc(cr, cx, cy, 7.5, 0, 2 * M_PI);
    cairo_set_source_rgba(cr, 1.0, 0.27, 0.23, 1.0);
    cairo_fill(cr);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.95);
    cairo_set_line_width(cr, 2.0);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_move_to(cr, cx - 3.5, cy);
    cairo_line_to(cr, cx + 3.5, cy);
    cairo_stroke(cr);
    cairo_restore(cr);
}

/* Small pill widget used for tooltips and the edit-mode hint. */
static void dock_paint_pill(cairo_t *cr, double cx, double cy,
                            const char *text) {
    if (!text || !*text) return;
    text_set_font(cr, 12.0, 0);
    double tw = text_width(12.0, text);
    double pw = tw + 18.0, ph = 22.0;
    double px = cx - pw / 2.0, py = cy - ph / 2.0;
    double maxw = 0;
    (void)maxw;
    dock_icon_round_rect(cr, px, py, pw, ph, 6.0);
    cairo_set_source_rgba(cr, 0.890, 0.890, 0.890, 0.98);
    cairo_fill(cr);
    text_set_font(cr, 12.0, 0);
    cairo_set_source_rgba(cr, 0.118, 0.122, 0.125, 1.0);
    text_draw(cr, px + 9.0, py + ph / 2.0 + 4.5, text);
}


static void dock_paint_placeholder(cairo_t *cr, const WdDockItem *it) {
    dock_icon_round_rect(cr, it->x - 2, it->y - 2, it->w + 4, it->h + 4, 12);
    cairo_set_source_rgba(cr, 0.659, 0.780, 0.980, 0.14);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 0.659, 0.780, 0.980, 0.75);
    cairo_set_line_width(cr, 1.5);
    cairo_stroke(cr);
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

    bool horiz = (cfg->position == WD_POS_BOTTOM || cfg->position == WD_POS_TOP);
    int scale = dock_scale(dock);
    uint64_t now = dock_now_ms();

    for (int i = 0; i < dock->item_count; i++) {
        WdDockItem *it = &dock->items[i];

        /* The dragged item is drawn as a floating overlay below; leave a
         * highlighted drop slot at its target position. */
        if (dock->item_dragging && i == dock->drag_index) {
            dock_paint_placeholder(cr, it);
            continue;
        }

        bool hovered = !dock->edit_mode && i == dock->hover_index &&
                       dock->has_pointer;
        double as = (cfg->animations && it->anim_scale > 0.001)
                        ? it->anim_scale
                        : 1.0;
        double bx = 0, by = 0;
        if (cfg->animations) dock_bounce_offset(dock, it, now, &bx, &by);

        /* Hover magnification + launch bounce, pivoting around the icon. */
        cairo_save(cr);
        double cx = it->x + it->w / 2.0, cy = it->y + it->h / 2.0;
        double jiggle = 0.0;
        if (dock->edit_mode && it->source != WD_ITEM_DIVIDER) {
            double t = (double)(now - dock->edit_start_ms) / 1000.0;
            jiggle = sin(t * 7.0 + i * 0.9) * 0.028;
        }
        cairo_translate(cr, cx + bx, cy + by);
        if (jiggle != 0.0) cairo_rotate(cr, jiggle);
        cairo_scale(cr, as, as);
        cairo_translate(cr, -cx, -cy);

        /* hover highlight */
        if (hovered) {
            cairo_save(cr);
            dock_icon_round_rect(cr, it->x - 2, it->y - 2, it->w + 4,
                                 it->h + 4, 12);
            cairo_set_source_rgba(cr, 1, 1, 1, 0.12);
            cairo_fill(cr);
            cairo_restore(cr);
        }

        dock_paint_item_glyph(dock, cr, it, scale);
        cairo_restore(cr); /* end animation transform */

        /* Window-count badge (replaces the old single running dot). */
        if (it->running && cfg->show_window_count && !dock->edit_mode) {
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

        if (dock->edit_mode && dock_item_removable(it))
            dock_paint_edit_badge(cr, it);
    }

    /* Floating dragged item following the pointer. */
    if (dock->item_dragging && dock->drag_index >= 0 &&
        dock->drag_index < dock->item_count) {
        WdDockItem tmp = dock->items[dock->drag_index];
        int lift = 6;
        if (horiz) {
            tmp.x = dock->drag_x - dock->drag_grab_dx;
            tmp.y = tmp.y + (cfg->position == WD_POS_BOTTOM ? -lift : lift);
        } else {
            tmp.y = dock->drag_y - dock->drag_grab_dy;
            tmp.x = tmp.x + (cfg->position == WD_POS_LEFT ? lift : -lift);
        }
        /* Keep the floating icon inside the dock surface while dragging
         * past an edge (no visual disappearance / removal). */
        if (horiz) {
            double minx = dock->strip_x + 2.0;
            double maxx = dock->strip_x + dock->strip_w - tmp.w - 2.0;
            if (tmp.x < minx) tmp.x = (int)minx;
            if (tmp.x > maxx) tmp.x = (int)maxx;
            if (tmp.y < 0) tmp.y = 0;
            if (tmp.y + tmp.h > dock->height) tmp.y = dock->height - tmp.h;
        } else {
            double miny = dock->strip_y + 2.0;
            double maxy = dock->strip_y + dock->strip_h - tmp.h - 2.0;
            if (tmp.y < miny) tmp.y = (int)miny;
            if (tmp.y > maxy) tmp.y = (int)maxy;
            if (tmp.x < 0) tmp.x = 0;
            if (tmp.x + tmp.w > dock->width) tmp.x = dock->width - tmp.w;
        }
        double ocx = tmp.x + tmp.w / 2.0, ocy = tmp.y + tmp.h / 2.0;

        cairo_save(cr);
        cairo_translate(cr, ocx, ocy);
        cairo_scale(cr, 1.0, 0.28);
        cairo_new_sub_path(cr);
        cairo_arc(cr, 0, 0, tmp.w * 0.55, 0, 2 * M_PI);
        cairo_set_source_rgba(cr, 0, 0, 0, 0.28);
        cairo_fill(cr);
        cairo_restore(cr);

        cairo_save(cr);
        cairo_translate(cr, ocx, ocy);
        cairo_scale(cr, 1.08, 1.08);
        cairo_translate(cr, -ocx, -ocy);
        dock_paint_item_glyph(dock, cr, &tmp, scale);
        cairo_restore(cr);
    }

    /* Tooltip for the hovered item (horizontal docks with animation
     * headroom) and an edit-mode hint. */
    if (horiz) {
        int headroom = cfg->position == WD_POS_BOTTOM
                           ? dock->strip_y
                           : dock->height - (dock->strip_y + dock->strip_h);
        if (headroom >= 24) {
            double py = cfg->position == WD_POS_BOTTOM
                            ? dock->strip_y - 14.0
                            : dock->strip_y + dock->strip_h + 14.0;
            if (dock->edit_mode && !dock->item_dragging) {
                const char *hint = "编辑 Dock：拖动排序 · 点击 − 移除";
                text_set_font(cr, 12.0, 0);
                if (text_width(12.0, hint) + 18.0 <= dock->width - 8.0)
                    dock_paint_pill(cr,
                                    dock->strip_x + dock->strip_w / 2.0, py,
                                    hint);
            } else if (!dock->edit_mode && !dock->item_dragging &&
                       dock->has_pointer && dock->hover_index >= 0 &&
                       dock->hover_index < dock->item_count) {
                const WdDockItem *hit = &dock->items[dock->hover_index];
                const char *label = hit->source == WD_ITEM_DIVIDER
                                        ? NULL
                                        : dock_item_label(hit);
                if (label && *label) {
                    text_set_font(cr, 12.0, 0);
                    double tw = text_width(12.0, label);
                    double pw = tw + 18.0;
                    if (pw > dock->width - 8.0) goto tooltip_done;
                    double cx = hit->x + hit->w / 2.0;
                    if (cx - pw / 2.0 < 4.0) cx = 4.0 + pw / 2.0;
                    if (cx + pw / 2.0 > dock->width - 4.0)
                        cx = dock->width - 4.0 - pw / 2.0;
                    dock_paint_pill(cr, cx, py, label);
                tooltip_done:;
                }
            }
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

    /* Divider item: remove this section separator directly from the dock. */
    if (it->source == WD_ITEM_DIVIDER) {
        items[n++] = (WdCtxItem){"删除此分隔线", WD_CTX_DIV_DELETE, true};
        if (dock->edit_mode)
            items[n++] = (WdCtxItem){"完成编辑", WD_CTX_DOCK_EDIT, true};
        items[n++] = (WdCtxItem){"设置", WD_CTX_SETTINGS, true};
        items[n++] = (WdCtxItem){"退出 Waydock", WD_CTX_QUIT, true};
        if (dock->menu->output != dock->output)
            dock->menu->output = dock->output;
        menu_show_context(dock->menu, dock_icon_anchor(dock, it), 0, items, n,
                          it);
        return;
    }

    /* Widget item: section editing + global actions. */
    if (it->source == WD_ITEM_WIDGET) {
        if (it->widget_kind == WD_WIDGET_TRASH)
            items[n++] = (WdCtxItem){"打开回收站", WD_CTX_OPEN_TRASH, true};
        else if (it->widget_kind == WD_WIDGET_DOWNLOADS)
            items[n++] =
                (WdCtxItem){"打开下载文件夹", WD_CTX_OPEN_DOWNLOADS, true};
        if (it->layout_index >= 0)
            items[n++] = (WdCtxItem){"从 Dock 移除", WD_CTX_ITEM_REMOVE, true};
        if (it->layout_index >= 0) {
            items[n++] =
                (WdCtxItem){"在左侧添加分隔线", WD_CTX_DIV_ADD_BEFORE, true};
            items[n++] =
                (WdCtxItem){"在右侧添加分隔线", WD_CTX_DIV_ADD_AFTER, true};
        }
        if (dock->edit_mode)
            items[n++] = (WdCtxItem){"完成编辑", WD_CTX_DOCK_EDIT, true};
        items[n++] = (WdCtxItem){"设置", WD_CTX_SETTINGS, true};
        items[n++] = (WdCtxItem){"退出 Waydock", WD_CTX_QUIT, true};
        if (dock->menu->output != dock->output)
            dock->menu->output = dock->output;
        menu_show_context(dock->menu, dock_icon_anchor(dock, it), 0, items, n,
                          it);
        return;
    }

    /* Launcher items have a short menu (launch / settings / quit). */
    if (it->source == WD_ITEM_LAUNCHER) {
        items[n++] = (WdCtxItem){"启动", WD_CTX_LAUNCH, true};
        if (it->layout_index >= 0)
            items[n++] = (WdCtxItem){"从 Dock 移除", WD_CTX_ITEM_REMOVE, true};
        if (it->layout_index >= 0) {
            items[n++] =
                (WdCtxItem){"在左侧添加分隔线", WD_CTX_DIV_ADD_BEFORE, true};
            items[n++] =
                (WdCtxItem){"在右侧添加分隔线", WD_CTX_DIV_ADD_AFTER, true};
        }
        if (dock->edit_mode)
            items[n++] = (WdCtxItem){"完成编辑", WD_CTX_DOCK_EDIT, true};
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
    if (it->layout_index >= 0) {
        items[n++] =
            (WdCtxItem){"在左侧添加分隔线", WD_CTX_DIV_ADD_BEFORE, true};
            items[n++] =
                (WdCtxItem){"在右侧添加分隔线", WD_CTX_DIV_ADD_AFTER, true};
    }
    if (dock->edit_mode)
        items[n++] = (WdCtxItem){"完成编辑", WD_CTX_DOCK_EDIT, true};
    items[n++] = (WdCtxItem){"设置", WD_CTX_SETTINGS, true};
    items[n++] = (WdCtxItem){"退出 Waydock", WD_CTX_QUIT, true};

    /* Show on this dock's monitor. */
    if (dock->menu->output != dock->output)
        dock->menu->output = dock->output;
    menu_show_context(dock->menu, dock_icon_anchor(dock, it), 0, items, n, it);
}

/* Absolute output position of a point given in dock-surface coordinates
 * (along the dock's free axis). */
static int dock_point_anchor(const Dock *dock, int sx, int sy) {
    int ow = dock->output ? dock->output->logical_width
                          : dock->wl->output_width_logical;
    int oh = dock->output ? dock->output->logical_height
                          : dock->wl->output_height_logical;
    if (ow <= 0) ow = 1700;
    if (oh <= 0) oh = 1000;
    bool horiz = (dock->cfg->position == WD_POS_BOTTOM ||
                  dock->cfg->position == WD_POS_TOP);
    if (horiz) {
        int left;
        if (dock->cfg->alignment == WD_ALIGN_START)
            left = dock->cfg->margin;
        else if (dock->cfg->alignment == WD_ALIGN_END)
            left = ow - dock->width - dock->cfg->margin;
        else
            left = (ow - dock->width) / 2;
        return left + sx;
    }
    int top;
    if (dock->cfg->alignment == WD_ALIGN_START)
        top = dock->cfg->margin;
    else if (dock->cfg->alignment == WD_ALIGN_END)
        top = oh - dock->height - dock->cfg->margin;
    else
        top = (oh - dock->height) / 2;
    return top + sy;
}

/* Right-click menu on the dock background (or on non-app items). The menu
 * cookie is the Dock pointer so main.c can open settings for this output. */
static void dock_show_dock_menu(Dock *dock, int sx, int sy) {
    if (!dock->menu) return;
    WdCtxItem items[6];
    int n = 0;
    items[n++] = dock->edit_mode
                     ? (WdCtxItem){"完成编辑", WD_CTX_DOCK_EDIT, true}
                     : (WdCtxItem){"编辑 Dock", WD_CTX_DOCK_EDIT, true};
    items[n++] = (WdCtxItem){"添加小组件…", WD_CTX_ADD_WIDGET, true};
    items[n++] = (WdCtxItem){"在末尾添加分隔线", WD_CTX_DIV_ADD_END, true};
    if (update_available()) {
        static char update_label[128];
        snprintf(update_label, sizeof(update_label),
                 "发现新版本 %s（打开下载页）",
                 update_latest_version() ? update_latest_version() : "");
        items[n++] = (WdCtxItem){update_label, WD_CTX_OPEN_RELEASE, true};
    }
    items[n++] = (WdCtxItem){"设置", WD_CTX_SETTINGS, true};
    items[n++] = (WdCtxItem){"退出 Waydock", WD_CTX_QUIT, true};
    if (dock->menu->output != dock->output)
        dock->menu->output = dock->output;
    menu_show_context(dock->menu, dock_point_anchor(dock, sx, sy), 0, items, n,
                      dock);
}

static bool dock_launch_trash_with(const char *prog, const char *uri) {
    if (!prog || !*prog) return false;
    char *path = g_find_program_in_path(prog);
    if (!path) return false;
    g_free(path);
    char cmd[256];
    snprintf(cmd, sizeof(cmd), "%s %s", prog, uri);
    return app_launch_command(cmd);
}

/* Open the desktop trash. xdg-open often has no x-scheme-handler/trash
 * handler registered (and may fall back to an unrelated inode/directory
 * handler such as a terminal), so try real file managers explicitly first
 * and keep xdg-open/gio only as a last resort. */
bool dock_open_trash(void) {
    const char *desktop = g_getenv("XDG_CURRENT_DESKTOP");
    static const char *thunar_first[] = { "thunar", "nautilus", "nemo",
                                          "caja", "dolphin", "pcmanfm-qt",
                                          "pcmanfm", NULL };
    static const char *nautilus_first[] = { "nautilus", "thunar", "nemo",
                                            "caja", "dolphin", "pcmanfm-qt",
                                            "pcmanfm", NULL };
    static const char *dolphin_first[] = { "dolphin", "thunar", "nautilus",
                                           "nemo", "caja", "pcmanfm-qt",
                                           "pcmanfm", NULL };
    const char **order = thunar_first;
    if (desktop) {
        if (g_strstr_len(desktop, -1, "GNOME"))
            order = nautilus_first;
        else if (g_strstr_len(desktop, -1, "KDE"))
            order = dolphin_first;
    }
    for (int i = 0; order[i]; i++) {
        const char *uri =
            !strcmp(order[i], "dolphin") ? "trash:/" : "trash:///";
        if (dock_launch_trash_with(order[i], uri)) return true;
    }
    if (app_launch_command("xdg-open trash:///")) return true;
    if (app_launch_command("gio open trash:///")) return true;
    return false;
}

/* Persist the current item order into cfg->layout. Running items that are
 * not yet part of the layout become pinned layout entries at their new
 * position. main.c persists the config and rebuilds every dock afterwards. */
static void dock_commit_layout(Dock *dock) {
    WaydockConfig *cfg = dock->cfg;
    int cap = dock->item_count > 0 ? dock->item_count : 1;
    char **entries = calloc((size_t)cap, sizeof(char *));
    if (!entries) return;
    int n = 0;
    for (int i = 0; i < dock->item_count; i++) {
        WdDockItem *it = &dock->items[i];
        if (it->layout_spec && *it->layout_spec) {
            entries[n++] = strdup(it->layout_spec);
        } else if (it->source == WD_ITEM_RUNNING) {
            const char *id = NULL;
            if (it->app && it->app->id && *it->app->id)
                id = it->app->id;
            else if (it->match_id && *it->match_id)
                id = it->match_id;
            if (id) {
                size_t len = strlen(id) + 6;
                char *buf = malloc(len);
                if (buf) {
                    snprintf(buf, len, "app|%s", id);
                    entries[n++] = buf;
                }
            }
        }
    }
    config_layout_set(cfg, entries, n);
    for (int i = 0; i < n; i++) free(entries[i]);
    free(entries);
    dock->layout_dirty = true;
}

/* Move the dragged item past neighbours as the pointer crosses them. */
static void dock_reorder_drag(Dock *dock, int x, int y) {
    if (dock->drag_index < 0 || dock->drag_index >= dock->item_count) return;
    bool horiz = (dock->cfg->position == WD_POS_BOTTOM ||
                  dock->cfg->position == WD_POS_TOP);
    int axis = horiz ? x : y;
    bool moved = false;
    int di = dock->drag_index;
    while (di > 0) {
        WdDockItem *prev = &dock->items[di - 1];
        int center = horiz ? prev->x + prev->w / 2 : prev->y + prev->h / 2;
        if (axis >= center) break;
        WdDockItem tmp = dock->items[di];
        dock->items[di] = dock->items[di - 1];
        dock->items[di - 1] = tmp;
        di--;
        moved = true;
    }
    while (di + 1 < dock->item_count) {
        WdDockItem *next = &dock->items[di + 1];
        int center = horiz ? next->x + next->w / 2 : next->y + next->h / 2;
        if (axis <= center) break;
        WdDockItem tmp = dock->items[di];
        dock->items[di] = dock->items[di + 1];
        dock->items[di + 1] = tmp;
        di++;
        moved = true;
    }
    if (moved) {
        dock->drag_index = di;
        dock->drag_moved = true;
        dock_layout(dock);
        dock->hover_index = -1;
        dock->dirty = true;
    }
}

/* Normal left-click activation of an item (after release without dragging). */
static void dock_activate_item(Dock *dock, WdDockItem *it) {
    if (!it) return;
    if (it->source == WD_ITEM_WIDGET) {
        if (it->widget_kind == WD_WIDGET_SETTINGS) {
            if (dock->open_settings)
                dock->open_settings(dock->open_settings_data);
            dock_animate_launch(dock, it);
            return;
        }
        if (dock->menu) {
            if (dock->menu->output != dock->output)
                dock->menu->output = dock->output;
            menu_show_widget_detail(dock->menu, it->widget_kind,
                                    dock_icon_anchor(dock, it), 0);
        } else if (it->widget_kind == WD_WIDGET_TRASH) {
            dock_open_trash();
        } else if (it->widget_kind == WD_WIDGET_DOWNLOADS) {
            dock_open_downloads();
        }
        dock_animate_launch(dock, it);
        return;
    }
    if (it->source == WD_ITEM_DIVIDER) return;
    if (it->source == WD_ITEM_LAUNCHER) {
        if (it->launch_cmd && *it->launch_cmd)
            app_launch_command(it->launch_cmd);
        dock_animate_launch(dock, it);
        return;
    }
    const char *appid = item_match_id(it);
    if (dock->cfg->click_activate && it->running && appid) {
        if (it->window_count > 1 && dock->menu) {
            if (dock->menu->output != dock->output)
                dock->menu->output = dock->output;
            menu_show(dock->menu, appid, dock_icon_anchor(dock, it), 0);
        } else {
            toplevel_activate_by_app_id(dock->toplevels, appid);
        }
    } else if (it->app) {
        app_launch(it->app);
    }
    dock_animate_launch(dock, it);
}

void dock_handle_click(Dock *dock, int x, int y, uint32_t button) {
    int hit = -1;
    for (int i = 0; i < dock->item_count; i++) {
        WdDockItem *it = &dock->items[i];
        if (x >= it->x && x < it->x + it->w && y >= it->y && y < it->y + it->h) {
            hit = i;
            break;
        }
    }
    /* Edit mode: clicking the red minus badge removes the item right away. */
    if (button == BTN_LEFT && dock->edit_mode) {
        for (int i = 0; i < dock->item_count; i++) {
            WdDockItem *it = &dock->items[i];
            if (!dock_edit_badge_hit(dock, it, x, y)) continue;
            config_layout_remove_at(dock->cfg, it->layout_index);
            dock->press_index = -1;
            dock->item_dragging = false;
            dock->drag_index = -1;
            dock->layout_dirty = true;
            dock->dirty = true;
            return;
        }
    }
    if (button == BTN_RIGHT) {
        dock->press_index = -1;
        dock->item_dragging = false;
        if (hit >= 0) {
            dock_show_context_menu(dock, &dock->items[hit]);
        } else {
            dock_show_dock_menu(dock, x, y);
        }
        return;
    }
    if (button != BTN_LEFT) return;
    /* Left press: remember the candidate item; a release without motion
     * activates it, motion past a small threshold starts drag-reordering. */
    dock->press_index = hit;
    dock->press_x = x;
    dock->press_y = y;
    dock->drag_index = -1;
    dock->drag_moved = false;
    dock->item_dragging = false;
}

void dock_handle_release(Dock *dock, int x, int y) {
    int idx = dock->press_index;
    dock->press_index = -1;
    if (dock->item_dragging) {
        (void)x;
        (void)y;
        dock->item_dragging = false;
        dock->drag_index = -1;
        dock->dirty = true;
        /* Dragging past the dock edge must not remove the item. Only commit
         * an actual reorder; otherwise the icon snaps back to its slot. */
        if (dock->drag_moved) dock_commit_layout(dock);
        dock->drag_moved = false;
        return;
    }
    if (!dock->edit_mode && idx >= 0 && idx < dock->item_count)
        dock_activate_item(dock, &dock->items[idx]);
}

void dock_handle_motion(Dock *dock, int x, int y) {
    if (dock->press_index >= 0) {
        if (!dock->item_dragging) {
            int dx = x - dock->press_x, dy = y - dock->press_y;
            if (dx * dx + dy * dy >= 36) {
                dock->item_dragging = true;
                dock->drag_index = dock->press_index;
                if (dock->drag_index >= dock->item_count)
                    dock->drag_index = dock->item_count - 1;
                if (dock->drag_index >= 0) {
                    WdDockItem *di = &dock->items[dock->drag_index];
                    dock->drag_grab_dx = dock->press_x - di->x;
                    dock->drag_grab_dy = dock->press_y - di->y;
                }
                dock->drag_x = x;
                dock->drag_y = y;
                dock->drag_moved = false;
                dock->hover_index = -1;
                dock->dirty = true;
            }
        }
        if (dock->item_dragging) {
            dock->drag_x = x;
            dock->drag_y = y;
            dock_reorder_drag(dock, x, y);
            dock->dirty = true;
            return;
        }
    }
    int hover = -1;
    for (int i = 0; i < dock->item_count; i++) {
        WdDockItem *it = &dock->items[i];
        if (it->source == WD_ITEM_DIVIDER) continue;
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

void dock_toggle_edit_mode(Dock *dock) {
    if (!dock) return;
    dock->edit_mode = !dock->edit_mode;
    dock->edit_start_ms = dock_now_ms();
    dock->item_dragging = false;
    dock->press_index = -1;
    dock->drag_index = -1;
    dock->drag_moved = false;
    dock->hover_index = -1;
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
    if (dock->edit_mode) active = true; /* jiggle animation */
    for (int i = 0; i < dock->item_count; i++) {
        WdDockItem *it = &dock->items[i];

        /* Hover magnification: hovered icon grows, neighbours slightly. */
        double target = 1.0;
        if (!dock->edit_mode && dock->cfg->animations &&
            it->source != WD_ITEM_DIVIDER &&
            dock->has_pointer && dock->hover_index >= 0) {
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
