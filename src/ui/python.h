#ifndef WSAP_UI_PYTHON_H
#define WSAP_UI_PYTHON_H

#include "ui/workspace.h"

/* Returns true for a Python source tab with an on-disk path. */
bool wsap_python_source(const wsap_tab *tab);

/* Runs a Python action for the active source file. Asks for project trust
 * before saving the active file or launching any project code. */
void wsap_python_action(wsap_ide *ide, wsap_action_id action);

/* Checks project trust again before restarting a direct Python launch. */
bool wsap_debug_rerun(wsap_ide *ide);

#endif
