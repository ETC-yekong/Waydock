#define _GNU_SOURCE
#include "menu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>

#include "text.h"
#include "icon.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#define MENU_ROW_H   34
#define MENU_WIN_ROW_H 88
#define MENU_WIN_W   400
#define MENU_MAX_W   420
#define MENU_PAD     8
#define MENU_GAP     8

/* ---------------- shm helper ---------------- */
static int create_shm_file(size_t size) {
#ifdef SYS_memfd_create
    int fd = (int)syscall(SYS_memfd_create, "waydock-menu", 0);
    if (fd >= 0) {
        if (ftruncate(fd, (off_t)size) == 0) return fd;
        close(fd);
    }
#endif
    const char *tmpdir = getenv("TMPDIR");
    if (!tmpdir || !*tmpdir) tmpdir = "/tmp";
    char name[512];
    snprintf(name, sizeof(name), "%s/waydock-menu-XXXXXX", tmpdir);
    int tfd = mkstemp(name);
    if (tfd < 0) return -1;
    unlink(name);
    if (ftruncate(tfd, (off_t)size) < 0) { close(tfd); return -1; }
    return tfd;
}

static int menu_scale(const WdMenu *m) {
    if (m->output) return m->output->scale > 0 ? m->output->scale : 1;
    return m->wl->output_scale > 0 ? m->wl->output_scale : 1;
}

/* ---------------- layer surface events ---------------- */
static void menu_layer_configure(void *data, struct zwlr_layer_surface_v1 *ls,
                                 uint32_t serial, uint32_t width, uint32_t height) {
    WdMenu *m = data;
    m->configured = true;
    m->width = (int)width;
    m->height = (int)height;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    menu_render(m);
}

static void menu_layer_closed(void *data, struct zwlr_layer_surface_v1 *ls) {
    (void)data;
    (void)ls;
    /* Compositor closed the surface. In normal operation this only happens
     * when we destroy it ourselves (via menu_teardown_surface), at which
     * point the listener is already detached. Keep this a no-op to avoid
     * dangling-pointer games. */
}

static const struct zwlr_layer_surface_v1_listener menu_layer_listener = {
    .configure = menu_layer_configure,
    .closed = menu_layer_closed,
};

/* ---------------- lifecycle ---------------- */

/* Create the layer surface for a popup instance. Called on every show after
 * a hide: destroying the old surface is the only way to guarantee that a
 * compositor (notably niri) cannot keep a stale popup buffer mapped at a
 * wrong position. */
static bool menu_create_surface(WdMenu *m) {
    if (m->surface) return true;
    m->surface = wl_compositor_create_surface(m->wl->compositor);
    struct wl_output *out = m->output ? m->output->output
                            : (m->wl->focused ? m->wl->focused->output : NULL);
    m->layer_surface = zwlr_layer_shell_v1_get_layer_surface(
        m->wl->layer_shell, m->surface, out,
        ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "waydock-menu");
    if (!m->layer_surface) {
        wl_surface_destroy(m->surface);
        m->surface = NULL;
        return false;
    }
    zwlr_layer_surface_v1_add_listener(m->layer_surface, &menu_layer_listener, m);
    zwlr_layer_surface_v1_set_exclusive_zone(m->layer_surface, -1);
    zwlr_layer_surface_v1_set_keyboard_interactivity(
        m->layer_surface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
    return true;
}

/* Tear down the current popup surface and its buffer completely. */
static void menu_teardown_surface(WdMenu *m) {
    if (m->buffer) {
        /* A buffer cannot be destroyed while the compositor still holds it;
         * wl_buffer_destroy queues the release internally in libwayland, so
         * this is safe after the surface itself is destroyed. */
        wl_buffer_destroy(m->buffer);
        m->buffer = NULL;
    }
    if (m->shm_data) {
        munmap(m->shm_data, m->shm_size);
        m->shm_data = NULL;
        m->shm_size = 0;
    }
    if (m->layer_surface) {
        zwlr_layer_surface_v1_destroy(m->layer_surface);
        m->layer_surface = NULL;
    }
    if (m->surface) {
        wl_surface_destroy(m->surface);
        m->surface = NULL;
    }
    m->configured = false;
}

/* ---------------- dismiss backdrop ---------------- */

/* Fullscreen transparent layer surface shown under the popup. It captures
 * clicks outside the menu so they can dismiss it (Wayland has no pointer grab
 * for regular layer surfaces). */

static void menu_render_dismiss(WdMenu *m);

static void dismiss_layer_configure(void *data, struct zwlr_layer_surface_v1 *ls,
                                    uint32_t serial, uint32_t width,
                                    uint32_t height) {
    WdMenu *m = data;
    m->dismiss_configured = true;
    m->dismiss_w = (int)width;
    m->dismiss_h = (int)height;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    menu_render_dismiss(m);
}

static void dismiss_layer_closed(void *data, struct zwlr_layer_surface_v1 *ls) {
    (void)data;
    (void)ls;
}

static const struct zwlr_layer_surface_v1_listener dismiss_layer_listener = {
    .configure = dismiss_layer_configure,
    .closed = dismiss_layer_closed,
};

static void menu_render_dismiss(WdMenu *m) {
    if (!m->dismiss_surface || !m->dismiss_configured) return;
    int scale = menu_scale(m);
    int w = m->dismiss_w > 0 ? m->dismiss_w : 1;
    int h = m->dismiss_h > 0 ? m->dismiss_h : 1;
    int pw = w * scale, ph = h * scale;
    int stride = pw * 4;
    size_t size = (size_t)stride * ph;

    if (!m->dismiss_buffer || m->dismiss_shm_size != size) {
        if (m->dismiss_buffer) {
            wl_buffer_destroy(m->dismiss_buffer);
            m->dismiss_buffer = NULL;
        }
        if (m->dismiss_shm) {
            munmap(m->dismiss_shm, m->dismiss_shm_size);
            m->dismiss_shm = NULL;
        }
        int fd = create_shm_file(size);
        if (fd < 0) return;
        void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (data == MAP_FAILED) {
            close(fd);
            return;
        }
        memset(data, 0, size); /* fully transparent */
        struct wl_shm_pool *pool = wl_shm_create_pool(m->wl->shm, fd, size);
        m->dismiss_buffer = wl_shm_pool_create_buffer(
            pool, 0, pw, ph, stride, WL_SHM_FORMAT_ARGB8888);
        wl_shm_pool_destroy(pool);
        close(fd);
        m->dismiss_shm = data;
        m->dismiss_shm_size = size;
    }
    wl_surface_set_buffer_scale(m->dismiss_surface, scale);
    wl_surface_attach(m->dismiss_surface, m->dismiss_buffer, 0, 0);
    wl_surface_damage(m->dismiss_surface, 0, 0, w, h);
    wl_surface_commit(m->dismiss_surface);
}

static bool menu_create_dismiss(WdMenu *m) {
    if (m->dismiss_surface) return true;
    m->dismiss_surface = wl_compositor_create_surface(m->wl->compositor);
    struct wl_output *out = m->output ? m->output->output
                            : (m->wl->focused ? m->wl->focused->output : NULL);
    m->dismiss_layer_surface = zwlr_layer_shell_v1_get_layer_surface(
        m->wl->layer_shell, m->dismiss_surface, out,
        ZWLR_LAYER_SHELL_V1_LAYER_TOP, "waydock-menu-dismiss");
    if (!m->dismiss_layer_surface) {
        wl_surface_destroy(m->dismiss_surface);
        m->dismiss_surface = NULL;
        return false;
    }
    zwlr_layer_surface_v1_add_listener(m->dismiss_layer_surface,
                                       &dismiss_layer_listener, m);
    zwlr_layer_surface_v1_set_exclusive_zone(m->dismiss_layer_surface, -1);
    zwlr_layer_surface_v1_set_keyboard_interactivity(
        m->dismiss_layer_surface,
        ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
    zwlr_layer_surface_v1_set_anchor(
        m->dismiss_layer_surface,
        ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
            ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
            ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_size(m->dismiss_layer_surface, 0, 0);
    m->dismiss_configured = false;
    wl_surface_commit(m->dismiss_surface);
    return true;
}

static void menu_teardown_dismiss(WdMenu *m) {
    if (m->dismiss_buffer) {
        wl_buffer_destroy(m->dismiss_buffer);
        m->dismiss_buffer = NULL;
    }
    if (m->dismiss_shm) {
        munmap(m->dismiss_shm, m->dismiss_shm_size);
        m->dismiss_shm = NULL;
        m->dismiss_shm_size = 0;
    }
    if (m->dismiss_layer_surface) {
        zwlr_layer_surface_v1_destroy(m->dismiss_layer_surface);
        m->dismiss_layer_surface = NULL;
    }
    if (m->dismiss_surface) {
        wl_surface_destroy(m->dismiss_surface);
        m->dismiss_surface = NULL;
    }
    m->dismiss_configured = false;
}

bool menu_init(WdMenu *m, WaylandState *wl, WaydockConfig *cfg,
               WdToplevelState *toplevels, WdOutput *output) {
    memset(m, 0, sizeof(*m));
    m->wl = wl;
    m->cfg = cfg;
    m->toplevels = toplevels;
    m->output = output;
    m->hover_index = -1;
    /* Surfaces are created lazily on show(). */
    return true;
}

void menu_destroy(WdMenu *m) {
    menu_teardown_surface(m);
    menu_teardown_dismiss(m);
    if (m->app_icon) cairo_surface_destroy(m->app_icon);
    free(m->app_id);
    memset(m, 0, sizeof(*m));
}

/* ---------------- context menu ---------------- */

void menu_set_ctx_cb(WdMenu *m, void (*cb)(void *, WdCtxAction, void *),
                     void *userdata) {
    m->ctx_cb = cb;
    m->ctx_cb_userdata = userdata;
}

void menu_show_context(WdMenu *m, int anchor_x, int anchor_y,
                       const WdCtxItem *items, int count, void *cookie) {
    (void)anchor_y; /* placement is output-relative, like menu_show */
    if (count <= 0 || count > WD_CTX_MAX_ITEMS) return;

    m->detail_active = false;
    m->detail_footer_hover = false;
    menu_teardown_surface(m);
    menu_teardown_dismiss(m);
    /* Backdrop first (lower layer), then the menu on top. */
    if (!menu_create_dismiss(m)) return;
    if (!menu_create_surface(m)) {
        menu_teardown_dismiss(m);
        return;
    }

    free(m->app_id);
    m->app_id = NULL;
    if (m->app_icon) {
        cairo_surface_destroy(m->app_icon);
        m->app_icon = NULL;
    }
    m->window_count = 0;
    m->ctx_count = count;
    m->ctx_cookie = cookie;
    for (int i = 0; i < count; i++) m->ctx_items[i] = items[i];

    m->anchor_x = anchor_x;
    m->hover_index = -1;

    /* Size: widest label. */
    cairo_surface_t *tmp = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    cairo_t *cr = cairo_create(tmp);
    text_set_font(cr, 13.0, 0);
    int maxw = 120;
    for (int i = 0; i < count; i++) {
        int w = (int)text_width(13.0, items[i].label) + MENU_PAD * 2 + 20;
        if (w > maxw) maxw = w;
    }
    cairo_destroy(cr);
    cairo_surface_destroy(tmp);
    if (maxw > MENU_MAX_W) maxw = MENU_MAX_W;
    int w = maxw;
    int h = MENU_PAD * 2 + count * MENU_ROW_H;

    /* Place above the dock edge like the selector, but at the clicked icon. */
    int output_w = m->output ? m->output->logical_width
                             : m->wl->output_width_logical;
    int output_h = m->output ? m->output->logical_height
                             : m->wl->output_height_logical;
    if (output_w <= 0) output_w = 1700;
    if (output_h <= 0) output_h = 1000;

    int margin_left = 0, margin_right = 0, margin_top = 0, margin_bottom = 0;
    uint32_t anchor = 0;
    switch (m->cfg->position) {
    case WD_POS_TOP:
        anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                 ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
        margin_top = m->cfg->thickness + m->cfg->margin + MENU_GAP;
        margin_left = anchor_x - w / 2;
        break;
    case WD_POS_LEFT:
        anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                 ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP;
        margin_left = m->cfg->thickness + m->cfg->margin + MENU_GAP;
        margin_top = anchor_x - h / 2;
        break;
    case WD_POS_RIGHT:
        anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT |
                 ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP;
        margin_right = m->cfg->thickness + m->cfg->margin + MENU_GAP;
        margin_top = anchor_x - h / 2;
        break;
    case WD_POS_BOTTOM:
    default:
        anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                 ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
        margin_bottom = m->cfg->thickness + m->cfg->margin + MENU_GAP;
        margin_left = anchor_x - w / 2;
        break;
    }
    if (margin_left < 0) margin_left = 0;
    if (margin_top < 0) margin_top = 0;
    if (margin_left + w > output_w) margin_left = output_w - w;
    if (margin_top + h > output_h) margin_top = output_h - h;

    zwlr_layer_surface_v1_set_anchor(m->layer_surface, anchor);
    zwlr_layer_surface_v1_set_margin(m->layer_surface,
                                     margin_top, margin_right,
                                     margin_bottom, margin_left);
    zwlr_layer_surface_v1_set_size(m->layer_surface, (uint32_t)w, (uint32_t)h);

    m->configured = false;
    m->visible = true;
    wl_surface_commit(m->surface);
}

/* ---------------- window selector ---------------- */

/* Measure the widest title to size the menu. */
static int menu_measure_width(WdMenu *m) {
    (void)m;
    return MENU_WIN_W;
}

void menu_show(WdMenu *m, const char *app_id, int anchor_x, int anchor_y) {
    (void)anchor_y; /* placement uses output-relative geometry below */
    m->detail_active = false;
    m->detail_footer_hover = false;
    m->ctx_count = 0; /* window selector replaces any context menu */
    m->window_count = toplevel_collect_matching(m->toplevels, app_id,
                                                m->windows, WD_MENU_MAX_ITEMS);
    if (m->window_count <= 0) return;  /* nothing to show */

    /* Always start with a fresh surface: any previous popup was fully torn
     * down on hide, so no stale content can survive. */
    menu_teardown_surface(m);
    menu_teardown_dismiss(m);
    if (!menu_create_dismiss(m)) return;
    if (!menu_create_surface(m)) {
        menu_teardown_dismiss(m);
        return;
    }

    free(m->app_id);
    m->app_id = strdup(app_id ? app_id : "");
    if (m->app_icon) {
        cairo_surface_destroy(m->app_icon);
        m->app_icon = NULL;
    }
    {
        WdIconTheme theme = icon_theme_resolve(m->cfg);
        int sz = 48 * menu_scale(m);
        m->app_icon = icon_load_or_fallback(&theme, m->cfg, app_id, sz);
        icon_theme_free(&theme);
    }

    m->anchor_x = anchor_x;
    m->hover_index = -1;

    int w = menu_measure_width(m);
    int h = MENU_PAD * 2 + m->window_count * MENU_WIN_ROW_H;

    /* Position: anchor to the same screen edge as the dock, using margins. */
    int output_w = m->output ? m->output->logical_width
                             : m->wl->output_width_logical;
    int output_h = m->output ? m->output->logical_height
                             : m->wl->output_height_logical;
    if (output_w <= 0) output_w = 1700;
    if (output_h <= 0) output_h = 1000;

    int margin_left = 0, margin_right = 0, margin_top = 0, margin_bottom = 0;
    uint32_t anchor = 0;

    /* IMPORTANT (wlr-layer-shell spec): margins for edges that are NOT
     * anchored have NO EFFECT -- the compositor centers the surface on that
     * axis instead. So we must anchor BOTH the dock's edge AND one edge of
     * the free axis, otherwise margin_left/right/top is ignored and the
     * popup lands at the screen center or a wrong place. */
    switch (m->cfg->position) {
    case WD_POS_TOP:
        anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                 ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
        margin_top = m->cfg->thickness + m->cfg->margin + MENU_GAP;
        margin_left = anchor_x - w / 2; /* absolute x of the icon */
        break;
    case WD_POS_LEFT:
        anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                 ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP;
        margin_left = m->cfg->thickness + m->cfg->margin + MENU_GAP;
        margin_top = anchor_x - h / 2; /* absolute y of the icon */
        break;
    case WD_POS_RIGHT:
        anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT |
                 ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP;
        margin_right = m->cfg->thickness + m->cfg->margin + MENU_GAP;
        margin_top = anchor_x - h / 2;
        break;
    case WD_POS_BOTTOM:
    default:
        anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                 ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
        margin_bottom = m->cfg->thickness + m->cfg->margin + MENU_GAP;
        margin_left = anchor_x - w / 2; /* absolute x of the icon */
        break;
    }

    /* Keep margins non-negative and within the output. */
    if (margin_left < 0) margin_left = 0;
    if (margin_top < 0) margin_top = 0;
    if (margin_left + w > output_w) margin_left = output_w - w;
    if (margin_top + h > output_h) margin_top = output_h - h;

    zwlr_layer_surface_v1_set_anchor(m->layer_surface, anchor);
    zwlr_layer_surface_v1_set_margin(m->layer_surface,
                                     margin_top, margin_right,
                                     margin_bottom, margin_left);
    zwlr_layer_surface_v1_set_size(m->layer_surface, (uint32_t)w, (uint32_t)h);

    m->configured = false;
    m->visible = true;
    wl_surface_commit(m->surface);
}

/* ---------------- widget detail panel ---------------- */

void menu_show_widget_detail(WdMenu *m, int widget_kind, int anchor_x,
                             int anchor_y) {
    (void)anchor_y;
    detail_fill(&m->detail, widget_kind);
    int w = detail_panel_width(&m->detail);
    int h = detail_panel_height(&m->detail);

    menu_teardown_surface(m);
    menu_teardown_dismiss(m);
    if (!menu_create_dismiss(m)) return;
    if (!menu_create_surface(m)) {
        menu_teardown_dismiss(m);
        return;
    }
    m->detail_active = true;
    m->detail_footer_hover = false;
    m->ctx_count = 0;
    m->window_count = 0;
    m->hover_index = -1;
    free(m->app_id);
    m->app_id = NULL;
    if (m->app_icon) {
        cairo_surface_destroy(m->app_icon);
        m->app_icon = NULL;
    }

    int output_w = m->output ? m->output->logical_width
                             : m->wl->output_width_logical;
    int output_h = m->output ? m->output->logical_height
                             : m->wl->output_height_logical;
    if (output_w <= 0) output_w = 1700;
    if (output_h <= 0) output_h = 1000;

    int margin_left = 0, margin_right = 0, margin_top = 0, margin_bottom = 0;
    uint32_t anchor = 0;
    switch (m->cfg->position) {
    case WD_POS_TOP:
        anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                 ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
        margin_top = m->cfg->thickness + m->cfg->margin + MENU_GAP;
        margin_left = anchor_x - w / 2;
        break;
    case WD_POS_LEFT:
        anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                 ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP;
        margin_left = m->cfg->thickness + m->cfg->margin + MENU_GAP;
        margin_top = anchor_x - h / 2;
        break;
    case WD_POS_RIGHT:
        anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT |
                 ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP;
        margin_right = m->cfg->thickness + m->cfg->margin + MENU_GAP;
        margin_top = anchor_x - h / 2;
        break;
    case WD_POS_BOTTOM:
    default:
        anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                 ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
        margin_bottom = m->cfg->thickness + m->cfg->margin + MENU_GAP;
        margin_left = anchor_x - w / 2;
        break;
    }
    if (margin_left < 0) margin_left = 0;
    if (margin_top < 0) margin_top = 0;
    if (margin_left + w > output_w) margin_left = output_w - w;
    if (margin_top + h > output_h) margin_top = output_h - h;

    zwlr_layer_surface_v1_set_anchor(m->layer_surface, anchor);
    zwlr_layer_surface_v1_set_margin(m->layer_surface, margin_top,
                                     margin_right, margin_bottom,
                                     margin_left);
    zwlr_layer_surface_v1_set_size(m->layer_surface, (uint32_t)w,
                                   (uint32_t)h);
    m->anchor_x = anchor_x;
    m->configured = false;
    m->visible = true;
    wl_surface_commit(m->surface);
}

void menu_hide(WdMenu *m) {
    if (!m->visible) return;
    m->visible = false;
    m->has_pointer = false;
    m->hover_index = -1;
    m->detail_active = false;
    m->detail_footer_hover = false;
    m->window_count = 0; /* stale toplevel pointers must never be drawn again */
    m->ctx_count = 0;    /* context entries are transient */
    if (m->app_icon) {
        cairo_surface_destroy(m->app_icon);
        m->app_icon = NULL;
    }

    /* Destroy the entire surface + buffer. Detaching with a NULL buffer or
     * shrinking to 1x1 left stale content mapped on niri, which then showed
     * the popup at a wrong position (beside the dock) covering other icons.
     * Destroying the wl_surface guarantees the compositor unmaps it fully. */
    menu_teardown_surface(m);
    menu_teardown_dismiss(m);

    if (m->on_close) m->on_close(m->on_close_data);
}

bool menu_is_visible(const WdMenu *m) { return m->visible; }

/* ---------------- rendering ---------------- */
static void menu_accent_color(cairo_t *cr, const WaydockConfig *cfg,
                              double alpha) {
    uint32_t c = cfg ? cfg->accent_color : 0x3584E4FFu;
    cairo_set_source_rgba(cr, ((c >> 24) & 0xFF) / 255.0,
                          ((c >> 16) & 0xFF) / 255.0,
                          ((c >> 8) & 0xFF) / 255.0, alpha);
}

static void menu_draw_clipped(cairo_t *cr, double x, double y, double max_w,
                              const char *text) {
    if (!text) text = "";
    char buf[256];
    snprintf(buf, sizeof(buf), "%s", text);
    cairo_text_extents_t te;
    cairo_text_extents(cr, buf, &te);
    if (te.width > max_w) {
        size_t len = strlen(buf);
        while (len > 1) {
            len--;
            while (len > 0 && ((unsigned char)buf[len] & 0xC0) == 0x80) len--;
            buf[len] = '\0';
            char probe[260];
            snprintf(probe, sizeof(probe), "%s…", buf);
            cairo_text_extents(cr, probe, &te);
            if (te.width <= max_w) {
                size_t plen = strlen(probe);
                if (plen >= sizeof(buf)) plen = sizeof(buf) - 1;
                memcpy(buf, probe, plen);
                buf[plen] = '\0';
                break;
            }
            if (len == 0) break;
        }
    }
    text_draw(cr, x, y, buf);
}

static void menu_paint(WdMenu *m, cairo_t *cr, int w, int h) {
    /* transparent background */
    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_restore(cr);

    /* Material 3 menu surface */
    double r = 12;
    cairo_new_sub_path(cr);
    cairo_arc(cr, w - r, r, r, -M_PI_2, 0);
    cairo_arc(cr, w - r, h - r, r, 0, M_PI_2);
    cairo_arc(cr, r, h - r, r, M_PI_2, M_PI);
    cairo_arc(cr, r, r, r, M_PI, 3 * M_PI_2);
    cairo_close_path(cr);
    cairo_set_source_rgba(cr, 0.157, 0.165, 0.169, 0.98);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 0.267, 0.278, 0.275, 0.9);
    cairo_set_line_width(cr, 1);
    cairo_stroke(cr);

    if (m->detail_active) {
        detail_paint(cr, w, h, &m->detail, m->cfg, m->detail_footer_hover);
        return;
    }

    text_set_font(cr, 13.0, 0);

    /* Context menu entries (right-click) take over the list. */
    if (m->ctx_count > 0) {
        for (int i = 0; i < m->ctx_count; i++) {
            double y = MENU_PAD + i * MENU_ROW_H;
            if (i == m->hover_index && m->has_pointer) {
                double hr = (MENU_ROW_H - 4) / 2.0;
                cairo_new_sub_path(cr);
                cairo_arc(cr, 4 + hr, y + 2 + hr, hr, M_PI_2, 3 * M_PI_2);
                cairo_arc(cr, w - 4 - hr, y + 2 + hr, hr, -M_PI_2, M_PI_2);
                cairo_close_path(cr);
                cairo_set_source_rgba(cr, 1, 1, 1, 0.10);
                cairo_fill(cr);
            }
            cairo_set_source_rgba(cr,
                                  m->ctx_items[i].enabled ? 0.890 : 0.42,
                                  m->ctx_items[i].enabled ? 0.890 : 0.42,
                                  m->ctx_items[i].enabled ? 0.890 : 0.43, 1.0);
            text_draw(cr, MENU_PAD + 10, y + MENU_ROW_H / 2.0 + 5,
                      m->ctx_items[i].label);
        }
        return;
    }

    for (int i = 0; i < m->window_count; i++) {
        WdToplevel *t = m->windows[i];
        if (!t || t->closed) continue;
        double y = MENU_PAD + i * MENU_WIN_ROW_H;
        bool hov = (i == m->hover_index && m->has_pointer);

        /* Preview card */
        double r = 12;
        cairo_new_sub_path(cr);
        cairo_arc(cr, w - 6 - r, y + 4 + r, r, -M_PI_2, 0);
        cairo_arc(cr, w - 6 - r, y + MENU_WIN_ROW_H - 6 - r, r, 0, M_PI_2);
        cairo_arc(cr, 6 + r, y + MENU_WIN_ROW_H - 6 - r, r, M_PI_2, M_PI);
        cairo_arc(cr, 6 + r, y + 4 + r, r, M_PI, 3 * M_PI_2);
        cairo_close_path(cr);
        if (t->activated)
            menu_accent_color(cr, m->cfg, 0.16);
        else if (hov)
            cairo_set_source_rgba(cr, 1, 1, 1, 0.07);
        else
            cairo_set_source_rgba(cr, 0.200, 0.208, 0.212, 0.65);
        cairo_fill(cr);

        /* Thumbnail well with the app icon as fallback preview */
        double tx = 14, ty = y + 12, tw = 104, th = 64;
        cairo_new_sub_path(cr);
        cairo_arc(cr, tx + tw - 10, ty + 10, 10, -M_PI_2, 0);
        cairo_arc(cr, tx + tw - 10, ty + th - 10, 10, 0, M_PI_2);
        cairo_arc(cr, tx + 10, ty + th - 10, 10, M_PI_2, M_PI);
        cairo_arc(cr, tx + 10, ty + 10, 10, M_PI, 3 * M_PI_2);
        cairo_close_path(cr);
        cairo_set_source_rgba(cr, 0.118, 0.122, 0.125, 1.0);
        cairo_fill(cr);
        if (m->app_icon) {
            cairo_save(cr);
            double scale = menu_scale(m);
            double isz = 44.0;
            cairo_translate(cr, tx + (tw - isz) / 2.0, ty + (th - isz) / 2.0);
            cairo_scale(cr, isz / (48.0 * scale), isz / (48.0 * scale));
            cairo_set_source_surface(cr, m->app_icon, 0, 0);
            cairo_pattern_set_filter(cairo_get_source(cr),
                                     CAIRO_FILTER_BILINEAR);
            cairo_paint(cr);
            cairo_restore(cr);
        }

        text_set_font(cr, 13.0, 1);
        cairo_set_source_rgba(cr, 0.890, 0.890, 0.890, 1.0);
        menu_draw_clipped(cr, 132, y + 36,
                          w - 132 - 24,
                          (t->title && *t->title) ? t->title : "(未命名窗口)");
        text_set_font(cr, 11.0, 0);
        if (t->activated)
            menu_accent_color(cr, m->cfg, 1.0);
        else
            cairo_set_source_rgba(cr, 0.769, 0.780, 0.773, 1.0);
        text_draw(cr, 132, y + 58,
                  t->activated ? "当前窗口" : "单击切换到该窗口");
    }
}

void menu_render(WdMenu *m) {
    if (!m->visible || !m->configured) return;
    int scale = menu_scale(m);
    int w = m->width > 0 ? m->width : 1;
    int h = m->height > 0 ? m->height : 1;
    int pw = w * scale, ph = h * scale;
    int stride = pw * 4;
    size_t size = (size_t)stride * ph;

    if (!m->buffer || m->shm_size != size) {
        if (m->buffer) { wl_buffer_destroy(m->buffer); m->buffer = NULL; }
        if (m->shm_data) { munmap(m->shm_data, m->shm_size); m->shm_data = NULL; }
        int fd = create_shm_file(size);
        if (fd < 0) return;
        void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (data == MAP_FAILED) { close(fd); return; }
        struct wl_shm_pool *pool = wl_shm_create_pool(m->wl->shm, fd, size);
        m->buffer = wl_shm_pool_create_buffer(pool, 0, pw, ph, stride,
                                              WL_SHM_FORMAT_ARGB8888);
        wl_shm_pool_destroy(pool);
        close(fd);
        m->shm_data = data;
        m->shm_size = size;
    }

    cairo_surface_t *surf = cairo_image_surface_create_for_data(
        m->shm_data, CAIRO_FORMAT_ARGB32, pw, ph, stride);
    cairo_t *cr = cairo_create(surf);
    cairo_scale(cr, scale, scale);
    menu_paint(m, cr, w, h);
    cairo_destroy(cr);
    cairo_surface_destroy(surf);

    wl_surface_set_buffer_scale(m->surface, scale);
    wl_surface_attach(m->surface, m->buffer, 0, 0);
    wl_surface_damage(m->surface, 0, 0, w, h);
    wl_surface_commit(m->surface);
}

/* ---------------- input ---------------- */
void menu_handle_enter(WdMenu *m, int x, int y) {
    m->has_pointer = true;
    m->pointer_x = x;
    m->pointer_y = y;
    menu_handle_motion(m, x, y);
}

void menu_handle_leave(WdMenu *m) {
    m->has_pointer = false;
    if (m->detail_footer_hover) {
        m->detail_footer_hover = false;
        menu_render(m);
    }
    if (m->hover_index != -1) { m->hover_index = -1; menu_render(m); }
}

void menu_handle_motion(WdMenu *m, int x, int y) {
    m->pointer_x = x;
    m->pointer_y = y;
    if (m->detail_active) {
        bool hov = detail_footer_hit(&m->detail, m->width, m->height, x, y);
        if (hov != m->detail_footer_hover) {
            m->detail_footer_hover = hov;
            menu_render(m);
        }
        m->hover_index = -1;
        return;
    }
    int n = m->ctx_count > 0 ? m->ctx_count : m->window_count;
    int row_h = m->ctx_count > 0 ? MENU_ROW_H : MENU_WIN_ROW_H;
    int hover = -1;
    for (int i = 0; i < n; i++) {
        double ry = MENU_PAD + i * row_h;
        if (y >= ry && y < ry + row_h && x >= 0 && x <= m->width) {
            hover = i;
            break;
        }
    }
    if (hover != m->hover_index) {
        m->hover_index = hover;
        menu_render(m);
    }
}

bool menu_handle_click(WdMenu *m, int x, int y, uint32_t button) {
    (void)button;
    if (!m->visible) return false;

    if (m->detail_active) {
        bool activate =
            detail_has_action(&m->detail) &&
            detail_footer_hit(&m->detail, m->width, m->height, x, y);
        WdDetail detail = m->detail;
        menu_hide(m);
        if (activate) detail_activate_footer(&detail);
        return true;
    }

    /* Context menu: fire the selection callback on an enabled entry. */
    if (m->ctx_count > 0) {
        for (int i = 0; i < m->ctx_count; i++) {
            double ry = MENU_PAD + i * MENU_ROW_H;
            if (y >= ry && y < ry + MENU_ROW_H && x >= 0 && x <= m->width) {
                if (!m->ctx_items[i].enabled) return true;
                WdCtxAction act = m->ctx_items[i].action;
                void *cookie = m->ctx_cookie;
                m->ctx_count = 0; /* no redraw of stale context items */
                menu_hide(m);
                if (m->ctx_cb) m->ctx_cb(m->ctx_cb_userdata, act, cookie);
                return true;
            }
        }
        menu_hide(m);
        return true;
    }

    for (int i = 0; i < m->window_count; i++) {
        double ry = MENU_PAD + i * MENU_WIN_ROW_H;
        if (y >= ry && y < ry + MENU_WIN_ROW_H && x >= 0 && x <= m->width) {
            WdToplevel *t = m->windows[i];
            /* Hide the popup FIRST: activating the window makes the
             * compositor raise/focus it, and if the popup were still mapped
             * at that moment it could be drawn behind the newly-focused
             * window (appearing "behind other apps"). Detach + commit here
             * removes it before the window is raised. */
            menu_hide(m);
            if (t && t->handle) toplevel_activate(t);
            return true;
        }
    }
    /* Click outside items dismisses the menu. */
    menu_hide(m);
    return true;
}
