#ifdef __linux__
#define _GNU_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#endif

#include "ide/dap.h"
#include "ide/proc_internal.h"
#include "ide/project.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <yyjson.h>

#define WSAP_DAP_CONSOLE_CAP 512u
#define WSAP_DAP_MAX_CONFIG_BYTES (16u * 1024u * 1024u)
#define WSAP_DAP_MAX_MSG_BYTES (64u * 1024u * 1024u)

typedef struct bytebuf {
    char *data;
    size_t len;
    size_t cap;
} bytebuf;

typedef struct pending_eval {
    int64_t seq;
    char *expr;
} pending_eval;

struct wsap_dap_client {
    wsap_dap_state state;
    wsap_dap_callbacks callbacks;
    pid_t pid;
    int stdin_fd;
    int stdout_fd;
    int64_t next_seq;
    bytebuf in_buf;
    bytebuf out_buf;
    size_t out_pos;

    /* Saved parameters for initialized-event launch/attach and rerun. */
    wsap_dap_config last_launch;
    bool has_last_launch;
    bool launched_from_config;
    bool pending_launch;

    wsap_dap_config *configs;
    size_t config_count;
    size_t config_cap;

    char **watches;
    size_t watch_count;
    size_t watch_cap;

    char *console[WSAP_DAP_CONSOLE_CAP];
    size_t console_head;
    size_t console_count;

    wsap_dap_thread *threads;
    size_t thread_count;
    wsap_dap_frame *frames;
    size_t frame_count;
    wsap_dap_scope *scopes;
    size_t scope_count;
    wsap_dap_variable *variables;
    size_t variable_count;

    pending_eval *evals;
    size_t eval_count;
    size_t eval_cap;

    int64_t stopped_thread_id;
    char stop_reason[64];
    int exit_code;
};

static char *dup_str(const char *src)
{
    if (!src)
        return NULL;
    size_t len = strlen(src);
    char *out = malloc(len + 1);
    if (!out)
        return NULL;
    memcpy(out, src, len + 1);
    return out;
}

static char *dup_json_str(yyjson_val *v)
{
    return yyjson_is_str(v) ? dup_str(yyjson_get_str(v)) : NULL;
}

static bool bb_append(bytebuf *bb, const char *src, size_t len)
{
    if (len == 0)
        return true;
    if (bb->len >= SIZE_MAX - 1u || len > SIZE_MAX - 1u - bb->len)
        return false;
    size_t need = bb->len + len + 1;
    if (need > bb->cap) {
        size_t cap = bb->cap ? bb->cap : 4096;
        while (cap < need)
            cap = (cap > SIZE_MAX / 2) ? need : cap * 2;
        char *next = realloc(bb->data, cap);
        if (!next)
            return false;
        bb->data = next;
        bb->cap = cap;
    }
    memcpy(bb->data + bb->len, src, len);
    bb->len += len;
    bb->data[bb->len] = '\0';
    return true;
}

static void bb_consume(bytebuf *bb, size_t n)
{
    if (n >= bb->len) {
        bb->len = 0;
        if (bb->data)
            bb->data[0] = '\0';
        return;
    }
    memmove(bb->data, bb->data + n, bb->len - n);
    bb->len -= n;
    bb->data[bb->len] = '\0';
}

static void free_config_fields(wsap_dap_config *cfg)
{
    free(cfg->label);
    free(cfg->adapter);
    for (size_t i = 0; i < cfg->adapter_arg_count; i++)
        free(cfg->adapter_args[i]);
    free(cfg->adapter_args);
    free(cfg->request);
    free(cfg->program);
    for (size_t i = 0; i < cfg->arg_count; i++)
        free(cfg->args[i]);
    free(cfg->args);
    free(cfg->cwd);
    memset(cfg, 0, sizeof(*cfg));
}

static bool copy_str_list(const char *const *src, size_t count,
                          char ***out_list, size_t *out_count)
{
    *out_list = NULL;
    *out_count = 0;
    if (!src || count == 0)
        return true;
    char **list = calloc(count, sizeof(*list));
    if (!list)
        return false;
    for (size_t i = 0; i < count; i++) {
        list[i] = dup_str(src[i] ? src[i] : "");
        if (!list[i]) {
            for (size_t j = 0; j < i; j++)
                free(list[j]);
            free(list);
            return false;
        }
    }
    *out_list = list;
    *out_count = count;
    return true;
}

static bool clone_config(wsap_dap_config *dst, const wsap_dap_config *src)
{
    memset(dst, 0, sizeof(*dst));
    dst->label = dup_str(src->label ? src->label : "");
    dst->adapter = dup_str(src->adapter ? src->adapter : "");
    dst->request = dup_str(src->request ? src->request : "launch");
    dst->program = dup_str(src->program ? src->program : "");
    dst->cwd = src->cwd ? dup_str(src->cwd) : NULL;
    dst->attach_pid = src->attach_pid;
    if (!dst->label || !dst->adapter || !dst->request || !dst->program ||
        (src->cwd && !dst->cwd) ||
        !copy_str_list((const char *const *)src->adapter_args,
                       src->adapter_arg_count,
                       &dst->adapter_args, &dst->adapter_arg_count) ||
        !copy_str_list((const char *const *)src->args,
                       src->arg_count, &dst->args, &dst->arg_count)) {
        free_config_fields(dst);
        return false;
    }
    return true;
}

static void free_threads(wsap_dap_client *c)
{
    for (size_t i = 0; i < c->thread_count; i++)
        free(c->threads[i].name);
    free(c->threads);
    c->threads = NULL;
    c->thread_count = 0;
}

static void free_frames(wsap_dap_client *c)
{
    for (size_t i = 0; i < c->frame_count; i++) {
        free(c->frames[i].name);
        free(c->frames[i].source_path);
    }
    free(c->frames);
    c->frames = NULL;
    c->frame_count = 0;
}

static void free_scopes(wsap_dap_client *c)
{
    for (size_t i = 0; i < c->scope_count; i++)
        free(c->scopes[i].name);
    free(c->scopes);
    c->scopes = NULL;
    c->scope_count = 0;
}

static void free_variables(wsap_dap_client *c)
{
    for (size_t i = 0; i < c->variable_count; i++) {
        free(c->variables[i].name);
        free(c->variables[i].value);
        free(c->variables[i].type);
    }
    free(c->variables);
    c->variables = NULL;
    c->variable_count = 0;
}

static void set_state(wsap_dap_client *c, wsap_dap_state st)
{
    if (c->state == st)
        return;
    c->state = st;
    if (c->callbacks.on_state_change)
        c->callbacks.on_state_change(st, c->callbacks.user_data);
}

static void push_console(wsap_dap_client *c, const char *category, const char *text)
{
    if (!text)
        return;
    size_t idx = (c->console_head + c->console_count) % WSAP_DAP_CONSOLE_CAP;
    if (c->console_count == WSAP_DAP_CONSOLE_CAP) {
        free(c->console[c->console_head]);
        c->console[c->console_head] = NULL;
        c->console_head = (c->console_head + 1) % WSAP_DAP_CONSOLE_CAP;
    } else {
        c->console_count++;
    }
    c->console[idx] = dup_str(text);
    if (c->callbacks.on_output)
        c->callbacks.on_output(category ? category : "console", text,
                               c->callbacks.user_data);
}

static bool set_nonblock(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0)
        return false;
    return fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

static void flush_out(wsap_dap_client *c)
{
    if (c->stdin_fd < 0 || c->out_pos >= c->out_buf.len)
        return;
    struct pollfd pfd = { .fd = c->stdin_fd, .events = POLLOUT };
    if (poll(&pfd, 1, 0) <= 0 || (pfd.revents & (POLLERR | POLLHUP)))
        return;
    while (c->out_pos < c->out_buf.len) {
        ssize_t nw = wsap_ide_write_pipe(c->stdin_fd, c->out_buf.data + c->out_pos,
                                         c->out_buf.len - c->out_pos);
        if (nw > 0) {
            c->out_pos += (size_t)nw;
        } else if (nw < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            break;
        } else if (nw < 0 && errno == EINTR) {
            continue;
        } else {
            break;
        }
    }
    if (c->out_pos >= c->out_buf.len) {
        c->out_buf.len = 0;
        c->out_pos = 0;
    }
}

static int64_t send_request(wsap_dap_client *c, const char *command,
                            yyjson_mut_doc *mdoc, yyjson_mut_val *args)
{
    if (!c || c->stdin_fd < 0 || !mdoc) {
        yyjson_mut_doc_free(mdoc);
        return -1;
    }
    int64_t seq = c->next_seq++;
    yyjson_mut_val *root = yyjson_mut_obj(mdoc);
    yyjson_mut_doc_set_root(mdoc, root);
    yyjson_mut_obj_add_int(mdoc, root, "seq", seq);
    yyjson_mut_obj_add_str(mdoc, root, "type", "request");
    yyjson_mut_obj_add_strcpy(mdoc, root, "command", command);
    if (args)
        yyjson_mut_obj_add_val(mdoc, root, "arguments", args);

    size_t body_len = 0;
    char *body = yyjson_mut_write(mdoc, 0, &body_len);
    yyjson_mut_doc_free(mdoc);
    if (!body)
        return -1;
    char header[64];
    int hlen = snprintf(header, sizeof(header), "Content-Length: %zu\r\n\r\n", body_len);
    bool ok = (hlen > 0) &&
              bb_append(&c->out_buf, header, (size_t)hlen) &&
              bb_append(&c->out_buf, body, body_len);
    free(body);
    if (!ok)
        return -1;
    flush_out(c);
    return seq;
}

static void close_process(wsap_dap_client *c)
{
    if (c->stdin_fd >= 0) {
        close(c->stdin_fd);
        c->stdin_fd = -1;
    }
    if (c->stdout_fd >= 0) {
        close(c->stdout_fd);
        c->stdout_fd = -1;
    }
    if (c->pid > 0) {
        kill(c->pid, SIGTERM);
        int status = 0;
        while (waitpid(c->pid, &status, 0) < 0 && errno == EINTR) {}
        c->pid = -1;
    }
    c->in_buf.len = 0;
    c->out_buf.len = 0;
    c->out_pos = 0;
    c->pending_launch = false;
}

wsap_dap_client *wsap_dap_create(const wsap_dap_callbacks *callbacks)
{
    wsap_dap_client *c = calloc(1, sizeof(*c));
    if (!c)
        return NULL;
    c->state = WSAP_DAP_IDLE;
    c->pid = -1;
    c->stdin_fd = -1;
    c->stdout_fd = -1;
    c->next_seq = 1;
    if (callbacks)
        c->callbacks = *callbacks;
    return c;
}

void wsap_dap_destroy(wsap_dap_client *c)
{
    if (!c)
        return;
    close_process(c);
    free_config_fields(&c->last_launch);
    wsap_dap_configs_free(c->configs, c->config_count);
    for (size_t i = 0; i < c->watch_count; i++)
        free(c->watches[i]);
    free(c->watches);
    for (size_t i = 0; i < WSAP_DAP_CONSOLE_CAP; i++)
        free(c->console[i]);
    free_threads(c);
    free_frames(c);
    free_scopes(c);
    free_variables(c);
    for (size_t i = 0; i < c->eval_count; i++)
        free(c->evals[i].expr);
    free(c->evals);
    free(c->in_buf.data);
    free(c->out_buf.data);
    free(c);
}

static char *read_file_text(const char *path, size_t *out_len)
{
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return NULL;
    struct stat st;
    if (fstat(fileno(fp), &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size < 0 || (uint64_t)st.st_size > (uint64_t)WSAP_DAP_MAX_CONFIG_BYTES) {
        fclose(fp);
        return NULL;
    }
    size_t sz = (size_t)st.st_size;
    char *buf = malloc(sz + 1u);
    if (!buf) {
        fclose(fp);
        return NULL;
    }
    size_t got = sz > 0u ? fread(buf, 1, sz, fp) : 0u;
    fclose(fp);
    if (got != sz) {
        free(buf);
        return NULL;
    }
    buf[got] = '\0';
    if (out_len)
        *out_len = got;
    return buf;
}

static bool parse_json_str_array(yyjson_val *arr, char ***out_list, size_t *out_count)
{
    *out_list = NULL;
    *out_count = 0;
    if (!yyjson_is_arr(arr))
        return true;
    size_t n = yyjson_arr_size(arr);
    if (n == 0)
        return true;
    char **list = calloc(n, sizeof(*list));
    if (!list)
        return false;
    size_t i, max;
    yyjson_val *v;
    yyjson_arr_foreach(arr, i, max, v) {
        if (yyjson_is_str(v)) {
            char *copy = dup_str(yyjson_get_str(v));
            if (copy)
                list[(*out_count)++] = copy;
        }
    }
    *out_list = list;
    return true;
}

bool wsap_dap_load_configs(const char *root_dir, wsap_dap_config **out_configs,
                           size_t *out_count)
{
    if (!root_dir || !out_configs || !out_count)
        return false;
    *out_configs = NULL;
    *out_count = 0;

    static const char *const k_rel[] = { ".wsap/debug.json", ".zed/debug.json" };
    char *raw = NULL;
    size_t raw_len = 0;
    for (size_t i = 0; i < sizeof(k_rel) / sizeof(k_rel[0]); i++) {
        char *path = wsap_project_resolve_path(root_dir, k_rel[i]);
        if (!path)
            return false;
        raw = read_file_text(path, &raw_len);
        free(path);
        if (raw)
            break;
    }
    if (!raw)
        return false;

    yyjson_read_flag flags = YYJSON_READ_ALLOW_COMMENTS | YYJSON_READ_ALLOW_TRAILING_COMMAS;
    yyjson_doc *doc = yyjson_read(raw, raw_len, flags);
    free(raw);
    if (!doc)
        return false;
    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *arr = yyjson_is_arr(root) ? root : yyjson_obj_get(root, "configurations");
    if (!yyjson_is_arr(arr)) {
        yyjson_doc_free(doc);
        return false;
    }

    size_t n = yyjson_arr_size(arr);
    wsap_dap_config *cfgs = n ? calloc(n, sizeof(*cfgs)) : NULL;
    if (n > 0 && !cfgs) {
        yyjson_doc_free(doc);
        return false;
    }
    size_t count = 0;
    if (cfgs) {
        size_t i, max;
        yyjson_val *cv;
        yyjson_arr_foreach(arr, i, max, cv) {
            if (!yyjson_is_obj(cv))
                continue;
            wsap_dap_config *cfg = &cfgs[count++];
            cfg->label = dup_json_str(yyjson_obj_get(cv, "label"));
            if (!cfg->label)
                cfg->label = dup_json_str(yyjson_obj_get(cv, "name"));
            cfg->adapter = dup_json_str(yyjson_obj_get(cv, "adapter"));
            cfg->request = dup_json_str(yyjson_obj_get(cv, "request"));
            cfg->program = dup_json_str(yyjson_obj_get(cv, "program"));
            cfg->cwd = wsap_project_resolve_path(root_dir, yyjson_get_str(yyjson_obj_get(cv, "cwd")));
            if (!cfg->cwd) {
                wsap_dap_configs_free(cfgs, count);
                yyjson_doc_free(doc);
                return false;
            }
            yyjson_val *pid = yyjson_obj_get(cv, "processId");
            if (yyjson_is_int(pid))
                cfg->attach_pid = (int)yyjson_get_int(pid);
            (void)parse_json_str_array(yyjson_obj_get(cv, "adapterArgs"),
                                       &cfg->adapter_args, &cfg->adapter_arg_count);
            (void)parse_json_str_array(yyjson_obj_get(cv, "args"),
                                       &cfg->args, &cfg->arg_count);
        }
    }
    yyjson_doc_free(doc);
    *out_configs = cfgs;
    *out_count = count;
    return true;
}

void wsap_dap_configs_free(wsap_dap_config *configs, size_t count)
{
    if (!configs)
        return;
    for (size_t i = 0; i < count; i++)
        free_config_fields(&configs[i]);
    free(configs);
}

bool wsap_dap_add_config(wsap_dap_client *c, const wsap_dap_config *config)
{
    if (!c || !config)
        return false;
    if (c->config_count == c->config_cap) {
        size_t ncap = c->config_cap ? c->config_cap * 2 : 8;
        wsap_dap_config *next = realloc(c->configs, ncap * sizeof(*next));
        if (!next)
            return false;
        c->configs = next;
        c->config_cap = ncap;
    }
    if (!clone_config(&c->configs[c->config_count], config))
        return false;
    c->config_count++;
    return true;
}

void wsap_dap_clear_configs(wsap_dap_client *c)
{
    if (!c) return;
    for (size_t i = 0; i < c->config_count; ++i) free_config_fields(&c->configs[i]);
    c->config_count = 0;
}

size_t wsap_dap_config_count(const wsap_dap_client *c)
{
    return c ? c->config_count : 0;
}

const wsap_dap_config *wsap_dap_config_get(const wsap_dap_client *c, size_t index)
{
    if (!c || index >= c->config_count)
        return NULL;
    return &c->configs[index];
}

wsap_dap_state wsap_dap_get_state(const wsap_dap_client *c)
{
    return c ? c->state : WSAP_DAP_IDLE;
}

int wsap_dap_poll_fd(const wsap_dap_client *c)
{
    return c ? c->stdout_fd : -1;
}

bool wsap_dap_has_queued_output(const wsap_dap_client *c)
{
    return c && c->stdin_fd >= 0 && c->out_pos < c->out_buf.len;
}

static void send_pending_launch(wsap_dap_client *c)
{
    if (!c->pending_launch || !c->has_last_launch)
        return;
    c->pending_launch = false;
    const wsap_dap_config *lc = &c->last_launch;
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc)
        return;
    yyjson_mut_val *args = yyjson_mut_obj(mdoc);
    bool is_attach = (lc->attach_pid > 0);
    if (is_attach) {
        yyjson_mut_obj_add_int(mdoc, args, "pid", lc->attach_pid);
        (void)send_request(c, "attach", mdoc, args);
    } else {
        if (lc->program)
            yyjson_mut_obj_add_strcpy(mdoc, args, "program", lc->program);
        if (lc->cwd)
            yyjson_mut_obj_add_strcpy(mdoc, args, "cwd", lc->cwd);
        yyjson_mut_val *arr = yyjson_mut_arr(mdoc);
        for (size_t i = 0; i < lc->arg_count; i++)
            yyjson_mut_arr_add_strcpy(mdoc, arr, lc->args[i]);
        yyjson_mut_obj_add_val(mdoc, args, "args", arr);
        (void)send_request(c, "launch", mdoc, args);
    }
    yyjson_mut_doc *done_doc = yyjson_mut_doc_new(NULL);
    if (done_doc)
        (void)send_request(c, "configurationDone", done_doc, yyjson_mut_obj(done_doc));
    set_state(c, WSAP_DAP_RUNNING);
}

static void dispatch_message(wsap_dap_client *c, const char *json, size_t len)
{
    yyjson_doc *doc = yyjson_read(json, len, 0);
    if (!doc)
        return;
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (!yyjson_is_obj(root)) {
        yyjson_doc_free(doc);
        return;
    }

    const char *type = yyjson_get_str(yyjson_obj_get(root, "type"));
    if (!type) {
        yyjson_doc_free(doc);
        return;
    }

    if (strcmp(type, "event") == 0) {
        const char *ev = yyjson_get_str(yyjson_obj_get(root, "event"));
        yyjson_val *body = yyjson_obj_get(root, "body");
        if (!ev) {
            yyjson_doc_free(doc);
            return;
        }
        if (strcmp(ev, "initialized") == 0) {
            send_pending_launch(c);
        } else if (strcmp(ev, "stopped") == 0) {
            if (yyjson_is_obj(body)) {
                yyjson_val *tid = yyjson_obj_get(body, "threadId");
                if (yyjson_is_int(tid))
                    c->stopped_thread_id = yyjson_get_sint(tid);
                const char *reason = yyjson_get_str(yyjson_obj_get(body, "reason"));
                snprintf(c->stop_reason, sizeof(c->stop_reason), "%s", reason ? reason : "stopped");
            }
            set_state(c, WSAP_DAP_STOPPED);
        } else if (strcmp(ev, "continued") == 0) {
            set_state(c, WSAP_DAP_RUNNING);
        } else if (strcmp(ev, "exited") == 0) {
            if (yyjson_is_obj(body)) {
                yyjson_val *ec = yyjson_obj_get(body, "exitCode");
                if (yyjson_is_int(ec))
                    c->exit_code = (int)yyjson_get_int(ec);
            }
            set_state(c, WSAP_DAP_EXITED);
        } else if (strcmp(ev, "terminated") == 0) {
            set_state(c, WSAP_DAP_EXITED);
        } else if (strcmp(ev, "output") == 0 && yyjson_is_obj(body)) {
            const char *cat = yyjson_get_str(yyjson_obj_get(body, "category"));
            const char *out = yyjson_get_str(yyjson_obj_get(body, "output"));
            push_console(c, cat, out);
        }
        yyjson_doc_free(doc);
        return;
    }

    if (strcmp(type, "response") == 0) {
        const char *cmd = yyjson_get_str(yyjson_obj_get(root, "command"));
        bool success = yyjson_is_true(yyjson_obj_get(root, "success"));
        yyjson_val *body = yyjson_obj_get(root, "body");
        yyjson_val *req_seq = yyjson_obj_get(root, "request_seq");
        if (!cmd) {
            yyjson_doc_free(doc);
            return;
        }
        if (strcmp(cmd, "threads") == 0 && success && yyjson_is_obj(body)) {
            free_threads(c);
            yyjson_val *arr = yyjson_obj_get(body, "threads");
            if (yyjson_is_arr(arr)) {
                size_t n = yyjson_arr_size(arr);
                c->threads = n ? calloc(n, sizeof(*c->threads)) : NULL;
                if (c->threads) {
                    size_t i, max;
                    yyjson_val *tv;
                    yyjson_arr_foreach(arr, i, max, tv) {
                        if (!yyjson_is_obj(tv))
                            continue;
                        wsap_dap_thread *t = &c->threads[c->thread_count++];
                        yyjson_val *id = yyjson_obj_get(tv, "id");
                        if (yyjson_is_int(id))
                            t->id = yyjson_get_sint(id);
                        t->name = dup_json_str(yyjson_obj_get(tv, "name"));
                    }
                }
            }
        } else if (strcmp(cmd, "stackTrace") == 0 && success && yyjson_is_obj(body)) {
            free_frames(c);
            yyjson_val *arr = yyjson_obj_get(body, "stackFrames");
            if (yyjson_is_arr(arr)) {
                size_t n = yyjson_arr_size(arr);
                c->frames = n ? calloc(n, sizeof(*c->frames)) : NULL;
                if (c->frames) {
                    size_t i, max;
                    yyjson_val *fv;
                    yyjson_arr_foreach(arr, i, max, fv) {
                        if (!yyjson_is_obj(fv))
                            continue;
                        wsap_dap_frame *f = &c->frames[c->frame_count++];
                        yyjson_val *id = yyjson_obj_get(fv, "id");
                        if (yyjson_is_int(id))
                            f->id = yyjson_get_sint(id);
                        f->name = dup_json_str(yyjson_obj_get(fv, "name"));
                        yyjson_val *src = yyjson_obj_get(fv, "source");
                        if (yyjson_is_obj(src))
                            f->source_path = dup_json_str(yyjson_obj_get(src, "path"));
                        yyjson_val *ln = yyjson_obj_get(fv, "line");
                        yyjson_val *col = yyjson_obj_get(fv, "column");
                        if (yyjson_is_uint(ln))
                            f->line = (uint32_t)yyjson_get_uint(ln);
                        if (yyjson_is_uint(col))
                            f->column = (uint32_t)yyjson_get_uint(col);
                    }
                }
            }
        } else if (strcmp(cmd, "scopes") == 0 && success && yyjson_is_obj(body)) {
            free_scopes(c);
            yyjson_val *arr = yyjson_obj_get(body, "scopes");
            if (yyjson_is_arr(arr)) {
                size_t n = yyjson_arr_size(arr);
                c->scopes = n ? calloc(n, sizeof(*c->scopes)) : NULL;
                if (c->scopes) {
                    size_t i, max;
                    yyjson_val *sv;
                    yyjson_arr_foreach(arr, i, max, sv) {
                        if (!yyjson_is_obj(sv))
                            continue;
                        wsap_dap_scope *s = &c->scopes[c->scope_count++];
                        s->name = dup_json_str(yyjson_obj_get(sv, "name"));
                        yyjson_val *vr = yyjson_obj_get(sv, "variablesReference");
                        if (yyjson_is_int(vr))
                            s->variables_ref = yyjson_get_sint(vr);
                        s->expensive = yyjson_is_true(yyjson_obj_get(sv, "expensive"));
                    }
                }
            }
        } else if (strcmp(cmd, "variables") == 0 && success && yyjson_is_obj(body)) {
            free_variables(c);
            yyjson_val *arr = yyjson_obj_get(body, "variables");
            if (yyjson_is_arr(arr)) {
                size_t n = yyjson_arr_size(arr);
                c->variables = n ? calloc(n, sizeof(*c->variables)) : NULL;
                if (c->variables) {
                    size_t i, max;
                    yyjson_val *vv;
                    yyjson_arr_foreach(arr, i, max, vv) {
                        if (!yyjson_is_obj(vv))
                            continue;
                        wsap_dap_variable *v = &c->variables[c->variable_count++];
                        v->name = dup_json_str(yyjson_obj_get(vv, "name"));
                        v->value = dup_json_str(yyjson_obj_get(vv, "value"));
                        v->type = dup_json_str(yyjson_obj_get(vv, "type"));
                        yyjson_val *vr = yyjson_obj_get(vv, "variablesReference");
                        if (yyjson_is_int(vr))
                            v->variables_ref = yyjson_get_sint(vr);
                    }
                }
            }
        } else if (strcmp(cmd, "evaluate") == 0) {
            char *expr = NULL;
            if (yyjson_is_int(req_seq)) {
                int64_t rseq = yyjson_get_sint(req_seq);
                for (size_t i = 0; i < c->eval_count; i++) {
                    if (c->evals[i].seq == rseq) {
                        expr = c->evals[i].expr;
                        c->evals[i] = c->evals[--c->eval_count];
                        break;
                    }
                }
            }
            const char *res = success && yyjson_is_obj(body)
                ? yyjson_get_str(yyjson_obj_get(body, "result"))
                : yyjson_get_str(yyjson_obj_get(root, "message"));
            if (res)
                push_console(c, success ? "eval" : "stderr", res);
            if (c->callbacks.on_evaluate)
                c->callbacks.on_evaluate(expr ? expr : "", res ? res : "",
                                         !success, c->callbacks.user_data);
            free(expr);
        }
    }

    yyjson_doc_free(doc);
}

static bool parse_content_length(const char *hdr, size_t hdr_len, size_t *out_len)
{
    const char *p = hdr;
    const char *end = hdr + hdr_len;
    while (p < end) {
        const char *eol = memchr(p, '\n', (size_t)(end - p));
        size_t line_len = eol ? (size_t)(eol - p) : (size_t)(end - p);
        if (line_len > 15 && strncasecmp(p, "Content-Length:", 15) == 0) {
            const char *vp = p + 15;
            const char *line_end = p + line_len;
            while (vp < line_end && (*vp == ' ' || *vp == '\t'))
                vp++;
            if (vp < line_end && isdigit((unsigned char)*vp)) {
                size_t val = 0u;
                bool overflow = false;
                while (vp < line_end && isdigit((unsigned char)*vp)) {
                    unsigned digit = (unsigned)(*vp - '0');
                    if (val > (WSAP_DAP_MAX_MSG_BYTES - digit) / 10u) {
                        overflow = true;
                        break;
                    }
                    val = val * 10u + digit;
                    vp++;
                }
                if (!overflow) {
                    *out_len = val;
                    return true;
                }
            }
        }
        if (!eol)
            break;
        p = eol + 1;
    }
    return false;
}

static const char *find_header_sep(const char *buf, size_t len)
{
    if (len < 4u)
        return NULL;
    for (size_t i = 0u; i + 4u <= len; i++) {
        if (buf[i] == '\r' && buf[i + 1u] == '\n' &&
            buf[i + 2u] == '\r' && buf[i + 3u] == '\n') {
            return buf + i;
        }
    }
    return NULL;
}

int wsap_dap_poll(wsap_dap_client *c)
{
    if (!c || c->stdout_fd < 0)
        return -1;
    flush_out(c);

    char tmp[8192];
    bool hit_eof = false;
    for (;;) {
        ssize_t nr = read(c->stdout_fd, tmp, sizeof(tmp));
        if (nr > 0) {
            if (!bb_append(&c->in_buf, tmp, (size_t)nr))
                return -1;
        } else if (nr == 0) {
            hit_eof = true;
            break;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            break;
        } else if (errno == EINTR) {
            continue;
        } else {
            close_process(c);
            set_state(c, WSAP_DAP_EXITED);
            return -1;
        }
    }

    int dispatched = 0;
    while (c->in_buf.len > 0) {
        const char *sep = find_header_sep(c->in_buf.data, c->in_buf.len);
        if (!sep)
            break;
        size_t hdr_len = (size_t)(sep - c->in_buf.data);
        size_t content_len = 0;
        if (!parse_content_length(c->in_buf.data, hdr_len, &content_len)) {
            bb_consume(&c->in_buf, hdr_len + 4u);
            continue;
        }
        size_t body_avail = c->in_buf.len - (hdr_len + 4u);
        if (body_avail < content_len)
            break;
        dispatch_message(c, c->in_buf.data + hdr_len + 4u, content_len);
        bb_consume(&c->in_buf, hdr_len + 4u + content_len);
        dispatched++;
    }

    if (hit_eof) {
        close_process(c);
        set_state(c, WSAP_DAP_EXITED);
        return dispatched > 0 ? dispatched : -1;
    }
    return dispatched;
}

bool wsap_dap_start(wsap_dap_client *c, const char *adapter_cmd,
                    const char *const *adapter_args, size_t adapter_arg_count,
                    const char *program, const char *const *args,
                    size_t arg_count, const char *cwd, int attach_pid)
{
    if (!c || !adapter_cmd || !adapter_cmd[0])
        return false;
    close_process(c);
    free_threads(c);
    free_frames(c);
    free_scopes(c);
    free_variables(c);
    c->stopped_thread_id = 0;
    c->stop_reason[0] = '\0';
    c->exit_code = 0;

    wsap_dap_config save = {
        .adapter = (char *)adapter_cmd,
        .adapter_args = (char **)adapter_args,
        .adapter_arg_count = adapter_arg_count,
        .request = (char *)(attach_pid > 0 ? "attach" : "launch"),
        .program = (char *)(program ? program : ""),
        .args = (char **)args,
        .arg_count = arg_count,
        .cwd = (char *)cwd,
        .attach_pid = attach_pid,
    };
    wsap_dap_config cloned;
    if (!clone_config(&cloned, &save))
        return false;
    free_config_fields(&c->last_launch);
    c->last_launch = cloned;
    c->has_last_launch = false;
    c->launched_from_config = false;

    int in_pipe[2] = { -1, -1 };
    int out_pipe[2] = { -1, -1 };
    if (!wsap_ide_pipe_cloexec(in_pipe) || !wsap_ide_pipe_cloexec(out_pipe)) {
        if (in_pipe[0] >= 0) { close(in_pipe[0]); close(in_pipe[1]); }
        if (out_pipe[0] >= 0) { close(out_pipe[0]); close(out_pipe[1]); }
        return false;
    }

    char **argv = calloc(adapter_arg_count + 2, sizeof(*argv));
    if (!argv) {
        close(in_pipe[0]); close(in_pipe[1]);
        close(out_pipe[0]); close(out_pipe[1]);
        return false;
    }
    argv[0] = (char *)adapter_cmd;
    for (size_t i = 0; i < adapter_arg_count; i++)
        argv[i + 1] = (char *)adapter_args[i];
    argv[adapter_arg_count + 1] = NULL;

    pid_t pid = fork();
    if (pid < 0) {
        free(argv);
        close(in_pipe[0]); close(in_pipe[1]);
        close(out_pipe[0]); close(out_pipe[1]);
        return false;
    }
    if (pid == 0) {
        close(in_pipe[1]);
        close(out_pipe[0]);
        if (!wsap_ide_move_fd_above_stdio(&in_pipe[0]) ||
            !wsap_ide_move_fd_above_stdio(&out_pipe[1]) ||
            !wsap_ide_dup2_retry(in_pipe[0], STDIN_FILENO) ||
            !wsap_ide_dup2_retry(out_pipe[1], STDOUT_FILENO)) {
            _exit(127);
        }
        close(in_pipe[0]);
        close(out_pipe[1]);
        if (cwd && cwd[0])
            (void)chdir(cwd);
        execvp(adapter_cmd, argv);
        _exit(127);
    }

    free(argv);
    close(in_pipe[0]);
    close(out_pipe[1]);
    (void)set_nonblock(in_pipe[1]);
    (void)set_nonblock(out_pipe[0]);

    c->pid = pid;
    c->stdin_fd = in_pipe[1];
    c->stdout_fd = out_pipe[0];
    c->pending_launch = true;
    set_state(c, WSAP_DAP_STARTING);

    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc)
        return false;
    yyjson_mut_val *iargs = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_str(mdoc, iargs, "clientID", "wsap_editor");
    yyjson_mut_obj_add_str(mdoc, iargs, "adapterID", "wsap_dap");
    yyjson_mut_obj_add_bool(mdoc, iargs, "linesStartAt1", true);
    yyjson_mut_obj_add_bool(mdoc, iargs, "columnsStartAt1", true);
    yyjson_mut_obj_add_bool(mdoc, iargs, "supportsVariableType", true);
    c->has_last_launch = send_request(c, "initialize", mdoc, iargs) > 0;
    return c->has_last_launch;
}

bool wsap_dap_start_config(wsap_dap_client *c, size_t index)
{
    const wsap_dap_config *cfg = wsap_dap_config_get(c, index);
    if (!cfg || !wsap_dap_start(c, cfg->adapter, (const char *const *)cfg->adapter_args,
                                cfg->adapter_arg_count, cfg->program, (const char *const *)cfg->args,
                                cfg->arg_count, cfg->cwd, cfg->attach_pid)) return false;
    c->launched_from_config = true;
    return true;
}

bool wsap_dap_set_breakpoints(wsap_dap_client *c, const char *file,
                              const uint32_t *lines, size_t count)
{
    if (!c || !file)
        return false;
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc)
        return false;
    yyjson_mut_val *args = yyjson_mut_obj(mdoc);
    yyjson_mut_val *src = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_strcpy(mdoc, src, "path", file);
    yyjson_mut_obj_add_val(mdoc, args, "source", src);
    yyjson_mut_val *bps = yyjson_mut_arr(mdoc);
    for (size_t i = 0; i < count; i++) {
        yyjson_mut_val *bp = yyjson_mut_obj(mdoc);
        yyjson_mut_obj_add_uint(mdoc, bp, "line", lines[i]);
        yyjson_mut_arr_add_val(bps, bp);
    }
    yyjson_mut_obj_add_val(mdoc, args, "breakpoints", bps);
    return send_request(c, "setBreakpoints", mdoc, args) > 0;
}

static bool send_thread_cmd(wsap_dap_client *c, const char *cmd)
{
    if (!c)
        return false;
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc)
        return false;
    yyjson_mut_val *args = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_int(mdoc, args, "threadId", c->stopped_thread_id);
    return send_request(c, cmd, mdoc, args) > 0;
}

bool wsap_dap_continue(wsap_dap_client *c) { return send_thread_cmd(c, "continue"); }
bool wsap_dap_pause(wsap_dap_client *c) { return send_thread_cmd(c, "pause"); }
bool wsap_dap_step_over(wsap_dap_client *c) { return send_thread_cmd(c, "next"); }
bool wsap_dap_step_into(wsap_dap_client *c) { return send_thread_cmd(c, "stepIn"); }
bool wsap_dap_step_out(wsap_dap_client *c) { return send_thread_cmd(c, "stepOut"); }

bool wsap_dap_stop(wsap_dap_client *c)
{
    if (!c)
        return false;
    if (c->stdin_fd >= 0) {
        yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
        if (mdoc) {
            yyjson_mut_val *args = yyjson_mut_obj(mdoc);
            yyjson_mut_obj_add_bool(mdoc, args, "terminateDebuggee", true);
            (void)send_request(c, "disconnect", mdoc, args);
        }
    }
    close_process(c);
    set_state(c, WSAP_DAP_EXITED);
    return true;
}

static bool same_launch(const wsap_dap_config *a, const wsap_dap_config *b)
{
    if (a->attach_pid != b->attach_pid || a->arg_count != b->arg_count ||
        a->adapter_arg_count != b->adapter_arg_count || strcmp(a->adapter, b->adapter) ||
        strcmp(a->program, b->program) || strcmp(a->cwd ? a->cwd : "", b->cwd ? b->cwd : ""))
        return false;
    for (size_t i = 0; i < a->arg_count; i++)
        if (strcmp(a->args[i], b->args[i])) return false;
    for (size_t i = 0; i < a->adapter_arg_count; i++)
        if (strcmp(a->adapter_args[i], b->adapter_args[i])) return false;
    return true;
}

bool wsap_dap_rerun(wsap_dap_client *c)
{
    if (!c || !c->has_last_launch)
        return false;
    if (c->launched_from_config) {
        for (size_t i = 0; i < c->config_count; ++i) {
            if (!same_launch(&c->last_launch, &c->configs[i])) continue;
            (void)wsap_dap_stop(c);
            return wsap_dap_start_config(c, i);
        }
        return false;
    }
    wsap_dap_config copy;
    if (!clone_config(&copy, &c->last_launch))
        return false;
    (void)wsap_dap_stop(c);
    bool ok = wsap_dap_start(c, copy.adapter,
                             (const char *const *)copy.adapter_args,
                             copy.adapter_arg_count,
                             copy.program,
                             (const char *const *)copy.args,
                             copy.arg_count,
                             copy.cwd, copy.attach_pid);
    free_config_fields(&copy);
    return ok;
}

bool wsap_dap_evaluate(wsap_dap_client *c, const char *expr, int64_t frame_id)
{
    if (!c || !expr || !expr[0])
        return false;
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc)
        return false;
    yyjson_mut_val *args = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_strcpy(mdoc, args, "expression", expr);
    yyjson_mut_obj_add_str(mdoc, args, "context", "watch");
    if (frame_id >= 0)
        yyjson_mut_obj_add_int(mdoc, args, "frameId", frame_id);
    int64_t seq = send_request(c, "evaluate", mdoc, args);
    if (seq < 0)
        return false;
    if (c->eval_count == c->eval_cap) {
        size_t ncap = c->eval_cap ? c->eval_cap * 2 : 16;
        pending_eval *next = realloc(c->evals, ncap * sizeof(*next));
        if (next) {
            c->evals = next;
            c->eval_cap = ncap;
        }
    }
    if (c->eval_count < c->eval_cap) {
        c->evals[c->eval_count].seq = seq;
        c->evals[c->eval_count].expr = dup_str(expr);
        c->eval_count++;
    }
    return true;
}

bool wsap_dap_request_threads(wsap_dap_client *c)
{
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    return mdoc && send_request(c, "threads", mdoc, NULL) > 0;
}

bool wsap_dap_request_stack(wsap_dap_client *c, int64_t thread_id)
{
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc)
        return false;
    yyjson_mut_val *args = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_int(mdoc, args, "threadId", thread_id);
    return send_request(c, "stackTrace", mdoc, args) > 0;
}

bool wsap_dap_request_scopes(wsap_dap_client *c, int64_t frame_id)
{
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc)
        return false;
    yyjson_mut_val *args = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_int(mdoc, args, "frameId", frame_id);
    return send_request(c, "scopes", mdoc, args) > 0;
}

bool wsap_dap_request_variables(wsap_dap_client *c, int64_t variables_ref)
{
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc)
        return false;
    yyjson_mut_val *args = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_int(mdoc, args, "variablesReference", variables_ref);
    return send_request(c, "variables", mdoc, args) > 0;
}

bool wsap_dap_set_variable(wsap_dap_client *c, int64_t variables_ref,
                           const char *name, const char *value)
{
    if (!c || !name || !value)
        return false;
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc)
        return false;
    yyjson_mut_val *args = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_int(mdoc, args, "variablesReference", variables_ref);
    yyjson_mut_obj_add_strcpy(mdoc, args, "name", name);
    yyjson_mut_obj_add_strcpy(mdoc, args, "value", value);
    return send_request(c, "setVariable", mdoc, args) > 0;
}

bool wsap_dap_add_watch(wsap_dap_client *c, const char *expr)
{
    if (!c || !expr || !expr[0])
        return false;
    if (c->watch_count == c->watch_cap) {
        size_t ncap = c->watch_cap ? c->watch_cap * 2 : 8;
        char **next = realloc(c->watches, ncap * sizeof(*next));
        if (!next)
            return false;
        c->watches = next;
        c->watch_cap = ncap;
    }
    char *copy = dup_str(expr);
    if (!copy)
        return false;
    c->watches[c->watch_count++] = copy;
    return true;
}

bool wsap_dap_remove_watch(wsap_dap_client *c, size_t index)
{
    if (!c || index >= c->watch_count)
        return false;
    free(c->watches[index]);
    if (index + 1 < c->watch_count) {
        memmove(&c->watches[index], &c->watches[index + 1],
                (c->watch_count - index - 1) * sizeof(c->watches[0]));
    }
    c->watch_count--;
    return true;
}

size_t wsap_dap_watch_count(const wsap_dap_client *c)
{
    return c ? c->watch_count : 0;
}

const char *wsap_dap_watch_get(const wsap_dap_client *c, size_t index)
{
    if (!c || index >= c->watch_count)
        return NULL;
    return c->watches[index];
}

size_t wsap_dap_console_count(const wsap_dap_client *c)
{
    return c ? c->console_count : 0;
}

const char *wsap_dap_console_get(const wsap_dap_client *c, size_t index)
{
    if (!c || index >= c->console_count)
        return NULL;
    return c->console[(c->console_head + index) % WSAP_DAP_CONSOLE_CAP];
}

const wsap_dap_thread *wsap_dap_threads(const wsap_dap_client *c, size_t *out_count)
{
    if (out_count)
        *out_count = c ? c->thread_count : 0;
    return c ? c->threads : NULL;
}

const wsap_dap_frame *wsap_dap_frames(const wsap_dap_client *c, size_t *out_count)
{
    if (out_count)
        *out_count = c ? c->frame_count : 0;
    return c ? c->frames : NULL;
}

const wsap_dap_scope *wsap_dap_scopes(const wsap_dap_client *c, size_t *out_count)
{
    if (out_count)
        *out_count = c ? c->scope_count : 0;
    return c ? c->scopes : NULL;
}

const wsap_dap_variable *wsap_dap_variables(const wsap_dap_client *c, size_t *out_count)
{
    if (out_count)
        *out_count = c ? c->variable_count : 0;
    return c ? c->variables : NULL;
}

int64_t wsap_dap_stopped_thread_id(const wsap_dap_client *c)
{
    return c ? c->stopped_thread_id : 0;
}

const char *wsap_dap_stop_reason(const wsap_dap_client *c)
{
    return c ? c->stop_reason : "";
}

int wsap_dap_exit_code(const wsap_dap_client *c)
{
    return c ? c->exit_code : 0;
}
