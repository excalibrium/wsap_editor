#define _XOPEN_SOURCE 700

#include "ide/subprocess.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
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
    int pipe_fds[2] = { -1, -1 };
    if (out_buf && pipe(pipe_fds) != 0) {
        return false;
    }
    if (out_buf) {
        fcntl(pipe_fds[0], F_SETFD, FD_CLOEXEC);
        fcntl(pipe_fds[1], F_SETFD, FD_CLOEXEC);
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
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (!out_buf) {
                dup2(devnull, STDOUT_FILENO);
            }
            if (devnull > STDERR_FILENO) {
                close(devnull);
            }
        }
        if (out_buf) {
            dup2(pipe_fds[1], STDOUT_FILENO);
            close(pipe_fds[0]);
            close(pipe_fds[1]);
        }
        execvp(argv[0], argv);
        _exit(127);
    }

    bool read_ok = true;
    char *buf = NULL;
    size_t len = 0u;
    if (out_buf) {
        close(pipe_fds[1]);
        size_t cap = max_bytes < 4096u ? max_bytes + 1u : 4096u;
        buf = malloc(cap);
        if (!buf) {
            read_ok = false;
        }
        bool overflow = false;
        while (read_ok && !overflow) {
            if (len + 1u >= cap) {
                size_t ncap = cap * 2u;
                if (ncap > max_bytes + 1u) {
                    ncap = max_bytes + 1u;
                }
                if (ncap <= cap) {
                    overflow = true;
                    break;
                }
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
