#define _POSIX_C_SOURCE 200809L

#include "ide/viewers.h"

#include <ctype.h>
#include <limits.h>
#include <math.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef WSAP_HAS_LIBPNG
#include <png.h>
#endif

#ifdef WSAP_HAS_LIBJPEG
#include <jpeglib.h>
#endif

#ifdef WSAP_HAS_LIBWEBP
#include <webp/decode.h>
#endif

#ifdef WSAP_HAS_RSVG
#include <cairo.h>
#include <librsvg/rsvg.h>
#endif

#define WSAP_MAX_IMAGE_DIM 16384u

static char *dup_mem(const char *src, size_t len)
{
    char *out = malloc(len + 1);
    if (!out)
        return NULL;
    if (len > 0)
        memcpy(out, src, len);
    out[len] = '\0';
    return out;
}

typedef struct strbuf {
    char *data;
    size_t len;
    size_t cap;
} strbuf;

static void sb_free(strbuf *sb)
{
    free(sb->data);
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

static bool sb_push(strbuf *sb, const char *src, size_t len)
{
    if (len > SIZE_MAX - sb->len - 1)
        return false;
    size_t need = sb->len + len + 1;
    if (need > sb->cap) {
        size_t cap = sb->cap ? sb->cap : 64;
        while (cap < need)
            cap = (cap > SIZE_MAX / 2) ? need : cap * 2;
        char *next = realloc(sb->data, cap);
        if (!next)
            return false;
        sb->data = next;
        sb->cap = cap;
    }
    if (len > 0)
        memcpy(sb->data + sb->len, src, len);
    sb->len += len;
    sb->data[sb->len] = '\0';
    return true;
}

static bool parse_inline_md(const char *src, size_t len, wsap_md_block *blk)
{
    strbuf out = { 0 };
    wsap_md_span *spans = NULL;
    size_t count = 0;
    size_t cap = 0;

    size_t i = 0;
    while (i < len) {
        /* Inline code span. */
        if (src[i] == '`') {
            size_t end = i + 1;
            while (end < len && src[end] != '`')
                end++;
            if (end < len) {
                size_t start = out.len;
                size_t slen = end - (i + 1);
                if (!sb_push(&out, src + i + 1, slen))
                    goto oom;
                if (count == cap) {
                    size_t ncap = cap ? cap * 2 : 4;
                    wsap_md_span *next = realloc(spans, ncap * sizeof(*next));
                    if (!next) goto oom;
                    spans = next;
                    cap = ncap;
                }
                spans[count++] = (wsap_md_span){
                    .kind = WSAP_MD_SPAN_CODE,
                    .start = start,
                    .length = slen,
                    .url = NULL,
                };
                i = end + 1;
                continue;
            }
        }

        /* Bold span (**...**). */
        if (i + 1 < len && src[i] == '*' && src[i + 1] == '*') {
            size_t end = i + 2;
            while (end + 1 < len && !(src[end] == '*' && src[end + 1] == '*'))
                end++;
            if (end + 1 < len && end > i + 2) {
                size_t start = out.len;
                size_t slen = end - (i + 2);
                if (!sb_push(&out, src + i + 2, slen))
                    goto oom;
                if (count == cap) {
                    size_t ncap = cap ? cap * 2 : 4;
                    wsap_md_span *next = realloc(spans, ncap * sizeof(*next));
                    if (!next) goto oom;
                    spans = next;
                    cap = ncap;
                }
                spans[count++] = (wsap_md_span){
                    .kind = WSAP_MD_SPAN_BOLD,
                    .start = start,
                    .length = slen,
                    .url = NULL,
                };
                i = end + 2;
                continue;
            }
        }

        /* Italic span (*...* or _..._). */
        if (src[i] == '*' || src[i] == '_') {
            char marker = src[i];
            size_t end = i + 1;
            while (end < len && src[end] != marker)
                end++;
            if (end < len && end > i + 1) {
                size_t start = out.len;
                size_t slen = end - (i + 1);
                if (!sb_push(&out, src + i + 1, slen))
                    goto oom;
                if (count == cap) {
                    size_t ncap = cap ? cap * 2 : 4;
                    wsap_md_span *next = realloc(spans, ncap * sizeof(*next));
                    if (!next) goto oom;
                    spans = next;
                    cap = ncap;
                }
                spans[count++] = (wsap_md_span){
                    .kind = WSAP_MD_SPAN_ITALIC,
                    .start = start,
                    .length = slen,
                    .url = NULL,
                };
                i = end + 1;
                continue;
            }
        }

        /* Inline link [label](url). */
        if (src[i] == '[') {
            size_t close_br = i + 1;
            while (close_br < len && src[close_br] != ']')
                close_br++;
            if (close_br + 1 < len && src[close_br + 1] == '(') {
                size_t close_par = close_br + 2;
                while (close_par < len && src[close_par] != ')')
                    close_par++;
                if (close_par < len) {
                    size_t start = out.len;
                    size_t slen = close_br - (i + 1);
                    if (!sb_push(&out, src + i + 1, slen))
                        goto oom;
                    char *url = dup_mem(src + close_br + 2,
                                        close_par - (close_br + 2));
                    if (!url) goto oom;
                    if (count == cap) {
                        size_t ncap = cap ? cap * 2 : 4;
                        wsap_md_span *next = realloc(spans, ncap * sizeof(*next));
                        if (!next) { free(url); goto oom; }
                        spans = next;
                        cap = ncap;
                    }
                    spans[count++] = (wsap_md_span){
                        .kind = WSAP_MD_SPAN_LINK,
                        .start = start,
                        .length = slen,
                        .url = url,
                    };
                    i = close_par + 1;
                    continue;
                }
            }
        }

        if (!sb_push(&out, src + i, 1))
            goto oom;
        i++;
    }

    blk->text = out.data ? out.data : dup_mem("", 0);
    blk->spans = spans;
    blk->span_count = count;
    return blk->text != NULL;

oom:
    for (size_t k = 0; k < count; k++)
        free(spans[k].url);
    free(spans);
    sb_free(&out);
    return false;
}

static bool is_blank_line(const char *s, size_t len)
{
    for (size_t i = 0; i < len; i++) {
        if (s[i] != ' ' && s[i] != '\t' && s[i] != '\r')
            return false;
    }
    return true;
}

static bool is_rule_line(const char *s, size_t len)
{
    size_t i = 0;
    while (i < len && s[i] == ' ')
        i++;
    if (i >= len || (s[i] != '-' && s[i] != '*' && s[i] != '_'))
        return false;
    char ch = s[i];
    size_t count = 0;
    for (; i < len; i++) {
        if (s[i] == ch)
            count++;
        else if (s[i] != ' ' && s[i] != '\t')
            return false;
    }
    return count >= 3;
}

static bool is_table_sep_line(const char *s, size_t len)
{
    bool has_dash = false;
    for (size_t i = 0; i < len; i++) {
        char c = s[i];
        if (c == '-')
            has_dash = true;
        else if (c != '|' && c != ':' && c != ' ' && c != '\t')
            return false;
    }
    return has_dash;
}

static bool md_push_block(wsap_md_doc *doc, size_t *cap, wsap_md_block *blk)
{
    if (doc->block_count == *cap) {
        size_t ncap = *cap ? *cap * 2 : 16;
        wsap_md_block *next = realloc(doc->blocks, ncap * sizeof(*next));
        if (!next)
            return false;
        doc->blocks = next;
        *cap = ncap;
    }
    doc->blocks[doc->block_count++] = *blk;
    return true;
}

static void free_md_block(wsap_md_block *b)
{
    free(b->lang);
    free(b->text);
    for (size_t i = 0; i < b->span_count; i++)
        free(b->spans[i].url);
    free(b->spans);
}

void wsap_md_free(wsap_md_doc *doc)
{
    if (!doc)
        return;
    for (size_t i = 0; i < doc->block_count; i++)
        free_md_block(&doc->blocks[i]);
    free(doc->blocks);
    memset(doc, 0, sizeof(*doc));
}

bool wsap_md_parse(const char *src, size_t len, wsap_md_doc *doc)
{
    if (!doc)
        return false;
    memset(doc, 0, sizeof(*doc));
    if (!src || len == 0)
        return true;

    size_t cap = 0;
    size_t pos = 0;
    strbuf para = { 0 };
    bool in_fence = false;
    char fence_ch = 0;
    size_t fence_len = 0;
    strbuf code_sb = { 0 };
    char *code_lang = NULL;

    while (pos <= len) {
        const char *line = src + pos;
        size_t line_end = pos;
        while (line_end < len && src[line_end] != '\n')
            line_end++;
        size_t llen = line_end - pos;
        if (llen > 0 && line[llen - 1] == '\r')
            llen--;
        bool at_eof = (pos >= len);
        pos = line_end + 1;
        if (at_eof && llen == 0)
            break;

        if (in_fence) {
            size_t run = 0;
            while (run < llen && line[run] == fence_ch)
                run++;
            if (run >= fence_len && is_blank_line(line + run, llen - run)) {
                wsap_md_block blk = {
                    .kind = WSAP_MD_CODE_BLOCK,
                    .lang = code_lang ? code_lang : dup_mem("", 0),
                    .text = code_sb.data ? code_sb.data : dup_mem("", 0),
                };
                code_lang = NULL;
                code_sb = (strbuf){ 0 };
                in_fence = false;
                if (!blk.lang || !blk.text || !md_push_block(doc, &cap, &blk)) {
                    free_md_block(&blk);
                    goto fail;
                }
            } else {
                if (!sb_push(&code_sb, line, llen) || !sb_push(&code_sb, "\n", 1))
                    goto fail;
            }
            continue;
        }

        if (is_blank_line(line, llen)) {
            if (para.len > 0) {
                wsap_md_block blk = { .kind = WSAP_MD_PARAGRAPH };
                if (!parse_inline_md(para.data, para.len, &blk) ||
                    !md_push_block(doc, &cap, &blk)) {
                    free_md_block(&blk);
                    goto fail;
                }
                para.len = 0;
            }
            continue;
        }

        /* Opening fenced code block. */
        if (llen >= 3 && (line[0] == '`' || line[0] == '~')) {
            char ch = line[0];
            size_t run = 0;
            while (run < llen && line[run] == ch)
                run++;
            if (run >= 3) {
                if (para.len > 0) {
                    wsap_md_block pblk = { .kind = WSAP_MD_PARAGRAPH };
                    if (!parse_inline_md(para.data, para.len, &pblk) ||
                        !md_push_block(doc, &cap, &pblk)) {
                        free_md_block(&pblk);
                        goto fail;
                    }
                    para.len = 0;
                }
                in_fence = true;
                fence_ch = ch;
                fence_len = run;
                size_t ls = run;
                while (ls < llen && line[ls] == ' ')
                    ls++;
                size_t le = llen;
                while (le > ls && line[le - 1] == ' ')
                    le--;
                code_lang = dup_mem(line + ls, le - ls);
                if (!code_lang)
                    goto fail;
                continue;
            }
        }

        /* ATX heading. */
        if (line[0] == '#') {
            size_t lvl = 0;
            while (lvl < llen && lvl < 6 && line[lvl] == '#')
                lvl++;
            if (lvl >= 1 && (lvl == llen || line[lvl] == ' ' || line[lvl] == '\t')) {
                if (para.len > 0) {
                    wsap_md_block pblk = { .kind = WSAP_MD_PARAGRAPH };
                    if (!parse_inline_md(para.data, para.len, &pblk) ||
                        !md_push_block(doc, &cap, &pblk)) {
                        free_md_block(&pblk);
                        goto fail;
                    }
                    para.len = 0;
                }
                size_t ts = lvl;
                while (ts < llen && (line[ts] == ' ' || line[ts] == '\t'))
                    ts++;
                size_t te = llen;
                while (te > ts && (line[te - 1] == ' ' || line[te - 1] == '\t'))
                    te--;
                wsap_md_block blk = { .kind = WSAP_MD_HEADING, .level = (uint8_t)lvl };
                if (!parse_inline_md(line + ts, te - ts, &blk) ||
                    !md_push_block(doc, &cap, &blk)) {
                    free_md_block(&blk);
                    goto fail;
                }
                continue;
            }
        }

        /* Thematic break. */
        if (is_rule_line(line, llen)) {
            if (para.len > 0) {
                wsap_md_block pblk = { .kind = WSAP_MD_PARAGRAPH };
                if (!parse_inline_md(para.data, para.len, &pblk) ||
                    !md_push_block(doc, &cap, &pblk)) {
                    free_md_block(&pblk);
                    goto fail;
                }
                para.len = 0;
            }
            wsap_md_block blk = { .kind = WSAP_MD_RULE, .text = dup_mem("", 0) };
            if (!blk.text || !md_push_block(doc, &cap, &blk)) {
                free_md_block(&blk);
                goto fail;
            }
            continue;
        }

        /* Block quote. */
        if (line[0] == '>') {
            if (para.len > 0) {
                wsap_md_block pblk = { .kind = WSAP_MD_PARAGRAPH };
                if (!parse_inline_md(para.data, para.len, &pblk) ||
                    !md_push_block(doc, &cap, &pblk)) {
                    free_md_block(&pblk);
                    goto fail;
                }
                para.len = 0;
            }
            size_t ts = 1;
            if (ts < llen && line[ts] == ' ')
                ts++;
            wsap_md_block blk = { .kind = WSAP_MD_QUOTE };
            if (!parse_inline_md(line + ts, llen - ts, &blk) ||
                !md_push_block(doc, &cap, &blk)) {
                free_md_block(&blk);
                goto fail;
            }
            continue;
        }

        /* List item (unordered or ordered). */
        size_t indent = 0;
        while (indent < llen && line[indent] == ' ')
            indent++;
        bool is_ul = (indent + 1 < llen &&
                      (line[indent] == '-' || line[indent] == '*' || line[indent] == '+') &&
                      (line[indent + 1] == ' ' || line[indent + 1] == '\t'));
        size_t ol_pos = indent;
        while (ol_pos < llen && isdigit((unsigned char)line[ol_pos]))
            ol_pos++;
        bool is_ol = (ol_pos > indent && ol_pos + 1 < llen &&
                      (line[ol_pos] == '.' || line[ol_pos] == ')') &&
                      (line[ol_pos + 1] == ' ' || line[ol_pos + 1] == '\t'));
        if (is_ul || is_ol) {
            if (para.len > 0) {
                wsap_md_block pblk = { .kind = WSAP_MD_PARAGRAPH };
                if (!parse_inline_md(para.data, para.len, &pblk) ||
                    !md_push_block(doc, &cap, &pblk)) {
                    free_md_block(&pblk);
                    goto fail;
                }
                para.len = 0;
            }
            size_t ts = is_ul ? indent + 2 : ol_pos + 2;
            while (ts < llen && (line[ts] == ' ' || line[ts] == '\t'))
                ts++;
            wsap_md_block blk = {
                .kind = WSAP_MD_LIST_ITEM,
                .level = (uint8_t)(indent / 2),
                .ordered = is_ol,
            };
            if (!parse_inline_md(line + ts, llen - ts, &blk) ||
                !md_push_block(doc, &cap, &blk)) {
                free_md_block(&blk);
                goto fail;
            }
            continue;
        }

        /* Pipe table row. */
        if (memchr(line, '|', llen) && llen >= 2 && line[0] == '|') {
            if (para.len > 0) {
                wsap_md_block pblk = { .kind = WSAP_MD_PARAGRAPH };
                if (!parse_inline_md(para.data, para.len, &pblk) ||
                    !md_push_block(doc, &cap, &pblk)) {
                    free_md_block(&pblk);
                    goto fail;
                }
                para.len = 0;
            }
            wsap_md_block blk = {
                .kind = WSAP_MD_TABLE_ROW,
                .is_table_separator = is_table_sep_line(line, llen),
            };
            if (!parse_inline_md(line, llen, &blk) ||
                !md_push_block(doc, &cap, &blk)) {
                free_md_block(&blk);
                goto fail;
            }
            continue;
        }

        /* Accumulate paragraph line. */
        if (para.len > 0 && !sb_push(&para, " ", 1))
            goto fail;
        if (!sb_push(&para, line, llen))
            goto fail;
    }

    if (in_fence) {
        wsap_md_block blk = {
            .kind = WSAP_MD_CODE_BLOCK,
            .lang = code_lang ? code_lang : dup_mem("", 0),
            .text = code_sb.data ? code_sb.data : dup_mem("", 0),
        };
        code_lang = NULL;
        code_sb = (strbuf){ 0 };
        if (!blk.lang || !blk.text || !md_push_block(doc, &cap, &blk)) {
            free_md_block(&blk);
            goto fail;
        }
    } else if (para.len > 0) {
        wsap_md_block pblk = { .kind = WSAP_MD_PARAGRAPH };
        if (!parse_inline_md(para.data, para.len, &pblk) ||
            !md_push_block(doc, &cap, &pblk)) {
            free_md_block(&pblk);
            goto fail;
        }
    }

    sb_free(&para);
    sb_free(&code_sb);
    free(code_lang);
    return true;

fail:
    sb_free(&para);
    sb_free(&code_sb);
    free(code_lang);
    wsap_md_free(doc);
    return false;
}

static char detect_delimiter(const char *src, size_t len)
{
    static const char cands[] = { ',', '\t', ';' };
    size_t scores[3] = { 0, 0, 0 };
    bool in_quote = false;
    size_t lines = 0;

    for (size_t i = 0; i < len && lines < 10; i++) {
        char c = src[i];
        if (c == '"') {
            if (in_quote && i + 1 < len && src[i + 1] == '"') {
                i++;
            } else {
                in_quote = !in_quote;
            }
            continue;
        }
        if (in_quote)
            continue;
        if (c == '\n') {
            lines++;
            continue;
        }
        for (size_t k = 0; k < 3; k++) {
            if (c == cands[k])
                scores[k]++;
        }
    }
    size_t best = 0;
    for (size_t k = 1; k < 3; k++) {
        if (scores[k] > scores[best])
            best = k;
    }
    return cands[best];
}

void wsap_table_free(wsap_table_doc *doc)
{
    if (!doc)
        return;
    for (size_t r = 0; r < doc->row_count; r++) {
        for (size_t c = 0; c < doc->rows[r].col_count; c++)
            free(doc->rows[r].cells[c]);
        free(doc->rows[r].cells);
    }
    free(doc->rows);
    memset(doc, 0, sizeof(*doc));
}

bool wsap_table_parse(const char *src, size_t len, char forced_delim,
                      wsap_table_doc *doc)
{
    if (!doc)
        return false;
    memset(doc, 0, sizeof(*doc));
    char delim = forced_delim ? forced_delim : detect_delimiter(src ? src : "", len);
    doc->delimiter = delim;
    if (!src || len == 0)
        return true;

    size_t row_cap = 0;
    size_t i = 0;
    while (i < len) {
        wsap_table_row row = { 0 };
        size_t col_cap = 0;
        for (;;) {
            strbuf cell = { 0 };
            if (i < len && src[i] == '"') {
                i++;
                while (i < len) {
                    if (src[i] == '"') {
                        if (i + 1 < len && src[i + 1] == '"') {
                            if (!sb_push(&cell, "\"", 1)) { sb_free(&cell); goto fail_row; }
                            i += 2;
                        } else {
                            i++;
                            break;
                        }
                    } else {
                        if (!sb_push(&cell, &src[i], 1)) { sb_free(&cell); goto fail_row; }
                        i++;
                    }
                }
                while (i < len && src[i] != delim && src[i] != '\n' && src[i] != '\r')
                    i++;
            } else {
                size_t start = i;
                while (i < len && src[i] != delim && src[i] != '\n' && src[i] != '\r')
                    i++;
                if (!sb_push(&cell, src + start, i - start)) {
                    sb_free(&cell);
                    goto fail_row;
                }
            }

            if (row.col_count == col_cap) {
                size_t ncap = col_cap ? col_cap * 2 : 8;
                char **next = realloc(row.cells, ncap * sizeof(*next));
                if (!next) {
                    sb_free(&cell);
                    goto fail_row;
                }
                row.cells = next;
                col_cap = ncap;
            }
            row.cells[row.col_count++] = cell.data ? cell.data : dup_mem("", 0);
            if (!row.cells[row.col_count - 1])
                goto fail_row;

            if (i < len && src[i] == delim) {
                i++;
                continue;
            }
            if (i < len && src[i] == '\r')
                i++;
            if (i < len && src[i] == '\n')
                i++;
            break;
        }

        if (doc->row_count == row_cap) {
            size_t ncap = row_cap ? row_cap * 2 : 16;
            wsap_table_row *next = realloc(doc->rows, ncap * sizeof(*next));
            if (!next)
                goto fail_row;
            doc->rows = next;
            row_cap = ncap;
        }
        if (row.col_count > doc->col_count)
            doc->col_count = row.col_count;
        doc->rows[doc->row_count++] = row;
        continue;

    fail_row:
        for (size_t c = 0; c < row.col_count; c++)
            free(row.cells[c]);
        free(row.cells);
        wsap_table_free(doc);
        return false;
    }

    return true;
}

const char *wsap_table_cell(const wsap_table_doc *doc, size_t row, size_t col)
{
    if (!doc || row >= doc->row_count)
        return NULL;
    if (col >= doc->rows[row].col_count)
        return NULL;
    return doc->rows[row].cells[col];
}

static size_t clamp_delta(size_t cur, int64_t delta, size_t max_val)
{
    if (max_val == 0)
        return 0;
    int64_t last = (int64_t)(max_val - 1);
    int64_t next = (int64_t)cur + delta;
    if (next < 0)
        return 0;
    if (next > last)
        return (size_t)last;
    return (size_t)next;
}

void wsap_table_move_cell(wsap_table_doc *doc, int64_t drow, int64_t dcol)
{
    if (!doc || doc->row_count == 0 || doc->col_count == 0)
        return;
    doc->focus_row = clamp_delta(doc->focus_row, drow, doc->row_count);
    doc->focus_col = clamp_delta(doc->focus_col, dcol, doc->col_count);
    doc->anchor_row = doc->focus_row;
    doc->anchor_col = doc->focus_col;
    doc->has_selection = false;
}

void wsap_table_extend_selection(wsap_table_doc *doc, int64_t drow,
                                 int64_t dcol)
{
    if (!doc || doc->row_count == 0 || doc->col_count == 0)
        return;
    if (!doc->has_selection) {
        doc->anchor_row = doc->focus_row;
        doc->anchor_col = doc->focus_col;
        doc->has_selection = true;
    }
    doc->focus_row = clamp_delta(doc->focus_row, drow, doc->row_count);
    doc->focus_col = clamp_delta(doc->focus_col, dcol, doc->col_count);
}

void wsap_table_clear_selection(wsap_table_doc *doc)
{
    if (!doc)
        return;
    doc->anchor_row = doc->focus_row;
    doc->anchor_col = doc->focus_col;
    doc->has_selection = false;
}

bool wsap_table_selection_bounds(const wsap_table_doc *doc, size_t *r0,
                                 size_t *c0, size_t *r1, size_t *c1)
{
    if (!doc || doc->row_count == 0 || doc->col_count == 0)
        return false;
    size_t ar = doc->has_selection ? doc->anchor_row : doc->focus_row;
    size_t ac = doc->has_selection ? doc->anchor_col : doc->focus_col;
    size_t fr = doc->focus_row;
    size_t fc = doc->focus_col;
    if (r0) *r0 = ar < fr ? ar : fr;
    if (r1) *r1 = ar > fr ? ar : fr;
    if (c0) *c0 = ac < fc ? ac : fc;
    if (c1) *c1 = ac > fc ? ac : fc;
    return true;
}

void wsap_image_free(struct wsap_image *img)
{
    if (!img)
        return;
    free(img->rgba);
    memset(img, 0, sizeof(*img));
}

static bool alloc_rgba(struct wsap_image *out, uint32_t w, uint32_t h)
{
    if (w == 0 || h == 0 || w > WSAP_MAX_IMAGE_DIM || h > WSAP_MAX_IMAGE_DIM)
        return false;
    size_t pixels = (size_t)w * (size_t)h;
    if (pixels > SIZE_MAX / 4)
        return false;
    uint8_t *rgba = malloc(pixels * 4);
    if (!rgba)
        return false;
    out->width = w;
    out->height = h;
    out->rgba = rgba;
    return true;
}

static bool ppm_next_token(const uint8_t *data, size_t len, size_t *pos,
                           char *tok, size_t tok_cap)
{
    while (*pos < len) {
        if (isspace((unsigned char)data[*pos])) {
            (*pos)++;
        } else if (data[*pos] == '#') {
            while (*pos < len && data[*pos] != '\n')
                (*pos)++;
        } else {
            break;
        }
    }
    if (*pos >= len)
        return false;
    size_t n = 0;
    while (*pos < len && !isspace((unsigned char)data[*pos]) && data[*pos] != '#') {
        if (n + 1 >= tok_cap)
            return false;
        tok[n++] = (char)data[(*pos)++];
    }
    tok[n] = '\0';
    return n > 0;
}

static bool decode_ppm(const uint8_t *data, size_t len, struct wsap_image *out)
{
    if (len < 3 || data[0] != 'P' || (data[1] != '3' && data[1] != '6'))
        return false;
    bool binary = (data[1] == '6');
    size_t pos = 2;
    char tok[64];
    if (!ppm_next_token(data, len, &pos, tok, sizeof(tok)))
        return false;
    unsigned long w = strtoul(tok, NULL, 10);
    if (!ppm_next_token(data, len, &pos, tok, sizeof(tok)))
        return false;
    unsigned long h = strtoul(tok, NULL, 10);
    if (!ppm_next_token(data, len, &pos, tok, sizeof(tok)))
        return false;
    unsigned long maxval = strtoul(tok, NULL, 10);
    if (w == 0 || h == 0 || maxval == 0 || maxval > 65535)
        return false;

    if (!alloc_rgba(out, (uint32_t)w, (uint32_t)h))
        return false;
    size_t npix = (size_t)w * (size_t)h;

    if (binary) {
        if (pos >= len || !isspace((unsigned char)data[pos])) {
            wsap_image_free(out);
            return false;
        }
        pos++;
        size_t bps = maxval > 255 ? 2 : 1;
        size_t need = npix * 3 * bps;
        if (need > len - pos) {
            wsap_image_free(out);
            return false;
        }
        for (size_t i = 0; i < npix; i++) {
            uint32_t rgb[3];
            for (int c = 0; c < 3; c++) {
                if (bps == 1) {
                    rgb[c] = data[pos++];
                } else {
                    rgb[c] = ((uint32_t)data[pos] << 8) | data[pos + 1];
                    pos += 2;
                }
                if (maxval != 255)
                    rgb[c] = (rgb[c] * 255u) / (uint32_t)maxval;
            }
            out->rgba[i * 4 + 0] = (uint8_t)rgb[0];
            out->rgba[i * 4 + 1] = (uint8_t)rgb[1];
            out->rgba[i * 4 + 2] = (uint8_t)rgb[2];
            out->rgba[i * 4 + 3] = 255;
        }
    } else {
        for (size_t i = 0; i < npix; i++) {
            for (int c = 0; c < 3; c++) {
                if (!ppm_next_token(data, len, &pos, tok, sizeof(tok))) {
                    wsap_image_free(out);
                    return false;
                }
                unsigned long v = strtoul(tok, NULL, 10);
                if (v > maxval)
                    v = maxval;
                if (maxval != 255)
                    v = (v * 255ul) / maxval;
                out->rgba[i * 4 + c] = (uint8_t)v;
            }
            out->rgba[i * 4 + 3] = 255;
        }
    }
    return true;
}

static uint16_t rd_u16le(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t rd_u32le(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int32_t rd_i32le(const uint8_t *p)
{
    return (int32_t)rd_u32le(p);
}

static bool decode_bmp(const uint8_t *data, size_t len, struct wsap_image *out)
{
    if (len < 54 || data[0] != 'B' || data[1] != 'M')
        return false;
    uint32_t pixel_offset = rd_u32le(data + 10);
    uint32_t dib_size = rd_u32le(data + 14);
    if (dib_size < 40 || pixel_offset >= len)
        return false;
    int32_t width = rd_i32le(data + 18);
    int32_t height_raw = rd_i32le(data + 22);
    uint16_t planes = rd_u16le(data + 26);
    uint16_t bpp = rd_u16le(data + 28);
    uint32_t compression = rd_u32le(data + 30);
    if (planes != 1 || width <= 0 || height_raw == 0 || height_raw == INT32_MIN)
        return false;
    if (compression != 0 || (bpp != 24 && bpp != 32))
        return false;

    bool top_down = (height_raw < 0);
    uint32_t height = (uint32_t)(top_down ? -height_raw : height_raw);
    size_t bpp_bytes = bpp / 8;
    size_t row_stride = ((size_t)width * bpp_bytes + 3u) & ~3u;
    if (row_stride > (len - pixel_offset) / (size_t)height)
        return false;

    if (!alloc_rgba(out, (uint32_t)width, height))
        return false;

    for (uint32_t y = 0; y < height; y++) {
        uint32_t dst_y = top_down ? y : (height - 1 - y);
        const uint8_t *src = data + pixel_offset + (size_t)y * row_stride;
        uint8_t *dst = out->rgba + (size_t)dst_y * (size_t)width * 4;
        for (uint32_t x = 0; x < (uint32_t)width; x++) {
            dst[x * 4 + 0] = src[x * bpp_bytes + 2];
            dst[x * 4 + 1] = src[x * bpp_bytes + 1];
            dst[x * 4 + 2] = src[x * bpp_bytes + 0];
            dst[x * 4 + 3] = (bpp == 32) ? src[x * bpp_bytes + 3] : 255;
        }
    }
    return true;
}

#ifdef WSAP_HAS_LIBPNG
static bool decode_png(const uint8_t *data, size_t len, struct wsap_image *out)
{
    png_image img;
    memset(&img, 0, sizeof(img));
    img.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&img, data, len))
        return false;
    img.format = PNG_FORMAT_RGBA;
    if (!alloc_rgba(out, img.width, img.height)) {
        png_image_free(&img);
        return false;
    }
    int ok = png_image_finish_read(&img, NULL, out->rgba, 0, NULL);
    png_image_free(&img);
    if (!ok) {
        wsap_image_free(out);
        return false;
    }
    return true;
}
#endif

#ifdef WSAP_HAS_LIBJPEG
struct wsap_jpeg_err {
    struct jpeg_error_mgr pub;
    jmp_buf env;
};

static void wsap_jpeg_error_exit(j_common_ptr cinfo)
{
    struct wsap_jpeg_err *jerr = (struct wsap_jpeg_err *)cinfo->err;
    longjmp(jerr->env, 1);
}

static bool decode_jpeg(const uint8_t *data, size_t len, struct wsap_image *out)
{
    struct jpeg_decompress_struct cinfo;
    struct wsap_jpeg_err jerr;
    uint8_t *row = NULL;
    memset(&cinfo, 0, sizeof(cinfo));
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = wsap_jpeg_error_exit;
    if (setjmp(jerr.env)) {
        free(row);
        jpeg_destroy_decompress(&cinfo);
        wsap_image_free(out);
        return false;
    }
    jpeg_create_decompress(&cinfo);
    jpeg_mem_src(&cinfo, data, (unsigned long)len);
    if (jpeg_read_header(&cinfo, TRUE) != JPEG_HEADER_OK) {
        jpeg_destroy_decompress(&cinfo);
        return false;
    }
    cinfo.out_color_space = JCS_RGB;
    jpeg_start_decompress(&cinfo);
    if (!alloc_rgba(out, cinfo.output_width, cinfo.output_height)) {
        jpeg_destroy_decompress(&cinfo);
        return false;
    }
    size_t row_bytes = (size_t)cinfo.output_width * 3;
    row = malloc(row_bytes);
    if (!row) {
        jpeg_destroy_decompress(&cinfo);
        wsap_image_free(out);
        return false;
    }
    while (cinfo.output_scanline < cinfo.output_height) {
        JDIMENSION y = cinfo.output_scanline;
        JSAMPROW ptrs[1] = { row };
        jpeg_read_scanlines(&cinfo, ptrs, 1);
        uint8_t *dst = out->rgba + (size_t)y * (size_t)cinfo.output_width * 4;
        for (JDIMENSION x = 0; x < cinfo.output_width; x++) {
            dst[x * 4 + 0] = row[x * 3 + 0];
            dst[x * 4 + 1] = row[x * 3 + 1];
            dst[x * 4 + 2] = row[x * 3 + 2];
            dst[x * 4 + 3] = 255;
        }
    }
    free(row);
    jpeg_finish_decompress(&cinfo);
    jpeg_destroy_decompress(&cinfo);
    return true;
}
#endif

#ifdef WSAP_HAS_LIBWEBP
static bool decode_webp(const uint8_t *data, size_t len, struct wsap_image *out)
{
    int w = 0, h = 0;
    if (!WebPGetInfo(data, len, &w, &h) || w <= 0 || h <= 0)
        return false;
    if (!alloc_rgba(out, (uint32_t)w, (uint32_t)h))
        return false;
    size_t stride = (size_t)w * 4;
    if (!WebPDecodeRGBAInto(data, len, out->rgba, stride * (size_t)h, (int)stride)) {
        wsap_image_free(out);
        return false;
    }
    return true;
}
#endif

static bool find_svg_attr(const char *tag, size_t tag_len, const char *attr,
                          char *out, size_t cap)
{
    size_t alen = strlen(attr);
    for (size_t i = 0; i + alen < tag_len; i++) {
        if (i > 0 && (isalnum((unsigned char)tag[i - 1]) || tag[i - 1] == '-' || tag[i - 1] == ':'))
            continue;
        bool match = true;
        for (size_t k = 0; k < alen; k++) {
            if (tolower((unsigned char)tag[i + k]) != tolower((unsigned char)attr[k])) {
                match = false;
                break;
            }
        }
        if (!match)
            continue;
        size_t j = i + alen;
        while (j < tag_len && isspace((unsigned char)tag[j]))
            j++;
        if (j >= tag_len || tag[j] != '=')
            continue;
        j++;
        while (j < tag_len && isspace((unsigned char)tag[j]))
            j++;
        if (j >= tag_len || (tag[j] != '"' && tag[j] != '\''))
            continue;
        char q = tag[j++];
        size_t vs = j;
        while (j < tag_len && tag[j] != q)
            j++;
        size_t vlen = j - vs;
        if (vlen >= cap)
            vlen = cap - 1;
        memcpy(out, tag + vs, vlen);
        out[vlen] = '\0';
        return true;
    }
    return false;
}

bool wsap_svg_parse_info(const char *svg, size_t len, wsap_svg_info *out)
{
    if (!svg || len == 0 || !out)
        return false;
    memset(out, 0, sizeof(*out));
    const char *start = NULL;
    for (size_t i = 0; i + 4 <= len; i++) {
        if (svg[i] == '<' &&
            tolower((unsigned char)svg[i + 1]) == 's' &&
            tolower((unsigned char)svg[i + 2]) == 'v' &&
            tolower((unsigned char)svg[i + 3]) == 'g' &&
            (i + 4 == len || isspace((unsigned char)svg[i + 4]) || svg[i + 4] == '>')) {
            start = svg + i;
            break;
        }
    }
    if (!start)
        return false;
    const char *gt = memchr(start, '>', len - (size_t)(start - svg));
    size_t tag_len = gt ? (size_t)(gt - start) : len - (size_t)(start - svg);

    char val[128];
    if (find_svg_attr(start, tag_len, "width", val, sizeof(val))) {
        char *end = NULL;
        double d = strtod(val, &end);
        if (end != val && d > 0.0) {
            out->width = d;
            out->has_width = true;
        }
    }
    if (find_svg_attr(start, tag_len, "height", val, sizeof(val))) {
        char *end = NULL;
        double d = strtod(val, &end);
        if (end != val && d > 0.0) {
            out->height = d;
            out->has_height = true;
        }
    }
    if (find_svg_attr(start, tag_len, "viewBox", val, sizeof(val))) {
        double x = 0, y = 0, w = 0, h = 0;
        for (char *p = val; *p; p++) {
            if (*p == ',')
                *p = ' ';
        }
        if (sscanf(val, "%lf %lf %lf %lf", &x, &y, &w, &h) == 4 && w > 0.0 && h > 0.0) {
            out->viewbox_x = x;
            out->viewbox_y = y;
            out->viewbox_w = w;
            out->viewbox_h = h;
            out->has_viewbox = true;
        }
    }
    return true;
}

bool wsap_svg_rasterize(const uint8_t *svg, size_t len, uint32_t width,
                        uint32_t height, struct wsap_image *out)
{
    if (!svg || len == 0 || !out)
        return false;
    memset(out, 0, sizeof(*out));
#ifdef WSAP_HAS_RSVG
    GError *err = NULL;
    RsvgHandle *handle = rsvg_handle_new_from_data(svg, len, &err);
    if (!handle) {
        if (err)
            g_error_free(err);
        return false;
    }

    if (width == 0 || height == 0) {
        double iw = 0.0, ih = 0.0;
        if (!rsvg_handle_get_intrinsic_size_in_pixels(handle, &iw, &ih) ||
            iw <= 0.0 || ih <= 0.0) {
            wsap_svg_info info;
            if (wsap_svg_parse_info((const char *)svg, len, &info)) {
                if (iw <= 0.0)
                    iw = info.has_width ? info.width : (info.has_viewbox ? info.viewbox_w : 256.0);
                if (ih <= 0.0)
                    ih = info.has_height ? info.height : (info.has_viewbox ? info.viewbox_h : 256.0);
            } else {
                iw = 256.0;
                ih = 256.0;
            }
        }
        if (width == 0)
            width = (uint32_t)ceil(iw);
        if (height == 0)
            height = (uint32_t)ceil(ih);
    }

    if (!alloc_rgba(out, width, height)) {
        g_object_unref(handle);
        return false;
    }

    cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
                                                          (int)width, (int)height);
    if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surface);
        g_object_unref(handle);
        wsap_image_free(out);
        return false;
    }
    cairo_t *cr = cairo_create(surface);
    RsvgRectangle viewport = {
        .x = 0.0,
        .y = 0.0,
        .width = (double)width,
        .height = (double)height,
    };
    gboolean rendered = rsvg_handle_render_document(handle, cr, &viewport, &err);
    cairo_destroy(cr);
    g_object_unref(handle);
    if (!rendered) {
        if (err)
            g_error_free(err);
        cairo_surface_destroy(surface);
        wsap_image_free(out);
        return false;
    }

    cairo_surface_flush(surface);
    const uint8_t *src_data = cairo_image_surface_get_data(surface);
    int stride = cairo_image_surface_get_stride(surface);
    for (uint32_t y = 0; y < height; y++) {
        const uint32_t *srow = (const uint32_t *)(src_data + (size_t)y * (size_t)stride);
        uint8_t *drow = out->rgba + (size_t)y * (size_t)width * 4;
        for (uint32_t x = 0; x < width; x++) {
            /* Cairo ARGB32 uses native-endian premultiplied 32-bit pixels. */
            uint32_t p = srow[x];
            uint32_t a = (p >> 24) & 0xffu;
            uint32_t r = (p >> 16) & 0xffu;
            uint32_t g = (p >> 8) & 0xffu;
            uint32_t b = p & 0xffu;
            if (a > 0 && a < 255) {
                r = (r * 255u + a / 2u) / a;
                g = (g * 255u + a / 2u) / a;
                b = (b * 255u + a / 2u) / a;
                if (r > 255u) r = 255u;
                if (g > 255u) g = 255u;
                if (b > 255u) b = 255u;
            }
            drow[x * 4 + 0] = (uint8_t)r;
            drow[x * 4 + 1] = (uint8_t)g;
            drow[x * 4 + 2] = (uint8_t)b;
            drow[x * 4 + 3] = (uint8_t)a;
        }
    }
    cairo_surface_destroy(surface);
    return true;
#else
    (void)width;
    (void)height;
    return false;
#endif
}

bool wsap_image_decode(const uint8_t *data, size_t len, struct wsap_image *out)
{
    if (!data || len == 0 || !out)
        return false;
    memset(out, 0, sizeof(*out));

    if (len >= 3 && data[0] == 'P' && (data[1] == '3' || data[1] == '6'))
        return decode_ppm(data, len, out);
    if (len >= 54 && data[0] == 'B' && data[1] == 'M')
        return decode_bmp(data, len, out);
#ifdef WSAP_HAS_LIBPNG
    if (len >= 8 && memcmp(data, "\x89PNG\r\n\x1a\n", 8) == 0)
        return decode_png(data, len, out);
#endif
#ifdef WSAP_HAS_LIBJPEG
    if (len >= 3 && data[0] == 0xff && data[1] == 0xd8 && data[2] == 0xff)
        return decode_jpeg(data, len, out);
#endif
#ifdef WSAP_HAS_LIBWEBP
    if (len >= 12 && memcmp(data, "RIFF", 4) == 0 && memcmp(data + 8, "WEBP", 4) == 0)
        return decode_webp(data, len, out);
#endif
#ifdef WSAP_HAS_RSVG
    wsap_svg_info info;
    if (wsap_svg_parse_info((const char *)data, len, &info))
        return wsap_svg_rasterize(data, len, 0, 0, out);
#endif
    return false;
}

bool wsap_image_load_file(const char *path, struct wsap_image *out)
{
    if (!path || !out)
        return false;
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return false;
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return false;
    }
    long sz = ftell(fp);
    if (sz <= 0 || fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return false;
    }
    uint8_t *buf = malloc((size_t)sz);
    if (!buf) {
        fclose(fp);
        return false;
    }
    size_t got = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    if (got != (size_t)sz) {
        free(buf);
        return false;
    }
    bool ok = wsap_image_decode(buf, got, out);
    free(buf);
    return ok;
}

void wsap_image_view_init(wsap_image_view *view)
{
    if (!view)
        return;
    view->zoom = 1.0;
    view->min_zoom = 0.05;
    view->max_zoom = 32.0;
}

static double clamp_zoom(const wsap_image_view *view, double z)
{
    if (z < view->min_zoom)
        return view->min_zoom;
    if (z > view->max_zoom)
        return view->max_zoom;
    return z;
}

void wsap_image_view_zoom_in(wsap_image_view *view)
{
    if (!view)
        return;
    view->zoom = clamp_zoom(view, view->zoom * 1.25);
}

void wsap_image_view_zoom_out(wsap_image_view *view)
{
    if (!view)
        return;
    view->zoom = clamp_zoom(view, view->zoom / 1.25);
}

void wsap_image_view_reset_zoom(wsap_image_view *view)
{
    if (view)
        view->zoom = clamp_zoom(view, 1.0);
}

void wsap_image_view_actual_size(wsap_image_view *view)
{
    if (view)
        view->zoom = clamp_zoom(view, 1.0);
}

bool wsap_image_view_fit_to_view(wsap_image_view *view, uint32_t img_w,
                                 uint32_t img_h, uint32_t view_w,
                                 uint32_t view_h)
{
    if (!view || img_w == 0 || img_h == 0 || view_w == 0 || view_h == 0)
        return false;
    double sx = (double)view_w / (double)img_w;
    double sy = (double)view_h / (double)img_h;
    view->zoom = clamp_zoom(view, sx < sy ? sx : sy);
    return true;
}
