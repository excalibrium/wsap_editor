#ifdef __linux__
#define _GNU_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif

#include "ide/tasks.h"
#include "ide/proc_internal.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <yyjson.h>

#define WSAP_NB_FRAME_PREFIX "__WSAP_NB_FRAME__"
#define WSAP_TASKS_MAX_FILE_BYTES (16u * 1024u * 1024u)
#define WSAP_NB_MAX_FILE_BYTES (64u * 1024u * 1024u)
#define WSAP_NB_MAX_RX_BYTES (32u * 1024u * 1024u)

struct wsap_notebook_kernel {
    pid_t pid;
    int in_fd;
    int out_fd;
    char *interpreter;
    uint64_t next_seq;
    char *rx_buf;
    size_t rx_len;
    size_t rx_cap;
    bool running;
};

static const char WSAP_NB_PYTHON_KERNEL[] =
    "import contextlib, io, json, sys, traceback\n"
    "_in = sys.stdin\n"
    "_out = sys.stdout\n"
    "_ns = {'__name__': '__main__'}\n"
    "_pfx = '" WSAP_NB_FRAME_PREFIX "'\n"
    "while True:\n"
    "    line = _in.readline()\n"
    "    if not line:\n"
    "        break\n"
    "    try:\n"
    "        req = json.loads(line)\n"
    "    except Exception:\n"
    "        continue\n"
    "    rid = req.get('id', 0)\n"
    "    code = req.get('code', '')\n"
    "    buf = io.StringIO()\n"
    "    rc = 0\n"
    "    try:\n"
    "        compiled = compile(code, '<cell>', 'exec')\n"
    "        with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(buf):\n"
    "            exec(compiled, _ns)\n"
    "    except KeyboardInterrupt:\n"
    "        traceback.print_exc(file=buf)\n"
    "        rc = 130\n"
    "    except SystemExit as e:\n"
    "        if isinstance(e.code, int):\n"
    "            rc = e.code\n"
    "        elif e.code is not None:\n"
    "            buf.write(str(e.code) + '\\n')\n"
    "            rc = 1\n"
    "    except BaseException:\n"
    "        traceback.print_exc(file=buf)\n"
    "        rc = 1\n"
    "    _out.write(_pfx + json.dumps({'id': rid, 'rc': rc, 'output': buf.getvalue()}) + '\\n')\n"
    "    _out.flush()\n";

static char *dup_str(const char *src)
{
    if (!src)
        src = "";
    size_t len = strlen(src);
    char *out = malloc(len + 1);
    if (!out)
        return NULL;
    memcpy(out, src, len + 1);
    return out;
}

static char *read_entire_file(const char *path, size_t *out_len, size_t max_bytes)
{
    FILE *fp = fopen(path, "rb");
    if (!fp)
        return NULL;
    struct stat st;
    if (fstat(fileno(fp), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
        (uintmax_t)st.st_size > (uintmax_t)max_bytes) {
        fclose(fp);
        return NULL;
    }
    size_t sz = (size_t)st.st_size;
    char *buf = malloc(sz + 1u);
    if (!buf) {
        fclose(fp);
        return NULL;
    }
    size_t got = sz > 0u ? fread(buf, 1u, sz, fp) : 0u;
    bool err = ferror(fp) != 0;
    fclose(fp);
    if (err || got != sz) {
        free(buf);
        return NULL;
    }
    buf[got] = '\0';
    if (out_len)
        *out_len = got;
    return buf;
}

static int clamp_json_int(yyjson_val *val, int fallback)
{
    if (yyjson_is_uint(val)) {
        uint64_t u = yyjson_get_uint(val);
        return (u > (uint64_t)INT_MAX) ? INT_MAX : (int)u;
    }
    if (yyjson_is_sint(val)) {
        int64_t v = yyjson_get_sint(val);
        if (v < (int64_t)INT_MIN)
            return INT_MIN;
        if (v > (int64_t)INT_MAX)
            return INT_MAX;
        return (int)v;
    }
    return fallback;
}

static int next_exec_count_step(wsap_notebook *nb)
{
    int cur = nb->next_exec_count;
    if (nb->next_exec_count < INT_MAX)
        nb->next_exec_count++;
    return cur;
}

static char *find_in_path(const char *name)
{
    if (!name || !name[0])
        return NULL;
    if (strchr(name, '/')) {
        struct stat st;
        if (stat(name, &st) == 0 && !S_ISDIR(st.st_mode) && access(name, X_OK) == 0)
            return dup_str(name);
        return NULL;
    }
    const char *env = getenv("PATH");
    if (!env || !env[0])
        return NULL;
    size_t nlen = strlen(name);
    const char *p = env;
    while (*p) {
        const char *sep = strchr(p, ':');
        size_t dlen = sep ? (size_t)(sep - p) : strlen(p);
        if (dlen > 0) {
            char *cand = malloc(dlen + 1 + nlen + 1);
            if (!cand)
                return NULL;
            memcpy(cand, p, dlen);
            cand[dlen] = '/';
            memcpy(cand + dlen + 1, name, nlen + 1);
            struct stat st;
            if (stat(cand, &st) == 0 && !S_ISDIR(st.st_mode) && access(cand, X_OK) == 0)
                return cand;
            free(cand);
        }
        if (!sep)
            break;
        p = sep + 1;
    }
    return NULL;
}

void wsap_tasks_init(wsap_task_list *list)
{
    if (!list)
        return;
    memset(list, 0, sizeof(*list));
    list->last_index = SIZE_MAX;
}

static void free_task(wsap_task *t)
{
    free(t->label);
    free(t->command);
    for (size_t i = 0; i < t->arg_count; i++)
        free(t->args[i]);
    free(t->args);
    free(t->cwd);
    for (size_t i = 0; i < t->env_count; i++) {
        free(t->env[i].key);
        free(t->env[i].value);
    }
    free(t->env);
    memset(t, 0, sizeof(*t));
}

void wsap_tasks_free(wsap_task_list *list)
{
    if (!list)
        return;
    for (size_t i = 0; i < list->count; i++)
        free_task(&list->items[i]);
    free(list->items);
    wsap_tasks_init(list);
}

static bool append_task(wsap_task_list *list, const wsap_task *task)
{
    if (list->count == list->cap) {
        if (list->cap > SIZE_MAX / 2u / sizeof(*list->items))
            return false;
        size_t next_cap = list->cap ? list->cap * 2u : 8u;
        wsap_task *next = realloc(list->items, next_cap * sizeof(*next));
        if (!next)
            return false;
        list->items = next;
        list->cap = next_cap;
    }
    list->items[list->count++] = *task;
    return true;
}

bool wsap_tasks_load_file(wsap_task_list *list, const char *path)
{
    if (!list || !path)
        return false;
    size_t len = 0;
    char *raw = read_entire_file(path, &len, WSAP_TASKS_MAX_FILE_BYTES);
    if (!raw)
        return false;

    yyjson_read_flag flags = YYJSON_READ_ALLOW_COMMENTS |
                             YYJSON_READ_ALLOW_TRAILING_COMMAS |
                             YYJSON_READ_ALLOW_BOM;
    yyjson_doc *doc = yyjson_read(raw, len, flags);
    free(raw);
    if (!doc)
        return false;

    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *arr = yyjson_is_arr(root) ? root : yyjson_obj_get(root, "tasks");
    if (!yyjson_is_arr(arr)) {
        yyjson_doc_free(doc);
        return false;
    }

    size_t idx, max;
    yyjson_val *val;
    yyjson_arr_foreach(arr, idx, max, val) {
        if (!yyjson_is_obj(val))
            continue;
        yyjson_val *cmd = yyjson_obj_get(val, "command");
        if (!yyjson_is_str(cmd))
            continue;
        wsap_task task = { 0 };
        yyjson_val *label = yyjson_obj_get(val, "label");
        task.label = dup_str(yyjson_is_str(label) ? yyjson_get_str(label) : yyjson_get_str(cmd));
        task.command = dup_str(yyjson_get_str(cmd));
        yyjson_val *cwd = yyjson_obj_get(val, "cwd");
        if (yyjson_is_str(cwd)) {
            task.cwd = dup_str(yyjson_get_str(cwd));
            if (!task.cwd) {
                free_task(&task);
                yyjson_doc_free(doc);
                return false;
            }
        }

        yyjson_val *args = yyjson_obj_get(val, "args");
        if (yyjson_is_arr(args)) {
            size_t ac = yyjson_arr_size(args);
            if (ac > 0) {
                task.args = calloc(ac, sizeof(*task.args));
                if (!task.args) {
                    free_task(&task);
                    yyjson_doc_free(doc);
                    return false;
                }
                size_t ai, amax;
                yyjson_val *av;
                yyjson_arr_foreach(args, ai, amax, av) {
                    if (yyjson_is_str(av)) {
                        char *copy = dup_str(yyjson_get_str(av));
                        if (!copy) {
                            free_task(&task);
                            yyjson_doc_free(doc);
                            return false;
                        }
                        task.args[task.arg_count++] = copy;
                    }
                }
            }
        }

        yyjson_val *env = yyjson_obj_get(val, "env");
        if (yyjson_is_obj(env)) {
            size_t ec = yyjson_obj_size(env);
            if (ec > 0) {
                task.env = calloc(ec, sizeof(*task.env));
                if (!task.env) {
                    free_task(&task);
                    yyjson_doc_free(doc);
                    return false;
                }
                yyjson_obj_iter iter;
                yyjson_obj_iter_init(env, &iter);
                yyjson_val *k;
                while ((k = yyjson_obj_iter_next(&iter)) != NULL) {
                    yyjson_val *v = yyjson_obj_iter_get_val(k);
                    if (!yyjson_is_str(v))
                        continue;
                    char *kdup = dup_str(yyjson_get_str(k));
                    char *vdup = dup_str(yyjson_get_str(v));
                    if (!kdup || !vdup) {
                        free(kdup);
                        free(vdup);
                        free_task(&task);
                        yyjson_doc_free(doc);
                        return false;
                    }
                    task.env[task.env_count].key = kdup;
                    task.env[task.env_count].value = vdup;
                    task.env_count++;
                }
            }
        }

        if (!task.label || !task.command || !append_task(list, &task)) {
            free_task(&task);
            yyjson_doc_free(doc);
            return false;
        }
    }

    yyjson_doc_free(doc);
    return true;
}

bool wsap_tasks_load_workspace(wsap_task_list *list, const char *workspace_root)
{
    if (!list)
        return false;
    bool loaded = false;
    if (workspace_root && workspace_root[0]) {
        size_t len = strlen(workspace_root) + strlen("/.zed/tasks.json") + 1;
        char *path = malloc(len);
        if (path) {
            snprintf(path, len, "%s/.zed/tasks.json", workspace_root);
            if (wsap_tasks_load_file(list, path))
                loaded = true;
            free(path);
        }
    }
    const char *xdg = getenv("XDG_CONFIG_HOME");
    if (xdg && xdg[0]) {
        size_t len = strlen(xdg) + strlen("/wsap_editor/tasks.json") + 1;
        char *path = malloc(len);
        if (path) {
            snprintf(path, len, "%s/wsap_editor/tasks.json", xdg);
            if (wsap_tasks_load_file(list, path))
                loaded = true;
            free(path);
        }
    } else {
        const char *home = getenv("HOME");
        if (home && home[0]) {
            size_t len = strlen(home) + strlen("/.config/wsap_editor/tasks.json") + 1;
            char *path = malloc(len);
            if (path) {
                snprintf(path, len, "%s/.config/wsap_editor/tasks.json", home);
                if (wsap_tasks_load_file(list, path))
                    loaded = true;
                free(path);
            }
        }
    }
    return loaded;
}

size_t wsap_tasks_last_index(const wsap_task_list *list)
{
    return list ? list->last_index : SIZE_MAX;
}

bool wsap_tasks_set_last_index(wsap_task_list *list, size_t index)
{
    if (!list || index >= list->count)
        return false;
    list->last_index = index;
    return true;
}

static bool append_quoted(char *buf, size_t cap, size_t *pos, const char *arg)
{
    bool needs_quote = (arg[0] == '\0');
    for (const char *p = arg; *p; p++) {
        char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '-' || c == '_' ||
              c == '.' || c == '/' || c == ':' || c == '=' || c == '+')) {
            needs_quote = true;
            break;
        }
    }
    if (!needs_quote) {
        size_t len = strlen(arg);
        if (*pos + len >= cap)
            return false;
        memcpy(buf + *pos, arg, len);
        *pos += len;
        buf[*pos] = '\0';
        return true;
    }
    if (*pos + 1 >= cap)
        return false;
    buf[(*pos)++] = '\'';
    for (const char *p = arg; *p; p++) {
        if (*p == '\'') {
            if (*pos + 4 >= cap)
                return false;
            memcpy(buf + *pos, "'\\''", 4);
            *pos += 4;
        } else {
            if (*pos + 1 >= cap)
                return false;
            buf[(*pos)++] = *p;
        }
    }
    if (*pos + 1 >= cap)
        return false;
    buf[(*pos)++] = '\'';
    buf[*pos] = '\0';
    return true;
}

bool wsap_tasks_build_cmdline(const wsap_task *task, char *buf, size_t cap)
{
    if (!task || !task->command || !buf || cap == 0)
        return false;
    size_t pos = 0;
    buf[0] = '\0';
    if (!append_quoted(buf, cap, &pos, task->command))
        return false;
    for (size_t i = 0; i < task->arg_count; i++) {
        if (!task->args[i])
            continue;
        if (pos + 1 >= cap)
            return false;
        buf[pos++] = ' ';
        buf[pos] = '\0';
        if (!append_quoted(buf, cap, &pos, task->args[i]))
            return false;
    }
    return true;
}

void wsap_toolchains_init(wsap_toolchain_registry *reg)
{
    if (reg)
        memset(reg, 0, sizeof(*reg));
}

void wsap_toolchains_free(wsap_toolchain_registry *reg)
{
    if (!reg)
        return;
    for (size_t i = 0; i < reg->count; i++) {
        free(reg->items[i].name);
        free(reg->items[i].path);
        free(reg->items[i].language);
    }
    free(reg->items);
    memset(reg, 0, sizeof(*reg));
}

static bool push_toolchain(wsap_toolchain_registry *reg, const char *name,
                           const char *path, const char *language,
                           bool user_defined)
{
    if (reg->count == reg->cap) {
        size_t next_cap = reg->cap ? reg->cap * 2 : 16;
        wsap_toolchain *next = realloc(reg->items, next_cap * sizeof(*next));
        if (!next)
            return false;
        reg->items = next;
        reg->cap = next_cap;
    }
    wsap_toolchain *tc = &reg->items[reg->count];
    tc->name = dup_str(name);
    tc->path = dup_str(path);
    tc->language = dup_str(language ? language : "");
    tc->user_defined = user_defined;
    if (!tc->name || !tc->path || !tc->language) {
        free(tc->name);
        free(tc->path);
        free(tc->language);
        return false;
    }
    reg->count++;
    return true;
}

size_t wsap_toolchains_detect(wsap_toolchain_registry *reg)
{
    if (!reg)
        return 0;
    static const struct {
        const char *name;
        const char *lang;
    } k_defaults[] = {
        { "python3", "python" },
        { "cc", "c" },
        { "clang", "c" },
        { "rustc", "rust" },
        { "cargo", "rust" },
        { "go", "go" },
        { "node", "javascript" },
        { "lua", "lua" },
        { "zig", "zig" },
    };
    size_t added = 0;
    for (size_t i = 0; i < sizeof(k_defaults) / sizeof(k_defaults[0]); i++) {
        char *resolved = find_in_path(k_defaults[i].name);
        if (!resolved)
            continue;
        if (push_toolchain(reg, k_defaults[i].name, resolved, k_defaults[i].lang, false))
            added++;
        free(resolved);
    }
    return added;
}

bool wsap_toolchains_add(wsap_toolchain_registry *reg, const char *name,
                         const char *path, const char *language)
{
    if (!reg || !name || !name[0] || !path || !path[0])
        return false;
    return push_toolchain(reg, name, path, language, true);
}

const wsap_toolchain *wsap_toolchains_find(const wsap_toolchain_registry *reg,
                                           const char *name)
{
    if (!reg || !name)
        return NULL;
    for (size_t i = 0; i < reg->count; i++) {
        if (strcmp(reg->items[i].name, name) == 0)
            return &reg->items[i];
    }
    return NULL;
}

void wsap_notebook_init(wsap_notebook *nb)
{
    if (!nb)
        return;
    memset(nb, 0, sizeof(*nb));
    nb->nbformat = 4;
    nb->nbformat_minor = 5;
    nb->next_exec_count = 1;
    nb->kernel_name = dup_str("python3");
    nb->language = dup_str("python");
}

static void free_cell(wsap_notebook_cell *c)
{
    free(c->source);
    free(c->outputs_text);
    memset(c, 0, sizeof(*c));
}

static void kernel_stop(wsap_notebook *nb);

void wsap_notebook_free(wsap_notebook *nb)
{
    if (!nb)
        return;
    kernel_stop(nb);
    for (size_t i = 0; i < nb->cell_count; i++)
        free_cell(&nb->cells[i]);
    free(nb->cells);
    free(nb->kernel_name);
    free(nb->language);
    memset(nb, 0, sizeof(*nb));
}

static char *join_json_text(yyjson_val *val)
{
    if (!val)
        return dup_str("");
    if (yyjson_is_str(val))
        return dup_str(yyjson_get_str(val));
    if (!yyjson_is_arr(val))
        return dup_str("");
    size_t total = 0;
    size_t idx, max;
    yyjson_val *line;
    yyjson_arr_foreach(val, idx, max, line) {
        if (yyjson_is_str(line)) {
            size_t l = yyjson_get_len(line);
            if (l > SIZE_MAX - 1u - total)
                return NULL;
            total += l;
        }
    }
    char *out = malloc(total + 1u);
    if (!out)
        return NULL;
    size_t pos = 0;
    yyjson_arr_foreach(val, idx, max, line) {
        if (yyjson_is_str(line)) {
            size_t l = yyjson_get_len(line);
            if (l > 0u)
                memcpy(out + pos, yyjson_get_str(line), l);
            pos += l;
        }
    }
    out[pos] = '\0';
    return out;
}

static bool append_text_buf(char **dst, size_t *len, size_t *cap,
                            const char *src, size_t slen)
{
    if (!src || slen == 0u)
        return true;
    if (slen > WSAP_NB_MAX_RX_BYTES || *len > WSAP_NB_MAX_RX_BYTES - slen)
        return false;
    size_t need = *len + slen + 1u;
    if (need > *cap) {
        size_t next_cap = *cap ? *cap : 256u;
        while (next_cap < need) {
            if (next_cap > (WSAP_NB_MAX_RX_BYTES + 1u) / 2u) {
                next_cap = need;
                break;
            }
            next_cap *= 2u;
        }
        char *next = realloc(*dst, next_cap);
        if (!next)
            return false;
        *dst = next;
        *cap = next_cap;
    }
    memcpy(*dst + *len, src, slen);
    *len += slen;
    (*dst)[*len] = '\0';
    return true;
}

static yyjson_mut_val *split_text_to_json_lines(yyjson_mut_doc *mdoc, const char *text)
{
    yyjson_mut_val *arr = yyjson_mut_arr(mdoc);
    if (!arr)
        return NULL;
    if (!text || !text[0])
        return arr;
    const char *p = text;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p + 1) : strlen(p);
        yyjson_mut_arr_add_val(arr, yyjson_mut_strncpy(mdoc, p, len));
        p += len;
    }
    return arr;
}

bool wsap_notebook_load(wsap_notebook *nb, const char *path)
{
    if (!nb || !path)
        return false;
    size_t len = 0;
    char *raw = read_entire_file(path, &len, WSAP_NB_MAX_FILE_BYTES);
    if (!raw)
        return false;
    yyjson_doc *doc = yyjson_read(raw, len, YYJSON_READ_ALLOW_BOM);
    free(raw);
    if (!doc)
        return false;

    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *cells = yyjson_obj_get(root, "cells");
    if (!yyjson_is_arr(cells)) {
        yyjson_doc_free(doc);
        return false;
    }

    wsap_notebook loaded;
    wsap_notebook_init(&loaded);
    yyjson_val *fmt = yyjson_obj_get(root, "nbformat");
    yyjson_val *fmt_minor = yyjson_obj_get(root, "nbformat_minor");
    loaded.nbformat = clamp_json_int(fmt, loaded.nbformat);
    loaded.nbformat_minor = clamp_json_int(fmt_minor, loaded.nbformat_minor);

    yyjson_val *meta = yyjson_obj_get(root, "metadata");
    if (yyjson_is_obj(meta)) {
        yyjson_val *ks = yyjson_obj_get(meta, "kernelspec");
        yyjson_val *kn = yyjson_is_obj(ks) ? yyjson_obj_get(ks, "name") : NULL;
        if (yyjson_is_str(kn)) {
            free(loaded.kernel_name);
            loaded.kernel_name = dup_str(yyjson_get_str(kn));
        }
        yyjson_val *li = yyjson_obj_get(meta, "language_info");
        yyjson_val *ln = yyjson_is_obj(li) ? yyjson_obj_get(li, "name") : NULL;
        if (yyjson_is_str(ln)) {
            free(loaded.language);
            loaded.language = dup_str(yyjson_get_str(ln));
        }
    }

    int max_exec = 0;
    size_t idx, max;
    yyjson_val *cv;
    yyjson_arr_foreach(cells, idx, max, cv) {
        if (!yyjson_is_obj(cv))
            continue;
        yyjson_val *ct = yyjson_obj_get(cv, "cell_type");
        const char *ctype = yyjson_is_str(ct) ? yyjson_get_str(ct) : "code";
        wsap_cell_kind kind = (strcmp(ctype, "markdown") == 0)
            ? WSAP_CELL_MARKDOWN
            : WSAP_CELL_CODE;
        char *src = join_json_text(yyjson_obj_get(cv, "source"));
        if (!wsap_notebook_add_cell(&loaded, kind, loaded.cell_count, src ? src : "")) {
            free(src);
            wsap_notebook_free(&loaded);
            yyjson_doc_free(doc);
            return false;
        }
        free(src);
        wsap_notebook_cell *cell = &loaded.cells[loaded.cell_count - 1];
        yyjson_val *ec = yyjson_obj_get(cv, "execution_count");
        if (yyjson_is_int(ec)) {
            cell->execution_count = clamp_json_int(ec, -1);
            if (cell->execution_count > max_exec)
                max_exec = cell->execution_count;
        } else {
            cell->execution_count = -1;
        }

        yyjson_val *outputs = yyjson_obj_get(cv, "outputs");
        if (yyjson_is_arr(outputs)) {
            char *obuf = NULL;
            size_t olen = 0;
            size_t ocap = 0;
            size_t oi, omax;
            yyjson_val *ov;
            yyjson_arr_foreach(outputs, oi, omax, ov) {
                if (!yyjson_is_obj(ov))
                    continue;
                yyjson_val *otype = yyjson_obj_get(ov, "output_type");
                const char *ot = yyjson_is_str(otype) ? yyjson_get_str(otype) : "";
                if (strcmp(ot, "stream") == 0) {
                    char *t = join_json_text(yyjson_obj_get(ov, "text"));
                    if (t) {
                        (void)append_text_buf(&obuf, &olen, &ocap, t, strlen(t));
                        free(t);
                    }
                } else if (strcmp(ot, "execute_result") == 0 ||
                           strcmp(ot, "display_data") == 0) {
                    yyjson_val *data = yyjson_obj_get(ov, "data");
                    char *t = yyjson_is_obj(data)
                        ? join_json_text(yyjson_obj_get(data, "text/plain"))
                        : NULL;
                    if (t) {
                        (void)append_text_buf(&obuf, &olen, &ocap, t, strlen(t));
                        free(t);
                    }
                } else if (strcmp(ot, "error") == 0) {
                    yyjson_val *ename = yyjson_obj_get(ov, "ename");
                    yyjson_val *evalue = yyjson_obj_get(ov, "evalue");
                    if (yyjson_is_str(ename)) {
                        (void)append_text_buf(&obuf, &olen, &ocap, yyjson_get_str(ename),
                                              yyjson_get_len(ename));
                        (void)append_text_buf(&obuf, &olen, &ocap, ": ", 2u);
                    }
                    if (yyjson_is_str(evalue)) {
                        (void)append_text_buf(&obuf, &olen, &ocap, yyjson_get_str(evalue),
                                              yyjson_get_len(evalue));
                        (void)append_text_buf(&obuf, &olen, &ocap, "\n", 1u);
                    }
                }
            }
            free(cell->outputs_text);
            cell->outputs_text = obuf ? obuf : dup_str("");
        }
    }

    loaded.active_cell = 0;
    loaded.next_exec_count = (max_exec < INT_MAX) ? (max_exec + 1) : INT_MAX;
    yyjson_doc_free(doc);
    wsap_notebook_free(nb);
    *nb = loaded;
    return true;
}

bool wsap_notebook_save(const wsap_notebook *nb, const char *path)
{
    if (!nb || !path)
        return false;
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc)
        return false;
    yyjson_mut_val *root = yyjson_mut_obj(mdoc);
    yyjson_mut_doc_set_root(mdoc, root);

    yyjson_mut_obj_add_int(mdoc, root, "nbformat", nb->nbformat ? nb->nbformat : 4);
    yyjson_mut_obj_add_int(mdoc, root, "nbformat_minor",
                           nb->nbformat_minor ? nb->nbformat_minor : 5);

    yyjson_mut_val *meta = yyjson_mut_obj(mdoc);
    yyjson_mut_val *ks = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_strcpy(mdoc, ks, "name", nb->kernel_name ? nb->kernel_name : "python3");
    yyjson_mut_obj_add_val(mdoc, meta, "kernelspec", ks);
    yyjson_mut_val *li = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_strcpy(mdoc, li, "name", nb->language ? nb->language : "python");
    yyjson_mut_obj_add_val(mdoc, meta, "language_info", li);
    yyjson_mut_obj_add_val(mdoc, root, "metadata", meta);

    yyjson_mut_val *cells = yyjson_mut_arr(mdoc);
    for (size_t i = 0; i < nb->cell_count; i++) {
        const wsap_notebook_cell *c = &nb->cells[i];
        yyjson_mut_val *co = yyjson_mut_obj(mdoc);
        yyjson_mut_obj_add_strcpy(mdoc, co, "cell_type",
                                  c->kind == WSAP_CELL_MARKDOWN ? "markdown" : "code");
        yyjson_mut_obj_add_val(mdoc, co, "metadata", yyjson_mut_obj(mdoc));
        yyjson_mut_obj_add_val(mdoc, co, "source",
                               split_text_to_json_lines(mdoc, c->source));
        if (c->kind == WSAP_CELL_CODE) {
            if (c->execution_count >= 0)
                yyjson_mut_obj_add_int(mdoc, co, "execution_count", c->execution_count);
            else
                yyjson_mut_obj_add_null(mdoc, co, "execution_count");
            yyjson_mut_val *outputs = yyjson_mut_arr(mdoc);
            if (c->outputs_text && c->outputs_text[0]) {
                yyjson_mut_val *out = yyjson_mut_obj(mdoc);
                yyjson_mut_obj_add_strcpy(mdoc, out, "output_type", "stream");
                yyjson_mut_obj_add_strcpy(mdoc, out, "name", "stdout");
                yyjson_mut_obj_add_val(mdoc, out, "text",
                                       split_text_to_json_lines(mdoc, c->outputs_text));
                yyjson_mut_arr_add_val(outputs, out);
            }
            yyjson_mut_obj_add_val(mdoc, co, "outputs", outputs);
        }
        yyjson_mut_arr_add_val(cells, co);
    }
    yyjson_mut_obj_add_val(mdoc, root, "cells", cells);

    bool ok = yyjson_mut_write_file(path, mdoc, YYJSON_WRITE_PRETTY, NULL, NULL);
    yyjson_mut_doc_free(mdoc);
    return ok;
}

bool wsap_notebook_add_cell(wsap_notebook *nb, wsap_cell_kind kind,
                            size_t index, const char *source)
{
    if (!nb)
        return false;
    if (nb->cell_count == nb->cell_cap) {
        size_t next_cap = nb->cell_cap ? nb->cell_cap * 2 : 8;
        wsap_notebook_cell *next = realloc(nb->cells, next_cap * sizeof(*next));
        if (!next)
            return false;
        nb->cells = next;
        nb->cell_cap = next_cap;
    }
    if (index > nb->cell_count)
        index = nb->cell_count;
    char *src = dup_str(source ? source : "");
    char *out = dup_str("");
    if (!src || !out) {
        free(src);
        free(out);
        return false;
    }
    if (index < nb->cell_count) {
        memmove(&nb->cells[index + 1], &nb->cells[index],
                (nb->cell_count - index) * sizeof(nb->cells[0]));
    }
    nb->cells[index].kind = kind;
    nb->cells[index].source = src;
    nb->cells[index].outputs_text = out;
    nb->cells[index].execution_count = -1;
    nb->cell_count++;
    nb->active_cell = index;
    return true;
}

bool wsap_notebook_delete_cell(wsap_notebook *nb, size_t index)
{
    if (!nb || index >= nb->cell_count)
        return false;
    free_cell(&nb->cells[index]);
    if (index + 1 < nb->cell_count) {
        memmove(&nb->cells[index], &nb->cells[index + 1],
                (nb->cell_count - index - 1) * sizeof(nb->cells[0]));
    }
    nb->cell_count--;
    if (nb->active_cell >= nb->cell_count)
        nb->active_cell = nb->cell_count ? nb->cell_count - 1 : 0;
    return true;
}

bool wsap_notebook_move_cell_up(wsap_notebook *nb, size_t index)
{
    if (!nb || index == 0 || index >= nb->cell_count)
        return false;
    wsap_notebook_cell tmp = nb->cells[index - 1];
    nb->cells[index - 1] = nb->cells[index];
    nb->cells[index] = tmp;
    nb->active_cell = index - 1;
    return true;
}

bool wsap_notebook_move_cell_down(wsap_notebook *nb, size_t index)
{
    if (!nb || index + 1 >= nb->cell_count)
        return false;
    wsap_notebook_cell tmp = nb->cells[index + 1];
    nb->cells[index + 1] = nb->cells[index];
    nb->cells[index] = tmp;
    nb->active_cell = index + 1;
    return true;
}

bool wsap_notebook_set_cell_source(wsap_notebook *nb, size_t index,
                                   const char *source)
{
    if (!nb || index >= nb->cell_count)
        return false;
    char *copy = dup_str(source ? source : "");
    if (!copy)
        return false;
    free(nb->cells[index].source);
    nb->cells[index].source = copy;
    return true;
}

void wsap_notebook_clear_outputs(wsap_notebook *nb)
{
    if (!nb)
        return;
    for (size_t i = 0; i < nb->cell_count; i++) {
        free(nb->cells[i].outputs_text);
        nb->cells[i].outputs_text = dup_str("");
        nb->cells[i].execution_count = -1;
    }
}

void wsap_notebook_set_command_mode(wsap_notebook *nb, bool command_mode)
{
    if (nb)
        nb->command_mode = command_mode;
}

static bool set_fd_nonblock(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    return flags >= 0 && fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

static bool kernel_refresh_alive(wsap_notebook_kernel *k)
{
    if (!k || k->pid <= 0) {
        if (k) k->running = false;
        return false;
    }
    int status = 0;
    pid_t wr = waitpid(k->pid, &status, WNOHANG);
    if (wr == 0) {
        k->running = true;
        return true;
    }
    if (wr == k->pid || (wr < 0 && errno == ECHILD)) {
        k->pid = -1;
        k->running = false;
        return false;
    }
    return k->running;
}

static void kernel_stop(wsap_notebook *nb)
{
    if (!nb || !nb->kernel)
        return;
    wsap_notebook_kernel *k = nb->kernel;
    nb->kernel = NULL;
    if (k->in_fd >= 0) {
        close(k->in_fd);
        k->in_fd = -1;
    }
    if (k->pid > 0 && kernel_refresh_alive(k)) {
        (void)kill(k->pid, SIGTERM);
        struct timespec ts = { 0, 10000000L }; /* 10 ms */
        for (int i = 0; i < 10; i++) {
            if (!kernel_refresh_alive(k))
                break;
            (void)nanosleep(&ts, NULL);
        }
        if (k->pid > 0 && kernel_refresh_alive(k)) {
            (void)kill(k->pid, SIGKILL);
            int status = 0;
            while (waitpid(k->pid, &status, 0) < 0 && errno == EINTR) {}
            k->pid = -1;
            k->running = false;
        }
    }
    if (k->out_fd >= 0) {
        close(k->out_fd);
        k->out_fd = -1;
    }
    free(k->interpreter);
    free(k->rx_buf);
    free(k);
}

static bool kernel_spawn(wsap_notebook *nb, const char *interp)
{
    if (!nb || !interp || !interp[0])
        return false;
    int in_pipe[2] = { -1, -1 };
    int out_pipe[2] = { -1, -1 };
    if (!wsap_ide_pipe_cloexec(in_pipe) || !wsap_ide_pipe_cloexec(out_pipe)) {
        if (in_pipe[0] >= 0) { close(in_pipe[0]); close(in_pipe[1]); }
        if (out_pipe[0] >= 0) { close(out_pipe[0]); close(out_pipe[1]); }
        return false;
    }
    wsap_notebook_kernel *k = calloc(1u, sizeof(*k));
    if (!k) {
        close(in_pipe[0]); close(in_pipe[1]);
        close(out_pipe[0]); close(out_pipe[1]);
        return false;
    }
    k->pid = -1;
    k->in_fd = -1;
    k->out_fd = -1;
    k->next_seq = 1u;
    k->interpreter = dup_str(interp);
    if (!k->interpreter) {
        free(k);
        close(in_pipe[0]); close(in_pipe[1]);
        close(out_pipe[0]); close(out_pipe[1]);
        return false;
    }

    pid_t pid = fork();
    if (pid < 0) {
        free(k->interpreter);
        free(k);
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
            !wsap_ide_dup2_retry(out_pipe[1], STDOUT_FILENO) ||
            !wsap_ide_dup2_retry(out_pipe[1], STDERR_FILENO)) {
            _exit(127);
        }
        close(in_pipe[0]);
        close(out_pipe[1]);
        char *argv[] = { (char *)interp, "-u", "-c", (char *)WSAP_NB_PYTHON_KERNEL, NULL };
        execvp(interp, argv);
        _exit(127);
    }

    close(in_pipe[0]);
    close(out_pipe[1]);
    (void)set_fd_nonblock(in_pipe[1]);
    (void)set_fd_nonblock(out_pipe[0]);
    k->pid = pid;
    k->in_fd = in_pipe[1];
    k->out_fd = out_pipe[0];
    k->running = true;
    nb->kernel = k;
    return true;
}

static bool kernel_rx_append(wsap_notebook_kernel *k, const char *data, size_t len)
{
    if (len == 0u)
        return true;
    if (len > WSAP_NB_MAX_RX_BYTES || k->rx_len > WSAP_NB_MAX_RX_BYTES - len)
        return false;
    size_t need = k->rx_len + len + 1u;
    if (need > k->rx_cap) {
        size_t next_cap = k->rx_cap ? k->rx_cap * 2u : 4096u;
        while (next_cap < need) {
            if (next_cap > (WSAP_NB_MAX_RX_BYTES + 1u) / 2u) {
                next_cap = need;
                break;
            }
            next_cap *= 2u;
        }
        char *next = realloc(k->rx_buf, next_cap);
        if (!next)
            return false;
        k->rx_buf = next;
        k->rx_cap = next_cap;
    }
    memcpy(k->rx_buf + k->rx_len, data, len);
    k->rx_len += len;
    k->rx_buf[k->rx_len] = '\0';
    return true;
}

static bool kernel_pop_frame(wsap_notebook_kernel *k, uint64_t want_id,
                             int *out_rc, char **out_text)
{
    size_t pfx_len = strlen(WSAP_NB_FRAME_PREFIX);
    while (k->rx_len > 0u) {
        char *nl = memchr(k->rx_buf, '\n', k->rx_len);
        if (!nl)
            return false;
        size_t line_len = (size_t)(nl - k->rx_buf);
        bool matched = false;
        if (line_len >= pfx_len &&
            memcmp(k->rx_buf, WSAP_NB_FRAME_PREFIX, pfx_len) == 0) {
            yyjson_doc *doc = yyjson_read(k->rx_buf + pfx_len, line_len - pfx_len, 0);
            if (doc) {
                yyjson_val *root = yyjson_doc_get_root(doc);
                yyjson_val *idv = yyjson_obj_get(root, "id");
                if (yyjson_is_uint(idv) && yyjson_get_uint(idv) == want_id) {
                    yyjson_val *rcv = yyjson_obj_get(root, "rc");
                    yyjson_val *outv = yyjson_obj_get(root, "output");
                    *out_rc = yyjson_is_int(rcv) ? (int)yyjson_get_int(rcv) : 0;
                    *out_text = dup_str(yyjson_is_str(outv) ? yyjson_get_str(outv) : "");
                    matched = true;
                }
                yyjson_doc_free(doc);
            }
        }
        size_t consumed = line_len + 1u;
        size_t rem = k->rx_len - consumed;
        if (rem > 0u)
            memmove(k->rx_buf, k->rx_buf + consumed, rem);
        k->rx_len = rem;
        if (k->rx_buf)
            k->rx_buf[rem] = '\0';
        if (matched)
            return true;
    }
    return false;
}

static int run_cell_persistent(wsap_notebook *nb, wsap_notebook_cell *cell,
                               const char *interp)
{
    if (nb->kernel) {
        if (!kernel_refresh_alive(nb->kernel) ||
            strcmp(nb->kernel->interpreter ? nb->kernel->interpreter : "", interp) != 0) {
            kernel_stop(nb);
        }
    }
    if (!nb->kernel && !kernel_spawn(nb, interp))
        return -1;
    wsap_notebook_kernel *k = nb->kernel;
    uint64_t req_id = k->next_seq++;

    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc)
        return -1;
    yyjson_mut_val *root = yyjson_mut_obj(mdoc);
    yyjson_mut_doc_set_root(mdoc, root);
    yyjson_mut_obj_add_uint(mdoc, root, "id", req_id);
    yyjson_mut_obj_add_strcpy(mdoc, root, "code", cell->source ? cell->source : "");
    size_t req_len = 0u;
    char *req_json = yyjson_mut_write(mdoc, 0, &req_len);
    yyjson_mut_doc_free(mdoc);
    if (!req_json)
        return -1;

    char *req_line = malloc(req_len + 2u);
    if (!req_line) {
        free(req_json);
        return -1;
    }
    memcpy(req_line, req_json, req_len);
    req_line[req_len] = '\n';
    req_line[req_len + 1u] = '\0';
    free(req_json);
    size_t send_len = req_len + 1u;
    size_t send_pos = 0u;

    int rc = -1;
    char *output = NULL;
    bool got_frame = false;
    bool eof = false;
    char tmp[4096];

    while (!got_frame && !eof) {
        struct pollfd pfds[2];
        nfds_t nfds = 0;
        int in_idx = -1, out_idx = -1;
        if (send_pos < send_len && k->in_fd >= 0) {
            in_idx = (int)nfds;
            pfds[nfds++] = (struct pollfd){ .fd = k->in_fd, .events = POLLOUT };
        }
        if (k->out_fd >= 0) {
            out_idx = (int)nfds;
            pfds[nfds++] = (struct pollfd){ .fd = k->out_fd, .events = POLLIN };
        }
        if (nfds == 0)
            break;
        int pr = poll(pfds, nfds, 100);
        if (pr < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (in_idx >= 0 && (pfds[in_idx].revents & (POLLOUT | POLLERR | POLLHUP))) {
            ssize_t nw = write(k->in_fd, req_line + send_pos, send_len - send_pos);
            if (nw > 0) {
                send_pos += (size_t)nw;
            } else if (nw < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                eof = true;
                break;
            }
        }
        if (out_idx >= 0 && (pfds[out_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
            for (;;) {
                ssize_t nr = read(k->out_fd, tmp, sizeof(tmp));
                if (nr > 0) {
                    if (!kernel_rx_append(k, tmp, (size_t)nr)) {
                        eof = true;
                        break;
                    }
                    if (kernel_pop_frame(k, req_id, &rc, &output)) {
                        got_frame = true;
                        break;
                    }
                } else if (nr == 0) {
                    eof = true;
                    break;
                } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    break;
                } else if (errno != EINTR) {
                    eof = true;
                    break;
                }
            }
        }
        if (!got_frame && !eof && !kernel_refresh_alive(k)) {
            /* Drain any buffered frame emitted just before exit. */
            if (k->out_fd >= 0) {
                for (;;) {
                    ssize_t nr = read(k->out_fd, tmp, sizeof(tmp));
                    if (nr > 0) {
                        (void)kernel_rx_append(k, tmp, (size_t)nr);
                        if (kernel_pop_frame(k, req_id, &rc, &output)) {
                            got_frame = true;
                            break;
                        }
                    } else {
                        break;
                    }
                }
            }
            eof = true;
        }
    }
    free(req_line);

    if (!got_frame) {
        kernel_stop(nb);
        free(cell->outputs_text);
        cell->outputs_text = dup_str("Kernel exited unexpectedly\n");
        cell->execution_count = next_exec_count_step(nb);
        return -1;
    }

    free(cell->outputs_text);
    cell->outputs_text = output ? output : dup_str("");
    cell->execution_count = next_exec_count_step(nb);
    return rc;
}

static int run_cell_oneshot(wsap_notebook *nb, wsap_notebook_cell *cell,
                            const char *interp, const char *flag)
{
    int in_pipe[2] = { -1, -1 };
    int out_pipe[2] = { -1, -1 };
    if (!wsap_ide_pipe_cloexec(in_pipe) || !wsap_ide_pipe_cloexec(out_pipe)) {
        if (in_pipe[0] >= 0) { close(in_pipe[0]); close(in_pipe[1]); }
        if (out_pipe[0] >= 0) { close(out_pipe[0]); close(out_pipe[1]); }
        return -1;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(in_pipe[0]); close(in_pipe[1]);
        close(out_pipe[0]); close(out_pipe[1]);
        return -1;
    }
    if (pid == 0) {
        close(in_pipe[1]);
        close(out_pipe[0]);
        if (!wsap_ide_move_fd_above_stdio(&in_pipe[0]) ||
            !wsap_ide_move_fd_above_stdio(&out_pipe[1]) ||
            !wsap_ide_dup2_retry(in_pipe[0], STDIN_FILENO) ||
            !wsap_ide_dup2_retry(out_pipe[1], STDOUT_FILENO) ||
            !wsap_ide_dup2_retry(out_pipe[1], STDERR_FILENO)) {
            _exit(127);
        }
        close(in_pipe[0]);
        close(out_pipe[1]);
        char *argv[] = { (char *)interp, (char *)flag, NULL };
        execvp(interp, argv);
        _exit(127);
    }

    close(in_pipe[0]);
    close(out_pipe[1]);
    (void)set_fd_nonblock(in_pipe[1]);
    (void)set_fd_nonblock(out_pipe[0]);

    const char *src = cell->source ? cell->source : "";
    size_t slen = strlen(src);
    size_t spos = 0;
    bool in_open = (slen > 0);
    if (!in_open)
        close(in_pipe[1]);

    char *out_buf = NULL;
    size_t out_len = 0;
    size_t out_cap = 0;
    bool out_open = true;
    char tmp[4096];

    while (in_open || out_open) {
        struct pollfd pfds[2];
        nfds_t nfds = 0;
        int in_idx = -1, out_idx = -1;
        if (in_open) {
            in_idx = (int)nfds;
            pfds[nfds++] = (struct pollfd){ .fd = in_pipe[1], .events = POLLOUT };
        }
        if (out_open) {
            out_idx = (int)nfds;
            pfds[nfds++] = (struct pollfd){ .fd = out_pipe[0], .events = POLLIN };
        }
        if (poll(pfds, nfds, -1) < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (in_open && in_idx >= 0 && (pfds[in_idx].revents & (POLLOUT | POLLERR | POLLHUP))) {
            ssize_t nw = write(in_pipe[1], src + spos, slen - spos);
            if (nw > 0) {
                spos += (size_t)nw;
                if (spos >= slen) {
                    close(in_pipe[1]);
                    in_open = false;
                }
            } else if (nw < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) {
                close(in_pipe[1]);
                in_open = false;
            }
        }
        if (out_open && out_idx >= 0 && (pfds[out_idx].revents & (POLLIN | POLLHUP | POLLERR))) {
            for (;;) {
                ssize_t nr = read(out_pipe[0], tmp, sizeof(tmp));
                if (nr > 0) {
                    if (!append_text_buf(&out_buf, &out_len, &out_cap, tmp, (size_t)nr)) {
                        close(out_pipe[0]);
                        out_open = false;
                        break;
                    }
                } else if (nr == 0) {
                    close(out_pipe[0]);
                    out_open = false;
                    break;
                } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                    break;
                } else if (errno != EINTR) {
                    close(out_pipe[0]);
                    out_open = false;
                    break;
                }
            }
        }
    }
    if (in_open) close(in_pipe[1]);
    if (out_open) close(out_pipe[0]);

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    free(cell->outputs_text);
    cell->outputs_text = out_buf ? out_buf : dup_str("");
    cell->execution_count = next_exec_count_step(nb);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

bool wsap_notebook_kernel_interrupt(struct wsap_notebook *nb)
{
    if (!nb || !nb->kernel)
        return false;
    if (!kernel_refresh_alive(nb->kernel)) {
        kernel_stop(nb);
        return false;
    }
    return kill(nb->kernel->pid, SIGINT) == 0;
}

bool wsap_notebook_kernel_restart(struct wsap_notebook *nb)
{
    if (!nb)
        return false;
    char *interp = NULL;
    if (nb->kernel && nb->kernel->interpreter && nb->kernel->interpreter[0]) {
        interp = dup_str(nb->kernel->interpreter);
    } else if (!nb->language || strcmp(nb->language, "python") == 0) {
        interp = dup_str("python3");
    }
    kernel_stop(nb);
    if (!interp)
        return false;
    bool ok = kernel_spawn(nb, interp);
    free(interp);
    return ok;
}

bool wsap_notebook_kernel_running(const struct wsap_notebook *nb)
{
    return nb && nb->kernel && nb->kernel->running &&
           nb->kernel->pid > 0 && kill(nb->kernel->pid, 0) == 0;
}

int wsap_notebook_run_cell(wsap_notebook *nb, size_t index,
                           const char *interpreter)
{
    if (!nb || index >= nb->cell_count)
        return -1;
    wsap_notebook_cell *cell = &nb->cells[index];
    if (cell->kind != WSAP_CELL_CODE)
        return -1;

    const char *interp = interpreter;
    const char *flag = "-s";
    bool is_python = false;
    if (!interp || !interp[0]) {
        if (nb->language && (strcmp(nb->language, "sh") == 0 ||
                             strcmp(nb->language, "bash") == 0 ||
                             strcmp(nb->language, "shell") == 0)) {
            interp = "/bin/sh";
            flag = "-s";
        } else {
            interp = "python3";
            is_python = true;
        }
    } else if (strstr(interp, "python")) {
        is_python = true;
    }

    if (is_python)
        return run_cell_persistent(nb, cell, interp);
    return run_cell_oneshot(nb, cell, interp, flag);
}
