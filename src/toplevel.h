#ifndef WAYDOCK_TOPLEVEL_H
#define WAYDOCK_TOPLEVEL_H

#include <stdbool.h>
#include <stdint.h>
#include <wayland-client.h>

struct zwlr_foreign_toplevel_manager_v1;
struct zwlr_foreign_toplevel_handle_v1;

/* A single running toplevel window, as reported by the compositor. */
typedef struct WdToplevel WdToplevel;
struct WdToplevel {
    struct zwlr_foreign_toplevel_handle_v1 *handle;
    WdToplevel *next;
    void *owner;          /* back-pointer to WdToplevelState */

    char *app_id;     /* app_id, may be NULL */
    char *title;      /* title, may be NULL */
    bool activated;   /* has focus */
    bool minimized;
    bool closed;
};

typedef struct {
    struct zwlr_foreign_toplevel_manager_v1 *manager;
    struct wl_seat *seat;  /* borrowed, used for activate requests */
    WdToplevel *list;      /* linked list head */

    /* Called (on the Wayland event thread) whenever toplevel state changes. */
    void (*on_change)(void *userdata);
    void *on_change_data;
} WdToplevelState;

/* Initialize the manager from a bound global and a seat. */
void toplevel_init(WdToplevelState *st,
                   struct zwlr_foreign_toplevel_manager_v1 *manager,
                   struct wl_seat *seat);

/* Register a change callback (toplevel added/removed/title/state changed). */
void toplevel_set_change_cb(WdToplevelState *st, void (*cb)(void *),
                            void *userdata);

/* Destroy all handles and free state. */
void toplevel_destroy(WdToplevelState *st);

/* Find a toplevel whose app_id matches (case-insensitive) `app_id`. */
WdToplevel *toplevel_find_by_app_id(WdToplevelState *st, const char *app_id);

/* Count active (non-closed) toplevels matching app_id. */
int toplevel_count_matching(WdToplevelState *st, const char *app_id);

/* Collect all non-closed toplevels matching app_id into `out` (up to
 * max_count). Returns the number collected. Titles are owned by the
 * toplevels (do not free); the returned pointers are valid until the next
 * toplevel change. */
int toplevel_collect_matching(WdToplevelState *st, const char *app_id,
                              WdToplevel **out, int max_count);

/* Activate the given toplevel. */
void toplevel_activate(WdToplevel *t);

/* Convenience: activate the first toplevel matching app_id. */
bool toplevel_activate_by_app_id(WdToplevelState *st, const char *app_id);

/* Request the compositor to close the given toplevel. */
void toplevel_close(WdToplevel *t);

/* Request to close every non-closed toplevel matching app_id.
 * Returns the number of close requests sent. */
int toplevel_close_by_app_id(WdToplevelState *st, const char *app_id);

#endif
