#define _DARWIN_C_SOURCE

#include "ide/login_env.h"

#include "ide/process/subprocess.h"
#include "platform/clock.h"

#include <errno.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>

enum { SHELL_OUTPUT_LIMIT = 1 << 20 };

/* Returns the text between the markers, or NULL if the output does not hold both yet. */
static const char *find_path(const struct wsap_capture *out)
{
    static const char marker[] = "\0PATH=";
    const size_t length = sizeof(marker) - 1;
    const char *start = out->size ? memmem(out->data, out->size, marker, length) : NULL;
    if (!start) return NULL;
    start += length;
    return memchr(start, '\0', out->size - (size_t)(start - out->data)) ? start : NULL;
}

bool wsap_login_env_read_path(const char *shell, int timeout_ms)
{
    if (!shell || !*shell || timeout_ms <= 0) return false;
    /* Startup files can print text of their own, so mark both ends of the value. */
    char *argv[] = {(char *)shell, "-l", "-i", "-c",
                    "/usr/bin/printf '\\0PATH=%s\\0' \"$PATH\"", NULL};
    struct wsap_process child;
    if (!wsap_process_start(&child, &(struct wsap_spawn){
            .argv = argv, .output = true, .process_group = true})) return false;

    /* A program that a startup file left running can keep the pipe open. Do not wait for its end. */
    struct wsap_capture out = {0};
    const char *path = NULL;
    uint64_t end = wsap_clock_ns() / 1000000 + (uint64_t)timeout_ms;
    while (!path && child.out != WSAP_NO_PIPE) {
        uint64_t now = wsap_clock_ns() / 1000000;
        if (now >= end) break;
        struct pollfd ready = {.fd = wsap_pipe_fd(child.out), .events = POLLIN};
        int rc = poll(&ready, 1, (int)(end - now));
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (rc == 0) continue;
        if (!wsap_collect_pipe(&child.out, &out, SHELL_OUTPUT_LIMIT)) break;
        path = find_path(&out);
    }
    bool ok = path && *path && !setenv("PATH", path, 1);
    if (path) wsap_process_wait(&child, 100);
    wsap_process_stop(&child, 0);
    free(out.data);
    return ok;
}
