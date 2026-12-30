#ifdef NDEBUG
#undef NDEBUG
#endif

#include <assert.h>
#include <string.h>

#include "editor/array.h"

int main(void)
{
    size_t high = SIZE_MAX / 2 + 1;
    assert(wsap_array_capacity(high, high + 1) == high + 1);
    assert(wsap_array_capacity(0, SIZE_MAX) == SIZE_MAX);
    assert(wsap_array_capacity(64, 65) == 128);

    void *p = NULL;
    size_t cap = 0;
    assert(!wsap_array_grow(&p, &cap, 1, 0));
    assert(wsap_array_grow(&p, &cap, 4, sizeof(int)));
    size_t old = cap;
    memset(p, 42, cap * sizeof(int));
    assert(wsap_array_grow(&p, &cap, old + 1, sizeof(int)));
    assert(cap > old && ((unsigned char *)p)[old * sizeof(int) - 1] == 42);
    old = cap;
    void *saved = p;
    assert(!wsap_array_grow(&p, &cap, high, 2));
    assert(p == saved && cap == old);
    free(p);
    return 0;
}
