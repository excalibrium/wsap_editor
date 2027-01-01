#define _POSIX_C_SOURCE 200809L

#include "ide/process/subprocess.h"

#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

bool wsap_start_tool(struct wsap_process *child, struct wsap_spawn spec,
                     const char *command, const char *const *args, size_t count)
{
    if (!child || !command || !command[0] || (count && !args) ||
        count > SIZE_MAX / sizeof(char *) - 2) return false;
    char **argv = malloc((count + 2) * sizeof(*argv));
    if (!argv) return false;
    argv[0] = (char *)command;
    for (size_t i = 0; i < count; ++i) argv[i + 1] = (char *)args[i];
    argv[count + 1] = NULL;
    spec.argv = argv;
    spec.input = spec.output = true;
    bool ok = wsap_process_start(child, &spec);
    free(argv);
    return ok;
}

static bool retry_io(void)
{
    return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
}

bool wsap_capture_reserve(struct wsap_capture *buf, size_t extra, size_t limit)
{
    if (buf->size > limit || extra > limit - buf->size || buf->size + extra == SIZE_MAX) {
        errno = EFBIG;
        return false;
    }
    size_t need = buf->size + extra + 1;
    if (need <= buf->capacity) return true;
    size_t cap = buf->capacity ? buf->capacity : 4096;
    if (cap < need) cap = cap <= SIZE_MAX / 2 ? cap * 2 : SIZE_MAX;
    if (cap < need) cap = need;
    if (cap > limit) cap = limit + 1;
    char *next = realloc(buf->data, cap);
    if (!next) return false;
    buf->data = next;
    buf->capacity = cap;
    return true;
}

bool wsap_capture_append(struct wsap_capture *buf, const char *bytes, size_t size)
{
    if (!size) return true;
    if (!wsap_capture_reserve(buf, size, SIZE_MAX)) return false;
    memcpy(buf->data + buf->size, bytes, size);
    buf->size += size;
    buf->data[buf->size] = '\0';
    return true;
}

/* Read one chunk per ready stream so a busy child cannot starve its input. */
bool wsap_collect_pipe(wsap_pipe *pipe, struct wsap_capture *buf, size_t limit)
{
    if (!wsap_capture_reserve(buf, 1, limit)) return false;
    size_t room = buf->capacity - buf->size - 1;
    if (room > limit - buf->size) room = limit - buf->size;
    ssize_t got = wsap_pipe_read(*pipe, buf->data + buf->size, room > 65536 ? 65536 : room);
    if (got < 0) return retry_io();
    buf->size += (size_t)got;
    if (buf->size >= limit) {
        errno = EFBIG;
        return false;
    }
    if (!got) {
        buf->data[buf->size] = '\0';
        wsap_pipe_close(pipe);
    }
    return true;
}

bool wsap_capture_cmd(struct wsap_spawn spec, const char *input, size_t length,
                      size_t limit, char **output, size_t *size, char **errors, int *code)
{
    if (output) *output = NULL;
    if (errors) *errors = NULL;
    if (size) *size = 0;
    if (code) *code = -1;
    if (!spec.argv || !spec.argv[0] || (!input && length)) {
        errno = EINVAL;
        return false;
    }

    spec.input = length != 0;
    spec.output = output != NULL;
    if (errors) spec.errors = WSAP_CAPTURE;
    struct wsap_process child;
    if (!wsap_process_start(&child, &spec)) return false;

    struct wsap_capture out = {0}, err = {0};
    while (child.in != WSAP_NO_PIPE || child.out != WSAP_NO_PIPE || child.err != WSAP_NO_PIPE) {
        struct pollfd fds[] = {
            {.fd = wsap_pipe_fd(child.in), .events = POLLOUT},
            {.fd = wsap_pipe_fd(child.out), .events = POLLIN},
            {.fd = wsap_pipe_fd(child.err), .events = POLLIN},
        };
        if (poll(fds, 3, -1) < 0) {
            if (errno == EINTR) continue;
            goto failed;
        }
        if (fds[0].revents) {
            ssize_t sent = wsap_pipe_write(child.in, input, length);
            if (sent > 0) {
                input += sent;
                length -= (size_t)sent;
            } else if (sent < 0 && !retry_io()) {
                if (errno != EPIPE) goto failed;
                length = 0;
            }
            if (!length) wsap_pipe_close(&child.in);
        }
        if (fds[1].revents && !wsap_collect_pipe(&child.out, &out, limit)) goto failed;
        if (fds[2].revents && !wsap_collect_pipe(&child.err, &err, limit)) goto failed;
    }

    wsap_process_wait(&child, -1);
    if (code) *code = child.code;
    wsap_process_stop(&child, 0);
    if (output) *output = out.data;
    else free(out.data);
    if (errors) *errors = err.data;
    else free(err.data);
    if (size) *size = out.size;
    return true;
failed: {
        int error = errno;
        wsap_process_stop(&child, 0);
        free(out.data);
        free(err.data);
        errno = error;
        return false;
    }
}

bool wsap_run_cmd(char *const argv[], char **out_buf, size_t *out_len,
                  size_t max_bytes, int *out_exit)
{
    return wsap_capture_cmd((struct wsap_spawn){.argv = argv}, NULL, 0, max_bytes,
                            out_buf, out_len, NULL, out_exit);
}
