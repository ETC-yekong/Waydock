#ifndef WAYDOCK_WAYLAND_H
#define WAYDOCK_WAYLAND_H

#include <stdbool.h>
#include <stdint.h>
#include <wayland-client.h>

#include "config.h"

struct zwlr_layer_shell_v1;
struct zwlr_layer_surface_v1;
struct zwlr_foreign_toplevel_manager_v1;
struct wl_seat;
struct wl_pointer;
struct wl_keyboard;
struct wl_output;
struct zxdg_output_manager_v1;
struct zxdg_output_v1;
struct xdg_wm_base;
struct xkb_context;
struct xkb_state;

/* A single output (monitor) and its geometry. */
typedef struct {
    struct wl_output *output;
    struct zxdg_output_v1 *xdg_output;
    char *name;               /* wl_output.name (may be NULL) */
    char *description;        /* wl_output.description (may be NULL) */
    int scale;                /* wl_output integer scale, >= 1 */
    int width, height;        /* physical px (from mode) */
    int logical_width, logical_height; /* logical px (from xdg-output) */
    bool geometry_ready;      /* mode + scale + xdg size all received */
} WdOutput;

/* Global Wayland state and relevant globals. */
typedef struct {
    struct wl_display *display;
    struct wl_registry *registry;

    struct wl_compositor *compositor;
    struct wl_shm *shm;
    struct zwlr_layer_shell_v1 *layer_shell;
    struct zwlr_foreign_toplevel_manager_v1 *toplevel_manager;
    struct wl_seat *seat;
    struct zxdg_output_manager_v1 *xdg_output_manager;
    struct xdg_wm_base *xdg_wm_base;

    /* All outputs. Each is created with its own wl_output and (when the
     * compositor provides xdg-output) its logical geometry. */
    WdOutput *outputs;
    int output_count;
    WdOutput *focused;        /* output under the pointer, else outputs[0] */

    struct wl_pointer *pointer;

    /* Keyboard (used by the settings dialog for typing slider values).
     * xkb_state is built from the keymap the compositor sends; keyboard_serial
     * latches to the value in the last keymap/key/serial event, all delivered
     * in order from the single wl_keyboard listener. */
    struct wl_keyboard *keyboard;
    struct xkb_context *xkb_ctx;
    struct xkb_state *xkb_state;

    /* Optional keyboard-event sink (used by the settings dialog). Called
     * with the linux keycode for the key, whether it is pressed, and the
     * serial from the key event. NULL = ignore keyboard. */
    void (*key_sink)(void *data, uint32_t keycode, bool pressed,
                     uint32_t serial);
    void *key_sink_data;
    bool needs_keyboard_roundtrip;

    /* foreign-toplevel manager global name (bound lazily to avoid losing
     * initial events during init roundtrips). */
    uint32_t toplevel_manager_name;
    bool has_toplevel_manager_name;

    /* Last pointer button press position & serial (for activation). */
    uint32_t last_serial;
    uint32_t last_button;
    int pointer_x, pointer_y;
    bool pointer_inside_dock;

    /* Deprecated single-output info, kept for back-compat while callers
     * migrate to looking up outputs dynamically. */
    int output_scale;
    int output_width;   /* physical pixels */
    int output_height;
    int output_width_logical;
    int output_height_logical;
} WaylandState;

/* Connect to the Wayland display and bind globals. Returns true on success. */
bool wayland_init(WaylandState *wl, const WaydockConfig *cfg);

/* Destroy everything and disconnect. */
void wayland_destroy(WaylandState *wl);

/* Roundtrip until the compositor has acked our requests. */
void wayland_roundtrip(WaylandState *wl);

/* Create a layer surface for the dock. Returns NULL on failure. */
struct zwlr_layer_surface_v1 *wayland_create_layer_surface(
    WaylandState *wl, struct wl_surface *surface);

/* Return the layer-shell enum value for a config layer. */
uint32_t wayland_layer_value(WdLayer layer);

/* Return the anchor bitmask for a config position + alignment. */
uint32_t wayland_anchor_value(WdPosition pos, WdAlignment align);

/* Bind the foreign-toplevel manager (which was deferred during init) and
 * return it. The caller must add its listener and roundtrip immediately.
 * Returns NULL if unavailable. */
struct zwlr_foreign_toplevel_manager_v1 *wayland_bind_toplevel_manager(
    WaylandState *wl);

/* Rebind the foreign-toplevel manager so its initial window list can be
 * received by a freshly-registered listener. Returns the new manager object
 * (owned by WaylandState), or NULL if unavailable. */
struct zwlr_foreign_toplevel_manager_v1 *wayland_rebind_toplevel_manager(
    WaylandState *wl);

#endif
