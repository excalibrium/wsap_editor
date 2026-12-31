#define _POSIX_C_SOURCE 200809L

#include "ui/diff_view.h"

#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <wui_tk/widgets.h>

#include "editor/document.h"
#include "editor/syntax.h"

/* Hiding a single line would not save any room. */
#define DIFF_MIN_HIDDEN 2u

/* One line of the view. Both columns have the same rows. */
struct diff_row {
    char *text; /* Owned text of a row that is not part of a file. */
    uint32_t file;     /* WSAP_DIFF_NONE for a note about the whole diff. */
    uint32_t lines[2]; /* Zero-based line per version. A gap stores its first hidden lines. */
    uint32_t block;    /* Set on changed lines. */
    uint32_t change;   /* Index among all changes, also on the lines between two blocks of one. */
    uint8_t kind;      /* What the row shows in one column. */
    uint8_t sides;     /* Bit per column with content when there are two. */
};

struct diff_rows {
    struct diff_row *items;
    size_t count;
    size_t cap;
};

/* State that belongs to one file of the diff. */
struct file_state {
    uint32_t first_change;
    uint32_t header; /* Row of the header, or WSAP_DIFF_NONE. */
    bool collapsed;
    bool parsed[2];
    struct wsap_syntax *syntax[2];
};

/* Unchanged lines that the user asked for, in lines of the new version. */
struct shown_range {
    uint32_t file, start, end;
};

/* Finds a row again after the rows changed. */
struct row_anchor {
    uint32_t file;
    uint32_t lines[2];
    uint64_t column;
    int offset; /* Distance from the top of the text area in device pixels. */
};

struct wsap_diff_view {
    enum wsap_diff_origin origin;
    struct wsap_diff_view_host host;
    const wsap_theme *theme;
    wsap_icon_cache *icons;
    struct wsap_diff diff;
    struct file_state *files;
    struct diff_rows rows;
    uint32_t *change_rows; /* First row of each change, or WSAP_DIFF_NONE while hidden. */
    uint32_t change_count;
    uint32_t change; /* The current one, or WSAP_DIFF_NONE. */
    size_t gaps;
    struct shown_range *shown;
    size_t shown_count, shown_cap;
    bool show_all;
    bool split;
    bool soft_wrap;
    bool loaded;
    int active;
    wsap_editor_view *editors[2]; /* One column uses the second editor. */
    struct wsap_row_decor decor;

    wui_tk_widget *root, *divider, *commit_box;
    wui_tk_button *previous, *next, *stage, *lines, *discard, *open, *expand, *layouts[2];
    wui_tk_label *position, *path, *deletions, *additions, *commit_meta, *commit_message;
    wui_tk_retired_storage retired;
};

/* Rows ------------------------------------------------------------------- */

static void clear_rows(struct diff_rows *rows)
{
    for (size_t i = 0; i < rows->count; ++i) free(rows->items[i].text);
    free(rows->items);
    *rows = (struct diff_rows){0};
}

static struct diff_row *add_row(struct diff_rows *rows, enum wsap_row_kind kind, uint32_t file)
{
    if (rows->count >= UINT32_MAX - 1) return NULL;
    if (rows->count == rows->cap) {
        size_t cap = rows->cap ? rows->cap * 2 : 64;
        struct diff_row *grown = realloc(rows->items, cap * sizeof(*grown));
        if (!grown) return NULL;
        rows->items = grown;
        rows->cap = cap;
    }
    struct diff_row *row = &rows->items[rows->count++];
    *row = (struct diff_row){
        .file = file, .lines = { WSAP_DIFF_NONE, WSAP_DIFF_NONE },
        .block = WSAP_DIFF_NONE, .change = WSAP_DIFF_NONE, .kind = (uint8_t)kind, .sides = 3,
    };
    return row;
}

static bool add_note(struct diff_rows *rows, uint32_t file, const char *format, ...)
{
    char text[512];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    struct diff_row *row = add_row(rows, WSAP_ROW_NOTE, file);
    if (row) row->text = strdup(text);
    return row && row->text;
}

static bool ends_with_crlf(const struct wsap_diff_side *side)
{
    return side->line_count && side->starts[1] >= 2 && !memcmp(side->text + side->starts[1] - 2, "\r\n", 2);
}

/* Explains what the lines of a file cannot show. */
static bool add_file_notes(struct diff_rows *rows, const struct wsap_diff *diff, uint32_t index)
{
    const struct wsap_diff_file *file = &diff->files[index];
    size_t before = rows->count;
    bool ok = true;
    if (file->status == WSAP_DIFF_FILE_CONFLICTED)
        ok = add_note(rows, index, "This file has merge conflicts. Resolve them, then stage the file.");
    if (ok && file->modes[0] && file->modes[1] && file->modes[0] != file->modes[1])
        ok = add_note(rows, index, "File mode changed from %o to %o", file->modes[0], file->modes[1]);
    if (ok && file->omission != WSAP_DIFF_SHOWN) {
        ok = add_note(rows, index, file->omission == WSAP_DIFF_BINARY
            ? "Binary file" : "The file is too large to show");
    } else if (ok && file->sides[0].line_count && file->sides[1].line_count &&
               ends_with_crlf(&file->sides[0]) != ends_with_crlf(&file->sides[1])) {
        ok = add_note(rows, index, "Line endings changed from %s",
                      ends_with_crlf(&file->sides[0]) ? "CRLF to LF" : "LF to CRLF");
    }
    if (!ok || rows->count > before || file->block_count) return ok;
    switch (file->status) {
    case WSAP_DIFF_FILE_RENAMED: return add_note(rows, index, "Renamed without changes");
    case WSAP_DIFF_FILE_COPIED: return add_note(rows, index, "Copied without changes");
    case WSAP_DIFF_FILE_ADDED:
    case WSAP_DIFF_FILE_DELETED: return add_note(rows, index, "Empty file");
    default: return add_note(rows, index, "No changes in the text");
    }
}

static const char *status_name(const struct wsap_diff_file *file)
{
    switch (file->status) {
    case WSAP_DIFF_FILE_ADDED: return "  added";
    case WSAP_DIFF_FILE_DELETED: return "  deleted";
    case WSAP_DIFF_FILE_RENAMED: return "  renamed";
    case WSAP_DIFF_FILE_COPIED: return "  copied";
    default: return "";
    }
}

static void format_path(const struct wsap_diff_file *file, char *out, size_t cap)
{
    if (strcmp(file->paths[0], file->paths[1]))
        snprintf(out, cap, "%s \u2192 %s", file->paths[0], file->paths[1]);
    else
        snprintf(out, cap, "%s", file->paths[1]);
}

/* Writes the header of a file and stores where its parts end. */
static void format_header(const struct wsap_diff_file *file, char *out, size_t cap, uint32_t ends[4])
{
    format_path(file, out, cap);
    ends[0] = (uint32_t)strlen(out);
    snprintf(out + ends[0], cap - ends[0], "%s", status_name(file));
    ends[1] = (uint32_t)strlen(out);
    if (file->deletions) snprintf(out + ends[1], cap - ends[1], "  -%zu", file->deletions);
    ends[2] = (uint32_t)strlen(out);
    if (file->additions) snprintf(out + ends[2], cap - ends[2], "  +%zu", file->additions);
    ends[3] = (uint32_t)strlen(out);
}

static bool range_is_shown(const struct wsap_diff_view *view, uint32_t file, uint32_t start, uint32_t end)
{
    if (view->show_all) return true;
    for (size_t i = 0; i < view->shown_count; ++i) {
        const struct shown_range *range = &view->shown[i];
        if (range->file == file && range->start < end && start < range->end) return true;
    }
    return false;
}

static bool add_gap(struct diff_rows *rows, const struct wsap_diff *diff, uint32_t index,
                    uint32_t old_line, uint32_t new_line, uint32_t count)
{
    const struct wsap_diff_side *side = &diff->files[index].sides[1];
    struct diff_row *row = add_row(rows, WSAP_ROW_GAP, index);
    if (!row) return false;
    row->lines[0] = old_line;
    row->lines[1] = new_line;
    char text[256];
    int used = snprintf(text, sizeof(text), "%u unchanged lines", count);
    /* The end of a file has no change below it that needs a heading. */
    uint32_t heading = new_line + count < side->line_count
        ? wsap_diff_side_heading(side, new_line + count) : WSAP_DIFF_NONE;
    if (heading != WSAP_DIFF_NONE && used > 0 && (size_t)used < sizeof(text)) {
        size_t length;
        const char *line = wsap_diff_side_line(side, heading, &length);
        if (length > 160) {
            length = 160;
            while (length && ((unsigned char)line[length] & 0xC0) == 0x80) --length;
        }
        snprintf(text + used, sizeof(text) - (size_t)used, "   %.*s", (int)length, line);
    }
    row->text = strdup(text);
    return row->text;
}

static bool add_context(struct diff_rows *rows, uint32_t file, uint32_t old_line, uint32_t new_line,
                        uint32_t count, uint32_t change)
{
    for (uint32_t i = 0; i < count; ++i) {
        struct diff_row *row = add_row(rows, WSAP_ROW_CONTEXT, file);
        if (!row) return false;
        row->lines[0] = old_line + i;
        row->lines[1] = new_line + i;
        row->change = change;
    }
    return true;
}

/* Adds the note that Git prints below a last line without a line ending. */
static bool add_missing_newline(struct diff_rows *rows, uint32_t file, uint32_t change, uint8_t sides)
{
    if (!sides) return true;
    if (!add_note(rows, file, "No newline at end of file")) return false;
    rows->items[rows->count - 1].sides = sides;
    rows->items[rows->count - 1].change = change;
    return true;
}

static bool add_block(struct diff_rows *rows, const struct wsap_diff_file *file, uint32_t index,
                      uint32_t block_index, uint32_t change, bool split)
{
    const struct wsap_diff_block *block = &file->blocks[block_index];
    uint8_t unterminated = 0;
    for (int side = 0; side < 2; ++side)
        if (block->count[side] && block->start[side] + block->count[side] == file->sides[side].line_count &&
            wsap_diff_side_unterminated(&file->sides[side])) unterminated |= (uint8_t)(1u << side);
    uint32_t pairs = block->count[0] > block->count[1] ? block->count[0] : block->count[1];
    for (int side = 0; side < (split ? 1 : 2); ++side) {
        uint32_t count = split ? pairs : block->count[side];
        for (uint32_t i = 0; i < count; ++i) {
            struct diff_row *row = add_row(rows, side ? WSAP_ROW_ADDED : WSAP_ROW_REMOVED, index);
            if (!row) return false;
            row->sides = 0;
            for (int s = 0; s < 2; ++s) {
                if ((!split && s != side) || i >= block->count[s]) continue;
                row->lines[s] = block->start[s] + i;
                row->sides |= (uint8_t)(1u << s);
            }
            row->block = block_index;
            row->change = change;
        }
        uint8_t mask = split ? 3 : (uint8_t)(1u << side);
        if (!add_missing_newline(rows, index, change, unterminated & mask)) return false;
    }
    return true;
}

static bool add_file(struct wsap_diff_view *view, struct diff_rows *rows, uint32_t index)
{
    const struct wsap_diff_file *file = &view->diff.files[index];
    const struct file_state *state = &view->files[index];
    if (view->origin == WSAP_DIFF_FROM_COMMIT) {
        struct diff_row *row = add_row(rows, WSAP_ROW_HEADER, index);
        if (!row) return false;
        size_t cap = strlen(file->paths[0]) + strlen(file->paths[1]) + 96;
        row->text = malloc(cap);
        if (!row->text) return false;
        uint32_t ends[4];
        format_header(file, row->text, cap, ends);
        if (state->collapsed) return true;
    }
    if (!add_file_notes(rows, &view->diff, index)) return false;
    uint32_t old_line = 0, new_line = 0;
    for (size_t i = 0; file->block_count && i <= file->block_count; ++i) {
        const struct wsap_diff_block *next = i < file->block_count ? &file->blocks[i] : NULL;
        const struct wsap_diff_block *last = i ? &file->blocks[i - 1] : NULL;
        uint32_t end = next ? next->start[1] : file->sides[1].line_count;
        uint32_t count = end - new_line;
        uint32_t head = last ? WSAP_DIFF_CONTEXT : 0, tail = next ? WSAP_DIFF_CONTEXT : 0;
        uint32_t hidden = count > head + tail ? count - head - tail : 0;
        if (hidden >= DIFF_MIN_HIDDEN && !range_is_shown(view, index, new_line + head, end - tail)) {
            if (!add_context(rows, index, old_line, new_line, head, WSAP_DIFF_NONE) ||
                !add_gap(rows, &view->diff, index, old_line + head, new_line + head, hidden) ||
                !add_context(rows, index, old_line + head + hidden, end - tail, tail, WSAP_DIFF_NONE))
                return false;
        } else {
            uint32_t change = last && next && last->hunk == next->hunk
                ? state->first_change + next->hunk : WSAP_DIFF_NONE;
            if (!add_context(rows, index, old_line, new_line, count, change)) return false;
        }
        if (!next) break;
        if (!add_block(rows, file, index, (uint32_t)i, state->first_change + next->hunk, view->split))
            return false;
        old_line = next->start[0] + next->count[0];
        new_line = next->start[1] + next->count[1];
    }
    return true;
}

static bool build_rows(struct wsap_diff_view *view, struct diff_rows *rows)
{
    for (size_t i = 0; i < view->diff.file_count; ++i)
        if (!add_file(view, rows, (uint32_t)i)) return false;
    if (view->diff.base_missing &&
        !add_note(rows, WSAP_DIFF_NONE, "This shallow clone does not have the parent commit to compare with"))
        return false;
    if (view->diff.omitted_files &&
        !add_note(rows, WSAP_DIFF_NONE, "%zu more changed files are not shown", view->diff.omitted_files))
        return false;
    if (rows->count) return true;
    return add_note(rows, WSAP_DIFF_NONE, view->origin == WSAP_DIFF_FROM_WORKTREE ? "No unstaged changes"
                    : view->origin == WSAP_DIFF_FROM_INDEX ? "No staged changes" : "No changes");
}

/* Which version a row of an editor shows, or -1 for a row without a line. */
static int row_side(const struct wsap_diff_view *view, const struct diff_row *row, int editor)
{
    if (row->kind > WSAP_ROW_REMOVED) return -1;
    if (view->split) return row->lines[editor] != WSAP_DIFF_NONE ? editor : -1;
    return row->lines[1] != WSAP_DIFF_NONE ? 1 : 0;
}

static const char *row_text(const struct wsap_diff_view *view, const struct diff_row *row, int editor,
                            size_t *length)
{
    *length = 0;
    if (view->split && !(row->sides >> editor & 1)) return "";
    if (row->text) {
        *length = strlen(row->text);
        return row->text;
    }
    int side = row_side(view, row, editor);
    return side < 0 ? "" : wsap_diff_side_line(&view->diff.files[row->file].sides[side],
                                               row->lines[side], length);
}

static struct editor_document *build_document(const struct wsap_diff_view *view,
                                              const struct diff_rows *rows, int editor)
{
    size_t total = 0, length;
    for (size_t i = 0; i < rows->count; ++i) {
        (void)row_text(view, &rows->items[i], editor, &length);
        if (total > SIZE_MAX - 2u || length > SIZE_MAX - 2u - total) return NULL;
        total += length + 1;
    }
    char *text = malloc(total + 1);
    if (!text) return NULL;
    size_t used = 0;
    for (size_t i = 0; i < rows->count; ++i) {
        const char *bytes = row_text(view, &rows->items[i], editor, &length);
        if (i) text[used++] = '\n';
        memcpy(text + used, bytes, length);
        used += length;
    }
    struct editor_document *document = editor_document_create_snapshot(text, used);
    free(text);
    editor_document_set_read_only(document, true);
    return document;
}

/* Position --------------------------------------------------------------- */

static int editor_index(const struct wsap_diff_view *view, const wsap_editor_view *editor)
{
    return editor == view->editors[0] ? 0 : 1;
}

static uint32_t caret_row(const struct wsap_diff_view *view, uint64_t *column)
{
    if (!view->rows.count) {
        if (column) *column = 0;
        return 0;
    }
    const wsap_editor_view *editor = view->editors[view->active];
    uint32_t line = 0;
    uint64_t at = 0;
    editor_text_locate(editor_document_text(editor->doc), wsap_editor_view_caret_offset(editor), &line, &at);
    if (column) *column = at;
    return line < view->rows.count ? line : (uint32_t)view->rows.count - 1;
}

static struct row_anchor make_anchor(const struct wsap_diff_view *view, uint32_t index)
{
    const struct diff_row *row = &view->rows.items[index];
    struct row_anchor anchor = { .file = row->file, .lines = { row->lines[0], row->lines[1] } };
    /* Two changed lines in one row need not stay together in another layout. */
    if (view->split && row->block != WSAP_DIFF_NONE && row->lines[view->active] != WSAP_DIFF_NONE)
        anchor.lines[!view->active] = WSAP_DIFF_NONE;
    anchor.offset = wsap_editor_view_line_offset(view->editors[view->active], index);
    return anchor;
}

static uint32_t find_anchor(const struct wsap_diff_view *view, const struct row_anchor *anchor)
{
    uint32_t nearest = WSAP_DIFF_NONE;
    int side = anchor->lines[1] != WSAP_DIFF_NONE;
    for (size_t i = 0; i < view->rows.count; ++i) {
        const struct diff_row *row = &view->rows.items[i];
        if (row->file != anchor->file) continue;
        if ((anchor->lines[0] == WSAP_DIFF_NONE || anchor->lines[0] == row->lines[0]) &&
            (anchor->lines[1] == WSAP_DIFF_NONE || anchor->lines[1] == row->lines[1])) return (uint32_t)i;
        /* The last row that starts at or above the line. A gap hides the ones below it. */
        if (nearest == WSAP_DIFF_NONE ||
            (row->lines[side] != WSAP_DIFF_NONE && row->lines[side] <= anchor->lines[side]))
            nearest = (uint32_t)i;
    }
    return nearest == WSAP_DIFF_NONE ? 0 : nearest;
}

/* The change at a row, else the next one below it, else the last one above. */
static uint32_t change_at(const struct wsap_diff_view *view, uint32_t row)
{
    for (size_t i = row; i < view->rows.count; ++i)
        if (view->rows.items[i].change != WSAP_DIFF_NONE) return view->rows.items[i].change;
    for (size_t i = row; i-- > 0;)
        if (view->rows.items[i].change != WSAP_DIFF_NONE) return view->rows.items[i].change;
    return WSAP_DIFF_NONE;
}

/* The file at a row, else the one that a command would act on. */
static const struct wsap_diff_file *file_at(const struct wsap_diff_view *view, uint32_t row)
{
    uint32_t file = view->rows.count ? view->rows.items[row].file : WSAP_DIFF_NONE;
    if (file == WSAP_DIFF_NONE && view->diff.file_count) file = (uint32_t)view->diff.file_count - 1;
    return file == WSAP_DIFF_NONE ? NULL : &view->diff.files[file];
}

/* Toolbar ---------------------------------------------------------------- */

static void repaint(struct wsap_diff_view *view)
{
    ++view->decor.generation;
    for (int i = 0; i < 2; ++i)
        wui_tk_widget_invalidate_flags(&view->editors[i]->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

static void set_button(wui_tk_button *button, const char *text, const char *tooltip)
{
    if (strcmp(wui_tk_button_text(button), text)) wui_tk_button_set_text(button, text);
    wui_tk_widget_set_tooltip(wui_tk_button_widget(button), tooltip);
}

static bool editable(const struct wsap_diff_view *view)
{
    return view->origin == WSAP_DIFF_FROM_INDEX || view->origin == WSAP_DIFF_FROM_WORKTREE;
}

bool wsap_diff_view_selected_lines(const struct wsap_diff_view *view, struct wsap_diff_lines *lines)
{
    if (!view || !lines || !editable(view) || view->diff.file_count != 1 ||
        !wsap_diff_file_can_stage_lines(view->diff.files)) return false;
    const wsap_editor_view *editor = view->editors[view->active];
    const struct wsap_cursor *cursor = wsap_cursors_primary_const(&editor->cursors);
    uint32_t first, last;
    if (editor->cursors.count != 1 || !cursor ||
        !wsap_cursor_line_range(editor_document_text(editor->doc), *cursor, &first, &last)) return false;
    *lines = (struct wsap_diff_lines){.paired = view->split};
    for (size_t i = first; i <= last && i < view->rows.count; ++i) {
        const struct diff_row *row = &view->rows.items[i];
        if (row->block == WSAP_DIFF_NONE) continue;
        for (int side = 0; side < 2; ++side) {
            uint32_t at = row->lines[side];
            if (at == WSAP_DIFF_NONE) continue;
            if (!lines->count[side]) lines->start[side] = at;
            lines->count[side] = at - lines->start[side] + 1;
        }
    }
    return lines->count[0] || lines->count[1];
}

static void sync_line_button(struct wsap_diff_view *view, uint32_t row)
{
    if (!editable(view) || !view->rows.count) return;
    const struct wsap_cursors *cursors = &view->editors[view->active]->cursors;
    const struct wsap_cursor *c = wsap_cursors_primary_const(cursors);
    /* Only the command needs to inspect the full selection during a drag. */
    bool enabled = cursors->count == 1 && c &&
                   (c->head != c->anchor || view->rows.items[row].block != WSAP_DIFF_NONE);
    wui_tk_widget_set_disabled(wui_tk_button_widget(view->lines), !enabled);
}

static void sync_toolbar(struct wsap_diff_view *view)
{
    const struct wsap_diff_file *file = file_at(view, caret_row(view, NULL));
    uint32_t hunk;
    const struct wsap_diff_file *target = wsap_diff_view_current(view, &hunk);
    if (view->change != WSAP_DIFF_NONE)
        wui_tk_label_set_textf(view->position, "%u of %u", view->change + 1, view->change_count);
    else
        wui_tk_label_set_text(view->position, view->change_count ? "" : "No changes");
    wui_tk_widget_set_disabled(wui_tk_button_widget(view->previous), !view->change_count);
    wui_tk_widget_set_disabled(wui_tk_button_widget(view->next), !view->change_count);

    size_t cap = file ? strlen(file->paths[0]) + strlen(file->paths[1]) + 8 : 1;
    char *path = calloc(1, cap);
    if (path) {
        if (file) format_path(file, path, cap);
        wui_tk_label_set_text(view->path, path);
        wui_tk_widget_set_tooltip(wui_tk_label_widget(view->path), path);
        free(path);
    }
    wui_tk_label_set_textf(view->deletions, "-%zu", view->diff.deletions);
    wui_tk_label_set_textf(view->additions, "+%zu", view->diff.additions);

    bool whole = target && hunk == WSAP_DIFF_NONE;
    bool read_only = !editable(view), staged = view->origin == WSAP_DIFF_FROM_INDEX;
    wui_tk_widget_set_hidden(wui_tk_button_widget(view->stage), read_only || !target);
    wui_tk_widget_set_hidden(wui_tk_button_widget(view->discard), read_only || staged || !target);
    wui_tk_widget_set_hidden(wui_tk_button_widget(view->lines), read_only || !wsap_diff_file_can_stage_lines(target));
    sync_line_button(view, caret_row(view, NULL));
    set_button(view->lines, staged ? "Unstage Lines" : "Stage Lines",
               staged ? "Unstage selected lines or the current line"
                      : "Stage selected lines or the current line");
    set_button(view->stage, staged ? whole ? "Unstage File" : "Unstage Hunk" : whole ? "Stage File" : "Stage Hunk",
               staged ? whole ? "Unstage the file" : "Unstage the selected hunk"
                      : whole ? "Stage the file" : "Stage the selected hunk");
    set_button(view->discard, whole ? "Discard File" : "Discard Hunk",
               target && target->untracked ? "Move the untracked file to the trash"
               : whole ? "Discard changes in this file" : "Discard the selected hunk");
    wui_tk_widget_set_hidden(wui_tk_button_widget(view->open), view->origin == WSAP_DIFF_PREVIEW);
    wui_tk_widget_set_disabled(wui_tk_button_widget(view->open), !file);

    bool expandable = view->gaps || view->show_all || view->shown_count;
    wui_tk_widget_set_disabled(wui_tk_button_widget(view->expand), !expandable);
    wsap_icon_set_button(view->icons, view->expand, view->gaps ? WSAP_ICON_EXPAND : WSAP_ICON_COLLAPSE);
    set_button(view->expand, view->gaps ? "Show Unchanged Lines" : "Hide Unchanged Lines",
               view->gaps ? "Show Unchanged Lines" : "Hide Unchanged Lines");
    for (int i = 0; i < 2; ++i)
        wui_tk_widget_set_class(wui_tk_button_widget(view->layouts[i]),
                                view->split == (i == 1) ? "ide-seg-btn active" : "ide-seg-btn");
}

static void sync_position(struct wsap_diff_view *view)
{
    uint32_t row = caret_row(view, NULL);
    uint32_t change = change_at(view, row);
    if (change == view->change && view->diff.file_count == 1) {
        sync_line_button(view, row);
        return;
    }
    if (change != view->change) {
        view->change = change;
        repaint(view);
    }
    sync_toolbar(view);
}

/* Rebuilding ------------------------------------------------------------- */

static void index_rows(struct wsap_diff_view *view)
{
    for (uint32_t i = 0; i < view->change_count; ++i) view->change_rows[i] = WSAP_DIFF_NONE;
    for (size_t i = 0; i < view->diff.file_count; ++i) view->files[i].header = WSAP_DIFF_NONE;
    view->gaps = 0;
    for (size_t i = 0; i < view->rows.count; ++i) {
        const struct diff_row *row = &view->rows.items[i];
        if (row->kind == WSAP_ROW_HEADER) view->files[row->file].header = (uint32_t)i;
        if (row->kind == WSAP_ROW_GAP) ++view->gaps;
        if (row->change != WSAP_DIFF_NONE && view->change_rows[row->change] == WSAP_DIFF_NONE)
            view->change_rows[row->change] = (uint32_t)i;
    }
}

/* Marks the changed rows in the scrollbar of an editor. */
static void mark_changes(struct wsap_diff_view *view, int editor)
{
    struct wsap_diff_hunks *marks = &view->editors[editor]->diff_hunks;
    wsap_diff_hunks_clear(marks);
    for (size_t i = 0; i < view->rows.count;) {
        const struct diff_row *row = &view->rows.items[i];
        int side = row->block == WSAP_DIFF_NONE ? -1 : row_side(view, row, editor);
        size_t first = i++;
        if (side < 0) continue;
        while (i < view->rows.count && view->rows.items[i].block == row->block &&
               row_side(view, &view->rows.items[i], editor) == side) ++i;
        wsap_diff_hunks_add(marks, (uint32_t)first, (uint32_t)(i - first),
                            side ? WSAP_DIFF_ADDED : WSAP_DIFF_DELETED);
    }
}

static void link_editors(struct wsap_diff_view *view)
{
    for (int i = 0; i < 2; ++i) view->editors[i]->scroll_peer = view->split ? view->editors[!i] : NULL;
    wui_tk_widget_set_hidden(&view->editors[0]->widget, !view->split);
    wui_tk_widget_set_hidden(view->divider, !view->split);
}

/* Builds the rows and shows them. Restores the caret and the scroll position
 * from anchors, or starts at the first change without them. */
static bool show_rows(struct wsap_diff_view *view, const struct row_anchor *caret,
                      const struct row_anchor *top)
{
    struct diff_rows rows = {0};
    struct editor_document *documents[2] = {0};
    bool ok = build_rows(view, &rows);
    for (int i = 0; ok && i < 2; ++i) {
        documents[i] = view->split || i ? build_document(view, &rows, i)
                                        : editor_document_create_snapshot("", 0);
        ok = documents[i];
    }
    if (!ok) {
        clear_rows(&rows);
        editor_document_destroy(documents[0]);
        editor_document_destroy(documents[1]);
        return false;
    }
    clear_rows(&view->rows);
    view->rows = rows;
    index_rows(view);
    view->decor.columns = view->split ? 1 : 2;
    view->decor.max_number = 1;
    for (size_t i = 0; i < view->diff.file_count; ++i)
        for (int side = 0; side < 2; ++side)
            if (view->diff.files[i].sides[side].line_count > view->decor.max_number)
                view->decor.max_number = view->diff.files[i].sides[side].line_count;
    link_editors(view);
    for (int i = 0; i < 2; ++i) {
        wsap_editor_view_set_document(view->editors[i], documents[i], true);
        view->editors[i]->read_only = true;
        if (view->split || i) mark_changes(view, i);
    }
    ++view->decor.generation;

    wsap_editor_view *editor = view->editors[view->active];
    if (caret) {
        uint32_t row = find_anchor(view, caret);
        wsap_editor_view_set_caret(editor, row, caret->column);
        /* A caret outside the visible part would move the text that is read. */
        bool visible = caret->offset >= 0 && caret->offset < editor->widget.bounds.height;
        const struct row_anchor *anchor = visible ? caret : top;
        wsap_editor_view_scroll_line_to(editor, visible ? row : find_anchor(view, top), anchor->offset);
    } else if (view->change_count && view->change_rows[0] != WSAP_DIFF_NONE) {
        wsap_editor_view_set_caret(editor, view->change_rows[0], 0);
    }
    view->change = change_at(view, caret_row(view, NULL));
    sync_toolbar(view);
    return true;
}

static bool rebuild(struct wsap_diff_view *view)
{
    uint64_t column;
    uint32_t row = caret_row(view, &column);
    struct row_anchor caret = make_anchor(view, row);
    caret.column = column;
    int top_row = view->editors[view->active]->scroll_y_lines;
    if (top_row < 0 || (size_t)top_row >= view->rows.count) top_row = 0;
    struct row_anchor top = make_anchor(view, (uint32_t)top_row);
    bool ok = show_rows(view, &caret, &top);
    if (ok && view->host.moved) view->host.moved(view->host.ud, view);
    return ok;
}

static void free_file_states(struct file_state *files, size_t count)
{
    for (size_t i = 0; files && i < count; ++i)
        for (int side = 0; side < 2; ++side) wsap_syntax_destroy(files[i].syntax[side]);
    free(files);
}

static void show_commit(struct wsap_diff_view *view)
{
    const struct wsap_diff_commit *commit = view->diff.commit;
    wui_tk_widget_set_hidden(view->commit_box, !commit);
    if (!commit) return;
    wui_tk_label_set_textf(view->commit_meta, "%.10s   %s   %s%s%s", commit->hash, commit->author, commit->date,
                           commit->parents ? "   Merge of " : "", commit->parents ? commit->parents : "");
    wui_tk_label_set_text(view->commit_message, commit->message);
}

bool wsap_diff_view_set_diff(struct wsap_diff_view *view, struct wsap_diff *diff)
{
    struct file_state *files = calloc(diff->file_count ? diff->file_count : 1, sizeof(*files));
    uint32_t changes = 0;
    for (size_t i = 0; files && i < diff->file_count; ++i) {
        files[i].first_change = changes;
        if (i < view->diff.file_count) files[i].collapsed = view->files[i].collapsed;
        if (diff->files[i].hunk_count > UINT32_MAX - changes) {
            free(files);
            return false;
        }
        changes += diff->files[i].hunk_count;
    }
    uint32_t *change_rows = calloc(changes ? changes : 1, sizeof(*change_rows));
    if (!files || !change_rows) {
        free(files);
        free(change_rows);
        return false;
    }

    uint64_t column = 0;
    struct row_anchor caret = {0}, top = {0};
    /* An empty diff has only a placeholder. New changes start at the first
     * changed row so line commands never point at its preceding context. */
    bool anchored = view->loaded && view->diff.file_count && view->origin != WSAP_DIFF_PREVIEW;
    if (anchored) {
        caret = make_anchor(view, caret_row(view, &column));
        caret.column = column;
        int first = view->editors[view->active]->scroll_y_lines;
        if (first < 0 || (size_t)first >= view->rows.count) first = 0;
        top = make_anchor(view, (uint32_t)first);
    }
    struct wsap_diff old = view->diff;
    struct file_state *old_files = view->files;
    uint32_t *old_change_rows = view->change_rows, old_count = view->change_count;
    view->diff = *diff;
    view->files = files;
    view->change_rows = change_rows;
    view->change_count = changes;
    if (!show_rows(view, anchored ? &caret : NULL, &top)) {
        view->diff = old;
        view->files = old_files;
        view->change_rows = old_change_rows;
        view->change_count = old_count;
        free(change_rows);
        free(files);
        return false;
    }
    *diff = (struct wsap_diff){0};
    free_file_states(old_files, old.file_count);
    free(old_change_rows);
    wsap_diff_clear(&old);
    view->loaded = true;
    show_commit(view);
    if (view->host.moved) view->host.moved(view->host.ud, view);
    return true;
}

/* Row descriptions ------------------------------------------------------- */

static void describe_row(void *ud, const wsap_editor_view *editor, uint32_t line, struct wsap_row_info *out)
{
    const struct wsap_diff_view *view = ud;
    *out = (struct wsap_row_info){ .kind = WSAP_ROW_NOTE };
    if (line >= view->rows.count) return;
    const struct diff_row *row = &view->rows.items[line];
    int index = editor_index(view, editor);
    out->selected = row->change != WSAP_DIFF_NONE && row->change == view->change;
    if (view->split && !(row->sides >> index & 1)) {
        out->kind = WSAP_ROW_FILLER;
        return;
    }
    out->kind = view->split && row->block != WSAP_DIFF_NONE
        ? index ? WSAP_ROW_ADDED : WSAP_ROW_REMOVED : (enum wsap_row_kind)row->kind;
    out->collapsed = row->kind == WSAP_ROW_GAP ||
                     (row->kind == WSAP_ROW_HEADER && view->files[row->file].collapsed);
    if (row->kind > WSAP_ROW_REMOVED) return;
    for (int side = 0; side < 2; ++side) {
        if (view->split && side != index) continue;
        if (row->lines[side] != WSAP_DIFF_NONE) out->numbers[view->split ? 0 : side] = row->lines[side] + 1;
    }
}

static size_t describe_spans(void *ud, const wsap_editor_view *editor, uint32_t line,
                             struct wsap_row_span *out, size_t max)
{
    struct wsap_diff_view *view = ud;
    if (line >= view->rows.count) return 0;
    const struct diff_row *row = &view->rows.items[line];
    int side = row->block == WSAP_DIFF_NONE ? -1 : row_side(view, row, editor_index(view, editor));
    if (side < 0) return 0;
    size_t found, count = 0;
    const struct wsap_diff_span *words = wsap_diff_line_words(&view->diff.files[row->file], row->block, side,
                                                              row->lines[side], &found);
    for (; count < found && count < max; ++count)
        out[count] = (struct wsap_row_span){ words[count].start, words[count].end };
    return count;
}

static struct wsap_syntax *file_syntax(struct wsap_diff_view *view, uint32_t index, int side)
{
    struct file_state *state = &view->files[index];
    if (!state->parsed[side]) state->syntax[side] = wsap_diff_file_parse(&view->diff.files[index], side);
    state->parsed[side] = true;
    return state->syntax[side];
}

static size_t header_tokens(const struct wsap_diff_file *file, struct wsap_tok *out, size_t max)
{
    size_t cap = strlen(file->paths[0]) + strlen(file->paths[1]) + 96;
    char *text = malloc(cap);
    if (!text || max < 4) {
        free(text);
        return 0;
    }
    uint32_t ends[4], start = 0;
    format_header(file, text, cap, ends);
    free(text);
    static const uint8_t kinds[4] = { WSAP_TOK_HEADING, WSAP_TOK_COMMENT, WSAP_TOK_ERROR, WSAP_TOK_STRING };
    size_t count = 0;
    for (int i = 0; i < 4; start = ends[i++])
        if (ends[i] > start) out[count++] = (struct wsap_tok){ .start = start, .len = ends[i] - start, .kind = kinds[i] };
    return count;
}

static size_t describe_tokens(void *ud, const wsap_editor_view *editor, uint32_t line, const char *bytes,
                              uint32_t length, struct wsap_tok *out, size_t max)
{
    struct wsap_diff_view *view = ud;
    if (line >= view->rows.count) return 0;
    const struct diff_row *row = &view->rows.items[line];
    if (row->kind == WSAP_ROW_HEADER) return header_tokens(&view->diff.files[row->file], out, max);
    int side = row_side(view, row, editor_index(view, editor));
    struct wsap_syntax *syntax = side < 0 ? NULL : file_syntax(view, row->file, side);
    return syntax ? wsap_syntax_tokens_for_line(syntax, row->lines[side],
                                                view->diff.files[row->file].sides[side].starts[row->lines[side]],
                                                length, bytes, out, max) : 0;
}

static uint32_t sticky_row(void *ud, const wsap_editor_view *editor, uint32_t line)
{
    (void)editor;
    const struct wsap_diff_view *view = ud;
    uint32_t file = line < view->rows.count ? view->rows.items[line].file : WSAP_DIFF_NONE;
    return file == WSAP_DIFF_NONE ? UINT32_MAX : view->files[file].header;
}

/* Input ------------------------------------------------------------------ */

static void show_gap(struct wsap_diff_view *view, uint32_t index)
{
    const struct diff_row *row = &view->rows.items[index];
    if (view->shown_count == view->shown_cap) {
        size_t cap = view->shown_cap ? view->shown_cap * 2 : 8;
        struct shown_range *grown = realloc(view->shown, cap * sizeof(*grown));
        if (!grown) return;
        view->shown = grown;
        view->shown_cap = cap;
    }
    /* One line is enough to find the range again after the file changes. */
    view->shown[view->shown_count++] =
        (struct shown_range){ row->file, row->lines[1], row->lines[1] + 1 };
    /* Keep the row where it was clicked, so the lines open below the pointer. */
    wsap_editor_view_set_caret(view->editors[view->active], index, 0);
    if (!rebuild(view)) --view->shown_count;
}

/* The line of the new version at a row, or the one that follows removed lines. */
static uint32_t line_to_open(const struct wsap_diff_view *view, uint32_t index)
{
    uint32_t file = view->rows.items[index].file, line = 1;
    for (size_t i = index; i < view->rows.count && view->rows.items[i].file == file; ++i) {
        const struct diff_row *row = &view->rows.items[i];
        if (row->lines[1] != WSAP_DIFF_NONE) return row->lines[1] + 1;
    }
    for (size_t i = index; i-- > 0 && view->rows.items[i].file == file;)
        if (view->rows.items[i].lines[1] != WSAP_DIFF_NONE) return view->rows.items[i].lines[1] + 1;
    return line;
}

static void open_row(struct wsap_diff_view *view, uint32_t index)
{
    const struct wsap_diff_file *file = file_at(view, index);
    if (view->origin != WSAP_DIFF_PREVIEW && file && view->host.open_file)
        view->host.open_file(view->host.ud, file->paths[1], line_to_open(view, index));
}

static bool activate_row(void *ud, wsap_editor_view *editor, uint32_t line, enum wsap_row_input input)
{
    (void)editor;
    struct wsap_diff_view *view = ud;
    if (line >= view->rows.count) return false;
    const struct diff_row *row = &view->rows.items[line];
    if (row->kind == WSAP_ROW_GAP) {
        show_gap(view, line);
        return true;
    }
    if (input == WSAP_ROW_OPEN) {
        if (row->file == WSAP_DIFF_NONE) return false;
        open_row(view, line);
        return true;
    }
    if (row->kind != WSAP_ROW_HEADER || input == WSAP_ROW_CLICK) return false;
    struct file_state *state = &view->files[row->file];
    state->collapsed = !state->collapsed;
    /* The sticky header stands for lines above the view, which go away. */
    wsap_editor_view_set_caret(view->editors[view->active], line, 0);
    if (!rebuild(view)) state->collapsed = !state->collapsed;
    return true;
}

static void editor_focused(void *ud, wsap_editor_view *editor)
{
    struct wsap_diff_view *view = ud;
    int index = editor_index(view, editor);
    if (index == view->active || (!view->split && !index)) return;
    view->active = index;
    repaint(view);
    sync_position(view);
    if (view->host.editor_changed) view->host.editor_changed(view->host.ud, view);
}

static void caret_moved(void *ud, wsap_editor_view *editor)
{
    struct wsap_diff_view *view = ud;
    if (!view->loaded || editor != view->editors[view->active]) return;
    sync_position(view);
    if (view->host.moved) view->host.moved(view->host.ud, view);
}

static void step_cb(wui_tk_button *button, void *ud)
{
    struct wsap_diff_view *view = ud;
    wsap_diff_view_step(view, button == view->next ? 1 : -1);
    wui_tk_widget_focus(&view->editors[view->active]->widget);
}

static void command_cb(wui_tk_button *button, void *ud)
{
    struct wsap_diff_view *view = ud;
    wui_tk_widget_focus(&view->editors[view->active]->widget);
    enum wsap_diff_command command = button == view->lines ? WSAP_DIFF_COMMAND_LINES :
        button == view->stage ? WSAP_DIFF_COMMAND_STAGE : WSAP_DIFF_COMMAND_DISCARD;
    if (view->host.command) view->host.command(view->host.ud, view, command);
}

static void open_cb(wui_tk_button *button, void *ud)
{
    (void)button;
    struct wsap_diff_view *view = ud;
    if (view->rows.count) open_row(view, caret_row(view, NULL));
}

static void expand_cb(wui_tk_button *button, void *ud)
{
    (void)button;
    struct wsap_diff_view *view = ud;
    wsap_diff_view_toggle_unchanged(view);
    wui_tk_widget_focus(&view->editors[view->active]->widget);
}

static void layout_cb(wui_tk_button *button, void *ud)
{
    struct wsap_diff_view *view = ud;
    bool split = button == view->layouts[1];
    if (split != view->split) {
        wsap_diff_view_set_split(view, split);
        if (view->host.layout_changed) view->host.layout_changed(view->host.ud, split);
    }
    wui_tk_widget_focus(&view->editors[view->active]->widget);
}

/* Construction ----------------------------------------------------------- */

static wui_tk_button *add_button(struct wsap_diff_view *view, wui_tk_widget *parent, const char *text,
                                 const char *class_name, wui_tk_button_click_fn callback)
{
    wui_tk_button *button = wui_tk_button_new(parent, text);
    if (!button) return NULL;
    wui_tk_widget_set_class(wui_tk_button_widget(button), class_name);
    wui_tk_button_on_click(button, callback, view);
    return button;
}

static wui_tk_button *add_icon_button(struct wsap_diff_view *view, wui_tk_widget *parent, const char *text,
                                      wsap_icon_id icon, wui_tk_button_click_fn callback)
{
    wui_tk_button *button = add_button(view, parent, text, "ide-icon-btn", callback);
    if (button) wsap_icon_set_button(view->icons, button, icon);
    return button;
}

static wui_tk_label *add_label(wui_tk_widget *parent, const char *class_name, wui_tk_label_wrap wrap)
{
    wui_tk_label *label = wui_tk_label_new(parent, "");
    if (!label) return NULL;
    wui_tk_widget_set_class(wui_tk_label_widget(label), class_name);
    wui_tk_label_set_wrap(label, wrap);
    return label;
}

static bool build_widgets(struct wsap_diff_view *view)
{
    view->root = wui_tk_column_new(NULL);
    if (!view->root) return false;
    wui_tk_widget_set_class(view->root, "ide-diff");
    wui_tk_widget *bar = wui_tk_row_new(view->root);
    if (!bar) return false;
    wui_tk_widget_set_class(bar, "ide-diff-bar");
    view->previous = add_icon_button(view, bar, "Previous Change", WSAP_ICON_ARROW_UP, step_cb);
    view->next = add_icon_button(view, bar, "Next Change", WSAP_ICON_ARROW_DOWN, step_cb);
    view->position = add_label(bar, "ide-diff-position", WUI_TK_LABEL_CLIP);
    view->path = add_label(bar, "ide-diff-path", WUI_TK_LABEL_ELLIPSIS);
    view->deletions = add_label(bar, "ide-git-deletions", WUI_TK_LABEL_CLIP);
    view->additions = add_label(bar, "ide-git-additions", WUI_TK_LABEL_CLIP);
    view->lines = add_button(view, bar, "Stage Lines", "ide-btn-compact", command_cb);
    view->stage = add_button(view, bar, "Stage Hunk", "ide-btn-compact", command_cb);
    view->discard = add_button(view, bar, "Discard", "ide-btn-compact", command_cb);
    view->open = add_icon_button(view, bar, "Open File", WSAP_ICON_OPEN_IN_TAB, open_cb);
    view->expand = add_icon_button(view, bar, "Show Unchanged Lines", WSAP_ICON_EXPAND, expand_cb);
    wui_tk_widget *layouts = wui_tk_row_new(bar);
    if (!layouts) return false;
    wui_tk_widget_set_class(layouts, "ide-seg-group");
    view->layouts[0] = add_button(view, layouts, "Unified", "ide-seg-btn", layout_cb);
    view->layouts[1] = add_button(view, layouts, "Split", "ide-seg-btn", layout_cb);

    view->commit_box = wui_tk_column_new(view->root);
    if (!view->commit_box) return false;
    wui_tk_widget_set_class(view->commit_box, "ide-diff-commit");
    wui_tk_widget_set_hidden(view->commit_box, true);
    view->commit_message = add_label(view->commit_box, "ide-diff-message", WUI_TK_LABEL_WRAP_WORD);
    view->commit_meta = add_label(view->commit_box, "ide-diff-meta", WUI_TK_LABEL_WRAP_WORD);
    wui_tk_label_set_selectable(view->commit_message, true);
    wui_tk_label_set_selectable(view->commit_meta, true);

    wui_tk_widget *body = wui_tk_row_new(view->root);
    if (!body) return false;
    wui_tk_widget_set_class(body, "ide-diff-body");
    if (!wui_tk_widget_add_child(body, &view->editors[0]->widget)) return false;
    view->divider = wui_tk_column_new(body);
    if (!view->divider) return false;
    wui_tk_widget_set_class(view->divider, "ide-diff-divider");
    return wui_tk_widget_add_child(body, &view->editors[1]->widget) &&
           view->previous && view->next && view->stage && view->lines && view->discard && view->open && view->expand &&
           view->layouts[0] && view->layouts[1] && view->position && view->path && view->deletions &&
           view->additions && view->commit_meta && view->commit_message;
}

static void release_editor(wui_tk_retired_storage *storage)
{
    wsap_editor_view *editor = WUI_TK_CONTAINER_OF(storage, wsap_editor_view, retired);
    wsap_editor_view_destroy(editor);
    free(editor);
}

static void release_view(wui_tk_retired_storage *storage)
{
    struct wsap_diff_view *view = WUI_TK_CONTAINER_OF(storage, struct wsap_diff_view, retired);
    clear_rows(&view->rows);
    free_file_states(view->files, view->diff.file_count);
    wsap_diff_clear(&view->diff);
    free(view->change_rows);
    free(view->shown);
    free(view);
}

void wsap_diff_view_destroy(struct wsap_diff_view *view)
{
    if (!view) return;
    view->host = (struct wsap_diff_view_host){0};
    for (int i = 0; i < 2; ++i) {
        wsap_editor_view *editor = view->editors[i];
        if (!editor) continue;
        editor->decor = NULL;
        editor->scroll_peer = NULL;
        wui_tk_widget_destroy(&editor->widget);
        editor->retired.release = release_editor;
        wui_tk_widget_storage_retire(&editor->retired);
    }
    wui_tk_widget_destroy(view->root);
    view->retired.release = release_view;
    wui_tk_widget_storage_retire(&view->retired);
}

struct wsap_diff_view *wsap_diff_view_create(enum wsap_diff_origin origin, bool split,
                                             const struct wsap_diff_view_host *host,
                                             const wsap_theme *theme, wui_tk_font_session *fonts,
                                             wsap_icon_cache *icons, float font_size)
{
    struct wsap_diff_view *view = calloc(1, sizeof(*view));
    if (!view) return NULL;
    view->origin = origin;
    view->host = *host;
    view->theme = theme;
    view->icons = icons;
    view->split = split;
    view->active = 1;
    view->change = WSAP_DIFF_NONE;
    view->decor = (struct wsap_row_decor){
        .ud = view, .columns = split ? 1 : 2, .max_number = 1, .row = describe_row, .spans = describe_spans,
        .tokens = describe_tokens, .sticky = sticky_row, .activate = activate_row,
        .focused = editor_focused, .moved = caret_moved,
    };
    for (int i = 0; i < 2; ++i) {
        wsap_editor_view *editor = calloc(1, sizeof(*editor));
        if (!editor || !wsap_editor_view_init(editor, NULL, true, theme, fonts, font_size)) {
            free(editor);
            wsap_diff_view_destroy(view);
            return NULL;
        }
        view->editors[i] = editor;
        editor->read_only = true;
        editor->icon_cache = icons;
        editor->decor = &view->decor;
    }
    if (!build_widgets(view)) {
        wsap_diff_view_destroy(view);
        return NULL;
    }
    link_editors(view);
    return view;
}

/* Interface -------------------------------------------------------------- */

wui_tk_widget *wsap_diff_view_widget(struct wsap_diff_view *view)
{
    return view->root;
}

const struct wsap_diff *wsap_diff_view_diff(const struct wsap_diff_view *view)
{
    return &view->diff;
}

wsap_editor_view *wsap_diff_view_editor(const struct wsap_diff_view *view)
{
    return view->editors[view->active];
}

wsap_editor_view *wsap_diff_view_side(const struct wsap_diff_view *view, int side)
{
    return view->editors[side];
}

void wsap_diff_view_sync(struct wsap_diff_view *view, bool soft_wrap)
{
    view->soft_wrap = soft_wrap;
    for (int i = 0; i < 2; ++i) {
        wsap_editor_view *editor = view->editors[i];
        /* Wrapped lines would put the two versions out of step. */
        editor->soft_wrap = soft_wrap && !view->split;
        editor->show_inlay_hints = false;
        editor->inline_blame_enabled = false;
        /* Distances to the caret mean nothing across two versions. */
        if (editor->line_numbers) editor->line_numbers = 1;
        wsap_editor_view_set_show_minimap(editor, false);
        wui_tk_widget_invalidate_flags(&editor->widget, WUI_TK_WIDGET_INVALIDATE_LAYOUT |
                                                        WUI_TK_WIDGET_INVALIDATE_PAINT);
    }
}

void wsap_diff_view_set_theme(struct wsap_diff_view *view, const wsap_theme *theme)
{
    view->theme = theme;
    for (int i = 0; i < 2; ++i) wsap_editor_view_set_theme(view->editors[i], theme);
    repaint(view);
    sync_toolbar(view);
}

bool wsap_diff_view_split(const struct wsap_diff_view *view)
{
    return view->split;
}

void wsap_diff_view_set_split(struct wsap_diff_view *view, bool split)
{
    if (split == view->split) return;
    if (!view->loaded) {
        view->split = split;
        link_editors(view);
        wsap_diff_view_sync(view, view->soft_wrap);
        return;
    }
    uint64_t column;
    struct row_anchor caret = make_anchor(view, caret_row(view, &column));
    caret.column = column;
    int top_row = view->editors[view->active]->scroll_y_lines;
    if (top_row < 0 || (size_t)top_row >= view->rows.count) top_row = 0;
    struct row_anchor top = make_anchor(view, (uint32_t)top_row);
    int active = view->active;
    view->split = split;
    view->active = 1;
    wsap_diff_view_sync(view, view->soft_wrap);
    if (!show_rows(view, &caret, &top)) {
        view->split = !split;
        view->active = active;
        wsap_diff_view_sync(view, view->soft_wrap);
        return;
    }
    if (active != view->active && view->host.editor_changed) view->host.editor_changed(view->host.ud, view);
}

bool wsap_diff_view_step(struct wsap_diff_view *view, int direction)
{
    if (!view->rows.count) return false;
    uint32_t row = caret_row(view, NULL), target = WSAP_DIFF_NONE, wrapped = WSAP_DIFF_NONE;
    for (uint32_t i = 0; i < view->change_count; ++i) {
        uint32_t index = direction > 0 ? i : view->change_count - 1 - i, start = view->change_rows[index];
        if (start == WSAP_DIFF_NONE) continue;
        if (wrapped == WSAP_DIFF_NONE) wrapped = start;
        if (direction > 0 ? start > row : start < row) {
            target = start;
            break;
        }
    }
    if (target == WSAP_DIFF_NONE) target = wrapped;
    if (target == WSAP_DIFF_NONE) return false;
    wsap_editor_view *editor = view->editors[view->active];
    wsap_editor_view_set_caret(editor, target, 0);
    int height = editor->widget.bounds.height, offset = wsap_editor_view_line_offset(editor, target);
    int lh = editor->line_h > 0 ? editor->line_h : 1;
    /* Whole lines above the change keep the first one from being cut off. */
    if (offset < 2 * lh || offset > height / 2)
        wsap_editor_view_scroll_line_to(editor, target, (height / 4 / lh) * lh);
    sync_position(view);
    if (view->host.moved) view->host.moved(view->host.ud, view);
    return true;
}

void wsap_diff_view_toggle_unchanged(struct wsap_diff_view *view)
{
    if (!view->loaded) return;
    bool show = view->gaps > 0, old = view->show_all;
    size_t old_count = view->shown_count;
    if (!show && !old && !old_count) return;
    view->show_all = show;
    view->shown_count = 0;
    if (rebuild(view)) return;
    view->show_all = old;
    view->shown_count = old_count;
}

const struct wsap_diff_file *wsap_diff_view_current(const struct wsap_diff_view *view, uint32_t *hunk)
{
    *hunk = WSAP_DIFF_NONE;
    if (view->change == WSAP_DIFF_NONE) return view->rows.count ? file_at(view, caret_row(view, NULL)) : NULL;
    size_t file = 0;
    while (file + 1 < view->diff.file_count && view->files[file + 1].first_change <= view->change) ++file;
    /* Git cannot apply part of a conflict, and an untracked file has no version to restore. */
    if (view->diff.files[file].status != WSAP_DIFF_FILE_CONFLICTED && !view->diff.files[file].untracked)
        *hunk = view->change - view->files[file].first_change;
    return &view->diff.files[file];
}

const struct wsap_diff_file *wsap_diff_view_position(const struct wsap_diff_view *view, uint32_t *line)
{
    *line = 0;
    if (!view->rows.count) return NULL;
    const struct diff_row *row = &view->rows.items[caret_row(view, NULL)];
    int side = row_side(view, row, view->active);
    if (side >= 0) *line = row->lines[side] + 1;
    return row->file == WSAP_DIFF_NONE ? NULL : &view->diff.files[row->file];
}
