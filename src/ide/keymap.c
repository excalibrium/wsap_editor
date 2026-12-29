#define _POSIX_C_SOURCE 200809L

#include "ide/keymap.h"
#include "default_keymap.h"
#include "editor_shortcuts.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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
};

typedef struct wsap_km_entry {
    wsap_keybinding binding;
    wsap_context_expr *ctx_expr;
} wsap_km_entry;

struct wsap_keymap {
    wsap_km_entry *entries;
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

static bool ensure_parent_dirs(const char *path)
{
    if (!path || !path[0]) {
        return false;
    }
    char *copy = dup_str(path);
    if (!copy) {
        return false;
    }
    for (char *p = copy + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(copy, 0755) != 0 && errno != EEXIST) {
                free(copy);
                return false;
            }
            *p = '/';
        }
    }
    free(copy);
    return true;
}

static bool write_file_atomic(const char *path, const char *data, size_t len)
{
    if (!ensure_parent_dirs(path)) {
        return false;
    }
    size_t plen = strlen(path);
    char *tmp = malloc(plen + 8u);
    if (!tmp) {
        return false;
    }
    snprintf(tmp, plen + 8u, "%s.tmp", path);
    FILE *fp = fopen(tmp, "wb");
    if (!fp) {
        free(tmp);
        return false;
    }
    bool ok = (len == 0u) || (fwrite(data, 1u, len, fp) == len);
    if (fflush(fp) != 0) {
        ok = false;
    }
    if (fclose(fp) != 0) {
        ok = false;
    }
    if (!ok || rename(tmp, path) != 0) {
        remove(tmp);
        free(tmp);
        return false;
    }
    free(tmp);
    return true;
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
    if ((p[0] & 0xE0u) == 0xC0u && len >= 2u) {
        *out_bytes = 2u;
        return ((uint32_t)(p[0] & 0x1Fu) << 6) | (uint32_t)(p[1] & 0x3Fu);
    }
    if ((p[0] & 0xF0u) == 0xE0u && len >= 3u) {
        *out_bytes = 3u;
        return ((uint32_t)(p[0] & 0x0Fu) << 12) |
               ((uint32_t)(p[1] & 0x3Fu) << 6) |
               (uint32_t)(p[2] & 0x3Fu);
    }
    if ((p[0] & 0xF8u) == 0xF0u && len >= 4u) {
        *out_bytes = 4u;
        return ((uint32_t)(p[0] & 0x07u) << 18) |
               ((uint32_t)(p[1] & 0x3Fu) << 12) |
               ((uint32_t)(p[2] & 0x3Fu) << 6) |
               (uint32_t)(p[3] & 0x3Fu);
    }
    *out_bytes = 1u;
    return p[0];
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
    switch (kind) {
    case WSAP_KEY_ENTER: return "enter";
    case WSAP_KEY_ESCAPE: return "escape";
    case WSAP_KEY_TAB: return "tab";
    case WSAP_KEY_BACKSPACE: return "backspace";
    case WSAP_KEY_DELETE: return "delete";
    case WSAP_KEY_INSERT: return "insert";
    case WSAP_KEY_UP: return "up";
    case WSAP_KEY_DOWN: return "down";
    case WSAP_KEY_LEFT: return "left";
    case WSAP_KEY_RIGHT: return "right";
    case WSAP_KEY_HOME: return "home";
    case WSAP_KEY_END: return "end";
    case WSAP_KEY_PAGE_UP: return "pageup";
    case WSAP_KEY_PAGE_DOWN: return "pagedown";
    case WSAP_KEY_SPACE: return "space";
    case WSAP_KEY_OPEN: return "open";
    case WSAP_KEY_NEW: return "new";
    case WSAP_KEY_SAVE: return "save";
    case WSAP_KEY_FIND: return "find";
    case WSAP_KEY_CUT: return "cut";
    case WSAP_KEY_COPY: return "copy";
    case WSAP_KEY_PASTE: return "paste";
    case WSAP_KEY_UNDO: return "undo";
    case WSAP_KEY_REDO: return "redo";
    case WSAP_KEY_BACK: return "back";
    case WSAP_KEY_FORWARD: return "forward";
    case WSAP_KEY_MENU: return "menu";
    default: return NULL;
    }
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
#define WSAP_KEYMAP_MAX_FILE_BYTES (16u * 1024u * 1024u)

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
    if (p.tok == TOK_EOF && !p.failed) {
        free(p.text);
        wsap_context_expr *out = calloc(1u, sizeof(*out));
        return out;
    }
    wsap_ctx_node *root = parse_or(&p);
    if (!p.failed && p.tok != TOK_EOF) {
        ctx_node_free(root);
        root = NULL;
        ctx_fail(&p, "unexpected trailing token in context expression");
    }
    free(p.text);
    if (p.failed || !root) {
        ctx_node_free(root);
        return NULL;
    }
    wsap_context_expr *out = malloc(sizeof(*out));
    if (!out) {
        ctx_node_free(root);
        set_err(err_buf, err_buf_size, "out of memory");
        return NULL;
    }
    out->root = root;
    return out;
}

void wsap_context_expr_free(wsap_context_expr *expr)
{
    if (!expr) {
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
    if (end_a != lhs && *end_a == '\0' && end_b != rhs && *end_b == '\0') {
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
    free(e->binding.action_name);
    free(e->binding.arg_json);
    free(e->binding.context);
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

static bool append_entry(wsap_keymap *km,
                         const wsap_keystroke strokes[WSAP_KEYMAP_MAX_CHORD],
                         size_t stroke_count,
                         wsap_action_id action_id,
                         const char *action_name,
                         const char *arg_json,
                         const char *context,
                         wsap_context_expr *ctx_expr,
                         bool is_unbind,
                         bool is_user,
                         size_t *out_index)
{
    if (km->count == km->cap) {
        size_t ncap = km->cap ? km->cap * 2u : 128u;
        wsap_km_entry *ne = realloc(km->entries, ncap * sizeof(*ne));
        if (!ne) {
            wsap_context_expr_free(ctx_expr);
            return false;
        }
        km->entries = ne;
        km->cap = ncap;
    }
    wsap_km_entry *e = &km->entries[km->count];
    memset(e, 0, sizeof(*e));
    memcpy(e->binding.strokes, strokes, stroke_count * sizeof(wsap_keystroke));
    e->binding.stroke_count = stroke_count;
    e->binding.action_id = action_id;
    e->binding.is_unbind = is_unbind;
    e->binding.is_user = is_user;
    if (action_name && action_name[0]) {
        e->binding.action_name = dup_str(action_name);
        if (!e->binding.action_name) {
            wsap_context_expr_free(ctx_expr);
            return false;
        }
    }
    if (arg_json) {
        e->binding.arg_json = dup_str(arg_json);
        if (!e->binding.arg_json) {
            free(e->binding.action_name);
            wsap_context_expr_free(ctx_expr);
            return false;
        }
    }
    if (context && context[0]) {
        e->binding.context = dup_str(context);
        if (!e->binding.context) {
            free(e->binding.action_name);
            free(e->binding.arg_json);
            wsap_context_expr_free(ctx_expr);
            return false;
        }
    }
    e->ctx_expr = ctx_expr;
    if (out_index) {
        *out_index = km->count;
    }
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
    yyjson_arr_foreach(root, idx, max, block) {
        if (!yyjson_is_obj(block)) {
            km->parse_errors++;
            continue;
        }
        yyjson_val *ctx_val = yyjson_obj_get(block, "context");
        const char *ctx_str = (ctx_val && yyjson_is_str(ctx_val))
                                  ? yyjson_get_str(ctx_val)
                                  : NULL;
        if (ctx_str && ctx_str[0]) {
            wsap_context_expr *probe = wsap_context_expr_parse(ctx_str, err_buf, err_buf_size);
            if (!probe) {
                km->parse_errors++;
                continue;
            }
            wsap_context_expr_free(probe);
        }

        yyjson_val *bindings = yyjson_obj_get(block, "bindings");
        if (!bindings) {
            continue;
        }
        if (!yyjson_is_obj(bindings)) {
            km->parse_errors++;
            continue;
        }

        size_t bidx = 0u;
        size_t bmax = 0u;
        yyjson_val *kval = NULL;
        yyjson_val *vval = NULL;
        yyjson_obj_foreach(bindings, bidx, bmax, kval, vval) {
            const char *key_str = yyjson_get_str(kval);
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

            bool is_unbind = false;
            const char *action_name = NULL;
            char *arg_json = NULL;

            if (yyjson_is_null(vval)) {
                is_unbind = true;
            } else if (yyjson_is_str(vval)) {
                action_name = yyjson_get_str(vval);
            } else if (yyjson_is_arr(vval) && yyjson_arr_size(vval) >= 1u) {
                yyjson_val *a0 = yyjson_arr_get(vval, 0u);
                if (!yyjson_is_str(a0)) {
                    km->parse_errors++;
                    continue;
                }
                action_name = yyjson_get_str(a0);
                if (yyjson_arr_size(vval) >= 2u) {
                    yyjson_val *a1 = yyjson_arr_get(vval, 1u);
                    size_t alen = 0u;
                    arg_json = yyjson_val_write_opts(a1, 0u, NULL, &alen, NULL);
                }
            } else {
                km->parse_errors++;
                continue;
            }

            wsap_action_id aid = WSAP_ACT_NONE;
            if (!is_unbind) {
                aid = wsap_action_find(action_name);
                if (aid == WSAP_ACT_NONE) {
                    free(arg_json);
                    if (wsap_action_is_excluded(action_name)) {
                        km->skipped_excluded++;
                    } else {
                        record_unknown_action(km, action_name);
                    }
                    continue;
                }
            }

            wsap_context_expr *expr = NULL;
            if (ctx_str && ctx_str[0]) {
                expr = wsap_context_expr_parse(ctx_str, NULL, 0u);
            }
            bool added = append_entry(km, strokes, scount, aid, action_name,
                                      arg_json, ctx_str, expr, is_unbind,
                                      is_user, NULL);
            free(arg_json);
            if (!added) {
                yyjson_doc_free(doc);
                set_err(err_buf, err_buf_size, "out of memory");
                return false;
            }
        }
    }

    yyjson_doc_free(doc);
    return true;
}

static char *read_entire_file(const char *path, size_t *out_len)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return NULL;
    }
    struct stat st;
    if (fstat(fileno(fp), &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size < 0 || (uint64_t)st.st_size > (uint64_t)WSAP_KEYMAP_MAX_FILE_BYTES) {
        fclose(fp);
        return NULL;
    }
    size_t len = (size_t)st.st_size;
    char *buf = malloc(len + 1u);
    if (!buf) {
        fclose(fp);
        return NULL;
    }
    size_t got = len > 0u ? fread(buf, 1u, len, fp) : 0u;
    fclose(fp);
    if (got != len) {
        free(buf);
        return NULL;
    }
    buf[len] = '\0';
    *out_len = len;
    return buf;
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
    char *buf = read_entire_file(path, &len);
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
    char path[1024];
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

typedef struct pending_chord {
    wsap_keystroke strokes[WSAP_KEYMAP_MAX_CHORD];
    size_t stroke_count;
    size_t binding_index;
    bool active;
} pending_chord;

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
    bool has_exact = false;

    pending_chord *prefixes = NULL;
    size_t prefix_count = 0u;
    size_t prefix_cap = 0u;

    for (size_t i = 0u; i < km->count; i++) {
        const wsap_km_entry *e = &km->entries[i];
        if (!wsap_context_expr_eval(e->ctx_expr, env)) {
            continue;
        }
        if (!strokes_match_prefix(&e->binding, seq, seq_len)) {
            continue;
        }
        if (e->binding.stroke_count == seq_len) {
            exact = e;
            exact_idx = i;
            has_exact = true;
            continue;
        }
        bool updated = false;
        for (size_t p = 0u; p < prefix_count; p++) {
            if (prefixes[p].stroke_count == e->binding.stroke_count &&
                strokes_match_prefix(&e->binding, prefixes[p].strokes,
                                     prefixes[p].stroke_count)) {
                prefixes[p].binding_index = i;
                prefixes[p].active = !e->binding.is_unbind;
                updated = true;
                break;
            }
        }
        if (!updated) {
            if (prefix_count == prefix_cap) {
                size_t ncap = prefix_cap ? prefix_cap * 2u : 16u;
                pending_chord *np = realloc(prefixes, ncap * sizeof(*np));
                if (!np) {
                    free(prefixes);
                    return WSAP_KEY_NONE;
                }
                prefixes = np;
                prefix_cap = ncap;
            }
            pending_chord *pc = &prefixes[prefix_count++];
            memcpy(pc->strokes, e->binding.strokes,
                   e->binding.stroke_count * sizeof(wsap_keystroke));
            pc->stroke_count = e->binding.stroke_count;
            pc->binding_index = i;
            pc->active = !e->binding.is_unbind;
        }
    }

    size_t active_prefixes = 0u;
    size_t latest_prefix_idx = 0u;
    for (size_t p = 0u; p < prefix_count; p++) {
        if (prefixes[p].active) {
            active_prefixes++;
            if (prefixes[p].binding_index >= latest_prefix_idx) {
                latest_prefix_idx = prefixes[p].binding_index;
            }
        }
    }

    /* Return pending when an active continuation chord exists and no newer
     * exact binding overrides it. */
    if (active_prefixes > 0u &&
        (!has_exact || exact->binding.is_unbind || latest_prefix_idx > exact_idx)) {
        size_t stored = 0u;
        for (size_t p = 0u; p < prefix_count; p++) {
            if (!prefixes[p].active) {
                continue;
            }
            const wsap_keybinding *b = &km->entries[prefixes[p].binding_index].binding;
            wsap_keystroke next = b->strokes[seq_len];
            bool dup = false;
            if (out_pending_hints) {
                for (size_t h = 0u; h < stored; h++) {
                    if (wsap_keystroke_equal(&out_pending_hints[h].next_stroke, &next)) {
                        dup = true;
                        break;
                    }
                }
            }
            if (!dup && out_pending_hints && stored < max_hints) {
                const wsap_action_info *info = wsap_action_get(b->action_id);
                out_pending_hints[stored].next_stroke = next;
                out_pending_hints[stored].action_id = b->action_id;
                out_pending_hints[stored].action_name = b->action_name;
                out_pending_hints[stored].label = info ? info->label : b->action_name;
                out_pending_hints[stored].is_prefix = (b->stroke_count > seq_len + 1u);
                stored++;
            }
        }
        if (hint_count) {
            *hint_count = stored;
        }
        free(prefixes);
        return WSAP_KEY_PENDING;
    }

    free(prefixes);

    if (has_exact && !exact->binding.is_unbind) {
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

static bool is_conflicting_index(const wsap_keymap *km, size_t index)
{
    const wsap_keybinding *b = &km->entries[index].binding;
    if (b->is_unbind) {
        return false;
    }
    for (size_t j = 0u; j < km->count; j++) {
        if (j == index) {
            continue;
        }
        const wsap_keybinding *other = &km->entries[j].binding;
        if (!other->is_unbind && same_chord_and_context(b, other)) {
            return true;
        }
    }
    return false;
}

size_t wsap_keymap_find_conflicts(const wsap_keymap *km,
                                  size_t *out_indices,
                                  size_t max_out)
{
    if (!km) {
        return 0u;
    }
    size_t total = 0u;
    for (size_t i = 0u; i < km->count; i++) {
        if (is_conflicting_index(km, i)) {
            if (out_indices && total < max_out) {
                out_indices[total] = i;
            }
            total++;
        }
    }
    return total;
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
    size_t total = 0u;
    for (size_t i = 0u; i < km->count; i++) {
        if (conflicts_only && !is_conflicting_index(km, i)) {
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
    bool is_unbind = (!action_name || !action_name[0]);
    wsap_action_id aid = is_unbind ? WSAP_ACT_NONE : wsap_action_find(action_name);
    return append_entry(km, strokes, scount, aid, is_unbind ? NULL : action_name,
                        is_unbind ? NULL : arg_json, context, expr, is_unbind,
                        is_user, out_index);
}

bool wsap_keymap_edit_binding(wsap_keymap *km,
                              size_t index,
                              const char *context,
                              const char *keys,
                              const char *action_name,
                              const char *arg_json)
{
    if (!km || index >= km->count || !keys) {
        return false;
    }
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
    bool is_unbind = (!action_name || !action_name[0]);
    char *new_action = is_unbind ? NULL : dup_str(action_name);
    char *new_arg = (!is_unbind && arg_json) ? dup_str(arg_json) : NULL;
    char *new_ctx = (context && context[0]) ? dup_str(context) : NULL;
    if ((!is_unbind && !new_action) ||
        (!is_unbind && arg_json && !new_arg) ||
        (context && context[0] && !new_ctx)) {
        free(new_action);
        free(new_arg);
        free(new_ctx);
        wsap_context_expr_free(expr);
        return false;
    }

    wsap_km_entry *e = &km->entries[index];
    bool was_user = e->binding.is_user;
    free_km_entry(e);
    memcpy(e->binding.strokes, strokes, scount * sizeof(wsap_keystroke));
    e->binding.stroke_count = scount;
    e->binding.action_id = is_unbind ? WSAP_ACT_NONE : wsap_action_find(new_action);
    e->binding.action_name = new_action;
    e->binding.arg_json = new_arg;
    e->binding.context = new_ctx;
    e->binding.is_unbind = is_unbind;
    e->binding.is_user = was_user;
    e->ctx_expr = expr;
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
    return true;
}

bool wsap_keymap_save_user(const wsap_keymap *km, const char *path)
{
    if (!km || !path || !path[0]) {
        return false;
    }
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc) {
        return false;
    }
    yyjson_mut_val *root = yyjson_mut_arr(mdoc);
    yyjson_mut_doc_set_root(mdoc, root);

    const char **contexts = NULL;
    yyjson_mut_val **binding_objs = NULL;
    size_t group_count = 0u;
    size_t group_cap = 0u;
    yyjson_doc **arg_docs = NULL;
    size_t arg_doc_count = 0u;
    bool ok = true;

    for (size_t i = 0u; i < km->count; i++) {
        const wsap_keybinding *b = &km->entries[i].binding;
        if (!b->is_user) {
            continue;
        }
        const char *ctx = b->context ? b->context : "";
        yyjson_mut_val *bobj = NULL;
        for (size_t g = 0u; g < group_count; g++) {
            if (strcmp(contexts[g], ctx) == 0) {
                bobj = binding_objs[g];
                break;
            }
        }
        if (!bobj) {
            if (group_count == group_cap) {
                size_t ncap = group_cap ? group_cap * 2u : 8u;
                const char **nc = realloc(contexts, ncap * sizeof(*nc));
                if (nc) {
                    contexts = nc;
                }
                yyjson_mut_val **nb = realloc(binding_objs, ncap * sizeof(*nb));
                if (nb) {
                    binding_objs = nb;
                }
                if (!nc || !nb) {
                    ok = false;
                    break;
                }
                group_cap = ncap;
            }
            yyjson_mut_val *group = yyjson_mut_obj(mdoc);
            if (ctx[0]) {
                yyjson_mut_obj_add_strcpy(mdoc, group, "context", ctx);
            }
            bobj = yyjson_mut_obj(mdoc);
            yyjson_mut_obj_add_val(mdoc, group, "bindings", bobj);
            yyjson_mut_arr_append(root, group);
            contexts[group_count] = ctx;
            binding_objs[group_count] = bobj;
            group_count++;
        }

        char keys[256];
        wsap_binding_format_keys(b->strokes, b->stroke_count, keys, sizeof(keys));
        yyjson_mut_val *val = NULL;
        if (b->is_unbind) {
            val = yyjson_mut_null(mdoc);
        } else if (b->arg_json && b->arg_json[0]) {
            yyjson_doc *adoc = yyjson_read(b->arg_json, strlen(b->arg_json), 0u);
            val = yyjson_mut_arr(mdoc);
            yyjson_mut_arr_add_strcpy(mdoc, val, b->action_name ? b->action_name : "");
            if (adoc) {
                yyjson_doc **nd = realloc(arg_docs, (arg_doc_count + 1u) * sizeof(*nd));
                if (!nd) {
                    yyjson_doc_free(adoc);
                    ok = false;
                    break;
                }
                arg_docs = nd;
                arg_docs[arg_doc_count++] = adoc;
                yyjson_mut_val *copied = yyjson_val_mut_copy(mdoc, yyjson_doc_get_root(adoc));
                if (!copied || !yyjson_mut_arr_append(val, copied)) {
                    ok = false;
                    break;
                }
            }
        } else {
            val = yyjson_mut_strcpy(mdoc, b->action_name ? b->action_name : "");
        }
        yyjson_mut_val *kval = yyjson_mut_strcpy(mdoc, keys);
        if (!kval || !val || !yyjson_mut_obj_add(bobj, kval, val)) {
            ok = false;
            break;
        }
    }

    if (ok) {
        size_t out_len = 0u;
        char *json = yyjson_mut_write(mdoc, YYJSON_WRITE_PRETTY_TWO_SPACES, &out_len);
        if (!json) {
            ok = false;
        } else {
            ok = write_file_atomic(path, json, out_len);
            free(json);
        }
    }

    for (size_t i = 0u; i < arg_doc_count; i++) {
        yyjson_doc_free(arg_docs[i]);
    }
    free(arg_docs);
    free(contexts);
    free(binding_objs);
    yyjson_mut_doc_free(mdoc);
    return ok;
}
