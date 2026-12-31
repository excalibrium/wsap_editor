#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "ide/symbol_index.h"
#include "../test_support.h"

static uint64_t now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static void wait_done(wsap_symbol_index *idx, uint64_t *seq, wsap_symbol_snapshot *out)
{
    struct timespec nap = { .tv_sec = 0, .tv_nsec = 200 * 1000 };
    bool have = false;
    for (int i = 0; i < 50000; i++) {
        wsap_symbol_snapshot tmp = { 0 };
        if (wsap_symbol_index_poll(idx, seq, &tmp)) {
            if (have) wsap_symbol_snapshot_free(out);
            *out = tmp;
            have = true;
            if (!out->scanning) return;
        }
        nanosleep(&nap, NULL);
    }
    fprintf(stderr, "symbol_index_test: timed out waiting for worker\n");
    abort();
}

static double query_timed_ms(wsap_symbol_index *idx, uint64_t *seq,
                             const char *q, const char *exclude_path,
                             wsap_symbol_snapshot *out)
{
    uint64_t t0 = now_ns();
    (void)wsap_symbol_index_query(idx, q, exclude_path);
    wait_done(idx, seq, out);
    uint64_t t1 = now_ns();
    return (double)(t1 - t0) / 1e6;
}

static int compare_hit_desc(const wsap_symbol_hit *a, const wsap_symbol_hit *b)
{
    if (a->score != b->score) return (a->score > b->score) ? -1 : 1;
    size_t la = strlen(a->name);
    size_t lb = strlen(b->name);
    if (la != lb) return (la < lb) ? -1 : 1;
    int pc = strcmp(a->rel_path, b->rel_path);
    if (pc != 0) return pc;
    if (a->line != b->line) return (a->line < b->line) ? -1 : 1;
    return (a->col < b->col) ? -1 : (a->col > b->col ? 1 : 0);
}

static void assert_snapshot_sorted(const wsap_symbol_snapshot *snap)
{
    for (size_t i = 1u; i < snap->count; i++) {
        assert(compare_hit_desc(&snap->hits[i - 1u], &snap->hits[i]) <= 0);
    }
}

static void assert_snapshots_equal(const wsap_symbol_snapshot *a,
                                   const wsap_symbol_snapshot *b)
{
    assert(a->count == b->count);
    assert(a->total_matched == b->total_matched);
    for (size_t i = 0u; i < a->count; i++) {
        assert(strcmp(a->hits[i].name, b->hits[i].name) == 0);
        assert(strcmp(a->hits[i].path, b->hits[i].path) == 0);
        assert(strcmp(a->hits[i].rel_path, b->hits[i].rel_path) == 0);
        assert(a->hits[i].kind == b->hits[i].kind);
        assert(a->hits[i].line == b->hits[i].line);
        assert(a->hits[i].col == b->hits[i].col);
        assert(a->hits[i].score == b->hits[i].score);
    }
}

int main(void)
{
    char root[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "symbol-index");
    test_env_isolate(root);

    /* Ignore generated.py via .gitignore and place noisy dirs that must be skipped. */
    char p[PATH_MAX + 64];
    test_path_join(p, sizeof(p), root, ".gitignore");
    test_write_string(p, "ignored_file.py\n");
    test_path_join(p, sizeof(p), root, "ignored_file.py");
    test_write_string(p, "class IgnoredSocialViewSet:\n    pass\n");

    const char *noisy[] = { "__pycache__", ".venv", "node_modules" };
    for (size_t i = 0u; i < 3u; i++) {
        test_path_join(p, sizeof(p), root, noisy[i]);
        test_mkdir_p(p);
        snprintf(p, sizeof(p), "%s/%s/noise.py", root, noisy[i]);
        test_write_string(p, "class NoiseSocialViewSet:\n    pass\n");
    }

    /* Create 400 files * 105 symbols = 42,000 symbols (> old 32,768 cap). */
    char *body = malloc(16384u);
    assert(body != NULL);
    for (int f = 0; f < 400; f++) {
        snprintf(p, sizeof(p), "%s/app_%03d", root, f);
        test_mkdir_p(p);
        size_t pos = 0u;
        for (int s = 0; s < 105; s++) {
            pos += (size_t)snprintf(body + pos, 16384u - pos,
                                    "def fn_%03d_%03d():\n    pass\n", f, s);
        }
        if (f == 0 || f == 120 || f == 250 || f == 399) {
            pos += (size_t)snprintf(body + pos, 16384u - pos,
                                    "class SocialViewSet:\n    pass\n");
        }
        if (f == 399) {
            pos += (size_t)snprintf(body + pos, 16384u - pos,
                                    "class LateTargetViewSet:\n    pass\n");
        }
        snprintf(p, sizeof(p), "%s/app_%03d/views.py", root, f);
        test_write_string(p, body);
    }
    free(body);

    wsap_symbol_index *idx = wsap_symbol_index_create();
    assert(idx != NULL);
    const char *roots[1] = { root };
    wsap_symbol_index_set_roots(idx, roots, 1u);

    uint64_t seq = 0u;
    wsap_symbol_snapshot snap = { 0 };
    wsap_symbol_index_stats st = { 0 };

    /* 1. Empty query returns lazily with at most preview limit symbols. */
    double empty_cold_ms = query_timed_ms(idx, &seq, "", NULL, &snap);
    assert(snap.count == WSAP_SYMBOL_INDEX_PREVIEW_LIMIT);
    assert(snap.partial);
    wsap_symbol_index_get_stats(idx, &st);
    assert(st.last_query_parsed_files <= 2u);
    wsap_symbol_snapshot_free(&snap);

    /* 2. Cold full query for a symbol placed past symbol #42,000 must find it and warm cache. */
    double cold_ms = query_timed_ms(idx, &seq, "LateTargetViewSet", NULL, &snap);
    assert(snap.count == 1u);
    assert(strcmp(snap.hits[0].name, "LateTargetViewSet") == 0);
    assert(strcmp(snap.hits[0].rel_path, "app_399/views.py") == 0);
    wsap_symbol_index_get_stats(idx, &st);
    uint64_t cold_worker_ns = st.last_query_ns;
    assert(st.cached_files >= 400u);
    assert(st.cached_symbols == 42005u);
    uint64_t parses_after_cold = st.total_file_parses;
    wsap_symbol_snapshot_free(&snap);

    /* 3. Repeated exact symbol names are all retained; noise and gitignored files skipped. */
    double warm_social_ms = query_timed_ms(idx, &seq, "SocialViewSet", NULL, &snap);
    assert(snap.count == 4u);
    assert(snap.total_matched == 4u);
    assert_snapshot_sorted(&snap);
    for (size_t i = 0u; i < snap.count; i++) {
        assert(strcmp(snap.hits[i].name, "SocialViewSet") == 0);
        assert(strstr(snap.hits[i].rel_path, "noise") == NULL);
        assert(strstr(snap.hits[i].rel_path, "ignored") == NULL);
    }
    wsap_symbol_index_get_stats(idx, &st);
    uint64_t warm_social_worker_ns = st.last_query_ns;
    assert(st.last_query_parsed_files == 0u);
    assert(st.total_file_parses == parses_after_cold);
    wsap_symbol_snapshot_free(&snap);

    /* 4. Rapid cancel / re-query stress check. */
    for (int i = 0; i < 20; i++) {
        (void)wsap_symbol_index_query(idx, "fn_", NULL);
        wsap_symbol_index_cancel(idx);
    }
    (void)wsap_symbol_index_query(idx, "SocialViewSet", NULL);
    wait_done(idx, &seq, &snap);
    assert(snap.count == 4u);
    wsap_symbol_snapshot_free(&snap);

    /* 5. Broad query returns top WSAP_SYMBOL_INDEX_DEFAULT_MAX_HITS while counting all matches. */
    double warm_broad_ms = query_timed_ms(idx, &seq, "fn_", NULL, &snap);
    assert(snap.count == WSAP_SYMBOL_INDEX_DEFAULT_MAX_HITS);
    assert(snap.total_matched == 42000u);
    assert_snapshot_sorted(&snap);
    wsap_symbol_index_get_stats(idx, &st);
    uint64_t warm_broad_worker_ns = st.last_query_ns;
    assert(st.last_query_parsed_files == 0u);
    wsap_symbol_snapshot_free(&snap);

    /* 6. Warm empty-query preview returns immediately from cache without parsing. */
    double empty_warm_ms = query_timed_ms(idx, &seq, "", NULL, &snap);
    assert(snap.count == WSAP_SYMBOL_INDEX_PREVIEW_LIMIT);
    assert(snap.partial);
    wsap_symbol_index_get_stats(idx, &st);
    assert(st.last_query_parsed_files == 0u);
    wsap_symbol_snapshot_free(&snap);

    /* 7. Calling set_roots() with identical roots (including trailing '/') preserves warm cache. */
    char root_slash[PATH_MAX + 4];
    snprintf(root_slash, sizeof(root_slash), "%s/", root);
    const char *same_roots[1] = { root_slash };
    wsap_symbol_index_set_roots(idx, same_roots, 1u);
    double reopen_ms = query_timed_ms(idx, &seq, "LateTargetViewSet", NULL, &snap);
    assert(snap.count == 1u);
    assert(strcmp(snap.hits[0].name, "LateTargetViewSet") == 0);
    wsap_symbol_index_get_stats(idx, &st);
    uint64_t reopen_worker_ns = st.last_query_ns;
    assert(st.last_query_parsed_files == 0u);
    assert(st.total_file_parses == parses_after_cold);
    wsap_symbol_snapshot_free(&snap);

    /* 8. Incremental query narrowing: "Soc" -> "Social" -> "SocialV" -> backspace "Social" -> "Late". */
    wsap_symbol_snapshot snap_soc = { 0 };
    wsap_symbol_snapshot snap_social_narrow = { 0 };
    wsap_symbol_snapshot snap_socialv = { 0 };
    wsap_symbol_snapshot snap_social_back = { 0 };
    wsap_symbol_snapshot snap_late = { 0 };

    (void)query_timed_ms(idx, &seq, "Soc", NULL, &snap_soc);
    assert(snap_soc.count == 4u);
    assert(snap_soc.total_matched == 4u);
    assert_snapshot_sorted(&snap_soc);
    wsap_symbol_index_get_stats(idx, &st);
    assert(!st.last_query_narrowed);
    assert(st.last_query_parsed_files == 0u);

    double narrow_ms = query_timed_ms(idx, &seq, "Social", NULL, &snap_social_narrow);
    assert(snap_social_narrow.count == 4u);
    assert(snap_social_narrow.total_matched == 4u);
    assert_snapshot_sorted(&snap_social_narrow);
    wsap_symbol_index_get_stats(idx, &st);
    uint64_t narrow_worker_ns = st.last_query_ns;
    assert(st.last_query_narrowed);
    assert(st.last_query_parsed_files == 0u);

    (void)query_timed_ms(idx, &seq, "SocialV", NULL, &snap_socialv);
    assert(snap_socialv.count == 4u);
    assert(snap_socialv.total_matched == 4u);
    assert_snapshot_sorted(&snap_socialv);
    wsap_symbol_index_get_stats(idx, &st);
    assert(st.last_query_narrowed);

    /* Backspace "SocialV" -> "Social" must fall back to full in-memory scan and match identically. */
    (void)query_timed_ms(idx, &seq, "Social", NULL, &snap_social_back);
    wsap_symbol_index_get_stats(idx, &st);
    assert(!st.last_query_narrowed);
    assert(st.last_query_parsed_files == 0u);
    assert_snapshots_equal(&snap_social_narrow, &snap_social_back);

    /* Unrelated query "Late" must fall back and find LateTargetViewSet accurately. */
    (void)query_timed_ms(idx, &seq, "Late", NULL, &snap_late);
    assert(snap_late.count == 1u);
    assert(snap_late.total_matched == 1u);
    assert(strcmp(snap_late.hits[0].name, "LateTargetViewSet") == 0);
    wsap_symbol_index_get_stats(idx, &st);
    assert(!st.last_query_narrowed);
    assert(st.last_query_parsed_files == 0u);

    wsap_symbol_snapshot_free(&snap_soc);
    wsap_symbol_snapshot_free(&snap_social_narrow);
    wsap_symbol_snapshot_free(&snap_socialv);
    wsap_symbol_snapshot_free(&snap_social_back);
    wsap_symbol_snapshot_free(&snap_late);

    /* 9. Narrowing on broad query: "fn_" -> "fn_00" -> "fn_001" -> backspace "fn_00". */
    wsap_symbol_snapshot fn_all = { 0 };
    wsap_symbol_snapshot fn_00_narrow = { 0 };
    wsap_symbol_snapshot fn_001_narrow = { 0 };
    wsap_symbol_snapshot fn_00_full = { 0 };

    (void)query_timed_ms(idx, &seq, "fn_", NULL, &fn_all);
    assert(fn_all.total_matched == 42000u);
    (void)query_timed_ms(idx, &seq, "fn_00", NULL, &fn_00_narrow);
    wsap_symbol_index_get_stats(idx, &st);
    assert(st.last_query_narrowed);
    (void)query_timed_ms(idx, &seq, "fn_001", NULL, &fn_001_narrow);
    wsap_symbol_index_get_stats(idx, &st);
    assert(st.last_query_narrowed);
    (void)query_timed_ms(idx, &seq, "fn_00", NULL, &fn_00_full);
    wsap_symbol_index_get_stats(idx, &st);
    assert(!st.last_query_narrowed);
    assert_snapshots_equal(&fn_00_narrow, &fn_00_full);

    wsap_symbol_snapshot_free(&fn_all);
    wsap_symbol_snapshot_free(&fn_00_narrow);
    wsap_symbol_snapshot_free(&fn_001_narrow);
    wsap_symbol_snapshot_free(&fn_00_full);

    /* 10. exclude_path filtering and switching. */
    char excl_path[PATH_MAX + 64];
    snprintf(excl_path, sizeof(excl_path), "%s/app_000/views.py", root);
    (void)query_timed_ms(idx, &seq, "SocialViewSet", excl_path, &snap);
    assert(snap.count == 3u);
    assert(snap.total_matched == 3u);
    for (size_t i = 0u; i < snap.count; i++) {
        assert(strcmp(snap.hits[i].path, excl_path) != 0);
    }
    wsap_symbol_snapshot_free(&snap);

    (void)query_timed_ms(idx, &seq, "SocialViewSet", NULL, &snap);
    assert(snap.count == 4u);
    assert(snap.total_matched == 4u);
    wsap_symbol_snapshot_free(&snap);

    /* 11. Incremental file modification, creation, and deletion with invalidate_files(). */
    char mod_path[PATH_MAX + 64];
    char add_path[PATH_MAX + 64];
    char del_path[PATH_MAX + 64];
    snprintf(mod_path, sizeof(mod_path), "%s/app_120/views.py", root);
    snprintf(add_path, sizeof(add_path), "%s/app_000/brand_new.py", root);
    snprintf(del_path, sizeof(del_path), "%s/app_250/views.py", root);

    /* Modify app_120/views.py: replace SocialViewSet with UpdatedSocialHandler. */
    test_write_string(mod_path, "class UpdatedSocialHandler:\n    pass\ndef helper_mod():\n    pass\n");
    /* Create a new file with FreshCreatedSymbol. */
    test_write_string(add_path, "class FreshCreatedSymbol:\n    pass\n");
    /* Delete app_250/views.py (which previously held one of the SocialViewSet definitions). */
    assert(unlink(del_path) == 0);

    wsap_symbol_index_invalidate_files(idx);

    /* Next query must re-parse ONLY the 2 changed/new files (mod_path & add_path). */
    (void)query_timed_ms(idx, &seq, "SocialViewSet", NULL, &snap);
    assert(snap.count == 2u);
    assert(snap.total_matched == 2u);
    for (size_t i = 0u; i < snap.count; i++) {
        assert(strcmp(snap.hits[i].rel_path, "app_000/views.py") == 0 ||
               strcmp(snap.hits[i].rel_path, "app_399/views.py") == 0);
    }
    wsap_symbol_index_get_stats(idx, &st);
    assert(st.last_query_parsed_files == 2u);
    assert(st.total_file_parses == parses_after_cold + 2u);
    wsap_symbol_snapshot_free(&snap);

    /* Verify modified file's new symbol is present with zero additional parses. */
    (void)query_timed_ms(idx, &seq, "UpdatedSocialHandler", NULL, &snap);
    assert(snap.count == 1u);
    assert(strcmp(snap.hits[0].name, "UpdatedSocialHandler") == 0);
    assert(strcmp(snap.hits[0].rel_path, "app_120/views.py") == 0);
    wsap_symbol_index_get_stats(idx, &st);
    assert(st.last_query_parsed_files == 0u);
    wsap_symbol_snapshot_free(&snap);

    /* Verify newly created file's symbol is present with zero additional parses. */
    (void)query_timed_ms(idx, &seq, "FreshCreatedSymbol", NULL, &snap);
    assert(snap.count == 1u);
    assert(strcmp(snap.hits[0].name, "FreshCreatedSymbol") == 0);
    assert(strcmp(snap.hits[0].rel_path, "app_000/brand_new.py") == 0);
    wsap_symbol_index_get_stats(idx, &st);
    assert(st.last_query_parsed_files == 0u);
    wsap_symbol_snapshot_free(&snap);

    /* Verify deleted file's functions (fn_250_000) are pruned. */
    (void)query_timed_ms(idx, &seq, "fn_250_000", NULL, &snap);
    assert(snap.count == 0u);
    assert(snap.total_matched == 0u);
    wsap_symbol_snapshot_free(&snap);

    /* Same-size content modification with bumped mtime must still re-parse ONLY that 1 file. */
    struct stat prev_st;
    assert(stat(add_path, &prev_st) == 0);
    test_write_string(add_path, "class FreshEditedSymbol:\n    pass\n");
    struct timespec bumped[2];
#ifdef _WIN32
    bumped[0].tv_sec = prev_st.st_mtim.tv_sec + 2;
#else
    bumped[0].tv_sec = prev_st.st_mtime + 2;
#endif
    bumped[0].tv_nsec = 123456789;
    bumped[1] = bumped[0];
    assert(test_set_times(add_path, bumped) == 0);
    wsap_symbol_index_invalidate_files(idx);

    (void)query_timed_ms(idx, &seq, "FreshEditedSymbol", NULL, &snap);
    assert(snap.count == 1u);
    assert(strcmp(snap.hits[0].name, "FreshEditedSymbol") == 0);
    wsap_symbol_index_get_stats(idx, &st);
    assert(st.last_query_parsed_files == 1u);
    wsap_symbol_snapshot_free(&snap);

    /* Targeted single-path invalidation updates 1 file without walking directories. */
    test_write_string(add_path, "class SinglePathSavedSymbol:\n    pass\n");
    wsap_symbol_index_invalidate_path(idx, add_path);
    double single_path_ms = query_timed_ms(idx, &seq, "SinglePathSavedSymbol", NULL, &snap);
    assert(snap.count == 1u);
    assert(strcmp(snap.hits[0].name, "SinglePathSavedSymbol") == 0);
    wsap_symbol_index_get_stats(idx, &st);
    uint64_t single_path_worker_ns = st.last_query_ns;
    assert(st.last_query_parsed_files == 1u);
    wsap_symbol_snapshot_free(&snap);

    /* Old symbol from that file must no longer match. */
    (void)query_timed_ms(idx, &seq, "FreshEditedSymbol", NULL, &snap);
    assert(snap.count == 0u);
    wsap_symbol_snapshot_free(&snap);

    /* Single-path invalidation on a newly created file promotes cleanly to incremental walk. */
    char add_path2[PATH_MAX + 64];
    snprintf(add_path2, sizeof(add_path2), "%s/app_000/brand_new_2.py", root);
    test_write_string(add_path2, "class SinglePathNewFileSym:\n    pass\n");
    wsap_symbol_index_invalidate_path(idx, add_path2);
    (void)query_timed_ms(idx, &seq, "SinglePathNewFileSym", NULL, &snap);
    assert(snap.count == 1u);
    assert(strcmp(snap.hits[0].name, "SinglePathNewFileSym") == 0);
    wsap_symbol_index_get_stats(idx, &st);
    assert(st.last_query_parsed_files == 1u);
    wsap_symbol_snapshot_free(&snap);

    /* Single-path invalidation on a deleted file prunes it cleanly. */
    assert(unlink(add_path2) == 0);
    wsap_symbol_index_invalidate_path(idx, add_path2);
    (void)query_timed_ms(idx, &seq, "SinglePathNewFileSym", NULL, &snap);
    assert(snap.count == 0u);
    wsap_symbol_index_get_stats(idx, &st);
    assert(st.last_query_parsed_files == 0u);
    wsap_symbol_snapshot_free(&snap);

    /* 12. Switching to a completely different root replaces the cache cleanly. */
    char root2[PATH_MAX];
    test_temp_dir_create(root2, sizeof(root2), "symbol-index-r2");
    snprintf(p, sizeof(p), "%s/small.py", root2);
    test_write_string(p, "def alpha_only():\n    pass\ndef beta_only():\n    pass\n");
    snprintf(p, sizeof(p), "%s/hidden.py", root2);
    test_write_string(p, "def alpha_hidden():\n    pass\n");
    snprintf(p, sizeof(p), "%s/.gitignore", root2);
    test_write_string(p, "hidden.py\n");
    const char *roots2[1] = { root2 };
    wsap_symbol_index_set_roots(idx, roots2, 1u);

    /* Empty query on small repo (< preview limit) completes with partial == false. */
    (void)query_timed_ms(idx, &seq, "", NULL, &snap);
    assert(snap.count == 2u);
    assert(!snap.partial);
    wsap_symbol_snapshot_free(&snap);

    /* Old root's symbols must not leak into new root. */
    (void)query_timed_ms(idx, &seq, "LateTargetViewSet", NULL, &snap);
    assert(snap.count == 0u);
    wsap_symbol_snapshot_free(&snap);

    (void)query_timed_ms(idx, &seq, "alpha_only", NULL, &snap);
    assert(snap.count == 1u);
    assert(strcmp(snap.hits[0].name, "alpha_only") == 0);
    wsap_symbol_snapshot_free(&snap);

    /* An edit to a cached ignore file changes which files a narrower query can see. */
    (void)query_timed_ms(idx, &seq, "alpha", NULL, &snap);
    assert(snap.count == 1u && strcmp(snap.hits[0].name, "alpha_only") == 0);
    wsap_symbol_snapshot_free(&snap);
    test_write_string(p, "small.py\n");
    wsap_symbol_index_invalidate_path(idx, p);
    (void)query_timed_ms(idx, &seq, "alpha_", NULL, &snap);
    assert(snap.count == 1u && strcmp(snap.hits[0].name, "alpha_hidden") == 0);
    wsap_symbol_snapshot_free(&snap);

    /* 13. Pathological multi-wildcard .gitignore patterns must stay linear/polynomial
     *     and long queries (> 256 bytes) must use heap fallback cleanly. */
    char root3[PATH_MAX];
    test_temp_dir_create(root3, sizeof(root3), "symbol-index-glob");
    snprintf(p, sizeof(p), "%s/.gitignore", root3);
    test_write_string(p,
        "*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*a*b\n"
        "**a**a**a**a**a**a**a**a**a**a**b\n"
        "a/**/secret.py\n");
    snprintf(p, sizeof(p), "%s/aaaaaaaaaaaaaaaaaaaaaaaaaaaaaa.py", root3);
    test_write_string(p, "def PathologicalKeepSym():\n    pass\n");
    snprintf(p, sizeof(p), "%s/a/x/y", root3);
    test_mkdir_p(p);
    snprintf(p, sizeof(p), "%s/a/secret.py", root3);
    test_write_string(p, "def SecretZeroDirSym():\n    pass\n");
    snprintf(p, sizeof(p), "%s/a/x/y/secret.py", root3);
    test_write_string(p, "def SecretNestedDirSym():\n    pass\n");

    const char *roots3[1] = { root3 };
    wsap_symbol_index_set_roots(idx, roots3, 1u);
    double glob_ms = query_timed_ms(idx, &seq, "PathologicalKeepSym", NULL, &snap);
    assert(snap.count == 1u);
    assert(strcmp(snap.hits[0].name, "PathologicalKeepSym") == 0);
    assert(glob_ms < 2000.0);
    wsap_symbol_snapshot_free(&snap);

    (void)query_timed_ms(idx, &seq, "Secret", NULL, &snap);
    assert(snap.count == 0u);
    wsap_symbol_snapshot_free(&snap);

    char long_q[301];
    memset(long_q, 'z', 300);
    long_q[300] = '\0';
    (void)query_timed_ms(idx, &seq, long_q, NULL, &snap);
    assert(snap.count == 0u);
    wsap_symbol_snapshot_free(&snap);

    /* Clearing roots produces empty results cleanly. */
    wsap_symbol_index_set_roots(idx, NULL, 0u);
    (void)query_timed_ms(idx, &seq, "alpha_only", NULL, &snap);
    assert(snap.count == 0u);
    assert(snap.total_matched == 0u);
    wsap_symbol_snapshot_free(&snap);

    /* Warm queries must be dramatically faster than cold indexing. */
    assert(warm_social_worker_ns * 10u < cold_worker_ns);
    assert(narrow_worker_ns * 10u < cold_worker_ns);

    printf("symbol_index_test benchmark (400 files, 42,005 symbols):\n");
    printf("  empty preview (cold):            wall=%.2f ms\n", empty_cold_ms);
    printf("  cold full index + query:         wall=%.2f ms  worker=%.2f ms\n",
           cold_ms, (double)cold_worker_ns / 1e6);
    printf("  warm query (SocialViewSet):      wall=%.2f ms  worker=%.3f ms\n",
           warm_social_ms, (double)warm_social_worker_ns / 1e6);
    printf("  warm query (fn_, 42k matches):   wall=%.2f ms  worker=%.2f ms\n",
           warm_broad_ms, (double)warm_broad_worker_ns / 1e6);
    printf("  warm empty preview:              wall=%.2f ms\n", empty_warm_ms);
    printf("  modal reopen (same set_roots):   wall=%.2f ms  worker=%.2f ms\n",
           reopen_ms, (double)reopen_worker_ns / 1e6);
    printf("  warm narrowed (Soc -> Social):   wall=%.2f ms  worker=%.3f ms\n",
           narrow_ms, (double)narrow_worker_ns / 1e6);
    printf("  single-path save invalidation:   wall=%.2f ms  worker=%.3f ms\n",
           single_path_ms, (double)single_path_worker_ns / 1e6);
    printf("  pathological gitignore glob:     wall=%.2f ms\n", glob_ms);

    /* Audit edge cases: NULL guards, >1200-byte .gitignore line, shebang, binary skip, >64 dirty burst. */
    assert(wsap_symbol_index_query(NULL, "x", NULL) == 0u);
    wsap_symbol_index_cancel(NULL);
    wsap_symbol_index_invalidate_path(NULL, NULL);
    wsap_symbol_snapshot_free(NULL);
    char edge_dir[PATH_MAX], edge_gi[PATH_MAX], shebang_f[PATH_MAX], bin_f[PATH_MAX];
    test_path_join(edge_dir, sizeof(edge_dir), root, "sym_edges");
    test_mkdir_p(edge_dir);
    test_path_join(edge_gi, sizeof(edge_gi), edge_dir, ".gitignore");
    char long_gi[1300];
    memset(long_gi, 'z', 1200u);
    memcpy(long_gi + 1200u, "*\n", 3u);
    test_write_string(edge_gi, long_gi);
    test_path_join(shebang_f, sizeof(shebang_f), edge_dir, "script_tool");
    test_write_string(shebang_f, "#!/usr/bin/env python3\ndef unique_shebang_symbol_xyz():\n    return 1\n");
    test_path_join(bin_f, sizeof(bin_f), edge_dir, "blob.c");
    FILE *bf = fopen(bin_f, "wb");
    assert(bf != NULL);
    const char bin_bytes[] = { 'i', 'n', 't', ' ', 'x', '\0', '1', '\n' };
    assert(fwrite(bin_bytes, 1u, sizeof(bin_bytes), bf) == sizeof(bin_bytes));
    assert(fclose(bf) == 0);
    const char *edge_roots[] = { edge_dir };
    wsap_symbol_index_set_roots(idx, edge_roots, 1u);
    for (int i = 0; i < 70; i++) {
        char dirty[PATH_MAX];
        char name[32];
        snprintf(name, sizeof(name), "dirty_%d.c", i);
        test_path_join(dirty, sizeof(dirty), edge_dir, name);
        wsap_symbol_index_invalidate_path(idx, dirty);
    }
    uint64_t edge_seq = 0u;
    uint64_t edge_gen = wsap_symbol_index_query(idx, "unique_shebang_symbol_xyz", NULL);
    for (int i = 0; i < 500; i++) {
        if (wsap_symbol_index_poll(idx, &edge_seq, &snap) &&
            snap.query_gen == edge_gen && !snap.scanning) {
            break;
        }
        struct timespec ts = { 0, 5000000 };
        nanosleep(&ts, NULL);
    }
    assert(snap.query_gen == edge_gen && !snap.scanning);
    wsap_symbol_snapshot_free(&snap);

    wsap_symbol_index_destroy(idx);
    test_temp_dir_remove(root3);
    test_temp_dir_remove(root2);
    test_temp_dir_remove(root);
    return 0;
}
