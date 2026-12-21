#define _GNU_SOURCE
#include "dock.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <glib.h>

#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "menu.h"

#include <linux/input-event-codes.h>

/* ---------------- shm buffer helpers ---------------- */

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

/* Rebuild the item list from pinned config + current running windows.
 * The order is: pinned apps first (in config order), then running apps that
 * are not already pinned. */
void dock_rebuild_items(Dock *dock) {
    WaydockConfig *cfg = dock->cfg;
    dock_clear_items(dock);

    /* 1. Pinned apps (only if show_pinned). */
    if (cfg->show_pinned) {
        for (int i = 0; i < cfg->pinned_count; i++) {
            WdApp *app = dock_parse_pinned(cfg->pinned[i]);
            if (!app) continue;
            dock->items = realloc(dock->items, (dock->item_count + 1) * sizeof(WdDockItem));
            WdDockItem *it = &dock->items[dock->item_count++];
            memset(it, 0, sizeof(*it));
            it->app = app;
            it->match_id = strdup(item_match_id(it));
            it->pin_entry = strdup(cfg->pinned[i]);
            it->source = WD_ITEM_PINNED;
            it->icon = dock_load_icon(dock, app);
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
    int zone = horiz ? dock->height : dock->width;
    zwlr_layer_surface_v1_set_exclusive_zone(dock->layer_surface, zone);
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
    if (dock->buffer) wl_buffer_destroy(dock->buffer);
    if (dock->shm_data) munmap(dock->shm_data, dock->shm_size);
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

    int n = dock->item_count;
    if (n == 0) {
        dock->width = cfg->padding * 2 + cfg->border_width * 2;
        dock->height = cfg->padding * 2 + cfg->border_width * 2;
        return;
    }

    int icon = cfg->icon_size;
    int spacing = cfg->icon_spacing;
    int pad = cfg->padding;

    /* total content length */
    int content = n * icon + (n - 1) * spacing;
    int len = content + pad * 2 + cfg->border_width * 2;
    int thick = icon + pad * 2 + cfg->border_width * 2;

    if (cfg->width > 0) len = cfg->width;
    if (cfg->thickness > 0) thick = cfg->thickness;

    dock->width = horiz ? len : thick;
    dock->height = horiz ? thick : len;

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

    for (int i = 0; i < n; i++) {
        WdDockItem *it = &dock->items[i];
        if (horiz) {
            it->x = start + i * (icon + spacing);
            it->y = pad + cfg->border_width;
            it->w = icon;
            it->h = icon;
        } else {
            it->x = pad + cfg->border_width;
            it->y = start + i * (icon + spacing);
            it->w = icon;
            it->h = icon;
        }
    }
}

/* ---------------- rendering ---------------- */

static void dock_paint(Dock *dock, cairo_t *cr, int w, int h) {
    WaydockConfig *cfg = dock->cfg;

    /* background */
    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_restore(cr);

    /* rounded rect background */
    double r = cfg->corner_radius;
    cairo_new_sub_path(cr);
    cairo_arc(cr, w - r, r, r, -M_PI_2, 0);
    cairo_arc(cr, w - r, h - r, r, 0, M_PI_2);
    cairo_arc(cr, r, h - r, r, M_PI_2, M_PI);
    cairo_arc(cr, r, r, r, M_PI, 3 * M_PI_2);
    cairo_close_path(cr);

    double rr = ((cfg->bg_color >> 24) & 0xFF) / 255.0;
    double gg = ((cfg->bg_color >> 16) & 0xFF) / 255.0;
    double bb = ((cfg->bg_color >> 8) & 0xFF) / 255.0;
    double a = (cfg->bg_color & 0xFF) / 255.0;
    cairo_set_source_rgba(cr, rr, gg, bb, a);
    cairo_fill_preserve(cr);

    if (cfg->border_width > 0) {
        double br = ((cfg->border_color >> 24) & 0xFF) / 255.0;
        double bg = ((cfg->border_color >> 16) & 0xFF) / 255.0;
        double bb2 = ((cfg->border_color >> 8) & 0xFF) / 255.0;
        double ba = (cfg->border_color & 0xFF) / 255.0;
        cairo_set_source_rgba(cr, br, bg, bb2, ba);
        cairo_set_line_width(cr, cfg->border_width);
        cairo_stroke(cr);
    }

    /* icons */
    int scale = dock_scale(dock);
    for (int i = 0; i < dock->item_count; i++) {
        WdDockItem *it = &dock->items[i];

        /* hover highlight */
        bool hovered = (i == dock->hover_index) && dock->has_pointer;
        if (hovered) {
            cairo_save(cr);
            cairo_set_source_rgba(cr, 1, 1, 1, 0.15);
            cairo_new_sub_path(cr);
            cairo_arc(cr, it->x + it->w / 2.0, it->y + it->h / 2.0,
                      it->w / 2.0 + 4, 0, 2 * M_PI);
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
            cairo_arc(cr, it->x + it->w / 2.0, it->y + it->h / 2.0,
                      it->w / 2.0 - 4, 0, 2 * M_PI);
            cairo_fill(cr);

            const char *label = item_match_id(it);
            char ch[2] = {0, 0};
            if (label && *label) ch[0] = (char)g_ascii_toupper(label[0]);
            if (!ch[0]) ch[0] = '?';
            cairo_set_source_rgba(cr, 1, 1, 1, 1.0);
            cairo_select_font_face(cr, "sans", CAIRO_FONT_SLANT_NORMAL,
                                   CAIRO_FONT_WEIGHT_BOLD);
            cairo_set_font_size(cr, it->w * 0.55);
            cairo_text_extents_t te;
            cairo_text_extents(cr, ch, &te);
            cairo_move_to(cr, it->x + it->w / 2 - te.width / 2 - te.x_bearing,
                          it->y + it->h / 2 - te.height / 2 - te.y_bearing);
            cairo_show_text(cr, ch);
            cairo_restore(cr);
        }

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

void dock_render(Dock *dock) {
    /* Logical size. */
    int w = dock->width > 0 ? dock->width : 1;
    int h = dock->height > 0 ? dock->height : 1;

    /* Physical size: multiply by the output scale for HiDPI crispness. */
    int scale = dock_scale(dock);
    int pw = w * scale;
    int ph = h * scale;
    int stride = pw * 4;
    size_t size = (size_t)stride * ph;

    /* (Re)create the shm buffer when its dimensions change. Comparing only
     * shm_size is not enough: switching between horizontal and vertical
     * layouts swaps width/height, which keeps the pixel count identical but
     * changes the stride and row count. Reusing the old buffer then renders
     * garbage (and keeps the old orientation). */
    if (!dock->buffer || dock->shm_size != size ||
        dock->buf_pw != pw || dock->buf_ph != ph) {
        if (dock->buffer) {
            wl_buffer_destroy(dock->buffer);
            dock->buffer = NULL;
        }
        if (dock->shm_data) {
            munmap(dock->shm_data, dock->shm_size);
            dock->shm_data = NULL;
        }
        dock->shm_size = 0;

        int fd = create_shm_file(size);
        if (fd < 0) {
            fprintf(stderr, "waydock: failed to create shm file\n");
            return;
        }
        void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (data == MAP_FAILED) {
            fprintf(stderr, "waydock: mmap failed\n");
            close(fd);
            return;
        }
        struct wl_shm_pool *pool = wl_shm_create_pool(dock->wl->shm, fd, size);
        dock->buffer = wl_shm_pool_create_buffer(
            pool, 0, pw, ph, stride, WL_SHM_FORMAT_ARGB8888);
        wl_shm_pool_destroy(pool);
        close(fd);

        dock->shm_data = data;
        dock->shm_size = size;
        dock->buf_pw = pw;
        dock->buf_ph = ph;
    }

    cairo_surface_t *surf = cairo_image_surface_create_for_data(
        dock->shm_data, CAIRO_FORMAT_ARGB32, pw, ph, stride);
    cairo_t *cr = cairo_create(surf);
    /* Work in logical coordinates; the buffer is scale-times larger. */
    cairo_scale(cr, scale, scale);
    dock_paint(dock, cr, w, h);
    cairo_destroy(cr);
    cairo_surface_destroy(surf);

    wl_surface_set_buffer_scale(dock->surface, scale);
    wl_surface_attach(dock->surface, dock->buffer, 0, 0);
    wl_surface_damage(dock->surface, 0, 0, w, h);
    wl_surface_commit(dock->surface);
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
    bool pinned = (it->source == WD_ITEM_PINNED);

    if (!it->running)
        items[n++] = (WdCtxItem){"启动", WD_CTX_LAUNCH, true};
    else
        items[n++] = (WdCtxItem){"关闭全部窗口", WD_CTX_CLOSE_ALL, true};
    items[n++] = pinned ? (WdCtxItem){"取消固定", WD_CTX_UNPIN, true}
                        : (WdCtxItem){"固定到 Dock", WD_CTX_PIN, true};
    items[n++] = (WdCtxItem){"设置", WD_CTX_SETTINGS, true};
    items[n++] = (WdCtxItem){"退出", WD_CTX_QUIT, true};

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
        dock_render(dock);
    }
}

void dock_handle_leave(Dock *dock) {
    if (dock->hover_index != -1) {
        dock->hover_index = -1;
        dock_render(dock);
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
