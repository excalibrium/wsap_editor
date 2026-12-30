#ifndef WSAP_WIN32_SHELL_H
#define WSAP_WIN32_SHELL_H

#include <stdbool.h>
#include <stddef.h>

/* Opens a local path or an approved URL in the associated application. */
bool wsap_win_open(const char *target);
/* Selects the named entry in an Explorer window. */
bool wsap_win_reveal(const char *path);
/* Asks the shell to recycle an absolute path. Canceled operations fail. */
bool wsap_win_recycle(const char *path);
/* Matches one Windows wildcard pattern against a UTF-8 path. */
bool wsap_win_match(const char *pattern, const char *path);
/* Copies the local DNS hostname into buf. Returns zero on success. */
int wsap_win_hostname(char *buf, size_t n);

#endif
