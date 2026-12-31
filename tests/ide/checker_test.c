#define _XOPEN_SOURCE 700
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "ide/checker.h"
#include "../test_support.h"

#include <assert.h>
#include <time.h>

static int pump(struct wsap_checker *check)
{
    assert(check && wsap_checker_fd(check) >= 0);
    for (int i = 0; i < 5000; ++i) {
        int status = wsap_checker_poll(check);
        if (status) return status;
        nanosleep(&(struct timespec){0, 1000000L}, NULL);
    }
    assert(0 && "checker timed out");
    return -1;
}

static bool report(const struct wsap_problem_report *r, void *data)
{
    int *groups = data;
    ++*groups;
    assert(r->count && !strcmp(r->items[0].source, "Check"));
    if (strstr(r->path, "/first file.py")) {
        assert(r->count == 2);
        const wsap_lsp_diagnostic *e = &r->items[r->items[0].severity == 1 ? 0 : 1];
        const wsap_lsp_diagnostic *n = &r->items[e == r->items ? 1 : 0];
        assert(e->severity == 1 && !strcmp(e->message, "Mismatch"));
        assert(e->range.start.line == 2 && e->range.start.character == 4);
        assert(!strcmp(e->code, "invalid-assignment"));
        assert(n->severity == 3 && !n->range.start.line && !n->range.start.character);
    } else {
        assert(strstr(r->path, "/second.py") && r->count == 1);
        assert(r->items[0].severity == 2 && !strcmp(r->items[0].message, "missing: value"));
    }
    return true;
}

int main(int argc, char **argv)
{
    if (argc > 1) {
        if (!strcmp(argv[1], "--fail")) {
            fprintf(stderr, "checker could not start\n");
            return 2;
        }
        if (!strcmp(argv[1], "--empty-fail")) return 2;
        if (!strcmp(argv[1], "--ok")) return 0;
        if (!strcmp(argv[1], "--binary")) {
            fwrite("a\0b", 1, 3, stdout);
            return 0;
        }
        assert(!strcmp(argv[1], "--check files") && argc == 3);
        assert(getenv("WSAP_TEST_CHECK") && !strcmp(getenv("WSAP_TEST_CHECK"), "x=two words"));
        assert(access("first file.py", F_OK) == 0);
        for (int i = 0; i < 6000; ++i) puts("progress...");
        fputs("first file.py:3:5: error[invalid-assignment] Mismatch\n", stdout);
        fflush(stdout);
        fprintf(stderr, "%s:9: warning: missing: value\n", argv[2]);
        fflush(stderr);
        fputs("first file.py:0: error: not a line\n"
              "first file.py:4294967297:4: error: overflow\n"
              "first file.py:4:4294967297: note: overflow\n"
              "missing.py:1: error: not a file\n"
              "first file.py:1: note:  more information", stdout);
        return 1;
    }
    char root[PATH_MAX], sub[PATH_MAX], path[PATH_MAX], self[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "checker");
    test_path_join(sub, sizeof(sub), root, "sub folder");
    test_mkdir_p(sub);
    test_path_join(path, sizeof(path), sub, "first file.py");
    test_write_string(path, "x = 1\n");
    test_path_join(path, sizeof(path), sub, "second.py");
    test_write_string(path, "y = 2\n");
    assert(realpath(argv[0], self));
    char *args[] = {"--check files", path};
    wsap_task task = {.command = self, .label = "Check", .cwd = "sub folder",
        .args = args, .arg_count = 2, .env = &(wsap_task_env){"WSAP_TEST_CHECK", "x=two words"},
        .env_count = 1};
    struct wsap_checker *check = wsap_checker_start(&task, root);
    assert(pump(check) == 1);
    assert(!strcmp(wsap_checker_message(check), "Check"));
    int groups = 0;
    wsap_checker_visit(check, report, &groups);
    assert(groups == 2);
    wsap_checker_free(check);
    args[0] = "--fail";
    check = wsap_checker_start(&task, root);
    assert(pump(check) < 0 && strstr(wsap_checker_message(check), "could not start"));
    wsap_checker_free(check);
    args[0] = "--binary";
    check = wsap_checker_start(&task, root);
    assert(pump(check) < 0 && strstr(wsap_checker_message(check), "binary"));
    wsap_checker_free(check);
    args[0] = "--empty-fail";
    check = wsap_checker_start(&task, root);
    assert(pump(check) < 0 && strstr(wsap_checker_message(check), "exited with 2"));
    assert(wsap_checker_poll(check) < 0);
    wsap_checker_visit(check, report, &groups);
    assert(groups == 2);
    wsap_checker_free(check);
    args[0] = "--ok";
    check = wsap_checker_start(&task, root);
    assert(pump(check) == 1);
    assert(wsap_checker_poll(check) == 1);
    wsap_checker_visit(check, report, &groups);
    assert(groups == 2);
    wsap_checker_free(check);
    assert(wsap_checker_poll(NULL) == -1);
    wsap_checker_visit(NULL, report, &groups);
    wsap_task bad_task = {.command = self, .args = NULL, .arg_count = 1};
    assert(!wsap_checker_start(&bad_task, root));
    wsap_task bad_env = {.command = self, .env = &(wsap_task_env){"K", NULL}, .env_count = 1};
    assert(!wsap_checker_start(&bad_env, root));
    wsap_checker_free(wsap_checker_start(&task, root));
    wsap_checker_free(NULL);
    test_temp_dir_remove(root);
    return 0;
}
