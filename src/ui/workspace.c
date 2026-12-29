#define _XOPEN_SOURCE 700
#include "ui/workspace.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <yyjson.h>

#include "editor/annotations.h"
#include "editor/document.h"
#include "editor/position.h"
#include "editor/text.h"
#include "editor/vim.h"
#include "ide/project.h"
#include "ide/watcher.h"
#include <wui_tk/custom.h>
#include <wui_tk/file_dialog.h>
#include <wui_tk/platform.h>
#include <poll.h>
#include <yasl/yasl.h>
#include "ui/dispatch.h"
#include "ui/dnd.h"
#include "ui/docking.h"
#include "ui/git_blame.h"
#include "ui/call_preview.h"
#include "ui/git_history.h"
#include "ui/modals.h"
#include "ui/panels.h"
#include "ui/scrollbar.h"
#include "ui/theme_import.h"

static bool is_dir_path(const char *path)
{
    struct stat st;
    return path && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool has_ext_ci(const char *path, const char *ext)
{
    if (!path || !ext) return false;
    size_t pl = strlen(path);
    size_t el = strlen(ext);
    if (pl < el) return false;
    return strcasecmp(path + pl - el, ext) == 0;
}

static const char *basename_of(const char *path)
{
    if (!path) return "Untitled";
    const char *s = strrchr(path, '/');
    return s ? s + 1 : path;
}

static char *read_file_all(const char *path, size_t *out_len)
{
    static const size_t MAX_READ_BYTES = 64u * 1024u * 1024u;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long sz = ftell(f);
    if (sz < 0 || (uint64_t)sz > MAX_READ_BYTES || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    char *buf = malloc((size_t)sz + 1u);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t n = sz > 0 ? fread(buf, 1u, (size_t)sz, f) : 0u;
    bool err = ferror(f) != 0;
    fclose(f);
    if (err) {
        free(buf);
        return NULL;
    }
    buf[n] = '\0';
    if (out_len) *out_len = n;
    return buf;
}

static wsap_pane *pane_create(void)
{
    return calloc(1u, sizeof(wsap_pane));
}

static void release_editor(wui_tk_retired_storage *storage)
{
    wsap_editor_view *view = WUI_TK_CONTAINER_OF(storage, wsap_editor_view, retired);
    wsap_editor_view_destroy(view);
    free(view);
}

static void tab_destroy(wsap_tab *tab)
{
    if (!tab) return;
    wsap_blame_job_release(tab->blame_cache);
    if (tab->editor) {
        wui_tk_widget_destroy(&tab->editor->widget);
        tab->editor->retired.release = release_editor;
        wui_tk_widget_storage_retire(&tab->editor->retired);
    }
    if (tab->term_view) {
        wsap_terminal_view_destroy(tab->term_view);
        free(tab->term_view);
    }
    if (tab->term) {
        wsap_term_destroy(tab->term);
    }
    if (tab->md_view) {
        wsap_md_view_destroy(tab->md_view);
        free(tab->md_view);
    }
    if (tab->img_view) {
        wsap_img_view_destroy(tab->img_view);
        free(tab->img_view);
    }
    if (tab->table_view) {
        wsap_table_view_destroy(tab->table_view);
        free(tab->table_view);
    }
    if (tab->nb_view) {
        wsap_notebook_view_destroy(tab->nb_view);
        free(tab->nb_view);
    }
    if (tab->graph_view) {
        wsap_git_graph_view_destroy(tab->graph_view);
        free(tab->graph_view);
    }
    if (tab->custom_root) {
        wui_tk_widget_destroy(tab->custom_root);
    }
    for (size_t i = 0u; i < tab->lsp_fold_count; i++) {
        free(tab->lsp_folds[i].kind);
    }
    free(tab->lsp_folds);
    tab->dirty_dot = NULL;
    free(tab->title);
    free(tab->path);
    free(tab->untitled_root);
    free(tab);
}

static void pane_destroy(wsap_pane *p)
{
    if (!p) return;
    for (size_t i = 0u; i < p->tab_count; i++) {
        tab_destroy(p->tabs[i]);
    }
    free(p->tabs);
    free(p);
}

static void pane_node_destroy(wsap_pane_node *node)
{
    if (!node) return;
    pane_node_destroy(node->first);
    pane_node_destroy(node->second);
    pane_destroy(node->pane);
    free(node);
}

static bool ide_dnd_hit_test(void *ud, wui_tk_vec2i pos,
                             const wsap_dnd_payload *payload,
                             wsap_dnd_target *out_target);
static void ide_dnd_on_drop(void *ud,
                            const wsap_dnd_payload *payload,
                            const wsap_dnd_target *target);

static bool pane_reserve_one(wsap_pane *p)
{
    if (!p) return false;
    if (p->tab_count < p->tab_cap) return true;
    if (p->tab_cap > SIZE_MAX / 2u / sizeof(*p->tabs)) return false;
    size_t ncap = p->tab_cap ? p->tab_cap * 2u : 8u;
    wsap_tab **nt = realloc(p->tabs, ncap * sizeof(*nt));
    if (!nt) return false;
    p->tabs = nt;
    p->tab_cap = ncap;
    return true;
}

static bool pane_insert_tab(wsap_pane *p, wsap_tab *tab, size_t insert_idx)
{
    if (!p || !tab || !pane_reserve_one(p)) return false;
    if (insert_idx > p->tab_count) insert_idx = p->tab_count;
    if (insert_idx < p->tab_count) {
        memmove(&p->tabs[insert_idx + 1u], &p->tabs[insert_idx],
                (p->tab_count - insert_idx) * sizeof(*p->tabs));
    }
    p->tabs[insert_idx] = tab;
    p->tab_count++;
    p->active_index = insert_idx;
    return true;
}

static bool pane_add_tab(wsap_pane *p, wsap_tab *tab)
{
    if (!p || !tab) return false;
    return pane_insert_tab(p, tab, p->tab_count);
}

static wsap_tab *pane_remove_tab_ptr(wsap_pane *p, size_t idx)
{
    if (!p || idx >= p->tab_count) return NULL;
    wsap_tab *tab = p->tabs[idx];
    if (idx + 1u < p->tab_count) {
        memmove(&p->tabs[idx], &p->tabs[idx + 1u],
                (p->tab_count - idx - 1u) * sizeof(*p->tabs));
    }
    p->tabs[--p->tab_count] = NULL;
    if (p->tab_count == 0u) {
        /* The tab strip and search controls go away with the last tab. */
        *p = (wsap_pane){ .tabs = p->tabs, .tab_cap = p->tab_cap };
    } else if (p->active_index >= p->tab_count) {
        p->active_index = p->tab_count - 1u;
    } else if (idx < p->active_index) {
        p->active_index--;
    }
    return tab;
}

static void detach_tab_widget(wsap_tab *tab)
{
    if (!tab) return;
    wui_tk_widget *w = NULL;
    if (tab->editor) w = &tab->editor->widget;
    else if (tab->term_view) w = &tab->term_view->widget;
    else if (tab->md_view) w = &tab->md_view->widget;
    else if (tab->img_view) w = &tab->img_view->widget;
    else if (tab->table_view) w = &tab->table_view->widget;
    else if (tab->nb_view) w = &tab->nb_view->widget;
    else if (tab->graph_view) w = &tab->graph_view->widget;
    else if (tab->custom_root) w = tab->custom_root;
    if (w && w->parent) {
        wui_tk_widget_remove_child(w->parent, w);
    }
}

static wui_tk_widget *tab_widget(wsap_tab *tab)
{
    if (!tab) return NULL;
    if (tab->editor) return &tab->editor->widget;
    if (tab->term_view) return &tab->term_view->widget;
    if (tab->md_view) return &tab->md_view->widget;
    if (tab->img_view) return &tab->img_view->widget;
    if (tab->table_view) return &tab->table_view->widget;
    if (tab->nb_view) return &tab->nb_view->widget;
    if (tab->graph_view) return &tab->graph_view->widget;
    return tab->custom_root;
}

static void lsp_pool_sync_mirrors(wsap_ide *ide)
{
    if (!ide) return;
    if (ide->lsp_pool_active < WSAP_LSP_POOL_MAX) {
        wsap_lsp_pool_slot *s = &ide->lsp_pool[ide->lsp_pool_active];
        if (s->primary || s->aux) {
            ide->lsp = s->primary;
            ide->lsp_lang = s->lang;
            ide->lsp_name = s->name;
            ide->lsp_root = s->root;
            ide->lsp_initialized = s->initialized;
            ide->lsp_no_inlay = s->no_inlay;
            ide->lsp_no_folding = s->no_folding;
            ide->lsp_aux = s->aux;
            ide->lsp_aux_lang = s->aux ? s->lang : NULL;
            ide->lsp_aux_name = s->aux_name;
            ide->lsp_aux_initialized = s->aux_initialized;
            ide->lsp_aux_no_inlay = s->aux_no_inlay;
            ide->lsp_aux_no_folding = s->aux_no_folding;
            ide->python_venv_active = s->python_venv;
            return;
        }
    }
    ide->lsp = NULL;
    ide->lsp_lang = NULL;
    ide->lsp_name = NULL;
    ide->lsp_root = NULL;
    ide->lsp_initialized = false;
    ide->lsp_no_inlay = false;
    ide->lsp_no_folding = false;
    ide->lsp_aux = NULL;
    ide->lsp_aux_lang = NULL;
    ide->lsp_aux_name = NULL;
    ide->lsp_aux_initialized = false;
    ide->lsp_aux_no_inlay = false;
    ide->lsp_aux_no_folding = false;
    ide->python_venv_active = NULL;
}

static void lsp_pool_stop_slot(wsap_ide *ide, size_t idx)
{
    if (!ide || idx >= WSAP_LSP_POOL_MAX) return;
    wsap_lsp_pool_slot *s = &ide->lsp_pool[idx];
    if (s->primary) {
        if (s->initialized && wsap_lsp_is_alive(s->primary)) {
            (void)wsap_lsp_shutdown(s->primary, NULL, NULL);
            (void)wsap_lsp_poll(s->primary);
        }
        wsap_lsp_destroy(s->primary);
    }
    if (s->aux) {
        if (s->aux_initialized && wsap_lsp_is_alive(s->aux)) {
            (void)wsap_lsp_shutdown(s->aux, NULL, NULL);
            (void)wsap_lsp_poll(s->aux);
        }
        wsap_lsp_destroy(s->aux);
    }
    free(s->lang);
    free(s->name);
    free(s->root);
    free(s->python_venv);
    free(s->aux_name);
    memset(s, 0, sizeof(*s));
    if (idx == ide->lsp_pool_active) {
        ide->inlay_req_tab = NULL;
        ide->inlay_req_due_ms = 0u;
        ide->fold_req_tab = NULL;
        ide->fold_req_due_ms = 0u;
        ide->lsp_pool_active = WSAP_LSP_POOL_MAX;
        lsp_pool_sync_mirrors(ide);
    }
}

static void lsp_pool_stop_all(wsap_ide *ide)
{
    if (!ide) return;
    for (size_t i = 0u; i < WSAP_LSP_POOL_MAX; i++) {
        if (ide->lsp_pool[i].primary || ide->lsp_pool[i].aux || ide->lsp_pool[i].lang) {
            lsp_pool_stop_slot(ide, i);
        }
    }
    ide->lsp_pool_active = WSAP_LSP_POOL_MAX;
    lsp_pool_sync_mirrors(ide);
}

void wsap_ide_restart_lsp(wsap_ide *ide)
{
    if (!ide) return;
    if (ide->lsp_pool_active < WSAP_LSP_POOL_MAX) {
        lsp_pool_stop_slot(ide, ide->lsp_pool_active);
    }
    wsap_ide_ensure_lsp_for_active(ide);
}

static wsap_lsp_pool_slot *lsp_pool_slot_for_lang(wsap_ide *ide, const char *lang)
{
    if (!ide || !lang || !lang[0]) return NULL;
    if (ide->lsp_pool_active < WSAP_LSP_POOL_MAX) {
        wsap_lsp_pool_slot *act = &ide->lsp_pool[ide->lsp_pool_active];
        if (act->lang && strcmp(act->lang, lang) == 0 && (act->primary || act->aux)) {
            return act;
        }
    }
    for (size_t i = 0u; i < WSAP_LSP_POOL_MAX; i++) {
        wsap_lsp_pool_slot *s = &ide->lsp_pool[i];
        if (s->lang && strcmp(s->lang, lang) == 0 && (s->primary || s->aux)) {
            return s;
        }
    }
    return NULL;
}

static const char *lsp_lang_id(enum wsap_lang lang)
{
    switch (lang) {
    case WSAP_LANG_C: return "c";
    case WSAP_LANG_CPP: return "cpp";
    case WSAP_LANG_RUST: return "rust";
    case WSAP_LANG_PYTHON: return "python";
    case WSAP_LANG_GO: return "go";
    case WSAP_LANG_LUA: return "lua";
    case WSAP_LANG_JS: return "javascript";
    case WSAP_LANG_TS: return "typescript";
    case WSAP_LANG_ZIG: return "zig";
    default: return NULL;
    }
}

void wsap_ui_clear_children(wui_tk_widget *parent)
{
    while (parent && parent->first_child) {
        wui_tk_widget_destroy(parent->first_child);
    }
}

static void dap_on_evaluate_cb(const char *expr, const char *result,
                               bool failed, void *ud);

static const wsap_dock_slot default_dock[WSAP_PANEL_COUNT] = {
    [WSAP_PANEL_FILES] = WSAP_DOCK_LEFT,
    [WSAP_PANEL_SEARCH] = WSAP_DOCK_LEFT,
    [WSAP_PANEL_GIT] = WSAP_DOCK_LEFT,
    [WSAP_PANEL_OUTLINE] = WSAP_DOCK_LEFT,
    [WSAP_PANEL_ROOTS] = WSAP_DOCK_LEFT,
    [WSAP_PANEL_PROBLEMS] = WSAP_DOCK_BOTTOM,
    [WSAP_PANEL_TERMINAL] = WSAP_DOCK_BOTTOM,
    [WSAP_PANEL_DEBUG] = WSAP_DOCK_BOTTOM,
    [WSAP_PANEL_CONSOLE] = WSAP_DOCK_BOTTOM,
    [WSAP_PANEL_DIAGNOSTICS] = WSAP_DOCK_RIGHT,
    [WSAP_PANEL_CALL_HIERARCHY] = WSAP_DOCK_RIGHT,
};

static void init_dock_layout(wsap_ide *ide)
{
    memset(ide->dock_panel_count, 0, sizeof(ide->dock_panel_count));
    for (int id = 0; id < WSAP_PANEL_COUNT; ++id) {
        int d = default_dock[id];
        ide->dock_panels[d][ide->dock_panel_count[d]++] = (wsap_dock_panel_id)id;
    }
    ide->top_dock_open = false;
    ide->top_dock_height = WSAP_BOTTOM_DOCK_DEFAULT_HEIGHT;
    ide->left_panel = WSAP_LEFT_PROJECT;
    ide->right_panel = WSAP_RIGHT_DIAGNOSTICS;
    ide->bottom_panel = WSAP_BOTTOM_TERMINAL;
    ide->dock_active_panel[WSAP_DOCK_LEFT] = WSAP_PANEL_FILES;
    ide->dock_active_panel[WSAP_DOCK_RIGHT] = WSAP_PANEL_DIAGNOSTICS;
    ide->dock_active_panel[WSAP_DOCK_BOTTOM] = WSAP_PANEL_TERMINAL;
    ide->active_dock = WSAP_DOCK_LEFT;
    ide->focused_dock = -1;
}

bool wsap_ide_init(wsap_ide *ide, bool headless)
{
    if (!ide) return false;
    memset(ide, 0, sizeof(*ide));
    ide->headless = headless;
    ide->term_wake_rd = -1;
    ide->term_wake_wr = -1;
    if (!wsap_panels_init(ide)) return false;
    wsap_git_init();
    wsap_settings_init_defaults(&ide->settings);
    wsap_settings_load(&ide->settings);
    ide->show_fps = ide->settings.show_fps_overlay;
    ide->installed_themes = wsap_theme_library_load();
    ide->theme = wsap_theme_resolve(ide->installed_themes, ide->settings.theme_name);
    ide->keymap = wsap_keymap_create();
    if (ide->keymap) {
        char err[256] = { 0 };
        wsap_keymap_load_defaults(ide->keymap, err, sizeof(err));
        char *ukm = wsap_settings_keymap_path();
        if (ukm) {
            wsap_keymap_load_file(ide->keymap, ukm, true, err, sizeof(err));
            free(ukm);
        }
    }
    ide->project = wsap_project_create();
    ide->watcher = wsap_watcher_create();
    ide->icon_cache = wsap_icon_cache_create();
    if (ide->settings.icon_pack && ide->settings.icon_pack[0]) {
        ide->icon_pack = wsap_icon_pack_load(ide->settings.icon_pack, ide->settings.dark_mode);
        if (ide->icon_pack && ide->icon_cache) {
            wsap_icon_cache_set_pack(ide->icon_cache, ide->icon_pack);
        }
    }
    wsap_search_history_init(&ide->search_history);
    ide->buffer_search_query = strdup("");
    wsap_tasks_init(&ide->tasks);
    wsap_toolchains_init(&ide->toolchains);
    wsap_toolchains_detect(&ide->toolchains);
    wsap_dap_callbacks dap_cbs = {
        .on_evaluate = dap_on_evaluate_cb,
        .user_data = ide,
    };
    ide->dap = wsap_dap_create(&dap_cbs);

    ide->pane_root = calloc(1u, sizeof(*ide->pane_root));
    if (!ide->pane_root || !ide->buffer_search_query) {
        wsap_ide_destroy(ide);
        return false;
    }
    ide->pane_root->pane = pane_create();
    if (!ide->pane_root->pane) {
        wsap_ide_destroy(ide);
        return false;
    }
    ide->active_pane = ide->pane_root->pane;
    init_dock_layout(ide);
    ide->focus_part = WSAP_FOCUS_EDITOR;
    ide->lsp_pool_active = WSAP_LSP_POOL_MAX;
    for (size_t i = 0u; i < WSAP_LSP_POOL_MAX; i++) {
        ide->lsp_pool_cb_ctx[i][0] = (wsap_lsp_slot_cb_ctx){ ide, i, false };
        ide->lsp_pool_cb_ctx[i][1] = (wsap_lsp_slot_cb_ctx){ ide, i, true };
    }
    ide->dnd = calloc(1u, sizeof(*ide->dnd));
    if (ide->dnd) {
        wsap_dnd_callbacks cbs = {
            .ud = ide,
            .hit_test = ide_dnd_hit_test,
            .on_drop = ide_dnd_on_drop,
        };
        wsap_dnd_init(ide->dnd, &cbs);
        wsap_dnd_set_theme(ide->dnd, ide->theme, ide->fonts);
        wsap_dnd_set_icon_cache(ide->dnd, ide->icon_cache);
    }
    return true;
}

static void fmt_save_clear_pending(wsap_ide *ide);

static void destroy_terminal_side(wsap_ide *ide, wsap_terminal_view **view, struct wsap_term **term)
{
    if (*view) {
        if (ide->ctx_term_view == *view) ide->ctx_term_view = NULL;
        wui_tk_widget *w = &(*view)->widget;
        if (w->parent) wui_tk_widget_remove_child(w->parent, w);
        wsap_terminal_view_destroy(*view);
        free(*view);
        *view = NULL;
    }
    if (*term) {
        wsap_term_destroy(*term);
        *term = NULL;
    }
}

static void destroy_dock_terminal(wsap_ide *ide, wsap_dock_terminal *dt)
{
    destroy_terminal_side(ide, &dt->view, &dt->term);
    destroy_terminal_side(ide, &dt->split_view, &dt->split_term);
}

void wsap_ide_destroy(wsap_ide *ide)
{
    if (!ide) return;
    /* Pending callbacks can run while the language servers shut down. */
    fmt_save_clear_pending(ide);
    ide->save_all_active = false;
    wsap_ide_cancel_save_as(ide);
    lsp_pool_stop_all(ide);
    wsap_dispatch_cleanup_ide(ide);
    wsap_panels_cleanup(ide);
    if (ide->dnd) {
        wsap_dnd_destroy(ide->dnd);
        free(ide->dnd);
        ide->dnd = NULL;
    }
    wsap_dock_anim_destroy(ide->dock_anim_host);
    ide->dock_anim_host = NULL;
    if (ide->dev_overlay_host) {
        if (ide->dev_overlay_host->impl.surface) {
            wui_tk_surface_remove_overlay(ide->dev_overlay_host->impl.surface, ide->dev_overlay_host);
        }
        wui_tk_widget_destroy(ide->dev_overlay_host);
        ide->dev_overlay_host = NULL;
    }
    for (size_t i = 0u; i < ide->dock_term_count; i++) {
        destroy_dock_terminal(ide, &ide->dock_terms[i]);
    }
    free(ide->dock_terms);
    ide->dock_terms = NULL;
    ide->dock_term_count = 0u;
    ide->dock_term_cap = 0u;
    ide->dock_term_active = 0u;
    ide->dock_term = NULL;
    ide->dock_term_view = NULL;
    if (ide->panes_host) {
        /* Detach tab widgets before destroying the widget tree so tab_destroy frees them once. */
        wsap_pane_node *stack[64];
        size_t sp = 0u;
        if (ide->pane_root) stack[sp++] = ide->pane_root;
        while (sp > 0u) {
            wsap_pane_node *n = stack[--sp];
            if (n->pane) {
                for (size_t i = 0u; i < n->pane->tab_count; i++) {
                    detach_tab_widget(n->pane->tabs[i]);
                }
            }
            if (n->first && sp < 64u) stack[sp++] = n->first;
            if (n->second && sp < 64u) stack[sp++] = n->second;
        }
    }
    wsap_modals_destroy_overlays(ide);
    for (int i = 0; i < WSAP_PANEL_COUNT; i++) {
        wsap_dock_anim_destroy(ide->floating[i].anim_host);
        if (ide->floating[i].root) wui_tk_widget_destroy(ide->floating[i].root);
    }
    if (ide->ui_root) {
        wui_tk_widget_destroy(ide->ui_root);
        ide->ui_root = NULL;
    }
    pane_node_destroy(ide->pane_root);
    ide->pane_root = NULL;
    ide->active_pane = NULL;
    /* All terminal worker threads were joined above; detach and close wakeup fd now. */
    if (ide->term_wake_watch > 0 && ide->loop) {
        yasl_loop_del_fd(ide->loop, ide->term_wake_watch);
        ide->term_wake_watch = 0;
    }
    if (ide->term_wake_ready) {
        wui_tk_proc_eventfd_close(ide->term_wake_rd, ide->term_wake_wr);
        ide->term_wake_rd = -1;
        ide->term_wake_wr = -1;
        ide->term_wake_ready = false;
    }

    for (size_t i = 0u; i < ide->nav_count; i++) free(ide->nav_hist[i].path);
    free(ide->nav_hist);
    for (size_t i = 0u; i < ide->closed_count; i++) free(ide->closed_tabs[i].path);
    free(ide->closed_tabs);
    wsap_search_project_hits_free(ide->project_hits, ide->project_hit_count);
    wsap_search_history_clear(&ide->search_history);
    free(ide->buffer_search_query);
    for (size_t i = 0u; i < ide->picker_count; i++) {
        free(ide->picker_items[i].label);
        free(ide->picker_items[i].detail);
        free(ide->picker_items[i].payload);
    }
    free(ide->picker_items);
    if (ide->dap) wsap_dap_destroy(ide->dap);
    wsap_blame_job_release(ide->blame_job);
    wsap_history_clear(ide);
    wsap_call_preview_cancel(ide, NULL);
    if (ide->git) wsap_git_close(ide->git);
    wsap_tasks_free(&ide->tasks);
    wsap_toolchains_free(&ide->toolchains);
    wsap_symbol_index_destroy(ide->sym_index);
    ide->sym_index = NULL;
    wsap_watcher_destroy(ide->watcher);
    ide->watcher = NULL;
    wsap_project_destroy(ide->project);
    wsap_keymap_destroy(ide->keymap);
    wsap_settings_clear(&ide->settings);
    wsap_theme_entries_free(ide->installed_themes);
    ide->installed_themes = NULL;
    wsap_icon_install_job *ijob = ide->icon_install_job;
    ide->icon_install_job = NULL;
    if (ijob) wsap_icon_pack_install_destroy(ijob);
    wsap_icon_cache_set_pack(ide->icon_cache, NULL);
    wsap_icon_pack_destroy(ide->icon_pack);
    ide->icon_pack = NULL;
    wsap_icon_cache_destroy(ide->icon_cache);
    ide->icon_cache = NULL;
    if (ide->has_css_sheet) {
        wui_tk_css_sheet_destroy(&ide->css_sheet);
        ide->has_css_sheet = false;
    }
    wsap_git_shutdown();
}

static wsap_tab *pane_active_tab(const wsap_pane *pane)
{
    if (!pane || pane->tab_count == 0u) return NULL;
    return pane->tabs[pane->active_index < pane->tab_count ? pane->active_index : 0u];
}

wsap_tab *wsap_ide_active_tab(const wsap_ide *ide)
{
    return ide ? pane_active_tab(ide->active_pane) : NULL;
}

static wsap_focus_part tab_focus_part(const wsap_tab *tab)
{
    if (!tab) return WSAP_FOCUS_EDITOR;
    switch (tab->kind) {
    case WSAP_ITEM_TERMINAL: return WSAP_FOCUS_TERMINAL;
    case WSAP_ITEM_MARKDOWN: return WSAP_FOCUS_MARKDOWN;
    case WSAP_ITEM_IMAGE:
    case WSAP_ITEM_SVG: return WSAP_FOCUS_IMAGE;
    case WSAP_ITEM_TABLE: return WSAP_FOCUS_TABLE;
    case WSAP_ITEM_NOTEBOOK: return WSAP_FOCUS_NOTEBOOK;
    case WSAP_ITEM_GIT_GRAPH: return WSAP_FOCUS_GIT_GRAPH;
    case WSAP_ITEM_SETTINGS: return WSAP_FOCUS_SETTINGS;
    case WSAP_ITEM_KEYMAP: return WSAP_FOCUS_KEYMAP;
    default: return WSAP_FOCUS_EDITOR;
    }
}

void wsap_ide_focus_active_content(wsap_ide *ide)
{
    if (!ide) return;
    wsap_tab *tab = wsap_ide_active_tab(ide);
    ide->focused_dock = -1;
    ide->focus_part = tab_focus_part(tab);
    wui_tk_widget_focus(tab ? tab_widget(tab) : ide->panes_host);
}

wsap_editor_view *wsap_ide_active_editor(const wsap_ide *ide)
{
    wsap_tab *t = wsap_ide_active_tab(ide);
    return (t && (t->kind == WSAP_ITEM_EDITOR || t->kind == WSAP_ITEM_DIFF)) ? t->editor : NULL;
}

static const struct editor_document *find_open_doc_in_pane(const wsap_pane *pane,
                                                            const char *path)
{
    for (size_t i = 0; pane && i < pane->tab_count; i++) {
        const wsap_tab *tab = pane->tabs[i];
        if (!tab || tab->kind != WSAP_ITEM_EDITOR || !tab->editor) continue;
        const char *name = editor_document_path(tab->editor->doc);
        if (name && !strcmp(name, path)) return tab->editor->doc;
    }
    return NULL;
}

static const struct editor_document *find_open_doc_in_node(const wsap_pane_node *node,
                                                            const wsap_pane *skip, const char *path)
{
    if (!node) return NULL;
    if (node->pane)
        return node->pane == skip ? NULL : find_open_doc_in_pane(node->pane, path);
    const struct editor_document *hit = find_open_doc_in_node(node->first, skip, path);
    return hit ? hit : find_open_doc_in_node(node->second, skip, path);
}

const struct editor_document *wsap_ide_find_open_document(const wsap_ide *ide, const char *path)
{
    if (!ide || !path || !*path) return NULL;
    const struct editor_document *hit = find_open_doc_in_pane(ide->active_pane, path);
    return hit ? hit : find_open_doc_in_node(ide->pane_root, ide->active_pane, path);
}

struct wsap_term *wsap_ide_active_term(const wsap_ide *ide)
{
    wsap_terminal_view *view = wsap_ide_active_term_view(ide);
    return view ? view->term : NULL;
}

wsap_terminal_view *wsap_ide_active_term_view(const wsap_ide *ide)
{
    if (ide && wsap_dock_is_open(ide, ide->focused_dock) &&
        ide->dock_active_panel[ide->focused_dock] == WSAP_PANEL_TERMINAL) {
        return ide->dock_term_view;
    }
    wsap_tab *t = wsap_ide_active_tab(ide);
    if (t && t->kind == WSAP_ITEM_TERMINAL && t->term_view) return t->term_view;
    return ide ? ide->dock_term_view : NULL;
}

void wsap_ide_show_toast(wsap_ide *ide, const char *msg, const char *action_name)
{
    if (!ide) return;
    ide->blame_status_line = 0;
    snprintf(ide->toast_text, sizeof(ide->toast_text), "%s", msg ? msg : "");
    snprintf(ide->toast_action_name, sizeof(ide->toast_action_name), "%s",
             action_name ? action_name : "");
    snprintf(ide->last_status_msg, sizeof(ide->last_status_msg), "%s", msg ? msg : "");
    ide->toast_until_ms = !ide->toast_text[0] ? 0u :
        ide->window ? wui_tk_yasl_window_frame_time_ms(ide->window) + 4000u : 1u;
    if (ide->toast_overlay) {
        wsap_modals_refresh_toast(ide);
    }
    wsap_ide_update_statusbar(ide);
}

static void sync_active_dock_term(wsap_ide *ide)
{
    if (!ide) return;
    if (!ide->dock_terms || ide->dock_term_count == 0u) {
        ide->dock_term_active = 0u;
        ide->dock_term = NULL;
        ide->dock_term_view = NULL;
        return;
    }
    if (ide->dock_term_active >= ide->dock_term_count) {
        ide->dock_term_active = ide->dock_term_count - 1u;
    }
    wsap_dock_terminal *dt = &ide->dock_terms[ide->dock_term_active];
    if (dt->active_side == 1u && dt->split_term && dt->split_view) {
        ide->dock_term = dt->split_term;
        ide->dock_term_view = dt->split_view;
        wsap_terminal_view_set_active(dt->view, false);
        wsap_terminal_view_set_active(dt->split_view, true);
    } else {
        dt->active_side = 0u;
        ide->dock_term = dt->term;
        ide->dock_term_view = dt->view;
        if (dt->view) wsap_terminal_view_set_active(dt->view, true);
        if (dt->split_view) wsap_terminal_view_set_active(dt->split_view, false);
    }
}

static wui_tk_widget *dock_widget_for(const wsap_ide *ide, int dock)
{
    if (!ide) return NULL;
    switch (dock) {
    case WSAP_DOCK_LEFT: return ide->dock_left;
    case WSAP_DOCK_RIGHT: return ide->dock_right;
    case WSAP_DOCK_BOTTOM: return ide->dock_bottom;
    case WSAP_DOCK_TOP: return ide->dock_top;
    default: return wsap_is_float(dock) ? ide->floating[dock - WSAP_DOCK_COUNT].root : NULL;
    }
}

wui_tk_widget *wsap_dock_body_for(const wsap_ide *ide, int dock)
{
    if (!ide) return NULL;
    switch (dock) {
    case WSAP_DOCK_LEFT: return ide->dock_left_body;
    case WSAP_DOCK_RIGHT: return ide->dock_right_body;
    case WSAP_DOCK_BOTTOM: return ide->dock_bottom_body;
    case WSAP_DOCK_TOP: return ide->dock_top_body;
    default: return wsap_is_float(dock) ? ide->floating[dock - WSAP_DOCK_COUNT].body : NULL;
    }
}

static bool *dock_open_flag(wsap_ide *ide, int dock)
{
    if (!ide) return NULL;
    switch (dock) {
    case WSAP_DOCK_LEFT: return &ide->settings.left_dock_open;
    case WSAP_DOCK_RIGHT: return &ide->settings.right_dock_open;
    case WSAP_DOCK_BOTTOM: return &ide->settings.bottom_dock_open;
    case WSAP_DOCK_TOP: return &ide->top_dock_open;
    default: return NULL;
    }
}

bool wsap_dock_is_open(const wsap_ide *ide, int dock)
{
    if (!ide) return false;
    if (wsap_is_float(dock)) return ide->dock_panel_count[dock] > 0u;
    if (ide->zoomed) return false;
    switch (dock) {
    case WSAP_DOCK_LEFT: return ide->settings.left_dock_open;
    case WSAP_DOCK_RIGHT: return ide->settings.right_dock_open;
    case WSAP_DOCK_BOTTOM: return ide->settings.bottom_dock_open;
    case WSAP_DOCK_TOP: return ide->top_dock_open;
    default: return false;
    }
}

static void sync_legacy_panel_enum(wsap_ide *ide, wsap_dock_panel_id panel_id)
{
    if (!ide) return;
    switch (panel_id) {
    case WSAP_PANEL_FILES: ide->left_panel = WSAP_LEFT_PROJECT; break;
    case WSAP_PANEL_SEARCH: ide->left_panel = WSAP_LEFT_SEARCH; break;
    case WSAP_PANEL_GIT: ide->left_panel = WSAP_LEFT_GIT; break;
    case WSAP_PANEL_OUTLINE: ide->left_panel = WSAP_LEFT_OUTLINE; break;
    case WSAP_PANEL_ROOTS: ide->left_panel = WSAP_LEFT_WORKSPACES; break;
    case WSAP_PANEL_PROBLEMS: ide->bottom_panel = WSAP_BOTTOM_PROBLEMS; break;
    case WSAP_PANEL_TERMINAL: ide->bottom_panel = WSAP_BOTTOM_TERMINAL; break;
    case WSAP_PANEL_DEBUG: ide->bottom_panel = WSAP_BOTTOM_DEBUG; break;
    case WSAP_PANEL_CONSOLE: ide->bottom_panel = WSAP_BOTTOM_CONSOLE; break;
    case WSAP_PANEL_DIAGNOSTICS: ide->right_panel = WSAP_RIGHT_DIAGNOSTICS; break;
    case WSAP_PANEL_CALL_HIERARCHY: ide->right_panel = WSAP_RIGHT_CALL_HIERARCHY; break;
    default: break;
    }
}

const char *wsap_dock_panel_title(wsap_dock_panel_id panel_id)
{
    switch (panel_id) {
    case WSAP_PANEL_FILES: return "Files";
    case WSAP_PANEL_SEARCH: return "Search";
    case WSAP_PANEL_GIT: return "Git";
    case WSAP_PANEL_OUTLINE: return "Outline";
    case WSAP_PANEL_ROOTS: return "Roots";
    case WSAP_PANEL_PROBLEMS: return "Problems";
    case WSAP_PANEL_TERMINAL: return "Terminal";
    case WSAP_PANEL_DEBUG: return "Debug";
    case WSAP_PANEL_CONSOLE: return "Console";
    case WSAP_PANEL_DIAGNOSTICS: return "Diagnostics";
    case WSAP_PANEL_CALL_HIERARCHY: return "Call Hierarchy";
    default: return "Panel";
    }
}

int wsap_ide_dock_of_panel(const wsap_ide *ide, wsap_dock_panel_id panel_id)
{
    if (!ide) return -1;
    for (int d = 0; d < WSAP_DOCK_CAP; d++) {
        for (size_t i = 0u; i < ide->dock_panel_count[d]; i++) {
            if (ide->dock_panels[d][i] == panel_id) {
                return d;
            }
        }
    }
    return -1;
}

static bool find_dock_panel(const wsap_ide *ide, wsap_dock_panel_id panel_id,
                            int *out_dock, size_t *out_idx)
{
    if (!ide) return false;
    for (int d = 0; d < WSAP_DOCK_CAP; d++) {
        for (size_t i = 0u; i < ide->dock_panel_count[d]; i++) {
            if (ide->dock_panels[d][i] == panel_id) {
                if (out_dock) *out_dock = d;
                if (out_idx) *out_idx = i;
                return true;
            }
        }
    }
    return false;
}

uint64_t wsap_ide_tick_dock_anims(wsap_ide *ide, uint64_t now_ms)
{
    if (!ide) return 0u;
    uint32_t t = (uint32_t)now_ms;
    bool any_active = false, relayout = false;
    for (int d = 0; d < WSAP_DOCK_COUNT; d++) {
        wui_tk_widget *dock = dock_widget_for(ide, d);
        bool want = wsap_dock_is_open(ide, d);
        if (!ide->dock_anim_inited) {
            ide->dock_open_target[d] = want;
            ide->dock_anim_progress[d] = want ? 1.0f : 0.0f;
            ide->dock_anim_active[d] = false;
            wui_tk_scalar_anim_retarget(&ide->dock_anim[d], want ? 1.0f : 0.0f,
                                        t, 0u, WUI_TK_EASING_OUT_EXPO);
            continue;
        }
        if (want != ide->dock_open_target[d]) {
            ide->dock_open_target[d] = want;
            ide->dock_anim_active[d] = true;
            if (dock) wui_tk_widget_set_hidden(dock, false);
            wui_tk_scalar_anim_retarget(&ide->dock_anim[d], want ? 1.0f : 0.0f,
                                        t, want ? 200u : 160u, WUI_TK_EASING_OUT_EXPO);
        }
        if (!ide->dock_anim_active[d]) continue;
        float p = wui_tk_scalar_anim_sample(&ide->dock_anim[d], t);
        if (p < 0.0f) p = 0.0f;
        if (p > 1.0f) p = 1.0f;
        bool changed = ide->dock_anim_progress[d] != p;
        ide->dock_anim_progress[d] = p;
        if (wui_tk_scalar_anim_is_active(&ide->dock_anim[d], t)) {
            if (dock) wui_tk_widget_set_hidden(dock, false);
            any_active = true;
        } else {
            ide->dock_anim_active[d] = false;
            if (dock && !want) wui_tk_widget_set_hidden(dock, true);
        }
        if (changed || !ide->dock_anim_active[d]) {
            relayout = true;
            if (d == WSAP_DOCK_TOP || d == WSAP_DOCK_BOTTOM)
                wui_tk_widget_invalidate_flags(ide->center_area, WUI_TK_WIDGET_INVALIDATE_LAYOUT);
        }
    }
    if (relayout) {
        wsap_ide_sync_dock_sizes(ide);
        if (ide->dock_anim_host)
            wui_tk_widget_invalidate_flags(ide->dock_anim_host, WUI_TK_WIDGET_INVALIDATE_PAINT);
    }
    ide->dock_anim_inited = true;
    return any_active ? now_ms : 0u;
}

typedef struct dock_anim_widget {
    wui_tk_widget widget;
    wsap_ide *ide;
    int slot; /* The main window shares one overlay across all four edges. */
    float tab_fade[WSAP_DOCK_COUNT];
} dock_anim_widget;

static wui_tk_vec2f dock_anim_measure(const wui_tk_widget *w, wui_tk_constraintsf c)
{
    (void)w;
    return c.max;
}

/* Fade the composed dock in one pass so child styles, including independent
 * hover and press transitions, survive the entire slide. */
static void paint_dock_fade(const wui_tk_widget *host, wui_tk_paint_context *paint,
                            wui_tk_widget *target, wui_tk_color color, float fade)
{
    if (!target || wui_tk_widget_is_hidden(target) || fade <= 0) return;
    wui_tk_rect2i bounds = wui_tk_widget_bounds(target);
    bounds.x -= host->bounds.x;
    bounds.y -= host->bounds.y;
    color.a = (uint8_t)lroundf(255.0f * fminf(1.0f, fade));
    if (color.a) wui_tk_paint_rect(paint, bounds, color);
}

static void dock_anim_paint(const wui_tk_widget *w, wui_tk_paint_context *paint)
{
    const dock_anim_widget *dw = (const dock_anim_widget *)w;
    wsap_ide *ide = dw->ide;
    if (!ide || !ide->theme) return;
    bool floating = wsap_is_float(dw->slot);
    int count = floating ? 1 : WSAP_DOCK_COUNT;
    for (int i = 0; i < count; ++i) {
        int d = floating ? dw->slot : i;
        bool sliding = !floating && ide->dock_anim_active[d];
        if (!sliding && dw->tab_fade[i] <= 0.0f) continue;
        wui_tk_widget *dock = dock_widget_for(ide, d);
        if (!dock || wui_tk_widget_is_hidden(dock)) continue;
        if (sliding) {
            paint_dock_fade(w, paint, dock, ide->theme->bg, 1.0f - ide->dock_anim_progress[d]);
        } else {
            wui_tk_widget *body = wsap_dock_body_for(ide, d);
            if (body) paint_dock_fade(w, paint, body->last_child, ide->theme->panel, dw->tab_fade[i]);
        }
    }
}

static bool never_hit_test(const wui_tk_widget *w, wui_tk_vec2f p)
{
    (void)w;
    (void)p;
    return false;
}

static uint64_t dock_anim_tick(wui_tk_widget *w, uint64_t now_ms)
{
    dock_anim_widget *dw = (dock_anim_widget *)w;
    return wsap_is_float(dw->slot) ? 0u : wsap_ide_tick_dock_anims(dw->ide, now_ms);
}

static const wui_tk_widget_ops DOCK_ANIM_OPS = {
    .name = "wsap_dock_anim_host",
    .measure = dock_anim_measure,
    .paint_px = dock_anim_paint,
    .hit_test = never_hit_test,
    .tick = dock_anim_tick,
};

wui_tk_widget *wsap_dock_anim_create(wsap_ide *ide, int slot)
{
    dock_anim_widget *dw = calloc(1, sizeof(*dw));
    if (!dw) return NULL;
    wui_tk_widget_init(&dw->widget, &DOCK_ANIM_OPS, NULL);
    dw->widget.impl.owns_storage = true;
    wui_tk_widget_set_pointer_transparent(&dw->widget, true);
    wui_tk_widget_set_accessibility_ignored(&dw->widget, true);
    dw->ide = ide;
    dw->slot = slot;
    return &dw->widget;
}

void wsap_dock_anim_destroy(wui_tk_widget *host)
{
    if (!host) return;
    if (host->impl.surface) wui_tk_surface_remove_overlay(host->impl.surface, host);
    wui_tk_widget_destroy(host);
}

void wsap_dock_set_tab_fade(wsap_ide *ide, int slot, float fade)
{
    if (slot < 0 || slot >= WSAP_DOCK_CAP) return;
    bool floating = wsap_is_float(slot);
    wui_tk_widget *host = floating ? ide->floating[slot - WSAP_DOCK_COUNT].anim_host
                                  : ide->dock_anim_host;
    if (!host) return;
    dock_anim_widget *dw = (dock_anim_widget *)host;
    float *current = &dw->tab_fade[floating ? 0 : slot];
    if (*current == fade) return;
    *current = fade;
    wui_tk_widget_invalidate_flags(host, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

static wui_tk_vec2f dirty_dot_measure(const wui_tk_widget *w, wui_tk_constraintsf c)
{
    (void)w;
    (void)c;
    return (wui_tk_vec2f){ 8, 8 };
}

static void dirty_dot_paint(const wui_tk_widget *w, wui_tk_canvas *canvas)
{
    const wsap_ide *ide = w->userdata;
    wui_tk_rect2f b = canvas->bounds;
    if (b.width <= 0 || b.height <= 0) return;
    wui_tk_color accent = ide && ide->theme ? ide->theme->accent : wui_tk_rgb(97, 175, 239);
    (void)wui_tk_canvas_circle(canvas, (wui_tk_vec2f){ b.width / 2, b.height / 2 }, 3, accent);
}

static const wui_tk_widget_ops DIRTY_DOT_OPS = {
    .name = "wsap_dirty_dot",
    .measure = dirty_dot_measure,
    .hit_test = never_hit_test,
    .paint = dirty_dot_paint,
};

static wui_tk_widget *dirty_dot_new(wsap_ide *ide, wui_tk_widget *parent)
{
    wui_tk_widget *dot = calloc(1u, sizeof(*dot));
    if (!dot) return NULL;
    wui_tk_widget_init(dot, &DIRTY_DOT_OPS, ide);
    dot->impl.owns_storage = true;
    wui_tk_widget_set_pointer_transparent(dot, true);
    wui_tk_widget_set_accessibility_ignored(dot, true);
    wui_tk_widget_set_class(dot, "ide-tab-dirty");
    if (parent && !wui_tk_widget_add_child(parent, dot)) {
        wui_tk_widget_destroy(dot);
        return NULL;
    }
    return dot;
}

typedef struct dev_overlay_widget {
    wui_tk_widget widget;
    wsap_ide *ide;
} dev_overlay_widget;

static wui_tk_vec2f dev_overlay_measure(const wui_tk_widget *w, wui_tk_constraintsf c)
{
    (void)w;
    return c.max;
}

static void dev_overlay_draw_line(wui_tk_canvas *canvas, wui_tk_rect2f box,
                                  const char *text, wui_tk_color color, uint32_t weight)
{
    wui_tk_text_spec font = { .role = WUI_TK_FONT_MONO, .weight = weight, .size = 10.5f };
    wui_tk_canvas_text(canvas, box, wui_tk_cstr(text), color, font);
}

static void dev_overlay_draw_card(const wsap_ide *ide, wui_tk_canvas *canvas, wui_tk_rect2f card)
{
    const wsap_theme *th = ide->theme;
    bool dark = !th || th->dark;
    wui_tk_rect2f shadow = card;
    shadow.y += 3;
    wui_tk_canvas_shadow(canvas, shadow, 6, 10, wui_tk_rgba(0, 0, 0, dark ? 110u : 56u));
    wui_tk_color bg = th ? th->surface : wui_tk_rgb(33, 37, 43);
    bg.a = 242u;
    wui_tk_color border = th ? th->border : wui_tk_rgb(62, 68, 81);
    wui_tk_canvas_rounded_rect(canvas, card, 6, bg);
    wui_tk_canvas_stroke(canvas, card, 6, 1, border);
}

static uint64_t wsap_mono_now_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0u;
    }
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static void fps_note_input_event(wsap_ide *ide)
{
    if (!ide || !ide->show_fps) return;
    if (ide->fps_input_await_present || ide->fps_input_await_screen) return;
    uint64_t now_ns = wsap_mono_now_ns();
    if (now_ns == 0u) return;
    ide->fps_input_pending_ns = now_ns;
    ide->fps_input_await_present = true;
    ide->fps_input_await_screen = true;
}

static int cmp_float_asc(const void *a, const void *b)
{
    float fa = *(const float *)a;
    float fb = *(const float *)b;
    return (fa > fb) - (fa < fb);
}

static float sample_proc_rss_mib(void)
{
    FILE *fp = fopen("/proc/self/statm", "r");
    if (!fp) return 0.0f;
    unsigned long size_pages = 0ul, rss_pages = 0ul;
    int got = fscanf(fp, "%lu %lu", &size_pages, &rss_pages);
    fclose(fp);
    (void)size_pages;
    if (got != 2) return 0.0f;
    long page_sz = sysconf(_SC_PAGESIZE);
    if (page_sz <= 0) page_sz = 4096;
    return (float)((double)rss_pages * (double)page_sz / (1024.0 * 1024.0));
}

void wsap_ide_reset_frame_stats(wsap_ide *ide)
{
    if (!ide) return;
    memset(ide->fps_samples, 0, sizeof(ide->fps_samples));
    ide->fps_sample_count = 0u;
    ide->fps_sample_idx = 0u;
    ide->fps_last_frame_ms = 0u;
    ide->fps_last_frame_ns = 0u;
    ide->fps_reset_ns = wsap_mono_now_ns();
    ide->fps_total_frames = 0u;
    ide->fps_slow_frames = 0u;
    ide->fps_cur = 0.0f;
    ide->fps_avg_ms = 0.0f;
    ide->fps_max_ms = 0.0f;
    ide->fps_p99_ms = 0.0f;
    ide->fps_one_pct_low = 0.0f;
    ide->fps_jitter_ms = 0.0f;
    ide->fps_cpu_ms = 0.0f;
    ide->fps_gpu_ms = 0.0f;
    ide->fps_gpu_valid = false;
    ide->fps_display_ms = 0.0f;
    ide->fps_present_ms = 0.0f;
    ide->fps_input_pending_ns = 0u;
    ide->fps_input_await_present = false;
    ide->fps_input_await_screen = false;
    ide->fps_input_present_ms = 0.0f;
    ide->fps_input_present_valid = false;
    ide->fps_input_screen_ms = 0.0f;
    ide->fps_input_screen_valid = false;
    ide->debug_stats_reset = false;
    if (ide->dev_overlay_host) {
        wui_tk_widget_invalidate_flags(ide->dev_overlay_host,
                                       WUI_TK_WIDGET_INVALIDATE_PAINT);
        if (ide->dev_overlay_host->impl.surface) {
            wui_tk_surface_request_frame(ide->dev_overlay_host->impl.surface);
        }
    }
}

void wsap_ide_apply_fps_overlay_settings(wsap_ide *ide)
{
    if (!ide) return;
    ide->show_fps = ide->settings.show_fps_overlay;
    ide->dev_overlay_prev_visible = ide->show_fps || ide->show_inspector;
    if (ide->show_fps && ide->fps_reset_ns == 0u) {
        ide->fps_reset_ns = wsap_mono_now_ns();
    }
    if (ide->dev_overlay_host) {
        wui_tk_widget_invalidate_flags(ide->dev_overlay_host,
                                       WUI_TK_WIDGET_INVALIDATE_PAINT);
        if (ide->dev_overlay_host->impl.surface) {
            wui_tk_surface_request_frame(ide->dev_overlay_host->impl.surface);
        }
    }
}

static void dev_overlay_draw_sparkline(const wsap_ide *ide, wui_tk_canvas *canvas,
                                       wui_tk_rect2f box)
{
    const wsap_theme *th = ide->theme;
    wui_tk_color track_bg = th ? th->panel : wui_tk_rgb(24, 27, 32);
    wui_tk_color border = th ? th->border : wui_tk_rgb(62, 68, 81);
    wui_tk_color col_ok = th ? th->git_added : wui_tk_rgb(102, 194, 124);
    wui_tk_color col_warn = th ? th->warning : wui_tk_rgb(229, 192, 123);
    wui_tk_color col_bad = th ? th->error : wui_tk_rgb(224, 108, 117);
    wui_tk_canvas_rounded_rect(canvas, box, 2, track_bg);
    wui_tk_canvas_stroke(canvas, box, 2, 1, border);

    const float scale_max_ms = 50.0f;
    float ref_y = box.y + box.height - (16.7f / scale_max_ms) * (box.height - 2) - 1;
    border.a = 180u;
    wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ box.x + 1, ref_y, box.width - 2, 1 }, border);
    if (ide->fps_sample_count == 0u) return;

    wui_tk_rect2f inner = wui_tk_rect2f_inset(box, 2);
    if (inner.width < 2 || inner.height < 2) return;
    size_t max_bars = (size_t)(inner.width / 2);
    if (max_bars > 96u) max_bars = 96u;
    size_t n = ide->fps_sample_count < max_bars ? ide->fps_sample_count : max_bars;
    size_t cap = sizeof(ide->fps_samples) / sizeof(ide->fps_samples[0]);
    size_t start = (ide->fps_sample_idx + cap - n) % cap;
    float bar_w = inner.width / (float)max_bars;
    float x0 = inner.x + inner.width - (float)n * bar_w;
    for (size_t i = 0u; i < n; i++) {
        float ms = ide->fps_samples[(start + i) % cap];
        float bh = wui_tk_clamp_f(ms / scale_max_ms * inner.height, 2, inner.height);
        wui_tk_color c = ms <= 16.7f ? col_ok : (ms <= 33.3f ? col_warn : col_bad);
        wui_tk_canvas_rect(canvas, (wui_tk_rect2f){
            x0 + (float)i * bar_w, inner.y + inner.height - bh, bar_w, bh }, c);
    }
}

static void dev_overlay_paint(const wui_tk_widget *w, wui_tk_canvas *canvas)
{
    const wsap_ide *ide = ((const dev_overlay_widget *)w)->ide;
    if (!ide || (!ide->show_fps && !ide->show_inspector)) return;
    float sw = canvas->bounds.width;
    if (sw <= 0) return;

    float dpr = wui_tk_widget_scale(w);
    const float margin = 12, pad_x = 10, pad_y = 7, line_h = 15;
    float cur_y = 40;
    const wsap_theme *th = ide->theme;
    wui_tk_color fg = th ? th->fg : wui_tk_rgb(220, 224, 232);
    wui_tk_color muted = th ? th->fg_muted : wui_tk_rgb(140, 148, 160);
    wui_tk_color accent = th ? th->accent : wui_tk_rgb(97, 175, 239);

    if (ide->show_fps) {
        uint32_t flags = ide->settings.fps_overlay_flags;
        typedef struct hud_line {
            char text[96];
            wui_tk_color col;
            uint32_t weight;
        } hud_line;
        hud_line lines[18];
        size_t nlines = 0u;
        bool want_graph = (flags & WSAP_FPS_METRIC_GRAPH) != 0u;

        if ((flags & WSAP_FPS_METRIC_FPS) != 0u) {
            snprintf(lines[nlines].text, sizeof(lines[nlines].text),
                     "FPS  %.1f", (double)ide->fps_cur);
            lines[nlines].col = accent;
            lines[nlines].weight = 600u;
            nlines++;
        }
        if ((flags & WSAP_FPS_METRIC_ONE_PCT_LOW) != 0u) {
            snprintf(lines[nlines].text, sizeof(lines[nlines].text),
                     "1%% low  %.1f fps", (double)ide->fps_one_pct_low);
            lines[nlines].col = fg;
            lines[nlines].weight = 400u;
            nlines++;
        }
        if ((flags & WSAP_FPS_METRIC_FRAME_TIME) != 0u) {
            snprintf(lines[nlines].text, sizeof(lines[nlines].text),
                     "frame  avg %.2f  p99 %.2f  max %.2f",
                     (double)ide->fps_avg_ms, (double)ide->fps_p99_ms, (double)ide->fps_max_ms);
            lines[nlines].col = fg;
            lines[nlines].weight = 400u;
            nlines++;
        }
        if ((flags & WSAP_FPS_METRIC_PACING_JITTER) != 0u) {
            snprintf(lines[nlines].text, sizeof(lines[nlines].text),
                     "jitter  %.2f ms", (double)ide->fps_jitter_ms);
            lines[nlines].col = muted;
            lines[nlines].weight = 400u;
            nlines++;
        }
        if ((flags & WSAP_FPS_METRIC_CPU_TIME) != 0u) {
            snprintf(lines[nlines].text, sizeof(lines[nlines].text),
                     "CPU compose  %.2f ms", (double)ide->fps_cpu_ms);
            lines[nlines].col = fg;
            lines[nlines].weight = 400u;
            nlines++;
        }
        if ((flags & WSAP_FPS_METRIC_GPU_TIME) != 0u) {
            if (ide->fps_gpu_valid) {
                snprintf(lines[nlines].text, sizeof(lines[nlines].text),
                         "GPU time  %.2f ms", (double)ide->fps_gpu_ms);
            } else {
                snprintf(lines[nlines].text, sizeof(lines[nlines].text), "GPU time  n/a");
            }
            lines[nlines].col = ide->fps_gpu_valid ? fg : muted;
            lines[nlines].weight = 400u;
            nlines++;
        }
        if ((flags & WSAP_FPS_METRIC_DISPLAY_TIME) != 0u) {
            snprintf(lines[nlines].text, sizeof(lines[nlines].text),
                     "display  %.2f ms", (double)ide->fps_display_ms);
            lines[nlines].col = fg;
            lines[nlines].weight = 400u;
            nlines++;
        }
        if ((flags & WSAP_FPS_METRIC_PRESENT_TIME) != 0u) {
            snprintf(lines[nlines].text, sizeof(lines[nlines].text),
                     "present  %.2f ms", (double)ide->fps_present_ms);
            lines[nlines].col = fg;
            lines[nlines].weight = 400u;
            nlines++;
        }
        if ((flags & WSAP_FPS_METRIC_INPUT_PRESENT) != 0u) {
            if (ide->fps_input_present_valid) {
                snprintf(lines[nlines].text, sizeof(lines[nlines].text),
                         "input->present  %.2f ms", (double)ide->fps_input_present_ms);
            } else {
                snprintf(lines[nlines].text, sizeof(lines[nlines].text), "input->present  n/a");
            }
            lines[nlines].col = ide->fps_input_present_valid ? fg : muted;
            lines[nlines].weight = 400u;
            nlines++;
        }
        if ((flags & WSAP_FPS_METRIC_INPUT_SCREEN) != 0u) {
            if (ide->fps_input_screen_valid) {
                snprintf(lines[nlines].text, sizeof(lines[nlines].text),
                         "input->screen  %.2f ms", (double)ide->fps_input_screen_ms);
            } else {
                snprintf(lines[nlines].text, sizeof(lines[nlines].text), "input->screen  n/a");
            }
            lines[nlines].col = ide->fps_input_screen_valid ? fg : muted;
            lines[nlines].weight = 400u;
            nlines++;
        }
        if ((flags & WSAP_FPS_METRIC_FRAME_COUNT) != 0u) {
            snprintf(lines[nlines].text, sizeof(lines[nlines].text),
                     "frames  %llu", (unsigned long long)ide->fps_total_frames);
            lines[nlines].col = muted;
            lines[nlines].weight = 400u;
            nlines++;
        }
        if ((flags & WSAP_FPS_METRIC_SLOW_FRAMES) != 0u) {
            double pct = ide->fps_total_frames > 0u
                ? (100.0 * (double)ide->fps_slow_frames / (double)ide->fps_total_frames)
                : 0.0;
            snprintf(lines[nlines].text, sizeof(lines[nlines].text),
                     "slow >16.7ms  %llu (%.1f%%)",
                     (unsigned long long)ide->fps_slow_frames, pct);
            lines[nlines].col = ide->fps_slow_frames > 0u && th ? th->warning : muted;
            lines[nlines].weight = 400u;
            nlines++;
        }
        if ((flags & WSAP_FPS_METRIC_UPTIME) != 0u) {
            uint64_t now_ns = wsap_mono_now_ns();
            uint64_t el_ds = (ide->fps_reset_ns > 0u && now_ns >= ide->fps_reset_ns)
                ? (now_ns - ide->fps_reset_ns) / 100000000ULL : 0u;
            unsigned tenths = (unsigned)(el_ds % 10u);
            unsigned secs = (unsigned)((el_ds / 10u) % 60u);
            unsigned mins = (unsigned)((el_ds / 600u) % 60u);
            unsigned hrs = (unsigned)(el_ds / 36000u);
            if (hrs > 0u) {
                snprintf(lines[nlines].text, sizeof(lines[nlines].text),
                         "uptime  %u:%02u:%02u", hrs, mins, secs);
            } else {
                snprintf(lines[nlines].text, sizeof(lines[nlines].text),
                         "uptime  %02u:%02u.%u", mins, secs, tenths);
            }
            lines[nlines].col = muted;
            lines[nlines].weight = 400u;
            nlines++;
        }
        if ((flags & WSAP_FPS_METRIC_RENDERER) != 0u) {
            bool vsync_on = (ide->host && ide->host->config)
                ? !ide->host->config->tearing
                : ide->settings.vsync;
            snprintf(lines[nlines].text, sizeof(lines[nlines].text),
                     "%s  %dx%d  %.1fx  %s",
                     ide->dev_renderer_gpu ? "gpu" : "cpu",
                     ide->fps_viewport_w, ide->fps_viewport_h, (double)dpr,
                     vsync_on ? "vsync" : "uncapped");
            lines[nlines].col = muted;
            lines[nlines].weight = 400u;
            nlines++;
        }
        if ((flags & WSAP_FPS_METRIC_SCENE_OPS) != 0u) {
            snprintf(lines[nlines].text, sizeof(lines[nlines].text),
                     "scene  %u ops  %u dmg",
                     ide->fps_scene_ops, ide->fps_damage_rects);
            lines[nlines].col = muted;
            lines[nlines].weight = 400u;
            nlines++;
        }
        if ((flags & WSAP_FPS_METRIC_MEMORY_RSS) != 0u) {
            snprintf(lines[nlines].text, sizeof(lines[nlines].text),
                     "RSS  %.1f MiB", (double)ide->fps_rss_mib);
            lines[nlines].col = muted;
            lines[nlines].weight = 400u;
            nlines++;
        }
        if ((flags & WSAP_FPS_METRIC_LSP_STATS) != 0u) {
            size_t warm = 0u;
            for (size_t i = 0u; i < WSAP_LSP_POOL_MAX; i++) {
                if (ide->lsp_pool[i].primary || ide->lsp_pool[i].aux) warm++;
            }
            unsigned pend = (ide->inlay_req_due_ms > 0u ? 1u : 0u) +
                            (ide->fold_req_due_ms > 0u ? 1u : 0u) +
                            (ide->fmt_save_pending ? 1u : 0u);
            snprintf(lines[nlines].text, sizeof(lines[nlines].text),
                     "LSP  %zu/%u warm  pend:%u",
                     warm, (unsigned)WSAP_LSP_POOL_MAX, pend);
            lines[nlines].col = muted;
            lines[nlines].weight = 400u;
            nlines++;
        }
        if (nlines == 0u && !want_graph) {
            snprintf(lines[nlines].text, sizeof(lines[nlines].text), "FPS HUD  (no metrics)");
            lines[nlines].col = muted;
            lines[nlines].weight = 400u;
            nlines++;
        }

        float cw = 258;
        float graph_h = want_graph ? 34 : 0;
        float graph_gap = (want_graph && nlines > 0u) ? 6 : 0;
        float ch = pad_y * 2 + (float)nlines * line_h + graph_gap + graph_h;
        wui_tk_rect2f card = { sw - margin - cw, cur_y, cw, ch };
        dev_overlay_draw_card(ide, canvas, card);

        float tw = cw - pad_x * 2;
        float ly = card.y + pad_y;
        for (size_t i = 0u; i < nlines; i++) {
            dev_overlay_draw_line(canvas, (wui_tk_rect2f){ card.x + pad_x, ly, tw, line_h },
                                  lines[i].text, lines[i].col, lines[i].weight);
            ly += line_h;
        }
        if (want_graph) {
            ly += graph_gap;
            dev_overlay_draw_sparkline(ide, canvas,
                                       (wui_tk_rect2f){ card.x + pad_x, ly, tw, graph_h });
        }
        cur_y += ch + 8;
    }

    if (ide->show_inspector) {
        float cw = 290;
        float ch = pad_y * 2 + line_h * 4;
        wui_tk_rect2f card = { sw - margin - cw, cur_y, cw, ch };
        dev_overlay_draw_card(ide, canvas, card);

        char l1[128], l2[96], l3[96], l4[96];
        if (ide->inspector_has_target) {
            wui_tk_rect2f r = wui_tk_rect_from_px(dpr, ide->inspector_bounds);
            snprintf(l1, sizeof(l1), "INSPECT  %s", ide->inspector_class[0] ? ide->inspector_class : "(widget)");
            snprintf(l2, sizeof(l2), "tag: %.48s", ide->inspector_tag[0] ? ide->inspector_tag : "-");
            snprintf(l3, sizeof(l3), "bounds: %.0f,%.0f  %.0fx%.0f",
                     (double)r.x, (double)r.y, (double)r.width, (double)r.height);
            snprintf(l4, sizeof(l4), "pseudo:0x%02x inv:%u %s%s%s",
                     (unsigned)ide->inspector_pseudo,
                     (unsigned)ide->inspector_inval,
                     ide->inspector_focusable ? "F" : "-",
                     ide->inspector_hidden ? "H" : "-",
                     ide->inspector_disabled ? "D" : "-");
        } else {
            snprintf(l1, sizeof(l1), "INSPECT");
            snprintf(l2, sizeof(l2), "Move pointer over UI");
            l3[0] = '\0';
            l4[0] = '\0';
        }
        float tw = cw - pad_x * 2;
        dev_overlay_draw_line(canvas, (wui_tk_rect2f){ card.x + pad_x, card.y + pad_y, tw, line_h },
                              l1, accent, 600u);
        dev_overlay_draw_line(canvas, (wui_tk_rect2f){ card.x + pad_x, card.y + pad_y + line_h, tw, line_h },
                              l2, fg, 400u);
        if (l3[0]) {
            dev_overlay_draw_line(canvas, (wui_tk_rect2f){ card.x + pad_x, card.y + pad_y + line_h * 2, tw, line_h },
                                  l3, muted, 400u);
        }
        if (l4[0]) {
            dev_overlay_draw_line(canvas, (wui_tk_rect2f){ card.x + pad_x, card.y + pad_y + line_h * 3, tw, line_h },
                                  l4, muted, 400u);
        }
    }
}

static const wui_tk_widget_ops DEV_OVERLAY_OPS = {
    .name = "wsap_dev_overlay",
    .measure = dev_overlay_measure,
    .hit_test = never_hit_test,
    .paint = dev_overlay_paint,
};

void wsap_ide_record_frame_time(wsap_ide *ide, uint64_t now_ms, bool gpu)
{
    if (!ide) return;
    ide->dev_renderer_gpu = gpu;
    if (ide->debug_stats_reset) {
        wsap_ide_reset_frame_stats(ide);
    }
    if (!ide->show_fps) {
        ide->fps_last_frame_ms = 0u;
        ide->fps_last_frame_ns = 0u;
        return;
    }
    uint64_t now_ns = wsap_mono_now_ns();
    if (ide->fps_reset_ns == 0u) {
        ide->fps_reset_ns = now_ns;
    }
    ide->fps_total_frames++;
    if (ide->fps_display_ms <= 0.0f &&
        ide->fps_last_frame_ms > 0u && now_ms > ide->fps_last_frame_ms) {
        uint64_t dms = now_ms - ide->fps_last_frame_ms;
        if (dms > 0u && dms < 2000u) {
            ide->fps_display_ms = (float)dms;
        }
    }
    float dt_ms = 0.0f;
    if (ide->fps_last_frame_ns > 0u && now_ns > ide->fps_last_frame_ns) {
        uint64_t dns = now_ns - ide->fps_last_frame_ns;
        if (dns > 0u && dns < 2000000000ULL) {
            dt_ms = (float)dns / 1000000.0f;
        }
    } else if (ide->fps_last_frame_ms > 0u && now_ms > ide->fps_last_frame_ms) {
        uint64_t dms = now_ms - ide->fps_last_frame_ms;
        if (dms > 0u && dms < 2000u) {
            dt_ms = (float)dms;
        }
    }
    if (dt_ms > 0.0f) {
        if (dt_ms > 16.7f) ide->fps_slow_frames++;
        const size_t cap = sizeof(ide->fps_samples) / sizeof(ide->fps_samples[0]);
        ide->fps_samples[ide->fps_sample_idx] = dt_ms;
        ide->fps_sample_idx = (ide->fps_sample_idx + 1u) % cap;
        if (ide->fps_sample_count < cap) ide->fps_sample_count++;

        float sum = 0.0f, mx = 0.0f, jitter_sum = 0.0f;
        size_t n = ide->fps_sample_count;
        size_t start = (ide->fps_sample_idx + cap - n) % cap;
        float prev = 0.0f;
        float sorted[240];
        for (size_t i = 0u; i < n; i++) {
            float v = ide->fps_samples[(start + i) % cap];
            sorted[i] = v;
            sum += v;
            if (v > mx) mx = v;
            if (i > 0u) jitter_sum += fabsf(v - prev);
            prev = v;
        }
        float avg = sum / (float)n;
        ide->fps_avg_ms = avg;
        ide->fps_max_ms = mx;
        ide->fps_cur = avg > 0.0f ? (1000.0f / avg) : 0.0f;
        ide->fps_jitter_ms = n > 1u ? (jitter_sum / (float)(n - 1u)) : 0.0f;

        qsort(sorted, n, sizeof(sorted[0]), cmp_float_asc);
        size_t p99_idx = (size_t)((double)(n - 1u) * 0.99);
        if (p99_idx >= n) p99_idx = n - 1u;
        ide->fps_p99_ms = sorted[p99_idx];
        ide->fps_one_pct_low = ide->fps_p99_ms > 0.0f ? (1000.0f / ide->fps_p99_ms) : 0.0f;
    }
    if ((ide->settings.fps_overlay_flags & WSAP_FPS_METRIC_MEMORY_RSS) != 0u &&
        (ide->fps_rss_last_ns == 0u || now_ns - ide->fps_rss_last_ns >= 500000000ULL)) {
        ide->fps_rss_mib = sample_proc_rss_mib();
        ide->fps_rss_last_ns = now_ns;
    }
    ide->fps_last_frame_ms = now_ms;
    ide->fps_last_frame_ns = now_ns;
}

static float fit_bottom_dock_height(float height, float available)
{
    /* The sash is part of the dock, so it stays reachable even at full height. */
    return fminf(fmaxf(height, WSAP_BOTTOM_DOCK_MIN_HEIGHT), available);
}

static void center_layout(wui_tk_widget *widget, wui_tk_rect2f bounds)
{
    wsap_ide *ide = widget->userdata;
    bool both = !wui_tk_widget_is_hidden(ide->dock_top) && !wui_tk_widget_is_hidden(ide->dock_bottom);
    float top = wui_tk_widget_is_hidden(ide->dock_top) ? 0.0f
        : fit_bottom_dock_height(ide->top_dock_height, both ? bounds.height * 0.6f : bounds.height);
    float bottom = wui_tk_widget_is_hidden(ide->dock_bottom) ? 0.0f
        : fit_bottom_dock_height(ide->settings.bottom_dock_height, bounds.height - top);
    if (ide->dock_anim_active[WSAP_DOCK_TOP]) top *= ide->dock_anim_progress[WSAP_DOCK_TOP];
    if (ide->dock_anim_active[WSAP_DOCK_BOTTOM]) bottom *= ide->dock_anim_progress[WSAP_DOCK_BOTTOM];
    float panes = bounds.height - top - bottom;
    wui_tk_custom_place_child(ide->dock_top, wui_tk_rect2f_make(0, 0, bounds.width, top));
    wui_tk_custom_place_child(ide->panes_host, wui_tk_rect2f_make(0, top, bounds.width, panes));
    wui_tk_custom_place_child(ide->dock_bottom, wui_tk_rect2f_make(0, top + panes, bounds.width, bottom));
}

static const wui_tk_widget_ops CENTER_OPS = {
    .name = "wsap_workspace_center",
    .layout = center_layout,
};

void wsap_ide_sync_dock_sizes(wsap_ide *ide)
{
    if (!ide) return;
    float left = ide->dock_anim_active[WSAP_DOCK_LEFT] ? ide->dock_anim_progress[WSAP_DOCK_LEFT] : 1;
    float right = ide->dock_anim_active[WSAP_DOCK_RIGHT] ? ide->dock_anim_progress[WSAP_DOCK_RIGHT] : 1;
    wui_tk_widget_set_fixed_size(ide->dock_left,
        (wui_tk_vec2i){ (int32_t)fmaxf(1, roundf(ide->settings.left_dock_width * left)), 0 });
    wui_tk_widget_set_fixed_size(ide->dock_right,
        (wui_tk_vec2i){ (int32_t)fmaxf(1, roundf(ide->settings.right_dock_width * right)), 0 });
    wui_tk_widget_set_fixed_size(ide->dock_top,
        (wui_tk_vec2i){ 0, wui_tk_css_float_to_int(ide->top_dock_height, true) });
    wui_tk_widget_set_fixed_size(ide->dock_bottom,
        (wui_tk_vec2i){ 0, wui_tk_css_float_to_int(ide->settings.bottom_dock_height, true) });
}

static float requested_bottom_dock_height(const wsap_ide *ide, float height)
{
    float available = wui_tk_custom_bounds(ide->center_area).height;
    if (available > 0.0f) height = fit_bottom_dock_height(height, available);
    return fmaxf(height, WSAP_BOTTOM_DOCK_MIN_HEIGHT);
}

void wsap_ide_resize_bottom_dock(wsap_ide *ide, int delta, bool reset)
{
    if (!ide) return;
    float current = requested_bottom_dock_height(ide, ide->settings.bottom_dock_height);
    ide->settings.bottom_dock_height = reset ? WSAP_BOTTOM_DOCK_DEFAULT_HEIGHT
        : requested_bottom_dock_height(ide, current + delta);
    wsap_ide_sync_dock_sizes(ide);
    wsap_ide_mark_session_dirty(ide);
}

static void collect_panes(wsap_pane_node *root, wsap_pane **out, size_t cap, size_t *count);

void wsap_ide_apply_minimap_setting(wsap_ide *ide)
{
    if (!ide) return;
    wsap_pane *panes[32];
    size_t pcount = 0u;
    collect_panes(ide->pane_root, panes, 32u, &pcount);
    for (size_t pi = 0u; pi < pcount; pi++) {
        for (size_t ti = 0u; ti < panes[pi]->tab_count; ti++) {
            wsap_tab *t = panes[pi]->tabs[ti];
            if (t && t->editor) {
                wsap_editor_view_set_show_minimap(t->editor, ide->settings.show_minimap);
            }
        }
    }
}

static void sync_bottom_chrome(wsap_ide *ide)
{
    if (!ide) return;
    int term_dock = wsap_ide_dock_of_panel(ide, WSAP_PANEL_TERMINAL);
    bool term_active = term_dock >= 0 && wsap_dock_is_open(ide, term_dock) &&
                       ide->dock_active_panel[term_dock] == WSAP_PANEL_TERMINAL;
    const char *cls = term_active ? "ide-icon-btn active" : "ide-icon-btn";
    wui_tk_widget_set_class(ide->title_term_btn, cls);
    wui_tk_widget_set_class(ide->status_term_btn, cls);
}

static bool tab_is_dirty(const wsap_tab *t);
static void schedule_lsp_doc_features(wsap_ide *ide, wsap_tab *tab, uint32_t delay_ms);
static bool lsp_pos_from_offset(const struct editor_text *text, uint64_t off,
                                wsap_lsp_position *out);
static wsap_tab *find_tab_for_editor(const wsap_ide *ide, const wsap_editor_view *ev);

static void sync_dirty_dot_for_tab(wsap_tab *t)
{
    if (!t || !t->dirty_dot) return;
    bool dirty = tab_is_dirty(t);
    if (dirty != t->shown_dirty) {
        t->shown_dirty = dirty;
        wui_tk_widget_set_hidden(t->dirty_dot, !dirty);
        if (t->dirty_dot->parent) {
            wui_tk_widget_invalidate_flags(t->dirty_dot->parent,
                                           WUI_TK_WIDGET_INVALIDATE_LAYOUT |
                                           WUI_TK_WIDGET_INVALIDATE_PAINT);
        }
    }
}

void wsap_ide_sync_editor_vim(const wsap_ide *ide, wsap_editor_view *ev)
{
    wsap_editor_view_set_vim_enabled(ev, ide->settings.vim_mode);
    if (ev->vim) {
        ev->vim->any_delimiters = ide->settings.zed_shortcuts;
        ev->vim->on_yank = wsap_dispatch_copy_text;
        ev->vim->yank_ud = ev->cb_ud;
    }
}

void wsap_ide_sync_vim_statusbar(wsap_ide *ide)
{
    if (!ide || !ide->status_vim_lbl) return;
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    const char *want = "Vim";
    if (ev && ev->doc) {
        wsap_ide_sync_editor_vim(ide, ev);
        const char *vs = wsap_editor_view_vim_status(ev);
        if (ide->settings.vim_mode && vs && vs[0]) {
            want = vs;
        }
    }
    if (strcmp(ide->vim_status_cached, want) != 0) {
        size_t n = strnlen(want, sizeof(ide->vim_status_cached) - 1u);
        memcpy(ide->vim_status_cached, want, n);
        ide->vim_status_cached[n] = '\0';
        wui_tk_label_set_text(ide->status_vim_lbl, ide->vim_status_cached);
    }
}

/* Keep separators and counts readable on builds without SVG support. */
static void add_inline_icon(wsap_ide *ide, wui_tk_widget *parent, wsap_icon_id id,
                            wui_tk_color color, uint32_t size, const char *cls,
                            const char *fallback)
{
    wui_tk_image_ref image;
    if (wsap_icon_cache_get(ide->icon_cache, id, color, size, &image)) {
        wsap_icon_add_widget(ide->icon_cache, parent, id, color, size, cls);
    } else if (fallback) {
        wui_tk_label_new(parent, fallback);
    }
}

static void build_status_left(wsap_ide *ide)
{
    wui_tk_widget *row = ide->status_left;
    if (!row) return;
    wsap_ui_clear_children(row);
    wui_tk_color color = ide->theme->fg_muted;
    add_inline_icon(ide, row, WSAP_ICON_FILE_GIT, color, 16, "ide-status-icon", NULL);
    ide->status_branch = wui_tk_label_new(row, "");
    add_inline_icon(ide, row, WSAP_ICON_PROBLEMS, color, 16, "ide-status-icon", "E:");
    ide->status_errors = wui_tk_label_new(row, "");
    add_inline_icon(ide, row, WSAP_ICON_DIAGNOSTICS, color, 16, "ide-status-icon", "W:");
    ide->status_warnings = wui_tk_label_new(row, "");
    ide->status_message = wui_tk_label_new(row, "");
    wui_tk_widget_set_class(wui_tk_label_widget(ide->status_branch), "ide-status-branch");
    wui_tk_widget_set_class(wui_tk_label_widget(ide->status_errors), "ide-status-count");
    wui_tk_widget_set_class(wui_tk_label_widget(ide->status_warnings), "ide-status-count");
    wui_tk_widget_set_class(wui_tk_label_widget(ide->status_message), "ide-status-message");
    wui_tk_label_set_wrap(ide->status_branch, WUI_TK_LABEL_ELLIPSIS);
    wui_tk_label_set_wrap(ide->status_errors, WUI_TK_LABEL_CLIP);
    wui_tk_label_set_wrap(ide->status_warnings, WUI_TK_LABEL_CLIP);
    wui_tk_label_set_wrap(ide->status_message, WUI_TK_LABEL_ELLIPSIS);
}

void wsap_ide_update_statusbar(wsap_ide *ide)
{
    if (!ide) return;
    sync_bottom_chrome(ide);
    if (!ide->status_left || !ide->status_right) return;
    char branch[128] = { 0 };
    if (ide->git && wsap_git_current_branch(ide->git, branch, sizeof(branch)) == WSAP_GIT_OK) {
    } else {
        snprintf(branch, sizeof(branch), "no-git");
    }
    size_t errs = 0u, warns = 0u;
    wsap_pane *panes[32];
    size_t pcount = 0u;
    collect_panes(ide->pane_root, panes, 32u, &pcount);
    for (size_t pi = 0u; pi < pcount; pi++) {
        for (size_t ti = 0u; ti < panes[pi]->tab_count; ti++) {
            wsap_tab *t = panes[pi]->tabs[ti];
            if (!t) continue;
            sync_dirty_dot_for_tab(t);
            if (!t->editor || !t->editor->diagnostics) continue;
            errs += editor_diagnostics_count_severity(t->editor->diagnostics, EDITOR_SEVERITY_ERROR);
            warns += editor_diagnostics_count_severity(t->editor->diagnostics, EDITOR_SEVERITY_WARNING);
        }
    }
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    wui_tk_label_set_text(ide->status_branch, branch);
    wui_tk_label_set_textf(ide->status_errors, "%zu", errs);
    wui_tk_label_set_textf(ide->status_warnings, "%zu", warns);
    wui_tk_label_set_text(ide->status_message, ide->last_status_msg);
    wui_tk_widget_set_hidden(wui_tk_label_widget(ide->status_message), !ide->last_status_msg[0]);
    char left_tip[512];
    snprintf(left_tip, sizeof(left_tip), "Branch: %s • Errors: %zu • Warnings: %zu — Open Diagnostics%s%s",
             branch, errs, warns, ide->last_status_msg[0] ? "\n" : "", ide->last_status_msg);
    wui_tk_widget_set_tooltip(ide->status_left, left_tip);
    wui_tk_widget_set_accessible_name(ide->status_left, left_tip);

    char right[256];
    if (ev && ev->doc) {
        uint32_t line = 0u;
        uint64_t col = 0u;
        editor_text_locate(editor_document_text(ev->doc), wsap_editor_view_caret_offset(ev), &line, &col);
        const char *lang = wsap_lang_name(wsap_syntax_lang(ev->syntax));
        char lang_buf[128];
        if (strcmp(lang, "Python") == 0) {
            const char *venv = wsap_ide_active_python_venv(ide);
            if (venv && venv[0]) {
                const char *slash = strrchr(venv, '/');
                const char *vname = (slash && slash[1]) ? slash + 1 : venv;
                snprintf(lang_buf, sizeof(lang_buf), "Python (%s)", vname);
            } else {
                snprintf(lang_buf, sizeof(lang_buf), "Python (system)");
            }
            lang = lang_buf;
        }
        const char *eol = editor_text_line_ending(editor_document_text(ev->doc)) == EDITOR_LINE_CRLF
            ? "CRLF" : "LF";
        const char *enc = editor_encoding_name(editor_document_encoding(ev->doc).encoding);
        uint32_t tab_sz = ev->tab_size ? ev->tab_size : (ide->settings.tab_size ? ide->settings.tab_size : 4u);

        char pos_buf[64];
        snprintf(pos_buf, sizeof(pos_buf), "Ln %u, Col %llu",
                 line + 1u, (unsigned long long)(col + 1u));
        if (ide->status_pos_lbl) wui_tk_label_set_text(ide->status_pos_lbl, pos_buf);
        if (ide->status_pos_btn) wui_tk_widget_set_hidden(ide->status_pos_btn, false);

        if (ide->status_cursors_btn && ide->status_cursors_lbl) {
            bool multi = ev->cursors.count > 1u;
            wui_tk_widget_set_hidden(ide->status_cursors_btn, !multi);
            if (multi) {
                char cur_buf[48];
                snprintf(cur_buf, sizeof(cur_buf), "%zu cursors", ev->cursors.count);
                wui_tk_label_set_text(ide->status_cursors_lbl, cur_buf);
            }
        }
        if (ide->status_indent_lbl) {
            char ind_buf[32];
            snprintf(ind_buf, sizeof(ind_buf), "%s: %u",
                     ev->soft_tabs ? "Spaces" : "Tabs", tab_sz);
            wui_tk_label_set_text(ide->status_indent_lbl, ind_buf);
        }
        if (ide->status_indent_btn) wui_tk_widget_set_hidden(ide->status_indent_btn, false);
        if (ide->status_enc_lbl) wui_tk_label_set_text(ide->status_enc_lbl, enc ? enc : "UTF-8");
        if (ide->status_enc_btn) wui_tk_widget_set_hidden(ide->status_enc_btn, false);
        if (ide->status_eol_lbl) wui_tk_label_set_text(ide->status_eol_lbl, eol);
        if (ide->status_eol_btn) wui_tk_widget_set_hidden(ide->status_eol_btn, false);
        if (ide->status_lang_lbl) wui_tk_label_set_text(ide->status_lang_lbl, lang);
        if (ide->status_lang_btn) wui_tk_widget_set_hidden(ide->status_lang_btn, false);
        if (ide->status_wrap_lbl) {
            wui_tk_label_set_text(ide->status_wrap_lbl, ev->soft_wrap ? "Wrap" : "NoWrap");
        }
        if (ide->status_wrap_btn) {
            wui_tk_widget_set_class(ide->status_wrap_btn,
                                    ev->soft_wrap ? "ide-status-item active" : "ide-status-item");
            wui_tk_widget_set_hidden(ide->status_wrap_btn, false);
        }
        if (ide->status_vim_btn) {
            wsap_ide_sync_vim_statusbar(ide);
            wui_tk_widget_set_class(ide->status_vim_btn,
                                    ide->settings.vim_mode ? "ide-status-item active" : "ide-status-item");
            wui_tk_widget_set_hidden(ide->status_vim_btn, false);
        }
        if (ide->status_theme_btn) wui_tk_widget_set_hidden(ide->status_theme_btn, true);
        snprintf(right, sizeof(right), "%s", ide->theme ? ide->theme->name : "One Dark");
    } else {
        if (ide->status_pos_btn) wui_tk_widget_set_hidden(ide->status_pos_btn, true);
        if (ide->status_cursors_btn) wui_tk_widget_set_hidden(ide->status_cursors_btn, true);
        if (ide->status_indent_btn) wui_tk_widget_set_hidden(ide->status_indent_btn, true);
        if (ide->status_enc_btn) wui_tk_widget_set_hidden(ide->status_enc_btn, true);
        if (ide->status_eol_btn) wui_tk_widget_set_hidden(ide->status_eol_btn, true);
        if (ide->status_lang_btn) wui_tk_widget_set_hidden(ide->status_lang_btn, true);
        if (ide->status_wrap_btn) wui_tk_widget_set_hidden(ide->status_wrap_btn, true);
        if (ide->status_vim_btn) {
            wui_tk_widget_set_class(ide->status_vim_btn,
                                    ide->settings.vim_mode ? "ide-status-item active" : "ide-status-item");
            wui_tk_widget_set_hidden(ide->status_vim_btn, !ide->settings.vim_mode);
        }
        if (ide->status_theme_btn) wui_tk_widget_set_hidden(ide->status_theme_btn, false);
        snprintf(right, sizeof(right), "%s", ide->theme ? ide->theme->name : "One Dark");
    }
    wui_tk_label_set_text(ide->status_right, right);
}

static bool editor_on_key_cb(void *ud, wsap_editor_view *ev, const wui_tk_key_event *key)
{
    (void)ev;
    wsap_ide *ide = ud;
    ide->focus_part = WSAP_FOCUS_EDITOR;
    return wsap_ide_handle_key(ide, key);
}

static void editor_on_change_cb(void *ud, wsap_editor_view *ev)
{
    wsap_ide *ide = ud;
    if (ide->blame_status_line && ev == wsap_ide_active_editor(ide))
        wsap_ide_show_toast(ide, NULL, NULL);
    if (ide->hover_req_ev == ev) ide->hover_req_ev = NULL;
    if (ev->doc && editor_document_path(ev->doc)) {
        const char *lid = ev->syntax ? lsp_lang_id(wsap_syntax_lang(ev->syntax)) : NULL;
        wsap_lsp_pool_slot *slot = lsp_pool_slot_for_lang(ide, lid);
        bool send_primary = slot && slot->primary && slot->initialized;
        bool send_aux = slot && slot->aux && slot->aux_initialized;
        if (send_primary || send_aux) {
            char *uri = wsap_lsp_path_to_uri(editor_document_path(ev->doc));
            if (uri) {
                char *all = editor_text_dup(editor_document_text(ev->doc), NULL);
                if (all) {
                    if (send_primary) wsap_lsp_did_change(slot->primary, uri, all);
                    if (send_aux) wsap_lsp_did_change(slot->aux, uri, all);
                    free(all);
                }
                free(uri);
            }
        }
    }
    wsap_editor_view_clear_doc_highlights(ev);
    wsap_tab *tab = find_tab_for_editor(ide, ev);
    if (tab) {
        wsap_tab_refresh_blame(tab, ide->window ? wui_tk_yasl_window_frame_time_ms(ide->window) : 0);
        sync_dirty_dot_for_tab(tab);
        schedule_lsp_doc_features(ide, tab, 250u);
    }
    wsap_ide_update_statusbar(ide);
}

static void editor_on_ctx_cb(void *ud, wsap_editor_view *ev, wui_tk_vec2i pos)
{
    (void)ev;
    wsap_panels_open_editor_context_menu((wsap_ide *)ud, pos);
}

static bool term_on_key_cb(void *ud, const wui_tk_key_event *key)
{
    wsap_ide *ide = ud;
    ide->focus_part = WSAP_FOCUS_TERMINAL;
    if ((key->mods & (WUI_TK_UI_MOD_CTRL | WUI_TK_UI_MOD_SUPER)) != 0u ||
        (key->mods == WUI_TK_UI_MOD_SHIFT && key->key == WUI_TK_UI_KEY_ENTER)) {
        return wsap_ide_handle_key(ide, key);
    }
    return false;
}

static wsap_lsp_client *lsp_client_for_editor(wsap_ide *ide, const wsap_editor_view *ev)
{
    if (!ide || !ev || !ev->syntax) return NULL;
    const char *lid = lsp_lang_id(wsap_syntax_lang(ev->syntax));
    wsap_lsp_pool_slot *slot = lsp_pool_slot_for_lang(ide, lid);
    if (!slot) return NULL;
    if (slot->primary && slot->initialized) return slot->primary;
    if (slot->aux && slot->aux_initialized) return slot->aux;
    return NULL;
}

static bool is_uninformative_hover(const char *md)
{
    if (!md) return true;
    const char *p = md;
    const char *only_line = NULL;
    size_t only_len = 0u;
    size_t content_lines = 0u;

    while (*p) {
        const char *ls = p;
        while (*p && *p != '\n' && *p != '\r') p++;
        const char *le = p;
        if (*p == '\r') p++;
        if (*p == '\n') p++;

        while (ls < le && (*ls == ' ' || *ls == '\t')) ls++;
        while (le > ls && (le[-1] == ' ' || le[-1] == '\t')) le--;
        size_t len = (size_t)(le - ls);
        if (len == 0u || (len >= 3u && ls[0] == '`' && ls[1] == '`' && ls[2] == '`')) {
            continue;
        }
        content_lines++;
        if (content_lines > 1u) return false;
        only_line = ls;
        only_len = len;
    }
    if (content_lines == 0u) return true;
    return only_len == 7u && memcmp(only_line, "Unknown", 7u) == 0;
}

static void ide_auto_hover_cb(const wsap_lsp_response *resp, void *ud)
{
    wsap_ide *ide = ud;
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    if (!ev || ev != ide->hover_req_ev || !resp) return;
    if (resp->has_error || is_uninformative_hover(resp->hover.markdown)) {
        return;
    }
    if (ev->hover_word_start != ide->hover_req_ws ||
        ev->hover_word_end != ide->hover_req_we) {
        return;
    }
    wsap_editor_view_set_hover_popup(ev, NULL, resp->hover.markdown,
                                     ide->hover_req_line, ide->hover_req_col,
                                     ide->hover_req_ws, ide->hover_req_we, true);
}

static void dap_on_evaluate_cb(const char *expr, const char *result,
                               bool failed, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide || !ide->dap_hover_pending || !expr) return;
    if (strcmp(expr, ide->dap_hover_expr) != 0) return;
    ide->dap_hover_pending = false;
    wsap_editor_view *ev = ide->dap_hover_ev;
    ide->dap_hover_ev = NULL;
    if (!ev || !find_tab_for_editor(ide, ev)) return;
    bool expandable = false;
    if (!failed && ide->dap) {
        size_t vc = 0u;
        const wsap_dap_variable *vars = wsap_dap_variables(ide->dap, &vc);
        for (size_t i = 0u; i < vc; i++) {
            if (vars[i].name && strcmp(vars[i].name, expr) == 0 &&
                vars[i].variables_ref > 0) {
                expandable = true;
                break;
            }
        }
    }
    wsap_editor_view_show_debug_hover(ev, expr,
                                       failed ? "(unavailable)" : (result ? result : ""),
                                       expandable);
}

static void editor_on_hover_request_cb(void *ud, wsap_editor_view *ev,
                                       uint32_t line, uint32_t col, uint64_t off,
                                       uint64_t word_start, uint64_t word_end)
{
    wsap_ide *ide = ud;
    if (!ide || !ev || !ev->doc) return;
    if (ide->dap && wsap_dap_get_state(ide->dap) == WSAP_DAP_STOPPED &&
        word_end > word_start && word_end - word_start < sizeof(ide->dap_hover_expr)) {
        char expr[sizeof(ide->dap_hover_expr)];
        uint64_t n = editor_text_copy(editor_document_text(ev->doc),
                                      word_start, word_end - word_start, expr);
        expr[n] = '\0';
        if (n > 0u) {
            size_t fc = 0u;
            const wsap_dap_frame *frames = wsap_dap_frames(ide->dap, &fc);
            int64_t frame_id = fc > 0u ? frames[0].id : -1;
            ide->dap_hover_pending = true;
            ide->dap_hover_ev = ev;
            memcpy(ide->dap_hover_expr, expr, (size_t)n + 1u);
            if (wsap_dap_evaluate(ide->dap, expr, frame_id)) {
                return;
            }
            ide->dap_hover_pending = false;
            ide->dap_hover_ev = NULL;
        }
    }
    wsap_lsp_client *client = lsp_client_for_editor(ide, ev);
    const char *path = editor_document_path(ev->doc);
    if (!client || !path) return;
    char *uri = wsap_lsp_path_to_uri(path);
    if (!uri) return;
    wsap_lsp_position pos = { 0 };
    if (!lsp_pos_from_offset(editor_document_text(ev->doc), off, &pos)) {
        free(uri);
        return;
    }
    ide->hover_req_ev = ev;
    ide->hover_req_line = line;
    ide->hover_req_col = col;
    ide->hover_req_ws = word_start;
    ide->hover_req_we = word_end;
    wsap_lsp_hover(client, uri, pos, ide_auto_hover_cb, ide);
    free(uri);
}

static void ide_goto_def_cb(const wsap_lsp_response *resp, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide || !resp) return;
    if (resp->has_error || resp->location_count == 0u) {
        wsap_ide_show_toast(ide, resp->has_error ? "Definition lookup failed" : "No definition found", NULL);
        return;
    }
    char *path = wsap_lsp_uri_to_path(resp->locations[0].uri);
    if (path) {
        wsap_ide_open_lsp_location(ide, path, resp->locations[0].range.start);
        free(path);
    }
}

static void editor_on_goto_def_cb(void *ud, wsap_editor_view *ev,
                                  uint32_t line, uint32_t col, uint64_t off)
{
    (void)line;
    (void)col;
    wsap_ide *ide = ud;
    if (!ide || !ev || !ev->doc) return;
    wsap_lsp_client *client = lsp_client_for_editor(ide, ev);
    const char *path = editor_document_path(ev->doc);
    if (!client || !path) return;
    char *uri = wsap_lsp_path_to_uri(path);
    if (!uri) return;
    wsap_lsp_position pos = { 0 };
    if (!lsp_pos_from_offset(editor_document_text(ev->doc), off, &pos)) {
        free(uri);
        return;
    }
    wsap_lsp_definition(client, uri, pos, ide_goto_def_cb, ide);
    free(uri);
}

static void editor_on_caret_line_cb(void *ud, wsap_editor_view *ev, uint32_t line)
{
    wsap_ide *ide = ud;
    if (ide->blame_status_line && ide->blame_status_line != (size_t)line + 1 &&
        ev == wsap_ide_active_editor(ide))
        wsap_ide_show_toast(ide, NULL, NULL);
    else
        wsap_ide_update_statusbar(ide);
}

static void editor_on_open_url_cb(void *ud, wsap_editor_view *ev, const char *url)
{
    (void)ev;
    wsap_ide *ide = ud;
    if (ide && !wsap_project_open_url(url)) {
        wsap_ide_show_toast(ide, "Could not open the link", NULL);
    }
}

static void editor_on_open_commit_diff_cb(void *ud, wsap_editor_view *ev, const char *hash)
{
    (void)ev;
    wsap_ide_open_commit(ud, hash);
}

static void graph_on_open_commit_cb(void *ud, const char *hash)
{
    wsap_ide_open_commit(ud, hash);
}

static void editor_on_completion_trigger_cb(void *ud, char trigger_char, bool explicit_req)
{
    wsap_dispatch_trigger_completion((wsap_ide *)ud, trigger_char, explicit_req);
}

static void editor_on_code_action_click_cb(void *ud)
{
    wsap_ide *ide = ud;
    if (!ide) return;
    wsap_dispatch_action(ide, WSAP_ACT_EDITOR_TOGGLE_CODE_ACTIONS, NULL);
}

static bool save_tab_write_now(wsap_ide *ide, wsap_tab *tab, bool notify_user);

/* A history entry holds a one-based line and byte column. Movement within
 * a buffer updates its departure point without adding a stop per keystroke. */
static void nav_record(wsap_ide *ide, const wsap_tab *tab, uint64_t offset, bool departing)
{
    if (!tab || !tab->path || !tab->path[0]) return;
    uint32_t line = 0;
    uint64_t col = 0;
    if (tab->editor && tab->editor->doc) {
        if (!editor_text_locate(editor_document_text(tab->editor->doc), offset, &line, &col))
            return;
        line++;
        col++;
    }
    if (col > UINT32_MAX) col = UINT32_MAX;
    if (departing && ide->nav_pos) {
        wsap_nav_entry *current = &ide->nav_hist[ide->nav_pos - 1];
        if (!strcmp(current->path, tab->path)) {
            current->line = line;
            current->col = (uint32_t)col;
            return;
        }
    }
    wsap_ide_nav_push(ide, tab->path, line, (uint32_t)col);
}

static uint64_t tab_caret(const wsap_tab *tab)
{
    if (!tab || !tab->editor) return 0;
    const struct wsap_cursor *pc = wsap_cursors_primary_const(&tab->editor->cursors);
    return pc ? pc->head : 0;
}

static void sync_vim_search(wsap_ide *ide, enum wsap_vim_action_kind action);

static void editor_on_vim_cmd_cb(void *ud, enum wsap_vim_action_kind action, uint64_t origin)
{
    wsap_ide *ide = ud;
    wsap_tab *tab = wsap_ide_active_tab(ide);
    if (!tab) return;
    size_t idx = ide->active_pane->active_index;
    wsap_action_id command = WSAP_ACT_NONE;
    switch (action) {
    case WSAP_VIM_ACT_WRITE:
        (void)wsap_ide_save_tab(ide, tab, true);
        break;
    case WSAP_VIM_ACT_QUIT:
        wsap_ide_close_tab(ide, ide->active_pane, idx, false);
        break;
    case WSAP_VIM_ACT_WRITE_QUIT:
        if (save_tab_write_now(ide, tab, true))
            wsap_ide_close_tab(ide, ide->active_pane, idx, true);
        break;
    case WSAP_VIM_ACT_FORCE_QUIT:
        wsap_ide_close_tab(ide, ide->active_pane, idx, true);
        break;
    case WSAP_VIM_ACT_ESCAPE:
        if (ide->active_pane->buffer_search_open)
            wsap_ide_pane_set_search_open(ide, ide->active_pane, false, false, false);
        else if (tab->editor && tab->editor->search_match_count)
            wsap_editor_view_set_matches(tab->editor, NULL, 0, 0);
        break;
    case WSAP_VIM_ACT_WORD_SEARCH:
    case WSAP_VIM_ACT_REPEAT_SEARCH:
    case WSAP_VIM_ACT_SEARCH:
        sync_vim_search(ide, action);
        /* fall through */
    case WSAP_VIM_ACT_GOTO_LINE:
    case WSAP_VIM_ACT_JUMP:
        if (tab_caret(tab) != origin) {
            nav_record(ide, tab, origin, true);
            nav_record(ide, tab, tab_caret(tab), false);
        }
        break;
    case WSAP_VIM_ACT_DEFINITION: command = WSAP_ACT_EDITOR_GO_TO_DEFINITION; break;
    case WSAP_VIM_ACT_DECLARATION: command = WSAP_ACT_EDITOR_GO_TO_DECLARATION; break;
    case WSAP_VIM_ACT_IMPLEMENTATION: command = WSAP_ACT_EDITOR_GO_TO_IMPLEMENTATION; break;
    case WSAP_VIM_ACT_TYPE_DEFINITION: command = WSAP_ACT_EDITOR_GO_TO_TYPE_DEFINITION; break;
    case WSAP_VIM_ACT_REFERENCES: command = WSAP_ACT_EDITOR_FIND_ALL_REFERENCES; break;
    case WSAP_VIM_ACT_HOVER: command = WSAP_ACT_EDITOR_HOVER; break;
    default: break;
    }
    if (command != WSAP_ACT_NONE) wsap_dispatch_action(ide, command, NULL);
}

static void attach_editor_callbacks(wsap_ide *ide, wsap_editor_view *ev)
{
    wsap_editor_view_set_font(ev, ide->settings.buffer_font_family, ide->settings.buffer_font_size);
    ev->icon_cache = ide->icon_cache;
    ev->on_key = editor_on_key_cb;
    ev->on_change = editor_on_change_cb;
    ev->on_context_menu = editor_on_ctx_cb;
    ev->on_hover_request = editor_on_hover_request_cb;
    ev->on_goto_def = editor_on_goto_def_cb;
    ev->on_open_commit_diff = editor_on_open_commit_diff_cb;
    ev->on_open_url = editor_on_open_url_cb;
    ev->on_caret_line_changed = editor_on_caret_line_cb;
    ev->cb_ud = ide;
    ev->caret.window_inactive = &ide->window_inactive;
    wsap_editor_view_set_completion_trigger_cb(ev, editor_on_completion_trigger_cb, ide);
    wsap_editor_view_set_code_action_cb(ev, editor_on_code_action_click_cb, ide);
    wsap_ide_sync_editor_vim(ide, ev);
    wsap_editor_view_set_vim_cmd_cb(ev, editor_on_vim_cmd_cb, ide);
    ev->tab_size = ide->settings.tab_size ? ide->settings.tab_size : 4u;
    ev->soft_tabs = ide->settings.soft_tabs;
    ev->soft_wrap = ide->settings.soft_wrap;
    ev->line_numbers = ide->settings.line_numbers;
    ev->show_inlay_hints = ide->settings.inlay_hints;
    ev->show_whitespaces = ide->settings.show_whitespaces;
    ev->indent_guides = ide->settings.indent_guides;
    wsap_editor_view_set_show_minimap(ev, ide->settings.show_minimap);
}

static wsap_tab *open_file_tab(wsap_ide *ide, const char *path)
{
    if (!ide || !path || !path[0] || !ide->active_pane) return NULL;
    if (is_dir_path(path)) {
        wsap_ide_open_folder(ide, path);
        return NULL;
    }

    /* Focus existing tab if already open in active pane. */
    for (size_t i = 0u; i < ide->active_pane->tab_count; i++) {
        wsap_tab *existing = ide->active_pane->tabs[i];
        if (existing->path && strcmp(existing->path, path) == 0) {
            wsap_ide_activate_tab(ide, ide->active_pane, i);
            return existing;
        }
    }

    wsap_tab *tab = calloc(1u, sizeof(*tab));
    if (!tab) return NULL;
    tab->title = strdup(basename_of(path));
    tab->path = strdup(path);

    if (has_ext_ci(path, ".png") || has_ext_ci(path, ".jpg") || has_ext_ci(path, ".jpeg") ||
        has_ext_ci(path, ".webp") || has_ext_ci(path, ".bmp") || has_ext_ci(path, ".ppm")) {
        tab->kind = WSAP_ITEM_IMAGE;
        tab->img_view = calloc(1u, sizeof(*tab->img_view));
        if (tab->img_view) {
            wsap_img_view_init(tab->img_view, path, false, ide->theme, ide->fonts);
        }
    } else if (has_ext_ci(path, ".ipynb")) {
        tab->kind = WSAP_ITEM_NOTEBOOK;
        tab->nb_view = calloc(1u, sizeof(*tab->nb_view));
        if (tab->nb_view) {
            wsap_notebook_view_init(tab->nb_view, path, ide->theme, ide->fonts,
                                    ide->settings.buffer_font_size);
        }
    } else {
        tab->kind = WSAP_ITEM_EDITOR;
        struct editor_document *doc = editor_document_create();
        if (!doc) {
            tab_destroy(tab);
            return NULL;
        }
        editor_document_open(doc, path);
        wsap_editor_view *view = calloc(1u, sizeof(*view));
        if (!view || !wsap_editor_view_init(view, doc, true, ide->theme,
                                            ide->fonts, ide->settings.buffer_font_size)) {
            if (!view) editor_document_destroy(doc);
            free(view);
            tab_destroy(tab);
            return NULL;
        }
        tab->editor = view;
        attach_editor_callbacks(ide, tab->editor);
    }

    if (!pane_add_tab(ide->active_pane, tab)) {
        tab_destroy(tab);
        return NULL;
    }
    wsap_ide_refresh_git_for_active(ide);
    wsap_ide_reveal_path_in_tree(ide, tab->path, false);
    wsap_ide_rebuild_panes(ide);
    wsap_ide_update_title(ide);
    wsap_ide_update_statusbar(ide);
    if (tab->editor && ide->settings.lsp_enabled) {
        wsap_ide_ensure_lsp_for_active(ide);
        schedule_lsp_doc_features(ide, tab, 150u);
    }
    wsap_ide_mark_session_dirty(ide);
    return tab;
}

static uint64_t lsp_pos_to_offset(const struct editor_text *text, wsap_lsp_position pos);

static wsap_tab *open_file_at(wsap_ide *ide, const char *path, uint32_t line, uint32_t col,
                              const wsap_lsp_position *lsp_pos, bool record)
{
    wsap_tab *source = wsap_ide_active_tab(ide);
    uint64_t origin = tab_caret(source);
    wsap_tab *target = open_file_tab(ide, path);
    if (!target) return NULL;
    wsap_editor_view *ev = target->editor;
    if (ev && (line || lsp_pos)) {
        const struct editor_text *text = editor_document_text(ev->doc);
        struct editor_line li;
        uint64_t off = tab_caret(target);
        if (lsp_pos) {
            off = lsp_pos_to_offset(text, *lsp_pos);
        } else if (editor_text_line(text, line - 1u, &li)) {
            uint32_t byte = col ? col - 1u : 0u;
            off = li.start + (byte < li.length ? byte : li.length);
        }
        wsap_cursors_set(&ev->cursors, off, off);
        wsap_editor_view_scroll_to_caret(ev);
        wui_tk_widget_invalidate_flags(&ev->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
        wsap_ide_update_statusbar(ide);
    }
    if (record && (source != target || origin != tab_caret(target))) {
        nav_record(ide, source, origin, true);
        nav_record(ide, target, tab_caret(target), false);
    }
    return target;
}

wsap_tab *wsap_ide_open_file(wsap_ide *ide, const char *path, uint32_t line, uint32_t col)
{
    return open_file_at(ide, path, line, col, NULL, true);
}

void wsap_ide_open_lsp_location(wsap_ide *ide, const char *path, wsap_lsp_position pos)
{
    open_file_at(ide, path, 0, 0, &pos, true);
}

static const char *selected_project_root(const wsap_ide *ide)
{
    const wsap_project_entry *entry = wsap_project_entry_get(ide->project, ide->project_selected);
    return wsap_project_root_path(ide->project, entry ? entry->root_index : 0u);
}

wsap_tab *wsap_ide_open_new_file(wsap_ide *ide)
{
    if (!ide || !ide->active_pane) return NULL;
    wsap_tab *tab = calloc(1u, sizeof(*tab));
    if (!tab) return NULL;
    tab->kind = WSAP_ITEM_EDITOR;
    tab->title = strdup("Untitled");
    /* Save All can prompt long after the user has switched projects. */
    const char *root = selected_project_root(ide);
    if (root) tab->untitled_root = strdup(root);
    wsap_editor_view *view = calloc(1u, sizeof(*view));
    if (!view || !wsap_editor_view_init(view, NULL, true, ide->theme,
                                        ide->fonts, ide->settings.buffer_font_size)) {
        free(view);
        tab_destroy(tab);
        return NULL;
    }
    tab->editor = view;
    attach_editor_callbacks(ide, tab->editor);
    if (!pane_add_tab(ide->active_pane, tab)) {
        tab_destroy(tab);
        return NULL;
    }
    wsap_ide_rebuild_panes(ide);
    wsap_ide_update_title(ide);
    wsap_ide_update_statusbar(ide);
    return tab;
}

static void term_on_context_menu_cb(void *ud, wsap_terminal_view *tv, wui_tk_vec2i pos)
{
    wsap_ide *ide = ud;
    if (!ide || !tv) return;
    ide->focus_part = WSAP_FOCUS_TERMINAL;
    wsap_panels_open_terminal_context_menu(ide, tv, pos);
}

static void term_on_paste_request_cb(void *ud, wsap_terminal_view *tv, bool primary)
{
    wsap_ide *ide = ud;
    if (!ide || !tv || !ide->window) return;
    ide->focus_part = WSAP_FOCUS_TERMINAL;
    ide->ctx_term_view = tv;
    wui_tk_yasl_window_paste(wsap_widget_window(ide, &tv->widget), primary ? WUI_TK_YASL_PRIMARY : WUI_TK_YASL_CLIPBOARD);
}

static void term_on_open_file_cb(void *ud, const char *path, uint32_t line, uint32_t col)
{
    wsap_ide *ide = ud;
    bool floating = wsap_is_float(ide->focused_dock);
    if (!wsap_ide_open_file(ide, path, line, col))
        wsap_ide_show_toast(ide, "Could not open the file", NULL);
    else if (floating)
        wsap_dock_raise(ide, -1);
}

static void term_on_open_url_cb(void *ud, const char *url)
{
    editor_on_open_url_cb(ud, NULL, url);
}

static void ide_term_wake_cb(void *ud)
{
    wsap_ide *ide = ud;
    if (!ide || !ide->term_wake_ready || ide->term_wake_wr < 0) return;
    if (atomic_exchange_explicit(&ide->term_wake_pending, 1, memory_order_seq_cst) == 0) {
        uint64_t one = 1u;
        ssize_t n;
        do {
            n = write(ide->term_wake_wr, &one, sizeof(one));
        } while (n < 0 && errno == EINTR);
        (void)n;
    }
}

static void attach_term_wake(wsap_ide *ide, struct wsap_term *term)
{
    if (ide && ide->term_wake_ready && term) {
        wsap_term_set_wake_cb(term, ide_term_wake_cb, ide);
    }
}

static void on_ide_term_wake(void *ud, int fd, short revents)
{
    (void)revents;
    wsap_ide *ide = ud;
    char drain[64];
    for (;;) {
        ssize_t n = read(fd, drain, sizeof(drain));
        if (n > 0) continue;
        if (n < 0 && errno == EINTR) continue;
        break;
    }
    (void)atomic_exchange_explicit(&ide->term_wake_pending, 0, memory_order_seq_cst);
    if (wsap_ide_poll_terminals(ide) && ide->window) {
        wui_tk_yasl_window_redraw(ide->window);
    }
}

bool wsap_ide_attach_term_wake(wsap_ide *ide, struct yasl_loop *loop)
{
    if (!ide || !loop) return false;
    if (ide->term_wake_ready) return true;
    int wr = -1;
    int rd = wui_tk_platform_eventfd(&wr);
    if (rd < 0) return false;
    int watch = yasl_loop_add_fd(loop, rd, POLLIN, on_ide_term_wake, ide);
    if (watch <= 0) {
        wui_tk_proc_eventfd_close(rd, wr);
        return false;
    }
    ide->loop = loop;
    ide->term_wake_rd = rd;
    ide->term_wake_wr = wr;
    ide->term_wake_watch = watch;
    ide->term_wake_ready = true;
    atomic_store_explicit(&ide->term_wake_pending, 0, memory_order_seq_cst);

    for (size_t i = 0u; i < ide->dock_term_count; i++) {
        attach_term_wake(ide, ide->dock_terms[i].term);
        attach_term_wake(ide, ide->dock_terms[i].split_term);
    }
    wsap_pane *panes[32];
    size_t count = 0u;
    collect_panes(ide->pane_root, panes, 32u, &count);
    for (size_t pi = 0u; pi < count; pi++) {
        for (size_t ti = 0u; ti < panes[pi]->tab_count; ti++) {
            attach_term_wake(ide, panes[pi]->tabs[ti]->term);
        }
    }
    return true;
}

/* The terminal grid reads its family from the shared cell-font session.
 * Scene text uses per-view styles and keeps its own family. */
static void sync_terminal_family(wsap_ide *ide)
{
    wui_tk_font_settings cfg;
    if (!ide->fonts || wui_tk_font_get_settings(ide->fonts, &cfg) != WUI_TK_OK) return;
    const char *name = ide->settings.terminal_font_family;
    cfg.cell_family = name && *name && strcmp(name, "monospace") ? name : NULL;
    if (wui_tk_font_set_settings(ide->fonts, &cfg) != WUI_TK_OK)
        wsap_ide_show_toast(ide, "Could not change the terminal font", NULL);
}

static void sync_pane_fonts(wsap_pane_node *node, const wsap_settings *settings)
{
    if (!node) return;
    if (!node->pane) {
        sync_pane_fonts(node->first, settings);
        sync_pane_fonts(node->second, settings);
        return;
    }
    for (size_t i = 0; i < node->pane->tab_count; i++) {
        wsap_tab *tab = node->pane->tabs[i];
        wsap_editor_view_set_font(tab->editor, settings->buffer_font_family,
                                  settings->buffer_font_size);
        wsap_terminal_view_set_font(tab->term_view, settings->terminal_font_family,
                                    settings->terminal_font_size);
        /* These previews also take their text size from the buffer setting. */
        float *preview_size = NULL;
        if (tab->md_view) preview_size = &tab->md_view->font_size_px;
        else if (tab->table_view) preview_size = &tab->table_view->font_size_px;
        else if (tab->nb_view) preview_size = &tab->nb_view->font_size_px;
        else if (tab->graph_view) preview_size = &tab->graph_view->font_size_px;
        if (preview_size && *preview_size != settings->buffer_font_size) {
            *preview_size = settings->buffer_font_size;
            wui_tk_widget_invalidate_flags(tab_widget(tab), WUI_TK_WIDGET_INVALIDATE_LAYOUT |
                                                            WUI_TK_WIDGET_INVALIDATE_PAINT);
        }
    }
}

void wsap_ide_sync_fonts(wsap_ide *ide)
{
    if (!ide) return;
    sync_terminal_family(ide);
    sync_pane_fonts(ide->pane_root, &ide->settings);
    for (size_t i = 0; i < ide->dock_term_count; i++) {
        wsap_terminal_view_set_font(ide->dock_terms[i].view, ide->settings.terminal_font_family,
                                    ide->settings.terminal_font_size);
        wsap_terminal_view_set_font(ide->dock_terms[i].split_view, ide->settings.terminal_font_family,
                                    ide->settings.terminal_font_size);
    }
    if (ide->window) wui_tk_yasl_window_redraw(ide->window);
}

static void init_terminal_view(wsap_ide *ide, wsap_terminal_view *view, struct wsap_term *term)
{
    sync_terminal_family(ide);
    float size = ide->settings.terminal_font_size;
    wsap_terminal_view_init(view, term, ide->theme, ide->fonts, size);
    view->icon_cache = ide->icon_cache;
    wsap_terminal_view_set_font(view, ide->settings.terminal_font_family, size);
    view->on_key = term_on_key_cb;
    view->on_context_menu = term_on_context_menu_cb;
    view->on_paste_request = term_on_paste_request_cb;
    view->cb_ud = ide;
    view->project = ide->project;
    view->on_open_url = term_on_open_url_cb;
    wsap_terminal_view_set_open_file_cb(view, term_on_open_file_cb, ide);
    view->caret.window_inactive = &ide->window_inactive;
}

static wsap_tab *open_terminal_tab_at(wsap_ide *ide, const char *cmd, const char *title,
                                      const char *cwd)
{
    if (!ide || !ide->active_pane) return NULL;
    wsap_tab *tab = calloc(1u, sizeof(*tab));
    if (!tab) return NULL;
    tab->kind = WSAP_ITEM_TERMINAL;
    tab->title = strdup(title && title[0] ? title : "Terminal");
    if (!cwd && ide->project && wsap_project_root_count(ide->project))
        cwd = wsap_project_root_path(ide->project, 0u);
    tab->term = wsap_term_create(100, 28, cwd, cmd, tab->title);
    if (!tab->term) {
        tab_destroy(tab);
        return NULL;
    }
    wsap_terminal_view *tv = calloc(1u, sizeof(*tv));
    if (!tv) {
        tab_destroy(tab);
        return NULL;
    }
    attach_term_wake(ide, tab->term);
    init_terminal_view(ide, tv, tab->term);
    tab->term_view = tv;
    if (!pane_add_tab(ide->active_pane, tab)) {
        tab_destroy(tab);
        return NULL;
    }
    ide->focus_part = WSAP_FOCUS_TERMINAL;
    wsap_ide_rebuild_panes(ide);
    wsap_ide_update_title(ide);
    wsap_ide_update_statusbar(ide);
    return tab;
}

wsap_tab *wsap_ide_open_terminal_tab(wsap_ide *ide, const char *cmd, const char *title)
{
    return open_terminal_tab_at(ide, cmd, title, NULL);
}

void wsap_ide_close_dock(wsap_ide *ide, int dock)
{
    if (ide && wsap_is_float(dock) && ide->dock_panel_count[dock]) {
        wsap_ide_toggle_float(ide, ide->dock_active_panel[dock], true);
        return;
    }
    bool *open = dock_open_flag(ide, dock);
    if (!open) return;
    *open = false;
    wui_tk_widget_set_hidden(dock_widget_for(ide, dock), true);
    wsap_ide_focus_active_content(ide);
    wsap_ide_update_statusbar(ide);
    wsap_ide_mark_session_dirty(ide);
}

void wsap_ide_toggle_dock(wsap_ide *ide, int dock)
{
    bool *open = dock_open_flag(ide, dock);
    if (!open) return;
    if (*open) {
        wsap_ide_close_dock(ide, dock);
    } else if (ide->dock_panel_count[dock]) {
        wsap_ide_activate_dock_panel(ide, ide->dock_active_panel[dock]);
    } else {
        for (int d = WSAP_DOCK_COUNT; d < WSAP_DOCK_CAP; d++) {
            if (ide->dock_panel_count[d] && ide->floating[d - WSAP_DOCK_COUNT].home == dock) {
                wsap_ide_toggle_float(ide, ide->dock_active_panel[d], true);
                break;
            }
        }
    }
}

void wsap_ide_activate_dock_panel(wsap_ide *ide, wsap_dock_panel_id panel_id)
{
    if (!ide) return;
    int dock = -1;
    if (!find_dock_panel(ide, panel_id, &dock, NULL)) return;
    ide->dock_active_panel[dock] = panel_id;
    sync_legacy_panel_enum(ide, panel_id);
    bool *open = dock_open_flag(ide, dock);
    if (open) *open = true;
    ide->active_dock = dock;
    wui_tk_widget *dw = dock_widget_for(ide, dock);
    if (dw) wui_tk_widget_set_hidden(dw, ide->zoomed && !wsap_is_float(dock));
    wsap_panels_rebuild_slot(ide, dock);
    sync_bottom_chrome(ide);
    wsap_ide_mark_session_dirty(ide);
}

static void set_dock_focus(wsap_ide *ide, int dock)
{
    ide->focused_dock = ide->active_dock = dock;
    switch (ide->dock_active_panel[dock]) {
    case WSAP_PANEL_TERMINAL: ide->focus_part = WSAP_FOCUS_TERMINAL; break;
    case WSAP_PANEL_DEBUG:
    case WSAP_PANEL_CONSOLE: ide->focus_part = WSAP_FOCUS_DEBUG_PANEL; break;
    case WSAP_PANEL_SEARCH: ide->focus_part = WSAP_FOCUS_SEARCH_PANEL; break;
    case WSAP_PANEL_GIT: ide->focus_part = WSAP_FOCUS_GIT_PANEL; break;
    case WSAP_PANEL_PROBLEMS:
    case WSAP_PANEL_DIAGNOSTICS: ide->focus_part = WSAP_FOCUS_DIAGNOSTICS; break;
    case WSAP_PANEL_CALL_HIERARCHY: ide->focus_part = WSAP_FOCUS_CALL_HIERARCHY; break;
    case WSAP_PANEL_OUTLINE: ide->focus_part = WSAP_FOCUS_OUTLINE_PANEL; break;
    default: ide->focus_part = WSAP_FOCUS_PROJECT_PANEL; break;
    }
}

void wsap_ide_focus_dock_panel(wsap_ide *ide, wsap_dock_panel_id panel_id)
{
    int dock = wsap_ide_dock_of_panel(ide, panel_id);
    if (dock < 0) return;
    wsap_ide_activate_dock_panel(ide, panel_id);
    wsap_ide_refocus_dock(ide, dock);
}

void wsap_ide_refocus_dock(wsap_ide *ide, int dock)
{
    if (!wsap_dock_is_open(ide, dock)) return;
    wsap_dock_raise(ide, dock);
    set_dock_focus(ide, dock);

    /* Rebuilding a dock replaces its inputs and detaches live terminal views. */
    wui_tk_widget *body = wsap_dock_body_for(ide, dock);
    wui_tk_widget *target = body ? body->last_child : NULL;
    switch (ide->dock_active_panel[dock]) {
    case WSAP_PANEL_TERMINAL:
        if (ide->dock_term_view) target = &ide->dock_term_view->widget;
        break;
    case WSAP_PANEL_DEBUG:
    case WSAP_PANEL_CONSOLE:
        if (ide->dock_watch_input) target = wui_tk_input_widget(ide->dock_watch_input);
        break;
    case WSAP_PANEL_SEARCH:
        if (ide->dock_search_input) target = wui_tk_input_widget(ide->dock_search_input);
        break;
    case WSAP_PANEL_GIT:
        if (ide->dock_commit_input) target = wui_tk_input_widget(ide->dock_commit_input);
        else if (ide->dock_git_commit) target = ide->dock_git_commit;
        break;
    default: break;
    }
    wui_tk_widget_focus(target);
}

/* Transfer a contiguous group in one pass. Rebuild the source first so borrowed
 * terminal views and input references are detached before the destination mounts. */
void wsap_dock_transfer(wsap_ide *ide, wsap_dock_panel_id panel, bool group,
                        int dst, size_t index)
{
    int src;
    size_t first;
    if (!ide || dst < 0 || dst >= WSAP_DOCK_CAP ||
        (wsap_is_float(dst) && !wsap_dock_body_for(ide, dst)) ||
        !find_dock_panel(ide, panel, &src, &first)) return;
    size_t n = group ? ide->dock_panel_count[src] : 1u;
    bool move_focus = ide->focused_dock == src && ide->dock_active_panel[src] == panel;
    if (group) first = 0u;
    if (src == dst && group) return;
    if (src != dst && ide->dock_panel_count[dst] + n > WSAP_DOCK_PANEL_MAX) return;
    wsap_dock_panel_id moved[WSAP_DOCK_PANEL_MAX];
    wsap_dock_panel_id *from = ide->dock_panels[src], *to = ide->dock_panels[dst];
    memcpy(moved, from + first, n * sizeof(*from));
    ide->dock_panel_count[src] -= n;
    size_t remain = ide->dock_panel_count[src];
    memmove(from + first, from + first + n, (remain - first) * sizeof(*from));
    if (src == dst && index > first) index--;
    size_t count = ide->dock_panel_count[dst];
    if (index > count) index = count;
    memmove(to + index + n, to + index, (count - index) * sizeof(*to));
    memcpy(to + index, moved, n * sizeof(*to));
    ide->dock_panel_count[dst] += n;
    if (src != dst) {
        if (!remain) {
            bool *open = dock_open_flag(ide, src);
            if (open) *open = false;
            if (!wsap_is_float(src)) wui_tk_widget_set_hidden(dock_widget_for(ide, src), true);
        } else if (ide->dock_active_panel[src] == panel) {
            ide->dock_active_panel[src] = from[first < remain ? first : remain - 1u];
            sync_legacy_panel_enum(ide, ide->dock_active_panel[src]);
        }
        wsap_panels_rebuild_slot(ide, src);
    }
    if (wsap_is_float(src) || wsap_is_float(dst) || move_focus)
        wsap_ide_focus_dock_panel(ide, panel);
    else wsap_ide_activate_dock_panel(ide, panel);
    if (ide->window) wui_tk_yasl_window_redraw(ide->window);
}

void wsap_ide_move_dock_panel(wsap_ide *ide, wsap_dock_panel_id panel,
                              int dst, size_t index)
{
    wsap_dock_transfer(ide, panel, false, dst, index);
}

static wsap_terminal_view *new_dock_terminal_at(wsap_ide *ide, const char *cwd)
{
    if (!ide) return NULL;
    if (ide->dock_term_count == ide->dock_term_cap) {
        size_t new_cap = ide->dock_term_cap ? ide->dock_term_cap * 2u : 4u;
        wsap_dock_terminal *grown = realloc(ide->dock_terms, new_cap * sizeof(*grown));
        if (!grown) return NULL;
        ide->dock_terms = grown;
        ide->dock_term_cap = new_cap;
    }

    char title[64];
    snprintf(title, sizeof(title), "Terminal %zu", ide->dock_term_seq + 1u);
    if (!cwd && ide->project && wsap_project_root_count(ide->project))
        cwd = wsap_project_root_path(ide->project, 0u);
    struct wsap_term *term = wsap_term_create(100, 14, cwd, NULL, title);
    if (!term) return NULL;

    wsap_terminal_view *view = calloc(1u, sizeof(*view));
    if (!view) {
        wsap_term_destroy(term);
        return NULL;
    }
    attach_term_wake(ide, term);
    init_terminal_view(ide, view, term);

    ide->dock_term_seq++;
    wsap_dock_terminal *slot = &ide->dock_terms[ide->dock_term_count];
    *slot = (wsap_dock_terminal){ .term = term, .view = view };
    snprintf(slot->title, sizeof(slot->title), "%s", title);
    ide->dock_term_active = ide->dock_term_count;
    ide->dock_term_count++;
    sync_active_dock_term(ide);

    wsap_ide_focus_dock_panel(ide, WSAP_PANEL_TERMINAL);
    return view;
}

wsap_terminal_view *wsap_ide_new_dock_terminal(wsap_ide *ide)
{
    return new_dock_terminal_at(ide, NULL);
}

/* Reopening a terminal starts a fresh shell. Never record or replay a command. */
static void remember_closed_item(wsap_ide *ide, wsap_item_kind kind, char *path)
{
    if (!path) return;
    wsap_closed_tab *items = realloc(ide->closed_tabs,
                                     (ide->closed_count + 1u) * sizeof(*items));
    if (!items) {
        free(path);
        return;
    }
    ide->closed_tabs = items;
    items[ide->closed_count++] = (wsap_closed_tab){ path, kind };
}

void wsap_ide_close_dock_terminal(wsap_ide *ide, size_t index)
{
    if (!ide || index >= ide->dock_term_count) return;
    const wsap_dock_terminal *dt = &ide->dock_terms[index];
    remember_closed_item(ide, WSAP_ITEM_TERMINAL,
                         wsap_term_cwd(dt->active_side && dt->split_term ? dt->split_term : dt->term));
    destroy_dock_terminal(ide, &ide->dock_terms[index]);

    size_t tail = ide->dock_term_count - index - 1u;
    if (tail > 0u) {
        memmove(&ide->dock_terms[index], &ide->dock_terms[index + 1u],
                tail * sizeof(*ide->dock_terms));
    }
    ide->dock_term_count--;
    if (ide->dock_term_count == 0u) {
        sync_active_dock_term(ide);
        int term_dock = wsap_ide_dock_of_panel(ide, WSAP_PANEL_TERMINAL);
        if (term_dock < 0) term_dock = WSAP_DOCK_BOTTOM;
        if (wsap_is_float(term_dock)) wsap_panels_rebuild_slot(ide, term_dock);
        else wsap_ide_close_dock(ide, term_dock);
        return;
    }

    if (index < ide->dock_term_active) {
        ide->dock_term_active--;
    } else if (ide->dock_term_active >= ide->dock_term_count) {
        ide->dock_term_active = ide->dock_term_count - 1u;
    }
    sync_active_dock_term(ide);
    int term_dock = wsap_ide_dock_of_panel(ide, WSAP_PANEL_TERMINAL);
    if (term_dock < 0) term_dock = WSAP_DOCK_BOTTOM;
    wsap_panels_rebuild_slot(ide, term_dock);
    if (wsap_dock_is_open(ide, term_dock) &&
        ide->dock_active_panel[term_dock] == WSAP_PANEL_TERMINAL &&
        ide->dock_term_view) {
        wui_tk_widget_focus(&ide->dock_term_view->widget);
    }
    sync_bottom_chrome(ide);
}

void wsap_ide_select_dock_terminal(wsap_ide *ide, size_t index)
{
    if (!ide || index >= ide->dock_term_count) return;
    ide->dock_term_active = index;
    sync_active_dock_term(ide);
    wsap_ide_focus_dock_panel(ide, WSAP_PANEL_TERMINAL);
}

wsap_terminal_view *wsap_ide_split_dock_terminal(wsap_ide *ide, size_t index)
{
    return wsap_ide_split_dock_terminal_at(ide, index, WSAP_SPLIT_HORIZONTAL, false);
}

static void exchange_terminal_sides(wsap_dock_terminal *dt)
{
    wsap_terminal_view *view = dt->view;
    struct wsap_term *term = dt->term;
    dt->view = dt->split_view;
    dt->term = dt->split_term;
    dt->split_view = view;
    dt->split_term = term;
}

wsap_terminal_view *wsap_ide_split_dock_terminal_at(wsap_ide *ide, size_t index,
                                                    wsap_split_dir dir, bool before)
{
    if (!ide || index >= ide->dock_term_count) return NULL;
    wsap_dock_terminal *dt = &ide->dock_terms[index];
    if (dt->split_term && dt->split_view) {
        wsap_ide_focus_dock_terminal_side(ide, index, before ? 0u : 1u);
        return before ? dt->view : dt->split_view;
    }
    const char *cwd = (ide->project && wsap_project_root_count(ide->project) > 0u)
        ? wsap_project_root_path(ide->project, 0u) : NULL;
    struct wsap_term *term = wsap_term_create(60, 14, cwd, NULL, dt->title[0] ? dt->title : "Terminal");
    if (!term) return NULL;
    wsap_terminal_view *view = calloc(1u, sizeof(*view));
    if (!view) {
        wsap_term_destroy(term);
        return NULL;
    }
    attach_term_wake(ide, term);
    init_terminal_view(ide, view, term);

    dt->split_term = term;
    dt->split_view = view;
    dt->split_dir = dir;
    if (before) exchange_terminal_sides(dt);
    dt->active_side = before ? 0u : 1u;
    ide->dock_term_active = index;
    sync_active_dock_term(ide);

    wsap_ide_focus_dock_panel(ide, WSAP_PANEL_TERMINAL);
    return view;
}

void wsap_ide_close_focused_terminal(wsap_ide *ide)
{
    if (!ide || ide->dock_term_active >= ide->dock_term_count) return;
    size_t index = ide->dock_term_active;
    wsap_dock_terminal *dt = &ide->dock_terms[index];
    if (dt->split_view) {
        /* Promote the other side without restarting its process or scrollback. */
        if (!dt->active_side) exchange_terminal_sides(dt);
        wsap_ide_close_dock_terminal_split(ide, index);
    } else {
        wsap_ide_close_dock_terminal(ide, index);
    }
}

void wsap_ide_close_dock_terminal_split(wsap_ide *ide, size_t index)
{
    if (!ide || index >= ide->dock_term_count) return;
    wsap_dock_terminal *dt = &ide->dock_terms[index];
    if (!dt->split_view && !dt->split_term) return;
    remember_closed_item(ide, WSAP_ITEM_TERMINAL, wsap_term_cwd(dt->split_term));
    destroy_terminal_side(ide, &dt->split_view, &dt->split_term);
    dt->split_dir = WSAP_SPLIT_NONE;
    dt->active_side = 0u;
    sync_active_dock_term(ide);
    int term_dock = wsap_ide_dock_of_panel(ide, WSAP_PANEL_TERMINAL);
    if (term_dock < 0) term_dock = WSAP_DOCK_BOTTOM;
    wsap_panels_rebuild_slot(ide, term_dock);
    if (wsap_dock_is_open(ide, term_dock) &&
        ide->dock_active_panel[term_dock] == WSAP_PANEL_TERMINAL &&
        ide->dock_term_view) {
        wui_tk_widget_focus(&ide->dock_term_view->widget);
    }
}

void wsap_ide_focus_dock_terminal_side(wsap_ide *ide, size_t index, uint8_t side)
{
    if (!ide || index >= ide->dock_term_count) return;
    wsap_dock_terminal *dt = &ide->dock_terms[index];
    ide->dock_term_active = index;
    dt->active_side = (side == 1u && dt->split_term && dt->split_view) ? 1u : 0u;
    sync_active_dock_term(ide);
    ide->focus_part = WSAP_FOCUS_TERMINAL;
    ide->active_dock = wsap_ide_dock_of_panel(ide, WSAP_PANEL_TERMINAL);
    ide->focused_dock = ide->active_dock;
    if (ide->dock_term_view && !ide->zoomed && !wui_tk_widget_has_focus(&ide->dock_term_view->widget)) {
        wui_tk_widget_focus(&ide->dock_term_view->widget);
    }
}

void wsap_ide_toggle_bottom_terminal(wsap_ide *ide)
{
    if (!ide) return;
    int term_dock = wsap_ide_dock_of_panel(ide, WSAP_PANEL_TERMINAL);
    if (term_dock < 0) term_dock = WSAP_DOCK_BOTTOM;
    if (!wsap_dock_is_open(ide, term_dock) ||
        ide->dock_active_panel[term_dock] != WSAP_PANEL_TERMINAL) {
        wsap_ide_focus_dock_panel(ide, WSAP_PANEL_TERMINAL);
    } else {
        wsap_ide_close_dock(ide, term_dock);
    }
}

static void refresh_git_graph(wsap_ide *ide, wsap_git_graph_view *graph)
{
    wsap_git_commit_info *commits = NULL;
    size_t count = 0;
    if (ide->git) wsap_git_list_commits(ide->git, WSAP_GRAPH_COMMIT_LIMIT, &commits, &count);
    wsap_history_request(ide, commits, count);
    wsap_git_graph_view_set_commits(graph, commits, count);
    wsap_git_commits_free(commits, count);
    for (size_t i = 0; i < graph->commit_count; ++i) {
        if (!strcmp(graph->commits[i].hash, ide->git_history_selected)) {
            graph->selected = i;
            graph->scroll_row = i > 2 ? (int)i - 2 : 0;
            break;
        }
    }
}

void wsap_ide_open_git_graph(wsap_ide *ide)
{
    if (!ide || !ide->active_pane) return;
    wsap_pane *pane = ide->active_pane;
    for (size_t i = 0; i < pane->tab_count; i++) {
        if (pane->tabs[i]->graph_view) {
            refresh_git_graph(ide, pane->tabs[i]->graph_view);
            ide->focus_part = WSAP_FOCUS_GIT_GRAPH;
            wsap_ide_activate_tab(ide, pane, i);
            return;
        }
    }
    wsap_ide_open_special_tab(ide, WSAP_ITEM_GIT_GRAPH, "Git History", NULL);
}

static wsap_tab *open_special_tab(wsap_ide *ide, wsap_item_kind kind, const char *title,
                                  const char *path, const char *src, size_t len)
{
    if (!ide || !ide->active_pane) return NULL;
    wsap_tab *tab = calloc(1u, sizeof(*tab));
    if (!tab) return NULL;
    tab->kind = kind;
    tab->title = strdup(title ? title : "View");
    tab->path = path ? strdup(path) : NULL;

    switch (kind) {
    case WSAP_ITEM_MARKDOWN:
        tab->md_view = calloc(1u, sizeof(*tab->md_view));
        if (tab->md_view) {
            wsap_md_view_init(tab->md_view, path, src ? src : "", len,
                              ide->theme, ide->fonts, ide->settings.buffer_font_size);
        }
        break;
    case WSAP_ITEM_SVG:
        tab->img_view = calloc(1u, sizeof(*tab->img_view));
        if (tab->img_view && path) {
            wsap_img_view_init(tab->img_view, path, true, ide->theme, ide->fonts);
        }
        break;
    case WSAP_ITEM_TABLE:
        tab->table_view = calloc(1u, sizeof(*tab->table_view));
        if (tab->table_view) {
            wsap_table_view_init(tab->table_view, path, src ? src : "", len,
                                 ide->theme, ide->fonts, ide->settings.buffer_font_size);
        }
        break;
    case WSAP_ITEM_GIT_GRAPH:
        tab->graph_view = calloc(1u, sizeof(*tab->graph_view));
        if (!tab->graph_view) {
            tab_destroy(tab);
            return NULL;
        }
        wsap_git_graph_view_init(tab->graph_view, ide->theme, ide->fonts,
                                 ide->settings.buffer_font_size);
        tab->graph_view->on_open_commit = graph_on_open_commit_cb;
        tab->graph_view->open_commit_ud = ide;
        wui_tk_widget_set_tooltip(&tab->graph_view->widget,
                                  "Click a commit or press Enter to open its details");
        refresh_git_graph(ide, tab->graph_view);
        break;
    case WSAP_ITEM_DIFF: {
        wsap_editor_view *view = calloc(1u, sizeof(*view));
        struct editor_document *doc = view ? editor_document_create_snapshot(src, len) : NULL;
        if (!doc || !wsap_editor_view_init(view, doc, true, ide->theme, ide->fonts,
                                            ide->settings.buffer_font_size)) {
            free(view);
            tab_destroy(tab);
            return NULL;
        }
        tab->editor = view;
        view->read_only = true;
        view->icon_cache = ide->icon_cache;
        view->caret.window_inactive = &ide->window_inactive;
        wsap_editor_view_set_font(view, ide->settings.buffer_font_family,
                                  ide->settings.buffer_font_size);
        wsap_editor_view_set_lang(view, WSAP_LANG_DIFF);
        break;
    }
    case WSAP_ITEM_SETTINGS:
        tab->custom_root = wsap_panels_build_settings_view(ide);
        break;
    case WSAP_ITEM_KEYMAP:
        tab->custom_root = wsap_panels_build_keymap_view(ide);
        break;
    case WSAP_ITEM_DIAGNOSTICS:
        tab->custom_root = wsap_panels_build_diagnostics_view(ide);
        break;
    default:
        tab_destroy(tab);
        return NULL;
    }
    if (!pane_add_tab(ide->active_pane, tab)) {
        tab_destroy(tab);
        return NULL;
    }
    if (kind == WSAP_ITEM_DIFF) ide->focus_part = WSAP_FOCUS_EDITOR;
    if (kind == WSAP_ITEM_GIT_GRAPH) ide->focus_part = WSAP_FOCUS_GIT_GRAPH;
    wsap_ide_rebuild_panes(ide);
    wsap_ide_update_title(ide);
    wsap_ide_update_statusbar(ide);
    return tab;
}

wsap_tab *wsap_ide_open_special_tab(wsap_ide *ide, wsap_item_kind kind,
                                    const char *title, const char *path)
{
    if (!ide || !ide->active_pane) return NULL;
    size_t len = 0;
    char *src = path ? read_file_all(path, &len) : NULL;
    wsap_tab *tab = open_special_tab(ide, kind, title, path, src, len);
    free(src);
    return tab;
}

wsap_tab *wsap_ide_open_git_diff(wsap_ide *ide, const char *rel_path, bool staged)
{
    if (!ide || !ide->git || !rel_path || !*rel_path) return NULL;
    wsap_git_diff diff = { 0 };
    wsap_git_err err = wsap_git_diff_file(ide->git, rel_path, staged, &diff);
    wsap_tab *tab = NULL;
    if (err != WSAP_GIT_OK) {
        const char *detail = wsap_git_last_error(ide->git);
        wsap_ide_show_toast(ide, detail && *detail ? detail : "Git diff failed", NULL);
    } else if (!diff.patch || !diff.patch[0]) {
        wsap_ide_show_toast(ide, "No diff output", NULL);
    } else {
        char title[160];
        snprintf(title, sizeof(title), "%s: %s", staged ? "Staged" : "Diff", basename_of(rel_path));
        tab = open_special_tab(ide, WSAP_ITEM_DIFF, title, NULL, diff.patch, strlen(diff.patch));
        if (!tab) wsap_ide_show_toast(ide, "Could not open Git diff", NULL);
    }
    wsap_git_diff_free(&diff);
    return tab;
}

wsap_tab *wsap_ide_open_commit(wsap_ide *ide, const char *hash)
{
    if (!ide) return NULL;
    if (!ide->git) {
        wsap_ide_show_toast(ide, "No Git repository open", NULL);
        return NULL;
    }
    char full[41];
    wsap_git_err err = wsap_git_resolve_commit(ide->git, hash, full);
    if (err != WSAP_GIT_OK) {
        wsap_ide_show_toast(ide, err == WSAP_GIT_ERR_INVALID
            ? "No commit diff for uncommitted changes" : "Could not find this commit", NULL);
        return NULL;
    }

    /* A tab's shortened title is only for display. Blame and History may
     * supply different prefix lengths for the same commit. */
    wsap_pane *panes[32];
    size_t pcount = 0u;
    collect_panes(ide->pane_root, panes, 32u, &pcount);
    for (size_t pi = 0; pi < pcount; ++pi) {
        for (size_t ti = 0; ti < panes[pi]->tab_count; ++ti) {
            wsap_tab *tab = panes[pi]->tabs[ti];
            if (tab && tab->kind == WSAP_ITEM_DIFF && !strcmp(tab->commit_hash, full)) {
                ide->focus_part = WSAP_FOCUS_EDITOR;
                wsap_ide_activate_tab(ide, panes[pi], ti);
                return tab;
            }
        }
    }

    char *details = NULL;
    size_t len = 0;
    if (wsap_git_commit_details(ide->git, full, &details, &len) != WSAP_GIT_OK) {
        wsap_ide_show_toast(ide, "Could not load commit details", NULL);
        return NULL;
    }
    char title[32];
    snprintf(title, sizeof(title), "commit %.8s", full);
    wsap_tab *tab = open_special_tab(ide, WSAP_ITEM_DIFF, title, NULL, details, len);
    free(details);
    if (tab) {
        memcpy(tab->commit_hash, full, sizeof(full));
        wsap_panels_git_reveal_commit(ide, full);
    } else {
        wsap_ide_show_toast(ide, "Could not open commit details", NULL);
    }
    return tab;
}

typedef enum wsap_close_op_kind {
    WSAP_CLOSE_NONE = 0,
    WSAP_CLOSE_SINGLE,
    WSAP_CLOSE_OTHERS,
    WSAP_CLOSE_SIDE_LEFT,
    WSAP_CLOSE_SIDE_RIGHT,
    WSAP_CLOSE_ALL,
    WSAP_CLOSE_FOLDER,
    WSAP_CLOSE_ALL_FOLDERS,
    WSAP_CLOSE_QUIT,
} wsap_close_op_kind;

static bool tab_is_dirty(const wsap_tab *t)
{
    return t && t->editor && t->editor->doc && editor_document_modified(t->editor->doc);
}

static bool find_tab_in_panes(const wsap_ide *ide, const wsap_tab *target,
                              wsap_pane **out_pane, size_t *out_idx)
{
    if (!ide || !target || !ide->pane_root) return false;
    wsap_pane *panes[32];
    size_t pcount = 0u;
    collect_panes(ide->pane_root, panes, 32u, &pcount);
    for (size_t pi = 0u; pi < pcount; pi++) {
        for (size_t ti = 0u; ti < panes[pi]->tab_count; ti++) {
            if (panes[pi]->tabs[ti] == target) {
                if (out_pane) *out_pane = panes[pi];
                if (out_idx) *out_idx = ti;
                return true;
            }
        }
    }
    return false;
}

static bool path_in_other_open_tab(const wsap_ide *ide, const wsap_tab *skip, const char *path)
{
    if (!ide || !path || !path[0] || !ide->pane_root) return false;
    wsap_pane *panes[32];
    size_t pcount = 0u;
    collect_panes(ide->pane_root, panes, 32u, &pcount);
    for (size_t pi = 0u; pi < pcount; pi++) {
        for (size_t ti = 0u; ti < panes[pi]->tab_count; ti++) {
            const wsap_tab *t = panes[pi]->tabs[ti];
            if (t == skip || !t || !t->editor || !t->editor->doc) continue;
            const char *tp = editor_document_path(t->editor->doc);
            if (tp && strcmp(tp, path) == 0) return true;
        }
    }
    return false;
}

static void lsp_send_did_close_for_tab(wsap_ide *ide, const wsap_tab *tab)
{
    if (!ide || !tab || !tab->editor || !tab->editor->doc) return;
    const char *path = editor_document_path(tab->editor->doc);
    if (!path || !path[0] || path_in_other_open_tab(ide, tab, path)) return;
    const char *lid = tab->editor->syntax ? lsp_lang_id(wsap_syntax_lang(tab->editor->syntax)) : NULL;
    wsap_lsp_pool_slot *slot = lsp_pool_slot_for_lang(ide, lid);
    bool send_primary = slot && slot->primary && slot->initialized;
    bool send_aux = slot && slot->aux && slot->aux_initialized;
    if (!send_primary && !send_aux) return;
    char *uri = wsap_lsp_path_to_uri(path);
    if (!uri) return;
    if (send_primary) (void)wsap_lsp_did_close(slot->primary, uri);
    if (send_aux) (void)wsap_lsp_did_close(slot->aux, uri);
    free(uri);
}

static void lsp_send_did_save_for_tab(wsap_ide *ide, wsap_tab *tab, const char *path)
{
    if (!ide || !tab || !tab->editor || !path || !path[0]) return;
    const char *lid = tab->editor->syntax ? lsp_lang_id(wsap_syntax_lang(tab->editor->syntax)) : NULL;
    wsap_lsp_pool_slot *slot = lsp_pool_slot_for_lang(ide, lid);
    bool send_primary = slot && slot->primary && slot->initialized;
    bool send_aux = slot && slot->aux && slot->aux_initialized;
    if (!send_primary && !send_aux) return;
    char *uri = wsap_lsp_path_to_uri(path);
    if (!uri) return;
    if (send_primary) wsap_lsp_did_save(slot->primary, uri, NULL);
    if (send_aux) wsap_lsp_did_save(slot->aux, uri, NULL);
    free(uri);
}

static const char *untitled_save_root(const wsap_ide *ide, const wsap_tab *tab)
{
    if (tab->untitled_root) {
        for (size_t i = 0; i < wsap_project_root_count(ide->project); ++i) {
            const char *root = wsap_project_root_path(ide->project, i);
            if (!strcmp(root, tab->untitled_root)) return root;
        }
    }
    return selected_project_root(ide);
}

static void open_save_as_prompt_for(wsap_ide *ide, wsap_tab *tab, bool from_save_all)
{
    if (!ide) return;
    ide->save_as_target = tab;
    ide->save_as_target_lost = false;
    ide->save_as_from_save_all = from_save_all;
    const char *root = untitled_save_root(ide, tab);
    char title[sizeof(ide->modal_title)] = "Save As";
    if (root) snprintf(title, sizeof(title), "Save As — %s", basename_of(root));
    wsap_modals_open_prompt(ide, WSAP_PROMPT_SAVE_AS, title, "");
}

static bool reload_external_tab(wsap_ide *ide, wsap_tab *tab)
{
    wsap_editor_view *view = tab->editor;
    const struct wsap_cursor *pc = wsap_cursors_primary_const(&view->cursors);
    uint64_t caret = pc ? pc->head : 0;
    uint64_t anchor = pc ? pc->anchor : caret;
    /* Reload replaces only the document. The view keeps its scroll offsets. */
    if (!editor_document_reload(view->doc)) return false;
    uint64_t length = editor_text_length(editor_document_text(view->doc));
    wsap_cursors_set(&view->cursors, anchor < length ? anchor : length,
                     caret < length ? caret : length);
    tab->disk_conflict = false;
    wsap_editor_view_reparse(view, true);
    wsap_editor_view_notify_change(view);
    wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    if (ide->sym_index)
        wsap_symbol_index_invalidate_path(ide->sym_index, editor_document_path(view->doc));
    ide->watch_refresh_git = true;
    return true;
}

static bool warn_external_change(wsap_ide *ide, wsap_tab *tab)
{
    if (tab->disk_conflict) return false;
    tab->disk_conflict = true;
    char msg[256];
    snprintf(msg, sizeof(msg), "%.160s changed or was removed on disk. Buffer preserved.",
             basename_of(editor_document_path(tab->editor->doc)));
    wsap_ide_show_toast(ide, msg, NULL);
    return true;
}

static void confirm_external_overwrite(void *ud);

static void handle_save_conflict(wsap_ide *ide, wsap_tab *tab, bool interactive)
{
    struct editor_document *doc = tab->editor->doc;
    const char *path = editor_document_path(doc);
    if (!tab_is_dirty(tab) && reload_external_tab(ide, tab)) {
        wsap_ide_show_toast(ide, "Reloaded changes from disk", NULL);
        return;
    }
    if (!interactive || ide->modal_kind != WSAP_MODAL_NONE) {
        warn_external_change(ide, tab);
        return;
    }
    struct editor_file_state state = {0};
    if (!editor_file_state_get(path, &state) && errno != ENOENT) {
        wsap_ide_show_toast(ide, "Cannot check the file on disk. Use Save As to keep your edits.", NULL);
        return;
    }
    char msg[512];
    snprintf(msg, sizeof(msg), state.present
        ? "Overwrite the changes to %.180s? Use Save As to keep both versions."
        : "Recreate %.180s here with the current buffer?",
        basename_of(path));
    tab->disk_conflict = true;
    ide->overwrite_target = tab;
    ide->overwrite_state = state;
    ide->overwrite_revision = editor_document_revision(doc);
    wsap_modals_confirm_action(ide, state.present ? "File Changed on Disk" : "File Removed",
                               msg, state.present ? "Overwrite" : "Recreate",
                               confirm_external_overwrite, ide);
}

static bool save_tab_write_version(wsap_ide *ide, wsap_tab *tab, bool notify_user,
                                   const struct editor_file_state *confirmed)
{
    if (!ide || !tab || !tab->editor || !tab->editor->doc) return false;
    const char *path = editor_document_path(tab->editor->doc);
    if (!path || !path[0]) {
        if (notify_user) {
            open_save_as_prompt_for(ide, tab, false);
        }
        return false;
    }
    bool ok = confirmed ? editor_document_save_confirmed(tab->editor->doc, confirmed)
                        : editor_document_save(tab->editor->doc);
    if (!ok && errno == ESTALE) {
        handle_save_conflict(ide, tab, notify_user && !ide->save_all_active);
        return false;
    }
    if (ok) {
        tab->disk_conflict = false;
        if (ide->sym_index) {
            char norm[PATH_MAX];
            wsap_symbol_index_invalidate_path(ide->sym_index,
                                              realpath(path, norm) ? norm : path);
        }
        lsp_send_did_save_for_tab(ide, tab, path);
        if (tab == wsap_ide_active_tab(ide)) wsap_ide_refresh_git_for_active(ide);
        if (notify_user) {
            wsap_ide_rebuild_panes(ide);
        }
        wsap_ide_update_title(ide);
        wsap_ide_update_statusbar(ide);
        if (notify_user) {
            wsap_ide_show_toast(ide, "Saved file", NULL);
        }
    } else if (notify_user) {
        wsap_ide_show_toast(ide, "Save failed", NULL);
    }
    return ok;
}

static bool save_tab_write_now(wsap_ide *ide, wsap_tab *tab, bool notify_user)
{
    return save_tab_write_version(ide, tab, notify_user, NULL);
}

static void confirm_external_overwrite(void *ud)
{
    wsap_ide *ide = ud;
    wsap_tab *tab = ide->overwrite_target;
    ide->overwrite_target = NULL;
    if (!tab || !find_tab_in_panes(ide, tab, NULL, NULL) || !tab->disk_conflict || !tab->editor ||
        !tab->editor->doc || editor_document_revision(tab->editor->doc) != ide->overwrite_revision) {
        wsap_ide_show_toast(ide, "Buffer changed or closed. Save cancelled.", NULL);
        return;
    }
    save_tab_write_version(ide, tab, true, &ide->overwrite_state);
}

typedef struct rev_text_edit {
    uint64_t start;
    uint64_t end;
    const char *new_text;
} rev_text_edit;

static int cmp_rev_edit_desc(const void *a, const void *b)
{
    const rev_text_edit *ea = a;
    const rev_text_edit *eb = b;
    if (ea->start > eb->start) return -1;
    if (ea->start < eb->start) return 1;
    if (ea->end > eb->end) return -1;
    if (ea->end < eb->end) return 1;
    return 0;
}

static uint64_t fmt_save_now_ms(const wsap_ide *ide)
{
    uint64_t now = (ide && ide->window)
        ? wui_tk_yasl_window_frame_time_ms(ide->window) : 0u;
    if (now == 0u) now = wsap_mono_now_ns() / 1000000u;
    return now;
}

static void fmt_save_clear_pending(wsap_ide *ide)
{
    if (!ide) return;
    ide->fmt_save_pending = false;
    ide->fmt_save_tab = NULL;
    ide->fmt_save_doc_rev = 0u;
    ide->fmt_save_deadline_ms = 0u;
    ide->fmt_save_req_id = 0;
    ide->fmt_save_session_id = 0u;
    ide->fmt_save_from_save_all = false;
    ide->fmt_save_notify_user = false;
}

static void save_all_report(wsap_ide *ide, bool ok, bool cancelled)
{
    if (!ide) return;
    ide->save_all_active = false;
    if (ide->save_as_from_save_all) {
        ide->save_as_target = NULL;
        ide->save_as_target_lost = false;
        ide->save_as_from_save_all = false;
    }
    if (ok) {
        wsap_ide_show_toast(ide, "Saved all files", NULL);
    } else if (cancelled) {
        wsap_ide_show_toast(ide, "Save All cancelled", NULL);
    } else {
        wsap_ide_show_toast(ide, "Some files failed to save", NULL);
    }
    wsap_ide_rebuild_panes(ide);
}

static bool save_all_continue(wsap_ide *ide);
static bool fmt_save_begin(wsap_ide *ide, wsap_tab *tab, bool from_save_all);

static void fmt_save_lsp_cb(const wsap_lsp_response *resp, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide || !ide->fmt_save_pending || !resp ||
        resp->session_id != ide->fmt_save_session_id || resp->id != ide->fmt_save_req_id) return;

    wsap_tab *tab = ide->fmt_save_tab;
    uint64_t expected_rev = ide->fmt_save_doc_rev;
    bool from_save_all = ide->fmt_save_from_save_all && ide->save_all_active;
    bool notify_user = ide->fmt_save_notify_user;
    bool timed_out = ide->fmt_save_deadline_ms > 0u &&
                     fmt_save_now_ms(ide) >= ide->fmt_save_deadline_ms;
    fmt_save_clear_pending(ide);

    wsap_pane *pane = NULL;
    size_t idx = 0u;
    /* Resolve the pointer against the pane tree before dereferencing it so a
     * response for a tab already freed during teardown cannot touch stale memory. */
    if (!tab || !find_tab_in_panes(ide, tab, &pane, &idx) ||
        !tab->editor || !tab->editor->doc) {
        if (from_save_all && ide->save_all_active) (void)save_all_continue(ide);
        return;
    }
    if (!timed_out && !resp->has_error && resp->edit_count > 0u &&
        editor_document_revision(tab->editor->doc) == expected_rev &&
        !tab->editor->read_only && !editor_document_disk_changed(tab->editor->doc)) {
        const struct editor_text *txt = editor_document_text(tab->editor->doc);
        rev_text_edit *edits = calloc(resp->edit_count, sizeof(*edits));
        if (edits) {
            size_t en = 0u;
            for (size_t i = 0u; i < resp->edit_count; i++) {
                uint64_t s = 0u, e = 0u;
                struct editor_position ps = {
                    resp->edits[i].range.start.line,
                    resp->edits[i].range.start.character,
                };
                struct editor_position pe = {
                    resp->edits[i].range.end.line,
                    resp->edits[i].range.end.character,
                };
                if (!editor_text_offset_at(txt, ps, EDITOR_COLUMN_UTF16, &s) ||
                    !editor_text_offset_at(txt, pe, EDITOR_COLUMN_UTF16, &e)) {
                    continue;
                }
                if (e < s) e = s;
                edits[en++] = (rev_text_edit){
                    .start = s,
                    .end = e,
                    .new_text = resp->edits[i].new_text ? resp->edits[i].new_text : "",
                };
            }
            if (en > 0u) {
                qsort(edits, en, sizeof(*edits), cmp_rev_edit_desc);
                editor_document_break_undo(tab->editor->doc);
                for (size_t i = 0u; i < en; i++) {
                    editor_document_replace(tab->editor->doc, edits[i].start,
                                            edits[i].end - edits[i].start,
                                            edits[i].new_text, strlen(edits[i].new_text));
                }
                wsap_editor_view_notify_change(tab->editor);
                wui_tk_widget_invalidate_flags(&tab->editor->widget,
                                               WUI_TK_WIDGET_INVALIDATE_PAINT);
            }
            free(edits);
        }
    }
    bool ok = save_tab_write_now(ide, tab, notify_user || !from_save_all);
    if (from_save_all && ide->save_all_active) {
        if (!ok) save_all_report(ide, false, false);
        else (void)save_all_continue(ide);
    }
}

static bool fmt_save_begin(wsap_ide *ide, wsap_tab *tab, bool from_save_all)
{
    if (!ide || !tab || !tab->editor || !tab->editor->doc ||
        ide->fmt_save_pending || tab->editor->read_only ||
        editor_document_disk_changed(tab->editor->doc)) {
        return false;
    }
    const char *path = editor_document_path(tab->editor->doc);
    if (!path || !path[0]) return false;
    wsap_lsp_client *client = lsp_client_for_editor(ide, tab->editor);
    if (!client) return false;
    char *uri = wsap_lsp_path_to_uri(path);
    if (!uri) return false;
    ide->fmt_save_pending = true;
    ide->fmt_save_tab = tab;
    ide->fmt_save_doc_rev = editor_document_revision(tab->editor->doc);
    ide->fmt_save_deadline_ms = fmt_save_now_ms(ide) + 400u;
    ide->fmt_save_session_id = wsap_lsp_client_session_id(client);
    ide->fmt_save_from_save_all = from_save_all;
    ide->fmt_save_notify_user = !from_save_all;
    int64_t rid = wsap_lsp_formatting(
        client, uri,
        tab->editor->tab_size ? tab->editor->tab_size : 4u,
        tab->editor->soft_tabs, fmt_save_lsp_cb, ide);
    free(uri);
    if (rid > 0) {
        ide->fmt_save_req_id = rid;
        return true;
    }
    fmt_save_clear_pending(ide);
    return false;
}

bool wsap_ide_save_tab(wsap_ide *ide, wsap_tab *tab, bool format_first)
{
    if (!ide || !tab || !tab->editor || !tab->editor->doc) return false;
    const char *path = editor_document_path(tab->editor->doc);
    if (!path || !path[0]) {
        open_save_as_prompt_for(ide, tab, false);
        return false;
    }
    if (format_first && ide->settings.format_on_save && !tab->editor->read_only &&
        !ide->fmt_save_pending && fmt_save_begin(ide, tab, false)) {
        return true;
    }
    return save_tab_write_now(ide, tab, true);
}

static bool save_all_continue(wsap_ide *ide)
{
    if (!ide || !ide->pane_root) return false;
    wsap_pane *panes[32];
    size_t pcount = 0u;
    collect_panes(ide->pane_root, panes, 32u, &pcount);
    for (size_t pi = 0u; pi < pcount; pi++) {
        for (size_t ti = 0u; ti < panes[pi]->tab_count; ti++) {
            wsap_tab *t = panes[pi]->tabs[ti];
            if (!t || !t->editor || !t->editor->doc || !tab_is_dirty(t)) continue;
            if (t->editor->read_only) continue;
            const char *path = editor_document_path(t->editor->doc);
            if (!path || !path[0]) {
                open_save_as_prompt_for(ide, t, true);
                return false;
            }
            if (ide->settings.format_on_save && !ide->fmt_save_pending &&
                fmt_save_begin(ide, t, true)) {
                return true;
            }
            if (!save_tab_write_now(ide, t, false)) {
                save_all_report(ide, false, false);
                return false;
            }
        }
    }
    save_all_report(ide, true, false);
    return true;
}

bool wsap_ide_save_all(wsap_ide *ide)
{
    if (!ide || !ide->pane_root) return false;
    if (ide->save_all_active) return false;
    ide->save_all_active = true;
    if (ide->fmt_save_pending) {
        ide->fmt_save_from_save_all = true;
        ide->fmt_save_notify_user = false;
        return true;
    }
    return save_all_continue(ide);
}

static bool path_join_name(const char *dir, const char *name, char *out, size_t cap);
static const char *match_project_root(const wsap_ide *ide, const char *path,
                                      size_t *out_len, size_t *out_count);

bool wsap_ide_confirm_save_as(wsap_ide *ide, const char *path)
{
    if (!ide) return false;
    bool from_save_all = ide->save_as_from_save_all && ide->save_all_active;
    bool target_lost = ide->save_as_target_lost;
    wsap_tab *target = ide->save_as_target;
    ide->save_as_target = NULL;
    ide->save_as_target_lost = false;
    ide->save_as_from_save_all = false;
    if (!path || !path[0]) {
        if (from_save_all) save_all_report(ide, false, true);
        return false;
    }
    if (target_lost) {
        if (from_save_all && ide->save_all_active) {
            save_all_report(ide, false, true);
        } else {
            wsap_ide_show_toast(ide, "Save As failed", NULL);
        }
        return false;
    }
    if (!target) target = wsap_ide_active_tab(ide);
    wsap_pane *pane = NULL;
    size_t idx = 0u;
    if (!target || !find_tab_in_panes(ide, target, &pane, &idx) ||
        !target->editor || !target->editor->doc) {
        if (from_save_all && ide->save_all_active) {
            (void)save_all_continue(ide);
        } else {
            wsap_ide_show_toast(ide, "Save As failed", NULL);
        }
        return false;
    }
    const char *current = editor_document_path(target->editor->doc);
    bool untitled = !current || !*current;
    char resolved[PATH_MAX];
    if (untitled && path[0] != '/') {
        const char *root = untitled_save_root(ide, target);
        if (root) {
            if (!path_join_name(root, path, resolved, sizeof(resolved))) {
                wsap_ide_show_toast(ide, "Save path is too long", NULL);
                if (from_save_all) save_all_report(ide, false, false);
                return false;
            }
            path = resolved;
        }
    }
    if (current && !strcmp(current, path)) {
        bool saved = save_tab_write_now(ide, target, !from_save_all);
        if (from_save_all) {
            if (!saved) save_all_report(ide, false, false);
            else (void)save_all_continue(ide);
        }
        return saved;
    }
    if (!editor_document_save_as(target->editor->doc, path)) {
        wsap_ide_show_toast(ide, "Save As failed", NULL);
        if (from_save_all && ide->save_all_active) {
            ide->save_all_active = false;
            wsap_ide_rebuild_panes(ide);
        }
        return false;
    }
    target->disk_conflict = false;
    free(target->untitled_root);
    target->untitled_root = NULL;
    free(target->path);
    free(target->title);
    target->path = strdup(path);
    target->title = strdup(basename_of(path));
    struct editor_line fl;
    char first[128] = { 0 };
    if (editor_text_line(editor_document_text(target->editor->doc), 0u, &fl)) {
        size_t n = fl.length < sizeof(first) - 1u ? (size_t)fl.length : sizeof(first) - 1u;
        editor_text_copy(editor_document_text(target->editor->doc), fl.start, n, first);
    }
    wsap_editor_view_set_lang(target->editor, wsap_lang_detect(path, first));
    wsap_modals_invalidate_file_cache(ide);
    if (untitled && match_project_root(ide, path, NULL, NULL) && wsap_project_refresh(ide->project)) {
        if (target == wsap_ide_active_tab(ide)) wsap_ide_reveal_path_in_tree(ide, path, false);
        int dock = wsap_ide_dock_of_panel(ide, WSAP_PANEL_FILES);
        if (dock >= 0 && ide->dock_active_panel[dock] == WSAP_PANEL_FILES)
            wsap_panels_rebuild_slot(ide, dock);
    }
    if (ide->sym_index) {
        char norm[PATH_MAX];
        wsap_symbol_index_invalidate_path(ide->sym_index,
                                          realpath(path, norm) ? norm : path);
    }
    lsp_send_did_save_for_tab(ide, target, path);
    if (target == wsap_ide_active_tab(ide)) wsap_ide_refresh_git_for_active(ide);
    wsap_ide_rebuild_panes(ide);
    wsap_ide_update_title(ide);
    wsap_ide_update_statusbar(ide);
    if (from_save_all && ide->save_all_active) {
        (void)save_all_continue(ide);
    } else {
        wsap_ide_show_toast(ide, "Saved file", NULL);
    }
    return true;
}

void wsap_ide_cancel_save_as(wsap_ide *ide)
{
    if (!ide) return;
    bool from_save_all = ide->save_as_from_save_all && ide->save_all_active;
    ide->save_as_target = NULL;
    ide->save_as_target_lost = false;
    ide->save_as_from_save_all = false;
    if (from_save_all) save_all_report(ide, false, true);
}

static void close_tab_immediate(wsap_ide *ide, wsap_pane *pane, size_t index, bool force)
{
    if (!ide || !pane || index >= pane->tab_count) return;
    wsap_tab *t = pane->tabs[index];
    if (t->pinned && !force) {
        wsap_ide_show_toast(ide, "Tab is pinned", NULL);
        return;
    }
    bool cancel_save_all = false;
    if (ide->fmt_save_tab == t) {
        cancel_save_all = ide->fmt_save_from_save_all && ide->save_all_active;
        fmt_save_clear_pending(ide);
    }
    if (ide->save_as_target == t) {
        ide->save_as_target = NULL;
        ide->save_as_target_lost = true;
    }
    if (ide->inlay_req_tab == t) {
        ide->inlay_req_tab = NULL;
        ide->inlay_req_due_ms = 0u;
    }
    if (ide->fold_req_tab == t) {
        ide->fold_req_tab = NULL;
        ide->fold_req_due_ms = 0u;
    }
    lsp_send_did_close_for_tab(ide, t);
    if (t->kind == WSAP_ITEM_TERMINAL)
        remember_closed_item(ide, t->kind, wsap_term_cwd(t->term));
    else if (t->path)
        remember_closed_item(ide, t->kind, strdup(t->path));
    if (ide->pending_close_tab == t) ide->pending_close_tab = NULL;
    if (ide->overwrite_target == t) ide->overwrite_target = NULL;
    detach_tab_widget(t);
    tab_destroy(pane_remove_tab_ptr(pane, index));
    wsap_ide_rebuild_panes(ide);
    wsap_ide_request_blame(ide);
    int files_dock = wsap_ide_dock_of_panel(ide, WSAP_PANEL_FILES);
    if (files_dock >= 0) wsap_panels_rebuild_slot(ide, files_dock);
    wsap_ide_update_title(ide);
    wsap_ide_update_statusbar(ide);
    wsap_ide_mark_session_dirty(ide);
    if (cancel_save_all && ide->save_all_active) save_all_report(ide, false, true);
}

static void close_all_tabs_immediate(wsap_ide *ide, wsap_pane *pane)
{
    /* The last close can free the pane. Do not read it again to end the loop. */
    for (size_t i = pane->tab_count; i > 0u; i--) {
        close_tab_immediate(ide, pane, i - 1u, true);
    }
}

static wsap_pane_node *find_pane_node(wsap_pane_node *root, const wsap_pane *target);
static bool path_is_same_or_descendant(const char *parent, const char *candidate);
static void close_folder_immediate(wsap_ide *ide, size_t root_index);
static void close_all_folders_immediate(wsap_ide *ide);

static bool tab_under_root(const wsap_tab *t, const char *root_path)
{
    if (!t || !root_path || !root_path[0]) return false;
    const char *tp = t->path ? t->path
                   : (t->editor && t->editor->doc ? editor_document_path(t->editor->doc) : NULL);
    return tp && path_is_same_or_descendant(root_path, tp);
}

static bool find_next_dirty_for_pending(wsap_ide *ide, wsap_pane **out_pane, size_t *out_idx)
{
    if (!ide) return false;
    switch ((wsap_close_op_kind)ide->pending_close_kind) {
    case WSAP_CLOSE_SINGLE: {
        wsap_pane *p = NULL;
        size_t idx = 0u;
        if (find_tab_in_panes(ide, ide->pending_close_tab, &p, &idx) &&
            tab_is_dirty(p->tabs[idx])) {
            *out_pane = p;
            *out_idx = idx;
            return true;
        }
        return false;
    }
    case WSAP_CLOSE_OTHERS: {
        wsap_pane *p = ide->pending_close_pane;
        if (!p || !find_pane_node(ide->pane_root, p)) return false;
        for (size_t i = 0u; i < p->tab_count; i++) {
            wsap_tab *t = p->tabs[i];
            if (t != ide->pending_close_tab && !t->pinned && tab_is_dirty(t)) {
                *out_pane = p;
                *out_idx = i;
                return true;
            }
        }
        return false;
    }
    case WSAP_CLOSE_SIDE_LEFT: {
        wsap_pane *p = ide->pending_close_pane;
        if (!p || !find_pane_node(ide->pane_root, p)) return false;
        for (size_t i = 0u; i < p->active_index && i < p->tab_count; i++) {
            wsap_tab *t = p->tabs[i];
            if (!t->pinned && tab_is_dirty(t)) {
                *out_pane = p;
                *out_idx = i;
                return true;
            }
        }
        return false;
    }
    case WSAP_CLOSE_SIDE_RIGHT: {
        wsap_pane *p = ide->pending_close_pane;
        if (!p || !find_pane_node(ide->pane_root, p)) return false;
        for (size_t i = p->active_index + 1u; i < p->tab_count; i++) {
            wsap_tab *t = p->tabs[i];
            if (!t->pinned && tab_is_dirty(t)) {
                *out_pane = p;
                *out_idx = i;
                return true;
            }
        }
        return false;
    }
    case WSAP_CLOSE_ALL: {
        wsap_pane *p = ide->pending_close_pane;
        if (!p || !find_pane_node(ide->pane_root, p)) return false;
        for (size_t i = 0u; i < p->tab_count; i++) {
            if (tab_is_dirty(p->tabs[i])) {
                *out_pane = p;
                *out_idx = i;
                return true;
            }
        }
        return false;
    }
    case WSAP_CLOSE_FOLDER: {
        const char *rp = ide->project ? wsap_project_root_path(ide->project, ide->pending_close_root) : NULL;
        if (!rp) return false;
        wsap_pane *panes[32];
        size_t pcount = 0u;
        collect_panes(ide->pane_root, panes, 32u, &pcount);
        for (size_t pi = 0u; pi < pcount; pi++) {
            for (size_t ti = 0u; ti < panes[pi]->tab_count; ti++) {
                if (tab_is_dirty(panes[pi]->tabs[ti]) && tab_under_root(panes[pi]->tabs[ti], rp)) {
                    *out_pane = panes[pi];
                    *out_idx = ti;
                    return true;
                }
            }
        }
        return false;
    }
    case WSAP_CLOSE_ALL_FOLDERS: {
        if (!ide->project) return false;
        size_t rc = wsap_project_root_count(ide->project);
        wsap_pane *panes[32];
        size_t pcount = 0u;
        collect_panes(ide->pane_root, panes, 32u, &pcount);
        for (size_t pi = 0u; pi < pcount; pi++) {
            for (size_t ti = 0u; ti < panes[pi]->tab_count; ti++) {
                if (!tab_is_dirty(panes[pi]->tabs[ti])) continue;
                for (size_t ri = 0u; ri < rc; ri++) {
                    if (tab_under_root(panes[pi]->tabs[ti], wsap_project_root_path(ide->project, ri))) {
                        *out_pane = panes[pi];
                        *out_idx = ti;
                        return true;
                    }
                }
            }
        }
        return false;
    }
    case WSAP_CLOSE_QUIT: {
        wsap_pane *panes[32];
        size_t pcount = 0u;
        collect_panes(ide->pane_root, panes, 32u, &pcount);
        for (size_t pi = 0u; pi < pcount; pi++) {
            for (size_t ti = 0u; ti < panes[pi]->tab_count; ti++) {
                if (tab_is_dirty(panes[pi]->tabs[ti])) {
                    *out_pane = panes[pi];
                    *out_idx = ti;
                    return true;
                }
            }
        }
        return false;
    }
    default:
        return false;
    }
}

static void continue_pending_close(wsap_ide *ide);

static void on_dirty_choice_cb(enum wsap_dirty_choice choice, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide) return;
    ide->dirty_prompt_active = false;
    wsap_pane *pane = NULL;
    size_t idx = 0u;
    if (choice == WSAP_DIRTY_CANCEL) {
        ide->pending_close_kind = WSAP_CLOSE_NONE;
        ide->pending_close_pane = NULL;
        ide->pending_close_tab = NULL;
        return;
    }
    if (find_next_dirty_for_pending(ide, &pane, &idx)) {
        wsap_tab *t = pane->tabs[idx];
        if (choice == WSAP_DIRTY_SAVE) {
            if (!save_tab_write_now(ide, t, true)) {
                ide->pending_close_kind = WSAP_CLOSE_NONE;
                ide->pending_close_pane = NULL;
                ide->pending_close_tab = NULL;
                return;
            }
            if (ide->pending_close_kind != WSAP_CLOSE_QUIT &&
                ide->pending_close_kind != WSAP_CLOSE_FOLDER &&
                ide->pending_close_kind != WSAP_CLOSE_ALL_FOLDERS) {
                close_tab_immediate(ide, pane, idx, ide->pending_close_force);
            }
        } else {
            close_tab_immediate(ide, pane, idx, true);
        }
    }
    continue_pending_close(ide);
}

static void continue_pending_close(wsap_ide *ide)
{
    if (!ide || ide->pending_close_kind == WSAP_CLOSE_NONE) return;
    wsap_pane *dp = NULL;
    size_t didx = 0u;
    if (!ide->headless && ide->modal_overlay && find_next_dirty_for_pending(ide, &dp, &didx)) {
        wsap_tab *t = dp->tabs[didx];
        const char *name = (t && t->title && t->title[0]) ? t->title : "Untitled";
        char msg[256];
        const char *verb = (ide->pending_close_kind == WSAP_CLOSE_QUIT) ? "quitting"
                         : (ide->pending_close_kind == WSAP_CLOSE_FOLDER ||
                            ide->pending_close_kind == WSAP_CLOSE_ALL_FOLDERS)
                           ? "closing the folder" : "closing";
        snprintf(msg, sizeof(msg), "Save changes to '%s' before %s?", name, verb);
        ide->dirty_prompt_active = true;
        wsap_modals_confirm_dirty(ide, "Unsaved Changes", msg, on_dirty_choice_cb, ide);
        return;
    }

    wsap_close_op_kind kind = (wsap_close_op_kind)ide->pending_close_kind;
    wsap_pane *pane = ide->pending_close_pane;
    wsap_tab *keep = ide->pending_close_tab;
    size_t root_idx = ide->pending_close_root;
    bool force = ide->pending_close_force;
    ide->pending_close_kind = WSAP_CLOSE_NONE;
    ide->pending_close_pane = NULL;
    ide->pending_close_tab = NULL;

    switch (kind) {
    case WSAP_CLOSE_SINGLE: {
        wsap_pane *p = NULL;
        size_t idx = 0u;
        if (find_tab_in_panes(ide, keep, &p, &idx)) {
            close_tab_immediate(ide, p, idx, force);
        }
        break;
    }
    case WSAP_CLOSE_OTHERS:
        if (pane && find_pane_node(ide->pane_root, pane)) {
            for (size_t i = pane->tab_count; i > 0u; i--) {
                if (pane->tabs[i - 1u] != keep && !pane->tabs[i - 1u]->pinned) {
                    close_tab_immediate(ide, pane, i - 1u, false);
                }
            }
        }
        break;
    case WSAP_CLOSE_SIDE_RIGHT:
        if (pane && find_pane_node(ide->pane_root, pane)) {
            for (size_t i = pane->tab_count; i > pane->active_index + 1u; i--) {
                if (!pane->tabs[i - 1u]->pinned) {
                    close_tab_immediate(ide, pane, i - 1u, false);
                }
            }
        }
        break;
    case WSAP_CLOSE_SIDE_LEFT:
        if (pane && find_pane_node(ide->pane_root, pane)) {
            for (size_t i = pane->active_index; i > 0u; i--) {
                if (!pane->tabs[i - 1u]->pinned) {
                    close_tab_immediate(ide, pane, i - 1u, false);
                }
            }
        }
        break;
    case WSAP_CLOSE_ALL:
        if (pane && find_pane_node(ide->pane_root, pane)) {
            close_all_tabs_immediate(ide, pane);
        }
        break;
    case WSAP_CLOSE_FOLDER:
        close_folder_immediate(ide, root_idx);
        break;
    case WSAP_CLOSE_ALL_FOLDERS:
        close_all_folders_immediate(ide);
        break;
    case WSAP_CLOSE_QUIT:
        ide->quit_requested = true;
        break;
    default:
        break;
    }
}

bool wsap_ide_has_dirty_tabs(const wsap_ide *ide)
{
    if (!ide || !ide->pane_root) return false;
    wsap_pane *panes[32];
    size_t pcount = 0u;
    collect_panes(ide->pane_root, panes, 32u, &pcount);
    for (size_t pi = 0u; pi < pcount; pi++) {
        for (size_t ti = 0u; ti < panes[pi]->tab_count; ti++) {
            if (tab_is_dirty(panes[pi]->tabs[ti])) return true;
        }
    }
    return false;
}

void wsap_ide_request_quit(wsap_ide *ide)
{
    if (!ide) return;
    if (ide->headless || !ide->modal_overlay || !wsap_ide_has_dirty_tabs(ide)) {
        ide->quit_requested = true;
        return;
    }
    if (ide->dirty_prompt_active) return;
    ide->pending_close_kind = WSAP_CLOSE_QUIT;
    ide->pending_close_pane = NULL;
    ide->pending_close_tab = NULL;
    continue_pending_close(ide);
}

void wsap_ide_close_tab(wsap_ide *ide, wsap_pane *pane, size_t index, bool force)
{
    if (!ide || !pane || index >= pane->tab_count) return;
    wsap_tab *t = pane->tabs[index];
    if (t->pinned && !force) {
        wsap_ide_show_toast(ide, "Tab is pinned", NULL);
        return;
    }
    if (!force && !ide->headless && ide->modal_overlay && tab_is_dirty(t)) {
        if (ide->dirty_prompt_active) return;
        ide->pending_close_kind = WSAP_CLOSE_SINGLE;
        ide->pending_close_pane = pane;
        ide->pending_close_tab = t;
        ide->pending_close_force = force;
        continue_pending_close(ide);
        return;
    }
    close_tab_immediate(ide, pane, index, force);
}

void wsap_ide_close_other_tabs(wsap_ide *ide, wsap_pane *pane)
{
    if (!ide || !pane || pane->tab_count <= 1u) return;
    wsap_tab *keep = pane->tabs[pane->active_index];
    if (!ide->headless && ide->modal_overlay) {
        if (ide->dirty_prompt_active) return;
        ide->pending_close_kind = WSAP_CLOSE_OTHERS;
        ide->pending_close_pane = pane;
        ide->pending_close_tab = keep;
        ide->pending_close_force = false;
        continue_pending_close(ide);
        return;
    }
    for (size_t i = pane->tab_count; i > 0u; i--) {
        if (pane->tabs[i - 1u] != keep && !pane->tabs[i - 1u]->pinned) {
            close_tab_immediate(ide, pane, i - 1u, false);
        }
    }
}

void wsap_ide_close_side_tabs(wsap_ide *ide, wsap_pane *pane, bool right_side)
{
    if (!ide || !pane) return;
    if (!ide->headless && ide->modal_overlay) {
        if (ide->dirty_prompt_active) return;
        ide->pending_close_kind = right_side ? WSAP_CLOSE_SIDE_RIGHT : WSAP_CLOSE_SIDE_LEFT;
        ide->pending_close_pane = pane;
        ide->pending_close_tab = NULL;
        ide->pending_close_force = false;
        continue_pending_close(ide);
        return;
    }
    if (right_side) {
        for (size_t i = pane->tab_count; i > pane->active_index + 1u; i--) {
            if (!pane->tabs[i - 1u]->pinned) {
                close_tab_immediate(ide, pane, i - 1u, false);
            }
        }
    } else {
        for (size_t i = pane->active_index; i > 0u; i--) {
            if (!pane->tabs[i - 1u]->pinned) {
                close_tab_immediate(ide, pane, i - 1u, false);
            }
        }
    }
}

void wsap_ide_close_clean_tabs(wsap_ide *ide, wsap_pane *pane)
{
    if (!ide || !pane) return;
    for (size_t i = pane->tab_count; i > 0u; i--) {
        wsap_tab *t = pane->tabs[i - 1u];
        if (!tab_is_dirty(t) && !t->pinned) {
            close_tab_immediate(ide, pane, i - 1u, false);
        }
    }
}

void wsap_ide_close_all_tabs(wsap_ide *ide, wsap_pane *pane)
{
    if (!ide || !pane) return;
    if (!ide->headless && ide->modal_overlay) {
        if (ide->dirty_prompt_active) return;
        ide->pending_close_kind = WSAP_CLOSE_ALL;
        ide->pending_close_pane = pane;
        ide->pending_close_tab = NULL;
        ide->pending_close_force = true;
        continue_pending_close(ide);
        return;
    }
    close_all_tabs_immediate(ide, pane);
}

void wsap_ide_reopen_closed_tab(wsap_ide *ide)
{
    if (!ide || ide->closed_count == 0u) return;
    bool terminal = ide->focus_part == WSAP_FOCUS_TERMINAL;
    if (terminal && ide->headless) return;
    size_t i = ide->closed_count;
    while (i && (ide->closed_tabs[i - 1u].kind == WSAP_ITEM_TERMINAL) != terminal) --i;
    if (!i) return;
    wsap_closed_tab ct = ide->closed_tabs[i - 1u];
    memmove(&ide->closed_tabs[i - 1u], &ide->closed_tabs[i],
            (ide->closed_count - i) * sizeof(ct));
    --ide->closed_count;
    if (terminal) {
        const char *cwd = is_dir_path(ct.path) ? ct.path : NULL;
        bool dock = wsap_dock_is_open(ide, ide->focused_dock) &&
                    ide->dock_active_panel[ide->focused_dock] == WSAP_PANEL_TERMINAL;
        if (dock ? !new_dock_terminal_at(ide, cwd) : !open_terminal_tab_at(ide, NULL, NULL, cwd)) {
            wsap_ide_show_toast(ide, "Could not reopen terminal", NULL);
            remember_closed_item(ide, ct.kind, ct.path);
            return;
        }
    } else if (ct.kind == WSAP_ITEM_EDITOR || ct.kind == WSAP_ITEM_IMAGE || ct.kind == WSAP_ITEM_NOTEBOOK) {
        wsap_ide_open_file(ide, ct.path, 0u, 0u);
    } else {
        wsap_ide_open_special_tab(ide, ct.kind, basename_of(ct.path), ct.path);
    }
    free(ct.path);
}

void wsap_ide_activate_tab(wsap_ide *ide, wsap_pane *pane, size_t index)
{
    if (!ide || !pane || index >= pane->tab_count) return;
    ide->active_pane = pane;
    pane->active_index = index;
    wsap_tab *tab = pane->tabs[index];
    if (tab && tab->commit_hash[0]) wsap_panels_git_reveal_commit(ide, tab->commit_hash);
    wsap_ide_request_blame(ide);
    wsap_ide_rebuild_panes(ide);
    if (tab && tab->path && tab->path[0]) {
        wsap_ide_reveal_path_in_tree(ide, tab->path, false);
    }
    wsap_panels_rebuild_for(ide, WSAP_PANEL_OUTLINE);
    wsap_panels_rebuild_for(ide, WSAP_PANEL_GIT);
    if (tab && tab->editor && ide->settings.lsp_enabled) {
        wsap_ide_ensure_lsp_for_active(ide);
        schedule_lsp_doc_features(ide, tab, 150u);
    }
    wsap_ide_update_title(ide);
    wsap_ide_update_statusbar(ide);
    wsap_ide_mark_session_dirty(ide);
}

void wsap_ide_swap_tab(wsap_ide *ide, wsap_pane *pane, int delta)
{
    if (!ide || !pane || pane->tab_count < 2u) return;
    size_t cur = pane->active_index;
    int target = (int)cur + delta;
    if (target < 0 || (size_t)target >= pane->tab_count) return;
    wsap_tab *tmp = pane->tabs[cur];
    pane->tabs[cur] = pane->tabs[target];
    pane->tabs[target] = tmp;
    pane->active_index = (size_t)target;
    wsap_ide_rebuild_panes(ide);
    wsap_ide_mark_session_dirty(ide);
}

static wsap_pane_node *find_pane_node(wsap_pane_node *root, const wsap_pane *target)
{
    if (!root || !target) return NULL;
    if (root->pane == target) return root;
    wsap_pane_node *n = find_pane_node(root->first, target);
    return n ? n : find_pane_node(root->second, target);
}

static void collect_panes(wsap_pane_node *root, wsap_pane **out, size_t cap, size_t *count)
{
    if (!root || *count >= cap) return;
    if (root->pane) out[(*count)++] = root->pane;
    collect_panes(root->first, out, cap, count);
    collect_panes(root->second, out, cap, count);
}

void wsap_ide_split_pane(wsap_ide *ide, wsap_split_dir dir, bool insert_before)
{
    if (!ide || !ide->active_pane || dir == WSAP_SPLIT_NONE) return;
    bool terminal = ide->focus_part == WSAP_FOCUS_TERMINAL &&
        ide->focused_dock < 0 && wsap_ide_active_tab(ide) && wsap_ide_active_tab(ide)->term;
    if (!ide->active_pane->tab_count) {
        wsap_ide_open_new_file(ide);
        return;
    }
    wsap_pane_node *node = find_pane_node(ide->pane_root, ide->active_pane);
    if (!node) return;
    wsap_pane_node *a = calloc(1u, sizeof(*a));
    wsap_pane_node *b = calloc(1u, sizeof(*b));
    wsap_pane *np = pane_create();
    if (!a || !b || !np) {
        free(a);
        free(b);
        pane_destroy(np);
        return;
    }
    a->parent = node;
    b->parent = node;
    if (insert_before) {
        a->pane = np;
        b->pane = node->pane;
    } else {
        a->pane = node->pane;
        b->pane = np;
    }
    node->pane = NULL;
    node->dir = dir;
    node->ratio = 0.5f;
    node->first = a;
    node->second = b;
    ide->active_pane = np;
    wsap_tab *new_tab = terminal ? wsap_ide_open_terminal_tab(ide, NULL, "Terminal")
                                 : wsap_ide_open_new_file(ide);
    if (!new_tab) wsap_ide_rebuild_panes(ide);
    wsap_ide_mark_session_dirty(ide);
}

static bool navigate_dock_split(wsap_ide *ide, int dx, int dy, bool swap)
{
    if (!wsap_dock_is_open(ide, ide->focused_dock)) return false;
    if (ide->dock_active_panel[ide->focused_dock] != WSAP_PANEL_TERMINAL ||
        ide->dock_term_active >= ide->dock_term_count) return true;
    wsap_dock_terminal *dt = &ide->dock_terms[ide->dock_term_active];
    wsap_split_dir dir = dx ? WSAP_SPLIT_HORIZONTAL : WSAP_SPLIT_VERTICAL;
    uint8_t side = dx > 0 || dy > 0;
    if (!dt->split_view || dt->split_dir != dir || dt->active_side == side) return true;
    if (swap) {
        exchange_terminal_sides(dt);
        dt->active_side = side;
        wsap_ide_select_dock_terminal(ide, ide->dock_term_active);
    } else {
        wsap_ide_focus_dock_terminal_side(ide, ide->dock_term_active, side);
    }
    return true;
}

void wsap_ide_activate_pane_dir(wsap_ide *ide, int dx, int dy)
{
    if (!ide || (!dx && !dy)) return;
    if (navigate_dock_split(ide, dx, dy, false)) return;
    wsap_pane_node *node = find_pane_node(ide->pane_root, ide->active_pane);
    if (!node) return;
    wsap_split_dir axis = dx ? WSAP_SPLIT_HORIZONTAL : WSAP_SPLIT_VERTICAL;
    bool forward = dx > 0 || dy > 0;
    /* Trace a line from the center of the current pane. Translate its
     * perpendicular coordinate at each split along the way. */
    float center = 0.5f;
    for (;;) {
        wsap_pane_node *parent = node->parent;
        if (!parent) return;
        bool first = parent->first == node;
        if (parent->dir == axis) {
            if (forward == first) {
                node = first ? parent->second : parent->first;
                break;
            }
        } else {
            float ratio = parent->ratio;
            center = first ? center * ratio : ratio + center * (1.0f - ratio);
        }
        node = parent;
    }
    while (node && !node->pane) {
        if (node->dir == axis) {
            node = forward ? node->first : node->second;
        } else if (center <= node->ratio) {
            center /= node->ratio;
            node = node->first;
        } else {
            center = (center - node->ratio) / (1.0f - node->ratio);
            node = node->second;
        }
    }
    if (node) wsap_ide_activate_tab(ide, node->pane, node->pane->active_index);
}

void wsap_ide_swap_pane_dir(wsap_ide *ide, int dx, int dy)
{
    if (!ide || !ide->pane_root || (!dx && !dy)) return;
    if (navigate_dock_split(ide, dx, dy, true)) return;
    wsap_pane *panes[32];
    size_t count = 0u;
    collect_panes(ide->pane_root, panes, 32u, &count);
    if (count < 2u) return;
    size_t cur = 0u;
    for (size_t i = 0u; i < count; i++) {
        if (panes[i] == ide->active_pane) cur = i;
    }
    int step = (dx + dy) >= 0 ? 1 : -1;
    size_t other = (cur + count + (size_t)step) % count;
    wsap_pane_node *n1 = find_pane_node(ide->pane_root, panes[cur]);
    wsap_pane_node *n2 = find_pane_node(ide->pane_root, panes[other]);
    if (n1 && n2) {
        wsap_pane *tmp = n1->pane;
        n1->pane = n2->pane;
        n2->pane = tmp;
        wsap_ide_rebuild_panes(ide);
        wsap_ide_mark_session_dirty(ide);
    }
}

void wsap_ide_nav_push(wsap_ide *ide, const char *path, uint32_t line, uint32_t col)
{
    if (!ide || !path || !path[0]) return;
    if (ide->nav_pos) {
        const wsap_nav_entry *prev = &ide->nav_hist[ide->nav_pos - 1];
        if (prev->line == line && prev->col == col && !strcmp(prev->path, path)) return;
    }
    char *copy = strdup(path);
    if (!copy) return;
    if (ide->nav_pos == ide->nav_count) {
        wsap_nav_entry *entries = realloc(ide->nav_hist, (ide->nav_count + 1u) * sizeof(*entries));
        if (!entries) {
            free(copy);
            return;
        }
        ide->nav_hist = entries;
    }
    for (size_t i = ide->nav_pos; i < ide->nav_count; i++) free(ide->nav_hist[i].path);
    ide->nav_hist[ide->nav_pos++] = (wsap_nav_entry){copy, line, col};
    ide->nav_count = ide->nav_pos;
}

void wsap_ide_nav_step(wsap_ide *ide, int delta)
{
    if (!ide || !ide->nav_pos || !delta) return;
    int64_t target = (int64_t)ide->nav_pos - 1 + delta;
    if (target < 0 || (size_t)target >= ide->nav_count) return;
    wsap_tab *source = wsap_ide_active_tab(ide);
    if (source && source->path && !strcmp(source->path, ide->nav_hist[ide->nav_pos - 1].path))
        nav_record(ide, source, tab_caret(source), true);
    /* Reopening a closed tab must not create a new branch in the history. */
    wsap_nav_entry *e = &ide->nav_hist[target];
    if (open_file_at(ide, e->path, e->line, e->col, NULL, false)) ide->nav_pos = (size_t)target + 1;
}

void wsap_ide_fill_context(const wsap_ide *ide, const char *const **out_flags,
                           size_t *out_flag_count, wsap_ctx_kv *kv_buf,
                           size_t kv_cap, size_t *out_kv_count,
                           wsap_context_env *env)
{
    static const char *flags_buf[16];
    size_t nf = 0u;
    size_t nk = 0u;
    if (ide) {
        if (ide->modal_kind != WSAP_MODAL_NONE) {
            flags_buf[nf++] = "menu";
            flags_buf[nf++] = "Picker";
        }
        switch (ide->focus_part) {
        case WSAP_FOCUS_EDITOR:
            flags_buf[nf++] = "Editor";
            if (ide->settings.vim_mode) flags_buf[nf++] = "vim_mode";
            break;
        case WSAP_FOCUS_TERMINAL: {
            if (ide->modal_kind == WSAP_MODAL_NONE) flags_buf[nf++] = "Pane";
            flags_buf[nf++] = "Terminal";
            const wsap_terminal_view *tv = wsap_ide_active_term_view(ide);
            if (tv && tv->search_open) flags_buf[nf++] = "TerminalSearchBar";
            break;
        }
        case WSAP_FOCUS_PROJECT_PANEL:
            flags_buf[nf++] = "ProjectPanel";
            flags_buf[nf++] = "not_editing";
            break;
        case WSAP_FOCUS_GIT_PANEL:
            flags_buf[nf++] = "GitPanel";
            if (ide->dock_git_commit) flags_buf[nf++] = "HistoryList";
            break;
        case WSAP_FOCUS_OUTLINE_PANEL:
            flags_buf[nf++] = "OutlinePanel";
            break;
        case WSAP_FOCUS_SETTINGS:
            flags_buf[nf++] = "SettingsWindow";
            break;
        case WSAP_FOCUS_KEYMAP:
            flags_buf[nf++] = "KeymapEditor";
            break;
        case WSAP_FOCUS_DEBUG_PANEL:
            flags_buf[nf++] = "DebugPanel";
            break;
        case WSAP_FOCUS_VARIABLES:
            flags_buf[nf++] = "VariableList";
            break;
        case WSAP_FOCUS_DIAGNOSTICS:
            flags_buf[nf++] = "Diagnostics";
            break;
        case WSAP_FOCUS_BUFFER_SEARCH:
            flags_buf[nf++] = "BufferSearchBar";
            break;
        case WSAP_FOCUS_SEARCH_PANEL:
            flags_buf[nf++] = "ProjectSearchBar";
            break;
        case WSAP_FOCUS_MARKDOWN:
            flags_buf[nf++] = "MarkdownPreview";
            break;
        case WSAP_FOCUS_IMAGE:
            flags_buf[nf++] = "ImageView";
            break;
        case WSAP_FOCUS_TABLE:
            flags_buf[nf++] = "TabularData";
            break;
        case WSAP_FOCUS_NOTEBOOK:
            flags_buf[nf++] = "Notebook";
            break;
        case WSAP_FOCUS_GIT_GRAPH:
            flags_buf[nf++] = "GitGraph";
            break;
        default:
            break;
        }
        flags_buf[nf++] = "Workspace";
        if (ide->modal_kind == WSAP_MODAL_NONE && wsap_dock_is_open(ide, ide->focused_dock))
            flags_buf[nf++] = "Dock";
        if (ide->settings.zed_shortcuts) flags_buf[nf++] = "zed_shortcuts";
        wsap_editor_view *ev = ide->focus_part == WSAP_FOCUS_EDITOR ? wsap_ide_active_editor(ide) : NULL;
        if (ide->focus_part == WSAP_FOCUS_EDITOR && ide->settings.vim_mode &&
            ev && ev->vim && ev->vim->enabled && nk < kv_cap) {
            static const char *const modes[] = { "normal", "insert", "visual", "visual_line", "command" };
            kv_buf[nk++] = (wsap_ctx_kv){ "vim_mode", modes[ev->vim->mode] };
        }
        if (ev && ev->snippets.active) {
            flags_buf[nf++] = "in_snippet";
            if (ev->snippets.current + 1u < ev->snippets.count) {
                flags_buf[nf++] = "has_next_tabstop";
            }
            if (ev->snippets.current > 0u) {
                flags_buf[nf++] = "has_previous_tabstop";
            }
        }
        if (nk < kv_cap) {
            kv_buf[nk++] = (wsap_ctx_kv){ "mode", "full" };
        }
        if (ev && ev->doc && nk < kv_cap) {
            static char ext_buf[32];
            ext_buf[0] = '\0';
            const char *path = editor_document_path(ev->doc);
            if (path) {
                const char *base = strrchr(path, '/');
                base = base ? base + 1 : path;
                const char *dot = strrchr(base, '.');
                if (dot && dot[1]) {
                    size_t el = 0u;
                    for (const char *s = dot + 1; *s && el + 1u < sizeof(ext_buf); s++) {
                        ext_buf[el++] = (char)tolower((unsigned char)*s);
                    }
                    ext_buf[el] = '\0';
                }
            }
            if (ext_buf[0]) {
                kv_buf[nk++] = (wsap_ctx_kv){ "extension", ext_buf };
            } else if (ev->syntax) {
                kv_buf[nk++] = (wsap_ctx_kv){ "extension", wsap_lang_name(wsap_syntax_lang(ev->syntax)) };
            }
        }
    }
    if (out_flags) *out_flags = flags_buf;
    if (out_flag_count) *out_flag_count = nf;
    if (out_kv_count) *out_kv_count = nk;
    if (env) {
        memset(env, 0, sizeof(*env));
        env->flags = flags_buf;
        env->flag_count = nf;
        env->kv = kv_buf;
        env->kv_count = nk;
    }
}

static bool key_event_to_stroke(const wui_tk_key_event *ev, wsap_keystroke *out)
{
    memset(out, 0, sizeof(*out));
    if (ev->mods & WUI_TK_UI_MOD_SHIFT) out->mods |= WSAP_MOD_SHIFT;
    if (ev->mods & WUI_TK_UI_MOD_CTRL) out->mods |= WSAP_MOD_CTRL;
    if (ev->mods & WUI_TK_UI_MOD_ALT) out->mods |= WSAP_MOD_ALT;
    if (ev->mods & WUI_TK_UI_MOD_SUPER) out->mods |= WSAP_MOD_SUPER;

    switch ((wui_tk_ui_key)ev->key) {
    case WUI_TK_UI_KEY_ENTER:
    case WUI_TK_UI_KEY_KP_ENTER: out->key_kind = WSAP_KEY_ENTER; return true;
    case WUI_TK_UI_KEY_ESCAPE: out->key_kind = WSAP_KEY_ESCAPE; return true;
    case WUI_TK_UI_KEY_TAB: out->key_kind = WSAP_KEY_TAB; return true;
    case WUI_TK_UI_KEY_BACKSPACE: out->key_kind = WSAP_KEY_BACKSPACE; return true;
    case WUI_TK_UI_KEY_DELETE: out->key_kind = WSAP_KEY_DELETE; return true;
    case WUI_TK_UI_KEY_INSERT: out->key_kind = WSAP_KEY_INSERT; return true;
    case WUI_TK_UI_KEY_UP: out->key_kind = WSAP_KEY_UP; return true;
    case WUI_TK_UI_KEY_DOWN: out->key_kind = WSAP_KEY_DOWN; return true;
    case WUI_TK_UI_KEY_LEFT: out->key_kind = WSAP_KEY_LEFT; return true;
    case WUI_TK_UI_KEY_RIGHT: out->key_kind = WSAP_KEY_RIGHT; return true;
    case WUI_TK_UI_KEY_HOME: out->key_kind = WSAP_KEY_HOME; return true;
    case WUI_TK_UI_KEY_END: out->key_kind = WSAP_KEY_END; return true;
    case WUI_TK_UI_KEY_PAGE_UP: out->key_kind = WSAP_KEY_PAGE_UP; return true;
    case WUI_TK_UI_KEY_PAGE_DOWN: out->key_kind = WSAP_KEY_PAGE_DOWN; return true;
    case WUI_TK_UI_KEY_F1: out->key_kind = WSAP_KEY_F1; return true;
    case WUI_TK_UI_KEY_F2: out->key_kind = WSAP_KEY_F2; return true;
    case WUI_TK_UI_KEY_F3: out->key_kind = WSAP_KEY_F3; return true;
    case WUI_TK_UI_KEY_F4: out->key_kind = WSAP_KEY_F4; return true;
    case WUI_TK_UI_KEY_F5: out->key_kind = WSAP_KEY_F5; return true;
    case WUI_TK_UI_KEY_F6: out->key_kind = WSAP_KEY_F6; return true;
    case WUI_TK_UI_KEY_F7: out->key_kind = WSAP_KEY_F7; return true;
    case WUI_TK_UI_KEY_F8: out->key_kind = WSAP_KEY_F8; return true;
    case WUI_TK_UI_KEY_F9: out->key_kind = WSAP_KEY_F9; return true;
    case WUI_TK_UI_KEY_F10: out->key_kind = WSAP_KEY_F10; return true;
    case WUI_TK_UI_KEY_F11: out->key_kind = WSAP_KEY_F11; return true;
    case WUI_TK_UI_KEY_F12: out->key_kind = WSAP_KEY_F12; return true;
    default:
        uint32_t cp = ev->text;
        if (cp < 0x20u && ev->keycode >= 0x20u && ev->keycode <= 0x10FFFFu) {
            cp = ev->keycode;
        }
        if ((out->mods & WSAP_MOD_CTRL) && cp >= 1 && cp <= 26)
            cp = 'a' + cp - 1;
        if (cp == ' ') {
            out->key_kind = WSAP_KEY_SPACE;
            out->codepoint = ' ';
            return true;
        }
        if (cp >= 0x21u && cp <= 0x10FFFFu) {
            out->key_kind = WSAP_KEY_CHAR;
            out->codepoint = (cp < 0x80u) ? (uint32_t)tolower((int)cp) : cp;
            return true;
        }
        return false;
    }
}

bool wsap_ide_handle_key(wsap_ide *ide, const wui_tk_key_event *ev)
{
    if (!ide || !ev || !ev->pressed || !ide->keymap) return false;
    wsap_keystroke ks;
    if (!key_event_to_stroke(ev, &ks)) return false;

    /* Printable unmodified characters go straight to text input unless a chord is pending. */
    if (ide->pending_count == 0u && ks.key_kind == WSAP_KEY_CHAR &&
        (ks.mods & (WSAP_MOD_CTRL | WSAP_MOD_ALT | WSAP_MOD_SUPER)) == 0u) {
        return false;
    }

    wsap_ctx_kv kv[8];
    wsap_context_env env;
    wsap_ide_fill_context(ide, NULL, NULL, kv, 8u, NULL, &env);

    wsap_key_match match = { 0 };
    size_t hint_count = 0u;
    wsap_key_match_result res = wsap_keymap_resolve(
        ide->keymap, ide->pending_strokes, ide->pending_count, &ks, &env,
        &match, ide->pending_hints, 32u, &hint_count);

    if (res == WSAP_KEY_PENDING) {
        if (ide->pending_count < WSAP_KEYMAP_MAX_CHORD) {
            ide->pending_strokes[ide->pending_count++] = ks;
        }
        ide->pending_hint_count = hint_count;
        ide->which_key_visible = true;
        wsap_modals_refresh_which_key(ide);
        return true;
    }
    ide->pending_count = 0u;
    ide->pending_hint_count = 0u;
    ide->which_key_visible = false;
    wsap_modals_refresh_which_key(ide);

    if (res == WSAP_KEY_MATCH && match.action_id != WSAP_ACT_NONE) {
        /* Let the search field process editing keys like Cmd+Backspace
         * before their terminal bindings can write to the running shell. */
        if (ide->focus_part == WSAP_FOCUS_TERMINAL &&
            (match.action_id == WSAP_ACT_TERMINAL_SEND_KEYSTROKE ||
             match.action_id == WSAP_ACT_TERMINAL_SEND_TEXT)) {
            wsap_terminal_view *tv = wsap_ide_active_term_view(ide);
            if (tv && tv->search_open) return false;
        }
        return wsap_dispatch_action(ide, match.action_id, match.arg_json);
    }
    return false;
}

void wsap_ide_refresh_git_for_active(wsap_ide *ide)
{
    wsap_ide_request_blame(ide);
    if (!ide || !ide->git) return;
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    if (!ev || !ev->doc) return;
    const char *path = editor_document_path(ev->doc);
    const char *wd = wsap_git_workdir(ide->git);
    if (!path || !wd) return;
    size_t wlen = strlen(wd);
    const char *rel = path;
    if (strncmp(path, wd, wlen) == 0) {
        rel = path + wlen;
        while (*rel == '/') rel++;
    }
    wsap_diff_hunks_clear(&ev->diff_hunks);
    wsap_git_diff diff = { 0 };
    if (wsap_git_diff_file(ide->git, rel, false, &diff) == WSAP_GIT_OK) {
        for (size_t i = 0u; i < diff.hunk_count; i++) {
            uint32_t sl = diff.hunks[i].start_line > 0u ? diff.hunks[i].start_line - 1u : 0u;
            enum wsap_diff_kind k = diff.hunks[i].kind == WSAP_GIT_HUNK_ADDED ? WSAP_DIFF_ADDED
                                  : diff.hunks[i].kind == WSAP_GIT_HUNK_DELETED ? WSAP_DIFF_DELETED
                                  : WSAP_DIFF_MODIFIED;
            wsap_diff_hunks_add(&ev->diff_hunks, sl, diff.hunks[i].line_count, k);
        }
        wsap_git_diff_free(&diff);
    }
    wui_tk_widget_invalidate_flags(&ev->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

bool wsap_ide_set_buffer_query(wsap_ide *ide, const char *query)
{
    if (!ide || !query) return false;
    if (ide->buffer_search_query && !strcmp(ide->buffer_search_query, query)) return true;
    char *copy = strdup(query);
    if (!copy) return false;
    free(ide->buffer_search_query);
    ide->buffer_search_query = copy;
    return true;
}

void wsap_ide_run_buffer_search(wsap_ide *ide, const char *query, bool jump_next, int dir)
{
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    if (!ev || !ev->doc) return;
    if (query) {
        if (!wsap_ide_set_buffer_query(ide, query)) return;
        wsap_search_history_push(&ide->search_history, ide->buffer_search_query);
    }
    if (!ide->buffer_search_query[0]) {
        wsap_editor_view_set_matches(ev, NULL, 0u, 0u);
        return;
    }
    size_t len = 0u;
    char *all = editor_text_dup(editor_document_text(ev->doc), &len);
    if (!all) return;
    wsap_search_match *matches = NULL;
    size_t count = 0u;
    char err[128] = { 0 };
    if (wsap_search_buffer(all, len, ide->buffer_search_query, &ide->search_opts,
                           &matches, &count, err, sizeof(err))) {
        size_t active = ev->search_active_index;
        if (count > 0u) {
            if (jump_next) {
                if (dir >= 0) active = (active + 1u) % count;
                else active = (active + count - 1u) % count;
            } else if (active >= count) {
                active = 0u;
            }
            wsap_cursors_set(&ev->cursors, matches[active].start, matches[active].end);
            wsap_editor_view_scroll_to_caret(ev);
        }
        wsap_editor_view_set_matches(ev, matches, count, active);
        free(matches);
    }
    free(all);
}

static bool lsp_pos_from_offset(const struct editor_text *text, uint64_t off,
                                wsap_lsp_position *out)
{
    if (!text || !out) return false;
    struct editor_position ep = { 0u, 0u };
    if (!editor_text_position(text, off, EDITOR_COLUMN_UTF16, &ep)) return false;
    *out = (wsap_lsp_position){ ep.line, ep.character };
    return true;
}

static uint64_t lsp_pos_to_offset(const struct editor_text *text, wsap_lsp_position pos)
{
    if (!text) return 0u;
    uint64_t off = 0u;
    struct editor_position ep = { pos.line, pos.character };
    if (editor_text_offset_at(text, ep, EDITOR_COLUMN_UTF16, &off)) {
        return off;
    }
    uint32_t lines = editor_text_line_count(text);
    if (lines == 0u) return 0u;
    uint32_t ln = pos.line < lines ? pos.line : lines - 1u;
    struct editor_line li;
    if (!editor_text_line(text, ln, &li)) return 0u;
    if (pos.line >= lines) return li.start + li.length;
    char *bytes = malloc(li.length > 0u ? (size_t)li.length : 1u);
    if (!bytes) return li.start + li.length;
    if (li.length > 0u) editor_text_copy(text, li.start, li.length, bytes);
    uint64_t total = editor_column_units(bytes, li.length, EDITOR_COLUMN_UTF16);
    free(bytes);
    if ((uint64_t)pos.character >= total) return li.start + li.length;
    /* A UTF-16 column inside a surrogate pair clamps to the code point start. */
    if (pos.character > 0u) {
        ep.character = pos.character - 1u;
        if (editor_text_offset_at(text, ep, EDITOR_COLUMN_UTF16, &off)) return off;
    }
    return li.start;
}

static void lsp_send_did_open_for_client(wsap_lsp_client *client,
                                         const char *client_lang, wsap_tab *tab)
{
    if (!client || !client_lang || !tab || !tab->editor || !tab->editor->doc) {
        return;
    }
    const char *path = editor_document_path(tab->editor->doc);
    const char *lid = tab->editor->syntax ? lsp_lang_id(wsap_syntax_lang(tab->editor->syntax)) : NULL;
    if (!path || !lid || strcmp(lid, client_lang) != 0) {
        return;
    }
    char *uri = wsap_lsp_path_to_uri(path);
    if (!uri) return;
    char *all = editor_text_dup(editor_document_text(tab->editor->doc), NULL);
    if (all) {
        wsap_lsp_did_open(client, uri, lid, all);
        free(all);
    }
    free(uri);
}

static void lsp_handle_init(wsap_ide *ide, wsap_lsp_client *client,
                            const char *client_lang, bool *initialized_flag,
                            const wsap_lsp_response *resp)
{
    if (!ide || !client || !resp || resp->has_error) return;
    wsap_lsp_initialized(client);
    *initialized_flag = true;
    wsap_pane *panes[32];
    size_t count = 0u;
    collect_panes(ide->pane_root, panes, 32u, &count);
    for (size_t pi = 0u; pi < count; pi++) {
        for (size_t ti = 0u; ti < panes[pi]->tab_count; ti++) {
            lsp_send_did_open_for_client(client, client_lang, panes[pi]->tabs[ti]);
        }
    }
    wsap_tab *active = wsap_ide_active_tab(ide);
    if (active && active->editor) {
        schedule_lsp_doc_features(ide, active, 150u);
    }
}

static void lsp_slot_init_cb(const wsap_lsp_response *resp, void *ud)
{
    wsap_lsp_slot_cb_ctx *ctx = ud;
    if (!ctx || !ctx->ide || ctx->slot_idx >= WSAP_LSP_POOL_MAX) return;
    wsap_ide *ide = ctx->ide;
    wsap_lsp_pool_slot *s = &ide->lsp_pool[ctx->slot_idx];
    wsap_lsp_client *client = ctx->is_aux ? s->aux : s->primary;
    bool *flag = ctx->is_aux ? &s->aux_initialized : &s->initialized;
    lsp_handle_init(ide, client, s->lang, flag, resp);
    if (ctx->slot_idx == ide->lsp_pool_active) {
        lsp_pool_sync_mirrors(ide);
    }
}

static void lsp_merge_diagnostics(struct editor_diagnostics *dest,
                                  const struct editor_text *text,
                                  const char *source_tag,
                                  const wsap_lsp_diagnostic *diags,
                                  size_t count)
{
    if (!dest || !text) return;
    const char *tag = (source_tag && source_tag[0]) ? source_tag : "lsp";
    /* The comparison ignores case because servers like ruff emit "Ruff". */
    editor_diagnostics_remove_source(dest, tag);
    for (size_t i = 0u; i < count; i++) {
        uint64_t start = lsp_pos_to_offset(text, diags[i].range.start);
        uint64_t end = lsp_pos_to_offset(text, diags[i].range.end);
        if (end < start) end = start;
        enum editor_severity sev = diags[i].severity == 1 ? EDITOR_SEVERITY_ERROR
                                 : diags[i].severity == 2 ? EDITOR_SEVERITY_WARNING
                                 : diags[i].severity == 3 ? EDITOR_SEVERITY_INFO
                                 : EDITOR_SEVERITY_HINT;
        struct editor_diagnostic d = {
            .range = { start, end - start },
            .severity = sev,
            .source = (diags[i].source && diags[i].source[0]) ? diags[i].source : tag,
            .message = diags[i].message,
            .code = diags[i].code,
            .code_url = diags[i].code_url,
        };
        editor_diagnostics_add(dest, &d);
    }
}

static void lsp_on_diagnostics_from(wsap_ide *ide, const char *source_tag,
                                    bool dual_active,
                                    const char *uri,
                                    const wsap_lsp_diagnostic *diags,
                                    size_t count)
{
    if (!ide || !uri || ide->diag_refresh_paused) return;
    char *path = wsap_lsp_uri_to_path(uri);
    if (!path) return;
    char *norm = realpath(path, NULL);
    const char *match_path = norm ? norm : path;

    bool updated = false;
    wsap_pane *panes[32];
    size_t pcount = 0u;
    collect_panes(ide->pane_root, panes, 32u, &pcount);
    for (size_t pi = 0u; pi < pcount; pi++) {
        for (size_t ti = 0u; ti < panes[pi]->tab_count; ti++) {
            wsap_tab *t = panes[pi]->tabs[ti];
            if (!t->editor || !t->editor->doc || !t->editor->diagnostics) continue;
            const char *tpath = editor_document_path(t->editor->doc);
            if (!tpath) continue;
            char *tnorm = realpath(tpath, NULL);
            bool eq = strcmp(tnorm ? tnorm : tpath, match_path) == 0;
            free(tnorm);
            if (!eq) continue;

            const struct editor_text *text = editor_document_text(t->editor->doc);
            /* Single-server mode clears all diagnostics so sources like "clang" do not go stale. */
            if (!dual_active) {
                editor_diagnostics_clear(t->editor->diagnostics);
            }
            lsp_merge_diagnostics(t->editor->diagnostics, text, source_tag, diags, count);
            wui_tk_widget_invalidate_flags(&t->editor->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            updated = true;
        }
    }
    free(norm);
    free(path);
    if (updated) {
        bool rebuilt_diag_tab = false;
        for (size_t pi = 0u; pi < pcount; pi++) {
            for (size_t ti = 0u; ti < panes[pi]->tab_count; ti++) {
                wsap_tab *dt = panes[pi]->tabs[ti];
                if (dt && dt->kind == WSAP_ITEM_DIAGNOSTICS) {
                    wui_tk_widget *next = wsap_panels_build_diagnostics_view(ide);
                    if (next) {
                        if (dt->custom_root) {
                            if (dt->custom_root->parent) {
                                wui_tk_widget_remove_child(dt->custom_root->parent, dt->custom_root);
                            }
                            wui_tk_widget_destroy(dt->custom_root);
                        }
                        dt->custom_root = next;
                        rebuilt_diag_tab = true;
                    }
                }
            }
        }
        if (rebuilt_diag_tab) {
            wsap_ide_rebuild_panes(ide);
        }
        for (int dock = 0; dock < WSAP_DOCK_CAP; dock++) {
            wsap_dock_panel_id panel = ide->dock_active_panel[dock];
            if (wsap_dock_is_open(ide, dock) &&
                (panel == WSAP_PANEL_DIAGNOSTICS || panel == WSAP_PANEL_PROBLEMS)) {
                wsap_panels_rebuild_slot(ide, dock);
            }
        }
        wsap_ide_update_statusbar(ide);
    }
}

static void lsp_slot_diag_cb(const char *uri,
                             const wsap_lsp_diagnostic *diags,
                             size_t count, void *ud)
{
    wsap_lsp_slot_cb_ctx *ctx = ud;
    if (!ctx || !ctx->ide || ctx->slot_idx >= WSAP_LSP_POOL_MAX) return;
    wsap_ide *ide = ctx->ide;
    const wsap_lsp_pool_slot *s = &ide->lsp_pool[ctx->slot_idx];
    const char *tag = ctx->is_aux
        ? (s->aux_name ? s->aux_name : s->lang)
        : (s->name ? s->name : s->lang);
    lsp_on_diagnostics_from(ide, tag, s->primary != NULL && s->aux != NULL,
                            uri, diags, count);
}

static void lsp_on_message_cb(int type, const char *msg, void *ud)
{
    wsap_lsp_slot_cb_ctx *ctx = ud;
    if (!ctx || !ctx->ide || !msg || !msg[0] || type > 2) return;
    wsap_ide_show_toast(ctx->ide, msg, NULL);
}

const char *wsap_ide_active_python_venv(const wsap_ide *ide)
{
    if (!ide) return NULL;
    if (ide->python_venv_active && ide->python_venv_active[0]) {
        return ide->python_venv_active;
    }
    return NULL;
}

static char *resolve_active_python_venv(const wsap_ide *ide)
{
    const char *root = (ide->project && wsap_project_root_count(ide->project) > 0u)
        ? wsap_project_root_path(ide->project, 0u) : NULL;
    const wsap_tab *tab = wsap_ide_active_tab(ide);
    const char *fpath = (tab && tab->path) ? tab->path : NULL;
    return wsap_python_detect_venv(root, fpath, ide->settings.python_venv);
}

void wsap_ide_set_python_venv(wsap_ide *ide, const char *venv_path)
{
    if (!ide) return;
    free(ide->settings.python_venv);
    ide->settings.python_venv = (venv_path && venv_path[0]) ? strdup(venv_path) : NULL;
    (void)wsap_settings_save(&ide->settings);

    char *resolved = resolve_active_python_venv(ide);
    bool active_is_python = (ide->lsp_lang && strcmp(ide->lsp_lang, "python") == 0);
    for (size_t i = 0u; i < WSAP_LSP_POOL_MAX; i++) {
        if (ide->lsp_pool[i].lang && strcmp(ide->lsp_pool[i].lang, "python") == 0) {
            lsp_pool_stop_slot(ide, i);
        }
    }
    if (active_is_python) {
        wsap_ide_ensure_lsp_for_active(ide);
    }
    wsap_ide_update_statusbar(ide);
    if (resolved && resolved[0]) {
        char msg[320];
        snprintf(msg, sizeof(msg), "Python environment: %.260s", resolved);
        wsap_ide_show_toast(ide, msg, NULL);
    } else {
        wsap_ide_show_toast(ide, "Python environment: system", NULL);
    }
    free(resolved);
}

void wsap_ide_ensure_lsp_for_active(wsap_ide *ide)
{
    if (!ide || !ide->settings.lsp_enabled) return;
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    if (!ev || !ev->syntax) return;
    const char *lang = lsp_lang_id(wsap_syntax_lang(ev->syntax));
    const wsap_lsp_server_spec *primary = lang ? wsap_lsp_find_server(lang) : NULL;
    if (!lang || !primary) return;

    const char *root = (ide->project && wsap_project_root_count(ide->project) > 0u)
        ? wsap_project_root_path(ide->project, 0u) : ".";
    bool is_python = (strcmp(lang, "python") == 0);
    char *desired_venv = is_python ? resolve_active_python_venv(ide) : NULL;
    const char *want_venv = (is_python && desired_venv) ? desired_venv : "";

    /* Reuse any warm pooled server matching (lang, root, venv). */
    for (size_t i = 0u; i < WSAP_LSP_POOL_MAX; i++) {
        wsap_lsp_pool_slot *s = &ide->lsp_pool[i];
        if (!s->primary || !s->lang || strcmp(s->lang, lang) != 0) continue;
        if (!s->root || strcmp(s->root, root) != 0) continue;
        const char *cur_venv = s->python_venv ? s->python_venv : "";
        if (is_python && strcmp(cur_venv, want_venv) != 0) continue;
        free(desired_venv);
        s->last_used_seq = ++ide->lsp_use_seq;
        ide->lsp_pool_active = i;
        lsp_pool_sync_mirrors(ide);
        wsap_tab *tab = wsap_ide_active_tab(ide);
        if (s->initialized) {
            lsp_send_did_open_for_client(s->primary, s->lang, tab);
        }
        if (s->aux && s->aux_initialized) {
            lsp_send_did_open_for_client(s->aux, s->lang, tab);
        }
        if (tab && tab->editor) {
            schedule_lsp_doc_features(ide, tab, 150u);
        }
        if (is_python) wsap_ide_update_statusbar(ide);
        return;
    }

    /* Pick an empty slot or evict the least-recently-used slot. */
    size_t chosen = 0u;
    uint64_t best_seq = UINT64_MAX;
    for (size_t i = 0u; i < WSAP_LSP_POOL_MAX; i++) {
        if (!ide->lsp_pool[i].primary && !ide->lsp_pool[i].aux) {
            chosen = i;
            break;
        }
        if (ide->lsp_pool[i].last_used_seq < best_seq) {
            best_seq = ide->lsp_pool[i].last_used_seq;
            chosen = i;
        }
    }
    if (ide->lsp_pool[chosen].primary || ide->lsp_pool[chosen].aux ||
        ide->lsp_pool[chosen].lang || ide->lsp_pool[chosen].name ||
        ide->lsp_pool[chosen].root || ide->lsp_pool[chosen].python_venv ||
        ide->lsp_pool[chosen].aux_name) {
        lsp_pool_stop_slot(ide, chosen);
    }

    wsap_lsp_pool_slot *slot = &ide->lsp_pool[chosen];
    slot->last_used_seq = ++ide->lsp_use_seq;
    slot->lang = strdup(lang);
    slot->name = strdup(primary->command);
    slot->root = strdup(root);
    slot->python_venv = is_python ? desired_venv : NULL;
    if (!is_python) free(desired_venv);

    wsap_lsp_callbacks primary_cbs = {
        .on_diagnostics = lsp_slot_diag_cb,
        .on_message = lsp_on_message_cb,
        .user_data = &ide->lsp_pool_cb_ctx[chosen][0],
    };
    if (wsap_lsp_start_spec_env(primary, root, slot->python_venv,
                                &primary_cbs, &slot->primary) && slot->primary) {
        slot->initialized = false;
        wsap_lsp_initialize(slot->primary, lsp_slot_init_cb,
                            &ide->lsp_pool_cb_ctx[chosen][0]);
    } else {
        lsp_pool_stop_slot(ide, chosen);
        return;
    }

    const wsap_lsp_server_spec *aux = wsap_lsp_find_secondary_server(lang, primary->command);
    if (aux) {
        wsap_lsp_callbacks aux_cbs = {
            .on_diagnostics = lsp_slot_diag_cb,
            .on_message = lsp_on_message_cb,
            .user_data = &ide->lsp_pool_cb_ctx[chosen][1],
        };
        if (wsap_lsp_start_spec_env(aux, root, slot->python_venv,
                                    &aux_cbs, &slot->aux) && slot->aux) {
            slot->aux_name = strdup(aux->command);
            slot->aux_initialized = false;
            wsap_lsp_initialize(slot->aux, lsp_slot_init_cb,
                                &ide->lsp_pool_cb_ctx[chosen][1]);
        }
    }
    ide->lsp_pool_active = chosen;
    lsp_pool_sync_mirrors(ide);
    if (is_python) {
        wsap_ide_update_statusbar(ide);
    }
}

typedef struct open_dialog_post {
    wsap_ide *ide;
    bool folder;
    char **paths;
    size_t count;
    wui_tk_status status;
} open_dialog_post;

static void open_dialog_apply(void *ud)
{
    open_dialog_post *p = ud;
    if (!p) return;
    wsap_ide *ide = p->ide;
    if (ide && p->status == WUI_TK_OK && p->count > 0u) {
        for (size_t i = 0u; i < p->count; i++) {
            if (!p->paths[i] || !p->paths[i][0]) continue;
            if (p->folder || is_dir_path(p->paths[i])) {
                wsap_ide_open_folder(ide, p->paths[i]);
            } else {
                wsap_ide_open_file(ide, p->paths[i], 0u, 0u);
            }
        }
    } else if (ide && p->status != WUI_TK_OK && p->status != WUI_TK_ERR_NOT_FOUND) {
        wsap_modals_open_prompt(ide, p->folder ? WSAP_PROMPT_OPEN_FOLDER : WSAP_PROMPT_OPEN_FILE,
                                p->folder ? "Open Folder or File" : "Open File", "");
    }
    for (size_t i = 0u; i < p->count; i++) free(p->paths[i]);
    free(p->paths);
    free(p);
}

typedef struct open_dialog_ctx {
    wsap_ide *ide;
    yasl_loop *loop;
    bool folder;
} open_dialog_ctx;

static void open_dialog_done(void *ud, const wui_tk_file_dialog_result *result)
{
    open_dialog_ctx *ctx = ud;
    if (!ctx) return;
    open_dialog_post *post = calloc(1u, sizeof(*post));
    if (post) {
        post->ide = ctx->ide;
        post->folder = ctx->folder;
        post->status = result ? result->status : WUI_TK_ERR_IO;
        if (result && result->status == WUI_TK_OK && result->count > 0u && result->paths) {
            post->paths = calloc(result->count, sizeof(*post->paths));
            if (post->paths) {
                for (size_t i = 0u; i < result->count; i++) {
                    if (result->paths[i]) post->paths[post->count++] = strdup(result->paths[i]);
                }
            }
        }
        if (ctx->loop && yasl_loop_post(ctx->loop, open_dialog_apply, post) != 0) {
            for (size_t i = 0u; i < post->count; i++) free(post->paths[i]);
            free(post->paths);
            free(post);
        }
    }
    free(ctx);
}

void wsap_ide_request_open_dialog(wsap_ide *ide, bool folder)
{
    if (!ide) return;
    if (!ide->headless && ide->loop) {
        open_dialog_ctx *ctx = calloc(1u, sizeof(*ctx));
        if (ctx) {
            ctx->ide = ide;
            ctx->loop = ide->loop;
            ctx->folder = folder;
            const char *default_dir = (ide->project && wsap_project_root_count(ide->project) > 0u)
                ? wsap_project_root_path(ide->project, 0u) : NULL;
            wui_tk_file_dialog_request req = {
                .kind = folder ? WUI_TK_FILE_DIALOG_OPEN_FOLDER : WUI_TK_FILE_DIALOG_OPEN,
                .flags = folder ? 0u : WUI_TK_FILE_DIALOG_MULTIPLE,
                .title = folder ? "Open Folder" : "Open File",
                .default_dir = default_dir,
                .done = open_dialog_done,
                .userdata = ctx,
            };
            wui_tk_status st = wui_tk_file_dialog_show(&req);
            if (st == WUI_TK_OK) {
                return;
            }
            free(ctx);
        }
    }
    wsap_modals_open_prompt(ide, folder ? WSAP_PROMPT_OPEN_FOLDER : WSAP_PROMPT_OPEN_FILE,
                            folder ? "Open Folder or File" : "Open File", "");
}

void wsap_ide_update_title(wsap_ide *ide)
{
    if (!ide || !ide->title_label) return;
    const char *root_name = NULL;
    if (ide->project && wsap_project_root_count(ide->project) > 0u) {
        root_name = basename_of(wsap_project_root_path(ide->project, 0u));
    }
    wsap_tab *tab = wsap_ide_active_tab(ide);
    const char *tab_name = (tab && tab->title) ? tab->title : NULL;
    char title[256];
    if (root_name && tab_name) {
        snprintf(title, sizeof(title), "%s — %s", root_name, tab_name);
    } else if (root_name) {
        snprintf(title, sizeof(title), "%s", root_name);
    } else if (tab_name) {
        snprintf(title, sizeof(title), "%s", tab_name);
    } else {
        snprintf(title, sizeof(title), "wsap_editor");
    }
    wui_tk_label_set_text(ide->title_label, ide->title_compact ? "" : title);
    if (ide->window && strcmp(wui_tk_yasl_window_title(ide->window), title) != 0) {
        wui_tk_yasl_window_set_title(ide->window, title);
    }
}

static void sync_sym_index_roots(wsap_ide *ide)
{
    if (!ide || !ide->sym_index) return;
    size_t rc = ide->project ? wsap_project_root_count(ide->project) : 0u;
    const char **roots = rc > 0u ? calloc(rc, sizeof(*roots)) : NULL;
    if (roots) {
        for (size_t i = 0u; i < rc; i++) {
            roots[i] = wsap_project_root_path(ide->project, i);
        }
        wsap_symbol_index_set_roots(ide->sym_index, roots, rc);
        free(roots);
    } else {
        wsap_symbol_index_set_roots(ide->sym_index, NULL, 0u);
    }
}

static bool workspace_has_untrusted_configs(const char *root)
{
    if (!root || !root[0]) return false;
    char path[PATH_MAX];
    struct stat st;
    int n = snprintf(path, sizeof(path), "%s/.zed/tasks.json", root);
    if (n > 0 && (size_t)n < sizeof(path) && stat(path, &st) == 0 && S_ISREG(st.st_mode)) {
        return true;
    }
    n = snprintf(path, sizeof(path), "%s/.zed/debug.json", root);
    if (n > 0 && (size_t)n < sizeof(path) && stat(path, &st) == 0 && S_ISREG(st.st_mode)) {
        return true;
    }
    return false;
}

static void refresh_empty_workspace(wsap_ide *ide)
{
    if (ide->pane_root->pane && !ide->pane_root->pane->tab_count) {
        wsap_ide_rebuild_panes(ide);
    }
}

void wsap_ide_open_folder(wsap_ide *ide, const char *path)
{
    if (!ide || !path || !path[0]) return;
    if (!wsap_project_add_root(ide->project, path)) {
        wsap_ide_show_toast(ide, "Folder not found", NULL);
        return;
    }
    if (ide->watcher) {
        (void)wsap_watcher_add_root(ide->watcher, path);
    }
    sync_sym_index_roots(ide);
    wsap_modals_invalidate_file_cache(ide);
    if (ide->git) {
        wsap_git_close(ide->git);
        ide->git = NULL;
    }
    wsap_git_open(path, &ide->git);
    if (wsap_settings_is_path_trusted(&ide->settings, path)) {
        wsap_tasks_load_workspace(&ide->tasks, path);
        wsap_dap_config *cfgs = NULL;
        size_t nc = 0u;
        if (ide->dap && wsap_dap_load_configs(path, &cfgs, &nc)) {
            for (size_t i = 0u; i < nc; i++) wsap_dap_add_config(ide->dap, &cfgs[i]);
            wsap_dap_configs_free(cfgs, nc);
        }
    } else {
        char *user_tasks = wsap_settings_tasks_path();
        if (user_tasks) {
            (void)wsap_tasks_load_file(&ide->tasks, user_tasks);
            free(user_tasks);
        }
        if (workspace_has_untrusted_configs(path)) {
            wsap_ide_show_toast(ide,
                                "Untrusted worktree: project tasks/debug configs skipped",
                                NULL);
        }
    }
    /* Opening from Welcome can pass a path owned by the recent-project list. */
    wsap_settings_add_recent_project(&ide->settings, path);
    wsap_panels_reset_project_scroll(ide);
    refresh_empty_workspace(ide);
    wsap_panels_rebuild_for(ide, WSAP_PANEL_FILES);
    wsap_panels_rebuild_for(ide, WSAP_PANEL_ROOTS);
    wsap_ide_ensure_lsp_for_active(ide);
    wsap_ide_refresh_git_for_active(ide);
    wsap_ide_update_title(ide);
    wsap_ide_update_statusbar(ide);
    wsap_ide_mark_session_dirty(ide);
}

static const char *match_project_root(const wsap_ide *ide, const char *path,
                                      size_t *out_len, size_t *out_count)
{
    const char *matched = NULL;
    size_t best_len = 0u;
    size_t rc = (ide && ide->project) ? wsap_project_root_count(ide->project) : 0u;
    for (size_t i = 0u; i < rc; i++) {
        const char *rp = wsap_project_root_path(ide->project, i);
        if (!rp || !rp[0]) continue;
        size_t rl = strlen(rp);
        if (strncmp(path, rp, rl) == 0 && (path[rl] == '/' || path[rl] == '\0') &&
            rl > best_len) {
            matched = rp;
            best_len = rl;
        }
    }
    if (out_len) *out_len = best_len;
    if (out_count) *out_count = rc;
    return matched;
}

bool wsap_ide_reveal_path_in_tree(wsap_ide *ide, const char *path, bool ensure_panel_visible)
{
    if (!ide || !ide->project || !path || !path[0]) {
        return false;
    }
    char real_buf[PATH_MAX];
    const char *target = realpath(path, real_buf) ? real_buf : path;

    size_t root_len = 0u;
    const char *matched_root = match_project_root(ide, target, &root_len, NULL);
    if (!matched_root) {
        return false;
    }

    bool expanded_any = false;
    char prefix[PATH_MAX];
    snprintf(prefix, sizeof(prefix), "%s", matched_root);
    ptrdiff_t ridx = wsap_project_find_entry(ide->project, prefix);
    if (ridx >= 0) {
        const wsap_project_entry *re = wsap_project_entry_get(ide->project, (size_t)ridx);
        if (re && re->is_dir && !re->is_expanded && target[root_len] == '/') {
            if (wsap_project_set_expanded(ide->project, (size_t)ridx, true)) {
                expanded_any = true;
            }
        }
    }

    const char *cur = target + root_len;
    while (*cur == '/') cur++;
    while (*cur) {
        const char *slash = strchr(cur, '/');
        if (!slash) {
            break; /* stop before final component */
        }
        size_t plen = (size_t)(slash - target);
        if (plen >= sizeof(prefix)) break;
        memcpy(prefix, target, plen);
        prefix[plen] = '\0';
        ptrdiff_t didx = wsap_project_find_entry(ide->project, prefix);
        if (didx < 0) {
            break;
        }
        const wsap_project_entry *de = wsap_project_entry_get(ide->project, (size_t)didx);
        if (de && de->is_dir && !de->is_expanded) {
            if (wsap_project_set_expanded(ide->project, (size_t)didx, true)) {
                expanded_any = true;
            }
        }
        cur = slash + 1;
        while (*cur == '/') cur++;
    }

    ptrdiff_t fidx = wsap_project_find_entry(ide->project, target);
    if (fidx < 0) {
        if (expanded_any) wsap_panels_rebuild_for(ide, WSAP_PANEL_FILES);
        return false;
    }

    bool selection_changed = (ide->project_selected != (size_t)fidx);
    ide->project_selected = (size_t)fidx;

    wui_tk_widget *tree = wsap_panels_project_tree(ide);
    wui_tk_vec2i offset = tree
        ? wui_tk_widget_scroll_offset(tree) : ide->dock_scroll[WSAP_PANEL_FILES];
    int cur_y = offset.y;
    int view_h = tree && tree->bounds.height > 0 ? tree->bounds.height : 400;
    int row_h = tree && tree->first_child && tree->first_child->bounds.height > 0
        ? tree->first_child->bounds.height : 24;
    if (tree && tree->ops->content_size_px(tree).x > tree->bounds.width)
        view_h -= wui_tk_widget_px(tree, WSAP_SCROLLBAR_LANE);
    int row_top = (int)fidx * row_h + wui_tk_widget_px(tree, WSAP_SCROLLBAR_PAD);
    int row_bot = row_top + row_h;
    int next_y = cur_y;
    if (row_top < cur_y) {
        next_y = row_top;
    } else if (row_bot > cur_y + view_h) {
        next_y = row_bot - view_h;
    }

    if (ensure_panel_visible) {
        wsap_ide_activate_dock_panel(ide, WSAP_PANEL_FILES);
    }

    int files_dock = wsap_ide_dock_of_panel(ide, WSAP_PANEL_FILES);
    if (files_dock >= 0 && ide->dock_active_panel[files_dock] == WSAP_PANEL_FILES) {
        if (expanded_any || ensure_panel_visible || !ide->dock_left_list) {
            wsap_panels_rebuild_slot(ide, files_dock);
        } else if (selection_changed) {
            size_t row_i = 0u;
            for (wui_tk_widget *child = ide->dock_left_list->first_child;
                 child != NULL; child = child->next_sibling, row_i++) {
                if (row_i == (size_t)fidx && offset.x >= child->measured_size.x) offset.x = 0;
                wui_tk_widget_set_class(child, row_i == (size_t)fidx
                                        ? "ide-tree-row active"
                                        : "ide-tree-row");
            }
        }
        offset.y = next_y;
        ide->dock_scroll[WSAP_PANEL_FILES] = offset;
        tree = wsap_panels_project_tree(ide);
        if (tree && !wui_tk_vec2i_eq(wui_tk_widget_scroll_offset(tree), offset))
            (void)wui_tk_widget_set_scroll_offset(tree, offset);
    }
    return true;
}

static void close_folder_immediate(wsap_ide *ide, size_t root_index)
{
    if (!ide || !ide->project) return;
    size_t rc = wsap_project_root_count(ide->project);
    if (rc == 0u || root_index >= rc) return;

    const char *removed = wsap_project_root_path(ide->project, root_index);
    char removed_copy[PATH_MAX] = { 0 };
    if (removed && removed[0]) {
        snprintf(removed_copy, sizeof(removed_copy), "%s", removed);
    }
    bool had_git_here = false;
    if (ide->git && removed_copy[0]) {
        const char *wd = wsap_git_workdir(ide->git);
        if (wd && strncmp(wd, removed_copy, strlen(removed_copy)) == 0) {
            had_git_here = true;
        }
    }
    if (!wsap_project_remove_root(ide->project, root_index)) return;
    if (ide->watcher && removed_copy[0]) {
        wsap_watcher_remove_root(ide->watcher, removed_copy);
    }

    ide->project_selected = 0u;
    ide->git_selected = 0u;
    wsap_panels_reset_project_scroll(ide);
    wsap_search_project_hits_free(ide->project_hits, ide->project_hit_count);
    ide->project_hits = NULL;
    ide->project_hit_count = 0u;
    sync_sym_index_roots(ide);
    wsap_modals_invalidate_file_cache(ide);

    size_t rem = wsap_project_root_count(ide->project);
    if (rem == 0u) {
        refresh_empty_workspace(ide);
        if (ide->git) {
            wsap_git_close(ide->git);
            ide->git = NULL;
        }
    } else if (had_git_here) {
        if (ide->git) {
            wsap_git_close(ide->git);
            ide->git = NULL;
        }
        const char *next_root = wsap_project_root_path(ide->project, 0u);
        if (next_root) wsap_git_open(next_root, &ide->git);
    }

    wsap_panels_rebuild_for(ide, WSAP_PANEL_FILES);
    wsap_panels_rebuild_for(ide, WSAP_PANEL_ROOTS);
    wsap_ide_refresh_git_for_active(ide);
    wsap_ide_update_title(ide);
    wsap_ide_update_statusbar(ide);
    wsap_ide_show_toast(ide, rem == 0u ? "Closed folder" : "Removed folder from project", NULL);
    wsap_ide_mark_session_dirty(ide);
}

void wsap_ide_close_folder(wsap_ide *ide, size_t root_index)
{
    if (!ide || !ide->project) return;
    if (!ide->headless && ide->modal_overlay) {
        if (ide->dirty_prompt_active) return;
        ide->pending_close_kind = WSAP_CLOSE_FOLDER;
        ide->pending_close_root = root_index;
        ide->pending_close_pane = NULL;
        ide->pending_close_tab = NULL;
        continue_pending_close(ide);
        return;
    }
    close_folder_immediate(ide, root_index);
}

static void close_all_folders_immediate(wsap_ide *ide)
{
    if (!ide || !ide->project) return;
    while (wsap_project_root_count(ide->project) > 0u) {
        wsap_project_remove_root(ide->project, 0u);
    }
    if (ide->watcher) {
        wsap_watcher_clear(ide->watcher);
    }
    ide->project_selected = 0u;
    ide->git_selected = 0u;
    wsap_panels_reset_project_scroll(ide);
    wsap_search_project_hits_free(ide->project_hits, ide->project_hit_count);
    ide->project_hits = NULL;
    ide->project_hit_count = 0u;
    sync_sym_index_roots(ide);
    wsap_modals_invalidate_file_cache(ide);
    if (ide->git) {
        wsap_git_close(ide->git);
        ide->git = NULL;
    }
    refresh_empty_workspace(ide);
    wsap_panels_rebuild_for(ide, WSAP_PANEL_FILES);
    wsap_panels_rebuild_for(ide, WSAP_PANEL_ROOTS);
    wsap_ide_refresh_git_for_active(ide);
    wsap_ide_update_title(ide);
    wsap_ide_update_statusbar(ide);
    wsap_ide_show_toast(ide, "Closed all folders", NULL);
    wsap_ide_mark_session_dirty(ide);
}

void wsap_ide_close_all_folders(wsap_ide *ide)
{
    if (!ide || !ide->project) return;
    if (!ide->headless && ide->modal_overlay) {
        if (ide->dirty_prompt_active) return;
        ide->pending_close_kind = WSAP_CLOSE_ALL_FOLDERS;
        ide->pending_close_pane = NULL;
        ide->pending_close_tab = NULL;
        continue_pending_close(ide);
        return;
    }
    close_all_folders_immediate(ide);
}

static void rebuild_settings_tabs(wsap_ide *ide)
{
    wsap_pane *panes[32];
    size_t count = 0u;
    collect_panes(ide->pane_root, panes, 32u, &count);
    for (size_t pi = 0u; pi < count; pi++) {
        for (size_t ti = 0u; ti < panes[pi]->tab_count; ti++) {
            wsap_tab *t = panes[pi]->tabs[ti];
            if (t && t->kind == WSAP_ITEM_SETTINGS) {
                wui_tk_widget *next_settings = wsap_panels_build_settings_view(ide);
                if (next_settings) {
                    if (t->custom_root) {
                        if (t->custom_root->parent) {
                            wui_tk_widget_remove_child(t->custom_root->parent, t->custom_root);
                        }
                        wui_tk_widget_destroy(t->custom_root);
                    }
                    t->custom_root = next_settings;
                }
            }
        }
    }
}

void wsap_ide_set_icon_pack(wsap_ide *ide, const char *theme_json_path)
{
    if (!ide) return;
    wsap_icon_pack *next = NULL;
    if (theme_json_path && theme_json_path[0]) {
        next = wsap_icon_pack_load(theme_json_path, ide->settings.dark_mode);
        if (!next) {
            wsap_ide_show_toast(ide, "Failed to load icon pack", NULL);
            return;
        }
    }
    free(ide->settings.icon_pack);
    ide->settings.icon_pack = (theme_json_path && theme_json_path[0]) ? strdup(theme_json_path) : NULL;
    (void)wsap_settings_save(&ide->settings);

    wsap_icon_cache_set_pack(ide->icon_cache, next);
    wsap_icon_pack_destroy(ide->icon_pack);
    ide->icon_pack = next;

    rebuild_settings_tabs(ide);
    wsap_ide_rebuild_panes(ide);
    wsap_panels_rebuild_for(ide, WSAP_PANEL_FILES);

    char msg[192];
    if (next && wsap_icon_pack_name(next)) {
        snprintf(msg, sizeof(msg), "Icon pack: %.160s", wsap_icon_pack_name(next));
    } else {
        snprintf(msg, sizeof(msg), "Icon pack: Built-in");
    }
    wsap_ide_show_toast(ide, msg, NULL);
}

void wsap_ide_install_icon_pack(wsap_ide *ide, const char *spec)
{
    if (!ide || !spec || !spec[0]) return;
    if (ide->icon_install_job) {
        wsap_ide_show_toast(ide, "An icon pack install is already running", NULL);
        return;
    }
    wsap_icon_install_job *job = wsap_icon_pack_install_async(spec, NULL);
    if (!job) {
        wsap_ide_show_toast(ide, "Failed to start icon pack install", NULL);
        return;
    }
    ide->icon_install_job = job;
    char msg[256];
    snprintf(msg, sizeof(msg), "Installing icon pack: %.200s...", spec);
    wsap_ide_show_toast(ide, msg, NULL);
}

void wsap_ide_refresh_style(wsap_ide *ide)
{
    if (!ide) return;
    wui_tk_css_sheet next = { 0 };
    if (wsap_theme_build_css_with_fonts(ide->theme, ide->settings.ui_font_family,
                                        ide->settings.ui_font_size,
                                        ide->settings.buffer_font_family, &next)) {
        if (ide->has_css_sheet) wui_tk_css_sheet_destroy(&ide->css_sheet);
        ide->css_sheet = next;
        ide->has_css_sheet = true;
        if (ide->window) {
            /* The Cocoa window is opaque. Keep imported alpha on painted
             * layers, with an opaque base underneath. Wayland needs a clear
             * background outside the rounded window corners. */
            enum yasl_backend backend = yasl_get_backend();
            uint32_t clear = wui_tk_color_to_argb32(ide->theme->bg);
            if (backend == YASL_BACKEND_COCOA) clear |= 0xff000000u;
            if (backend == YASL_BACKEND_WAYLAND) clear = 0u;
            wui_tk_yasl_ui_set_style(ide->window, &ide->css_sheet, NULL, clear);
            for (int i = 0; i < WSAP_PANEL_COUNT; i++) {
                if (ide->floating[i].window)
                    wui_tk_yasl_ui_set_style(ide->floating[i].window, &ide->css_sheet, NULL,
                                             clear | 0xff000000u);
            }
        } else if (ide->ui_root && wui_tk_widget_surface(ide->ui_root)) {
            wui_tk_surface_set_sheet(wui_tk_widget_surface(ide->ui_root), &ide->css_sheet);
        }
    }
}

void wsap_ide_apply_theme(wsap_ide *ide, const char *theme_name)
{
    if (!ide) return;
    ide->theme = wsap_theme_resolve(ide->installed_themes, theme_name);
    free(ide->settings.theme_name);
    ide->settings.theme_name = strdup(ide->theme->key ? ide->theme->key : ide->theme->name);
    ide->settings.dark_mode = ide->theme->dark;

    if (ide->settings.icon_pack && ide->settings.icon_pack[0]) {
        wsap_icon_pack *reloaded = wsap_icon_pack_load(ide->settings.icon_pack, ide->settings.dark_mode);
        if (reloaded) {
            wsap_icon_cache_set_pack(ide->icon_cache, reloaded);
            wsap_icon_pack_destroy(ide->icon_pack);
            ide->icon_pack = reloaded;
        }
    }

    wsap_ide_refresh_style(ide);

    build_status_left(ide);
    for (size_t i = 0u; i < ide->dock_term_count; i++) {
        if (ide->dock_terms[i].view) {
            wsap_terminal_view_set_theme(ide->dock_terms[i].view, ide->theme);
        }
        if (ide->dock_terms[i].split_view) {
            wsap_terminal_view_set_theme(ide->dock_terms[i].split_view, ide->theme);
        }
    }
    wsap_pane *panes[32];
    size_t count = 0u;
    collect_panes(ide->pane_root, panes, 32u, &count);
    for (size_t pi = 0u; pi < count; pi++) {
        for (size_t ti = 0u; ti < panes[pi]->tab_count; ti++) {
            wsap_tab *t = panes[pi]->tabs[ti];
            if (t->editor) wsap_editor_view_set_theme(t->editor, ide->theme);
            if (t->term_view) wsap_terminal_view_set_theme(t->term_view, ide->theme);
            if (t->md_view) wsap_md_view_set_theme(t->md_view, ide->theme);
            if (t->img_view) wsap_img_view_set_theme(t->img_view, ide->theme);
            if (t->table_view) wsap_table_view_set_theme(t->table_view, ide->theme);
            if (t->nb_view) wsap_notebook_view_set_theme(t->nb_view, ide->theme);
            if (t->graph_view) wsap_git_graph_view_set_theme(t->graph_view, ide->theme);
            if (t->kind == WSAP_ITEM_SETTINGS) {
                wui_tk_widget *next_settings = wsap_panels_build_settings_view(ide);
                if (next_settings) {
                    if (t->custom_root) {
                        if (t->custom_root->parent) {
                            wui_tk_widget_remove_child(t->custom_root->parent, t->custom_root);
                        }
                        wui_tk_widget_destroy(t->custom_root);
                    }
                    t->custom_root = next_settings;
                }
            }
        }
    }
    wsap_ide_rebuild_panes(ide);
    wsap_panels_rebuild_all(ide);
    if (ide->dnd) {
        wsap_dnd_set_theme(ide->dnd, ide->theme, ide->fonts);
        wsap_dnd_set_icon_cache(ide->dnd, ide->icon_cache);
    }
    wsap_ide_update_title(ide);
    wsap_ide_update_statusbar(ide);
}

static wsap_tab *find_tab_for_editor(const wsap_ide *ide, const wsap_editor_view *ev)
{
    if (!ide || !ev || !ide->pane_root) return NULL;
    wsap_pane *panes[32];
    size_t pcount = 0u;
    collect_panes(ide->pane_root, panes, 32u, &pcount);
    for (size_t pi = 0u; pi < pcount; pi++) {
        for (size_t ti = 0u; ti < panes[pi]->tab_count; ti++) {
            if (panes[pi]->tabs[ti] && panes[pi]->tabs[ti]->editor == ev) {
                return panes[pi]->tabs[ti];
            }
        }
    }
    return NULL;
}

static wsap_lsp_pool_slot *lsp_slot_owning_client(wsap_ide *ide,
                                                   const wsap_lsp_client *client,
                                                   bool *out_is_aux)
{
    if (!ide || !client) return NULL;
    for (size_t i = 0u; i < WSAP_LSP_POOL_MAX; i++) {
        wsap_lsp_pool_slot *s = &ide->lsp_pool[i];
        if (s->primary == client) {
            if (out_is_aux) *out_is_aux = false;
            return s;
        }
        if (s->aux == client) {
            if (out_is_aux) *out_is_aux = true;
            return s;
        }
    }
    return NULL;
}

static void schedule_lsp_doc_features(wsap_ide *ide, wsap_tab *tab, uint32_t delay_ms)
{
    if (!ide || !tab || !tab->editor || !tab->editor->doc ||
        !ide->settings.lsp_enabled || ide->headless || !ide->window) {
        return;
    }
    if (!editor_document_path(tab->editor->doc)) return;
    uint64_t now_ms = wui_tk_yasl_window_frame_time_ms(ide->window);
    uint64_t rev = editor_document_revision(tab->editor->doc);
    if (ide->settings.inlay_hints) {
        ide->inlay_req_tab = tab;
        ide->inlay_req_rev = rev;
        ide->inlay_req_due_ms = now_ms + (uint64_t)delay_ms;
    }
    if (tab->lsp_folds_rev != rev || tab->lsp_fold_count == 0u) {
        ide->fold_req_tab = tab;
        ide->fold_req_rev = rev;
        ide->fold_req_due_ms = now_ms + (uint64_t)delay_ms;
    }
}

static void lsp_inlay_hint_cb(const wsap_lsp_response *resp, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide || !resp) return;
    wsap_tab *tab = ide->inlay_req_tab;
    uint64_t expected_rev = ide->inlay_req_rev;
    wsap_pane *pane = NULL;
    size_t idx = 0u;
    bool tab_live = tab && find_tab_in_panes(ide, tab, &pane, &idx);
    if (resp->has_error) {
        if (resp->error_code == -32601) {
            wsap_lsp_client *c = (tab_live && tab->editor)
                ? lsp_client_for_editor(ide, tab->editor) : ide->lsp;
            bool is_aux = false;
            wsap_lsp_pool_slot *s = lsp_slot_owning_client(ide, c, &is_aux);
            if (s) {
                if (is_aux) s->aux_no_inlay = true;
                else s->no_inlay = true;
                lsp_pool_sync_mirrors(ide);
            }
        }
        return;
    }
    if (!tab_live || !tab->editor || !tab->editor->doc) {
        return;
    }
    if (editor_document_revision(tab->editor->doc) != expected_rev) {
        return;
    }
    wsap_inlay_hints_clear(&tab->editor->inlay_hints);
    const struct editor_text *txt = editor_document_text(tab->editor->doc);
    for (size_t i = 0u; i < resp->inlay_hint_count; i++) {
        const wsap_lsp_inlay_hint_info *h = &resp->inlay_hints[i];
        if (!h->label || !h->label[0]) continue;
        struct editor_line li;
        if (!editor_text_line(txt, h->position.line, &li)) continue;
        uint64_t off = li.start;
        struct editor_position ep = { h->position.line, h->position.character };
        (void)editor_text_offset_at(txt, ep, EDITOR_COLUMN_UTF16, &off);
        uint32_t byte_col = off >= li.start ? (uint32_t)(off - li.start) : 0u;
        enum wsap_inlay_kind kind = h->kind == 1 ? WSAP_INLAY_TYPE
                                  : h->kind == 2 ? WSAP_INLAY_PARAMETER
                                  : WSAP_INLAY_OTHER;
        char lbl[128];
        snprintf(lbl, sizeof(lbl), "%s%s%s",
                 h->padding_left ? " " : "",
                 h->label,
                 h->padding_right ? " " : "");
        (void)wsap_inlay_hints_add(&tab->editor->inlay_hints,
                                   h->position.line, byte_col, lbl, kind);
    }
    wui_tk_widget_invalidate_flags(&tab->editor->widget,
                                   WUI_TK_WIDGET_INVALIDATE_PAINT);
}

static void lsp_folding_range_cb(const wsap_lsp_response *resp, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide || !resp) return;
    wsap_tab *tab = ide->fold_req_tab;
    uint64_t expected_rev = ide->fold_req_rev;
    wsap_pane *pane = NULL;
    size_t idx = 0u;
    bool tab_live = tab && find_tab_in_panes(ide, tab, &pane, &idx);
    if (resp->has_error) {
        if (resp->error_code == -32601) {
            wsap_lsp_client *c = (tab_live && tab->editor)
                ? lsp_client_for_editor(ide, tab->editor) : ide->lsp;
            bool is_aux = false;
            wsap_lsp_pool_slot *s = lsp_slot_owning_client(ide, c, &is_aux);
            if (s) {
                if (is_aux) s->aux_no_folding = true;
                else s->no_folding = true;
                lsp_pool_sync_mirrors(ide);
            }
        }
        return;
    }
    if (!tab_live || !tab->editor || !tab->editor->doc) {
        return;
    }
    if (editor_document_revision(tab->editor->doc) != expected_rev) {
        return;
    }
    for (size_t i = 0u; i < tab->lsp_fold_count; i++) {
        free(tab->lsp_folds[i].kind);
    }
    free(tab->lsp_folds);
    tab->lsp_folds = NULL;
    tab->lsp_fold_count = 0u;
    tab->lsp_folds_rev = expected_rev;
    if (resp->folding_range_count == 0u) {
        wsap_editor_view_set_fold_candidates(tab->editor, NULL, 0u);
        return;
    }
    wsap_lsp_folding_range_info *arr = calloc(resp->folding_range_count, sizeof(*arr));
    struct wsap_fold_candidate *cands = calloc(resp->folding_range_count, sizeof(*cands));
    if (!arr || !cands) {
        free(arr);
        free(cands);
        return;
    }
    for (size_t i = 0u; i < resp->folding_range_count; i++) {
        arr[i].start_line = resp->folding_ranges[i].start_line;
        arr[i].end_line = resp->folding_ranges[i].end_line;
        arr[i].kind = resp->folding_ranges[i].kind ? strdup(resp->folding_ranges[i].kind) : NULL;
        cands[i].start_line = resp->folding_ranges[i].start_line;
        cands[i].end_line = resp->folding_ranges[i].end_line;
    }
    tab->lsp_folds = arr;
    tab->lsp_fold_count = resp->folding_range_count;
    wsap_editor_view_set_fold_candidates(tab->editor, cands, tab->lsp_fold_count);
    free(cands);
}

static wsap_editor_view *find_doc_highlight_requester(wsap_ide *ide,
                                                       uint64_t client_id,
                                                       int64_t req_id)
{
    if (!ide || !ide->pane_root || client_id == 0u || req_id <= 0) return NULL;
    wsap_pane *panes[32];
    size_t pcount = 0u;
    collect_panes(ide->pane_root, panes, 32u, &pcount);
    for (size_t pi = 0u; pi < pcount; pi++) {
        for (size_t ti = 0u; ti < panes[pi]->tab_count; ti++) {
            wsap_tab *tab = panes[pi]->tabs[ti];
            wsap_editor_view *ev = tab ? tab->editor : NULL;
            if (ev && ev->doc_highlight_req_id == req_id &&
                ev->doc_highlight_client_id == client_id) {
                return ev;
            }
        }
    }
    return NULL;
}

static void lsp_doc_highlight_cb(const wsap_lsp_response *resp, void *ud)
{
    wsap_ide *ide = ud;
    if (!resp) return;
    uint64_t client_id = resp->session_id;
    wsap_editor_view *ev = find_doc_highlight_requester(ide, client_id, resp->id);
    if (!ev || !ev->doc) return;
    uint64_t rev = editor_document_revision(ev->doc);
    const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
    wsap_lsp_client *current = lsp_client_for_editor(ide, ev);
    bool current_ok = ev == wsap_ide_active_editor(ide) &&
                      wsap_lsp_client_session_id(current) == client_id &&
                      ev->doc_highlight_req_rev == rev &&
                      pc && pc->anchor == pc->head &&
                      pc->head == ev->doc_highlight_req_off;
    if (!current_ok) {
        wsap_editor_view_clear_doc_highlights(ev);
        return;
    }
    ev->doc_highlight_req_id = 0;
    if (resp->has_error || resp->highlight_count == 0u) {
        wsap_editor_view_set_doc_highlights(ev, NULL, 0u, rev);
        return;
    }
    const struct editor_text *txt = editor_document_text(ev->doc);
    struct wsap_doc_highlight *hl = calloc(resp->highlight_count, sizeof(*hl));
    if (!hl) return;
    size_t n = 0u;
    for (size_t i = 0u; i < resp->highlight_count; i++) {
        const wsap_lsp_document_highlight_info *src = &resp->highlights[i];
        uint64_t start = lsp_pos_to_offset(txt, src->range.start);
        uint64_t end = lsp_pos_to_offset(txt, src->range.end);
        if (end <= start) continue;
        int kind = (src->kind >= 1 && src->kind <= 3) ? src->kind : 1;
        hl[n++] = (struct wsap_doc_highlight){
            .start = start,
            .end = end,
            .kind = (uint8_t)kind,
        };
    }
    wsap_editor_view_set_doc_highlights(ev, hl, n, rev);
    free(hl);
}

static void poll_lsp_doc_highlight(wsap_ide *ide, uint64_t now_ms)
{
    if (!ide || now_ms == 0u) return;
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    if (!ev || !ev->doc) return;
    const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
    bool collapsed = pc && pc->anchor == pc->head;
    wsap_lsp_client *client = ide->settings.lsp_enabled
        ? lsp_client_for_editor(ide, ev) : NULL;
    uint64_t client_id = wsap_lsp_client_session_id(client);
    const char *path = editor_document_path(ev->doc);
    if (!collapsed || !client || !wsap_lsp_is_alive(client) ||
        !wsap_lsp_supports_document_highlight(client) || !path || !path[0]) {
        if (ev->doc_highlights || ev->doc_highlight_req_id != 0 ||
            ev->doc_highlight_client_id != 0u || ev->doc_highlight_seen_valid ||
            ev->doc_highlight_due_valid) {
            wsap_editor_view_clear_doc_highlights(ev);
        }
        return;
    }
    uint64_t off = pc->head;
    uint64_t rev = editor_document_revision(ev->doc);
    if (!ev->doc_highlight_seen_valid || ev->doc_highlight_seen_off != off ||
        ev->doc_highlight_seen_rev != rev ||
        ev->doc_highlight_client_id != client_id) {
        if (ev->doc_highlights || ev->doc_highlight_req_id != 0 ||
            ev->doc_highlight_client_id != 0u || ev->doc_highlight_seen_valid ||
            ev->doc_highlight_due_valid) {
            wsap_editor_view_clear_doc_highlights(ev);
        }
        ev->doc_highlight_seen_valid = true;
        ev->doc_highlight_seen_off = off;
        ev->doc_highlight_seen_rev = rev;
        ev->doc_highlight_client_id = client_id;
        ev->doc_highlight_due_valid = true;
        ev->doc_highlight_due_ms = now_ms + 60u;
        return;
    }
    if (!ev->doc_highlight_due_valid || now_ms < ev->doc_highlight_due_ms) return;
    ev->doc_highlight_due_valid = false;
    wsap_lsp_position pos = { 0 };
    if (!lsp_pos_from_offset(editor_document_text(ev->doc), off, &pos)) return;
    char *uri = wsap_lsp_path_to_uri(path);
    if (!uri) return;
    int64_t req_id = wsap_lsp_document_highlight(client, uri, pos, lsp_doc_highlight_cb, ide);
    free(uri);
    if (req_id > 0) {
        ev->doc_highlight_req_id = req_id;
        ev->doc_highlight_req_rev = rev;
        ev->doc_highlight_req_off = off;
    }
}

static void poll_lsp_doc_features(wsap_ide *ide, uint64_t now_ms)
{
    if (!ide || now_ms == 0u) return;
    poll_lsp_doc_highlight(ide, now_ms);
    if (!ide->settings.lsp_enabled) return;
    if (ide->inlay_req_due_ms > 0u && now_ms >= ide->inlay_req_due_ms) {
        ide->inlay_req_due_ms = 0u;
        wsap_tab *tab = ide->inlay_req_tab;
        wsap_pane *pane = NULL;
        size_t idx = 0u;
        if (tab && find_tab_in_panes(ide, tab, &pane, &idx) &&
            tab->editor && tab->editor->doc) {
            if (!ide->settings.inlay_hints) {
                wsap_inlay_hints_clear(&tab->editor->inlay_hints);
                wui_tk_widget_invalidate_flags(&tab->editor->widget,
                                               WUI_TK_WIDGET_INVALIDATE_PAINT);
            } else {
                wsap_lsp_client *client = lsp_client_for_editor(ide, tab->editor);
                bool is_aux = false;
                wsap_lsp_pool_slot *s = lsp_slot_owning_client(ide, client, &is_aux);
                bool no_inlay = s ? (is_aux ? s->aux_no_inlay : s->no_inlay) : false;
                const char *path = editor_document_path(tab->editor->doc);
                if (client && !no_inlay && path) {
                    uint32_t total = editor_text_line_count(editor_document_text(tab->editor->doc));
                    if (total > 0u) {
                        uint32_t start = tab->editor->scroll_y_lines > 0
                            ? (uint32_t)tab->editor->scroll_y_lines : 0u;
                        if (start >= total) start = total - 1u;
                        uint32_t page = wsap_editor_view_page_lines(tab->editor);
                        if (page < 40u) page = 40u;
                        uint32_t end = start + page + 40u;
                        if (end >= total) end = total - 1u;
                        char *uri = wsap_lsp_path_to_uri(path);
                        if (uri) {
                            ide->inlay_req_rev = editor_document_revision(tab->editor->doc);
                            wsap_lsp_range r = {
                                .start = { start, 0u },
                                .end = { end, 0u },
                            };
                            (void)wsap_lsp_inlay_hint(client, uri, r, lsp_inlay_hint_cb, ide);
                            free(uri);
                        }
                    }
                }
            }
        }
    }
    if (ide->fold_req_due_ms > 0u && now_ms >= ide->fold_req_due_ms) {
        ide->fold_req_due_ms = 0u;
        wsap_tab *tab = ide->fold_req_tab;
        wsap_pane *pane = NULL;
        size_t idx = 0u;
        if (tab && find_tab_in_panes(ide, tab, &pane, &idx) &&
            tab->editor && tab->editor->doc) {
            wsap_lsp_client *client = lsp_client_for_editor(ide, tab->editor);
            bool is_aux = false;
            wsap_lsp_pool_slot *s = lsp_slot_owning_client(ide, client, &is_aux);
            bool no_fold = s ? (is_aux ? s->aux_no_folding : s->no_folding) : false;
            const char *path = editor_document_path(tab->editor->doc);
            if (client && !no_fold && path) {
                char *uri = wsap_lsp_path_to_uri(path);
                if (uri) {
                    ide->fold_req_rev = editor_document_revision(tab->editor->doc);
                    (void)wsap_lsp_folding_range(client, uri, lsp_folding_range_cb, ide);
                    free(uri);
                }
            }
        }
    }
}

static bool poll_watcher(wsap_ide *ide, wsap_pane **panes, size_t pcount, uint64_t now_ms)
{
    bool changed = false;
    bool structural = false;
    struct wsap_watch_event evs[64];
    size_t n = wsap_watcher_poll(ide->watcher, evs, 64u);
    ide->watch_more = n == 64u;
    for (size_t i = 0; i < n; i++) {
        const struct wsap_watch_event *ev = &evs[i];
        if (ev->kind & (WSAP_WATCH_CREATED | WSAP_WATCH_DELETED |
                        WSAP_WATCH_MOVED | WSAP_WATCH_RESCAN)) {
            structural = true;
        } else if (!structural && (ev->kind & WSAP_WATCH_MODIFIED) && ide->sym_index) {
            wsap_symbol_index_invalidate_path(ide->sym_index, ev->path);
        }
    }
    if (structural) {
        wsap_modals_invalidate_file_cache(ide);
        if (ide->sym_index) wsap_symbol_index_invalidate_files(ide->sym_index);
        ide->watch_refresh_pending = true;
        ide->watch_refresh_git = true;
        ide->watch_refresh_due_ms = now_ms ? now_ms + 250u : 0;
    }

    /* Check each open file once per batch. This covers replacement by rename,
     * hard links, and coalesced events that carry only a directory path.
     * The idle check also covers standalone tabs and unavailable watches. */
    uint64_t clock_ms = wsap_mono_now_ns() / 1000000u;
    if (n || clock_ms >= ide->watch_check_due_ms) {
        ide->watch_check_due_ms = clock_ms + 750u;
        for (size_t pi = 0; pi < pcount; pi++) {
            for (size_t ti = 0; ti < panes[pi]->tab_count; ti++) {
                wsap_tab *tab = panes[pi]->tabs[ti];
                if (!tab || tab->kind != WSAP_ITEM_EDITOR || !tab->editor || !tab->editor->doc)
                    continue;
                if (!editor_document_disk_changed(tab->editor->doc)) {
                    tab->disk_conflict = false;
                    continue;
                }
                if (!tab_is_dirty(tab) && reload_external_tab(ide, tab)) {
                    changed = true;
                } else if (warn_external_change(ide, tab)) {
                    changed = true;
                }
            }
        }
    }
    if ((ide->watch_refresh_pending || ide->watch_refresh_git) &&
        (!now_ms || now_ms >= ide->watch_refresh_due_ms)) {
        if (ide->watch_refresh_pending) {
            ide->watch_refresh_pending = false;
            if (ide->project) (void)wsap_project_refresh(ide->project);
            int files = wsap_ide_dock_of_panel(ide, WSAP_PANEL_FILES);
            if (files >= 0 && wsap_dock_is_open(ide, files) &&
                ide->dock_active_panel[files] == WSAP_PANEL_FILES)
                wsap_panels_rebuild_slot(ide, files);
        }
        if (ide->watch_refresh_git) {
            ide->watch_refresh_git = false;
            wsap_ide_refresh_git_for_active(ide);
            int git = wsap_ide_dock_of_panel(ide, WSAP_PANEL_GIT);
            if (git >= 0 && wsap_dock_is_open(ide, git) &&
                ide->dock_active_panel[git] == WSAP_PANEL_GIT)
                wsap_panels_rebuild_slot(ide, git);
        }
        changed = true;
    }
    return changed;
}

static bool ensure_session_parent_dirs(const char *path)
{
    char *copy = strdup(path);
    if (!copy) return false;
    for (char *p = copy + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(copy, 0755) != 0 && errno != EEXIST) {
                free(copy);
                return false;
            }
            *p = '/';
        }
    }
    free(copy);
    return true;
}

bool wsap_ide_session_env_disabled(void)
{
    const char *env = getenv("WSAP_NO_SESSION");
    return env && (strcmp(env, "1") == 0 ||
                   strcasecmp(env, "true") == 0 ||
                   strcasecmp(env, "on") == 0);
}

bool wsap_ide_has_saved_session(void)
{
    char *path = wsap_settings_session_path();
    if (!path) return false;
    struct stat st;
    bool exists = (stat(path, &st) == 0 && S_ISREG(st.st_mode));
    free(path);
    return exists;
}

void wsap_ide_mark_session_dirty(wsap_ide *ide)
{
    if (!ide || ide->headless || ide->session_disabled || ide->session_save_disabled) {
        return;
    }
    ide->session_dirty = true;
    if (ide->window) {
        ide->session_save_due_ms = wui_tk_yasl_window_frame_time_ms(ide->window) + 500u;
    }
}

static yyjson_mut_val *serialize_pane_node(yyjson_mut_doc *mdoc, const wsap_ide *ide,
                                           const wsap_pane_node *node)
{
    if (!node) return NULL;
    yyjson_mut_val *obj = yyjson_mut_obj(mdoc);
    if (!node->pane) {
        const char *dir = node->dir == WSAP_SPLIT_HORIZONTAL ? "horizontal"
                        : node->dir == WSAP_SPLIT_VERTICAL ? "vertical" : "none";
        yyjson_mut_obj_add_strcpy(mdoc, obj, "dir", dir);
        yyjson_mut_obj_add_real(mdoc, obj, "ratio", (double)node->ratio);
        yyjson_mut_val *f = serialize_pane_node(mdoc, ide, node->first);
        yyjson_mut_val *s = serialize_pane_node(mdoc, ide, node->second);
        if (f) yyjson_mut_obj_add_val(mdoc, obj, "first", f);
        if (s) yyjson_mut_obj_add_val(mdoc, obj, "second", s);
        return obj;
    }
    const wsap_pane *p = node->pane;
    yyjson_mut_obj_add_strcpy(mdoc, obj, "dir", "none");
    yyjson_mut_obj_add_bool(mdoc, obj, "active_pane", p == ide->active_pane);
    yyjson_mut_val *tabs = yyjson_mut_arr(mdoc);
    size_t saved_active = 0u;
    size_t saved_count = 0u;
    for (size_t i = 0u; i < p->tab_count; i++) {
        const wsap_tab *t = p->tabs[i];
        if (!t) continue;
        if (t->kind == WSAP_ITEM_TERMINAL) continue;
        if (t->kind == WSAP_ITEM_DIFF && (!t->path || !t->path[0])) continue;
        if (t->kind == WSAP_ITEM_EDITOR && (!t->path || !t->path[0])) continue;
        if (i == p->active_index) saved_active = saved_count;
        yyjson_mut_val *to = yyjson_mut_obj(mdoc);
        yyjson_mut_obj_add_uint(mdoc, to, "kind", (uint64_t)t->kind);
        if (t->path && t->path[0]) {
            yyjson_mut_obj_add_strcpy(mdoc, to, "path", t->path);
        }
        if (t->title && t->title[0]) {
            yyjson_mut_obj_add_strcpy(mdoc, to, "title", t->title);
        }
        yyjson_mut_obj_add_bool(mdoc, to, "pinned", t->pinned);
        if (t->editor) {
            const struct wsap_cursor *pc = wsap_cursors_primary_const(&t->editor->cursors);
            yyjson_mut_obj_add_uint(mdoc, to, "caret", pc ? pc->head : 0u);
            yyjson_mut_obj_add_uint(mdoc, to, "anchor", pc ? pc->anchor : 0u);
            yyjson_mut_obj_add_sint(mdoc, to, "scroll_y_lines", t->editor->scroll_y_lines);
            yyjson_mut_obj_add_sint(mdoc, to, "scroll_y_subrow", t->editor->scroll_y_subrow);
            /* Restore the same viewport even if the new window starts on another display. */
            yyjson_mut_obj_add_real(mdoc, to, "scroll_y_fraction",
                (double)t->editor->scroll_y_px / wui_tk_max_i32(1, t->editor->line_h));
            yyjson_mut_obj_add_real(mdoc, to, "scroll_x",
                t->editor->scroll_x_px / (double)wui_tk_widget_scale(&t->editor->widget));
        }
        yyjson_mut_arr_append(tabs, to);
        saved_count++;
    }
    yyjson_mut_obj_add_uint(mdoc, obj, "active_index", saved_active);
    yyjson_mut_obj_add_val(mdoc, obj, "tabs", tabs);
    return obj;
}

static yyjson_mut_val *serialize_dock_panels(yyjson_mut_doc *doc, const wsap_ide *ide, int slot)
{
    yyjson_mut_val *items = yyjson_mut_arr(doc);
    for (size_t i = 0; i < ide->dock_panel_count[slot]; ++i)
        yyjson_mut_arr_add_uint(doc, items, ide->dock_panels[slot][i]);
    return items;
}

bool wsap_ide_save_session(wsap_ide *ide)
{
    if (!ide || ide->headless || ide->session_disabled || ide->session_save_disabled) {
        return false;
    }
    char *path = wsap_settings_session_path();
    if (!path || !ensure_session_parent_dirs(path)) {
        free(path);
        return false;
    }
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc) {
        free(path);
        return false;
    }
    yyjson_mut_val *root = yyjson_mut_obj(mdoc);
    yyjson_mut_doc_set_root(mdoc, root);

    yyjson_mut_val *roots = yyjson_mut_arr(mdoc);
    size_t rc = ide->project ? wsap_project_root_count(ide->project) : 0u;
    for (size_t i = 0u; i < rc; i++) {
        const char *rp = wsap_project_root_path(ide->project, i);
        if (rp && rp[0]) yyjson_mut_arr_add_strcpy(mdoc, roots, rp);
    }
    yyjson_mut_obj_add_val(mdoc, root, "roots", roots);

    yyjson_mut_val *docks = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_bool(mdoc, docks, "left_open", ide->settings.left_dock_open);
    yyjson_mut_obj_add_bool(mdoc, docks, "right_open", ide->settings.right_dock_open);
    yyjson_mut_obj_add_bool(mdoc, docks, "bottom_open", ide->settings.bottom_dock_open);
    yyjson_mut_obj_add_real(mdoc, docks, "left_width", (double)ide->settings.left_dock_width);
    yyjson_mut_obj_add_real(mdoc, docks, "right_width", (double)ide->settings.right_dock_width);
    yyjson_mut_obj_add_real(mdoc, docks, "bottom_height", (double)ide->settings.bottom_dock_height);
    yyjson_mut_obj_add_bool(mdoc, docks, "top_open", ide->top_dock_open);
    yyjson_mut_obj_add_real(mdoc, docks, "top_height", ide->top_dock_height);
    yyjson_mut_val *panels = yyjson_mut_arr(mdoc);
    yyjson_mut_val *active = yyjson_mut_arr(mdoc);
    for (int d = 0; d < WSAP_DOCK_COUNT; d++) {
        yyjson_mut_arr_append(panels, serialize_dock_panels(mdoc, ide, d));
        yyjson_mut_arr_add_uint(mdoc, active, (uint64_t)ide->dock_active_panel[d]);
    }
    yyjson_mut_obj_add_val(mdoc, docks, "panels", panels);
    yyjson_mut_obj_add_val(mdoc, docks, "active_panel", active);
    yyjson_mut_val *floating = yyjson_mut_arr(mdoc);
    for (int d = WSAP_DOCK_COUNT; d < WSAP_DOCK_CAP; ++d) {
        if (!ide->dock_panel_count[d]) continue;
        const wsap_floating_dock *f = &ide->floating[d - WSAP_DOCK_COUNT];
        yyjson_mut_val *group = yyjson_mut_arr_add_obj(mdoc, floating);
        yyjson_mut_obj_add_val(mdoc, group, "panels", serialize_dock_panels(mdoc, ide, d));
        yyjson_mut_obj_add_uint(mdoc, group, "active_panel", ide->dock_active_panel[d]);
        yyjson_mut_obj_add_int(mdoc, group, "home", f->home);
        yyjson_mut_obj_add_uint(mdoc, group, "home_index", f->home_index);
        yyjson_mut_obj_add_int(mdoc, group, "width", f->size.x);
        yyjson_mut_obj_add_int(mdoc, group, "height", f->size.y);
        if (f->has_position) {
            yyjson_mut_obj_add_int(mdoc, group, "x", f->position.x);
            yyjson_mut_obj_add_int(mdoc, group, "y", f->position.y);
        }
    }
    yyjson_mut_obj_add_val(mdoc, docks, "floating", floating);
    yyjson_mut_obj_add_val(mdoc, root, "docks", docks);

    yyjson_mut_val *pt = serialize_pane_node(mdoc, ide, ide->pane_root);
    if (pt) yyjson_mut_obj_add_val(mdoc, root, "pane_tree", pt);

    size_t out_len = 0u;
    char *json = yyjson_mut_write(mdoc, YYJSON_WRITE_PRETTY_TWO_SPACES, &out_len);
    yyjson_mut_doc_free(mdoc);
    if (!json) {
        free(path);
        return false;
    }

    size_t plen = strlen(path);
    char *tmp = malloc(plen + 8u);
    if (!tmp) {
        free(json);
        free(path);
        return false;
    }
    snprintf(tmp, plen + 8u, "%s.tmp", path);
    FILE *fp = fopen(tmp, "wb");
    if (!fp) {
        free(tmp);
        free(json);
        free(path);
        return false;
    }
    bool ok = (fwrite(json, 1u, out_len, fp) == out_len);
    if (fflush(fp) != 0) ok = false;
    if (fclose(fp) != 0) ok = false;
    free(json);
    if (!ok || rename(tmp, path) != 0) {
        remove(tmp);
        free(tmp);
        free(path);
        return false;
    }
    free(tmp);
    free(path);
    ide->session_dirty = false;
    ide->session_save_due_ms = 0u;
    return true;
}

static wsap_pane_node *restore_pane_node(wsap_ide *ide, yyjson_val *obj,
                                         wsap_pane_node *parent,
                                         wsap_pane **out_active_pane,
                                         size_t *out_restored_tabs)
{
    if (!obj || !yyjson_is_obj(obj)) return NULL;
    yyjson_val *dir_v = yyjson_obj_get(obj, "dir");
    const char *dir_s = (dir_v && yyjson_is_str(dir_v)) ? yyjson_get_str(dir_v) : "none";
    wsap_pane_node *node = calloc(1u, sizeof(*node));
    if (!node) return NULL;
    node->parent = parent;
    if (strcmp(dir_s, "horizontal") == 0 || strcmp(dir_s, "vertical") == 0) {
        node->dir = strcmp(dir_s, "horizontal") == 0 ? WSAP_SPLIT_HORIZONTAL : WSAP_SPLIT_VERTICAL;
        yyjson_val *rv = yyjson_obj_get(obj, "ratio");
        float ratio = (rv && yyjson_is_num(rv)) ? (float)yyjson_get_num(rv) : 0.5f;
        if (ratio < 0.15f) ratio = 0.15f;
        if (ratio > 0.85f) ratio = 0.85f;
        node->ratio = ratio;
        node->first = restore_pane_node(ide, yyjson_obj_get(obj, "first"),
                                        node, out_active_pane, out_restored_tabs);
        node->second = restore_pane_node(ide, yyjson_obj_get(obj, "second"),
                                         node, out_active_pane, out_restored_tabs);
        if (!node->first && !node->second) {
            free(node);
            return NULL;
        }
        if (!node->first) {
            wsap_pane_node *only = node->second;
            only->parent = parent;
            free(node);
            return only;
        }
        if (!node->second) {
            wsap_pane_node *only = node->first;
            only->parent = parent;
            free(node);
            return only;
        }
        return node;
    }

    wsap_pane *pane = pane_create();
    if (!pane) {
        free(node);
        return NULL;
    }
    node->pane = pane;
    wsap_pane *prev_active = ide->active_pane;
    ide->active_pane = pane;

    yyjson_val *tabs = yyjson_obj_get(obj, "tabs");
    size_t target_active = 0u, selected = 0u;
    yyjson_val *ai = yyjson_obj_get(obj, "active_index");
    if (ai && yyjson_is_int(ai) && yyjson_get_sint(ai) >= 0) {
        target_active = (size_t)yyjson_get_sint(ai);
    }
    if (tabs && yyjson_is_arr(tabs)) {
        size_t idx = 0u, max = 0u;
        yyjson_val *tv = NULL;
        yyjson_arr_foreach(tabs, idx, max, tv) {
            if (!yyjson_is_obj(tv)) continue;
            yyjson_val *kv = yyjson_obj_get(tv, "kind");
            if (!kv || !yyjson_is_int(kv)) continue;
            int kind_i = (int)yyjson_get_sint(kv);
            if (kind_i < WSAP_ITEM_EDITOR || kind_i > WSAP_ITEM_DIAGNOSTICS) continue;
            wsap_item_kind kind = (wsap_item_kind)kind_i;
            yyjson_val *pv = yyjson_obj_get(tv, "path");
            const char *path = (pv && yyjson_is_str(pv)) ? yyjson_get_str(pv) : NULL;
            yyjson_val *tlv = yyjson_obj_get(tv, "title");
            const char *title = (tlv && yyjson_is_str(tlv)) ? yyjson_get_str(tlv) : NULL;
            wsap_tab *opened = NULL;
            if (kind == WSAP_ITEM_EDITOR || kind == WSAP_ITEM_IMAGE || kind == WSAP_ITEM_NOTEBOOK) {
                struct stat st;
                if (!path || !path[0] || stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
                    continue;
                }
                opened = wsap_ide_open_file(ide, path, 0u, 0u);
            } else if (kind != WSAP_ITEM_TERMINAL) {
                if (path && path[0]) {
                    struct stat st;
                    if (stat(path, &st) != 0) continue;
                }
                opened = wsap_ide_open_special_tab(ide, kind, title ? title : "View", path);
            }
            if (!opened) continue;
            yyjson_val *pin = yyjson_obj_get(tv, "pinned");
            if (pin && yyjson_is_bool(pin)) opened->pinned = yyjson_get_bool(pin);
            if (opened->editor && opened->editor->doc) {
                uint64_t max_len = editor_text_length(editor_document_text(opened->editor->doc));
                yyjson_val *cv = yyjson_obj_get(tv, "caret");
                yyjson_val *av = yyjson_obj_get(tv, "anchor");
                uint64_t caret = (cv && yyjson_is_uint(cv)) ? yyjson_get_uint(cv) : 0u;
                uint64_t anchor = (av && yyjson_is_uint(av)) ? yyjson_get_uint(av) : caret;
                if (caret > max_len) caret = max_len;
                if (anchor > max_len) anchor = max_len;
                wsap_cursors_set(&opened->editor->cursors, anchor, caret);
                wsap_editor_view_normalize_carets(opened->editor);
                yyjson_val *sy = yyjson_obj_get(tv, "scroll_y_lines");
                yyjson_val *sr = yyjson_obj_get(tv, "scroll_y_subrow");
                yyjson_val *frac = yyjson_obj_get(tv, "scroll_y_fraction");
                yyjson_val *sx = yyjson_obj_get(tv, "scroll_x");
                if (sy && yyjson_is_int(sy) && yyjson_get_sint(sy) >= 0) {
                    opened->editor->scroll_y_lines = wui_tk_sat_i32(yyjson_get_sint(sy));
                }
                if (sr && yyjson_is_int(sr) && yyjson_get_sint(sr) >= 0) {
                    opened->editor->scroll_y_subrow = wui_tk_sat_i32(yyjson_get_sint(sr));
                }
                double part = yyjson_is_num(frac) ? yyjson_get_num(frac) : 0.0;
                int lh = opened->editor->line_h;
                if (isfinite(part) && part > 0.0 && part < 1.0 && lh > 0) {
                    opened->editor->scroll_y_px = wui_tk_min_i32(lh - 1, (int)(part * lh + 0.5));
                }
                double sx_val = yyjson_is_num(sx) ? yyjson_get_num(sx) : -1.0;
                if (isfinite(sx_val) && sx_val >= 0.0 && sx_val <= (double)INT32_MAX) {
                    opened->editor->scroll_x_px = wui_tk_snap_px(
                        wui_tk_widget_scale(&opened->editor->widget), (float)sx_val);
                } else {
                    yyjson_val *px = yyjson_obj_get(tv, "scroll_x_px");
                    if (yyjson_is_int(px) && yyjson_get_sint(px) >= 0) {
                        opened->editor->scroll_x_px = wui_tk_sat_i32(yyjson_get_sint(px));
                    }
                }
            }
            if (idx <= target_active) selected = pane->active_index;
            if (out_restored_tabs) (*out_restored_tabs)++;
        }
    }
    pane->active_index = selected;
    yyjson_val *ap = yyjson_obj_get(obj, "active_pane");
    if (ap && yyjson_is_bool(ap) && yyjson_get_bool(ap) && out_active_pane) {
        *out_active_pane = pane;
    }
    ide->active_pane = prev_active;
    return node;
}

static wsap_pane *first_leaf_pane(wsap_pane_node *node);

void wsap_ide_reset_dock_layout(wsap_ide *ide)
{
    if (!ide) return;
    /* Use the regular transfer path so each live tool detaches from its
     * previous widget tree before returning to its original edge. */
    for (int id = 0; id < WSAP_PANEL_COUNT; ++id) {
        wsap_dock_panel_id panel = (wsap_dock_panel_id)id;
        int home = default_dock[id];
        if (wsap_ide_dock_of_panel(ide, panel) != home)
            wsap_ide_move_dock_panel(ide, panel, home, ide->dock_panel_count[home]);
    }
    init_dock_layout(ide);
    ide->zoomed = false;
    ide->settings.left_dock_open = true;
    ide->settings.right_dock_open = false;
    ide->settings.bottom_dock_open = false;
    ide->settings.left_dock_width = 280;
    ide->settings.right_dock_width = 300;
    ide->settings.bottom_dock_height = WSAP_BOTTOM_DOCK_DEFAULT_HEIGHT;
    for (int d = 0; d < WSAP_DOCK_COUNT; ++d)
        wui_tk_widget_set_hidden(dock_widget_for(ide, d), !wsap_dock_is_open(ide, d));
    wsap_ide_sync_dock_sizes(ide);
    wsap_panels_rebuild_all(ide);
    wsap_ide_service_floats(ide);
    wsap_ide_mark_session_dirty(ide);
}

static int session_int(yyjson_val *value, int min, int max, int fallback)
{
    if (!yyjson_is_int(value)) return fallback;
    if (yyjson_is_uint(value) && yyjson_get_uint(value) > INT32_MAX) return fallback;
    int64_t n = yyjson_get_sint(value);
    return n >= min && n <= max ? (int)n : fallback;
}

static void restore_dock_panels(wsap_ide *ide, int slot, yyjson_val *panels,
                                yyjson_val *active, bool seen[WSAP_PANEL_COUNT])
{
    if (!yyjson_is_arr(panels)) return;
    int selected = session_int(active, 0, WSAP_PANEL_COUNT - 1, -1);
    size_t idx, max;
    yyjson_val *item;
    yyjson_arr_foreach(panels, idx, max, item) {
        int id = session_int(item, 0, WSAP_PANEL_COUNT - 1, -1);
        if (id < 0 || seen[id]) continue;
        seen[id] = true;
        if (!ide->dock_panel_count[slot] || selected == id)
            ide->dock_active_panel[slot] = (wsap_dock_panel_id)id;
        ide->dock_panels[slot][ide->dock_panel_count[slot]++] = (wsap_dock_panel_id)id;
    }
}

static void restore_dock_layout(wsap_ide *ide, yyjson_val *docks)
{
    yyjson_val *panels = yyjson_obj_get(docks, "panels");
    yyjson_val *active = yyjson_obj_get(docks, "active_panel");
    /* Sessions written before top docking have just left, right and bottom. */
    if (!yyjson_is_arr(panels) || yyjson_arr_size(panels) < 3u) return;
    bool seen[WSAP_PANEL_COUNT] = {0};
    memset(ide->dock_panel_count, 0, sizeof(ide->dock_panel_count));
    for (int d = 0; d < WSAP_DOCK_COUNT; ++d)
        restore_dock_panels(ide, d, yyjson_arr_get(panels, d), yyjson_arr_get(active, d), seen);

    /* Persist group membership rather than runtime window IDs. Ignore empty
     * groups and duplicates, so every tool has exactly one live parent. */
    yyjson_val *floats = yyjson_obj_get(docks, "floating");
    size_t count = 0u;
    if (yyjson_is_arr(floats)) {
        size_t idx, max;
        yyjson_val *group;
        yyjson_arr_foreach(floats, idx, max, group) {
            if (count == WSAP_PANEL_COUNT) break;
            if (!yyjson_is_obj(group)) continue;
            int slot = WSAP_DOCK_COUNT + (int)count;
            restore_dock_panels(ide, slot, yyjson_obj_get(group, "panels"),
                                yyjson_obj_get(group, "active_panel"), seen);
            if (!ide->dock_panel_count[slot]) continue;
            wsap_floating_dock *f = &ide->floating[count++];
            f->home = session_int(yyjson_obj_get(group, "home"), 0, WSAP_DOCK_COUNT - 1, WSAP_DOCK_LEFT);
            f->home_index = (size_t)session_int(yyjson_obj_get(group, "home_index"), 0, WSAP_PANEL_COUNT, 0);
            f->size.x = session_int(yyjson_obj_get(group, "width"), 252, 16384, 480);
            f->size.y = session_int(yyjson_obj_get(group, "height"), 160, 16384, 360);
            /* Displays to the left or above the primary screen have negative coordinates. */
            f->position.x = session_int(yyjson_obj_get(group, "x"), -1048576, 1048576, INT32_MIN);
            f->position.y = session_int(yyjson_obj_get(group, "y"), -1048576, 1048576, INT32_MIN);
            f->has_position = f->position.x != INT32_MIN && f->position.y != INT32_MIN;
            if (!f->has_position) f->position = (wui_tk_vec2i){0};
        }
    }
    /* Fill in tools added after the session was written, or missing in a
     * partially saved layout. */
    for (int id = 0; id < WSAP_PANEL_COUNT; ++id) {
        if (seen[id]) continue;
        int d = default_dock[id];
        if (!ide->dock_panel_count[d]) ide->dock_active_panel[d] = (wsap_dock_panel_id)id;
        ide->dock_panels[d][ide->dock_panel_count[d]++] = (wsap_dock_panel_id)id;
    }
    for (int d = 0; d < WSAP_DOCK_COUNT; ++d) {
        if (ide->dock_panel_count[d]) sync_legacy_panel_enum(ide, ide->dock_active_panel[d]);
        else *dock_open_flag(ide, d) = false;
    }
    for (size_t i = 0; i < count; ++i)
        wsap_ide_restore_float(ide, WSAP_DOCK_COUNT + (int)i);
}

bool wsap_ide_restore_session(wsap_ide *ide)
{
    if (!ide || ide->session_disabled) return false;
    char *path = wsap_settings_session_path();
    if (!path) return false;
    size_t len = 0u;
    char *raw = read_file_all(path, &len);
    free(path);
    if (!raw) return false;
    yyjson_doc *doc = yyjson_read(raw, len, YYJSON_READ_ALLOW_COMMENTS | YYJSON_READ_ALLOW_TRAILING_COMMAS);
    free(raw);
    if (!doc) return false;
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (!yyjson_is_obj(root)) {
        yyjson_doc_free(doc);
        return false;
    }

    bool prev_save_disabled = ide->session_save_disabled;
    ide->session_save_disabled = true;

    yyjson_val *roots = yyjson_obj_get(root, "roots");
    if (roots && yyjson_is_arr(roots)) {
        size_t idx = 0u, max = 0u;
        yyjson_val *rv = NULL;
        yyjson_arr_foreach(roots, idx, max, rv) {
            if (yyjson_is_str(rv) && is_dir_path(yyjson_get_str(rv))) {
                wsap_ide_open_folder(ide, yyjson_get_str(rv));
            }
        }
    }

    yyjson_val *docks = yyjson_obj_get(root, "docks");
    if (docks && yyjson_is_obj(docks)) {
        yyjson_val *v = NULL;
        if ((v = yyjson_obj_get(docks, "left_open")) && yyjson_is_bool(v)) {
            ide->settings.left_dock_open = yyjson_get_bool(v);
        }
        if ((v = yyjson_obj_get(docks, "right_open")) && yyjson_is_bool(v)) {
            ide->settings.right_dock_open = yyjson_get_bool(v);
        }
        if ((v = yyjson_obj_get(docks, "bottom_open")) && yyjson_is_bool(v)) {
            ide->settings.bottom_dock_open = yyjson_get_bool(v);
        }
        if ((v = yyjson_obj_get(docks, "left_width")) && yyjson_is_num(v)) {
            float w = (float)yyjson_get_num(v);
            if (w >= 180.0f && w <= 620.0f) ide->settings.left_dock_width = w;
        }
        if ((v = yyjson_obj_get(docks, "right_width")) && yyjson_is_num(v)) {
            float w = (float)yyjson_get_num(v);
            if (w >= 180.0f && w <= 620.0f) ide->settings.right_dock_width = w;
        }
        if ((v = yyjson_obj_get(docks, "bottom_height")) && yyjson_is_num(v)) {
            float h = (float)yyjson_get_num(v);
            if (h >= WSAP_BOTTOM_DOCK_MIN_HEIGHT && h <= (float)INT32_MAX) {
                ide->settings.bottom_dock_height = h;
            }
        }
        if ((v = yyjson_obj_get(docks, "top_open")) && yyjson_is_bool(v))
            ide->top_dock_open = yyjson_get_bool(v);
        if ((v = yyjson_obj_get(docks, "top_height")) && yyjson_is_num(v)) {
            float h = (float)yyjson_get_num(v);
            if (h >= WSAP_BOTTOM_DOCK_MIN_HEIGHT && h <= (float)INT32_MAX)
                ide->top_dock_height = h;
        }
        restore_dock_layout(ide, docks);
        for (int d = 0; d < WSAP_DOCK_COUNT; d++) {
            wui_tk_widget *dw = dock_widget_for(ide, d);
            if (dw) wui_tk_widget_set_hidden(dw, !wsap_dock_is_open(ide, d));
        }
        wsap_ide_sync_dock_sizes(ide);
        wsap_panels_rebuild_all(ide);
    }

    size_t restored_tabs = 0u;
    yyjson_val *pt = yyjson_obj_get(root, "pane_tree");
    if (pt && yyjson_is_obj(pt)) {
        wsap_pane *saved_active_pane = NULL;
        wsap_pane_node *old_root = ide->pane_root;
        wsap_pane *old_active = ide->active_pane;
        wsap_pane_node *new_root = restore_pane_node(ide, pt, NULL, &saved_active_pane, &restored_tabs);
        if (new_root) {
            if (ide->panes_host) {
                wsap_pane *old_panes[32];
                size_t op = 0u;
                collect_panes(old_root, old_panes, 32u, &op);
                for (size_t pi = 0u; pi < op; pi++) {
                    for (size_t ti = 0u; ti < old_panes[pi]->tab_count; ti++) {
                        detach_tab_widget(old_panes[pi]->tabs[ti]);
                    }
                }
            }
            /* Clear cached tab/pane pointers that refer into old_root before freeing it. */
            ide->inlay_req_tab = NULL;
            ide->inlay_req_due_ms = 0u;
            ide->fold_req_tab = NULL;
            ide->fold_req_due_ms = 0u;
            fmt_save_clear_pending(ide);
            wsap_ide_cancel_save_as(ide);
            ide->overwrite_target = NULL;
            ide->pending_close_pane = NULL;
            ide->pending_close_tab = NULL;
            ide->dirty_prompt_active = false;
            ide->pane_root = new_root;
            ide->active_pane = saved_active_pane ? saved_active_pane : first_leaf_pane(new_root);
            pane_node_destroy(old_root);
        } else {
            ide->active_pane = old_active;
        }
    }

    yyjson_doc_free(doc);
    ide->session_save_disabled = prev_save_disabled;
    ide->session_dirty = false;
    ide->session_save_due_ms = 0u;
    wsap_ide_rebuild_panes(ide);
    wsap_ide_update_title(ide);
    wsap_ide_update_statusbar(ide);
    return restored_tabs > 0u;
}

static uint64_t mix_sig64(uint64_t h, uint64_t v)
{
    h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
    return h;
}

static uint64_t mix_term_view_sig(uint64_t h, const wsap_terminal_view *tv)
{
    if (!tv) return h;
    h = mix_sig64(h, (uint64_t)(uintptr_t)tv);
    h = mix_sig64(h, (uint64_t)(uint32_t)tv->widget.bounds.x |
                     ((uint64_t)(uint32_t)tv->widget.bounds.y << 32));
    h = mix_sig64(h, (uint64_t)(uint32_t)tv->widget.bounds.width |
                     ((uint64_t)(uint32_t)tv->widget.bounds.height << 32));
    h = mix_sig64(h, (uint64_t)tv->grid_slot |
                     ((uint64_t)(tv->grid_enabled ? 1u : 0u) << 32) |
                     ((uint64_t)(wui_tk_widget_is_hidden(&tv->widget) ? 2u : 0u) << 32));
    return h;
}

uint64_t wsap_ide_term_layout_sig(const wsap_ide *ide)
{
    if (!ide) return 0u;
    uint64_t h = 0x243f6a8885a308d3ULL;
    for (size_t i = 0u; i < ide->dock_term_count; i++) {
        const wsap_dock_terminal *dt = &ide->dock_terms[i];
        h = mix_term_view_sig(h, dt->view);
        h = mix_term_view_sig(h, dt->split_view);
    }
    wsap_pane *panes[32];
    size_t count = 0u;
    collect_panes(ide->pane_root, panes, 32u, &count);
    for (size_t pi = 0u; pi < count; pi++) {
        const wsap_tab *active = pane_active_tab(panes[pi]);
        if (active && active->term_view) {
            h = mix_term_view_sig(h, active->term_view);
        }
    }
    return h;
}

static bool term_view_needs_scene_inval(const wsap_terminal_view *tv,
                                        bool exit_changed)
{
    if (!tv || !tv->term) return false;
    if (exit_changed || !tv->grid_enabled || tv->grid_slot == WSAP_TERM_GRID_SLOT_NONE) {
        return true;
    }
    /* Grid-slot mode renders live cells and the focused cursor without
     * rebuilding the UI scene unless overlays or an unfocused cursor change. */
    if (tv->term->exited || tv->term->vi_mode ||
        tv->search_open || tv->search_closing || tv->search_match_count > 0u ||
        tv->hover_link_valid || !wsap_caret_active(&tv->caret, &tv->widget)) {
        return true;
    }
    return false;
}

bool wsap_ide_poll_terminals(wsap_ide *ide)
{
    if (!ide) return false;
    bool visible_changed = false;
    bool dock_exit_changed = false;
    int term_dock = wsap_ide_dock_of_panel(ide, WSAP_PANEL_TERMINAL);
    bool dock_visible = term_dock >= 0 && wsap_dock_is_open(ide, term_dock) &&
                        ide->dock_active_panel[term_dock] == WSAP_PANEL_TERMINAL;
    for (size_t i = 0u; i < ide->dock_term_count; i++) {
        wsap_dock_terminal *dt = &ide->dock_terms[i];
        bool is_vis = dock_visible && i == ide->dock_term_active;
        if (dt->term) {
            bool was_exited = dt->term->exited;
            if (wsap_term_poll_events(dt->term)) {
                bool exit_changed = !was_exited && dt->term->exited;
                if (dt->view && term_view_needs_scene_inval(dt->view, exit_changed)) {
                    wui_tk_widget_invalidate_flags(&dt->view->widget,
                                                   WUI_TK_WIDGET_INVALIDATE_PAINT);
                }
                if (exit_changed) {
                    dock_exit_changed = true;
                }
                if (is_vis) visible_changed = true;
            }
        }
        if (dt->split_term) {
            bool was_exited = dt->split_term->exited;
            if (wsap_term_poll_events(dt->split_term)) {
                bool exit_changed = !was_exited && dt->split_term->exited;
                if (dt->split_view && term_view_needs_scene_inval(dt->split_view, exit_changed)) {
                    wui_tk_widget_invalidate_flags(&dt->split_view->widget,
                                                   WUI_TK_WIDGET_INVALIDATE_PAINT);
                }
                if (exit_changed) {
                    dock_exit_changed = true;
                }
                if (is_vis) visible_changed = true;
            }
        }
    }
    if (dock_exit_changed && dock_visible) {
        wsap_panels_rebuild_slot(ide, term_dock);
        visible_changed = true;
    }
    if (visible_changed && wsap_is_float(term_dock)) {
        wui_tk_yasl_window_redraw(ide->floating[term_dock - WSAP_DOCK_COUNT].window);
    }
    wsap_pane *panes[32];
    size_t count = 0u;
    collect_panes(ide->pane_root, panes, 32u, &count);
    for (size_t pi = 0u; pi < count; pi++) {
        wsap_tab *active = pane_active_tab(panes[pi]);
        for (size_t ti = 0u; ti < panes[pi]->tab_count; ti++) {
            wsap_tab *t = panes[pi]->tabs[ti];
            if (t->term) {
                bool was_exited = t->term->exited;
                if (wsap_term_poll_events(t->term)) {
                    bool exit_changed = !was_exited && t->term->exited;
                    if (t->term_view && term_view_needs_scene_inval(t->term_view, exit_changed)) {
                        wui_tk_widget_invalidate_flags(&t->term_view->widget,
                                                       WUI_TK_WIDGET_INVALIDATE_PAINT);
                    }
                    if (t == active) visible_changed = true;
                }
            }
        }
    }
    return visible_changed;
}

static bool session_save_pending(const wsap_ide *ide)
{
    return !ide->headless && !ide->session_disabled && !ide->session_save_disabled &&
           ide->session_dirty;
}

bool wsap_ide_poll_io(wsap_ide *ide)
{
    if (!ide) return false;
    bool changed = wsap_ide_poll_terminals(ide);
    wsap_pane *panes[32];
    size_t count = 0u;
    collect_panes(ide->pane_root, panes, 32u, &count);
    if (wsap_ide_poll_blame(ide, panes, count)) changed = true;
    if (wsap_history_poll(ide, panes, count)) changed = true;
    if (ide->call_preview && wsap_call_preview_poll(ide, wsap_mono_now_ns() / 1000000u))
        changed = true;
    for (size_t i = 0u; i < WSAP_LSP_POOL_MAX; i++) {
        wsap_lsp_pool_slot *s = &ide->lsp_pool[i];
        if (s->primary) {
            int n = wsap_lsp_poll(s->primary);
            if (n > 0) changed = true;
            else if (n < 0) {
                wsap_lsp_destroy(s->primary);
                s->primary = NULL;
                s->initialized = false;
                if (!s->aux) {
                    lsp_pool_stop_slot(ide, i);
                    continue;
                }
                if (i == ide->lsp_pool_active) lsp_pool_sync_mirrors(ide);
            }
        }
        if (s->aux) {
            int n = wsap_lsp_poll(s->aux);
            if (n > 0) changed = true;
            else if (n < 0) {
                wsap_lsp_destroy(s->aux);
                s->aux = NULL;
                s->aux_initialized = false;
                if (!s->primary) {
                    lsp_pool_stop_slot(ide, i);
                    continue;
                }
                if (i == ide->lsp_pool_active) lsp_pool_sync_mirrors(ide);
            }
        }
    }
    if (ide->dap && wsap_dap_poll(ide->dap) > 0) changed = true;
    uint64_t now_ms = ide->window ? wui_tk_yasl_window_frame_time_ms(ide->window) : 0u;
    if (poll_watcher(ide, panes, count, now_ms)) changed = true;
    poll_lsp_doc_features(ide, now_ms);
    if (session_save_pending(ide) && now_ms > 0u && now_ms >= ide->session_save_due_ms) {
        (void)wsap_ide_save_session(ide);
    }
    if (ide->fmt_save_pending) {
        uint64_t fmt_now_ms = now_ms > 0u ? now_ms : fmt_save_now_ms(ide);
        if (fmt_now_ms > 0u && fmt_now_ms >= ide->fmt_save_deadline_ms) {
            wsap_tab *tab = ide->fmt_save_tab;
            bool from_save_all = ide->fmt_save_from_save_all && ide->save_all_active;
            bool notify_user = ide->fmt_save_notify_user;
            fmt_save_clear_pending(ide);
            wsap_pane *p = NULL;
            size_t idx = 0u;
            if (find_tab_in_panes(ide, tab, &p, &idx)) {
                bool ok = save_tab_write_now(ide, tab, notify_user || !from_save_all);
                if (from_save_all && ide->save_all_active) {
                    if (!ok) save_all_report(ide, false, false);
                    else (void)save_all_continue(ide);
                }
                changed = true;
            } else if (from_save_all && ide->save_all_active) {
                (void)save_all_continue(ide);
                changed = true;
            }
        }
    }
    if (ide->settings.autosave_ms > 0u && !ide->fmt_save_pending) {
        uint64_t save_ms = now_ms ? now_ms : fmt_save_now_ms(ide);
        if (ide->autosave_last_ms == 0u) {
            ide->autosave_last_ms = save_ms;
        } else if (save_ms - ide->autosave_last_ms >= (uint64_t)ide->settings.autosave_ms) {
            bool saved_any = false;
            for (size_t pi = 0u; pi < count; pi++) {
                for (size_t ti = 0u; ti < panes[pi]->tab_count; ti++) {
                    wsap_tab *t = panes[pi]->tabs[ti];
                    if (tab_is_dirty(t) && !t->disk_conflict && t->editor && !t->editor->read_only &&
                        editor_document_path(t->editor->doc)) {
                        if (save_tab_write_now(ide, t, false)) {
                            saved_any = true;
                        }
                    }
                }
            }
            ide->autosave_last_ms = save_ms;
            if (saved_any) changed = true;
        }
    }
    if (ide->icon_install_job) {
        bool done = false;
        bool ok = false;
        char msg[256] = { 0 };
        char theme_json[1024] = { 0 };
        if (wsap_icon_pack_install_poll(ide->icon_install_job, &done, &ok,
                                        msg, sizeof(msg),
                                        theme_json, sizeof(theme_json)) && done) {
            wsap_icon_pack_install_destroy(ide->icon_install_job);
            ide->icon_install_job = NULL;
            if (ok && theme_json[0]) {
                wsap_ide_set_icon_pack(ide, theme_json);
            } else {
                wsap_ide_show_toast(ide, msg[0] ? msg : "Icon pack install failed", NULL);
            }
            if (ide->modal_kind == WSAP_MODAL_ICON_PACKS) {
                wsap_modals_open(ide, WSAP_MODAL_ICON_PACKS);
            }
            changed = true;
        }
    }
    if (wsap_modals_poll_async(ide)) changed = true;
    return changed;
}

size_t wsap_ide_poll_fds(const wsap_ide *ide, int fds[WSAP_IDE_POLL_FD_MAX])
{
    int all[WSAP_IDE_POLL_FD_MAX];
    size_t n = 0u;
    for (size_t i = 0u; i < WSAP_LSP_POOL_MAX; i++) {
        all[n++] = wsap_lsp_poll_fd(ide->lsp_pool[i].primary);
        all[n++] = wsap_lsp_poll_fd(ide->lsp_pool[i].aux);
    }
    all[n++] = wsap_dap_poll_fd(ide->dap);
    all[n++] = wsap_watcher_fd(ide->watcher);
    size_t count = 0u;
    for (size_t i = 0u; i < n; i++) {
        if (all[i] >= 0) fds[count++] = all[i];
    }
    return count;
}

static bool lsp_needs_poll(const wsap_lsp_client *client)
{
    return client && (!wsap_lsp_is_alive(client) || wsap_lsp_has_queued_output(client));
}

uint32_t wsap_ide_poll_delay_ms(const wsap_ide *ide, uint64_t now_ms)
{
    if (now_ms == 0u || ide->icon_install_job || ide->watch_more || ide->blame_job ||
        ide->call_preview || wsap_history_pending(ide) || wsap_modals_theme_pending(ide) ||
        (ide->modal_kind == WSAP_MODAL_PROJECT_SYMBOLS && ide->sym_index) ||
        wsap_dap_has_queued_output(ide->dap)) {
        return WSAP_IDE_POLL_MS;
    }
    for (size_t i = 0u; i < WSAP_LSP_POOL_MAX; i++) {
        if (lsp_needs_poll(ide->lsp_pool[i].primary) || lsp_needs_poll(ide->lsp_pool[i].aux)) {
            return WSAP_IDE_POLL_MS;
        }
    }

    uint32_t delay = 1000u;
    for (size_t i = 0u; i < ide->dock_term_count; i++) {
        uint32_t main_ms = wsap_term_poll_delay_ms(ide->dock_terms[i].term);
        uint32_t split_ms = wsap_term_poll_delay_ms(ide->dock_terms[i].split_term);
        if (main_ms < delay) delay = main_ms;
        if (split_ms < delay) delay = split_ms;
    }
    wsap_pane *panes[32];
    size_t count = 0u;
    collect_panes(ide->pane_root, panes, 32u, &count);
    for (size_t pi = 0u; pi < count; pi++) {
        for (size_t ti = 0u; ti < panes[pi]->tab_count; ti++) {
            if (wsap_tab_blame_pending(panes[pi]->tabs[ti])) return WSAP_IDE_POLL_MS;
            uint32_t ms = wsap_term_poll_delay_ms(panes[pi]->tabs[ti]->term);
            if (ms < delay) delay = ms;
        }
    }

    const wsap_editor_view *ev = wsap_ide_active_editor(ide);
    const struct {
        bool pending;
        uint64_t due_ms;
    } deadlines[] = {
        { ide->settings.lsp_enabled && ide->inlay_req_due_ms > 0u, ide->inlay_req_due_ms },
        { ide->settings.lsp_enabled && ide->fold_req_due_ms > 0u, ide->fold_req_due_ms },
        { ide->watch_refresh_pending || ide->watch_refresh_git, ide->watch_refresh_due_ms },
        { session_save_pending(ide), ide->session_save_due_ms },
        { ide->fmt_save_pending, ide->fmt_save_deadline_ms },
        { ide->settings.autosave_ms > 0u,
          ide->autosave_last_ms + (uint64_t)ide->settings.autosave_ms },
        { ide->toast_until_ms > 0u, ide->toast_until_ms },
        { ev && ev->doc_highlight_due_valid, ev ? ev->doc_highlight_due_ms : 0u },
    };
    for (size_t i = 0u; i < sizeof(deadlines) / sizeof(deadlines[0]); i++) {
        if (!deadlines[i].pending) continue;
        /* Work that stays due after a poll is retried at the poll interval. */
        if (deadlines[i].due_ms <= now_ms) return WSAP_IDE_POLL_MS;
        uint64_t ms = deadlines[i].due_ms - now_ms;
        if (ms < delay) delay = (uint32_t)ms;
    }
    return delay;
}

void wsap_ide_on_paste(wsap_ide *ide, const char *utf8, size_t len)
{
    if (!ide || !utf8 || len == 0u) return;
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    if (ide->focus_part == WSAP_FOCUS_TERMINAL) {
        wsap_terminal_view_paste(wsap_ide_active_term_view(ide), utf8, len);
    } else if (ev && !ev->read_only) {
        wsap_editor_view_insert_text(ev, utf8, len);
    }
}

typedef struct pane_tab_ctx {
    wsap_ide *ide;
    size_t p_idx;
    size_t t_idx;
} pane_tab_ctx;

static bool rect_contains_pt(wui_tk_rect2i r, wui_tk_vec2i pt)
{
    return r.width > 0 && r.height > 0 &&
           pt.x >= r.x && pt.x < r.x + r.width &&
           pt.y >= r.y && pt.y < r.y + r.height;
}

static bool path_is_same_or_descendant(const char *parent, const char *candidate)
{
    if (!parent || !parent[0] || !candidate || !candidate[0]) return false;
    size_t plen = strlen(parent);
    while (plen > 1u && parent[plen - 1u] == '/') plen--;
    if (plen == 1u && parent[0] == '/') return candidate[0] == '/';
    return strncmp(candidate, parent, plen) == 0 &&
           (candidate[plen] == '\0' || candidate[plen] == '/');
}

static bool path_is_direct_parent(const char *dir, const char *path)
{
    if (!dir || !dir[0] || !path || !path[0]) return false;
    size_t dlen = strlen(dir);
    while (dlen > 1u && dir[dlen - 1u] == '/') dlen--;
    const char *slash = strrchr(path, '/');
    if (!slash) return false;
    size_t plen = (slash == path) ? 1u : (size_t)(slash - path);
    return plen == dlen && strncmp(dir, path, dlen) == 0;
}

static bool path_join_name(const char *dir, const char *name, char *out, size_t cap)
{
    if (!dir || !dir[0] || !name || !name[0] || !out || cap == 0u) return false;
    size_t dlen = strlen(dir);
    while (dlen > 1u && dir[dlen - 1u] == '/') dlen--;
    int n = (dlen == 1u && dir[0] == '/')
        ? snprintf(out, cap, "/%s", name)
        : snprintf(out, cap, "%.*s/%s", (int)dlen, dir, name);
    return n > 0 && (size_t)n < cap;
}

static wsap_pane *first_leaf_pane(wsap_pane_node *node)
{
    if (!node) return NULL;
    if (node->pane) return node->pane;
    wsap_pane *p = first_leaf_pane(node->first);
    return p ? p : first_leaf_pane(node->second);
}

/* A split is meaningful only if both sides have tabs. Prune bottom-up so
 * restored sessions with whole subtrees of missing files collapse in one pass. */
static wsap_pane_node *prune_empty_splits(wsap_ide *ide, wsap_pane_node *node)
{
    if (!node || node->pane) return node;
    node->first = prune_empty_splits(ide, node->first);
    node->second = prune_empty_splits(ide, node->second);
    wsap_pane_node *empty;
    if (node->first->pane && !node->first->pane->tab_count) {
        empty = node->first;
    } else if (node->second->pane && !node->second->pane->tab_count) {
        empty = node->second;
    } else {
        return node;
    }

    wsap_pane_node *keep = empty == node->first ? node->second : node->first;
    keep->parent = node->parent;
    if (ide->active_pane == empty->pane) ide->active_pane = first_leaf_pane(keep);
    if (ide->pending_close_pane == empty->pane) ide->pending_close_pane = NULL;
    pane_node_destroy(empty);
    free(node);
    return keep;
}

static wsap_pane *split_pane_for_zone(wsap_ide *ide, wsap_pane *target_pane,
                                      wsap_dnd_target_kind zone)
{
    if (!ide || !target_pane) return NULL;
    wsap_split_dir dir = WSAP_SPLIT_NONE;
    bool insert_before = false;
    switch (zone) {
    case WSAP_DND_TARGET_PANE_LEFT:   dir = WSAP_SPLIT_HORIZONTAL; insert_before = true;  break;
    case WSAP_DND_TARGET_PANE_RIGHT:  dir = WSAP_SPLIT_HORIZONTAL; insert_before = false; break;
    case WSAP_DND_TARGET_PANE_TOP:    dir = WSAP_SPLIT_VERTICAL;   insert_before = true;  break;
    case WSAP_DND_TARGET_PANE_BOTTOM: dir = WSAP_SPLIT_VERTICAL;   insert_before = false; break;
    default: return NULL;
    }
    wsap_pane_node *node = find_pane_node(ide->pane_root, target_pane);
    if (!node) return NULL;
    wsap_pane_node *a = calloc(1u, sizeof(*a));
    wsap_pane_node *b = calloc(1u, sizeof(*b));
    wsap_pane *np = pane_create();
    if (!a || !b || !np) {
        free(a);
        free(b);
        pane_destroy(np);
        return NULL;
    }
    a->parent = node;
    b->parent = node;
    if (insert_before) {
        a->pane = np;
        b->pane = node->pane;
    } else {
        a->pane = node->pane;
        b->pane = np;
    }
    node->pane = NULL;
    node->dir = dir;
    node->ratio = 0.5f;
    node->first = a;
    node->second = b;
    return np;
}

static wui_tk_widget *dock_term_strip_widget(const wsap_ide *ide)
{
    if (!ide || ide->dock_term_count == 0u) return NULL;
    int term_dock = wsap_ide_dock_of_panel(ide, WSAP_PANEL_TERMINAL);
    if (term_dock < 0 || ide->dock_active_panel[term_dock] != WSAP_PANEL_TERMINAL) {
        return NULL;
    }
    wui_tk_widget *body = wsap_dock_body_for(ide, term_dock);
    wui_tk_widget *hdr = body ? body->first_child : NULL;
    return hdr ? hdr->next_sibling : NULL;
}

static bool compute_bar_insert_slot(wui_tk_widget *bar, size_t item_count,
                                    wui_tk_vec2i pos, int32_t pad_x,
                                    size_t *out_idx, int32_t *out_x,
                                    int32_t *out_y, int32_t *out_h)
{
    if (!bar) return false;
    wui_tk_rect2i bb = wui_tk_widget_bounds(bar);
    size_t insert_idx = 0u;
    int32_t line_x = bb.x + pad_x;
    size_t ci = 0u;
    for (wui_tk_widget *ch = bar->first_child; ch && ci < item_count; ch = ch->next_sibling, ci++) {
        wui_tk_rect2i cb = wui_tk_widget_bounds(ch);
        if (pos.x >= cb.x + cb.width / 2) {
            insert_idx = ci + 1u;
            line_x = cb.x + cb.width + 1;
        } else {
            line_x = (ci == 0u) ? cb.x : cb.x - 1;
            break;
        }
    }
    *out_idx = insert_idx;
    *out_x = line_x;
    *out_y = bb.y + 4;
    *out_h = bb.height > 8 ? bb.height - 8 : bb.height;
    return true;
}

static bool is_split_zone(wsap_dnd_target_kind kind)
{
    return kind == WSAP_DND_TARGET_PANE_LEFT ||
           kind == WSAP_DND_TARGET_PANE_RIGHT ||
           kind == WSAP_DND_TARGET_PANE_TOP ||
           kind == WSAP_DND_TARGET_PANE_BOTTOM;
}

static bool ide_dnd_hit_test(void *ud, wui_tk_vec2i pos,
                             const wsap_dnd_payload *payload,
                             wsap_dnd_target *out_target)
{
    wsap_ide *ide = ud;
    if (!ide || !payload || !out_target || ide->modal_kind != WSAP_MODAL_NONE) {
        return false;
    }
    memset(out_target, 0, sizeof(*out_target));
    float dpr = wui_tk_widget_scale(ide->ui_root);

    if (payload->kind == WSAP_DND_DOCK_PANEL) {
        out_target->kind = WSAP_DND_TARGET_FLOAT;
        if (payload->suppress_snap || ide->zoomed || !ide->body) return true;
        wui_tk_rect2i br = wui_tk_widget_bounds(ide->body);
        wui_tk_rect2i cr = wui_tk_widget_bounds(ide->center_area);
        int edge = wui_tk_px(dpr, 36);
        int dst = -1;
        for (int d = 0; d < WSAP_DOCK_COUNT; d++) {
            if (rect_contains_pt(wsap_dnd_guide_rect(br, d, false, dpr), pos) ||
                rect_contains_pt(wsap_dnd_guide_rect(br, d, true, dpr), pos)) {
                dst = d;
                break;
            }
        }
        /* Dragging a tab over a tool window merges into its group. The
         * window being carried is transparent to its own docking targets. */
        for (int d = WSAP_DOCK_CAP - 1; d >= WSAP_DOCK_COUNT && dst < 0; --d) {
            if (!ide->dock_panel_count[d] ||
                (d == payload->src_dock && (payload->whole_group || ide->dock_panel_count[d] == 1)))
                continue;
            wui_tk_vec2i point;
            wui_tk_widget *body = wsap_dock_body_for(ide, d);
            if (!body || !wsap_dock_local_point(ide, d, pos, &point) ||
                !rect_contains_pt(wui_tk_widget_bounds(body), point)) continue;
            wui_tk_widget *hdr = body->first_child;
            if (hdr && rect_contains_pt(wui_tk_widget_bounds(hdr), point)) {
                compute_bar_insert_slot(hdr, ide->dock_panel_count[d], point, 6,
                                        &out_target->insert_idx, &out_target->line_x,
                                        &out_target->line_y, &out_target->line_h);
                wui_tk_vec2i line = wsap_dock_main_point(ide, hdr,
                    (wui_tk_vec2i){out_target->line_x, out_target->line_y});
                out_target->line_x = line.x;
                out_target->line_y = line.y;
            } else if (d != payload->src_dock) {
                out_target->insert_idx = ide->dock_panel_count[d];
            } else continue;
            out_target->kind = WSAP_DND_TARGET_DOCK_HEADER;
            out_target->dst_dock = d;
            return true;
        }
        if (dst < 0 && rect_contains_pt(br, pos)) {
            for (int d = 0; d < WSAP_DOCK_COUNT; d++) {
                wui_tk_widget *dw = dock_widget_for(ide, d);
                if (!dw || !wsap_dock_is_open(ide, d) ||
                    !rect_contains_pt(wui_tk_widget_bounds(dw), pos)) continue;
                wui_tk_widget *body = wsap_dock_body_for(ide, d);
                wui_tk_widget *hdr = body ? body->first_child : NULL;
                if (hdr && rect_contains_pt(wui_tk_widget_bounds(hdr), pos)) {
                    out_target->kind = WSAP_DND_TARGET_DOCK_HEADER;
                    out_target->dst_dock = d;
                    out_target->preview_rect = wui_tk_widget_bounds(hdr);
                    compute_bar_insert_slot(hdr, ide->dock_panel_count[d], pos, 6,
                                            &out_target->insert_idx, &out_target->line_x,
                                            &out_target->line_y, &out_target->line_h);
                    return true;
                }
                if (d != payload->src_dock) dst = d;
                break;
            }
            if (dst < 0 && pos.x < br.x + edge) dst = WSAP_DOCK_LEFT;
            if (dst < 0 && pos.x >= br.x + br.width - edge) dst = WSAP_DOCK_RIGHT;
            if (dst < 0 && rect_contains_pt(cr, pos)) {
                if (pos.y < cr.y + edge) dst = WSAP_DOCK_TOP;
                else if (pos.y >= cr.y + cr.height - edge) dst = WSAP_DOCK_BOTTOM;
            }
        }
        if (dst < 0) return true;
        out_target->kind = WSAP_DND_TARGET_DOCK_HEADER;
        out_target->dst_dock = dst;
        out_target->insert_idx = ide->dock_panel_count[dst];
        if (wsap_dock_is_open(ide, dst)) {
            out_target->preview_rect = wui_tk_widget_bounds(dock_widget_for(ide, dst));
        } else if (dst == WSAP_DOCK_LEFT || dst == WSAP_DOCK_RIGHT) {
            float width = dst == WSAP_DOCK_LEFT ? ide->settings.left_dock_width
                                                : ide->settings.right_dock_width;
            int w = wui_tk_snap_px(dpr, fminf(width, br.width / dpr));
            int x = dst == WSAP_DOCK_LEFT ? br.x : br.x + br.width - w;
            out_target->preview_rect = (wui_tk_rect2i){ x, br.y, w, br.height };
        } else {
            float height = dst == WSAP_DOCK_TOP ? ide->top_dock_height
                                                : ide->settings.bottom_dock_height;
            int h = wui_tk_snap_px(dpr, fit_bottom_dock_height(height, cr.height / dpr));
            int y = dst == WSAP_DOCK_TOP ? cr.y : cr.y + cr.height - h;
            out_target->preview_rect = (wui_tk_rect2i){ cr.x, y, cr.width, h };
        }
        return true;
    }

    /* Project tree directory drop targets follow WSAP_PANEL_FILES across docks. */
    int files_dock = wsap_ide_dock_of_panel(ide, WSAP_PANEL_FILES);
    int term_dock = wsap_ide_dock_of_panel(ide, WSAP_PANEL_TERMINAL);
    wui_tk_vec2i file_pos;
    if (files_dock >= 0 && wsap_dock_is_open(ide, files_dock) &&
        ide->dock_active_panel[files_dock] == WSAP_PANEL_FILES &&
        wsap_dock_local_point(ide, files_dock, pos, &file_pos) &&
        (payload->kind == WSAP_DND_FILE || payload->kind == WSAP_DND_DIR) &&
        payload->path[0] && ide->dock_left_list && ide->project &&
        rect_contains_pt(wui_tk_widget_bounds(ide->dock_left_list), file_pos)) {
        if (strcmp(ide->dnd_src_path_cache, payload->path) != 0) {
            snprintf(ide->dnd_src_path_cache, sizeof(ide->dnd_src_path_cache), "%s", payload->path);
            if (!realpath(payload->path, ide->dnd_src_real_cache)) {
                snprintf(ide->dnd_src_real_cache, sizeof(ide->dnd_src_real_cache), "%s", payload->path);
            }
        }
        const char *src_cmp = ide->dnd_src_real_cache;
        size_t row_i = 0u;
        for (wui_tk_widget *ch = ide->dock_left_list->first_child;
             ch; ch = ch->next_sibling, row_i++) {
            const wsap_project_entry *e = wsap_project_entry_get(ide->project, row_i);
            if (!e) break;
            wui_tk_rect2i rb = wui_tk_rect2i_intersect(
                wui_tk_widget_bounds(ch), wui_tk_widget_bounds(ide->dock_left_list));
            if (!rect_contains_pt(rb, file_pos)) continue;
            if (!e->is_dir || !e->path || !e->path[0]) return false;
            if (strcmp(ide->dnd_dst_path_cache, e->path) != 0) {
                snprintf(ide->dnd_dst_path_cache, sizeof(ide->dnd_dst_path_cache), "%s", e->path);
                if (!realpath(e->path, ide->dnd_dst_real_cache)) {
                    snprintf(ide->dnd_dst_real_cache, sizeof(ide->dnd_dst_real_cache), "%s", e->path);
                }
            }
            const char *dst_cmp = ide->dnd_dst_real_cache;
            if (payload->kind == WSAP_DND_DIR && path_is_same_or_descendant(src_cmp, dst_cmp)) {
                return false;
            }
            if (path_is_direct_parent(dst_cmp, src_cmp)) {
                return false;
            }
            out_target->kind = WSAP_DND_TARGET_TREE_DIR;
            snprintf(out_target->target_path, sizeof(out_target->target_path), "%s", e->path);
            wui_tk_vec2i origin = wsap_dock_main_point(ide, ch, (wui_tk_vec2i){rb.x, rb.y});
            rb.x = origin.x;
            rb.y = origin.y;
            out_target->row_rect = rb;
            out_target->preview_rect = rb;
            return true;
        }
    }

    wsap_pane *panes[32];
    size_t pcount = 0u;
    collect_panes(ide->pane_root, panes, 32u, &pcount);

    bool tab_is_terminal = false;
    if (payload->kind == WSAP_DND_TAB && payload->src_pane_idx < pcount) {
        wsap_pane *sp = panes[payload->src_pane_idx];
        if (payload->src_tab_idx < sp->tab_count && sp->tabs[payload->src_tab_idx]) {
            tab_is_terminal = (sp->tabs[payload->src_tab_idx]->kind == WSAP_ITEM_TERMINAL &&
                               sp->tabs[payload->src_tab_idx]->term != NULL &&
                               sp->tabs[payload->src_tab_idx]->term_view != NULL);
        }
    }

    /* Terminal dock drop targets follow WSAP_PANEL_TERMINAL across docks. */
    if (term_dock >= 0 && wsap_dock_is_open(ide, term_dock)) {
        wui_tk_widget *tw = dock_widget_for(ide, term_dock);
        wui_tk_widget *tb = wsap_dock_body_for(ide, term_dock);
        wui_tk_vec2i term_pos;
        if (tw && !wui_tk_widget_is_hidden(tw) &&
            wsap_dock_local_point(ide, term_dock, pos, &term_pos) &&
            rect_contains_pt(wui_tk_widget_bounds(tw), term_pos) &&
            (payload->kind == WSAP_DND_DOCK_TERM || tab_is_terminal)) {
            wui_tk_widget *strip = dock_term_strip_widget(ide);
            if (strip && rect_contains_pt(wui_tk_widget_bounds(strip), term_pos)) {
                out_target->kind = WSAP_DND_TARGET_BOTTOM_TERM_BAR;
                out_target->preview_rect = wui_tk_widget_bounds(strip);
                compute_bar_insert_slot(strip, ide->dock_term_count, term_pos, 6,
                                        &out_target->insert_idx, &out_target->line_x,
                                        &out_target->line_y, &out_target->line_h);
                return true;
            }
            if (tab_is_terminal) {
                out_target->kind = WSAP_DND_TARGET_BOTTOM_TERM_DOCK;
                out_target->insert_idx = ide->dock_term_count;
                out_target->preview_rect = tb
                    ? wui_tk_widget_bounds(tb)
                    : wui_tk_widget_bounds(tw);
                return true;
            }
            return false;
        }
    }

    /* Ignore drops falling over non-matching open dock panels so editor panes do not steal them. */
    for (int d = 0; d < WSAP_DOCK_COUNT; d++) {
        wui_tk_widget *dw = dock_widget_for(ide, d);
        if (dw && wsap_dock_is_open(ide, d) && !wui_tk_widget_is_hidden(dw) &&
            rect_contains_pt(wui_tk_widget_bounds(dw), pos)) {
            return false;
        }
    }

    /* Allow docking a terminal tab by dragging near the bottom edge even while collapsed. */
    if (tab_is_terminal && (term_dock < 0 || !wsap_dock_is_open(ide, term_dock)) &&
        !ide->zoomed && ide->center_area) {
        wui_tk_rect2i cr = wui_tk_widget_bounds(ide->center_area);
        int32_t zone_h = cr.height >= wui_tk_px(dpr, 96) ? wui_tk_px(dpr, 48) : cr.height / 2;
        if (zone_h > 0 && rect_contains_pt(cr, pos) && pos.y >= cr.y + cr.height - zone_h) {
            int32_t preview_h = wui_tk_snap_px(dpr, fit_bottom_dock_height(
                ide->settings.bottom_dock_height, cr.height / dpr));
            out_target->kind = WSAP_DND_TARGET_BOTTOM_TERM_DOCK;
            out_target->insert_idx = ide->dock_term_count;
            out_target->preview_rect = (wui_tk_rect2i){
                .x = cr.x,
                .y = cr.y + cr.height - preview_h,
                .width = cr.width,
                .height = preview_h,
            };
            return true;
        }
    }

    /* Editor pane tab bars and center/edge split zones. */
    for (size_t pi = 0u; pi < pcount; pi++) {
        wsap_pane *p = panes[pi];
        if (!p->root) continue;
        wui_tk_rect2i pr = wui_tk_widget_bounds(p->root);
        if (!rect_contains_pt(pr, pos)) continue;

        if (p->tabbar && rect_contains_pt(wui_tk_widget_bounds(p->tabbar), pos)) {
            if (payload->kind == WSAP_DND_DIR) return false;
            out_target->kind = WSAP_DND_TARGET_TAB_BAR;
            out_target->pane_idx = pi;
            out_target->preview_rect = wui_tk_widget_bounds(p->tabbar);
            compute_bar_insert_slot(p->tabbar, p->tab_count, pos, 4,
                                    &out_target->insert_idx, &out_target->line_x,
                                    &out_target->line_y, &out_target->line_h);
            return true;
        }

        wui_tk_rect2i body = pr;
        if (p->tabbar) {
            wui_tk_rect2i tb = wui_tk_widget_bounds(p->tabbar);
            int32_t top = tb.y + tb.height;
            if (top > body.y && top < body.y + body.height) {
                body.height = (body.y + body.height) - top;
                body.y = top;
            }
        }
        if (!p->tab_count || payload->kind == WSAP_DND_DIR) {
            out_target->kind = WSAP_DND_TARGET_PANE_CENTER;
            out_target->pane_idx = pi;
            out_target->preview_rect = body;
            return true;
        }
        if (payload->kind == WSAP_DND_TAB && payload->src_pane_idx == pi && p->tab_count <= 1u) {
            return false;
        }
        wui_tk_rect2i preview = { 0 };
        wsap_dnd_target_kind zone = wsap_dnd_compute_pane_zone(body, pos, &preview);
        if (zone == WSAP_DND_TARGET_NONE) return false;
        out_target->kind = zone;
        out_target->pane_idx = pi;
        out_target->preview_rect = preview;
        return true;
    }
    return false;
}

void wsap_ide_update_open_tabs_after_move(wsap_ide *ide, const char *old_path,
                                          const char *new_path, bool moved_dir)
{
    if (!ide || !old_path || !new_path) return;
    size_t olen = strlen(old_path);
    while (olen > 1u && old_path[olen - 1u] == '/') olen--;
    wsap_pane *panes[32];
    size_t pcount = 0u;
    collect_panes(ide->pane_root, panes, 32u, &pcount);
    for (size_t pi = 0u; pi < pcount; pi++) {
        for (size_t ti = 0u; ti < panes[pi]->tab_count; ti++) {
            wsap_tab *t = panes[pi]->tabs[ti];
            if (!t || !t->path) continue;
            char updated[PATH_MAX];
            bool matched = false;
            if (strcmp(t->path, old_path) == 0) {
                snprintf(updated, sizeof(updated), "%s", new_path);
                matched = true;
            } else if (moved_dir && strncmp(t->path, old_path, olen) == 0 &&
                       t->path[olen] == '/') {
                int n = snprintf(updated, sizeof(updated), "%s%s", new_path, t->path + olen);
                matched = (n > 0 && (size_t)n < sizeof(updated));
            }
            if (!matched) continue;
            char *np = strdup(updated);
            char *nt = strdup(basename_of(updated));
            if (np) {
                free(t->path);
                t->path = np;
            }
            if (nt) {
                free(t->title);
                t->title = nt;
            }
            /* Reload clean documents so subsequent saves target the moved file path. */
            if (t->editor && t->editor->doc && !editor_document_modified(t->editor->doc)) {
                editor_document_open(t->editor->doc, updated);
            }
        }
    }
}

static void move_project_path(wsap_ide *ide, const char *src_path, const char *dest_dir)
{
    if (!ide || !ide->project || !src_path || !src_path[0] || !dest_dir || !dest_dir[0]) {
        return;
    }
    char src_real[PATH_MAX];
    char dst_real[PATH_MAX];
    const char *src_cmp = realpath(src_path, src_real) ? src_real : src_path;
    const char *dst_cmp = realpath(dest_dir, dst_real) ? dst_real : dest_dir;
    bool src_is_dir = is_dir_path(src_cmp);
    if (src_is_dir && path_is_same_or_descendant(src_cmp, dst_cmp)) {
        wsap_ide_show_toast(ide, "Cannot move a folder into itself", NULL);
        return;
    }
    const char *name = basename_of(src_path);
    char new_path[PATH_MAX];
    if (!path_join_name(dest_dir, name, new_path, sizeof(new_path))) {
        wsap_ide_show_toast(ide, "Move failed: path too long", NULL);
        return;
    }
    if (strcmp(src_cmp, new_path) == 0 || path_is_direct_parent(dst_cmp, src_cmp)) {
        return;
    }
    if (!wsap_project_rename(ide->project, src_path, new_path)) {
        wsap_ide_show_toast(ide, "Move failed", NULL);
        return;
    }
    wsap_modals_invalidate_file_cache(ide);
    if (ide->sym_index) {
        wsap_symbol_index_invalidate_files(ide->sym_index);
    }
    wsap_ide_update_open_tabs_after_move(ide, src_path, new_path, src_is_dir);
    int files_dock = wsap_ide_dock_of_panel(ide, WSAP_PANEL_FILES);
    if (files_dock >= 0) wsap_panels_rebuild_slot(ide, files_dock);
    wsap_ide_reveal_path_in_tree(ide, new_path, false);
    wsap_ide_rebuild_panes(ide);
    wsap_ide_update_title(ide);
    wsap_ide_update_statusbar(ide);
    char msg[192];
    snprintf(msg, sizeof(msg), "Moved %s", name);
    wsap_ide_show_toast(ide, msg, NULL);
}

void wsap_ide_move_dock_terminal(wsap_ide *ide, size_t src_idx, size_t insert_idx)
{
    if (!ide || src_idx >= ide->dock_term_count || ide->dock_term_count < 2u) return;
    if (insert_idx > ide->dock_term_count) insert_idx = ide->dock_term_count;
    size_t dst_idx = insert_idx > src_idx ? insert_idx - 1u : insert_idx;
    if (dst_idx == src_idx) return;

    struct wsap_term *act_term = ide->dock_term;
    wsap_dock_terminal moved = ide->dock_terms[src_idx];
    if (dst_idx > src_idx) {
        memmove(&ide->dock_terms[src_idx], &ide->dock_terms[src_idx + 1u],
                (dst_idx - src_idx) * sizeof(*ide->dock_terms));
    } else {
        memmove(&ide->dock_terms[dst_idx + 1u], &ide->dock_terms[dst_idx],
                (src_idx - dst_idx) * sizeof(*ide->dock_terms));
    }
    ide->dock_terms[dst_idx] = moved;
    for (size_t i = 0u; i < ide->dock_term_count; i++) {
        if (ide->dock_terms[i].term == act_term || ide->dock_terms[i].split_term == act_term) {
            ide->dock_term_active = i;
            break;
        }
    }
    sync_active_dock_term(ide);
    int term_dock = wsap_ide_dock_of_panel(ide, WSAP_PANEL_TERMINAL);
    if (term_dock >= 0) wsap_panels_rebuild_slot(ide, term_dock);
    sync_bottom_chrome(ide);
}

static void move_dock_term_to_pane(wsap_ide *ide, size_t dt_idx, wsap_pane *dst_pane,
                                   size_t insert_idx, wsap_dnd_target_kind zone)
{
    if (!ide || !dst_pane || dt_idx >= ide->dock_term_count) return;
    wsap_dock_terminal dt = ide->dock_terms[dt_idx];
    if (!dt.term || !dt.view) return;

    wsap_tab *tab = calloc(1u, sizeof(*tab));
    if (!tab) return;
    tab->kind = WSAP_ITEM_TERMINAL;
    tab->title = strdup(dt.title[0] ? dt.title : "Terminal");
    if (!tab->title) {
        free(tab);
        return;
    }

    if (is_split_zone(zone)) {
        wsap_pane *np = split_pane_for_zone(ide, dst_pane, zone);
        if (!np) {
            free(tab->title);
            free(tab);
            return;
        }
        dst_pane = np;
        insert_idx = 0u;
    }

    if (!pane_reserve_one(dst_pane)) {
        free(tab->title);
        free(tab);
        if (is_split_zone(zone)) wsap_ide_rebuild_panes(ide);
        return;
    }

    if (dt.view->widget.parent) {
        wui_tk_widget_remove_child(dt.view->widget.parent, &dt.view->widget);
    }
    if (dt.split_view) {
        if (ide->ctx_term_view == dt.split_view) {
            ide->ctx_term_view = NULL;
        }
        if (dt.split_view->widget.parent) {
            wui_tk_widget_remove_child(dt.split_view->widget.parent, &dt.split_view->widget);
        }
        wsap_terminal_view_destroy(dt.split_view);
        free(dt.split_view);
    }
    if (dt.split_term) {
        wsap_term_destroy(dt.split_term);
    }
    size_t tail = ide->dock_term_count - dt_idx - 1u;
    if (tail > 0u) {
        memmove(&ide->dock_terms[dt_idx], &ide->dock_terms[dt_idx + 1u],
                tail * sizeof(*ide->dock_terms));
    }
    ide->dock_term_count--;
    int term_dock = wsap_ide_dock_of_panel(ide, WSAP_PANEL_TERMINAL);
    if (term_dock < 0) term_dock = WSAP_DOCK_BOTTOM;
    if (ide->dock_term_count == 0u && !wsap_is_float(term_dock)) {
        bool *open = dock_open_flag(ide, term_dock);
        if (open) *open = false;
        wui_tk_widget *dw = dock_widget_for(ide, term_dock);
        if (dw) wui_tk_widget_set_hidden(dw, true);
    } else if (dt_idx < ide->dock_term_active) {
        ide->dock_term_active--;
    } else if (ide->dock_term_count && ide->dock_term_active >= ide->dock_term_count) {
        ide->dock_term_active = ide->dock_term_count - 1u;
    }
    sync_active_dock_term(ide);

    tab->term = dt.term;
    tab->term_view = dt.view;
    tab->term_view->caret.window_inactive = &ide->window_inactive;
    wsap_terminal_view_set_active(tab->term_view, true);
    pane_insert_tab(dst_pane, tab,
                    zone == WSAP_DND_TARGET_TAB_BAR ? insert_idx : dst_pane->tab_count);
    ide->active_pane = dst_pane;
    ide->focus_part = WSAP_FOCUS_TERMINAL;
    wsap_ide_rebuild_panes(ide);
    wsap_panels_rebuild_slot(ide, term_dock);
    sync_bottom_chrome(ide);
    wsap_ide_update_title(ide);
    wsap_ide_update_statusbar(ide);
}

static void dock_editor_term_tab(wsap_ide *ide, wsap_pane *src_pane,
                                 size_t src_tab_idx, size_t insert_idx)
{
    if (!ide || !src_pane || src_tab_idx >= src_pane->tab_count) return;
    wsap_tab *t = src_pane->tabs[src_tab_idx];
    if (!t || t->kind != WSAP_ITEM_TERMINAL || !t->term || !t->term_view) return;

    if (ide->dock_term_count == ide->dock_term_cap) {
        size_t new_cap = ide->dock_term_cap ? ide->dock_term_cap * 2u : 4u;
        wsap_dock_terminal *grown = realloc(ide->dock_terms, new_cap * sizeof(*grown));
        if (!grown) return;
        ide->dock_terms = grown;
        ide->dock_term_cap = new_cap;
    }
    if (insert_idx > ide->dock_term_count) insert_idx = ide->dock_term_count;

    detach_tab_widget(t);
    (void)pane_remove_tab_ptr(src_pane, src_tab_idx);

    if (insert_idx < ide->dock_term_count) {
        memmove(&ide->dock_terms[insert_idx + 1u], &ide->dock_terms[insert_idx],
                (ide->dock_term_count - insert_idx) * sizeof(*ide->dock_terms));
    }
    wsap_dock_terminal *slot = &ide->dock_terms[insert_idx];
    slot->term = t->term;
    slot->view = t->term_view;
    slot->split_term = NULL;
    slot->split_view = NULL;
    slot->active_side = 0u;
    snprintf(slot->title, sizeof(slot->title), "%s",
             (t->title && t->title[0]) ? t->title : "Terminal");
    t->term = NULL;
    t->term_view = NULL;
    tab_destroy(t);

    ide->dock_term_count++;
    ide->dock_term_active = insert_idx;
    sync_active_dock_term(ide);

    wsap_ide_rebuild_panes(ide);
    wsap_ide_focus_dock_panel(ide, WSAP_PANEL_TERMINAL);
    wsap_ide_update_title(ide);
    wsap_ide_update_statusbar(ide);
}

static void open_file_in_pane(wsap_ide *ide, const char *path, wsap_pane *dst_pane,
                              size_t insert_idx, wsap_dnd_target_kind zone)
{
    if (!ide || !path || !path[0] || !dst_pane) return;
    if (is_dir_path(path)) {
        wsap_ide_open_folder(ide, path);
        return;
    }
    wsap_pane *prev_active = ide->active_pane;
    bool did_split = false;
    if (is_split_zone(zone)) {
        wsap_pane *np = split_pane_for_zone(ide, dst_pane, zone);
        if (!np) return;
        dst_pane = np;
        insert_idx = 0u;
        did_split = true;
    }
    ide->active_pane = dst_pane;
    wsap_tab *tab = wsap_ide_open_file(ide, path, 0u, 0u);
    if (!tab) {
        if (did_split) {
            ide->active_pane = prev_active;
            wsap_ide_rebuild_panes(ide);
        }
        return;
    }
    if (zone == WSAP_DND_TARGET_TAB_BAR && dst_pane->tab_count > 1u) {
        size_t cur = dst_pane->tab_count;
        for (size_t i = 0u; i < dst_pane->tab_count; i++) {
            if (dst_pane->tabs[i] == tab) {
                cur = i;
                break;
            }
        }
        if (cur < dst_pane->tab_count) {
            size_t want = insert_idx > cur ? insert_idx - 1u : insert_idx;
            if (want >= dst_pane->tab_count) want = dst_pane->tab_count - 1u;
            if (want != cur) {
                (void)pane_remove_tab_ptr(dst_pane, cur);
                pane_insert_tab(dst_pane, tab, want);
                wsap_ide_rebuild_panes(ide);
            }
        }
    }
}

static void ide_dnd_on_drop(void *ud,
                            const wsap_dnd_payload *payload,
                            const wsap_dnd_target *target)
{
    wsap_ide *ide = ud;
    if (!ide || !payload || !target || target->kind == WSAP_DND_TARGET_NONE) return;

    if (target->kind == WSAP_DND_TARGET_DOCK_HEADER &&
        payload->kind == WSAP_DND_DOCK_PANEL) {
        wsap_dock_transfer(ide, payload->dock_panel_id, payload->whole_group,
                           target->dst_dock, target->insert_idx);
        return;
    }
    if (target->kind == WSAP_DND_TARGET_FLOAT && payload->kind == WSAP_DND_DOCK_PANEL) {
        wsap_dock_float_at(ide, payload, ide->dnd->pointer_pos);
        return;
    }

    if (target->kind == WSAP_DND_TARGET_TREE_DIR) {
        if (payload->kind == WSAP_DND_FILE || payload->kind == WSAP_DND_DIR) {
            move_project_path(ide, payload->path, target->target_path);
        }
        return;
    }

    if (target->kind == WSAP_DND_TARGET_BOTTOM_TERM_BAR &&
        payload->kind == WSAP_DND_DOCK_TERM) {
        wsap_ide_move_dock_terminal(ide, payload->dock_term_idx, target->insert_idx);
        return;
    }

    wsap_pane *panes[32];
    size_t pcount = 0u;
    collect_panes(ide->pane_root, panes, 32u, &pcount);

    if ((target->kind == WSAP_DND_TARGET_BOTTOM_TERM_BAR ||
         target->kind == WSAP_DND_TARGET_BOTTOM_TERM_DOCK) &&
        payload->kind == WSAP_DND_TAB) {
        if (payload->src_pane_idx < pcount) {
            size_t ins = target->kind == WSAP_DND_TARGET_BOTTOM_TERM_BAR
                ? target->insert_idx : ide->dock_term_count;
            dock_editor_term_tab(ide, panes[payload->src_pane_idx],
                                 payload->src_tab_idx, ins);
        }
        return;
    }

    if (target->pane_idx >= pcount) return;
    wsap_pane *dst_pane = panes[target->pane_idx];

    switch (payload->kind) {
    case WSAP_DND_DIR:
        wsap_ide_open_folder(ide, payload->path);
        break;
    case WSAP_DND_FILE:
        open_file_in_pane(ide, payload->path, dst_pane, target->insert_idx, target->kind);
        break;
    case WSAP_DND_DOCK_TERM:
        move_dock_term_to_pane(ide, payload->dock_term_idx, dst_pane,
                               target->insert_idx, target->kind);
        break;
    case WSAP_DND_TAB: {
        if (payload->src_pane_idx >= pcount) break;
        wsap_pane *src_pane = panes[payload->src_pane_idx];
        if (payload->src_tab_idx >= src_pane->tab_count) break;
        if (src_pane == dst_pane && src_pane->tab_count <= 1u) break;

        if (target->kind == WSAP_DND_TARGET_TAB_BAR) {
            size_t ins = target->insert_idx;
            if (src_pane == dst_pane && ins > payload->src_tab_idx) {
                ins--;
            }
            if (src_pane == dst_pane && ins == payload->src_tab_idx) {
                wsap_ide_activate_tab(ide, dst_pane, payload->src_tab_idx);
                break;
            }
            if (src_pane != dst_pane && !pane_reserve_one(dst_pane)) break;
            wsap_tab *tab = pane_remove_tab_ptr(src_pane, payload->src_tab_idx);
            if (!tab) break;
            detach_tab_widget(tab);
            (void)pane_insert_tab(dst_pane, tab, ins);
        } else if (target->kind == WSAP_DND_TARGET_PANE_CENTER) {
            if (src_pane == dst_pane) break;
            if (!pane_reserve_one(dst_pane)) break;
            wsap_tab *tab = pane_remove_tab_ptr(src_pane, payload->src_tab_idx);
            if (!tab) break;
            detach_tab_widget(tab);
            (void)pane_insert_tab(dst_pane, tab, dst_pane->tab_count);
        } else if (is_split_zone(target->kind)) {
            wsap_pane *np = split_pane_for_zone(ide, dst_pane, target->kind);
            if (!np) break;
            if (!pane_reserve_one(np)) {
                wsap_ide_rebuild_panes(ide);
                break;
            }
            wsap_tab *tab = pane_remove_tab_ptr(src_pane, payload->src_tab_idx);
            if (!tab) {
                wsap_ide_rebuild_panes(ide);
                break;
            }
            detach_tab_widget(tab);
            (void)pane_insert_tab(np, tab, 0u);
            dst_pane = np;
        } else {
            break;
        }
        ide->active_pane = dst_pane;
        wsap_ide_rebuild_panes(ide);
        wsap_ide_update_title(ide);
        wsap_ide_update_statusbar(ide);
        wsap_ide_mark_session_dirty(ide);
        break;
    }
    default:
        break;
    }
}

static void free_widget_context(wui_tk_widget *widget, void *ud)
{
    (void)widget;
    free(ud);
}

static bool pane_tab_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    pane_tab_ctx *ctx = ud;
    if (!ctx || !ctx->ide || !ev) return false;
    wsap_ide *ide = ctx->ide;
    if (ev->kind == WUI_TK_EVENT_CAPTURE_LOST) {
        if (ide->dnd && wsap_dnd_is_tracking(ide->dnd) && !wsap_dnd_is_active(ide->dnd)) {
            wsap_dnd_cancel(ide->dnd, ev->time_ms);
        }
        return false;
    }
    if (ev->kind != WUI_TK_EVENT_POINTER) return false;
    const wui_tk_pointer_event *p = &ev->data.pointer;

    wsap_pane *panes[32];
    size_t count = 0u;
    collect_panes(ide->pane_root, panes, 32u, &count);
    if (ctx->p_idx >= count) return false;
    wsap_pane *pane = panes[ctx->p_idx];
    if (ctx->t_idx >= pane->tab_count) return false;

    if (p->kind == WUI_TK_POINTER_PRESS) {
        if (p->button == WUI_TK_POINTER_BUTTON_MIDDLE) {
            wsap_ide_close_tab(ide, pane, ctx->t_idx, false);
            return true;
        }
        if (p->button == WUI_TK_POINTER_BUTTON_SECONDARY) {
            wsap_panels_open_tab_context_menu(ide, ctx->p_idx, ctx->t_idx, p->pos);
            return true;
        }
        if (p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
            if (!ide->dnd) {
                wsap_ide_activate_tab(ide, pane, ctx->t_idx);
                return true;
            }
            wsap_tab *t = pane->tabs[ctx->t_idx];
            wsap_dnd_payload pl;
            memset(&pl, 0, sizeof(pl));
            pl.kind = WSAP_DND_TAB;
            snprintf(pl.label, sizeof(pl.label), "%s",
                     (t && t->title && t->title[0]) ? t->title : "Untitled");
            if (t && t->path) {
                snprintf(pl.path, sizeof(pl.path), "%s", t->path);
            }
            pl.src_pane_idx = ctx->p_idx;
            pl.src_tab_idx = ctx->t_idx;
            if (t) pl.icon_id = wsap_special_tab_icon(ide->theme, t->kind, NULL);
            pl.origin_rect = wui_tk_widget_bounds(widget);
            wsap_dnd_begin_candidate(ide->dnd, &pl, p->pos, pl.origin_rect);
            wui_tk_widget_capture_pointer(widget);
            return true;
        }
        return false;
    }

    if (p->kind == WUI_TK_POINTER_MOTION) {
        return false;
    }

    if (p->kind == WUI_TK_POINTER_RELEASE && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
        wui_tk_widget_release_pointer(widget);
        if (ide->dnd && wsap_dnd_pointer_release(ide->dnd, p->pos, ev->time_ms)) {
            return true;
        }
        wsap_ide_activate_tab(ide, pane, ctx->t_idx);
        return true;
    }
    return false;
}

typedef struct crumb_ctx {
    wsap_ide *ide;
    char *path;
} crumb_ctx;

static void crumb_ctx_free(wui_tk_widget *widget, void *ud)
{
    (void)widget;
    crumb_ctx *ctx = ud;
    if (!ctx) return;
    free(ctx->path);
    free(ctx);
}

static bool crumb_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    (void)widget;
    crumb_ctx *ctx = ud;
    if (!ctx || !ctx->ide || !ctx->path || !ev || ev->kind != WUI_TK_EVENT_POINTER) {
        return false;
    }
    const wui_tk_pointer_event *p = &ev->data.pointer;
    if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
        wsap_ide_reveal_path_in_tree(ctx->ide, ctx->path, true);
        return true;
    }
    return false;
}

static void add_crumb_segment(wsap_ide *ide, wui_tk_widget *bar,
                              const char *label, const char *full_path,
                              bool is_file, bool first)
{
    if (!first) {
        add_inline_icon(ide, bar, WSAP_ICON_CHEVRON_RIGHT_SMALL,
                        wui_tk_color_scale_alpha(ide->theme->fg_muted, 0.65f),
                        12u, "ide-crumb-sep", "›");
    }
    wui_tk_widget *seg = wui_tk_row_new(bar);
    if (!seg) return;
    wui_tk_widget_set_class(seg, is_file ? "ide-crumb active" : "ide-crumb");
    if (full_path && full_path[0]) {
        wui_tk_widget_set_tooltip(seg, full_path);
        crumb_ctx *ctx = malloc(sizeof(*ctx));
        if (ctx) {
            ctx->ide = ide;
            ctx->path = strdup(full_path);
            wui_tk_widget_set_event_handler(seg, crumb_event_cb, ctx);
            wui_tk_widget_set_destroy_observer(seg, crumb_ctx_free, ctx);
        }
    }
    if (is_file) {
        wsap_icon_add_file(ide->icon_cache, ide->theme, seg,
                           full_path && full_path[0] ? full_path : label,
                           16u, "ide-tab-icon");
    }
    wui_tk_label_new(seg, label);
}

static void build_pane_breadcrumbs(wsap_ide *ide, wui_tk_widget *parent, const char *path)
{
    if (!ide || !parent || !path || !path[0]) return;
    wui_tk_widget *bar = wui_tk_row_new(parent);
    if (!bar) return;
    wui_tk_widget_set_class(bar, "ide-breadcrumbs");
    wui_tk_widget_set_tooltip(bar, path);

    size_t root_len = 0u, rc = 0u;
    const char *matched_root = match_project_root(ide, path, &root_len, &rc);

    const char *rel = path;
    bool first = true;
    if (matched_root) {
        rel = path + root_len;
        while (*rel == '/') rel++;
        if (rc > 1u) {
            add_crumb_segment(ide, bar, basename_of(matched_root), matched_root, false, first);
            first = false;
        }
    } else {
        while (*rel == '/') rel++;
    }

    struct {
        char label[128];
        char full[PATH_MAX];
    } segs[16];
    size_t seg_count = 0u;
    bool truncated = false;

    const char *cur = rel;
    while (*cur) {
        const char *slash = strchr(cur, '/');
        const char *end = slash ? slash : cur + strlen(cur);
        size_t slen = (size_t)(end - cur);
        if (slen > 0u) {
            if (seg_count == 16u) {
                memmove(&segs[0], &segs[1], 15u * sizeof(segs[0]));
                seg_count = 15u;
                truncated = true;
            }
            size_t cpy = slen < sizeof(segs[0].label) - 1u ? slen : sizeof(segs[0].label) - 1u;
            memcpy(segs[seg_count].label, cur, cpy);
            segs[seg_count].label[cpy] = '\0';
            size_t flen = (size_t)(end - path);
            if (flen >= sizeof(segs[0].full)) flen = sizeof(segs[0].full) - 1u;
            memcpy(segs[seg_count].full, path, flen);
            segs[seg_count].full[flen] = '\0';
            seg_count++;
        }
        if (!slash) break;
        cur = slash + 1;
        while (*cur == '/') cur++;
    }

    if (truncated) {
        add_crumb_segment(ide, bar, "\xe2\x80\xa6", matched_root ? matched_root : "/", false, first);
        first = false;
    }
    for (size_t i = 0u; i < seg_count; i++) {
        add_crumb_segment(ide, bar, segs[i].label, segs[i].full,
                          i + 1u == seg_count, first);
        first = false;
    }
}

bool wsap_tabbar_scroll_event(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    float *remainder = ud;
    if (!widget || !remainder || !ev || ev->kind != WUI_TK_EVENT_POINTER) return false;
    const wui_tk_pointer_event *p = &ev->data.pointer;
    if (p->kind != WUI_TK_POINTER_SCROLL) return false;
    float step = 40.0f * wui_tk_widget_scale(widget);
    wui_tk_vec2f delta = wui_tk_scroll_delta_px(p, wui_tk_vec2f_splat(step));
    /* A vertical wheel can still move the strip. Native horizontal motion takes priority. */
    float dx = delta.x != 0.0f ? delta.x : delta.y;
    if (dx == 0.0f) return false;
    wui_tk_vec2i off = wui_tk_widget_scroll_offset(widget);
    int amount = wui_tk_scroll_accumulate(remainder, dx);
    int nx = wui_tk_sat_i32((int64_t)off.x + amount);
    if (nx < 0) nx = 0;
    if (nx != off.x) {
        (void)wui_tk_widget_set_scroll_offset(widget, (wui_tk_vec2i){ nx, off.y });
    }
    if ((nx == 0 && *remainder < 0.0f) ||
        wui_tk_widget_scroll_offset(widget).x != nx) {
        *remainder = 0.0f;
    }
    return true;
}

typedef struct split_sash_ctx {
    wsap_ide *ide;
    wsap_pane_node *node;
    wui_tk_widget *parent_split;
    wui_tk_widget *first_w;
    bool dragging;
    int start_pos;
    float start_ratio;
} split_sash_ctx;

static bool split_sash_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    split_sash_ctx *ctx = ud;
    if (!ctx || !ctx->node || !ctx->parent_split || !ctx->first_w || !ev) return false;
    if (ev->kind == WUI_TK_EVENT_CAPTURE_LOST) {
        ctx->dragging = false;
        return false;
    }
    if (ev->kind != WUI_TK_EVENT_POINTER) return false;
    const wui_tk_pointer_event *p = &ev->data.pointer;
    bool vert = (ctx->node->dir == WSAP_SPLIT_VERTICAL);
    if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
        ctx->dragging = true;
        ctx->start_pos = vert ? p->pos.y : p->pos.x;
        ctx->start_ratio = (ctx->node->ratio >= 0.15f && ctx->node->ratio <= 0.85f)
            ? ctx->node->ratio : 0.5f;
        wui_tk_widget_capture_pointer(widget);
        return true;
    }
    if (p->kind == WUI_TK_POINTER_MOTION && ctx->dragging) {
        wui_tk_rect2i pb = wui_tk_widget_bounds(ctx->parent_split);
        int total = (vert ? pb.height : pb.width) - wui_tk_widget_px(widget, 4);
        if (total < wui_tk_widget_px(widget, 120)) return true;
        int cur = vert ? p->pos.y : p->pos.x;
        float r = ctx->start_ratio + (float)(cur - ctx->start_pos) / (float)total;
        if (r < 0.15f) r = 0.15f;
        if (r > 0.85f) r = 0.85f;
        ctx->node->ratio = r;
        int px = (int)((float)total * r);
        wui_tk_widget_set_fixed_size_px(ctx->first_w,
            vert ? (wui_tk_vec2i){ 0, px } : (wui_tk_vec2i){ px, 0 });
        return true;
    }
    if (p->kind == WUI_TK_POINTER_RELEASE && p->button == WUI_TK_POINTER_BUTTON_PRIMARY &&
        ctx->dragging) {
        ctx->dragging = false;
        wui_tk_widget_release_pointer(widget);
        wsap_ide_mark_session_dirty(ctx->ide);
        return true;
    }
    return false;
}

static void pane_tab_close_click(wui_tk_button *btn, void *ud)
{
    (void)btn;
    const pane_tab_ctx *ctx = ud;
    wsap_pane *panes[32];
    size_t count = 0u;
    collect_panes(ctx->ide->pane_root, panes, 32u, &count);
    if (ctx->p_idx < count) {
        wsap_ide_close_tab(ctx->ide, panes[ctx->p_idx], ctx->t_idx, false);
    }
}

wsap_icon_id wsap_special_tab_icon(const wsap_theme *theme, wsap_item_kind kind,
                                    wui_tk_color *tint)
{
    const wsap_theme *th = theme ? theme : wsap_theme_at(0);
    wui_tk_color color = th->fg_muted;
    wsap_icon_id icon;
    switch (kind) {
    case WSAP_ITEM_TERMINAL:    icon = WSAP_ICON_FILE_TERMINAL; color = th->git_added; break;
    case WSAP_ITEM_SETTINGS:    icon = WSAP_ICON_FILE_GEAR; break;
    case WSAP_ITEM_KEYMAP:      icon = WSAP_ICON_KEYMAP; break;
    case WSAP_ITEM_DIAGNOSTICS: icon = WSAP_ICON_DIAGNOSTICS; color = th->warning; break;
    case WSAP_ITEM_GIT_GRAPH:   icon = WSAP_ICON_FILE_GIT; color = th->tok[5]; break;
    case WSAP_ITEM_DIFF:        icon = WSAP_ICON_DIFF; color = th->accent; break;
    default:                    return WSAP_ICON_NONE;
    }
    if (tint) *tint = color;
    return icon;
}

typedef struct pane_search_ctx {
    wsap_ide *ide;
    wsap_pane *pane;
    int action; /* 1=toggle_replace, 2=case, 3=word, 4=regex, 5=prev, 6=next, 7=close, 8=replace, 9=replace_all */
} pane_search_ctx;

static wsap_editor_view *pane_active_editor(const wsap_pane *pane)
{
    wsap_tab *t = pane_active_tab(pane);
    return (t && (t->kind == WSAP_ITEM_EDITOR || t->kind == WSAP_ITEM_DIFF)) ? t->editor : NULL;
}

static void sync_search_opt_classes(const wsap_ide *ide, const wsap_pane *pane)
{
    if (!ide || !pane) return;
    if (pane->search_case_btn) {
        wui_tk_widget_set_class(wui_tk_button_widget(pane->search_case_btn),
                                ide->search_opts.case_sensitive ? "ide-search-opt active" : "ide-search-opt");
    }
    if (pane->search_word_btn) {
        wui_tk_widget_set_class(wui_tk_button_widget(pane->search_word_btn),
                                ide->search_opts.whole_word ? "ide-search-opt active" : "ide-search-opt");
    }
    if (pane->search_regex_btn) {
        wui_tk_widget_set_class(wui_tk_button_widget(pane->search_regex_btn),
                                ide->search_opts.regex ? "ide-search-opt active" : "ide-search-opt");
    }
    if (pane->search_replace_toggle_btn) {
        wsap_icon_set_button(ide->icon_cache, pane->search_replace_toggle_btn,
                             pane->buffer_replace_open ? WSAP_ICON_CHEVRON_DOWN : WSAP_ICON_CHEVRON_RIGHT);
        wui_tk_widget_set_class(wui_tk_button_widget(pane->search_replace_toggle_btn),
                                pane->buffer_replace_open ? "ide-icon-btn active" : "ide-icon-btn");
    }
    if (pane->replace_row) {
        wui_tk_widget_set_hidden(pane->replace_row, !pane->buffer_replace_open);
    }
}

static void set_search_count_text(wsap_pane *pane, size_t active, size_t count,
                                  const char *query, const char *err)
{
    if (!pane || !pane->search_count_lbl) return;
    char buf[64];
    if (err && err[0]) {
        snprintf(buf, sizeof(buf), "Invalid regex");
    } else if (!query || !query[0]) {
        buf[0] = '\0';
    } else if (count == 0u) {
        snprintf(buf, sizeof(buf), "No results");
    } else {
        snprintf(buf, sizeof(buf), "%zu of %zu", active + 1u, count);
    }
    wui_tk_label_set_text(pane->search_count_lbl, buf);
}

void wsap_ide_pane_update_search(wsap_ide *ide, wsap_pane *pane)
{
    if (!ide) return;
    if (!pane) pane = ide->active_pane;
    if (!pane || !find_pane_node(ide->pane_root, pane)) return;
    wsap_editor_view *ev = pane_active_editor(pane);
    sync_search_opt_classes(ide, pane);
    if (!ev || !ev->doc) {
        set_search_count_text(pane, 0u, 0u, ide->buffer_search_query, NULL);
        return;
    }
    if (!ide->buffer_search_query[0]) {
        wsap_editor_view_set_matches(ev, NULL, 0u, 0u);
        set_search_count_text(pane, 0u, 0u, "", NULL);
        return;
    }
    size_t len = 0u;
    char *all = editor_text_dup(editor_document_text(ev->doc), &len);
    if (!all) return;
    wsap_search_match *matches = NULL;
    size_t count = 0u;
    char err[128] = { 0 };
    bool ok = wsap_search_buffer(all, len, ide->buffer_search_query, &ide->search_opts,
                                 &matches, &count, err, sizeof(err));
    free(all);
    if (!ok) {
        wsap_editor_view_set_matches(ev, NULL, 0u, 0u);
        set_search_count_text(pane, 0u, 0u, ide->buffer_search_query, err);
        return;
    }
    size_t active = 0u;
    if (count > 0u) {
        const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
        uint64_t anchor = pc ? pc->head : 0u;
        for (size_t i = 0u; i < count; i++) {
            if (matches[i].start >= anchor) {
                active = i;
                break;
            }
        }
    }
    wsap_editor_view_set_matches(ev, matches, count, active);
    set_search_count_text(pane, active, count, ide->buffer_search_query, NULL);
    free(matches);
}

void wsap_ide_pane_search_step(wsap_ide *ide, wsap_pane *pane, int delta)
{
    if (!ide) return;
    if (!pane) pane = ide->active_pane;
    if (!pane || !find_pane_node(ide->pane_root, pane)) return;
    wsap_editor_view *ev = pane_active_editor(pane);
    if (!ev || !ev->doc || !ide->buffer_search_query[0]) {
        set_search_count_text(pane, 0u, 0u, ide->buffer_search_query, NULL);
        return;
    }
    size_t len = 0u;
    char *all = editor_text_dup(editor_document_text(ev->doc), &len);
    if (!all) return;
    wsap_search_match *matches = NULL;
    size_t count = 0u;
    char err[128] = { 0 };
    bool ok = wsap_search_buffer(all, len, ide->buffer_search_query, &ide->search_opts,
                                 &matches, &count, err, sizeof(err));
    free(all);
    if (!ok) {
        wsap_editor_view_set_matches(ev, NULL, 0u, 0u);
        set_search_count_text(pane, 0u, 0u, ide->buffer_search_query, err);
        return;
    }
    if (count == 0u) {
        wsap_editor_view_set_matches(ev, NULL, 0u, 0u);
        set_search_count_text(pane, 0u, 0u, ide->buffer_search_query, NULL);
        return;
    }
    size_t active = ev->search_active_index < count ? ev->search_active_index : 0u;
    int step = delta >= 0 ? 1 : -1;
    active = (active + count + (size_t)step) % count;
    wsap_cursors_set(&ev->cursors, matches[active].start, matches[active].end);
    wsap_editor_view_scroll_to_caret(ev);
    wsap_editor_view_set_matches(ev, matches, count, active);
    set_search_count_text(pane, active, count, ide->buffer_search_query, NULL);
    free(matches);
}

static void pane_search_replace_one(wsap_ide *ide, wsap_pane *pane)
{
    wsap_editor_view *ev = pane_active_editor(pane);
    if (!ev || !ev->doc || !ide->buffer_search_query[0]) return;
    if (ev->read_only) {
        wsap_ide_show_toast(ide, "Buffer is read-only", NULL);
        return;
    }
    size_t len = 0u;
    char *all = editor_text_dup(editor_document_text(ev->doc), &len);
    if (!all) return;
    const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
    size_t from = pc ? (size_t)(pc->head < pc->anchor ? pc->head : pc->anchor) : 0u;
    size_t out_len = 0u;
    bool replaced = false;
    char err[128] = { 0 };
    char *next = wsap_search_replace_one(all, len, ide->buffer_search_query,
                                         ide->buffer_replace_query, &ide->search_opts,
                                         from, &out_len, &replaced, err, sizeof(err));
    if (!next && !err[0]) {
        free(all);
        return;
    }
    if (err[0]) {
        free(all);
        free(next);
        set_search_count_text(pane, 0u, 0u, ide->buffer_search_query, err);
        return;
    }
    if (!replaced && from > 0u) {
        free(next);
        next = wsap_search_replace_one(all, len, ide->buffer_search_query,
                                       ide->buffer_replace_query, &ide->search_opts,
                                       0u, &out_len, &replaced, err, sizeof(err));
    }
    free(all);
    if (replaced && next) {
        editor_document_break_undo(ev->doc);
        editor_document_replace(ev->doc, 0u, (uint64_t)len, next, out_len);
        wsap_editor_view_notify_change(ev);
        wui_tk_widget_invalidate_flags(&ev->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    }
    free(next);
    wsap_ide_pane_update_search(ide, pane);
}

static void pane_search_replace_all(wsap_ide *ide, wsap_pane *pane)
{
    wsap_editor_view *ev = pane_active_editor(pane);
    if (!ev || !ev->doc || !ide->buffer_search_query[0]) return;
    if (ev->read_only) {
        wsap_ide_show_toast(ide, "Buffer is read-only", NULL);
        return;
    }
    size_t len = 0u;
    char *all = editor_text_dup(editor_document_text(ev->doc), &len);
    if (!all) return;
    size_t out_len = 0u;
    size_t nrep = 0u;
    char err[128] = { 0 };
    char *next = wsap_search_replace_all(all, len, ide->buffer_search_query,
                                         ide->buffer_replace_query, &ide->search_opts,
                                         &out_len, &nrep, err, sizeof(err));
    free(all);
    if (!next || err[0]) {
        free(next);
        set_search_count_text(pane, 0u, 0u, ide->buffer_search_query, err);
        return;
    }
    if (nrep > 0u) {
        editor_document_break_undo(ev->doc);
        editor_document_replace(ev->doc, 0u, (uint64_t)len, next, out_len);
        wsap_editor_view_notify_change(ev);
        wui_tk_widget_invalidate_flags(&ev->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    }
    free(next);
    wsap_ide_pane_update_search(ide, pane);
    char msg[64];
    snprintf(msg, sizeof(msg), "Replaced %zu occurrence%s", nrep, nrep == 1u ? "" : "s");
    wsap_ide_show_toast(ide, msg, NULL);
}

static void show_buffer_search(wsap_ide *ide, wsap_pane *pane)
{
    if (!pane->search_bar) {
        wsap_ide_rebuild_panes(ide);
    }
    if (pane->search_bar) {
        wui_tk_widget_set_hidden(pane->search_bar, false);
    }
    if (pane->search_input) {
        wui_tk_input_set_text(pane->search_input, ide->buffer_search_query);
    }
    if (pane->replace_input) {
        wui_tk_input_set_text(pane->replace_input, ide->buffer_replace_query);
    }
    sync_search_opt_classes(ide, pane);
    wsap_ide_pane_update_search(ide, pane);
}

static void sync_vim_search(wsap_ide *ide, enum wsap_vim_action_kind action)
{
    wsap_pane *pane = ide->active_pane;
    wsap_editor_view *ev = pane_active_editor(pane);
    if (!ev || !ev->vim || !ev->vim->last_search) return;
    const char *query = ev->vim->last_search;
    bool whole = ev->vim->last_search_whole_word;
    if (action == WSAP_VIM_ACT_REPEAT_SEARCH && ev->search_match_count &&
        ev->search_revision == editor_document_revision(ev->doc) &&
        ide->search_opts.case_sensitive && !ide->search_opts.regex &&
        ide->search_opts.whole_word == whole && !strcmp(ide->buffer_search_query, query)) {
        /* n and N already moved the caret. Only the counter and current highlight change. */
        uint64_t offset = tab_caret(wsap_ide_active_tab(ide));
        size_t lo = 0, hi = ev->search_match_count;
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            if (ev->search_matches[mid].start < offset) lo = mid + 1;
            else hi = mid;
        }
        if (lo < ev->search_match_count && ev->search_matches[lo].start == offset) {
            ev->search_active_index = lo;
            set_search_count_text(pane, lo, ev->search_match_count, query, NULL);
            return;
        }
    }
    if (!wsap_ide_set_buffer_query(ide, query)) return;
    ide->search_opts = (wsap_search_options){ .case_sensitive = true, .whole_word = whole };
    if (action == WSAP_VIM_ACT_WORD_SEARCH) {
        pane->buffer_search_open = true;
        pane->buffer_replace_open = false;
        wsap_search_history_push(&ide->search_history, query);
    }
    /* Leave focus in the editor for normal-mode keys. Cmd+F focuses the field. */
    if (pane->buffer_search_open) show_buffer_search(ide, pane);
    else wsap_ide_pane_update_search(ide, pane);
}

void wsap_ide_pane_set_search_open(wsap_ide *ide, wsap_pane *pane,
                                   bool open, bool show_replace,
                                   bool focus_replace)
{
    if (!ide) return;
    if (!pane) pane = ide->active_pane;
    if (!pane || !find_pane_node(ide->pane_root, pane) || !pane->tab_count) return;

    pane->buffer_search_open = open;
    pane->buffer_replace_open = open && show_replace;
    ide->focused_dock = -1;
    if (!open) {
        if (pane->search_bar) {
            wui_tk_widget_set_hidden(pane->search_bar, true);
        }
        ide->focus_part = WSAP_FOCUS_EDITOR;
        wsap_editor_view *ev = pane_active_editor(pane);
        if (ev) {
            wsap_editor_view_set_matches(ev, NULL, 0, 0);
            wui_tk_widget_focus(&ev->widget);
        }
        return;
    }

    show_buffer_search(ide, pane);
    ide->focus_part = WSAP_FOCUS_BUFFER_SEARCH;
    if (focus_replace && pane->buffer_replace_open && pane->replace_input) {
        wui_tk_widget_focus(wui_tk_input_widget(pane->replace_input));
    } else if (pane->search_input) {
        wui_tk_widget_focus(wui_tk_input_widget(pane->search_input));
        wui_tk_input_select_all(pane->search_input);
    }
}

static void pane_search_input_change_cb(wui_tk_input *in, void *ud)
{
    pane_search_ctx *ctx = ud;
    if (!ctx || !ctx->ide || !ctx->pane || !find_pane_node(ctx->ide->pane_root, ctx->pane)) return;
    const char *txt = wui_tk_input_text(in);
    if (!wsap_ide_set_buffer_query(ctx->ide, txt ? txt : "")) return;
    wsap_ide_pane_update_search(ctx->ide, ctx->pane);
}

static void pane_replace_input_change_cb(wui_tk_input *in, void *ud)
{
    pane_search_ctx *ctx = ud;
    if (!ctx || !ctx->ide || !ctx->pane) return;
    const char *txt = wui_tk_input_text(in);
    snprintf(ctx->ide->buffer_replace_query, sizeof(ctx->ide->buffer_replace_query),
             "%s", txt ? txt : "");
}

static bool pane_search_key_cb(wui_tk_widget *w, const wui_tk_ui_event *ev, void *ud)
{
    (void)w;
    pane_search_ctx *ctx = ud;
    if (!ctx || !ctx->ide || !ctx->pane || !ev || ev->kind != WUI_TK_EVENT_KEY ||
        !ev->data.key.pressed) {
        return false;
    }
    if (!find_pane_node(ctx->ide->pane_root, ctx->pane)) return false;
    const wui_tk_key_event *k = &ev->data.key;
    if (k->key == WUI_TK_UI_KEY_ESCAPE) {
        wsap_ide_pane_set_search_open(ctx->ide, ctx->pane, false, false, false);
        return true;
    }
    if (k->key == WUI_TK_UI_KEY_ENTER || k->key == WUI_TK_UI_KEY_KP_ENTER) {
        if (ctx->action == 8) {
            pane_search_replace_one(ctx->ide, ctx->pane);
        } else {
            if (ctx->ide->buffer_search_query[0]) {
                wsap_search_history_push(&ctx->ide->search_history, ctx->ide->buffer_search_query);
            }
            wsap_ide_pane_search_step(ctx->ide, ctx->pane,
                                      (k->mods & WUI_TK_UI_MOD_SHIFT) ? -1 : 1);
        }
        return true;
    }
    return false;
}

static void pane_search_btn_cb(wui_tk_button *button, void *ud)
{
    (void)button;
    pane_search_ctx *ctx = ud;
    if (!find_pane_node(ctx->ide->pane_root, ctx->pane)) return;
    wsap_ide *ide = ctx->ide;
    wsap_pane *pane = ctx->pane;
    switch (ctx->action) {
    case 1:
        pane->buffer_replace_open = !pane->buffer_replace_open;
        sync_search_opt_classes(ide, pane);
        if (pane->buffer_replace_open && pane->replace_input) {
            wui_tk_widget_focus(wui_tk_input_widget(pane->replace_input));
        }
        break;
    case 2:
        ide->search_opts.case_sensitive = !ide->search_opts.case_sensitive;
        wsap_ide_pane_update_search(ide, pane);
        break;
    case 3:
        ide->search_opts.whole_word = !ide->search_opts.whole_word;
        wsap_ide_pane_update_search(ide, pane);
        break;
    case 4:
        ide->search_opts.regex = !ide->search_opts.regex;
        wsap_ide_pane_update_search(ide, pane);
        break;
    case 5:
        wsap_ide_pane_search_step(ide, pane, -1);
        break;
    case 6:
        wsap_ide_pane_search_step(ide, pane, 1);
        break;
    case 7:
        wsap_ide_pane_set_search_open(ide, pane, false, false, false);
        break;
    case 8:
        pane_search_replace_one(ide, pane);
        break;
    case 9:
        pane_search_replace_all(ide, pane);
        break;
    }
}

static wui_tk_button *add_search_btn(wsap_ide *ide, wsap_pane *pane, wui_tk_widget *row,
                                     const char *label, const char *tip, int action,
                                     wsap_icon_id icon)
{
    wui_tk_button *button = wui_tk_button_new(row, label);
    if (!button) return NULL;
    wui_tk_widget *widget = wui_tk_button_widget(button);
    const char *cls = action >= 2 && action <= 4 ? "ide-search-opt" :
                      icon != WSAP_ICON_NONE ? "ide-icon-btn" : "ide-btn-compact";
    wui_tk_widget_set_class(widget, cls);
    wsap_icon_set_button(ide->icon_cache, button, icon);
    if (tip) wui_tk_widget_set_tooltip(widget, tip);
    pane_search_ctx *ctx = malloc(sizeof(*ctx));
    if (!ctx) {
        wui_tk_widget_destroy(widget);
        return NULL;
    }
    *ctx = (pane_search_ctx){ ide, pane, action };
    wui_tk_button_on_click(button, pane_search_btn_cb, ctx);
    wui_tk_widget_set_destroy_observer(widget, free_widget_context, ctx);
    return button;
}

static void build_pane_search_bar(wsap_ide *ide, wsap_pane *pane, wui_tk_widget *col)
{
    wui_tk_widget *bar = wui_tk_column_new(col);
    if (!bar) return;
    wui_tk_widget_set_class(bar, "ide-search-bar ide-buffer-search");
    wui_tk_widget_set_hidden(bar, !pane->buffer_search_open);
    pane->search_bar = bar;

    wui_tk_widget *find_row = wui_tk_row_new(bar);
    wui_tk_widget_set_class(find_row, "ide-search-row");
    pane->search_replace_toggle_btn = add_search_btn(
        ide, pane, find_row, "Toggle Replace", NULL, 1, WSAP_ICON_CHEVRON_RIGHT);

    wui_tk_input *sin = wui_tk_input_new(find_row, ide->buffer_search_query);
    pane->search_input = sin;
    if (sin) {
        wui_tk_input_set_placeholder(sin, "Find");
        pane_search_ctx *sctx = calloc(1u, sizeof(*sctx));
        if (sctx) {
            sctx->ide = ide;
            sctx->pane = pane;
            sctx->action = 0;
            wui_tk_input_on_change(sin, pane_search_input_change_cb, sctx);
            wui_tk_widget_set_key_capture(wui_tk_input_widget(sin), pane_search_key_cb, sctx);
            wui_tk_widget_set_destroy_observer(wui_tk_input_widget(sin), free_widget_context, sctx);
        }
    }

    pane->search_case_btn = add_search_btn(ide, pane, find_row, "Aa", "Match Case", 2, WSAP_ICON_CASE_SENSITIVE);
    pane->search_word_btn = add_search_btn(ide, pane, find_row, "ab", "Whole Word", 3, WSAP_ICON_WHOLE_WORD);
    pane->search_regex_btn = add_search_btn(ide, pane, find_row, ".*", "Use Regular Expression", 4, WSAP_ICON_REGEX);

    pane->search_count_lbl = wui_tk_label_new(find_row, "");
    if (pane->search_count_lbl) {
        wui_tk_widget_set_class(wui_tk_label_widget(pane->search_count_lbl), "ide-search-count");
    }
    add_search_btn(ide, pane, find_row, "Previous Match (Shift+Enter)", NULL, 5, WSAP_ICON_ARROW_UP);
    add_search_btn(ide, pane, find_row, "Next Match (Enter)", NULL, 6, WSAP_ICON_ARROW_DOWN);
    add_search_btn(ide, pane, find_row, "Close (Escape)", NULL, 7, WSAP_ICON_CLOSE);

    wui_tk_widget *rep_row = wui_tk_row_new(bar);
    wui_tk_widget_set_class(rep_row, "ide-search-row");
    wui_tk_widget_set_hidden(rep_row, !pane->buffer_replace_open);
    pane->replace_row = rep_row;

    wui_tk_input *rin = wui_tk_input_new(rep_row, ide->buffer_replace_query);
    pane->replace_input = rin;
    if (rin) {
        wui_tk_input_set_placeholder(rin, "Replace");
        pane_search_ctx *rctx = calloc(1u, sizeof(*rctx));
        if (rctx) {
            rctx->ide = ide;
            rctx->pane = pane;
            rctx->action = 8;
            wui_tk_input_on_change(rin, pane_replace_input_change_cb, rctx);
            wui_tk_widget_set_key_capture(wui_tk_input_widget(rin), pane_search_key_cb, rctx);
            wui_tk_widget_set_destroy_observer(wui_tk_input_widget(rin), free_widget_context, rctx);
        }
    }
    add_search_btn(ide, pane, rep_row, "Replace", "Replace Match", 8, WSAP_ICON_NONE);
    add_search_btn(ide, pane, rep_row, "Replace All", "Replace All Matches", 9, WSAP_ICON_NONE);
    sync_search_opt_classes(ide, pane);
}

static wsap_pane *pane_for_content(const wsap_pane_node *node, const wui_tk_widget *widget)
{
    if (!node) return NULL;
    if (node->pane) {
        return tab_widget(pane_active_tab(node->pane)) == widget ? node->pane : NULL;
    }
    wsap_pane *pane = pane_for_content(node->first, widget);
    return pane ? pane : pane_for_content(node->second, widget);
}

static bool pane_content_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *event, void *ud)
{
    if (event->kind != WUI_TK_EVENT_FOCUS_IN) return false;
    wsap_ide *ide = ud;
    wsap_pane *pane = pane_for_content(ide->pane_root, widget);
    if (!pane) return false;

    /* Text goes directly to the widget, but root shortcuts use the active pane.
     * Sync them on focus without rebuilding the tree under the pointer. */
    ide->focused_dock = -1;
    ide->focus_part = tab_focus_part(pane_active_tab(pane));
    if (ide->active_pane != pane) {
        ide->active_pane = pane;
        wsap_ide_update_title(ide);
        wsap_ide_update_statusbar(ide);
        wsap_ide_mark_session_dirty(ide);
    }
    return false;
}

static wui_tk_widget *build_pane_tree(wsap_ide *ide, wsap_pane_node *node,
                                      size_t *pane_counter)
{
    if (!node) return NULL;
    if (!node->pane) {
        bool vert = (node->dir == WSAP_SPLIT_VERTICAL);
        wui_tk_widget *split = vert ? wui_tk_column_new(NULL) : wui_tk_row_new(NULL);
        wui_tk_widget_set_class(split, vert ? "ide-pane-col" : "ide-pane-row");
        wui_tk_widget *c1 = build_pane_tree(ide, node->first, pane_counter);
        wui_tk_widget *sash = wui_tk_row_new(NULL);
        wui_tk_widget_set_class(sash, vert ? "ide-split-sash-v" : "ide-split-sash-h");
        wui_tk_widget *c2 = build_pane_tree(ide, node->second, pane_counter);
        if (c1) {
            if (node->ratio >= 0.15f && node->ratio <= 0.85f && ide->panes_host) {
                wui_tk_rect2i hb = wui_tk_widget_bounds(ide->panes_host);
                int total = (vert ? hb.height : hb.width) - wui_tk_widget_px(ide->panes_host, 4);
                if (total > wui_tk_widget_px(ide->panes_host, 160) && node->ratio != 0.5f) {
                    int px = (int)((float)total * node->ratio);
                    wui_tk_widget_set_fixed_size_px(c1,
                        vert ? (wui_tk_vec2i){ 0, px } : (wui_tk_vec2i){ px, 0 });
                }
            }
            wui_tk_widget_add_child(split, c1);
        }
        if (sash && c1 && c2) {
            split_sash_ctx *sc = calloc(1u, sizeof(*sc));
            if (sc) {
                sc->ide = ide;
                sc->node = node;
                sc->parent_split = split;
                sc->first_w = c1;
                wui_tk_widget_set_keeps_press_focus(sash, true);
                wui_tk_widget_set_event_handler(sash, split_sash_event_cb, sc);
                wui_tk_widget_set_destroy_observer(sash, free_widget_context, sc);
            }
            wui_tk_widget_add_child(split, sash);
        } else if (sash) {
            wui_tk_widget_destroy(sash);
        }
        if (c2) wui_tk_widget_add_child(split, c2);
        return split;
    }

    wsap_pane *p = node->pane;
    if (!p->tab_count) {
        /* The last leaf is only an insertion and drop target, not a visible pane. */
        p->root = ide->panes_host;
        return wsap_project_root_count(ide->project) ? NULL : wsap_panels_build_welcome_view(ide);
    }
    size_t p_idx = (*pane_counter)++;
    wui_tk_widget *col = wui_tk_column_new(NULL);
    wui_tk_widget_set_class(col, "ide-pane");
    p->root = col;

    wui_tk_widget *tabbar = wui_tk_row_new(col);
    wui_tk_widget_set_class(tabbar, "ide-pane-tabs");
    p->tabbar_scroll_remainder = 0.0f;
    wui_tk_widget_set_event_handler(tabbar, wsap_tabbar_scroll_event, &p->tabbar_scroll_remainder);
    p->tabbar = tabbar;

    for (size_t ti = 0u; ti < p->tab_count; ti++) {
        wsap_tab *t = p->tabs[ti];
        wui_tk_widget *chip = wui_tk_row_new(tabbar);
        wui_tk_widget_set_class(chip, ti == p->active_index ? "ide-tab active" : "ide-tab");
        if (t->path && t->path[0]) {
            wui_tk_widget_set_tooltip(chip, t->path);
        }
        pane_tab_ctx *ctx = malloc(sizeof(*ctx));
        if (ctx) {
            ctx->ide = ide;
            ctx->p_idx = p_idx;
            ctx->t_idx = ti;
            wui_tk_widget_set_event_handler(chip, pane_tab_event_cb, ctx);
            wui_tk_widget_set_destroy_observer(chip, free_widget_context, ctx);
        }
        wui_tk_color tcol;
        wsap_icon_id tid = wsap_special_tab_icon(ide->theme, t->kind, &tcol);
        if (tid != WSAP_ICON_NONE) {
            wsap_icon_add_widget(ide->icon_cache, chip, tid, tcol, 16u, "ide-tab-icon");
        } else {
            wsap_icon_add_file(ide->icon_cache, ide->theme, chip,
                               t->path ? t->path : (t->title ? t->title : ""),
                               16u, "ide-tab-icon");
        }
        if (t->pinned) {
            add_inline_icon(ide, chip, WSAP_ICON_PINNED, ide->theme->fg_muted,
                            16u, "ide-tab-icon", "[P]");
            wui_tk_widget_set_accessible_description(chip, "Pinned tab");
        }
        wui_tk_label_new(chip, t->title ? t->title : "Untitled");

        bool dirty = tab_is_dirty(t);
        wui_tk_widget *dot = dirty_dot_new(ide, chip);
        if (dot) {
            wui_tk_widget_set_tooltip(dot, "Unsaved changes");
            wui_tk_widget_set_hidden(dot, !dirty);
        }
        t->dirty_dot = dot;
        t->shown_dirty = dirty;

        if (!ctx) continue;
        wui_tk_button *cb = wui_tk_button_new(chip, "Close Tab");
        if (!cb) continue;
        wsap_icon_set_button(ide->icon_cache, cb, WSAP_ICON_CLOSE);
        wui_tk_widget_set_class(wui_tk_button_widget(cb), "ide-tab-close");
        /* The parent owns ctx and receives unhandled middle and secondary presses. */
        wui_tk_button_on_click(cb, pane_tab_close_click, ctx);
    }

    if (p->tab_count > 0u) {
        size_t idx = p->active_index < p->tab_count ? p->active_index : 0u;
        wsap_tab *act = p->tabs[idx];
        if (act && act->path && act->path[0]) {
            build_pane_breadcrumbs(ide, col, act->path);
        }
    }

    build_pane_search_bar(ide, p, col);

    wui_tk_widget *host = wui_tk_column_new(col);
    wui_tk_widget_set_class(host, "ide-pane-content");
    p->content_host = host;

    wsap_tab *tab = pane_active_tab(p);
    wui_tk_widget *w = tab_widget(tab);
    if (w) {
        if (w->parent) wui_tk_widget_remove_child(w->parent, w);
        if (tab->editor || tab->term_view) {
            wui_tk_widget_set_event_handler(w, pane_content_event_cb, ide);
        }
        wui_tk_widget_add_child(host, w);
    }
    return col;
}

void wsap_ide_rebuild_panes(wsap_ide *ide)
{
    if (!ide) return;
    ide->pane_root = prune_empty_splits(ide, ide->pane_root);
    if (!ide->panes_host) return;
    /* Detach live tab widgets so destroying layout wrappers preserves open buffers. */
    wsap_pane *panes[32];
    size_t count = 0u;
    collect_panes(ide->pane_root, panes, 32u, &count);
    for (size_t pi = 0u; pi < count; pi++) {
        for (size_t ti = 0u; ti < panes[pi]->tab_count; ti++) {
            panes[pi]->tabs[ti]->dirty_dot = NULL;
            detach_tab_widget(panes[pi]->tabs[ti]);
        }
    }
    wsap_ui_clear_children(ide->panes_host);
    size_t counter = 0u;
    wui_tk_widget *tree = build_pane_tree(ide, ide->pane_root, &counter);
    if (tree) wui_tk_widget_add_child(ide->panes_host, tree);
    for (size_t pi = 0u; pi < count; pi++) {
        if (panes[pi]->buffer_search_open) {
            wsap_ide_pane_update_search(ide, panes[pi]);
        }
    }
    /* Focus after attaching to panes_host so the widget already belongs to the surface. */
    if (ide->modal_kind == WSAP_MODAL_NONE) {
        if (ide->focus_part == WSAP_FOCUS_BUFFER_SEARCH &&
            ide->active_pane && ide->active_pane->buffer_search_open &&
            ide->active_pane->search_input) {
            wui_tk_widget_focus(wui_tk_input_widget(ide->active_pane->search_input));
        } else {
            wsap_tab *active = wsap_ide_active_tab(ide);
            if (tab_widget(active)) {
                wsap_ide_focus_active_content(ide);
            } else if (!active && !wui_tk_surface_focused(wui_tk_widget_surface(ide->ui_root))) {
                ide->focused_dock = -1;
                ide->focus_part = WSAP_FOCUS_EDITOR;
                wui_tk_widget_focus(ide->ui_root);
            }
        }
    }
}

static bool root_action_cb(wui_tk_widget *source, const wui_tk_action *action, void *ud)
{
    (void)source;
    wsap_ide *ide = ud;
    if (!action || action->kind != WUI_TK_ACTION_ACTIVATE) return false;
    if (action->id >= 1 && action->id < (int32_t)WSAP_ACT_COUNT) {
        return wsap_dispatch_action(ide, (wsap_action_id)action->id, NULL);
    }
    return false;
}

/* Each window retains a focused widget while inactive. Restore the context of
 * the receiving surface even when switching windows didn't send FOCUS_IN. */
static void sync_shortcut_focus(wsap_ide *ide, wui_tk_widget *root)
{
    if (root != ide->ui_root) {
        for (int dock = WSAP_DOCK_COUNT; dock < WSAP_DOCK_CAP; ++dock) {
            if (dock_widget_for(ide, dock) == root && wsap_dock_is_open(ide, dock)) {
                set_dock_focus(ide, dock);
                return;
            }
        }
        return;
    }
    wui_tk_widget *focus = wui_tk_surface_focused(wui_tk_widget_surface(root));
    for (wui_tk_widget *w = focus; w && w != root; w = w->parent) {
        for (int dock = 0; dock < WSAP_DOCK_COUNT; ++dock) {
            if (dock_widget_for(ide, dock) == w && wsap_dock_is_open(ide, dock)) {
                set_dock_focus(ide, dock);
                return;
            }
        }
    }
    if (ide->focused_dock >= 0) {
        ide->focused_dock = -1;
        wsap_pane *pane = ide->active_pane;
        wui_tk_input *input = focus ? wui_tk_input_of(focus) : NULL;
        if (input && pane && (input == pane->search_input || input == pane->replace_input))
            ide->focus_part = WSAP_FOCUS_BUFFER_SEARCH;
        else ide->focus_part = tab_focus_part(wsap_ide_active_tab(ide));
    }
}

static bool root_key_capture_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide || !ev || ev->kind != WUI_TK_EVENT_KEY || !ev->data.key.pressed) {
        return false;
    }
    const wui_tk_key_event *k = &ev->data.key;
    fps_note_input_event(ide);
    if (ide->dnd && wsap_dnd_is_active(ide->dnd) && k->key == WUI_TK_UI_KEY_ESCAPE) {
        if (widget) {
            wui_tk_widget_release_pointer(widget);
            if (widget->impl.surface) {
                wui_tk_surface_request_frame(widget->impl.surface);
            }
        }
        wsap_dnd_cancel(ide->dnd, ev->time_ms);
        return true;
    }
    if (ide->modal_kind != WSAP_MODAL_NONE) {
        return false;
    }
    if (k->mods & (WUI_TK_UI_MOD_CTRL | WUI_TK_UI_MOD_ALT | WUI_TK_UI_MOD_SUPER))
        sync_shortcut_focus(ide, widget);
    if (ide->focus_part == WSAP_FOCUS_TERMINAL && ide->pending_count == 0u &&
        (k->mods & WUI_TK_UI_MOD_CTRL) != 0u &&
        (k->mods & (WUI_TK_UI_MOD_ALT | WUI_TK_UI_MOD_SUPER)) == 0u) {
        uint32_t cp = k->text;
        if (cp < 0x20u && k->keycode >= 0x20u && k->keycode <= 0x10FFFFu) {
            cp = k->keycode;
        }
        bool is_f = (cp == 'f' || cp == 'F');
        bool is_shift = (k->mods & WUI_TK_UI_MOD_SHIFT) != 0u;
        wsap_terminal_view *tv = wsap_ide_active_term_view(ide);
        if (tv && is_f && (is_shift || tv->search_open)) {
            return false;
        }
    }
    if (ide->settings.vim_mode && ide->focus_part == WSAP_FOCUS_EDITOR &&
        ide->pending_count == 0u &&
        (k->mods & WUI_TK_UI_MOD_CTRL) != 0u &&
        (k->mods & (WUI_TK_UI_MOD_SHIFT | WUI_TK_UI_MOD_ALT | WUI_TK_UI_MOD_SUPER)) == 0u) {
        uint32_t cp = k->text;
        if (cp < 0x20u && k->keycode >= 0x20u && k->keycode <= 0x10FFFFu) {
            cp = k->keycode;
        }
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && (cp == 'r' || cp == 'R')) {
            return false;
        }
    }
    bool is_fn = (k->key >= WUI_TK_UI_KEY_F1 && k->key <= WUI_TK_UI_KEY_F12);
    /* Route modified shortcuts, function keys, or pending chord continuations through the keymap engine. */
    if (ide->pending_count > 0u || is_fn ||
        (k->mods & (WUI_TK_UI_MOD_CTRL | WUI_TK_UI_MOD_ALT | WUI_TK_UI_MOD_SUPER)) != 0u) {
        return wsap_ide_handle_key(ide, k);
    }
    return false;
}

static int hex_digit_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool decode_drop_path_line(const char *line, size_t len, char *out, size_t cap)
{
    if (!line || !out || cap == 0u) return false;
    while (len > 0u && (line[len - 1u] == '\r' || line[len - 1u] == ' ' || line[len - 1u] == '\t')) {
        len--;
    }
    while (len > 0u && (*line == ' ' || *line == '\t')) {
        line++;
        len--;
    }
    if (len == 0u || line[0] == '#') return false;

    const char *src = line;
    size_t slen = len;
    if (slen >= 7u && strncasecmp(src, "file://", 7u) == 0) {
        src += 7u;
        slen -= 7u;
        if (slen >= 9u && strncasecmp(src, "localhost", 9u) == 0 &&
            (slen == 9u || src[9] == '/')) {
            src += 9u;
            slen -= 9u;
        }
    } else if (src[0] != '/') {
        return false;
    }

    size_t oi = 0u;
    for (size_t i = 0u; i < slen && oi + 1u < cap; i++) {
        if (src[i] == '%' && i + 2u < slen) {
            int hi = hex_digit_val(src[i + 1u]);
            int lo = hex_digit_val(src[i + 2u]);
            if (hi >= 0 && lo >= 0) {
                out[oi++] = (char)((hi << 4) | lo);
                i += 2u;
                continue;
            }
        }
        out[oi++] = src[i];
    }
    out[oi] = '\0';
    return oi > 0u && out[0] == '/';
}

static void handle_os_drop_files(wsap_ide *ide, wui_tk_str payload, wui_tk_vec2i pos)
{
    if (!ide || !payload.data || payload.len == 0u) return;

    wsap_pane *target_pane = ide->active_pane;
    wsap_dnd_target_kind target_zone = WSAP_DND_TARGET_PANE_CENTER;
    wsap_pane *panes[32];
    size_t pcount = 0u;
    collect_panes(ide->pane_root, panes, 32u, &pcount);
    for (size_t pi = 0u; pi < pcount; pi++) {
        wsap_pane *p = panes[pi];
        if (!p->root) continue;
        wui_tk_rect2i pr = wui_tk_widget_bounds(p->root);
        if (!rect_contains_pt(pr, pos)) continue;
        target_pane = p;
        if (!p->tab_count || (p->tabbar && rect_contains_pt(wui_tk_widget_bounds(p->tabbar), pos))) {
            target_zone = WSAP_DND_TARGET_PANE_CENTER;
        } else {
            wui_tk_rect2i body = pr;
            if (p->tabbar) {
                wui_tk_rect2i tb = wui_tk_widget_bounds(p->tabbar);
                int32_t top = tb.y + tb.height;
                if (top > body.y && top < body.y + body.height) {
                    body.height = (body.y + body.height) - top;
                    body.y = top;
                }
            }
            wsap_dnd_target_kind z = wsap_dnd_compute_pane_zone(body, pos, NULL);
            if (z != WSAP_DND_TARGET_NONE) target_zone = z;
        }
        break;
    }

    bool first_file = true;
    const char *cur = payload.data;
    const char *end = payload.data + payload.len;
    while (cur < end) {
        const char *nl = memchr(cur, '\n', (size_t)(end - cur));
        size_t llen = nl ? (size_t)(nl - cur) : (size_t)(end - cur);
        char path[PATH_MAX];
        if (decode_drop_path_line(cur, llen, path, sizeof(path))) {
            if (is_dir_path(path)) {
                wsap_ide_open_folder(ide, path);
            } else if (target_pane) {
                wsap_dnd_target_kind zone = first_file ? target_zone : WSAP_DND_TARGET_PANE_CENTER;
                open_file_in_pane(ide, path, target_pane, target_pane->tab_count, zone);
                target_pane = ide->active_pane;
                first_file = false;
            } else {
                wsap_ide_open_file(ide, path, 0u, 0u);
            }
        }
        if (!nl) break;
        cur = nl + 1;
    }
}

static bool root_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide || !ev) return false;
    if (ev->kind == WUI_TK_EVENT_POINTER) {
        fps_note_input_event(ide);
    }

    if (ev->kind == WUI_TK_EVENT_POINTER && ide->show_inspector &&
        ev->data.pointer.kind == WUI_TK_POINTER_MOTION && widget->impl.surface) {
        wui_tk_vec2i pos = ev->data.pointer.pos;
        wui_tk_widget *hit = wui_tk_surface_hit_test(widget->impl.surface, pos);
        if (hit) {
            const char *cls = hit->impl.style_class
                ? hit->impl.style_class
                : (hit->ops && hit->ops->name ? hit->ops->name : "widget");
            const char *tag = hit->impl.style_tag ? hit->impl.style_tag : "";
            bool diff = !ide->inspector_has_target ||
                        strcmp(ide->inspector_class, cls) != 0 ||
                        strcmp(ide->inspector_tag, tag) != 0 ||
                        ide->inspector_bounds.x != hit->bounds.x ||
                        ide->inspector_bounds.y != hit->bounds.y ||
                        ide->inspector_bounds.width != hit->bounds.width ||
                        ide->inspector_bounds.height != hit->bounds.height ||
                        ide->inspector_pseudo != hit->impl.style_pseudo;
            if (diff) {
                ide->inspector_has_target = true;
                size_t clen = strnlen(cls, sizeof(ide->inspector_class) - 1u);
                memcpy(ide->inspector_class, cls, clen);
                ide->inspector_class[clen] = '\0';
                size_t tlen = strnlen(tag, sizeof(ide->inspector_tag) - 1u);
                memcpy(ide->inspector_tag, tag, tlen);
                ide->inspector_tag[tlen] = '\0';
                ide->inspector_bounds = hit->bounds;
                ide->inspector_pseudo = hit->impl.style_pseudo;
                ide->inspector_inval = hit->impl.invalidation;
                ide->inspector_focusable = hit->impl.focusable;
                ide->inspector_hidden = hit->impl.hidden;
                ide->inspector_disabled = hit->impl.disabled;
                ide->inspector_ptr = pos;
                if (ide->dev_overlay_host) {
                    wui_tk_widget_invalidate_flags(ide->dev_overlay_host,
                                                   WUI_TK_WIDGET_INVALIDATE_PAINT);
                }
                wui_tk_surface_request_frame(widget->impl.surface);
            }
        }
    }

    if (ev->kind == WUI_TK_EVENT_CAPTURE_LOST) {
        if (ide->dnd && wsap_dnd_is_tracking(ide->dnd)) {
            wsap_dnd_cancel(ide->dnd, ev->time_ms);
            if (widget->impl.surface) {
                wui_tk_surface_request_frame(widget->impl.surface);
            }
            return true;
        }
        return false;
    }

    if (ev->kind == WUI_TK_EVENT_WINDOW_FOCUS) {
        if (widget == ide->ui_root) ide->window_inactive = !ev->data.window_focused;
        for (int i = 0; i < WSAP_PANEL_COUNT; i++) {
            if (ide->floating[i].root == widget) {
                ide->floating[i].inactive = !ev->data.window_focused;
            }
        }
        if (ev->data.window_focused) {
            if (ide->modal_kind == WSAP_MODAL_NONE) sync_shortcut_focus(ide, widget);
            return false;
        }
        if (ide->dnd && wsap_dnd_is_tracking(ide->dnd)) {
            wui_tk_widget_release_pointer(widget);
            wsap_dnd_cancel(ide->dnd, ev->time_ms);
            if (widget->impl.surface) {
                wui_tk_surface_request_frame(widget->impl.surface);
            }
        }
        return false;
    }

    if (ev->kind == WUI_TK_EVENT_POINTER && ide->dnd && wsap_dnd_is_tracking(ide->dnd)) {
        const wui_tk_pointer_event *p = &ev->data.pointer;
        wui_tk_vec2i pos = wsap_dock_main_point(ide, widget, p->pos);
        ide->dnd->payload.suppress_snap = (p->mods & WUI_TK_UI_MOD_CTRL) != 0;
        if (p->kind == WUI_TK_POINTER_MOTION) {
            bool was_active = wsap_dnd_is_active(ide->dnd);
            bool active = wsap_dnd_pointer_move(ide->dnd, pos, ev->time_ms);
            if (active) {
                if (!was_active && widget) {
                    /* Reassign capture to the persistent root so mid-drag rebuilds cannot drop it. */
                    wui_tk_widget_capture_pointer(widget);
                }
                if (widget != ide->ui_root && ide->window) wui_tk_yasl_window_redraw(ide->window);
                if (widget->impl.surface) {
                    wui_tk_surface_request_frame(widget->impl.surface);
                }
                return true;
            }
            return false;
        }
        if (p->kind == WUI_TK_POINTER_RELEASE && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
            bool consumed = wsap_dnd_pointer_release(ide->dnd, pos, ev->time_ms);
            if (consumed) {
                if (widget) wui_tk_widget_release_pointer(widget);
                if (widget != ide->ui_root && ide->window) wui_tk_yasl_window_redraw(ide->window);
                if (widget->impl.surface) {
                    wui_tk_surface_request_frame(widget->impl.surface);
                }
                return true;
            }
            return false;
        }
    }

    if (ev->kind == WUI_TK_EVENT_DRAG_ENTER || ev->kind == WUI_TK_EVENT_DRAG_OVER) {
        ide->last_os_drag_pos = ev->data.drag.pos;
        ide->has_os_drag_pos = true;
        return true;
    }
    if (ev->kind == WUI_TK_EVENT_DRAG_LEAVE) {
        ide->has_os_drag_pos = false;
        return false;
    }
    if (ev->kind == WUI_TK_EVENT_DROP_FILES) {
        wui_tk_vec2i pos = ide->has_os_drag_pos
            ? ide->last_os_drag_pos
            : (ide->window ? wui_tk_yasl_window_pointer(ide->window).pos : (wui_tk_vec2i){ 0, 0 });
        ide->has_os_drag_pos = false;
        handle_os_drop_files(ide, ev->data.text, pos);
        return true;
    }
    return false;
}

static bool status_pos_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    (void)widget;
    wsap_ide *ide = ud;
    if (!ide || !ev || ev->kind != WUI_TK_EVENT_POINTER) return false;
    const wui_tk_pointer_event *p = &ev->data.pointer;
    if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
        wsap_dispatch_action(ide, WSAP_ACT_GO_TO_LINE_TOGGLE, NULL);
        return true;
    }
    return false;
}

static bool status_indent_menu_cb(wui_tk_widget *src, const wui_tk_action *action, void *ud)
{
    (void)src;
    wsap_ide *ide = ud;
    if (!ide || !action || action->kind != WUI_TK_ACTION_ACTIVATE) return false;
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    switch (action->id) {
    case 1:
        ide->settings.soft_tabs = true;
        if (ev) ev->soft_tabs = true;
        break;
    case 2:
        ide->settings.soft_tabs = false;
        if (ev) ev->soft_tabs = false;
        break;
    case 3:
        ide->settings.tab_size = 2u;
        if (ev) ev->tab_size = 2u;
        break;
    case 4:
        ide->settings.tab_size = 4u;
        if (ev) ev->tab_size = 4u;
        break;
    case 5:
        ide->settings.tab_size = 8u;
        if (ev) ev->tab_size = 8u;
        break;
    default:
        return false;
    }
    if (ev) {
        wui_tk_widget_invalidate_flags(&ev->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    }
    wsap_ide_update_statusbar(ide);
    return true;
}

static bool status_indent_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide || !ev || ev->kind != WUI_TK_EVENT_POINTER) return false;
    const wui_tk_pointer_event *p = &ev->data.pointer;
    if (p->kind != WUI_TK_POINTER_PRESS || p->button != WUI_TK_POINTER_BUTTON_PRIMARY) {
        return false;
    }
    wsap_editor_view *aev = wsap_ide_active_editor(ide);
    bool soft = aev ? aev->soft_tabs : ide->settings.soft_tabs;
    uint32_t sz = aev && aev->tab_size ? aev->tab_size : (ide->settings.tab_size ? ide->settings.tab_size : 4u);
    if (ide->window) {
        wui_tk_menu_item items[] = {
            { "Indent Using Spaces", NULL, 1, soft ? WUI_TK_LIST_ITEM_CHECKED : 0u, "spaces" },
            { "Indent Using Tabs",   NULL, 2, !soft ? WUI_TK_LIST_ITEM_CHECKED : 0u, "tabs" },
            { NULL,                  NULL, 0, WUI_TK_LIST_ITEM_SEPARATOR, NULL },
            { "Tab Size: 2",         NULL, 3, sz == 2u ? WUI_TK_LIST_ITEM_CHECKED : 0u, "sz2" },
            { "Tab Size: 4",         NULL, 4, sz == 4u ? WUI_TK_LIST_ITEM_CHECKED : 0u, "sz4" },
            { "Tab Size: 8",         NULL, 5, sz == 8u ? WUI_TK_LIST_ITEM_CHECKED : 0u, "sz8" },
        };
        wui_tk_rect2i b = wui_tk_widget_bounds(widget);
        wui_tk_yasl_menu_open(ide->window, items, 6, (wui_tk_vec2i){ b.x, b.y },
                              status_indent_menu_cb, NULL, ide);
        return true;
    }
    uint32_t next_sz = (sz == 2u) ? 4u : (sz == 4u ? 8u : 2u);
    ide->settings.tab_size = next_sz;
    if (aev) {
        aev->tab_size = next_sz;
        wui_tk_widget_invalidate_flags(&aev->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    }
    wsap_ide_update_statusbar(ide);
    return true;
}

static bool status_enc_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    (void)widget;
    wsap_ide *ide = ud;
    if (!ide || !ev || ev->kind != WUI_TK_EVENT_POINTER) return false;
    const wui_tk_pointer_event *p = &ev->data.pointer;
    if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
        wsap_dispatch_action(ide, WSAP_ACT_ENCODING_SELECTOR_TOGGLE, NULL);
        return true;
    }
    return false;
}

static bool status_eol_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    (void)widget;
    wsap_ide *ide = ud;
    if (!ide || !ev || ev->kind != WUI_TK_EVENT_POINTER) return false;
    const wui_tk_pointer_event *p = &ev->data.pointer;
    if (p->kind != WUI_TK_POINTER_PRESS || p->button != WUI_TK_POINTER_BUTTON_PRIMARY) {
        return false;
    }
    wsap_editor_view *aev = wsap_ide_active_editor(ide);
    if (!aev || !aev->doc) return false;
    if (aev->read_only) {
        wsap_ide_show_toast(ide, "Buffer is read-only", NULL);
        return true;
    }
    const struct editor_text *text = editor_document_text(aev->doc);
    bool to_crlf = (editor_text_line_ending(text) != EDITOR_LINE_CRLF);
    size_t len = 0u;
    char *all = editor_text_dup(text, &len);
    if (!all) return true;
    if (len == 0u) {
        free(all);
        return true;
    }
    char *conv = malloc(len * 2u + 1u);
    if (!conv) {
        free(all);
        return true;
    }
    size_t out_len = 0u;
    bool changed = false;
    for (size_t i = 0u; i < len; i++) {
        if (all[i] == '\r' && i + 1u < len && all[i + 1u] == '\n') {
            if (to_crlf) {
                conv[out_len++] = '\r';
                conv[out_len++] = '\n';
            } else {
                conv[out_len++] = '\n';
                changed = true;
            }
            i++;
        } else if (all[i] == '\n') {
            if (to_crlf) {
                conv[out_len++] = '\r';
                conv[out_len++] = '\n';
                changed = true;
            } else {
                conv[out_len++] = '\n';
            }
        } else {
            conv[out_len++] = all[i];
        }
    }
    free(all);
    if (changed) {
        editor_document_break_undo(aev->doc);
        editor_document_replace(aev->doc, 0u, (uint64_t)len, conv, out_len);
        wsap_editor_view_notify_change(aev);
        wui_tk_widget_invalidate_flags(&aev->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    }
    free(conv);
    wsap_ide_show_toast(ide, to_crlf ? "Line endings: CRLF" : "Line endings: LF", NULL);
    return true;
}

static bool status_lang_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    (void)widget;
    wsap_ide *ide = ud;
    if (!ide || !ev || ev->kind != WUI_TK_EVENT_POINTER) return false;
    const wui_tk_pointer_event *p = &ev->data.pointer;
    if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
        wsap_editor_view *aev = wsap_ide_active_editor(ide);
        if (aev && aev->syntax && wsap_syntax_lang(aev->syntax) == WSAP_LANG_PYTHON) {
            wsap_modals_open(ide, WSAP_MODAL_PYTHON_VENVS);
        } else {
            wsap_dispatch_action(ide, WSAP_ACT_LANGUAGE_SELECTOR_TOGGLE, NULL);
        }
        return true;
    }
    return false;
}

static bool status_wrap_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    (void)widget;
    wsap_ide *ide = ud;
    if (!ide || !ev || ev->kind != WUI_TK_EVENT_POINTER) return false;
    const wui_tk_pointer_event *p = &ev->data.pointer;
    if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
        wsap_dispatch_action(ide, WSAP_ACT_EDITOR_TOGGLE_SOFT_WRAP, NULL);
        return true;
    }
    return false;
}

static bool status_vim_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    (void)widget;
    wsap_ide *ide = ud;
    if (!ide || !ev || ev->kind != WUI_TK_EVENT_POINTER) return false;
    const wui_tk_pointer_event *p = &ev->data.pointer;
    if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
        ide->settings.vim_mode = !ide->settings.vim_mode;
        wsap_ide_show_toast(ide, ide->settings.vim_mode ? "Vim mode enabled" : "Vim mode disabled", NULL);
        return true;
    }
    return false;
}

static bool status_theme_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    (void)widget;
    wsap_ide *ide = ud;
    if (!ide || !ev || ev->kind != WUI_TK_EVENT_POINTER) return false;
    const wui_tk_pointer_event *p = &ev->data.pointer;
    if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
        wsap_modals_open(ide, WSAP_MODAL_THEMES);
        return true;
    }
    return false;
}

static wui_tk_widget *add_status_item(wui_tk_widget *bar, const char *text,
                                      const char *tooltip, wui_tk_event_fn cb,
                                      wsap_ide *ide, wui_tk_label **out_lbl)
{
    wui_tk_widget *item = wui_tk_row_new(bar);
    if (!item) return NULL;
    wui_tk_widget_set_class(item, "ide-status-item");
    if (tooltip && tooltip[0]) wui_tk_widget_set_tooltip(item, tooltip);
    if (cb) wui_tk_widget_set_event_handler(item, cb, ide);
    wui_tk_label *lbl = wui_tk_label_new(item, text);
    if (out_lbl) *out_lbl = lbl;
    return item;
}

static bool status_left_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    (void)widget;
    wsap_ide *ide = ud;
    if (!ide || !ev || ev->kind != WUI_TK_EVENT_POINTER) return false;
    const wui_tk_pointer_event *p = &ev->data.pointer;
    if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
        wsap_dispatch_action(ide, WSAP_ACT_DIAGNOSTICS_DEPLOY, NULL);
        return true;
    }
    return false;
}

typedef struct dock_sash_ctx {
    wsap_ide *ide;
    int kind; /* 1=left, 2=right, 3=bottom, 4=top */
} dock_sash_ctx;

static bool dock_sash_event_cb(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    dock_sash_ctx *ctx = ud;
    if (!ctx || !ctx->ide || !ev) return false;
    wsap_ide *ide = ctx->ide;
    if (ev->kind == WUI_TK_EVENT_CAPTURE_LOST) {
        ide->sash_drag_kind = 0;
        return false;
    }
    if (ev->kind != WUI_TK_EVENT_POINTER) return false;
    const wui_tk_pointer_event *p = &ev->data.pointer;
    if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
        ide->sash_drag_kind = ctx->kind;
        ide->sash_drag_start_pos = (ctx->kind >= 3) ? p->pos.y : p->pos.x;
        ide->sash_drag_start_size = ctx->kind == 1 ? (int)ide->settings.left_dock_width
                                  : ctx->kind == 2 ? (int)ide->settings.right_dock_width
                                  : (int)lroundf(wui_tk_custom_bounds(ctx->kind == 4 ? ide->dock_top : ide->dock_bottom).height);
        wui_tk_widget_capture_pointer(widget);
        return true;
    }
    if (p->kind == WUI_TK_POINTER_MOTION && ide->sash_drag_kind == ctx->kind) {
        float dpr = wui_tk_widget_scale(widget);
        int cur = (ctx->kind >= 3) ? p->pos.y : p->pos.x;
        int delta = (int)lroundf((float)(cur - ide->sash_drag_start_pos) / dpr);
        if (ctx->kind == 1) {
            int nw = ide->sash_drag_start_size + delta;
            if (nw < 180) nw = 180;
            if (nw > 620) nw = 620;
            ide->settings.left_dock_width = (float)nw;
        } else if (ctx->kind == 2) {
            int nw = ide->sash_drag_start_size - delta;
            if (nw < 180) nw = 180;
            if (nw > 620) nw = 620;
            ide->settings.right_dock_width = (float)nw;
        } else if (ctx->kind == 4) {
            ide->top_dock_height = requested_bottom_dock_height(
                ide, (float)ide->sash_drag_start_size + delta);
        } else {
            ide->settings.bottom_dock_height = requested_bottom_dock_height(
                ide, (float)ide->sash_drag_start_size - delta);
        }
        wsap_ide_sync_dock_sizes(ide);
        return true;
    }
    if (p->kind == WUI_TK_POINTER_RELEASE && p->button == WUI_TK_POINTER_BUTTON_PRIMARY &&
        ide->sash_drag_kind == ctx->kind) {
        ide->sash_drag_kind = 0;
        wui_tk_widget_release_pointer(widget);
        wsap_ide_mark_session_dirty(ide);
        return true;
    }
    return false;
}

static wui_tk_widget *make_dock_sash(wsap_ide *ide, wui_tk_widget *parent,
                                     const char *cls, int kind)
{
    wui_tk_widget *sash = wui_tk_row_new(parent);
    if (!sash) return NULL;
    wui_tk_widget_set_class(sash, cls);
    wui_tk_widget_set_keeps_press_focus(sash, true);
    dock_sash_ctx *ctx = malloc(sizeof(*ctx));
    if (ctx) {
        ctx->ide = ide;
        ctx->kind = kind;
        wui_tk_widget_set_event_handler(sash, dock_sash_event_cb, ctx);
        wui_tk_widget_set_destroy_observer(sash, free_widget_context, ctx);
    }
    return sash;
}

void wsap_dock_bind_root(wsap_ide *ide, wui_tk_widget *root)
{
    wui_tk_widget_set_action_handler(root, root_action_cb, ide);
    wui_tk_widget_set_event_handler(root, root_event_cb, ide);
    wui_tk_widget_set_key_capture(root, root_key_capture_cb, ide);
}

void wsap_ide_build_ui(wsap_ide *ide)
{
    if (!ide) return;
    wui_tk_widget *root = wui_tk_column_new(NULL);
    wui_tk_widget_set_class(root, "ide-root");
    wsap_dock_bind_root(ide, root);
    ide->ui_root = root;

    wsap_ide_build_titlebar(ide);

    ide->body = wui_tk_row_new(root);
    wui_tk_widget_set_class(ide->body, "ide-body");

    ide->dock_left = wui_tk_row_new(ide->body);
    wui_tk_widget_set_class(ide->dock_left, "ide-dock-left");
    wui_tk_widget_set_hidden(ide->dock_left, !ide->settings.left_dock_open);
    ide->dock_left_body = wui_tk_column_new(ide->dock_left);
    wui_tk_widget_set_class(ide->dock_left_body, "ide-pane-content");
    ide->sash_left = make_dock_sash(ide, ide->dock_left, "ide-sash-left", 1);

    ide->center_area = calloc(1u, sizeof(*ide->center_area));
    if (!ide->center_area) return;
    wui_tk_widget_init(ide->center_area, &CENTER_OPS, ide);
    ide->center_area->impl.owns_storage = true;
    wui_tk_widget_set_class(ide->center_area, "ide-center");
    wui_tk_widget_add_child(ide->body, ide->center_area);

    ide->dock_top = wui_tk_column_new(ide->center_area);
    wui_tk_widget_set_class(ide->dock_top, "ide-dock-bottom");
    wui_tk_widget_set_hidden(ide->dock_top, !ide->top_dock_open);
    ide->dock_top_body = wui_tk_column_new(ide->dock_top);
    wui_tk_widget_set_class(ide->dock_top_body, "ide-pane-content");
    make_dock_sash(ide, ide->dock_top, "ide-sash-top", 4);

    ide->panes_host = wui_tk_row_new(ide->center_area);
    wui_tk_widget_set_class(ide->panes_host, "ide-panes");

    ide->dock_bottom = wui_tk_column_new(ide->center_area);
    wui_tk_widget_set_class(ide->dock_bottom, "ide-dock-bottom");
    wui_tk_widget_set_hidden(ide->dock_bottom, !ide->settings.bottom_dock_open);
    ide->sash_bottom = make_dock_sash(ide, ide->dock_bottom, "ide-sash-bottom", 3);
    ide->dock_bottom_body = wui_tk_column_new(ide->dock_bottom);
    wui_tk_widget_set_class(ide->dock_bottom_body, "ide-pane-content");

    ide->dock_right = wui_tk_row_new(ide->body);
    wui_tk_widget_set_class(ide->dock_right, "ide-dock-right");
    wui_tk_widget_set_hidden(ide->dock_right, !ide->settings.right_dock_open);
    ide->sash_right = make_dock_sash(ide, ide->dock_right, "ide-sash-right", 2);
    ide->dock_right_body = wui_tk_column_new(ide->dock_right);
    wui_tk_widget_set_class(ide->dock_right_body, "ide-scroll-list");
    wsap_ide_sync_dock_sizes(ide);

    /* Compact single-row status bar. */
    ide->statusbar = wui_tk_row_new(root);
    wui_tk_widget_set_class(ide->statusbar, "ide-statusbar");
    ide->status_left = wui_tk_row_new(ide->statusbar);
    wui_tk_widget_set_class(ide->status_left, "ide-status-left");
    wui_tk_widget_set_event_handler(ide->status_left, status_left_event_cb, ide);
    build_status_left(ide);
    wui_tk_button *term = wui_tk_button_new(ide->statusbar, "Toggle Terminal Panel");
    wsap_icon_set_button(ide->icon_cache, term, WSAP_ICON_FILE_TERMINAL);
    wui_tk_button_set_action_id(term, WSAP_ACT_TERMINAL_PANEL_TOGGLE);
    ide->status_term_btn = wui_tk_button_widget(term);
    wui_tk_widget *sp = wui_tk_row_new(ide->statusbar);
    wui_tk_widget_set_class(sp, "ide-status-spacer");
    ide->status_pos_btn = add_status_item(ide->statusbar, "Ln 1, Col 1",
                                          "Go to Line/Column", status_pos_event_cb,
                                          ide, &ide->status_pos_lbl);
    ide->status_cursors_btn = add_status_item(ide->statusbar, "",
                                              "Active Cursors", NULL,
                                              ide, &ide->status_cursors_lbl);
    ide->status_indent_btn = add_status_item(ide->statusbar, "Spaces: 4",
                                             "Change Indentation", status_indent_event_cb,
                                             ide, &ide->status_indent_lbl);
    ide->status_enc_btn = add_status_item(ide->statusbar, "UTF-8",
                                          "Select Encoding", status_enc_event_cb,
                                          ide, &ide->status_enc_lbl);
    ide->status_eol_btn = add_status_item(ide->statusbar, "LF",
                                          "Toggle Line Ending (LF/CRLF)", status_eol_event_cb,
                                          ide, &ide->status_eol_lbl);
    ide->status_lang_btn = add_status_item(ide->statusbar, "Plain Text",
                                           "Select Language / Python Environment",
                                           status_lang_event_cb, ide, &ide->status_lang_lbl);
    ide->status_wrap_btn = add_status_item(ide->statusbar, "NoWrap",
                                           "Toggle Soft Wrap", status_wrap_event_cb,
                                           ide, &ide->status_wrap_lbl);
    ide->status_vim_btn = add_status_item(ide->statusbar, "Vim",
                                          "Toggle Vim Mode", status_vim_event_cb,
                                          ide, &ide->status_vim_lbl);
    ide->status_theme_btn = add_status_item(ide->statusbar, "One Dark",
                                            "Select Theme", status_theme_event_cb,
                                            ide, &ide->status_right);

    /* Floating overlays are mounted via wui_tk_surface_add_overlay() so they never reflow ide-root. */
    wsap_modals_build_overlays(ide);

    ide->dock_anim_host = wsap_dock_anim_create(ide, -1);

    dev_overlay_widget *dov = calloc(1u, sizeof(*dov));
    if (dov) {
        wui_tk_widget_init(&dov->widget, &DEV_OVERLAY_OPS, NULL);
        dov->widget.impl.owns_storage = true;
        wui_tk_widget_set_pointer_transparent(&dov->widget, true);
        wui_tk_widget_set_accessibility_ignored(&dov->widget, true);
        dov->ide = ide;
        ide->dev_overlay_host = &dov->widget;
    }

    wsap_ide_rebuild_panes(ide);
    wsap_panels_rebuild_all(ide);
    wsap_ide_update_title(ide);
    wsap_ide_update_statusbar(ide);
}
