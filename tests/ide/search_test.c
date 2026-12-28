#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "ide/search.h"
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
    char *res = wsap_search_replace_all(text, tlen, "item-([0-9]+)", "num:$1", &opts,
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

    opts.regex = false;
    opts.whole_word = false;
    res = wsap_search_replace_all("a b a", 5u, "a", "$1", &opts,
                                  &out_len, &rep_count, err, sizeof(err));
    assert(res != NULL && rep_count == 2u && strcmp(res, "$1 b $1") == 0);
    free(res);

    opts.regex = true;
    assert(wsap_search_buffer("line1\nline2", 11u, "^", &opts, &m, &count, err, sizeof(err)));
    assert(count == 2u);
    free(m);

    assert(!wsap_search_buffer(text, tlen, "[unclosed", &opts, &m, &count, err, sizeof(err)));
    assert(err[0] != '\0');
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
}

int main(void)
{
    char root[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "search");
    test_env_isolate(root);
    test_buffer_search_and_replace();
    test_history_ring();
    test_project_search(root);
    test_async_search_job(root);
    test_fuzzy_score();
    test_temp_dir_remove(root);
    printf("search_test: PASS\n");
    return 0;
}
