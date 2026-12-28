#define _POSIX_C_SOURCE 200809L

#include "terminal/pty.h"
#include "terminal/terminal.h"

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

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
    struct wsap_term *t = wsap_term_create(
        80, 24, NULL,
        "trap 'printf GOT_INT\\n; exit 42' INT; printf READY\\n; sleep 10",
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
    size_t used = 0;
    int64_t deadline = now_ms() + 3000;
    while (now_ms() < deadline && used < sizeof(out) - 1) {
        ssize_t n = wsap_pty_read(&pty, out + used, sizeof(out) - 1 - used);
        if (n > 0) {
            used += (size_t)n;
        } else if (n < 0) {
            break;
        } else {
            sleep_ms(5);
        }
    }
    out[used] = '\0';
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
}

int main(void)
{
    test_spawn_and_capture();
    test_send_text_and_selection();
    test_send_keystroke_and_key();
    test_scroll_clear_resize_vi_theme();
    test_pty_env_cwd_and_destroy();
    puts("terminal_test: PASS");
    return 0;
}
