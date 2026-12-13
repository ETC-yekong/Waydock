#ifndef WAYDOCK_APP_H
#define WAYDOCK_APP_H

#include <stdbool.h>

/* A parsed application entry, backed by a .desktop file. */
typedef struct {
    char *id;           /* desktop file basename without .desktop */
    char *name;         /* localized Name */
    char *generic;      /* GenericName, may be NULL */
    char *icon;         /* Icon key, may be NULL */
    char *exec;         /* Exec key */
    char *path;         /* full path of the .desktop file */
    char *wm_class;     /* StartupWMClass if present, else NULL */
} WdApp;

/* Resolve a pinned entry string into a .desktop file path.
 * Accepts: a desktop id ("firefox"), an absolute path, or a bare id.
 * Returns a malloc'd path or NULL. */
char *app_resolve_desktop(const char *entry);

/* Parse a .desktop file into a WdApp. Returns false on failure. */
bool app_parse(const char *desktop_path, WdApp *app);

/* Free a WdApp. */
void app_free(WdApp *app);

/* Launch the app described by `app`. Returns true if spawn succeeded. */
bool app_launch(const WdApp *app);

/* Best-effort: return the icon name for an app. */
const char *app_icon_name(const WdApp *app);

#endif
