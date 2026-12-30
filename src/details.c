#define _GNU_SOURCE
#include "details.h"

#include <dirent.h>
#include <glib.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "text.h"

#define DETAIL_SYSTEM_W 460
#define DETAIL_SYSTEM_H 412
#define DETAIL_CLOCK_W 380
#define DETAIL_CLOCK_H 236
#define DETAIL_LIST_W 440
#define DETAIL_LIST_START 90
#define DETAIL_FOOTER_H 38

static const double COL_ON[4] = { 0.890, 0.890, 0.890, 1.0 };
static const double COL_VAR[4] = { 0.690, 0.705, 0.710, 1.0 };
static const double COL_MUTED[4] = { 0.520, 0.540, 0.550, 1.0 };

static void rrect(cairo_t *cr, double x, double y, double w, double h,
                  double r) {
    if (r > w / 2.0) r = w / 2.0;
    if (r > h / 2.0) r = h / 2.0;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI_2, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI_2);
    cairo_arc(cr, x + r, y + h - r, r, M_PI_2, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 3 * M_PI_2);
    cairo_close_path(cr);
}

static void col(cairo_t *cr, const double c[4]) {
    cairo_set_source_rgba(cr, c[0], c[1], c[2], c[3]);
}

static void accent(cairo_t *cr, const WaydockConfig *cfg, double alpha) {
    uint32_t c = cfg ? cfg->accent_color : 0x3584E4FFu;
    cairo_set_source_rgba(cr, ((c >> 24) & 0xFF) / 255.0,
                          ((c >> 16) & 0xFF) / 255.0,
                          ((c >> 8) & 0xFF) / 255.0, alpha);
}

static bool accent_is_light(const WaydockConfig *cfg) {
    uint32_t c = cfg ? cfg->accent_color : 0x3584E4FFu;
    double lum = 0.299 * ((c >> 24) & 0xFF) + 0.587 * ((c >> 16) & 0xFF) +
                 0.114 * ((c >> 8) & 0xFF);
    return lum > 165.0;
}

static void draw_clipped(cairo_t *cr, double x, double y, double max_w,
                         const char *text) {
    if (!text) return;
    if (max_w < 8) return;
    char buf[768];
    snprintf(buf, sizeof(buf), "%s", text);
    cairo_text_extents_t te;
    cairo_text_extents(cr, buf, &te);
    if (te.width > max_w) {
        size_t len = strlen(buf);
        while (len > 1) {
            len--;
            while (len > 0 && ((unsigned char)buf[len] & 0xC0) == 0x80) len--;
            buf[len] = '\0';
            char probe[800];
            int pn = snprintf(probe, sizeof(probe), "%s…", buf);
            if (pn < 0) break;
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

static void format_bytes(unsigned long long bytes, char *buf, size_t n) {
    if (bytes >= 1024ULL * 1024ULL * 1024ULL * 1024ULL)
        snprintf(buf, n, "%.2f TB", (double)bytes / (1024.0 * 1024.0 * 1024.0 * 1024.0));
    else if (bytes >= 1024ULL * 1024ULL * 1024ULL)
        snprintf(buf, n, "%.2f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
    else if (bytes >= 1024ULL * 1024ULL)
        snprintf(buf, n, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    else if (bytes >= 1024ULL)
        snprintf(buf, n, "%.1f KB", (double)bytes / 1024.0);
    else
        snprintf(buf, n, "%llu B", bytes);
}

static void format_rate(unsigned long long rate, char *buf, size_t n) {
    if (rate >= 1024ULL * 1024ULL * 1024ULL)
        snprintf(buf, n, "%.2f GB/s", (double)rate / (1024.0 * 1024.0 * 1024.0));
    else if (rate >= 1024ULL * 1024ULL)
        snprintf(buf, n, "%.2f MB/s", (double)rate / (1024.0 * 1024.0));
    else if (rate >= 1024ULL)
        snprintf(buf, n, "%.1f KB/s", (double)rate / 1024.0);
    else
        snprintf(buf, n, "%llu B/s", rate);
}

static void format_uptime(long long secs, char *buf, size_t n) {
    if (secs < 0) {
        snprintf(buf, n, "--");
        return;
    }
    long long d = secs / 86400;
    long long h = (secs % 86400) / 3600;
    long long m = (secs % 3600) / 60;
    long long s = secs % 60;
    if (d > 0)
        snprintf(buf, n, "%lldd %lldh %lldm", d, h, m);
    else if (h > 0)
        snprintf(buf, n, "%lldh %lldm", h, m);
    else if (m > 0)
        snprintf(buf, n, "%lldm %llds", m, s);
    else
        snprintf(buf, n, "%llds", s);
}

static const char *battery_status_cn(const char *raw) {
    if (!raw || !*raw) return "未知";
    if (!strcasecmp(raw, "Charging")) return "充电中";
    if (!strcasecmp(raw, "Discharging")) return "放电中";
    if (!strcasecmp(raw, "Full")) return "已充满";
    if (!strcasecmp(raw, "Not charging")) return "未充电";
    if (!strcasecmp(raw, "Unknown")) return "未知";
    return raw;
}

static void format_mtime(time_t t, char *buf, size_t n) {
    if (t <= 0) {
        snprintf(buf, n, "--");
        return;
    }
    struct tm tm;
    if (!localtime_r(&t, &tm)) {
        snprintf(buf, n, "--");
        return;
    }
    strftime(buf, n, "%m-%d %H:%M", &tm);
}

static int entry_cmp(const void *pa, const void *pb) {
    const WdDetailEntry *a = pa;
    const WdDetailEntry *b = pb;
    if (a->is_dir != b->is_dir) return a->is_dir ? -1 : 1;
    if (a->mtime != b->mtime) return a->mtime < b->mtime ? 1 : -1;
    return strcasecmp(a->name, b->name);
}

static void collect_entries(const char *path, WdDetail *d) {
    d->exists = false;
    d->total_count = 0;
    d->shown_count = 0;
    d->total_size = 0;
    DIR *dir = opendir(path);
    if (!dir) return;
    d->exists = true;

    WdDetailEntry *list = NULL;
    size_t n = 0, cap = 0;
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, "..")) continue;
        d->total_count++;
        char full[PATH_MAX];
        snprintf(full, sizeof(full), "%s/%s", path, ent->d_name);
        struct stat st;
        bool have = stat(full, &st) == 0;
        bool is_dir = have && S_ISDIR(st.st_mode);
        unsigned long long sz = (have && !is_dir && st.st_size > 0)
                                    ? (unsigned long long)st.st_size
                                    : 0;
        if (!is_dir) d->total_size += sz;

        /* Bound the in-memory list for very large folders; the total count
         * and size above still cover everything. */
        if (n < 512) {
            if (n == cap) {
                size_t ncap = cap ? cap * 2 : 32;
                WdDetailEntry *nl =
                    realloc(list, ncap * sizeof(WdDetailEntry));
                if (!nl) break;
                list = nl;
                cap = ncap;
            }
            WdDetailEntry *e = &list[n++];
            memset(e, 0, sizeof(*e));
            g_strlcpy(e->name, ent->d_name, sizeof(e->name));
            e->is_dir = is_dir;
            e->size = sz;
            e->mtime = have ? st.st_mtime : 0;
        }
    }
    closedir(dir);

    if (n > 1) qsort(list, n, sizeof(WdDetailEntry), entry_cmp);
    d->shown_count = n < WD_DETAIL_MAX_ENTRIES ? (int)n
                                               : WD_DETAIL_MAX_ENTRIES;
    for (int i = 0; i < d->shown_count; i++) d->entries[i] = list[i];
    free(list);
}

void detail_fill(WdDetail *detail, int widget_kind) {
    if (!detail) return;
    memset(detail, 0, sizeof(*detail));
    detail->widget_kind = widget_kind;

    switch (widget_kind) {
    case WD_WIDGET_CLOCK:
    case WD_WIDGET_DATE:
    case WD_WIDGET_DATETIME:
        detail->mode = WD_DETAIL_CLOCK;
        snprintf(detail->title, sizeof(detail->title), "日期与时间");
        snprintf(detail->subtitle, sizeof(detail->subtitle),
                 "当前本地时区");
        return;
    case WD_WIDGET_TRASH:
        detail->mode = WD_DETAIL_TRASH;
        snprintf(detail->title, sizeof(detail->title), "回收站");
        snprintf(detail->footer, sizeof(detail->footer), "打开回收站");
        detail->has_footer = true;
        {
            const char *data = g_get_user_data_dir();
            char path[PATH_MAX];
            if (data && *data)
                snprintf(path, sizeof(path), "%s/Trash/files", data);
            else {
                const char *home = g_get_home_dir();
                snprintf(path, sizeof(path), "%s/.local/share/Trash/files",
                         home ? home : "");
            }
            g_strlcpy(detail->path, path, sizeof(detail->path));
            collect_entries(path, detail);
        }
        if (!detail->exists) {
            snprintf(detail->subtitle, sizeof(detail->subtitle),
                     "未找到回收站目录");
        } else if (detail->total_count > 0) {
            char sz[32];
            format_bytes(detail->total_size, sz, sizeof(sz));
            snprintf(detail->subtitle, sizeof(detail->subtitle),
                     "%d 个项目 · %s", detail->total_count, sz);
        } else {
            snprintf(detail->subtitle, sizeof(detail->subtitle), "回收站是空的");
        }
        return;
    case WD_WIDGET_DOWNLOADS:
        detail->mode = WD_DETAIL_DOWNLOADS;
        snprintf(detail->title, sizeof(detail->title), "下载文件夹");
        snprintf(detail->footer, sizeof(detail->footer), "打开下载文件夹");
        {
            char path[PATH_MAX];
            if (dock_downloads_dir(path, sizeof(path))) {
                g_strlcpy(detail->path, path, sizeof(detail->path));
                collect_entries(path, detail);
            }
        }
        detail->has_footer = detail->exists;
        if (!detail->exists) {
            snprintf(detail->subtitle, sizeof(detail->subtitle),
                     "未找到下载文件夹");
        } else if (detail->total_count > 0) {
            char sz[32];
            format_bytes(detail->total_size, sz, sizeof(sz));
            snprintf(detail->subtitle, sizeof(detail->subtitle),
                     "%d 个项目 · %s", detail->total_count, sz);
        } else {
            snprintf(detail->subtitle, sizeof(detail->subtitle),
                     "文件夹是空的");
        }
        return;
    case WD_WIDGET_CPU:
    case WD_WIDGET_MEM:
    case WD_WIDGET_DISK:
    case WD_WIDGET_NET:
    case WD_WIDGET_UPTIME:
    case WD_WIDGET_BATTERY:
    case WD_WIDGET_SYSMON:
    default:
        detail->mode = WD_DETAIL_SYSTEM;
        snprintf(detail->title, sizeof(detail->title), "系统监视");
        snprintf(detail->subtitle, sizeof(detail->subtitle),
                 "CPU、内存、磁盘、网络与电池");
        dock_get_system_info(&detail->sys);
        return;
    }
}

int detail_panel_width(const WdDetail *d) {
    if (!d) return DETAIL_LIST_W;
    if (d->mode == WD_DETAIL_SYSTEM) return DETAIL_SYSTEM_W;
    if (d->mode == WD_DETAIL_CLOCK) return DETAIL_CLOCK_W;
    return DETAIL_LIST_W;
}

int detail_panel_height(const WdDetail *d) {
    if (!d) return 200;
    if (d->mode == WD_DETAIL_SYSTEM) return DETAIL_SYSTEM_H;
    if (d->mode == WD_DETAIL_CLOCK) return DETAIL_CLOCK_H;
    int rows = d->shown_count > 0 ? d->shown_count * 40 : 46;
    int extra = d->total_count > d->shown_count ? 20 : 0;
    return DETAIL_LIST_START + rows + extra + 16 + DETAIL_FOOTER_H + 18;
}

static void footer_rect(const WdDetail *d, int w, int h, double *x, double *y,
                        double *bw, double *bh) {
    (void)d;
    *x = WD_DETAIL_PAD;
    *y = h - 18 - DETAIL_FOOTER_H;
    *bw = w - WD_DETAIL_PAD * 2;
    *bh = DETAIL_FOOTER_H;
}

bool detail_footer_hit(const WdDetail *d, int w, int h, int x, int y) {
    if (!d || !d->has_footer) return false;
    double bx, by, bw, bh;
    footer_rect(d, w, h, &bx, &by, &bw, &bh);
    return x >= bx && x <= bx + bw && y >= by && y <= by + bh;
}

bool detail_has_action(const WdDetail *d) {
    return d && d->has_footer &&
           (d->mode == WD_DETAIL_TRASH || d->mode == WD_DETAIL_DOWNLOADS);
}

bool detail_activate_footer(const WdDetail *d) {
    if (!d) return false;
    if (d->mode == WD_DETAIL_TRASH) return dock_open_trash();
    if (d->mode == WD_DETAIL_DOWNLOADS) return dock_open_downloads();
    return false;
}

static int system_row_for_kind(int kind) {
    switch (kind) {
    case WD_WIDGET_CPU: return 0;
    case WD_WIDGET_MEM: return 1;
    case WD_WIDGET_DISK: return 2;
    case WD_WIDGET_NET: return 3;
    case WD_WIDGET_UPTIME: return 4;
    case WD_WIDGET_BATTERY: return 5;
    default: return -1;
    }
}

static void paint_system(cairo_t *cr, const WdDetail *d, const WaydockConfig *cfg,
                         int w) {
    const WdSystemInfo *s = &d->sys;
    int highlight = system_row_for_kind(d->widget_kind);
    for (int i = 0; i < 6; i++) {
        double y = 72 + i * 54;
        if (i == highlight) {
            rrect(cr, 12, y - 4, w - 24, 48, 10);
            accent(cr, cfg, 0.16);
            cairo_fill(cr);
        }
        const char *label = "";
        char value[64] = "--";
        char info[192] = "";
        int percent = -1;
        switch (i) {
        case 0:
            label = "CPU 使用率";
            if (s->cpu_percent >= 0)
                snprintf(value, sizeof(value), "%d%%", s->cpu_percent);
            percent = s->cpu_percent;
            snprintf(info, sizeof(info), "%d 核 · 负载 %.2f / %.2f / %.2f",
                     s->cpu_count, s->load1, s->load5, s->load15);
            break;
        case 1:
            label = "内存";
            if (s->mem_percent >= 0)
                snprintf(value, sizeof(value), "%d%%", s->mem_percent);
            percent = s->mem_percent;
            snprintf(info, sizeof(info), "%.1f / %.1f GB 已用",
                     s->mem_used_gb, s->mem_total_gb);
            break;
        case 2:
            label = "根分区 /";
            if (s->disk_percent >= 0)
                snprintf(value, sizeof(value), "%d%%", s->disk_percent);
            percent = s->disk_percent;
            snprintf(info, sizeof(info), "%.1f / %.1f GB 已用",
                     s->disk_used_gb, s->disk_total_gb);
            break;
        case 3:
            label = "网络";
            format_rate(s->net_rate, value, sizeof(value));
            snprintf(info, sizeof(info), "实时总速率（非回环接口合计）");
            break;
        case 4:
            label = "运行时间";
            format_uptime(s->uptime_seconds, value, sizeof(value));
            snprintf(info, sizeof(info), "自上次启动以来");
            break;
        case 5:
            label = "电池";
            if (s->battery_present && s->battery_percent >= 0)
                snprintf(value, sizeof(value), "%d%%", s->battery_percent);
            percent = s->battery_present ? s->battery_percent : -1;
            if (s->battery_present)
                snprintf(info, sizeof(info), "状态：%s",
                         battery_status_cn(s->battery_status));
            else
                snprintf(info, sizeof(info), "未检测到电池");
            break;
        default:
            break;
        }
        text_set_font(cr, 13.0, 1);
        col(cr, COL_ON);
        text_draw(cr, WD_DETAIL_PAD, y + 17, label);
        text_set_font(cr, 14.0, 1);
        double vw = text_width(14.0, value);
        cairo_text_extents_t ve;
        cairo_text_extents(cr, value, &ve);
        (void)vw;
        if (i == highlight)
            accent(cr, cfg, 1.0);
        else
            col(cr, COL_ON);
        text_draw(cr, w - WD_DETAIL_PAD - ve.width, y + 17, value);

        text_set_font(cr, 10.8, 0);
        col(cr, COL_VAR);
        draw_clipped(cr, WD_DETAIL_PAD, y + 33, w - WD_DETAIL_PAD * 2, info);

        if (percent >= 0) {
            if (percent > 100) percent = 100;
            double bx = WD_DETAIL_PAD, bw = w - WD_DETAIL_PAD * 2;
            double by = y + 41;
            rrect(cr, bx, by, bw, 4, 2);
            cairo_set_source_rgba(cr, 1, 1, 1, 0.10);
            cairo_fill(cr);
            double fw = bw * percent / 100.0;
            if (fw > 0) {
                rrect(cr, bx, by, fw, 4, 2);
                accent(cr, cfg, 0.95);
                cairo_fill(cr);
            }
        }
        if (i < 5) {
            cairo_set_source_rgba(cr, 1, 1, 1, 0.06);
            cairo_rectangle(cr, WD_DETAIL_PAD, y + 51, w - WD_DETAIL_PAD * 2, 1);
            cairo_fill(cr);
        }
    }
}

static void paint_clock(cairo_t *cr, int w) {
    (void)w;
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char hms[16], date[128], tzbuf[128], week[32], doy[64];
    strftime(hms, sizeof(hms), "%H:%M:%S", &tm);
    strftime(date, sizeof(date), "%Y年%m月%d日", &tm);
    static const char *wdays[7] = { "周日", "周一", "周二", "周三",
                                    "周四", "周五", "周六" };
    strftime(tzbuf, sizeof(tzbuf), "时区：%Z · UTC%z", &tm);
    strftime(week, sizeof(week), "第 %V 周", &tm);
    strftime(doy, sizeof(doy), "今年第 %j 天", &tm);

    text_set_font(cr, 46.0, 1);
    col(cr, COL_ON);
    text_draw(cr, WD_DETAIL_PAD, 108, hms);
    text_set_font(cr, 15.0, 1);
    char line[192];
    snprintf(line, sizeof(line), "%s · %s", date, wdays[tm.tm_wday % 7]);
    text_draw(cr, WD_DETAIL_PAD, 138, line);

    cairo_set_source_rgba(cr, 1, 1, 1, 0.08);
    cairo_rectangle(cr, WD_DETAIL_PAD, 154, 160, 1);
    cairo_fill(cr);
    text_set_font(cr, 12.0, 0);
    col(cr, COL_VAR);
    text_draw(cr, WD_DETAIL_PAD, 180, tzbuf);
    text_draw(cr, WD_DETAIL_PAD, 204, week);
    double ww = text_width(12.0, week);
    text_draw(cr, WD_DETAIL_PAD + ww + 20, 204, doy);
}

static void draw_folder_glyph(cairo_t *cr, double x, double y, double s) {
    cairo_set_source_rgba(cr, 0.36, 0.58, 0.92, 0.95);
    rrect(cr, x + 1, y, s * 0.45, s * 0.26, 2);
    cairo_fill(cr);
    rrect(cr, x, y + s * 0.16, s, s * 0.68, 2.5);
    cairo_fill(cr);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.20);
    cairo_rectangle(cr, x + 2, y + s * 0.20, s - 4, 1.2);
    cairo_fill(cr);
}

static void draw_file_glyph(cairo_t *cr, double x, double y, double s) {
    cairo_set_source_rgba(cr, 0.66, 0.70, 0.74, 0.95);
    cairo_move_to(cr, x + 1, y);
    cairo_line_to(cr, x + s * 0.68, y);
    cairo_line_to(cr, x + s, y + s * 0.32);
    cairo_line_to(cr, x + s, y + s);
    cairo_line_to(cr, x + 1, y + s);
    cairo_close_path(cr);
    cairo_fill(cr);
    cairo_set_source_rgba(cr, 0.25, 0.27, 0.30, 0.55);
    cairo_rectangle(cr, x + s * 0.20, y + s * 0.46, s * 0.55, 1.2);
    cairo_rectangle(cr, x + s * 0.20, y + s * 0.68, s * 0.40, 1.2);
    cairo_fill(cr);
}

static void paint_listing(cairo_t *cr, int w, int h, const WdDetail *d,
                          const WaydockConfig *cfg, bool footer_hover) {
    /* Path line and divider. */
    text_set_font(cr, 10.5, 0);
    col(cr, COL_MUTED);
    if (d->path[0]) draw_clipped(cr, WD_DETAIL_PAD, 72, w - WD_DETAIL_PAD * 2,
                                 d->path);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.08);
    cairo_rectangle(cr, WD_DETAIL_PAD, 80, w - WD_DETAIL_PAD * 2, 1);
    cairo_fill(cr);

    int list_w = w - WD_DETAIL_PAD * 2;
    if (!d->exists) {
        text_set_font(cr, 13.0, 0);
        col(cr, COL_VAR);
        const char *msg = d->mode == WD_DETAIL_TRASH
                              ? "未找到回收站目录"
                              : "未找到下载文件夹";
        text_draw(cr, WD_DETAIL_PAD, DETAIL_LIST_START + 26, msg);
    } else if (d->total_count == 0) {
        text_set_font(cr, 13.0, 0);
        col(cr, COL_VAR);
        const char *msg = d->mode == WD_DETAIL_TRASH
                              ? "回收站是空的"
                              : "文件夹是空的";
        text_draw(cr, WD_DETAIL_PAD, DETAIL_LIST_START + 26, msg);
    } else {
        for (int i = 0; i < d->shown_count; i++) {
            const WdDetailEntry *e = &d->entries[i];
            double y = DETAIL_LIST_START + i * 40;
            double gx = WD_DETAIL_PAD;
            double gy = y + 9;
            if (e->is_dir)
                draw_folder_glyph(cr, gx, gy, 18);
            else
                draw_file_glyph(cr, gx, gy, 18);

            char mt[32], sz[32];
            format_mtime(e->mtime, mt, sizeof(mt));
            format_bytes(e->size, sz, sizeof(sz));

            text_set_font(cr, 13.0, 0);
            col(cr, COL_ON);
            draw_clipped(cr, WD_DETAIL_PAD + 30, y + 19, list_w - 30 - 92,
                         e->name);
            text_set_font(cr, 10.8, 0);
            col(cr, COL_MUTED);
            draw_clipped(cr, WD_DETAIL_PAD + 30, y + 33, list_w - 30 - 92, mt);
            text_set_font(cr, 11.5, 0);
            col(cr, COL_VAR);
            cairo_text_extents_t ve;
            cairo_text_extents(cr, sz, &ve);
            text_draw(cr, w - WD_DETAIL_PAD - ve.width, y + 25, sz);

            if (i < d->shown_count - 1) {
                cairo_set_source_rgba(cr, 1, 1, 1, 0.055);
                cairo_rectangle(cr, WD_DETAIL_PAD + 30, y + 39,
                                list_w - 30, 1);
                cairo_fill(cr);
            }
        }
        if (d->total_count > d->shown_count) {
            double y = DETAIL_LIST_START + d->shown_count * 40 + 14;
            char more[96];
            snprintf(more, sizeof(more), "还有 %d 项未显示",
                     d->total_count - d->shown_count);
            text_set_font(cr, 11.0, 0);
            col(cr, COL_MUTED);
            text_draw(cr, WD_DETAIL_PAD, y, more);
        }
    }

    if (d->has_footer) {
        double bx, by, bw, bh;
        footer_rect(d, w, h, &bx, &by, &bw, &bh);
        rrect(cr, bx, by, bw, bh, 10);
        accent(cr, cfg, footer_hover ? 1.0 : 0.88);
        cairo_fill(cr);
        if (footer_hover) {
            rrect(cr, bx, by, bw, bh, 10);
            cairo_set_source_rgba(cr, 1, 1, 1, 0.10);
            cairo_fill(cr);
        }
        bool light = accent_is_light(cfg);
        if (light)
            cairo_set_source_rgba(cr, 0.06, 0.07, 0.08, 1.0);
        else
            cairo_set_source_rgba(cr, 1, 1, 1, 1.0);
        text_set_font(cr, 13.0, 1);
        double tw = text_width(13.0, d->footer);
        text_draw(cr, bx + (bw - tw) / 2.0, by + bh / 2.0 + 5, d->footer);
    }
}

void detail_paint(cairo_t *cr, int w, int h, const WdDetail *d,
                  const WaydockConfig *cfg, bool footer_hover) {
    if (!d) return;
    text_set_font(cr, 19.0, 1);
    col(cr, COL_ON);
    text_draw(cr, WD_DETAIL_PAD, 34, d->title);
    text_set_font(cr, 12.0, 0);
    col(cr, COL_VAR);
    draw_clipped(cr, WD_DETAIL_PAD, 54, w - WD_DETAIL_PAD * 2, d->subtitle);

    if (d->mode == WD_DETAIL_SYSTEM) {
        cairo_set_source_rgba(cr, 1, 1, 1, 0.08);
        cairo_rectangle(cr, WD_DETAIL_PAD, 64, w - WD_DETAIL_PAD * 2, 1);
        cairo_fill(cr);
        paint_system(cr, d, cfg, w);
    } else if (d->mode == WD_DETAIL_CLOCK) {
        paint_clock(cr, w);
    } else {
        paint_listing(cr, w, h, d, cfg, footer_hover);
    }
}
