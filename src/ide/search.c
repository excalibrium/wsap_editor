#define _POSIX_C_SOURCE 200809L

#include "ide/search.h"
#include "ide/glob_internal.h"
#include "editor/document.h"
#include "editor/file.h"

#include <dirent.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef WSAP_HAS_PCRE2
#define PCRE2_CODE_UNIT_WIDTH 8
#include <pcre2.h>
#endif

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

static const uint8_t ASCII_LOWER[256] = {
    0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F,
    0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17, 0x18, 0x19, 0x1A, 0x1B, 0x1C, 0x1D, 0x1E, 0x1F,
    0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2A, 0x2B, 0x2C, 0x2D, 0x2E, 0x2F,
    0x30, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E, 0x3F,
    0x40, 'a',  'b',  'c',  'd',  'e',  'f',  'g',  'h',  'i',  'j',  'k',  'l',  'm',  'n',  'o',
    'p',  'q',  'r',  's',  't',  'u',  'v',  'w',  'x',  'y',  'z',  0x5B, 0x5C, 0x5D, 0x5E, 0x5F,
    0x60, 'a',  'b',  'c',  'd',  'e',  'f',  'g',  'h',  'i',  'j',  'k',  'l',  'm',  'n',  'o',
    'p',  'q',  'r',  's',  't',  'u',  'v',  'w',  'x',  'y',  'z',  0x7B, 0x7C, 0x7D, 0x7E, 0x7F,
    0x80, 0x81, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89, 0x8A, 0x8B, 0x8C, 0x8D, 0x8E, 0x8F,
    0x90, 0x91, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9A, 0x9B, 0x9C, 0x9D, 0x9E, 0x9F,
    0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7, 0xA8, 0xA9, 0xAA, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF,
    0xB0, 0xB1, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7, 0xB8, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBE, 0xBF,
    0xC0, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7, 0xC8, 0xC9, 0xCA, 0xCB, 0xCC, 0xCD, 0xCE, 0xCF,
    0xD0, 0xD1, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD7, 0xD8, 0xD9, 0xDA, 0xDB, 0xDC, 0xDD, 0xDE, 0xDF,
    0xE0, 0xE1, 0xE2, 0xE3, 0xE4, 0xE5, 0xE6, 0xE7, 0xE8, 0xE9, 0xEA, 0xEB, 0xEC, 0xED, 0xEE, 0xEF,
    0xF0, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF8, 0xF9, 0xFA, 0xFB, 0xFC, 0xFD, 0xFE, 0xFF,
};

static const uint8_t IS_WORD_BYTE[256] = {
    ['0'] = 1u, ['1'] = 1u, ['2'] = 1u, ['3'] = 1u, ['4'] = 1u,
    ['5'] = 1u, ['6'] = 1u, ['7'] = 1u, ['8'] = 1u, ['9'] = 1u,
    ['A'] = 1u, ['B'] = 1u, ['C'] = 1u, ['D'] = 1u, ['E'] = 1u, ['F'] = 1u,
    ['G'] = 1u, ['H'] = 1u, ['I'] = 1u, ['J'] = 1u, ['K'] = 1u, ['L'] = 1u,
    ['M'] = 1u, ['N'] = 1u, ['O'] = 1u, ['P'] = 1u, ['Q'] = 1u, ['R'] = 1u,
    ['S'] = 1u, ['T'] = 1u, ['U'] = 1u, ['V'] = 1u, ['W'] = 1u, ['X'] = 1u,
    ['Y'] = 1u, ['Z'] = 1u, ['_'] = 1u,
    ['a'] = 1u, ['b'] = 1u, ['c'] = 1u, ['d'] = 1u, ['e'] = 1u, ['f'] = 1u,
    ['g'] = 1u, ['h'] = 1u, ['i'] = 1u, ['j'] = 1u, ['k'] = 1u, ['l'] = 1u,
    ['m'] = 1u, ['n'] = 1u, ['o'] = 1u, ['p'] = 1u, ['q'] = 1u, ['r'] = 1u,
    ['s'] = 1u, ['t'] = 1u, ['u'] = 1u, ['v'] = 1u, ['w'] = 1u, ['x'] = 1u,
    ['y'] = 1u, ['z'] = 1u,
};

static const uint8_t PREV_SEP_BONUS[256] = {
    ['/'] = 22u,
    ['\\'] = 22u,
    ['_'] = 15u,
    ['-'] = 15u,
    ['.'] = 15u,
    [' '] = 15u,
};

static inline bool is_word_byte(unsigned char c)
{
    /* Keep UTF-8 identifier boundaries consistent with Vim word motions. */
    return c >= 0x80u || IS_WORD_BYTE[c] != 0u;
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

static inline bool bytes_equal_ci_mid(const uint8_t *a,
                                      const uint8_t *qlo,
                                      const char *query,
                                      size_t qlen)
{
    if (qlen <= 256u) {
        for (size_t i = 1u; i + 1u < qlen; i++) {
            if (ASCII_LOWER[a[i]] != qlo[i]) {
                return false;
            }
        }
        return true;
    }
    for (size_t i = 1u; i + 1u < qlen; i++) {
        if (ASCII_LOWER[a[i]] != ASCII_LOWER[(uint8_t)query[i]]) {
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
                           size_t max_matches,
                           wsap_search_match **out_matches,
                           size_t *out_count)
{
    size_t qlen = strlen(query);
    if (qlen == 0u || from_offset > text_len || qlen > text_len - from_offset) {
        *out_matches = NULL;
        *out_count = 0u;
        return true;
    }
    wsap_search_match *matches = NULL;
    size_t count = 0u;
    size_t cap = 0u;
    size_t limit = text_len - qlen;
    size_t pos = from_offset;

    if (opts->case_sensitive) {
        unsigned char first = (unsigned char)query[0];
        unsigned char last = (unsigned char)query[qlen - 1u];
        while (pos <= limit) {
            const char *hit = memchr(text + pos, first, (limit - pos) + 1u);
            if (!hit) {
                break;
            }
            pos = (size_t)(hit - text);
            bool eq = (qlen == 1u) ||
                      ((unsigned char)text[pos + qlen - 1u] == last &&
                       (qlen == 2u || memcmp(text + pos + 1u, query + 1u, qlen - 2u) == 0));
            if (eq && (!opts->whole_word || check_whole_word(text, text_len, pos, pos + qlen))) {
                if (!push_match(&matches, &count, &cap, (uint64_t)pos,
                                (uint64_t)(pos + qlen))) {
                    free(matches);
                    return false;
                }
                if (count == max_matches) {
                    break;
                }
                pos += qlen;
                continue;
            }
            pos++;
        }
    } else {
        uint8_t first_lo = ASCII_LOWER[(uint8_t)query[0]];
        uint8_t first_hi = ((unsigned)(first_lo - 'a') < 26u)
                           ? (uint8_t)(first_lo - 32u)
                           : first_lo;
        uint8_t last_lo = ASCII_LOWER[(uint8_t)query[qlen - 1u]];
        uint8_t qlo[256];
        if (qlen > 2u && qlen <= sizeof(qlo)) {
            for (size_t i = 1u; i + 1u < qlen; i++) {
                qlo[i] = ASCII_LOWER[(uint8_t)query[i]];
            }
        }
        const uint8_t *utext = (const uint8_t *)text;
        if (first_lo == first_hi) {
            while (pos <= limit) {
                const char *hit = memchr(text + pos, first_lo, (limit - pos) + 1u);
                if (!hit) {
                    break;
                }
                pos = (size_t)(hit - text);
                bool eq = (qlen == 1u) ||
                          (ASCII_LOWER[utext[pos + qlen - 1u]] == last_lo &&
                           (qlen == 2u || bytes_equal_ci_mid(utext + pos, qlo, query, qlen)));
                if (eq && (!opts->whole_word || check_whole_word(text, text_len, pos, pos + qlen))) {
                    if (!push_match(&matches, &count, &cap, (uint64_t)pos,
                                    (uint64_t)(pos + qlen))) {
                        free(matches);
                        return false;
                    }
                    if (count == max_matches) {
                        break;
                    }
                    pos += qlen;
                    continue;
                }
                pos++;
            }
        } else {
            uint64_t lo_mask = (uint64_t)first_lo * 0x0101010101010101ULL;
            while (pos <= limit) {
                while (pos + 8u <= limit + 1u) {
                    uint64_t word;
                    memcpy(&word, utext + pos, sizeof(word));
                    uint64_t v = (word | 0x2020202020202020ULL) ^ lo_mask;
                    if (((v - 0x0101010101010101ULL) & ~v & 0x8080808080808080ULL) != 0u) {
                        break;
                    }
                    pos += 8u;
                }
                while (pos <= limit && (utext[pos] | 0x20u) != first_lo) {
                    pos++;
                }
                if (pos > limit) {
                    break;
                }
                bool eq = (qlen == 1u) ||
                          (ASCII_LOWER[utext[pos + qlen - 1u]] == last_lo &&
                           (qlen == 2u || bytes_equal_ci_mid(utext + pos, qlo, query, qlen)));
                if (eq && (!opts->whole_word || check_whole_word(text, text_len, pos, pos + qlen))) {
                    if (!push_match(&matches, &count, &cap, (uint64_t)pos,
                                    (uint64_t)(pos + qlen))) {
                        free(matches);
                        return false;
                    }
                    if (count == max_matches) {
                        break;
                    }
                    pos += qlen;
                    continue;
                }
                pos++;
            }
        }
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
                              size_t max_matches,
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
            if (count == max_matches) {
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
        bool ok = search_with_pcre2(re, text, text_len, &o, 0u, SIZE_MAX,
                                    out_matches, out_count);
        pcre2_code_free(re);
        if (!ok) {
            set_err(err_buf, err_buf_size, "regex search failed");
        }
        return ok;
    }
#endif
    bool ok = search_literal(text, text_len, query, &o, 0u, SIZE_MAX,
                             out_matches, out_count);
    if (!ok) {
        set_err(err_buf, err_buf_size, "out of memory");
    }
    return ok;
}

static bool buf_append(char **buf, size_t *len, size_t *cap, const char *src, size_t n)
{
    if (*len >= SIZE_MAX - 1u || n > SIZE_MAX - 1u - *len) {
        return false;
    }
    size_t need = *len + n + 1u;
    if (need > *cap) {
        size_t ncap = *cap ? *cap : 128u;
        while (ncap < need) {
            ncap = (ncap > SIZE_MAX / 2u) ? need : (ncap * 2u);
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
        if (!search_with_pcre2(re, text, text_len, &o, from_offset, 1u, &m, &mc)) {
            pcre2_code_free(re);
            set_err(err_buf, err_buf_size, "regex search failed");
            return NULL;
        }
    } else
#endif
    {
        if (!search_literal(text, text_len, query, &o, from_offset, 1u, &m, &mc)) {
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
        size_t tail = text_len - e;
        if (s >= SIZE_MAX - 1u || rep_len > SIZE_MAX - 1u - s ||
            tail > SIZE_MAX - 1u - (s + rep_len)) {
            free(rep_slice);
            set_err(err_buf, err_buf_size, "out of memory");
            return NULL;
        }
        size_t total = s + rep_len + tail;
        char *out = malloc(total + 1u);
        if (!out) {
            free(rep_slice);
            set_err(err_buf, err_buf_size, "out of memory");
            return NULL;
        }
        if (s > 0u) memcpy(out, text, s);
        if (rep_len > 0u) memcpy(out + s, rep_slice, rep_len);
        if (tail > 0u) memcpy(out + s + rep_len, text + e, tail);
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
    size_t tail = text_len - e;
    if (s >= SIZE_MAX - 1u || rlen > SIZE_MAX - 1u - s ||
        tail > SIZE_MAX - 1u - (s + rlen)) {
        set_err(err_buf, err_buf_size, "out of memory");
        return NULL;
    }
    size_t total = s + rlen + tail;
    char *out = malloc(total + 1u);
    if (!out) {
        set_err(err_buf, err_buf_size, "out of memory");
        return NULL;
    }
    if (s > 0u) memcpy(out, text, s);
    if (rlen > 0u) memcpy(out + s, replacement, rlen);
    if (tail > 0u) memcpy(out + s + rlen, text + e, tail);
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
        if (!search_with_pcre2(re, text, text_len, &o, 0u, SIZE_MAX, &matches, &mc)) {
            pcre2_code_free(re);
            set_err(err_buf, err_buf_size, "regex search failed");
            return NULL;
        }
    } else
#endif
    {
        if (!search_literal(text, text_len, query, &o, 0u, SIZE_MAX, &matches, &mc)) {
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
    return wsap_ide_gitignore_glob(pat, str);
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

typedef struct search_snapshot {
    uint64_t device, inode;
    char *text;
    size_t length;
} search_snapshot;

typedef struct project_search_ctx {
    const char *root;
    size_t root_len;
    const char *query;
    wsap_search_options opts;
    size_t max_hits;
    const search_snapshot *snapshots;
    size_t snapshot_count;
    const _Atomic bool *cancel_atomic;
    const volatile bool *cancel;
#ifdef WSAP_HAS_PCRE2
    pcre2_code *re;
#endif
    gitignore_stack gi;
    wsap_project_search_hit *hits;
    size_t count;
    size_t cap;
} project_search_ctx;

typedef struct line_cursor {
    size_t offset;
    uint32_t line;
    size_t line_start;
} line_cursor;

static inline bool search_cancelled(const project_search_ctx *ctx)
{
    if (ctx->cancel_atomic) {
        return atomic_load_explicit(ctx->cancel_atomic, memory_order_relaxed);
    }
    return ctx->cancel && *ctx->cancel;
}

static char *extract_preview(const char *data, size_t len, size_t offset,
                             line_cursor *cursor,
                             uint32_t *out_line, uint32_t *out_col)
{
    if (offset < cursor->offset) {
        cursor->offset = 0u;
        cursor->line = 1u;
        cursor->line_start = 0u;
    }
    size_t p = cursor->offset;
    while (p < offset) {
        const char *nl = memchr(data + p, '\n', offset - p);
        if (!nl) {
            break;
        }
        cursor->line++;
        p = (size_t)(nl - data) + 1u;
        cursor->line_start = p;
    }
    cursor->offset = offset;

    uint32_t line = cursor->line;
    size_t line_start = cursor->line_start;
    size_t line_end = offset;
    /* A longer suffix cannot change the preview window, even on a minified line. */
    size_t limit = len - offset > WSAP_SEARCH_PREVIEW_MAX
                   ? offset + WSAP_SEARCH_PREVIEW_MAX : len;
    while (line_end < limit && data[line_end] != '\n' && data[line_end] != '\r') {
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

static void search_text(project_search_ctx *ctx, const char *path, const char *buf, size_t got)
{
    if (!got || got > WSAP_SEARCH_MAX_FILE_BYTES) return;
    wsap_search_match *matches = NULL;
    size_t mc = 0u;
    size_t remaining = ctx->max_hits - ctx->count;
    bool ok = false;
#ifdef WSAP_HAS_PCRE2
    if (ctx->re) {
        ok = search_with_pcre2(ctx->re, buf, got, &ctx->opts, 0u, remaining, &matches, &mc);
    } else
#endif
    {
        ok = search_literal(buf, got, ctx->query, &ctx->opts, 0u, remaining, &matches, &mc);
    }

    if (ok && mc) {
        uint64_t content_hash = editor_file_hash(buf, got);
        line_cursor lcur = { .offset = 0u, .line = 1u, .line_start = 0u };
        for (size_t i = 0u; i < mc && ctx->count < ctx->max_hits; i++) {
            if (search_cancelled(ctx)) {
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
            char *preview = extract_preview(buf, got, (size_t)matches[i].start, &lcur,
                                            &line, &col);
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
            hit->content_hash = content_hash;
        }
    }

    free(matches);
}

static void search_one_file(project_search_ctx *ctx, const char *path, const struct stat *st)
{
    if (ctx->count >= ctx->max_hits || search_cancelled(ctx)) return;
    for (size_t i = 0; i < ctx->snapshot_count; ++i) {
        const search_snapshot *s = &ctx->snapshots[i];
        if (s->inode == (uint64_t)st->st_ino && s->device == (uint64_t)st->st_dev) {
            search_text(ctx, path, s->text, s->length);
            return;
        }
    }
    if (st->st_size <= 0 || (uint64_t)st->st_size > WSAP_SEARCH_MAX_FILE_BYTES) return;
    FILE *fp = fopen(path, "rb");
    if (!fp) return;
    size_t size = (size_t)st->st_size;
    size_t probe = size < WSAP_SEARCH_BINARY_PROBE_BYTES ? size : WSAP_SEARCH_BINARY_PROBE_BYTES;
    char *buf = malloc(size + 1);
    if (buf && fread(buf, 1, probe, fp) == probe && !memchr(buf, '\0', probe) &&
        fread(buf + probe, 1, size - probe, fp) == size - probe) {
        buf[size] = '\0';
        search_text(ctx, path, buf, size);
    }
    free(buf);
    fclose(fp);
}

static void search_walk(project_search_ctx *ctx, const char *dir_path)
{
    if (ctx->count >= ctx->max_hits || search_cancelled(ctx)) {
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
        if (ctx->count >= ctx->max_hits || search_cancelled(ctx)) {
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
            search_one_file(ctx, full, &st);
        }
        free(full);
    }

    closedir(dir);
    while (ctx->gi.count > saved_gi) {
        free(ctx->gi.rules[--ctx->gi.count].pattern);
    }
}

static bool search_project_impl(const char *root_dir,
                                const char *query,
                                const wsap_search_options *opts,
                                size_t max_hits,
                                const search_snapshot *snapshots, size_t snapshot_count,
                                const _Atomic bool *cancel_atomic,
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
    ctx.snapshots = snapshots;
    ctx.snapshot_count = snapshot_count;
    ctx.cancel_atomic = cancel_atomic;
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
    return search_project_impl(root_dir, query, opts, max_hits, NULL, 0, NULL, cancel,
                               out_hits, out_count, err_buf, err_buf_size);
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
    _Atomic bool cancel;
    bool done;

    char **roots;
    size_t root_count;
    search_snapshot *snapshots;
    size_t snapshot_count;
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
    for (size_t i = 0; i < job->snapshot_count; ++i) free(job->snapshots[i].text);
    free(job->snapshots);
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
        if (atomic_load_explicit(&job->cancel, memory_order_relaxed) || total > limit) {
            break;
        }
        size_t rem = (limit - total) + 1u;
        wsap_project_search_hit *hits = NULL;
        size_t count = 0u;
        char rerr[160] = { 0 };
        if (!search_project_impl(job->roots[r], job->query, &job->opts,
                                 rem, job->snapshots, job->snapshot_count,
                                 &job->cancel, NULL, &hits, &count,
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
    return wsap_search_job_start_with_documents(root_dirs, root_count, query, opts, max_hits,
                                                generation, NULL, 0);
}

static bool snapshot_documents(wsap_search_job *job, const struct editor_document *const *docs,
                               size_t count)
{
    if (!count) return true;
    job->snapshots = calloc(count, sizeof(*job->snapshots));
    if (!job->snapshots) return false;
    for (size_t i = 0; i < count; ++i) {
        const struct editor_document *doc = docs[i];
        const char *path = doc ? editor_document_path(doc) : NULL;
        struct editor_file_state state;
        if (!path || !editor_file_state_get(path, &state)) continue;
        struct editor_encoding_info enc = editor_document_encoding(doc);
        if (!editor_document_modified(doc) && !enc.bom && enc.encoding == EDITOR_ENCODING_UTF8 &&
            !editor_document_disk_changed(doc)) continue;
        search_snapshot *s = &job->snapshots[job->snapshot_count++];
        s->device = state.device;
        s->inode = state.inode;
        const struct editor_text *text = editor_document_text(doc);
        if (editor_text_length(text) > WSAP_SEARCH_MAX_FILE_BYTES) continue;
        s->text = editor_text_dup(text, &s->length);
        if (!s->text) return false;
    }
    return true;
}

wsap_search_job *wsap_search_job_start_with_documents(
    const char *const *root_dirs, size_t root_count, const char *query,
    const wsap_search_options *opts, size_t max_hits, uint64_t generation,
    const struct editor_document *const *documents, size_t document_count)
{
    if (!query || !query[0] || !root_dirs || !root_count || (document_count && !documents))
        return NULL;
    wsap_search_job *job = calloc(1, sizeof(*job));
    if (!job) return NULL;
    if (pthread_mutex_init(&job->mu, NULL) != 0) {
        free(job);
        return NULL;
    }
    job->mu_ready = true;
    job->roots = calloc(root_count, sizeof(*job->roots));
    job->query = dup_str(query);
    if (!job->roots || !job->query) goto fail;
    for (size_t i = 0; i < root_count; ++i) {
        if (!root_dirs[i] || !root_dirs[i][0]) continue;
        char *root = dup_str(root_dirs[i]);
        if (!root) goto fail;
        job->roots[job->root_count++] = root;
    }
    if (!job->root_count || !snapshot_documents(job, documents, document_count)) goto fail;
    job->opts = normalize_opts(opts);
    job->max_hits = max_hits == 0u ? WSAP_SEARCH_DEFAULT_MAX_HITS : max_hits;
    if (job->max_hits >= SIZE_MAX) {
        job->max_hits = WSAP_SEARCH_DEFAULT_MAX_HITS;
    }
    job->generation = generation;
    job->thread_started = pthread_create(&job->thread, NULL, search_job_worker, job) == 0;
    if (!job->thread_started) search_job_worker(job);
    return job;
fail:
    wsap_search_job_destroy(job);
    return NULL;
}

void wsap_search_job_cancel(wsap_search_job *job)
{
    if (!job) {
        return;
    }
    /* The worker polls this flag without the mutex, so store atomically. */
    atomic_store_explicit(&job->cancel, true, memory_order_relaxed);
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
    out_result->cancelled = atomic_load_explicit(&job->cancel, memory_order_relaxed);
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

#define WSAP_FUZZY_MAX_Q 64u
#define WSAP_FUZZY_MAX_C 512u
#define WSAP_FUZZY_NEG_INF (-1000000)

static inline int char_match_bonus_fast(const char *cand, size_t ci, char qc)
{
    uint8_t cc = (uint8_t)cand[ci];
    int bonus = (cand[ci] == qc) ? 3 : 0;
    if (ci == 0u) {
        bonus += 20;
    } else {
        uint8_t prev = (uint8_t)cand[ci - 1u];
        uint8_t pb = PREV_SEP_BONUS[prev];
        if (pb != 0u) {
            bonus += (int)pb;
        } else if ((unsigned)(prev - 'a') < 26u && (unsigned)(cc - 'A') < 26u) {
            bonus += 15;
        }
    }
    return bonus;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
static int fuzzy_dp_with_positions(const char *query,
                                   size_t qlen,
                                   const uint8_t *qlo,
                                   const uint8_t *qmask,
                                   const char *candidate,
                                   size_t clen,
                                   const uint16_t *min_col,
                                   const uint16_t *max_col,
                                   const uint8_t *pos_bonus,
                                   int *dp,
                                   uint32_t *positions,
                                   size_t max_pos,
                                   size_t *out_pos_count)
{
    const uint8_t *cand_u8 = (const uint8_t *)candidate;
    size_t start = min_col[0];
    size_t end = max_col[qlen - 1u];
    size_t span = end - start + 1u;
    size_t parent_cells = (qlen - 1u) * span;

    int16_t parent_stack[8192];
    int16_t *parent = parent_stack;
    int16_t *parent_heap = NULL;
    if (parent_cells > (sizeof(parent_stack) / sizeof(parent_stack[0]))) {
        parent_heap = malloc(parent_cells * sizeof(*parent_heap));
        if (!parent_heap) {
            return -2;
        }
        parent = parent_heap;
    }

    size_t prev_min = min_col[0];
    size_t prev_max = max_col[0];

    for (size_t i = 1u; i < qlen; i++) {
        uint8_t ql = qlo[i];
        uint8_t qm = qmask[i];
        uint8_t qc = (uint8_t)query[i];
        size_t row_min = min_col[i];
        size_t row_max = max_col[i];
        int16_t *parent_row = parent + (i - 1u) * span;

        int run_best;
        int run_best_col;
        size_t end_warm = row_min - 1u;
        if (end_warm > prev_min) {
            size_t limit = end_warm <= prev_max + 1u ? end_warm : prev_max + 1u;
            run_best = dp[prev_min];
            run_best_col = (int)prev_min;
            for (size_t m = prev_min + 1u; m < limit; m++) {
                run_best--;
                int d = dp[m];
                if (d > run_best) {
                    run_best = d;
                    run_best_col = (int)m;
                }
            }
            if (end_warm > limit) {
                run_best -= (int)(end_warm - limit);
            }
        } else {
            run_best = WSAP_FUZZY_NEG_INF;
            run_best_col = -1;
        }

        int prev_d = dp[row_min - 1u];
        for (size_t j = row_min; j <= row_max; j++) {
            int next_prev_d = dp[j];
            run_best--;
            if (prev_d > run_best) {
                run_best = prev_d;
                run_best_col = (int)(j - 1u);
            }
            uint8_t cc = cand_u8[j];
            int cur_dp = WSAP_FUZZY_NEG_INF;
            if ((cc | qm) == ql) {
                int b = (int)pos_bonus[j] + (cc == qc ? 3 : 0);
                int c = prev_d + 12;
                if (c >= run_best) {
                    cur_dp = c + b;
                    parent_row[j - start] = (int16_t)(j - 1u);
                } else {
                    cur_dp = run_best + b;
                    parent_row[j - start] = (int16_t)run_best_col;
                }
            }
            dp[j] = cur_dp;
            prev_d = next_prev_d;
        }
        prev_min = row_min;
        prev_max = row_max;
    }

    int best_score = WSAP_FUZZY_NEG_INF;
    int end_col = -1;
    for (size_t j = prev_min; j <= prev_max; j++) {
        if (dp[j] > best_score) {
            best_score = dp[j];
            end_col = (int)j;
        }
    }

    int col = end_col;
    for (size_t i = qlen; i > 0u; i--) {
        if (i - 1u < max_pos) {
            positions[i - 1u] = (uint32_t)col;
        }
        if (i > 1u) {
            col = (int)parent[(i - 2u) * span + ((size_t)col - start)];
        }
    }
    free(parent_heap);

    if (out_pos_count) {
        *out_pos_count = qlen < max_pos ? qlen : max_pos;
    }
    int final_score = best_score - (int)(clen / 4u);
    return final_score < 0 ? 0 : final_score;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
static int fuzzy_score_matched(const char *query,
                               size_t qlen,
                               const char *candidate,
                               size_t first_match,
                               size_t matched_end,
                               uint32_t *positions,
                               size_t max_pos,
                               size_t *out_pos_count)
{
    const uint8_t *cand_u8 = (const uint8_t *)candidate;
    if (qlen > WSAP_FUZZY_MAX_Q || matched_end > WSAP_FUZZY_MAX_C) {
        goto greedy;
    }
    size_t clen = matched_end + strlen(candidate + matched_end);
    if (clen > WSAP_FUZZY_MAX_C) {
        goto greedy;
    }

    uint8_t q0_lo = ASCII_LOWER[(uint8_t)query[0]];
    uint8_t q0_mask = ((unsigned)(q0_lo - 'a') < 26u) ? 0x20u : 0x00u;

    /* Fast exact path for single-character queries (no DP needed). */
    if (qlen == 1u) {
        size_t j0 = first_match;
        char q0_raw = query[0];
        int best_score = char_match_bonus_fast(candidate, j0, q0_raw) - (int)(j0 * 2u);
        size_t end_col = j0;
        /* Max possible char_match_bonus for j > 0 is 22 + 3 = 25. */
        for (size_t j = j0 + 1u; j < clen && 25 - (int)(j * 2u) > best_score; j++) {
            if ((cand_u8[j] | q0_mask) == q0_lo) {
                int s = char_match_bonus_fast(candidate, j, q0_raw) - (int)(j * 2u);
                if (s > best_score) {
                    best_score = s;
                    end_col = j;
                }
            }
        }
        if (positions && max_pos > 0u) {
            positions[0] = (uint32_t)end_col;
        }
        if (out_pos_count) {
            *out_pos_count = max_pos > 0u ? 1u : 0u;
        }
        int final_score = best_score - (int)(clen / 4u);
        return final_score < 0 ? 0 : final_score;
    }

    /* Populate query tables and earliest match columns [min_col]. */
    uint8_t qlo[WSAP_FUZZY_MAX_Q];
    uint8_t qmask[WSAP_FUZZY_MAX_Q];
    uint16_t min_col[WSAP_FUZZY_MAX_Q];
    qlo[0] = q0_lo;
    qmask[0] = q0_mask;
    min_col[0] = (uint16_t)first_match;

    size_t fci = first_match + 1u;
    for (size_t qi = 1u; qi + 1u < qlen; qi++) {
        uint8_t lo = ASCII_LOWER[(uint8_t)query[qi]];
        uint8_t m = ((unsigned)(lo - 'a') < 26u) ? 0x20u : 0x00u;
        qlo[qi] = lo;
        qmask[qi] = m;
        while ((cand_u8[fci] | m) != lo) {
            fci++;
        }
        min_col[qi] = (uint16_t)fci;
        fci++;
    }
    uint8_t qlast = ASCII_LOWER[(uint8_t)query[qlen - 1u]];
    qlo[qlen - 1u] = qlast;
    qmask[qlen - 1u] = ((unsigned)(qlast - 'a') < 26u) ? 0x20u : 0x00u;
    min_col[qlen - 1u] = (uint16_t)(matched_end - 1u);

    /* Backward pass finds the latest viable match column for each query char,
     * tightening the DP band to [min_col[i] .. max_col[i]]. */
    uint16_t max_col[WSAP_FUZZY_MAX_Q];
    size_t ci = clen;
    for (size_t qi = qlen; qi > 0u; qi--) {
        uint8_t target = qlo[qi - 1u];
        uint8_t mask = qmask[qi - 1u];
        do {
            ci--;
        } while ((cand_u8[ci] | mask) != target);
        max_col[qi - 1u] = (uint16_t)ci;
    }

    size_t start = first_match;
    size_t end = max_col[qlen - 1u];

    /* Precompute position bonuses once for [start .. end]. */
    uint8_t pos_bonus[WSAP_FUZZY_MAX_C];
    size_t pb_i = start;
    if (pb_i == 0u) {
        pos_bonus[0] = 20u;
        pb_i = 1u;
    }
    for (; pb_i <= end; pb_i++) {
        uint8_t cc = cand_u8[pb_i];
        uint8_t prev = cand_u8[pb_i - 1u];
        pos_bonus[pb_i] = (uint8_t)(PREV_SEP_BONUS[prev] +
                                    ((((unsigned)(cc - 'A') < 26u) &
                                      ((unsigned)(prev - 'a') < 26u)) ? 15u : 0u));
    }

    /* Row 0 initialization into a single stack-allocated DP row. */
    int dp[WSAP_FUZZY_MAX_C];
    size_t row0_max = max_col[0];
    uint8_t q0_raw = (uint8_t)query[0];
    for (size_t j = start; j <= row0_max; j++) {
        uint8_t cc = cand_u8[j];
        if ((cc | q0_mask) == q0_lo) {
            dp[j] = (int)pos_bonus[j] + (cc == q0_raw ? 3 : 0) - (int)(j * 2u);
        } else {
            dp[j] = WSAP_FUZZY_NEG_INF;
        }
    }
    for (size_t j = row0_max + 1u; j <= end; j++) {
        dp[j] = WSAP_FUZZY_NEG_INF;
    }

    if (positions && max_pos > 0u) {
        int res = fuzzy_dp_with_positions(query, qlen, qlo, qmask, candidate, clen,
                                          min_col, max_col, pos_bonus, dp,
                                          positions, max_pos, out_pos_count);
        if (res != -2) {
            return res;
        }
        goto greedy;
    }

    /* Hot path (positions == NULL): single-row O(q * n) DP with zero heap
     * allocations and no parent matrix. */
    size_t prev_min = start;
    size_t prev_max = row0_max;
    for (size_t i = 1u; i < qlen; i++) {
        uint8_t ql = qlo[i];
        uint8_t qm = qmask[i];
        uint8_t qc = (uint8_t)query[i];
        size_t row_min = min_col[i];
        size_t row_max = max_col[i];

        int run_best;
        size_t end_warm = row_min - 1u;
        if (end_warm > prev_min) {
            size_t limit = end_warm <= prev_max + 1u ? end_warm : prev_max + 1u;
            run_best = dp[prev_min];
            for (size_t m = prev_min + 1u; m < limit; m++) {
                run_best--;
                int d = dp[m];
                if (d > run_best) {
                    run_best = d;
                }
            }
            if (end_warm > limit) {
                run_best -= (int)(end_warm - limit);
            }
        } else {
            run_best = WSAP_FUZZY_NEG_INF;
        }

        int prev_d = dp[row_min - 1u];
        for (size_t j = row_min; j <= row_max; j++) {
            int next_prev_d = dp[j];
            run_best--;
            if (prev_d > run_best) {
                run_best = prev_d;
            }
            uint8_t cc = cand_u8[j];
            int cur_dp = WSAP_FUZZY_NEG_INF;
            if ((cc | qm) == ql) {
                int b = (int)pos_bonus[j] + (cc == qc ? 3 : 0);
                int c = prev_d + 12;
                cur_dp = (c >= run_best ? c : run_best) + b;
            }
            dp[j] = cur_dp;
            prev_d = next_prev_d;
        }
        prev_min = row_min;
        prev_max = row_max;
    }

    int best_score = WSAP_FUZZY_NEG_INF;
    for (size_t j = prev_min; j <= prev_max; j++) {
        if (dp[j] > best_score) {
            best_score = dp[j];
        }
    }
    if (out_pos_count) {
        *out_pos_count = qlen < max_pos ? qlen : max_pos;
    }
    int final_score = best_score - (int)(clen / 4u);
    return final_score < 0 ? 0 : final_score;

greedy: {
    size_t qi = 0u;
    size_t stored = 0u;
    int64_t score = 0;
    size_t prev = 0u;
    bool have_prev = false;
    uint8_t target = ASCII_LOWER[(uint8_t)query[0]];
    uint8_t mask = ((unsigned)(target - 'a') < 26u) ? 0x20u : 0x00u;
    size_t gci = first_match;
    for (; candidate[gci] != '\0'; gci++) {
        uint8_t cc = (uint8_t)candidate[gci];
        if ((cc | mask) == target) {
            score += char_match_bonus_fast(candidate, gci, query[qi]);
            if (have_prev) {
                score += (gci == prev + 1u) ? 12 : -(int64_t)(gci - prev - 1u);
            } else {
                score -= (int64_t)gci * 2;
            }
            if (positions && stored < max_pos) {
                positions[stored] = (uint32_t)gci;
            }
            if (stored < max_pos) {
                stored++;
            }
            prev = gci;
            have_prev = true;
            qi++;
            if (query[qi] == '\0') {
                gci++;
                break;
            }
            target = ASCII_LOWER[(uint8_t)query[qi]];
            mask = ((unsigned)(target - 'a') < 26u) ? 0x20u : 0x00u;
        }
    }
    if (query[qi] != '\0') {
        return -1;
    }
    size_t clen_full = gci + strlen(candidate + gci);
    if (out_pos_count) {
        *out_pos_count = stored;
    }
    score -= (int64_t)(clen_full / 4u);
    if (score < 0) return 0;
    if (score > INT_MAX) return INT_MAX;
    return (int)score;
}
}

static inline const uint8_t *scan_char_ci(const uint8_t *cp, uint8_t target, uint8_t mask)
{
    for (;;) {
        uint8_t c0 = cp[0];
        if (c0 == '\0' || (c0 | mask) == target) {
            return c0 ? cp + 1 : NULL;
        }
        uint8_t c1 = cp[1];
        if (c1 == '\0' || (c1 | mask) == target) {
            return c1 ? cp + 2 : NULL;
        }
        uint8_t c2 = cp[2];
        if (c2 == '\0' || (c2 | mask) == target) {
            return c2 ? cp + 3 : NULL;
        }
        uint8_t c3 = cp[3];
        if (c3 == '\0' || (c3 | mask) == target) {
            return c3 ? cp + 4 : NULL;
        }
        cp += 4;
    }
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
    uint8_t qc = (uint8_t)query[0];
    if (qc == '\0') {
        return 0;
    }

    /* Zero-stack, register-only ASCII case-folded subsequence pre-check.
     * Rejects non-matches in nanoseconds without touching any DP state or
     * allocating stack buffers. */
    const uint8_t *cand_u8 = (const uint8_t *)candidate;
    uint8_t target = ASCII_LOWER[qc];
    uint8_t mask = ((unsigned)(target - 'a') < 26u) ? 0x20u : 0x00u;
    const uint8_t *cp = scan_char_ci(cand_u8, target, mask);
    if (!cp) {
        return -1;
    }
    size_t first_match = (size_t)(cp - cand_u8) - 1u;

    const uint8_t *qp = (const uint8_t *)query + 1;
    while ((qc = *qp) != '\0') {
        target = ASCII_LOWER[qc];
        mask = ((unsigned)(target - 'a') < 26u) ? 0x20u : 0x00u;
        cp = scan_char_ci(cp, target, mask);
        if (!cp) {
            return -1;
        }
        qp++;
    }

    return fuzzy_score_matched(query, (size_t)(qp - (const uint8_t *)query),
                               candidate, first_match, (size_t)(cp - cand_u8),
                               positions, max_pos, out_pos_count);
}
