#ifndef EDITOR_LITERAL_H
#define EDITOR_LITERAL_H

#include "editor/text.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#ifdef __SSE2__
#include <emmintrin.h>
#endif

/* Borrow a long consecutive run, or gather enough bytes for a complete
 * match across pieces. The caller supplies at least twice the query size
 * and retains the last query length minus one bytes in the next window. */
static inline const char *editor_literal_window(const struct editor_text *text,
                                                size_t start, size_t end, size_t n,
                                                char *local, size_t cap, size_t *length)
{
    size_t left = end - start;
    const char *bytes = editor_text_span(text, start, length);
    if (*length >= left) {
        *length = left;
        return bytes;
    }
    if (*length >= n + 128) return bytes;
    size_t take = left < cap ? left : cap;
    *length = (size_t)editor_text_copy(text, start, take, local);
    return local;
}

/* A borrowed, nonempty byte pattern. Case folding changes ASCII letters only. */
struct editor_literal {
    const unsigned char *bytes;
    size_t length;
    unsigned char first;
    unsigned char last;
    bool fold_first;
    bool fold;
};

/* Leaves punctuation and all non-ASCII bytes unchanged. */
static inline unsigned char literal_lower(unsigned char c)
{
    return (unsigned)(c - 'A') < 26u ? c + 32u : c;
}

/* Compiles the first and last byte filters once per query. */
static inline struct editor_literal editor_literal_make(const char *bytes, size_t length,
                                                        bool sensitive)
{
    const unsigned char *p = (const unsigned char *)bytes;
    unsigned char first = sensitive ? p[0] : literal_lower(p[0]);
    return (struct editor_literal){
        .bytes = p, .length = length, .first = first,
        .last = sensitive ? p[length - 1] : literal_lower(p[length - 1]),
        .fold_first = !sensitive && (unsigned)(first - 'a') < 26u,
        .fold = !sensitive,
    };
}

/* Returns the first candidate byte in a bounded slice, or NULL. OR with
 * 0x20 matches both ASCII cases only when the target is a letter. */
static inline const char *literal_first(const struct editor_literal *q,
                                        const char *p, size_t n)
{
    if (!q->fold_first) return memchr(p, q->first, n);
#ifdef __SSE2__
    __m128i bit = _mm_set1_epi8(0x20);
    __m128i wanted = _mm_set1_epi8((char)q->first);
    while (n >= 16) {
        __m128i v = _mm_loadu_si128((const __m128i *)p);
        int mask = _mm_movemask_epi8(_mm_cmpeq_epi8(_mm_or_si128(v, bit), wanted));
        if (mask) return p + __builtin_ctz((unsigned)mask);
        p += 16;
        n -= 16;
    }
#else
    uint64_t wanted = q->first * UINT64_C(0x0101010101010101);
    while (n >= 8) {
        uint64_t v;
        memcpy(&v, p, sizeof(v));
        v = (v | UINT64_C(0x2020202020202020)) ^ wanted;
        if ((v - UINT64_C(0x0101010101010101)) & ~v & UINT64_C(0x8080808080808080)) break;
        p += 8;
        n -= 8;
    }
#endif
    for (size_t i = 0; i < n; ++i)
        if (((unsigned char)p[i] | 0x20u) == q->first) return p + i;
    return NULL;
}

/* Checks a candidate whose first byte matched and whose last byte is readable. */
static inline bool literal_tail(const struct editor_literal *q, const char *candidate)
{
    size_t last = q->length - 1;
    if (!last) return true;
    const unsigned char *p = (const unsigned char *)candidate;
    if (!q->fold)
        return p[last] == q->last && (last == 1 || !memcmp(p + 1, q->bytes + 1, last - 1));
    if (literal_lower(p[last]) != q->last) return false;
    for (size_t i = 1; i < last; ++i)
        if (literal_lower(p[i]) != literal_lower(q->bytes[i])) return false;
    return true;
}

/* Tests count possible starting positions. The slice must have another
 * pattern length minus one bytes after the last candidate. */
static inline const char *editor_literal_find(const struct editor_literal *q,
                                              const char *p, size_t count)
{
    const char *end = p + count;
    while (p < end) {
        p = literal_first(q, p, (size_t)(end - p));
        if (!p || literal_tail(q, p)) return p;
        ++p;
    }
    return NULL;
}

#endif
