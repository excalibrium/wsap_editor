#define _GNU_SOURCE
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <assert.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "app/app.h"
#include "editor/document.h"

/* The tests of the app shell. They drive the command line, the close policy,
 * and the save flag without a window. A missing surface or loop is allowed,
 * so the shell logic runs with no display server. */

/* Builds a shell with a view and a surface host but no window. */
static void init_shell(struct app *a)
{
    memset(a, 0, sizeof(*a));
    a->debug_fd = -1;
    a->debug_watch = -1;
    const struct ui_surface_host host = {0};
    ui_surface_init(&a->ui, &host, a);
    assert(app_mount(a));
}

static void destroy_shell(struct app *a)
{
    app_unmount(a);
    ui_surface_destroy(&a->ui);
}

static void write_file(const char *path, const char *bytes, size_t length)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    assert(fd >= 0);
    assert(write(fd, bytes, length) == (ssize_t)length);
    assert(close(fd) == 0);
}

static void expect_file(const char *path, const char *expected)
{
    char bytes[64] = {0};
    size_t length = strlen(expected);
    assert(length < sizeof(bytes));
    int fd = open(path, O_RDONLY);
    assert(fd >= 0);
    ssize_t got = read(fd, bytes, sizeof(bytes) - 1);
    assert(close(fd) == 0);
    assert(got == (ssize_t)length);
    assert(memcmp(bytes, expected, length) == 0);
}

/* The process reports a startup failure with a nonzero status. Only --help
 * exits with 0, because it did what the user asked. */
static void test_exit_status(void)
{
    char *help[] = { "wsap_editor", "--help", NULL };
    assert(app_main(2, help) == 0);

    char *unknown[] = { "wsap_editor", "--nope", NULL };
    assert(app_main(2, unknown) != 0);

    char *small[] = { "wsap_editor", "--width", "10", NULL };
    assert(app_main(3, small) != 0);

    puts("ok exit status");
}

/* A modified document with a path saves on a close request, and the save
 * clears the modified flag. */
static void test_close_policy_saves(void)
{
    char path[] = "/tmp/editor-app-close-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    assert(close(fd) == 0);
    write_file(path, "base\n", 5);

    struct app a;
    init_shell(&a);
    assert(ui_editor_view_open(&a.view, path));
    assert(ui_editor_view_replace(&a.view, 0, 0, "new ", 4));
    assert(editor_document_modified(ui_editor_view_document(&a.view)));
    assert(app_request_quit(&a, false));
    assert(!editor_document_modified(ui_editor_view_document(&a.view)));
    assert(!a.quit_armed);
    destroy_shell(&a);
    expect_file(path, "new base\n");
    unlink(path);
    puts("ok close policy saves");
}

/* A modified document without a path needs two requests. The second request
 * discards the text. */
static void test_close_policy_untitled(void)
{
    struct app a;
    init_shell(&a);
    assert(ui_editor_view_open(&a.view, NULL));
    assert(ui_editor_view_replace(&a.view, 0, 0, "draft", 5));
    assert(!app_request_quit(&a, false));
    assert(a.quit_armed);
    assert(app_request_quit(&a, false));
    destroy_shell(&a);
    puts("ok close policy untitled");
}

/* A discard confirmation applies to the change that the user saw when the
 * shell asked. An edit after the refusal needs a new confirmation. */
static void test_quit_confirmation_clears_on_edit(void)
{
    struct app a;
    init_shell(&a);
    assert(ui_editor_view_open(&a.view, NULL));
    assert(ui_editor_view_replace(&a.view, 0, 0, "draft", 5));
    assert(!app_request_quit(&a, false));
    assert(a.quit_armed);

    /* The user declines and types more. */
    const char text[] = " more";
    struct yasl_event event = {
        .type = YASL_EVENT_TEXT,
        .text = text,
        .length = sizeof(text) - 1,
    };
    app_event(&a, &event);
    assert(!a.quit_armed);
    /* The next request asks about the larger change. */
    assert(!app_request_quit(&a, false));
    assert(a.quit_armed);
    destroy_shell(&a);
    puts("ok quit confirmation clears on edit");
}

/* A key release must keep the discard confirmation. The user presses Ctrl+Q,
 * lets go of Q, and presses Ctrl+Q again. The second request discards. */
static void test_quit_confirmation_keeps_on_key_release(void)
{
    struct app a;
    init_shell(&a);
    assert(ui_editor_view_open(&a.view, NULL));
    assert(ui_editor_view_replace(&a.view, 0, 0, "draft", 5));

    struct yasl_event press = {
        .type = YASL_EVENT_KEY,
        .action = YASL_KEY_PRESS,
        .mods = YASL_MOD_CTRL,
        .key = { .key = YASL_KEY_Q },
    };
    app_event(&a, &press);
    assert(a.quit_armed);

    struct yasl_event release = {
        .type = YASL_EVENT_KEY,
        .action = YASL_KEY_RELEASE,
        .key = { .key = YASL_KEY_Q },
    };
    app_event(&a, &release);
    assert(a.quit_armed);

    /* The second Ctrl+Q discards the text. */
    app_event(&a, &press);
    assert(!a.quit_armed);
    destroy_shell(&a);
    puts("ok quit confirmation keeps on key release");
}

/* Holding Ctrl+Q sends repeats. A repeat must not confirm the discard; the
 * next press must. */
static void test_quit_ignores_key_repeat(void)
{
    struct app a;
    init_shell(&a);
    assert(ui_editor_view_open(&a.view, NULL));
    assert(ui_editor_view_replace(&a.view, 0, 0, "draft", 5));

    struct yasl_event press = {
        .type = YASL_EVENT_KEY,
        .action = YASL_KEY_PRESS,
        .mods = YASL_MOD_CTRL,
        .key = { .key = YASL_KEY_Q },
    };
    struct yasl_event repeat = press;
    repeat.action = YASL_KEY_REPEAT;
    app_event(&a, &press);
    assert(a.quit_armed);
    app_event(&a, &repeat);
    assert(a.quit_armed);
    app_event(&a, &press);
    assert(!a.quit_armed);
    destroy_shell(&a);
    puts("ok quit ignores key repeat");
}

/* Holding Ctrl+S sends repeats. Only the press saves the new text. */
static void test_save_ignores_key_repeat(void)
{
    char path[] = "/tmp/editor-app-save-repeat-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    assert(close(fd) == 0);
    write_file(path, "base\n", 5);

    struct app a;
    init_shell(&a);
    assert(ui_editor_view_open(&a.view, path));
    struct yasl_event typed = {
        .type = YASL_EVENT_TEXT,
        .text = "a",
        .length = 1,
    };
    app_event(&a, &typed);
    struct yasl_event press = {
        .type = YASL_EVENT_KEY,
        .action = YASL_KEY_PRESS,
        .mods = YASL_MOD_CTRL,
        .key = { .key = YASL_KEY_S },
    };
    app_event(&a, &press);
    expect_file(path, "abase\n");

    typed.text = "b";
    app_event(&a, &typed);
    struct yasl_event repeat = press;
    repeat.action = YASL_KEY_REPEAT;
    app_event(&a, &repeat);
    expect_file(path, "abase\n");
    app_event(&a, &press);
    expect_file(path, "abbase\n");
    destroy_shell(&a);
    unlink(path);
    puts("ok save ignores key repeat");
}

/* Compares the text of a view with `expected`. */
static void expect_view_text(struct ui_editor_view *view, const char *expected)
{
    const struct editor_text *text =
        editor_document_text(ui_editor_view_document(view));
    size_t length = strlen(expected);
    assert(editor_text_length(text) == length);
    char copy[64] = {0};
    assert(length < sizeof(copy));
    assert(editor_text_copy(text, 0, length, copy) == length);
    assert(memcmp(copy, expected, length) == 0);
}

/* The close policy covers every open document. Text in the right pane must not
 * be lost on a quit. */
static void test_close_policy_covers_right_pane(void)
{
    struct app a;
    init_shell(&a);
    assert(ui_editor_view_open(&a.view, NULL));
    assert(ui_editor_view_open(&a.alt_view, NULL));
    ui_surface_focus(&a.ui, ui_editor_view_widget(&a.alt_view));
    assert(ui_surface_focused(&a.ui) == ui_editor_view_widget(&a.alt_view));

    const char typed[] = "right";
    struct yasl_event input = {
        .type = YASL_EVENT_TEXT,
        .text = typed,
        .length = sizeof(typed) - 1,
    };
    app_event(&a, &input);
    expect_view_text(&a.alt_view, "right");

    /* The quit refuses, and the text of the right pane stays. */
    assert(!app_request_quit(&a, false));
    assert(a.quit_armed);
    expect_view_text(&a.alt_view, "right");
    assert(app_request_quit(&a, false));
    destroy_shell(&a);
    puts("ok close policy covers right pane");
}

/* Ctrl+S saves the focused document, not the left one. */
static void test_save_uses_the_focused_view(void)
{
    char left[] = "/tmp/editor-app-left-XXXXXX";
    int fd = mkstemp(left);
    assert(fd >= 0);
    assert(close(fd) == 0);
    write_file(left, "left\n", 5);
    char right[] = "/tmp/editor-app-right-XXXXXX";
    fd = mkstemp(right);
    assert(fd >= 0);
    assert(close(fd) == 0);
    write_file(right, "right\n", 6);

    struct app a;
    init_shell(&a);
    assert(ui_editor_view_open(&a.view, left));
    assert(ui_editor_view_open(&a.alt_view, right));
    ui_surface_focus(&a.ui, ui_editor_view_widget(&a.alt_view));

    const char typed[] = "X";
    struct yasl_event input = {
        .type = YASL_EVENT_TEXT,
        .text = typed,
        .length = sizeof(typed) - 1,
    };
    app_event(&a, &input);
    struct yasl_event save = {
        .type = YASL_EVENT_KEY,
        .mods = YASL_MOD_CTRL,
        .key = { .key = YASL_KEY_S },
    };
    app_event(&a, &save);
    destroy_shell(&a);
    expect_file(left, "left\n");
    expect_file(right, "Xright\n");
    unlink(left);
    unlink(right);
    puts("ok save uses the focused view");
}

/* The status bar follows a caret move and an edit, and a save clears the
 * modified flag. */
static void test_status_bar(void)
{
    const char path[] = "/tmp/editor-app-status.txt";
    unlink(path);
    write_file(path, "one\ntwo\n", 8);

    struct app a;
    init_shell(&a);
    assert(ui_editor_view_open(&a.view, path));
    app_sync_status(&a);
    char text[UI_STATUS_BAR_TEXT_MAX];
    ui_status_bar_text(&a.status, text, sizeof(text));
    assert(!strcmp(text, "editor-app-status.txt  Ln 1, Col 1  UTF-8  LF"));

    struct yasl_event right = {
        .type = YASL_EVENT_KEY,
        .key = { .key = YASL_KEY_RIGHT },
    };
    app_event(&a, &right);
    ui_status_bar_text(&a.status, text, sizeof(text));
    assert(!strcmp(text, "editor-app-status.txt  Ln 1, Col 2  UTF-8  LF"));

    const char typed[] = "X";
    struct yasl_event input = {
        .type = YASL_EVENT_TEXT,
        .text = typed,
        .length = sizeof(typed) - 1,
    };
    app_event(&a, &input);
    ui_status_bar_text(&a.status, text, sizeof(text));
    assert(!strcmp(text, "editor-app-status.txt*  Ln 1, Col 3  UTF-8  LF"));

    struct yasl_event save = {
        .type = YASL_EVENT_KEY,
        .mods = YASL_MOD_CTRL,
        .key = { .key = YASL_KEY_S },
    };
    app_event(&a, &save);
    ui_status_bar_text(&a.status, text, sizeof(text));
    assert(!strcmp(text, "editor-app-status.txt  Ln 1, Col 3  UTF-8  LF"));
    destroy_shell(&a);
    expect_file(path, "oXne\ntwo\n");
    unlink(path);
    puts("ok status bar");
}

/* The logical to physical point conversion scales both axes. */
/* A sync that changes no field of the status bar asks for no frame. Pointer
 * motion must not repaint the window. */
static void test_status_sync_is_idle(void)
{
    struct app a;
    init_shell(&a);
    ui_surface_take_frame_request(&a.ui);
    app_sync_status(&a);
    app_sync_status(&a);
    assert(!ui_surface_frame_pending(&a.ui));
    /* A field that changes asks for a frame. */
    assert(ui_editor_view_set_caret(&a.view,
                                    (struct editor_position){ .line = 0,
                                                              .character = 0 }));
    app_sync_status(&a);
    struct yasl_event motion = {
        .type = YASL_EVENT_POINTER,
        .action = YASL_POINTER_MOVE,
        .x = 4,
        .y = 4,
    };
    app_event(&a, &motion);
    assert(ui_surface_frame_pending(&a.ui));
    destroy_shell(&a);
    puts("ok status sync is idle");
}

/* Ctrl+Home and Ctrl+End reach the view and go to the start and the end of
 * the text, not of the line. */
static void test_ctrl_home_end(void)
{
    struct app a;
    init_shell(&a);
    assert(ui_editor_view_open(&a.view, NULL));
    assert(ui_editor_view_replace(&a.view, 0, 0, "left\nsecond\n", 12));
    assert(ui_editor_view_set_caret(&a.view, (struct editor_position){1, 6}));
    struct yasl_event key = {
        .type = YASL_EVENT_KEY,
        .action = YASL_KEY_PRESS,
        .mods = YASL_MOD_CTRL,
        .key = { .key = YASL_KEY_HOME },
    };
    app_event(&a, &key);
    assert(ui_editor_view_caret_offset(&a.view) == 0);
    key.key.key = YASL_KEY_END;
    app_event(&a, &key);
    assert(ui_editor_view_caret_offset(&a.view) == 12);
    destroy_shell(&a);
    puts("ok ctrl home end");
}

static void send_key(struct app *a, enum yasl_key key, unsigned mods,
                     enum yasl_key_action action)
{
    struct yasl_event event = {
        .type = YASL_EVENT_KEY,
        .action = action,
        .mods = mods,
        .key = { .key = key },
    };
    app_event(a, &event);
}

/* Tab inserts a tab in the focused pane, also on a repeat. It does not move
 * the focus. Ctrl+Tab and Ctrl+Shift+Tab move the focus between panes. */
static void test_tab_keys(void)
{
    struct app a;
    init_shell(&a);
    assert(ui_editor_view_open(&a.view, NULL));
    assert(ui_editor_view_open(&a.alt_view, NULL));
    struct ui_widget *left = ui_editor_view_widget(&a.view);
    struct ui_widget *right = ui_editor_view_widget(&a.alt_view);
    ui_surface_focus(&a.ui, left);

    send_key(&a, YASL_KEY_TAB, 0, YASL_KEY_PRESS);
    send_key(&a, YASL_KEY_TAB, 0, YASL_KEY_REPEAT);
    send_key(&a, YASL_KEY_TAB, 0, YASL_KEY_REPEAT);
    send_key(&a, YASL_KEY_TAB, 0, YASL_KEY_RELEASE);
    assert(ui_surface_focused(&a.ui) == left);
    expect_view_text(&a.view, "\t\t\t");
    expect_view_text(&a.alt_view, "");

    send_key(&a, YASL_KEY_TAB, YASL_MOD_CTRL, YASL_KEY_PRESS);
    send_key(&a, YASL_KEY_TAB, YASL_MOD_CTRL, YASL_KEY_RELEASE);
    assert(ui_surface_focused(&a.ui) == right);
    send_key(&a, YASL_KEY_TAB, YASL_MOD_CTRL | YASL_MOD_SHIFT, YASL_KEY_PRESS);
    assert(ui_surface_focused(&a.ui) == left);
    expect_view_text(&a.view, "\t\t\t");
    expect_view_text(&a.alt_view, "");
    destroy_shell(&a);
    puts("ok tab keys");
}

/* Compares the bytes of a file with `expected`. */
static void expect_file_bytes(const char *path, const char *expected,
                              size_t length)
{
    char bytes[64] = {0};
    assert(length < sizeof(bytes));
    int fd = open(path, O_RDONLY);
    assert(fd >= 0);
    ssize_t got = read(fd, bytes, sizeof(bytes) - 1);
    assert(close(fd) == 0);
    assert(got == (ssize_t)length);
    assert(memcmp(bytes, expected, length) == 0);
}

static void type_text(struct app *a, const char *text)
{
    struct yasl_event event = {
        .type = YASL_EVENT_TEXT,
        .text = text,
        .length = strlen(text),
    };
    app_event(a, &event);
}

/* A Latin-1 file cannot hold U+2192. The first save fails, keeps the file,
 * and the title states the cause. The second save writes UTF-8 and changes
 * the document encoding. A quit then works. */
static void test_save_falls_back_to_utf8(void)
{
    static const char latin1[] = "caf\xE9\n";
    static const char utf8[] = "\xE2\x86\x92" "caf\xC3\xA9\n";
    char path[] = "/tmp/editor-app-encoding-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    assert(close(fd) == 0);
    write_file(path, latin1, sizeof(latin1) - 1);

    struct app a;
    init_shell(&a);
    assert(ui_editor_view_open(&a.view, path));
    struct editor_document *document = ui_editor_view_document(&a.view);
    assert(editor_document_encoding(document).encoding ==
           EDITOR_ENCODING_LATIN1);
    type_text(&a, "\xE2\x86\x92");

    send_key(&a, YASL_KEY_S, YASL_MOD_CTRL, YASL_KEY_PRESS);
    expect_file_bytes(path, latin1, sizeof(latin1) - 1);
    assert(strstr(a.title, "ISO-8859-1 cannot hold a character"));
    assert(strstr(a.title, "save again to write UTF-8"));
    assert(editor_document_modified(document));

    send_key(&a, YASL_KEY_S, YASL_MOD_CTRL, YASL_KEY_PRESS);
    expect_file_bytes(path, utf8, sizeof(utf8) - 1);
    assert(strstr(a.title, "saved as UTF-8"));
    assert(editor_document_encoding(document).encoding ==
           EDITOR_ENCODING_UTF8);
    assert(!editor_document_encoding(document).bom);
    assert(!editor_document_modified(document));
    char status[UI_STATUS_BAR_TEXT_MAX];
    ui_status_bar_text(&a.status, status, sizeof(status));
    assert(strstr(status, "  UTF-8  "));

    /* Later edits save as UTF-8 at once, and the quit saves them. */
    type_text(&a, "x");
    send_key(&a, YASL_KEY_Q, YASL_MOD_CTRL, YASL_KEY_PRESS);
    assert(!editor_document_modified(document));
    assert(app_request_quit(&a, false));
    destroy_shell(&a);
    unlink(path);
    puts("ok save falls back to utf8");
}

/* A quit and a window close are save requests too. The first one fails and
 * keeps the window. The second one saves as UTF-8, and the close completes. */
static void test_quit_falls_back_to_utf8(void)
{
    static const char latin1[] = "caf\xE9\n";
    static const char utf8[] = "\xE2\x86\x92" "caf\xC3\xA9\n";
    char path[] = "/tmp/editor-app-quit-encoding-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    assert(close(fd) == 0);
    write_file(path, latin1, sizeof(latin1) - 1);

    struct app a;
    init_shell(&a);
    assert(ui_editor_view_open(&a.view, path));
    struct editor_document *document = ui_editor_view_document(&a.view);
    type_text(&a, "\xE2\x86\x92");

    struct yasl_event close_event = { .type = YASL_EVENT_CLOSE };
    app_event(&a, &close_event);
    expect_file_bytes(path, latin1, sizeof(latin1) - 1);
    assert(strstr(a.title, "ISO-8859-1 cannot hold a character"));
    assert(editor_document_modified(document));

    app_event(&a, &close_event);
    expect_file_bytes(path, utf8, sizeof(utf8) - 1);
    assert(!editor_document_modified(document));
    assert(app_request_quit(&a, false));
    destroy_shell(&a);
    unlink(path);
    puts("ok quit falls back to utf8");
}

/* Escape cancels the UTF-8 fallback. The next save fails again and keeps the
 * file. */
static void test_escape_cancels_fallback(void)
{
    static const char latin1[] = "caf\xE9\n";
    char path[] = "/tmp/editor-app-escape-encoding-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    assert(close(fd) == 0);
    write_file(path, latin1, sizeof(latin1) - 1);

    struct app a;
    init_shell(&a);
    assert(ui_editor_view_open(&a.view, path));
    type_text(&a, "\xE2\x86\x92");
    send_key(&a, YASL_KEY_S, YASL_MOD_CTRL, YASL_KEY_PRESS);
    send_key(&a, YASL_KEY_ESCAPE, 0, YASL_KEY_PRESS);
    send_key(&a, YASL_KEY_S, YASL_MOD_CTRL, YASL_KEY_PRESS);
    expect_file_bytes(path, latin1, sizeof(latin1) - 1);
    assert(strstr(a.title, "save again to write UTF-8"));
    assert(editor_document_modified(ui_editor_view_document(&a.view)));
    destroy_shell(&a);
    unlink(path);
    puts("ok escape cancels fallback");
}

/* An edit after a failed save disarms the fallback. The next save request
 * fails again and keeps the file, and the title states the cause again. A
 * typed text and a key that edits both disarm it. */
static void test_edit_disarms_fallback(void)
{
    static const char latin1[] = "caf\xE9\n";
    char path[] = "/tmp/editor-app-disarm-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    assert(close(fd) == 0);
    write_file(path, latin1, sizeof(latin1) - 1);

    struct app a;
    init_shell(&a);
    assert(ui_editor_view_open(&a.view, path));
    type_text(&a, "\xE2\x86\x92");
    send_key(&a, YASL_KEY_S, YASL_MOD_CTRL, YASL_KEY_PRESS);
    assert(strstr(a.title, "save again to write UTF-8"));
    type_text(&a, "!");
    assert(!strstr(a.title, "save again"));
    send_key(&a, YASL_KEY_S, YASL_MOD_CTRL, YASL_KEY_PRESS);
    expect_file_bytes(path, latin1, sizeof(latin1) - 1);
    assert(strstr(a.title, "save again to write UTF-8"));

    send_key(&a, YASL_KEY_BACKSPACE, 0, YASL_KEY_PRESS);
    send_key(&a, YASL_KEY_S, YASL_MOD_CTRL, YASL_KEY_PRESS);
    expect_file_bytes(path, latin1, sizeof(latin1) - 1);

    /* A caret move is not an edit, so the next request converts. */
    send_key(&a, YASL_KEY_RIGHT, 0, YASL_KEY_PRESS);
    send_key(&a, YASL_KEY_S, YASL_MOD_CTRL, YASL_KEY_PRESS);
    expect_file_bytes(path, "\xE2\x86\x92" "caf\xC3\xA9\n", 9);
    destroy_shell(&a);

    /* The loss fallback of a lossy load works the same way. */
    static const char lossy[] = "\xFF\xFE" "a\0\0\xD8\n\0";
    write_file(path, lossy, sizeof(lossy) - 1);
    init_shell(&a);
    assert(ui_editor_view_open(&a.view, path));
    send_key(&a, YASL_KEY_S, YASL_MOD_CTRL, YASL_KEY_PRESS);
    assert(strstr(a.title, "lost bytes on load"));
    type_text(&a, "x");
    send_key(&a, YASL_KEY_S, YASL_MOD_CTRL, YASL_KEY_PRESS);
    expect_file_bytes(path, lossy, sizeof(lossy) - 1);
    destroy_shell(&a);
    unlink(path);
    puts("ok edit disarms fallback");
}

/* A UTF-16 surrogate without a pair loads as U+FFFD, so a save would change
 * the file. The first save request keeps the file and asks. The second one
 * writes U+FFFD. */
static void test_lossy_load_asks_before_save(void)
{
    static const char bytes[] = "\xFF\xFE" "a\0\0\xD8\n\0";
    static const char replaced[] = "\xFF\xFE" "a\0\xFD\xFF\n\0";
    char path[] = "/tmp/editor-app-lossy-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    assert(close(fd) == 0);
    write_file(path, bytes, sizeof(bytes) - 1);

    struct app a;
    init_shell(&a);
    assert(ui_editor_view_open(&a.view, path));
    /* A close with no edit writes nothing. */
    assert(app_request_quit(&a, false));
    expect_file_bytes(path, bytes, sizeof(bytes) - 1);

    send_key(&a, YASL_KEY_S, YASL_MOD_CTRL, YASL_KEY_PRESS);
    expect_file_bytes(path, bytes, sizeof(bytes) - 1);
    assert(strstr(a.title, "lost bytes on load"));
    send_key(&a, YASL_KEY_S, YASL_MOD_CTRL, YASL_KEY_PRESS);
    expect_file_bytes(path, replaced, sizeof(replaced) - 1);
    destroy_shell(&a);
    unlink(path);
    puts("ok lossy load asks before save");
}

/* A UTF-8 mark followed by a Latin-1 byte loads as single-byte text. A save
 * with no edit keeps every byte. */
static void test_bad_bom_save_keeps_bytes(void)
{
    static const char bytes[] = "\xEF\xBB\xBF" "a\xE9\n";
    char path[] = "/tmp/editor-app-bad-bom-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    assert(close(fd) == 0);
    write_file(path, bytes, sizeof(bytes) - 1);

    struct app a;
    init_shell(&a);
    assert(ui_editor_view_open(&a.view, path));
    send_key(&a, YASL_KEY_S, YASL_MOD_CTRL, YASL_KEY_PRESS);
    expect_file_bytes(path, bytes, sizeof(bytes) - 1);
    assert(!strcmp(a.title, path));
    destroy_shell(&a);
    unlink(path);
    puts("ok bad bom save keeps bytes");
}

/* Ctrl+S on the right pane, which has no path, opens the Save As prompt. The
 * user types a path and presses Enter. The pane then saves to that path, and
 * the focus goes back to it. */
static void test_save_as_right_pane(void)
{
    char directory[] = "/tmp/editor-app-save-as-XXXXXX";
    assert(mkdtemp(directory));
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/right.txt", directory);

    struct app a;
    init_shell(&a);
    assert(ui_editor_view_open(&a.view, NULL));
    assert(ui_editor_view_open(&a.alt_view, NULL));
    struct ui_widget *right = ui_editor_view_widget(&a.alt_view);
    send_key(&a, YASL_KEY_TAB, YASL_MOD_CTRL, YASL_KEY_PRESS);
    assert(ui_surface_focused(&a.ui) == right);
    type_text(&a, "right");

    send_key(&a, YASL_KEY_S, YASL_MOD_CTRL, YASL_KEY_PRESS);
    assert(strstr(a.title, "Save as"));
    assert(ui_surface_focused(&a.ui) != right);
    /* Tab and the pane keys stay in the prompt. */
    send_key(&a, YASL_KEY_TAB, YASL_MOD_CTRL, YASL_KEY_PRESS);
    type_text(&a, path);
    expect_view_text(&a.alt_view, "right");
    send_key(&a, YASL_KEY_ENTER, 0, YASL_KEY_PRESS);
    expect_file(path, "right");
    assert(ui_surface_focused(&a.ui) == right);
    struct editor_document *document = ui_editor_view_document(&a.alt_view);
    assert(!strcmp(editor_document_path(document), path));
    assert(!editor_document_modified(document));
    char status[UI_STATUS_BAR_TEXT_MAX];
    ui_status_bar_text(&a.status, status, sizeof(status));
    assert(!strncmp(status, "right.txt  ", 11));

    /* The pane has a path now, so Ctrl+S saves at once, and a quit saves. */
    type_text(&a, "X");
    send_key(&a, YASL_KEY_S, YASL_MOD_CTRL, YASL_KEY_PRESS);
    expect_file(path, "rightX");
    type_text(&a, "Y");
    assert(app_request_quit(&a, false));
    expect_file(path, "rightXY");
    destroy_shell(&a);
    unlink(path);
    assert(rmdir(directory) == 0);
    puts("ok save as right pane");
}

/* Escape closes the prompt and writes nothing. A path that names another file
 * that exists needs a second Enter. */
static void test_save_as_cancel_and_replace(void)
{
    char directory[] = "/tmp/editor-app-save-as-XXXXXX";
    assert(mkdtemp(directory));
    char left[PATH_MAX];
    char other[PATH_MAX];
    snprintf(left, sizeof(left), "%s/left.txt", directory);
    snprintf(other, sizeof(other), "%s/other.txt", directory);
    write_file(left, "left\n", 5);
    write_file(other, "other\n", 6);

    struct app a;
    init_shell(&a);
    assert(ui_editor_view_open(&a.view, left));
    assert(ui_editor_view_open(&a.alt_view, NULL));
    struct ui_widget *pane = ui_editor_view_widget(&a.view);
    ui_surface_focus(&a.ui, pane);
    type_text(&a, "A");

    send_key(&a, YASL_KEY_S, YASL_MOD_CTRL | YASL_MOD_SHIFT, YASL_KEY_PRESS);
    assert(strstr(a.title, "Save as"));
    send_key(&a, YASL_KEY_ESCAPE, 0, YASL_KEY_PRESS);
    assert(ui_surface_focused(&a.ui) == pane);
    assert(!strcmp(a.title, left));
    expect_file(left, "left\n");
    expect_file(other, "other\n");

    /* The entry starts with the path of the pane. Select it and type the
     * other path. */
    send_key(&a, YASL_KEY_S, YASL_MOD_CTRL | YASL_MOD_SHIFT, YASL_KEY_PRESS);
    send_key(&a, YASL_KEY_A, YASL_MOD_CTRL, YASL_KEY_PRESS);
    type_text(&a, other);
    send_key(&a, YASL_KEY_ENTER, 0, YASL_KEY_PRESS);
    expect_file(other, "other\n");
    assert(strstr(a.title, "exists"));
    send_key(&a, YASL_KEY_ENTER, 0, YASL_KEY_PRESS);
    expect_file(other, "Aleft\n");
    expect_file(left, "left\n");
    assert(ui_surface_focused(&a.ui) == pane);
    assert(!strcmp(editor_document_path(ui_editor_view_document(&a.view)),
                   other));
    destroy_shell(&a);
    unlink(left);
    unlink(other);
    assert(rmdir(directory) == 0);
    puts("ok save as cancel and replace");
}

/* Save As refuses the file of the other pane, also through another spelling
 * of the path, and also when the file does not exist yet. The prompt stays
 * open, and no file changes. */
static void test_save_as_refuses_other_pane_file(void)
{
    char directory[] = "/tmp/editor-app-same-XXXXXX";
    assert(mkdtemp(directory));
    char left[PATH_MAX];
    char other[PATH_MAX];
    snprintf(left, sizeof(left), "%s/left.txt", directory);
    snprintf(other, sizeof(other), "%s/../%s/./left.txt", directory,
             strrchr(directory, '/') + 1);
    write_file(left, "left\n", 5);

    struct app a;
    init_shell(&a);
    assert(ui_editor_view_open(&a.view, left));
    assert(ui_editor_view_open(&a.alt_view, NULL));
    ui_surface_focus(&a.ui, ui_editor_view_widget(&a.alt_view));
    type_text(&a, "R");
    send_key(&a, YASL_KEY_S, YASL_MOD_CTRL, YASL_KEY_PRESS);
    type_text(&a, other);
    send_key(&a, YASL_KEY_ENTER, 0, YASL_KEY_PRESS);
    assert(strstr(a.title, "other pane"));
    assert(a.prompt_view == &a.alt_view);
    send_key(&a, YASL_KEY_ENTER, 0, YASL_KEY_PRESS);
    assert(a.prompt_view == &a.alt_view);
    expect_file(left, "left\n");
    assert(!editor_document_path(ui_editor_view_document(&a.alt_view)));
    send_key(&a, YASL_KEY_ESCAPE, 0, YASL_KEY_PRESS);
    destroy_shell(&a);
    unlink(left);

    /* The left pane names a file that does not exist yet. */
    init_shell(&a);
    assert(ui_editor_view_open(&a.view, left));
    assert(ui_editor_view_open(&a.alt_view, NULL));
    ui_surface_focus(&a.ui, ui_editor_view_widget(&a.alt_view));
    type_text(&a, "R");
    send_key(&a, YASL_KEY_S, YASL_MOD_CTRL, YASL_KEY_PRESS);
    type_text(&a, other);
    send_key(&a, YASL_KEY_ENTER, 0, YASL_KEY_PRESS);
    assert(strstr(a.title, "other pane"));
    assert(a.prompt_view == &a.alt_view);
    assert(access(left, F_OK) != 0);
    send_key(&a, YASL_KEY_ESCAPE, 0, YASL_KEY_PRESS);
    destroy_shell(&a);
    assert(rmdir(directory) == 0);
    puts("ok save as refuses other pane file");
}

/* A file that changed on disk after the load is not overwritten at once. The
 * first save request keeps the new file and states why. The second request,
 * also a quit, overwrites it. Escape disarms the overwrite. */
static void test_save_refuses_disk_change(void)
{
    char path[] = "/tmp/editor-app-disk-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    assert(close(fd) == 0);
    write_file(path, "base\n", 5);

    struct app a;
    init_shell(&a);
    assert(ui_editor_view_open(&a.view, path));
    type_text(&a, "L");
    write_file(path, "changed elsewhere\n", 18);
    send_key(&a, YASL_KEY_S, YASL_MOD_CTRL, YASL_KEY_PRESS);
    expect_file(path, "changed elsewhere\n");
    assert(strstr(a.title, "changed on disk - save again to overwrite"));
    /* A quit is the second save request. */
    assert(app_request_quit(&a, false));
    expect_file(path, "Lbase\n");
    destroy_shell(&a);

    /* Escape disarms. */
    write_file(path, "base\n", 5);
    init_shell(&a);
    assert(ui_editor_view_open(&a.view, path));
    write_file(path, "changed elsewhere\n", 18);
    send_key(&a, YASL_KEY_S, YASL_MOD_CTRL, YASL_KEY_PRESS);
    send_key(&a, YASL_KEY_ESCAPE, 0, YASL_KEY_PRESS);
    send_key(&a, YASL_KEY_S, YASL_MOD_CTRL, YASL_KEY_PRESS);
    expect_file(path, "changed elsewhere\n");
    send_key(&a, YASL_KEY_S, YASL_MOD_CTRL, YASL_KEY_PRESS);
    expect_file(path, "base\n");
    destroy_shell(&a);
    unlink(path);
    puts("ok save refuses disk change");
}

/* Save As to a directory states that at once. No Enter replaces it, and the
 * prompt stays open. */
static void test_save_as_directory(void)
{
    char directory[] = "/tmp/editor-app-dir-XXXXXX";
    assert(mkdtemp(directory));
    struct app a;
    init_shell(&a);
    assert(ui_editor_view_open(&a.view, NULL));
    assert(ui_editor_view_open(&a.alt_view, NULL));
    type_text(&a, "text");
    send_key(&a, YASL_KEY_S, YASL_MOD_CTRL, YASL_KEY_PRESS);
    type_text(&a, directory);
    for (int i = 0; i < 2; i++) {
        send_key(&a, YASL_KEY_ENTER, 0, YASL_KEY_PRESS);
        assert(strstr(a.title, "is a directory"));
        assert(!strcmp(ui_label_text(&a.prompt_label), "Save as:"));
        assert(a.prompt_view == &a.view);
    }
    assert(!editor_document_path(ui_editor_view_document(&a.view)));
    send_key(&a, YASL_KEY_ESCAPE, 0, YASL_KEY_PRESS);
    destroy_shell(&a);
    assert(rmdir(directory) == 0);
    puts("ok save as directory");
}

/* A file with a UTF-8 mark and Latin-1 bytes after it loads as Latin-1. The
 * UTF-8 fallback then changes every non-ASCII byte, the mark too. The title
 * says so, and the change still needs the second request. */
static void test_bad_mark_fallback_title(void)
{
    static const char bytes[] = "\xEF\xBB\xBF" "a\xE9\n";
    static const char utf8[] = "\xE2\x86\x92" "\xC3\xAF\xC2\xBB\xC2\xBF"
                               "a\xC3\xA9\n";
    char path[] = "/tmp/editor-app-bad-mark-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    assert(close(fd) == 0);
    write_file(path, bytes, sizeof(bytes) - 1);

    struct app a;
    init_shell(&a);
    assert(ui_editor_view_open(&a.view, path));
    type_text(&a, "\xE2\x86\x92");
    send_key(&a, YASL_KEY_S, YASL_MOD_CTRL, YASL_KEY_PRESS);
    expect_file_bytes(path, bytes, sizeof(bytes) - 1);
    assert(strstr(a.title, "re-encodes every non-ASCII byte"));
    send_key(&a, YASL_KEY_S, YASL_MOD_CTRL, YASL_KEY_PRESS);
    expect_file_bytes(path, utf8, sizeof(utf8) - 1);
    assert(strstr(a.title, "saved as UTF-8"));
    destroy_shell(&a);
    unlink(path);
    puts("ok bad mark fallback title");
}

/* Returns the shortest time of one caret key through the app, in
 * milliseconds, on a line of `length` bytes. The keys are Left, Right,
 * Ctrl+Left, and Ctrl+Right near the line end. The status bar column must
 * follow the caret. */
static double line_key_ms(size_t length)
{
    enum { KEYS = 20 };
    char *line = malloc(length);
    assert(line);
    for (size_t i = 0; i < length; i++)
        line[i] = i % 8 == 7 ? ' ' : (char)('a' + i % 7);
    struct app a;
    init_shell(&a);
    assert(ui_editor_view_open(&a.view, NULL));
    assert(ui_editor_view_replace(&a.view, 0, 0, line, length));
    free(line);
    /* The first key after the text change counts the line once. */
    send_key(&a, YASL_KEY_END, YASL_MOD_CTRL, YASL_KEY_PRESS);
    send_key(&a, YASL_KEY_LEFT, 0, YASL_KEY_PRESS);
    double best = 0;
    for (int round = 0; round < 5; round++) {
        struct timespec start, end;
        clock_gettime(CLOCK_MONOTONIC, &start);
        for (int i = 0; i < KEYS; i++) {
            send_key(&a, YASL_KEY_LEFT, i % 2 ? YASL_MOD_CTRL : 0,
                     YASL_KEY_PRESS);
            send_key(&a, YASL_KEY_RIGHT, i % 2 ? 0 : YASL_MOD_CTRL,
                     YASL_KEY_PRESS);
        }
        clock_gettime(CLOCK_MONOTONIC, &end);
        double ms = ((double)(end.tv_sec - start.tv_sec) * 1e3 +
                     (double)(end.tv_nsec - start.tv_nsec) / 1e6) / (2 * KEYS);
        if (round == 0 || ms < best)
            best = ms;
    }
    struct editor_position caret = ui_editor_view_caret(&a.view);
    char status[UI_STATUS_BAR_TEXT_MAX];
    ui_status_bar_text(&a.status, status, sizeof(status));
    char expected[64];
    snprintf(expected, sizeof(expected), "Ln 1, Col %u ", caret.character + 1);
    assert(strstr(status, expected));
    destroy_shell(&a);
    return best;
}

/* A caret key on a long line reads the text near the caret, and the status
 * bar column follows it without a count of the line. One key on a line of
 * 8 MiB costs about the same as one key on a line of 16 KiB. */
static void test_long_line_key_cost(void)
{
    double short_ms = line_key_ms(16 << 10);
    double long_ms = line_key_ms(8 << 20);
    printf("line key: %.4f ms at 16 KiB, %.4f ms at 8 MiB\n", short_ms,
           long_ms);
    assert(long_ms < 4 * short_ms);
    puts("ok long line key cost");
}

static void test_dpi_conversion(void)
{
    struct vector2i point = app_point_pixels(100, 80, 2);
    assert(point.x == 200 && point.y == 160);
    point = app_point_pixels(10, 20, 1);
    assert(point.x == 10 && point.y == 20);
    puts("ok dpi conversion");
}

int main(void)
{
    test_exit_status();
    test_close_policy_saves();
    test_close_policy_untitled();
    test_quit_confirmation_clears_on_edit();
    test_quit_confirmation_keeps_on_key_release();
    test_quit_ignores_key_repeat();
    test_save_ignores_key_repeat();
    test_close_policy_covers_right_pane();
    test_save_uses_the_focused_view();
    test_status_bar();
    test_status_sync_is_idle();
    test_ctrl_home_end();
    test_tab_keys();
    test_save_falls_back_to_utf8();
    test_quit_falls_back_to_utf8();
    test_escape_cancels_fallback();
    test_edit_disarms_fallback();
    test_lossy_load_asks_before_save();
    test_bad_bom_save_keeps_bytes();
    test_save_as_right_pane();
    test_save_as_cancel_and_replace();
    test_save_as_refuses_other_pane_file();
    test_save_refuses_disk_change();
    test_save_as_directory();
    test_bad_mark_fallback_title();
    test_long_line_key_cost();
    test_dpi_conversion();
    ui_widget_shutdown();
    puts("app-test: all tests passed");
    return 0;
}
