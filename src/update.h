#ifndef WAYDOCK_UPDATE_H
#define WAYDOCK_UPDATE_H

#include <stdbool.h>

/* Check GitHub releases for a newer version. The HTTP request runs in the
 * background (curl/wget) and caches its JSON answer; update_poll() parses the
 * cache and updates the status. Force=true bypasses the cache age check. */
void update_check_async(bool force);

/* Re-read the cached release answer. Returns true when the result/status
 * changed and the UI should be refreshed. */
bool update_poll(void);

bool update_available(void);
const char *update_latest_version(void); /* e.g. "v0.1.3", NULL if unknown */
const char *update_latest_url(void);     /* release page URL, or NULL */
const char *update_status(void);         /* human-readable Chinese status */

#endif
