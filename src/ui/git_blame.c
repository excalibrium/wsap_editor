#define _POSIX_C_SOURCE 200809L

#include "ui/git_blame.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "editor/document.h"

enum { BLAME_LINE_LIMIT = 20000 };

/* Only one walk runs per workspace. The worker owns its repository handle and
 * never touches a tab. The UI may drop its reference even during shutdown. */
struct wsap_blame_job {
    atomic_uint refs;
    atomic_bool done;
    char *root;
    char *path;
    char head[65];
    struct wsap_blame_info lines;
    bool valid;
};

void wsap_blame_job_release(struct wsap_blame_job *job)
{
    if (!job || atomic_fetch_sub(&job->refs, 1u) != 1u) return;
    wsap_blame_free(&job->lines);
    free(job->root);
    free(job->path);
    free(job);
}

static void blame_fill_hunk_cb(const wsap_git_blame_hunk_info *hunk, void *ud)
{
    struct wsap_blame_info *lines = ud;
    if (!hunk || !hunk->start_line || hunk->start_line > BLAME_LINE_LIMIT) return;
    size_t start = hunk->start_line - 1u;
    size_t count = hunk->line_count;
    if (count > BLAME_LINE_LIMIT - start) count = BLAME_LINE_LIMIT - start;
    struct wsap_blame_line entry = { 0 };
    snprintf(entry.author, sizeof(entry.author), "%s", hunk->author ? hunk->author : "");
    snprintf(entry.hash, sizeof(entry.hash), "%s", hunk->short_hash);
    snprintf(entry.summary, sizeof(entry.summary), "%s", hunk->summary ? hunk->summary : "");
    entry.timestamp = hunk->timestamp;
    for (size_t i = 0; i < count; i++) {
        entry.line = (uint32_t)(start + i);
        if (!wsap_blame_set(lines, &entry)) break;
    }
}

static bool same_revision(const struct wsap_blame_job *job, const wsap_git *git)
{
    const char *root = wsap_git_workdir(git);
    char head[65];
    return root && strcmp(job->root, root) == 0 && wsap_git_head_id(git, head) &&
           strcmp(job->head, head) == 0;
}

static void *blame_worker(void *arg)
{
    struct wsap_blame_job *job = arg;
    wsap_git *git = NULL;
    if (wsap_git_open(job->root, &git) == WSAP_GIT_OK) {
        if (same_revision(job, git)) {
            wsap_git_err err = wsap_git_blame_iter(git, job->path, blame_fill_hunk_cb,
                                                   &job->lines);
            /* An untracked file stays untracked at this revision. */
            job->valid = err == WSAP_GIT_OK || err == WSAP_GIT_ERR_NOT_FOUND;
        }
        wsap_git_close(git);
    }
    wsap_git_shutdown();
    atomic_store(&job->done, true);
    wsap_blame_job_release(job);
    return NULL;
}

static const char *blame_path(const wsap_tab *tab, const char *root)
{
    const wsap_editor_view *ev = tab ? tab->editor : NULL;
    if (!root || !ev || !ev->doc ||
        editor_text_line_count(editor_document_text(ev->doc)) > BLAME_LINE_LIMIT) return NULL;
    const char *path = editor_document_path(ev->doc);
    if (!path || !*path) return NULL;
    if (*path != '/') return path;
    size_t n = strlen(root);
    if (strncmp(path, root, n) || (n > 1 && path[n] != '/')) return NULL;
    path += n;
    while (*path == '/') path++;
    return *path ? path : NULL;
}

void wsap_ide_request_blame(wsap_ide *ide)
{
    wsap_tab *tab = wsap_ide_active_tab(ide);
    if (!tab || !tab->editor) return;
    const char *root = wsap_git_workdir(ide->git);
    const char *path = blame_path(tab, root);
    /* git_blame_file reads HEAD. Writing the worktree doesn't invalidate it. */
    if (tab->blame_cache && path && !strcmp(tab->blame_cache->path, path) &&
        same_revision(tab->blame_cache, ide->git)) return;

    wsap_blame_job_release(tab->blame_cache);
    tab->blame_cache = NULL;
    if (tab->editor->blame.count) {
        wsap_blame_free(&tab->editor->blame);
        wui_tk_widget_invalidate_flags(&tab->editor->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    }
    if (!path || ide->blame_job || !tab->editor->inline_blame_enabled) return;

    struct wsap_blame_job *job = calloc(1, sizeof(*job));
    if (!job) return;
    atomic_init(&job->refs, 1u);
    atomic_init(&job->done, false);
    job->root = strdup(root);
    job->path = strdup(path);
    if (job->root && job->path && wsap_git_head_id(ide->git, job->head) &&
        wsap_git_init() == WSAP_GIT_OK) {
        pthread_t worker;
        atomic_fetch_add(&job->refs, 1u);
        if (pthread_create(&worker, NULL, blame_worker, job) == 0) {
            pthread_detach(worker);
            ide->blame_job = job;
            return;
        }
        wsap_git_shutdown();
        wsap_blame_job_release(job);
    }
    wsap_blame_job_release(job);
}

static bool matches_tab(const struct wsap_blame_job *job, const wsap_tab *tab)
{
    const char *path = blame_path(tab, job->root);
    return path && !strcmp(path, job->path);
}

bool wsap_ide_poll_blame(wsap_ide *ide, wsap_pane **panes, size_t count)
{
    struct wsap_blame_job *job = ide->blame_job;
    if (!job || !atomic_load(&job->done)) return false;
    ide->blame_job = NULL;

    wsap_tab *active = wsap_ide_active_tab(ide);
    wsap_tab *target = NULL;
    if (same_revision(job, ide->git)) {
        if (matches_tab(job, active)) target = active;
        for (size_t i = 0; !target && i < count; i++) {
            for (size_t j = 0; j < panes[i]->tab_count; j++) {
                wsap_tab *tab = panes[i]->tabs[j];
                if (matches_tab(job, tab)) {
                    target = tab;
                    break;
                }
            }
        }
    }
    bool applied = target && job->valid;
    if (applied) {
        wsap_blame_job_release(target->blame_cache);
        target->blame_cache = job;
        wsap_blame_free(&target->editor->blame);
        target->editor->blame = job->lines;
        wsap_blame_init(&job->lines);
        wui_tk_widget_invalidate_flags(&target->editor->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    } else {
        wsap_blame_job_release(job);
    }
    /* Coalesce rapid switches and saves into one request for the latest tab. */
    if (active != target) wsap_ide_request_blame(ide);
    return applied;
}
