#ifndef WAYDOCK_MENU_H
#define WAYDOCK_MENU_H

#include <stdbool.h>
#include <wayland-client.h>

#include "dock.h"
#include "toplevel.h"
#include "wayland.h"

/* Maximum number of windows shown in the selector menu. */
#define WD_MENU_MAX_ITEMS 16

/* Window selector popup: a small layer-shell surface listing the windows of
 * one application so the user can pick which one to focus. */
typedef struct WdMenu {
    WaylandState *wl;
    WaydockConfig *cfg;
    WdToplevelState *toplevels;

    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer_surface;
    bool configured;
    int width, height;      /* logical size */

    struct wl_buffer *buffer;
    void *shm_data;
    size_t shm_size;

    bool visible;
    bool has_pointer;
    int hover_index;        /* -1 = none */
    int pointer_x, pointer_y; /* last surface-local pointer position */

    char *app_id;           /* app whose windows are listed */
    WdToplevel *windows[WD_MENU_MAX_ITEMS];
    int window_count;

    /* Screen position of the anchor (dock icon), in output-local logical
     * coordinates. */
    int anchor_x, anchor_y;

    /* Called after the menu is closed (dock may want to redraw). */
    void (*on_close)(void *userdata);
    void *on_close_data;
} WdMenu;

/* Initialize the menu (creates the layer surface, initially hidden). */
bool menu_init(WdMenu *menu, WaylandState *wl, WaydockConfig *cfg,
               WdToplevelState *toplevels);

void menu_destroy(WdMenu *menu);

/* Show the window selector anchored at the given dock icon position.
 * `windows` are collected from the toplevel state for app_id. */
void menu_show(WdMenu *menu, const char *app_id, int anchor_x, int anchor_y);

void menu_hide(WdMenu *menu);

bool menu_is_visible(const WdMenu *menu);

/* Render + commit the menu surface. */
void menu_render(WdMenu *menu);

/* Pointer events (coordinates are surface-local logical pixels). */
void menu_handle_enter(WdMenu *menu, int x, int y);
void menu_handle_leave(WdMenu *menu);
void menu_handle_motion(WdMenu *menu, int x, int y);
/* Returns true if the click was consumed (on an item or to dismiss). */
bool menu_handle_click(WdMenu *menu, int x, int y, uint32_t button);

#endif
