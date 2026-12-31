#ifndef WSAP_UI_PYTHON_CONSOLE_H
#define WSAP_UI_PYTHON_CONSOLE_H

#include "ide/python/kernel.h"
#include "ui/workspace.h"

/* The console paints commands, results, and errors in separate colors. */
enum wsap_console_kind {
    WSAP_CONSOLE_COMMAND,
    WSAP_CONSOLE_OUTPUT,
    WSAP_CONSOLE_ERROR,
};

/* One owned, single-line entry in a console's scrollback. */
struct wsap_console_line {
    char *text;
    enum wsap_console_kind kind;
};

/* Each project and interpreter pair has its own namespace and input history.
 * Scrollback keeps the newest 1,024 lines and at most 1 MiB of text. */
struct wsap_python_console {
    char *root, *interpreter;
    wsap_notebook_kernel *kernel;
    wsap_search_history history;
    char *draft, *pending;
    struct wsap_console_line lines[1024];
    size_t start, count, bytes;
    uint64_t generation;
    int status;
};

/* Borrows the selected console, or NULL when no sessions exist. */
struct wsap_python_console *wsap_python_current_console(const wsap_ide *ide);

/* Returns a borrowed row in display order or NULL for an invalid index. */
const struct wsap_console_line *wsap_python_console_line(const struct wsap_python_console *console,
                                                         size_t index);

/* Opens the trusted root's console. A source tab runs its primary selection
 * or line without saving. A NULL tab focuses the input instead. */
void wsap_python_open_console(wsap_ide *ide, const char *root, const char *interpreter,
                              const char *venv, const wsap_tab *source);

/* Submits one console command or answers Python's input request. */
bool wsap_python_console_submit(wsap_ide *ide, const char *command);

/* Moves between project sessions, preserving each input draft. */
void wsap_python_cycle_console(wsap_ide *ide, int direction);

/* Interrupts a command, clears output, or closes the selected session. */
void wsap_python_console_action(wsap_ide *ide, wsap_action_id action);

/* Stops all sessions for a removed project, or every session for a NULL root.
 * Set refresh to false while destroying the window. */
void wsap_python_close_consoles(wsap_ide *ide, const char *root, bool refresh);

/* Processes a bounded batch of pending I/O. Returns true on a visible change. */
bool wsap_python_poll_consoles(wsap_ide *ide);

#endif
