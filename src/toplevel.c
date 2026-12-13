#include "toplevel.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "wlr-foreign-toplevel-management-unstable-v1-client-protocol.h"

/* Forward declaration; defined after toplevel_init. */
static void toplevel_notify(WdToplevelState *st);

static void handle_toplevel_title(void *data,
                                  struct zwlr_foreign_toplevel_handle_v1 *h,
                                  const char *title) {
    (void)h;
    WdToplevel *t = data;
    free(t->title);
    t->title = title ? strdup(title) : NULL;
    toplevel_notify(t->owner);
}

static void handle_toplevel_app_id(void *data,
                                   struct zwlr_foreign_toplevel_handle_v1 *h,
                                   const char *app_id) {
    (void)h;
    WdToplevel *t = data;
    free(t->app_id);
    t->app_id = app_id ? strdup(app_id) : NULL;
    toplevel_notify(t->owner);
}

static void handle_toplevel_output_enter(void *data,
                                         struct zwlr_foreign_toplevel_handle_v1 *h,
                                         struct wl_output *output) {
    (void)data; (void)h; (void)output;
}

static void handle_toplevel_output_leave(void *data,
                                         struct zwlr_foreign_toplevel_handle_v1 *h,
                                         struct wl_output *output) {
    (void)data; (void)h; (void)output;
}

static void handle_toplevel_state(void *data,
                                  struct zwlr_foreign_toplevel_handle_v1 *h,
                                  struct wl_array *state) {
    (void)h;
    WdToplevel *t = data;
    uint32_t *entry;
    t->activated = false;
    t->minimized = false;
    wl_array_for_each(entry, state) {
        if (*entry == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_ACTIVATED)
            t->activated = true;
        if (*entry == ZWLR_FOREIGN_TOPLEVEL_HANDLE_V1_STATE_MINIMIZED)
            t->minimized = true;
    }
    toplevel_notify(t->owner);
}

static void handle_toplevel_done(void *data,
                                 struct zwlr_foreign_toplevel_handle_v1 *h) {
    (void)data; (void)h;
}

static void handle_toplevel_closed(void *data,
                                   struct zwlr_foreign_toplevel_handle_v1 *h) {
    (void)h;
    WdToplevel *t = data;
    t->closed = true;
    zwlr_foreign_toplevel_handle_v1_destroy(t->handle);
    t->handle = NULL;
    toplevel_notify(t->owner);
}

static void handle_toplevel_parent(void *data,
                                   struct zwlr_foreign_toplevel_handle_v1 *h,
                                   struct zwlr_foreign_toplevel_handle_v1 *parent) {
    (void)data; (void)h; (void)parent;
}

static const struct zwlr_foreign_toplevel_handle_v1_listener toplevel_listener = {
    .title = handle_toplevel_title,
    .app_id = handle_toplevel_app_id,
    .output_enter = handle_toplevel_output_enter,
    .output_leave = handle_toplevel_output_leave,
    .state = handle_toplevel_state,
    .done = handle_toplevel_done,
    .closed = handle_toplevel_closed,
    .parent = handle_toplevel_parent,
};

static void handle_manager_toplevel(void *data,
                                    struct zwlr_foreign_toplevel_manager_v1 *m,
                                    struct zwlr_foreign_toplevel_handle_v1 *handle) {
    (void)m;
    WdToplevelState *st = data;
    WdToplevel *t = calloc(1, sizeof(*t));
    t->handle = handle;
    t->owner = st;
    t->next = st->list;
    st->list = t;
    zwlr_foreign_toplevel_handle_v1_add_listener(handle, &toplevel_listener, t);
    toplevel_notify(st);
}

static void handle_manager_finished(void *data,
                                    struct zwlr_foreign_toplevel_manager_v1 *m) {
    (void)data; (void)m;
}

static const struct zwlr_foreign_toplevel_manager_v1_listener manager_listener = {
    .toplevel = handle_manager_toplevel,
    .finished = handle_manager_finished,
};

void toplevel_init(WdToplevelState *st,
                   struct zwlr_foreign_toplevel_manager_v1 *manager,
                   struct wl_seat *seat) {
    memset(st, 0, sizeof(*st));
    st->manager = manager;
    st->seat = seat;
    zwlr_foreign_toplevel_manager_v1_add_listener(manager, &manager_listener, st);
}

void toplevel_set_change_cb(WdToplevelState *st, void (*cb)(void *),
                            void *userdata) {
    st->on_change = cb;
    st->on_change_data = userdata;
}

static void toplevel_notify(WdToplevelState *st) {
    if (st->on_change) st->on_change(st->on_change_data);
}

void toplevel_destroy(WdToplevelState *st) {
    WdToplevel *t = st->list;
    while (t) {
        WdToplevel *next = t->next;
        if (t->handle) zwlr_foreign_toplevel_handle_v1_destroy(t->handle);
        free(t->app_id);
        free(t->title);
        free(t);
        t = next;
    }
    st->list = NULL;
    /* The manager global is owned by WaylandState, not by us; just drop the
     * reference so we don't double-free in wayland_destroy(). */
    st->manager = NULL;
}

static void toplevel_prune_closed(WdToplevelState *st) {
    WdToplevel **pp = &st->list;
    while (*pp) {
        WdToplevel *t = *pp;
        if (t->closed) {
            *pp = t->next;
            free(t->app_id);
            free(t->title);
            free(t);
        } else {
            pp = &t->next;
        }
    }
}

WdToplevel *toplevel_find_by_app_id(WdToplevelState *st, const char *app_id) {
    toplevel_prune_closed(st);
    if (!app_id) return NULL;
    for (WdToplevel *t = st->list; t; t = t->next) {
        if (t->app_id && !strcasecmp(t->app_id, app_id)) return t;
    }
    return NULL;
}

int toplevel_count_matching(WdToplevelState *st, const char *app_id) {
    toplevel_prune_closed(st);
    int n = 0;
    if (!app_id) return 0;
    for (WdToplevel *t = st->list; t; t = t->next) {
        if (t->app_id && !strcasecmp(t->app_id, app_id)) n++;
    }
    return n;
}

void toplevel_activate(WdToplevel *t) {
    if (!t || !t->handle || t->closed || !t->owner) return;
    WdToplevelState *st = t->owner;
    if (st->seat)
        zwlr_foreign_toplevel_handle_v1_activate(t->handle, st->seat);
}

int toplevel_collect_matching(WdToplevelState *st, const char *app_id,
                              WdToplevel **out, int max_count) {
    toplevel_prune_closed(st);
    int n = 0;
    if (!app_id || !out || max_count <= 0) return 0;
    for (WdToplevel *t = st->list; t && n < max_count; t = t->next) {
        if (t->app_id && !strcasecmp(t->app_id, app_id)) out[n++] = t;
    }
    return n;
}

bool toplevel_activate_by_app_id(WdToplevelState *st, const char *app_id) {
    WdToplevel *t = toplevel_find_by_app_id(st, app_id);
    if (t && t->handle && st->seat) {
        zwlr_foreign_toplevel_handle_v1_activate(t->handle, st->seat);
        return true;
    }
    return false;
}

void toplevel_close(WdToplevel *t) {
    if (!t || !t->handle || t->closed) return;
    zwlr_foreign_toplevel_handle_v1_close(t->handle);
}

int toplevel_close_by_app_id(WdToplevelState *st, const char *app_id) {
    toplevel_prune_closed(st);
    int n = 0;
    if (!app_id) return 0;
    for (WdToplevel *t = st->list; t; t = t->next) {
        if (t->closed) continue;
        if (t->app_id && !strcasecmp(t->app_id, app_id)) {
            zwlr_foreign_toplevel_handle_v1_close(t->handle);
            n++;
        }
    }
    return n;
}
