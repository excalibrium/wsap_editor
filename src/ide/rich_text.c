#include "ide/rich_text.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "editor/syntax.h"
#include "ide/viewers.h"

#define RICH_MAX_TABLE_COLS 16u
#define RICH_MAX_LINE_TOKENS 256u

static bool push_bytes(struct wsap_rich_text *rt, const char *src, size_t len)
{
    if (len >= SIZE_MAX - rt->len) return false;
    size_t need = rt->len + len + 1u;
    if (need > rt->cap) {
        size_t cap = rt->cap ? rt->cap : 256u;
        while (cap < need) cap = cap > SIZE_MAX / 2u ? need : cap * 2u;
        char *next = realloc(rt->text, cap);
        if (!next) return false;
        rt->text = next;
        rt->cap = cap;
    }
    if (len > 0u) memcpy(rt->text + rt->len, src, len);
    rt->len += len;
    rt->text[rt->len] = '\0';
    return true;
}

static bool push_run(struct wsap_rich_text *rt, size_t start, unsigned styles, uint8_t tok,
                     const char *url, size_t url_len)
{
    if (!styles || rt->len == start) return true;
    if (rt->run_count > 0u) {
        struct wsap_rich_run *last = &rt->runs[rt->run_count - 1u];
        if (last->start + last->len == start && last->styles == styles && last->tok == tok &&
            (!url ? !last->url : (last->url && strlen(last->url) == url_len &&
                                  (url_len == 0u || memcmp(last->url, url, url_len) == 0)))) {
            last->len = rt->len - last->start;
            return true;
        }
    }
    if (rt->run_count == rt->run_cap) {
        if (rt->run_cap > SIZE_MAX / 2u / sizeof(*rt->runs)) return false;
        size_t cap = rt->run_cap ? rt->run_cap * 2u : 16u;
        struct wsap_rich_run *next = realloc(rt->runs, cap * sizeof(*next));
        if (!next) return false;
        rt->runs = next;
        rt->run_cap = cap;
    }
    if (url && url_len == SIZE_MAX) return false;
    char *target = url ? malloc(url_len + 1u) : NULL;
    if (url && !target) return false;
    if (url) {
        memcpy(target, url, url_len);
        target[url_len] = '\0';
    }
    rt->runs[rt->run_count++] = (struct wsap_rich_run){
        .start = start, .len = rt->len - start, .url = target, .styles = styles, .tok = tok,
    };
    return true;
}

/* styles must include WSAP_RICH_LINK exactly when url is not NULL. */
static bool push_linked(struct wsap_rich_text *rt, const char *src, size_t len,
                        unsigned styles, uint8_t tok, const char *url, size_t url_len)
{
    size_t start = rt->len;
    size_t from = 0u;
    for (size_t i = 0u; i < len; i++) {
        bool tab = src[i] == '\t';
        bool nbsp = i + 1u < len && (unsigned char)src[i] == 0xC2u &&
                    (unsigned char)src[i + 1u] == 0xA0u;
        if (!tab && !nbsp) continue;
        if (!push_bytes(rt, src + from, i - from) ||
            !push_bytes(rt, "    ", tab ? 4u : 1u)) {
            return false;
        }
        i += nbsp ? 1u : 0u;
        from = i + 1u;
    }
    return push_bytes(rt, src + from, len - from) &&
           push_run(rt, start, styles, tok, url, url_len);
}

static bool push_text(struct wsap_rich_text *rt, const char *src, size_t len,
                      unsigned styles, uint8_t tok)
{
    return push_linked(rt, src, len, styles, tok, NULL, 0u);
}

/* Returns the length of the URL at the start of text, or 0. As in GitHub Flavored
 * Markdown, the URL excludes trailing punctuation and unbalanced brackets. */
static size_t url_length(const char *text, size_t len)
{
    size_t scheme = len > 8u && memcmp(text, "https://", 8u) == 0 ? 8u
                  : len > 7u && memcmp(text, "http://", 7u) == 0 ? 7u : 0u;
    if (!scheme || !isalnum((unsigned char)text[scheme])) return 0u;
    size_t end = scheme;
    int64_t parens = 0, squares = 0;
    for (; end < len; end++) {
        unsigned char c = (unsigned char)text[end];
        bool nbsp = c == 0xC2u && end + 1u < len && (unsigned char)text[end + 1u] == 0xA0u;
        if (c <= 0x20u || c == 0x7Fu || nbsp || strchr("<>\"`", (int)c)) break;
        parens += (c == '(') - (c == ')');
        squares += (c == '[') - (c == ']');
    }
    while (end > scheme) {
        unsigned char c = (unsigned char)text[end - 1u];
        if (c == ')' && parens < 0) parens++;
        else if (c == ']' && squares < 0) squares++;
        else if (!strchr("?!.,:;*_~'", (int)c)) break;
        end--;
    }
    return end;
}

/* Appends text whose URLs become links. */
static bool push_prose(struct wsap_rich_text *rt, const char *src, size_t len, unsigned styles)
{
    size_t from = 0u;
    for (size_t i = 0u; i < len;) {
        bool boundary = i == 0u || !isalnum((unsigned char)src[i - 1u]);
        size_t url = src[i] == 'h' && boundary ? url_length(src + i, len - i) : 0u;
        if (!url) {
            i++;
            continue;
        }
        if (!push_text(rt, src + from, i - from, styles, WSAP_TOK_DEFAULT) ||
            !push_linked(rt, src + i, url, styles | WSAP_RICH_LINK, WSAP_TOK_DEFAULT,
                         src + i, url)) {
            return false;
        }
        i += url;
        from = i;
    }
    return push_text(rt, src + from, len - from, styles, WSAP_TOK_DEFAULT);
}

static bool push_spaces(struct wsap_rich_text *rt, size_t count)
{
    while (count-- > 0u) {
        if (!push_bytes(rt, " ", 1u)) return false;
    }
    return true;
}

static bool begin_line(struct wsap_rich_text *rt)
{
    bool mid_line = rt->len > 0u && rt->text[rt->len - 1u] != '\n';
    /* Appending nothing still allocates the empty string. */
    return push_bytes(rt, "\n", mid_line ? 1u : 0u);
}

bool wsap_rich_text_append(struct wsap_rich_text *rt, const char *utf8, size_t len,
                           unsigned styles)
{
    return rt && utf8 && push_prose(rt, utf8, len, styles);
}

bool wsap_rich_text_append_link(struct wsap_rich_text *rt, const char *utf8, size_t len,
                                const char *url)
{
    return rt && utf8 && url &&
           push_linked(rt, utf8, len, WSAP_RICH_LINK, WSAP_TOK_DEFAULT, url, strlen(url));
}

bool wsap_rich_text_append_rule(struct wsap_rich_text *rt)
{
    return rt && begin_line(rt) &&
           push_text(rt, "---", 3u, WSAP_RICH_RULE, WSAP_TOK_DEFAULT) &&
           push_bytes(rt, "\n", 1u);
}

const struct wsap_rich_run *wsap_rich_text_run_at(const struct wsap_rich_text *rt, size_t off)
{
    size_t lo = 0u, hi = rt ? rt->run_count : 0u;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        if (rt->runs[mid].start + rt->runs[mid].len <= off) {
            lo = mid + 1u;
        } else {
            hi = mid;
        }
    }
    return rt && lo < rt->run_count ? &rt->runs[lo] : NULL;
}

void wsap_rich_text_free(struct wsap_rich_text *rt)
{
    if (!rt) return;
    free(rt->text);
    for (size_t i = 0u; i < rt->run_count; i++) free(rt->runs[i].url);
    free(rt->runs);
    *rt = (struct wsap_rich_text){ 0 };
}

static unsigned span_styles(const wsap_md_span *span)
{
    return (span->styles & WSAP_MD_SPAN_BOLD ? WSAP_RICH_BOLD : 0u) |
           (span->styles & WSAP_MD_SPAN_ITALIC ? WSAP_RICH_ITALIC : 0u) |
           (span->styles & WSAP_MD_SPAN_CODE ? WSAP_RICH_CODE : 0u) |
           (span->styles & WSAP_MD_SPAN_LINK ? WSAP_RICH_LINK : 0u);
}

/* Appends blk->text[from, to) with its spans. Indents each line that follows a
 * hard break. */
static bool push_inline(struct wsap_rich_text *rt, const wsap_md_block *blk,
                        size_t from, size_t to, unsigned base, size_t indent)
{
    size_t si = 0u;
    while (from < to) {
        while (si < blk->span_count && blk->spans[si].start + blk->spans[si].length <= from) si++;
        const wsap_md_span *span = si < blk->span_count ? &blk->spans[si] : NULL;
        bool inside = span && span->start <= from;
        size_t end = inside ? span->start + span->length : span ? span->start : to;
        if (end > to) end = to;
        const char *nl = memchr(blk->text + from, '\n', end - from);
        if (nl) end = (size_t)(nl - blk->text);
        unsigned styles = base | (inside ? span_styles(span) : 0u);
        const char *at = blk->text + from;
        const char *url = inside ? span->url : NULL;
        bool ok = url ? push_linked(rt, at, end - from, styles, WSAP_TOK_DEFAULT, url, strlen(url))
                : styles & WSAP_RICH_CODE ? push_text(rt, at, end - from, styles, WSAP_TOK_DEFAULT)
                : push_prose(rt, at, end - from, styles);
        if (!ok) return false;
        from = end;
        if (nl) {
            if (!push_bytes(rt, "\n", 1u) || !push_spaces(rt, indent)) return false;
            from++;
        }
    }
    return true;
}

static bool push_list_item(struct wsap_rich_text *rt, const wsap_md_block *blk)
{
    char marker[16];
    if (blk->ordered) {
        snprintf(marker, sizeof(marker), "%u. ", (unsigned)blk->ordinal);
    } else {
        snprintf(marker, sizeof(marker), "\xE2\x80\xA2 ");
    }
    size_t depth = 2u * (size_t)blk->level;
    size_t indent = depth + (blk->ordered ? strlen(marker) : 2u);
    return push_spaces(rt, depth) &&
           push_text(rt, marker, strlen(marker), WSAP_RICH_MARKER, WSAP_TOK_DEFAULT) &&
           push_inline(rt, blk, 0u, strlen(blk->text), 0u, indent);
}

/* ty tags the display form of a type, such as "<class 'int'>", as XML. Real markup
 * has a closing tag, an empty-element tag, or a declaration. */
static bool has_markup(const char *code)
{
    return strstr(code, "</") || strstr(code, "/>") || strstr(code, "<?") || strstr(code, "<!");
}

static bool push_code(struct wsap_rich_text *rt, const wsap_md_block *blk)
{
    const char *code = blk->text;
    size_t len = strlen(code);
    while (len > 0u && code[len - 1u] == '\n') len--;

    /* A tag can carry attributes, as in "rust,no_run". */
    const char *tag = blk->lang ? blk->lang : "";
    enum wsap_lang lang = wsap_lang_from_id(tag, strcspn(tag, ", "));
    if (strcmp(tag, "xml") == 0 && !has_markup(code)) lang = WSAP_LANG_PLAIN;
    struct wsap_syntax *syn = lang != WSAP_LANG_PLAIN ? wsap_syntax_create(lang) : NULL;
    bool parsed = syn && wsap_syntax_parse(syn, code, len);
    /* An untagged fence usually holds prose or program output. */
    unsigned style = tag[0] ? WSAP_RICH_CODE_BLOCK : 0u;
    bool ok = true;
    size_t start = 0u;
    for (uint32_t line = 0u; ok && start < len; line++) {
        const char *nl = memchr(code + start, '\n', len - start);
        size_t line_len = nl ? (size_t)(nl - code) - start : len - start;
        struct wsap_tok toks[RICH_MAX_LINE_TOKENS];
        size_t count = (parsed && start <= UINT32_MAX && line_len <= UINT32_MAX)
            ? wsap_syntax_tokens_for_line(syn, line, (uint32_t)start, (uint32_t)line_len,
                                          code + start, toks, RICH_MAX_LINE_TOKENS)
            : 0u;
        size_t at = 0u;
        for (size_t i = 0u; ok && i < count; i++) {
            size_t ts = toks[i].start;
            size_t te = ts + toks[i].len;
            if (ts < at) ts = at;
            if (te > line_len) te = line_len;
            if (te <= ts) continue;
            ok = push_text(rt, code + start + at, ts - at, style, WSAP_TOK_DEFAULT) &&
                 push_text(rt, code + start + ts, te - ts, style, toks[i].kind);
            at = te;
        }
        ok = ok && (style ? push_text(rt, code + start + at, line_len - at, style, WSAP_TOK_DEFAULT)
                          : push_prose(rt, code + start, line_len, 0u)) &&
             (!nl || push_bytes(rt, "\n", 1u));
        if (!nl) break;
        start += line_len + 1u;
    }
    wsap_syntax_destroy(syn);
    return ok;
}

static size_t cell_end(const char *text, size_t from)
{
    return from + strcspn(text + from, "\n");
}

static size_t count_codepoints(const char *text, size_t from, size_t to)
{
    size_t n = 0u;
    for (; from < to; from++) n += ((unsigned char)text[from] & 0xC0u) != 0x80u;
    return n;
}

/* Appends table rows with padded columns. The rows before the separator form the
 * header. */
static bool push_table(struct wsap_rich_text *rt, const wsap_md_block *rows, size_t count)
{
    size_t widths[RICH_MAX_TABLE_COLS] = { 0 };
    for (size_t r = 0u; r < count; r++) {
        const char *text = rows[r].text;
        size_t from = 0u;
        for (size_t c = 0u; c < RICH_MAX_TABLE_COLS; c++) {
            size_t to = cell_end(text, from);
            size_t w = count_codepoints(text, from, to);
            if (w > widths[c]) widths[c] = w;
            if (!text[to]) break;
            from = to + 1u;
        }
    }
    unsigned style = WSAP_RICH_BOLD;
    for (size_t r = 0u; r < count; r++) {
        if (rows[r].is_table_separator) {
            style = 0u;
            continue;
        }
        if (!begin_line(rt)) return false;
        const char *text = rows[r].text;
        size_t from = 0u;
        for (size_t c = 0u; c < RICH_MAX_TABLE_COLS; c++) {
            size_t to = cell_end(text, from);
            if (!push_inline(rt, &rows[r], from, to, style, 0u)) return false;
            if (!text[to]) break;
            if (!push_spaces(rt, widths[c] - count_codepoints(text, from, to) + 2u)) return false;
            from = to + 1u;
        }
    }
    return true;
}

static bool needs_blank_line(wsap_md_block_kind prev, wsap_md_block_kind next)
{
    if (prev == WSAP_MD_HEADING || prev == WSAP_MD_RULE || next == WSAP_MD_RULE) return false;
    if (next == WSAP_MD_LIST_ITEM) return prev != WSAP_MD_LIST_ITEM && prev != WSAP_MD_PARAGRAPH;
    return true;
}

bool wsap_rich_text_append_markdown(struct wsap_rich_text *rt, const char *md, size_t len)
{
    if (!rt || !md) return false;
    wsap_md_doc doc;
    if (!wsap_md_parse(md, len, &doc)) return false;
    bool ok = begin_line(rt);
    for (size_t i = 0u; ok && i < doc.block_count; i++) {
        const wsap_md_block *blk = &doc.blocks[i];
        size_t text_len = strlen(blk->text);
        if (i > 0u) {
            ok = begin_line(rt) && (!needs_blank_line(blk[-1].kind, blk->kind) ||
                                    push_bytes(rt, "\n", 1u));
            if (!ok) break;
        }
        switch (blk->kind) {
        case WSAP_MD_HEADING:
            ok = push_inline(rt, blk, 0u, text_len, WSAP_RICH_BOLD, 0u);
            break;
        case WSAP_MD_PARAGRAPH:
            ok = push_inline(rt, blk, 0u, text_len, 0u, 0u);
            break;
        case WSAP_MD_QUOTE:
            ok = push_spaces(rt, 2u) &&
                 push_inline(rt, blk, 0u, text_len, WSAP_RICH_QUOTE, 2u);
            break;
        case WSAP_MD_LIST_ITEM:
            ok = push_list_item(rt, blk);
            break;
        case WSAP_MD_CODE_BLOCK:
            ok = push_code(rt, blk);
            break;
        case WSAP_MD_RULE:
            ok = wsap_rich_text_append_rule(rt);
            break;
        case WSAP_MD_TABLE_ROW: {
            size_t end = i;
            while (end < doc.block_count && doc.blocks[end].kind == WSAP_MD_TABLE_ROW) end++;
            ok = push_table(rt, blk, end - i);
            i = end - 1u;
            break;
        }
        }
    }
    wsap_md_free(&doc);
    return ok;
}
