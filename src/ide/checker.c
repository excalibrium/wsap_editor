#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE

#include "ide/checker.h"
#include "ide/project.h"
#include "editor/file.h"
#include "platform/process.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>

enum { OUTPUT_LIMIT = 8 * 1024 * 1024, ROW_LIMIT = 65536, CHUNK = 16384 };

struct finding {
    const char *path;
    wsap_lsp_diagnostic item;
};

struct wsap_checker {
    struct wsap_process child;
    char *cwd, *label, *output;
    char error[192];
    size_t bytes, capacity;
    int64_t started_ns;
    struct finding *rows;
    size_t count;
    wsap_lsp_diagnostic *report;
};

static bool launch(struct wsap_checker *check, const wsap_task *task)
{
    char **argv = calloc(task->arg_count + 2, sizeof(*argv));
    char **env = calloc(task->env_count + 1, sizeof(*env));
    bool ok = false;
    if (!argv || !env) goto done;
    argv[0] = task->command;
    for (size_t i = 0; i < task->arg_count; ++i) argv[i + 1] = task->args[i];
    for (size_t i = 0; i < task->env_count; ++i) {
        const wsap_task_env *pair = &task->env[i];
        if (!pair->key[0] || strchr(pair->key, '=')) goto done;
        size_t n = strlen(pair->key) + strlen(pair->value) + 2;
        env[i] = malloc(n);
        if (!env[i]) goto done;
        snprintf(env[i], n, "%s=%s", pair->key, pair->value);
    }
    ok = wsap_process_start(&check->child, &(struct wsap_spawn){
        .argv = argv, .env = (const char *const *)env, .env_count = task->env_count,
        .cwd = check->cwd, .output = true, .errors = WSAP_MERGE,
    });
done:
    if (env) for (size_t i = 0; i < task->env_count; ++i) free(env[i]);
    free(env);
    free(argv);
    return ok;
}

struct wsap_checker *wsap_checker_start(const wsap_task *task, const char *root)
{
    if (!task || !task->command || !*task->command || !root || !*root) return NULL;
    struct wsap_checker *check = calloc(1, sizeof(*check));
    if (!check) return NULL;
    struct timespec start;
    if (timespec_get(&start, TIME_UTC) == TIME_UTC)
        check->started_ns = (int64_t)start.tv_sec * INT64_C(1000000000) + start.tv_nsec;
    check->cwd = wsap_project_resolve_path(root, task->cwd);
    check->label = strdup(task->label ? task->label : task->command);
    if (check->cwd && check->label && launch(check, task)) return check;
    free(check->cwd);
    free(check->label);
    free(check);
    return NULL;
}

int wsap_checker_fd(const struct wsap_checker *check)
{
    return check ? wsap_pipe_fd(check->child.out) : -1;
}

static bool coordinate(char **p, uint32_t *out)
{
    uint32_t n = 0;
    while (**p >= '0' && **p <= '9') {
        unsigned digit = (unsigned)(**p - '0');
        if (n > (UINT32_MAX - digit) / 10) return false;
        n = n * 10 + digit;
        ++*p;
    }
    if (!n || **p != ':') return false;
    *out = n - 1;
    ++*p;
    return true;
}

static char *spaces(char *s)
{
    while (*s == ' ' || *s == '\t') ++s;
    return s;
}

static bool parse_line(char *line, struct finding *row)
{
    /* A drive prefix and a colon in a Unix filename can precede the location. */
    for (char *sep = strchr(line, ':'); sep; sep = strchr(sep + 1, ':')) {
        char *p = sep + 1;
        wsap_lsp_position pos = {0};
        if (sep == line || !coordinate(&p, &pos.line)) continue;
        if (*p >= '0' && *p <= '9' && !coordinate(&p, &pos.character)) continue;
        p = spaces(p);
        static const struct { const char *name; int severity; } levels[] = {
            {"error", 1}, {"warning", 2}, {"note", 3}, {"info", 3}, {"hint", 4}, {"fatal error", 1},
        };
        int severity = 0;
        for (size_t i = 0; i < sizeof(levels) / sizeof(levels[0]); ++i) {
            size_t n = strlen(levels[i].name);
            if (strncmp(p, levels[i].name, n)) continue;
            severity = levels[i].severity;
            p += n;
            break;
        }
        if (!severity || (*p != ':' && *p != '[' && *p != ' ')) continue;
        const char *code = NULL;
        if (*p == '[') {
            char *end = strchr(p + 1, ']');
            if (!end || end == p + 1) return false;
            code = p + 1;
            *end = '\0';
            p = end + 1;
        }
        p = spaces(p + (*p == ':'));
        if (!*p) return false;
        *sep = '\0';
        row->path = line;
        row->item = (wsap_lsp_diagnostic){
            .range = {pos, pos}, .severity = severity, .message = p, .code = code,
        };
        ++row->item.range.end.character;
        return true;
    }
    return false;
}

static int compare_paths(const void *a, const void *b)
{
    return strcmp(((const struct finding *)a)->path, ((const struct finding *)b)->path);
}

static int fail(struct wsap_checker *check, const char *reason)
{
    snprintf(check->error, sizeof(check->error), "%s", reason);
    return -1;
}

static int parse_output(struct wsap_checker *check)
{
    if (check->child.signal_number || check->child.code < 0)
        return fail(check, "Checker terminated unexpectedly");
    if (memchr(check->output, '\0', check->bytes))
        return fail(check, "Checker returned binary output");
    check->output[check->bytes] = '\0';
    size_t cap = 0;
    for (char *line = check->output, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = '\0';
        size_t n = strlen(line);
        if (n && line[n - 1] == '\r') line[n - 1] = '\0';
        struct finding row;
        if (!parse_line(line, &row)) continue;
        if (check->count == ROW_LIMIT) return fail(check, "Checker returned too many diagnostics");
        if (cap == check->count) {
            cap = cap ? cap * 2 : 16;
            struct finding *items = realloc(check->rows, cap * sizeof(*items));
            if (!items) return fail(check, "Insufficient memory for diagnostics");
            check->rows = items;
        }
        row.item.source = check->label;
        check->rows[check->count++] = row;
    }
    /* A type checker normally exits nonzero on findings. An invocation error
     * with no locations must not erase the last successful report. */
    if (!check->count) {
        if (!check->child.code) return 1;
        snprintf(check->error, sizeof(check->error), "Checker exited with %d. %.148s",
                 check->child.code, check->output);
        return -1;
    }
    qsort(check->rows, check->count, sizeof(*check->rows), compare_paths);
    size_t largest = 1, group = 1;
    for (size_t i = 1; i < check->count; ++i) {
        group = !compare_paths(&check->rows[i - 1], &check->rows[i]) ? group + 1 : 1;
        if (group > largest) largest = group;
    }
    check->report = malloc(largest * sizeof(*check->report));
    return check->report ? 1 : fail(check, "Insufficient memory for diagnostics");
}

int wsap_checker_poll(struct wsap_checker *check)
{
    for (int i = 0; i < 4 && check->child.out != WSAP_NO_PIPE; ++i) {
        if (check->capacity == check->bytes) {
            if (check->bytes == OUTPUT_LIMIT) return fail(check, "Checker output reached 8 MiB");
            size_t cap = check->capacity ? check->capacity * 2 : CHUNK;
            char *output = realloc(check->output, cap + 1);
            if (!output) return fail(check, "Insufficient memory for checker output");
            check->output = output;
            check->capacity = cap;
        }
        size_t space = check->capacity - check->bytes;
        ssize_t n = wsap_pipe_read(check->child.out, check->output + check->bytes,
                                   space < CHUNK ? space : CHUNK);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) return 0;
            return fail(check, "Could not read checker output");
        }
        if (!n) wsap_pipe_close(&check->child.out);
        check->bytes += (size_t)n;
    }
    if (check->child.out != WSAP_NO_PIPE || !wsap_process_wait(&check->child, 0)) return 0;
    return parse_output(check);
}

const char *wsap_checker_message(const struct wsap_checker *check)
{
    return check->error[0] ? check->error : check->label;
}

void wsap_checker_visit(struct wsap_checker *check, wsap_problem_visitor visit, void *data)
{
    for (size_t i = 0; i < check->count;) {
        const char *path = check->rows[i].path;
        size_t n = 0;
        do {
            check->report[n++] = check->rows[i++].item;
        } while (i < check->count && !strcmp(check->rows[i].path, path));
        char *joined = wsap_project_resolve_path(check->cwd, path);
        char *resolved = joined ? realpath(joined, NULL) : NULL;
        free(joined);
        if (!resolved) continue;
        /* A tool reads from disk at an unknown point during the run. */
        struct editor_file_state state;
        if (!editor_file_state_get(resolved, &state) || !state.present ||
            (check->started_ns && state.mtime_ns > check->started_ns)) {
            free(resolved);
            continue;
        }
        bool more = visit(&(struct wsap_problem_report){
            .path = resolved, .items = check->report, .count = n,
        }, data);
        free(resolved);
        if (!more) break;
    }
}

void wsap_checker_free(struct wsap_checker *check)
{
    if (!check) return;
    wsap_process_stop(&check->child, 0);
    free(check->cwd);
    free(check->label);
    free(check->output);
    free(check->rows);
    free(check->report);
    free(check);
}
