#ifndef WSAP_TEST_TERMINAL_CAPTURE_H
#define WSAP_TEST_TERMINAL_CAPTURE_H

#include "terminal/pty/pty.h"
#include <assert.h>
#include <fcntl.h>
#include <unistd.h>
#ifdef _WIN32
#include "platform/win32/child.h"
#endif

/* Attaches a write-only PTY to a terminal fixture. Returns the owned reader. */
static inline int test_terminal_capture(struct wsap_pty *pty)
{
    pty->pid = -1;
#ifdef _WIN32
    HANDLE reader;
    assert(wsap_win_pipe_create(&pty->child.in, &reader, true));
    pty->master_fd = wsap_pipe_fd(pty->child.in);
    int fd = _open_osfhandle((intptr_t)reader, _O_RDONLY | _O_BINARY);
    assert(fd >= 0);
    return fd;
#else
    int fds[2];
    assert(pipe(fds) == 0 && fcntl(fds[0], F_SETFL, O_NONBLOCK) == 0);
    pty->master_fd = fds[1];
    return fds[0];
#endif
}

/* Reads already delivered terminal input without waiting for another key. */
static inline ssize_t test_terminal_read(int fd, char *bytes, size_t capacity)
{
#ifdef _WIN32
    DWORD available = 0;
    if (!PeekNamedPipe((HANDLE)_get_osfhandle(fd), NULL, 0, NULL, &available, NULL) ||
        !available)
        return -1;
    return _read(fd, bytes, wsap_io_size(capacity));
#else
    return read(fd, bytes, capacity);
#endif
}

#endif
