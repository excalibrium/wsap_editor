#define _POSIX_C_SOURCE 200809L

#include "ui/git/history.h"
#include "ui/panels.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

typedef struct history_entry {
    char hash[41];
    wsap_git_shortstat totals;
} history_entry;

/* History and the graph share the latest batch. The worker owns its repository
 * and publishes a growing prefix of immutable entries. Only the UI reads or
 * writes applied. Neither widgets nor tabs are retained across a refresh. */
struct wsap_history_job {
    char *root;
    size_t count, applied;
    atomic_size_t ready;
    atomic_uint refs;
    history_entry entries[];
};

/* The worker owns its repository. The UI reads results only after ready
 * and may drop its reference on any scope change without joining the worker. */
struct wsap_history_list {
    char *root, *path;
    char head[65];
    wsap_git_commit_info *rows;
    size_t count;
    wsap_git_err error;
    atomic_uint refs;
    atomic_bool ready;
    bool applied;
};

static void release_list(struct wsap_history_list *list)
{
    if (!list || atomic_fetch_sub(&list->refs, 1u) != 1u) return;
    wsap_git_commits_free(list->rows, list->count);
    free(list->root);
    free(list->path);
    free(list);
}

static bool list_cancelled(void *data)
{
    struct wsap_history_list *list = data;
    return atomic_load(&list->refs) == 1u;
}

static void *list_worker(void *data)
{
    struct wsap_history_list *list = data;
    wsap_git *repo = NULL;
    list->error = wsap_git_open(list->root, &repo);
    if (list->error == WSAP_GIT_OK) {
        wsap_git_history_query query = {
            .head = list->head, .path = list->path, .cancelled = list_cancelled, .data = list,
        };
        list->error = wsap_git_read_history(repo, &query, WSAP_GRAPH_COMMIT_LIMIT,
                                            &list->rows, &list->count);
        wsap_git_close(repo);
    }
    wsap_git_shutdown();
    atomic_store(&list->ready, true);
    release_list(list);
    return NULL;
}

static bool same_head(const struct wsap_history_list *list, const char *root, const char *head)
{
    return list && root && !strcmp(root, list->root) && !strcmp(head, list->head);
}

bool wsap_history_list_current(const wsap_ide *ide)
{
    const struct wsap_history_list *list = ide ? ide->history_list : NULL;
    char head[65];
    return list && (!atomic_load(&list->ready) || list->error == WSAP_GIT_OK) &&
           wsap_git_head_id(ide->git, head) && same_head(list, wsap_git_workdir(ide->git), head);
}

wsap_history_state wsap_history_list_request(wsap_ide *ide, const char *path,
                                             const wsap_git_commit_info **rows, size_t *count)
{
    *rows = NULL;
    *count = 0;
    const char *root = wsap_git_workdir(ide->git);
    if (!root) return WSAP_HISTORY_ERROR;
    char head[65] = {0};
    struct wsap_history_list *list = ide->history_list;
    bool has_head = wsap_git_head_id(ide->git, head);
    if (has_head && same_head(list, root, head) &&
        !strcmp(path ? path : "", list->path ? list->path : "")) {
        if (!atomic_load(&list->ready)) return WSAP_HISTORY_LOADING;
        list->applied = true;
        if (list->error == WSAP_GIT_OK) {
            wsap_history_request(ide, list->rows, list->count);
            *rows = list->rows;
            *count = list->count;
            return WSAP_HISTORY_READY;
        }
        /* A later refresh can retry a transient read failure. */
        release_list(list);
        ide->history_list = NULL;
        return WSAP_HISTORY_ERROR;
    }
    release_list(list);
    ide->history_list = NULL;
    if (!has_head) return WSAP_HISTORY_READY;
    list = calloc(1, sizeof(*list));
    if (!list) return WSAP_HISTORY_ERROR;
    atomic_init(&list->refs, 1u);
    atomic_init(&list->ready, false);
    list->root = strdup(root);
    if (path) list->path = strdup(path);
    strcpy(list->head, head);
    if (!list->root || (path && !list->path) || wsap_git_init() != WSAP_GIT_OK) {
        release_list(list);
        return WSAP_HISTORY_ERROR;
    }
    pthread_t thread;
    atomic_store(&list->refs, 2u);
    if (pthread_create(&thread, NULL, list_worker, list)) {
        wsap_git_shutdown();
        atomic_store(&list->refs, 1u);
        release_list(list);
        return WSAP_HISTORY_ERROR;
    }
    pthread_detach(thread);
    ide->history_list = list;
    return WSAP_HISTORY_LOADING;
}

static void history_release(struct wsap_history_job *job)
{
    if (!job || atomic_fetch_sub(&job->refs, 1u) != 1u) return;
    free(job->root);
    free(job);
}

void wsap_history_clear(wsap_ide *ide)
{
    if (!ide) return;
    release_list(ide->history_list);
    ide->history_list = NULL;
    history_release(ide->history_job);
    ide->history_job = NULL;
}

static void *history_worker(void *data)
{
    struct wsap_history_job *job = data;
    wsap_git *repo = NULL;
    if (wsap_git_open(job->root, &repo) == WSAP_GIT_OK) {
        for (size_t i = 0; i < job->count && atomic_load(&job->refs) > 1u; ++i) {
            history_entry *e = &job->entries[i];
            if (!e->totals.available) wsap_git_commit_shortstat(repo, e->hash, &e->totals);
            atomic_store(&job->ready, i + 1);
        }
        wsap_git_close(repo);
    } else {
        atomic_store(&job->ready, job->count);
    }
    wsap_git_shutdown();
    history_release(job);
    return NULL;
}

void wsap_history_request(wsap_ide *ide, wsap_git_commit_info *commits, size_t count)
{
    if (!ide) return;
    const char *root = wsap_git_workdir(ide->git);
    if (!root || !count || !commits || count > WSAP_GRAPH_COMMIT_LIMIT) return;
    struct wsap_history_job *old = ide->history_job;
    bool same_repo = old && !strcmp(root, old->root);
    bool reuse = same_repo && old->count >= count;
    size_t ready = same_repo ? atomic_load(&old->ready) : 0;
    for (size_t i = 0; i < count; ++i) {
        if (!same_repo) break;
        size_t j = 0;
        while (j < old->count && strcmp(old->entries[j].hash, commits[i].hash)) ++j;
        if (j == old->count) reuse = false;
        if (j < ready) commits[i].shortstat = old->entries[j].totals;
    }
    if (reuse) return;
    /* A new HEAD can refresh the short History list while a longer graph
     * is still visible. Keep its unpublished rows, bounded to one graph. */
    size_t pending = same_repo ? old->count - old->applied : 0;
    if (pending > WSAP_GRAPH_COMMIT_LIMIT) pending = WSAP_GRAPH_COMMIT_LIMIT;
    size_t cap = count + pending;
    struct wsap_history_job *job = calloc(1, sizeof(*job) + cap * sizeof(history_entry));
    if (!job) return;
    job->root = strdup(root);
    if (!job->root || wsap_git_init() != WSAP_GIT_OK) {
        free(job->root);
        free(job);
        return;
    }
    job->count = count;
    atomic_init(&job->ready, 0);
    atomic_init(&job->refs, 2u);
    for (size_t i = 0; i < count; ++i) {
        memcpy(job->entries[i].hash, commits[i].hash, sizeof(job->entries[i].hash));
        job->entries[i].totals = commits[i].shortstat;
    }
    if (pending) {
        for (size_t i = old->applied; i < old->count && job->count < cap; ++i) {
            const history_entry *prev = &old->entries[i];
            size_t j = 0;
            while (j < count && strcmp(prev->hash, commits[j].hash)) ++j;
            if (j < count) continue;
            history_entry *dest = &job->entries[job->count++];
            memcpy(dest->hash, prev->hash, sizeof(dest->hash));
            if (i < ready) dest->totals = prev->totals;
        }
    }
    pthread_t thread;
    if (pthread_create(&thread, NULL, history_worker, job)) {
        wsap_git_shutdown();
        free(job->root);
        free(job);
        return;
    }
    pthread_detach(thread);
    ide->history_job = job;
    history_release(old);
}

bool wsap_history_pending(const wsap_ide *ide)
{
    return ide && ((ide->history_list && !ide->history_list->applied) ||
                   (ide->history_job && ide->history_job->applied < ide->history_job->count));
}

bool wsap_history_poll(wsap_ide *ide)
{
    if (!ide) return false;
    bool changed = false;
    struct wsap_history_list *list = ide->history_list;
    if (list && !list->applied && atomic_load(&list->ready)) {
        list->applied = true;
        if (ide->git_tab == 1) {
            wsap_panels_rebuild_for(ide, WSAP_PANEL_GIT);
            changed = true;
        }
    }
    struct wsap_history_job *job = ide->history_job;
    if (!job) return changed;
    const char *root = wsap_git_workdir(ide->git);
    if (!root || strcmp(root, job->root)) {
        wsap_history_clear(ide);
        return changed;
    }
    size_t ready = atomic_load(&job->ready);
    if (ready == job->applied) return changed;
    for (size_t i = job->applied; i < ready; ++i) {
        const history_entry *e = &job->entries[i];
        if (e->totals.available) wsap_panels_git_set_shortstat(ide, e->hash, e->totals);
    }
    for (wsap_pane_node *leaf = wsap_pane_first_leaf(ide->pane_root); leaf; leaf = wsap_pane_next_leaf(leaf)) {
        for (size_t t = 0; t < leaf->pane->tab_count; ++t) {
            wsap_git_graph_view *graph = leaf->pane->tabs[t]->graph_view;
            if (!graph) continue;
            for (size_t j = 0; j < graph->commit_count; ++j) {
                wsap_git_commit_info *commit = &graph->commits[j];
                if (commit->shortstat.available) continue;
                for (size_t i = job->applied; i < ready; ++i) {
                    if (!strcmp(commit->hash, job->entries[i].hash)) {
                        commit->shortstat = job->entries[i].totals;
                        break;
                    }
                }
            }
            wui_tk_widget_invalidate_flags(&graph->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
        }
    }
    job->applied = ready;
    return true;
}
