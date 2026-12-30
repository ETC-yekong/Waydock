#ifndef WAYDOCK_DOCK_H
#define WAYDOCK_DOCK_H

#include <stdbool.h>
#include <stdint.h>
#include <wayland-client.h>

#include "app.h"
#include "config.h"
#include "icon.h"
#include "toplevel.h"
#include "wayland.h"

struct WdMenu;

/* How a dock item came to be shown. */
typedef enum {
    WD_ITEM_PINNED = 0,  /* a pinned launcher (may or may not be running) */
    WD_ITEM_RUNNING,     /* a running application (not necessarily pinned) */
    WD_ITEM_LAUNCHER,    /* custom launcher at the start of the dock */
    WD_ITEM_WIDGET,      /* built-in dock component (clock/cpu/.../battery/trash) */
    WD_ITEM_DIVIDER,     /* section separator between groups of items */
} WdItemSource;

/* Built-in dock widget kinds (layout entries "widget|<type>"). */
typedef enum {
    WD_WIDGET_CLOCK = 0,
    WD_WIDGET_DATE,
    WD_WIDGET_CPU,
    WD_WIDGET_MEM,
    WD_WIDGET_DISK,
    WD_WIDGET_NET,
    WD_WIDGET_UPTIME,
    WD_WIDGET_BATTERY,
    WD_WIDGET_TRASH,
    WD_WIDGET_SETTINGS,
    WD_WIDGET_DOWNLOADS,
    WD_WIDGET_DATETIME,  /* merged clock + date */
    WD_WIDGET_SYSMON,    /* merged CPU / memory / disk / network / uptime / battery */
} WdWidgetKind;

/* Snapshot used by the click-through system monitor detail panel. */
typedef struct {
    int cpu_percent;
    int mem_percent;
    int disk_percent;
    int battery_percent;
    bool battery_present;
    double mem_used_gb;
    double mem_total_gb;
    double disk_used_gb;
    double disk_total_gb;
    double load1, load5, load15;
    int cpu_count;
    unsigned long long net_rate;
    long long uptime_seconds;
    char battery_status[32];
} WdSystemInfo;

/* A single entry shown on the dock (pinned app or running window). */
typedef struct {
    WdApp *app;            /* parsed .desktop entry (may be NULL if unresolvable) */
    char *match_id;        /* app_id used to match toplevels (independent of app) */
    char *pin_entry;       /* original pinned config string, or NULL if running */
    char *launch_cmd;      /* shell command (launcher items only) */
    char *launcher_name;   /* display name (launcher items only) */
    char *layout_spec;     /* config layout entry that created this item */
    int layout_index;      /* index into cfg->layout, -1 for dynamic running */
    int widget_kind;       /* WdWidgetKind (widget items only) */
    cairo_surface_t *icon; /* rendered icon surface */
    WdItemSource source;
    bool running;          /* has at least one matching toplevel */
    int window_count;      /* number of open windows (0 if not running) */
    int x, y, w, h;        /* on-screen hitbox in surface coords */
    double anim_scale;     /* animated magnification, 1.0 = normal */
    uint64_t bounce_start_ms; /* launch bounce start (0 = idle) */
} WdDockItem;

typedef struct {
    WaylandState *wl;
    WaydockConfig *cfg;
    WdIconTheme theme;
    WdToplevelState *toplevels;
    struct WdMenu *menu;    /* window selector popup (owned by main) */

    /* Called when the settings widget is activated. Set by main. */
    void (*open_settings)(void *userdata);
    void *open_settings_data;

    WdOutput *output;       /* the monitor this dock lives on */

    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer_surface;
    bool configured;
    int width, height;      /* buffer size in physical px */

    /* Double-buffered shm buffers: animations redraw every frame, so the
     * compositor may still be reading the previous frame's buffer while we
     * draw the next one. */
    struct wl_buffer *buffers[2];
    void *shm_data[2];
    bool buf_busy[2];       /* attached and not yet released by compositor */
    size_t shm_size;        /* per-buffer size */
    int buf_pw, buf_ph;     /* physical size of the current buffers */
    int buf_index;          /* slot to draw next */

    /* items */
    WdDockItem *items;
    int item_count;

    /* pointer focus */
    bool has_pointer;
    int hover_index;        /* -1 = none */

    bool dirty;             /* needs redraw */

    /* Icon drag-reorder state. */
    int press_index;        /* item pressed by left button, -1 = none */
    int press_x, press_y;   /* press position (surface coords) */
    int drag_index;         /* item being dragged, -1 = none */
    bool item_dragging;     /* drag threshold passed */
    bool drag_moved;        /* drag actually changed the order */
    int drag_x, drag_y;     /* current pointer position while dragging */
    int drag_grab_dx, drag_grab_dy; /* cursor offset inside dragged item */
    bool layout_dirty;      /* layout changed by drag; main persists it */

    /* macOS-style dock editing: jiggling icons with a minus badge and
     * drag-reorder / removal. Toggled from the dock context menu. */
    bool edit_mode;
    uint64_t edit_start_ms;

    /* Visible dock strip inside the surface. The surface may include extra
     * transparent headroom (on the side facing the screen interior) so hover
     * magnification and the launch bounce are not clipped. */
    int strip_x, strip_y, strip_w, strip_h;

    uint64_t anim_last_ms;  /* last animation tick time */
} Dock;

/* Rebuild the item list from pinned config + current running windows. */
void dock_rebuild_items(Dock *dock);

/* Find the dock item matching a running app_id (by wm_class or desktop id).
 * Returns the item index, or -1 if not present. */
int dock_find_item_by_app_id(Dock *dock, const char *app_id);

/* Create the dock on the given output: build layer surface, load pinned
 * apps and icons. `output` may be NULL to use the compositor default. */
bool dock_create(Dock *dock, WaylandState *wl, WaydockConfig *cfg,
                 WdToplevelState *toplevels, WdOutput *output);

/* Open the desktop trash in the default file manager. */
bool dock_open_trash(void);

/* Open the user's downloads folder in the default file manager. */
bool dock_open_downloads(void);

/* Resolve the user's downloads directory (XDG user dir with fallback). */
bool dock_downloads_dir(char *buf, size_t n);

/* Fill a snapshot of the metrics shown by the built-in widgets. */
void dock_get_system_info(WdSystemInfo *out);

/* Register the callback used by the settings widget. */
void dock_set_open_settings(Dock *dock, void (*cb)(void *), void *userdata);

/* Destroy the dock and free resources. */
void dock_destroy(Dock *dock);

/* Re-apply a new configuration to an existing dock (hot reload): re-resolve
 * the icon theme, update layer-surface anchor/margin, rebuild items. */
void dock_reload(Dock *dock, WaydockConfig *new_cfg);

/* Redraw the dock contents into a free shm buffer and commit. Returns false
 * if no buffer was available this frame (frame skipped, retry needed). */
bool dock_render(Dock *dock);

/* Called when the layer surface receives a configure event. */
void dock_handle_configure(Dock *dock, uint32_t serial, uint32_t width,
                           uint32_t height);

/* Called on pointer button events. x/y are in surface coordinates. */
void dock_handle_click(Dock *dock, int x, int y, uint32_t button);

/* Called on left-button release: finishes a drag-reorder or activates the
 * pressed item. */
void dock_handle_release(Dock *dock, int x, int y);

/* Called on pointer motion to update hover state. */
void dock_handle_motion(Dock *dock, int x, int y);

/* Called when pointer leaves the surface. */
void dock_handle_leave(Dock *dock);

/* Recompute item hitboxes from the current layout. */
void dock_layout(Dock *dock);

/* Advance hover-magnify / launch-bounce animations. Returns true when the
 * dock changed and needs to be redrawn. */
bool dock_tick(Dock *dock);

/* Trigger the launch bounce animation on an item. */
void dock_animate_launch(Dock *dock, WdDockItem *it);

/* Toggle the macOS-style dock edit mode (jiggle + remove badges). */
void dock_toggle_edit_mode(Dock *dock);

/* Draw a live preview of a built-in widget kind (used by settings). */
void dock_paint_widget_preview(cairo_t *cr, int kind, double x, double y,
                               double w, double h);

#endif
