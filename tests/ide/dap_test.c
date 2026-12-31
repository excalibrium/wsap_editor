#define _XOPEN_SOURCE 700
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "editor/multicursor.h"
#include "ide/dap.h"
#include "../test_support.h"
#include "../test_frame.h"

#include <assert.h>
#include <time.h>
#include <yyjson.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

static int request(const char *cmd, const char *expected)
{
    char *body = NULL;
    size_t size;
    assert(read_frame(stdin, &body, &size));
    yyjson_doc *doc = yyjson_read(body, size, 0);
    yyjson_val *root = yyjson_doc_get_root(doc);
    assert(yyjson_equals_str(yyjson_obj_get(root, "command"), cmd));
    assert(!expected || strstr(body, expected));
    int seq = (int)yyjson_get_int(yyjson_obj_get(root, "seq"));
    assert(seq > 0);
    yyjson_doc_free(doc);
    free(body);
    return seq;
}

static void reply(int seq, const char *cmd, const char *body)
{
    char buf[1024];
    int n = snprintf(buf, sizeof(buf),
        "{\"type\":\"response\",\"command\":\"%s\",\"request_seq\":%d,"
        "\"success\":%s,\"body\":%s,\"message\":\"launch error\"}",
        cmd, seq, body ? "true" : "false", body ? body : "{}");
    assert(n > 0 && (size_t)n < sizeof(buf));
    write_frame(stdout, buf);
}

static int adapter(bool fail)
{
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    int init = request("initialize", "\"linesStartAt1\":true");
    write_frame(stdout, "{\"type\":\"event\",\"event\":\"initialized\"}");
    reply(init, "initialize", "{\"supportsConfigurationDoneRequest\":true}");
    int launch = request("launch", "sample file.py");
    if (fail) {
        reply(launch, "launch", NULL);
        return 0;
    }
    int bp = request("setBreakpoints", "\"breakpoints\":[{\"line\":3,\"logMessage\":\"i={i}\"},"
                     "{\"line\":4,\"condition\":\"i == 2\"}]");
    reply(bp, "setBreakpoints", "{\"breakpoints\":[{\"verified\":true}]}");
    reply(request("configurationDone", NULL), "configurationDone", "{}");
    reply(launch, "launch", "{}");
    write_frame(stdout, "{\"type\":\"event\",\"event\":\"stopped\",\"body\":{\"reason\":\"step\"}}");
    reply(request("threads", NULL), "threads", "{\"threads\":[{\"id\":7,\"name\":\"main\"}]}");
    reply(request("stackTrace", "\"threadId\":7"), "stackTrace",
          "{\"stackFrames\":[{\"id\":0,\"name\":\"top\"},{\"id\":1,\"name\":\"caller\"}]}");
    int first = request("scopes", "\"frameId\":0");
    int second = request("scopes", "\"frameId\":1");
    reply(second, "scopes", "{\"scopes\":[{\"name\":\"Globals\",\"variablesReference\":3},"
          "{\"name\":\"Locals\",\"variablesReference\":8}]}");
    reply(first, "scopes", "{\"scopes\":[{\"name\":\"Locals\",\"variablesReference\":6}]}");
    reply(request("variables", "\"variablesReference\":8"), "variables",
          "{\"variables\":[{\"name\":\"answer\",\"value\":\"42\"}]}");
    int late = request("variables", "\"variablesReference\":11");
    reply(request("continue", "\"threadId\":7"), "continue", "{}");
    reply(late, "variables", "{\"variables\":[{\"name\":\"late\",\"value\":\"13\"}]}");
    write_frame(stdout, "{\"type\":\"event\",\"event\":\"output\",\"body\":{\"output\":\"ready\"}}");
    request("disconnect", NULL);
    return 0;
}

struct session {
    wsap_dap_client *dap;
    const char *path;
    int configured, frames;
};

static void configure(void *data)
{
    struct session *s = data;
    struct wsap_breakpoints points = {0};
    assert(wsap_breakpoints_toggle(&points, 1));
    assert(wsap_breakpoints_set_enabled(&points, 1, false));
    assert(wsap_breakpoints_toggle(&points, 2));
    assert(wsap_breakpoints_set_log(&points, 2, "i={i}"));
    assert(wsap_breakpoints_toggle(&points, 3));
    assert(wsap_breakpoints_set_condition(&points, 3, "i == 2"));
    char huge[300];
    memset(huge, 'x', sizeof(huge) - 1);
    huge[sizeof(huge) - 1] = '\0';
    assert(!wsap_breakpoints_set_condition(&points, 3, huge));
    assert(wsap_dap_set_breakpoints(s->dap, s->path, &points));
    wsap_breakpoints_free(&points);
    s->configured++;
}

static void frame(const wsap_dap_frame *f, void *data)
{
    struct session *s = data;
    assert(f->id == wsap_dap_frame_id(s->dap));
    s->frames++;
}

static bool console_has(const wsap_dap_client *c, const char *text)
{
    for (size_t i = 0; i < wsap_dap_console_count(c); i++)
        if (strstr(wsap_dap_console_get(c, i), text)) return true;
    return false;
}

static bool variable(const wsap_dap_client *c, const char *key, const char *value)
{
    size_t n;
    const wsap_dap_variable *vars = wsap_dap_variables(c, &n);
    for (size_t i = 0; i < n; i++)
        if (!strcmp(vars[i].name, key) && !strcmp(vars[i].value, value)) return true;
    return false;
}

static void progress(wsap_dap_client *c, int attempt, int line)
{
    if (attempt > 8000 || wsap_dap_poll(c) < 0) {
        fprintf(stderr, "DAP wait at line %d, state %d\n", line, (int)wsap_dap_get_state(c));
        for (size_t i = 0; i < wsap_dap_console_count(c); i++)
            fprintf(stderr, "%s\n", wsap_dap_console_get(c, i));
        wsap_dap_destroy(c);
        abort();
    }
    nanosleep(&(struct timespec){0, 1000000L}, NULL);
}

#define WAIT(condition) do { \
    for (int i = 0; !(condition); ++i) progress(c, i, __LINE__); \
} while (0)

static void real_session(const char *python, const char *root, struct session *s)
{
    wsap_dap_client *c = s->dap;
    test_write_string(s->path,
        "total = 0\n"
        "for i in range(4):\n"
        "    value = i + 1\n"
        "    total += value\n"
        "print('sum', total)\n");
    assert(wsap_dap_add_watch(c, "total + i"));
    assert(wsap_dap_start_python(c, python, s->path, root));
    assert(!strcmp(wsap_dap_python_launch(c)->adapter, python));
    for (int run = 0; run < 2; ++run) {
        if (run) assert(wsap_dap_rerun(c));
        WAIT(variable(c, "total", "3") && wsap_dap_watch_result(c, 0));
        assert(!strcmp(wsap_dap_watch_result(c, 0), "5"));
        assert(wsap_dap_get_state(c) == WSAP_DAP_STOPPED);
        assert(!strcmp(wsap_dap_stop_reason(c), "breakpoint"));
        size_t count;
        const wsap_dap_frame *frames = wsap_dap_frames(c, &count);
        assert(count && frames[0].line == 4 && strstr(frames[0].source_path, "sample file.py"));
        assert(console_has(c, "i=0") && console_has(c, "i=2"));
        if (!run) {
            assert(wsap_dap_evaluate(c, "value * 19", wsap_dap_frame_id(c)));
            WAIT(console_has(c, "57"));
            assert(wsap_dap_step_over(c));
            WAIT(variable(c, "total", "6"));
        }
        assert(wsap_dap_continue(c));
        WAIT(wsap_dap_get_state(c) == WSAP_DAP_EXITED);
        assert(!wsap_dap_exit_code(c) && console_has(c, "sum"));
        assert(wsap_dap_frame_id(c) == -1 && !wsap_dap_watch_result(c, 0));
    }
    assert(wsap_dap_remove_watch(c, 0));
    fprintf(stderr, "debugpy verified\n");
}

int main(int argc, char **argv)
{
    if (argc > 1) return adapter(!strcmp(argv[1], "--fail"));
    char root[PATH_MAX], sub[PATH_MAX], path[PATH_MAX], self[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "dap");
    test_path_join(sub, sizeof(sub), root, "project with spaces");
    test_mkdir_p(sub);
    test_path_join(path, sizeof(path), sub, "sample file.py");
    assert(realpath(argv[0], self));
    struct session s = {.path = path};
    wsap_dap_client *c = s.dap = wsap_dap_create(&(wsap_dap_callbacks){
        .on_configure = configure, .on_frame = frame, .user_data = &s});
    assert(c && !wsap_dap_continue(c) && !wsap_dap_pause(c));
    const char *arg = "--session";
    assert(wsap_dap_start(c, self, &arg, 1, path, NULL, 0, sub, 0));
    WAIT(s.frames);
    assert(wsap_dap_take_inspector_change(c));
    assert(!wsap_dap_take_inspector_change(c));
    assert(s.configured == 1 && wsap_dap_stopped_thread_id(c) == 7);
    assert(wsap_dap_request_scopes(c, 1));
    WAIT(variable(c, "answer", "42"));
    assert(wsap_dap_variables_ref(c) == 8 && s.frames == 2);
    assert(wsap_dap_request_variables(c, 11));
    assert(wsap_dap_continue(c));
    WAIT(console_has(c, "ready"));
    size_t count;
    assert(wsap_dap_get_state(c) == WSAP_DAP_RUNNING && !wsap_dap_variables(c, &count) && !count);
    assert(wsap_dap_stop(c));
    arg = "--fail";
    assert(wsap_dap_start(c, self, &arg, 1, path, NULL, 0, sub, 0));
    WAIT(wsap_dap_get_state(c) == WSAP_DAP_EXITED);
    assert(wsap_dap_exit_code(c) != 0 && console_has(c, "launch error"));
    const char *python = getenv("WSAP_TEST_PYTHON");
    if (python && *python) real_session(python, sub, &s);
    wsap_dap_destroy(c);
    test_temp_dir_remove(root);
    return 0;
}
