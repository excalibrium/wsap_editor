#ifndef WSAP_TEST_WIN32_SUPPORT_H
#define WSAP_TEST_WIN32_SUPPORT_H

#include "platform/win32/utf.h"

#include <windows.h>

/* Sets an environment variable for the current test process. */
static inline int setenv(const char *key, const char *value, int overwrite)
{
    return !overwrite && getenv(key) ? 0 : _putenv_s(key, value);
}

/* Removes a variable from the test process's CRT environment. */
static inline int unsetenv(const char *key) { return _putenv_s(key, ""); }

/* Claims an unused test directory by exclusive creation. */
static inline char *mkdtemp(char *pattern)
{
    static LONG serial;
    size_t len = strlen(pattern);
    assert(len >= 6 && !strcmp(pattern + len - 6, "XXXXXX"));
    for (int i = 0; i < 128; ++i) {
        unsigned id = (unsigned)InterlockedIncrement(&serial) + GetCurrentProcessId() * 257u;
        snprintf(pattern + len - 6, 7, "%06x", id & 0xffffffu);
        if (!_mkdir(pattern)) return pattern;
        if (errno != EEXIST) break;
    }
    return NULL;
}

/* Creates a second name for the same file. */
static inline int link(const char *source, const char *name)
{
    wchar_t *from = wsap_wide(source), *to = wsap_wide(name);
    int rc = from && to && CreateHardLinkW(to, from, NULL) ? 0 : -1;
    free(from);
    free(to);
    return rc;
}

/* Shrinks a test file to a specified byte count. */
static inline int truncate(const char *path, int64_t len)
{
    int fd = open(path, O_WRONLY);
    if (fd < 0) return -1;
    int result = ftruncate(fd, len);
    close(fd);
    return result;
}

/* Sets the access and modification times of a test file. */
static inline int test_set_times(const char *path, const struct timespec times[2])
{
    int fd = open(path, O_WRONLY);
    if (fd < 0) return -1;
    FILETIME ft[2];
    for (int i = 0; i < 2; ++i) {
        uint64_t ticks = ((uint64_t)times[i].tv_sec + UINT64_C(11644473600)) * 10000000 +
                         (uint64_t)times[i].tv_nsec / 100;
        ft[i] = (FILETIME){(DWORD)ticks, (DWORD)(ticks >> 32)};
    }
    int rc = SetFileTime((HANDLE)_get_osfhandle(fd), NULL, &ft[0], &ft[1]) ? 0 : -1;
    close(fd);
    return rc;
}

#endif
