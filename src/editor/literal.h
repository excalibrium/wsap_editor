#ifndef EDITOR_LITERAL_H
#define EDITOR_LITERAL_H

#include "editor/text.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include "platform/bytes.h"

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
    if (n <= SIZE_MAX - 128 && *length >= n + 128) return bytes;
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
        p = wsap_find_first_byte(p, (size_t)(end - p), q->first, q->fold_first);
        if (!p || literal_tail(q, p)) return p;
        ++p;
    }
    return NULL;
}

#endif
