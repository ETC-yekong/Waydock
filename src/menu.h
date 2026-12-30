#ifndef WAYDOCK_MENU_H
#define WAYDOCK_MENU_H

#include <stdbool.h>
#include <wayland-client.h>

#include "dock.h"
#include "details.h"
#include "toplevel.h"
#include "wayland.h"

/* Maximum number of windows shown in the selector menu. */
#define WD_MENU_MAX_ITEMS 16

/* Maximum number of entries in the right-click context menu. */
#define WD_CTX_MAX_ITEMS 12

/* Context-menu action kinds. The `ctx_action` enum plus a small payload
 * (the app under the cursor) lets main.c react after the menu closes. */
typedef enum {
    WD_CTX_LAUNCH = 1,   /* launch the app */
    WD_CTX_CLOSE_ALL,    /* close all windows of this app */
    WD_CTX_PIN,          /* pin the app to the dock */
    WD_CTX_UNPIN,        /* unpin the app from the dock */
    WD_CTX_SETTINGS,     /* open the settings GUI */
    WD_CTX_QUIT,         /* quit waydock */
    WD_CTX_DIV_DELETE,   /* remove this divider item */
    WD_CTX_DIV_ADD_BEFORE, /* insert a divider before the item */
    WD_CTX_DIV_ADD_AFTER,  /* insert a divider after the item */
    WD_CTX_DIV_ADD_END,    /* append a divider at the end of the dock */
    WD_CTX_OPEN_TRASH,     /* open the desktop trash */
    WD_CTX_DOCK_EDIT,      /* toggle dock edit mode */
    WD_CTX_ITEM_REMOVE,    /* remove this layout item (widget/launcher/...) */
    WD_CTX_ADD_WIDGET,     /* open settings on the widgets page */
    WD_CTX_OPEN_RELEASE,   /* open the latest GitHub release page */
    WD_CTX_OPEN_DOWNLOADS, /* open the downloads folder */
} WdCtxAction;

/* A single context-menu entry. */
typedef struct {
    const char *label;    /* display text */
    WdCtxAction action;   /* action kind */
    bool enabled;         /* false = greyed out */
} WdCtxItem;

/* Window selector popup: a small layer-shell surface listing the windows of
 * one application so the user can pick which one to focus. The same surface
 * machinery (overlay layer, double anchor + margins) also serves the
 * right-click context menu: when `ctx_count > 0` the list is rendered from
 * `ctx_items` instead of `windows`. */
typedef struct WdMenu {
    WaylandState *wl;
    WaydockConfig *cfg;
    WdToplevelState *toplevels;

    WdOutput *output;       /* monitor the popup is shown on */

    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer_surface;
    bool configured;
    int width, height;      /* logical size */

    struct wl_buffer *buffer;
    void *shm_data;
    size_t shm_size;

    /* Fullscreen transparent click-catcher shown underneath the popup so a
     * click anywhere outside the menu (desktop, other windows, dock) dismisses
     * it. */
    struct wl_surface *dismiss_surface;
    struct zwlr_layer_surface_v1 *dismiss_layer_surface;
    struct wl_buffer *dismiss_buffer;
    void *dismiss_shm;
    size_t dismiss_shm_size;
    int dismiss_w, dismiss_h;
    bool dismiss_configured;

    bool visible;
    bool has_pointer;
    int hover_index;        /* -1 = none */
    int pointer_x, pointer_y; /* last surface-local pointer position */

    char *app_id;           /* app whose windows are listed */
    cairo_surface_t *app_icon; /* preview icon for the window selector */
    WdToplevel *windows[WD_MENU_MAX_ITEMS];
    int window_count;

    /* Context menu (when ctx_count > 0). */
    WdCtxItem ctx_items[WD_CTX_MAX_ITEMS];
    int ctx_count;
    void *ctx_cookie;       /* opaque payload passed back on selection */

    /* Click-through widget detail (system monitor / clock / trash /
     * downloads). Takes over the popup when detail_active is true. */
    WdDetail detail;
    bool detail_active;
    bool detail_footer_hover;

    /* Context-menu selection callback. Called after menu_hide() when an
     * entry was chosen (act != 0), with the cookie from menu_show_context. */
    void (*ctx_cb)(void *userdata, WdCtxAction act, void *cookie);
    void *ctx_cb_userdata;

    /* Screen position of the anchor (dock icon), in output-local logical
     * coordinates. */
    int anchor_x, anchor_y;

    /* Called after the menu is closed (dock may want to redraw). */
    void (*on_close)(void *userdata);
    void *on_close_data;
} WdMenu;

/* Initialize the menu (creates the layer surface, initially hidden).
 * `output` selects the monitor the popup will be shown on; NULL = default. */
bool menu_init(WdMenu *menu, WaylandState *wl, WaydockConfig *cfg,
               WdToplevelState *toplevels, WdOutput *output);

void menu_destroy(WdMenu *menu);

/* Show the window selector anchored at the given dock icon position.
 * `windows` are collected from the toplevel state for app_id. */
void menu_show(WdMenu *menu, const char *app_id, int anchor_x, int anchor_y);

/* Show the click-through detail panel for a built-in dock widget. */
void menu_show_widget_detail(WdMenu *menu, int widget_kind, int anchor_x,
                             int anchor_y);

void menu_hide(WdMenu *menu);

bool menu_is_visible(const WdMenu *menu);

/* Show the right-click context menu at the given anchor position (output
 * coordinates) with `count` entries from `items`. `cookie` is stored in
 * ctx_cookie and passed back through on_ctx_select. */
void menu_show_context(WdMenu *menu, int anchor_x, int anchor_y,
                       const WdCtxItem *items, int count, void *cookie);

/* Context-menu selection callback (may be NULL). The menu is hidden before
 * this fires. */
void menu_set_ctx_cb(WdMenu *menu, void (*cb)(void *userdata, WdCtxAction act,
                                              void *cookie),
                     void *userdata);

/* Render + commit the menu surface. */
void menu_render(WdMenu *menu);

/* Pointer events (coordinates are surface-local logical pixels). */
void menu_handle_enter(WdMenu *menu, int x, int y);
void menu_handle_leave(WdMenu *menu);
void menu_handle_motion(WdMenu *menu, int x, int y);
/* Returns true if the click was consumed (on an item or to dismiss). */
bool menu_handle_click(WdMenu *menu, int x, int y, uint32_t button);

#endif
