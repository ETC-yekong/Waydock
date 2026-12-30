#include "config.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

void config_set_defaults(WaydockConfig *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->position = WD_POS_BOTTOM;
    cfg->alignment = WD_ALIGN_CENTER;
    cfg->layer = WD_LAYER_TOP;
    cfg->width = 0;
    cfg->thickness = 64;
    cfg->icon_size = 48;
    cfg->icon_spacing = 8;
    cfg->padding = 8;
    cfg->margin = 0;
    cfg->corner_radius = 12;

    cfg->bg_color = 0x1e1e2eCC;    /* dark, semi-transparent */
    cfg->accent_color = 0x3584E4FF; /* default blue accent */

    cfg->show_pinned = false;   /* default: only running apps */
    cfg->show_running = true;
    cfg->show_window_count = true;
    cfg->click_activate = true;
    cfg->animations = true;
    cfg->settings_widget = true;

    cfg->icon_theme = NULL;
    cfg->icon_pack = NULL;
    cfg->icon_style = WD_ICON_STYLE_SYMBOLIC;
    cfg->icon_theme_size = 48;

    cfg->effect = WD_EFFECT_NONE;

    cfg->pinned = NULL;
    cfg->pinned_count = 0;

    cfg->launchers = NULL;
    cfg->launcher_count = 0;

    cfg->layout = NULL;
    cfg->layout_count = 0;

    cfg->icon_overrides = NULL;
    cfg->icon_override_count = 0;

    cfg->output = NULL;

    cfg->has_background = true;
    cfg->background_image = NULL;
}

static char *trim(char *s) {
    while (isspace((unsigned char)*s)) s++;
    char *end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) end--;
    *end = '\0';
    return s;
}

static void strip_comment(char *s) {
    char *c = strchr(s, '#');
    if (c) *c = '\0';
    c = strchr(s, ';');
    if (c) *c = '\0';
}

static int parse_bool(const char *v, bool *out) {
    if (!strcasecmp(v, "true") || !strcasecmp(v, "yes") || !strcmp(v, "1") ||
        !strcasecmp(v, "on")) {
        *out = true;
        return 0;
    }
    if (!strcasecmp(v, "false") || !strcasecmp(v, "no") || !strcmp(v, "0") ||
        !strcasecmp(v, "off")) {
        *out = false;
        return 0;
    }
    return -1;
}

static int parse_int(const char *v, int *out) {
    char *end = NULL;
    long n = strtol(v, &end, 10);
    if (end == v || *end != '\0') return -1;
    *out = (int)n;
    return 0;
}

/* Parse an 0xRRGGBBAA / #RRGGBBAA / RRGGBBAA / RRGGBB color. */
static int parse_color(const char *v, uint32_t *out) {
    const char *p = v;
    if (*p == '#') p++;
    if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) p += 2;

    size_t len = strlen(p);
    if (len != 6 && len != 8) return -1;
    for (size_t i = 0; i < len; i++) {
        if (!isxdigit((unsigned char)p[i])) return -1;
    }

    unsigned long val = strtoul(p, NULL, 16);
    if (len == 6) {
        val = (val << 8) | 0xFF; /* append opaque alpha */
    }
    *out = (uint32_t)val;
    return 0;
}

static void set_str(char **dst, const char *v) {
    free(*dst);
    /* Empty value means "unset". */
    *dst = (v && *v) ? strdup(v) : NULL;
}

static void append_pinned(WaydockConfig *cfg, const char *v) {
    cfg->pinned = realloc(cfg->pinned, (cfg->pinned_count + 1) * sizeof(char *));
    cfg->pinned[cfg->pinned_count++] = strdup(v);
}

static void append_launcher(WaydockConfig *cfg, const char *v) {
    cfg->launchers = realloc(cfg->launchers,
                             (cfg->launcher_count + 1) * sizeof(char *));
    cfg->launchers[cfg->launcher_count++] = strdup(v);
}

static void append_str(char ***arr, int *count, const char *v) {
    *arr = realloc(*arr, (size_t)(*count + 1) * sizeof(char *));
    (*arr)[(*count)++] = strdup(v);
}

/* Handle a key=value line under the given section. Returns 0 on success. */
static int apply_kv(WaydockConfig *cfg, const char *section, const char *key,
                    const char *value) {
    if (!strcmp(section, "dock")) {
        if (!strcmp(key, "position")) {
            if (!strcmp(value, "bottom")) cfg->position = WD_POS_BOTTOM;
            else if (!strcmp(value, "top")) cfg->position = WD_POS_TOP;
            else if (!strcmp(value, "left")) cfg->position = WD_POS_LEFT;
            else if (!strcmp(value, "right")) cfg->position = WD_POS_RIGHT;
            else return -1;
        } else if (!strcmp(key, "align")) {
            if (!strcmp(value, "center")) cfg->alignment = WD_ALIGN_CENTER;
            else if (!strcmp(value, "start") || !strcmp(value, "left") ||
                     !strcmp(value, "top")) cfg->alignment = WD_ALIGN_START;
            else if (!strcmp(value, "end") || !strcmp(value, "right") ||
                     !strcmp(value, "bottom")) cfg->alignment = WD_ALIGN_END;
            else return -1;
        } else if (!strcmp(key, "layer")) {
            if (!strcmp(value, "bottom")) cfg->layer = WD_LAYER_BOTTOM;
            else if (!strcmp(value, "top")) cfg->layer = WD_LAYER_TOP;
            else if (!strcmp(value, "overlay")) cfg->layer = WD_LAYER_OVERLAY;
            else return -1;
        } else if (!strcmp(key, "width")) return parse_int(value, &cfg->width);
        else if (!strcmp(key, "thickness")) return parse_int(value, &cfg->thickness);
        else if (!strcmp(key, "icon-size")) return parse_int(value, &cfg->icon_size);
        else if (!strcmp(key, "icon-spacing")) return parse_int(value, &cfg->icon_spacing);
        else if (!strcmp(key, "padding")) return parse_int(value, &cfg->padding);
        else if (!strcmp(key, "margin")) return parse_int(value, &cfg->margin);
        else if (!strcmp(key, "corner-radius")) return parse_int(value, &cfg->corner_radius);
        else if (!strcmp(key, "output")) set_str(&cfg->output, value);
        else if (!strcmp(key, "background")) {
            set_str(&cfg->background_image, value);
            cfg->has_background = true;
        } else return -1;
        return 0;
    }
    if (!strcmp(section, "style")) {
        if (!strcmp(key, "background-color")) return parse_color(value, &cfg->bg_color);
        else if (!strcmp(key, "accent-color")) return parse_color(value, &cfg->accent_color);
        /* Border rendering was removed in 0.0.6; keep accepting the old keys
         * so existing configuration files keep loading. */
        else if (!strcmp(key, "border-color") ||
                 !strcmp(key, "border-width")) return 0;
        else if (!strcmp(key, "corner-radius")) return parse_int(value, &cfg->corner_radius);
        else if (!strcmp(key, "effect")) {
            if (!strcmp(value, "none") || !strcmp(value, "solid")) cfg->effect = WD_EFFECT_NONE;
            else if (!strcmp(value, "acrylic")) cfg->effect = WD_EFFECT_ACRYLIC;
            else if (!strcmp(value, "frosted")) cfg->effect = WD_EFFECT_FROSTED;
            else if (!strcmp(value, "liquid")) cfg->effect = WD_EFFECT_LIQUID;
            else return -1;
        }
        else return -1;
        return 0;
    }
    if (!strcmp(section, "icons")) {
        if (!strcmp(key, "theme")) set_str(&cfg->icon_theme, value);
        else if (!strcmp(key, "pack")) set_str(&cfg->icon_pack, value);
        else if (!strcmp(key, "style")) {
            if (!strcmp(value, "symbolic")) cfg->icon_style = WD_ICON_STYLE_SYMBOLIC;
            else if (!strcmp(value, "full")) cfg->icon_style = WD_ICON_STYLE_FULL;
            else return -1;
        } else if (!strcmp(key, "theme-size")) return parse_int(value, &cfg->icon_theme_size);
        else if (!strcmp(key, "override")) {
            append_str(&cfg->icon_overrides, &cfg->icon_override_count, value);
        }
        else return -1;
        return 0;
    }
    if (!strcmp(section, "behavior")) {
        if (!strcmp(key, "show-pinned")) return parse_bool(value, &cfg->show_pinned);
        else if (!strcmp(key, "show-running")) return parse_bool(value, &cfg->show_running);
        else if (!strcmp(key, "show-window-count")) return parse_bool(value, &cfg->show_window_count);
        else if (!strcmp(key, "click-activate")) return parse_bool(value, &cfg->click_activate);
        else if (!strcmp(key, "animations")) return parse_bool(value, &cfg->animations);
        else if (!strcmp(key, "settings-widget"))
            return parse_bool(value, &cfg->settings_widget);
        else return -1;
        return 0;
    }
    if (!strcmp(section, "pinned")) {
        if (!strcmp(key, "app")) {
            append_pinned(cfg, value);
            return 0;
        }
        return -1;
    }
    if (!strcmp(section, "launchers")) {
        if (!strcmp(key, "entry")) {
            append_launcher(cfg, value);
            return 0;
        }
        return -1;
    }
    if (!strcmp(section, "layout")) {
        if (!strcmp(key, "entry")) {
            append_str(&cfg->layout, &cfg->layout_count, value);
            return 0;
        }
        return -1;
    }
    /* Older config_save() wrote background images in a separate section. Keep
     * reading that form while saving the canonical [dock] background key. */
    if (!strcmp(section, "background")) {
        if (!strcmp(key, "image")) {
            set_str(&cfg->background_image, value);
            cfg->has_background = true;
            return 0;
        }
        return -1;
    }
    return -1;
}

static void free_str_array(char **arr, int n) {
    if (!arr) return;
    for (int i = 0; i < n; i++) free(arr[i]);
    free(arr);
}

/* Convert legacy [launchers]/[pinned] lists into the unified layout list.
 * The layout list is canonical from then on; legacy lists are cleared. */
static void migrate_legacy_layout(WaydockConfig *cfg) {
    if (cfg->layout_count == 0 &&
        (cfg->launcher_count > 0 || cfg->pinned_count > 0)) {
        int cap = cfg->launcher_count + cfg->pinned_count +
                  ((cfg->launcher_count > 0 && cfg->pinned_count > 0) ? 1 : 0);
        char **arr = calloc((size_t)(cap > 0 ? cap : 1), sizeof(char *));
        int n = 0;
        for (int i = 0; i < cfg->launcher_count; i++) {
            const char *raw = cfg->launchers[i];
            size_t len = strlen(raw) + 10;
            char *buf = malloc(len);
            if (!buf) continue;
            snprintf(buf, len, "launcher|%s", raw);
            arr[n++] = buf;
        }
        if (cfg->launcher_count > 0 && cfg->pinned_count > 0)
            arr[n++] = strdup("divider");
        for (int i = 0; i < cfg->pinned_count; i++) {
            const char *raw = cfg->pinned[i];
            size_t len = strlen(raw) + 6;
            char *buf = malloc(len);
            if (!buf) continue;
            snprintf(buf, len, "app|%s", raw);
            arr[n++] = buf;
        }
        cfg->layout = arr;
        cfg->layout_count = n;
    }
    if (cfg->layout_count > 0) {
        free_str_array(cfg->pinned, cfg->pinned_count);
        cfg->pinned = NULL;
        cfg->pinned_count = 0;
        free_str_array(cfg->launchers, cfg->launcher_count);
        cfg->launchers = NULL;
        cfg->launcher_count = 0;
    }
}

/* Collapse the old single-metric widgets into the merged built-ins while
 * keeping their first position in the layout:
 *   clock/date -> datetime
 *   cpu/mem/disk/net/uptime/battery -> sysmon
 * Explicit datetime/sysmon entries are deduplicated against migrated ones. */
static const char *merged_widget_entry(const char *entry) {
    if (!entry || strncmp(entry, "widget|", 7) != 0) return NULL;
    const char *t = entry + 7;
    if (!strcmp(t, "clock") || !strcmp(t, "date") || !strcmp(t, "datetime"))
        return "widget|datetime";
    if (!strcmp(t, "cpu") || !strcmp(t, "mem") || !strcmp(t, "disk") ||
        !strcmp(t, "net") || !strcmp(t, "uptime") ||
        !strcmp(t, "battery") || !strcmp(t, "sysmon"))
        return "widget|sysmon";
    return NULL;
}

static void migrate_merged_widgets(WaydockConfig *cfg) {
    if (!cfg || cfg->layout_count <= 0 || !cfg->layout) return;
    char **out = calloc((size_t)cfg->layout_count, sizeof(char *));
    if (!out) return;
    bool have_datetime = false, have_sysmon = false;
    int n = 0;
    for (int i = 0; i < cfg->layout_count; i++) {
        char *entry = cfg->layout[i];
        const char *merged = merged_widget_entry(entry);
        if (!merged) {
            out[n++] = entry;
            continue;
        }
        bool *seen = !strcmp(merged, "widget|datetime") ? &have_datetime
                                                        : &have_sysmon;
        if (*seen) {
            free(entry);
            continue;
        }
        *seen = true;
        free(entry);
        char *copy = strdup(merged);
        if (copy) out[n++] = copy;
    }
    free(cfg->layout);
    cfg->layout = out;
    cfg->layout_count = n;
}

bool config_load(WaydockConfig *cfg, const char *path, const char **err) {
    FILE *f = fopen(path, "r");
    if (!f) {
        if (err) *err = "cannot open config file";
        return false;
    }

    char line[1024];
    char section[64] = "";
    int lineno = 0;
    bool ok = true;
    static char errbuf[256];

    while (fgets(line, sizeof(line), f)) {
        lineno++;
        char *s = trim(line);
        if (*s == '\0') continue;
        if (*s == '[') {
            char *close = strchr(s, ']');
            if (!close) {
                snprintf(errbuf, sizeof(errbuf), "line %d: missing ']'", lineno);
                ok = false;
                break;
            }
            *close = '\0';
            snprintf(section, sizeof(section), "%s", s + 1);
            continue;
        }

        strip_comment(s);
        s = trim(s);
        if (*s == '\0') continue;

        char *eq = strchr(s, '=');
        if (!eq) {
            snprintf(errbuf, sizeof(errbuf), "line %d: expected key=value", lineno);
            ok = false;
            break;
        }
        *eq = '\0';
        char *key = trim(s);
        char *value = trim(eq + 1);
        if (strlen(key) == 0) {
            snprintf(errbuf, sizeof(errbuf), "line %d: empty key", lineno);
            ok = false;
            break;
        }

        if (apply_kv(cfg, section, key, value) != 0) {
            snprintf(errbuf, sizeof(errbuf),
                     "line %d: unknown key/value '%s' in [%s]", lineno, key,
                     section);
            ok = false;
            break;
        }
    }

    fclose(f);
    if (ok) {
        migrate_legacy_layout(cfg);
        migrate_merged_widgets(cfg);
        config_ensure_settings_widget(cfg);
    }
    if (!ok && err) *err = errbuf;
    return ok;
}

/* Keep the built-in settings widget in the rightmost section by default.
 * An existing layout receives it once at load; removing it through Waydock
 * clears cfg->settings_widget and removes the layout entry, so it is not
 * added again. */
void config_ensure_settings_widget(WaydockConfig *cfg) {
    if (!cfg) return;
    bool have_widget = false;
    for (int i = 0; i < cfg->layout_count; i++) {
        if (cfg->layout[i] && !strcmp(cfg->layout[i], "widget|settings")) {
            have_widget = true;
            break;
        }
    }
    if (have_widget) {
        cfg->settings_widget = true;
        return;
    }
    if (!cfg->settings_widget) return;
    append_str(&cfg->layout, &cfg->layout_count, "widget|settings");
}

bool config_load_default(WaydockConfig *cfg, const char **err) {
    const char *path = config_default_path();
    if (path && config_load(cfg, path, err)) return true;
    return false;
}

/* Resolve the effective config file path: $XDG_CONFIG_HOME/waydock/waydock.conf,
 * else ~/.config/waydock/waydock.conf, else /etc/waydock/waydock.conf.
 * Returns NULL when none exists. The returned pointer is valid until the
 * next call. */
const char *config_default_path(void) {
    static char path[512];
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && *xdg) {
        snprintf(path, sizeof(path), "%s/waydock/waydock.conf", xdg);
        if (access(path, F_OK) == 0) return path;
    }
    const char *home = getenv("HOME");
    if (home && *home) {
        snprintf(path, sizeof(path), "%s/.config/waydock/waydock.conf", home);
        if (access(path, F_OK) == 0) return path;
    }
    snprintf(path, sizeof(path), "/etc/waydock/waydock.conf");
    if (access(path, F_OK) == 0) return path;
    return NULL;
}

const char *config_default_write_path(void) {
    static char path[512];
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && *xdg) {
        snprintf(path, sizeof(path), "%s/waydock/waydock.conf", xdg);
        return path;
    }
    const char *home = getenv("HOME");
    if (home && *home) {
        snprintf(path, sizeof(path), "%s/.config/waydock/waydock.conf", home);
        return path;
    }
    snprintf(path, sizeof(path), "/etc/waydock/waydock.conf");
    return path;
}

void config_free(WaydockConfig *cfg) {
    free(cfg->icon_theme);
    free(cfg->icon_pack);
    free(cfg->output);
    free(cfg->background_image);
    for (int i = 0; i < cfg->pinned_count; i++) free(cfg->pinned[i]);
    free(cfg->pinned);
    for (int i = 0; i < cfg->launcher_count; i++) free(cfg->launchers[i]);
    free(cfg->launchers);
    for (int i = 0; i < cfg->layout_count; i++) free(cfg->layout[i]);
    free(cfg->layout);
    for (int i = 0; i < cfg->icon_override_count; i++)
        free(cfg->icon_overrides[i]);
    free(cfg->icon_overrides);
    config_set_defaults(cfg);
}

void config_copy(WaydockConfig *dst, const WaydockConfig *src) {
    if (dst == src) return;
    *dst = *src;
    dst->icon_theme = src->icon_theme ? strdup(src->icon_theme) : NULL;
    dst->icon_pack = src->icon_pack ? strdup(src->icon_pack) : NULL;
    dst->output = src->output ? strdup(src->output) : NULL;
    dst->background_image =
        src->background_image ? strdup(src->background_image) : NULL;
    dst->pinned = NULL;
    dst->pinned_count = 0;
    if (src->pinned_count > 0) {
        dst->pinned = calloc((size_t)src->pinned_count, sizeof(char *));
        if (dst->pinned) {
            dst->pinned_count = src->pinned_count;
            for (int i = 0; i < src->pinned_count; i++)
                dst->pinned[i] =
                    src->pinned[i] ? strdup(src->pinned[i]) : NULL;
        }
    }
    dst->launchers = NULL;
    dst->launcher_count = 0;
    if (src->launcher_count > 0) {
        dst->launchers = calloc((size_t)src->launcher_count, sizeof(char *));
        if (dst->launchers) {
            dst->launcher_count = src->launcher_count;
            for (int i = 0; i < src->launcher_count; i++)
                dst->launchers[i] =
                    src->launchers[i] ? strdup(src->launchers[i]) : NULL;
        }
    }
    dst->layout = NULL;
    dst->layout_count = 0;
    if (src->layout_count > 0) {
        dst->layout = calloc((size_t)src->layout_count, sizeof(char *));
        if (dst->layout) {
            dst->layout_count = src->layout_count;
            for (int i = 0; i < src->layout_count; i++)
                dst->layout[i] =
                    src->layout[i] ? strdup(src->layout[i]) : NULL;
        }
    }
    dst->icon_overrides = NULL;
    dst->icon_override_count = 0;
    if (src->icon_override_count > 0) {
        dst->icon_overrides =
            calloc((size_t)src->icon_override_count, sizeof(char *));
        if (dst->icon_overrides) {
            dst->icon_override_count = src->icon_override_count;
            for (int i = 0; i < src->icon_override_count; i++)
                dst->icon_overrides[i] =
                    src->icon_overrides[i]
                        ? strdup(src->icon_overrides[i])
                        : NULL;
        }
    }
}

void config_assign(WaydockConfig *dst, const WaydockConfig *src) {
    if (dst == src) return;
    WaydockConfig tmp;
    config_copy(&tmp, src);
    config_free(dst);
    *dst = tmp;
}

/* ---- runtime pinned-list editing (right-click context menu) ---- */

int config_pin(WaydockConfig *cfg, const char *entry) {
    if (!entry || !*entry) return 1;
    for (int i = 0; i < cfg->pinned_count; i++)
        if (!strcmp(cfg->pinned[i], entry)) return 1;
    append_pinned(cfg, entry);
    return 0;
}

int config_unpin(WaydockConfig *cfg, const char *entry) {
    if (!entry || !*entry) return 1;
    for (int i = 0; i < cfg->pinned_count; i++) {
        if (!strcmp(cfg->pinned[i], entry)) {
            free(cfg->pinned[i]);
            memmove(&cfg->pinned[i], &cfg->pinned[i + 1],
                    (cfg->pinned_count - i - 1) * sizeof(char *));
            cfg->pinned_count--;
            return 0;
        }
    }
    return 1;
}

void config_set_pinned(WaydockConfig *cfg, char **entries, int n) {
    for (int i = 0; i < cfg->pinned_count; i++) free(cfg->pinned[i]);
    free(cfg->pinned);
    cfg->pinned = NULL;
    cfg->pinned_count = 0;
    for (int i = 0; i < n; i++) append_pinned(cfg, entries[i]);
}

char **config_get_pinned(const WaydockConfig *cfg, int *n) {
    if (n) *n = cfg->pinned_count;
    return cfg->pinned;
}

/* ---- runtime launcher editing (settings GUI) ---- */

int config_launcher_add(WaydockConfig *cfg, const char *entry) {
    if (!entry || !*entry) return 1;
    for (int i = 0; i < cfg->launcher_count; i++)
        if (!strcmp(cfg->launchers[i], entry)) return 1;
    append_launcher(cfg, entry);
    return 0;
}

int config_launcher_remove(WaydockConfig *cfg, const char *entry) {
    if (!entry || !*entry) return 1;
    for (int i = 0; i < cfg->launcher_count; i++) {
        if (!strcmp(cfg->launchers[i], entry)) {
            free(cfg->launchers[i]);
            memmove(&cfg->launchers[i], &cfg->launchers[i + 1],
                    (size_t)(cfg->launcher_count - i - 1) * sizeof(char *));
            cfg->launcher_count--;
            return 0;
        }
    }
    return 1;
}

char **config_get_launchers(const WaydockConfig *cfg, int *n) {
    if (n) *n = cfg->launcher_count;
    return cfg->launchers;
}

/* ---- dock layout entry editing ---- */

int config_layout_add(WaydockConfig *cfg, const char *entry) {
    if (!entry || !*entry) return 1;
    for (int i = 0; i < cfg->layout_count; i++)
        if (strcmp(cfg->layout[i], entry) == 0) return 1;
    append_str(&cfg->layout, &cfg->layout_count, entry);
    return 0;
}

int config_layout_append(WaydockConfig *cfg, const char *entry) {
    if (!entry || !*entry) return 1;
    append_str(&cfg->layout, &cfg->layout_count, entry);
    return 0;
}

void config_layout_remove_at(WaydockConfig *cfg, int idx) {
    if (idx < 0 || idx >= cfg->layout_count) return;
    free(cfg->layout[idx]);
    memmove(&cfg->layout[idx], &cfg->layout[idx + 1],
            (size_t)(cfg->layout_count - idx - 1) * sizeof(char *));
    cfg->layout_count--;
    if (cfg->layout_count == 0) {
        free(cfg->layout);
        cfg->layout = NULL;
    }
}

void config_layout_insert_at(WaydockConfig *cfg, int idx, const char *entry) {
    if (!entry || !*entry) return;
    if (idx < 0) idx = 0;
    if (idx > cfg->layout_count) idx = cfg->layout_count;
    cfg->layout = realloc(cfg->layout,
                          (size_t)(cfg->layout_count + 1) * sizeof(char *));
    if (!cfg->layout) return;
    memmove(&cfg->layout[idx + 1], &cfg->layout[idx],
            (size_t)(cfg->layout_count - idx) * sizeof(char *));
    cfg->layout[idx] = strdup(entry);
    cfg->layout_count++;
}

int config_layout_remove(WaydockConfig *cfg, const char *entry) {
    if (!entry || !*entry) return 1;
    for (int i = 0; i < cfg->layout_count; i++) {
        if (strcmp(cfg->layout[i], entry) == 0) {
            config_layout_remove_at(cfg, i);
            return 0;
        }
    }
    return 1;
}

void config_layout_set(WaydockConfig *cfg, char **entries, int n) {
    for (int i = 0; i < cfg->layout_count; i++) free(cfg->layout[i]);
    free(cfg->layout);
    cfg->layout = NULL;
    cfg->layout_count = 0;
    for (int i = 0; i < n; i++) {
        if (!entries[i] || !*entries[i]) continue;
        append_str(&cfg->layout, &cfg->layout_count, entries[i]);
    }
}

/* ---- per-app icon overrides ---- */

const char *config_icon_override(const WaydockConfig *cfg, const char *app) {
    if (!cfg || !app || !*app) return NULL;
    size_t al = strlen(app);
    for (int i = 0; i < cfg->icon_override_count; i++) {
        const char *e = cfg->icon_overrides[i];
        if (!e) continue;
        const char *bar = strchr(e, '|');
        if (!bar) continue;
        if ((size_t)(bar - e) == al && strncasecmp(e, app, al) == 0) {
            const char *icon = bar + 1;
            return *icon ? icon : NULL;
        }
    }
    return NULL;
}

int config_icon_override_set(WaydockConfig *cfg, const char *app,
                             const char *icon) {
    if (!app || !*app || !icon || !*icon) return 1;
    if (strchr(app, '|') || strchr(icon, '|')) return 1;
    size_t len = strlen(app) + 1 + strlen(icon) + 1;
    char *entry = malloc(len);
    if (!entry) return 1;
    snprintf(entry, len, "%s|%s", app, icon);

    size_t al = strlen(app);
    for (int i = 0; i < cfg->icon_override_count; i++) {
        const char *e = cfg->icon_overrides[i];
        if (!e) continue;
        const char *bar = strchr(e, '|');
        if (!bar) continue;
        if ((size_t)(bar - e) == al && strncasecmp(e, app, al) == 0) {
            /* Keep the original app-id spelling, replace only the icon. */
            size_t app_len = (size_t)(bar - e);
            size_t rlen = app_len + 1 + strlen(icon) + 1;
            char *repl = malloc(rlen);
            if (!repl) {
                free(entry);
                return 1;
            }
            memcpy(repl, e, app_len);
            repl[app_len] = '|';
            strcpy(repl + app_len + 1, icon);
            free(entry);
            free(cfg->icon_overrides[i]);
            cfg->icon_overrides[i] = repl;
            return 0;
        }
    }
    cfg->icon_overrides = realloc(
        cfg->icon_overrides,
        (size_t)(cfg->icon_override_count + 1) * sizeof(char *));
    if (!cfg->icon_overrides) {
        free(entry);
        return 1;
    }
    cfg->icon_overrides[cfg->icon_override_count++] = entry;
    return 0;
}

int config_icon_override_remove(WaydockConfig *cfg, const char *app) {
    if (!cfg || !app || !*app) return 1;
    size_t al = strlen(app);
    for (int i = 0; i < cfg->icon_override_count; i++) {
        const char *e = cfg->icon_overrides[i];
        if (!e) continue;
        const char *bar = strchr(e, '|');
        if (!bar) continue;
        if ((size_t)(bar - e) == al && strncasecmp(e, app, al) == 0) {
            free(cfg->icon_overrides[i]);
            memmove(&cfg->icon_overrides[i], &cfg->icon_overrides[i + 1],
                    (size_t)(cfg->icon_override_count - i - 1) *
                        sizeof(char *));
            cfg->icon_override_count--;
            if (cfg->icon_override_count == 0) {
                free(cfg->icon_overrides);
                cfg->icon_overrides = NULL;
            }
            return 0;
        }
    }
    return 1;
}

/* ---- persistence ---- */

static const char *pos_str(WdPosition p) {
    switch (p) {
    case WD_POS_BOTTOM: return "bottom";
    case WD_POS_TOP: return "top";
    case WD_POS_LEFT: return "left";
    case WD_POS_RIGHT: return "right";
    }
    return "bottom";
}

static const char *align_str(WdAlignment a) {
    switch (a) {
    case WD_ALIGN_CENTER: return "center";
    case WD_ALIGN_START: return "start";
    case WD_ALIGN_END: return "end";
    }
    return "center";
}

static const char *layer_str(WdLayer l) {
    switch (l) {
    case WD_LAYER_BOTTOM: return "bottom";
    case WD_LAYER_TOP: return "top";
    case WD_LAYER_OVERLAY: return "overlay";
    }
    return "bottom";
}

static const char *bool_str(bool b) { return b ? "true" : "false"; }

static const char *style_str(WdIconStyle s) {
    return s == WD_ICON_STYLE_SYMBOLIC ? "symbolic" : "full";
}

static const char *effect_str(WdEffect e) {
    switch (e) {
    case WD_EFFECT_ACRYLIC: return "acrylic";
    case WD_EFFECT_FROSTED: return "frosted";
    case WD_EFFECT_LIQUID: return "liquid";
    case WD_EFFECT_NONE:
    default: return "none";
    }
}

/* Write the whole configuration back to `path`. Returns 0 on success. */
int config_save(const WaydockConfig *cfg, const char *path) {
    FILE *f = fopen(path, "w");
    if (!f) return -1;

    fprintf(f, "# waydock configuration (written by waydock)\n\n");
    fprintf(f, "[dock]\n");
    fprintf(f, "position = %s\n", pos_str(cfg->position));
    fprintf(f, "align = %s\n", align_str(cfg->alignment));
    fprintf(f, "layer = %s\n", layer_str(cfg->layer));
    fprintf(f, "width = %d\n", cfg->width);
    fprintf(f, "thickness = %d\n", cfg->thickness);
    fprintf(f, "icon-size = %d\n", cfg->icon_size);
    fprintf(f, "icon-spacing = %d\n", cfg->icon_spacing);
    fprintf(f, "padding = %d\n", cfg->padding);
    fprintf(f, "margin = %d\n", cfg->margin);
    fprintf(f, "corner-radius = %d\n", cfg->corner_radius);
    if (cfg->output) fprintf(f, "output = %s\n", cfg->output);
    if (cfg->has_background && cfg->background_image)
        fprintf(f, "background = %s\n", cfg->background_image);
    fprintf(f, "\n");

    fprintf(f, "[style]\n");
    fprintf(f, "background-color = %08x\n", cfg->bg_color);
    fprintf(f, "accent-color = %08x\n", cfg->accent_color);
    fprintf(f, "effect = %s\n", effect_str(cfg->effect));
    fprintf(f, "\n");

    fprintf(f, "[icons]\n");
    if (cfg->icon_theme) fprintf(f, "theme = %s\n", cfg->icon_theme);
    if (cfg->icon_pack) fprintf(f, "pack = %s\n", cfg->icon_pack);
    for (int i = 0; i < cfg->icon_override_count; i++)
        fprintf(f, "override = %s\n", cfg->icon_overrides[i]);
    fprintf(f, "style = %s\n", style_str(cfg->icon_style));
    fprintf(f, "theme-size = %d\n", cfg->icon_theme_size);
    fprintf(f, "\n");

    fprintf(f, "[behavior]\n");
    fprintf(f, "show-pinned = %s\n", bool_str(cfg->show_pinned));
    fprintf(f, "show-running = %s\n", bool_str(cfg->show_running));
    fprintf(f, "show-window-count = %s\n", bool_str(cfg->show_window_count));
    fprintf(f, "click-activate = %s\n", bool_str(cfg->click_activate));
    fprintf(f, "animations = %s\n", bool_str(cfg->animations));
    fprintf(f, "settings-widget = %s\n", bool_str(cfg->settings_widget));
    fprintf(f, "\n");

    if (cfg->layout_count > 0) {
        fprintf(f, "\n[layout]\n");
        for (int i = 0; i < cfg->layout_count; i++)
            fprintf(f, "entry = %s\n", cfg->layout[i]);
    }

    return fclose(f) == 0 ? 0 : -1;
}
