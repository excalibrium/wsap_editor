#define _POSIX_C_SOURCE 200809L

#include "ui/preview/change.h"

#include "ide/diff.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PREVIEW_CONTEXT 2u
#define PREVIEW_ROW_LIMIT 400u
#define PREVIEW_LINE_LIMIT 1000u
/* Colors need a parse of the whole file. */
#define PREVIEW_PARSE_LIMIT (2u * 1024u * 1024u)

static void clear_row(struct wsap_preview_row *row)
{
    free(row->text);
    free(row->tokens);
    free(row->spans);
}

void wsap_change_preview_clear(struct wsap_change_preview *preview)
{
    if (!preview) return;
    for (size_t i = 0; i < preview->count; ++i) clear_row(&preview->rows[i]);
    free(preview->rows);
    *preview = (struct wsap_change_preview){0};
}

static struct wsap_preview_row *push_row(struct wsap_change_preview *preview, enum wsap_row_kind kind)
{
    if (preview->count == preview->cap) {
        size_t cap = preview->cap ? preview->cap * 2 : 16;
        struct wsap_preview_row *grown = realloc(preview->rows, cap * sizeof(*grown));
        if (!grown) return NULL;
        preview->rows = grown;
        preview->cap = cap;
    }
    struct wsap_preview_row *row = &preview->rows[preview->count++];
    *row = (struct wsap_preview_row){ .kind = kind };
    return row;
}

bool wsap_change_preview_add_row(struct wsap_change_preview *preview, enum wsap_row_kind kind,
                                 const char *text)
{
    if (!preview || !text) return false;
    char *copy = strdup(text);
    if (!copy) return false;
    struct wsap_preview_row *row = push_row(preview, kind);
    if (!row) {
        free(copy);
        return false;
    }
    row->text = copy;
    row->length = (uint32_t)strlen(copy);
    return true;
}

struct preview_source {
    struct wsap_diff_file *file;
    struct wsap_syntax *syntax[2];
    uint32_t tab_size;
};

/* Copies one line with its colors and changed words. Expanding tabs moves the
 * bytes after them, so offsets are translated through at[]. */
static bool add_line(struct wsap_change_preview *preview, const struct preview_source *source,
                     int side, uint32_t line, enum wsap_row_kind kind,
                     const struct wsap_diff_words *words, size_t *next_word)
{
    size_t length = 0;
    const struct wsap_diff_side *text = &source->file->sides[side];
    const char *bytes = wsap_diff_side_line(text, line, &length);
    struct wsap_preview_row *row = push_row(preview, kind);
    if (!row) return false;
    if (length > PREVIEW_LINE_LIMIT) {
        length = PREVIEW_LINE_LIMIT;
        while (length && ((unsigned char)bytes[length] & 0xC0) == 0x80) --length;
    }
    uint32_t at[PREVIEW_LINE_LIMIT + 1];
    size_t cap = length * source->tab_size + 1;
    row->text = malloc(cap);
    if (!row->text) return false;
    uint32_t n = 0, column = 0;
    for (size_t i = 0; i < length; ++i) {
        at[i] = n;
        if (bytes[i] == '\t') {
            do row->text[n++] = ' ';
            while (++column % source->tab_size);
        } else {
            row->text[n++] = bytes[i];
            if (((unsigned char)bytes[i] & 0xC0) != 0x80) ++column;
        }
    }
    at[length] = n;
    row->text[n] = '\0';
    row->length = n;

    if (source->syntax[side] && length) {
        struct wsap_tok tokens[256];
        size_t count = wsap_syntax_tokens_for_line(source->syntax[side], line, text->starts[line],
                                                   (uint32_t)length, bytes, tokens, 256);
        row->tokens = count ? malloc(count * sizeof(*row->tokens)) : NULL;
        if (count && !row->tokens) return false;
        for (size_t i = 0; i < count; ++i) {
            size_t end = (size_t)tokens[i].start + tokens[i].len;
            if (tokens[i].start >= length) break;
            if (end > length) end = length;
            row->tokens[row->token_count++] = (struct wsap_tok){
                .start = at[tokens[i].start], .len = at[end] - at[tokens[i].start], .kind = tokens[i].kind,
            };
        }
    }
    if (words) {
        while (*next_word < words->counts[side] && words->spans[side][*next_word].line < line) ++*next_word;
        size_t first = *next_word;
        while (*next_word < words->counts[side] && words->spans[side][*next_word].line == line) ++*next_word;
        size_t count = *next_word - first;
        row->spans = count ? malloc(count * sizeof(*row->spans)) : NULL;
        if (count && !row->spans) return false;
        for (size_t i = first; i < *next_word; ++i) {
            const struct wsap_diff_span *span = &words->spans[side][i];
            if (span->start >= length) break;
            if (span->end < span->start) continue;
            row->spans[row->span_count++] = (struct wsap_row_span){
                at[span->start], at[span->end < length ? span->end : length] };
        }
    }
    return true;
}

/* Removes the indentation that every line of code in rows first to end shares. */
static void remove_common_indent(struct wsap_change_preview *preview, size_t first, size_t end_row)
{
    uint32_t common = UINT32_MAX;
    for (size_t i = first; i < end_row; ++i) {
        const struct wsap_preview_row *row = &preview->rows[i];
        if (row->kind > WSAP_ROW_REMOVED) continue;
        uint32_t indent = (uint32_t)strspn(row->text, " ");
        if (indent < row->length && indent < common) common = indent;
    }
    if (!common || common == UINT32_MAX) return;
    for (size_t i = first; i < end_row; ++i) {
        struct wsap_preview_row *row = &preview->rows[i];
        if (row->kind > WSAP_ROW_REMOVED) continue;
        uint32_t cut = common < row->length ? common : row->length;
        memmove(row->text, row->text + cut, row->length - cut + 1);
        row->length -= cut;
        for (size_t j = 0; j < row->token_count; ++j) {
            struct wsap_tok *token = &row->tokens[j];
            uint32_t end = token->start + token->len;
            token->start = token->start > cut ? token->start - cut : 0;
            token->len = end > cut ? end - cut - token->start : 0;
        }
        for (size_t j = 0; j < row->span_count; ++j) {
            struct wsap_row_span *span = &row->spans[j];
            span->start = span->start > cut ? span->start - cut : 0;
            span->end = span->end > cut ? span->end - cut : 0;
        }
    }
}

static bool add_changes(struct wsap_change_preview *preview, const struct preview_source *source)
{
    struct wsap_diff_file *file = source->file;
    size_t limit = preview->count + PREVIEW_ROW_LIMIT, left = file->deletions + file->additions;
    uint32_t shown = 0; /* First new line that no row covers yet. */
    for (size_t i = 0; i < file->block_count; ++i) {
        const struct wsap_diff_block *block = &file->blocks[i];
        uint32_t start = block->start[1];
        uint32_t context = start > PREVIEW_CONTEXT ? start - PREVIEW_CONTEXT : 0;
        if (context < shown) context = shown;
        else if (i && context > shown && !wsap_change_preview_add_row(preview, WSAP_ROW_GAP, "\u22ef"))
            return false;
        for (; context < start; ++context)
            if (!add_line(preview, source, 1, context, WSAP_ROW_CONTEXT, NULL, NULL)) return false;
        const struct wsap_diff_words *words = wsap_diff_block_words(file, i);
        for (int side = 0; side < 2; ++side) {
            size_t word = 0;
            for (uint32_t line = 0; line < block->count[side]; ++line, --left) {
                if (preview->count >= limit) {
                    char text[64];
                    snprintf(text, sizeof(text), "%zu more changed lines", left);
                    return wsap_change_preview_add_row(preview, WSAP_ROW_NOTE, text);
                }
                if (!add_line(preview, source, side, block->start[side] + line,
                              side ? WSAP_ROW_ADDED : WSAP_ROW_REMOVED, words, &word)) return false;
            }
            const struct wsap_diff_side *text = &file->sides[side];
            if (block->count[side] && block->start[side] + block->count[side] == text->line_count &&
                wsap_diff_side_unterminated(text) &&
                !wsap_change_preview_add_row(preview, WSAP_ROW_NOTE, "No newline at end of file")) return false;
        }
        shown = start + block->count[1];
        uint32_t next = i + 1 < file->block_count ? file->blocks[i + 1].start[1] : file->sides[1].line_count;
        uint32_t stop = shown <= UINT32_MAX - PREVIEW_CONTEXT ? shown + PREVIEW_CONTEXT : UINT32_MAX;
        for (; shown < next && shown < stop; ++shown)
            if (!add_line(preview, source, 1, shown, WSAP_ROW_CONTEXT, NULL, NULL)) return false;
    }
    return true;
}

bool wsap_change_preview_add_file(struct wsap_change_preview *preview, const char *name,
                                  char *before, size_t before_length,
                                  char *after, size_t after_length,
                                  enum wsap_lang lang, uint32_t tab_size)
{
    struct wsap_diff_file file = {0};
    uint32_t clamped_tab = tab_size ? (tab_size > 16u ? 16u : tab_size) : 4u;
    struct preview_source source = { .file = &file, .tab_size = clamped_tab };
    bool ok = wsap_diff_side_set(&file.sides[0], before, before_length);
    if (ok) ok = wsap_diff_side_set(&file.sides[1], after, after_length);
    else free(after);
    if (ok) ok = wsap_diff_file_compare(&file);
    if (ok && name) ok = wsap_change_preview_add_row(preview, WSAP_ROW_HEADER, name);
    if (ok && !file.block_count) {
        ok = wsap_change_preview_add_row(preview, WSAP_ROW_NOTE, "No changes");
    } else if (ok) {
        for (int side = 0; side < 2; ++side) {
            if (file.sides[side].length > PREVIEW_PARSE_LIMIT) continue;
            source.syntax[side] = wsap_syntax_create(lang);
            if (source.syntax[side])
                wsap_syntax_parse(source.syntax[side], file.sides[side].text, file.sides[side].length);
        }
        size_t first = preview->count;
        ok = add_changes(preview, &source);
        for (size_t end = first; ok && end <= preview->count; ++end) {
            if (end < preview->count && preview->rows[end].kind != WSAP_ROW_GAP) continue;
            remove_common_indent(preview, first, end);
            first = end + 1;
        }
        wsap_syntax_destroy(source.syntax[0]);
        wsap_syntax_destroy(source.syntax[1]);
    }
    wsap_diff_file_clear(&file);
    return ok;
}
