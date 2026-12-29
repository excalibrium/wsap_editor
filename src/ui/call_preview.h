#ifndef WSAP_UI_CALL_PREVIEW_H
#define WSAP_UI_CALL_PREVIEW_H

#include "ui/workspace.h"

/* One pending hover per workspace. Rows cancel their own requests on leave
 * and destruction. The worker only reads its own copy of the location. */
void wsap_call_preview_start(wsap_ide *ide, wui_tk_widget *row,
                             const char *path, uint32_t line_0);
void wsap_call_preview_cancel(wsap_ide *ide, wui_tk_widget *row);
bool wsap_call_preview_poll(wsap_ide *ide, uint64_t now_ms);

#endif
