#define _POSIX_C_SOURCE 200809L

#include "ui/git_blame.h"
#include "platform/path.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "editor/document.h"

enum {
    BLAME_LINE_LIMIT = 20000,
    BLAME_SYNC_BYTES = 64 * 1024,
    BLAME_SYNC_LINES = 1024,
    BLAME_IDLE_MS = 100,
};

/* Only one walk runs per workspace. The worker owns its repository handle and
 * never touches a tab. The UI may drop its reference even during shutdown. */
struct wsap_blame_job {
    atomic_uint refs;
    atomic_bool done;
    char *root;
    char *path;
    char head[65];
    wsap_git_blame_source *source;
    bool valid;

    /* Once history is cached, allow at most one large diff per tab. Only
     * the UI touches due_ms. The worker owns mapped until done is set. */
    uint64_t due_ms;
    uint64_t revision;
    char *snapshot;
    size_t length;
    struct wsap_blame_info mapped;
};

void wsap_blame_job_release(struct wsap_blame_job *job)
{
    if (!job || atomic_fetch_sub(&job->refs, 1u) != 1u) return;
    wsap_git_blame_source_free(job->source);
    wsap_blame_free(&job->mapped);
    free(job->snapshot);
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

static void load_history(struct wsap_blame_job *job)
{
    wsap_git *git = NULL;
    if (wsap_git_open(job->root, &git) == WSAP_GIT_OK) {
        if (same_revision(job, git)) {
            wsap_git_err err = wsap_git_blame_load(git, job->path, job->head, &job->source);
            /* An untracked file stays untracked at this revision. */
            job->valid = err == WSAP_GIT_OK || err == WSAP_GIT_ERR_NOT_FOUND;
        }
        wsap_git_close(git);
    }
}

static void map_buffer(struct wsap_blame_job *job)
{
    if (wsap_git_blame_buffer_iter(job->source, job->snapshot, job->length,
                                   blame_fill_hunk_cb, &job->mapped) != WSAP_GIT_OK)
        wsap_blame_clear(&job->mapped);
}

static void *blame_worker(void *arg)
{
    struct wsap_blame_job *job = arg;
    if (job->snapshot) map_buffer(job);
    else load_history(job);
    wsap_git_shutdown();
    atomic_store(&job->done, true);
    wsap_blame_job_release(job);
    return NULL;
}

static bool start_worker(struct wsap_blame_job *job)
{
    if (wsap_git_init() != WSAP_GIT_OK) return false;
    pthread_t worker;
    atomic_store(&job->done, false);
    atomic_fetch_add(&job->refs, 1u);
    if (!pthread_create(&worker, NULL, blame_worker, job)) {
        pthread_detach(worker);
        return true;
    }
    wsap_git_shutdown();
    wsap_blame_job_release(job);
    return false;
}

static const char *blame_path(const wsap_tab *tab, const char *root)
{
    const wsap_editor_view *ev = tab ? tab->editor : NULL;
    if (!root || !ev || !ev->doc) return NULL;
    const char *path = editor_document_path(ev->doc);
    if (!path || !*path) return NULL;
    if (!wsap_path_absolute(path)) return path;
    size_t n = strlen(root);
    if (strncmp(path, root, n) || (n > 1 && path[n] != '/')) return NULL;
    path += n;
    while (*path == '/') path++;
    return *path ? path : NULL;
}

static bool matches_tab(const struct wsap_blame_job *job, const wsap_tab *tab)
{
    const char *path = blame_path(tab, job->root);
    return path && !strcmp(path, job->path);
}

static void finish_mapping(wsap_tab *tab)
{
    struct wsap_blame_job *job = tab->blame_cache;
    wsap_editor_view *ev = tab->editor;
    free(job->snapshot);
    job->snapshot = NULL;
    wsap_blame_free(&ev->blame);
    ev->blame = job->mapped;
    wsap_blame_init(&job->mapped);
    if (job->revision != editor_document_revision(ev->doc) || !matches_tab(job, tab)) {
        wsap_editor_view_clear_blame(ev);
        if (!job->due_ms) wsap_tab_refresh_blame(tab, 0);
        return;
    }
    ev->blame_revision = job->revision;
    wui_tk_widget_invalidate_flags(&ev->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

void wsap_tab_refresh_blame(wsap_tab *tab, uint64_t now_ms)
{
    struct wsap_blame_job *job = tab ? tab->blame_cache : NULL;
    wsap_editor_view *ev = tab ? tab->editor : NULL;
    if (!job) return;
    job->due_ms = 0;
    if (!ev || !ev->doc || !ev->inline_blame_enabled) return;
    uint64_t revision = editor_document_revision(ev->doc);
    if (ev->blame_revision == revision) return;
    if (ev->blame.count) wsap_editor_view_clear_blame(ev);
    const struct editor_text *doc = editor_document_text(ev->doc);
    if (!job->source || !matches_tab(job, tab) || !editor_text_length(doc) ||
        editor_text_line_count(doc) > BLAME_LINE_LIMIT) return;
    bool large = editor_text_length(doc) > BLAME_SYNC_BYTES ||
                 wsap_git_blame_source_size(job->source) > BLAME_SYNC_BYTES ||
                 editor_text_line_count(doc) > BLAME_SYNC_LINES;
    if (large && now_ms) {
        job->due_ms = now_ms + BLAME_IDLE_MS;
        return;
    }
    if (job->snapshot) return; /* Finish the outstanding diff before taking another copy. */
    job->snapshot = editor_text_dup(doc, &job->length);
    if (!job->snapshot) return;
    job->revision = revision;
    job->mapped = ev->blame; /* Reuse the allocation, keeping the view empty until ready. */
    wsap_blame_init(&ev->blame);
    if (large && start_worker(job)) return;
    map_buffer(job);
    finish_mapping(tab);
}

bool wsap_tab_blame_pending(const wsap_tab *tab)
{
    const struct wsap_blame_job *job = tab ? tab->blame_cache : NULL;
    return job && (job->due_ms || job->snapshot);
}

static bool poll_mappings(wsap_ide *ide)
{
    bool changed = false;
    uint64_t now = ide->window ? wui_tk_yasl_window_frame_time_ms(ide->window) : 0;
    for (wsap_pane_node *leaf = wsap_pane_first_leaf(ide->pane_root); leaf; leaf = wsap_pane_next_leaf(leaf)) {
        for (size_t j = 0; j < leaf->pane->tab_count; ++j) {
            wsap_tab *tab = leaf->pane->tabs[j];
            struct wsap_blame_job *job = tab->blame_cache;
            if (!job) continue;
            if (job->snapshot && atomic_load(&job->done)) {
                finish_mapping(tab);
                changed = true;
            }
            if (job->due_ms && (!now || now >= job->due_ms)) wsap_tab_refresh_blame(tab, 0);
        }
    }
    return changed;
}

wsap_git_err wsap_ide_blame_current_line(wsap_ide *ide, wsap_git_blame *out)
{
    if (!ide || !out) return WSAP_GIT_ERR_INVALID;
    *out = (wsap_git_blame){0};
    wsap_tab *tab = wsap_ide_active_tab(ide);
    const char *path = blame_path(tab, wsap_git_workdir(ide->git));
    if (!path) return WSAP_GIT_ERR_NOT_FOUND;
    wsap_editor_view *ev = tab->editor;
    const struct editor_text *doc = editor_document_text(ev->doc);
    uint32_t line;
    if (!editor_text_locate(doc, wsap_editor_view_caret_offset(ev), &line, NULL))
        return WSAP_GIT_ERR_NOT_FOUND;

    const struct wsap_blame_job *job = tab->blame_cache;
    wsap_git_blame_source *temporary = NULL;
    const wsap_git_blame_source *source;
    if (job && !strcmp(job->path, path) && same_revision(job, ide->git)) {
        source = job->source;
        if (!source) return WSAP_GIT_ERR_NOT_FOUND;
    } else {
        wsap_git_err err = wsap_git_blame_load(ide->git, path, NULL, &temporary);
        if (err) return err;
        source = temporary;
    }
    size_t len;
    char *text = editor_text_dup(doc, &len);
    wsap_git_err err = text ? wsap_git_blame_buffer(source, text, len, (size_t)line + 1, out)
                            : WSAP_GIT_ERR_NOMEM;
    free(text);
    wsap_git_blame_source_free(temporary);
    return err;
}

void wsap_ide_request_blame(wsap_ide *ide)
{
    if (!ide) return;
    if (ide->blame_status_line) wsap_ide_show_toast(ide, NULL, NULL);
    wsap_tab *tab = wsap_ide_active_tab(ide);
    if (!tab || !tab->editor) return;
    const char *root = wsap_git_workdir(ide->git);
    const char *path = blame_path(tab, root);
    /* A save can change the line mapping without changing the history. */
    if (tab->blame_cache && path && !strcmp(tab->blame_cache->path, path) &&
        same_revision(tab->blame_cache, ide->git)) {
        wsap_tab_refresh_blame(tab, 0);
        return;
    }

    wsap_blame_job_release(tab->blame_cache);
    tab->blame_cache = NULL;
    if (tab->editor->blame.count) wsap_editor_view_clear_blame(tab->editor);
    if (!path || ide->blame_job || !tab->editor->inline_blame_enabled ||
        editor_text_line_count(editor_document_text(tab->editor->doc)) > BLAME_LINE_LIMIT) return;

    struct wsap_blame_job *job = calloc(1, sizeof(*job));
    if (!job) return;
    atomic_init(&job->refs, 1u);
    atomic_init(&job->done, false);
    job->root = strdup(root);
    job->path = strdup(path);
    if (job->root && job->path && wsap_git_head_id(ide->git, job->head) && start_worker(job)) {
        ide->blame_job = job;
        return;
    }
    wsap_blame_job_release(job);
}

bool wsap_ide_poll_blame(wsap_ide *ide)
{
    if (!ide) return false;
    bool changed = poll_mappings(ide);
    struct wsap_blame_job *job = ide->blame_job;
    if (!job || !atomic_load(&job->done)) return changed;
    ide->blame_job = NULL;

    wsap_tab *active = wsap_ide_active_tab(ide);
    wsap_tab *target = NULL;
    if (same_revision(job, ide->git)) {
        if (matches_tab(job, active)) target = active;
        for (wsap_pane_node *leaf = wsap_pane_first_leaf(ide->pane_root); leaf && !target;
             leaf = wsap_pane_next_leaf(leaf)) {
            for (size_t j = 0; j < leaf->pane->tab_count; j++) {
                wsap_tab *tab = leaf->pane->tabs[j];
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
        /* Edits during the history walk must be reflected in the first frame. */
        wsap_editor_view_clear_blame(target->editor);
        wsap_tab_refresh_blame(target, 0);
    } else {
        wsap_blame_job_release(job);
    }
    /* Coalesce rapid switches and saves into one request for the latest tab. */
    if (active != target) wsap_ide_request_blame(ide);
    return applied || changed;
}
