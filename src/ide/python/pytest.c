#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE

#include "ide/python/pytest.h"
#include "ide/config_file.h"
#include "ide/python/python.h"
#include "ide/process/subprocess.h"
#include "pytest_runner.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <yyjson.h>

enum { MAX_CASES = 65536, MAX_EVENT = 256 * 1024, MAX_OUTPUT = 32 * 1024 * 1024 };

struct wsap_pytest_io {
    struct wsap_process child;
    struct wsap_capture output;
    char *selection;
    size_t sent, length, total;
    bool finished;
};

static char *failed_ids(const struct wsap_pytest *previous, size_t *length)
{
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) return NULL;
    yyjson_mut_val *ids = yyjson_mut_arr(doc);
    char *json = NULL;
    if (!ids) goto done;
    yyjson_mut_doc_set_root(doc, ids);
    for (size_t i = 0; i < previous->count; ++i) {
        const struct wsap_test_result *row = &previous->items[i];
        if (row->status == WSAP_TEST_FAILED && !yyjson_mut_arr_add_str(doc, ids, row->id))
            goto done;
    }
    json = yyjson_mut_write(doc, 0, length);
done:
    yyjson_mut_doc_free(doc);
    return json;
}

struct wsap_pytest *wsap_pytest_start(const char *root, const char *path, const char *python,
                                      const char *venv, uint32_t line,
                                      const struct wsap_pytest *previous)
{
    if (!root || !*root || !path || !*path || !python || !*python) return NULL;
    if (previous && (!previous->failed || previous->io || !previous->root || !previous->path ||
                     strcmp(previous->root, root) ||
                     strcmp(previous->path, path))) return NULL;
    struct wsap_pytest *run = calloc(1, sizeof(*run));
    struct wsap_pytest_io *io = calloc(1, sizeof(*io));
    char *env[3] = {0};
    if (!run || !io) goto fail;
    run->root = strdup(root);
    run->path = strdup(path);
    if (!run->root || !run->path || !wsap_python_environment(venv, env)) goto fail;

    char target[16];
    snprintf(target, sizeof(target), "%u", previous ? 0u : line);
    if (previous) {
        bool collection = false;
        for (size_t i = 0; i < previous->count; ++i)
            if (previous->items[i].collection) collection = true;
        if (!collection) {
            io->selection = failed_ids(previous, &io->length);
            if (!io->selection) goto fail;
            strcpy(target, "-1");
        }
    }
    /* Pass exact node IDs on stdin. Parameter values can contain quotes and
     * long rerun lists can exceed the Windows command-line length limit. */
    const char *args[] = {"-u", "-c", WSAP_PYTEST_RUNNER, path, target};
    if (!wsap_start_tool(&io->child, (struct wsap_spawn){
            .cwd = root, .process_group = true, .env = (const char *const *)env,
            .env_count = env[0] ? (env[1] ? 2u : 1u) : 0u, .errors = WSAP_MERGE,
        }, python, args, sizeof(args) / sizeof(args[0]))) goto fail;
    if (!io->length) wsap_pipe_close(&io->child.in);
    free(env[0]);
    free(env[1]);
    run->io = io;
    return run;
fail:
    if (io) free(io->selection);
    free(io);
    free(env[0]);
    free(env[1]);
    wsap_pytest_free(run);
    return NULL;
}

int wsap_pytest_fd(const struct wsap_pytest *run)
{
    return run && run->io ? wsap_pipe_fd(run->io->child.out) : -1;
}

bool wsap_pytest_needs_poll(const struct wsap_pytest *run)
{
    return run && run->io && (run->io->child.in != WSAP_NO_PIPE || wsap_pytest_fd(run) < 0);
}

static bool finish(struct wsap_pytest *run, const char *message)
{
    struct wsap_pytest_io *io = run->io;
    wsap_process_stop(&io->child, 0);
    free(io->selection);
    free(io->output.data);
    free(io);
    run->io = NULL;
    if (message) snprintf(run->message, sizeof(run->message), "%s", message);
    return true;
}

static bool record_case(struct wsap_pytest *run, yyjson_val *value, bool collection)
{
    const char *id = wsap_config_string(yyjson_obj_get(value, "id"));
    const char *status = wsap_config_string(yyjson_obj_get(value, "status"));
    const char *message = wsap_config_string(yyjson_obj_get(value, "message"));
    uint64_t line = yyjson_get_uint(yyjson_obj_get(value, "line"));
    if (!id || !*id || !status || !message || !line || line > UINT32_MAX || run->count == MAX_CASES)
        return false;
    enum wsap_test_status state;
    if (!strcmp(status, "passed")) state = WSAP_TEST_PASSED;
    else if (!strcmp(status, "failed")) state = WSAP_TEST_FAILED;
    else if (!strcmp(status, "skipped")) state = WSAP_TEST_SKIPPED;
    else return false;
    if (run->count == run->capacity) {
        size_t cap = run->capacity ? run->capacity * 2 : 16;
        struct wsap_test_result *rows = realloc(run->items, cap * sizeof(*rows));
        if (!rows) return false;
        run->items = rows;
        run->capacity = cap;
    }
    struct wsap_test_result row = {
        .id = strdup(id), .message = *message ? strdup(message) : NULL,
        .line = (uint32_t)line, .status = state, .collection = collection,
        .ms = yyjson_get_num(yyjson_obj_get(value, "ms")),
    };
    if (!row.id || (*message && !row.message)) {
        free(row.id);
        free(row.message);
        return false;
    }
    run->items[run->count++] = row;
    if (state == WSAP_TEST_FAILED) ++run->failed;
    else if (state == WSAP_TEST_SKIPPED) ++run->skipped;
    else ++run->passed;
    return true;
}

static bool report_event(struct wsap_pytest *run, const char *line, size_t length)
{
    if (run->io->finished) return false;
    yyjson_doc *doc = yyjson_read(line, length, 0);
    if (!doc) return false;
    yyjson_val *value = yyjson_doc_get_root(doc);
    const char *kind = wsap_config_string(yyjson_obj_get(value, "event"));
    bool ok = false;
    if (kind && !strcmp(kind, "collected")) {
        yyjson_val *count = yyjson_obj_get(value, "count");
        if (yyjson_is_uint(count) && yyjson_get_uint(count) <= MAX_CASES) {
            run->total = (size_t)yyjson_get_uint(count);
            ok = true;
        }
    } else if (kind && (!strcmp(kind, "finished") || !strcmp(kind, "error"))) {
        const char *message = wsap_config_string(yyjson_obj_get(value, "message"));
        if (message) snprintf(run->message, sizeof(run->message), "%s", message);
        run->io->finished = true;
        ok = true;
    } else if (kind && (!strcmp(kind, "test") || !strcmp(kind, "collection"))) {
        ok = record_case(run, value, kind[0] == 'c');
    }
    yyjson_doc_free(doc);
    return ok;
}

bool wsap_pytest_poll(struct wsap_pytest *run)
{
    if (!run || !run->io) return false;
    struct wsap_pytest_io *io = run->io;
    if (io->child.in != WSAP_NO_PIPE) {
        ssize_t sent = wsap_pipe_write(io->child.in, io->selection + io->sent, io->length - io->sent);
        if (sent > 0) io->sent += (size_t)sent;
        else if (sent < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)
            return finish(run, "Could not send test selection to pytest");
        if (io->sent == io->length) wsap_pipe_close(&io->child.in);
    }
    bool changed = false;
    struct wsap_capture *buf = &io->output;
    if (io->child.out != WSAP_NO_PIPE) {
        size_t old = buf->size;
        if (!wsap_collect_pipe(&io->child.out, buf, MAX_EVENT + 65536u))
            return finish(run, "Could not read pytest results");
        io->total += buf->size - old;
        if (io->total > MAX_OUTPUT) return finish(run, "Test output exceeded 32 MiB");
        size_t used = 0;
        while (used < buf->size) {
            char *line = buf->data + used;
            char *end = memchr(line, '\n', buf->size - used);
            if (!end) break;
            size_t n = (size_t)(end - line);
            if (n > MAX_EVENT || !report_event(run, line, n))
                return finish(run, "Invalid or oversized pytest result");
            used += n + 1;
            changed = true;
        }
        if (used) {
            buf->size -= used;
            if (buf->size) memmove(buf->data, buf->data + used, buf->size);
        }
        if (buf->size > MAX_EVENT) return finish(run, "Test result exceeded 256 KiB");
    }
    if (io->child.out != WSAP_NO_PIPE || !wsap_process_wait(&io->child, 0)) return changed;
    if (!io->finished || buf->size || io->child.signal_number ||
        (io->child.code != 0 && !run->failed && !run->message[0]))
        return finish(run, "pytest stopped before reporting all results");
    return finish(run, NULL);
}

void wsap_pytest_cancel(struct wsap_pytest *run)
{
    if (run && run->io) {
        run->canceled = true;
        finish(run, "Test run canceled");
    }
}

void wsap_pytest_free(struct wsap_pytest *run)
{
    if (!run) return;
    wsap_pytest_cancel(run);
    for (size_t i = 0; i < run->count; ++i) {
        free(run->items[i].id);
        free(run->items[i].message);
    }
    free(run->items);
    free(run->path);
    free(run->root);
    free(run);
}
