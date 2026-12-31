#include "ide/diff.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "editor/syntax.h"

/* Comparing words is quadratic in the number of differences. Larger blocks
 * keep their line colors only. */
#define WORD_TOKEN_LIMIT 8192u
#define WORD_EDIT_LIMIT 512
/* Lines that share less than this percentage of their text were rewritten.
 * Marking their few common characters as unchanged would only add noise. */
#define WORD_MIN_COMMON_PERCENT 30u
/* Git looks for a heading over any distance. A bound keeps repainting fast. */
#define HEADING_SCAN_LIMIT 4096u
/* Larger files show without syntax colors. */
#define PARSE_LIMIT (2u * 1024u * 1024u)

static void words_free(struct wsap_diff_words *words)
{
    if (!words) return;
    free(words->spans[0]);
    free(words->spans[1]);
    free(words);
}

void wsap_diff_blocks_free(struct wsap_diff_block *blocks, size_t count)
{
    for (size_t i = 0; i < count; ++i) words_free(blocks[i].words);
    free(blocks);
}

void wsap_diff_file_reset(struct wsap_diff_file *file)
{
    wsap_diff_blocks_free(file->blocks, file->block_count);
    file->blocks = NULL;
    file->block_count = file->block_cap = 0;
    wsap_diff_file_finish(file);
}

void wsap_diff_file_clear(struct wsap_diff_file *file)
{
    if (!file) return;
    for (int side = 0; side < 2; ++side) {
        free(file->paths[side]);
        free(file->sides[side].text);
        free(file->sides[side].starts);
    }
    wsap_diff_blocks_free(file->blocks, file->block_count);
    *file = (struct wsap_diff_file){0};
}

void wsap_diff_clear(struct wsap_diff *diff)
{
    if (!diff) return;
    for (size_t i = 0; i < diff->file_count; ++i) wsap_diff_file_clear(&diff->files[i]);
    free(diff->files);
    if (diff->commit) {
        free(diff->commit->author);
        free(diff->commit->date);
        free(diff->commit->message);
        free(diff->commit->parents);
        free(diff->commit);
    }
    *diff = (struct wsap_diff){0};
}

bool wsap_diff_side_set(struct wsap_diff_side *side, char *text, size_t length)
{
    free(side->text);
    free(side->starts);
    *side = (struct wsap_diff_side){0};
    if (!length) {
        free(text);
        return true;
    }
    size_t lines = 0;
    for (const char *p = text, *end = text + length; p < end; ++lines) {
        const char *newline = memchr(p, '\n', (size_t)(end - p));
        p = newline ? newline + 1 : end;
    }
    uint32_t *starts = (length < UINT32_MAX && lines < SIZE_MAX / sizeof(*starts) - 1u)
        ? malloc((lines + 1) * sizeof(*starts)) : NULL;
    if (!starts) {
        free(text);
        return false;
    }
    size_t n = 0;
    for (const char *p = text, *end = text + length; p < end; ++n) {
        starts[n] = (uint32_t)(p - text);
        const char *newline = memchr(p, '\n', (size_t)(end - p));
        p = newline ? newline + 1 : end;
    }
    starts[n] = (uint32_t)length;
    *side = (struct wsap_diff_side){
        .text = text, .length = length, .starts = starts, .line_count = (uint32_t)lines,
    };
    return true;
}

const char *wsap_diff_side_line(const struct wsap_diff_side *side, uint32_t line, size_t *length)
{
    *length = 0;
    if (line >= side->line_count) return NULL;
    const char *start = side->text + side->starts[line];
    size_t n = side->starts[line + 1] - side->starts[line];
    if (n && start[n - 1] == '\n') {
        --n;
        if (n && start[n - 1] == '\r') --n;
    }
    *length = n;
    return start;
}

bool wsap_diff_file_can_stage_lines(const struct wsap_diff_file *file)
{
    if (!file || !file->block_count || file->omission != WSAP_DIFF_SHOWN ||
        file->status > WSAP_DIFF_FILE_DELETED) return false;
    for (int i = 0; i < 2; ++i)
        if (file->modes[i] && (file->modes[i] & 0170000u) != 0100000u) return false;
    return true;
}

bool wsap_diff_side_unterminated(const struct wsap_diff_side *side)
{
    return side->length && side->text[side->length - 1] != '\n';
}

bool wsap_diff_file_add_block(struct wsap_diff_file *file, uint32_t old_start, uint32_t old_count,
                              uint32_t new_start, uint32_t new_count)
{
    if (file->block_count == file->block_cap) {
        size_t cap = file->block_cap ? file->block_cap * 2 : 16;
        struct wsap_diff_block *next = realloc(file->blocks, cap * sizeof(*next));
        if (!next) return false;
        file->blocks = next;
        file->block_cap = cap;
    }
    file->blocks[file->block_count++] = (struct wsap_diff_block){
        .start = { old_start, new_start }, .count = { old_count, new_count },
    };
    return true;
}

void wsap_diff_file_finish(struct wsap_diff_file *file)
{
    file->hunk_count = 0;
    file->deletions = file->additions = 0;
    for (size_t i = 0; i < file->block_count; ++i) {
        struct wsap_diff_block *block = &file->blocks[i];
        if (i) {
            const struct wsap_diff_block *previous = block - 1;
            uint32_t prev_end = previous->start[0] + previous->count[0];
            uint32_t distance = (prev_end >= previous->start[0] && block->start[0] >= prev_end)
                ? block->start[0] - prev_end : 0u;
            /* Git merges hunks whose context lines touch or overlap. */
            if (distance > 2 * WSAP_DIFF_CONTEXT) ++file->hunk_count;
        }
        block->hunk = file->hunk_count;
        file->deletions += block->count[0];
        file->additions += block->count[1];
    }
    if (file->block_count) ++file->hunk_count;
}

struct word_token {
    const char *text;
    uint32_t line, start, length;
    uint32_t match; /* Token index on the other side, or WSAP_DIFF_NONE. */
};

enum word_class { WORD_SPACE, WORD_NAME, WORD_MARK };

static enum word_class word_class_of(unsigned char c)
{
    if (c == ' ' || c == '\t' || c == '\r' || c == '\f' || c == '\v') return WORD_SPACE;
    if (c == '_' || c >= 0x80 || (c >= '0' && c <= '9') ||
        (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) return WORD_NAME;
    return WORD_MARK;
}

/* Splits a block into names, runs of spaces, and single punctuation marks. An
 * empty token ends each line, so lines can match without their neighbors. */
static struct word_token *tokenize(const struct wsap_diff_side *side, uint32_t first, uint32_t count,
                                   size_t *out_count)
{
    if (count > UINT32_MAX - first) return NULL;
    size_t cap = 256, n = 0;
    struct word_token *tokens = malloc(cap * sizeof(*tokens));
    for (uint32_t line = first; tokens && line < first + count; ++line) {
        size_t length;
        const char *text = wsap_diff_side_line(side, line, &length);
        if (!text) break;
        for (size_t at = 0; at <= length;) {
            size_t end = at;
            if (at < length) {
                enum word_class class = word_class_of((unsigned char)text[at]);
                do ++end;
                while (class != WORD_MARK && end < length &&
                       word_class_of((unsigned char)text[end]) == class);
            }
            if (n == cap) {
                if (n >= WORD_TOKEN_LIMIT) {
                    free(tokens);
                    return NULL;
                }
                struct word_token *next = realloc(tokens, 2 * cap * sizeof(*tokens));
                if (!next) {
                    free(tokens);
                    return NULL;
                }
                tokens = next;
                cap *= 2;
            }
            tokens[n++] = (struct word_token){
                .text = text + at, .line = line, .start = (uint32_t)at,
                .length = (uint32_t)(end - at), .match = WSAP_DIFF_NONE,
            };
            if (at == length) break;
            at = end;
        }
    }
    *out_count = n;
    return tokens;
}

static bool same_token(const struct word_token *a, const struct word_token *b)
{
    return a->length == b->length && !memcmp(a->text, b->text, a->length);
}

/* Myers' shortest edit script. Sets the match of every common token. Returns
 * false when the sides differ by more than WORD_EDIT_LIMIT tokens. */
static bool match_tokens(struct word_token *a, int an, struct word_token *b, int bn)
{
    int head = 0;
    while (head < an && head < bn && same_token(&a[head], &b[head])) {
        a[head].match = b[head].match = (uint32_t)head;
        ++head;
    }
    while (an > head && bn > head && same_token(&a[an - 1], &b[bn - 1])) {
        --an;
        --bn;
        a[an].match = (uint32_t)bn;
        b[bn].match = (uint32_t)an;
    }
    a += head;
    b += head;
    an -= head;
    bn -= head;
    if (!an || !bn) return true;

    int limit = an + bn < WORD_EDIT_LIMIT ? an + bn : WORD_EDIT_LIMIT;
    /* Row d holds the furthest position on diagonals -d through d. */
    size_t cells = ((size_t)limit + 1) * ((size_t)limit + 1);
    int *trace = malloc(cells * sizeof(*trace));
    if (!trace) return false;
#define TRACE(d, k) trace[(size_t)(d) * (size_t)(d) + (size_t)((k) + (d))]
    int found = -1;
    for (int d = 0; d <= limit && found < 0; ++d) {
        for (int k = -d; k <= d; k += 2) {
            int x = 0;
            if (d) {
                bool down = k == -d || (k != d && TRACE(d - 1, k - 1) < TRACE(d - 1, k + 1));
                x = down ? TRACE(d - 1, k + 1) : TRACE(d - 1, k - 1) + 1;
            }
            int y = x - k;
            while (x < an && y < bn && x >= 0 && y >= 0 && same_token(&a[x], &b[y])) ++x, ++y;
            TRACE(d, k) = x;
            if (x >= an && y >= bn) {
                found = d;
                break;
            }
        }
    }
    int x = an, y = bn;
    for (int d = found; d >= 0; --d) {
        int k = x - y, from_x = 0, from_y = 0;
        if (d) {
            bool down = k == -d || (k != d && TRACE(d - 1, k - 1) < TRACE(d - 1, k + 1));
            int from_k = down ? k + 1 : k - 1;
            from_x = TRACE(d - 1, from_k);
            from_y = from_x - from_k;
        }
        while (x > from_x && y > from_y) {
            --x;
            --y;
            a[x].match = (uint32_t)(y + head);
            b[y].match = (uint32_t)(x + head);
        }
        x = from_x;
        y = from_y;
    }
#undef TRACE
    free(trace);
    return found >= 0;
}

static struct word_token *line_tokens(const struct wsap_diff_side *side)
{
    struct word_token *tokens = malloc(((size_t)side->line_count + 1) * sizeof(*tokens));
    for (uint32_t i = 0; tokens && i < side->line_count; ++i) {
        /* Like Git, count a different line ending as a change. */
        tokens[i] = (struct word_token){
            .text = side->text + side->starts[i], .line = i,
            .length = side->starts[i + 1] - side->starts[i], .match = WSAP_DIFF_NONE,
        };
    }
    return tokens;
}

bool wsap_diff_file_compare(struct wsap_diff_file *file)
{
    uint32_t an = file->sides[0].line_count, bn = file->sides[1].line_count;
    if (an > INT_MAX / 2 || bn > INT_MAX / 2) return false;
    struct word_token *a = line_tokens(&file->sides[0]);
    struct word_token *b = line_tokens(&file->sides[1]);
    bool ok = a && b;
    /* A failed match keeps the common lines at both ends, so the block
     * between them still covers every change. */
    if (ok) (void)match_tokens(a, (int)an, b, (int)bn);
    for (uint32_t i = 0, j = 0; ok && (i < an || j < bn);) {
        uint32_t from[2] = { i, j };
        while (i < an && a[i].match == WSAP_DIFF_NONE) ++i;
        while (j < bn && b[j].match == WSAP_DIFF_NONE) ++j;
        if (i > from[0] || j > from[1])
            ok = wsap_diff_file_add_block(file, from[0], i - from[0], from[1], j - from[1]);
        while (i < an && j < bn && a[i].match == j) ++i, ++j;
    }
    free(a);
    free(b);
    wsap_diff_file_finish(file);
    return ok;
}

/* Joins changes that only a mark or some space separates. Reading one longer
 * change is easier than reading several fragments. */
static void drop_short_matches(struct word_token *a, size_t an, struct word_token *b)
{
    for (size_t i = 0; i < an;) {
        if (a[i].match == WSAP_DIFF_NONE) {
            ++i;
            continue;
        }
        size_t end = i, bytes = 0;
        bool plain = true;
        while (end < an && a[end].match == a[i].match + (end - i)) {
            /* The empty token that ends a line separates changes. */
            if (!a[end].length || word_class_of((unsigned char)a[end].text[0]) == WORD_NAME) plain = false;
            bytes += a[end].length;
            ++end;
        }
        bool inside = i && end < an && a[i - 1].match == WSAP_DIFF_NONE &&
                      a[end].match == WSAP_DIFF_NONE && a[end].length && a[i - 1].length;
        if (plain && inside && bytes <= 3) {
            for (size_t j = i; j < end; ++j) {
                b[a[j].match].match = WSAP_DIFF_NONE;
                a[j].match = WSAP_DIFF_NONE;
            }
        }
        i = end;
    }
}

static size_t visible_bytes(const struct word_token *tokens, size_t count, bool matched_only)
{
    size_t bytes = 0;
    for (size_t i = 0; i < count; ++i) {
        if (matched_only && tokens[i].match == WSAP_DIFF_NONE) continue;
        if (tokens[i].length && word_class_of((unsigned char)tokens[i].text[0]) != WORD_SPACE)
            bytes += tokens[i].length;
    }
    return bytes;
}

static bool collect_spans(const struct word_token *tokens, size_t count,
                          struct wsap_diff_span **out, size_t *out_count)
{
    struct wsap_diff_span *spans = count ? malloc(count * sizeof(*spans)) : NULL;
    if (count && !spans) return false;
    size_t n = 0;
    for (size_t i = 0; i < count;) {
        /* Tokens of one line end at the empty token. */
        size_t end = i, first = n;
        bool any_match = false;
        for (; tokens[end].length; ++end) {
            const struct word_token *token = &tokens[end];
            if (token->match != WSAP_DIFF_NONE) {
                any_match = true;
                continue;
            }
            if (n > first && spans[n - 1].end == token->start) spans[n - 1].end += token->length;
            else spans[n++] = (struct wsap_diff_span){ token->line, token->start, token->start + token->length };
        }
        /* The line color already marks a line that changed completely. */
        if (!any_match) n = first;
        i = end + 1;
    }
    if (!n) {
        free(spans);
        spans = NULL;
    }
    *out = spans;
    *out_count = n;
    return true;
}

const struct wsap_diff_words *wsap_diff_block_words(struct wsap_diff_file *file, size_t index)
{
    if (!file || index >= file->block_count) return NULL;
    struct wsap_diff_block *block = &file->blocks[index];
    if (block->words) return block->words;
    struct wsap_diff_words *words = calloc(1, sizeof(*words));
    if (!words) return NULL;
    block->words = words;
    if (!block->count[0] || !block->count[1]) return words;

    size_t an = 0, bn = 0;
    struct word_token *a = tokenize(&file->sides[0], block->start[0], block->count[0], &an);
    struct word_token *b = a ? tokenize(&file->sides[1], block->start[1], block->count[1], &bn) : NULL;
    if (a && b && match_tokens(a, (int)an, b, (int)bn)) {
        size_t total = visible_bytes(a, an, false), other = visible_bytes(b, bn, false);
        if (other > total) total = other;
        if (visible_bytes(a, an, true) * 100 >= total * WORD_MIN_COMMON_PERCENT) {
            drop_short_matches(a, an, b);
            if (!collect_spans(a, an, &words->spans[0], &words->counts[0]) ||
                !collect_spans(b, bn, &words->spans[1], &words->counts[1])) {
                block->words = NULL;
                words_free(words);
                words = NULL;
            }
        }
    }
    free(a);
    free(b);
    return words;
}

const struct wsap_diff_span *wsap_diff_line_words(struct wsap_diff_file *file, size_t block, int side,
                                                  uint32_t line, size_t *count)
{
    *count = 0;
    if (!file || (side != 0 && side != 1)) return NULL;
    const struct wsap_diff_words *words = wsap_diff_block_words(file, block);
    if (!words) return NULL;
    const struct wsap_diff_span *spans = words->spans[side];
    size_t low = 0, high = words->counts[side];
    while (low < high) {
        size_t middle = low + (high - low) / 2;
        if (spans[middle].line < line) low = middle + 1;
        else high = middle;
    }
    while (low + *count < words->counts[side] && spans[low + *count].line == line) ++*count;
    return *count ? spans + low : NULL;
}

struct wsap_syntax *wsap_diff_file_parse(const struct wsap_diff_file *file, int side)
{
    const struct wsap_diff_side *text = &file->sides[side];
    if (text->length > PARSE_LIMIT) return NULL;
    size_t length = 0;
    const char *line = wsap_diff_side_line(text, 0, &length);
    char first[256];
    snprintf(first, sizeof(first), "%.*s", (int)(length < sizeof(first) ? length : sizeof(first) - 1),
             line ? line : "");
    struct wsap_syntax *syntax = wsap_syntax_create(wsap_lang_detect(file->paths[side], first));
    if (syntax && !wsap_syntax_parse(syntax, text->text, text->length)) {
        wsap_syntax_destroy(syntax);
        syntax = NULL;
    }
    return syntax;
}

uint32_t wsap_diff_side_heading(const struct wsap_diff_side *side, uint32_t line)
{
    if (line > side->line_count) line = side->line_count;
    uint32_t stop = line > HEADING_SCAN_LIMIT ? line - HEADING_SCAN_LIMIT : 0;
    while (line > stop) {
        size_t length;
        const char *text = wsap_diff_side_line(side, --line, &length);
        if (length && ((text[0] >= 'A' && text[0] <= 'Z') || (text[0] >= 'a' && text[0] <= 'z') ||
                       text[0] == '_' || text[0] == '$')) return line;
    }
    return WSAP_DIFF_NONE;
}
