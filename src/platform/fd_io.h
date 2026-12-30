#ifndef WSAP_PLATFORM_FD_IO_H
#define WSAP_PLATFORM_FD_IO_H

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <unistd.h>

/* Reads up to len bytes. A short read can also indicate the Windows CRT limit. */
static inline ssize_t wsap_fd_read(int fd, void *data, size_t len)
{
#ifdef _WIN32
    return _read(fd, data, wsap_io_size(len));
#else
    return read(fd, data, len);
#endif
}

/* Writes every byte to a blocking descriptor. Retries interrupted writes and
 * reports EIO when the device accepts zero bytes without returning an error. */
static inline bool wsap_fd_write_all(int fd, const void *data, size_t len)
{
    const char *bytes = data;
    while (len) {
#ifdef _WIN32
        ssize_t n = _write(fd, bytes, wsap_io_size(len));
#else
        ssize_t n = write(fd, bytes, len);
#endif
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) {
            if (!n) errno = EIO;
            return false;
        }
        bytes += n;
        len -= (size_t)n;
    }
    return true;
}

/* Copies a blocking byte stream through EOF. The caller owns both descriptors. */
static inline bool wsap_fd_copy(int from, int to)
{
    char buf[32768];
    for (;;) {
        ssize_t n = wsap_fd_read(from, buf, sizeof(buf));
        if (!n) return true;
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 || !wsap_fd_write_all(to, buf, (size_t)n)) return false;
    }
}

#endif
