#ifndef WSAP_IDE_PROC_INTERNAL_H
#define WSAP_IDE_PROC_INTERNAL_H

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

/* Creates a pipe with FD_CLOEXEC set atomically on Linux via pipe2() and via
 * fcntl() on other POSIX platforms. Resets fds to {-1, -1} on failure. */
static inline bool wsap_ide_pipe_cloexec(int fds[2])
{
#ifdef __linux__
    if (pipe2(fds, O_CLOEXEC) != 0) {
        fds[0] = -1;
        fds[1] = -1;
        return false;
    }
    return true;
#else
    if (pipe(fds) != 0) {
        fds[0] = -1;
        fds[1] = -1;
        return false;
    }
    int fl0 = fcntl(fds[0], F_GETFD, 0);
    int fl1 = fcntl(fds[1], F_GETFD, 0);
    if (fl0 < 0 || fl1 < 0 ||
        fcntl(fds[0], F_SETFD, fl0 | FD_CLOEXEC) != 0 ||
        fcntl(fds[1], F_SETFD, fl1 | FD_CLOEXEC) != 0) {
        int saved = errno;
        close(fds[0]);
        close(fds[1]);
        fds[0] = -1;
        fds[1] = -1;
        errno = saved;
        return false;
    }
    return true;
#endif
}

/* Writes to a pipe. If its reader is gone, fails with EPIPE and raises no
 * SIGPIPE, which would end the editor. On macOS, define _DARWIN_C_SOURCE. */
static inline ssize_t wsap_ide_write_pipe(int fd, const void *data, size_t size)
{
#ifdef F_SETNOSIGPIPE
    (void)fcntl(fd, F_SETNOSIGPIPE, 1);
    return write(fd, data, size);
#else
    sigset_t blocked, previous, pending;
    sigemptyset(&blocked);
    sigaddset(&blocked, SIGPIPE);
    bool masked = pthread_sigmask(SIG_BLOCK, &blocked, &previous) == 0;
    ssize_t written = write(fd, data, size);
    int error = errno;
    if (masked) {
        /* Take the signal of this write without consuming a caller's blocked
         * SIGPIPE or blocking if another thread dequeues a shared signal. */
        if (written < 0 && error == EPIPE && sigismember(&previous, SIGPIPE) == 0 &&
            !sigpending(&pending) && sigismember(&pending, SIGPIPE) == 1) {
#if (defined(__linux__) || (defined(_POSIX_C_SOURCE) && _POSIX_C_SOURCE >= 199309L)) && !defined(__APPLE__)
            struct timespec zero = {0, 0};
            while (sigtimedwait(&blocked, NULL, &zero) < 0 && errno == EINTR) {}
#else
            int signal_number;
            (void)sigwait(&blocked, &signal_number);
#endif
        }
        (void)pthread_sigmask(SIG_SETMASK, &previous, NULL);
    }
    errno = error;
    return written;
#endif
}

/* Async-signal-safe dup2() wrapper that retries on EINTR. */
static inline bool wsap_ide_dup2_retry(int oldfd, int newfd)
{
    while (dup2(oldfd, newfd) < 0) {
        if (errno != EINTR) {
            return false;
        }
    }
    return true;
}

/* Moves *fd above STDERR_FILENO with FD_CLOEXEC if it currently occupies
 * STDIN_FILENO, STDOUT_FILENO, or STDERR_FILENO. Async-signal-safe. */
static inline bool wsap_ide_move_fd_above_stdio(int *fd)
{
    if (*fd < 0 || *fd > STDERR_FILENO) {
        return true;
    }
    int moved = fcntl(*fd, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
    if (moved < 0) {
        return false;
    }
    close(*fd);
    *fd = moved;
    return true;
}

/* Builds a child environ array in the parent before fork() by replacing or
 * appending each "KEY=VALUE" string in overrides. Caller retains ownership of
 * the override strings and frees the returned pointer array with free(). */
static inline char **wsap_ide_build_child_env(const char *const *overrides,
                                              size_t override_count)
{
    size_t env_count = 0u;
    if (environ) {
        while (environ[env_count]) {
            env_count++;
        }
    }
    size_t max_entries = SIZE_MAX / sizeof(char *);
    if (override_count >= max_entries ||
        env_count > max_entries - override_count - 1u) {
        return NULL;
    }
    char **envp = malloc((env_count + override_count + 1u) * sizeof(*envp));
    if (!envp) {
        return NULL;
    }
    size_t out = 0u;
    for (size_t i = 0u; i < env_count; i++) {
        const char *entry = environ[i];
        bool replaced = false;
        for (size_t j = 0u; j < override_count; j++) {
            const char *ov = overrides[j];
            if (!ov) {
                continue;
            }
            const char *eq = strchr(ov, '=');
            if (!eq) {
                continue;
            }
            size_t klen = (size_t)(eq - ov) + 1u;
            if (strncmp(entry, ov, klen) == 0) {
                replaced = true;
                break;
            }
        }
        if (!replaced) {
            envp[out++] = (char *)entry;
        }
    }
    for (size_t j = 0u; j < override_count; j++) {
        if (overrides[j]) {
            envp[out++] = (char *)overrides[j];
        }
    }
    envp[out] = NULL;
    return envp;
}

#endif /* WSAP_IDE_PROC_INTERNAL_H */
