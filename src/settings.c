#define _GNU_SOURCE
#include "settings.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include <cairo/cairo.h>
#include <xkbcommon/xkbcommon.h>

#include "text.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#define SETTINGS_W     320
#define SETTINGS_ROW_H 30
#define SETTINGS_PAD   16
#define SETTINGS_TITLE_H 40
#define SETTINGS_SECTION_H 26
#define SETTINGS_MIN_W 280
#define SETTINGS_MAX_W 420
#define SETTINGS_BTN_H 32

/* Max characters in the numeric entry box. */
#define SETTINGS_EDIT_MAX 6

/* Forward declarations (layer configure callback re-renders). */
static void settings_render(WdSettings *s);

/* ---------------- shm helper (mirrors menu.c) ---------------- */
static int settings_shm_file(size_t size) {
#ifdef SYS_memfd_create
    int fd = (int)syscall(SYS_memfd_create, "waydock-settings", 0);
    if (fd >= 0) {
        if (ftruncate(fd, (off_t)size) == 0) return fd;
        close(fd);
    }
#endif
    const char *tmpdir = getenv("TMPDIR");
    if (!tmpdir || !*tmpdir) tmpdir = "/tmp";
    char name[512];
    snprintf(name, sizeof(name), "%s/waydock-settings-XXXXXX", tmpdir);
    int tfd = mkstemp(name);
    if (tfd < 0) return -1;
    unlink(name);
    if (ftruncate(tfd, (off_t)size) < 0) { close(tfd); return -1; }
    return tfd;
}

static int settings_scale(const WdSettings *s) {
    if (s->output) return s->output->scale > 0 ? s->output->scale : 1;
    return s->wl->output_scale > 0 ? s->wl->output_scale : 1;
}

/* ---------------- layer surface events ---------------- */
static void settings_layer_configure(void *data, struct zwlr_layer_surface_v1 *ls,
                                     uint32_t serial, uint32_t width,
                                     uint32_t height) {
    WdSettings *s = data;
    s->configured = true;
    s->width = (int)width;
    s->height = (int)height;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    settings_render(s); /* pointer enter re-marks hover when it arrives */
}

static void settings_layer_closed(void *data, struct zwlr_layer_surface_v1 *ls) {
    (void)data; (void)ls;
    /* The compositor closed the surface; we only tear down on close(). */
}

static const struct zwlr_layer_surface_v1_listener settings_layer_listener = {
    .configure = settings_layer_configure,
    .closed = settings_layer_closed,
};

/* ---------------- lifecycle ---------------- */
static bool settings_create_surface(WdSettings *s) {
    if (s->surface) return true;
    s->surface = wl_compositor_create_surface(s->wl->compositor);
    struct wl_output *out = s->output ? s->output->output
                            : (s->wl->focused ? s->wl->focused->output : NULL);
    s->layer_surface = zwlr_layer_shell_v1_get_layer_surface(
        s->wl->layer_shell, s->surface, out,
        ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "waydock-settings");
    if (!s->layer_surface) {
        wl_surface_destroy(s->surface);
        s->surface = NULL;
        return false;
    }
    zwlr_layer_surface_v1_add_listener(s->layer_surface,
                                       &settings_layer_listener, s);
    zwlr_layer_surface_v1_set_exclusive_zone(s->layer_surface, -1);
    /* Exclusive keyboard focus: while the settings dialog is open it owns
     * the keyboard so the numeric entry boxes can receive typed digits. */
    zwlr_layer_surface_v1_set_keyboard_interactivity(
        s->layer_surface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
    return true;
}

static void settings_teardown_surface(WdSettings *s) {
    if (s->buffer) {
        wl_buffer_destroy(s->buffer);
        s->buffer = NULL;
    }
    if (s->shm_data) {
        munmap(s->shm_data, s->shm_size);
        s->shm_data = NULL;
        s->shm_size = 0;
    }
    if (s->layer_surface) {
        zwlr_layer_surface_v1_destroy(s->layer_surface);
        s->layer_surface = NULL;
    }
    if (s->surface) {
        wl_surface_destroy(s->surface);
        s->surface = NULL;
    }
    s->configured = false;
}

bool settings_init(WdSettings *s, WaylandState *wl, WaydockConfig *cfg,
                   WdOutput *output) {
    memset(s, 0, sizeof(*s));
    s->wl = wl;
    s->cfg = cfg;
    s->output = output;
    s->hover = -1;
    s->drag = -1;
    return true;
}

void settings_destroy(WdSettings *s) {
    settings_teardown_surface(s);
    memset(s, 0, sizeof(*s));
}

void settings_set_on_change(WdSettings *s,
                            void (*cb)(void *userdata, bool apply),
                            void *userdata) {
    s->on_change = cb;
    s->on_change_userdata = userdata;
}

void settings_refresh_cfg(WdSettings *s, WaydockConfig *cfg) {
    s->cfg = cfg;
}

/* ---------------- layout ---------------- */

/* Compute the widget rectangles for the current dialog height. Returns the
 * total height (logical px). */
static int settings_layout(WdSettings *s, int w) {
    if (w <= 0) w = SETTINGS_W;
    int y = SETTINGS_PAD;

    /* Title. */
    y += SETTINGS_TITLE_H;

    /* Position section. */
    y += SETTINGS_SECTION_H;
    int radio_w = (w - SETTINGS_PAD * 2 - 3 * 8) / 4;
    for (int i = 0; i < 4; i++) {
        s->widgets[WD_SK_POS_BOTTOM + i].x = SETTINGS_PAD + i * (radio_w + 8);
        s->widgets[WD_SK_POS_BOTTOM + i].y = y;
        s->widgets[WD_SK_POS_BOTTOM + i].w = radio_w;
        s->widgets[WD_SK_POS_BOTTOM + i].h = SETTINGS_ROW_H;
    }
    y += SETTINGS_ROW_H;

    /* Alignment section. */
    y += SETTINGS_SECTION_H;
    radio_w = (w - SETTINGS_PAD * 2 - 2 * 8) / 3;
    for (int i = 0; i < 3; i++) {
        s->widgets[WD_SK_ALIGN_CENTER + i].x = SETTINGS_PAD + i * (radio_w + 8);
        s->widgets[WD_SK_ALIGN_CENTER + i].y = y;
        s->widgets[WD_SK_ALIGN_CENTER + i].w = radio_w;
        s->widgets[WD_SK_ALIGN_CENTER + i].h = SETTINGS_ROW_H;
    }
    y += SETTINGS_ROW_H;

    /* Sliders: label row + track. */
    const int sliders[4] = { WD_SK_SLIDER_THICKNESS, WD_SK_SLIDER_ICON,
                             WD_SK_SLIDER_MARGIN, WD_SK_SLIDER_PADDING };
    for (int i = 0; i < 4; i++) {
        y += SETTINGS_SECTION_H; /* label */
        s->widgets[sliders[i]].x = SETTINGS_PAD;
        s->widgets[sliders[i]].y = y;
        s->widgets[sliders[i]].w = w - SETTINGS_PAD * 2;
        s->widgets[sliders[i]].h = SETTINGS_ROW_H;
        y += SETTINGS_ROW_H;
    }

    /* Toggles. */
    y += SETTINGS_SECTION_H;
    const int toggles[4] = { WD_SK_TOGGLE_PINNED, WD_SK_TOGGLE_RUNNING,
                             WD_SK_TOGGLE_COUNT, WD_SK_TOGGLE_CLICK };
    for (int i = 0; i < 4; i++) {
        s->widgets[toggles[i]].x = SETTINGS_PAD;
        s->widgets[toggles[i]].y = y;
        s->widgets[toggles[i]].w = w - SETTINGS_PAD * 2;
        s->widgets[toggles[i]].h = SETTINGS_ROW_H;
        y += SETTINGS_ROW_H;
    }

    /* Buttons. */
    y += SETTINGS_PAD;
    int btn_w = (w - SETTINGS_PAD * 3) / 2;
    s->widgets[WD_SK_BTN_APPLY].x = SETTINGS_PAD;
    s->widgets[WD_SK_BTN_APPLY].y = y;
    s->widgets[WD_SK_BTN_APPLY].w = btn_w;
    s->widgets[WD_SK_BTN_APPLY].h = SETTINGS_BTN_H;
    s->widgets[WD_SK_BTN_CLOSE].x = SETTINGS_PAD + btn_w + SETTINGS_PAD;
    s->widgets[WD_SK_BTN_CLOSE].y = y;
    s->widgets[WD_SK_BTN_CLOSE].w = btn_w;
    s->widgets[WD_SK_BTN_CLOSE].h = SETTINGS_BTN_H;
    y += SETTINGS_BTN_H;

    return y + SETTINGS_PAD;
}

/* ---------------- rendering ---------------- */

/* Slider value accessors. */
static int slider_min(WdSettingWidgetKind k) {
    switch (k) {
    case WD_SK_SLIDER_THICKNESS: return 32;
    case WD_SK_SLIDER_ICON:      return 24;
    case WD_SK_SLIDER_MARGIN:    return 0;
    case WD_SK_SLIDER_PADDING:   return 0;
    default: return 0;
    }
}
static int slider_max(WdSettingWidgetKind k) {
    switch (k) {
    case WD_SK_SLIDER_THICKNESS: return 128;
    case WD_SK_SLIDER_ICON:      return 96;
    case WD_SK_SLIDER_MARGIN:    return 200;
    case WD_SK_SLIDER_PADDING:   return 48;
    default: return 100;
    }
}
static int slider_get(const WaydockConfig *c, WdSettingWidgetKind k) {
    switch (k) {
    case WD_SK_SLIDER_THICKNESS: return c->thickness;
    case WD_SK_SLIDER_ICON:      return c->icon_size;
    case WD_SK_SLIDER_MARGIN:    return c->margin;
    case WD_SK_SLIDER_PADDING:   return c->padding;
    default: return 0;
    }
}
static void slider_set(WaydockConfig *c, WdSettingWidgetKind k, int v) {
    int lo = slider_min(k), hi = slider_max(k);
    if (v < lo) v = lo;
    if (v > hi) v = hi;
    switch (k) {
    case WD_SK_SLIDER_THICKNESS: c->thickness = v; break;
    case WD_SK_SLIDER_ICON:      c->icon_size = v; break;
    case WD_SK_SLIDER_MARGIN:    c->margin = v; break;
    case WD_SK_SLIDER_PADDING:   c->padding = v; break;
    default: break;
    }
}

static void draw_radio(cairo_t *cr, int x, int y, int w, int h,
                       const char *label, bool selected, bool hover) {
    if (hover) {
        cairo_set_source_rgba(cr, 1, 1, 1, 0.08);
        cairo_rectangle(cr, x + 1, y + 1, w - 2, h - 2);
        cairo_fill(cr);
    }
    double cx = x + 14, cy = y + h / 2.0;
    cairo_set_source_rgba(cr, 0.65, 0.65, 0.7, 1.0);
    cairo_new_sub_path(cr); /* no stray line from a stale current point */
    cairo_arc(cr, cx, cy, 7, 0, 2 * M_PI);
    cairo_stroke(cr);
    if (selected) {
        cairo_set_source_rgba(cr, 0.54, 0.71, 0.98, 1.0);
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx, cy, 4, 0, 2 * M_PI);
        cairo_fill(cr);
    }
    cairo_set_source_rgba(cr, 0.92, 0.92, 0.95, 1.0);
    text_draw(cr, x + 30, y + h / 2.0 + 4, label);
}

static void draw_check(cairo_t *cr, int x, int y, int w, int h,
                       const char *label, bool checked, bool hover) {
    if (hover) {
        cairo_set_source_rgba(cr, 1, 1, 1, 0.08);
        cairo_rectangle(cr, x + 1, y + 1, w - 2, h - 2);
        cairo_fill(cr);
    }
    double bx = x + 4, by = y + (h - 18) / 2.0;
    cairo_set_source_rgba(cr, checked ? 0.54 : 0.35,
                          checked ? 0.71 : 0.35,
                          checked ? 0.98 : 0.4, 1.0);
    cairo_rectangle(cr, bx, by, 18, 18);
    cairo_fill(cr);
    if (checked) {
        cairo_set_source_rgba(cr, 1, 1, 1, 1.0);
        cairo_move_to(cr, bx + 4, by + 9);
        cairo_line_to(cr, bx + 8, by + 13);
        cairo_line_to(cr, bx + 14, by + 5);
        cairo_stroke(cr);
    }
    cairo_set_source_rgba(cr, 0.92, 0.92, 0.95, 1.0);
    text_draw(cr, bx + 28, y + h / 2.0 + 4, label);
}

static void draw_slider(cairo_t *cr, int x, int y, int w, int h, int value,
                        int lo, int hi, const char *label, bool drag,
                        bool editing, const char *edit_buf, int edit_cursor) {
    char buf[32];
    cairo_set_source_rgba(cr, 0.92, 0.92, 0.95, 1.0);
    text_draw(cr, x, y + 6, label);

    /* Numeric value: show the typed buffer while editing, else the value. */
    const char *shown = buf;
    if (editing) shown = edit_buf;
    else snprintf(buf, sizeof(buf), "%d", value);

    double vw = text_width(13.0, shown);
    double box_w = fmax(30.0, vw + 12);
    double box_x = x + w - 8 - box_w;

    cairo_set_source_rgba(cr, 0.6, 0.6, 0.65, 1.0);
    cairo_rectangle(cr, box_x, y, box_w, 18);
    cairo_stroke(cr); /* entry box border (also drawn when not editing) */

    if (editing) {
        /* Highlight inside the box. */
        cairo_set_source_rgba(cr, 0.2, 0.25, 0.35, 0.5);
        cairo_rectangle(cr, box_x + 1, y + 1, box_w - 2, 16);
        cairo_fill(cr);
        cairo_set_source_rgba(cr, 0.95, 0.95, 0.98, 1.0);
        text_draw(cr, box_x + 6, y + 14, shown);
        /* Cursor bar after the insertion point. */
        char pr[16];
        int n = edit_cursor < (int)sizeof(pr) - 1 ? edit_cursor
                                                  : (int)sizeof(pr) - 1;
        memcpy(pr, shown, (size_t)n);
        pr[n] = '\0';
        double cur_x = box_x + 6 + text_width(13.0, pr) + 1;
        cairo_set_source_rgba(cr, 0.54, 0.71, 0.98, 1.0);
        cairo_rectangle(cr, cur_x, y + 3, 1.5, 12);
        cairo_fill(cr);
    } else {
        cairo_set_source_rgba(cr, 0.6, 0.6, 0.65, 1.0);
        text_draw(cr, box_x + 6, y + 14, shown);
    }

    double ty = y + h - 8;
    double range = (hi - lo) > 0 ? (hi - lo) : 1;
    double frac = (value - lo) / range;
    cairo_set_source_rgba(cr, 0.3, 0.3, 0.35, 1.0);
    cairo_rectangle(cr, x, ty - 2, w, 4);
    cairo_fill(cr);
    cairo_set_source_rgba(cr, 0.54, 0.71, 0.98, 1.0);
    cairo_rectangle(cr, x, ty - 2, (int)(w * frac), 4);
    cairo_fill(cr);
    double kx = x + w * frac;
    cairo_set_source_rgba(cr, drag ? 0.8 : 0.95, drag ? 0.88 : 0.95,
                          drag ? 1.0 : 0.98, 1.0);
    cairo_new_sub_path(cr); /* no stray line from a stale current point */
    cairo_arc(cr, kx, ty, 7, 0, 2 * M_PI);
    cairo_fill(cr);
}

static void draw_button(cairo_t *cr, int x, int y, int w, int h,
                        const char *label, bool hover, bool accent) {
    if (accent) {
        cairo_set_source_rgba(cr, 0.4, 0.55, 0.78, 1.0);
        cairo_rectangle(cr, x, y, w, h);
        cairo_fill(cr);
    } else {
        cairo_set_source_rgba(cr, 0.22, 0.22, 0.28, 1.0);
        cairo_rectangle(cr, x, y, w, h);
        cairo_fill(cr);
    }
    if (hover) {
        cairo_set_source_rgba(cr, 1, 1, 1, 0.12);
        cairo_rectangle(cr, x, y, w, h);
        cairo_fill(cr);
    }
    cairo_set_source_rgba(cr, 0.95, 0.95, 0.98, 1.0);
    double tw = text_width(13.0, label);
    text_draw(cr, x + (w - tw) / 2.0, y + h / 2.0 + 5, label);
}

static void settings_paint(WdSettings *s, cairo_t *cr, int w, int h) {
    /* transparent background */
    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_restore(cr);

    /* rounded panel */
    double r = 12;
    cairo_new_sub_path(cr);
    cairo_arc(cr, w - r, r, r, -M_PI_2, 0);
    cairo_arc(cr, w - r, h - r, r, 0, M_PI_2);
    cairo_arc(cr, r, h - r, r, M_PI_2, M_PI);
    cairo_arc(cr, r, r, r, M_PI, 3 * M_PI_2);
    cairo_close_path(cr);
    cairo_set_source_rgba(cr, 0.11, 0.11, 0.15, 0.97);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 0.4, 0.45, 0.55, 0.8);
    cairo_set_line_width(cr, 1);
    cairo_stroke(cr);

    text_set_font(cr, 13.0, 0);

    /* Title. */
    cairo_set_source_rgba(cr, 0.95, 0.95, 0.98, 1.0);
    text_draw(cr, SETTINGS_PAD, SETTINGS_PAD + 22, "Waydock 设置");

    /* Recompute widget layout (needed for hit-testing & widget rects). */
    settings_layout(s, w);

    /* Every widget is drawn at the rectangle computed by settings_layout,
     * so the paint pass can never drift from the layout pass. */
    const char *pos_labels[4] = { "底部", "顶部", "左侧", "右侧" };
    const WdSettingWidget *sec;
    sec = &s->widgets[WD_SK_POS_BOTTOM];
    text_draw(cr, sec->x, sec->y - SETTINGS_SECTION_H + 16, "位置");
    for (int i = 0; i < 4; i++) {
        const WdSettingWidget *wd = &s->widgets[WD_SK_POS_BOTTOM + i];
        draw_radio(cr, wd->x, wd->y, wd->w, wd->h, pos_labels[i],
                   s->cfg->position == (WdPosition)i,
                   s->hover == WD_SK_POS_BOTTOM + i);
    }

    const char *align_labels[3] = { "居中", "起始", "末尾" };
    sec = &s->widgets[WD_SK_ALIGN_CENTER];
    text_draw(cr, sec->x, sec->y - SETTINGS_SECTION_H + 16, "对齐");
    for (int i = 0; i < 3; i++) {
        const WdSettingWidget *wd = &s->widgets[WD_SK_ALIGN_CENTER + i];
        draw_radio(cr, wd->x, wd->y, wd->w, wd->h, align_labels[i],
                   s->cfg->alignment == (WdAlignment)i,
                   s->hover == WD_SK_ALIGN_CENTER + i);
    }

    const char *slider_labels[4] = { "厚度", "图标大小",
                                     "外边距", "内边距" };
    const int sliders[4] = { WD_SK_SLIDER_THICKNESS, WD_SK_SLIDER_ICON,
                             WD_SK_SLIDER_MARGIN, WD_SK_SLIDER_PADDING };
    sec = &s->widgets[sliders[0]];
    text_draw(cr, sec->x, sec->y - SETTINGS_SECTION_H + 16, "尺寸");
    for (int i = 0; i < 4; i++) {
        const WdSettingWidget *wd = &s->widgets[sliders[i]];
        draw_slider(cr, wd->x, wd->y, wd->w, wd->h,
                    slider_get(s->cfg, sliders[i]),
                    slider_min(sliders[i]), slider_max(sliders[i]),
                    slider_labels[i], s->drag == sliders[i],
                    s->edit_kind == sliders[i],
                    s->edit_buf, s->edit_cursor);
    }

    const char *toggle_labels[4] = { "显示固定应用", "显示运行中的应用",
                                     "窗口数量角标", "点击激活窗口" };
    const int toggles[4] = { WD_SK_TOGGLE_PINNED, WD_SK_TOGGLE_RUNNING,
                             WD_SK_TOGGLE_COUNT, WD_SK_TOGGLE_CLICK };
    sec = &s->widgets[toggles[0]];
    text_draw(cr, sec->x, sec->y - SETTINGS_SECTION_H + 16, "行为");
    for (int i = 0; i < 4; i++) {
        const WdSettingWidget *wd = &s->widgets[toggles[i]];
        bool checked = false;
        switch (toggles[i]) {
        case WD_SK_TOGGLE_PINNED:  checked = s->cfg->show_pinned; break;
        case WD_SK_TOGGLE_RUNNING: checked = s->cfg->show_running; break;
        case WD_SK_TOGGLE_COUNT:   checked = s->cfg->show_window_count; break;
        case WD_SK_TOGGLE_CLICK:   checked = s->cfg->click_activate; break;
        default: break;
        }
        draw_check(cr, wd->x, wd->y, wd->w, wd->h, toggle_labels[i],
                   checked, s->hover == toggles[i]);
    }

    const WdSettingWidget *apply = &s->widgets[WD_SK_BTN_APPLY];
    const WdSettingWidget *close = &s->widgets[WD_SK_BTN_CLOSE];
    draw_button(cr, apply->x, apply->y, apply->w, apply->h, "应用",
                s->hover == WD_SK_BTN_APPLY, true);
    draw_button(cr, close->x, close->y, close->w, close->h, "关闭",
                s->hover == WD_SK_BTN_CLOSE, false);
}

void settings_render(WdSettings *s) {
    if (!s->visible || !s->configured) return;
    int scale = settings_scale(s);
    int w = s->width > 0 ? s->width : SETTINGS_W;
    int h = s->height > 0 ? s->height : 100;
    int pw = w * scale, ph = h * scale;
    int stride = pw * 4;
    size_t size = (size_t)stride * ph;

    if (!s->buffer || s->shm_size != size) {
        if (s->buffer) { wl_buffer_destroy(s->buffer); s->buffer = NULL; }
        if (s->shm_data) { munmap(s->shm_data, s->shm_size); s->shm_data = NULL; }
        int fd = settings_shm_file(size);
        if (fd < 0) return;
        void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (data == MAP_FAILED) { close(fd); return; }
        struct wl_shm_pool *pool = wl_shm_create_pool(s->wl->shm, fd, size);
        s->buffer = wl_shm_pool_create_buffer(pool, 0, pw, ph, stride,
                                              WL_SHM_FORMAT_ARGB8888);
        wl_shm_pool_destroy(pool);
        close(fd);
        s->shm_data = data;
        s->shm_size = size;
    }

    cairo_surface_t *surf = cairo_image_surface_create_for_data(
        s->shm_data, CAIRO_FORMAT_ARGB32, pw, ph, stride);
    cairo_t *cr = cairo_create(surf);
    cairo_scale(cr, scale, scale);
    settings_paint(s, cr, w, h);
    cairo_destroy(cr);
    cairo_surface_destroy(surf);

    wl_surface_set_buffer_scale(s->surface, scale);
    wl_surface_attach(s->surface, s->buffer, 0, 0);
    wl_surface_damage(s->surface, 0, 0, w, h);
    wl_surface_commit(s->surface);
}

/* ---------------- open/close ---------------- */

/* Place the dialog centered on the output. */
static void settings_place(WdSettings *s) {
    int w = s->width, h = s->height;
    int output_w = s->output ? s->output->logical_width
                             : s->wl->output_width_logical;
    int output_h = s->output ? s->output->logical_height
                             : s->wl->output_height_logical;
    if (output_w <= 0) output_w = 1700;
    if (output_h <= 0) output_h = 1000;

    int margin_left = (output_w - w) / 2;
    int margin_top = (output_h - h) / 2;
    if (margin_left < 0) margin_left = 0;
    if (margin_top < 0) margin_top = 0;

    uint32_t anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                      ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
    zwlr_layer_surface_v1_set_anchor(s->layer_surface, anchor);
    zwlr_layer_surface_v1_set_margin(s->layer_surface,
                                     margin_top, 0, 0, margin_left);
}

void settings_open(WdSettings *s, WdOutput *output) {
    if (s->visible) return;
    if (output) s->output = output;

    /* Measure the dialog height from the current config (longest content
     * is fixed -- the layout is static), then size the surface. */
    int w = SETTINGS_W;
    int h = settings_layout(s, w);
    if (h < 200) h = 200;

    settings_teardown_surface(s);
    if (!settings_create_surface(s)) return;

    s->width = w;
    s->height = h;
    s->hover = -1;
    s->drag = -1;
    s->edit_kind = WD_SK_COUNT;
    s->edit_cursor = 0;
    s->edit_buf[0] = '\0';
    s->last_press_time_ms = 0;
    s->last_press_widget = -1;

    settings_place(s);
    zwlr_layer_surface_v1_set_size(s->layer_surface, (uint32_t)w, (uint32_t)h);
    s->visible = true;
    wl_surface_commit(s->surface);
}

void settings_close(WdSettings *s) {
    if (!s->visible) return;
    s->visible = false;
    s->has_pointer = false;
    s->hover = -1;
    s->drag = -1;
    s->edit_kind = WD_SK_COUNT;
    s->edit_cursor = 0;
    s->edit_buf[0] = '\0';
    s->last_press_time_ms = 0;
    s->last_press_widget = -1;
    settings_teardown_surface(s);
}

bool settings_is_open(const WdSettings *s) { return s->visible; }

/* ---------------- input ---------------- */

/* Find the widget at (x,y). Returns WD_SK_COUNT if none. */
static int settings_widget_at(const WdSettings *s, int x, int y) {
    for (int i = 0; i < WD_SK_COUNT; i++) {
        const WdSettingWidget *wd = &s->widgets[i];
        if (x >= wd->x && x < wd->x + wd->w &&
            y >= wd->y && y < wd->y + wd->h)
            return i;
    }
    return WD_SK_COUNT;
}

void settings_handle_enter(WdSettings *s, int x, int y) {
    s->has_pointer = true;
    s->pointer_x = x;
    s->pointer_y = y;
    settings_handle_motion(s, x, y);
}

void settings_handle_leave(WdSettings *s) {
    s->has_pointer = false;
    s->drag = -1;
    if (s->hover != -1) { s->hover = -1; settings_render(s); }
}

void settings_handle_motion(WdSettings *s, int x, int y) {
    s->pointer_x = x;
    s->pointer_y = y;

    /* Dragging a slider: update its value from the pointer x. This is
     * disabled while a numeric entry is active (both would fight). */
    if (s->edit_kind == WD_SK_COUNT && s->drag >= 0) {
        int wd = settings_widget_at(s, x, y);
        if (wd == s->drag) {
            const WdSettingWidget *sl = &s->widgets[wd];
            int lo = slider_min((WdSettingWidgetKind)wd);
            int hi = slider_max((WdSettingWidgetKind)wd);
            double frac = (double)(x - sl->x) / (sl->w > 0 ? sl->w : 1);
            if (frac < 0) frac = 0;
            if (frac > 1) frac = 1;
            int v = lo + (int)(frac * (hi - lo) + 0.5);
            slider_set(s->cfg, (WdSettingWidgetKind)wd, v);
            if (s->on_change) s->on_change(s->on_change_userdata, false);
            settings_render(s);
        }
        return; /* dragging elsewhere: also ignore hover */
    }
    int wd = settings_widget_at(s, x, y);
    if (wd != s->hover) { s->hover = wd; settings_render(s); }
}

bool settings_handle_click(WdSettings *s, int x, int y, uint32_t button,
                           uint32_t state) {
    if (!s->visible) return false;
    if (button != 272) { /* left button only (BTN_LEFT) */
        return true; /* swallow other buttons while open */
    }
    int wd = settings_widget_at(s, x, y);
    if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
        if (wd == WD_SK_COUNT) return true; /* outside any widget: keep open */
        switch ((WdSettingWidgetKind)wd) {
        case WD_SK_POS_BOTTOM: case WD_SK_POS_TOP:
        case WD_SK_POS_LEFT:   case WD_SK_POS_RIGHT:
            s->edit_kind = WD_SK_COUNT; /* pressing outside the edit box leaves */
            s->cfg->position = (WdPosition)(wd - WD_SK_POS_BOTTOM);
            if (s->on_change) s->on_change(s->on_change_userdata, false);
            settings_render(s);
            break;
        case WD_SK_ALIGN_CENTER: case WD_SK_ALIGN_START:
        case WD_SK_ALIGN_END:
            s->edit_kind = WD_SK_COUNT;
            s->cfg->alignment = (WdAlignment)(wd - WD_SK_ALIGN_CENTER);
            if (s->on_change) s->on_change(s->on_change_userdata, false);
            settings_render(s);
            break;
        case WD_SK_SLIDER_THICKNESS: case WD_SK_SLIDER_ICON:
        case WD_SK_SLIDER_MARGIN:    case WD_SK_SLIDER_PADDING: {
            /* Double-press on the same slider region enters the numeric
             * entry box (exact value); single press starts dragging. */
            struct timespec now;
            clock_gettime(CLOCK_MONOTONIC, &now);
            uint64_t now_ms = (uint64_t)now.tv_sec * 1000u
                              + (uint64_t)now.tv_nsec / 1000000u;
            bool dbl = (wd == s->last_press_widget &&
                        now_ms - s->last_press_time_ms < 500 &&
                        abs(x - s->last_press_x) < 8 &&
                        abs(y - s->last_press_y) < 8);
            s->last_press_time_ms = now_ms;
            s->last_press_x = x;
            s->last_press_y = y;
            s->last_press_widget = wd;

            if (dbl) {
                s->edit_kind = wd;
                s->edit_cursor = snprintf(s->edit_buf,
                                          sizeof(s->edit_buf), "%d",
                                          slider_get(s->cfg,
                                                     (WdSettingWidgetKind)wd));
                settings_render(s);
            } else {
                s->edit_kind = WD_SK_COUNT; /* typing elsewhere */
                s->drag = wd;
                settings_handle_motion(s, x, y);
            }
            break;
        }
        case WD_SK_TOGGLE_PINNED:
            s->edit_kind = WD_SK_COUNT;
            s->cfg->show_pinned = !s->cfg->show_pinned;
            if (s->on_change) s->on_change(s->on_change_userdata, false);
            settings_render(s);
            break;
        case WD_SK_TOGGLE_RUNNING:
            s->edit_kind = WD_SK_COUNT;
            s->cfg->show_running = !s->cfg->show_running;
            if (s->on_change) s->on_change(s->on_change_userdata, false);
            settings_render(s);
            break;
        case WD_SK_TOGGLE_COUNT:
            s->edit_kind = WD_SK_COUNT;
            s->cfg->show_window_count = !s->cfg->show_window_count;
            if (s->on_change) s->on_change(s->on_change_userdata, false);
            settings_render(s);
            break;
        case WD_SK_TOGGLE_CLICK:
            s->edit_kind = WD_SK_COUNT;
            s->cfg->click_activate = !s->cfg->click_activate;
            if (s->on_change) s->on_change(s->on_change_userdata, false);
            settings_render(s);
            break;
        case WD_SK_BTN_APPLY:
            s->edit_kind = WD_SK_COUNT;
            if (s->on_change) s->on_change(s->on_change_userdata, true);
            break;
        case WD_SK_BTN_CLOSE:
            settings_close(s);
            break;
        default:
            break;
        }
    } else { /* release */
        if (s->drag >= 0) {
            if (wd == s->drag && s->on_change)
                s->on_change(s->on_change_userdata, false); /* snap value */
            s->drag = -1;
        }
    }
    return true;
}

/* Insert one UTF-8 character at the edit cursor. Returns the number of bytes
 * consumed from `ch` (0 if rejected: box full or non-ASCII-digit). */
static int edit_insert(WdSettings *s, const char *ch, size_t nchars,
                       size_t nbytes) {
    int cur = s->edit_cursor;
    int len = (int)strlen(s->edit_buf);
    if (cur < 0 || cur > len) cur = len;
    if (nchars != 1) return 0;
    /* Only accept 0-9 into the box. */
    if (nbytes == 1 && (ch[0] < '0' || ch[0] > '9')) return 0;
    if (len >= SETTINGS_EDIT_MAX) return 0;      /* box length cap */
    if (len + (int)nbytes >= (int)sizeof(s->edit_buf)) return 0;
    memmove(s->edit_buf + cur + nbytes, s->edit_buf + cur,
            (size_t)(len - cur) + 1);
    memcpy(s->edit_buf + cur, ch, nbytes);
    s->edit_cursor = cur + (int)nbytes;
    return (int)nbytes;
}

static void edit_backspace(WdSettings *s) {
    int len = (int)strlen(s->edit_buf);
    if (s->edit_cursor <= 0) return;
    /* Delete the UTF-8 sequence before the cursor. */
    int start = s->edit_cursor - 1;
    while (start > 0 && ((unsigned char)s->edit_buf[start] & 0xC0) == 0x80)
        start--;
    memmove(s->edit_buf + start, s->edit_buf + s->edit_cursor,
            (size_t)(len - s->edit_cursor) + 1);
    s->edit_cursor = start;
}

static void edit_delete(WdSettings *s) {
    int len = (int)strlen(s->edit_buf);
    if (s->edit_cursor >= len) return;
    int nxt = s->edit_cursor + 1;
    while (nxt < len && ((unsigned char)s->edit_buf[nxt] & 0xC0) == 0x80)
        nxt++;
    memmove(s->edit_buf + s->edit_cursor, s->edit_buf + nxt,
            (size_t)(len - nxt) + 1);
}

/* Commit the edited value into the config. */
static void edit_commit(WdSettings *s) {
    int v = atoi(s->edit_buf);
    int lo = slider_min((WdSettingWidgetKind)s->edit_kind);
    int hi = slider_max((WdSettingWidgetKind)s->edit_kind);
    if (v < lo) v = lo;
    if (v > hi) v = hi;
    slider_set(s->cfg, (WdSettingWidgetKind)s->edit_kind, v);
    s->edit_kind = WD_SK_COUNT;
    s->edit_cursor = 0;
    s->edit_buf[0] = '\0';
    if (s->on_change) s->on_change(s->on_change_userdata, false);
    settings_render(s);
}

/* Keyboard input for the numeric entry box. The key code arrives from the
 * Wayland keyboard listener as an xkb keycode (evdev code + 8); xkb turns
 * it into a keysym/UTF-8 character. */
void settings_handle_key(WdSettings *s, uint32_t keycode, bool pressed,
                         uint32_t serial) {
    (void)serial;
    if (!s->visible || s->edit_kind == WD_SK_COUNT) return;
    if (!pressed) return;

    struct xkb_state *st = s->wl->xkb_state;
    if (!st) return;

    xkb_keycode_t kc = (xkb_keycode_t)keycode;
    xkb_keysym_t sym = xkb_state_key_get_one_sym(st, kc);
    if (sym == XKB_KEY_NoSymbol) return;

    /* Special keys. */
    switch (sym) {
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
        edit_commit(s);
        return;
    case XKB_KEY_Escape:
        s->edit_kind = WD_SK_COUNT;
        s->edit_buf[0] = '\0';
        s->edit_cursor = 0;
        settings_render(s);
        return;
    case XKB_KEY_BackSpace:
        edit_backspace(s);
        settings_render(s);
        return;
    case XKB_KEY_Delete:
        edit_delete(s);
        settings_render(s);
        return;
    case XKB_KEY_Left:
        if (s->edit_cursor > 0) {
            /* move one UTF-8 sequence left */
            s->edit_cursor--;
            while (s->edit_cursor > 0 &&
                   ((unsigned char)s->edit_buf[s->edit_cursor] & 0xC0) == 0x80)
                s->edit_cursor--;
            settings_render(s);
        }
        return;
    case XKB_KEY_Right:
        if (s->edit_cursor < (int)strlen(s->edit_buf)) {
            s->edit_cursor++;
            while (s->edit_cursor < (int)strlen(s->edit_buf) &&
                   ((unsigned char)s->edit_buf[s->edit_cursor] & 0xC0) == 0x80)
                s->edit_cursor++;
            settings_render(s);
        }
        return;
    case XKB_KEY_Home:
        s->edit_cursor = 0;
        settings_render(s);
        return;
    case XKB_KEY_End:
        s->edit_cursor = (int)strlen(s->edit_buf);
        settings_render(s);
        return;
    default:
        break;
    }

    /* Printable character (digits only allowed by edit_insert). */
    char utf8[8];
    int nb = xkb_keysym_to_utf8(sym, utf8, sizeof(utf8));
    if (nb > 0) {
        /* Convert to a UTF-8 codepoint count (all digits are 1 byte, so the
         * accepted cases are ASCII digits; keep the param for clarity). */
        size_t nchars = 0;
        for (int i = 0; i < nb; i++)
            if (((unsigned char)utf8[i] & 0xC0) != 0x80) nchars++;
        if (edit_insert(s, utf8, nchars, (size_t)nb)) settings_render(s);
    }
}
