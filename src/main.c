#include <errno.h>
#include <glib.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "config.h"
#include "dock.h"
#include "menu.h"
#include "settings.h"
#include "update.h"
#include "toplevel.h"
#include "wayland.h"

#include <sys/stat.h>

#ifndef WAYDOCK_VERSION
#define WAYDOCK_VERSION "unknown"
#endif

/* Set by signal handlers to request graceful shutdown. */
static volatile sig_atomic_t g_running = 1;

/* Surfaces for pointer event routing. */
#define WD_MAX_OUTPUTS 16
static Dock g_docks[WD_MAX_OUTPUTS];
static int g_dock_count = 0;
static bool g_dock_initialized[WD_MAX_OUTPUTS];
static WdMenu *g_menu = NULL;
static WdSettings *g_settings = NULL;

/* The dock that currently has pointer focus (for event routing). */
static Dock *g_dock = NULL;

/* Current live configuration (heap-allocated so hot reload can swap it). */
static WaydockConfig *g_cfg = NULL;

/* True while the settings dialog shows a live preview of its draft config on
 * the docks (not yet applied/persisted). */
static bool g_previewing = false;

/* True while any dock is animating (hover magnify / launch bounce); shortens
 * the main-loop poll timeout so animations run at ~60 fps. */
static bool g_animating = false;

/* Config file we watch for changes (NULL = never / display-socket default). */
static const char *g_config_path = NULL;
static struct timespec g_config_mtime = {0};

static void cfg_update_mtime(void) {
    if (!g_config_path) return;
    struct stat st;
    if (stat(g_config_path, &st) == 0) g_config_mtime = st.st_mtim;
}

static bool cfg_changed(void) {
    if (!g_config_path) return false;
    struct stat st;
    if (stat(g_config_path, &st) != 0) return false;
    return st.st_mtim.tv_sec != g_config_mtime.tv_sec ||
           st.st_mtim.tv_nsec != g_config_mtime.tv_nsec;
}

/* Hot reload: parse the config file into a fresh config and, on success,
 * swap it in and refresh every dock. On failure the old config stays. */
static void cfg_hot_reload(void) {
    const char *err = NULL;
    WaydockConfig *fresh = calloc(1, sizeof(*fresh));
    config_set_defaults(fresh);
    bool loaded = g_config_path ? config_load(fresh, g_config_path, &err)
                                : config_load_default(fresh, &err);
    if (!loaded) {
        fprintf(stderr, "waydock: reload failed (%s); keeping current "
                        "config\n", err ? err : "unknown error");
        config_free(fresh);
        return;
    }

    /* The menu holds pointers into the toplevel list, which does not change;
     * but it caches cfg too, so refresh it. Pointers into the old cfg values
     * (e.g. position) are only read transiently, so swapping is safe. */
    WaydockConfig *old = g_cfg;
    if (fresh->pinned_count > 0) fresh->show_pinned = true;
    g_cfg = fresh;

    for (int i = 0; i < g_dock_count; i++) {
        dock_reload(&g_docks[i], fresh);
        g_docks[i].dirty = true;
    }
    if (g_menu) {
        if (menu_is_visible(g_menu)) menu_hide(g_menu);
        g_menu->cfg = fresh;
    }
    if (g_settings) {
        /* A hot reload may clobber values the dialog is mid-edit on; if the
         * dialog is open, keep its view of the config but re-point the cfg
         * pointer so edits apply to the new config. */
        settings_refresh_cfg(g_settings, fresh);
        g_previewing = false; /* docks were just reloaded with `fresh` */
    }
    cfg_update_mtime();
    config_free(old);
    fprintf(stderr, "waydock: config reloaded\n");
}

/* ---- right-click context menu actions ---- */

/* Persist the current cfg to the watched config file, then re-arm the mtime
 * so the main loop's change detector does not immediately reload. */
static char g_cfg_path_buf[1024];

/* Open a URL in the default browser (update / release links). */
static bool open_url_default(const char *url) {
    if (!url || !*url) return false;
    char *q = g_shell_quote(url);
    char *cmd = g_strdup_printf("xdg-open %s", q);
    bool ok = app_launch_command(cmd);
    g_free(cmd);
    if (!ok) {
        cmd = g_strdup_printf("gio open %s", q);
        ok = app_launch_command(cmd);
        g_free(cmd);
    }
    g_free(q);
    return ok;
}

static void notify_update_available(void) {
    const char *ver = update_latest_version();
    const char *url = update_latest_url();
    if (!ver) return;
    char msg[512];
    snprintf(msg, sizeof(msg), "当前版本 %s，发现新版本 %s。%s",
             WAYDOCK_VERSION, ver, url ? url : "");
    char *qt = g_shell_quote("Waydock 有新版本");
    char *qm = g_shell_quote(msg);
    char *cmd = g_strdup_printf(
        "notify-send -a Waydock -i waydock %s %s", qt, qm);
    app_launch_command(cmd);
    g_free(cmd);
    g_free(qm);
    g_free(qt);
    fprintf(stderr, "waydock: update available: %s (current %s)\n", ver,
            WAYDOCK_VERSION);
}

/* Create parent directories of `path` (best effort, like mkdir -p). */
static void mkdir_parents(const char *path) {
    char buf[1024];
    snprintf(buf, sizeof(buf), "%s", path);
    char *slash = strrchr(buf, '/');
    if (!slash || slash == buf) return;
    *slash = '\0';
    for (char *p = buf + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(buf, 0755);
            *p = '/';
        }
    }
    mkdir(buf, 0755);
}

static void cfg_persist(WaydockConfig *cfg) {
    const char *path = g_config_path;
    /* If there is no config file yet, or the current one is read-only (e.g.
     * /etc/waydock/waydock.conf installed by a package), changes must be
     * written to the user's XDG config instead of silently failing. Otherwise
     * settings appear to work for the session but are gone after a restart. */
    bool need_user_path = (path == NULL);
    if (path) {
        if (access(path, W_OK) != 0) {
            if (access(path, F_OK) == 0) {
                need_user_path = true;
            } else {
                /* File does not exist yet: the parent directory must be
                 * writable for creation. */
                char dir[1024];
                snprintf(dir, sizeof(dir), "%s", path);
                char *slash = strrchr(dir, '/');
                if (slash) {
                    if (slash == dir) dir[1] = '\0';
                    else *slash = '\0';
                    if (access(dir, W_OK) != 0) need_user_path = true;
                }
            }
        }
    }
    if (need_user_path) {
        snprintf(g_cfg_path_buf, sizeof(g_cfg_path_buf), "%s",
                 config_default_write_path());
        path = g_cfg_path_buf;
    }
    mkdir_parents(path);
    if (config_save(cfg, path) != 0) {
        /* Last resort: if a non-default target failed (permissions, read-only
         * filesystem, ...), try the user's XDG config once. */
        const char *user_path = config_default_write_path();
        if (strcmp(path, user_path) != 0) {
            snprintf(g_cfg_path_buf, sizeof(g_cfg_path_buf), "%s", user_path);
            path = g_cfg_path_buf;
            mkdir_parents(path);
            if (config_save(cfg, path) == 0) {
                if (g_config_path != path) {
                    g_config_path = g_cfg_path_buf;
                    if (g_settings)
                        settings_set_config_path(g_settings, g_config_path);
                }
                cfg_update_mtime();
            } else {
                fprintf(stderr, "waydock: failed to write config to %s\n",
                        path);
            }
        } else {
            fprintf(stderr, "waydock: failed to write config to %s\n", path);
        }
        return;
    }
    if (g_config_path != path) {
        g_config_path = g_cfg_path_buf;
        if (g_settings) settings_set_config_path(g_settings, g_config_path);
    }
    cfg_update_mtime();
}

/* Settings-dialog callback: `apply` is true when the user pressed Apply.
 * Edits before that are staged in the dialog's draft copy and previewed live
 * on the docks (without touching the applied config or the config file).
 * Only an applied draft is committed and persisted. */
static void on_settings_change(void *userdata, bool apply) {
    (void)userdata;
    if (!g_cfg) return;
    if (!apply) {
        /* Live preview of the staged edits. */
        if (!g_settings || !g_settings->has_draft) return;
        for (int i = 0; i < g_dock_count; i++) {
            dock_reload(&g_docks[i], &g_settings->draft);
            g_docks[i].dirty = true;
            dock_render(&g_docks[i]);
        }
        g_previewing = true;
        return;
    }
    for (int i = 0; i < g_dock_count; i++) {
        dock_reload(&g_docks[i], g_cfg);
        g_docks[i].dirty = true;
        dock_render(&g_docks[i]);
    }
    g_previewing = false;
    cfg_persist(g_cfg);
}

/* Closing the dialog without applying: restore the last applied config on
 * every dock, dropping the live preview. Called while the draft is still
 * valid (the docks currently point at it). */
static void on_settings_close(void *userdata) {
    (void)userdata;
    if (!g_previewing || !g_cfg) return;
    for (int i = 0; i < g_dock_count; i++) {
        dock_reload(&g_docks[i], g_cfg);
        g_docks[i].dirty = true;
        dock_render(&g_docks[i]);
    }
    g_previewing = false;
}

static void on_ctx_action(void *userdata, WdCtxAction act, void *cookie) {
    (void)userdata;
    WdDockItem *it = cookie;

    /* The menu cookie is either an item pointer (item context menu) or a
     * Dock pointer (right-click on the dock background). */
    Dock *d = NULL;
    if (cookie) {
        for (int i = 0; i < g_dock_count; i++) {
            if (cookie == &g_docks[i]) {
                d = &g_docks[i];
                it = NULL;
                break;
            }
        }
        if (!d) {
            for (int i = 0; i < g_dock_count && !d; i++) {
                for (int j = 0; j < g_docks[i].item_count; j++) {
                    if (&g_docks[i].items[j] == it) {
                        d = &g_docks[i];
                        break;
                    }
                }
            }
        }
    }
    if (!d || !g_cfg) return;

    switch (act) {
    case WD_CTX_LAUNCH:
        if (!it) break;
        if (it->launch_cmd && *it->launch_cmd) {
            app_launch_command(it->launch_cmd);
            dock_animate_launch(d, it);
        } else if (it->app) {
            app_launch(it->app);
            dock_animate_launch(d, it);
        }
        break;
    case WD_CTX_CLOSE_ALL:
        if (it && it->match_id)
            toplevel_close_by_app_id(d->toplevels, it->match_id);
        break;
    case WD_CTX_PIN: {
        if (!it) break;
        /* Prefer the resolved desktop id (reliable when re-parsed later),
         * falling back to the raw match id. */
        const char *pin_id = NULL;
        if (it->app && it->app->id && *it->app->id)
            pin_id = it->app->id;
        else if (it->match_id)
            pin_id = it->match_id;
        if (pin_id) {
            char spec[512];
            snprintf(spec, sizeof(spec), "app|%s", pin_id);
            if (config_layout_add(g_cfg, spec) == 0) {
                cfg_persist(g_cfg);
                for (int i = 0; i < g_dock_count; i++) {
                    dock_rebuild_items(&g_docks[i]);
                    g_docks[i].dirty = true;
                }
                if (g_settings) settings_refresh_cfg(g_settings, g_cfg);
            }
        }
        break;
    }
    case WD_CTX_UNPIN: {
        if (!it) break;
        const char *pin_id = it->pin_entry ? it->pin_entry : it->match_id;
        if (pin_id) {
            char spec[512];
            snprintf(spec, sizeof(spec), "app|%s", pin_id);
            if (config_layout_remove(g_cfg, spec) == 0) {
            cfg_persist(g_cfg);
            for (int i = 0; i < g_dock_count; i++) {
                dock_rebuild_items(&g_docks[i]);
                g_docks[i].dirty = true;
            }
            }
        }
        break;
    }
    case WD_CTX_DIV_DELETE:
        if (it && it->layout_index >= 0 && it->layout_spec &&
            !strcmp(it->layout_spec, "divider")) {
            config_layout_remove_at(g_cfg, it->layout_index);
            cfg_persist(g_cfg);
            for (int i = 0; i < g_dock_count; i++) {
                dock_rebuild_items(&g_docks[i]);
                g_docks[i].dirty = true;
            }
            if (g_settings) settings_refresh_cfg(g_settings, g_cfg);
        }
        break;
    case WD_CTX_DIV_ADD_BEFORE:
    case WD_CTX_DIV_ADD_AFTER:
        if (it && it->layout_index >= 0) {
            int idx = it->layout_index +
                      (act == WD_CTX_DIV_ADD_AFTER ? 1 : 0);
            config_layout_insert_at(g_cfg, idx, "divider");
            cfg_persist(g_cfg);
            for (int i = 0; i < g_dock_count; i++) {
                dock_rebuild_items(&g_docks[i]);
                g_docks[i].dirty = true;
            }
            if (g_settings) settings_refresh_cfg(g_settings, g_cfg);
        }
        break;
    case WD_CTX_DIV_ADD_END:
        config_layout_append(g_cfg, "divider");
        cfg_persist(g_cfg);
        for (int i = 0; i < g_dock_count; i++) {
            dock_rebuild_items(&g_docks[i]);
            g_docks[i].dirty = true;
        }
        if (g_settings) settings_refresh_cfg(g_settings, g_cfg);
        break;
    case WD_CTX_DOCK_EDIT:
        dock_toggle_edit_mode(d);
        break;
    case WD_CTX_ITEM_REMOVE:
        if (it && it->layout_index >= 0) {
            bool removing_settings =
                it->layout_spec && !strcmp(it->layout_spec, "widget|settings");
            config_layout_remove_at(g_cfg, it->layout_index);
            if (removing_settings) g_cfg->settings_widget = false;
            cfg_persist(g_cfg);
            for (int i = 0; i < g_dock_count; i++) {
                dock_rebuild_items(&g_docks[i]);
                g_docks[i].dirty = true;
            }
            if (g_settings) settings_refresh_cfg(g_settings, g_cfg);
        }
        break;
    case WD_CTX_ADD_WIDGET:
        if (g_settings) {
            menu_hide(g_menu);
            settings_open_widgets(g_settings, d->output);
        }
        break;
    case WD_CTX_OPEN_RELEASE:
        if (update_latest_url())
            open_url_default(update_latest_url());
        break;
    case WD_CTX_OPEN_TRASH:
        dock_open_trash();
        if (it) dock_animate_launch(d, it);
        break;
    case WD_CTX_OPEN_DOWNLOADS:
        dock_open_downloads();
        if (it) dock_animate_launch(d, it);
        break;
    case WD_CTX_SETTINGS:
        /* Open the settings dialog on the dock's monitor. */
        if (g_settings) {
            menu_hide(g_menu);
            settings_open(g_settings, d->output);
        }
        break;
    case WD_CTX_QUIT:
        g_running = 0;
        break;
    }
}

/* Dock callback: the settings widget opens the settings window on the
 * monitor that owns that dock. */
static void open_settings_for_dock(void *userdata) {
    Dock *d = userdata;
    if (!g_settings) return;
    if (g_menu && menu_is_visible(g_menu)) menu_hide(g_menu);
    settings_open(g_settings, d ? d->output : NULL);
}

static void on_signal(int sig) {
    (void)sig;
    g_running = 0;
}

/* Adapter: the Wayland keyboard sink delivers a generic pointer; the only
 * consumer is the settings dialog. */
static void key_sink_adapter(void *data, uint32_t keycode, bool pressed,
                             uint32_t serial) {
    settings_handle_key(data, keycode, pressed, serial);
}

/* ---------------- pointer handling ---------------- */

/* Which surface currently has pointer focus: 0=none, 1=dock, 2=menu,
 * 3=settings dialog. */
static int g_pointer_target = 0;

static void pointer_enter(void *data, struct wl_pointer *pointer,
                          uint32_t serial, struct wl_surface *surface,
                          wl_fixed_t sx, wl_fixed_t sy) {
    (void)data; (void)pointer;
    int x = wl_fixed_to_int(sx), y = wl_fixed_to_int(sy);
    /* Reset the routing unless a known surface matches below (e.g. the menu
     * dismiss backdrop is an unknown surface whose clicks must dismiss). */
    g_pointer_target = 0;
    g_dock = NULL;
    if (g_settings && settings_is_open(g_settings) &&
        surface == g_settings->surface) {
        g_pointer_target = 3;
        g_settings->input_serial = serial;
        settings_handle_enter(g_settings, x, y);
        return;
    }
    if (g_menu && surface == g_menu->surface) {
        g_pointer_target = 2;
        menu_handle_enter(g_menu, x, y);
        return;
    }
    /* Find which dock this surface belongs to. */
    for (int i = 0; i < g_dock_count; i++) {
        Dock *d = &g_docks[i];
        if (surface == d->surface) {
            g_pointer_target = 1;
            g_dock = d;
            d->wl->last_serial = serial;
            d->wl->pointer_inside_dock = true;
            d->has_pointer = true;
            /* An enter can arrive without a preceding motion (e.g. a virtual
             * pointer teleporting onto the surface); keep the stored click
             * position in sync so button events use the right coords. */
            d->wl->pointer_x = x;
            d->wl->pointer_y = y;
            dock_handle_motion(d, x, y);
            /* Track the output under the pointer for window selectors. */
            if (d->output) d->wl->focused = d->output;
            return;
        }
    }
}

static void pointer_leave(void *data, struct wl_pointer *pointer,
                          uint32_t serial, struct wl_surface *surface) {
    (void)data; (void)pointer; (void)serial; (void)surface;
    if (g_pointer_target == 3) {
        settings_handle_leave(g_settings);
    } else if (g_pointer_target == 2) {
        menu_handle_leave(g_menu);
    } else if (g_pointer_target == 1 && g_dock) {
        /* During a drag keep routing pointer events to the dock even if the
         * pointer leaves the surface (drag-out-to-remove). The button release
         * ends the drag. */
        if (g_dock->item_dragging) {
            g_dock->wl->pointer_inside_dock = false;
            g_dock->has_pointer = false;
            g_dock->hover_index = -1;
            return;
        }
        g_dock->wl->pointer_inside_dock = false;
        g_dock->has_pointer = false;
        dock_handle_leave(g_dock);
        g_dock = NULL;
    }
    g_pointer_target = 0;
}

static void pointer_motion(void *data, struct wl_pointer *pointer,
                           uint32_t time, wl_fixed_t sx, wl_fixed_t sy) {
    (void)data; (void)pointer; (void)time;
    int x = wl_fixed_to_int(sx), y = wl_fixed_to_int(sy);
    if (g_pointer_target == 3) {
        settings_handle_motion(g_settings, x, y);
    } else if (g_pointer_target == 2) {
        menu_handle_motion(g_menu, x, y);
    } else if (g_pointer_target == 1 && g_dock) {
        g_dock->wl->pointer_x = x;
        g_dock->wl->pointer_y = y;
        dock_handle_motion(g_dock, x, y);
    }
}

static void pointer_button(void *data, struct wl_pointer *pointer,
                           uint32_t serial, uint32_t time, uint32_t button,
                           uint32_t state) {
    (void)data; (void)pointer; (void)time;

    /* Settings is a normal WM-managed window now. Only events targeting its
     * surface go to the dialog; clicks on the dock/menu keep working while
     * it is open. */
    if (g_settings && settings_is_open(g_settings) && g_pointer_target == 3) {
        g_settings->input_serial = serial;
        settings_handle_click(g_settings, g_settings->pointer_x,
                              g_settings->pointer_y, button, state);
        return;
    }

    if (state != WL_POINTER_BUTTON_STATE_PRESSED) {
        /* Left-button release: finish a dock item drag or activate the
         * pressed item. */
        if (g_dock && g_pointer_target == 1)
            dock_handle_release(g_dock, g_dock->wl->pointer_x,
                                g_dock->wl->pointer_y);
        return;
    }

    if (g_menu && menu_is_visible(g_menu)) {
        if (g_pointer_target == 2) {
            /* Click on the menu surface: select item or dismiss. */
            menu_handle_click(g_menu, g_menu->pointer_x, g_menu->pointer_y, button);
        } else {
            /* Click elsewhere (dock/desktop): dismiss the menu. */
            menu_hide(g_menu);
        }
        return;
    }

    if (g_dock) {
        g_dock->wl->last_serial = serial;
        g_dock->wl->last_button = button;
        dock_handle_click(g_dock, g_dock->wl->pointer_x, g_dock->wl->pointer_y,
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

/* Called when a toplevel changes; refresh all docks. */
static void on_toplevel_change(void *data) {
    (void)data;
    /* The menu holds pointers into the toplevel list; close it on change. */
    if (g_menu && menu_is_visible(g_menu)) menu_hide(g_menu);
    for (int i = 0; i < g_dock_count; i++) {
        dock_rebuild_items(&g_docks[i]);
        g_docks[i].dirty = true;
    }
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

    WaydockConfig *cfg = calloc(1, sizeof(*cfg));
    config_set_defaults(cfg);
    const char *err = NULL;
    bool loaded = config_path ? config_load(cfg, config_path, &err)
                              : config_load_default(cfg, &err);
    if (!loaded) {
        if (err) fprintf(stderr, "waydock: %s; using defaults\n", err);
        else fprintf(stderr, "waydock: no config found; using defaults\n");
    }
    config_ensure_settings_widget(cfg);
    g_cfg = cfg;

    /* Migration: pinned entries saved by earlier versions lived alongside
     * "show pinned apps" defaulting to false, which made pinning appear to
     * do nothing. Make existing pinned items visible right away. */
    if (cfg->pinned_count > 0) cfg->show_pinned = true;

    /* Resolve the effective config file path so we can watch it for changes.
     * An explicitly-passed path is watched even if it does not exist yet. */
    g_config_path = config_path ? config_path : config_default_path();
    cfg_update_mtime();

    WaylandState wl;
    if (!wayland_init(&wl, cfg)) {
        config_free(cfg);
        g_cfg = NULL;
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

    /* Create one dock per output. On single-output setups this is exactly
     * one dock on the configured/focused monitor. */
    memset(g_docks, 0, sizeof(g_docks));
    memset(g_dock_initialized, 0, sizeof(g_dock_initialized));
    g_dock_count = 0;

    WdMenu menu = {0};
    bool menu_ok = menu_init(&menu, &wl, cfg, &toplevels,
                             wl.focused ? wl.focused : NULL);
    if (menu_ok) menu_set_ctx_cb(&menu, on_ctx_action, NULL);

    for (int i = 0; i < wl.output_count; i++) {
        WdOutput *out = &wl.outputs[i];
        if (g_dock_count >= WD_MAX_OUTPUTS) break;
        Dock *d = &g_docks[g_dock_count];
        if (!dock_create(d, &wl, cfg, &toplevels, out)) {
            fprintf(stderr, "waydock: failed to create dock for output %s\n",
                    out->name ? out->name : "?");
            continue;
        }
        if (menu_ok) d->menu = &menu;
        g_dock_initialized[g_dock_count] = true;
        g_dock_count++;
    }
    if (g_dock_count == 0) {
        fprintf(stderr, "waydock: no usable output\n");
        menu_destroy(&menu);
        toplevel_destroy(&toplevels);
        wayland_destroy(&wl);
        config_free(cfg);
        g_cfg = NULL;
        return 1;
    }

    g_menu = menu_ok ? &menu : NULL;
    g_dock = &g_docks[0];

    WdSettings settings = {0};
    bool settings_ok = settings_init(&settings, &wl, cfg,
                                     wl.focused ? wl.focused : NULL);
    if (settings_ok) {
        settings_set_on_change(&settings, on_settings_change, NULL);
        settings_set_on_close(&settings, on_settings_close, NULL);
        settings_set_config_path(&settings,
                                 g_config_path ? g_config_path
                                               : config_default_write_path());
        g_settings = &settings;
        /* Route keyboard events from the wl_keyboard listener to the
         * settings dialog (numeric entry boxes). The compositor gives this
         * layer surface exclusive keyboard focus while it is open. */
        wl.key_sink = key_sink_adapter;
        wl.key_sink_data = &settings;
    }
    for (int i = 0; i < g_dock_count; i++)
        dock_set_open_settings(&g_docks[i], open_settings_for_dock,
                               &g_docks[i]);
    update_check_async(false);

    toplevel_set_change_cb(&toplevels, on_toplevel_change, NULL);

    if (wl.pointer) {
        wl_pointer_add_listener(wl.pointer, &pointer_listener, NULL);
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
        int pr = poll(&pfd, 1, g_animating ? 16 : 200);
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

        /* A dock icon drag finished: persist the new layout and rebuild. */
        for (int i = 0; i < g_dock_count; i++) {
            if (!g_docks[i].layout_dirty) continue;
            g_docks[i].layout_dirty = false;
            cfg_persist(g_cfg);
            for (int j = 0; j < g_dock_count; j++) {
                dock_rebuild_items(&g_docks[j]);
                g_docks[j].dirty = true;
            }
            if (g_settings) settings_refresh_cfg(g_settings, g_cfg);
            break;
        }

        /* Widget values (clock/CPU/mem/battery) change over time. */
        {
            static uint64_t last_widget_ms = 0;
            struct timespec wts;
            clock_gettime(CLOCK_MONOTONIC, &wts);
            uint64_t wnow = (uint64_t)wts.tv_sec * 1000u +
                            (uint64_t)wts.tv_nsec / 1000000u;
            if (wnow - last_widget_ms >= 1000) {
                last_widget_ms = wnow;
                for (int i = 0; i < g_dock_count; i++) {
                    for (int j = 0; j < g_docks[i].item_count; j++) {
                        if (g_docks[i].items[j].source == WD_ITEM_WIDGET) {
                            g_docks[i].dirty = true;
                            break;
                        }
                    }
                }
            }
        }

        /* Check the cached GitHub release answer once per second and notify
         * (and refresh the About page) when a newer version appears. */
        {
            static uint64_t last_update_ms = 0;
            static bool update_notified = false;
            struct timespec uts;
            clock_gettime(CLOCK_MONOTONIC, &uts);
            uint64_t unow = (uint64_t)uts.tv_sec * 1000u +
                            (uint64_t)uts.tv_nsec / 1000000u;
            if (unow - last_update_ms >= 1000) {
                last_update_ms = unow;
                if (update_poll()) {
                    if (update_available() && !update_notified) {
                        update_notified = true;
                        notify_update_available();
                    }
                    if (g_settings && settings_is_open(g_settings))
                        settings_render(g_settings);
                }
            }
        }

        /* Advance animations and redraw docks that need it. */
        bool animating = false;
        bool pending = false;
        for (int i = 0; i < g_dock_count; i++) {
            bool ticked = dock_tick(&g_docks[i]);
            if (ticked) animating = true;
            if (g_docks[i].dirty || ticked) {
                if (dock_render(&g_docks[i]))
                    g_docks[i].dirty = false;
                else
                    g_docks[i].dirty = true; /* retry when a buffer frees */
            }
            if (g_docks[i].dirty) pending = true;
        }
        g_animating = animating || pending;

        /* Hot reload: pick up config file edits. */
        if (cfg_changed()) cfg_hot_reload();
    }

    g_dock = NULL;
    g_menu = NULL;
    g_settings = NULL;
    settings_destroy(&settings);
    menu_destroy(&menu);
    for (int i = 0; i < g_dock_count; i++) dock_destroy(&g_docks[i]);
    g_dock_count = 0;
    toplevel_destroy(&toplevels);
    wayland_destroy(&wl);
    config_free(cfg);
    free(cfg);
    g_cfg = NULL;
    return 0;
}
