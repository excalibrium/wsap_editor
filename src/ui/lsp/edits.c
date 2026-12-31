#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include "ui/lsp/edits.h"
#include "ui/dispatch.h"
#include "ui/review.h"
#include "editor/file.h"
#include "ui/preview/change.h"
#include "editor/position.h"
#include "ide/project.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int compare_lsp_edits(const void *a, const void *b)
{
    const wsap_lsp_text_edit *x = *(const wsap_lsp_text_edit *const *)a;
    const wsap_lsp_text_edit *y = *(const wsap_lsp_text_edit *const *)b;
    if (x->range.start.line != y->range.start.line)
        return x->range.start.line < y->range.start.line ? -1 : 1;
    if (x->range.start.character != y->range.start.character)
        return x->range.start.character < y->range.start.character ? -1 : 1;
    /* Equal offsets retain the server's insertion order. */
    return (x > y) - (x < y);
}

static bool resolve_edit_offset(const struct editor_text *text, wsap_lsp_position pos,
                                uint64_t *offset)
{
    if (pos.line == editor_text_line_count(text) && !pos.character) {
        *offset = editor_text_length(text);
        return true;
    }
    return editor_text_offset_at(text, (struct editor_position){pos.line, pos.character},
                                 EDITOR_COLUMN_UTF16, offset);
}

static uint64_t map_position(uint64_t position, const struct editor_replacement *edits, size_t count)
{
    /* Each offset refers to the original document, including adjacent insertions. */
    for (size_t i = count; i > 0; --i) {
        const struct editor_replacement *edit = &edits[i - 1];
        if (position < edit->offset) continue;
        if (position >= edit->offset + edit->remove)
            position = position - edit->remove + edit->length;
        else if (position - edit->offset > edit->length)
            position = edit->offset + edit->length;
    }
    return position;
}

/* The completion edit is last in server order. Compute its final caret in
 * the original coordinate space before changing any bytes. */
struct editor_replacement *wsap_lsp_plan_edits(const struct editor_text *text,
                                               const wsap_lsp_text_edit *edits, size_t count,
                                               size_t *used, uint64_t *completion_caret)
{
    if (!text || !edits || !count || !used) return NULL;
    const wsap_lsp_text_edit **order = calloc(count, sizeof(*order));
    struct editor_replacement *items = calloc(count, sizeof(*items));
    if (!order || !items) goto fail;
    for (size_t i = 0; i < count; ++i) order[i] = &edits[i];
    if (count > 1) qsort(order, count, sizeof(*order), compare_lsp_edits);
    size_t n = 0;
    for (size_t i = 0; i < count; ++i) {
        uint64_t start, end;
        if (!resolve_edit_offset(text, order[i]->range.start, &start) ||
            !resolve_edit_offset(text, order[i]->range.end, &end) || end < start) goto fail;
        if (n && start < items[n - 1].offset + items[n - 1].remove) goto fail;
        const char *insert = order[i]->new_text ? order[i]->new_text : "";
        size_t length = strlen(insert);
        if (completion_caret) {
            if (n && start == items[n - 1].offset && start == end) goto fail;
            if (order[i] == &edits[count - 1]) {
                if (start > *completion_caret || end < *completion_caret) goto fail;
                *completion_caret = map_position(start, items, n) + length;
            }
        }
        if (start != end || length)
            items[n++] = (struct editor_replacement){start, end - start, insert, length};
    }
    free(order);
    *used = n;
    return items;
fail:
    free(order);
    free(items);
    return NULL;
}

static void map_cursors(struct editor_document *doc, struct wsap_cursors *cursors,
                        const struct editor_replacement *items, size_t used)
{
    for (size_t i = 0; i < cursors->count; ++i) {
        struct wsap_cursor *cursor = &cursors->items[i];
        cursor->head = map_position(cursor->head, items, used);
        cursor->anchor = map_position(cursor->anchor, items, used);
        cursor->has_preferred_col = false;
    }
    wsap_cursors_normalize(cursors, doc);
}

static bool apply_edits_to_document(struct editor_document *doc, struct wsap_cursors *cursors,
                                    const wsap_lsp_text_edit *edits, size_t count)
{
    if (!doc) return false;
    size_t used = 0;
    struct editor_replacement *items = wsap_lsp_plan_edits(editor_document_text(doc), edits, count,
                                                      &used, NULL);
    if (!items) return false;
    bool ok = !used || editor_document_replace_many(doc, items, used);
    if (ok && cursors) map_cursors(doc, cursors, items, used);
    free(items);
    return ok;
}

bool wsap_dispatch_apply_lsp_edits(wsap_ide *ide, wsap_editor_view *ev,
                                   const wsap_lsp_text_edit *edits, size_t count)
{
    if (!ev || !ev->doc || ev->read_only ||
        !apply_edits_to_document(ev->doc, &ev->cursors, edits, count)) return false;
    wsap_dispatch_refresh_edit(ide, ev);
    return true;
}

/* Files of one action that the preview shows. */
#define WSAP_PREVIEW_FILE_LIMIT 20u

typedef struct grouped_file_edits {
    char *path;
    wsap_lsp_text_edit *edits;
    size_t count;
    size_t cap;
} grouped_file_edits;

static void free_grouped_file_edits(grouped_file_edits *groups, size_t gcount)
{
    for (size_t i = 0u; i < gcount; i++) {
        free(groups[i].path);
        free(groups[i].edits);
    }
    free(groups);
}

/* Collects the edits of each file, so duplicate entries in changes and
 * documentChanges resolve offsets against the same original text. Skips an entry
 * without a usable path and counts it in failed. Returns NULL on allocation failure. */
static grouped_file_edits *group_workspace_edit(const wsap_lsp_workspace_edit *we,
                                                size_t *out_count, size_t *failed)
{
    grouped_file_edits *groups = calloc(we->entry_count, sizeof(*groups));
    size_t gcount = 0u;
    for (size_t i = 0u; groups && i < we->entry_count; i++) {
        const wsap_lsp_workspace_edit_entry *ent = &we->entries[i];
        if (!ent->uri || ent->edit_count == 0u || !ent->edits) {
            continue;
        }
        char *path = wsap_lsp_uri_to_path(ent->uri);
        if (!path || !path[0]) {
            free(path);
            (*failed)++;
            continue;
        }
        grouped_file_edits *g = NULL;
        for (size_t k = 0u; k < gcount; k++) {
            if (strcmp(groups[k].path, path) == 0) {
                g = &groups[k];
                break;
            }
        }
        if (!g) {
            g = &groups[gcount++];
            g->path = path;
        } else {
            free(path);
        }
        if (ent->edit_count > SIZE_MAX - g->count) {
            (*failed)++;
            continue;
        }
        size_t need = g->count + ent->edit_count;
        if (need > g->cap) {
            if (need > SIZE_MAX / sizeof(*g->edits)) {
                (*failed)++;
                continue;
            }
            size_t ncap = g->cap ? g->cap : 8u;
            while (ncap < need) {
                ncap = ncap > SIZE_MAX / 2u ? need : ncap * 2u;
            }
            wsap_lsp_text_edit *grown = realloc(g->edits, ncap * sizeof(*grown));
            if (!grown) {
                (*failed)++;
                continue;
            }
            g->edits = grown;
            g->cap = ncap;
        }
        memcpy(g->edits + g->count, ent->edits, ent->edit_count * sizeof(*g->edits));
        g->count += ent->edit_count;
    }
    *out_count = gcount;
    return groups;
}

struct proposed_edit {
    struct editor_replacement *items;
    size_t count;
    char *path, *before, *after;
    size_t before_len, after_len;
    struct editor_file_state disk;
    uint64_t revision;
};

static void clear_proposal(struct proposed_edit *edit)
{
    free(edit->items);
    free(edit->path);
    free(edit->before);
    free(edit->after);
}

/* Fill the preview in one pass. Point the replacements into the result so
 * applying a reviewed change never reads the original server response. */
static bool propose(struct proposed_edit *edit, const grouped_file_edits *group,
                    const struct editor_document *doc, size_t budget)
{
    const struct editor_text *text = editor_document_text(doc);
    uint64_t size = editor_text_length(text);
    if (size >= budget || editor_document_lossy(doc)) return false;
    edit->items = wsap_lsp_plan_edits(text, group->edits, group->count, &edit->count, NULL);
    if (!edit->items || !edit->count) return false;
    size_t after_len = (size_t)size;
    for (size_t i = 0; i < edit->count; ++i) {
        const struct editor_replacement *item = &edit->items[i];
        if (item->remove > after_len) return false;
        after_len -= item->remove;
        if (item->length >= SIZE_MAX - after_len) return false;
        after_len += item->length;
    }
    if (after_len >= budget - size) return false;
    edit->revision = editor_document_revision(doc);
    edit->before = editor_text_dup(text, &edit->before_len);
    edit->after = malloc(after_len + 1);
    if (!edit->before || !edit->after || memchr(edit->before, 0, edit->before_len)) return false;
    edit->after_len = after_len;
    char *out = edit->after;
    size_t pos = 0;
    for (size_t i = 0; i < edit->count; ++i) {
        struct editor_replacement *item = &edit->items[i];
        size_t unchanged = (size_t)item->offset - pos;
        memcpy(out, edit->before + pos, unchanged);
        out += unchanged;
        memcpy(out, item->bytes, item->length);
        item->bytes = out;
        out += item->length;
        pos = (size_t)(item->offset + item->remove);
    }
    memcpy(out, edit->before + pos, edit->before_len - pos + 1);
    return true;
}

static bool propose_for_file(struct proposed_edit *edit, const grouped_file_edits *group,
                             const wsap_tab *tab, size_t budget)
{
    if (tab) return propose(edit, group, tab->editor->doc, budget);
    struct editor_document *doc = editor_document_create();
    bool ok = doc && editor_document_open(doc, edit->path ? edit->path : group->path) &&
              propose(edit, group, doc, budget);
    editor_document_destroy(doc);
    return ok;
}

static bool preview_file_edits(wsap_ide *ide, const wsap_editor_view *active, const grouped_file_edits *g,
                               bool only_file, struct wsap_change_preview *out)
{
    bool conflict;
    wsap_tab *tab = wsap_ide_find_editor_tab(ide, g->path, &conflict);
    struct proposed_edit edit = {0};
    if (conflict || !propose_for_file(&edit, g, tab, SIZE_MAX)) {
        clear_proposal(&edit);
        return false;
    }
    free(edit.items);
    bool here = tab && tab->editor == active;
    enum wsap_lang lang = tab && tab->editor->syntax ? wsap_syntax_lang(tab->editor->syntax)
                                                     : wsap_lang_detect(g->path, NULL);
    const char *name = here && only_file ? NULL
        : wsap_project_relative_path(ide->project, g->path, g->path);
    return wsap_change_preview_add_file(out, name, edit.before, edit.before_len, edit.after,
                                        edit.after_len, lang, active->tab_size);
}

void wsap_preview_code_action(wsap_ide *ide, const wsap_editor_view *ev,
                              const wsap_lsp_workspace_edit *edit, struct wsap_change_preview *out)
{
    if (!ide || !ev || !edit || !out) return;
    size_t count = 0u, failed = 0u;
    grouped_file_edits *groups = edit->entry_count ? group_workspace_edit(edit, &count, &failed) : NULL;
    if (!count) {
        wsap_change_preview_add_row(out, WSAP_ROW_NOTE,
            failed ? "Cannot preview the requested changes."
                   : "The language server sent no changes to preview.");
    }
    for (size_t i = 0u; i < count; i++) {
        if (i == WSAP_PREVIEW_FILE_LIMIT) {
            char text[64];
            snprintf(text, sizeof(text), "%zu more files", count - i);
            wsap_change_preview_add_row(out, WSAP_ROW_NOTE, text);
            break;
        }
        if (preview_file_edits(ide, ev, &groups[i], count == 1u, out)) continue;
        char text[PATH_MAX + 32];
        snprintf(text, sizeof(text), "Cannot preview %s",
                 wsap_project_relative_path(ide->project, groups[i].path, groups[i].path));
        wsap_change_preview_add_row(out, WSAP_ROW_NOTE, text);
    }
    free_grouped_file_edits(groups, count);
}

void wsap_apply_code_action(wsap_ide *ide, const wsap_lsp_workspace_edit *we)
{
    if (!ide || !we || we->entry_count == 0u || !we->entries) {
        if (ide) {
            wsap_ide_show_toast(ide, "No edits to apply", NULL);
        }
        return;
    }

    size_t gcount = 0u;
    size_t failed_files = 0u;
    grouped_file_edits *groups = group_workspace_edit(we, &gcount, &failed_files);
    if (!groups) {
        wsap_ide_show_toast(ide, "LSP edit failed (out of memory)", NULL);
        return;
    }

    size_t applied_edits = 0u;
    size_t touched_files = 0u;
    for (size_t i = 0u; i < gcount; i++) {
        grouped_file_edits *g = &groups[i];
        if (g->count == 0u) {
            continue;
        }
        bool conflict = false;
        wsap_tab *tab = wsap_ide_find_editor_tab(ide, g->path, &conflict);
        if (tab) {
            bool file_ok = !conflict && !editor_document_disk_changed(tab->editor->doc) &&
                           wsap_dispatch_apply_lsp_edits(ide, tab->editor, g->edits, g->count);
            if (file_ok) {
                applied_edits += g->count;
                touched_files++;
            } else {
                failed_files++;
            }
        } else {
            struct stat st;
            if (stat(g->path, &st) != 0 || !S_ISREG(st.st_mode)) {
                failed_files++;
                continue;
            }
            struct editor_document *doc = editor_document_create();
            if (!doc || !editor_document_open(doc, g->path) ||
                editor_document_lossy(doc)) {
                if (doc) {
                    editor_document_destroy(doc);
                }
                failed_files++;
                continue;
            }
            bool ok = apply_edits_to_document(doc, NULL, g->edits, g->count) &&
                      editor_document_save(doc);
            editor_document_destroy(doc);
            if (ok) {
                applied_edits += g->count;
                touched_files++;
            } else {
                failed_files++;
            }
        }
    }

    free_grouped_file_edits(groups, gcount);

    char msg[128];
    if (failed_files > 0u) {
        snprintf(msg, sizeof(msg),
                 "Applied %zu edit(s) across %zu file(s) (%zu failed)",
                 applied_edits, touched_files, failed_files);
    } else if (applied_edits == 0u) {
        snprintf(msg, sizeof(msg), "No edits to apply");
    } else if (touched_files > 1u) {
        snprintf(msg, sizeof(msg), "Applied %zu edit(s) across %zu file(s)",
                 applied_edits, touched_files);
    } else {
        snprintf(msg, sizeof(msg), "Applied %zu edit(s)", applied_edits);
    }
    wsap_ide_show_toast(ide, msg, NULL);
}

/* Each accepted target gets an undoable buffer, including previously closed
 * files. Bound both the number of editor views and the retained snapshots. */
enum { RENAME_MAX_FILES = 256, RENAME_MAX_BYTES = 128 * 1024 * 1024 };

struct rename_review {
    wsap_ide *ide;
    uint64_t source, revision;
    size_t count, changes;
    struct wsap_edit_buffer *files;
    struct proposed_edit *proposals;
};

static void destroy_rename(void *data)
{
    struct rename_review *review = data;
    for (size_t i = 0; i < review->count; ++i) {
        clear_proposal(&review->proposals[i]);
    }
    free(review->files);
    free(review->proposals);
    free(review);
}

static const char *rename_path(const struct rename_review *review, size_t index)
{
    const char *path = review->files[index].path;
    return wsap_project_relative_path(review->ide->project, path, path);
}

static void describe_rename(void *data, size_t index, char *label, size_t capacity)
{
    struct rename_review *review = data;
    snprintf(label, capacity, "%s  (%zu)", rename_path(review, index), review->proposals[index].count);
}

static bool preview_rename(void *data, size_t index, struct wsap_diff_file *file)
{
    struct rename_review *review = data;
    const struct proposed_edit *edit = &review->proposals[index];
    return wsap_review_compare(file, rename_path(review, index), strdup(edit->before), edit->before_len,
                               strdup(edit->after), edit->after_len);
}

static bool same_text(const struct editor_text *text, const struct proposed_edit *edit)
{
    if (editor_text_length(text) != edit->before_len) return false;
    for (size_t pos = 0; pos < edit->before_len;) {
        size_t length;
        const char *bytes = editor_text_span(text, pos, &length);
        if (!bytes || !length || memcmp(bytes, edit->before + pos, length)) return false;
        pos += length;
    }
    return true;
}

static bool commit_rename(void *data)
{
    struct rename_review *review = data;
    for (size_t i = 0; i < review->count; ++i) {
        const struct wsap_edit_buffer *file = &review->files[i];
        const struct proposed_edit *edit = &review->proposals[i];
        struct editor_document *doc = file->tab->editor->doc;
        if ((file->tab_id && editor_document_revision(doc) != edit->revision) ||
            editor_file_check(&edit->disk, file->path) != EDITOR_FILE_UNCHANGED ||
            !same_text(editor_document_text(doc), edit)) return false;
    }
    for (size_t i = 0; i < review->count; ++i) {
        const struct proposed_edit *edit = &review->proposals[i];
        struct editor_document *doc = review->files[i].tab->editor->doc;
        if (editor_document_replace_many(doc, edit->items, edit->count)) continue;
        /* No cursor movement, notifications, or file writes before the last
         * successful replacement. Each replacement list is one undo group. */
        while (i) editor_document_undo(review->files[--i].tab->editor->doc, NULL);
        return false;
    }
    return true;
}

static bool current_rename(const struct rename_review *review)
{
    wsap_ide *ide = review->ide;
    wsap_tab *tab = wsap_ide_tab_by_id(ide, review->source, NULL, NULL);
    if (!tab || !tab->editor || editor_document_revision(tab->editor->doc) != review->revision)
        return false;
    for (size_t i = 0; i < review->count; ++i) {
        const struct wsap_edit_buffer *file = &review->files[i];
        const struct proposed_edit *edit = &review->proposals[i];
        if ((file->tab_id != review->source && !wsap_project_root_for_path(ide->project, file->path)) ||
            editor_file_check(&edit->disk, file->path) != EDITOR_FILE_UNCHANGED) return false;
    }
    return true;
}

static void apply_rename(void *data, size_t index)
{
    (void)index;
    struct rename_review *review = data;
    wsap_ide *ide = review->ide;
    if (!current_rename(review) ||
        !wsap_ide_edit_buffers(ide, review->files, review->count, commit_rename, review)) {
        wsap_ide_show_toast(ide, "Cannot apply this rename. Check the files and retry.", NULL);
        return;
    }
    for (size_t i = 0; i < review->count; ++i) {
        wsap_editor_view *ev = review->files[i].tab->editor;
        const struct proposed_edit *edit = &review->proposals[i];
        map_cursors(ev->doc, &ev->cursors, edit->items, edit->count);
        wsap_dispatch_refresh_edit(ide, ev);
    }
    char message[128];
    snprintf(message, sizeof(message), "Renamed %zu occurrence%s in %zu file%s. Changes are unsaved.",
             review->changes, review->changes == 1 ? "" : "s",
             review->count, review->count == 1 ? "" : "s");
    wsap_ide_show_toast(ide, message, NULL);
}

static bool prepare_rename(struct rename_review *review, grouped_file_edits *groups, size_t count)
{
    review->files = calloc(count, sizeof(*review->files));
    review->proposals = calloc(count, sizeof(*review->proposals));
    if (!review->files || !review->proposals) return false;
    review->count = count;
    wsap_ide *ide = review->ide;
    size_t budget = RENAME_MAX_BYTES;
    for (size_t i = 0; i < count; ++i) {
        struct wsap_edit_buffer *file = &review->files[i];
        struct proposed_edit *edit = &review->proposals[i];
        edit->path = realpath(groups[i].path, NULL);
        file->path = edit->path;
        if (!file->path || !editor_file_state_get(file->path, &edit->disk) ||
            edit->disk.size >= budget) return false;
        for (size_t j = 0; j < i; ++j) {
            const struct editor_file_state *other = &review->proposals[j].disk;
            if (other->device == edit->disk.device && other->inode == edit->disk.inode) return false;
        }
        bool conflict;
        wsap_tab *tab = wsap_ide_find_editor_tab(ide, file->path, &conflict);
        file->tab_id = tab ? tab->id : 0;
        if ((file->tab_id != review->source && !wsap_project_root_for_path(ide->project, file->path)) ||
            conflict || (tab && (tab->disk_conflict || tab->editor->read_only ||
                        editor_document_read_only(tab->editor->doc) ||
                        editor_document_disk_changed(tab->editor->doc)))) return false;
        if (!propose_for_file(edit, &groups[i], tab, budget)) return false;
        budget -= edit->before_len + edit->after_len;
        review->changes += edit->count;
    }
    return true;
}

void wsap_review_rename(wsap_ide *ide, const wsap_editor_view *source,
                        const wsap_lsp_workspace_edit *edit)
{
    wsap_tab *tab = wsap_ide_active_tab(ide);
    if (!tab || !source || !source->doc || !edit || tab->editor != source ||
        ide->modal_kind != WSAP_MODAL_NONE) return;
    if (!edit->entry_count) {
        wsap_ide_show_toast(ide, "No occurrences to rename", NULL);
        return;
    }
    size_t count = 0, failed = 0;
    grouped_file_edits *groups = group_workspace_edit(edit, &count, &failed);
    struct rename_review *review = calloc(1, sizeof(*review));
    bool ready = false;
    if (review && count && !failed && count <= RENAME_MAX_FILES) {
        review->ide = ide;
        review->source = tab->id;
        review->revision = editor_document_revision(source->doc);
        ready = prepare_rename(review, groups, count);
    }
    free_grouped_file_edits(groups, count);
    if (!ready) {
        if (review) destroy_rename(review);
        wsap_ide_show_toast(ide, count > RENAME_MAX_FILES ? "Rename exceeds 256 files" :
                            "Cannot rename. Check for changed, unsupported, or out-of-project files.", NULL);
        return;
    }
    if (count == 1 && review->files[0].tab_id == tab->id) {
        apply_rename(review, 0);
        destroy_rename(review);
        return;
    }
    char message[160];
    snprintf(message, sizeof(message), "%zu edit%s in %zu file%s. Applied changes remain unsaved in open tabs.",
             review->changes, review->changes == 1 ? "" : "s", count, count == 1 ? "" : "s");
    if (!wsap_review_open(ide, "Review Rename", message, "Apply Rename", (struct wsap_review_source){
            .data = review, .count = count, .icon = WSAP_ICON_FILE_CODE, .describe = describe_rename,
            .preview = preview_rename, .apply = apply_rename, .destroy = destroy_rename,
        })) wsap_ide_show_toast(ide, "Could not preview the rename", NULL);
}
