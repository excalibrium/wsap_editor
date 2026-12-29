#define _POSIX_C_SOURCE 200809L

#include "ui/dispatch.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wui_tk/platform.h>
#include <yyjson.h>

extern char **environ;

#include "editor/annotations.h"
#include "editor/document.h"
#include "editor/multicursor.h"
#include "editor/position.h"
#include "editor/syntax.h"
#include "editor/text.h"
#include "ide/dap.h"
#include "ide/git.h"
#include "ide/keymap.h"
#include "ide/lsp.h"
#include "ide/project.h"
#include "ide/search.h"
#include "ide/settings.h"
#include "ide/tasks.h"
#include "ide/viewers.h"
#include "terminal/terminal.h"
#include "ui/docking.h"
#include "ui/editor_view.h"
#include "ui/editor_vim.h"
#include "ui/git_blame.h"
#include "ui/modals.h"
#include "ui/panels.h"
#include "ui/terminal_view.h"
#include "ui/theme.h"
#include "ui/viewer_widgets.h"

#ifdef WUI_TK_ENABLE_YASL
#include <yasl/yasl.h>
#endif

/* --- JSON argument helpers --- */

static yyjson_doc *parse_arg_doc(const char *arg_json)
{
    if (!arg_json || !arg_json[0]) {
        return NULL;
    }
    return yyjson_read(arg_json, strlen(arg_json), 0);
}

static bool arg_bool(const char *arg_json, const char *key, bool fallback)
{
    yyjson_doc *doc = parse_arg_doc(arg_json);
    if (!doc) {
        return fallback;
    }
    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *val = key && yyjson_is_obj(root) ? yyjson_obj_get(root, key) : root;
    bool result = fallback;
    if (val && yyjson_is_bool(val)) {
        result = yyjson_get_bool(val);
    }
    yyjson_doc_free(doc);
    return result;
}

static int64_t arg_int(const char *arg_json, const char *key, int64_t fallback)
{
    yyjson_doc *doc = parse_arg_doc(arg_json);
    if (!doc) {
        return fallback;
    }
    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *val = key && yyjson_is_obj(root) ? yyjson_obj_get(root, key) : root;
    int64_t result = fallback;
    if (val && yyjson_is_sint(val)) {
        result = yyjson_get_sint(val);
    } else if (val && yyjson_is_uint(val)) {
        uint64_t u = yyjson_get_uint(val);
        if (u <= (uint64_t)INT64_MAX) {
            result = (int64_t)u;
        }
    } else if (val && yyjson_is_real(val)) {
        double d = yyjson_get_real(val);
        if (isfinite(d) && d >= -9223372036854775808.0 && d < 9223372036854775808.0) {
            result = (int64_t)d;
        }
    }
    yyjson_doc_free(doc);
    return result;
}

static bool arg_str(const char *arg_json, const char *key, char *out, size_t cap)
{
    if (!out || cap == 0u) {
        return false;
    }
    out[0] = '\0';
    yyjson_doc *doc = parse_arg_doc(arg_json);
    if (!doc) {
        return false;
    }
    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *val = key && yyjson_is_obj(root) ? yyjson_obj_get(root, key) : root;
    bool ok = false;
    if (val && yyjson_is_str(val)) {
        const char *s = yyjson_get_str(val);
        size_t len = yyjson_get_len(val);
        if (len >= cap) {
            len = cap - 1u;
        }
        memcpy(out, s, len);
        out[len] = '\0';
        ok = true;
    }
    yyjson_doc_free(doc);
    return ok;
}

static enum editor_severity parse_severity_name(const char *name)
{
    if (!name) {
        return EDITOR_SEVERITY_HINT;
    }
    if (strcasecmp(name, "error") == 0) {
        return EDITOR_SEVERITY_ERROR;
    }
    if (strcasecmp(name, "warning") == 0) {
        return EDITOR_SEVERITY_WARNING;
    }
    if (strcasecmp(name, "info") == 0 || strcasecmp(name, "information") == 0) {
        return EDITOR_SEVERITY_INFO;
    }
    return EDITOR_SEVERITY_HINT;
}

/* Parses Zed's diagnostic severity filter; smaller enum values are more severe. */
static enum editor_severity arg_max_severity_rank(const char *arg_json)
{
    yyjson_doc *doc = parse_arg_doc(arg_json);
    if (!doc) {
        return EDITOR_SEVERITY_HINT;
    }
    enum editor_severity result = EDITOR_SEVERITY_HINT;
    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *sev = yyjson_is_obj(root) ? yyjson_obj_get(root, "severity") : NULL;
    if (sev && yyjson_is_str(sev)) {
        result = parse_severity_name(yyjson_get_str(sev));
    } else if (sev && yyjson_is_obj(sev)) {
        yyjson_val *min_v = yyjson_obj_get(sev, "min");
        if (min_v && yyjson_is_str(min_v)) {
            result = parse_severity_name(yyjson_get_str(min_v));
        }
    }
    yyjson_doc_free(doc);
    return result;
}

/* --- Small UI, clipboard, and path helpers --- */

static void invalidate_widget(wui_tk_widget *w)
{
    if (w) {
        wui_tk_widget_invalidate_flags(w, WUI_TK_WIDGET_INVALIDATE_PAINT);
    }
}

static void refresh_editor(wsap_ide *ide, wsap_editor_view *ev)
{
    if (!ev) {
        return;
    }
    wsap_caret_reset(&ev->caret);
    wsap_editor_view_scroll_to_caret(ev);
    invalidate_widget(&ev->widget);
    if (ide) {
        wsap_ide_update_statusbar(ide);
    }
}

static void reparse_and_refresh_editor(wsap_ide *ide, wsap_editor_view *ev)
{
    if (!ev) {
        return;
    }
    wsap_editor_view_reparse(ev, false);
    bool notified = wsap_editor_view_notify_change(ev);
    refresh_editor(notified ? NULL : ide, ev);
}

static void copy_text_to_clipboard(wsap_ide *ide, const char *text)
{
    if (!ide || !text || !text[0]) {
        return;
    }
#ifdef WUI_TK_ENABLE_YASL
    if (ide->window) {
        wui_tk_yasl_window_copy(ide->window, WUI_TK_YASL_CLIPBOARD, text);
    }
#endif
}

void wsap_dispatch_copy_text(void *ud, const char *text)
{
    copy_text_to_clipboard(ud, text);
}

static void request_clipboard_paste(wsap_ide *ide)
{
#ifdef WUI_TK_ENABLE_YASL
    if (ide && ide->window) {
        wui_tk_yasl_window_paste(ide->window, WUI_TK_YASL_CLIPBOARD);
    }
#else
    (void)ide;
#endif
}

static const char *active_file_path(const wsap_ide *ide)
{
    const wsap_tab *tab = wsap_ide_active_tab(ide);
    if (tab && tab->path && tab->path[0]) {
        return tab->path;
    }
    const wsap_editor_view *ev = wsap_ide_active_editor(ide);
    if (ev && ev->doc) {
        const char *p = editor_document_path(ev->doc);
        if (p && p[0]) {
            return p;
        }
    }
    return NULL;
}

static const char *primary_root_path(const wsap_ide *ide)
{
    if (!ide || !ide->project || wsap_project_root_count(ide->project) == 0u) {
        return NULL;
    }
    return wsap_project_root_path(ide->project, 0u);
}

static const char *path_relative_to(const char *path, const char *base)
{
    if (!path || !base || !base[0]) {
        return path;
    }
    size_t blen = strlen(base);
    if (strncmp(path, base, blen) == 0) {
        const char *rel = path + blen;
        if (*rel == '\0') {
            return ".";
        }
        if (*rel == '/') {
            while (*rel == '/') {
                rel++;
            }
            return rel;
        }
    }
    return path;
}

static const char *basename_of_path(const char *path)
{
    if (!path || !path[0]) {
        return "Untitled";
    }
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static void parent_dir_of(const char *path, char *out, size_t cap)
{
    if (!out || cap == 0u) {
        return;
    }
    out[0] = '\0';
    if (!path || !path[0]) {
        return;
    }
    const char *slash = strrchr(path, '/');
    if (!slash) {
        snprintf(out, cap, ".");
        return;
    }
    size_t len = (size_t)(slash - path);
    if (len == 0u) {
        snprintf(out, cap, "/");
        return;
    }
    if (len >= cap) {
        len = cap - 1u;
    }
    memcpy(out, path, len);
    out[len] = '\0';
}

static uint32_t cursor_line(const wsap_editor_view *ev)
{
    if (!ev || !ev->doc) {
        return 0u;
    }
    const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
    uint32_t line = 0u;
    editor_text_locate(editor_document_text(ev->doc), pc ? pc->head : 0u, &line, NULL);
    return line;
}

static void jump_editor_to_line(wsap_ide *ide, wsap_editor_view *ev, uint32_t line)
{
    if (!ev || !ev->doc) {
        return;
    }
    struct editor_line li;
    if (editor_text_line(editor_document_text(ev->doc), line, &li)) {
        wsap_cursors_snapshot_push(&ev->cursors);
        wsap_cursors_set(&ev->cursors, li.start, li.start);
        refresh_editor(ide, ev);
    }
}

static void sync_docks(wsap_ide *ide)
{
    wui_tk_widget *edges[WSAP_DOCK_COUNT] = {
        [WSAP_DOCK_LEFT] = ide->dock_left, [WSAP_DOCK_RIGHT] = ide->dock_right,
        [WSAP_DOCK_BOTTOM] = ide->dock_bottom, [WSAP_DOCK_TOP] = ide->dock_top,
    };
    for (int d = 0; d < WSAP_DOCK_COUNT; ++d)
        wui_tk_widget_set_hidden(edges[d], !wsap_dock_is_open(ide, d));
    if (ide->window) wui_tk_yasl_ui_relayout(ide->window);
}

static void resize_single_dock(wsap_ide *ide, int slot, int delta_px, bool reset)
{
    if (!ide || slot < 0 || slot >= WSAP_DOCK_CAP) return;
    if (wsap_is_float(slot)) {
        wsap_floating_dock *f = &ide->floating[slot - WSAP_DOCK_COUNT];
        if (!ide->dock_panel_count[slot]) return;
        wui_tk_vec2i size = reset ? (wui_tk_vec2i){480, 360} : f->size;
        if (!reset) {
            size.x = (int)fmaxf(252, fminf(16384, (float)size.x + delta_px));
            size.y = (int)fmaxf(160, fminf(16384, (float)size.y + delta_px));
        }
        if (f->window && yasl_surface_request_size(wui_tk_yasl_window_surface(f->window),
                                                   size.x, size.y) != 0) return;
        f->size = size;
    } else if (slot == WSAP_DOCK_BOTTOM) {
        wsap_ide_resize_bottom_dock(ide, delta_px, reset);
    } else if (slot == WSAP_DOCK_TOP) {
        ide->top_dock_height = reset ? WSAP_BOTTOM_DOCK_DEFAULT_HEIGHT
            : fmaxf(WSAP_BOTTOM_DOCK_MIN_HEIGHT, ide->top_dock_height + delta_px);
    } else {
        float *width = slot == WSAP_DOCK_LEFT ? &ide->settings.left_dock_width
                                              : &ide->settings.right_dock_width;
        *width = reset ? (slot == WSAP_DOCK_LEFT ? 280.0f : 300.0f)
                       : fmaxf(180, fminf(620, *width + delta_px));
    }
    if (!wsap_is_float(slot)) {
        wsap_ide_sync_dock_sizes(ide);
        if (ide->window) wui_tk_yasl_ui_relayout(ide->window);
    }
    wsap_ide_mark_session_dirty(ide);
}

static void resize_open_docks(wsap_ide *ide, int delta_px, bool reset)
{
    for (int d = 0; d < WSAP_DOCK_CAP; ++d)
        if (wsap_dock_is_open(ide, d)) resize_single_dock(ide, d, delta_px, reset);
}

static void apply_editor_font_size(wsap_ide *ide, float delta, bool reset)
{
    if (!ide) {
        return;
    }
    if (ide->focus_part == WSAP_FOCUS_TERMINAL) {
        wsap_settings_zoom_terminal(&ide->settings, reset ? 0.0f : delta);
    } else {
        wsap_settings_zoom_buffer(&ide->settings, reset ? 0.0f : delta);
    }
    wsap_ide_sync_fonts(ide);
    wsap_panels_refresh_settings(ide);
    wsap_ide_update_statusbar(ide);
}

static void apply_ui_font_size(wsap_ide *ide, float delta, bool reset)
{
    if (!ide) {
        return;
    }
    wsap_settings_zoom_ui(&ide->settings, reset ? 0.0f : delta);
    wsap_ide_refresh_style(ide);
    wsap_panels_refresh_settings(ide);
}

static void apply_syntax_selection(wsap_ide *ide, wsap_editor_view *ev,
                                   uint32_t s, uint32_t e)
{
    wsap_cursors_snapshot_push(&ev->cursors);
    wsap_cursors_set(&ev->cursors, s, e);
    refresh_editor(ide, ev);
}

/* --- Folding helpers --- */

static bool copy_syntax_folds(struct wsap_syntax *syn,
                              struct wsap_syntax_fold **out, size_t *out_count)
{
    *out = NULL;
    *out_count = 0u;
    if (!syn) {
        return false;
    }
    size_t total = wsap_syntax_folds(syn, NULL, 0u);
    if (total == 0u) {
        return false;
    }
    struct wsap_syntax_fold *buf = malloc(total * sizeof(*buf));
    if (!buf) {
        return false;
    }
    *out_count = wsap_syntax_folds(syn, buf, total);
    *out = buf;
    return *out_count > 0u;
}

static void unfold_matching_lines(wsap_editor_view *ev, uint32_t lo, uint32_t hi,
                                  bool contained_only)
{
    if (!ev || !ev->folds) {
        return;
    }
    size_t count = editor_folds_count(ev->folds);
    if (count == 0u) {
        return;
    }
    struct kept_fold {
        uint32_t start;
        uint32_t end;
        char *label;
    };
    struct kept_fold *kept = calloc(count, sizeof(*kept));
    if (!kept) {
        return;
    }
    size_t nkept = 0u;
    for (size_t i = 0u; i < count; i++) {
        struct editor_fold_range r;
        if (!editor_folds_get(ev->folds, i, &r)) {
            continue;
        }
        bool drop = contained_only
            ? (r.start_line >= lo && r.end_line <= hi)
            : (r.start_line <= hi && r.end_line >= lo);
        if (!drop) {
            kept[nkept].start = r.start_line;
            kept[nkept].end = r.end_line;
            kept[nkept].label = r.label ? strdup(r.label) : NULL;
            nkept++;
        }
    }
    editor_folds_clear(ev->folds);
    for (size_t i = 0u; i < nkept; i++) {
        editor_folds_add(ev->folds, kept[i].start, kept[i].end, kept[i].label);
        free(kept[i].label);
    }
    free(kept);
    editor_folds_normalize(ev->folds);
    invalidate_widget(&ev->widget);
}

static bool find_enclosing_syntax_fold(struct wsap_syntax *syn, uint32_t line,
                                       struct wsap_syntax_fold *out)
{
    struct wsap_syntax_fold *sfolds = NULL;
    size_t count = 0u;
    if (!copy_syntax_folds(syn, &sfolds, &count)) {
        return false;
    }
    bool found = false;
    uint32_t best_span = UINT32_MAX;
    for (size_t i = 0u; i < count; i++) {
        if (sfolds[i].start_line <= line && sfolds[i].end_line >= line &&
            sfolds[i].end_line > sfolds[i].start_line) {
            uint32_t span = sfolds[i].end_line - sfolds[i].start_line;
            if (span < best_span) {
                best_span = span;
                *out = sfolds[i];
                found = true;
            }
        }
    }
    free(sfolds);
    return found;
}

static void fold_recursive_at_caret(wsap_editor_view *ev)
{
    if (!ev || !ev->folds || !ev->syntax) {
        return;
    }
    struct wsap_syntax_fold enc;
    if (!find_enclosing_syntax_fold(ev->syntax, cursor_line(ev), &enc)) {
        return;
    }
    struct wsap_syntax_fold *sfolds = NULL;
    size_t count = 0u;
    if (!copy_syntax_folds(ev->syntax, &sfolds, &count)) {
        return;
    }
    for (size_t i = 0u; i < count; i++) {
        if (sfolds[i].start_line >= enc.start_line &&
            sfolds[i].end_line <= enc.end_line &&
            sfolds[i].end_line > sfolds[i].start_line) {
            editor_folds_add(ev->folds, sfolds[i].start_line, sfolds[i].end_line, NULL);
        }
    }
    free(sfolds);
    editor_folds_normalize(ev->folds);
    invalidate_widget(&ev->widget);
}

static void unfold_recursive_at_caret(wsap_editor_view *ev)
{
    if (!ev || !ev->folds || !ev->syntax) {
        return;
    }
    struct wsap_syntax_fold enc;
    if (find_enclosing_syntax_fold(ev->syntax, cursor_line(ev), &enc)) {
        unfold_matching_lines(ev, enc.start_line, enc.end_line, true);
    } else {
        uint32_t ln = cursor_line(ev);
        unfold_matching_lines(ev, ln, ln, false);
    }
}

/* --- LSP completion, code action, and signature caches --- */

typedef struct dispatch_lsp_cache {
    const wsap_ide *ide;
    /* Completion staleness tracking (keyed to active view, document revision, and caret). */
    int64_t comp_req_id;
    bool comp_in_flight;
    bool comp_explicit;
    wsap_editor_view *comp_ev;
    const struct editor_document *comp_doc;
    uint64_t comp_rev;
    uint64_t comp_caret;
    /* Cached code-action workspace edits indexed by wsap_popup_item.user_index. */
    wsap_lsp_workspace_edit *ca_edits;
    size_t ca_count;
    wsap_editor_view *ca_ev;
    const struct editor_document *ca_doc;
    uint64_t ca_rev;
    /* Unanswered requests, one per server. An id of 0 marks a free entry. */
    struct {
        uint64_t session_id;
        int64_t id;
    } ca_pending[2];
    /* Cached signature help entries for next/previous cycling without re-requesting. */
    char **sig_labels;
    char **sig_docs;
    size_t sig_count;
    size_t sig_active;
    wsap_editor_view *sig_ev;
    const struct editor_document *sig_doc;
    uint64_t sig_rev;
    /* prepareRename staleness tracking (zero per-request heap allocation). */
    int64_t prep_req_id;
    bool prep_in_flight;
    wsap_editor_view *prep_ev;
    const struct editor_document *prep_doc;
    uint64_t prep_rev;
    uint64_t prep_caret;
    /* Async Git remote operation and logpoint prompt state. */
    wsap_ide *mut_ide;
    wsap_git_async_job *git_job;
    wui_tk_widget *git_ticker;
    wsap_editor_view *log_bp_ev;
    const struct editor_document *log_bp_doc;
    uint32_t log_bp_line;
} dispatch_lsp_cache;

#define WSAP_DISPATCH_CACHE_SLOTS 4u

static dispatch_lsp_cache g_lsp_caches[WSAP_DISPATCH_CACHE_SLOTS];
static bool g_lsp_cache_atexit_registered;

static void free_workspace_edit_copy(wsap_lsp_workspace_edit *we)
{
    if (!we) {
        return;
    }
    for (size_t i = 0u; i < we->entry_count; i++) {
        wsap_lsp_workspace_edit_entry *ent = &we->entries[i];
        free(ent->uri);
        for (size_t j = 0u; j < ent->edit_count; j++) {
            free(ent->edits[j].new_text);
        }
        free(ent->edits);
    }
    free(we->entries);
    memset(we, 0, sizeof(*we));
}

static bool clone_workspace_edit(const wsap_lsp_workspace_edit *src,
                                 wsap_lsp_workspace_edit *dst)
{
    memset(dst, 0, sizeof(*dst));
    if (!src || src->entry_count == 0u || !src->entries) {
        return true;
    }
    dst->entries = calloc(src->entry_count, sizeof(*dst->entries));
    if (!dst->entries) {
        return false;
    }
    dst->entry_count = src->entry_count;
    for (size_t i = 0u; i < src->entry_count; i++) {
        const wsap_lsp_workspace_edit_entry *se = &src->entries[i];
        wsap_lsp_workspace_edit_entry *de = &dst->entries[i];
        de->uri = se->uri ? strdup(se->uri) : NULL;
        if (se->uri && !de->uri) {
            free_workspace_edit_copy(dst);
            return false;
        }
        if (se->edit_count > 0u && se->edits) {
            de->edits = calloc(se->edit_count, sizeof(*de->edits));
            if (!de->edits) {
                free_workspace_edit_copy(dst);
                return false;
            }
            de->edit_count = se->edit_count;
            for (size_t j = 0u; j < se->edit_count; j++) {
                de->edits[j].range = se->edits[j].range;
                if (se->edits[j].new_text) {
                    de->edits[j].new_text = strdup(se->edits[j].new_text);
                    if (!de->edits[j].new_text) {
                        free_workspace_edit_copy(dst);
                        return false;
                    }
                }
            }
        }
    }
    return true;
}

static void clear_code_action_cache(dispatch_lsp_cache *slot)
{
    if (!slot) {
        return;
    }
    for (size_t i = 0u; i < slot->ca_count; i++) {
        free_workspace_edit_copy(&slot->ca_edits[i]);
    }
    free(slot->ca_edits);
    slot->ca_edits = NULL;
    slot->ca_count = 0u;
    slot->ca_ev = NULL;
    slot->ca_doc = NULL;
    slot->ca_rev = 0u;
    memset(slot->ca_pending, 0, sizeof(slot->ca_pending));
}

static void clear_signature_cache(dispatch_lsp_cache *slot)
{
    if (!slot) {
        return;
    }
    for (size_t i = 0u; i < slot->sig_count; i++) {
        free(slot->sig_labels[i]);
        free(slot->sig_docs[i]);
    }
    free(slot->sig_labels);
    free(slot->sig_docs);
    slot->sig_labels = NULL;
    slot->sig_docs = NULL;
    slot->sig_count = 0u;
    slot->sig_active = 0u;
    slot->sig_ev = NULL;
    slot->sig_doc = NULL;
    slot->sig_rev = 0u;
}

static void reset_dispatch_slot(dispatch_lsp_cache *slot, bool destroy_ticker)
{
    if (!slot) {
        return;
    }
    clear_code_action_cache(slot);
    clear_signature_cache(slot);
    if (slot->git_ticker) {
        wui_tk_widget *tw = slot->git_ticker;
        slot->git_ticker = NULL;
        if (destroy_ticker) {
            tw->userdata = NULL;
            if (tw->impl.surface) {
                wui_tk_surface_remove_overlay(tw->impl.surface, tw);
            }
            wui_tk_widget_destroy(tw);
        }
    }
    if (slot->git_job) {
        wsap_git_async_destroy(slot->git_job);
        slot->git_job = NULL;
    }
    slot->ide = NULL;
    slot->mut_ide = NULL;
    slot->comp_in_flight = false;
    slot->prep_in_flight = false;
    slot->log_bp_ev = NULL;
    slot->log_bp_doc = NULL;
}

static void cleanup_dispatch_lsp_caches(void)
{
    for (size_t i = 0u; i < WSAP_DISPATCH_CACHE_SLOTS; i++) {
        reset_dispatch_slot(&g_lsp_caches[i], false);
    }
}

void wsap_dispatch_cleanup_ide(const wsap_ide *ide)
{
    if (!ide) {
        return;
    }
    for (size_t i = 0u; i < WSAP_DISPATCH_CACHE_SLOTS; i++) {
        if (g_lsp_caches[i].ide == ide) {
            reset_dispatch_slot(&g_lsp_caches[i], true);
        }
    }
}

static dispatch_lsp_cache *dispatch_cache_for(const wsap_ide *ide)
{
    if (!ide) {
        return NULL;
    }
    if (!g_lsp_cache_atexit_registered) {
        atexit(cleanup_dispatch_lsp_caches);
        g_lsp_cache_atexit_registered = true;
    }
    dispatch_lsp_cache *empty = NULL;
    for (size_t i = 0u; i < WSAP_DISPATCH_CACHE_SLOTS; i++) {
        if (g_lsp_caches[i].ide == ide) {
            return &g_lsp_caches[i];
        }
        if (!empty && !g_lsp_caches[i].ide) {
            empty = &g_lsp_caches[i];
        }
    }
    if (!empty) {
        empty = &g_lsp_caches[0];
        reset_dispatch_slot(empty, true);
    }
    empty->ide = ide;
    return empty;
}

static void copy_str_trunc(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0u) {
        return;
    }
    dst[0] = '\0';
    if (!src) {
        return;
    }
    size_t len = strlen(src);
    if (len >= cap) {
        len = cap - 1u;
        /* Back up across trailing UTF-8 continuation bytes so codepoints stay intact. */
        while (len > 0u && ((unsigned char)src[len] & 0xC0u) == 0x80u) {
            len--;
        }
    }
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static bool is_ident_byte(unsigned char c)
{
    return isalnum(c) || c == '_';
}

static void apply_workspace_edit(wsap_ide *ide, const wsap_lsp_workspace_edit *we);

static void popup_accept_cb(void *ud, enum wsap_popup_mode mode,
                            const struct wsap_popup_item *item,
                            bool replace_word)
{
    wsap_ide *ide = ud;
    if (!ide || !item) {
        return;
    }
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    if (!ev || !ev->doc) {
        return;
    }
    if (mode == WSAP_POPUP_COMPLETIONS) {
        if (ev->read_only) {
            return;
        }
        const char *ins = item->insert_text[0] ? item->insert_text : item->label;
        const struct editor_text *txt = editor_document_text(ev->doc);
        uint64_t tlen = editor_text_length(txt);
        uint64_t start = 0u;
        uint64_t end = 0u;
        if (item->has_edit) {
            start = item->edit_start <= tlen ? (uint64_t)item->edit_start : tlen;
            end = item->edit_end <= tlen ? (uint64_t)item->edit_end : tlen;
            if (end < start) {
                end = start;
            }
        } else {
            const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
            uint64_t head = (pc && pc->head <= tlen) ? pc->head : tlen;
            start = head;
            end = head;
            uint64_t back_limit = head > 256u ? head - 256u : 0u;
            while (start > back_limit) {
                char ch = 0;
                if (editor_text_copy(txt, start - 1u, 1u, &ch) != 1u ||
                    !is_ident_byte((unsigned char)ch)) {
                    break;
                }
                start--;
            }
            if (replace_word) {
                uint64_t fwd_limit = tlen - head > 256u ? head + 256u : tlen;
                while (end < fwd_limit) {
                    char ch = 0;
                    if (editor_text_copy(txt, end, 1u, &ch) != 1u ||
                        !is_ident_byte((unsigned char)ch)) {
                        break;
                    }
                    end++;
                }
            }
        }
        size_t ins_len = strlen(ins);
        editor_document_break_undo(ev->doc);
        editor_document_replace(ev->doc, start, end - start, ins, ins_len);
        uint64_t caret = start + (uint64_t)ins_len;
        wsap_cursors_set(&ev->cursors, caret, caret);
        reparse_and_refresh_editor(ide, ev);
        return;
    }
    if (mode == WSAP_POPUP_CODE_ACTIONS) {
        dispatch_lsp_cache *slot = dispatch_cache_for(ide);
        if (!slot || item->user_index < 0 ||
            (size_t)item->user_index >= slot->ca_count) {
            return;
        }
        if (slot->ca_ev != ev || slot->ca_doc != ev->doc ||
            editor_document_revision(ev->doc) != slot->ca_rev) {
            clear_code_action_cache(slot);
            wsap_ide_show_toast(ide, "Code action is stale; reopen to refresh", NULL);
            return;
        }
        wsap_lsp_workspace_edit edit = slot->ca_edits[item->user_index];
        memset(&slot->ca_edits[item->user_index], 0, sizeof(edit));
        if (edit.entry_count > 0u) {
            apply_workspace_edit(ide, &edit);
        } else {
            wsap_ide_show_toast(ide, "Code action has no workspace edit", NULL);
        }
        free_workspace_edit_copy(&edit);
        clear_code_action_cache(slot);
    }
}

/* --- Word completion helper (no LSP fallback) --- */

static void show_word_completions(wsap_ide *ide, wsap_editor_view *ev)
{
    if (!ev || !ev->doc) {
        return;
    }
    size_t len = 0u;
    char *text = editor_text_dup(editor_document_text(ev->doc), &len);
    if (!text) {
        return;
    }
    const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
    size_t head = pc ? (size_t)pc->head : 0u;
    if (head > len) {
        head = len;
    }
    size_t pstart = head;
    while (pstart > 0u && is_ident_byte((unsigned char)text[pstart - 1u])) {
        pstart--;
    }
    size_t plen = head - pstart;
    struct wsap_popup_item items[32];
    size_t seen = 0u;
    size_t i = 0u;
    while (i < len && seen < 32u) {
        while (i < len && !is_ident_byte((unsigned char)text[i])) {
            i++;
        }
        size_t ws = i;
        while (i < len && is_ident_byte((unsigned char)text[i])) {
            i++;
        }
        size_t wlen = i - ws;
        if (wlen <= plen || wlen == 0u || wlen > 63u) {
            continue;
        }
        if (plen > 0u && memcmp(text + ws, text + pstart, plen) != 0) {
            continue;
        }
        if (ws == pstart) {
            continue;
        }
        char word[64];
        memcpy(word, text + ws, wlen);
        word[wlen] = '\0';
        bool dup = false;
        for (size_t j = 0u; j < seen; j++) {
            if (strcmp(items[j].label, word) == 0) {
                dup = true;
                break;
            }
        }
        if (dup) {
            continue;
        }
        memset(&items[seen], 0, sizeof(items[seen]));
        copy_str_trunc(items[seen].label, sizeof(items[seen].label), word);
        copy_str_trunc(items[seen].insert_text, sizeof(items[seen].insert_text), word);
        copy_str_trunc(items[seen].filter_text, sizeof(items[seen].filter_text), word);
        copy_str_trunc(items[seen].detail, sizeof(items[seen].detail), "word");
        items[seen].user_index = (int32_t)seen;
        seen++;
    }
    free(text);
    if (seen > 0u) {
        wsap_editor_view_show_items(ev, WSAP_POPUP_COMPLETIONS, items, seen,
                                    popup_accept_cb, ide);
    } else {
        wsap_ide_show_toast(ide, "No word completions found", NULL);
    }
}

/* --- LSP helpers and response callbacks --- */

static const char *active_lang_name(const wsap_editor_view *ev)
{
    if (!ev || !ev->syntax) {
        return "Plain Text";
    }
    return wsap_lang_name(wsap_syntax_lang(ev->syntax));
}

static bool lsp_ready_or_toast(wsap_ide *ide, const wsap_editor_view *ev)
{
    if (ide->lsp && wsap_lsp_is_alive(ide->lsp)) {
        return true;
    }
    char msg[160];
    snprintf(msg, sizeof(msg), "No active language server for %s", active_lang_name(ev));
    wsap_ide_show_toast(ide, msg, NULL);
    return false;
}

static bool active_lsp_pos(const wsap_editor_view *ev, char **out_uri,
                           wsap_lsp_position *out_pos)
{
    if (!ev || !ev->doc) {
        return false;
    }
    const char *path = editor_document_path(ev->doc);
    if (!path || !path[0]) {
        return false;
    }
    char *uri = wsap_lsp_path_to_uri(path);
    if (!uri) {
        return false;
    }
    const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
    struct editor_position ep = { 0 };
    if (!editor_text_position(editor_document_text(ev->doc),
                              pc ? pc->head : 0u, EDITOR_COLUMN_UTF16, &ep)) {
        free(uri);
        return false;
    }
    *out_uri = uri;
    out_pos->line = ep.line;
    out_pos->character = ep.character;
    return true;
}

static bool active_lsp_range(const wsap_editor_view *ev, char **out_uri,
                             wsap_lsp_range *out_range)
{
    if (!ev || !ev->doc) {
        return false;
    }
    const char *path = editor_document_path(ev->doc);
    if (!path || !path[0]) {
        return false;
    }
    char *uri = wsap_lsp_path_to_uri(path);
    if (!uri) {
        return false;
    }
    const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
    uint64_t s = pc ? wsap_cursor_start(*pc) : 0u;
    uint64_t e = pc ? wsap_cursor_end(*pc) : 0u;
    if (s == e) {
        struct editor_line li;
        uint32_t ln = cursor_line(ev);
        if (editor_text_line(editor_document_text(ev->doc), ln, &li)) {
            s = li.start;
            e = li.start + li.length;
        }
    }
    struct editor_position ps = { 0 }, pe = { 0 };
    editor_text_position(editor_document_text(ev->doc), s, EDITOR_COLUMN_UTF16, &ps);
    editor_text_position(editor_document_text(ev->doc), e, EDITOR_COLUMN_UTF16, &pe);
    *out_uri = uri;
    out_range->start = (wsap_lsp_position){ ps.line, ps.character };
    out_range->end = (wsap_lsp_position){ pe.line, pe.character };
    return true;
}

struct resolved_lsp_edit {
    uint64_t start;
    uint64_t end;
    size_t orig_index;
    const char *text;
};

static int resolved_lsp_edit_cmp(const void *a, const void *b)
{
    const struct resolved_lsp_edit *ea = a;
    const struct resolved_lsp_edit *eb = b;
    if (ea->start != eb->start) {
        return (ea->start > eb->start) ? -1 : 1;
    }
    if (ea->end != eb->end) {
        return (ea->end > eb->end) ? -1 : 1;
    }
    if (ea->orig_index != eb->orig_index) {
        return (ea->orig_index > eb->orig_index) ? -1 : 1;
    }
    return 0;
}

static uint64_t lsp_pos_to_byte_offset_clamped(const struct editor_text *txt,
                                               wsap_lsp_position pos)
{
    uint64_t off = 0u;
    struct editor_position ep = { pos.line, pos.character };
    if (editor_text_offset_at(txt, ep, EDITOR_COLUMN_UTF16, &off)) {
        return off;
    }
    uint32_t lc = editor_text_line_count(txt);
    if (lc == 0u) {
        return 0u;
    }
    if (pos.line >= lc) {
        return editor_text_length(txt);
    }
    struct editor_line li;
    if (editor_text_line(txt, pos.line, &li)) {
        return li.start + li.length;
    }
    return editor_text_length(txt);
}

static bool apply_edits_to_document(struct editor_document *doc,
                                    const wsap_lsp_text_edit *edits,
                                    size_t count)
{
    if (!doc || !edits || count == 0u) {
        return false;
    }
    struct resolved_lsp_edit *arr = calloc(count, sizeof(*arr));
    if (!arr) {
        return false;
    }
    const struct editor_text *txt = editor_document_text(doc);
    for (size_t i = 0u; i < count; i++) {
        uint64_t s = lsp_pos_to_byte_offset_clamped(txt, edits[i].range.start);
        uint64_t e = lsp_pos_to_byte_offset_clamped(txt, edits[i].range.end);
        if (e < s) {
            e = s;
        }
        arr[i].start = s;
        arr[i].end = e;
        arr[i].orig_index = i;
        arr[i].text = edits[i].new_text ? edits[i].new_text : "";
    }
    qsort(arr, count, sizeof(*arr), resolved_lsp_edit_cmp);
    editor_document_break_undo(doc);
    bool ok = true;
    for (size_t i = 0u; i < count; i++) {
        size_t tlen = strlen(arr[i].text);
        if (!editor_document_replace(doc, arr[i].start, arr[i].end - arr[i].start,
                                     arr[i].text, tlen)) {
            ok = false;
        }
    }
    free(arr);
    return ok;
}

static void apply_lsp_edits_to_doc(wsap_ide *ide, wsap_editor_view *ev,
                                   const wsap_lsp_text_edit *edits, size_t count)
{
    if (!ev || !ev->doc || !edits || count == 0u) {
        return;
    }
    if (!apply_edits_to_document(ev->doc, edits, count)) {
        return;
    }
    wsap_cursors_normalize(&ev->cursors, ev->doc);
    reparse_and_refresh_editor(ide, ev);
}

static void collect_open_editors_for_path(wsap_pane_node *node, const char *path,
                                          wsap_editor_view **out, size_t cap,
                                          size_t *count)
{
    if (!node || !path || !out || *count >= cap) {
        return;
    }
    if (node->pane) {
        for (size_t i = 0u; i < node->pane->tab_count && *count < cap; i++) {
            wsap_tab *t = node->pane->tabs[i];
            if (!t || !t->editor || !t->editor->doc) {
                continue;
            }
            const char *dp = editor_document_path(t->editor->doc);
            if (dp && strcmp(dp, path) == 0) {
                out[(*count)++] = t->editor;
            }
        }
    }
    collect_open_editors_for_path(node->first, path, out, cap, count);
    collect_open_editors_for_path(node->second, path, out, cap, count);
}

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

static void apply_workspace_edit(wsap_ide *ide, const wsap_lsp_workspace_edit *we)
{
    if (!ide || !we || we->entry_count == 0u || !we->entries) {
        if (ide) {
            wsap_ide_show_toast(ide, "No edits to apply", NULL);
        }
        return;
    }

    /* Group entries by resolved file path so duplicate entries in changes and
     * documentChanges resolve offsets against the same original snapshot. */
    grouped_file_edits *groups = calloc(we->entry_count, sizeof(*groups));
    if (!groups) {
        wsap_ide_show_toast(ide, "LSP edit failed (out of memory)", NULL);
        return;
    }
    size_t gcount = 0u;
    size_t failed_files = 0u;

    for (size_t i = 0u; i < we->entry_count; i++) {
        const wsap_lsp_workspace_edit_entry *ent = &we->entries[i];
        if (!ent->uri || ent->edit_count == 0u || !ent->edits) {
            continue;
        }
        char *path = wsap_lsp_uri_to_path(ent->uri);
        if (!path || !path[0]) {
            free(path);
            failed_files++;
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
                failed_files++;
                continue;
            }
            g->edits = grown;
            g->cap = ncap;
        }
        memcpy(g->edits + g->count, ent->edits, ent->edit_count * sizeof(*g->edits));
        g->count += ent->edit_count;
    }

    size_t applied_edits = 0u;
    size_t touched_files = 0u;
    for (size_t i = 0u; i < gcount; i++) {
        grouped_file_edits *g = &groups[i];
        if (g->count == 0u) {
            continue;
        }
        wsap_editor_view *views[32];
        size_t vcount = 0u;
        collect_open_editors_for_path(ide->pane_root, g->path, views, 32u, &vcount);
        if (vcount > 0u) {
            bool file_ok = true;
            for (size_t vi = 0u; vi < vcount; vi++) {
                bool dup_doc = false;
                for (size_t prev = 0u; prev < vi; prev++) {
                    if (views[prev]->doc == views[vi]->doc) {
                        dup_doc = true;
                        break;
                    }
                }
                if (!dup_doc && !apply_edits_to_document(views[vi]->doc, g->edits, g->count)) {
                    file_ok = false;
                }
                wsap_cursors_normalize(&views[vi]->cursors, views[vi]->doc);
                reparse_and_refresh_editor(ide, views[vi]);
            }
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
            bool ok = apply_edits_to_document(doc, g->edits, g->count) &&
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

static void lsp_completion_cb(const wsap_lsp_response *resp, void *ud)
{
    wsap_ide *ide = ud;
    dispatch_lsp_cache *slot = dispatch_cache_for(ide);
    if (!slot || !resp || !slot->comp_in_flight || resp->id != slot->comp_req_id) {
        return;
    }
    bool explicit_req = slot->comp_explicit;
    slot->comp_in_flight = false;

    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    if (!ev || !ev->doc || ev != slot->comp_ev || ev->doc != slot->comp_doc) {
        return;
    }
    if (editor_document_revision(ev->doc) != slot->comp_rev) {
        return;
    }
    const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
    uint64_t head = pc ? pc->head : 0u;
    if (head != slot->comp_caret) {
        return;
    }
    if (resp->has_error || resp->completion_count == 0u) {
        if (explicit_req) {
            wsap_ide_show_toast(ide, resp->has_error ? "Completion error" : "No completions", NULL);
        } else {
            wsap_editor_view_popup_dismiss(ev);
        }
        return;
    }
    size_t count = resp->completion_count;
    struct wsap_popup_item *items = calloc(count, sizeof(*items));
    if (!items) {
        return;
    }
    const struct editor_text *txt = editor_document_text(ev->doc);
    for (size_t i = 0u; i < count; i++) {
        const wsap_lsp_completion_item *c = &resp->completions[i];
        const char *label = (c->label && c->label[0]) ? c->label : "";
        const char *filter = (c->filter_text && c->filter_text[0]) ? c->filter_text : label;
        const char *ins = (c->has_text_edit && c->text_edit.new_text)
            ? c->text_edit.new_text
            : ((c->insert_text && c->insert_text[0]) ? c->insert_text : label);
        copy_str_trunc(items[i].label, sizeof(items[i].label), label);
        copy_str_trunc(items[i].detail, sizeof(items[i].detail), c->detail);
        copy_str_trunc(items[i].insert_text, sizeof(items[i].insert_text), ins);
        copy_str_trunc(items[i].filter_text, sizeof(items[i].filter_text), filter);
        if (c->has_text_edit && txt) {
            uint64_t s = lsp_pos_to_byte_offset_clamped(txt, c->text_edit.range.start);
            uint64_t e = lsp_pos_to_byte_offset_clamped(txt, c->text_edit.range.end);
            if (e < s) {
                e = s;
            }
            if (s <= UINT32_MAX && e <= UINT32_MAX) {
                items[i].has_edit = true;
                items[i].edit_start = (uint32_t)s;
                items[i].edit_end = (uint32_t)e;
            }
        }
        items[i].kind = c->kind;
        items[i].user_index = (int32_t)i;
    }
    wsap_editor_view_show_items(ev, WSAP_POPUP_COMPLETIONS, items, count,
                                popup_accept_cb, ide);
    free(items);
}

void wsap_dispatch_trigger_completion(struct wsap_ide *ide, char trigger_char,
                                      bool explicit_req)
{
    (void)trigger_char;
    if (!ide) {
        return;
    }
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    if (!ev || !ev->doc || ev->read_only) {
        return;
    }
    if (explicit_req) {
        if (!lsp_ready_or_toast(ide, ev)) {
            return;
        }
    } else if (!ide->lsp || !ide->lsp_initialized || !wsap_lsp_is_alive(ide->lsp)) {
        return;
    }
    dispatch_lsp_cache *slot = dispatch_cache_for(ide);
    if (!slot) {
        return;
    }
    const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
    uint64_t head = pc ? pc->head : 0u;
    uint64_t rev = editor_document_revision(ev->doc);
    if (slot->comp_in_flight && slot->comp_ev == ev && slot->comp_doc == ev->doc &&
        slot->comp_rev == rev && slot->comp_caret == head && !explicit_req) {
        return;
    }
    char *uri = NULL;
    wsap_lsp_position pos = { 0 };
    if (!active_lsp_pos(ev, &uri, &pos)) {
        return;
    }
    int64_t req_id = wsap_lsp_completion(ide->lsp, uri, pos, lsp_completion_cb, ide);
    free(uri);
    if (req_id > 0) {
        slot->comp_req_id = req_id;
        slot->comp_in_flight = true;
        slot->comp_explicit = explicit_req;
        slot->comp_ev = ev;
        slot->comp_doc = ev->doc;
        slot->comp_rev = rev;
        slot->comp_caret = head;
    }
}

static void lsp_hover_cb(const wsap_lsp_response *resp, void *ud)
{
    wsap_ide *ide = ud;
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    if (!ev || !resp) {
        return;
    }
    if (resp->has_error || !resp->hover.markdown || !resp->hover.markdown[0]) {
        wsap_ide_show_toast(ide, "No hover information", NULL);
        return;
    }
    wsap_editor_view_set_popup(ev, "Hover", NULL, resp->hover.markdown, true);
}

static void show_cached_signature(dispatch_lsp_cache *slot)
{
    if (!slot || slot->sig_count == 0u || !slot->sig_ev) {
        return;
    }
    if (slot->sig_active >= slot->sig_count) {
        slot->sig_active = 0u;
    }
    char title[64];
    if (slot->sig_count > 1u) {
        snprintf(title, sizeof(title), "Signature Help (%zu/%zu)",
                 slot->sig_active + 1u, slot->sig_count);
    } else {
        snprintf(title, sizeof(title), "Signature Help");
    }
    const char *label = slot->sig_labels[slot->sig_active]
        ? slot->sig_labels[slot->sig_active] : "";
    wsap_editor_view_set_popup(slot->sig_ev, title, label,
                               slot->sig_docs[slot->sig_active], true);
}

static void lsp_signature_cb(const wsap_lsp_response *resp, void *ud)
{
    wsap_ide *ide = ud;
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    dispatch_lsp_cache *slot = dispatch_cache_for(ide);
    if (!ev || !ev->doc || !resp || !slot) {
        return;
    }
    if (resp->has_error || resp->signature_help.signature_count == 0u) {
        clear_signature_cache(slot);
        wsap_ide_show_toast(ide, "No signature help", NULL);
        return;
    }
    clear_signature_cache(slot);
    size_t count = resp->signature_help.signature_count;
    slot->sig_labels = calloc(count, sizeof(*slot->sig_labels));
    slot->sig_docs = calloc(count, sizeof(*slot->sig_docs));
    if (!slot->sig_labels || !slot->sig_docs) {
        clear_signature_cache(slot);
        return;
    }
    slot->sig_count = count;
    for (size_t i = 0u; i < count; i++) {
        const wsap_lsp_signature_info *sig = &resp->signature_help.signatures[i];
        slot->sig_labels[i] = strdup(sig->label ? sig->label : "");
        slot->sig_docs[i] = (sig->documentation && sig->documentation[0])
            ? strdup(sig->documentation) : NULL;
    }
    int idx = resp->signature_help.active_signature;
    slot->sig_active = (idx >= 0 && (size_t)idx < count) ? (size_t)idx : 0u;
    slot->sig_ev = ev;
    slot->sig_doc = ev->doc;
    slot->sig_rev = editor_document_revision(ev->doc);
    show_cached_signature(slot);
}

static void lsp_location_cb_impl(const wsap_lsp_response *resp, wsap_ide *ide, bool split)
{
    if (!ide || !resp) {
        return;
    }
    if (resp->has_error || resp->location_count == 0u) {
        wsap_ide_show_toast(ide, resp->has_error ? "LSP navigation failed" : "No locations found", NULL);
        return;
    }
    char *path = wsap_lsp_uri_to_path(resp->locations[0].uri);
    if (path) {
        if (split) {
            wsap_ide_split_pane(ide, WSAP_SPLIT_HORIZONTAL, false);
        }
        wsap_ide_open_lsp_location(ide, path, resp->locations[0].range.start);
        free(path);
    }
    if (resp->location_count > 1u) {
        char msg[96];
        snprintf(msg, sizeof(msg), "%zu locations found (jumped to first)",
                 resp->location_count);
        wsap_ide_show_toast(ide, msg, NULL);
    }
}

static void lsp_location_cb(const wsap_lsp_response *resp, void *ud)
{
    lsp_location_cb_impl(resp, (wsap_ide *)ud, false);
}

static void lsp_location_split_cb(const wsap_lsp_response *resp, void *ud)
{
    lsp_location_cb_impl(resp, (wsap_ide *)ud, true);
}

static void lsp_references_cb(const wsap_lsp_response *resp, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide || !resp) {
        return;
    }
    if (resp->has_error) {
        wsap_ide_show_toast(ide, "LSP references request failed", NULL);
        return;
    }
    if (resp->location_count == 0u || !resp->locations) {
        wsap_ide_show_toast(ide, "No references found", NULL);
        return;
    }
    wsap_modals_open_references(ide, resp->locations, resp->location_count);
}

static void lsp_format_cb(const wsap_lsp_response *resp, void *ud)
{
    wsap_ide *ide = ud;
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    if (!ev || !resp) {
        return;
    }
    if (resp->has_error) {
        wsap_ide_show_toast(ide, "Formatting failed", NULL);
        return;
    }
    apply_lsp_edits_to_doc(ide, ev, resp->edits, resp->edit_count);
    wsap_ide_show_toast(ide, resp->edit_count > 0u ? "Formatted buffer" : "Already formatted", NULL);
}

/* Adds the actions of one response to the menu, below those of the server that
 * answered first, and keeps the user's selection. */
static void append_code_actions(wsap_ide *ide, dispatch_lsp_cache *slot, wsap_editor_view *ev,
                                const wsap_lsp_response *resp)
{
    size_t old = slot->ca_count;
    size_t count = old + resp->code_action_count;
    size_t selected = old > 0u ? ev->popup_selected : 0u;
    size_t scroll = old > 0u ? ev->popup_scroll : 0u;
    struct wsap_popup_item *items = calloc(count, sizeof(*items));
    wsap_lsp_workspace_edit *edits = realloc(slot->ca_edits, count * sizeof(*edits));
    if (edits) slot->ca_edits = edits;
    if (!items || !edits) {
        free(items);
        return;
    }
    if (old > 0u) memcpy(items, ev->popup_items, old * sizeof(*items));
    memset(edits + old, 0, (count - old) * sizeof(*edits));
    for (size_t i = old; i < count; i++) {
        const wsap_lsp_code_action_info *ca = &resp->code_actions[i - old];
        copy_str_trunc(items[i].label, sizeof(items[i].label),
                       (ca->title && ca->title[0]) ? ca->title : "Action");
        items[i].user_index = (int32_t)i;
        clone_workspace_edit(&ca->edit, &edits[i]);
    }
    slot->ca_count = count;
    wsap_editor_view_show_items(ev, WSAP_POPUP_CODE_ACTIONS, items, count, popup_accept_cb, ide);
    ev->popup_selected = selected;
    ev->popup_scroll = scroll;
    free(items);
}

static void lsp_code_action_cb(const wsap_lsp_response *resp, void *ud)
{
    wsap_ide *ide = ud;
    dispatch_lsp_cache *slot = dispatch_cache_for(ide);
    if (!resp || !slot) {
        return;
    }
    bool expected = false, waiting = false;
    for (size_t i = 0u; i < 2u; i++) {
        if (slot->ca_pending[i].id > 0 && slot->ca_pending[i].id == resp->id &&
            slot->ca_pending[i].session_id == resp->session_id) {
            slot->ca_pending[i].id = 0;
            expected = true;
        }
        waiting = waiting || slot->ca_pending[i].id > 0;
    }
    if (!expected) {
        return;
    }
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    bool dismissed = slot->ca_count > 0u && ev &&
                     (!ev->popup_visible || ev->popup_mode != WSAP_POPUP_CODE_ACTIONS ||
                      ev->popup_item_count != slot->ca_count);
    if (!ev || ev != slot->ca_ev || ev->doc != slot->ca_doc || dismissed ||
        editor_document_revision(ev->doc) != slot->ca_rev) {
        clear_code_action_cache(slot);
        return;
    }
    if (!resp->has_error && resp->code_action_count > 0u) {
        append_code_actions(ide, slot, ev, resp);
    } else if (!waiting && slot->ca_count == 0u) {
        clear_code_action_cache(slot);
        wsap_ide_show_toast(ide, "No code actions available", NULL);
    }
}

/* Asks every running server for the actions at the primary selection. */
static void request_code_actions(wsap_ide *ide, wsap_editor_view *ev)
{
    wsap_lsp_client *aux = ide->lsp_aux_initialized && wsap_lsp_is_alive(ide->lsp_aux)
        ? ide->lsp_aux : NULL;
    dispatch_lsp_cache *slot = dispatch_cache_for(ide);
    char *uri = NULL;
    wsap_lsp_range range = { 0 };
    if (!slot || (!aux && !lsp_ready_or_toast(ide, ev)) || !active_lsp_range(ev, &uri, &range)) {
        return;
    }
    clear_code_action_cache(slot);
    slot->ca_ev = ev;
    slot->ca_doc = ev->doc;
    slot->ca_rev = editor_document_revision(ev->doc);
    wsap_lsp_client *clients[2] = { wsap_lsp_is_alive(ide->lsp) ? ide->lsp : NULL, aux };
    for (size_t i = 0u; i < 2u; i++) {
        if (clients[i]) {
            slot->ca_pending[i].session_id = wsap_lsp_client_session_id(clients[i]);
            slot->ca_pending[i].id =
                wsap_lsp_code_action(clients[i], uri, range, lsp_code_action_cb, ide);
        }
    }
    free(uri);
}

static void open_rename_prompt_with_selection(wsap_ide *ide, wsap_editor_view *ev)
{
    char *sel = wsap_editor_view_copy_selection(ev);
    if (sel && sel[0]) {
        wsap_modals_open_prompt(ide, WSAP_PROMPT_RENAME_SYMBOL,
                                "Rename Symbol", sel);
        free(sel);
        return;
    }
    free(sel);
    char seed[128] = { 0 };
    if (ev && ev->doc) {
        const struct editor_text *txt = editor_document_text(ev->doc);
        const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
        uint64_t tlen = editor_text_length(txt);
        uint64_t head = (pc && pc->head <= tlen) ? pc->head : tlen;
        uint64_t s = head;
        uint64_t e = head;
        uint64_t min_s = head > 127u ? head - 127u : 0u;
        uint64_t max_e = (tlen - head > 127u) ? head + 127u : tlen;
        char ch = 0;
        while (s > min_s && editor_text_copy(txt, s - 1u, 1u, &ch) == 1u &&
               is_ident_byte((unsigned char)ch)) {
            s--;
        }
        while (e < max_e && editor_text_copy(txt, e, 1u, &ch) == 1u &&
               is_ident_byte((unsigned char)ch)) {
            e++;
        }
        if (e > s) {
            uint64_t want = (e - s < sizeof(seed)) ? (e - s) : (sizeof(seed) - 1u);
            uint64_t got = editor_text_copy(txt, s, want, seed);
            seed[got] = '\0';
        }
    }
    wsap_modals_open_prompt(ide, WSAP_PROMPT_RENAME_SYMBOL,
                            "Rename Symbol", seed);
}

static void lsp_prepare_rename_cb(const wsap_lsp_response *resp, void *ud)
{
    wsap_ide *ide = ud;
    dispatch_lsp_cache *slot = dispatch_cache_for(ide);
    if (!slot || !resp || !slot->prep_in_flight || resp->id != slot->prep_req_id) {
        return;
    }
    slot->prep_in_flight = false;

    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    if (!ev || !ev->doc || ev != slot->prep_ev || ev->doc != slot->prep_doc) {
        return;
    }
    if (editor_document_revision(ev->doc) != slot->prep_rev) {
        return;
    }
    const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
    if ((pc ? pc->head : 0u) != slot->prep_caret) {
        return;
    }
    if (resp->has_error) {
        if (resp->error_code == -32601 || resp->error_code == -32602) {
            open_rename_prompt_with_selection(ide, ev);
        } else {
            wsap_ide_show_toast(ide,
                                (resp->error_message && resp->error_message[0])
                                    ? resp->error_message : "Cannot rename this symbol",
                                NULL);
        }
        return;
    }
    if (!resp->has_prepare_rename_range) {
        wsap_ide_show_toast(ide, "Cannot rename this symbol", NULL);
        return;
    }
    if (resp->prepare_rename_placeholder && resp->prepare_rename_placeholder[0]) {
        wsap_modals_open_prompt(ide, WSAP_PROMPT_RENAME_SYMBOL,
                                "Rename Symbol", resp->prepare_rename_placeholder);
        return;
    }
    const struct editor_text *txt = editor_document_text(ev->doc);
    uint64_t s = lsp_pos_to_byte_offset_clamped(txt, resp->prepare_rename_range.start);
    uint64_t e = lsp_pos_to_byte_offset_clamped(txt, resp->prepare_rename_range.end);
    char seed[128] = { 0 };
    if (e > s) {
        uint64_t want = e - s;
        if (want >= sizeof(seed)) {
            want = sizeof(seed) - 1u;
        }
        uint64_t got = editor_text_copy(txt, s, want, seed);
        seed[got] = '\0';
    }
    wsap_modals_open_prompt(ide, WSAP_PROMPT_RENAME_SYMBOL, "Rename Symbol", seed);
}

static void lsp_workspace_edit_cb(const wsap_lsp_response *resp, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide || !resp) {
        return;
    }
    if (resp->has_error) {
        wsap_ide_show_toast(ide, "LSP edit failed", NULL);
        return;
    }
    apply_workspace_edit(ide, &resp->workspace_edit);
}

/* --- Git helpers --- */

static bool git_status_entry_at(wsap_ide *ide, size_t index, char *path_out,
                                size_t cap, uint32_t *flags_out)
{
    if (!ide || !ide->git) {
        return false;
    }
    wsap_git_status_entry *entries = NULL;
    size_t count = 0u;
    if (wsap_git_status(ide->git, &entries, &count) != WSAP_GIT_OK || count == 0u) {
        wsap_git_status_free(entries, count);
        return false;
    }
    if (index >= count) {
        index = count - 1u;
    }
    bool ok = false;
    if (entries[index].path) {
        snprintf(path_out, cap, "%s", entries[index].path);
        if (flags_out) {
            *flags_out = entries[index].status_flags;
        }
        ok = true;
    }
    wsap_git_status_free(entries, count);
    return ok;
}

static bool git_target_rel_path(wsap_ide *ide, char *out, size_t cap,
                                uint32_t *flags_out)
{
    if (flags_out) {
        *flags_out = 0u;
    }
    if (!ide || !ide->git) {
        return false;
    }
    if (ide->focus_part == WSAP_FOCUS_GIT_PANEL) {
        if (git_status_entry_at(ide, ide->git_selected, out, cap, flags_out)) {
            return true;
        }
    }
    const char *path = active_file_path(ide);
    if (path && path[0]) {
        const char *wd = wsap_git_workdir(ide->git);
        snprintf(out, cap, "%s", path_relative_to(path, wd));
        return true;
    }
    return git_status_entry_at(ide, ide->git_selected, out, cap, flags_out);
}

static void git_toast_err(wsap_ide *ide, const char *prefix, wsap_git_err err)
{
    char msg[256];
    const char *detail = ide && ide->git ? wsap_git_last_error(ide->git) : "";
    if (err == WSAP_GIT_ERR_UNSUPPORTED) {
        snprintf(msg, sizeof(msg), "%s: Git support disabled", prefix);
    } else if (detail && detail[0]) {
        snprintf(msg, sizeof(msg), "%s: %s", prefix, detail);
    } else {
        snprintf(msg, sizeof(msg), "%s (error %d)", prefix, (int)err);
    }
    wsap_ide_show_toast(ide, msg, NULL);
}

static void git_after_change(wsap_ide *ide)
{
    wsap_panels_rebuild_for(ide, WSAP_PANEL_GIT);
    wsap_ide_refresh_git_for_active(ide);
    wsap_ide_update_statusbar(ide);
}

static void git_show_blame(wsap_ide *ide)
{
    if (!ide || !ide->git || !wsap_ide_active_editor(ide)) {
        wsap_ide_show_toast(ide, "No active Git repository or file", NULL);
        return;
    }
    wsap_git_blame bl;
    wsap_git_err err = wsap_ide_blame_current_line(ide, &bl);
    if (err == WSAP_GIT_ERR_NOT_FOUND) {
        if (ide->blame_status_line) wsap_ide_show_toast(ide, NULL, NULL);
        return;
    }
    if (err) {
        git_toast_err(ide, "Git blame failed", err);
        return;
    }
    char body[512];
    snprintf(body, sizeof(body), "%s  %s\n%s", bl.short_hash, bl.author, bl.summary);
    wsap_ide_show_toast(ide, body, NULL);
    ide->blame_status_line = bl.line;
    wsap_git_blame_free(&bl);
}

static const char *git_async_op_label(wsap_git_async_op op)
{
    switch (op) {
    case WSAP_GIT_ASYNC_FETCH: return "Git fetch";
    case WSAP_GIT_ASYNC_PULL: return "Git pull";
    case WSAP_GIT_ASYNC_PULL_REBASE: return "Git pull --rebase";
    case WSAP_GIT_ASYNC_PUSH: return "Git push";
    case WSAP_GIT_ASYNC_FORCE_PUSH: return "Git force push";
    default: return "Git sync";
    }
}

static const char *git_async_op_busy(wsap_git_async_op op)
{
    switch (op) {
    case WSAP_GIT_ASYNC_FETCH: return "Fetching...";
    case WSAP_GIT_ASYNC_PULL: return "Pulling...";
    case WSAP_GIT_ASYNC_PULL_REBASE: return "Pulling (--rebase)...";
    case WSAP_GIT_ASYNC_PUSH: return "Pushing...";
    case WSAP_GIT_ASYNC_FORCE_PUSH: return "Force pushing...";
    default: return "Running Git command...";
    }
}

static void finish_dispatch_git_result(wsap_ide *ide, wsap_git_async_result *res)
{
    const char *label = git_async_op_label(res->op);
    if (res->err == WSAP_GIT_OK && res->sync.exit_code == 0) {
        char msg[128];
        snprintf(msg, sizeof(msg), "%s succeeded", label);
        wsap_ide_show_toast(ide, msg, NULL);
    } else if (res->error[0]) {
        char msg[320];
        snprintf(msg, sizeof(msg), "%s failed: %s", label, res->error);
        wsap_ide_show_toast(ide, msg, NULL);
    } else {
        char msg[256];
        snprintf(msg, sizeof(msg), "%s failed (exit %d)", label, res->sync.exit_code);
        wsap_ide_show_toast(ide, msg, NULL);
    }
    wsap_git_sync_result_free(&res->sync);
    git_after_change(ide);
}

static bool harvest_dispatch_git_job(dispatch_lsp_cache *slot)
{
    if (!slot || !slot->git_job || !wsap_git_async_is_done(slot->git_job)) {
        return false;
    }
    wsap_git_async_result res = { 0 };
    (void)wsap_git_async_finish(slot->git_job, &res);
    slot->git_job = NULL;
    if (slot->mut_ide) {
        finish_dispatch_git_result(slot->mut_ide, &res);
    } else {
        wsap_git_sync_result_free(&res.sync);
    }
    return true;
}

static wui_tk_vec2f dispatch_ticker_measure(const wui_tk_widget *widget,
                                            wui_tk_constraintsf constraints)
{
    (void)widget;
    (void)constraints;
    return (wui_tk_vec2f){ 0, 0 };
}

static uint64_t dispatch_ticker_tick(wui_tk_widget *widget, uint64_t now_ms)
{
    dispatch_lsp_cache *slot = widget ? widget->userdata : NULL;
    if (!slot) {
        return 0u;
    }
    (void)harvest_dispatch_git_job(slot);
    return slot->git_job ? (now_ms + 30u) : 0u;
}

static void dispatch_ticker_destroy(wui_tk_widget *widget)
{
    dispatch_lsp_cache *slot = widget ? widget->userdata : NULL;
    if (!slot) {
        return;
    }
    if (slot->git_job) {
        wsap_git_async_destroy(slot->git_job);
        slot->git_job = NULL;
    }
    slot->git_ticker = NULL;
}

static const wui_tk_widget_ops WSAP_DISPATCH_TICKER_OPS = {
    .name = "wsap_dispatch_async_ticker",
    .measure = dispatch_ticker_measure,
    .tick = dispatch_ticker_tick,
    .destroy = dispatch_ticker_destroy,
};

static void wake_dispatch_git_ticker(wsap_ide *ide, dispatch_lsp_cache *slot)
{
    if (!ide || !slot || !ide->window) {
        return;
    }
    wui_tk_surface *surf = wui_tk_yasl_ui_surface(ide->window);
    if (!surf) {
        return;
    }
    if (!slot->git_ticker) {
        wui_tk_widget *w = calloc(1u, sizeof(*w));
        if (!w) {
            return;
        }
        wui_tk_widget_init(w, &WSAP_DISPATCH_TICKER_OPS, slot);
        w->impl.owns_storage = true;
        wui_tk_widget_set_pointer_transparent(w, true);
        wui_tk_widget_set_fixed_size(w, (wui_tk_vec2i){ 0, 0 });
        if (!wui_tk_surface_add_overlay(surf, w)) {
            wui_tk_widget_destroy(w);
            return;
        }
        slot->git_ticker = w;
    }
    wui_tk_surface_request_frame(surf);
}

static void git_run_sync(wsap_ide *ide, wsap_git_async_op op)
{
    if (!ide || !ide->git) {
        wsap_ide_show_toast(ide, "No Git repository open", NULL);
        return;
    }
    dispatch_lsp_cache *slot = dispatch_cache_for(ide);
    if (!slot) {
        return;
    }
    slot->mut_ide = ide;
    (void)harvest_dispatch_git_job(slot);
    if (slot->git_job) {
        wsap_ide_show_toast(ide, "Git remote operation already running", NULL);
        return;
    }
    slot->git_job = wsap_git_async_start(ide->git, op, NULL, NULL);
    if (!slot->git_job) {
        wsap_ide_show_toast(ide, "Failed to start Git operation", NULL);
        return;
    }
    if (ide->headless || !ide->window) {
        wsap_git_async_result res = { 0 };
        (void)wsap_git_async_finish(slot->git_job, &res);
        slot->git_job = NULL;
        finish_dispatch_git_result(ide, &res);
        return;
    }
    wsap_ide_show_toast(ide, git_async_op_busy(op), NULL);
    wake_dispatch_git_ticker(ide, slot);
}

static void sync_dap_breakpoints(wsap_ide *ide, wsap_editor_view *ev);

static void log_bp_submit_cb(const char *text, void *ud)
{
    dispatch_lsp_cache *slot = ud;
    if (!slot || !slot->mut_ide) {
        return;
    }
    wsap_ide *ide = slot->mut_ide;
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    uint32_t ln = slot->log_bp_line;
    bool valid = ev && ev == slot->log_bp_ev && ev->doc == slot->log_bp_doc;
    slot->log_bp_ev = NULL;
    slot->log_bp_doc = NULL;
    if (!valid) {
        return;
    }
    if (text && text[0]) {
        if (!wsap_breakpoints_find(&ev->breakpoints, ln)) {
            wsap_breakpoints_toggle(&ev->breakpoints, ln);
        }
        wsap_breakpoints_set_log(&ev->breakpoints, ln, text);
        wsap_ide_show_toast(ide, "Log breakpoint updated", NULL);
    } else if (wsap_breakpoints_find(&ev->breakpoints, ln)) {
        wsap_breakpoints_set_log(&ev->breakpoints, ln, NULL);
        wsap_ide_show_toast(ide, "Log message cleared", NULL);
    } else {
        return;
    }
    sync_dap_breakpoints(ide, ev);
    invalidate_widget(&ev->widget);
}

/* --- Diagnostics navigation helper --- */

static void goto_diagnostic(wsap_ide *ide, wsap_editor_view *ev, int dir,
                            const char *arg_json)
{
    if (!ev || !ev->diagnostics || !ev->doc) {
        return;
    }
    size_t count = editor_diagnostics_count(ev->diagnostics);
    if (count == 0u) {
        wsap_ide_show_toast(ide, "No diagnostics in buffer", NULL);
        return;
    }
    enum editor_severity max_rank = arg_max_severity_rank(arg_json);
    const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
    uint64_t head = pc ? pc->head : 0u;
    bool found = false;
    struct editor_diagnostic best = { 0 };
    uint64_t best_off = 0u;

    for (size_t i = 0u; i < count; i++) {
        struct editor_diagnostic d;
        if (!editor_diagnostics_get(ev->diagnostics, i, &d)) {
            continue;
        }
        if (d.severity > max_rank) {
            continue;
        }
        uint64_t off = d.range.start;
        if (dir >= 0) {
            if (off > head && (!found || off < best_off)) {
                best = d;
                best_off = off;
                found = true;
            }
        } else {
            if (off < head && (!found || off > best_off)) {
                best = d;
                best_off = off;
                found = true;
            }
        }
    }
    if (!found) {
        /* Wrap around to the first or last matching diagnostic. */
        for (size_t i = 0u; i < count; i++) {
            struct editor_diagnostic d;
            if (!editor_diagnostics_get(ev->diagnostics, i, &d) || d.severity > max_rank) {
                continue;
            }
            uint64_t off = d.range.start;
            if (!found || (dir >= 0 ? off < best_off : off > best_off)) {
                best = d;
                best_off = off;
                found = true;
            }
        }
    }
    if (found) {
        wsap_cursors_snapshot_push(&ev->cursors);
        wsap_cursors_set(&ev->cursors, best_off, best_off);
        refresh_editor(ide, ev);
        if (best.message) {
            wsap_ide_show_toast(ide, best.message, NULL);
        }
    } else {
        wsap_ide_show_toast(ide, "No matching diagnostics", NULL);
    }
}

/* --- Tabular data direction helper --- */

static void parse_table_move(const char *arg_json, int64_t *drow, int64_t *dcol)
{
    *drow = 0;
    *dcol = 0;
    char dir[32];
    char unit[32];
    if (!arg_str(arg_json, "direction", dir, sizeof(dir))) {
        return;
    }
    int64_t step = 1;
    if (arg_str(arg_json, "unit", unit, sizeof(unit))) {
        if (strcmp(unit, "page") == 0) {
            step = 15;
        } else if (strcmp(unit, "edge") == 0) {
            step = 1000000;
        }
    }
    if (strcmp(dir, "up") == 0) *drow = -step;
    else if (strcmp(dir, "down") == 0) *drow = step;
    else if (strcmp(dir, "left") == 0) *dcol = -step;
    else if (strcmp(dir, "right") == 0) *dcol = step;
}

/* --- DAP breakpoint sync helper --- */

static void sync_dap_breakpoints(wsap_ide *ide, wsap_editor_view *ev)
{
    if (!ide || !ide->dap || !ev || !ev->doc) {
        return;
    }
    const char *path = editor_document_path(ev->doc);
    if (!path || !path[0]) {
        return;
    }
    if (wsap_dap_get_state(ide->dap) == WSAP_DAP_IDLE) {
        return;
    }
    size_t count = ev->breakpoints.count;
    uint32_t *lines = count > 0u ? malloc(count * sizeof(*lines)) : NULL;
    size_t n = 0u;
    if (lines) {
        for (size_t i = 0u; i < count; i++) {
            if (ev->breakpoints.items[i].enabled) {
                lines[n++] = ev->breakpoints.items[i].line + 1u;
            }
        }
    }
    wsap_dap_set_breakpoints(ide->dap, path, lines, n);
    free(lines);
}

static void toggle_editor_breakpoint(wsap_ide *ide, wsap_editor_view *ev)
{
    if (!ev) {
        return;
    }
    uint32_t ln = cursor_line(ev);
    bool present = wsap_breakpoints_toggle(&ev->breakpoints, ln);
    if (ev->on_breakpoint_toggle) {
        ev->on_breakpoint_toggle(ev->cb_ud, ev, ln);
    }
    sync_dap_breakpoints(ide, ev);
    invalidate_widget(&ev->widget);
    wsap_ide_show_toast(ide, present ? "Breakpoint set" : "Breakpoint removed", NULL);
}

/* --- Buffer search helper --- */

static void deploy_buffer_search(wsap_ide *ide, bool with_replace,
                                 bool use_selection)
{
    if (!ide || !ide->active_pane) {
        return;
    }
    if (use_selection) {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev) {
            char *sel = wsap_editor_view_copy_selection(ev);
            if (sel && sel[0]) {
                wsap_ide_set_buffer_query(ide, sel);
            }
            free(sel);
        }
    }
    wsap_ide_pane_set_search_open(ide, ide->active_pane, true, with_replace, false);
}

static char **build_no_session_env(void)
{
    static char no_session[] = "WSAP_NO_SESSION=1";
    size_t count = 0u;
    if (environ) {
        while (environ[count]) {
            count++;
        }
    }
    char **envp = malloc((count + 2u) * sizeof(*envp));
    if (!envp) {
        return NULL;
    }
    size_t out = 0u;
    bool replaced = false;
    for (size_t i = 0u; i < count; i++) {
        if (strncmp(environ[i], "WSAP_NO_SESSION=", 16u) == 0) {
            if (!replaced) {
                envp[out++] = no_session;
                replaced = true;
            }
        } else {
            envp[out++] = environ[i];
        }
    }
    if (!replaced) {
        envp[out++] = no_session;
    }
    envp[out] = NULL;
    return envp;
}

static bool launch_new_window(void)
{
    char exe[PATH_MAX];
    if (wui_tk_platform_exe_path(exe, sizeof(exe)) != 0 || !exe[0]) {
        return false;
    }
    char **child_env = build_no_session_env();
    if (!child_env) {
        return false;
    }
    /* Compute the descriptor upper bound before fork so the child runs only
     * async-signal-safe calls between fork and execve. */
    long open_max = sysconf(_SC_OPEN_MAX);
    int max_fd = (open_max > 3L && open_max <= 65536L) ? (int)open_max : 4096;

    pid_t pid = fork();
    if (pid < 0) {
        free(child_env);
        return false;
    }
    if (pid == 0) {
        if (setsid() < 0) {
            _exit(127);
        }
        pid_t grand = fork();
        if (grand < 0) {
            _exit(127);
        }
        if (grand > 0) {
            _exit(0);
        }
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            (void)dup2(devnull, STDIN_FILENO);
            (void)dup2(devnull, STDOUT_FILENO);
            (void)dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO) {
                close(devnull);
            }
        }
        for (int fd = 3; fd < max_fd; fd++) {
            close(fd);
        }
        char *const argv[] = { exe, NULL };
        execve(exe, argv, child_env);
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    free(child_env);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static bool rebuild_settings_tabs_in_node(wsap_ide *ide, wsap_pane_node *node)
{
    if (!node) {
        return false;
    }
    bool rebuilt = false;
    if (node->pane) {
        for (size_t i = 0u; i < node->pane->tab_count; i++) {
            wsap_tab *t = node->pane->tabs[i];
            if (t && t->kind == WSAP_ITEM_SETTINGS) {
                wui_tk_widget *next = wsap_panels_build_settings_view(ide);
                if (next) {
                    if (t->custom_root) {
                        if (t->custom_root->parent) {
                            wui_tk_widget_remove_child(t->custom_root->parent, t->custom_root);
                        }
                        wui_tk_widget_destroy(t->custom_root);
                    }
                    t->custom_root = next;
                    rebuilt = true;
                }
            }
        }
    }
    if (rebuild_settings_tabs_in_node(ide, node->first)) {
        rebuilt = true;
    }
    if (rebuild_settings_tabs_in_node(ide, node->second)) {
        rebuilt = true;
    }
    return rebuilt;
}

static void rebuild_open_settings_tabs(wsap_ide *ide)
{
    if (!ide) {
        return;
    }
    if (rebuild_settings_tabs_in_node(ide, ide->pane_root)) {
        wsap_ide_rebuild_panes(ide);
    }
}

/* --- Project panel directory helper --- */

static void selected_project_dir(const wsap_ide *ide, char *out, size_t cap)
{
    out[0] = '\0';
    const wsap_project_entry *ent = wsap_project_entry_get(ide->project, ide->project_selected);
    if (ent && ent->path) {
        if (ent->is_dir) {
            snprintf(out, cap, "%s", ent->path);
        } else {
            parent_dir_of(ent->path, out, cap);
        }
        return;
    }
    const char *root = primary_root_path(ide);
    if (root) {
        snprintf(out, cap, "%s", root);
    }
}

/* --- Multibuffer excerpt helper --- */

static void open_selections_in_new_tab(wsap_ide *ide, wsap_editor_view *ev)
{
    if (!ev || !ev->doc) {
        return;
    }
    char *sel = wsap_editor_view_copy_selection(ev);
    if (!sel || !sel[0]) {
        free(sel);
        wsap_ide_show_toast(ide, "No selection to extract", NULL);
        return;
    }
    wsap_tab *tab = wsap_ide_open_new_file(ide);
    if (tab && tab->editor && tab->editor->doc) {
        editor_document_insert(tab->editor->doc, 0u, sel, strlen(sel));
        wsap_editor_view_reparse(tab->editor, true);
    }
    free(sel);
}

static void focus_workspace_editor(wsap_ide *ide)
{
    wsap_dock_raise(ide, -1);
    wsap_ide_focus_active_content(ide);
}

static void focus_tool(wsap_ide *ide, wsap_dock_panel_id panel)
{
    if (ide->zoomed && !wsap_is_float(wsap_ide_dock_of_panel(ide, panel))) {
        ide->zoomed = false;
        sync_docks(ide);
    }
    wsap_ide_focus_dock_panel(ide, panel);
}

static void toggle_tool(wsap_ide *ide, wsap_dock_panel_id panel, wsap_focus_part focus)
{
    int slot = wsap_ide_dock_of_panel(ide, panel);
    if (slot < 0) return;
    if (wsap_dock_is_open(ide, slot) && ide->dock_active_panel[slot] == panel &&
        ide->focused_dock == slot && ide->focus_part == focus) {
        if (wsap_is_float(slot)) focus_workspace_editor(ide);
        else wsap_ide_close_dock(ide, slot);
    } else {
        focus_tool(ide, panel);
    }
}

static void focus_cycle_part(wsap_ide *ide, int step)
{
    /* Walk the currently populated groups in edge order, then floating windows.
     * The editor sits between the last and first groups. */
    int ring[WSAP_DOCK_CAP + 1] = { -1 };
    int count = 1, current = 0;
    for (int d = 0; d < WSAP_DOCK_CAP; ++d) {
        if (!ide->dock_panel_count[d] || !wsap_dock_is_open(ide, d)) continue;
        if (ide->focused_dock == d) current = count;
        ring[count++] = d;
    }
    int next = ring[(current + count + step) % count];
    if (next < 0) focus_workspace_editor(ide);
    else focus_tool(ide, ide->dock_active_panel[next]);
}

/* Commands operate on the strip owning keyboard focus. The selected editor
 * stays available behind a dock and is never a fallback for an empty tool. */
static int focused_dock(const wsap_ide *ide)
{
    return wsap_dock_is_open(ide, ide->focused_dock) ? ide->focused_dock : -1;
}

size_t wsap_focused_tab_count(const wsap_ide *ide)
{
    if (!ide) return 0;
    int dock = focused_dock(ide);
    if (dock < 0) return ide->active_pane ? ide->active_pane->tab_count : 0;
    return ide->dock_active_panel[dock] == WSAP_PANEL_TERMINAL
        ? ide->dock_term_count : ide->dock_panel_count[dock];
}

static size_t focused_tab(const wsap_ide *ide, int dock)
{
    if (dock < 0) return ide->active_pane ? ide->active_pane->active_index : 0;
    if (ide->dock_active_panel[dock] == WSAP_PANEL_TERMINAL) return ide->dock_term_active;
    for (size_t i = 0; i < ide->dock_panel_count[dock]; ++i)
        if (ide->dock_panels[dock][i] == ide->dock_active_panel[dock]) return i;
    return 0;
}

static void activate_focused_item(wsap_ide *ide, size_t index)
{
    if (index >= wsap_focused_tab_count(ide)) return;
    int dock = focused_dock(ide);
    if (dock < 0) wsap_ide_activate_tab(ide, ide->active_pane, index);
    else if (ide->dock_active_panel[dock] == WSAP_PANEL_TERMINAL)
        wsap_ide_select_dock_terminal(ide, index);
    else focus_tool(ide, ide->dock_panels[dock][index]);
}

static void cycle_focused_item(wsap_ide *ide, bool previous)
{
    size_t count = wsap_focused_tab_count(ide);
    if (count < 2u) return;
    size_t index = focused_tab(ide, focused_dock(ide));
    activate_focused_item(ide, (index + (previous ? count - 1u : 1u)) % count);
}

static void swap_focused_item(wsap_ide *ide, bool left)
{
    int dock = focused_dock(ide);
    if (dock < 0) {
        wsap_ide_swap_tab(ide, ide->active_pane, left ? -1 : 1);
        return;
    }
    size_t index = focused_tab(ide, dock);
    if (left ? !index : index + 1 >= wsap_focused_tab_count(ide)) return;
    size_t insert = left ? index - 1 : index + 2;
    wsap_dock_panel_id panel = ide->dock_active_panel[dock];
    if (panel == WSAP_PANEL_TERMINAL) wsap_ide_move_dock_terminal(ide, index, insert);
    else wsap_ide_move_dock_panel(ide, panel, dock, insert);
}

static void close_focused_items(wsap_ide *ide, wsap_action_id id, bool force)
{
    int dock = focused_dock(ide);
    if (dock < 0) {
        wsap_pane *pane = ide->active_pane;
        if (!pane) return;
        switch (id) {
        case WSAP_ACT_PANE_CLOSE_ACTIVE_ITEM: wsap_ide_close_tab(ide, pane, pane->active_index, force); break;
        case WSAP_ACT_PANE_CLOSE_ALL_ITEMS: wsap_ide_close_all_tabs(ide, pane); break;
        case WSAP_ACT_PANE_CLOSE_CLEAN_ITEMS: wsap_ide_close_clean_tabs(ide, pane); break;
        case WSAP_ACT_PANE_CLOSE_ITEMS_TO_THE_LEFT: wsap_ide_close_side_tabs(ide, pane, false); break;
        case WSAP_ACT_PANE_CLOSE_ITEMS_TO_THE_RIGHT: wsap_ide_close_side_tabs(ide, pane, true); break;
        case WSAP_ACT_PANE_CLOSE_OTHER_ITEMS: wsap_ide_close_other_tabs(ide, pane); break;
        default: break;
        }
        return;
    }
    if (ide->dock_active_panel[dock] != WSAP_PANEL_TERMINAL || !ide->dock_term_count) {
        if (id == WSAP_ACT_PANE_CLOSE_ACTIVE_ITEM || id == WSAP_ACT_PANE_CLOSE_ALL_ITEMS)
            wsap_ide_close_dock(ide, dock);
        return;
    }
    if (id == WSAP_ACT_PANE_CLOSE_ACTIVE_ITEM) {
        wsap_ide_close_focused_terminal(ide);
        return;
    }
    size_t active = ide->dock_term_active;
    for (size_t i = ide->dock_term_count; i-- > 0;) {
        const wsap_dock_terminal *dt = &ide->dock_terms[i];
        bool exited = dt->term && dt->term->exited && (!dt->split_term || dt->split_term->exited);
        if (id == WSAP_ACT_PANE_CLOSE_ALL_ITEMS ||
            (id == WSAP_ACT_PANE_CLOSE_CLEAN_ITEMS && exited) ||
            (id == WSAP_ACT_PANE_CLOSE_OTHER_ITEMS && i != active) ||
            (id == WSAP_ACT_PANE_CLOSE_ITEMS_TO_THE_LEFT && i < active) ||
            (id == WSAP_ACT_PANE_CLOSE_ITEMS_TO_THE_RIGHT && i > active))
            wsap_ide_close_dock_terminal(ide, i);
    }
}

bool wsap_action_enabled_for_focus(const wsap_ide *ide, wsap_action_id id)
{
    const wsap_action_info *info = wsap_action_get(id);
    if (!ide || !info) return false;
    bool terminal = ide->focus_part == WSAP_FOCUS_TERMINAL;
    if (!terminal && focused_dock(ide) < 0) return true;
    if (id == WSAP_ACT_EDITOR_CANCEL && ide->modal_kind != WSAP_MODAL_NONE) return true;
    const wsap_terminal_view *tv = terminal ? wsap_ide_active_term_view(ide) : NULL;
    switch (id) {
    case WSAP_ACT_EDITOR_CUT:
        return tv && tv->search_open && tv->search_selected;
    case WSAP_ACT_EDITOR_SELECT_ALL:
    case WSAP_ACT_EDITOR_COPY:
    case WSAP_ACT_EDITOR_PASTE:
    case WSAP_ACT_BUFFER_SEARCH_DEPLOY:
    case WSAP_ACT_BUFFER_SEARCH_USE_SELECTION_FOR_FIND:
    case WSAP_ACT_BUFFER_SEARCH_FOCUS_EDITOR:
    case WSAP_ACT_BUFFER_SEARCH_DISMISS:
    case WSAP_ACT_TEXT_FINDER_TOGGLE:
        return tv != NULL;
    case WSAP_ACT_SEARCH_FOCUS_SEARCH:
    case WSAP_ACT_SEARCH_SELECT_NEXT_MATCH:
    case WSAP_ACT_SEARCH_SELECT_PREVIOUS_MATCH:
        return !terminal || tv;
    case WSAP_ACT_TERMINAL_SEND_KEYSTROKE:
    case WSAP_ACT_TERMINAL_SEND_TEXT:
        return !terminal || (tv && !tv->search_open);
    case WSAP_ACT_BUFFER_SEARCH_DEPLOY_REPLACE:
    case WSAP_ACT_WORKSPACE_SAVE:
    case WSAP_ACT_WORKSPACE_SAVE_AS:
    case WSAP_ACT_WORKSPACE_SAVE_WITHOUT_FORMAT:
    case WSAP_ACT_PANE_GO_BACK:
    case WSAP_ACT_PANE_GO_FORWARD:
    case WSAP_ACT_PANE_REVEAL_IN_PROJECT_PANEL:
    case WSAP_ACT_GO_TO_LINE_TOGGLE:
    case WSAP_ACT_OUTLINE_TOGGLE:
        return false;
    case WSAP_ACT_PANE_REOPEN_CLOSED_ITEM:
        return terminal || focused_dock(ide) < 0;
    case WSAP_ACT_PANE_TOGGLE_PIN_TAB:
        return focused_dock(ide) < 0;
    default:
        return strcmp(info->ns, "editor") && (!terminal || strcmp(info->ns, "search")) &&
               (!terminal || tv || strcmp(info->ns, "terminal"));
    }
}

/* Editing and search use the terminal's own selection, scrollback, and
 * clipboard surface, whether invoked by a menu, keymap or command palette. */
static bool terminal_action(wsap_ide *ide, wsap_action_id id)
{
    wsap_terminal_view *tv = wsap_ide_active_term_view(ide);
    if (!tv) return false;
    switch (id) {
    case WSAP_ACT_EDITOR_CUT:
        wsap_terminal_view_cut_query(tv);
        return true;
    case WSAP_ACT_EDITOR_SELECT_ALL:
        if (tv->search_open) tv->search_selected = tv->search_query_len > 0;
        else wsap_term_select_all(tv->term);
        invalidate_widget(&tv->widget);
        return true;
    case WSAP_ACT_BUFFER_SEARCH_DEPLOY:
    case WSAP_ACT_SEARCH_FOCUS_SEARCH:
    case WSAP_ACT_TEXT_FINDER_TOGGLE:
        wsap_terminal_view_set_search_open(tv, id != WSAP_ACT_TEXT_FINDER_TOGGLE || !tv->search_open);
        return true;
    case WSAP_ACT_BUFFER_SEARCH_USE_SELECTION_FOR_FIND: {
        char *selection = wsap_term_copy_selection(tv->term);
        wsap_terminal_view_set_search_open(tv, true);
        if (selection) wsap_terminal_view_paste(tv, selection, strlen(selection));
        free(selection);
        return true;
    }
    case WSAP_ACT_BUFFER_SEARCH_DISMISS:
    case WSAP_ACT_BUFFER_SEARCH_FOCUS_EDITOR:
        wsap_terminal_view_set_search_open(tv, false);
        return true;
    case WSAP_ACT_SEARCH_SELECT_NEXT_MATCH:
    case WSAP_ACT_SEARCH_SELECT_PREVIOUS_MATCH:
        if (!tv->search_open) wsap_terminal_view_set_search_open(tv, true);
        wsap_terminal_view_search_step(tv, id == WSAP_ACT_SEARCH_SELECT_NEXT_MATCH ? 1 : -1);
        return true;
    default:
        return false;
    }
}

static const char *editor_line_comment(const wsap_editor_view *ev)
{
    const char *prefix = ev && ev->syntax
        ? wsap_lang_comment_line(wsap_syntax_lang(ev->syntax)) : NULL;
    return (prefix && prefix[0]) ? prefix : "//";
}

static bool editor_block_comment(const wsap_editor_view *ev,
                                 const char **open, const char **close)
{
    if (ev && ev->syntax &&
        wsap_lang_comment_block(wsap_syntax_lang(ev->syntax), open, close)) {
        return true;
    }
    *open = "/*";
    *close = "*/";
    return true;
}

static void toggle_branch_filter(wsap_ide *ide)
{
    ide->branch_filter = (ide->branch_filter + 1) % 3;
    const char *label = ide->branch_filter == 0 ? "Branches: All"
                      : ide->branch_filter == 1 ? "Branches: Local"
                      : "Branches: Remote";
    if (ide->modal_kind == WSAP_MODAL_BRANCHES) {
        wsap_modals_refresh(ide);
    }
    wsap_ide_show_toast(ide, label, NULL);
}

static const wsap_picker_entry *selected_visible_picker_entry(const wsap_ide *ide)
{
    if (!ide || ide->picker_selected >= ide->picker_count) {
        return NULL;
    }
    const wsap_picker_entry *entry = &ide->picker_items[ide->picker_selected];
    return entry->score >= 0 ? entry : NULL;
}

static bool resolve_stash_index(const wsap_ide *ide, size_t *out_idx)
{
    if (!ide || !out_idx) {
        return false;
    }
    if (ide->modal_kind != WSAP_MODAL_STASHES) {
        *out_idx = 0u;
        return true;
    }
    const wsap_picker_entry *entry = selected_visible_picker_entry(ide);
    if (!entry || !entry->payload || !isdigit((unsigned char)entry->payload[0])) {
        return false;
    }
    errno = 0;
    char *end = NULL;
    unsigned long long parsed = strtoull(entry->payload, &end, 10);
    if (errno != 0 || end == entry->payload || *end != '\0' || parsed > SIZE_MAX) {
        return false;
    }
    *out_idx = (size_t)parsed;
    return true;
}

static void delete_selected_branch(wsap_ide *ide, bool force)
{
    if (!ide->git) {
        wsap_ide_show_toast(ide, "No Git repository open", NULL);
        return;
    }
    const wsap_picker_entry *entry = ide->modal_kind == WSAP_MODAL_BRANCHES
        ? selected_visible_picker_entry(ide) : NULL;
    if (entry && entry->payload && entry->payload[0]) {
        const char *name = entry->payload;
        wsap_git_err err = wsap_git_delete_branch(ide->git, name, force);
        if (err == WSAP_GIT_OK) {
            wsap_ide_show_toast(ide, "Deleted branch", NULL);
            wsap_modals_open(ide, WSAP_MODAL_BRANCHES);
        } else {
            git_toast_err(ide, "Delete branch failed", err);
        }
    } else {
        wsap_modals_open(ide, WSAP_MODAL_BRANCHES);
    }
}

static void delete_selected_worktree(wsap_ide *ide, bool force)
{
    if (!ide->git) {
        wsap_ide_show_toast(ide, "No Git repository open", NULL);
        return;
    }
    const wsap_picker_entry *entry = ide->modal_kind == WSAP_MODAL_WORKTREES
        ? selected_visible_picker_entry(ide) : NULL;
    /* Worktree entries store the worktree name in label and its path in payload. */
    if (entry && entry->label && entry->label[0]) {
        const char *name = entry->label;
        wsap_git_err err = wsap_git_remove_worktree(ide->git, name, force);
        if (err == WSAP_GIT_OK) {
            wsap_ide_show_toast(ide, "Removed worktree", NULL);
            wsap_modals_open(ide, WSAP_MODAL_WORKTREES);
        } else {
            git_toast_err(ide, "Remove worktree failed", err);
        }
    } else {
        wsap_modals_open(ide, WSAP_MODAL_WORKTREES);
    }
}

static void settings_open_active_file(wsap_ide *ide)
{
    char *path = ide->settings_nav_index == 1u
        ? wsap_settings_keymap_path()
        : ide->settings_nav_index == 2u
        ? wsap_settings_tasks_path()
        : wsap_settings_config_path();
    if (path) {
        wsap_ide_open_file(ide, path, 0u, 0u);
        free(path);
    }
}

static void activate_menu_item_at(wsap_ide *ide, int delta)
{
    ide->app_menu_index = (ide->app_menu_index + WSAP_APP_MENU_COUNT + delta) % WSAP_APP_MENU_COUNT;
    if (!ide->headless) {
        wsap_panels_open_app_menu(ide, ide->app_menu_index);
    }
}

static void replace_buffer_matches(wsap_ide *ide, bool replace_all)
{
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    if (!ev || !ev->doc || ev->read_only || !ide->buffer_search_query[0]) {
        return;
    }
    size_t len = 0u;
    char *all = editor_text_dup(editor_document_text(ev->doc), &len);
    if (!all) {
        return;
    }
    char err[128] = { 0 };
    char *out = NULL;
    size_t out_len = 0u;
    if (replace_all) {
        size_t nrep = 0u;
        out = wsap_search_replace_all(all, len, ide->buffer_search_query,
                                      ide->buffer_replace_query,
                                      &ide->search_opts, &out_len, &nrep,
                                      err, sizeof(err));
        if (out && nrep > 0u) {
            editor_document_break_undo(ev->doc);
            editor_document_replace(ev->doc, 0u, len, out, out_len);
            reparse_and_refresh_editor(ide, ev);
            char msg[96];
            snprintf(msg, sizeof(msg), "Replaced %zu match(es)", nrep);
            wsap_ide_show_toast(ide, msg, NULL);
        }
    } else {
        const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
        size_t from = pc ? (size_t)wsap_cursor_start(*pc) : 0u;
        bool replaced = false;
        out = wsap_search_replace_one(all, len, ide->buffer_search_query,
                                      ide->buffer_replace_query,
                                      &ide->search_opts, from, &out_len,
                                      &replaced, err, sizeof(err));
        if (out && replaced) {
            editor_document_break_undo(ev->doc);
            editor_document_replace(ev->doc, 0u, len, out, out_len);
            reparse_and_refresh_editor(ide, ev);
        }
    }
    free(out);
    free(all);
    wsap_ide_run_buffer_search(ide, ide->buffer_search_query, !replace_all, 1);
}

static void run_project_search(wsap_ide *ide)
{
    const char *root = primary_root_path(ide);
    if (!root || !ide->project_search_query[0]) {
        return;
    }
    wsap_search_project_hits_free(ide->project_hits, ide->project_hit_count);
    ide->project_hits = NULL;
    ide->project_hit_count = 0u;
    volatile bool cancel = false;
    char err[128] = { 0 };
    wsap_search_project(root, ide->project_search_query, &ide->project_search_opts,
                        1000u, &cancel, &ide->project_hits,
                        &ide->project_hit_count, err, sizeof(err));
    wsap_panels_rebuild_for(ide, WSAP_PANEL_SEARCH);
}

static void toggle_search_option(wsap_ide *ide, bool *opt, const char *label)
{
    *opt = !*opt;
    wsap_ide_show_toast(ide, label, NULL);
    if (ide->focus_part == WSAP_FOCUS_SEARCH_PANEL) {
        run_project_search(ide);
    } else if (ide->buffer_search_query[0]) {
        wsap_ide_run_buffer_search(ide, ide->buffer_search_query, false, 1);
    }
}

static void spawn_task_by_index(wsap_ide *ide, size_t idx)
{
    if (idx >= ide->tasks.count) {
        return;
    }
    char cmd[512];
    if (!wsap_tasks_build_cmdline(&ide->tasks.items[idx], cmd, sizeof(cmd))) {
        wsap_ide_show_toast(ide, "Task command line too long", NULL);
        return;
    }
    wsap_tasks_set_last_index(&ide->tasks, idx);
    snprintf(ide->last_task_cmd, sizeof(ide->last_task_cmd), "%s", cmd);
    const char *title = ide->tasks.items[idx].label
        ? ide->tasks.items[idx].label : "Task";
    if (!ide->headless) {
        wsap_ide_open_terminal_tab(ide, cmd, title);
    } else {
        wsap_ide_show_toast(ide, title, NULL);
    }
}

static void rerun_last_task(wsap_ide *ide)
{
    size_t idx = wsap_tasks_last_index(&ide->tasks);
    if (idx != SIZE_MAX) {
        spawn_task_by_index(ide, idx);
        return;
    }
    if (ide->last_task_cmd[0]) {
        if (!ide->headless) {
            wsap_ide_open_terminal_tab(ide, ide->last_task_cmd, "Task");
        } else {
            wsap_ide_show_toast(ide, "Reran last task", NULL);
        }
        return;
    }
    wsap_ide_show_toast(ide, "No previous task to rerun", NULL);
}

static void send_text_to_terminal(wsap_ide *ide, const char *arg_json)
{
    char text[512];
    if (!arg_str(arg_json, NULL, text, sizeof(text)) &&
        !arg_str(arg_json, "text", text, sizeof(text))) {
        return;
    }
    struct wsap_term *term = wsap_ide_active_term(ide);
    if (!term) {
        wsap_ide_show_toast(ide, "No active terminal", NULL);
        return;
    }
    wsap_term_send_text(term, text, strlen(text));
}

static void send_keystroke_to_terminal(wsap_ide *ide, const char *arg_json)
{
    char spec[128];
    if (!arg_str(arg_json, NULL, spec, sizeof(spec)) &&
        !arg_str(arg_json, "keystroke", spec, sizeof(spec))) {
        return;
    }
    struct wsap_term *term = wsap_ide_active_term(ide);
    if (!term) {
        wsap_ide_show_toast(ide, "No active terminal", NULL);
        return;
    }
    if (!wsap_term_send_keystroke_spec(term, spec)) {
        wsap_ide_show_toast(ide, "Invalid terminal keystroke", NULL);
    }
}

static void notebook_run_selected(wsap_ide *ide, bool advance, bool run_all)
{
    wsap_tab *tab = wsap_ide_active_tab(ide);
    if (!tab || !tab->nb_view) {
        wsap_ide_show_toast(ide, "No active notebook", NULL);
        return;
    }
    wsap_notebook *nb = &tab->nb_view->nb;
    if (nb->cell_count == 0u) {
        wsap_ide_show_toast(ide, "Notebook has no cells", NULL);
        return;
    }
    if (ide->headless) {
        wsap_ide_show_toast(ide, "Notebook run skipped in headless mode", NULL);
        return;
    }
    if (run_all) {
        for (size_t i = 0u; i < nb->cell_count; i++) {
            if (nb->cells[i].kind == WSAP_CELL_CODE) {
                wsap_notebook_run_cell(nb, i, NULL);
            }
        }
    } else {
        wsap_notebook_run_cell(nb, nb->active_cell, NULL);
        if (advance && nb->active_cell + 1u < nb->cell_count) {
            nb->active_cell++;
        }
    }
    invalidate_widget(&tab->nb_view->widget);
}

static void apply_editor_move_or_select(wsap_ide *ide, wsap_action_id id,
                                        const char *arg_json)
{
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    if (!ev || !ev->doc) {
        return;
    }
    uint32_t page = wsap_editor_view_page_lines(ev);
    bool stop_indent = arg_bool(arg_json, "stop_at_indent", true);
    bool center = arg_bool(arg_json, "center_cursor", false);
    bool extend = arg_bool(arg_json, "extend", false);

    if (id == WSAP_ACT_EDITOR_MOVE_LEFT) {
        wsap_cursors_move_left(&ev->cursors, ev->doc, extend);
    } else if (id == WSAP_ACT_EDITOR_MOVE_RIGHT) {
        wsap_cursors_move_right(&ev->cursors, ev->doc, extend);
    } else if (id == WSAP_ACT_EDITOR_MOVE_UP) {
        wsap_cursors_move_up(&ev->cursors, ev->doc, extend);
    } else if (id == WSAP_ACT_EDITOR_MOVE_DOWN) {
        wsap_cursors_move_down(&ev->cursors, ev->doc, extend);
    } else if (id == WSAP_ACT_EDITOR_MOVE_PAGE_UP) {
        wsap_cursors_move_page_up(&ev->cursors, ev->doc, page, extend);
        if (center) wsap_editor_view_center_caret(ev);
    } else if (id == WSAP_ACT_EDITOR_MOVE_PAGE_DOWN) {
        wsap_cursors_move_page_down(&ev->cursors, ev->doc, page, extend);
        if (center) wsap_editor_view_center_caret(ev);
    } else if (id == WSAP_ACT_EDITOR_MOVE_TO_BEGINNING) {
        wsap_cursors_move_doc_start(&ev->cursors, ev->doc, extend);
    } else if (id == WSAP_ACT_EDITOR_MOVE_TO_END) {
        wsap_cursors_move_doc_end(&ev->cursors, ev->doc, extend);
    } else if (id == WSAP_ACT_EDITOR_MOVE_TO_BEGINNING_OF_LINE ||
               id == WSAP_ACT_EDITOR_MOVE_TO_START_OF_EXCERPT) {
        if (stop_indent) wsap_cursors_move_line_start(&ev->cursors, ev->doc, extend);
        else wsap_cursors_move_line_start_hard(&ev->cursors, ev->doc, extend);
    } else if (id == WSAP_ACT_EDITOR_MOVE_TO_END_OF_LINE) {
        wsap_cursors_move_line_end(&ev->cursors, ev->doc, extend);
    } else if (id == WSAP_ACT_EDITOR_MOVE_TO_START_OF_PARAGRAPH) {
        wsap_cursors_move_paragraph_prev(&ev->cursors, ev->doc, extend);
    } else if (id == WSAP_ACT_EDITOR_MOVE_TO_END_OF_PARAGRAPH ||
               id == WSAP_ACT_EDITOR_MOVE_TO_START_OF_NEXT_EXCERPT) {
        wsap_cursors_move_paragraph_next(&ev->cursors, ev->doc, extend);
    } else if (id == WSAP_ACT_EDITOR_MOVE_TO_PREVIOUS_WORD_START) {
        wsap_cursors_move_word_prev_start(&ev->cursors, ev->doc, extend);
    } else if (id == WSAP_ACT_EDITOR_MOVE_TO_NEXT_WORD_END) {
        wsap_cursors_move_word_next_end(&ev->cursors, ev->doc, extend);
    } else if (id == WSAP_ACT_EDITOR_MOVE_TO_PREVIOUS_SUBWORD_START) {
        wsap_cursors_move_subword_prev_start(&ev->cursors, ev->doc, extend);
    } else if (id == WSAP_ACT_EDITOR_MOVE_TO_NEXT_SUBWORD_END) {
        wsap_cursors_move_subword_next_end(&ev->cursors, ev->doc, extend);
    } else if (id == WSAP_ACT_EDITOR_MOVE_TO_ENCLOSING_BRACKET) {
        wsap_cursors_move_enclosing_bracket(&ev->cursors, ev->doc, extend);
    } else if (id == WSAP_ACT_EDITOR_SELECT_LEFT) {
        wsap_cursors_move_left(&ev->cursors, ev->doc, true);
    } else if (id == WSAP_ACT_EDITOR_SELECT_RIGHT) {
        wsap_cursors_move_right(&ev->cursors, ev->doc, true);
    } else if (id == WSAP_ACT_EDITOR_SELECT_UP) {
        wsap_cursors_move_up(&ev->cursors, ev->doc, true);
    } else if (id == WSAP_ACT_EDITOR_SELECT_DOWN) {
        wsap_cursors_move_down(&ev->cursors, ev->doc, true);
    } else if (id == WSAP_ACT_EDITOR_SELECT_PAGE_UP) {
        wsap_cursors_move_page_up(&ev->cursors, ev->doc, page, true);
    } else if (id == WSAP_ACT_EDITOR_SELECT_PAGE_DOWN) {
        wsap_cursors_move_page_down(&ev->cursors, ev->doc, page, true);
    } else if (id == WSAP_ACT_EDITOR_SELECT_TO_BEGINNING) {
        wsap_cursors_move_doc_start(&ev->cursors, ev->doc, true);
    } else if (id == WSAP_ACT_EDITOR_SELECT_TO_END) {
        wsap_cursors_move_doc_end(&ev->cursors, ev->doc, true);
    } else if (id == WSAP_ACT_EDITOR_SELECT_TO_BEGINNING_OF_LINE ||
               id == WSAP_ACT_EDITOR_SELECT_TO_START_OF_EXCERPT) {
        if (stop_indent) wsap_cursors_move_line_start(&ev->cursors, ev->doc, true);
        else wsap_cursors_move_line_start_hard(&ev->cursors, ev->doc, true);
    } else if (id == WSAP_ACT_EDITOR_SELECT_TO_END_OF_LINE) {
        wsap_cursors_move_line_end(&ev->cursors, ev->doc, true);
    } else if (id == WSAP_ACT_EDITOR_SELECT_TO_START_OF_PARAGRAPH) {
        wsap_cursors_move_paragraph_prev(&ev->cursors, ev->doc, true);
    } else if (id == WSAP_ACT_EDITOR_SELECT_TO_END_OF_PARAGRAPH ||
               id == WSAP_ACT_EDITOR_SELECT_TO_START_OF_NEXT_EXCERPT) {
        wsap_cursors_move_paragraph_next(&ev->cursors, ev->doc, true);
    } else if (id == WSAP_ACT_EDITOR_SELECT_TO_PREVIOUS_WORD_START) {
        wsap_cursors_move_word_prev_start(&ev->cursors, ev->doc, true);
    } else if (id == WSAP_ACT_EDITOR_SELECT_TO_NEXT_WORD_END) {
        wsap_cursors_move_word_next_end(&ev->cursors, ev->doc, true);
    } else if (id == WSAP_ACT_EDITOR_SELECT_TO_PREVIOUS_SUBWORD_START) {
        wsap_cursors_move_subword_prev_start(&ev->cursors, ev->doc, true);
    } else if (id == WSAP_ACT_EDITOR_SELECT_TO_NEXT_SUBWORD_END) {
        wsap_cursors_move_subword_next_end(&ev->cursors, ev->doc, true);
    }
    refresh_editor(ide, ev);
}

static void toggle_fold_at_caret(wsap_editor_view *ev)
{
    if (!ev || !ev->doc) {
        return;
    }
    uint32_t ln = cursor_line(ev);
    if (!wsap_editor_view_toggle_fold(ev, ln)) {
        struct wsap_syntax_fold enc;
        if (find_enclosing_syntax_fold(ev->syntax, ln, &enc)) {
            wsap_editor_view_toggle_fold(ev, enc.start_line);
        }
    }
    invalidate_widget(&ev->widget);
}

bool wsap_dispatch_action(wsap_ide *ide, wsap_action_id id, const char *arg_json)
{
    if (!ide) {
        return false;
    }

    if (id <= WSAP_ACT_NONE || id >= WSAP_ACT_COUNT) return false;
    if (!wsap_action_enabled_for_focus(ide, id)) return true;
    if (ide->focus_part == WSAP_FOCUS_TERMINAL) {
        if (id == WSAP_ACT_EDITOR_COPY) id = WSAP_ACT_TERMINAL_COPY;
        else if (id == WSAP_ACT_EDITOR_PASTE) id = WSAP_ACT_TERMINAL_PASTE;
        else if (terminal_action(ide, id)) return true;
    }

    if (ide->focus_part == WSAP_FOCUS_GIT_PANEL && ide->modal_kind == WSAP_MODAL_NONE &&
        wsap_panels_git_history_action(ide, id)) {
        return true;
    }

    wsap_search_options *options = ide->focus_part == WSAP_FOCUS_SEARCH_PANEL
        ? &ide->project_search_opts : &ide->search_opts;
    switch (id) {
    case WSAP_ACT_NONE:
    case WSAP_ACT_COUNT:
        return false;

    /* --- App menu --- */
    case WSAP_ACT_APP_MENU_ACTIVATE_MENU_LEFT:
        activate_menu_item_at(ide, -1);
        return true;
    case WSAP_ACT_APP_MENU_ACTIVATE_MENU_RIGHT:
        activate_menu_item_at(ide, 1);
        return true;
    case WSAP_ACT_APP_MENU_OPEN_APPLICATION_MENU: {
        char name[64];
        int idx = 0;
        if (arg_str(arg_json, NULL, name, sizeof(name))) {
            for (int i = 0; i < WSAP_APP_MENU_COUNT; i++) {
                if (!strcasecmp(name, wsap_app_menu_names[i])) {
                    idx = i;
                    break;
                }
            }
        }
        ide->app_menu_index = idx;
        if (!ide->headless) {
            wsap_panels_open_app_menu(ide, idx);
        }
        return true;
    }

    /* --- Branch picker & branches --- */
    case WSAP_ACT_BRANCH_PICKER_CYCLE_BRANCH_FILTER:
        toggle_branch_filter(ide);
        return true;
    case WSAP_ACT_BRANCH_PICKER_DELETE_BRANCH:
        delete_selected_branch(ide, false);
        return true;
    case WSAP_ACT_BRANCH_PICKER_FORCE_DELETE_BRANCH:
        delete_selected_branch(ide, true);
        return true;
    case WSAP_ACT_BRANCH_PICKER_TOGGLE_FILTER_MENU:
        toggle_branch_filter(ide);
        return true;
    case WSAP_ACT_BRANCHES_OPEN_RECENT:
        wsap_modals_open(ide, WSAP_MODAL_BRANCHES);
        return true;

    /* --- Buffer search --- */
    case WSAP_ACT_BUFFER_SEARCH_DEPLOY:
        deploy_buffer_search(ide, false, arg_bool(arg_json, "selection_search_enabled", false));
        return true;
    case WSAP_ACT_BUFFER_SEARCH_DEPLOY_REPLACE:
        deploy_buffer_search(ide, true, false);
        return true;
    case WSAP_ACT_BUFFER_SEARCH_DISMISS:
        if (ide->active_pane) {
            wsap_ide_pane_set_search_open(ide, ide->active_pane, false, false, false);
        }
        return true;
    case WSAP_ACT_BUFFER_SEARCH_FOCUS_EDITOR:
        focus_workspace_editor(ide);
        return true;
    case WSAP_ACT_BUFFER_SEARCH_USE_SELECTION_FOR_FIND:
        deploy_buffer_search(ide, false, true);
        return true;

    /* --- Call hierarchy --- */
    case WSAP_ACT_CALL_HIERARCHY_SHOW_INCOMING_CALLS:
        ide->call_hier_incoming = true;
        ide->call_hier_open = true;
        ide->focus_part = WSAP_FOCUS_CALL_HIERARCHY;
        wsap_ide_activate_dock_panel(ide, WSAP_PANEL_CALL_HIERARCHY);
        return true;
    case WSAP_ACT_CALL_HIERARCHY_TOGGLE_DIRECTION:
        ide->call_hier_incoming = !ide->call_hier_incoming;
        ide->call_hier_open = true;
        wsap_ide_activate_dock_panel(ide, WSAP_PANEL_CALL_HIERARCHY);
        wsap_ide_show_toast(ide, ide->call_hier_incoming ? "Showing incoming calls" : "Showing outgoing calls", NULL);
        return true;

    /* --- Command palette --- */
    case WSAP_ACT_COMMAND_PALETTE_REMOVE_SELECTED:
        wsap_modals_remove_selected(ide);
        return true;
    case WSAP_ACT_COMMAND_PALETTE_TOGGLE:
        if (ide->modal_kind == WSAP_MODAL_COMMAND_PALETTE) {
            wsap_modals_close(ide);
        } else {
            wsap_modals_open(ide, WSAP_MODAL_COMMAND_PALETTE);
        }
        return true;

    /* --- Console & debugger --- */
    case WSAP_ACT_CONSOLE_WATCH_EXPRESSION:
        wsap_ide_activate_dock_panel(ide, WSAP_PANEL_CONSOLE);
        wsap_modals_open_prompt(ide, WSAP_PROMPT_ADD_WATCH, "Add Watch Expression", "");
        return true;
    case WSAP_ACT_DEBUG_PANEL_TOGGLE_FOCUS:
        toggle_tool(ide, WSAP_PANEL_DEBUG, WSAP_FOCUS_DEBUG_PANEL);
        return true;
    case WSAP_ACT_DEBUGGER_CONTINUE:
        if (ide->dap && wsap_dap_continue(ide->dap)) {
            wsap_ide_show_toast(ide, "Debugger continued", NULL);
        } else {
            wsap_ide_show_toast(ide, "No active debug session", NULL);
        }
        return true;
    case WSAP_ACT_DEBUGGER_PAUSE:
        if (ide->dap && wsap_dap_pause(ide->dap)) {
            wsap_ide_show_toast(ide, "Debugger paused", NULL);
        } else {
            wsap_ide_show_toast(ide, "No active debug session", NULL);
        }
        return true;
    case WSAP_ACT_DEBUGGER_STEP_OVER:
        if (!ide->dap || !wsap_dap_step_over(ide->dap)) {
            wsap_ide_show_toast(ide, "No active debug session", NULL);
        }
        return true;
    case WSAP_ACT_DEBUGGER_STEP_INTO:
        if (!ide->dap || !wsap_dap_step_into(ide->dap)) {
            wsap_ide_show_toast(ide, "No active debug session", NULL);
        }
        return true;
    case WSAP_ACT_DEBUGGER_STEP_OUT:
        if (!ide->dap || !wsap_dap_step_out(ide->dap)) {
            wsap_ide_show_toast(ide, "No active debug session", NULL);
        }
        return true;
    case WSAP_ACT_DEBUGGER_STOP:
        if (ide->dap && wsap_dap_stop(ide->dap)) {
            wsap_panels_rebuild_for(ide, WSAP_PANEL_DEBUG);
            wsap_ide_show_toast(ide, "Debug session stopped", NULL);
        } else {
            wsap_ide_show_toast(ide, "No active debug session", NULL);
        }
        return true;
    case WSAP_ACT_DEBUGGER_RERUN:
    case WSAP_ACT_DEBUGGER_RERUN_SESSION:
        if (ide->dap && wsap_dap_rerun(ide->dap)) {
            wsap_ide_show_toast(ide, "Restarted debug session", NULL);
        } else {
            wsap_modals_open(ide, WSAP_MODAL_NEW_PROCESS);
        }
        return true;
    case WSAP_ACT_DEBUGGER_START:
        if (ide->dap && wsap_dap_config_count(ide->dap) > 0u) {
            const wsap_dap_config *cfg = wsap_dap_config_get(ide->dap, 0u);
            if (!ide->headless && cfg && cfg->adapter) {
                wsap_dap_start(ide->dap, cfg->adapter,
                               (const char *const *)cfg->adapter_args,
                               cfg->adapter_arg_count,
                               cfg->program,
                               (const char *const *)cfg->args,
                               cfg->arg_count,
                               cfg->cwd,
                               cfg->attach_pid);
                wsap_ide_activate_dock_panel(ide, WSAP_PANEL_DEBUG);
            } else {
                wsap_modals_open(ide, WSAP_MODAL_NEW_PROCESS);
            }
        } else {
            wsap_modals_open(ide, WSAP_MODAL_NEW_PROCESS);
        }
        return true;
    case WSAP_ACT_DEBUGGER_NEXT_BREAKPOINT_PROPERTY:
        ide->var_selected++;
        wsap_panels_rebuild_for(ide, WSAP_PANEL_DEBUG);
        return true;
    case WSAP_ACT_DEBUGGER_PREVIOUS_BREAKPOINT_PROPERTY:
        if (ide->var_selected > 0u) ide->var_selected--;
        wsap_panels_rebuild_for(ide, WSAP_PANEL_DEBUG);
        return true;
    case WSAP_ACT_DEBUGGER_TOGGLE_ENABLE_BREAKPOINT: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev) {
            uint32_t ln = cursor_line(ev);
            const struct wsap_breakpoint *bp = wsap_breakpoints_find(&ev->breakpoints, ln);
            if (bp) {
                wsap_breakpoints_set_enabled(&ev->breakpoints, ln, !bp->enabled);
                sync_dap_breakpoints(ide, ev);
                invalidate_widget(&ev->widget);
            } else {
                toggle_editor_breakpoint(ide, ev);
            }
        }
        return true;
    }
    case WSAP_ACT_DEBUGGER_TOGGLE_EXPAND_ITEM:
        if (ide->dap) {
            size_t vc = 0u;
            const wsap_dap_variable *vars = wsap_dap_variables(ide->dap, &vc);
            if (vars && ide->var_selected < vc && vars[ide->var_selected].variables_ref > 0) {
                wsap_dap_request_variables(ide->dap, vars[ide->var_selected].variables_ref);
            }
        }
        wsap_panels_rebuild_for(ide, WSAP_PANEL_DEBUG);
        return true;
    case WSAP_ACT_DEBUGGER_TOGGLE_SESSION_PICKER:
        wsap_modals_open(ide, WSAP_MODAL_DEBUG_SESSIONS);
        return true;
    case WSAP_ACT_DEBUGGER_TOGGLE_THREAD_PICKER:
        if (ide->dap) wsap_dap_request_threads(ide->dap);
        wsap_modals_open(ide, WSAP_MODAL_DEBUG_THREADS);
        return true;
    case WSAP_ACT_DEBUGGER_UNSET_BREAKPOINT: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev) {
            uint32_t ln = cursor_line(ev);
            if (wsap_breakpoints_find(&ev->breakpoints, ln)) {
                wsap_breakpoints_toggle(&ev->breakpoints, ln);
                sync_dap_breakpoints(ide, ev);
                invalidate_widget(&ev->widget);
            }
        }
        return true;
    }

    /* --- Developer overlays --- */
    case WSAP_ACT_DEV_RESET_FRAME_OVERLAY_STATS:
        ide->debug_stats_reset = true;
        wsap_ide_show_toast(ide, "Frame overlay stats reset", NULL);
        return true;
    case WSAP_ACT_DEV_TOGGLE_FPS_OVERLAY:
        ide->show_fps = !ide->show_fps;
        ide->settings.show_fps_overlay = ide->show_fps;
        wsap_ide_show_toast(ide, ide->show_fps ? "FPS overlay enabled" : "FPS overlay hidden", NULL);
        return true;
    case WSAP_ACT_DEV_TOGGLE_INSPECTOR:
        ide->show_inspector = !ide->show_inspector;
        wsap_ide_show_toast(ide, ide->show_inspector ? "Inspector enabled" : "Inspector hidden", NULL);
        return true;

    /* --- Diagnostics (center pane tab, matching Zed) --- */
    case WSAP_ACT_DIAGNOSTICS_DEPLOY: {
        ide->focus_part = WSAP_FOCUS_DIAGNOSTICS;
        if (ide->active_pane) {
            for (size_t i = 0u; i < ide->active_pane->tab_count; i++) {
                wsap_tab *t = ide->active_pane->tabs[i];
                if (t && t->kind == WSAP_ITEM_DIAGNOSTICS) {
                    wui_tk_widget *next = wsap_panels_build_diagnostics_view(ide);
                    if (next) {
                        if (t->custom_root) {
                            if (t->custom_root->parent) {
                                wui_tk_widget_remove_child(t->custom_root->parent, t->custom_root);
                            }
                            wui_tk_widget_destroy(t->custom_root);
                        }
                        t->custom_root = next;
                    }
                    wsap_ide_activate_tab(ide, ide->active_pane, i);
                    return true;
                }
            }
        }
        wsap_ide_open_special_tab(ide, WSAP_ITEM_DIAGNOSTICS, "Diagnostics", NULL);
        return true;
    }
    case WSAP_ACT_DIAGNOSTICS_TOGGLE_DIAGNOSTICS_REFRESH:
        ide->diag_refresh_paused = !ide->diag_refresh_paused;
        wsap_ide_show_toast(ide, ide->diag_refresh_paused ? "Diagnostics refresh paused" : "Diagnostics refresh resumed", NULL);
        return true;

    /* --- Editor movement and selection --- */
    case WSAP_ACT_EDITOR_MOVE_LEFT:
    case WSAP_ACT_EDITOR_MOVE_RIGHT:
    case WSAP_ACT_EDITOR_MOVE_UP:
    case WSAP_ACT_EDITOR_MOVE_DOWN:
    case WSAP_ACT_EDITOR_MOVE_PAGE_UP:
    case WSAP_ACT_EDITOR_MOVE_PAGE_DOWN:
    case WSAP_ACT_EDITOR_MOVE_TO_BEGINNING:
    case WSAP_ACT_EDITOR_MOVE_TO_END:
    case WSAP_ACT_EDITOR_MOVE_TO_BEGINNING_OF_LINE:
    case WSAP_ACT_EDITOR_MOVE_TO_END_OF_LINE:
    case WSAP_ACT_EDITOR_MOVE_TO_START_OF_PARAGRAPH:
    case WSAP_ACT_EDITOR_MOVE_TO_END_OF_PARAGRAPH:
    case WSAP_ACT_EDITOR_MOVE_TO_PREVIOUS_WORD_START:
    case WSAP_ACT_EDITOR_MOVE_TO_NEXT_WORD_END:
    case WSAP_ACT_EDITOR_MOVE_TO_PREVIOUS_SUBWORD_START:
    case WSAP_ACT_EDITOR_MOVE_TO_NEXT_SUBWORD_END:
    case WSAP_ACT_EDITOR_MOVE_TO_START_OF_EXCERPT:
    case WSAP_ACT_EDITOR_MOVE_TO_START_OF_NEXT_EXCERPT:
    case WSAP_ACT_EDITOR_MOVE_TO_ENCLOSING_BRACKET:
    case WSAP_ACT_EDITOR_SELECT_LEFT:
    case WSAP_ACT_EDITOR_SELECT_RIGHT:
    case WSAP_ACT_EDITOR_SELECT_UP:
    case WSAP_ACT_EDITOR_SELECT_DOWN:
    case WSAP_ACT_EDITOR_SELECT_PAGE_UP:
    case WSAP_ACT_EDITOR_SELECT_PAGE_DOWN:
    case WSAP_ACT_EDITOR_SELECT_TO_BEGINNING:
    case WSAP_ACT_EDITOR_SELECT_TO_END:
    case WSAP_ACT_EDITOR_SELECT_TO_BEGINNING_OF_LINE:
    case WSAP_ACT_EDITOR_SELECT_TO_END_OF_LINE:
    case WSAP_ACT_EDITOR_SELECT_TO_START_OF_PARAGRAPH:
    case WSAP_ACT_EDITOR_SELECT_TO_END_OF_PARAGRAPH:
    case WSAP_ACT_EDITOR_SELECT_TO_PREVIOUS_WORD_START:
    case WSAP_ACT_EDITOR_SELECT_TO_NEXT_WORD_END:
    case WSAP_ACT_EDITOR_SELECT_TO_PREVIOUS_SUBWORD_START:
    case WSAP_ACT_EDITOR_SELECT_TO_NEXT_SUBWORD_END:
    case WSAP_ACT_EDITOR_SELECT_TO_START_OF_EXCERPT:
    case WSAP_ACT_EDITOR_SELECT_TO_START_OF_NEXT_EXCERPT:
        apply_editor_move_or_select(ide, id, arg_json);
        return true;

    case WSAP_ACT_EDITOR_LINE_UP:
        wsap_editor_view_scroll_rows(wsap_ide_active_editor(ide), -1);
        return true;
    case WSAP_ACT_EDITOR_LINE_DOWN:
        wsap_editor_view_scroll_rows(wsap_ide_active_editor(ide), 1);
        return true;
    case WSAP_ACT_EDITOR_PAGE_UP: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev) wsap_editor_view_scroll_rows(ev, -(int)wsap_editor_view_page_lines(ev));
        return true;
    }
    case WSAP_ACT_EDITOR_PAGE_DOWN: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev) wsap_editor_view_scroll_rows(ev, (int)wsap_editor_view_page_lines(ev));
        return true;
    }
    case WSAP_ACT_EDITOR_SCROLL_CURSOR_CENTER:
        wsap_editor_view_center_caret(wsap_ide_active_editor(ide));
        return true;

    /* --- Editor multi-cursor & selection --- */
    case WSAP_ACT_EDITOR_ADD_SELECTION_ABOVE: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc) {
            wsap_cursors_snapshot_push(&ev->cursors);
            wsap_cursors_add_above(&ev->cursors, ev->doc);
            refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_ADD_SELECTION_BELOW: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc) {
            wsap_cursors_snapshot_push(&ev->cursors);
            wsap_cursors_add_below(&ev->cursors, ev->doc);
            refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_SELECT_NEXT: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc) {
            wsap_cursors_snapshot_push(&ev->cursors);
            if (arg_bool(arg_json, "replace_newest", false) && ev->cursors.count > 1u) {
                wsap_cursors_collapse_to_primary(&ev->cursors);
            }
            wsap_cursors_select_next_match(&ev->cursors, ev->doc, ide->search_opts.case_sensitive);
            refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_SELECT_PREVIOUS: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc) {
            wsap_cursors_snapshot_push(&ev->cursors);
            if (arg_bool(arg_json, "replace_newest", false) && ev->cursors.count > 1u) {
                wsap_cursors_collapse_to_primary(&ev->cursors);
            }
            wsap_cursors_select_prev_match(&ev->cursors, ev->doc, ide->search_opts.case_sensitive);
            refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_SELECT_ALL_MATCHES: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc) {
            wsap_cursors_snapshot_push(&ev->cursors);
            wsap_cursors_select_all_matches(&ev->cursors, ev->doc, ide->search_opts.case_sensitive);
            refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_SELECT_LINE: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc) {
            wsap_cursors_snapshot_push(&ev->cursors);
            wsap_cursors_select_line(&ev->cursors, ev->doc);
            refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_SELECT_ALL: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc) {
            wsap_cursors_snapshot_push(&ev->cursors);
            wsap_cursors_select_all(&ev->cursors, ev->doc);
            refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_UNDO_SELECTION: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc) {
            wsap_cursors_undo(&ev->cursors, ev->doc);
            refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_REDO_SELECTION: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc) {
            wsap_cursors_redo(&ev->cursors, ev->doc);
            refresh_editor(ide, ev);
        }
        return true;
    }

    /* --- Editor editing --- */
    case WSAP_ACT_EDITOR_BACKSPACE: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && !ev->read_only) {
            wsap_edit_backspace(&ev->cursors, ev->doc);
            reparse_and_refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_DELETE: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && !ev->read_only) {
            wsap_edit_delete(&ev->cursors, ev->doc);
            reparse_and_refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_DELETE_LINE: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && !ev->read_only) {
            editor_document_break_undo(ev->doc);
            wsap_edit_delete_line(&ev->cursors, ev->doc);
            reparse_and_refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_DELETE_TO_BEGINNING_OF_LINE: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && !ev->read_only) {
            editor_document_break_undo(ev->doc);
            wsap_edit_delete_to_line_start(&ev->cursors, ev->doc);
            reparse_and_refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_DELETE_TO_END_OF_LINE: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && !ev->read_only) {
            editor_document_break_undo(ev->doc);
            wsap_edit_delete_to_line_end(&ev->cursors, ev->doc);
            reparse_and_refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_DELETE_TO_NEXT_WORD_END: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && !ev->read_only) {
            wsap_edit_delete_word_next(&ev->cursors, ev->doc);
            reparse_and_refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_DELETE_TO_PREVIOUS_WORD_START: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && !ev->read_only) {
            wsap_edit_delete_word_prev(&ev->cursors, ev->doc);
            reparse_and_refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_DELETE_TO_NEXT_SUBWORD_END: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && !ev->read_only) {
            wsap_edit_delete_subword_next(&ev->cursors, ev->doc);
            reparse_and_refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_DELETE_TO_PREVIOUS_SUBWORD_START: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && !ev->read_only) {
            wsap_edit_delete_subword_prev(&ev->cursors, ev->doc);
            reparse_and_refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_NEWLINE: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && !ev->read_only) {
            editor_document_break_undo(ev->doc);
            wsap_edit_newline(&ev->cursors, ev->doc);
            reparse_and_refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_NEWLINE_ABOVE: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && !ev->read_only) {
            editor_document_break_undo(ev->doc);
            wsap_edit_newline_above(&ev->cursors, ev->doc);
            reparse_and_refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_NEWLINE_BELOW: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && !ev->read_only) {
            editor_document_break_undo(ev->doc);
            wsap_edit_newline_below(&ev->cursors, ev->doc);
            reparse_and_refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_TAB: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && !ev->read_only) {
            editor_document_break_undo(ev->doc);
            wsap_edit_tab(&ev->cursors, ev->doc, ev->tab_size, ev->soft_tabs);
            reparse_and_refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_BACKTAB: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && !ev->read_only) {
            editor_document_break_undo(ev->doc);
            wsap_edit_backtab(&ev->cursors, ev->doc, ev->tab_size, ev->soft_tabs);
            reparse_and_refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_INDENT: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && !ev->read_only) {
            editor_document_break_undo(ev->doc);
            wsap_edit_indent(&ev->cursors, ev->doc, ev->tab_size, ev->soft_tabs);
            reparse_and_refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_OUTDENT: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && !ev->read_only) {
            editor_document_break_undo(ev->doc);
            wsap_edit_outdent(&ev->cursors, ev->doc, ev->tab_size, ev->soft_tabs);
            reparse_and_refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_MOVE_LINE_UP: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && !ev->read_only) {
            editor_document_break_undo(ev->doc);
            wsap_edit_move_line_up(&ev->cursors, ev->doc);
            reparse_and_refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_MOVE_LINE_DOWN: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && !ev->read_only) {
            editor_document_break_undo(ev->doc);
            wsap_edit_move_line_down(&ev->cursors, ev->doc);
            reparse_and_refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_DUPLICATE_LINE_UP: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && !ev->read_only) {
            editor_document_break_undo(ev->doc);
            wsap_edit_duplicate_line_up(&ev->cursors, ev->doc);
            reparse_and_refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_DUPLICATE_LINE_DOWN: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && !ev->read_only) {
            editor_document_break_undo(ev->doc);
            wsap_edit_duplicate_line_down(&ev->cursors, ev->doc);
            reparse_and_refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_JOIN_LINES: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && !ev->read_only) {
            editor_document_break_undo(ev->doc);
            wsap_edit_join_lines(&ev->cursors, ev->doc);
            reparse_and_refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_REWRAP: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && !ev->read_only) {
            int64_t width = arg_int(arg_json, "width", 0);
            if (width <= 0) {
                width = arg_int(arg_json, "column", 0);
            }
            if (width <= 0) {
                width = arg_int(arg_json, "preferred_line_length", 0);
            }
            if (width <= 0 && ev->soft_wrap && ev->cell_w > 0 &&
                ev->widget.bounds.width > ev->gutter_w + 16) {
                width = (int64_t)((ev->widget.bounds.width - ev->gutter_w - 16) / ev->cell_w);
                if (width > 240) {
                    width = 240;
                }
            }
            if (width <= 0) {
                width = 80;
            } else if (width < 20) {
                width = 20;
            } else if (width > 500) {
                width = 500;
            }
            editor_document_break_undo(ev->doc);
            wsap_edit_rewrap(&ev->cursors, ev->doc, (uint32_t)width);
            reparse_and_refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_TRANSPOSE: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && !ev->read_only) {
            editor_document_break_undo(ev->doc);
            wsap_edit_transpose(&ev->cursors, ev->doc);
            reparse_and_refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_TOGGLE_COMMENTS: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && !ev->read_only) {
            editor_document_break_undo(ev->doc);
            wsap_edit_toggle_line_comment(&ev->cursors, ev->doc, editor_line_comment(ev));
            if (arg_bool(arg_json, "advance_downwards", false)) {
                wsap_cursors_move_down(&ev->cursors, ev->doc, false);
            }
            reparse_and_refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_TOGGLE_BLOCK_COMMENTS: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && !ev->read_only) {
            const char *open = NULL, *close = NULL;
            if (editor_block_comment(ev, &open, &close)) {
                editor_document_break_undo(ev->doc);
                wsap_edit_toggle_block_comment(&ev->cursors, ev->doc, open, close);
                reparse_and_refresh_editor(ide, ev);
            }
        }
        return true;
    }
    case WSAP_ACT_EDITOR_KILL_RING_CUT: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && !ev->read_only) {
            editor_document_break_undo(ev->doc);
            wsap_edit_cut_to_line_end(&ev->cursors, ev->doc, &ev->kill_ring);
            reparse_and_refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_KILL_RING_YANK: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && !ev->read_only) {
            editor_document_break_undo(ev->doc);
            wsap_edit_yank(&ev->cursors, ev->doc, &ev->kill_ring);
            reparse_and_refresh_editor(ide, ev);
        }
        return true;
    }

    /* --- Editor clipboard & undo/redo --- */
    case WSAP_ACT_EDITOR_COPY: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev) {
            char *text = wsap_editor_view_copy_selection(ev);
            if (text) {
                copy_text_to_clipboard(ide, text);
                wsap_ide_show_toast(ide, "Copied selection", NULL);
                free(text);
            }
        }
        return true;
    }
    case WSAP_ACT_EDITOR_CUT: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && !ev->read_only) {
            char *text = wsap_editor_view_cut_selection(ev);
            if (text) {
                copy_text_to_clipboard(ide, text);
                free(text);
                reparse_and_refresh_editor(ide, ev);
            }
        }
        return true;
    }
    case WSAP_ACT_EDITOR_PASTE:
        request_clipboard_paste(ide);
        return true;
    case WSAP_ACT_EDITOR_COPY_PATH: {
        const char *path = active_file_path(ide);
        if (path) {
            copy_text_to_clipboard(ide, path);
            wsap_ide_show_toast(ide, path, NULL);
        } else {
            wsap_ide_show_toast(ide, "No active file path", NULL);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_UNDO: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && !ev->read_only) {
            struct editor_edit_range range = { 0 };
            if (editor_document_undo(ev->doc, &range)) {
                wsap_editor_vim_cancel_visual(ev);
                uint64_t off = range.offset + range.length;
                wsap_cursors_set(&ev->cursors, off, off);
                wsap_cursors_normalize(&ev->cursors, ev->doc);
                reparse_and_refresh_editor(ide, ev);
            }
        }
        return true;
    }
    case WSAP_ACT_EDITOR_REDO: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && !ev->read_only) {
            struct editor_edit_range range = { 0 };
            if (editor_document_redo(ev->doc, &range)) {
                wsap_editor_vim_cancel_visual(ev);
                uint64_t off = range.offset + range.length;
                wsap_cursors_set(&ev->cursors, off, off);
                wsap_cursors_normalize(&ev->cursors, ev->doc);
                reparse_and_refresh_editor(ide, ev);
            }
        }
        return true;
    }

    /* --- Editor folding --- */
    case WSAP_ACT_EDITOR_FOLD: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->folds) {
            struct wsap_syntax_fold enc;
            if (find_enclosing_syntax_fold(ev->syntax, cursor_line(ev), &enc)) {
                editor_folds_add(ev->folds, enc.start_line, enc.end_line, NULL);
                editor_folds_normalize(ev->folds);
                invalidate_widget(&ev->widget);
            }
        }
        return true;
    }
    case WSAP_ACT_EDITOR_UNFOLD_LINES: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev) {
            uint32_t ln = cursor_line(ev);
            unfold_matching_lines(ev, ln, ln, false);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_TOGGLE_FOLD:
        toggle_fold_at_caret(wsap_ide_active_editor(ide));
        return true;
    case WSAP_ACT_EDITOR_FOLD_ALL: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev) wsap_editor_view_fold_at_level(ev, 0u);
        return true;
    }
    case WSAP_ACT_EDITOR_UNFOLD_ALL: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev) wsap_editor_view_unfold_all(ev);
        return true;
    }
    case WSAP_ACT_EDITOR_TOGGLE_FOLD_ALL: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->folds) {
            if (editor_folds_count(ev->folds) > 0u) wsap_editor_view_unfold_all(ev);
            else wsap_editor_view_fold_at_level(ev, 0u);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_FOLD_RECURSIVE:
        fold_recursive_at_caret(wsap_ide_active_editor(ide));
        return true;
    case WSAP_ACT_EDITOR_UNFOLD_RECURSIVE:
        unfold_recursive_at_caret(wsap_ide_active_editor(ide));
        return true;
    case WSAP_ACT_EDITOR_FOLD_AT_LEVEL_1:
        if (wsap_ide_active_editor(ide)) wsap_editor_view_fold_at_level(wsap_ide_active_editor(ide), 0u);
        return true;
    case WSAP_ACT_EDITOR_FOLD_AT_LEVEL_2:
        if (wsap_ide_active_editor(ide)) wsap_editor_view_fold_at_level(wsap_ide_active_editor(ide), 1u);
        return true;
    case WSAP_ACT_EDITOR_FOLD_AT_LEVEL_3:
        if (wsap_ide_active_editor(ide)) wsap_editor_view_fold_at_level(wsap_ide_active_editor(ide), 2u);
        return true;
    case WSAP_ACT_EDITOR_FOLD_AT_LEVEL_4:
        if (wsap_ide_active_editor(ide)) wsap_editor_view_fold_at_level(wsap_ide_active_editor(ide), 3u);
        return true;
    case WSAP_ACT_EDITOR_FOLD_AT_LEVEL_5:
        if (wsap_ide_active_editor(ide)) wsap_editor_view_fold_at_level(wsap_ide_active_editor(ide), 4u);
        return true;
    case WSAP_ACT_EDITOR_FOLD_AT_LEVEL_6:
        if (wsap_ide_active_editor(ide)) wsap_editor_view_fold_at_level(wsap_ide_active_editor(ide), 5u);
        return true;
    case WSAP_ACT_EDITOR_FOLD_AT_LEVEL_7:
        if (wsap_ide_active_editor(ide)) wsap_editor_view_fold_at_level(wsap_ide_active_editor(ide), 6u);
        return true;
    case WSAP_ACT_EDITOR_FOLD_AT_LEVEL_8:
        if (wsap_ide_active_editor(ide)) wsap_editor_view_fold_at_level(wsap_ide_active_editor(ide), 7u);
        return true;
    case WSAP_ACT_EDITOR_FOLD_AT_LEVEL_9:
        if (wsap_ide_active_editor(ide)) wsap_editor_view_fold_at_level(wsap_ide_active_editor(ide), 8u);
        return true;

    /* --- Editor toggles & annotations --- */
    case WSAP_ACT_EDITOR_TOGGLE_LINE_NUMBERS: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        ide->settings.line_numbers = (uint8_t)((ide->settings.line_numbers + 1u) % 3u);
        if (ev) {
            ev->line_numbers = ide->settings.line_numbers;
            invalidate_widget(&ev->widget);
        }
        const char *mode = ide->settings.line_numbers == 0u ? "Line numbers: off"
                         : ide->settings.line_numbers == 1u ? "Line numbers: absolute"
                         : "Line numbers: relative";
        wsap_ide_show_toast(ide, mode, NULL);
        return true;
    }
    case WSAP_ACT_EDITOR_TOGGLE_SOFT_WRAP: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        ide->settings.soft_wrap = !ide->settings.soft_wrap;
        if (ev) {
            ev->soft_wrap = ide->settings.soft_wrap;
            invalidate_widget(&ev->widget);
            wsap_ide_update_statusbar(ide);
        }
        wsap_ide_show_toast(ide, ide->settings.soft_wrap ? "Soft wrap enabled" : "Soft wrap disabled", NULL);
        return true;
    }
    case WSAP_ACT_EDITOR_TOGGLE_INLAY_HINTS: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        ide->settings.inlay_hints = !ide->settings.inlay_hints;
        if (ev) {
            ev->show_inlay_hints = ide->settings.inlay_hints;
            invalidate_widget(&ev->widget);
        }
        wsap_ide_show_toast(ide, ide->settings.inlay_hints ? "Inlay hints enabled" : "Inlay hints hidden", NULL);
        return true;
    }
    case WSAP_ACT_EDITOR_TOGGLE_BREAKPOINT:
        toggle_editor_breakpoint(ide, wsap_ide_active_editor(ide));
        return true;
    case WSAP_ACT_EDITOR_EDIT_LOG_BREAKPOINT: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        dispatch_lsp_cache *slot = dispatch_cache_for(ide);
        if (ev && ev->doc && slot) {
            uint32_t ln = cursor_line(ev);
            const struct wsap_breakpoint *bp = wsap_breakpoints_find(&ev->breakpoints, ln);
            const char *init = (bp && bp->log_message[0]) ? bp->log_message : "";
            slot->mut_ide = ide;
            slot->log_bp_ev = ev;
            slot->log_bp_doc = ev->doc;
            slot->log_bp_line = ln;
            wsap_modals_prompt_text(ide, "Log Breakpoint",
                                    "Log message (leave empty to clear)",
                                    init, log_bp_submit_cb, slot);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_GO_TO_NEXT_CHANGE:
    case WSAP_ACT_EDITOR_GO_TO_HUNK: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        uint32_t next = 0u;
        if (ev && wsap_diff_hunks_next(&ev->diff_hunks, cursor_line(ev), &next)) {
            jump_editor_to_line(ide, ev, next);
        } else {
            wsap_ide_show_toast(ide, "No next change hunk", NULL);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_GO_TO_PREVIOUS_CHANGE:
    case WSAP_ACT_EDITOR_GO_TO_PREVIOUS_HUNK: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        uint32_t prev = 0u;
        if (ev && wsap_diff_hunks_prev(&ev->diff_hunks, cursor_line(ev), &prev)) {
            jump_editor_to_line(ide, ev, prev);
        } else {
            wsap_ide_show_toast(ide, "No previous change hunk", NULL);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_TOGGLE_SELECTED_DIFF_HUNKS: {
        char rel[1024];
        if (git_target_rel_path(ide, rel, sizeof(rel), NULL)) {
            wsap_ide_open_git_diff(ide, rel, false);
        } else {
            wsap_ide_show_toast(ide, "No diff hunks for active buffer", NULL);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_EXPAND_ALL_DIFF_HUNKS: {
        wsap_ide_refresh_git_for_active(ide);
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        char msg[96];
        snprintf(msg, sizeof(msg), "%zu diff hunk(s) loaded",
                 ev ? ev->diff_hunks.count : 0u);
        wsap_ide_show_toast(ide, msg, NULL);
        return true;
    }
    case WSAP_ACT_EDITOR_BLAME_HOVER: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev) {
            ev->inline_blame_enabled = !ev->inline_blame_enabled;
            ev->blaming_hover = ev->inline_blame_enabled;
            if (ev->inline_blame_enabled) {
                wsap_ide_request_blame(ide);
                ev->last_caret_line_valid = false;
                if (ev->on_caret_line_changed && ev->doc) {
                    ev->on_caret_line_changed(ev->cb_ud, ev, cursor_line(ev));
                }
                wsap_ide_show_toast(ide, "Inline git blame enabled", NULL);
            } else {
                wsap_editor_view_set_popup(ev, NULL, NULL, NULL, false);
                wsap_ide_show_toast(ide, "Inline git blame hidden", NULL);
            }
            wui_tk_widget_invalidate_flags(&ev->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_GO_TO_DIAGNOSTIC:
        goto_diagnostic(ide, wsap_ide_active_editor(ide), 1, arg_json);
        return true;
    case WSAP_ACT_EDITOR_GO_TO_PREVIOUS_DIAGNOSTIC:
        goto_diagnostic(ide, wsap_ide_active_editor(ide), -1, arg_json);
        return true;
    case WSAP_ACT_EDITOR_OPEN_CONTEXT_MENU: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        wui_tk_vec2i pos = { 80, 80 };
        if (ev) {
            pos = (wui_tk_vec2i){ ev->widget.bounds.x + ev->gutter_w + 16,
                                  ev->widget.bounds.y + 32 };
        }
        if (!ide->headless) {
            wsap_panels_open_editor_context_menu(ide, pos);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_CONTEXT_MENU_FIRST: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ide->modal_kind == WSAP_MODAL_NONE && ev &&
            wsap_editor_view_popup_is_interactive(ev)) {
            wsap_editor_view_popup_move(ev, INT_MIN);
        } else {
            wsap_modals_move_selection(ide, 0, -1);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_CONTEXT_MENU_LAST: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ide->modal_kind == WSAP_MODAL_NONE && ev &&
            wsap_editor_view_popup_is_interactive(ev)) {
            wsap_editor_view_popup_move(ev, INT_MAX);
        } else {
            wsap_modals_move_selection(ide, 0, 1);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_CONTEXT_MENU_NEXT: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ide->modal_kind == WSAP_MODAL_NONE && ev &&
            wsap_editor_view_popup_is_interactive(ev)) {
            wsap_editor_view_popup_move(ev, 1);
        } else {
            wsap_modals_move_selection(ide, 1, 0);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_CONTEXT_MENU_PREVIOUS: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ide->modal_kind == WSAP_MODAL_NONE && ev &&
            wsap_editor_view_popup_is_interactive(ev)) {
            wsap_editor_view_popup_move(ev, -1);
        } else {
            wsap_modals_move_selection(ide, -1, 0);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_DEBUGGER_HOVER_COLLAPSE_SELECTED: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->popup_visible && ev->debug_hover_active) {
            wsap_editor_view_debug_hover_expand(ev, false);
        } else {
            wsap_panels_rebuild_for(ide, WSAP_PANEL_DEBUG);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_DEBUGGER_HOVER_EXPAND_SELECTED: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->popup_visible && ev->debug_hover_active) {
            wsap_editor_view_debug_hover_expand(ev, true);
        } else {
            wsap_panels_rebuild_for(ide, WSAP_PANEL_DEBUG);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_DEBUGGER_HOVER_SELECT_NEXT: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->popup_visible && ev->debug_hover_active) {
            wsap_editor_view_debug_hover_move(ev, 1);
        } else {
            ide->var_selected++;
            wsap_panels_rebuild_for(ide, WSAP_PANEL_DEBUG);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_DEBUGGER_HOVER_SELECT_PREVIOUS: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->popup_visible && ev->debug_hover_active) {
            wsap_editor_view_debug_hover_move(ev, -1);
        } else {
            if (ide->var_selected > 0u) ide->var_selected--;
            wsap_panels_rebuild_for(ide, WSAP_PANEL_DEBUG);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_REVEAL_IN_FILE_MANAGER: {
        const char *path = active_file_path(ide);
        if (!path) {
            wsap_ide_show_toast(ide, "No saved file to reveal", NULL);
        } else if (!ide->headless) {
            wsap_project_reveal_in_file_manager(path);
        } else {
            wsap_ide_show_toast(ide, "Reveal skipped in headless mode", NULL);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_SHOW_CHARACTER_PALETTE:
        wsap_modals_open_char_palette(ide);
        return true;

    /* --- Editor snippets & syntax-tree selection --- */
    case WSAP_ACT_EDITOR_NEXT_SNIPPET_TABSTOP: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && wsap_snippets_next(&ev->snippets, &ev->cursors)) {
            refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_PREVIOUS_SNIPPET_TABSTOP: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && wsap_snippets_prev(&ev->snippets, &ev->cursors)) {
            refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_SELECT_LARGER_SYNTAX_NODE: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->syntax) {
            const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
            uint32_t s = 0u, e = 0u;
            if (wsap_syntax_select_larger(ev->syntax,
                                          (uint32_t)wsap_cursor_start(*pc),
                                          (uint32_t)wsap_cursor_end(*pc), &s, &e)) {
                apply_syntax_selection(ide, ev, s, e);
            }
        }
        return true;
    }
    case WSAP_ACT_EDITOR_SELECT_SMALLER_SYNTAX_NODE: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->syntax) {
            const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
            uint32_t s = 0u, e = 0u;
            if (wsap_syntax_select_smaller(ev->syntax,
                                           (uint32_t)wsap_cursor_start(*pc),
                                           (uint32_t)wsap_cursor_end(*pc), &s, &e)) {
                apply_syntax_selection(ide, ev, s, e);
            }
        }
        return true;
    }
    case WSAP_ACT_EDITOR_SELECT_NEXT_SYNTAX_NODE: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->syntax) {
            const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
            uint32_t s = 0u, e = 0u;
            if (wsap_syntax_select_next(ev->syntax,
                                        (uint32_t)wsap_cursor_start(*pc),
                                        (uint32_t)wsap_cursor_end(*pc), &s, &e)) {
                apply_syntax_selection(ide, ev, s, e);
            }
        }
        return true;
    }
    case WSAP_ACT_EDITOR_SELECT_PREVIOUS_SYNTAX_NODE: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->syntax) {
            const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
            uint32_t s = 0u, e = 0u;
            if (wsap_syntax_select_prev(ev->syntax,
                                        (uint32_t)wsap_cursor_start(*pc),
                                        (uint32_t)wsap_cursor_end(*pc), &s, &e)) {
                apply_syntax_selection(ide, ev, s, e);
            }
        }
        return true;
    }
    case WSAP_ACT_EDITOR_SELECT_ENCLOSING_SYMBOL: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->syntax) {
            const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
            uint32_t s = 0u, e = 0u;
            if (wsap_syntax_select_enclosing_symbol(ev->syntax, (uint32_t)pc->head, &s, &e)) {
                apply_syntax_selection(ide, ev, s, e);
            }
        }
        return true;
    }
    case WSAP_ACT_EDITOR_OPEN_SELECTIONS_IN_MULTIBUFFER:
        open_selections_in_new_tab(ide, wsap_ide_active_editor(ide));
        return true;
    case WSAP_ACT_EDITOR_EXPAND_EXCERPTS:
        wsap_ide_refresh_git_for_active(ide);
        return true;
    case WSAP_ACT_EDITOR_OPEN_EXCERPTS:
        open_selections_in_new_tab(ide, wsap_ide_active_editor(ide));
        return true;
    case WSAP_ACT_EDITOR_OPEN_EXCERPTS_SPLIT:
        wsap_ide_split_pane(ide, WSAP_SPLIT_HORIZONTAL, false);
        open_selections_in_new_tab(ide, wsap_ide_active_editor(ide));
        return true;

    /* --- Editor LSP & completions --- */
    case WSAP_ACT_EDITOR_SHOW_COMPLETIONS:
        wsap_dispatch_trigger_completion(ide, 0, true);
        return true;
    case WSAP_ACT_EDITOR_SHOW_WORD_COMPLETIONS:
        show_word_completions(ide, wsap_ide_active_editor(ide));
        return true;
    case WSAP_ACT_EDITOR_COMPOSE_COMPLETION:
    case WSAP_ACT_EDITOR_CONFIRM_COMPLETION: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev) {
            if (wsap_editor_view_popup_is_interactive(ev)) {
                wsap_editor_view_popup_accept(ev, false);
            } else if (ev->popup_visible) {
                wsap_editor_view_popup_dismiss(ev);
            }
        }
        return true;
    }
    case WSAP_ACT_EDITOR_CONFIRM_COMPLETION_REPLACE: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev) {
            if (wsap_editor_view_popup_is_interactive(ev)) {
                wsap_editor_view_popup_accept(ev, true);
            } else if (ev->popup_visible) {
                wsap_editor_view_popup_dismiss(ev);
            }
        }
        return true;
    }
    case WSAP_ACT_EDITOR_HOVER: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && lsp_ready_or_toast(ide, ev)) {
            char *uri = NULL;
            wsap_lsp_position pos = { 0 };
            if (active_lsp_pos(ev, &uri, &pos)) {
                wsap_lsp_hover(ide->lsp, uri, pos, lsp_hover_cb, ide);
                free(uri);
            }
        }
        return true;
    }
    case WSAP_ACT_EDITOR_SHOW_SIGNATURE_HELP: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && lsp_ready_or_toast(ide, ev)) {
            char *uri = NULL;
            wsap_lsp_position pos = { 0 };
            if (active_lsp_pos(ev, &uri, &pos)) {
                wsap_lsp_signature_help(ide->lsp, uri, pos, lsp_signature_cb, ide);
                free(uri);
            }
        }
        return true;
    }
    case WSAP_ACT_EDITOR_SIGNATURE_HELP_NEXT:
    case WSAP_ACT_EDITOR_SIGNATURE_HELP_PREVIOUS: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        dispatch_lsp_cache *slot = dispatch_cache_for(ide);
        if (ev && ev->doc && slot && slot->sig_count > 0u &&
            slot->sig_ev == ev && slot->sig_doc == ev->doc) {
            if (id == WSAP_ACT_EDITOR_SIGNATURE_HELP_NEXT) {
                slot->sig_active = (slot->sig_active + 1u) % slot->sig_count;
            } else {
                slot->sig_active = (slot->sig_active + slot->sig_count - 1u) % slot->sig_count;
            }
            show_cached_signature(slot);
            return true;
        }
        if (ev && lsp_ready_or_toast(ide, ev)) {
            char *uri = NULL;
            wsap_lsp_position pos = { 0 };
            if (active_lsp_pos(ev, &uri, &pos)) {
                wsap_lsp_signature_help(ide->lsp, uri, pos, lsp_signature_cb, ide);
                free(uri);
            }
        }
        return true;
    }
    case WSAP_ACT_EDITOR_GO_TO_DEFINITION:
    case WSAP_ACT_EDITOR_GO_TO_DEFINITION_SPLIT: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && lsp_ready_or_toast(ide, ev)) {
            char *uri = NULL;
            wsap_lsp_position pos = { 0 };
            if (active_lsp_pos(ev, &uri, &pos)) {
                wsap_lsp_definition(ide->lsp, uri, pos,
                                    id == WSAP_ACT_EDITOR_GO_TO_DEFINITION_SPLIT
                                        ? lsp_location_split_cb : lsp_location_cb,
                                    ide);
                free(uri);
            }
        }
        return true;
    }
    case WSAP_ACT_EDITOR_GO_TO_DECLARATION:
    case WSAP_ACT_EDITOR_GO_TO_DECLARATION_SPLIT: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && lsp_ready_or_toast(ide, ev)) {
            char *uri = NULL;
            wsap_lsp_position pos = { 0 };
            if (active_lsp_pos(ev, &uri, &pos)) {
                wsap_lsp_declaration(ide->lsp, uri, pos,
                                     id == WSAP_ACT_EDITOR_GO_TO_DECLARATION_SPLIT
                                         ? lsp_location_split_cb : lsp_location_cb,
                                     ide);
                free(uri);
            }
        }
        return true;
    }
    case WSAP_ACT_EDITOR_GO_TO_TYPE_DEFINITION:
    case WSAP_ACT_EDITOR_GO_TO_TYPE_DEFINITION_SPLIT: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && lsp_ready_or_toast(ide, ev)) {
            char *uri = NULL;
            wsap_lsp_position pos = { 0 };
            if (active_lsp_pos(ev, &uri, &pos)) {
                wsap_lsp_type_definition(ide->lsp, uri, pos,
                                         id == WSAP_ACT_EDITOR_GO_TO_TYPE_DEFINITION_SPLIT
                                             ? lsp_location_split_cb : lsp_location_cb,
                                         ide);
                free(uri);
            }
        }
        return true;
    }
    case WSAP_ACT_EDITOR_GO_TO_IMPLEMENTATION: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && lsp_ready_or_toast(ide, ev)) {
            char *uri = NULL;
            wsap_lsp_position pos = { 0 };
            if (active_lsp_pos(ev, &uri, &pos)) {
                wsap_lsp_implementation(ide->lsp, uri, pos, lsp_location_cb, ide);
                free(uri);
            }
        }
        return true;
    }
    case WSAP_ACT_EDITOR_FIND_ALL_REFERENCES: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && lsp_ready_or_toast(ide, ev)) {
            char *uri = NULL;
            wsap_lsp_position pos = { 0 };
            if (active_lsp_pos(ev, &uri, &pos)) {
                wsap_lsp_references(ide->lsp, uri, pos, true, lsp_references_cb, ide);
                free(uri);
            }
        }
        return true;
    }
    case WSAP_ACT_EDITOR_RENAME: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        char new_name[sizeof(ide->lsp_args_query)] = { 0 };
        if (!arg_str(arg_json, "name", new_name, sizeof(new_name))) {
            (void)arg_str(arg_json, NULL, new_name, sizeof(new_name));
        }
        if (ev && lsp_ready_or_toast(ide, ev)) {
            if (new_name[0]) {
                char *uri = NULL;
                wsap_lsp_position pos = { 0 };
                if (active_lsp_pos(ev, &uri, &pos)) {
                    wsap_lsp_rename(ide->lsp, uri, pos, new_name,
                                    lsp_workspace_edit_cb, ide);
                    free(uri);
                }
                return true;
            }
            if (wsap_lsp_supports_prepare_rename(ide->lsp)) {
                dispatch_lsp_cache *slot = dispatch_cache_for(ide);
                char *uri = NULL;
                wsap_lsp_position pos = { 0 };
                if (slot && active_lsp_pos(ev, &uri, &pos)) {
                    int64_t req_id = wsap_lsp_prepare_rename(ide->lsp, uri, pos,
                                                             lsp_prepare_rename_cb, ide);
                    free(uri);
                    if (req_id > 0) {
                        const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
                        slot->prep_req_id = req_id;
                        slot->prep_in_flight = true;
                        slot->prep_ev = ev;
                        slot->prep_doc = ev->doc;
                        slot->prep_rev = editor_document_revision(ev->doc);
                        slot->prep_caret = pc ? pc->head : 0u;
                        return true;
                    }
                } else {
                    free(uri);
                }
            }
            open_rename_prompt_with_selection(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_CONFIRM_RENAME: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ide->modal_kind == WSAP_MODAL_PROMPT &&
            ide->prompt_kind == WSAP_PROMPT_RENAME_SYMBOL && ide->modal_input) {
            const char *new_name = wui_tk_input_text(ide->modal_input);
            if (new_name && new_name[0] && lsp_ready_or_toast(ide, ev)) {
                char *uri = NULL;
                wsap_lsp_position pos = { 0 };
                if (active_lsp_pos(ev, &uri, &pos)) {
                    wsap_lsp_rename(ide->lsp, uri, pos, new_name,
                                    lsp_workspace_edit_cb, ide);
                    free(uri);
                }
            }
            wsap_modals_close(ide);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_TOGGLE_CODE_ACTIONS: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev) {
            request_code_actions(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_EDITOR_CONFIRM_CODE_ACTION:
        if (ide->modal_kind != WSAP_MODAL_NONE) {
            wsap_modals_confirm(ide, false);
        } else {
            wsap_editor_view *ev = wsap_ide_active_editor(ide);
            if (ev) {
                if (wsap_editor_view_popup_is_interactive(ev)) {
                    wsap_editor_view_popup_accept(ev, false);
                } else {
                    wsap_editor_view_set_popup(ev, NULL, NULL, NULL, false);
                }
            }
        }
        return true;
    case WSAP_ACT_EDITOR_FORMAT: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && lsp_ready_or_toast(ide, ev)) {
            char *uri = NULL;
            wsap_lsp_position pos = { 0 };
            if (active_lsp_pos(ev, &uri, &pos)) {
                wsap_lsp_formatting(ide->lsp, uri, ev->tab_size ? ev->tab_size : 4u,
                                    ev->soft_tabs, lsp_format_cb, ide);
                free(uri);
            }
        }
        return true;
    }
    case WSAP_ACT_EDITOR_FORMAT_SELECTIONS: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && lsp_ready_or_toast(ide, ev)) {
            char *uri = NULL;
            wsap_lsp_range range = { 0 };
            if (active_lsp_range(ev, &uri, &range)) {
                wsap_lsp_range_formatting(ide->lsp, uri, range,
                                          ev->tab_size ? ev->tab_size : 4u,
                                          ev->soft_tabs, lsp_format_cb, ide);
                free(uri);
            }
        }
        return true;
    }
    case WSAP_ACT_EDITOR_ORGANIZE_IMPORTS: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && lsp_ready_or_toast(ide, ev)) {
            char *uri = NULL;
            wsap_lsp_range range = { 0 };
            if (active_lsp_range(ev, &uri, &range)) {
                wsap_lsp_organize_imports(ide->lsp, uri, range, lsp_workspace_edit_cb, ide);
                free(uri);
            }
        }
        return true;
    }
    case WSAP_ACT_EDITOR_CANCEL: {
        if (ide->modal_kind != WSAP_MODAL_NONE) {
            wsap_modals_close(ide);
            return true;
        }
        if (ide->active_pane && ide->active_pane->buffer_search_open) {
            wsap_ide_pane_set_search_open(ide, ide->active_pane, false, false, false);
            return true;
        }
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev) {
            if (ev->popup_visible || ev->blaming_hover) {
                ev->blaming_hover = false;
                wsap_editor_view_set_popup(ev, NULL, NULL, NULL, false);
            } else if (ev->snippets.active) {
                wsap_snippets_clear(&ev->snippets);
            } else if (ev->cursors.count > 1u) {
                wsap_cursors_collapse_to_primary(&ev->cursors);
                invalidate_widget(&ev->widget);
            } else {
                const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
                if (pc && !wsap_cursor_empty(*pc)) {
                    wsap_cursors_set(&ev->cursors, pc->head, pc->head);
                    invalidate_widget(&ev->widget);
                }
            }
        }
        return true;
    }

    /* --- Selectors & finders --- */
    case WSAP_ACT_ENCODING_SELECTOR_TOGGLE:
        wsap_modals_open(ide, WSAP_MODAL_ENCODINGS);
        return true;
    case WSAP_ACT_FILE_FINDER_TOGGLE:
        if (ide->modal_kind == WSAP_MODAL_FILE_FINDER) wsap_modals_close(ide);
        else wsap_modals_open(ide, WSAP_MODAL_FILE_FINDER);
        return true;
    case WSAP_ACT_GO_TO_LINE_TOGGLE:
        if (ide->modal_kind == WSAP_MODAL_GO_TO_LINE) wsap_modals_close(ide);
        else wsap_modals_open(ide, WSAP_MODAL_GO_TO_LINE);
        return true;
    case WSAP_ACT_LANGUAGE_SELECTOR_TOGGLE:
        wsap_modals_open(ide, WSAP_MODAL_LANGUAGES);
        return true;
    case WSAP_ACT_LSP_COMMAND_SELECTOR_TOGGLE_ARGUMENTS_FOCUS:
        (void)wsap_modals_toggle_lsp_arguments_focus(ide);
        return true;
    case WSAP_ACT_LSP_TOOL_TOGGLE_MENU:
        wsap_modals_open(ide, WSAP_MODAL_LSP_COMMANDS);
        return true;

    /* --- Git actions --- */
    case WSAP_ACT_GIT_AMEND:
        if (!ide->git) {
            wsap_ide_show_toast(ide, "No Git repository open", NULL);
        } else if (ide->git_commit_msg[0]) {
            char hash[41] = { 0 };
            wsap_git_err err = wsap_git_commit(ide->git, ide->git_commit_msg, true, hash);
            if (err == WSAP_GIT_OK) {
                ide->git_commit_msg[0] = '\0';
                wsap_ide_show_toast(ide, "Amended commit", NULL);
                git_after_change(ide);
            } else {
                git_toast_err(ide, "Amend failed", err);
            }
        } else {
            wsap_modals_open_prompt(ide, WSAP_PROMPT_GIT_COMMIT, "Amend Commit Message", "");
        }
        return true;
    case WSAP_ACT_GIT_COMMIT:
        if (!ide->git) {
            wsap_ide_show_toast(ide, "No Git repository open", NULL);
        } else if (ide->git_commit_msg[0]) {
            char hash[41] = { 0 };
            wsap_git_err err = wsap_git_commit(ide->git, ide->git_commit_msg, false, hash);
            if (err == WSAP_GIT_OK) {
                ide->git_commit_msg[0] = '\0';
                wsap_ide_show_toast(ide, "Created commit", NULL);
                git_after_change(ide);
            } else {
                git_toast_err(ide, "Commit failed", err);
            }
        } else {
            wsap_modals_open_prompt(ide, WSAP_PROMPT_GIT_COMMIT, "Commit Message", "");
        }
        return true;
    case WSAP_ACT_GIT_CANCEL:
        if (ide->modal_kind != WSAP_MODAL_NONE) {
            wsap_modals_close(ide);
        }
        ide->git_commit_msg[0] = '\0';
        ide->focus_part = WSAP_FOCUS_EDITOR;
        return true;
    case WSAP_ACT_GIT_EXPAND_COMMIT_EDITOR:
    case WSAP_ACT_GIT_TOGGLE_FILL_COMMIT_EDITOR:
        ide->git_commit_expanded = !ide->git_commit_expanded;
        focus_tool(ide, WSAP_PANEL_GIT);
        return true;
    case WSAP_ACT_GIT_BLAME:
        git_show_blame(ide);
        return true;
    case WSAP_ACT_GIT_DIFF:
    case WSAP_ACT_GIT_REVIEW_DIFF: {
        char rel[1024];
        if (git_target_rel_path(ide, rel, sizeof(rel), NULL)) {
            wsap_ide_open_git_diff(ide, rel, false);
        } else {
            wsap_ide_show_toast(ide, "No Git diff target", NULL);
        }
        return true;
    }
    case WSAP_ACT_GIT_STAGE_ALL:
        if (!ide->git) {
            wsap_ide_show_toast(ide, "No Git repository open", NULL);
        } else {
            wsap_git_err err = wsap_git_stage_all(ide->git);
            if (err == WSAP_GIT_OK) {
                wsap_ide_show_toast(ide, "Staged all changes", NULL);
                git_after_change(ide);
            } else {
                git_toast_err(ide, "Stage all failed", err);
            }
        }
        return true;
    case WSAP_ACT_GIT_UNSTAGE_ALL:
        if (!ide->git) {
            wsap_ide_show_toast(ide, "No Git repository open", NULL);
        } else {
            wsap_git_err err = wsap_git_unstage_all(ide->git);
            if (err == WSAP_GIT_OK) {
                wsap_ide_show_toast(ide, "Unstaged all changes", NULL);
                git_after_change(ide);
            } else {
                git_toast_err(ide, "Unstage all failed", err);
            }
        }
        return true;
    case WSAP_ACT_GIT_STAGE_FILE:
    case WSAP_ACT_GIT_STAGE_AND_NEXT: {
        char rel[1024];
        if (git_target_rel_path(ide, rel, sizeof(rel), NULL)) {
            wsap_git_err err = wsap_git_stage_file(ide->git, rel);
            if (err == WSAP_GIT_OK) {
                if (id == WSAP_ACT_GIT_STAGE_AND_NEXT) ide->git_selected++;
                git_after_change(ide);
            } else {
                git_toast_err(ide, "Stage file failed", err);
            }
        } else {
            wsap_ide_show_toast(ide, "No file to stage", NULL);
        }
        return true;
    }
    case WSAP_ACT_GIT_UNSTAGE_FILE:
    case WSAP_ACT_GIT_UNSTAGE_AND_NEXT: {
        char rel[1024];
        if (git_target_rel_path(ide, rel, sizeof(rel), NULL)) {
            wsap_git_err err = wsap_git_unstage_file(ide->git, rel);
            if (err == WSAP_GIT_OK) {
                if (id == WSAP_ACT_GIT_UNSTAGE_AND_NEXT) ide->git_selected++;
                git_after_change(ide);
            } else {
                git_toast_err(ide, "Unstage file failed", err);
            }
        } else {
            wsap_ide_show_toast(ide, "No file to unstage", NULL);
        }
        return true;
    }
    case WSAP_ACT_GIT_TOGGLE_STAGED: {
        char rel[1024];
        uint32_t flags = 0u;
        if (git_target_rel_path(ide, rel, sizeof(rel), &flags)) {
            wsap_git_err err = (flags & WSAP_GIT_STATUS_STAGED) && !(flags & WSAP_GIT_STATUS_UNSTAGED)
                ? wsap_git_unstage_file(ide->git, rel)
                : wsap_git_stage_file(ide->git, rel);
            if (err == WSAP_GIT_OK) git_after_change(ide);
            else git_toast_err(ide, "Toggle staged failed", err);
        } else {
            wsap_ide_show_toast(ide, "No Git file selected", NULL);
        }
        return true;
    }
    case WSAP_ACT_GIT_STAGE_RANGE: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        char rel[1024];
        if (ev && ev->doc && git_target_rel_path(ide, rel, sizeof(rel), NULL)) {
            const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
            uint32_t sl = 0u, el = 0u;
            editor_text_locate(editor_document_text(ev->doc), wsap_cursor_start(*pc), &sl, NULL);
            editor_text_locate(editor_document_text(ev->doc), wsap_cursor_end(*pc), &el, NULL);
            wsap_git_err err = wsap_git_stage_range(ide->git, rel, sl + 1u, el + 1u);
            if (err == WSAP_GIT_OK) {
                wsap_ide_show_toast(ide, "Staged selected range", NULL);
                git_after_change(ide);
            } else {
                git_toast_err(ide, "Stage range failed", err);
            }
        } else {
            wsap_ide_show_toast(ide, "No Git buffer to stage range from", NULL);
        }
        return true;
    }
    case WSAP_ACT_GIT_RESTORE:
    case WSAP_ACT_GIT_RESTORE_FILE:
    case WSAP_ACT_GIT_RESTORE_AND_NEXT: {
        char rel[1024];
        if (git_target_rel_path(ide, rel, sizeof(rel), NULL)) {
            wsap_git_err err = wsap_git_restore_file(ide->git, rel);
            if (err == WSAP_GIT_OK) {
                if (id == WSAP_ACT_GIT_RESTORE_AND_NEXT) ide->git_selected++;
                git_after_change(ide);
            } else {
                git_toast_err(ide, "Restore failed", err);
            }
        } else {
            wsap_ide_show_toast(ide, "No Git file to restore", NULL);
        }
        return true;
    }
    case WSAP_ACT_GIT_RESTORE_TRACKED_FILES:
        if (!ide->git) {
            wsap_ide_show_toast(ide, "No Git repository open", NULL);
        } else {
            wsap_git_err err = wsap_git_restore_tracked(ide->git);
            if (err == WSAP_GIT_OK) {
                wsap_ide_show_toast(ide, "Restored tracked files", NULL);
                git_after_change(ide);
            } else {
                git_toast_err(ide, "Restore tracked failed", err);
            }
        }
        return true;
    case WSAP_ACT_GIT_TRASH_UNTRACKED_FILES:
        if (!ide->git) {
            wsap_ide_show_toast(ide, "No Git repository open", NULL);
        } else {
            wsap_git_err err = wsap_git_trash_untracked(ide->git);
            if (err == WSAP_GIT_OK) {
                wsap_ide_show_toast(ide, "Removed untracked files", NULL);
                git_after_change(ide);
            } else {
                git_toast_err(ide, "Trash untracked failed", err);
            }
        }
        return true;
    case WSAP_ACT_GIT_OPEN_MODIFIED_FILES:
        if (!ide->git) {
            wsap_ide_show_toast(ide, "No Git repository open", NULL);
        } else {
            wsap_git_status_entry *entries = NULL;
            size_t count = 0u;
            if (wsap_git_status(ide->git, &entries, &count) == WSAP_GIT_OK) {
                const char *wd = wsap_git_workdir(ide->git);
                size_t opened = 0u;
                for (size_t i = 0u; i < count && opened < 16u; i++) {
                    if (!entries[i].path || !wd) continue;
                    char full[1024];
                    snprintf(full, sizeof(full), "%s/%s", wd, entries[i].path);
                    wsap_ide_open_file(ide, full, 0u, 0u);
                    opened++;
                }
                wsap_git_status_free(entries, count);
            }
        }
        return true;
    case WSAP_ACT_GIT_FETCH:
        git_run_sync(ide, WSAP_GIT_ASYNC_FETCH);
        return true;
    case WSAP_ACT_GIT_PULL:
        git_run_sync(ide, WSAP_GIT_ASYNC_PULL);
        return true;
    case WSAP_ACT_GIT_PULL_REBASE:
        git_run_sync(ide, WSAP_GIT_ASYNC_PULL_REBASE);
        return true;
    case WSAP_ACT_GIT_PUSH:
        git_run_sync(ide, WSAP_GIT_ASYNC_PUSH);
        return true;
    case WSAP_ACT_GIT_FORCE_PUSH:
        git_run_sync(ide, WSAP_GIT_ASYNC_FORCE_PUSH);
        return true;
    case WSAP_ACT_GIT_APPLY_CURRENT_STASH:
        if (ide->git) {
            size_t idx = 0u;
            if (!resolve_stash_index(ide, &idx)) {
                return true;
            }
            wsap_git_err err = wsap_git_stash_apply(ide->git, idx);
            if (err == WSAP_GIT_OK) git_after_change(ide);
            else git_toast_err(ide, "Apply stash failed", err);
        }
        return true;
    case WSAP_ACT_GIT_POP_CURRENT_STASH:
        if (ide->git) {
            size_t idx = 0u;
            if (!resolve_stash_index(ide, &idx)) {
                return true;
            }
            bool reopen = ide->modal_kind == WSAP_MODAL_STASHES;
            wsap_git_err err = wsap_git_stash_pop(ide->git, idx);
            if (err == WSAP_GIT_OK) {
                git_after_change(ide);
                if (reopen) wsap_modals_open(ide, WSAP_MODAL_STASHES);
            } else {
                git_toast_err(ide, "Pop stash failed", err);
            }
        }
        return true;
    case WSAP_ACT_GIT_DROP_CURRENT_STASH:
        if (ide->git) {
            size_t idx = 0u;
            if (!resolve_stash_index(ide, &idx)) {
                return true;
            }
            bool reopen = ide->modal_kind == WSAP_MODAL_STASHES;
            wsap_git_err err = wsap_git_stash_drop(ide->git, idx);
            if (err == WSAP_GIT_OK) {
                git_after_change(ide);
                if (reopen) wsap_modals_open(ide, WSAP_MODAL_STASHES);
            } else {
                git_toast_err(ide, "Drop stash failed", err);
            }
        }
        return true;
    case WSAP_ACT_GIT_WORKTREE:
        wsap_modals_open(ide, WSAP_MODAL_WORKTREES);
        return true;

    /* --- Git graph & git panel --- */
    case WSAP_ACT_GIT_GRAPH_FOCUS_NEXT_TAB_STOP: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab && tab->graph_view && tab->graph_view->commit_count > 0u) {
            tab->graph_view->selected = (tab->graph_view->selected + 1u) % tab->graph_view->commit_count;
            invalidate_widget(&tab->graph_view->widget);
        }
        return true;
    }
    case WSAP_ACT_GIT_GRAPH_FOCUS_PREVIOUS_TAB_STOP: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab && tab->graph_view && tab->graph_view->commit_count > 0u) {
            tab->graph_view->selected =
                (tab->graph_view->selected + tab->graph_view->commit_count - 1u) %
                tab->graph_view->commit_count;
            invalidate_widget(&tab->graph_view->widget);
        }
        return true;
    }
    case WSAP_ACT_GIT_PANEL_ACTIVATE_CHANGES_TAB:
        ide->git_tab = 0;
        wsap_panels_rebuild_for(ide, WSAP_PANEL_GIT);
        return true;
    case WSAP_ACT_GIT_PANEL_ACTIVATE_HISTORY_TAB:
        ide->git_tab = 1;
        wsap_panels_rebuild_for(ide, WSAP_PANEL_GIT);
        wsap_ide_open_git_graph(ide);
        return true;
    case WSAP_ACT_GIT_PANEL_COLLAPSE_SELECTED_ENTRY:
        wsap_panels_git_set_selected_expanded(ide, false);
        return true;
    case WSAP_ACT_GIT_PANEL_EXPAND_SELECTED_ENTRY:
        wsap_panels_git_set_selected_expanded(ide, true);
        return true;
    case WSAP_ACT_GIT_PANEL_FIRST_ENTRY:
        ide->git_selected = 0u;
        wsap_panels_rebuild_for(ide, WSAP_PANEL_GIT);
        return true;
    case WSAP_ACT_GIT_PANEL_LAST_ENTRY:
        if (ide->git) {
            wsap_git_status_entry *entries = NULL;
            size_t count = 0u;
            if (wsap_git_status(ide->git, &entries, &count) == WSAP_GIT_OK && count > 0u) {
                ide->git_selected = count - 1u;
            }
            wsap_git_status_free(entries, count);
        }
        wsap_panels_rebuild_for(ide, WSAP_PANEL_GIT);
        return true;
    case WSAP_ACT_GIT_PANEL_NEXT_ENTRY:
        ide->git_selected++;
        wsap_panels_rebuild_for(ide, WSAP_PANEL_GIT);
        return true;
    case WSAP_ACT_GIT_PANEL_PREVIOUS_ENTRY:
        if (ide->git_selected > 0u) ide->git_selected--;
        wsap_panels_rebuild_for(ide, WSAP_PANEL_GIT);
        return true;
    case WSAP_ACT_GIT_PANEL_FOCUS_CHANGES:
        ide->git_tab = 0;
        focus_tool(ide, WSAP_PANEL_GIT);
        return true;
    case WSAP_ACT_GIT_PANEL_FOCUS_EDITOR:
        focus_workspace_editor(ide);
        return true;
    case WSAP_ACT_GIT_PANEL_TOGGLE_FOCUS:
        toggle_tool(ide, WSAP_PANEL_GIT, WSAP_FOCUS_GIT_PANEL);
        return true;
    case WSAP_ACT_GIT_PICKER_ACTIVATE_BRANCHES_TAB:
        ide->git_picker_tab = 0;
        wsap_modals_open(ide, WSAP_MODAL_BRANCHES);
        return true;
    case WSAP_ACT_GIT_PICKER_ACTIVATE_STASH_TAB:
        ide->git_picker_tab = 1;
        wsap_modals_open(ide, WSAP_MODAL_STASHES);
        return true;

    /* --- Image viewer --- */
    case WSAP_ACT_IMAGE_VIEWER_FIT_TO_VIEW: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab && tab->img_view) {
            wui_tk_rect2i canvas = wsap_img_view_canvas_px(tab->img_view);
            uint32_t vw = canvas.width > 0 ? (uint32_t)canvas.width : 1024u;
            uint32_t vh = canvas.height > 0 ? (uint32_t)canvas.height : 768u;
            uint32_t iw = tab->img_view->image.width > 0 ? tab->img_view->image.width : (uint32_t)tab->img_view->svg_info.width;
            uint32_t ih = tab->img_view->image.height > 0 ? tab->img_view->image.height : (uint32_t)tab->img_view->svg_info.height;
            wsap_image_view_fit_to_view(&tab->img_view->view_state, iw, ih, vw, vh);
            tab->img_view->pan_x = 0;
            tab->img_view->pan_y = 0;
            invalidate_widget(&tab->img_view->widget);
        }
        return true;
    }
    case WSAP_ACT_IMAGE_VIEWER_RESET_ZOOM: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab && tab->img_view) {
            wsap_image_view_reset_zoom(&tab->img_view->view_state);
            tab->img_view->pan_x = 0;
            tab->img_view->pan_y = 0;
            invalidate_widget(&tab->img_view->widget);
        }
        return true;
    }
    case WSAP_ACT_IMAGE_VIEWER_ZOOM_IN: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab && tab->img_view) {
            wsap_image_view_zoom_in(&tab->img_view->view_state);
            invalidate_widget(&tab->img_view->widget);
        }
        return true;
    }
    case WSAP_ACT_IMAGE_VIEWER_ZOOM_OUT: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab && tab->img_view) {
            wsap_image_view_zoom_out(&tab->img_view->view_state);
            invalidate_widget(&tab->img_view->widget);
        }
        return true;
    }
    case WSAP_ACT_IMAGE_VIEWER_ZOOM_TO_ACTUAL_SIZE: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab && tab->img_view) {
            wsap_image_view_actual_size(&tab->img_view->view_state);
            invalidate_widget(&tab->img_view->widget);
        }
        return true;
    }

    /* --- Keymap editor & keystroke input --- */
    case WSAP_ACT_KEYMAP_EDITOR_COPY_ACTION: {
        const wsap_keybinding *kb = wsap_keymap_get(ide->keymap, ide->keymap_selected);
        if (kb && kb->action_name) {
            copy_text_to_clipboard(ide, kb->action_name);
            wsap_ide_show_toast(ide, kb->action_name, NULL);
        }
        return true;
    }
    case WSAP_ACT_KEYMAP_EDITOR_COPY_CONTEXT: {
        const wsap_keybinding *kb = wsap_keymap_get(ide->keymap, ide->keymap_selected);
        if (kb && kb->context) {
            copy_text_to_clipboard(ide, kb->context);
            wsap_ide_show_toast(ide, kb->context, NULL);
        }
        return true;
    }
    case WSAP_ACT_KEYMAP_EDITOR_CREATE_BINDING:
    case WSAP_ACT_KEYMAP_EDITOR_OPEN_CREATE_KEYBINDING_MODAL:
        wsap_modals_open_prompt(ide, WSAP_PROMPT_KEYBINDING_FILTER, "Create Keybinding", "");
        return true;
    case WSAP_ACT_KEYMAP_EDITOR_EDIT_BINDING:
        wsap_modals_open(ide, WSAP_MODAL_KEYSTROKE);
        return true;
    case WSAP_ACT_KEYMAP_EDITOR_SHOW_MATCHING_KEYBINDS:
        wsap_modals_open_prompt(ide, WSAP_PROMPT_KEYBINDING_FILTER, "Filter Keybindings",
                                ide->keymap_filter_query);
        return true;
    case WSAP_ACT_KEYMAP_EDITOR_TOGGLE_CONFLICT_FILTER:
        ide->keymap_conflict_filter = !ide->keymap_conflict_filter;
        wsap_ide_show_toast(ide, ide->keymap_conflict_filter ? "Showing conflicting bindings" : "Showing all bindings", NULL);
        return true;
    case WSAP_ACT_KEYMAP_EDITOR_TOGGLE_KEYSTROKE_SEARCH:
        ide->keymap_keystroke_search = !ide->keymap_keystroke_search;
        wsap_ide_show_toast(ide, ide->keymap_keystroke_search ? "Keystroke search enabled" : "Text search enabled", NULL);
        return true;
    case WSAP_ACT_KEYSTROKE_INPUT_CLEAR_KEYSTROKES:
        ide->keystroke_rec[0] = '\0';
        return true;
    case WSAP_ACT_KEYSTROKE_INPUT_START_RECORDING:
        ide->keystroke_recording = true;
        wsap_ide_show_toast(ide, "Recording keystroke...", NULL);
        return true;
    case WSAP_ACT_KEYSTROKE_INPUT_STOP_RECORDING:
        ide->keystroke_recording = false;
        return true;

    /* --- Markdown preview --- */
    case WSAP_ACT_MARKDOWN_OPEN_PREVIEW: {
        const char *path = active_file_path(ide);
        wsap_ide_open_special_tab(ide, WSAP_ITEM_MARKDOWN,
                                  path ? basename_of_path(path) : "Markdown Preview", path);
        return true;
    }
    case WSAP_ACT_MARKDOWN_OPEN_PREVIEW_TO_THE_SIDE: {
        const char *path = active_file_path(ide);
        wsap_ide_split_pane(ide, WSAP_SPLIT_HORIZONTAL, false);
        wsap_ide_open_special_tab(ide, WSAP_ITEM_MARKDOWN,
                                  path ? basename_of_path(path) : "Markdown Preview", path);
        return true;
    }
    case WSAP_ACT_MARKDOWN_CLOSE_AND_RETURN_TO_EDITOR: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab && tab->kind == WSAP_ITEM_MARKDOWN && ide->active_pane) {
            wsap_ide_close_tab(ide, ide->active_pane, ide->active_pane->active_index, false);
        }
        ide->focus_part = WSAP_FOCUS_EDITOR;
        return true;
    }
    case WSAP_ACT_MARKDOWN_COPY: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev) {
            char *sel = wsap_editor_view_copy_selection(ev);
            if (sel) {
                copy_text_to_clipboard(ide, sel);
                free(sel);
            }
        }
        return true;
    }
    case WSAP_ACT_MARKDOWN_SCROLL_DOWN:
    case WSAP_ACT_MARKDOWN_SCROLL_DOWN_BY_ITEM: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab && tab->md_view) wsap_md_view_scroll(tab->md_view, 48);
        return true;
    }
    case WSAP_ACT_MARKDOWN_SCROLL_UP:
    case WSAP_ACT_MARKDOWN_SCROLL_UP_BY_ITEM: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab && tab->md_view) wsap_md_view_scroll(tab->md_view, -48);
        return true;
    }
    case WSAP_ACT_MARKDOWN_SCROLL_PAGE_DOWN: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab && tab->md_view) wsap_md_view_scroll(tab->md_view, 320);
        return true;
    }
    case WSAP_ACT_MARKDOWN_SCROLL_PAGE_UP: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab && tab->md_view) wsap_md_view_scroll(tab->md_view, -320);
        return true;
    }
    case WSAP_ACT_MARKDOWN_SCROLL_TO_BOTTOM: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab && tab->md_view) wsap_md_view_scroll_edge(tab->md_view, true);
        return true;
    }
    case WSAP_ACT_MARKDOWN_SCROLL_TO_TOP: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab && tab->md_view) wsap_md_view_scroll_edge(tab->md_view, false);
        return true;
    }

    /* --- Menu & picker navigation --- */
    case WSAP_ACT_MENU_CANCEL:
        wsap_modals_close(ide);
        return true;
    case WSAP_ACT_MENU_CONFIRM:
        wsap_modals_confirm(ide, false);
        return true;
    case WSAP_ACT_MENU_SECONDARY_CONFIRM:
        wsap_modals_confirm(ide, true);
        return true;
    case WSAP_ACT_MENU_RESTART:
        ide->modal_query[0] = '\0';
        if (ide->modal_input) wui_tk_input_set_text(ide->modal_input, "");
        wsap_modals_refresh(ide);
        return true;
    case WSAP_ACT_MENU_SELECT_FIRST:
        wsap_modals_move_selection(ide, 0, -1);
        return true;
    case WSAP_ACT_MENU_SELECT_LAST:
        wsap_modals_move_selection(ide, 0, 1);
        return true;
    case WSAP_ACT_MENU_SELECT_NEXT:
    case WSAP_ACT_MENU_SELECT_CHILD:
        wsap_modals_move_selection(ide, 1, 0);
        return true;
    case WSAP_ACT_MENU_SELECT_PREVIOUS:
    case WSAP_ACT_MENU_SELECT_PARENT:
        wsap_modals_move_selection(ide, -1, 0);
        return true;
    case WSAP_ACT_PICKER_CONFIRM_COMPLETION:
    case WSAP_ACT_PICKER_CONFIRM_INPUT:
        wsap_modals_confirm(ide, arg_bool(arg_json, "secondary", false));
        return true;

    /* --- Multi-workspace sidebar --- */
    case WSAP_ACT_MULTI_WORKSPACE_FOCUS_WORKSPACE_SIDEBAR:
        ide->workspace_sidebar_open = true;
        focus_tool(ide, WSAP_PANEL_ROOTS);
        return true;
    case WSAP_ACT_MULTI_WORKSPACE_TOGGLE_WORKSPACE_SIDEBAR:
        ide->workspace_sidebar_open = !ide->workspace_sidebar_open;
        toggle_tool(ide, WSAP_PANEL_ROOTS, WSAP_FOCUS_PROJECT_PANEL);
        return true;

    /* --- New process modal --- */
    case WSAP_ACT_NEW_PROCESS_MODAL_ACTIVATE_LAUNCH_TAB:
        ide->new_process_tab = 0;
        wsap_modals_open(ide, WSAP_MODAL_NEW_PROCESS);
        return true;
    case WSAP_ACT_NEW_PROCESS_MODAL_ACTIVATE_ATTACH_TAB:
        ide->new_process_tab = 1;
        wsap_modals_open(ide, WSAP_MODAL_NEW_PROCESS);
        return true;
    case WSAP_ACT_NEW_PROCESS_MODAL_ACTIVATE_DEBUG_TAB:
        ide->new_process_tab = 2;
        wsap_modals_open(ide, WSAP_MODAL_NEW_PROCESS);
        return true;
    case WSAP_ACT_NEW_PROCESS_MODAL_ACTIVATE_TASK_TAB:
        ide->new_process_tab = 3;
        wsap_modals_open(ide, WSAP_MODAL_NEW_PROCESS);
        return true;

    /* --- Notebooks --- */
    case WSAP_ACT_NOTEBOOK_ADD_CODE_BLOCK: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab && tab->nb_view) {
            wsap_notebook_add_cell(&tab->nb_view->nb, WSAP_CELL_CODE,
                                   tab->nb_view->nb.active_cell + 1u, "");
            invalidate_widget(&tab->nb_view->widget);
        }
        return true;
    }
    case WSAP_ACT_NOTEBOOK_ADD_MARKDOWN_BLOCK: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab && tab->nb_view) {
            wsap_notebook_add_cell(&tab->nb_view->nb, WSAP_CELL_MARKDOWN,
                                   tab->nb_view->nb.active_cell + 1u, "");
            invalidate_widget(&tab->nb_view->widget);
        }
        return true;
    }
    case WSAP_ACT_NOTEBOOK_DELETE_CELL: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab && tab->nb_view) {
            wsap_notebook_delete_cell(&tab->nb_view->nb, tab->nb_view->nb.active_cell);
            invalidate_widget(&tab->nb_view->widget);
        }
        return true;
    }
    case WSAP_ACT_NOTEBOOK_ENTER_COMMAND_MODE: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab && tab->nb_view) {
            wsap_notebook_set_command_mode(&tab->nb_view->nb, true);
            invalidate_widget(&tab->nb_view->widget);
        }
        return true;
    }
    case WSAP_ACT_NOTEBOOK_ENTER_EDIT_MODE: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab && tab->nb_view) {
            wsap_notebook_set_command_mode(&tab->nb_view->nb, false);
            invalidate_widget(&tab->nb_view->widget);
        }
        return true;
    }
    case WSAP_ACT_NOTEBOOK_INTERRUPT_KERNEL: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab && tab->nb_view) {
            if (wsap_notebook_kernel_interrupt(&tab->nb_view->nb)) {
                wsap_ide_show_toast(ide, "Interrupted notebook kernel", NULL);
            } else {
                wsap_ide_show_toast(ide, "Notebook kernel is not running", NULL);
            }
            invalidate_widget(&tab->nb_view->widget);
        } else {
            wsap_ide_show_toast(ide, "No active notebook", NULL);
        }
        return true;
    }
    case WSAP_ACT_NOTEBOOK_MOVE_CELL_DOWN: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab && tab->nb_view) {
            wsap_notebook_move_cell_down(&tab->nb_view->nb, tab->nb_view->nb.active_cell);
            invalidate_widget(&tab->nb_view->widget);
        }
        return true;
    }
    case WSAP_ACT_NOTEBOOK_MOVE_CELL_UP: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab && tab->nb_view) {
            wsap_notebook_move_cell_up(&tab->nb_view->nb, tab->nb_view->nb.active_cell);
            invalidate_widget(&tab->nb_view->widget);
        }
        return true;
    }
    case WSAP_ACT_NOTEBOOK_RESTART_KERNEL: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab && tab->nb_view) {
            bool ok = wsap_notebook_kernel_restart(&tab->nb_view->nb);
            wsap_notebook_clear_outputs(&tab->nb_view->nb);
            tab->nb_view->nb.next_exec_count = 1;
            invalidate_widget(&tab->nb_view->widget);
            wsap_ide_show_toast(ide, ok ? "Notebook kernel restarted" : "Notebook kernel state cleared", NULL);
        }
        return true;
    }
    case WSAP_ACT_NOTEBOOK_RUN:
        notebook_run_selected(ide, false, false);
        return true;
    case WSAP_ACT_NOTEBOOK_RUN_ALL:
        notebook_run_selected(ide, false, true);
        return true;
    case WSAP_ACT_NOTEBOOK_RUN_AND_ADVANCE:
        notebook_run_selected(ide, true, false);
        return true;

    /* --- Outline & outline panel --- */
    case WSAP_ACT_OUTLINE_TOGGLE:
        if (ide->modal_kind == WSAP_MODAL_OUTLINE) wsap_modals_close(ide);
        else wsap_modals_open(ide, WSAP_MODAL_OUTLINE);
        return true;
    case WSAP_ACT_OUTLINE_PANEL_COLLAPSE_SELECTED_ENTRY:
        wsap_panels_outline_set_selected_collapsed(ide, true);
        return true;
    case WSAP_ACT_OUTLINE_PANEL_EXPAND_SELECTED_ENTRY:
        wsap_panels_outline_set_selected_collapsed(ide, false);
        return true;
    case WSAP_ACT_OUTLINE_PANEL_COPY_PATH: {
        const char *path = active_file_path(ide);
        if (path) {
            copy_text_to_clipboard(ide, path);
            wsap_ide_show_toast(ide, path, NULL);
        }
        return true;
    }
    case WSAP_ACT_OUTLINE_PANEL_OPEN_SELECTED_ENTRY: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->syntax) {
            size_t total = wsap_syntax_symbols(ev->syntax, NULL, 0u);
            if (total > 0u) {
                struct wsap_symbol *syms = malloc(total * sizeof(*syms));
                if (syms) {
                    size_t n = wsap_syntax_symbols(ev->syntax, syms, total);
                    if (n > 0u) {
                        size_t idx = ide->outline_selected < n ? ide->outline_selected : 0u;
                        jump_editor_to_line(ide, ev, syms[idx].start_line);
                    }
                    free(syms);
                }
            }
        }
        return true;
    }
    case WSAP_ACT_OUTLINE_PANEL_REVEAL_IN_FILE_MANAGER: {
        const char *path = active_file_path(ide);
        if (path && !ide->headless) {
            wsap_project_reveal_in_file_manager(path);
        }
        return true;
    }
    case WSAP_ACT_OUTLINE_PANEL_TOGGLE_FOCUS:
        toggle_tool(ide, WSAP_PANEL_OUTLINE, WSAP_FOCUS_OUTLINE_PANEL);
        return true;

    /* --- Pane operations --- */
    case WSAP_ACT_PANE_ACTIVATE_ITEM:
        activate_focused_item(ide, (size_t)arg_int(arg_json, NULL, 0));
        return true;
    case WSAP_ACT_PANE_ACTIVATE_LAST_ITEM: {
        size_t count = wsap_focused_tab_count(ide);
        if (count) activate_focused_item(ide, count - 1);
        return true;
    }
    case WSAP_ACT_PANE_ACTIVATE_NEXT_ITEM:
    case WSAP_ACT_PANE_ACTIVATE_PREVIOUS_ITEM:
        cycle_focused_item(ide, id == WSAP_ACT_PANE_ACTIVATE_PREVIOUS_ITEM);
        return true;
    case WSAP_ACT_PANE_CLOSE_ACTIVE_ITEM:
    case WSAP_ACT_PANE_CLOSE_ALL_ITEMS:
    case WSAP_ACT_PANE_CLOSE_CLEAN_ITEMS:
    case WSAP_ACT_PANE_CLOSE_ITEMS_TO_THE_LEFT:
    case WSAP_ACT_PANE_CLOSE_ITEMS_TO_THE_RIGHT:
    case WSAP_ACT_PANE_CLOSE_OTHER_ITEMS:
        close_focused_items(ide, id, arg_bool(arg_json, "close_pinned", false));
        return true;
    case WSAP_ACT_PANE_GO_BACK:
        wsap_ide_nav_step(ide, -1);
        return true;
    case WSAP_ACT_PANE_GO_FORWARD:
        wsap_ide_nav_step(ide, 1);
        return true;
    case WSAP_ACT_PANE_REOPEN_CLOSED_ITEM:
        wsap_ide_reopen_closed_tab(ide);
        return true;
    case WSAP_ACT_PANE_REVEAL_IN_PROJECT_PANEL: {
        const char *path = active_file_path(ide);
        if (path && ide->project) {
            ptrdiff_t idx = wsap_project_find_entry(ide->project, path);
            if (idx >= 0) ide->project_selected = (size_t)idx;
        }
        focus_tool(ide, WSAP_PANEL_FILES);
        return true;
    }
    case WSAP_ACT_PANE_SPLIT_UP:
    case WSAP_ACT_PANE_SPLIT_DOWN:
    case WSAP_ACT_PANE_SPLIT_LEFT:
    case WSAP_ACT_PANE_SPLIT_RIGHT: {
        bool before = id == WSAP_ACT_PANE_SPLIT_UP || id == WSAP_ACT_PANE_SPLIT_LEFT;
        wsap_split_dir dir = id == WSAP_ACT_PANE_SPLIT_UP || id == WSAP_ACT_PANE_SPLIT_DOWN
            ? WSAP_SPLIT_VERTICAL : WSAP_SPLIT_HORIZONTAL;
        int dock = focused_dock(ide);
        if (dock < 0) wsap_ide_split_pane(ide, dir, before);
        else if (ide->dock_active_panel[dock] == WSAP_PANEL_TERMINAL)
            wsap_ide_split_dock_terminal_at(ide, ide->dock_term_active, dir, before);
        return true;
    }
    case WSAP_ACT_PANE_SWAP_ITEM_LEFT:
    case WSAP_ACT_PANE_SWAP_ITEM_RIGHT:
        swap_focused_item(ide, id == WSAP_ACT_PANE_SWAP_ITEM_LEFT);
        return true;
    case WSAP_ACT_PANE_TOGGLE_PIN_TAB: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab) {
            tab->pinned = !tab->pinned;
            wsap_ide_rebuild_panes(ide);
        }
        return true;
    }

    /* --- Project panel --- */
    case WSAP_ACT_PROJECT_PANEL_COLLAPSE_ALL_ENTRIES:
        if (ide->project) wsap_project_collapse_all(ide->project);
        wsap_panels_rebuild_for(ide, WSAP_PANEL_FILES);
        return true;
    case WSAP_ACT_PROJECT_PANEL_COLLAPSE_SELECTED_ENTRY:
        if (ide->project) wsap_project_set_expanded(ide->project, ide->project_selected, false);
        wsap_panels_rebuild_for(ide, WSAP_PANEL_FILES);
        return true;
    case WSAP_ACT_PROJECT_PANEL_EXPAND_ALL_ENTRIES:
        if (ide->project) wsap_project_expand_all(ide->project);
        wsap_panels_rebuild_for(ide, WSAP_PANEL_FILES);
        return true;
    case WSAP_ACT_PROJECT_PANEL_EXPAND_SELECTED_ENTRY:
        if (ide->project) wsap_project_set_expanded(ide->project, ide->project_selected, true);
        wsap_panels_rebuild_for(ide, WSAP_PANEL_FILES);
        return true;
    case WSAP_ACT_PROJECT_PANEL_NEW_FILE: {
        char dir[1024];
        selected_project_dir(ide, dir, sizeof(dir));
        char seed[1030];
        snprintf(seed, sizeof(seed), "%s%s", dir, dir[0] ? "/" : "");
        wsap_modals_open_prompt(ide, WSAP_PROMPT_NEW_FILE, "New File", seed);
        return true;
    }
    case WSAP_ACT_PROJECT_PANEL_NEW_DIRECTORY: {
        char dir[1024];
        selected_project_dir(ide, dir, sizeof(dir));
        char seed[1030];
        snprintf(seed, sizeof(seed), "%s%s", dir, dir[0] ? "/" : "");
        wsap_modals_open_prompt(ide, WSAP_PROMPT_NEW_DIR, "New Directory", seed);
        return true;
    }
    case WSAP_ACT_PROJECT_PANEL_RENAME: {
        const wsap_project_entry *ent = wsap_project_entry_get(ide->project, ide->project_selected);
        wsap_modals_open_prompt(ide, WSAP_PROMPT_RENAME_FILE, "Rename",
                                ent && ent->path ? ent->path : "");
        return true;
    }
    case WSAP_ACT_PROJECT_PANEL_DUPLICATE: {
        const wsap_project_entry *ent = wsap_project_entry_get(ide->project, ide->project_selected);
        if (ent && ent->path) {
            char *dst = NULL;
            if (wsap_project_duplicate(ide->project, ent->path, &dst)) {
                wsap_panels_rebuild_for(ide, WSAP_PANEL_FILES);
                wsap_ide_show_toast(ide, dst ? dst : "Duplicated entry", NULL);
                free(dst);
            }
        }
        return true;
    }
    case WSAP_ACT_PROJECT_PANEL_CUT: {
        const wsap_project_entry *ent = wsap_project_entry_get(ide->project, ide->project_selected);
        if (ent && ent->path && wsap_project_clipboard_cut(ide->project, ent->path)) {
            wsap_ide_show_toast(ide, "Cut entry", NULL);
        }
        return true;
    }
    case WSAP_ACT_PROJECT_PANEL_COPY: {
        const wsap_project_entry *ent = wsap_project_entry_get(ide->project, ide->project_selected);
        if (ent && ent->path && wsap_project_clipboard_copy(ide->project, ent->path)) {
            wsap_ide_show_toast(ide, "Copied entry", NULL);
        }
        return true;
    }
    case WSAP_ACT_PROJECT_PANEL_COPY_PATH: {
        const wsap_project_entry *ent = wsap_project_entry_get(ide->project, ide->project_selected);
        if (ent && ent->path) {
            copy_text_to_clipboard(ide, ent->path);
            wsap_ide_show_toast(ide, ent->path, NULL);
        }
        return true;
    }
    case WSAP_ACT_PROJECT_PANEL_PASTE: {
        char dir[1024];
        selected_project_dir(ide, dir, sizeof(dir));
        char *dst = NULL;
        if (dir[0] && wsap_project_clipboard_paste(ide->project, dir, &dst)) {
            wsap_panels_rebuild_for(ide, WSAP_PANEL_FILES);
            free(dst);
        }
        return true;
    }
    case WSAP_ACT_PROJECT_PANEL_UNDO:
        if (ide->project && wsap_project_undo(ide->project)) {
            wsap_panels_rebuild_for(ide, WSAP_PANEL_FILES);
        }
        return true;
    case WSAP_ACT_PROJECT_PANEL_REDO:
        if (ide->project && wsap_project_redo(ide->project)) {
            wsap_panels_rebuild_for(ide, WSAP_PANEL_FILES);
        }
        return true;
    case WSAP_ACT_PROJECT_PANEL_DELETE: {
        const wsap_project_entry *ent = wsap_project_entry_get(ide->project, ide->project_selected);
        if (ent && ent->path && !ide->headless) {
            wsap_project_delete_permanent(ide->project, ent->path);
            wsap_panels_rebuild_for(ide, WSAP_PANEL_FILES);
        }
        return true;
    }
    case WSAP_ACT_PROJECT_PANEL_TRASH: {
        const wsap_project_entry *ent = wsap_project_entry_get(ide->project, ide->project_selected);
        if (ent && ent->path && !ide->headless) {
            wsap_project_trash(ide->project, ent->path);
            wsap_panels_rebuild_for(ide, WSAP_PANEL_FILES);
        }
        return true;
    }
    case WSAP_ACT_PROJECT_PANEL_COMPARE_MARKED_FILES: {
        const char *a = NULL, *b = NULL;
        if (ide->project && wsap_project_get_compare_pair(ide->project, &a, &b)) {
            wsap_ide_open_file(ide, a, 0u, 0u);
            wsap_ide_split_pane(ide, WSAP_SPLIT_HORIZONTAL, false);
            wsap_ide_open_file(ide, b, 0u, 0u);
        } else {
            wsap_ide_show_toast(ide, "Mark exactly two files to compare", NULL);
        }
        return true;
    }
    case WSAP_ACT_PROJECT_PANEL_OPEN:
    case WSAP_ACT_PROJECT_PANEL_QUICK_LOOK: {
        const wsap_project_entry *ent = wsap_project_entry_get(ide->project, ide->project_selected);
        if (ent && ent->path) {
            if (ent->is_dir) {
                wsap_project_toggle_expanded(ide->project, ide->project_selected);
                wsap_panels_rebuild_for(ide, WSAP_PANEL_FILES);
            } else {
                wsap_ide_open_file(ide, ent->path, 0u, 0u);
            }
        }
        return true;
    }
    case WSAP_ACT_PROJECT_PANEL_OPEN_CONTEXT_MENU: {
        if (!ide->headless) {
            wsap_panels_open_project_context_menu(ide, (wui_tk_vec2i){ 60, 100 });
        }
        return true;
    }
    case WSAP_ACT_PROJECT_PANEL_OPEN_WITH_SYSTEM: {
        const wsap_project_entry *ent = wsap_project_entry_get(ide->project, ide->project_selected);
        if (ent && ent->path && !ide->headless) {
            wsap_project_open_with_system(ent->path);
        }
        return true;
    }
    case WSAP_ACT_PROJECT_PANEL_REVEAL_IN_FILE_MANAGER: {
        const wsap_project_entry *ent = wsap_project_entry_get(ide->project, ide->project_selected);
        if (ent && ent->path && !ide->headless) {
            wsap_project_reveal_in_file_manager(ent->path);
        }
        return true;
    }
    case WSAP_ACT_PROJECT_PANEL_TOGGLE_FOCUS:
        toggle_tool(ide, WSAP_PANEL_FILES, WSAP_FOCUS_PROJECT_PANEL);
        return true;

    /* --- Project search & symbols --- */
    case WSAP_ACT_PANE_DEPLOY_SEARCH:
    case WSAP_ACT_PROJECT_PANEL_NEW_SEARCH_IN_DIRECTORY:
    case WSAP_ACT_PROJECT_SEARCH_OPEN_TEXT_FINDER:
        focus_tool(ide, WSAP_PANEL_SEARCH);
        if (ide->dock_search_input) wui_tk_input_select_all(ide->dock_search_input);
        return true;
    case WSAP_ACT_PROJECT_SEARCH_SEARCH_IN_NEW:
        wsap_ide_open_new_file(ide);
        deploy_buffer_search(ide, false, false);
        return true;
    case WSAP_ACT_PROJECT_SEARCH_TOGGLE_ALL_SEARCH_RESULTS:
        ide->project_search_expand_all = !ide->project_search_expand_all;
        wsap_panels_rebuild_for(ide, WSAP_PANEL_SEARCH);
        return true;
    case WSAP_ACT_PROJECT_SEARCH_TOGGLE_FILTERS:
        ide->project_search_show_filters = !ide->project_search_show_filters;
        wsap_panels_rebuild_for(ide, WSAP_PANEL_SEARCH);
        return true;
    case WSAP_ACT_PROJECT_SEARCH_TOGGLE_FOCUS:
        toggle_tool(ide, WSAP_PANEL_SEARCH, WSAP_FOCUS_SEARCH_PANEL);
        return true;
    case WSAP_ACT_PROJECT_SYMBOLS_TOGGLE:
        if (ide->modal_kind == WSAP_MODAL_PROJECT_SYMBOLS) wsap_modals_close(ide);
        else wsap_modals_open(ide, WSAP_MODAL_PROJECT_SYMBOLS);
        return true;
    case WSAP_ACT_PROJECTS_OPEN_RECENT:
        wsap_modals_open(ide, WSAP_MODAL_RECENT_PROJECTS);
        return true;
    case WSAP_ACT_RECENT_PROJECTS_ADD_TO_WORKSPACE: {
        const wsap_picker_entry *entry = ide->modal_kind == WSAP_MODAL_RECENT_PROJECTS
            ? selected_visible_picker_entry(ide) : NULL;
        if (entry && entry->payload && entry->payload[0]) {
            wsap_ide_open_folder(ide, entry->payload);
        } else {
            wsap_modals_open(ide, WSAP_MODAL_RECENT_PROJECTS);
        }
        return true;
    }
    case WSAP_ACT_RECENT_PROJECTS_REMOVE_SELECTED:
        wsap_modals_remove_selected(ide);
        return true;
    case WSAP_ACT_RECENT_PROJECTS_TOGGLE_ACTIONS_MENU:
        wsap_modals_open(ide, WSAP_MODAL_RECENT_PROJECTS);
        return true;

    /* --- REPL --- */
    case WSAP_ACT_REPL_RUN:
    case WSAP_ACT_REPL_RUN_IN_PLACE: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev) {
            char *sel = wsap_editor_view_copy_selection(ev);
            struct wsap_term *term = wsap_ide_active_term(ide);
            if (sel && sel[0] && term && !ide->headless) {
                wsap_term_run_command(term, sel);
            } else {
                wsap_ide_show_toast(ide, "No active REPL selection or terminal", NULL);
            }
            free(sel);
        }
        return true;
    }

    /* --- Search --- */
    case WSAP_ACT_SEARCH_FOCUS_SEARCH:
        if (ide->focus_part == WSAP_FOCUS_SEARCH_PANEL && ide->dock_search_input) {
            wui_tk_widget_focus(wui_tk_input_widget(ide->dock_search_input));
        } else {
            deploy_buffer_search(ide, false, false);
        }
        return true;
    case WSAP_ACT_SEARCH_NEXT_HISTORY_QUERY: {
        const char *q = wsap_search_history_next(&ide->search_history);
        if (q) {
            wsap_ide_set_buffer_query(ide, q);
            if (ide->active_pane && ide->active_pane->search_input) {
                wui_tk_input_set_text(ide->active_pane->search_input, q);
            }
            wsap_ide_pane_update_search(ide, ide->active_pane);
        }
        return true;
    }
    case WSAP_ACT_SEARCH_PREVIOUS_HISTORY_QUERY: {
        const char *q = wsap_search_history_prev(&ide->search_history);
        if (q) {
            wsap_ide_set_buffer_query(ide, q);
            if (ide->active_pane && ide->active_pane->search_input) {
                wui_tk_input_set_text(ide->active_pane->search_input, q);
            }
            wsap_ide_pane_update_search(ide, ide->active_pane);
        }
        return true;
    }
    case WSAP_ACT_SEARCH_REPLACE_ALL:
        replace_buffer_matches(ide, true);
        return true;
    case WSAP_ACT_SEARCH_REPLACE_NEXT:
        replace_buffer_matches(ide, false);
        return true;
    case WSAP_ACT_SEARCH_SELECT_ALL_MATCHES: {
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->search_match_count > 0u) {
            wsap_cursors_snapshot_push(&ev->cursors);
            wsap_cursors_set(&ev->cursors, ev->search_matches[0].start,
                             ev->search_matches[0].end);
            for (size_t i = 1u; i < ev->search_match_count; i++) {
                struct wsap_cursor c = { ev->search_matches[i].start,
                                         ev->search_matches[i].end, 0u, false };
                wsap_cursors_add(&ev->cursors, c, ev->doc);
            }
            refresh_editor(ide, ev);
        }
        return true;
    }
    case WSAP_ACT_SEARCH_SELECT_NEXT_MATCH:
        wsap_ide_pane_search_step(ide, ide->active_pane, 1);
        return true;
    case WSAP_ACT_SEARCH_SELECT_PREVIOUS_MATCH:
        wsap_ide_pane_search_step(ide, ide->active_pane, -1);
        return true;
    case WSAP_ACT_SEARCH_TOGGLE_CASE_SENSITIVE:
        toggle_search_option(ide, &options->case_sensitive,
                             options->case_sensitive ? "Case sensitive: off" : "Case sensitive: on");
        return true;
    case WSAP_ACT_SEARCH_TOGGLE_INCLUDE_IGNORED:
        toggle_search_option(ide, &options->include_ignored,
                             options->include_ignored ? "Include ignored: off" : "Include ignored: on");
        return true;
    case WSAP_ACT_SEARCH_TOGGLE_REGEX:
        toggle_search_option(ide, &options->regex,
                             options->regex ? "Regex search: off" : "Regex search: on");
        return true;
    case WSAP_ACT_SEARCH_TOGGLE_REPLACE:
        if (ide->active_pane) {
            bool show_rep = !(ide->active_pane->buffer_search_open &&
                              ide->active_pane->buffer_replace_open);
            wsap_ide_pane_set_search_open(ide, ide->active_pane, true,
                                          show_rep, show_rep);
        }
        return true;
    case WSAP_ACT_SEARCH_TOGGLE_SELECTION:
        toggle_search_option(ide, &options->selection_only,
                             options->selection_only ? "Search selection: off" : "Search selection: on");
        return true;
    case WSAP_ACT_SEARCH_TOGGLE_WHOLE_WORD:
        toggle_search_option(ide, &options->whole_word,
                             options->whole_word ? "Whole word: off" : "Whole word: on");
        return true;

    /* --- Settings editor & profile selector --- */
    case WSAP_ACT_SETTINGS_EDITOR_COLLAPSE_NAV_ENTRY:
        wsap_panels_settings_set_nav_collapsed(ide, true);
        return true;
    case WSAP_ACT_SETTINGS_EDITOR_EXPAND_NAV_ENTRY:
        wsap_panels_settings_set_nav_collapsed(ide, false);
        return true;
    case WSAP_ACT_SETTINGS_EDITOR_FOCUS_FILE: {
        int64_t idx = arg_int(arg_json, NULL, 0);
        ide->settings_nav_index = idx > 0 ? (size_t)idx : 0u;
        settings_open_active_file(ide);
        return true;
    }
    case WSAP_ACT_SETTINGS_EDITOR_FOCUS_FIRST_NAV_ENTRY:
        ide->settings_nav_index = 0u;
        rebuild_open_settings_tabs(ide);
        return true;
    case WSAP_ACT_SETTINGS_EDITOR_FOCUS_LAST_NAV_ENTRY:
        ide->settings_nav_index = 4u;
        rebuild_open_settings_tabs(ide);
        return true;
    case WSAP_ACT_SETTINGS_EDITOR_FOCUS_NEXT_FILE:
    case WSAP_ACT_SETTINGS_EDITOR_FOCUS_NEXT_NAV_ENTRY:
    case WSAP_ACT_SETTINGS_EDITOR_FOCUS_NEXT_ROOT_NAV_ENTRY:
        ide->settings_nav_index = (ide->settings_nav_index + 1u) % 5u;
        rebuild_open_settings_tabs(ide);
        return true;
    case WSAP_ACT_SETTINGS_EDITOR_FOCUS_PREVIOUS_FILE:
    case WSAP_ACT_SETTINGS_EDITOR_FOCUS_PREVIOUS_NAV_ENTRY:
    case WSAP_ACT_SETTINGS_EDITOR_FOCUS_PREVIOUS_ROOT_NAV_ENTRY:
        ide->settings_nav_index = (ide->settings_nav_index + 4u) % 5u;
        rebuild_open_settings_tabs(ide);
        return true;
    case WSAP_ACT_SETTINGS_EDITOR_MINIMIZE: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab && tab->kind == WSAP_ITEM_SETTINGS && ide->active_pane) {
            wsap_ide_close_tab(ide, ide->active_pane, ide->active_pane->active_index, false);
        }
        return true;
    }
    case WSAP_ACT_SETTINGS_EDITOR_OPEN_CURRENT_FILE:
        settings_open_active_file(ide);
        return true;
    case WSAP_ACT_SETTINGS_EDITOR_TOGGLE_FOCUS_NAV:
        ide->settings_focus_nav = !ide->settings_focus_nav;
        rebuild_open_settings_tabs(ide);
        return true;
    case WSAP_ACT_SETTINGS_PROFILE_SELECTOR_TOGGLE:
        wsap_modals_open(ide, WSAP_MODAL_PROFILES);
        return true;

    /* --- Stash picker --- */
    case WSAP_ACT_STASH_PICKER_DROP_STASH_ITEM:
        if (ide->git) {
            size_t idx = 0u;
            if (!resolve_stash_index(ide, &idx)) {
                return true;
            }
            bool reopen = ide->modal_kind == WSAP_MODAL_STASHES;
            wsap_git_err err = wsap_git_stash_drop(ide->git, idx);
            if (err == WSAP_GIT_OK) {
                git_after_change(ide);
                if (reopen) wsap_modals_open(ide, WSAP_MODAL_STASHES);
            } else {
                git_toast_err(ide, "Drop stash failed", err);
            }
        }
        return true;
    case WSAP_ACT_STASH_PICKER_SHOW_STASH_ITEM:
        wsap_modals_open(ide, WSAP_MODAL_STASHES);
        return true;

    /* --- SVG preview --- */
    case WSAP_ACT_SVG_OPEN_PREVIEW: {
        const char *path = active_file_path(ide);
        wsap_ide_open_special_tab(ide, WSAP_ITEM_SVG,
                                  path ? basename_of_path(path) : "SVG Preview", path);
        return true;
    }
    case WSAP_ACT_SVG_OPEN_PREVIEW_TO_THE_SIDE: {
        const char *path = active_file_path(ide);
        wsap_ide_split_pane(ide, WSAP_SPLIT_HORIZONTAL, false);
        wsap_ide_open_special_tab(ide, WSAP_ITEM_SVG,
                                  path ? basename_of_path(path) : "SVG Preview", path);
        return true;
    }

    /* --- Tab switcher --- */
    case WSAP_ACT_TAB_SWITCHER_CLOSE_SELECTED_ITEM:
        wsap_modals_remove_selected(ide);
        return true;
    case WSAP_ACT_TAB_SWITCHER_TOGGLE:
        if (ide->modal_kind == WSAP_MODAL_TAB_SWITCHER) {
            wsap_modals_close(ide);
        } else {
            wsap_modals_open(ide, WSAP_MODAL_TAB_SWITCHER);
            if (arg_bool(arg_json, "select_last", false)) {
                wsap_modals_move_selection(ide, 0, 1);
            }
        }
        return true;

    /* --- Tabular data --- */
    case WSAP_ACT_TABULAR_DATA_CLEAR_SELECTION: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab && tab->table_view) {
            wsap_table_clear_selection(&tab->table_view->doc);
            invalidate_widget(&tab->table_view->widget);
        }
        return true;
    }
    case WSAP_ACT_TABULAR_DATA_EXTEND_SELECTION: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab && tab->table_view) {
            int64_t dr = 0, dc = 0;
            parse_table_move(arg_json, &dr, &dc);
            wsap_table_extend_selection(&tab->table_view->doc, dr, dc);
            invalidate_widget(&tab->table_view->widget);
        }
        return true;
    }
    case WSAP_ACT_TABULAR_DATA_MOVE_FOCUSED_CELL: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab && tab->table_view) {
            int64_t dr = 0, dc = 0;
            parse_table_move(arg_json, &dr, &dc);
            wsap_table_move_cell(&tab->table_view->doc, dr, dc);
            invalidate_widget(&tab->table_view->widget);
        }
        return true;
    }
    case WSAP_ACT_TABULAR_DATA_OPEN_PREVIEW: {
        const char *path = active_file_path(ide);
        wsap_ide_open_special_tab(ide, WSAP_ITEM_TABLE,
                                  path ? basename_of_path(path) : "Table Preview", path);
        return true;
    }
    case WSAP_ACT_TABULAR_DATA_OPEN_PREVIEW_TO_THE_SIDE: {
        const char *path = active_file_path(ide);
        wsap_ide_split_pane(ide, WSAP_SPLIT_HORIZONTAL, false);
        wsap_ide_open_special_tab(ide, WSAP_ITEM_TABLE,
                                  path ? basename_of_path(path) : "Table Preview", path);
        return true;
    }

    /* --- Tasks --- */
    case WSAP_ACT_TASK_RERUN:
        rerun_last_task(ide);
        return true;
    case WSAP_ACT_TASK_SPAWN:
        wsap_modals_open(ide, WSAP_MODAL_TASKS);
        return true;

    /* --- Terminal & terminal panel --- */
    case WSAP_ACT_TERMINAL_CLEAR: {
        struct wsap_term *term = wsap_ide_active_term(ide);
        wsap_term_clear(term);
        if (wsap_ide_active_term_view(ide)) {
            invalidate_widget(&wsap_ide_active_term_view(ide)->widget);
        }
        return true;
    }
    case WSAP_ACT_TERMINAL_COPY: {
        wsap_terminal_view_copy(wsap_ide_active_term_view(ide));
        return true;
    }
    case WSAP_ACT_TERMINAL_PASTE:
    case WSAP_ACT_TERMINAL_PASTE_TEXT: {
        wsap_terminal_view *view = wsap_ide_active_term_view(ide);
        char text[512];
        if (id == WSAP_ACT_TERMINAL_PASTE_TEXT && arg_json &&
            (arg_str(arg_json, NULL, text, sizeof(text)) || arg_str(arg_json, "text", text, sizeof(text))))
            wsap_terminal_view_paste(view, text, strlen(text));
        else if (view && view->on_paste_request)
            view->on_paste_request(view->cb_ud, view, false);
        return true;
    }
    case WSAP_ACT_TERMINAL_RERUN_TASK:
        rerun_last_task(ide);
        return true;
    case WSAP_ACT_TERMINAL_SCROLL_LINE_DOWN:
        wsap_term_scroll_lines(wsap_ide_active_term(ide), -1);
        if (wsap_ide_active_term_view(ide)) {
            invalidate_widget(&wsap_ide_active_term_view(ide)->widget);
        }
        return true;
    case WSAP_ACT_TERMINAL_SCROLL_LINE_UP:
        wsap_term_scroll_lines(wsap_ide_active_term(ide), 1);
        if (wsap_ide_active_term_view(ide)) {
            invalidate_widget(&wsap_ide_active_term_view(ide)->widget);
        }
        return true;
    case WSAP_ACT_TERMINAL_SCROLL_PAGE_DOWN:
        wsap_term_scroll_page(wsap_ide_active_term(ide), -1);
        if (wsap_ide_active_term_view(ide)) {
            invalidate_widget(&wsap_ide_active_term_view(ide)->widget);
        }
        return true;
    case WSAP_ACT_TERMINAL_SCROLL_PAGE_UP:
        wsap_term_scroll_page(wsap_ide_active_term(ide), 1);
        if (wsap_ide_active_term_view(ide)) {
            invalidate_widget(&wsap_ide_active_term_view(ide)->widget);
        }
        return true;
    case WSAP_ACT_TERMINAL_SCROLL_TO_BOTTOM:
        wsap_term_scroll_to_bottom(wsap_ide_active_term(ide));
        if (wsap_ide_active_term_view(ide)) {
            invalidate_widget(&wsap_ide_active_term_view(ide)->widget);
        }
        return true;
    case WSAP_ACT_TERMINAL_SCROLL_TO_TOP:
        wsap_term_scroll_to_top(wsap_ide_active_term(ide));
        if (wsap_ide_active_term_view(ide)) {
            invalidate_widget(&wsap_ide_active_term_view(ide)->widget);
        }
        return true;
    case WSAP_ACT_TERMINAL_SEND_KEYSTROKE:
        send_keystroke_to_terminal(ide, arg_json);
        return true;
    case WSAP_ACT_TERMINAL_SEND_TEXT:
        send_text_to_terminal(ide, arg_json);
        return true;
    case WSAP_ACT_TERMINAL_SHOW_CHARACTER_PALETTE:
        wsap_modals_open_char_palette(ide);
        return true;
    case WSAP_ACT_TERMINAL_TOGGLE_VI_MODE: {
        struct wsap_term *term = wsap_ide_active_term(ide);
        wsap_terminal_view *tv = wsap_ide_active_term_view(ide);
        wsap_term_toggle_vi_mode(term);
        if (tv) {
            ide->focus_part = WSAP_FOCUS_TERMINAL;
            wui_tk_widget_focus(&tv->widget);
            invalidate_widget(&tv->widget);
        }
        wsap_ide_show_toast(ide, wsap_term_is_vi_mode(term) ? "Terminal vi mode enabled" : "Terminal vi mode disabled", NULL);
        return true;
    }
    case WSAP_ACT_TERMINAL_PANEL_TOGGLE:
        wsap_ide_toggle_bottom_terminal(ide);
        return true;

    /* --- Text finder, theme, toast, toolchain --- */
    case WSAP_ACT_TEXT_FINDER_TOGGLE:
        if (ide->active_pane && ide->active_pane->buffer_search_open) {
            wsap_ide_pane_set_search_open(ide, ide->active_pane, false, false, false);
        } else {
            deploy_buffer_search(ide, false, false);
        }
        return true;
    case WSAP_ACT_THEME_TOGGLE_MODE: {
        const wsap_theme *next = wsap_theme_toggle_mode(ide->theme);
        if (next) {
            wsap_ide_apply_theme(ide, next->name);
            wsap_ide_show_toast(ide, next->name, NULL);
        }
        return true;
    }
    case WSAP_ACT_THEME_SELECTOR_TOGGLE:
        wsap_modals_open(ide, WSAP_MODAL_THEMES);
        return true;
    case WSAP_ACT_TOAST_RUN_ACTION:
        if (ide->toast_action_name[0]) {
            wsap_action_id target = wsap_action_find(ide->toast_action_name);
            ide->toast_action_name[0] = '\0';
            if (target != WSAP_ACT_NONE && target != WSAP_ACT_TOAST_RUN_ACTION) {
                wsap_dispatch_action(ide, target, NULL);
            }
        }
        return true;
    case WSAP_ACT_TOOLCHAIN_ADD_TOOLCHAIN:
        wsap_modals_open_prompt(ide, WSAP_PROMPT_ADD_TOOLCHAIN, "Add Toolchain Path", "");
        return true;

    /* --- Variable list --- */
    case WSAP_ACT_VARIABLE_LIST_ADD_WATCH:
        wsap_modals_open_prompt(ide, WSAP_PROMPT_ADD_WATCH, "Add Watch Expression", "");
        return true;
    case WSAP_ACT_VARIABLE_LIST_COLLAPSE_SELECTED_ENTRY:
        wsap_panels_debug_collapse_selected(ide);
        return true;
    case WSAP_ACT_VARIABLE_LIST_EXPAND_SELECTED_ENTRY:
        if (ide->dap) {
            size_t vc = 0u;
            const wsap_dap_variable *vars = wsap_dap_variables(ide->dap, &vc);
            if (vars && ide->var_selected < vc && vars[ide->var_selected].variables_ref > 0) {
                wsap_dap_request_variables(ide->dap, vars[ide->var_selected].variables_ref);
            }
        }
        wsap_panels_rebuild_for(ide, WSAP_PANEL_DEBUG);
        return true;
    case WSAP_ACT_VARIABLE_LIST_COPY_VARIABLE_NAME:
        if (ide->dap) {
            size_t vc = 0u;
            const wsap_dap_variable *vars = wsap_dap_variables(ide->dap, &vc);
            if (vars && ide->var_selected < vc && vars[ide->var_selected].name) {
                copy_text_to_clipboard(ide, vars[ide->var_selected].name);
            }
        }
        return true;
    case WSAP_ACT_VARIABLE_LIST_COPY_VARIABLE_VALUE:
        if (ide->dap) {
            size_t vc = 0u;
            const wsap_dap_variable *vars = wsap_dap_variables(ide->dap, &vc);
            if (vars && ide->var_selected < vc && vars[ide->var_selected].value) {
                copy_text_to_clipboard(ide, vars[ide->var_selected].value);
            }
        }
        return true;
    case WSAP_ACT_VARIABLE_LIST_EDIT_VARIABLE:
        wsap_modals_open_prompt(ide, WSAP_PROMPT_EDIT_VAR, "Edit Variable Value", "");
        return true;
    case WSAP_ACT_VARIABLE_LIST_REMOVE_WATCH:
        if (ide->dap && ide->var_selected < wsap_dap_watch_count(ide->dap)) {
            wsap_dap_remove_watch(ide->dap, ide->var_selected);
            wsap_panels_rebuild_for(ide, WSAP_PANEL_DEBUG);
        }
        return true;

    /* --- Welcome & which-key --- */
    case WSAP_ACT_WELCOME_OPEN_RECENT_PROJECT: {
        int64_t idx = arg_int(arg_json, NULL, 0);
        if (idx >= 0 && (size_t)idx < ide->settings.recent_project_count) {
            wsap_ide_open_folder(ide, ide->settings.recent_project_count > 0u
                                 ? ide->settings.recent_projects[idx] : NULL);
        } else {
            wsap_modals_open(ide, WSAP_MODAL_RECENT_PROJECTS);
        }
        return true;
    }
    case WSAP_ACT_WHICH_KEY_SHOW_PENDING_BINDINGS:
        ide->which_key_visible = !ide->which_key_visible;
        wsap_modals_refresh_which_key(ide);
        return true;

    /* --- Workspace --- */
    case WSAP_ACT_WORKSPACE_ACTIVATE_PANE: {
        int64_t idx = arg_int(arg_json, NULL, 0);
        if (ide->focus_part == WSAP_FOCUS_TERMINAL) {
            activate_focused_item(ide, (size_t)idx);
            return true;
        }
        if (idx >= 0 && idx < WSAP_DOCK_CAP && ide->dock_panel_count[idx])
            focus_tool(ide, ide->dock_active_panel[idx]);
        else focus_workspace_editor(ide);
        return true;
    }
    case WSAP_ACT_WORKSPACE_ACTIVATE_PANE_UP:
        wsap_ide_activate_pane_dir(ide, 0, -1);
        return true;
    case WSAP_ACT_WORKSPACE_ACTIVATE_PANE_DOWN:
        wsap_ide_activate_pane_dir(ide, 0, 1);
        return true;
    case WSAP_ACT_WORKSPACE_ACTIVATE_PANE_LEFT:
        wsap_ide_activate_pane_dir(ide, -1, 0);
        return true;
    case WSAP_ACT_WORKSPACE_ACTIVATE_PANE_RIGHT:
        wsap_ide_activate_pane_dir(ide, 1, 0);
        return true;
    case WSAP_ACT_WORKSPACE_SWAP_PANE_UP:
        wsap_ide_swap_pane_dir(ide, 0, -1);
        return true;
    case WSAP_ACT_WORKSPACE_SWAP_PANE_DOWN:
        wsap_ide_swap_pane_dir(ide, 0, 1);
        return true;
    case WSAP_ACT_WORKSPACE_SWAP_PANE_LEFT:
        wsap_ide_swap_pane_dir(ide, -1, 0);
        return true;
    case WSAP_ACT_WORKSPACE_SWAP_PANE_RIGHT:
        wsap_ide_swap_pane_dir(ide, 1, 0);
        return true;
    case WSAP_ACT_WORKSPACE_ADD_FOLDER_TO_PROJECT:
        wsap_modals_open_prompt(ide, WSAP_PROMPT_OPEN_FOLDER, "Add Folder to Project", "");
        return true;
    case WSAP_ACT_WORKSPACE_CLOSE_ACTIVE_DOCK:
        wsap_ide_close_dock(ide, ide->active_dock);
        return true;
    case WSAP_ACT_WORKSPACE_CLOSE_ALL_ITEMS_AND_PANES:
        close_focused_items(ide, WSAP_ACT_PANE_CLOSE_ALL_ITEMS, false);
        return true;
    case WSAP_ACT_WORKSPACE_CLOSE_INACTIVE_TABS_AND_PANES:
        close_focused_items(ide, WSAP_ACT_PANE_CLOSE_OTHER_ITEMS, false);
        return true;
    case WSAP_ACT_WORKSPACE_CLOSE_WINDOW:
        if (wsap_is_float(focused_dock(ide))) wsap_ide_close_dock(ide, ide->focused_dock);
        else wsap_ide_request_quit(ide);
        return true;
    case WSAP_ACT_WORKSPACE_COPY_PATH:
    case WSAP_ACT_WORKSPACE_COPY_RELATIVE_PATH: {
        bool terminal = ide->focus_part == WSAP_FOCUS_TERMINAL;
        char *cwd = terminal ? wsap_term_cwd(wsap_ide_active_term(ide)) : NULL;
        const char *path = terminal ? cwd : active_file_path(ide);
        if (path && id == WSAP_ACT_WORKSPACE_COPY_RELATIVE_PATH) {
            const char *base = primary_root_path(ide);
            if (!base && ide->git) base = wsap_git_workdir(ide->git);
            path = path_relative_to(path, base);
        }
        if (path) {
            copy_text_to_clipboard(ide, path);
            wsap_ide_show_toast(ide, path, NULL);
        }
        free(cwd);
        return true;
    }
    case WSAP_ACT_WORKSPACE_DECREASE_ACTIVE_DOCK_SIZE: {
        int px = (int)arg_int(arg_json, "px", 0);
        resize_single_dock(ide, ide->active_dock, -(px > 0 ? px : 40), false);
        return true;
    }
    case WSAP_ACT_WORKSPACE_INCREASE_ACTIVE_DOCK_SIZE: {
        int px = (int)arg_int(arg_json, "px", 0);
        resize_single_dock(ide, ide->active_dock, px > 0 ? px : 40, false);
        return true;
    }
    case WSAP_ACT_WORKSPACE_RESET_ACTIVE_DOCK_SIZE:
        resize_single_dock(ide, ide->active_dock, 0, true);
        return true;
    case WSAP_ACT_WORKSPACE_DECREASE_OPEN_DOCKS_SIZE: {
        int px = (int)arg_int(arg_json, "px", 0);
        resize_open_docks(ide, -(px > 0 ? px : 40), false);
        return true;
    }
    case WSAP_ACT_WORKSPACE_INCREASE_OPEN_DOCKS_SIZE: {
        int px = (int)arg_int(arg_json, "px", 0);
        resize_open_docks(ide, px > 0 ? px : 40, false);
        return true;
    }
    case WSAP_ACT_WORKSPACE_RESET_OPEN_DOCKS_SIZE:
        resize_open_docks(ide, 0, true);
        return true;
    case WSAP_ACT_WORKSPACE_FOCUS_NEXT_PART:
        focus_cycle_part(ide, 1);
        return true;
    case WSAP_ACT_WORKSPACE_FOCUS_PREVIOUS_PART:
        focus_cycle_part(ide, -1);
        return true;
    case WSAP_ACT_WORKSPACE_NEW_FILE:
        wsap_ide_open_new_file(ide);
        return true;
    case WSAP_ACT_WORKSPACE_NEW_TERMINAL:
        if (ide->headless) {
            wsap_ide_focus_dock_panel(ide, WSAP_PANEL_TERMINAL);
        } else if (wsap_dock_is_open(ide, ide->focused_dock) &&
                   ide->dock_active_panel[ide->focused_dock] == WSAP_PANEL_TERMINAL) {
            if (!wsap_ide_new_dock_terminal(ide))
                wsap_ide_show_toast(ide, "Could not start a new terminal", NULL);
        } else {
            wsap_ide_open_terminal_tab(ide, NULL, "Terminal");
        }
        return true;
    case WSAP_ACT_WORKSPACE_NEW_WINDOW:
        if (ide->headless) {
            wsap_ide_show_toast(ide, "New window skipped in headless mode", NULL);
        } else if (!launch_new_window()) {
            wsap_ide_show_toast(ide, "Failed to launch new window", NULL);
        }
        return true;
    case WSAP_ACT_WORKSPACE_OPEN:
        wsap_ide_request_open_dialog(ide, true);
        return true;
    case WSAP_ACT_WORKSPACE_OPEN_FILES:
        wsap_ide_request_open_dialog(ide, false);
        return true;
    case WSAP_ACT_WORKSPACE_OPEN_WITH_SYSTEM: {
        const char *path = active_file_path(ide);
        if (path && !ide->headless) {
            wsap_project_open_with_system(path);
        }
        return true;
    }
    case WSAP_ACT_WORKSPACE_REOPEN_LAST_PICKER:
        wsap_modals_reopen_last_picker(ide);
        return true;
    case WSAP_ACT_WORKSPACE_SAVE: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab) wsap_ide_save_tab(ide, tab, ide->settings.format_on_save);
        return true;
    }
    case WSAP_ACT_WORKSPACE_SAVE_ALL:
        wsap_ide_save_all(ide);
        return true;
    case WSAP_ACT_WORKSPACE_SAVE_AS: {
        const char *path = active_file_path(ide);
        if (!path) wsap_ide_save_tab(ide, wsap_ide_active_tab(ide), false);
        else wsap_modals_open_prompt(ide, WSAP_PROMPT_SAVE_AS, "Save As", path);
        return true;
    }
    case WSAP_ACT_WORKSPACE_SAVE_WITHOUT_FORMAT: {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (tab) wsap_ide_save_tab(ide, tab, false);
        return true;
    }
    case WSAP_ACT_WORKSPACE_TOGGLE_ALL_DOCKS: {
        bool any = false;
        for (int d = 0; d < WSAP_DOCK_COUNT; ++d)
            if (wsap_dock_is_open(ide, d)) any = true;
        ide->zoomed = false;
        for (int d = 0; d < WSAP_DOCK_COUNT; ++d) {
            if (!ide->dock_panel_count[d]) continue;
            if (any && wsap_dock_is_open(ide, d)) wsap_ide_close_dock(ide, d);
            else if (!any) wsap_ide_activate_dock_panel(ide, ide->dock_active_panel[d]);
        }
        sync_docks(ide);
        return true;
    }
    case WSAP_ACT_WORKSPACE_TOGGLE_BOTTOM_DOCK:
        if (!wsap_dock_is_open(ide, WSAP_DOCK_BOTTOM) && ide->dock_panel_count[WSAP_DOCK_BOTTOM])
            focus_tool(ide, ide->dock_active_panel[WSAP_DOCK_BOTTOM]);
        else wsap_ide_toggle_dock(ide, WSAP_DOCK_BOTTOM);
        return true;
    case WSAP_ACT_WORKSPACE_TOGGLE_LEFT_DOCK:
        wsap_ide_toggle_dock(ide, WSAP_DOCK_LEFT);
        return true;
    case WSAP_ACT_WORKSPACE_TOGGLE_RIGHT_DOCK:
        wsap_ide_toggle_dock(ide, WSAP_DOCK_RIGHT);
        return true;
    case WSAP_ACT_WORKSPACE_TOGGLE_WORKTREE_SECURITY:
        ide->settings.trust_all_worktrees = !ide->settings.trust_all_worktrees;
        wsap_ide_show_toast(ide, ide->settings.trust_all_worktrees
                            ? "All worktrees trusted" : "Worktree trust restricted", NULL);
        return true;
    case WSAP_ACT_WORKSPACE_TOGGLE_ZOOM:
        ide->zoomed = !ide->zoomed;
        sync_docks(ide);
        return true;

    /* --- Worktree picker --- */
    case WSAP_ACT_WORKTREE_PICKER_DELETE_WORKTREE:
        delete_selected_worktree(ide, false);
        return true;
    case WSAP_ACT_WORKTREE_PICKER_FORCE_DELETE_WORKTREE:
        delete_selected_worktree(ide, true);
        return true;

    /* --- Application (zed::*) --- */
    case WSAP_ACT_ZED_DECREASE_BUFFER_FONT_SIZE:
        apply_editor_font_size(ide, -1.0f, false);
        if (arg_bool(arg_json, "persist", false) && !ide->headless) {
            wsap_settings_save(&ide->settings);
        }
        return true;
    case WSAP_ACT_ZED_INCREASE_BUFFER_FONT_SIZE:
        apply_editor_font_size(ide, 1.0f, false);
        if (arg_bool(arg_json, "persist", false) && !ide->headless) {
            wsap_settings_save(&ide->settings);
        }
        return true;
    case WSAP_ACT_ZED_RESET_BUFFER_FONT_SIZE:
        apply_editor_font_size(ide, 0.0f, true);
        if (arg_bool(arg_json, "persist", false) && !ide->headless) {
            wsap_settings_save(&ide->settings);
        }
        return true;
    case WSAP_ACT_ZED_DECREASE_UI_FONT_SIZE:
        apply_ui_font_size(ide, -1.0f, false);
        if (arg_bool(arg_json, "persist", false) && !ide->headless) {
            wsap_settings_save(&ide->settings);
        }
        return true;
    case WSAP_ACT_ZED_INCREASE_UI_FONT_SIZE:
        apply_ui_font_size(ide, 1.0f, false);
        if (arg_bool(arg_json, "persist", false) && !ide->headless) {
            wsap_settings_save(&ide->settings);
        }
        return true;
    case WSAP_ACT_ZED_RESET_UI_FONT_SIZE:
        apply_ui_font_size(ide, 0.0f, true);
        if (arg_bool(arg_json, "persist", false) && !ide->headless) {
            wsap_settings_save(&ide->settings);
        }
        return true;
    case WSAP_ACT_ZED_OPEN_SETTINGS:
        wsap_ide_open_special_tab(ide, WSAP_ITEM_SETTINGS, "Settings", NULL);
        ide->focus_part = WSAP_FOCUS_SETTINGS;
        return true;
    case WSAP_ACT_ZED_OPEN_SETTINGS_FILE: {
        char *path = wsap_settings_config_path();
        if (path) {
            wsap_ide_open_file(ide, path, 0u, 0u);
            free(path);
        }
        return true;
    }
    case WSAP_ACT_ZED_OPEN_KEYMAP:
        wsap_ide_open_special_tab(ide, WSAP_ITEM_KEYMAP, "Keymap", NULL);
        ide->focus_part = WSAP_FOCUS_KEYMAP;
        return true;
    case WSAP_ACT_ZED_OPEN_KEYMAP_FILE: {
        char *path = wsap_settings_keymap_path();
        if (path) {
            wsap_ide_open_file(ide, path, 0u, 0u);
            free(path);
        }
        return true;
    }
    case WSAP_ACT_ZED_OPEN_WORKTREE_SETUP_TASKS: {
        char *path = wsap_settings_tasks_path();
        if (path) {
            wsap_ide_open_file(ide, path, 0u, 0u);
            free(path);
        }
        return true;
    }
    case WSAP_ACT_ZED_EXTENSIONS:
        wsap_modals_open_extensions(ide);
        return true;
    case WSAP_ACT_ZED_QUIT:
        wsap_ide_request_quit(ide);
        return true;
    case WSAP_ACT_ZED_TOGGLE_FULL_SCREEN:
        ide->fullscreen = !ide->fullscreen;
#ifdef WUI_TK_ENABLE_YASL
        if (ide->window && wui_tk_yasl_window_surface(ide->window)) {
            yasl_surface_request(wui_tk_yasl_window_surface(ide->window),
                                 ide->fullscreen ? YASL_REQUEST_FULLSCREEN : YASL_REQUEST_RESTORE);
        }
#endif
        return true;
    case WSAP_ACT_ZED_HIDE:
    case WSAP_ACT_ZED_HIDE_OTHERS:
    case WSAP_ACT_ZED_MINIMIZE:
#ifdef WUI_TK_ENABLE_YASL
        if (ide->window && wui_tk_yasl_window_surface(ide->window)) {
            yasl_surface_request(wui_tk_yasl_window_surface(ide->window),
                                 YASL_REQUEST_MINIMIZE);
        }
#endif
        return true;
    }

    return false;
}
