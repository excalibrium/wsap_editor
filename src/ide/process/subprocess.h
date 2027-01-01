#ifndef WSAP_IDE_SUBPROCESS_H
#define WSAP_IDE_SUBPROCESS_H

#include "platform/process.h"

#include <stdbool.h>
#include <stddef.h>

/* Allocates a temporary argument vector, starts a bidirectional connection
 * to the tool, and releases the vector. Strings remain owned by the caller. */
bool wsap_start_tool(struct wsap_process *child, struct wsap_spawn spec,
                     const char *command, const char *const *args, size_t count);

/* Zero-initialized output buffer. The caller frees data and can discard
 * consumed bytes between reads by moving the tail and reducing size. */
struct wsap_capture {
    char *data;
    size_t size, capacity;
};

/* Reserves space for extra bytes and a terminator. The inclusive limit
 * excludes the terminator. Returns false without changing buf on failure. */
bool wsap_capture_reserve(struct wsap_capture *buf, size_t extra, size_t limit);

/* Appends size bytes from separate storage and terminates the result.
 * A zero-length append does nothing. Returns false without changing buf on failure. */
bool wsap_capture_append(struct wsap_capture *buf, const char *bytes, size_t size);

/* Appends up to 64 KiB without blocking. Closes the pipe and terminates the
 * buffer on EOF. Returns false on an I/O error or at the exclusive limit. */
bool wsap_collect_pipe(wsap_pipe *pipe, struct wsap_capture *buf, size_t limit);

/* Sends length bytes while draining stdout and stderr. Supplies owned strings
 * for requested outputs, with an exclusive byte limit on each. A NULL errors
 * pointer honors spec.errors. Returns false on launch, I/O, or size failure. */
bool wsap_capture_cmd(struct wsap_spawn spec, const char *input, size_t length,
                      size_t limit, char **output, size_t *size, char **errors, int *code);

/* Runs argv without a shell and returns the exit code through out_exit.
 * If out_buf is supplied, captures stdout in a caller-owned buffer and
 * fails when the output reaches max_bytes. A nonzero exit is not an I/O error. */
bool wsap_run_cmd(char *const argv[], char **out_buf, size_t *out_len,
                  size_t max_bytes, int *out_exit);

#endif
