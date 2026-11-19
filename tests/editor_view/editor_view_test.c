#define _GNU_SOURCE
#include <assert.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "app/app.h"
#include "editor/annotations.h"
#include "editor/document.h"
#include "editor/position.h"
#include "editor_view/editor_view.h"
#include "ui/debug.h"
#include "ui/event.h"
#include "ui/widget_ops.h"
#include "ui/surface.h"
#include "ui/text_break.h"
#include "ui/ui.h"
#include "ui/widget_ops.h"

/* The widget tests of the editor view. They drive the public API and the
 * public events, and they read the scene or the documented stats. */

struct fixture {
    struct ui_surface surface;
    struct ui_editor_view view;
    struct ui_scene scene;
    struct css_sheet sheet;
    char *copied;
    int paste_requests;
};

static void expect_view_text(struct fixture *f, const char *expected);

static void request_paste(void *userdata)
{
    struct fixture *f = userdata;
    f->paste_requests++;
}

static void copy_text(void *userdata, const char *text)
{
    struct fixture *f = userdata;
    free(f->copied);
    f->copied = strdup(text);
    assert(f->copied);
}

static void init_scale(struct fixture *f, struct vector2i size, float dpi)
{
    *f = (struct fixture){0};
    const struct ui_surface_host host = {
        .copy_text = copy_text,
        .paste_text = request_paste,
    };
    ui_surface_init(&f->surface, &host, f);
    ui_surface_set_scale(&f->surface, (struct css_scale_context){
        .dpi_scale = dpi, .cell_w = 8 * dpi, .cell_h = 16 * dpi,
    });
    ui_editor_view_init(&f->view);
    ui_surface_set_root(&f->surface, ui_editor_view_widget(&f->view));
    ui_surface_resize(&f->surface, size);
}

static void init(struct fixture *f, struct vector2i size)
{
    init_scale(f, size, 1);
}

static void destroy(struct fixture *f)
{
    ui_editor_view_clear(&f->view);
    ui_scene_destroy(&f->scene);
    ui_surface_destroy(&f->surface);
    free(f->copied);
}

static void paint(struct fixture *f)
{
    ui_scene_destroy(&f->scene);
    ui_scene_init(&f->scene);
    struct ui_paint_context paint = { .scene = &f->scene,
                                      .size = f->view.widget.bounds.size };
    f->view.widget.ops->paint(&f->view.widget, &paint);
}

static void key_action(struct fixture *f, enum ui_key key, unsigned mods,
                       enum ui_key_action action)
{
    ui_widget_event(&f->view.widget, &(struct ui_event){
        .kind = UI_EVENT_KEY,
        .time_ms = 1,
        .data.key = { .key = key, .mods = mods, .action = action,
                      .edit_unit = ui_edit_unit_for_mods(
                          mods, UI_EDIT_BINDINGS_DEFAULT) },
    });
}

static void key(struct fixture *f, enum ui_key key, unsigned mods)
{
    key_action(f, key, mods, UI_KEY_PRESS);
}

static void text(struct fixture *f, const char *bytes)
{
    ui_widget_event(&f->view.widget, &(struct ui_event){
        .kind = UI_EVENT_TEXT,
        .time_ms = 1,
        .data.text = { .data = bytes, .len = strlen(bytes) },
    });
}

/* Dispatches an edit command, such as undo or redo. */
static void command_action(struct fixture *f, enum ui_edit_command edit,
                           enum ui_key_action action)
{
    ui_widget_event(&f->view.widget, &(struct ui_event){
        .kind = UI_EVENT_KEY,
        .time_ms = 1,
        .data.key = { .key = UI_KEY_CHAR, .edit_command = edit,
                      .action = action },
    });
}

static void command(struct fixture *f, enum ui_edit_command edit)
{
    command_action(f, edit, UI_KEY_PRESS);
}

static void press(struct fixture *f, struct vector2i pos)
{
    ui_widget_event(&f->view.widget, &(struct ui_event){
        .kind = UI_EVENT_POINTER,
        .time_ms = 1,
        .data.pointer = { .kind = UI_POINTER_PRESS, .pos = pos, .button = 0 },
    });
}

/* Builds a document with `lines` numbered lines. */
static char *numbered_document(int lines, size_t *length)
{
    size_t cap = (size_t)lines * 32 + 1;
    char *text_bytes = malloc(cap);
    assert(text_bytes);
    size_t off = 0;
    for (int i = 0; i < lines; i++)
        off += (size_t)snprintf(text_bytes + off, cap - off,
                                "line %d of the document\n", i);
    *length = off;
    return text_bytes;
}

static void test_open_10k_lines(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    size_t length = 0;
    char *bytes = numbered_document(10000, &length);
    assert(ui_editor_view_set_text(&f.view, bytes, length));
    free(bytes);
    assert(editor_text_line_count(editor_document_text(
               ui_editor_view_document(&f.view))) == 10001);
    paint(&f);
    /* The view shows the top of the document and paints only its rows. */
    assert(ui_editor_view_first_line(&f.view) == 0);
    struct ui_editor_paint_stats stats = ui_editor_view_paint_stats(&f.view);
    assert(stats.rows_painted > 0);
    assert(stats.rows_painted < 30);
    assert(f.scene.n_ops > 0);
    destroy(&f);
    puts("ok open 10k lines");
}

static void test_scroll_to_end(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    size_t length = 0;
    char *bytes = numbered_document(10000, &length);
    assert(ui_editor_view_set_text(&f.view, bytes, length));
    free(bytes);
    paint(&f);
    ui_editor_view_scroll_to_line(&f.view, 10000);
    paint(&f);
    assert(ui_editor_view_first_line(&f.view) == 10000);
    /* The last line holds the caret band and the text. */
    struct ui_editor_paint_stats stats = ui_editor_view_paint_stats(&f.view);
    assert(stats.rows_painted >= 1);
    assert(ui_editor_view_line_height(&f.view, 10000) == 16);
    destroy(&f);
    puts("ok scroll to end");
}

static void test_one_row_repaint(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view,
        "first line\nsecond line\nthird line\nfourth line\n", 44));
    paint(&f);
    int painted = ui_editor_view_paint_stats(&f.view).rows_painted;
    assert(painted == 4);
    /* Edit one line. Only its row rebuilds its spans. */
    uint64_t offset = 11; /* The start of "second". */
    assert(ui_editor_view_replace(&f.view, offset, 0, "new ", 4));
    assert(ui_editor_view_replace(&f.view, offset, 0, "", 0));
    paint(&f);
    struct ui_editor_paint_stats stats = ui_editor_view_paint_stats(&f.view);
    assert(stats.rows_painted == painted);
    assert(stats.rows_rebuilt == 1);
    destroy(&f);
    puts("ok one row repaint");
}

static void test_fold_hides_range(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view,
        "header\nbody one\nbody two\nfooter\n", 33));
    assert(editor_text_line_count(editor_document_text(
               ui_editor_view_document(&f.view))) == 5);
    assert(ui_editor_view_visible_line_count(&f.view) == 5);
    struct editor_folds *folds = editor_folds_create();
    assert(folds);
    assert(editor_folds_add(folds, 0, 2, "header"));
    assert(ui_editor_view_set_folds(&f.view, folds));
    editor_folds_destroy(folds);
    assert(ui_editor_view_visible_line_count(&f.view) == 3);
    assert(ui_editor_view_line_hidden(&f.view, 1));
    assert(ui_editor_view_line_hidden(&f.view, 2));
    assert(!ui_editor_view_line_hidden(&f.view, 0));
    assert(ui_editor_view_line_height(&f.view, 1) == 0);
    paint(&f);
    /* The gutter shows the fold marker. The fold toggles it again. */
    assert(ui_editor_view_toggle_fold(&f.view, 0));
    assert(!ui_editor_view_line_hidden(&f.view, 1));
    assert(ui_editor_view_visible_line_count(&f.view) == 5);
    destroy(&f);
    puts("ok fold hides range");
}

static void test_gutter_mark(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view, "one\ntwo\nthree", 13));
    ui_editor_view_set_mark(&f.view, 1, UI_EDITOR_MARK_BREAKPOINT);
    assert(ui_editor_view_mark(&f.view, 1) == UI_EDITOR_MARK_BREAKPOINT);
    assert(ui_editor_view_mark(&f.view, 0) == UI_EDITOR_MARK_NONE);
    struct ui_debug_parts parts = {0};
    ui_debug_collect_parts(&f.view.widget, &parts);
    bool found = false;
    for (int i = 0; i < parts.n; i++)
        if (!strcmp(parts.items[i].name, "gutter-mark") &&
            parts.items[i].index == 1)
            found = true;
    assert(found);
    ui_debug_parts_free(&parts);
    /* A press on the mark cell toggles the breakpoint off. */
    struct rect2i content = f.view.widget.bounds;
    press(&f, (struct vector2i){ .x = content.x + 2, .y = content.y + 16 + 4 });
    assert(ui_editor_view_mark(&f.view, 1) == UI_EDITOR_MARK_NONE);
    destroy(&f);
    puts("ok gutter mark");
}

static void test_caret_wide_char(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    /* U+4E16 is one code point in two cells. */
    assert(ui_editor_view_set_text(&f.view, "a\xE4\xB8\x96" "b", 5));
    assert(ui_editor_view_set_caret(&f.view, (struct editor_position){0, 0}));
    assert(ui_editor_view_caret_offset(&f.view) == 0);
    key(&f, UI_KEY_RIGHT, 0);
    assert(ui_editor_view_caret_offset(&f.view) == 1);
    assert(ui_editor_view_caret(&f.view).character == 1);
    key(&f, UI_KEY_RIGHT, 0);
    /* One press crosses the whole wide character. */
    assert(ui_editor_view_caret_offset(&f.view) == 4);
    assert(ui_editor_view_caret(&f.view).character == 2);
    key(&f, UI_KEY_RIGHT, 0);
    assert(ui_editor_view_caret_offset(&f.view) == 5);
    key(&f, UI_KEY_LEFT, 0);
    assert(ui_editor_view_caret_offset(&f.view) == 4);
    destroy(&f);
    puts("ok caret wide char");
}

static void test_selection_spans_lines(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view, "alpha\nbravo\ncharlie\n", 20));
    assert(ui_editor_view_set_caret(&f.view, (struct editor_position){2, 3}));
    assert(ui_editor_view_select(&f.view, 2));
    uint64_t start = 0, end = 0;
    assert(ui_editor_view_selection(&f.view, &start, &end));
    assert(start == 2 && end == 15);
    struct rect2i rects[8];
    size_t count = ui_editor_view_selection_rects(&f.view, rects,
                                                  sizeof(rects) / sizeof(*rects));
    assert(count == 3);
    assert(rects[0].y < rects[1].y && rects[1].y < rects[2].y);
    /* The first rectangle starts at the selection start cell. */
    assert(rects[0].x > f.view.widget.bounds.x);
    destroy(&f);
    puts("ok selection spans lines");
}

static void test_wrap_and_inlay_height(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 120, .y = 320 });
    /* 40 cells do not fit the 120 px wide view, so the row wraps. */
    assert(ui_editor_view_set_text(&f.view,
        "0123456789012345678901234567890123456789\nshort\n", 44));
    int plain = ui_editor_view_line_rows(&f.view, 0);
    assert(plain == 1);
    ui_editor_view_set_wrap(&f.view, true);
    assert(ui_editor_view_wrap(&f.view));
    assert(ui_editor_view_line_rows(&f.view, 0) > 1);
    assert(ui_editor_view_line_height(&f.view, 0) >
           ui_editor_view_line_height(&f.view, 1));
    /* An inline hint and a code lens band add height. */
    int before = ui_editor_view_line_height(&f.view, 1);
    assert(ui_editor_view_add_inlay(&f.view, 1, "hint",
                                    UI_EDITOR_INLAY_INLINE));
    assert(ui_editor_view_add_inlay(&f.view, 1, "3 references",
                                    UI_EDITOR_INLAY_ABOVE));
    assert(ui_editor_view_line_height(&f.view, 1) == before + 32);
    destroy(&f);
    puts("ok wrap and inlay height");
}

static void test_sticky_header_and_ticks(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 160 });
    size_t length = 0;
    char *bytes = numbered_document(200, &length);
    assert(ui_editor_view_set_text(&f.view, bytes, length));
    free(bytes);
    assert(ui_editor_view_add_fold(&f.view, 0, 50, "block"));
    assert(ui_editor_view_add_fold(&f.view, 20, 30, "inner"));
    assert(ui_editor_view_toggle_fold(&f.view, 0));
    assert(ui_editor_view_toggle_fold(&f.view, 20));
    paint(&f);
    ui_editor_view_scroll_to_line(&f.view, 25);
    paint(&f);
    uint32_t line = UINT32_MAX;
    assert(ui_editor_view_sticky_line(&f.view, &line));
    /* The innermost range holds the header of line 20. */
    assert(line == 20);
    ui_editor_view_scroll_to_line(&f.view, 40);
    paint(&f);
    assert(ui_editor_view_sticky_line(&f.view, &line));
    assert(line == 0);
    uint32_t matches[] = { 10, 100, 190 };
    assert(ui_editor_view_set_matches(&f.view, matches, 3));
    paint(&f);
    destroy(&f);
    puts("ok sticky header and ticks");
}

static void test_preedit(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view, "text", 4));
    ui_editor_view_set_preedit(&f.view, "ka", 2);
    size_t length = 0;
    assert(!strcmp(ui_editor_view_preedit(&f.view, &length), "ka"));
    assert(length == 2);
    paint(&f);
    ui_editor_view_set_preedit(&f.view, NULL, 0);
    assert(ui_editor_view_preedit(&f.view, &length)[0] == '\0');
    assert(length == 0);
    destroy(&f);
    puts("ok preedit");
}

static void test_edit_typing(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view, "one\ntwo", 7));
    assert(ui_editor_view_set_caret(&f.view, (struct editor_position){0, 3}));
    text(&f, "!");
    assert(editor_text_length(editor_document_text(
               ui_editor_view_document(&f.view))) == 8);
    key(&f, UI_KEY_ENTER, 0);
    assert(ui_editor_view_caret(&f.view).line == 1);
    key(&f, UI_KEY_BACKSPACE, 0);
    assert(ui_editor_view_caret(&f.view).line == 0);
    text(&f, "x");
    assert(ui_editor_view_selection(&f.view, NULL, NULL) == false);
    destroy(&f);
    puts("ok typing");
}

/* A held key repeats edits. Three Backspace events (one press and two
 * repeats) delete three characters. The run is one undo group. Undo and redo
 * stay press-only. */
static void test_key_repeat_edits(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view, "abcdef", 6));
    assert(ui_editor_view_set_caret(&f.view, (struct editor_position){0, 6}));
    key(&f, UI_KEY_BACKSPACE, 0);
    key_action(&f, UI_KEY_BACKSPACE, 0, UI_KEY_REPEAT);
    key_action(&f, UI_KEY_BACKSPACE, 0, UI_KEY_REPEAT);
    expect_view_text(&f, "abc");

    /* A repeat must not run the history. */
    command_action(&f, UI_EDIT_UNDO, UI_KEY_REPEAT);
    expect_view_text(&f, "abc");
    command(&f, UI_EDIT_UNDO);
    expect_view_text(&f, "abcdef");
    command_action(&f, UI_EDIT_REDO, UI_KEY_REPEAT);
    expect_view_text(&f, "abcdef");
    command(&f, UI_EDIT_REDO);
    expect_view_text(&f, "abc");
    destroy(&f);
    puts("ok key repeat edits");
}

/* A Backspace run over a multi-byte character and a CRLF pair is one undo
 * group. One undo gives the original text and puts the caret after it. */
static void test_backspace_run_undo(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    /* The text is a, e acute, a space, b, x. */
    assert(ui_editor_view_set_text(&f.view, "a\xC3\xA9 bx", 6));
    assert(ui_editor_view_set_caret(&f.view, (struct editor_position){0, 4}));
    key(&f, UI_KEY_BACKSPACE, 0);
    key_action(&f, UI_KEY_BACKSPACE, 0, UI_KEY_REPEAT);
    key_action(&f, UI_KEY_BACKSPACE, 0, UI_KEY_REPEAT);
    expect_view_text(&f, "ax");
    command(&f, UI_EDIT_UNDO);
    expect_view_text(&f, "a\xC3\xA9 bx");
    assert(ui_editor_view_caret_offset(&f.view) == 5);
    destroy(&f);

    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view, "ab\r\ncd", 6));
    assert(ui_editor_view_set_caret(&f.view, (struct editor_position){1, 2}));
    for (int i = 0; i < 4; i++)
        key(&f, UI_KEY_BACKSPACE, 0);
    expect_view_text(&f, "a");
    command(&f, UI_EDIT_UNDO);
    expect_view_text(&f, "ab\r\ncd");
    assert(ui_editor_view_caret_offset(&f.view) == 6);
    command(&f, UI_EDIT_REDO);
    expect_view_text(&f, "a");
    destroy(&f);
    puts("ok backspace run undo");
}

/* A Backspace run and a Delete run are two undo groups, even when they meet
 * at one caret position. */
static void test_backspace_and_delete_runs_split(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view, "abcdef", 6));
    assert(ui_editor_view_set_caret(&f.view, (struct editor_position){0, 3}));
    key(&f, UI_KEY_BACKSPACE, 0);
    key(&f, UI_KEY_BACKSPACE, 0);
    expect_view_text(&f, "adef");
    key(&f, UI_KEY_DELETE, 0);
    key_action(&f, UI_KEY_DELETE, 0, UI_KEY_REPEAT);
    expect_view_text(&f, "af");
    command(&f, UI_EDIT_UNDO);
    expect_view_text(&f, "adef");
    command(&f, UI_EDIT_UNDO);
    expect_view_text(&f, "abcdef");
    destroy(&f);
    puts("ok backspace and delete runs split");
}

/* Typing after a delete run starts a new undo group. */
static void test_typing_after_delete_splits(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view, "abc", 3));
    assert(ui_editor_view_set_caret(&f.view, (struct editor_position){0, 3}));
    key(&f, UI_KEY_BACKSPACE, 0);
    key(&f, UI_KEY_BACKSPACE, 0);
    text(&f, "x");
    text(&f, "y");
    expect_view_text(&f, "axy");
    command(&f, UI_EDIT_UNDO);
    expect_view_text(&f, "a");
    command(&f, UI_EDIT_UNDO);
    expect_view_text(&f, "abc");
    destroy(&f);
    puts("ok typing after delete splits");
}

/* A caret move ends an undo group. Typing at the same place after the move
 * starts a new group. */
static void test_caret_move_splits_undo(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view, "", 0));
    text(&f, "a");
    text(&f, "b");
    key(&f, UI_KEY_LEFT, 0);
    key(&f, UI_KEY_RIGHT, 0);
    text(&f, "c");
    expect_view_text(&f, "abc");
    command(&f, UI_EDIT_UNDO);
    expect_view_text(&f, "ab");
    command(&f, UI_EDIT_UNDO);
    expect_view_text(&f, "");
    destroy(&f);

    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view, "abcd", 4));
    assert(ui_editor_view_set_caret(&f.view, (struct editor_position){0, 4}));
    key(&f, UI_KEY_BACKSPACE, 0);
    key(&f, UI_KEY_LEFT, 0);
    key(&f, UI_KEY_RIGHT, 0);
    key(&f, UI_KEY_BACKSPACE, 0);
    expect_view_text(&f, "ab");
    command(&f, UI_EDIT_UNDO);
    expect_view_text(&f, "abc");
    destroy(&f);
    puts("ok caret move splits undo");
}

/* Ctrl+Home and Ctrl+End go to the start and the end of the text. With Shift
 * they extend the selection. */
static void test_ctrl_home_end(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view, "left\nsecond\n", 12));
    assert(ui_editor_view_set_caret(&f.view, (struct editor_position){1, 6}));
    key(&f, UI_KEY_HOME, UI_MOD_CTRL);
    assert(ui_editor_view_caret_offset(&f.view) == 0);
    key(&f, UI_KEY_END, UI_MOD_CTRL);
    assert(ui_editor_view_caret_offset(&f.view) == 12);
    assert(!ui_editor_view_selection(&f.view, NULL, NULL));

    assert(ui_editor_view_set_caret(&f.view, (struct editor_position){0, 2}));
    key(&f, UI_KEY_END, UI_MOD_CTRL | UI_MOD_SHIFT);
    uint64_t start = 0, end = 0;
    assert(ui_editor_view_selection(&f.view, &start, &end));
    assert(start == 2 && end == 12);
    key(&f, UI_KEY_HOME, UI_MOD_CTRL | UI_MOD_SHIFT);
    assert(ui_editor_view_selection(&f.view, &start, &end));
    assert(start == 0 && end == 2);
    assert(ui_editor_view_caret_offset(&f.view) == 0);

    /* Without Ctrl, Home and End stay on the caret line. */
    assert(ui_editor_view_set_caret(&f.view, (struct editor_position){1, 2}));
    key(&f, UI_KEY_END, 0);
    assert(ui_editor_view_caret_offset(&f.view) == 11);
    key(&f, UI_KEY_HOME, 0);
    assert(ui_editor_view_caret_offset(&f.view) == 5);
    destroy(&f);
    puts("ok ctrl home end");
}

struct cluster_check {
    size_t offset;
    bool edge;
};

static bool cluster_edge_cb(size_t start, size_t end, void *userdata)
{
    struct cluster_check *check = userdata;
    if (check->offset == start || check->offset == end)
        check->edge = true;
    return !check->edge && end < check->offset;
}

/* Returns true when `offset` is on a character edge of `text`. */
static bool on_cluster_edge(const char *text, size_t length, size_t offset)
{
    struct cluster_check check = { .offset = offset, .edge = offset == 0 };
    ui_text_each_grapheme(text, length, cluster_edge_cb, &check);
    return check.edge;
}

/* Presses Ctrl and `key` for each stop of `offsets`. It checks each caret
 * offset, and that each stop is on a character edge of the text. */
static void expect_word_stops(struct fixture *f, const char *text,
                              enum ui_key key, const uint64_t *offsets,
                              size_t count)
{
    size_t length = strlen(text);
    for (size_t i = 0; i < count; i++) {
        key_action(f, key, UI_MOD_CTRL, UI_KEY_PRESS);
        uint64_t caret = ui_editor_view_caret_offset(&f->view);
        assert(caret == offsets[i]);
        assert(on_cluster_edge(text, length, (size_t)caret));
    }
}

/* Sets `text`, puts the caret at the start, and checks the word stops to the
 * right and back to the left. */
static void check_word_stops(const char *text, const uint64_t *right,
                             size_t right_count, const uint64_t *left,
                             size_t left_count)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view, text, strlen(text)));
    assert(ui_editor_view_set_caret(&f.view, (struct editor_position){0, 0}));
    expect_word_stops(&f, text, UI_KEY_RIGHT, right, right_count);
    expect_word_stops(&f, text, UI_KEY_LEFT, left, left_count);
    destroy(&f);
}

/* Ctrl+Left and Ctrl+Right move by word, with the word breaks of the UI text
 * layer. Right goes to the start of the next word, and left goes to the start
 * of the previous word. A stop is never inside a character, so a keycap, an
 * emoji with a variation selector, and a combining mark stay whole. */
static void test_ctrl_word_moves(void)
{
    const uint64_t ascii_right[] = { 9, 17, 20, 20 };
    const uint64_t ascii_left[] = { 17, 9, 0, 0 };
    check_word_stops("foo_bar  baz.qux(1);", ascii_right, 4, ascii_left, 4);

    /* c cedilla, e acute, an underscore, 1, a space, three CJK ideographs,
     * !, and x. A word counts characters, not bytes. */
    const uint64_t utf8_right[] = { 7, 10, 13, 17, 18 };
    const uint64_t utf8_left[] = { 17, 13, 10, 7, 0 };
    check_word_stops("\xC3\xA7\xC3\xA9_1 "
                     "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E!x",
                     utf8_right, 5, utf8_left, 5);

    /* a, the keycap #, U+FE0F, U+20E3, a double exclamation mark with U+FE0F,
     * b, the copyright sign with U+FE0F, and c. */
    const uint64_t emoji_right[] = { 17, 25, 26 };
    const uint64_t emoji_left[] = { 25, 17, 0 };
    check_word_stops("a #\xEF\xB8\x8F\xE2\x83\xA3 \xE2\x80\xBC\xEF\xB8\x8F b "
                     "\xC2\xA9\xEF\xB8\x8F c",
                     emoji_right, 3, emoji_left, 3);

    /* "cafe" with a combining acute accent (Mn), and ! with a combining
     * enclosing circle (Me). */
    const uint64_t mark_right[] = { 7, 13, 14 };
    const uint64_t mark_left[] = { 13, 7, 0 };
    check_word_stops("cafe\xCC\x81 x!\xE2\x83\x9D y",
                     mark_right, 3, mark_left, 3);

    /* A line break is one stop. The caret never lands between CR and LF. */
    const uint64_t crlf_right[] = { 4, 6, 8 };
    const uint64_t crlf_left[] = { 6, 4, 0 };
    check_word_stops("ab  \r\ncd", crlf_right, 3, crlf_left, 3);

    /* Shift extends the selection by a word. */
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view, "foo bar", 7));
    assert(ui_editor_view_set_caret(&f.view, (struct editor_position){0, 0}));
    key(&f, UI_KEY_RIGHT, UI_MOD_CTRL | UI_MOD_SHIFT);
    uint64_t start = 0, end = 0;
    assert(ui_editor_view_selection(&f.view, &start, &end));
    assert(start == 0 && end == 4);
    destroy(&f);
    puts("ok ctrl word moves");
}

static double elapsed_ms(struct timespec start, struct timespec end)
{
    return (double)(end.tv_sec - start.tv_sec) * 1e3 +
           (double)(end.tv_nsec - start.tv_nsec) / 1e6;
}

/* Runs Ctrl+Left, Ctrl+Right, Left, and Right `moves` times each from the
 * end of a line of `length` bytes, and checks each stop. The line holds words
 * of seven letters, each with a space after it. Returns the shortest time of
 * one move in several rounds, in milliseconds. */
static double line_move_ms(size_t length, int moves)
{
    char *line = malloc(length);
    assert(line);
    for (size_t i = 0; i < length; i++)
        line[i] = i % 8 == 7 ? ' ' : (char)('a' + i % 7);
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view, line, length));
    free(line);
    double best = 0;
    for (int round = 0; round < 5; round++) {
        key(&f, UI_KEY_END, UI_MOD_CTRL);
        assert(ui_editor_view_caret_offset(&f.view) == length);
        struct timespec start, end;
        clock_gettime(CLOCK_MONOTONIC, &start);
        for (int i = 1; i <= moves; i++) {
            key(&f, UI_KEY_LEFT, UI_MOD_CTRL);
            assert(ui_editor_view_caret_offset(&f.view) ==
                   (uint64_t)length - 8u * (uint64_t)i);
        }
        for (int i = moves - 1; i >= 0; i--) {
            key(&f, UI_KEY_RIGHT, UI_MOD_CTRL);
            uint64_t want = i ? (uint64_t)length - 8u * (uint64_t)i : length;
            assert(ui_editor_view_caret_offset(&f.view) == want);
        }
        for (int i = 1; i <= moves; i++) {
            key(&f, UI_KEY_LEFT, 0);
            assert(ui_editor_view_caret_offset(&f.view) ==
                   (uint64_t)length - (uint64_t)i);
        }
        for (int i = moves - 1; i >= 0; i--) {
            key(&f, UI_KEY_RIGHT, 0);
            assert(ui_editor_view_caret_offset(&f.view) ==
                   (uint64_t)length - (uint64_t)i);
        }
        clock_gettime(CLOCK_MONOTONIC, &end);
        double ms = elapsed_ms(start, end) / (4 * moves);
        if (round == 0 || ms < best)
            best = ms;
    }
    destroy(&f);
    return best;
}

/* A caret move near the end of a long line reads only the text near the
 * caret. The stops are the same as on a short line: Ctrl+Left goes to the
 * start of the previous word, Ctrl+Right to the start of the next word, and
 * Left and Right move one character. A move on a line of 1 MiB costs about
 * the same as a move on a line of 16 KiB. A scan from the line start costs
 * some times more. */
static void test_long_line_moves(void)
{
    double short_ms = line_move_ms(16 << 10, 100);
    double long_ms = line_move_ms(1 << 20, 100);
    printf("line move: %.4f ms at 16 KiB, %.4f ms at 1 MiB\n", short_ms,
           long_ms);
    assert(long_ms < 4 * short_ms);
    puts("ok long line moves");
}

/* Compares the caret position of the view with a full count of the caret
 * line. */
static void expect_caret_column(struct fixture *f)
{
    struct editor_position full = {0};
    editor_text_position(editor_document_text(ui_editor_view_document(&f->view)),
                         ui_editor_view_caret_offset(&f->view),
                         EDITOR_COLUMN_UTF32, &full);
    struct editor_position caret = ui_editor_view_caret(&f->view);
    assert(caret.line == full.line);
    assert(caret.character == full.character);
}

static uint32_t next_random(uint32_t *seed)
{
    *seed = *seed * 1664525u + 1013904223u;
    return *seed >> 8;
}

/* The caret line and column always equal a full count of the caret line,
 * after every step of a random run of moves, edits, undo, and redo. The text
 * has ASCII, UTF-8, CJK, CRLF lines, and a line of 1 MiB. */
static void test_caret_column_matches_full_count(void)
{
    enum { LONG = 1 << 20, STEPS = 1500 };
    static const char head[] =
        "plain ascii line\n"
        "caf\xC3\xA9 na\xC3\xAFve e\xCC\x81t\xC3\xA9\r\n"
        "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E \xE4\xB8\xAD\xE6\x96\x87\r\n"
        "emoji \xF0\x9F\x98\x80 and \xE2\x86\x92 arrow\n";
    static const char tail[] = "\nlast line \xC3\xBC\n";
    size_t length = sizeof(head) - 1 + LONG + sizeof(tail) - 1;
    char *bytes = malloc(length);
    assert(bytes);
    memcpy(bytes, head, sizeof(head) - 1);
    char *line = bytes + sizeof(head) - 1;
    /* The long line mixes ASCII words with two-byte and three-byte
     * characters. */
    for (size_t i = 0; i < LONG;) {
        size_t left = LONG - i;
        if (i % 61 == 0 && left >= 3) {
            memcpy(line + i, "\xE4\xB8\xAD", 3);
            i += 3;
        } else if (i % 17 == 0 && left >= 2) {
            memcpy(line + i, "\xC3\xA9", 2);
            i += 2;
        } else {
            line[i] = i % 8 == 7 ? ' ' : (char)('a' + i % 7);
            i++;
        }
    }
    memcpy(line + LONG, tail, sizeof(tail) - 1);

    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view, bytes, length));
    free(bytes);
    expect_caret_column(&f);

    static const char *const inserts[] = {
        "x", "\xC3\xA9", "\xE4\xB8\xAD", "\xF0\x9F\x98\x80", "ab cd",
        "\r\n", "\n", "e\xCC\x81",
    };
    static const enum ui_key moves[] = {
        UI_KEY_LEFT, UI_KEY_RIGHT, UI_KEY_UP, UI_KEY_DOWN, UI_KEY_HOME,
        UI_KEY_END, UI_KEY_PAGE_UP, UI_KEY_PAGE_DOWN,
    };
    uint32_t seed = 12345;
    for (int step = 0; step < STEPS; step++) {
        uint32_t pick = next_random(&seed) % 100;
        if (pick < 35) {
            unsigned mods = next_random(&seed) % 3 == 0 ? UI_MOD_CTRL : 0;
            key(&f, moves[next_random(&seed) % 8], mods);
        } else if (pick < 55) {
            text(&f, inserts[next_random(&seed) % 8]);
        } else if (pick < 65) {
            key(&f, UI_KEY_BACKSPACE, 0);
        } else if (pick < 72) {
            key(&f, UI_KEY_DELETE, 0);
        } else if (pick < 78) {
            command(&f, UI_EDIT_UNDO);
        } else if (pick < 82) {
            command(&f, UI_EDIT_REDO);
        } else if (pick < 88) {
            /* A jump into the long line, near its end or anywhere. */
            uint32_t column = next_random(&seed) % 2
                ? (uint32_t)(LONG / 2 - next_random(&seed) % 64)
                : next_random(&seed) % (LONG / 2);
            ui_editor_view_set_caret(&f.view,
                (struct editor_position){ .line = 4, .character = column });
        } else if (pick < 94) {
            key(&f, UI_KEY_END, UI_MOD_CTRL);
            key(&f, UI_KEY_UP, 0);
            key(&f, UI_KEY_UP, 0);
            key(&f, UI_KEY_END, 0);
        } else {
            /* A selection that typing replaces. */
            key(&f, UI_KEY_LEFT, UI_MOD_SHIFT);
            key(&f, UI_KEY_LEFT, UI_MOD_SHIFT | UI_MOD_CTRL);
            text(&f, inserts[next_random(&seed) % 8]);
        }
        expect_caret_column(&f);
    }
    destroy(&f);
    puts("ok caret column matches full count");
}

/* Sets `bytes`, reads the caret at `character` of line 0, and applies one
 * edit. The caret position after the edit must equal a full count. */
static void check_edge_edit(const char *bytes, uint32_t character,
                            uint64_t offset, uint64_t remove,
                            const char *insert)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view, bytes, strlen(bytes)));
    assert(ui_editor_view_set_caret(&f.view,
        (struct editor_position){ .line = 0, .character = character }));
    expect_caret_column(&f);
    assert(ui_editor_view_replace(&f.view, offset, remove, insert,
                                  insert ? strlen(insert) : 0));
    expect_caret_column(&f);
    destroy(&f);
}

/* Edits that join or split a UTF-8 sequence, or that put the caret between CR
 * and LF, change the column in a way that a shift cannot follow. The caret
 * position still equals a full count. */
static void test_caret_column_edge_edits(void)
{
    /* An insert at the caret that completes a sequence before it. */
    check_edge_edit("a\xE4Z", 2, 2, 0, "\xB8\xAD");
    /* A delete at the caret that brings LF after CR. */
    check_edge_edit("ab\rZ\ncd", 3, 3, 1, NULL);
    /* An edit before the caret that ends with CR before LF. */
    check_edge_edit("abZ\ncd", 3, 2, 1, "\r");
    /* A delete at the caret that brings a continuation byte to it. */
    check_edge_edit("ab\xE4\xB8\xAD" "c", 2, 2, 1, NULL);
    puts("ok caret column edge edits");
}

/* A change of the document that does not pass through the view, with the
 * same length, must not leave an old caret column. */
static void test_caret_column_after_document_edit(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view, "abcdef", 6));
    assert(ui_editor_view_set_caret(&f.view,
        (struct editor_position){ .line = 0, .character = 4 }));
    assert(ui_editor_view_caret(&f.view).character == 4);
    assert(editor_document_replace(ui_editor_view_document(&f.view), 0, 3,
                                   "\xE6\x97\xA5", 3));
    assert(ui_editor_view_caret_offset(&f.view) == 4);
    assert(ui_editor_view_caret(&f.view).character == 2);
    expect_caret_column(&f);
    destroy(&f);
    puts("ok caret column after document edit");
}

/* A move never stops inside a character, also when a character or a run
 * with no word break is longer than the part of the line that a move reads
 * near the caret. */
static void test_long_cluster_moves(void)
{
    enum { MARKS = 3999 };
    size_t length = 3 * MARKS;
    char *text_bytes = malloc(length + 1);
    assert(text_bytes);
    /* e with a combining acute accent, many times, with no blank. */
    for (size_t i = 0; i < length; i += 3)
        memcpy(text_bytes + i, "e\xCC\x81", 3);
    text_bytes[length] = '\0';
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view, text_bytes, length));
    uint64_t caret = 0;
    int presses = 0;
    while (caret < length) {
        key(&f, UI_KEY_RIGHT, UI_MOD_CTRL);
        uint64_t next = ui_editor_view_caret_offset(&f.view);
        assert(next > caret);
        assert(on_cluster_edge(text_bytes, length, (size_t)next));
        caret = next;
        assert(++presses < 16);
    }
    while (caret > 0) {
        key(&f, UI_KEY_LEFT, UI_MOD_CTRL);
        uint64_t next = ui_editor_view_caret_offset(&f.view);
        assert(next < caret);
        assert(on_cluster_edge(text_bytes, length, (size_t)next));
        caret = next;
    }
    destroy(&f);
    free(text_bytes);

    /* One character: a, 3000 combining acute accents, and then b. */
    length = 1 + 2 * 3000 + 1;
    text_bytes = malloc(length + 1);
    assert(text_bytes);
    text_bytes[0] = 'a';
    for (size_t i = 0; i < 3000; i++)
        memcpy(text_bytes + 1 + 2 * i, "\xCC\x81", 2);
    text_bytes[length - 1] = 'b';
    text_bytes[length] = '\0';
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view, text_bytes, length));
    key(&f, UI_KEY_HOME, UI_MOD_CTRL);
    key(&f, UI_KEY_RIGHT, 0);
    assert(ui_editor_view_caret_offset(&f.view) == length - 1);
    key(&f, UI_KEY_RIGHT, 0);
    assert(ui_editor_view_caret_offset(&f.view) == length);
    key(&f, UI_KEY_LEFT, 0);
    assert(ui_editor_view_caret_offset(&f.view) == length - 1);
    key(&f, UI_KEY_LEFT, 0);
    assert(ui_editor_view_caret_offset(&f.view) == 0);
    destroy(&f);
    free(text_bytes);
    puts("ok long cluster moves");
}

/* Tab inserts a tab, and a held Tab inserts more. A Tab chord with Ctrl, Alt,
 * or Super is not an edit, so the view leaves it to the surface. */
static void test_tab_inserts_tab(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view, "ab", 2));
    assert(ui_editor_view_set_caret(&f.view, (struct editor_position){0, 1}));
    key(&f, UI_KEY_TAB, 0);
    key_action(&f, UI_KEY_TAB, 0, UI_KEY_REPEAT);
    key_action(&f, UI_KEY_TAB, 0, UI_KEY_REPEAT);
    expect_view_text(&f, "a\t\t\tb");
    assert(ui_editor_view_caret_offset(&f.view) == 4);

    const unsigned chords[] = { UI_MOD_CTRL, UI_MOD_CTRL | UI_MOD_SHIFT,
                                UI_MOD_ALT, UI_MOD_SUPER };
    for (size_t i = 0; i < sizeof(chords) / sizeof(chords[0]); i++) {
        assert(!ui_widget_event(&f.view.widget, &(struct ui_event){
            .kind = UI_EVENT_KEY,
            .time_ms = 1,
            .data.key = { .key = UI_KEY_TAB, .mods = chords[i] },
        }));
    }
    expect_view_text(&f, "a\t\t\tb");
    destroy(&f);
    puts("ok tab inserts tab");
}

/* A new line moves every later line to a new row. The later rows must
 * rebuild their spans. */
static void test_insert_line_rebuilds_following_rows(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view, "one\ntwo\nthree\nfour", 18));
    paint(&f);
    assert(ui_editor_view_replace(&f.view, 3, 0, "\n", 1));
    assert(editor_text_line_count(editor_document_text(
               ui_editor_view_document(&f.view))) == 5);
    paint(&f);
    struct ui_editor_paint_stats stats = ui_editor_view_paint_stats(&f.view);
    assert(stats.rows_painted == 5);
    assert(stats.rows_rebuilt == 5);
    destroy(&f);
    puts("ok insert line rebuilds following rows");
}

/* A delete that joins lines drops the rows of the old last lines. */
static void test_delete_line_drops_rows(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view, "one\ntwo\nthree", 13));
    paint(&f);
    /* Remove "two\n". */
    assert(ui_editor_view_replace(&f.view, 4, 4, "", 0));
    assert(editor_text_line_count(editor_document_text(
               ui_editor_view_document(&f.view))) == 2);
    paint(&f);
    struct ui_editor_paint_stats stats = ui_editor_view_paint_stats(&f.view);
    assert(stats.rows_painted == 2);
    destroy(&f);
    puts("ok delete line drops rows");
}

/* Reports the frame cost of a scroll on the 10k-line document. The test checks
 * only that the frames paint; the timing goes to the log. */
static void test_scroll_frame_cost(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    size_t length = 0;
    char *bytes = numbered_document(10000, &length);
    assert(ui_editor_view_set_text(&f.view, bytes, length));
    free(bytes);
    paint(&f);
    enum { FRAMES = 60 };
    struct timespec start, end;
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (int i = 0; i < FRAMES; i++) {
        ui_editor_view_scroll_lines(&f.view, 10);
        paint(&f);
    }
    clock_gettime(CLOCK_MONOTONIC, &end);
    double micros = ((double)(end.tv_sec - start.tv_sec) * 1e9 +
                     (double)(end.tv_nsec - start.tv_nsec)) / 1e3 / FRAMES;
    struct ui_editor_paint_stats stats = ui_editor_view_paint_stats(&f.view);
    printf("scroll frame: %.1f us, rows %d, rows rebuilt %d\n", micros,
           stats.rows_painted, stats.rows_rebuilt);
    assert(stats.rows_painted > 0);
    destroy(&f);
}


/* Ctrl+V asks the surface host for the clipboard. The host answers with a
 * paste event, and the editor inserts the text. */
static void test_paste_command(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view, "", 0));
    ui_surface_focus(&f.surface, &f.view.widget);
    assert(ui_surface_focused(&f.surface) == &f.view.widget);
    ui_widget_event(&f.view.widget, &(struct ui_event){
        .kind = UI_EVENT_KEY,
        .time_ms = 1,
        .data.key = { .key = UI_KEY_CHAR,
                      .edit_command = UI_EDIT_PASTE,
                      .action = UI_KEY_PRESS },
    });
    assert(f.paste_requests == 1);
    struct ui_event paste = ui_event_paste("pasted", 6, 1);
    assert(ui_surface_dispatch(&f.surface, &paste));
    expect_view_text(&f, "pasted");
    destroy(&f);
    puts("ok paste command");
}

static void expect_view_text(struct fixture *f, const char *expected)
{
    const struct editor_text *text =
        editor_document_text(ui_editor_view_document(&f->view));
    size_t length = strlen(expected);
    assert(editor_text_length(text) == length);
    char *copy = malloc(length + 1);
    assert(copy);
    assert(editor_text_copy(text, 0, length, copy) == length);
    copy[length] = '\0';
    assert(strcmp(copy, expected) == 0);
    free(copy);
}

/* An undo removes text. The caret must stay inside the text, so the next
 * key edits. */
static void test_undo_clamps_caret(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view, "", 0));
    text(&f, "abc");
    expect_view_text(&f, "abc");
    assert(ui_editor_view_caret_offset(&f.view) == 3);
    command(&f, UI_EDIT_UNDO);
    expect_view_text(&f, "");
    assert(ui_editor_view_caret_offset(&f.view) == 0);
    text(&f, "x");
    expect_view_text(&f, "x");
    destroy(&f);
    puts("ok undo clamps caret");
}

/* A redo can remove text as well. The caret must stay inside it. */
static void test_redo_clamps_caret(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view, "", 0));
    text(&f, "abc");
    command(&f, UI_EDIT_SELECT_ALL);
    key(&f, UI_KEY_BACKSPACE, 0);
    expect_view_text(&f, "");
    command(&f, UI_EDIT_UNDO);
    expect_view_text(&f, "abc");
    key(&f, UI_KEY_END, 0);
    assert(ui_editor_view_caret_offset(&f.view) == 3);
    command(&f, UI_EDIT_REDO);
    expect_view_text(&f, "");
    assert(ui_editor_view_caret_offset(&f.view) == 0);
    text(&f, "y");
    expect_view_text(&f, "y");
    destroy(&f);
    puts("ok redo clamps caret");
}

/* An undo moves text back. The caret must follow the edit, not stay at its old
 * byte offset. A stale offset lands inside a UTF-8 sequence, and the next key
 * writes invalid UTF-8. */
static void test_undo_maps_caret_through_edit(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    /* The text is "a\xC3\xA9 b": a, e acute, a space, b. */
    assert(ui_editor_view_set_text(&f.view, "a\xC3\xA9 b", 5));
    assert(ui_editor_view_set_caret(&f.view, (struct editor_position){0, 0}));
    text(&f, "zz");
    expect_view_text(&f, "zza\xC3\xA9 b");
    assert(ui_editor_view_caret_offset(&f.view) == 2);
    command(&f, UI_EDIT_UNDO);
    expect_view_text(&f, "a\xC3\xA9 b");
    assert(ui_editor_view_caret_offset(&f.view) == 0);
    text(&f, "x");
    expect_view_text(&f, "xa\xC3\xA9 b");
    destroy(&f);
    puts("ok undo maps caret through edit");
}

/* A redo puts the caret after the text that it restored. */
static void test_redo_maps_caret_through_edit(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view, "a\xC3\xA9 b", 5));
    assert(ui_editor_view_set_caret(&f.view, (struct editor_position){0, 0}));
    text(&f, "zz");
    expect_view_text(&f, "zza\xC3\xA9 b");
    command(&f, UI_EDIT_UNDO);
    expect_view_text(&f, "a\xC3\xA9 b");
    assert(ui_editor_view_caret_offset(&f.view) == 0);
    command(&f, UI_EDIT_REDO);
    expect_view_text(&f, "zza\xC3\xA9 b");
    assert(ui_editor_view_caret_offset(&f.view) == 2);
    text(&f, "y");
    expect_view_text(&f, "zzya\xC3\xA9 b");
    destroy(&f);
    puts("ok redo maps caret through edit");
}

/* In a CRLF document, Backspace at column 0 removes the whole pair. A remove
 * of the LF alone leaves a stray CR. */
static void test_backspace_removes_crlf_pair(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view, "ab\r\ncd\r\n", 8));
    assert(editor_text_line_ending(editor_document_text(
               ui_editor_view_document(&f.view))) == EDITOR_LINE_CRLF);
    assert(ui_editor_view_set_caret(&f.view, (struct editor_position){0, 2}));
    key(&f, UI_KEY_ENTER, 0);
    expect_view_text(&f, "ab\r\n\r\ncd\r\n");
    key(&f, UI_KEY_BACKSPACE, 0);
    expect_view_text(&f, "ab\r\ncd\r\n");
    destroy(&f);
    puts("ok backspace removes crlf pair");
}

/* Delete at the end of a CRLF line removes the whole pair, not only the CR. */
static void test_delete_removes_crlf_pair(void)
{
    char path[] = "/tmp/editor-view-crlf-delete-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    assert(write(fd, "ab\r\ncd\r\n", 8) == 8);
    assert(close(fd) == 0);

    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_open(&f.view, path));
    assert(ui_editor_view_set_caret(&f.view, (struct editor_position){0, 0}));
    key(&f, UI_KEY_END, 0);
    assert(ui_editor_view_caret_offset(&f.view) == 2);
    key(&f, UI_KEY_DELETE, 0);
    expect_view_text(&f, "abcd\r\n");
    assert(editor_document_save(ui_editor_view_document(&f.view)));

    unsigned char bytes[16] = {0};
    int read_fd = open(path, O_RDONLY);
    assert(read_fd >= 0);
    ssize_t got = read(read_fd, bytes, sizeof(bytes));
    assert(close(read_fd) == 0);
    assert(got == 6);
    const unsigned char expected[] = { 0x61, 0x62, 0x63, 0x64, 0x0d, 0x0a };
    assert(memcmp(bytes, expected, sizeof(expected)) == 0);
    destroy(&f);
    unlink(path);
    puts("ok delete removes crlf pair");
}

/* Enter uses the line ending of the document. A CRLF file must not gain a
 * lone LF line. */
static void test_enter_uses_line_ending(void)
{
    char path[] = "/tmp/editor-view-crlf-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    assert(write(fd, "a\r\nb\r\n", 6) == 6);
    assert(close(fd) == 0);

    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_open(&f.view, path));
    ui_editor_view_set_caret(&f.view,
                             (struct editor_position){ .line = 0,
                                                       .character = 1 });
    key(&f, UI_KEY_ENTER, 0);
    expect_view_text(&f, "a\r\n\r\nb\r\n");
    assert(editor_document_save(ui_editor_view_document(&f.view)));

    char bytes[64] = {0};
    int read_fd = open(path, O_RDONLY);
    assert(read_fd >= 0);
    ssize_t got = read(read_fd, bytes, sizeof(bytes) - 1);
    assert(close(read_fd) == 0);
    assert(got == 8);
    assert(memcmp(bytes, "a\r\n\r\nb\r\n", 8) == 0);
    destroy(&f);
    unlink(path);
    puts("ok enter uses line ending");
}

/* Enter uses the line ending of the line that holds the caret. One CRLF line
 * must not make every later line CRLF. A line without a break of its own
 * uses the line ending of the document. */
static void test_enter_uses_caret_line_ending(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view, "a\nb\r\nc\n", 7));
    /* Line 0 ends with a lone LF. */
    assert(ui_editor_view_set_caret(&f.view,
                                    (struct editor_position){ .line = 0,
                                                              .character = 1 }));
    key(&f, UI_KEY_ENTER, 0);
    expect_view_text(&f, "a\n\nb\r\nc\n");
    /* Line 2 ends with the CRLF pair. */
    assert(ui_editor_view_set_caret(&f.view,
                                    (struct editor_position){ .line = 2,
                                                              .character = 1 }));
    key(&f, UI_KEY_ENTER, 0);
    expect_view_text(&f, "a\n\nb\r\n\r\nc\n");
    /* The last line has no break of its own, so the document ending
     * applies. */
    assert(ui_editor_view_set_caret(&f.view,
                                    (struct editor_position){ .line = 5,
                                                              .character = 0 }));
    key(&f, UI_KEY_ENTER, 0);
    expect_view_text(&f, "a\n\nb\r\n\r\nc\n\r\n");
    destroy(&f);
    puts("ok enter uses the caret line ending");
}

/* A close request must not drop a modified document. A document with a path
 * saves. A document without a path needs a discard. */
static void test_close_policy(void)
{
    struct fixture f;
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_set_text(&f.view, "draft", 5));
    assert(editor_document_modified(ui_editor_view_document(&f.view)));
    assert(ui_editor_view_request_close(&f.view, false) ==
           UI_EDITOR_CLOSE_UNSAVED);
    expect_view_text(&f, "draft");
    assert(ui_editor_view_request_close(&f.view, true) ==
           UI_EDITOR_CLOSE_DISCARDED);
    destroy(&f);

    char path[] = "/tmp/editor-view-close-XXXXXX";
    int fd = mkstemp(path);
    assert(fd >= 0);
    assert(write(fd, "base\n", 5) == 5);
    assert(close(fd) == 0);
    init(&f, (struct vector2i){ .x = 400, .y = 320 });
    assert(ui_editor_view_open(&f.view, path));
    assert(ui_editor_view_replace(&f.view, 0, 0, "new ", 4));
    assert(ui_editor_view_request_close(&f.view, false) ==
           UI_EDITOR_CLOSE_READY);
    assert(!editor_document_modified(ui_editor_view_document(&f.view)));
    destroy(&f);
    size_t length = 0;
    char *saved = NULL;
    int read_fd = open(path, O_RDONLY);
    assert(read_fd >= 0);
    char buffer[64] = {0};
    ssize_t got = read(read_fd, buffer, sizeof(buffer) - 1);
    assert(got == 9);
    assert(memcmp(buffer, "new base\n", 9) == 0);
    (void)length;
    (void)saved;
    assert(close(read_fd) == 0);
    unlink(path);
}

/* At a scale of two, the layout uses a cell that is twice as tall, and a
 * logical pointer at the middle maps to the middle cell. */
static void test_high_dpi_layout_and_pointer(void)
{
    static const char text[] =
        "0123456789abcdefghij\n"
        "0123456789abcdefghij\n"
        "0123456789abcdefghij\n"
        "0123456789abcdefghij\n"
        "0123456789abcdefghij\n"
        "0123456789abcdefghij\n"
        "0123456789abcdefghij\n"
        "0123456789abcdefghij\n"
        "0123456789abcdefghij\n"
        "0123456789abcdefghij\n"
        "0123456789abcdefghij\n"
        "0123456789abcdefghij\n";

    struct fixture one;
    init_scale(&one, (struct vector2i){ .x = 400, .y = 320 }, 1);
    assert(ui_editor_view_set_text(&one.view, text, sizeof(text) - 1));
    paint(&one);
    int scale_one_height = ui_editor_view_line_height(&one.view, 0);
    assert(scale_one_height == 16);
    destroy(&one);

    struct fixture two;
    init_scale(&two, (struct vector2i){ .x = 400, .y = 320 }, 2);
    assert(ui_editor_view_set_text(&two.view, text, sizeof(text) - 1));
    paint(&two);
    int scale_two_height = ui_editor_view_line_height(&two.view, 0);
    assert(scale_two_height == 2 * scale_one_height);

    /* The logical window is 200 by 160. Its middle is (100, 80), which is
     * pixel (200, 160). The gutter is five cells wide, so the middle pixel
     * maps to line 5 and column 7. */
    struct vector2i point = app_point_pixels(100, 80, 2);
    assert(point.x == 200 && point.y == 160);
    struct editor_position position =
        ui_editor_view_position_at(&two.view, point);
    assert(position.line == 5);
    assert(position.character == 7);
    destroy(&two);
    puts("ok high dpi layout and pointer");
}

int main(void)
{
    ui_widget_shutdown();
    test_open_10k_lines();
    test_scroll_to_end();
    test_one_row_repaint();
    test_fold_hides_range();
    test_gutter_mark();
    test_caret_wide_char();
    test_selection_spans_lines();
    test_wrap_and_inlay_height();
    test_sticky_header_and_ticks();
    test_preedit();
    test_edit_typing();
    test_key_repeat_edits();
    test_backspace_run_undo();
    test_backspace_and_delete_runs_split();
    test_typing_after_delete_splits();
    test_caret_move_splits_undo();
    test_ctrl_home_end();
    test_ctrl_word_moves();
    test_long_line_moves();
    test_long_cluster_moves();
    test_caret_column_matches_full_count();
    test_caret_column_edge_edits();
    test_caret_column_after_document_edit();
    test_tab_inserts_tab();
    test_insert_line_rebuilds_following_rows();
    test_delete_line_drops_rows();
    test_scroll_frame_cost();
    test_close_policy();
    test_paste_command();
    test_undo_clamps_caret();
    test_redo_clamps_caret();
    test_undo_maps_caret_through_edit();
    test_redo_maps_caret_through_edit();
    test_backspace_removes_crlf_pair();
    test_delete_removes_crlf_pair();
    test_enter_uses_line_ending();
    test_enter_uses_caret_line_ending();
    test_high_dpi_layout_and_pointer();
    ui_widget_shutdown();
    puts("editor-view-test: all tests passed");
    return 0;
}
