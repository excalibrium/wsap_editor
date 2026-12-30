#ifndef WSAP_UI_GIT_HISTORY_H
#define WSAP_UI_GIT_HISTORY_H

#include "ui/workspace.h"

#define WSAP_GRAPH_COMMIT_LIMIT 200u

/* Copy known totals immediately, and queue any remaining commits in display order. */
void wsap_history_request(wsap_ide *ide, wsap_git_commit_info *commits, size_t count);
bool wsap_history_pending(const wsap_ide *ide);
/* Applies newly available commit totals to all graph tabs and the Git panel. */
bool wsap_history_poll(wsap_ide *ide);
void wsap_history_clear(wsap_ide *ide);

#endif
