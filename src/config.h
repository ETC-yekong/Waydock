#ifndef WAYDOCK_CONFIG_H
#define WAYDOCK_CONFIG_H

#include <stdbool.h>
#include <stdint.h>

/* Dock position along a screen edge. */
typedef enum {
    WD_POS_BOTTOM = 0,
    WD_POS_TOP,
    WD_POS_LEFT,
    WD_POS_RIGHT,
} WdPosition;

/* Alignment of the dock along its axis. */
typedef enum {
    WD_ALIGN_CENTER = 0,
    WD_ALIGN_START,
    WD_ALIGN_END,
} WdAlignment;

/* Layer-shell layer. */
typedef enum {
    WD_LAYER_BOTTOM = 0,
    WD_LAYER_TOP,
    WD_LAYER_OVERLAY,
} WdLayer;

/* Icon rendering style. */
typedef enum {
    WD_ICON_STYLE_SYMBOLIC = 0, /* use -symbolic variants when available */
    WD_ICON_STYLE_FULL,         /* full color icons */
} WdIconStyle;

/* Dock background visual effect. */
typedef enum {
    WD_EFFECT_NONE = 0,      /* plain translucent color */
    WD_EFFECT_ACRYLIC,       /* acrylic: frosted dark grain + edge highlight */
    WD_EFFECT_FROSTED,       /* frosted glass: lighter, milky sheen */
    WD_EFFECT_LIQUID,        /* liquid glass: glossy specular + refraction */
} WdEffect;

typedef struct {
    /* position & size */
    WdPosition position;
    WdAlignment alignment;
    WdLayer layer;
    int width;          /* dock length along its axis; 0 = auto-fit content */
    int thickness;      /* dock thickness (height for horizontal, width for vertical) */
    int icon_size;      /* rendered icon size in px */
    int icon_spacing;   /* gap between icons in px */
    int padding;        /* inner padding around the icon group */
    int margin;         /* gap from screen edge */
    int corner_radius;

    /* colors (0xRRGGBBAA) */
    uint32_t bg_color;
    uint32_t accent_color;  /* UI accent / selection color */

    /* behavior */
    bool show_pinned;       /* show pinned launchers even when not running */
    bool show_running;      /* show running applications */
    bool show_window_count; /* badge with the number of open windows */
    bool click_activate;    /* activate window on click when possible */
    bool animations;        /* hover magnify + launch bounce animations */
    /* Add the built-in settings widget at the end of the dock on load when
     * the layout does not already contain it. Removing the widget through
     * Waydock clears this flag so it stays removed. */
    bool settings_widget;

    /* icon theme */
    char *icon_theme;       /* NULL = system default */
    char *icon_pack;        /* custom icon pack directory, NULL = theme */
    WdIconStyle icon_style;
    int icon_theme_size;    /* requested theme size for icon lookup */

    /* background visual effect */
    WdEffect effect;

    /* pinned applications: .desktop file ids, absolute paths, or app ids */
    char **pinned;
    int pinned_count;

    /* launcher ("program dock") entries, stored as "name|icon|command". */
    char **launchers;
    int launcher_count;

    /* Canonical dock layout entries, in display order. Formats:
     *   app|<desktop id or app id>
     *   launcher|<name>|<icon>|<command>
     *   widget|<datetime|sysmon|trash|downloads|settings>
     *   divider
     * Legacy [launchers]/[pinned] lists are migrated into this at load. */
    char **layout;
    int layout_count;

    /* Per-app icon overrides: "app|<app id>|<icon path or name>". */
    char **icon_overrides;
    int icon_override_count;

    /* output */
    char *output;           /* output name, NULL = default output */

    /* background */
    bool has_background;
    char *background_image; /* NULL = solid color background */
} WaydockConfig;

/* Load configuration from `path`. On failure returns false and fills *err
 * (if non-NULL) with a static error string. */
bool config_load(WaydockConfig *cfg, const char *path, const char **err);

/* Load from the first existing path among: $XDG_CONFIG_HOME/waydock/waydock.conf,
 * ~/.config/waydock/waydock.conf, or /etc/waydock/waydock.conf. */
bool config_load_default(WaydockConfig *cfg, const char **err);

/* Ensure the built-in settings widget entry is present when enabled. */
void config_ensure_settings_widget(WaydockConfig *cfg);

/* Resolve the effective config file path (see config_load_default), or NULL
 * if none exists. The pointer is valid until the next call. */
const char *config_default_path(void);

/* Preferred path to write a config file to when none exists yet:
 * $XDG_CONFIG_HOME/waydock/waydock.conf or ~/.config/waydock/waydock.conf.
 * The returned pointer is valid until the next call. */
const char *config_default_write_path(void);

/* Free everything owned by cfg and reset it to defaults. */
void config_free(WaydockConfig *cfg);

/* Deep-copy `src` into `dst`. `dst` is overwritten (it must not hold
 * allocations that need freeing). */
void config_copy(WaydockConfig *dst, const WaydockConfig *src);

/* Replace the contents of `dst` with a deep copy of `src`, freeing `dst`'s
 * previous allocations. */
void config_assign(WaydockConfig *dst, const WaydockConfig *src);

/* Fill cfg with built-in defaults. */
void config_set_defaults(WaydockConfig *cfg);

/* Add an entry to the pinned list (if not already present). The string is
 * copied. Returns 0 on success, 1 if already present. */
int config_pin(WaydockConfig *cfg, const char *entry);

/* Remove an entry from the pinned list. Returns 0 if removed, 1 if absent. */
int config_unpin(WaydockConfig *cfg, const char *entry);

/* Set the contents of the pinned list (replacing it). n==0 clears it. */
void config_set_pinned(WaydockConfig *cfg, char **entries, int n);

/* Get the current pinned list contents. Returns NULL if none. The returned
 * pointer is owned by cfg. */
char **config_get_pinned(const WaydockConfig *cfg, int *n);

/* Add/remove a launcher entry ("name|icon|command"). add returns 0 on
 * success, 1 if invalid or already present. remove returns 0 if removed. */
int config_launcher_add(WaydockConfig *cfg, const char *entry);
int config_launcher_remove(WaydockConfig *cfg, const char *entry);

/* Get the launcher list contents. Returns NULL if none. Owned by cfg. */
char **config_get_launchers(const WaydockConfig *cfg, int *n);

/* ---- dock layout entry editing ---- */

/* Append `entry` unless an identical entry already exists.
 * Returns 0 if added, 1 if invalid or already present. */
int config_layout_add(WaydockConfig *cfg, const char *entry);
/* Append `entry` unconditionally (used for separators). Returns 0. */
int config_layout_append(WaydockConfig *cfg, const char *entry);
/* Remove the first entry equal to `entry`. Returns 0 if removed. */
int config_layout_remove(WaydockConfig *cfg, const char *entry);
/* Remove the entry at index idx. */
void config_layout_remove_at(WaydockConfig *cfg, int idx);
/* Insert `entry` at index idx (clamped to the current range). */
void config_layout_insert_at(WaydockConfig *cfg, int idx, const char *entry);
/* Replace the entire layout list with copies of `entries` (n items). */
void config_layout_set(WaydockConfig *cfg, char **entries, int n);

/* ---- per-app icon overrides ---- */

/* Look up the override icon for `app`; returns pointer inside the stored
 * entry (valid until the config is modified) or NULL. */
const char *config_icon_override(const WaydockConfig *cfg, const char *app);
/* Add or update the override for `app`. Returns 0 on success. */
int config_icon_override_set(WaydockConfig *cfg, const char *app,
                             const char *icon);
/* Remove the override for `app`. Returns 0 if removed. */
int config_icon_override_remove(WaydockConfig *cfg, const char *app);

/* Write the whole configuration back to `path` (for the settings GUI and
 * pin/unpin persistence). Returns 0 on success. */
int config_save(const WaydockConfig *cfg, const char *path);

#endif
