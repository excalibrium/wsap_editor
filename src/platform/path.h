#ifndef WSAP_PLATFORM_PATH_H
#define WSAP_PLATFORM_PATH_H

#include <stdbool.h>

/* Returns true for a Windows drive prefix followed by a directory separator. */
static inline bool wsap_drive_path(const char *path)
{
#ifdef _WIN32
    return path && ((path[0] >= 'A' && path[0] <= 'Z') ||
                    (path[0] >= 'a' && path[0] <= 'z')) &&
           path[1] == ':' && (path[2] == '/' || path[2] == '\\');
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
