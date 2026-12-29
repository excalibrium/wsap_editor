#ifndef WSAP_UI_GIT_BLAME_H
#define WSAP_UI_GIT_BLAME_H

#include "ui/workspace.h"

/* Queue inline attribution for the active editor unless it is already current. */
void wsap_ide_request_blame(wsap_ide *ide);

/* Apply finished results only to a tab still showing the requested file. */
bool wsap_ide_poll_blame(wsap_ide *ide, wsap_pane **panes, size_t count);

/* Drop the UI's reference without waiting for an ongoing history walk. */
void wsap_blame_job_release(struct wsap_blame_job *job);

#endif
