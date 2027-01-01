#ifndef WSAP_PLATFORM_PROGRAM_H
#define WSAP_PLATFORM_PROGRAM_H

#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef _WIN32
#define WSAP_PATH_SEPARATOR ";"
#define WSAP_PYTHON_BIN "Scripts"
#define WSAP_PYTHON_EXE "python.exe"
#else
#define WSAP_PATH_SEPARATOR ":"
#define WSAP_PYTHON_BIN "bin"
#define WSAP_PYTHON_EXE "python3"
#endif

/* Borrows the last value assigned to key among at most count NAME=value
 * entries. The key can be a name or another assignment. A NULL entry ends the
 * list. Pass SIZE_MAX for a NULL-terminated list. Returns NULL if absent. */
static inline const char *wsap_program_env(const char *const *env, size_t count,
                                            const char *key, bool ignore_case)
{
    if (!env || !key || !*key) return NULL;
    size_t n = strcspn(key, "=");
    if (!n) return NULL;
    const char *value = NULL;
    for (size_t i = 0; i < count && env[i]; ++i) {
        int cmp = ignore_case ? strncasecmp(env[i], key, n) : strncmp(env[i], key, n);
        if (!cmp && env[i][n] == '=') value = env[i] + n + 1;
    }
    return value;
}

/* Looks up a name or assignment using the host's environment name rules.
 * The result is borrowed from env and can be NULL. */
static inline const char *wsap_host_env(const char *const *env, size_t count, const char *key)
{
#ifdef _WIN32
    return wsap_program_env(env, count, key, true);
#else
    return wsap_program_env(env, count, key, false);
#endif
}

/* Tests an executable file at a specific path. Directories never qualify. */
static inline bool wsap_program_file(const char *path)
{
    struct stat st;
    return path && *path && !stat(path, &st) && S_ISREG(st.st_mode) && !access(path, X_OK);
}

/* Finds a program using a caller-supplied PATH or the process PATH. Skips
 * empty entries. Returns an owned path or NULL if there is no match. */
static inline char *wsap_find_program(const char *name, const char *path)
{
    if (!name || !*name) return NULL;
#ifdef _WIN32
    const char *separators = "/\\";
#else
    const char *separators = "/";
#endif
    bool explicit_path = strpbrk(name, separators) != NULL;
    if (!path) path = getenv("PATH");
    if (explicit_path) path = "";
    while (path && (*path || explicit_path)) {
        size_t len = strcspn(path, WSAP_PATH_SEPARATOR);
        const char *dir = path;
        path += len + (path[len] != 0);
#ifdef _WIN32
        if (len >= 2 && *dir == '"' && dir[len - 1] == '"') {
            ++dir;
            len -= 2;
        }
#endif
        if (!explicit_path && (!len || len >= PATH_MAX)) continue;
        char candidate[PATH_MAX];
        int n = snprintf(candidate, sizeof(candidate), "%.*s%s%s", (int)len, dir,
                         len && !strchr(separators, dir[len - 1]) ? "/" : "", name);
        if (n > 0 && (size_t)n < sizeof(candidate)) {
#ifdef _WIN32
            if ((n < 4 || strcasecmp(candidate + n - 4, ".exe")) &&
                (size_t)n + sizeof(".exe") <= sizeof(candidate)) {
                memcpy(candidate + n, ".exe", sizeof(".exe"));
                if (wsap_program_file(candidate)) return strdup(candidate);
                candidate[n] = '\0';
            }
#endif
            if (wsap_program_file(candidate)) return strdup(candidate);
        }
        if (explicit_path) break;
    }
    return NULL;
}

#endif
