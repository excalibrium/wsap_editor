#define _POSIX_C_SOURCE 200809L

#include "ui/panels.h"

#include <ctype.h>
#include <fnmatch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>
#include "ui/icons.h"

#include "editor/annotations.h"
#include "editor/document.h"
#include "editor/multicursor.h"
#include "editor/position.h"
#include "editor/syntax.h"
#include "editor/text.h"
#include "ui/dispatch.h"
#include "ui/dnd.h"
#include "ui/modals.h"

#define WSAP_MAX_SEARCH_HITS   5000u
#define WSAP_MAX_SEARCH_GROUPS 512u
#define WSAP_OUTLINE_MAX       256u
#define WSAP_SETTINGS_NAV_COUNT 5u
#define WSAP_MAX_KEYMAP_ROWS   256u
#define WSAP_MAX_COMMITS       64u

/* --- Generic widget and navigation helpers --- */

static void copy_str(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0u) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1u;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static bool has_ext_ci(const char *path, const char *ext)
{
    if (!path || !ext) {
        return false;
    }
    size_t pl = strlen(path);
    size_t el = strlen(ext);
    if (pl < el) {
        return false;
    }
    return strcasecmp(path + pl - el, ext) == 0;
}

static const char *basename_of(const char *path)
{
    if (!path || !path[0]) {
        return "(unnamed)";
    }
    const char *s = strrchr(path, '/');
    return (s && s[1]) ? s + 1 : path;
}

static void join_abs_path(char *dst, size_t cap, const char *base, const char *rel)
{
    if (!dst || cap == 0u) {
        return;
    }
    dst[0] = '\0';
    if (!base || !base[0] || !rel || !rel[0]) {
        return;
    }
    size_t blen = strlen(base);
    while (blen > 1u && base[blen - 1u] == '/') {
        blen--;
    }
    while (*rel == '/') {
        rel++;
    }
    size_t rlen = strlen(rel);
    if (rlen == 0u) {
        return;
    }
    bool root_base = (blen == 1u && base[0] == '/');
    size_t prefix = root_base ? 1u : blen + 1u;
    if (prefix >= cap || rlen >= cap - prefix) {
        return;
    }
    if (root_base) {
        dst[0] = '/';
    } else {
        memcpy(dst, base, blen);
        dst[blen] = '/';
    }
    memcpy(dst + prefix, rel, rlen);
    dst[prefix + rlen] = '\0';
}

static bool begin_file_dnd_candidate(wsap_ide *ide, wui_tk_widget *widget,
                                     const char *path, const char *label,
                                     bool is_dir, bool is_expanded,
                                     wui_tk_vec2i press_pos)
{
    if (!ide || !ide->dnd || !widget || !path || !path[0]) {
        return false;
    }
    wsap_dnd_payload payload = { 0 };
    payload.kind = is_dir ? WSAP_DND_DIR : WSAP_DND_FILE;
    payload.is_dir = is_dir;
    copy_str(payload.path, sizeof(payload.path), path);
    copy_str(payload.label, sizeof(payload.label),
             (label && label[0]) ? label : basename_of(path));
    if (is_dir) {
        payload.icon_id = is_expanded ? WSAP_ICON_FOLDER_OPEN : WSAP_ICON_FOLDER;
    } else {
        wsap_icon_id ic = WSAP_ICON_FILE;
        wui_tk_color col = { 0 };
        wsap_icon_for_file(ide->theme, path, &ic, &col);
        payload.icon_id = ic;
    }
    wui_tk_rect2i bounds = wui_tk_widget_bounds(widget);
    payload.origin_rect = bounds;
    wsap_dnd_begin_candidate(ide->dnd, &payload, press_pos, bounds);
    return true;
}

static bool finish_dnd_candidate_event(wsap_ide *ide, wui_tk_widget *widget,
                                       const wui_tk_ui_event *ev,
                                       bool *pressed, bool *started_dnd,
                                       bool *out_clicked)
{
    *out_clicked = false;
    if (!ide || !widget || !ev || !pressed || !started_dnd) {
        return false;
    }
    if (ev->kind == WUI_TK_EVENT_CAPTURE_LOST) {
        *pressed = false;
        *started_dnd = false;
        if (ide->dnd && wsap_dnd_is_tracking(ide->dnd) && !wsap_dnd_is_active(ide->dnd)) {
            wsap_dnd_cancel(ide->dnd, ev->time_ms);
        }
        return false;
    }
    if (ev->kind != WUI_TK_EVENT_POINTER) {
        return false;
    }
    const wui_tk_pointer_event *p = &ev->data.pointer;
    /* Let motion bubble to ui_root so the workspace drag controller owns threshold promotion. */
    if (p->kind == WUI_TK_POINTER_MOTION) {
        return false;
    }
    if (p->kind == WUI_TK_POINTER_RELEASE && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
        if (!*pressed) {
            return false;
        }
        bool had_dnd = *started_dnd;
        *pressed = false;
        *started_dnd = false;
        wui_tk_widget_release_pointer(widget);
        bool was_tracking = ide->dnd && wsap_dnd_is_tracking(ide->dnd);
        if (ide->dnd && wsap_dnd_pointer_release(ide->dnd, p->pos, ev->time_ms)) {
            return true;
        }
        /* Suppress the click if Escape or another cancel cleared tracking before release. */
        if (had_dnd && !was_tracking) {
            return true;
        }
        *out_clicked = true;
        return true;
    }
    return false;
}

static bool is_descendant(const wui_tk_widget *ancestor, const wui_tk_widget *w)
{
    for (const wui_tk_widget *cur = w; cur != NULL; cur = cur->parent) {
        if (cur == ancestor) {
            return true;
        }
    }
    return false;
}

static void detach_dock_terms_in(wsap_ide *ide, const wui_tk_widget *scope)
{
    if (!ide || !scope) {
        return;
    }
    for (size_t i = 0u; i < ide->dock_term_count; i++) {
        wsap_terminal_view *v = ide->dock_terms[i].view;
        if (v && v->widget.parent && is_descendant(scope, &v->widget)) {
            wui_tk_widget_remove_child(v->widget.parent, &v->widget);
        }
        wsap_terminal_view *sv = ide->dock_terms[i].split_view;
        if (sv && sv->widget.parent && is_descendant(scope, &sv->widget)) {
            wui_tk_widget_remove_child(sv->widget.parent, &sv->widget);
        }
    }
    if (ide->dock_term_view && ide->dock_term_view->widget.parent &&
        is_descendant(scope, &ide->dock_term_view->widget)) {
        wui_tk_widget_remove_child(ide->dock_term_view->widget.parent,
                                   &ide->dock_term_view->widget);
    }
}

static void clear_stale_dock_refs(wsap_ide *ide, const wui_tk_widget *scope)
{
    if (!ide || !scope) {
        return;
    }
    if (ide->dock_left_list && is_descendant(scope, ide->dock_left_list)) {
        ide->dock_left_list = NULL;
    }
    if (ide->dock_search_input &&
        is_descendant(scope, wui_tk_input_widget(ide->dock_search_input))) {
        ide->dock_search_input = NULL;
    }
    if (ide->dock_commit_input &&
        is_descendant(scope, wui_tk_input_widget(ide->dock_commit_input))) {
        ide->dock_commit_input = NULL;
    }
    if (ide->dock_watch_input &&
        is_descendant(scope, wui_tk_input_widget(ide->dock_watch_input))) {
        ide->dock_watch_input = NULL;
    }
}

static void rebuild_panel_dock(wsap_ide *ide, wsap_dock_panel_id panel_id)
{
    if (!ide) {
        return;
    }
    int d = wsap_ide_dock_of_panel(ide, panel_id);
    if (d == WSAP_DOCK_LEFT) {
        wsap_panels_rebuild_left(ide);
    } else if (d == WSAP_DOCK_RIGHT) {
        wsap_panels_rebuild_right(ide);
    } else if (d == WSAP_DOCK_BOTTOM) {
        wsap_panels_rebuild_bottom(ide);
    }
}

static void assign_left_list(wsap_ide *ide, wui_tk_widget *list, wsap_dock_panel_id owner)
{
    if (!ide) {
        return;
    }
    if (owner == WSAP_PANEL_FILES) {
        ide->dock_left_list = list;
        return;
    }
    int fd = wsap_ide_dock_of_panel(ide, WSAP_PANEL_FILES);
    if (fd >= 0 && fd < WSAP_DOCK_COUNT &&
        ide->dock_active_panel[fd] == WSAP_PANEL_FILES &&
        ide->dock_left_list != NULL) {
        return;
    }
    ide->dock_left_list = list;
}

static wui_tk_widget *find_scroll_list_in(wui_tk_widget *root)
{
    if (!root) {
        return NULL;
    }
    if (root->impl.style_class && strstr(root->impl.style_class, "ide-scroll-list")) {
        return root;
    }
    for (wui_tk_widget *c = root->first_child; c; c = c->next_sibling) {
        wui_tk_widget *hit = find_scroll_list_in(c);
        if (hit) {
            return hit;
        }
    }
    return NULL;
}

static void apply_subtree_opacity(wui_tk_widget *w, float alpha)
{
    if (!w || w->impl.destroyed) {
        return;
    }
    if (alpha < 0.0f) alpha = 0.0f;
    if (alpha > 1.0f) alpha = 1.0f;
    w->style.opacity = alpha;
    w->style.has_flags |= WUI_TK_CSS_HAS_OPACITY;
    /* Keep any active CSS transition opacity in sync so fade curves do not double-ease. */
    if (w->impl.style_anim.valid) {
        w->impl.style_anim.opacity_from = alpha;
        w->impl.style_anim.opacity_to = alpha;
        w->impl.style_anim.opacity_current = alpha;
    }
    for (wui_tk_widget *c = w->first_child; c; c = c->next_sibling) {
        apply_subtree_opacity(c, alpha);
    }
}

static float absf_val(float v)
{
    return v < 0.0f ? -v : v;
}

typedef struct dock_anim_slot {
    bool has_active;
    bool has_prev;
    int active_panel;
    int32_t last_x;
    int32_t last_w;
    int scroll_y[WSAP_PANEL_COUNT];
} dock_anim_slot;

#define WSAP_CALL_ITEMS_MAX 8u
#define WSAP_CALL_EDGES_MAX 128u
#define WSAP_CALL_RAW_MAX   4096u
#define WSAP_CALL_PATH_MAX  512u
#define WSAP_SEARCH_MAX_FILE_BYTES (8u * 1024u * 1024u)

typedef struct call_hier_root_item {
    char name[96];
    char detail[128];
    char path[WSAP_CALL_PATH_MAX];
    char raw_json[WSAP_CALL_RAW_MAX];
    uint32_t line_0;
    uint32_t col_utf16_0;
} call_hier_root_item;

typedef struct call_hier_edge_item {
    char name[96];
    char detail[128];
    char path[WSAP_CALL_PATH_MAX];
    uint32_t line_0;
    uint32_t col_utf16_0;
} call_hier_edge_item;

typedef struct outline_sym_entry {
    char name[128];
    char path[WSAP_CALL_PATH_MAX];
    uint8_t kind;
    uint32_t depth;
    uint32_t line_0;
    uint32_t col_0;
    bool from_lsp;
} outline_sym_entry;

typedef struct panel_async_ticker panel_async_ticker;

typedef struct panel_extra_state {
    wsap_ide *ide;
    panel_async_ticker *ticker;

    /* Search panel local filters, replace query, async job, and group collapse state. */
    char search_replace_query[256];
    char search_include_glob[256];
    char search_exclude_glob[256];
    bool search_groups_expanded;
    bool search_last_expand_flag;
    uint8_t search_group_collapsed[WSAP_MAX_SEARCH_GROUPS];
    size_t search_group_count;
    wsap_search_job *search_job;
    uint64_t search_gen;
    bool search_running;
    bool search_cancelling;
    bool search_cancelled;
    bool search_truncated;

    /* Git panel async remote job, collapsible sections, inline hunks, and pending discard payload. */
    wsap_git_async_job *git_job;
    bool git_sec_collapsed[3];
    char git_expanded_rel[PATH_MAX];
    bool git_expanded_staged;
    bool git_expanded_valid;
    char pending_discard_rel[PATH_MAX];
    char pending_discard_abs[PATH_MAX];
    bool pending_discard_untracked;
    bool pending_discard_is_hunk;
    size_t pending_discard_hunk_idx;

    /* Outline LSP documentSymbol cache and nested collapse state. */
    outline_sym_entry outline_lsp_syms[WSAP_OUTLINE_MAX];
    size_t outline_lsp_count;
    char outline_lsp_path[PATH_MAX];
    uint64_t outline_lsp_rev;
    bool outline_lsp_pending;
    bool outline_lsp_valid;
    uint8_t outline_collapsed[WSAP_OUTLINE_MAX];
    char outline_collapse_path[PATH_MAX];

    /* Call Hierarchy prepared items and fetched incoming/outgoing call edges. */
    bool ch_loading;
    bool ch_queried;
    char ch_error[192];
    call_hier_root_item ch_roots[WSAP_CALL_ITEMS_MAX];
    size_t ch_root_count;
    size_t ch_root_idx;
    call_hier_edge_item ch_edges[WSAP_CALL_EDGES_MAX];
    size_t ch_edge_count;
    bool ch_edges_incoming;

    /* Debug panel collapsible variables section and drill-down stack. */
    bool debug_vars_sec_collapsed;
    int64_t debug_current_ref;
    int64_t debug_parent_stack[8];
    size_t debug_parent_depth;
    int64_t debug_collapsed_refs[32];
    size_t debug_collapsed_ref_count;

    /* Settings collapsible navigation categories and Performance Overlay accordion state. */
    bool settings_nav_collapsed[WSAP_SETTINGS_NAV_COUNT];
    bool fps_panel_expanded;
} panel_extra_state;

struct panel_async_ticker {
    wui_tk_widget widget;
    panel_extra_state *ps;
};

struct wsap_panel_state {
    panel_extra_state extra;
    dock_anim_slot dock_anim[WSAP_DOCK_COUNT];
    dock_anim_slot dock_anim_fallback;
};

static dock_anim_slot *dock_anim_slot_for(const wsap_ide *ide, int dock)
{
    if (!ide || !ide->panel_state) {
        return NULL;
    }
    if (dock >= 0 && dock < WSAP_DOCK_COUNT) {
        return &ide->panel_state->dock_anim[dock];
    }
    return &ide->panel_state->dock_anim_fallback;
}

static panel_extra_state *panel_extra_for(wsap_ide *ide)
{
    if (!ide || !ide->panel_state) {
        return NULL;
    }
    return &ide->panel_state->extra;
}

static void panel_extra_destroy_jobs(panel_extra_state *ps)
{
    if (!ps) {
        return;
    }
    if (ps->search_job) {
        wsap_search_job_destroy(ps->search_job);
        ps->search_job = NULL;
    }
    if (ps->git_job) {
        wsap_git_async_destroy(ps->git_job);
        ps->git_job = NULL;
    }
    ps->search_running = false;
    ps->search_cancelling = false;
}

static void panel_extra_release(panel_extra_state *ps)
{
    if (!ps) {
        return;
    }
    if (ps->ticker) {
        panel_async_ticker *t = ps->ticker;
        t->ps = NULL;
        ps->ticker = NULL;
        wui_tk_widget *tw = &t->widget;
        if (tw->impl.surface) {
            wui_tk_surface_remove_overlay(tw->impl.surface, tw);
        }
        wui_tk_widget_destroy(tw);
    }
    panel_extra_destroy_jobs(ps);
}

bool wsap_panels_init(wsap_ide *ide)
{
    if (!ide) {
        return false;
    }
    if (ide->panel_state) {
        return true;
    }
    struct wsap_panel_state *state = calloc(1u, sizeof(*state));
    if (!state) {
        return false;
    }
    state->extra.ide = ide;
    state->extra.search_groups_expanded = true;
    state->extra.search_last_expand_flag = ide->project_search_expand_all;
    ide->panel_state = state;
    return true;
}

void wsap_panels_cleanup(wsap_ide *ide)
{
    if (!ide || !ide->panel_state) {
        return;
    }
    struct wsap_panel_state *state = ide->panel_state;
    ide->panel_state = NULL;
    panel_extra_release(&state->extra);
    free(state);
}

static void focus_dock_search_input(wsap_ide *ide)
{
    if (ide && ide->dock_search_input) {
        wui_tk_widget_focus(wui_tk_input_widget(ide->dock_search_input));
    }
}

static bool harvest_search_job(wsap_ide *ide, panel_extra_state *ps, bool rebuild)
{
    if (!ps || !ps->search_job || !wsap_search_job_is_done(ps->search_job)) {
        return false;
    }
    wsap_search_job_result res = { 0 };
    (void)wsap_search_job_finish(ps->search_job, &res);
    ps->search_job = NULL;
    ps->search_running = false;
    ps->search_cancelling = false;
    if (res.generation != ps->search_gen) {
        wsap_search_project_hits_free(res.hits, res.count);
        return false;
    }
    if (res.cancelled) {
        wsap_search_project_hits_free(res.hits, res.count);
        ps->search_cancelled = true;
        if (rebuild) {
            rebuild_panel_dock(ide, WSAP_PANEL_SEARCH);
            focus_dock_search_input(ide);
        }
        return true;
    }
    ps->search_cancelled = false;
    wsap_search_project_hits_free(ide->project_hits, ide->project_hit_count);
    ide->project_hits = res.hits;
    ide->project_hit_count = res.count;
    ps->search_truncated = res.truncated;
    uint8_t def_collapsed = ps->search_groups_expanded ? 0u : 1u;
    memset(ps->search_group_collapsed, def_collapsed, sizeof(ps->search_group_collapsed));
    ps->search_group_count = 0u;
    if (!res.ok && res.error[0]) {
        wsap_ide_show_toast(ide, res.error, NULL);
    }
    if (rebuild) {
        rebuild_panel_dock(ide, WSAP_PANEL_SEARCH);
        focus_dock_search_input(ide);
    }
    return true;
}

static bool harvest_git_job(wsap_ide *ide, panel_extra_state *ps, bool rebuild)
{
    if (!ps || !ps->git_job || !wsap_git_async_is_done(ps->git_job)) {
        return false;
    }
    wsap_git_async_result res = { 0 };
    (void)wsap_git_async_finish(ps->git_job, &res);
    ps->git_job = NULL;

    const char *ok_msg = "Git sync complete";
    const char *fail_msg = "Git command failed";
    switch (res.op) {
    case WSAP_GIT_ASYNC_FETCH:       ok_msg = "Fetched"; fail_msg = "Fetch failed"; break;
    case WSAP_GIT_ASYNC_PULL:        ok_msg = "Pulled";  fail_msg = "Pull failed"; break;
    case WSAP_GIT_ASYNC_PULL_REBASE: ok_msg = "Pulled (rebase)"; fail_msg = "Pull failed"; break;
    case WSAP_GIT_ASYNC_PUSH:        ok_msg = "Pushed";  fail_msg = "Push failed"; break;
    case WSAP_GIT_ASYNC_FORCE_PUSH:  ok_msg = "Force pushed"; fail_msg = "Force push failed"; break;
    default: break;
    }
    const char *err_txt = (res.sync.stderr_text && res.sync.stderr_text[0])
        ? res.sync.stderr_text
        : (res.error[0] ? res.error : fail_msg);
    wsap_ide_show_toast(ide, res.err == WSAP_GIT_OK ? ok_msg : err_txt, NULL);
    wsap_git_sync_result_free(&res.sync);

    if (rebuild) {
        wsap_ide_refresh_git_for_active(ide);
        rebuild_panel_dock(ide, WSAP_PANEL_GIT);
        wsap_ide_update_statusbar(ide);
    }
    return true;
}

static uint64_t panel_ticker_tick(wui_tk_widget *widget, uint64_t now_ms)
{
    panel_async_ticker *t = widget ? widget->userdata : NULL;
    if (!t || !t->ps || !t->ps->ide) {
        return 0u;
    }
    panel_extra_state *ps = t->ps;
    wsap_ide *ide = ps->ide;
    (void)harvest_search_job(ide, ps, true);
    (void)harvest_git_job(ide, ps, true);
    if (ps->search_job || ps->git_job) {
        return now_ms + 30u;
    }
    return 0u;
}

static void panel_ticker_destroy(wui_tk_widget *widget)
{
    panel_async_ticker *t = widget ? widget->userdata : NULL;
    if (!t || !t->ps) {
        return;
    }
    panel_extra_state *ps = t->ps;
    panel_extra_destroy_jobs(ps);
    ps->ticker = NULL;
}

static wui_tk_vec2i panel_ticker_measure(const wui_tk_widget *widget, wui_tk_constraints c)
{
    (void)widget;
    (void)c;
    return (wui_tk_vec2i){ 0, 0 };
}

static const wui_tk_widget_ops WSAP_PANEL_TICKER_OPS = {
    .name = "wsap_panel_async_ticker",
    .measure = panel_ticker_measure,
    .tick = panel_ticker_tick,
    .destroy = panel_ticker_destroy,
};

static void wake_panel_async_ticker(wsap_ide *ide, panel_extra_state *ps)
{
    if (!ide || !ps || !ide->window) {
        return;
    }
    wui_tk_surface *surf = wui_tk_yasl_ui_surface(ide->window);
    if (!surf) {
        return;
    }
    /* Mount the ticker as a surface overlay so dock rebuilds never destroy it mid-tick. */
    if (!ps->ticker) {
        panel_async_ticker *t = calloc(1u, sizeof(*t));
        if (!t) {
            return;
        }
        t->ps = ps;
        wui_tk_widget_init(&t->widget, &WSAP_PANEL_TICKER_OPS, t);
        t->widget.impl.owns_storage = true;
        wui_tk_widget_set_pointer_transparent(&t->widget, true);
        wui_tk_widget_set_fixed_size(&t->widget, (wui_tk_vec2i){ 0, 0 });
        if (!wui_tk_surface_add_overlay(surf, &t->widget)) {
            wui_tk_widget_destroy(&t->widget);
            return;
        }
        ps->ticker = t;
    }
    wui_tk_surface_request_frame(surf);
}

static const char *rel_path_from_roots(const wsap_ide *ide, const char *abs_path)
{
    if (!abs_path || !abs_path[0]) {
        return "";
    }
    if (ide && ide->project) {
        size_t rc = wsap_project_root_count(ide->project);
        for (size_t r = 0u; r < rc; r++) {
            const char *root = wsap_project_root_path(ide->project, r);
            if (!root || !root[0]) {
                continue;
            }
            size_t rlen = strlen(root);
            while (rlen > 1u && root[rlen - 1u] == '/') {
                rlen--;
            }
            if (strncmp(abs_path, root, rlen) == 0 &&
                (abs_path[rlen] == '/' || abs_path[rlen] == '\0')) {
                const char *rel = abs_path + rlen;
                while (*rel == '/') {
                    rel++;
                }
                if (rel[0]) {
                    return rel;
                }
            }
        }
    }
    return basename_of(abs_path);
}

static bool match_glob_list(const char *patterns, const wsap_ide *ide, const char *abs_path)
{
    if (!patterns || !abs_path) {
        return false;
    }
    const char *rel = rel_path_from_roots(ide, abs_path);
    const char *base = basename_of(abs_path);
    const char *cur = patterns;
    while (*cur) {
        while (*cur == ' ' || *cur == '\t' || *cur == ',' || *cur == ';') {
            cur++;
        }
        if (!*cur) {
            break;
        }
        const char *start = cur;
        while (*cur && *cur != ',' && *cur != ';') {
            cur++;
        }
        const char *end = cur;
        while (end > start && (end[-1] == ' ' || end[-1] == '\t')) {
            end--;
        }
        size_t plen = (size_t)(end - start);
        if (plen == 0u || plen >= 128u) {
            continue;
        }
        char pat[128];
        memcpy(pat, start, plen);
        pat[plen] = '\0';
        if (fnmatch(pat, rel, 0) == 0 ||
            fnmatch(pat, base, 0) == 0 ||
            fnmatch(pat, abs_path, 0) == 0) {
            return true;
        }
    }
    return false;
}

static bool has_nonempty_glob(const char *patterns)
{
    if (!patterns) {
        return false;
    }
    for (const char *c = patterns; *c; c++) {
        if (*c != ' ' && *c != '\t' && *c != ',' && *c != ';') {
            return true;
        }
    }
    return false;
}

static bool search_hit_matches_globs(const wsap_ide *ide, const panel_extra_state *ps,
                                     const char *path)
{
    if (!path || !path[0]) {
        return false;
    }
    if (ps && has_nonempty_glob(ps->search_include_glob) &&
        !match_glob_list(ps->search_include_glob, ide, path)) {
        return false;
    }
    if (ps && has_nonempty_glob(ps->search_exclude_glob) &&
        match_glob_list(ps->search_exclude_glob, ide, path)) {
        return false;
    }
    return true;
}

static wsap_tab *find_editor_tab_by_path(const wsap_ide *ide, const char *path)
{
    if (!ide || !ide->pane_root || !path || !path[0]) {
        return NULL;
    }
    wsap_pane_node *stack[64];
    size_t sp = 0u;
    stack[sp++] = ide->pane_root;
    while (sp > 0u) {
        wsap_pane_node *n = stack[--sp];
        if (n->pane) {
            for (size_t i = 0u; i < n->pane->tab_count; i++) {
                wsap_tab *t = n->pane->tabs[i];
                if (!t || !t->editor || !t->editor->doc) {
                    continue;
                }
                const char *tp = editor_document_path(t->editor->doc);
                if (tp && strcmp(tp, path) == 0) {
                    return t;
                }
            }
        }
        if (n->first && sp < 64u) stack[sp++] = n->first;
        if (n->second && sp < 64u) stack[sp++] = n->second;
    }
    return NULL;
}

static bool write_file_atomic(const char *path, const char *bytes, size_t len)
{
    if (!path || !path[0]) {
        return false;
    }
    struct stat st;
    mode_t mode = 0644;
    if (stat(path, &st) == 0) {
        mode = st.st_mode & 0777;
    }
    char tmp_path[PATH_MAX + 32];
    int n = snprintf(tmp_path, sizeof(tmp_path), "%s.wsap_tmp.%ld",
                     path, (long)getpid());
    if (n < 0 || (size_t)n >= sizeof(tmp_path)) {
        return false;
    }
    FILE *f = fopen(tmp_path, "wb");
    if (!f) {
        return false;
    }
    bool ok = (len == 0u || fwrite(bytes, 1u, len, f) == len) && fflush(f) == 0;
    if (fclose(f) != 0) {
        ok = false;
    }
    if (!ok) {
        unlink(tmp_path);
        return false;
    }
    (void)chmod(tmp_path, mode);
    if (rename(tmp_path, path) != 0) {
        unlink(tmp_path);
        return false;
    }
    return true;
}

static void open_file_utf16(wsap_ide *ide, const char *path,
                            uint32_t line_0, uint32_t col_utf16_0)
{
    if (!ide || !path || !path[0]) {
        return;
    }
    wsap_ide_open_file(ide, path, line_0 + 1u, 1u);
    wsap_editor_view *aev = wsap_ide_active_editor(ide);
    if (!aev || !aev->doc) {
        return;
    }
    const char *ap = editor_document_path(aev->doc);
    if (!ap || strcmp(ap, path) != 0) {
        return;
    }
    const struct editor_text *txt = editor_document_text(aev->doc);
    uint64_t off = 0u;
    if (editor_text_offset_at(txt, (struct editor_position){ line_0, col_utf16_0 },
                              EDITOR_COLUMN_UTF16, &off)) {
        wsap_cursors_set(&aev->cursors, off, off);
        wsap_editor_view_scroll_to_caret(aev);
        wui_tk_widget_invalidate_flags(&aev->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
        wsap_ide_update_statusbar(ide);
    }
}

static wsap_icon_id dock_panel_icon(wsap_dock_panel_id panel_id)
{
    switch (panel_id) {
    case WSAP_PANEL_FILES:          return WSAP_ICON_FOLDER;
    case WSAP_PANEL_SEARCH:         return WSAP_ICON_FILE_TEXT;
    case WSAP_PANEL_GIT:            return WSAP_ICON_FILE_GIT;
    case WSAP_PANEL_OUTLINE:        return WSAP_ICON_FILE_BRACES;
    case WSAP_PANEL_ROOTS:          return WSAP_ICON_FOLDER_OPEN;
    case WSAP_PANEL_PROBLEMS:       return WSAP_ICON_DIAGNOSTICS;
    case WSAP_PANEL_TERMINAL:       return WSAP_ICON_FILE_TERMINAL;
    case WSAP_PANEL_DEBUG:          return WSAP_ICON_FILE_GEAR;
    case WSAP_PANEL_CONSOLE:        return WSAP_ICON_FILE_TERMINAL;
    case WSAP_PANEL_DIAGNOSTICS:    return WSAP_ICON_DIAGNOSTICS;
    case WSAP_PANEL_CALL_HIERARCHY: return WSAP_ICON_FILE_CODE;
    default:                        return WSAP_ICON_FILE;
    }
}

static wui_tk_svg_icon_id dock_panel_svg_icon(wsap_dock_panel_id panel_id)
{
    switch (panel_id) {
    case WSAP_PANEL_FILES:          return WUI_TK_SVG_FOLDER;
    case WSAP_PANEL_SEARCH:         return WUI_TK_SVG_SEARCH;
    case WSAP_PANEL_GIT:            return WUI_TK_SVG_GIT;
    case WSAP_PANEL_OUTLINE:        return WUI_TK_SVG_OUTLINE;
    case WSAP_PANEL_ROOTS:          return WUI_TK_SVG_SIDEBAR;
    case WSAP_PANEL_PROBLEMS:       return WUI_TK_SVG_WARNING;
    case WSAP_PANEL_TERMINAL:       return WUI_TK_SVG_TERMINAL;
    case WSAP_PANEL_DEBUG:          return WUI_TK_SVG_DEBUG;
    case WSAP_PANEL_CONSOLE:        return WUI_TK_SVG_TERMINAL;
    case WSAP_PANEL_DIAGNOSTICS:    return WUI_TK_SVG_WARNING;
    case WSAP_PANEL_CALL_HIERARCHY: return WUI_TK_SVG_OUTLINE;
    default:                        return WUI_TK_SVG_NONE;
    }
}

typedef struct dock_tab_indicator {
    wui_tk_widget widget;
    wsap_ide *ide;
    int dock;
    size_t active_idx;
    int32_t prev_x;
    int32_t prev_w;
    bool has_prev;
    bool anim_pending;
    bool anim_running;
    bool fade_pending;
    bool fade_running;
    wui_tk_scalar_anim x_anim;
    wui_tk_scalar_anim w_anim;
    wui_tk_scalar_anim fade_anim;
    uint32_t now_ms;
} dock_tab_indicator;

static wui_tk_vec2i dock_ind_measure(const wui_tk_widget *widget, wui_tk_constraints c)
{
    (void)widget;
    int32_t w = (c.max.x > 0 && c.max.x < INT32_MAX) ? c.max.x : 0;
    return (wui_tk_vec2i){ w, 2 };
}

static void dock_ind_style_changed(wui_tk_widget *widget)
{
    if (!widget) {
        return;
    }
    widget->style.flex_shrink = 0.0f;
    widget->style.has_flags |= WUI_TK_CSS_HAS_FLEX_SHRINK;
}

static bool dock_ind_target_rect(const dock_tab_indicator *ind, int32_t *out_x, int32_t *out_w)
{
    if (!ind || !ind->widget.parent) {
        return false;
    }
    wui_tk_widget *hdr = ind->widget.parent->first_child;
    if (!hdr) {
        return false;
    }
    wui_tk_widget *tab = wui_tk_widget_child_at(hdr, ind->active_idx);
    if (!tab) {
        return false;
    }
    wui_tk_rect2i tb = wui_tk_widget_bounds(tab);
    wui_tk_rect2i ib = wui_tk_widget_bounds(&ind->widget);
    if (tb.width <= 0 || ib.width <= 0) {
        return false;
    }
    *out_x = tb.x - ib.x;
    *out_w = tb.width;
    return true;
}

static uint64_t dock_ind_tick(wui_tk_widget *widget, uint64_t now_ms)
{
    dock_tab_indicator *ind = widget ? widget->userdata : NULL;
    if (!ind) {
        return 0u;
    }
    for (const wui_tk_widget *p = widget; p; p = p->parent) {
        if (wui_tk_widget_is_hidden(p)) {
            /* Clear pending transitions while hidden so collapsed docks never spin idle ticks. */
            ind->anim_pending = false;
            ind->anim_running = false;
            if ((ind->fade_pending || ind->fade_running) && ind->widget.next_sibling) {
                apply_subtree_opacity(ind->widget.next_sibling, 1.0f);
            }
            ind->fade_pending = false;
            ind->fade_running = false;
            return 0u;
        }
    }
    uint32_t t_ms = (uint32_t)now_ms;
    ind->now_ms = t_ms;
    dock_anim_slot *slot = dock_anim_slot_for(ind->ide, ind->dock);
    if (!slot) {
        return 0u;
    }

    if (ind->fade_pending) {
        wui_tk_scalar_anim_retarget(&ind->fade_anim, 0.25f, t_ms, 0u, WUI_TK_EASING_LINEAR);
        wui_tk_scalar_anim_retarget(&ind->fade_anim, 1.0f, t_ms, 140u, WUI_TK_EASING_OUT_EXPO);
        ind->fade_pending = false;
        ind->fade_running = true;
    }
    bool fade_active = false;
    if (ind->fade_running) {
        float alpha = wui_tk_scalar_anim_sample(&ind->fade_anim, t_ms);
        wui_tk_widget *content = ind->widget.next_sibling;
        if (content) {
            apply_subtree_opacity(content, alpha);
            wui_tk_widget_invalidate_flags(content, WUI_TK_WIDGET_INVALIDATE_PAINT);
        }
        if (wui_tk_scalar_anim_is_active(&ind->fade_anim, t_ms)) {
            fade_active = true;
        } else {
            if (content) {
                apply_subtree_opacity(content, 1.0f);
            }
            ind->fade_running = false;
        }
    }

    int32_t tx = 0;
    int32_t tw = 0;
    bool have_target = dock_ind_target_rect(ind, &tx, &tw);
    if (ind->anim_pending && have_target) {
        if (ind->has_prev && ind->prev_w > 0 &&
            (absf_val((float)(ind->prev_x - tx)) > 0.5f ||
             absf_val((float)(ind->prev_w - tw)) > 0.5f)) {
            wui_tk_scalar_anim_retarget(&ind->x_anim, (float)ind->prev_x, t_ms, 0u,
                                        WUI_TK_EASING_LINEAR);
            wui_tk_scalar_anim_retarget(&ind->x_anim, (float)tx, t_ms, 220u,
                                        WUI_TK_EASING_IN_OUT_CUBIC);
            wui_tk_scalar_anim_retarget(&ind->w_anim, (float)ind->prev_w, t_ms, 0u,
                                        WUI_TK_EASING_LINEAR);
            wui_tk_scalar_anim_retarget(&ind->w_anim, (float)tw, t_ms, 220u,
                                        WUI_TK_EASING_IN_OUT_CUBIC);
            ind->anim_running = true;
        } else {
            ind->anim_running = false;
            slot->last_x = tx;
            slot->last_w = tw;
            slot->has_prev = true;
        }
        ind->anim_pending = false;
        wui_tk_widget_invalidate_flags(&ind->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    } else if (!ind->anim_running && have_target) {
        slot->last_x = tx;
        slot->last_w = tw;
        slot->has_prev = true;
    }

    bool glide_active = false;
    if (ind->anim_running) {
        float cx = wui_tk_scalar_anim_sample(&ind->x_anim, t_ms);
        float cw = wui_tk_scalar_anim_sample(&ind->w_anim, t_ms);
        slot->last_x = (int32_t)(cx + (cx >= 0.0f ? 0.5f : -0.5f));
        slot->last_w = (int32_t)(cw + 0.5f);
        slot->has_prev = true;
        wui_tk_widget_invalidate_flags(&ind->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
        if (wui_tk_scalar_anim_is_active(&ind->x_anim, t_ms) ||
            wui_tk_scalar_anim_is_active(&ind->w_anim, t_ms)) {
            glide_active = true;
        } else {
            if (have_target) {
                slot->last_x = tx;
                slot->last_w = tw;
            }
            ind->anim_running = false;
        }
    }

    if (glide_active || fade_active || ind->anim_pending) {
        return now_ms + 16u;
    }
    return 0u;
}

static void dock_ind_paint(const wui_tk_widget *widget, wui_tk_paint_context *paint)
{
    const dock_tab_indicator *ind = widget ? widget->userdata : NULL;
    if (!ind || !paint) {
        return;
    }
    wui_tk_rect2i lb = wui_tk_paint_bounds(paint);
    if (lb.width <= 0 || lb.height <= 0) {
        return;
    }
    int32_t rx = 0;
    int32_t rw = 0;
    bool valid = false;
    if (ind->anim_running) {
        float cx = wui_tk_scalar_anim_sample(&ind->x_anim, ind->now_ms);
        float cw = wui_tk_scalar_anim_sample(&ind->w_anim, ind->now_ms);
        rx = (int32_t)(cx + (cx >= 0.0f ? 0.5f : -0.5f));
        rw = (int32_t)(cw + 0.5f);
        valid = rw > 0;
    } else if (ind->anim_pending && ind->has_prev && ind->prev_w > 0) {
        rx = ind->prev_x;
        rw = ind->prev_w;
        valid = true;
    } else if (dock_ind_target_rect(ind, &rx, &rw)) {
        dock_anim_slot *slot = dock_anim_slot_for(ind->ide, ind->dock);
        if (slot) {
            slot->last_x = rx;
            slot->last_w = rw;
            slot->has_prev = true;
        }
        valid = true;
    }
    if (!valid || rw <= 0) {
        return;
    }
    if (rx < 0) {
        rw += rx;
        rx = 0;
    }
    if (rx + rw > lb.width) {
        rw = lb.width - rx;
    }
    if (rw <= 0) {
        return;
    }
    wui_tk_color accent = (ind->ide && ind->ide->theme)
        ? ind->ide->theme->accent
        : wui_tk_rgb(97, 175, 239);
    wui_tk_paint_rect(paint, (wui_tk_rect2i){ rx, 0, rw, lb.height }, accent);
}

static const wui_tk_widget_ops WSAP_DOCK_INDICATOR_OPS = {
    .name = "wsap_dock_tab_indicator",
    .measure = dock_ind_measure,
    .style_changed = dock_ind_style_changed,
    .tick = dock_ind_tick,
    .paint = dock_ind_paint,
};

static dock_tab_indicator *add_dock_tab_indicator(wsap_ide *ide, wui_tk_widget *parent,
                                                  int dock, size_t active_idx,
                                                  const dock_anim_slot *slot,
                                                  bool active_changed,
                                                  bool should_fade)
{
    dock_tab_indicator *ind = calloc(1u, sizeof(*ind));
    if (!ind) {
        return NULL;
    }
    ind->ide = ide;
    ind->dock = dock;
    ind->active_idx = active_idx;
    ind->has_prev = slot->has_prev;
    ind->prev_x = slot->last_x;
    ind->prev_w = slot->last_w;
    ind->anim_pending = (slot->has_prev && active_changed);
    ind->fade_pending = should_fade;
    wui_tk_widget_init(&ind->widget, &WSAP_DOCK_INDICATOR_OPS, ind);
    /* Let wui_tk_widget_destroy() retire and free ind after dispatch completes. */
    ind->widget.impl.owns_storage = true;
    wui_tk_widget_set_pointer_transparent(&ind->widget, true);
    wui_tk_widget_set_fixed_size(&ind->widget, (wui_tk_vec2i){ 0, 2 });
    ind->widget.style.flex_shrink = 0.0f;
    ind->widget.style.has_flags |= WUI_TK_CSS_HAS_FLEX_SHRINK;
    if (!wui_tk_widget_add_child(parent, &ind->widget)) {
        wui_tk_widget_destroy(&ind->widget);
        return NULL;
    }
    return ind;
}

static wui_tk_button *add_btn(wui_tk_widget *parent, const char *text,
                              const char *cls, wui_tk_button_click_fn fn,
                              void *ud, uintptr_t tag)
{
    wui_tk_button *b = wui_tk_button_new(parent, text);
    if (!b) {
        return NULL;
    }
    wui_tk_widget *bw = wui_tk_button_widget(b);
    if (cls) {
        wui_tk_widget_set_class(bw, cls);
    }
    bw->userdata = (void *)tag;
    if (fn) {
        wui_tk_button_on_click(b, fn, ud);
    }
    return b;
}

static wui_tk_button *add_svg_btn(wui_tk_widget *parent, const char *label,
                                  wui_tk_svg_icon_id icon, const char *cls,
                                  const char *tooltip, wui_tk_button_click_fn fn,
                                  void *ud, uintptr_t tag)
{
    wui_tk_button *b = add_btn(parent, label, cls ? cls : "ide-icon-btn",
                               fn, ud, tag);
    if (!b) {
        return NULL;
    }
    wui_tk_button_set_icon(b, icon);
    if (tooltip && tooltip[0] && (!label || strcmp(tooltip, label))) {
        wui_tk_widget_set_tooltip(wui_tk_button_widget(b), tooltip);
    }
    return b;
}

static void add_dock_tab_icon(wui_tk_widget *parent, wui_tk_svg_icon_id icon,
                              const char *label, bool active)
{
    const char *cls = active ? "ide-icon-btn ide-dock-tab-icon active"
                             : "ide-icon-btn ide-dock-tab-icon";
    wui_tk_button *b = add_svg_btn(parent, label, icon, cls, NULL, NULL, NULL, 0u);
    if (b) wui_tk_widget_set_pointer_transparent(wui_tk_button_widget(b), true);
}

static void add_empty_state(wui_tk_widget *parent, const char *msg)
{
    wui_tk_widget *box = wui_tk_column_new(parent);
    if (!box) {
        return;
    }
    wui_tk_widget_set_class(box, "ide-empty-state");
    wui_tk_label_new(box, msg);
}

static void add_section_title(wui_tk_widget *parent, const char *title)
{
    wui_tk_label *lbl = wui_tk_label_new(parent, title);
    if (lbl) {
        wui_tk_widget_set_class(wui_tk_label_widget(lbl), "ide-section-title");
    }
}

static void jump_active_editor_line(wsap_ide *ide, uint32_t line_1, uint32_t col_1)
{
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    if (!ev || !ev->doc) {
        return;
    }
    const struct editor_text *text = editor_document_text(ev->doc);
    uint32_t count = editor_text_line_count(text);
    if (count == 0u) {
        return;
    }
    uint32_t line_0 = line_1 > 0u ? line_1 - 1u : 0u;
    if (line_0 >= count) {
        line_0 = count - 1u;
    }
    struct editor_line li = { 0 };
    if (!editor_text_line(text, line_0, &li)) {
        return;
    }
    uint64_t col_0 = col_1 > 0u ? (uint64_t)(col_1 - 1u) : 0u;
    if (col_0 > li.length) {
        col_0 = li.length;
    }
    uint64_t off = li.start + col_0;
    wsap_cursors_set(&ev->cursors, off, off);
    wsap_editor_view_scroll_to_caret(ev);
    wui_tk_widget_invalidate_flags(&ev->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    ide->focus_part = WSAP_FOCUS_EDITOR;
    wsap_ide_update_statusbar(ide);
}

static void dispatch_btn_cb(wui_tk_button *btn, void *ud)
{
    wsap_ide *ide = ud;
    wsap_action_id id = (wsap_action_id)(uintptr_t)wui_tk_button_widget(btn)->userdata;
    wsap_dispatch_action(ide, id, NULL);
}

static wui_tk_widget *find_tab_custom_root(wsap_pane_node *node, wsap_item_kind kind)
{
    if (!node) {
        return NULL;
    }
    if (node->pane) {
        for (size_t i = 0u; i < node->pane->tab_count; i++) {
            wsap_tab *t = node->pane->tabs[i];
            if (t && t->kind == kind && t->custom_root) {
                return t->custom_root;
            }
        }
        return NULL;
    }
    wui_tk_widget *w = find_tab_custom_root(node->first, kind);
    return w ? w : find_tab_custom_root(node->second, kind);
}

static void sync_editor_settings_tree(const wsap_ide *ide, wsap_pane_node *node)
{
    if (!node) {
        return;
    }
    if (node->pane) {
        for (size_t i = 0u; i < node->pane->tab_count; i++) {
            wsap_tab *t = node->pane->tabs[i];
            if (!t) {
                continue;
            }
            if (t->editor) {
                t->editor->tab_size = ide->settings.tab_size ? ide->settings.tab_size : 4u;
                t->editor->soft_tabs = ide->settings.soft_tabs;
                t->editor->soft_wrap = ide->settings.soft_wrap;
                t->editor->line_numbers = ide->settings.line_numbers;
                t->editor->show_inlay_hints = ide->settings.inlay_hints;
                wsap_editor_view_set_font_size(t->editor, (int)ide->settings.buffer_font_size);
            }
            if (t->term_view) {
                wsap_terminal_view_set_font_size(t->term_view, (int)ide->settings.buffer_font_size);
            }
        }
        return;
    }
    sync_editor_settings_tree(ide, node->first);
    sync_editor_settings_tree(ide, node->second);
}

static void apply_layout_settings(wsap_ide *ide)
{
    if (!ide) {
        return;
    }
    if (ide->dock_left) {
        wui_tk_widget_set_fixed_size(
            ide->dock_left, (wui_tk_vec2i){ (int)ide->settings.left_dock_width, 0 });
        wui_tk_widget_set_hidden(ide->dock_left, !ide->settings.left_dock_open);
    }
    if (ide->dock_right) {
        wui_tk_widget_set_fixed_size(
            ide->dock_right, (wui_tk_vec2i){ (int)ide->settings.right_dock_width, 0 });
        wui_tk_widget_set_hidden(ide->dock_right, !ide->settings.right_dock_open);
    }
    if (ide->dock_bottom) {
        wui_tk_widget_set_fixed_size(
            ide->dock_bottom, (wui_tk_vec2i){ 0, (int)ide->settings.bottom_dock_height });
        wui_tk_widget_set_hidden(ide->dock_bottom, !ide->settings.bottom_dock_open);
    }
}

static void sync_all_settings(wsap_ide *ide)
{
    if (!ide) {
        return;
    }
    sync_editor_settings_tree(ide, ide->pane_root);
    for (size_t i = 0u; i < ide->dock_term_count; i++) {
        if (ide->dock_terms[i].view) {
            wsap_terminal_view_set_font_size(ide->dock_terms[i].view,
                                             (int)ide->settings.buffer_font_size);
        }
    }
    apply_layout_settings(ide);
    wsap_ide_update_statusbar(ide);
}

/* --- Left dock tab switching and panels --- */

typedef struct dock_header_tab_ctx {
    wsap_ide *ide;
    wsap_dock_panel_id panel_id;
    int src_dock;
    bool pressed;
    bool started_dnd;
} dock_header_tab_ctx;

typedef struct dock_close_ctx {
    wsap_ide *ide;
    int dock;
} dock_close_ctx;

static void free_ud_cb(wui_tk_widget *widget, void *ud)
{
    (void)widget;
    free(ud);
}

static bool dock_header_tab_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    dock_header_tab_ctx *ctx = ud;
    if (!ctx || !ctx->ide || !ev) {
        return false;
    }
    wsap_ide *ide = ctx->ide;
    wsap_dock_panel_id panel_id = ctx->panel_id;
    if (ev->kind == WUI_TK_EVENT_POINTER) {
        const wui_tk_pointer_event *p = &ev->data.pointer;
        if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
            ctx->pressed = true;
            ctx->started_dnd = false;
            if (ide->dnd) {
                wsap_dnd_payload payload = { 0 };
                payload.kind = WSAP_DND_DOCK_PANEL;
                payload.dock_panel_id = (int)panel_id;
                payload.src_dock = ctx->src_dock;
                copy_str(payload.label, sizeof(payload.label), wsap_dock_panel_title(panel_id));
                payload.icon_id = dock_panel_icon(panel_id);
                wui_tk_rect2i bounds = wui_tk_widget_bounds(widget);
                payload.origin_rect = bounds;
                wsap_dnd_begin_candidate(ide->dnd, &payload, p->pos, bounds);
                ctx->started_dnd = true;
            }
            wui_tk_widget_capture_pointer(widget);
            return true;
        }
    }
    bool clicked = false;
    if (!finish_dnd_candidate_event(ide, widget, ev, &ctx->pressed, &ctx->started_dnd, &clicked)) {
        return false;
    }
    if (clicked) {
        wsap_ide_activate_dock_panel(ide, panel_id);
        if (panel_id == WSAP_PANEL_TERMINAL && ide->dock_term_view) {
            ide->focus_part = WSAP_FOCUS_TERMINAL;
            wui_tk_widget_focus(&ide->dock_term_view->widget);
        }
    }
    return true;
}

static void close_dock_btn_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    dock_close_ctx *ctx = ud;
    if (!ctx || !ctx->ide) {
        return;
    }
    wsap_ide *ide = ctx->ide;
    int dock = ctx->dock;
    if (dock == WSAP_DOCK_LEFT) {
        ide->settings.left_dock_open = false;
        if (ide->dock_left) wui_tk_widget_set_hidden(ide->dock_left, true);
    } else if (dock == WSAP_DOCK_RIGHT) {
        ide->settings.right_dock_open = false;
        if (ide->dock_right) wui_tk_widget_set_hidden(ide->dock_right, true);
    } else {
        ide->settings.bottom_dock_open = false;
        if (ide->dock_bottom) wui_tk_widget_set_hidden(ide->dock_bottom, true);
    }
    ide->focus_part = WSAP_FOCUS_EDITOR;
    wsap_editor_view *aev = wsap_ide_active_editor(ide);
    if (aev) {
        wui_tk_widget_focus(&aev->widget);
    }
    wsap_ide_update_statusbar(ide);
}

/* Project panel callbacks */

typedef struct panel_action_ctx {
    wsap_ide *ide;
    void (*run)(wsap_ide *ide);
} panel_action_ctx;

static void panel_action_btn_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    panel_action_ctx *ctx = ud;
    if (ctx && ctx->ide && ctx->run) {
        ctx->run(ctx->ide);
    }
}

static wui_tk_button *add_panel_action_btn(wui_tk_widget *parent, const char *label,
                                           wui_tk_svg_icon_id icon, const char *cls,
                                           const char *tooltip, void (*run)(wsap_ide *ide),
                                           wsap_ide *ide)
{
    if (!run) {
        return NULL;
    }
    panel_action_ctx *ctx = calloc(1u, sizeof(*ctx));
    if (!ctx) {
        return NULL;
    }
    ctx->ide = ide;
    ctx->run = run;
    wui_tk_button *b = add_svg_btn(parent, label, icon, cls, tooltip,
                                   panel_action_btn_cb, ctx, 0u);
    if (!b) {
        free(ctx);
        return NULL;
    }
    wui_tk_widget_set_destroy_observer(wui_tk_button_widget(b), free_ud_cb, ctx);
    return b;
}

static void project_refresh_action(wsap_ide *ide)
{
    if (ide->project) {
        wsap_project_refresh(ide->project);
    }
    rebuild_panel_dock(ide, WSAP_PANEL_FILES);
}

static void project_collapse_all_action(wsap_ide *ide)
{
    if (ide->project) {
        wsap_project_collapse_all(ide->project);
    }
    ide->left_scroll_y[WSAP_LEFT_PROJECT] = 0;
    dock_anim_slot *slot = dock_anim_slot_for(
        ide, wsap_ide_dock_of_panel(ide, WSAP_PANEL_FILES));
    if (slot) {
        slot->scroll_y[WSAP_PANEL_FILES] = 0;
    }
    rebuild_panel_dock(ide, WSAP_PANEL_FILES);
}

static void project_close_folder_action(wsap_ide *ide)
{
    wsap_ide_close_folder(ide, 0u);
}

static void project_clear_marks_action(wsap_ide *ide)
{
    if (ide->project) {
        wsap_project_clear_marks(ide->project);
    }
    rebuild_panel_dock(ide, WSAP_PANEL_FILES);
}

typedef struct project_row_ctx {
    wsap_ide *ide;
    size_t idx;
    bool pressed;
    bool started_dnd;
} project_row_ctx;

static void project_row_ctx_free(wui_tk_widget *widget, void *ud)
{
    (void)widget;
    free(ud);
}

static bool project_row_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    project_row_ctx *ctx = ud;
    if (!ctx || !ctx->ide || !ev) {
        return false;
    }
    wsap_ide *ide = ctx->ide;
    size_t idx = ctx->idx;
    if (ev->kind == WUI_TK_EVENT_POINTER) {
        const wui_tk_pointer_event *p = &ev->data.pointer;
        if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_SECONDARY) {
            ide->project_selected = idx;
            ide->focus_part = WSAP_FOCUS_PROJECT_PANEL;
            wsap_panels_open_project_context_menu(ide, p->pos);
            return true;
        }
        if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
            if (!ide->project) return false;
            const wsap_project_entry *e = wsap_project_entry_get(ide->project, idx);
            if (!e) return false;
            ctx->pressed = true;
            ctx->started_dnd = begin_file_dnd_candidate(
                ide, widget, e->path, e->name, e->is_dir, e->is_expanded, p->pos);
            wui_tk_widget_capture_pointer(widget);
            return true;
        }
    }
    bool clicked = false;
    if (!finish_dnd_candidate_event(ide, widget, ev, &ctx->pressed, &ctx->started_dnd, &clicked)) {
        return false;
    }
    if (clicked && ide->project) {
        const wsap_project_entry *e = wsap_project_entry_get(ide->project, idx);
        if (!e) return true;
        ide->project_selected = idx;
        ide->focus_part = WSAP_FOCUS_PROJECT_PANEL;
        if (e->is_dir) {
            wsap_project_toggle_expanded(ide->project, idx);
            rebuild_panel_dock(ide, WSAP_PANEL_FILES);
        } else if (e->path) {
            wsap_ide_open_file(ide, e->path, 0u, 0u);
            /* Update active row classes in place to keep tree scroll position and avoid rebuild flicker. */
            if (ide->dock_left_list) {
                size_t row_i = 0u;
                for (wui_tk_widget *child = ide->dock_left_list->first_child;
                     child != NULL; child = child->next_sibling, row_i++) {
                    wui_tk_widget_set_class(child, row_i == idx
                                            ? "ide-tree-row active"
                                            : "ide-tree-row");
                }
            }
        }
    }
    return true;
}

static uint32_t lookup_git_flags(const wsap_git_status_entry *entries, size_t count,
                                 const char *workdir, const char *abs_path, bool is_dir)
{
    if (!entries || count == 0u || !workdir || !abs_path) return 0u;
    size_t wlen = strlen(workdir);
    const char *rel = abs_path;
    if (strncmp(abs_path, workdir, wlen) == 0) {
        rel = abs_path + wlen;
        while (*rel == '/') rel++;
    }
    if (!rel[0]) return 0u;
    size_t rlen = strlen(rel);
    uint32_t flags = 0u;
    for (size_t i = 0u; i < count; i++) {
        const char *gp = entries[i].path;
        if (!gp) continue;
        if (strcmp(gp, rel) == 0) {
            return entries[i].status_flags;
        }
        if (is_dir && strncmp(gp, rel, rlen) == 0 && gp[rlen] == '/') {
            flags |= entries[i].status_flags;
        }
    }
    return flags;
}

static void build_left_project(wsap_ide *ide, wui_tk_widget *parent)
{
    const char *root_title = (ide->project && wsap_project_root_count(ide->project) > 0u)
        ? basename_of(wsap_project_root_path(ide->project, 0u))
        : "Project";

    wui_tk_widget *hdr = wui_tk_row_new(parent);
    wui_tk_widget_set_class(hdr, "ide-tree-hdr");
    wui_tk_label *tl = wui_tk_label_new(hdr, root_title);
    if (tl) {
        wui_tk_widget_set_class(wui_tk_label_widget(tl), "ide-tree-title");
    }
    size_t marked_count = ide->project ? wsap_project_marked_count(ide->project) : 0u;
    if (marked_count > 0u) {
        char mbuf[32];
        snprintf(mbuf, sizeof(mbuf), "%zu marked", marked_count);
        wui_tk_label *ml = wui_tk_label_new(hdr, mbuf);
        if (ml) {
            wui_tk_widget_set_class(wui_tk_label_widget(ml), "ide-tree-badge-mod");
        }
        add_panel_action_btn(hdr, "Clear Marks", WUI_TK_SVG_CLOSE, "ide-icon-btn",
                             "Clear Marks", project_clear_marks_action, ide);
    }
    add_svg_btn(hdr, "New File", WUI_TK_SVG_FILE_PLUS, "ide-icon-btn", "New File",
                dispatch_btn_cb, ide,
                (uintptr_t)WSAP_ACT_PROJECT_PANEL_NEW_FILE);
    add_svg_btn(hdr, "New Directory", WUI_TK_SVG_FOLDER_PLUS, "ide-icon-btn",
                "New Directory", dispatch_btn_cb, ide,
                (uintptr_t)WSAP_ACT_PROJECT_PANEL_NEW_DIRECTORY);
    add_panel_action_btn(hdr, "Refresh", WUI_TK_SVG_REFRESH, "ide-icon-btn",
                         "Refresh Explorer", project_refresh_action, ide);
    add_panel_action_btn(hdr, "Collapse All", WUI_TK_SVG_COLLAPSE, "ide-icon-btn",
                         "Collapse Folders", project_collapse_all_action, ide);
    if (ide->project && wsap_project_root_count(ide->project) > 0u) {
        add_panel_action_btn(hdr, "Close Folder", WUI_TK_SVG_FOLDER_MINUS,
                             "ide-icon-btn", "Close Folder",
                             project_close_folder_action, ide);
    }

    wui_tk_widget *list = wui_tk_column_new(parent);
    wui_tk_widget_set_class(list, "ide-scroll-list");
    ide->dock_left_list = list;

    size_t count = ide->project ? wsap_project_entry_count(ide->project) : 0u;
    if (count == 0u) {
        wui_tk_widget *empty = wui_tk_column_new(list);
        if (empty) {
            wui_tk_widget_set_class(empty, "ide-empty-state");
            wui_tk_label_new(empty, "No folder open");
            add_btn(empty, "Open Folder", "ide-btn-accent", dispatch_btn_cb, ide,
                    (uintptr_t)WSAP_ACT_WORKSPACE_OPEN);
        }
        return;
    }

    wsap_git_status_entry *git_entries = NULL;
    size_t git_count = 0u;
    const char *wd = NULL;
    if (ide->git) {
        wd = wsap_git_workdir(ide->git);
        (void)wsap_git_status(ide->git, &git_entries, &git_count);
    }

    for (size_t i = 0u; i < count; i++) {
        const wsap_project_entry *e = wsap_project_entry_get(ide->project, i);
        if (!e) {
            continue;
        }
        const char *cls = (i == ide->project_selected) ? "ide-tree-row active" : "ide-tree-row";
        wui_tk_widget *row = wui_tk_row_new(list);
        if (!row) continue;
        wui_tk_widget_set_class(row, cls);
        project_row_ctx *ctx = calloc(1u, sizeof(*ctx));
        if (ctx) {
            ctx->ide = ide;
            ctx->idx = i;
            wui_tk_widget_set_event_handler(row, project_row_event_cb, ctx);
            wui_tk_widget_set_destroy_observer(row, project_row_ctx_free, ctx);
        }

        uint32_t guides = e->depth <= 10u ? e->depth : 10u;
        for (uint32_t g = 0u; g < guides; g++) {
            wui_tk_widget *gw = wui_tk_row_new(row);
            if (gw) wui_tk_widget_set_class(gw, "ide-tree-guide");
        }

        uint32_t gflags = lookup_git_flags(git_entries, git_count, wd, e->path, e->is_dir);
        const char *lbl_cls = e->is_dir ? "ide-tree-dir" : "ide-tree-label";
        const char *badge_txt = NULL;
        const char *badge_cls = "ide-tree-badge";
        wui_tk_color dir_tint = ide->theme ? ide->theme->fg_muted : wui_tk_rgb(140, 148, 160);
        if (gflags & WSAP_GIT_STATUS_CONFLICTED) {
            lbl_cls = "ide-tree-git-del";
            badge_txt = "!";
            badge_cls = "ide-tree-badge-del";
            if (ide->theme) dir_tint = ide->theme->git_deleted;
        } else if (e->is_dir) {
            /* Directories prefer modified over deleted so active work does not look like an error. */
            if (gflags & (WSAP_GIT_STATUS_UNSTAGED | WSAP_GIT_STATUS_STAGED)) {
                lbl_cls = "ide-tree-git-mod";
                if (ide->theme) dir_tint = ide->theme->git_modified;
            } else if (gflags & WSAP_GIT_STATUS_UNTRACKED) {
                lbl_cls = "ide-tree-git-add";
                if (ide->theme) dir_tint = ide->theme->git_added;
            } else if (gflags & WSAP_GIT_STATUS_DELETED) {
                lbl_cls = "ide-tree-git-del";
                if (ide->theme) dir_tint = ide->theme->git_deleted;
            }
        } else if (gflags & WSAP_GIT_STATUS_DELETED) {
            lbl_cls = "ide-tree-git-del";
            badge_txt = "D";
            badge_cls = "ide-tree-badge-del";
        } else if (gflags & (WSAP_GIT_STATUS_UNSTAGED | WSAP_GIT_STATUS_STAGED)) {
            lbl_cls = "ide-tree-git-mod";
            badge_txt = (gflags & WSAP_GIT_STATUS_UNSTAGED) ? "M" : "S";
            badge_cls = "ide-tree-badge-mod";
        } else if (gflags & WSAP_GIT_STATUS_UNTRACKED) {
            lbl_cls = "ide-tree-git-add";
            badge_txt = "U";
            badge_cls = "ide-tree-badge-add";
        }

        if (e->is_dir) {
            wui_tk_color chev_col = ide->theme ? ide->theme->fg_muted : wui_tk_rgb(130, 136, 148);
            wsap_icon_add_widget(ide->icon_cache, row,
                                 e->is_expanded ? WSAP_ICON_CHEVRON_DOWN : WSAP_ICON_CHEVRON_RIGHT,
                                 chev_col, 12u, "ide-tree-chev");
            wsap_icon_add_folder(ide->icon_cache, ide->theme, row,
                                 e->name, e->is_expanded, dir_tint,
                                 14u, "ide-tree-icon-slot");
        } else {
            wui_tk_widget *chev_sp = wui_tk_row_new(row);
            if (chev_sp) wui_tk_widget_set_class(chev_sp, "ide-tree-chev");
            wsap_icon_add_file(ide->icon_cache, ide->theme, row, e->name,
                               14u, "ide-tree-icon-slot");
        }

        wui_tk_label *lbl = wui_tk_label_new(row, e->name ? e->name : "?");
        if (lbl) wui_tk_widget_set_class(wui_tk_label_widget(lbl), lbl_cls);

        if (e->is_marked) {
            wui_tk_label *mk = wui_tk_label_new(row, "\xe2\x80\xa2");
            if (mk) {
                wui_tk_widget_set_class(wui_tk_label_widget(mk), "ide-tree-badge-mod");
                wui_tk_widget_set_tooltip(wui_tk_label_widget(mk), "Marked");
            }
        }
        if (badge_txt && !e->is_dir) {
            wui_tk_label *bg = wui_tk_label_new(row, badge_txt);
            if (bg) wui_tk_widget_set_class(wui_tk_label_widget(bg), badge_cls);
        }
    }
    if (git_entries) {
        wsap_git_status_free(git_entries, git_count);
    }
}

/* Search panel callbacks */

static void run_project_search(wsap_ide *ide)
{
    if (!ide) {
        return;
    }
    panel_extra_state *ps = panel_extra_for(ide);
    if (!ps) {
        return;
    }
    if (ide->dock_search_input) {
        copy_str(ide->project_search_query, sizeof(ide->project_search_query),
                 wui_tk_input_text(ide->dock_search_input));
    }
    if (ps->search_job) {
        wsap_search_job_destroy(ps->search_job);
        ps->search_job = NULL;
    }
    ps->search_running = false;
    ps->search_cancelling = false;
    ps->search_cancelled = false;
    ps->search_truncated = false;
    ps->search_gen++;
    if (ps->search_gen == 0u) {
        ps->search_gen = 1u;
    }

    wsap_search_project_hits_free(ide->project_hits, ide->project_hit_count);
    ide->project_hits = NULL;
    ide->project_hit_count = 0u;
    ps->search_group_count = 0u;

    if (!ide->project_search_query[0]) {
        rebuild_panel_dock(ide, WSAP_PANEL_SEARCH);
        return;
    }
    wsap_search_history_push(&ide->search_history, ide->project_search_query);

    size_t root_count = ide->project ? wsap_project_root_count(ide->project) : 0u;
    size_t iter_count = root_count > 0u ? root_count : 1u;
    const char **roots = calloc(iter_count, sizeof(*roots));
    if (roots) {
        for (size_t r = 0u; r < iter_count; r++) {
            roots[r] = root_count > 0u ? wsap_project_root_path(ide->project, r) : ".";
        }
        ps->search_job = wsap_search_job_start(roots, iter_count,
                                               ide->project_search_query,
                                               &ide->search_opts,
                                               WSAP_MAX_SEARCH_HITS,
                                               ps->search_gen);
        free(roots);
    }
    if (ps->search_job) {
        ps->search_running = true;
        wake_panel_async_ticker(ide, ps);
        rebuild_panel_dock(ide, WSAP_PANEL_SEARCH);
        focus_dock_search_input(ide);
        return;
    }

    /* Synchronous fallback if worker thread creation fails. */
    wsap_project_search_hit *merged = NULL;
    size_t total = 0u;
    char err[160] = { 0 };
    for (size_t r = 0u; r < iter_count && total < WSAP_MAX_SEARCH_HITS; r++) {
        const char *root = root_count > 0u ? wsap_project_root_path(ide->project, r) : ".";
        wsap_project_search_hit *hits = NULL;
        size_t count = 0u;
        size_t rem = (WSAP_MAX_SEARCH_HITS - total) + 1u;
        if (!wsap_search_project(root, ide->project_search_query, &ide->search_opts,
                                 rem, NULL, &hits, &count, err, sizeof(err))) {
            if (err[0]) {
                wsap_ide_show_toast(ide, err, NULL);
            }
            continue;
        }
        if (total + count > WSAP_MAX_SEARCH_HITS) {
            size_t keep = WSAP_MAX_SEARCH_HITS - total;
            ps->search_truncated = true;
            for (size_t k = keep; k < count; k++) {
                free(hits[k].path);
                free(hits[k].preview);
            }
            count = keep;
        }
        if (count > 0u) {
            wsap_project_search_hit *nm = realloc(merged, (total + count) * sizeof(*nm));
            if (!nm) {
                wsap_search_project_hits_free(hits, count);
                break;
            }
            merged = nm;
            memcpy(merged + total, hits, count * sizeof(*hits));
            total += count;
        }
        free(hits);
    }
    ide->project_hits = merged;
    ide->project_hit_count = total;
    uint8_t def_collapsed = ps->search_groups_expanded ? 0u : 1u;
    memset(ps->search_group_collapsed, def_collapsed, sizeof(ps->search_group_collapsed));
    ps->search_group_count = 0u;
    rebuild_panel_dock(ide, WSAP_PANEL_SEARCH);
    /* Rebuilding replaces the focused search input; restore focus so shortcuts keep routing. */
    focus_dock_search_input(ide);
}

static size_t collect_unique_search_files(const wsap_ide *ide,
                                          const panel_extra_state *ps,
                                          const char **out_paths,
                                          size_t *out_counts,
                                          size_t cap)
{
    size_t gcount = 0u;
    for (size_t i = 0u; i < ide->project_hit_count; i++) {
        const char *p = ide->project_hits[i].path;
        if (!search_hit_matches_globs(ide, ps, p)) {
            continue;
        }
        size_t found = gcount;
        for (size_t g = 0u; g < gcount; g++) {
            if (strcmp(out_paths[g], p) == 0) {
                found = g;
                break;
            }
        }
        if (found == gcount) {
            if (gcount >= cap) {
                continue;
            }
            out_paths[gcount] = p;
            if (out_counts) {
                out_counts[gcount] = 1u;
            }
            gcount++;
        } else if (out_counts) {
            out_counts[found]++;
        }
    }
    return gcount;
}

static void search_replace_change_cb(wui_tk_input *in, void *ud)
{
    panel_extra_state *ps = panel_extra_for((wsap_ide *)ud);
    if (!ps) {
        return;
    }
    copy_str(ps->search_replace_query, sizeof(ps->search_replace_query),
             wui_tk_input_text(in));
}

static void search_include_change_cb(wui_tk_input *in, void *ud)
{
    panel_extra_state *ps = panel_extra_for((wsap_ide *)ud);
    if (!ps) {
        return;
    }
    copy_str(ps->search_include_glob, sizeof(ps->search_include_glob),
             wui_tk_input_text(in));
}

static void search_exclude_change_cb(wui_tk_input *in, void *ud)
{
    panel_extra_state *ps = panel_extra_for((wsap_ide *)ud);
    if (!ps) {
        return;
    }
    copy_str(ps->search_exclude_glob, sizeof(ps->search_exclude_glob),
             wui_tk_input_text(in));
}

static void search_glob_submit_cb(wui_tk_input *in, void *ud)
{
    (void)in;
    rebuild_panel_dock((wsap_ide *)ud, WSAP_PANEL_SEARCH);
}

static void search_replace_all_confirmed_cb(void *ud)
{
    wsap_ide *ide = ud;
    if (!ide || !ide->project_search_query[0]) {
        return;
    }
    panel_extra_state *ps = panel_extra_for(ide);
    if (!ps) {
        return;
    }
    const char *files[WSAP_MAX_SEARCH_GROUPS];
    size_t fcount = collect_unique_search_files(ide, ps, files, NULL, WSAP_MAX_SEARCH_GROUPS);
    size_t total_replaced = 0u;
    size_t files_changed = 0u;
    size_t files_failed = 0u;
    char err[160] = { 0 };

    for (size_t i = 0u; i < fcount; i++) {
        const char *path = files[i];
        wsap_tab *tab = find_editor_tab_by_path(ide, path);
        if (tab && tab->editor && tab->editor->doc) {
            if (tab->editor->read_only) {
                files_failed++;
                continue;
            }
            const struct editor_text *txt = editor_document_text(tab->editor->doc);
            size_t len = 0u;
            char *src = editor_text_dup(txt, &len);
            if (!src) {
                files_failed++;
                continue;
            }
            size_t out_len = 0u;
            size_t out_count = 0u;
            err[0] = '\0';
            char *dst = wsap_search_replace_all(src, len, ide->project_search_query,
                                                ps->search_replace_query, &ide->search_opts,
                                                &out_len, &out_count, err, sizeof(err));
            free(src);
            if (!dst) {
                if (err[0]) {
                    wsap_ide_show_toast(ide, err, NULL);
                    return;
                }
                files_failed++;
                continue;
            }
            if (out_count > 0u) {
                editor_document_break_undo(tab->editor->doc);
                if (editor_document_replace(tab->editor->doc, 0u, len, dst, out_len)) {
                    uint64_t caret = 0u;
                    const struct wsap_cursor *pc = wsap_cursors_primary_const(&tab->editor->cursors);
                    if (pc) {
                        caret = pc->head < out_len ? pc->head : out_len;
                    }
                    wsap_cursors_set(&tab->editor->cursors, caret, caret);
                    wsap_editor_view_reparse(tab->editor, true);
                    wui_tk_widget_invalidate_flags(&tab->editor->widget,
                                                   WUI_TK_WIDGET_INVALIDATE_PAINT);
                    total_replaced += out_count;
                    files_changed++;
                } else {
                    files_failed++;
                }
            }
            free(dst);
            continue;
        }

        struct stat st;
        if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) ||
            (uint64_t)st.st_size > WSAP_SEARCH_MAX_FILE_BYTES) {
            files_failed++;
            continue;
        }
        FILE *f = fopen(path, "rb");
        if (!f) {
            files_failed++;
            continue;
        }
        size_t sz = (size_t)st.st_size;
        char *src = malloc(sz + 1u);
        if (!src) {
            fclose(f);
            files_failed++;
            continue;
        }
        size_t got = sz > 0u ? fread(src, 1u, sz, f) : 0u;
        fclose(f);
        src[got] = '\0';
        size_t probe = got < 4096u ? got : 4096u;
        if (memchr(src, '\0', probe) != NULL) {
            free(src);
            continue;
        }
        size_t out_len = 0u;
        size_t out_count = 0u;
        err[0] = '\0';
        char *dst = wsap_search_replace_all(src, got, ide->project_search_query,
                                            ps->search_replace_query, &ide->search_opts,
                                            &out_len, &out_count, err, sizeof(err));
        free(src);
        if (!dst) {
            if (err[0]) {
                wsap_ide_show_toast(ide, err, NULL);
                return;
            }
            files_failed++;
            continue;
        }
        if (out_count > 0u) {
            if (write_file_atomic(path, dst, out_len)) {
                total_replaced += out_count;
                files_changed++;
            } else {
                files_failed++;
            }
        }
        free(dst);
    }

    run_project_search(ide);
    char msg[160];
    if (files_failed > 0u) {
        snprintf(msg, sizeof(msg), "Replaced %zu match%s in %zu file%s (%zu skipped)",
                 total_replaced, total_replaced == 1u ? "" : "es",
                 files_changed, files_changed == 1u ? "" : "s", files_failed);
    } else {
        snprintf(msg, sizeof(msg), "Replaced %zu match%s in %zu file%s",
                 total_replaced, total_replaced == 1u ? "" : "es",
                 files_changed, files_changed == 1u ? "" : "s");
    }
    wsap_ide_show_toast(ide, msg, NULL);
}

static void search_replace_all_btn_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    wsap_ide *ide = ud;
    if (!ide || !ide->project_search_query[0]) {
        wsap_ide_show_toast(ide, "Enter a search query", NULL);
        return;
    }
    panel_extra_state *ps = panel_extra_for(ide);
    if (!ps) {
        return;
    }
    const char *files[WSAP_MAX_SEARCH_GROUPS];
    size_t fcount = collect_unique_search_files(ide, ps, files, NULL, WSAP_MAX_SEARCH_GROUPS);
    if (fcount == 0u) {
        wsap_ide_show_toast(ide, "No matching files to replace", NULL);
        return;
    }
    char msg[220];
    snprintf(msg, sizeof(msg), "Replace matches across %zu file%s?",
             fcount, fcount == 1u ? "" : "s");
    wsap_modals_confirm_action(ide, "Replace in Files", msg, "Replace All",
                               search_replace_all_confirmed_cb, ide);
}

static void search_replace_submit_cb(wui_tk_input *in, void *ud)
{
    (void)in;
    search_replace_all_btn_cb(NULL, ud);
}

static void search_input_change_cb(wui_tk_input *in, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide) {
        return;
    }
    copy_str(ide->project_search_query, sizeof(ide->project_search_query),
             wui_tk_input_text(in));
    panel_extra_state *ps = panel_extra_for(ide);
    if (ps) {
        ps->search_cancelled = false;
    }
}

static void search_input_submit_cb(wui_tk_input *in, void *ud)
{
    (void)in;
    run_project_search((wsap_ide *)ud);
}

static void search_go_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    run_project_search((wsap_ide *)ud);
}

static void search_cancel_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    wsap_ide *ide = ud;
    if (!ide) {
        return;
    }
    panel_extra_state *ps = panel_extra_for(ide);
    if (!ps || !ps->search_job || ps->search_cancelling) {
        return;
    }
    wsap_search_job_cancel(ps->search_job);
    ps->search_cancelling = true;
    rebuild_panel_dock(ide, WSAP_PANEL_SEARCH);
    focus_dock_search_input(ide);
}

typedef struct search_opt_ctx {
    wsap_ide *ide;
    void (*toggle)(wsap_ide *ide, panel_extra_state *ps);
} search_opt_ctx;

static void search_toggle_case(wsap_ide *ide, panel_extra_state *ps)
{
    (void)ps;
    ide->search_opts.case_sensitive = !ide->search_opts.case_sensitive;
}

static void search_toggle_word(wsap_ide *ide, panel_extra_state *ps)
{
    (void)ps;
    ide->search_opts.whole_word = !ide->search_opts.whole_word;
}

static void search_toggle_regex(wsap_ide *ide, panel_extra_state *ps)
{
    (void)ps;
    ide->search_opts.regex = !ide->search_opts.regex;
}

static void search_toggle_ignored(wsap_ide *ide, panel_extra_state *ps)
{
    (void)ps;
    ide->search_opts.include_ignored = !ide->search_opts.include_ignored;
}

static void search_toggle_filters(wsap_ide *ide, panel_extra_state *ps)
{
    (void)ps;
    ide->project_search_show_filters = !ide->project_search_show_filters;
}

static void search_toggle_groups(wsap_ide *ide, panel_extra_state *ps)
{
    bool next_exp = !ps->search_groups_expanded;
    ps->search_groups_expanded = next_exp;
    ide->project_search_expand_all = next_exp;
    ps->search_last_expand_flag = next_exp;
    memset(ps->search_group_collapsed, next_exp ? 0u : 1u,
           sizeof(ps->search_group_collapsed));
}

static void search_opt_click_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    search_opt_ctx *ctx = ud;
    if (!ctx || !ctx->ide || !ctx->toggle) {
        return;
    }
    panel_extra_state *ps = panel_extra_for(ctx->ide);
    if (!ps) {
        return;
    }
    ps->search_cancelled = false;
    ctx->toggle(ctx->ide, ps);
    rebuild_panel_dock(ctx->ide, WSAP_PANEL_SEARCH);
}

static wui_tk_button *add_search_opt_btn(wui_tk_widget *parent, const char *label,
                                         bool as_icon, wui_tk_svg_icon_id icon,
                                         bool active, const char *tooltip,
                                         void (*toggle)(wsap_ide *ide, panel_extra_state *ps),
                                         wsap_ide *ide)
{
    search_opt_ctx *ctx = calloc(1u, sizeof(*ctx));
    if (!ctx) {
        return NULL;
    }
    ctx->ide = ide;
    ctx->toggle = toggle;
    const char *cls = as_icon
        ? (active ? "ide-icon-btn active" : "ide-icon-btn")
        : (active ? "ide-btn-accent" : "ide-btn-compact");
    wui_tk_button *b = add_btn(parent, label, cls, search_opt_click_cb, ctx, 0u);
    if (!b) {
        free(ctx);
        return NULL;
    }
    wui_tk_widget *bw = wui_tk_button_widget(b);
    if (as_icon) {
        wui_tk_button_set_icon(b, icon);
    }
    if (tooltip && tooltip[0]) {
        wui_tk_widget_set_tooltip(bw, tooltip);
    }
    wui_tk_widget_set_destroy_observer(bw, free_ud_cb, ctx);
    return b;
}

typedef struct search_group_ctx {
    wsap_ide *ide;
    size_t group_idx;
    char *path;
    bool pressed;
    bool started_dnd;
} search_group_ctx;

static void search_group_ctx_free(wui_tk_widget *widget, void *ud)
{
    (void)widget;
    search_group_ctx *ctx = ud;
    if (!ctx) {
        return;
    }
    free(ctx->path);
    free(ctx);
}

static bool search_group_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    search_group_ctx *ctx = ud;
    if (!ctx || !ctx->ide || !ev) {
        return false;
    }
    wsap_ide *ide = ctx->ide;
    size_t gidx = ctx->group_idx;
    if (ev->kind == WUI_TK_EVENT_POINTER) {
        const wui_tk_pointer_event *p = &ev->data.pointer;
        if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
            ctx->pressed = true;
            ctx->started_dnd = begin_file_dnd_candidate(
                ide, widget, ctx->path, basename_of(ctx->path), false, false, p->pos);
            wui_tk_widget_capture_pointer(widget);
            return true;
        }
    }
    bool clicked = false;
    if (!finish_dnd_candidate_event(ide, widget, ev, &ctx->pressed, &ctx->started_dnd, &clicked)) {
        return false;
    }
    if (clicked && gidx < WSAP_MAX_SEARCH_GROUPS) {
        panel_extra_state *ps = panel_extra_for(ide);
        if (ps) {
            ps->search_group_collapsed[gidx] = ps->search_group_collapsed[gidx] ? 0u : 1u;
            rebuild_panel_dock(ide, WSAP_PANEL_SEARCH);
        }
    }
    return true;
}

static bool search_row_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    project_row_ctx *ctx = ud;
    if (!ctx || !ctx->ide || !ev) {
        return false;
    }
    wsap_ide *ide = ctx->ide;
    size_t idx = ctx->idx;
    if (ev->kind == WUI_TK_EVENT_POINTER) {
        const wui_tk_pointer_event *p = &ev->data.pointer;
        if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
            if (idx >= ide->project_hit_count) {
                return false;
            }
            const wsap_project_search_hit *h = &ide->project_hits[idx];
            ctx->pressed = true;
            ctx->started_dnd = begin_file_dnd_candidate(
                ide, widget, h->path, basename_of(h->path), false, false, p->pos);
            wui_tk_widget_capture_pointer(widget);
            return true;
        }
    }
    bool clicked = false;
    if (!finish_dnd_candidate_event(ide, widget, ev, &ctx->pressed, &ctx->started_dnd, &clicked)) {
        return false;
    }
    if (clicked && idx < ide->project_hit_count) {
        const wsap_project_search_hit *h = &ide->project_hits[idx];
        if (h->path) {
            wsap_ide_open_file(ide, h->path, h->line, h->col);
        }
    }
    return true;
}

static void build_left_search(wsap_ide *ide, wui_tk_widget *parent)
{
    panel_extra_state *ps = panel_extra_for(ide);
    if (!ps) {
        return;
    }
    (void)harvest_search_job(ide, ps, false);
    if (ide->project_search_expand_all != ps->search_last_expand_flag) {
        ps->search_last_expand_flag = ide->project_search_expand_all;
        ps->search_groups_expanded = ide->project_search_expand_all;
        memset(ps->search_group_collapsed, ide->project_search_expand_all ? 0u : 1u,
               sizeof(ps->search_group_collapsed));
    }

    wui_tk_widget *row = wui_tk_row_new(parent);
    wui_tk_widget_set_class(row, "ide-search-bar");
    wui_tk_input *in = wui_tk_input_new(row, ide->project_search_query);
    wui_tk_input_set_placeholder(in, "Search in project...");
    wui_tk_input_on_change(in, search_input_change_cb, ide);
    wui_tk_input_on_submit(in, search_input_submit_cb, ide);
    ide->dock_search_input = in;
    add_svg_btn(row, "Search", WUI_TK_SVG_SEARCH, "ide-icon-btn", "Search",
                search_go_cb, ide, 0u);
    if (ps->search_running) {
        add_svg_btn(row, ps->search_cancelling ? "Cancelling Search" : "Cancel Search",
                    WUI_TK_SVG_CLOSE, "ide-icon-btn", "Cancel Search",
                    search_cancel_cb, ide, 0u);
    }

    wui_tk_widget *repl_row = wui_tk_row_new(parent);
    wui_tk_widget_set_class(repl_row, "ide-search-bar");
    wui_tk_input *rin = wui_tk_input_new(repl_row, ps->search_replace_query);
    wui_tk_input_set_placeholder(rin, "Replace with...");
    wui_tk_input_on_change(rin, search_replace_change_cb, ide);
    wui_tk_input_on_submit(rin, search_replace_submit_cb, ide);
    add_btn(repl_row, "Replace All", "ide-btn-compact", search_replace_all_btn_cb, ide, 0u);

    wui_tk_widget *opts = wui_tk_row_new(parent);
    wui_tk_widget_set_class(opts, "ide-dock-header");
    add_search_opt_btn(opts, "Aa", false, WUI_TK_SVG_NONE,
                       ide->search_opts.case_sensitive, "Case Sensitive",
                       search_toggle_case, ide);
    add_search_opt_btn(opts, "W", false, WUI_TK_SVG_NONE,
                       ide->search_opts.whole_word, "Whole Word",
                       search_toggle_word, ide);
    add_search_opt_btn(opts, ".*", false, WUI_TK_SVG_NONE,
                       ide->search_opts.regex, "Regular Expression",
                       search_toggle_regex, ide);
    add_search_opt_btn(opts, "Ignored", false, WUI_TK_SVG_NONE,
                       ide->search_opts.include_ignored, "Include Ignored Files",
                       search_toggle_ignored, ide);

    wui_tk_widget *view_opts = wui_tk_row_new(parent);
    wui_tk_widget_set_class(view_opts, "ide-dock-header");
    add_search_opt_btn(view_opts, "Filters", true, WUI_TK_SVG_FILTER,
                       ide->project_search_show_filters, "Show Include/Exclude Globs",
                       search_toggle_filters, ide);
    add_search_opt_btn(view_opts,
                       ps->search_groups_expanded ? "Collapse All" : "Expand All",
                       true,
                       ps->search_groups_expanded ? WUI_TK_SVG_COLLAPSE : WUI_TK_SVG_EXPAND,
                       false, "Toggle File Groups", search_toggle_groups, ide);

    if (ide->project_search_show_filters) {
        wui_tk_widget *inc_row = wui_tk_row_new(parent);
        wui_tk_widget_set_class(inc_row, "ide-search-bar");
        wui_tk_input *iin = wui_tk_input_new(inc_row, ps->search_include_glob);
        wui_tk_input_set_placeholder(iin, "Include (e.g. *.c, *.h)");
        wui_tk_input_on_change(iin, search_include_change_cb, ide);
        wui_tk_input_on_submit(iin, search_glob_submit_cb, ide);

        wui_tk_widget *exc_row = wui_tk_row_new(parent);
        wui_tk_widget_set_class(exc_row, "ide-search-bar");
        wui_tk_input *ein = wui_tk_input_new(exc_row, ps->search_exclude_glob);
        wui_tk_input_set_placeholder(ein, "Exclude (e.g. build/*, *.o)");
        wui_tk_input_on_change(ein, search_exclude_change_cb, ide);
        wui_tk_input_on_submit(ein, search_glob_submit_cb, ide);
    }

    wui_tk_widget *list = wui_tk_column_new(parent);
    wui_tk_widget_set_class(list, "ide-scroll-list");
    assign_left_list(ide, list, WSAP_PANEL_SEARCH);

    if (ps->search_running) {
        wake_panel_async_ticker(ide, ps);
        add_empty_state(list, ps->search_cancelling
            ? "Cancelling search..." : "Searching across project roots...");
        return;
    }

    if (ide->project_hit_count == 0u) {
        add_empty_state(list, ps->search_cancelled
            ? "Search cancelled"
            : (ide->project_search_query[0] ? "No matches found" : "Enter a search query"));
        return;
    }

    const char *group_paths[WSAP_MAX_SEARCH_GROUPS];
    size_t group_counts[WSAP_MAX_SEARCH_GROUPS];
    size_t group_count = collect_unique_search_files(ide, ps, group_paths, group_counts,
                                                     WSAP_MAX_SEARCH_GROUPS);
    ps->search_group_count = group_count;

    size_t visible_hits = 0u;
    for (size_t g = 0u; g < group_count; g++) {
        visible_hits += group_counts[g];
    }
    if (visible_hits == 0u) {
        add_empty_state(list, "No matches match active filters");
        return;
    }

    char summary[128];
    snprintf(summary, sizeof(summary), "%zu result%s in %zu file%s%s",
             visible_hits, visible_hits == 1u ? "" : "s",
             group_count, group_count == 1u ? "" : "s",
             ps->search_truncated ? " (truncated)" : "");
    add_section_title(list, summary);

    wui_tk_color chev_col = ide->theme ? ide->theme->fg_muted : wui_tk_rgb(130, 136, 148);
    for (size_t g = 0u; g < group_count; g++) {
        const char *gpath = group_paths[g];
        bool collapsed = (ps->search_group_collapsed[g] != 0u);

        wui_tk_widget *grow = wui_tk_row_new(list);
        if (!grow) {
            continue;
        }
        wui_tk_widget_set_class(grow, "ide-tree-row");
        search_group_ctx *gctx = calloc(1u, sizeof(*gctx));
        if (gctx) {
            gctx->ide = ide;
            gctx->group_idx = g;
            gctx->path = strdup(gpath);
            wui_tk_widget_set_event_handler(grow, search_group_event_cb, gctx);
            wui_tk_widget_set_destroy_observer(grow, search_group_ctx_free, gctx);
        }
        wsap_icon_add_widget(ide->icon_cache, grow,
                             collapsed ? WSAP_ICON_CHEVRON_RIGHT : WSAP_ICON_CHEVRON_DOWN,
                             chev_col, 12u, "ide-tree-chev");
        wsap_icon_add_file(ide->icon_cache, ide->theme, grow, gpath, 14u, "ide-row-icon");
        wui_tk_label *glbl = wui_tk_label_new(grow, basename_of(gpath));
        if (glbl) {
            wui_tk_widget_set_class(wui_tk_label_widget(glbl), "ide-tree-dir");
        }
        char cnt_buf[24];
        snprintf(cnt_buf, sizeof(cnt_buf), "%zu", group_counts[g]);
        wui_tk_label *clbl = wui_tk_label_new(grow, cnt_buf);
        if (clbl) {
            wui_tk_widget_set_class(wui_tk_label_widget(clbl), "ide-tree-badge");
        }

        if (collapsed) {
            continue;
        }
        for (size_t i = 0u; i < ide->project_hit_count; i++) {
            const wsap_project_search_hit *h = &ide->project_hits[i];
            if (!h->path || strcmp(h->path, gpath) != 0) {
                continue;
            }
            wui_tk_widget *hrow = wui_tk_row_new(list);
            if (!hrow) {
                continue;
            }
            wui_tk_widget_set_class(hrow, "ide-row");
            project_row_ctx *ctx = calloc(1u, sizeof(*ctx));
            if (ctx) {
                ctx->ide = ide;
                ctx->idx = i;
                wui_tk_widget_set_event_handler(hrow, search_row_event_cb, ctx);
                wui_tk_widget_set_destroy_observer(hrow, project_row_ctx_free, ctx);
            }
            wui_tk_widget *indent = wui_tk_row_new(hrow);
            if (indent) {
                wui_tk_widget_set_class(indent, "ide-tree-guide");
            }
            char label[320];
            snprintf(label, sizeof(label), "%u:%u  %.180s",
                     h->line, h->col, h->preview ? h->preview : "");
            wui_tk_label *lbl = wui_tk_label_new(hrow, label);
            if (lbl) {
                wui_tk_widget_set_class(wui_tk_label_widget(lbl), "ide-tree-label");
            }
        }
    }
}

/* Git panel callbacks */

static const char *git_status_badge(uint32_t flags)
{
    if (flags & WSAP_GIT_STATUS_CONFLICTED) return "C";
    if (flags & WSAP_GIT_STATUS_DELETED) return "D";
    if (flags & WSAP_GIT_STATUS_RENAMED) return "R";
    /* Check untracked before new: libgit2 status sets both flags for untracked files. */
    if (flags & WSAP_GIT_STATUS_UNTRACKED) return "U";
    if (flags & WSAP_GIT_STATUS_NEW) return "A";
    if (flags & WSAP_GIT_STATUS_MODIFIED) return "M";
    if (flags & WSAP_GIT_STATUS_STAGED) return "S";
    return " ";
}

static void git_tab_cb(wui_tk_button *btn, void *ud)
{
    wsap_ide *ide = ud;
    ide->git_tab = (int)(uintptr_t)wui_tk_button_widget(btn)->userdata;
    rebuild_panel_dock(ide, WSAP_PANEL_GIT);
}

static void git_commit_change_cb(wui_tk_input *in, void *ud)
{
    wsap_ide *ide = ud;
    copy_str(ide->git_commit_msg, sizeof(ide->git_commit_msg), wui_tk_input_text(in));
}

static void git_do_commit(wsap_ide *ide, bool amend)
{
    if (!ide->git) {
        return;
    }
    if (ide->dock_commit_input) {
        copy_str(ide->git_commit_msg, sizeof(ide->git_commit_msg),
                 wui_tk_input_text(ide->dock_commit_input));
    }
    if (!ide->git_commit_msg[0] && !amend) {
        wsap_ide_show_toast(ide, "Enter a commit message", NULL);
        return;
    }
    char hash[41] = { 0 };
    wsap_git_err err = wsap_git_commit(ide->git, ide->git_commit_msg, amend, hash);
    if (err == WSAP_GIT_OK) {
        ide->git_commit_msg[0] = '\0';
        char msg[96];
        snprintf(msg, sizeof(msg), "%s %.10s", amend ? "Amended" : "Committed", hash);
        wsap_ide_show_toast(ide, msg, NULL);
    } else {
        wsap_ide_show_toast(ide, wsap_git_last_error(ide->git), NULL);
    }
    wsap_ide_refresh_git_for_active(ide);
    rebuild_panel_dock(ide, WSAP_PANEL_GIT);
    wsap_ide_update_statusbar(ide);
}

static void git_commit_cb(wui_tk_button *btn, void *ud)
{
    git_do_commit((wsap_ide *)ud, wui_tk_button_widget(btn)->userdata != NULL);
}

static void git_commit_submit_cb(wui_tk_input *in, void *ud)
{
    (void)in;
    git_do_commit((wsap_ide *)ud, false);
}

static void git_bulk_cb(wui_tk_button *btn, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide->git) {
        return;
    }
    int op = (int)(uintptr_t)wui_tk_button_widget(btn)->userdata;
    if (op >= 2) {
        panel_extra_state *ps = panel_extra_for(ide);
        if (!ps) {
            return;
        }
        if (ps->git_job) {
            wsap_ide_show_toast(ide, "Git operation already running", NULL);
            return;
        }
        wsap_git_async_op aop = (op == 2) ? WSAP_GIT_ASYNC_PUSH
                              : (op == 3) ? WSAP_GIT_ASYNC_PULL
                              : WSAP_GIT_ASYNC_FETCH;
        ps->git_job = wsap_git_async_start(ide->git, aop, NULL, NULL);
        if (ps->git_job) {
            wake_panel_async_ticker(ide, ps);
            rebuild_panel_dock(ide, WSAP_PANEL_GIT);
            return;
        }
        wsap_ide_show_toast(ide, "Failed to start Git operation", NULL);
        return;
    }
    wsap_git_err err = (op == 0) ? wsap_git_stage_all(ide->git)
                                 : wsap_git_unstage_all(ide->git);
    if (err != WSAP_GIT_OK) {
        wsap_ide_show_toast(ide, wsap_git_last_error(ide->git), NULL);
    }
    wsap_ide_refresh_git_for_active(ide);
    rebuild_panel_dock(ide, WSAP_PANEL_GIT);
    wsap_ide_update_statusbar(ide);
}

typedef struct git_sec_ctx {
    wsap_ide *ide;
    int sec;
} git_sec_ctx;

static bool git_sec_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    (void)widget;
    git_sec_ctx *ctx = ud;
    if (!ctx || !ctx->ide || !ev || ev->kind != WUI_TK_EVENT_POINTER) {
        return false;
    }
    const wui_tk_pointer_event *p = &ev->data.pointer;
    if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
        if (ctx->sec >= 0 && ctx->sec < 3) {
            panel_extra_state *ps = panel_extra_for(ctx->ide);
            if (ps) {
                ps->git_sec_collapsed[ctx->sec] = !ps->git_sec_collapsed[ctx->sec];
                rebuild_panel_dock(ctx->ide, WSAP_PANEL_GIT);
            }
        }
        return true;
    }
    return false;
}

typedef struct git_hunk_ctx {
    wsap_ide *ide;
    char *rel_path;
    bool staged;
    bool untracked;
    size_t hunk_idx;
} git_hunk_ctx;

static void git_hunk_ctx_free(wui_tk_widget *widget, void *ud)
{
    (void)widget;
    git_hunk_ctx *ctx = ud;
    if (!ctx) {
        return;
    }
    free(ctx->rel_path);
    free(ctx);
}

static wui_tk_button *add_git_btn(wui_tk_widget *parent, const char *label,
                                  const char *cls, wui_tk_button_click_fn cb,
                                  wsap_ide *ide, const char *rel_path,
                                  bool staged, bool untracked, size_t hunk_idx,
                                  const char *tooltip)
{
    git_hunk_ctx *ctx = calloc(1u, sizeof(*ctx));
    if (!ctx) {
        return NULL;
    }
    ctx->ide = ide;
    ctx->rel_path = rel_path ? strdup(rel_path) : NULL;
    ctx->staged = staged;
    ctx->untracked = untracked;
    ctx->hunk_idx = hunk_idx;
    if (rel_path && !ctx->rel_path) {
        free(ctx);
        return NULL;
    }
    wui_tk_button *btn = add_btn(parent, label, cls, cb, ctx, 0u);
    if (!btn) {
        free(ctx->rel_path);
        free(ctx);
        return NULL;
    }
    wui_tk_widget *bw = wui_tk_button_widget(btn);
    if (tooltip && tooltip[0]) {
        wui_tk_widget_set_tooltip(bw, tooltip);
    }
    wui_tk_widget_set_destroy_observer(bw, git_hunk_ctx_free, ctx);
    return btn;
}

static void reload_open_editor_path(wsap_ide *ide, const char *abs_path)
{
    if (!ide || !abs_path || !abs_path[0]) {
        return;
    }
    wsap_tab *tab = find_editor_tab_by_path(ide, abs_path);
    if (tab && tab->editor && tab->editor->doc &&
        editor_document_reload(tab->editor->doc)) {
        uint64_t nlen = editor_text_length(editor_document_text(tab->editor->doc));
        const struct wsap_cursor *pc = wsap_cursors_primary_const(&tab->editor->cursors);
        uint64_t caret = (pc && pc->head < nlen) ? pc->head : nlen;
        wsap_cursors_set(&tab->editor->cursors, caret, caret);
        wsap_editor_view_reparse(tab->editor, true);
        wui_tk_widget_invalidate_flags(&tab->editor->widget,
                                       WUI_TK_WIDGET_INVALIDATE_PAINT);
    }
}

static void git_refresh_panel_and_status(wsap_ide *ide)
{
    wsap_ide_refresh_git_for_active(ide);
    rebuild_panel_dock(ide, WSAP_PANEL_GIT);
    wsap_ide_update_statusbar(ide);
}

static void git_stage_toggle_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    git_hunk_ctx *ctx = ud;
    if (!ctx || !ctx->ide || !ctx->ide->git || !ctx->rel_path || !ctx->rel_path[0]) {
        return;
    }
    wsap_ide *ide = ctx->ide;
    wsap_git_err err = ctx->staged
        ? wsap_git_unstage_file(ide->git, ctx->rel_path)
        : wsap_git_stage_file(ide->git, ctx->rel_path);
    if (err != WSAP_GIT_OK) {
        wsap_ide_show_toast(ide, wsap_git_last_error(ide->git), NULL);
    }
    git_refresh_panel_and_status(ide);
}

static void git_open_diff_path(wsap_ide *ide, size_t idx, const char *rel_path, bool staged)
{
    if (!ide || !ide->git || !rel_path || !rel_path[0]) {
        return;
    }
    ide->git_selected = idx;
    wsap_git_diff diff = { 0 };
    wsap_git_err err = wsap_git_diff_file(ide->git, rel_path, staged, &diff);
    char title[160];
    snprintf(title, sizeof(title), "%s: %.116s",
             staged ? "Staged" : "Diff", basename_of(rel_path));
    if (err == WSAP_GIT_OK && diff.patch && diff.patch[0]) {
        wsap_tab *tab = wsap_ide_open_special_tab(ide, WSAP_ITEM_DIFF, title, NULL);
        if (tab && tab->editor && tab->editor->doc) {
            tab->editor->read_only = false;
            editor_document_insert(tab->editor->doc, 0u, diff.patch, strlen(diff.patch));
            tab->editor->read_only = true;
            wsap_editor_view_reparse(tab->editor, true);
            wui_tk_widget_invalidate_flags(&tab->editor->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
        }
    } else {
        wsap_ide_show_toast(ide, err == WSAP_GIT_OK ? "No diff output" : wsap_git_last_error(ide->git), NULL);
    }
    wsap_git_diff_free(&diff);
    rebuild_panel_dock(ide, WSAP_PANEL_GIT);
}

typedef struct git_row_ctx {
    wsap_ide *ide;
    size_t idx;
    char *path;
    char *rel_path;
    bool staged;
    bool pressed;
    bool started_dnd;
} git_row_ctx;

static void git_row_ctx_free(wui_tk_widget *widget, void *ud)
{
    (void)widget;
    git_row_ctx *ctx = ud;
    if (!ctx) {
        return;
    }
    free(ctx->path);
    free(ctx->rel_path);
    free(ctx);
}

static void git_expand_btn_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    git_hunk_ctx *ctx = ud;
    if (!ctx || !ctx->ide || !ctx->rel_path) {
        return;
    }
    panel_extra_state *ps = panel_extra_for(ctx->ide);
    if (!ps) {
        return;
    }
    bool same = ps->git_expanded_valid &&
                ps->git_expanded_staged == ctx->staged &&
                strcmp(ps->git_expanded_rel, ctx->rel_path) == 0;
    if (same) {
        ps->git_expanded_valid = false;
        ps->git_expanded_rel[0] = '\0';
    } else {
        ps->git_expanded_valid = true;
        ps->git_expanded_staged = ctx->staged;
        copy_str(ps->git_expanded_rel, sizeof(ps->git_expanded_rel), ctx->rel_path);
    }
    rebuild_panel_dock(ctx->ide, WSAP_PANEL_GIT);
}

static bool git_row_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    git_row_ctx *ctx = ud;
    if (!ctx || !ctx->ide || !ev) {
        return false;
    }
    wsap_ide *ide = ctx->ide;
    size_t idx = ctx->idx;
    if (ev->kind == WUI_TK_EVENT_POINTER) {
        const wui_tk_pointer_event *p = &ev->data.pointer;
        if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
            ctx->pressed = true;
            ctx->started_dnd = begin_file_dnd_candidate(
                ide, widget, ctx->path, basename_of(ctx->path), false, false, p->pos);
            wui_tk_widget_capture_pointer(widget);
            return true;
        }
    }
    bool clicked = false;
    if (!finish_dnd_candidate_event(ide, widget, ev, &ctx->pressed, &ctx->started_dnd, &clicked)) {
        return false;
    }
    if (clicked && ctx->rel_path) {
        git_open_diff_path(ide, idx, ctx->rel_path, ctx->staged);
    }
    return true;
}

static void git_branches_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    wsap_ide *ide = ud;
    if (ide) {
        ide->git_picker_tab = 0;
        wsap_modals_open(ide, WSAP_MODAL_BRANCHES);
    }
}

static void git_stash_save_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    wsap_ide *ide = ud;
    if (!ide || !ide->git) {
        return;
    }
    if (ide->dock_commit_input) {
        copy_str(ide->git_commit_msg, sizeof(ide->git_commit_msg),
                 wui_tk_input_text(ide->dock_commit_input));
    }
    const char *msg = ide->git_commit_msg[0] ? ide->git_commit_msg : NULL;
    wsap_git_err err = wsap_git_stash_save(ide->git, msg, true);
    if (err == WSAP_GIT_OK) {
        if (msg) {
            ide->git_commit_msg[0] = '\0';
        }
        wsap_ide_show_toast(ide, "Saved changes to stash", NULL);
    } else {
        wsap_ide_show_toast(ide, wsap_git_last_error(ide->git), NULL);
    }
    git_refresh_panel_and_status(ide);
}

static void git_discard_confirmed_cb(void *ud)
{
    wsap_ide *ide = ud;
    if (!ide || !ide->git) {
        return;
    }
    panel_extra_state *ps = panel_extra_for(ide);
    if (!ps || !ps->pending_discard_rel[0]) {
        return;
    }
    bool ok = false;
    if (ps->pending_discard_untracked) {
        ok = ide->project && ps->pending_discard_abs[0] &&
             wsap_project_trash(ide->project, ps->pending_discard_abs);
        wsap_ide_show_toast(ide, ok ? "Moved untracked file to trash"
                                    : "Failed to trash untracked file", NULL);
    } else if (ps->pending_discard_is_hunk) {
        wsap_git_err err = wsap_git_discard_hunk(ide->git, ps->pending_discard_rel,
                                                 ps->pending_discard_hunk_idx);
        ok = (err == WSAP_GIT_OK);
        if (ok) {
            reload_open_editor_path(ide, ps->pending_discard_abs);
            wsap_ide_show_toast(ide, "Discarded hunk", NULL);
        } else {
            wsap_ide_show_toast(ide, wsap_git_last_error(ide->git), NULL);
        }
    } else {
        wsap_git_err err = wsap_git_restore_file(ide->git, ps->pending_discard_rel);
        ok = (err == WSAP_GIT_OK);
        if (ok) {
            reload_open_editor_path(ide, ps->pending_discard_abs);
            wsap_ide_show_toast(ide, "Discarded file changes", NULL);
        } else {
            wsap_ide_show_toast(ide, wsap_git_last_error(ide->git), NULL);
        }
    }
    ps->pending_discard_rel[0] = '\0';
    ps->pending_discard_abs[0] = '\0';
    ps->pending_discard_untracked = false;
    ps->pending_discard_is_hunk = false;
    ps->pending_discard_hunk_idx = 0u;
    git_refresh_panel_and_status(ide);
}

static void queue_git_discard_confirm(git_hunk_ctx *ctx, bool is_hunk)
{
    if (!ctx || !ctx->ide || !ctx->ide->git || !ctx->rel_path || !ctx->rel_path[0]) {
        return;
    }
    wsap_ide *ide = ctx->ide;
    const char *rel = ctx->rel_path;
    const char *wd = wsap_git_workdir(ide->git);
    panel_extra_state *ps = panel_extra_for(ide);
    if (!ps) {
        return;
    }
    copy_str(ps->pending_discard_rel, sizeof(ps->pending_discard_rel), rel);
    ps->pending_discard_abs[0] = '\0';
    if (wd && wd[0]) {
        join_abs_path(ps->pending_discard_abs, sizeof(ps->pending_discard_abs), wd, rel);
    }
    ps->pending_discard_untracked = ctx->untracked;
    ps->pending_discard_is_hunk = is_hunk;
    ps->pending_discard_hunk_idx = ctx->hunk_idx;
    char msg[260];
    if (ctx->untracked) {
        snprintf(msg, sizeof(msg), "Move untracked file \"%s\" to trash?",
                 basename_of(rel));
    } else if (is_hunk) {
        snprintf(msg, sizeof(msg),
                 "Discard hunk %zu in \"%s\"? This cannot be undone.",
                 ctx->hunk_idx + 1u, basename_of(rel));
    } else {
        snprintf(msg, sizeof(msg),
                 "Discard changes in \"%s\"? This cannot be undone.",
                 basename_of(rel));
    }
    wsap_modals_confirm_action(ide,
                               ctx->untracked ? "Trash Untracked File"
                               : is_hunk ? "Discard Hunk" : "Discard Changes",
                               msg,
                               ctx->untracked ? "Trash" : "Discard",
                               git_discard_confirmed_cb, ide);
}

static void git_discard_click_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    queue_git_discard_confirm((git_hunk_ctx *)ud, false);
}

static void git_hunk_stage_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    git_hunk_ctx *ctx = ud;
    if (!ctx || !ctx->ide || !ctx->ide->git || !ctx->rel_path) {
        return;
    }
    wsap_git_err err = wsap_git_stage_hunk(ctx->ide->git, ctx->rel_path, ctx->hunk_idx);
    if (err != WSAP_GIT_OK) {
        wsap_ide_show_toast(ctx->ide, wsap_git_last_error(ctx->ide->git), NULL);
    }
    git_refresh_panel_and_status(ctx->ide);
}

static void git_hunk_unstage_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    git_hunk_ctx *ctx = ud;
    if (!ctx || !ctx->ide || !ctx->ide->git || !ctx->rel_path) {
        return;
    }
    wsap_git_err err = wsap_git_unstage_hunk(ctx->ide->git, ctx->rel_path, ctx->hunk_idx);
    if (err != WSAP_GIT_OK) {
        wsap_ide_show_toast(ctx->ide, wsap_git_last_error(ctx->ide->git), NULL);
    }
    git_refresh_panel_and_status(ctx->ide);
}

static void git_hunk_discard_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    queue_git_discard_confirm((git_hunk_ctx *)ud, true);
}

static void add_git_hunk_preview(wsap_ide *ide, wui_tk_widget *list,
                                 const char *rel_path, bool staged, bool untracked)
{
    wsap_git_diff diff = { 0 };
    wsap_git_err err = wsap_git_diff_file(ide->git, rel_path, staged, &diff);
    if (err != WSAP_GIT_OK || !diff.patch || !diff.patch[0]) {
        wsap_git_diff_free(&diff);
        wui_tk_label *el = wui_tk_label_new(list, "No inline diff available");
        if (el) {
            wui_tk_widget_set_class(wui_tk_label_widget(el), "ide-row ide-row-muted");
        }
        return;
    }

    const char *p = diff.patch;
    size_t hidx = 0u;
    while (*p) {
        const char *hdr_end = strchr(p, '\n');
        size_t hdr_len = hdr_end ? (size_t)(hdr_end - p) : strlen(p);
        if (hdr_len >= 3u && p[0] == '@' && p[1] == '@' && p[2] == ' ') {
            size_t clean_len = hdr_len;
            if (clean_len > 0u && p[clean_len - 1u] == '\r') {
                clean_len--;
            }
            char full_hdr[192];
            size_t cp = clean_len < sizeof(full_hdr) - 1u ? clean_len : sizeof(full_hdr) - 1u;
            memcpy(full_hdr, p, cp);
            full_hdr[cp] = '\0';

            char short_hdr[64];
            const char *close_at = strstr(full_hdr + 3, " @@");
            size_t slen = close_at ? (size_t)((close_at + 3) - full_hdr) : cp;
            if (slen >= sizeof(short_hdr)) {
                slen = sizeof(short_hdr) - 1u;
            }
            memcpy(short_hdr, full_hdr, slen);
            short_hdr[slen] = '\0';

            wui_tk_widget *hrow = wui_tk_row_new(list);
            if (hrow) {
                wui_tk_widget_set_class(hrow, "ide-row");
                wui_tk_widget_set_tooltip(hrow, full_hdr);
                wui_tk_label *hl = wui_tk_label_new(hrow, short_hdr);
                if (hl) {
                    wui_tk_widget_set_class(wui_tk_label_widget(hl), "ide-row-muted");
                }
                wui_tk_widget *sp = wui_tk_row_new(hrow);
                if (sp) {
                    wui_tk_widget_set_class(sp, "ide-spacer");
                }
                if (staged) {
                    add_git_btn(hrow, "Unstage", "ide-btn-compact", git_hunk_unstage_cb,
                                ide, rel_path, true, false, hidx, "Unstage Hunk");
                } else {
                    add_git_btn(hrow, "Stage", "ide-btn-compact", git_hunk_stage_cb,
                                ide, rel_path, false, untracked, hidx, "Stage Hunk");
                    add_git_btn(hrow, "Discard", "ide-btn-compact", git_hunk_discard_cb,
                                ide, rel_path, false, untracked, hidx,
                                untracked ? "Move Untracked File to Trash" : "Discard Hunk");
                }
            }

            wui_tk_widget *code = wui_tk_column_new(list);
            if (code) {
                wui_tk_widget_set_class(code, "ide-diag-code");
            }
            p = hdr_end ? hdr_end + 1 : p + hdr_len;
            size_t shown = 0u;
            size_t omitted = 0u;
            while (*p) {
                if (strncmp(p, "@@ ", 3u) == 0 || strncmp(p, "diff --git ", 11u) == 0) {
                    break;
                }
                const char *lend = strchr(p, '\n');
                size_t llen = lend ? (size_t)(lend - p) : strlen(p);
                size_t lclean = llen;
                if (lclean > 0u && p[lclean - 1u] == '\r') {
                    lclean--;
                }
                if (code && shown < 24u) {
                    char lbuf[128];
                    size_t lcp = lclean < sizeof(lbuf) - 1u ? lclean : sizeof(lbuf) - 1u;
                    memcpy(lbuf, p, lcp);
                    lbuf[lcp] = '\0';
                    const char *lcls = (lcp > 0u && lbuf[0] == '+') ? "ide-tree-git-add"
                                     : (lcp > 0u && lbuf[0] == '-') ? "ide-tree-git-del"
                                     : "ide-row-muted";
                    wui_tk_label *ll = wui_tk_label_new(code, lbuf);
                    if (ll) {
                        wui_tk_widget_set_class(wui_tk_label_widget(ll), lcls);
                    }
                    shown++;
                } else {
                    omitted++;
                }
                p = lend ? lend + 1 : p + llen;
            }
            if (code && omitted > 0u) {
                char mbuf[48];
                snprintf(mbuf, sizeof(mbuf), "... %zu more lines", omitted);
                wui_tk_label *ml = wui_tk_label_new(code, mbuf);
                if (ml) {
                    wui_tk_widget_set_class(wui_tk_label_widget(ml), "ide-row-muted");
                }
            }
            hidx++;
            continue;
        }
        p = hdr_end ? hdr_end + 1 : p + hdr_len;
    }

    if (hidx == 0u) {
        wui_tk_label *el = wui_tk_label_new(list, "No inline hunks");
        if (el) {
            wui_tk_widget_set_class(wui_tk_label_widget(el), "ide-row ide-row-muted");
        }
    }
    wsap_git_diff_free(&diff);
}

static void add_git_status_row(wsap_ide *ide, wui_tk_widget *list,
                               const char *wd, const wsap_git_status_entry *ent,
                               size_t idx, bool staged, bool untracked)
{
    const char *path = ent->path ? ent->path : "";
    panel_extra_state *ps = panel_extra_for(ide);
    bool expanded = ps && ps->git_expanded_valid &&
                    ps->git_expanded_staged == staged &&
                    path[0] && strcmp(ps->git_expanded_rel, path) == 0;
    wui_tk_widget *row = wui_tk_row_new(list);
    if (!row) {
        return;
    }
    wui_tk_widget_set_class(row, idx == ide->git_selected ? "ide-tree-row active" : "ide-tree-row");
    git_row_ctx *ctx = calloc(1u, sizeof(*ctx));
    if (ctx) {
        ctx->ide = ide;
        ctx->idx = idx;
        ctx->staged = staged;
        if (path[0]) {
            ctx->rel_path = strdup(path);
        }
        if (wd && wd[0] && path[0] && (ent->status_flags & WSAP_GIT_STATUS_DELETED) == 0u) {
            char abs_path[PATH_MAX];
            join_abs_path(abs_path, sizeof(abs_path), wd, path);
            if (abs_path[0]) {
                ctx->path = strdup(abs_path);
            }
        }
        wui_tk_widget_set_event_handler(row, git_row_event_cb, ctx);
        wui_tk_widget_set_destroy_observer(row, git_row_ctx_free, ctx);
    }

    git_hunk_ctx *ectx = calloc(1u, sizeof(*ectx));
    if (ectx) {
        ectx->ide = ide;
        ectx->rel_path = path[0] ? strdup(path) : NULL;
        ectx->staged = staged;
        ectx->untracked = untracked;
        const char *hunks_label = expanded ? "Hide Hunks" : "Show Hunks";
        wui_tk_button *chev = add_svg_btn(
            row, hunks_label,
            expanded ? WUI_TK_SVG_CHEVRON_DOWN : WUI_TK_SVG_CHEVRON_RIGHT,
            "ide-icon-btn", hunks_label, git_expand_btn_cb, ectx, 0u);
        if (chev) {
            wui_tk_widget_set_destroy_observer(wui_tk_button_widget(chev),
                                               git_hunk_ctx_free, ectx);
        } else {
            git_hunk_ctx_free(NULL, ectx);
        }
    }

    wui_tk_label *badge = wui_tk_label_new(row, git_status_badge(ent->status_flags));
    if (badge) {
        wui_tk_widget_set_class(wui_tk_label_widget(badge), "ide-git-badge");
    }
    wsap_icon_add_file(ide->icon_cache, ide->theme, row, path, 14u, "ide-row-icon");
    wui_tk_label *lbl = wui_tk_label_new(row, basename_of(path));
    if (lbl) {
        wui_tk_widget_set_class(wui_tk_label_widget(lbl), "ide-tree-label");
    }
    if (!staged) {
        add_git_btn(row, "Discard", "ide-btn-compact", git_discard_click_cb,
                    ide, path, false, untracked, 0u,
                    untracked ? "Move Untracked File to Trash" : "Discard Changes");
    }
    const char *stage_label = staged ? "Unstage File" : "Stage File";
    wui_tk_button *stage_btn = add_git_btn(row, stage_label, "ide-icon-btn",
                                           git_stage_toggle_cb, ide, path,
                                           staged, untracked, 0u, stage_label);
    if (stage_btn) {
        wui_tk_button_set_icon(stage_btn, staged ? WUI_TK_SVG_MINUS : WUI_TK_SVG_PLUS);
    }
    if (expanded && path[0]) {
        add_git_hunk_preview(ide, list, path, staged, untracked);
    }
}

static void build_left_git(wsap_ide *ide, wui_tk_widget *parent)
{
    if (!ide->git) {
        add_empty_state(parent, "No Git repository open");
        return;
    }
    panel_extra_state *ps = panel_extra_for(ide);
    if (!ps) {
        return;
    }
    (void)harvest_git_job(ide, ps, false);
    if (ps->git_job) {
        wake_panel_async_ticker(ide, ps);
    }

    wui_tk_widget *tabs = wui_tk_row_new(parent);
    wui_tk_widget_set_class(tabs, "ide-dock-header");
    add_btn(tabs, "Changes", ide->git_tab == 0 ? "ide-dock-tab active" : "ide-dock-tab",
            git_tab_cb, ide, 0u);
    add_btn(tabs, "History", ide->git_tab == 1 ? "ide-dock-tab active" : "ide-dock-tab",
            git_tab_cb, ide, 1u);

    wui_tk_widget *tsp = wui_tk_row_new(tabs);
    if (tsp) {
        wui_tk_widget_set_class(tsp, "ide-spacer");
    }
    char branch_name[64] = { 0 };
    const char *branch_lbl = "Branches";
    if (wsap_git_current_branch(ide->git, branch_name, sizeof(branch_name)) == WSAP_GIT_OK &&
        branch_name[0]) {
        if (strlen(branch_name) > 16u) {
            branch_name[15] = '\0';
        }
        branch_lbl = branch_name;
    }
    wui_tk_button *br_btn = add_btn(tabs, branch_lbl, "ide-btn-compact",
                                    git_branches_cb, ide, 0u);
    if (br_btn) {
        wui_tk_widget_set_tooltip(wui_tk_button_widget(br_btn), "Switch or Create Branch");
    }

    if (ide->git_tab == 0) {
        wui_tk_widget *msg_row = wui_tk_row_new(parent);
        wui_tk_widget_set_class(msg_row, "ide-search-bar");
        wui_tk_input *in = wui_tk_input_new(msg_row, ide->git_commit_msg);
        wui_tk_input_set_placeholder(in, "Commit message...");
        wui_tk_input_on_change(in, git_commit_change_cb, ide);
        wui_tk_input_on_submit(in, git_commit_submit_cb, ide);
        ide->dock_commit_input = in;

        wui_tk_widget *actions = wui_tk_row_new(parent);
        wui_tk_widget_set_class(actions, "ide-dock-header");
        add_btn(actions, "Commit", "ide-btn-accent", git_commit_cb, ide, 0u);
        add_btn(actions, "Amend", "ide-btn-compact", git_commit_cb, ide, 1u);
        add_btn(actions, "Stage All", "ide-btn-compact", git_bulk_cb, ide, 0u);
        add_btn(actions, "Unstage", "ide-btn-compact", git_bulk_cb, ide, 1u);

        bool busy = (ps->git_job != NULL);
        wsap_git_async_op bop = busy ? wsap_git_async_get_op(ps->git_job) : WSAP_GIT_ASYNC_FETCH;
        wui_tk_widget *sync_row = wui_tk_row_new(parent);
        wui_tk_widget_set_class(sync_row, "ide-dock-header");
        add_btn(sync_row, "Stash", "ide-btn-compact", git_stash_save_cb, ide, 0u);
        add_btn(sync_row, (busy && bop == WSAP_GIT_ASYNC_FETCH) ? "Fetching..." : "Fetch",
                "ide-btn-compact", git_bulk_cb, ide, 4u);
        add_btn(sync_row, (busy && (bop == WSAP_GIT_ASYNC_PULL || bop == WSAP_GIT_ASYNC_PULL_REBASE))
                          ? "Pulling..." : "Pull",
                "ide-btn-compact", git_bulk_cb, ide, 3u);
        add_btn(sync_row, (busy && (bop == WSAP_GIT_ASYNC_PUSH || bop == WSAP_GIT_ASYNC_FORCE_PUSH))
                          ? "Pushing..." : "Push",
                "ide-btn-compact", git_bulk_cb, ide, 2u);

        wui_tk_widget *list = wui_tk_column_new(parent);
        wui_tk_widget_set_class(list, "ide-scroll-list");
        assign_left_list(ide, list, WSAP_PANEL_GIT);

        wsap_git_status_entry *entries = NULL;
        size_t count = 0u;
        if (wsap_git_status(ide->git, &entries, &count) != WSAP_GIT_OK || count == 0u) {
            wsap_git_status_free(entries, count);
            add_empty_state(list, "Working tree clean");
            return;
        }

        /* List partially staged files in both Staged and Changes so hunks can be managed on either side. */
        size_t sec_counts[3] = { 0u, 0u, 0u };
        for (size_t i = 0u; i < count; i++) {
            uint32_t fl = entries[i].status_flags;
            if ((fl & WSAP_GIT_STATUS_STAGED) != 0u) {
                sec_counts[0]++;
            }
            if ((fl & WSAP_GIT_STATUS_UNTRACKED) != 0u &&
                (fl & WSAP_GIT_STATUS_STAGED) == 0u) {
                sec_counts[2]++;
            } else if ((fl & (WSAP_GIT_STATUS_UNSTAGED | WSAP_GIT_STATUS_CONFLICTED)) != 0u ||
                       (fl & (WSAP_GIT_STATUS_STAGED | WSAP_GIT_STATUS_UNTRACKED)) == 0u) {
                sec_counts[1]++;
            }
        }
        static const char *const sec_names[3] = { "Staged", "Changes", "Untracked" };
        wui_tk_color chev_col = ide->theme ? ide->theme->fg_muted : wui_tk_rgb(130, 136, 148);
        const char *wd = wsap_git_workdir(ide->git);

        for (int sec = 0; sec < 3; sec++) {
            if (sec_counts[sec] == 0u) {
                continue;
            }
            bool collapsed = ps->git_sec_collapsed[sec];
            wui_tk_widget *hdr = wui_tk_row_new(list);
            if (hdr) {
                wui_tk_widget_set_class(hdr, "ide-tree-row");
                git_sec_ctx *sctx = malloc(sizeof(*sctx));
                if (sctx) {
                    sctx->ide = ide;
                    sctx->sec = sec;
                    wui_tk_widget_set_event_handler(hdr, git_sec_event_cb, sctx);
                    wui_tk_widget_set_destroy_observer(hdr, free_ud_cb, sctx);
                }
                wsap_icon_add_widget(ide->icon_cache, hdr,
                                     collapsed ? WSAP_ICON_CHEVRON_RIGHT : WSAP_ICON_CHEVRON_DOWN,
                                     chev_col, 12u, "ide-tree-chev");
                wui_tk_label *sl = wui_tk_label_new(hdr, sec_names[sec]);
                if (sl) {
                    wui_tk_widget_set_class(wui_tk_label_widget(sl), "ide-tree-dir");
                }
                char cbuf[24];
                snprintf(cbuf, sizeof(cbuf), "%zu", sec_counts[sec]);
                wui_tk_label *cl = wui_tk_label_new(hdr, cbuf);
                if (cl) {
                    wui_tk_widget_set_class(wui_tk_label_widget(cl), "ide-tree-badge");
                }
            }
            if (collapsed) {
                continue;
            }
            for (size_t i = 0u; i < count; i++) {
                uint32_t fl = entries[i].status_flags;
                bool match = false;
                if (sec == 0) {
                    match = (fl & WSAP_GIT_STATUS_STAGED) != 0u;
                } else if (sec == 2) {
                    match = (fl & WSAP_GIT_STATUS_UNTRACKED) != 0u &&
                            (fl & WSAP_GIT_STATUS_STAGED) == 0u;
                } else {
                    match = (fl & (WSAP_GIT_STATUS_UNSTAGED | WSAP_GIT_STATUS_CONFLICTED)) != 0u ||
                            (fl & (WSAP_GIT_STATUS_STAGED | WSAP_GIT_STATUS_UNTRACKED)) == 0u;
                }
                if (match) {
                    add_git_status_row(ide, list, wd, &entries[i], i,
                                       sec == 0, sec == 2);
                }
            }
        }
        wsap_git_status_free(entries, count);
    } else {
        wui_tk_widget *list = wui_tk_column_new(parent);
        wui_tk_widget_set_class(list, "ide-scroll-list");
        assign_left_list(ide, list, WSAP_PANEL_GIT);

        wsap_git_commit_info *commits = NULL;
        size_t count = 0u;
        if (wsap_git_list_commits(ide->git, WSAP_MAX_COMMITS, &commits, &count) != WSAP_GIT_OK ||
            count == 0u) {
            wsap_git_commits_free(commits, count);
            add_empty_state(list, "No commit history");
            return;
        }
        for (size_t i = 0u; i < count; i++) {
            char line[320];
            snprintf(line, sizeof(line), "%.8s  %.140s  (%.48s)",
                     commits[i].short_hash,
                     commits[i].summary ? commits[i].summary : "",
                     commits[i].author ? commits[i].author : "");
            wui_tk_label *lbl = wui_tk_label_new(list, line);
            if (lbl) {
                wui_tk_widget_set_class(wui_tk_label_widget(lbl), "ide-row");
            }
        }
        wsap_git_commits_free(commits, count);
    }
}

static bool git_selected_status_path(wsap_ide *ide, char *out, size_t cap,
                                     bool *out_staged)
{
    if (!ide || !ide->git || !out || cap == 0u) {
        return false;
    }
    wsap_git_status_entry *entries = NULL;
    size_t count = 0u;
    if (wsap_git_status(ide->git, &entries, &count) != WSAP_GIT_OK || count == 0u ||
        ide->git_selected >= count) {
        wsap_git_status_free(entries, count);
        return false;
    }
    const wsap_git_status_entry *ent = &entries[ide->git_selected];
    bool ok = ent->path && ent->path[0];
    if (ok) {
        copy_str(out, cap, ent->path);
        if (out_staged) {
            *out_staged = (ent->status_flags & WSAP_GIT_STATUS_STAGED) != 0u;
        }
    }
    wsap_git_status_free(entries, count);
    return ok;
}

void wsap_panels_git_set_selected_expanded(wsap_ide *ide, bool expanded)
{
    if (!ide || !ide->git || ide->git_tab != 0) {
        return;
    }
    char path[PATH_MAX];
    bool staged = false;
    if (!git_selected_status_path(ide, path, sizeof(path), &staged)) {
        return;
    }
    panel_extra_state *ps = panel_extra_for(ide);
    if (!ps) {
        return;
    }
    if (expanded) {
        ps->git_expanded_valid = true;
        ps->git_expanded_staged = staged;
        copy_str(ps->git_expanded_rel, sizeof(ps->git_expanded_rel), path);
    } else if (ps->git_expanded_valid &&
               ps->git_expanded_staged == staged &&
               strcmp(ps->git_expanded_rel, path) == 0) {
        ps->git_expanded_valid = false;
        ps->git_expanded_rel[0] = '\0';
    } else {
        return;
    }
    rebuild_panel_dock(ide, WSAP_PANEL_GIT);
}

/* Outline panel callbacks */

static const char *sym_kind_tag(uint8_t kind)
{
    switch ((enum wsap_symbol_kind)kind) {
    case WSAP_SYM_FUNCTION:  return "fn";
    case WSAP_SYM_METHOD:    return "m";
    case WSAP_SYM_STRUCT:    return "st";
    case WSAP_SYM_ENUM:      return "en";
    case WSAP_SYM_TYPE:      return "ty";
    case WSAP_SYM_CLASS:     return "cl";
    case WSAP_SYM_INTERFACE: return "if";
    case WSAP_SYM_MODULE:    return "md";
    case WSAP_SYM_CONSTANT:  return "co";
    case WSAP_SYM_VARIABLE:  return "vr";
    case WSAP_SYM_HEADING:   return "#";
    case WSAP_SYM_SECTION:   return "s";
    default:                 return "?";
    }
}

static void copy_lsp_uri_path(char *dst, size_t cap, const char *uri)
{
    if (!dst || cap == 0u) {
        return;
    }
    dst[0] = '\0';
    if (!uri || !uri[0]) {
        return;
    }
    char *p = wsap_lsp_uri_to_path(uri);
    if (!p) {
        return;
    }
    copy_str(dst, cap, p);
    free(p);
}

static uint8_t lsp_sym_kind_to_wsap(int lsp_kind)
{
    switch (lsp_kind) {
    case 2:  /* Module */
    case 3:  /* Namespace */
    case 4:  return WSAP_SYM_MODULE;
    case 5:  return WSAP_SYM_CLASS;
    case 6:  return WSAP_SYM_METHOD;
    case 10: return WSAP_SYM_ENUM;
    case 11: return WSAP_SYM_INTERFACE;
    case 12: return WSAP_SYM_FUNCTION;
    case 13: return WSAP_SYM_VARIABLE;
    case 14: return WSAP_SYM_CONSTANT;
    case 23: return WSAP_SYM_STRUCT;
    case 26: return WSAP_SYM_TYPE;
    default: return WSAP_SYM_VARIABLE;
    }
}

static bool lsp_pos_le(wsap_lsp_position a, wsap_lsp_position b)
{
    return a.line < b.line || (a.line == b.line && a.character <= b.character);
}

static void outline_doc_sym_cb(const wsap_lsp_response *resp, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide || !resp) {
        return;
    }
    panel_extra_state *ps = panel_extra_for(ide);
    if (!ps) {
        return;
    }
    ps->outline_lsp_pending = false;
    ps->outline_lsp_count = 0u;
    ps->outline_lsp_valid = false;
    if (resp->has_error || resp->symbol_count == 0u) {
        return;
    }
    size_t n = resp->symbol_count < WSAP_OUTLINE_MAX ? resp->symbol_count : WSAP_OUTLINE_MAX;
    wsap_lsp_range stack_ranges[16];
    size_t sp = 0u;
    for (size_t i = 0u; i < n; i++) {
        const wsap_lsp_symbol *s = &resp->symbols[i];
        while (sp > 0u && !lsp_pos_le(s->range.start, stack_ranges[sp - 1u].end)) {
            sp--;
        }
        outline_sym_entry *dst = &ps->outline_lsp_syms[ps->outline_lsp_count++];
        memset(dst, 0, sizeof(*dst));
        copy_str(dst->name, sizeof(dst->name), s->name ? s->name : "(symbol)");
        copy_lsp_uri_path(dst->path, sizeof(dst->path), s->uri);
        if (!dst->path[0]) {
            copy_str(dst->path, sizeof(dst->path), ps->outline_lsp_path);
        }
        dst->kind = lsp_sym_kind_to_wsap(s->kind);
        dst->depth = (uint32_t)(sp <= 10u ? sp : 10u);
        dst->line_0 = s->selection_range.start.line;
        dst->col_0 = s->selection_range.start.character;
        dst->from_lsp = true;
        if (sp < 16u &&
            (s->range.end.line > s->range.start.line ||
             s->range.end.character > s->range.start.character)) {
            stack_ranges[sp++] = s->range;
        }
    }
    ps->outline_lsp_valid = (ps->outline_lsp_count > 0u);
    rebuild_panel_dock(ide, WSAP_PANEL_OUTLINE);
}

typedef struct outline_chev_ctx {
    wsap_ide *ide;
    size_t idx;
} outline_chev_ctx;

static void outline_chev_btn_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    outline_chev_ctx *ctx = ud;
    if (!ctx || !ctx->ide || ctx->idx >= WSAP_OUTLINE_MAX) {
        return;
    }
    panel_extra_state *ps = panel_extra_for(ctx->ide);
    if (!ps) {
        return;
    }
    ps->outline_collapsed[ctx->idx] = ps->outline_collapsed[ctx->idx] ? 0u : 1u;
    rebuild_panel_dock(ctx->ide, WSAP_PANEL_OUTLINE);
}

static size_t outline_collect_entries(const wsap_editor_view *ev, const char *path,
                                      const panel_extra_state *ps,
                                      outline_sym_entry *entries, size_t max_entries,
                                      bool *out_lsp_pending)
{
    if (out_lsp_pending) {
        *out_lsp_pending = ps ? ps->outline_lsp_pending : false;
    }
    if (!ps || !entries || max_entries == 0u) {
        return 0u;
    }
    if (ps->outline_lsp_valid && path && path[0] &&
        strcmp(ps->outline_lsp_path, path) == 0 && ps->outline_lsp_count > 0u) {
        size_t count = ps->outline_lsp_count;
        if (count > max_entries) {
            count = max_entries;
        }
        memcpy(entries, ps->outline_lsp_syms, count * sizeof(entries[0]));
        return count;
    }
    if (!ev || !ev->syntax) {
        return 0u;
    }
    size_t total = wsap_syntax_symbols(ev->syntax, NULL, 0u);
    if (total > max_entries) {
        total = max_entries;
    }
    if (total == 0u) {
        return 0u;
    }
    struct wsap_symbol *syms = calloc(total, sizeof(*syms));
    if (!syms) {
        return 0u;
    }
    size_t count = 0u;
    size_t got = wsap_syntax_symbols(ev->syntax, syms, total);
    for (size_t i = 0u; i < got; i++) {
        outline_sym_entry *dst = &entries[count++];
        memset(dst, 0, sizeof(*dst));
        copy_str(dst->name, sizeof(dst->name), syms[i].name);
        dst->kind = syms[i].kind;
        dst->depth = syms[i].depth <= 10u ? syms[i].depth : 10u;
        dst->line_0 = syms[i].start_line;
        dst->col_0 = syms[i].start_col;
    }
    free(syms);
    return count;
}

static void outline_jump_idx(wsap_ide *ide, size_t idx)
{
    panel_extra_state *ps = panel_extra_for(ide);
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    const char *path = (ev && ev->doc) ? editor_document_path(ev->doc) : NULL;
    if (ps && ps->outline_lsp_valid && path && strcmp(ps->outline_lsp_path, path) == 0 &&
        idx < ps->outline_lsp_count) {
        const outline_sym_entry *s = &ps->outline_lsp_syms[idx];
        ide->outline_selected = idx;
        open_file_utf16(ide, s->path[0] ? s->path : path, s->line_0, s->col_0);
        rebuild_panel_dock(ide, WSAP_PANEL_OUTLINE);
        return;
    }
    if (!ev || !ev->syntax) {
        return;
    }
    size_t total = wsap_syntax_symbols(ev->syntax, NULL, 0u);
    if (idx >= total) {
        return;
    }
    struct wsap_symbol *syms = calloc(total, sizeof(*syms));
    if (!syms) {
        return;
    }
    size_t got = wsap_syntax_symbols(ev->syntax, syms, total);
    if (idx < got) {
        ide->outline_selected = idx;
        jump_active_editor_line(ide, syms[idx].start_line + 1u, syms[idx].start_col + 1u);
    }
    free(syms);
    rebuild_panel_dock(ide, WSAP_PANEL_OUTLINE);
}

static bool outline_row_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    project_row_ctx *ctx = ud;
    if (!ctx || !ctx->ide || !ev) {
        return false;
    }
    wsap_ide *ide = ctx->ide;
    size_t idx = ctx->idx;
    if (ev->kind == WUI_TK_EVENT_POINTER) {
        const wui_tk_pointer_event *p = &ev->data.pointer;
        if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
            wsap_editor_view *aev = wsap_ide_active_editor(ide);
            const char *path = (aev && aev->doc) ? editor_document_path(aev->doc) : NULL;
            ctx->pressed = true;
            ctx->started_dnd = begin_file_dnd_candidate(
                ide, widget, path, basename_of(path), false, false, p->pos);
            wui_tk_widget_capture_pointer(widget);
            return true;
        }
    }
    bool clicked = false;
    if (!finish_dnd_candidate_event(ide, widget, ev, &ctx->pressed, &ctx->started_dnd, &clicked)) {
        return false;
    }
    if (clicked) {
        outline_jump_idx(ide, idx);
    }
    return true;
}

static void build_left_outline(wsap_ide *ide, wui_tk_widget *parent)
{
    wui_tk_widget *list = wui_tk_column_new(parent);
    wui_tk_widget_set_class(list, "ide-scroll-list");
    assign_left_list(ide, list, WSAP_PANEL_OUTLINE);

    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    if (!ev || !ev->doc) {
        add_empty_state(list, "No active editor");
        return;
    }
    panel_extra_state *ps = panel_extra_for(ide);
    if (!ps) {
        return;
    }
    const char *path = editor_document_path(ev->doc);
    uint64_t rev = editor_document_revision(ev->doc);
    if (path && path[0] && strcmp(ps->outline_collapse_path, path) != 0) {
        copy_str(ps->outline_collapse_path, sizeof(ps->outline_collapse_path), path);
        memset(ps->outline_collapsed, 0, sizeof(ps->outline_collapsed));
    }
    if (path && path[0] && ide->lsp && ide->lsp_initialized && wsap_lsp_is_alive(ide->lsp)) {
        if ((strcmp(ps->outline_lsp_path, path) != 0 || ps->outline_lsp_rev != rev) &&
            !ps->outline_lsp_pending) {
            copy_str(ps->outline_lsp_path, sizeof(ps->outline_lsp_path), path);
            ps->outline_lsp_rev = rev;
            ps->outline_lsp_valid = false;
            ps->outline_lsp_count = 0u;
            char *uri = wsap_lsp_path_to_uri(path);
            if (uri) {
                ps->outline_lsp_pending =
                    wsap_lsp_document_symbol(ide->lsp, uri, outline_doc_sym_cb, ide) >= 0;
                free(uri);
            }
        }
    }

    outline_sym_entry entries[WSAP_OUTLINE_MAX];
    bool lsp_pending = false;
    size_t count = outline_collect_entries(ev, path, ps, entries, WSAP_OUTLINE_MAX,
                                           &lsp_pending);

    if (count == 0u) {
        add_empty_state(list, lsp_pending ? "Loading symbols..." : "No symbols found");
        return;
    }

    uint32_t hidden_above_depth = UINT32_MAX;
    for (size_t i = 0u; i < count; i++) {
        if (hidden_above_depth != UINT32_MAX) {
            if (entries[i].depth > hidden_above_depth) {
                continue;
            }
            hidden_above_depth = UINT32_MAX;
        }
        bool has_children = (i + 1u < count && entries[i + 1u].depth > entries[i].depth);
        bool collapsed = has_children && (ps->outline_collapsed[i] != 0u);
        if (collapsed) {
            hidden_above_depth = entries[i].depth;
        }

        const char *cls = (i == ide->outline_selected) ? "ide-tree-row active" : "ide-tree-row";
        wui_tk_widget *row = wui_tk_row_new(list);
        if (!row) {
            continue;
        }
        wui_tk_widget_set_class(row, cls);
        project_row_ctx *ctx = calloc(1u, sizeof(*ctx));
        if (ctx) {
            ctx->ide = ide;
            ctx->idx = i;
            wui_tk_widget_set_event_handler(row, outline_row_event_cb, ctx);
            wui_tk_widget_set_destroy_observer(row, project_row_ctx_free, ctx);
        }
        for (uint32_t g = 0u; g < entries[i].depth; g++) {
            wui_tk_widget *gw = wui_tk_row_new(row);
            if (gw) wui_tk_widget_set_class(gw, "ide-tree-guide");
        }
        if (has_children) {
            outline_chev_ctx *cctx = malloc(sizeof(*cctx));
            if (cctx) {
                cctx->ide = ide;
                cctx->idx = i;
                const char *chev_label = collapsed ? "Expand" : "Collapse";
                wui_tk_button *chev = add_svg_btn(
                    row, chev_label,
                    collapsed ? WUI_TK_SVG_CHEVRON_RIGHT : WUI_TK_SVG_CHEVRON_DOWN,
                    "ide-icon-btn", chev_label, outline_chev_btn_cb, cctx, 0u);
                if (chev) {
                    wui_tk_widget_set_destroy_observer(wui_tk_button_widget(chev),
                                                       free_ud_cb, cctx);
                } else {
                    free(cctx);
                }
            }
        } else {
            wui_tk_widget *sp = wui_tk_row_new(row);
            if (sp) wui_tk_widget_set_class(sp, "ide-tree-chev");
        }

        char text[180];
        snprintf(text, sizeof(text), "%s  %.120s",
                 sym_kind_tag(entries[i].kind), entries[i].name);
        char loc[24];
        snprintf(loc, sizeof(loc), ":%u", entries[i].line_0 + 1u);
        wui_tk_label *lbl = wui_tk_label_new(row, text);
        if (lbl) {
            wui_tk_widget_set_class(wui_tk_label_widget(lbl), "ide-tree-label");
        }
        wui_tk_label *ln = wui_tk_label_new(row, loc);
        if (ln) {
            wui_tk_widget_set_class(wui_tk_label_widget(ln), "ide-row-muted");
        }
    }
}

void wsap_panels_outline_set_selected_collapsed(wsap_ide *ide, bool collapsed)
{
    if (!ide) {
        return;
    }
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    if (!ev || !ev->doc) {
        return;
    }
    panel_extra_state *ps = panel_extra_for(ide);
    if (!ps) {
        return;
    }
    const char *path = editor_document_path(ev->doc);
    if (path && path[0] && strcmp(ps->outline_collapse_path, path) != 0) {
        copy_str(ps->outline_collapse_path, sizeof(ps->outline_collapse_path), path);
        memset(ps->outline_collapsed, 0, sizeof(ps->outline_collapsed));
    }
    outline_sym_entry entries[WSAP_OUTLINE_MAX];
    size_t count = outline_collect_entries(ev, path, ps, entries, WSAP_OUTLINE_MAX, NULL);
    if (ide->outline_selected >= count) {
        return;
    }
    size_t idx = ide->outline_selected;
    bool has_children = (idx + 1u < count && entries[idx + 1u].depth > entries[idx].depth);
    if (!has_children) {
        return;
    }
    uint8_t want = collapsed ? 1u : 0u;
    if (ps->outline_collapsed[idx] == want) {
        return;
    }
    ps->outline_collapsed[idx] = want;
    rebuild_panel_dock(ide, WSAP_PANEL_OUTLINE);
}

/* Workspaces panel callbacks */

static void ws_remove_root_cb(wui_tk_button *btn, void *ud)
{
    wsap_ide *ide = ud;
    size_t idx = (size_t)(uintptr_t)wui_tk_button_widget(btn)->userdata;
    wsap_ide_close_folder(ide, idx);
}

static void recent_project_cb(wui_tk_button *btn, void *ud)
{
    wsap_ide *ide = ud;
    size_t idx = (size_t)(uintptr_t)wui_tk_button_widget(btn)->userdata;
    if (idx >= ide->settings.recent_project_count) {
        return;
    }
    const char *path = ide->settings.recent_projects[idx];
    if (path && path[0]) {
        wsap_ide_open_folder(ide, path);
    }
}

static void build_left_workspaces(wsap_ide *ide, wui_tk_widget *parent)
{
    wui_tk_widget *bar = wui_tk_row_new(parent);
    wui_tk_widget_set_class(bar, "ide-dock-header");
    add_btn(bar, "Add Folder", "ide-btn-accent", dispatch_btn_cb, ide,
            (uintptr_t)WSAP_ACT_WORKSPACE_ADD_FOLDER_TO_PROJECT);

    wui_tk_widget *list = wui_tk_column_new(parent);
    wui_tk_widget_set_class(list, "ide-scroll-list");
    assign_left_list(ide, list, WSAP_PANEL_ROOTS);

    add_section_title(list, "Workspace Roots");
    size_t rc = ide->project ? wsap_project_root_count(ide->project) : 0u;
    if (rc == 0u) {
        add_empty_state(list, "No workspace folders");
    } else {
        for (size_t i = 0u; i < rc; i++) {
            const char *root = wsap_project_root_path(ide->project, i);
            wui_tk_widget *row = wui_tk_row_new(list);
            wui_tk_widget_set_class(row, "ide-row");
            wui_tk_label_new(row, root ? root : "");
            add_btn(row, "Remove", "ide-btn-compact", ws_remove_root_cb, ide, (uintptr_t)i);
        }
    }

    add_section_title(list, "Recent Projects");
    if (ide->settings.recent_project_count == 0u) {
        wui_tk_label *lbl = wui_tk_label_new(list, "No recent projects");
        if (lbl) {
            wui_tk_widget_set_class(wui_tk_label_widget(lbl), "ide-row ide-row-muted");
        }
        return;
    }
    for (size_t i = 0u; i < ide->settings.recent_project_count; i++) {
        const char *rp = ide->settings.recent_projects[i];
        if (!rp || !rp[0]) {
            continue;
        }
        add_btn(list, rp, "ide-row", recent_project_cb, ide, (uintptr_t)i);
    }
}

static bool diag_row_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    (void)widget;
    project_row_ctx *ctx = ud;
    if (!ctx || !ctx->ide || !ev || ev->kind != WUI_TK_EVENT_POINTER) {
        return false;
    }
    const wui_tk_pointer_event *p = &ev->data.pointer;
    if (p->kind != WUI_TK_POINTER_PRESS || p->button != WUI_TK_POINTER_BUTTON_PRIMARY) {
        return false;
    }
    wsap_ide *ide = ctx->ide;
    size_t idx = ctx->idx;
    ide->diag_selected = idx;
    wsap_editor_view *ev_act = wsap_ide_active_editor(ide);
    if (!ev_act || !ev_act->doc || !ev_act->diagnostics) {
        return true;
    }
    struct editor_diagnostic d = { 0 };
    if (!editor_diagnostics_get(ev_act->diagnostics, idx, &d)) {
        return true;
    }
    uint32_t line = 0u;
    uint64_t col = 0u;
    editor_text_locate(editor_document_text(ev_act->doc), d.range.start, &line, &col);
    jump_active_editor_line(ide, line + 1u, (uint32_t)(col + 1u));
    rebuild_panel_dock(ide, WSAP_PANEL_DIAGNOSTICS);
    return true;
}

static const char *diag_sev_label(enum editor_severity sev)
{
    switch (sev) {
    case EDITOR_SEVERITY_ERROR:   return "ERR";
    case EDITOR_SEVERITY_WARNING: return "WRN";
    case EDITOR_SEVERITY_INFO:    return "INF";
    case EDITOR_SEVERITY_HINT:    return "HNT";
    default:                      return "LOG";
    }
}

static void call_hier_edges_cb(const wsap_lsp_response *resp, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide || !resp) {
        return;
    }
    panel_extra_state *ps = panel_extra_for(ide);
    if (!ps) {
        return;
    }
    ps->ch_loading = false;
    ps->ch_queried = true;
    ps->ch_edge_count = 0u;
    ps->ch_error[0] = '\0';
    if (resp->has_error) {
        copy_str(ps->ch_error, sizeof(ps->ch_error),
                 resp->error_message ? resp->error_message : "Call hierarchy request failed");
        rebuild_panel_dock(ide, WSAP_PANEL_CALL_HIERARCHY);
        return;
    }
    size_t n = resp->call_count < WSAP_CALL_EDGES_MAX ? resp->call_count : WSAP_CALL_EDGES_MAX;
    for (size_t i = 0u; i < n; i++) {
        const wsap_lsp_call_hierarchy_call *c = &resp->calls[i];
        call_hier_edge_item *dst = &ps->ch_edges[ps->ch_edge_count++];
        memset(dst, 0, sizeof(*dst));
        copy_str(dst->name, sizeof(dst->name), c->item.name ? c->item.name : "(unknown)");
        copy_str(dst->detail, sizeof(dst->detail), c->item.detail ? c->item.detail : "");
        copy_lsp_uri_path(dst->path, sizeof(dst->path), c->item.uri);
        wsap_lsp_position pos = c->from_range_count > 0u
            ? c->from_ranges[0].start
            : c->item.selection_range.start;
        dst->line_0 = pos.line;
        dst->col_utf16_0 = pos.character;
    }
    rebuild_panel_dock(ide, WSAP_PANEL_CALL_HIERARCHY);
}

static void request_call_hierarchy_edges(wsap_ide *ide, size_t root_idx)
{
    if (!ide || !ide->lsp || !wsap_lsp_is_alive(ide->lsp)) {
        return;
    }
    panel_extra_state *ps = panel_extra_for(ide);
    if (!ps) {
        return;
    }
    if (root_idx >= ps->ch_root_count || !ps->ch_roots[root_idx].raw_json[0]) {
        ps->ch_loading = false;
        ps->ch_queried = true;
        rebuild_panel_dock(ide, WSAP_PANEL_CALL_HIERARCHY);
        return;
    }
    ps->ch_root_idx = root_idx;
    ps->ch_loading = true;
    ps->ch_error[0] = '\0';
    ps->ch_edge_count = 0u;
    ps->ch_edges_incoming = ide->call_hier_incoming;
    int64_t req = ide->call_hier_incoming
        ? wsap_lsp_call_hierarchy_incoming(ide->lsp, ps->ch_roots[root_idx].raw_json,
                                           call_hier_edges_cb, ide)
        : wsap_lsp_call_hierarchy_outgoing(ide->lsp, ps->ch_roots[root_idx].raw_json,
                                           call_hier_edges_cb, ide);
    if (req < 0) {
        ps->ch_loading = false;
        ps->ch_queried = true;
        copy_str(ps->ch_error, sizeof(ps->ch_error), "Failed to send call hierarchy request");
    }
    rebuild_panel_dock(ide, WSAP_PANEL_CALL_HIERARCHY);
}

static void call_hier_prepare_cb(const wsap_lsp_response *resp, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide || !resp) {
        return;
    }
    panel_extra_state *ps = panel_extra_for(ide);
    if (!ps) {
        return;
    }
    ps->ch_root_count = 0u;
    ps->ch_root_idx = 0u;
    ps->ch_edge_count = 0u;
    ps->ch_error[0] = '\0';
    if (resp->has_error) {
        ps->ch_loading = false;
        ps->ch_queried = true;
        copy_str(ps->ch_error, sizeof(ps->ch_error),
                 resp->error_message ? resp->error_message : "Call hierarchy failed");
        rebuild_panel_dock(ide, WSAP_PANEL_CALL_HIERARCHY);
        return;
    }
    if (resp->call_item_count == 0u) {
        ps->ch_loading = false;
        ps->ch_queried = true;
        rebuild_panel_dock(ide, WSAP_PANEL_CALL_HIERARCHY);
        return;
    }
    size_t max_n = resp->call_item_count < WSAP_CALL_ITEMS_MAX
        ? resp->call_item_count : WSAP_CALL_ITEMS_MAX;
    for (size_t i = 0u; i < max_n; i++) {
        const wsap_lsp_call_hierarchy_item *it = &resp->call_items[i];
        if (!it->raw_json || strlen(it->raw_json) >= WSAP_CALL_RAW_MAX) {
            continue;
        }
        call_hier_root_item *dst = &ps->ch_roots[ps->ch_root_count++];
        memset(dst, 0, sizeof(*dst));
        copy_str(dst->name, sizeof(dst->name), it->name ? it->name : "(symbol)");
        copy_str(dst->detail, sizeof(dst->detail), it->detail ? it->detail : "");
        copy_lsp_uri_path(dst->path, sizeof(dst->path), it->uri);
        copy_str(dst->raw_json, sizeof(dst->raw_json), it->raw_json);
        dst->line_0 = it->selection_range.start.line;
        dst->col_utf16_0 = it->selection_range.start.character;
    }
    if (ps->ch_root_count == 0u) {
        ps->ch_loading = false;
        ps->ch_queried = true;
        copy_str(ps->ch_error, sizeof(ps->ch_error), "Call hierarchy item payload too large");
        rebuild_panel_dock(ide, WSAP_PANEL_CALL_HIERARCHY);
        return;
    }
    request_call_hierarchy_edges(ide, 0u);
}

static void request_call_hierarchy_ex(wsap_ide *ide, bool rebuild)
{
    if (!ide || !ide->lsp || !wsap_lsp_is_alive(ide->lsp)) {
        return;
    }
    panel_extra_state *ps = panel_extra_for(ide);
    if (!ps) {
        return;
    }
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    if (!ev || !ev->doc) {
        return;
    }
    const char *path = editor_document_path(ev->doc);
    if (!path || !path[0]) {
        return;
    }
    char *uri = wsap_lsp_path_to_uri(path);
    if (!uri) {
        return;
    }
    const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
    struct editor_position ep = { 0u, 0u };
    if (!editor_text_position(editor_document_text(ev->doc),
                              pc ? pc->head : 0u, EDITOR_COLUMN_UTF16, &ep)) {
        free(uri);
        return;
    }
    ps->ch_loading = true;
    ps->ch_error[0] = '\0';
    ps->ch_edge_count = 0u;
    ps->ch_root_count = 0u;
    wsap_lsp_position pos = { ep.line, ep.character };
    int64_t req = wsap_lsp_call_hierarchy_prepare(ide->lsp, uri, pos,
                                                  call_hier_prepare_cb, ide);
    free(uri);
    if (req < 0) {
        ps->ch_loading = false;
        ps->ch_queried = true;
        copy_str(ps->ch_error, sizeof(ps->ch_error), "Failed to send prepareCallHierarchy");
    }
    if (rebuild) {
        rebuild_panel_dock(ide, WSAP_PANEL_CALL_HIERARCHY);
    }
}

static void request_call_hierarchy(wsap_ide *ide)
{
    request_call_hierarchy_ex(ide, true);
}

typedef struct call_hier_row_ctx {
    wsap_ide *ide;
    size_t idx;
    bool is_root;
    char *path;
    uint32_t line_0;
    uint32_t col_utf16_0;
    bool pressed;
    bool started_dnd;
} call_hier_row_ctx;

static void call_hier_row_free(wui_tk_widget *widget, void *ud)
{
    (void)widget;
    call_hier_row_ctx *ctx = ud;
    if (!ctx) {
        return;
    }
    free(ctx->path);
    free(ctx);
}

static bool call_hier_row_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    call_hier_row_ctx *ctx = ud;
    if (!ctx || !ctx->ide || !ev) {
        return false;
    }
    wsap_ide *ide = ctx->ide;
    if (ev->kind == WUI_TK_EVENT_POINTER) {
        const wui_tk_pointer_event *p = &ev->data.pointer;
        if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
            ctx->pressed = true;
            ctx->started_dnd = begin_file_dnd_candidate(
                ide, widget, ctx->path, basename_of(ctx->path), false, false, p->pos);
            wui_tk_widget_capture_pointer(widget);
            return true;
        }
    }
    bool clicked = false;
    if (!finish_dnd_candidate_event(ide, widget, ev, &ctx->pressed, &ctx->started_dnd, &clicked)) {
        return false;
    }
    if (clicked) {
        bool is_root = ctx->is_root;
        size_t idx = ctx->idx;
        uint32_t line_0 = ctx->line_0;
        uint32_t col_utf16_0 = ctx->col_utf16_0;
        char path_copy[WSAP_CALL_PATH_MAX];
        copy_str(path_copy, sizeof(path_copy), ctx->path ? ctx->path : "");
        if (path_copy[0]) {
            open_file_utf16(ide, path_copy, line_0, col_utf16_0);
        }
        if (is_root) {
            request_call_hierarchy_edges(ide, idx);
        }
    }
    return true;
}

static void call_hier_toggle_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    wsap_ide *ide = ud;
    if (!ide) {
        return;
    }
    ide->call_hier_incoming = !ide->call_hier_incoming;
    panel_extra_state *ps = panel_extra_for(ide);
    if (!ps) {
        return;
    }
    if (ps->ch_root_count > 0u && ps->ch_root_idx < ps->ch_root_count &&
        ide->lsp && wsap_lsp_is_alive(ide->lsp)) {
        request_call_hierarchy_edges(ide, ps->ch_root_idx);
        return;
    }
    request_call_hierarchy(ide);
}

static void call_hier_refresh_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    wsap_ide *ide = ud;
    if (!ide->lsp || !wsap_lsp_is_alive(ide->lsp)) {
        wsap_ide_show_toast(ide, "No active language server", NULL);
        return;
    }
    request_call_hierarchy(ide);
}

static void build_panel_diagnostics(wsap_ide *ide, wui_tk_widget *parent)
{
    wui_tk_widget *list = wui_tk_column_new(parent);
    wui_tk_widget_set_class(list, "ide-scroll-list");

    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    size_t count = (ev && ev->diagnostics) ? editor_diagnostics_count(ev->diagnostics) : 0u;
    if (count == 0u) {
        add_empty_state(list, "No diagnostics");
        return;
    }
    const struct editor_text *text = editor_document_text(ev->doc);
    for (size_t i = 0u; i < count; i++) {
        struct editor_diagnostic d = { 0 };
        if (!editor_diagnostics_get(ev->diagnostics, i, &d)) {
            continue;
        }
        uint32_t line = 0u;
        uint64_t col = 0u;
        editor_text_locate(text, d.range.start, &line, &col);
        const char *card_cls = d.severity == EDITOR_SEVERITY_ERROR ? "ide-diag-card ide-diag-err"
                             : d.severity == EDITOR_SEVERITY_WARNING ? "ide-diag-card ide-diag-wrn"
                             : d.severity == EDITOR_SEVERITY_INFO ? "ide-diag-card ide-diag-info"
                             : "ide-diag-card ide-diag-hint";
        const char *sev_cls = d.severity == EDITOR_SEVERITY_ERROR ? "ide-diag-sev-err"
                            : d.severity == EDITOR_SEVERITY_WARNING ? "ide-diag-sev-wrn"
                            : "ide-diag-sev-info";
        wui_tk_widget *card = wui_tk_column_new(list);
        if (!card) {
            continue;
        }
        wui_tk_widget_set_class(card, card_cls);
        project_row_ctx *ctx = calloc(1u, sizeof(*ctx));
        if (ctx) {
            ctx->ide = ide;
            ctx->idx = i;
            wui_tk_widget_set_event_handler(card, diag_row_event_cb, ctx);
            wui_tk_widget_set_destroy_observer(card, project_row_ctx_free, ctx);
        }
        wui_tk_widget *dhdr = wui_tk_row_new(card);
        if (dhdr) {
            wui_tk_widget_set_class(dhdr, "ide-diag-hdr");
            wui_tk_label *sl = wui_tk_label_new(dhdr, diag_sev_label(d.severity));
            if (sl) wui_tk_widget_set_class(wui_tk_label_widget(sl), sev_cls);
            char loc[48];
            snprintf(loc, sizeof(loc), "%u:%llu",
                     line + 1u, (unsigned long long)(col + 1u));
            wui_tk_label *ll = wui_tk_label_new(dhdr, loc);
            if (ll) wui_tk_widget_set_class(wui_tk_label_widget(ll), "ide-diag-loc");
            if (d.source && d.source[0]) {
                wui_tk_label *srcl = wui_tk_label_new(dhdr, d.source);
                if (srcl) wui_tk_widget_set_class(wui_tk_label_widget(srcl), "ide-diag-src");
            }
        }
        wui_tk_label *ml = wui_tk_label_new(card, d.message ? d.message : "");
        if (ml) {
            wui_tk_widget_set_class(wui_tk_label_widget(ml), "ide-diag-msg");
            wui_tk_label_set_wrap(ml, WUI_TK_LABEL_WRAP_WORD);
        }
    }
}

static void build_panel_call_hierarchy(wsap_ide *ide, wui_tk_widget *parent)
{
    panel_extra_state *ps = panel_extra_for(ide);
    if (!ps) {
        return;
    }
    if (ide->call_hier_open) {
        ide->call_hier_open = false;
        if (ide->lsp && wsap_lsp_is_alive(ide->lsp) && !ps->ch_loading) {
            /* Skip recursive rebuild: caller still holds content and indicator pointers. */
            request_call_hierarchy_ex(ide, false);
        }
    }
    wui_tk_widget *bar = wui_tk_row_new(parent);
    wui_tk_widget_set_class(bar, "ide-dock-header");
    add_btn(bar, ide->call_hier_incoming ? "Direction: Incoming" : "Direction: Outgoing",
            "ide-btn-compact", call_hier_toggle_cb, ide, 0u);
    add_btn(bar, "Query", "ide-btn-accent", call_hier_refresh_cb, ide, 0u);

    wui_tk_widget *list = wui_tk_column_new(parent);
    wui_tk_widget_set_class(list, "ide-scroll-list");

    if (!ide->lsp || !wsap_lsp_is_alive(ide->lsp)) {
        add_empty_state(list, "Start a language server to inspect calls");
        return;
    }
    if (ps->ch_loading) {
        add_empty_state(list, "Loading call hierarchy...");
        return;
    }
    if (ps->ch_error[0]) {
        add_empty_state(list, ps->ch_error);
        return;
    }
    if (!ps->ch_queried && ps->ch_root_count == 0u) {
        add_empty_state(list, ide->call_hier_incoming
                                  ? "Click Query to load incoming calls"
                                  : "Click Query to load outgoing calls");
        return;
    }
    if (ps->ch_root_count == 0u) {
        add_empty_state(list, "No call hierarchy items at cursor");
        return;
    }

    add_section_title(list, "Symbol");
    for (size_t i = 0u; i < ps->ch_root_count; i++) {
        const call_hier_root_item *r = &ps->ch_roots[i];
        wui_tk_widget *row = wui_tk_row_new(list);
        if (!row) {
            continue;
        }
        wui_tk_widget_set_class(row, i == ps->ch_root_idx ? "ide-tree-row active" : "ide-tree-row");
        call_hier_row_ctx *ctx = calloc(1u, sizeof(*ctx));
        if (ctx) {
            ctx->ide = ide;
            ctx->idx = i;
            ctx->is_root = true;
            ctx->path = r->path[0] ? strdup(r->path) : NULL;
            ctx->line_0 = r->line_0;
            ctx->col_utf16_0 = r->col_utf16_0;
            wui_tk_widget_set_event_handler(row, call_hier_row_event_cb, ctx);
            wui_tk_widget_set_destroy_observer(row, call_hier_row_free, ctx);
        }
        wsap_icon_add_file(ide->icon_cache, ide->theme, row, r->path, 14u, "ide-row-icon");
        wui_tk_label *nl = wui_tk_label_new(row, r->name);
        if (nl) {
            wui_tk_widget_set_class(wui_tk_label_widget(nl), "ide-tree-dir");
        }
        if (r->path[0]) {
            char loc[128];
            snprintf(loc, sizeof(loc), "%.64s:%u", basename_of(r->path), r->line_0 + 1u);
            wui_tk_label *ll = wui_tk_label_new(row, loc);
            if (ll) {
                wui_tk_widget_set_class(wui_tk_label_widget(ll), "ide-row-muted");
            }
        }
    }

    char heading[64];
    snprintf(heading, sizeof(heading), "%zu %s call%s",
             ps->ch_edge_count,
             ps->ch_edges_incoming ? "incoming" : "outgoing",
             ps->ch_edge_count == 1u ? "" : "s");
    add_section_title(list, heading);

    if (ps->ch_edge_count == 0u) {
        add_empty_state(list, ps->ch_edges_incoming ? "No incoming calls" : "No outgoing calls");
        return;
    }
    for (size_t i = 0u; i < ps->ch_edge_count; i++) {
        const call_hier_edge_item *e = &ps->ch_edges[i];
        wui_tk_widget *row = wui_tk_row_new(list);
        if (!row) {
            continue;
        }
        wui_tk_widget_set_class(row, "ide-tree-row");
        call_hier_row_ctx *ctx = calloc(1u, sizeof(*ctx));
        if (ctx) {
            ctx->ide = ide;
            ctx->idx = i;
            ctx->is_root = false;
            ctx->path = e->path[0] ? strdup(e->path) : NULL;
            ctx->line_0 = e->line_0;
            ctx->col_utf16_0 = e->col_utf16_0;
            wui_tk_widget_set_event_handler(row, call_hier_row_event_cb, ctx);
            wui_tk_widget_set_destroy_observer(row, call_hier_row_free, ctx);
        }
        wui_tk_widget *indent = wui_tk_row_new(row);
        if (indent) {
            wui_tk_widget_set_class(indent, "ide-tree-guide");
        }
        wsap_icon_add_file(ide->icon_cache, ide->theme, row, e->path, 14u, "ide-row-icon");
        wui_tk_label *nl = wui_tk_label_new(row, e->name);
        if (nl) {
            wui_tk_widget_set_class(wui_tk_label_widget(nl), "ide-tree-label");
        }
        if (e->path[0]) {
            char loc[128];
            snprintf(loc, sizeof(loc), "%.64s:%u:%u",
                     basename_of(e->path), e->line_0 + 1u, e->col_utf16_0 + 1u);
            wui_tk_label *ll = wui_tk_label_new(row, loc);
            if (ll) {
                wui_tk_widget_set_class(wui_tk_label_widget(ll), "ide-row-muted");
            }
        }
    }
}

/* --- Bottom dock: Problems, Terminal, Debug & Console --- */

typedef struct dock_term_tab_ctx {
    wsap_ide *ide;
    size_t index;
    bool pressed;
    bool started_dnd;
} dock_term_tab_ctx;

typedef struct diag_jump_ctx {
    wsap_ide *ide;
    char *path;
    uint32_t line;
    uint32_t col;
    bool pressed;
    bool started_dnd;
} diag_jump_ctx;

static void diag_jump_free(wui_tk_widget *widget, void *ud)
{
    (void)widget;
    diag_jump_ctx *ctx = ud;
    if (!ctx) return;
    free(ctx->path);
    free(ctx);
}

static bool diag_jump_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    diag_jump_ctx *ctx = ud;
    if (!ctx || !ctx->ide || !ev) return false;
    wsap_ide *ide = ctx->ide;
    if (ev->kind == WUI_TK_EVENT_POINTER) {
        const wui_tk_pointer_event *p = &ev->data.pointer;
        if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
            ctx->pressed = true;
            ctx->started_dnd = begin_file_dnd_candidate(
                ide, widget, ctx->path, basename_of(ctx->path), false, false, p->pos);
            wui_tk_widget_capture_pointer(widget);
            return true;
        }
    }
    bool clicked = false;
    if (!finish_dnd_candidate_event(ide, widget, ev, &ctx->pressed, &ctx->started_dnd, &clicked)) {
        return false;
    }
    if (clicked && ctx->path && ctx->path[0]) {
        wsap_ide_open_file(ide, ctx->path, ctx->line, ctx->col);
    }
    return true;
}

static void count_all_diagnostics(const wsap_ide *ide, size_t *out_err,
                                  size_t *out_wrn, size_t *out_other)
{
    size_t err_total = 0u;
    size_t wrn_total = 0u;
    size_t other_total = 0u;
    wsap_pane_node *stack[64];
    size_t sp = 0u;
    if (ide && ide->pane_root) stack[sp++] = ide->pane_root;
    while (sp > 0u) {
        wsap_pane_node *n = stack[--sp];
        if (n->pane) {
            for (size_t ti = 0u; ti < n->pane->tab_count; ti++) {
                wsap_tab *t = n->pane->tabs[ti];
                if (!t || !t->editor || !t->editor->diagnostics) continue;
                err_total += editor_diagnostics_count_severity(t->editor->diagnostics, EDITOR_SEVERITY_ERROR);
                wrn_total += editor_diagnostics_count_severity(t->editor->diagnostics, EDITOR_SEVERITY_WARNING);
                other_total += editor_diagnostics_count_severity(t->editor->diagnostics, EDITOR_SEVERITY_INFO);
                other_total += editor_diagnostics_count_severity(t->editor->diagnostics, EDITOR_SEVERITY_HINT);
            }
        }
        if (n->first && sp < 64u) stack[sp++] = n->first;
        if (n->second && sp < 64u) stack[sp++] = n->second;
    }
    if (out_err) *out_err = err_total;
    if (out_wrn) *out_wrn = wrn_total;
    if (out_other) *out_other = other_total;
}

static void new_dock_term_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    wsap_ide *ide = ud;
    if (ide) {
        wsap_ide_new_dock_terminal(ide);
    }
}

static void popout_dock_term_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    wsap_ide *ide = ud;
    if (ide) {
        wsap_ide_open_terminal_tab(ide, NULL, NULL);
    }
}

static void open_problems_tab_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    wsap_ide *ide = ud;
    if (ide) {
        wsap_dispatch_action(ide, WSAP_ACT_DIAGNOSTICS_DEPLOY, NULL);
    }
}

static bool dock_term_tab_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    dock_term_tab_ctx *ctx = ud;
    if (!ctx || !ctx->ide || !ev) return false;
    wsap_ide *ide = ctx->ide;
    size_t idx = ctx->index;
    if (ev->kind == WUI_TK_EVENT_POINTER) {
        const wui_tk_pointer_event *p = &ev->data.pointer;
        if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_MIDDLE) {
            wsap_ide_close_dock_terminal(ide, idx);
            return true;
        }
        if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
            if (idx >= ide->dock_term_count) {
                return false;
            }
            ctx->pressed = true;
            ctx->started_dnd = false;
            if (ide->dnd) {
                const wsap_dock_terminal *dt = &ide->dock_terms[idx];
                wsap_dnd_payload payload = { 0 };
                payload.kind = WSAP_DND_DOCK_TERM;
                payload.dock_term_idx = idx;
                copy_str(payload.label, sizeof(payload.label),
                         dt->title[0] ? dt->title : "Terminal");
                payload.icon_id = WSAP_ICON_FILE_TERMINAL;
                wui_tk_rect2i bounds = wui_tk_widget_bounds(widget);
                payload.origin_rect = bounds;
                wsap_dnd_begin_candidate(ide->dnd, &payload, p->pos, bounds);
                ctx->started_dnd = true;
            }
            wui_tk_widget_capture_pointer(widget);
            return true;
        }
    }
    bool clicked = false;
    if (!finish_dnd_candidate_event(ide, widget, ev, &ctx->pressed, &ctx->started_dnd, &clicked)) {
        return false;
    }
    if (clicked) {
        wsap_ide_select_dock_terminal(ide, idx);
    }
    return true;
}

static void dock_term_tab_close_click(wui_tk_button *btn, void *ud)
{
    wsap_ide *ide = ud;
    size_t idx = (size_t)(uintptr_t)wui_tk_button_widget(btn)->userdata;
    wsap_ide_close_dock_terminal(ide, idx);
}

static void start_dock_term_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    wsap_ide_new_dock_terminal((wsap_ide *)ud);
}

static void build_bottom_term_tabs(wsap_ide *ide, wui_tk_widget *parent)
{
    wui_tk_widget *strip = wui_tk_row_new(parent);
    if (!strip) {
        return;
    }
    wui_tk_widget_set_class(strip, "ide-term-tabs");

    for (size_t i = 0u; i < ide->dock_term_count; i++) {
        const wsap_dock_terminal *dt = &ide->dock_terms[i];
        bool active = (i == ide->dock_term_active);
        wui_tk_widget *chip = wui_tk_row_new(strip);
        if (!chip) {
            continue;
        }
        wui_tk_widget_set_class(chip, active ? "ide-term-tab active" : "ide-term-tab");
        dock_term_tab_ctx *ctx = calloc(1u, sizeof(*ctx));
        if (ctx) {
            ctx->ide = ide;
            ctx->index = i;
            wui_tk_widget_set_event_handler(chip, dock_term_tab_event_cb, ctx);
            wui_tk_widget_set_destroy_observer(chip, free_ud_cb, ctx);
        }

        wui_tk_color ic_col = active && ide->theme
            ? ide->theme->accent
            : (ide->theme ? ide->theme->fg_muted : wui_tk_rgb(150, 158, 170));
        wsap_icon_add_widget(ide->icon_cache, chip, WSAP_ICON_FILE_TERMINAL,
                             ic_col, 16u, "ide-tab-icon");

        char label[96];
        snprintf(label, sizeof(label), "%s%s",
                 dt->title[0] ? dt->title : "Terminal",
                 (dt->term && dt->term->exited) ? " (exited)" : "");
        wui_tk_label_new(chip, label);

        add_svg_btn(chip, "Close Terminal", WUI_TK_SVG_CLOSE,
                    "ide-term-tab-close", "Close Terminal",
                    dock_term_tab_close_click, ide, (uintptr_t)i);
    }

    add_svg_btn(strip, "New Terminal", WUI_TK_SVG_PLUS, "ide-icon-btn",
                "New Terminal", new_dock_term_cb, ide, 0u);
}

static void build_bottom_problems(wsap_ide *ide, wui_tk_widget *parent)
{
    wui_tk_widget *list = wui_tk_column_new(parent);
    if (!list) {
        return;
    }
    wui_tk_widget_set_class(list, "ide-scroll-list");

    size_t err_n = 0u, wrn_n = 0u, other_n = 0u;
    count_all_diagnostics(ide, &err_n, &wrn_n, &other_n);
    if (err_n + wrn_n + other_n == 0u) {
        add_empty_state(list, "No problems detected in open files");
        return;
    }

    const char *proj_root = (ide->project && wsap_project_root_count(ide->project) > 0u)
        ? wsap_project_root_path(ide->project, 0u) : NULL;
    size_t pr_len = proj_root ? strlen(proj_root) : 0u;

    wsap_pane_node *stack[64];
    size_t sp = 0u;
    if (ide->pane_root) stack[sp++] = ide->pane_root;
    while (sp > 0u) {
        wsap_pane_node *n = stack[--sp];
        if (n->pane) {
            for (size_t ti = 0u; ti < n->pane->tab_count; ti++) {
                wsap_tab *t = n->pane->tabs[ti];
                if (!t || !t->editor || !t->editor->doc || !t->editor->diagnostics) continue;
                size_t dc = editor_diagnostics_count(t->editor->diagnostics);
                if (dc == 0u) continue;
                const struct editor_text *text = editor_document_text(t->editor->doc);
                const char *fpath = editor_document_path(t->editor->doc);
                const char *display_path = fpath ? fpath : (t->title ? t->title : "Untitled");
                if (fpath && proj_root && strncmp(fpath, proj_root, pr_len) == 0) {
                    const char *rel = fpath + pr_len;
                    while (*rel == '/') rel++;
                    if (rel[0]) display_path = rel;
                }
                for (size_t i = 0u; i < dc; i++) {
                    struct editor_diagnostic d = { 0 };
                    if (!editor_diagnostics_get(t->editor->diagnostics, i, &d)) continue;
                    uint32_t line = 0u;
                    uint64_t col = 0u;
                    editor_text_locate(text, d.range.start, &line, &col);

                    const char *sev_cls = d.severity == EDITOR_SEVERITY_ERROR ? "ide-diag-sev-err"
                                        : d.severity == EDITOR_SEVERITY_WARNING ? "ide-diag-sev-wrn"
                                        : "ide-diag-sev-info";
                    wui_tk_widget *row = wui_tk_row_new(list);
                    if (!row) continue;
                    wui_tk_widget_set_class(row, "ide-row");
                    if (fpath && fpath[0]) {
                        diag_jump_ctx *ctx = calloc(1u, sizeof(*ctx));
                        if (ctx) {
                            ctx->ide = ide;
                            ctx->path = strdup(fpath);
                            ctx->line = line + 1u;
                            ctx->col = (uint32_t)(col + 1u);
                            wui_tk_widget_set_event_handler(row, diag_jump_event_cb, ctx);
                            wui_tk_widget_set_destroy_observer(row, diag_jump_free, ctx);
                        }
                    }

                    wsap_icon_add_file(ide->icon_cache, ide->theme, row,
                                       fpath ? fpath : display_path, 14u, "ide-row-icon");
                    wui_tk_label *sl = wui_tk_label_new(row, diag_sev_label(d.severity));
                    if (sl) wui_tk_widget_set_class(wui_tk_label_widget(sl), sev_cls);

                    char loc[320];
                    snprintf(loc, sizeof(loc), "%s:%u:%llu",
                             display_path, line + 1u, (unsigned long long)(col + 1u));
                    wui_tk_label *ll = wui_tk_label_new(row, loc);
                    if (ll) wui_tk_widget_set_class(wui_tk_label_widget(ll), "ide-prob-loc");

                    wui_tk_label *ml = wui_tk_label_new(row, d.message ? d.message : "");
                    if (ml) wui_tk_widget_set_class(wui_tk_label_widget(ml), "ide-diag-msg");
                }
            }
        }
        if (n->first && sp < 64u) stack[sp++] = n->first;
        if (n->second && sp < 64u) stack[sp++] = n->second;
    }
}

static void debug_thread_cb(wui_tk_button *btn, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide->dap) {
        return;
    }
    size_t idx = (size_t)(uintptr_t)wui_tk_button_widget(btn)->userdata;
    size_t count = 0u;
    const wsap_dap_thread *threads = wsap_dap_threads(ide->dap, &count);
    if (idx < count) {
        wsap_dap_request_stack(ide->dap, threads[idx].id);
    }
}

static void debug_frame_cb(wui_tk_button *btn, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide->dap) {
        return;
    }
    size_t idx = (size_t)(uintptr_t)wui_tk_button_widget(btn)->userdata;
    size_t count = 0u;
    const wsap_dap_frame *frames = wsap_dap_frames(ide->dap, &count);
    if (idx < count) {
        if (frames[idx].source_path && frames[idx].source_path[0]) {
            wsap_ide_open_file(ide, frames[idx].source_path, frames[idx].line, frames[idx].column);
        }
        wsap_dap_request_scopes(ide->dap, frames[idx].id);
    }
}

static bool debug_ref_is_collapsed(const panel_extra_state *ps, int64_t ref)
{
    if (!ps) {
        return false;
    }
    for (size_t i = 0u; i < ps->debug_collapsed_ref_count; i++) {
        if (ps->debug_collapsed_refs[i] == ref) {
            return true;
        }
    }
    return false;
}

static void debug_ref_set_collapsed(panel_extra_state *ps, int64_t ref, bool collapsed)
{
    if (!ps) {
        return;
    }
    for (size_t i = 0u; i < ps->debug_collapsed_ref_count; i++) {
        if (ps->debug_collapsed_refs[i] == ref) {
            if (!collapsed) {
                ps->debug_collapsed_refs[i] =
                    ps->debug_collapsed_refs[--ps->debug_collapsed_ref_count];
            }
            return;
        }
    }
    if (collapsed && ps->debug_collapsed_ref_count < 32u) {
        ps->debug_collapsed_refs[ps->debug_collapsed_ref_count++] = ref;
    }
}

static void debug_scope_cb(wui_tk_button *btn, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide->dap) {
        return;
    }
    size_t idx = (size_t)(uintptr_t)wui_tk_button_widget(btn)->userdata;
    size_t count = 0u;
    const wsap_dap_scope *scopes = wsap_dap_scopes(ide->dap, &count);
    if (idx < count && scopes[idx].variables_ref > 0) {
        panel_extra_state *ps = panel_extra_for(ide);
        if (!ps) {
            return;
        }
        ps->debug_current_ref = scopes[idx].variables_ref;
        ps->debug_parent_depth = 0u;
        wsap_dap_request_variables(ide->dap, scopes[idx].variables_ref);
    }
}

static bool debug_vars_sec_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    (void)widget;
    wsap_ide *ide = ud;
    if (!ide || !ev || ev->kind != WUI_TK_EVENT_POINTER) {
        return false;
    }
    const wui_tk_pointer_event *p = &ev->data.pointer;
    if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
        panel_extra_state *ps = panel_extra_for(ide);
        if (!ps) {
            return false;
        }
        ps->debug_vars_sec_collapsed = !ps->debug_vars_sec_collapsed;
        rebuild_panel_dock(ide, WSAP_PANEL_DEBUG);
        return true;
    }
    return false;
}

static void debug_vars_up_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    wsap_ide *ide = ud;
    if (!ide || !ide->dap) {
        return;
    }
    panel_extra_state *ps = panel_extra_for(ide);
    if (!ps || ps->debug_parent_depth == 0u) {
        return;
    }
    int64_t parent_ref = ps->debug_parent_stack[--ps->debug_parent_depth];
    ps->debug_current_ref = parent_ref;
    if (parent_ref > 0) {
        wsap_dap_request_variables(ide->dap, parent_ref);
    }
    rebuild_panel_dock(ide, WSAP_PANEL_DEBUG);
}

void wsap_panels_debug_collapse_selected(wsap_ide *ide)
{
    if (!ide) {
        return;
    }
    panel_extra_state *ps = panel_extra_for(ide);
    if (!ps) {
        return;
    }
    bool collapsed_var = false;
    if (ide->dap) {
        size_t vc = 0u;
        const wsap_dap_variable *vars = wsap_dap_variables(ide->dap, &vc);
        if (vars && ide->var_selected < vc && vars[ide->var_selected].variables_ref > 0) {
            debug_ref_set_collapsed(ps, vars[ide->var_selected].variables_ref, true);
            collapsed_var = true;
        }
    }
    if (!collapsed_var) {
        ps->debug_vars_sec_collapsed = !ps->debug_vars_sec_collapsed;
    }
    rebuild_panel_dock(ide, WSAP_PANEL_DEBUG);
}

static bool debug_var_row_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    (void)widget;
    project_row_ctx *ctx = ud;
    if (!ctx || !ctx->ide || !ctx->ide->dap || !ev || ev->kind != WUI_TK_EVENT_POINTER) {
        return false;
    }
    const wui_tk_pointer_event *p = &ev->data.pointer;
    if (p->kind != WUI_TK_POINTER_PRESS || p->button != WUI_TK_POINTER_BUTTON_PRIMARY) {
        return false;
    }
    wsap_ide *ide = ctx->ide;
    size_t idx = ctx->idx;
    ide->var_selected = idx;
    size_t count = 0u;
    const wsap_dap_variable *vars = wsap_dap_variables(ide->dap, &count);
    if (idx < count && vars[idx].variables_ref > 0) {
        panel_extra_state *ps = panel_extra_for(ide);
        if (ps) {
            int64_t ref = vars[idx].variables_ref;
            bool was_collapsed = debug_ref_is_collapsed(ps, ref);
            if (was_collapsed) {
                debug_ref_set_collapsed(ps, ref, false);
                if (ps->debug_current_ref > 0 && ps->debug_current_ref != ref &&
                    ps->debug_parent_depth < 8u) {
                    ps->debug_parent_stack[ps->debug_parent_depth++] = ps->debug_current_ref;
                }
                ps->debug_current_ref = ref;
                wsap_dap_request_variables(ide->dap, ref);
            } else {
                debug_ref_set_collapsed(ps, ref, true);
            }
        }
    }
    rebuild_panel_dock(ide, WSAP_PANEL_DEBUG);
    return true;
}

static void watch_add(wsap_ide *ide)
{
    if (!ide || !ide->dap || !ide->dock_watch_input) {
        return;
    }
    const char *expr = wui_tk_input_text(ide->dock_watch_input);
    if (expr && expr[0]) {
        wsap_dap_add_watch(ide->dap, expr);
        rebuild_panel_dock(ide, WSAP_PANEL_DEBUG);
    }
}

static void watch_add_btn_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    watch_add((wsap_ide *)ud);
}

static void watch_submit_cb(wui_tk_input *in, void *ud)
{
    (void)in;
    watch_add((wsap_ide *)ud);
}

static void watch_remove_cb(wui_tk_button *btn, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide->dap) {
        return;
    }
    size_t idx = (size_t)(uintptr_t)wui_tk_button_widget(btn)->userdata;
    wsap_dap_remove_watch(ide->dap, idx);
    rebuild_panel_dock(ide, WSAP_PANEL_DEBUG);
}

static void console_eval(wsap_ide *ide)
{
    if (!ide || !ide->dap || !ide->dock_watch_input) {
        return;
    }
    const char *expr = wui_tk_input_text(ide->dock_watch_input);
    if (!expr || !expr[0]) {
        return;
    }
    size_t fc = 0u;
    const wsap_dap_frame *frames = wsap_dap_frames(ide->dap, &fc);
    int64_t frame_id = fc > 0u ? frames[0].id : -1;
    wsap_dap_evaluate(ide->dap, expr, frame_id);
    wui_tk_input_set_text(ide->dock_watch_input, "");
    rebuild_panel_dock(ide, WSAP_PANEL_CONSOLE);
}

static void console_eval_btn_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    console_eval((wsap_ide *)ud);
}

static void console_eval_submit_cb(wui_tk_input *in, void *ud)
{
    (void)in;
    console_eval((wsap_ide *)ud);
}

static const char *dap_state_label(wsap_dap_state st)
{
    switch (st) {
    case WSAP_DAP_IDLE:     return "Idle";
    case WSAP_DAP_STARTING: return "Starting";
    case WSAP_DAP_RUNNING:  return "Running";
    case WSAP_DAP_STOPPED:  return "Stopped";
    case WSAP_DAP_EXITED:   return "Exited";
    default:                return "Unknown";
    }
}

static void build_bottom_debug(wsap_ide *ide, wui_tk_widget *parent)
{
    wui_tk_widget *bar = wui_tk_row_new(parent);
    wui_tk_widget_set_class(bar, "ide-dock-header");
    add_svg_btn(bar, "Start", WUI_TK_SVG_PLAY, "ide-icon-btn", "Start Debugging",
                dispatch_btn_cb, ide, (uintptr_t)WSAP_ACT_DEBUGGER_START);
    add_svg_btn(bar, "Continue", WUI_TK_SVG_CONTINUE, "ide-icon-btn", "Continue",
                dispatch_btn_cb, ide, (uintptr_t)WSAP_ACT_DEBUGGER_CONTINUE);
    add_svg_btn(bar, "Pause", WUI_TK_SVG_PAUSE, "ide-icon-btn", "Pause",
                dispatch_btn_cb, ide, (uintptr_t)WSAP_ACT_DEBUGGER_PAUSE);
    add_svg_btn(bar, "Step Over", WUI_TK_SVG_STEP_OVER, "ide-icon-btn", "Step Over",
                dispatch_btn_cb, ide, (uintptr_t)WSAP_ACT_DEBUGGER_STEP_OVER);
    add_svg_btn(bar, "Step Into", WUI_TK_SVG_STEP_INTO, "ide-icon-btn", "Step Into",
                dispatch_btn_cb, ide, (uintptr_t)WSAP_ACT_DEBUGGER_STEP_INTO);
    add_svg_btn(bar, "Step Out", WUI_TK_SVG_STEP_OUT, "ide-icon-btn", "Step Out",
                dispatch_btn_cb, ide, (uintptr_t)WSAP_ACT_DEBUGGER_STEP_OUT);
    add_svg_btn(bar, "Stop", WUI_TK_SVG_STOP, "ide-icon-btn", "Stop",
                dispatch_btn_cb, ide, (uintptr_t)WSAP_ACT_DEBUGGER_STOP);
    add_svg_btn(bar, "Rerun", WUI_TK_SVG_RESTART, "ide-icon-btn", "Rerun",
                dispatch_btn_cb, ide, (uintptr_t)WSAP_ACT_DEBUGGER_RERUN);

    wui_tk_widget *list = wui_tk_column_new(parent);
    wui_tk_widget_set_class(list, "ide-scroll-list");

    if (!ide->dap) {
        add_empty_state(list, "Debugger unavailable");
        return;
    }

    char status_line[192];
    wsap_dap_state st = wsap_dap_get_state(ide->dap);
    const char *reason = wsap_dap_stop_reason(ide->dap);
    if (st == WSAP_DAP_EXITED) {
        int code = wsap_dap_exit_code(ide->dap);
        snprintf(status_line, sizeof(status_line), "Status: %s (code %d)%s%.64s",
                 dap_state_label(st), code,
                 (reason && reason[0]) ? " - " : "",
                 reason ? reason : "");
    } else {
        snprintf(status_line, sizeof(status_line), "Status: %s%s%.64s",
                 dap_state_label(st),
                 (reason && reason[0]) ? " - " : "",
                 reason ? reason : "");
    }
    add_section_title(list, status_line);

    size_t n = 0u;
    const wsap_dap_thread *threads = wsap_dap_threads(ide->dap, &n);
    if (n > 0u) {
        add_section_title(list, "Threads");
        for (size_t i = 0u; i < n; i++) {
            char text[160];
            snprintf(text, sizeof(text), "#%lld  %.120s",
                     (long long)threads[i].id, threads[i].name ? threads[i].name : "thread");
            add_btn(list, text, "ide-row", debug_thread_cb, ide, (uintptr_t)i);
        }
    }

    const wsap_dap_frame *frames = wsap_dap_frames(ide->dap, &n);
    if (n > 0u) {
        add_section_title(list, "Stack Frames");
        for (size_t i = 0u; i < n; i++) {
            char text[240];
            snprintf(text, sizeof(text), "%.100s  %.80s:%u",
                     frames[i].name ? frames[i].name : "frame",
                     basename_of(frames[i].source_path), frames[i].line);
            add_btn(list, text, "ide-row", debug_frame_cb, ide, (uintptr_t)i);
        }
    }

    const wsap_dap_scope *scopes = wsap_dap_scopes(ide->dap, &n);
    if (n > 0u) {
        add_section_title(list, "Scopes");
        for (size_t i = 0u; i < n; i++) {
            add_btn(list, scopes[i].name ? scopes[i].name : "Scope",
                    "ide-row", debug_scope_cb, ide, (uintptr_t)i);
        }
    }

    const wsap_dap_variable *vars = wsap_dap_variables(ide->dap, &n);
    if (n > 0u) {
        panel_extra_state *ps = panel_extra_for(ide);
        bool vars_collapsed = ps && ps->debug_vars_sec_collapsed;
        bool has_parent = ps && ps->debug_parent_depth > 0u;
        wui_tk_color chev_col = ide->theme ? ide->theme->fg_muted : wui_tk_rgb(130, 136, 148);
        wui_tk_widget *vhdr = wui_tk_row_new(list);
        if (vhdr) {
            wui_tk_widget_set_class(vhdr, "ide-tree-row");
            wui_tk_widget_set_event_handler(vhdr, debug_vars_sec_event_cb, ide);
            wsap_icon_add_widget(ide->icon_cache, vhdr,
                                 vars_collapsed
                                     ? WSAP_ICON_CHEVRON_RIGHT : WSAP_ICON_CHEVRON_DOWN,
                                 chev_col, 12u, "ide-tree-chev");
            wui_tk_label *vl = wui_tk_label_new(vhdr, "Variables");
            if (vl) {
                wui_tk_widget_set_class(wui_tk_label_widget(vl), "ide-tree-dir");
            }
            if (has_parent) {
                add_svg_btn(vhdr, "Up", WUI_TK_SVG_ARROW_UP, "ide-icon-btn",
                            "Up One Level", debug_vars_up_cb, ide, 0u);
            }
        }
        if (!vars_collapsed) {
            for (size_t i = 0u; i < n; i++) {
                wui_tk_widget *vrow = wui_tk_row_new(list);
                if (!vrow) {
                    continue;
                }
                wui_tk_widget_set_class(vrow, i == ide->var_selected
                                            ? "ide-tree-row active" : "ide-tree-row");
                project_row_ctx *vctx = calloc(1u, sizeof(*vctx));
                if (vctx) {
                    vctx->ide = ide;
                    vctx->idx = i;
                    wui_tk_widget_set_event_handler(vrow, debug_var_row_event_cb, vctx);
                    wui_tk_widget_set_destroy_observer(vrow, project_row_ctx_free, vctx);
                }
                if (vars[i].variables_ref > 0) {
                    bool collapsed = debug_ref_is_collapsed(ps, vars[i].variables_ref);
                    wsap_icon_add_widget(ide->icon_cache, vrow,
                                         collapsed ? WSAP_ICON_CHEVRON_RIGHT
                                                   : WSAP_ICON_CHEVRON_DOWN,
                                         chev_col, 12u, "ide-tree-chev");
                } else {
                    wui_tk_widget *sp = wui_tk_row_new(vrow);
                    if (sp) wui_tk_widget_set_class(sp, "ide-tree-chev");
                }
                char text[320];
                snprintf(text, sizeof(text), "%.64s = %.180s%s%.40s%s",
                         vars[i].name ? vars[i].name : "?",
                         vars[i].value ? vars[i].value : "",
                         (vars[i].type && vars[i].type[0]) ? " (" : "",
                         vars[i].type ? vars[i].type : "",
                         (vars[i].type && vars[i].type[0]) ? ")" : "");
                wui_tk_label *vl = wui_tk_label_new(vrow, text);
                if (vl) {
                    wui_tk_widget_set_class(wui_tk_label_widget(vl), "ide-tree-label");
                }
            }
        }
    }

    add_section_title(list, "Watches");
    wui_tk_widget *wrow = wui_tk_row_new(list);
    wui_tk_widget_set_class(wrow, "ide-search-bar");
    wui_tk_input *win = wui_tk_input_new(wrow, "");
    wui_tk_input_set_placeholder(win, "Add watch expression...");
    wui_tk_input_on_submit(win, watch_submit_cb, ide);
    ide->dock_watch_input = win;
    add_svg_btn(wrow, "Add Watch", WUI_TK_SVG_PLUS, "ide-icon-btn",
                "Add Watch", watch_add_btn_cb, ide, 0u);

    size_t wc = wsap_dap_watch_count(ide->dap);
    for (size_t i = 0u; i < wc; i++) {
        wui_tk_widget *row = wui_tk_row_new(list);
        wui_tk_widget_set_class(row, "ide-row");
        wui_tk_label_new(row, wsap_dap_watch_get(ide->dap, i));
        add_svg_btn(row, "Remove Watch", WUI_TK_SVG_TRASH, "ide-icon-btn",
                    "Remove Watch", watch_remove_cb, ide, (uintptr_t)i);
    }
}

static void build_bottom_console(wsap_ide *ide, wui_tk_widget *parent)
{
    wui_tk_widget *list = wui_tk_column_new(parent);
    wui_tk_widget_set_class(list, "ide-scroll-list");

    size_t count = ide->dap ? wsap_dap_console_count(ide->dap) : 0u;
    if (count == 0u) {
        add_empty_state(list, "No console output yet");
    } else {
        for (size_t i = 0u; i < count; i++) {
            const char *line = wsap_dap_console_get(ide->dap, i);
            if (!line) {
                continue;
            }
            wui_tk_label *lbl = wui_tk_label_new(list, line);
            if (lbl) {
                wui_tk_widget_set_class(wui_tk_label_widget(lbl), "ide-row");
            }
        }
    }
    if (ide->dap && wsap_dap_get_state(ide->dap) == WSAP_DAP_EXITED) {
        char exit_msg[96];
        snprintf(exit_msg, sizeof(exit_msg), "Process exited with code %d",
                 wsap_dap_exit_code(ide->dap));
        wui_tk_label *elbl = wui_tk_label_new(list, exit_msg);
        if (elbl) {
            wui_tk_widget_set_class(wui_tk_label_widget(elbl), "ide-row ide-row-muted");
        }
    }

    wui_tk_widget *eval_row = wui_tk_row_new(parent);
    wui_tk_widget_set_class(eval_row, "ide-search-bar");
    wui_tk_input *ein = wui_tk_input_new(eval_row, "");
    wui_tk_input_set_placeholder(ein, "Evaluate expression...");
    wui_tk_input_on_submit(ein, console_eval_submit_cb, ide);
    ide->dock_watch_input = ein;
    add_btn(eval_row, "Eval", "ide-btn-accent", console_eval_btn_cb, ide, 0u);
}

typedef struct dock_term_side_ctx {
    wsap_ide *ide;
    size_t idx;
    uint8_t side;
} dock_term_side_ctx;

static bool dock_term_side_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    (void)widget;
    dock_term_side_ctx *ctx = ud;
    if (!ctx || !ctx->ide || !ev || ev->kind != WUI_TK_EVENT_POINTER) {
        return false;
    }
    const wui_tk_pointer_event *p = &ev->data.pointer;
    if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
        wsap_ide_focus_dock_terminal_side(ctx->ide, ctx->idx, ctx->side);
    }
    return false;
}

static void dock_term_split_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    wsap_ide *ide = ud;
    if (!ide || ide->dock_term_count == 0u) {
        return;
    }
    size_t active_idx = ide->dock_term_active < ide->dock_term_count
        ? ide->dock_term_active : 0u;
    if (ide->dock_terms[active_idx].split_view) {
        wsap_ide_close_dock_terminal_split(ide, active_idx);
    } else {
        (void)wsap_ide_split_dock_terminal(ide, active_idx);
    }
}

static void build_panel_terminal(wsap_ide *ide, wui_tk_widget *parent)
{
    if (ide->dock_term_count > 0u) {
        size_t active_idx = ide->dock_term_active < ide->dock_term_count
            ? ide->dock_term_active : 0u;
        wsap_dock_terminal *dt = &ide->dock_terms[active_idx];
        wsap_terminal_view *active_view = dt->view;
        wsap_terminal_view *split_view = dt->split_view;
        build_bottom_term_tabs(ide, parent);
        if (active_view && split_view) {
            wui_tk_widget *row = wui_tk_row_new(parent);
            if (row) {
                wui_tk_widget_set_class(row, "ide-pane-row");
                wui_tk_widget *left = wui_tk_column_new(row);
                if (left) {
                    wui_tk_widget_set_class(left, "ide-pane");
                    dock_term_side_ctx *lctx = malloc(sizeof(*lctx));
                    if (lctx) {
                        lctx->ide = ide;
                        lctx->idx = active_idx;
                        lctx->side = 0u;
                        wui_tk_widget_set_event_handler(left, dock_term_side_event_cb, lctx);
                        wui_tk_widget_set_destroy_observer(left, free_ud_cb, lctx);
                    }
                    wui_tk_widget_add_child(left, &active_view->widget);
                }
                wui_tk_widget *right = wui_tk_column_new(row);
                if (right) {
                    wui_tk_widget_set_class(right, "ide-pane-content");
                    dock_term_side_ctx *rctx = malloc(sizeof(*rctx));
                    if (rctx) {
                        rctx->ide = ide;
                        rctx->idx = active_idx;
                        rctx->side = 1u;
                        wui_tk_widget_set_event_handler(right, dock_term_side_event_cb, rctx);
                        wui_tk_widget_set_destroy_observer(right, free_ud_cb, rctx);
                    }
                    wui_tk_widget_add_child(right, &split_view->widget);
                }
            }
        } else if (active_view) {
            wui_tk_widget *host = wui_tk_column_new(parent);
            wui_tk_widget_set_class(host, "ide-pane-content");
            wui_tk_widget_add_child(host, &active_view->widget);
        }
    } else {
        wui_tk_widget *empty = wui_tk_column_new(parent);
        wui_tk_widget_set_class(empty, "ide-empty-state");
        wui_tk_label_new(empty, "No active terminal session");
        add_btn(empty, "+ New Terminal", "ide-btn-accent", start_dock_term_cb, ide, 0u);
    }
}

static void build_dock_panel_content(wsap_ide *ide, wui_tk_widget *parent,
                                     wsap_dock_panel_id panel_id)
{
    switch (panel_id) {
    case WSAP_PANEL_FILES:          build_left_project(ide, parent); break;
    case WSAP_PANEL_SEARCH:         build_left_search(ide, parent); break;
    case WSAP_PANEL_GIT:            build_left_git(ide, parent); break;
    case WSAP_PANEL_OUTLINE:        build_left_outline(ide, parent); break;
    case WSAP_PANEL_ROOTS:          build_left_workspaces(ide, parent); break;
    case WSAP_PANEL_PROBLEMS:       build_bottom_problems(ide, parent); break;
    case WSAP_PANEL_TERMINAL:       build_panel_terminal(ide, parent); break;
    case WSAP_PANEL_DEBUG:          build_bottom_debug(ide, parent); break;
    case WSAP_PANEL_CONSOLE:        build_bottom_console(ide, parent); break;
    case WSAP_PANEL_DIAGNOSTICS:    build_panel_diagnostics(ide, parent); break;
    case WSAP_PANEL_CALL_HIERARCHY: build_panel_call_hierarchy(ide, parent); break;
    default: break;
    }
}

static void rebuild_dock(wsap_ide *ide, wsap_dock_slot dock)
{
    static bool s_spawning_term = false;
    if (!ide) {
        return;
    }
    wui_tk_widget *body = (dock == WSAP_DOCK_LEFT) ? ide->dock_left_body
                        : (dock == WSAP_DOCK_RIGHT) ? ide->dock_right_body
                        : ide->dock_bottom_body;
    if (!body) {
        return;
    }
    dock_anim_slot *slot = dock_anim_slot_for(ide, (int)dock);
    if (!slot) {
        return;
    }
    size_t count = ide->dock_panel_count[dock];
    if (count > WSAP_DOCK_PANEL_MAX) {
        count = WSAP_DOCK_PANEL_MAX;
    }

    if (slot->has_active && slot->active_panel >= 0 && slot->active_panel < WSAP_PANEL_COUNT) {
        wui_tk_widget *old_list = find_scroll_list_in(body);
        if (old_list) {
            int sy = wui_tk_widget_scroll_offset(old_list).y;
            slot->scroll_y[slot->active_panel] = sy;
            if (slot->active_panel < 5) {
                ide->left_scroll_y[slot->active_panel] = sy;
            }
        }
    }

    wsap_dock_panel_id active_panel = WSAP_PANEL_COUNT;
    size_t active_idx = 0u;
    if (count > 0u) {
        active_panel = ide->dock_panels[dock][0];
        for (size_t i = 0u; i < count; i++) {
            if (ide->dock_panels[dock][i] == ide->dock_active_panel[dock]) {
                active_panel = ide->dock_panels[dock][i];
                active_idx = i;
                break;
            }
        }
    }

    bool dock_open = (dock == WSAP_DOCK_LEFT) ? ide->settings.left_dock_open
                   : (dock == WSAP_DOCK_RIGHT) ? ide->settings.right_dock_open
                   : ide->settings.bottom_dock_open;
    if (dock_open && count > 0u && active_panel == WSAP_PANEL_TERMINAL &&
        ide->dock_term_count == 0u && !ide->headless && !s_spawning_term) {
        s_spawning_term = true;
        wsap_terminal_view *tv = wsap_ide_new_dock_terminal(ide);
        s_spawning_term = false;
        if (tv) {
            if (dock != WSAP_DOCK_BOTTOM) {
                rebuild_dock(ide, dock);
            }
            return;
        }
    }

    /* Detach only views inside this dock so a Terminal moved elsewhere stays mounted. */
    detach_dock_terms_in(ide, body);
    clear_stale_dock_refs(ide, body);
    wsap_ui_clear_children(body);

    if (count == 0u) {
        slot->has_active = false;
        slot->has_prev = false;
        wsap_ide_update_statusbar(ide);
        return;
    }

    size_t err_n = 0u, wrn_n = 0u, other_n = 0u;
    size_t prob_total = 0u;
    for (size_t i = 0u; i < count; i++) {
        if (ide->dock_panels[dock][i] == WSAP_PANEL_PROBLEMS) {
            count_all_diagnostics(ide, &err_n, &wrn_n, &other_n);
            prob_total = err_n + wrn_n + other_n;
            break;
        }
    }

    /* Keep ide-dock-header as first_child with tabs 0..count-1 matching dock_panels[dock]. */
    wui_tk_widget *hdr = wui_tk_row_new(body);
    wui_tk_widget_set_class(hdr, "ide-dock-header");
    for (size_t i = 0u; i < count; i++) {
        wsap_dock_panel_id pid = ide->dock_panels[dock][i];
        bool is_active = (i == active_idx);
        wui_tk_widget *tab = wui_tk_row_new(hdr);
        if (!tab) {
            continue;
        }
        wui_tk_widget_set_class(tab, is_active ? "ide-dock-tab active" : "ide-dock-tab");
        dock_header_tab_ctx *ctx = calloc(1u, sizeof(*ctx));
        if (ctx) {
            ctx->ide = ide;
            ctx->panel_id = pid;
            ctx->src_dock = (int)dock;
            wui_tk_widget_set_event_handler(tab, dock_header_tab_event_cb, ctx);
            wui_tk_widget_set_destroy_observer(tab, free_ud_cb, ctx);
        }
        char label_buf[64];
        const char *title = wsap_dock_panel_title(pid);
        if (pid == WSAP_PANEL_PROBLEMS && prob_total > 0u) {
            snprintf(label_buf, sizeof(label_buf), "Problems (%zu)", prob_total);
            title = label_buf;
        }
        const char *shown_title = title ? title : "Panel";
        wui_tk_widget_set_tooltip(tab, shown_title);
        wui_tk_svg_icon_id svg_icon = dock_panel_svg_icon(pid);
        if (svg_icon != WUI_TK_SVG_NONE) {
            add_dock_tab_icon(tab, svg_icon, shown_title, is_active);
        } else {
            wui_tk_label_new(tab, shown_title);
        }
    }

    wui_tk_widget *sp = wui_tk_row_new(hdr);
    if (sp) {
        wui_tk_widget_set_class(sp, "ide-spacer");
    }
    if (active_panel == WSAP_PANEL_TERMINAL) {
        if (ide->dock_term_count > 0u) {
            size_t active_idx = ide->dock_term_active < ide->dock_term_count
                ? ide->dock_term_active : 0u;
            bool has_split = (ide->dock_terms[active_idx].split_view != NULL);
            add_svg_btn(hdr, has_split ? "Close Split Terminal" : "Split Terminal",
                        WUI_TK_SVG_SPLIT,
                        has_split ? "ide-icon-btn active" : "ide-icon-btn",
                        has_split ? "Close Split Terminal"
                                  : "Split Terminal Side by Side",
                        dock_term_split_cb, ide, 0u);
        }
        add_svg_btn(hdr, "New Terminal", WUI_TK_SVG_PLUS, "ide-icon-btn",
                    "New Terminal", new_dock_term_cb, ide, 0u);
        add_svg_btn(hdr, "Open Terminal in Editor Tab", WUI_TK_SVG_EXPAND,
                    "ide-icon-btn", "Open Terminal in Editor Tab",
                    popout_dock_term_cb, ide, 0u);
    } else if (active_panel == WSAP_PANEL_PROBLEMS) {
        add_svg_btn(hdr, "Open Problems in Editor Tab", WUI_TK_SVG_EXPAND,
                    "ide-icon-btn", "Open Problems in Editor Tab",
                    open_problems_tab_cb, ide, 0u);
    }
    if (dock == WSAP_DOCK_BOTTOM || count <= 3u ||
        active_panel == WSAP_PANEL_TERMINAL || active_panel == WSAP_PANEL_PROBLEMS) {
        dock_close_ctx *cctx = malloc(sizeof(*cctx));
        if (cctx) {
            cctx->ide = ide;
            cctx->dock = (int)dock;
            wui_tk_button *close_btn = add_svg_btn(
                hdr, "Close Panel", WUI_TK_SVG_CLOSE, "ide-icon-btn",
                "Close Panel", close_dock_btn_cb, cctx, 0u);
            if (close_btn) {
                wui_tk_widget_set_destroy_observer(wui_tk_button_widget(close_btn),
                                                   free_ud_cb, cctx);
            } else {
                free(cctx);
            }
        }
    }

    bool active_changed = (!slot->has_active || slot->active_panel != (int)active_panel);
    bool should_fade = (slot->has_active && active_changed &&
                        active_panel != WSAP_PANEL_TERMINAL);
    dock_tab_indicator *ind = add_dock_tab_indicator(
        ide, body, (int)dock, active_idx, slot, active_changed, should_fade);
    slot->has_active = true;
    slot->active_panel = (int)active_panel;

    wui_tk_widget *content = wui_tk_column_new(body);
    if (content) {
        wui_tk_widget_set_class(content, "ide-pane-content");
        build_dock_panel_content(ide, content, active_panel);
        int sy = ((size_t)active_panel < WSAP_PANEL_COUNT) ? slot->scroll_y[active_panel] : 0;
        if (sy <= 0 && (size_t)active_panel < 5u) {
            sy = ide->left_scroll_y[active_panel];
        }
        if (sy > 0) {
            wui_tk_widget *new_list = find_scroll_list_in(content);
            if (new_list) {
                (void)wui_tk_widget_set_scroll_offset(new_list, (wui_tk_vec2i){ 0, sy });
            }
        }
        if (ind && ind->fade_pending) {
            apply_subtree_opacity(content, 0.25f);
        }
    }

    if (dock == WSAP_DOCK_LEFT && ide->window && ide->modal_kind == WSAP_MODAL_NONE) {
        wui_tk_surface *surf = wui_tk_yasl_ui_surface(ide->window);
        if (surf && !wui_tk_surface_focused(surf)) {
            wsap_editor_view *ev = wsap_ide_active_editor(ide);
            wsap_terminal_view *tv = wsap_ide_active_term_view(ide);
            if (ev) {
                wui_tk_widget_focus(&ev->widget);
            } else if (tv) {
                wui_tk_widget_focus(&tv->widget);
            } else if (ide->ui_root) {
                wui_tk_widget_focus(ide->ui_root);
            }
        }
    }
    wsap_ide_update_statusbar(ide);
}

void wsap_panels_rebuild_left(wsap_ide *ide)
{
    rebuild_dock(ide, WSAP_DOCK_LEFT);
}

void wsap_panels_rebuild_right(wsap_ide *ide)
{
    rebuild_dock(ide, WSAP_DOCK_RIGHT);
}

void wsap_panels_rebuild_bottom(wsap_ide *ide)
{
    rebuild_dock(ide, WSAP_DOCK_BOTTOM);
}

void wsap_panels_rebuild_all(wsap_ide *ide)
{
    if (!ide) {
        return;
    }
    wsap_panels_rebuild_left(ide);
    wsap_panels_rebuild_right(ide);
    wsap_panels_rebuild_bottom(ide);
}

/* --- Settings Editor view --- */

static void open_icon_pack_picker_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    wsap_ide *ide = ud;
    if (ide) {
        wsap_modals_open(ide, WSAP_MODAL_ICON_PACKS);
    }
}

static void open_python_venv_picker_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    wsap_ide *ide = ud;
    if (ide) {
        wsap_modals_open(ide, WSAP_MODAL_PYTHON_VENVS);
    }
}

static void rebuild_settings_root(wsap_ide *ide, wui_tk_widget *root);

static void refresh_settings_view(wsap_ide *ide)
{
    wui_tk_widget *root = find_tab_custom_root(ide->pane_root, WSAP_ITEM_SETTINGS);
    if (root) {
        rebuild_settings_root(ide, root);
    }
}

typedef struct settings_nav_ctx {
    wsap_ide *ide;
    size_t index;
} settings_nav_ctx;

static bool settings_nav_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    (void)widget;
    settings_nav_ctx *ctx = ud;
    if (!ctx || !ctx->ide || !ev || ev->kind != WUI_TK_EVENT_POINTER) {
        return false;
    }
    const wui_tk_pointer_event *p = &ev->data.pointer;
    if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
        ctx->ide->settings_nav_index = ctx->index;
        refresh_settings_view(ctx->ide);
        return true;
    }
    return false;
}

static void settings_line_num_cb(wui_tk_button *btn, void *ud)
{
    wsap_ide *ide = ud;
    ide->settings.line_numbers = (uint8_t)(uintptr_t)wui_tk_button_widget(btn)->userdata;
    sync_all_settings(ide);
    refresh_settings_view(ide);
}

static void settings_toggle_cb(wui_tk_toggle *toggle, bool checked, void *ud)
{
    if (!toggle || !ud) {
        return;
    }
    wsap_ide *ide = ud;
    int id = (int)(uintptr_t)wui_tk_toggle_widget(toggle)->userdata;
    switch (id) {
    case 0:
        ide->settings.dark_mode = checked;
        if (ide->theme && ide->theme->dark != checked) {
            const wsap_theme *alt = wsap_theme_toggle_mode(ide->theme);
            if (alt) {
                wsap_ide_apply_theme(ide, alt->name);
            }
        }
        break;
    case 1: ide->settings.soft_tabs = checked; break;
    case 2: ide->settings.soft_wrap = checked; break;
    case 3: ide->settings.inlay_hints = checked; break;
    case 4: ide->settings.format_on_save = checked; break;
    case 5: ide->settings.lsp_enabled = checked; break;
    case 6: ide->settings.trust_all_worktrees = checked; break;
    case 7: ide->settings.left_dock_open = checked; break;
    case 8: ide->settings.right_dock_open = checked; break;
    case 9: ide->settings.bottom_dock_open = checked; break;
    case 10:
        ide->settings.show_fps_overlay = checked;
        ide->show_fps = checked;
        wsap_ide_apply_fps_overlay_settings(ide);
        break;
    case 11: ide->settings.vim_mode = checked; break;
    case 12:
        ide->settings.show_minimap = checked;
        wsap_ide_apply_minimap_setting(ide);
        break;
    case 13: ide->settings.server_side_decorations = checked; break;
    default:
        return;
    }
    sync_all_settings(ide);
    refresh_settings_view(ide);
}

static void settings_step_cb(wui_tk_button *btn, void *ud)
{
    wsap_ide *ide = ud;
    int id = (int)(uintptr_t)wui_tk_button_widget(btn)->userdata;
    switch (id) {
    case 0:
        wsap_settings_zoom_ui(&ide->settings, -1.0f);
        wsap_ide_apply_theme(ide, ide->theme ? ide->theme->name : "One Dark");
        break;
    case 1:
        wsap_settings_zoom_ui(&ide->settings, 1.0f);
        wsap_ide_apply_theme(ide, ide->theme ? ide->theme->name : "One Dark");
        break;
    case 2: wsap_settings_zoom_buffer(&ide->settings, -1.0f); break;
    case 3: wsap_settings_zoom_buffer(&ide->settings, 1.0f); break;
    case 4:
        if (ide->settings.tab_size > 1u) ide->settings.tab_size--;
        break;
    case 5:
        if (ide->settings.tab_size < 16u) ide->settings.tab_size++;
        break;
    case 7:
        if (ide->settings.left_dock_width > 160.0f) ide->settings.left_dock_width -= 20.0f;
        break;
    case 8:
        if (ide->settings.left_dock_width < 600.0f) ide->settings.left_dock_width += 20.0f;
        break;
    case 9:
        if (ide->settings.right_dock_width > 160.0f) ide->settings.right_dock_width -= 20.0f;
        break;
    case 10:
        if (ide->settings.right_dock_width < 600.0f) ide->settings.right_dock_width += 20.0f;
        break;
    case 11:
        if (ide->settings.bottom_dock_height > 100.0f) ide->settings.bottom_dock_height -= 20.0f;
        break;
    case 12:
        if (ide->settings.bottom_dock_height < 520.0f) ide->settings.bottom_dock_height += 20.0f;
        break;
    default:
        break;
    }
    sync_all_settings(ide);
    refresh_settings_view(ide);
}

static void settings_save_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    wsap_ide *ide = ud;
    if (wsap_settings_save(&ide->settings)) {
        wsap_ide_show_toast(ide, "Settings saved", NULL);
    } else {
        wsap_ide_show_toast(ide, "Failed to save settings", NULL);
    }
}

static void add_settings_section(wui_tk_widget *parent, const char *title)
{
    wui_tk_label *lbl = wui_tk_label_new(parent, title);
    if (lbl) {
        wui_tk_widget_set_class(wui_tk_label_widget(lbl), "ide-settings-section");
    }
}

static wui_tk_widget *add_settings_row(wui_tk_widget *parent, const char *label,
                                       const char *desc)
{
    wui_tk_widget *row = wui_tk_row_new(parent);
    if (!row) {
        return NULL;
    }
    wui_tk_widget_set_class(row, "ide-settings-row");

    wui_tk_widget *info = wui_tk_column_new(row);
    if (info) {
        wui_tk_widget_set_class(info, "ide-settings-info");
        wui_tk_label *lbl = wui_tk_label_new(info, label);
        if (lbl) {
            wui_tk_widget_set_class(wui_tk_label_widget(lbl), "ide-settings-label");
        }
        if (desc && desc[0]) {
            wui_tk_label *dl = wui_tk_label_new(info, desc);
            if (dl) {
                wui_tk_widget_set_class(wui_tk_label_widget(dl), "ide-settings-desc");
            }
        }
    }

    wui_tk_widget *ctrl = wui_tk_row_new(row);
    if (ctrl) {
        wui_tk_widget_set_class(ctrl, "ide-settings-ctrl");
    }
    return ctrl ? ctrl : row;
}

static uint32_t fps_metric_count_bits(uint32_t mask)
{
    uint32_t v = mask & WSAP_FPS_METRIC_ALL;
    uint32_t n = 0u;
    while (v != 0u) {
        n += (v & 1u);
        v >>= 1u;
    }
    return n;
}

static bool settings_fps_expand_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    (void)widget;
    wsap_ide *ide = ud;
    if (!ide || !ev || ev->kind != WUI_TK_EVENT_POINTER) {
        return false;
    }
    const wui_tk_pointer_event *p = &ev->data.pointer;
    if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
        panel_extra_state *ps = panel_extra_for(ide);
        if (!ps) {
            return false;
        }
        ps->fps_panel_expanded = !ps->fps_panel_expanded;
        refresh_settings_view(ide);
        return true;
    }
    return false;
}

static void settings_fps_metric_cb(wui_tk_toggle *tog, bool checked, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide || !tog) {
        return;
    }
    uint32_t bit = (uint32_t)(uintptr_t)wui_tk_toggle_widget(tog)->userdata;
    if (checked) {
        ide->settings.fps_overlay_flags |= bit;
    } else {
        ide->settings.fps_overlay_flags &= ~bit;
    }
    wsap_ide_apply_fps_overlay_settings(ide);
    refresh_settings_view(ide);
}

static void settings_fps_preset_cb(wui_tk_button *btn, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide || !btn) {
        return;
    }
    ide->settings.fps_overlay_flags =
        (uint32_t)(uintptr_t)wui_tk_button_widget(btn)->userdata;
    wsap_ide_apply_fps_overlay_settings(ide);
    refresh_settings_view(ide);
}

static void settings_fps_reset_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    wsap_ide *ide = ud;
    if (!ide) {
        return;
    }
    wsap_ide_reset_frame_stats(ide);
    wsap_ide_show_toast(ide, "Performance counters reset", NULL);
}

typedef struct fps_metric_item {
    const char *label;
    uint32_t bit;
} fps_metric_item;

static void add_fps_metric_group(wui_tk_widget *parent, const char *title,
                                 const fps_metric_item *items, size_t count,
                                 uint32_t flags, wsap_ide *ide)
{
    add_settings_section(parent, title);
    wui_tk_widget *grid = wui_tk_row_new(parent);
    if (!grid) {
        return;
    }
    wui_tk_widget *cols[2] = { wui_tk_column_new(grid), wui_tk_column_new(grid) };
    for (int c = 0; c < 2; c++) {
        if (cols[c]) {
            wui_tk_widget_set_class(cols[c], "ide-settings-info");
        }
    }
    size_t half = (count + 1u) / 2u;
    for (size_t i = 0u; i < count; i++) {
        wui_tk_widget *col = cols[i < half ? 0 : 1];
        if (!col) {
            continue;
        }
        wui_tk_widget *crow = wui_tk_row_new(col);
        if (!crow) {
            continue;
        }
        wui_tk_widget_set_class(crow, "ide-row");
        bool on = (flags & items[i].bit) != 0u;
        wui_tk_toggle *cb = wui_tk_toggle_new(crow, WUI_TK_TOGGLE_CHECKBOX,
                                              items[i].label, on);
        if (cb) {
            wui_tk_toggle_widget(cb)->userdata = (void *)(uintptr_t)items[i].bit;
            wui_tk_checkbox_on_toggle(cb, settings_fps_metric_cb, ide);
        }
    }
}

static void add_settings_fps_overlay(wui_tk_widget *parent, wsap_ide *ide)
{
    panel_extra_state *ps = panel_extra_for(ide);
    bool fps_expanded = ps && ps->fps_panel_expanded;
    uint32_t flags = ide->settings.fps_overlay_flags & WSAP_FPS_METRIC_ALL;
    uint32_t enabled_n = fps_metric_count_bits(flags);

    wui_tk_widget *row = wui_tk_row_new(parent);
    if (!row) {
        return;
    }
    wui_tk_widget_set_class(row, "ide-settings-row");

    wui_tk_widget *left = wui_tk_row_new(row);
    if (left) {
        wui_tk_widget_set_class(left, "ide-settings-info");
        wui_tk_widget_set_event_handler(left, settings_fps_expand_cb, ide);
        wui_tk_widget *head = wui_tk_row_new(left);
        if (head) {
            wui_tk_color chev_col = ide->theme ? ide->theme->fg_muted : wui_tk_rgb(130, 136, 148);
            wsap_icon_add_widget(ide->icon_cache, head,
                                 fps_expanded
                                     ? WSAP_ICON_CHEVRON_DOWN : WSAP_ICON_CHEVRON_RIGHT,
                                 chev_col, 12u, "ide-tree-chev");
            wui_tk_label *lbl = wui_tk_label_new(head, "Performance Overlay");
            if (lbl) {
                wui_tk_widget_set_class(wui_tk_label_widget(lbl), "ide-settings-label");
            }
        }
        wui_tk_label *dl = wui_tk_label_new(
            left, "Choose frame, pipeline, latency, and system metrics in the HUD");
        if (dl) {
            wui_tk_widget_set_class(wui_tk_label_widget(dl), "ide-settings-desc");
        }
    }

    wui_tk_widget *ctrl = wui_tk_row_new(row);
    if (ctrl) {
        wui_tk_widget_set_class(ctrl, "ide-settings-ctrl");
        char summary[40];
        if (ide->settings.show_fps_overlay) {
            snprintf(summary, sizeof(summary), "%u/18 metrics", enabled_n);
        } else {
            snprintf(summary, sizeof(summary), "Off (%u selected)", enabled_n);
        }
        wui_tk_label *sl = wui_tk_label_new(ctrl, summary);
        if (sl) {
            wui_tk_widget_set_class(wui_tk_label_widget(sl), "ide-settings-desc");
        }
        wui_tk_toggle *tog = wui_tk_toggle_new(ctrl, WUI_TK_TOGGLE_SWITCH, "",
                                               ide->settings.show_fps_overlay);
        if (tog) {
            wui_tk_toggle_widget(tog)->userdata = (void *)(uintptr_t)10;
            wui_tk_checkbox_on_toggle(tog, settings_toggle_cb, ide);
        }
    }

    if (!fps_expanded) {
        return;
    }

    wui_tk_widget *indent_row = wui_tk_row_new(parent);
    if (!indent_row) {
        return;
    }
    wui_tk_widget *pad = wui_tk_row_new(indent_row);
    if (pad) {
        wui_tk_widget_set_fixed_size(pad, (wui_tk_vec2i){ 20, 0 });
    }
    wui_tk_widget *inner = wui_tk_column_new(indent_row);
    if (!inner) {
        return;
    }
    wui_tk_widget_set_class(inner, "ide-settings-info");

    static const struct {
        const char *label;
        uint32_t mask;
    } k_presets[] = {
        { "Minimal", WSAP_FPS_METRIC_FPS },
        { "Default", WSAP_FPS_METRIC_DEFAULT },
        { "Latency",
          WSAP_FPS_METRIC_FPS | WSAP_FPS_METRIC_FRAME_TIME |
          WSAP_FPS_METRIC_CPU_TIME | WSAP_FPS_METRIC_GPU_TIME |
          WSAP_FPS_METRIC_DISPLAY_TIME | WSAP_FPS_METRIC_PRESENT_TIME |
          WSAP_FPS_METRIC_INPUT_PRESENT | WSAP_FPS_METRIC_INPUT_SCREEN |
          WSAP_FPS_METRIC_PACING_JITTER },
        { "All", WSAP_FPS_METRIC_ALL },
        { "None", 0u },
    };

    wui_tk_widget *bar = wui_tk_row_new(inner);
    if (bar) {
        wui_tk_widget_set_class(bar, "ide-settings-list-row");
        for (size_t i = 0u; i < 5u; i++) {
            uint32_t mask = k_presets[i].mask;
            const char *bcls = (flags == mask) ? "ide-seg-btn active" : "ide-btn-compact";
            add_btn(bar, k_presets[i].label, bcls, settings_fps_preset_cb,
                    ide, (uintptr_t)mask);
        }
        wui_tk_widget *sp = wui_tk_row_new(bar);
        if (sp) {
            wui_tk_widget_set_class(sp, "ide-spacer");
        }
        add_btn(bar, "Reset Stats", "ide-btn-compact", settings_fps_reset_cb, ide, 0u);
    }

    static const fps_metric_item k_frame_metrics[] = {
        { "FPS", WSAP_FPS_METRIC_FPS },
        { "Frame Time", WSAP_FPS_METRIC_FRAME_TIME },
        { "1% Low FPS", WSAP_FPS_METRIC_ONE_PCT_LOW },
        { "Slow Frames", WSAP_FPS_METRIC_SLOW_FRAMES },
        { "Pacing Jitter", WSAP_FPS_METRIC_PACING_JITTER },
        { "Frame Graph", WSAP_FPS_METRIC_GRAPH },
    };
    static const fps_metric_item k_pipe_metrics[] = {
        { "CPU Compose", WSAP_FPS_METRIC_CPU_TIME },
        { "GPU Time", WSAP_FPS_METRIC_GPU_TIME },
        { "Present Time", WSAP_FPS_METRIC_PRESENT_TIME },
        { "Display Time", WSAP_FPS_METRIC_DISPLAY_TIME },
        { "Input to Present", WSAP_FPS_METRIC_INPUT_PRESENT },
        { "Input to Screen", WSAP_FPS_METRIC_INPUT_SCREEN },
    };
    static const fps_metric_item k_sys_metrics[] = {
        { "Frame Count", WSAP_FPS_METRIC_FRAME_COUNT },
        { "Uptime", WSAP_FPS_METRIC_UPTIME },
        { "Renderer & DPR", WSAP_FPS_METRIC_RENDERER },
        { "Scene Ops", WSAP_FPS_METRIC_SCENE_OPS },
        { "Memory (RSS)", WSAP_FPS_METRIC_MEMORY_RSS },
        { "LSP Status", WSAP_FPS_METRIC_LSP_STATS },
    };

    add_fps_metric_group(inner, "Frame & Pacing", k_frame_metrics, 6u, flags, ide);
    add_fps_metric_group(inner, "Pipeline & Latency", k_pipe_metrics, 6u, flags, ide);
    add_fps_metric_group(inner, "System & Engine", k_sys_metrics, 6u, flags, ide);
}

static void add_settings_toggle(wui_tk_widget *parent, const char *label,
                                const char *desc, bool checked, int id, wsap_ide *ide)
{
    wui_tk_widget *ctrl = add_settings_row(parent, label, desc);
    wui_tk_toggle *tog = wui_tk_toggle_new(ctrl, WUI_TK_TOGGLE_SWITCH, "", checked);
    if (tog) {
        wui_tk_toggle_widget(tog)->userdata = (void *)(uintptr_t)id;
        wui_tk_checkbox_on_toggle(tog, settings_toggle_cb, ide);
    }
}

static void add_settings_stepper(wui_tk_widget *parent, const char *label,
                                 const char *desc, const char *value_text,
                                 int dec_id, int inc_id, wsap_ide *ide)
{
    wui_tk_widget *ctrl = add_settings_row(parent, label, desc);
    wui_tk_widget *grp = wui_tk_row_new(ctrl);
    if (!grp) {
        return;
    }
    wui_tk_widget_set_class(grp, "ide-stepper");
    add_svg_btn(grp, "Decrease", WUI_TK_SVG_MINUS, "ide-stepper-btn",
                "Decrease", settings_step_cb, ide, (uintptr_t)dec_id);
    wui_tk_widget *val_box = wui_tk_row_new(grp);
    if (val_box) {
        wui_tk_widget_set_class(val_box, "ide-stepper-val");
        wui_tk_label_new(val_box, value_text);
    }
    add_svg_btn(grp, "Increase", WUI_TK_SVG_PLUS, "ide-stepper-btn",
                "Increase", settings_step_cb, ide, (uintptr_t)inc_id);
}

typedef struct settings_focus_bar {
    wui_tk_widget widget;
    wsap_ide *ide;
} settings_focus_bar;

static void settings_focus_bar_paint(const wui_tk_widget *widget, wui_tk_paint_context *paint)
{
    const settings_focus_bar *fb = (const settings_focus_bar *)widget;
    wui_tk_rect2i b = wui_tk_paint_bounds(paint);
    if (b.width <= 0 || b.height <= 0) {
        return;
    }
    wui_tk_color accent = (fb->ide && fb->ide->theme)
        ? fb->ide->theme->accent
        : wui_tk_rgb(97, 175, 239);
    wui_tk_paint_rect(paint, (wui_tk_rect2i){ 0, 0, b.width, b.height }, accent);
}

static const wui_tk_widget_ops WSAP_SETTINGS_FOCUS_BAR_OPS = {
    .name = "wsap_settings_focus_bar",
    .paint = settings_focus_bar_paint,
};

static void rebuild_settings_root(wsap_ide *ide, wui_tk_widget *root)
{
    wsap_ui_clear_children(root);
    panel_extra_state *ps = panel_extra_for(ide);

    static const char *const cats[] = {
        "Appearance", "Editor", "Layout", "Language & Tools", "Security"
    };
    static const char *const descs[] = {
        "Theme, icons, fonts, and display options",
        "Indentation, wrapping, line numbers, and editing behavior",
        "Initial visibility and dimensions for sidebar and bottom docks",
        "Language servers, Python environments, and custom toolchains",
        "Workspace trust permissions for tasks and local tools"
    };

    wui_tk_widget *nav_outer = wui_tk_row_new(root);
    wui_tk_widget_set_fixed_size(nav_outer, (wui_tk_vec2i){ 200, 0 });
    if (ide->settings_focus_nav) {
        settings_focus_bar *fb = calloc(1u, sizeof(*fb));
        if (fb) {
            fb->ide = ide;
            wui_tk_widget_init(&fb->widget, &WSAP_SETTINGS_FOCUS_BAR_OPS, fb);
            fb->widget.impl.owns_storage = true;
            wui_tk_widget_set_pointer_transparent(&fb->widget, true);
            wui_tk_widget_set_fixed_size(&fb->widget, (wui_tk_vec2i){ 2, 0 });
            if (!wui_tk_widget_add_child(nav_outer, &fb->widget)) {
                wui_tk_widget_destroy(&fb->widget);
            }
        }
    }
    wui_tk_widget *nav = wui_tk_column_new(nav_outer);
    wui_tk_widget_set_class(nav, "ide-settings-nav");
    wui_tk_widget_set_fixed_size(nav, (wui_tk_vec2i){ ide->settings_focus_nav ? 198 : 200, 0 });
    wui_tk_label *nav_title = wui_tk_label_new(nav, "Settings");
    if (nav_title) {
        wui_tk_widget_set_class(wui_tk_label_widget(nav_title), "ide-settings-nav-title");
    }
    /* Use rows with labels instead of buttons because wui_tk_button centers text unconditionally. */
    for (size_t i = 0u; i < WSAP_SETTINGS_NAV_COUNT; i++) {
        bool is_active = (ide->settings_nav_index == i);
        const char *cls = is_active
            ? "ide-settings-nav-item active"
            : "ide-settings-nav-item";
        wui_tk_widget *item = wui_tk_row_new(nav);
        if (!item) {
            continue;
        }
        wui_tk_widget_set_class(item, cls);
        wui_tk_widget_set_tooltip(item, cats[i]);
        wui_tk_widget_set_focusable(item, true);
        settings_nav_ctx *ctx = malloc(sizeof(*ctx));
        if (ctx) {
            ctx->ide = ide;
            ctx->index = i;
            wui_tk_widget_set_event_handler(item, settings_nav_event_cb, ctx);
            wui_tk_widget_set_destroy_observer(item, free_ud_cb, ctx);
        }
        wui_tk_label_new(item, cats[i]);
        if (is_active && ide->settings_focus_nav) {
            wui_tk_widget_focus(item);
        }
    }

    wui_tk_widget *main_col = wui_tk_column_new(root);
    wui_tk_widget_set_class(main_col, "ide-center");

    size_t cat = ide->settings_nav_index < WSAP_SETTINGS_NAV_COUNT
        ? ide->settings_nav_index : 0u;
    wui_tk_widget *hdr = wui_tk_row_new(main_col);
    wui_tk_widget_set_class(hdr, "ide-settings-hdr");
    wui_tk_widget *meta = wui_tk_column_new(hdr);
    if (meta) {
        wui_tk_widget_set_class(meta, "ide-settings-hdr-meta");
        wui_tk_label *ht = wui_tk_label_new(meta, cats[cat]);
        if (ht) {
            wui_tk_widget_set_class(wui_tk_label_widget(ht), "ide-settings-hdr-title");
        }
        wui_tk_label *hs = wui_tk_label_new(meta, descs[cat]);
        if (hs) {
            wui_tk_widget_set_class(wui_tk_label_widget(hs), "ide-settings-hdr-sub");
        }
    }
    wui_tk_widget *acts = wui_tk_row_new(hdr);
    if (acts) {
        wui_tk_widget_set_class(acts, "ide-settings-hdr-actions");
        add_btn(acts, "Open settings.json", "ide-btn-compact", dispatch_btn_cb, ide,
                (uintptr_t)WSAP_ACT_ZED_OPEN_SETTINGS_FILE);
        add_btn(acts, "Save Settings", "ide-btn-accent", settings_save_cb, ide, 0u);
    }

    wui_tk_widget *body = wui_tk_column_new(main_col);
    wui_tk_widget_set_class(body, "ide-settings-content");

    if (ps && ps->settings_nav_collapsed[cat]) {
        wui_tk_label *cl = wui_tk_label_new(
            body, "Entry collapsed. Expand the navigation entry to show settings.");
        if (cl) {
            wui_tk_widget_set_class(wui_tk_label_widget(cl), "ide-settings-desc");
        }
        return;
    }

    char val[64];
    switch (cat) {
    case 0: {
        wui_tk_widget *tctrl = add_settings_row(
            body, "Theme", "Active color palette for editor and workspace chrome");
        add_btn(tctrl, ide->theme ? ide->theme->name : "One Dark",
                "ide-btn-compact", dispatch_btn_cb, ide,
                (uintptr_t)WSAP_ACT_THEME_SELECTOR_TOGGLE);
        wui_tk_widget *ictrl = add_settings_row(
            body, "Icon Pack", "File and folder icon theme displayed in tabs and sidebar");
        const char *ipname = (ide->icon_pack && wsap_icon_pack_name(ide->icon_pack))
            ? wsap_icon_pack_name(ide->icon_pack) : "Built-in";
        add_btn(ictrl, ipname, "ide-btn-compact", open_icon_pack_picker_cb, ide, 0u);
        add_settings_toggle(body, "Dark Mode",
                            "Switch between dark and light variants of the active theme",
                            ide->settings.dark_mode, 0, ide);
        add_settings_toggle(body, "Server-side decorations",
                            "Use compositor-drawn window decorations; takes effect next launch",
                            ide->settings.server_side_decorations, 13, ide);
        snprintf(val, sizeof(val), "%.0f px", ide->settings.ui_font_size);
        add_settings_stepper(body, "UI Font Size",
                             "Text size for menus, tabs, sidebar panels, and dialogs",
                             val, 0, 1, ide);
        snprintf(val, sizeof(val), "%.0f px", ide->settings.buffer_font_size);
        add_settings_stepper(body, "Buffer Font Size",
                             "Text size for code editors and integrated terminals",
                             val, 2, 3, ide);
        add_settings_fps_overlay(body, ide);
        break;
    }
    case 1: {
        snprintf(val, sizeof(val), "%u", ide->settings.tab_size ? ide->settings.tab_size : 4u);
        add_settings_stepper(body, "Tab Size",
                             "Number of spaces representing one indentation level",
                             val, 4, 5, ide);
        add_settings_toggle(body, "Soft Tabs",
                            "Insert spaces instead of literal tab characters",
                            ide->settings.soft_tabs, 1, ide);
        add_settings_toggle(body, "Soft Wrap",
                            "Wrap long lines to fit inside the editor viewport",
                            ide->settings.soft_wrap, 2, ide);
        wui_tk_widget *lctrl = add_settings_row(
            body, "Line Numbers", "Gutter numbering style shown beside buffer lines");
        wui_tk_widget *seg = wui_tk_row_new(lctrl);
        if (seg) {
            static const char *const ln_labels[3] = { "Off", "Absolute", "Relative" };
            wui_tk_widget_set_class(seg, "ide-seg-group");
            for (uint8_t m = 0u; m < 3u; m++) {
                const char *scls = (ide->settings.line_numbers == m)
                    ? "ide-seg-btn active" : "ide-seg-btn";
                add_btn(seg, ln_labels[m], scls, settings_line_num_cb, ide, (uintptr_t)m);
            }
        }
        add_settings_toggle(body, "Inlay Hints",
                            "Show inline type and parameter annotations from LSP",
                            ide->settings.inlay_hints, 3, ide);
        add_settings_toggle(body, "Format on Save",
                            "Run the active formatter whenever a file is saved",
                            ide->settings.format_on_save, 4, ide);
        add_settings_toggle(body, "Minimap",
                            "Show a scaled code overview along the right edge of wide editors",
                            ide->settings.show_minimap, 12, ide);
        add_settings_toggle(body, "Vim Mode",
                            "Enable modal normal, insert, and visual editing keys",
                            ide->settings.vim_mode, 11, ide);
        break;
    }
    case 2:
        add_settings_toggle(body, "Left Dock Open",
                            "Show Files, Search, Git, Outline, and Roots sidebar",
                            ide->settings.left_dock_open, 7, ide);
        snprintf(val, sizeof(val), "%.0f px", ide->settings.left_dock_width);
        add_settings_stepper(body, "Left Dock Width",
                             "Default width of the left sidebar in pixels",
                             val, 7, 8, ide);
        add_settings_toggle(body, "Right Dock Open",
                            "Show Diagnostics and Call Hierarchy sidebar",
                            ide->settings.right_dock_open, 8, ide);
        snprintf(val, sizeof(val), "%.0f px", ide->settings.right_dock_width);
        add_settings_stepper(body, "Right Dock Width",
                             "Default width of the right sidebar in pixels",
                             val, 9, 10, ide);
        add_settings_toggle(body, "Bottom Dock Open",
                            "Show Problems, Terminal, Debug, and Console panel",
                            ide->settings.bottom_dock_open, 9, ide);
        snprintf(val, sizeof(val), "%.0f px", ide->settings.bottom_dock_height);
        add_settings_stepper(body, "Bottom Dock Height",
                             "Default height of the bottom panel in pixels",
                             val, 11, 12, ide);
        break;
    case 3: {
        add_settings_toggle(body, "LSP Enabled",
                            "Start language servers for diagnostics, completion, and hover",
                            ide->settings.lsp_enabled, 5, ide);
        const char *venv = ide->settings.python_venv;
        const char *active_venv = wsap_ide_active_python_venv(ide);
        char venv_desc[320];
        if (venv && venv[0]) {
            snprintf(venv_desc, sizeof(venv_desc), "%s", venv);
        } else if (active_venv && active_venv[0]) {
            snprintf(venv_desc, sizeof(venv_desc), "Auto-detect (%s)", active_venv);
        } else {
            snprintf(venv_desc, sizeof(venv_desc), "Auto-detect (system)");
        }
        wui_tk_widget *vctrl = add_settings_row(body, "Python Environment", venv_desc);
        add_btn(vctrl, "Select...", "ide-btn-compact", open_python_venv_picker_cb, ide, 0u);
        add_settings_section(body, "Toolchains");
        for (size_t i = 0u; i < ide->toolchains.count; i++) {
            const wsap_toolchain *tc = &ide->toolchains.items[i];
            wui_tk_widget *lrow = wui_tk_row_new(body);
            if (!lrow) {
                continue;
            }
            wui_tk_widget_set_class(lrow, "ide-settings-list-row");
            wui_tk_widget *info = wui_tk_column_new(lrow);
            if (info) {
                wui_tk_widget_set_class(info, "ide-settings-info");
                char title_buf[128];
                snprintf(title_buf, sizeof(title_buf), "%.48s%s%.40s%s",
                         tc->name ? tc->name : "tool",
                         (tc->language && tc->language[0]) ? "  [" : "",
                         tc->language ? tc->language : "",
                         (tc->language && tc->language[0]) ? "]" : "");
                wui_tk_label *tl = wui_tk_label_new(info, title_buf);
                if (tl) {
                    wui_tk_widget_set_class(wui_tk_label_widget(tl), "ide-settings-label");
                }
                if (tc->path && tc->path[0]) {
                    wui_tk_label *pl = wui_tk_label_new(info, tc->path);
                    if (pl) {
                        wui_tk_widget_set_class(wui_tk_label_widget(pl), "ide-settings-desc");
                    }
                }
            }
        }
        wui_tk_widget *tctrl = add_settings_row(
            body, "Custom Toolchain",
            "Register an external compiler, runner, or language tool");
        add_btn(tctrl, "+ Add Toolchain", "ide-btn-compact", dispatch_btn_cb, ide,
                (uintptr_t)WSAP_ACT_TOOLCHAIN_ADD_TOOLCHAIN);
        break;
    }
    case 4:
        add_settings_toggle(body, "Trust All Worktrees",
                            "Allow running tasks and language servers without prompting",
                            ide->settings.trust_all_worktrees, 6, ide);
        add_settings_section(body, "Trusted Paths");
        if (ide->settings.trusted_path_count == 0u) {
            wui_tk_label *el = wui_tk_label_new(body, "No trusted paths configured");
            if (el) {
                wui_tk_widget_set_class(wui_tk_label_widget(el), "ide-settings-desc");
            }
        } else {
            for (size_t i = 0u; i < ide->settings.trusted_path_count; i++) {
                wui_tk_widget *lrow = wui_tk_row_new(body);
                if (!lrow) {
                    continue;
                }
                wui_tk_widget_set_class(lrow, "ide-settings-list-row");
                wui_tk_label *lbl = wui_tk_label_new(lrow, ide->settings.trusted_paths[i]);
                if (lbl) {
                    wui_tk_widget_set_class(wui_tk_label_widget(lbl), "ide-settings-label");
                }
            }
        }
        break;
    default:
        break;
    }
}

wui_tk_widget *wsap_panels_build_settings_view(wsap_ide *ide)
{
    if (!ide) {
        return NULL;
    }
    wui_tk_widget *root = wui_tk_row_new(NULL);
    if (!root) {
        return NULL;
    }
    wui_tk_widget_set_class(root, "ide-body");
    rebuild_settings_root(ide, root);
    return root;
}

void wsap_panels_settings_set_nav_collapsed(wsap_ide *ide, bool collapsed)
{
    if (!ide) {
        return;
    }
    size_t cat = ide->settings_nav_index < WSAP_SETTINGS_NAV_COUNT
        ? ide->settings_nav_index : 0u;
    panel_extra_state *ps = panel_extra_for(ide);
    if (!ps || ps->settings_nav_collapsed[cat] == collapsed) {
        return;
    }
    ps->settings_nav_collapsed[cat] = collapsed;
    refresh_settings_view(ide);
}

/* --- Keymap Editor view --- */

static void refresh_keymap_list(wsap_ide *ide, wui_tk_widget *list);

static wui_tk_widget *find_keymap_list(wsap_ide *ide)
{
    wui_tk_widget *root = find_tab_custom_root(ide->pane_root, WSAP_ITEM_KEYMAP);
    return root ? wui_tk_widget_child_at(root, 1u) : NULL;
}

static void keymap_filter_change_cb(wui_tk_input *in, void *ud)
{
    wsap_ide *ide = ud;
    copy_str(ide->keymap_filter_query, sizeof(ide->keymap_filter_query),
             wui_tk_input_text(in));
    wui_tk_widget *list = find_keymap_list(ide);
    if (list) {
        refresh_keymap_list(ide, list);
    }
}

static void keymap_conflict_cb(wui_tk_button *btn, void *ud)
{
    wsap_ide *ide = ud;
    ide->keymap_conflict_filter = !ide->keymap_conflict_filter;
    wui_tk_widget_set_class(wui_tk_button_widget(btn),
                            ide->keymap_conflict_filter ? "ide-btn-accent" : "ide-btn-compact");
    wui_tk_widget *list = find_keymap_list(ide);
    if (list) {
        refresh_keymap_list(ide, list);
    }
}

static void keymap_save_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    wsap_ide *ide = ud;
    char *path = wsap_settings_keymap_path();
    if (!path) {
        wsap_ide_show_toast(ide, "Failed to resolve keymap.json path", NULL);
        return;
    }
    bool ok = ide->keymap && wsap_keymap_save_user(ide->keymap, path);
    free(path);
    wsap_ide_show_toast(ide, ok ? "Saved keymap.json" : "Failed to save keymap.json", NULL);
}

static void keymap_edit_cb(wui_tk_button *btn, void *ud)
{
    wsap_ide *ide = ud;
    ide->keymap_selected = (size_t)(uintptr_t)wui_tk_button_widget(btn)->userdata;
    wsap_dispatch_action(ide, WSAP_ACT_KEYMAP_EDITOR_EDIT_BINDING, NULL);
}

static void keymap_delete_cb(wui_tk_button *btn, void *ud)
{
    wsap_ide *ide = ud;
    size_t idx = (size_t)(uintptr_t)wui_tk_button_widget(btn)->userdata;
    if (ide->keymap && wsap_keymap_remove_binding(ide->keymap, idx)) {
        wsap_ide_show_toast(ide, "Removed binding", NULL);
    }
    wui_tk_widget *list = find_keymap_list(ide);
    if (list) {
        refresh_keymap_list(ide, list);
    }
}

static bool keymap_row_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    (void)widget;
    project_row_ctx *ctx = ud;
    if (!ctx || !ctx->ide || !ev || ev->kind != WUI_TK_EVENT_POINTER) {
        return false;
    }
    const wui_tk_pointer_event *p = &ev->data.pointer;
    if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
        ctx->ide->keymap_selected = ctx->idx;
        wui_tk_widget *list = find_keymap_list(ctx->ide);
        if (list) {
            refresh_keymap_list(ctx->ide, list);
        }
        return true;
    }
    return false;
}

static void refresh_keymap_list(wsap_ide *ide, wui_tk_widget *list)
{
    wsap_ui_clear_children(list);
    if (!ide->keymap) {
        add_empty_state(list, "Keymap unavailable");
        return;
    }

    size_t indices[WSAP_MAX_KEYMAP_ROWS];
    size_t total = wsap_keymap_filter(ide->keymap, ide->keymap_filter_query,
                                      ide->keymap_conflict_filter,
                                      indices, WSAP_MAX_KEYMAP_ROWS);
    if (total == 0u) {
        add_empty_state(list, "No matching bindings");
        return;
    }

    char summary[96];
    if (total > WSAP_MAX_KEYMAP_ROWS) {
        snprintf(summary, sizeof(summary), "Showing %u of %zu bindings",
                 (unsigned)WSAP_MAX_KEYMAP_ROWS, total);
    } else {
        snprintf(summary, sizeof(summary), "%zu binding%s", total, total == 1u ? "" : "s");
    }
    add_section_title(list, summary);

    size_t shown = total < WSAP_MAX_KEYMAP_ROWS ? total : WSAP_MAX_KEYMAP_ROWS;
    for (size_t i = 0u; i < shown; i++) {
        size_t bidx = indices[i];
        const wsap_keybinding *b = wsap_keymap_get(ide->keymap, bidx);
        if (!b) {
            continue;
        }
        char keys[128] = { 0 };
        wsap_binding_format_keys(b->strokes, b->stroke_count, keys, sizeof(keys));

        wui_tk_widget *row = wui_tk_row_new(list);
        wui_tk_widget_set_class(row, bidx == ide->keymap_selected ? "ide-picker-row active" : "ide-picker-row");
        project_row_ctx *ctx = calloc(1u, sizeof(*ctx));
        if (ctx) {
            ctx->ide = ide;
            ctx->idx = bidx;
            wui_tk_widget_set_event_handler(row, keymap_row_event_cb, ctx);
            wui_tk_widget_set_destroy_observer(row, project_row_ctx_free, ctx);
        }

        wui_tk_label *kl = wui_tk_label_new(row, keys[0] ? keys : "(none)");
        if (kl) {
            wui_tk_widget_set_class(wui_tk_label_widget(kl), "ide-km-key");
        }
        char action_text[256];
        snprintf(action_text, sizeof(action_text), "%.120s%s%.110s",
                 b->is_unbind ? "(unbind)" : (b->action_name ? b->action_name : "?"),
                 (b->context && b->context[0]) ? "  @ " : "",
                 b->context ? b->context : "");
        wui_tk_label *al = wui_tk_label_new(row, action_text);
        if (al) {
            wui_tk_widget_set_class(wui_tk_label_widget(al), "ide-km-action");
        }
        add_svg_btn(row, "Edit Binding", WUI_TK_SVG_EDIT, "ide-icon-btn",
                    "Edit Binding", keymap_edit_cb, ide, (uintptr_t)bidx);
        add_svg_btn(row, "Delete Binding", WUI_TK_SVG_TRASH, "ide-icon-btn",
                    "Delete Binding", keymap_delete_cb, ide, (uintptr_t)bidx);
    }
}

wui_tk_widget *wsap_panels_build_keymap_view(wsap_ide *ide)
{
    if (!ide) {
        return NULL;
    }
    wui_tk_widget *root = wui_tk_column_new(NULL);
    if (!root) {
        return NULL;
    }
    wui_tk_widget_set_class(root, "ide-center");

    wui_tk_widget *hdr = wui_tk_row_new(root);
    wui_tk_widget_set_class(hdr, "ide-search-bar");
    wui_tk_input *in = wui_tk_input_new(hdr, ide->keymap_filter_query);
    wui_tk_input_set_placeholder(in, "Filter by key, action, or context...");
    wui_tk_input_on_change(in, keymap_filter_change_cb, ide);
    add_btn(hdr, "Conflicts Only",
            ide->keymap_conflict_filter ? "ide-btn-accent" : "ide-btn-compact",
            keymap_conflict_cb, ide, 0u);
    add_btn(hdr, "+ New Binding", "ide-btn-compact", dispatch_btn_cb, ide,
            (uintptr_t)WSAP_ACT_KEYMAP_EDITOR_OPEN_CREATE_KEYBINDING_MODAL);
    add_btn(hdr, "Save keymap.json", "ide-btn-accent", keymap_save_cb, ide, 0u);

    wui_tk_widget *list = wui_tk_column_new(root);
    wui_tk_widget_set_class(list, "ide-scroll-list");
    refresh_keymap_list(ide, list);
    return root;
}

static void diag_tab_refresh_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    wsap_ide *ide = ud;
    wsap_dispatch_action(ide, WSAP_ACT_DIAGNOSTICS_DEPLOY, NULL);
}

wui_tk_widget *wsap_panels_build_diagnostics_view(wsap_ide *ide)
{
    if (!ide) return NULL;
    wui_tk_widget *root = wui_tk_column_new(NULL);
    if (!root) return NULL;
    wui_tk_widget_set_class(root, "ide-center");

    size_t err_total = 0u;
    size_t wrn_total = 0u;
    size_t other_total = 0u;
    count_all_diagnostics(ide, &err_total, &wrn_total, &other_total);

    wui_tk_widget *hdr = wui_tk_row_new(root);
    wui_tk_widget_set_class(hdr, "ide-search-bar");
    char summary[160];
    snprintf(summary, sizeof(summary), "Project Diagnostics  —  %zu error%s, %zu warning%s",
             err_total, err_total == 1u ? "" : "s",
             wrn_total, wrn_total == 1u ? "" : "s");
    wui_tk_label *title = wui_tk_label_new(hdr, summary);
    if (title) wui_tk_widget_set_class(wui_tk_label_widget(title), "ide-tree-title");
    add_svg_btn(hdr, "Refresh", WUI_TK_SVG_REFRESH, "ide-icon-btn",
                "Refresh", diag_tab_refresh_cb, ide, 0u);

    wui_tk_widget *list = wui_tk_column_new(root);
    wui_tk_widget_set_class(list, "ide-scroll-list");

    if (err_total + wrn_total + other_total == 0u) {
        add_empty_state(list, "No problems in open files");
        return root;
    }

    const char *proj_root = (ide->project && wsap_project_root_count(ide->project) > 0u)
        ? wsap_project_root_path(ide->project, 0u) : NULL;
    size_t pr_len = proj_root ? strlen(proj_root) : 0u;

    wsap_pane_node *stack[64];
    size_t sp = 0u;
    if (ide->pane_root) stack[sp++] = ide->pane_root;
    while (sp > 0u) {
        wsap_pane_node *n = stack[--sp];
        if (n->pane) {
            for (size_t ti = 0u; ti < n->pane->tab_count; ti++) {
                wsap_tab *t = n->pane->tabs[ti];
                if (!t || !t->editor || !t->editor->doc || !t->editor->diagnostics) continue;
                size_t dc = editor_diagnostics_count(t->editor->diagnostics);
                if (dc == 0u) continue;
                const struct editor_text *text = editor_document_text(t->editor->doc);
                const char *fpath = editor_document_path(t->editor->doc);
                const char *display_path = fpath ? fpath : (t->title ? t->title : "Untitled");
                if (fpath && proj_root && strncmp(fpath, proj_root, pr_len) == 0) {
                    const char *rel = fpath + pr_len;
                    while (*rel == '/') rel++;
                    if (rel[0]) display_path = rel;
                }
                for (size_t i = 0u; i < dc; i++) {
                    struct editor_diagnostic d = { 0 };
                    if (!editor_diagnostics_get(t->editor->diagnostics, i, &d)) continue;
                    uint32_t line = 0u;
                    uint64_t col = 0u;
                    editor_text_locate(text, d.range.start, &line, &col);

                    const char *card_cls = d.severity == EDITOR_SEVERITY_ERROR ? "ide-diag-card ide-diag-err"
                                         : d.severity == EDITOR_SEVERITY_WARNING ? "ide-diag-card ide-diag-wrn"
                                         : d.severity == EDITOR_SEVERITY_INFO ? "ide-diag-card ide-diag-info"
                                         : "ide-diag-card ide-diag-hint";
                    const char *sev_cls = d.severity == EDITOR_SEVERITY_ERROR ? "ide-diag-sev-err"
                                        : d.severity == EDITOR_SEVERITY_WARNING ? "ide-diag-sev-wrn"
                                        : "ide-diag-sev-info";
                    const char *sev_txt = d.severity == EDITOR_SEVERITY_ERROR ? "error"
                                        : d.severity == EDITOR_SEVERITY_WARNING ? "warning"
                                        : d.severity == EDITOR_SEVERITY_INFO ? "info"
                                        : "hint";

                    wui_tk_widget *card = wui_tk_column_new(list);
                    if (!card) continue;
                    wui_tk_widget_set_class(card, card_cls);
                    if (fpath && fpath[0]) {
                        diag_jump_ctx *ctx = calloc(1u, sizeof(*ctx));
                        if (ctx) {
                            ctx->ide = ide;
                            ctx->path = strdup(fpath);
                            ctx->line = line + 1u;
                            ctx->col = (uint32_t)(col + 1u);
                            wui_tk_widget_set_event_handler(card, diag_jump_event_cb, ctx);
                            wui_tk_widget_set_destroy_observer(card, diag_jump_free, ctx);
                        }
                    }

                    wui_tk_widget *dhdr = wui_tk_row_new(card);
                    wui_tk_widget_set_class(dhdr, "ide-diag-hdr");
                    wsap_icon_add_file(ide->icon_cache, ide->theme, dhdr,
                                       fpath ? fpath : display_path, 14u, "ide-row-icon");
                    wui_tk_label *sl = wui_tk_label_new(dhdr, sev_txt);
                    if (sl) wui_tk_widget_set_class(wui_tk_label_widget(sl), sev_cls);
                    char loc[320];
                    snprintf(loc, sizeof(loc), "%s:%u:%llu",
                             display_path, line + 1u, (unsigned long long)(col + 1u));
                    wui_tk_label *ll = wui_tk_label_new(dhdr, loc);
                    if (ll) wui_tk_widget_set_class(wui_tk_label_widget(ll), "ide-diag-loc");
                    if (d.source && d.source[0]) {
                        wui_tk_label *srcl = wui_tk_label_new(dhdr, d.source);
                        if (srcl) wui_tk_widget_set_class(wui_tk_label_widget(srcl), "ide-diag-src");
                    }

                    wui_tk_label *ml = wui_tk_label_new(card, d.message ? d.message : "");
                    if (ml) {
                        wui_tk_widget_set_class(wui_tk_label_widget(ml), "ide-diag-msg");
                        wui_tk_label_set_wrap(ml, WUI_TK_LABEL_WRAP_WORD);
                    }

                    struct editor_line li;
                    if (editor_text_line(text, line, &li)) {
                        char snippet[320];
                        size_t take = li.length < 240u ? (size_t)li.length : 240u;
                        char line_buf[256];
                        editor_text_copy(text, li.start, take, line_buf);
                        line_buf[take] = '\0';
                        snprintf(snippet, sizeof(snippet), "%4u | %s", line + 1u, line_buf);
                        wui_tk_label *cl = wui_tk_label_new(card, snippet);
                        if (cl) wui_tk_widget_set_class(wui_tk_label_widget(cl), "ide-diag-code");
                    }
                }
            }
        }
        if (n->first && sp < 64u) stack[sp++] = n->first;
        if (n->second && sp < 64u) stack[sp++] = n->second;
    }
    return root;
}

/* --- Welcome view --- */

wui_tk_widget *wsap_panels_build_welcome_view(wsap_ide *ide)
{
    if (!ide) {
        return NULL;
    }
    wui_tk_widget *root = wui_tk_column_new(NULL);
    if (!root) {
        return NULL;
    }
    wui_tk_widget_set_class(root, "ide-empty-state ide-welcome");
    wui_tk_label *title = wui_tk_label_new(root, "wsap_editor");
    wui_tk_widget_set_class(wui_tk_label_widget(title), "ide-welcome-title");
    wui_tk_widget *actions = wui_tk_column_new(root);
    wui_tk_widget_set_class(actions, "ide-welcome-actions");
    add_btn(actions, "Open File", "ide-btn-accent", dispatch_btn_cb, ide,
            (uintptr_t)WSAP_ACT_WORKSPACE_OPEN_FILES);
    add_btn(actions, "Open Folder", "ide-btn-compact", dispatch_btn_cb, ide,
            (uintptr_t)WSAP_ACT_WORKSPACE_OPEN);
    add_btn(actions, "New File", "ide-btn-compact", dispatch_btn_cb, ide,
            (uintptr_t)WSAP_ACT_WORKSPACE_NEW_FILE);
    add_btn(actions, "Command Palette", "ide-btn-compact", dispatch_btn_cb, ide,
            (uintptr_t)WSAP_ACT_COMMAND_PALETTE_TOGGLE);
    add_btn(actions, "Settings", "ide-btn-compact", dispatch_btn_cb, ide,
            (uintptr_t)WSAP_ACT_ZED_OPEN_SETTINGS);
    add_btn(actions, "Keymap", "ide-btn-compact", dispatch_btn_cb, ide,
            (uintptr_t)WSAP_ACT_ZED_OPEN_KEYMAP);

    if (ide->settings.recent_project_count > 0u) {
        add_section_title(root, "Recent Projects");
        size_t limit = ide->settings.recent_project_count < 8u
            ? ide->settings.recent_project_count : 8u;
        for (size_t i = 0u; i < limit; i++) {
            const char *rp = ide->settings.recent_projects[i];
            if (!rp || !rp[0]) {
                continue;
            }
            add_btn(root, rp, "ide-row", recent_project_cb, ide, (uintptr_t)i);
        }
    }
    return root;
}

/* --- Context menus and application menu bar popups --- */

enum {
    WSAP_MENU_CLOSE_FOLDER = -100,
    WSAP_MENU_CLOSE_ALL_FOLDERS = -101,
    WSAP_MENU_SELECT_PYTHON_VENV = -110,
    WSAP_MENU_ICON_PACKS = -111,
    WSAP_MENU_TAB_CLOSE = -200,
    WSAP_MENU_TAB_CLOSE_OTHERS = -201,
    WSAP_MENU_TAB_CLOSE_LEFT = -202,
    WSAP_MENU_TAB_CLOSE_RIGHT = -203,
    WSAP_MENU_TAB_CLOSE_CLEAN = -204,
    WSAP_MENU_TAB_CLOSE_ALL = -205,
    WSAP_MENU_TAB_PIN = -206,
    WSAP_MENU_TERM_COPY = -300,
    WSAP_MENU_TERM_PASTE = -301,
    WSAP_MENU_TERM_SELECT_ALL = -302,
    WSAP_MENU_TERM_CLEAR = -303,
    WSAP_MENU_TERM_VI_MODE = -304,
    WSAP_MENU_PROJECT_TOGGLE_MARK = -400,
    WSAP_MENU_PROJECT_CLEAR_MARKS = -401,
};

static wsap_terminal_view *resolve_ctx_term_view(wsap_ide *ide)
{
    if (!ide || !ide->ctx_term_view) return NULL;
    for (size_t i = 0u; i < ide->dock_term_count; i++) {
        if (ide->dock_terms[i].view == ide->ctx_term_view) return ide->ctx_term_view;
    }
    if (ide->dock_term_view == ide->ctx_term_view) return ide->dock_term_view;
    wsap_pane_node *stack[64];
    size_t sp = 0u;
    if (ide->pane_root) stack[sp++] = ide->pane_root;
    while (sp > 0u) {
        wsap_pane_node *n = stack[--sp];
        if (n->pane) {
            for (size_t ti = 0u; ti < n->pane->tab_count; ti++) {
                if (n->pane->tabs[ti] && n->pane->tabs[ti]->term_view == ide->ctx_term_view) {
                    return ide->ctx_term_view;
                }
            }
        }
        if (n->first && sp < 64u) stack[sp++] = n->first;
        if (n->second && sp < 64u) stack[sp++] = n->second;
    }
    ide->ctx_term_view = NULL;
    return NULL;
}

static wsap_pane *find_pane_by_index(wsap_pane_node *node, size_t target, size_t *cur)
{
    if (!node) return NULL;
    if (node->pane) {
        if (*cur == target) return node->pane;
        (*cur)++;
        return NULL;
    }
    wsap_pane *p = find_pane_by_index(node->first, target, cur);
    return p ? p : find_pane_by_index(node->second, target, cur);
}

static bool menu_action_cb(wui_tk_widget *source, const wui_tk_action *action, void *ud)
{
    (void)source;
    wsap_ide *ide = ud;
    if (!ide || !action) {
        return false;
    }
    if (action->kind == WUI_TK_ACTION_CLOSE) {
        ide->app_menu_active = false;
        return false;
    }
    if (action->kind != WUI_TK_ACTION_ACTIVATE) {
        return false;
    }
    if (action->id == WSAP_MENU_CLOSE_FOLDER) {
        size_t ridx = 0u;
        const wsap_project_entry *sel = ide->project
            ? wsap_project_entry_get(ide->project, ide->project_selected) : NULL;
        if (sel && sel->depth == 0u) ridx = sel->root_index;
        wsap_ide_close_folder(ide, ridx);
        return true;
    }
    if (action->id == WSAP_MENU_CLOSE_ALL_FOLDERS) {
        wsap_ide_close_all_folders(ide);
        return true;
    }
    if (action->id == WSAP_MENU_SELECT_PYTHON_VENV) {
        wsap_modals_open(ide, WSAP_MODAL_PYTHON_VENVS);
        return true;
    }
    if (action->id == WSAP_MENU_ICON_PACKS) {
        wsap_modals_open(ide, WSAP_MODAL_ICON_PACKS);
        return true;
    }
    if (action->id == WSAP_MENU_PROJECT_TOGGLE_MARK) {
        if (ide->project && wsap_project_toggle_mark(ide->project, ide->project_selected)) {
            rebuild_panel_dock(ide, WSAP_PANEL_FILES);
        }
        return true;
    }
    if (action->id == WSAP_MENU_PROJECT_CLEAR_MARKS) {
        if (ide->project) {
            wsap_project_clear_marks(ide->project);
            rebuild_panel_dock(ide, WSAP_PANEL_FILES);
        }
        return true;
    }
    if (action->id <= WSAP_MENU_TERM_COPY && action->id >= WSAP_MENU_TERM_VI_MODE) {
        wsap_terminal_view *tv = resolve_ctx_term_view(ide);
        if (!tv || !tv->term) return false;
        switch (action->id) {
        case WSAP_MENU_TERM_COPY:
            (void)wsap_terminal_view_copy(tv);
            return true;
        case WSAP_MENU_TERM_PASTE:
            if (ide->window) {
                wui_tk_yasl_window_paste(ide->window, WUI_TK_YASL_CLIPBOARD);
            }
            return true;
        case WSAP_MENU_TERM_SELECT_ALL:
            wsap_term_select_all(tv->term);
            wui_tk_widget_invalidate_flags(&tv->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        case WSAP_MENU_TERM_CLEAR:
            wsap_term_clear(tv->term);
            wui_tk_widget_invalidate_flags(&tv->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        case WSAP_MENU_TERM_VI_MODE:
            wsap_term_toggle_vi_mode(tv->term);
            wui_tk_widget_invalidate_flags(&tv->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        default:
            return false;
        }
    }
    if (action->id <= WSAP_MENU_TAB_CLOSE && action->id >= WSAP_MENU_TAB_PIN) {
        size_t cur = 0u;
        wsap_pane *p = find_pane_by_index(ide->pane_root, ide->tab_ctx_pane_idx, &cur);
        if (!p || ide->tab_ctx_tab_idx >= p->tab_count) return false;
        size_t ti = ide->tab_ctx_tab_idx;
        switch (action->id) {
        case WSAP_MENU_TAB_CLOSE:
            wsap_ide_close_tab(ide, p, ti, false);
            return true;
        case WSAP_MENU_TAB_CLOSE_OTHERS:
            wsap_ide_activate_tab(ide, p, ti);
            wsap_ide_close_other_tabs(ide, p);
            return true;
        case WSAP_MENU_TAB_CLOSE_LEFT:
            wsap_ide_activate_tab(ide, p, ti);
            wsap_ide_close_side_tabs(ide, p, false);
            return true;
        case WSAP_MENU_TAB_CLOSE_RIGHT:
            wsap_ide_activate_tab(ide, p, ti);
            wsap_ide_close_side_tabs(ide, p, true);
            return true;
        case WSAP_MENU_TAB_CLOSE_CLEAN:
            wsap_ide_close_clean_tabs(ide, p);
            return true;
        case WSAP_MENU_TAB_CLOSE_ALL:
            wsap_ide_close_all_tabs(ide, p);
            return true;
        case WSAP_MENU_TAB_PIN:
            p->tabs[ti]->pinned = !p->tabs[ti]->pinned;
            wsap_ide_rebuild_panes(ide);
            return true;
        default:
            return false;
        }
    }
    if (action->id > 0 && action->id < (int32_t)WSAP_ACT_COUNT) {
        return wsap_dispatch_action(ide, (wsap_action_id)action->id, NULL);
    }
    return false;
}

#define MENU_ITEM(lbl, act) { (lbl), NULL, (int32_t)(act), 0u, NULL }
#define MENU_SEP()          { NULL, NULL, 0, WUI_TK_LIST_ITEM_SEPARATOR, NULL }

void wsap_panels_open_editor_context_menu(wsap_ide *ide, wui_tk_vec2i pos)
{
    if (!ide || !ide->window) {
        return;
    }
    wui_tk_menu_item items[20] = {
        MENU_ITEM("Cut", WSAP_ACT_EDITOR_CUT),
        MENU_ITEM("Copy", WSAP_ACT_EDITOR_COPY),
        MENU_ITEM("Paste", WSAP_ACT_EDITOR_PASTE),
        MENU_ITEM("Select All", WSAP_ACT_EDITOR_SELECT_ALL),
        MENU_SEP(),
        MENU_ITEM("Go to Definition", WSAP_ACT_EDITOR_GO_TO_DEFINITION),
        MENU_ITEM("References", WSAP_ACT_EDITOR_FIND_ALL_REFERENCES),
        MENU_ITEM("Rename", WSAP_ACT_EDITOR_RENAME),
        MENU_ITEM("Code Actions", WSAP_ACT_EDITOR_TOGGLE_CODE_ACTIONS),
        MENU_SEP(),
        MENU_ITEM("Format Document", WSAP_ACT_EDITOR_FORMAT),
        MENU_ITEM("Toggle Comment", WSAP_ACT_EDITOR_TOGGLE_COMMENTS),
        MENU_ITEM("Toggle Breakpoint", WSAP_ACT_EDITOR_TOGGLE_BREAKPOINT),
        MENU_ITEM("Toggle Fold", WSAP_ACT_EDITOR_TOGGLE_FOLD),
        MENU_ITEM("Blame Hover", WSAP_ACT_EDITOR_BLAME_HOVER),
    };
    int count = 15;
    wsap_tab *tab = wsap_ide_active_tab(ide);
    if (tab && tab->path) {
        if (has_ext_ci(tab->path, ".md") || has_ext_ci(tab->path, ".markdown")) {
            items[count++] = (wui_tk_menu_item)MENU_SEP();
            items[count++] = (wui_tk_menu_item)MENU_ITEM("Open Preview", WSAP_ACT_MARKDOWN_OPEN_PREVIEW);
        } else if (has_ext_ci(tab->path, ".svg")) {
            items[count++] = (wui_tk_menu_item)MENU_SEP();
            items[count++] = (wui_tk_menu_item)MENU_ITEM("Open Preview", WSAP_ACT_SVG_OPEN_PREVIEW);
        }
    }
    ide->app_menu_active = false;
    wui_tk_yasl_menu_open(ide->window, items, count, pos, menu_action_cb, NULL, ide);
}

void wsap_panels_open_project_context_menu(wsap_ide *ide, wui_tk_vec2i pos)
{
    if (!ide || !ide->window) {
        return;
    }
    const wsap_project_entry *sel = ide->project
        ? wsap_project_entry_get(ide->project, ide->project_selected) : NULL;
    size_t marked_count = ide->project ? wsap_project_marked_count(ide->project) : 0u;
    wui_tk_menu_item items[28] = {
        MENU_ITEM("Open", WSAP_ACT_PROJECT_PANEL_OPEN),
        MENU_SEP(),
        MENU_ITEM("New File", WSAP_ACT_PROJECT_PANEL_NEW_FILE),
        MENU_ITEM("New Directory", WSAP_ACT_PROJECT_PANEL_NEW_DIRECTORY),
        MENU_SEP(),
        MENU_ITEM("Rename", WSAP_ACT_PROJECT_PANEL_RENAME),
        MENU_ITEM("Duplicate", WSAP_ACT_PROJECT_PANEL_DUPLICATE),
        MENU_SEP(),
        MENU_ITEM("Cut", WSAP_ACT_PROJECT_PANEL_CUT),
        MENU_ITEM("Copy", WSAP_ACT_PROJECT_PANEL_COPY),
        MENU_ITEM("Paste", WSAP_ACT_PROJECT_PANEL_PASTE),
        MENU_SEP(),
        MENU_ITEM("Copy Path", WSAP_ACT_PROJECT_PANEL_COPY_PATH),
        MENU_ITEM("Copy Relative Path", WSAP_ACT_WORKSPACE_COPY_RELATIVE_PATH),
        MENU_ITEM("Reveal in File Manager", WSAP_ACT_PROJECT_PANEL_REVEAL_IN_FILE_MANAGER),
        MENU_ITEM("Search in Directory", WSAP_ACT_PROJECT_PANEL_NEW_SEARCH_IN_DIRECTORY),
        MENU_SEP(),
        MENU_ITEM((sel && sel->is_marked) ? "Unmark" : "Mark", WSAP_MENU_PROJECT_TOGGLE_MARK),
    };
    int count = 18;
    if (marked_count == 2u) {
        items[count++] = (wui_tk_menu_item)MENU_ITEM(
            "Compare Marked Files", WSAP_ACT_PROJECT_PANEL_COMPARE_MARKED_FILES);
    }
    if (marked_count > 0u) {
        items[count++] = (wui_tk_menu_item)MENU_ITEM(
            "Clear Marks", WSAP_MENU_PROJECT_CLEAR_MARKS);
    }
    items[count++] = (wui_tk_menu_item)MENU_SEP();
    items[count++] = (wui_tk_menu_item)MENU_ITEM("Trash", WSAP_ACT_PROJECT_PANEL_TRASH);
    items[count++] = (wui_tk_menu_item)MENU_ITEM("Delete", WSAP_ACT_PROJECT_PANEL_DELETE);
    if (sel && sel->depth == 0u) {
        items[count++] = (wui_tk_menu_item)MENU_SEP();
        items[count++] = (wui_tk_menu_item)MENU_ITEM("Close Folder", WSAP_MENU_CLOSE_FOLDER);
    }
    ide->app_menu_active = false;
    wui_tk_yasl_menu_open(ide->window, items, count, pos, menu_action_cb, NULL, ide);
}

void wsap_panels_open_tab_context_menu(wsap_ide *ide, size_t pane_idx,
                                       size_t tab_idx, wui_tk_vec2i pos)
{
    if (!ide || !ide->window) return;
    size_t cur = 0u;
    wsap_pane *p = find_pane_by_index(ide->pane_root, pane_idx, &cur);
    if (!p || tab_idx >= p->tab_count) return;
    ide->tab_ctx_pane_idx = pane_idx;
    ide->tab_ctx_tab_idx = tab_idx;
    wsap_tab *t = p->tabs[tab_idx];
    wui_tk_menu_item items[16] = {
        MENU_ITEM("Close", WSAP_MENU_TAB_CLOSE),
        MENU_ITEM("Close Others", WSAP_MENU_TAB_CLOSE_OTHERS),
        MENU_ITEM("Close to the Left", WSAP_MENU_TAB_CLOSE_LEFT),
        MENU_ITEM("Close to the Right", WSAP_MENU_TAB_CLOSE_RIGHT),
        MENU_ITEM("Close Clean", WSAP_MENU_TAB_CLOSE_CLEAN),
        MENU_ITEM("Close All", WSAP_MENU_TAB_CLOSE_ALL),
        MENU_SEP(),
        MENU_ITEM(t->pinned ? "Unpin Tab" : "Pin Tab", WSAP_MENU_TAB_PIN),
        MENU_ITEM("Split Right", WSAP_ACT_PANE_SPLIT_RIGHT),
    };
    int count = 9;
    if (t->path && t->path[0]) {
        items[count++] = (wui_tk_menu_item)MENU_SEP();
        items[count++] = (wui_tk_menu_item)MENU_ITEM("Copy Path", WSAP_ACT_WORKSPACE_COPY_PATH);
        items[count++] = (wui_tk_menu_item)MENU_ITEM("Copy Relative Path", WSAP_ACT_WORKSPACE_COPY_RELATIVE_PATH);
        items[count++] = (wui_tk_menu_item)MENU_ITEM("Reveal in File Manager", WSAP_ACT_PROJECT_PANEL_REVEAL_IN_FILE_MANAGER);
    }
    ide->app_menu_active = false;
    wui_tk_yasl_menu_open(ide->window, items, count, pos, menu_action_cb, NULL, ide);
}

static void menu_bar_escape_cb(wui_tk_menu *menu, int32_t direction, void *ud)
{
    (void)menu;
    wsap_ide *ide = ud;
    if (!ide) {
        return;
    }
    int next = (ide->app_menu_index + (direction < 0 ? -1 : 1) + 8) % 8;
    wsap_panels_open_app_menu(ide, next);
}

void wsap_panels_open_terminal_context_menu(wsap_ide *ide,
                                            wsap_terminal_view *tv,
                                            wui_tk_vec2i pos)
{
    if (!ide || !ide->window || !tv) return;
    ide->ctx_term_view = tv;
    wui_tk_menu_item items[12] = {
        MENU_ITEM("Copy", WSAP_MENU_TERM_COPY),
        MENU_ITEM("Paste", WSAP_MENU_TERM_PASTE),
        MENU_ITEM("Select All", WSAP_MENU_TERM_SELECT_ALL),
        MENU_SEP(),
        MENU_ITEM("Clear Terminal", WSAP_MENU_TERM_CLEAR),
        MENU_ITEM((tv->term && wsap_term_is_vi_mode(tv->term))
                      ? "Exit Vi Mode" : "Toggle Vi Mode", WSAP_MENU_TERM_VI_MODE),
        MENU_SEP(),
        MENU_ITEM("New Terminal Tab", WSAP_ACT_WORKSPACE_NEW_TERMINAL),
        MENU_ITEM("Split Right", WSAP_ACT_PANE_SPLIT_RIGHT),
    };
    ide->app_menu_active = false;
    wui_tk_yasl_menu_open(ide->window, items, 9, pos, menu_action_cb, NULL, ide);
}

static bool widget_hidden_in_tree(const wui_tk_widget *widget)
{
    for (const wui_tk_widget *cur = widget; cur; cur = cur->parent) {
        if (wui_tk_widget_is_hidden(cur)) {
            return true;
        }
    }
    return false;
}

static wui_tk_widget *app_menu_anchor(const wsap_ide *ide, int menu_index)
{
    if (menu_index >= 0 && menu_index < 8) {
        wui_tk_widget *btn = ide->menu_btns[menu_index];
        if (btn && !widget_hidden_in_tree(btn)) {
            return btn;
        }
    }
    if (ide->menu_toggle && !widget_hidden_in_tree(ide->menu_toggle)) {
        return ide->menu_toggle;
    }
    return NULL;
}

void wsap_panels_open_app_menu(wsap_ide *ide, int menu_index)
{
    if (!ide || !ide->window) {
        return;
    }
    ide->app_menu_index = menu_index;

    size_t rc = ide->project ? wsap_project_root_count(ide->project) : 0u;
    wui_tk_menu_item file_items[20];
    int fc = 0;
    file_items[fc++] = (wui_tk_menu_item)MENU_ITEM("New File", WSAP_ACT_WORKSPACE_NEW_FILE);
    file_items[fc++] = (wui_tk_menu_item)MENU_ITEM("New Window", WSAP_ACT_WORKSPACE_NEW_WINDOW);
    file_items[fc++] = (wui_tk_menu_item)MENU_ITEM("Open File", WSAP_ACT_WORKSPACE_OPEN_FILES);
    file_items[fc++] = (wui_tk_menu_item)MENU_ITEM("Open Folder", WSAP_ACT_WORKSPACE_OPEN);
    file_items[fc++] = (wui_tk_menu_item)MENU_ITEM("Add Folder to Project", WSAP_ACT_WORKSPACE_ADD_FOLDER_TO_PROJECT);
    file_items[fc++] = (wui_tk_menu_item)MENU_ITEM("Open Recent", WSAP_ACT_PROJECTS_OPEN_RECENT);
    if (rc > 0u) {
        file_items[fc++] = (wui_tk_menu_item)MENU_ITEM("Close Folder", WSAP_MENU_CLOSE_FOLDER);
        if (rc > 1u) {
            file_items[fc++] = (wui_tk_menu_item)MENU_ITEM("Close All Folders", WSAP_MENU_CLOSE_ALL_FOLDERS);
        }
    }
    file_items[fc++] = (wui_tk_menu_item)MENU_SEP();
    file_items[fc++] = (wui_tk_menu_item)MENU_ITEM("Save", WSAP_ACT_WORKSPACE_SAVE);
    file_items[fc++] = (wui_tk_menu_item)MENU_ITEM("Save As", WSAP_ACT_WORKSPACE_SAVE_AS);
    file_items[fc++] = (wui_tk_menu_item)MENU_ITEM("Save Without Format", WSAP_ACT_WORKSPACE_SAVE_WITHOUT_FORMAT);
    file_items[fc++] = (wui_tk_menu_item)MENU_ITEM("Save All", WSAP_ACT_WORKSPACE_SAVE_ALL);
    file_items[fc++] = (wui_tk_menu_item)MENU_SEP();
    file_items[fc++] = (wui_tk_menu_item)MENU_ITEM("Close Tab", WSAP_ACT_PANE_CLOSE_ACTIVE_ITEM);
    file_items[fc++] = (wui_tk_menu_item)MENU_ITEM("Close Window", WSAP_ACT_WORKSPACE_CLOSE_WINDOW);
    file_items[fc++] = (wui_tk_menu_item)MENU_ITEM("Quit", WSAP_ACT_ZED_QUIT);
    static const wui_tk_menu_item edit_items[] = {
        MENU_ITEM("Undo", WSAP_ACT_EDITOR_UNDO),
        MENU_ITEM("Redo", WSAP_ACT_EDITOR_REDO),
        MENU_SEP(),
        MENU_ITEM("Cut", WSAP_ACT_EDITOR_CUT),
        MENU_ITEM("Copy", WSAP_ACT_EDITOR_COPY),
        MENU_ITEM("Paste", WSAP_ACT_EDITOR_PASTE),
        MENU_SEP(),
        MENU_ITEM("Find", WSAP_ACT_BUFFER_SEARCH_DEPLOY),
        MENU_ITEM("Replace", WSAP_ACT_BUFFER_SEARCH_DEPLOY_REPLACE),
        MENU_ITEM("Find in Project", WSAP_ACT_PROJECT_SEARCH_OPEN_TEXT_FINDER),
        MENU_SEP(),
        MENU_ITEM("Toggle Comment", WSAP_ACT_EDITOR_TOGGLE_COMMENTS),
        MENU_ITEM("Toggle Block Comment", WSAP_ACT_EDITOR_TOGGLE_BLOCK_COMMENTS),
        MENU_ITEM("Format Document", WSAP_ACT_EDITOR_FORMAT),
    };
    static const wui_tk_menu_item sel_items[] = {
        MENU_ITEM("Select All", WSAP_ACT_EDITOR_SELECT_ALL),
        MENU_ITEM("Select Line", WSAP_ACT_EDITOR_SELECT_LINE),
        MENU_ITEM("Expand Selection", WSAP_ACT_EDITOR_SELECT_LARGER_SYNTAX_NODE),
        MENU_ITEM("Shrink Selection", WSAP_ACT_EDITOR_SELECT_SMALLER_SYNTAX_NODE),
        MENU_SEP(),
        MENU_ITEM("Add Cursor Above", WSAP_ACT_EDITOR_ADD_SELECTION_ABOVE),
        MENU_ITEM("Add Cursor Below", WSAP_ACT_EDITOR_ADD_SELECTION_BELOW),
        MENU_ITEM("Select Next Match", WSAP_ACT_EDITOR_SELECT_NEXT),
        MENU_ITEM("Select All Matches", WSAP_ACT_EDITOR_SELECT_ALL_MATCHES),
        MENU_SEP(),
        MENU_ITEM("Move Line Up", WSAP_ACT_EDITOR_MOVE_LINE_UP),
        MENU_ITEM("Move Line Down", WSAP_ACT_EDITOR_MOVE_LINE_DOWN),
        MENU_ITEM("Duplicate Line Down", WSAP_ACT_EDITOR_DUPLICATE_LINE_DOWN),
        MENU_ITEM("Join Lines", WSAP_ACT_EDITOR_JOIN_LINES),
    };
    static const wui_tk_menu_item view_items[] = {
        MENU_ITEM("Command Palette", WSAP_ACT_COMMAND_PALETTE_TOGGLE),
        MENU_SEP(),
        MENU_ITEM("Toggle Left Dock", WSAP_ACT_WORKSPACE_TOGGLE_LEFT_DOCK),
        MENU_ITEM("Toggle Right Dock", WSAP_ACT_WORKSPACE_TOGGLE_RIGHT_DOCK),
        MENU_ITEM("Toggle Bottom Dock", WSAP_ACT_WORKSPACE_TOGGLE_BOTTOM_DOCK),
        MENU_ITEM("Toggle Zoom", WSAP_ACT_WORKSPACE_TOGGLE_ZOOM),
        MENU_SEP(),
        MENU_ITEM("Split Right", WSAP_ACT_PANE_SPLIT_RIGHT),
        MENU_ITEM("Split Down", WSAP_ACT_PANE_SPLIT_DOWN),
        MENU_SEP(),
        MENU_ITEM("Toggle Soft Wrap", WSAP_ACT_EDITOR_TOGGLE_SOFT_WRAP),
        MENU_ITEM("Toggle Line Numbers", WSAP_ACT_EDITOR_TOGGLE_LINE_NUMBERS),
        MENU_ITEM("Toggle Inlay Hints", WSAP_ACT_EDITOR_TOGGLE_INLAY_HINTS),
        MENU_SEP(),
        MENU_ITEM("Zoom In", WSAP_ACT_ZED_INCREASE_BUFFER_FONT_SIZE),
        MENU_ITEM("Zoom Out", WSAP_ACT_ZED_DECREASE_BUFFER_FONT_SIZE),
        MENU_ITEM("Reset Zoom", WSAP_ACT_ZED_RESET_BUFFER_FONT_SIZE),
        MENU_SEP(),
        MENU_ITEM("Toggle Light / Dark", WSAP_ACT_THEME_TOGGLE_MODE),
        MENU_ITEM("Theme Selector", WSAP_ACT_THEME_SELECTOR_TOGGLE),
        MENU_ITEM("Icon Pack...", WSAP_MENU_ICON_PACKS),
        MENU_ITEM("Toggle Full Screen", WSAP_ACT_ZED_TOGGLE_FULL_SCREEN),
    };
    static const wui_tk_menu_item go_items[] = {
        MENU_ITEM("Back", WSAP_ACT_PANE_GO_BACK),
        MENU_ITEM("Forward", WSAP_ACT_PANE_GO_FORWARD),
        MENU_SEP(),
        MENU_ITEM("Go to File", WSAP_ACT_FILE_FINDER_TOGGLE),
        MENU_ITEM("Go to Line", WSAP_ACT_GO_TO_LINE_TOGGLE),
        MENU_ITEM("Go to Symbol", WSAP_ACT_OUTLINE_TOGGLE),
        MENU_ITEM("Project Symbols", WSAP_ACT_PROJECT_SYMBOLS_TOGGLE),
        MENU_SEP(),
        MENU_ITEM("Go to Definition", WSAP_ACT_EDITOR_GO_TO_DEFINITION),
        MENU_ITEM("Go to Declaration", WSAP_ACT_EDITOR_GO_TO_DECLARATION),
        MENU_ITEM("Go to Type Definition", WSAP_ACT_EDITOR_GO_TO_TYPE_DEFINITION),
        MENU_ITEM("Go to Implementation", WSAP_ACT_EDITOR_GO_TO_IMPLEMENTATION),
        MENU_ITEM("Find References", WSAP_ACT_EDITOR_FIND_ALL_REFERENCES),
        MENU_SEP(),
        MENU_ITEM("Next Diagnostic", WSAP_ACT_EDITOR_GO_TO_DIAGNOSTIC),
        MENU_ITEM("Previous Diagnostic", WSAP_ACT_EDITOR_GO_TO_PREVIOUS_DIAGNOSTIC),
        MENU_ITEM("Next Change", WSAP_ACT_EDITOR_GO_TO_NEXT_CHANGE),
        MENU_ITEM("Previous Change", WSAP_ACT_EDITOR_GO_TO_PREVIOUS_CHANGE),
    };
    static const wui_tk_menu_item debug_items[] = {
        MENU_ITEM("Start Debugging", WSAP_ACT_DEBUGGER_START),
        MENU_ITEM("Continue", WSAP_ACT_DEBUGGER_CONTINUE),
        MENU_ITEM("Pause", WSAP_ACT_DEBUGGER_PAUSE),
        MENU_ITEM("Step Over", WSAP_ACT_DEBUGGER_STEP_OVER),
        MENU_ITEM("Step Into", WSAP_ACT_DEBUGGER_STEP_INTO),
        MENU_ITEM("Step Out", WSAP_ACT_DEBUGGER_STEP_OUT),
        MENU_ITEM("Restart", WSAP_ACT_DEBUGGER_RERUN),
        MENU_ITEM("Stop", WSAP_ACT_DEBUGGER_STOP),
        MENU_SEP(),
        MENU_ITEM("Toggle Breakpoint", WSAP_ACT_EDITOR_TOGGLE_BREAKPOINT),
        MENU_ITEM("Toggle Debug Panel", WSAP_ACT_DEBUG_PANEL_TOGGLE_FOCUS),
        MENU_ITEM("Add Watch", WSAP_ACT_VARIABLE_LIST_ADD_WATCH),
        MENU_ITEM("Switch Thread", WSAP_ACT_DEBUGGER_TOGGLE_THREAD_PICKER),
        MENU_ITEM("Switch Session", WSAP_ACT_DEBUGGER_TOGGLE_SESSION_PICKER),
        MENU_SEP(),
        MENU_ITEM("Select Python Environment", WSAP_MENU_SELECT_PYTHON_VENV),
    };
    static const wui_tk_menu_item term_items[] = {
        MENU_ITEM("Toggle Terminal Panel", WSAP_ACT_TERMINAL_PANEL_TOGGLE),
        MENU_ITEM("New Terminal Tab", WSAP_ACT_WORKSPACE_NEW_TERMINAL),
        MENU_ITEM("Clear Terminal", WSAP_ACT_TERMINAL_CLEAR),
        MENU_ITEM("Toggle Vi Mode", WSAP_ACT_TERMINAL_TOGGLE_VI_MODE),
        MENU_SEP(),
        MENU_ITEM("Run Task", WSAP_ACT_TASK_SPAWN),
        MENU_ITEM("Rerun Last Task", WSAP_ACT_TASK_RERUN),
    };
    static const wui_tk_menu_item help_items[] = {
        MENU_ITEM("Command Palette", WSAP_ACT_COMMAND_PALETTE_TOGGLE),
        MENU_ITEM("Open Settings", WSAP_ACT_ZED_OPEN_SETTINGS),
        MENU_ITEM("Open settings.json", WSAP_ACT_ZED_OPEN_SETTINGS_FILE),
        MENU_ITEM("Open Keymap", WSAP_ACT_ZED_OPEN_KEYMAP),
        MENU_ITEM("Open keymap.json", WSAP_ACT_ZED_OPEN_KEYMAP_FILE),
        MENU_SEP(),
        MENU_ITEM("Toggle FPS Overlay", WSAP_ACT_DEV_TOGGLE_FPS_OVERLAY),
        MENU_ITEM("Toggle Inspector", WSAP_ACT_DEV_TOGGLE_INSPECTOR),
    };

    const wui_tk_menu_item *items = NULL;
    int count = 0;
    switch (menu_index) {
    case 0: items = file_items;  count = fc; break;
    case 1: items = edit_items;  count = (int)(sizeof(edit_items) / sizeof(edit_items[0])); break;
    case 2: items = sel_items;   count = (int)(sizeof(sel_items) / sizeof(sel_items[0])); break;
    case 3: items = view_items;  count = (int)(sizeof(view_items) / sizeof(view_items[0])); break;
    case 4: items = go_items;    count = (int)(sizeof(go_items) / sizeof(go_items[0])); break;
    case 5: items = debug_items; count = (int)(sizeof(debug_items) / sizeof(debug_items[0])); break;
    case 6: items = term_items;  count = (int)(sizeof(term_items) / sizeof(term_items[0])); break;
    case 7: items = help_items;  count = (int)(sizeof(help_items) / sizeof(help_items[0])); break;
    default: return;
    }

    wui_tk_vec2i pos = { 12 + menu_index * 52, 32 };
    wui_tk_widget *anchor = app_menu_anchor(ide, menu_index);
    if (anchor) {
        wui_tk_rect2i b = wui_tk_widget_bounds(anchor);
        if (b.width > 0 && b.height > 0) {
            pos = (wui_tk_vec2i){ b.x, b.y + b.height };
        }
    }
    if (wui_tk_yasl_menu_open(ide->window, items, count, pos, menu_action_cb, NULL, ide)) {
        ide->app_menu_active = true;
        wui_tk_yasl_menu_set_escape(ide->window, menu_bar_escape_cb, ide);
    }
}

#undef MENU_ITEM
#undef MENU_SEP
