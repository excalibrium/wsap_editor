/* Shared helpers for unit tests. Include after a feature-test macro such as
 * _GNU_SOURCE because mkdtemp requires POSIX.1-2008. */
#ifndef WSAP_TEST_SUPPORT_H
#define WSAP_TEST_SUPPORT_H

#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef _WIN32
#include "win32/test_support.h"
#else
#define test_set_times(path, times) utimensat(AT_FDCWD, path, times, 0)
#endif

/* Joins `base` and `relative` into `buffer`. Aborts if the path does not fit. */
static inline void test_path_join(char *buffer, size_t capacity,
                                  const char *base, const char *relative)
{
    int written = snprintf(buffer, capacity, "%s/%s", base, relative);
    assert(written > 0 && (size_t)written < capacity);
}

/* Creates a directory and any missing parents. Aborts if creation fails. */
static inline void test_mkdir_p(const char *path)
{
    char buffer[PATH_MAX];
    int written = snprintf(buffer, sizeof(buffer), "%s", path);
    assert(written > 0 && (size_t)written < sizeof(buffer));
    for (char *p = buffer + 1; *p; p++) {
        if (*p == '/') {
#ifdef _WIN32
            if (p == buffer + 2 && p[-1] == ':') continue;
#endif
            *p = '\0';
            if (mkdir(buffer, 0755) != 0)
                assert(errno == EEXIST);
            *p = '/';
        }
    }
    if (mkdir(buffer, 0755) != 0)
        assert(errno == EEXIST);
}

/* Writes `length` bytes from `data` to `path`. Aborts on failure. */
static inline void test_write_file(const char *path, const void *data, size_t length)
{
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    assert(fwrite(data, 1u, length, fp) == length);
    assert(fclose(fp) == 0);
}

/* Writes the NUL-terminated string `content` to `path`. Aborts on failure. */
static inline void test_write_string(const char *path, const char *content)
{
    test_write_file(path, content, strlen(content));
}

/* Creates `home`, `config`, `data`, `cache`, and `tmp` under `root` and points
 * HOME, XDG_CONFIG_HOME, XDG_DATA_HOME, XDG_CACHE_HOME, and TMPDIR at them. */
static inline void test_env_isolate(const char *root)
{
    static const struct {
        const char *name;
        const char *variable;
    } ENVS[] = {
        { "home", "HOME" },
        { "config", "XDG_CONFIG_HOME" },
        { "data", "XDG_DATA_HOME" },
        { "cache", "XDG_CACHE_HOME" },
        { "tmp", "TMPDIR" },
    };
    for (size_t i = 0u; i < sizeof(ENVS) / sizeof(ENVS[0]); i++) {
        char path[PATH_MAX];
        test_path_join(path, sizeof(path), root, ENVS[i].name);
        test_mkdir_p(path);
        assert(setenv(ENVS[i].variable, path, 1) == 0);
    }
}

/* Creates a unique directory under TMPDIR, or under the current working
 * directory (the Meson build working directory) when TMPDIR is unset or empty,
 * and writes its path to `buffer`. Returns `buffer` and aborts on failure. */
static inline char *test_temp_dir_create(char *buffer, size_t capacity, const char *label)
{
    char fallback[PATH_MAX];
    const char *base = getenv("TMPDIR");
    if (base == NULL || base[0] == '\0') {
        assert(getcwd(fallback, sizeof(fallback)) != NULL);
        base = fallback;
    }
    int written = snprintf(buffer, capacity, "%s/%s-XXXXXX", base, label);
    assert(written > 0 && (size_t)written < capacity);
    assert(mkdtemp(buffer) != NULL);
#if defined(__APPLE__) || defined(_WIN32)
    /* macOS TMPDIR usually lives under /var, while APIs that canonicalize
     * paths return /private/var. Keep test paths canonical on both sides. */
    char resolved[PATH_MAX];
    assert(realpath(buffer, resolved) != NULL);
    written = snprintf(buffer, capacity, "%s", resolved);
    assert(written > 0 && (size_t)written < capacity);
#endif
    return buffer;
}

/* Removes a file or directory tree. A missing path is ignored. */
static inline void test_temp_dir_remove(const char *path)
{
    struct stat st;
    if (lstat(path, &st) != 0)
        return;
    if (S_ISDIR(st.st_mode)) {
        DIR *directory = opendir(path);
        if (directory != NULL) {
            struct dirent *entry;
            while ((entry = readdir(directory)) != NULL) {
                if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
                    continue;
                char child[PATH_MAX];
                int written = snprintf(child, sizeof(child), "%s/%s", path, entry->d_name);
                assert(written > 0 && (size_t)written < sizeof(child));
                test_temp_dir_remove(child);
            }
            closedir(directory);
        }
        assert(rmdir(path) == 0);
    } else {
#ifdef _WIN32
        /* Git object files are read-only on Windows. */
        if (S_ISREG(st.st_mode) && !(st.st_mode & _S_IWRITE))
            assert(_chmod(path, _S_IREAD | _S_IWRITE) == 0);
#endif
        assert(unlink(path) == 0);
    }
}

#endif
