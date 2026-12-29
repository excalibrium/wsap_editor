#ifdef __linux__
#define _GNU_SOURCE
#else
#define _XOPEN_SOURCE 700
#endif

#include "ide/subprocess.h"
#include "ide/proc_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

bool wsap_run_cmd(char *const argv[], char **out_buf, size_t *out_len,
                  size_t max_bytes, int *out_exit)
{
    if (out_buf) {
        *out_buf = NULL;
    }
    if (out_len) {
        *out_len = 0u;
    }
    if (out_exit) {
        *out_exit = -1;
    }
    if (!argv || !argv[0]) {
        return false;
    }
    int pipe_fds[2] = { -1, -1 };
    if (out_buf && !wsap_ide_pipe_cloexec(pipe_fds)) {
        return false;
    }
    pid_t pid = fork();
    if (pid < 0) {
        if (out_buf) {
            close(pipe_fds[0]);
            close(pipe_fds[1]);
        }
        return false;
    }
    if (pid == 0) {
        if (out_buf) {
            close(pipe_fds[0]);
            if (!wsap_ide_move_fd_above_stdio(&pipe_fds[1]) ||
                !wsap_ide_dup2_retry(pipe_fds[1], STDOUT_FILENO)) {
                _exit(127);
            }
            close(pipe_fds[1]);
        }
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            if (devnull != STDIN_FILENO) {
                (void)wsap_ide_dup2_retry(devnull, STDIN_FILENO);
            }
            if (devnull != STDERR_FILENO) {
                (void)wsap_ide_dup2_retry(devnull, STDERR_FILENO);
            }
            if (!out_buf && devnull != STDOUT_FILENO) {
                (void)wsap_ide_dup2_retry(devnull, STDOUT_FILENO);
            }
            if (devnull > STDERR_FILENO) {
                close(devnull);
            }
        }
        execvp(argv[0], argv);
        _exit(127);
    }

    bool read_ok = true;
    char *buf = NULL;
    size_t len = 0u;
    if (out_buf) {
        close(pipe_fds[1]);
        size_t max_cap = (max_bytes < SIZE_MAX) ? (max_bytes + 1u) : SIZE_MAX;
        size_t cap = max_cap < 4096u ? max_cap : 4096u;
        buf = malloc(cap);
        if (!buf) {
            read_ok = false;
        }
        bool overflow = false;
        while (read_ok && !overflow) {
            if (len + 1u >= cap) {
                if (cap >= max_cap) {
                    overflow = true;
                    break;
                }
                size_t ncap = (cap <= max_cap / 2u) ? (cap * 2u) : max_cap;
                char *next = realloc(buf, ncap);
                if (!next) {
                    read_ok = false;
                    break;
                }
                buf = next;
                cap = ncap;
            }
            ssize_t n = read(pipe_fds[0], buf + len, cap - len - 1u);
            if (n == 0) {
                break;
            }
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                read_ok = false;
                break;
            }
            len += (size_t)n;
        }
        close(pipe_fds[0]);
        if (overflow) {
            kill(pid, SIGKILL);
            read_ok = false;
        } else if (buf) {
            buf[len] = '\0';
        }
    }

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            free(buf);
            return false;
        }
    }
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    if (out_exit) {
        *out_exit = code;
    }
    if (!read_ok) {
        free(buf);
        return false;
    }
    if (out_buf) {
        *out_buf = buf;
        if (out_len) {
            *out_len = len;
        }
    }
    return true;
}
