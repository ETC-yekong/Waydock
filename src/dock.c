#define _GNU_SOURCE
#include "dock.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "wlr-layer-shell-unstable-v1-client-protocol.h"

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

bool dock_create(Dock *dock, WaylandState *wl, WaydockConfig *cfg,
                 WdToplevelState *toplevels) {
    memset(dock, 0, sizeof(*dock));
    dock->wl = wl;
    dock->cfg = cfg;
    dock->toplevels = toplevels;
    dock->hover_index = -1;

    dock->theme = icon_theme_resolve(cfg);

    /* Build items from pinned apps. */
    for (int i = 0; i < cfg->pinned_count; i++) {
        char *desktop = app_resolve_desktop(cfg->pinned[i]);
        if (!desktop) {
            fprintf(stderr, "waydock: could not resolve app '%s'\n",
                    cfg->pinned[i]);
            continue;
        }
        WdApp *app = calloc(1, sizeof(*app));
        if (!app_parse(desktop, app)) {
            fprintf(stderr, "waydock: failed to parse '%s'\n", desktop);
            free(desktop);
            free(app);
            continue;
        }
        free(desktop);

        dock->items = realloc(dock->items,
                              (dock->item_count + 1) * sizeof(WdDockItem));
        WdDockItem *it = &dock->items[dock->item_count++];
        memset(it, 0, sizeof(*it));
        it->app = app;
        it->icon = icon_load_or_fallback(&dock->theme, cfg,
                                         app_icon_name(app), cfg->icon_size);
    }

    /* Create the surface. */
    dock->surface = wl_compositor_create_surface(wl->compositor);
    wl_surface_add_listener(dock->surface, &surface_listener, dock);

    dock->layer_surface = zwlr_layer_shell_v1_get_layer_surface(
        wl->layer_shell, dock->surface, wl->output,
        wayland_layer_value(cfg->layer), "waydock");
    zwlr_layer_surface_v1_add_listener(dock->layer_surface, &layer_listener, dock);

    zwlr_layer_surface_v1_set_anchor(dock->layer_surface,
                                     wayland_anchor_value(cfg->position,
                                                          cfg->alignment));
    zwlr_layer_surface_v1_set_exclusive_zone(dock->layer_surface, 0);
    zwlr_layer_surface_v1_set_margin(dock->layer_surface, cfg->margin,
                                     cfg->margin, cfg->margin, cfg->margin);

    /* Keyboard interactivity is required to receive click activation focus. */
    zwlr_layer_surface_v1_set_keyboard_interactivity(dock->layer_surface, 0);

    dock_layout(dock);

    /* size along axis */
    int len = dock->width;  /* physical: scaled later by buffer_scale */
    int thick = dock->height;

    if (cfg->position == WD_POS_BOTTOM || cfg->position == WD_POS_TOP) {
        zwlr_layer_surface_v1_set_size(dock->layer_surface, (uint32_t)len,
                                       (uint32_t)thick);
    } else {
        zwlr_layer_surface_v1_set_size(dock->layer_surface, (uint32_t)thick,
                                       (uint32_t)len);
    }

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

    for (int i = 0; i < dock->item_count; i++) {
        if (dock->items[i].icon) cairo_surface_destroy(dock->items[i].icon);
        if (dock->items[i].app) app_free(dock->items[i].app);
        free(dock->items[i].app);
    }
    free(dock->items);
    icon_theme_free(&dock->theme);
    memset(dock, 0, sizeof(*dock));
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

    double a = ((cfg->bg_color >> 24) & 0xFF) / 255.0;
    double rr = ((cfg->bg_color >> 16) & 0xFF) / 255.0;
    double gg = ((cfg->bg_color >> 8) & 0xFF) / 255.0;
    double bb = (cfg->bg_color & 0xFF) / 255.0;
    cairo_set_source_rgba(cr, rr, gg, bb, a);
    cairo_fill_preserve(cr);

    if (cfg->border_width > 0) {
        double ba = ((cfg->border_color >> 24) & 0xFF) / 255.0;
        double br = ((cfg->border_color >> 16) & 0xFF) / 255.0;
        double bg = ((cfg->border_color >> 8) & 0xFF) / 255.0;
        double bb2 = (cfg->border_color & 0xFF) / 255.0;
        cairo_set_source_rgba(cr, br, bg, bb2, ba);
        cairo_set_line_width(cr, cfg->border_width);
        cairo_stroke(cr);
    }

    /* icons */
    for (int i = 0; i < dock->item_count; i++) {
        WdDockItem *it = &dock->items[i];
        if (!it->icon) continue;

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

        cairo_set_source_surface(cr, it->icon, it->x, it->y);
        cairo_paint(cr);

        /* running indicator dot */
        it->running = cfg->show_running &&
                      (it->app && toplevel_count_matching(
                                       dock->toplevels, it->app->wm_class ? it->app->wm_class : it->app->id) > 0);
        if (it->running) {
            cairo_save(cr);
            cairo_set_source_rgba(cr, 0.5, 0.7, 1.0, 0.9);
            double dot_r = 3;
            double cx = it->x + it->w / 2.0;
            if (cfg->position == WD_POS_BOTTOM)
                cairo_arc(cr, cx, dock->height - dot_r - 4, dot_r, 0, 2 * M_PI);
            else if (cfg->position == WD_POS_TOP)
                cairo_arc(cr, cx, dot_r + 4, dot_r, 0, 2 * M_PI);
            else if (cfg->position == WD_POS_LEFT)
                cairo_arc(cr, dot_r + 4, cx, dot_r, 0, 2 * M_PI);
            else
                cairo_arc(cr, dock->width - dot_r - 4, cx, dot_r, 0, 2 * M_PI);
            cairo_fill(cr);
            cairo_restore(cr);
        }
    }
}

void dock_render(Dock *dock) {
    int w = dock->width > 0 ? dock->width : 1;
    int h = dock->height > 0 ? dock->height : 1;
    int stride = w * 4;
    size_t size = (size_t)stride * h;

    /* (Re)create the shm buffer when its size changes. */
    if (!dock->buffer || dock->shm_size != size) {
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
            pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
        wl_shm_pool_destroy(pool);
        close(fd);

        dock->shm_data = data;
        dock->shm_size = size;
    }

    cairo_surface_t *surf = cairo_image_surface_create_for_data(
        dock->shm_data, CAIRO_FORMAT_ARGB32, w, h, stride);
    cairo_t *cr = cairo_create(surf);
    dock_paint(dock, cr, w, h);
    cairo_destroy(cr);
    cairo_surface_destroy(surf);

    wl_surface_attach(dock->surface, dock->buffer, 0, 0);
    wl_surface_damage(dock->surface, 0, 0, w, h);
    wl_surface_commit(dock->surface);
}

/* ---------------- input ---------------- */

void dock_handle_click(Dock *dock, int x, int y, uint32_t button) {
    (void)button;
    for (int i = 0; i < dock->item_count; i++) {
        WdDockItem *it = &dock->items[i];
        if (x >= it->x && x < it->x + it->w && y >= it->y && y < it->y + it->h) {
            if (!it->app) return;
            /* If running and click-activate, focus it; else launch. */
            if (dock->cfg->click_activate && it->running) {
                const char *appid = it->app->wm_class ? it->app->wm_class : it->app->id;
                toplevel_activate_by_app_id(dock->toplevels, appid);
            } else {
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
