#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700

#include "ui/lsp_edits.h"
#include "ui/dispatch.h"
#include "ui/change_preview.h"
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
    if (!text || !edits || !count) return NULL;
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

static bool apply_edits_to_document(struct editor_document *doc, struct wsap_cursors *cursors,
                                    const wsap_lsp_text_edit *edits, size_t count)
{
    if (!doc) return false;
    size_t used = 0;
    struct editor_replacement *items = wsap_lsp_plan_edits(editor_document_text(doc), edits, count,
                                                      &used, NULL);
    if (!items) return false;
    bool ok = !used || editor_document_replace_many(doc, items, used);
    if (ok && cursors) {
        for (size_t i = 0; i < cursors->count; ++i) {
            struct wsap_cursor *cursor = &cursors->items[i];
            cursor->head = map_position(cursor->head, items, used);
            cursor->anchor = map_position(cursor->anchor, items, used);
            cursor->has_preferred_col = false;
        }
        wsap_cursors_normalize(cursors, doc);
    }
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
        size_t need = g->count + ent->edit_count;
        if (need > g->cap) {
            size_t ncap = g->cap ? g->cap : 8u;
            while (ncap < need) {
                ncap *= 2u;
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

/* Previews one file by applying its edits to a copy. */
static bool preview_file_edits(wsap_ide *ide, const wsap_editor_view *active, const grouped_file_edits *g,
                               bool only_file, struct wsap_change_preview *out)
{
    bool conflict = false;
    wsap_tab *tab = wsap_ide_find_editor_tab(ide, g->path, &conflict);
    struct editor_document *file = tab ? NULL : editor_document_create();
    if (!tab && (!file || !editor_document_open(file, g->path))) {
        editor_document_destroy(file);
        return false;
    }
    size_t before_len = 0u, after_len = 0u;
    char *before = editor_text_dup(editor_document_text(tab ? tab->editor->doc : file), &before_len);
    editor_document_destroy(file);
    struct editor_document *copy = before ? editor_document_create_snapshot(before, before_len) : NULL;
    char *after = copy && apply_edits_to_document(copy, NULL, g->edits, g->count)
        ? editor_text_dup(editor_document_text(copy), &after_len) : NULL;
    editor_document_destroy(copy);
    if (!after) {
        free(before);
        return false;
    }
    bool here = tab && tab->editor == active;
    enum wsap_lang lang = tab && tab->editor->syntax ? wsap_syntax_lang(tab->editor->syntax)
                                                     : wsap_lang_detect(g->path, NULL);
    const char *name = here && only_file ? NULL
        : wsap_project_relative_path(ide->project, g->path, g->path);
    return wsap_change_preview_add_file(out, name, before, before_len, after, after_len, lang,
                                        active->tab_size);
}

void wsap_preview_code_action(wsap_ide *ide, const wsap_editor_view *ev,
                              const wsap_lsp_workspace_edit *edit, struct wsap_change_preview *out)
{
    size_t count = 0u, failed = 0u;
    grouped_file_edits *groups = edit->entry_count ? group_workspace_edit(edit, &count, &failed) : NULL;
    if (!count) {
        wsap_change_preview_add_row(out, WSAP_ROW_NOTE, "The language server sent no changes to preview.");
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
