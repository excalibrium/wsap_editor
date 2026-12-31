#define _GNU_SOURCE

#include "../test_support.h"

#include "editor/document.h"
#include "ide/git.h"
#include "ui/diff_view.h"
#include "ui/dispatch.h"
#include "ui/modals.h"
#include "ui/preview/change.h"
#include "ui/review.h"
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
#include <wui_tk/widgets.h>

static uint64_t time_ms;

static void press_at(wui_tk_surface *surface, int x, int y, uint32_t mods)
{
    for (int i = 0; i < 2; ++i) {
        wui_tk_ui_event event = wui_tk_ui_event_pointer((wui_tk_pointer_event){
            .kind = i ? WUI_TK_POINTER_RELEASE : WUI_TK_POINTER_PRESS,
            .button = WUI_TK_POINTER_BUTTON_PRIMARY, .pos = { x, y }, .mods = mods,
        }, time_ms += 1000);
        wui_tk_surface_dispatch(surface, &event);
    }
}

static void press_widget(wui_tk_surface *surface, wui_tk_widget *widget)
{
    assert(widget && widget->bounds.width > 0 && widget->bounds.height > 0);
    press_at(surface, widget->bounds.x + widget->bounds.width / 2, widget->bounds.y + widget->bounds.height / 2, 0);
}

static void press_row(wui_tk_surface *surface, wsap_editor_view *editor, uint32_t row, bool gutter, uint32_t mods)
{
    int y = wsap_editor_view_line_offset(editor, row) + editor->line_h / 2 + editor->pad_y;
    assert(y > 0 && y < editor->widget.bounds.height);
    press_at(surface, editor->widget.bounds.x + (gutter ? 2 : editor->gutter_w + 20), editor->widget.bounds.y + y, mods);
}

static wui_tk_widget *find_button(wui_tk_widget *root, const char *text)
{
    if (!root || wui_tk_widget_is_hidden(root)) return NULL;
    if (root->ops && root->ops->name && !strcmp(root->ops->name, "button") &&
        !strcmp(wui_tk_button_text((wui_tk_button *)root), text)) return root;
    for (wui_tk_widget *child = root->first_child; child; child = child->next_sibling) {
        wui_tk_widget *found = find_button(child, text);
        if (found) return found;
    }
    return NULL;
}

/* Writes each row as "kind old new text", with the kinds " +-~>#!". */
static char *describe(const wsap_editor_view *editor)
{
    const struct editor_text *text = editor_document_text(editor->doc);
    uint32_t count = editor_text_line_count(text);
    size_t cap = (size_t)editor_text_length(text) + count * 40u + 1u, used = 0;
    char *out = malloc(cap);
    assert(out);
    for (uint32_t i = 0; i < count; ++i) {
        struct wsap_row_info row;
        editor->decor->row(editor->decor->ud, editor, i, &row);
        struct editor_line line;
        assert(editor_text_line(text, i, &line));
        used += (size_t)snprintf(out + used, cap - used, "%c", " +-~>#!"[row.kind]);
        for (uint32_t c = 0; c < editor->decor->columns; ++c) {
            if (row.numbers[c]) used += (size_t)snprintf(out + used, cap - used, "%u", row.numbers[c]);
            out[used++] = '|';
        }
        used += editor_text_copy(text, line.start, line.length, out + used);
        out[used++] = '\n';
    }
    out[used] = '\0';
    return out;
}

static void expect_rows(const wsap_editor_view *editor, const char *expected)
{
    char *rows = describe(editor);
    if (strcmp(rows, expected)) {
        fprintf(stderr, "expected:\n%s\nactual:\n%s\n", expected, rows);
        abort();
    }
    free(rows);
}

static void add_file(struct wsap_diff *diff, const char *old_path, const char *new_path,
                     const char *before, const char *after)
{
    diff->files = realloc(diff->files, (diff->file_count + 1) * sizeof(*diff->files));
    assert(diff->files);
    struct wsap_diff_file *file = &diff->files[diff->file_count++];
    *file = (struct wsap_diff_file){ .paths = { strdup(old_path), strdup(new_path) } };
    if (strcmp(old_path, new_path)) file->status = WSAP_DIFF_FILE_RENAMED;
    assert(wsap_diff_side_set(&file->sides[0], strdup(before), strlen(before)));
    assert(wsap_diff_side_set(&file->sides[1], strdup(after), strlen(after)));
    assert(wsap_diff_file_compare(file));
    diff->deletions += file->deletions;
    diff->additions += file->additions;
}

struct calls {
    int editor_changed, moved, layout, commands;
    enum wsap_diff_command command;
    char path[64];
    uint32_t line;
};

static void on_editor_changed(void *ud, struct wsap_diff_view *view)
{
    (void)view;
    ++((struct calls *)ud)->editor_changed;
}

static void on_moved(void *ud, struct wsap_diff_view *view)
{
    (void)view;
    ++((struct calls *)ud)->moved;
}

static void on_command(void *ud, struct wsap_diff_view *view, enum wsap_diff_command command)
{
    (void)view;
    struct calls *calls = ud;
    ++calls->commands;
    calls->command = command;
}

static void on_open_file(void *ud, const char *path, uint32_t line)
{
    struct calls *calls = ud;
    snprintf(calls->path, sizeof(calls->path), "%s", path);
    calls->line = line;
}

static void on_layout(void *ud, bool split)
{
    (void)split;
    ++((struct calls *)ud)->layout;
}

struct fixture {
    struct calls calls;
    struct wsap_diff_view *view;
    wui_tk_surface surface;
    wui_tk_css_sheet sheet;
    wsap_icon_cache *icons;
    wui_tk_scene scene;
};

static void render(struct fixture *f)
{
    assert(wui_tk_surface_build_scene(&f->surface, &f->scene) == WUI_TK_OK);
}

static void start(struct fixture *f, wui_tk_font_session *fonts, enum wsap_diff_origin origin, bool split,
                  struct wsap_diff *diff)
{
    *f = (struct fixture){0};
    const struct wsap_diff_view_host host = {
        .ud = &f->calls, .editor_changed = on_editor_changed, .moved = on_moved, .command = on_command,
        .open_file = on_open_file, .layout_changed = on_layout,
    };
    f->icons = wsap_icon_cache_create();
    f->view = wsap_diff_view_create(origin, split, &host, wsap_theme_at(0), fonts, f->icons, 14);
    assert(f->view);
    wsap_diff_view_sync(f->view, true);
    assert(wsap_diff_view_set_diff(f->view, diff) && !diff->file_count);
    assert(wsap_theme_build_css(wsap_theme_at(0), "sans-serif", 14, &f->sheet));
    wui_tk_surface_init(&f->surface, NULL, NULL);
    wui_tk_surface_set_fonts(&f->surface, fonts);
    wui_tk_surface_set_sheet(&f->surface, &f->sheet);
    assert(wui_tk_surface_set_root(&f->surface, wsap_diff_view_widget(f->view)));
    wui_tk_surface_resize(&f->surface, wui_tk_vec2i_make(1000, 700));
    render(f);
}

static void finish(struct fixture *f)
{
    wui_tk_scene_destroy(&f->scene);
    wui_tk_surface_destroy(&f->surface);
    wsap_diff_view_destroy(f->view);
    wui_tk_css_sheet_destroy(&f->sheet);
    wsap_icon_cache_destroy(f->icons);
}

/* Ten numbered lines with a few of them replaced, as text from strdup(). */
static const char BEFORE[] = "int one;\nint two;\n3\n4\n5\n6\n7\n8\n9\n10\n11\n12\nold end";
static const char AFTER[] = "int one;\nint 2;\nextra;\n3\n4\n5\n6\n7\n8\n9\n10\n11\n12\nnew end";

static void check_toolbar_spacing(struct fixture *f)
{
    wui_tk_widget *bar = wsap_diff_view_widget(f->view)->first_child;
    int full_height = bar->bounds.height;
    for (int scale = 2; scale >= 1; --scale) {
        wui_tk_surface_set_scale(&f->surface, (wui_tk_css_scale_ctx){ .dpi_scale = (float)scale });
        const int widths[] = { 320, 560, 1000 };
        for (size_t i = 0; i < sizeof(widths) / sizeof(widths[0]); ++i) {
            int width = widths[i];
            wui_tk_surface_resize(&f->surface, wui_tk_vec2i_make(width * scale, 700 * scale));
            render(f);
            if (width == 320) assert(bar->bounds.height > full_height * scale);
            wui_tk_widget *previous = NULL;
            for (wui_tk_widget *w = bar->first_child; w; w = w->next_sibling) {
                if (wui_tk_widget_is_hidden(w)) continue;
                assert(w->bounds.x >= bar->bounds.x);
                assert(wui_tk_rect2i_end(w->bounds).x <= wui_tk_rect2i_end(bar->bounds).x);
                if (previous) {
                    wui_tk_vec2i end = wui_tk_rect2i_end(previous->bounds);
                    assert(w->bounds.x >= end.x + 8 * scale || w->bounds.y >= end.y + 8 * scale);
                }
                previous = w;
            }
        }
    }
}

static void test_layouts(wui_tk_font_session *fonts)
{
    struct wsap_diff diff = {0};
    add_file(&diff, "a.c", "a.c", BEFORE, AFTER);
    struct fixture f;
    start(&f, fonts, WSAP_DIFF_FROM_WORKTREE, false, &diff);
    check_toolbar_spacing(&f);
    wsap_editor_view *left = wsap_diff_view_side(f.view, 0), *right = wsap_diff_view_side(f.view, 1);
    assert(wsap_diff_view_editor(f.view) == right && wui_tk_widget_is_hidden(&left->widget));
    static const char unified[] =
        " 1|1|int one;\n-2||int two;\n+|2|int 2;\n+|3|extra;\n 3|4|3\n 4|5|4\n 5|6|5\n"
        ">||4 unchanged lines\n 10|11|10\n 11|12|11\n 12|13|12\n-13||old end\n!||No newline at end of file\n"
        "+|14|new end\n!||No newline at end of file\n";
    /* The nearest line that looks like a function names the hidden part. */
    char *rows = describe(right);
    char *heading = strstr(rows, "   int 2;\n");
    assert(heading || strstr(rows, "4 unchanged lines   extra;\n"));
    free(rows);
    rows = describe(right);
    char *cut = strstr(rows, "4 unchanged lines") + strlen("4 unchanged lines");
    memmove(cut, strchr(cut, '\n'), strlen(strchr(cut, '\n')) + 1);
    assert(!strcmp(rows, unified));
    free(rows);

    /* Opening a diff goes to its first change. */
    uint32_t line, hunk;
    assert(wsap_diff_view_position(f.view, &line) && line == 2);
    assert(wsap_diff_view_current(f.view, &hunk) && hunk == 0);
    struct wsap_diff_lines selected;
    assert(wsap_diff_view_selected_lines(f.view, &selected) && !selected.paired);
    assert(selected.start[0] == 1 && selected.count[0] == 1 && !selected.count[1]);
    const struct editor_text *text = editor_document_text(right->doc);
    struct editor_line start, end;
    assert(editor_text_line(text, 2, &start) && editor_text_line(text, 3, &end));
    wsap_cursors_set(&right->cursors, end.start, start.start);
    assert(wsap_diff_view_selected_lines(f.view, &selected));
    assert(!selected.count[0] && selected.start[1] == 1 && selected.count[1] == 1);
    wsap_editor_view_set_caret(right, 7, 0);
    assert(!wsap_diff_view_selected_lines(f.view, &selected));
    wsap_editor_view_set_caret(right, 1, 0);
    struct wsap_row_span spans[4];
    assert(right->decor->spans(right->decor->ud, right, 1, spans, 4) == 1 && spans[0].start == 4 && spans[0].end == 7);
    struct wsap_tok tokens[8];
    assert(right->decor->tokens(right->decor->ud, right, 2, "int 2;", 6, tokens, 8) &&
           tokens[0].len == 3 && tokens[0].kind == WSAP_TOK_TYPE);

    /* Steps wrap around in both directions. */
    assert(wsap_diff_view_step(f.view, 1) && wsap_diff_view_current(f.view, &hunk) && hunk == 1);
    assert(wsap_diff_view_position(f.view, &line) && line == 13);
    assert(wsap_diff_view_step(f.view, 1) && wsap_diff_view_position(f.view, &line) && line == 2);
    assert(wsap_diff_view_step(f.view, -1) && wsap_diff_view_position(f.view, &line) && line == 13);

    /* The caret stays on its line in the other layout. */
    wsap_editor_view_set_caret(right, 13, 3);
    render(&f);
    press_widget(&f.surface, find_button(wsap_diff_view_widget(f.view), "Split"));
    assert(wsap_diff_view_split(f.view) && f.calls.layout == 1 && !wui_tk_widget_is_hidden(&left->widget));
    render(&f);
    assert(wsap_diff_view_editor(f.view) == right);
    assert(wsap_diff_view_position(f.view, &line) && line == 14);
    assert(!left->soft_wrap && !right->soft_wrap && left->widget.bounds.width > 300);
    assert(abs(left->widget.bounds.width - right->widget.bounds.width) <= 1);
    rows = describe(left);
    assert(strstr(rows, " 1|int one;\n-2|int two;\n~|\n 3|3\n") && strstr(rows, "\n-13|old end\n!|No newline"));
    free(rows);
    rows = describe(right);
    assert(strstr(rows, " 1|int one;\n+2|int 2;\n+3|extra;\n 4|3\n") && strstr(rows, "\n+14|new end\n!|No newline"));
    free(rows);
    assert(editor_text_line_count(editor_document_text(left->doc)) ==
           editor_text_line_count(editor_document_text(right->doc)));

    /* Clicking the other side makes it the target, and back in one column the
     * removed line has the caret. */
    press_row(&f.surface, left, 1, false, 0);
    assert(f.calls.editor_changed == 1 && wsap_diff_view_editor(f.view) == left);
    assert(wsap_diff_view_selected_lines(f.view, &selected) && selected.paired);
    assert(selected.start[0] == 1 && selected.start[1] == 1);
    assert(selected.count[0] == 1 && selected.count[1] == 1);
    assert(wsap_diff_view_position(f.view, &line) && line == 2);
    wsap_diff_view_set_split(f.view, false);
    assert(wsap_diff_view_editor(f.view) == right && f.calls.editor_changed == 2 && right->soft_wrap);
    assert(wsap_diff_view_position(f.view, &line) && line == 2);

    /* Copying several lines leaves out notes and the rows for hidden lines. */
    wsap_cursors_set(&right->cursors, 0, editor_text_length(editor_document_text(right->doc)));
    char *copied = wsap_editor_view_copy_selection(right);
    assert(copied && !strstr(copied, "unchanged") && !strstr(copied, "newline"));
    assert(strstr(copied, "int one;\nint two;\nint 2;\nextra;\n3\n4\n5\n10\n"));
    free(copied);
    finish(&f);
}

static void test_hidden_lines(wui_tk_font_session *fonts)
{
    char before[4096] = "", after[4096] = "";
    for (int i = 1; i <= 90; ++i) {
        char line[32];
        snprintf(line, sizeof(line), "line %d\n", i);
        strcat(before, i % 30 ? line : "old\n");
        strcat(after, i % 30 ? line : "new\n");
    }
    struct wsap_diff diff = {0};
    add_file(&diff, "a.txt", "a.txt", before, after);
    struct fixture f;
    start(&f, fonts, WSAP_DIFF_FROM_WORKTREE, true, &diff);
    wsap_editor_view *left = wsap_diff_view_side(f.view, 0), *right = wsap_diff_view_side(f.view, 1);
    char *rows = describe(right);
    assert(strstr(rows, ">|26 unchanged lines") == rows && strstr(rows, "line 33\n>|23 unchanged lines"));
    free(rows);

    /* Clicking opens the lines in place, and the caret goes to the first. */
    press_row(&f.surface, right, 0, false, 0);
    uint32_t line;
    assert(wsap_diff_view_position(f.view, &line) && line == 1);
    rows = describe(right);
    assert(strstr(rows, " 1|line 1\n 2|line 2\n") == rows && strstr(rows, "line 33\n>|23 unchanged lines"));
    free(rows);

    /* Both sides scroll together. */
    render(&f);
    wsap_editor_view_scroll_rows(left, 12);
    assert(left->scroll_y_lines == 12 && right->scroll_y_lines == 12);
    render(&f);
    assert(left->scroll_y_lines == right->scroll_y_lines && left->scroll_y_px == right->scroll_y_px);

    /* A changed file keeps the place, the opened lines, and the closed ones. */
    wsap_editor_view_set_caret(right, 20, 2);
    assert(wsap_diff_view_position(f.view, &line) && line == 21);
    int offset = wsap_editor_view_line_offset(right, 20);
    char *more = malloc(strlen(after) + 64);
    assert(more);
    snprintf(more, strlen(after) + 64, "%sadded at the end\n", after);
    struct wsap_diff next = { .patch_hash = 7 };
    add_file(&next, "a.txt", "a.txt", before, more);
    free(more);
    assert(wsap_diff_view_set_diff(f.view, &next));
    assert(wsap_diff_view_diff(f.view)->patch_hash == 7);
    assert(wsap_diff_view_position(f.view, &line) && line == 21);
    assert(wsap_editor_view_line_offset(right, 20) == offset);
    rows = describe(right);
    assert(strstr(rows, " 1|line 1\n") == rows && strstr(rows, ">|23 unchanged lines"));
    free(rows);

    render(&f);
    press_widget(&f.surface, find_button(wsap_diff_view_widget(f.view), "Show Unchanged Lines"));
    rows = describe(left);
    assert(!strstr(rows, "unchanged") && editor_text_line_count(editor_document_text(left->doc)) == 91);
    free(rows);
    render(&f);
    press_widget(&f.surface, find_button(wsap_diff_view_widget(f.view), "Hide Unchanged Lines"));
    rows = describe(left);
    assert(strstr(rows, ">|26 unchanged lines") == rows);
    free(rows);

    /* A file without changes left says so. */
    struct wsap_diff empty = { .patch_hash = 8 };
    assert(wsap_diff_view_set_diff(f.view, &empty));
    expect_rows(right, "!|No unstaged changes\n");
    uint32_t hunk;
    assert(!wsap_diff_view_current(f.view, &hunk) && !wsap_diff_view_step(f.view, 1));
    render(&f);
    assert(!find_button(wsap_diff_view_widget(f.view), "Stage Hunk"));
    finish(&f);
}

static void test_preview(wui_tk_font_session *fonts)
{
    struct wsap_diff diff = {0};
    add_file(&diff, "abc.py", "abc.py", "one\n", "two\n");
    struct fixture f;
    start(&f, fonts, WSAP_DIFF_PREVIEW, false, &diff);
    wui_tk_widget *root = wsap_diff_view_widget(f.view);
    assert(!find_button(root, "Stage Hunk"));
    assert(!find_button(root, "Stage Lines"));
    assert(!find_button(root, "Discard Hunk"));
    assert(!find_button(root, "Open File"));
    struct wsap_diff_lines selected;
    assert(!wsap_diff_view_selected_lines(f.view, &selected));
    press_row(&f.surface, wsap_diff_view_editor(f.view), 1, false, WUI_TK_UI_MOD_SUPER);
    assert(!f.calls.line && !f.calls.commands);
    press_widget(&f.surface, find_button(root, "Split"));
    render(&f);
    assert(f.calls.layout);
    finish(&f);
}

static void test_commit(wui_tk_font_session *fonts)
{
    struct wsap_diff diff = { .omitted_files = 2 };
    add_file(&diff, "a.txt", "a.txt", "1\n", "one\n");
    add_file(&diff, "old/b.txt", "new/b.txt", "same\n", "same\n");
    add_file(&diff, "c.bin", "c.bin", "", "");
    diff.files[2].omission = WSAP_DIFF_BINARY;
    add_file(&diff, "run.sh", "run.sh", "x\n", "x\n");
    diff.files[3].modes[0] = 0100644;
    diff.files[3].modes[1] = 0100755;
    add_file(&diff, "crlf.txt", "crlf.txt", "a\r\n", "a\n");
    diff.commit = calloc(1, sizeof(*diff.commit));
    assert(diff.commit);
    memset(diff.commit->hash, 'a', 40);
    diff.commit->author = strdup("Test User <test@example.com>");
    diff.commit->date = strdup("2026-01-02 03:04:05 +0000");
    diff.commit->message = strdup("Subject\n\nBody");
    struct fixture f;
    start(&f, fonts, WSAP_DIFF_FROM_COMMIT, false, &diff);
    wsap_editor_view *editor = wsap_diff_view_editor(f.view);
    expect_rows(editor, "#||a.txt  -1  +1\n-1||1\n+|1|one\n"
                        "#||old/b.txt \u2192 new/b.txt  renamed\n!||Renamed without changes\n"
                        "#||c.bin\n!||Binary file\n#||run.sh\n!||File mode changed from 100644 to 100755\n"
                        "#||crlf.txt  -1  +1\n!||Line endings changed from CRLF to LF\n-1||a\n+|1|a\n"
                        "!||2 more changed files are not shown\n");
    assert(!find_button(wsap_diff_view_widget(f.view), "Stage Hunk"));
    assert(!find_button(wsap_diff_view_widget(f.view), "Discard Hunk"));
    assert(!find_button(wsap_diff_view_widget(f.view), "Stage Lines"));
    struct wsap_diff_lines selected;
    assert(!wsap_diff_view_selected_lines(f.view, &selected));

    /* The gutter of a header closes its file. Steps skip closed files. */
    press_row(&f.surface, editor, 0, true, 0);
    char *rows = describe(editor);
    assert(strstr(rows, "#||a.txt  -1  +1\n#||old/b.txt") == rows);
    free(rows);
    uint32_t line;
    assert(wsap_diff_view_step(f.view, 1));
    const struct wsap_diff_file *file = wsap_diff_view_position(f.view, &line);
    assert(file && !strcmp(file->paths[1], "crlf.txt") && line == 1);
    assert(wsap_diff_view_step(f.view, 1) && wsap_diff_view_position(f.view, &line) == file);
    render(&f);
    press_row(&f.surface, editor, 0, true, 0);
    rows = describe(editor);
    assert(strstr(rows, "\n+|1|one\n"));
    free(rows);

    /* A click with the command key opens the file at the line. */
    render(&f);
    press_row(&f.surface, editor, 1, false, WUI_TK_UI_MOD_SUPER);
    assert(!strcmp(f.calls.path, "a.txt") && f.calls.line == 1);
    finish(&f);
}

#ifdef WSAP_HAS_LIBGIT2
static char *read_text(const char *path)
{
    size_t length = 0;
    char *text = editor_file_read_limited(path, 1 << 20, &length, NULL);
    assert(text);
    return text;
}

static void poll_files(wsap_ide *ide)
{
    ide->watch_check_due_ms = 0;
    wsap_ide_poll_io(ide);
}

static void test_repository(wui_tk_font_session *fonts, const char *root)
{
    char repo[PATH_MAX], path[PATH_MAX];
    test_path_join(repo, sizeof(repo), root, "repo");
    test_mkdir_p(repo);
    test_path_join(path, sizeof(path), repo, "a.txt");
    test_git_init(repo);
    test_write_string(path, "1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n11\n12\n");
    test_run_tool(repo, (const char *const[]){ "git", "add", ".", NULL });
    test_run_tool(repo, (const char *const[]){ "git", "commit", "-q", "-m", "First", NULL });
    test_write_string(path, "1\ntwo\n3\n4\n5\n6\n7\n8\n9\n10\neleven\n12\n");

    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;
    ide.session_disabled = true;
    ide.settings.diff_split = true;
    wsap_ide_build_ui(&ide);
    wui_tk_css_sheet sheet = {0};
    assert(wsap_theme_build_css(ide.theme, "sans-serif", 14, &sheet));
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);
    wui_tk_surface_set_sheet(&surface, &sheet);
    assert(wui_tk_surface_set_root(&surface, ide.ui_root));
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(1280, 720));
    wsap_ide_open_folder(&ide, repo);
    wui_tk_scene scene = {0};

    wsap_tab *tab = wsap_ide_open_git_diff(&ide, "a.txt", false);
    assert(tab && tab->diff_view && wsap_ide_active_diff(&ide) == tab);
    assert(tab->editor == wsap_diff_view_editor(tab->diff_view) && wui_tk_widget_has_focus(&tab->editor->widget));
    assert(wsap_ide_open_git_diff(&ide, "a.txt", false) == tab && ide.active_pane->tab_count == 1);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);

    /* A click on the old side moves the commands and Find there. */
    wsap_editor_view *left = wsap_diff_view_side(tab->diff_view, 0);
    press_row(&surface, left, 1, false, 0);
    assert(tab->editor == left && wsap_ide_active_editor(&ide) == left);

    /* Saving has nothing to write, so it must not ask for a file name. */
    assert(!wsap_ide_save_tab(&ide, tab, false) && ide.modal_kind == WSAP_MODAL_NONE);

    /* Staging the first change leaves the second, which becomes current. */
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    press_widget(&surface, find_button(wsap_diff_view_widget(tab->diff_view), "Stage Hunk"));
    const struct wsap_diff *diff = wsap_diff_view_diff(tab->diff_view);
    assert(diff->file_count == 1 && diff->files[0].block_count == 1 && diff->files[0].blocks[0].start[1] == 10);
    wsap_tab *staged = wsap_ide_open_git_diff(&ide, "a.txt", true);
    assert(staged && staged != tab && ide.active_pane->tab_count == 2);
    diff = wsap_diff_view_diff(staged->diff_view);
    assert(diff->file_count == 1 && diff->files[0].block_count == 1 && diff->files[0].blocks[0].start[1] == 1);

    /* The command for the current change works as the button does. */
    assert(wsap_dispatch_action(&ide, WSAP_ACT_GIT_TOGGLE_STAGED, NULL));
    assert(!wsap_diff_view_diff(staged->diff_view)->file_count);
    assert(wsap_ide_open_git_diff(&ide, "a.txt", false) == tab);
    assert(wsap_diff_view_diff(tab->diff_view)->files[0].block_count == 2);

    /* An edit by another program shows up without any action. */
    test_write_string(path, "1\ntwo\n3\n4\n5\n6\n7\n8\n9\n10\neleven\ntwelve\n");
    poll_files(&ide);
    diff = wsap_diff_view_diff(tab->diff_view);
    assert(diff->files[0].block_count == 2 && diff->files[0].blocks[1].count[1] == 2);

    /* So does one to the index. */
    test_run_tool(repo, (const char *const[]){ "git", "add", "a.txt", NULL });
    poll_files(&ide);
    assert(!wsap_diff_view_diff(tab->diff_view)->file_count);
    test_run_tool(repo, (const char *const[]){ "git", "reset", "-q", NULL });
    poll_files(&ide);
    assert(wsap_diff_view_diff(tab->diff_view)->file_count == 1);

    /* On the two-line replacement, a reverse selection ending at column
     * zero stages only its first row. It must not fall back to the hunk. */
    wsap_editor_view *right = wsap_diff_view_side(tab->diff_view, 1);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    uint32_t count = editor_text_line_count(editor_document_text(right->doc));
    struct editor_line row;
    const struct editor_text *lines = editor_document_text(right->doc);
    assert(editor_text_line(lines, count - 1, &row));
    uint32_t last = row.length ? count - 1 : count - 2;
    press_row(&surface, right, last - 1, false, 0);
    struct editor_line first, end;
    assert(editor_text_line(lines, last - 1, &first) && editor_text_line(lines, last, &end));
    wsap_cursors_set(&right->cursors, end.start, first.start);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    press_widget(&surface, find_button(wsap_diff_view_widget(tab->diff_view), "Stage Lines"));
    assert(wsap_ide_open_git_diff(&ide, "a.txt", true) == staged);
    diff = wsap_diff_view_diff(staged->diff_view);
    assert(diff->file_count == 1 && diff->additions == 1 && diff->deletions == 1);
    assert(!strcmp(diff->files->sides[1].text, "1\n2\n3\n4\n5\n6\n7\n8\n9\n10\neleven\n12\n"));
    assert(wsap_dispatch_action(&ide, WSAP_ACT_GIT_UNSTAGE_RANGE, NULL));
    assert(!wsap_diff_view_diff(staged->diff_view)->file_count);
    assert(wsap_ide_open_git_diff(&ide, "a.txt", false) == tab);
    wsap_diff_view_set_split(tab->diff_view, false);
    wsap_editor_view_set_caret(tab->editor, 0, 0);
    assert(wsap_dispatch_action(&ide, WSAP_ACT_GIT_STAGE_RANGE, NULL));
    assert(strstr(ide.toast_text, "changed lines"));
    wsap_editor_view_set_caret(tab->editor, 2, 0);
    assert(wsap_dispatch_action(&ide, WSAP_ACT_GIT_STAGE_RANGE, NULL));
    assert(wsap_ide_open_git_diff(&ide, "a.txt", true) == staged);
    diff = wsap_diff_view_diff(staged->diff_view);
    assert(diff->file_count == 1 && diff->additions == 1 && !diff->deletions);
    assert(!strcmp(diff->files->sides[1].text, "1\n2\ntwo\n3\n4\n5\n6\n7\n8\n9\n10\n11\n12\n"));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    press_widget(&surface, find_button(wsap_diff_view_widget(staged->diff_view), "Unstage Lines"));
    assert(!wsap_diff_view_diff(staged->diff_view)->file_count);
    assert(wsap_ide_open_git_diff(&ide, "a.txt", false) == tab);
    wsap_diff_view_set_split(tab->diff_view, true);

    /* A save between selection and button release invalidates the displayed lines. */
    wsap_editor_view_set_caret(tab->editor, 1, 0);
    test_write_string(path, "1\nTWO\n3\n4\n5\n6\n7\n8\n9\n10\neleven\ntwelve\n");
    assert(wsap_dispatch_action(&ide, WSAP_ACT_GIT_STAGE_RANGE, NULL));
    assert(strstr(ide.toast_text, "Review the diff again"));
    assert(!wsap_diff_view_diff(staged->diff_view)->file_count);
    test_write_string(path, "1\ntwo\n3\n4\n5\n6\n7\n8\n9\n10\neleven\ntwelve\n");
    poll_files(&ide);

    /* Discarding asks first, then restores only the current change. */
    wsap_editor_view_set_caret(tab->editor, 0, 0);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    press_widget(&surface, find_button(wsap_diff_view_widget(tab->diff_view), "Discard Hunk"));
    assert(ide.modal_kind != WSAP_MODAL_NONE);
    char *text = read_text(path);
    assert(strstr(text, "two\n"));
    free(text);
    assert(wsap_modals_confirm(&ide, false));
    text = read_text(path);
    assert(!strcmp(text, "1\n2\n3\n4\n5\n6\n7\n8\n9\n10\neleven\ntwelve\n"));
    free(text);
    assert(wsap_diff_view_diff(tab->diff_view)->files[0].block_count == 1);

    /* Open File goes to the line of the change. */
    assert(wsap_diff_view_step(tab->diff_view, 1));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    press_widget(&surface, find_button(wsap_diff_view_widget(tab->diff_view), "Open File"));
    wsap_tab *file = wsap_ide_active_tab(&ide);
    assert(file && file->kind == WSAP_ITEM_EDITOR && !strcmp(file->path, path));
    uint32_t line;
    editor_text_locate(editor_document_text(file->editor->doc), wsap_editor_view_caret_offset(file->editor), &line, NULL);
    assert(line == 10);

    /* Closing from within the editor of the tab is safe. */
    wsap_ide_open_git_diff(&ide, "a.txt", false);
    ide.settings.vim_mode = true;
    wsap_ide_sync_settings(&ide);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    size_t tabs = ide.active_pane->tab_count;
    const char *keys = "ggj:wq";
    for (; *keys; ++keys) {
        char typed[2] = { *keys, '\0' };
        wui_tk_ui_event event = wui_tk_ui_event_text(typed, 1, time_ms += 10);
        wui_tk_surface_dispatch(&surface, &event);
        const wsap_editor_view *editor = wsap_ide_active_editor(&ide);
        editor_text_locate(editor_document_text(editor->doc), wsap_editor_view_caret_offset(editor), &line, NULL);
        assert(*keys != 'j' || line == 1);
    }
    wui_tk_ui_event enter = wui_tk_ui_event_key((wui_tk_key_event){
        .key = WUI_TK_UI_KEY_ENTER, .pressed = true, .action = WUI_TK_UI_KEY_PRESS }, time_ms += 10);
    wui_tk_surface_dispatch(&surface, &enter);
    assert(ide.active_pane->tab_count == tabs - 1 && ide.modal_kind == WSAP_MODAL_NONE);

    wui_tk_scene_destroy(&scene);
    assert(wui_tk_surface_finish(&surface));
    wsap_ide_destroy(&ide);
    wui_tk_css_sheet_destroy(&sheet);
}
#endif

static void test_defensive_edges(wui_tk_font_session *fonts)
{
    /* Setting a theme before any diff is loaded must not index empty rows. */
    const struct wsap_diff_view_host host = {0};
    wsap_icon_cache *icons = wsap_icon_cache_create();
    struct wsap_diff_view *empty_view =
        wsap_diff_view_create(WSAP_DIFF_FROM_INDEX, false, &host, wsap_theme_at(0), fonts, icons, 14);
    assert(empty_view);
    wsap_diff_view_set_theme(empty_view, wsap_theme_at(0));

    /* Stepping with a zero line height must not divide by zero. */
    struct wsap_diff conflicted = {0};
    add_file(&conflicted, "c.txt", "c.txt", "a\n", "b\n");
    conflicted.files[0].status = WSAP_DIFF_FILE_CONFLICTED;
    assert(wsap_diff_view_set_diff(empty_view, &conflicted));
    wsap_editor_view *ed = wsap_diff_view_editor(empty_view);
    int saved_lh = ed->line_h;
    ed->line_h = 0;
    assert(wsap_diff_view_step(empty_view, 1));
    ed->line_h = saved_lh;
    uint32_t hunk = 0;
    assert(wsap_diff_view_current(empty_view, &hunk) && hunk == WSAP_DIFF_NONE);

    /* Unterminated heading lines <= 160 bytes must not read past side->text. */
    const char heading[] = "void foo()\n1\n2\n3\n4\n5\n6\n7\n8\n9\n10\nend";
    char *exact_old = malloc(sizeof(heading) - 1);
    char *exact_new = malloc(sizeof(heading) - 1);
    assert(exact_old && exact_new);
    memcpy(exact_old, heading, sizeof(heading) - 1);
    memcpy(exact_new, heading, sizeof(heading) - 1);
    exact_old[sizeof(heading) - 2] = 'D';
    struct wsap_diff exact_diff = {0};
    exact_diff.files = calloc(1, sizeof(*exact_diff.files));
    assert(exact_diff.files);
    exact_diff.file_count = 1;
    exact_diff.files[0].paths[0] = strdup("u.c");
    exact_diff.files[0].paths[1] = strdup("u.c");
    assert(wsap_diff_side_set(&exact_diff.files[0].sides[0], exact_old, sizeof(heading) - 1));
    assert(wsap_diff_side_set(&exact_diff.files[0].sides[1], exact_new, sizeof(heading) - 1));
    assert(wsap_diff_file_compare(&exact_diff.files[0]));
    assert(wsap_diff_view_set_diff(empty_view, &exact_diff));
    wsap_diff_view_destroy(empty_view);
    wsap_icon_cache_destroy(icons);

    /* Change preview handles NULL row text and clamps extreme tab_size values. */
    struct wsap_change_preview preview = {0};
    assert(!wsap_change_preview_add_row(&preview, WSAP_ROW_NOTE, NULL));
    assert(preview.count == 0);
    assert(wsap_change_preview_add_file(&preview, "t.c", strdup("\ta\n"), 3, strdup("\tb\n"), 3,
                                        WSAP_LANG_C, UINT32_MAX));
    assert(preview.count > 0);
    wsap_change_preview_clear(&preview);

    /* Review helpers accept NULL safely. */
    wsap_review_finish(NULL, true);
    wsap_review_move(NULL, 1, 0);
    assert(!wsap_review_open(NULL, "T", "M", "OK", (struct wsap_review_source){0}));
}

int main(void)
{
    wui_tk_font_session *fonts = NULL;
    assert(wui_tk_font_new_session(&fonts) == WUI_TK_OK);
    wui_tk_font_begin_frame(fonts, 1.0f);
    test_layouts(fonts);
    test_hidden_lines(fonts);
    test_commit(fonts);
    test_preview(fonts);
    test_defensive_edges(fonts);
#ifdef WSAP_HAS_LIBGIT2
    char root[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "wsap-diff-view");
    test_env_isolate(root);
    test_repository(fonts, root);
    test_temp_dir_remove(root);
#endif
    wui_tk_font_done_session(fonts);
    puts("ui_diff_view_test: PASS");
    return 0;
}
