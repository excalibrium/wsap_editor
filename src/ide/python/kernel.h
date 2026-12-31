#ifndef WSAP_IDE_KERNEL_H
#define WSAP_IDE_KERNEL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A persistent Python interpreter that accepts one request at a time. */
typedef struct wsap_notebook_kernel wsap_notebook_kernel;

/* The caller owns the interpreter. A NULL root or environment inherits it
 * from the editor. Arguments are passed directly to Python. */
wsap_notebook_kernel *wsap_kernel_start(const char *interpreter, const char *root, const char *venv);

/* Stops the interpreter and its children and releases the connection. Accepts NULL. */
void wsap_kernel_free(wsap_notebook_kernel *kernel);

/* Borrows the interpreter path until the kernel closes. Returns NULL for no kernel. */
const char *wsap_kernel_interpreter(const wsap_notebook_kernel *kernel);

/* Returns whether the interpreter process still runs. */
bool wsap_kernel_running(const wsap_notebook_kernel *kernel);

/* Runs one notebook cell synchronously. On success, assigns an owned output
 * string and returns the Python status. Returns -1 on a communication error. */
int wsap_kernel_cell(wsap_notebook_kernel *kernel, const char *source, char **output);

/* Queues a console selection at a one-based line in path. Use "<console>"
 * for typed commands. Returns false if another request is pending. */
bool wsap_kernel_submit(wsap_notebook_kernel *kernel, const char *source, const char *path,
                         uint32_t first_line);

/* Returns true from queuing a request until its final response arrives. */
bool wsap_kernel_busy(const wsap_notebook_kernel *kernel);

/* Returns true while Python waits for an input line. */
bool wsap_kernel_reading(const wsap_notebook_kernel *kernel);

/* Supplies one line to an input request. A NULL line raises KeyboardInterrupt. */
bool wsap_kernel_reply(wsap_notebook_kernel *kernel, const char *line);

/* Requests KeyboardInterrupt without clearing the Python namespace. */
bool wsap_kernel_interrupt(wsap_notebook_kernel *kernel);

/* Returns a descriptor to watch for pending output, or -1 when idle. */
int wsap_kernel_fd(const wsap_notebook_kernel *kernel);

/* Returns true when queued input or the transport requires another poll. */
bool wsap_kernel_needs_poll(const wsap_notebook_kernel *kernel);

/* Receives borrowed console output, one line at a time, without line endings. */
typedef void (*wsap_kernel_line_cb)(void *data, const char *text, size_t length);

/* Sends pending input and reads at most 64 KiB without waiting. On completion
 * writes the Python status to status. Returns false if the connection failed. */
bool wsap_kernel_poll(wsap_notebook_kernel *kernel, wsap_kernel_line_cb callback,
                       void *data, int *status);

#endif
