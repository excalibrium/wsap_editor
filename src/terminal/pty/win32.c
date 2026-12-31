#include "terminal/pty/pty.h"
#include "platform/win32/child.h"
#include "platform/win32/utf.h"

#include <wchar.h>

static SHORT dimension(int value, int fallback)
{
    return (SHORT)(value <= 0 ? fallback : value > SHRT_MAX ? SHRT_MAX : value);
}

static wchar_t *shell_command(const char *command)
{
    wchar_t system[MAX_PATH];
    UINT n = GetSystemDirectoryW(system, ARRAYSIZE(system));
    if (!n || n >= ARRAYSIZE(system)) return NULL;
    wchar_t *cmd = command && *command ? wsap_wide(command) : NULL;
    if (command && *command && !cmd) return NULL;
    size_t cmd_len = cmd ? wcslen(cmd) : 0;
    if (cmd_len > 32768u - 48u || (size_t)n > 32768u - 48u - cmd_len) {
        free(cmd);
        return NULL;
    }
    size_t capacity = (size_t)n + cmd_len + 48u;
    wchar_t *line = malloc(capacity * sizeof(*line));
    if (line) {
        /* /E:ON guarantees %cd:~,% expansion even when the registry disables
         * Command Extensions; /V:OFF keeps '!' literal under registry overrides. */
        int wrote = cmd
            ? swprintf(line, capacity, L"\"%ls\\cmd.exe\" /D /E:ON /V:OFF /S /C \"%ls\"", system, cmd)
            : swprintf(line, capacity, L"\"%ls\\cmd.exe\" /D", system);
        if (wrote < 0 || (size_t)wrote >= capacity) {
            free(line);
            line = NULL;
        }
    }
    free(cmd);
    return line;
}

int wsap_pty_spawn(struct wsap_pty *pty, const struct wsap_pty_spec *spec)
{
    if (!pty) return -1;
    if (!spec) spec = &(struct wsap_pty_spec){0};
    *pty = (struct wsap_pty){.master_fd = -1, .pid = -1, .child.code = -1};
    HANDLE input = NULL, output = NULL;
    if (spec->argv && (!spec->argv[0] || !*spec->argv[0])) return -1;
    wchar_t *line = spec->argv ? NULL : shell_command(spec->shell_or_cmd);
    const char *term = spec->term_env && *spec->term_env ? spec->term_env : "xterm-256color";
    size_t length = strlen(term) + sizeof("TERM=");
    char *term_pair = malloc(length);
    size_t extra = 0;
    if (spec->extra_env) while (spec->extra_env[extra]) ++extra;
    if (extra > SIZE_MAX - 2u) goto failed;
    const char **env = calloc(extra + 2, sizeof(*env));
    if ((!spec->argv && !line) || !term_pair || !env) goto failed;
    snprintf(term_pair, length, "TERM=%s", term);
    env[0] = term_pair;
    env[1] = "COLORTERM=truecolor";
    for (size_t i = 0; i < extra; ++i) env[2 + i] = spec->extra_env[i];

    /* ConPTY owns synchronous endpoints. The editor waits on the overlapped
     * ends, so a full input pipe cannot stop the reader from draining output. */
    if (!wsap_win_pipe_create(&pty->child.in, &input, true) ||
        !wsap_win_pipe_create(&pty->child.out, &output, false)) goto failed;
    COORD size = {dimension(spec->cols, 80), dimension(spec->rows, 24)};
    if (FAILED(CreatePseudoConsole(size, input, output, 0, &pty->console))) goto failed;
    struct stat st;
    const char *cwd = spec->cwd && *spec->cwd ? spec->cwd : ".";
    if (stat(cwd, &st) || !S_ISDIR(st.st_mode)) {
        if (spec->argv) goto failed;
        cwd = ".";
    }
    pty->cwd = realpath(cwd, NULL);
    if (spec->argv && !pty->cwd) goto failed;
    struct wsap_spawn launch = {.argv = (char *const *)spec->argv, .cwd = pty->cwd,
                                .env = env, .env_count = extra + 2};
    if (!wsap_win_launch(&pty->child, &launch, NULL, pty->console, line)) goto failed;
    CloseHandle(input);
    CloseHandle(output);
    pty->pid = pty->child.pid;
    pty->master_fd = wsap_pipe_fd(pty->child.out);
    free(term_pair);
    free(env);
    free(line);
    return 0;

failed:
    if (input) CloseHandle(input);
    if (output) CloseHandle(output);
    free(term_pair);
    free(env);
    free(line);
    wsap_pty_destroy(pty);
    return -1;
}

int wsap_pty_resize(struct wsap_pty *pty, int cols, int rows, int cell_w, int cell_h)
{
    (void)cell_w;
    (void)cell_h;
    if (!pty || pty->exited || !pty->console || cols <= 0 || rows <= 0) return -1;
    COORD size = {dimension(cols, 80), dimension(rows, 24)};
    return SUCCEEDED(ResizePseudoConsole(pty->console, size)) ? 0 : -1;
}

ssize_t wsap_pty_read(struct wsap_pty *pty, char *buf, size_t cap)
{
    if (!pty || !pty->child.out || !buf) return -1;
    if (!cap) return 0;
    ssize_t n = wsap_pipe_read(pty->child.out, buf, cap);
    if (n < 0 && errno == EAGAIN) return 0;
    return n == 0 ? -1 : n;
}

ssize_t wsap_pty_write(struct wsap_pty *pty, const char *data, size_t len)
{
    if (!pty || !pty->child.in || pty->exited || (!data && len > 0)) return -1;
    if (!len) return 0;
    ssize_t n = wsap_pipe_write(pty->child.in, data, len);
    return n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) ? 0 : n;
}

bool wsap_pty_poll_exit(struct wsap_pty *pty)
{
    if (!pty || pty->exited) return true;
    if (!wsap_process_wait(&pty->child, 0)) return false;
    pty->exit_status = pty->child.code;
    pty->exited = true;
    if (pty->console) {
        ClosePseudoConsole(pty->console);
        pty->console = NULL;
    }
    return true;
}

char *wsap_pty_cwd(const struct wsap_pty *pty)
{
    return pty && pty->cwd ? strdup(pty->cwd) : NULL;
}

void wsap_pty_destroy(struct wsap_pty *pty)
{
    if (!pty) return;
    /* Close the output stream before releasing ConPTY. Older Windows versions
     * can wait for the output to drain after the reader has already stopped. */
    wsap_process_stop(&pty->child, 0);
    if (pty->console) ClosePseudoConsole(pty->console);
    pty->console = NULL;
    free(pty->cwd);
    pty->cwd = NULL;
    pty->pid = -1;
    pty->master_fd = -1;
    pty->exited = true;
}
