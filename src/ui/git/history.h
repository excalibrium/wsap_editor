#ifndef WSAP_UI_GIT_HISTORY_H
#define WSAP_UI_GIT_HISTORY_H

#include "ui/workspace.h"

/* Maximum number of commits per graph or History request. */
#define WSAP_GRAPH_COMMIT_LIMIT 200u

/* The state of one cached metadata walk. */
typedef enum wsap_history_state {
    WSAP_HISTORY_LOADING,
    WSAP_HISTORY_READY,
    WSAP_HISTORY_ERROR,
} wsap_history_state;

/* Requests the current HEAD's history, optionally for a repository-relative
 * file. On success, the rows remain valid until the next request or clear. */
wsap_history_state wsap_history_list_request(wsap_ide *ide, const char *path,
                                             const wsap_git_commit_info **rows, size_t *count);

/* Returns true if the pending or displayed list still represents the
 * repository's HEAD. A failed request can be retried on the next refresh. */
bool wsap_history_list_current(const wsap_ide *ide);

/* Copy known totals immediately, and queue any remaining commits in display order. */
void wsap_history_request(wsap_ide *ide, wsap_git_commit_info *commits, size_t count);
/* Returns true until the UI consumes both metadata and change totals. */
bool wsap_history_pending(const wsap_ide *ide);
/* Displays completed history and applies new totals to the graph and panel. */
bool wsap_history_poll(wsap_ide *ide);
/* Releases cached results and signals outstanding workers to stop. */
void wsap_history_clear(wsap_ide *ide);

#endif
