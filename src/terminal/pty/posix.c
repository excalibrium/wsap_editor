#define _GNU_SOURCE

#include "terminal/pty/pty.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char **environ;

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

static bool pty_has_fd(const struct wsap_pty *pty)
{
    /* Guard zero-initialized structs (master_fd == 0, pid == 0) from treating stdin as a PTY. */
    return pty && pty->master_fd >= 0 && (pty->master_fd > 0 || pty->pid != 0);
}

char *wsap_pty_cwd(const struct wsap_pty *pty)
{
    if (!pty_has_fd(pty) || pty->pid <= 0 || pty->exited) return NULL;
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

static void close_extra_fds(long max_fd)
{
#if defined(__linux__) && defined(SYS_close_range)
    if (syscall(SYS_close_range, 3u, ~0u, 0u) == 0)
        return;
#endif
    for (int fd = 3; fd < (int)max_fd; fd++)
        close(fd);
}

struct child_env_list {
    char **items;
    size_t count;
    size_t cap;
};

static void child_env_free(struct child_env_list *env)
{
    if (!env->items)
        return;
    for (size_t i = 0; i < env->count; i++)
        free(env->items[i]);
    free(env->items);
    *env = (struct child_env_list){ 0 };
}

static bool child_env_set(struct child_env_list *env, const char *key,
                          size_t key_len, const char *val)
{
    if (!key || key_len == 0u || !val)
        return true;
    size_t val_len = strlen(val);
    if (val_len > SIZE_MAX - 2u || key_len > SIZE_MAX - val_len - 2u)
        return false;
    char *entry = malloc(key_len + 1u + val_len + 1u);
    if (!entry)
        return false;
    memcpy(entry, key, key_len);
    entry[key_len] = '=';
    memcpy(entry + key_len + 1u, val, val_len + 1u);

    for (size_t i = 0; i < env->count; i++) {
        if (strncmp(env->items[i], key, key_len) == 0 &&
            env->items[i][key_len] == '=') {
            free(env->items[i]);
            env->items[i] = entry;
            return true;
        }
    }
    if (env->count + 2u > env->cap) {
        size_t need = env->count + 2u;
        size_t next = env->cap ? env->cap : 32u;
        while (next < need) {
            if (next > SIZE_MAX / 2u / sizeof(*env->items)) {
                free(entry);
                return false;
            }
            next *= 2u;
        }
        if (next > SIZE_MAX / sizeof(*env->items)) {
            free(entry);
            return false;
        }
        char **grown = realloc(env->items, next * sizeof(*env->items));
        if (!grown) {
            free(entry);
            return false;
        }
        env->items = grown;
        env->cap = next;
    }
    env->items[env->count++] = entry;
    env->items[env->count] = NULL;
    return true;
}

/* Builds the child environment before fork() so the child never calls
 * non-async-signal-safe malloc() or setenv() in a multithreaded process. */
static bool build_child_env(struct child_env_list *env,
                            const struct wsap_pty_spec *spec,
                            const char *resolved_cwd)
{
    *env = (struct child_env_list){ 0 };
    if (environ) {
        for (size_t i = 0; environ[i]; i++) {
            const char *eq = strchr(environ[i], '=');
            if (!eq || eq == environ[i])
                continue;
            if (!child_env_set(env, environ[i], (size_t)(eq - environ[i]), eq + 1)) {
                child_env_free(env);
                return false;
            }
        }
    }
    if (resolved_cwd && resolved_cwd[0]) {
        if (!child_env_set(env, "PWD", 3u, resolved_cwd)) {
            child_env_free(env);
            return false;
        }
    }
    const char *term = (spec && spec->term_env && spec->term_env[0])
        ? spec->term_env
        : "xterm-256color";
    if (!child_env_set(env, "TERM", 4u, term) ||
        !child_env_set(env, "COLORTERM", 9u, "truecolor")) {
        child_env_free(env);
        return false;
    }
    if (spec && spec->extra_env) {
        for (size_t i = 0; spec->extra_env[i]; i++) {
            const char *entry = spec->extra_env[i];
            const char *eq = strchr(entry, '=');
            if (!eq || eq == entry)
                continue;
            if (!child_env_set(env, entry, (size_t)(eq - entry), eq + 1)) {
                child_env_free(env);
                return false;
            }
        }
    }
    return env->items != NULL;
}

static char *resolve_shell_path(const char *shell)
{
    if (!shell || !shell[0])
        return strdup("/bin/sh");
    if (strchr(shell, '/'))
        return strdup(shell);
    const char *path = getenv("PATH");
    if (!path || !path[0])
        return strdup("/bin/sh");
    size_t slen = strlen(shell);
    const char *p = path;
    while (*p) {
        const char *colon = strchr(p, ':');
        size_t dlen = colon ? (size_t)(colon - p) : strlen(p);
        char cand[PATH_MAX];
        int n;
        if (dlen == 0u) {
            n = snprintf(cand, sizeof(cand), "./%s", shell);
        } else if (dlen < sizeof(cand) && slen < sizeof(cand) - dlen - 1u) {
            n = snprintf(cand, sizeof(cand), "%.*s/%s", (int)dlen, p, shell);
        } else {
            n = -1;
        }
        struct stat st;
        if (n > 0 && (size_t)n < sizeof(cand) &&
            access(cand, X_OK) == 0 && stat(cand, &st) == 0 && S_ISREG(st.st_mode))
            return strdup(cand);
        if (!colon)
            break;
        p = colon + 1;
    }
    return strdup("/bin/sh");
}

static int open_pty_pair(int *master_out, int *slave_out, const struct winsize *ws)
{
#if defined(__linux__)
    int master_fd = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (master_fd < 0)
        return -1;
    char pts_name[128];
    if (grantpt(master_fd) != 0 || unlockpt(master_fd) != 0 ||
        ptsname_r(master_fd, pts_name, sizeof(pts_name)) != 0) {
        close(master_fd);
        return -1;
    }
    int slave_fd = open(pts_name, O_RDWR | O_NOCTTY | O_CLOEXEC);
    if (slave_fd < 0) {
        close(master_fd);
        return -1;
    }
    (void)ioctl(slave_fd, TIOCSWINSZ, ws);
    *master_out = master_fd;
    *slave_out = slave_fd;
    return 0;
#else
    int master_fd = -1;
    int slave_fd = -1;
    struct winsize copy = *ws;
    if (openpty(&master_fd, &slave_fd, NULL, NULL, &copy) < 0)
        return -1;
    if (fcntl(master_fd, F_SETFD, FD_CLOEXEC) < 0 ||
        fcntl(slave_fd, F_SETFD, FD_CLOEXEC) < 0) {
        close(master_fd);
        close(slave_fd);
        return -1;
    }
    *master_out = master_fd;
    *slave_out = slave_fd;
    return 0;
#endif
}

struct child_launch {
    const char *cwd;
    const char *exec_path;
    const char *shell_or_cmd;
    const char *const *argv;
    char *const *envp;
    long max_fd;
};

static void exec_child(int master_fd, int slave_fd, const struct child_launch *launch)
{
    reset_child_signals();
    close(master_fd);

    if (setsid() < 0)
        _exit(126);
    (void)ioctl(slave_fd, TIOCSCTTY, 0);
    (void)tcsetpgrp(slave_fd, getpgrp());
#ifdef __APPLE__
    /* macOS discards unread output when the last slave descriptor closes. If
     * the session has opened /dev/tty, exit waits until the master reads the
     * output or closes. */
    int tty = open("/dev/tty", O_WRONLY);
    if (tty >= 0)
        close(tty);
#endif

    /* Lift slave_fd above stdio before dup2 so low descriptors cannot overwrite it. */
    int target = slave_fd <= STDERR_FILENO ? fcntl(slave_fd, F_DUPFD, 3) : slave_fd;
    if (target < 0 ||
        dup2(target, STDIN_FILENO) < 0 ||
        dup2(target, STDOUT_FILENO) < 0 ||
        dup2(target, STDERR_FILENO) < 0) {
        _exit(126);
    }
    close_extra_fds(launch->max_fd);

    if (launch->cwd && launch->cwd[0] && chdir(launch->cwd) < 0 && launch->argv)
        _exit(126);

    if (launch->argv) {
        execve(launch->argv[0], (char *const *)launch->argv, launch->envp);
        static const char message[] = "Could not start the requested program\n";
        (void)!write(STDERR_FILENO, message, sizeof(message) - 1);
        _exit(127);
    }

    if (launch->shell_or_cmd && launch->shell_or_cmd[0]) {
        char *const argv[] = {
            (char *)"/bin/sh",
            (char *)"-c",
            (char *)launch->shell_or_cmd,
            NULL,
        };
        execve("/bin/sh", argv, launch->envp);
        _exit(127);
    }

    char *const argv[] = { (char *)launch->exec_path, NULL };
    execve(launch->exec_path, argv, launch->envp);

    char *const fallback_argv[] = { (char *)"/bin/sh", NULL };
    execve("/bin/sh", fallback_argv, launch->envp);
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
    if (open_pty_pair(&master_fd, &slave_fd, &ws) < 0)
        return -1;

    char cwd_buf[PATH_MAX];
    const char *resolved_cwd = NULL;
    if (spec && spec->cwd && spec->cwd[0] && realpath(spec->cwd, cwd_buf)) {
        struct stat st;
        if (stat(cwd_buf, &st) == 0 && S_ISDIR(st.st_mode))
            resolved_cwd = cwd_buf;
    }

    const char *const *argv = spec ? spec->argv : NULL;
    if (argv) {
        struct stat exe_st;
        if (!argv[0] || argv[0][0] != '/' ||
            access(argv[0], X_OK) != 0 ||
            stat(argv[0], &exe_st) != 0 || !S_ISREG(exe_st.st_mode) ||
            (spec->cwd && *spec->cwd && !resolved_cwd)) {
            close(master_fd);
            close(slave_fd);
            return -1;
        }
    }
    struct child_env_list child_env = { 0 };
    if (!build_child_env(&child_env, spec, resolved_cwd)) {
        close(master_fd);
        close(slave_fd);
        return -1;
    }

    const char *shell_or_cmd = (spec && spec->shell_or_cmd && spec->shell_or_cmd[0])
        ? spec->shell_or_cmd : NULL;
    char *exec_path = argv || shell_or_cmd ? NULL : resolve_shell_path(getenv("SHELL"));
    if (!argv && !shell_or_cmd && !exec_path) {
        child_env_free(&child_env);
        close(master_fd);
        close(slave_fd);
        return -1;
    }

    long max_fd = sysconf(_SC_OPEN_MAX);
    if (max_fd < 1024)
        max_fd = 1024;
    if (max_fd > 65536)
        max_fd = 65536;

    struct child_launch launch = {
        .cwd = spec ? spec->cwd : NULL,
        .exec_path = exec_path ? exec_path : "/bin/sh",
        .shell_or_cmd = shell_or_cmd,
        .argv = argv,
        .envp = child_env.items,
        .max_fd = max_fd,
    };

    pid_t pid = fork();
    if (pid < 0) {
        free(exec_path);
        child_env_free(&child_env);
        close(master_fd);
        close(slave_fd);
        return -1;
    }
    if (pid == 0)
        exec_child(master_fd, slave_fd, &launch);

    free(exec_path);
    child_env_free(&child_env);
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
    if (!pty_has_fd(pty) || pty->exited || cols <= 0 || rows <= 0)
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
    if (!pty_has_fd(pty) || !buf)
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
    if (!pty_has_fd(pty) || (!data && len > 0))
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
    if (pty_has_fd(pty)) {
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
