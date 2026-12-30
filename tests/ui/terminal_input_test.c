#define _GNU_SOURCE
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wui_tk/font.h>

#include "ui/terminal_view.h"

typedef struct input_fixture {
    struct wsap_term term;
    wui_tk_font_session *fonts;
    wui_tk_surface surface;
    wsap_terminal_view view;
    int shell;
} input_fixture;

static void fixture_init(input_fixture *f)
{
    memset(f, 0, sizeof(*f));
    int fds[2];
    assert(pipe(fds) == 0);
    assert(fcntl(fds[0], F_SETFL, O_NONBLOCK) == 0);
    f->shell = fds[0];
    struct wsap_vtcore_options opt = { .size = { 80, 24 }, .scrollback = 100 };
    f->term.core = wsap_vtcore_new(&opt);
    f->term.snapshot = wsap_vtcore_snapshot_new();
    f->term.pty.master_fd = fds[1];
    f->term.pty.pid = -1;
    f->term.cols = 80;
    f->term.rows = 24;
    assert(f->term.core && f->term.snapshot);
    assert(wui_tk_font_new_session(&f->fonts) == WUI_TK_OK);
    wui_tk_font_begin_frame(f->fonts, 1);
    wui_tk_surface_init(&f->surface, NULL, NULL);
    wui_tk_surface_set_fonts(&f->surface, f->fonts);
    wsap_terminal_view_init(&f->view, &f->term, NULL, f->fonts, 14);
    assert(wui_tk_surface_set_root(&f->surface, &f->view.widget));
    wui_tk_surface_resize(&f->surface, wui_tk_vec2i_make(700, 400));
    wui_tk_surface_prepare(&f->surface);
    wui_tk_widget_focus(&f->view.widget);
}

static void fixture_destroy(input_fixture *f)
{
    wsap_terminal_view_destroy(&f->view);
    wui_tk_surface_destroy(&f->surface);
    wsap_vtcore_snapshot_free(f->term.snapshot);
    wsap_vtcore_free(f->term.core);
    free(f->term.write_buf);
    close(f->shell);
    close(f->term.pty.master_fd);
    wui_tk_font_done_session(f->fonts);
}

/* Sends a key press and then its text, if any. Like the YASL host, drops the
 * text when a widget handles the key without keeping the text. */
static void type_key(input_fixture *f, wui_tk_ui_key key, unsigned mods, uint32_t label,
                     const char *text)
{
    wui_tk_ui_event ev = wui_tk_ui_event_key((wui_tk_key_event){
        .key = key, .mods = mods, .text = label, .pressed = 1u,
        .action = WUI_TK_UI_KEY_PRESS, .text_deferred = text != NULL,
    }, 0u);
    bool handled = wui_tk_surface_dispatch(&f->surface, &ev);
    if (!text || (handled && !wui_tk_surface_key_text_kept(&f->surface))) return;
    ev = wui_tk_ui_event_text(text, strlen(text), 0u);
    wui_tk_surface_dispatch(&f->surface, &ev);
}

static void expect_shell(input_fixture *f, const char *want)
{
    char got[64];
    ssize_t n = read(f->shell, got, sizeof(got));
    size_t len = n > 0 ? (size_t)n : 0u;
    if (len != strlen(want) || memcmp(got, want, len)) {
        fprintf(stderr, "shell received %zu bytes:", len);
        for (size_t i = 0; i < len; ++i) fprintf(stderr, " %02x", (unsigned char)got[i]);
        fprintf(stderr, "\n");
        abort();
    }
}

static void feed(input_fixture *f, const char *bytes)
{
    assert(wsap_vtcore_feed(f->term.core, bytes, strlen(bytes), 0));
    f->term.snapshot_dirty = true;
}

/* Option+7 types { on a Turkish keyboard, and Option+Shift+7 can type \. */
static void check_composed_text(input_fixture *f)
{
    type_key(f, WUI_TK_UI_KEY_CHAR, 0, 'a', "a");
    type_key(f, WUI_TK_UI_KEY_CHAR, WUI_TK_UI_MOD_ALT, '7', "{");
    type_key(f, WUI_TK_UI_KEY_CHAR, WUI_TK_UI_MOD_ALT | WUI_TK_UI_MOD_SHIFT, '/', "\\");
    type_key(f, WUI_TK_UI_KEY_CHAR, WUI_TK_UI_MOD_ALT, '4', "\xe2\x82\xac");
    expect_shell(f, "a{\\\xe2\x82\xac");
}

static void test_composed_text_reaches_shell(void)
{
    input_fixture f;
    fixture_init(&f);
    check_composed_text(&f);
    /* These modes report Alt+7 as an escape sequence. */
    feed(&f, "\033[>1u");
    check_composed_text(&f);
    feed(&f, "\033[<u\033[>4;2m");
    check_composed_text(&f);
    fixture_destroy(&f);
}

static void test_alt_is_meta_without_text(void)
{
    input_fixture f;
    fixture_init(&f);
    type_key(&f, WUI_TK_UI_KEY_CHAR, WUI_TK_UI_MOD_ALT, 'b', NULL);
    expect_shell(&f, "\033b");
    type_key(&f, WUI_TK_UI_KEY_BACKSPACE, WUI_TK_UI_MOD_ALT, 0, NULL);
    expect_shell(&f, "\033\x7f");
    type_key(&f, WUI_TK_UI_KEY_ENTER, WUI_TK_UI_MOD_ALT, 0, NULL);
    expect_shell(&f, "\033\r");
    type_key(&f, WUI_TK_UI_KEY_UP, WUI_TK_UI_MOD_ALT, 0, NULL);
    expect_shell(&f, "\033[1;3A");
    fixture_destroy(&f);
}

static void test_search_receives_typed_text(void)
{
    input_fixture f;
    fixture_init(&f);
    wsap_terminal_view_set_search_open(&f.view, true);
    type_key(&f, WUI_TK_UI_KEY_CHAR, 0, 'i', "i");
    type_key(&f, WUI_TK_UI_KEY_CHAR, 0, 'f', "f");
    type_key(&f, WUI_TK_UI_KEY_CHAR, WUI_TK_UI_MOD_ALT, '7', "{");
    assert(f.view.search_query_len == 3u && !memcmp(f.view.search_query, "if{", 3u));
    expect_shell(&f, "");
    fixture_destroy(&f);
}

static void test_vi_mode_receives_typed_text(void)
{
    input_fixture f;
    fixture_init(&f);
    feed(&f, "one\r\ntwo\r\nthree");
    wsap_term_toggle_vi_mode(&f.term);
    int row = f.term.vi_row, col = f.term.vi_col;
    type_key(&f, WUI_TK_UI_KEY_CHAR, 0, 'k', "k");
    type_key(&f, WUI_TK_UI_KEY_CHAR, 0, 'h', "h");
    assert(f.term.vi_row == row - 1 && f.term.vi_col == col - 1);
    type_key(&f, WUI_TK_UI_KEY_CHAR, WUI_TK_UI_MOD_SHIFT, '/', "/");
    assert(f.view.search_open);
    type_key(&f, WUI_TK_UI_KEY_CHAR, 0, 'o', "o");
    assert(f.view.search_query_len == 1u && f.view.search_query[0] == 'o');
    expect_shell(&f, "");
    fixture_destroy(&f);
}

int main(void)
{
    test_composed_text_reaches_shell();
    test_alt_is_meta_without_text();
    test_search_receives_typed_text();
    test_vi_mode_receives_typed_text();
    puts("ui_terminal_input_test: PASS");
    return 0;
}
