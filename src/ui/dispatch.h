#ifndef WSAP_UI_DISPATCH_H
#define WSAP_UI_DISPATCH_H

#include <stdbool.h>

#include "ide/actions.h"
#include "ui/workspace.h"

/* Keep keyboard dispatch and native menu validation on the same target. */
size_t wsap_focused_tab_count(const wsap_ide *ide);
bool wsap_action_enabled_for_focus(const wsap_ide *ide, wsap_action_id id);

/* Executes any of the 509 registered IDE actions on ide. arg_json may be NULL
 * or a borrowed JSON string matching the binding argument from keymap.c.
 * Returns true when the action was recognized and handled. */
bool wsap_dispatch_action(wsap_ide *ide, wsap_action_id id, const char *arg_json);

/* Copy callback shared by explicit Vim yanks and the standard Copy command. */
void wsap_dispatch_copy_text(void *ud, const char *text);

/* Requests LSP completions at the active editor caret and displays them in the
 * interactive completion popup when the response matches the current document
 * revision and caret offset. Pass trigger_char = 0 for manual or identifier
 * invocations. Suppresses errors and empty-result toasts when explicit_req is
 * false. Safe to call with NULL ide or when no language server is active. */
void wsap_dispatch_trigger_completion(struct wsap_ide *ide, char trigger_char,
                                      bool explicit_req);

/* Releases any dispatch-owned async jobs, overlay tickers, and LSP caches
 * associated with ide. Safe to call with NULL. */
void wsap_dispatch_cleanup_ide(const wsap_ide *ide);

#endif /* WSAP_UI_DISPATCH_H */
