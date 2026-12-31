#define _XOPEN_SOURCE 700

#include "terminal/pty/pty.h"
#include "terminal/terminal.h"
#include "../test_support.h"

#include <assert.h>
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifndef _WIN32
#include <sys/wait.h>
#endif

static void sleep_ms(int ms)
{
    struct timespec req = {
        .tv_sec = ms / 1000,
        .tv_nsec = (long)(ms % 1000) * 1000000L,
    };
    nanosleep(&req, NULL);
}

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static bool snapshot_find_text(const struct wsap_vtcore_snapshot *snap,
                               const char *needle, int *out_row, int *out_col)
{
    if (!snap || !needle)
        return false;
    const struct wsap_vtcore_view *view = wsap_vtcore_snapshot_view(snap);
    if (!view || view->size.x <= 0 || view->size.y <= 0)
        return false;
    size_t nlen = strlen(needle);
    char *line = malloc((size_t)view->size.x + 1);
    assert(line != NULL);

    bool found = false;
    for (int y = 0; y < view->size.y; y++) {
        const struct wsap_vtcore_cell *row = wsap_vtcore_snapshot_row(snap, y);
        assert(row != NULL);
        for (int x = 0; x < view->size.x; x++) {
            uint32_t cp = row[x].text;
            if (cp == 0 || (cp & WSAP_VTCORE_TEXT_CLUSTER) || cp > 0x7F)
                line[x] = ' ';
            else
                line[x] = (char)cp;
        }
        line[view->size.x] = '\0';
        const char *hit = strstr(line, needle);
        if (hit && nlen > 0) {
            if (out_row)
                *out_row = y;
            if (out_col)
                *out_col = (int)(hit - line);
            found = true;
            break;
        }
    }
    free(line);
    return found;
}

static bool pump_until_exit(struct wsap_term *t, int timeout_ms)
{
    int64_t deadline = now_ms() + timeout_ms;
    while (now_ms() < deadline) {
        (void)wsap_term_pump(t);
        if (t->exited)
            return true;
        sleep_ms(5);
    }
    return t->exited;
}

static bool pump_until_text(struct wsap_term *t, const char *needle,
                            int timeout_ms, int *out_row, int *out_col)
{
    int64_t deadline = now_ms() + timeout_ms;
    while (now_ms() < deadline) {
        (void)wsap_term_pump(t);
        if (snapshot_find_text(wsap_term_snapshot(t), needle, out_row, out_col))
            return true;
        sleep_ms(5);
    }
    return false;
}

#ifdef _WIN32
static void test_conpty(void)
{
    struct wsap_term *t = wsap_term_create(80, 24, NULL, "echo WSAP:%TERM%&exit /b 23", "Test");
    assert(t && t->worker_active && wsap_term_fd(t) >= 0 && wsap_term_wake_fd(t) >= 0);
    assert(pump_until_exit(t, 5000));
    assert(t->exit_status == 23 && wsap_term_fd(t) == -1);
    assert(snapshot_find_text(wsap_term_snapshot(t), "WSAP:xterm-256color", NULL, NULL));
    wsap_term_destroy(t);

    t = wsap_term_create(80, 24, NULL, NULL, "Shell");
    assert(t && t->worker_active);
    /* The command echo contains a variable. Only the child's reply contains its value. */
    const char *input = "echo Ready:%COLORTERM%\r";
    assert(wsap_term_send_text(t, input, strlen(input)));
    struct pollfd wake = {.fd = wsap_term_wake_fd(t), .events = POLLIN};
    assert(poll(&wake, 1, 5000) == 1 && (wake.revents & POLLIN));
    assert(pump_until_text(t, "Ready:truecolor", 5000, NULL, NULL));
    assert(wsap_term_resize(t, 100, 30, 8, 16));
    assert(t->cols == 100 && t->rows == 30);
    input = "for /L %i in (1,1,3000) do @echo row-%i\r";
    assert(wsap_term_send_text(t, input, strlen(input)));
    assert(pump_until_text(t, "row-3000", 10000, NULL, NULL));
    input = "exit 7\r";
    assert(wsap_term_send_text(t, input, strlen(input)));
    assert(pump_until_exit(t, 5000) && t->exit_status == 7);
    wsap_term_destroy(t);

    DWORD before, after;
    assert(GetProcessHandleCount(GetCurrentProcess(), &before));
    for (int i = 0; i < 8; ++i) {
        t = wsap_term_create(80, 24, NULL, NULL, "Shell");
        assert(t);
        wsap_term_destroy(t);
    }
    assert(GetProcessHandleCount(GetCurrentProcess(), &after));
    assert(after <= before + 1);
}
#else
static void test_spawn_and_capture(void)
{
    struct wsap_term *t = wsap_term_create(
        80, 24, NULL, "printf 'HELLO_VTCORE\\n'; sleep 0.05", "Test");
    assert(t != NULL);
    assert(wsap_term_fd(t) >= 0);
    assert(t->title && strcmp(t->title, "Test") == 0);
    assert(t->last_command != NULL);

    assert(pump_until_exit(t, 5000));
    assert(t->exit_status == 0);
    assert(wsap_term_fd(t) == -1);
    assert(snapshot_find_text(wsap_term_snapshot(t), "HELLO_VTCORE", NULL, NULL));

    wsap_term_destroy(t);
}

static void test_send_text_and_selection(void)
{
    struct wsap_term *t = wsap_term_create(80, 24, NULL, "exec cat", NULL);
    assert(t != NULL);

    const char *msg = "SELECT_ME_OK\n";
    assert(wsap_term_send_text(t, msg, strlen(msg)));

    int row = -1;
    int col = -1;
    assert(pump_until_text(t, "SELECT_ME_OK", 3000, &row, &col));

    wsap_term_set_selection(t, col, row, col + (int)strlen("SELECT_ME_OK") - 1, row);
    assert(t->has_selection);
    char *copied = wsap_term_copy_selection(t);
    assert(copied != NULL);
    assert(strcmp(copied, "SELECT_ME_OK") == 0);
    free(copied);

    /* Reversed endpoints produce the same selection text. */
    wsap_term_set_selection(t, col + (int)strlen("SELECT_ME_OK") - 1, row, col, row);
    copied = wsap_term_copy_selection(t);
    assert(copied != NULL);
    assert(strcmp(copied, "SELECT_ME_OK") == 0);
    free(copied);

    wsap_term_clear_selection(t);
    assert(!t->has_selection);
    assert(wsap_term_copy_selection(t) == NULL);

    /* Single-cell selection selects exactly that character. */
    wsap_term_set_selection(t, col, row, col, row);
    copied = wsap_term_copy_selection(t);
    assert(copied != NULL);
    assert(strcmp(copied, "S") == 0);
    free(copied);

    wsap_term_destroy(t);
}

static void test_send_keystroke_and_key(void)
{
    /* A shell child that is still starting can swallow the interrupt. The shell
     * runs the trap after that child ends, so each child is short. */
    struct wsap_term *t = wsap_term_create(
        80, 24, NULL,
        "trap 'printf GOT_INT\\n; exit 42' INT; printf READY\\n; "
        "i=0; while [ $i -lt 200 ]; do sleep 0.05; i=$((i+1)); done",
        NULL);
    assert(t != NULL);
    assert(pump_until_text(t, "READY", 3000, NULL, NULL));

    assert(!wsap_term_send_keystroke_spec(t, NULL));
    assert(!wsap_term_send_keystroke_spec(t, ""));
    assert(!wsap_term_send_keystroke_spec(t, "   "));
    assert(!wsap_term_send_keystroke_spec(t, "ctrl-"));
    assert(!wsap_term_send_keystroke_spec(t, "ctrl-c unknownkey"));

    assert(wsap_term_send_keystroke_spec(t, "ctrl-c"));
    assert(pump_until_exit(t, 3000));
    assert(t->exit_status == 42);
    assert(snapshot_find_text(wsap_term_snapshot(t), "GOT_INT", NULL, NULL));
    wsap_term_destroy(t);

    /* Verify wsap_term_send_key, paste, and run_command against a shell reader. */
    struct wsap_term *sh = wsap_term_create(
        80, 24, NULL,
        "while IFS= read -r line; do printf 'CMD:%s\\n' \"$line\"; done",
        NULL);
    assert(sh != NULL);
    assert(wsap_term_run_command(sh, "FROM_RUN"));
    assert(sh->last_command && strcmp(sh->last_command, "FROM_RUN") == 0);
    assert(pump_until_text(sh, "CMD:FROM_RUN", 3000, NULL, NULL));

    assert(wsap_term_send_paste(sh, "PASTED_VAL", strlen("PASTED_VAL")));
    struct wsap_vtcore_key_event enter = {
        .action = WSAP_VTCORE_KEY_PRESS,
        .key = WSAP_VTCORE_KEY_RETURN,
    };
    assert(wsap_term_send_key(sh, &enter));
    assert(pump_until_text(sh, "CMD:PASTED_VAL", 3000, NULL, NULL));

    /* Verify Ctrl-D closes stdin cleanly and keystroke specs cover chords/arrows. */
    assert(wsap_term_send_keystroke_spec(sh, "ctrl-d"));
    assert(pump_until_exit(sh, 3000));
    wsap_term_destroy(sh);

    /* Verify keystroke parsing of navigation, escape, alt, and hyphen keys. */
    struct wsap_term *echo = wsap_term_create(
        80, 24, NULL,
        "stty raw -echo; printf 'READY\\r\\n'; od -An -tx1 -N 11 | tr -s '[:space:]' ' '", NULL);
    assert(echo != NULL);
    assert(pump_until_text(echo, "READY", 3000, NULL, NULL));
    assert(wsap_term_send_keystroke_spec(echo, "alt-b"));      /* 1b 62 (2) */
    assert(wsap_term_send_keystroke_spec(echo, "up"));         /* 1b 5b 41 (3) */
    assert(wsap_term_send_keystroke_spec(echo, "escape"));     /* 1b (1) */
    assert(wsap_term_send_keystroke_spec(echo, "enter"));      /* 0d (1) */
    assert(wsap_term_send_keystroke_spec(echo, "ctrl--"));     /* 1f (1) */
    assert(wsap_term_send_keystroke_spec(echo, "shift-tab"));  /* 1b 5b 5a (3) */
    assert(pump_until_exit(echo, 3000));
    assert(snapshot_find_text(wsap_term_snapshot(echo), "1b 62 1b 5b 41 1b 0d 1f 1b 5b 5a", NULL, NULL));
    wsap_term_destroy(echo);

    /* Verify bracketed paste wrapping honors mode 2004 from wsap_vtcore. */
    struct wsap_term *bp = wsap_term_create(
        80, 24, NULL,
        "stty raw -echo; printf 'READY\\r\\n'; od -An -tx1 -N 14 | tr -s '[:space:]' ' '", NULL);
    assert(bp != NULL);
    assert(pump_until_text(bp, "READY", 3000, NULL, NULL));
    static const char enable_bp[] = "\033[?2004h";
    assert(wsap_vtcore_feed(bp->core, enable_bp, sizeof(enable_bp) - 1, 0));
    assert(wsap_term_send_paste(bp, "HI", 2));
    assert(pump_until_exit(bp, 3000));
    assert(snapshot_find_text(wsap_term_snapshot(bp), "1b 5b 32 30 30 7e 48 49 1b 5b 32 30 31 7e", NULL, NULL));
    wsap_term_destroy(bp);
}

static void test_scroll_clear_resize_vi_theme(void)
{
    struct wsap_term *t = wsap_term_create(
        80, 10, NULL,
        "i=1; while [ $i -le 60 ]; do printf 'LINE_%02d\\n' $i; i=$((i+1)); done",
        NULL);
    assert(t != NULL);
    assert(pump_until_exit(t, 5000));

    assert(wsap_term_scroll_offset(t) == 0);
    assert(snapshot_find_text(wsap_term_snapshot(t), "LINE_60", NULL, NULL));

    wsap_term_scroll_lines(t, 5);
    assert(wsap_term_scroll_offset(t) == 5);
    assert(t->scroll_offset == 5);

    wsap_term_scroll_page(t, 1);
    assert(wsap_term_scroll_offset(t) > 5);

    wsap_term_scroll_to_top(t);
    assert(snapshot_find_text(wsap_term_snapshot(t), "LINE_01", NULL, NULL));

    wsap_term_scroll_to_bottom(t);
    assert(wsap_term_scroll_offset(t) == 0);
    assert(snapshot_find_text(wsap_term_snapshot(t), "LINE_60", NULL, NULL));

    /* Vi mode clamping and scroll-past-top behavior. */
    assert(!wsap_term_is_vi_mode(t));
    wsap_term_toggle_vi_mode(t);
    assert(wsap_term_is_vi_mode(t));
    wsap_term_vi_move(t, -1000, -1000);
    assert(t->vi_col == 0 && t->vi_row == 0);
    assert(wsap_term_scroll_offset(t) > 0);
    wsap_term_vi_move(t, 1000, 1000);
    assert(t->vi_col == 79 && t->vi_row == 9);
    wsap_term_toggle_vi_mode(t);
    assert(!wsap_term_is_vi_mode(t));

    /* Resize validation and propagation. */
    assert(!wsap_term_resize(t, 0, 10, 8, 16));
    assert(!wsap_term_resize(t, 40, -1, 8, 16));
    assert(wsap_term_resize(t, 40, 12, 8, 16));
    const struct wsap_vtcore_view *view = wsap_vtcore_snapshot_view(wsap_term_snapshot(t));
    assert(view != NULL && view->size.x == 40 && view->size.y == 12);
    assert(t->cols == 40 && t->rows == 12);

    /* Theme synchronization propagates into snapshot palette. */
    struct wsap_vtcore_theme theme;
    wsap_vtcore_theme_default(&theme);
    theme.bg = 0xFF112233u;
    wsap_term_set_theme(t, &theme);
    view = wsap_vtcore_snapshot_view(wsap_term_snapshot(t));
    assert(view != NULL && view->palette != NULL);
    assert(view->palette[WSAP_VTCORE_PALETTE_BG] == 0xFF112233u);

    /* Clear resets screen, scrollback, and offset. */
    wsap_term_clear(t);
    assert(wsap_term_scroll_offset(t) == 0);
    assert(!snapshot_find_text(wsap_term_snapshot(t), "LINE_60", NULL, NULL));

    wsap_term_destroy(t);
}

/* Reads until the end of the output, a full buffer, or three seconds pass. */
static void read_pty_text(struct wsap_pty *pty, char *out, size_t cap)
{
    size_t used = 0;
    int64_t deadline = now_ms() + 3000;
    while (now_ms() < deadline && used < cap - 1) {
        ssize_t n = wsap_pty_read(pty, out + used, cap - 1 - used);
        if (n > 0)
            used += (size_t)n;
        else if (n < 0)
            break;
        else
            sleep_ms(5);
    }
    out[used] = '\0';
}

/* Reads only after the child has had time to exit: macOS discards the unread
 * output of an exited child unless its session has opened /dev/tty. */
static void test_output_survives_child_exit(void)
{
    struct wsap_pty pty;
    struct wsap_pty_spec spec = { .shell_or_cmd = "echo last words" };
    assert(wsap_pty_spawn(&pty, &spec) == 0);
    sleep_ms(200);

    char out[64];
    read_pty_text(&pty, out, sizeof(out));
    wsap_pty_destroy(&pty);
    assert(strstr(out, "last words") != NULL);
}

static void test_pty_env_cwd_and_destroy(void)
{
    const char *extra_env[] = {
        "WSAP_TEST_TOKEN=ALPHA_99",
        "IGNORED_NO_EQUALS",
        "=IGNORED_EMPTY_KEY",
        NULL,
    };
    struct wsap_pty pty;
    struct wsap_pty_spec spec = {
        .cols = 0,
        .rows = 0,
        .cell_w = 8,
        .cell_h = 16,
        .shell_or_cmd = "printf '%s|%s|%s\\n' \"$PWD\" \"$TERM\" \"$WSAP_TEST_TOKEN\"",
        .cwd = "/",
        .term_env = "xterm-256color",
        .extra_env = extra_env,
    };
    assert(wsap_pty_spawn(&pty, &spec) == 0);

    char out[256];
    read_pty_text(&pty, out, sizeof(out));
    assert(strstr(out, "/|xterm-256color|ALPHA_99") != NULL);
    wsap_pty_destroy(&pty);
    assert(pty.master_fd == -1 && pty.exited);

    /* Destroy must terminate a long-running child promptly without hanging. */
    struct wsap_pty sleeper;
    struct wsap_pty_spec sleep_spec = {
        .cols = 80,
        .rows = 24,
        .shell_or_cmd = "exec sleep 60",
    };
    assert(wsap_pty_spawn(&sleeper, &sleep_spec) == 0);
    assert(!wsap_pty_poll_exit(&sleeper));
    int64_t start = now_ms();
    wsap_pty_destroy(&sleeper);
    assert(now_ms() - start < 2000);
    assert(sleeper.master_fd == -1 && sleeper.exited);

    /* NULL safety checks. */
    wsap_pty_destroy(NULL);
    wsap_term_destroy(NULL);
    assert(wsap_term_fd(NULL) == -1);
    assert(!wsap_term_pump(NULL));
    assert(wsap_term_copy_selection(NULL) == NULL);
    assert(wsap_term_snapshot(NULL) == NULL);
    assert(wsap_term_poll_delay_ms(NULL) == UINT32_MAX);
}

static void test_pty_guards_and_error_paths(void)
{
    /* Zero-initialized struct wsap_pty (master_fd=0, pid=0) must not touch fd 0. */
    struct wsap_pty zero = { 0 };
    char buf[16];
    assert(wsap_pty_read(&zero, buf, sizeof(buf)) == -1);
    assert(wsap_pty_write(&zero, "x", 1) == -1);
    assert(wsap_pty_resize(&zero, 80, 24, 8, 16) == -1);
    assert(wsap_pty_cwd(&zero) == NULL);
    int stdin_flags_before = fcntl(STDIN_FILENO, F_GETFD);
    wsap_pty_destroy(&zero);
    if (stdin_flags_before >= 0) {
        assert(fcntl(STDIN_FILENO, F_GETFD) == stdin_flags_before);
    }
    assert(zero.exited);

    /* Direct launch must reject directories, relative paths, and non-dir cwd. */
    char root[PATH_MAX], file_cwd[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "pty-errors");
    test_path_join(file_cwd, sizeof(file_cwd), root, "not-a-dir");
    test_write_string(file_cwd, "x");
    struct wsap_pty pty;
    const char *dir_argv[] = { root, NULL };
    assert(wsap_pty_spawn(&pty, &(struct wsap_pty_spec){ .argv = dir_argv }) == -1);
    const char *rel_argv[] = { "sh", NULL };
    assert(wsap_pty_spawn(&pty, &(struct wsap_pty_spec){ .argv = rel_argv }) == -1);
    const char *miss_argv[] = { "/nonexistent/wsap_no_such_bin", NULL };
    assert(wsap_pty_spawn(&pty, &(struct wsap_pty_spec){ .argv = miss_argv }) == -1);
    const char *sh_argv[] = { "/bin/sh", "-c", "exit 0", NULL };
    assert(wsap_pty_spawn(&pty, &(struct wsap_pty_spec){ .argv = sh_argv, .cwd = file_cwd }) == -1);
    assert(wsap_pty_spawn(NULL, NULL) == -1);
    test_temp_dir_remove(root);

    /* Zero-length read/write and invalid write args on a live PTY. */
    struct wsap_pty_spec spec = { .shell_or_cmd = "exec cat" };
    assert(wsap_pty_spawn(&pty, &spec) == 0);
    assert(wsap_pty_read(&pty, buf, 0) == 0);
    assert(wsap_pty_write(&pty, NULL, 0) == 0);
    assert(wsap_pty_write(&pty, NULL, 4) == -1);
    assert(wsap_pty_resize(&pty, 0, 24, 0, 0) == -1);
    assert(wsap_pty_resize(&pty, 100, 30, 8, 16) == 0);
    wsap_pty_destroy(&pty);
    assert(wsap_pty_resize(&pty, 80, 24, 8, 16) == -1);
    assert(wsap_pty_write(&pty, "x", 1) == -1);

    /* Exercise resolve_shell_path() PATH lookup in an isolated child process. */
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        setenv("SHELL", "sh", 1);
        struct wsap_pty shell_pty;
        int rc = wsap_pty_spawn(&shell_pty, &(struct wsap_pty_spec){ 0 });
        if (rc != 0) _exit(10);
        const char *cmd = "printf 'RESOLVED_SHELL_OK\\n'; exit 5\n";
        (void)wsap_pty_write(&shell_pty, cmd, strlen(cmd));
        char out[256];
        read_pty_text(&shell_pty, out, sizeof(out));
        bool ok = strstr(out, "RESOLVED_SHELL_OK") != NULL;
        wsap_pty_destroy(&shell_pty);
        _exit(ok ? 0 : 11);
    }
    int status = 0;
    assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

static void test_large_write_and_keystroke_edges(void)
{
    /* Send > 64 KiB (128 KiB) to exercise write buffering, budget chunking, and shrink. */
    struct wsap_term *t = wsap_term_create(
        80, 24, NULL,
        "stty raw -echo; printf 'READY\\r\\n'; n=$(head -c 131072 | wc -c | tr -d ' '); printf 'GOT_BYTES:%s\\r\\n' \"$n\"",
        "LargeWrite");
    assert(t != NULL);
    assert(wsap_term_poll_delay_ms(t) == 250u);
    assert(pump_until_text(t, "READY", 3000, NULL, NULL));
    size_t total = 131072u;
    char *payload = malloc(total);
    assert(payload != NULL);
    memset(payload, 'A', total);
    assert(wsap_term_send_text(t, payload, total));
    free(payload);
    assert(pump_until_text(t, "GOT_BYTES:131072", 10000, NULL, NULL));
    assert(pump_until_exit(t, 5000));
    assert(wsap_term_poll_delay_ms(t) == UINT32_MAX);
    assert(!wsap_term_send_text(t, "x", 1));
    assert(!wsap_term_send_paste(t, "x", 1));
    assert(!wsap_term_run_command(t, "echo no"));
    wsap_term_destroy(t);

    /* Keystroke specs: F-keys, space, uppercase, UTF-8, multi-chord, and rejects. */
    struct wsap_term *k = wsap_term_create(
        80, 24, NULL, "stty raw -echo; printf 'READY\\r\\n'; exec cat", "Keys");
    assert(k != NULL);
    assert(pump_until_text(k, "READY", 3000, NULL, NULL));
    assert(wsap_term_send_keystroke_spec(k, "f1 f12 space A \xc3\xa9 ctrl-x ctrl-c"));
    assert(wsap_vtcore_feed(k->core, "\033[>1u", 5, 0));
    assert(wsap_term_send_keystroke_spec(k, "f35"));
    assert(!wsap_term_send_keystroke_spec(k, "f36"));
    assert(!wsap_term_send_keystroke_spec(k, "\xff"));
    assert(!wsap_term_send_keystroke_spec(k, "alt-"));
    assert(wsap_term_send_text(k, "", 0));
    assert(wsap_term_send_paste(k, "", 0));
    assert(!wsap_term_send_text(k, NULL, 1));
    assert(!wsap_term_send_paste(k, NULL, 1));
    wsap_term_destroy(k);
}

#endif

static struct wsap_term *make_offline_term(int cols, int rows, int scrollback)
{
    struct wsap_term *t = calloc(1, sizeof(*t));
    assert(t != NULL);
    t->pty.master_fd = -1;
    t->pty.pid = -1;
    t->cols = cols;
    t->rows = rows;
    struct wsap_vtcore_options opt = {0};
    opt.size.x = cols;
    opt.size.y = rows;
    opt.scrollback = scrollback;
    opt.name = "wsap_editor_test";
    t->core = wsap_vtcore_new(&opt);
    assert(t->core != NULL);
    t->snapshot = wsap_vtcore_snapshot_new();
    assert(t->snapshot != NULL);
    assert(wsap_vtcore_snapshot_update(t->snapshot, t->core));
    return t;
}

static void feed_str(struct wsap_term *t, const char *s)
{
    assert(wsap_vtcore_feed(t->core, s, strlen(s), WSAP_VTCORE_FEED_ONLCR));
    t->snapshot_dirty = true;
}

static double now_sec(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void test_search_scrollback_features(void)
{
    /* 1. Soft-wrapped multi-row matches, history + live boundary, and scroll offset preservation. */
    struct wsap_term *t = make_offline_term(10, 5, 10000);
    /* Feed 6 short lines, then a 25-char line wrapping across 3 rows (row 6,7,8),
     * then 3 lines so that wrapped line lives in history, plus an open wrapped line
     * spanning the history->live boundary! */
    feed_str(t, "alpha0\nalpha1\nalpha2\nalpha3\nalpha4\nalpha5\n");
    feed_str(t, "0123456789abcdefghijKLMNO\n");
    /* Push into history with 1 line, then write a 22-char wrapped line straddling
     * history and live screen (at 5 live rows, writing 4 more lines pushes top row of
     * the wrapped line into history while its continuation stays on live row 0). */
    feed_str(t, "01234567BRIDGE_END\n");
    feed_str(t, "liveA\nliveB\nliveC\nliveD");

    /* Scroll into history and verify search NEVER mutates scroll offset. */
    wsap_term_scroll_lines(t, 4);
    int saved_off = wsap_term_scroll_offset(t);
    assert(saved_off == 4);

    struct wsap_term_match m[64];
    bool trunc = false;
    size_t n = wsap_term_search_scrollback(t, "89abc", true, m, 64, &trunc);
    assert(n == 1 && !trunc);
    assert(wsap_term_scroll_offset(t) == saved_off);
    assert(m[0].start_col == 8);
    assert(m[0].end_col == 3);
    assert(m[0].end_hist_row == m[0].hist_row - 1);

    /* Match spanning across history -> live screen boundary ("67BRIDGE"). */
    n = wsap_term_search_scrollback(t, "67BRIDGE", true, m, 64, &trunc);
    assert(n == 1 && !trunc);
    assert(wsap_term_scroll_offset(t) == saved_off);
    /* In 10 cols: "01234567BR" on top row (in history, hist_row == 5),
     * "IDGE_END" on live row 0 (hist_row == 4). */
    assert(m[0].hist_row == 5);
    assert(m[0].start_col == 6);
    assert(m[0].end_hist_row == 4);
    assert(m[0].end_col == 4);

    /* Case-sensitive vs case-insensitive. */
    n = wsap_term_search_scrollback(t, "klmno", true, m, 64, &trunc);
    assert(n == 0);
    n = wsap_term_search_scrollback(t, "klmno", false, m, 64, &trunc);
    assert(n == 1 && m[0].start_col == 0 && m[0].end_col == 5 &&
           m[0].hist_row == m[0].end_hist_row);

    /* Live bottom row match (hist_row == 0). */
    n = wsap_term_search_scrollback(t, "liveD", true, m, 64, &trunc);
    assert(n == 1 && m[0].hist_row == 0 && m[0].end_hist_row == 0 &&
           m[0].start_col == 0 && m[0].end_col == 5);

    wsap_term_destroy(t);

    /* 2. UTF-8 & CJK wide chars, including wrap pad at col (cols - 1). */
    t = make_offline_term(6, 4, 10000);
    /* Row 0 (6 cols): "a中b" -> a=col 0, 中=cols 1..3, b=col 3 */
    feed_str(t, "a\xe4\xb8\xad" "b\n");
    /* Row 1..2 (6 cols): "abcde中f" -> a..e cols 0..5, col 5 = WRAP_PAD,
     * 中 wraps to next row cols 0..2, f = col 2..3! */
    feed_str(t, "abcde\xe4\xb8\xad" "f\n");
    /* Combining accent: "e\xCC\x81x" -> e+acute is 1 cell col 0..1, x is col 1..2. */
    feed_str(t, "e\xcc\x81" "x\n");
    /* Push rows above into history so both history and live paths get exercised. */
    feed_str(t, "pad1\npad2\npad3\npad4\n");
    /* Also put a wide-wrap line on the live screen. */
    feed_str(t, "vwxyz\xe6\x97\xa5" "z");

    n = wsap_term_search_scrollback(t, "\xe4\xb8\xad", true, m, 64, &trunc);
    assert(n == 2 && !trunc);
    /* First hit: "a中b" -> col 1..3 on one row. */
    assert(m[0].hist_row == m[0].end_hist_row);
    assert(m[0].start_col == 1 && m[0].end_col == 3);
    /* Second hit: "abcde中f" -> 中 wrapped to col 0..2 on its row! */
    assert(m[1].hist_row == m[1].end_hist_row);
    assert(m[1].start_col == 0 && m[1].end_col == 2);

    /* Cross-wrap-pad match "e中f": 'e' at col 4 of row, WRAP_PAD skipped,
     * '中' at col 0..2 of next row, 'f' at col 2..3 of next row. */
    n = wsap_term_search_scrollback(t, "e\xe4\xb8\xad" "f", true, m, 64, &trunc);
    assert(n == 1 && !trunc);
    assert(m[0].start_col == 4);
    assert(m[0].end_hist_row == m[0].hist_row - 1);
    assert(m[0].end_col == 3);

    /* Combining mark width: 'x' after "e\xCC\x81" is at col 1..2. */
    n = wsap_term_search_scrollback(t, "e\xcc\x81" "x", true, m, 64, &trunc);
    assert(n == 1 && m[0].start_col == 0 && m[0].end_col == 2);

    /* Live screen wide-wrap match "z日z": 'z' at col 4, '日' at next row 0..2, 'z' at 2..3. */
    n = wsap_term_search_scrollback(t, "z\xe6\x97\xa5" "z", true, m, 64, &trunc);
    assert(n == 1 && m[0].start_col == 4 && m[0].end_hist_row == m[0].hist_row - 1 &&
           m[0].end_col == 3);

    wsap_term_destroy(t);

    /* 2b. Tabs expand to spaces at 8-column stops in both history and live screen. */
    t = make_offline_term(40, 4, 100);
    feed_str(t, "ab\tHIST_TAB\n");
    feed_str(t, "p1\np2\np3\np4\n");
    feed_str(t, "x\tLIVE_TAB");
    n = wsap_term_search_scrollback(t, "HIST_TAB", true, m, 64, &trunc);
    assert(n == 1 && m[0].start_col == 8 && m[0].end_col == 16 &&
           m[0].hist_row == m[0].end_hist_row);
    n = wsap_term_search_scrollback(t, "LIVE_TAB", true, m, 64, &trunc);
    assert(n == 1 && m[0].start_col == 8 && m[0].end_col == 16 &&
           m[0].hist_row == 0 && m[0].end_hist_row == 0);
    wsap_term_destroy(t);

    /* 3. Query extension, overlapping prefix ("baaab": "aa" -> "aab"), backspace,
     *    truncation safety, incremental append, eviction, resize/rewrap, and clear. */
    t = make_offline_term(40, 6, 50);
    feed_str(t, "baaab\n");
    feed_str(t, "hello_world\nhello_there\nHELLO_AGAIN\n");
    for (int i = 0; i < 20; i++) {
        char buf[64];
        snprintf(buf, sizeof(buf), "item_%03d_marker\n", i);
        feed_str(t, buf);
    }

    /* Overlapping prefix narrowing test: "aa" matches at col 1, extending to "aab"
     * must still find col 2! */
    n = wsap_term_search_scrollback(t, "aa", false, m, 64, &trunc);
    assert(n == 1 && m[0].start_col == 1 && m[0].end_col == 3);
    n = wsap_term_search_scrollback(t, "aab", false, m, 64, &trunc);
    assert(n == 1 && m[0].start_col == 2 && m[0].end_col == 5);

    /* Extension -> 0 hits -> further extension -> backspace back to hits. */
    n = wsap_term_search_scrollback(t, "hello", false, m, 64, &trunc);
    assert(n == 3 && !trunc);
    n = wsap_term_search_scrollback(t, "hello_", false, m, 64, &trunc);
    assert(n == 3 && !trunc);
    n = wsap_term_search_scrollback(t, "hello_w", false, m, 64, &trunc);
    assert(n == 1 && !trunc);
    n = wsap_term_search_scrollback(t, "hello_wx", false, m, 64, &trunc);
    assert(n == 0 && !trunc);
    n = wsap_term_search_scrollback(t, "hello_wxy", false, m, 64, &trunc);
    assert(n == 0 && !trunc);
    /* Backspace back to "hello_" restores all 3 hits. */
    n = wsap_term_search_scrollback(t, "hello_", false, m, 64, &trunc);
    assert(n == 3 && !trunc);
    /* Repeat exact query hits exact-repeat fast path. */
    n = wsap_term_search_scrollback(t, "hello_", false, m, 64, &trunc);
    assert(n == 3 && !trunc);

    /* Truncated prior query MUST NOT cause missed matches on extension. */
    struct wsap_term_match small[2];
    n = wsap_term_search_scrollback(t, "item_", false, small, 2, &trunc);
    assert(n == 2 && trunc);
    n = wsap_term_search_scrollback(t, "item_019", false, m, 64, &trunc);
    assert(n == 1 && !trunc);

    /* Incremental append without eviction. */
    feed_str(t, "item_099_new\n");
    n = wsap_term_search_scrollback(t, "item_099_new", false, m, 64, &trunc);
    assert(n == 1 && !trunc);

    /* Eviction: scrollback limit is 50; feed 80 more lines so "baaab" and "hello_*" evict. */
    for (int i = 0; i < 80; i++) {
        char buf[64];
        snprintf(buf, sizeof(buf), "evict_row_%03d\n", i);
        feed_str(t, buf);
    }
    n = wsap_term_search_scrollback(t, "hello_world", false, m, 64, &trunc);
    assert(n == 0);
    n = wsap_term_search_scrollback(t, "evict_row_079", false, m, 64, &trunc);
    assert(n == 1 && !trunc);

    /* Resize / rewrap changes cols and invalidates/rebuilds cleanly. */
    assert(wsap_term_resize(t, 10, 6, 8, 16));
    n = wsap_term_search_scrollback(t, "evict_row_079", true, m, 64, &trunc);
    assert(n == 1 && !trunc);
    assert(m[0].start_col == 0 && m[0].end_col == 3 &&
           m[0].end_hist_row == m[0].hist_row - 1);

    /* Alternate screen switch hides scrollback, leaving alternate screen restores it. */
    feed_str(t, "\033[?1049hALT_ONLY_LINE");
    n = wsap_term_search_scrollback(t, "evict_row_079", true, m, 64, &trunc);
    assert(n == 0);
    n = wsap_term_search_scrollback(t, "ALT_ONLY_LINE", true, m, 64, &trunc);
    assert(n == 1);
    feed_str(t, "\033[?1049l");
    n = wsap_term_search_scrollback(t, "evict_row_079", true, m, 64, &trunc);
    assert(n == 1);

    /* Clear resets everything. */
    wsap_term_clear(t);
    assert(wsap_term_scroll_offset(t) == 0);
    n = wsap_term_search_scrollback(t, "evict_row_079", true, m, 64, &trunc);
    assert(n == 0);

    /* Vi word/line/page/visual/goto motions and extreme hist_row clamping. */
    assert(wsap_term_resize(t, 40, 6, 8, 16));
    feed_str(t, "one two_three !? four\n");
    feed_str(t, "line2\nline3\nline4\nline5\nline6\nline7\nline8");
    wsap_term_toggle_vi_mode(t);
    assert(wsap_term_is_vi_mode(t));
    wsap_term_vi_jump_top(t);
    assert(t->vi_row == 0 && t->vi_col == 0);
    wsap_term_vi_word_next(t, false);
    assert(t->vi_col == 4);
    wsap_term_vi_word_next(t, true);
    assert(t->vi_col == 12);
    wsap_term_vi_word_prev(t);
    assert(t->vi_col == 4);
    wsap_term_vi_line_end(t);
    assert(t->vi_col == 20);
    wsap_term_vi_set_visual(t, 1);
    wsap_term_vi_move(t, -3, 0);
    assert(t->has_selection);
    wsap_term_vi_set_visual(t, 2);
    assert(t->has_selection);
    wsap_term_vi_half_page(t, 1);
    wsap_term_vi_half_page(t, -1);
    wsap_term_vi_goto_hist(t, INT_MIN, -5);
    assert(t->vi_row >= 0 && t->vi_row < t->rows && t->vi_col == 0);
    wsap_term_vi_goto_hist(t, INT_MAX, 9999);
    assert(t->vi_row >= 0 && t->vi_row < t->rows && t->vi_col == t->cols - 1);
    wsap_term_vi_jump_bottom(t);
    assert(t->vi_row == t->rows - 1 && wsap_term_scroll_offset(t) == 0);
    wsap_term_vi_set_visual(t, 0);
    assert(!t->has_selection);
    wsap_term_toggle_vi_mode(t);
    wsap_term_scroll_to_hist_row(t, INT_MIN);
    wsap_term_scroll_to_hist_row(t, INT_MAX);
    wsap_term_select_all(t);
    assert(t->has_selection);
    assert(wsap_term_poll_delay_ms(t) == 20u);

    /* Mouse reporting check and offline NULL core guards. */
    assert(!wsap_term_mouse_reporting(t));
    feed_str(t, "\033[?1000h");
    assert(wsap_term_mouse_reporting(t));
    struct wsap_term_match mm = { 0 };
    assert(wsap_term_search_scrollback(t, "", false, &mm, 1, &trunc) == 0);

    wsap_term_destroy(t);

    /* Verify > 65,536 history rows resets to the trailing 10,000-row cap cleanly. */
    struct wsap_term *big = make_offline_term(40, 4, 70000);
    char big_chunk[8192];
    size_t bused = 0;
    for (int i = 0; i < 66000; i++) {
        int wr = snprintf(big_chunk + bused, sizeof(big_chunk) - bused, "r%05d\n", i);
        bused += (size_t)wr;
        if (bused + 32 >= sizeof(big_chunk)) {
            assert(wsap_vtcore_feed(big->core, big_chunk, bused, WSAP_VTCORE_FEED_ONLCR));
            bused = 0;
        }
    }
    if (bused)
        assert(wsap_vtcore_feed(big->core, big_chunk, bused, WSAP_VTCORE_FEED_ONLCR));
    assert(wsap_term_search_scrollback(big, "r65999", true, m, 64, &trunc) == 1 && trunc);
    assert(wsap_term_search_scrollback(big, "r00000", true, m, 64, &trunc) == 0 && trunc);
    wsap_term_destroy(big);

    /* Offline struct with core == NULL must not dereference NULL. */
    struct wsap_term bare = { .pty.master_fd = -1, .pty.pid = -1, .cols = 80, .rows = 24 };
    wsap_term_clear(&bare);
    wsap_term_scroll_lines(&bare, 1);
    wsap_term_scroll_to_top(&bare);
    wsap_term_scroll_to_bottom(&bare);
    assert(wsap_term_scroll_offset(&bare) == 0);
    wsap_term_set_selection(&bare, 0, 0, 1, 1);
    assert(wsap_term_copy_selection(&bare) == NULL);
    wsap_term_clear_selection(&bare);
    wsap_term_toggle_vi_mode(&bare);
    assert(!wsap_term_resize(&bare, 40, 12, 8, 16));
    assert(wsap_term_cwd(&bare) == NULL);
    struct wsap_vtcore_theme dummy_theme;
    wsap_vtcore_theme_default(&dummy_theme);
    wsap_term_set_theme(&bare, &dummy_theme);
}

static void test_search_scrollback_10k_and_benchmark(void)
{
    /* 12,000 lines with scrollback cap 15,000 tests 10,000-row search cap + truncation. */
    struct wsap_term *t = make_offline_term(100, 24, 15000);
    char chunk[16384];
    size_t used = 0;
    for (int i = 0; i < 12000; i++) {
        int n;
        if (i % 200 == 42) {
            n = snprintf(chunk + used, sizeof(chunk) - used,
                         "[2026-12-28 09:00:%02d] ERROR_TOKEN_42 line=%05d payload=some_diagnostic_data\n",
                         i % 60, i);
        } else {
            n = snprintf(chunk + used, sizeof(chunk) - used,
                         "[2026-12-28 09:00:%02d] INFO  worker=%d line=%05d status=ok processing_request\n",
                         i % 60, i % 16, i);
        }
        assert(n > 0);
        used += (size_t)n;
        if (used + 160 >= sizeof(chunk)) {
            assert(wsap_vtcore_feed(t->core, chunk, used, WSAP_VTCORE_FEED_ONLCR));
            used = 0;
        }
    }
    if (used > 0)
        assert(wsap_vtcore_feed(t->core, chunk, used, WSAP_VTCORE_FEED_ONLCR));
    t->snapshot_dirty = true;

    /* Scroll halfway up and verify search preserves scroll_offset exactly. */
    wsap_term_scroll_lines(t, 500);
    int orig_off = wsap_term_scroll_offset(t);
    assert(orig_off == 500);

    struct wsap_term_match *matches = malloc(4096 * sizeof(*matches));
    assert(matches != NULL);
    bool truncated = false;

    double t0 = now_sec();
    size_t c_cold = wsap_term_search_scrollback(t, "err", false, matches, 4096, &truncated);
    double cold_ms = (now_sec() - t0) * 1000.0;
    assert(wsap_term_scroll_offset(t) == orig_off);
    assert(truncated); /* > 10,000 history rows triggers row truncation flag */
    assert(c_cold > 0);
    /* Verify descending hist_row ordering and cap <= 10000 + 24 - 1. */
    for (size_t i = 0; i < c_cold; i++) {
        assert(matches[i].hist_row <= 10000 + 24 - 1);
        assert(matches[i].end_hist_row <= matches[i].hist_row);
        if (i > 0)
            assert(matches[i].hist_row <= matches[i - 1].hist_row);
    }

    /* Warm full scan (new unrelated query on cached 10k lines, zero vtcore calls). */
    double t1 = now_sec();
    size_t c_warm = wsap_term_search_scrollback(t, "diagnostic", false, matches, 4096, &truncated);
    double warm_ms = (now_sec() - t1) * 1000.0;
    assert(c_warm == c_cold);

    /* Incremental keystroke narrowing: "err" -> "erro" -> "error" -> "error_token_42". */
    (void)wsap_term_search_scrollback(t, "err", false, matches, 4096, &truncated);
    const char *steps[] = { "erro", "error", "error_", "error_token", "error_token_42" };
    double t2 = now_sec();
    size_t last_c = 0;
    for (size_t s = 0; s < sizeof(steps) / sizeof(steps[0]); s++) {
        last_c = wsap_term_search_scrollback(t, steps[s], false, matches, 4096, &truncated);
    }
    double narrow_ms = (now_sec() - t2) * 1000.0;
    assert(last_c == c_cold);
    assert(wsap_term_scroll_offset(t) == orig_off);

    /* Incremental append of 10 new lines + search. */
    for (int i = 0; i < 10; i++)
        feed_str(t, "NEW_INCREMENTAL_MATCH_ROW\n");
    int off_after_append = wsap_term_scroll_offset(t);
    double t3 = now_sec();
    size_t c_inc = wsap_term_search_scrollback(t, "NEW_INCREMENTAL_MATCH_ROW", true,
                                               matches, 4096, &truncated);
    double inc_ms = (now_sec() - t3) * 1000.0;
    assert(c_inc == 10);
    assert(wsap_term_scroll_offset(t) == off_after_append);

    printf("scrollback_search_10k bench: cold=%.3f ms, warm=%.3f ms, 5x_narrow=%.3f ms (%.3f ms/key), inc_10_lines=%.3f ms (matches=%zu)\n",
           cold_ms, warm_ms, narrow_ms, narrow_ms / 5.0, inc_ms, c_cold);

    free(matches);
    wsap_term_destroy(t);
}

#ifndef _WIN32
static int count_open_fds(void)
{
#if defined(__linux__)
    DIR *d = opendir("/proc/self/fd");
    if (!d)
        return -1;
    int n = 0;
    while (readdir(d) != NULL)
        n++;
    closedir(d);
    return n;
#else
    return -1;
#endif
}

static int cmp_double(const void *a, const void *b)
{
    double da = *(const double *)a;
    double db = *(const double *)b;
    return (da > db) - (da < db);
}

static void on_test_wake_cb(void *ud)
{
    _Atomic int *count = ud;
    atomic_fetch_add_explicit(count, 1, memory_order_relaxed);
}

static bool wait_wake_until_text(struct wsap_term *t, const char *needle, int timeout_ms)
{
    int64_t deadline = now_ms() + timeout_ms;
    while (now_ms() < deadline) {
        (void)wsap_term_poll_events(t);
        if (snapshot_find_text(wsap_term_snapshot(t), needle, NULL, NULL))
            return true;
        int wfd = wsap_term_wake_fd(t);
        if (wfd < 0) {
            sleep_ms(2);
            continue;
        }
        int rem = (int)(deadline - now_ms());
        if (rem <= 0)
            break;
        struct pollfd pfd = { .fd = wfd, .events = POLLIN };
        (void)poll(&pfd, 1, rem > 20 ? 20 : rem);
    }
    return false;
}

static void test_wake_fd_and_echo_latency(void)
{
    struct wsap_term *t = wsap_term_create(
        80, 24, NULL, "stty raw -echo; printf 'READY\\r\\n'; exec cat", "Echo");
    assert(t != NULL);
    assert(wsap_term_wake_fd(t) >= 0);

    _Atomic int wake_hits = 0;
    wsap_term_set_wake_cb(t, on_test_wake_cb, &wake_hits);
    /* The reader publishes the text and signals the fd before calling the
     * host. Check both notifications before poll_events drains the fd. */
    int64_t deadline = now_ms() + 3000;
    struct pollfd ready = { .fd = wsap_term_wake_fd(t), .events = POLLIN };
    assert(poll(&ready, 1, 3000) == 1 && (ready.revents & POLLIN));
    while (atomic_load_explicit(&wake_hits, memory_order_relaxed) == 0 && now_ms() < deadline)
        sleep_ms(1);
    assert(atomic_load_explicit(&wake_hits, memory_order_relaxed) > 0);
    assert(wait_wake_until_text(t, "READY", 3000));

    double samples_ms[20];
    for (int i = 0; i < 20; i++) {
        char marker[32];
        char payload[40];
        snprintf(marker, sizeof(marker), "RT_%02d!", i);
        snprintf(payload, sizeof(payload), "%s\r\n", marker);
        double t0 = now_sec();
        assert(wsap_term_send_text(t, payload, strlen(payload)));
        assert(wait_wake_until_text(t, marker, 2000));
        samples_ms[i] = (now_sec() - t0) * 1000.0;
    }
    qsort(samples_ms, 20, sizeof(samples_ms[0]), cmp_double);
    double med_ms = (samples_ms[9] + samples_ms[10]) * 0.5;
    printf("echo_rtt bench: median=%.3f ms p95=%.3f ms max=%.3f ms\n",
           med_ms, samples_ms[18], samples_ms[19]);
    assert(med_ms < 10.0);

    wsap_term_set_wake_cb(t, NULL, NULL);
    wsap_term_destroy(t);
}

static void test_cooked_pty_throughput_and_exit_drain(void)
{
    /* Generate ~16 MiB of cooked ManyLine output followed by a unique end marker. */
    const size_t line_count = 290000u;
    const size_t est_bytes = line_count * 57u;
    struct wsap_term *t = wsap_term_create(
        120, 36, NULL,
        "yes 0123456789abcdefghijklmnopqrstuvwxyz0123456789abcdef | head -n 290000; printf 'END_MARKER_OK\\n'",
        "Flood");
    assert(t != NULL);

    double t0 = now_sec();
    int64_t deadline = now_ms() + 20000;
    while (!t->exited && now_ms() < deadline) {
        (void)wsap_term_poll_events(t);
        if (t->exited)
            break;
        int wfd = wsap_term_wake_fd(t);
        if (wfd >= 0) {
            struct pollfd pfd = { .fd = wfd, .events = POLLIN };
            (void)poll(&pfd, 1, 20);
        } else {
            sleep_ms(2);
        }
    }
    double elapsed = now_sec() - t0;
    assert(t->exited);
    assert(t->exit_status == 0);
    assert(snapshot_find_text(wsap_term_snapshot(t), "END_MARKER_OK", NULL, NULL));
    double mib_s = ((double)est_bytes / (1024.0 * 1024.0)) / (elapsed > 0.0 ? elapsed : 1e-6);
    printf("cooked_manyline_16mib bench: %.2f MiB/s (%.3f s)\n", mib_s, elapsed);

    wsap_term_destroy(t);
}

static void test_grandchild_holds_slave_open_exit(void)
{
    struct wsap_term *t = wsap_term_create(
        80, 24, NULL, "printf 'CHILD_DONE\\n'; (sleep 10) & exit 7", "Grandchild");
    assert(t != NULL);
    int64_t start = now_ms();
    assert(pump_until_exit(t, 3000));
    assert(now_ms() - start < 2000);
    assert(t->exit_status == 7);
    assert(snapshot_find_text(wsap_term_snapshot(t), "CHILD_DONE", NULL, NULL));
    start = now_ms();
    wsap_term_destroy(t);
    assert(now_ms() - start < 2000);
}

static void test_concurrent_resize_title_bell_reply(void)
{
    struct wsap_term *t = wsap_term_create(
        80, 24, NULL,
        "stty -echo; i=0; while [ $i -lt 400 ]; do "
        "printf '\\033]0;TITLE_%d\\007\\007\\033[6nLINE_%04d abcdefghijklmnopqrstuvwxyz\\n' $i $i; "
        "i=$((i+1)); done; printf 'STRESS_DONE\\n'",
        "Stress");
    assert(t != NULL);

    int toggle = 0;
    struct wsap_term_match matches[16];
    int64_t deadline = now_ms() + 10000;
    while (!t->exited && now_ms() < deadline) {
        (void)wsap_term_poll_events(t);
        (void)wsap_term_snapshot(t);
        if ((toggle & 7) == 0)
            (void)wsap_term_resize(t, (toggle & 8) ? 90 : 70, (toggle & 8) ? 28 : 20, 8, 16);
        bool trunc = false;
        (void)wsap_term_search_scrollback(t, "LINE_", false, matches, 16, &trunc);
        toggle++;
        int wfd = wsap_term_wake_fd(t);
        if (wfd >= 0 && !t->exited) {
            struct pollfd pfd = { .fd = wfd, .events = POLLIN };
            (void)poll(&pfd, 1, 2);
        }
    }
    assert(t->exited);
    assert(t->exit_status == 0);
    assert(t->bell_pending);
    assert(t->title && strncmp(t->title, "TITLE_", 6) == 0);
    assert(snapshot_find_text(wsap_term_snapshot(t), "STRESS_DONE", NULL, NULL));
    wsap_term_destroy(t);
}

static void test_flood_coalescing_preserves_dsr_and_exit(void)
{
    /* Burst >64 KiB to enter flood coalescing, then immediately issue DSR and
     * verify prompt reply + final marker drain before exit. */
    struct wsap_term *t = wsap_term_create(
        120, 36, NULL,
        "stty raw -echo; "
        "yes 0123456789abcdefghijklmnopqrstuvwxyz0123456789abcdef | head -n 4000; "
        "printf '\\033[5nFLOOD_TAIL_OK\\r\\n'; "
        "reply=$(dd bs=1 count=4 2>/dev/null); "
        "case \"$reply\" in *'0n') printf 'DSR_OK\\r\\n'; exit 0;; *) exit 9;; esac",
        "Coalesce");
    assert(t != NULL);

    _Atomic int wake_hits = 0;
    wsap_term_set_wake_cb(t, on_test_wake_cb, &wake_hits);

    int64_t deadline = now_ms() + 10000;
    while (!t->exited && now_ms() < deadline) {
        (void)wsap_term_poll_events(t);
        if (t->exited)
            break;
        int wfd = wsap_term_wake_fd(t);
        if (wfd >= 0) {
            struct pollfd pfd = { .fd = wfd, .events = POLLIN };
            (void)poll(&pfd, 1, 20);
        } else {
            sleep_ms(2);
        }
    }
    assert(t->exited);
    assert(t->exit_status == 0);
    assert(atomic_load_explicit(&wake_hits, memory_order_relaxed) > 0);
    const struct wsap_vtcore_snapshot *snap = wsap_term_snapshot(t);
    assert(snapshot_find_text(snap, "FLOOD_TAIL_OK", NULL, NULL));
    assert(snapshot_find_text(snap, "DSR_OK", NULL, NULL));
    wsap_term_set_wake_cb(t, NULL, NULL);
    wsap_term_destroy(t);
}

static void test_kernel_onlcr_and_sync_opost_transitions(void)
{
    /* Verify default kernel OPOST|ONLCR: LF->CRLF, VT/FF preserve column,
     * explicit opost -onlcr and raw -opost keep bare LF, and single-process
     * cooked <-> ~OPOST transitions are synchronous with no async termios race. */
    struct wsap_term *t = wsap_term_create(
        80, 24, NULL,
        "printf 'L1\\nL2\\nV\\vW\\fZ\\n'; "
        "stty opost -onlcr; printf 'P\\nQ\\r\\n'; "
        "stty raw -opost; printf 'X\\nY\\r\\n'; "
        "stty sane",
        "KernelOnlcr");
    assert(t != NULL);
    assert(pump_until_exit(t, 5000));
    assert(t->exit_status == 0);

    const struct wsap_vtcore_snapshot *snap = wsap_term_snapshot(t);
    int r_l1 = -1, c_l1 = -1, r_l2 = -1, c_l2 = -1;
    int r_v = -1, c_v = -1, r_w = -1, c_w = -1, r_z = -1, c_z = -1;
    int r_p = -1, c_p = -1, r_q = -1, c_q = -1;
    int r_x = -1, c_x = -1, r_y = -1, c_y = -1;
    assert(snapshot_find_text(snap, "L1", &r_l1, &c_l1));
    assert(snapshot_find_text(snap, "L2", &r_l2, &c_l2));
    assert(c_l1 == 0 && c_l2 == 0 && r_l2 == r_l1 + 1);

    assert(snapshot_find_text(snap, "V", &r_v, &c_v));
    assert(snapshot_find_text(snap, "W", &r_w, &c_w));
    assert(snapshot_find_text(snap, "Z", &r_z, &c_z));
    assert(c_v == 0 && r_w == r_v + 1 && c_w == c_v + 1 &&
           r_z == r_w + 1 && c_z == c_w + 1);

    assert(snapshot_find_text(snap, "P", &r_p, &c_p));
    assert(snapshot_find_text(snap, "Q", &r_q, &c_q));
    assert(c_p == 0 && r_q == r_p + 1 && c_q == c_p + 1);

    assert(snapshot_find_text(snap, "X", &r_x, &c_x));
    assert(snapshot_find_text(snap, "Y", &r_y, &c_y));
    assert(c_x == 0 && r_y == r_x + 1 && c_y == c_x + 1);
    wsap_term_destroy(t);

    /* Single-process synchronous cooked -> ~OPOST -> cooked transitions. */
    struct wsap_term *tr = wsap_term_create(
        80, 24, NULL,
        "python3 -c 'import os,termios;"
        "orig=termios.tcgetattr(1);"
        "raw=termios.tcgetattr(1); raw[1]&=~termios.OPOST;"
        "os.write(1,b\"C1\\nC2\\n\");"
        "termios.tcsetattr(1,termios.TCSANOW,raw);"
        "os.write(1,b\"R1\\nR2\\n\");"
        "termios.tcsetattr(1,termios.TCSANOW,orig);"
        "os.write(1,b\"A1\\nB1\\n\")'",
        "SyncOpost");
    assert(tr != NULL);
    assert(pump_until_exit(tr, 5000));
    assert(tr->exit_status == 0);

    const struct wsap_vtcore_snapshot *sr = wsap_term_snapshot(tr);
    int r_c1 = -1, c_c1 = -1, r_c2 = -1, c_c2 = -1;
    int r_r1 = -1, c_r1 = -1, r_r2 = -1, c_r2 = -1;
    int r_a1 = -1, c_a1 = -1, r_b1 = -1, c_b1 = -1;
    assert(snapshot_find_text(sr, "C1", &r_c1, &c_c1));
    assert(snapshot_find_text(sr, "C2", &r_c2, &c_c2));
    assert(snapshot_find_text(sr, "R1", &r_r1, &c_r1));
    assert(snapshot_find_text(sr, "R2", &r_r2, &c_r2));
    assert(snapshot_find_text(sr, "A1", &r_a1, &c_a1));
    assert(snapshot_find_text(sr, "B1", &r_b1, &c_b1));
    assert(c_c1 == 0 && c_c2 == 0 && r_c2 == r_c1 + 1);
    assert(c_r1 == 0 && r_r2 == r_r1 + 1 && c_r2 == 2);
    assert(c_a1 == 4 && c_b1 == 0 && r_b1 == r_a1 + 1);
    wsap_term_destroy(tr);
}

static void test_flood_flag_clears_after_burst(void)
{
    assert(!wsap_term_in_flood(NULL));
    struct wsap_term *t = wsap_term_create(
        120, 36, NULL,
        "stty raw -echo; "
        "yes 0123456789abcdefghijklmnopqrstuvwxyz0123456789abcdef | head -n 4000; "
        "sleep 0.08; printf '\\033[5nPOST_IDLE\\r\\n'; "
        "reply=$(dd bs=1 count=4 2>/dev/null); "
        "case \"$reply\" in *'0n') printf 'IDLE_DSR_OK\\r\\n'; exit 0;; *) exit 9;; esac",
        "FloodFlag");
    assert(t != NULL);

    int64_t deadline = now_ms() + 10000;
    while (!t->exited && now_ms() < deadline) {
        (void)wsap_term_poll_events(t);
        if (snapshot_find_text(wsap_term_snapshot(t), "POST_IDLE", NULL, NULL))
            break;
        int wfd = wsap_term_wake_fd(t);
        if (wfd >= 0) {
            struct pollfd pfd = { .fd = wfd, .events = POLLIN };
            (void)poll(&pfd, 1, 20);
        } else {
            sleep_ms(2);
        }
    }
    assert(!wsap_term_in_flood(t));
    assert(pump_until_exit(t, 5000));
    assert(t->exit_status == 0);
    assert(!wsap_term_in_flood(t));
    assert(snapshot_find_text(wsap_term_snapshot(t), "IDLE_DSR_OK", NULL, NULL));
    wsap_term_destroy(t);
}

static void test_rapid_create_destroy_no_fd_leak(void)
{
    /* Warm up once before measuring baseline fd count. */
    struct wsap_term *warm = wsap_term_create(80, 24, NULL, "exec sleep 1", NULL);
    assert(warm != NULL);
    wsap_term_destroy(warm);

    int fds_before = count_open_fds();
    for (int i = 0; i < 16; i++) {
        struct wsap_term *t = wsap_term_create(
            80, 24, NULL, (i & 1) ? "exec yes FLOOD_TEST_LINE" : "exec sleep 5", "Leak");
        assert(t != NULL);
        if (i & 1)
            (void)wsap_term_poll_events(t);
        wsap_term_destroy(t);
    }
    int fds_after = count_open_fds();
    if (fds_before >= 0 && fds_after >= 0) {
        assert(fds_after == fds_before);
    }
}

#endif

static void test_program(const char *self)
{
    char root[PATH_MAX], cwd[PATH_MAX], exe[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "terminal-program");
    test_path_join(cwd, sizeof(cwd), root, "working dir");
    assert(realpath(self, exe));
    const char *args[] = {exe, "hello & %TERM% $(x) \"quoted\" \\", "", NULL};
    const char *env[] = {"WSAP_TERM_ARG=verified", NULL};
    assert(!wsap_term_create_program(96, 24, cwd, "Test", args, env));
    test_mkdir_p(cwd);
    struct wsap_term *t = wsap_term_create_program(96, 24, cwd, "Test", args, env);
    assert(t && !t->last_command);
    assert(pump_until_text(t, "verified|hello & %TERM% $(x) \"quoted\" \\|0", 6000, NULL, NULL));
    wsap_term_destroy(t);
    test_temp_dir_remove(root);
}

static void test_shell_env(void)
{
    const char *env[] = {
        "WSAP_SHELL_ENV=first",
        "WSAP_SHELL_ENV=second",
        "WSAP_SHELL_EMPTY=",
        NULL,
    };
#ifdef _WIN32
    const char *cmd = "echo SHELL:%WSAP_SHELL_ENV%!";
    const char *expected = "SHELL:second!";
#else
    const char *cmd = "printf 'SHELL:%s:%s!\\n' \"$WSAP_SHELL_ENV\" \"$WSAP_SHELL_EMPTY\"";
    const char *expected = "SHELL:second:!";
#endif
    struct wsap_term *t = wsap_term_create_shell(96, 24, NULL, cmd, "ShellEnv", env);
    assert(t != NULL);
    assert(t->last_command && strcmp(t->last_command, cmd) == 0);
    assert(pump_until_text(t, expected, 6000, NULL, NULL));
    assert(pump_until_exit(t, 6000));
    wsap_term_destroy(t);

    /* NULL env behaves like wsap_term_create. */
    struct wsap_term *plain = wsap_term_create_shell(80, 24, NULL, "echo SHELL_PLAIN_OK", "Plain", NULL);
    assert(plain != NULL);
    assert(pump_until_text(plain, "SHELL_PLAIN_OK", 6000, NULL, NULL));
    wsap_term_destroy(plain);
}

int main(int argc, char **argv)
{
    if (argc == 3) {
        assert(getenv("WSAP_TERM_ARG"));
        printf("%s|%s|%zu\n", getenv("WSAP_TERM_ARG"), argv[1], strlen(argv[2]));
        fflush(stdout);
        sleep_ms(100);
        return 0;
    }
    test_program(argv[0]);
    test_shell_env();
#ifdef _WIN32
    test_conpty();
#else
    test_spawn_and_capture();
    test_send_text_and_selection();
    test_send_keystroke_and_key();
    test_scroll_clear_resize_vi_theme();
    test_pty_env_cwd_and_destroy();
    test_pty_guards_and_error_paths();
    test_large_write_and_keystroke_edges();
    test_output_survives_child_exit();
    test_wake_fd_and_echo_latency();
    test_cooked_pty_throughput_and_exit_drain();
    test_grandchild_holds_slave_open_exit();
    test_concurrent_resize_title_bell_reply();
    test_flood_coalescing_preserves_dsr_and_exit();
    test_kernel_onlcr_and_sync_opost_transitions();
    test_flood_flag_clears_after_burst();
    test_rapid_create_destroy_no_fd_leak();
#endif
    test_search_scrollback_features();
    test_search_scrollback_10k_and_benchmark();
    puts("terminal_test: PASS");
    return 0;
}
