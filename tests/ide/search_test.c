#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "ide/search.h"
#include "editor/text.h"
#include "../test_support.h"

static void test_buffer_search_and_replace(void)
{
    const char *text = "foo fooBar FOO foo_bar foo\nitem-12 item-34\n";
    size_t tlen = strlen(text);
    char err[128] = { 0 };
    wsap_search_match *m = NULL;
    size_t count = 0u;

    wsap_search_options opts = { .case_sensitive = true, .whole_word = true };
    assert(wsap_search_buffer(text, tlen, "foo", &opts, &m, &count, err, sizeof(err)));
    assert(count == 2u);
    assert(m[0].start == 0u && m[0].end == 3u);
    assert(m[1].start == 23u && m[1].end == 26u);
    free(m);

    opts.case_sensitive = false;
    assert(wsap_search_buffer(text, tlen, "foo", &opts, &m, &count, err, sizeof(err)));
    assert(count == 3u);
    free(m);

    opts.case_sensitive = true;
    opts.whole_word = false;
    opts.regex = true;
    size_t out_len = 0u;
    size_t rep_count = 0u;
    char *res;
#ifdef WSAP_HAS_PCRE2
    res = wsap_search_replace_all(text, tlen, "item-([0-9]+)", "num:$1", &opts,
                                        &out_len, &rep_count, err, sizeof(err));
    assert(res != NULL);
    assert(rep_count == 2u);
    assert(strstr(res, "num:12 num:34") != NULL);
    free(res);

    bool replaced = false;
    res = wsap_search_replace_one(text, tlen, "item-([0-9]+)", "id=$1", &opts, 0u,
                                  &out_len, &replaced, err, sizeof(err));
    assert(res != NULL && replaced);
    assert(strstr(res, "id=12 item-34") != NULL);
    free(res);

    res = wsap_search_replace_one(text, tlen, "item-([0-9]+)", "id=$1", &opts, 30u,
                                  &out_len, &replaced, err, sizeof(err));
    assert(res != NULL && replaced);
    assert(strstr(res, "item-12 id=34") != NULL);
    free(res);

    opts.whole_word = true;
    res = wsap_search_replace_all("ab12 ab123", 10u, "ab([0-9]+)", "X$1", &opts,
                                  &out_len, &rep_count, err, sizeof(err));
    assert(res != NULL && rep_count == 2u && strcmp(res, "X12 X123") == 0);
    free(res);

#else
    /* Without PCRE2 both patterns and backreferences are literal. */
    res = wsap_search_replace_all("abc .*", 6, ".*", "$1", &opts,
                                  &out_len, &rep_count, err, sizeof(err));
    assert(res && !strcmp(res, "abc $1") && rep_count == 1 && out_len == 6);
    free(res);
#endif
    opts.regex = false;
    opts.whole_word = false;
    res = wsap_search_replace_all("a b a", 5u, "a", "$1", &opts,
                                  &out_len, &rep_count, err, sizeof(err));
    assert(res != NULL && rep_count == 2u && strcmp(res, "$1 b $1") == 0);
    free(res);

#ifdef WSAP_HAS_PCRE2
    opts.regex = true;
    assert(wsap_search_buffer("line1\nline2", 11u, "^", &opts, &m, &count, err, sizeof(err)));
    assert(count == 2u);
    free(m);

    assert(!wsap_search_buffer(text, tlen, "[unclosed", &opts, &m, &count, err, sizeof(err)));
    assert(err[0] != '\0');
#else
    opts.regex = true;
    assert(wsap_search_buffer("[unclosed", 9, "[unclosed", &opts, &m, &count, err, sizeof(err)));
    assert(count == 1 && m[0].start == 0 && m[0].end == 9);
    free(m);
#endif
}

static void test_preserve_case(void)
{
    const char text[] = "cat CAT Cat cAt catfish";
    wsap_search_options opts = {.whole_word = true, .preserve_case = true};
    char error[120];
    size_t length, count;
    char *out = wsap_search_replace_all(text, strlen(text), "cat", "doG", &opts, &length, &count,
                                        error, sizeof(error));
    assert(out && !strcmp(out, "dog DOG Dog doG catfish"));
    assert(count == 4 && length == strlen(out));
    free(out);
    bool replaced;
    out = wsap_search_replace_one(text, strlen(text), "cat", "x_y", &opts, 4, &length,
                                   &replaced, error, sizeof(error));
    assert(replaced && out && !strcmp(out, "cat X_Y Cat cAt catfish") && length == strlen(out));
    free(out);
    out = wsap_search_replace_one(text, strlen(text), "cat", "_word2", &opts, 8, &length,
                                   &replaced, error, sizeof(error));
    assert(replaced && out && !strcmp(out, "cat CAT _Word2 cAt catfish") && length == strlen(out));
    free(out);
    out = wsap_search_replace_one(text, strlen(text), "cat", "dog", &opts, SIZE_MAX,
                                   &length, &replaced, error, sizeof(error));
    assert(!replaced && out && !strcmp(out, text));
    free(out);
    out = wsap_search_replace_all("CAT Cat", 7, "cat", "café", &opts, NULL, &count, NULL, 0);
    assert(out && !strcmp(out, "café café") && count == 2);
    free(out);
    out = wsap_search_replace_all("CAFÉ", strlen("CAFÉ"), "CAFÉ", "dog", &opts, NULL, NULL, NULL, 0);
    assert(out && !strcmp(out, "dog"));
    free(out);
    out = wsap_search_replace_all("A a", 3, "a", "", &opts, &length, &count, NULL, 0);
    assert(out && !strcmp(out, " ") && count == 2 && length == 1);
    free(out);
    opts.preserve_case = false;
    opts.whole_word = false;
    const char bytes[] = {'A', 'a', '@', '`', 0, 'A', (char)0xe1};
    out = wsap_search_replace_all(bytes, sizeof(bytes), "A", "B", &opts, &length, &count, NULL, 0);
    assert(out && length == sizeof(bytes) && count == 3 && !memcmp(out, "BB@`\0B\xe1", length + 1));
    free(out);
    out = wsap_search_replace_all(bytes, sizeof(bytes), "@", "-", &opts, &length, &count, NULL, 0);
    assert(out && count == 1 && !memcmp(out, "Aa-`\0A\xe1", length + 1));
    free(out);
    opts.whole_word = true;
    out = wsap_search_replace_all(text, strlen(text), "cat", "dog", &opts, &length, &count, NULL, 0);
    assert(out && !strcmp(out, "dog dog dog dog catfish") && count == 4);
    free(out);
#ifdef WSAP_HAS_PCRE2
    opts.regex = opts.preserve_case = true;
    out = wsap_search_replace_all(text, strlen(text), "(cat)", "$1-Dog", &opts,
                                   &length, &count, error, sizeof(error));
    assert(out && !strcmp(out, "cat-Dog CAT-Dog Cat-Dog cAt-Dog catfish") && count == 4);
    free(out);
#endif
}

static void test_history_ring(void)
{
    wsap_search_history h;
    wsap_search_history_init(&h);
    assert(wsap_search_history_prev(&h) == NULL);
    wsap_search_history_push(&h, "alpha");
    wsap_search_history_push(&h, "alpha");
    wsap_search_history_push(&h, "beta");
    wsap_search_history_push(&h, "gamma");

    assert(strcmp(wsap_search_history_prev(&h), "gamma") == 0);
    assert(strcmp(wsap_search_history_prev(&h), "beta") == 0);
    assert(strcmp(wsap_search_history_prev(&h), "alpha") == 0);
    assert(strcmp(wsap_search_history_next(&h), "beta") == 0);
    assert(strcmp(wsap_search_history_next(&h), "gamma") == 0);
    assert(wsap_search_history_next(&h) == NULL);
    wsap_search_history_clear(&h);
}

static void test_project_search(const char *root_base)
{
    char root[PATH_MAX];
    char path[PATH_MAX];
    test_path_join(root, sizeof(root), root_base, "repo");
    test_path_join(path, sizeof(path), root, ".git");
    test_mkdir_p(path);
    test_path_join(path, sizeof(path), root, "src");
    test_mkdir_p(path);

    test_path_join(path, sizeof(path), root, ".gitignore");
    test_write_string(path, "*.log\nbuild/\n");
    test_path_join(path, sizeof(path), root, "src/a.c");
    test_write_string(path, "hello needle world\nsecond line\n");
    test_path_join(path, sizeof(path), root, "debug.log");
    test_write_string(path, "needle in log\n");
    test_path_join(path, sizeof(path), root, ".git/config");
    test_write_string(path, "needle in git\n");
    const char bin[] = { 'a', 'b', '\0', 'n', 'e', 'e', 'd', 'l', 'e' };
    test_path_join(path, sizeof(path), root, "src/blob.bin");
    test_write_file(path, bin, sizeof(bin));

    wsap_search_options opts = { .case_sensitive = true };
    wsap_project_search_hit *hits = NULL;
    size_t count = 0u;
    char err[128] = { 0 };
    assert(wsap_search_project(root, "needle", &opts, 0u, NULL, &hits, &count, err, sizeof(err)));
    assert(count == 1u);
    assert(strstr(hits[0].path, "a.c") != NULL);
    assert(hits[0].line == 1u && hits[0].col == 7u && hits[0].len == 6u);
    wsap_search_project_hits_free(hits, count);

    opts.include_ignored = true;
    assert(wsap_search_project(root, "needle", &opts, 0u, NULL, &hits, &count, err, sizeof(err)));
    assert(count == 2u);
    wsap_search_project_hits_free(hits, count);

    volatile bool cancel = true;
    assert(wsap_search_project(root, "needle", &opts, 0u, &cancel, &hits, &count, err, sizeof(err)));
    assert(count == 0u);
    wsap_search_project_hits_free(hits, count);
}

static void wait_search_job_done(const wsap_search_job *job)
{
    const struct timespec nap = { 0, 2 * 1000 * 1000 };
    for (int i = 0; i < 5000; i++) {
        if (wsap_search_job_is_done(job)) {
            return;
        }
        (void)nanosleep(&nap, NULL);
    }
    fprintf(stderr, "search_test: timed out waiting for search worker\n");
    abort();
}

static void test_async_search_job(const char *root_base)
{
    char root[PATH_MAX];
    test_path_join(root, sizeof(root), root_base, "repo");
    const char *roots[1] = { root };
    wsap_search_options opts = { .case_sensitive = true };

    wsap_search_job *job = wsap_search_job_start(roots, 1u, "needle", &opts, 0u, 7u);
    assert(job != NULL);
    assert(wsap_search_job_generation(job) == 7u);
    wait_search_job_done(job);
    wsap_search_job_result res = { 0 };
    assert(wsap_search_job_finish(job, &res));
    assert(!res.cancelled && res.ok && res.generation == 7u && res.count == 1u);
    wsap_search_project_hits_free(res.hits, res.count);

    job = wsap_search_job_start(roots, 1u, "needle", &opts, 0u, 8u);
    assert(job != NULL);
    wsap_search_job_cancel(job);
    assert(!wsap_search_job_is_done(NULL));
    memset(&res, 0, sizeof(res));
    assert(wsap_search_job_finish(job, &res));
    assert(res.cancelled && res.generation == 8u);
    wsap_search_project_hits_free(res.hits, res.count);

    job = wsap_search_job_start(roots, 1u, "needle", &opts, 0u, 9u);
    assert(job != NULL);
    wsap_search_job_destroy(job);
    wsap_search_job_cancel(NULL);
    wsap_search_job_destroy(NULL);
    assert(wsap_search_job_generation(NULL) == 0u);
}

static void test_dense_project_search(const char *root_base)
{
    char root[PATH_MAX];
    char path[PATH_MAX];
    test_path_join(root, sizeof(root), root_base, "dense");
    test_mkdir_p(root);
    test_path_join(path, sizeof(path), root, "dense.txt");

    /* Exercise the exact preview limit, a one-byte overflow, and a long line. */
    const size_t third = 240u + 2u + 241u + 2u;
    const size_t len = third + 1024u * 1024u;
    char *text = malloc(len);
    assert(text);
    memset(text, 'x', third);
    memcpy(text + 180u, "@A", 2u);
    memcpy(text + 240u, "\r\n", 2u);
    memcpy(text + 242u + 180u, "@A", 2u);
    memcpy(text + third - 2u, "\r\n", 2u);
    for (size_t i = third; i < len; i += 2u) {
        memcpy(text + i, "@A", 2u);
    }
    test_write_file(path, text, len);

    const char *roots[] = { root };
    const struct {
        const char *query;
        wsap_search_options opts;
        size_t shift;
    } cases[] = {
        { "@A", { .case_sensitive = true }, 0u },
        { "@a", { 0 }, 0u },
        { "a", { 0 }, 1u },
#ifdef WSAP_HAS_PCRE2
        { "@[A-Z]", { .regex = true }, 0u },
#else
        { "@A", { .regex = true }, 0u },
#endif
    };
    for (size_t q = 0u; q < sizeof(cases) / sizeof(cases[0]); q++) {
        wsap_search_job *job = wsap_search_job_start(roots, 1u, cases[q].query,
                                                      &cases[q].opts, 128u, q);
        assert(job);
        wait_search_job_done(job);
        wsap_search_job_result res = { 0 };
        assert(wsap_search_job_finish(job, &res));
        assert(res.ok && res.truncated && res.count == 128u);
        size_t shift = cases[q].shift;
        for (size_t i = 0u; i < res.count; i++) {
            const wsap_project_search_hit *hit = &res.hits[i];
            size_t line_start = i == 0u ? 0u : (i == 1u ? 242u : third);
            size_t pos = (i < 2u ? 180u : (i - 2u) * 2u) + shift;
            assert(hit->line == (i < 2u ? i + 1u : 3u));
            assert(hit->col == pos + 1u && hit->offset == line_start + pos);
            assert(hit->len == 2u - shift);
            size_t start = i > 0u && pos > 120u ? pos - 120u : 0u;
            size_t plen = i == 1u ? 241u - start : 240u;
            assert(hit->preview_offset == pos - start);
            assert(strlen(hit->preview) == plen);
            assert(memcmp(hit->preview, text + line_start + start, plen) == 0);
        }
        wsap_search_project_hits_free(res.hits, res.count);
    }
    free(text);

    /* Both ends of the raw preview cut through three-byte characters. */
    char unicode[420];
    memset(unicode, 'x', sizeof(unicode));
    memcpy(unicode + 79u, "\xe2\x98\x83", 3);
    memcpy(unicode + 200u, "token", 5);
    memcpy(unicode + 321u, "\xe2\x98\x83", 3);
    test_write_file(path, unicode, sizeof(unicode));
    wsap_project_search_hit *unicode_hits = NULL;
    size_t unicode_count = 0;
    assert(wsap_search_project(root, "token", NULL, 1u, NULL,
                               &unicode_hits, &unicode_count, NULL, 0u));
    assert(unicode_count == 1u && unicode_hits[0].preview_offset == 118u);
    assert(strlen(unicode_hits[0].preview) == 239u);
    assert(memcmp(unicode_hits[0].preview, unicode + 82u, 239u) == 0);
    wsap_search_project_hits_free(unicode_hits, unicode_count);

#ifdef WSAP_HAS_PCRE2
    /* A suffix that exceeds the regex match limit must not discard a full result set. */
    test_write_string(path, "@A@A@Abbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb!");
    wsap_search_options opts = { .regex = true };
    wsap_project_search_hit *hits = NULL;
    size_t count = 0u;
    assert(wsap_search_project(root, "(*LIMIT_MATCH=100)@A|(b+)+$", &opts, 2u, NULL,
                               &hits, &count, NULL, 0u));
    assert(count == 2u && hits[0].offset == 0u && hits[1].offset == 2u);
    wsap_search_project_hits_free(hits, count);
#endif
}

/* ---------- Reference original fuzzy matcher for differential tests ---------- */

static bool ref_is_sep_char(unsigned char c)
{
    return c == '/' || c == '\\' || c == '_' || c == '-' || c == '.' || c == ' ';
}

static int ref_char_match_bonus(const char *cand, size_t ci, char qc)
{
    unsigned char cc = (unsigned char)cand[ci];
    int bonus = (cand[ci] == qc) ? 3 : 0;
    if (ci == 0u) {
        bonus += 20;
    } else {
        unsigned char prev = (unsigned char)cand[ci - 1u];
        if (prev == '/' || prev == '\\') {
            bonus += 22;
        } else if (ref_is_sep_char(prev)) {
            bonus += 15;
        } else if (islower(prev) && isupper(cc)) {
            bonus += 15;
        }
    }
    return bonus;
}

static int ref_fuzzy_score(const char *query,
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
                    int b = ref_char_match_bonus(candidate, j, query[i]);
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
            score += ref_char_match_bonus(candidate, ci, query[qi]);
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

static void assert_fuzzy_equiv(const char *query, const char *candidate, size_t max_pos)
{
    uint32_t ref_pos[128];
    uint32_t got_pos[128];
    assert(max_pos <= 128u);
    memset(ref_pos, 0xA5, sizeof(ref_pos));
    memset(got_pos, 0x5A, sizeof(got_pos));

    size_t ref_cnt = 999u;
    size_t got_cnt = 999u;
    int ref_score = ref_fuzzy_score(query, candidate, ref_pos, max_pos, &ref_cnt);
    int got_score = wsap_fuzzy_score(query, candidate, got_pos, max_pos, &got_cnt);

    if (ref_score != got_score || ref_cnt != got_cnt) {
        fprintf(stderr,
                "fuzzy mismatch (with pos): q=\"%s\" c=\"%s\" max_pos=%zu "
                "ref=(score=%d cnt=%zu) got=(score=%d cnt=%zu)\n",
                query ? query : "<NULL>", candidate ? candidate : "<NULL>",
                max_pos, ref_score, ref_cnt, got_score, got_cnt);
        abort();
    }
    if (ref_score >= 0) {
        for (size_t i = 0u; i < ref_cnt; i++) {
            if (ref_pos[i] != got_pos[i]) {
                fprintf(stderr,
                        "fuzzy pos mismatch: q=\"%s\" c=\"%s\" idx=%zu ref=%u got=%u\n",
                        query ? query : "<NULL>", candidate ? candidate : "<NULL>",
                        i, ref_pos[i], got_pos[i]);
                abort();
            }
        }
    }

    size_t got_cnt_null = 999u;
    int got_score_null = wsap_fuzzy_score(query, candidate, NULL, max_pos, &got_cnt_null);
    if (got_score_null != ref_score || got_cnt_null != ref_cnt) {
        fprintf(stderr,
                "fuzzy mismatch (NULL pos, non-NULL cnt): q=\"%s\" c=\"%s\" "
                "ref=(score=%d cnt=%zu) got=(score=%d cnt=%zu)\n",
                query ? query : "<NULL>", candidate ? candidate : "<NULL>",
                ref_score, ref_cnt, got_score_null, got_cnt_null);
        abort();
    }

    int got_score_hot = wsap_fuzzy_score(query, candidate, NULL, 0u, NULL);
    if (got_score_hot != ref_score) {
        fprintf(stderr,
                "fuzzy mismatch (hot path NULL/0): q=\"%s\" c=\"%s\" ref=%d got=%d\n",
                query ? query : "<NULL>", candidate ? candidate : "<NULL>",
                ref_score, got_score_hot);
        abort();
    }

    size_t got_cnt_zero = 999u;
    int got_score_zero = wsap_fuzzy_score(query, candidate, got_pos, 0u, &got_cnt_zero);
    if (got_score_zero != ref_score || got_cnt_zero != 0u) {
        fprintf(stderr,
                "fuzzy mismatch (max_pos=0): q=\"%s\" c=\"%s\" ref=%d got=%d cnt=%zu\n",
                query ? query : "<NULL>", candidate ? candidate : "<NULL>",
                ref_score, got_score_zero, got_cnt_zero);
        abort();
    }
}

static uint32_t xorshift32(uint32_t *state)
{
    uint32_t x = *state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *state = x;
    return x;
}

static void test_fuzzy_score(void)
{
    uint32_t pos[16];
    size_t pcount = 0u;
    int s_exact = wsap_fuzzy_score("km", "src/ide/keymap.c", pos, 16u, &pcount);
    int s_loose = wsap_fuzzy_score("km", "ask_something.txt", pos, 16u, &pcount);
    int s_miss = wsap_fuzzy_score("zzz", "src/ide/keymap.c", pos, 16u, &pcount);
    int s_camel = wsap_fuzzy_score("fb", "fooBar", pos, 16u, &pcount);
    assert(s_exact >= 0 && s_loose >= 0 && s_camel >= 0);
    assert(s_camel > s_loose);
    assert(s_miss < 0);

    int s_bound = wsap_fuzzy_score("fb", "foo_bar", pos, 16u, &pcount);
    assert(s_bound > s_loose);
    assert(pcount == 2u && pos[0] == 0u && pos[1] == 4u);

    /* Curated edge cases: NULL, empty, non-matches, separators, camelCase,
     * exact-case bonus, repeated chars, tie-breaking, non-letter ASCII & UTF-8. */
    assert_fuzzy_equiv(NULL, "abc", 16u);
    assert_fuzzy_equiv("abc", NULL, 16u);
    assert_fuzzy_equiv(NULL, NULL, 16u);
    assert_fuzzy_equiv("", "", 16u);
    assert_fuzzy_equiv("", "src/ide/search.c", 16u);
    assert_fuzzy_equiv("a", "", 16u);
    assert_fuzzy_equiv("abcd", "abc", 16u);
    assert_fuzzy_equiv("zzz", "src/ide/keymap.c", 16u);
    assert_fuzzy_equiv("ba", "ab", 16u);

    static const char *const edge_cases[][2] = {
        { "a", "a" },
        { "a", "A" },
        { "A", "a" },
        { "a", "ba" },
        { "a", "a/a" },
        { "a", "xa/a" },
        { "a", "x_a/A" },
        { "a", "xA/a" },
        { "a", "xxxxxxxxxxxx/a" },
        { "a", "xxxxxxxxxxxxx/a" },
        { "a", "xxxxxxxxxxxxxx/a" },
        { "km", "src/ide/keymap.c" },
        { "km", "ask_something.txt" },
        { "KM", "src/ide/keymap.c" },
        { "KM", "km/KM" },
        { "fb", "fooBar" },
        { "fb", "foo_bar" },
        { "fb", "foo_bar/fooBar/fb" },
        { "fB", "foo_bar/fooBar/fB" },
        { "abc", "abc" },
        { "abc", "a/b\\c_a-b.c a b c" },
        { "abc", "axbxc_abc_a_b_c" },
        { "abc", "abxaxc" },
        { "ab", "axxxbxxxaxxx" },
        { "ab", "a_b/a_b" },
        { "aaa", "aaaaaa" },
        { "aaa", "a_a_a_aaa" },
        { "aba", "abababa" },
        { "Ab", "ab_Ab" },
        { "aB", "AB_aB" },
        { "hrc", "getHTTPResponseCode" },
        { "HRC", "getHTTPResponseCode" },
        { "{", "[foo]" },
        { "[", "{foo}" },
        { "@", "`foo`" },
        { "`", "@foo@" },
        { "_", "__a__b__" },
        { "\\/", "a\\b/c\\d/e" },
        { "\xE1", "\xC1\xE1" },
        { "\xC1", "\xE1" },
        { "src/search.c", "src/ide/search.c" },
        { "search.c", "src/ide/search.c" },
        { "wsap_fuzzy_score", "src/ide/wsap_fuzzy_score_impl.c" },
    };
    for (size_t i = 0u; i < sizeof(edge_cases) / sizeof(edge_cases[0]); i++) {
        assert_fuzzy_equiv(edge_cases[i][0], edge_cases[i][1], 64u);
        assert_fuzzy_equiv(edge_cases[i][0], edge_cases[i][1], 1u);
        assert_fuzzy_equiv(edge_cases[i][0], edge_cases[i][1], 2u);
    }

    /* Boundary tests around DP limits: clen=512 (DP) vs clen=513 (greedy),
     * qlen=64 (DP + parent heap fallback) vs qlen=65 (greedy). */
    char long_cand[600];
    for (size_t i = 0u; i < 599u; i++) {
        static const char pat[] = "src/ide/fooBar_baz-qux.c ";
        long_cand[i] = pat[i % (sizeof(pat) - 1u)];
    }
    long_cand[512] = '\0';
    assert_fuzzy_equiv("fooBar_qux.c", long_cand, 64u);
    assert_fuzzy_equiv("a", long_cand, 64u);

    /* 64-char query on 512-char candidate (63 * span > 8192 exercises heap parent). */
    char q64[66];
    for (size_t i = 0u; i < 64u; i++) {
        q64[i] = long_cand[i * 7u];
    }
    q64[64] = '\0';
    assert_fuzzy_equiv(q64, long_cand, 64u);
    assert_fuzzy_equiv(q64, long_cand, 10u);

    /* 65-char query triggers greedy fallback. */
    q64[64] = long_cand[511];
    q64[65] = '\0';
    assert_fuzzy_equiv(q64, long_cand, 128u);

    /* 513-char candidate triggers greedy fallback for both 1-char and multi-char queries. */
    long_cand[512] = 'Z';
    long_cand[513] = '\0';
    assert_fuzzy_equiv("fooBar_qux.c", long_cand, 64u);
    assert_fuzzy_equiv("f", long_cand, 64u);
    assert_fuzzy_equiv("Z", long_cand, 64u);
    assert_fuzzy_equiv("not_present_xyz", long_cand, 64u);
    assert_fuzzy_equiv("", long_cand, 64u);

    /* Adversarial randomized differential fuzzing against reference DP. */
    uint32_t rng = 0x13579BDFu;
    static const char small_alpha[] = "aAbBcC/_-. \\";
    const size_t small_len = sizeof(small_alpha) - 1u;

    char rq[70];
    char rc[540];
    for (int trial = 0; trial < 4000; trial++) {
        size_t clen;
        size_t qlen;
        if (trial < 3000) {
            clen = (size_t)(xorshift32(&rng) % 48u);
            qlen = (size_t)(xorshift32(&rng) % 10u);
        } else if (trial < 3800) {
            clen = 40u + (size_t)(xorshift32(&rng) % 140u);
            qlen = 1u + (size_t)(xorshift32(&rng) % 24u);
        } else {
            /* Exercise clen around 512 and qlen around 64 boundaries. */
            clen = 505u + (size_t)(xorshift32(&rng) % 20u);
            qlen = (trial & 1) ? (60u + (size_t)(xorshift32(&rng) % 8u))
                               : (1u + (size_t)(xorshift32(&rng) % 8u));
        }
        bool use_wide = (trial % 7) == 0;
        for (size_t i = 0u; i < clen; i++) {
            if (use_wide) {
                uint8_t b = (uint8_t)(1u + (xorshift32(&rng) % 254u));
                rc[i] = (char)b;
            } else {
                rc[i] = small_alpha[xorshift32(&rng) % small_len];
            }
        }
        rc[clen] = '\0';

        if (clen > 0u && qlen > 0u && (trial % 4) != 0) {
            /* Construct a guaranteed subsequence with occasional case flips so
             * most trials hit the DP / tie-breaking paths deeply. */
            size_t pos_idx = 0u;
            size_t actual_q = 0u;
            for (size_t i = 0u; i < qlen && pos_idx < clen; i++) {
                size_t rem_q = qlen - i;
                size_t rem_c = clen - pos_idx;
                size_t step = rem_c > rem_q ? (xorshift32(&rng) % (rem_c - rem_q + 1u)) : 0u;
                if (step > 8u) {
                    step = step % 8u;
                }
                pos_idx += step;
                char ch = rc[pos_idx++];
                if ((xorshift32(&rng) & 3u) == 0u) {
                    if (ch >= 'a' && ch <= 'z') {
                        ch = (char)(ch - 32);
                    } else if (ch >= 'A' && ch <= 'Z') {
                        ch = (char)(ch + 32);
                    }
                }
                rq[actual_q++] = ch;
            }
            rq[actual_q] = '\0';
        } else {
            for (size_t i = 0u; i < qlen; i++) {
                if (use_wide) {
                    rq[i] = (char)(1u + (xorshift32(&rng) % 254u));
                } else {
                    rq[i] = small_alpha[xorshift32(&rng) % small_len];
                }
            }
            rq[qlen] = '\0';
        }

        size_t mp = (trial % 5 == 0) ? 3u : 70u;
        assert_fuzzy_equiv(rq, rc, mp);
    }
}

static void test_piece_search(void)
{
    const char pattern[] = "Foo bar foofoo AAAaa βfoo.[FoO] Ä foo\r\n";
    char input[25000];
    for (size_t i = 0; i < sizeof(input); ++i) input[i] = pattern[i % (sizeof(pattern) - 1)];
    struct editor_text *text = editor_text_create();
    assert(text && editor_text_set(text, input, sizeof(input)));
    /* Split words, adjacent matches, CRLF pairs, and UTF-8 sequences
     * across pieces near both ends of a search window. */
    for (size_t i = 1; i < sizeof(input); i += 113)
        assert(editor_text_replace(text, i, 1, input + i, 1));
    const char *queries[] = {"foo", "a", "Aa", "aaA", " foo", "βfoo", "[foo]", "o\r\nF", "\r\n", "zzz"};
    for (unsigned flags = 0; flags < 8; ++flags) {
        wsap_search_options opts = {.case_sensitive = flags & 1, .whole_word = flags & 2};
        size_t begin = (flags & 4) ? 9 : 0;
        size_t end = sizeof(input) - begin;
        for (size_t i = 0; i < sizeof(queries) / sizeof(*queries); ++i) {
            wsap_search_match *flat = NULL, *pieces = NULL;
            size_t nf, np;
            assert(wsap_search_buffer(input + begin, end - begin, queries[i], &opts,
                                      &flat, &nf, NULL, 0));
            assert(wsap_search_text(text, begin, end, queries[i], &opts, &pieces, &np));
            assert(nf == np);
            for (size_t j = 0; j < nf; ++j) {
                assert(flat[j].start + begin == pieces[j].start);
                assert(flat[j].end + begin == pieces[j].end);
            }
            free(flat);
            free(pieces);
        }
    }
    wsap_search_match *hits = NULL;
    size_t n = 0;
    wsap_search_options opts = {.regex = true};
    assert(wsap_search_text(text, 4, 80, "bar", &opts, &hits, &n));
    assert(n == 2 && hits[0].start == 4 && hits[1].start == 4 + sizeof(pattern) - 1);
    free(hits);
    assert(!wsap_search_text(text, 20, 10, "x", NULL, &hits, &n));
    assert(!hits && n == 0);
    editor_text_destroy(text);
}

static void test_literal_search_edge_cases(const char *root_base)
{
    char err[128] = { 0 };
    wsap_search_match *m = NULL;
    size_t count = 0u;

    /* Non-letter ASCII punctuation must NOT falsely fold (e.g. '[' vs '{'). */
    const char *punct = "[foo] {foo} @bar `bar` _baz_ 123abc";
    size_t plen = strlen(punct);
    wsap_search_options opts = { .case_sensitive = false };

    assert(wsap_search_buffer(punct, plen, "{foo}", &opts, &m, &count, err, sizeof(err)));
    assert(count == 1u && m[0].start == 6u && m[0].end == 11u);
    free(m);

    assert(wsap_search_buffer(punct, plen, "@bar", &opts, &m, &count, err, sizeof(err)));
    assert(count == 1u && m[0].start == 12u && m[0].end == 16u);
    free(m);

    /* Non-letter first byte + mixed-case tail (memchr path in CI search). */
    assert(wsap_search_buffer(punct, plen, "_BAZ_", &opts, &m, &count, err, sizeof(err)));
    assert(count == 1u && m[0].start == 23u && m[0].end == 28u);
    free(m);

    assert(wsap_search_buffer(punct, plen, "123ABC", &opts, &m, &count, err, sizeof(err)));
    assert(count == 1u && m[0].start == 29u && m[0].end == 35u);
    free(m);

    /* Single-byte and 2-byte matches, overlapping non-overlapping advance, boundary. */
    assert(wsap_search_buffer("aaaa", 4u, "aa", &opts, &m, &count, err, sizeof(err)));
    assert(count == 2u && m[0].start == 0u && m[0].end == 2u && m[1].start == 2u && m[1].end == 4u);
    free(m);

    opts.case_sensitive = true;
    assert(wsap_search_buffer("abaA", 4u, "a", &opts, &m, &count, err, sizeof(err)));
    assert(count == 2u && m[0].start == 0u && m[1].start == 2u);
    free(m);

    opts.case_sensitive = false;
    assert(wsap_search_buffer("abaA", 4u, "a", &opts, &m, &count, err, sizeof(err)));
    assert(count == 3u && m[0].start == 0u && m[1].start == 2u && m[2].start == 3u);
    free(m);

    /* Long (>256 byte) literal query case-insensitive. */
    char long_q[300];
    char long_text[900];
    memset(long_text, 'x', sizeof(long_text));
    for (size_t i = 0u; i < 280u; i++) {
        long_q[i] = (char)('a' + (i % 26u));
        long_text[200u + i] = (i & 1u) ? (char)('A' + (i % 26u)) : long_q[i];
    }
    long_q[280] = '\0';
    long_text[899] = '\0';
    assert(wsap_search_buffer(long_text, 899u, long_q, &opts, &m, &count, err, sizeof(err)));
    assert(count == 1u && m[0].start == 200u && m[0].end == 480u);
    free(m);

    /* Verify multi-line incremental extract_preview line/col tracking. */
    char ml_root[PATH_MAX];
    char ml_file[PATH_MAX];
    test_path_join(ml_root, sizeof(ml_root), root_base, "ml_repo");
    test_mkdir_p(ml_root);
    test_path_join(ml_file, sizeof(ml_file), ml_root, "lines.txt");
    test_write_string(ml_file,
                      "first hit here\n"
                      "second line\n"
                      "two hit and hit on line three\n"
                      "\n"
                      "   hit on line five\n");
    wsap_project_search_hit *hits = NULL;
    size_t hcount = 0u;
    opts.case_sensitive = true;
    assert(wsap_search_project(ml_root, "hit", &opts, 0u, NULL, &hits, &hcount, err, sizeof(err)));
    assert(hcount == 4u);
    assert(hits[0].line == 1u && hits[0].col == 7u);
    assert(hits[1].line == 3u && hits[1].col == 5u);
    assert(hits[2].line == 3u && hits[2].col == 13u);
    assert(hits[3].line == 5u && hits[3].col == 4u);
    wsap_search_project_hits_free(hits, hcount);
}

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static void benchmark_fuzzy_16k(void)
{
    enum { N_PATHS = 16384 };
    static const char *const roots[] = {
        "src/ide", "src/editor", "src/ui", "src/terminal",
        "subprojects/wui_tk/src/render", "subprojects/wui_tk/src/ui",
        "subprojects/wsap_vtcore/src", "tests/ide", "tests/editor", "tests/ui",
        "assets/keymaps", "include/wsap"
    };
    static const char *const stems[] = {
        "keymap", "search", "document", "multicursor", "syntax", "annotations",
        "symbol_index", "project", "watcher", "viewers", "snippets", "tasks",
        "pipeline_cache", "CommandPalette", "FileExplorer", "StatusBar",
        "buffer_view", "text_layout", "glyph_atlas", "undo_tree", "lsp_client",
        "dap_session", "git_blame", "icon_pack", "terminal_grid", "scroll_area"
    };
    static const char *const exts[] = { ".c", ".h", ".m", "_test.c", ".json", ".lua" };

    char (*paths)[96] = malloc((size_t)N_PATHS * sizeof(*paths));
    assert(paths != NULL);
    uint32_t rng = 0xCAFEBABEu;
    for (int i = 0; i < N_PATHS; i++) {
        const char *r = roots[xorshift32(&rng) % (sizeof(roots) / sizeof(roots[0]))];
        const char *s1 = stems[xorshift32(&rng) % (sizeof(stems) / sizeof(stems[0]))];
        const char *s2 = stems[xorshift32(&rng) % (sizeof(stems) / sizeof(stems[0]))];
        const char *e = exts[xorshift32(&rng) % (sizeof(exts) / sizeof(exts[0]))];
        if ((i & 3) == 0) {
            snprintf(paths[i], sizeof(paths[i]), "%s/%s_%d%s", r, s1, i % 97, e);
        } else {
            snprintf(paths[i], sizeof(paths[i]), "%s/%s/%s_%d%s", r, s1, s2, i % 97, e);
        }
    }

    static const char *const queries[] = {
        "keymap",
        "km",
        "wui_tk/render",
        "search.c",
        "CmdPal",
        "nonexistent_xyz"
    };
    const size_t nq = sizeof(queries) / sizeof(queries[0]);

    volatile int64_t sink = 0;
    for (size_t qi = 0u; qi < nq; qi++) {
        const char *q = queries[qi];

        /* Warmup */
        int64_t acc = 0;
        size_t matches = 0u;
        for (int i = 0; i < N_PATHS; i++) {
            int sc = wsap_fuzzy_score(q, paths[i], NULL, 0u, NULL);
            if (sc >= 0) {
                matches++;
                acc += sc;
            }
        }

        /* Optimized (positions == NULL hot path), 5 iterations */
        const int iters = 5;
        uint64_t t0 = now_ns();
        for (int it = 0; it < iters; it++) {
            for (int i = 0; i < N_PATHS; i++) {
                acc += wsap_fuzzy_score(q, paths[i], NULL, 0u, NULL);
            }
        }
        uint64_t opt_ns = (now_ns() - t0) / (uint64_t)iters;

        /* Optimized (positions != NULL highlight path), 5 iterations */
        uint32_t pos[64];
        size_t pcnt = 0u;
        t0 = now_ns();
        for (int it = 0; it < iters; it++) {
            for (int i = 0; i < N_PATHS; i++) {
                acc += wsap_fuzzy_score(q, paths[i], pos, 64u, &pcnt);
            }
        }
        uint64_t opt_pos_ns = (now_ns() - t0) / (uint64_t)iters;

        /* Reference original DP (1 iteration) */
        int64_t ref_acc = 0;
        t0 = now_ns();
        for (int i = 0; i < N_PATHS; i++) {
            ref_acc += ref_fuzzy_score(q, paths[i], NULL, 0u, NULL);
        }
        uint64_t ref_ns = now_ns() - t0;
        sink += acc + ref_acc;

        printf("bench[16384 paths] q=\"%-15s\" hits=%5zu | "
               "opt(no-pos): %6.3f ms (%5.1f ns/call) | "
               "opt(pos): %6.3f ms (%5.1f ns/call) | "
               "ref: %6.3f ms (%6.1f ns/call) | speedup: %.1fx\n",
               q, matches,
               (double)opt_ns / 1e6, (double)opt_ns / (double)N_PATHS,
               (double)opt_pos_ns / 1e6, (double)opt_pos_ns / (double)N_PATHS,
               (double)ref_ns / 1e6, (double)ref_ns / (double)N_PATHS,
               (double)ref_ns / (double)(opt_ns ? opt_ns : 1u));
    }

    /* Also benchmark a 100%-match query ("e") and a quick-reject query ("zzz")
     * plus 1 MiB literal buffer search (case-sensitive & case-insensitive). */
    static const char *const extra_q[] = { "e", "zzz" };
    for (size_t qi = 0u; qi < 2u; qi++) {
        const char *q = extra_q[qi];
        int64_t acc = 0;
        size_t matches = 0u;
        for (int i = 0; i < N_PATHS; i++) {
            int sc = wsap_fuzzy_score(q, paths[i], NULL, 0u, NULL);
            if (sc >= 0) {
                matches++;
                acc += sc;
            }
        }
        const int iters = 5;
        uint64_t t0 = now_ns();
        for (int it = 0; it < iters; it++) {
            for (int i = 0; i < N_PATHS; i++) {
                acc += wsap_fuzzy_score(q, paths[i], NULL, 0u, NULL);
            }
        }
        uint64_t opt_ns = (now_ns() - t0) / (uint64_t)iters;

        uint32_t pos[64];
        size_t pcnt = 0u;
        t0 = now_ns();
        for (int it = 0; it < iters; it++) {
            for (int i = 0; i < N_PATHS; i++) {
                acc += wsap_fuzzy_score(q, paths[i], pos, 64u, &pcnt);
            }
        }
        uint64_t opt_pos_ns = (now_ns() - t0) / (uint64_t)iters;

        int64_t ref_acc = 0;
        t0 = now_ns();
        for (int i = 0; i < N_PATHS; i++) {
            ref_acc += ref_fuzzy_score(q, paths[i], NULL, 0u, NULL);
        }
        uint64_t ref_ns = now_ns() - t0;
        sink += acc + ref_acc;

        printf("bench[16384 paths] q=\"%-15s\" hits=%5zu | "
               "opt(no-pos): %6.3f ms (%5.1f ns/call) | "
               "opt(pos): %6.3f ms (%5.1f ns/call) | "
               "ref: %6.3f ms (%6.1f ns/call) | speedup: %.1fx\n",
               q, matches,
               (double)opt_ns / 1e6, (double)opt_ns / (double)N_PATHS,
               (double)opt_pos_ns / 1e6, (double)opt_pos_ns / (double)N_PATHS,
               (double)ref_ns / 1e6, (double)ref_ns / (double)N_PATHS,
               (double)ref_ns / (double)(opt_ns ? opt_ns : 1u));
    }

    /* 1 MiB literal buffer search benchmark & verification. */
    const size_t buf_sz = 1024u * 1024u;
    char *big = malloc(buf_sz + 1u);
    assert(big != NULL);
    static const char line_pat[] =
        "static int wsap_editor_process_token(const char *buf, size_t len) { return 0; }\n";
    const size_t lplen = sizeof(line_pat) - 1u;
    for (size_t off = 0u; off < buf_sz; off += lplen) {
        size_t chunk = (buf_sz - off < lplen) ? (buf_sz - off) : lplen;
        memcpy(big + off, line_pat, chunk);
    }
    big[buf_sz] = '\0';
    memcpy(big + 250000u, "UniqueNeedleToken", 17u);
    memcpy(big + 750000u, "uniqueneedletoken", 17u);

    char err[128] = { 0 };
    wsap_search_match *lm = NULL;
    size_t lcnt = 0u;
    wsap_search_options cs_opts = { .case_sensitive = true };
    uint64_t t0 = now_ns();
    for (int it = 0; it < 20; it++) {
        assert(wsap_search_buffer(big, buf_sz, "UniqueNeedleToken", &cs_opts, &lm, &lcnt, err, sizeof(err)));
        assert(lcnt == 1u && lm[0].start == 250000u);
        free(lm);
    }
    uint64_t cs_ns = (now_ns() - t0) / 20u;

    wsap_search_options ci_opts = { .case_sensitive = false };
    t0 = now_ns();
    for (int it = 0; it < 20; it++) {
        assert(wsap_search_buffer(big, buf_sz, "UniqueNeedleToken", &ci_opts, &lm, &lcnt, err, sizeof(err)));
        assert(lcnt == 2u && lm[0].start == 250000u && lm[1].start == 750000u);
        free(lm);
    }
    uint64_t ci_ns = (now_ns() - t0) / 20u;

    printf("bench[1 MiB literal] case-sensitive: %.3f ms (%.1f GB/s) | "
           "case-insensitive: %.3f ms (%.1f GB/s)\n",
           (double)cs_ns / 1e6, ((double)buf_sz / (double)(cs_ns ? cs_ns : 1u)),
           (double)ci_ns / 1e6, ((double)buf_sz / (double)(ci_ns ? ci_ns : 1u)));

    free(big);
    (void)sink;
    free(paths);
}

static void test_pathological_glob_filter(const char *root)
{
    char dir[PATH_MAX];
    test_path_join(dir, sizeof(dir), root, "glob_filter");
    test_mkdir_p(dir);
    char gi[PATH_MAX];
    test_path_join(gi, sizeof(gi), dir, ".gitignore");
    test_write_string(gi,
        "*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*b\n"
        "**a**a**a**a**a**a**a**a**a**a**b\n");
    char path[PATH_MAX];
    test_path_join(path, sizeof(path), dir, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.txt");
    test_write_string(path, "findme\n");

    wsap_search_options opts = { 0 };
    wsap_project_search_hit *hits = NULL;
    size_t count = 0u;
    uint64_t t0 = now_ns();
    assert(wsap_search_project(dir, "findme", &opts, 16u, NULL, &hits, &count, NULL, 0u));
    uint64_t elapsed_ms = (now_ns() - t0) / 1000000u;
    assert(count == 1u);
    assert(elapsed_ms < 2000u);
    wsap_search_project_hits_free(hits, count);
}

/* Returns the score of path and checks the matched letters against marks, which
 * repeats path with a caret under each of them. */
static int file_score(const char *query, const char *path, const char *marks)
{
    const char *slash = strrchr(path, '/');
    size_t name = slash ? (size_t)(slash + 1 - path) : 0, count = 99;
    uint32_t pos[64];
    int score = wsap_file_match_score(query, path, name, pos, 64, &count);
    assert(score == wsap_file_match_score(query, path, name, NULL, 0, NULL));
    if (score < 0) {
        assert(!marks && !count);
        return score;
    }
    size_t n = 0;
    for (size_t i = 0; marks && marks[i]; ++i) {
        if (marks[i] != '^') continue;
        assert(n < count && pos[n] == i);
        ++n;
    }
    assert(!marks || n == count);
    for (size_t i = 1; i < count; ++i) assert(pos[i - 1] < pos[i]);
    return score;
}

static void test_file_match(void)
{
    /* The words match in any order, across the folder and the name. */
    int tasks = file_score("user tasks", "backend/user/tasks.py",
                                         "        ^^^^ ^^^^^");
    assert(tasks == file_score("tasks user", "backend/user/tasks.py", "        ^^^^ ^^^^^"));
    assert(file_score("  USER   Tasks ", "backend/user/tasks.py", "        ^^^^ ^^^^^") > 0);
    assert(file_score("user tasks", "backend/core/tasks.py", NULL) < 0);
    assert(file_score("tsk usr", "backend/user/tasks.py", "        ^^ ^ ^ ^^") > 0);
    assert(file_score("", "a/b.c", "") == 0 && file_score(" ", "a/b.c", "") == 0);

    /* Each path ranks above the next one. */
    static const struct { const char *query, *paths[5]; } ranks[] = {
        { "user tasks", { "backend/user/tasks.py", "backend/user/tasks_helper.py",
                          "web/src/components/user/TaskList.tsx",
                          "backend/utils/swagger/swagger_hooks.py" } },
        { "tasks", { "a/very/deep/folder/for/tasks.py", "tasks/run.py", "a/track_sinks.py" } },
        { "dap", { "src/ide/dap.c", "tests/ide/dap_test.c", "docs/feature-parity-audit.md" } },
        { "ui/mod", { "src/ui/modals.c", "src/build/model.c" } },
    };
    for (size_t i = 0; i < sizeof(ranks) / sizeof(ranks[0]); ++i) {
        int above = INT_MAX;
        for (const char *const *path = ranks[i].paths; *path; ++path) {
            const char *slash = strrchr(*path, '/');
            int score = wsap_file_match_score(ranks[i].query, *path, (size_t)(slash + 1 - *path), NULL, 0, NULL);
            assert(score >= 0 && score < above);
            above = score;
        }
    }

    /* Matches past the buffer are dropped, and long words do not fit a path. */
    uint32_t pos[3];
    size_t count;
    assert(wsap_file_match_score("user tasks", "user/tasks.py", 5, pos, 3, &count) > 0 && count == 3);
    char word[600];
    memset(word, 'a', sizeof(word) - 1);
    word[sizeof(word) - 1] = '\0';
    assert(wsap_file_match_score(word, word, 0, NULL, 0, NULL) < 0);
    word[200] = '\0';
    assert(wsap_file_match_score(word, word, 0, NULL, 0, NULL) > 0);
}

static void test_split_location(void)
{
    static const struct { const char *query; size_t len; uint32_t line, col; } cases[] = {
        { "", 0, 0, 0 }, { "a.c", 3, 0, 0 }, { "a.c:", 3, 0, 0 }, { "a.c:12", 3, 12, 0 },
        { "a.c:12:", 3, 12, 0 }, { "a.c:12:5", 3, 12, 5 }, { "a.c:12:5:", 3, 12, 5 },
        { "a.c:12 ", 3, 12, 0 }, { "a b:7", 3, 7, 0 }, { ":12", 3, 0, 0 }, { ":", 1, 0, 0 },
        { "a:x", 3, 0, 0 }, { "a:1x", 4, 0, 0 }, { "a:1:2:3", 3, 2, 3 },
        { "a:999999999", 1, 999999999, 0 }, { "a:1234567890", 12, 0, 0 },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        uint32_t line = 99, col = 99;
        assert(wsap_split_location(cases[i].query, &line, &col) == cases[i].len);
        assert(line == cases[i].line && col == cases[i].col);
        assert(wsap_split_location(cases[i].query, NULL, NULL) == cases[i].len);
    }
}

static void test_audit_edges(const char *root_base)
{
    uint32_t line = 99, col = 99;
    assert(wsap_split_location(NULL, &line, &col) == 0u && line == 0u && col == 0u);

    /* History wraparound past WSAP_SEARCH_HISTORY_CAP (32). */
    wsap_search_history h;
    wsap_search_history_init(&h);
    for (int i = 0; i < 40; i++) {
        char q[32];
        snprintf(q, sizeof(q), "q%d", i);
        wsap_search_history_push(&h, q);
    }
    assert(strcmp(wsap_search_history_prev(&h), "q39") == 0);
    wsap_search_history_clear(&h);

    char dir[PATH_MAX], src[PATH_MAX], sub[PATH_MAX], file[PATH_MAX], gi[PATH_MAX];
    test_path_join(dir, sizeof(dir), root_base, "search_edges");
    test_path_join(src, sizeof(src), dir, "src");
    test_path_join(sub, sizeof(sub), src, "sub");
    test_mkdir_p(sub);
    test_path_join(file, sizeof(file), sub, "target.c");
    test_write_string(file, "needle_edge_token\n");

    /* Overlong .gitignore line ending in '*' must not ignore target.c. */
    test_path_join(gi, sizeof(gi), dir, ".gitignore");
    char long_gi[1300];
    memset(long_gi, 'a', 1200u);
    memcpy(long_gi + 1200u, "*\n", 3u);
    test_write_string(gi, long_gi);

    const char *roots[] = { dir };
    wsap_search_options opts = {0};
    const char *subdirs[] = { "src/", "src//sub/" };
    for (int i = 0; i < 2; i++) {
        wsap_search_job *job = wsap_search_job_start_with_documents(
            roots, 1u, "needle_edge_token", &opts, 10u, (uint64_t)(i + 1),
            NULL, 0u, subdirs[i]);
        assert(job != NULL);
        wsap_search_job_result res = {0};
        assert(wsap_search_job_finish(job, &res));
        assert(res.ok && res.count == 1u);
        wsap_search_project_hits_free(res.hits, res.count);
    }

    wsap_project_search_hit *hits = NULL;
    size_t count = 0u;
    char err[128] = {0};
    assert(wsap_search_project(dir, "", &opts, 0u, NULL, &hits, &count, err, sizeof(err)));
    assert(count == 0u);
    opts.regex = true;
#ifdef WSAP_HAS_PCRE2
    assert(!wsap_search_project(dir, "[unclosed", &opts, 0u, NULL, &hits, &count, err, sizeof(err)));
#else
    test_write_string(file, "[unclosed\n");
    assert(wsap_search_project(dir, "[unclosed", &opts, 0u, NULL, &hits, &count, err, sizeof(err)));
    assert(count == 1u);
    wsap_search_project_hits_free(hits, count);
    hits = NULL;
#endif
    opts.regex = false;
    assert(wsap_search_project("/no/such/wsap/dir", "x", &opts, 0u, NULL, &hits, &count, err, sizeof(err)));
    assert(count == 0u);
}

int main(void)
{
    char root[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "search");
    test_env_isolate(root);
    test_buffer_search_and_replace();
    test_preserve_case();
    test_history_ring();
    test_project_search(root);
    test_async_search_job(root);
    test_dense_project_search(root);
    test_fuzzy_score();
    test_file_match();
    test_split_location();
    test_piece_search();
    test_literal_search_edge_cases(root);
    test_pathological_glob_filter(root);
    test_audit_edges(root);
    benchmark_fuzzy_16k();
    test_temp_dir_remove(root);
    printf("search_test: PASS\n");
    return 0;
}
