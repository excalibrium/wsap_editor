#ifndef WSAP_TEST_TOOL_H
#define WSAP_TEST_TOOL_H

#include "ide/process/subprocess.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

/* Runs a fixture tool in cwd. Reports its diagnostics and requires success. */
static inline void test_run_tool(const char *cwd, const char *const *argv)
{
    struct wsap_spawn spec = {.cwd = cwd, .argv = (char *const *)argv};
    char *errors = NULL;
    int code = -1;
    bool ok = wsap_capture_cmd(spec, NULL, 0, 1024 * 1024, NULL, NULL, &errors, &code);
    if (!ok || code != 0)
        fprintf(stderr, "%s failed (%d) %s\n", argv[0], code, errors ? errors : "");
    free(errors);
    assert(ok && code == 0);
}

/* Creates a repository with predictable identity and byte-for-byte checkouts. */
static inline void test_git_init(const char *cwd)
{
    test_run_tool(cwd, (const char *const[]){"git", "init", "-q", "-b", "main", NULL});
    test_run_tool(cwd, (const char *const[]){"git", "config", "user.name", "Test User", NULL});
    test_run_tool(cwd, (const char *const[]){"git", "config", "user.email", "test@example.com", NULL});
    test_run_tool(cwd, (const char *const[]){"git", "config", "core.autocrlf", "false", NULL});
}

#endif
