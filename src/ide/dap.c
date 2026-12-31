#ifdef __linux__
#define _GNU_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#define _DARWIN_C_SOURCE
#endif

#include "ide/dap.h"
#include "ide/python.h"
#include "editor/multicursor.h"
#include "ide/subprocess.h"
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
#include <unistd.h>
#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#endif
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

typedef struct watch {
    char *expr;
    char *result;
    int64_t seq;
} watch;

/* One DAP connection. The main session uses the pipes of the adapter process. An adapter
 * can request one more session for each process that the debuggee starts. */
typedef struct session {
    struct session *next;
    wsap_pipe *in, *out;
    /* The connection of a child session. in and out of the main session point to pipes. */
    wsap_pipe socket;
    /* JSON arguments of the attach request, or NULL for the main session. */
    char *attach;
    int64_t next_seq;
    bytebuf in_buf;
    bytebuf out_buf;
    size_t out_pos;
    bool initialized;
    bool configuring;
    bool supports_done;
    bool configured;
    bool ended;
    size_t pending_breakpoints;
    int64_t initialize_seq;

    bool stopped;
    int64_t stopped_thread_id;
    char stop_reason[64];
} session;

struct wsap_dap_client {
    wsap_dap_state state;
    wsap_dap_callbacks callbacks;
    struct wsap_process child;
    session main;
    session *children;
    /* The session that the inspector shows and that receives commands. */
    session *focus;
    /* The only session that takes breakpoints while on_configure runs, or NULL. */
    session *configure_only;

    wsap_dap_config last_launch;
    bool has_last_launch;
    bool launched_from_config;
    bool python;
    bool inspector_changed;
    /* The last resumption was a step, which returns to the same session. */
    bool stepping;
    int64_t resume_seq;
    int64_t threads_seq;
    int64_t stack_seq;
    int64_t scopes_seq;
    int64_t variables_seq;
    int64_t set_variable_seq;
    int64_t frame_id;
    int64_t variables_ref;

    wsap_dap_config *configs;
    size_t config_count;
    size_t config_cap;

    watch *watches;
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
    for (size_t i = 0; i < cfg->env_count; i++) {
        free(cfg->env[i].name);
        free(cfg->env[i].value);
    }
    free(cfg->env);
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

static bool copy_env(wsap_dap_config *dst, const wsap_dap_config *src)
{
    if (!src->env_count) return true;
    dst->env = calloc(src->env_count, sizeof(*dst->env));
    if (!dst->env) return false;
    for (size_t i = 0; i < src->env_count; i++) {
        const wsap_dap_env *from = &src->env[i];
        wsap_dap_env *to = &dst->env[dst->env_count++];
        to->name = dup_str(from->name);
        to->value = dup_str(from->value);
        if (!to->name || (from->value && !to->value)) return false;
    }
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
                       src->arg_count, &dst->args, &dst->arg_count) ||
        !copy_env(dst, src)) {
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

static void clear_scope(wsap_dap_client *c)
{
    c->variables_seq = c->set_variable_seq = c->variables_ref = 0;
    free_variables(c);
}

static void clear_frame(wsap_dap_client *c)
{
    c->frame_id = -1;
    c->scopes_seq = 0;
    free_scopes(c);
    clear_scope(c);
    for (size_t i = 0; i < c->eval_count; i++) free(c->evals[i].expr);
    c->eval_count = 0;
    for (size_t i = 0; i < c->watch_count; i++) {
        free(c->watches[i].result);
        c->watches[i].result = NULL;
        c->watches[i].seq = 0;
    }
}

static void clear_stop(wsap_dap_client *c)
{
    c->threads_seq = c->stack_seq = c->resume_seq = 0;
    free_threads(c);
    free_frames(c);
    clear_frame(c);
    c->stop_reason[0] = '\0';
}

static void set_state(wsap_dap_client *c, wsap_dap_state st)
{
    if (c->state == st)
        return;
    if (st == WSAP_DAP_RUNNING || st == WSAP_DAP_EXITED) clear_stop(c);
    c->inspector_changed = true;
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

static void flush_out(session *s)
{
    if (*s->in == WSAP_NO_PIPE || s->out_pos >= s->out_buf.len)
        return;
    struct pollfd pfd = { .fd = wsap_pipe_fd(*s->in), .events = POLLOUT };
    if (poll(&pfd, 1, 0) <= 0 || (pfd.revents & (POLLERR | POLLHUP)))
        return;
    while (s->out_pos < s->out_buf.len) {
        ssize_t nw = wsap_pipe_write(*s->in, s->out_buf.data + s->out_pos,
                                         s->out_buf.len - s->out_pos);
        if (nw > 0) {
            s->out_pos += (size_t)nw;
        } else if (nw < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            break;
        } else if (nw < 0 && errno == EINTR) {
            continue;
        } else {
            break;
        }
    }
    if (s->out_pos >= s->out_buf.len) {
        s->out_buf.len = 0;
        s->out_pos = 0;
    }
}

/* Sends root as the next message of s. Releases mdoc. Returns its number, or -1. */
static int64_t send_message(session *s, yyjson_mut_doc *mdoc, yyjson_mut_val *root)
{
    int64_t seq = s->next_seq++;
    yyjson_mut_doc_set_root(mdoc, root);
    yyjson_mut_obj_add_int(mdoc, root, "seq", seq);
    size_t body_len = 0;
    char *body = yyjson_mut_write(mdoc, 0, &body_len);
    yyjson_mut_doc_free(mdoc);
    if (!body)
        return -1;
    char header[64];
    int hlen = snprintf(header, sizeof(header), "Content-Length: %zu\r\n\r\n", body_len);
    bool ok = (hlen > 0) &&
              bb_append(&s->out_buf, header, (size_t)hlen) &&
              bb_append(&s->out_buf, body, body_len);
    free(body);
    if (!ok)
        return -1;
    flush_out(s);
    return seq;
}

static int64_t send_request(session *s, const char *command,
                            yyjson_mut_doc *mdoc, yyjson_mut_val *args)
{
    if (*s->in == WSAP_NO_PIPE || !mdoc) {
        yyjson_mut_doc_free(mdoc);
        return -1;
    }
    yyjson_mut_val *root = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_str(mdoc, root, "type", "request");
    yyjson_mut_obj_add_strcpy(mdoc, root, "command", command);
    if (args)
        yyjson_mut_obj_add_val(mdoc, root, "arguments", args);
    return send_message(s, mdoc, root);
}

static void free_session(session *s)
{
    wsap_pipe_close(&s->socket);
    free(s->attach);
    free(s->in_buf.data);
    free(s->out_buf.data);
    free(s);
}

static void close_process(wsap_dap_client *c)
{
    wsap_process_stop(&c->child, 500);
    while (c->children) {
        session *s = c->children;
        c->children = s->next;
        free_session(s);
    }
    session *s = c->focus = &c->main;
    s->in_buf.len = 0;
    s->out_buf.len = 0;
    s->out_pos = 0;
    s->initialize_seq = 0;
    s->initialized = s->configuring = s->configured = s->stopped = false;
    s->pending_breakpoints = 0;
}

wsap_dap_client *wsap_dap_create(const wsap_dap_callbacks *callbacks)
{
    wsap_dap_client *c = calloc(1, sizeof(*c));
    if (!c)
        return NULL;
    c->state = WSAP_DAP_IDLE;
    c->child.in = c->child.out = c->child.err = WSAP_NO_PIPE;
    c->main = (session){.in = &c->child.in, .out = &c->child.out, .socket = WSAP_NO_PIPE, .next_seq = 1};
    c->focus = &c->main;
    c->frame_id = -1;
    if (callbacks)
        c->callbacks = *callbacks;
    return c;
}

void wsap_dap_destroy(wsap_dap_client *c)
{
    if (!c)
        return;
    c->callbacks = (wsap_dap_callbacks){0};
    wsap_dap_stop(c);
    free_config_fields(&c->last_launch);
    wsap_dap_configs_free(c->configs, c->config_count);
    clear_stop(c);
    for (size_t i = 0; i < c->watch_count; i++)
        free(c->watches[i].expr);
    free(c->watches);
    for (size_t i = 0; i < WSAP_DAP_CONSOLE_CAP; i++)
        free(c->console[i]);
    free(c->evals);
    free(c->main.in_buf.data);
    free(c->main.out_buf.data);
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

/* Reads an object of environment variables. JSON null removes an inherited variable, and
 * numbers and booleans keep their JSON spelling. */
static bool parse_env(yyjson_val *env, wsap_dap_config *cfg)
{
    size_t i, n = yyjson_obj_size(env);
    if (!n) return true;
    cfg->env = calloc(n, sizeof(*cfg->env));
    if (!cfg->env) return false;
    yyjson_val *name, *value;
    yyjson_obj_foreach(env, i, n, name, value) {
        if (yyjson_is_ctn(value)) continue;
        wsap_dap_env *e = &cfg->env[cfg->env_count++];
        e->name = dup_json_str(name);
        if (yyjson_is_str(value)) e->value = dup_json_str(value);
        else if (!yyjson_is_null(value)) e->value = yyjson_val_write(value, 0, NULL);
        if (!e->name || (!e->value && !yyjson_is_null(value))) return false;
    }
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
            if (!cfg->cwd || !parse_env(yyjson_obj_get(cv, "env"), cfg)) {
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
    return c ? wsap_pipe_fd(c->child.out) : -1;
}

int wsap_dap_error_fd(const wsap_dap_client *c)
{
    return c ? wsap_pipe_fd(c->child.err) : -1;
}

size_t wsap_dap_child_fds(const wsap_dap_client *c, int fds[WSAP_DAP_CHILD_FD_MAX])
{
    size_t n = 0;
    for (const session *s = c ? c->children : NULL; s && n < WSAP_DAP_CHILD_FD_MAX; s = s->next)
        fds[n++] = wsap_pipe_fd(s->socket);
    return n;
}

bool wsap_dap_needs_poll(const wsap_dap_client *c)
{
    if (!c || c->child.in == WSAP_NO_PIPE) return false;
    size_t n = 0;
    for (const session *s = &c->main; s; s = s == &c->main ? c->children : s->next)
        if (s->out_pos < s->out_buf.len || n++ > WSAP_DAP_CHILD_FD_MAX) return true;
    return false;
}

static void launch_failed(wsap_dap_client *c, const char *message)
{
    push_console(c, "stderr", message);
    c->exit_code = -1;
    set_state(c, WSAP_DAP_EXITED);
}

/* A child session that fails leaves the rest of the debuggee running. */
static void session_failed(wsap_dap_client *c, session *s, const char *message)
{
    if (s == &c->main) {
        launch_failed(c, message);
        return;
    }
    push_console(c, "stderr", message);
    s->ended = true;
}

static bool send_initialize(wsap_dap_client *c, session *s)
{
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) return false;
    yyjson_mut_val *args = yyjson_mut_obj(doc);
    yyjson_mut_obj_add_str(doc, args, "clientID", "wsap_editor");
    yyjson_mut_obj_add_str(doc, args, "adapterID", c->python ? "python" : "wsap_dap");
    yyjson_mut_obj_add_str(doc, args, "pathFormat", "path");
    yyjson_mut_obj_add_bool(doc, args, "linesStartAt1", true);
    yyjson_mut_obj_add_bool(doc, args, "columnsStartAt1", true);
    yyjson_mut_obj_add_bool(doc, args, "supportsVariableType", true);
#ifndef _WIN32
    yyjson_mut_obj_add_bool(doc, args, "supportsStartDebuggingRequest", true);
#endif
    s->initialize_seq = send_request(s, "initialize", doc, args);
    return s->initialize_seq > 0;
}

static bool send_launch(wsap_dap_client *c, session *s)
{
    const wsap_dap_config *lc = &c->last_launch;
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) return false;
    if (s->attach) {
        yyjson_doc *config = yyjson_read(s->attach, strlen(s->attach), 0);
        yyjson_mut_val *args = yyjson_val_mut_copy(doc, yyjson_doc_get_root(config));
        yyjson_doc_free(config);
        return send_request(s, "attach", doc, args) > 0;
    }
    yyjson_mut_val *args = yyjson_mut_obj(doc);
    if (lc->attach_pid > 0) {
        yyjson_mut_obj_add_int(doc, args, "pid", lc->attach_pid);
        return send_request(s, "attach", doc, args) > 0;
    }
    yyjson_mut_obj_add_str(doc, args, "program", lc->program);
    if (lc->cwd) yyjson_mut_obj_add_str(doc, args, "cwd", lc->cwd);
    yyjson_mut_val *arr = yyjson_mut_arr(doc);
    for (size_t i = 0; i < lc->arg_count; i++) yyjson_mut_arr_add_str(doc, arr, lc->args[i]);
    yyjson_mut_obj_add_val(doc, args, "args", arr);
    if (lc->env_count) {
        yyjson_mut_val *env = yyjson_mut_obj_add_obj(doc, args, "env");
        for (size_t i = 0; i < lc->env_count; i++) {
            const wsap_dap_env *e = &lc->env[i];
            yyjson_mut_obj_put(env, yyjson_mut_str(doc, e->name),
                               e->value ? yyjson_mut_str(doc, e->value) : yyjson_mut_null(doc));
        }
    }
#ifdef _WIN32
    /* debugpy holds each new process until a client attaches to it, which needs sockets. */
    if (!c->python) yyjson_mut_obj_add_bool(doc, args, "subProcess", false);
#endif
    if (c->python) {
        yyjson_mut_obj_add_str(doc, args, "type", "python");
        yyjson_mut_obj_add_str(doc, args, "name", "Python File");
        yyjson_mut_obj_add_str(doc, args, "request", "launch");
        yyjson_mut_obj_add_str(doc, args, "console", "internalConsole");
        yyjson_mut_obj_add_bool(doc, args, "redirectOutput", true);
        yyjson_mut_obj_add_bool(doc, args, "subProcess", false);
        yyjson_mut_val *python = yyjson_mut_arr(doc);
        yyjson_mut_arr_add_str(doc, python, lc->adapter);
        yyjson_mut_obj_add_val(doc, args, "python", python);
    }
    return send_request(s, "launch", doc, args) > 0;
}

/* An initialized event can arrive before or after the initialize response.
 * Some adapters withhold the launch response until configuration completes. */
static void configure(wsap_dap_client *c, session *s)
{
    if (s->initialize_seq || !s->initialized || s->configured || s->ended || c->state == WSAP_DAP_EXITED)
        return;
    if (!s->configuring) {
        s->configuring = true;
        c->configure_only = s;
        if (c->callbacks.on_configure) c->callbacks.on_configure(c->callbacks.user_data);
        c->configure_only = NULL;
    }
    if (s->pending_breakpoints) return;
    s->configured = true;
    if (s->supports_done) {
        yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
        if (!doc || send_request(s, "configurationDone", doc, yyjson_mut_obj(doc)) < 0)
            session_failed(c, s, "Could not finish debugger configuration");
    }
}

static void show_stop(wsap_dap_client *c, session *s)
{
    clear_stop(c);
    c->focus = s;
    c->stopped_thread_id = s->stopped_thread_id;
    memcpy(c->stop_reason, s->stop_reason, sizeof(c->stop_reason));
    set_state(c, WSAP_DAP_STOPPED);
    wsap_dap_request_threads(c);
    if (c->stopped_thread_id > 0) wsap_dap_request_stack(c, c->stopped_thread_id);
}

/* Shows a session that stopped while another one had the inspector. */
static bool show_waiting_stop(wsap_dap_client *c)
{
    if (c->state == WSAP_DAP_EXITED) return false;
    for (session *s = &c->main; s; s = s == &c->main ? c->children : s->next) {
        if (!s->stopped || s->ended) continue;
        show_stop(c, s);
        return true;
    }
    return false;
}

static void stopped(wsap_dap_client *c, session *s, yyjson_val *body)
{
    if (c->state == WSAP_DAP_EXITED) return;
    const char *reason = yyjson_get_str(yyjson_obj_get(body, "reason"));
    s->stopped = true;
    s->stopped_thread_id = yyjson_get_sint(yyjson_obj_get(body, "threadId"));
    snprintf(s->stop_reason, sizeof(s->stop_reason), "%s", reason ? reason : "stopped");
    if (c->state != WSAP_DAP_STOPPED || s == c->focus) show_stop(c, s);
}

static void resumed(wsap_dap_client *c, session *s)
{
    s->stopped = false;
    if (s != c->focus || c->state == WSAP_DAP_EXITED) return;
    set_state(c, WSAP_DAP_RUNNING);
    if (!c->stepping) show_waiting_stop(c);
}

/* Connects to an adapter on this computer. Returns WSAP_NO_PIPE on failure. */
static wsap_pipe connect_local(const char *host, int64_t port)
{
#ifndef _WIN32
    struct sockaddr_in v4 = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port)};
    struct sockaddr_in6 v6 = {.sin6_family = AF_INET6, .sin6_port = htons((uint16_t)port)};
    if (!host || port <= 0 || port > UINT16_MAX) return WSAP_NO_PIPE;
    if (!strcmp(host, "localhost")) host = "127.0.0.1";
    bool is_v4 = inet_pton(AF_INET, host, &v4.sin_addr) == 1 && ntohl(v4.sin_addr.s_addr) >> 24 == 127;
    bool is_v6 = inet_pton(AF_INET6, host, &v6.sin6_addr) == 1 && IN6_IS_ADDR_LOOPBACK(&v6.sin6_addr);
    if (!is_v4 && !is_v6) return WSAP_NO_PIPE;
    int fd = socket(is_v4 ? AF_INET : AF_INET6, SOCK_STREAM, 0);
    if (fd < 0) return WSAP_NO_PIPE;
#ifdef SO_NOSIGPIPE
    /* wsap_ide_write_pipe() suppresses the signal of a socket only on other systems. */
    (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &(int){1}, sizeof(int));
#endif
    struct pollfd wait = {.fd = fd, .events = POLLOUT};
    int flags = fcntl(fd, F_GETFL), error = 0;
    socklen_t size = sizeof(error);
    if (flags >= 0 && !fcntl(fd, F_SETFD, FD_CLOEXEC) && !fcntl(fd, F_SETFL, flags | O_NONBLOCK) &&
        (!connect(fd, is_v4 ? (struct sockaddr *)&v4 : (struct sockaddr *)&v6,
                  is_v4 ? sizeof(v4) : sizeof(v6)) || errno == EINPROGRESS) &&
        poll(&wait, 1, 1000) == 1 && !getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &size) && !error)
        return fd;
    close(fd);
#else
    (void)host;
    (void)port;
#endif
    return WSAP_NO_PIPE;
}

/* Opens the session that a startDebugging request describes. debugpy requests one for each
 * Python process that the debuggee starts, and that process waits until it is attached. */
static bool start_child(wsap_dap_client *c, yyjson_val *request)
{
    yyjson_val *config = yyjson_obj_get(request, "configuration");
    yyjson_val *address = yyjson_obj_get(config, "connect");
    if (!yyjson_equals_str(yyjson_obj_get(request, "request"), "attach")) return false;
    session *s = calloc(1, sizeof(*s));
    if (!s) return false;
    s->in = s->out = &s->socket;
    s->next_seq = 1;
    s->attach = yyjson_val_write(config, 0, NULL);
    s->socket = connect_local(yyjson_get_str(yyjson_obj_get(address, "host")),
                              yyjson_get_sint(yyjson_obj_get(address, "port")));
    if (!s->attach || s->socket == WSAP_NO_PIPE || !send_initialize(c, s)) {
        free_session(s);
        return false;
    }
    session **end = &c->children;
    while (*end) end = &(*end)->next;
    *end = s;
    if (c->state != WSAP_DAP_STOPPED) {
        /* Pause interrupts the newest process, such as a server rather than its reloader. */
        clear_stop(c);
        c->stopped_thread_id = 0;
        c->focus = s;
    }
    return true;
}

static void handle_request(wsap_dap_client *c, session *s, yyjson_val *root)
{
    const char *cmd = yyjson_get_str(yyjson_obj_get(root, "command"));
    if (!cmd || c->state == WSAP_DAP_EXITED) return;
    bool start = !strcmp(cmd, "startDebugging");
    bool ok = start && start_child(c, yyjson_obj_get(root, "arguments"));
    if (start && !ok) push_console(c, "stderr", "Could not attach to a process that the program started");
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) return;
    yyjson_mut_val *reply = yyjson_mut_obj(doc);
    yyjson_mut_obj_add_str(doc, reply, "type", "response");
    yyjson_mut_obj_add_sint(doc, reply, "request_seq", yyjson_get_sint(yyjson_obj_get(root, "seq")));
    yyjson_mut_obj_add_str(doc, reply, "command", cmd);
    yyjson_mut_obj_add_bool(doc, reply, "success", ok);
    if (!ok) yyjson_mut_obj_add_str(doc, reply, "message", start ? "cannot attach" : "not supported");
    send_message(s, doc, reply);
}

/* Closes child sessions that ended. Runs after all sessions were read, so that a new session
 * cannot take the descriptor of a closed one before the event loop sees the change. */
static void close_ended_children(wsap_dap_client *c)
{
    for (session **link = &c->children; *link;) {
        session *s = *link;
        if (!s->ended) {
            link = &s->next;
            continue;
        }
        *link = s->next;
        if (c->focus == s) {
            c->focus = &c->main;
            for (session *n = c->children; n; n = n->next) c->focus = n;
            c->stopped_thread_id = 0;
            if (c->state == WSAP_DAP_STOPPED) set_state(c, WSAP_DAP_RUNNING);
            else clear_stop(c);
            show_waiting_stop(c);
        }
        free_session(s);
    }
}

static void evaluate_reply(wsap_dap_client *c, int64_t seq, const char *result, bool success)
{
    if (seq <= 0) return;
    for (size_t i = 0; i < c->watch_count; i++) {
        watch *w = &c->watches[i];
        if (w->seq != seq) continue;
        w->seq = 0;
        free(w->result);
        w->result = dup_str(result);
        c->inspector_changed = true;
        return;
    }
    for (size_t i = 0; i < c->eval_count; i++) {
        if (c->evals[i].seq != seq) continue;
        char *expr = c->evals[i].expr;
        c->evals[i] = c->evals[--c->eval_count];
        push_console(c, success ? "eval" : "stderr", result);
        if (c->callbacks.on_evaluate)
            c->callbacks.on_evaluate(expr, result, !success, c->callbacks.user_data);
        free(expr);
        break;
    }
}

static void read_threads(wsap_dap_client *c, yyjson_val *arr)
{
    free_threads(c);
    size_t i, n = yyjson_arr_size(arr);
    if (!n || !(c->threads = calloc(n, sizeof(*c->threads)))) return;
    yyjson_val *item;
    yyjson_arr_foreach(arr, i, n, item) {
        yyjson_val *id = yyjson_obj_get(item, "id");
        if (!yyjson_is_int(id)) continue;
        wsap_dap_thread *t = &c->threads[c->thread_count++];
        t->id = yyjson_get_sint(id);
        t->name = dup_json_str(yyjson_obj_get(item, "name"));
    }
    if (c->thread_count && !c->stopped_thread_id && c->state == WSAP_DAP_STOPPED)
        wsap_dap_request_stack(c, c->threads[0].id);
}

static void read_frames(wsap_dap_client *c, yyjson_val *arr)
{
    size_t i, n = yyjson_arr_size(arr);
    if (!n || !(c->frames = calloc(n, sizeof(*c->frames)))) return;
    yyjson_val *item;
    yyjson_arr_foreach(arr, i, n, item) {
        yyjson_val *id = yyjson_obj_get(item, "id");
        if (!yyjson_is_int(id)) continue;
        wsap_dap_frame *f = &c->frames[c->frame_count++];
        f->id = yyjson_get_sint(id);
        f->name = dup_json_str(yyjson_obj_get(item, "name"));
        f->source_path = dup_json_str(yyjson_obj_get(yyjson_obj_get(item, "source"), "path"));
        f->line = (uint32_t)yyjson_get_uint(yyjson_obj_get(item, "line"));
        f->column = (uint32_t)yyjson_get_uint(yyjson_obj_get(item, "column"));
    }
    if (c->frame_count) wsap_dap_request_scopes(c, c->frames[0].id);
}

static void read_scopes(wsap_dap_client *c, yyjson_val *arr)
{
    size_t i, n = yyjson_arr_size(arr);
    if (!n || !(c->scopes = calloc(n, sizeof(*c->scopes)))) return;
    yyjson_val *item;
    int64_t ref = 0;
    yyjson_arr_foreach(arr, i, n, item) {
        if (!yyjson_is_obj(item)) continue;
        wsap_dap_scope *s = &c->scopes[c->scope_count++];
        s->name = dup_json_str(yyjson_obj_get(item, "name"));
        s->variables_ref = yyjson_get_sint(yyjson_obj_get(item, "variablesReference"));
        s->expensive = yyjson_is_true(yyjson_obj_get(item, "expensive"));
        if (s->expensive || s->variables_ref <= 0) continue;
        if (!ref || yyjson_equals_str(yyjson_obj_get(item, "presentationHint"), "locals") ||
            (s->name && strcasecmp(s->name, "locals") == 0)) ref = s->variables_ref;
    }
    if (ref) wsap_dap_request_variables(c, ref);
}

static void read_variables(wsap_dap_client *c, yyjson_val *arr)
{
    size_t i, n = yyjson_arr_size(arr);
    if (!n || !(c->variables = calloc(n, sizeof(*c->variables)))) return;
    yyjson_val *item;
    yyjson_arr_foreach(arr, i, n, item) {
        if (!yyjson_is_obj(item)) continue;
        wsap_dap_variable *v = &c->variables[c->variable_count++];
        v->name = dup_json_str(yyjson_obj_get(item, "name"));
        v->value = dup_json_str(yyjson_obj_get(item, "value"));
        v->type = dup_json_str(yyjson_obj_get(item, "type"));
        v->variables_ref = yyjson_get_sint(yyjson_obj_get(item, "variablesReference"));
    }
}

static void handle_response(wsap_dap_client *c, session *s, yyjson_val *root)
{
    const char *cmd = yyjson_get_str(yyjson_obj_get(root, "command"));
    int64_t seq = yyjson_get_sint(yyjson_obj_get(root, "request_seq"));
    bool success = yyjson_is_true(yyjson_obj_get(root, "success"));
    yyjson_val *body = yyjson_obj_get(root, "body");
    const char *error = yyjson_get_str(yyjson_obj_get(root, "message"));
    if (!cmd || seq <= 0 || c->state == WSAP_DAP_EXITED) return;
    bool shown = s == c->focus;
    if (shown && success && (seq == c->threads_seq || seq == c->stack_seq || seq == c->scopes_seq ||
                             seq == c->variables_seq)) c->inspector_changed = true;
    if (!error) error = "Debugger request failed";
    if (seq == s->initialize_seq) {
        s->initialize_seq = 0;
        s->supports_done = yyjson_is_true(yyjson_obj_get(body, "supportsConfigurationDoneRequest"));
        if (!success || !send_launch(c, s)) session_failed(c, s, error);
        else configure(c, s);
    } else if (!strcmp(cmd, "launch") || !strcmp(cmd, "attach") || !strcmp(cmd, "configurationDone")) {
        if (!success) session_failed(c, s, error);
        else if (c->state == WSAP_DAP_STARTING && strcmp(cmd, "configurationDone") != 0)
            set_state(c, WSAP_DAP_RUNNING);
    } else if (!strcmp(cmd, "setBreakpoints")) {
        if (!success) push_console(c, "stderr", error);
        yyjson_val *arr = yyjson_obj_get(body, "breakpoints");
        size_t i, n;
        yyjson_val *item;
        yyjson_arr_foreach(arr, i, n, item) {
            if (!yyjson_is_false(yyjson_obj_get(item, "verified"))) continue;
            const char *message = yyjson_get_str(yyjson_obj_get(item, "message"));
            push_console(c, "stderr", message ? message : "Unverified breakpoint");
        }
        if (s->pending_breakpoints) s->pending_breakpoints--;
        configure(c, s);
    } else if (!shown) {
        /* Numbers of the remaining requests belong to the session in the inspector. */
        return;
    } else if (!strcmp(cmd, "evaluate")) {
        const char *res = success ? yyjson_get_str(yyjson_obj_get(body, "result")) : error;
        evaluate_reply(c, seq, res ? res : "", success);
    } else if (seq == c->resume_seq) {
        c->resume_seq = 0;
        if (success) resumed(c, s);
        else push_console(c, "stderr", error);
    } else if (seq == c->threads_seq) {
        c->threads_seq = 0;
        if (success) read_threads(c, yyjson_obj_get(body, "threads"));
    } else if (seq == c->stack_seq) {
        c->stack_seq = 0;
        if (success) read_frames(c, yyjson_obj_get(body, "stackFrames"));
        else push_console(c, "stderr", error);
    } else if (seq == c->scopes_seq) {
        c->scopes_seq = 0;
        if (success) read_scopes(c, yyjson_obj_get(body, "scopes"));
        else push_console(c, "stderr", error);
    } else if (seq == c->variables_seq) {
        c->variables_seq = 0;
        if (success) read_variables(c, yyjson_obj_get(body, "variables"));
        else push_console(c, "stderr", error);
    } else if (seq == c->set_variable_seq) {
        c->set_variable_seq = 0;
        if (success) wsap_dap_request_variables(c, c->variables_ref);
        else push_console(c, "stderr", error);
    }
}

static void dispatch_message(wsap_dap_client *c, session *s, const char *json, size_t len)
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
            s->initialized = true;
            configure(c, s);
        } else if (strcmp(ev, "stopped") == 0) {
            stopped(c, s, body);
        } else if (strcmp(ev, "continued") == 0) {
            resumed(c, s);
        } else if (s != &c->main && (!strcmp(ev, "exited") || !strcmp(ev, "terminated"))) {
            /* Output can follow the exit, and only the main session has a visible exit code. */
            if (!strcmp(ev, "terminated")) s->ended = true;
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
            if (!cat || strcmp(cat, "telemetry") != 0) push_console(c, cat, out);
        }
        yyjson_doc_free(doc);
        return;
    }

    if (strcmp(type, "response") == 0) handle_response(c, s, root);
    else if (strcmp(type, "request") == 0) handle_request(c, s, root);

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

bool wsap_dap_take_inspector_change(wsap_dap_client *c)
{
    if (!c || !c->inspector_changed) return false;
    c->inspector_changed = false;
    return true;
}

/* Reads and dispatches the available messages of s. Sets *open to false at the end of its
 * stream and after an error, in which case errno_out holds the error or zero. */
static int read_session(wsap_dap_client *c, session *s, bool *open, int *error)
{
    char tmp[8192];
    int dispatched = 0;
    *open = true;
    *error = 0;
    for (unsigned i = 0; i < 32; ++i) {
        ssize_t nr = wsap_pipe_read(*s->out, tmp, sizeof(tmp));
        if (nr > 0) {
            if (s->in_buf.len > WSAP_DAP_MAX_MSG_BYTES + sizeof(tmp) ||
                !bb_append(&s->in_buf, tmp, (size_t)nr)) {
                session_failed(c, s, "Debugger message too large");
                *open = false;
                break;
            }
        } else if (nr == 0) {
            *open = false;
            break;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            break;
        } else if (errno != EINTR) {
            *open = false;
            *error = errno;
            return 0;
        }
    }

    while (s->in_buf.len > 0 && !s->ended) {
        const char *sep = find_header_sep(s->in_buf.data, s->in_buf.len);
        if (!sep)
            break;
        size_t hdr_len = (size_t)(sep - s->in_buf.data);
        size_t content_len = 0;
        if (!parse_content_length(s->in_buf.data, hdr_len, &content_len)) {
            bb_consume(&s->in_buf, hdr_len + 4u);
            continue;
        }
        size_t body_avail = s->in_buf.len - (hdr_len + 4u);
        if (body_avail < content_len)
            break;
        dispatch_message(c, s, s->in_buf.data + hdr_len + 4u, content_len);
        bb_consume(&s->in_buf, hdr_len + 4u + content_len);
        dispatched++;
    }
    return dispatched;
}

int wsap_dap_poll(wsap_dap_client *c)
{
    if (!c || c->child.out == WSAP_NO_PIPE)
        return -1;
    flush_out(&c->main);

    char tmp[8192];
    int dispatched = 0;
    for (unsigned i = 0; i < 32 && c->child.err != WSAP_NO_PIPE; ++i) {
        ssize_t nr = wsap_pipe_read(c->child.err, tmp, sizeof(tmp) - 1);
        if (nr <= 0) {
            if (!nr || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR))
                wsap_pipe_close(&c->child.err);
            break;
        }
        tmp[nr] = '\0';
        push_console(c, "stderr", tmp);
        dispatched++;
    }
    bool open;
    int error;
    dispatched += read_session(c, &c->main, &open, &error);
    if (error) {
        close_process(c);
        set_state(c, WSAP_DAP_EXITED);
        return -1;
    }
    for (session *s = c->children; s; s = s->next) {
        bool child_open;
        flush_out(s);
        dispatched += read_session(c, s, &child_open, &error);
        /* Closing the connection lets a process continue that outlives the main program. */
        if (!child_open || c->state == WSAP_DAP_EXITED) s->ended = true;
        if (s->ended) dispatched++;
    }
    close_ended_children(c);

    if (!open || (c->state == WSAP_DAP_EXITED && c->exit_code == -1)) {
        if (c->state == WSAP_DAP_STARTING)
            launch_failed(c, c->python ? "Could not start Python debugging. Check debugpy in the selected interpreter."
                                       : "The debug adapter closed during startup.");
        close_process(c);
        set_state(c, WSAP_DAP_EXITED);
        return dispatched > 0 ? dispatched : -1;
    }
    return dispatched;
}

static bool start(wsap_dap_client *c, const wsap_dap_config *config, bool python)
{
    if (!c || !config || !config->adapter || !config->adapter[0]) return false;
    wsap_dap_config cloned;
    if (!clone_config(&cloned, config)) return false;
    if (c->child.in != WSAP_NO_PIPE) wsap_dap_stop(c);
    else close_process(c);
    clear_stop(c);
    c->stopped_thread_id = 0;
    c->exit_code = 0;
    c->has_last_launch = false;
    c->launched_from_config = false;
    c->python = python;
    free_config_fields(&c->last_launch);
    c->last_launch = cloned;
    struct wsap_spawn spec = { .cwd = cloned.cwd, .errors = WSAP_CAPTURE };
    char *venv = python ? wsap_python_normalize_venv(cloned.adapter) : NULL;
    char *env[3];
    bool ready = wsap_python_environment(venv, env);
    spec.env = (const char *const *)env;
    spec.env_count = env[0] ? 2 : 0;
    bool started = ready && wsap_start_tool(&c->child, spec, cloned.adapter,
                                              (const char *const *)cloned.adapter_args,
                                              cloned.adapter_arg_count);
    free(venv);
    free(env[0]);
    free(env[1]);
    if (!started) {
        launch_failed(c, "Could not start the debug adapter");
        return false;
    }
    set_state(c, WSAP_DAP_STARTING);
    if (!send_initialize(c, &c->main)) {
        close_process(c);
        launch_failed(c, "Could not initialize the debug adapter");
        return false;
    }
    c->has_last_launch = true;
    return true;
}

bool wsap_dap_start(wsap_dap_client *c, const char *adapter_cmd,
                    const char *const *adapter_args, size_t adapter_arg_count,
                    const char *program, const char *const *args,
                    size_t arg_count, const char *cwd, int attach_pid)
{
    wsap_dap_config config = {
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
    return start(c, &config, false);
}

bool wsap_dap_start_python(wsap_dap_client *c, const char *interpreter,
                           const char *program, const char *cwd)
{
    if (!program || !*program || !cwd || !*cwd) return false;
    char *args[] = { "-Xfrozen_modules=off", "-m", "debugpy.adapter" };
    wsap_dap_config config = {
        .adapter = (char *)interpreter, .adapter_args = args,
        .adapter_arg_count = sizeof(args) / sizeof(args[0]),
        .program = (char *)program, .cwd = (char *)cwd,
    };
    return start(c, &config, true);
}

const wsap_dap_config *wsap_dap_python_launch(const wsap_dap_client *c)
{
    return c && c->has_last_launch && c->python ? &c->last_launch : NULL;
}

bool wsap_dap_start_config(wsap_dap_client *c, size_t index)
{
    const wsap_dap_config *cfg = wsap_dap_config_get(c, index);
    if (!start(c, cfg, false)) return false;
    c->launched_from_config = true;
    return true;
}

static bool send_breakpoints(session *s, const char *file, const struct wsap_breakpoints *points)
{
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc)
        return false;
    yyjson_mut_val *args = yyjson_mut_obj(mdoc);
    yyjson_mut_val *src = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_strcpy(mdoc, src, "path", file);
    yyjson_mut_obj_add_val(mdoc, args, "source", src);
    yyjson_mut_val *bps = yyjson_mut_arr(mdoc);
    for (size_t i = 0; i < points->count; i++) {
        const struct wsap_breakpoint *point = &points->items[i];
        if (!point->enabled) continue;
        yyjson_mut_val *bp = yyjson_mut_obj(mdoc);
        yyjson_mut_obj_add_uint(mdoc, bp, "line", (uint64_t)point->line + 1u);
        if (point->condition[0]) yyjson_mut_obj_add_str(mdoc, bp, "condition", point->condition);
        if (point->log_message[0]) yyjson_mut_obj_add_str(mdoc, bp, "logMessage", point->log_message);
        yyjson_mut_arr_add_val(bps, bp);
    }
    yyjson_mut_obj_add_val(mdoc, args, "breakpoints", bps);
    if (send_request(s, "setBreakpoints", mdoc, args) <= 0) return false;
    if (!s->configured) s->pending_breakpoints++;
    return true;
}

bool wsap_dap_set_breakpoints(wsap_dap_client *c, const char *file,
                              const struct wsap_breakpoints *points)
{
    if (!c || !file || !*file || !points || c->state == WSAP_DAP_EXITED)
        return false;
    bool any = false, all = true;
    for (session *s = &c->main; s; s = s == &c->main ? c->children : s->next) {
        if (!s->configuring || s->ended || (c->configure_only && s != c->configure_only)) continue;
        any = true;
        all = send_breakpoints(s, file, points) && all;
    }
    return any && all;
}

static bool send_thread_cmd(wsap_dap_client *c, const char *cmd)
{
    bool pause = !strcmp(cmd, "pause");
    if (!c || c->resume_seq || c->state != (pause ? WSAP_DAP_RUNNING : WSAP_DAP_STOPPED))
        return false;
    /* While a step runs, another session can already wait for the inspector. */
    if (pause && show_waiting_stop(c)) return true;
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc) return false;
    yyjson_mut_val *args = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_int(mdoc, args, "threadId", c->stopped_thread_id);
    int64_t seq = send_request(c->focus, cmd, mdoc, args);
    if (!pause && seq > 0) {
        c->resume_seq = seq;
        c->stepping = strcmp(cmd, "continue") != 0;
    }
    return seq > 0;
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
    if (c->child.in != WSAP_NO_PIPE) {
        yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
        if (mdoc) {
            yyjson_mut_val *args = yyjson_mut_obj(mdoc);
            yyjson_mut_obj_add_bool(mdoc, args, "terminateDebuggee", true);
            if (send_request(&c->main, "disconnect", mdoc, args) > 0 && c->state != WSAP_DAP_EXITED) {
                /* The adapter needs time to deliver termination to its debuggee. */
                wsap_pipe_close(&c->child.in);
                wsap_process_wait(&c->child, 150);
            }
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
    if (a->env_count != b->env_count) return false;
    for (size_t i = 0; i < a->env_count; i++) {
        const char *x = a->env[i].value, *y = b->env[i].value;
        if (strcmp(a->env[i].name, b->env[i].name) || !x != !y || (x && strcmp(x, y))) return false;
    }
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
    return start(c, &c->last_launch, c->python);
}

static int64_t evaluate(wsap_dap_client *c, const char *expr, int64_t frame_id)
{
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) return -1;
    yyjson_mut_val *args = yyjson_mut_obj(doc);
    yyjson_mut_obj_add_str(doc, args, "expression", expr);
    yyjson_mut_obj_add_str(doc, args, "context", "watch");
    if (frame_id >= 0) yyjson_mut_obj_add_int(doc, args, "frameId", frame_id);
    return send_request(c->focus, "evaluate", doc, args);
}

bool wsap_dap_evaluate(wsap_dap_client *c, const char *expr, int64_t frame_id)
{
    if (!c || !expr || !*expr || c->state != WSAP_DAP_STOPPED) return false;
    if (c->eval_count == c->eval_cap) {
        size_t ncap = c->eval_cap ? c->eval_cap * 2 : 16;
        pending_eval *next = realloc(c->evals, ncap * sizeof(*next));
        if (!next) return false;
        c->evals = next;
        c->eval_cap = ncap;
    }
    char *copy = dup_str(expr);
    if (!copy) return false;
    int64_t seq = evaluate(c, expr, frame_id);
    if (seq <= 0) {
        free(copy);
        return false;
    }
    c->evals[c->eval_count++] = (pending_eval){seq, copy};
    return true;
}

bool wsap_dap_request_threads(wsap_dap_client *c)
{
    if (!c || (c->state != WSAP_DAP_STOPPED && c->state != WSAP_DAP_RUNNING)) return false;
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) return false;
    c->threads_seq = send_request(c->focus, "threads", doc, NULL);
    return c->threads_seq > 0;
}

static int64_t request_ref(wsap_dap_client *c, const char *cmd, const char *key, int64_t id)
{
    if (!c || c->state != WSAP_DAP_STOPPED || id < 0) return -1;
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) return -1;
    yyjson_mut_val *args = yyjson_mut_obj(doc);
    yyjson_mut_obj_add_int(doc, args, key, id);
    return send_request(c->focus, cmd, doc, args);
}

bool wsap_dap_request_stack(wsap_dap_client *c, int64_t thread_id)
{
    int64_t seq = request_ref(c, "stackTrace", "threadId", thread_id);
    if (seq <= 0) return false;
    c->stack_seq = seq;
    c->stopped_thread_id = thread_id;
    free_frames(c);
    clear_frame(c);
    return true;
}

bool wsap_dap_request_scopes(wsap_dap_client *c, int64_t frame_id)
{
    int64_t seq = request_ref(c, "scopes", "frameId", frame_id);
    if (seq <= 0) return false;
    clear_frame(c);
    c->frame_id = frame_id;
    c->scopes_seq = seq;
    for (size_t i = 0; i < c->watch_count; i++)
        c->watches[i].seq = evaluate(c, c->watches[i].expr, frame_id);
    if (c->callbacks.on_frame) {
        for (size_t i = 0; i < c->frame_count; i++) {
            if (c->frames[i].id != frame_id) continue;
            c->callbacks.on_frame(&c->frames[i], c->callbacks.user_data);
            break;
        }
    }
    return true;
}

bool wsap_dap_request_variables(wsap_dap_client *c, int64_t variables_ref)
{
    if (variables_ref <= 0) return false;
    int64_t seq = request_ref(c, "variables", "variablesReference", variables_ref);
    if (seq <= 0) return false;
    clear_scope(c);
    c->variables_seq = seq;
    c->variables_ref = variables_ref;
    return true;
}

int64_t wsap_dap_frame_id(const wsap_dap_client *c)
{
    return c ? c->frame_id : -1;
}

int64_t wsap_dap_variables_ref(const wsap_dap_client *c)
{
    return c ? c->variables_ref : 0;
}

bool wsap_dap_set_variable(wsap_dap_client *c, int64_t variables_ref,
                           const char *name, const char *value)
{
    if (!c || !name || !value || variables_ref <= 0 || variables_ref != c->variables_ref)
        return false;
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc)
        return false;
    yyjson_mut_val *args = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_int(mdoc, args, "variablesReference", variables_ref);
    yyjson_mut_obj_add_strcpy(mdoc, args, "name", name);
    yyjson_mut_obj_add_strcpy(mdoc, args, "value", value);
    c->set_variable_seq = send_request(c->focus, "setVariable", mdoc, args);
    return c->set_variable_seq > 0;
}

bool wsap_dap_add_watch(wsap_dap_client *c, const char *expr)
{
    if (!c || !expr || !expr[0])
        return false;
    if (c->watch_count == c->watch_cap) {
        size_t ncap = c->watch_cap ? c->watch_cap * 2 : 8;
        watch *next = realloc(c->watches, ncap * sizeof(*next));
        if (!next)
            return false;
        c->watches = next;
        c->watch_cap = ncap;
    }
    char *copy = dup_str(expr);
    if (!copy)
        return false;
    watch *w = &c->watches[c->watch_count++];
    *w = (watch){ .expr = copy };
    if (c->frame_id >= 0) w->seq = evaluate(c, copy, c->frame_id);
    return true;
}

bool wsap_dap_remove_watch(wsap_dap_client *c, size_t index)
{
    if (!c || index >= c->watch_count)
        return false;
    free(c->watches[index].expr);
    free(c->watches[index].result);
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
    return c->watches[index].expr;
}

const char *wsap_dap_watch_result(const wsap_dap_client *c, size_t index)
{
    return c && index < c->watch_count ? c->watches[index].result : NULL;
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
