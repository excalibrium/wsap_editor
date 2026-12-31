#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#endif
#define _POSIX_C_SOURCE 200809L

#include "ide/symbol_index.h"

#ifdef _WIN32
#include <unistd.h>
#endif
#include <ctype.h>
#include <dirent.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "platform/clock.h"

#include "editor/syntax.h"
#include "ide/glob_internal.h"
#include "ide/search.h"

#define WSAP_SYM_PUBLISH_NS          (25ULL * 1000000ULL)
#define WSAP_SYM_MAX_NARROW_REFS     (1024u * 1024u)
#define WSAP_SYM_EMPTY_PROBE_LIMIT   64u
#define WSAP_SYM_MAX_DIRTY_PATHS     64u

/* Compact cached symbol stored contiguously inside sym_cache.syms. */
typedef struct sym_cached_symbol {
    uint64_t char_mask;
    uint32_t name_off;
    uint32_t line;
    uint32_t col;
    uint16_t name_len;
    uint8_t kind;
    uint8_t _pad;
} sym_cached_symbol;

/* Persistent per-file metadata and symbol slice owned by the worker thread. */
typedef struct sym_file {
    char *path;
    char *rel_path;
    uint64_t path_hash;
    uint64_t dev;
    uint64_t ino;
    int64_t mtime_sec;
    int64_t mtime_nsec;
    uint64_t size;
    uint64_t file_char_mask;
    uint64_t seen_walk_gen;
    uint32_t sym_start;
    uint32_t sym_count;
    uint32_t name_bytes;
    uint8_t lang;
    bool parsed;
} sym_file;

/* Index reference used for incremental query narrowing. */
typedef struct sym_match_ref {
    uint32_t file_idx;
    uint32_t sym_idx;
} sym_match_ref;

/* Compact top-K min-heap element referencing cached file & symbol by index. */
typedef struct sym_heap_item {
    uint32_t file_idx;
    uint32_t sym_idx;
    uint32_t line;
    uint32_t col;
    uint16_t name_len;
    uint8_t kind;
    int score;
} sym_heap_item;

/* Worker-owned persistent cache and reusable scratch buffers. */
typedef struct sym_cache {
    sym_file *files;
    size_t file_count;
    size_t file_cap;

    int32_t *ht_slots;
    size_t ht_cap;

    sym_cached_symbol *syms;
    size_t sym_count;
    size_t sym_cap;
    size_t dead_syms;

    char *name_arena;
    size_t name_used;
    size_t name_cap;
    size_t dead_name_bytes;

    uint64_t cached_roots_gen;
    uint64_t cached_files_gen;
    uint64_t walk_gen;
    uint64_t cache_rev;
    bool walk_complete;

    /* Reusable scratch buffers for zero per-file allocations during scans. */
    char *read_buf;
    size_t read_cap;
    struct wsap_symbol *sym_scratch;
    size_t sym_scratch_cap;
    sym_heap_item *heap;
    size_t heap_cap;

    /* Incremental query narrowing state from the previous full completed query. */
    char *prev_query;
    unsigned char *prev_qlower;
    size_t prev_qlen;
    char *prev_exclude_path;
    uint64_t prev_cache_rev;
    sym_match_ref *prev_matches;
    size_t prev_match_count;
    size_t prev_match_cap;
    sym_match_ref *curr_matches;
    size_t curr_match_count;
    size_t curr_match_cap;
    bool prev_valid;

    uint64_t total_file_parses;
} sym_cache;

typedef struct sym_gi_rule {
    char *pattern;
    size_t base_len;
    bool negated;
    bool dir_only;
    bool anchored;
} sym_gi_rule;

typedef struct sym_gi_list {
    sym_gi_rule *rules;
    size_t count;
    size_t cap;
} sym_gi_list;

struct wsap_symbol_index {
    pthread_t thread;
    bool thread_started;
    pthread_mutex_t mu;
    pthread_cond_t cv;

    /* Wait-free cancel check mirrors guarded writes under mu. */
    _Atomic uint64_t atomic_query_gen;
    _Atomic bool atomic_stop;

    bool stop;
    bool has_job;
    bool files_valid;
    uint64_t query_gen;
    uint64_t files_gen;
    uint64_t roots_gen;

    char **roots;
    size_t root_count;
    char *query;
    char *exclude_path;

    /* Pending single-path dirty queue guarded by mu (fast path for saves/watcher). */
    char **dirty_paths;
    size_t dirty_count;
    size_t dirty_cap;

    /* Worker-owned persistent cache (touched by UI thread only in destroy after join). */
    sym_cache cache;

    /* Published results and stats guarded by mu. */
    wsap_symbol_hit *pub_hits;
    size_t pub_count;
    size_t pub_total_matched;
    bool pub_scanning;
    bool pub_partial;
    uint64_t pub_query_gen;
    uint64_t pub_seq;
    wsap_symbol_index_stats stats;
};

static pthread_once_t g_char_lut_once = PTHREAD_ONCE_INIT;
static uint64_t g_char_mask_lut[256];

static void init_char_mask_lut(void)
{
    for (int i = 0; i < 256; i++) {
        g_char_mask_lut[i] = 1ULL << 63;
    }
    for (int c = 'a'; c <= 'z'; c++) {
        uint64_t bit = 1ULL << (unsigned)(c - 'a');
        g_char_mask_lut[c] = bit;
        g_char_mask_lut[c - 'a' + 'A'] = bit;
    }
    for (int c = '0'; c <= '9'; c++) {
        g_char_mask_lut[c] = 1ULL << (unsigned)(26 + (c - '0'));
    }
    static const struct {
        unsigned char ch;
        unsigned bit;
    } extras[] = {
        { '_', 36u }, { '-', 37u }, { '.', 38u }, { ':', 39u },
        { '/', 40u }, { '\\', 41u }, { ' ', 42u }, { '$', 43u },
        { '@', 44u }, { '#', 45u }, { '<', 46u }, { '>', 47u },
        { '(', 48u }, { ')', 49u }, { '[', 50u }, { ']', 51u },
        { '+', 52u }, { '*', 53u }, { '=', 54u }, { '!', 55u },
        { '?', 56u }, { '&', 57u }, { '|', 58u }, { '~', 59u },
        { ',', 60u }, { ';', 61u }, { '\'', 62u },
    };
    for (size_t i = 0u; i < sizeof(extras) / sizeof(extras[0]); i++) {
        g_char_mask_lut[extras[i].ch] = 1ULL << extras[i].bit;
    }
}

static inline uint64_t compute_char_mask(const char *s, size_t len)
{
    uint64_t mask = 0u;
    for (size_t i = 0u; i < len; i++) {
        mask |= g_char_mask_lut[(unsigned char)s[i]];
    }
    return mask;
}

static inline unsigned char fast_tolower(unsigned char c)
{
    if (c < 128u) {
        return (c >= 'A' && c <= 'Z') ? (unsigned char)(c + ('a' - 'A')) : c;
    }
    return (unsigned char)tolower(c);
}

static inline bool is_subseq_ci(const char *s, size_t slen,
                                const unsigned char *qlower, size_t qlen)
{
    if (!qlower || qlen == 0u) return false;
    size_t qi = 0u;
    for (size_t i = 0u; i < slen; i++) {
        if (fast_tolower((unsigned char)s[i]) == qlower[qi]) {
            qi++;
            if (qi == qlen) return true;
        }
    }
    return false;
}

static uint64_t fnv1a_64(const char *s)
{
    uint64_t h = 14695981039346656037ULL;
    if (!s) return h;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        h ^= (uint64_t)*p;
        h *= 1099511628211ULL;
    }
    return h;
}

static inline void stat_get_mtime(const struct stat *st, int64_t *sec, int64_t *nsec)
{
#if defined(__APPLE__)
    *sec = (int64_t)st->st_mtimespec.tv_sec;
    *nsec = (int64_t)st->st_mtimespec.tv_nsec;
#else
    *sec = (int64_t)st->st_mtim.tv_sec;
    *nsec = (int64_t)st->st_mtim.tv_nsec;
#endif
}

static char *dup_str_n(const char *s, size_t n)
{
    char *out = malloc(n + 1u);
    if (!out) return NULL;
    if (n > 0u) memcpy(out, s, n);
    out[n] = '\0';
    return out;
}

static char *dup_str(const char *s)
{
    return s ? dup_str_n(s, strlen(s)) : NULL;
}

static size_t normalized_root_len(const char *r)
{
    if (!r) return 0u;
    size_t len = strlen(r);
    while (len > 1u && r[len - 1u] == '/') len--;
    return len;
}

static bool str_eq_nullable(const char *a, const char *b)
{
    if (!a && !b) return true;
    if (!a || !b) return false;
    return strcmp(a, b) == 0;
}

static void hit_clear(wsap_symbol_hit *h)
{
    free(h->name);
    free(h->path);
    free(h->rel_path);
    memset(h, 0, sizeof(*h));
}

static void hits_free(wsap_symbol_hit *hits, size_t count)
{
    if (!hits) return;
    for (size_t i = 0u; i < count; i++) {
        hit_clear(&hits[i]);
    }
    free(hits);
}

static wsap_symbol_hit *hits_clone(const wsap_symbol_hit *src, size_t count)
{
    if (!src || count == 0u) return NULL;
    wsap_symbol_hit *dst = calloc(count, sizeof(*dst));
    if (!dst) return NULL;
    for (size_t i = 0u; i < count; i++) {
        dst[i].name = dup_str(src[i].name ? src[i].name : "");
        dst[i].path = dup_str(src[i].path ? src[i].path : "");
        dst[i].rel_path = dup_str(src[i].rel_path ? src[i].rel_path : "");
        dst[i].kind = src[i].kind;
        dst[i].lang = src[i].lang;
        dst[i].line = src[i].line;
        dst[i].col = src[i].col;
        dst[i].score = src[i].score;
        if (!dst[i].name || !dst[i].path || !dst[i].rel_path) {
            hits_free(dst, i + 1u);
            return NULL;
        }
    }
    return dst;
}

static bool is_noisy_dir_name(const char *name)
{
    static const char *const skips[] = {
        ".git", "__pycache__", ".venv", "venv", "node_modules",
        ".pytest_cache", ".mypy_cache", ".ruff_cache", "site-packages", NULL
    };
    for (size_t i = 0u; skips[i]; i++) {
        if (strcmp(name, skips[i]) == 0) return true;
    }
    return false;
}

static bool gi_glob(const char *pat, const char *str)
{
    return wsap_ide_gitignore_glob(pat, str);
}

static char *join_path(const char *dir, const char *name)
{
    size_t dlen = strlen(dir);
    while (dlen > 1u && dir[dlen - 1u] == '/') dlen--;
    size_t nlen = strlen(name);
    bool slash = !(dlen == 1u && dir[0] == '/');
    char *out = malloc(dlen + (slash ? 1u : 0u) + nlen + 1u);
    if (!out) return NULL;
    memcpy(out, dir, dlen);
    size_t pos = dlen;
    if (slash) out[pos++] = '/';
    memcpy(out + pos, name, nlen);
    out[pos + nlen] = '\0';
    return out;
}

static void gi_load(sym_gi_list *list, const char *dir_path, size_t root_len)
{
    char stack_buf[PATH_MAX];
    char *heap_buf = NULL;
    const char *gi_path = NULL;
    size_t dlen = strlen(dir_path);
    while (dlen > 1u && dir_path[dlen - 1u] == '/') dlen--;
    bool slash = !(dlen == 1u && dir_path[0] == '/');
    size_t need = dlen + (slash ? 1u : 0u) + 11u;
    if (need <= sizeof(stack_buf)) {
        memcpy(stack_buf, dir_path, dlen);
        size_t pos = dlen;
        if (slash) stack_buf[pos++] = '/';
        memcpy(stack_buf + pos, ".gitignore", 11u);
        gi_path = stack_buf;
    } else {
        heap_buf = join_path(dir_path, ".gitignore");
        gi_path = heap_buf;
    }
    if (!gi_path) return;
    FILE *fp = fopen(gi_path, "rb");
    free(heap_buf);
    if (!fp) return;
    size_t base_len = dlen > root_len ? dlen - root_len : 0u;
    char line[1024];
    while (fgets(line, sizeof(line), fp)) {
        size_t len = strlen(line);
        if (len == sizeof(line) - 1u && line[len - 1u] != '\n') {
            int ch;
            while ((ch = fgetc(fp)) != EOF && ch != '\n') {
            }
            continue;
        }
        while (len > 0u && (line[len - 1u] == '\n' || line[len - 1u] == '\r')) {
            line[--len] = '\0';
        }
        if (len == 0u || line[0] == '#') continue;
        char *pat = line;
        bool negated = false, dir_only = false, anchored = false;
        if (pat[0] == '!') {
            negated = true;
            pat++;
            len--;
        }
        if (len == 0u) continue;
        if (pat[len - 1u] == '/') {
            dir_only = true;
            pat[--len] = '\0';
        }
        if (len == 0u) continue;
        if (pat[0] == '/') {
            anchored = true;
            pat++;
        } else if (strchr(pat, '/')) {
            anchored = true;
        }
        if (list->count == list->cap) {
            size_t ncap = list->cap ? list->cap * 2u : 16u;
            sym_gi_rule *nr = realloc(list->rules, ncap * sizeof(*nr));
            if (!nr) break;
            list->rules = nr;
            list->cap = ncap;
        }
        sym_gi_rule *r = &list->rules[list->count];
        r->pattern = dup_str(pat);
        if (!r->pattern) break;
        r->base_len = base_len;
        r->negated = negated;
        r->dir_only = dir_only;
        r->anchored = anchored;
        list->count++;
    }
    fclose(fp);
}

static bool gi_ignored(const sym_gi_list *list, const char *rel,
                       const char *name, bool is_dir)
{
    bool ignored = false;
    for (size_t i = 0u; i < list->count; i++) {
        const sym_gi_rule *r = &list->rules[i];
        if (r->dir_only && !is_dir) continue;
        const char *sub = rel;
        if (r->base_len > 0u) {
            if (strlen(rel) <= r->base_len) continue;
            sub = rel + r->base_len;
            if (*sub == '/') sub++;
        }
        bool hit = r->anchored ? gi_glob(r->pattern, sub)
                               : (gi_glob(r->pattern, name) || gi_glob(r->pattern, sub));
        if (hit) ignored = !r->negated;
    }
    return ignored;
}

static void sym_cache_reset_data(sym_cache *cache)
{
    for (size_t i = 0u; i < cache->file_count; i++) {
        free(cache->files[i].path);
        free(cache->files[i].rel_path);
    }
    cache->file_count = 0u;
    if (cache->ht_slots) {
        for (size_t i = 0u; i < cache->ht_cap; i++) {
            cache->ht_slots[i] = -1;
        }
    }
    cache->sym_count = 0u;
    cache->dead_syms = 0u;
    cache->name_used = 0u;
    cache->dead_name_bytes = 0u;
    cache->walk_complete = false;
    cache->cached_files_gen = 0u;
    cache->cache_rev++;
    cache->prev_valid = false;
    cache->prev_match_count = 0u;
    cache->curr_match_count = 0u;
}

static void sym_cache_destroy(sym_cache *cache)
{
    if (!cache) return;
    for (size_t i = 0u; i < cache->file_count; i++) {
        free(cache->files[i].path);
        free(cache->files[i].rel_path);
    }
    free(cache->files);
    free(cache->ht_slots);
    free(cache->syms);
    free(cache->name_arena);
    free(cache->read_buf);
    free(cache->sym_scratch);
    free(cache->heap);
    free(cache->prev_query);
    free(cache->prev_qlower);
    free(cache->prev_exclude_path);
    free(cache->prev_matches);
    free(cache->curr_matches);
    memset(cache, 0, sizeof(*cache));
}

static bool ht_rebuild(sym_cache *cache, size_t min_cap)
{
    size_t need = cache->file_count * 2u + 1u;
    if (need < min_cap) need = min_cap;
    size_t cap = 256u;
    while (cap < need) {
        if (cap > SIZE_MAX / 2u) return false;
        cap *= 2u;
    }
    int32_t *slots = malloc(cap * sizeof(*slots));
    if (!slots) return false;
    for (size_t i = 0u; i < cap; i++) {
        slots[i] = -1;
    }
    size_t mask = cap - 1u;
    for (size_t i = 0u; i < cache->file_count; i++) {
        size_t pos = (size_t)(cache->files[i].path_hash & mask);
        while (slots[pos] >= 0) {
            pos = (pos + 1u) & mask;
        }
        slots[pos] = (int32_t)i;
    }
    free(cache->ht_slots);
    cache->ht_slots = slots;
    cache->ht_cap = cap;
    return true;
}

static int32_t ht_find(const sym_cache *cache, const char *path, uint64_t hash)
{
    if (!cache->ht_slots || cache->ht_cap == 0u) return -1;
    size_t mask = cache->ht_cap - 1u;
    size_t pos = (size_t)(hash & mask);
    for (;;) {
        int32_t slot = cache->ht_slots[pos];
        if (slot < 0) return -1;
        const sym_file *f = &cache->files[slot];
        if (f->path_hash == hash && strcmp(f->path, path) == 0) {
            return slot;
        }
        pos = (pos + 1u) & mask;
    }
}

static int32_t cache_upsert_file(sym_cache *cache, const char *path,
                                 const char *rel, uint64_t hash)
{
    int32_t existing = ht_find(cache, path, hash);
    if (existing >= 0) {
        return existing;
    }
    if (cache->file_count >= (size_t)INT32_MAX - 1u) return -1;

    if (cache->file_count == cache->file_cap) {
        size_t ncap = cache->file_cap ? cache->file_cap * 2u : 256u;
        sym_file *grown = realloc(cache->files, ncap * sizeof(*grown));
        if (!grown) return -1;
        cache->files = grown;
        cache->file_cap = ncap;
    }
    if (!cache->ht_slots || (cache->file_count + 1u) * 2u > cache->ht_cap) {
        if (!ht_rebuild(cache, cache->ht_cap ? cache->ht_cap * 2u : 256u)) {
            return -1;
        }
    }

    char *pc = dup_str(path);
    char *rc = dup_str(rel);
    if (!pc || !rc) {
        free(pc);
        free(rc);
        return -1;
    }

    int32_t new_idx = (int32_t)cache->file_count++;
    cache->files[new_idx] = (sym_file){
        .path = pc,
        .rel_path = rc,
        .path_hash = hash,
    };

    size_t mask = cache->ht_cap - 1u;
    size_t pos = (size_t)(hash & mask);
    while (cache->ht_slots[pos] >= 0) {
        pos = (pos + 1u) & mask;
    }
    cache->ht_slots[pos] = new_idx;
    cache->cache_rev++;
    return new_idx;
}

static void cache_clear_file_symbols(sym_cache *cache, sym_file *f)
{
    if (f->sym_count > 0u) {
        cache->dead_syms += f->sym_count;
        cache->dead_name_bytes += f->name_bytes;
        f->sym_start = 0u;
        f->sym_count = 0u;
        f->name_bytes = 0u;
        f->file_char_mask = 0u;
    }
}

static bool cache_prune_unseen(sym_cache *cache, uint64_t walk_gen)
{
    size_t write_idx = 0u;
    bool pruned = false;
    for (size_t i = 0u; i < cache->file_count; i++) {
        sym_file *f = &cache->files[i];
        if (f->seen_walk_gen == walk_gen) {
            if (write_idx != i) {
                cache->files[write_idx] = *f;
            }
            write_idx++;
        } else {
            cache_clear_file_symbols(cache, f);
            free(f->path);
            free(f->rel_path);
            pruned = true;
        }
    }
    if (!pruned) return false;

    cache->file_count = write_idx;
    if (!ht_rebuild(cache, 256u) && cache->ht_slots && cache->ht_cap > 0u) {
        /* Fallback: rehash into the existing slot table so indices stay in bounds. */
        for (size_t i = 0u; i < cache->ht_cap; i++) {
            cache->ht_slots[i] = -1;
        }
        size_t mask = cache->ht_cap - 1u;
        for (size_t i = 0u; i < cache->file_count; i++) {
            size_t pos = (size_t)(cache->files[i].path_hash & mask);
            while (cache->ht_slots[pos] >= 0) {
                pos = (pos + 1u) & mask;
            }
            cache->ht_slots[pos] = (int32_t)i;
        }
    }
    cache->cache_rev++;
    cache->prev_valid = false;
    return true;
}

static bool cache_maybe_compact(sym_cache *cache)
{
    bool compact_syms = (cache->dead_syms > 4096u && cache->dead_syms * 2u > cache->sym_count);
    bool compact_names = (cache->dead_name_bytes > 65536u &&
                          cache->dead_name_bytes * 2u > cache->name_used);
    if (!compact_syms && !compact_names) return false;

    size_t live_syms = (cache->sym_count >= cache->dead_syms)
                           ? (cache->sym_count - cache->dead_syms)
                           : 0u;
    size_t live_names = (cache->name_used >= cache->dead_name_bytes)
                            ? (cache->name_used - cache->dead_name_bytes)
                            : 0u;

    sym_cached_symbol *new_syms = live_syms > 0u ? malloc(live_syms * sizeof(*new_syms)) : NULL;
    char *new_arena = live_names > 0u ? malloc(live_names) : NULL;
    if ((live_syms > 0u && !new_syms) || (live_names > 0u && !new_arena)) {
        free(new_syms);
        free(new_arena);
        return false;
    }

    size_t out_syms = 0u;
    size_t out_names = 0u;
    for (size_t i = 0u; i < cache->file_count; i++) {
        sym_file *f = &cache->files[i];
        if (f->sym_count == 0u) {
            f->sym_start = 0u;
            f->name_bytes = 0u;
            continue;
        }
        uint32_t new_start = (uint32_t)out_syms;
        uint32_t old_end = f->sym_start + f->sym_count;
        uint32_t nb = 0u;
        for (uint32_t s = f->sym_start; s < old_end; s++) {
            sym_cached_symbol sym = cache->syms[s];
            uint32_t sz = (uint32_t)sym.name_len + 1u;
            memcpy(new_arena + out_names, cache->name_arena + sym.name_off, sz);
            sym.name_off = (uint32_t)out_names;
            out_names += sz;
            nb += sz;
            new_syms[out_syms++] = sym;
        }
        f->sym_start = new_start;
        f->name_bytes = nb;
    }

    free(cache->syms);
    free(cache->name_arena);
    cache->syms = new_syms;
    cache->sym_count = out_syms;
    cache->sym_cap = live_syms;
    cache->dead_syms = 0u;
    cache->name_arena = new_arena;
    cache->name_used = out_names;
    cache->name_cap = live_names;
    cache->dead_name_bytes = 0u;
    cache->cache_rev++;
    cache->prev_valid = false;
    return true;
}

static bool cache_ensure_read_buf(sym_cache *cache, size_t need)
{
    if (need <= cache->read_cap) return true;
    size_t ncap = cache->read_cap ? cache->read_cap : 16384u;
    while (ncap < need) {
        if (ncap > SIZE_MAX / 2u) {
            ncap = need;
            break;
        }
        ncap *= 2u;
    }
    char *grown = realloc(cache->read_buf, ncap);
    if (!grown) return false;
    cache->read_buf = grown;
    cache->read_cap = ncap;
    return true;
}

static bool cache_ensure_sym_scratch(sym_cache *cache, size_t need)
{
    if (need <= cache->sym_scratch_cap) return true;
    if (need > SIZE_MAX / sizeof(*cache->sym_scratch)) return false;
    size_t ncap = cache->sym_scratch_cap ? cache->sym_scratch_cap : 256u;
    while (ncap < need) {
        if (ncap > SIZE_MAX / (2u * sizeof(*cache->sym_scratch))) {
            ncap = need;
            break;
        }
        ncap *= 2u;
    }
    struct wsap_symbol *grown = realloc(cache->sym_scratch, ncap * sizeof(*grown));
    if (!grown) return false;
    cache->sym_scratch = grown;
    cache->sym_scratch_cap = ncap;
    return true;
}

static bool cache_ensure_syms_cap(sym_cache *cache, size_t add)
{
    if (add > (size_t)UINT32_MAX - cache->sym_count) return false;
    size_t need = cache->sym_count + add;
    if (need <= cache->sym_cap) return true;
    size_t ncap = cache->sym_cap ? cache->sym_cap : 4096u;
    while (ncap < need) {
        if (ncap > (size_t)UINT32_MAX / 2u) {
            ncap = need;
            break;
        }
        ncap *= 2u;
    }
    if (ncap > SIZE_MAX / sizeof(*cache->syms)) return false;
    sym_cached_symbol *grown = realloc(cache->syms, ncap * sizeof(*grown));
    if (!grown) return false;
    cache->syms = grown;
    cache->sym_cap = ncap;
    return true;
}

static bool cache_ensure_name_cap(sym_cache *cache, size_t add)
{
    if (add > (size_t)UINT32_MAX - cache->name_used) return false;
    size_t need = cache->name_used + add;
    if (need <= cache->name_cap) return true;
    size_t ncap = cache->name_cap ? cache->name_cap : 65536u;
    while (ncap < need) {
        if (ncap > (size_t)UINT32_MAX / 2u) {
            ncap = need;
            break;
        }
        ncap *= 2u;
    }
    char *grown = realloc(cache->name_arena, ncap);
    if (!grown) return false;
    cache->name_arena = grown;
    cache->name_cap = ncap;
    return true;
}

static void cache_parse_file(sym_cache *cache, struct wsap_syntax *syn,
                             uint32_t file_idx, const struct stat *st,
                             uint64_t *job_parsed_files)
{
    sym_file *f = &cache->files[file_idx];
    cache_clear_file_symbols(cache, f);
    stat_get_mtime(st, &f->mtime_sec, &f->mtime_nsec);
    f->dev = (uint64_t)st->st_dev;
    f->ino = (uint64_t)st->st_ino;
    f->size = (st->st_size > 0) ? (uint64_t)st->st_size : 0u;
    f->lang = WSAP_LANG_PLAIN;
    f->parsed = true;
    cache->cache_rev++;
    cache->total_file_parses++;
    if (job_parsed_files) (*job_parsed_files)++;

    if (st->st_size <= 0 || (uint64_t)st->st_size > WSAP_SYM_MAX_SCAN_BYTES) {
        return;
    }

    size_t sz = (size_t)st->st_size;
    enum wsap_lang lang = wsap_lang_detect(f->path, NULL);
    FILE *fp = fopen(f->path, "rb");
    if (!fp) return;

    size_t n = 0u;
    if (lang == WSAP_LANG_PLAIN) {
        /* Read only a small prefix for shebang/diff detection to avoid loading large plain/binary files. */
        char head[257];
        size_t want = sz < 256u ? sz : 256u;
        size_t hn = fread(head, 1u, want, fp);
        head[hn] = '\0';
        if (hn == 0u || memchr(head, '\0', hn) != NULL) {
            fclose(fp);
            return;
        }
        lang = wsap_lang_detect(f->path, head);
        if (lang == WSAP_LANG_PLAIN) {
            fclose(fp);
            return;
        }
        if (!cache_ensure_read_buf(cache, sz + 1u)) {
            fclose(fp);
            return;
        }
        memcpy(cache->read_buf, head, hn);
        size_t extra = (sz > hn) ? fread(cache->read_buf + hn, 1u, sz - hn, fp) : 0u;
        fclose(fp);
        n = hn + extra;
        cache->read_buf[n] = '\0';
    } else {
        if (!cache_ensure_read_buf(cache, sz + 1u)) {
            fclose(fp);
            return;
        }
        n = fread(cache->read_buf, 1u, sz, fp);
        fclose(fp);
        cache->read_buf[n] = '\0';
    }

    size_t probe = n < 4096u ? n : 4096u;
    if (memchr(cache->read_buf, '\0', probe) != NULL) {
        return;
    }

    f->lang = (uint8_t)lang;
    if (!syn) return;

    wsap_syntax_set_lang(syn, lang);
    if (!wsap_syntax_parse(syn, cache->read_buf, n)) {
        return;
    }
    size_t total = wsap_syntax_symbols(syn, NULL, 0u);
    if (total == 0u) return;
    if (!cache_ensure_sym_scratch(cache, total)) return;
    size_t got = wsap_syntax_symbols(syn, cache->sym_scratch, total);
    if (got == 0u) return;

    size_t add_name_bytes = 0u;
    for (size_t i = 0u; i < got; i++) {
        add_name_bytes += strlen(cache->sym_scratch[i].name) + 1u;
    }
    if (!cache_ensure_syms_cap(cache, got) ||
        !cache_ensure_name_cap(cache, add_name_bytes)) {
        return;
    }

    uint32_t sym_start = (uint32_t)cache->sym_count;
    uint64_t file_mask = 0u;
    uint32_t written_name_bytes = 0u;
    for (size_t i = 0u; i < got; i++) {
        const struct wsap_symbol *src = &cache->sym_scratch[i];
        size_t nlen = strlen(src->name);
        if (nlen > (size_t)UINT16_MAX) nlen = (size_t)UINT16_MAX;
        uint32_t name_off = (uint32_t)cache->name_used;
        memcpy(cache->name_arena + name_off, src->name, nlen);
        cache->name_arena[name_off + nlen] = '\0';
        cache->name_used += nlen + 1u;
        written_name_bytes += (uint32_t)(nlen + 1u);

        uint64_t smask = compute_char_mask(src->name, nlen);
        file_mask |= smask;
        cache->syms[cache->sym_count++] = (sym_cached_symbol){
            .char_mask = smask,
            .name_off = name_off,
            .line = src->start_line + 1u,
            .col = src->start_col + 1u,
            .name_len = (uint16_t)nlen,
            .kind = src->kind,
        };
    }

    f = &cache->files[file_idx];
    f->sym_start = sym_start;
    f->sym_count = (uint32_t)got;
    f->name_bytes = written_name_bytes;
    f->file_char_mask = file_mask;
}

static int hit_cmp_desc(const void *a, const void *b)
{
    const wsap_symbol_hit *ha = a;
    const wsap_symbol_hit *hb = b;
    if (ha->score != hb->score) return (ha->score > hb->score) ? -1 : 1;
    size_t la = ha->name ? strlen(ha->name) : 0u;
    size_t lb = hb->name ? strlen(hb->name) : 0u;
    if (la != lb) return (la < lb) ? -1 : 1;
    int pc = strcmp(ha->rel_path ? ha->rel_path : "", hb->rel_path ? hb->rel_path : "");
    if (pc != 0) return pc;
    if (ha->line != hb->line) return (ha->line < hb->line) ? -1 : 1;
    return (ha->col < hb->col) ? -1 : (ha->col > hb->col ? 1 : 0);
}

static int heap_item_cmp_desc(const sym_cache *cache,
                              const sym_heap_item *a,
                              const sym_heap_item *b)
{
    if (a->score != b->score) return (a->score > b->score) ? -1 : 1;
    if (a->name_len != b->name_len) return (a->name_len < b->name_len) ? -1 : 1;
    if (a->file_idx != b->file_idx) {
        const char *ra = cache->files[a->file_idx].rel_path;
        const char *rb = cache->files[b->file_idx].rel_path;
        int pc = strcmp(ra ? ra : "", rb ? rb : "");
        if (pc != 0) return pc;
    }
    if (a->line != b->line) return (a->line < b->line) ? -1 : 1;
    return (a->col < b->col) ? -1 : (a->col > b->col ? 1 : 0);
}

static inline bool heap_item_is_worse(const sym_cache *cache,
                                      const sym_heap_item *a,
                                      const sym_heap_item *b)
{
    return heap_item_cmp_desc(cache, a, b) > 0;
}

typedef struct scan_job {
    wsap_symbol_index *idx;
    sym_cache *cache;
    uint64_t query_gen;
    uint64_t files_gen;
    uint64_t walk_gen;
    char *query;
    unsigned char *qlower;
    size_t qlen;
    uint64_t q_mask;
    char *exclude_path;
    uint64_t exclude_hash;
    struct wsap_syntax *syn;
    size_t heap_count;
    size_t total_matched;
    size_t max_hits;
    bool partial;
    bool narrowed;
    bool collect_matches;
    bool matches_overflow;
    size_t empty_extra_probes;
    uint64_t parsed_files;
    uint64_t start_ns;
    uint64_t last_publish_ns;
} scan_job;

static inline bool job_canceled(const scan_job *job)
{
    return atomic_load_explicit(&job->idx->atomic_stop, memory_order_acquire) ||
           atomic_load_explicit(&job->idx->atomic_query_gen, memory_order_acquire) != job->query_gen;
}

static void record_match_ref(scan_job *job, uint32_t file_idx, uint32_t sym_idx)
{
    if (!job->collect_matches || job->matches_overflow) return;
    sym_cache *cache = job->cache;
    if (cache->curr_match_count >= WSAP_SYM_MAX_NARROW_REFS) {
        job->matches_overflow = true;
        return;
    }
    if (cache->curr_match_count == cache->curr_match_cap) {
        size_t ncap = cache->curr_match_cap ? cache->curr_match_cap * 2u : 256u;
        if (ncap > WSAP_SYM_MAX_NARROW_REFS) ncap = WSAP_SYM_MAX_NARROW_REFS;
        sym_match_ref *grown = realloc(cache->curr_matches, ncap * sizeof(*grown));
        if (!grown) {
            job->matches_overflow = true;
            return;
        }
        cache->curr_matches = grown;
        cache->curr_match_cap = ncap;
    }
    cache->curr_matches[cache->curr_match_count++] = (sym_match_ref){
        .file_idx = file_idx,
        .sym_idx = sym_idx,
    };
}

/* Exact binary min-heap on quality (root heap[0] is always the worst retained hit). */
static bool push_top_hit(scan_job *job, uint32_t file_idx, uint32_t sym_idx,
                         const sym_cached_symbol *sym, int score)
{
    sym_cache *cache = job->cache;
    size_t max_hits = job->max_hits;
    if (max_hits == 0u) return true;

    sym_heap_item cand = {
        .file_idx = file_idx,
        .sym_idx = sym_idx,
        .line = sym->line,
        .col = sym->col,
        .name_len = sym->name_len,
        .kind = sym->kind,
        .score = score,
    };

    if (job->heap_count < max_hits) {
        if (job->heap_count == cache->heap_cap) {
            size_t ncap = cache->heap_cap ? cache->heap_cap * 2u : 64u;
            if (ncap > max_hits) ncap = max_hits;
            if (ncap < max_hits && cache->heap_cap < max_hits && ncap < job->heap_count + 1u) {
                ncap = max_hits;
            }
            sym_heap_item *grown = realloc(cache->heap, ncap * sizeof(*grown));
            if (!grown) return false;
            cache->heap = grown;
            cache->heap_cap = ncap;
        }
        size_t i = job->heap_count++;
        cache->heap[i] = cand;
        /* Sift up so the worst hit stays at root heap[0]. */
        while (i > 0u) {
            size_t p = (i - 1u) / 2u;
            if (!heap_item_is_worse(cache, &cache->heap[i], &cache->heap[p])) {
                break;
            }
            sym_heap_item tmp = cache->heap[p];
            cache->heap[p] = cache->heap[i];
            cache->heap[i] = tmp;
            i = p;
        }
        return true;
    }

    /* O(1) rejection when cand is not strictly better than the worst retained hit. */
    if (!heap_item_is_worse(cache, &cache->heap[0], &cand)) {
        return true;
    }

    /* Replace worst hit at root and sift down in O(log K). */
    cache->heap[0] = cand;
    size_t count = job->heap_count;
    size_t i = 0u;
    for (;;) {
        size_t left = 2u * i + 1u;
        if (left >= count) break;
        size_t worst = left;
        size_t right = left + 1u;
        if (right < count &&
            heap_item_is_worse(cache, &cache->heap[right], &cache->heap[left])) {
            worst = right;
        }
        if (!heap_item_is_worse(cache, &cache->heap[worst], &cache->heap[i])) {
            break;
        }
        sym_heap_item tmp = cache->heap[i];
        cache->heap[i] = cache->heap[worst];
        cache->heap[worst] = tmp;
        i = worst;
    }
    return true;
}

static wsap_symbol_hit *materialize_sorted_hits(const scan_job *job)
{
    size_t count = job->heap_count;
    if (count == 0u) return NULL;
    wsap_symbol_hit *out = calloc(count, sizeof(*out));
    if (!out) return NULL;
    const sym_cache *cache = job->cache;
    for (size_t i = 0u; i < count; i++) {
        const sym_heap_item *it = &cache->heap[i];
        const sym_file *f = &cache->files[it->file_idx];
        const sym_cached_symbol *sym = &cache->syms[it->sym_idx];
        const char *name = cache->name_arena + sym->name_off;
        out[i].name = dup_str_n(name, sym->name_len);
        out[i].path = dup_str(f->path ? f->path : "");
        out[i].rel_path = dup_str(f->rel_path ? f->rel_path : "");
        out[i].kind = it->kind;
        out[i].lang = f->lang;
        out[i].line = it->line;
        out[i].col = it->col;
        out[i].score = it->score;
        if (!out[i].name || !out[i].path || !out[i].rel_path) {
            hits_free(out, i + 1u);
            return NULL;
        }
    }
    if (count > 1u) {
        qsort(out, count, sizeof(*out), hit_cmp_desc);
    }
    return out;
}

static void job_publish_prebuilt(scan_job *job, wsap_symbol_hit *pub,
                                 bool scanning, bool mark_files_valid,
                                 uint64_t fgen, uint64_t rgen)
{
    uint64_t now = wsap_clock_ns();

    size_t parsed_files = 0u;
    if (!scanning) {
        for (size_t i = 0u; i < job->cache->file_count; i++) {
            if (job->cache->files[i].parsed) parsed_files++;
        }
    }

    pthread_mutex_lock(&job->idx->mu);
    if (mark_files_valid && job->idx->files_gen == fgen && job->idx->roots_gen == rgen) {
        job->idx->files_valid = true;
    }
    if (!job->idx->stop && job->idx->query_gen == job->query_gen) {
        hits_free(job->idx->pub_hits, job->idx->pub_count);
        job->idx->pub_hits = pub;
        job->idx->pub_count = pub ? job->heap_count : 0u;
        job->idx->pub_total_matched = job->total_matched;
        job->idx->pub_scanning = scanning;
        job->idx->pub_partial = job->partial;
        job->idx->pub_query_gen = job->query_gen;
        job->idx->pub_seq++;
        if (!scanning) {
            job->idx->stats = (wsap_symbol_index_stats){
                .cached_files = job->cache->file_count,
                .parsed_files = parsed_files,
                .cached_symbols = job->cache->sym_count - job->cache->dead_syms,
                .total_file_parses = job->cache->total_file_parses,
                .last_query_parsed_files = job->parsed_files,
                .last_query_ns = now - job->start_ns,
                .last_query_narrowed = job->narrowed,
            };
        }
        pub = NULL;
    }
    pthread_mutex_unlock(&job->idx->mu);
    hits_free(pub, job->heap_count);
    job->last_publish_ns = now;
}

static void job_publish(scan_job *job, bool scanning)
{
    if (job_canceled(job)) return;
    wsap_symbol_hit *pub = materialize_sorted_hits(job);
    job_publish_prebuilt(job, pub, scanning, false, 0u, 0u);
}

static void job_score_file(scan_job *job, uint32_t file_idx)
{
    sym_cache *cache = job->cache;
    const sym_file *f = &cache->files[file_idx];
    if (f->sym_count == 0u) return;

    if (job->qlen == 0u) {
        uint32_t end = f->sym_start + f->sym_count;
        for (uint32_t s = f->sym_start; s < end; s++) {
            if (job->heap_count >= job->max_hits) {
                job->partial = true;
                return;
            }
            const sym_cached_symbol *sym = &cache->syms[s];
            job->total_matched++;
            (void)push_top_hit(job, file_idx, s, sym, 0);
        }
        return;
    }

    if ((job->q_mask & ~f->file_char_mask) != 0u) {
        return;
    }

    uint32_t end = f->sym_start + f->sym_count;
    for (uint32_t s = f->sym_start; s < end; s++) {
        if ((s & 1023u) == 0u && job_canceled(job)) {
            return;
        }
        const sym_cached_symbol *sym = &cache->syms[s];
        if (sym->name_len < job->qlen) continue;
        if ((job->q_mask & ~sym->char_mask) != 0u) continue;
        const char *name = cache->name_arena + sym->name_off;
        if (!is_subseq_ci(name, sym->name_len, job->qlower, job->qlen)) continue;
        int score = wsap_fuzzy_score(job->query, name, NULL, 0u, NULL);
        if (score >= 0) {
            job->total_matched++;
            record_match_ref(job, file_idx, s);
            (void)push_top_hit(job, file_idx, s, sym, score);
        }
    }
}

static void job_handle_walk_file(scan_job *job, const char *full,
                                 const char *rel, const struct stat *st)
{
    sym_cache *cache = job->cache;
    uint64_t hash = fnv1a_64(full);
    int32_t slot = cache_upsert_file(cache, full, rel, hash);
    if (slot < 0) return;

    uint32_t file_idx = (uint32_t)slot;
    sym_file *f = &cache->files[file_idx];
    if (f->seen_walk_gen == job->walk_gen) {
        /* Already visited in this walk (e.g., overlapping roots). */
        return;
    }
    f->seen_walk_gen = job->walk_gen;

    if (!f->rel_path || strcmp(f->rel_path, rel) != 0) {
        char *nr = dup_str(rel);
        if (nr) {
            free(f->rel_path);
            f->rel_path = nr;
            cache->cache_rev++;
        }
    }

    int64_t mtime_sec = 0;
    int64_t mtime_nsec = 0;
    stat_get_mtime(st, &mtime_sec, &mtime_nsec);
    uint64_t fsize = (st->st_size > 0) ? (uint64_t)st->st_size : 0u;
    bool meta_same = f->parsed &&
                     f->dev == (uint64_t)st->st_dev &&
                     f->ino == (uint64_t)st->st_ino &&
                     f->mtime_sec == mtime_sec &&
                     f->mtime_nsec == mtime_nsec &&
                     f->size == fsize;

    bool is_excluded = (job->exclude_path &&
                        f->path_hash == job->exclude_hash &&
                        strcmp(f->path, job->exclude_path) == 0);
    if (is_excluded) {
        if (!meta_same && f->parsed) {
            cache_clear_file_symbols(cache, f);
            f->parsed = false;
            cache->cache_rev++;
        }
        return;
    }

    if (!meta_same) {
        cache_parse_file(cache, job->syn, file_idx, st, &job->parsed_files);
    }

    job_score_file(job, file_idx);

    uint64_t now = wsap_clock_ns();
    if (now - job->last_publish_ns >= WSAP_SYM_PUBLISH_NS) {
        job_publish(job, true);
    }
}

static bool walk_and_scan(scan_job *job, sym_gi_list *gi, const char *dir_path,
                          size_t root_len, bool *completed_walk)
{
    if (job_canceled(job)) {
        *completed_walk = false;
        return false;
    }
    if (job->qlen == 0u && job->partial) {
        *completed_walk = false;
        return false;
    }

    size_t saved_gi = gi->count;
    gi_load(gi, dir_path, root_len);

    DIR *dir = opendir(dir_path);
    if (!dir) {
        while (gi->count > saved_gi) free(gi->rules[--gi->count].pattern);
        return true;
    }

    size_t dlen = strlen(dir_path);
    while (dlen > 1u && dir_path[dlen - 1u] == '/') dlen--;
    bool need_slash = !(dlen == 1u && dir_path[0] == '/');

    bool keep_going = true;
    struct dirent *ent = NULL;
    while ((ent = readdir(dir)) != NULL && keep_going) {
        if (job_canceled(job)) {
            *completed_walk = false;
            keep_going = false;
            break;
        }
        const char *name = ent->d_name;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) continue;
        if (is_noisy_dir_name(name)) continue;

        char full_stack[PATH_MAX];
        char *full_heap = NULL;
        const char *full = NULL;
        size_t nlen = strlen(name);
        size_t flen = dlen + (need_slash ? 1u : 0u) + nlen;
        if (flen + 1u <= sizeof(full_stack)) {
            memcpy(full_stack, dir_path, dlen);
            size_t pos = dlen;
            if (need_slash) full_stack[pos++] = '/';
            memcpy(full_stack + pos, name, nlen + 1u);
            full = full_stack;
        } else {
            full_heap = join_path(dir_path, name);
            full = full_heap;
        }
        if (!full) continue;
        struct stat st;
        if (lstat(full, &st) != 0) {
            free(full_heap);
            continue;
        }
        bool is_dir = S_ISDIR(st.st_mode);
        bool is_reg = S_ISREG(st.st_mode);
        if (!is_dir && !is_reg) {
            free(full_heap);
            continue;
        }
        const char *rel = full + root_len;
        while (*rel == '/') rel++;
        if (gi_ignored(gi, rel, name, is_dir)) {
            free(full_heap);
            continue;
        }
        if (is_dir) {
            keep_going = walk_and_scan(job, gi, full, root_len, completed_walk);
        } else {
            bool already_full = (job->qlen == 0u && job->heap_count >= job->max_hits);
            job_handle_walk_file(job, full, rel[0] ? rel : full, &st);
            if (job->qlen == 0u) {
                if (job->partial) {
                    *completed_walk = false;
                    keep_going = false;
                } else if (already_full) {
                    job->empty_extra_probes++;
                    if (job->empty_extra_probes >= WSAP_SYM_EMPTY_PROBE_LIMIT) {
                        job->partial = true;
                        *completed_walk = false;
                        keep_going = false;
                    }
                }
            }
        }
        free(full_heap);
    }

    closedir(dir);
    while (gi->count > saved_gi) free(gi->rules[--gi->count].pattern);
    return keep_going;
}

static bool can_narrow_from_prev(const sym_cache *cache,
                                 const unsigned char *qlower,
                                 size_t qlen,
                                 const char *exclude_path)
{
    if (!cache->walk_complete || !cache->prev_valid) return false;
    if (cache->prev_cache_rev != cache->cache_rev) return false;
    if (cache->prev_qlen == 0u || qlen < cache->prev_qlen) return false;
    if (!str_eq_nullable(cache->prev_exclude_path, exclude_path)) return false;
    return memcmp(cache->prev_qlower, qlower, cache->prev_qlen) == 0;
}

static void job_run_narrowed(scan_job *job)
{
    sym_cache *cache = job->cache;
    const sym_match_ref *refs = cache->prev_matches;
    size_t n = cache->prev_match_count;

    for (size_t i = 0u; i < n; i++) {
        if ((i & 1023u) == 0u && job_canceled(job)) {
            return;
        }
        uint32_t file_idx = refs[i].file_idx;
        uint32_t sym_idx = refs[i].sym_idx;
        const sym_cached_symbol *sym = &cache->syms[sym_idx];
        if (sym->name_len < job->qlen) continue;
        if ((job->q_mask & ~sym->char_mask) != 0u) continue;
        const char *name = cache->name_arena + sym->name_off;
        if (!is_subseq_ci(name, sym->name_len, job->qlower, job->qlen)) continue;
        int score = wsap_fuzzy_score(job->query, name, NULL, 0u, NULL);
        if (score >= 0) {
            job->total_matched++;
            record_match_ref(job, file_idx, sym_idx);
            (void)push_top_hit(job, file_idx, sym_idx, sym, score);
        }
        if ((i & 4095u) == 4095u) {
            uint64_t now = wsap_clock_ns();
            if (now - job->last_publish_ns >= WSAP_SYM_PUBLISH_NS) {
                job_publish(job, true);
            }
        }
    }
}

static void job_run_warm_full(scan_job *job)
{
    sym_cache *cache = job->cache;
    for (size_t i = 0u; i < cache->file_count; i++) {
        if ((i & 63u) == 0u && job_canceled(job)) {
            return;
        }
        sym_file *f = &cache->files[i];
        if (job->exclude_path &&
            f->path_hash == job->exclude_hash &&
            strcmp(f->path, job->exclude_path) == 0) {
            continue;
        }
        if (!f->parsed) {
            struct stat st;
            if (lstat(f->path, &st) == 0 && S_ISREG(st.st_mode)) {
                cache_parse_file(cache, job->syn, (uint32_t)i, &st, &job->parsed_files);
            } else {
                f->parsed = true;
            }
        }
        job_score_file(job, (uint32_t)i);
        if (job->qlen == 0u && job->partial) {
            return;
        }
        if ((i & 63u) == 63u) {
            uint64_t now = wsap_clock_ns();
            if (now - job->last_publish_ns >= WSAP_SYM_PUBLISH_NS) {
                job_publish(job, true);
            }
        }
    }
}

static void cache_commit_prev_matches(sym_cache *cache, const scan_job *job)
{
    if (!job->collect_matches || job->matches_overflow || job->qlen == 0u) {
        return;
    }
    char *pq = dup_str(job->query);
    unsigned char *pl = malloc(job->qlen);
    char *pe = job->exclude_path ? dup_str(job->exclude_path) : NULL;
    if (!pq || !pl || (job->exclude_path && !pe)) {
        free(pq);
        free(pl);
        free(pe);
        return;
    }
    memcpy(pl, job->qlower, job->qlen);

    free(cache->prev_query);
    free(cache->prev_qlower);
    free(cache->prev_exclude_path);
    cache->prev_query = pq;
    cache->prev_qlower = pl;
    cache->prev_qlen = job->qlen;
    cache->prev_exclude_path = pe;
    cache->prev_cache_rev = cache->cache_rev;

    sym_match_ref *tmp = cache->prev_matches;
    size_t tmp_cap = cache->prev_match_cap;
    cache->prev_matches = cache->curr_matches;
    cache->prev_match_cap = cache->curr_match_cap;
    cache->prev_match_count = cache->curr_match_count;
    cache->curr_matches = tmp;
    cache->curr_match_cap = tmp_cap;
    cache->curr_match_count = 0u;
    cache->prev_valid = true;
}

static void dirty_paths_clear_locked(wsap_symbol_index *idx)
{
    for (size_t i = 0u; i < idx->dirty_count; i++) {
        free(idx->dirty_paths[i]);
    }
    free(idx->dirty_paths);
    idx->dirty_paths = NULL;
    idx->dirty_count = 0u;
    idx->dirty_cap = 0u;
}

static bool cache_apply_dirty_paths(sym_cache *cache, struct wsap_syntax *syn,
                                    char **dirty_paths, size_t dirty_count,
                                    const char *exclude_path, uint64_t exclude_hash,
                                    uint64_t *job_parsed_files)
{
    bool promote_walk = false;
    for (size_t i = 0u; i < dirty_count; i++) {
        const char *dp = dirty_paths[i];
        if (!dp || !dp[0]) continue;
        uint64_t hash = fnv1a_64(dp);
        int32_t slot = ht_find(cache, dp, hash);
        if (slot < 0) {
            /* Newly created file or directory — promote to incremental walk for .gitignore accuracy. */
            promote_walk = true;
            continue;
        }
        sym_file *f = &cache->files[slot];
        struct stat st;
        if (lstat(f->path, &st) != 0 || !S_ISREG(st.st_mode)) {
            /* Deleted or replaced with non-regular entry — promote to walk for clean pruning. */
            promote_walk = true;
            continue;
        }
        int64_t mtime_sec = 0;
        int64_t mtime_nsec = 0;
        stat_get_mtime(&st, &mtime_sec, &mtime_nsec);
        uint64_t fsize = (st.st_size > 0) ? (uint64_t)st.st_size : 0u;
        bool meta_same = f->parsed &&
                         f->dev == (uint64_t)st.st_dev &&
                         f->ino == (uint64_t)st.st_ino &&
                         f->mtime_sec == mtime_sec &&
                         f->mtime_nsec == mtime_nsec &&
                         f->size == fsize;
        if (meta_same) continue;

        bool is_excluded = (exclude_path &&
                            f->path_hash == exclude_hash &&
                            strcmp(f->path, exclude_path) == 0);
        if (is_excluded) {
            cache_clear_file_symbols(cache, f);
            f->parsed = false;
            cache->cache_rev++;
        } else {
            cache_parse_file(cache, syn, (uint32_t)slot, &st, job_parsed_files);
        }
    }
    return promote_walk;
}

static void *worker_main(void *arg)
{
    wsap_symbol_index *idx = arg;
    pthread_once(&g_char_lut_once, init_char_mask_lut);
    struct wsap_syntax *syn = wsap_syntax_create(WSAP_LANG_PLAIN);

    for (;;) {
        pthread_mutex_lock(&idx->mu);
        while (!idx->stop && !idx->has_job) {
            pthread_cond_wait(&idx->cv, &idx->mu);
        }
        if (idx->stop) {
            pthread_mutex_unlock(&idx->mu);
            break;
        }
        idx->has_job = false;
        uint64_t qgen = idx->query_gen;
        uint64_t fgen = idx->files_gen;
        uint64_t rgen = idx->roots_gen;
        char *query = dup_str(idx->query ? idx->query : "");
        char *exclude_path = idx->exclude_path ? dup_str(idx->exclude_path) : NULL;
        bool roots_changed = (idx->cache.cached_roots_gen != rgen);
        bool need_walk = roots_changed ||
                         !idx->files_valid ||
                         !idx->cache.walk_complete ||
                         idx->cache.cached_files_gen != fgen;
        char **dirty_paths = idx->dirty_paths;
        size_t dirty_count = idx->dirty_count;
        idx->dirty_paths = NULL;
        idx->dirty_count = 0u;
        idx->dirty_cap = 0u;
        char **roots = NULL;
        size_t root_count = 0u;
        bool roots_alloc_failed = false;
        if ((need_walk || dirty_count > 0u) && idx->root_count > 0u) {
            roots = calloc(idx->root_count, sizeof(*roots));
            if (roots) {
                root_count = idx->root_count;
                for (size_t i = 0u; i < root_count; i++) {
                    roots[i] = dup_str(idx->roots[i]);
                    if (idx->roots[i] && !roots[i]) {
                        roots_alloc_failed = true;
                    }
                }
            } else {
                roots_alloc_failed = true;
            }
        }
        pthread_mutex_unlock(&idx->mu);

        uint64_t start_ns = wsap_clock_ns();
        sym_cache *cache = &idx->cache;
        if (roots_changed) {
            sym_cache_reset_data(cache);
            cache->cached_roots_gen = rgen;
        }

        size_t qlen = query ? strlen(query) : 0u;
        unsigned char qlower_stack[256];
        unsigned char *qlower_heap = NULL;
        unsigned char *qlower = NULL;
        bool qlower_oom = false;
        if (qlen > 0u) {
            if (qlen <= sizeof(qlower_stack)) {
                qlower = qlower_stack;
            } else {
                qlower_heap = malloc(qlen);
                qlower = qlower_heap;
                if (!qlower) {
                    qlower_oom = true;
                }
            }
            if (qlower) {
                for (size_t i = 0u; i < qlen; i++) {
                    qlower[i] = fast_tolower((unsigned char)query[i]);
                }
            }
        }
        uint64_t q_mask = (qlen > 0u && !qlower_oom) ? compute_char_mask(query, qlen) : 0u;
        cache->curr_match_count = 0u;

        scan_job job = {
            .idx = idx,
            .cache = cache,
            .query_gen = qgen,
            .files_gen = fgen,
            .query = query ? query : "",
            .qlower = qlower,
            .qlen = qlen,
            .q_mask = q_mask,
            .exclude_path = exclude_path,
            .exclude_hash = exclude_path ? fnv1a_64(exclude_path) : 0u,
            .syn = syn,
            .max_hits = qlen == 0u ? WSAP_SYMBOL_INDEX_PREVIEW_LIMIT
                                   : WSAP_SYMBOL_INDEX_DEFAULT_MAX_HITS,
            .collect_matches = (qlen > 0u && !qlower_oom),
            .start_ns = start_ns,
            .last_publish_ns = start_ns,
        };

        if (!need_walk && dirty_count > 0u) {
            if (cache_apply_dirty_paths(cache, syn, dirty_paths, dirty_count,
                                        job.exclude_path, job.exclude_hash,
                                        &job.parsed_files)) {
                /* Keep refresh pending if this promoted walk gets canceled or stops early. */
                cache->walk_complete = false;
                need_walk = true;
            }
        }
        for (size_t i = 0u; i < dirty_count; i++) free(dirty_paths[i]);
        free(dirty_paths);

        bool pruned_any = false;
        bool completed_walk = false;
        bool full_completed = false;

        if (qlower_oom) {
            /* Publish an empty completed snapshot instead of dereferencing NULL qlower. */
        } else if (need_walk) {
            job.walk_gen = ++cache->walk_gen;
            completed_walk = !roots_alloc_failed;
            sym_gi_list gi = { 0 };
            for (size_t r = 0u; r < root_count && completed_walk; r++) {
                if (!roots[r] || !roots[r][0]) continue;
                size_t rlen = normalized_root_len(roots[r]);
                char *rclean = dup_str_n(roots[r], rlen);
                if (rclean) {
                    (void)walk_and_scan(&job, &gi, rclean, rlen, &completed_walk);
                    free(rclean);
                } else {
                    completed_walk = false;
                }
            }
            for (size_t g = 0u; g < gi.count; g++) free(gi.rules[g].pattern);
            free(gi.rules);
            if (completed_walk && !job_canceled(&job)) {
                full_completed = true;
            }
        } else if (qlen > 0u && can_narrow_from_prev(cache, qlower, qlen, exclude_path)) {
            job.narrowed = true;
            job_run_narrowed(&job);
            full_completed = !job_canceled(&job);
        } else {
            job_run_warm_full(&job);
            full_completed = !job_canceled(&job);
        }

        if (!job_canceled(&job)) {
            /* Materialize hits BEFORE pruning/compaction can shift file_idx or sym_idx. */
            wsap_symbol_hit *final_pub = materialize_sorted_hits(&job);
            bool mark_files_valid = false;
            if (need_walk && completed_walk) {
                pruned_any = cache_prune_unseen(cache, job.walk_gen);
                cache->walk_complete = true;
                cache->cached_files_gen = fgen;
                mark_files_valid = true;
            }
            bool compacted = cache_maybe_compact(cache);
            if (full_completed && !pruned_any && !compacted && qlen > 0u) {
                cache_commit_prev_matches(cache, &job);
            }
            job_publish_prebuilt(&job, final_pub, false, mark_files_valid, fgen, rgen);
        }

        for (size_t i = 0u; i < root_count; i++) free(roots[i]);
        free(roots);
        free(qlower_heap);
        free(exclude_path);
        free(query);
    }

    wsap_syntax_destroy(syn);
    return NULL;
}

wsap_symbol_index *wsap_symbol_index_create(void)
{
    pthread_once(&g_char_lut_once, init_char_mask_lut);
    wsap_symbol_index *idx = calloc(1u, sizeof(*idx));
    if (!idx) return NULL;
    if (pthread_mutex_init(&idx->mu, NULL) != 0) {
        free(idx);
        return NULL;
    }
    if (pthread_cond_init(&idx->cv, NULL) != 0) {
        pthread_mutex_destroy(&idx->mu);
        free(idx);
        return NULL;
    }
    atomic_init(&idx->atomic_query_gen, 0u);
    atomic_init(&idx->atomic_stop, false);
    idx->files_gen = 1u;
    idx->roots_gen = 1u;
    idx->cache.cached_roots_gen = 1u;
    if (pthread_create(&idx->thread, NULL, worker_main, idx) != 0) {
        pthread_cond_destroy(&idx->cv);
        pthread_mutex_destroy(&idx->mu);
        free(idx);
        return NULL;
    }
    idx->thread_started = true;
    return idx;
}

void wsap_symbol_index_destroy(wsap_symbol_index *idx)
{
    if (!idx) return;
    if (idx->thread_started) {
        pthread_mutex_lock(&idx->mu);
        idx->stop = true;
        idx->query_gen++;
        atomic_store_explicit(&idx->atomic_stop, true, memory_order_release);
        atomic_store_explicit(&idx->atomic_query_gen, idx->query_gen, memory_order_release);
        pthread_cond_signal(&idx->cv);
        pthread_mutex_unlock(&idx->mu);
        pthread_join(idx->thread, NULL);
    }
    sym_cache_destroy(&idx->cache);
    dirty_paths_clear_locked(idx);
    hits_free(idx->pub_hits, idx->pub_count);
    for (size_t i = 0u; i < idx->root_count; i++) free(idx->roots[i]);
    free(idx->roots);
    free(idx->query);
    free(idx->exclude_path);
    pthread_cond_destroy(&idx->cv);
    pthread_mutex_destroy(&idx->mu);
    free(idx);
}

static bool roots_match_locked(const wsap_symbol_index *idx,
                               const char *const *roots,
                               size_t eff_count)
{
    if (eff_count != idx->root_count) return false;
    for (size_t i = 0u; i < eff_count; i++) {
        const char *in_r = roots[i] ? roots[i] : "";
        size_t in_len = normalized_root_len(in_r);
        const char *cur_r = idx->roots[i] ? idx->roots[i] : "";
        size_t cur_len = strlen(cur_r);
        if (in_len != cur_len || (in_len > 0u && memcmp(in_r, cur_r, in_len) != 0)) {
            return false;
        }
    }
    return true;
}

void wsap_symbol_index_set_roots(wsap_symbol_index *idx,
                                 const char *const *roots,
                                 size_t root_count)
{
    if (!idx) return;
    size_t eff_count = (roots && root_count > 0u) ? root_count : 0u;

    pthread_mutex_lock(&idx->mu);
    if (roots_match_locked(idx, roots, eff_count)) {
        /* Preserve warm parsed symbol cache; schedule incremental stat refresh. */
        dirty_paths_clear_locked(idx);
        idx->files_gen++;
        idx->files_valid = false;
        idx->query_gen++;
        atomic_store_explicit(&idx->atomic_query_gen, idx->query_gen, memory_order_release);
        idx->has_job = false;
        hits_free(idx->pub_hits, idx->pub_count);
        idx->pub_hits = NULL;
        idx->pub_count = 0u;
        idx->pub_total_matched = 0u;
        idx->pub_scanning = false;
        idx->pub_partial = false;
        idx->pub_seq++;
        pthread_mutex_unlock(&idx->mu);
        return;
    }
    pthread_mutex_unlock(&idx->mu);

    char **copies = NULL;
    if (eff_count > 0u) {
        copies = calloc(eff_count, sizeof(*copies));
        if (!copies) return;
        for (size_t i = 0u; i < eff_count; i++) {
            const char *in_r = roots[i] ? roots[i] : "";
            size_t in_len = normalized_root_len(in_r);
            copies[i] = dup_str_n(in_r, in_len);
            if (!copies[i]) {
                for (size_t j = 0u; j < i; j++) free(copies[j]);
                free(copies);
                return;
            }
        }
    }

    pthread_mutex_lock(&idx->mu);
    bool identical_now = roots_match_locked(idx, (const char *const *)copies, eff_count);
    if (!identical_now) {
        for (size_t i = 0u; i < idx->root_count; i++) free(idx->roots[i]);
        free(idx->roots);
        idx->roots = copies;
        idx->root_count = copies ? eff_count : 0u;
        idx->roots_gen++;
        copies = NULL;
    }
    dirty_paths_clear_locked(idx);
    idx->files_gen++;
    idx->files_valid = false;
    idx->query_gen++;
    atomic_store_explicit(&idx->atomic_query_gen, idx->query_gen, memory_order_release);
    idx->has_job = false;
    hits_free(idx->pub_hits, idx->pub_count);
    idx->pub_hits = NULL;
    idx->pub_count = 0u;
    idx->pub_total_matched = 0u;
    idx->pub_scanning = false;
    idx->pub_partial = false;
    idx->pub_seq++;
    pthread_mutex_unlock(&idx->mu);

    if (copies) {
        for (size_t i = 0u; i < eff_count; i++) free(copies[i]);
        free(copies);
    }
}

void wsap_symbol_index_invalidate_files(wsap_symbol_index *idx)
{
    if (!idx) return;
    pthread_mutex_lock(&idx->mu);
    dirty_paths_clear_locked(idx);
    idx->files_gen++;
    idx->files_valid = false;
    pthread_mutex_unlock(&idx->mu);
}

void wsap_symbol_index_invalidate_path(wsap_symbol_index *idx,
                                       const char *path)
{
    if (!idx || !path || !path[0]) return;
    const char *slash = strrchr(path, '/');
    if (strcmp(slash ? slash + 1 : path, ".gitignore") == 0) {
        wsap_symbol_index_invalidate_files(idx);
        return;
    }
    pthread_mutex_lock(&idx->mu);
    /* Queue edits even during a refresh: the worker may already have passed this path. */
    for (size_t i = 0u; i < idx->dirty_count; i++) {
        if (strcmp(idx->dirty_paths[i], path) == 0) {
            pthread_mutex_unlock(&idx->mu);
            return;
        }
    }
    if (idx->dirty_count >= WSAP_SYM_MAX_DIRTY_PATHS) {
        dirty_paths_clear_locked(idx);
        idx->files_gen++;
        idx->files_valid = false;
        pthread_mutex_unlock(&idx->mu);
        return;
    }
    if (idx->dirty_count == idx->dirty_cap) {
        size_t ncap = idx->dirty_cap ? idx->dirty_cap * 2u : 8u;
        char **grown = realloc(idx->dirty_paths, ncap * sizeof(*grown));
        if (!grown) {
            dirty_paths_clear_locked(idx);
            idx->files_gen++;
            idx->files_valid = false;
            pthread_mutex_unlock(&idx->mu);
            return;
        }
        idx->dirty_paths = grown;
        idx->dirty_cap = ncap;
    }
    char *copy = dup_str(path);
    if (!copy) {
        dirty_paths_clear_locked(idx);
        idx->files_gen++;
        idx->files_valid = false;
        pthread_mutex_unlock(&idx->mu);
        return;
    }
    idx->dirty_paths[idx->dirty_count++] = copy;
    pthread_mutex_unlock(&idx->mu);
}

uint64_t wsap_symbol_index_query(wsap_symbol_index *idx,
                                 const char *query,
                                 const char *exclude_path)
{
    if (!idx) return 0u;
    char *qcopy = dup_str(query ? query : "");
    char *ecopy = (exclude_path && exclude_path[0]) ? dup_str(exclude_path) : NULL;
    if (!qcopy || (exclude_path && exclude_path[0] && !ecopy)) {
        free(qcopy);
        free(ecopy);
        return 0u;
    }
    pthread_mutex_lock(&idx->mu);
    free(idx->query);
    free(idx->exclude_path);
    idx->query = qcopy;
    idx->exclude_path = ecopy;
    idx->query_gen++;
    uint64_t gen = idx->query_gen;
    atomic_store_explicit(&idx->atomic_query_gen, gen, memory_order_release);
    idx->has_job = true;
    hits_free(idx->pub_hits, idx->pub_count);
    idx->pub_hits = NULL;
    idx->pub_count = 0u;
    idx->pub_total_matched = 0u;
    idx->pub_scanning = true;
    idx->pub_partial = false;
    idx->pub_query_gen = gen;
    idx->pub_seq++;
    pthread_cond_signal(&idx->cv);
    pthread_mutex_unlock(&idx->mu);
    return gen;
}

void wsap_symbol_index_cancel(wsap_symbol_index *idx)
{
    if (!idx) return;
    pthread_mutex_lock(&idx->mu);
    idx->query_gen++;
    atomic_store_explicit(&idx->atomic_query_gen, idx->query_gen, memory_order_release);
    idx->has_job = false;
    idx->pub_scanning = false;
    idx->pub_seq++;
    pthread_mutex_unlock(&idx->mu);
}

bool wsap_symbol_index_poll(wsap_symbol_index *idx,
                            uint64_t *last_seq,
                            wsap_symbol_snapshot *out)
{
    if (!idx || !last_seq || !out) return false;
    pthread_mutex_lock(&idx->mu);
    if (idx->pub_seq == *last_seq) {
        pthread_mutex_unlock(&idx->mu);
        return false;
    }
    size_t count = idx->pub_count;
    wsap_symbol_hit *cloned = hits_clone(idx->pub_hits, count);
    *out = (wsap_symbol_snapshot){
        .hits = cloned,
        .count = cloned ? count : 0u,
        .total_matched = idx->pub_total_matched,
        .scanning = idx->pub_scanning,
        .partial = idx->pub_partial,
        .query_gen = idx->pub_query_gen,
        .seq = idx->pub_seq,
    };
    *last_seq = idx->pub_seq;
    pthread_mutex_unlock(&idx->mu);
    return true;
}

void wsap_symbol_index_get_stats(wsap_symbol_index *idx,
                                 wsap_symbol_index_stats *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!idx) return;
    pthread_mutex_lock(&idx->mu);
    *out = idx->stats;
    pthread_mutex_unlock(&idx->mu);
}

void wsap_symbol_snapshot_free(wsap_symbol_snapshot *snap)
{
    if (!snap) return;
    hits_free(snap->hits, snap->count);
    memset(snap, 0, sizeof(*snap));
}
