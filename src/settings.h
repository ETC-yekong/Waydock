#ifndef WAYDOCK_SETTINGS_H
#define WAYDOCK_SETTINGS_H

#include <stdbool.h>
#include <stdint.h>
#include <wayland-client.h>

#include "config.h"
#include "wayland.h"

/* A settings dialog: a layer-shell overlay popup with controls for the
 * common Waydock options. Edits apply to the live config immediately
 * (via the on_change callback, which redraws the docks); "Apply" persists
 * the config to disk. */

/* Widget kinds -- one per control in the dialog. */
typedef enum {
    WD_SK_POS_BOTTOM = 0,   /* radio row: position */
    WD_SK_POS_TOP,
    WD_SK_POS_LEFT,
    WD_SK_POS_RIGHT,
    WD_SK_ALIGN_CENTER,     /* radio row: alignment */
    WD_SK_ALIGN_START,
    WD_SK_ALIGN_END,
    WD_SK_SLIDER_THICKNESS, /* sliders */
    WD_SK_SLIDER_ICON,
    WD_SK_SLIDER_MARGIN,
    WD_SK_SLIDER_PADDING,
    WD_SK_TOGGLE_PINNED,    /* checkboxes */
    WD_SK_TOGGLE_RUNNING,
    WD_SK_TOGGLE_COUNT,
    WD_SK_TOGGLE_CLICK,
    WD_SK_BTN_APPLY,        /* buttons */
    WD_SK_BTN_CLOSE,
    WD_SK_COUNT,
} WdSettingWidgetKind;

/* A widget's input geometry (logical px inside the dialog surface). */
typedef struct {
    int x, y, w, h;
    WdSettingWidgetKind kind;
} WdSettingWidget;

typedef struct WdSettings {
    WaylandState *wl;
    WaydockConfig *cfg;
    WdOutput *output;       /* monitor the dialog is shown on */

    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer_surface;
    bool configured;
    int width, height;      /* logical size */

    struct wl_buffer *buffer;
    void *shm_data;
    size_t shm_size;

    bool visible;
    bool has_pointer;
    int pointer_x, pointer_y;
    int hover;              /* widget under pointer, -1 = none */
    int drag;               /* slider being dragged, -1 = none */

    WdSettingWidget widgets[WD_SK_COUNT];

    /* Slider numeric-entry state: edit_kind is the slider widget whose value
     * is being typed into (WD_SK_COUNT = not editing), edit_buf holds the
     * ASCII digits, edit_cursor is the insertion point in bytes. */
    int edit_kind;
    char edit_buf[16];
    int edit_cursor;

    /* Double-press detection (to enter numeric entry on a slider). */
    uint64_t last_press_time_ms;
    int last_press_x, last_press_y;
    int last_press_widget;

    /* Called after every edit (apply=false) and after Apply (apply=true). */
    void (*on_change)(void *userdata, bool apply);
    void *on_change_userdata;
} WdSettings;

bool settings_init(WdSettings *s, WaylandState *wl, WaydockConfig *cfg,
                   WdOutput *output);
void settings_destroy(WdSettings *s);

/* Open the dialog centered on `output` (NULL = focused/default). */
void settings_open(WdSettings *s, WdOutput *output);
void settings_close(WdSettings *s);
bool settings_is_open(const WdSettings *s);

void settings_set_on_change(WdSettings *s,
                            void (*cb)(void *userdata, bool apply),
                            void *userdata);

/* Re-point the dialog at a (hot-reloaded) config. */
void settings_refresh_cfg(WdSettings *s, WaydockConfig *cfg);

/* Pointer events (surface-local logical coords). */
void settings_handle_enter(WdSettings *s, int x, int y);
void settings_handle_leave(WdSettings *s);
void settings_handle_motion(WdSettings *s, int x, int y);
/* Returns true if the click was consumed. button/state from wl_pointer. */
bool settings_handle_click(WdSettings *s, int x, int y, uint32_t button,
                           uint32_t state);

/* Keyboard events (linux keycode, pressed, serial). */
void settings_handle_key(WdSettings *s, uint32_t keycode, bool pressed,
                         uint32_t serial);

#endif