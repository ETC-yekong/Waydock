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
 * the config to disk.
 *
 * The dialog is organised as a left sidebar with category tabs and a
 * right-hand page showing the controls of the selected category. The
 * "config" page also hosts an in-dialog file browser used to import a
 * config file from disk or export the current config to a directory. */

#define WD_SETTINGS_BROWSE_ROWS 9
#define WD_SETTINGS_BROWSE_MAX 96
#define WD_SETTINGS_NAME_MAX 128
#define WD_SETTINGS_PATH_MAX 1024

/* Widget kinds -- one per control in the dialog. */
typedef enum {
    /* sidebar tabs */
    WD_SK_TAB_POS = 0,
    WD_SK_TAB_SIZE,
    WD_SK_TAB_BEHAVIOR,
    WD_SK_TAB_CONFIG,
    /* position page */
    WD_SK_POS_BOTTOM,
    WD_SK_POS_TOP,
    WD_SK_POS_LEFT,
    WD_SK_POS_RIGHT,
    WD_SK_ALIGN_CENTER,
    WD_SK_ALIGN_START,
    WD_SK_ALIGN_END,
    WD_SK_SLIDER_MARGIN,
    /* size page */
    WD_SK_SLIDER_THICKNESS,
    WD_SK_SLIDER_ICON,
    WD_SK_SLIDER_PADDING,
    /* behavior page */
    WD_SK_TOGGLE_PINNED,
    WD_SK_TOGGLE_RUNNING,
    WD_SK_TOGGLE_COUNT,
    WD_SK_TOGGLE_CLICK,
    /* config page */
    WD_SK_BTN_OPEN_CONFIG,
    WD_SK_BTN_IMPORT,
    WD_SK_BTN_EXPORT,
    /* footer buttons */
    WD_SK_BTN_APPLY,
    WD_SK_BTN_CLOSE,
    /* file browser (import / export) */
    WD_SK_BTN_BROWSE_UP,
    WD_SK_BTN_BROWSE_PREV,
    WD_SK_BTN_BROWSE_NEXT,
    WD_SK_BROWSE_NAME,
    WD_SK_BTN_BROWSE_OK,
    WD_SK_BTN_BROWSE_CANCEL,
    WD_SK_BROWSE_ROW_BASE,
    WD_SK_COUNT = WD_SK_BROWSE_ROW_BASE + WD_SETTINGS_BROWSE_ROWS,
} WdSettingWidgetKind;

/* A widget's input geometry (logical px inside the dialog surface). */
typedef struct {
    int x, y, w, h;
    WdSettingWidgetKind kind;
} WdSettingWidget;

typedef struct {
    char name[WD_SETTINGS_NAME_MAX];
    bool is_dir;
} WdSettingsBrowseEntry;

typedef enum {
    WD_BROWSE_NONE = 0,
    WD_BROWSE_IMPORT,
    WD_BROWSE_EXPORT,
} WdBrowseMode;

typedef struct WdSettings {
    WaylandState *wl;
    WaydockConfig *cfg;     /* config being displayed/edited (draft while open) */
    WaydockConfig *live;    /* applied config (owned by main) */
    WaydockConfig draft;    /* staged edits; discarded when not applied */
    bool has_draft;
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

    int tab;                /* active sidebar category (0..3) */
    WdSettingWidget widgets[WD_SK_COUNT];

    /* Sliders' numeric-entry state: edit_kind is the slider widget whose
     * value is being typed into (WD_SK_COUNT = not editing), edit_buf holds
     * the ASCII digits, edit_cursor is the insertion point in bytes. */
    int edit_kind;
    char edit_buf[16];
    int edit_cursor;

    /* Double-press detection (to enter numeric entry on a slider). */
    uint64_t last_press_time_ms;
    int last_press_x, last_press_y;
    int last_press_widget;

    /* Config file path (shown on the config page, used for "open location"
     * and as the starting directory of the file browser). */
    char config_path[WD_SETTINGS_PATH_MAX];

    /* Last action result, shown on the config page / in the browser. */
    char status[512];
    bool status_ok;

    /* Footer confirmation shown after pressing "Apply" (cleared on edit). */
    char apply_msg[128];

    /* True while the draft differs from the applied config: a live preview is
     * being shown on the docks but nothing has been saved yet. */
    bool dirty;

    /* In-dialog file browser state (import / export). */
    WdBrowseMode browse_mode;
    char browse_dir[WD_SETTINGS_PATH_MAX];
    WdSettingsBrowseEntry browse_entries[WD_SETTINGS_BROWSE_MAX];
    int browse_count;
    int browse_selected;
    int browse_scroll;
    bool export_editing;
    char export_name[WD_SETTINGS_NAME_MAX];
    int export_cursor;

    /* Called after every edit (apply=false) and after Apply (apply=true). */
    void (*on_change)(void *userdata, bool apply);
    void *on_change_userdata;
    /* Called right before the dialog closes (draft still valid) so the owner
     * can drop any preview and restore the applied config. */
    void (*on_close)(void *userdata);
    void *on_close_userdata;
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
void settings_set_on_close(WdSettings *s,
                           void (*cb)(void *userdata),
                           void *userdata);

/* Re-point the dialog at a (hot-reloaded) config. */
void settings_refresh_cfg(WdSettings *s, WaydockConfig *cfg);

/* Set the path of the config file the dialog represents (for display and
 * for "open config location"). */
void settings_set_config_path(WdSettings *s, const char *path);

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
