#include "wayland.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include <xkbcommon/xkbcommon.h>

#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "wlr-foreign-toplevel-management-unstable-v1-client-protocol.h"
#include "xdg-output-unstable-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

/* ---------------- globals ---------------- */

/* Track wl_output global names (bound lazily after the registry roundtrip so
 * their initial mode/scale events are not lost). The manager advertises the
 * wl_output global before the compositor sends its properties, so we must
 * bind after roundtrip and then add listeners before any further roundtrip. */
typedef struct {
    uint32_t name;
    bool used;
} WdOutputName;

static WdOutputName output_names[32];
static int output_name_count = 0;

static void xdg_wm_base_ping(void *data, struct xdg_wm_base *wm_base,
                             uint32_t serial) {
    (void)data;
    xdg_wm_base_pong(wm_base, serial);
}

static const struct xdg_wm_base_listener xdg_wm_base_listener = {
    .ping = xdg_wm_base_ping,
};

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
        if (output_name_count < 32) {
            output_names[output_name_count].name = name;
            output_names[output_name_count].used = false;
            output_name_count++;
        }
    } else if (!strcmp(interface, zxdg_output_manager_v1_interface.name)) {
        wl->xdg_output_manager = wl_registry_bind(
            registry, name, &zxdg_output_manager_v1_interface, 3);
    } else if (!strcmp(interface, xdg_wm_base_interface.name)) {
        wl->xdg_wm_base =
            wl_registry_bind(registry, name, &xdg_wm_base_interface, 1);
        if (wl->xdg_wm_base)
            xdg_wm_base_add_listener(wl->xdg_wm_base, &xdg_wm_base_listener,
                                     wl);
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

/* Keyboard events: the settings dialog needs key text input for its entry
 * boxes. The compositor always delivers keymap before key events, so xkb
 * is ready by the time we receive a key. */
static void keyboard_keymap(void *data, struct wl_keyboard *kb,
                            uint32_t format, int fd, uint32_t size) {
    WaylandState *wl = data;
    (void)kb;
    if (format != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 || fd < 0) {
        close(fd);
        return;
    }
    char *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    close(fd);
    if (map == MAP_FAILED) return;

    if (!wl->xkb_ctx) wl->xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (wl->xkb_state) {
        xkb_state_unref(wl->xkb_state);
        wl->xkb_state = NULL;
    }
    struct xkb_keymap *km = wl->xkb_ctx
        ? xkb_keymap_new_from_string(wl->xkb_ctx, map, XKB_KEYMAP_FORMAT_TEXT_V1,
                                     XKB_KEYMAP_COMPILE_NO_FLAGS)
        : NULL;
    if (km) {
        wl->xkb_state = xkb_state_new(km);
        xkb_keymap_unref(km);
    }
    munmap(map, size);
}

static void keyboard_enter(void *data, struct wl_keyboard *kb, uint32_t serial,
                           struct wl_surface *surface, struct wl_array *keys) {
    (void)data; (void)kb; (void)serial; (void)surface; (void)keys;
}

static void keyboard_leave(void *data, struct wl_keyboard *kb, uint32_t serial,
                           struct wl_surface *surface) {
    (void)data; (void)kb; (void)serial; (void)surface;
}

static void keyboard_key(void *data, struct wl_keyboard *kb, uint32_t serial,
                         uint32_t time, uint32_t key, uint32_t state) {
    WaylandState *wl = data;
    (void)kb; (void)time;
    /* Hand the key to the settings dialog (the only keyboard consumer). */
    if (wl->key_sink) {
        wl->key_sink(wl->key_sink_data, key + 8, /* offset to linux keycode */
                     state == WL_KEYBOARD_KEY_STATE_PRESSED, serial);
    }
}

static void keyboard_modifiers(void *data, struct wl_keyboard *kb,
                               uint32_t serial, uint32_t mods_depressed,
                               uint32_t mods_latched, uint32_t mods_locked,
                               uint32_t group) {
    WaylandState *wl = data;
    (void)kb; (void)serial;
    if (wl->xkb_state) {
        xkb_state_update_mask(wl->xkb_state, mods_depressed, mods_latched,
                              mods_locked, 0, 0, group);
    }
}

static void keyboard_repeat_info(void *data, struct wl_keyboard *kb,
                                 int32_t rate, int32_t delay) {
    (void)data; (void)kb; (void)rate; (void)delay;
}

static const struct wl_keyboard_listener keyboard_listener = {
    .keymap = keyboard_keymap,
    .enter = keyboard_enter,
    .leave = keyboard_leave,
    .key = keyboard_key,
    .modifiers = keyboard_modifiers,
    .repeat_info = keyboard_repeat_info,
};

static void seat_capabilities(void *data, struct wl_seat *seat, uint32_t caps) {
    WaylandState *wl = data;
    if (caps & WL_SEAT_CAPABILITY_POINTER) {
        if (!wl->pointer) {
            wl->pointer = wl_seat_get_pointer(seat);
        }
    }
    if (caps & WL_SEAT_CAPABILITY_KEYBOARD) {
        if (!wl->keyboard) {
            wl->keyboard = wl_seat_get_keyboard(seat);
            if (wl->keyboard) {
                wl_keyboard_add_listener(wl->keyboard, &keyboard_listener, wl);
                /* Keymap arrives on the next roundtrip. */
                wl->needs_keyboard_roundtrip = true;
            }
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

/* ---------------- output ---------------- */

static void output_geometry(void *data, struct wl_output *output, int32_t x,
                            int32_t y, int32_t phys_w, int32_t phys_h,
                            int32_t subpixel, const char *make,
                            const char *model, int32_t transform) {
    (void)output; (void)x; (void)y; (void)phys_w; (void)phys_h;
    (void)subpixel; (void)make; (void)model; (void)transform;
    /* (void)data; */
    WdOutput *o = data;
    (void)o;
}

static void output_mode(void *data, struct wl_output *output, uint32_t flags,
                        int32_t width, int32_t height, int32_t refresh) {
    (void)output; (void)refresh;
    WdOutput *o = data;
    if (flags & WL_OUTPUT_MODE_CURRENT) {
        o->width = width;
        o->height = height;
        o->geometry_ready = true;
    }
}

static void output_done(void *data, struct wl_output *output) {
    (void)data; (void)output;
}

static void output_scale(void *data, struct wl_output *output, int32_t factor) {
    (void)output;
    WdOutput *o = data;
    o->scale = factor > 0 ? factor : 1;
}

static void output_name(void *data, struct wl_output *output, const char *name) {
    (void)output;
    WdOutput *o = data;
    free(o->name);
    o->name = name ? strdup(name) : NULL;
}

static void output_description(void *data, struct wl_output *output,
                               const char *description) {
    (void)output;
    WdOutput *o = data;
    free(o->description);
    o->description = description ? strdup(description) : NULL;
}

static const struct wl_output_listener output_listener = {
    .geometry = output_geometry,
    .mode = output_mode,
    .done = output_done,
    .scale = output_scale,
    .name = output_name,
    .description = output_description,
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
    WdOutput *out = data;
    out->logical_width = w;
    out->logical_height = h;
    out->geometry_ready = true;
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

/* ---------------- init/teardown ---------------- */

bool wayland_init(WaylandState *wl, const WaydockConfig *cfg) {
    memset(wl, 0, sizeof(*wl));
    wl->output_scale = 1;   /* back-compat default */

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
        if (wl->needs_keyboard_roundtrip) {
            wl_display_roundtrip(wl->display);
            wl->needs_keyboard_roundtrip = false;
        }
    }

    /* Bind every wl_output lazily (after the registry roundtrip) so each
     * output's initial mode/scale events reach its listener. The listener
     * userdata must point at a stable array element (no realloc after
     * binding), since events are delivered after all binds complete. */
    wl->outputs = calloc((size_t)output_name_count, sizeof(*wl->outputs));
    wl->output_count = output_name_count;
    for (int i = 0; i < output_name_count; i++) {
        WdOutput *o = &wl->outputs[i];
        o->output = wl_registry_bind(wl->registry, output_names[i].name,
                                     &wl_output_interface, 4);
        o->scale = 1;
        wl_output_add_listener(o->output, &output_listener, o);
        output_names[i].used = true;
    }
    if (wl->output_count > 0) {
        wl_display_roundtrip(wl->display);
    }

    /* xdg-output for logical geometry, per output. */
    for (int i = 0; i < wl->output_count; i++) {
        WdOutput *out = &wl->outputs[i];
        if (wl->xdg_output_manager) {
            out->xdg_output = zxdg_output_manager_v1_get_xdg_output(
                wl->xdg_output_manager, out->output);
            zxdg_output_v1_add_listener(out->xdg_output, &xdg_output_listener, out);
        }
    }
    if (wl->output_count > 0 && wl->xdg_output_manager) {
        wl_display_roundtrip(wl->display);
    }

    /* Choose the focused/default output: the one named in config, else the
     * first output. */
    WdOutput *primary = wl->output_count > 0 ? &wl->outputs[0] : NULL;
    if (cfg->output && *cfg->output && wl->output_count > 0) {
        for (int i = 0; i < wl->output_count; i++) {
            WdOutput *o = &wl->outputs[i];
            const char *nm = o->name ? o->name : (o->description ? o->description : NULL);
            if (nm && !strcmp(nm, cfg->output)) {
                primary = o;
                break;
            }
        }
    }
    wl->focused = primary;

    /* Back-compat single-output fields. */
    if (wl->output_count > 0) {
        WdOutput *o = primary ? primary : &wl->outputs[0];
        wl->output_scale = o->scale;
        wl->output_width = o->width;
        wl->output_height = o->height;
        wl->output_width_logical = o->logical_width;
        wl->output_height_logical = o->logical_height;
    }

    return true;
}

void wayland_destroy(WaylandState *wl) {
    for (int i = 0; i < wl->output_count; i++) {
        WdOutput *o = &wl->outputs[i];
        if (o->xdg_output) zxdg_output_v1_destroy(o->xdg_output);
        if (o->output) wl_output_destroy(o->output);
        free(o->name);
        free(o->description);
    }
    free(wl->outputs);
    wl->outputs = NULL;
    wl->output_count = 0;
    wl->focused = NULL;

    if (wl->xdg_output_manager) zxdg_output_manager_v1_destroy(wl->xdg_output_manager);
    if (wl->xdg_wm_base) xdg_wm_base_destroy(wl->xdg_wm_base);
    if (wl->xkb_state) xkb_state_unref(wl->xkb_state);
    if (wl->xkb_ctx) xkb_context_unref(wl->xkb_ctx);
    if (wl->keyboard) wl_keyboard_destroy(wl->keyboard);
    if (wl->pointer) wl_pointer_destroy(wl->pointer);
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
    struct wl_output *out = wl->focused ? wl->focused->output : NULL;
    if (!out && wl->output_count > 0) out = wl->outputs[0].output;
    return zwlr_layer_shell_v1_get_layer_surface(
        wl->layer_shell, surface, out, wayland_layer_value(WD_LAYER_TOP),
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
