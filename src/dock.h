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

/* A single entry shown on the dock (pinned app or running window). */
typedef struct {
    WdApp *app;            /* non-NULL if this is a pinned app */
    cairo_surface_t *icon; /* rendered icon surface */
    bool running;          /* has at least one matching toplevel */
    int x, y, w, h;        /* on-screen hitbox in surface coords */
} WdDockItem;

typedef struct {
    WaylandState *wl;
    WaydockConfig *cfg;
    WdIconTheme theme;
    WdToplevelState *toplevels;

    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer_surface;
    bool configured;
    int width, height;      /* buffer size in physical px */

    /* shm buffer */
    struct wl_buffer *buffer;
    void *shm_data;
    size_t shm_size;

    /* items */
    WdDockItem *items;
    int item_count;

    /* pointer focus */
    bool has_pointer;
    int hover_index;        /* -1 = none */

    bool dirty;             /* needs redraw */
} Dock;

/* Create the dock: build layer surface, load pinned apps and icons. */
bool dock_create(Dock *dock, WaylandState *wl, WaydockConfig *cfg,
                 WdToplevelState *toplevels);

/* Destroy the dock and free resources. */
void dock_destroy(Dock *dock);

/* Redraw the dock contents into the shm buffer and commit. */
void dock_render(Dock *dock);

/* Called when the layer surface receives a configure event. */
void dock_handle_configure(Dock *dock, uint32_t serial, uint32_t width,
                           uint32_t height);

/* Called on pointer button events. x/y are in surface coordinates. */
void dock_handle_click(Dock *dock, int x, int y, uint32_t button);

/* Called on pointer motion to update hover state. */
void dock_handle_motion(Dock *dock, int x, int y);

/* Called when pointer leaves the surface. */
void dock_handle_leave(Dock *dock);

/* Recompute item hitboxes from the current layout. */
void dock_layout(Dock *dock);

#endif
