#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "config.h"
#include "dock.h"
#include "toplevel.h"
#include "wayland.h"

#ifndef WAYDOCK_VERSION
#define WAYDOCK_VERSION "unknown"
#endif

/* Set by signal handlers to request graceful shutdown. */
static volatile sig_atomic_t g_running = 1;

static void on_signal(int sig) {
    (void)sig;
    g_running = 0;
}

/* ---------------- pointer handling ---------------- */

static void pointer_enter(void *data, struct wl_pointer *pointer,
                          uint32_t serial, struct wl_surface *surface,
                          wl_fixed_t sx, wl_fixed_t sy) {
    (void)pointer; (void)serial; (void)surface;
    Dock *dock = data;
    dock->wl->last_serial = serial;
    dock->wl->pointer_inside_dock = true;
    dock->has_pointer = true;
    dock_handle_motion(dock, wl_fixed_to_int(sx), wl_fixed_to_int(sy));
}

static void pointer_leave(void *data, struct wl_pointer *pointer,
                          uint32_t serial, struct wl_surface *surface) {
    (void)pointer; (void)serial; (void)surface;
    Dock *dock = data;
    dock->wl->pointer_inside_dock = false;
    dock->has_pointer = false;
    dock_handle_leave(dock);
}

static void pointer_motion(void *data, struct wl_pointer *pointer,
                           uint32_t time, wl_fixed_t sx, wl_fixed_t sy) {
    (void)pointer; (void)time;
    Dock *dock = data;
    dock->wl->pointer_x = wl_fixed_to_int(sx);
    dock->wl->pointer_y = wl_fixed_to_int(sy);
    dock_handle_motion(dock, dock->wl->pointer_x, dock->wl->pointer_y);
}

static void pointer_button(void *data, struct wl_pointer *pointer,
                           uint32_t serial, uint32_t time, uint32_t button,
                           uint32_t state) {
    (void)pointer; (void)time;
    Dock *dock = data;
    dock->wl->last_serial = serial;
    dock->wl->last_button = button;
    if (state == WL_POINTER_BUTTON_STATE_PRESSED) {
        dock_handle_click(dock, dock->wl->pointer_x, dock->wl->pointer_y,
                          button);
    }
}

static void pointer_axis(void *data, struct wl_pointer *pointer,
                         uint32_t time, uint32_t axis, wl_fixed_t value) {
    (void)data; (void)pointer; (void)time; (void)axis; (void)value;
}

/* wl_pointer version 5+ events. libwayland aborts if a listener callback is
 * NULL when the compositor sends one of these, so provide no-op handlers. */
static void pointer_frame(void *data, struct wl_pointer *pointer) {
    (void)data; (void)pointer;
}

static void pointer_axis_source(void *data, struct wl_pointer *pointer,
                                uint32_t axis_source) {
    (void)data; (void)pointer; (void)axis_source;
}

static void pointer_axis_stop(void *data, struct wl_pointer *pointer,
                              uint32_t time, uint32_t axis) {
    (void)data; (void)pointer; (void)time; (void)axis;
}

static void pointer_axis_discrete(void *data, struct wl_pointer *pointer,
                                  uint32_t axis, int32_t discrete) {
    (void)data; (void)pointer; (void)axis; (void)discrete;
}

static void pointer_axis_value120(void *data, struct wl_pointer *pointer,
                                  uint32_t axis, int32_t value120) {
    (void)data; (void)pointer; (void)axis; (void)value120;
}

static void pointer_axis_relative_direction(void *data,
                                            struct wl_pointer *pointer,
                                            uint32_t axis,
                                            uint32_t direction) {
    (void)data; (void)pointer; (void)axis; (void)direction;
}

static const struct wl_pointer_listener pointer_listener = {
    .enter = pointer_enter,
    .leave = pointer_leave,
    .motion = pointer_motion,
    .button = pointer_button,
    .axis = pointer_axis,
    .frame = pointer_frame,
    .axis_source = pointer_axis_source,
    .axis_stop = pointer_axis_stop,
    .axis_discrete = pointer_axis_discrete,
    .axis_value120 = pointer_axis_value120,
    .axis_relative_direction = pointer_axis_relative_direction,
};

/* Called when a toplevel changes; rebuild the item list and redraw. */
static void on_toplevel_change(void *data) {
    Dock *dock = data;
    dock_rebuild_items(dock);
    dock->dirty = true;
}

/* ---------------- main ---------------- */

static void print_usage(const char *prog) {
    printf("waydock %s - a minimal Wayland dock\n", WAYDOCK_VERSION);
    printf("usage: %s [-c CONFIG] [-h] [-v]\n", prog);
    printf("  -c CONFIG  path to config file (default: XDG config)\n");
    printf("  -h         show this help\n");
    printf("  -v         show version\n");
}

int main(int argc, char **argv) {
    const char *config_path = NULL;
    int opt;
    while ((opt = getopt(argc, argv, "c:hv")) != -1) {
        switch (opt) {
        case 'c': config_path = optarg; break;
        case 'h': print_usage(argv[0]); return 0;
        case 'v': printf("waydock %s\n", WAYDOCK_VERSION); return 0;
        default: print_usage(argv[0]); return 1;
        }
    }

    WaydockConfig cfg;
    config_set_defaults(&cfg);
    const char *err = NULL;
    bool loaded = config_path ? config_load(&cfg, config_path, &err)
                              : config_load_default(&cfg, &err);
    if (!loaded) {
        if (err) fprintf(stderr, "waydock: %s; using defaults\n", err);
        else fprintf(stderr, "waydock: no config found; using defaults\n");
    }

    WaylandState wl;
    if (!wayland_init(&wl, &cfg)) {
        config_free(&cfg);
        return 1;
    }

    WdToplevelState toplevels;
    struct zwlr_foreign_toplevel_manager_v1 *tl_mgr =
        wayland_bind_toplevel_manager(&wl);
    if (tl_mgr) {
        toplevel_init(&toplevels, tl_mgr, wl.seat);
        /* Roundtrip so the compositor delivers the initial list of running
         * windows before we build the dock items. */
        wl_display_roundtrip(wl.display);
    } else {
        memset(&toplevels, 0, sizeof(toplevels));
        fprintf(stderr, "waydock: compositor lacks foreign-toplevel; "
                        "running-window indicators disabled\n");
    }

    Dock dock;
    if (!dock_create(&dock, &wl, &cfg, &toplevels)) {
        config_free(&cfg);
        wayland_destroy(&wl);
        return 1;
    }

    toplevel_set_change_cb(&toplevels, on_toplevel_change, &dock);

    if (wl.pointer) {
        wl_pointer_add_listener(wl.pointer, &pointer_listener, &dock);
    }

    /* Graceful shutdown on SIGINT/SIGTERM. */
    struct sigaction sa = {0};
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    /* Main loop: poll the display fd so the signal flag is honored promptly. */
    int wlfd = wl_display_get_fd(wl.display);
    while (g_running) {
        /* Flush any pending requests and read pending events. */
        while (wl_display_prepare_read(wl.display) != 0) {
            wl_display_dispatch_pending(wl.display);
            if (!g_running) break;
        }
        if (!g_running) break;
        wl_display_flush(wl.display);

        struct pollfd pfd = {.fd = wlfd, .events = POLLIN};
        int pr = poll(&pfd, 1, 200); /* 200 ms timeout to re-check g_running */
        if (pr < 0) {
            if (errno == EINTR) {
                wl_display_cancel_read(wl.display);
                continue;
            }
            break;
        }
        if (pr == 0) {
            wl_display_cancel_read(wl.display);
        } else {
            wl_display_read_events(wl.display);
        }
        wl_display_dispatch_pending(wl.display);

        /* Redraw if toplevel state changed (e.g. window opened/closed). */
        if (dock.dirty) {
            dock_render(&dock);
            dock.dirty = false;
        }
    }

    dock_destroy(&dock);
    toplevel_destroy(&toplevels);
    wayland_destroy(&wl);
    config_free(&cfg);
    return 0;
}
