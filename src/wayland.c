#include "wayland.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "wlr-foreign-toplevel-management-unstable-v1-client-protocol.h"
#include "xdg-output-unstable-v1-client-protocol.h"

/* ---------------- globals ---------------- */

static void registry_global(void *data, struct wl_registry *registry,
                            uint32_t name, const char *interface,
                            uint32_t version) {
    WaylandState *wl = data;
    (void)registry;
    (void)version;

    if (!strcmp(interface, wl_compositor_interface.name)) {
        wl->compositor =
            wl_registry_bind(registry, name, &wl_compositor_interface, 4);
    } else if (!strcmp(interface, wl_shm_interface.name)) {
        wl->shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
    } else if (!strcmp(interface, zwlr_layer_shell_v1_interface.name)) {
        wl->layer_shell = wl_registry_bind(
            registry, name, &zwlr_layer_shell_v1_interface, 4);
    } else if (!strcmp(interface,
                       zwlr_foreign_toplevel_manager_v1_interface.name)) {
        /* Defer binding: bind lazily after all init roundtrips, so the
         * manager's initial toplevel list is not lost. */
        wl->toplevel_manager_name = name;
        wl->has_toplevel_manager_name = true;
    } else if (!strcmp(interface, wl_seat_interface.name)) {
        wl->seat = wl_registry_bind(registry, name, &wl_seat_interface, 5);
    } else if (!strcmp(interface, wl_output_interface.name)) {
        /* Defer binding: bind lazily after the registry roundtrip so the
         * output's initial mode/scale events are not lost. */
        if (!wl->has_output_name) {
            wl->output_name = name;
            wl->has_output_name = true;
        }
    } else if (!strcmp(interface, zxdg_output_manager_v1_interface.name)) {
        wl->xdg_output_manager = wl_registry_bind(
            registry, name, &zxdg_output_manager_v1_interface, 3);
    }
}

static void registry_global_remove(void *data, struct wl_registry *registry,
                                   uint32_t name) {
    (void)data; (void)registry; (void)name;
}

static const struct wl_registry_listener registry_listener = {
    .global = registry_global,
    .global_remove = registry_global_remove,
};

/* ---------------- seat ---------------- */

static void seat_capabilities(void *data, struct wl_seat *seat, uint32_t caps) {
    WaylandState *wl = data;
    if (caps & WL_SEAT_CAPABILITY_POINTER) {
        if (!wl->pointer) {
            wl->pointer = wl_seat_get_pointer(seat);
        }
    }
}

static void seat_name(void *data, struct wl_seat *seat, const char *name) {
    (void)data; (void)seat; (void)name;
}

static const struct wl_seat_listener seat_listener = {
    .capabilities = seat_capabilities,
    .name = seat_name,
};

/* ---------------- xdg-output ---------------- */

static void xdg_output_logical_position(void *data,
                                        struct zxdg_output_v1 *o,
                                        int32_t x, int32_t y) {
    (void)data; (void)o; (void)x; (void)y;
}

static void xdg_output_logical_size(void *data, struct zxdg_output_v1 *o,
                                    int32_t w, int32_t h) {
    (void)o;
    WaylandState *wl = data;
    wl->output_width_logical = w;
    wl->output_height_logical = h;
}

static void xdg_output_done(void *data, struct zxdg_output_v1 *o) {
    (void)data; (void)o;
}

static void xdg_output_name(void *data, struct zxdg_output_v1 *o,
                            const char *name) {
    (void)data; (void)o; (void)name;
}

static void xdg_output_description(void *data, struct zxdg_output_v1 *o,
                                   const char *description) {
    (void)data; (void)o; (void)description;
}

static const struct zxdg_output_v1_listener xdg_output_listener = {
    .logical_position = xdg_output_logical_position,
    .logical_size = xdg_output_logical_size,
    .done = xdg_output_done,
    .name = xdg_output_name,
    .description = xdg_output_description,
};

/* ---------------- output ---------------- */

static void output_geometry(void *data, struct wl_output *output, int32_t x,
                            int32_t y, int32_t phys_w, int32_t phys_h,
                            int32_t subpixel, const char *make,
                            const char *model, int32_t transform) {
    (void)data; (void)output; (void)x; (void)y; (void)phys_w; (void)phys_h;
    (void)subpixel; (void)make; (void)model; (void)transform;
}

static void output_mode(void *data, struct wl_output *output, uint32_t flags,
                        int32_t width, int32_t height, int32_t refresh) {
    (void)output; (void)refresh;
    WaylandState *wl = data;
    if (flags & WL_OUTPUT_MODE_CURRENT) {
        wl->output_width = width;
        wl->output_height = height;
    }
}

static void output_done(void *data, struct wl_output *output) {
    (void)data; (void)output;
}

static void output_scale(void *data, struct wl_output *output, int32_t factor) {
    (void)output;
    WaylandState *wl = data;
    wl->output_scale = factor;
}

static void output_name(void *data, struct wl_output *output, const char *name) {
    (void)data; (void)output; (void)name;
}

static void output_description(void *data, struct wl_output *output,
                               const char *description) {
    (void)data; (void)output; (void)description;
}

static const struct wl_output_listener output_listener = {
    .geometry = output_geometry,
    .mode = output_mode,
    .done = output_done,
    .scale = output_scale,
    .name = output_name,
    .description = output_description,
};

/* ---------------- init/teardown ---------------- */

bool wayland_init(WaylandState *wl, const WaydockConfig *cfg) {
    memset(wl, 0, sizeof(*wl));
    wl->output_scale = 1;

    wl->display = wl_display_connect(NULL);
    if (!wl->display) {
        fprintf(stderr, "waydock: failed to connect to Wayland display\n");
        return false;
    }

    wl->registry = wl_display_get_registry(wl->display);
    wl_registry_add_listener(wl->registry, &registry_listener, wl);
    wl_display_roundtrip(wl->display);

    if (!wl->compositor || !wl->shm || !wl->layer_shell) {
        fprintf(stderr, "waydock: compositor missing required globals "
                        "(compositor/shm/layer-shell)\n");
        return false;
    }

    if (wl->seat) {
        wl_seat_add_listener(wl->seat, &seat_listener, wl);
        wl_display_roundtrip(wl->display);
    }

    /* Bind the output lazily (after the registry roundtrip) so its initial
     * mode/scale events reach the listener. */
    if (wl->has_output_name && !wl->output) {
        wl->output = wl_registry_bind(wl->registry, wl->output_name,
                                      &wl_output_interface, 4);
    }
    if (wl->output) {
        wl_output_add_listener(wl->output, &output_listener, wl);
        wl_display_roundtrip(wl->display);
    }

    if (wl->xdg_output_manager && wl->output) {
        wl->xdg_output = zxdg_output_manager_v1_get_xdg_output(
            wl->xdg_output_manager, wl->output);
        zxdg_output_v1_add_listener(wl->xdg_output, &xdg_output_listener, wl);
        wl_display_roundtrip(wl->display);
    }

    /* pick output by name if requested */
    if (cfg->output && *cfg->output) {
        /* Note: output-by-name selection needs a registry scan of all
         * wl_outputs; for now we use the first output. A full implementation
         * would track all outputs. */
        (void)0;
    }

    return true;
}

void wayland_destroy(WaylandState *wl) {
    if (wl->xdg_output) zxdg_output_v1_destroy(wl->xdg_output);
    if (wl->xdg_output_manager) zxdg_output_manager_v1_destroy(wl->xdg_output_manager);
    if (wl->pointer) wl_pointer_destroy(wl->pointer);
    if (wl->output) wl_output_destroy(wl->output);
    if (wl->seat) wl_seat_destroy(wl->seat);
    if (wl->toplevel_manager)
        zwlr_foreign_toplevel_manager_v1_destroy(wl->toplevel_manager);
    if (wl->layer_shell) zwlr_layer_shell_v1_destroy(wl->layer_shell);
    if (wl->shm) wl_shm_destroy(wl->shm);
    if (wl->compositor) wl_compositor_destroy(wl->compositor);
    if (wl->registry) wl_registry_destroy(wl->registry);
    if (wl->display) wl_display_disconnect(wl->display);
    memset(wl, 0, sizeof(*wl));
}

void wayland_roundtrip(WaylandState *wl) {
    wl_display_roundtrip(wl->display);
}

struct zwlr_layer_surface_v1 *wayland_create_layer_surface(
    WaylandState *wl, struct wl_surface *surface) {
    return zwlr_layer_shell_v1_get_layer_surface(
        wl->layer_shell, surface, wl->output, wayland_layer_value(WD_LAYER_TOP),
        "waydock");
}

uint32_t wayland_layer_value(WdLayer layer) {
    switch (layer) {
    case WD_LAYER_BOTTOM: return ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM;
    case WD_LAYER_OVERLAY: return ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY;
    case WD_LAYER_TOP:
    default: return ZWLR_LAYER_SHELL_V1_LAYER_TOP;
    }
}

uint32_t wayland_anchor_value(WdPosition pos, WdAlignment align) {
    switch (pos) {
    case WD_POS_TOP:
        if (align == WD_ALIGN_START)
            return ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                   ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
        if (align == WD_ALIGN_END)
            return ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                   ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
        return ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP; /* centered */
    case WD_POS_LEFT:
        if (align == WD_ALIGN_START)
            return ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                   ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP;
        if (align == WD_ALIGN_END)
            return ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT |
                   ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM;
        return ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT; /* centered */
    case WD_POS_RIGHT:
        if (align == WD_ALIGN_START)
            return ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT |
                   ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP;
        if (align == WD_ALIGN_END)
            return ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT |
                   ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM;
        return ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT; /* centered */
    case WD_POS_BOTTOM:
    default:
        if (align == WD_ALIGN_START)
            return ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                   ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
        if (align == WD_ALIGN_END)
            return ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                   ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
        return ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM; /* centered */
    }
}

struct zwlr_foreign_toplevel_manager_v1 *wayland_bind_toplevel_manager(
    WaylandState *wl) {
    if (!wl->has_toplevel_manager_name) return NULL;
    if (wl->toplevel_manager) return wl->toplevel_manager;

    wl->toplevel_manager = wl_registry_bind(
        wl->registry, wl->toplevel_manager_name,
        &zwlr_foreign_toplevel_manager_v1_interface, 3);
    return wl->toplevel_manager;
}
