#define _POSIX_C_SOURCE 200809L

#include "ide/keymap.h"
#include "ide/config_file.h"
#include "default_keymap.h"
#include "editor_shortcuts.h"

#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <yyjson.h>

#if defined(__APPLE__)
#define WSAP_SECONDARY_MOD WSAP_MOD_SUPER
#else
#define WSAP_SECONDARY_MOD WSAP_MOD_CTRL
#endif

typedef enum wsap_ctx_node_kind {
    WSAP_CTX_IDENT = 0,
    WSAP_CTX_NOT,
    WSAP_CTX_AND,
    WSAP_CTX_OR,
    WSAP_CTX_DESCENDANT,
    WSAP_CTX_EQ,
    WSAP_CTX_NEQ,
    WSAP_CTX_LT,
    WSAP_CTX_GT,
    WSAP_CTX_IN,
} wsap_ctx_node_kind;

typedef struct wsap_ctx_node {
    wsap_ctx_node_kind kind;
    char *key;
    char *value;
    char **items;
    size_t item_count;
    struct wsap_ctx_node *left;
    struct wsap_ctx_node *right;
} wsap_ctx_node;

struct wsap_context_expr {
    wsap_ctx_node *root;
    size_t refs;
    char source[];
};

typedef struct wsap_km_entry {
    wsap_keybinding binding;
    wsap_context_expr *ctx_expr;
    size_t next;
} wsap_km_entry;

#define STROKE_BUCKETS 128u

/* One-based indices keep the links valid across array growth. */
struct stroke_bucket {
    size_t first;
    size_t last;
};

struct wsap_keymap {
    wsap_km_entry *entries;
    struct stroke_bucket strokes[STROKE_BUCKETS];
    size_t count;
    size_t cap;
    size_t parse_errors;
    size_t skipped_excluded;
    char **unknown_names;
    size_t unknown_count;
    size_t unknown_cap;
};

static void set_err(char *buf, size_t size, const char *msg)
{
    if (!buf || size == 0u) {
        return;
    }
    snprintf(buf, size, "%s", msg ? msg : "unknown error");
}

static char *dup_str_n(const char *s, size_t n)
{
    char *out = malloc(n + 1u);
    if (!out) {
        return NULL;
    }
    if (n > 0u) {
        memcpy(out, s, n);
    }
    out[n] = '\0';
    return out;
}

static char *dup_str(const char *s)
{
    return s ? dup_str_n(s, strlen(s)) : NULL;
}

static bool ascii_ieq_n(const char *a, size_t a_len, const char *b)
{
    size_t b_len = strlen(b);
    if (a_len != b_len) {
        return false;
    }
    for (size_t i = 0u; i < a_len; i++) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) {
            return false;
        }
    }
    return true;
}

static bool ascii_contains_ci(const char *haystack, const char *needle)
{
    if (!needle || !needle[0]) {
        return true;
    }
    if (!haystack) {
        return false;
    }
    size_t nlen = strlen(needle);
    for (const char *p = haystack; *p; p++) {
        size_t i = 0u;
        while (i < nlen && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == nlen) {
            return true;
        }
    }
    return false;
}

static uint32_t utf8_decode_one(const char *s, size_t len, size_t *out_bytes)
{
    const unsigned char *p = (const unsigned char *)s;
    if (len == 0u) {
        *out_bytes = 0u;
        return 0u;
    }
    if (p[0] < 0x80u) {
        *out_bytes = 1u;
        return p[0];
    }
    if ((p[0] & 0xE0u) == 0xC0u) {
        if (len < 2u || (p[1] & 0xC0u) != 0x80u) {
            *out_bytes = 0u;
            return 0u;
        }
        uint32_t cp = ((uint32_t)(p[0] & 0x1Fu) << 6) | (uint32_t)(p[1] & 0x3Fu);
        if (cp < 0x80u) {
            *out_bytes = 0u;
            return 0u;
        }
        *out_bytes = 2u;
        return cp;
    }
    if ((p[0] & 0xF0u) == 0xE0u) {
        if (len < 3u || (p[1] & 0xC0u) != 0x80u || (p[2] & 0xC0u) != 0x80u) {
            *out_bytes = 0u;
            return 0u;
        }
        uint32_t cp = ((uint32_t)(p[0] & 0x0Fu) << 12) |
                      ((uint32_t)(p[1] & 0x3Fu) << 6) |
                      (uint32_t)(p[2] & 0x3Fu);
        if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) {
            *out_bytes = 0u;
            return 0u;
        }
        *out_bytes = 3u;
        return cp;
    }
    if ((p[0] & 0xF8u) == 0xF0u) {
        if (len < 4u || (p[1] & 0xC0u) != 0x80u || (p[2] & 0xC0u) != 0x80u ||
            (p[3] & 0xC0u) != 0x80u) {
            *out_bytes = 0u;
            return 0u;
        }
        uint32_t cp = ((uint32_t)(p[0] & 0x07u) << 18) |
                      ((uint32_t)(p[1] & 0x3Fu) << 12) |
                      ((uint32_t)(p[2] & 0x3Fu) << 6) |
                      (uint32_t)(p[3] & 0x3Fu);
        if (cp < 0x10000u || cp > 0x10FFFFu) {
            *out_bytes = 0u;
            return 0u;
        }
        *out_bytes = 4u;
        return cp;
    }
    *out_bytes = 0u;
    return 0u;
}

static size_t utf8_encode_one(uint32_t cp, char out[4])
{
    if (cp > 0x10FFFFu || (cp >= 0xD800u && cp <= 0xDFFFu)) {
        cp = 0xFFFDu;
    }
    if (cp < 0x80u) {
        out[0] = (char)cp;
        return 1u;
    }
    if (cp < 0x800u) {
        out[0] = (char)(0xC0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2u;
    }
    if (cp < 0x10000u) {
        out[0] = (char)(0xE0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3u;
    }
    out[0] = (char)(0xF0u | (cp >> 18));
    out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
    out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    out[3] = (char)(0x80u | (cp & 0x3Fu));
    return 4u;
}

static bool match_modifier(const char *tok, size_t len, uint8_t *out_mod)
{
    if (ascii_ieq_n(tok, len, "ctrl") || ascii_ieq_n(tok, len, "control")) {
        *out_mod = WSAP_MOD_CTRL;
        return true;
    }
    if (ascii_ieq_n(tok, len, "shift")) {
        *out_mod = WSAP_MOD_SHIFT;
        return true;
    }
    if (ascii_ieq_n(tok, len, "alt") || ascii_ieq_n(tok, len, "option") ||
        ascii_ieq_n(tok, len, "opt")) {
        *out_mod = WSAP_MOD_ALT;
        return true;
    }
    if (ascii_ieq_n(tok, len, "cmd") || ascii_ieq_n(tok, len, "meta") ||
        ascii_ieq_n(tok, len, "super") || ascii_ieq_n(tok, len, "win")) {
        *out_mod = WSAP_MOD_SUPER;
        return true;
    }
    if (ascii_ieq_n(tok, len, "fn")) {
        *out_mod = WSAP_MOD_FN;
        return true;
    }
    if (ascii_ieq_n(tok, len, "secondary")) {
        *out_mod = WSAP_SECONDARY_MOD;
        return true;
    }
    return false;
}

typedef struct key_name_map {
    const char *name;
    wsap_key_kind kind;
} key_name_map;

static const key_name_map KEY_NAMES[] = {
    { "enter", WSAP_KEY_ENTER },
    { "return", WSAP_KEY_ENTER },
    { "escape", WSAP_KEY_ESCAPE },
    { "esc", WSAP_KEY_ESCAPE },
    { "tab", WSAP_KEY_TAB },
    { "backspace", WSAP_KEY_BACKSPACE },
    { "bs", WSAP_KEY_BACKSPACE },
    { "delete", WSAP_KEY_DELETE },
    { "del", WSAP_KEY_DELETE },
    { "insert", WSAP_KEY_INSERT },
    { "ins", WSAP_KEY_INSERT },
    { "up", WSAP_KEY_UP },
    { "down", WSAP_KEY_DOWN },
    { "left", WSAP_KEY_LEFT },
    { "right", WSAP_KEY_RIGHT },
    { "home", WSAP_KEY_HOME },
    { "end", WSAP_KEY_END },
    { "pageup", WSAP_KEY_PAGE_UP },
    { "page_up", WSAP_KEY_PAGE_UP },
    { "pgup", WSAP_KEY_PAGE_UP },
    { "pagedown", WSAP_KEY_PAGE_DOWN },
    { "page_down", WSAP_KEY_PAGE_DOWN },
    { "pgdn", WSAP_KEY_PAGE_DOWN },
    { "space", WSAP_KEY_SPACE },
    { "open", WSAP_KEY_OPEN },
    { "new", WSAP_KEY_NEW },
    { "save", WSAP_KEY_SAVE },
    { "find", WSAP_KEY_FIND },
    { "cut", WSAP_KEY_CUT },
    { "copy", WSAP_KEY_COPY },
    { "paste", WSAP_KEY_PASTE },
    { "undo", WSAP_KEY_UNDO },
    { "redo", WSAP_KEY_REDO },
    { "back", WSAP_KEY_BACK },
    { "forward", WSAP_KEY_FORWARD },
    { "menu", WSAP_KEY_MENU },
};

static const char *canonical_key_name(wsap_key_kind kind)
{
    /* The first spelling of each key is the canonical form. */
    for (size_t i = 0u; i < sizeof(KEY_NAMES) / sizeof(KEY_NAMES[0]); ++i)
        if (KEY_NAMES[i].kind == kind) return KEY_NAMES[i].name;
    return NULL;
}

static bool parse_keystroke_n(const char *text, size_t len, wsap_keystroke *out)
{
    if (!text || len == 0u || !out) {
        return false;
    }
    uint8_t mods = 0u;
    size_t pos = 0u;

    /* Consume only known modifier prefixes with remaining text so keys such
     * as "-" and "ctrl--" parse as the hyphen character. */
    while (pos < len) {
        const char *dash = memchr(text + pos, '-', len - pos);
        if (!dash) {
            break;
        }
        size_t part_len = (size_t)(dash - (text + pos));
        if (part_len == 0u || pos + part_len + 1u >= len) {
            break;
        }
        uint8_t bit = 0u;
        if (!match_modifier(text + pos, part_len, &bit)) {
            break;
        }
        mods |= bit;
        pos += part_len + 1u;
    }

    const char *key = text + pos;
    size_t klen = len - pos;
    if (klen == 0u) {
        return false;
    }

    for (size_t i = 0u; i < sizeof(KEY_NAMES) / sizeof(KEY_NAMES[0]); i++) {
        if (ascii_ieq_n(key, klen, KEY_NAMES[i].name)) {
            out->key_kind = (uint16_t)KEY_NAMES[i].kind;
            out->codepoint = (KEY_NAMES[i].kind == WSAP_KEY_SPACE) ? ' ' : 0u;
            out->mods = mods;
            return true;
        }
    }

    if ((key[0] == 'f' || key[0] == 'F') && klen >= 2u && klen <= 3u) {
        unsigned num = 0u;
        bool digits = true;
        for (size_t i = 1u; i < klen; i++) {
            if (!isdigit((unsigned char)key[i])) {
                digits = false;
                break;
            }
            num = num * 10u + (unsigned)(key[i] - '0');
        }
        if (digits && num >= 1u && num <= 24u) {
            out->key_kind = (uint16_t)(WSAP_KEY_F1 + (num - 1u));
            out->codepoint = 0u;
            out->mods = mods;
            return true;
        }
    }

    size_t consumed = 0u;
    uint32_t cp = utf8_decode_one(key, klen, &consumed);
    if (consumed == klen && cp > 0u) {
        if (cp >= 'A' && cp <= 'Z') {
            mods |= WSAP_MOD_SHIFT;
            cp = (uint32_t)(cp - 'A' + 'a');
        }
        out->key_kind = WSAP_KEY_CHAR;
        out->codepoint = cp;
        out->mods = mods;
        return true;
    }

    return false;
}

bool wsap_keystroke_parse(const char *text, wsap_keystroke *out)
{
    if (!text) {
        return false;
    }
    return parse_keystroke_n(text, strlen(text), out);
}

bool wsap_chord_parse(const char *text,
                      wsap_keystroke out[WSAP_KEYMAP_MAX_CHORD],
                      size_t *out_count)
{
    if (!text || !out || !out_count) {
        return false;
    }
    size_t count = 0u;
    const char *p = text;
    while (*p) {
        while (*p && isspace((unsigned char)*p)) {
            p++;
        }
        if (!*p) {
            break;
        }
        const char *start = p;
        while (*p && !isspace((unsigned char)*p)) {
            p++;
        }
        if (count >= WSAP_KEYMAP_MAX_CHORD) {
            return false;
        }
        if (!parse_keystroke_n(start, (size_t)(p - start), &out[count])) {
            return false;
        }
        count++;
    }
    if (count == 0u) {
        return false;
    }
    *out_count = count;
    return true;
}

bool wsap_keystroke_equal(const wsap_keystroke *a, const wsap_keystroke *b)
{
    if (!a || !b) {
        return false;
    }
    return a->key_kind == b->key_kind &&
           a->codepoint == b->codepoint &&
           a->mods == b->mods;
}

size_t wsap_keystroke_format(const wsap_keystroke *ks, char *buf, size_t buf_size)
{
    if (!ks) {
        if (buf && buf_size > 0u) {
            buf[0] = '\0';
        }
        return 0u;
    }
    char tmp[64];
    size_t pos = 0u;
    static const struct {
        uint8_t bit;
        const char *label;
    } MOD_LABELS[] = {
        { WSAP_MOD_CTRL, "ctrl-" },
        { WSAP_MOD_SHIFT, "shift-" },
        { WSAP_MOD_ALT, "alt-" },
        { WSAP_MOD_SUPER, "super-" },
        { WSAP_MOD_FN, "fn-" },
    };
    for (size_t i = 0u; i < sizeof(MOD_LABELS) / sizeof(MOD_LABELS[0]); i++) {
        if ((ks->mods & MOD_LABELS[i].bit) != 0u) {
            size_t mlen = strlen(MOD_LABELS[i].label);
            if (pos + mlen < sizeof(tmp)) {
                memcpy(tmp + pos, MOD_LABELS[i].label, mlen);
                pos += mlen;
            }
        }
    }

    if (ks->key_kind >= WSAP_KEY_F1 && ks->key_kind <= WSAP_KEY_F24) {
        int n = snprintf(tmp + pos, sizeof(tmp) - pos, "f%u",
                         (unsigned)(ks->key_kind - WSAP_KEY_F1 + 1u));
        if (n > 0) {
            pos += (size_t)n;
        }
    } else if (ks->key_kind == WSAP_KEY_CHAR) {
        char u8[4];
        size_t ulen = utf8_encode_one(ks->codepoint, u8);
        if (pos + ulen < sizeof(tmp)) {
            memcpy(tmp + pos, u8, ulen);
            pos += ulen;
        }
    } else {
        const char *name = canonical_key_name((wsap_key_kind)ks->key_kind);
        if (name) {
            size_t nlen = strlen(name);
            if (pos + nlen < sizeof(tmp)) {
                memcpy(tmp + pos, name, nlen);
                pos += nlen;
            }
        }
    }
    if (pos >= sizeof(tmp)) {
        pos = sizeof(tmp) - 1u;
    }
    tmp[pos] = '\0';

    if (buf && buf_size > 0u) {
        size_t copy = pos < buf_size - 1u ? pos : buf_size - 1u;
        memcpy(buf, tmp, copy);
        buf[copy] = '\0';
    }
    return pos;
}

size_t wsap_binding_format_keys(const wsap_keystroke *strokes,
                                size_t count,
                                char *buf,
                                size_t buf_size)
{
    if (!strokes || count == 0u) {
        if (buf && buf_size > 0u) {
            buf[0] = '\0';
        }
        return 0u;
    }
    size_t total = 0u;
    for (size_t i = 0u; i < count; i++) {
        if (i > 0u) {
            if (buf && total + 1u < buf_size) {
                buf[total] = ' ';
            }
            total++;
        }
        char part[64];
        size_t plen = wsap_keystroke_format(&strokes[i], part, sizeof(part));
        if (buf && buf_size > 0u && total < buf_size - 1u) {
            size_t avail = buf_size - 1u - total;
            size_t copy = plen < avail ? plen : avail;
            memcpy(buf + total, part, copy);
        }
        total += plen;
    }
    if (buf && buf_size > 0u) {
        buf[total < buf_size - 1u ? total : buf_size - 1u] = '\0';
    }
    return total;
}

/* ---------- Context expression parser & evaluator ---------- */

typedef enum ctx_tok_kind {
    TOK_EOF = 0,
    TOK_OR,
    TOK_AND,
    TOK_NOT,
    TOK_GT,
    TOK_LT,
    TOK_EQ,
    TOK_NEQ,
    TOK_IN,
    TOK_LPAREN,
    TOK_RPAREN,
    TOK_LBRACKET,
    TOK_RBRACKET,
    TOK_COMMA,
    TOK_STRING,
    TOK_IDENT,
} ctx_tok_kind;

#define WSAP_CTX_MAX_DEPTH 64

typedef struct ctx_parser {
    const char *src;
    size_t pos;
    ctx_tok_kind tok;
    char *text;
    char *err_buf;
    size_t err_size;
    int depth;
    bool failed;
} ctx_parser;

static void ctx_node_free(wsap_ctx_node *n)
{
    if (!n) {
        return;
    }
    free(n->key);
    free(n->value);
    for (size_t i = 0u; i < n->item_count; i++) {
        free(n->items[i]);
    }
    free(n->items);
    ctx_node_free(n->left);
    ctx_node_free(n->right);
    free(n);
}

static wsap_ctx_node *ctx_node_new(wsap_ctx_node_kind kind)
{
    wsap_ctx_node *n = calloc(1u, sizeof(*n));
    if (n) {
        n->kind = kind;
    }
    return n;
}

static void ctx_fail(ctx_parser *p, const char *msg)
{
    if (!p->failed) {
        p->failed = true;
        set_err(p->err_buf, p->err_size, msg);
    }
}

static bool is_ident_stop(char c)
{
    return c == '\0' || isspace((unsigned char)c) ||
           c == '|' || c == '&' || c == '!' || c == '>' || c == '<' ||
           c == '=' || c == '(' || c == ')' || c == '[' || c == ']' ||
           c == ',' || c == '"' || c == '\'';
}

static bool is_numeric_literal(const char *s)
{
    if (!s || !s[0]) {
        return false;
    }
    char *end = NULL;
    (void)strtod(s, &end);
    return end != s && *end == '\0';
}

static void ctx_next(ctx_parser *p)
{
    free(p->text);
    p->text = NULL;
    while (p->src[p->pos] && isspace((unsigned char)p->src[p->pos])) {
        p->pos++;
    }
    char c = p->src[p->pos];
    if (c == '\0') {
        p->tok = TOK_EOF;
        return;
    }
    if (c == '|' && p->src[p->pos + 1u] == '|') {
        p->pos += 2u;
        p->tok = TOK_OR;
        return;
    }
    if (c == '&' && p->src[p->pos + 1u] == '&') {
        p->pos += 2u;
        p->tok = TOK_AND;
        return;
    }
    if (c == '=' && p->src[p->pos + 1u] == '=') {
        p->pos += 2u;
        p->tok = TOK_EQ;
        return;
    }
    if (c == '!' && p->src[p->pos + 1u] == '=') {
        p->pos += 2u;
        p->tok = TOK_NEQ;
        return;
    }
    switch (c) {
    case '!': p->pos++; p->tok = TOK_NOT; return;
    case '>': p->pos++; p->tok = TOK_GT; return;
    case '<': p->pos++; p->tok = TOK_LT; return;
    case '(': p->pos++; p->tok = TOK_LPAREN; return;
    case ')': p->pos++; p->tok = TOK_RPAREN; return;
    case '[': p->pos++; p->tok = TOK_LBRACKET; return;
    case ']': p->pos++; p->tok = TOK_RBRACKET; return;
    case ',': p->pos++; p->tok = TOK_COMMA; return;
    default: break;
    }
    if (c == '"' || c == '\'') {
        char quote = c;
        p->pos++;
        size_t cap = 32u;
        size_t len = 0u;
        char *buf = malloc(cap);
        if (!buf) {
            ctx_fail(p, "out of memory");
            p->tok = TOK_EOF;
            return;
        }
        while (p->src[p->pos] && p->src[p->pos] != quote) {
            char ch = p->src[p->pos++];
            if (ch == '\\' && p->src[p->pos]) {
                ch = p->src[p->pos++];
            }
            if (len + 2u > cap) {
                if (cap > SIZE_MAX / 2u) {
                    free(buf);
                    ctx_fail(p, "out of memory");
                    p->tok = TOK_EOF;
                    return;
                }
                cap *= 2u;
                char *nb = realloc(buf, cap);
                if (!nb) {
                    free(buf);
                    ctx_fail(p, "out of memory");
                    p->tok = TOK_EOF;
                    return;
                }
                buf = nb;
            }
            buf[len++] = ch;
        }
        if (p->src[p->pos] != quote) {
            free(buf);
            ctx_fail(p, "unterminated string literal in context");
            p->tok = TOK_EOF;
            return;
        }
        p->pos++;
        buf[len] = '\0';
        p->text = buf;
        p->tok = TOK_STRING;
        return;
    }
    size_t start = p->pos;
    while (!is_ident_stop(p->src[p->pos])) {
        p->pos++;
    }
    if (p->pos == start) {
        ctx_fail(p, "unexpected character in context expression");
        p->tok = TOK_EOF;
        return;
    }
    p->text = dup_str_n(p->src + start, p->pos - start);
    if (!p->text) {
        ctx_fail(p, "out of memory");
        p->tok = TOK_EOF;
        return;
    }
    if (strcmp(p->text, "in") == 0) {
        p->tok = TOK_IN;
    } else {
        p->tok = TOK_IDENT;
    }
}

static wsap_ctx_node *parse_or(ctx_parser *p);

static bool peek_value_for_gt(const ctx_parser *p)
{
    size_t pos = p->pos;
    while (p->src[pos] && isspace((unsigned char)p->src[pos])) {
        pos++;
    }
    char c = p->src[pos];
    if (c == '"' || c == '\'') {
        return true;
    }
    if (isdigit((unsigned char)c) ||
        (c == '-' && isdigit((unsigned char)p->src[pos + 1u]))) {
        size_t start = pos;
        while (!is_ident_stop(p->src[pos])) {
            pos++;
        }
        char *tmp = dup_str_n(p->src + start, pos - start);
        bool ok = is_numeric_literal(tmp);
        free(tmp);
        return ok;
    }
    return false;
}

static bool parse_in_items(ctx_parser *p, wsap_ctx_node *node)
{
    if (p->tok == TOK_LBRACKET || p->tok == TOK_LPAREN) {
        ctx_tok_kind close_tok = (p->tok == TOK_LBRACKET) ? TOK_RBRACKET : TOK_RPAREN;
        ctx_next(p);
        while (p->tok != close_tok && p->tok != TOK_EOF && !p->failed) {
            if (p->tok != TOK_IDENT && p->tok != TOK_STRING) {
                ctx_fail(p, "expected value inside 'in' list");
                return false;
            }
            if (node->item_count >= SIZE_MAX / sizeof(char *) - 1u) {
                ctx_fail(p, "out of memory");
                return false;
            }
            char **ni = realloc(node->items, (node->item_count + 1u) * sizeof(char *));
            if (!ni) {
                ctx_fail(p, "out of memory");
                return false;
            }
            node->items = ni;
            node->items[node->item_count++] = p->text;
            p->text = NULL;
            ctx_next(p);
            if (p->tok == TOK_COMMA) {
                ctx_next(p);
            } else if (p->tok != close_tok) {
                ctx_fail(p, "expected ',' or closing delimiter in 'in' list");
                return false;
            }
        }
        if (p->tok != close_tok) {
            ctx_fail(p, "unclosed 'in' list");
            return false;
        }
        ctx_next(p);
        return true;
    }
    if (p->tok == TOK_IDENT || p->tok == TOK_STRING) {
        node->value = p->text;
        p->text = NULL;
        ctx_next(p);
        return true;
    }
    ctx_fail(p, "expected value or list after 'in'");
    return false;
}

static wsap_ctx_node *parse_primary(ctx_parser *p)
{
    if (p->failed) {
        return NULL;
    }
    if (p->tok == TOK_LPAREN) {
        if (p->depth >= WSAP_CTX_MAX_DEPTH) {
            ctx_fail(p, "context expression nesting limit exceeded");
            return NULL;
        }
        p->depth++;
        ctx_next(p);
        wsap_ctx_node *inner = parse_or(p);
        p->depth--;
        if (!inner) {
            return NULL;
        }
        if (p->tok != TOK_RPAREN) {
            ctx_node_free(inner);
            ctx_fail(p, "expected ')' in context expression");
            return NULL;
        }
        ctx_next(p);
        return inner;
    }
    if (p->tok != TOK_IDENT && p->tok != TOK_STRING) {
        ctx_fail(p, "expected identifier or '(' in context expression");
        return NULL;
    }
    char *lhs = p->text;
    p->text = NULL;
    ctx_next(p);

    if (p->tok == TOK_EQ || p->tok == TOK_NEQ || p->tok == TOK_LT ||
        (p->tok == TOK_GT && peek_value_for_gt(p))) {
        wsap_ctx_node_kind kind = WSAP_CTX_EQ;
        if (p->tok == TOK_NEQ) {
            kind = WSAP_CTX_NEQ;
        } else if (p->tok == TOK_LT) {
            kind = WSAP_CTX_LT;
        } else if (p->tok == TOK_GT) {
            kind = WSAP_CTX_GT;
        }
        ctx_next(p);
        if (p->tok != TOK_IDENT && p->tok != TOK_STRING) {
            free(lhs);
            ctx_fail(p, "expected value after comparison operator");
            return NULL;
        }
        wsap_ctx_node *n = ctx_node_new(kind);
        if (!n) {
            free(lhs);
            ctx_fail(p, "out of memory");
            return NULL;
        }
        n->key = lhs;
        n->value = p->text;
        p->text = NULL;
        ctx_next(p);
        return n;
    }

    if (p->tok == TOK_IN) {
        ctx_next(p);
        wsap_ctx_node *n = ctx_node_new(WSAP_CTX_IN);
        if (!n) {
            free(lhs);
            ctx_fail(p, "out of memory");
            return NULL;
        }
        n->key = lhs;
        if (!parse_in_items(p, n)) {
            ctx_node_free(n);
            return NULL;
        }
        return n;
    }

    wsap_ctx_node *n = ctx_node_new(WSAP_CTX_IDENT);
    if (!n) {
        free(lhs);
        ctx_fail(p, "out of memory");
        return NULL;
    }
    n->key = lhs;
    return n;
}

static wsap_ctx_node *parse_not(ctx_parser *p)
{
    if (p->tok == TOK_NOT) {
        if (p->depth >= WSAP_CTX_MAX_DEPTH) {
            ctx_fail(p, "context expression nesting limit exceeded");
            return NULL;
        }
        p->depth++;
        ctx_next(p);
        wsap_ctx_node *inner = parse_not(p);
        p->depth--;
        if (!inner) {
            return NULL;
        }
        wsap_ctx_node *n = ctx_node_new(WSAP_CTX_NOT);
        if (!n) {
            ctx_node_free(inner);
            ctx_fail(p, "out of memory");
            return NULL;
        }
        n->left = inner;
        return n;
    }
    return parse_primary(p);
}

static wsap_ctx_node *parse_and(ctx_parser *p)
{
    wsap_ctx_node *left = parse_not(p);
    while (left && p->tok == TOK_AND) {
        ctx_next(p);
        wsap_ctx_node *right = parse_not(p);
        if (!right) {
            ctx_node_free(left);
            return NULL;
        }
        wsap_ctx_node *n = ctx_node_new(WSAP_CTX_AND);
        if (!n) {
            ctx_node_free(left);
            ctx_node_free(right);
            ctx_fail(p, "out of memory");
            return NULL;
        }
        n->left = left;
        n->right = right;
        left = n;
    }
    return left;
}

/* Zed binds descendant combinator '>' looser than '&&' and tighter than '||'. */
static wsap_ctx_node *parse_desc(ctx_parser *p)
{
    wsap_ctx_node *left = parse_and(p);
    while (left && p->tok == TOK_GT) {
        ctx_next(p);
        wsap_ctx_node *right = parse_and(p);
        if (!right) {
            ctx_node_free(left);
            return NULL;
        }
        wsap_ctx_node *n = ctx_node_new(WSAP_CTX_DESCENDANT);
        if (!n) {
            ctx_node_free(left);
            ctx_node_free(right);
            ctx_fail(p, "out of memory");
            return NULL;
        }
        n->left = left;
        n->right = right;
        left = n;
    }
    return left;
}

static wsap_ctx_node *parse_or(ctx_parser *p)
{
    wsap_ctx_node *left = parse_desc(p);
    while (left && p->tok == TOK_OR) {
        ctx_next(p);
        wsap_ctx_node *right = parse_desc(p);
        if (!right) {
            ctx_node_free(left);
            return NULL;
        }
        wsap_ctx_node *n = ctx_node_new(WSAP_CTX_OR);
        if (!n) {
            ctx_node_free(left);
            ctx_node_free(right);
            ctx_fail(p, "out of memory");
            return NULL;
        }
        n->left = left;
        n->right = right;
        left = n;
    }
    return left;
}

wsap_context_expr *wsap_context_expr_parse(const char *expr,
                                           char *err_buf,
                                           size_t err_buf_size)
{
    if (!expr) {
        return NULL;
    }
    ctx_parser p = {
        .src = expr,
        .pos = 0u,
        .tok = TOK_EOF,
        .text = NULL,
        .err_buf = err_buf,
        .err_size = err_buf_size,
        .failed = false,
    };
    ctx_next(&p);
    bool empty = p.tok == TOK_EOF;
    wsap_ctx_node *root = empty ? NULL : parse_or(&p);
    if (!p.failed && p.tok != TOK_EOF) {
        ctx_node_free(root);
        root = NULL;
        ctx_fail(&p, "unexpected trailing token in context expression");
    }
    free(p.text);
    if (p.failed || (!root && !empty)) {
        ctx_node_free(root);
        return NULL;
    }
    size_t length = strlen(expr) + 1;
    wsap_context_expr *out = length <= SIZE_MAX - sizeof(*out)
        ? malloc(sizeof(*out) + length) : NULL;
    if (!out) {
        ctx_node_free(root);
        set_err(err_buf, err_buf_size, "out of memory");
        return NULL;
    }
    out->root = root;
    out->refs = 1;
    memcpy(out->source, expr, length);
    return out;
}

void wsap_context_expr_free(wsap_context_expr *expr)
{
    if (!expr || --expr->refs) {
        return;
    }
    ctx_node_free(expr->root);
    free(expr);
}

static bool env_has_flag(const wsap_context_env *env, const char *name)
{
    if (!env || !name) {
        return false;
    }
    for (size_t i = 0u; i < env->flag_count; i++) {
        if (env->flags[i] && strcmp(env->flags[i], name) == 0) {
            return true;
        }
    }
    if (env->has_flag) {
        return env->has_flag(name, env->user);
    }
    return false;
}

static const char *env_get_value(const wsap_context_env *env, const char *key)
{
    if (!env || !key) {
        return NULL;
    }
    for (size_t i = 0u; i < env->kv_count; i++) {
        if (env->kv[i].key && strcmp(env->kv[i].key, key) == 0) {
            return env->kv[i].value;
        }
    }
    if (env->get_value) {
        return env->get_value(key, env->user);
    }
    return NULL;
}

static int compare_values(const char *lhs, const char *rhs)
{
    if (!lhs) {
        lhs = "";
    }
    if (!rhs) {
        rhs = "";
    }
    char *end_a = NULL;
    char *end_b = NULL;
    double da = strtod(lhs, &end_a);
    double db = strtod(rhs, &end_b);
    if (end_a != lhs && *end_a == '\0' && end_b != rhs && *end_b == '\0' &&
        !isnan(da) && !isnan(db)) {
        if (da < db) {
            return -1;
        }
        if (da > db) {
            return 1;
        }
        return 0;
    }
    return strcmp(lhs, rhs);
}

static bool eval_node(const wsap_ctx_node *n, const wsap_context_env *env)
{
    if (!n) {
        return true;
    }
    switch (n->kind) {
    case WSAP_CTX_IDENT:
        return env_has_flag(env, n->key);
    case WSAP_CTX_NOT:
        return !eval_node(n->left, env);
    case WSAP_CTX_AND:
        return eval_node(n->left, env) && eval_node(n->right, env);
    case WSAP_CTX_OR:
        return eval_node(n->left, env) || eval_node(n->right, env);
    case WSAP_CTX_DESCENDANT:
        if (!eval_node(n->right, env)) {
            return false;
        }
        if (n->left && n->left->kind == WSAP_CTX_NOT) {
            /* Negated ancestor predicates match when no enclosing scope matches. */
            for (const wsap_context_env *anc = env ? env->parent : NULL;
                 anc;
                 anc = anc->parent) {
                if (eval_node(n->left->left, anc)) {
                    return false;
                }
            }
            return true;
        }
        for (const wsap_context_env *anc = env ? env->parent : NULL;
             anc;
             anc = anc->parent) {
            if (eval_node(n->left, anc)) {
                return true;
            }
        }
        return false;
    case WSAP_CTX_EQ: {
        const char *v = env_get_value(env, n->key);
        return v && n->value && strcmp(v, n->value) == 0;
    }
    case WSAP_CTX_NEQ: {
        const char *v = env_get_value(env, n->key);
        return !v || !n->value || strcmp(v, n->value) != 0;
    }
    case WSAP_CTX_LT: {
        const char *v = env_get_value(env, n->key);
        return v && n->value && compare_values(v, n->value) < 0;
    }
    case WSAP_CTX_GT: {
        const char *v = env_get_value(env, n->key);
        return v && n->value && compare_values(v, n->value) > 0;
    }
    case WSAP_CTX_IN: {
        const char *v = env_get_value(env, n->key);
        if (n->item_count > 0u) {
            if (!v) {
                return false;
            }
            for (size_t i = 0u; i < n->item_count; i++) {
                if (n->items[i] && strcmp(v, n->items[i]) == 0) {
                    return true;
                }
            }
            return false;
        }
        if (v && n->value) {
            return strstr(n->value, v) != NULL;
        }
        return false;
    }
    }
    return false;
}

bool wsap_context_expr_eval(const wsap_context_expr *expr,
                            const wsap_context_env *env)
{
    if (!expr || !expr->root) {
        return true;
    }
    return eval_node(expr->root, env);
}

/* ---------- Keymap storage, loading, matching & editing ---------- */

wsap_keymap *wsap_keymap_create(void)
{
    return calloc(1u, sizeof(wsap_keymap));
}

static void free_km_entry(wsap_km_entry *e)
{
    free(e->binding.arg_json);
    wsap_context_expr_free(e->ctx_expr);
    memset(e, 0, sizeof(*e));
}

void wsap_keymap_destroy(wsap_keymap *km)
{
    if (!km) {
        return;
    }
    for (size_t i = 0u; i < km->count; i++) {
        free_km_entry(&km->entries[i]);
    }
    free(km->entries);
    for (size_t i = 0u; i < km->unknown_count; i++) {
        free(km->unknown_names[i]);
    }
    free(km->unknown_names);
    free(km);
}

static void record_unknown_action(wsap_keymap *km, const char *name)
{
    if (!name || !name[0]) {
        return;
    }
    for (size_t i = 0u; i < km->unknown_count; i++) {
        if (strcmp(km->unknown_names[i], name) == 0) {
            return;
        }
    }
    if (km->unknown_count == km->unknown_cap) {
        size_t ncap = km->unknown_cap ? km->unknown_cap * 2u : 16u;
        char **nn = realloc(km->unknown_names, ncap * sizeof(char *));
        if (!nn) {
            return;
        }
        km->unknown_names = nn;
        km->unknown_cap = ncap;
    }
    char *copy = dup_str(name);
    if (!copy) {
        return;
    }
    km->unknown_names[km->unknown_count++] = copy;
}

static size_t stroke_bucket(const wsap_keystroke *key)
{
    return (key->codepoint + key->key_kind * 37u + key->mods * 23u) % STROKE_BUCKETS;
}

static void index_binding(wsap_keymap *km, size_t i)
{
    wsap_km_entry *e = &km->entries[i];
    struct stroke_bucket *bucket = &km->strokes[stroke_bucket(e->binding.strokes)];
    e->next = 0;
    if (bucket->last) km->entries[bucket->last - 1].next = i + 1;
    else bucket->first = i + 1;
    bucket->last = i + 1;
}

static void reindex_bindings(wsap_keymap *km)
{
    memset(km->strokes, 0, sizeof(km->strokes));
    for (size_t i = 0; i < km->count; ++i) index_binding(km, i);
}

/* Each binding shares the parsed context of its JSON block and borrows
 * the registered action name. Success transfers ownership of arg_json. */
static bool append_entry(wsap_keymap *km, const wsap_keystroke *strokes,
                         size_t stroke_count, wsap_action_id action_id,
                         char *arg_json, wsap_context_expr *expr, bool is_user,
                         size_t *out_index)
{
    if (km->count == km->cap) {
        if (km->cap > SIZE_MAX / sizeof(*km->entries) / 2) return false;
        size_t ncap = km->cap ? km->cap * 2u : 128u;
        wsap_km_entry *ne = realloc(km->entries, ncap * sizeof(*ne));
        if (!ne) return false;
        km->entries = ne;
        km->cap = ncap;
    }
    const wsap_action_info *info = wsap_action_get(action_id);
    wsap_km_entry *e = &km->entries[km->count];
    *e = (wsap_km_entry){
        .binding = {
            .stroke_count = stroke_count,
            .action_id = action_id,
            .action_name = info ? info->name : NULL,
            .arg_json = arg_json,
            .context = expr ? expr->source : NULL,
            .is_unbind = action_id == WSAP_ACT_NONE,
            .is_user = is_user,
        },
        .ctx_expr = expr,
    };
    if (expr) ++expr->refs;
    memcpy(e->binding.strokes, strokes, stroke_count * sizeof(wsap_keystroke));
    if (out_index) *out_index = km->count;
    index_binding(km, km->count);
    km->count++;
    return true;
}

bool wsap_keymap_load_memory(wsap_keymap *km,
                             const char *data,
                             size_t len,
                             bool is_user,
                             char *err_buf,
                             size_t err_buf_size)
{
    if (!km || !data) {
        set_err(err_buf, err_buf_size, "invalid keymap input");
        return false;
    }
    yyjson_read_flag flags = YYJSON_READ_ALLOW_COMMENTS |
                             YYJSON_READ_ALLOW_TRAILING_COMMAS |
                             YYJSON_READ_ALLOW_BOM;
    yyjson_read_err rerr;
    memset(&rerr, 0, sizeof(rerr));
    yyjson_doc *doc = yyjson_read_opts((char *)(uintptr_t)data, len, flags, NULL, &rerr);
    if (!doc) {
        km->parse_errors++;
        if (err_buf && err_buf_size > 0u) {
            snprintf(err_buf, err_buf_size, "JSON error at offset %zu: %s",
                     rerr.pos, rerr.msg ? rerr.msg : "parse error");
        }
        return false;
    }
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (!yyjson_is_arr(root)) {
        yyjson_doc_free(doc);
        km->parse_errors++;
        set_err(err_buf, err_buf_size, "keymap root must be a JSON array");
        return false;
    }

    size_t idx = 0u;
    size_t max = 0u;
    yyjson_val *block = NULL;
    wsap_context_expr *expr = NULL;
    yyjson_arr_foreach(root, idx, max, block) {
        if (!yyjson_is_obj(block)) {
            km->parse_errors++;
            continue;
        }
        yyjson_val *ctx_val = yyjson_obj_get(block, "context");
        const char *ctx_str = wsap_config_string(ctx_val);
        if (ctx_val && !ctx_str) {
            km->parse_errors++;
            continue;
        }
        yyjson_val *bindings = yyjson_obj_get(block, "bindings");
        if (!yyjson_is_obj(bindings)) {
            km->parse_errors++;
            continue;
        }
        if (ctx_str && ctx_str[0]) {
            expr = wsap_context_expr_parse(ctx_str, err_buf, err_buf_size);
            if (!expr) {
                km->parse_errors++;
                continue;
            }
        }

        size_t bidx = 0u;
        size_t bmax = 0u;
        yyjson_val *kval = NULL;
        yyjson_val *vval = NULL;
        yyjson_obj_foreach(bindings, bidx, bmax, kval, vval) {
            const char *key_str = wsap_config_string(kval);
            wsap_keystroke strokes[WSAP_KEYMAP_MAX_CHORD];
            size_t scount = 0u;
            if (!wsap_chord_parse(key_str, strokes, &scount)) {
                km->parse_errors++;
                if (err_buf && err_buf_size > 0u) {
                    snprintf(err_buf, err_buf_size, "invalid key sequence: %s",
                             key_str ? key_str : "(null)");
                }
                continue;
            }

            bool is_unbind = yyjson_is_null(vval);
            size_t argc = yyjson_arr_size(vval);
            const char *action_name = wsap_config_string(argc ? yyjson_arr_get(vval, 0) : vval);
            if (!is_unbind && (!action_name || !*action_name || argc > 2)) {
                km->parse_errors++;
                continue;
            }

            wsap_action_id aid = WSAP_ACT_NONE;
            if (!is_unbind) {
                aid = wsap_action_find(action_name);
                if (aid == WSAP_ACT_NONE) {
                    if (wsap_action_is_excluded(action_name)) {
                        km->skipped_excluded++;
                    } else {
                        record_unknown_action(km, action_name);
                    }
                    continue;
                }
            }

            char *arg_json = NULL;
            if (argc == 2) {
                arg_json = yyjson_val_write_opts(yyjson_arr_get(vval, 1), 0, NULL, NULL, NULL);
                if (!arg_json) goto allocation_failed;
            }
            if (!append_entry(km, strokes, scount, aid, arg_json, expr, is_user, NULL)) {
                free(arg_json);
                goto allocation_failed;
            }
        }
        wsap_context_expr_free(expr);
        expr = NULL;
    }

    yyjson_doc_free(doc);
    return true;
allocation_failed:
    wsap_context_expr_free(expr);
    yyjson_doc_free(doc);
    set_err(err_buf, err_buf_size, "out of memory");
    return false;
}

bool wsap_keymap_load_file(wsap_keymap *km,
                           const char *path,
                           bool is_user,
                           char *err_buf,
                           size_t err_buf_size)
{
    if (!km || !path || !path[0]) {
        set_err(err_buf, err_buf_size, "invalid keymap file path");
        return false;
    }
    size_t len = 0u;
    char *buf = wsap_config_read(path, &len);
    if (!buf) {
        if (err_buf && err_buf_size > 0u) {
            snprintf(err_buf, err_buf_size, "failed to read keymap file: %s", path);
        }
        return false;
    }
    bool ok = wsap_keymap_load_memory(km, buf, len, is_user, err_buf, err_buf_size);
    free(buf);
    return ok;
}

static bool load_platform_defaults(wsap_keymap *km, char *err_buf, size_t err_buf_size)
{
    if (!km) {
        set_err(err_buf, err_buf_size, "invalid keymap");
        return false;
    }
#if defined(WSAP_EDITOR_DEV_ASSETS_DIR) || defined(WSAP_EDITOR_DATADIR)
    char path[1024];
#endif
#ifdef WSAP_EDITOR_DEV_ASSETS_DIR
    snprintf(path, sizeof(path), "%s/keymaps/%s",
             WSAP_EDITOR_DEV_ASSETS_DIR, WSAP_DEFAULT_KEYMAP_FILE);
    if (wsap_keymap_load_file(km, path, false, err_buf, err_buf_size)) {
        return true;
    }
#endif
#ifdef WSAP_EDITOR_DATADIR
    snprintf(path, sizeof(path), "%s/keymaps/%s",
             WSAP_EDITOR_DATADIR, WSAP_DEFAULT_KEYMAP_FILE);
    if (wsap_keymap_load_file(km, path, false, err_buf, err_buf_size)) {
        return true;
    }
#endif
    /* A standalone build may have neither a source tree nor installed assets. */
    set_err(err_buf, err_buf_size, "");
    return wsap_keymap_load_memory(km, WSAP_DEFAULT_KEYMAP, sizeof(WSAP_DEFAULT_KEYMAP) - 1u,
                                   false, err_buf, err_buf_size);
}

bool wsap_keymap_load_defaults(wsap_keymap *km, char *err_buf, size_t err_buf_size)
{
    return load_platform_defaults(km, err_buf, err_buf_size) &&
           wsap_keymap_load_memory(km, WSAP_EDITOR_SHORTCUTS, sizeof(WSAP_EDITOR_SHORTCUTS) - 1u,
                                   false, err_buf, err_buf_size);
}

static bool strokes_match_prefix(const wsap_keybinding *b,
                                 const wsap_keystroke *seq,
                                 size_t seq_len)
{
    if (b->stroke_count < seq_len) {
        return false;
    }
    for (size_t i = 0u; i < seq_len; i++) {
        if (!wsap_keystroke_equal(&b->strokes[i], &seq[i])) {
            return false;
        }
    }
    return true;
}

/* Returns whether e matches env only because of the enclosing scope's flag. */
static bool needs_enclosing_scope(const wsap_km_entry *e, const wsap_context_env *env)
{
    if (!env || !env->enclosing_flag) return false;
    const char *flags[32];
    size_t count = 0;
    for (size_t i = 0; i < env->flag_count; ++i) {
        if (!env->flags[i] || !strcmp(env->flags[i], env->enclosing_flag)) continue;
        if (count == sizeof(flags) / sizeof(flags[0])) return false;
        flags[count++] = env->flags[i];
    }
    wsap_context_env inner = *env;
    inner.flags = flags;
    inner.flag_count = count;
    return !wsap_context_expr_eval(e->ctx_expr, &inner);
}

wsap_key_match_result wsap_keymap_resolve(const wsap_keymap *km,
                                          const wsap_keystroke *pending_strokes,
                                          size_t pending_count,
                                          const wsap_keystroke *new_stroke,
                                          const wsap_context_env *env,
                                          wsap_key_match *out_match,
                                          wsap_key_hint *out_pending_hints,
                                          size_t max_hints,
                                          size_t *hint_count)
{
    if (hint_count) {
        *hint_count = 0u;
    }
    if (out_match) out_match->unbound = false;
    if (!km || !new_stroke || pending_count >= WSAP_KEYMAP_MAX_CHORD) {
        return WSAP_KEY_NONE;
    }
    if (pending_count > 0u && !pending_strokes) {
        return WSAP_KEY_NONE;
    }

    wsap_keystroke seq[WSAP_KEYMAP_MAX_CHORD];
    for (size_t i = 0u; i < pending_count; i++) {
        seq[i] = pending_strokes[i];
    }
    seq[pending_count] = *new_stroke;
    size_t seq_len = pending_count + 1u;

    const wsap_km_entry *exact = NULL;
    size_t exact_idx = 0u;
    size_t local[64];
    size_t *prefixes = local;
    size_t count = 0, cap = sizeof(local) / sizeof(local[0]);

    /* File order determines hint order and, within one scope, shortcut precedence. */
    size_t first = km->strokes[stroke_bucket(seq)].first;
    for (size_t link = first; link; link = km->entries[link - 1].next) {
        size_t i = link - 1;
        const wsap_km_entry *e = &km->entries[i];
        if (!strokes_match_prefix(&e->binding, seq, seq_len) ||
            !wsap_context_expr_eval(e->ctx_expr, env))
            continue;
        if (e->binding.stroke_count == seq_len) {
            if (exact && exact->ctx_expr && !e->binding.is_user &&
                needs_enclosing_scope(e, env) && !needs_enclosing_scope(exact, env))
                continue;
            exact = e;
            exact_idx = i;
            continue;
        }
        size_t p = 0;
        for (; p < count; ++p) {
            const wsap_keybinding *b = &km->entries[prefixes[p]].binding;
            if (b->stroke_count == e->binding.stroke_count &&
                strokes_match_prefix(b, e->binding.strokes, b->stroke_count))
                break;
        }
        if (p == count) {
            if (count == cap) {
                if (cap > SIZE_MAX / 2u / sizeof(*prefixes)) {
                    if (prefixes != local) free(prefixes);
                    return WSAP_KEY_NONE;
                }
                bool on_stack = prefixes == local;
                size_t *more = realloc(on_stack ? NULL : prefixes, 2 * cap * sizeof(*more));
                if (!more) {
                    if (prefixes != local) free(prefixes);
                    return WSAP_KEY_NONE;
                }
                if (on_stack) memcpy(more, local, sizeof(local));
                prefixes = more;
                cap *= 2;
            }
            ++count;
        }
        prefixes[p] = i;
    }

    bool pending = false;
    for (size_t p = 0; p < count; ++p) {
        if (!km->entries[prefixes[p]].binding.is_unbind &&
            (!exact || exact->binding.is_unbind || prefixes[p] > exact_idx)) {
            pending = true;
            break;
        }
    }

    if (pending && out_pending_hints) {
        size_t stored = 0;
        for (size_t p = 0; p < count && stored < max_hints; ++p) {
            const wsap_keybinding *b = &km->entries[prefixes[p]].binding;
            if (b->is_unbind) continue;
            wsap_keystroke next = b->strokes[seq_len];
            size_t h = 0;
            while (h < stored && !wsap_keystroke_equal(&out_pending_hints[h].next_stroke, &next))
                ++h;
            if (h < stored) continue;
            const wsap_action_info *info = wsap_action_get(b->action_id);
            out_pending_hints[stored++] = (wsap_key_hint){
                .next_stroke = next,
                .action_id = b->action_id,
                .action_name = b->action_name,
                .label = info ? info->label : b->action_name,
                .is_prefix = b->stroke_count > seq_len + 1u,
            };
        }
        if (hint_count) *hint_count = stored;
    }
    if (prefixes != local) free(prefixes);
    if (pending) return WSAP_KEY_PENDING;

    if (exact && exact->binding.is_unbind) {
        if (out_match) out_match->unbound = true;
        return WSAP_KEY_NONE;
    }
    if (exact) {
        if (out_match) {
            out_match->action_id = exact->binding.action_id;
            out_match->action_name = exact->binding.action_name;
            out_match->arg_json = exact->binding.arg_json;
            out_match->context = exact->binding.context;
            out_match->binding_index = exact_idx;
        }
        return WSAP_KEY_MATCH;
    }

    return WSAP_KEY_NONE;
}

size_t wsap_keymap_count(const wsap_keymap *km)
{
    return km ? km->count : 0u;
}

const wsap_keybinding *wsap_keymap_get(const wsap_keymap *km, size_t index)
{
    if (!km || index >= km->count) {
        return NULL;
    }
    return &km->entries[index].binding;
}

size_t wsap_keymap_parse_errors(const wsap_keymap *km)
{
    return km ? km->parse_errors : 0u;
}

size_t wsap_keymap_unknown_count(const wsap_keymap *km)
{
    return km ? km->unknown_count : 0u;
}

const char *wsap_keymap_unknown_name(const wsap_keymap *km, size_t index)
{
    if (!km || index >= km->unknown_count) {
        return NULL;
    }
    return km->unknown_names[index];
}

size_t wsap_keymap_skipped_excluded_count(const wsap_keymap *km)
{
    return km ? km->skipped_excluded : 0u;
}

static bool same_chord_and_context(const wsap_keybinding *a, const wsap_keybinding *b)
{
    if (a->stroke_count != b->stroke_count) {
        return false;
    }
    for (size_t i = 0u; i < a->stroke_count; i++) {
        if (!wsap_keystroke_equal(&a->strokes[i], &b->strokes[i])) {
            return false;
        }
    }
    const char *ca = a->context ? a->context : "";
    const char *cb = b->context ? b->context : "";
    return strcmp(ca, cb) == 0;
}

static size_t first_user_binding(const wsap_keymap *km)
{
    size_t i = 0;
    while (i < km->count && !km->entries[i].binding.is_user) i++;
    return i;
}

static bool default_overridden(const wsap_keymap *km, size_t first_user, size_t index)
{
    const wsap_keybinding *b = &km->entries[index].binding;
    if (b->is_user) return false;
    for (size_t j = first_user; j < km->count; j++) {
        const wsap_keybinding *user = &km->entries[j].binding;
        if (user->is_user && same_chord_and_context(b, user)) return true;
    }
    return false;
}

static bool is_conflicting_index(const wsap_keymap *km, size_t index)
{
    const wsap_keybinding *b = &km->entries[index].binding;
    if (b->is_unbind) return false;
    for (size_t j = 0u; j < km->count; j++) {
        const wsap_keybinding *other = &km->entries[j].binding;
        if (j != index && !other->is_unbind && b->is_user == other->is_user &&
            same_chord_and_context(b, other)) return true;
    }
    return false;
}

size_t wsap_keymap_find_conflicts(const wsap_keymap *km,
                                  size_t *out_indices,
                                  size_t max_out)
{
    return wsap_keymap_filter(km, NULL, true, out_indices, max_out);
}

size_t wsap_keymap_filter(const wsap_keymap *km,
                          const char *query,
                          bool conflicts_only,
                          size_t *out_indices,
                          size_t max_out)
{
    if (!km) {
        return 0u;
    }
    size_t first_user = first_user_binding(km);
    size_t total = 0u;
    for (size_t i = 0u; i < km->count; i++) {
        if (default_overridden(km, first_user, i) || (conflicts_only && !is_conflicting_index(km, i))) {
            continue;
        }
        const wsap_keybinding *b = &km->entries[i].binding;
        if (query && query[0]) {
            char keys[256];
            wsap_binding_format_keys(b->strokes, b->stroke_count, keys, sizeof(keys));
            bool match = ascii_contains_ci(keys, query) ||
                         ascii_contains_ci(b->action_name, query) ||
                         ascii_contains_ci(b->context, query);
            if (!match) {
                continue;
            }
        }
        if (out_indices && total < max_out) {
            out_indices[total] = i;
        }
        total++;
    }
    return total;
}

bool wsap_keymap_add_binding(wsap_keymap *km,
                             const char *context,
                             const char *keys,
                             const char *action_name,
                             const char *arg_json,
                             bool is_user,
                             size_t *out_index)
{
    if (!km || !keys) {
        return false;
    }
    bool is_unbind = !action_name || !action_name[0];
    wsap_action_id aid = is_unbind ? WSAP_ACT_NONE : wsap_action_find(action_name);
    if (!is_unbind && aid == WSAP_ACT_NONE) return false;
    wsap_keystroke strokes[WSAP_KEYMAP_MAX_CHORD];
    size_t scount = 0u;
    if (!wsap_chord_parse(keys, strokes, &scount)) {
        return false;
    }
    wsap_context_expr *expr = NULL;
    if (context && context[0]) {
        expr = wsap_context_expr_parse(context, NULL, 0u);
        if (!expr) {
            return false;
        }
    }
    char *args = !is_unbind && arg_json ? dup_str(arg_json) : NULL;
    bool ok = (is_unbind || !arg_json || args) &&
        append_entry(km, strokes, scount, aid, args, expr, is_user, out_index);
    wsap_context_expr_free(expr);
    if (!ok) free(args);
    return ok;
}

bool wsap_keymap_edit_binding(wsap_keymap *km,
                              size_t index,
                              const char *context,
                              const char *keys,
                              const char *action_name,
                              const char *arg_json)
{
    if (!km || index >= km->count) return false;
    /* Build the replacement before releasing any borrowed strings from the old
     * entry. Move it back to the same index to preserve shortcut precedence. */
    if (!wsap_keymap_add_binding(km, context, keys, action_name, arg_json,
                                 km->entries[index].binding.is_user, NULL)) return false;
    free_km_entry(&km->entries[index]);
    km->entries[index] = km->entries[--km->count];
    reindex_bindings(km);
    return true;
}

bool wsap_keymap_remove_binding(wsap_keymap *km, size_t index)
{
    if (!km || index >= km->count) {
        return false;
    }
    free_km_entry(&km->entries[index]);
    if (index + 1u < km->count) {
        memmove(&km->entries[index], &km->entries[index + 1u],
                (km->count - index - 1u) * sizeof(wsap_km_entry));
    }
    km->count--;
    reindex_bindings(km);
    return true;
}

bool wsap_keymap_update_user_binding(wsap_keymap *km, size_t index, const char *context,
                                    const char *keys, const char *action_name, size_t *out_index)
{
    const wsap_keybinding *current = wsap_keymap_get(km, index);
    if (!current) return false;
    const char *args = action_name && current->action_name && !strcmp(action_name, current->action_name)
        ? current->arg_json : NULL;
    size_t target = index;
    if (current->is_user) {
        if (!keys) {
            if (!wsap_keymap_remove_binding(km, index)) return false;
            target = SIZE_MAX;
        } else if (!wsap_keymap_edit_binding(km, index, context, keys, action_name, args)) {
            return false;
        }
    } else {
        /* Defaults load before user entries. A moved shortcut needs an explicit
         * unbind at its old location so it stays disabled after a reload. */
        char original[256];
        if (wsap_binding_format_keys(current->strokes, current->stroke_count,
                                     original, sizeof(original)) >= sizeof(original)) return false;
        const char *old_context = current->context;
        if (keys && !wsap_keymap_add_binding(km, context, keys, action_name, args, true, &target))
            return false;
        if (!keys || !same_chord_and_context(&km->entries[index].binding, &km->entries[target].binding)) {
            size_t unbind;
            if (!wsap_keymap_add_binding(km, old_context, original, NULL, NULL, true, &unbind)) {
                if (keys) wsap_keymap_remove_binding(km, target);
                return false;
            }
            if (keys) {
                /* The last matching entry wins. The new context can overlap
                 * the old one, so the replacement must follow the unbind. */
                wsap_km_entry replacement = km->entries[target];
                km->entries[target] = km->entries[unbind];
                km->entries[unbind] = replacement;
                reindex_bindings(km);
            }
            target = unbind;
        }
    }
    if (out_index) *out_index = target;
    return true;
}

static yyjson_mut_val *binding_value(yyjson_mut_doc *doc, const wsap_keybinding *binding)
{
    if (binding->is_unbind) return yyjson_mut_null(doc);
    if (!binding->arg_json || !binding->arg_json[0])
        return yyjson_mut_strcpy(doc, binding->action_name);
    yyjson_doc *args = yyjson_read(binding->arg_json, strlen(binding->arg_json), 0u);
    if (!args) return NULL;
    yyjson_mut_val *copy = yyjson_val_mut_copy(doc, yyjson_doc_get_root(args));
    yyjson_doc_free(args);
    yyjson_mut_val *array = yyjson_mut_arr(doc);
    if (!array || !copy || !yyjson_mut_arr_add_strcpy(doc, array, binding->action_name) ||
        !yyjson_mut_arr_append(array, copy)) return NULL;
    return array;
}

bool wsap_keymap_save_user(const wsap_keymap *km, const char *path)
{
    if (!km || !path || !path[0]) return false;
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) return false;
    yyjson_mut_val *root = yyjson_mut_arr(doc);
    yyjson_mut_doc_set_root(doc, root);
    bool ok = root != NULL;
    const char *previous = NULL;
    yyjson_mut_val *bindings = NULL;
    for (size_t i = 0; ok && i < km->count; i++) {
        const wsap_keybinding *b = &km->entries[i].binding;
        if (!b->is_user) continue;
        const char *ctx = b->context ? b->context : "";
        char keys[256];
        if (wsap_binding_format_keys(b->strokes, b->stroke_count, keys, sizeof(keys)) >= sizeof(keys)) {
            ok = false;
            break;
        }
        /* Later matches take precedence. Merging separate groups changes that
         * order, and duplicate keys in one object can disappear in JSON tools. */
        if (!previous || strcmp(previous, ctx) || yyjson_mut_obj_get(bindings, keys)) {
            yyjson_mut_val *group = yyjson_mut_obj(doc);
            bindings = yyjson_mut_obj(doc);
            if (!group || !bindings ||
                (ctx[0] && !yyjson_mut_obj_add_strcpy(doc, group, "context", ctx)) ||
                !yyjson_mut_obj_add_val(doc, group, "bindings", bindings) ||
                !yyjson_mut_arr_append(root, group)) {
                ok = false;
                break;
            }
            previous = ctx;
        }
        yyjson_mut_val *key = yyjson_mut_strcpy(doc, keys);
        yyjson_mut_val *value = binding_value(doc, b);
        ok = key && value && yyjson_mut_obj_add(bindings, key, value);
    }
    if (ok) ok = wsap_config_write_json(path, doc);
    yyjson_mut_doc_free(doc);
    return ok;
}
