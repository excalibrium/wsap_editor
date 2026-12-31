#include "platform/win32/child.h"
#include "platform/win32/utf.h"

#include <poll.h>
#include <stdio.h>

enum { PIPE_CHUNK = 32768 };

struct wsap_win_pipe {
    HANDLE handle;
    OVERLAPPED op;
    bool pending, socket;
    /* The other stream of a socket. The last one to close also closes the connection. */
    wsap_pipe peer;
    DWORD start, end, error;
    unsigned char data[PIPE_CHUNK];
};

int poll(struct pollfd *fds, nfds_t count, int timeout_ms)
{
    HANDLE events[MAXIMUM_WAIT_OBJECTS];
    DWORD used = 0;
    for (nfds_t i = 0; i < count; ++i) {
        fds[i].revents = 0;
        if (fds[i].fd < 0 || !fds[i].events) continue;
        if (used == MAXIMUM_WAIT_OBJECTS) {
            errno = EINVAL;
            return -1;
        }
        events[used++] = LongToHandle(fds[i].fd);
    }
    DWORD delay = timeout_ms < 0 ? INFINITE : (DWORD)timeout_ms;
    if (!used) {
        Sleep(delay);
        return 0;
    }
    DWORD result = WaitForMultipleObjects(used, events, FALSE, delay);
    if (result == WAIT_TIMEOUT) return 0;
    if (result == WAIT_FAILED) return wsap_file_error(GetLastError());

    int ready = 0;
    for (nfds_t i = 0; i < count; ++i) {
        if (fds[i].fd < 0 || !fds[i].events) continue;
        DWORD state = WaitForSingleObject(LongToHandle(fds[i].fd), 0);
        if (state == WAIT_TIMEOUT) continue;
        fds[i].revents = state == WAIT_OBJECT_0 ? fds[i].events : POLLNVAL;
        ++ready;
    }
    return ready;
}

/* Keep a read outstanding while idle. As long as unread bytes remain, the
 * manual-reset event stays signaled, including on EOF. */
static void begin_read(wsap_pipe pipe)
{
    pipe->start = pipe->end = 0;
    ResetEvent(pipe->op.hEvent);
    if (!ReadFile(pipe->handle, pipe->data, PIPE_CHUNK, &pipe->end, &pipe->op)) {
        DWORD error = GetLastError();
        if (error == ERROR_IO_PENDING) {
            pipe->pending = true;
            return;
        }
        pipe->error = error;
    }
    SetEvent(pipe->op.hEvent);
}

bool wsap_win_pipe_create(wsap_pipe *stream, HANDLE *child, bool input)
{
    static volatile LONG serial;
    wchar_t name[96];
    swprintf(name, ARRAYSIZE(name), L"\\\\.\\pipe\\wsap-editor-%lu-%lu",
             GetCurrentProcessId(), (DWORD)InterlockedIncrement(&serial));
    wsap_pipe p = calloc(1, sizeof(*p));
    if (!p) return false;
    p->op.hEvent = CreateEventW(NULL, TRUE, TRUE, NULL);
    if (!p->op.hEvent) goto fail;
    DWORD access_mode = input ? PIPE_ACCESS_OUTBOUND : PIPE_ACCESS_INBOUND;
    p->handle = CreateNamedPipeW(name, access_mode | FILE_FLAG_OVERLAPPED | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                 PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                                 1, PIPE_CHUNK, PIPE_CHUNK, 0, NULL);
    if (p->handle == INVALID_HANDLE_VALUE) goto fail;

    SECURITY_ATTRIBUTES attributes = {sizeof(attributes), NULL, TRUE};
    HANDLE other = CreateFileW(name, input ? GENERIC_READ : GENERIC_WRITE, 0, &attributes,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (other == INVALID_HANDLE_VALUE) goto fail;
    if (!input) begin_read(p);
    *child = other;
    *stream = p;
    return true;
fail: {
        DWORD error = GetLastError();
        if (p->handle && p->handle != INVALID_HANDLE_VALUE) CloseHandle(p->handle);
        if (p->op.hEvent) CloseHandle(p->op.hEvent);
        free(p);
        wsap_file_error(error);
        return false;
    }
}

bool wsap_connect_loopback(int port, bool ipv6, wsap_pipe *in, wsap_pipe *out)
{
    HANDLE socket = wsap_win_socket_open(port, ipv6);
    if (!socket) return false;
    wsap_pipe pair[2];
    for (int i = 0; i < 2; ++i) {
        pair[i] = calloc(1, sizeof(*pair[i]));
        if (!pair[i]) continue;
        pair[i]->handle = socket;
        pair[i]->socket = true;
        pair[i]->op.hEvent = CreateEventW(NULL, TRUE, TRUE, NULL);
    }
    if (!pair[0] || !pair[1] || !pair[0]->op.hEvent || !pair[1]->op.hEvent) {
        for (int i = 0; i < 2; ++i) {
            if (pair[i] && pair[i]->op.hEvent) CloseHandle(pair[i]->op.hEvent);
            free(pair[i]);
        }
        wsap_win_socket_close(socket);
        return false;
    }
    pair[0]->peer = pair[1];
    pair[1]->peer = pair[0];
    begin_read(pair[1]);
    *in = pair[0];
    *out = pair[1];
    return true;
}

int wsap_pipe_fd(wsap_pipe stream)
{
    return stream ? HandleToLong(stream->op.hEvent) : -1;
}

static bool complete(wsap_pipe pipe)
{
    if (!pipe->pending) return true;
    if (!GetOverlappedResult(pipe->handle, &pipe->op, &pipe->end, FALSE)) {
        DWORD error = GetLastError();
        if (error == ERROR_IO_INCOMPLETE) {
            errno = EAGAIN;
            return false;
        }
        pipe->error = error;
    }
    pipe->pending = false;
    return true;
}

ssize_t wsap_pipe_read(wsap_pipe pipe, void *data, size_t size)
{
    if (!pipe || (!data && size)) {
        errno = EINVAL;
        return -1;
    }
    if (!size) return 0;
    if (!complete(pipe)) return -1;
    if (pipe->error == ERROR_BROKEN_PIPE || pipe->error == ERROR_PIPE_NOT_CONNECTED) return 0;
    if (pipe->error) return wsap_file_error(pipe->error);
    DWORD n = pipe->end - pipe->start;
    if (n > size) n = (DWORD)size;
    memcpy(data, pipe->data + pipe->start, n);
    pipe->start += n;
    if (pipe->start == pipe->end) begin_read(pipe);
    return n;
}

ssize_t wsap_pipe_write(wsap_pipe pipe, const void *data, size_t size)
{
    if (!pipe || (!data && size)) {
        errno = EINVAL;
        return -1;
    }
    if (!size) return 0;
    if (pipe->pending) {
        if (!complete(pipe)) return -1;
        if (pipe->error) return wsap_file_error(pipe->error);
        return (ssize_t)pipe->end;
    }
    DWORD n = size > PIPE_CHUNK ? PIPE_CHUNK : (DWORD)size;
    /* Callers may grow or move their queue while the operation is pending. */
    memcpy(pipe->data, data, n);
    ResetEvent(pipe->op.hEvent);
    if (!WriteFile(pipe->handle, pipe->data, n, &pipe->end, &pipe->op)) {
        DWORD error = GetLastError();
        if (error == ERROR_IO_PENDING) {
            pipe->pending = true;
            errno = EAGAIN;
            return -1;
        }
        SetEvent(pipe->op.hEvent);
        return wsap_file_error(error);
    }
    SetEvent(pipe->op.hEvent);
    return pipe->end;
}

void wsap_pipe_close(wsap_pipe *stream)
{
    wsap_pipe pipe = *stream;
    if (!pipe) return;
    if (pipe->pending) {
        DWORD count;
        CancelIoEx(pipe->handle, &pipe->op);
        GetOverlappedResult(pipe->handle, &pipe->op, &count, TRUE);
    }
    if (pipe->peer) pipe->peer->peer = NULL;
    else if (pipe->socket) wsap_win_socket_close(pipe->handle);
    else CloseHandle(pipe->handle);
    CloseHandle(pipe->op.hEvent);
    free(pipe);
    *stream = WSAP_NO_PIPE;
}
