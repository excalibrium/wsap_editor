#ifndef WSAP_EDITOR_TERMINAL_PTY_H
#define WSAP_EDITOR_TERMINAL_PTY_H

#include <stdbool.h>
#include <stddef.h>
#ifdef _WIN32
#include "platform/process.h"
#else
#include <sys/types.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Active or exited pseudo-terminal session. Zero-initialize or populate
 * through wsap_pty_spawn(). */
struct wsap_pty {
#ifdef _WIN32
    struct wsap_process child;
    void *console;
    char *cwd;
#endif
    int master_fd;
    pid_t pid;
    bool exited;
    /* Shell-style exit code once exited is true: exit status for normal exit,
     * or 128 + signal number when terminated by a signal. */
    int exit_status;
};

/* Parameters for wsap_pty_spawn(). All pointer fields are borrowed for the
 * duration of the call. */
struct wsap_pty_spec {
    /* Initial grid columns; values <= 0 default to 80. Clamped to 65535 on
     * POSIX and 32767 on Windows. */
    int cols;
    /* Initial grid rows; values <= 0 default to 24. Clamped to 65535 on
     * POSIX and 32767 on Windows. */
    int rows;
    /* Cell width in pixels for TIOCSWINSZ; values <= 0 report 0 pixels. */
    int cell_w;
    /* Cell height in pixels for TIOCSWINSZ; values <= 0 report 0 pixels. */
    int cell_h;
    /* Optional shell command. Windows uses cmd.exe. POSIX runs commands with
     * /bin/sh and starts $SHELL or /bin/sh for an interactive session. */
    const char *shell_or_cmd;
    /* Optional NULL-terminated arguments for a direct program launch. argv[0]
     * is an absolute executable path. Takes precedence over shell_or_cmd. */
    const char *const *argv;
    /* A NULL or empty value inherits the parent directory. Direct launches
     * fail if the requested directory is unavailable. */
    const char *cwd;
    /* Value assigned to TERM; when NULL or empty, defaults to
     * "xterm-256color". */
    const char *term_env;
    /* Optional NULL-terminated array of "KEY=VALUE" entries applied after TERM
     * and COLORTERM. Entries without '=' or with an empty key are ignored. */
    const char *const *extra_env;
};

/* Opens a pseudo-terminal and executes the configured shell or command.
 * master_fd reports read readiness through poll on both platforms.
 * Returns 0 on success, or -1 on invalid arguments or system failure. */
int wsap_pty_spawn(struct wsap_pty *pty, const struct wsap_pty_spec *spec);

/* Updates the pseudo-terminal window size in character cells. Returns 0 on success,
 * or -1 if pty is NULL, closed, exited, or cols/rows are nonpositive. */
int wsap_pty_resize(struct wsap_pty *pty, int cols, int rows, int cell_w, int cell_h);

/* Reads up to cap bytes from the non-blocking PTY master into buf. Returns the
 * byte count read, 0 on EAGAIN/EWOULDBLOCK or zero cap, or -1 on EOF or error
 * (including EIO after the slave closes). */
ssize_t wsap_pty_read(struct wsap_pty *pty, char *buf, size_t cap);

/* Writes up to len bytes to the non-blocking PTY master. The caller must queue
 * unwritten remainder bytes. Returns the byte count written, 0 on
 * EAGAIN/EWOULDBLOCK or zero len, or -1 on error. */
ssize_t wsap_pty_write(struct wsap_pty *pty, const char *data, size_t len);

/* Polls child exit status without blocking. Updates
 * exited and exit_status when the child terminates. Returns true if the child
 * has exited (or pty is NULL), and false while still running. */
bool wsap_pty_poll_exit(struct wsap_pty *pty);

/* Returns the foreground process directory on POSIX and the initial working
 * directory on Windows. The caller frees it. */
char *wsap_pty_cwd(const struct wsap_pty *pty);

/* Closes the streams, terminates a running session, and reaps the child.
 * Safe to call on NULL or an already destroyed instance. */
void wsap_pty_destroy(struct wsap_pty *pty);

#ifdef __cplusplus
}
#endif

#endif
