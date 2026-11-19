#define _GNU_SOURCE
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app/app.h"

/* The tests of the app shell. They drive the command line and the close
 * policy without a window. A missing surface or loop is allowed, so the
 * shell logic runs with no display server. */

/* The process reports a startup failure with a nonzero status. Only --help
 * exits with 0, because it did what the user asked. */
static void test_exit_status(void)
{
    char *help[] = { "wsap_editor", "--help", NULL };
    assert(app_main(2, help) == 0);

    char *unknown[] = { "wsap_editor", "--nope", NULL };
    assert(app_main(2, unknown) != 0);

    char *small[] = { "wsap_editor", "--width", "10", NULL };
    assert(app_main(3, small) != 0);

    puts("ok exit status");
}

int main(void)
{
    test_exit_status();
    puts("app-test: all tests passed");
    return 0;
}
