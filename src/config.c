#include "config.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
    cfg->border_color = 0x89b4faFF;
    cfg->border_width = 0;

    cfg->show_pinned = false;   /* default: only running apps */
    cfg->show_running = true;
    cfg->show_window_count = true;
    cfg->click_activate = true;

    cfg->icon_theme = NULL;
    cfg->icon_style = WD_ICON_STYLE_SYMBOLIC;
    cfg->icon_theme_size = 48;

    cfg->pinned = NULL;
    cfg->pinned_count = 0;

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
        else if (!strcmp(key, "border-color")) return parse_color(value, &cfg->border_color);
        else if (!strcmp(key, "border-width")) return parse_int(value, &cfg->border_width);
        else if (!strcmp(key, "corner-radius")) return parse_int(value, &cfg->corner_radius);
        else return -1;
        return 0;
    }
    if (!strcmp(section, "icons")) {
        if (!strcmp(key, "theme")) set_str(&cfg->icon_theme, value);
        else if (!strcmp(key, "style")) {
            if (!strcmp(value, "symbolic")) cfg->icon_style = WD_ICON_STYLE_SYMBOLIC;
            else if (!strcmp(value, "full")) cfg->icon_style = WD_ICON_STYLE_FULL;
            else return -1;
        } else if (!strcmp(key, "theme-size")) return parse_int(value, &cfg->icon_theme_size);
        else return -1;
        return 0;
    }
    if (!strcmp(section, "behavior")) {
        if (!strcmp(key, "show-pinned")) return parse_bool(value, &cfg->show_pinned);
        else if (!strcmp(key, "show-running")) return parse_bool(value, &cfg->show_running);
        else if (!strcmp(key, "show-window-count")) return parse_bool(value, &cfg->show_window_count);
        else if (!strcmp(key, "click-activate")) return parse_bool(value, &cfg->click_activate);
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
    return -1;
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
    if (!ok && err) *err = errbuf;
    return ok;
}

bool config_load_default(WaydockConfig *cfg, const char **err) {
    const char *xdg = getenv("XDG_CONFIG_HOME");
    char path[512];
    if (xdg && *xdg) {
        snprintf(path, sizeof(path), "%s/waydock/waydock.conf", xdg);
        if (config_load(cfg, path, err)) return true;
    }
    const char *home = getenv("HOME");
    if (home && *home) {
        snprintf(path, sizeof(path), "%s/.config/waydock/waydock.conf", home);
        if (config_load(cfg, path, err)) return true;
    }
    snprintf(path, sizeof(path), "/etc/waydock/waydock.conf");
    if (config_load(cfg, path, err)) return true;
    return false;
}

void config_free(WaydockConfig *cfg) {
    free(cfg->icon_theme);
    free(cfg->output);
    free(cfg->background_image);
    for (int i = 0; i < cfg->pinned_count; i++) free(cfg->pinned[i]);
    free(cfg->pinned);
    config_set_defaults(cfg);
}
