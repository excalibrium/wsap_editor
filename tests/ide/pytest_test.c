#define _XOPEN_SOURCE 700
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "ide/python/pytest.h"
#include "../test_support.h"

#include <time.h>

static void pump(struct wsap_pytest *run)
{
    assert(run && run->io && wsap_pytest_fd(run) >= 0);
    for (int i = 0; i < 10000; ++i) {
        if (wsap_pytest_poll(run) && !run->io) {
            assert(wsap_pytest_fd(run) < 0 && !wsap_pytest_needs_poll(run));
            assert(!wsap_pytest_poll(run));
            return;
        }
        nanosleep(&(struct timespec){0, 1000000L}, NULL);
    }
    assert(0 && "pytest worker timed out");
}

static int worker(int argc, char **argv)
{
    assert(argc == 6 && !strcmp(argv[2], "-c") && strstr(argv[3], "pytest.main"));
    assert(strstr(argv[4], "test file.py"));
    const char *line = argv[5];
    if (!strcmp(line, "1")) {
        puts("not a worker event");
        return 1;
    }
    if (!strcmp(line, "2")) {
        fputs("{\"event\":", stdout);
        return 1;
    }
    if (!strcmp(line, "3")) {
        for (int i = 0; i < 300 * 1024; ++i) putchar('a');
        return 0;
    }
    if (!strcmp(line, "4")) {
        for (;;) nanosleep(&(struct timespec){1, 0}, NULL);
    }
    if (!strcmp(line, "5")) {
        puts("{\"event\":\"collection\",\"id\":\"file.py\",\"status\":\"failed\","
             "\"line\":2,\"ms\":0,\"message\":\"syntax\"}");
    } else if (!strcmp(line, "-1")) {
        /* Enough IDs to fill the pipe. Only failures belong in this JSON list. */
        char data[128];
        const char prefix[] = "[\"test_case[\\\"0\\\"]\",";
        assert(fgets(data, sizeof(data), stdin) && !strncmp(data, prefix, sizeof(prefix) - 1));
        size_t n = strlen(data);
        int ch, last = 0;
        while ((ch = getchar()) != EOF) {
            last = ch;
            ++n;
        }
        assert(n > 65536 && last == ']');
        puts("{\"event\":\"collected\",\"count\":1}");
        puts("{\"event\":\"test\",\"id\":\"fixed\",\"status\":\"passed\","
             "\"line\":1,\"ms\":0.3,\"message\":\"\"}");
    } else {
        assert(!strcmp(line, "0"));
        puts("{\"event\":\"collected\",\"count\":4097}");
        puts("{\"event\":\"test\",\"id\":\"skip\",\"status\":\"skipped\","
             "\"line\":2,\"ms\":0.1,\"message\":\"No network\"}");
        for (int i = 0; i < 4096; ++i)
            printf("{\"event\":\"test\",\"id\":\"test_case[\\\"%d\\\"]\",\"status\":\"failed\","
                   "\"line\":17,\"ms\":5.1,\"message\":\"bad\\noutput\"}\n", i);
    }
    puts("{\"event\":\"finished\",\"message\":\"\"}");
    return 0;
}

static void real_tests(const char *root, const char *python)
{
    char path[PATH_MAX];
    test_path_join(path, sizeof(path), root, "test_score.py");
    test_write_string(path,
        "import pytest\n"
        "class TestBox:\n"
        "    @pytest.mark.parametrize('n', [0, 2], ids=['zero', 'two words'])\n"
        "    def test_points(self, n):\n"
        "        print('debug text\\0end')\n"
        "        assert n == 0\n"
        "    @pytest.mark.skip(reason='later')\n"
        "    def test_skip(self): pass\n"
        "def test_ok(): pass\n");
    struct wsap_pytest *run = wsap_pytest_start(root, path, python, NULL, 0, NULL);
    pump(run);
    assert(!run->message[0] && run->total == 4 && run->count == 4);
    assert(run->passed == 2 && run->failed == 1 && run->skipped == 1);
    assert(run->items[1].status == WSAP_TEST_FAILED && run->items[1].line == 6);
    assert(strstr(run->items[1].id, "TestBox::test_points[two words]"));
    assert(strstr(run->items[1].message, "assert") && strstr(run->items[1].message, "debug text\\0end"));
    assert(strstr(run->items[2].message, "later"));
    struct wsap_pytest *rerun = wsap_pytest_start(root, path, python, NULL, 0, run);
    wsap_pytest_free(run);
    pump(rerun);
    assert(rerun->total == 1 && rerun->failed == 1);
    assert(strstr(rerun->items[0].id, "[two words]"));
    wsap_pytest_free(rerun);
    for (uint32_t i = 3; i <= 6; i += 3) {
        run = wsap_pytest_start(root, path, python, NULL, i, NULL);
        pump(run);
        assert(run->count == 2 && run->failed == 1 && run->passed == 1);
        wsap_pytest_free(run);
    }
    run = wsap_pytest_start(root, path, python, NULL, 1, NULL);
    pump(run);
    assert(!run->count && strstr(run->message, "cursor"));
    wsap_pytest_free(run);

    test_write_string(path, "# changed\ndef broken(\n");
    run = wsap_pytest_start(root, path, python, NULL, 0, NULL);
    pump(run);
    assert(run->failed == 1 && run->items[0].collection && run->items[0].line == 2);
    wsap_pytest_free(run);
}

int main(int argc, char **argv)
{
    if (argc > 1 && !strcmp(argv[1], "-u")) return worker(argc, argv);
    assert(!wsap_pytest_poll(NULL) && !wsap_pytest_needs_poll(NULL));
    wsap_pytest_free(NULL);
    char root[PATH_MAX], self[PATH_MAX], path[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "pytest");
    test_env_isolate(root);
    assert(realpath(argv[0], self));
    test_path_join(path, sizeof(path), root, "test file.py");
    assert(!wsap_pytest_start(root, path, "", NULL, 0, NULL));
    struct wsap_pytest *run = wsap_pytest_start(root, path, self, NULL, 0, NULL);
    pump(run);
    assert(!run->message[0] && run->failed == 4096 && run->skipped == 1 && run->count == 4097);
    assert(run->items[1].line == 17 && !strcmp(run->items[1].message, "bad\noutput"));
    assert(!wsap_pytest_start(root, "other.py", self, NULL, 0, run));
    struct wsap_pytest *rerun = wsap_pytest_start(root, path, self, NULL, 0, run);
    wsap_pytest_free(run);
    assert(wsap_pytest_needs_poll(rerun));
    pump(rerun);
    assert(!rerun->message[0] && rerun->passed == 1 && !rerun->failed);
    assert(!wsap_pytest_start(root, path, self, NULL, 0, rerun));
    wsap_pytest_free(rerun);

    for (uint32_t i = 1; i <= 3; ++i) {
        run = wsap_pytest_start(root, path, self, NULL, i, NULL);
        pump(run);
        assert(run->message[0] && !run->count);
        wsap_pytest_free(run);
    }
    run = wsap_pytest_start(root, path, self, NULL, 4, NULL);
    assert(run && run->io);
    wsap_pytest_cancel(run);
    assert(run->canceled && !run->io && strstr(run->message, "canceled"));
    wsap_pytest_free(run);
    run = wsap_pytest_start(root, path, self, NULL, 5, NULL);
    pump(run);
    assert(run->failed && run->items[0].collection);
    rerun = wsap_pytest_start(root, path, self, NULL, 0, run);
    wsap_pytest_free(run);
    pump(rerun);
    assert(rerun->failed == 4096);
    wsap_pytest_free(rerun);
    const char *python = getenv("WSAP_TEST_PYTHON");
    if (python && *python) real_tests(root, python);
    test_temp_dir_remove(root);
    return 0;
}
