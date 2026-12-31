#ifdef NDEBUG
#undef NDEBUG
#endif

#include "ide/login_env.h"
#include "platform/clock.h"
#include "test_support.h"

static char shell[PATH_MAX];

/* Reads PATH from a stand-in shell that runs startup before the command it receives. */
static bool read_path(const char *startup, int timeout_ms)
{
    char script[1024];
    int n = snprintf(script, sizeof(script),
                     "#!/bin/sh\n[ \"$1 $2 $3\" = \"-l -i -c\" ] || exit 9\n%s\neval \"$4\"\n", startup);
    assert(n > 0 && (size_t)n < sizeof(script));
    test_write_string(shell, script);
    assert(!chmod(shell, 0755));
    assert(!setenv("PATH", "/usr/bin:/bin", 1));
    return wsap_login_env_read_path(shell, timeout_ms);
}

int main(void)
{
    char dir[] = "/tmp/wsap-login-env-XXXXXX";
    assert(mkdtemp(dir));
    test_path_join(shell, sizeof(shell), dir, "shell");

    assert(read_path("PATH=\"/opt/my tools/bin:/ünlü:$PATH\"", 10000));
    assert(!strcmp(getenv("PATH"), "/opt/my tools/bin:/ünlü:/usr/bin:/bin"));

    /* Text from startup files is not part of the value. */
    assert(read_path("echo PATH=/wrong; echo warning >&2; PATH=/right:$PATH", 10000));
    assert(!strcmp(getenv("PATH"), "/right:/usr/bin:/bin"));

    /* A program that keeps the output open does not delay the result. */
    uint64_t start = wsap_clock_ns();
    assert(read_path("sleep 30 & PATH=/daemon:$PATH", 10000));
    assert(!strcmp(getenv("PATH"), "/daemon:/usr/bin:/bin"));
    assert(wsap_clock_ns() - start < UINT64_C(9000000000));

    /* A shell that fails, prints nothing, or hangs leaves PATH alone. */
    assert(!read_path("exit 1", 10000));
    assert(!strcmp(getenv("PATH"), "/usr/bin:/bin"));
    assert(!read_path("PATH=", 10000));
    assert(!strcmp(getenv("PATH"), "/usr/bin:/bin"));
    start = wsap_clock_ns();
    assert(!read_path("sleep 30", 200));
    assert(!strcmp(getenv("PATH"), "/usr/bin:/bin"));
    assert(wsap_clock_ns() - start < UINT64_C(9000000000));
    assert(!wsap_login_env_read_path("/no/such/shell", 10000));

    assert(!unlink(shell) && !rmdir(dir));
    return 0;
}
