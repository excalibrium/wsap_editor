#ifdef __linux__
#define _GNU_SOURCE
#else
#define _DARWIN_C_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include "platform/clock.h"
#include "platform/process.h"
#include "ide/process/internal.h"

#include <dirent.h>
#include <limits.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdio.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#ifdef __APPLE__
#include <libproc.h>
#endif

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
    if (!in || !out || port <= 0 || port > UINT16_MAX) return false;
    struct sockaddr_in v4 = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port),
                             .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    struct sockaddr_in6 v6 = {.sin6_family = AF_INET6, .sin6_port = htons((uint16_t)port),
                              .sin6_addr = IN6ADDR_LOOPBACK_INIT};
    const struct sockaddr *address = ipv6 ? (const struct sockaddr *)&v6 : (const struct sockaddr *)&v4;
    int fd = socket(ipv6 ? AF_INET6 : AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;
#ifdef SO_NOSIGPIPE
    /* wsap_ide_write_pipe() suppresses the signal of a socket only on other systems. */
    (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &(int){1}, sizeof(int));
#endif
    /* Without this, the system holds back a short request until the answer to the previous one. */
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &(int){1}, sizeof(int));
    struct pollfd wait = {.fd = fd, .events = POLLOUT};
    int flags = fcntl(fd, F_GETFL), error = 0, copy = -1;
    socklen_t size = sizeof(error);
    if (flags >= 0 && !fcntl(fd, F_SETFD, FD_CLOEXEC) && !fcntl(fd, F_SETFL, flags | O_NONBLOCK) &&
        (!connect(fd, address, ipv6 ? sizeof(v6) : sizeof(v4)) || errno == EINPROGRESS)) {
        uint64_t deadline = wsap_clock_ns() + UINT64_C(1000000000);
        int ready;
        do {
            uint64_t now = wsap_clock_ns();
            int delay = now >= deadline ? 0 : (int)((deadline - now + 999999u) / 1000000u);
            ready = poll(&wait, 1, delay);
        } while (ready < 0 && errno == EINTR);
        if (ready == 1 && !getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) && !error)
            copy = fcntl(fd, F_DUPFD_CLOEXEC, 0);
    }
    if (copy < 0) {
        close(fd);
        return false;
    }
    *in = fd;
    *out = copy;
    return true;
}

int wsap_free_loopback_port(void)
{
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t size = sizeof(address);
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return 0;
    bool ok = !bind(fd, (struct sockaddr *)&address, sizeof(address)) &&
              !getsockname(fd, (struct sockaddr *)&address, &size);
    close(fd);
    return ok ? ntohs(address.sin_port) : 0;
}

void wsap_socket_acknowledge(wsap_pipe stream)
{
#ifdef TCP_QUICKACK
    (void)setsockopt(stream, IPPROTO_TCP, TCP_QUICKACK, &(int){1}, sizeof(int));
#else
    (void)stream;
#endif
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
    if (!child || !spec || !spec->argv || !spec->argv[0] || (spec->env_count && !spec->env)) {
        errno = EINVAL;
        return false;
    }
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
        /* The parent makes the same call. On macOS, the one that comes second can fail with EPERM. */
        if (spec->process_group) (void)setpgid(0, 0);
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
    if (grace_ms < 0) grace_ms = 0;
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

static bool add_port(uint16_t *ports, size_t *count, size_t capacity, uint16_t port)
{
    for (size_t i = 0; i < *count; i++)
        if (ports[i] == port) return true;
    if (*count == capacity) return false;
    ports[(*count)++] = port;
    return true;
}

#ifdef __APPLE__
bool wsap_process_program(int pid, char *path, size_t size)
{
    char found[PROC_PIDPATHINFO_MAXSIZE];
    int length = proc_pidpath(pid, found, sizeof(found));
    if (length <= 0 || (size_t)length >= size) return false;
    memcpy(path, found, (size_t)length);
    path[length] = '\0';
    return true;
}

size_t wsap_process_ports(int pid, uint16_t *ports, size_t capacity)
{
    if (pid <= 0 || !ports || !capacity) return 0;
    int size = proc_pidinfo(pid, PROC_PIDLISTFDS, 0, NULL, 0);
    struct proc_fdinfo *fds = size > 0 ? malloc((size_t)size) : NULL;
    size_t count = 0;
    if (!fds) return 0;
    size = proc_pidinfo(pid, PROC_PIDLISTFDS, 0, fds, size);
    for (int i = 0; i < size / (int)sizeof(*fds); i++) {
        struct socket_fdinfo info;
        if (fds[i].proc_fdtype != PROX_FDTYPE_SOCKET ||
            proc_pidfdinfo(pid, fds[i].proc_fd, PROC_PIDFDSOCKETINFO, &info, sizeof(info)) != (int)sizeof(info) ||
            info.psi.soi_kind != SOCKINFO_TCP || info.psi.soi_proto.pri_tcp.tcpsi_state != TSI_S_LISTEN) continue;
        uint16_t port = ntohs((uint16_t)info.psi.soi_proto.pri_tcp.tcpsi_ini.insi_lport);
        if (!add_port(ports, &count, capacity, port)) break;
    }
    free(fds);
    return count;
}
#elif defined(__linux__)
bool wsap_process_program(int pid, char *path, size_t size)
{
    char link[64];
    snprintf(link, sizeof(link), "/proc/%d/exe", pid);
    ssize_t length = readlink(link, path, size);
    if (length <= 0 || (size_t)length >= size) return false;
    path[length] = '\0';
    /* The kernel marks a program that was replaced since its start, for example by an update. */
    static const char mark[] = " (deleted)";
    char *end = path + length - (sizeof(mark) - 1);
    if (end > path && !strcmp(end, mark)) *end = '\0';
    return true;
}

static bool owns_socket(int pid, unsigned long inode)
{
    char folder[64], path[PATH_MAX], expected[64], target[64];
    snprintf(folder, sizeof(folder), "/proc/%d/fd", pid);
    snprintf(expected, sizeof(expected), "socket:[%lu]", inode);
    DIR *stream = opendir(folder);
    struct dirent *entry;
    bool found = false;
    while (stream && !found && (entry = readdir(stream))) {
        snprintf(path, sizeof(path), "%s/%s", folder, entry->d_name);
        ssize_t length = readlink(path, target, sizeof(target) - 1);
        if (length <= 0) continue;
        target[length] = '\0';
        found = !strcmp(target, expected);
    }
    if (stream) closedir(stream);
    return found;
}

size_t wsap_process_ports(int pid, uint16_t *ports, size_t capacity)
{
    if (pid <= 0 || !ports || !capacity) return 0;
    size_t count = 0;
    for (int v6 = 0; v6 < 2; v6++) {
        char path[64], line[512];
        snprintf(path, sizeof(path), "/proc/%d/net/tcp%s", pid, v6 ? "6" : "");
        FILE *file = fopen(path, "r");
        while (file && fgets(line, sizeof(line), file)) {
            unsigned port, state;
            unsigned long inode;
            /* 0A is the state of a listening socket. */
            if (sscanf(line, "%*d: %*[0-9A-Fa-f]:%x %*[0-9A-Fa-f]:%*x %x %*x:%*x %*x:%*x %*x %*u %*d %lu",
                       &port, &state, &inode) != 3 || state != 0x0a || !owns_socket(pid, inode)) continue;
            if (!add_port(ports, &count, capacity, (uint16_t)port)) break;
        }
        if (file) fclose(file);
    }
    return count;
}
#else
bool wsap_process_program(int pid, char *path, size_t size)
{
    (void)pid, (void)path, (void)size;
    return false;
}

size_t wsap_process_ports(int pid, uint16_t *ports, size_t capacity)
{
    (void)pid, (void)ports, (void)capacity, (void)add_port;
    return 0;
}
#endif
