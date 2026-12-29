#define _GNU_SOURCE

#include "terminal/pty.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifdef __APPLE__
#include <libproc.h>
#include <util.h>
#else
#include <pty.h>
#endif

#define WSAP_PTY_DEFAULT_COLS 80
#define WSAP_PTY_DEFAULT_ROWS 24
#define WSAP_PTY_POLL_STEP_MS 5
#define WSAP_PTY_HUP_WAIT_MS 50
#define WSAP_PTY_TERM_WAIT_MS 50
#define WSAP_PTY_KILL_WAIT_MS 200

static char *process_cwd(pid_t pid)
{
    if (pid <= 0) return NULL;
#ifdef __APPLE__
    struct proc_vnodepathinfo info;
    if (proc_pidinfo(pid, PROC_PIDVNODEPATHINFO, 0, &info, sizeof(info)) == sizeof(info) &&
        info.pvi_cdir.vip_path[0] == '/')
        return strdup(info.pvi_cdir.vip_path);
#elif defined(__linux__)
    char link[64], path[PATH_MAX];
    snprintf(link, sizeof(link), "/proc/%ld/cwd", (long)pid);
    ssize_t n = readlink(link, path, sizeof(path));
    if (n > 0 && (size_t)n < sizeof(path) && path[0] == '/') {
        path[n] = '\0';
        return strdup(path);
    }
#endif
    return NULL;
}

char *wsap_pty_cwd(const struct wsap_pty *pty)
{
    if (!pty || pty->master_fd < 0 || pty->pid <= 0 || pty->exited) return NULL;
    pid_t fg = tcgetpgrp(pty->master_fd);
    char *path = process_cwd(fg);
    if (!path && fg != pty->pid) path = process_cwd(pty->pid);
    return path;
}

static unsigned short clamp_u16(int val, int fallback)
{
    int v = val > 0 ? val : fallback;
    return v > USHRT_MAX ? (unsigned short)USHRT_MAX : (unsigned short)v;
}

static unsigned short pixel_extent(int cells, int cell_px)
{
    if (cells <= 0 || cell_px <= 0)
        return 0;
    int64_t total = (int64_t)cells * (int64_t)cell_px;
    return total > 0 && total <= USHRT_MAX ? (unsigned short)total : 0;
}

static struct winsize make_winsize(int cols, int rows, int cell_w, int cell_h)
{
    unsigned short c = clamp_u16(cols, WSAP_PTY_DEFAULT_COLS);
    unsigned short r = clamp_u16(rows, WSAP_PTY_DEFAULT_ROWS);
    return (struct winsize){
        .ws_col = c,
        .ws_row = r,
        .ws_xpixel = pixel_extent((int)c, cell_w),
        .ws_ypixel = pixel_extent((int)r, cell_h),
    };
}

static void sleep_ms(int ms)
{
    struct timespec req = {
        .tv_sec = ms / 1000,
        .tv_nsec = (long)(ms % 1000) * 1000000L,
    };
    struct timespec rem;
    while (nanosleep(&req, &rem) < 0 && errno == EINTR)
        req = rem;
}

static void reset_child_signals(void)
{
    sigset_t empty;
    sigemptyset(&empty);
    sigprocmask(SIG_SETMASK, &empty, NULL);

    static const int sigs[] = {
        SIGHUP, SIGINT, SIGQUIT, SIGPIPE, SIGTERM,
        SIGTSTP, SIGTTIN, SIGTTOU, SIGCHLD,
    };
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_DFL;
    sigemptyset(&sa.sa_mask);
    for (size_t i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++)
        sigaction(sigs[i], &sa, NULL);
}

static void close_extra_fds(void)
{
#if defined(__linux__) && defined(SYS_close_range)
    if (syscall(SYS_close_range, 3u, ~0u, 0u) == 0)
        return;
#endif
    long max_fd = sysconf(_SC_OPEN_MAX);
    if (max_fd < 1024)
        max_fd = 1024;
    if (max_fd > 65536)
        max_fd = 65536;
    for (int fd = 3; fd < (int)max_fd; fd++)
        close(fd);
}

static void apply_extra_env(const char *const *extra_env)
{
    if (!extra_env)
        return;
    for (size_t i = 0; extra_env[i]; i++) {
        const char *entry = extra_env[i];
        const char *eq = strchr(entry, '=');
        if (!eq || eq == entry)
            continue;
        size_t key_len = (size_t)(eq - entry);
        char stack_key[256];
        char *key = key_len < sizeof(stack_key) ? stack_key : malloc(key_len + 1);
        if (!key)
            continue;
        memcpy(key, entry, key_len);
        key[key_len] = '\0';
        setenv(key, eq + 1, 1);
        if (key != stack_key)
            free(key);
    }
}

static void exec_child(int master_fd, int slave_fd, const struct wsap_pty_spec *spec)
{
    reset_child_signals();
    close(master_fd);

    if (setsid() < 0)
        _exit(126);
    (void)ioctl(slave_fd, TIOCSCTTY, 0);
    (void)tcsetpgrp(slave_fd, getpgrp());

    /* Lift slave_fd above stdio before dup2 so low descriptors cannot overwrite it. */
    int target = slave_fd <= STDERR_FILENO ? fcntl(slave_fd, F_DUPFD, 3) : slave_fd;
    if (target < 0 ||
        dup2(target, STDIN_FILENO) < 0 ||
        dup2(target, STDOUT_FILENO) < 0 ||
        dup2(target, STDERR_FILENO) < 0) {
        _exit(126);
    }
    close_extra_fds();

    if (spec && spec->cwd && spec->cwd[0]) {
        if (chdir(spec->cwd) == 0) {
            char cwd_buf[PATH_MAX];
            if (getcwd(cwd_buf, sizeof(cwd_buf)))
                setenv("PWD", cwd_buf, 1);
        }
    }

    const char *term = (spec && spec->term_env && spec->term_env[0])
        ? spec->term_env
        : "xterm-256color";
    setenv("TERM", term, 1);
    setenv("COLORTERM", "truecolor", 1);
    if (spec)
        apply_extra_env(spec->extra_env);

    if (spec && spec->shell_or_cmd && spec->shell_or_cmd[0]) {
        char *const argv[] = {
            (char *)"/bin/sh",
            (char *)"-c",
            (char *)spec->shell_or_cmd,
            NULL,
        };
        execvp("/bin/sh", argv);
        _exit(127);
    }

    const char *shell = getenv("SHELL");
    if (!shell || !shell[0])
        shell = "/bin/sh";
    char *const argv[] = { (char *)shell, NULL };
    execvp(shell, argv);

    char *const fallback_argv[] = { (char *)"/bin/sh", NULL };
    execvp("/bin/sh", fallback_argv);
    _exit(127);
}

static int decode_wait_status(int status)
{
    if (WIFEXITED(status))
        return WEXITSTATUS(status);
    if (WIFSIGNALED(status))
        return 128 + WTERMSIG(status);
    return status;
}

static void signal_session(pid_t pid, int sig)
{
    (void)kill(-pid, sig);
    (void)kill(pid, sig);
}

static bool wait_for_exit_ms(struct wsap_pty *pty, int max_ms)
{
    for (int waited = 0; waited < max_ms; waited += WSAP_PTY_POLL_STEP_MS) {
        if (wsap_pty_poll_exit(pty))
            return true;
        sleep_ms(WSAP_PTY_POLL_STEP_MS);
    }
    return wsap_pty_poll_exit(pty);
}

int wsap_pty_spawn(struct wsap_pty *pty, const struct wsap_pty_spec *spec)
{
    if (!pty)
        return -1;
    *pty = (struct wsap_pty){
        .master_fd = -1,
        .pid = -1,
        .exited = false,
        .exit_status = 0,
    };

    int cols = spec ? spec->cols : WSAP_PTY_DEFAULT_COLS;
    int rows = spec ? spec->rows : WSAP_PTY_DEFAULT_ROWS;
    int cell_w = spec ? spec->cell_w : 0;
    int cell_h = spec ? spec->cell_h : 0;
    struct winsize ws = make_winsize(cols, rows, cell_w, cell_h);

    int master_fd = -1;
    int slave_fd = -1;
    if (openpty(&master_fd, &slave_fd, NULL, NULL, &ws) < 0)
        return -1;

    if (fcntl(master_fd, F_SETFD, FD_CLOEXEC) < 0) {
        close(master_fd);
        close(slave_fd);
        return -1;
    }
    if (slave_fd > STDERR_FILENO)
        (void)fcntl(slave_fd, F_SETFD, FD_CLOEXEC);

    pid_t pid = fork();
    if (pid < 0) {
        close(master_fd);
        close(slave_fd);
        return -1;
    }
    if (pid == 0)
        exec_child(master_fd, slave_fd, spec);

    close(slave_fd);

    int flags = fcntl(master_fd, F_GETFL, 0);
    if (flags < 0 || fcntl(master_fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        pty->master_fd = master_fd;
        pty->pid = pid;
        wsap_pty_destroy(pty);
        return -1;
    }

    pty->master_fd = master_fd;
    pty->pid = pid;
    return 0;
}

int wsap_pty_resize(struct wsap_pty *pty, int cols, int rows, int cell_w, int cell_h)
{
    if (!pty || pty->exited || pty->master_fd < 0 || cols <= 0 || rows <= 0)
        return -1;
    struct winsize ws = make_winsize(cols, rows, cell_w, cell_h);
    int r;
    do {
        r = ioctl(pty->master_fd, TIOCSWINSZ, &ws);
    } while (r < 0 && errno == EINTR);
    return r < 0 ? -1 : 0;
}

ssize_t wsap_pty_read(struct wsap_pty *pty, char *buf, size_t cap)
{
    if (!pty || !buf || pty->master_fd < 0)
        return -1;
    if (cap == 0)
        return 0;
    for (;;) {
        ssize_t n = read(pty->master_fd, buf, cap);
        if (n > 0)
            return n;
        if (n == 0)
            return -1;
        if (errno == EINTR)
            continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK)
            return 0;
        return -1;
    }
}

ssize_t wsap_pty_write(struct wsap_pty *pty, const char *data, size_t len)
{
    if (!pty || pty->master_fd < 0 || (!data && len > 0))
        return -1;
    if (len == 0)
        return 0;
    for (;;) {
        ssize_t n = write(pty->master_fd, data, len);
        if (n >= 0)
            return n;
        if (errno == EINTR)
            continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK)
            return 0;
        return -1;
    }
}

bool wsap_pty_poll_exit(struct wsap_pty *pty)
{
    if (!pty)
        return true;
    if (pty->exited)
        return true;
    if (pty->pid <= 0) {
        pty->exited = true;
        return true;
    }
    int status = 0;
    pid_t r;
    do {
        r = waitpid(pty->pid, &status, WNOHANG);
    } while (r < 0 && errno == EINTR);

    if (r == pty->pid) {
        pty->exited = true;
        pty->exit_status = decode_wait_status(status);
        return true;
    }
    if (r < 0 && errno == ECHILD) {
        pty->exited = true;
        return true;
    }
    return false;
}

void wsap_pty_destroy(struct wsap_pty *pty)
{
    if (!pty)
        return;
    if (pty->master_fd >= 0) {
        close(pty->master_fd);
        pty->master_fd = -1;
    }
    if (!pty->exited && pty->pid > 0) {
        signal_session(pty->pid, SIGHUP);
        signal_session(pty->pid, SIGCONT);
        if (!wait_for_exit_ms(pty, WSAP_PTY_HUP_WAIT_MS)) {
            signal_session(pty->pid, SIGTERM);
            if (!wait_for_exit_ms(pty, WSAP_PTY_TERM_WAIT_MS)) {
                signal_session(pty->pid, SIGKILL);
                (void)wait_for_exit_ms(pty, WSAP_PTY_KILL_WAIT_MS);
            }
        }
    }
    pty->pid = -1;
    pty->exited = true;
}
