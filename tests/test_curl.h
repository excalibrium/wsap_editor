#ifndef WSAP_TEST_CURL_H
#define WSAP_TEST_CURL_H

#include "test_support.h"

/* Installs this test as a mock curl command in an isolated PATH. */
static inline void test_install_curl(const char *dir, const char *self)
{
    char exe[PATH_MAX], dest[PATH_MAX];
    assert(realpath(self, exe));
#ifdef _WIN32
    test_path_join(dest, sizeof(dest), dir, "curl.exe");
    wchar_t *source = wsap_wide(exe), *target = wsap_wide(dest);
    assert(source && target && CopyFileW(source, target, TRUE));
    free(source);
    free(target);
#else
    test_path_join(dest, sizeof(dest), dir, "curl");
    assert(symlink(exe, dest) == 0);
#endif
    assert(!setenv("PATH", dir, 1));
}

#endif
