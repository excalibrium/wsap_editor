#define _POSIX_C_SOURCE 200809L

#include "ide/problems.h"
#include "../test_support.h"

static bool check_report(const struct wsap_problem_report *r, void *data)
{
    size_t *count = data;
    assert(r->count == 2 && r->provider == 1);
    assert(!strcmp(r->items[0].message, "unknown name"));
    assert(!strcmp(r->items[0].source, "server"));
    assert(!strcmp(r->items[1].message, "other"));
    assert(!strcmp(r->items[1].code_url, "https://example.org/rule"));
    assert(r->items[1].range.start.character == 8);
    *count += r->count;
    return true;
}

static bool stop_after_first(const struct wsap_problem_report *r, void *data)
{
    (void)r;
    size_t *seen = data;
    (*seen)++;
    return false;
}

int main(void)
{
    assert(wsap_problem_severity(1) == EDITOR_SEVERITY_ERROR);
    assert(wsap_problem_severity(2) == EDITOR_SEVERITY_WARNING);
    assert(wsap_problem_severity(3) == EDITOR_SEVERITY_INFO);
    assert(wsap_problem_severity(4) == EDITOR_SEVERITY_HINT);
    assert(wsap_problem_severity(99) == EDITOR_SEVERITY_ERROR);

    char root[PATH_MAX], path[PATH_MAX], other[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "problems");
    test_path_join(path, sizeof(path), root, "first.py");
    test_path_join(other, sizeof(other), root, "second.py");
    test_write_string(path, "x = y\n");
    test_write_string(other, "a = b\n");
    struct wsap_problems p = {0};
    char msg[] = "unknown name";
    wsap_lsp_diagnostic ds[] = {
        {.range.start.character = 8, .severity = 2, .message = "other", .code_url = "https://example.org/rule"},
        {.severity = 1, .message = msg},
        {.severity = 1, .message = msg},
    };
    assert(wsap_problems_publish(&p, path, 1, "server", ds, 3, false, false, 7));
    msg[0] = 'x';
    size_t total = 0;
    wsap_problems_visit(&p, check_report, &total);
    assert(total == 2 && p.counts[0] == 1 && p.counts[1] == 1);
    assert(wsap_problems_set_open(&p, path, true, check_report, &total));
    wsap_problems_visit(&p, check_report, &total);
    assert(total == 4 && !p.counts[0] && !p.counts[1]);
    assert(wsap_problems_set_open(&p, path, false, NULL, NULL));
    assert(wsap_problems_publish(&p, other, 1, "server", ds, 1, false, false, 8));
    assert(wsap_problems_publish(&p, other, 2, "server", ds, 1, false, false, 0));
    assert(p.size == 3 && p.counts[1] == 3);
    assert(!wsap_problems_finish(&p, 1, 8, true) && p.pending == 1);
    assert(!wsap_problems_publish(&p, other, 2, "server", ds, 2, false, true, 0));
    assert(!wsap_problems_publish(&p, other, 2, "server", ds + 1, 1, false, true, 0));
    assert(p.pending == 2 && p.counts[1] == 3);
    wsap_problems_resume(&p);
    assert(!p.pending && p.size == 2 && p.counts[0] == 1 && p.counts[1] == 1);
    assert(!wsap_problems_finish(&p, 2, 20, false));
    assert(wsap_problems_finish(&p, 1, 0, true));
    assert(p.size == 1 && !p.counts[1]);
    test_write_string(other, "changed\n");
    assert(!wsap_problems_recheck(&p, path));
    assert(wsap_problems_recheck(&p, root));
    assert(!p.size && !p.counts[0]);

    for (unsigned i = 0; i < 100; ++i) {
        char filename[24];
        snprintf(filename, sizeof(filename), "f%u.py", i);
        test_path_join(other, sizeof(other), root, filename);
        test_write_string(other, "x\n");
        assert(wsap_problems_publish(&p, other, 4, "server", ds, 1, false, false, 3));
    }
    assert(!wsap_problems_publish(&p, path, 1, "server", ds, 3, false, true, 0));
    assert(unlink(path) == 0);
    wsap_problems_resume(&p);
    assert(!p.pending && p.size == 100 && p.counts[1] == 100);
    assert(wsap_problems_publish(&p, other, 4, NULL, NULL, 0, false, false, 0));
    assert(p.counts[1] == 99);
    size_t seen = 0;
    wsap_problems_visit(&p, stop_after_first, &seen);
    assert(seen == 1);
    assert(wsap_problems_publish(&p, other, 4, "server", ds, 1, false, false, 9));
    test_write_string(other, "changed on disk\n");
    assert(wsap_problems_set_open(&p, other, true, NULL, NULL));
    assert(p.size == 99);
    assert(!wsap_problems_publish(&p, other, 4, "server", ds, 1, true, false, 1));
    assert(wsap_problems_set_open(&p, other, false, NULL, NULL));
    assert(wsap_problems_publish(&p, other, 4, "server", ds, 1, false, false, 2));
    assert(unlink(other) == 0);
    assert(!wsap_problems_publish(&p, other, 1, NULL, ds, 1, false, false, 0));
    assert(!wsap_problems_publish(&p, path, 1, NULL, NULL, 0, false, true, 0));
    assert(wsap_problems_finish(&p, 4, 0, false));
    assert(!p.counts[1] && !p.size && !p.pending);
    wsap_problems_clear(&p);
    test_temp_dir_remove(root);
    return 0;
}
