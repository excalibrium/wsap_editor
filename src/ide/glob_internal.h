#ifndef WSAP_IDE_GLOB_INTERNAL_H
#define WSAP_IDE_GLOB_INTERNAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum {
    WSAP_GLOB_TOK_LIT = 0,
    WSAP_GLOB_TOK_QMARK,
    WSAP_GLOB_TOK_STAR,
    WSAP_GLOB_TOK_DSTAR,
};

typedef struct wsap_glob_tok {
    uint8_t kind;
    char ch;
} wsap_glob_tok;

/* Matches a .gitignore glob pattern against str in polynomial time without
 * recursive backtracking. Single '*' and '?' do not cross '/'; '**' and '** /'
 * match any sequence including '/'. */
static inline bool wsap_ide_gitignore_glob(const char *pat, const char *str)
{
    if (!pat || !str) {
        return false;
    }

    /* Fast O(P + S) iterative path when the pattern contains no '**'. */
    if (!strstr(pat, "**")) {
        const char *p = pat;
        const char *s = str;
        const char *star_p = NULL;
        const char *star_s = NULL;
        while (*s) {
            if (*p == '*') {
                p++;
                star_p = p;
                star_s = s;
            } else if ((*p == '?' && *s != '/') || (*p != '\0' && *p == *s)) {
                p++;
                s++;
            } else if (star_p && *star_s != '/') {
                star_s++;
                s = star_s;
                p = star_p;
            } else {
                return false;
            }
        }
        while (*p == '*') {
            p++;
        }
        return *p == '\0';
    }

    /* Iterative O(P * S) NFA simulation for patterns containing '**'. */
    size_t plen = strlen(pat);
    wsap_glob_tok tok_stack[256];
    wsap_glob_tok *toks = tok_stack;
    wsap_glob_tok *tok_heap = NULL;
    if (plen > sizeof(tok_stack) / sizeof(tok_stack[0])) {
        tok_heap = malloc(plen * sizeof(*tok_heap));
        if (!tok_heap) {
            return false;
        }
        toks = tok_heap;
    }

    size_t m = 0u;
    const char *p = pat;
    while (*p) {
        if (p[0] == '*' && p[1] == '*') {
            while (*p == '*') {
                p++;
            }
            if (*p == '/') {
                p++;
            }
            if (m == 0u || toks[m - 1u].kind != WSAP_GLOB_TOK_DSTAR) {
                toks[m++] = (wsap_glob_tok){ .kind = WSAP_GLOB_TOK_DSTAR, .ch = 0 };
            }
        } else if (*p == '*') {
            p++;
            if (m == 0u || (toks[m - 1u].kind != WSAP_GLOB_TOK_STAR &&
                            toks[m - 1u].kind != WSAP_GLOB_TOK_DSTAR)) {
                toks[m++] = (wsap_glob_tok){ .kind = WSAP_GLOB_TOK_STAR, .ch = 0 };
            }
        } else if (*p == '?') {
            p++;
            toks[m++] = (wsap_glob_tok){ .kind = WSAP_GLOB_TOK_QMARK, .ch = 0 };
        } else {
            toks[m++] = (wsap_glob_tok){ .kind = WSAP_GLOB_TOK_LIT, .ch = *p++ };
        }
    }

    size_t states = m + 1u;
    uint8_t dp_stack[514];
    uint8_t *dp = dp_stack;
    uint8_t *dp_heap = NULL;
    if (states > sizeof(dp_stack) / 2u) {
        if (states > SIZE_MAX / 2u) {
            free(tok_heap);
            return false;
        }
        dp_heap = malloc(states * 2u);
        if (!dp_heap) {
            free(tok_heap);
            return false;
        }
        dp = dp_heap;
    }

    uint8_t *cur = dp;
    uint8_t *nxt = dp + states;
    memset(cur, 0, states);
    cur[0] = 1u;
    for (size_t j = 0u; j < m; j++) {
        if (cur[j] && (toks[j].kind == WSAP_GLOB_TOK_STAR ||
                       toks[j].kind == WSAP_GLOB_TOK_DSTAR)) {
            cur[j + 1u] = 1u;
        }
    }

    for (const char *s = str; *s; s++) {
        char c = *s;
        memset(nxt, 0, states);
        bool any = false;
        for (size_t j = 0u; j < m; j++) {
            if (!cur[j]) {
                continue;
            }
            uint8_t kind = toks[j].kind;
            if (kind == WSAP_GLOB_TOK_DSTAR) {
                nxt[j] = 1u;
                any = true;
            } else if (kind == WSAP_GLOB_TOK_STAR) {
                if (c != '/') {
                    nxt[j] = 1u;
                    any = true;
                }
            } else if (kind == WSAP_GLOB_TOK_QMARK) {
                if (c != '/') {
                    nxt[j + 1u] = 1u;
                    any = true;
                }
            } else if (c == toks[j].ch) {
                nxt[j + 1u] = 1u;
                any = true;
            }
        }
        if (!any) {
            free(dp_heap);
            free(tok_heap);
            return false;
        }
        for (size_t j = 0u; j < m; j++) {
            if (nxt[j] && (toks[j].kind == WSAP_GLOB_TOK_STAR ||
                           toks[j].kind == WSAP_GLOB_TOK_DSTAR)) {
                nxt[j + 1u] = 1u;
            }
        }
        uint8_t *tmp = cur;
        cur = nxt;
        nxt = tmp;
    }

    bool matched = cur[m] != 0u;
    free(dp_heap);
    free(tok_heap);
    return matched;
}

#endif /* WSAP_IDE_GLOB_INTERNAL_H */
