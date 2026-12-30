#ifndef EDITOR_ARRAY_H
#define EDITOR_ARRAY_H

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

/* Returns a geometric capacity for at least need elements. Near the size
 * limit, request exactly need to avoid wrapping the next doubling. */
static inline size_t wsap_array_capacity(size_t cap, size_t need)
{
    if (!cap) cap = 32;
    while (cap < need) {
        if (cap > SIZE_MAX / 2) return need;
        cap *= 2;
    }
    return cap;
}

/* Grows a realloc-compatible array of nonzero-size elements. Leaves both
 * storage and capacity unchanged on overflow or allocation failure. */
static inline bool wsap_array_grow(void **storage, size_t *cap, size_t need, size_t size)
{
    if (!size) return false;
    if (need <= *cap) return true;
    size_t next = wsap_array_capacity(*cap, need);
    if (next > SIZE_MAX / size) {
        if (need > SIZE_MAX / size) return false;
        next = need;
    }
    void *p = realloc(*storage, next * size);
    if (!p) return false;
    *storage = p;
    *cap = next;
    return true;
}

#endif
