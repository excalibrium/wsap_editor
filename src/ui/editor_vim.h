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

#endif
