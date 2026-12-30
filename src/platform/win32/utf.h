#ifndef WSAP_WIN32_UTF_H
#define WSAP_WIN32_UTF_H

#include <stddef.h>

/* Converts UTF-8 to UTF-16. The caller frees the result. Invalid text fails. */
wchar_t *wsap_wide(const char *text);

/* Converts a filesystem path, using an extended absolute path for long names.
 * The caller owns the result. Relative symlink targets must use wsap_wide. */
wchar_t *wsap_native_path(const char *path);

/* Converts UTF-16 to UTF-8. The caller frees the result. Invalid text fails. */
char *wsap_utf8(const wchar_t *text);

/* Replaces backslashes with forward slashes in an owned UTF-8 path. */
char *wsap_forward_slashes(char *path);

/* Maps a Win32 file error to errno and returns -1. */
int wsap_file_error(unsigned long code);

#endif
