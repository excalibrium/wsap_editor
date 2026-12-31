#define _POSIX_C_SOURCE 200809L

#include "ide/viewers.h"

#ifdef _WIN32
#include <unistd.h>
#endif
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <md4c.h>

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
#elif defined(WSAP_HAS_LUNASVG)
#include "ide/svg.h"
#endif

#define WSAP_MAX_IMAGE_DIM 16384u
#define WSAP_MAX_IMAGE_FILE_BYTES (64u * 1024u * 1024u)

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
    if (sb->len >= SIZE_MAX - 1u || len > SIZE_MAX - 1u - sb->len)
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

#define MD_MAX_LIST_DEPTH 32u

/* Converts md4c callbacks into flat blocks. blk and text describe the block
 * under construction while open is true. */
typedef struct md_builder {
    wsap_md_doc *doc;
    size_t block_cap;
    wsap_md_block blk;
    strbuf text;
    size_t span_cap;
    bool open;
    bool first_cell;
    /* A list item owns the next paragraph, or an empty block if none follows. */
    bool item_pending;
    size_t quote_depth;
    size_t list_depth;
    struct {
        bool ordered;
        uint32_t next;
    } lists[MD_MAX_LIST_DEPTH];
    /* Nesting counts, because CommonMark allows emphasis inside emphasis. */
    size_t bold, italic, code, link;
    char *url;
} md_builder;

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

static bool md_close(md_builder *b)
{
    if (!b->open)
        return true;
    if (b->doc->block_count == b->block_cap) {
        size_t cap = b->block_cap ? b->block_cap * 2 : 16;
        wsap_md_block *next = realloc(b->doc->blocks, cap * sizeof(*next));
        if (!next)
            return false;
        b->doc->blocks = next;
        b->block_cap = cap;
    }
    b->blk.text = b->text.data ? b->text.data : dup_mem("", 0);
    b->text = (strbuf){ 0 };
    if (!b->blk.text)
        return false;
    b->doc->blocks[b->doc->block_count++] = b->blk;
    b->blk = (wsap_md_block){ 0 };
    b->open = false;
    return true;
}

static void md_open(md_builder *b, wsap_md_block_kind kind)
{
    b->blk = (wsap_md_block){ .kind = kind };
    b->span_cap = 0;
    b->open = true;
    if (kind != WSAP_MD_LIST_ITEM)
        return;
    b->item_pending = false;
    if (b->list_depth == 0)
        return;
    size_t level = b->list_depth - 1;
    size_t slot = level < MD_MAX_LIST_DEPTH ? level : MD_MAX_LIST_DEPTH - 1;
    b->blk.level = (uint8_t)(level < UINT8_MAX ? level : UINT8_MAX);
    b->blk.ordered = b->lists[slot].ordered;
    b->blk.ordinal = b->lists[slot].next++;
}

static void md_open_text(md_builder *b)
{
    md_open(b, b->item_pending ? WSAP_MD_LIST_ITEM
             : b->quote_depth  ? WSAP_MD_QUOTE
                               : WSAP_MD_PARAGRAPH);
}

/* Finishes the open block and emits a pending item that has no text of its own,
 * so that a list marker is not lost before a nested block. */
static bool md_flush(md_builder *b)
{
    if (!md_close(b))
        return false;
    if (!b->item_pending)
        return true;
    md_open(b, WSAP_MD_LIST_ITEM);
    return md_close(b);
}

static bool md_append(md_builder *b, const char *src, size_t len)
{
    /* md4c omits the paragraph block around the text of tight list items. */
    if (!b->open)
        md_open_text(b);
    size_t start = b->text.len;
    if (!sb_push(&b->text, src, len))
        return false;
    unsigned styles = (b->bold ? WSAP_MD_SPAN_BOLD : 0u) |
                      (b->italic ? WSAP_MD_SPAN_ITALIC : 0u) |
                      (b->code ? WSAP_MD_SPAN_CODE : 0u) |
                      (b->link ? WSAP_MD_SPAN_LINK : 0u);
    if (!styles || len == 0)
        return true;

    wsap_md_block *blk = &b->blk;
    if (blk->span_count > 0) {
        wsap_md_span *last = &blk->spans[blk->span_count - 1];
        if (last->start + last->length == start && last->styles == styles &&
            (!b->link || strcmp(last->url, b->url) == 0)) {
            last->length += len;
            return true;
        }
    }
    if (blk->span_count == b->span_cap) {
        size_t cap = b->span_cap ? b->span_cap * 2 : 4;
        wsap_md_span *next = realloc(blk->spans, cap * sizeof(*next));
        if (!next)
            return false;
        blk->spans = next;
        b->span_cap = cap;
    }
    char *url = b->link ? dup_mem(b->url, strlen(b->url)) : NULL;
    if (b->link && !url)
        return false;
    blk->spans[blk->span_count++] = (wsap_md_span){
        .styles = styles, .start = start, .length = len, .url = url,
    };
    return true;
}

static size_t utf8_encode(uint32_t cp, char out[4])
{
    if (cp == 0 || cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu))
        cp = 0xFFFDu;
    if (cp < 0x80u) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800u) {
        out[0] = (char)(0xC0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2;
    }
    if (cp < 0x10000u) {
        out[0] = (char)(0xE0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3;
    }
    out[0] = (char)(0xF0u | (cp >> 18));
    out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
    out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    out[3] = (char)(0x80u | (cp & 0x3Fu));
    return 4;
}

/* Encodes the character for an entity such as "&lt;" or "&#x41;" and returns its
 * length, or 0 for an unknown name. */
static size_t decode_entity(const char *src, size_t len, char out[4])
{
    static const struct {
        const char *name;
        uint32_t cp;
    } names[] = {
        { "amp", '&' },        { "lt", '<' },         { "gt", '>' },
        { "quot", '"' },       { "apos", '\'' },      { "nbsp", 0xA0 },
        { "ensp", 0x2002 },    { "emsp", 0x2003 },    { "thinsp", 0x2009 },
        { "ndash", 0x2013 },   { "mdash", 0x2014 },   { "hellip", 0x2026 },
        { "lsquo", 0x2018 },   { "rsquo", 0x2019 },   { "ldquo", 0x201C },
        { "rdquo", 0x201D },   { "laquo", 0xAB },     { "raquo", 0xBB },
        { "bull", 0x2022 },    { "middot", 0xB7 },    { "deg", 0xB0 },
        { "times", 0xD7 },     { "divide", 0xF7 },    { "plusmn", 0xB1 },
        { "ne", 0x2260 },      { "le", 0x2264 },      { "ge", 0x2265 },
        { "larr", 0x2190 },    { "rarr", 0x2192 },    { "uarr", 0x2191 },
        { "darr", 0x2193 },    { "copy", 0xA9 },      { "reg", 0xAE },
        { "trade", 0x2122 },   { "sect", 0xA7 },      { "para", 0xB6 },
    };
    if (len > 3 && src[1] == '#') {
        bool hex = src[2] == 'x' || src[2] == 'X';
        uint32_t cp = 0;
        for (size_t i = hex ? 3 : 2; i < len && src[i] != ';'; i++) {
            unsigned char c = (unsigned char)src[i];
            uint32_t digit;
            if (c >= '0' && c <= '9') {
                digit = (uint32_t)(c - '0');
            } else if (hex && c >= 'a' && c <= 'f') {
                digit = (uint32_t)(c - 'a') + 10u;
            } else if (hex && c >= 'A' && c <= 'F') {
                digit = (uint32_t)(c - 'A') + 10u;
            } else {
                return 0;
            }
            if (cp <= 0x10FFFFu) {
                cp = cp * (hex ? 16u : 10u) + digit;
            }
        }
        return utf8_encode(cp, out);
    }
    for (size_t i = 0; len > 2 && i < sizeof(names) / sizeof(names[0]); i++) {
        if (strlen(names[i].name) == len - 2 &&
            memcmp(names[i].name, src + 1, len - 2) == 0)
            return utf8_encode(names[i].cp, out);
    }
    return 0;
}

/* md4c reports any well-formed name, so an unknown entity stays as written. */
static bool md_append_entity(md_builder *b, const char *src, size_t len)
{
    char utf8[4];
    size_t n = decode_entity(src, len, utf8);
    return n ? md_append(b, utf8, n) : md_append(b, src, len);
}

/* Returns the text of attr with its entities decoded, or NULL on failure. */
static char *dup_attribute(const MD_ATTRIBUTE *attr)
{
    strbuf out = { 0 };
    bool ok = sb_push(&out, "", 0);
    for (size_t i = 0; ok && attr->size > 0 && attr->substr_offsets[i] < attr->size; i++) {
        const char *part = attr->text + attr->substr_offsets[i];
        size_t len = attr->substr_offsets[i + 1] - attr->substr_offsets[i];
        char utf8[4];
        size_t n = attr->substr_types[i] == MD_TEXT_ENTITY ? decode_entity(part, len, utf8) : 0;
        ok = n ? sb_push(&out, utf8, n) : sb_push(&out, part, len);
    }
    if (!ok)
        sb_free(&out);
    return out.data;
}

static int md_enter_block(MD_BLOCKTYPE type, void *detail, void *ud)
{
    md_builder *b = ud;
    switch (type) {
    case MD_BLOCK_DOC:
    case MD_BLOCK_THEAD:
    case MD_BLOCK_TBODY:
        return 0;
    case MD_BLOCK_TH:
    case MD_BLOCK_TD: {
        bool first = b->first_cell;
        b->first_cell = false;
        return first || sb_push(&b->text, "\n", 1) ? 0 : -1;
    }
    case MD_BLOCK_P:
        if (!md_close(b))
            return -1;
        md_open_text(b);
        return 0;
    default:
        break;
    }

    if (!md_flush(b))
        return -1;
    switch (type) {
    case MD_BLOCK_QUOTE:
        b->quote_depth++;
        break;
    case MD_BLOCK_UL:
    case MD_BLOCK_OL: {
        size_t slot = b->list_depth < MD_MAX_LIST_DEPTH ? b->list_depth
                                                        : MD_MAX_LIST_DEPTH - 1;
        b->lists[slot].ordered = type == MD_BLOCK_OL;
        b->lists[slot].next = type == MD_BLOCK_OL
            ? ((const MD_BLOCK_OL_DETAIL *)detail)->start : 0u;
        b->list_depth++;
        break;
    }
    case MD_BLOCK_LI:
        b->item_pending = true;
        break;
    case MD_BLOCK_HR:
        md_open(b, WSAP_MD_RULE);
        break;
    case MD_BLOCK_H:
        md_open(b, WSAP_MD_HEADING);
        b->blk.level = (uint8_t)((const MD_BLOCK_H_DETAIL *)detail)->level;
        break;
    case MD_BLOCK_CODE: {
        const MD_ATTRIBUTE *lang = &((const MD_BLOCK_CODE_DETAIL *)detail)->lang;
        md_open(b, WSAP_MD_CODE_BLOCK);
        b->blk.lang = dup_mem(lang->text, lang->size);
        return b->blk.lang ? 0 : -1;
    }
    case MD_BLOCK_TR:
        md_open(b, WSAP_MD_TABLE_ROW);
        b->first_cell = true;
        break;
    default:
        break;
    }
    return 0;
}

static int md_leave_block(MD_BLOCKTYPE type, void *detail, void *ud)
{
    (void)detail;
    md_builder *b = ud;
    if (type == MD_BLOCK_TH || type == MD_BLOCK_TD)
        return 0;
    if (!md_close(b))
        return -1;
    switch (type) {
    case MD_BLOCK_QUOTE:
        b->quote_depth--;
        break;
    case MD_BLOCK_UL:
    case MD_BLOCK_OL:
        b->list_depth--;
        break;
    case MD_BLOCK_LI:
        return md_flush(b) ? 0 : -1;
    case MD_BLOCK_THEAD:
        md_open(b, WSAP_MD_TABLE_ROW);
        b->blk.is_table_separator = true;
        return md_close(b) ? 0 : -1;
    default:
        break;
    }
    return 0;
}

static int md_enter_span(MD_SPANTYPE type, void *detail, void *ud)
{
    md_builder *b = ud;
    switch (type) {
    case MD_SPAN_STRONG: b->bold++; break;
    case MD_SPAN_EM: b->italic++; break;
    case MD_SPAN_CODE: b->code++; break;
    case MD_SPAN_A:
    case MD_SPAN_IMG: {
        /* An image inside a link keeps the target of the link. */
        if (b->link++ > 0)
            break;
        const MD_ATTRIBUTE *url = type == MD_SPAN_A
            ? &((const MD_SPAN_A_DETAIL *)detail)->href
            : &((const MD_SPAN_IMG_DETAIL *)detail)->src;
        b->url = dup_attribute(url);
        if (!b->url)
            return -1;
        break;
    }
    default:
        break;
    }
    return 0;
}

static int md_leave_span(MD_SPANTYPE type, void *detail, void *ud)
{
    (void)detail;
    md_builder *b = ud;
    switch (type) {
    case MD_SPAN_STRONG: b->bold--; break;
    case MD_SPAN_EM: b->italic--; break;
    case MD_SPAN_CODE: b->code--; break;
    case MD_SPAN_A:
    case MD_SPAN_IMG:
        if (--b->link == 0) {
            free(b->url);
            b->url = NULL;
        }
        break;
    default:
        break;
    }
    return 0;
}

static int md_text(MD_TEXTTYPE type, const MD_CHAR *text, MD_SIZE size, void *ud)
{
    static const char replacement[] = "\xEF\xBF\xBD";
    md_builder *b = ud;
    switch (type) {
    case MD_TEXT_NULLCHAR: return md_append(b, replacement, 3) ? 0 : -1;
    case MD_TEXT_BR: return md_append(b, "\n", 1) ? 0 : -1;
    case MD_TEXT_SOFTBR: return md_append(b, " ", 1) ? 0 : -1;
    case MD_TEXT_ENTITY: return md_append_entity(b, text, size) ? 0 : -1;
    default: break;
    }
    /* md4c leaves NUL bytes in code, where they would end the block text early. */
    if (!text || size == 0)
        return 0;
    const char *nul;
    while ((nul = memchr(text, '\0', size))) {
        size_t len = (size_t)(nul - text);
        if (!md_append(b, text, len) || !md_append(b, replacement, 3))
            return -1;
        text += len + 1;
        size -= (MD_SIZE)len + 1;
    }
    return md_append(b, text, size) ? 0 : -1;
}

bool wsap_md_parse(const char *src, size_t len, wsap_md_doc *doc)
{
    if (!doc)
        return false;
    memset(doc, 0, sizeof(*doc));
    if (!src || len == 0)
        return true;
    if (len > UINT_MAX)
        return false;

    /* Raw HTML has no renderer here, so it stays visible as text. */
    const MD_PARSER parser = {
        .flags = MD_FLAG_TABLES | MD_FLAG_NOHTML,
        .enter_block = md_enter_block,
        .leave_block = md_leave_block,
        .enter_span = md_enter_span,
        .leave_span = md_leave_span,
        .text = md_text,
    };
    md_builder b = { .doc = doc };
    bool ok = md_parse(src, (MD_SIZE)len, &parser, &b) == 0;
    /* A failed parse can stop inside a block or link. */
    free_md_block(&b.blk);
    sb_free(&b.text);
    free(b.url);
    if (!ok)
        wsap_md_free(doc);
    return ok;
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
    size_t last = max_val - 1;
    if (cur > last)
        cur = last;
    if (delta < 0) {
        uint64_t mag = (uint64_t)(-(delta + 1)) + 1u;
        return mag >= cur ? 0 : cur - (size_t)mag;
    }
    uint64_t add = (uint64_t)delta;
    return add >= last - cur ? last : cur + (size_t)add;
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

static bool parse_ppm_uint(const char *tok, uint32_t max_val, uint32_t *out)
{
    if (!tok || !isdigit((unsigned char)tok[0]))
        return false;
    errno = 0;
    char *end = NULL;
    unsigned long v = strtoul(tok, &end, 10);
    if (errno == ERANGE || !end || *end != '\0' || v > max_val)
        return false;
    *out = (uint32_t)v;
    return true;
}

static bool decode_ppm(const uint8_t *data, size_t len, struct wsap_image *out)
{
    if (len < 3 || data[0] != 'P' || (data[1] != '3' && data[1] != '6'))
        return false;
    bool binary = (data[1] == '6');
    size_t pos = 2;
    char tok[64];
    uint32_t w = 0, h = 0, maxval = 0;
    if (!ppm_next_token(data, len, &pos, tok, sizeof(tok)) ||
        !parse_ppm_uint(tok, WSAP_MAX_IMAGE_DIM, &w))
        return false;
    if (!ppm_next_token(data, len, &pos, tok, sizeof(tok)) ||
        !parse_ppm_uint(tok, WSAP_MAX_IMAGE_DIM, &h))
        return false;
    if (!ppm_next_token(data, len, &pos, tok, sizeof(tok)) ||
        !parse_ppm_uint(tok, 65535u, &maxval))
        return false;
    if (w == 0 || h == 0 || maxval == 0)
        return false;

    if (!alloc_rgba(out, w, h))
        return false;
    size_t npix = (size_t)w * (size_t)h;

    if (binary) {
        if (pos >= len || !isspace((unsigned char)data[pos])) {
            wsap_image_free(out);
            return false;
        }
        pos++;
        size_t bps = maxval > 255 ? 2 : 1;
        if (npix > (len - pos) / (3u * bps)) {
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
                if (rgb[c] > maxval)
                    rgb[c] = maxval;
                if (maxval != 255)
                    rgb[c] = (rgb[c] * 255u) / maxval;
            }
            out->rgba[i * 4 + 0] = (uint8_t)rgb[0];
            out->rgba[i * 4 + 1] = (uint8_t)rgb[1];
            out->rgba[i * 4 + 2] = (uint8_t)rgb[2];
            out->rgba[i * 4 + 3] = 255;
        }
    } else {
        for (size_t i = 0; i < npix; i++) {
            for (int c = 0; c < 3; c++) {
                uint32_t v = 0;
                if (!ppm_next_token(data, len, &pos, tok, sizeof(tok)) ||
                    !parse_ppm_uint(tok, 65535u, &v)) {
                    wsap_image_free(out);
                    return false;
                }
                if (v > maxval)
                    v = maxval;
                if (maxval != 255)
                    v = (v * 255u) / maxval;
                out->rgba[i * 4 + c] = (uint8_t)v;
            }
            out->rgba[i * 4 + 3] = 255;
        }
    }
    return true;
}

static uint16_t rd_u16le(const uint8_t *p)
{
    return (uint16_t)((uint32_t)p[0] | ((uint32_t)p[1] << 8));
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
    if ((uint32_t)width > WSAP_MAX_IMAGE_DIM || height > WSAP_MAX_IMAGE_DIM)
        return false;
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

/* Heap-allocated decoder state keeps all mutable objects out of automatic
 * storage across setjmp/longjmp, satisfying ISO C17 7.13.2.1 without UB. */
struct wsap_jpeg_state {
    struct jpeg_decompress_struct cinfo;
    struct wsap_jpeg_err jerr;
    uint8_t *row;
};

static void wsap_jpeg_error_exit(j_common_ptr cinfo)
{
    struct wsap_jpeg_err *jerr = (struct wsap_jpeg_err *)cinfo->err;
    longjmp(jerr->env, 1);
}

static void wsap_jpeg_output_message(j_common_ptr cinfo)
{
    (void)cinfo;
}

static bool decode_jpeg(const uint8_t *data, size_t len, struct wsap_image *out)
{
    if (len == 0 || len > ULONG_MAX)
        return false;
    struct wsap_jpeg_state *st = calloc(1, sizeof(*st));
    if (!st)
        return false;
    st->cinfo.err = jpeg_std_error(&st->jerr.pub);
    st->jerr.pub.error_exit = wsap_jpeg_error_exit;
    st->jerr.pub.output_message = wsap_jpeg_output_message;
    if (setjmp(st->jerr.env)) {
        free(st->row);
        jpeg_destroy_decompress(&st->cinfo);
        free(st);
        wsap_image_free(out);
        return false;
    }
    jpeg_create_decompress(&st->cinfo);
    jpeg_mem_src(&st->cinfo, data, (unsigned long)len);
    if (jpeg_read_header(&st->cinfo, TRUE) != JPEG_HEADER_OK ||
        st->cinfo.image_width == 0 || st->cinfo.image_height == 0 ||
        st->cinfo.image_width > WSAP_MAX_IMAGE_DIM ||
        st->cinfo.image_height > WSAP_MAX_IMAGE_DIM) {
        jpeg_destroy_decompress(&st->cinfo);
        free(st);
        return false;
    }
    st->cinfo.out_color_space = JCS_RGB;
    jpeg_start_decompress(&st->cinfo);
    if (st->cinfo.output_components != 3 ||
        !alloc_rgba(out, st->cinfo.output_width, st->cinfo.output_height)) {
        jpeg_destroy_decompress(&st->cinfo);
        free(st);
        return false;
    }
    size_t row_bytes = (size_t)st->cinfo.output_width * 3u;
    st->row = malloc(row_bytes);
    if (!st->row) {
        jpeg_destroy_decompress(&st->cinfo);
        free(st);
        wsap_image_free(out);
        return false;
    }
    while (st->cinfo.output_scanline < st->cinfo.output_height) {
        JDIMENSION y = st->cinfo.output_scanline;
        JSAMPROW ptrs[1] = { st->row };
        jpeg_read_scanlines(&st->cinfo, ptrs, 1);
        uint8_t *dst = out->rgba + (size_t)y * (size_t)st->cinfo.output_width * 4u;
        for (JDIMENSION x = 0; x < st->cinfo.output_width; x++) {
            dst[x * 4u + 0u] = st->row[x * 3u + 0u];
            dst[x * 4u + 1u] = st->row[x * 3u + 1u];
            dst[x * 4u + 2u] = st->row[x * 3u + 2u];
            dst[x * 4u + 3u] = 255;
        }
    }
    free(st->row);
    st->row = NULL;
    jpeg_finish_decompress(&st->cinfo);
    jpeg_destroy_decompress(&st->cinfo);
    free(st);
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
        if (j >= tag_len)
            return false;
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
        if (end != val && isfinite(d) && d > 0.0) {
            out->width = d;
            out->has_width = true;
        }
    }
    if (find_svg_attr(start, tag_len, "height", val, sizeof(val))) {
        char *end = NULL;
        double d = strtod(val, &end);
        if (end != val && isfinite(d) && d > 0.0) {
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
        if (sscanf(val, "%lf %lf %lf %lf", &x, &y, &w, &h) == 4 &&
            isfinite(x) && isfinite(y) && isfinite(w) && isfinite(h) &&
            w > 0.0 && h > 0.0) {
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
            !isfinite(iw) || iw <= 0.0 || !isfinite(ih) || ih <= 0.0) {
            wsap_svg_info info;
            if (wsap_svg_parse_info((const char *)svg, len, &info)) {
                if (!isfinite(iw) || iw <= 0.0)
                    iw = info.has_width ? info.width : (info.has_viewbox ? info.viewbox_w : 256.0);
                if (!isfinite(ih) || ih <= 0.0)
                    ih = info.has_height ? info.height : (info.has_viewbox ? info.viewbox_h : 256.0);
            } else {
                if (!isfinite(iw) || iw <= 0.0)
                    iw = 256.0;
                if (!isfinite(ih) || ih <= 0.0)
                    ih = 256.0;
            }
        }
        if (width == 0) {
            double cw = ceil(iw);
            if (!isfinite(cw) || cw <= 0.0 || cw > (double)WSAP_MAX_IMAGE_DIM) {
                g_object_unref(handle);
                return false;
            }
            width = (uint32_t)cw;
        }
        if (height == 0) {
            double ch = ceil(ih);
            if (!isfinite(ch) || ch <= 0.0 || ch > (double)WSAP_MAX_IMAGE_DIM) {
                g_object_unref(handle);
                return false;
            }
            height = (uint32_t)ch;
        }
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
    if (!src_data || stride < 0 || (size_t)stride < (size_t)width * 4u) {
        cairo_surface_destroy(surface);
        wsap_image_free(out);
        return false;
    }
    for (uint32_t y = 0; y < height; y++) {
        const uint8_t *srow = src_data + (size_t)y * (size_t)stride;
        uint8_t *drow = out->rgba + (size_t)y * (size_t)width * 4u;
        for (uint32_t x = 0; x < width; x++) {
            /* Cairo ARGB32 uses native-endian premultiplied 32-bit pixels. */
            uint32_t p = 0;
            memcpy(&p, srow + (size_t)x * 4u, sizeof(p));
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
#elif defined(WSAP_HAS_LUNASVG)
    uint8_t *pixels = wsap_svg_render(svg, len, &width, &height, WSAP_MAX_IMAGE_DIM, false);
    if (!pixels) return false;
    out->width = width;
    out->height = height;
    out->rgba = pixels;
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
#if defined(WSAP_HAS_RSVG) || defined(WSAP_HAS_LUNASVG)
    wsap_svg_info info;
    if (wsap_svg_parse_info((const char *)data, len, &info))
        return wsap_svg_rasterize(data, len, 0, 0, out);
#endif
    return false;
}

static bool has_supported_image_header(const uint8_t *hdr, size_t hdr_len,
                                       size_t full_len)
{
    if (full_len >= 3 && hdr_len >= 2 && hdr[0] == 'P' && (hdr[1] == '3' || hdr[1] == '6'))
        return true;
    if (full_len >= 54 && hdr_len >= 2 && hdr[0] == 'B' && hdr[1] == 'M')
        return true;
#ifdef WSAP_HAS_LIBPNG
    if (full_len >= 8 && hdr_len >= 8 && memcmp(hdr, "\x89PNG\r\n\x1a\n", 8) == 0)
        return true;
#endif
#ifdef WSAP_HAS_LIBJPEG
    if (full_len >= 3 && hdr_len >= 3 && hdr[0] == 0xff && hdr[1] == 0xd8 && hdr[2] == 0xff)
        return true;
#endif
#ifdef WSAP_HAS_LIBWEBP
    if (full_len >= 12 && hdr_len >= 12 &&
        memcmp(hdr, "RIFF", 4) == 0 && memcmp(hdr + 8, "WEBP", 4) == 0)
        return true;
#endif
#if defined(WSAP_HAS_RSVG) || defined(WSAP_HAS_LUNASVG)
    size_t i = 0;
    if (hdr_len >= 3 && hdr[0] == 0xef && hdr[1] == 0xbb && hdr[2] == 0xbf)
        i = 3;
    while (i < hdr_len && isspace((unsigned char)hdr[i]))
        i++;
    if (i < hdr_len && hdr[i] == '<')
        return true;
#endif
    return false;
}

bool wsap_image_load_file(const char *path, struct wsap_image *out)
{
    if (!path || !out)
        return false;
    memset(out, 0, sizeof(*out));
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return false;
    struct stat st;
    if (fstat(fileno(fp), &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size <= 0 || (uint64_t)st.st_size > (uint64_t)WSAP_MAX_IMAGE_FILE_BYTES) {
        fclose(fp);
        return false;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return false;
    }
    long sz = ftell(fp);
    if (sz <= 0 || (uint64_t)sz > (uint64_t)WSAP_MAX_IMAGE_FILE_BYTES ||
        fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return false;
    }
    size_t total = (size_t)sz;
    uint8_t peek[512];
    size_t peek_want = total < sizeof(peek) ? total : sizeof(peek);
    size_t peek_got = fread(peek, 1, peek_want, fp);
    if (peek_got != peek_want || !has_supported_image_header(peek, peek_got, total)) {
        fclose(fp);
        return false;
    }
    uint8_t *buf = malloc(total);
    if (!buf) {
        fclose(fp);
        return false;
    }
    memcpy(buf, peek, peek_got);
    size_t rem = total - peek_got;
    size_t got_rem = rem > 0 ? fread(buf + peek_got, 1, rem, fp) : 0;
    fclose(fp);
    if (got_rem != rem) {
        free(buf);
        return false;
    }
    bool ok = wsap_image_decode(buf, total, out);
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
    if (!isfinite(z) || z < view->min_zoom)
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
