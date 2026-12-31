#ifndef WSAP_UI_DEBUG_H
#define WSAP_UI_DEBUG_H

#include "ui/workspace.h"

/* The picker numbers the configurations of debug.json first and then the suggestions. */

/* Updates the suggestions for the active file and the open folders. */
void wsap_debug_refresh_suggestions(wsap_ide *ide);

/* Returns the borrowed launch at index, or NULL past the last one. */
const wsap_dap_config *wsap_debug_item(const wsap_ide *ide, size_t index);

/* Starts the launch at index. Saves the active file first for a suggestion, and asks for trust
 * before a suggestion runs code in a folder that is not trusted. Returns true if the launch, its
 * build, or that question started. */
bool wsap_debug_start_item(wsap_ide *ide, size_t index);

/* Opens debug.json at the launch at index. Adds a suggestion to the file first and saves the
 * file, unless it has other unsaved changes. */
bool wsap_debug_edit_item(wsap_ide *ide, size_t index);

/* Downloads the debugger for JavaScript if config needs it, runs the build step of config, if it
 * has one, and then starts the debugger. The caller has to check project trust. Reports a failure
 * and returns false if nothing started. */
bool wsap_debug_start(wsap_ide *ide, const wsap_dap_config *config);

/* Repeats the last launch with the current version of its configuration. Checks project trust
 * again for other launches. Returns false if there is nothing to repeat. */
bool wsap_debug_rerun(wsap_ide *ide);

/* Reports whether a download runs or a build step ended, so that wsap_debug_poll_launch() has
 * work to do. */
bool wsap_debug_needs_poll(const wsap_ide *ide);

/* Continues a launch after its download or build step ended. Returns true after a change. */
bool wsap_debug_poll_launch(wsap_ide *ide);

/* Reports whether the editor downloads the debugger for JavaScript. */
bool wsap_debug_downloading(const wsap_ide *ide);

/* Stops a download, or a build step and closes its terminal. Returns false if none is running. */
bool wsap_debug_cancel_launch(wsap_ide *ide);

/* Releases the suggestions and forgets the pending launch. */
void wsap_debug_free(wsap_ide *ide);

#endif
