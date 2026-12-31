#ifndef WSAP_UI_THEME_CATALOG_H
#define WSAP_UI_THEME_CATALOG_H

#include "ui/theme/import.h"

/* Search metadata for one installable package. */
typedef struct wsap_theme_result {
    char label[192];
    char source[224];
    char url[1024];
    bool zed;
    bool needs_metadata;
    int rank;
} wsap_theme_result;

/* Completed search or download. The job owns the results and variants. */
typedef struct wsap_theme_response {
    char status[128];
    size_t count;
    wsap_theme_result results[60];
    wsap_theme_entry *variants;
} wsap_theme_response;

typedef struct wsap_theme_job wsap_theme_job;

/* Starts a worker with a copy of the query or selection. Returns NULL on
 * startup failure. Release the job even if the picker closes early. */
wsap_theme_job *wsap_theme_search_async(const char *query);
wsap_theme_job *wsap_theme_download_async(const wsap_theme_result *selection);

/* Returns NULL while pending. The result is valid until the job is released. */
const wsap_theme_response *wsap_theme_job_poll(const wsap_theme_job *job);

/* Drops the caller's reference without waiting for network I/O. */
void wsap_theme_job_release(wsap_theme_job *job);

#endif
