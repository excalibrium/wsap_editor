#ifndef WSAP_UI_EDITOR_VIM_H
#define WSAP_UI_EDITOR_VIM_H

#include "ui/editor_view.h"

/* Translate editor input into Vim commands. A false result lets the view
 * continue with ordinary shortcuts, text entry or input method handling. */
bool wsap_editor_vim_key(wsap_editor_view *view, const wui_tk_key_event *key);
bool wsap_editor_vim_text(wsap_editor_view *view, const char *text, size_t len);
/* Runs the command of Ctrl and a letter, whatever key is bound to it. Returns
 * false in Insert mode, and without Vim mode. */
bool wsap_editor_vim_control(wsap_editor_view *view, uint32_t cp);
void wsap_editor_vim_cancel_visual(wsap_editor_view *view);

/* The system clipboard answers in a later event, so a command such as p waits
 * for it. These three calls keep the keys after it in order. */

/* Keeps a key press or text while a command waits. Returns true if event has
 * to stop here. */
bool wsap_editor_vim_hold(wsap_editor_view *view, const wui_tk_ui_event *event);
/* Runs the waiting command with the clipboard text, and then the kept input.
 * Returns false if no command waits. The view can be destroyed afterward. */
bool wsap_editor_vim_paste(wsap_editor_view *view, const char *text, size_t len);
/* Drops a command that gets no answer. Returns when to call again, or 0. The
 * view can be destroyed afterward. */
uint64_t wsap_editor_vim_tick(wsap_editor_view *view, uint64_t now_ms);
void wsap_editor_vim_wait_clear(struct wsap_vim_wait *wait);

/* Matches the Vim mode to the selection after something else changed it, so
 * that y and d act on what the user sees. Set edited after a change of the text. */
void wsap_editor_vim_follow(wsap_editor_view *view, bool edited);

/* Call after an edit that moved the selected text, which began at from. Keeps the
 * caret and the other end of a Visual selection on their characters. */
void wsap_editor_vim_moved(wsap_editor_view *view, uint64_t from);

/* Prepare the cursors for a caret move of the editor, which extends a Visual
 * selection. Returns false outside of Visual mode. Set past for a move to the
 * end of a word. */
bool wsap_editor_vim_open(wsap_editor_view *view, bool past);
void wsap_editor_vim_close(wsap_editor_view *view, bool past);

#endif
