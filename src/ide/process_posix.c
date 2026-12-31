#ifdef __linux__
#define _GNU_SOURCE
#else
#define _DARWIN_C_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "platform/process.h"
#include "ide/proc_internal.h"

#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>

int wsap_pipe_fd(wsap_pipe stream) { return stream; }

ssize_t wsap_pipe_read(wsap_pipe stream, void *data, size_t size)
{
    return read(stream, data, size);
}

ssize_t wsap_pipe_write(wsap_pipe stream, const void *data, size_t size)
{
    return wsap_ide_write_pipe(stream, data, size);
}

void wsap_pipe_close(wsap_pipe *stream)
{
    if (*stream >= 0) close(*stream);
    *stream = WSAP_NO_PIPE;
}

bool wsap_connect_loopback(int port, bool ipv6, wsap_pipe *in, wsap_pipe *out)
{
    struct sockaddr_in v4 = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port),
                             .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    struct sockaddr_in6 v6 = {.sin6_family = AF_INET6, .sin6_port = htons((uint16_t)port),
                              .sin6_addr = IN6ADDR_LOOPBACK_INIT};
    const struct sockaddr *address = ipv6 ? (const struct sockaddr *)&v6 : (const struct sockaddr *)&v4;
    if (port <= 0 || port > UINT16_MAX) return false;
    int fd = socket(ipv6 ? AF_INET6 : AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;
#ifdef SO_NOSIGPIPE
    /* wsap_ide_write_pipe() suppresses the signal of a socket only on other systems. */
    (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &(int){1}, sizeof(int));
#endif
    struct pollfd wait = {.fd = fd, .events = POLLOUT};
    int flags = fcntl(fd, F_GETFL), error = 0, copy = -1;
    socklen_t size = sizeof(error);
    if (flags >= 0 && !fcntl(fd, F_SETFD, FD_CLOEXEC) && !fcntl(fd, F_SETFL, flags | O_NONBLOCK) &&
        (!connect(fd, address, ipv6 ? sizeof(v6) : sizeof(v4)) || errno == EINPROGRESS) &&
        poll(&wait, 1, 1000) == 1 && !getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) && !error)
        copy = fcntl(fd, F_DUPFD_CLOEXEC, 0);
    if (copy < 0) {
        close(fd);
        return false;
    }
    *in = fd;
    *out = copy;
    return true;
}

/* Move every pipe above stdio before forking. An editor launched without
 * descriptors 0–2 can otherwise replace a pipe it still needs to duplicate. */
static bool connect_pipe(int fds[2], int parent)
{
    if (!wsap_ide_pipe_cloexec(fds) || !wsap_ide_move_fd_above_stdio(&fds[0]) ||
        !wsap_ide_move_fd_above_stdio(&fds[1]))
        return false;
    int flags = fcntl(fds[parent], F_GETFL, 0);
    return flags >= 0 && fcntl(fds[parent], F_SETFL, flags | O_NONBLOCK) == 0;
}

bool wsap_process_start(struct wsap_process *child, const struct wsap_spawn *spec)
{
    int in[2] = {-1, -1}, out[2] = {-1, -1}, err[2] = {-1, -1};
    int null_fd = -1;
    char **env = spec->env_count ? wsap_ide_build_child_env(spec->env, spec->env_count) : NULL;
    if ((spec->env_count && !env) ||
        (spec->input && !connect_pipe(in, 1)) ||
        (spec->output && !connect_pipe(out, 0)) ||
        (spec->errors == WSAP_CAPTURE && !connect_pipe(err, 0)))
        goto failed;
    if (!spec->input || !spec->output || spec->errors == WSAP_DISCARD) {
        null_fd = open("/dev/null", O_RDWR | O_CLOEXEC);
        if (null_fd < 0 || !wsap_ide_move_fd_above_stdio(&null_fd)) goto failed;
    }
    pid_t pid = fork();
    if (pid < 0) goto failed;
    if (pid == 0) {
        if (spec->process_group && setpgid(0, 0) < 0) _exit(127);
        /* All original pipe ends are close-on-exec. */
        if (!wsap_ide_dup2_retry(spec->input ? in[0] : null_fd, STDIN_FILENO) ||
            !wsap_ide_dup2_retry(spec->output ? out[1] : null_fd, STDOUT_FILENO) ||
            !wsap_ide_dup2_retry(spec->errors == WSAP_MERGE ? STDOUT_FILENO :
                                 spec->errors == WSAP_CAPTURE ? err[1] : null_fd, STDERR_FILENO))
            _exit(127);
        if (env) environ = env;
        if (spec->cwd && spec->cwd[0] && chdir(spec->cwd) < 0) {
            static const char failure[] = "Could not open the working directory\n";
            (void)!write(STDERR_FILENO, failure, sizeof(failure) - 1);
            _exit(126);
        }
        execvp(spec->argv[0], spec->argv);
        static const char message[] = "Could not run the program\n";
        (void)!write(STDERR_FILENO, message, sizeof(message) - 1);
        _exit(127);
    }
    /* Either side can run first. Establish the group before a caller can
     * cancel, including when the child has already reached exec. */
    if (spec->process_group) (void)setpgid(pid, pid);
    free(env);
    wsap_pipe_close(&null_fd);
    wsap_pipe_close(&in[0]);
    wsap_pipe_close(&out[1]);
    wsap_pipe_close(&err[1]);
    *child = (struct wsap_process){.in = in[1], .out = out[0], .err = err[0],
                                   .pid = pid, .code = -1, .process_group = spec->process_group};
    return true;
failed: {
        int error = errno;
        free(env);
        wsap_pipe_close(&null_fd);
        for (int i = 0; i < 2; ++i) {
            wsap_pipe_close(&in[i]);
            wsap_pipe_close(&out[i]);
            wsap_pipe_close(&err[i]);
        }
        errno = error;
        return false;
    }
}

bool wsap_process_wait(struct wsap_process *child, int timeout_ms)
{
    while (child->pid > 0) {
        int status;
        pid_t done = waitpid(child->pid, &status, timeout_ms < 0 ? 0 : WNOHANG);
        if (done < 0 && errno == EINTR) continue;
        if (done) {
            child->pid = 0;
            if (done > 0) {
                if (WIFEXITED(status)) child->code = WEXITSTATUS(status);
                if (WIFSIGNALED(status)) child->signal_number = WTERMSIG(status);
            }
            break;
        }
        if (!timeout_ms) return false;
        int step = timeout_ms < 5 ? timeout_ms : 5;
        nanosleep(&(struct timespec){.tv_nsec = step * 1000000L}, NULL);
        timeout_ms -= step;
    }
    return true;
}

void wsap_process_stop(struct wsap_process *child, int grace_ms)
{
    wsap_pipe_close(&child->in);
    wsap_pipe_close(&child->out);
    wsap_pipe_close(&child->err);
    if (child->pid > 0) {
        int target = child->process_group ? -child->pid : child->pid;
        int signal = child->process_group && !grace_ms ? SIGKILL : SIGTERM;
        if (kill(target, signal) < 0 && child->process_group) kill(child->pid, signal);
        if (!wsap_process_wait(child, grace_ms)) {
            if (kill(target, SIGKILL) < 0 && child->process_group) kill(child->pid, SIGKILL);
            wsap_process_wait(child, -1);
        }
    }
}

bool wsap_process_interrupt(struct wsap_process *child)
{
    return child->pid > 0 && kill(child->pid, SIGINT) == 0;
}

bool wsap_process_running(const struct wsap_process *child)
{
    return child->pid > 0 && kill(child->pid, 0) == 0;
}
