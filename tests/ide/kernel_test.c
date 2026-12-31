#define _XOPEN_SOURCE 700
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "ide/python/kernel.h"
#include "platform/program.h"
#include "../test_support.h"

#include <time.h>

struct transcript {
    char text[4096];
    size_t length, lines;
    bool saw_trailing;
};

static void append_line(void *data, const char *text, size_t size)
{
    struct transcript *log = data;
    assert(log->length + size + 2 <= sizeof(log->text));
    if (size == 8 && !memcmp(text, "trailing", 8)) log->saw_trailing = true;
    memcpy(log->text + log->length, text, size);
    log->length += size;
    log->text[log->length++] = '\n';
    log->text[log->length] = 0;
    ++log->lines;
}

static int pump(wsap_notebook_kernel *k, struct transcript *log, bool reading)
{
    int status = -1;
    for (int i = 0; i < 10000; ++i) {
        assert(wsap_kernel_poll(k, append_line, log, &status));
        if (!wsap_kernel_busy(k) || wsap_kernel_reading(k)) {
            assert(wsap_kernel_busy(k) == reading && wsap_kernel_reading(k) == reading);
            assert(reading || (wsap_kernel_fd(k) < 0 && !wsap_kernel_needs_poll(k)));
            return status;
        }
        nanosleep(&(struct timespec){0, 1000000L}, NULL);
    }
    assert(0 && "Python did not respond");
    return -1;
}

static void execute(wsap_notebook_kernel *k, const char *source, int code, const char *expected)
{
    struct transcript log = {0};
    assert(wsap_kernel_submit(k, source, "harvest.py", 17));
    assert(wsap_kernel_busy(k) && wsap_kernel_fd(k) >= 0 && wsap_kernel_needs_poll(k));
    assert(!wsap_kernel_submit(k, "raise AssertionError", "other.py", 1));
    int status = pump(k, &log, false);
    if (status != code)
        fprintf(stderr, "Expected status %d, got %d for %.100s\n%s", code, status, source, log.text);
    assert(status == code);
    assert(strstr(log.text, expected));
}

int main(void)
{
    char root[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "python-kernel");
    test_env_isolate(root);
    assert(!wsap_kernel_start(NULL, root, NULL));
    wsap_notebook_kernel *k = wsap_kernel_start(WSAP_PYTHON_EXE, root, NULL);
    assert(k && wsap_kernel_running(k) && !wsap_kernel_busy(k));
    assert(!wsap_kernel_reply(k, "no input requested"));
    assert(!wsap_kernel_submit(k, "1", NULL, 1));
    execute(k, "    def price(x):\r\n        return x * 7\r\n\r\n    price(6)", 0, "42\n");
    execute(k, "(_, __file__, price(3))", 0, "(42, 'harvest.py', 21)");
    execute(k, "    amount = 6\r\r    price(amount)", 0, "42\n");
    execute(k, "print('café: 世界', end='')", 0, "café: 世界\n");
    execute(k, "x = 3\nraise ValueError('bad')", 1, "harvest.py\", line 18");
    execute(k, "elif:", 1, "SyntaxError");
    execute(k, "print('__WSAP_NB_FRAME__', end='')", 0, "__WSAP_NB_FRAME__");
    execute(k, "x + price(3)", 0, "24");
    execute(k, "raise SystemExit(12)", 12, "");
    execute(k, "x", 0, "3\n");

    struct transcript log = {0};
    assert(wsap_kernel_submit(k, "name = input('Name? ')\nprint(name)", "<console>", 1));
    pump(k, &log, true);
    assert(!strcmp(log.text, "Name? \n"));
    assert(!wsap_kernel_submit(k, "x = 7", "<console>", 1));
    assert(wsap_kernel_reply(k, "\"Ada\""));
    assert(pump(k, &log, false) == 0 && strstr(log.text, "\"Ada\"\n"));
    assert(wsap_kernel_submit(k, "input()", "<console>", 1));
    pump(k, &log, true);
    assert(wsap_kernel_reply(k, NULL));
    assert(pump(k, &log, false) == 130 && strstr(log.text, "KeyboardInterrupt"));

    /* Exceed the pipe capacity in both directions. */
    size_t count = 240000;
    char *source = malloc(count + 32);
    assert(source);
    strcpy(source, "points = '");
    memset(source + 10, 'a', count);
    strcpy(source + 10 + count, "'\nlen(points)");
    execute(k, source, 0, "240000\n");
    free(source);
    char *output = NULL;
    assert(wsap_kernel_cell(k, "print(points)", &output) == 0);
    assert(output && strlen(output) == count + 1);
    free(output);

    /* A completion frame and a trailing line in one read must not glue onto the next line. */
    struct transcript trail = {0};
    assert(wsap_kernel_submit(k,
        "import os\n"
        "os.write(1, b'__WSAP_NB_FRAME__{\"id\":15,\"rc\":0,\"output\":\"\"}\\ntrailing\\n')\n"
        "print('done15')\n",
        "<console>", 1));
    assert(pump(k, &trail, false) == 0);
    assert(wsap_kernel_submit(k, "print('next16')", "<console>", 1));
    assert(pump(k, &trail, false) == 0);
    assert(trail.saw_trailing && strstr(trail.text, "trailing\n") && strstr(trail.text, "next16\n"));

    assert(wsap_kernel_submit(k, "import os\nos._exit(5)", "<console>", 1));
    for (int i = 0;; ++i) {
        int status;
        if (!wsap_kernel_poll(k, NULL, NULL, &status)) break;
        assert(i < 4000);
        nanosleep(&(struct timespec){0, 1000000L}, NULL);
    }
    int status = 0;
    assert(!wsap_kernel_poll(k, NULL, NULL, &status));
    assert(!wsap_kernel_poll(NULL, NULL, NULL, &status));
    wsap_kernel_free(k);
    test_temp_dir_remove(root);
    return 0;
}
