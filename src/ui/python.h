#ifndef WSAP_UI_PYTHON_H
#define WSAP_UI_PYTHON_H

#include "ui/workspace.h"

/* Returns true for a Python source tab with an on-disk path. */
bool wsap_python_source(const wsap_tab *tab);

/* Runs a Python action for the active source file. Asks for project trust
 * before saving the active file or launching any project code. */
void wsap_python_action(wsap_ide *ide, wsap_action_id action);

/* Reads one batch of pytest results. Returns true when the dock refreshed. */
bool wsap_python_poll_tests(wsap_ide *ide);

/* Drops results and cancels the worker when its project closes. */
void wsap_python_clear_tests(wsap_ide *ide);

/* Checks project trust again before restarting a direct Python launch. */
bool wsap_debug_rerun(wsap_ide *ide);

#endif
