#ifndef WAYDOCK_DETAILS_H
#define WAYDOCK_DETAILS_H

#include <stdbool.h>
#include <stddef.h>
#include <time.h>

#include <cairo/cairo.h>

#include "config.h"
#include "dock.h"

/* Maximum number of directory entries shown in a folder/trash detail panel. */
#define WD_DETAIL_MAX_ENTRIES 6
#define WD_DETAIL_PAD 18

typedef enum {
    WD_DETAIL_SYSTEM = 0,  /* CPU / memory / disk / network / uptime / battery */
    WD_DETAIL_CLOCK,       /* clock and date widgets */
    WD_DETAIL_TRASH,       /* contents of the user's trash */
    WD_DETAIL_DOWNLOADS,   /* contents of the downloads folder */
} WdDetailMode;

typedef struct {
    char name[256];
    bool is_dir;
    unsigned long long size;
    time_t mtime;
} WdDetailEntry;

/* Snapshot painted inside the widget detail popup. */
typedef struct {
    WdDetailMode mode;
    int widget_kind;
    char title[64];
    char subtitle[192];
    char path[1024];
    char footer[64];
    bool has_footer;
    bool exists;
    int total_count;
    int shown_count;
    unsigned long long total_size;
    WdDetailEntry entries[WD_DETAIL_MAX_ENTRIES];
    WdSystemInfo sys;
} WdDetail;

/* Collect the detail snapshot for a built-in widget kind. */
void detail_fill(WdDetail *detail, int widget_kind);

int detail_panel_width(const WdDetail *detail);
int detail_panel_height(const WdDetail *detail);

/* Footer action button ("打开回收站" / "打开下载文件夹"). */
bool detail_footer_hit(const WdDetail *detail, int w, int h, int x, int y);
bool detail_has_action(const WdDetail *detail);
bool detail_activate_footer(const WdDetail *detail);

/* Draw the detail contents on top of an already painted panel background. */
void detail_paint(cairo_t *cr, int w, int h, const WdDetail *detail,
                  const WaydockConfig *cfg, bool footer_hover);

#endif
