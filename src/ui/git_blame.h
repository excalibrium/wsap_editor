#ifndef WSAP_UI_GIT_BLAME_H
#define WSAP_UI_GIT_BLAME_H

#include "ui/workspace.h"

/* Queue inline attribution for the active editor unless it is already current. */
void wsap_ide_request_blame(wsap_ide *ide);

/* Remap cached history without reading the repository. Pass the frame time
 * for edits to coalesce large diffs, or zero for an immediate refresh. */
void wsap_tab_refresh_blame(wsap_tab *tab, uint64_t now_ms);
bool wsap_tab_blame_pending(const wsap_tab *tab);

/* Resolve the caret against the active editor, including unsaved edits. */
wsap_git_err wsap_ide_blame_current_line(wsap_ide *ide, wsap_git_blame *out);

/* Apply finished results only to a tab still showing the requested file. */
bool wsap_ide_poll_blame(wsap_ide *ide, wsap_pane **panes, size_t count);

/* Drop the UI's reference without waiting for an ongoing history walk. */
void wsap_blame_job_release(struct wsap_blame_job *job);

#endif
