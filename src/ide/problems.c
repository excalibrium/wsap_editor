#include "ide/problems.h"
#include "editor/file.h"

#include <stdlib.h>
#include <string.h>

struct report_data {
    struct editor_file_state state;
    uint64_t batch;
    size_t count;
    wsap_lsp_diagnostic items[];
};

struct wsap_problem_entry {
    struct wsap_problem_entry *next, *prev, *chain;
    struct report_data *current, *pending;
    uint64_t provider;
    size_t hash;
    bool open, deferred;
    char path[];
};

enum editor_severity wsap_problem_severity(int severity)
{
    switch (severity) {
    case 2: return EDITOR_SEVERITY_WARNING;
    case 3: return EDITOR_SEVERITY_INFO;
    case 4: return EDITOR_SEVERITY_HINT;
    default: return EDITOR_SEVERITY_ERROR;
    }
}

static int compare_items(const void *a, const void *b)
{
    const wsap_lsp_diagnostic *x = a, *y = b;
    const uint32_t left[] = {x->range.start.line, x->range.start.character,
                             x->range.end.line, x->range.end.character};
    const uint32_t right[] = {y->range.start.line, y->range.start.character,
                              y->range.end.line, y->range.end.character};
    for (size_t i = 0; i < 4; ++i)
        if (left[i] != right[i]) return left[i] < right[i] ? -1 : 1;
    if (x->severity != y->severity) return x->severity < y->severity ? -1 : 1;
    const char *xs[] = {x->source, x->code, x->message, x->code_url};
    const char *ys[] = {y->source, y->code, y->message, y->code_url};
    for (size_t i = 0; i < 4; ++i) {
        int cmp = strcmp(xs[i] ? xs[i] : "", ys[i] ? ys[i] : "");
        if (cmp) return cmp;
    }
    return 0;
}

static char *append_string(char **tail, const char *s)
{
    if (!s) return NULL;
    char *out = *tail;
    size_t len = strlen(s) + 1;
    memcpy(out, s, len);
    *tail += len;
    return out;
}

static struct report_data *copy_report(const struct editor_file_state *state, uint64_t batch,
                                        const char *source, const wsap_lsp_diagnostic *items,
                                        size_t count)
{
    if (count > (SIZE_MAX - sizeof(struct report_data)) / sizeof(*items)) return NULL;
    size_t bytes = sizeof(struct report_data) + count * sizeof(*items);
    for (size_t i = 0; i < count; ++i) {
        const wsap_lsp_diagnostic *d = &items[i];
        const char *strings[] = {d->source && *d->source ? d->source : source,
                                 d->code, d->code_url, d->message};
        for (size_t j = 0; j < 4; ++j) {
            if (!strings[j]) continue;
            size_t n = strlen(strings[j]) + 1;
            if (n > SIZE_MAX - bytes) return NULL;
            bytes += n;
        }
    }
    struct report_data *data = malloc(bytes);
    if (!data) return NULL;
    data->batch = batch;
    data->state = *state;
    char *tail = (char *)(data->items + count);
    for (size_t i = 0; i < count; ++i) {
        const wsap_lsp_diagnostic *d = &items[i];
        data->items[i] = (wsap_lsp_diagnostic){
            .range = d->range, .severity = d->severity,
            .source = append_string(&tail, d->source && *d->source ? d->source : source),
            .code = append_string(&tail, d->code),
            .code_url = append_string(&tail, d->code_url),
            .message = append_string(&tail, d->message),
        };
    }
    if (count > 1) qsort(data->items, count, sizeof(*items), compare_items);
    size_t kept = 0;
    for (size_t i = 0; i < count; ++i) {
        if (kept && !compare_items(&data->items[kept - 1], &data->items[i])) continue;
        data->items[kept++] = data->items[i];
    }
    data->count = kept;
    return data;
}

static size_t path_hash(const char *path)
{
    uint32_t hash = 2166136261u;
    while (*path) hash = (hash ^ (unsigned char)*path++) * 16777619u;
    return hash;
}

static void link_entry(struct wsap_problems *p, struct wsap_problem_entry *entry)
{
    size_t slot = entry->hash % p->capacity;
    entry->chain = p->buckets[slot];
    p->buckets[slot] = entry;
}

static struct wsap_problem_entry *insert_entry(struct wsap_problems *p, const char *path,
                                                size_t hash, uint64_t provider)
{
    if (p->size == p->capacity) {
        size_t cap = p->capacity ? 2 * p->capacity : 16;
        struct wsap_problem_entry **buckets = calloc(cap, sizeof(*buckets));
        if (!buckets) return NULL;
        free(p->buckets);
        p->capacity = cap;
        p->buckets = buckets;
        for (struct wsap_problem_entry *e = p->first; e; e = e->next) link_entry(p, e);
    }
    size_t n = strlen(path) + 1;
    struct wsap_problem_entry *e = calloc(1, sizeof(*e) + n);
    if (!e) return NULL;
    memcpy(e->path, path, n);
    e->provider = provider;
    e->hash = hash;
    e->prev = p->last;
    if (p->last) p->last->next = e;
    else p->first = e;
    p->last = e;
    p->size++;
    link_entry(p, e);
    return e;
}

static void count_report(struct wsap_problems *p, const struct wsap_problem_entry *e, bool add)
{
    if (e->open || !e->current) return;
    for (size_t i = 0; i < e->current->count; ++i) {
        size_t *n = &p->counts[wsap_problem_severity(e->current->items[i].severity)];
        if (add) ++*n;
        else --*n;
    }
}

static bool set_visibility(struct wsap_problems *p, struct wsap_problem_entry *e, bool open)
{
    if (e->open == open) return false;
    if (open) count_report(p, e, false);
    e->open = open;
    if (!open) count_report(p, e, true);
    return e->current != NULL;
}

static void remove_entry(struct wsap_problems *p, struct wsap_problem_entry *e)
{
    struct wsap_problem_entry **slot = &p->buckets[e->hash % p->capacity];
    while (*slot != e) slot = &(*slot)->chain;
    *slot = e->chain;
    if (e->prev) e->prev->next = e->next;
    else p->first = e->next;
    if (e->next) e->next->prev = e->prev;
    else p->last = e->prev;
    p->size--;
    if (e->deferred) p->pending--;
    count_report(p, e, false);
    free(e->current);
    free(e->pending);
    free(e);
}

static bool replace_report(struct wsap_problems *p, struct wsap_problem_entry *e,
                           struct report_data *report, bool paused)
{
    if (!report && (!e->current || !paused)) {
        bool visible = e->current && !e->open;
        remove_entry(p, e);
        return visible;
    }
    if (e->deferred) {
        p->pending--;
        free(e->pending);
        e->pending = NULL;
    }
    e->deferred = paused;
    if (paused) {
        e->pending = report;
        p->pending++;
        return false;
    }
    count_report(p, e, false);
    free(e->current);
    e->current = report;
    count_report(p, e, true);
    return !e->open;
}

bool wsap_problems_publish(struct wsap_problems *p, const char *path, uint64_t provider,
                            const char *source, const wsap_lsp_diagnostic *items, size_t count,
                            bool open, bool paused, uint64_t batch)
{
    if (!path || !provider || (count && !items)) return false;
    size_t hash = path_hash(path);
    struct wsap_problem_entry *e = p->size ? p->buckets[hash % p->capacity] : NULL;
    while (e && (e->provider != provider || strcmp(path, e->path))) e = e->chain;
    struct editor_file_state state;
    if (!count || !editor_file_state_get(path, &state))
        return e && replace_report(p, e, NULL, paused);
    struct report_data *copy = copy_report(&state, batch, source, items, count);
    if (!copy) return false;
    if (!e) e = insert_entry(p, path, hash, provider);
    if (!e) {
        free(copy);
        return false;
    }
    bool changed = set_visibility(p, e, open);
    return replace_report(p, e, copy, paused) || changed;
}

static bool visit_entry(const struct wsap_problem_entry *e, bool pending,
                        wsap_problem_visitor visit, void *data)
{
    const struct report_data *items = pending ? e->pending : e->current;
    struct wsap_problem_report report = {
        .provider = e->provider, .path = e->path, .pending = pending,
        .count = items ? items->count : 0, .items = items ? items->items : NULL,
    };
    return visit(&report, data);
}

void wsap_problems_visit(const struct wsap_problems *p, wsap_problem_visitor visit, void *data)
{
    for (const struct wsap_problem_entry *e = p->first; e; e = e->next)
        if (!e->open && e->current && !visit_entry(e, false, visit, data)) break;
}

bool wsap_problems_set_open(struct wsap_problems *p, const char *path, bool open,
                            wsap_problem_visitor visit, void *data)
{
    if (!p->size || !path) return false;
    bool changed = false;
    for (struct wsap_problem_entry *e = p->buckets[path_hash(path) % p->capacity], *next; e; e = next) {
        next = e->chain;
        if (strcmp(e->path, path)) continue;
        if (e->current && editor_file_check(&e->current->state, path) != EDITOR_FILE_UNCHANGED) {
            changed |= !e->open;
            remove_entry(p, e);
            continue;
        }
        changed |= set_visibility(p, e, open);
        if (open && visit) {
            if (e->current && !visit_entry(e, false, visit, data)) break;
            if (e->deferred && !visit_entry(e, true, visit, data)) break;
        }
    }
    return changed;
}

void wsap_problems_resume(struct wsap_problems *p)
{
    if (!p->pending) return;
    for (struct wsap_problem_entry *e = p->first, *next; e; e = next) {
        next = e->next;
        if (!e->deferred) continue;
        struct report_data *pending = e->pending;
        e->pending = NULL;
        if (pending && editor_file_check(&pending->state, e->path) != EDITOR_FILE_UNCHANGED) {
            free(pending);
            pending = NULL;
        }
        replace_report(p, e, pending, false);
    }
}

bool wsap_problems_finish(struct wsap_problems *p, uint64_t provider, uint64_t batch, bool paused)
{
    bool changed = false;
    for (struct wsap_problem_entry *e = p->first, *next; e; e = next) {
        next = e->next;
        if (provider != e->provider) continue;
        const struct report_data *latest = e->deferred ? e->pending : e->current;
        if (batch && (!latest || !latest->batch || latest->batch == batch)) continue;
        changed |= replace_report(p, e, NULL, batch && paused);
    }
    return changed;
}

bool wsap_problems_recheck(struct wsap_problems *p, const char *path)
{
    size_t len = path ? strlen(path) : 0;
    bool changed = false;
    for (struct wsap_problem_entry *e = p->first, *next; e; e = next) {
        next = e->next;
        if (len && (strncmp(e->path, path, len) || (path[len - 1] != '/' && e->path[len] && e->path[len] != '/'))) continue;
        const struct report_data *latest = e->pending ? e->pending : e->current;
        if (latest && editor_file_check(&latest->state, e->path) == EDITOR_FILE_UNCHANGED) continue;
        changed |= e->current && !e->open;
        remove_entry(p, e);
    }
    return changed;
}

void wsap_problems_clear(struct wsap_problems *p)
{
    while (p->first) remove_entry(p, p->first);
    free(p->buckets);
    *p = (struct wsap_problems){0};
}
