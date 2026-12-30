#ifndef WSAP_WIN32_STRINGS_H
#define WSAP_WIN32_STRINGS_H

#include <stdlib.h>
#include <string.h>

#define strcasecmp _stricmp
#define strncasecmp _strnicmp

/* Copies up to limit bytes and appends a NUL. The caller frees the result. */
static inline char *strndup(const char *s, size_t limit)
{
    size_t n = strnlen(s, limit);
    char *out = malloc(n + 1);
    if (out) {
        memcpy(out, s, n);
        out[n] = '\0';
    }
    return out;
}

/* Returns the first case-insensitive match within text, or NULL. */
static inline const char *strcasestr(const char *text, const char *needle)
{
    size_t n = strlen(needle);
    if (!n) return text;
    for (; *text; ++text)
        if (!_strnicmp(text, needle, n)) return text;
    return NULL;
}

#endif
