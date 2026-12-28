#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "ide/symbol_index.h"
#include "../test_support.h"

static void wait_done(wsap_symbol_index *idx, uint64_t *seq, wsap_symbol_snapshot *out)
{
    struct timespec nap = { .tv_sec = 0, .tv_nsec = 5 * 1000 * 1000 };
    bool have = false;
    for (int i = 0; i < 2000; i++) {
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

    /* Empty query returns lazily with at most preview limit symbols. */
    (void)wsap_symbol_index_query(idx, "", NULL);
    wait_done(idx, &seq, &snap);
    assert(snap.count == WSAP_SYMBOL_INDEX_PREVIEW_LIMIT);
    assert(snap.partial);
    wsap_symbol_snapshot_free(&snap);

    /* Query for a symbol placed past symbol #42,000 must still find it. */
    (void)wsap_symbol_index_query(idx, "LateTargetViewSet", NULL);
    wait_done(idx, &seq, &snap);
    assert(snap.count == 1u);
    assert(strcmp(snap.hits[0].name, "LateTargetViewSet") == 0);
    assert(strcmp(snap.hits[0].rel_path, "app_399/views.py") == 0);
    wsap_symbol_snapshot_free(&snap);

    /* Repeated exact symbol names are all retained; noise and gitignored files skipped. */
    (void)wsap_symbol_index_query(idx, "SocialViewSet", NULL);
    wait_done(idx, &seq, &snap);
    assert(snap.count == 4u);
    assert(snap.total_matched == 4u);
    for (size_t i = 0u; i < snap.count; i++) {
        assert(strcmp(snap.hits[i].name, "SocialViewSet") == 0);
        assert(strstr(snap.hits[i].rel_path, "noise") == NULL);
        assert(strstr(snap.hits[i].rel_path, "ignored") == NULL);
    }
    wsap_symbol_snapshot_free(&snap);

    /* Rapid cancel / re-query stress check. */
    for (int i = 0; i < 20; i++) {
        (void)wsap_symbol_index_query(idx, "fn_", NULL);
        wsap_symbol_index_cancel(idx);
    }
    (void)wsap_symbol_index_query(idx, "SocialViewSet", NULL);
    wait_done(idx, &seq, &snap);
    assert(snap.count == 4u);
    wsap_symbol_snapshot_free(&snap);

    /* Broad query returns top WSAP_SYMBOL_INDEX_DEFAULT_MAX_HITS while counting all matches. */
    (void)wsap_symbol_index_query(idx, "fn_", NULL);
    wait_done(idx, &seq, &snap);
    assert(snap.count == WSAP_SYMBOL_INDEX_DEFAULT_MAX_HITS);
    assert(snap.total_matched == 42000u);
    wsap_symbol_snapshot_free(&snap);

    wsap_symbol_index_destroy(idx);
    test_temp_dir_remove(root);
    return 0;
}
