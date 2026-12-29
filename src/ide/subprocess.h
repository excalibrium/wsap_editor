#ifndef WSAP_IDE_SUBPROCESS_H
#define WSAP_IDE_SUBPROCESS_H

#include <stdbool.h>
#include <stddef.h>

/* Runs argv without a shell and returns the exit code through out_exit.
 * If out_buf is supplied, captures stdout in a caller-owned buffer and
 * fails when the output reaches max_bytes. A nonzero exit is not an I/O error. */
bool wsap_run_cmd(char *const argv[], char **out_buf, size_t *out_len,
                  size_t max_bytes, int *out_exit);

#endif
