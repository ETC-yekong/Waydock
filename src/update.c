#define _GNU_SOURCE
#include "update.h"

#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#ifndef WAYDOCK_VERSION
#define WAYDOCK_VERSION "0.0.0"
#endif

#define UPDATE_REPO_API \
    "https://api.github.com/repos/ETC-yekong/Waydock/releases/latest"
#define UPDATE_CACHE_MAX_AGE (6 * 3600)

static char g_latest[64];
static char g_url[512];
static char g_status[192] = "尚未检查更新";
static bool g_available;
static bool g_have_result;
static time_t g_cache_mtime;
static time_t g_check_started;

static char *update_cache_path(void) {
    const char *cache = getenv("XDG_CACHE_HOME");
    const char *home = getenv("HOME");
    if (cache && *cache)
        return g_build_filename(cache, "waydock", "latest-release.json", NULL);
    if (home && *home)
        return g_build_filename(home, ".cache", "waydock",
                                "latest-release.json", NULL);
    return g_build_filename(g_get_tmp_dir(), "waydock-latest-release.json",
                            NULL);
}

static const char *skip_ws(const char *p) {
    while (p && *p && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))
        p++;
    return p;
}

/* Extract "key": "value" from a JSON object. Returns malloc'd string. */
static char *json_string(const char *json, const char *key) {
    char pattern[128];
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    const char *p = strstr(json, pattern);
    if (!p) return NULL;
    p += strlen(pattern);
    p = skip_ws(p);
    if (*p != ':') return NULL;
    p++;
    p = skip_ws(p);
    if (*p != '"') return NULL;
    p++;
    const char *start = p;
    while (*p && *p != '"') {
        if (*p == '\\' && p[1]) p++;
        p++;
    }
    if (*p != '"') return NULL;
    return g_strndup(start, (gsize)(p - start));
}

static void version_parts(const char *v, int parts[3], bool *prerelease) {
    parts[0] = parts[1] = parts[2] = 0;
    *prerelease = false;
    if (!v) return;
    if (*v == 'v' || *v == 'V') v++;
    for (int i = 0; i < 3 && *v; i++) {
        int n = 0;
        while (*v >= '0' && *v <= '9') {
            n = n * 10 + (*v - '0');
            v++;
        }
        parts[i] = n;
        if (*v == '.') v++;
        else break;
    }
    *prerelease = strchr(v, '-') != NULL || strchr(v, '+') != NULL;
}

/* > 0 when latest is newer than current. */
static int version_cmp(const char *latest, const char *current) {
    int lp[3], cp[3];
    bool lpre, cpre;
    version_parts(latest, lp, &lpre);
    version_parts(current, cp, &cpre);
    for (int i = 0; i < 3; i++) {
        if (lp[i] != cp[i]) return lp[i] > cp[i] ? 1 : -1;
    }
    if (lpre != cpre) return lpre ? -1 : 1;
    return 0;
}

static bool parse_cache_file(const char *path) {
    char *json = NULL;
    gsize len = 0;
    if (!g_file_get_contents(path, &json, &len, NULL) || !json || len == 0) {
        g_free(json);
        return false;
    }
    char *tag = json_string(json, "tag_name");
    char *url = json_string(json, "html_url");
    bool ok = false;
    if (tag && *tag) {
        g_strlcpy(g_latest, tag, sizeof(g_latest));
        g_strlcpy(g_url, url ? url : "", sizeof(g_url));
        if (version_cmp(tag, WAYDOCK_VERSION) > 0) {
            g_available = true;
            snprintf(g_status, sizeof(g_status), "发现新版本 %s", tag);
        } else {
            g_available = false;
            snprintf(g_status, sizeof(g_status), "已是最新版本");
        }
        ok = true;
    } else {
        g_available = false;
        snprintf(g_status, sizeof(g_status), "检查更新失败");
    }
    g_free(tag);
    g_free(url);
    g_free(json);
    return ok;
}

bool update_poll(void) {
    char *path = update_cache_path();
    struct stat st;
    bool changed = false;
    if (stat(path, &st) != 0) {
        if (g_check_started && time(NULL) - g_check_started > 15) {
            g_check_started = 0;
            snprintf(g_status, sizeof(g_status),
                     "检查更新失败（网络不可用或已限流）");
            changed = true;
        }
        g_free(path);
        return changed;
    }
    if (!g_have_result || st.st_mtime != g_cache_mtime) {
        g_cache_mtime = st.st_mtime;
        g_have_result = true;
        parse_cache_file(path);
        g_check_started = 0;
        changed = true;
    }
    if (!changed && g_check_started &&
        time(NULL) - g_check_started > 15) {
        g_check_started = 0;
        snprintf(g_status, sizeof(g_status), "检查更新失败（网络不可用或已限流）");
        changed = true;
    }
    g_free(path);
    return changed;
}

void update_check_async(bool force) {
    char *cache = update_cache_path();
    char *dir = g_path_get_dirname(cache);
    g_mkdir_with_parents(dir, 0755);
    struct stat st;
    time_t now = time(NULL);
    if (!force && stat(cache, &st) == 0 &&
        now - st.st_mtime < UPDATE_CACHE_MAX_AGE) {
        g_free(dir);
        g_free(cache);
        return;
    }

    char *tmp = g_strconcat(cache, ".tmp", NULL);
    char *qapi = g_shell_quote(UPDATE_REPO_API);
    char *qtmp = g_shell_quote(tmp);
    char *qcache = g_shell_quote(cache);
    char *cmd = g_strdup_printf(
        "(curl -fsSL --max-time 12 -H 'User-Agent: waydock' "
        "-H 'Accept: application/vnd.github+json' "
        "%s -o %s || wget -qO %s --timeout=12 %s) && mv -f %s %s",
        qapi, qtmp, qtmp, qapi, qtmp, qcache);
    GError *err = NULL;
    if (!g_spawn_command_line_async(cmd, &err)) {
        snprintf(g_status, sizeof(g_status), "无法启动更新检查（需要 curl 或 wget）");
        g_check_started = 0;
        if (err) g_clear_error(&err);
    } else {
        snprintf(g_status, sizeof(g_status), "正在检查更新…");
        g_check_started = now;
    }
    g_free(cmd);
    g_free(qcache);
    g_free(qtmp);
    g_free(qapi);
    g_free(tmp);
    g_free(dir);
    g_free(cache);
}

bool update_available(void) { return g_available; }
const char *update_latest_version(void) {
    return g_latest[0] ? g_latest : NULL;
}
const char *update_latest_url(void) { return g_url[0] ? g_url : NULL; }
const char *update_status(void) { return g_status; }
