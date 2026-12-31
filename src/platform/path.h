#ifndef WSAP_PLATFORM_PATH_H
#define WSAP_PLATFORM_PATH_H

#include <stdbool.h>

/* Returns true when ch is a directory separator for the target platform. */
static inline bool wsap_is_path_sep(char ch)
{
#ifdef _WIN32
    return ch == '/' || ch == '\\';
#else
    return ch == '/';
#endif
}

/* Returns true when path contains a directory separator for the target platform. */
static inline bool wsap_has_path_sep(const char *path)
{
    if (!path) return false;
    for (const char *p = path; *p; ++p) {
        if (wsap_is_path_sep(*p)) return true;
    }
    return false;
}

/* Returns a pointer to the last directory separator in path, or NULL if absent. */
static inline const char *wsap_last_path_sep(const char *path)
{
    if (!path) return NULL;
    const char *last = NULL;
    for (const char *p = path; *p; ++p) {
        if (wsap_is_path_sep(*p)) last = p;
    }
    return last;
}

/* Returns true for a Windows drive prefix followed by a directory separator. */
static inline bool wsap_drive_path(const char *path)
{
#ifdef _WIN32
    return path && ((path[0] >= 'A' && path[0] <= 'Z') ||
                    (path[0] >= 'a' && path[0] <= 'z')) &&
           path[1] == ':' && wsap_is_path_sep(path[2]);
#else
    (void)path;
    return false;
#endif
}

/* Returns true when a path should not be appended to a project directory. */
static inline bool wsap_path_absolute(const char *path)
{
    if (!path) return false;
#ifdef _WIN32
    if (*path == '\\' || wsap_drive_path(path)) return true;
#endif
    return *path == '/';
}

#endif
