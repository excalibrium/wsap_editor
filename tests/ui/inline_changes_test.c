#define _GNU_SOURCE

#include "../test_support.h"

#include "editor/document.h"
#include "ide/git.h"
#include "ui/dispatch.h"
#include "ui/git/history.h"
#include "ui/inline_changes.h"
#include "ui/workspace.h"

#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../test_tool.h"
#include <unistd.h>
#include <wui_tk/font.h>
#include <wui_tk/scene.h>

#ifdef WSAP_HAS_LIBGIT2
struct fixture {
    char repo[PATH_MAX];
    wsap_ide ide;
    wui_tk_css_sheet sheet;
    wui_tk_surface surface;
    wui_tk_scene scene;
    uint64_t time_ms;
};

static void render(struct fixture *f)
{
    assert(wui_tk_surface_build_scene(&f->surface, &f->scene) == WUI_TK_OK);
}

/* Commits before as path, then writes after and opens the file. */
static wsap_editor_view *open_file(struct fixture *f, const char *path, const char *before, const char *after)
{
    char full[PATH_MAX];
    test_path_join(full, sizeof(full), f->repo, path);
    test_write_string(full, before);
    test_run_tool(f->repo, (const char *const[]){ "git", "add", path, NULL });
    test_run_tool(f->repo, (const char *const[]){ "git", "commit", "-q", "-m", path, NULL });
    test_write_string(full, after);
    wsap_tab *tab = wsap_ide_open_file(&f->ide, full, 0, 0);
    assert(tab && tab->editor);
    wsap_ide_refresh_git_views(&f->ide, true);
    render(f);
    return tab->editor;
}

static void start(struct fixture *f, wui_tk_font_session *fonts, const char *root)
{
    *f = (struct fixture){ .time_ms = 1000 };
    test_path_join(f->repo, sizeof(f->repo), root, "repo");
    test_mkdir_p(f->repo);
    test_git_init(f->repo);
    assert(wsap_ide_init(&f->ide, true));
    f->ide.settings.lsp_enabled = false;
    f->ide.session_disabled = true;
    f->ide.settings.show_minimap = false;
    wsap_ide_build_ui(&f->ide);
    assert(wsap_theme_build_css(f->ide.theme, "sans-serif", 14, &f->sheet));
    wui_tk_surface_init(&f->surface, NULL, NULL);
    wui_tk_surface_set_fonts(&f->surface, fonts);
    wui_tk_surface_set_sheet(&f->surface, &f->sheet);
    assert(wui_tk_surface_set_root(&f->surface, f->ide.ui_root));
    wui_tk_surface_resize(&f->surface, wui_tk_vec2i_make(1000, 500));
    wsap_ide_open_folder(&f->ide, f->repo);
}

static void finish(struct fixture *f)
{
    wui_tk_scene_destroy(&f->scene);
    assert(wui_tk_surface_finish(&f->surface));
    wsap_ide_destroy(&f->ide);
    wui_tk_css_sheet_destroy(&f->sheet);
}

/* Returns the rows of removed lines above a line that does not wrap. */
static int removed_rows(wsap_editor_view *ev, uint32_t line)
{
    int height = wsap_editor_view_line_offset(ev, line + 1) - wsap_editor_view_line_offset(ev, line);
    assert(ev->line_h > 0 && height % ev->line_h == 0);
    return height / ev->line_h - 1;
}

/* Clicks a row, counted from the first removed row above line. */
static void click(struct fixture *f, wsap_editor_view *ev, uint32_t line, int row, int x)
{
    int y = wsap_editor_view_line_offset(ev, line) + ev->pad_y + row * ev->line_h + ev->line_h / 2;
    assert(y > 0 && y < ev->widget.bounds.height);
    for (int i = 0; i < 2; ++i) {
        wui_tk_ui_event event = wui_tk_ui_event_pointer((wui_tk_pointer_event){
            .kind = i ? WUI_TK_POINTER_RELEASE : WUI_TK_POINTER_PRESS,
            .button = WUI_TK_POINTER_BUTTON_PRIMARY,
            .pos = { ev->widget.bounds.x + x, ev->widget.bounds.y + y },
        }, f->time_ms += 1000);
        wui_tk_surface_dispatch(&f->surface, &event);
    }
    render(f);
}

static void click_bar(struct fixture *f, wsap_editor_view *ev, uint32_t line, int row)
{
    click(f, ev, line, row, 1);
}

static uint32_t caret_line(const wsap_editor_view *ev)
{
    uint32_t line = UINT32_MAX;
    editor_text_locate(editor_document_text(ev->doc), wsap_editor_view_caret_offset(ev), &line, NULL);
    return line;
}

static uint8_t bar_kind(const wsap_editor_view *ev, uint32_t line)
{
    uint8_t kind = UINT8_MAX;
    wsap_diff_hunks_kind_for_line(&ev->diff_hunks, line, &kind);
    return kind;
}

static uint64_t line_start(const wsap_editor_view *ev, uint32_t index)
{
    struct editor_line line;
    assert(editor_text_line(editor_document_text(ev->doc), index, &line));
    return line.start;
}

static void test_clicks(struct fixture *f)
{
    /* Lines 1 and 2 replace three lines, line 5 follows a deletion, and line 8 is new. */
    wsap_editor_view *ev = open_file(f, "click.txt", "a\nb1\nb2\nb3\nc\nd\ngone\ne\nf\ng\n",
                                     "a\nB1\nB2\nc\nd\ne\nf\ng\nnew\n");
    assert(!ev->changes && removed_rows(ev, 1) == 0);
    click_bar(f, ev, 2, 0);
    assert(ev->changes && ev->changes->open_count == 1);
    assert(removed_rows(ev, 0) == 0 && removed_rows(ev, 1) == 3 && removed_rows(ev, 2) == 0);

    /* The other lines still take clicks at their new places. */
    click(f, ev, 3, 0, ev->gutter_w + 20);
    assert(caret_line(ev) == 3);
    click(f, ev, 1, 3, ev->gutter_w + 20);
    assert(caret_line(ev) == 1);
    /* A removed row has no caret and no breakpoint. */
    click(f, ev, 3, 0, ev->gutter_w + 20);
    click(f, ev, 1, 1, ev->gutter_w + 20);
    assert(caret_line(ev) == 3);
    click(f, ev, 1, 1, 10);
    assert(!ev->breakpoints.count);
    click(f, ev, 1, 3, 10);
    assert(ev->breakpoints.count == 1 && wsap_breakpoints_find(&ev->breakpoints, 1));
    wsap_breakpoints_toggle(&ev->breakpoints, 1);

    /* A deletion opens from the line that follows it, and closes from its rows. */
    click_bar(f, ev, 5, 0);
    assert(removed_rows(ev, 5) == 1 && ev->changes->open_count == 2);
    click_bar(f, ev, 5, 1);
    assert(ev->breakpoints.count == 1 && removed_rows(ev, 5) == 1);
    click_bar(f, ev, 5, 1);
    click_bar(f, ev, 5, 0);
    assert(removed_rows(ev, 5) == 0 && ev->changes->open_count == 1);

    /* An addition has nothing to add but its color. */
    click_bar(f, ev, 8, 0);
    assert(removed_rows(ev, 8) == 0 && ev->changes->open_count == 2);
    click_bar(f, ev, 8, 0);
    click_bar(f, ev, 1, 0);
    assert(!ev->changes && removed_rows(ev, 1) == 0);
    /* The bar of an unchanged line does nothing. */
    click_bar(f, ev, 3, 0);
    assert(!ev->changes);
}

static void hover(struct fixture *f, wsap_editor_view *ev, uint32_t line, int x)
{
    int y = wsap_editor_view_line_offset(ev, line) + ev->pad_y + ev->line_h / 2;
    wui_tk_ui_event event = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_MOTION, .pos = { ev->widget.bounds.x + x, ev->widget.bounds.y + y },
    }, f->time_ms += 1000);
    wui_tk_surface_dispatch(&f->surface, &event);
    render(f);
}

/* Returns the opacity of the only circle left of the text, or 0 without one. */
static uint8_t breakpoint_opacity(const struct fixture *f, const wsap_editor_view *ev)
{
    uint8_t opacity = 0;
    for (uint32_t i = 0; i < f->scene.op_count; ++i) {
        const wui_tk_scene_op *op = &f->scene.ops[i];
        if (op->kind != WUI_TK_OP_CIRCLE || op->bounds_px.x < ev->widget.bounds.x ||
            op->bounds_px.x >= ev->widget.bounds.x + ev->gutter_w) continue;
        assert(!opacity);
        opacity = op->opacity;
    }
    return opacity;
}

/* Returns the width of the bar at the left edge of a line. */
static int bar_width(const struct fixture *f, wsap_editor_view *ev, uint32_t line, wui_tk_color color)
{
    int y = ev->widget.bounds.y + ev->pad_y + wsap_editor_view_line_offset(ev, line), width = 0;
    for (uint32_t i = 0; i < f->scene.op_count; ++i) {
        const wui_tk_scene_op *op = &f->scene.ops[i];
        if (op->kind == WUI_TK_OP_RECT && op->bounds_px.x == ev->widget.bounds.x && op->bounds_px.y <= y &&
            op->bounds_px.y + op->bounds_px.height >= y + ev->line_h && !memcmp(&op->color0, &color, sizeof(color)))
            width = op->bounds_px.width;
    }
    return width;
}

static void test_gutter(struct fixture *f)
{
    wsap_editor_view *ev = open_file(f, "gutter.txt", "a\nb\nc\n", "a\nB\nc\n");
    const wsap_theme *th = f->ide.theme;
    wui_tk_color color = th->diff_modified.a ? th->diff_modified : th->git_modified;
    hover(f, ev, 0, ev->gutter_w + 40);
    int width = bar_width(f, ev, 1, color);
    assert(width > 0 && !bar_width(f, ev, 0, color) && !breakpoint_opacity(f, ev));

    /* The bar grows under the pointer, and the place for a breakpoint starts after it. */
    hover(f, ev, 1, 1);
    int hot = bar_width(f, ev, 1, color);
    assert(hot > width && !breakpoint_opacity(f, ev));
    hover(f, ev, 1, hot);
    assert(bar_width(f, ev, 1, color) == width);
    uint8_t faint = breakpoint_opacity(f, ev);
    assert(faint > 0 && faint < 128);
    click(f, ev, 1, 0, hot);
    assert(ev->breakpoints.count == 1 && breakpoint_opacity(f, ev) == 255 && !ev->changes);
    click(f, ev, 1, 0, hot);
    assert(!ev->breakpoints.count && breakpoint_opacity(f, ev) == faint);
}

static void test_edits(struct fixture *f)
{
    wsap_editor_view *ev = open_file(f, "edit.txt", "a\nb\nc\nd\ne\n", "a\nB\nc\nd\nE\n");
    click_bar(f, ev, 1, 0);
    assert(removed_rows(ev, 1) == 1);

    /* The change follows its lines, and the bars follow the unsaved text. */
    assert(editor_document_insert(ev->doc, 0, "new\n", 4));
    render(f);
    assert(removed_rows(ev, 2) == 1 && removed_rows(ev, 1) == 0 && ev->changes->open_count == 1);
    assert(bar_kind(ev, 0) == WSAP_DIFF_ADDED && bar_kind(ev, 2) == WSAP_DIFF_MODIFIED &&
           bar_kind(ev, 5) == WSAP_DIFF_MODIFIED && bar_kind(ev, 1) == UINT8_MAX);

    /* A change that grows takes its new lines along. */
    editor_document_break_undo(ev->doc);
    assert(editor_document_replace(ev->doc, line_start(ev, 3), 1, "C", 1));
    render(f);
    assert(removed_rows(ev, 2) == 2 && ev->changes->open_count == 1);

    /* Typing the old text back removes the change, and nothing stays open. */
    assert(editor_document_replace(ev->doc, line_start(ev, 2), 3, "b\nc", 3));
    render(f);
    assert(!ev->changes && removed_rows(ev, 2) == 0 && bar_kind(ev, 2) == UINT8_MAX);

    /* A click compares with the unsaved text, not with the file. */
    editor_document_break_undo(ev->doc);
    assert(editor_document_replace(ev->doc, line_start(ev, 5), 1, "e", 1));
    render(f);
    assert(bar_kind(ev, 5) != UINT8_MAX);
    click_bar(f, ev, 5, 0);
    assert(!ev->changes && bar_kind(ev, 5) == UINT8_MAX);
}

static void test_commands(struct fixture *f)
{
    wsap_editor_view *ev = open_file(f, "keys.txt", "a\nb\nc\nd\ne\nf\ng\nh\n", "a\nB\nc\nd\ne\nf\nG\nh\n");
    wsap_editor_view_set_caret(ev, 6, 0);
    assert(wsap_dispatch_action(&f->ide, WSAP_ACT_EDITOR_TOGGLE_SELECTED_DIFF_HUNKS, NULL));
    render(f);
    assert(removed_rows(ev, 6) == 1 && removed_rows(ev, 1) == 0);
    assert(wsap_dispatch_action(&f->ide, WSAP_ACT_EDITOR_EXPAND_ALL_DIFF_HUNKS, NULL));
    render(f);
    assert(removed_rows(ev, 6) == 1 && removed_rows(ev, 1) == 1);

    /* Staging one change closes it and keeps the other. */
    struct wsap_diff diff;
    assert(wsap_git_load_file_diff(f->ide.git, "keys.txt", false, &diff) == WSAP_GIT_OK);
    assert(diff.files[0].block_count == 2);
    wsap_diff_clear(&diff);
    char path[PATH_MAX];
    test_path_join(path, sizeof(path), f->repo, "keys.txt");
    test_write_string(path, "a\nB\nc\nd\ne\nf\ng\nh\n");
    test_run_tool(f->repo, (const char *const[]){ "git", "add", "keys.txt", NULL });
    test_write_string(path, "a\nB\nc\nd\ne\nf\nG\nh\n");
    wsap_ide_refresh_git_views(&f->ide, false);
    render(f);
    assert(ev->changes && ev->changes->open_count == 1);
    assert(removed_rows(ev, 6) == 1 && removed_rows(ev, 1) == 0 && bar_kind(ev, 1) == UINT8_MAX);
    test_run_tool(f->repo, (const char *const[]){ "git", "add", "keys.txt", NULL });
    wsap_ide_refresh_git_views(&f->ide, false);
    render(f);
    assert(!ev->changes && removed_rows(ev, 6) == 0 && !ev->diff_hunks.count);
    assert(wsap_dispatch_action(&f->ide, WSAP_ACT_EDITOR_TOGGLE_SELECTED_DIFF_HUNKS, NULL));
    assert(!ev->changes);
}

static void check_text(wsap_editor_view *ev, const char *expected)
{
    size_t length = 0;
    char *text = editor_text_dup(editor_document_text(ev->doc), &length);
    assert(text);
    if (strcmp(text, expected)) fprintf(stderr, "got\n%s\nexpected\n%s\n", text, expected);
    assert(!strcmp(text, expected));
    free(text);
}

static void test_line_endings(struct fixture *f)
{
    /* Git stores LF for this file, so its CRLF endings are not a change. */
    char path[PATH_MAX];
    test_path_join(path, sizeof(path), f->repo, ".gitattributes");
    test_write_string(path, "crlf.txt text eol=crlf\n");
    wsap_editor_view *ev = open_file(f, "crlf.txt", "a\r\nb\r\nc\r\n", "a\r\nB\r\nc\r\n");
    click_bar(f, ev, 1, 0);
    assert(ev->changes && ev->changes->file.block_count == 1 && removed_rows(ev, 1) == 1);
    assert(editor_document_insert(ev->doc, 0, "new\r\n", 5));
    render(f);
    assert(ev->changes->file.block_count == 2 && removed_rows(ev, 2) == 1);
    assert(wsap_editor_view_restore_change(ev, 2) && !wsap_editor_view_restore_change(ev, 3));
    check_text(ev, "new\r\na\r\nb\r\nc\r\n");
}

static void test_layout(struct fixture *f)
{
    char before[8192] = "", after[8192] = "", line[256];
    size_t old_used = 0, new_used = 0;
    for (int i = 0; i < 80; ++i) {
        snprintf(line, sizeof(line), "%s%d%s\n", i % 8 ? "    line " : "def f", i, i % 8 ? "" : "():");
        if (i < 30 || i >= 50) new_used += (size_t)snprintf(after + new_used, sizeof(after) - new_used, "%s", line);
        old_used += (size_t)snprintf(before + old_used, sizeof(before) - old_used, "%s", line);
    }
    wsap_editor_view *ev = open_file(f, "layout.py", before, after);
    const int lh = ev->line_h;

    /* Opening a change near the end of the view scrolls to its first row. */
    int height = ev->widget.bounds.height;
    wsap_editor_view_scroll_line_to(ev, 30, height - 3 * lh);
    render(f);
    click_bar(f, ev, 30, 0);
    assert(removed_rows(ev, 30) == 20);
    int top = wsap_editor_view_line_offset(ev, 30);
    assert(top >= 0 && top < height - 10 * lh);

    /* Scrolling moves through the removed rows one at a time. */
    wsap_editor_view_scroll_line_to(ev, 30, 0);
    wsap_editor_view_scroll_rows(ev, 7);
    render(f);
    assert(wsap_editor_view_line_offset(ev, 30) == -7 * lh && ev->scroll_y_lines == 30);
    wsap_editor_view_scroll_rows(ev, 20);
    render(f);
    assert(ev->scroll_y_lines == 37 && ev->scroll_y_subrow == 0);

    /* The line at the top stays there when the rows above it go away. */
    wsap_editor_view_scroll_line_to(ev, 30, 0);
    wsap_editor_view_scroll_rows(ev, 20);
    render(f);
    assert(ev->scroll_y_lines == 30 && ev->scroll_y_subrow == 20);
    wsap_ide_toggle_inline_change(&f->ide, ev, 30);
    render(f);
    assert(!ev->changes && ev->scroll_y_lines == 30 && ev->scroll_y_subrow == 0);

    /* Moving the caret shows the line itself, not the rows above it. */
    wsap_ide_toggle_inline_change(&f->ide, ev, 30);
    wsap_editor_view_scroll_line_to(ev, 0, 0);
    wsap_editor_view_set_caret(ev, 30, 0);
    wsap_editor_view_scroll_to_caret(ev);
    render(f);
    int caret_y = wsap_editor_view_line_offset(ev, 30) + 20 * lh;
    assert(caret_y >= 0 && caret_y + lh <= ev->widget.bounds.height);

    /* A fold hides the change with its line. */
    assert(wsap_editor_view_toggle_fold(ev, 24));
    render(f);
    assert(wsap_editor_view_line_offset(ev, 31) >= wsap_editor_view_line_offset(ev, 25));
    if (editor_folds_hidden(ev->folds, 30))
        assert(wsap_editor_view_line_offset(ev, 30) == wsap_editor_view_line_offset(ev, 31));
    wsap_editor_view_unfold_all(ev);
    render(f);
    assert(removed_rows(ev, 30) == 20);
    wsap_editor_view_set_change_base(ev, NULL);
    render(f);
    assert(!ev->changes && removed_rows(ev, 30) == 0);
}

static void test_wrapping(struct fixture *f)
{
    char old_line[1200], new_line[1200], before[4096], after[4096];
    size_t used = 0;
    for (int i = 0; i < 60; ++i) used += (size_t)snprintf(old_line + used, sizeof(old_line) - used, "word%d ", i);
    snprintf(new_line, sizeof(new_line), "%s", old_line);
    memcpy(new_line, "WORD", 4);
    snprintf(before, sizeof(before), "a\n%s\nshort\nb\nc\n", old_line);
    snprintf(after, sizeof(after), "a\n%s\nSHORT\nb\nc\n", new_line);
    wsap_editor_view *ev = open_file(f, "wrap.txt", before, after);
    ev->soft_wrap = true;
    wui_tk_widget_invalidate_flags(&ev->widget, WUI_TK_WIDGET_INVALIDATE_LAYOUT | WUI_TK_WIDGET_INVALIDATE_PAINT);
    render(f);
    int rows = removed_rows(ev, 1) + 1;
    assert(rows > 1);
    click_bar(f, ev, 1, 0);
    /* The old lines wrap as the new ones do. */
    assert(removed_rows(ev, 1) + 1 == 2 * rows + 1 && removed_rows(ev, 2) == 0);
    assert(ev->changes->items[0].row_starts && ev->changes->items[0].row_starts[1] == (uint32_t)rows);

    /* A click on a wrapped row finds the text of that row. */
    click(f, ev, 1, rows + 1 + rows - 1, ev->gutter_w + 20);
    uint64_t last_row = wsap_editor_view_caret_offset(ev);
    assert(caret_line(ev) == 1 && last_row > line_start(ev, 1) + 100);
    click(f, ev, 1, rows + 1, ev->gutter_w + 20);
    assert(caret_line(ev) == 1 && wsap_editor_view_caret_offset(ev) < line_start(ev, 1) + 10);

    /* Scrolled rows paint from the middle of a removed line. */
    wsap_editor_view_scroll_line_to(ev, 1, 0);
    wsap_editor_view_scroll_rows(ev, 1);
    render(f);
    wui_tk_surface_resize(&f->surface, wui_tk_vec2i_make(700, 500));
    render(f);
    assert(ev->changes->items[0].row_starts[1] > (uint32_t)rows);
    wui_tk_surface_resize(&f->surface, wui_tk_vec2i_make(1000, 500));
    render(f);
    assert(removed_rows(ev, 1) + 1 == 2 * rows + 1);
    click_bar(f, ev, 1, 1);
    assert(!ev->changes && removed_rows(ev, 1) + 1 == rows);
}
/* Counts the hunks between the index and the file, or between HEAD and the index. */
static size_t hunks(struct fixture *f, const char *path, bool staged)
{
    struct wsap_diff diff = {0};
    assert(wsap_git_load_file_diff(f->ide.git, path, staged, &diff) == WSAP_GIT_OK);
    size_t count = diff.file_count ? diff.files[0].block_count : 0;
    wsap_diff_clear(&diff);
    return count;
}

static void vim_keys(wsap_editor_view *ev, const char *keys)
{
    for (; *keys; ++keys) {
        wui_tk_ui_event event = wui_tk_ui_event_key(
            (wui_tk_key_event){ .key = WUI_TK_UI_KEY_CHAR, .text = (uint32_t)*keys, .pressed = true }, 0);
        assert(wui_tk_widget_event(&ev->widget, &event));
    }
}

/* The d keys of Vim act on the change at the caret and keep the others. */
static void test_vim_keys(struct fixture *f)
{
    f->ide.settings.vim_mode = true;
    wsap_editor_view *ev = open_file(f, "vim.txt", "1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n11\n12\n",
                                     "1\nTWO\n3\n4\n5\n6\n7\n8\n9\n10\n11\nTWELVE\nmore\n");
    assert(ev->vim && ev->vim->enabled);
    assert(hunks(f, "vim.txt", false) == 2 && !hunks(f, "vim.txt", true));
    wsap_editor_view_set_caret(ev, 1, 0);
    vim_keys(ev, "du");
    assert(hunks(f, "vim.txt", false) == 1 && hunks(f, "vim.txt", true) == 1);
    wsap_editor_view_set_caret(ev, 1, 0);
    vim_keys(ev, "dU");
    assert(hunks(f, "vim.txt", false) == 2 && !hunks(f, "vim.txt", true));
    wsap_editor_view_set_caret(ev, 11, 0);
    vim_keys(ev, "dO");
    assert(hunks(f, "vim.txt", false) == 1 && hunks(f, "vim.txt", true) == 1);
    vim_keys(ev, "dO");
    assert(hunks(f, "vim.txt", false) == 2 && !hunks(f, "vim.txt", true));

    vim_keys(ev, "dp");
    check_text(ev, "1\nTWO\n3\n4\n5\n6\n7\n8\n9\n10\n11\n12\n");
    vim_keys(ev, "u");
    check_text(ev, "1\nTWO\n3\n4\n5\n6\n7\n8\n9\n10\n11\nTWELVE\nmore\n");
    /* A line without a change stays as it is. */
    wsap_editor_view_set_caret(ev, 5, 0);
    vim_keys(ev, "dp");
    assert(!editor_document_modified(ev->doc) && f->ide.toast_text[0]);
    wsap_editor_view_set_caret(ev, 1, 0);
    vim_keys(ev, "do");
    render(f);
    assert(removed_rows(ev, 1) == 1);
    f->ide.settings.vim_mode = false;
}
static void test_unborn_history_and_empty_side(wui_tk_font_session *fonts, const char *root)
{
    /* Empty side[1] with NULL text must not trigger NULL + 0 pointer arithmetic. */
    struct wsap_diff_file empty = {0};
    struct wsap_inline_changes *changes = wsap_inline_changes_create(&empty);
    assert(changes && !changes->file.block_count);
    wsap_inline_changes_destroy(changes);

    /* Unborn HEAD must not pass an uninitialized buffer to strcmp(). */
    struct fixture f;
    start(&f, fonts, root);
    const wsap_git_commit_info *rows = NULL;
    size_t count = 0;
    assert(wsap_history_list_request(&f.ide, NULL, &rows, &count) == WSAP_HISTORY_READY);
    assert(!rows && !count);
    wsap_history_clear(&f.ide);
    finish(&f);
}
#endif

int main(void)
{
#ifdef WSAP_HAS_LIBGIT2
    wui_tk_font_session *fonts = NULL;
    assert(wui_tk_font_new_session(&fonts) == WUI_TK_OK);
    wui_tk_font_begin_frame(fonts, 1.0f);
    char root[PATH_MAX], empty_root[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "wsap-inline-changes");
    test_temp_dir_create(empty_root, sizeof(empty_root), "wsap-empty-repo");
    test_env_isolate(root);
    test_unborn_history_and_empty_side(fonts, empty_root);
    struct fixture f;
    start(&f, fonts, root);
    test_clicks(&f);
    test_gutter(&f);
    test_edits(&f);
    test_commands(&f);
    test_line_endings(&f);
    test_layout(&f);
    test_wrapping(&f);
    test_vim_keys(&f);
    finish(&f);
    test_temp_dir_remove(empty_root);
    test_temp_dir_remove(root);
    wui_tk_font_done_session(fonts);
#endif
    puts("ui_inline_changes_test: PASS");
    return 0;
}
