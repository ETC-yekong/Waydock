#ifndef WAYDOCK_SETTINGS_H
#define WAYDOCK_SETTINGS_H

#include <stdbool.h>
#include <stdint.h>
#include <wayland-client.h>

#include "config.h"
#include "wayland.h"

struct xdg_surface;
struct xdg_toplevel;

/* A settings dialog: a layer-shell overlay popup with controls for the
 * common Waydock options. Edits are staged in a draft copy and previewed
 * live on the docks; "Apply" commits and persists them, closing without
 * applying restores the last applied config.
 *
 * The dialog is organised as a left sidebar with category tabs and a
 * right-hand page showing the controls of the selected category. Pages:
 * position / size / behavior / beauty / widgets (components + sections) /
 * icons (per-app overrides) / launcher / config (file import/export). */

#define WD_SETTINGS_BROWSE_ROWS 9
#define WD_SETTINGS_BROWSE_MAX 96
#define WD_SETTINGS_NAME_MAX 128
#define WD_SETTINGS_CMD_MAX 256
#define WD_SETTINGS_PATH_MAX 1024
#define WD_SETTINGS_LAUNCHER_ROWS 4
#define WD_SETTINGS_ICON_ROWS 5
#define WD_SETTINGS_WIDGET_ROWS 4
#define WD_SETTINGS_SEARCH_MAX 6
#define WD_SETTINGS_ACCENT_COUNT 8

/* Widget kinds -- one per control in the dialog. */
typedef enum {
    /* sidebar tabs (simplified 7-page structure) */
    WD_SK_TAB_GENERAL = 0,
    WD_SK_TAB_BEHAVIOR,
    WD_SK_TAB_APPEARANCE,
    WD_SK_TAB_WIDGETS,
    WD_SK_TAB_ICONS,
    WD_SK_TAB_LAUNCHER,
    WD_SK_TAB_ABOUT,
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
    WD_SK_TOGGLE_RUNNING,
    WD_SK_TOGGLE_COUNT,
    WD_SK_TOGGLE_CLICK,
    /* beauty page */
    WD_SK_EFFECT_NONE,
    WD_SK_EFFECT_ACRYLIC,
    WD_SK_EFFECT_FROSTED,
    WD_SK_EFFECT_LIQUID,
    WD_SK_TOGGLE_ANIM,
    WD_SK_BTN_ICON_PACK,
    WD_SK_BTN_ICON_PACK_CLEAR,
    /* appearance page: accent color presets + custom hex field */
    WD_SK_BTN_ACCENT_BASE,
    WD_SK_BTN_ACCENT_FIELD = WD_SK_BTN_ACCENT_BASE + WD_SETTINGS_ACCENT_COUNT,
    /* widgets page (dock components + section dividers) */
    WD_SK_BTN_W_CLOCK,
    WD_SK_BTN_W_DATE,
    WD_SK_BTN_W_CPU,
    WD_SK_BTN_W_MEM,
    WD_SK_BTN_W_DISK,
    WD_SK_BTN_W_NET,
    WD_SK_BTN_W_UPTIME,
    WD_SK_BTN_W_BAT,
    WD_SK_BTN_W_TRASH,
    WD_SK_BTN_W_SETTINGS,
    WD_SK_BTN_W_DOWNLOADS,
    WD_SK_BTN_W_PREV,
    WD_SK_BTN_W_NEXT,
    WD_SK_BTN_DIV_ADD,
    WD_SK_BTN_DIV_REM,
    WD_SK_W_ROW_BASE,
    WD_SK_W_DEL_BASE = WD_SK_W_ROW_BASE + WD_SETTINGS_WIDGET_ROWS,
    /* icons page (per-app icon overrides) */
    WD_SK_I_APP = WD_SK_W_DEL_BASE + WD_SETTINGS_WIDGET_ROWS,
    WD_SK_I_ICON,
    WD_SK_BTN_I_BROWSE,
    WD_SK_BTN_I_APPLY,
    WD_SK_BTN_I_PREV,
    WD_SK_BTN_I_NEXT,
    WD_SK_I_ROW_BASE,
    WD_SK_I_DEL_BASE = WD_SK_I_ROW_BASE + WD_SETTINGS_ICON_ROWS,
    /* launcher page */
    WD_SK_L_NAME = WD_SK_I_DEL_BASE + WD_SETTINGS_ICON_ROWS,
    WD_SK_L_ICON,
    WD_SK_L_CMD,
    WD_SK_BTN_L_DETECT,
    WD_SK_BTN_L_ADD,
    WD_SK_BTN_L_PREV,
    WD_SK_BTN_L_NEXT,
    WD_SK_L_ROW_BASE,
    WD_SK_L_DEL_BASE = WD_SK_L_ROW_BASE + WD_SETTINGS_LAUNCHER_ROWS,
    /* config page */
    WD_SK_BTN_OPEN_CONFIG = WD_SK_L_DEL_BASE + WD_SETTINGS_LAUNCHER_ROWS,
    WD_SK_BTN_IMPORT,
    WD_SK_BTN_EXPORT,
    /* about page */
    WD_SK_BTN_ABOUT_GITHUB,
    WD_SK_BTN_ABOUT_UPDATE,
    /* search box + result rows */
    WD_SK_SEARCH,
    WD_SK_SEARCH_RESULT_BASE,
    WD_SK_SEARCH_RESULT_END = WD_SK_SEARCH_RESULT_BASE + WD_SETTINGS_SEARCH_MAX,
    /* footer buttons */
    WD_SK_BTN_APPLY = WD_SK_SEARCH_RESULT_END,
    WD_SK_BTN_CLOSE,
    /* file browser (import / export / icon pack / icon file) */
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
    WD_BROWSE_ICON_PACK,
    WD_BROWSE_ICON_FILE,
} WdBrowseMode;

typedef struct WdSettings {
    WaylandState *wl;
    WaydockConfig *cfg;     /* config being displayed/edited (draft while open) */
    WaydockConfig *live;    /* applied config (owned by main) */
    WaydockConfig draft;    /* staged edits; discarded when not applied */
    bool has_draft;
    WdOutput *output;       /* monitor the dialog is shown on */

    struct wl_surface *surface;
    struct xdg_surface *xdg_surface;
    struct xdg_toplevel *xdg_toplevel;
    bool configured;
    int width, height;      /* logical size */
    uint32_t input_serial;  /* last pointer button serial (for xdg move) */

    /* Double-buffered shm surfaces: a buffer is only reused after the
     * compositor sent wl_buffer.release for it. A single buffer stalls because
     * the compositor keeps the current surface buffer referenced until a new
     * buffer is committed. */
    struct wl_buffer *buffers[2];
    void *shm_data[2];
    size_t shm_size;
    int buf_pw, buf_ph;
    bool buf_busy[2];
    int buf_index;
    bool redraw_pending;

    bool visible;
    bool has_pointer;
    int pointer_x, pointer_y;
    int hover;              /* widget under pointer, -1 = none */
    int drag;               /* slider being dragged, -1 = none */

    int tab;                /* active sidebar category */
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

    /* In-dialog file browser state (import / export / icon pack / icon). */
    WdBrowseMode browse_mode;
    char browse_dir[WD_SETTINGS_PATH_MAX];
    WdSettingsBrowseEntry browse_entries[WD_SETTINGS_BROWSE_MAX];
    int browse_count;
    int browse_selected;
    int browse_scroll;
    bool export_editing;
    char export_name[WD_SETTINGS_NAME_MAX];
    int export_cursor;

    /* Launcher page form state (field: 0 = none, 1 = name, 2 = icon, 3 = cmd). */
    int launcher_edit_field;
    char l_name[WD_SETTINGS_NAME_MAX];
    char l_icon[WD_SETTINGS_NAME_MAX];
    char l_cmd[WD_SETTINGS_CMD_MAX];
    int l_cursor;
    int launcher_page;

    /* Icons page form state (field: 0 = none, 1 = app id, 2 = icon). */
    int icon_edit_field;
    char i_app[WD_SETTINGS_NAME_MAX];
    char i_icon[WD_SETTINGS_CMD_MAX];
    int i_cursor;
    int icon_page;
    int widget_page;

    /* Settings search box state and matched tab indices. */
    bool search_active;
    char search_buf[64];
    int search_cursor;
    int search_hits[WD_SETTINGS_SEARCH_MAX];
    int search_hit_count;

    /* Custom accent color hex field state. */
    bool accent_editing;
    char accent_buf[16];
    int accent_cursor;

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
/* Open the dialog on the widgets/components page. */
void settings_open_widgets(WdSettings *s, WdOutput *output);
void settings_close(WdSettings *s);
void settings_render(WdSettings *s);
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
