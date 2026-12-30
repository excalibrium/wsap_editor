#ifndef WSAP_UI_BUFFER_SEARCH_H
#define WSAP_UI_BUFFER_SEARCH_H

#include "ui/workspace.h"

/* Attaches the pane's Find bar and updates it for the currently visible tab.
 * Pass a NULL parent to update the target without creating controls. */
void wsap_buffer_search_attach(wsap_ide *ide, wsap_pane *pane, wui_tk_widget *parent);

/* Releases the pane's search controls and strings before destruction or reset. */
void wsap_buffer_search_dispose(wsap_pane *pane);

/* Clears highlights and any document-specific selection before an editor
 * leaves the pane. Does nothing when the editor is not the search target. */
void wsap_buffer_search_forget(wsap_pane *pane, wsap_editor_view *editor);

/* Refreshes open search results after the editor document changes. */
void wsap_buffer_search_changed(wsap_ide *ide, wsap_editor_view *editor);

/* Mirrors the active editor's Vim word search and repeat commands in Find
 * without transferring keyboard focus from the editor. */
void wsap_buffer_search_sync_vim(wsap_ide *ide, enum wsap_vim_action_kind action);

/* Replaces one match or all matches using the pane's query and options.
 * Read-only views and invalid or empty searches leave the document intact. */
void wsap_buffer_search_replace(wsap_ide *ide, wsap_pane *pane, bool all);

/* Limits subsequent searches and replacements to the primary selection.
 * Calling it again restores full-document search. */
void wsap_buffer_search_toggle_selection(wsap_ide *ide);

#endif
