#define _POSIX_C_SOURCE 200809L

#include "ide/python/kernel.h"
#include "ide/python/python.h"
#include "ide/process/subprocess.h"
#include "python_kernel.h"

#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <yyjson.h>

#define FRAME_PREFIX "__WSAP_NB_FRAME__"
#define MAX_FRAME (32u * 1024u * 1024u)

struct wsap_notebook_kernel {
    struct wsap_process child;
    char *interpreter;
    uint64_t id;
    char *send;
    size_t sent, length;
    struct wsap_capture input;
    size_t scanned;
    bool busy, reading;
};

wsap_notebook_kernel *wsap_kernel_start(const char *interpreter, const char *root, const char *venv)
{
    if (!interpreter || !*interpreter) return NULL;
    wsap_notebook_kernel *k = calloc(1, sizeof(*k));
    if (!k) return NULL;
    char *env[3] = {0};
    const char *args[] = {"-u", "-X", "utf8", "-c", WSAP_PYTHON_KERNEL, FRAME_PREFIX};
    k->interpreter = strdup(interpreter);
    bool ok = k->interpreter && wsap_python_environment(venv, env) &&
        wsap_start_tool(&k->child, (struct wsap_spawn){
            .cwd = root, .process_group = true, .errors = WSAP_MERGE,
            .env = (const char *const *)env, .env_count = env[0] ? (env[1] ? 2u : 1u) : 0u,
#ifdef _WIN32
            .interrupt_event = true,
#endif
        }, interpreter, args, sizeof(args) / sizeof(args[0]));
    free(env[0]);
    free(env[1]);
    if (ok) return k;
    free(k->interpreter);
    free(k);
    return NULL;
}

void wsap_kernel_free(wsap_notebook_kernel *k)
{
    if (!k) return;
    wsap_process_stop(&k->child, 0);
    free(k->interpreter);
    free(k->send);
    free(k->input.data);
    free(k);
}

const char *wsap_kernel_interpreter(const wsap_notebook_kernel *k)
{
    return k ? k->interpreter : NULL;
}

bool wsap_kernel_running(const wsap_notebook_kernel *k)
{
    return k && wsap_process_running(&k->child);
}

bool wsap_kernel_interrupt(wsap_notebook_kernel *k)
{
    return k && wsap_process_interrupt(&k->child);
}

bool wsap_kernel_busy(const wsap_notebook_kernel *k)
{
    return k && k->busy;
}

bool wsap_kernel_reading(const wsap_notebook_kernel *k)
{
    return k && k->reading;
}

int wsap_kernel_fd(const wsap_notebook_kernel *k)
{
    return k && k->busy ? wsap_pipe_fd(k->child.out) : -1;
}

bool wsap_kernel_needs_poll(const wsap_notebook_kernel *k)
{
    return k && k->busy && (k->send || wsap_kernel_fd(k) < 0);
}

static bool queue_json(wsap_notebook_kernel *k, yyjson_mut_doc *doc)
{
    char *line = yyjson_mut_write(doc, 0, &k->length);
    if (!line) return false;
    line[k->length++] = '\n';
    k->send = line;
    k->sent = 0;
    k->busy = true;
    k->reading = false;
    return true;
}

static bool submit(wsap_notebook_kernel *k, const char *source, const char *path, uint32_t first)
{
    if (!k || k->busy || !source || wsap_process_wait(&k->child, 0)) return false;
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) return false;
    yyjson_mut_val *obj = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, obj);
    bool ok = obj && yyjson_mut_obj_add_uint(doc, obj, "id", ++k->id) &&
              yyjson_mut_obj_add_str(doc, obj, "code", source) &&
              (!path || (yyjson_mut_obj_add_str(doc, obj, "path", path) &&
                         yyjson_mut_obj_add_uint(doc, obj, "first", first))) &&
              queue_json(k, doc);
    yyjson_mut_doc_free(doc);
    return ok;
}

bool wsap_kernel_submit(wsap_notebook_kernel *k, const char *source, const char *path,
                         uint32_t first_line)
{
    return path && *path && first_line && submit(k, source, path, first_line);
}

bool wsap_kernel_reply(wsap_notebook_kernel *k, const char *line)
{
    if (!k || !k->reading || k->send) return false;
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) return false;
    yyjson_mut_val *value = line ? yyjson_mut_str(doc, line) : yyjson_mut_null(doc);
    yyjson_mut_doc_set_root(doc, value);
    bool ok = value && queue_json(k, doc);
    yyjson_mut_doc_free(doc);
    return ok;
}

static bool flush_request(wsap_notebook_kernel *k)
{
    if (!k->send) return true;
    ssize_t n = wsap_pipe_write(k->child.in, k->send + k->sent, k->length - k->sent);
    if (n < 0) return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
    k->sent += (size_t)n;
    if (k->sent == k->length) {
        free(k->send);
        k->send = NULL;
    }
    return true;
}

/* A prompt or print(..., end="") can precede a control message on the same
 * line. Retain the output and consume only a valid frame for this request. */
static bool parse_line(wsap_notebook_kernel *k, char *line, size_t length, int *status,
                       char **output, wsap_kernel_line_cb callback, void *data)
{
    if (length && line[length - 1] == '\r') --length;
    for (size_t i = 0; i < length; ++i) if (!line[i]) line[i] = ' ';
    line[length] = '\0';
    char *frame = line;
    while ((frame = strstr(frame, FRAME_PREFIX))) {
        char *json = frame + sizeof(FRAME_PREFIX) - 1u;
        yyjson_doc *doc = yyjson_read(json, length - (size_t)(json - line), 0);
        yyjson_val *obj = yyjson_doc_get_root(doc);
        yyjson_val *id = yyjson_obj_get(obj, "id");
        if (yyjson_is_uint(id) && yyjson_get_uint(id) == k->id) {
            bool reading = yyjson_is_true(yyjson_obj_get(obj, "input"));
            yyjson_val *rc = yyjson_obj_get(obj, "rc");
            yyjson_val *result = yyjson_obj_get(obj, "output");
            bool valid = reading ? !output : yyjson_is_int(rc) && yyjson_is_str(result);
            if (valid && output) {
                *output = strdup(yyjson_get_str(result));
                valid = *output != NULL;
            }
            if (valid) {
                if (!reading) {
                    int64_t code = yyjson_get_sint(rc);
                    *status = code < INT_MIN ? INT_MIN : (code > INT_MAX ? INT_MAX : (int)code);
                }
                k->busy = k->reading = reading;
                if (frame != line && callback) callback(data, line, (size_t)(frame - line));
            }
            yyjson_doc_free(doc);
            return valid;
        }
        yyjson_doc_free(doc);
        frame = json;
    }
    if (callback) callback(data, line, length);
    return true;
}

static bool exchange(wsap_notebook_kernel *k, int *status, char **output,
                     wsap_kernel_line_cb callback, void *data)
{
    struct wsap_capture *buf = &k->input;
    if (k->child.out == WSAP_NO_PIPE || !flush_request(k) ||
        !wsap_collect_pipe(&k->child.out, buf, MAX_FRAME + 1u)) return false;
    size_t used = 0;
    bool stopped = false;
    while (k->scanned < buf->size) {
        if (!k->busy || k->reading) {
            stopped = true;
            break;
        }
        char *end = memchr(buf->data + k->scanned, '\n', buf->size - k->scanned);
        if (!end) break;
        size_t length = (size_t)(end - buf->data) - used;
        if (!parse_line(k, buf->data + used, length, status, output, callback, data)) return false;
        used += length + 1;
        k->scanned = used;
    }
    if (used) {
        buf->size -= used;
        memmove(buf->data, buf->data + used, buf->size);
    }
    k->scanned = stopped ? 0 : buf->size;
    if (!k->busy && !buf->size && buf->capacity > 65536) {
        free(buf->data);
        *buf = (struct wsap_capture){0};
    }
    return !k->busy || k->child.out != WSAP_NO_PIPE;
}

bool wsap_kernel_poll(wsap_notebook_kernel *k, wsap_kernel_line_cb callback,
                       void *data, int *status)
{
    return k && status && (!k->busy || exchange(k, status, NULL, callback, data));
}

int wsap_kernel_cell(wsap_notebook_kernel *k, const char *source, char **output)
{
    if (!output) return -1;
    *output = NULL;
    if (!submit(k, source, NULL, 0)) return -1;
    int status = -1;
    while (k->busy) {
        if (!exchange(k, &status, output, NULL, NULL)) return -1;
        if (!k->busy) break;
        struct pollfd fds[2] = {
            {.fd = wsap_pipe_fd(k->child.out), .events = POLLIN},
            {.fd = wsap_pipe_fd(k->child.in), .events = POLLOUT},
        };
        if (poll(fds, k->send ? 2 : 1, 100) < 0 && errno != EINTR) return -1;
    }
    return status;
}
