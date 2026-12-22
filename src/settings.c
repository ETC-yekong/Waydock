#define _GNU_SOURCE
#include "settings.h"

#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <cairo/cairo.h>
#include <xkbcommon/xkbcommon.h>

#include "app.h"
#include "text.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#define SETTINGS_W 720
#define SETTINGS_H 560
#define SETTINGS_SIDEBAR_W 180
#define SETTINGS_TAB_X 10
#define SETTINGS_TAB_W 160
#define SETTINGS_TAB_H 36
#define SETTINGS_TAB_Y0 74
#define SETTINGS_TAB_STEP 42
#define SETTINGS_CX (SETTINGS_SIDEBAR_W + 28)
#define SETTINGS_CW (SETTINGS_W - SETTINGS_CX - 28)
#define SETTINGS_CARD_X (SETTINGS_CX - 14)
#define SETTINGS_CARD_W (SETTINGS_CW + 28)
#define SETTINGS_MARGIN 28
#define SETTINGS_FOOTER_Y (SETTINGS_H - 22 - 34)
#define SETTINGS_FOOTER_BTN_W 100
#define SETTINGS_FOOTER_BTN_H 34
#define SETTINGS_SECTION_BASELINE 108

#define TAB_POS 0
#define TAB_SIZE 1
#define TAB_BEHAVIOR 2
#define TAB_BEAUTY 3
#define TAB_WIDGETS 4
#define TAB_ICONS 5
#define TAB_LAUNCHER 6
#define TAB_CONFIG 7
#define TAB_ABOUT 8

#ifndef WAYDOCK_VERSION
#define WAYDOCK_VERSION "dev"
#endif
#define WAYDOCK_GITHUB_URL "https://github.com/ETC-yekong/Waydock"

/* Max characters in the numeric entry box. */
#define SETTINGS_EDIT_MAX 6

/* Forward declarations (layer configure callback re-renders). */
static void settings_render(WdSettings *s);
static void settings_layout(WdSettings *s);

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

/* ---------------- small helpers ---------------- */

static void set_status(WdSettings *s, bool ok, const char *fmt, ...) {
    s->status_ok = ok;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s->status, sizeof(s->status), fmt, ap);
    va_end(ap);
}

/* Any edit invalidates the "applied" confirmation and starts a preview. */
static void mark_edited(WdSettings *s) {
    s->apply_msg[0] = '\0';
    s->dirty = true;
}

/* Bounded string copy (always NUL-terminated). */
static void copy_str(char *dst, size_t n, const char *src) {
    if (n == 0) return;
    size_t len = strlen(src);
    if (len >= n) len = n - 1;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static void copy_slice_str(char *dst, size_t n, const char *s, size_t len) {
    if (n == 0) return;
    if (len >= n) len = n - 1;
    memcpy(dst, s, len);
    dst[len] = '\0';
}

/* Split a launcher entry "name|icon|command" (1-3 fields) for display. */
static void split_launcher_display(const char *entry, char *name,
                                   size_t name_sz, char *cmd, size_t cmd_sz) {
    if (name_sz) name[0] = '\0';
    if (cmd_sz) cmd[0] = '\0';
    if (!entry) return;
    const char *p1 = strchr(entry, '|');
    if (!p1) {
        copy_str(cmd, cmd_sz, entry);
        return;
    }
    const char *p2 = strchr(p1 + 1, '|');
    if (!p2) {
        copy_slice_str(name, name_sz, entry, (size_t)(p1 - entry));
        copy_str(cmd, cmd_sz, p1 + 1);
        return;
    }
    copy_slice_str(name, name_sz, entry, (size_t)(p1 - entry));
    copy_str(cmd, cmd_sz, p2 + 1);
}

/* Count / locate layout entries with a given prefix. */
static int layout_count_prefix(const WaydockConfig *cfg, const char *prefix) {
    int c = 0;
    size_t pl = strlen(prefix);
    for (int i = 0; i < cfg->layout_count; i++)
        if (!strncmp(cfg->layout[i], prefix, pl)) c++;
    return c;
}

static int layout_nth_prefix(const WaydockConfig *cfg, const char *prefix,
                             int n) {
    size_t pl = strlen(prefix);
    for (int i = 0; i < cfg->layout_count; i++) {
        if (!strncmp(cfg->layout[i], prefix, pl)) {
            if (n == 0) return i;
            n--;
        }
    }
    return -1;
}

static int layout_nth_divider(const WaydockConfig *cfg, int n) {
    for (int i = 0; i < cfg->layout_count; i++) {
        if (!strcmp(cfg->layout[i], "divider")) {
            if (n == 0) return i;
            n--;
        }
    }
    return -1;
}

static const char *widget_label_from_entry(const char *entry) {
    const char *type = entry + 7;
    if (!strcmp(type, "clock")) return "时钟";
    if (!strcmp(type, "date")) return "日期";
    if (!strcmp(type, "cpu")) return "CPU";
    if (!strcmp(type, "mem")) return "内存";
    if (!strcmp(type, "disk")) return "磁盘";
    if (!strcmp(type, "net")) return "网络";
    if (!strcmp(type, "uptime")) return "运行时间";
    if (!strcmp(type, "battery")) return "电池";
    if (!strcmp(type, "trash")) return "回收站";
    return type;
}

static void split_override(const char *entry, char *app, size_t app_sz,
                           char *icon, size_t icon_sz) {
    const char *bar = strchr(entry, '|');
    if (!bar) {
        copy_str(app, app_sz, entry);
        if (icon_sz) icon[0] = '\0';
        return;
    }
    copy_slice_str(app, app_sz, entry, (size_t)(bar - entry));
    copy_str(icon, icon_sz, bar + 1);
}

/* Join a + "/" + b into out, truncating safely. */
static void path_join(char *out, size_t n, const char *a, const char *b) {
    if (n == 0) return;
    size_t la = strlen(a);
    if (la >= n) {
        copy_str(out, n, a);
        return;
    }
    memcpy(out, a, la);
    size_t pos = la;
    if (pos + 1 < n) out[pos++] = '/';
    size_t lb = strlen(b);
    if (pos + lb >= n) lb = n - 1 - pos;
    memcpy(out + pos, b, lb);
    out[pos + lb] = '\0';
}

static void rounded_rect(cairo_t *cr, double x, double y, double w, double h,
                         double r) {
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI_2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI_2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI_2, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI_2);
    cairo_close_path(cr);
}

/* Draw `str` clipped to max_w (in logical px), truncating at the end with
 * ".." if needed. The caller must have set the cr font (family/size/weight)
 * matching `size` (used for measuring). */
static void draw_text_clip(cairo_t *cr, double x, double y, double max_w,
                           double size, const char *str) {
    if (max_w <= 4) return;
    if (text_width(size, str) <= max_w) {
        text_draw(cr, x, y, str);
        return;
    }
    char buf[1024];
    size_t n = strlen(str);
    if (n >= sizeof(buf)) n = sizeof(buf) - 1;
    memcpy(buf, str, n);
    buf[n] = '\0';
    size_t len = n;
    while (len > 0) {
        /* Drop one UTF-8 codepoint from the end. */
        do {
            len--;
        } while (len > 0 && ((unsigned char)buf[len] & 0xC0) == 0x80);
        buf[len] = '\0';
        char tmp[1030];
        snprintf(tmp, sizeof(tmp), "%s..", buf);
        if (text_width(size, tmp) <= max_w) {
            text_draw(cr, x, y, tmp);
            return;
        }
    }
    text_draw(cr, x, y, "..");
}

/* Draw a long path keeping its tail: "..last/segments". */
static void draw_path_tail(cairo_t *cr, double x, double y, double max_w,
                           double size, const char *path) {
    if (text_width(size, path) <= max_w) {
        text_draw(cr, x, y, path);
        return;
    }
    size_t n = strlen(path);
    size_t start = 0;
    while (start < n) {
        do {
            start++;
        } while (start < n &&
                 ((unsigned char)path[start] & 0xC0) == 0x80);
        char tmp[1100];
        snprintf(tmp, sizeof(tmp), "..%s", path + start);
        if (text_width(size, tmp) <= max_w) {
            text_draw(cr, x, y, tmp);
            return;
        }
    }
    text_draw(cr, x, y, "..");
}

static void make_abs(const char *in, char *out, size_t n) {
    char rp[PATH_MAX];
    if (realpath(in, rp)) {
        copy_str(out, n, rp);
        return;
    }
    if (in[0] == '/') {
        copy_str(out, n, in);
        return;
    }
    char cwd[PATH_MAX];
    if (getcwd(cwd, sizeof(cwd)))
        path_join(out, n, cwd, in);
    else
        copy_str(out, n, in);
}

/* Open a path in the desktop's file manager (best effort). Double-forks so
 * the dialog does not leave a zombie behind. */
static void spawn_open(const char *target) {
    pid_t pid = fork();
    if (pid < 0) return;
    if (pid == 0) {
        setsid();
        pid_t p2 = fork();
        if (p2 != 0) _exit(0);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        execlp("xdg-open", "xdg-open", target, (char *)NULL);
        execlp("gio", "gio", "open", target, (char *)NULL);
        _exit(127);
    }
    int st;
    waitpid(pid, &st, 0);
}

/* Open an http(s) URL in the default browser (used by the About page). */
static void spawn_url(const char *url) {
    char cmd[512];
    snprintf(cmd, sizeof(cmd), "xdg-open %s", url);
    if (!app_launch_command(cmd)) {
        snprintf(cmd, sizeof(cmd), "gio open %s", url);
        app_launch_command(cmd);
    }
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

/* ---------------- fullscreen pointer-input layer ---------------- */

static void settings_input_render(WdSettings *s);

static void settings_input_configure(void *data,
                                     struct zwlr_layer_surface_v1 *ls,
                                     uint32_t serial, uint32_t width,
                                     uint32_t height) {
    WdSettings *s = data;
    s->input_configured = true;
    s->input_w = (int)width;
    s->input_h = (int)height;
    zwlr_layer_surface_v1_ack_configure(ls, serial);
    settings_input_render(s);
}

static void settings_input_closed(void *data, struct zwlr_layer_surface_v1 *ls) {
    (void)data;
    (void)ls;
}

static const struct zwlr_layer_surface_v1_listener settings_input_listener = {
    .configure = settings_input_configure,
    .closed = settings_input_closed,
};

/* Attach a fully transparent buffer to the fixed fullscreen input surface.
 * That surface only exists to receive pointer events with stable output-local
 * coordinates while the dialog itself is moved via layer-surface margins. */
static void settings_input_render(WdSettings *s) {
    if (!s->input_surface || !s->input_configured) return;
    int scale = settings_scale(s);
    int w = s->input_w > 0 ? s->input_w : 1;
    int h = s->input_h > 0 ? s->input_h : 1;
    int pw = w * scale, ph = h * scale;
    int stride = pw * 4;
    size_t size = (size_t)stride * ph;

    if (!s->input_buffer || s->input_shm_size != size) {
        if (s->input_buffer) {
            wl_buffer_destroy(s->input_buffer);
            s->input_buffer = NULL;
        }
        if (s->input_shm) {
            munmap(s->input_shm, s->input_shm_size);
            s->input_shm = NULL;
        }
        int fd = settings_shm_file(size);
        if (fd < 0) return;
        void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (data == MAP_FAILED) {
            close(fd);
            return;
        }
        memset(data, 0, size); /* fully transparent */
        struct wl_shm_pool *pool = wl_shm_create_pool(s->wl->shm, fd, size);
        s->input_buffer = wl_shm_pool_create_buffer(
            pool, 0, pw, ph, stride, WL_SHM_FORMAT_ARGB8888);
        wl_shm_pool_destroy(pool);
        close(fd);
        s->input_shm = data;
        s->input_shm_size = size;
    }
    wl_surface_set_buffer_scale(s->input_surface, scale);
    wl_surface_attach(s->input_surface, s->input_buffer, 0, 0);
    wl_surface_damage(s->input_surface, 0, 0, w, h);
    wl_surface_commit(s->input_surface);
}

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
    /* The drawing surface ignores pointer input: the fixed fullscreen input
     * surface created below receives it at stable output coordinates. */
    struct wl_region *empty =
        wl_compositor_create_region(s->wl->compositor);
    if (empty) {
        wl_surface_set_input_region(s->surface, empty);
        wl_region_destroy(empty);
    }
    /* Exclusive keyboard focus: while the settings dialog is open it owns
     * the keyboard so the numeric entry boxes can receive typed digits. */
    zwlr_layer_surface_v1_set_keyboard_interactivity(
        s->layer_surface, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);

    /* Fullscreen transparent pointer-input layer (never moves). */
    s->input_surface = wl_compositor_create_surface(s->wl->compositor);
    s->input_layer_surface = zwlr_layer_shell_v1_get_layer_surface(
        s->wl->layer_shell, s->input_surface, out,
        ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "waydock-settings-input");
    if (!s->input_layer_surface) {
        wl_surface_destroy(s->input_surface);
        s->input_surface = NULL;
        zwlr_layer_surface_v1_destroy(s->layer_surface);
        s->layer_surface = NULL;
        wl_surface_destroy(s->surface);
        s->surface = NULL;
        return false;
    }
    zwlr_layer_surface_v1_add_listener(s->input_layer_surface,
                                       &settings_input_listener, s);
    zwlr_layer_surface_v1_set_exclusive_zone(s->input_layer_surface, -1);
    zwlr_layer_surface_v1_set_keyboard_interactivity(
        s->input_layer_surface,
        ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
    zwlr_layer_surface_v1_set_anchor(
        s->input_layer_surface,
        ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
            ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
            ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_size(s->input_layer_surface, 0, 0);
    s->input_configured = false;
    wl_surface_commit(s->input_surface);
    return true;
}

static void settings_teardown_surface(WdSettings *s) {
    if (s->input_buffer) {
        wl_buffer_destroy(s->input_buffer);
        s->input_buffer = NULL;
    }
    if (s->input_shm) {
        munmap(s->input_shm, s->input_shm_size);
        s->input_shm = NULL;
        s->input_shm_size = 0;
    }
    if (s->input_layer_surface) {
        zwlr_layer_surface_v1_destroy(s->input_layer_surface);
        s->input_layer_surface = NULL;
    }
    if (s->input_surface) {
        wl_surface_destroy(s->input_surface);
        s->input_surface = NULL;
    }
    s->input_configured = false;
    for (int b = 0; b < 2; b++) {
        if (s->buffers[b]) {
            wl_buffer_destroy(s->buffers[b]);
            s->buffers[b] = NULL;
        }
        if (s->shm_data[b]) {
            munmap(s->shm_data[b], s->shm_size);
            s->shm_data[b] = NULL;
        }
        s->buf_busy[b] = false;
    }
    s->shm_size = 0;
    s->buf_pw = 0;
    s->buf_ph = 0;
    s->buf_index = 0;
    s->redraw_pending = false;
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
    s->live = cfg;
    s->output = output;
    s->hover = -1;
    s->drag = -1;
    s->browse_selected = -1;
    snprintf(s->config_path, sizeof(s->config_path), "%s",
             config_default_write_path());
    return true;
}

void settings_destroy(WdSettings *s) {
    if (s->has_draft) {
        config_free(&s->draft);
        s->has_draft = false;
    }
    settings_teardown_surface(s);
    memset(s, 0, sizeof(*s));
}

void settings_set_on_change(WdSettings *s,
                            void (*cb)(void *userdata, bool apply),
                            void *userdata) {
    s->on_change = cb;
    s->on_change_userdata = userdata;
}

void settings_set_on_close(WdSettings *s, void (*cb)(void *userdata),
                           void *userdata) {
    s->on_close = cb;
    s->on_close_userdata = userdata;
}

void settings_refresh_cfg(WdSettings *s, WaydockConfig *cfg) {
    s->live = cfg;
    if (s->visible && s->has_draft) {
        /* Refresh the staged values from the newly loaded config. */
        config_assign(&s->draft, cfg);
        s->cfg = &s->draft;
        s->dirty = false;
        s->apply_msg[0] = '\0';
    } else {
        s->cfg = cfg;
    }
}

void settings_set_config_path(WdSettings *s, const char *path) {
    if (!path) path = "";
    snprintf(s->config_path, sizeof(s->config_path), "%s", path);
}

/* ---------------- file browser helpers ---------------- */

static int browse_cmp(const void *a, const void *b) {
    const WdSettingsBrowseEntry *ea = a;
    const WdSettingsBrowseEntry *eb = b;
    if (ea->is_dir != eb->is_dir) return ea->is_dir ? -1 : 1;
    return strcasecmp(ea->name, eb->name);
}

static void browse_load(WdSettings *s) {
    s->browse_count = 0;
    s->browse_selected = -1;
    s->browse_scroll = 0;
    s->export_editing = false;

    DIR *d = opendir(s->browse_dir);
    if (!d) {
        set_status(s, false, "错误：无法打开目录 %s", s->browse_dir);
        return;
    }
    struct dirent *de;
    while ((de = readdir(d)) &&
           s->browse_count < WD_SETTINGS_BROWSE_MAX) {
        if (de->d_name[0] == '.') continue;
        if (strlen(de->d_name) >= WD_SETTINGS_NAME_MAX) continue;
        char full[WD_SETTINGS_PATH_MAX + WD_SETTINGS_NAME_MAX];
        snprintf(full, sizeof(full), "%s/%s", s->browse_dir, de->d_name);
        struct stat st;
        if (stat(full, &st) != 0) continue;
        bool is_dir = S_ISDIR(st.st_mode);
        if (!is_dir) {
            /* Icon pack selection only needs directories. */
            if (s->browse_mode == WD_BROWSE_ICON_PACK) continue;
            const char *dot = strrchr(de->d_name, '.');
            if (s->browse_mode == WD_BROWSE_ICON_FILE) {
                if (!dot || (strcasecmp(dot, ".png") != 0 &&
                             strcasecmp(dot, ".svg") != 0 &&
                             strcasecmp(dot, ".xpm") != 0))
                    continue;
            } else if (!dot || strcasecmp(dot, ".conf") != 0) {
                continue;
            }
        }
        WdSettingsBrowseEntry *e = &s->browse_entries[s->browse_count++];
        snprintf(e->name, sizeof(e->name), "%s", de->d_name);
        e->is_dir = is_dir;
    }
    closedir(d);
    qsort(s->browse_entries, (size_t)s->browse_count,
          sizeof(s->browse_entries[0]), browse_cmp);
}

static void browse_enter_dir(WdSettings *s, const char *name) {
    char next[WD_SETTINGS_PATH_MAX + WD_SETTINGS_NAME_MAX];
    if (strcmp(s->browse_dir, "/") == 0)
        snprintf(next, sizeof(next), "/%s", name);
    else
        path_join(next, sizeof(next), s->browse_dir, name);
    char rp[PATH_MAX];
    if (realpath(next, rp))
        copy_str(next, sizeof(next), rp);
    copy_str(s->browse_dir, sizeof(s->browse_dir), next);
    s->status[0] = '\0';
    browse_load(s);
}

static void browse_go_up(WdSettings *s) {
    if (strcmp(s->browse_dir, "/") == 0) return;
    char *slash = strrchr(s->browse_dir, '/');
    if (!slash) return;
    if (slash == s->browse_dir)
        slash[1] = '\0';
    else
        *slash = '\0';
    s->status[0] = '\0';
    browse_load(s);
}

static void browse_close(WdSettings *s) {
    s->browse_mode = WD_BROWSE_NONE;
    s->browse_count = 0;
    s->browse_selected = -1;
    s->browse_scroll = 0;
    s->export_editing = false;
}

static void browse_start(WdSettings *s, WdBrowseMode mode) {
    s->browse_mode = mode;
    s->edit_kind = WD_SK_COUNT;
    s->edit_cursor = 0;
    s->edit_buf[0] = '\0';
    s->drag = -1;
    s->status[0] = '\0';

    char dir[WD_SETTINGS_PATH_MAX];
    dir[0] = '\0';
    if (mode == WD_BROWSE_ICON_PACK && s->cfg && s->cfg->icon_pack &&
        *s->cfg->icon_pack && access(s->cfg->icon_pack, R_OK | X_OK) == 0) {
        copy_str(dir, sizeof(dir), s->cfg->icon_pack);
    }
    if (!dir[0]) {
        const char *cp = s->config_path[0] ? s->config_path
                                           : config_default_write_path();
        char abs[WD_SETTINGS_PATH_MAX];
        make_abs(cp, abs, sizeof(abs));
        copy_str(dir, sizeof(dir), abs);
        char *slash = strrchr(dir, '/');
        if (slash) {
            if (slash == dir) slash[1] = '\0';
            else *slash = '\0';
        } else {
            const char *home = getenv("HOME");
            copy_str(dir, sizeof(dir), home && *home ? home : "/");
        }
        if (access(dir, R_OK | X_OK) != 0) {
            const char *home = getenv("HOME");
            copy_str(dir, sizeof(dir), home && *home ? home : "/");
        }
        if (access(dir, R_OK | X_OK) != 0) copy_str(dir, sizeof(dir), "/");
    }
    copy_str(s->browse_dir, sizeof(s->browse_dir), dir);

    if (mode == WD_BROWSE_EXPORT) {
        snprintf(s->export_name, sizeof(s->export_name), "waydock.conf");
        s->export_cursor = (int)strlen(s->export_name);
    }
    browse_load(s);
}

/* ---------------- config actions ---------------- */

/* Commit the staged draft into the live config and let the owner persist it
 * and refresh the docks. */
static void apply_draft(WdSettings *s) {
    if (!s->live || !s->has_draft) return;
    config_assign(s->live, &s->draft);
    s->dirty = false;
    snprintf(s->apply_msg, sizeof(s->apply_msg), "%s", "已应用新配置");
    if (s->on_change) s->on_change(s->on_change_userdata, true);
}

/* Parse `path` and, on success, swap its contents into the live config and
 * persist it (apply=true). */
static bool do_import(WdSettings *s, const char *path) {
    WaydockConfig *fresh = calloc(1, sizeof(*fresh));
    if (!fresh) {
        set_status(s, false, "错误：内存不足");
        return false;
    }
    config_set_defaults(fresh);
    const char *err = NULL;
    if (!config_load(fresh, path, &err)) {
        set_status(s, false, "导入失败：%s", err ? err : "无法读取配置文件");
        config_free(fresh);
        free(fresh);
        return false;
    }
    WaydockConfig old = *s->cfg;
    *s->cfg = *fresh;
    free(fresh);
    config_free(&old);
    s->edit_kind = WD_SK_COUNT;
    s->edit_cursor = 0;
    s->edit_buf[0] = '\0';
    set_status(s, true, "已导入配置：%s", path);
    apply_draft(s);
    return true;
}

static bool do_export(WdSettings *s) {
    if (!s->export_name[0]) {
        set_status(s, false, "错误：请输入文件名");
        return false;
    }
    if (strchr(s->export_name, '/')) {
        set_status(s, false, "错误：文件名不能包含 '/'");
        return false;
    }
    char dest[WD_SETTINGS_PATH_MAX + WD_SETTINGS_NAME_MAX];
    if (strcmp(s->browse_dir, "/") == 0)
        snprintf(dest, sizeof(dest), "/%s", s->export_name);
    else
        snprintf(dest, sizeof(dest), "%s/%s", s->browse_dir, s->export_name);
    if (config_save(s->cfg, dest) != 0) {
        set_status(s, false, "导出失败：无法写入 %s", dest);
        return false;
    }
    set_status(s, true, "已导出到 %s", dest);
    return true;
}

static void do_open_location(WdSettings *s) {
    const char *cp = s->config_path[0] ? s->config_path
                                       : config_default_write_path();
    char abs[WD_SETTINGS_PATH_MAX];
    make_abs(cp, abs, sizeof(abs));
    char dir[WD_SETTINGS_PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", abs);
    char *slash = strrchr(dir, '/');
    if (slash) {
        if (slash == dir) slash[1] = '\0';
        else *slash = '\0';
    } else {
        snprintf(dir, sizeof(dir), ".");
    }
    set_status(s, true, "配置文件：%s", abs);
    if (access(dir, F_OK) == 0) spawn_open(dir);
}

/* ---------------- layout ---------------- */

static void set_widget(WdSettings *s, WdSettingWidgetKind k, int x, int y,
                       int w, int h) {
    WdSettingWidget *wd = &s->widgets[k];
    wd->x = x;
    wd->y = y;
    wd->w = w;
    wd->h = h;
    wd->kind = k;
}

/* Recompute all widget rectangles for the current view/tab. Rectangles of
 * widgets not present in the current view remain all-zero (w=0, h=0) so
 * hit testing ignores them. */
static void settings_layout(WdSettings *s) {
    memset(s->widgets, 0, sizeof(s->widgets));

    if (s->browse_mode != WD_BROWSE_NONE) {
        set_widget(s, WD_SK_BTN_BROWSE_UP, SETTINGS_W - SETTINGS_MARGIN - 110,
                   88, 110, 34);
        for (int r = 0; r < WD_SETTINGS_BROWSE_ROWS; r++)
            set_widget(s, (WdSettingWidgetKind)(WD_SK_BROWSE_ROW_BASE + r),
                       28, 140 + r * 32,
                       SETTINGS_W - 28 - 28 - 80, 30);
        set_widget(s, WD_SK_BTN_BROWSE_PREV, SETTINGS_W - SETTINGS_MARGIN - 64,
                   140, 64, 30);
        set_widget(s, WD_SK_BTN_BROWSE_NEXT, SETTINGS_W - SETTINGS_MARGIN - 64,
                   174, 64, 30);
        if (s->browse_mode == WD_BROWSE_EXPORT)
            set_widget(s, WD_SK_BROWSE_NAME, 84, 440, 360, 30);
        set_widget(s, WD_SK_BTN_BROWSE_OK,
                   SETTINGS_W - SETTINGS_MARGIN - 100 - 8 - 100,
                   SETTINGS_FOOTER_Y, 100, 34);
        set_widget(s, WD_SK_BTN_BROWSE_CANCEL,
                   SETTINGS_W - SETTINGS_MARGIN - 100,
                   SETTINGS_FOOTER_Y, 100, 34);
        return;
    }

    for (int i = 0; i < 9; i++)
        set_widget(s, (WdSettingWidgetKind)(WD_SK_TAB_POS + i),
                   SETTINGS_TAB_X, SETTINGS_TAB_Y0 + i * SETTINGS_TAB_STEP,
                   SETTINGS_TAB_W, SETTINGS_TAB_H);

    set_widget(s, WD_SK_BTN_APPLY,
               SETTINGS_W - SETTINGS_MARGIN - 100 - 8 - 100,
               SETTINGS_FOOTER_Y, 100, 34);
    set_widget(s, WD_SK_BTN_CLOSE, SETTINGS_W - SETTINGS_MARGIN - 100,
               SETTINGS_FOOTER_Y, 100, 34);

    int x = SETTINGS_CX, cw = SETTINGS_CW;
    if (s->tab == TAB_POS) {
        int rw = (cw - 3 * 6) / 4;
        for (int i = 0; i < 4; i++)
            set_widget(s, (WdSettingWidgetKind)(WD_SK_POS_BOTTOM + i),
                       x + i * (rw + 6), 118, rw, 34);
        int rw3 = (cw - 2 * 6) / 3;
        for (int i = 0; i < 3; i++)
            set_widget(s, (WdSettingWidgetKind)(WD_SK_ALIGN_CENTER + i),
                       x + i * (rw3 + 6), 212, rw3, 34);
        set_widget(s, WD_SK_SLIDER_MARGIN, x, 304, cw, 48);
    } else if (s->tab == TAB_SIZE) {
        set_widget(s, WD_SK_SLIDER_THICKNESS, x, 116, cw, 48);
        set_widget(s, WD_SK_SLIDER_ICON, x, 176, cw, 48);
        set_widget(s, WD_SK_SLIDER_PADDING, x, 236, cw, 48);
    } else if (s->tab == TAB_BEHAVIOR) {
        for (int i = 0; i < 3; i++) {
            set_widget(s, (WdSettingWidgetKind)(WD_SK_TOGGLE_RUNNING + i),
                       x, 116 + i * 58, cw, 52);
        }
    } else if (s->tab == TAB_BEAUTY) {
        int rw = (cw - 3 * 6) / 4;
        for (int i = 0; i < 4; i++)
            set_widget(s, (WdSettingWidgetKind)(WD_SK_EFFECT_NONE + i),
                       x + i * (rw + 6), 118, rw, 34);
        set_widget(s, WD_SK_TOGGLE_ANIM, x, 164, cw, 52);
        set_widget(s, WD_SK_BTN_ICON_PACK, x, 280, 200, 34);
        set_widget(s, WD_SK_BTN_ICON_PACK_CLEAR, x + 210, 280, 110, 34);
    } else if (s->tab == TAB_WIDGETS) {
        int rw = (cw - 4 * 8) / 5;
        const int wbtns[9] = { WD_SK_BTN_W_CLOCK, WD_SK_BTN_W_DATE,
                               WD_SK_BTN_W_CPU,   WD_SK_BTN_W_MEM,
                               WD_SK_BTN_W_DISK,  WD_SK_BTN_W_NET,
                               WD_SK_BTN_W_UPTIME, WD_SK_BTN_W_BAT,
                               WD_SK_BTN_W_TRASH };
        for (int i = 0; i < 9; i++)
            set_widget(s, (WdSettingWidgetKind)wbtns[i],
                       x + (i % 5) * (rw + 8), 116 + (i / 5) * 38, rw, 32);
        set_widget(s, WD_SK_BTN_W_PREV, x + cw - 128, 204, 60, 26);
        set_widget(s, WD_SK_BTN_W_NEXT, x + cw - 64, 204, 60, 26);
        int wy = 236;
        for (int r = 0; r < WD_SETTINGS_WIDGET_ROWS; r++) {
            set_widget(s, (WdSettingWidgetKind)(WD_SK_W_ROW_BASE + r),
                       x, wy + r * 34, cw - 56, 30);
            set_widget(s, (WdSettingWidgetKind)(WD_SK_W_DEL_BASE + r),
                       x + cw - 50, wy + r * 34 + 2, 48, 26);
        }
        set_widget(s, WD_SK_BTN_DIV_ADD, x, 422, 130, 32);
        set_widget(s, WD_SK_BTN_DIV_REM, x + 140, 422, 140, 32);
    } else if (s->tab == TAB_ICONS) {
        set_widget(s, WD_SK_I_APP, x + 56, 116, cw - 56, 28);
        set_widget(s, WD_SK_I_ICON, x + 56, 150, cw - 56 - 86 - 8, 28);
        set_widget(s, WD_SK_BTN_I_BROWSE, x + cw - 86, 150, 86, 28);
        set_widget(s, WD_SK_BTN_I_APPLY, x, 190, 140, 32);
        set_widget(s, WD_SK_BTN_I_PREV, x + cw - 128, 250, 60, 26);
        set_widget(s, WD_SK_BTN_I_NEXT, x + cw - 64, 250, 60, 26);
        for (int r = 0; r < WD_SETTINGS_ICON_ROWS; r++) {
            set_widget(s, (WdSettingWidgetKind)(WD_SK_I_ROW_BASE + r),
                       x, 286 + r * 32, cw - 56, 28);
            set_widget(s, (WdSettingWidgetKind)(WD_SK_I_DEL_BASE + r),
                       x + cw - 50, 286 + r * 32 + 1, 48, 26);
        }
    } else if (s->tab == TAB_LAUNCHER) {
        int label_w = 60;
        int fw = cw - label_w;
        set_widget(s, WD_SK_L_NAME, x + label_w, 116, fw, 28);
        set_widget(s, WD_SK_L_ICON, x + label_w, 150, fw, 28);
        set_widget(s, WD_SK_L_CMD, x + label_w, 184, fw, 28);
        set_widget(s, WD_SK_BTN_L_DETECT, x, 224, 110, 32);
        set_widget(s, WD_SK_BTN_L_ADD, x + 120, 224, 120, 32);
        /* "Existing launchers" header row with pagination on the right. */
        set_widget(s, WD_SK_BTN_L_PREV, x + cw - 128, 306, 60, 26);
        set_widget(s, WD_SK_BTN_L_NEXT, x + cw - 64, 306, 60, 26);
        for (int r = 0; r < WD_SETTINGS_LAUNCHER_ROWS; r++) {
            set_widget(s, (WdSettingWidgetKind)(WD_SK_L_ROW_BASE + r),
                       x, 342 + r * 34, cw - 56, 30);
            set_widget(s, (WdSettingWidgetKind)(WD_SK_L_DEL_BASE + r),
                       x + cw - 50, 342 + r * 34 + 2, 48, 26);
        }
    } else if (s->tab == TAB_CONFIG) {
        set_widget(s, WD_SK_BTN_OPEN_CONFIG, x, 118, 240, 34);
        set_widget(s, WD_SK_BTN_IMPORT, x, 162, 240, 34);
        set_widget(s, WD_SK_BTN_EXPORT, x, 206, 240, 34);
    } else if (s->tab == TAB_ABOUT) {
        set_widget(s, WD_SK_BTN_ABOUT_GITHUB, x, 348, 230, 34);
    }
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
static bool is_slider_kind(int k) {
    return k == WD_SK_SLIDER_THICKNESS || k == WD_SK_SLIDER_ICON ||
           k == WD_SK_SLIDER_MARGIN || k == WD_SK_SLIDER_PADDING;
}

static void draw_section(cairo_t *cr, int x, int y, const char *label) {
    text_set_font(cr, 12.0, 1);
    cairo_set_source_rgba(cr, 0.66, 0.70, 0.78, 1.0);
    text_draw(cr, x, y, label);
    text_set_font(cr, 13.0, 0);
}

/* macOS-style grouped card behind a set of controls. */
static void draw_card(cairo_t *cr, double x, double y, double w, double h) {
    rounded_rect(cr, x, y, w, h, 10);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.045);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.075);
    cairo_set_line_width(cr, 1);
    cairo_stroke(cr);
}

/* Colored result/error line used by several pages and the footer. */
static void draw_status_line(cairo_t *cr, double x, double y, double max_w,
                             const char *text, bool ok) {
    if (!text || !text[0]) return;
    if (ok)
        cairo_set_source_rgba(cr, 0.45, 0.80, 0.62, 1.0);
    else
        cairo_set_source_rgba(cr, 0.96, 0.48, 0.48, 1.0);
    text_set_font(cr, 12.0, 0);
    draw_text_clip(cr, x, y, max_w, 12.0, text);
}

/* Rounded dark text field with an accent focus ring while editing. */
static void draw_text_field(cairo_t *cr, int x, int y, int w, int h,
                            const char *value, bool editing, int cursor) {
    rounded_rect(cr, x + 0.5, y + 0.5, w - 1, h - 1, 7);
    if (editing) {
        cairo_set_source_rgba(cr, 0.10, 0.14, 0.22, 0.95);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 0.30, 0.58, 1.0, 1.0);
        cairo_set_line_width(cr, 1.5);
        cairo_stroke(cr);
    } else {
        cairo_set_source_rgba(cr, 0, 0, 0, 0.25);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 1, 1, 1, 0.10);
        cairo_set_line_width(cr, 1);
        cairo_stroke(cr);
    }
    text_set_font(cr, 13.0, 0);
    cairo_set_source_rgba(cr, 0.93, 0.94, 0.97, 1.0);
    draw_text_clip(cr, x + 10, y + h / 2.0 + 4.5, w - 20, 13.0, value);
    if (editing) {
        char pr[WD_SETTINGS_CMD_MAX + 8];
        int n = cursor < (int)sizeof(pr) - 1 ? cursor : (int)sizeof(pr) - 1;
        if (n < 0) n = 0;
        memcpy(pr, value, (size_t)n);
        pr[n] = '\0';
        double cx = x + 10 + text_width(13.0, pr) + 1;
        cairo_set_source_rgba(cr, 0.45, 0.70, 1.0, 1.0);
        cairo_rectangle(cr, cx, y + (h - 15) / 2.0, 1.6, 15);
        cairo_fill(cr);
    }
}

static void draw_radio(cairo_t *cr, int x, int y, int w, int h,
                       const char *label, bool selected, bool hover) {
    rounded_rect(cr, x, y, w, h, 8);
    if (selected) {
        cairo_pattern_t *g = cairo_pattern_create_linear(0, y, 0, y + h);
        cairo_pattern_add_color_stop_rgba(g, 0.0, 0.24, 0.53, 0.99, 1.0);
        cairo_pattern_add_color_stop_rgba(g, 1.0, 0.13, 0.40, 0.89, 1.0);
        cairo_set_source(cr, g);
        cairo_fill_preserve(cr);
        cairo_pattern_destroy(g);
        cairo_set_source_rgba(cr, 1, 1, 1, 0.18);
        cairo_set_line_width(cr, 1);
        cairo_stroke(cr);
    } else {
        cairo_set_source_rgba(cr, 1, 1, 1, hover ? 0.09 : 0.05);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 1, 1, 1, hover ? 0.14 : 0.07);
        cairo_set_line_width(cr, 1);
        cairo_stroke(cr);
    }
    text_set_font(cr, 13.0, selected ? 1 : 0);
    if (selected)
        cairo_set_source_rgba(cr, 1, 1, 1, 1.0);
    else
        cairo_set_source_rgba(cr, 0.78, 0.81, 0.88, 1.0);
    double tw = text_width(13.0, label);
    text_draw(cr, x + (w - tw) / 2.0, y + h / 2.0 + 5, label);
    text_set_font(cr, 13.0, 0);
}

static void draw_check(cairo_t *cr, int x, int y, int w, int h,
                       const char *label, bool checked, bool hover) {
    if (hover) {
        rounded_rect(cr, x, y, w, h, 8);
        cairo_set_source_rgba(cr, 1, 1, 1, 0.045);
        cairo_fill(cr);
    }
    text_set_font(cr, 13.0, 0);
    cairo_set_source_rgba(cr, 0.93, 0.94, 0.97, 1.0);
    text_draw(cr, x + 12, y + h / 2.0 + 5, label);

    double tw = 40, th = 24;
    double tx = x + w - tw - 8;
    double ty = y + (h - th) / 2.0;
    rounded_rect(cr, tx, ty, tw, th, th / 2);
    if (checked) {
        cairo_pattern_t *g = cairo_pattern_create_linear(0, ty, 0, ty + th);
        cairo_pattern_add_color_stop_rgba(g, 0.0, 0.24, 0.53, 0.99, 1.0);
        cairo_pattern_add_color_stop_rgba(g, 1.0, 0.13, 0.40, 0.89, 1.0);
        cairo_set_source(cr, g);
        cairo_fill(cr);
        cairo_pattern_destroy(g);
    } else {
        cairo_set_source_rgba(cr, 1, 1, 1, 0.16);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 1, 1, 1, 0.10);
        cairo_set_line_width(cr, 1);
        cairo_stroke(cr);
    }
    double kx = checked ? tx + tw - th / 2.0 : tx + th / 2.0;
    double ky = ty + th / 2.0;
    cairo_set_source_rgba(cr, 0, 0, 0, 0.20);
    cairo_new_sub_path(cr);
    cairo_arc(cr, kx, ky + 1, th / 2.0 - 3.0, 0, 2 * M_PI);
    cairo_fill(cr);
    cairo_set_source_rgba(cr, 1, 1, 1, 1.0);
    cairo_new_sub_path(cr);
    cairo_arc(cr, kx, ky, th / 2.0 - 3.0, 0, 2 * M_PI);
    cairo_fill(cr);
}

static void draw_slider(cairo_t *cr, int x, int y, int w, int h, int value,
                        int lo, int hi, const char *label, bool drag,
                        bool editing, const char *edit_buf, int edit_cursor) {
    char buf[32];
    text_set_font(cr, 13.0, 0);
    cairo_set_source_rgba(cr, 0.93, 0.94, 0.97, 1.0);
    text_draw(cr, x, y + 16, label);

    /* Numeric value: show the typed buffer while editing, else the value. */
    const char *shown = buf;
    if (editing) shown = edit_buf;
    else snprintf(buf, sizeof(buf), "%d", value);

    double vw = text_width(13.0, shown);
    double box_w = fmax(40.0, vw + 16);
    double box_x = x + w - box_w;

    if (editing) {
        rounded_rect(cr, box_x + 0.5, y + 0.5, box_w - 1, 22, 6);
        cairo_set_source_rgba(cr, 0.10, 0.14, 0.22, 0.95);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 0.30, 0.58, 1.0, 1.0);
        cairo_set_line_width(cr, 1.5);
        cairo_stroke(cr);
        cairo_set_source_rgba(cr, 0.95, 0.96, 0.98, 1.0);
        text_draw(cr, box_x + 7, y + 16, shown);
        char pr[16];
        int n = edit_cursor < (int)sizeof(pr) - 1 ? edit_cursor
                                                  : (int)sizeof(pr) - 1;
        if (n < 0) n = 0;
        memcpy(pr, shown, (size_t)n);
        pr[n] = '\0';
        double cur_x = box_x + 7 + text_width(13.0, pr) + 1;
        cairo_set_source_rgba(cr, 0.45, 0.70, 1.0, 1.0);
        cairo_rectangle(cr, cur_x, y + 5, 1.5, 13);
        cairo_fill(cr);
    } else {
        rounded_rect(cr, box_x + 0.5, y + 0.5, box_w - 1, 22, 6);
        cairo_set_source_rgba(cr, 0, 0, 0, 0.22);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 1, 1, 1, 0.12);
        cairo_set_line_width(cr, 1);
        cairo_stroke(cr);
        cairo_set_source_rgba(cr, 0.9, 0.9, 0.94, 1.0);
        double tw = text_width(13.0, shown);
        text_draw(cr, box_x + (box_w - tw) / 2.0, y + 16, shown);
    }

    double ty = y + h - 8;
    double range = (hi - lo) > 0 ? (hi - lo) : 1;
    double frac = (value - lo) / range;
    if (frac < 0) frac = 0;
    if (frac > 1) frac = 1;
    rounded_rect(cr, x, ty - 2, w, 4, 2);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.12);
    cairo_fill(cr);
    if (w * frac > 1.0) {
        rounded_rect(cr, x, ty - 2, w * frac, 4, 2);
        cairo_set_source_rgba(cr, 0.24, 0.53, 0.99, 1.0);
        cairo_fill(cr);
    }
    double kx = x + w * frac;
    cairo_set_source_rgba(cr, 0, 0, 0, 0.28);
    cairo_new_sub_path(cr);
    cairo_arc(cr, kx, ty + 1, 7, 0, 2 * M_PI);
    cairo_fill(cr);
    cairo_set_source_rgba(cr, 1, 1, 1, drag ? 0.96 : 1.0);
    cairo_new_sub_path(cr);
    cairo_arc(cr, kx, ty, 7, 0, 2 * M_PI);
    cairo_fill(cr);
}

static void draw_button(cairo_t *cr, int x, int y, int w, int h,
                        const char *label, bool hover, bool accent) {
    rounded_rect(cr, x + 0.5, y + 0.5, w - 1, h - 1, 8);
    if (accent) {
        cairo_pattern_t *g = cairo_pattern_create_linear(0, y, 0, y + h);
        if (hover) {
            cairo_pattern_add_color_stop_rgba(g, 0.0, 0.30, 0.60, 1.0, 1.0);
            cairo_pattern_add_color_stop_rgba(g, 1.0, 0.15, 0.43, 0.93, 1.0);
        } else {
            cairo_pattern_add_color_stop_rgba(g, 0.0, 0.24, 0.53, 0.99, 1.0);
            cairo_pattern_add_color_stop_rgba(g, 1.0, 0.12, 0.39, 0.88, 1.0);
        }
        cairo_set_source(cr, g);
        cairo_fill_preserve(cr);
        cairo_pattern_destroy(g);
        cairo_set_source_rgba(cr, 1, 1, 1, hover ? 0.24 : 0.16);
        cairo_set_line_width(cr, 1);
        cairo_stroke(cr);
    } else {
        cairo_set_source_rgba(cr, 1, 1, 1, hover ? 0.12 : 0.07);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, 1, 1, 1, hover ? 0.18 : 0.10);
        cairo_set_line_width(cr, 1);
        cairo_stroke(cr);
    }
    text_set_font(cr, 13.0, accent ? 1 : 0);
    cairo_set_source_rgba(cr, accent ? 1.0 : 0.93, accent ? 1.0 : 0.94,
                          accent ? 1.0 : 0.97, 1.0);
    double tw = text_width(13.0, label);
    text_draw(cr, x + (w - tw) / 2.0, y + h / 2.0 + 5, label);
    text_set_font(cr, 13.0, 0);
}

/* Small vector icon shown before each sidebar label. The caller sets the
 * source color before calling; all strokes/fills use it. */
static void draw_tab_icon(cairo_t *cr, int idx, double cx, double cy) {
    cairo_save(cr);
    /* Text drawing leaves a current point behind; without clearing it, the
     * first cairo_arc() would connect that point to the icon with a stray
     * diagonal line. */
    cairo_new_path(cr);
    cairo_set_line_width(cr, 1.5);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    switch (idx) {
    case 0: /* position: monitor + dock bar */
        rounded_rect(cr, cx - 8, cy - 7, 16, 14, 3);
        cairo_stroke(cr);
        rounded_rect(cr, cx - 5, cy + 2, 10, 2.5, 1.2);
        cairo_fill(cr);
        break;
    case 1: /* size: diagonal resize arrows */
        cairo_move_to(cr, cx - 6, cy + 6);
        cairo_line_to(cr, cx + 6, cy - 6);
        cairo_stroke(cr);
        cairo_move_to(cr, cx - 1, cy + 6);
        cairo_line_to(cr, cx - 6, cy + 6);
        cairo_line_to(cr, cx - 6, cy + 1);
        cairo_stroke(cr);
        cairo_move_to(cr, cx + 1, cy - 6);
        cairo_line_to(cr, cx + 6, cy - 6);
        cairo_line_to(cr, cx + 6, cy - 1);
        cairo_stroke(cr);
        break;
    case 2: /* behavior: toggle */
        rounded_rect(cr, cx - 8, cy - 5, 16, 10, 5);
        cairo_stroke(cr);
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx + 3.5, cy, 2.8, 0, 2 * M_PI);
        cairo_fill(cr);
        break;
    case 3: /* beauty: sparkle */
        cairo_move_to(cr, cx, cy - 7);
        cairo_line_to(cr, cx + 1.8, cy - 1.8);
        cairo_line_to(cr, cx + 7, cy);
        cairo_line_to(cr, cx + 1.8, cy + 1.8);
        cairo_line_to(cr, cx, cy + 7);
        cairo_line_to(cr, cx - 1.8, cy + 1.8);
        cairo_line_to(cr, cx - 7, cy);
        cairo_line_to(cr, cx - 1.8, cy - 1.8);
        cairo_close_path(cr);
        cairo_fill(cr);
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx + 6, cy - 5.5, 1.4, 0, 2 * M_PI);
        cairo_fill(cr);
        break;
    case 4: /* widgets: 2x2 grid */
        for (int r = 0; r < 2; r++)
            for (int c = 0; c < 2; c++) {
                rounded_rect(cr, cx - 7 + c * 8, cy - 7 + r * 8, 6, 6, 1.5);
                cairo_fill(cr);
            }
        break;
    case 5: /* icons: picture */
        rounded_rect(cr, cx - 8, cy - 6.5, 16, 13, 2.5);
        cairo_stroke(cr);
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx - 3.5, cy - 2.2, 1.5, 0, 2 * M_PI);
        cairo_fill(cr);
        cairo_move_to(cr, cx - 6, cy + 4);
        cairo_line_to(cr, cx - 2, cy);
        cairo_line_to(cr, cx + 1, cy + 2.5);
        cairo_line_to(cr, cx + 3.5, cy + 0.5);
        cairo_line_to(cr, cx + 6, cy + 3);
        cairo_stroke(cr);
        break;
    case 6: /* launcher: terminal */
        rounded_rect(cr, cx - 8, cy - 6.5, 16, 13, 2.5);
        cairo_stroke(cr);
        cairo_move_to(cr, cx - 4.5, cy - 2.5);
        cairo_line_to(cr, cx - 1.5, cy);
        cairo_line_to(cr, cx - 4.5, cy + 2.5);
        cairo_stroke(cr);
        cairo_move_to(cr, cx + 0.5, cy + 2.5);
        cairo_line_to(cr, cx + 4, cy + 2.5);
        cairo_stroke(cr);
        break;
    case 7: /* config: sliders */
        for (int i = 0; i < 3; i++) {
            double ly = cy - 5 + i * 5;
            cairo_move_to(cr, cx - 7, ly);
            cairo_line_to(cr, cx + 7, ly);
            cairo_stroke(cr);
        }
        {
            double kxs[3] = { cx - 2.5, cx + 2.5, cx - 0.5 };
            for (int i = 0; i < 3; i++) {
                cairo_new_sub_path(cr);
                cairo_arc(cr, kxs[i], cy - 5 + i * 5, 2.0, 0, 2 * M_PI);
                cairo_fill(cr);
            }
        }
        break;
    case 8: /* about: circled info */
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx, cy, 7.5, 0, 2 * M_PI);
        cairo_stroke(cr);
        cairo_new_sub_path(cr);
        cairo_arc(cr, cx, cy - 3.4, 1.25, 0, 2 * M_PI);
        cairo_fill(cr);
        cairo_new_sub_path(cr);
        cairo_move_to(cr, cx, cy - 0.8);
        cairo_line_to(cr, cx, cy + 4.4);
        cairo_stroke(cr);
        break;
    default:
        break;
    }
    cairo_restore(cr);
}

static void paint_tabs(WdSettings *s, cairo_t *cr) {
    static const char *names[9] = { "位置", "尺寸", "行为", "美化", "组件",
                                    "图标", "启动器", "配置", "关于" };
    /* App tile in the sidebar header. */
    cairo_pattern_t *g = cairo_pattern_create_linear(0, 16, 0, 44);
    cairo_pattern_add_color_stop_rgba(g, 0.0, 0.32, 0.60, 1.0, 1.0);
    cairo_pattern_add_color_stop_rgba(g, 1.0, 0.12, 0.38, 0.86, 1.0);
    rounded_rect(cr, 14, 16, 28, 28, 8);
    cairo_set_source(cr, g);
    cairo_fill_preserve(cr);
    cairo_pattern_destroy(g);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.22);
    cairo_set_line_width(cr, 1);
    cairo_stroke(cr);
    text_set_font(cr, 16.0, 1);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.97);
    {
        double tw = text_width(16.0, "W");
        text_draw(cr, 14 + (28 - tw) / 2.0, 36, "W");
    }
    text_set_font(cr, 15.0, 1);
    cairo_set_source_rgba(cr, 0.95, 0.96, 0.99, 1.0);
    text_draw(cr, 52, 31, "Waydock");
    text_set_font(cr, 11.0, 0);
    cairo_set_source_rgba(cr, 0.62, 0.66, 0.74, 1.0);
    text_draw(cr, 52, 47, "设置");

    for (int i = 0; i < 9; i++) {
        const WdSettingWidget *t = &s->widgets[WD_SK_TAB_POS + i];
        bool active = (s->tab == i);
        bool hover = (s->hover == WD_SK_TAB_POS + i);
        if (active) {
            cairo_pattern_t *tg = cairo_pattern_create_linear(0, t->y,
                                                              0, t->y + t->h);
            cairo_pattern_add_color_stop_rgba(tg, 0.0, 0.24, 0.53, 0.99, 1.0);
            cairo_pattern_add_color_stop_rgba(tg, 1.0, 0.12, 0.39, 0.88, 1.0);
            rounded_rect(cr, t->x, t->y, t->w, t->h, 8);
            cairo_set_source(cr, tg);
            cairo_fill_preserve(cr);
            cairo_pattern_destroy(tg);
            cairo_set_source_rgba(cr, 1, 1, 1, 0.18);
            cairo_set_line_width(cr, 1);
            cairo_stroke(cr);
        } else if (hover) {
            rounded_rect(cr, t->x, t->y, t->w, t->h, 8);
            cairo_set_source_rgba(cr, 1, 1, 1, 0.06);
            cairo_fill(cr);
        }
        if (active)
            cairo_set_source_rgba(cr, 1, 1, 1, 0.96);
        else if (hover)
            cairo_set_source_rgba(cr, 0.84, 0.87, 0.94, 1.0);
        else
            cairo_set_source_rgba(cr, 0.64, 0.68, 0.76, 1.0);
        draw_tab_icon(cr, i, t->x + 18, t->y + t->h / 2.0);
        text_set_font(cr, 13.0, active ? 1 : 0);
        if (active)
            cairo_set_source_rgba(cr, 1, 1, 1, 0.98);
        else if (hover)
            cairo_set_source_rgba(cr, 0.94, 0.95, 0.98, 1.0);
        else
            cairo_set_source_rgba(cr, 0.82, 0.85, 0.91, 1.0);
        text_draw(cr, t->x + 36, t->y + t->h / 2.0 + 5, names[i]);
    }

    char ver[64];
    snprintf(ver, sizeof(ver), "版本 %s", WAYDOCK_VERSION);
    text_set_font(cr, 11.0, 0);
    cairo_set_source_rgba(cr, 0.52, 0.56, 0.63, 1.0);
    text_draw(cr, 16, SETTINGS_H - 20, ver);
    text_set_font(cr, 13.0, 0);
}

static void paint_pos_page(WdSettings *s, cairo_t *cr) {
    static const char *pos_labels[4] = { "底部", "顶部", "左侧", "右侧" };
    draw_card(cr, SETTINGS_CARD_X, 88, SETTINGS_CARD_W, 84);
    draw_section(cr, SETTINGS_CX, 108, "停靠位置");
    for (int i = 0; i < 4; i++) {
        const WdSettingWidget *wd = &s->widgets[WD_SK_POS_BOTTOM + i];
        draw_radio(cr, wd->x, wd->y, wd->w, wd->h, pos_labels[i],
                   s->cfg->position == (WdPosition)i,
                   s->hover == WD_SK_POS_BOTTOM + i);
    }

    static const char *align_labels[3] = { "居中", "起始", "末尾" };
    draw_card(cr, SETTINGS_CARD_X, 182, SETTINGS_CARD_W, 84);
    draw_section(cr, SETTINGS_CX, 202, "对齐方式");
    for (int i = 0; i < 3; i++) {
        const WdSettingWidget *wd = &s->widgets[WD_SK_ALIGN_CENTER + i];
        draw_radio(cr, wd->x, wd->y, wd->w, wd->h, align_labels[i],
                   s->cfg->alignment == (WdAlignment)i,
                   s->hover == WD_SK_ALIGN_CENTER + i);
    }

    draw_card(cr, SETTINGS_CARD_X, 276, SETTINGS_CARD_W, 96);
    draw_section(cr, SETTINGS_CX, 296, "外边距");
    const WdSettingWidget *mg = &s->widgets[WD_SK_SLIDER_MARGIN];
    draw_slider(cr, mg->x, mg->y, mg->w, mg->h,
                slider_get(s->cfg, WD_SK_SLIDER_MARGIN),
                slider_min(WD_SK_SLIDER_MARGIN),
                slider_max(WD_SK_SLIDER_MARGIN), "与屏幕边缘的距离",
                s->drag == WD_SK_SLIDER_MARGIN,
                s->edit_kind == WD_SK_SLIDER_MARGIN,
                s->edit_buf, s->edit_cursor);
}

static void paint_size_page(WdSettings *s, cairo_t *cr) {
    static const int kinds[3] = { WD_SK_SLIDER_THICKNESS, WD_SK_SLIDER_ICON,
                                  WD_SK_SLIDER_PADDING };
    static const char *labels[3] = { "厚度", "图标大小", "内边距" };
    draw_card(cr, SETTINGS_CARD_X, 88, SETTINGS_CARD_W, 208);
    draw_section(cr, SETTINGS_CX, 108, "尺寸与图标");
    for (int i = 0; i < 3; i++) {
        const WdSettingWidget *wd = &s->widgets[kinds[i]];
        draw_slider(cr, wd->x, wd->y, wd->w, wd->h,
                    slider_get(s->cfg, (WdSettingWidgetKind)kinds[i]),
                    slider_min((WdSettingWidgetKind)kinds[i]),
                    slider_max((WdSettingWidgetKind)kinds[i]), labels[i],
                    s->drag == kinds[i], s->edit_kind == kinds[i],
                    s->edit_buf, s->edit_cursor);
    }
}

static void paint_behavior_page(WdSettings *s, cairo_t *cr) {
    static const char *labels[3] = { "显示运行中的应用", "窗口数量角标",
                                     "点击激活窗口" };
    draw_card(cr, SETTINGS_CARD_X, 88, SETTINGS_CARD_W, 206);
    draw_section(cr, SETTINGS_CX, 108, "常规");
    cairo_set_source_rgba(cr, 1, 1, 1, 0.05);
    cairo_rectangle(cr, SETTINGS_CX + 12, 174, SETTINGS_CW - 24, 1);
    cairo_fill(cr);
    cairo_rectangle(cr, SETTINGS_CX + 12, 232, SETTINGS_CW - 24, 1);
    cairo_fill(cr);
    for (int i = 0; i < 3; i++) {
        const WdSettingWidget *wd = &s->widgets[WD_SK_TOGGLE_RUNNING + i];
        bool checked = false;
        switch (WD_SK_TOGGLE_RUNNING + i) {
        case WD_SK_TOGGLE_RUNNING: checked = s->cfg->show_running; break;
        case WD_SK_TOGGLE_COUNT:   checked = s->cfg->show_window_count; break;
        case WD_SK_TOGGLE_CLICK:   checked = s->cfg->click_activate; break;
        default: break;
        }
        draw_check(cr, wd->x, wd->y, wd->w, wd->h, labels[i], checked,
                   s->hover == WD_SK_TOGGLE_RUNNING + i);
    }
}

static void paint_beauty_page(WdSettings *s, cairo_t *cr) {
    static const char *labels[4] = { "纯色", "亚克力", "毛玻璃",
                                     "液态玻璃" };
    draw_card(cr, SETTINGS_CARD_X, 88, SETTINGS_CARD_W, 152);
    draw_section(cr, SETTINGS_CX, 108, "视觉效果");
    for (int i = 0; i < 4; i++) {
        const WdSettingWidget *wd = &s->widgets[WD_SK_EFFECT_NONE + i];
        draw_radio(cr, wd->x, wd->y, wd->w, wd->h, labels[i],
                   s->cfg->effect == (WdEffect)i,
                   s->hover == WD_SK_EFFECT_NONE + i);
    }

    const WdSettingWidget *anim = &s->widgets[WD_SK_TOGGLE_ANIM];
    draw_check(cr, anim->x, anim->y, anim->w, anim->h,
               "图标动画（悬停放大 / 启动跳动）", s->cfg->animations,
               s->hover == WD_SK_TOGGLE_ANIM);

    draw_card(cr, SETTINGS_CARD_X, 250, SETTINGS_CARD_W, 166);
    draw_section(cr, SETTINGS_CX, 270, "图标包");
    const WdSettingWidget *pack = &s->widgets[WD_SK_BTN_ICON_PACK];
    draw_button(cr, pack->x, pack->y, pack->w, pack->h, "选择图标包目录…",
                s->hover == WD_SK_BTN_ICON_PACK, true);
    const WdSettingWidget *clr = &s->widgets[WD_SK_BTN_ICON_PACK_CLEAR];
    draw_button(cr, clr->x, clr->y, clr->w, clr->h, "恢复默认",
                s->hover == WD_SK_BTN_ICON_PACK_CLEAR, false);

    int ty = pack->y + pack->h + 28;
    text_set_font(cr, 12.0, 0);
    cairo_set_source_rgba(cr, 0.62, 0.66, 0.74, 1.0);
    text_draw(cr, SETTINGS_CX, ty, "当前图标包");
    cairo_set_source_rgba(cr, 0.88, 0.90, 0.96, 1.0);
    if (s->cfg->icon_pack && *s->cfg->icon_pack) {
        draw_path_tail(cr, SETTINGS_CX, ty + 20, SETTINGS_CW, 12.0,
                       s->cfg->icon_pack);
    } else {
        text_draw(cr, SETTINGS_CX, ty + 20, "系统默认图标主题");
    }
    text_set_font(cr, 12.0, 0);
    cairo_set_source_rgba(cr, 0.55, 0.58, 0.66, 1.0);
    draw_text_clip(cr, SETTINGS_CX, ty + 48, SETTINGS_CW, 12.0,
                   "图标包目录中的 SVG / PNG 图标将优先于系统主题");
}

static void paint_widgets_page(WdSettings *s, cairo_t *cr) {
    draw_card(cr, SETTINGS_CARD_X, 88, SETTINGS_CARD_W, 104);
    draw_section(cr, SETTINGS_CX, 108, "添加小组件");
    const int btns[9] = { WD_SK_BTN_W_CLOCK, WD_SK_BTN_W_DATE,
                          WD_SK_BTN_W_CPU,   WD_SK_BTN_W_MEM,
                          WD_SK_BTN_W_DISK,  WD_SK_BTN_W_NET,
                          WD_SK_BTN_W_UPTIME, WD_SK_BTN_W_BAT,
                          WD_SK_BTN_W_TRASH };
    const char *labels[9] = { "时钟", "日期", "CPU", "内存", "磁盘",
                              "网络", "运行时间", "电池", "回收站" };
    for (int i = 0; i < 9; i++) {
        const WdSettingWidget *wd = &s->widgets[btns[i]];
        draw_button(cr, wd->x, wd->y, wd->w, wd->h, labels[i],
                    s->hover == btns[i], true);
    }

    const WdSettingWidget *prev = &s->widgets[WD_SK_BTN_W_PREV];
    const WdSettingWidget *next = &s->widgets[WD_SK_BTN_W_NEXT];
    const WdSettingWidget *row0 = &s->widgets[WD_SK_W_ROW_BASE];
    draw_card(cr, SETTINGS_CARD_X, 202, SETTINGS_CARD_W, 184);
    draw_section(cr, SETTINGS_CX, 222, "已添加的小组件");
    int total = layout_count_prefix(s->cfg, "widget|");
    if (total > WD_SETTINGS_WIDGET_ROWS) {
        draw_button(cr, prev->x, prev->y, prev->w, prev->h, "上页",
                    s->hover == WD_SK_BTN_W_PREV, false);
        draw_button(cr, next->x, next->y, next->w, next->h, "下页",
                    s->hover == WD_SK_BTN_W_NEXT, false);
    }
    if (total <= 0) {
        text_set_font(cr, 12.0, 0);
        cairo_set_source_rgba(cr, 0.6, 0.62, 0.68, 1.0);
        text_draw(cr, row0->x, row0->y + 18,
                  "还没有小组件：点击上方按钮添加");
    }
    int start = s->widget_page * WD_SETTINGS_WIDGET_ROWS;
    for (int r = 0; r < WD_SETTINGS_WIDGET_ROWS; r++) {
        int li = layout_nth_prefix(s->cfg, "widget|", start + r);
        if (li < 0) break;
        const WdSettingWidget *row = &s->widgets[WD_SK_W_ROW_BASE + r];
        if (s->hover == WD_SK_W_ROW_BASE + r) {
            rounded_rect(cr, row->x, row->y, row->w, row->h, 6);
            cairo_set_source_rgba(cr, 1, 1, 1, 0.045);
            cairo_fill(cr);
        }
        char line[160];
        snprintf(line, sizeof(line), "小组件  ·  %s",
                 widget_label_from_entry(s->cfg->layout[li]));
        text_set_font(cr, 13.0, 0);
        cairo_set_source_rgba(cr, 0.9, 0.92, 0.96, 1.0);
        draw_text_clip(cr, row->x + 8, row->y + 20, row->w - 16, 13.0, line);
        const WdSettingWidget *del = &s->widgets[WD_SK_W_DEL_BASE + r];
        draw_button(cr, del->x, del->y, del->w, del->h, "删除",
                    s->hover == WD_SK_W_DEL_BASE + r, false);
    }

    const WdSettingWidget *dadd = &s->widgets[WD_SK_BTN_DIV_ADD];
    const WdSettingWidget *drem = &s->widgets[WD_SK_BTN_DIV_REM];
    draw_card(cr, SETTINGS_CARD_X, 396, SETTINGS_CARD_W, 100);
    draw_section(cr, SETTINGS_CX, 414, "分区（分隔线）");
    draw_button(cr, dadd->x, dadd->y, dadd->w, dadd->h, "添加分区",
                s->hover == WD_SK_BTN_DIV_ADD, true);
    draw_button(cr, drem->x, drem->y, drem->w, drem->h, "删除末尾分区",
                s->hover == WD_SK_BTN_DIV_REM, false);
    text_set_font(cr, 12.0, 0);
    cairo_set_source_rgba(cr, 0.55, 0.58, 0.66, 1.0);
    draw_text_clip(cr, SETTINGS_CX, 470, SETTINGS_CW, 12.0,
                   "可直接在 dock 上编辑分区：拖动分隔线，或右键图标/空白处");
    draw_status_line(cr, SETTINGS_CX, 490, SETTINGS_CW, s->status,
                     s->status_ok);
}

static void paint_icons_page(WdSettings *s, cairo_t *cr) {
    draw_card(cr, SETTINGS_CARD_X, 88, SETTINGS_CARD_W, 150);
    draw_section(cr, SETTINGS_CX, 108, "自定义图标");
    static const char *flabels[2] = { "应用", "图标" };
    const int fkinds[2] = { WD_SK_I_APP, WD_SK_I_ICON };
    for (int i = 0; i < 2; i++) {
        const WdSettingWidget *wd = &s->widgets[fkinds[i]];
        text_set_font(cr, 13.0, 0);
        cairo_set_source_rgba(cr, 0.72, 0.76, 0.84, 1.0);
        text_draw(cr, SETTINGS_CX + 4, wd->y + 19, flabels[i]);
        bool editing = (s->icon_edit_field == i + 1);
        const char *val = i == 0 ? s->i_app : s->i_icon;
        draw_text_field(cr, wd->x, wd->y, wd->w, wd->h, val, editing,
                        s->i_cursor);
    }

    const WdSettingWidget *browse = &s->widgets[WD_SK_BTN_I_BROWSE];
    draw_button(cr, browse->x, browse->y, browse->w, browse->h, "浏览…",
                s->hover == WD_SK_BTN_I_BROWSE, false);
    const WdSettingWidget *abtn = &s->widgets[WD_SK_BTN_I_APPLY];
    draw_button(cr, abtn->x, abtn->y, abtn->w, abtn->h, "添加/更新图标",
                s->hover == WD_SK_BTN_I_APPLY, true);
    text_set_font(cr, 12.0, 0);
    cairo_set_source_rgba(cr, 0.55, 0.58, 0.66, 1.0);
    draw_text_clip(cr, abtn->x + abtn->w + 12, abtn->y + 21,
                   SETTINGS_CW - abtn->w - 20, 12.0,
                   "支持图片路径或图标包内的图标名");

    const WdSettingWidget *prev = &s->widgets[WD_SK_BTN_I_PREV];
    const WdSettingWidget *next = &s->widgets[WD_SK_BTN_I_NEXT];
    draw_card(cr, SETTINGS_CARD_X, 248, SETTINGS_CARD_W, 240);
    draw_section(cr, SETTINGS_CX, 268, "自定义图标列表");
    int total = s->cfg->icon_override_count;
    if (total > WD_SETTINGS_ICON_ROWS) {
        draw_button(cr, prev->x, prev->y, prev->w, prev->h, "上页",
                    s->hover == WD_SK_BTN_I_PREV, false);
        draw_button(cr, next->x, next->y, next->w, next->h, "下页",
                    s->hover == WD_SK_BTN_I_NEXT, false);
    }
    int start = s->icon_page * WD_SETTINGS_ICON_ROWS;
    const WdSettingWidget *row0 = &s->widgets[WD_SK_I_ROW_BASE];
    if (total <= 0) {
        text_set_font(cr, 12.0, 0);
        cairo_set_source_rgba(cr, 0.6, 0.62, 0.68, 1.0);
        text_draw(cr, SETTINGS_CX, row0->y + 18,
                  "还没有自定义图标：填写应用 ID 与图标后点击添加");
    }
    for (int r = 0; r < WD_SETTINGS_ICON_ROWS; r++) {
        int idx = start + r;
        if (idx >= total) break;
        const WdSettingWidget *row = &s->widgets[WD_SK_I_ROW_BASE + r];
        if (s->hover == WD_SK_I_ROW_BASE + r) {
            rounded_rect(cr, row->x, row->y, row->w, row->h, 6);
            cairo_set_source_rgba(cr, 1, 1, 1, 0.045);
            cairo_fill(cr);
        }
        char appid[160], icon[300], line[520];
        split_override(s->cfg->icon_overrides[idx], appid, sizeof(appid),
                       icon, sizeof(icon));
        snprintf(line, sizeof(line), "%s  →  %s", appid, icon);
        text_set_font(cr, 13.0, 0);
        cairo_set_source_rgba(cr, 0.9, 0.92, 0.96, 1.0);
        draw_text_clip(cr, row->x + 8, row->y + 19, row->w - 16, 13.0, line);
        const WdSettingWidget *del = &s->widgets[WD_SK_I_DEL_BASE + r];
        draw_button(cr, del->x, del->y, del->w, del->h, "删除",
                    s->hover == WD_SK_I_DEL_BASE + r, false);
    }
    draw_status_line(cr, SETTINGS_CX, 470, SETTINGS_CW, s->status,
                     s->status_ok);
}

static void paint_launcher_page(WdSettings *s, cairo_t *cr) {
    draw_card(cr, SETTINGS_CARD_X, 88, SETTINGS_CARD_W, 206);
    draw_section(cr, SETTINGS_CX, 108, "程序坞启动项");

    static const char *flabels[3] = { "名称", "图标", "命令" };
    const int kinds[3] = { WD_SK_L_NAME, WD_SK_L_ICON, WD_SK_L_CMD };
    for (int i = 0; i < 3; i++) {
        const WdSettingWidget *wd = &s->widgets[kinds[i]];
        text_set_font(cr, 13.0, 0);
        cairo_set_source_rgba(cr, 0.72, 0.76, 0.84, 1.0);
        text_draw(cr, SETTINGS_CX + 4, wd->y + 19, flabels[i]);
        bool editing = (s->launcher_edit_field == i + 1);
        const char *val =
            i == 0 ? s->l_name : (i == 1 ? s->l_icon : s->l_cmd);
        draw_text_field(cr, wd->x, wd->y, wd->w, wd->h, val, editing,
                        s->l_cursor);
    }

    const WdSettingWidget *det = &s->widgets[WD_SK_BTN_L_DETECT];
    const WdSettingWidget *add = &s->widgets[WD_SK_BTN_L_ADD];
    draw_button(cr, det->x, det->y, det->w, det->h, "自动检测",
                s->hover == WD_SK_BTN_L_DETECT, false);
    draw_button(cr, add->x, add->y, add->w, add->h, "添加启动项",
                s->hover == WD_SK_BTN_L_ADD, true);

    draw_status_line(cr, SETTINGS_CX, det->y + det->h + 20, SETTINGS_CW,
                     s->status, s->status_ok);

    const WdSettingWidget *prev = &s->widgets[WD_SK_BTN_L_PREV];
    const WdSettingWidget *next = &s->widgets[WD_SK_BTN_L_NEXT];
    draw_card(cr, SETTINGS_CARD_X, 304, SETTINGS_CARD_W, 184);
    draw_section(cr, SETTINGS_CX, 324, "已有启动项");
    int total = layout_count_prefix(s->cfg, "launcher|");
    if (total > WD_SETTINGS_LAUNCHER_ROWS) {
        draw_button(cr, prev->x, prev->y, prev->w, prev->h, "上页",
                    s->hover == WD_SK_BTN_L_PREV, false);
        draw_button(cr, next->x, next->y, next->w, next->h, "下页",
                    s->hover == WD_SK_BTN_L_NEXT, false);
    }

    int start = s->launcher_page * WD_SETTINGS_LAUNCHER_ROWS;
    const WdSettingWidget *first_row = &s->widgets[WD_SK_L_ROW_BASE];
    if (total <= 0) {
        text_set_font(cr, 12.0, 0);
        cairo_set_source_rgba(cr, 0.6, 0.62, 0.68, 1.0);
        text_draw(cr, SETTINGS_CX, first_row->y + 18,
                  "还没有启动项：填写命令后点击“添加启动项”");
        return;
    }
    for (int r = 0; r < WD_SETTINGS_LAUNCHER_ROWS; r++) {
        int li = layout_nth_prefix(s->cfg, "launcher|", start + r);
        if (li < 0) break;
        const WdSettingWidget *row = &s->widgets[WD_SK_L_ROW_BASE + r];
        if (s->hover == WD_SK_L_ROW_BASE + r) {
            rounded_rect(cr, row->x, row->y, row->w, row->h, 6);
            cairo_set_source_rgba(cr, 1, 1, 1, 0.045);
            cairo_fill(cr);
        }
        char name[160], cmd[300];
        const char *raw = s->cfg->layout[li] + 9;
        split_launcher_display(raw, name, sizeof(name),
                               cmd, sizeof(cmd));
        char line[520];
        snprintf(line, sizeof(line), "%s  —  %s",
                 name[0] ? name : "(自动检测)", cmd);
        text_set_font(cr, 13.0, 0);
        cairo_set_source_rgba(cr, 0.9, 0.92, 0.96, 1.0);
        draw_text_clip(cr, row->x + 8, row->y + 20, row->w - 16, 13.0, line);
        const WdSettingWidget *del = &s->widgets[WD_SK_L_DEL_BASE + r];
        draw_button(cr, del->x, del->y, del->w, del->h, "删除",
                    s->hover == WD_SK_L_DEL_BASE + r, false);
    }
}

static void paint_config_page(WdSettings *s, cairo_t *cr) {
    draw_card(cr, SETTINGS_CARD_X, 88, SETTINGS_CARD_W, 170);
    draw_section(cr, SETTINGS_CX, 108, "配置操作");

    static const int kinds[3] = { WD_SK_BTN_OPEN_CONFIG, WD_SK_BTN_IMPORT,
                                  WD_SK_BTN_EXPORT };
    static const char *labels[3] = { "打开配置文件位置", "导入配置",
                                     "导出配置" };
    for (int i = 0; i < 3; i++) {
        const WdSettingWidget *wd = &s->widgets[kinds[i]];
        draw_button(cr, wd->x, wd->y, wd->w, wd->h, labels[i],
                    s->hover == kinds[i], i != 0);
    }

    draw_card(cr, SETTINGS_CARD_X, 268, SETTINGS_CARD_W, 110);
    draw_section(cr, SETTINGS_CX, 288, "当前配置文件");
    int py = 310;
    text_set_font(cr, 12.0, 0);
    cairo_set_source_rgba(cr, 0.86, 0.88, 0.95, 1.0);
    const char *cp = s->config_path[0] ? s->config_path
                                       : config_default_write_path();
    draw_path_tail(cr, SETTINGS_CX, py, SETTINGS_CW, 12.0, cp);

    draw_status_line(cr, SETTINGS_CX, py + 28, SETTINGS_CW, s->status,
                     s->status_ok);
}

static void paint_about_page(WdSettings *s, cairo_t *cr) {
    /* App identity card. */
    draw_card(cr, SETTINGS_CARD_X, 88, SETTINGS_CARD_W, 116);
    double tile = 56;
    double tx = SETTINGS_CX, ty = 104;
    rounded_rect(cr, tx, ty, tile, tile, 14);
    cairo_pattern_t *tg =
        cairo_pattern_create_linear(0, ty, 0, ty + tile);
    cairo_pattern_add_color_stop_rgba(tg, 0.0, 0.32, 0.60, 1.0, 1.0);
    cairo_pattern_add_color_stop_rgba(tg, 1.0, 0.12, 0.38, 0.86, 1.0);
    cairo_set_source(cr, tg);
    cairo_fill_preserve(cr);
    cairo_pattern_destroy(tg);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.22);
    cairo_set_line_width(cr, 1);
    cairo_stroke(cr);
    text_set_font(cr, 28.0, 1);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.97);
    {
        double ww = text_width(28.0, "W");
        text_draw(cr, tx + (tile - ww) / 2.0, ty + tile / 2.0 + 10, "W");
    }

    double text_x = SETTINGS_CX + 76;
    text_set_font(cr, 23.0, 1);
    cairo_set_source_rgba(cr, 0.96, 0.97, 0.99, 1.0);
    text_draw(cr, text_x, 124, "Waydock");
    text_set_font(cr, 12.0, 0);
    cairo_set_source_rgba(cr, 0.62, 0.66, 0.74, 1.0);
    text_draw(cr, text_x, 147, "轻量、可自定义的原生 Wayland Dock");

    char ver[64];
    snprintf(ver, sizeof(ver), "版本 %s", WAYDOCK_VERSION);
    text_set_font(cr, 11.5, 0);
    double vw = text_width(11.5, ver);
    rounded_rect(cr, text_x, 158, vw + 20, 22, 11);
    cairo_set_source_rgba(cr, 0.24, 0.53, 0.99, 0.18);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 0.40, 0.62, 1.0, 0.35);
    cairo_set_line_width(cr, 1);
    cairo_stroke(cr);
    cairo_set_source_rgba(cr, 0.58, 0.75, 1.0, 1.0);
    text_draw(cr, text_x + 10, 173, ver);

    /* Project information card. */
    draw_card(cr, SETTINGS_CARD_X, 214, SETTINGS_CARD_W, 196);
    draw_section(cr, SETTINGS_CX, 234, "项目信息");
    static const char *labels[3] = { "作者", "许可证", "GitHub" };
    static const char *values[3] = { "ETC-yekong", "MIT",
                                     WAYDOCK_GITHUB_URL };
    for (int i = 0; i < 3; i++) {
        double y = 260 + i * 34;
        text_set_font(cr, 13.0, 0);
        cairo_set_source_rgba(cr, 0.60, 0.64, 0.72, 1.0);
        text_draw(cr, SETTINGS_CX, y, labels[i]);
        if (i == 2)
            cairo_set_source_rgba(cr, 0.58, 0.75, 1.0, 1.0);
        else
            cairo_set_source_rgba(cr, 0.93, 0.94, 0.97, 1.0);
        draw_text_clip(cr, SETTINGS_CX + 96, y, SETTINGS_CW - 96, 13.0,
                       values[i]);
        if (i < 2) {
            cairo_set_source_rgba(cr, 1, 1, 1, 0.05);
            cairo_rectangle(cr, SETTINGS_CX + 8, y + 13, SETTINGS_CW - 16, 1);
            cairo_fill(cr);
        }
    }

    const WdSettingWidget *gh = &s->widgets[WD_SK_BTN_ABOUT_GITHUB];
    draw_button(cr, gh->x, gh->y, gh->w, gh->h, "打开 GitHub 仓库",
                s->hover == WD_SK_BTN_ABOUT_GITHUB, true);
    text_set_font(cr, 12.0, 0);
    cairo_set_source_rgba(cr, 0.55, 0.58, 0.66, 1.0);
    draw_text_clip(cr, gh->x + gh->w + 14, gh->y + 21,
                   SETTINGS_CARD_X + SETTINGS_CARD_W - gh->x - gh->w - 28,
                   12.0, "在默认浏览器中打开");
}

static void paint_main(WdSettings *s, cairo_t *cr) {
    static const char *titles[9] = { "位置", "尺寸", "行为", "美化", "组件",
                                     "图标", "启动器", "配置", "关于" };
    static const char *descs[9] = {
        "选择 Dock 停靠的屏幕边缘、对齐方式与边距",
        "调整 Dock 的厚度、图标大小和内边距",
        "控制哪些应用显示，以及点击图标时的行为",
        "选择背景效果、动画与图标包",
        "添加内置小组件，并管理 Dock 上的分区",
        "为指定应用替换自定义图标",
        "添加自定义的程序坞启动项",
        "导入、导出或打开配置文件所在目录",
        "软件信息、作者与项目链接",
    };
    paint_tabs(s, cr);

    /* Page header. */
    text_set_font(cr, 21.0, 1);
    cairo_set_source_rgba(cr, 0.96, 0.97, 0.99, 1.0);
    text_draw(cr, SETTINGS_CX, 44, titles[s->tab]);
    text_set_font(cr, 12.0, 0);
    cairo_set_source_rgba(cr, 0.60, 0.64, 0.72, 1.0);
    draw_text_clip(cr, SETTINGS_CX, 66, SETTINGS_CW, 12.0, descs[s->tab]);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.06);
    cairo_rectangle(cr, SETTINGS_CX, 78.5, SETTINGS_CW, 1);
    cairo_fill(cr);

    const WdSettingWidget *apply = &s->widgets[WD_SK_BTN_APPLY];
    const WdSettingWidget *close = &s->widgets[WD_SK_BTN_CLOSE];
    draw_button(cr, apply->x, apply->y, apply->w, apply->h, "应用",
                s->hover == WD_SK_BTN_APPLY, true);
    draw_button(cr, close->x, close->y, close->w, close->h, "关闭",
                s->hover == WD_SK_BTN_CLOSE, false);

    /* Global confirmation shown after pressing "Apply" (any tab). */
    const char *fmsg = NULL;
    bool fgreen = false;
    if (s->apply_msg[0]) {
        fmsg = s->apply_msg;
        fgreen = true;
    } else if (s->dirty) {
        /* Edits are being previewed live on the dock but not saved yet. */
        fmsg = "预览中（未应用）";
    }
    if (fmsg) {
        if (fgreen)
            cairo_set_source_rgba(cr, 0.45, 0.80, 0.62, 1.0);
        else
            cairo_set_source_rgba(cr, 0.96, 0.76, 0.42, 1.0);
        cairo_new_sub_path(cr);
        cairo_arc(cr, SETTINGS_CX + 4, SETTINGS_FOOTER_Y + 17, 3.2, 0, 2 * M_PI);
        cairo_fill(cr);
        text_set_font(cr, 13.0, 0);
        draw_text_clip(cr, SETTINGS_CX + 14, SETTINGS_FOOTER_Y + 22,
                       apply->x - SETTINGS_CX - 24, 13.0, fmsg);
    }

    switch (s->tab) {
    case TAB_POS:      paint_pos_page(s, cr); break;
    case TAB_SIZE:     paint_size_page(s, cr); break;
    case TAB_BEHAVIOR: paint_behavior_page(s, cr); break;
    case TAB_BEAUTY:   paint_beauty_page(s, cr); break;
    case TAB_WIDGETS:  paint_widgets_page(s, cr); break;
    case TAB_ICONS:    paint_icons_page(s, cr); break;
    case TAB_LAUNCHER: paint_launcher_page(s, cr); break;
    case TAB_CONFIG:   paint_config_page(s, cr); break;
    case TAB_ABOUT:    paint_about_page(s, cr); break;
    default: break;
    }
}

static void paint_browser(WdSettings *s, cairo_t *cr) {
    bool imp = (s->browse_mode == WD_BROWSE_IMPORT);
    bool exp = (s->browse_mode == WD_BROWSE_EXPORT);
    bool iconfile = (s->browse_mode == WD_BROWSE_ICON_FILE);
    text_set_font(cr, 21.0, 1);
    cairo_set_source_rgba(cr, 0.96, 0.97, 0.99, 1.0);
    text_draw(cr, 28, 44, imp ? "导入配置"
                              : (exp ? "导出配置"
                                     : (iconfile ? "选择图标文件"
                                                 : "选择图标包")));
    text_set_font(cr, 12.0, 0);
    cairo_set_source_rgba(cr, 0.60, 0.64, 0.72, 1.0);
    text_draw(cr, 28, 66, imp ? "选择要导入的配置文件"
                              : (exp ? "选择目录并输入文件名"
                                     : (iconfile
                                            ? "选择 PNG / SVG / XPM 图标文件"
                                            : "选择包含 SVG / PNG 图标文件的目录")));
    cairo_set_source_rgba(cr, 1, 1, 1, 0.06);
    cairo_rectangle(cr, 28, 78.5, SETTINGS_W - 56, 1);
    cairo_fill(cr);

    /* Path box. */
    const WdSettingWidget *up = &s->widgets[WD_SK_BTN_BROWSE_UP];
    int path_w = up->x - 8 - 28;
    rounded_rect(cr, 28.5, 88.5, path_w - 1, 33, 8);
    cairo_set_source_rgba(cr, 0, 0, 0, 0.25);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.10);
    cairo_set_line_width(cr, 1);
    cairo_stroke(cr);
    text_set_font(cr, 13.0, 0);
    cairo_set_source_rgba(cr, 0.92, 0.93, 0.97, 1.0);
    draw_path_tail(cr, 38, 110, path_w - 20, 13.0, s->browse_dir);

    draw_button(cr, up->x, up->y, up->w, up->h, "上一级",
                s->hover == WD_SK_BTN_BROWSE_UP, false);

    /* Entries. */
    draw_card(cr, 18, 130, SETTINGS_W - 36, 306);
    for (int r = 0; r < WD_SETTINGS_BROWSE_ROWS; r++) {
        const WdSettingWidget *row = &s->widgets[WD_SK_BROWSE_ROW_BASE + r];
        int idx = s->browse_scroll + r;
        if (idx >= s->browse_count) break;
        bool sel = (idx == s->browse_selected);
        bool hov = (s->hover == WD_SK_BROWSE_ROW_BASE + r);
        if (sel) {
            rounded_rect(cr, row->x, row->y, row->w, row->h, 6);
            cairo_set_source_rgba(cr, 0.24, 0.53, 0.99, 0.25);
            cairo_fill(cr);
        } else if (hov) {
            rounded_rect(cr, row->x, row->y, row->w, row->h, 6);
            cairo_set_source_rgba(cr, 1, 1, 1, 0.045);
            cairo_fill(cr);
        }
        const WdSettingsBrowseEntry *e = &s->browse_entries[idx];
        text_set_font(cr, 13.0, e->is_dir ? 1 : 0);
        if (e->is_dir)
            cairo_set_source_rgba(cr, 0.72, 0.82, 1.0, 1.0);
        else
            cairo_set_source_rgba(cr, 0.92, 0.93, 0.97, 1.0);
        char label[WD_SETTINGS_NAME_MAX + 4];
        snprintf(label, sizeof(label), "%s%s", e->name, e->is_dir ? "/" : "");
        draw_text_clip(cr, row->x + 10, row->y + 20, row->w - 20, 13.0, label);
    }
    if (s->browse_count == 0) {
        text_set_font(cr, 13.0, 0);
        cairo_set_source_rgba(cr, 0.6, 0.62, 0.68, 1.0);
        text_draw(cr, 38, 162, "（此目录没有可选择的项目）");
    }

    const WdSettingWidget *prev = &s->widgets[WD_SK_BTN_BROWSE_PREV];
    const WdSettingWidget *next = &s->widgets[WD_SK_BTN_BROWSE_NEXT];
    draw_button(cr, prev->x, prev->y, prev->w, prev->h, "上页",
                s->hover == WD_SK_BTN_BROWSE_PREV, false);
    draw_button(cr, next->x, next->y, next->w, next->h, "下页",
                s->hover == WD_SK_BTN_BROWSE_NEXT, false);

    int fy = 440;
    if (exp) {
        text_set_font(cr, 13.0, 0);
        cairo_set_source_rgba(cr, 0.72, 0.76, 0.84, 1.0);
        text_draw(cr, 28, fy + 20, "文件名");
        const WdSettingWidget *nb = &s->widgets[WD_SK_BROWSE_NAME];
        draw_text_field(cr, nb->x, nb->y, nb->w, nb->h, s->export_name,
                        s->export_editing, s->export_cursor);
    } else if (imp || iconfile) {
        text_set_font(cr, 12.0, 0);
        if (s->browse_selected >= 0 && s->browse_selected < s->browse_count) {
            cairo_set_source_rgba(cr, 0.86, 0.88, 0.95, 1.0);
            char label[WD_SETTINGS_NAME_MAX + 32];
            snprintf(label, sizeof(label), "已选择：%s",
                     s->browse_entries[s->browse_selected].name);
            draw_text_clip(cr, 28, fy + 20, 440, 12.0, label);
        } else {
            cairo_set_source_rgba(cr, 0.62, 0.66, 0.74, 1.0);
            text_draw(cr, 28, fy + 20, "未选择文件");
        }
    } else {
        text_set_font(cr, 12.0, 0);
        cairo_set_source_rgba(cr, 0.62, 0.66, 0.74, 1.0);
        text_draw(cr, 28, fy + 20, "将把当前所在目录设为自定义图标包");
    }

    const WdSettingWidget *ok = &s->widgets[WD_SK_BTN_BROWSE_OK];
    const WdSettingWidget *cancel = &s->widgets[WD_SK_BTN_BROWSE_CANCEL];
    draw_button(cr, ok->x, ok->y, ok->w, ok->h,
                imp ? "导入"
                    : (exp ? "保存" : (iconfile ? "选择" : "选择此目录")),
                s->hover == WD_SK_BTN_BROWSE_OK, true);
    draw_button(cr, cancel->x, cancel->y, cancel->w, cancel->h, "取消",
                s->hover == WD_SK_BTN_BROWSE_CANCEL, false);

    draw_status_line(cr, 28, ok->y + 22, ok->x - 28 - 12, s->status,
                     s->status_ok);
}

static void settings_paint(WdSettings *s, cairo_t *cr, int w, int h) {
    /* transparent background */
    cairo_save(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_restore(cr);

    settings_layout(s);

    /* Rounded translucent panel with a subtle mesh gradient. */
    cairo_save(cr);
    rounded_rect(cr, 0, 0, w, h, 14);
    cairo_clip(cr);
    cairo_pattern_t *g = cairo_pattern_create_linear(0, 0, w, h);
    cairo_pattern_add_color_stop_rgba(g, 0.0, 0.13, 0.135, 0.17, 0.985);
    cairo_pattern_add_color_stop_rgba(g, 0.55, 0.085, 0.09, 0.115, 0.985);
    cairo_pattern_add_color_stop_rgba(g, 1.0, 0.055, 0.06, 0.08, 0.985);
    cairo_set_source(cr, g);
    cairo_paint(cr);
    cairo_pattern_destroy(g);

    cairo_pattern_t *glow =
        cairo_pattern_create_radial(w * 0.82, -60, 0, w * 0.82, -60, w * 0.60);
    cairo_pattern_add_color_stop_rgba(glow, 0.0, 0.22, 0.45, 1.0, 0.16);
    cairo_pattern_add_color_stop_rgba(glow, 1.0, 0.22, 0.45, 1.0, 0.0);
    cairo_set_source(cr, glow);
    cairo_paint(cr);
    cairo_pattern_destroy(glow);
    glow = cairo_pattern_create_radial(w * 0.25, h * 1.08, 0, w * 0.25,
                                       h * 1.08, w * 0.55);
    cairo_pattern_add_color_stop_rgba(glow, 0.0, 0.55, 0.28, 0.85, 0.08);
    cairo_pattern_add_color_stop_rgba(glow, 1.0, 0.55, 0.28, 0.85, 0.0);
    cairo_set_source(cr, glow);
    cairo_paint(cr);
    cairo_pattern_destroy(glow);

    /* Sidebar: slightly lighter, translucent column (main view only). */
    if (s->browse_mode == WD_BROWSE_NONE) {
        g = cairo_pattern_create_linear(0, 0, 0, h);
        cairo_pattern_add_color_stop_rgba(g, 0.0, 0.15, 0.16, 0.20, 0.60);
        cairo_pattern_add_color_stop_rgba(g, 1.0, 0.08, 0.09, 0.115, 0.60);
        cairo_set_source(cr, g);
        cairo_rectangle(cr, 0, 0, SETTINGS_SIDEBAR_W, h);
        cairo_fill(cr);
        cairo_pattern_destroy(g);
        cairo_set_source_rgba(cr, 1, 1, 1, 0.06);
        cairo_rectangle(cr, SETTINGS_SIDEBAR_W, 0, 1, h);
        cairo_fill(cr);
    }
    cairo_restore(cr);

    /* Window outline. */
    rounded_rect(cr, 0.5, 0.5, w - 1.0, h - 1.0, 14);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.10);
    cairo_set_line_width(cr, 1);
    cairo_stroke(cr);

    if (s->browse_mode != WD_BROWSE_NONE)
        paint_browser(s, cr);
    else
        paint_main(s, cr);
}

/* wl_buffer.release: the compositor has finished reading that buffer slot.
 * If a redraw was requested while both slots were busy, perform it now. */
static void settings_buffer_release(void *data, struct wl_buffer *buffer) {
    WdSettings *s = data;
    for (int b = 0; b < 2; b++)
        if (s->buffers[b] == buffer) s->buf_busy[b] = false;
    if (s->redraw_pending && s->visible) {
        s->redraw_pending = false;
        settings_render(s);
    }
}

static const struct wl_buffer_listener settings_buffer_listener = {
    .release = settings_buffer_release,
};

void settings_render(WdSettings *s) {
    if (!s->visible || !s->configured) return;
    int scale = settings_scale(s);
    int w = s->width > 0 ? s->width : SETTINGS_W;
    int h = s->height > 0 ? s->height : SETTINGS_H;
    int pw = w * scale, ph = h * scale;
    int stride = pw * 4;
    size_t size = (size_t)stride * ph;

    if (!s->buffers[0] || !s->buffers[1] || s->shm_size != size ||
        s->buf_pw != pw || s->buf_ph != ph) {
        /* The old buffers may still be in use by the compositor. Wait for
         * their release before replacing them. */
        if (s->buf_busy[0] || s->buf_busy[1]) {
            s->redraw_pending = true;
            return;
        }
        for (int b = 0; b < 2; b++) {
            if (s->buffers[b]) {
                wl_buffer_destroy(s->buffers[b]);
                s->buffers[b] = NULL;
            }
            if (s->shm_data[b]) {
                munmap(s->shm_data[b], s->shm_size);
                s->shm_data[b] = NULL;
            }
            s->buf_busy[b] = false;
        }
        s->shm_size = size;
        s->buf_pw = pw;
        s->buf_ph = ph;
        s->buf_index = 0;
        for (int b = 0; b < 2; b++) {
            int fd = settings_shm_file(size);
            if (fd < 0) return;
            void *data =
                mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
            if (data == MAP_FAILED) { close(fd); return; }
            struct wl_shm_pool *pool =
                wl_shm_create_pool(s->wl->shm, fd, size);
            s->buffers[b] = wl_shm_pool_create_buffer(
                pool, 0, pw, ph, stride, WL_SHM_FORMAT_ARGB8888);
            wl_shm_pool_destroy(pool);
            close(fd);
            s->shm_data[b] = data;
            if (s->buffers[b])
                wl_buffer_add_listener(s->buffers[b],
                                       &settings_buffer_listener, s);
        }
    }

    /* Pick a slot the compositor has released. If both are still busy, defer
     * the frame instead of overwriting a buffer that may be scanned out. */
    int bi = -1;
    for (int k = 0; k < 2; k++) {
        int cand = (s->buf_index + k) & 1;
        if (!s->buf_busy[cand]) {
            bi = cand;
            break;
        }
    }
    if (bi < 0) {
        s->redraw_pending = true;
        return;
    }
    s->buf_index = bi ^ 1;
    s->buf_busy[bi] = true;

    cairo_surface_t *surf = cairo_image_surface_create_for_data(
        s->shm_data[bi], CAIRO_FORMAT_ARGB32, pw, ph, stride);
    cairo_t *cr = cairo_create(surf);
    cairo_scale(cr, scale, scale);
    settings_paint(s, cr, w, h);
    cairo_destroy(cr);
    cairo_surface_destroy(surf);

    wl_surface_set_buffer_scale(s->surface, scale);
    wl_surface_attach(s->surface, s->buffers[bi], 0, 0);
    wl_surface_damage(s->surface, 0, 0, w, h);
    wl_surface_commit(s->surface);
    s->redraw_pending = false;
}

/* ---------------- open/close ---------------- */

/* Output logical size used for placement/clamping. */
static void settings_output_size(const WdSettings *s, int *ow, int *oh) {
    int w = s->output ? s->output->logical_width : s->wl->output_width_logical;
    int h = s->output ? s->output->logical_height
                      : s->wl->output_height_logical;
    if (w <= 0) w = 1700;
    if (h <= 0) h = 1000;
    *ow = w;
    *oh = h;
}

/* Move the dialog to (left, top) on the output, clamped so it stays fully
 * visible. The layer surface is anchored top|left, so the position is applied
 * as its top/left margins (takes effect on the next wl_surface commit). */
static void settings_set_pos(WdSettings *s, int left, int top) {
    int ow, oh;
    settings_output_size(s, &ow, &oh);
    int w = s->width > 0 ? s->width : SETTINGS_W;
    int h = s->height > 0 ? s->height : SETTINGS_H;
    if (left > ow - w) left = ow - w;
    if (top > oh - h) top = oh - h;
    if (left < 0) left = 0;
    if (top < 0) top = 0;
    s->pos_left = left;
    s->pos_top = top;
    if (s->layer_surface) {
        zwlr_layer_surface_v1_set_margin(s->layer_surface, s->pos_top, 0, 0,
                                         s->pos_left);
    }
}

/* Place the dialog centered on the output. */
static void settings_place(WdSettings *s) {
    int w = s->width > 0 ? s->width : SETTINGS_W;
    int h = s->height > 0 ? s->height : SETTINGS_H;
    int ow, oh;
    settings_output_size(s, &ow, &oh);
    uint32_t anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                      ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
    zwlr_layer_surface_v1_set_anchor(s->layer_surface, anchor);
    settings_set_pos(s, (ow - w) / 2, (oh - h) / 2);
}

void settings_open(WdSettings *s, WdOutput *output) {
    if (s->visible) return;
    if (output) s->output = output;

    int w = SETTINGS_W;
    int h = SETTINGS_H;

    settings_teardown_surface(s);
    if (!settings_create_surface(s)) return;

    /* Edits are staged on a copy; the applied config stays untouched until
     * the user presses "Apply". Closing without applying discards the copy. */
    if (s->has_draft) config_free(&s->draft);
    config_copy(&s->draft, s->live ? s->live : s->cfg);
    s->has_draft = true;
    s->cfg = &s->draft;
    s->apply_msg[0] = '\0';
    s->dirty = false;

    s->width = w;
    s->height = h;
    s->hover = -1;
    s->drag = -1;
    s->dragging = false;
    s->drag_grab_x = 0;
    s->drag_grab_y = 0;
    s->edit_kind = WD_SK_COUNT;
    s->edit_cursor = 0;
    s->edit_buf[0] = '\0';
    s->last_press_time_ms = 0;
    s->last_press_widget = -1;
    s->tab = TAB_POS;
    s->browse_mode = WD_BROWSE_NONE;
    s->browse_count = 0;
    s->browse_selected = -1;
    s->browse_scroll = 0;
    s->export_editing = false;
    s->launcher_edit_field = 0;
    s->l_name[0] = '\0';
    s->l_icon[0] = '\0';
    s->l_cmd[0] = '\0';
    s->l_cursor = 0;
    s->launcher_page = 0;
    s->icon_edit_field = 0;
    s->i_app[0] = '\0';
    s->i_icon[0] = '\0';
    s->i_cursor = 0;
    s->icon_page = 0;
    s->widget_page = 0;
    s->status[0] = '\0';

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
    s->dragging = false;
    s->edit_kind = WD_SK_COUNT;
    s->edit_cursor = 0;
    s->edit_buf[0] = '\0';
    s->last_press_time_ms = 0;
    s->last_press_widget = -1;
    s->browse_mode = WD_BROWSE_NONE;
    s->export_editing = false;
    s->launcher_edit_field = 0;
    s->l_cursor = 0;
    s->icon_edit_field = 0;
    s->i_cursor = 0;
    s->widget_page = 0;
    settings_teardown_surface(s);
    /* Notify the owner while the draft is still valid so it can drop any
     * live preview and restore the applied config. */
    if (s->on_close) s->on_close(s->on_close_userdata);
    /* Discard any edits that were not applied with the Apply button. */
    if (s->has_draft) {
        config_free(&s->draft);
        s->has_draft = false;
    }
    s->cfg = s->live;
    s->apply_msg[0] = '\0';
    s->dirty = false;
}

bool settings_is_open(const WdSettings *s) { return s->visible; }

/* ---------------- input ---------------- */

/* Find the widget at (x,y). Returns WD_SK_COUNT if none. */
static int settings_widget_at(const WdSettings *s, int x, int y) {
    for (int i = 0; i < WD_SK_COUNT; i++) {
        const WdSettingWidget *wd = &s->widgets[i];
        if (wd->w <= 0 || wd->h <= 0) continue;
        if (x >= wd->x && x < wd->x + wd->w &&
            y >= wd->y && y < wd->y + wd->h)
            return i;
    }
    return WD_SK_COUNT;
}

void settings_handle_enter(WdSettings *s, int x, int y) {
    if (!s->visible) return;
    s->has_pointer = true;
    s->pointer_x = x;
    s->pointer_y = y;
    settings_handle_motion(s, x, y);
}

void settings_handle_leave(WdSettings *s) {
    if (!s->visible) return;
    s->has_pointer = false;
    s->drag = -1;
    s->dragging = false;
    if (s->hover != -1) { s->hover = -1; settings_render(s); }
}

void settings_handle_motion(WdSettings *s, int x, int y) {
    if (!s->visible) return;
    s->pointer_x = x;
    s->pointer_y = y;

    /* Window drag: the input layer is a fixed fullscreen surface, so `x`/`y`
     * are stable dialog-local coordinates derived from output coordinates
     * (main.c subtracts pos_left/pos_top). Keeping the grab offset therefore
     * cannot feed back into the compositor's asynchronous margin updates. */
    if (s->dragging) {
        int out_x = s->pos_left + x;
        int out_y = s->pos_top + y;
        settings_set_pos(s, out_x - s->drag_grab_x, out_y - s->drag_grab_y);
        /* Keep the stored pointer position consistent with the new window
         * position (e.g. a subsequent button release/click without motion). */
        s->pointer_x = out_x - s->pos_left;
        s->pointer_y = out_y - s->pos_top;
        if (s->surface) wl_surface_commit(s->surface);
        if (s->hover != -1) {
            s->hover = -1;
            settings_render(s);
        }
        return;
    }

    settings_layout(s);

    /* Dragging a slider: update its value from the pointer x. This is
     * disabled while a numeric entry is active (both would fight). */
    if (s->edit_kind == WD_SK_COUNT && s->drag >= 0 &&
        is_slider_kind(s->drag)) {
        const WdSettingWidget *sl = &s->widgets[s->drag];
        int lo = slider_min((WdSettingWidgetKind)s->drag);
        int hi = slider_max((WdSettingWidgetKind)s->drag);
        double frac = (double)(x - sl->x) / (sl->w > 0 ? sl->w : 1);
        if (frac < 0) frac = 0;
        if (frac > 1) frac = 1;
        int v = lo + (int)(frac * (hi - lo) + 0.5);
        slider_set(s->cfg, (WdSettingWidgetKind)s->drag, v);
        mark_edited(s);
        if (s->on_change) s->on_change(s->on_change_userdata, false);
        settings_render(s);
        return;
    }
    int wd = settings_widget_at(s, x, y);
    if (wd != s->hover) { s->hover = wd; settings_render(s); }
}

static void handle_browse_ok(WdSettings *s) {
    if (s->browse_mode == WD_BROWSE_IMPORT) {
        if (s->browse_selected < 0 || s->browse_selected >= s->browse_count) {
            set_status(s, false, "错误：请先选择要导入的配置文件");
            return;
        }
        char path[WD_SETTINGS_PATH_MAX + WD_SETTINGS_NAME_MAX];
        if (strcmp(s->browse_dir, "/") == 0)
            snprintf(path, sizeof(path), "/%s",
                     s->browse_entries[s->browse_selected].name);
        else
            snprintf(path, sizeof(path), "%s/%s", s->browse_dir,
                     s->browse_entries[s->browse_selected].name);
        if (do_import(s, path)) browse_close(s);
    } else if (s->browse_mode == WD_BROWSE_ICON_PACK) {
        free(s->cfg->icon_pack);
        s->cfg->icon_pack = strdup(s->browse_dir);
        mark_edited(s);
        if (s->on_change) s->on_change(s->on_change_userdata, false);
        set_status(s, true, "已选择图标包：%s", s->browse_dir);
        browse_close(s);
    } else if (s->browse_mode == WD_BROWSE_ICON_FILE) {
        if (s->browse_selected < 0 || s->browse_selected >= s->browse_count) {
            set_status(s, false, "请先选择图标文件");
            return;
        }
        char path[WD_SETTINGS_PATH_MAX + WD_SETTINGS_NAME_MAX];
        if (strcmp(s->browse_dir, "/") == 0)
            snprintf(path, sizeof(path), "/%s",
                     s->browse_entries[s->browse_selected].name);
        else
            snprintf(path, sizeof(path), "%s/%s", s->browse_dir,
                     s->browse_entries[s->browse_selected].name);
        copy_str(s->i_icon, sizeof(s->i_icon), path);
        s->icon_edit_field = 0;
        set_status(s, true, "已选择图标文件");
        browse_close(s);
    } else {
        if (do_export(s)) browse_close(s);
    }
}

bool settings_handle_click(WdSettings *s, int x, int y, uint32_t button,
                           uint32_t state) {
    if (!s->visible) return false;
    if (button != 272) { /* left button only (BTN_LEFT) */
        return true; /* swallow other buttons while open */
    }
    settings_layout(s);
    int wd = settings_widget_at(s, x, y);

    if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
        if (wd == WD_SK_COUNT) {
            int dw = s->width > 0 ? s->width : SETTINGS_W;
            int dh = s->height > 0 ? s->height : SETTINGS_H;
            if (x < 0 || y < 0 || x >= dw || y >= dh) {
                /* The fullscreen input layer catches clicks anywhere; a
                 * click outside the dialog dismisses it without applying. */
                settings_close(s);
                return true;
            }
            /* Empty area (title bar / background): start dragging the dialog.
             * A simple click without motion keeps the dialog open. */
            s->dragging = true;
            s->drag_grab_x = x;
            s->drag_grab_y = y;
            s->export_editing = false;
            s->launcher_edit_field = 0;
            s->icon_edit_field = 0;
            s->edit_kind = WD_SK_COUNT;
            s->drag = -1;
            return true;
        }

        WdSettingWidgetKind kind = (WdSettingWidgetKind)wd;
        /* Leave any field edit unless the click targets that field. */
        if (kind != WD_SK_BROWSE_NAME) s->export_editing = false;
        if (kind != WD_SK_L_NAME && kind != WD_SK_L_ICON &&
            kind != WD_SK_L_CMD)
            s->launcher_edit_field = 0;
        if (kind != WD_SK_I_APP && kind != WD_SK_I_ICON)
            s->icon_edit_field = 0;
        if (!is_slider_kind(wd)) s->edit_kind = WD_SK_COUNT;
        /* Changing a value invalidates the "applied" confirmation. */
        if (kind >= WD_SK_POS_BOTTOM && kind <= WD_SK_TOGGLE_CLICK)
            mark_edited(s);

        switch (kind) {
        case WD_SK_TAB_POS: case WD_SK_TAB_SIZE:
        case WD_SK_TAB_BEHAVIOR: case WD_SK_TAB_BEAUTY:
        case WD_SK_TAB_WIDGETS: case WD_SK_TAB_ICONS:
        case WD_SK_TAB_LAUNCHER: case WD_SK_TAB_CONFIG:
        case WD_SK_TAB_ABOUT:
            s->tab = wd - WD_SK_TAB_POS;
            s->status[0] = '\0';
            s->hover = wd;
            settings_render(s);
            break;
        case WD_SK_POS_BOTTOM: case WD_SK_POS_TOP:
        case WD_SK_POS_LEFT:   case WD_SK_POS_RIGHT:
            s->cfg->position = (WdPosition)(wd - WD_SK_POS_BOTTOM);
            if (s->on_change) s->on_change(s->on_change_userdata, false);
            settings_render(s);
            break;
        case WD_SK_ALIGN_CENTER: case WD_SK_ALIGN_START:
        case WD_SK_ALIGN_END:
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
        case WD_SK_TOGGLE_RUNNING:
            s->cfg->show_running = !s->cfg->show_running;
            if (s->on_change) s->on_change(s->on_change_userdata, false);
            settings_render(s);
            break;
        case WD_SK_TOGGLE_COUNT:
            s->cfg->show_window_count = !s->cfg->show_window_count;
            if (s->on_change) s->on_change(s->on_change_userdata, false);
            settings_render(s);
            break;
        case WD_SK_TOGGLE_CLICK:
            s->cfg->click_activate = !s->cfg->click_activate;
            if (s->on_change) s->on_change(s->on_change_userdata, false);
            settings_render(s);
            break;
        case WD_SK_EFFECT_NONE: case WD_SK_EFFECT_ACRYLIC:
        case WD_SK_EFFECT_FROSTED: case WD_SK_EFFECT_LIQUID:
            s->cfg->effect = (WdEffect)(wd - WD_SK_EFFECT_NONE);
            mark_edited(s);
            if (s->on_change) s->on_change(s->on_change_userdata, false);
            settings_render(s);
            break;
        case WD_SK_TOGGLE_ANIM:
            s->cfg->animations = !s->cfg->animations;
            mark_edited(s);
            if (s->on_change) s->on_change(s->on_change_userdata, false);
            settings_render(s);
            break;
        case WD_SK_BTN_ICON_PACK:
            browse_start(s, WD_BROWSE_ICON_PACK);
            settings_render(s);
            break;
        case WD_SK_BTN_ICON_PACK_CLEAR:
            if (s->cfg->icon_pack) {
                free(s->cfg->icon_pack);
                s->cfg->icon_pack = NULL;
                mark_edited(s);
                if (s->on_change)
                    s->on_change(s->on_change_userdata, false);
                set_status(s, true, "已恢复系统默认图标主题");
                settings_render(s);
            }
            break;
        /* ---- widgets / sections page ---- */
        case WD_SK_BTN_W_CLOCK: case WD_SK_BTN_W_DATE:
        case WD_SK_BTN_W_CPU: case WD_SK_BTN_W_MEM:
        case WD_SK_BTN_W_DISK: case WD_SK_BTN_W_NET:
        case WD_SK_BTN_W_UPTIME: case WD_SK_BTN_W_BAT:
        case WD_SK_BTN_W_TRASH: {
            static const char *types[9] = { "clock", "date",  "cpu", "mem",
                                            "disk",  "net",   "uptime",
                                            "battery", "trash" };
            int k = wd - WD_SK_BTN_W_CLOCK;
            char spec[64];
            snprintf(spec, sizeof(spec), "widget|%s", types[k]);
            if (config_layout_add(s->cfg, spec) == 0) {
                mark_edited(s);
                set_status(s, true, "已添加小组件：%s", widget_label_from_entry(spec));
                if (s->on_change)
                    s->on_change(s->on_change_userdata, false);
            } else {
                set_status(s, false, "该小组件已存在");
            }
            settings_render(s);
            break;
        }
        case WD_SK_BTN_W_PREV:
            if (s->widget_page > 0) {
                s->widget_page--;
                settings_render(s);
            }
            break;
        case WD_SK_BTN_W_NEXT: {
            int pages = (layout_count_prefix(s->cfg, "widget|") +
                         WD_SETTINGS_WIDGET_ROWS - 1) /
                        WD_SETTINGS_WIDGET_ROWS;
            if (s->widget_page + 1 < pages) {
                s->widget_page++;
                settings_render(s);
            }
            break;
        }
        case WD_SK_BTN_DIV_ADD:
            config_layout_append(s->cfg, "divider");
            mark_edited(s);
            set_status(s, true, "已添加分区：在 dock 中拖动分隔线调整位置");
            if (s->on_change) s->on_change(s->on_change_userdata, false);
            settings_render(s);
            break;
        case WD_SK_BTN_DIV_REM: {
            int ndiv = 0;
            for (int i = 0; i < s->cfg->layout_count; i++)
                if (!strcmp(s->cfg->layout[i], "divider")) ndiv++;
            if (ndiv > 0) {
                int li = layout_nth_divider(s->cfg, ndiv - 1);
                if (li >= 0) config_layout_remove_at(s->cfg, li);
                mark_edited(s);
                set_status(s, true, "已删除末尾分区");
                if (s->on_change)
                    s->on_change(s->on_change_userdata, false);
            } else {
                set_status(s, false, "没有可删除的分区");
            }
            settings_render(s);
            break;
        }
        /* ---- custom icon overrides page ---- */
        case WD_SK_I_APP:
            s->icon_edit_field = 1;
            s->i_cursor = (int)strlen(s->i_app);
            settings_render(s);
            break;
        case WD_SK_I_ICON:
            s->icon_edit_field = 2;
            s->i_cursor = (int)strlen(s->i_icon);
            settings_render(s);
            break;
        case WD_SK_BTN_I_BROWSE:
            browse_start(s, WD_BROWSE_ICON_FILE);
            settings_render(s);
            break;
        case WD_SK_BTN_I_APPLY:
            if (!s->i_app[0] || !s->i_icon[0]) {
                set_status(s, false, "请填写应用 ID 与图标");
            } else if (config_icon_override_set(s->cfg, s->i_app, s->i_icon) ==
                       0) {
                mark_edited(s);
                set_status(s, true, "已保存自定义图标：%s", s->i_app);
                if (s->on_change)
                    s->on_change(s->on_change_userdata, false);
            } else {
                set_status(s, false, "应用 ID 或图标不能包含 '|'");
            }
            settings_render(s);
            break;
        case WD_SK_BTN_I_PREV:
            if (s->icon_page > 0) {
                s->icon_page--;
                settings_render(s);
            }
            break;
        case WD_SK_BTN_I_NEXT: {
            int pages = (s->cfg->icon_override_count +
                         WD_SETTINGS_ICON_ROWS - 1) /
                        WD_SETTINGS_ICON_ROWS;
            if (s->icon_page + 1 < pages) {
                s->icon_page++;
                settings_render(s);
            }
            break;
        }
        case WD_SK_L_NAME:
            s->launcher_edit_field = 1;
            s->l_cursor = (int)strlen(s->l_name);
            settings_render(s);
            break;
        case WD_SK_L_ICON:
            s->launcher_edit_field = 2;
            s->l_cursor = (int)strlen(s->l_icon);
            settings_render(s);
            break;
        case WD_SK_L_CMD:
            s->launcher_edit_field = 3;
            s->l_cursor = (int)strlen(s->l_cmd);
            settings_render(s);
            break;
        case WD_SK_BTN_L_DETECT: {
            char dn[WD_SETTINGS_NAME_MAX] = "", di[WD_SETTINGS_NAME_MAX] = "";
            if (app_detect_command(s->l_cmd, dn, sizeof(dn), di, sizeof(di))) {
                if (dn[0]) copy_str(s->l_name, sizeof(s->l_name), dn);
                if (di[0]) copy_str(s->l_icon, sizeof(s->l_icon), di);
                set_status(s, true, "已自动填入名称与图标");
            } else {
                set_status(s, false, "请先填写命令");
            }
            settings_render(s);
            break;
        }
        case WD_SK_BTN_L_ADD: {
            if (!s->l_cmd[0]) {
                set_status(s, false, "请先填写命令");
                settings_render(s);
                break;
            }
            char entry[WD_SETTINGS_CMD_MAX + 2 * WD_SETTINGS_NAME_MAX + 16];
            snprintf(entry, sizeof(entry), "launcher|%s|%s|%s", s->l_name,
                     s->l_icon, s->l_cmd);
            if (config_layout_add(s->cfg, entry) == 0) {
                s->l_name[0] = '\0';
                s->l_icon[0] = '\0';
                s->l_cmd[0] = '\0';
                s->l_cursor = 0;
                s->launcher_edit_field = 0;
                mark_edited(s);
                set_status(s, true, "已添加启动项");
                if (s->on_change)
                    s->on_change(s->on_change_userdata, false);
            } else {
                set_status(s, false, "该启动项已存在");
            }
            settings_render(s);
            break;
        }
        case WD_SK_BTN_L_PREV:
            if (s->launcher_page > 0) {
                s->launcher_page--;
                settings_render(s);
            }
            break;
        case WD_SK_BTN_L_NEXT: {
            int pages = (layout_count_prefix(s->cfg, "launcher|") +
                         WD_SETTINGS_LAUNCHER_ROWS - 1) /
                        WD_SETTINGS_LAUNCHER_ROWS;
            if (s->launcher_page + 1 < pages) {
                s->launcher_page++;
                settings_render(s);
            }
            break;
        }
        case WD_SK_BTN_APPLY:
            apply_draft(s);
            set_status(s, true, "配置已应用并保存");
            settings_render(s);
            break;
        case WD_SK_BTN_CLOSE:
            settings_close(s);
            break;
        case WD_SK_BTN_OPEN_CONFIG:
            do_open_location(s);
            settings_render(s);
            break;
        case WD_SK_BTN_IMPORT:
            browse_start(s, WD_BROWSE_IMPORT);
            settings_render(s);
            break;
        case WD_SK_BTN_EXPORT:
            browse_start(s, WD_BROWSE_EXPORT);
            settings_render(s);
            break;
        case WD_SK_BTN_ABOUT_GITHUB:
            spawn_url(WAYDOCK_GITHUB_URL);
            break;
        case WD_SK_BTN_BROWSE_UP:
            browse_go_up(s);
            settings_render(s);
            break;
        case WD_SK_BTN_BROWSE_PREV:
            if (s->browse_scroll > 0) {
                s->browse_scroll -= WD_SETTINGS_BROWSE_ROWS;
                if (s->browse_scroll < 0) s->browse_scroll = 0;
                settings_render(s);
            }
            break;
        case WD_SK_BTN_BROWSE_NEXT:
            if (s->browse_scroll + WD_SETTINGS_BROWSE_ROWS < s->browse_count) {
                s->browse_scroll += WD_SETTINGS_BROWSE_ROWS;
                settings_render(s);
            }
            break;
        case WD_SK_BROWSE_NAME:
            s->export_editing = true;
            s->export_cursor = (int)strlen(s->export_name);
            settings_render(s);
            break;
        case WD_SK_BTN_BROWSE_OK:
            handle_browse_ok(s);
            if (settings_is_open(s)) settings_render(s);
            break;
        case WD_SK_BTN_BROWSE_CANCEL:
            browse_close(s);
            settings_render(s);
            break;
        default:
            if (wd >= WD_SK_W_DEL_BASE &&
                wd < WD_SK_W_DEL_BASE + WD_SETTINGS_WIDGET_ROWS) {
                int r = wd - WD_SK_W_DEL_BASE;
                int li = layout_nth_prefix(
                    s->cfg, "widget|",
                    s->widget_page * WD_SETTINGS_WIDGET_ROWS + r);
                if (li >= 0) {
                    config_layout_remove_at(s->cfg, li);
                    mark_edited(s);
                    set_status(s, true, "已删除小组件");
                    if (s->on_change)
                        s->on_change(s->on_change_userdata, false);
                    settings_render(s);
                }
            } else if (wd >= WD_SK_I_DEL_BASE &&
                       wd < WD_SK_I_DEL_BASE + WD_SETTINGS_ICON_ROWS) {
                int r = wd - WD_SK_I_DEL_BASE;
                int idx = s->icon_page * WD_SETTINGS_ICON_ROWS + r;
                if (idx >= 0 && idx < s->cfg->icon_override_count) {
                    char appid[WD_SETTINGS_NAME_MAX];
                    split_override(s->cfg->icon_overrides[idx], appid,
                                   sizeof(appid), NULL, 0);
                    if (config_icon_override_remove(s->cfg, appid) == 0) {
                        mark_edited(s);
                        set_status(s, true, "已删除自定义图标");
                        if (s->on_change)
                            s->on_change(s->on_change_userdata, false);
                        settings_render(s);
                    }
                }
            } else if (wd >= WD_SK_L_DEL_BASE &&
                       wd < WD_SK_L_DEL_BASE + WD_SETTINGS_LAUNCHER_ROWS) {
                int r = wd - WD_SK_L_DEL_BASE;
                int li = layout_nth_prefix(
                    s->cfg, "launcher|",
                    s->launcher_page * WD_SETTINGS_LAUNCHER_ROWS + r);
                if (li >= 0) {
                    config_layout_remove_at(s->cfg, li);
                    mark_edited(s);
                    set_status(s, true, "已删除启动项");
                    if (s->on_change)
                        s->on_change(s->on_change_userdata, false);
                    settings_render(s);
                }
            } else if (wd >= WD_SK_BROWSE_ROW_BASE &&
                wd < WD_SK_BROWSE_ROW_BASE + WD_SETTINGS_BROWSE_ROWS) {
                int idx = s->browse_scroll + (wd - WD_SK_BROWSE_ROW_BASE);
                if (idx >= 0 && idx < s->browse_count) {
                    WdSettingsBrowseEntry *e = &s->browse_entries[idx];
                    if (e->is_dir) {
                        browse_enter_dir(s, e->name);
                    } else {
                        s->browse_selected = idx;
                        if (s->browse_mode == WD_BROWSE_EXPORT) {
                            copy_str(s->export_name, sizeof(s->export_name),
                                     e->name);
                            s->export_cursor = (int)strlen(s->export_name);
                        }
                    }
                    settings_render(s);
                }
            }
            break;
        }
    } else { /* release */
        s->dragging = false;
        if (s->drag >= 0) {
            s->drag = -1;
            if (s->on_change) s->on_change(s->on_change_userdata, false);
            if (settings_is_open(s)) settings_render(s);
        }
    }
    return true;
}

/* Insert one UTF-8 character at the numeric edit cursor. Returns the number
 * of bytes consumed from `ch` (0 if rejected: box full or non-digit). */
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

/* Commit the edited numeric value into the config. */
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
    mark_edited(s);
    if (s->on_change) s->on_change(s->on_change_userdata, false);
    settings_render(s);
}

/* ---------------- text field editing (export name / launcher fields) ---------------- */

/* Return the buffer of the field currently being text-edited, or NULL. */
static char *text_edit_buffer(WdSettings *s, size_t *cap, int **cursor) {
    if (s->export_editing) {
        *cap = sizeof(s->export_name);
        *cursor = &s->export_cursor;
        return s->export_name;
    }
    switch (s->launcher_edit_field) {
    case 1:
        *cap = sizeof(s->l_name);
        *cursor = &s->l_cursor;
        return s->l_name;
    case 2:
        *cap = sizeof(s->l_icon);
        *cursor = &s->l_cursor;
        return s->l_icon;
    case 3:
        *cap = sizeof(s->l_cmd);
        *cursor = &s->l_cursor;
        return s->l_cmd;
    default:
        break;
    }
    switch (s->icon_edit_field) {
    case 1:
        *cap = sizeof(s->i_app);
        *cursor = &s->i_cursor;
        return s->i_app;
    case 2:
        *cap = sizeof(s->i_icon);
        *cursor = &s->i_cursor;
        return s->i_icon;
    default:
        return NULL;
    }
}

static bool text_insert(char *buf, size_t cap, int *cursor, const char *ch,
                        size_t nbytes) {
    int cur = *cursor;
    int len = (int)strlen(buf);
    if (cur < 0 || cur > len) cur = len;
    if (len + (int)nbytes >= (int)cap) return false;
    memmove(buf + cur + nbytes, buf + cur, (size_t)(len - cur) + 1);
    memcpy(buf + cur, ch, nbytes);
    *cursor = cur + (int)nbytes;
    return true;
}

static void text_backspace(char *buf, int *cursor) {
    int len = (int)strlen(buf);
    if (*cursor <= 0) return;
    int start = *cursor - 1;
    while (start > 0 && ((unsigned char)buf[start] & 0xC0) == 0x80) start--;
    memmove(buf + start, buf + *cursor, (size_t)(len - *cursor) + 1);
    *cursor = start;
}

static void text_delete(char *buf, int *cursor) {
    int len = (int)strlen(buf);
    if (*cursor >= len) return;
    int nxt = *cursor + 1;
    while (nxt < len && ((unsigned char)buf[nxt] & 0xC0) == 0x80) nxt++;
    memmove(buf + *cursor, buf + nxt, (size_t)(len - nxt) + 1);
}

static void text_cursor_left(const char *buf, int *cursor) {
    if (*cursor <= 0) return;
    (*cursor)--;
    while (*cursor > 0 && ((unsigned char)buf[*cursor] & 0xC0) == 0x80)
        (*cursor)--;
}

static void text_cursor_right(const char *buf, int *cursor) {
    int len = (int)strlen(buf);
    if (*cursor >= len) return;
    (*cursor)++;
    while (*cursor < len && ((unsigned char)buf[*cursor] & 0xC0) == 0x80)
        (*cursor)++;
}

/* Keyboard input for the numeric entry box and the export filename box.
 * The key code arrives from the Wayland keyboard listener as an xkb keycode
 * (evdev code + 8); xkb turns it into a keysym/UTF-8 character. */
void settings_handle_key(WdSettings *s, uint32_t keycode, bool pressed,
                         uint32_t serial) {
    (void)serial;
    if (!s->visible || !pressed) return;

    struct xkb_state *st = s->wl->xkb_state;
    if (!st) return;

    xkb_keycode_t kc = (xkb_keycode_t)keycode;
    xkb_keysym_t sym = xkb_state_key_get_one_sym(st, kc);
    if (sym == XKB_KEY_NoSymbol) return;

    /* 1. Text field editing (export filename or launcher form fields). */
    size_t tcap = 0;
    int *tcur = NULL;
    char *tbuf = text_edit_buffer(s, &tcap, &tcur);
    if (tbuf) {
        switch (sym) {
        case XKB_KEY_Return:
        case XKB_KEY_KP_Enter:
            if (s->export_editing)
                s->export_editing = false;
            else if (s->launcher_edit_field)
                s->launcher_edit_field = 0;
            else
                s->icon_edit_field = 0;
            settings_render(s);
            return;
        case XKB_KEY_Escape:
            if (s->export_editing)
                s->export_editing = false;
            else if (s->launcher_edit_field)
                s->launcher_edit_field = 0;
            else
                s->icon_edit_field = 0;
            settings_render(s);
            return;
        case XKB_KEY_BackSpace:
            text_backspace(tbuf, tcur);
            settings_render(s);
            return;
        case XKB_KEY_Delete:
            text_delete(tbuf, tcur);
            settings_render(s);
            return;
        case XKB_KEY_Left:
            text_cursor_left(tbuf, tcur);
            settings_render(s);
            return;
        case XKB_KEY_Right:
            text_cursor_right(tbuf, tcur);
            settings_render(s);
            return;
        case XKB_KEY_Home:
            *tcur = 0;
            settings_render(s);
            return;
        case XKB_KEY_End:
            *tcur = (int)strlen(tbuf);
            settings_render(s);
            return;
        default:
            break;
        }
        char utf8[8];
        int nb = xkb_keysym_to_utf8(sym, utf8, sizeof(utf8));
        /* xkb_keysym_to_utf8 returns the byte count including the trailing
         * NUL terminator, so the real payload is nb - 1 bytes. */
        int nbytes = nb > 0 ? nb - 1 : 0;
        char bad = s->export_editing ? '/' : '|';
        if (nbytes == 1 && utf8[0] >= 0x20 && utf8[0] < 0x7f &&
            utf8[0] != bad) {
            if (text_insert(tbuf, tcap, tcur, utf8, (size_t)nbytes))
                settings_render(s);
        }
        return;
    }

    /* 2. Numeric slider entry. */
    if (s->edit_kind != WD_SK_COUNT) {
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
                s->edit_cursor--;
                while (s->edit_cursor > 0 &&
                       ((unsigned char)s->edit_buf[s->edit_cursor] & 0xC0) ==
                           0x80)
                    s->edit_cursor--;
                settings_render(s);
            }
            return;
        case XKB_KEY_Right:
            if (s->edit_cursor < (int)strlen(s->edit_buf)) {
                s->edit_cursor++;
                while (s->edit_cursor < (int)strlen(s->edit_buf) &&
                       ((unsigned char)s->edit_buf[s->edit_cursor] & 0xC0) ==
                           0x80)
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

        char utf8[8];
        int nb = xkb_keysym_to_utf8(sym, utf8, sizeof(utf8));
        int nbytes = nb > 0 ? nb - 1 : 0;
        if (nbytes > 0) {
            size_t nchars = 0;
            for (int i = 0; i < nbytes; i++)
                if (((unsigned char)utf8[i] & 0xC0) != 0x80) nchars++;
            if (edit_insert(s, utf8, nchars, (size_t)nbytes))
                settings_render(s);
        }
        return;
    }

    /* 3. No focused field: Escape leaves the browser or closes the dialog. */
    if (sym == XKB_KEY_Escape) {
        if (s->browse_mode != WD_BROWSE_NONE) {
            browse_close(s);
            settings_render(s);
        } else {
            settings_close(s);
        }
        return;
    }
    if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
        if (s->browse_mode != WD_BROWSE_NONE) {
            handle_browse_ok(s);
            if (settings_is_open(s)) settings_render(s);
        }
    }
}
