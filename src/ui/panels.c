#define _POSIX_C_SOURCE 200809L

#include "ui/panels.h"

#include <ctype.h>
#include <fnmatch.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <wui_tk/custom.h>
#include "ui/icons.h"

#include "editor/annotations.h"
#include "editor/document.h"
#include "editor/multicursor.h"
#include "editor/position.h"
#include "editor/syntax.h"
#include "editor/text.h"
#include "ui/call_preview.h"
#include "ui/dispatch.h"
#include "ui/dnd.h"
#include "ui/docking.h"
#include "ui/git_history.h"
#include "ui/modals.h"
#include "ui/scrollbar.h"

#define WSAP_MAX_SEARCH_HITS        5000u
#define WSAP_MAX_SEARCH_GROUPS      2048u
#define WSAP_OUTLINE_MAX            256u
#define WSAP_SETTINGS_NAV_COUNT     5u
#define WSAP_MAX_KEYMAP_ROWS        256u
#define WSAP_MAX_COMMITS            64u
#define WSAP_MAX_DIAG_CARDS         256u
#define WSAP_MAX_DIAG_TAB_CARDS     512u
#define WSAP_MAX_GIT_SECTION_ROWS   256u
#define WSAP_MAX_GIT_HUNKS          64u
#define WSAP_MAX_DEBUG_ROWS         256u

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

static void begin_panel_drag(wsap_ide *ide, wui_tk_widget *widget,
                             wsap_dnd_payload *payload, wui_tk_vec2i press)
{
    wui_tk_rect2i bounds = wui_tk_widget_bounds(widget);
    float scale = wui_tk_widget_scale(widget);
    payload->grab = (wui_tk_vec2f){ press.x / scale, press.y / scale };
    wui_tk_vec2i origin = wsap_dock_main_point(ide, widget, (wui_tk_vec2i){ bounds.x, bounds.y });
    bounds.x = origin.x;
    bounds.y = origin.y;
    wsap_dnd_begin_candidate(ide->dnd, payload, wsap_dock_main_point(ide, widget, press), bounds);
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
    begin_panel_drag(ide, widget, &payload, press_pos);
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
        if (ide->dnd && wsap_dnd_pointer_release(ide->dnd, wsap_dock_main_point(ide, widget, p->pos), ev->time_ms)) {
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
    if (ide->dock_git_commit && is_descendant(scope, ide->dock_git_commit)) {
        ide->dock_git_commit = NULL;
    }
    if (ide->dock_watch_input &&
        is_descendant(scope, wui_tk_input_widget(ide->dock_watch_input))) {
        ide->dock_watch_input = NULL;
    }
}

void wsap_panels_rebuild_for(wsap_ide *ide, wsap_dock_panel_id panel_id)
{
    int dock = wsap_ide_dock_of_panel(ide, panel_id);
    if (dock >= 0 && ide->dock_active_panel[dock] == panel_id)
        wsap_panels_rebuild_slot(ide, dock);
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
    if (fd >= 0 && fd < WSAP_DOCK_CAP &&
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
} dock_anim_slot;

#define WSAP_CALL_ITEMS_MAX 8u
#define WSAP_CALL_EDGES_MAX 128u
#define WSAP_CALL_RAW_MAX   4096u
#define WSAP_CALL_PATH_MAX  PATH_MAX
#define WSAP_SEARCH_MAX_FILE_BYTES (8u * 1024u * 1024u)

typedef struct call_hier_item {
    char name[96];
    char detail[128];
    char path[WSAP_CALL_PATH_MAX];
    uint32_t line_0;
    uint32_t col_utf16_0;
} call_hier_item;

typedef struct call_hier_root_item {
    call_hier_item item;
    char raw_json[WSAP_CALL_RAW_MAX];
} call_hier_root_item;

typedef struct outline_sym_entry {
    char name[128];
    char path[512];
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
    size_t git_sec_display_limit[3];
    char git_expanded_rel[PATH_MAX];
    bool git_expanded_staged;
    bool git_expanded_valid;
    char pending_discard_rel[PATH_MAX];
    char pending_discard_abs[PATH_MAX];
    bool pending_discard_untracked;
    bool pending_discard_is_hunk;
    size_t pending_discard_hunk_idx;

    /* Diagnostics panel progressive display limit. */
    size_t diag_display_limit;
    char diag_limit_path[PATH_MAX];

    /* Debug Console virtual log follow-tail state. */
    bool console_follow_bottom;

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
    call_hier_item ch_edges[WSAP_CALL_EDGES_MAX];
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
    dock_anim_slot dock_anim[WSAP_DOCK_CAP];
    dock_anim_slot dock_anim_fallback;
};

static dock_anim_slot *dock_anim_slot_for(const wsap_ide *ide, int dock)
{
    if (!ide || !ide->panel_state) {
        return NULL;
    }
    if (dock >= 0 && dock < WSAP_DOCK_CAP) {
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
    state->extra.console_follow_bottom = true;
    state->extra.diag_display_limit = WSAP_MAX_DIAG_CARDS;
    for (int i = 0; i < 3; i++) {
        state->extra.git_sec_display_limit[i] = WSAP_MAX_GIT_SECTION_ROWS;
    }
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
            wsap_panels_rebuild_for(ide, WSAP_PANEL_SEARCH);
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
        wsap_panels_rebuild_for(ide, WSAP_PANEL_SEARCH);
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
        wsap_panels_rebuild_for(ide, WSAP_PANEL_GIT);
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

static wui_tk_vec2f panel_ticker_measure(const wui_tk_widget *widget, wui_tk_constraintsf c)
{
    (void)widget;
    (void)c;
    return (wui_tk_vec2f){ 0, 0 };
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
    if (!ide || !path || !path[0]) return;
    bool floating = wsap_is_float(ide->focused_dock);
    wsap_ide_open_lsp_location(ide, path, (wsap_lsp_position){ line_0, col_utf16_0 });
    if (floating) wsap_dock_raise(ide, -1);
}

static wsap_icon_id dock_panel_icon(wsap_dock_panel_id panel_id)
{
    switch (panel_id) {
    case WSAP_PANEL_FILES:          return WSAP_ICON_FOLDER;
    case WSAP_PANEL_SEARCH:         return WSAP_ICON_SEARCH;
    case WSAP_PANEL_GIT:            return WSAP_ICON_FILE_GIT;
    case WSAP_PANEL_OUTLINE:        return WSAP_ICON_OUTLINE;
    case WSAP_PANEL_ROOTS:          return WSAP_ICON_ROOTS;
    case WSAP_PANEL_PROBLEMS:       return WSAP_ICON_PROBLEMS;
    case WSAP_PANEL_TERMINAL:       return WSAP_ICON_FILE_TERMINAL;
    case WSAP_PANEL_DEBUG:          return WSAP_ICON_DEBUG;
    case WSAP_PANEL_CONSOLE:        return WSAP_ICON_CONSOLE;
    case WSAP_PANEL_DIAGNOSTICS:    return WSAP_ICON_DIAGNOSTICS;
    case WSAP_PANEL_CALL_HIERARCHY: return WSAP_ICON_CALL_HIERARCHY;
    default:                        return WSAP_ICON_NONE;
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

static wui_tk_vec2f dock_ind_measure(const wui_tk_widget *widget, wui_tk_constraintsf c)
{
    (void)widget;
    float w = c.max.x > 0 && isfinite(c.max.x) ? c.max.x : 0;
    return (wui_tk_vec2f){ w, 2 };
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
            wsap_dock_set_tab_fade(ind->ide, ind->dock, 0.0f);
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
    if (ind->fade_running) {
        float alpha = wui_tk_scalar_anim_sample(&ind->fade_anim, t_ms);
        ind->fade_running = wui_tk_scalar_anim_is_active(&ind->fade_anim, t_ms);
        wsap_dock_set_tab_fade(ind->ide, ind->dock, ind->fade_running ? 1.0f - alpha : 0.0f);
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

    if (glide_active || ind->fade_running || ind->anim_pending) {
        return now_ms;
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
    .paint_px = dock_ind_paint,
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

static wui_tk_button *add_svg_btn(wsap_ide *ide, wui_tk_widget *parent, const char *label,
                                  wsap_icon_id icon, const char *cls,
                                  const char *tooltip, wui_tk_button_click_fn fn,
                                  void *ud, uintptr_t tag)
{
    wui_tk_button *b = add_btn(parent, label, cls ? cls : "ide-icon-btn",
                               fn, ud, tag);
    if (!b) {
        return NULL;
    }
    wsap_icon_set_button(ide->icon_cache, b, icon);
    if (tooltip && tooltip[0] && (!label || strcmp(tooltip, label))) {
        wui_tk_widget_set_tooltip(wui_tk_button_widget(b), tooltip);
    }
    return b;
}

static void add_dock_tab_icon(wsap_ide *ide, wui_tk_widget *parent, wsap_icon_id icon,
                              const char *label, bool active)
{
    const char *cls = active ? "ide-icon-btn ide-dock-tab-icon active"
                             : "ide-icon-btn ide-dock-tab-icon";
    wui_tk_button *b = add_svg_btn(ide, parent, label, icon, cls, NULL, NULL, NULL, 0u);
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
                wsap_ide_sync_editor_vim(ide, t->editor);
                t->editor->tab_size = ide->settings.tab_size ? ide->settings.tab_size : 4u;
                t->editor->soft_tabs = ide->settings.soft_tabs;
                t->editor->soft_wrap = ide->settings.soft_wrap;
                t->editor->line_numbers = ide->settings.line_numbers;
                t->editor->show_inlay_hints = ide->settings.inlay_hints;
                t->editor->show_whitespaces = ide->settings.show_whitespaces;
                t->editor->indent_guides = ide->settings.indent_guides;
                wui_tk_widget_invalidate_flags(&t->editor->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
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
    wsap_ide_sync_dock_sizes(ide);
    wui_tk_widget_set_hidden(ide->dock_left, !ide->settings.left_dock_open);
    wui_tk_widget_set_hidden(ide->dock_right, !ide->settings.right_dock_open);
    wui_tk_widget_set_hidden(ide->dock_bottom, !ide->settings.bottom_dock_open);
}

static void sync_all_settings(wsap_ide *ide)
{
    if (!ide) {
        return;
    }
    sync_editor_settings_tree(ide, ide->pane_root);
    wsap_ide_sync_fonts(ide);
    apply_layout_settings(ide);
    wsap_ide_update_statusbar(ide);
}

/* --- Left dock tab switching and panels --- */

typedef struct dock_header_tab_ctx {
    wsap_ide *ide;
    wsap_dock_panel_id panel_id;
    int src_dock;
    float scroll_remainder;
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
    if (!ctx || !ctx->ide || !ev) return false;
    wsap_ide *ide = ctx->ide;
    int dock = ctx->src_dock;
    bool group = ctx->panel_id == WSAP_PANEL_COUNT;
    if (group && wsap_tabbar_scroll_event(widget, ev, &ctx->scroll_remainder)) return true;
    wsap_dock_panel_id panel = group ? ide->dock_active_panel[dock] : ctx->panel_id;
    if (ev->kind == WUI_TK_EVENT_POINTER) {
        const wui_tk_pointer_event *p = &ev->data.pointer;
        if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
            if (p->clicks == 2) {
                wsap_ide_toggle_float(ide, panel, group);
                return true;
            }
            ctx->pressed = true;
            ctx->started_dnd = ide->dnd != NULL;
            if (ide->dnd) {
                wsap_dnd_payload payload = {
                    .kind = WSAP_DND_DOCK_PANEL,
                    .dock_panel_id = panel,
                    .src_dock = dock,
                    .whole_group = group,
                    .dock_area = wui_tk_widget_bounds(ide->body),
                    .suppress_snap = (p->mods & WUI_TK_UI_MOD_CTRL) != 0,
                    .icon_id = dock_panel_icon(panel),
                };
                if (group && ide->dock_panel_count[dock] > 1u) {
                    snprintf(payload.label, sizeof(payload.label), "%s + %zu",
                             wsap_dock_panel_title(panel), ide->dock_panel_count[dock] - 1u);
                } else {
                    copy_str(payload.label, sizeof(payload.label), wsap_dock_panel_title(panel));
                }
                begin_panel_drag(ide, widget, &payload, p->pos);
            }
            wui_tk_widget_capture_pointer(widget);
            return true;
        }
    }
    bool clicked = false;
    if (!finish_dnd_candidate_event(ide, widget, ev, &ctx->pressed, &ctx->started_dnd, &clicked)) {
        return false;
    }
    if (clicked && !group) wsap_ide_focus_dock_panel(ide, panel);
    return true;
}

void wsap_dock_bind_handle(wsap_ide *ide, wui_tk_widget *widget, int slot)
{
    dock_header_tab_ctx *ctx = calloc(1u, sizeof(*ctx));
    if (!ctx) return;
    ctx->ide = ide;
    ctx->src_dock = slot;
    ctx->panel_id = WSAP_PANEL_COUNT;
    wui_tk_widget_set_event_handler(widget, dock_header_tab_event_cb, ctx);
    wui_tk_widget_set_destroy_observer(widget, free_ud_cb, ctx);
    wui_tk_widget_set_tooltip(widget, "Drag the group or double-click to toggle docking");
}

static void toggle_float_btn_cb(wui_tk_button *btn, void *ud)
{
    wsap_ide *ide = ud;
    int dock = (int)(uintptr_t)wui_tk_button_widget(btn)->userdata;
    wsap_ide_toggle_float(ide, ide->dock_active_panel[dock], true);
}

static void close_dock_btn_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    dock_close_ctx *ctx = ud;
    if (!ctx || !ctx->ide) {
        return;
    }
    wsap_ide_close_dock(ctx->ide, ctx->dock);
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
                                           wsap_icon_id icon, const char *cls,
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
    wui_tk_button *b = add_svg_btn(ide, parent, label, icon, cls, tooltip,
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
    wsap_panels_rebuild_for(ide, WSAP_PANEL_FILES);
}

static void project_collapse_all_action(wsap_ide *ide)
{
    if (ide->project) {
        wsap_project_collapse_all(ide->project);
    }
    wsap_panels_reset_project_scroll(ide);
    wsap_panels_rebuild_for(ide, WSAP_PANEL_FILES);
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
    wsap_panels_rebuild_for(ide, WSAP_PANEL_FILES);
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
            wsap_panels_rebuild_for(ide, WSAP_PANEL_FILES);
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

static uint64_t fnv1a_bytes(const char *s, size_t len)
{
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0u; i < len; i++) {
        h ^= (unsigned char)s[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static const wsap_theme *panel_theme(const wsap_ide *ide)
{
    return (ide && ide->theme) ? ide->theme : wsap_theme_at(0u);
}

static float panel_ui_font_size(const wsap_ide *ide)
{
    if (ide && ide->settings.ui_font_size >= 8.0f && ide->settings.ui_font_size <= 36.0f) {
        return ide->settings.ui_font_size;
    }
    return WSAP_DEFAULT_UI_FONT_SIZE;
}

static float panel_row_height(const wsap_ide *ide)
{
    float fs = panel_ui_font_size(ide);
    float h = ceilf(fs * 1.45f) + 5.0f;
    return h < 24.0f ? 24.0f : h;
}

static float panel_measure_text(const wui_tk_widget *widget, const char *s, size_t len,
                                wui_tk_font_role role, uint32_t weight, float size)
{
    if (!widget || !s || len == 0u) {
        return 0.0f;
    }
    wui_tk_text_spec spec = {
        .family = role == WUI_TK_FONT_MONO ? NULL : widget->style.font_family,
        .role = role, .weight = weight, .size = size,
    };
    return wui_tk_widget_measure_text(widget, spec, wui_tk_str_from(s, len)).x;
}

static void panel_draw_text(wui_tk_canvas *canvas, wui_tk_rect2f box,
                            const char *s, size_t len, wui_tk_font_role role,
                            uint32_t weight, float size, wui_tk_color color)
{
    if (!canvas || !s || len == 0u || box.width <= 0.0f || box.height <= 0.0f) {
        return;
    }
    const wui_tk_widget *widget = canvas->pixels->widget;
    wui_tk_text_spec spec = {
        .family = widget && role != WUI_TK_FONT_MONO ? widget->style.font_family : NULL,
        .role = role, .weight = weight, .size = size,
    };
    (void)wui_tk_canvas_text(canvas, box, wui_tk_str_from(s, len), color, spec);
}

static void panel_draw_icon(wui_tk_canvas *canvas, const wui_tk_widget *widget,
                            const wsap_ide *ide, wsap_icon_id fallback_id,
                            wui_tk_color fallback_col, const char *file_path_for_pack,
                            wui_tk_rect2f rect)
{
    if (!canvas || !widget || !ide || !ide->icon_cache ||
        rect.width <= 0.0f || rect.height <= 0.0f) {
        return;
    }
    float scale = wui_tk_widget_scale(widget);
    wui_tk_rect2i dst = wui_tk_rect_to_px(scale, rect);
    int32_t px = dst.width < dst.height ? dst.width : dst.height;
    if (px < 1) px = 1;
    if (px > 4096) px = 4096;
    uint32_t px_sz = (uint32_t)px;

    wui_tk_image_ref img = { 0 };
    bool ok = false;
    if (file_path_for_pack && file_path_for_pack[0] && ide->icon_pack) {
        const char *svg = wsap_icon_pack_resolve_file(ide->icon_pack, file_path_for_pack);
        if (svg && svg[0]) {
            const wsap_theme *th = panel_theme(ide);
            wui_tk_color tint = th ? th->fg : wui_tk_rgb(200, 206, 214);
            ok = wsap_icon_cache_get_path(ide->icon_cache, svg, tint, px_sz, &img);
        }
    }
    if (!ok) {
        ok = wsap_icon_cache_get(ide->icon_cache, fallback_id, fallback_col, px_sz, &img);
    }
    if (ok) {
        (void)wui_tk_canvas_image(canvas, rect, &img, 255u);
    }
}

static void panel_draw_centered_empty(wui_tk_canvas *canvas, const wui_tk_widget *widget,
                                      wui_tk_rect2f bounds, float fs,
                                      const char *msg, wui_tk_color color)
{
    if (!canvas || !widget || !msg || !msg[0] ||
        bounds.width <= 0.0f || bounds.height <= 0.0f) {
        return;
    }
    size_t len = strlen(msg);
    float tw = panel_measure_text(widget, msg, len, WUI_TK_FONT_REGULAR, 400u, fs);
    float lh = ceilf(fs * 1.4f);
    float x = bounds.x + (bounds.width - tw) * 0.5f;
    float y = bounds.y + (bounds.height - lh) * 0.5f;
    if (x < bounds.x + 12.0f) x = bounds.x + 12.0f;
    if (y < bounds.y + 8.0f) y = bounds.y + 8.0f;
    panel_draw_text(canvas,
                    (wui_tk_rect2f){ x, y, fmaxf(0.0f, bounds.width - (x - bounds.x) - 8.0f), lh },
                    msg, len, WUI_TK_FONT_REGULAR, 400u, fs, color);
}

static size_t sanitize_single_line(const char *src, char *dst, size_t cap)
{
    if (!dst || cap == 0u) {
        return 0u;
    }
    if (!src) {
        dst[0] = '\0';
        return 0u;
    }
    size_t out = 0u;
    for (const char *p = src; *p && *p != '\n' && *p != '\r' && out + 1u < cap; p++) {
        if (*p == '\t') {
            for (int s = 0; s < 4 && out + 1u < cap; s++) {
                dst[out++] = ' ';
            }
        } else {
            dst[out++] = *p;
        }
    }
    dst[out] = '\0';
    return out;
}

static bool panel_virtual_wheel_fallback(wui_tk_widget *widget,
                                         const wui_tk_custom_event *event,
                                         float row_h, float *remainder)
{
    /* When mounted in a surface, let wui_tk_scroll_wheel handle smooth wheel/trackpad
     * scrolling and emit WUI_TK_ACTION_SCROLL. Only handle direct widget dispatch here. */
    if (!widget || widget->impl.surface || !event || !event->raw ||
        event->raw->kind != WUI_TK_EVENT_POINTER ||
        event->raw->data.pointer.kind != WUI_TK_POINTER_SCROLL) {
        return false;
    }
    float step = 3.0f * row_h * wui_tk_widget_scale(widget);
    float dy = wui_tk_scroll_delta_px(&event->raw->data.pointer, wui_tk_vec2f_splat(step)).y;
    if (dy == 0.0f) return false;
    wui_tk_vec2i off = wui_tk_widget_scroll_offset(widget);
    int amount = wui_tk_scroll_accumulate(remainder, dy);
    int next_y = wui_tk_sat_i32((int64_t)off.y + amount);
    if (next_y < 0) next_y = 0;
    if (next_y == 0 && *remainder < 0.0f) *remainder = 0.0f;
    if (next_y != off.y) {
        (void)wui_tk_widget_set_scroll_offset(widget, (wui_tk_vec2i){ off.x, next_y });
    }
    return true;
}

/* Single lightweight widget replacing up to 10 indent-guide + chevron-spacer widgets per tree row. */
typedef struct tree_indent_widget {
    wui_tk_widget widget;
    const wsap_ide *ide;
    uint8_t guides;
    bool chev_spacer;
} tree_indent_widget;

static wui_tk_vec2f tree_indent_measure(const wui_tk_widget *widget, wui_tk_constraintsf c)
{
    (void)c;
    const tree_indent_widget *ti = WUI_TK_CONTAINER_OF(widget, tree_indent_widget, widget);
    float w = (float)((unsigned)ti->guides + (ti->chev_spacer ? 1u : 0u)) * 14.0f;
    return (wui_tk_vec2f){ w, 24.0f };
}

static void tree_indent_style_changed(wui_tk_widget *widget)
{
    if (!widget) {
        return;
    }
    widget->style.flex_shrink = 0.0f;
    widget->style.has_flags |= WUI_TK_CSS_HAS_FLEX_SHRINK;
}

static void tree_indent_paint(const wui_tk_widget *widget, wui_tk_canvas *canvas)
{
    const tree_indent_widget *ti = WUI_TK_CONTAINER_OF(widget, tree_indent_widget, widget);
    if (!canvas || ti->guides == 0u || canvas->bounds.height <= 0.0f) {
        return;
    }
    const wsap_theme *th = panel_theme(ti->ide);
    wui_tk_color col = th ? th->border : wui_tk_rgb(60, 66, 78);
    col.a = (th && !th->dark) ? 0x88u : 0x66u;
    for (uint8_t g = 0u; g < ti->guides; g++) {
        wui_tk_rect2f line = { (float)g * 14.0f, 0.0f, 1.0f, canvas->bounds.height };
        (void)wui_tk_canvas_rect(canvas, line, col);
    }
}

static const wui_tk_widget_ops WSAP_TREE_INDENT_OPS = {
    .name = "wsap_tree_indent",
    .measure = tree_indent_measure,
    .style_changed = tree_indent_style_changed,
    .paint = tree_indent_paint,
};

static void add_tree_indent(const wsap_ide *ide, wui_tk_widget *row,
                            uint32_t guides, bool chev_spacer)
{
    if (!row || (guides == 0u && !chev_spacer)) {
        return;
    }
    tree_indent_widget *ti = calloc(1u, sizeof(*ti));
    if (!ti) {
        return;
    }
    ti->ide = ide;
    ti->guides = (uint8_t)(guides <= 10u ? guides : 10u);
    ti->chev_spacer = chev_spacer;
    wui_tk_widget_init(&ti->widget, &WSAP_TREE_INDENT_OPS, ti);
    ti->widget.impl.owns_storage = true;
    wui_tk_widget_set_pointer_transparent(&ti->widget, true);
    ti->widget.style.flex_shrink = 0.0f;
    ti->widget.style.has_flags |= WUI_TK_CSS_HAS_FLEX_SHRINK;
    if (!wui_tk_widget_add_child(row, &ti->widget)) {
        wui_tk_widget_destroy(&ti->widget);
    }
}

/* O(G * depth + N) hash map indexing git status flags by relative path and ancestor directories. */
typedef struct git_flag_slot {
    const char *key;
    size_t len;
    uint64_t hash;
    uint32_t exact_flags;
    uint32_t child_flags;
    bool used;
    bool has_exact;
} git_flag_slot;

typedef struct git_flag_map {
    git_flag_slot *slots;
    size_t cap;
    size_t count;
    uint32_t root_flags;
} git_flag_map;

static void git_flag_map_free(git_flag_map *map)
{
    if (!map) {
        return;
    }
    free(map->slots);
    *map = (git_flag_map){ 0 };
}

static bool git_flag_map_reserve(git_flag_map *map, size_t min_cap)
{
    size_t ncap = map->cap ? map->cap : 64u;
    while (ncap < min_cap) {
        if (ncap > SIZE_MAX / 2u) {
            return false;
        }
        ncap *= 2u;
    }
    git_flag_slot *ns = calloc(ncap, sizeof(*ns));
    if (!ns) {
        return false;
    }
    size_t mask = ncap - 1u;
    for (size_t i = 0u; i < map->cap; i++) {
        if (!map->slots[i].used) {
            continue;
        }
        size_t pos = (size_t)map->slots[i].hash & mask;
        while (ns[pos].used) {
            pos = (pos + 1u) & mask;
        }
        ns[pos] = map->slots[i];
    }
    free(map->slots);
    map->slots = ns;
    map->cap = ncap;
    return true;
}

static void git_flag_map_insert(git_flag_map *map, const char *key, size_t len,
                                uint32_t flags, bool is_exact)
{
    if (!map || !key || len == 0u) {
        return;
    }
    if ((map->count + 1u) * 2u > map->cap) {
        if (!git_flag_map_reserve(map, map->cap ? map->cap * 2u : 64u)) {
            return;
        }
    }
    uint64_t h = fnv1a_bytes(key, len);
    size_t mask = map->cap - 1u;
    size_t pos = (size_t)h & mask;
    while (map->slots[pos].used) {
        git_flag_slot *s = &map->slots[pos];
        if (s->hash == h && s->len == len && memcmp(s->key, key, len) == 0) {
            if (is_exact) {
                if (!s->has_exact) {
                    s->exact_flags = flags;
                    s->has_exact = true;
                }
            } else {
                s->child_flags |= flags;
            }
            return;
        }
        pos = (pos + 1u) & mask;
    }
    git_flag_slot *dst = &map->slots[pos];
    dst->key = key;
    dst->len = len;
    dst->hash = h;
    dst->used = true;
    dst->has_exact = is_exact;
    dst->exact_flags = is_exact ? flags : 0u;
    dst->child_flags = is_exact ? 0u : flags;
    map->count++;
}

static void git_flag_map_build(git_flag_map *map,
                               const wsap_git_status_entry *entries, size_t count)
{
    memset(map, 0, sizeof(*map));
    if (!entries || count == 0u) {
        return;
    }
    size_t init_cap = 64u;
    while (init_cap < count * 4u && init_cap < (1u << 20)) {
        init_cap *= 2u;
    }
    if (!git_flag_map_reserve(map, init_cap)) {
        return;
    }
    for (size_t i = 0u; i < count; i++) {
        const char *gp = entries[i].path;
        if (!gp || !gp[0]) {
            continue;
        }
        uint32_t fl = entries[i].status_flags;
        map->root_flags |= fl;
        size_t plen = strlen(gp);
        git_flag_map_insert(map, gp, plen, fl, true);
        for (size_t k = 1u; k < plen; k++) {
            if (gp[k] == '/') {
                git_flag_map_insert(map, gp, k, fl, false);
            }
        }
    }
}

static uint32_t git_flag_map_lookup(const git_flag_map *map,
                                    const char *workdir, size_t wlen,
                                    const char *abs_path, bool is_dir)
{
    if (!map || !map->slots || map->cap == 0u || !workdir || !abs_path) {
        return 0u;
    }
    if (!wlen || strncmp(abs_path, workdir, wlen) != 0) {
        return 0u;
    }
    const char *rel = abs_path + wlen;
    if (*rel && *rel != '/' && workdir[wlen - 1] != '/') return 0u;
    while (*rel == '/') rel++;
    if (!*rel) return is_dir ? map->root_flags : 0u;
    size_t rlen = strlen(rel);
    uint64_t h = fnv1a_bytes(rel, rlen);
    size_t mask = map->cap - 1u;
    size_t pos = (size_t)h & mask;
    while (map->slots[pos].used) {
        const git_flag_slot *s = &map->slots[pos];
        if (s->hash == h && s->len == rlen && memcmp(s->key, rel, rlen) == 0) {
            if (s->has_exact) {
                return s->exact_flags;
            }
            return is_dir ? s->child_flags : 0u;
        }
        pos = (pos + 1u) & mask;
    }
    return 0u;
}

/* A flex column constrains labels to the viewport before they can overflow.
 * Measure each row without that constraint, then stretch short rows only to
 * the viewport so a long name cannot push other rows' Git badges offscreen. */
typedef struct project_tree_widget {
    wui_tk_widget widget;
    wui_tk_vec2i content;
} project_tree_widget;

static wui_tk_vec2i project_tree_measure(const wui_tk_widget *tree, wui_tk_constraints limits)
{
    project_tree_widget *list = tree->userdata;
    wui_tk_vec2i content = { 0 };
    for (wui_tk_widget *row = tree->first_child; row; row = row->next_sibling) {
        wui_tk_vec2i size = wui_tk_widget_measure(row, wui_tk_constraints_unbounded());
        if (size.x > content.x) content.x = size.x;
        content.y += size.y;
    }
    list->content = content;
    return wui_tk_constraints_clamp(limits, content);
}

static void project_tree_layout(wui_tk_widget *tree, wui_tk_rect2i bounds)
{
    int y = bounds.y + wui_tk_widget_px(tree, WSAP_SCROLLBAR_PAD);
    for (wui_tk_widget *row = tree->first_child; row; row = row->next_sibling) {
        int width = wui_tk_max_i32(bounds.width, row->measured_size.x);
        int height = row->measured_size.y;
        wui_tk_widget_place(row, (wui_tk_rect2i){bounds.x, y, width, height});
        y += height;
    }
}

static wui_tk_vec2i project_tree_content_size(const wui_tk_widget *tree)
{
    const project_tree_widget *list = tree->userdata;
    wui_tk_vec2i content = list->content;
    content.y += 2 * wui_tk_widget_px(tree, WSAP_SCROLLBAR_PAD);
    if (content.x > tree->bounds.width) content.y += wui_tk_widget_px(tree, WSAP_SCROLLBAR_LANE);
    return content;
}

static const wui_tk_widget_ops PROJECT_TREE_OPS = {
    .name = "wsap_project_tree",
    .measure_px = project_tree_measure,
    .layout_px = project_tree_layout,
    .content_size_px = project_tree_content_size,
};

wui_tk_widget *wsap_panels_project_tree(wsap_ide *ide)
{
    wui_tk_widget *tree = ide->dock_left_list;
    return tree && tree->ops == &PROJECT_TREE_OPS ? tree : NULL;
}

void wsap_panels_reset_project_scroll(wsap_ide *ide)
{
    ide->dock_scroll[WSAP_PANEL_FILES] = (wui_tk_vec2i){ 0 };
    wui_tk_widget *tree = wsap_panels_project_tree(ide);
    if (tree) (void)wui_tk_widget_set_scroll_offset(tree, (wui_tk_vec2i){ 0 });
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
        wui_tk_label_set_wrap(tl, WUI_TK_LABEL_ELLIPSIS);
        wui_tk_widget_set_tooltip(wui_tk_label_widget(tl), root_title);
    }
    size_t marked_count = ide->project ? wsap_project_marked_count(ide->project) : 0u;
    if (marked_count > 0u) {
        char mbuf[32];
        snprintf(mbuf, sizeof(mbuf), "%zu marked", marked_count);
        wui_tk_label *ml = wui_tk_label_new(hdr, mbuf);
        if (ml) {
            wui_tk_widget_set_class(wui_tk_label_widget(ml), "ide-tree-badge-mod");
            wui_tk_label_set_wrap(ml, WUI_TK_LABEL_ELLIPSIS);
        }
        add_panel_action_btn(hdr, "Clear Marks", WSAP_ICON_CLOSE, "ide-icon-btn",
                             "Clear Marks", project_clear_marks_action, ide);
    }
    add_svg_btn(ide, hdr, "New File", WSAP_ICON_FILE_PLUS, "ide-icon-btn", "New File",
                dispatch_btn_cb, ide,
                (uintptr_t)WSAP_ACT_PROJECT_PANEL_NEW_FILE);
    add_svg_btn(ide, hdr, "New Directory", WSAP_ICON_FOLDER_PLUS, "ide-icon-btn",
                "New Directory", dispatch_btn_cb, ide,
                (uintptr_t)WSAP_ACT_PROJECT_PANEL_NEW_DIRECTORY);
    add_panel_action_btn(hdr, "Refresh", WSAP_ICON_REFRESH, "ide-icon-btn",
                         "Refresh Explorer", project_refresh_action, ide);
    add_panel_action_btn(hdr, "Collapse All", WSAP_ICON_COLLAPSE, "ide-icon-btn",
                         "Collapse Folders", project_collapse_all_action, ide);
    if (ide->project && wsap_project_root_count(ide->project) > 0u) {
        add_panel_action_btn(hdr, "Close Folder", WSAP_ICON_FOLDER_MINUS,
                             "ide-icon-btn", "Close Folder",
                             project_close_folder_action, ide);
    }

    size_t count = ide->project ? wsap_project_entry_count(ide->project) : 0u;
    if (count == 0u) {
        wui_tk_widget *list = wui_tk_column_new(parent);
        wui_tk_widget_set_class(list, "ide-scroll-list");
        ide->dock_left_list = list;
        wui_tk_widget *empty = wui_tk_column_new(list);
        if (empty) {
            wui_tk_widget_set_class(empty, "ide-empty-state");
            wui_tk_label_new(empty, "No folder open");
            add_btn(empty, "Open Folder", "ide-btn-accent", dispatch_btn_cb, ide,
                    (uintptr_t)WSAP_ACT_WORKSPACE_OPEN);
        }
        return;
    }

    project_tree_widget *tree = calloc(1u, sizeof(*tree));
    if (!tree) return;
    wui_tk_widget *list = &tree->widget;
    wui_tk_widget_init(list, &PROJECT_TREE_OPS, tree);
    list->impl.owns_storage = true;
    if (!wui_tk_widget_add_child(parent, list)) {
        wui_tk_widget_destroy(list);
        return;
    }
    wui_tk_widget_set_class(list, "ide-scroll-list ide-file-tree");
    ide->dock_left_list = list;

    wsap_git_status_entry *git_entries = NULL;
    size_t git_count = 0u;
    const char *wd = NULL;
    size_t wd_len = 0u;
    git_flag_map git_map = { 0 };
    if (ide->git) {
        wd = wsap_git_workdir(ide->git);
        wd_len = wd ? strlen(wd) : 0u;
        (void)wsap_git_status(ide->git, &git_entries, &git_count);
        if (git_count > 0u) {
            git_flag_map_build(&git_map, git_entries, git_count);
        }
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
        add_tree_indent(ide, row, guides, !e->is_dir);

        uint32_t gflags = git_flag_map_lookup(&git_map, wd, wd_len, e->path, e->is_dir);
        const char *lbl_cls = e->is_dir ? "ide-tree-dir" : "ide-tree-label";
        const char *badge_txt = NULL;
        const char *badge_cls = NULL;
        wui_tk_color dir_tint = ide->theme ? ide->theme->fg_muted : wui_tk_rgb(140, 148, 160);
        if (gflags & WSAP_GIT_STATUS_CONFLICTED) {
            lbl_cls = "ide-tree-git-del";
            badge_txt = "!";
            badge_cls = "ide-tree-badge-del ide-tree-status";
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
            badge_cls = "ide-tree-badge-del ide-tree-status";
        } else if (gflags & (WSAP_GIT_STATUS_UNSTAGED | WSAP_GIT_STATUS_STAGED)) {
            lbl_cls = "ide-tree-git-mod";
            badge_txt = (gflags & WSAP_GIT_STATUS_UNSTAGED) ? "M" : "S";
            badge_cls = "ide-tree-badge-mod ide-tree-status";
        } else if (gflags & WSAP_GIT_STATUS_UNTRACKED) {
            lbl_cls = "ide-tree-git-add";
            badge_txt = "U";
            badge_cls = "ide-tree-badge-add ide-tree-status";
        }

        if (e->is_dir) {
            wui_tk_color chev_col = ide->theme ? ide->theme->fg_muted : wui_tk_rgb(130, 136, 148);
            wsap_icon_add_widget(ide->icon_cache, row,
                                 e->is_expanded ? WSAP_ICON_CHEVRON_DOWN_SMALL : WSAP_ICON_CHEVRON_RIGHT_SMALL,
                                 chev_col, 12u, "ide-tree-chev");
            wsap_icon_add_folder(ide->icon_cache, ide->theme, row,
                                 e->name, e->is_expanded, dir_tint,
                                 14u, "ide-tree-icon-slot");
        } else {
            wsap_icon_add_file(ide->icon_cache, ide->theme, row, e->name,
                               14u, "ide-tree-icon-slot");
        }

        wui_tk_label *lbl = wui_tk_label_new(row, e->name ? e->name : "?");
        if (lbl) {
            wui_tk_widget_set_class(wui_tk_label_widget(lbl), lbl_cls);
            wui_tk_label_set_wrap(lbl, WUI_TK_LABEL_CLIP);
        }

        if (e->is_marked) {
            wui_tk_label *mk = wui_tk_label_new(row, "\xe2\x80\xa2");
            if (mk) {
                wui_tk_widget_set_class(wui_tk_label_widget(mk), "ide-tree-badge-mod");
                wui_tk_widget_set_tooltip(wui_tk_label_widget(mk), "Marked");
            }
        }
        if (badge_txt && !e->is_dir) {
            wui_tk_label *bg = wui_tk_label_new(row, badge_txt);
            if (bg) {
                wui_tk_widget_set_class(wui_tk_label_widget(bg), badge_cls);
                wui_tk_label_set_align(bg, WUI_TK_LABEL_CENTER);
            }
        }
    }
    git_flag_map_free(&git_map);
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
        wsap_panels_rebuild_for(ide, WSAP_PANEL_SEARCH);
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
                                               &ide->project_search_opts,
                                               WSAP_MAX_SEARCH_HITS,
                                               ps->search_gen);
        free(roots);
    }
    if (ps->search_job) {
        ps->search_running = true;
        wake_panel_async_ticker(ide, ps);
        wsap_panels_rebuild_for(ide, WSAP_PANEL_SEARCH);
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
        if (!wsap_search_project(root, ide->project_search_query, &ide->project_search_opts,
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
    wsap_panels_rebuild_for(ide, WSAP_PANEL_SEARCH);
    /* Rebuilding replaces the focused search input; restore focus so shortcuts keep routing. */
    focus_dock_search_input(ide);
}

static size_t collect_unique_search_files(const wsap_ide *ide,
                                          const panel_extra_state *ps,
                                          const char **out_paths,
                                          size_t *out_counts,
                                          size_t cap)
{
    if (!ide || !out_paths || cap == 0u || ide->project_hit_count == 0u) {
        return 0u;
    }
    enum { HASH_CAP = 4096u, HASH_MASK = HASH_CAP - 1u };
    uint32_t buckets[HASH_CAP];
    memset(buckets, 0, sizeof(buckets)); /* 0 = empty, else group_idx + 1 */

    size_t gcount = 0u;
    const char *last_path = NULL;
    size_t last_group = SIZE_MAX;
    bool last_matched = false;

    for (size_t i = 0u; i < ide->project_hit_count; i++) {
        const char *p = ide->project_hits[i].path;
        if (!p || !p[0]) {
            continue;
        }
        /* Fast path: consecutive hits from the same file skip glob matching and hashing. */
        if (last_path && (p == last_path || strcmp(p, last_path) == 0)) {
            if (last_matched && last_group < gcount && out_counts) {
                out_counts[last_group]++;
            }
            continue;
        }
        last_path = p;
        size_t plen = strlen(p);
        uint64_t h = fnv1a_bytes(p, plen);
        size_t slot = (size_t)h & HASH_MASK;
        size_t found = SIZE_MAX;
        while (buckets[slot] != 0u) {
            size_t g = (size_t)(buckets[slot] - 1u);
            if (strcmp(out_paths[g], p) == 0) {
                found = g;
                break;
            }
            slot = (slot + 1u) & HASH_MASK;
        }
        if (found != SIZE_MAX) {
            last_matched = true;
            last_group = found;
            if (out_counts) {
                out_counts[found]++;
            }
            continue;
        }
        if (!search_hit_matches_globs(ide, ps, p)) {
            last_matched = false;
            last_group = SIZE_MAX;
            continue;
        }
        if (gcount >= cap || gcount >= HASH_CAP / 2u) {
            last_matched = false;
            last_group = SIZE_MAX;
            continue;
        }
        out_paths[gcount] = p;
        if (out_counts) {
            out_counts[gcount] = 1u;
        }
        buckets[slot] = (uint32_t)(gcount + 1u);
        last_matched = true;
        last_group = gcount;
        gcount++;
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
    wsap_panels_rebuild_for((wsap_ide *)ud, WSAP_PANEL_SEARCH);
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
                                                ps->search_replace_query, &ide->project_search_opts,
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
                    wsap_editor_view_notify_change(tab->editor);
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
                                            ps->search_replace_query, &ide->project_search_opts,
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
    wsap_panels_rebuild_for(ide, WSAP_PANEL_SEARCH);
    focus_dock_search_input(ide);
}

typedef struct search_opt_ctx {
    wsap_ide *ide;
    void (*toggle)(wsap_ide *ide, panel_extra_state *ps);
} search_opt_ctx;

static void search_toggle_case(wsap_ide *ide, panel_extra_state *ps)
{
    (void)ps;
    ide->project_search_opts.case_sensitive = !ide->project_search_opts.case_sensitive;
}

static void search_toggle_word(wsap_ide *ide, panel_extra_state *ps)
{
    (void)ps;
    ide->project_search_opts.whole_word = !ide->project_search_opts.whole_word;
}

static void search_toggle_regex(wsap_ide *ide, panel_extra_state *ps)
{
    (void)ps;
    ide->project_search_opts.regex = !ide->project_search_opts.regex;
}

static void search_toggle_ignored(wsap_ide *ide, panel_extra_state *ps)
{
    (void)ps;
    ide->project_search_opts.include_ignored = !ide->project_search_opts.include_ignored;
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
    wsap_panels_rebuild_for(ctx->ide, WSAP_PANEL_SEARCH);
}

static wui_tk_button *add_search_opt_btn(wui_tk_widget *parent, const char *label,
                                         wsap_icon_id icon,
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
    const char *cls = icon != WSAP_ICON_NONE
        ? (active ? "ide-icon-btn active" : "ide-icon-btn")
        : (active ? "ide-btn-accent" : "ide-btn-compact");
    wui_tk_button *b = add_btn(parent, label, cls, search_opt_click_cb, ctx, 0u);
    if (!b) {
        free(ctx);
        return NULL;
    }
    wui_tk_widget *bw = wui_tk_button_widget(b);
    if (icon != WSAP_ICON_NONE) {
        wsap_icon_set_button(ide->icon_cache, b, icon);
    }
    if (tooltip && tooltip[0]) {
        wui_tk_widget_set_tooltip(bw, tooltip);
    }
    wui_tk_widget_set_destroy_observer(bw, free_ud_cb, ctx);
    return b;
}

/* Virtualized custom-painted search results list (O(N) grouping, O(visible) paint). */

typedef struct search_group_entry {
    uint32_t first_hit_idx; /* index into ide->project_hits for canonical file path */
    uint32_t first_ord;     /* start offset into ordered_hits */
    uint32_t hit_count;
} search_group_entry;

typedef struct search_vis_row {
    uint32_t group_idx;
    uint32_t hit_idx; /* UINT32_MAX => group header row */
} search_vis_row;

typedef struct search_results_view {
    wui_tk_widget widget;
    wsap_ide *ide;
    float scroll_remainder;
    const wsap_project_search_hit *hits_ptr;
    size_t hits_count;
    search_group_entry *groups;
    size_t group_count;
    uint32_t *ordered_hits;
    size_t total_hits;
    search_vis_row *rows;
    size_t row_count;
    size_t row_cap;
    size_t hovered_row;
    size_t pressed_row;
    bool pressed;
    bool started_dnd;
    char tooltip_buf[512];
} search_results_view;

static bool search_view_hits_valid(const search_results_view *v)
{
    return v && v->ide && v->ide->project_hits == v->hits_ptr &&
           v->ide->project_hit_count == v->hits_count;
}

static void search_view_rebuild_rows(search_results_view *v)
{
    if (!v || !v->ide) {
        return;
    }
    panel_extra_state *ps = panel_extra_for(v->ide);
    size_t needed = v->group_count;
    for (size_t g = 0u; g < v->group_count; g++) {
        bool collapsed = (ps && g < WSAP_MAX_SEARCH_GROUPS &&
                          ps->search_group_collapsed[g] != 0u);
        if (!collapsed) {
            needed += v->groups[g].hit_count;
        }
    }
    if (needed > v->row_cap) {
        search_vis_row *grown = realloc(v->rows, needed * sizeof(*grown));
        if (!grown) {
            v->row_count = 0u;
            return;
        }
        v->rows = grown;
        v->row_cap = needed;
    }
    size_t n = 0u;
    for (size_t g = 0u; g < v->group_count; g++) {
        v->rows[n++] = (search_vis_row){ (uint32_t)g, UINT32_MAX };
        bool collapsed = (ps && g < WSAP_MAX_SEARCH_GROUPS &&
                          ps->search_group_collapsed[g] != 0u);
        if (!collapsed) {
            uint32_t base = v->groups[g].first_ord;
            uint32_t cnt = v->groups[g].hit_count;
            for (uint32_t k = 0u; k < cnt; k++) {
                v->rows[n++] = (search_vis_row){ (uint32_t)g, v->ordered_hits[base + k] };
            }
        }
    }
    v->row_count = n;
    if (v->hovered_row >= v->row_count) {
        v->hovered_row = SIZE_MAX;
    }
    if (v->pressed_row >= v->row_count) {
        v->pressed_row = SIZE_MAX;
    }
}

static size_t search_view_row_at(const wui_tk_widget *widget, const search_results_view *v,
                                 wui_tk_vec2f pos)
{
    wui_tk_rect2f bounds = wui_tk_custom_bounds(widget);
    if (pos.x < 0.0f || pos.y < 0.0f || pos.x >= bounds.width || pos.y >= bounds.height) {
        return SIZE_MAX;
    }
    wui_tk_insets2f pad = wui_tk_custom_padding(widget);
    wui_tk_vec2f scroll = wui_tk_custom_scroll_offset(widget);
    float rh = panel_row_height(v->ide);
    float cy = pos.y + scroll.y - pad.top;
    if (cy < 0.0f || rh <= 0.0f) {
        return SIZE_MAX;
    }
    size_t idx = (size_t)floorf(cy / rh);
    return idx < v->row_count ? idx : SIZE_MAX;
}

static wui_tk_vec2f search_view_measure(const wui_tk_widget *widget, wui_tk_constraintsf c)
{
    (void)widget;
    (void)c;
    return (wui_tk_vec2f){ 0.0f, 0.0f };
}

static wui_tk_vec2f search_view_content_size(const wui_tk_widget *widget)
{
    const search_results_view *v = WUI_TK_CONTAINER_OF(widget, search_results_view, widget);
    if (!search_view_hits_valid(v) || v->row_count == 0u) {
        return (wui_tk_vec2f){ 0.0f, 0.0f };
    }
    wui_tk_insets2f pad = wui_tk_custom_padding(widget);
    float rh = panel_row_height(v->ide);
    return (wui_tk_vec2f){ 0.0f, pad.top + pad.bottom + (float)v->row_count * rh };
}

static void search_view_paint(const wui_tk_widget *widget, wui_tk_canvas *canvas)
{
    const search_results_view *v = WUI_TK_CONTAINER_OF(widget, search_results_view, widget);
    if (!canvas || !search_view_hits_valid(v)) {
        return;
    }
    wui_tk_rect2f bounds = canvas->bounds;
    if (bounds.width <= 0.0f || bounds.height <= 0.0f) {
        return;
    }
    if (!wui_tk_canvas_push_clip(canvas, bounds)) {
        return;
    }

    const wsap_ide *ide = v->ide;
    const panel_extra_state *ps = ide->panel_state ? &ide->panel_state->extra : NULL;
    const wsap_theme *th = panel_theme(ide);
    float fs = panel_ui_font_size(ide);
    float rh = panel_row_height(ide);
    float text_h = ceilf(fs * 1.3f);
    float text_off_y = (rh - text_h) * 0.5f;
    wui_tk_insets2f pad = wui_tk_custom_padding(widget);
    wui_tk_vec2f scroll = wui_tk_custom_scroll_offset(widget);
    wui_tk_color chev_col = th ? th->fg_muted : wui_tk_rgb(130, 136, 148);
    wui_tk_color fg_col = th ? th->fg : wui_tk_rgb(220, 224, 232);
    wui_tk_color muted_col = th ? th->fg_muted : wui_tk_rgb(140, 148, 160);
    wui_tk_color guide_col = th ? th->border : wui_tk_rgb(60, 66, 78);
    guide_col.a = (th && !th->dark) ? 0x88u : 0x66u;

    float vis_top = scroll.y - pad.top;
    size_t first = vis_top > 0.0f ? (size_t)floorf(vis_top / rh) : 0u;
    float vis_bot = scroll.y + bounds.height - pad.top;
    size_t last = vis_bot > 0.0f ? (size_t)ceilf(vis_bot / rh) : 0u;
    if (last > v->row_count) {
        last = v->row_count;
    }

    for (size_t i = first; i < last; i++) {
        float y = pad.top + (float)i * rh - scroll.y;
        bool is_pressed = (v->pressed && i == v->pressed_row);
        bool is_hover = (i == v->hovered_row);
        if (is_pressed && th) {
            (void)wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ 0.0f, y, bounds.width, rh },
                                     th->active);
        } else if (is_hover && th) {
            (void)wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ 0.0f, y, bounds.width, rh },
                                     th->hover);
        }

        const search_vis_row r = v->rows[i];
        if (r.hit_idx == UINT32_MAX) {
            const search_group_entry *ge = &v->groups[r.group_idx];
            const char *gpath = ide->project_hits[ge->first_hit_idx].path;
            if (!gpath) {
                continue;
            }
            bool collapsed = (ps && r.group_idx < WSAP_MAX_SEARCH_GROUPS &&
                              ps->search_group_collapsed[r.group_idx] != 0u);
            float x = 8.0f;
            panel_draw_icon(canvas, widget, ide,
                            collapsed ? WSAP_ICON_CHEVRON_RIGHT_SMALL : WSAP_ICON_CHEVRON_DOWN_SMALL,
                            chev_col, NULL,
                            (wui_tk_rect2f){ x + 1.0f, y + (rh - 12.0f) * 0.5f, 12.0f, 12.0f });
            x += 16.0f;

            wsap_icon_id fid = WSAP_ICON_FILE;
            wui_tk_color fcol = muted_col;
            wsap_icon_for_file(th, gpath, &fid, &fcol);
            panel_draw_icon(canvas, widget, ide, fid, fcol, gpath,
                            (wui_tk_rect2f){ x, y + (rh - 16.0f) * 0.5f, 16.0f, 16.0f });
            x += 20.0f;

            char cnt_buf[24];
            int cn = snprintf(cnt_buf, sizeof(cnt_buf), "%u", ge->hit_count);
            size_t clen = cn > 0 ? (size_t)cn : 0u;
            float cnt_w = panel_measure_text(widget, cnt_buf, clen,
                                             WUI_TK_FONT_REGULAR, 400u, fs);
            float right_pad = 12.0f;
            float cnt_x = bounds.width - right_pad - cnt_w;
            if (cnt_x > x + 8.0f && clen > 0u) {
                panel_draw_text(canvas,
                                (wui_tk_rect2f){ cnt_x, y + text_off_y, cnt_w + 4.0f, text_h },
                                cnt_buf, clen, WUI_TK_FONT_REGULAR, 400u, fs, muted_col);
            }
            float name_max_w = cnt_x - x - 8.0f;
            if (name_max_w > 4.0f) {
                const char *base = basename_of(gpath);
                size_t blen = strlen(base);
                wui_tk_rect2f clip_r = { x, y, name_max_w, rh };
                if (wui_tk_canvas_push_clip(canvas, clip_r)) {
                    panel_draw_text(canvas,
                                    (wui_tk_rect2f){ x, y + text_off_y, name_max_w, text_h },
                                    base, blen, WUI_TK_FONT_REGULAR, 500u, fs, fg_col);
                    const char *rel = rel_path_from_roots(ide, gpath);
                    if (rel && rel != base && strlen(rel) > blen + 1u) {
                        float bw = panel_measure_text(widget, base, blen,
                                                      WUI_TK_FONT_REGULAR, 500u, fs);
                        float dir_x = x + bw + 6.0f;
                        float dir_w = (x + name_max_w) - dir_x;
                        if (dir_w > 24.0f) {
                            size_t dlen = strlen(rel) - blen;
                            if (dlen > 0u && rel[dlen - 1u] == '/') {
                                dlen--;
                            }
                            if (dlen > 0u) {
                                panel_draw_text(
                                    canvas,
                                    (wui_tk_rect2f){ dir_x, y + text_off_y, dir_w, text_h },
                                    rel, dlen, WUI_TK_FONT_REGULAR, 400u,
                                    fmaxf(9.0f, fs - 1.0f), muted_col);
                            }
                        }
                    }
                    (void)wui_tk_canvas_pop_clip(canvas);
                }
            }
        } else {
            const wsap_project_search_hit *h = &ide->project_hits[r.hit_idx];
            (void)wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ 14.0f, y, 1.0f, rh }, guide_col);

            float x = 26.0f;
            float max_w = bounds.width - x - 12.0f;
            if (max_w > 4.0f) {
                char loc_buf[32];
                int ln = snprintf(loc_buf, sizeof(loc_buf), "%u:%u  ", h->line, h->col);
                size_t llen = ln > 0 ? (size_t)ln : 0u;
                float loc_w = panel_measure_text(widget, loc_buf, llen,
                                                 WUI_TK_FONT_MONO, 400u, fmaxf(9.0f, fs - 1.0f));
                wui_tk_rect2f clip_r = { x, y, max_w, rh };
                if (wui_tk_canvas_push_clip(canvas, clip_r)) {
                    if (llen > 0u) {
                        panel_draw_text(canvas,
                                        (wui_tk_rect2f){ x, y + text_off_y, loc_w + 4.0f, text_h },
                                        loc_buf, llen, WUI_TK_FONT_MONO, 400u,
                                        fmaxf(9.0f, fs - 1.0f), muted_col);
                    }
                    float prev_x = x + loc_w;
                    float prev_w = (x + max_w) - prev_x;
                    if (prev_w > 4.0f && h->preview && h->preview[0]) {
                        const char *p = h->preview;
                        while (*p == ' ' || *p == '\t') {
                            p++;
                        }
                        char line_buf[256];
                        size_t plen = sanitize_single_line(p, line_buf, sizeof(line_buf));
                        if (plen > 0u) {
                            panel_draw_text(
                                canvas,
                                (wui_tk_rect2f){ prev_x, y + text_off_y, prev_w, text_h },
                                line_buf, plen, WUI_TK_FONT_REGULAR, 400u, fs, fg_col);
                        }
                    }
                    (void)wui_tk_canvas_pop_clip(canvas);
                }
            }
        }
    }

    (void)wui_tk_canvas_pop_clip(canvas);
}

static bool search_view_event(wui_tk_widget *widget, const wui_tk_custom_event *event)
{
    search_results_view *v = WUI_TK_CONTAINER_OF(widget, search_results_view, widget);
    if (!event || !event->raw || !search_view_hits_valid(v)) {
        return false;
    }
    wsap_ide *ide = v->ide;
    const wui_tk_ui_event *ev = event->raw;

    if (ev->kind == WUI_TK_EVENT_POINTER) {
        const wui_tk_pointer_event *p = &ev->data.pointer;
        if (p->kind == WUI_TK_POINTER_SCROLL) {
            return panel_virtual_wheel_fallback(widget, event, panel_row_height(ide),
                                                &v->scroll_remainder);
        }
        if (p->kind == WUI_TK_POINTER_MOTION) {
            size_t next = search_view_row_at(widget, v, event->pos);
            if (next != v->hovered_row) {
                v->hovered_row = next;
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            }
            return false;
        }
        if (p->kind == WUI_TK_POINTER_LEAVE) {
            if (v->hovered_row != SIZE_MAX) {
                v->hovered_row = SIZE_MAX;
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            }
            return false;
        }
        if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
            size_t ridx = search_view_row_at(widget, v, event->pos);
            if (ridx == SIZE_MAX) {
                return false;
            }
            const search_vis_row r = v->rows[ridx];
            const char *path = (r.hit_idx == UINT32_MAX)
                ? ide->project_hits[v->groups[r.group_idx].first_hit_idx].path
                : ide->project_hits[r.hit_idx].path;
            v->pressed = true;
            v->pressed_row = ridx;
            v->started_dnd = begin_file_dnd_candidate(
                ide, widget, path, basename_of(path), false, false, p->pos);
            wui_tk_widget_capture_pointer(widget);
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        }
    }

    bool clicked = false;
    if (!finish_dnd_candidate_event(ide, widget, ev, &v->pressed, &v->started_dnd, &clicked)) {
        if (ev->kind == WUI_TK_EVENT_CAPTURE_LOST && v->pressed_row != SIZE_MAX) {
            v->pressed_row = SIZE_MAX;
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
        }
        return false;
    }
    size_t ridx = v->pressed_row;
    v->pressed_row = SIZE_MAX;
    wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);

    if (clicked && ridx < v->row_count && search_view_hits_valid(v) &&
        search_view_row_at(widget, v, event->pos) == ridx) {
        const search_vis_row r = v->rows[ridx];
        if (r.hit_idx == UINT32_MAX) {
            panel_extra_state *ps = panel_extra_for(ide);
            if (ps && r.group_idx < WSAP_MAX_SEARCH_GROUPS) {
                ps->search_group_collapsed[r.group_idx] =
                    ps->search_group_collapsed[r.group_idx] ? 0u : 1u;
                search_view_rebuild_rows(v);
                wui_tk_widget_invalidate_flags(
                    widget,
                    WUI_TK_WIDGET_INVALIDATE_LAYOUT | WUI_TK_WIDGET_INVALIDATE_PAINT);
            }
        } else {
            const wsap_project_search_hit *h = &ide->project_hits[r.hit_idx];
            if (h->path) {
                wsap_ide_open_file(ide, h->path, h->line, h->col);
            }
        }
    }
    return true;
}

static wui_tk_cursor search_view_cursor(const wui_tk_widget *widget, wui_tk_vec2f pos)
{
    const search_results_view *v = WUI_TK_CONTAINER_OF(widget, search_results_view, widget);
    if (!search_view_hits_valid(v)) {
        return WUI_TK_CURSOR_AUTO;
    }
    return search_view_row_at(widget, v, pos) != SIZE_MAX
        ? WUI_TK_CURSOR_HAND : WUI_TK_CURSOR_AUTO;
}

static const char *search_view_tooltip(const wui_tk_widget *widget, wui_tk_vec2f pos)
{
    search_results_view *v = (search_results_view *)WUI_TK_CONTAINER_OF(
        widget, search_results_view, widget);
    if (!search_view_hits_valid(v)) {
        return NULL;
    }
    size_t ridx = search_view_row_at(widget, v, pos);
    if (ridx == SIZE_MAX) {
        return NULL;
    }
    const search_vis_row r = v->rows[ridx];
    if (r.hit_idx == UINT32_MAX) {
        const char *p = v->ide->project_hits[v->groups[r.group_idx].first_hit_idx].path;
        if (!p || !p[0]) {
            return NULL;
        }
        snprintf(v->tooltip_buf, sizeof(v->tooltip_buf), "%s",
                 rel_path_from_roots(v->ide, p));
        return v->tooltip_buf;
    }
    const wsap_project_search_hit *h = &v->ide->project_hits[r.hit_idx];
    if (!h->path || !h->path[0]) {
        return NULL;
    }
    snprintf(v->tooltip_buf, sizeof(v->tooltip_buf), "%s:%u:%u",
             rel_path_from_roots(v->ide, h->path), h->line, h->col);
    return v->tooltip_buf;
}

static void search_view_destroy(wui_tk_widget *widget)
{
    search_results_view *v = WUI_TK_CONTAINER_OF(widget, search_results_view, widget);
    free(v->groups);
    free(v->ordered_hits);
    free(v->rows);
    v->groups = NULL;
    v->ordered_hits = NULL;
    v->rows = NULL;
}

static const wui_tk_widget_ops WSAP_SEARCH_RESULTS_OPS = {
    .name = "wsap_search_results_view",
    .measure = search_view_measure,
    .content_size = search_view_content_size,
    .event = search_view_event,
    .paint = search_view_paint,
    .cursor = search_view_cursor,
    .tooltip = search_view_tooltip,
    .destroy = search_view_destroy,
};

static search_results_view *create_search_results_view(wsap_ide *ide,
                                                       const panel_extra_state *ps,
                                                       size_t *out_group_count,
                                                       size_t *out_visible_hits)
{
    if (out_group_count) *out_group_count = 0u;
    if (out_visible_hits) *out_visible_hits = 0u;
    if (!ide || !ide->project_hits || ide->project_hit_count == 0u) {
        return NULL;
    }
    size_t hcount = ide->project_hit_count;
    uint32_t *hit_group = malloc(hcount * sizeof(*hit_group));
    if (!hit_group) {
        return NULL;
    }

    enum { HASH_CAP = 4096u, HASH_MASK = HASH_CAP - 1u };
    uint32_t buckets[HASH_CAP];
    memset(buckets, 0, sizeof(buckets));

    size_t gcap = 64u;
    search_group_entry *groups = calloc(gcap, sizeof(*groups));
    if (!groups) {
        free(hit_group);
        return NULL;
    }
    size_t gcount = 0u;
    size_t total_vis = 0u;
    const char *last_path = NULL;
    uint32_t last_group = UINT32_MAX;
    bool last_matched = false;

    /* Pass 1: O(N) grouping with per-file glob filtering and last-path fast path. */
    for (size_t i = 0u; i < hcount; i++) {
        const char *p = ide->project_hits[i].path;
        if (!p || !p[0]) {
            hit_group[i] = UINT32_MAX;
            continue;
        }
        if (last_path && (p == last_path || strcmp(p, last_path) == 0)) {
            if (last_matched && last_group < gcount) {
                hit_group[i] = last_group;
                groups[last_group].hit_count++;
                total_vis++;
            } else {
                hit_group[i] = UINT32_MAX;
            }
            continue;
        }
        last_path = p;
        size_t plen = strlen(p);
        uint64_t h = fnv1a_bytes(p, plen);
        size_t slot = (size_t)h & HASH_MASK;
        uint32_t found = UINT32_MAX;
        while (buckets[slot] != 0u) {
            uint32_t g = buckets[slot] - 1u;
            const char *gp = ide->project_hits[groups[g].first_hit_idx].path;
            if (gp && strcmp(gp, p) == 0) {
                found = g;
                break;
            }
            slot = (slot + 1u) & HASH_MASK;
        }
        if (found != UINT32_MAX) {
            last_matched = true;
            last_group = found;
            hit_group[i] = found;
            groups[found].hit_count++;
            total_vis++;
            continue;
        }
        if (!search_hit_matches_globs(ide, ps, p) ||
            gcount >= WSAP_MAX_SEARCH_GROUPS || gcount >= HASH_CAP / 2u) {
            last_matched = false;
            last_group = UINT32_MAX;
            hit_group[i] = UINT32_MAX;
            continue;
        }
        if (gcount == gcap) {
            size_t ncap = gcap * 2u;
            if (ncap > WSAP_MAX_SEARCH_GROUPS) ncap = WSAP_MAX_SEARCH_GROUPS;
            search_group_entry *grown = realloc(groups, ncap * sizeof(*grown));
            if (!grown) {
                last_matched = false;
                last_group = UINT32_MAX;
                hit_group[i] = UINT32_MAX;
                continue;
            }
            groups = grown;
            gcap = ncap;
        }
        uint32_t gidx = (uint32_t)gcount++;
        groups[gidx] = (search_group_entry){
            .first_hit_idx = (uint32_t)i,
            .first_ord = 0u,
            .hit_count = 1u,
        };
        buckets[slot] = gidx + 1u;
        last_matched = true;
        last_group = gidx;
        hit_group[i] = gidx;
        total_vis++;
    }

    if (out_group_count) *out_group_count = gcount;
    if (out_visible_hits) *out_visible_hits = total_vis;
    if (total_vis == 0u || gcount == 0u) {
        free(groups);
        free(hit_group);
        return NULL;
    }

    /* Pass 2: O(N) counting-sort scatter of hit indices into contiguous per-group spans. */
    uint32_t *ordered = malloc(total_vis * sizeof(*ordered));
    uint32_t *cursors = malloc(gcount * sizeof(*cursors));
    search_results_view *v = calloc(1u, sizeof(*v));
    if (!ordered || !cursors || !v) {
        free(ordered);
        free(cursors);
        free(v);
        free(groups);
        free(hit_group);
        return NULL;
    }
    uint32_t off = 0u;
    for (size_t g = 0u; g < gcount; g++) {
        groups[g].first_ord = off;
        cursors[g] = off;
        off += groups[g].hit_count;
    }
    for (size_t i = 0u; i < hcount; i++) {
        uint32_t g = hit_group[i];
        if (g < gcount) {
            ordered[cursors[g]++] = (uint32_t)i;
        }
    }
    free(cursors);
    free(hit_group);

    v->ide = ide;
    v->hits_ptr = ide->project_hits;
    v->hits_count = hcount;
    v->groups = groups;
    v->group_count = gcount;
    v->ordered_hits = ordered;
    v->total_hits = total_vis;
    v->hovered_row = SIZE_MAX;
    v->pressed_row = SIZE_MAX;
    wui_tk_widget_init(&v->widget, &WSAP_SEARCH_RESULTS_OPS, v);
    v->widget.impl.owns_storage = true;
    wui_tk_widget_set_class(&v->widget, "ide-scroll-list");
    search_view_rebuild_rows(v);
    return v;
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
    add_svg_btn(ide, row, "Search", WSAP_ICON_SEARCH, "ide-icon-btn", "Search",
                search_go_cb, ide, 0u);
    if (ps->search_running) {
        add_svg_btn(ide, row, ps->search_cancelling ? "Cancelling Search" : "Cancel Search",
                    WSAP_ICON_CLOSE, "ide-icon-btn", "Cancel Search",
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
    add_search_opt_btn(opts, "Aa", WSAP_ICON_CASE_SENSITIVE,
                       ide->project_search_opts.case_sensitive, "Case Sensitive",
                       search_toggle_case, ide);
    add_search_opt_btn(opts, "W", WSAP_ICON_WHOLE_WORD,
                       ide->project_search_opts.whole_word, "Whole Word",
                       search_toggle_word, ide);
    add_search_opt_btn(opts, ".*", WSAP_ICON_REGEX,
                       ide->project_search_opts.regex, "Regular Expression",
                       search_toggle_regex, ide);
    add_search_opt_btn(opts, "Ignored", WSAP_ICON_NONE,
                       ide->project_search_opts.include_ignored, "Include Ignored Files",
                       search_toggle_ignored, ide);

    wui_tk_widget *view_opts = wui_tk_row_new(parent);
    wui_tk_widget_set_class(view_opts, "ide-dock-header");
    add_search_opt_btn(view_opts, "Filters", WSAP_ICON_FILTER,
                       ide->project_search_show_filters, "Show Include/Exclude Globs",
                       search_toggle_filters, ide);
    add_search_opt_btn(view_opts,
                       ps->search_groups_expanded ? "Collapse All" : "Expand All",
                       ps->search_groups_expanded ? WSAP_ICON_COLLAPSE : WSAP_ICON_EXPAND,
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

    if (ps->search_running) {
        wui_tk_widget *list = wui_tk_column_new(parent);
        wui_tk_widget_set_class(list, "ide-scroll-list");
        assign_left_list(ide, list, WSAP_PANEL_SEARCH);
        wake_panel_async_ticker(ide, ps);
        add_empty_state(list, ps->search_cancelling
            ? "Cancelling search..." : "Searching across project roots...");
        return;
    }

    if (ide->project_hit_count == 0u) {
        wui_tk_widget *list = wui_tk_column_new(parent);
        wui_tk_widget_set_class(list, "ide-scroll-list");
        assign_left_list(ide, list, WSAP_PANEL_SEARCH);
        add_empty_state(list, ps->search_cancelled
            ? "Search cancelled"
            : (ide->project_search_query[0] ? "No matches found" : "Enter a search query"));
        return;
    }

    size_t group_count = 0u;
    size_t visible_hits = 0u;
    search_results_view *view = create_search_results_view(
        ide, ps, &group_count, &visible_hits);
    ps->search_group_count = group_count;
    if (!view || visible_hits == 0u) {
        if (view) {
            wui_tk_widget_destroy(&view->widget);
        }
        wui_tk_widget *list = wui_tk_column_new(parent);
        wui_tk_widget_set_class(list, "ide-scroll-list");
        assign_left_list(ide, list, WSAP_PANEL_SEARCH);
        add_empty_state(list, "No matches match active filters");
        return;
    }

    char summary[128];
    snprintf(summary, sizeof(summary), "%zu result%s in %zu file%s%s",
             visible_hits, visible_hits == 1u ? "" : "s",
             group_count, group_count == 1u ? "" : "s",
             ps->search_truncated ? " (truncated)" : "");
    add_section_title(parent, summary);

    if (!wui_tk_widget_add_child(parent, &view->widget)) {
        wui_tk_widget_destroy(&view->widget);
        return;
    }
    assign_left_list(ide, &view->widget, WSAP_PANEL_SEARCH);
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
    wsap_panels_rebuild_for(ide, WSAP_PANEL_GIT);
    if (ide->dock_git_commit) wui_tk_widget_focus(ide->dock_git_commit);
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
    wsap_panels_rebuild_for(ide, WSAP_PANEL_GIT);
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
            wsap_panels_rebuild_for(ide, WSAP_PANEL_GIT);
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
    wsap_panels_rebuild_for(ide, WSAP_PANEL_GIT);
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
                wsap_panels_rebuild_for(ctx->ide, WSAP_PANEL_GIT);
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
        wsap_editor_view_notify_change(tab->editor);
        wui_tk_widget_invalidate_flags(&tab->editor->widget,
                                       WUI_TK_WIDGET_INVALIDATE_PAINT);
    }
}

static void git_refresh_panel_and_status(wsap_ide *ide)
{
    wsap_ide_refresh_git_for_active(ide);
    wsap_panels_rebuild_for(ide, WSAP_PANEL_GIT);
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
    wsap_panels_rebuild_for(ctx->ide, WSAP_PANEL_GIT);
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
        ide->git_selected = idx;
        wsap_ide_open_git_diff(ide, ctx->rel_path, ctx->staged);
        wsap_panels_rebuild_for(ide, WSAP_PANEL_GIT);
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
    size_t omitted_hunks = 0u;
    while (*p) {
        const char *hdr_end = strchr(p, '\n');
        size_t hdr_len = hdr_end ? (size_t)(hdr_end - p) : strlen(p);
        if (hdr_len >= 3u && p[0] == '@' && p[1] == '@' && p[2] == ' ') {
            if (hidx >= WSAP_MAX_GIT_HUNKS) {
                omitted_hunks++;
                p = hdr_end ? hdr_end + 1 : p + hdr_len;
                continue;
            }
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

    if (omitted_hunks > 0u) {
        char hbuf[96];
        snprintf(hbuf, sizeof(hbuf), "... %zu more hunk%s (click file to view full diff)",
                 omitted_hunks, omitted_hunks == 1u ? "" : "s");
        wui_tk_label *hl = wui_tk_label_new(list, hbuf);
        if (hl) {
            wui_tk_widget_set_class(wui_tk_label_widget(hl), "ide-row ide-row-muted");
        }
    }
    if (hidx == 0u) {
        wui_tk_label *el = wui_tk_label_new(list, "No inline hunks");
        if (el) {
            wui_tk_widget_set_class(wui_tk_label_widget(el), "ide-row ide-row-muted");
        }
    }
    wsap_git_diff_free(&diff);
}

static void git_sec_show_more_cb(wui_tk_button *btn, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide || !btn) {
        return;
    }
    int sec = (int)(uintptr_t)wui_tk_button_widget(btn)->userdata;
    panel_extra_state *ps = panel_extra_for(ide);
    if (!ps || sec < 0 || sec >= 3) {
        return;
    }
    if (ps->git_sec_display_limit[sec] < SIZE_MAX - WSAP_MAX_GIT_SECTION_ROWS) {
        ps->git_sec_display_limit[sec] += WSAP_MAX_GIT_SECTION_ROWS;
    }
    wsap_panels_rebuild_for(ide, WSAP_PANEL_GIT);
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
        wui_tk_button *chev = add_svg_btn(ide,
            row, hunks_label,
            expanded ? WSAP_ICON_CHEVRON_DOWN : WSAP_ICON_CHEVRON_RIGHT,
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
        wsap_icon_set_button(ide->icon_cache, stage_btn, staged ? WSAP_ICON_MINUS : WSAP_ICON_PLUS);
    }
    if (expanded && path[0]) {
        add_git_hunk_preview(ide, list, path, staged, untracked);
    }
}

/* Keep one tab stop in History. The hash survives refreshes and new commits
 * arriving above the selection. Each row owns its copy of the full ID. */
typedef struct {
    wsap_ide *ide;
    char hash[41];
    wui_tk_label *deleted, *added;
    bool has_totals;
} git_commit_ctx;

static void set_commit_totals(wui_tk_widget *row, git_commit_ctx *ctx, wsap_git_shortstat totals)
{
    if (ctx->has_totals || !totals.available || !ctx->deleted || !ctx->added) return;
    ctx->has_totals = true;
    char removed[32], added[32];
    snprintf(removed, sizeof(removed), "-%zu", totals.deletions);
    snprintf(added, sizeof(added), "+%zu", totals.additions);
    wui_tk_label_set_text(ctx->deleted, removed);
    wui_tk_label_set_text(ctx->added, added);
    const char *title = wui_tk_widget_tooltip(row);
    if (title) {
        char tip[1100];
        snprintf(tip, sizeof(tip), "%s\n%s %s", title, removed, added);
        wui_tk_widget_set_tooltip(row, tip);
        wui_tk_widget_set_accessible_name(row, tip);
    }
}

void wsap_panels_git_set_shortstat(wsap_ide *ide, const char *hash, wsap_git_shortstat totals)
{
    if (!ide->dock_git_commit || !ide->dock_git_commit->parent) return;
    wui_tk_widget *list = ide->dock_git_commit->parent;
    for (wui_tk_widget *row = list->first_child; row; row = row->next_sibling) {
        git_commit_ctx *ctx = row->impl.event_userdata;
        if (ctx && !strcmp(hash, ctx->hash)) {
            set_commit_totals(row, ctx, totals);
            return;
        }
    }
}

static const char *git_row_hash(const wui_tk_widget *row)
{
    /* The box owns widget->userdata. The row's event context carries its ID. */
    const git_commit_ctx *ctx = row->impl.event_userdata;
    return ctx->hash;
}

static void select_git_commit(wsap_ide *ide, wui_tk_widget *row)
{
    if (!row || row == ide->dock_git_commit) return;
    if (ide->dock_git_commit) {
        wui_tk_widget_set_class(ide->dock_git_commit, "ide-git-commit");
        wui_tk_widget_set_focusable(ide->dock_git_commit, false);
    }
    ide->dock_git_commit = row;
    copy_str(ide->git_history_selected, sizeof(ide->git_history_selected), git_row_hash(row));
    wui_tk_widget_set_class(row, "ide-git-commit active");
    wui_tk_widget_set_focusable(row, true);
}

void wsap_panels_git_reveal_commit(wsap_ide *ide, const char *hash)
{
    if (!ide || !hash || !*hash || !strcmp(hash, ide->git_history_selected)) return;
    if (!ide->dock_git_commit) {
        copy_str(ide->git_history_selected, sizeof(ide->git_history_selected), hash);
        return;
    }
    wui_tk_widget *list = ide->dock_git_commit->parent;
    for (wui_tk_widget *row = list->first_child; row; row = row->next_sibling) {
        if (!strcmp(hash, git_row_hash(row))) {
            select_git_commit(ide, row);
            wui_tk_widget_scroll_into_view(row);
            return;
        }
    }
}

bool wsap_panels_git_history_action(wsap_ide *ide, wsap_action_id action)
{
    wui_tk_widget *row = ide ? ide->dock_git_commit : NULL;
    if (!row || !wui_tk_widget_has_focus(row)) return false;
    switch (action) {
    case WSAP_ACT_MENU_SELECT_FIRST:
    case WSAP_ACT_GIT_PANEL_FIRST_ENTRY: row = row->parent->first_child; break;
    case WSAP_ACT_MENU_SELECT_LAST:
    case WSAP_ACT_GIT_PANEL_LAST_ENTRY: row = row->parent->last_child; break;
    case WSAP_ACT_MENU_SELECT_NEXT:
    case WSAP_ACT_GIT_PANEL_NEXT_ENTRY: row = row->next_sibling; break;
    case WSAP_ACT_MENU_SELECT_PREVIOUS:
    case WSAP_ACT_GIT_PANEL_PREVIOUS_ENTRY: row = row->prev_sibling; break;
    case WSAP_ACT_MENU_CONFIRM:
        wsap_ide_open_commit(ide, ide->git_history_selected);
        return true;
    default: return false;
    }
    if (row) {
        select_git_commit(ide, row);
        wui_tk_widget_focus(row);
    }
    return true;
}

static bool git_commit_event(wui_tk_widget *row, const wui_tk_ui_event *ev, void *ud)
{
    git_commit_ctx *ctx = ud;
    wsap_ide *ide = ctx->ide;
    if (ev->kind == WUI_TK_EVENT_FOCUS_IN) {
        ide->focus_part = WSAP_FOCUS_GIT_PANEL;
    } else if (ev->kind == WUI_TK_EVENT_KEY && ev->data.key.pressed) {
        wsap_action_id action;
        switch (ev->data.key.key) {
        case WUI_TK_UI_KEY_UP: action = WSAP_ACT_GIT_PANEL_PREVIOUS_ENTRY; break;
        case WUI_TK_UI_KEY_DOWN: action = WSAP_ACT_GIT_PANEL_NEXT_ENTRY; break;
        case WUI_TK_UI_KEY_HOME: action = WSAP_ACT_GIT_PANEL_FIRST_ENTRY; break;
        case WUI_TK_UI_KEY_END: action = WSAP_ACT_GIT_PANEL_LAST_ENTRY; break;
        case WUI_TK_UI_KEY_ENTER:
        case WUI_TK_UI_KEY_KP_ENTER: action = WSAP_ACT_MENU_CONFIRM; break;
        default: return false;
        }
        return wsap_panels_git_history_action(ide, action);
    } else if (ev->kind == WUI_TK_EVENT_POINTER) {
        const wui_tk_pointer_event *p = &ev->data.pointer;
        if (p->button != WUI_TK_POINTER_BUTTON_PRIMARY) return false;
        if (p->kind == WUI_TK_POINTER_PRESS) {
            select_git_commit(ide, row);
            wui_tk_widget_focus(row);
            wui_tk_widget_capture_pointer(row);
            return true;
        }
        if (p->kind == WUI_TK_POINTER_RELEASE && wui_tk_widget_is_captured(row)) {
            wui_tk_widget_release_pointer(row);
            if (wui_tk_rect2i_contains(row->bounds, p->pos))
                wsap_ide_open_commit(ide, ctx->hash);
            return true;
        }
    }
    return false;
}

static wui_tk_label *git_commit_label(wui_tk_widget *parent, const char *text, const char *cls)
{
    wui_tk_label *label = wui_tk_label_new(parent, text);
    if (!label) return NULL;
    wui_tk_label_set_wrap(label, WUI_TK_LABEL_ELLIPSIS);
    wui_tk_widget_set_class(wui_tk_label_widget(label), cls);
    wui_tk_widget_set_pointer_transparent(wui_tk_label_widget(label), true);
    return label;
}

static wui_tk_widget *add_git_commit_row(wsap_ide *ide, wui_tk_widget *list,
                                         const wsap_git_commit_info *commit)
{
    git_commit_ctx *ctx = calloc(1, sizeof(*ctx));
    if (!ctx) return NULL;
    ctx->ide = ide;
    copy_str(ctx->hash, sizeof(ctx->hash), commit->hash);
    wui_tk_widget *row = wui_tk_column_new(list);
    if (!row) {
        free(ctx);
        return NULL;
    }
    wui_tk_widget_set_destroy_observer(row, free_ud_cb, ctx);
    wui_tk_widget_set_event_handler(row, git_commit_event, ctx);
    wui_tk_widget_set_class(row, "ide-git-commit");
    const char *subject = commit->summary && *commit->summary ? commit->summary : "(no message)";
    const char *author = commit->author ? commit->author : "";
    char date[24] = "";
    struct tm tm;
    time_t when = (time_t)commit->timestamp;
    if (localtime_r(&when, &tm)) strftime(date, sizeof(date), "%Y-%m-%d", &tm);
    char tip[1024];
    snprintf(tip, sizeof(tip), "%s  ·  %s  ·  %s\n%s", commit->short_hash, author, date, subject);
    wui_tk_widget_set_tooltip(row, tip);
    wui_tk_widget_set_accessible_name(row, tip);
    wui_tk_widget *title = wui_tk_row_new(row);
    if (title) {
        wui_tk_widget_set_class(title, "ide-git-title");
        wui_tk_widget_set_pointer_transparent(title, true);
        git_commit_label(title, subject, "ide-git-subject");
        ctx->deleted = git_commit_label(title, "", "ide-git-deletions");
        ctx->added = git_commit_label(title, "", "ide-git-additions");
        set_commit_totals(row, ctx, commit->shortstat);
    }
    wui_tk_widget *meta = wui_tk_row_new(row);
    if (meta) {
        wui_tk_widget_set_class(meta, "ide-git-meta");
        wui_tk_widget_set_pointer_transparent(meta, true);
        git_commit_label(meta, commit->short_hash, "ide-git-hash");
        git_commit_label(meta, author, "ide-git-author");
        git_commit_label(meta, date, "ide-git-date");
    }
    return row;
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
    add_btn(tabs, "Changes", ide->git_tab == 0 ? "ide-dock-tab ide-git-tab active" : "ide-dock-tab",
            git_tab_cb, ide, 0u);
    add_btn(tabs, "History", ide->git_tab == 1 ? "ide-dock-tab ide-git-tab active" : "ide-dock-tab",
            git_tab_cb, ide, 1u);

    wui_tk_widget *tsp = wui_tk_row_new(tabs);
    if (tsp) {
        wui_tk_widget_set_class(tsp, "ide-spacer");
    }
    if (ide->git_tab == 1) {
        add_panel_action_btn(tabs, "Open Commit Graph", WSAP_ICON_OPEN_IN_TAB, "ide-icon-btn",
                             "Open Commit Graph in Tab", wsap_ide_open_git_graph, ide);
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
                                     collapsed ? WSAP_ICON_CHEVRON_RIGHT_SMALL : WSAP_ICON_CHEVRON_DOWN_SMALL,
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
            size_t sec_limit = ps->git_sec_display_limit[sec];
            if (sec_limit == 0u) {
                sec_limit = WSAP_MAX_GIT_SECTION_ROWS;
            }
            size_t shown_in_sec = 0u;
            size_t hidden_in_sec = 0u;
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
                    if (shown_in_sec < sec_limit || i == ide->git_selected) {
                        add_git_status_row(ide, list, wd, &entries[i], i,
                                           sec == 0, sec == 2);
                        shown_in_sec++;
                    } else {
                        hidden_in_sec++;
                    }
                }
            }
            if (hidden_in_sec > 0u) {
                char mbuf[80];
                snprintf(mbuf, sizeof(mbuf), "Show More (%zu remaining)", hidden_in_sec);
                add_btn(list, mbuf, "ide-row ide-row-muted",
                        git_sec_show_more_cb, ide, (uintptr_t)sec);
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
        wui_tk_widget *selected = NULL;
        wsap_history_request(ide, commits, count);
        for (size_t i = 0u; i < count; i++) {
            wui_tk_widget *row = add_git_commit_row(ide, list, &commits[i]);
            if (row && !strcmp(commits[i].hash, ide->git_history_selected)) selected = row;
        }
        select_git_commit(ide, selected ? selected : list->first_child);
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
    wsap_panels_rebuild_for(ide, WSAP_PANEL_GIT);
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
    if (strlen(p) < cap) copy_str(dst, cap, p);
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
    wsap_panels_rebuild_for(ide, WSAP_PANEL_OUTLINE);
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
    wsap_panels_rebuild_for(ctx->ide, WSAP_PANEL_OUTLINE);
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
        wsap_panels_rebuild_for(ide, WSAP_PANEL_OUTLINE);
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
    wsap_panels_rebuild_for(ide, WSAP_PANEL_OUTLINE);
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
                wui_tk_button *chev = add_svg_btn(ide,
                    row, chev_label,
                    collapsed ? WSAP_ICON_CHEVRON_RIGHT : WSAP_ICON_CHEVRON_DOWN,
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
    wsap_panels_rebuild_for(ide, WSAP_PANEL_OUTLINE);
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
    wsap_panels_rebuild_for(ide, WSAP_PANEL_DIAGNOSTICS);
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
        wsap_panels_rebuild_for(ide, WSAP_PANEL_CALL_HIERARCHY);
        return;
    }
    size_t n = resp->call_count < WSAP_CALL_EDGES_MAX ? resp->call_count : WSAP_CALL_EDGES_MAX;
    for (size_t i = 0u; i < n; i++) {
        const wsap_lsp_call_hierarchy_call *c = &resp->calls[i];
        call_hier_item *dst = &ps->ch_edges[ps->ch_edge_count++];
        memset(dst, 0, sizeof(*dst));
        copy_str(dst->name, sizeof(dst->name), c->item.name ? c->item.name : "(unknown)");
        copy_str(dst->detail, sizeof(dst->detail), c->item.detail ? c->item.detail : "");
        copy_lsp_uri_path(dst->path, sizeof(dst->path), c->item.uri);
        /* Both directions report fromRanges in the caller. For outgoing
         * edges the displayed path is the callee's, so jump to its symbol. */
        wsap_lsp_position pos = resp->kind == WSAP_LSP_REQ_CALL_HIERARCHY_INCOMING &&
                                c->from_range_count > 0u
            ? c->from_ranges[0].start
            : c->item.selection_range.start;
        dst->line_0 = pos.line;
        dst->col_utf16_0 = pos.character;
    }
    wsap_panels_rebuild_for(ide, WSAP_PANEL_CALL_HIERARCHY);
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
        wsap_panels_rebuild_for(ide, WSAP_PANEL_CALL_HIERARCHY);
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
    wsap_panels_rebuild_for(ide, WSAP_PANEL_CALL_HIERARCHY);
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
        wsap_panels_rebuild_for(ide, WSAP_PANEL_CALL_HIERARCHY);
        return;
    }
    if (resp->call_item_count == 0u) {
        ps->ch_loading = false;
        ps->ch_queried = true;
        wsap_panels_rebuild_for(ide, WSAP_PANEL_CALL_HIERARCHY);
        return;
    }
    size_t max_n = resp->call_item_count < WSAP_CALL_ITEMS_MAX
        ? resp->call_item_count : WSAP_CALL_ITEMS_MAX;
    for (size_t i = 0u; i < max_n; i++) {
        const wsap_lsp_call_hierarchy_item *it = &resp->call_items[i];
        if (!it->raw_json || strlen(it->raw_json) >= WSAP_CALL_RAW_MAX) {
            continue;
        }
        call_hier_root_item *root = &ps->ch_roots[ps->ch_root_count++];
        call_hier_item *dst = &root->item;
        memset(dst, 0, sizeof(*dst));
        copy_str(dst->name, sizeof(dst->name), it->name ? it->name : "(symbol)");
        copy_str(dst->detail, sizeof(dst->detail), it->detail ? it->detail : "");
        copy_lsp_uri_path(dst->path, sizeof(dst->path), it->uri);
        copy_str(root->raw_json, sizeof(root->raw_json), it->raw_json);
        dst->line_0 = it->selection_range.start.line;
        dst->col_utf16_0 = it->selection_range.start.character;
    }
    if (ps->ch_root_count == 0u) {
        ps->ch_loading = false;
        ps->ch_queried = true;
        copy_str(ps->ch_error, sizeof(ps->ch_error), "Call hierarchy item payload too large");
        wsap_panels_rebuild_for(ide, WSAP_PANEL_CALL_HIERARCHY);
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
        wsap_panels_rebuild_for(ide, WSAP_PANEL_CALL_HIERARCHY);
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
    bool hovering;
    uint32_t line_0;
    uint32_t col_utf16_0;
    bool pressed;
    bool started_dnd;
    char title[];
} call_hier_row_ctx;

static void call_hier_row_free(wui_tk_widget *widget, void *ud)
{
    call_hier_row_ctx *ctx = ud;
    if (!ctx) {
        return;
    }
    wsap_call_preview_cancel(ctx->ide, widget);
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
        if (p->kind == WUI_TK_POINTER_MOTION && !ctx->pressed && !ctx->hovering) {
            ctx->hovering = true;
            wui_tk_widget_set_tooltip(widget, ctx->title);
            wsap_call_preview_start(ide, widget, ctx->path, ctx->line_0);
        } else if (p->kind == WUI_TK_POINTER_LEAVE || p->kind == WUI_TK_POINTER_PRESS) {
            ctx->hovering = false;
            wsap_call_preview_cancel(ide, widget);
        }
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

static void add_call_row(wsap_ide *ide, wui_tk_widget *list, const call_hier_item *item,
                         size_t idx, bool root, bool active)
{
    wui_tk_widget *row = wui_tk_row_new(list);
    if (!row) return;
    wui_tk_widget_set_class(row, active ? "ide-tree-row ide-call-row active" : "ide-tree-row ide-call-row");
    char loc[WSAP_CALL_PATH_MAX + 32] = "";
    if (item->path[0]) {
        snprintf(loc, sizeof(loc), "%s:%u:%u", item->path,
                 item->line_0 + 1u, item->col_utf16_0 + 1u);
    }
    char title[sizeof(loc) + sizeof(item->name) + sizeof(item->detail) + 8];
    bool detail = item->detail[0] && strcmp(item->detail, item->name);
    snprintf(title, sizeof(title), "%s%s%s%s%s", item->name,
             detail ? "  ·  " : "", detail ? item->detail : "", loc[0] ? "\n" : "", loc);
    wui_tk_widget_set_tooltip(row, title);
    size_t len = strlen(title) + 1;
    call_hier_row_ctx *ctx = calloc(1u, sizeof(*ctx) + len);
    if (ctx) {
        ctx->ide = ide;
        ctx->idx = idx;
        ctx->is_root = root;
        ctx->path = strdup(item->path);
        memcpy(ctx->title, title, len);
        ctx->line_0 = item->line_0;
        ctx->col_utf16_0 = item->col_utf16_0;
        wui_tk_widget_set_event_handler(row, call_hier_row_event_cb, ctx);
        wui_tk_widget_set_destroy_observer(row, call_hier_row_free, ctx);
    }
    if (!root) {
        wui_tk_widget *indent = wui_tk_row_new(row);
        if (indent) wui_tk_widget_set_class(indent, "ide-tree-guide");
    }
    wsap_icon_add_file(ide->icon_cache, ide->theme, row, item->path, 14u, "ide-row-icon");
    wui_tk_label *name = wui_tk_label_new(row, item->name);
    if (name) {
        wui_tk_widget_set_class(wui_tk_label_widget(name), root ? "ide-tree-dir" : "ide-tree-label");
        wui_tk_label_set_wrap(name, WUI_TK_LABEL_ELLIPSIS);
    }
    if (loc[0]) {
        wui_tk_label *location = wui_tk_label_new(row, basename_of(loc));
        if (location) {
            wui_tk_widget_set_class(wui_tk_label_widget(location), "ide-call-location");
            wui_tk_label_set_wrap(location, WUI_TK_LABEL_ELLIPSIS);
        }
    }
    for (wui_tk_widget *child = row->first_child; child; child = child->next_sibling)
        wui_tk_widget_set_pointer_transparent(child, true);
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

static void diag_show_more_cb(wui_tk_button *btn, void *ud)
{
    (void)btn;
    wsap_ide *ide = ud;
    panel_extra_state *ps = panel_extra_for(ide);
    if (!ps) {
        return;
    }
    if (ps->diag_display_limit < SIZE_MAX - WSAP_MAX_DIAG_CARDS) {
        ps->diag_display_limit += WSAP_MAX_DIAG_CARDS;
    }
    wsap_panels_rebuild_for(ide, WSAP_PANEL_DIAGNOSTICS);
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
    panel_extra_state *ps = panel_extra_for(ide);
    const char *cur_path = (ev && ev->doc) ? editor_document_path(ev->doc) : NULL;
    size_t limit = WSAP_MAX_DIAG_CARDS;
    if (ps) {
        const char *cmp = cur_path ? cur_path : "";
        if (strcmp(ps->diag_limit_path, cmp) != 0) {
            copy_str(ps->diag_limit_path, sizeof(ps->diag_limit_path), cmp);
            ps->diag_display_limit = WSAP_MAX_DIAG_CARDS;
        }
        if (ps->diag_display_limit > 0u) {
            limit = ps->diag_display_limit;
        }
    }
    size_t show_count = count < limit ? count : limit;
    const struct editor_text *text = editor_document_text(ev->doc);
    for (size_t i = 0u; i < show_count; i++) {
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
    if (count > show_count) {
        char mbuf[96];
        snprintf(mbuf, sizeof(mbuf), "Show More (%zu of %zu shown)", show_count, count);
        add_btn(list, mbuf, "ide-row ide-row-muted", diag_show_more_cb, ide, 0u);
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
        add_call_row(ide, list, &ps->ch_roots[i].item, i, true, i == ps->ch_root_idx);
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
        add_call_row(ide, list, &ps->ch_edges[i], i, false, false);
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
                begin_panel_drag(ide, widget, &payload, p->pos);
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

        add_svg_btn(ide, chip, "Close Terminal", WSAP_ICON_CLOSE,
                    "ide-term-tab-close", "Close Terminal",
                    dock_term_tab_close_click, ide, (uintptr_t)i);
    }

    add_svg_btn(ide, strip, "New Terminal", WSAP_ICON_PLUS, "ide-icon-btn",
                "New Terminal", new_dock_term_cb, ide, 0u);
}

/* Virtualized custom-painted Problems list (single string pool, O(visible) paint). */

typedef struct problem_row_item {
    uint32_t path_off;         /* offset in pool, UINT32_MAX when none */
    uint32_t display_path_off; /* offset in pool */
    uint32_t msg_off;          /* offset in pool */
    uint32_t line;
    uint32_t col;
    uint8_t severity;
} problem_row_item;

typedef struct problems_list_view {
    wui_tk_widget widget;
    wsap_ide *ide;
    float scroll_remainder;
    problem_row_item *items;
    size_t count;
    char *pool;
    size_t pool_len;
    size_t pool_cap;
    size_t hovered_row;
    size_t pressed_row;
    bool pressed;
    bool started_dnd;
    char tooltip_buf[512];
} problems_list_view;

static uint32_t problems_pool_push(problems_list_view *v, const char *s)
{
    if (!v || !s) {
        return UINT32_MAX;
    }
    size_t slen = strlen(s);
    size_t need = v->pool_len + slen + 1u;
    if (need > UINT32_MAX) {
        return UINT32_MAX;
    }
    if (need > v->pool_cap) {
        size_t ncap = v->pool_cap ? v->pool_cap * 2u : 1024u;
        while (ncap < need) {
            if (ncap > SIZE_MAX / 2u) {
                return UINT32_MAX;
            }
            ncap *= 2u;
        }
        char *grown = realloc(v->pool, ncap);
        if (!grown) {
            return UINT32_MAX;
        }
        v->pool = grown;
        v->pool_cap = ncap;
    }
    uint32_t off = (uint32_t)v->pool_len;
    memcpy(v->pool + v->pool_len, s, slen + 1u);
    v->pool_len += slen + 1u;
    return off;
}

static size_t problems_view_row_at(const wui_tk_widget *widget, const problems_list_view *v,
                                   wui_tk_vec2f pos)
{
    wui_tk_rect2f bounds = wui_tk_custom_bounds(widget);
    if (pos.x < 0.0f || pos.y < 0.0f || pos.x >= bounds.width || pos.y >= bounds.height) {
        return SIZE_MAX;
    }
    wui_tk_insets2f pad = wui_tk_custom_padding(widget);
    wui_tk_vec2f scroll = wui_tk_custom_scroll_offset(widget);
    float rh = panel_row_height(v->ide);
    float cy = pos.y + scroll.y - pad.top;
    if (cy < 0.0f || rh <= 0.0f) {
        return SIZE_MAX;
    }
    size_t idx = (size_t)floorf(cy / rh);
    return idx < v->count ? idx : SIZE_MAX;
}

static wui_tk_vec2f problems_view_measure(const wui_tk_widget *widget, wui_tk_constraintsf c)
{
    (void)widget;
    (void)c;
    return (wui_tk_vec2f){ 0.0f, 0.0f };
}

static wui_tk_vec2f problems_view_content_size(const wui_tk_widget *widget)
{
    const problems_list_view *v = WUI_TK_CONTAINER_OF(widget, problems_list_view, widget);
    if (!v || v->count == 0u) {
        return (wui_tk_vec2f){ 0.0f, 0.0f };
    }
    wui_tk_insets2f pad = wui_tk_custom_padding(widget);
    float rh = panel_row_height(v->ide);
    return (wui_tk_vec2f){ 0.0f, pad.top + pad.bottom + (float)v->count * rh };
}

static void problems_view_paint(const wui_tk_widget *widget, wui_tk_canvas *canvas)
{
    const problems_list_view *v = WUI_TK_CONTAINER_OF(widget, problems_list_view, widget);
    if (!canvas || !v || !v->ide) {
        return;
    }
    wui_tk_rect2f bounds = canvas->bounds;
    if (bounds.width <= 0.0f || bounds.height <= 0.0f) {
        return;
    }
    if (!wui_tk_canvas_push_clip(canvas, bounds)) {
        return;
    }

    const wsap_ide *ide = v->ide;
    const wsap_theme *th = panel_theme(ide);
    float fs = panel_ui_font_size(ide);
    float rh = panel_row_height(ide);
    float text_h = ceilf(fs * 1.3f);
    float text_off_y = (rh - text_h) * 0.5f;
    wui_tk_insets2f pad = wui_tk_custom_padding(widget);
    wui_tk_vec2f scroll = wui_tk_custom_scroll_offset(widget);
    wui_tk_color fg_col = th ? th->fg : wui_tk_rgb(220, 224, 232);
    wui_tk_color muted_col = th ? th->fg_muted : wui_tk_rgb(140, 148, 160);

    float vis_top = scroll.y - pad.top;
    size_t first = vis_top > 0.0f ? (size_t)floorf(vis_top / rh) : 0u;
    float vis_bot = scroll.y + bounds.height - pad.top;
    size_t last = vis_bot > 0.0f ? (size_t)ceilf(vis_bot / rh) : 0u;
    if (last > v->count) {
        last = v->count;
    }

    for (size_t i = first; i < last; i++) {
        float y = pad.top + (float)i * rh - scroll.y;
        bool is_pressed = (v->pressed && i == v->pressed_row);
        bool is_hover = (i == v->hovered_row);
        if (is_pressed && th) {
            (void)wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ 0.0f, y, bounds.width, rh },
                                     th->active);
        } else if (is_hover && th) {
            (void)wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ 0.0f, y, bounds.width, rh },
                                     th->hover);
        }

        const problem_row_item *it = &v->items[i];
        const char *fpath = (it->path_off != UINT32_MAX && v->pool) ? v->pool + it->path_off : NULL;
        const char *dpath = (it->display_path_off != UINT32_MAX && v->pool)
            ? v->pool + it->display_path_off : "Untitled";
        const char *msg = (it->msg_off != UINT32_MAX && v->pool) ? v->pool + it->msg_off : "";

        float x = 10.0f;
        const char *icon_name = (fpath && fpath[0]) ? fpath : dpath;
        wsap_icon_id fid = WSAP_ICON_FILE;
        wui_tk_color fcol = muted_col;
        wsap_icon_for_file(th, icon_name, &fid, &fcol);
        panel_draw_icon(canvas, widget, ide, fid, fcol, icon_name,
                        (wui_tk_rect2f){ x, y + (rh - 16.0f) * 0.5f, 16.0f, 16.0f });
        x += 22.0f;

        const char *sev_txt = diag_sev_label((enum editor_severity)it->severity);
        wui_tk_color sev_col = muted_col;
        if (th) {
            sev_col = it->severity == EDITOR_SEVERITY_ERROR ? th->error
                    : it->severity == EDITOR_SEVERITY_WARNING ? th->git_modified
                    : it->severity == EDITOR_SEVERITY_INFO ? th->accent
                    : th->hint;
        }
        size_t slen = strlen(sev_txt);
        float sev_w = panel_measure_text(widget, sev_txt, slen,
                                         WUI_TK_FONT_BOLD, 600u, fmaxf(9.0f, fs - 1.0f));
        panel_draw_text(canvas, (wui_tk_rect2f){ x, y + text_off_y, sev_w + 4.0f, text_h },
                        sev_txt, slen, WUI_TK_FONT_BOLD, 600u, fmaxf(9.0f, fs - 1.0f), sev_col);
        x += sev_w + 8.0f;

        float avail_w = bounds.width - x - 12.0f;
        if (avail_w > 4.0f && wui_tk_canvas_push_clip(canvas, (wui_tk_rect2f){ x, y, avail_w, rh })) {
            char loc[320];
            int ln = snprintf(loc, sizeof(loc), "%s:%u:%u", dpath, it->line, it->col);
            size_t llen = ln > 0 ? (size_t)ln : 0u;
            float loc_w = panel_measure_text(widget, loc, llen, WUI_TK_FONT_REGULAR, 400u, fs);
            if (llen > 0u) {
                panel_draw_text(canvas, (wui_tk_rect2f){ x, y + text_off_y, loc_w + 4.0f, text_h },
                                loc, llen, WUI_TK_FONT_REGULAR, 400u, fs, muted_col);
            }
            float msg_x = x + loc_w + 10.0f;
            float msg_w = (x + avail_w) - msg_x;
            if (msg_w > 4.0f && msg[0]) {
                char line_buf[320];
                size_t mlen = sanitize_single_line(msg, line_buf, sizeof(line_buf));
                if (mlen > 0u) {
                    panel_draw_text(canvas, (wui_tk_rect2f){ msg_x, y + text_off_y, msg_w, text_h },
                                    line_buf, mlen, WUI_TK_FONT_REGULAR, 400u, fs, fg_col);
                }
            }
            (void)wui_tk_canvas_pop_clip(canvas);
        }
    }

    (void)wui_tk_canvas_pop_clip(canvas);
}

static bool problems_view_event(wui_tk_widget *widget, const wui_tk_custom_event *event)
{
    problems_list_view *v = WUI_TK_CONTAINER_OF(widget, problems_list_view, widget);
    if (!event || !event->raw || !v || !v->ide) {
        return false;
    }
    wsap_ide *ide = v->ide;
    const wui_tk_ui_event *ev = event->raw;

    if (ev->kind == WUI_TK_EVENT_POINTER) {
        const wui_tk_pointer_event *p = &ev->data.pointer;
        if (p->kind == WUI_TK_POINTER_SCROLL) {
            return panel_virtual_wheel_fallback(widget, event, panel_row_height(ide),
                                                &v->scroll_remainder);
        }
        if (p->kind == WUI_TK_POINTER_MOTION) {
            size_t next = problems_view_row_at(widget, v, event->pos);
            if (next != v->hovered_row) {
                v->hovered_row = next;
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            }
            return false;
        }
        if (p->kind == WUI_TK_POINTER_LEAVE) {
            if (v->hovered_row != SIZE_MAX) {
                v->hovered_row = SIZE_MAX;
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            }
            return false;
        }
        if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
            size_t ridx = problems_view_row_at(widget, v, event->pos);
            if (ridx == SIZE_MAX) {
                return false;
            }
            const problem_row_item *it = &v->items[ridx];
            const char *fpath = (it->path_off != UINT32_MAX && v->pool) ? v->pool + it->path_off : NULL;
            v->pressed = true;
            v->pressed_row = ridx;
            v->started_dnd = (fpath && fpath[0]) && begin_file_dnd_candidate(
                ide, widget, fpath, basename_of(fpath), false, false, p->pos);
            wui_tk_widget_capture_pointer(widget);
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        }
    }

    bool clicked = false;
    if (!finish_dnd_candidate_event(ide, widget, ev, &v->pressed, &v->started_dnd, &clicked)) {
        if (ev->kind == WUI_TK_EVENT_CAPTURE_LOST && v->pressed_row != SIZE_MAX) {
            v->pressed_row = SIZE_MAX;
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
        }
        return false;
    }
    size_t ridx = v->pressed_row;
    v->pressed_row = SIZE_MAX;
    wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);

    if (clicked && ridx < v->count && problems_view_row_at(widget, v, event->pos) == ridx) {
        const problem_row_item *it = &v->items[ridx];
        const char *fpath = (it->path_off != UINT32_MAX && v->pool) ? v->pool + it->path_off : NULL;
        if (fpath && fpath[0]) {
            wsap_ide_open_file(ide, fpath, it->line, it->col);
        }
    }
    return true;
}

static wui_tk_cursor problems_view_cursor(const wui_tk_widget *widget, wui_tk_vec2f pos)
{
    const problems_list_view *v = WUI_TK_CONTAINER_OF(widget, problems_list_view, widget);
    return problems_view_row_at(widget, v, pos) != SIZE_MAX
        ? WUI_TK_CURSOR_HAND : WUI_TK_CURSOR_AUTO;
}

static const char *problems_view_tooltip(const wui_tk_widget *widget, wui_tk_vec2f pos)
{
    problems_list_view *v = (problems_list_view *)WUI_TK_CONTAINER_OF(
        widget, problems_list_view, widget);
    size_t ridx = problems_view_row_at(widget, v, pos);
    if (ridx == SIZE_MAX) {
        return NULL;
    }
    const problem_row_item *it = &v->items[ridx];
    const char *dpath = (it->display_path_off != UINT32_MAX && v->pool)
        ? v->pool + it->display_path_off : "Untitled";
    const char *msg = (it->msg_off != UINT32_MAX && v->pool) ? v->pool + it->msg_off : "";
    snprintf(v->tooltip_buf, sizeof(v->tooltip_buf), "%s:%u:%u — %.320s",
             dpath, it->line, it->col, msg);
    return v->tooltip_buf;
}

static void problems_view_destroy(wui_tk_widget *widget)
{
    problems_list_view *v = WUI_TK_CONTAINER_OF(widget, problems_list_view, widget);
    free(v->items);
    free(v->pool);
    v->items = NULL;
    v->pool = NULL;
}

static const wui_tk_widget_ops WSAP_PROBLEMS_LIST_OPS = {
    .name = "wsap_problems_list_view",
    .measure = problems_view_measure,
    .content_size = problems_view_content_size,
    .event = problems_view_event,
    .paint = problems_view_paint,
    .cursor = problems_view_cursor,
    .tooltip = problems_view_tooltip,
    .destroy = problems_view_destroy,
};

static void build_bottom_problems(wsap_ide *ide, wui_tk_widget *parent)
{
    size_t err_n = 0u, wrn_n = 0u, other_n = 0u;
    count_all_diagnostics(ide, &err_n, &wrn_n, &other_n);
    size_t total = err_n + wrn_n + other_n;
    if (total == 0u) {
        wui_tk_widget *list = wui_tk_column_new(parent);
        if (!list) {
            return;
        }
        wui_tk_widget_set_class(list, "ide-scroll-list");
        add_empty_state(list, "No problems detected in open files");
        return;
    }

    problems_list_view *v = calloc(1u, sizeof(*v));
    if (!v) {
        return;
    }
    v->items = malloc(total * sizeof(*v->items));
    if (!v->items) {
        free(v);
        return;
    }
    v->ide = ide;
    v->hovered_row = SIZE_MAX;
    v->pressed_row = SIZE_MAX;

    const char *proj_root = (ide->project && wsap_project_root_count(ide->project) > 0u)
        ? wsap_project_root_path(ide->project, 0u) : NULL;
    size_t pr_len = proj_root ? strlen(proj_root) : 0u;

    wsap_pane_node *stack[64];
    size_t sp = 0u;
    if (ide->pane_root) stack[sp++] = ide->pane_root;
    while (sp > 0u && v->count < total) {
        wsap_pane_node *n = stack[--sp];
        if (n->pane) {
            for (size_t ti = 0u; ti < n->pane->tab_count && v->count < total; ti++) {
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
                uint32_t fpath_off = (fpath && fpath[0]) ? problems_pool_push(v, fpath) : UINT32_MAX;
                uint32_t dpath_off = problems_pool_push(v, display_path);
                for (size_t i = 0u; i < dc && v->count < total; i++) {
                    struct editor_diagnostic d = { 0 };
                    if (!editor_diagnostics_get(t->editor->diagnostics, i, &d)) continue;
                    uint32_t line = 0u;
                    uint64_t col = 0u;
                    editor_text_locate(text, d.range.start, &line, &col);
                    v->items[v->count++] = (problem_row_item){
                        .path_off = fpath_off,
                        .display_path_off = dpath_off,
                        .msg_off = problems_pool_push(v, d.message ? d.message : ""),
                        .line = line + 1u,
                        .col = (uint32_t)(col + 1u),
                        .severity = (uint8_t)d.severity,
                    };
                }
            }
        }
        if (n->first && sp < 64u) stack[sp++] = n->first;
        if (n->second && sp < 64u) stack[sp++] = n->second;
    }

    wui_tk_widget_init(&v->widget, &WSAP_PROBLEMS_LIST_OPS, v);
    v->widget.impl.owns_storage = true;
    wui_tk_widget_set_class(&v->widget, "ide-scroll-list");
    if (!wui_tk_widget_add_child(parent, &v->widget)) {
        wui_tk_widget_destroy(&v->widget);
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
        wsap_panels_rebuild_for(ide, WSAP_PANEL_DEBUG);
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
    wsap_panels_rebuild_for(ide, WSAP_PANEL_DEBUG);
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
    wsap_panels_rebuild_for(ide, WSAP_PANEL_DEBUG);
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
    wsap_panels_rebuild_for(ide, WSAP_PANEL_DEBUG);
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
        wsap_panels_rebuild_for(ide, WSAP_PANEL_DEBUG);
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
    wsap_panels_rebuild_for(ide, WSAP_PANEL_DEBUG);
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
    panel_extra_state *ps = panel_extra_for(ide);
    if (ps) {
        ps->console_follow_bottom = true;
    }
    wsap_panels_rebuild_for(ide, WSAP_PANEL_CONSOLE);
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
    add_svg_btn(ide, bar, "Start", WSAP_ICON_PLAY, "ide-icon-btn", "Start Debugging",
                dispatch_btn_cb, ide, (uintptr_t)WSAP_ACT_DEBUGGER_START);
    add_svg_btn(ide, bar, "Continue", WSAP_ICON_CONTINUE, "ide-icon-btn", "Continue",
                dispatch_btn_cb, ide, (uintptr_t)WSAP_ACT_DEBUGGER_CONTINUE);
    add_svg_btn(ide, bar, "Pause", WSAP_ICON_PAUSE, "ide-icon-btn", "Pause",
                dispatch_btn_cb, ide, (uintptr_t)WSAP_ACT_DEBUGGER_PAUSE);
    add_svg_btn(ide, bar, "Step Over", WSAP_ICON_STEP_OVER, "ide-icon-btn", "Step Over",
                dispatch_btn_cb, ide, (uintptr_t)WSAP_ACT_DEBUGGER_STEP_OVER);
    add_svg_btn(ide, bar, "Step Into", WSAP_ICON_STEP_INTO, "ide-icon-btn", "Step Into",
                dispatch_btn_cb, ide, (uintptr_t)WSAP_ACT_DEBUGGER_STEP_INTO);
    add_svg_btn(ide, bar, "Step Out", WSAP_ICON_STEP_OUT, "ide-icon-btn", "Step Out",
                dispatch_btn_cb, ide, (uintptr_t)WSAP_ACT_DEBUGGER_STEP_OUT);
    add_svg_btn(ide, bar, "Stop", WSAP_ICON_STOP, "ide-icon-btn", "Stop",
                dispatch_btn_cb, ide, (uintptr_t)WSAP_ACT_DEBUGGER_STOP);
    add_svg_btn(ide, bar, "Rerun", WSAP_ICON_RESTART, "ide-icon-btn", "Rerun",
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
        size_t show = n < WSAP_MAX_DEBUG_ROWS ? n : WSAP_MAX_DEBUG_ROWS;
        for (size_t i = 0u; i < show; i++) {
            char text[160];
            snprintf(text, sizeof(text), "#%lld  %.120s",
                     (long long)threads[i].id, threads[i].name ? threads[i].name : "thread");
            add_btn(list, text, "ide-row", debug_thread_cb, ide, (uintptr_t)i);
        }
        if (n > show) {
            char mbuf[64];
            snprintf(mbuf, sizeof(mbuf), "... %zu more threads", n - show);
            wui_tk_label *ml = wui_tk_label_new(list, mbuf);
            if (ml) wui_tk_widget_set_class(wui_tk_label_widget(ml), "ide-row ide-row-muted");
        }
    }

    const wsap_dap_frame *frames = wsap_dap_frames(ide->dap, &n);
    if (n > 0u) {
        add_section_title(list, "Stack Frames");
        size_t show = n < WSAP_MAX_DEBUG_ROWS ? n : WSAP_MAX_DEBUG_ROWS;
        for (size_t i = 0u; i < show; i++) {
            char text[240];
            snprintf(text, sizeof(text), "%.100s  %.80s:%u",
                     frames[i].name ? frames[i].name : "frame",
                     basename_of(frames[i].source_path), frames[i].line);
            add_btn(list, text, "ide-row", debug_frame_cb, ide, (uintptr_t)i);
        }
        if (n > show) {
            char mbuf[64];
            snprintf(mbuf, sizeof(mbuf), "... %zu more frames", n - show);
            wui_tk_label *ml = wui_tk_label_new(list, mbuf);
            if (ml) wui_tk_widget_set_class(wui_tk_label_widget(ml), "ide-row ide-row-muted");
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
                                     ? WSAP_ICON_CHEVRON_RIGHT_SMALL : WSAP_ICON_CHEVRON_DOWN_SMALL,
                                 chev_col, 12u, "ide-tree-chev");
            wui_tk_label *vl = wui_tk_label_new(vhdr, "Variables");
            if (vl) {
                wui_tk_widget_set_class(wui_tk_label_widget(vl), "ide-tree-dir");
            }
            if (has_parent) {
                add_svg_btn(ide, vhdr, "Up", WSAP_ICON_ARROW_UP, "ide-icon-btn",
                            "Up One Level", debug_vars_up_cb, ide, 0u);
            }
        }
        if (!vars_collapsed) {
            size_t shown = 0u;
            size_t hidden = 0u;
            for (size_t i = 0u; i < n; i++) {
                if (shown >= WSAP_MAX_DEBUG_ROWS && i != ide->var_selected) {
                    hidden++;
                    continue;
                }
                shown++;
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
                                         collapsed ? WSAP_ICON_CHEVRON_RIGHT_SMALL
                                                   : WSAP_ICON_CHEVRON_DOWN_SMALL,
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
            if (hidden > 0u) {
                char mbuf[64];
                snprintf(mbuf, sizeof(mbuf), "... %zu more variables", hidden);
                wui_tk_label *ml = wui_tk_label_new(list, mbuf);
                if (ml) wui_tk_widget_set_class(wui_tk_label_widget(ml), "ide-row ide-row-muted");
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
    add_svg_btn(ide, wrow, "Add Watch", WSAP_ICON_PLUS, "ide-icon-btn",
                "Add Watch", watch_add_btn_cb, ide, 0u);

    size_t wc = wsap_dap_watch_count(ide->dap);
    for (size_t i = 0u; i < wc; i++) {
        wui_tk_widget *row = wui_tk_row_new(list);
        wui_tk_widget_set_class(row, "ide-row");
        wui_tk_label_new(row, wsap_dap_watch_get(ide->dap, i));
        add_svg_btn(ide, row, "Remove Watch", WSAP_ICON_TRASH, "ide-icon-btn",
                    "Remove Watch", watch_remove_cb, ide, (uintptr_t)i);
    }
}

/* Virtualized custom-painted DAP Debug Console log view (O(1) build, O(visible) paint). */

typedef struct console_log_view {
    wui_tk_widget widget;
    wsap_ide *ide;
    float scroll_remainder;
    size_t hovered_row;
    size_t last_count;
    const char *last_tail;
    bool last_exited;
    bool pending_scroll_bottom;
    char tooltip_buf[512];
} console_log_view;

static float console_row_height(const wsap_ide *ide)
{
    float fs = panel_ui_font_size(ide);
    float h = ceilf(fs * 1.45f) + 4.0f;
    return h < 20.0f ? 20.0f : h;
}

static size_t console_total_rows(const wsap_ide *ide, size_t *out_count,
                                 const char **out_tail, bool *out_exited)
{
    size_t count = (ide && ide->dap) ? wsap_dap_console_count(ide->dap) : 0u;
    const char *tail = (count > 0u && ide && ide->dap)
        ? wsap_dap_console_get(ide->dap, count - 1u) : NULL;
    bool exited = (ide && ide->dap && wsap_dap_get_state(ide->dap) == WSAP_DAP_EXITED);
    if (out_count) *out_count = count;
    if (out_tail) *out_tail = tail;
    if (out_exited) *out_exited = exited;
    return count + (exited ? 1u : 0u);
}

static void console_log_prepare(wui_tk_widget *widget)
{
    console_log_view *v = WUI_TK_CONTAINER_OF(widget, console_log_view, widget);
    if (!v || !v->ide) {
        return;
    }
    size_t count = 0u;
    const char *tail = NULL;
    bool exited = false;
    (void)console_total_rows(v->ide, &count, &tail, &exited);

    bool changed = (count != v->last_count || tail != v->last_tail || exited != v->last_exited);
    if (changed) {
        v->last_count = count;
        v->last_tail = tail;
        v->last_exited = exited;
        wui_tk_widget_invalidate_flags(
            widget, WUI_TK_WIDGET_INVALIDATE_LAYOUT | WUI_TK_WIDGET_INVALIDATE_PAINT);
    }
    panel_extra_state *ps = panel_extra_for(v->ide);
    if (ps && ps->console_follow_bottom && (changed || v->pending_scroll_bottom)) {
        v->pending_scroll_bottom = false;
        (void)wui_tk_widget_set_scroll_offset(widget, (wui_tk_vec2i){ 0, INT32_MAX });
    }
}

static wui_tk_vec2f console_log_measure(const wui_tk_widget *widget, wui_tk_constraintsf c)
{
    (void)widget;
    (void)c;
    return (wui_tk_vec2f){ 0.0f, 0.0f };
}

static wui_tk_vec2f console_log_content_size(const wui_tk_widget *widget)
{
    const console_log_view *v = WUI_TK_CONTAINER_OF(widget, console_log_view, widget);
    size_t total = console_total_rows(v ? v->ide : NULL, NULL, NULL, NULL);
    if (total == 0u) {
        return (wui_tk_vec2f){ 0.0f, 0.0f };
    }
    wui_tk_insets2f pad = wui_tk_custom_padding(widget);
    float rh = console_row_height(v->ide);
    return (wui_tk_vec2f){ 0.0f, pad.top + pad.bottom + (float)total * rh };
}

static void console_log_paint(const wui_tk_widget *widget, wui_tk_canvas *canvas)
{
    const console_log_view *v = WUI_TK_CONTAINER_OF(widget, console_log_view, widget);
    if (!canvas || !v || !v->ide) {
        return;
    }
    wui_tk_rect2f bounds = canvas->bounds;
    if (bounds.width <= 0.0f || bounds.height <= 0.0f) {
        return;
    }
    if (!wui_tk_canvas_push_clip(canvas, bounds)) {
        return;
    }

    const wsap_ide *ide = v->ide;
    const wsap_theme *th = panel_theme(ide);
    float fs = panel_ui_font_size(ide);
    float rh = console_row_height(ide);
    wui_tk_color fg_col = th ? th->fg : wui_tk_rgb(220, 224, 232);
    wui_tk_color muted_col = th ? th->fg_muted : wui_tk_rgb(140, 148, 160);

    size_t count = 0u;
    bool exited = false;
    size_t total = console_total_rows(ide, &count, NULL, &exited);
    if (total == 0u) {
        panel_draw_centered_empty(canvas, widget, bounds, fs,
                                  "No console output yet", muted_col);
        (void)wui_tk_canvas_pop_clip(canvas);
        return;
    }

    wui_tk_insets2f pad = wui_tk_custom_padding(widget);
    wui_tk_vec2f scroll = wui_tk_custom_scroll_offset(widget);
    float text_h = ceilf(fs * 1.3f);
    float text_off_y = (rh - text_h) * 0.5f;
    float text_x = 12.0f;
    float text_w = fmaxf(0.0f, bounds.width - 24.0f);

    float vis_top = scroll.y - pad.top;
    size_t first = vis_top > 0.0f ? (size_t)floorf(vis_top / rh) : 0u;
    float vis_bot = scroll.y + bounds.height - pad.top;
    size_t last = vis_bot > 0.0f ? (size_t)ceilf(vis_bot / rh) : 0u;
    if (last > total) {
        last = total;
    }

    for (size_t i = first; i < last; i++) {
        float y = pad.top + (float)i * rh - scroll.y;
        if (i == v->hovered_row && th) {
            (void)wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ 0.0f, y, bounds.width, rh },
                                     th->hover);
        }
        if (text_w <= 0.0f) {
            continue;
        }
        if (i < count) {
            const char *line = wsap_dap_console_get(ide->dap, i);
            if (!line || !line[0]) {
                continue;
            }
            char clean[512];
            size_t clen = sanitize_single_line(line, clean, sizeof(clean));
            if (clen > 0u) {
                panel_draw_text(canvas,
                                (wui_tk_rect2f){ text_x, y + text_off_y, text_w, text_h },
                                clean, clen, WUI_TK_FONT_MONO, 400u, fs, fg_col);
            }
        } else if (exited) {
            char exit_msg[96];
            int en = snprintf(exit_msg, sizeof(exit_msg), "Process exited with code %d",
                              wsap_dap_exit_code(ide->dap));
            if (en > 0) {
                panel_draw_text(canvas,
                                (wui_tk_rect2f){ text_x, y + text_off_y, text_w, text_h },
                                exit_msg, (size_t)en, WUI_TK_FONT_MONO, 400u, fs, muted_col);
            }
        }
    }

    (void)wui_tk_canvas_pop_clip(canvas);
}

static void console_update_follow_state(const wui_tk_widget *widget, wsap_ide *ide,
                                        int32_t scroll_y_px)
{
    panel_extra_state *ps = panel_extra_for(ide);
    if (!ps || !widget) {
        return;
    }
    wui_tk_vec2f content = console_log_content_size(widget);
    int32_t content_h_px = wui_tk_widget_px(widget, content.y);
    int32_t view_h_px = wui_tk_widget_bounds(widget).height;
    int32_t max_y_px = content_h_px - view_h_px;
    int32_t tol_px = wui_tk_widget_px(widget, console_row_height(ide));
    ps->console_follow_bottom = (max_y_px <= 0 || scroll_y_px >= max_y_px - tol_px);
}

static bool console_log_action_cb(wui_tk_widget *source, const wui_tk_action *action, void *ud)
{
    wsap_ide *ide = ud;
    if (source && ide && action && action->kind == WUI_TK_ACTION_SCROLL) {
        console_update_follow_state(source, ide, action->pos.y);
    }
    return false;
}

static bool console_log_event(wui_tk_widget *widget, const wui_tk_custom_event *event)
{
    console_log_view *v = WUI_TK_CONTAINER_OF(widget, console_log_view, widget);
    if (!event || !event->raw || !v || !v->ide) {
        return false;
    }
    wsap_ide *ide = v->ide;
    const wui_tk_ui_event *ev = event->raw;

    if (ev->kind == WUI_TK_EVENT_POINTER) {
        const wui_tk_pointer_event *p = &ev->data.pointer;
        if (p->kind == WUI_TK_POINTER_SCROLL) {
            if (panel_virtual_wheel_fallback(widget, event, console_row_height(ide),
                                             &v->scroll_remainder)) {
                console_update_follow_state(widget, ide, wui_tk_widget_scroll_offset(widget).y);
                return true;
            }
            return false;
        }
        if (p->kind == WUI_TK_POINTER_MOTION) {
            wui_tk_rect2f bounds = wui_tk_custom_bounds(widget);
            size_t total = console_total_rows(ide, NULL, NULL, NULL);
            size_t next = SIZE_MAX;
            if (total > 0u && event->pos.x >= 0.0f && event->pos.y >= 0.0f &&
                event->pos.x < bounds.width && event->pos.y < bounds.height) {
                wui_tk_insets2f pad = wui_tk_custom_padding(widget);
                wui_tk_vec2f scroll = wui_tk_custom_scroll_offset(widget);
                float cy = event->pos.y + scroll.y - pad.top;
                float rh = console_row_height(ide);
                if (cy >= 0.0f && rh > 0.0f) {
                    size_t idx = (size_t)floorf(cy / rh);
                    if (idx < total) {
                        next = idx;
                    }
                }
            }
            if (next != v->hovered_row) {
                v->hovered_row = next;
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            }
            return false;
        }
        if (p->kind == WUI_TK_POINTER_LEAVE) {
            if (v->hovered_row != SIZE_MAX) {
                v->hovered_row = SIZE_MAX;
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            }
            return false;
        }
        if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
            wui_tk_widget_focus(widget);
            return true;
        }
    }

    if (ev->kind == WUI_TK_EVENT_KEY && ev->data.key.pressed) {
        panel_extra_state *ps = panel_extra_for(ide);
        if (ev->data.key.key == WUI_TK_UI_KEY_HOME) {
            if (ps) ps->console_follow_bottom = false;
            (void)wui_tk_widget_set_scroll_offset(widget, (wui_tk_vec2i){ 0, 0 });
            return true;
        }
        if (ev->data.key.key == WUI_TK_UI_KEY_END) {
            if (ps) ps->console_follow_bottom = true;
            (void)wui_tk_widget_set_scroll_offset(widget, (wui_tk_vec2i){ 0, INT32_MAX });
            return true;
        }
    }
    return false;
}

static const char *console_log_tooltip(const wui_tk_widget *widget, wui_tk_vec2f pos)
{
    console_log_view *v = (console_log_view *)WUI_TK_CONTAINER_OF(
        widget, console_log_view, widget);
    if (!v || !v->ide) {
        return NULL;
    }
    wui_tk_rect2f bounds = wui_tk_custom_bounds(widget);
    if (pos.x < 0.0f || pos.y < 0.0f || pos.x >= bounds.width || pos.y >= bounds.height) {
        return NULL;
    }
    size_t count = 0u;
    bool exited = false;
    size_t total = console_total_rows(v->ide, &count, NULL, &exited);
    if (total == 0u) {
        return NULL;
    }
    wui_tk_insets2f pad = wui_tk_custom_padding(widget);
    wui_tk_vec2f scroll = wui_tk_custom_scroll_offset(widget);
    float cy = pos.y + scroll.y - pad.top;
    float rh = console_row_height(v->ide);
    if (cy < 0.0f || rh <= 0.0f) {
        return NULL;
    }
    size_t idx = (size_t)floorf(cy / rh);
    if (idx < count) {
        const char *line = wsap_dap_console_get(v->ide->dap, idx);
        if (!line || !line[0]) {
            return NULL;
        }
        size_t len = sanitize_single_line(line, v->tooltip_buf, sizeof(v->tooltip_buf));
        return len > 0u ? v->tooltip_buf : NULL;
    }
    if (idx == count && exited) {
        snprintf(v->tooltip_buf, sizeof(v->tooltip_buf),
                 "Process exited with code %d", wsap_dap_exit_code(v->ide->dap));
        return v->tooltip_buf;
    }
    return NULL;
}

static const wui_tk_widget_ops WSAP_CONSOLE_LOG_VIEW_OPS = {
    .name = "wsap_console_log_view",
    .prepare = console_log_prepare,
    .measure = console_log_measure,
    .content_size = console_log_content_size,
    .event = console_log_event,
    .paint = console_log_paint,
    .tooltip = console_log_tooltip,
};

static void build_bottom_console(wsap_ide *ide, wui_tk_widget *parent)
{
    console_log_view *v = calloc(1u, sizeof(*v));
    if (v) {
        v->ide = ide;
        v->hovered_row = SIZE_MAX;
        (void)console_total_rows(ide, &v->last_count, &v->last_tail, &v->last_exited);
        panel_extra_state *ps = panel_extra_for(ide);
        v->pending_scroll_bottom = (ps == NULL || ps->console_follow_bottom);

        wui_tk_widget_init(&v->widget, &WSAP_CONSOLE_LOG_VIEW_OPS, v);
        v->widget.impl.owns_storage = true;
        wui_tk_widget_set_focusable(&v->widget, true);
        wui_tk_widget_set_class(&v->widget, "ide-scroll-list");
        wui_tk_widget_set_action_handler(&v->widget, console_log_action_cb, ide);
        if (v->pending_scroll_bottom) {
            (void)wui_tk_widget_set_scroll_offset(&v->widget, (wui_tk_vec2i){ 0, INT32_MAX });
        }
        if (!wui_tk_widget_add_child(parent, &v->widget)) {
            wui_tk_widget_destroy(&v->widget);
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

static bool dock_term_side_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    wsap_ide *ide = ud;
    /* The terminal consumes pointer presses before they can reach its parent. */
    if (ev->kind == WUI_TK_EVENT_FOCUS_IN && ide->dock_term_active < ide->dock_term_count) {
        wsap_dock_terminal *dt = &ide->dock_terms[ide->dock_term_active];
        bool split = dt->split_view && widget == &dt->split_view->widget;
        wsap_ide_focus_dock_terminal_side(ide, ide->dock_term_active, split);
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
        int dock = wsap_ide_dock_of_panel(ide, WSAP_PANEL_TERMINAL);
        const bool *inactive = wsap_is_float(dock)
            ? &ide->floating[dock - WSAP_DOCK_COUNT].inactive : &ide->window_inactive;
        if (active_view) active_view->caret.window_inactive = inactive;
        if (split_view) split_view->caret.window_inactive = inactive;
        build_bottom_term_tabs(ide, parent);
        if (active_view) {
            wui_tk_widget_set_event_handler(&active_view->widget, dock_term_side_event_cb, ide);
        }
        if (active_view && split_view) {
            wui_tk_widget_set_event_handler(&split_view->widget, dock_term_side_event_cb, ide);
            bool vertical = dt->split_dir == WSAP_SPLIT_VERTICAL;
            wui_tk_widget *row = vertical ? wui_tk_column_new(parent) : wui_tk_row_new(parent);
            if (row) {
                wui_tk_widget_set_class(row, vertical ? "ide-pane-col" : "ide-pane-row");
                wui_tk_widget *left = wui_tk_column_new(row);
                if (left) {
                    wui_tk_widget_set_class(left, vertical ? "ide-pane ide-term-top" : "ide-pane");
                    wui_tk_widget_add_child(left, &active_view->widget);
                }
                wui_tk_widget *right = wui_tk_column_new(row);
                if (right) {
                    wui_tk_widget_set_class(right, "ide-pane-content");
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

static void grip_paint(const wui_tk_widget *widget, wui_tk_paint_context *paint)
{
    wsap_ide *ide = widget->userdata;
    wui_tk_rect2i box = wui_tk_paint_bounds(paint);
    int unit = wui_tk_widget_px(widget, 1);
    int step = wui_tk_widget_px(widget, 4);
    int n = box.width >= 4 * step ? 2 : 1;
    wui_tk_color color = ide->theme->fg_muted;
    color.a = 135;
    for (int col = -n; col <= n; col++) {
        for (int row = -1; row <= 1; row += 2) {
            int x = box.width / 2 + col * step - unit;
            int y = box.height / 2 + row * step / 2 - unit;
            wui_tk_paint_rect(paint, (wui_tk_rect2i){x, y, 2*unit, 2*unit}, color);
        }
    }
}

static const wui_tk_widget_ops GRIP_OPS = { .name = "wsap_dock_grip", .paint_px = grip_paint };

void wsap_panels_rebuild_slot(wsap_ide *ide, int dock)
{
    static bool s_spawning_term = false;
    if (!ide) {
        return;
    }
    wui_tk_widget *body = wsap_dock_body_for(ide, dock);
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
            ide->dock_scroll[slot->active_panel] = wui_tk_widget_scroll_offset(old_list);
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

    bool dock_open = wsap_dock_is_open(ide, dock);
    if (dock_open && count > 0u && active_panel == WSAP_PANEL_TERMINAL &&
        (!wsap_is_float(dock) || !slot->has_active || slot->active_panel != WSAP_PANEL_TERMINAL) &&
        ide->dock_term_count == 0u && !ide->headless && !s_spawning_term) {
        s_spawning_term = true;
        wsap_terminal_view *tv = wsap_ide_new_dock_terminal(ide);
        s_spawning_term = false;
        if (tv) return;
    }

    /* Detach only views inside this dock so a Terminal moved elsewhere stays mounted. */
    bool refocus_content = slot->has_active && slot->active_panel == (int)active_panel &&
                           wui_tk_widget_has_focus(body->last_child);
    bool refocus_terminal = active_panel == WSAP_PANEL_TERMINAL && ide->dock_term_view &&
                            wui_tk_widget_has_focus(&ide->dock_term_view->widget);
    bool refocus_history = active_panel == WSAP_PANEL_GIT &&
                           wui_tk_widget_has_focus(ide->dock_git_commit);
    detach_dock_terms_in(ide, body);
    clear_stale_dock_refs(ide, body);
    wsap_ui_clear_children(body);

    if (count == 0u) {
        wsap_dock_set_tab_fade(ide, dock, 0.0f);
        slot->has_active = false;
        slot->has_prev = false;
        wsap_ide_update_statusbar(ide);
        return;
    }

    if (wsap_is_float(dock)) {
        wsap_floating_dock *f = &ide->floating[dock - WSAP_DOCK_COUNT];
        const char *title = wsap_dock_panel_title(active_panel);
        if (f->window) wui_tk_yasl_window_set_title(f->window, title);
        if (f->title) wui_tk_label_set_text(f->title, title);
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
    wui_tk_widget_set_class(hdr, "ide-dock-header tool-strip");
    wsap_dock_bind_handle(ide, hdr, dock);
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
        wsap_icon_id svg_icon = dock_panel_icon(pid);
        if (svg_icon != WSAP_ICON_NONE) {
            add_dock_tab_icon(ide, tab, svg_icon, shown_title, is_active);
        } else {
            wui_tk_label_new(tab, shown_title);
        }
    }

    wui_tk_widget *grip = calloc(1, sizeof(*grip));
    if (grip) {
        wui_tk_widget_init(grip, &GRIP_OPS, ide);
        grip->impl.owns_storage = true;
        wui_tk_widget_set_class(grip, "ide-dock-grip");
        wui_tk_widget_set_pointer_transparent(grip, true);
        if (!wui_tk_widget_add_child(hdr, grip)) wui_tk_widget_destroy(grip);
    }
    if (active_panel == WSAP_PANEL_TERMINAL) {
        if (ide->dock_term_count > 0u) {
            size_t active_idx = ide->dock_term_active < ide->dock_term_count
                ? ide->dock_term_active : 0u;
            bool has_split = (ide->dock_terms[active_idx].split_view != NULL);
            add_svg_btn(ide, hdr, has_split ? "Close Split Terminal" : "Split Terminal",
                        WSAP_ICON_SPLIT,
                        has_split ? "ide-icon-btn active" : "ide-icon-btn",
                        has_split ? "Close Split Terminal"
                                  : "Split Terminal Side by Side",
                        dock_term_split_cb, ide, 0u);
        }
        add_svg_btn(ide, hdr, "New Terminal", WSAP_ICON_PLUS, "ide-icon-btn",
                    "New Terminal", new_dock_term_cb, ide, 0u);
        add_svg_btn(ide, hdr, "Open Terminal in Editor Tab", WSAP_ICON_OPEN_IN_TAB,
                    "ide-icon-btn", "Open Terminal in Editor Tab",
                    popout_dock_term_cb, ide, 0u);
    } else if (active_panel == WSAP_PANEL_PROBLEMS) {
        add_svg_btn(ide, hdr, "Open Problems in Editor Tab", WSAP_ICON_OPEN_IN_TAB,
                    "ide-icon-btn", "Open Problems in Editor Tab",
                    open_problems_tab_cb, ide, 0u);
    }
    bool floating = wsap_is_float(dock);
    add_svg_btn(ide, hdr, floating ? "Dock Group" : "Float Group",
                floating ? WSAP_ICON_PINNED : WSAP_ICON_RESTORE, "ide-icon-btn",
                floating ? "Dock Group in Previous Position" : "Float Group in a Window",
                toggle_float_btn_cb, ide, (uintptr_t)dock);
    if (!floating && (dock == WSAP_DOCK_BOTTOM || count <= 3u ||
        active_panel == WSAP_PANEL_TERMINAL || active_panel == WSAP_PANEL_PROBLEMS)) {
        dock_close_ctx *cctx = malloc(sizeof(*cctx));
        if (cctx) {
            cctx->ide = ide;
            cctx->dock = (int)dock;
            wui_tk_button *close_btn = add_svg_btn(ide,
                hdr, "Close Panel", WSAP_ICON_CLOSE, "ide-icon-btn",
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
    bool should_fade = active_changed && (slot->has_active || floating);
    dock_tab_indicator *ind = add_dock_tab_indicator(
        ide, body, (int)dock, active_idx, slot, active_changed, should_fade);
    slot->has_active = true;
    slot->active_panel = (int)active_panel;

    wui_tk_widget *content = wui_tk_column_new(body);
    if (content) {
        wui_tk_widget_set_class(content, "ide-pane-content");
        build_dock_panel_content(ide, content, active_panel);
        panel_extra_state *ps = panel_extra_for(ide);
        bool keep_console_tail = (active_panel == WSAP_PANEL_CONSOLE &&
                                  ps && ps->console_follow_bottom);
        wui_tk_vec2i offset = active_panel < WSAP_PANEL_COUNT
            ? ide->dock_scroll[active_panel] : (wui_tk_vec2i){ 0 };
        if ((offset.x > 0 || offset.y > 0) && !keep_console_tail) {
            wui_tk_widget *new_list = find_scroll_list_in(content);
            if (new_list) {
                (void)wui_tk_widget_set_scroll_offset(new_list, offset);
            }
        }
    }
    wsap_dock_set_tab_fade(ide, dock, content && ind && ind->fade_pending ? 0.75f : 0.0f);

    if (refocus_terminal) wui_tk_widget_focus(&ide->dock_term_view->widget);
    else if (refocus_history && ide->dock_git_commit) wui_tk_widget_focus(ide->dock_git_commit);
    else if (refocus_content) wui_tk_widget_focus(content);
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
    wsap_panels_rebuild_slot(ide, WSAP_DOCK_LEFT);
}

void wsap_panels_rebuild_right(wsap_ide *ide)
{
    wsap_panels_rebuild_slot(ide, WSAP_DOCK_RIGHT);
}

void wsap_panels_rebuild_bottom(wsap_ide *ide)
{
    wsap_panels_rebuild_slot(ide, WSAP_DOCK_BOTTOM);
}

void wsap_panels_rebuild_all(wsap_ide *ide)
{
    if (!ide) {
        return;
    }
    for (int dock = 0; dock < WSAP_DOCK_CAP; dock++) wsap_panels_rebuild_slot(ide, dock);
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

void wsap_panels_refresh_settings(wsap_ide *ide)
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
        wsap_panels_refresh_settings(ctx->ide);
        return true;
    }
    return false;
}

static void settings_line_num_cb(wui_tk_button *btn, void *ud)
{
    wsap_ide *ide = ud;
    ide->settings.line_numbers = (uint8_t)(uintptr_t)wui_tk_button_widget(btn)->userdata;
    sync_all_settings(ide);
    wsap_panels_refresh_settings(ide);
}

static void settings_guide_coloring_cb(wui_tk_button *btn, void *ud)
{
    wsap_ide *ide = ud;
    ide->settings.indent_guides.coloring =
        (enum wsap_guide_coloring)(uintptr_t)wui_tk_button_widget(btn)->userdata;
    sync_all_settings(ide);
    wsap_panels_refresh_settings(ide);
}

static void settings_guide_background_cb(wui_tk_button *btn, void *ud)
{
    wsap_ide *ide = ud;
    ide->settings.indent_guides.background_coloring =
        (enum wsap_guide_coloring)(uintptr_t)wui_tk_button_widget(btn)->userdata;
    sync_all_settings(ide);
    wsap_panels_refresh_settings(ide);
}

static void settings_whitespace_cb(wui_tk_button *btn, void *ud)
{
    wsap_ide *ide = ud;
    ide->settings.show_whitespaces =
        (enum wsap_show_whitespaces)(uintptr_t)wui_tk_button_widget(btn)->userdata;
    sync_all_settings(ide);
    wsap_panels_refresh_settings(ide);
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
    case 14: ide->settings.indent_guides.enabled = checked; break;
    case 15: ide->settings.zed_shortcuts = checked; break;
    case 16: ide->settings.vsync = checked; break;
    default:
        return;
    }
    sync_all_settings(ide);
    wsap_panels_refresh_settings(ide);
}

static void settings_step_cb(wui_tk_button *btn, void *ud)
{
    wsap_ide *ide = ud;
    int id = (int)(uintptr_t)wui_tk_button_widget(btn)->userdata;
    switch (id) {
    case 0:
        wsap_settings_zoom_ui(&ide->settings, -1.0f);
        wsap_ide_refresh_style(ide);
        break;
    case 1:
        wsap_settings_zoom_ui(&ide->settings, 1.0f);
        wsap_ide_refresh_style(ide);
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
    case 11: wsap_ide_resize_bottom_dock(ide, -20, false); break;
    case 12: wsap_ide_resize_bottom_dock(ide, 20, false); break;
    case 13:
        if (ide->settings.indent_guides.line_width > 1u) ide->settings.indent_guides.line_width--;
        break;
    case 14:
        if (ide->settings.indent_guides.line_width < WSAP_GUIDE_MAX_WIDTH) {
            ide->settings.indent_guides.line_width++;
        }
        break;
    case 15:
        if (ide->settings.indent_guides.active_line_width > 1u) {
            ide->settings.indent_guides.active_line_width--;
        }
        break;
    case 16:
        if (ide->settings.indent_guides.active_line_width < WSAP_GUIDE_MAX_WIDTH) {
            ide->settings.indent_guides.active_line_width++;
        }
        break;
    case 17: wsap_settings_zoom_terminal(&ide->settings, -1.0f); break;
    case 18: wsap_settings_zoom_terminal(&ide->settings, 1.0f); break;
    default:
        break;
    }
    sync_all_settings(ide);
    wsap_panels_refresh_settings(ide);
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
        wsap_panels_refresh_settings(ide);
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
    wsap_panels_refresh_settings(ide);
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
    wsap_panels_refresh_settings(ide);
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
                                     ? WSAP_ICON_CHEVRON_DOWN_SMALL : WSAP_ICON_CHEVRON_RIGHT_SMALL,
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

static void add_stepper_controls(wui_tk_widget *ctrl, const char *value_text,
                                 int dec_id, int inc_id, wsap_ide *ide)
{
    wui_tk_widget *grp = wui_tk_row_new(ctrl);
    if (!grp) {
        return;
    }
    wui_tk_widget_set_class(grp, "ide-stepper");
    add_svg_btn(ide, grp, "Decrease", WSAP_ICON_MINUS, "ide-stepper-btn",
                "Decrease", settings_step_cb, ide, (uintptr_t)dec_id);
    wui_tk_widget *val_box = wui_tk_row_new(grp);
    if (val_box) {
        wui_tk_widget_set_class(val_box, "ide-stepper-val");
        wui_tk_label_new(val_box, value_text);
    }
    add_svg_btn(ide, grp, "Increase", WSAP_ICON_PLUS, "ide-stepper-btn",
                "Increase", settings_step_cb, ide, (uintptr_t)inc_id);
}

static void add_settings_stepper(wui_tk_widget *parent, const char *label,
                                 const char *desc, const char *value_text,
                                 int dec_id, int inc_id, wsap_ide *ide)
{
    wui_tk_widget *ctrl = add_settings_row(parent, label, desc);
    add_stepper_controls(ctrl, value_text, dec_id, inc_id, ide);
}

static void open_font_picker(wui_tk_button *button, void *ud)
{
    wsap_modals_open(ud, (wsap_modal_kind)(uintptr_t)wui_tk_button_widget(button)->userdata);
}

static void add_font_row(wui_tk_widget *parent, wsap_ide *ide, wsap_modal_kind kind,
                         const char *title, const char *description, const char *family,
                         float size, int dec_id)
{
    wui_tk_widget *ctrl = add_settings_row(parent, title, description);
    if (!ctrl) return;
    wui_tk_widget_set_class(ctrl, "ide-settings-ctrl ide-font-controls");
    const char *label = wsap_font_family_label(kind, family);
    add_btn(ctrl, label, "ide-btn-compact ide-font-choice", open_font_picker, ide, (uintptr_t)kind);
    char value[24];
    snprintf(value, sizeof(value), "%g px", size);
    add_stepper_controls(ctrl, value, dec_id, dec_id + 1, ide);
}

struct settings_choice {
    const char *label;
    unsigned value;
};

/* Adds a row of buttons, one per choice. on_click finds the value in the button's
 * userdata. */
static void add_settings_choice(wui_tk_widget *parent, const char *label, const char *desc,
                                const struct settings_choice *choices, size_t count,
                                unsigned value, void (*on_click)(wui_tk_button *, void *),
                                wsap_ide *ide)
{
    wui_tk_widget *seg = wui_tk_row_new(add_settings_row(parent, label, desc));
    if (!seg) {
        return;
    }
    wui_tk_widget_set_class(seg, "ide-seg-group");
    for (size_t i = 0u; i < count; i++) {
        add_btn(seg, choices[i].label,
                choices[i].value == value ? "ide-seg-btn active" : "ide-seg-btn",
                on_click, ide, (uintptr_t)choices[i].value);
    }
}

static void add_settings_indent_guides(wui_tk_widget *body, wsap_ide *ide)
{
    static const struct settings_choice colorings[] = {
        { "Disabled", WSAP_GUIDE_COLORING_DISABLED },
        { "Fixed", WSAP_GUIDE_COLORING_FIXED },
        { "Indent Aware", WSAP_GUIDE_COLORING_INDENT_AWARE },
    };
    static const struct settings_choice backgrounds[] = {
        { "Disabled", WSAP_GUIDE_COLORING_DISABLED },
        { "Indent Aware", WSAP_GUIDE_COLORING_INDENT_AWARE },
    };
    const wsap_indent_guides *guides = &ide->settings.indent_guides;
    char val[16];
    add_settings_section(body, "Indent Guides");
    add_settings_toggle(body, "Enabled", "Display indent guides in the editor",
                        guides->enabled, 14, ide);
    snprintf(val, sizeof(val), "%u", guides->line_width);
    add_settings_stepper(body, "Line Width",
                         "Width of the indent guides in pixels, between 1 and 10", val, 13, 14, ide);
    snprintf(val, sizeof(val), "%u", guides->active_line_width);
    add_settings_stepper(body, "Active Line Width",
                         "Width of the active indent guide in pixels, between 1 and 10",
                         val, 15, 16, ide);
    add_settings_choice(body, "Coloring", "How indent guides are colored",
                        colorings, 3u, guides->coloring, settings_guide_coloring_cb, ide);
    add_settings_choice(body, "Background Coloring",
                        "How the backgrounds of indent guides are colored",
                        backgrounds, 2u, guides->background_coloring,
                        settings_guide_background_cb, ide);
}

static void settings_focus_bar_paint(const wui_tk_widget *widget, wui_tk_canvas *canvas)
{
    const wsap_ide *ide = widget->userdata;
    wui_tk_color accent = ide && ide->theme ? ide->theme->accent : wui_tk_rgb(97, 175, 239);
    (void)wui_tk_canvas_rect(canvas, canvas->bounds, accent);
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
    wui_tk_widget_set_class(nav_outer, "ide-settings-sidebar");
    if (ide->settings_focus_nav) {
        wui_tk_widget *bar = calloc(1u, sizeof(*bar));
        if (bar) {
            wui_tk_widget_init(bar, &WSAP_SETTINGS_FOCUS_BAR_OPS, ide);
            bar->impl.owns_storage = true;
            wui_tk_widget_set_pointer_transparent(bar, true);
            wui_tk_widget_set_fixed_size(bar, (wui_tk_vec2i){ 2, 0 });
            if (!wui_tk_widget_add_child(nav_outer, bar)) {
                wui_tk_widget_destroy(bar);
            }
        }
    }
    wui_tk_widget *nav = wui_tk_column_new(nav_outer);
    wui_tk_widget_set_class(nav, "ide-settings-nav");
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

    /* Let the header wrap at the space left after the settings navigation. */
    wui_tk_widget *page = wui_tk_stack_new(root);
    wui_tk_widget_set_class(page, "ide-settings-page");
    wui_tk_widget *main_col = wui_tk_column_new(page);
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
            ? wsap_icon_pack_name(ide->icon_pack) : "Codicons (built-in)";
        add_btn(ictrl, ipname, "ide-btn-compact", open_icon_pack_picker_cb, ide, 0u);
        add_settings_toggle(body, "Dark Mode",
                            "Switch between dark and light variants of the active theme",
                            ide->settings.dark_mode, 0, ide);
        add_settings_toggle(body, "VSync",
                            "Synchronize frames with the display refresh rate on next launch",
                            ide->settings.vsync, 16, ide);
        add_settings_toggle(body, "Server-side decorations",
                            "Use compositor-drawn window decorations; takes effect next launch",
                            ide->settings.server_side_decorations, 13, ide);
        add_settings_section(body, "Fonts");
        add_font_row(body, ide, WSAP_MODAL_UI_FONT, "UI Font", "Menus, tabs, panels, and dialogs",
                     ide->settings.ui_font_family, ide->settings.ui_font_size, 0);
        add_font_row(body, ide, WSAP_MODAL_BUFFER_FONT, "Buffer Font", "Code editors and symbol search",
                     ide->settings.buffer_font_family, ide->settings.buffer_font_size, 2);
        add_font_row(body, ide, WSAP_MODAL_TERMINAL_FONT, "Terminal Font", "Terminal tabs and docked terminals",
                     ide->settings.terminal_font_family, ide->settings.terminal_font_size, 17);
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
        static const struct settings_choice numberings[] = {
            { "Off", 0u }, { "Absolute", 1u }, { "Relative", 2u },
        };
        add_settings_choice(body, "Line Numbers",
                            "Gutter numbering style shown beside buffer lines",
                            numberings, 3u, ide->settings.line_numbers, settings_line_num_cb, ide);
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
                            "Use modal editing, g d for definitions, and Ctrl+O / Ctrl+I for jump history",
                            ide->settings.vim_mode, 11, ide);
        add_settings_toggle(body, "Zed Shortcuts",
                            "Use directional pane keys, Ctrl+Tab switching, and extra Vim text objects",
                            ide->settings.zed_shortcuts, 15, ide);
        static const struct settings_choice whitespaces[] = {
            { "Selection", WSAP_SHOW_WHITESPACES_SELECTION },
            { "None", WSAP_SHOW_WHITESPACES_NONE },
            { "All", WSAP_SHOW_WHITESPACES_ALL },
            { "Boundary", WSAP_SHOW_WHITESPACES_BOUNDARY },
            { "Trailing", WSAP_SHOW_WHITESPACES_TRAILING },
        };
        add_settings_choice(body, "Show Whitespaces",
                            "Whether to show tabs and spaces in the editor",
                            whitespaces, 5u, ide->settings.show_whitespaces,
                            settings_whitespace_cb, ide);
        add_settings_indent_guides(body, ide);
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
    wsap_panels_refresh_settings(ide);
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
        add_svg_btn(ide, row, "Edit Binding", WSAP_ICON_EDIT, "ide-icon-btn",
                    "Edit Binding", keymap_edit_cb, ide, (uintptr_t)bidx);
        add_svg_btn(ide, row, "Delete Binding", WSAP_ICON_TRASH, "ide-icon-btn",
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
    add_svg_btn(ide, hdr, "Refresh", WSAP_ICON_REFRESH, "ide-icon-btn",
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
    size_t total_all = err_total + wrn_total + other_total;
    size_t emitted = 0u;

    wsap_pane_node *stack[64];
    size_t sp = 0u;
    if (ide->pane_root) stack[sp++] = ide->pane_root;
    while (sp > 0u && emitted < WSAP_MAX_DIAG_TAB_CARDS) {
        wsap_pane_node *n = stack[--sp];
        if (n->pane) {
            for (size_t ti = 0u; ti < n->pane->tab_count && emitted < WSAP_MAX_DIAG_TAB_CARDS; ti++) {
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
                for (size_t i = 0u; i < dc && emitted < WSAP_MAX_DIAG_TAB_CARDS; i++) {
                    struct editor_diagnostic d = { 0 };
                    if (!editor_diagnostics_get(t->editor->diagnostics, i, &d)) continue;
                    emitted++;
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
    if (total_all > emitted) {
        char trunc_msg[96];
        snprintf(trunc_msg, sizeof(trunc_msg),
                 "Showing first %zu of %zu diagnostics", emitted, total_all);
        wui_tk_label *tl = wui_tk_label_new(list, trunc_msg);
        if (tl) wui_tk_widget_set_class(wui_tk_label_widget(tl), "ide-row ide-row-muted");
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
        if (ide->dock_terms[i].view == ide->ctx_term_view ||
            ide->dock_terms[i].split_view == ide->ctx_term_view) {
            return ide->ctx_term_view;
        }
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
            wsap_panels_rebuild_for(ide, WSAP_PANEL_FILES);
        }
        return true;
    }
    if (action->id == WSAP_MENU_PROJECT_CLEAR_MARKS) {
        if (ide->project) {
            wsap_project_clear_marks(ide->project);
            wsap_panels_rebuild_for(ide, WSAP_PANEL_FILES);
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
                wui_tk_yasl_window_paste(wsap_widget_window(ide, &tv->widget), WUI_TK_YASL_CLIPBOARD);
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
    wui_tk_yasl_menu_open(wsap_widget_window(ide, ide->dock_left_list), items, count,
                          pos, menu_action_cb, NULL, ide);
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
    wui_tk_yasl_menu_open(wsap_widget_window(ide, &tv->widget), items, 9, pos,
                          menu_action_cb, NULL, ide);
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

bool wsap_panels_invoke_menu(wsap_ide *ide, int32_t action_id)
{
    wui_tk_action action = { .kind = WUI_TK_ACTION_ACTIVATE, .id = action_id };
    return menu_action_cb(NULL, &action, ide);
}

void wsap_panels_build_app_menu(wsap_ide *ide, int menu_index, wsap_app_menu *menu)
{
    menu->count = 0;
    size_t rc = ide->project ? wsap_project_root_count(ide->project) : 0u;
    wui_tk_menu_item *file_items = menu->items;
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
        MENU_ITEM("Find in Project", WSAP_ACT_PANE_DEPLOY_SEARCH),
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
        MENU_ITEM("Previous Tab", WSAP_ACT_PANE_ACTIVATE_PREVIOUS_ITEM),
        MENU_ITEM("Next Tab", WSAP_ACT_PANE_ACTIVATE_NEXT_ITEM),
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

    if ((size_t)count > sizeof(menu->items) / sizeof(menu->items[0])) return;
    if (items != menu->items) memcpy(menu->items, items, (size_t)count * sizeof(*items));
    menu->count = count;
}

void wsap_panels_open_app_menu(wsap_ide *ide, int menu_index)
{
    if (!ide || !ide->window || menu_index < 0 || menu_index >= WSAP_APP_MENU_COUNT) return;
    ide->app_menu_index = menu_index;
#ifdef __APPLE__
    if (ide->native_menu) {
        wsap_macos_menu_open(ide, menu_index);
        return;
    }
#endif
    wsap_app_menu menu;
    wsap_panels_build_app_menu(ide, menu_index, &menu);
    wui_tk_vec2i pos = { 12 + menu_index * 52, 32 };
    wui_tk_widget *anchor = app_menu_anchor(ide, menu_index);
    if (anchor) {
        wui_tk_rect2i b = wui_tk_widget_bounds(anchor);
        if (b.width > 0 && b.height > 0) {
            pos = (wui_tk_vec2i){ b.x, b.y + b.height };
        }
    }
    if (wui_tk_yasl_menu_open(ide->window, menu.items, menu.count, pos, menu_action_cb, NULL, ide)) {
        ide->app_menu_active = true;
        wui_tk_yasl_menu_set_escape(ide->window, menu_bar_escape_cb, ide);
    }
}

#undef MENU_ITEM
#undef MENU_SEP
