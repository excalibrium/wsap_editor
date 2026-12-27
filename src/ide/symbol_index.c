#define _POSIX_C_SOURCE 200809L

#include "ide/symbol_index.h"

#include <ctype.h>
#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "editor/syntax.h"
#include "ide/search.h"

#define WSAP_SYM_MAX_SCAN_BYTES (4u * 1024u * 1024u)
#define WSAP_SYM_PUBLISH_NS     (25ULL * 1000000ULL)

typedef struct sym_file_entry {
    char *path;
    char *rel_path;
} sym_file_entry;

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

    bool stop;
    bool has_job;
    bool files_valid;
    uint64_t query_gen;
    uint64_t files_gen;

    char **roots;
    size_t root_count;
    char *query;
    char *exclude_path;

    /* Worker-owned file list cached across keystrokes within one modal session. */
    sym_file_entry *files;
    size_t file_count;
    size_t file_cap;
    uint64_t cached_files_gen;

    /* Published results guarded by mu. */
    wsap_symbol_hit *pub_hits;
    size_t pub_count;
    size_t pub_total_matched;
    bool pub_scanning;
    bool pub_partial;
    uint64_t pub_query_gen;
    uint64_t pub_seq;
};

static uint64_t monotonic_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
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

static void files_free(sym_file_entry *files, size_t count)
{
    if (!files) return;
    for (size_t i = 0u; i < count; i++) {
        free(files[i].path);
        free(files[i].rel_path);
    }
    free(files);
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
    while (*pat) {
        if (pat[0] == '*' && pat[1] == '*') {
            while (pat[0] == '*') pat++;
            if (pat[0] == '/') pat++;
            if (!*pat) return true;
            for (const char *s = str; *s; s++) {
                if (gi_glob(pat, s)) return true;
            }
            return gi_glob(pat, "");
        }
        if (*pat == '*') {
            pat++;
            for (const char *s = str; ; s++) {
                if (gi_glob(pat, s)) return true;
                if (!*s || *s == '/') break;
            }
            return false;
        }
        if (*pat == '?') {
            if (!*str || *str == '/') return false;
            pat++;
            str++;
            continue;
        }
        if (*pat != *str) return false;
        pat++;
        str++;
    }
    return *str == '\0';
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
    char *gi_path = join_path(dir_path, ".gitignore");
    if (!gi_path) return;
    FILE *fp = fopen(gi_path, "rb");
    free(gi_path);
    if (!fp) return;
    size_t dlen = strlen(dir_path);
    size_t base_len = dlen > root_len ? dlen - root_len : 0u;
    char line[1024];
    while (fgets(line, sizeof(line), fp)) {
        size_t len = strlen(line);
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

static bool file_contains_subseq_ci(const char *buf, size_t len, const unsigned char *qlower,
                                    size_t qlen)
{
    if (qlen == 0u) return true;
    size_t qi = 0u;
    for (size_t i = 0u; i < len; i++) {
        if ((unsigned char)tolower((unsigned char)buf[i]) == qlower[qi]) {
            qi++;
            if (qi == qlen) return true;
        }
    }
    return false;
}

static char *read_file_capped(const char *path, size_t max_bytes, size_t *out_len)
{
    struct stat st;
    if (!path || stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return NULL;
    if (st.st_size <= 0 || (size_t)st.st_size > max_bytes) return NULL;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    size_t sz = (size_t)st.st_size;
    char *buf = malloc(sz + 1u);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t n = fread(buf, 1u, sz, f);
    fclose(f);
    buf[n] = '\0';
    size_t probe = n < 4096u ? n : 4096u;
    if (memchr(buf, '\0', probe) != NULL) {
        free(buf);
        return NULL;
    }
    if (out_len) *out_len = n;
    return buf;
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

static bool hit_is_better(const wsap_symbol_hit *cand, const wsap_symbol_hit *other)
{
    return hit_cmp_desc(cand, other) < 0;
}

typedef struct scan_job {
    wsap_symbol_index *idx;
    uint64_t query_gen;
    uint64_t files_gen;
    char *query;
    unsigned char *qlower;
    size_t qlen;
    char *exclude_path;
    struct wsap_syntax *syn;
    wsap_symbol_hit *hits;
    size_t count;
    size_t cap;
    size_t total_matched;
    size_t max_hits;
    size_t worst_idx;
    bool has_worst;
    bool partial;
    uint64_t last_publish_ns;
} scan_job;

static bool push_top_hit(scan_job *job, const struct wsap_symbol *sym,
                         const char *path, const char *rel_path, int score)
{
    wsap_symbol_hit **hits = &job->hits;
    size_t *count = &job->count;
    size_t *cap = &job->cap;
    size_t max_hits = job->max_hits;
    wsap_symbol_hit cand = {
        .name = (char *)sym->name,
        .path = (char *)path,
        .rel_path = (char *)rel_path,
        .kind = sym->kind,
        .line = sym->start_line + 1u,
        .col = sym->start_col + 1u,
        .score = score,
    };

    if (*count < max_hits) {
        if (*count == *cap) {
            size_t ncap = *cap ? *cap * 2u : 64u;
            if (ncap > max_hits) ncap = max_hits;
            wsap_symbol_hit *grown = realloc(*hits, ncap * sizeof(*grown));
            if (!grown) return false;
            *hits = grown;
            *cap = ncap;
        }
        wsap_symbol_hit *dst = &(*hits)[*count];
        dst->name = dup_str(sym->name);
        dst->path = dup_str(path);
        dst->rel_path = dup_str(rel_path);
        dst->kind = sym->kind;
        dst->line = sym->start_line + 1u;
        dst->col = sym->start_col + 1u;
        dst->score = score;
        if (!dst->name || !dst->path || !dst->rel_path) {
            hit_clear(dst);
            return false;
        }
        (*count)++;
        job->has_worst = false;
        return true;
    }

    if (job->has_worst && !hit_is_better(&cand, &(*hits)[job->worst_idx])) {
        return true;
    }
    if (!job->has_worst) {
        size_t worst = 0u;
        for (size_t i = 1u; i < *count; i++) {
            if (hit_cmp_desc(&(*hits)[i], &(*hits)[worst]) > 0) {
                worst = i;
            }
        }
        job->worst_idx = worst;
        job->has_worst = true;
    }
    if (!hit_is_better(&cand, &(*hits)[job->worst_idx])) {
        return true;
    }
    char *nc = dup_str(sym->name);
    char *pc = dup_str(path);
    char *rc = dup_str(rel_path);
    if (!nc || !pc || !rc) {
        free(nc);
        free(pc);
        free(rc);
        return false;
    }
    hit_clear(&(*hits)[job->worst_idx]);
    (*hits)[job->worst_idx] = (wsap_symbol_hit){
        .name = nc,
        .path = pc,
        .rel_path = rc,
        .kind = sym->kind,
        .line = sym->start_line + 1u,
        .col = sym->start_col + 1u,
        .score = score,
    };
    job->has_worst = false;
    return true;
}

static bool job_canceled(scan_job *job)
{
    pthread_mutex_lock(&job->idx->mu);
    bool cancel = job->idx->stop || job->idx->query_gen != job->query_gen;
    pthread_mutex_unlock(&job->idx->mu);
    return cancel;
}

static void job_publish(scan_job *job, bool scanning)
{
    if (job->count > 1u) {
        qsort(job->hits, job->count, sizeof(*job->hits), hit_cmp_desc);
        job->worst_idx = job->count - 1u;
        job->has_worst = (job->count == job->max_hits);
    }
    wsap_symbol_hit *cloned = hits_clone(job->hits, job->count);
    pthread_mutex_lock(&job->idx->mu);
    if (!job->idx->stop && job->idx->query_gen == job->query_gen) {
        hits_free(job->idx->pub_hits, job->idx->pub_count);
        job->idx->pub_hits = cloned;
        job->idx->pub_count = cloned ? job->count : 0u;
        job->idx->pub_total_matched = job->total_matched;
        job->idx->pub_scanning = scanning;
        job->idx->pub_partial = job->partial;
        job->idx->pub_query_gen = job->query_gen;
        job->idx->pub_seq++;
        cloned = NULL;
    }
    pthread_mutex_unlock(&job->idx->mu);
    hits_free(cloned, job->count);
    job->last_publish_ns = monotonic_ns();
}

static void job_scan_file(scan_job *job, const char *path, const char *rel_path)
{
    if (job->exclude_path && strcmp(path, job->exclude_path) == 0) {
        return;
    }
    size_t len = 0u;
    char *buf = read_file_capped(path, WSAP_SYM_MAX_SCAN_BYTES, &len);
    if (!buf) return;

    enum wsap_lang lang = wsap_lang_detect(path, buf);
    if (lang == WSAP_LANG_PLAIN) {
        free(buf);
        return;
    }
    /* Fast subsequence reject skips non-matching files before lexing/parsing. */
    if (job->qlen > 0u && !file_contains_subseq_ci(buf, len, job->qlower, job->qlen)) {
        free(buf);
        return;
    }

    if (job->syn) {
        wsap_syntax_set_lang(job->syn, lang);
        if (wsap_syntax_parse(job->syn, buf, len)) {
            size_t total = wsap_syntax_symbols(job->syn, NULL, 0u);
            if (total > 0u) {
                struct wsap_symbol *syms = calloc(total, sizeof(*syms));
                if (syms) {
                    size_t got = wsap_syntax_symbols(job->syn, syms, total);
                    for (size_t i = 0u; i < got; i++) {
                        if (job->qlen == 0u) {
                            job->total_matched++;
                            (void)push_top_hit(job, &syms[i], path, rel_path, 0);
                            if (job->count >= job->max_hits) {
                                job->partial = true;
                                break;
                            }
                        } else {
                            int score = wsap_fuzzy_score(job->query, syms[i].name, NULL, 0u, NULL);
                            if (score >= 0) {
                                job->total_matched++;
                                (void)push_top_hit(job, &syms[i], path, rel_path, score);
                            }
                        }
                    }
                    free(syms);
                }
            }
        }
    }
    free(buf);

    uint64_t now = monotonic_ns();
    if (now - job->last_publish_ns >= WSAP_SYM_PUBLISH_NS) {
        job_publish(job, true);
    }
}

static void record_file(wsap_symbol_index *idx, const char *path, const char *rel)
{
    if (idx->file_count == idx->file_cap) {
        size_t ncap = idx->file_cap ? idx->file_cap * 2u : 256u;
        sym_file_entry *grown = realloc(idx->files, ncap * sizeof(*grown));
        if (!grown) return;
        idx->files = grown;
        idx->file_cap = ncap;
    }
    char *pc = dup_str(path);
    char *rc = dup_str(rel);
    if (!pc || !rc) {
        free(pc);
        free(rc);
        return;
    }
    idx->files[idx->file_count++] = (sym_file_entry){ .path = pc, .rel_path = rc };
}

static bool walk_and_scan(scan_job *job, sym_gi_list *gi, const char *dir_path,
                          size_t root_len, bool *completed_walk)
{
    if (job_canceled(job)) {
        *completed_walk = false;
        return false;
    }
    if (job->qlen == 0u && job->count >= job->max_hits) {
        job->partial = true;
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

        char *full = join_path(dir_path, name);
        if (!full) continue;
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
        const char *rel = full + root_len;
        while (*rel == '/') rel++;
        if (gi_ignored(gi, rel, name, is_dir)) {
            free(full);
            continue;
        }
        if (is_dir) {
            keep_going = walk_and_scan(job, gi, full, root_len, completed_walk);
        } else {
            record_file(job->idx, full, rel[0] ? rel : full);
            job_scan_file(job, full, rel[0] ? rel : full);
            if (job->qlen == 0u && job->count >= job->max_hits) {
                job->partial = true;
                *completed_walk = false;
                keep_going = false;
            }
        }
        free(full);
    }

    closedir(dir);
    while (gi->count > saved_gi) free(gi->rules[--gi->count].pattern);
    return keep_going;
}

static void *worker_main(void *arg)
{
    wsap_symbol_index *idx = arg;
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
        char *query = dup_str(idx->query ? idx->query : "");
        char *exclude_path = idx->exclude_path ? dup_str(idx->exclude_path) : NULL;
        bool need_walk = (!idx->files_valid || idx->cached_files_gen != fgen);
        char **roots = NULL;
        size_t root_count = 0u;
        if (need_walk && idx->root_count > 0u) {
            roots = calloc(idx->root_count, sizeof(*roots));
            if (roots) {
                root_count = idx->root_count;
                for (size_t i = 0u; i < root_count; i++) {
                    roots[i] = dup_str(idx->roots[i]);
                }
            }
        }
        pthread_mutex_unlock(&idx->mu);

        size_t qlen = query ? strlen(query) : 0u;
        unsigned char *qlower = qlen > 0u ? malloc(qlen) : NULL;
        if (qlower) {
            for (size_t i = 0u; i < qlen; i++) {
                qlower[i] = (unsigned char)tolower((unsigned char)query[i]);
            }
        }

        scan_job job = {
            .idx = idx,
            .query_gen = qgen,
            .files_gen = fgen,
            .query = query ? query : "",
            .qlower = qlower,
            .qlen = qlen,
            .exclude_path = exclude_path,
            .syn = syn,
            .max_hits = qlen == 0u ? WSAP_SYMBOL_INDEX_PREVIEW_LIMIT
                                   : WSAP_SYMBOL_INDEX_DEFAULT_MAX_HITS,
            .last_publish_ns = monotonic_ns(),
        };

        if (need_walk) {
            files_free(idx->files, idx->file_count);
            idx->files = NULL;
            idx->file_count = 0u;
            idx->file_cap = 0u;

            bool completed_walk = true;
            sym_gi_list gi = { 0 };
            for (size_t r = 0u; r < root_count && completed_walk; r++) {
                if (!roots[r] || !roots[r][0]) continue;
                size_t rlen = strlen(roots[r]);
                while (rlen > 1u && roots[r][rlen - 1u] == '/') rlen--;
                char *rclean = dup_str_n(roots[r], rlen);
                if (rclean) {
                    (void)walk_and_scan(&job, &gi, rclean, rlen, &completed_walk);
                    free(rclean);
                }
            }
            for (size_t g = 0u; g < gi.count; g++) free(gi.rules[g].pattern);
            free(gi.rules);

            if (completed_walk) {
                pthread_mutex_lock(&idx->mu);
                if (idx->files_gen == fgen) {
                    idx->files_valid = true;
                    idx->cached_files_gen = fgen;
                }
                pthread_mutex_unlock(&idx->mu);
            }
        } else {
            for (size_t i = 0u; i < idx->file_count; i++) {
                if (job_canceled(&job)) break;
                job_scan_file(&job, idx->files[i].path, idx->files[i].rel_path);
                if (job.qlen == 0u && job.count >= job.max_hits) {
                    job.partial = (i + 1u < idx->file_count);
                    break;
                }
            }
        }

        if (!job_canceled(&job)) {
            job_publish(&job, false);
        }

        hits_free(job.hits, job.count);
        for (size_t i = 0u; i < root_count; i++) free(roots[i]);
        free(roots);
        free(qlower);
        free(exclude_path);
        free(query);
    }

    wsap_syntax_destroy(syn);
    return NULL;
}

wsap_symbol_index *wsap_symbol_index_create(void)
{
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
    idx->files_gen = 1u;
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
        pthread_cond_signal(&idx->cv);
        pthread_mutex_unlock(&idx->mu);
        pthread_join(idx->thread, NULL);
    }
    files_free(idx->files, idx->file_count);
    hits_free(idx->pub_hits, idx->pub_count);
    for (size_t i = 0u; i < idx->root_count; i++) free(idx->roots[i]);
    free(idx->roots);
    free(idx->query);
    free(idx->exclude_path);
    pthread_cond_destroy(&idx->cv);
    pthread_mutex_destroy(&idx->mu);
    free(idx);
}

void wsap_symbol_index_set_roots(wsap_symbol_index *idx,
                                 const char *const *roots,
                                 size_t root_count)
{
    if (!idx) return;
    char **copies = NULL;
    if (roots && root_count > 0u) {
        copies = calloc(root_count, sizeof(*copies));
        if (!copies) return;
        for (size_t i = 0u; i < root_count; i++) {
            copies[i] = dup_str(roots[i] ? roots[i] : "");
            if (!copies[i]) {
                for (size_t j = 0u; j < i; j++) free(copies[j]);
                free(copies);
                return;
            }
        }
    }
    pthread_mutex_lock(&idx->mu);
    for (size_t i = 0u; i < idx->root_count; i++) free(idx->roots[i]);
    free(idx->roots);
    idx->roots = copies;
    idx->root_count = copies ? root_count : 0u;
    idx->files_gen++;
    idx->files_valid = false;
    idx->query_gen++;
    idx->has_job = false;
    hits_free(idx->pub_hits, idx->pub_count);
    idx->pub_hits = NULL;
    idx->pub_count = 0u;
    idx->pub_total_matched = 0u;
    idx->pub_scanning = false;
    idx->pub_partial = false;
    idx->pub_seq++;
    pthread_mutex_unlock(&idx->mu);
}

void wsap_symbol_index_invalidate_files(wsap_symbol_index *idx)
{
    if (!idx) return;
    pthread_mutex_lock(&idx->mu);
    idx->files_gen++;
    idx->files_valid = false;
    pthread_mutex_unlock(&idx->mu);
}

uint64_t wsap_symbol_index_query(wsap_symbol_index *idx,
                                 const char *query,
                                 const char *exclude_path)
{
    if (!idx) return 0u;
    char *qcopy = dup_str(query ? query : "");
    char *ecopy = (exclude_path && exclude_path[0]) ? dup_str(exclude_path) : NULL;
    pthread_mutex_lock(&idx->mu);
    free(idx->query);
    free(idx->exclude_path);
    idx->query = qcopy;
    idx->exclude_path = ecopy;
    idx->query_gen++;
    uint64_t gen = idx->query_gen;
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

void wsap_symbol_snapshot_free(wsap_symbol_snapshot *snap)
{
    if (!snap) return;
    hits_free(snap->hits, snap->count);
    memset(snap, 0, sizeof(*snap));
}
