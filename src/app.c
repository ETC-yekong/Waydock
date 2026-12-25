#include "app.h"

#include <ctype.h>
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Candidate search directories for .desktop files, in order. */
static const char *const data_dirs_hint[] = {
    "applications",
};

/* Build the XDG data search list: $XDG_DATA_HOME, then $XDG_DATA_DIRS.
 * Returns a ':'-separated string in a malloc'd buffer (caller frees). */
static char *build_data_dir_list(void) {
    const char *xdg_home = getenv("XDG_DATA_HOME");
    const char *xdg_dirs = getenv("XDG_DATA_DIRS");
    const char *home = getenv("HOME");
    char *dirs = NULL;

    if (xdg_home && *xdg_home) {
        dirs = g_strdup(xdg_home);
    } else if (home && *home) {
        dirs = g_strdup_printf("%s/.local/share", home);
    }

    /* Flatpak exports .desktop files into its own prefix, which is only in
     * XDG_DATA_DIRS when the session sourced flatpak's profile script. Add
     * the user and system export prefixes explicitly so Flatpak applications
     * and Flatpak software stores resolve here as well. */
    char *fp_user = NULL;
    if (xdg_home && *xdg_home) {
        fp_user = g_build_filename(xdg_home, "flatpak", "exports", "share",
                                   NULL);
    } else if (home && *home) {
        fp_user = g_build_filename(home, ".local", "share", "flatpak",
                                   "exports", "share", NULL);
    }
    if (fp_user) {
        char *joined = dirs ? g_strdup_printf("%s:%s", dirs, fp_user)
                            : g_strdup(fp_user);
        g_free(dirs);
        dirs = joined;
        g_free(fp_user);
    }
    {
        const char *sys = "/var/lib/flatpak/exports/share";
        if (!dirs || !strstr(dirs, sys)) {
            char *joined = dirs ? g_strdup_printf("%s:%s", dirs, sys)
                                : g_strdup(sys);
            g_free(dirs);
            dirs = joined;
        }
    }

    if (xdg_dirs && *xdg_dirs) {
        char *joined = dirs ? g_strdup_printf("%s:%s", dirs, xdg_dirs)
                            : g_strdup(xdg_dirs);
        g_free(dirs);
        dirs = joined;
    } else {
        char *joined = dirs
                           ? g_strdup_printf("%s:/usr/local/share:/usr/share",
                                             dirs)
                           : g_strdup("/usr/local/share:/usr/share");
        g_free(dirs);
        dirs = joined;
    }
    return dirs;
}

static char *find_in_data_dirs(const char *rel) {
    char *dirs = build_data_dir_list();
    if (!dirs) return NULL;

    char *found = NULL;
    char **parts = g_strsplit(dirs, ":", -1);
    for (int i = 0; parts[i]; i++) {
        if (*parts[i] == '\0') continue;
        for (size_t d = 0; d < G_N_ELEMENTS(data_dirs_hint); d++) {
            char *cand = g_build_filename(parts[i], data_dirs_hint[d], rel, NULL);
            if (g_file_test(cand, G_FILE_TEST_IS_REGULAR)) {
                found = cand;
                goto out;
            }
            g_free(cand);
        }
    }
out:
    g_strfreev(parts);
    g_free(dirs);
    return found;
}

/* Case-insensitive .desktop search across all XDG data dirs. Many apps report
 * an app_id whose case differs from the desktop file name (e.g. app_id "Code"
 * vs "code.desktop"). Returns a malloc'd path or NULL. */
static char *find_in_data_dirs_ci(const char *rel) {
    char *dirs = build_data_dir_list();
    if (!dirs) return NULL;

    char *found = NULL;
    char **parts = g_strsplit(dirs, ":", -1);
    for (int i = 0; parts[i] && !found; i++) {
        if (*parts[i] == '\0') continue;
        for (size_t d = 0; d < G_N_ELEMENTS(data_dirs_hint) && !found; d++) {
            char *dirpath = g_build_filename(parts[i], data_dirs_hint[d], NULL);
            GDir *gd = g_dir_open(dirpath, 0, NULL);
            if (gd) {
                const char *name;
                while ((name = g_dir_read_name(gd)) != NULL) {
                    if (!g_str_has_suffix(name, ".desktop")) continue;
                    if (g_ascii_strcasecmp(name, rel) == 0) {
                        found = g_build_filename(dirpath, name, NULL);
                        break;
                    }
                }
                g_dir_close(gd);
            }
            g_free(dirpath);
        }
    }
    g_strfreev(parts);
    g_free(dirs);
    return found;
}

/* Try to match `entry` against a desktop file by the StartupWMClass key.
 * Some apps (notably Electron/Chromium and others) report a window class
 * different from their .desktop id; the startup WM class is the authoritative
 * alias. Returns a malloc'd path or NULL. */
static char *find_desktop_by_wm_class(const char *wm_class) {
    char *dirs = build_data_dir_list();
    if (!dirs) return NULL;

    char *found = NULL;
    char **parts = g_strsplit(dirs, ":", -1);
    for (int i = 0; parts[i] && !found; i++) {
        if (*parts[i] == '\0') continue;
        for (size_t d = 0; d < G_N_ELEMENTS(data_dirs_hint) && !found; d++) {
            char *dirpath = g_build_filename(parts[i], data_dirs_hint[d], NULL);
            GDir *gd = g_dir_open(dirpath, 0, NULL);
            if (gd) {
                const char *name;
                while ((name = g_dir_read_name(gd)) != NULL) {
                    if (!g_str_has_suffix(name, ".desktop")) continue;
                    char *path = g_build_filename(dirpath, name, NULL);
                    GKeyFile *kf = g_key_file_new();
                    if (g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL)) {
                        char *swc = g_key_file_get_string(kf, "Desktop Entry",
                                                          "StartupWMClass", NULL);
                        if (swc) {
                            if (g_ascii_strcasecmp(swc, wm_class) == 0) {
                                found = path;
                                g_free(swc);
                                g_key_file_free(kf);
                                goto next_dir;
                            }
                            g_free(swc);
                        }
                    }
                    g_key_file_free(kf);
                    g_free(path);
                }
            next_dir:
                g_dir_close(gd);
            }
            g_free(dirpath);
        }
    }
    g_strfreev(parts);
    g_free(dirs);
    return found;
}

char *app_resolve_desktop(const char *entry) {
    if (!entry || !*entry) return NULL;

    /* Absolute path. */
    if (g_path_is_absolute(entry)) {
        return g_file_test(entry, G_FILE_TEST_IS_REGULAR) ? g_strdup(entry) : NULL;
    }

    /* Already ends in .desktop: exact and case-insensitive search. */
    if (g_str_has_suffix(entry, ".desktop")) {
        char *found = find_in_data_dirs(entry);
        if (found) return found;
        return find_in_data_dirs_ci(entry);
    }

    /* Bare id: exact, then case-insensitive, then StartupWMClass match. */
    char *rel = g_strdup_printf("%s.desktop", entry);
    char *found = find_in_data_dirs(rel);
    if (found) {
        g_free(rel);
        return found;
    }
    found = find_in_data_dirs_ci(rel);
    g_free(rel);
    if (found) return found;

    /* Falling back to StartupWMClass also lets us resolve common app_ids
     * like "Code" (Visual Studio Code) to code.desktop. */
    return find_desktop_by_wm_class(entry);
}

/* Strip quoting and unescape a .desktop Exec-style value into `out`.
 * Handles %-field removal minimally (%f %F %u %U %i %c %k are dropped). */
static void unescape_exec(const char *in, char *out, size_t outsz) {
    size_t o = 0;
    size_t n = strlen(in);
    for (size_t i = 0; i < n && o + 1 < outsz; i++) {
        char c = in[i];
        if (c == '%' && i + 1 < n) {
            char f = in[i + 1];
            if (f == 'f' || f == 'F' || f == 'u' || f == 'U' || f == 'i' ||
                f == 'c' || f == 'k' || f == '%') {
                if (f == '%') out[o++] = '%';
                i++; /* drop the field */
                continue;
            }
        }
        out[o++] = c;
    }
    out[o] = '\0';
}

/* Minimal .desktop key parser. Returns a newly allocated value for key, or NULL. */
static char *desktop_get(const char *path, const char *key) {
    FILE *f = fopen(path, "r");
    if (!f) return NULL;

    char line[2048];
    bool in_desktop = false;
    char *result = NULL;

    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';

        if (line[0] == '[') {
            in_desktop = !strcmp(line, "[Desktop Entry]");
            continue;
        }
        if (!in_desktop) continue;
        if (line[0] == '#' || line[0] == '\0') continue;

        /* localized keys like Name[zh_CN] */
        char *eq = strchr(line, '=');
        if (!eq) continue;
        char kbuf[256];
        size_t klen = (size_t)(eq - line);
        if (klen >= sizeof(kbuf)) continue;
        memcpy(kbuf, line, klen);
        kbuf[klen] = '\0';
        /* strip locale suffix */
        char *bracket = strchr(kbuf, '[');
        if (bracket) *bracket = '\0';

        if (strcmp(kbuf, key) == 0) {
            g_free(result);
            result = g_strdup(eq + 1);
        }
    }
    fclose(f);
    return result;
}

bool app_parse(const char *desktop_path, WdApp *app) {
    memset(app, 0, sizeof(*app));

    const char *base = strrchr(desktop_path, '/');
    base = base ? base + 1 : desktop_path;
    app->id = g_strdup(base);
    /* strip .desktop suffix for id */
    if (g_str_has_suffix(app->id, ".desktop")) {
        app->id[strlen(app->id) - 8] = '\0';
    }

    app->path = g_strdup(desktop_path);
    app->name = desktop_get(desktop_path, "Name");
    app->generic = desktop_get(desktop_path, "GenericName");
    app->icon = desktop_get(desktop_path, "Icon");
    app->exec = desktop_get(desktop_path, "Exec");
    app->wm_class = desktop_get(desktop_path, "StartupWMClass");

    /* Skip non-application entries. */
    char *type = desktop_get(desktop_path, "Type");
    bool ok_type = !type || !strcmp(type, "Application");
    g_free(type);
    if (!ok_type || !app->name || !app->exec) {
        app_free(app);
        return false;
    }
    return true;
}

void app_free(WdApp *app) {
    g_free(app->id);
    g_free(app->name);
    g_free(app->generic);
    g_free(app->icon);
    g_free(app->exec);
    g_free(app->path);
    g_free(app->wm_class);
    memset(app, 0, sizeof(*app));
}

bool app_launch(const WdApp *app) {
    if (!app->exec) return false;

    char cmd[4096];
    unescape_exec(app->exec, cmd, sizeof(cmd));

    char *wdir = NULL;
    GError *err = NULL;
    bool ok = g_spawn_command_line_async(cmd, &err);
    if (!ok) {
        g_printerr("waydock: failed to launch %s: %s\n", app->name,
                   err ? err->message : "unknown");
        g_clear_error(&err);
    }
    g_free(wdir);
    return ok;
}

const char *app_icon_name(const WdApp *app) {
    return app->icon ? app->icon : app->id;
}

bool app_launch_command(const char *cmd) {
    if (!cmd || !*cmd) return false;
    GError *err = NULL;
    bool ok = g_spawn_command_line_async(cmd, &err);
    if (!ok) {
        g_printerr("waydock: failed to run '%s': %s\n", cmd,
                   err ? err->message : "unknown");
        g_clear_error(&err);
    }
    return ok;
}

/* Extract the first shell token of `cmd` (handles simple quoting). */
static void first_token_of(const char *cmd, char *out, size_t outsz) {
    if (!out || outsz == 0) return;
    out[0] = '\0';
    if (!cmd) return;
    while (*cmd && isspace((unsigned char)*cmd)) cmd++;
    char quote = 0;
    if (*cmd == '"' || *cmd == '\'') quote = *cmd++;
    size_t o = 0;
    while (*cmd && o + 1 < outsz) {
        if (quote) {
            if (*cmd == quote) break;
        } else if (isspace((unsigned char)*cmd)) {
            break;
        }
        out[o++] = *cmd++;
    }
    out[o] = '\0';
}

/* Scan installed .desktop files for an Exec whose first token basename
 * matches `base`, filling name/icon from the first match. */
static bool match_command_desktop(const char *base,
                                  char *name_out, size_t name_sz,
                                  char *icon_out, size_t icon_sz) {
    char *dirs = build_data_dir_list();
    if (!dirs) return false;
    bool found = false;
    char **parts = g_strsplit(dirs, ":", -1);
    for (int i = 0; parts[i] && !found; i++) {
        if (*parts[i] == '\0') continue;
        for (size_t d = 0; d < G_N_ELEMENTS(data_dirs_hint) && !found; d++) {
            char *dirpath =
                g_build_filename(parts[i], data_dirs_hint[d], NULL);
            GDir *gd = g_dir_open(dirpath, 0, NULL);
            if (!gd) {
                g_free(dirpath);
                continue;
            }
            const char *fn;
            while ((fn = g_dir_read_name(gd)) != NULL) {
                if (!g_str_has_suffix(fn, ".desktop")) continue;
                char *path = g_build_filename(dirpath, fn, NULL);
                GKeyFile *kf = g_key_file_new();
                if (g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE,
                                              NULL)) {
                    char *type = g_key_file_get_string(
                        kf, "Desktop Entry", "Type", NULL);
                    bool ok_type = !type || !strcmp(type, "Application");
                    g_free(type);
                    if (ok_type) {
                        char *exec = g_key_file_get_string(
                            kf, "Desktop Entry", "Exec", NULL);
                        char tok[512];
                        first_token_of(exec, tok, sizeof(tok));
                        g_free(exec);
                        const char *tb = strrchr(tok, '/');
                        tb = tb ? tb + 1 : tok;
                        if (tok[0] && g_ascii_strcasecmp(tb, base) == 0) {
                            char *nm = g_key_file_get_locale_string(
                                kf, "Desktop Entry", "Name", NULL, NULL);
                            char *ic = g_key_file_get_string(
                                kf, "Desktop Entry", "Icon", NULL);
                            if (nm && name_out && name_sz)
                                g_strlcpy(name_out, nm, name_sz);
                            if (ic && icon_out && icon_sz)
                                g_strlcpy(icon_out, ic, icon_sz);
                            g_free(nm);
                            g_free(ic);
                            found = true;
                        }
                    }
                }
                g_key_file_free(kf);
                g_free(path);
                if (found) break;
            }
            g_dir_close(gd);
            g_free(dirpath);
        }
    }
    g_strfreev(parts);
    g_free(dirs);
    return found;
}

bool app_detect_command(const char *cmd, char *name_out, size_t name_sz,
                        char *icon_out, size_t icon_sz) {
    if (name_out && name_sz > 0) name_out[0] = '\0';
    if (icon_out && icon_sz > 0) icon_out[0] = '\0';
    if (!cmd || !*cmd) return false;
    char tok[512];
    first_token_of(cmd, tok, sizeof(tok));
    if (!tok[0]) return false;
    const char *base = strrchr(tok, '/');
    base = base ? base + 1 : tok;

    /* 1. Try the token (and the token without .desktop) as a desktop id. */
    char *desk = app_resolve_desktop(tok);
    if (!desk) {
        char id[512];
        g_strlcpy(id, base, sizeof(id));
        if (g_str_has_suffix(id, ".desktop")) {
            size_t l = strlen(id);
            if (l >= 8) id[l - 8] = '\0';
        }
        desk = app_resolve_desktop(id);
    }
    if (desk) {
        WdApp app;
        if (app_parse(desk, &app)) {
            if (name_out && name_sz > 0 && app.name)
                g_strlcpy(name_out, app.name, name_sz);
            const char *ic = app_icon_name(&app);
            if (icon_out && icon_sz > 0 && ic)
                g_strlcpy(icon_out, ic, icon_sz);
            app_free(&app);
            g_free(desk);
            return true;
        }
        g_free(desk);
    }

    /* 2. Scan installed desktop files for a matching Exec command. */
    if (match_command_desktop(base, name_out, name_sz, icon_out, icon_sz)) {
        if (icon_out && icon_sz > 0 && !icon_out[0])
            g_strlcpy(icon_out, base, icon_sz);
        return true;
    }

    /* 3. Fallback: use the command basename. */
    if (name_out && name_sz > 0) {
        g_strlcpy(name_out, base, name_sz);
        if (name_out[0])
            name_out[0] = (char)g_ascii_toupper(name_out[0]);
    }
    if (icon_out && icon_sz > 0) g_strlcpy(icon_out, base, icon_sz);
    return true;
}
