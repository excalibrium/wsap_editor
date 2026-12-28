#define _POSIX_C_SOURCE 200809L

#include "ide/search.h"

#include <ctype.h>
#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef WSAP_HAS_PCRE2
#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>
#endif

#define WSAP_SEARCH_MAX_FILE_BYTES (8u * 1024u * 1024u)
#define WSAP_SEARCH_BINARY_PROBE_BYTES 4096u
#define WSAP_SEARCH_DEFAULT_MAX_HITS 10000u
#define WSAP_SEARCH_PREVIEW_MAX 240u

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

static bool is_word_byte(unsigned char c)
{
    return isalnum(c) || c == '_';
}

static bool check_whole_word(const char *text, size_t text_len, size_t start, size_t end)
{
    if (start > 0u && is_word_byte((unsigned char)text[start - 1u])) {
        return false;
    }
    if (end < text_len && is_word_byte((unsigned char)text[end])) {
        return false;
    }
    return true;
}

static bool bytes_equal_opt(const char *a, const char *b, size_t len, bool case_sensitive)
{
    if (case_sensitive) {
        return memcmp(a, b, len) == 0;
    }
    for (size_t i = 0u; i < len; i++) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) {
            return false;
        }
    }
    return true;
}

static bool push_match(wsap_search_match **arr, size_t *count, size_t *cap,
                       uint64_t start, uint64_t end)
{
    if (*count == *cap) {
        size_t ncap = *cap ? *cap * 2u : 32u;
        wsap_search_match *na = realloc(*arr, ncap * sizeof(**arr));
        if (!na) {
            return false;
        }
        *arr = na;
        *cap = ncap;
    }
    (*arr)[*count].start = start;
    (*arr)[*count].end = end;
    (*count)++;
    return true;
}

static bool search_literal(const char *text,
                           size_t text_len,
                           const char *query,
                           const wsap_search_options *opts,
                           size_t from_offset,
                           bool first_only,
                           wsap_search_match **out_matches,
                           size_t *out_count)
{
    size_t qlen = strlen(query);
    if (qlen == 0u || qlen > text_len || from_offset > text_len) {
        *out_matches = NULL;
        *out_count = 0u;
        return true;
    }
    wsap_search_match *matches = NULL;
    size_t count = 0u;
    size_t cap = 0u;
    size_t pos = from_offset;
    while (pos + qlen <= text_len) {
        if (bytes_equal_opt(text + pos, query, qlen, opts->case_sensitive)) {
            if (!opts->whole_word || check_whole_word(text, text_len, pos, pos + qlen)) {
                if (!push_match(&matches, &count, &cap, (uint64_t)pos,
                                (uint64_t)(pos + qlen))) {
                    free(matches);
                    return false;
                }
                if (first_only) {
                    break;
                }
                pos += qlen;
                continue;
            }
        }
        pos++;
    }
    *out_matches = matches;
    *out_count = count;
    return true;
}

#ifdef WSAP_HAS_PCRE2
static pcre2_code *compile_pattern(const char *query,
                                   const wsap_search_options *opts,
                                   char *err_buf,
                                   size_t err_buf_size)
{
    uint32_t pflags = PCRE2_MULTILINE;
    if (!opts->case_sensitive) {
        pflags |= PCRE2_CASELESS;
    }
    if (!opts->regex) {
        pflags |= PCRE2_LITERAL;
    }
    int err_code = 0;
    PCRE2_SIZE err_off = 0u;
    pcre2_code *re = pcre2_compile((PCRE2_SPTR)query, strlen(query), pflags,
                                   &err_code, &err_off, NULL);
    if (!re) {
        if (err_buf && err_buf_size > 0u) {
            PCRE2_UCHAR msg[256];
            pcre2_get_error_message(err_code, msg, sizeof(msg));
            snprintf(err_buf, err_buf_size, "regex error at %zu: %s",
                     (size_t)err_off, (const char *)msg);
        }
        return NULL;
    }
    return re;
}

static bool search_with_pcre2(const pcre2_code *re,
                              const char *text,
                              size_t text_len,
                              const wsap_search_options *opts,
                              size_t from_offset,
                              bool first_only,
                              wsap_search_match **out_matches,
                              size_t *out_count)
{
    pcre2_match_data *md = pcre2_match_data_create_from_pattern(re, NULL);
    if (!md) {
        return false;
    }
    wsap_search_match *matches = NULL;
    size_t count = 0u;
    size_t cap = 0u;
    PCRE2_SIZE offset = from_offset;

    while (offset <= text_len) {
        int rc = pcre2_match(re, (PCRE2_SPTR)text, text_len, offset, 0u, md, NULL);
        if (rc == PCRE2_ERROR_NOMATCH) {
            break;
        }
        if (rc < 0) {
            pcre2_match_data_free(md);
            free(matches);
            return false;
        }
        PCRE2_SIZE *ov = pcre2_get_ovector_pointer(md);
        size_t s = (size_t)ov[0];
        size_t e = (size_t)ov[1];
        if (!opts->whole_word || check_whole_word(text, text_len, s, e)) {
            if (!push_match(&matches, &count, &cap, (uint64_t)s, (uint64_t)e)) {
                pcre2_match_data_free(md);
                free(matches);
                return false;
            }
            if (first_only) {
                break;
            }
        }
        /* Advance at least one byte after zero-length matches to avoid looping. */
        offset = (e > s) ? e : (e + 1u);
    }

    pcre2_match_data_free(md);
    *out_matches = matches;
    *out_count = count;
    return true;
}

static bool pcre2_substitute_span(pcre2_code *re,
                                  const char *subject,
                                  size_t subject_len,
                                  size_t start_offset,
                                  const char *replacement,
                                  uint32_t extra_opts,
                                  char **out_buf,
                                  size_t *out_len,
                                  int *out_rc,
                                  char *err_buf,
                                  size_t err_buf_size)
{
    size_t rlen = strlen(replacement);
    uint32_t sflags = PCRE2_SUBSTITUTE_OVERFLOW_LENGTH | extra_opts;
    PCRE2_SIZE cap = subject_len + rlen + 64u;
    if (cap < 64u) {
        cap = 64u;
    }
    PCRE2_UCHAR *buf = malloc(cap);
    if (!buf) {
        set_err(err_buf, err_buf_size, "out of memory");
        return false;
    }
    PCRE2_SIZE out_sz = cap;
    int rc = pcre2_substitute(re, (PCRE2_SPTR)subject, subject_len, start_offset,
                              sflags, NULL, NULL, (PCRE2_SPTR)replacement, rlen,
                              buf, &out_sz);
    if (rc == PCRE2_ERROR_NOMEMORY) {
        PCRE2_UCHAR *nb = realloc(buf, out_sz + 1u);
        if (!nb) {
            free(buf);
            set_err(err_buf, err_buf_size, "out of memory");
            return false;
        }
        buf = nb;
        out_sz += 1u;
        rc = pcre2_substitute(re, (PCRE2_SPTR)subject, subject_len, start_offset,
                              sflags, NULL, NULL, (PCRE2_SPTR)replacement, rlen,
                              buf, &out_sz);
    }
    if (rc < 0) {
        free(buf);
        if (err_buf && err_buf_size > 0u) {
            PCRE2_UCHAR msg[256];
            pcre2_get_error_message(rc, msg, sizeof(msg));
            snprintf(err_buf, err_buf_size, "replace error: %s", (const char *)msg);
        }
        return false;
    }
    buf[out_sz] = '\0';
    *out_buf = (char *)buf;
    *out_len = (size_t)out_sz;
    if (out_rc) {
        *out_rc = rc;
    }
    return true;
}
#endif

static wsap_search_options normalize_opts(const wsap_search_options *opts)
{
    if (opts) {
        return *opts;
    }
    wsap_search_options def = { 0 };
    return def;
}

bool wsap_search_buffer(const char *text,
                        size_t text_len,
                        const char *query,
                        const wsap_search_options *opts,
                        wsap_search_match **out_matches,
                        size_t *out_count,
                        char *err_buf,
                        size_t err_buf_size)
{
    if (!out_matches || !out_count) {
        set_err(err_buf, err_buf_size, "null output parameter");
        return false;
    }
    *out_matches = NULL;
    *out_count = 0u;
    if (!text || !query || !query[0]) {
        return true;
    }
    wsap_search_options o = normalize_opts(opts);
#ifdef WSAP_HAS_PCRE2
    if (o.regex) {
        pcre2_code *re = compile_pattern(query, &o, err_buf, err_buf_size);
        if (!re) {
            return false;
        }
        bool ok = search_with_pcre2(re, text, text_len, &o, 0u, false,
                                    out_matches, out_count);
        pcre2_code_free(re);
        if (!ok) {
            set_err(err_buf, err_buf_size, "regex search failed");
        }
        return ok;
    }
#endif
    bool ok = search_literal(text, text_len, query, &o, 0u, false,
                             out_matches, out_count);
    if (!ok) {
        set_err(err_buf, err_buf_size, "out of memory");
    }
    return ok;
}

static bool buf_append(char **buf, size_t *len, size_t *cap, const char *src, size_t n)
{
    if (*len + n + 1u > *cap) {
        size_t ncap = *cap ? *cap * 2u : 128u;
        while (ncap < *len + n + 1u) {
            ncap *= 2u;
        }
        char *nb = realloc(*buf, ncap);
        if (!nb) {
            return false;
        }
        *buf = nb;
        *cap = ncap;
    }
    if (n > 0u) {
        memcpy(*buf + *len, src, n);
    }
    *len += n;
    (*buf)[*len] = '\0';
    return true;
}

char *wsap_search_replace_one(const char *text,
                              size_t text_len,
                              const char *query,
                              const char *replacement,
                              const wsap_search_options *opts,
                              size_t from_offset,
                              size_t *out_len,
                              bool *out_replaced,
                              char *err_buf,
                              size_t err_buf_size)
{
    if (out_replaced) {
        *out_replaced = false;
    }
    if (!text || !query || !query[0]) {
        char *copy = dup_str_n(text ? text : "", text ? text_len : 0u);
        if (out_len) {
            *out_len = text ? text_len : 0u;
        }
        return copy;
    }
    if (!replacement) {
        replacement = "";
    }
    wsap_search_options o = normalize_opts(opts);
    wsap_search_match *m = NULL;
    size_t mc = 0u;

#ifdef WSAP_HAS_PCRE2
    pcre2_code *re = NULL;
    if (o.regex) {
        re = compile_pattern(query, &o, err_buf, err_buf_size);
        if (!re) {
            return NULL;
        }
        if (!search_with_pcre2(re, text, text_len, &o, from_offset, true, &m, &mc)) {
            pcre2_code_free(re);
            set_err(err_buf, err_buf_size, "regex search failed");
            return NULL;
        }
    } else
#endif
    {
        if (!search_literal(text, text_len, query, &o, from_offset, true, &m, &mc)) {
            set_err(err_buf, err_buf_size, "out of memory");
            return NULL;
        }
    }

    if (mc == 0u) {
#ifdef WSAP_HAS_PCRE2
        pcre2_code_free(re);
#endif
        free(m);
        char *copy = dup_str_n(text, text_len);
        if (out_len) {
            *out_len = text_len;
        }
        return copy;
    }

    size_t s = (size_t)m[0].start;
    size_t e = (size_t)m[0].end;
    free(m);

#ifdef WSAP_HAS_PCRE2
    if (re) {
        char *rep_slice = NULL;
        size_t rep_len = 0u;
        bool ok = pcre2_substitute_span(re, text, text_len, s, replacement,
                                        PCRE2_ANCHORED | PCRE2_SUBSTITUTE_REPLACEMENT_ONLY,
                                        &rep_slice, &rep_len, NULL,
                                        err_buf, err_buf_size);
        pcre2_code_free(re);
        if (!ok) {
            return NULL;
        }
        char *out = malloc(s + rep_len + (text_len - e) + 1u);
        if (!out) {
            free(rep_slice);
            set_err(err_buf, err_buf_size, "out of memory");
            return NULL;
        }
        memcpy(out, text, s);
        memcpy(out + s, rep_slice, rep_len);
        memcpy(out + s + rep_len, text + e, text_len - e);
        size_t total = s + rep_len + (text_len - e);
        out[total] = '\0';
        free(rep_slice);
        if (out_len) {
            *out_len = total;
        }
        if (out_replaced) {
            *out_replaced = true;
        }
        return out;
    }
#endif

    size_t rlen = strlen(replacement);
    size_t total = s + rlen + (text_len - e);
    char *out = malloc(total + 1u);
    if (!out) {
        set_err(err_buf, err_buf_size, "out of memory");
        return NULL;
    }
    memcpy(out, text, s);
    memcpy(out + s, replacement, rlen);
    memcpy(out + s + rlen, text + e, text_len - e);
    out[total] = '\0';
    if (out_len) {
        *out_len = total;
    }
    if (out_replaced) {
        *out_replaced = true;
    }
    return out;
}

char *wsap_search_replace_all(const char *text,
                              size_t text_len,
                              const char *query,
                              const char *replacement,
                              const wsap_search_options *opts,
                              size_t *out_len,
                              size_t *out_count,
                              char *err_buf,
                              size_t err_buf_size)
{
    if (out_count) {
        *out_count = 0u;
    }
    if (!text || !query || !query[0]) {
        char *copy = dup_str_n(text ? text : "", text ? text_len : 0u);
        if (out_len) {
            *out_len = text ? text_len : 0u;
        }
        return copy;
    }
    if (!replacement) {
        replacement = "";
    }
    wsap_search_options o = normalize_opts(opts);

#ifdef WSAP_HAS_PCRE2
    if (o.regex && !o.whole_word) {
        pcre2_code *re = compile_pattern(query, &o, err_buf, err_buf_size);
        if (!re) {
            return NULL;
        }
        char *out = NULL;
        size_t olen = 0u;
        int rc = 0;
        bool ok = pcre2_substitute_span(re, text, text_len, 0u, replacement,
                                        PCRE2_SUBSTITUTE_GLOBAL,
                                        &out, &olen, &rc, err_buf, err_buf_size);
        pcre2_code_free(re);
        if (!ok) {
            return NULL;
        }
        if (out_len) {
            *out_len = olen;
        }
        if (out_count) {
            *out_count = (size_t)rc;
        }
        return out;
    }
#endif

    wsap_search_match *matches = NULL;
    size_t mc = 0u;
#ifdef WSAP_HAS_PCRE2
    pcre2_code *re = NULL;
    if (o.regex) {
        re = compile_pattern(query, &o, err_buf, err_buf_size);
        if (!re) {
            return NULL;
        }
        if (!search_with_pcre2(re, text, text_len, &o, 0u, false, &matches, &mc)) {
            pcre2_code_free(re);
            set_err(err_buf, err_buf_size, "regex search failed");
            return NULL;
        }
    } else
#endif
    {
        if (!search_literal(text, text_len, query, &o, 0u, false, &matches, &mc)) {
            set_err(err_buf, err_buf_size, "out of memory");
            return NULL;
        }
    }

    char *out = NULL;
    size_t olen = 0u;
    size_t ocap = 0u;
    size_t cursor = 0u;
    size_t rlen = strlen(replacement);

    for (size_t i = 0u; i < mc; i++) {
        size_t s = (size_t)matches[i].start;
        size_t e = (size_t)matches[i].end;
        if (!buf_append(&out, &olen, &ocap, text + cursor, s - cursor)) {
            goto fail;
        }
#ifdef WSAP_HAS_PCRE2
        if (re) {
            char *rep = NULL;
            size_t rep_len = 0u;
            bool ok = pcre2_substitute_span(re, text, text_len, s, replacement,
                                            PCRE2_ANCHORED | PCRE2_SUBSTITUTE_REPLACEMENT_ONLY,
                                            &rep, &rep_len, NULL,
                                            err_buf, err_buf_size);
            if (!ok) {
                goto fail;
            }
            bool app = buf_append(&out, &olen, &ocap, rep, rep_len);
            free(rep);
            if (!app) {
                goto fail;
            }
        } else
#endif
        {
            if (!buf_append(&out, &olen, &ocap, replacement, rlen)) {
                goto fail;
            }
        }
        cursor = e;
    }

    if (!buf_append(&out, &olen, &ocap, text + cursor, text_len - cursor)) {
        goto fail;
    }

#ifdef WSAP_HAS_PCRE2
    pcre2_code_free(re);
#endif
    free(matches);
    if (out_len) {
        *out_len = olen;
    }
    if (out_count) {
        *out_count = mc;
    }
    return out;

fail:
#ifdef WSAP_HAS_PCRE2
    pcre2_code_free(re);
#endif
    free(matches);
    free(out);
    return NULL;
}

/* ---------- Search history ring ---------- */

void wsap_search_history_init(wsap_search_history *h)
{
    if (!h) {
        return;
    }
    memset(h, 0, sizeof(*h));
}

void wsap_search_history_clear(wsap_search_history *h)
{
    if (!h) {
        return;
    }
    for (size_t i = 0u; i < WSAP_SEARCH_HISTORY_CAP; i++) {
        free(h->entries[i]);
        h->entries[i] = NULL;
    }
    h->count = 0u;
    h->head = 0u;
    h->cursor = 0u;
}

void wsap_search_history_push(wsap_search_history *h, const char *query)
{
    if (!h || !query || !query[0]) {
        return;
    }
    if (h->count > 0u && h->entries[h->head] &&
        strcmp(h->entries[h->head], query) == 0) {
        h->cursor = 0u;
        return;
    }
    char *copy = dup_str(query);
    if (!copy) {
        return;
    }
    if (h->count > 0u) {
        h->head = (h->head + 1u) % WSAP_SEARCH_HISTORY_CAP;
    }
    free(h->entries[h->head]);
    h->entries[h->head] = copy;
    if (h->count < WSAP_SEARCH_HISTORY_CAP) {
        h->count++;
    }
    h->cursor = 0u;
}

const char *wsap_search_history_prev(wsap_search_history *h)
{
    if (!h || h->count == 0u) {
        return NULL;
    }
    if (h->cursor < h->count) {
        h->cursor++;
    }
    size_t idx = (h->head + WSAP_SEARCH_HISTORY_CAP - (h->cursor - 1u)) %
                 WSAP_SEARCH_HISTORY_CAP;
    return h->entries[idx];
}

const char *wsap_search_history_next(wsap_search_history *h)
{
    if (!h || h->count == 0u || h->cursor == 0u) {
        return NULL;
    }
    h->cursor--;
    if (h->cursor == 0u) {
        return NULL;
    }
    size_t idx = (h->head + WSAP_SEARCH_HISTORY_CAP - (h->cursor - 1u)) %
                 WSAP_SEARCH_HISTORY_CAP;
    return h->entries[idx];
}

/* ---------- Basic .gitignore matching ---------- */

typedef struct gitignore_rule {
    char *pattern;
    size_t base_len;
    bool negated;
    bool dir_only;
    bool anchored;
} gitignore_rule;

typedef struct gitignore_stack {
    gitignore_rule *rules;
    size_t count;
    size_t cap;
} gitignore_stack;

static void gitignore_free(gitignore_stack *st)
{
    for (size_t i = 0u; i < st->count; i++) {
        free(st->rules[i].pattern);
    }
    free(st->rules);
    memset(st, 0, sizeof(*st));
}

static bool glob_match(const char *pat, const char *str)
{
    while (*pat) {
        if (pat[0] == '*' && pat[1] == '*') {
            while (pat[0] == '*') {
                pat++;
            }
            if (pat[0] == '/') {
                pat++;
            }
            if (!*pat) {
                return true;
            }
            for (const char *s = str; *s; s++) {
                if (glob_match(pat, s)) {
                    return true;
                }
            }
            return glob_match(pat, "");
        }
        if (*pat == '*') {
            pat++;
            for (const char *s = str; ; s++) {
                if (glob_match(pat, s)) {
                    return true;
                }
                if (!*s || *s == '/') {
                    break;
                }
            }
            return false;
        }
        if (*pat == '?') {
            if (!*str || *str == '/') {
                return false;
            }
            pat++;
            str++;
            continue;
        }
        if (*pat != *str) {
            return false;
        }
        pat++;
        str++;
    }
    return *str == '\0';
}

static void gitignore_load_dir(gitignore_stack *st, const char *dir_path, size_t root_len)
{
    size_t dlen = strlen(dir_path);
    char *gi_path = malloc(dlen + sizeof("/.gitignore"));
    if (!gi_path) {
        return;
    }
    snprintf(gi_path, dlen + sizeof("/.gitignore"), "%s/.gitignore", dir_path);
    FILE *fp = fopen(gi_path, "rb");
    free(gi_path);
    if (!fp) {
        return;
    }
    size_t base_len = (dlen > root_len) ? (dlen - root_len) : 0u;
    char line[1024];
    while (fgets(line, sizeof(line), fp)) {
        size_t len = strlen(line);
        while (len > 0u && (line[len - 1u] == '\n' || line[len - 1u] == '\r')) {
            line[--len] = '\0';
        }
        if (len == 0u || line[0] == '#') {
            continue;
        }
        char *pat = line;
        bool negated = false;
        bool dir_only = false;
        bool anchored = false;
        if (pat[0] == '!') {
            negated = true;
            pat++;
            len--;
        }
        if (len == 0u) {
            continue;
        }
        if (pat[len - 1u] == '/') {
            dir_only = true;
            pat[--len] = '\0';
        }
        if (len == 0u) {
            continue;
        }
        if (pat[0] == '/') {
            anchored = true;
            pat++;
        } else if (strchr(pat, '/')) {
            anchored = true;
        }
        if (st->count == st->cap) {
            size_t ncap = st->cap ? st->cap * 2u : 16u;
            gitignore_rule *nr = realloc(st->rules, ncap * sizeof(*nr));
            if (!nr) {
                break;
            }
            st->rules = nr;
            st->cap = ncap;
        }
        gitignore_rule *r = &st->rules[st->count];
        r->pattern = dup_str(pat);
        if (!r->pattern) {
            break;
        }
        r->base_len = base_len;
        r->negated = negated;
        r->dir_only = dir_only;
        r->anchored = anchored;
        st->count++;
    }
    fclose(fp);
}

static bool gitignore_is_ignored(const gitignore_stack *st,
                                 const char *rel_path,
                                 const char *name,
                                 bool is_dir)
{
    bool ignored = false;
    for (size_t i = 0u; i < st->count; i++) {
        const gitignore_rule *r = &st->rules[i];
        if (r->dir_only && !is_dir) {
            continue;
        }
        const char *sub = rel_path;
        if (r->base_len > 0u) {
            if (strlen(rel_path) <= r->base_len) {
                continue;
            }
            sub = rel_path + r->base_len;
            if (*sub == '/') {
                sub++;
            }
        }
        bool hit = r->anchored ? glob_match(r->pattern, sub)
                               : (glob_match(r->pattern, name) || glob_match(r->pattern, sub));
        if (hit) {
            ignored = !r->negated;
        }
    }
    return ignored;
}

/* ---------- Recursive project search ---------- */

typedef struct project_search_ctx {
    const char *root;
    size_t root_len;
    const char *query;
    wsap_search_options opts;
    size_t max_hits;
    const volatile bool *cancel;
#ifdef WSAP_HAS_PCRE2
    pcre2_code *re;
#endif
    gitignore_stack gi;
    wsap_project_search_hit *hits;
    size_t count;
    size_t cap;
} project_search_ctx;

static char *extract_preview(const char *data, size_t len, size_t offset,
                             uint32_t *out_line, uint32_t *out_col)
{
    uint32_t line = 1u;
    size_t line_start = 0u;
    for (size_t i = 0u; i < offset; i++) {
        if (data[i] == '\n') {
            line++;
            line_start = i + 1u;
        }
    }
    size_t line_end = offset;
    while (line_end < len && data[line_end] != '\n' && data[line_end] != '\r') {
        line_end++;
    }
    *out_line = line;
    *out_col = (uint32_t)(offset - line_start + 1u);

    size_t plen = line_end - line_start;
    size_t start = line_start;
    if (plen > WSAP_SEARCH_PREVIEW_MAX) {
        if (offset - line_start > WSAP_SEARCH_PREVIEW_MAX / 2u) {
            start = offset - WSAP_SEARCH_PREVIEW_MAX / 2u;
        }
        plen = line_end - start;
        if (plen > WSAP_SEARCH_PREVIEW_MAX) {
            plen = WSAP_SEARCH_PREVIEW_MAX;
        }
    }
    return dup_str_n(data + start, plen);
}

static void search_one_file(project_search_ctx *ctx, const char *path, size_t size)
{
    if (ctx->count >= ctx->max_hits || (ctx->cancel && *ctx->cancel)) {
        return;
    }
    if (size == 0u || size > WSAP_SEARCH_MAX_FILE_BYTES) {
        return;
    }
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return;
    }
    unsigned char probe[WSAP_SEARCH_BINARY_PROBE_BYTES];
    size_t plen = fread(probe, 1u, sizeof(probe), fp);
    if (memchr(probe, '\0', plen) != NULL) {
        fclose(fp);
        return;
    }
    if (fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return;
    }
    char *buf = malloc(size + 1u);
    if (!buf) {
        fclose(fp);
        return;
    }
    size_t got = fread(buf, 1u, size, fp);
    fclose(fp);
    buf[got] = '\0';

    wsap_search_match *matches = NULL;
    size_t mc = 0u;
    bool ok = false;
#ifdef WSAP_HAS_PCRE2
    if (ctx->re) {
        ok = search_with_pcre2(ctx->re, buf, got, &ctx->opts, 0u, false, &matches, &mc);
    } else
#endif
    {
        ok = search_literal(buf, got, ctx->query, &ctx->opts, 0u, false, &matches, &mc);
    }

    if (ok) {
        for (size_t i = 0u; i < mc && ctx->count < ctx->max_hits; i++) {
            if (ctx->cancel && *ctx->cancel) {
                break;
            }
            if (ctx->count == ctx->cap) {
                size_t ncap = ctx->cap ? ctx->cap * 2u : 64u;
                wsap_project_search_hit *nh = realloc(ctx->hits, ncap * sizeof(*nh));
                if (!nh) {
                    break;
                }
                ctx->hits = nh;
                ctx->cap = ncap;
            }
            uint32_t line = 1u;
            uint32_t col = 1u;
            char *preview = extract_preview(buf, got, (size_t)matches[i].start, &line, &col);
            char *pdup = dup_str(path);
            if (!preview || !pdup) {
                free(preview);
                free(pdup);
                break;
            }
            wsap_project_search_hit *hit = &ctx->hits[ctx->count++];
            hit->path = pdup;
            hit->line = line;
            hit->col = col;
            hit->offset = matches[i].start;
            hit->len = (uint32_t)(matches[i].end - matches[i].start);
            hit->preview = preview;
        }
    }

    free(matches);
    free(buf);
}

static void search_walk(project_search_ctx *ctx, const char *dir_path)
{
    if (ctx->count >= ctx->max_hits || (ctx->cancel && *ctx->cancel)) {
        return;
    }
    size_t saved_gi = ctx->gi.count;
    if (!ctx->opts.include_ignored) {
        gitignore_load_dir(&ctx->gi, dir_path, ctx->root_len);
    }

    DIR *dir = opendir(dir_path);
    if (!dir) {
        while (ctx->gi.count > saved_gi) {
            free(ctx->gi.rules[--ctx->gi.count].pattern);
        }
        return;
    }

    struct dirent *ent = NULL;
    while ((ent = readdir(dir)) != NULL) {
        if (ctx->count >= ctx->max_hits || (ctx->cancel && *ctx->cancel)) {
            break;
        }
        const char *name = ent->d_name;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0 ||
            strcmp(name, ".git") == 0) {
            continue;
        }
        size_t full_len = strlen(dir_path) + 1u + strlen(name) + 1u;
        char *full = malloc(full_len);
        if (!full) {
            break;
        }
        snprintf(full, full_len, "%s/%s", dir_path, name);
        struct stat st;
        if (lstat(full, &st) != 0) {
            free(full);
            continue;
        }
        bool is_dir = S_ISDIR(st.st_mode);
        bool is_reg = S_ISREG(st.st_mode);
        if (!is_dir && !is_reg) {
            free(full);
            continue;
        }
        const char *rel = full + ctx->root_len;
        if (*rel == '/') {
            rel++;
        }
        if (!ctx->opts.include_ignored &&
            gitignore_is_ignored(&ctx->gi, rel, name, is_dir)) {
            free(full);
            continue;
        }
        if (is_dir) {
            search_walk(ctx, full);
        } else {
            search_one_file(ctx, full, (size_t)st.st_size);
        }
        free(full);
    }

    closedir(dir);
    while (ctx->gi.count > saved_gi) {
        free(ctx->gi.rules[--ctx->gi.count].pattern);
    }
}

bool wsap_search_project(const char *root_dir,
                         const char *query,
                         const wsap_search_options *opts,
                         size_t max_hits,
                         const volatile bool *cancel,
                         wsap_project_search_hit **out_hits,
                         size_t *out_count,
                         char *err_buf,
                         size_t err_buf_size)
{
    if (!out_hits || !out_count) {
        set_err(err_buf, err_buf_size, "null output parameter");
        return false;
    }
    *out_hits = NULL;
    *out_count = 0u;
    if (!root_dir || !root_dir[0] || !query || !query[0]) {
        return true;
    }
    project_search_ctx ctx;
    memset(&ctx, 0, sizeof(ctx));
    char *root = dup_str(root_dir);
    if (!root) {
        set_err(err_buf, err_buf_size, "out of memory");
        return false;
    }
    size_t rlen = strlen(root);
    while (rlen > 1u && root[rlen - 1u] == '/') {
        root[--rlen] = '\0';
    }
    ctx.root = root;
    ctx.root_len = rlen;
    ctx.query = query;
    ctx.opts = normalize_opts(opts);
    ctx.max_hits = max_hits == 0u ? WSAP_SEARCH_DEFAULT_MAX_HITS : max_hits;
    ctx.cancel = cancel;

#ifdef WSAP_HAS_PCRE2
    if (ctx.opts.regex) {
        ctx.re = compile_pattern(query, &ctx.opts, err_buf, err_buf_size);
        if (!ctx.re) {
            free(root);
            return false;
        }
    }
#endif

    search_walk(&ctx, root);

#ifdef WSAP_HAS_PCRE2
    pcre2_code_free(ctx.re);
#endif
    gitignore_free(&ctx.gi);
    free(root);
    *out_hits = ctx.hits;
    *out_count = ctx.count;
    return true;
}

void wsap_search_project_hits_free(wsap_project_search_hit *hits, size_t count)
{
    if (!hits) {
        return;
    }
    for (size_t i = 0u; i < count; i++) {
        free(hits[i].path);
        free(hits[i].preview);
    }
    free(hits);
}

struct wsap_search_job {
    pthread_t thread;
    bool thread_started;
    pthread_mutex_t mu;
    bool mu_ready;
    volatile bool cancel;
    bool done;

    char **roots;
    size_t root_count;
    char *query;
    wsap_search_options opts;
    size_t max_hits;
    uint64_t generation;

    bool ok;
    bool truncated;
    wsap_project_search_hit *hits;
    size_t count;
    char error[160];
};

static void search_job_free_inputs(wsap_search_job *job)
{
    if (job->roots) {
        for (size_t i = 0u; i < job->root_count; i++) {
            free(job->roots[i]);
        }
        free(job->roots);
        job->roots = NULL;
        job->root_count = 0u;
    }
    free(job->query);
    job->query = NULL;
}

static void *search_job_worker(void *arg)
{
    wsap_search_job *job = arg;
    wsap_project_search_hit *merged = NULL;
    size_t total = 0u;
    bool truncated = false;
    bool ok = true;
    char err[160] = { 0 };
    size_t limit = job->max_hits;

    for (size_t r = 0u; r < job->root_count; r++) {
        if (job->cancel || total > limit) {
            break;
        }
        size_t rem = (limit - total) + 1u;
        wsap_project_search_hit *hits = NULL;
        size_t count = 0u;
        char rerr[160] = { 0 };
        if (!wsap_search_project(job->roots[r], job->query, &job->opts,
                                 rem, &job->cancel, &hits, &count,
                                 rerr, sizeof(rerr))) {
            if (!err[0] && rerr[0]) {
                snprintf(err, sizeof(err), "%s", rerr);
            }
            if (job->opts.regex && rerr[0]) {
                ok = false;
                break;
            }
            continue;
        }
        if (count == 0u) {
            continue;
        }
        if (total + count > limit) {
            size_t keep = limit > total ? limit - total : 0u;
            truncated = true;
            for (size_t k = keep; k < count; k++) {
                free(hits[k].path);
                free(hits[k].preview);
            }
            count = keep;
        }
        if (count > 0u) {
            wsap_project_search_hit *nm = realloc(merged, (total + count) * sizeof(*nm));
            if (!nm) {
                wsap_search_project_hits_free(hits, count);
                if (!err[0]) {
                    snprintf(err, sizeof(err), "out of memory");
                }
                ok = false;
                break;
            }
            merged = nm;
            memcpy(merged + total, hits, count * sizeof(*hits));
            total += count;
        }
        free(hits);
        if (truncated) {
            break;
        }
    }

    pthread_mutex_lock(&job->mu);
    job->ok = ok;
    job->truncated = truncated;
    job->hits = merged;
    job->count = total;
    snprintf(job->error, sizeof(job->error), "%s", err);
    job->done = true;
    pthread_mutex_unlock(&job->mu);
    return NULL;
}

wsap_search_job *wsap_search_job_start(const char *const *root_dirs,
                                       size_t root_count,
                                       const char *query,
                                       const wsap_search_options *opts,
                                       size_t max_hits,
                                       uint64_t generation)
{
    if (!query || !query[0] || !root_dirs || root_count == 0u) {
        return NULL;
    }
    wsap_search_job *job = calloc(1u, sizeof(*job));
    if (!job) {
        return NULL;
    }
    if (pthread_mutex_init(&job->mu, NULL) != 0) {
        free(job);
        return NULL;
    }
    job->mu_ready = true;
    job->roots = calloc(root_count, sizeof(*job->roots));
    job->query = dup_str(query);
    if (!job->roots || !job->query) {
        search_job_free_inputs(job);
        pthread_mutex_destroy(&job->mu);
        free(job);
        return NULL;
    }
    for (size_t i = 0u; i < root_count; i++) {
        if (!root_dirs[i] || !root_dirs[i][0]) {
            continue;
        }
        job->roots[job->root_count] = dup_str(root_dirs[i]);
        if (!job->roots[job->root_count]) {
            search_job_free_inputs(job);
            pthread_mutex_destroy(&job->mu);
            free(job);
            return NULL;
        }
        job->root_count++;
    }
    if (job->root_count == 0u) {
        search_job_free_inputs(job);
        pthread_mutex_destroy(&job->mu);
        free(job);
        return NULL;
    }
    job->opts = normalize_opts(opts);
    job->max_hits = max_hits == 0u ? WSAP_SEARCH_DEFAULT_MAX_HITS : max_hits;
    if (job->max_hits >= SIZE_MAX) {
        job->max_hits = WSAP_SEARCH_DEFAULT_MAX_HITS;
    }
    job->generation = generation;
    if (pthread_create(&job->thread, NULL, search_job_worker, job) != 0) {
        search_job_free_inputs(job);
        pthread_mutex_destroy(&job->mu);
        free(job);
        return NULL;
    }
    job->thread_started = true;
    return job;
}

void wsap_search_job_cancel(wsap_search_job *job)
{
    if (!job) {
        return;
    }
    /* The worker polls this flag without the mutex, so storing it is lock-free. */
    job->cancel = true;
}

bool wsap_search_job_is_done(const wsap_search_job *job)
{
    if (!job) {
        return false;
    }
    wsap_search_job *mj = (wsap_search_job *)job;
    pthread_mutex_lock(&mj->mu);
    bool done = mj->done;
    pthread_mutex_unlock(&mj->mu);
    return done;
}

uint64_t wsap_search_job_generation(const wsap_search_job *job)
{
    return job ? job->generation : 0u;
}

bool wsap_search_job_finish(wsap_search_job *job,
                            wsap_search_job_result *out_result)
{
    if (!job || !out_result) {
        return false;
    }
    memset(out_result, 0, sizeof(*out_result));
    if (job->thread_started) {
        (void)pthread_join(job->thread, NULL);
        job->thread_started = false;
    }
    out_result->ok = job->ok;
    out_result->cancelled = job->cancel;
    out_result->truncated = job->truncated;
    out_result->generation = job->generation;
    out_result->hits = job->hits;
    out_result->count = job->count;
    snprintf(out_result->error, sizeof(out_result->error), "%s", job->error);
    job->hits = NULL;
    job->count = 0u;
    search_job_free_inputs(job);
    if (job->mu_ready) {
        pthread_mutex_destroy(&job->mu);
    }
    free(job);
    return true;
}

void wsap_search_job_destroy(wsap_search_job *job)
{
    if (!job) {
        return;
    }
    wsap_search_job_cancel(job);
    if (job->thread_started) {
        (void)pthread_join(job->thread, NULL);
        job->thread_started = false;
    }
    wsap_search_project_hits_free(job->hits, job->count);
    search_job_free_inputs(job);
    if (job->mu_ready) {
        pthread_mutex_destroy(&job->mu);
    }
    free(job);
}

/* ---------- Fuzzy matcher ---------- */

static bool is_sep_char(unsigned char c)
{
    return c == '/' || c == '\\' || c == '_' || c == '-' || c == '.' || c == ' ';
}

static int char_match_bonus(const char *cand, size_t ci, char qc)
{
    unsigned char cc = (unsigned char)cand[ci];
    int bonus = (cand[ci] == qc) ? 3 : 0;
    if (ci == 0u) {
        bonus += 20;
    } else {
        unsigned char prev = (unsigned char)cand[ci - 1u];
        if (prev == '/' || prev == '\\') {
            bonus += 22;
        } else if (is_sep_char(prev)) {
            bonus += 15;
        } else if (islower(prev) && isupper(cc)) {
            bonus += 15;
        }
    }
    return bonus;
}

int wsap_fuzzy_score(const char *query,
                     const char *candidate,
                     uint32_t *positions,
                     size_t max_pos,
                     size_t *out_pos_count)
{
    if (out_pos_count) {
        *out_pos_count = 0u;
    }
    if (!query || !candidate) {
        return -1;
    }
    size_t qlen = strlen(query);
    size_t clen = strlen(candidate);
    if (qlen == 0u) {
        return 0;
    }
    if (qlen > clen) {
        return -1;
    }

    if (qlen <= 64u && clen <= 512u) {
        const int NEG_INF = -1000000;
        size_t cells = qlen * clen;
        int *dp = malloc(cells * sizeof(int));
        int *best = malloc(cells * sizeof(int));
        int *parent = malloc(cells * sizeof(int));
        if (!dp || !best || !parent) {
            free(dp);
            free(best);
            free(parent);
            goto greedy;
        }
        for (size_t i = 0u; i < qlen; i++) {
            unsigned char ql = (unsigned char)tolower((unsigned char)query[i]);
            for (size_t j = 0u; j < clen; j++) {
                size_t idx = i * clen + j;
                unsigned char cl = (unsigned char)tolower((unsigned char)candidate[j]);
                dp[idx] = NEG_INF;
                parent[idx] = -1;
                if (ql == cl) {
                    int b = char_match_bonus(candidate, j, query[i]);
                    if (i == 0u) {
                        dp[idx] = b - (int)(j * 2u);
                    } else if (j > 0u) {
                        size_t prev_idx = (i - 1u) * clen + (j - 1u);
                        int consec = dp[prev_idx] > NEG_INF ? dp[prev_idx] + 12 + b : NEG_INF;
                        int skip = best[prev_idx] > NEG_INF ? best[prev_idx] + b : NEG_INF;
                        if (consec >= skip) {
                            dp[idx] = consec;
                            parent[idx] = (int)(j - 1u);
                        } else {
                            /* Track the exact prior column yielding best[prev_idx]. */
                            int best_col = -1;
                            int best_val = NEG_INF;
                            for (size_t k = 0u; k < j; k++) {
                                int v = dp[(i - 1u) * clen + k];
                                if (v > NEG_INF) {
                                    int pen = (int)(j - k - 1u);
                                    if (v - pen > best_val) {
                                        best_val = v - pen;
                                        best_col = (int)k;
                                    }
                                }
                            }
                            if (best_col >= 0) {
                                dp[idx] = best_val + b;
                                parent[idx] = best_col;
                            }
                        }
                    }
                }
                if (j == 0u) {
                    best[idx] = dp[idx];
                } else {
                    int carry = best[idx - 1u] > NEG_INF ? best[idx - 1u] - 1 : NEG_INF;
                    best[idx] = dp[idx] > carry ? dp[idx] : carry;
                }
            }
        }
        int best_score = NEG_INF;
        int end_col = -1;
        size_t last_row = (qlen - 1u) * clen;
        for (size_t j = 0u; j < clen; j++) {
            if (dp[last_row + j] > best_score) {
                best_score = dp[last_row + j];
                end_col = (int)j;
            }
        }
        if (end_col < 0 || best_score <= NEG_INF / 2) {
            free(dp);
            free(best);
            free(parent);
            return -1;
        }
        uint32_t tmp_pos[64];
        int col = end_col;
        for (size_t i = qlen; i > 0u; i--) {
            tmp_pos[i - 1u] = (uint32_t)col;
            col = parent[(i - 1u) * clen + (size_t)col];
        }
        size_t stored = qlen < max_pos ? qlen : max_pos;
        if (positions) {
            for (size_t i = 0u; i < stored; i++) {
                positions[i] = tmp_pos[i];
            }
        }
        if (out_pos_count) {
            *out_pos_count = stored;
        }
        free(dp);
        free(best);
        free(parent);
        int final_score = best_score - (int)(clen / 4u);
        return final_score < 0 ? 0 : final_score;
    }

greedy: {
    size_t qi = 0u;
    size_t stored = 0u;
    int score = 0;
    size_t prev = 0u;
    bool have_prev = false;
    for (size_t ci = 0u; ci < clen && qi < qlen; ci++) {
        if (tolower((unsigned char)candidate[ci]) == tolower((unsigned char)query[qi])) {
            score += char_match_bonus(candidate, ci, query[qi]);
            if (have_prev) {
                score += (ci == prev + 1u) ? 12 : -(int)(ci - prev - 1u);
            } else {
                score -= (int)(ci * 2u);
            }
            if (positions && stored < max_pos) {
                positions[stored] = (uint32_t)ci;
            }
            if (stored < max_pos) {
                stored++;
            }
            prev = ci;
            have_prev = true;
            qi++;
        }
    }
    if (qi < qlen) {
        return -1;
    }
    if (out_pos_count) {
        *out_pos_count = stored;
    }
    score -= (int)(clen / 4u);
    return score < 0 ? 0 : score;
}
}
