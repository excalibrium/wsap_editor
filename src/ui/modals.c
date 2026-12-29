#define _POSIX_C_SOURCE 200809L

#include "ui/modals.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <yyjson.h>

#include <wui_tk/color.h>
#include <wui_tk/custom.h>

#include "editor/annotations.h"
#include "editor/document.h"
#include "editor/encoding.h"
#include "editor/multicursor.h"
#include "editor/syntax.h"
#include "editor/text.h"
#include "ide/actions.h"
#include "ide/dap.h"
#include "ide/git.h"
#include "ide/keymap.h"
#include "ide/lsp.h"
#include "ide/project.h"
#include "ide/search.h"
#include "ide/settings.h"
#include "ide/snippets.h"
#include "ide/symbol_index.h"
#include "ide/tasks.h"
#include "ui/dispatch.h"
#include "ui/panels.h"
#include "ui/symbol_picker.h"
#include "ui/theme.h"
#include "ui/theme_catalog.h"

#define THEME_SEARCH_COMMAND "__search_web_themes__"
#define THEME_SEARCH_LABEL "Search Themes on Web..."

#define WSAP_MODAL_MAX_FILES 16384u
#define WSAP_MODAL_MAX_OUTLINE_SYMBOLS 32768u
#define WSAP_FILE_CACHE_TTL_MS 5000u
#define WSAP_PICKER_HL_CACHE_SIZE 64u

static void picker_clear(wsap_ide *ide);
static void picker_mark_items_changed(wsap_ide *ide);
static void cancel_symbol_scan_if_active(wsap_ide *ide);
static void file_cache_invalidate(wsap_ide *ide);

typedef struct wsap_picker_mask {
    uint64_t label;
    uint64_t detail;
} wsap_picker_mask;

typedef struct wsap_picker_hl_slot {
    const char *label_ptr;
    uint64_t query_gen;
    uint32_t match_pos[64];
    uint8_t match_count;
    bool valid;
} wsap_picker_hl_slot;

typedef struct wsap_picker_list {
    wui_tk_widget widget;
    wsap_ide *ide;
    float scroll_y;
    float last_measured_h;
    ptrdiff_t hovered;
    bool ensure_selected_visible;
    uint32_t hl_replace_toggle;
    wsap_picker_hl_slot hl_cache[WSAP_PICKER_HL_CACHE_SIZE];
} wsap_picker_list;

typedef enum wsap_km_form_mode {
    WSAP_KM_MODE_NONE = 0,
    WSAP_KM_MODE_CREATE,
    WSAP_KM_MODE_EDIT,
} wsap_km_form_mode;

typedef struct wsap_modal_extra {
    wsap_ide *ide;

    /* Per-modal-session mode state (cleared on close/open). */
    bool confirm_active;
    bool confirm_is_dirty;
    char confirm_title[128];
    char confirm_msg[512];
    char confirm_label[64];
    wsap_dirty_cb dirty_cb;
    void *dirty_ud;
    void (*action_cb)(void *ud);
    void *action_ud;

    wsap_km_form_mode km_mode;
    size_t km_edit_index;
    char km_keys_draft[128];
    char km_action_draft[128];
    char km_context_draft[256];

    bool text_prompt_active;
    char text_prompt_placeholder[128];
    wsap_prompt_text_cb text_prompt_cb;
    void *text_prompt_ud;

    bool char_palette_active;
    bool force_char_target_term;
    wsap_focus_part char_target_focus;
    wsap_editor_view *char_target_ev;
    wsap_terminal_view *char_target_tv;

    bool snippet_picker_active;
    wsap_editor_view *snippet_target_ev;
    wsap_snippet_list snippet_items;

    wsap_theme_job *theme_job;
    const wsap_theme_response *theme_response;
    bool extensions_active;

    char lsp_args_payload[64];

    /* Retained widget handles inside ide->modal_list (cleared only when modal_list is cleared). */
    wui_tk_widget *confirm_primary_btn;
    wui_tk_widget *confirm_discard_btn;
    wui_tk_widget *confirm_cancel_btn;
    wui_tk_input *km_keys_in;
    wui_tk_input *km_action_in;
    wui_tk_input *km_context_in;
    wui_tk_label *km_conflict_lbl;
    wui_tk_widget *km_cancel_btn;
    wui_tk_widget *km_save_btn;
    wui_tk_widget *ext_switch_btn;
    wui_tk_widget *ext_snippets_btn;
    wui_tk_widget *ext_install_vsix_btn;
    wui_tk_widget *ext_close_btn;

    bool picker_ui_mounted;
    wsap_modal_kind picker_ui_kind;
    wui_tk_label *picker_title_lbl;
    wui_tk_label *lsp_focus_hint;
    wui_tk_widget *lsp_args_row;
    wui_tk_input *lsp_args_input;
    wui_tk_widget *np_tabs_row;
    wui_tk_button *np_tab_btns[4];
    wsap_picker_list *picker_list;
    wui_tk_widget *symbol_preview;
    wui_tk_button *preview_button;
    bool preview_open;

    /* Persistent incremental scoring & bitmask state (survives across refreshes). */
    uint64_t items_gen;
    uint64_t scored_items_gen;
    uint64_t query_gen;
    char scored_query[256];
    size_t matched_count;
    bool items_order_dirty;
    wsap_picker_mask *item_masks;
    size_t item_masks_count;
    size_t item_masks_cap;
    wsap_picker_entry *tracked_items_ptr;
    size_t tracked_items_count;

    /* Persistent File Finder (Cmd+P) walked file list cache. */
    char **cached_files;
    size_t cached_file_count;
    uint64_t cached_root_sig;
    bool cached_include_ignored;
    uint64_t cached_time_ms;
    bool cached_files_valid;
} wsap_modal_extra;

static wsap_modal_extra *modal_extra_get(const wsap_ide *ide)
{
    return ide ? ide->modal_state : NULL;
}

static wsap_modal_extra *modal_extra_ensure(wsap_ide *ide)
{
    if (!ide) return NULL;
    if (!ide->modal_state) {
        ide->modal_state = calloc(1u, sizeof(*ide->modal_state));
        if (ide->modal_state) ide->modal_state->ide = ide;
    }
    return ide->modal_state;
}

static void modal_extra_clear_widgets(wsap_modal_extra *ex)
{
    if (!ex) return;
    ex->confirm_primary_btn = NULL;
    ex->confirm_discard_btn = NULL;
    ex->confirm_cancel_btn = NULL;
    ex->km_keys_in = NULL;
    ex->km_action_in = NULL;
    ex->km_context_in = NULL;
    ex->km_conflict_lbl = NULL;
    ex->km_cancel_btn = NULL;
    ex->km_save_btn = NULL;
    ex->ext_switch_btn = NULL;
    ex->ext_snippets_btn = NULL;
    ex->ext_install_vsix_btn = NULL;
    ex->ext_close_btn = NULL;
    ex->picker_ui_mounted = false;
    ex->picker_ui_kind = WSAP_MODAL_NONE;
    ex->picker_title_lbl = NULL;
    ex->lsp_focus_hint = NULL;
    ex->lsp_args_row = NULL;
    ex->lsp_args_input = NULL;
    ex->np_tabs_row = NULL;
    for (size_t i = 0u; i < 4u; i++) ex->np_tab_btns[i] = NULL;
    ex->picker_list = NULL;
    ex->symbol_preview = NULL;
    ex->preview_button = NULL;
}

static void modal_extra_reset_state(wsap_modal_extra *ex)
{
    if (!ex) return;
    wsap_ide *ide = ex->ide;
    wsap_theme_job_release(ex->theme_job);
    ex->theme_job = NULL;
    ex->theme_response = NULL;
    wsap_snippet_list_free(&ex->snippet_items);
    ex->confirm_active = false;
    ex->confirm_is_dirty = false;
    ex->confirm_title[0] = '\0';
    ex->confirm_msg[0] = '\0';
    ex->confirm_label[0] = '\0';
    ex->dirty_cb = NULL;
    ex->dirty_ud = NULL;
    ex->action_cb = NULL;
    ex->action_ud = NULL;
    ex->km_mode = WSAP_KM_MODE_NONE;
    ex->km_edit_index = 0u;
    ex->km_keys_draft[0] = '\0';
    ex->km_action_draft[0] = '\0';
    ex->km_context_draft[0] = '\0';
    ex->text_prompt_active = false;
    ex->text_prompt_placeholder[0] = '\0';
    ex->text_prompt_cb = NULL;
    ex->text_prompt_ud = NULL;
    ex->char_palette_active = false;
    ex->force_char_target_term = false;
    ex->char_target_focus = WSAP_FOCUS_EDITOR;
    ex->char_target_ev = NULL;
    ex->char_target_tv = NULL;
    ex->snippet_picker_active = false;
    ex->snippet_target_ev = NULL;
    ex->extensions_active = false;
    ex->preview_open = false;
    ex->lsp_args_payload[0] = '\0';
    if (ide) {
        ide->lsp_args_focused = false;
        ide->lsp_args_query[0] = '\0';
    }
}

static void modal_extra_destroy(wsap_modal_extra *ex)
{
    if (!ex) return;
    modal_extra_reset_state(ex);
    modal_extra_clear_widgets(ex);
    free(ex->item_masks);
    ex->item_masks = NULL;
    ex->item_masks_count = 0u;
    ex->item_masks_cap = 0u;
    if (ex->cached_files) {
        wsap_project_free_file_list(ex->cached_files, ex->cached_file_count);
        ex->cached_files = NULL;
        ex->cached_file_count = 0u;
    }
    ex->cached_files_valid = false;
    free(ex);
}

static void set_modal_input_hidden(wsap_ide *ide, bool hidden)
{
    if (ide && ide->modal_input) {
        wui_tk_widget_set_hidden(wui_tk_input_widget(ide->modal_input), hidden);
    }
}

static void rebuild_active_keymap_tab(wsap_ide *ide)
{
    if (!ide) return;
    wsap_tab *tab = wsap_ide_active_tab(ide);
    if (!tab || tab->kind != WSAP_ITEM_KEYMAP) return;
    wui_tk_widget *next = wsap_panels_build_keymap_view(ide);
    if (!next) return;
    if (tab->custom_root) {
        if (tab->custom_root->parent) {
            wui_tk_widget_remove_child(tab->custom_root->parent, tab->custom_root);
        }
        wui_tk_widget_destroy(tab->custom_root);
    }
    tab->custom_root = next;
    wsap_ide_rebuild_panes(ide);
}

static void trim_inplace(char *s)
{
    if (!s) return;
    size_t len = strlen(s);
    size_t start = 0u;
    while (start < len && isspace((unsigned char)s[start])) start++;
    while (len > start && isspace((unsigned char)s[len - 1u])) len--;
    if (start > 0u) memmove(s, s + start, len - start);
    s[len - start] = '\0';
}

static bool keymap_has_conflict_for(const wsap_keymap *km,
                                    const char *keys,
                                    const char *context,
                                    bool has_ignore,
                                    size_t ignore_idx,
                                    char *out_action,
                                    size_t out_cap)
{
    if (out_action && out_cap > 0u) out_action[0] = '\0';
    if (!km || !keys || !keys[0]) return false;
    wsap_keystroke strokes[WSAP_KEYMAP_MAX_CHORD];
    size_t scount = 0u;
    if (!wsap_chord_parse(keys, strokes, &scount) || scount == 0u) return false;
    const char *ctx = context ? context : "";
    size_t total = wsap_keymap_count(km);
    for (size_t i = 0u; i < total; i++) {
        if (has_ignore && i == ignore_idx) continue;
        const wsap_keybinding *kb = wsap_keymap_get(km, i);
        if (!kb || kb->is_unbind || kb->stroke_count != scount) continue;
        const char *kb_ctx = kb->context ? kb->context : "";
        if (strcmp(kb_ctx, ctx) != 0) continue;
        bool same = true;
        for (size_t j = 0u; j < scount; j++) {
            if (!wsap_keystroke_equal(&kb->strokes[j], &strokes[j])) {
                same = false;
                break;
            }
        }
        if (same) {
            if (out_action && out_cap > 0u) {
                snprintf(out_action, out_cap, "%s",
                         kb->action_name ? kb->action_name : "(unbind)");
            }
            return true;
        }
    }
    return false;
}

static void km_update_conflict_label(wsap_ide *ide)
{
    wsap_modal_extra *ex = modal_extra_get(ide);
    if (!ex || !ex->km_conflict_lbl) return;
    char keys[sizeof(ex->km_keys_draft)];
    char ctx[sizeof(ex->km_context_draft)];
    snprintf(keys, sizeof(keys), "%s", ex->km_keys_draft);
    snprintf(ctx, sizeof(ctx), "%s", ex->km_context_draft);
    trim_inplace(keys);
    trim_inplace(ctx);

    if (!keys[0]) {
        wui_tk_label_set_text(ex->km_conflict_lbl, "Enter a chord such as ctrl-shift-k or ctrl-k ctrl-s");
        return;
    }
    wsap_keystroke parsed[WSAP_KEYMAP_MAX_CHORD];
    size_t scount = 0u;
    if (!wsap_chord_parse(keys, parsed, &scount) || scount == 0u) {
        wui_tk_label_set_text(ex->km_conflict_lbl, "Unrecognized key chord");
        return;
    }
    char existing_act[128];
    if (keymap_has_conflict_for(ide->keymap, keys, ctx,
                                ex->km_mode == WSAP_KM_MODE_EDIT,
                                ex->km_edit_index,
                                existing_act, sizeof(existing_act))) {
        char msg[224];
        snprintf(msg, sizeof(msg), "Conflict: already bound to %s", existing_act);
        wui_tk_label_set_text(ex->km_conflict_lbl, msg);
        return;
    }
    wui_tk_label_set_text(ex->km_conflict_lbl, "No conflicts in this context");
}

static bool km_form_submit(wsap_ide *ide)
{
    wsap_modal_extra *ex = modal_extra_get(ide);
    if (!ex || ex->km_mode == WSAP_KM_MODE_NONE || !ide->keymap) return false;

    if (ex->km_keys_in) {
        const char *t = wui_tk_input_text(ex->km_keys_in);
        snprintf(ex->km_keys_draft, sizeof(ex->km_keys_draft), "%s", t ? t : "");
    }
    if (ex->km_action_in) {
        const char *t = wui_tk_input_text(ex->km_action_in);
        snprintf(ex->km_action_draft, sizeof(ex->km_action_draft), "%s", t ? t : "");
    }
    if (ex->km_context_in) {
        const char *t = wui_tk_input_text(ex->km_context_in);
        snprintf(ex->km_context_draft, sizeof(ex->km_context_draft), "%s", t ? t : "");
    }

    char keys[sizeof(ex->km_keys_draft)];
    char action[sizeof(ex->km_action_draft)];
    char ctx[sizeof(ex->km_context_draft)];
    snprintf(keys, sizeof(keys), "%s", ex->km_keys_draft);
    snprintf(action, sizeof(action), "%s", ex->km_action_draft);
    snprintf(ctx, sizeof(ctx), "%s", ex->km_context_draft);
    trim_inplace(keys);
    trim_inplace(action);
    trim_inplace(ctx);

    const char *act_arg = (action[0] && strcmp(action, "(unbind)") != 0) ? action : NULL;
    const char *ctx_arg = ctx[0] ? ctx : NULL;
    bool is_create = (ex->km_mode == WSAP_KM_MODE_CREATE);
    size_t target_idx = ex->km_edit_index;
    bool ok = false;
    if (is_create) {
        ok = wsap_keymap_add_binding(ide->keymap, ctx_arg, keys, act_arg, NULL, true, &target_idx);
    } else {
        ok = wsap_keymap_edit_binding(ide->keymap, ex->km_edit_index, ctx_arg, keys, act_arg, NULL);
    }
    if (!ok) {
        if (ex->km_conflict_lbl) {
            wui_tk_label_set_text(ex->km_conflict_lbl, "Invalid key chord or context expression");
        } else {
            wsap_ide_show_toast(ide, "Invalid key chord or context expression", NULL);
        }
        return false;
    }

    size_t conflicts[256];
    size_t ccount = wsap_keymap_find_conflicts(ide->keymap, conflicts, 256u);
    bool has_conflict = false;
    size_t check_n = ccount < 256u ? ccount : 256u;
    for (size_t i = 0u; i < check_n; i++) {
        if (conflicts[i] == target_idx) {
            has_conflict = true;
            break;
        }
    }

    ide->keymap_selected = target_idx;
    wsap_modals_close(ide);
    rebuild_active_keymap_tab(ide);
    if (has_conflict) {
        wsap_ide_show_toast(ide,
                            is_create ? "Created keybinding (conflict detected)"
                                      : "Updated keybinding (conflict detected)",
                            NULL);
    } else {
        wsap_ide_show_toast(ide,
                            is_create ? "Created keybinding" : "Updated keybinding",
                            NULL);
    }
    return true;
}

static bool cycle_focus_list(wui_tk_widget *const *items, size_t count, bool backward)
{
    if (!items || count == 0u) return false;
    size_t cur = count;
    for (size_t i = 0u; i < count; i++) {
        if (items[i] && wui_tk_widget_has_focus(items[i])) {
            cur = i;
            break;
        }
    }
    size_t next;
    if (cur == count) {
        next = backward ? (count - 1u) : 0u;
    } else {
        next = backward ? ((cur + count - 1u) % count) : ((cur + 1u) % count);
    }
    if (items[next]) {
        wui_tk_widget_focus(items[next]);
        return true;
    }
    return false;
}

static bool km_cycle_focus(wsap_modal_extra *ex, bool backward)
{
    if (!ex) return false;
    wui_tk_widget *ring[5];
    size_t n = 0u;
    if (ex->km_keys_in) ring[n++] = wui_tk_input_widget(ex->km_keys_in);
    if (ex->km_action_in) ring[n++] = wui_tk_input_widget(ex->km_action_in);
    if (ex->km_context_in) ring[n++] = wui_tk_input_widget(ex->km_context_in);
    if (ex->km_cancel_btn) ring[n++] = ex->km_cancel_btn;
    if (ex->km_save_btn) ring[n++] = ex->km_save_btn;
    return cycle_focus_list(ring, n, backward);
}

static bool confirm_cycle_focus(wsap_modal_extra *ex, bool backward)
{
    if (!ex) return false;
    wui_tk_widget *ring[3];
    size_t n = 0u;
    if (ex->confirm_cancel_btn) ring[n++] = ex->confirm_cancel_btn;
    if (ex->confirm_discard_btn) ring[n++] = ex->confirm_discard_btn;
    if (ex->confirm_primary_btn) ring[n++] = ex->confirm_primary_btn;
    return cycle_focus_list(ring, n, backward);
}

static bool km_input_key_capture(wui_tk_widget *w, const wui_tk_ui_event *ev, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide || !ev || ev->kind != WUI_TK_EVENT_KEY || !ev->data.key.pressed) return false;
    wsap_modal_extra *ex = modal_extra_get(ide);
    if (!ex || ex->km_mode == WSAP_KM_MODE_NONE) return false;
    wui_tk_ui_key key = (wui_tk_ui_key)ev->data.key.key;
    if (key == WUI_TK_UI_KEY_ESCAPE) {
        wsap_modals_close(ide);
        return true;
    }
    if (key == WUI_TK_UI_KEY_TAB) {
        bool back = (ev->data.key.mods & WUI_TK_UI_MOD_SHIFT) != 0u;
        return km_cycle_focus(ex, back);
    }
    if ((key == WUI_TK_UI_KEY_ENTER || key == WUI_TK_UI_KEY_KP_ENTER) &&
        !ev->data.key.repeat && w == ex->km_cancel_btn) {
        wsap_modals_close(ide);
        return true;
    }
    if ((key == WUI_TK_UI_KEY_ENTER || key == WUI_TK_UI_KEY_KP_ENTER) &&
        !ev->data.key.repeat && w == ex->km_save_btn) {
        km_form_submit(ide);
        return true;
    }
    return false;
}

static void km_keys_changed(wui_tk_input *in, void *ud)
{
    wsap_ide *ide = ud;
    wsap_modal_extra *ex = modal_extra_get(ide);
    if (!ex) return;
    const char *text = in ? wui_tk_input_text(in) : NULL;
    snprintf(ex->km_keys_draft, sizeof(ex->km_keys_draft), "%s", text ? text : "");
    km_update_conflict_label(ide);
}

static void km_action_changed(wui_tk_input *in, void *ud)
{
    wsap_ide *ide = ud;
    wsap_modal_extra *ex = modal_extra_get(ide);
    if (!ex) return;
    const char *text = in ? wui_tk_input_text(in) : NULL;
    snprintf(ex->km_action_draft, sizeof(ex->km_action_draft), "%s", text ? text : "");
}

static void km_context_changed(wui_tk_input *in, void *ud)
{
    wsap_ide *ide = ud;
    wsap_modal_extra *ex = modal_extra_get(ide);
    if (!ex) return;
    const char *text = in ? wui_tk_input_text(in) : NULL;
    snprintf(ex->km_context_draft, sizeof(ex->km_context_draft), "%s", text ? text : "");
    km_update_conflict_label(ide);
}

static void km_input_submitted(wui_tk_input *in, void *ud)
{
    (void)in;
    km_form_submit(ud);
}

static void km_save_click(wui_tk_button *btn, void *ud)
{
    (void)btn;
    km_form_submit(ud);
}

static void km_cancel_click(wui_tk_button *btn, void *ud)
{
    (void)btn;
    wsap_modals_close(ud);
}

static void open_keymap_form(wsap_ide *ide, wsap_km_form_mode mode, size_t edit_idx,
                             const char *keys, const char *action, const char *context)
{
    wsap_modal_extra *ex = modal_extra_ensure(ide);
    if (!ex) return;
    cancel_symbol_scan_if_active(ide);
    picker_clear(ide);
    modal_extra_reset_state(ex);
    ex->km_mode = mode;
    ex->km_edit_index = edit_idx;
    snprintf(ex->km_keys_draft, sizeof(ex->km_keys_draft), "%s", keys ? keys : "");
    snprintf(ex->km_action_draft, sizeof(ex->km_action_draft), "%s", action ? action : "");
    snprintf(ex->km_context_draft, sizeof(ex->km_context_draft), "%s", context ? context : "");
    ide->modal_kind = WSAP_MODAL_PROMPT;
    ide->prompt_kind = WSAP_PROMPT_NONE;
    ide->keystroke_recording = false;
    ide->modal_query[0] = '\0';
    snprintf(ide->modal_title, sizeof(ide->modal_title), "%s",
             mode == WSAP_KM_MODE_CREATE ? "Create Keybinding" : "Edit Keybinding");
    ide->focus_part = WSAP_FOCUS_MODAL;
    set_modal_input_hidden(ide, true);
    wsap_modals_refresh(ide);
    if (ex->km_keys_in) {
        if (mode == WSAP_KM_MODE_EDIT) wui_tk_input_select_all(ex->km_keys_in);
        wui_tk_widget_focus(wui_tk_input_widget(ex->km_keys_in));
    }
}

static void confirm_resolve(wsap_ide *ide, enum wsap_dirty_choice choice)
{
    wsap_modal_extra *ex = modal_extra_get(ide);
    if (!ex || !ex->confirm_active) return;
    bool is_dirty = ex->confirm_is_dirty;
    wsap_dirty_cb dcb = ex->dirty_cb;
    void *dud = ex->dirty_ud;
    void (*acb)(void *) = ex->action_cb;
    void *aud = ex->action_ud;

    /* Clear state before closing and invoking callbacks so re-entrant dialogs work cleanly. */
    modal_extra_reset_state(ex);
    wsap_modals_close(ide);

    if (is_dirty) {
        if (dcb) dcb(choice, dud);
    } else if (choice == WSAP_DIRTY_SAVE && acb) {
        acb(aud);
    }
}

static void confirm_save_click(wui_tk_button *btn, void *ud)
{
    (void)btn;
    confirm_resolve(ud, WSAP_DIRTY_SAVE);
}

static void confirm_discard_click(wui_tk_button *btn, void *ud)
{
    (void)btn;
    confirm_resolve(ud, WSAP_DIRTY_DISCARD);
}

static void confirm_cancel_click(wui_tk_button *btn, void *ud)
{
    (void)btn;
    confirm_resolve(ud, WSAP_DIRTY_CANCEL);
}

static bool confirm_button_key_capture(wui_tk_widget *w, const wui_tk_ui_event *ev, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide || !ev || ev->kind != WUI_TK_EVENT_KEY || !ev->data.key.pressed) return false;
    wsap_modal_extra *ex = modal_extra_get(ide);
    if (!ex || !ex->confirm_active) return false;
    wui_tk_ui_key key = (wui_tk_ui_key)ev->data.key.key;
    if (key == WUI_TK_UI_KEY_ESCAPE) {
        confirm_resolve(ide, WSAP_DIRTY_CANCEL);
        return true;
    }
    if (key == WUI_TK_UI_KEY_TAB) {
        bool back = (ev->data.key.mods & WUI_TK_UI_MOD_SHIFT) != 0u;
        return confirm_cycle_focus(ex, back);
    }
    if ((key == WUI_TK_UI_KEY_ENTER || key == WUI_TK_UI_KEY_KP_ENTER) &&
        !ev->data.key.repeat) {
        if (w == ex->confirm_cancel_btn) {
            confirm_resolve(ide, WSAP_DIRTY_CANCEL);
        } else if (w == ex->confirm_discard_btn) {
            confirm_resolve(ide, WSAP_DIRTY_DISCARD);
        } else {
            confirm_resolve(ide, WSAP_DIRTY_SAVE);
        }
        return true;
    }
    return false;
}

static bool contains_ci(const char *haystack, const char *needle)
{
    if (!haystack || !needle || !needle[0]) return false;
    for (const char *h = haystack; *h; h++) {
        const char *a = h;
        const char *b = needle;
        while (*a && *b &&
               tolower((unsigned char)*a) == tolower((unsigned char)*b)) {
            a++;
            b++;
        }
        if (!*b) return true;
    }
    return false;
}

static bool label_is_destructive(const char *label)
{
    if (!label) return false;
    return contains_ci(label, "discard") ||
           contains_ci(label, "overwrite") ||
           contains_ci(label, "delete") ||
           contains_ci(label, "restore") ||
           contains_ci(label, "remove") ||
           contains_ci(label, "reset");
}

static void ext_switch_icon_pack_click(wui_tk_button *btn, void *ud)
{
    (void)btn;
    wsap_ide *ide = ud;
    if (!ide) return;
    wsap_modals_open(ide, WSAP_MODAL_ICON_PACKS);
}

static void ext_open_snippets_click(wui_tk_button *btn, void *ud)
{
    (void)btn;
    wsap_modals_open_snippets(ud);
}

static void ext_vsix_prompt_submit(const char *text, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide) return;
    wsap_vsix_report report;
    char trimmed[1024];
    snprintf(trimmed, sizeof(trimmed), "%s", text ? text : "");
    char *start = trimmed;
    while (*start && isspace((unsigned char)*start)) start++;
    size_t len = strlen(start);
    while (len > 0u && isspace((unsigned char)start[len - 1u])) len--;
    start[len] = '\0';

    bool ok = wsap_vsix_install_local(start, NULL, &report);
    char status[384];
    if (report.summary[0]) {
        snprintf(status, sizeof(status), "%s", report.summary);
        if (report.diagnostic_count > 0u &&
            strcmp(report.diagnostics[0], report.summary) != 0) {
            size_t used = strlen(status);
            if (used + 4u < sizeof(status)) {
                snprintf(status + used, sizeof(status) - used, " — %.200s",
                         report.diagnostics[0]);
            }
        }
    } else {
        snprintf(status, sizeof(status), "%s", ok ? "VSIX installed" : "VSIX install failed");
    }
    snprintf(ide->vsix_status, sizeof(ide->vsix_status), "%s", status);
    wsap_ide_show_toast(ide, status, NULL);
    wsap_modals_open_extensions(ide);
}

static void ext_install_vsix_click(wui_tk_button *btn, void *ud)
{
    (void)btn;
    wsap_ide *ide = ud;
    if (!ide) return;
    wsap_modals_prompt_text(ide, "Install Local VSIX", "Path to local .vsix archive...",
                            "", ext_vsix_prompt_submit, ide);
}

static void ext_close_click(wui_tk_button *btn, void *ud)
{
    (void)btn;
    wsap_modals_close(ud);
}

static bool ext_button_key_capture(wui_tk_widget *w, const wui_tk_ui_event *ev, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide || !ev || ev->kind != WUI_TK_EVENT_KEY || !ev->data.key.pressed) return false;
    wsap_modal_extra *ex = modal_extra_get(ide);
    if (!ex || !ex->extensions_active) return false;
    wui_tk_ui_key key = (wui_tk_ui_key)ev->data.key.key;
    if (key == WUI_TK_UI_KEY_ESCAPE) {
        wsap_modals_close(ide);
        return true;
    }
    if (key == WUI_TK_UI_KEY_TAB) {
        wui_tk_widget *ring[4];
        size_t n = 0u;
        if (ex->ext_switch_btn) ring[n++] = ex->ext_switch_btn;
        if (ex->ext_snippets_btn) ring[n++] = ex->ext_snippets_btn;
        if (ex->ext_install_vsix_btn) ring[n++] = ex->ext_install_vsix_btn;
        if (ex->ext_close_btn) ring[n++] = ex->ext_close_btn;
        return cycle_focus_list(ring, n, (ev->data.key.mods & WUI_TK_UI_MOD_SHIFT) != 0u);
    }
    if ((key == WUI_TK_UI_KEY_ENTER || key == WUI_TK_UI_KEY_KP_ENTER) &&
        !ev->data.key.repeat) {
        if (w == ex->ext_switch_btn) {
            wsap_modals_open(ide, WSAP_MODAL_ICON_PACKS);
        } else if (w == ex->ext_snippets_btn) {
            wsap_modals_open_snippets(ide);
        } else if (w == ex->ext_install_vsix_btn) {
            ext_install_vsix_click(NULL, ide);
        } else {
            wsap_modals_close(ide);
        }
        return true;
    }
    return false;
}

typedef struct wsap_char_entry {
    const char *glyph;
    const char *name;
    const char *category;
    const char *codepoint;
} wsap_char_entry;

static const wsap_char_entry WSAP_CHAR_PALETTE_ITEMS[] = {
    /* Common */
    { "•", "Bullet", "Common", "U+2022" },
    { "·", "Middle dot", "Common", "U+00B7" },
    { "…", "Horizontal ellipsis", "Common", "U+2026" },
    { "—", "Em dash", "Common", "U+2014" },
    { "–", "En dash", "Common", "U+2013" },
    { "§", "Section sign", "Common", "U+00A7" },
    { "¶", "Pilcrow paragraph sign", "Common", "U+00B6" },
    { "†", "Dagger", "Common", "U+2020" },
    { "‡", "Double dagger", "Common", "U+2021" },
    { "©", "Copyright sign", "Common", "U+00A9" },
    { "®", "Registered sign", "Common", "U+00AE" },
    { "™", "Trade mark sign", "Common", "U+2122" },
    { "°", "Degree sign", "Common", "U+00B0" },
    { "№", "Numero sign", "Common", "U+2116" },
    { "✓", "Check mark", "Common", "U+2713" },
    { "✔", "Heavy check mark", "Common", "U+2714" },
    { "✗", "Ballot X", "Common", "U+2717" },
    { "✕", "Multiplication X", "Common", "U+2715" },
    { "★", "Black star", "Common", "U+2605" },
    { "☆", "White star", "Common", "U+2606" },
    { "◆", "Black diamond", "Common", "U+25C6" },
    { "◇", "White diamond", "Common", "U+25C7" },
    { "■", "Black square", "Common", "U+25A0" },
    { "□", "White square", "Common", "U+25A1" },
    { "▲", "Up triangle", "Common", "U+25B2" },
    { "▼", "Down triangle", "Common", "U+25BC" },
    { "◀", "Left triangle", "Common", "U+25C0" },
    { "▶", "Right triangle", "Common", "U+25B6" },
    /* Arrows */
    { "←", "Leftwards arrow", "Arrows", "U+2190" },
    { "→", "Rightwards arrow", "Arrows", "U+2192" },
    { "↑", "Upwards arrow", "Arrows", "U+2191" },
    { "↓", "Downwards arrow", "Arrows", "U+2193" },
    { "↔", "Left right arrow", "Arrows", "U+2194" },
    { "↕", "Up down arrow", "Arrows", "U+2195" },
    { "↖", "North west arrow", "Arrows", "U+2196" },
    { "↗", "North east arrow", "Arrows", "U+2197" },
    { "↘", "South east arrow", "Arrows", "U+2198" },
    { "↙", "South west arrow", "Arrows", "U+2199" },
    { "⇐", "Double left arrow", "Arrows", "U+21D0" },
    { "⇒", "Double right arrow", "Arrows", "U+21D2" },
    { "⇑", "Double up arrow", "Arrows", "U+21D1" },
    { "⇓", "Double down arrow", "Arrows", "U+21D3" },
    { "⇔", "Double left right arrow", "Arrows", "U+21D4" },
    { "↩", "Leftwards arrow with hook", "Arrows", "U+21A9" },
    { "↪", "Rightwards arrow with hook", "Arrows", "U+21AA" },
    { "↺", "Anticlockwise open circle arrow", "Arrows", "U+21BA" },
    { "↻", "Clockwise open circle arrow", "Arrows", "U+21BB" },
    { "➜", "Heavy round-tipped right arrow", "Arrows", "U+279C" },
    /* Math */
    { "±", "Plus-minus sign", "Math", "U+00B1" },
    { "×", "Multiplication sign", "Math", "U+00D7" },
    { "÷", "Division sign", "Math", "U+00F7" },
    { "≠", "Not equal to", "Math", "U+2260" },
    { "≈", "Almost equal to", "Math", "U+2248" },
    { "≡", "Identical to", "Math", "U+2261" },
    { "≤", "Less-than or equal to", "Math", "U+2264" },
    { "≥", "Greater-than or equal to", "Math", "U+2265" },
    { "∞", "Infinity", "Math", "U+221E" },
    { "∑", "Summation", "Math", "U+2211" },
    { "∏", "Product", "Math", "U+220F" },
    { "√", "Square root", "Math", "U+221A" },
    { "∫", "Integral", "Math", "U+222B" },
    { "∂", "Partial differential", "Math", "U+2202" },
    { "∇", "Nabla gradient", "Math", "U+2207" },
    { "∈", "Element of", "Math", "U+2208" },
    { "∉", "Not an element of", "Math", "U+2209" },
    { "⊂", "Subset of", "Math", "U+2282" },
    { "⊃", "Superset of", "Math", "U+2283" },
    { "∩", "Intersection", "Math", "U+2229" },
    { "∪", "Union", "Math", "U+222A" },
    { "∀", "For all", "Math", "U+2200" },
    { "∃", "There exists", "Math", "U+2203" },
    { "∅", "Empty set", "Math", "U+2205" },
    { "¬", "Logical not", "Math", "U+00AC" },
    { "∧", "Logical and", "Math", "U+2227" },
    { "∨", "Logical or", "Math", "U+2228" },
    { "⊕", "Circled plus xor", "Math", "U+2295" },
    /* Box */
    { "─", "Light horizontal line", "Box", "U+2500" },
    { "│", "Light vertical line", "Box", "U+2502" },
    { "┌", "Down and right corner", "Box", "U+250C" },
    { "┐", "Down and left corner", "Box", "U+2510" },
    { "└", "Up and right corner", "Box", "U+2514" },
    { "┘", "Up and left corner", "Box", "U+2518" },
    { "├", "Vertical and right tee", "Box", "U+251C" },
    { "┤", "Vertical and left tee", "Box", "U+2524" },
    { "┬", "Down and horizontal tee", "Box", "U+252C" },
    { "┴", "Up and horizontal tee", "Box", "U+2534" },
    { "┼", "Cross junction", "Box", "U+253C" },
    { "═", "Double horizontal line", "Box", "U+2550" },
    { "║", "Double vertical line", "Box", "U+2551" },
    { "╔", "Double down and right corner", "Box", "U+2554" },
    { "╗", "Double down and left corner", "Box", "U+2557" },
    { "╚", "Double up and right corner", "Box", "U+255A" },
    { "╝", "Double up and left corner", "Box", "U+255D" },
    { "╭", "Arc down and right corner", "Box", "U+256D" },
    { "╮", "Arc down and left corner", "Box", "U+256E" },
    { "╰", "Arc up and right corner", "Box", "U+2570" },
    { "╯", "Arc up and left corner", "Box", "U+256F" },
    { "█", "Full block", "Box", "U+2588" },
    { "▓", "Dark shade", "Box", "U+2593" },
    { "▒", "Medium shade", "Box", "U+2592" },
    { "░", "Light shade", "Box", "U+2591" },
    /* Currency */
    { "$", "Dollar sign", "Currency", "U+0024" },
    { "€", "Euro sign", "Currency", "U+20AC" },
    { "£", "Pound sign", "Currency", "U+00A3" },
    { "¥", "Yen sign", "Currency", "U+00A5" },
    { "₺", "Turkish lira sign", "Currency", "U+20BA" },
    { "₹", "Indian rupee sign", "Currency", "U+20B9" },
    { "₩", "Won sign", "Currency", "U+20A9" },
    { "₽", "Ruble sign", "Currency", "U+20BD" },
    { "¢", "Cent sign", "Currency", "U+00A2" },
    { "₿", "Bitcoin sign", "Currency", "U+20BF" },
    { "¤", "Currency sign", "Currency", "U+00A4" },
    /* Greek */
    { "α", "Greek small alpha", "Greek", "U+03B1" },
    { "β", "Greek small beta", "Greek", "U+03B2" },
    { "γ", "Greek small gamma", "Greek", "U+03B3" },
    { "δ", "Greek small delta", "Greek", "U+03B4" },
    { "ε", "Greek small epsilon", "Greek", "U+03B5" },
    { "ζ", "Greek small zeta", "Greek", "U+03B6" },
    { "η", "Greek small eta", "Greek", "U+03B7" },
    { "θ", "Greek small theta", "Greek", "U+03B8" },
    { "λ", "Greek small lambda", "Greek", "U+03BB" },
    { "μ", "Greek small mu micro", "Greek", "U+03BC" },
    { "π", "Greek small pi", "Greek", "U+03C0" },
    { "ρ", "Greek small rho", "Greek", "U+03C1" },
    { "σ", "Greek small sigma", "Greek", "U+03C3" },
    { "τ", "Greek small tau", "Greek", "U+03C4" },
    { "φ", "Greek small phi", "Greek", "U+03C6" },
    { "χ", "Greek small chi", "Greek", "U+03C7" },
    { "ψ", "Greek small psi", "Greek", "U+03C8" },
    { "ω", "Greek small omega", "Greek", "U+03C9" },
    { "Γ", "Greek capital gamma", "Greek", "U+0393" },
    { "Δ", "Greek capital delta", "Greek", "U+0394" },
    { "Θ", "Greek capital theta", "Greek", "U+0398" },
    { "Λ", "Greek capital lambda", "Greek", "U+039B" },
    { "Π", "Greek capital pi", "Greek", "U+03A0" },
    { "Σ", "Greek capital sigma", "Greek", "U+03A3" },
    { "Φ", "Greek capital phi", "Greek", "U+03A6" },
    { "Ψ", "Greek capital psi", "Greek", "U+03A8" },
    { "Ω", "Greek capital omega ohm", "Greek", "U+03A9" },
    /* Emoji */
    { "😀", "Grinning face smile", "Emoji", "U+1F600" },
    { "😄", "Smiling face happy", "Emoji", "U+1F604" },
    { "🎉", "Party popper tada", "Emoji", "U+1F389" },
    { "🚀", "Rocket launch ship", "Emoji", "U+1F680" },
    { "🔥", "Fire flame hot", "Emoji", "U+1F525" },
    { "✨", "Sparkles shine", "Emoji", "U+2728" },
    { "💡", "Light bulb idea", "Emoji", "U+1F4A1" },
    { "✅", "Check mark button done", "Emoji", "U+2705" },
    { "⚠️", "Warning caution", "Emoji", "U+26A0" },
    { "❌", "Cross mark error", "Emoji", "U+274C" },
    { "🐛", "Bug issue", "Emoji", "U+1F41B" },
    { "🔧", "Wrench tool fix", "Emoji", "U+1F527" },
    { "📦", "Package box", "Emoji", "U+1F4E6" },
    { "📝", "Memo note", "Emoji", "U+1F4DD" },
    { "🔍", "Magnifying glass search", "Emoji", "U+1F50D" },
    { "🔒", "Locked security", "Emoji", "U+1F512" },
    { "⭐", "Star favorite", "Emoji", "U+2B50" },
    { "❤️", "Red heart love", "Emoji", "U+2764" },
    { "👍", "Thumbs up ok", "Emoji", "U+1F44D" },
    { "👀", "Eyes look", "Emoji", "U+1F440" },
    { "🎯", "Direct hit target", "Emoji", "U+1F3AF" },
    { "⚡", "High voltage lightning fast", "Emoji", "U+26A1" },
};

static const char *lsp_status_for_spec(const wsap_ide *ide, const wsap_lsp_server_spec *spec)
{
    if (!ide || !spec || !spec->command) return "Not installed";
    for (size_t i = 0u; i < WSAP_LSP_POOL_MAX; i++) {
        const wsap_lsp_pool_slot *s = &ide->lsp_pool[i];
        if (s->primary && wsap_lsp_is_alive(s->primary) && s->name &&
            strcmp(s->name, spec->command) == 0) {
            return s->initialized ? "Running" : "Starting";
        }
        if (s->aux && wsap_lsp_is_alive(s->aux) && s->aux_name &&
            strcmp(s->aux_name, spec->command) == 0) {
            return s->aux_initialized ? "Running" : "Starting";
        }
    }
    const wsap_lsp_server_spec *found = wsap_lsp_find_server(spec->language);
    if (found && found->command && strcmp(found->command, spec->command) == 0) {
        return "Installed";
    }
    return "Not installed";
}

static void open_confirm_dialog(wsap_ide *ide, bool is_dirty,
                                const char *title, const char *message,
                                const char *confirm_label,
                                wsap_dirty_cb dirty_cb, void *dirty_ud,
                                void (*action_cb)(void *ud), void *action_ud)
{
    wsap_modal_extra *ex = modal_extra_ensure(ide);
    if (!ex) return;
    cancel_symbol_scan_if_active(ide);
    picker_clear(ide);
    modal_extra_reset_state(ex);
    ex->confirm_active = true;
    ex->confirm_is_dirty = is_dirty;
    snprintf(ex->confirm_title, sizeof(ex->confirm_title), "%s",
             (title && title[0]) ? title : (is_dirty ? "Unsaved Changes" : "Confirm"));
    snprintf(ex->confirm_msg, sizeof(ex->confirm_msg), "%s", message ? message : "");
    snprintf(ex->confirm_label, sizeof(ex->confirm_label), "%s",
             (confirm_label && confirm_label[0]) ? confirm_label : "Confirm");
    ex->dirty_cb = dirty_cb;
    ex->dirty_ud = dirty_ud;
    ex->action_cb = action_cb;
    ex->action_ud = action_ud;
    ide->modal_kind = WSAP_MODAL_PROMPT;
    ide->prompt_kind = WSAP_PROMPT_NONE;
    ide->keystroke_recording = false;
    ide->modal_query[0] = '\0';
    snprintf(ide->modal_title, sizeof(ide->modal_title), "%s", ex->confirm_title);
    ide->focus_part = WSAP_FOCUS_MODAL;
    set_modal_input_hidden(ide, true);
    wsap_modals_refresh(ide);
    if (ex->confirm_primary_btn) {
        wui_tk_widget_focus(ex->confirm_primary_btn);
    }
}

typedef struct wsap_encoding_item {
    enum editor_encoding encoding;
    bool bom;
    const char *label;
    const char *detail;
} wsap_encoding_item;

static const wsap_encoding_item WSAP_ENCODING_ITEMS[] = {
    { EDITOR_ENCODING_UTF8, false, "UTF-8", "Unicode (UTF-8)" },
    { EDITOR_ENCODING_UTF16_LE, true, "UTF-16 LE", "Unicode (UTF-16 Little Endian, BOM)" },
    { EDITOR_ENCODING_UTF16_BE, true, "UTF-16 BE", "Unicode (UTF-16 Big Endian, BOM)" },
    { EDITOR_ENCODING_LATIN1, false, "Latin-1 / ISO-8859-1", "Western European (ISO-8859-1)" },
    { EDITOR_ENCODING_WINDOWS_1252, false, "Windows-1252", "Western European (CP1252)" },
};

typedef struct wsap_lsp_cmd_item {
    const char *label;
    const char *detail;
    const char *payload;
    bool takes_args;
    const char *args_placeholder;
} wsap_lsp_cmd_item;

static const wsap_lsp_cmd_item WSAP_LSP_CMD_ITEMS[] = {
    { "Format", "editor::Format", "editor::Format", false, NULL },
    { "Organize Imports", "editor::OrganizeImports", "editor::OrganizeImports", false, NULL },
    { "Rename", "editor::Rename", "editor::Rename", true, "New symbol name..." },
    { "Workspace Symbols", "project_symbols::Toggle", "project_symbols::Toggle", true,
      "Symbol query..." },
    { "Code Actions", "editor::ToggleCodeActions", "editor::ToggleCodeActions", false, NULL },
    { "Go to Definition", "editor::GoToDefinition", "editor::GoToDefinition", false, NULL },
    { "References", "editor::FindAllReferences", "editor::FindAllReferences", false, NULL },
    { "Hover", "editor::Hover", "editor::Hover", false, NULL },
    { "Signature Help", "editor::ShowSignatureHelp", "editor::ShowSignatureHelp", false, NULL },
    { "Inlay Hints", "editor::ToggleInlayHints", "editor::ToggleInlayHints", false, NULL },
    { "Restart LSP", "lsp::RestartServer", "restart_lsp", false, NULL },
};

static const char *basename_of(const char *path)
{
    if (!path || !path[0]) return "Untitled";
    const char *slash = strrchr(path, '/');
    return (slash && slash[1]) ? slash + 1 : path;
}

static const char *relative_to_root(const wsap_ide *ide, const char *path)
{
    if (!path) return "";
    if (!ide || !ide->project) return path;
    size_t root_count = wsap_project_root_count(ide->project);
    for (size_t i = 0u; i < root_count; i++) {
        const char *root = wsap_project_root_path(ide->project, i);
        if (!root || !root[0]) continue;
        size_t rlen = strlen(root);
        if (strncmp(path, root, rlen) == 0 && (path[rlen] == '/' || path[rlen] == '\0')) {
            const char *rel = path + rlen;
            while (*rel == '/') rel++;
            return rel[0] ? rel : path;
        }
    }
    return path;
}

static const char *symbol_kind_name(uint8_t kind)
{
    switch ((enum wsap_symbol_kind)kind) {
    case WSAP_SYM_FUNCTION: return "fn";
    case WSAP_SYM_METHOD: return "method";
    case WSAP_SYM_STRUCT: return "struct";
    case WSAP_SYM_ENUM: return "enum";
    case WSAP_SYM_TYPE: return "type";
    case WSAP_SYM_CLASS: return "class";
    case WSAP_SYM_INTERFACE: return "iface";
    case WSAP_SYM_MODULE: return "mod";
    case WSAP_SYM_CONSTANT: return "const";
    case WSAP_SYM_VARIABLE: return "var";
    case WSAP_SYM_HEADING: return "heading";
    case WSAP_SYM_SECTION: return "section";
    default: return "sym";
    }
}

static const char *severity_name(enum editor_severity sev)
{
    switch (sev) {
    case EDITOR_SEVERITY_ERROR: return "error";
    case EDITOR_SEVERITY_WARNING: return "warning";
    case EDITOR_SEVERITY_INFO: return "info";
    case EDITOR_SEVERITY_HINT: return "hint";
    default: return "info";
    }
}

static bool modal_is_free_text(wsap_modal_kind kind)
{
    return kind == WSAP_MODAL_PROMPT ||
           kind == WSAP_MODAL_GO_TO_LINE ||
           kind == WSAP_MODAL_KEYSTROKE;
}

static bool modal_is_picker(wsap_modal_kind kind)
{
    return kind != WSAP_MODAL_NONE && !modal_is_free_text(kind);
}

static bool modal_uses_fuzzy_filter(const wsap_ide *ide)
{
    if (!ide) return false;
    const wsap_modal_extra *ex = modal_extra_get(ide);
    if (ex && (ex->char_palette_active || ex->snippet_picker_active)) {
        return true;
    }
    if (ide->modal_kind == WSAP_MODAL_NEW_PROCESS) {
        return ide->new_process_tab == 2 || ide->new_process_tab == 3;
    }
    if (ide->modal_kind == WSAP_MODAL_WEB_THEMES) {
        return ex && ex->theme_response && ex->theme_response->variants;
    }
    return modal_is_picker(ide->modal_kind);
}

static bool modal_uses_picker_view(const wsap_ide *ide)
{
    if (!ide || ide->modal_kind == WSAP_MODAL_NONE) return false;
    const wsap_modal_extra *ex = modal_extra_get(ide);
    if (ex && (ex->confirm_active || ex->km_mode != WSAP_KM_MODE_NONE ||
               ex->extensions_active || ex->text_prompt_active)) {
        return false;
    }
    if (ex && (ex->char_palette_active || ex->snippet_picker_active)) {
        return true;
    }
    return modal_is_picker(ide->modal_kind);
}

static uint64_t ascii_mask_for_str(const char *s)
{
    if (!s) return 0u;
    static uint64_t lut[256];
    static bool lut_inited = false;
    if (!lut_inited) {
        for (unsigned c = 0u; c < 256u; c++) {
            unsigned lc = (c >= 'A' && c <= 'Z') ? (c + ('a' - 'A')) : c;
            if (lc >= 'a' && lc <= 'z') {
                lut[c] = 1ULL << (lc - 'a');
            } else if (lc >= '0' && lc <= '9') {
                lut[c] = 1ULL << (26u + (lc - '0'));
            } else if (lc == '/') {
                lut[c] = 1ULL << 36u;
            } else if (lc == '.') {
                lut[c] = 1ULL << 37u;
            } else if (lc == '_') {
                lut[c] = 1ULL << 38u;
            } else if (lc == '-') {
                lut[c] = 1ULL << 39u;
            } else if (lc == ':') {
                lut[c] = 1ULL << 40u;
            } else if (lc == ' ') {
                lut[c] = 1ULL << 41u;
            } else if (lc < 0x80u) {
                lut[c] = 1ULL << (42u + (lc % 21u));
            } else {
                lut[c] = 1ULL << 63u;
            }
        }
        lut_inited = true;
    }
    uint64_t m = 0u;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        m |= lut[*p];
    }
    return m;
}

static inline bool is_subseq_ci(const char *query, const char *cand)
{
    if (!query || !cand) return false;
    const unsigned char *q = (const unsigned char *)query;
    const unsigned char *c = (const unsigned char *)cand;
    while (*q) {
        unsigned char qc = *q;
        if (qc >= 'A' && qc <= 'Z') qc = (unsigned char)(qc + ('a' - 'A'));
        while (*c) {
            unsigned char cc = *c++;
            if (cc >= 'A' && cc <= 'Z') cc = (unsigned char)(cc + ('a' - 'A'));
            if (cc == qc) goto matched_char;
        }
        return false;
    matched_char:
        q++;
    }
    return true;
}

static void picker_mark_items_changed(wsap_ide *ide)
{
    if (!ide) return;
    wsap_modal_extra *ex = modal_extra_ensure(ide);
    if (!ex) return;
    ex->items_gen++;
    if (ex->items_gen == 0u) ex->items_gen = 1u;
    ex->query_gen++;
    if (ex->query_gen == 0u) ex->query_gen = 1u;
    ex->scored_items_gen = 0u;
    ex->scored_query[0] = '\0';
    ex->items_order_dirty = false;
    ex->tracked_items_ptr = ide->picker_items;
    ex->tracked_items_count = ide->picker_count;
    ex->matched_count = ide->picker_count;

    size_t n = ide->picker_count;
    if (n == 0u) {
        ex->item_masks_count = 0u;
        return;
    }
    if (n > ex->item_masks_cap) {
        size_t ncap = ex->item_masks_cap ? ex->item_masks_cap : 64u;
        while (ncap < n) {
            if (ncap > SIZE_MAX / 2u) {
                ncap = n;
                break;
            }
            ncap *= 2u;
        }
        wsap_picker_mask *grown = realloc(ex->item_masks, ncap * sizeof(*grown));
        if (!grown) {
            ex->item_masks_count = 0u;
            return;
        }
        ex->item_masks = grown;
        ex->item_masks_cap = ncap;
    }
    for (size_t i = 0u; i < n; i++) {
        const wsap_picker_entry *e = &ide->picker_items[i];
        ex->item_masks[i].label = ascii_mask_for_str(e->label);
        ex->item_masks[i].detail = ascii_mask_for_str(e->detail);
    }
    ex->item_masks_count = n;
}

static uint64_t modal_monotonic_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0u;
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static uint64_t fnv1a_u64(uint64_t h, uint64_t v)
{
    for (int i = 0; i < 8; i++) {
        h ^= (v >> (i * 8)) & 0xFFu;
        h *= 1099511628211ULL;
    }
    return h;
}

static uint64_t fnv1a_str(uint64_t h, const char *s)
{
    if (!s) return fnv1a_u64(h, 0u);
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        h ^= *p;
        h *= 1099511628211ULL;
    }
    h ^= 0xFFu;
    h *= 1099511628211ULL;
    return h;
}

static uint64_t fnv1a_stat_dir(uint64_t h, const char *path)
{
    struct stat st;
    if (!path || stat(path, &st) != 0) {
        return fnv1a_u64(h, 0xBAD0ULL);
    }
#if defined(__APPLE__)
#  if !defined(_POSIX_C_SOURCE) || defined(_DARWIN_C_SOURCE)
    uint64_t mtime_ns = (uint64_t)st.st_mtimespec.tv_sec * 1000000000ULL +
                        (uint64_t)st.st_mtimespec.tv_nsec;
    uint64_t ctime_ns = (uint64_t)st.st_ctimespec.tv_sec * 1000000000ULL +
                        (uint64_t)st.st_ctimespec.tv_nsec;
#  else
    uint64_t mtime_ns = (uint64_t)st.st_mtime * 1000000000ULL +
                        (uint64_t)st.st_mtimensec;
    uint64_t ctime_ns = (uint64_t)st.st_ctime * 1000000000ULL +
                        (uint64_t)st.st_ctimensec;
#  endif
#elif defined(_POSIX_C_SOURCE) && _POSIX_C_SOURCE >= 200809L
    uint64_t mtime_ns = (uint64_t)st.st_mtim.tv_sec * 1000000000ULL +
                        (uint64_t)st.st_mtim.tv_nsec;
    uint64_t ctime_ns = (uint64_t)st.st_ctim.tv_sec * 1000000000ULL +
                        (uint64_t)st.st_ctim.tv_nsec;
#else
    uint64_t mtime_ns = (uint64_t)st.st_mtime * 1000000000ULL;
    uint64_t ctime_ns = (uint64_t)st.st_ctime * 1000000000ULL;
#endif
    h = fnv1a_u64(h, (uint64_t)st.st_ino);
    h = fnv1a_u64(h, (uint64_t)st.st_nlink);
    h = fnv1a_u64(h, (uint64_t)st.st_size);
    h = fnv1a_u64(h, mtime_ns);
    h = fnv1a_u64(h, ctime_ns);
    return h;
}

static uint64_t file_cache_compute_sig(const wsap_project *proj)
{
    uint64_t h = 14695981039346656037ULL;
    if (!proj) return h;
    size_t rc = wsap_project_root_count(proj);
    size_t ec = wsap_project_entry_count(proj);
    h = fnv1a_u64(h, (uint64_t)rc);
    h = fnv1a_u64(h, (uint64_t)ec);
    for (size_t i = 0u; i < rc; i++) {
        const char *rp = wsap_project_root_path(proj, i);
        h = fnv1a_str(h, rp);
        h = fnv1a_stat_dir(h, rp);
    }
    /* Also stat expanded project subdirectories (capped) to catch changes immediately. */
    size_t stat_dirs = 0u;
    for (size_t i = 0u; i < ec && stat_dirs < 64u; i++) {
        const wsap_project_entry *ent = wsap_project_entry_get(proj, i);
        if (ent && ent->is_dir && ent->is_expanded && ent->depth > 0u && ent->path) {
            h = fnv1a_stat_dir(h, ent->path);
            stat_dirs++;
        }
    }
    return h;
}

static void file_cache_invalidate(wsap_ide *ide)
{
    wsap_modal_extra *ex = modal_extra_get(ide);
    if (!ex) return;
    ex->cached_files_valid = false;
}

void wsap_modals_invalidate_file_cache(wsap_ide *ide)
{
    file_cache_invalidate(ide);
}

static void picker_clear(wsap_ide *ide)
{
    if (!ide) return;
    for (size_t i = 0u; i < ide->picker_count; i++) {
        free(ide->picker_items[i].label);
        free(ide->picker_items[i].detail);
        free(ide->picker_items[i].payload);
    }
    free(ide->picker_items);
    ide->picker_items = NULL;
    ide->picker_count = 0u;
    ide->picker_selected = 0u;
    wsap_modal_extra *ex = modal_extra_get(ide);
    if (ex) {
        ex->items_gen++;
        if (ex->items_gen == 0u) ex->items_gen = 1u;
        ex->query_gen++;
        if (ex->query_gen == 0u) ex->query_gen = 1u;
        ex->scored_items_gen = 0u;
        ex->scored_query[0] = '\0';
        ex->items_order_dirty = false;
        ex->item_masks_count = 0u;
        ex->tracked_items_ptr = NULL;
        ex->tracked_items_count = 0u;
        ex->matched_count = 0u;
    }
}

static bool picker_push(wsap_picker_entry **items, size_t *count, size_t *cap,
                        const char *label, const char *detail,
                        const char *payload, int index)
{
    if (*count == *cap) {
        size_t ncap = *cap ? *cap * 2u : 32u;
        wsap_picker_entry *grown = realloc(*items, ncap * sizeof(*grown));
        if (!grown) return false;
        *items = grown;
        *cap = ncap;
    }
    char *lcopy = strdup(label ? label : "");
    char *dcopy = detail ? strdup(detail) : NULL;
    char *pcopy = payload ? strdup(payload) : NULL;
    if (!lcopy || (detail && !dcopy) || (payload && !pcopy)) {
        free(lcopy);
        free(dcopy);
        free(pcopy);
        return false;
    }
    wsap_picker_entry *e = &(*items)[(*count)++];
    *e = (wsap_picker_entry){
        .label = lcopy, .detail = dcopy, .payload = pcopy, .index = index,
    };
    return true;
}

static bool parse_size_arg(const char *text, size_t *out)
{
    if (!text || !text[0] || !out) return false;
    errno = 0;
    char *end = NULL;
    unsigned long long v = strtoull(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0') return false;
    *out = (size_t)v;
    return true;
}

static bool parse_int64_arg(const char *text, int64_t *out)
{
    if (!text || !text[0] || !out) return false;
    errno = 0;
    char *end = NULL;
    long long v = strtoll(text, &end, 10);
    if (errno != 0 || end == text || *end != '\0') return false;
    *out = (int64_t)v;
    return true;
}

static bool parse_location_payload(const char *payload, char *path_out, size_t path_cap,
                                   uint32_t *line_out, uint32_t *col_out)
{
    if (!payload || !path_out || path_cap == 0u || !line_out || !col_out) return false;
    const char *sep2 = strrchr(payload, '\t');
    if (!sep2) return false;
    const char *sep1 = sep2;
    while (sep1 > payload && sep1[-1] != '\t') sep1--;
    if (sep1 == payload) return false;
    sep1--;

    size_t plen = (size_t)(sep1 - payload);
    if (plen >= path_cap) plen = path_cap - 1u;
    memcpy(path_out, payload, plen);
    path_out[plen] = '\0';

    size_t line = 0u;
    size_t col = 0u;
    char line_buf[32];
    size_t llen = (size_t)(sep2 - (sep1 + 1));
    if (llen >= sizeof(line_buf)) llen = sizeof(line_buf) - 1u;
    memcpy(line_buf, sep1 + 1, llen);
    line_buf[llen] = '\0';
    parse_size_arg(line_buf, &line);
    parse_size_arg(sep2 + 1, &col);
    *line_out = (uint32_t)line;
    *col_out = (uint32_t)col;
    return true;
}

static bool resolve_path(const wsap_ide *ide, const char *input, const char *base_dir,
                         char *out, size_t cap)
{
    if (!input || !input[0] || !out || cap == 0u) return false;
    if (input[0] == '/') {
        int n = snprintf(out, cap, "%s", input);
        return n > 0 && (size_t)n < cap;
    }
    const char *root = base_dir;
    if ((!root || !root[0]) && ide && ide->project && wsap_project_root_count(ide->project) > 0u) {
        root = wsap_project_root_path(ide->project, 0u);
    }
    if (!root || !root[0]) {
        int n = snprintf(out, cap, "%s", input);
        return n > 0 && (size_t)n < cap;
    }
    size_t rlen = strlen(root);
    bool has_slash = rlen > 0u && root[rlen - 1u] == '/';
    int n = snprintf(out, cap, has_slash ? "%s%s" : "%s/%s", root, input);
    return n > 0 && (size_t)n < cap;
}

static void parent_dir_of(const char *path, char *out, size_t cap)
{
    if (!out || cap == 0u) return;
    out[0] = '\0';
    if (!path || !path[0]) return;
    const char *slash = strrchr(path, '/');
    if (!slash) return;
    if (slash == path) {
        snprintf(out, cap, "/");
        return;
    }
    size_t len = (size_t)(slash - path);
    if (len >= cap) len = cap - 1u;
    memcpy(out, path, len);
    out[len] = '\0';
}

static bool jump_editor_to_line_col(wsap_editor_view *ev, uint32_t line_1based, uint32_t col_1based)
{
    if (!ev || !ev->doc || line_1based == 0u) return false;
    const struct editor_text *text = editor_document_text(ev->doc);
    uint32_t line_count = editor_text_line_count(text);
    if (line_count == 0u) return false;
    uint32_t target_line = line_1based - 1u;
    if (target_line >= line_count) target_line = line_count - 1u;
    struct editor_line li;
    if (!editor_text_line(text, target_line, &li)) return false;
    uint64_t col = col_1based > 0u ? (uint64_t)(col_1based - 1u) : 0u;
    if (col > li.length) col = li.length;
    uint64_t off = li.start + col;
    wsap_cursors_set(&ev->cursors, off, off);
    wsap_editor_view_scroll_to_caret(ev);
    wui_tk_widget_invalidate_flags(&ev->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    return true;
}

static void focus_active_content(wsap_ide *ide)
{
    if (!ide) return;
    wsap_tab *tab = wsap_ide_active_tab(ide);
    if (!tab) {
        ide->focus_part = WSAP_FOCUS_EDITOR;
        return;
    }
    wui_tk_widget *target = NULL;
    switch (tab->kind) {
    case WSAP_ITEM_EDITOR:
    case WSAP_ITEM_DIFF:
        ide->focus_part = WSAP_FOCUS_EDITOR;
        if (tab->editor) target = &tab->editor->widget;
        break;
    case WSAP_ITEM_TERMINAL:
        ide->focus_part = WSAP_FOCUS_TERMINAL;
        if (tab->term_view) target = &tab->term_view->widget;
        break;
    case WSAP_ITEM_MARKDOWN:
        ide->focus_part = WSAP_FOCUS_MARKDOWN;
        if (tab->md_view) target = &tab->md_view->widget;
        break;
    case WSAP_ITEM_IMAGE:
    case WSAP_ITEM_SVG:
        ide->focus_part = WSAP_FOCUS_IMAGE;
        if (tab->img_view) target = &tab->img_view->widget;
        break;
    case WSAP_ITEM_TABLE:
        ide->focus_part = WSAP_FOCUS_TABLE;
        if (tab->table_view) target = &tab->table_view->widget;
        break;
    case WSAP_ITEM_NOTEBOOK:
        ide->focus_part = WSAP_FOCUS_NOTEBOOK;
        if (tab->nb_view) target = &tab->nb_view->widget;
        break;
    case WSAP_ITEM_GIT_GRAPH:
        ide->focus_part = WSAP_FOCUS_GIT_GRAPH;
        if (tab->graph_view) target = &tab->graph_view->widget;
        break;
    case WSAP_ITEM_SETTINGS:
        ide->focus_part = WSAP_FOCUS_SETTINGS;
        target = tab->custom_root;
        break;
    case WSAP_ITEM_KEYMAP:
        ide->focus_part = WSAP_FOCUS_KEYMAP;
        target = tab->custom_root;
        break;
    default:
        ide->focus_part = WSAP_FOCUS_EDITOR;
        target = tab->custom_root;
        break;
    }
    if (target) wui_tk_widget_focus(target);
}

static size_t modal_visible_count(const wsap_ide *ide)
{
    if (!ide || ide->picker_count == 0u) return 0u;
    if (!modal_uses_fuzzy_filter(ide) || !ide->modal_query[0]) {
        return ide->picker_count;
    }
    if (ide->modal_kind == WSAP_MODAL_PROJECT_SYMBOLS) {
        return ide->picker_count;
    }
    const wsap_modal_extra *ex = modal_extra_get(ide);
    if (ex &&
        ex->tracked_items_ptr == ide->picker_items &&
        ex->tracked_items_count == ide->picker_count &&
        ex->scored_items_gen == ex->items_gen &&
        strcmp(ex->scored_query, ide->modal_query) == 0) {
        return ex->matched_count;
    }
    size_t n = 0u;
    for (size_t i = 0u; i < ide->picker_count; i++) {
        if (ide->picker_items[i].score >= 0) n++;
    }
    return n;
}

static int picker_entry_cmp(const void *a, const void *b)
{
    const wsap_picker_entry *ea = a;
    const wsap_picker_entry *eb = b;
    if (ea->score != eb->score) {
        return (ea->score > eb->score) ? -1 : 1;
    }
    if (ea->index != eb->index) {
        return (ea->index < eb->index) ? -1 : 1;
    }
    return 0;
}

static inline bool picker_entry_less(const wsap_picker_entry *a, const wsap_picker_entry *b)
{
    if (a->score != b->score) return a->score > b->score;
    return a->index < b->index;
}

static inline void picker_swap(wsap_picker_entry *items, wsap_picker_mask *masks,
                               size_t a, size_t b)
{
    if (a == b) return;
    wsap_picker_entry te = items[a];
    items[a] = items[b];
    items[b] = te;
    if (masks) {
        wsap_picker_mask tm = masks[a];
        masks[a] = masks[b];
        masks[b] = tm;
    }
}

static void picker_insertion_sort(wsap_picker_entry *items, wsap_picker_mask *masks,
                                  size_t lo, size_t hi)
{
    for (size_t i = lo + 1u; i < hi; i++) {
        wsap_picker_entry key = items[i];
        wsap_picker_mask km = masks ? masks[i] : (wsap_picker_mask){ 0u, 0u };
        size_t j = i;
        while (j > lo && picker_entry_less(&key, &items[j - 1u])) {
            items[j] = items[j - 1u];
            if (masks) masks[j] = masks[j - 1u];
            j--;
        }
        items[j] = key;
        if (masks) masks[j] = km;
    }
}

static void picker_sift_down(wsap_picker_entry *items, wsap_picker_mask *masks,
                             size_t base, size_t root, size_t len)
{
    for (;;) {
        size_t left = root * 2u + 1u;
        if (left >= len) break;
        size_t largest = root;
        if (picker_entry_less(&items[base + largest], &items[base + left])) {
            largest = left;
        }
        size_t right = left + 1u;
        if (right < len && picker_entry_less(&items[base + largest], &items[base + right])) {
            largest = right;
        }
        if (largest == root) break;
        picker_swap(items, masks, base + root, base + largest);
        root = largest;
    }
}

static void picker_heapsort(wsap_picker_entry *items, wsap_picker_mask *masks,
                            size_t lo, size_t hi)
{
    size_t len = hi - lo;
    if (len < 2u) return;
    for (size_t i = len / 2u; i > 0u; i--) {
        picker_sift_down(items, masks, lo, i - 1u, len);
    }
    for (size_t end = len - 1u; end > 0u; end--) {
        picker_swap(items, masks, lo, lo + end);
        picker_sift_down(items, masks, lo, 0u, end);
    }
}

static void picker_introsort_rec(wsap_picker_entry *items, wsap_picker_mask *masks,
                                 size_t lo, size_t hi, int depth_limit)
{
    while (hi - lo > 16u) {
        if (depth_limit <= 0) {
            picker_heapsort(items, masks, lo, hi);
            return;
        }
        depth_limit--;
        size_t mid = lo + (hi - lo) / 2u;
        size_t last = hi - 1u;
        if (picker_entry_less(&items[mid], &items[lo])) picker_swap(items, masks, lo, mid);
        if (picker_entry_less(&items[last], &items[lo])) picker_swap(items, masks, lo, last);
        if (picker_entry_less(&items[last], &items[mid])) picker_swap(items, masks, mid, last);
        wsap_picker_entry pivot = items[mid];
        size_t i = lo;
        size_t j = last;
        for (;;) {
            while (picker_entry_less(&items[i], &pivot)) i++;
            while (picker_entry_less(&pivot, &items[j])) j--;
            if (i >= j) break;
            picker_swap(items, masks, i, j);
            i++;
            j--;
        }
        size_t split = j + 1u;
        if (split - lo < hi - split) {
            picker_introsort_rec(items, masks, lo, split, depth_limit);
            lo = split;
        } else {
            picker_introsort_rec(items, masks, split, hi, depth_limit);
            hi = split;
        }
    }
    picker_insertion_sort(items, masks, lo, hi);
}

static void picker_sort_paired(wsap_picker_entry *items, wsap_picker_mask *masks, size_t n)
{
    if (!items || n < 2u) return;
    int depth_limit = 0;
    for (size_t k = n; k > 1u; k >>= 1u) depth_limit += 2;
    picker_introsort_rec(items, masks, 0u, n, depth_limit);
}

static bool query_is_ci_extension(const char *prev, const char *next)
{
    if (!prev || !prev[0] || !next) return false;
    size_t plen = strlen(prev);
    return strncasecmp(next, prev, plen) == 0;
}

static void score_and_sort_items(wsap_ide *ide)
{
    if (!ide) return;
    wsap_modal_extra *ex = modal_extra_ensure(ide);
    if (!ex) return;

    if (ide->picker_count == 0u) {
        ex->matched_count = 0u;
        ex->scored_items_gen = ex->items_gen;
        snprintf(ex->scored_query, sizeof(ex->scored_query), "%s", ide->modal_query);
        return;
    }

    if (ex->tracked_items_ptr != ide->picker_items ||
        ex->tracked_items_count != ide->picker_count) {
        picker_mark_items_changed(ide);
    }

    /* Project Symbols are pre-scored and sorted by the background symbol worker. */
    if (ide->modal_kind == WSAP_MODAL_PROJECT_SYMBOLS) {
        if (ex->scored_items_gen != ex->items_gen ||
            strcmp(ex->scored_query, ide->modal_query) != 0) {
            ex->query_gen++;
            if (ex->query_gen == 0u) ex->query_gen = 1u;
            ex->scored_items_gen = ex->items_gen;
            snprintf(ex->scored_query, sizeof(ex->scored_query), "%s", ide->modal_query);
        }
        ex->matched_count = ide->picker_count;
        return;
    }

    if (!modal_uses_fuzzy_filter(ide) || !ide->modal_query[0]) {
        if (ex->scored_items_gen == ex->items_gen &&
            ex->scored_query[0] == '\0' && !ex->items_order_dirty) {
            return;
        }
        size_t n = ide->picker_count;
        bool sorted = true;
        for (size_t i = 0u; i < n; i++) {
            ide->picker_items[i].score = 0;
            if (i > 0u && ide->picker_items[i - 1u].index > ide->picker_items[i].index) {
                sorted = false;
            }
        }
        wsap_picker_mask *masks = (ex->item_masks_count == n) ? ex->item_masks : NULL;
        if (!sorted) {
            picker_sort_paired(ide->picker_items, masks, n);
        }
        ex->matched_count = n;
        ex->scored_items_gen = ex->items_gen;
        ex->scored_query[0] = '\0';
        ex->items_order_dirty = false;
        ex->query_gen++;
        if (ex->query_gen == 0u) ex->query_gen = 1u;
        return;
    }

    if (ex->scored_items_gen == ex->items_gen &&
        strcmp(ex->scored_query, ide->modal_query) == 0) {
        return;
    }

    size_t n = ide->picker_count;
    size_t scan_n = n;
    if (ex->scored_items_gen == ex->items_gen &&
        query_is_ci_extension(ex->scored_query, ide->modal_query) &&
        ex->matched_count <= n) {
        scan_n = ex->matched_count;
    }

    wsap_picker_mask *masks = (ex->item_masks_count == n) ? ex->item_masks : NULL;
    uint64_t q_mask = ascii_mask_for_str(ide->modal_query);
    const char *query = ide->modal_query;
    size_t matched = 0u;

    for (size_t i = 0u; i < scan_n; i++) {
        wsap_picker_entry *e = &ide->picker_items[i];
        int best = -1;
        bool may_match_label = true;
        bool may_match_detail = (e->detail && e->detail[0]);
        bool web_search = ide->modal_kind == WSAP_MODAL_THEMES &&
                          !strcmp(e->payload, THEME_SEARCH_COMMAND);
        if (masks && !web_search) {
            wsap_picker_mask m = masks[i];
            if ((q_mask & ~(m.label | m.detail)) != 0u) {
                e->score = -1;
                continue;
            }
            may_match_label = ((q_mask & ~m.label) == 0u);
            may_match_detail = may_match_detail && ((q_mask & ~m.detail) == 0u);
        }
        if (may_match_label && e->label && e->label[0] && is_subseq_ci(query, e->label)) {
            best = wsap_fuzzy_score(query, e->label, NULL, 0u, NULL);
        }
        if (may_match_detail && is_subseq_ci(query, e->detail)) {
            int s2 = wsap_fuzzy_score(query, e->detail, NULL, 0u, NULL);
            if (s2 > best) best = s2;
        }
        /* Keep the explicit web action available when no local name matches. */
        if (web_search && best < 0) best = 0;
        e->score = best;
        if (best >= 0) {
            if (i != matched) {
                picker_swap(ide->picker_items, masks, matched, i);
            }
            matched++;
        }
    }

    if (matched > 1u) {
        picker_sort_paired(ide->picker_items, masks, matched);
    }

    ex->matched_count = matched;
    ex->scored_items_gen = ex->items_gen;
    snprintf(ex->scored_query, sizeof(ex->scored_query), "%s", ide->modal_query);
    ex->items_order_dirty = true;
    ex->query_gen++;
    if (ex->query_gen == 0u) ex->query_gen = 1u;
}

static const wsap_lsp_cmd_item *lsp_cmd_for_payload(const char *payload)
{
    if (!payload) return NULL;
    size_t count = sizeof(WSAP_LSP_CMD_ITEMS) / sizeof(WSAP_LSP_CMD_ITEMS[0]);
    for (size_t i = 0u; i < count; i++) {
        if (WSAP_LSP_CMD_ITEMS[i].payload &&
            strcmp(WSAP_LSP_CMD_ITEMS[i].payload, payload) == 0) {
            return &WSAP_LSP_CMD_ITEMS[i];
        }
    }
    return NULL;
}

static const wsap_lsp_cmd_item *lsp_selected_cmd(const wsap_ide *ide)
{
    if (!ide || ide->modal_kind != WSAP_MODAL_LSP_COMMANDS || !ide->picker_items) {
        return NULL;
    }
    size_t visible = modal_visible_count(ide);
    if (visible == 0u || ide->picker_selected >= visible) return NULL;
    const wsap_picker_entry *entry = &ide->picker_items[ide->picker_selected];
    return lsp_cmd_for_payload(entry->payload);
}

static void lsp_selector_sync_selection(wsap_ide *ide)
{
    if (!ide || ide->modal_kind != WSAP_MODAL_LSP_COMMANDS) return;
    wsap_modal_extra *ex = modal_extra_ensure(ide);
    const wsap_lsp_cmd_item *cmd = lsp_selected_cmd(ide);
    const char *payload = cmd ? cmd->payload : "";
    if (ex && strcmp(ex->lsp_args_payload, payload) != 0) {
        snprintf(ex->lsp_args_payload, sizeof(ex->lsp_args_payload), "%s", payload);
        ide->lsp_args_query[0] = '\0';
    }
    if (!cmd || !cmd->takes_args) {
        ide->lsp_args_query[0] = '\0';
        ide->lsp_args_focused = false;
    }
}

static void lsp_selector_update_focus_hint(wsap_ide *ide)
{
    wsap_modal_extra *ex = modal_extra_get(ide);
    if (!ex || !ex->lsp_focus_hint || ide->modal_kind != WSAP_MODAL_LSP_COMMANDS) return;
    const wsap_lsp_cmd_item *cmd = lsp_selected_cmd(ide);
    bool args_available = cmd && cmd->takes_args;
    bool args_focused = args_available && ide->lsp_args_focused;
    char text[192];
    if (modal_visible_count(ide) == 0u) {
        snprintf(text, sizeof(text), "Command filter focused — no matching commands");
    } else if (args_focused) {
        snprintf(text, sizeof(text),
                 "Arguments for %s focused — Tab switches to command filter", cmd->label);
    } else if (args_available) {
        snprintf(text, sizeof(text),
                 "Command filter focused — Tab switches to arguments for %s", cmd->label);
    } else {
        snprintf(text, sizeof(text),
                 "Command filter focused — selected command takes no arguments");
    }
    wui_tk_label_set_text(ex->lsp_focus_hint, text);
    wui_tk_widget_set_class(wui_tk_label_widget(ex->lsp_focus_hint),
                            args_focused ? "ide-row active" : "ide-row-muted");
}

static void lsp_selector_focus_active_field(wsap_ide *ide)
{
    if (!ide || ide->modal_kind != WSAP_MODAL_LSP_COMMANDS) return;
    wsap_modal_extra *ex = modal_extra_get(ide);
    if (ide->lsp_args_focused && ex && ex->lsp_args_input) {
        wui_tk_widget_focus(wui_tk_input_widget(ex->lsp_args_input));
    } else if (ide->modal_input) {
        wui_tk_widget_focus(wui_tk_input_widget(ide->modal_input));
    }
}

static void lsp_selector_sync_chrome(wsap_ide *ide)
{
    if (!ide || ide->modal_kind != WSAP_MODAL_LSP_COMMANDS) return;
    wsap_modal_extra *ex = modal_extra_get(ide);
    if (!ex) return;
    lsp_selector_update_focus_hint(ide);
    const wsap_lsp_cmd_item *cmd = lsp_selected_cmd(ide);
    bool takes_args = (cmd && cmd->takes_args);
    if (ex->lsp_args_row) {
        wui_tk_widget_set_hidden(ex->lsp_args_row, !takes_args);
    }
    if (ex->lsp_args_input && takes_args) {
        wui_tk_input_set_placeholder(
            ex->lsp_args_input,
            cmd->args_placeholder ? cmd->args_placeholder : "Arguments...");
        const char *cur = wui_tk_input_text(ex->lsp_args_input);
        if (!cur || strcmp(cur, ide->lsp_args_query) != 0) {
            wui_tk_input_set_text(ex->lsp_args_input, ide->lsp_args_query);
        }
        if (ide->lsp_args_focused) {
            wui_tk_widget_focus(wui_tk_input_widget(ex->lsp_args_input));
        }
    } else if (!takes_args && ide->modal_input &&
               ex->lsp_args_input &&
               wui_tk_widget_has_focus(wui_tk_input_widget(ex->lsp_args_input))) {
        wui_tk_widget_focus(wui_tk_input_widget(ide->modal_input));
    }
}

bool wsap_modals_toggle_lsp_arguments_focus(wsap_ide *ide)
{
    if (!ide || ide->modal_kind != WSAP_MODAL_LSP_COMMANDS) return false;
    const wsap_lsp_cmd_item *cmd = lsp_selected_cmd(ide);
    if (!cmd || !cmd->takes_args) {
        if (ide->lsp_args_focused) {
            ide->lsp_args_focused = false;
            lsp_selector_sync_chrome(ide);
            lsp_selector_focus_active_field(ide);
        }
        return false;
    }
    ide->lsp_args_focused = !ide->lsp_args_focused;
    lsp_selector_sync_chrome(ide);
    lsp_selector_focus_active_field(ide);
    return true;
}

static void lsp_args_changed(wui_tk_input *in, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide || !in || ide->modal_kind != WSAP_MODAL_LSP_COMMANDS) return;
    const char *text = wui_tk_input_text(in);
    snprintf(ide->lsp_args_query, sizeof(ide->lsp_args_query), "%s", text ? text : "");
    ide->lsp_args_focused = true;
    lsp_selector_update_focus_hint(ide);
}

static void lsp_args_submitted(wui_tk_input *in, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide || !in || ide->modal_kind != WSAP_MODAL_LSP_COMMANDS) return;
    const char *text = wui_tk_input_text(in);
    snprintf(ide->lsp_args_query, sizeof(ide->lsp_args_query), "%s", text ? text : "");
    wsap_modals_confirm(ide, false);
}

static bool lsp_args_key_capture(wui_tk_widget *widget, const wui_tk_ui_event *event, void *ud)
{
    (void)widget;
    wsap_ide *ide = ud;
    if (!ide || !event || event->kind != WUI_TK_EVENT_KEY || !event->data.key.pressed) {
        return false;
    }
    if (ide->modal_kind != WSAP_MODAL_LSP_COMMANDS) return false;
    const wui_tk_key_event *ke = &event->data.key;
    switch ((wui_tk_ui_key)ke->key) {
    case WUI_TK_UI_KEY_ESCAPE:
        wsap_modals_close(ide);
        return true;
    case WUI_TK_UI_KEY_TAB:
        (void)wsap_modals_toggle_lsp_arguments_focus(ide);
        return true;
    case WUI_TK_UI_KEY_ENTER:
    case WUI_TK_UI_KEY_KP_ENTER:
        if (!ke->repeat) {
            wsap_modal_extra *ex = modal_extra_get(ide);
            if (ex && ex->lsp_args_input) {
                const char *text = wui_tk_input_text(ex->lsp_args_input);
                snprintf(ide->lsp_args_query, sizeof(ide->lsp_args_query), "%s",
                         text ? text : "");
            }
            bool secondary = (ke->mods & (WUI_TK_UI_MOD_SHIFT | WUI_TK_UI_MOD_ALT |
                                          WUI_TK_UI_MOD_CTRL)) != 0u;
            wsap_modals_confirm(ide, secondary);
        }
        return true;
    default:
        break;
    }
    return false;
}

static bool lsp_json_encode_string(const char *text, char *out, size_t cap)
{
    if (!out || cap == 0u) return false;
    out[0] = '\0';
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) return false;
    yyjson_mut_val *val = yyjson_mut_strcpy(doc, text ? text : "");
    if (!val) {
        yyjson_mut_doc_free(doc);
        return false;
    }
    yyjson_mut_doc_set_root(doc, val);
    char *json = yyjson_mut_val_write(val, 0, NULL);
    yyjson_mut_doc_free(doc);
    if (!json) return false;
    size_t len = strlen(json);
    bool ok = len + 1u <= cap;
    if (ok) memcpy(out, json, len + 1u);
    free(json);
    return ok;
}

static void build_key_hint_index(const wsap_keymap *km, const wsap_keybinding **out_hints)
{
    memset(out_hints, 0, (size_t)WSAP_ACT_COUNT * sizeof(*out_hints));
    if (!km) return;
    size_t count = wsap_keymap_count(km);
    /* Walk forward so later override bindings replace earlier defaults. */
    for (size_t i = 0u; i < count; i++) {
        const wsap_keybinding *kb = wsap_keymap_get(km, i);
        if (!kb || kb->is_unbind) continue;
        if (kb->action_id > WSAP_ACT_NONE && kb->action_id < WSAP_ACT_COUNT) {
            out_hints[kb->action_id] = kb;
        }
    }
}

static void append_symbols_from_syntax(const wsap_ide *ide,
                                       struct wsap_syntax *syn,
                                       const char *path,
                                       bool include_rel_path,
                                       size_t max_add,
                                       wsap_picker_entry **items,
                                       size_t *count,
                                       size_t *cap)
{
    if (!syn || max_add == 0u) return;
    size_t total = wsap_syntax_symbols(syn, NULL, 0u);
    if (total == 0u) return;
    if (total > max_add) total = max_add;
    struct wsap_symbol *syms = calloc(total, sizeof(*syms));
    if (!syms) return;
    size_t got = wsap_syntax_symbols(syn, syms, total);
    if (got > total) got = total;
    const char *rel = (include_rel_path && path && path[0]) ? relative_to_root(ide, path) : NULL;
    for (size_t i = 0u; i < got; i++) {
        char detail[320];
        if (rel && rel[0]) {
            snprintf(detail, sizeof(detail), "%s  %s:%u",
                     symbol_kind_name(syms[i].kind), rel, syms[i].start_line + 1u);
        } else {
            snprintf(detail, sizeof(detail), "%s  :%u",
                     symbol_kind_name(syms[i].kind), syms[i].start_line + 1u);
        }
        char payload[1280];
        snprintf(payload, sizeof(payload), "%s\t%u\t%u",
                 path ? path : "", syms[i].start_line + 1u, syms[i].start_col + 1u);
        picker_push(items, count, cap, syms[i].name, detail, payload, (int)*count);
    }
    free(syms);
}

static void populate_dap_configs(const wsap_ide *ide, wsap_picker_entry **items,
                                 size_t *count, size_t *cap)
{
    if (!ide || !ide->dap) return;
    size_t n = wsap_dap_config_count(ide->dap);
    for (size_t i = 0u; i < n; i++) {
        const wsap_dap_config *cfg = wsap_dap_config_get(ide->dap, i);
        if (!cfg) continue;
        const char *label = (cfg->label && cfg->label[0])
            ? cfg->label
            : (cfg->program && cfg->program[0] ? cfg->program : "Debug Session");
        char detail[256];
        snprintf(detail, sizeof(detail), "%s  %s",
                 cfg->request ? cfg->request : "launch",
                 cfg->adapter ? cfg->adapter : "");
        char payload[32];
        snprintf(payload, sizeof(payload), "%zu", i);
        picker_push(items, count, cap, label, detail, payload, (int)i);
    }
}

static void populate_tasks(const wsap_ide *ide, wsap_picker_entry **items,
                           size_t *count, size_t *cap)
{
    if (!ide) return;
    for (size_t i = 0u; i < ide->tasks.count; i++) {
        const wsap_task *t = &ide->tasks.items[i];
        char cmd[512];
        if (!wsap_tasks_build_cmdline(t, cmd, sizeof(cmd))) {
            snprintf(cmd, sizeof(cmd), "%s", t->command ? t->command : "");
        }
        char payload[32];
        snprintf(payload, sizeof(payload), "%zu", i);
        picker_push(items, count, cap, t->label ? t->label : cmd, cmd, payload, (int)i);
    }
}

static void modal_placeholder_for(const wsap_ide *ide, char *out, size_t cap)
{
    const wsap_modal_extra *ex = modal_extra_get(ide);
    if (ex && ex->char_palette_active) {
        snprintf(out, cap, "Search symbol, category, or U+code...");
        return;
    }
    if (ex && ex->snippet_picker_active) {
        snprintf(out, cap, "Search installed VSIX snippets...");
        return;
    }
    switch (ide->modal_kind) {
    case WSAP_MODAL_COMMAND_PALETTE: snprintf(out, cap, "Run a command..."); break;
    case WSAP_MODAL_FILE_FINDER: snprintf(out, cap, "Search files..."); break;
    case WSAP_MODAL_PROJECT_SYMBOLS: snprintf(out, cap, "Search project symbols..."); break;
    case WSAP_MODAL_OUTLINE: snprintf(out, cap, "Filter symbols in active file..."); break;
    case WSAP_MODAL_TAB_SWITCHER: snprintf(out, cap, "Switch tab (Shift+Del to close)..."); break;
    case WSAP_MODAL_RECENT_PROJECTS: snprintf(out, cap, "Open recent project (Shift+Del to remove)..."); break;
    case WSAP_MODAL_BRANCHES: snprintf(out, cap, "Checkout branch..."); break;
    case WSAP_MODAL_STASHES: snprintf(out, cap, "Apply stash (Shift+Enter to pop)..."); break;
    case WSAP_MODAL_WORKTREES: snprintf(out, cap, "Open worktree..."); break;
    case WSAP_MODAL_UI_FONT: snprintf(out, cap, "Search installed fonts..."); break;
    case WSAP_MODAL_BUFFER_FONT:
    case WSAP_MODAL_TERMINAL_FONT:
        snprintf(out, cap, "Search installed fonts... Monospaced fonts keep columns aligned.");
        break;
    case WSAP_MODAL_THEMES: snprintf(out, cap, "Select theme..."); break;
    case WSAP_MODAL_WEB_THEMES:
        snprintf(out, cap, "%s", ex && ex->theme_response && ex->theme_response->variants
                 ? "Filter variants..." : "Search Zed and Open VSX...");
        break;
    case WSAP_MODAL_LANGUAGES: snprintf(out, cap, "Select language..."); break;
    case WSAP_MODAL_PYTHON_VENVS: snprintf(out, cap, "Select Python environment..."); break;
    case WSAP_MODAL_ICON_PACKS: snprintf(out, cap, "Select or install icon pack..."); break;
    case WSAP_MODAL_ENCODINGS: snprintf(out, cap, "Select file encoding..."); break;
    case WSAP_MODAL_PROFILES: snprintf(out, cap, "Select settings profile..."); break;
    case WSAP_MODAL_TASKS: snprintf(out, cap, "Run task..."); break;
    case WSAP_MODAL_LSP_COMMANDS: snprintf(out, cap, "Select LSP command..."); break;
    case WSAP_MODAL_DEBUG_SESSIONS: snprintf(out, cap, "Start debug configuration..."); break;
    case WSAP_MODAL_DEBUG_THREADS: snprintf(out, cap, "Select debug thread..."); break;
    case WSAP_MODAL_DIAGNOSTICS: snprintf(out, cap, "Filter diagnostics..."); break;
    case WSAP_MODAL_REFERENCES: snprintf(out, cap, "Filter references..."); break;
    case WSAP_MODAL_GO_TO_LINE: snprintf(out, cap, "line or line:col"); break;
    case WSAP_MODAL_KEYSTROKE: snprintf(out, cap, "Press keys (Enter to confirm, Esc to cancel)..."); break;
    case WSAP_MODAL_NEW_PROCESS:
        if (ide->new_process_tab == 0) snprintf(out, cap, "Command to launch...");
        else if (ide->new_process_tab == 1) snprintf(out, cap, "Process ID (PID) to attach...");
        else if (ide->new_process_tab == 2) snprintf(out, cap, "Filter debug configurations...");
        else snprintf(out, cap, "Filter tasks...");
        break;
    case WSAP_MODAL_PROMPT:
        snprintf(out, cap, "%s", ide->modal_title[0] ? ide->modal_title : "Enter value...");
        break;
    default:
        out[0] = '\0';
        break;
    }
}

static void ensure_sym_index_roots(wsap_ide *ide)
{
    if (!ide) return;
    if (!ide->sym_index) {
        ide->sym_index = wsap_symbol_index_create();
        ide->sym_seq = 0u;
    }
    if (!ide->sym_index) return;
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

static void push_project_symbol(wsap_picker_entry **items, size_t *count, size_t *cap,
                                const char *name, const char *rel, const char *path,
                                uint32_t line, uint32_t col, uint8_t kind,
                                enum wsap_lang lang, int score)
{
    if (!picker_push(items, count, cap, name, rel && *rel ? rel : "Untitled",
                     path ? path : "", (int)*count)) return;
    wsap_picker_entry *e = &(*items)[*count - 1u];
    e->score = score;
    e->symbol_kind = kind;
    e->symbol_lang = (uint8_t)lang;
    e->line = line;
    e->col = col;
}

static void merge_active_editor_symbols(const wsap_ide *ide,
                                        const char *query,
                                        wsap_picker_entry **items,
                                        size_t *count,
                                        size_t *cap,
                                        size_t *out_matched)
{
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    if (!ev || !ev->syntax) return;
    wsap_editor_view_reparse(ev, false);
    const char *path = ev->doc ? editor_document_path(ev->doc) : "";
    const char *rel = (path && path[0]) ? relative_to_root(ide, path) : "";
    size_t total = wsap_syntax_symbols(ev->syntax, NULL, 0u);
    if (total == 0u) return;
    struct wsap_symbol *syms = calloc(total, sizeof(*syms));
    if (!syms) return;
    size_t got = wsap_syntax_symbols(ev->syntax, syms, total);
    size_t qlen = query ? strlen(query) : 0u;
    for (size_t i = 0u; i < got; i++) {
        int score = 0;
        if (qlen > 0u) {
            score = wsap_fuzzy_score(query, syms[i].name, NULL, 0u, NULL);
            if (score < 0) continue;
        } else if (*count >= WSAP_SYMBOL_INDEX_PREVIEW_LIMIT) {
            break;
        }
        if (out_matched) (*out_matched)++;
        push_project_symbol(items, count, cap, syms[i].name, rel, path,
                            syms[i].start_line + 1u, syms[i].start_col + 1u,
                            syms[i].kind, wsap_syntax_lang(ev->syntax), score);
    }
    free(syms);
}

static void dispatch_project_symbol_query(wsap_ide *ide)
{
    if (!ide) return;
    const char *active_path = NULL;
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    if (ev && ev->doc) {
        active_path = editor_document_path(ev->doc);
    }

    picker_clear(ide);
    wsap_picker_entry *items = NULL;
    size_t count = 0u;
    size_t cap = 0u;
    size_t active_matched = 0u;
    merge_active_editor_symbols(ide, ide->modal_query, &items, &count, &cap, &active_matched);
    if (count > 1u) {
        qsort(items, count, sizeof(*items), picker_entry_cmp);
    }
    ide->picker_items = items;
    ide->picker_count = count;
    ide->picker_selected = 0u;
    picker_mark_items_changed(ide);
    ide->sym_total_matched = active_matched;
    ide->sym_partial = false;

    if (ide->sym_index && ide->project && wsap_project_root_count(ide->project) > 0u) {
        ide->sym_scanning = true;
        (void)wsap_symbol_index_query(ide->sym_index, ide->modal_query, active_path);
    } else {
        ide->sym_scanning = false;
    }
}

static void activate_modal_input(wsap_ide *ide);

bool wsap_modals_theme_pending(const wsap_ide *ide)
{
    const wsap_modal_extra *ex = modal_extra_get(ide);
    return ex && ide->modal_kind == WSAP_MODAL_WEB_THEMES && ex->theme_job && !ex->theme_response;
}

static void select_theme(wsap_ide *ide, const char *key, bool installed)
{
    wsap_ide_apply_theme(ide, key);
    if (!wsap_settings_save(&ide->settings)) {
        wsap_ide_show_toast(ide, "Theme applied, but settings could not be saved", NULL);
    } else if (installed) {
        char message[192];
        snprintf(message, sizeof(message), "Installed %s", ide->theme->name);
        wsap_ide_show_toast(ide, message, NULL);
    }
}

static void install_variant(wsap_ide *ide, const wsap_theme_entry *entry)
{
    if (!wsap_theme_install(&ide->installed_themes, entry)) {
        wsap_modals_close(ide);
        wsap_ide_show_toast(ide, "Could not save the theme library", NULL);
        return;
    }
    /* Closing the picker releases the download and its variants. */
    char key[sizeof(entry->key)];
    snprintf(key, sizeof(key), "%s", entry->key);
    wsap_modals_close(ide);
    select_theme(ide, key, true);
}

static bool poll_theme_picker(wsap_ide *ide)
{
    wsap_modal_extra *ex = modal_extra_get(ide);
    const wsap_theme_response *response = wsap_theme_job_poll(ex->theme_job);
    if (!response) return false;
    ex->theme_response = response;
    picker_clear(ide);
    snprintf(ide->modal_title, sizeof(ide->modal_title), "%s", response->status);
    size_t cap = 0;
    if (response->variants) {
        if (!response->variants->next) {
            install_variant(ide, response->variants);
            return true;
        }
        for (const wsap_theme_entry *v = response->variants; v; v = v->next) {
            picker_push(&ide->picker_items, &ide->picker_count, &cap, v->name,
                        v->theme.dark ? "dark" : "light", v->key, (int)ide->picker_count);
        }
        picker_mark_items_changed(ide);
        ide->modal_query[0] = 0;
        activate_modal_input(ide);
    } else {
        for (size_t i = 0; i < response->count; i++) {
            const wsap_theme_result *r = &response->results[i];
            picker_push(&ide->picker_items, &ide->picker_count, &cap,
                        r->label, r->source, "", (int)i);
        }
        picker_mark_items_changed(ide);
        wsap_modals_refresh(ide);
    }
    return true;
}

static bool confirm_web_theme(wsap_ide *ide)
{
    wsap_modal_extra *ex = modal_extra_ensure(ide);
    if (!ex || wsap_modals_theme_pending(ide)) return false;
    const wsap_theme_response *response = ex->theme_response;
    const wsap_picker_entry *item = ide->picker_selected < modal_visible_count(ide)
        ? &ide->picker_items[ide->picker_selected] : NULL;
    if (response && response->variants) {
        if (!item) return false;
        for (const wsap_theme_entry *v = response->variants; v; v = v->next) {
            if (!strcmp(item->payload, v->key)) {
                install_variant(ide, v);
                return true;
            }
        }
        return false;
    }

    wsap_theme_job *job;
    if (response && item && (size_t)item->index < response->count) {
        job = wsap_theme_download_async(&response->results[item->index]);
    } else {
        if (!ide->modal_query[strspn(ide->modal_query, " \t")]) return false;
        job = wsap_theme_search_async(ide->modal_query);
    }
    if (!job) {
        wsap_ide_show_toast(ide, "Could not start the theme request", NULL);
        return false;
    }
    snprintf(ide->modal_title, sizeof(ide->modal_title), "%s",
             item ? "Downloading theme..." : "Searching Zed and Open VSX...");
    wsap_theme_job_release(ex->theme_job);
    ex->theme_job = job;
    ex->theme_response = NULL;
    picker_clear(ide);
    wsap_modals_refresh(ide);
    return true;
}

bool wsap_modals_poll_async(wsap_ide *ide)
{
    if (wsap_modals_theme_pending(ide)) return poll_theme_picker(ide);
    if (!ide || ide->modal_kind != WSAP_MODAL_PROJECT_SYMBOLS || !ide->sym_index) {
        return false;
    }
    wsap_symbol_snapshot snap = { 0 };
    if (!wsap_symbol_index_poll(ide->sym_index, &ide->sym_seq, &snap)) {
        return false;
    }

    wsap_picker_entry *items = NULL;
    size_t count = 0u;
    size_t cap = 0u;
    size_t active_matched = 0u;
    merge_active_editor_symbols(ide, ide->modal_query, &items, &count, &cap, &active_matched);

    for (size_t i = 0u; i < snap.count; i++) {
        const wsap_symbol_hit *h = &snap.hits[i];
        if (!ide->modal_query[0] && count >= WSAP_SYMBOL_INDEX_PREVIEW_LIMIT) {
            snap.partial = true;
            break;
        }
        push_project_symbol(&items, &count, &cap, h->name, h->rel_path, h->path,
                            h->line, h->col, h->kind, h->lang, h->score);
    }
    if (count > 1u && ide->modal_query[0]) {
        qsort(items, count, sizeof(*items), picker_entry_cmp);
    }

    /* Keep the selected declaration when new results sort ahead of it.
     * While the user is still on the first row, follow the best match. */
    size_t selected = 0;
    if (ide->picker_selected && ide->picker_selected < ide->picker_count) {
        const wsap_picker_entry *prev = &ide->picker_items[ide->picker_selected];
        for (size_t i = 0; i < count; i++) {
            if (items[i].line == prev->line && items[i].col == prev->col &&
                !strcmp(items[i].payload, prev->payload) && !strcmp(items[i].label, prev->label)) {
                selected = i;
                break;
            }
        }
    }
    picker_clear(ide);
    ide->picker_items = items;
    ide->picker_count = count;
    ide->picker_selected = selected;
    picker_mark_items_changed(ide);
    ide->sym_total_matched = active_matched + snap.total_matched;
    ide->sym_scanning = snap.scanning;
    ide->sym_partial = snap.partial;

    wsap_symbol_snapshot_free(&snap);
    wsap_modals_refresh(ide);
    return true;
}

static bool ci_contains(const char *hay, const char *needle)
{
    if (!hay || !needle || !needle[0]) return false;
    size_t nlen = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t k = 0u;
        while (k < nlen && p[k] &&
               tolower((unsigned char)p[k]) == tolower((unsigned char)needle[k])) {
            k++;
        }
        if (k == nlen) return true;
    }
    return false;
}

static bool is_font_picker(wsap_modal_kind kind)
{
    return kind == WSAP_MODAL_UI_FONT || kind == WSAP_MODAL_BUFFER_FONT ||
           kind == WSAP_MODAL_TERMINAL_FONT;
}

static char **font_setting(wsap_settings *settings, wsap_modal_kind kind)
{
    switch (kind) {
    case WSAP_MODAL_UI_FONT: return &settings->ui_font_family;
    case WSAP_MODAL_BUFFER_FONT: return &settings->buffer_font_family;
    case WSAP_MODAL_TERMINAL_FONT: return &settings->terminal_font_family;
    default: return NULL;
    }
}

const char *wsap_font_family_label(wsap_modal_kind kind, const char *family)
{
    if (kind == WSAP_MODAL_UI_FONT) {
        return family && *family && strcmp(family, "sans-serif") ? family : "System Sans";
    }
    return family && *family && strcmp(family, "monospace") ? family : "Default Monospace";
}

/* Rank common coding families first without opening every font on the UI thread.
 * Keep the entire installed list available, including proportional faces. */
static bool prefer_for_code(const char *name)
{
    if (ci_contains(name, "Propo")) return false;
    return ci_contains(name, "mono") || strstr(name, "Code") || ci_contains(name, "courier") ||
           !strcasecmp(name, "Menlo") || !strcasecmp(name, "Monaco") ||
           !strcasecmp(name, "Inconsolata") || !strcasecmp(name, "Consolas");
}

static void populate_fonts(wsap_ide *ide, wsap_modal_kind kind, wsap_picker_entry **items,
                           size_t *count, size_t *cap)
{
    const char *title = kind == WSAP_MODAL_UI_FONT ? "UI Font" :
                        kind == WSAP_MODAL_BUFFER_FONT ? "Buffer Font" : "Terminal Font";
    const char *fallback = kind == WSAP_MODAL_UI_FONT ? "sans-serif" : "monospace";
    const char *current = *font_setting(&ide->settings, kind);
    if (!wsap_font_family_valid(current)) current = fallback;
    snprintf(ide->modal_title, sizeof(ide->modal_title), "%s", title);
    picker_push(items, count, cap, wsap_font_family_label(kind, current), NULL, current, 0);
    if (strcasecmp(current, fallback))
        picker_push(items, count, cap, wsap_font_family_label(kind, fallback), NULL, fallback, 1);

    wui_tk_font_family_list *families = NULL;
    if (!ide->fonts || wui_tk_font_new_family_list(ide->fonts, &families) != WUI_TK_OK) return;
    int groups = kind == WSAP_MODAL_UI_FONT ? 1 : 2;
    for (int group = 0; group < groups; group++) {
        for (size_t i = 0; i < families->count; i++) {
            const char *name = families->names[i];
            if (!wsap_font_family_valid(name) || !strcasecmp(name, current) ||
                !strcasecmp(name, fallback)) continue;
            if (groups == 2 && prefer_for_code(name) != (group == 0)) continue;
            picker_push(items, count, cap, name, NULL, name, (int)*count);
        }
    }
    wui_tk_font_done_family_list(families);
}

static void populate_picker(wsap_ide *ide, wsap_modal_kind kind)
{
    picker_clear(ide);
    wsap_picker_entry *items = NULL;
    size_t count = 0u;
    size_t cap = 0u;

    switch (kind) {
    case WSAP_MODAL_COMMAND_PALETTE: {
        snprintf(ide->modal_title, sizeof(ide->modal_title), "Command Palette");
        const wsap_keybinding *hints[WSAP_ACT_COUNT];
        build_key_hint_index(ide->keymap, hints);
        const wsap_action_info *all = wsap_action_all();
        size_t total = wsap_action_count();
        for (size_t i = 0u; i < total; i++) {
            const wsap_action_info *info = &all[i];
            char key_buf[96] = { 0 };
            char detail[256];
            if (info->id > WSAP_ACT_NONE && info->id < WSAP_ACT_COUNT && hints[info->id]) {
                wsap_binding_format_keys(hints[info->id]->strokes,
                                         hints[info->id]->stroke_count,
                                         key_buf, sizeof(key_buf));
                snprintf(detail, sizeof(detail), "%s  [%s]", info->name, key_buf);
            } else {
                snprintf(detail, sizeof(detail), "%s", info->name);
            }
            const char *label = (info->label && info->label[0]) ? info->label : info->name;
            picker_push(&items, &count, &cap, label, detail, info->name, (int)i);
        }
        picker_push(&items, &count, &cap, "Snippets: Insert Snippet...",
                    "Installed local VSIX snippets for the active language",
                    "__snippets__", (int)total);
        picker_push(&items, &count, &cap, THEME_SEARCH_LABEL, "Zed and Open VSX (VS Code)",
                    THEME_SEARCH_COMMAND, (int)total + 1);
        break;
    }

    case WSAP_MODAL_FILE_FINDER: {
        snprintf(ide->modal_title, sizeof(ide->modal_title), "File Finder");
        if (ide->project && wsap_project_root_count(ide->project) > 0u) {
            wsap_modal_extra *ex = modal_extra_ensure(ide);
            uint64_t sig = file_cache_compute_sig(ide->project);
            uint64_t now_ms = modal_monotonic_ms();
            bool inc_ign = ide->project_search_opts.include_ignored;
            bool cache_hit = ex && ex->cached_files_valid &&
                             ex->cached_include_ignored == inc_ign &&
                             ex->cached_root_sig == sig &&
                             now_ms >= ex->cached_time_ms &&
                             (now_ms - ex->cached_time_ms) < WSAP_FILE_CACHE_TTL_MS;
            if (!cache_hit) {
                char **paths = NULL;
                size_t nfiles = 0u;
                if (wsap_project_list_files(ide->project, inc_ign,
                                            WSAP_MODAL_MAX_FILES, &paths, &nfiles)) {
                    if (ex) {
                        if (ex->cached_files) {
                            wsap_project_free_file_list(ex->cached_files, ex->cached_file_count);
                        }
                        ex->cached_files = paths;
                        ex->cached_file_count = nfiles;
                        ex->cached_root_sig = sig;
                        ex->cached_include_ignored = inc_ign;
                        ex->cached_time_ms = now_ms;
                        ex->cached_files_valid = true;
                        cache_hit = true;
                    } else {
                        if (nfiles > 0u) {
                            items = malloc(nfiles * sizeof(*items));
                            if (items) cap = nfiles;
                        }
                        for (size_t i = 0u; i < nfiles; i++) {
                            picker_push(&items, &count, &cap,
                                        basename_of(paths[i]),
                                        relative_to_root(ide, paths[i]),
                                        paths[i], (int)i);
                        }
                        wsap_project_free_file_list(paths, nfiles);
                    }
                }
            }
            if (cache_hit && ex && ex->cached_file_count > 0u) {
                size_t nfiles = ex->cached_file_count;
                items = malloc(nfiles * sizeof(*items));
                if (items) cap = nfiles;
                for (size_t i = 0u; i < nfiles; i++) {
                    const char *p = ex->cached_files[i];
                    picker_push(&items, &count, &cap,
                                basename_of(p),
                                relative_to_root(ide, p),
                                p, (int)i);
                }
            }
        } else if (ide->active_pane) {
            for (size_t i = 0u; i < ide->active_pane->tab_count; i++) {
                const wsap_tab *t = ide->active_pane->tabs[i];
                if (!t || !t->path) continue;
                picker_push(&items, &count, &cap,
                            t->title ? t->title : basename_of(t->path),
                            t->path, t->path, (int)i);
            }
        }
        break;
    }

    case WSAP_MODAL_OUTLINE: {
        snprintf(ide->modal_title, sizeof(ide->modal_title), "Outline Symbols");
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->syntax) {
            wsap_editor_view_reparse(ev, false);
            const char *path = ev->doc ? editor_document_path(ev->doc) : "";
            append_symbols_from_syntax(ide, ev->syntax, path, false,
                                       WSAP_MODAL_MAX_OUTLINE_SYMBOLS, &items, &count, &cap);
        }
        break;
    }

    case WSAP_MODAL_PROJECT_SYMBOLS: {
        snprintf(ide->modal_title, sizeof(ide->modal_title), "Project Symbols");
        ensure_sym_index_roots(ide);
        dispatch_project_symbol_query(ide);
        return;
    }

    case WSAP_MODAL_TAB_SWITCHER: {
        snprintf(ide->modal_title, sizeof(ide->modal_title), "Tab Switcher");
        if (ide->active_pane) {
            for (size_t i = 0u; i < ide->active_pane->tab_count; i++) {
                const wsap_tab *t = ide->active_pane->tabs[i];
                if (!t) continue;
                bool dirty = t->editor && t->editor->doc && editor_document_modified(t->editor->doc);
                char label[160];
                snprintf(label, sizeof(label), "%s%s%s",
                         t->pinned ? "[P] " : "",
                         t->title ? t->title : "Untitled",
                         dirty ? " *" : "");
                const char *detail = t->path ? relative_to_root(ide, t->path) :
                                     (i == ide->active_pane->active_index ? "active" : "");
                char payload[32];
                snprintf(payload, sizeof(payload), "%zu", i);
                picker_push(&items, &count, &cap, label, detail, payload, (int)i);
            }
        }
        break;
    }

    case WSAP_MODAL_RECENT_PROJECTS: {
        snprintf(ide->modal_title, sizeof(ide->modal_title), "Recent Projects");
        for (size_t i = 0u; i < ide->settings.recent_project_count; i++) {
            const char *p = ide->settings.recent_projects[i];
            if (!p || !p[0]) continue;
            picker_push(&items, &count, &cap, basename_of(p), p, p, (int)i);
        }
        break;
    }

    case WSAP_MODAL_BRANCHES: {
        if (ide->branch_filter == 1) snprintf(ide->modal_title, sizeof(ide->modal_title), "Branches (Local)");
        else if (ide->branch_filter == 2) snprintf(ide->modal_title, sizeof(ide->modal_title), "Branches (Remote)");
        else snprintf(ide->modal_title, sizeof(ide->modal_title), "Branches");
        if (ide->git) {
            wsap_git_branch *branches = NULL;
            size_t nb = 0u;
            if (wsap_git_list_branches(ide->git, &branches, &nb) == WSAP_GIT_OK) {
                for (size_t i = 0u; i < nb; i++) {
                    if (ide->branch_filter == 1 && branches[i].is_remote) continue;
                    if (ide->branch_filter == 2 && !branches[i].is_remote) continue;
                    const char *detail = branches[i].is_head ? "current"
                                       : branches[i].is_remote ? "remote" : "local";
                    picker_push(&items, &count, &cap, branches[i].name, detail,
                                branches[i].name, (int)count);
                }
                wsap_git_branches_free(branches, nb);
            }
        }
        break;
    }

    case WSAP_MODAL_STASHES: {
        snprintf(ide->modal_title, sizeof(ide->modal_title), "Git Stashes");
        if (ide->git) {
            wsap_git_stash *stashes = NULL;
            size_t ns = 0u;
            if (wsap_git_list_stashes(ide->git, &stashes, &ns) == WSAP_GIT_OK) {
                for (size_t i = 0u; i < ns; i++) {
                    char short_hash[12];
                    snprintf(short_hash, sizeof(short_hash), "%.7s", stashes[i].hash);
                    char detail[64];
                    snprintf(detail, sizeof(detail), "stash@{%zu}  %s",
                             stashes[i].index, short_hash);
                    char payload[32];
                    snprintf(payload, sizeof(payload), "%zu", stashes[i].index);
                    const char *msg = (stashes[i].message && stashes[i].message[0])
                        ? stashes[i].message : "WIP stash";
                    picker_push(&items, &count, &cap, msg, detail, payload, (int)i);
                }
                wsap_git_stashes_free(stashes, ns);
            }
        }
        break;
    }

    case WSAP_MODAL_WORKTREES: {
        snprintf(ide->modal_title, sizeof(ide->modal_title), "Git Worktrees");
        if (ide->git) {
            wsap_git_worktree *wts = NULL;
            size_t nw = 0u;
            if (wsap_git_list_worktrees(ide->git, &wts, &nw) == WSAP_GIT_OK) {
                for (size_t i = 0u; i < nw; i++) {
                    char detail[1088];
                    snprintf(detail, sizeof(detail), "%s%s",
                             wts[i].path ? wts[i].path : "",
                             wts[i].locked ? " (locked)" : "");
                    picker_push(&items, &count, &cap,
                                wts[i].name ? wts[i].name : "worktree",
                                detail, wts[i].path, (int)i);
                }
                wsap_git_worktrees_free(wts, nw);
            }
        }
        break;
    }

    case WSAP_MODAL_UI_FONT:
    case WSAP_MODAL_BUFFER_FONT:
    case WSAP_MODAL_TERMINAL_FONT:
        populate_fonts(ide, kind, &items, &count, &cap);
        break;

    case WSAP_MODAL_THEMES: {
        snprintf(ide->modal_title, sizeof(ide->modal_title), "Themes");
        size_t nt = wsap_theme_count();
        for (size_t i = 0u; i < nt; i++) {
            const wsap_theme *t = wsap_theme_at(i);
            if (!t) continue;
            const char *detail = (ide->theme == t)
                ? (t->dark ? "active · dark" : "active · light")
                : (t->dark ? "dark" : "light");
            picker_push(&items, &count, &cap, t->name, detail, t->name, (int)i);
        }
        picker_push(&items, &count, &cap, THEME_SEARCH_LABEL, "Zed and Open VSX (VS Code)",
                    THEME_SEARCH_COMMAND, (int)count);
        for (const wsap_theme_entry *e = ide->installed_themes; e; e = e->next) {
            char detail[256];
            snprintf(detail, sizeof(detail), "%s%s · %s", ide->theme == &e->theme ? "active · " : "",
                     e->theme.dark ? "dark" : "light", e->source);
            picker_push(&items, &count, &cap, e->name, detail, e->key, (int)count);
        }
        break;
    }

    case WSAP_MODAL_WEB_THEMES:
        snprintf(ide->modal_title, sizeof(ide->modal_title), "Search Themes on Web");
        break;

    case WSAP_MODAL_LANGUAGES: {
        snprintf(ide->modal_title, sizeof(ide->modal_title), "Languages");
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        enum wsap_lang cur = (ev && ev->syntax) ? wsap_syntax_lang(ev->syntax) : WSAP_LANG_PLAIN;
        for (int i = 0; i < (int)WSAP_LANG_COUNT; i++) {
            enum wsap_lang lang = (enum wsap_lang)i;
            char payload[16];
            snprintf(payload, sizeof(payload), "%d", i);
            picker_push(&items, &count, &cap, wsap_lang_name(lang),
                        (ev && cur == lang) ? "current" : "", payload, i);
        }
        break;
    }

    case WSAP_MODAL_PYTHON_VENVS: {
        snprintf(ide->modal_title, sizeof(ide->modal_title), "Python Environment");
        const char *root = (ide->project && wsap_project_root_count(ide->project) > 0u)
            ? wsap_project_root_path(ide->project, 0u) : NULL;
        const wsap_tab *tab = wsap_ide_active_tab(ide);
        const char *fpath = (tab && tab->path) ? tab->path : NULL;
        char *auto_v = wsap_python_detect_venv(root, fpath, NULL);
        char auto_det[320];
        snprintf(auto_det, sizeof(auto_det), "%s%s",
                 auto_v ? auto_v : "system Python",
                 (!ide->settings.python_venv || !ide->settings.python_venv[0]) ? "  (active)" : "");
        picker_push(&items, &count, &cap, "Auto-detect", auto_det, "__auto__", 0);
        free(auto_v);

        char **venvs = NULL;
        size_t nv = wsap_python_list_venvs(root, fpath, &venvs);
        const char *cur = ide->settings.python_venv;
        for (size_t i = 0u; i < nv; i++) {
            char det[384];
            bool active = (cur && strcmp(cur, venvs[i]) == 0);
            snprintf(det, sizeof(det), "%s%s", venvs[i], active ? "  (selected)" : "");
            picker_push(&items, &count, &cap, basename_of(venvs[i]), det, venvs[i], (int)(i + 1u));
        }
        wsap_python_free_venvs(venvs, nv);

        picker_push(&items, &count, &cap, "Custom path...",
                    "Enter venv directory or bin/python path", "__custom__", (int)(nv + 1u));
        break;
    }

    case WSAP_MODAL_ICON_PACKS: {
        snprintf(ide->modal_title, sizeof(ide->modal_title), "Icon Packs");
        bool is_builtin = (!ide->settings.icon_pack || !ide->settings.icon_pack[0]);
        picker_push(&items, &count, &cap, "Built-in",
                    is_builtin ? "Default stroke icons  (active)" : "Default stroke icons",
                    "__builtin__", 0);

        wsap_icon_pack_info *packs = NULL;
        size_t np = wsap_icon_pack_discover(&packs);
        for (size_t i = 0u; i < np; i++) {
            bool active = (ide->settings.icon_pack && packs[i].theme_json_path &&
                           strcmp(ide->settings.icon_pack, packs[i].theme_json_path) == 0);
            char detail[192];
            snprintf(detail, sizeof(detail), "%s · %s%s",
                     packs[i].is_zed ? "Zed" : "VS Code",
                     packs[i].source ? packs[i].source : "Local",
                     active ? "  (active)" : "");
            picker_push(&items, &count, &cap,
                        packs[i].name ? packs[i].name : (packs[i].id ? packs[i].id : "Icon Pack"),
                        detail,
                        packs[i].theme_json_path ? packs[i].theme_json_path : "",
                        (int)(i + 1u));
        }

        static const struct {
            const char *title;
            const char *spec;
            const char *match;
        } k_presets[] = {
            { "Install Catppuccin Icons", "Catppuccin.catppuccin-vsc-icons", "catppuccin" },
            { "Install Material Icon Theme", "PKief.material-icon-theme", "material" },
            { "Install Symbols", "miguelsolorio.symbols", "symbols" },
            { "Install VSCode Icons", "vscode-icons-team.vscode-icons", "vscode-icons" },
        };
        int next_idx = (int)(np + 1u);
        for (size_t k = 0u; k < sizeof(k_presets) / sizeof(k_presets[0]); k++) {
            bool found = false;
            for (size_t i = 0u; i < np; i++) {
                if ((packs[i].id && ci_contains(packs[i].id, k_presets[k].match)) ||
                    (packs[i].name && ci_contains(packs[i].name, k_presets[k].match))) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                char payload[160];
                char detail[160];
                snprintf(payload, sizeof(payload), "__install__:%s", k_presets[k].spec);
                snprintf(detail, sizeof(detail), "Open VSX · %s", k_presets[k].spec);
                picker_push(&items, &count, &cap, k_presets[k].title, detail, payload, next_idx++);
            }
        }
        wsap_icon_pack_info_free(packs, np);

        picker_push(&items, &count, &cap, "Install from VS Code / GitHub / Path...",
                    "publisher.extension, owner/repo, https://..., or local path",
                    "__custom__", next_idx);
        break;
    }

    case WSAP_MODAL_ENCODINGS: {
        snprintf(ide->modal_title, sizeof(ide->modal_title), "Encodings");
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        struct editor_encoding_info cur = { .encoding = EDITOR_ENCODING_UTF8, .bom = false };
        if (ev && ev->doc) cur = editor_document_encoding(ev->doc);
        size_t ne = sizeof(WSAP_ENCODING_ITEMS) / sizeof(WSAP_ENCODING_ITEMS[0]);
        for (size_t i = 0u; i < ne; i++) {
            const wsap_encoding_item *it = &WSAP_ENCODING_ITEMS[i];
            char detail[96];
            if (ev && cur.encoding == it->encoding) {
                snprintf(detail, sizeof(detail), "%s · current", it->detail);
            } else {
                snprintf(detail, sizeof(detail), "%s", it->detail);
            }
            char payload[16];
            snprintf(payload, sizeof(payload), "%d", (int)it->encoding);
            picker_push(&items, &count, &cap, it->label, detail, payload, (int)i);
        }
        break;
    }

    case WSAP_MODAL_PROFILES: {
        snprintf(ide->modal_title, sizeof(ide->modal_title), "Settings Profiles");
        const char *cur = ide->settings.profile_name;
        bool is_default = (!cur || !cur[0] || strcasecmp(cur, "Default") == 0);
        picker_push(&items, &count, &cap, "Default",
                    is_default ? "active · built-in" : "built-in", "", 0);
        for (size_t i = 0u; i < ide->settings.profile_count; i++) {
            const wsap_settings_profile *p = &ide->settings.profiles[i];
            if (!p->name || !p->name[0]) continue;
            bool active = cur && strcmp(cur, p->name) == 0;
            char detail[128];
            snprintf(detail, sizeof(detail), "%s%s",
                     active ? "active · " : "",
                     p->theme_name ? p->theme_name : (p->dark_mode ? "dark" : "light"));
            picker_push(&items, &count, &cap, p->name, detail, p->name, (int)(i + 1u));
        }
        break;
    }

    case WSAP_MODAL_TASKS: {
        snprintf(ide->modal_title, sizeof(ide->modal_title), "Tasks");
        populate_tasks(ide, &items, &count, &cap);
        break;
    }

    case WSAP_MODAL_LSP_COMMANDS: {
        snprintf(ide->modal_title, sizeof(ide->modal_title), "LSP Commands");
        size_t nc = sizeof(WSAP_LSP_CMD_ITEMS) / sizeof(WSAP_LSP_CMD_ITEMS[0]);
        for (size_t i = 0u; i < nc; i++) {
            picker_push(&items, &count, &cap,
                        WSAP_LSP_CMD_ITEMS[i].label,
                        WSAP_LSP_CMD_ITEMS[i].detail,
                        WSAP_LSP_CMD_ITEMS[i].payload, (int)i);
        }
        break;
    }

    case WSAP_MODAL_DEBUG_SESSIONS: {
        snprintf(ide->modal_title, sizeof(ide->modal_title), "Debug Sessions");
        populate_dap_configs(ide, &items, &count, &cap);
        break;
    }

    case WSAP_MODAL_DEBUG_THREADS: {
        snprintf(ide->modal_title, sizeof(ide->modal_title), "Debug Threads");
        if (ide->dap) {
            size_t nt = 0u;
            const wsap_dap_thread *threads = wsap_dap_threads(ide->dap, &nt);
            int64_t stopped_id = wsap_dap_stopped_thread_id(ide->dap);
            for (size_t i = 0u; i < nt; i++) {
                char detail[96];
                snprintf(detail, sizeof(detail), "id %lld%s",
                         (long long)threads[i].id,
                         (threads[i].id == stopped_id) ? " · stopped" : "");
                char payload[32];
                snprintf(payload, sizeof(payload), "%lld", (long long)threads[i].id);
                picker_push(&items, &count, &cap,
                            (threads[i].name && threads[i].name[0]) ? threads[i].name : "Thread",
                            detail, payload, (int)i);
            }
        }
        break;
    }

    case WSAP_MODAL_DIAGNOSTICS: {
        snprintf(ide->modal_title, sizeof(ide->modal_title), "Diagnostics");
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->diagnostics && ev->doc) {
            const struct editor_text *text = editor_document_text(ev->doc);
            size_t nd = editor_diagnostics_count(ev->diagnostics);
            for (size_t i = 0u; i < nd; i++) {
                struct editor_diagnostic d;
                if (!editor_diagnostics_get(ev->diagnostics, i, &d)) continue;
                uint32_t line = 0u;
                uint64_t col = 0u;
                editor_text_locate(text, d.range.start, &line, &col);
                char detail[160];
                snprintf(detail, sizeof(detail), "%s  %s  Ln %u, Col %llu",
                         severity_name(d.severity),
                         d.source ? d.source : "",
                         line + 1u,
                         (unsigned long long)(col + 1u));
                char payload[32];
                snprintf(payload, sizeof(payload), "%llu", (unsigned long long)d.range.start);
                picker_push(&items, &count, &cap,
                            d.message ? d.message : "(no message)",
                            detail, payload, (int)i);
            }
        }
        break;
    }

    case WSAP_MODAL_REFERENCES:
        snprintf(ide->modal_title, sizeof(ide->modal_title), "References");
        break;

    case WSAP_MODAL_GO_TO_LINE:
        snprintf(ide->modal_title, sizeof(ide->modal_title), "Go to Line");
        break;

    case WSAP_MODAL_KEYSTROKE:
        snprintf(ide->modal_title, sizeof(ide->modal_title), "Record Keystroke");
        ide->keystroke_recording = true;
        ide->keystroke_rec[0] = '\0';
        break;

    case WSAP_MODAL_NEW_PROCESS: {
        if (ide->new_process_tab == 0) {
            snprintf(ide->modal_title, sizeof(ide->modal_title), "New Process — Launch");
            picker_push(&items, &count, &cap, "Enter command line above and press Enter",
                        "Runs inside a new terminal tab", "", 0);
        } else if (ide->new_process_tab == 1) {
            snprintf(ide->modal_title, sizeof(ide->modal_title), "New Process — Attach");
            picker_push(&items, &count, &cap, "Enter process ID (PID) above and press Enter",
                        "Attaches debugger via DAP", "", 0);
        } else if (ide->new_process_tab == 2) {
            snprintf(ide->modal_title, sizeof(ide->modal_title), "New Process — Debug");
            populate_dap_configs(ide, &items, &count, &cap);
        } else {
            snprintf(ide->modal_title, sizeof(ide->modal_title), "New Process — Task");
            populate_tasks(ide, &items, &count, &cap);
        }
        break;
    }

    case WSAP_MODAL_PROMPT:
    case WSAP_MODAL_NONE:
    default:
        break;
    }

    ide->picker_items = items;
    ide->picker_count = count;
    ide->picker_selected = 0u;
    picker_mark_items_changed(ide);
}

static void new_process_tab_click(wui_tk_button *btn, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide || !btn) return;
    int tab = (int)(intptr_t)wui_tk_button_widget(btn)->userdata;
    ide->new_process_tab = tab;
    ide->modal_query[0] = '\0';
    if (ide->modal_input) {
        char ph[128];
        modal_placeholder_for(ide, ph, sizeof(ph));
        wui_tk_input_set_placeholder(ide->modal_input, ph);
        wui_tk_input_set_text(ide->modal_input, "");
    }
    populate_picker(ide, WSAP_MODAL_NEW_PROCESS);
    wsap_modals_refresh(ide);
}

static void modal_input_changed(wui_tk_input *in, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide || !in || ide->modal_kind == WSAP_MODAL_NONE) return;
    if (ide->modal_kind == WSAP_MODAL_KEYSTROKE && ide->keystroke_recording) return;
    const char *text = wui_tk_input_text(in);
    snprintf(ide->modal_query, sizeof(ide->modal_query), "%s", text ? text : "");
    ide->picker_selected = 0u;
    if (ide->modal_kind == WSAP_MODAL_PROJECT_SYMBOLS) {
        dispatch_project_symbol_query(ide);
    } else if (ide->modal_kind == WSAP_MODAL_WEB_THEMES && !modal_uses_fuzzy_filter(ide)) {
        wsap_modal_extra *ex = modal_extra_get(ide);
        if (ex && ex->theme_job) {
            wsap_theme_job_release(ex->theme_job);
            ex->theme_job = NULL;
            ex->theme_response = NULL;
            populate_picker(ide, WSAP_MODAL_WEB_THEMES);
        }
    }
    wsap_modals_refresh(ide);
}

static void modal_input_submitted(wui_tk_input *in, void *ud)
{
    wsap_ide *ide = ud;
    if (!ide || !in || ide->modal_kind == WSAP_MODAL_NONE) return;
    if (ide->modal_kind != WSAP_MODAL_KEYSTROKE) {
        const char *text = wui_tk_input_text(in);
        snprintf(ide->modal_query, sizeof(ide->modal_query), "%s", text ? text : "");
    }
    wsap_modals_confirm(ide, false);
}

static bool event_to_keystroke(const wui_tk_key_event *ev, wsap_keystroke *out)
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
        if (ev->text == ' ') {
            out->key_kind = WSAP_KEY_SPACE;
            out->codepoint = ' ';
            return true;
        }
        if (ev->text >= 0x21u && ev->text <= 0x10FFFFu) {
            out->key_kind = WSAP_KEY_CHAR;
            out->codepoint = (ev->text < 0x80u) ? (uint32_t)tolower((int)ev->text) : ev->text;
            return true;
        }
        return false;
    }
}

#ifdef __APPLE__
#define SYMBOL_PREVIEW_KEY "cmd-option-p"
#define SYMBOL_PREVIEW_MODS (WUI_TK_UI_MOD_SUPER | WUI_TK_UI_MOD_ALT)
#else
#define SYMBOL_PREVIEW_KEY "ctrl-alt-p"
#define SYMBOL_PREVIEW_MODS (WUI_TK_UI_MOD_CTRL | WUI_TK_UI_MOD_ALT)
#endif

static void toggle_symbol_preview(wui_tk_button *button, void *ud)
{
    (void)button;
    wsap_ide *ide = ud;
    wsap_modal_extra *ex = modal_extra_get(ide);
    if (!ex || ide->modal_kind != WSAP_MODAL_PROJECT_SYMBOLS || !ex->symbol_preview) return;
    ex->preview_open = !ex->preview_open;
    wsap_modals_refresh(ide);
    wui_tk_widget_focus(wui_tk_input_widget(ide->modal_input));
}

static bool modal_input_key_capture(wui_tk_widget *widget, const wui_tk_ui_event *event, void *ud)
{
    (void)widget;
    wsap_ide *ide = ud;
    if (!ide || !event || event->kind != WUI_TK_EVENT_KEY || !event->data.key.pressed) {
        return false;
    }
    if (ide->modal_kind == WSAP_MODAL_NONE) return false;

    const wui_tk_key_event *ke = &event->data.key;
    if (ke->key == WUI_TK_UI_KEY_ESCAPE) {
        wsap_modals_close(ide);
        return true;
    }

    uint32_t mods = ke->mods & (WUI_TK_UI_MOD_CTRL | WUI_TK_UI_MOD_SUPER |
                                WUI_TK_UI_MOD_ALT | WUI_TK_UI_MOD_SHIFT);
    if (ide->modal_kind == WSAP_MODAL_PROJECT_SYMBOLS && mods == SYMBOL_PREVIEW_MODS &&
        (ke->text == 'p' || ke->text == 'P' || ke->keycode == 'p' || ke->keycode == 'P')) {
        if (!ke->repeat) toggle_symbol_preview(NULL, ide);
        return true;
    }

    if (ide->modal_kind == WSAP_MODAL_KEYSTROKE && ide->keystroke_recording) {
        if (ke->key == WUI_TK_UI_KEY_ENTER || ke->key == WUI_TK_UI_KEY_KP_ENTER) {
            wsap_modals_confirm(ide, false);
            return true;
        }
        wsap_keystroke ks;
        if (event_to_keystroke(ke, &ks)) {
            char fmt[64];
            if (wsap_keystroke_format(&ks, fmt, sizeof(fmt)) > 0u) {
                snprintf(ide->keystroke_rec, sizeof(ide->keystroke_rec), "%s", fmt);
                snprintf(ide->modal_query, sizeof(ide->modal_query), "%s", fmt);
                if (ide->modal_input) wui_tk_input_set_text(ide->modal_input, fmt);
                wsap_modals_refresh(ide);
            }
            return true;
        }
        return false;
    }

    switch ((wui_tk_ui_key)ke->key) {
    case WUI_TK_UI_KEY_TAB:
        if (ide->modal_kind == WSAP_MODAL_LSP_COMMANDS) {
            (void)wsap_modals_toggle_lsp_arguments_focus(ide);
            return true;
        }
        break;
    case WUI_TK_UI_KEY_UP:
        wsap_modals_move_selection(ide, -1, 0);
        return true;
    case WUI_TK_UI_KEY_DOWN:
        wsap_modals_move_selection(ide, 1, 0);
        return true;
    case WUI_TK_UI_KEY_PAGE_UP:
        wsap_modals_move_selection(ide, -10, 0);
        return true;
    case WUI_TK_UI_KEY_PAGE_DOWN:
        wsap_modals_move_selection(ide, 10, 0);
        return true;
    case WUI_TK_UI_KEY_HOME:
        if (ke->mods & WUI_TK_UI_MOD_CTRL) {
            wsap_modals_move_selection(ide, 0, -1);
            return true;
        }
        break;
    case WUI_TK_UI_KEY_END:
        if (ke->mods & WUI_TK_UI_MOD_CTRL) {
            wsap_modals_move_selection(ide, 0, 1);
            return true;
        }
        break;
    case WUI_TK_UI_KEY_DELETE:
        if (ke->mods & WUI_TK_UI_MOD_SHIFT) {
            wsap_modals_remove_selected(ide);
            return true;
        }
        break;
    case WUI_TK_UI_KEY_ENTER:
    case WUI_TK_UI_KEY_KP_ENTER:
        if (!ke->repeat) {
            if (ide->modal_input) {
                const char *text = wui_tk_input_text(ide->modal_input);
                snprintf(ide->modal_query, sizeof(ide->modal_query), "%s", text ? text : "");
            }
            bool secondary = (ke->mods & (WUI_TK_UI_MOD_SHIFT | WUI_TK_UI_MOD_ALT |
                                          WUI_TK_UI_MOD_CTRL)) != 0u;
            wsap_modals_confirm(ide, secondary);
            return true;
        }
        return true;
    default:
        if ((ke->mods & WUI_TK_UI_MOD_CTRL) != 0u &&
            (ke->mods & (WUI_TK_UI_MOD_ALT | WUI_TK_UI_MOD_SUPER)) == 0u) {
            if (ke->text == 'n' || ke->text == 'N') {
                wsap_modals_move_selection(ide, 1, 0);
                return true;
            }
            if (ke->text == 'p' || ke->text == 'P') {
                wsap_modals_move_selection(ide, -1, 0);
                return true;
            }
        }
        break;
    }
    return false;
}

static void bind_modal_input(wsap_ide *ide)
{
    if (!ide || !ide->modal_input) return;
    wui_tk_input_on_change(ide->modal_input, modal_input_changed, ide);
    wui_tk_input_on_submit(ide->modal_input, modal_input_submitted, ide);
    wui_tk_widget_set_key_capture(wui_tk_input_widget(ide->modal_input),
                                  modal_input_key_capture, ide);
}

static void toast_action_click(wui_tk_button *btn, void *ud)
{
    (void)btn;
    wsap_ide *ide = ud;
    if (!ide || !ide->toast_action_name[0]) return;
    char action_name[64];
    snprintf(action_name, sizeof(action_name), "%s", ide->toast_action_name);
    ide->toast_text[0] = '\0';
    ide->toast_action_name[0] = '\0';
    ide->toast_until_ms = 0u;
    wsap_modals_refresh_toast(ide);
    wsap_action_id id = wsap_action_find(action_name);
    if (id != WSAP_ACT_NONE) {
        wsap_dispatch_action(ide, id, NULL);
    }
}

static void activate_modal_input(wsap_ide *ide)
{
    ide->focus_part = WSAP_FOCUS_MODAL;
    if (ide->modal_input) {
        bind_modal_input(ide);
        char ph[128];
        modal_placeholder_for(ide, ph, sizeof(ph));
        wui_tk_input_set_placeholder(ide->modal_input, ph);
        wui_tk_input_set_text(ide->modal_input, "");
    }
    wsap_modals_refresh(ide);
    if (ide->modal_input) {
        wui_tk_widget_focus(wui_tk_input_widget(ide->modal_input));
    }
}

static void cancel_symbol_scan_if_active(wsap_ide *ide)
{
    if (ide->modal_kind == WSAP_MODAL_PROJECT_SYMBOLS && ide->sym_index) {
        wsap_symbol_index_cancel(ide->sym_index);
        wsap_symbol_index_invalidate_files(ide->sym_index);
    }
    ide->sym_scanning = false;
    ide->sym_partial = false;
    ide->sym_total_matched = 0u;
}

typedef struct ref_item {
    char *path;
    uint32_t line;
    uint32_t col;
    size_t orig_index;
} ref_item;

static int ref_item_cmp(const void *a, const void *b)
{
    const ref_item *ra = a;
    const ref_item *rb = b;
    int pcmp = strcmp(ra->path, rb->path);
    if (pcmp != 0) return pcmp;
    if (ra->line != rb->line) return (ra->line < rb->line) ? -1 : 1;
    if (ra->col != rb->col) return (ra->col < rb->col) ? -1 : 1;
    if (ra->orig_index != rb->orig_index) {
        return (ra->orig_index < rb->orig_index) ? -1 : 1;
    }
    return 0;
}

static const struct editor_document *find_open_doc_in_node(const wsap_pane_node *node,
                                                           const char *path)
{
    if (!node || !path) return NULL;
    if (node->pane) {
        for (size_t i = 0u; i < node->pane->tab_count; i++) {
            const wsap_tab *t = node->pane->tabs[i];
            if (!t || !t->editor || !t->editor->doc) continue;
            const char *dp = editor_document_path(t->editor->doc);
            if (dp && strcmp(dp, path) == 0) {
                return t->editor->doc;
            }
        }
    }
    const struct editor_document *hit = find_open_doc_in_node(node->first, path);
    return hit ? hit : find_open_doc_in_node(node->second, path);
}

static void format_snippet(const char *raw, size_t raw_len, char *out, size_t out_cap)
{
    if (!out || out_cap == 0u) return;
    out[0] = '\0';
    if (!raw || raw_len == 0u) return;

    size_t start = 0u;
    while (start < raw_len && (raw[start] == ' ' || raw[start] == '\t' ||
                               raw[start] == '\r' || raw[start] == '\n')) {
        start++;
    }
    size_t end = raw_len;
    while (end > start && (raw[end - 1u] == ' ' || raw[end - 1u] == '\t' ||
                           raw[end - 1u] == '\r' || raw[end - 1u] == '\n')) {
        end--;
    }
    if (start >= end) return;

    size_t src_len = end - start;
    const size_t max_content = (out_cap > 4u) ? (out_cap - 4u) : (out_cap - 1u);
    bool truncated = false;
    size_t copy_len = src_len;
    if (copy_len > max_content) {
        copy_len = max_content;
        truncated = true;
        /* Back up across trailing UTF-8 continuation bytes so truncation keeps codepoints intact. */
        while (copy_len > 0u && ((unsigned char)raw[start + copy_len] & 0xC0u) == 0x80u) {
            copy_len--;
        }
    }
    for (size_t i = 0u; i < copy_len; i++) {
        unsigned char c = (unsigned char)raw[start + i];
        out[i] = (c < 0x20u || c == 0x7Fu) ? ' ' : (char)c;
    }
    if (truncated && copy_len + 3u < out_cap) {
        memcpy(out + copy_len, "...", 3u);
        copy_len += 3u;
    }
    out[copy_len] = '\0';
}

typedef struct ref_snippet_reader {
    FILE *fp;
    char path[PATH_MAX];
    uint32_t next_line;
    bool failed;
} ref_snippet_reader;

static void ref_snippet_reader_close(ref_snippet_reader *r)
{
    if (r->fp) {
        fclose(r->fp);
        r->fp = NULL;
    }
    r->path[0] = '\0';
    r->next_line = 0u;
    r->failed = false;
}

static void ref_snippet_read_file(ref_snippet_reader *r, const char *path,
                                  uint32_t line_0based, char *out, size_t out_cap)
{
    if (!out || out_cap == 0u) return;
    out[0] = '\0';
    if (!path || !path[0]) return;

    if (strcmp(r->path, path) != 0 || line_0based < r->next_line) {
        ref_snippet_reader_close(r);
        snprintf(r->path, sizeof(r->path), "%s", path);
        r->fp = fopen(path, "rb");
        r->failed = (r->fp == NULL);
    }
    if (r->failed || !r->fp) return;

    while (r->next_line < line_0based) {
        int ch = fgetc(r->fp);
        if (ch == EOF) {
            r->failed = true;
            return;
        }
        if (ch == '\n') r->next_line++;
    }

    char buf[512];
    size_t len = 0u;
    int ch;
    while ((ch = fgetc(r->fp)) != EOF && ch != '\n') {
        if (len + 1u < sizeof(buf)) {
            buf[len++] = (char)ch;
        }
    }
    if (ch == '\n') {
        r->next_line++;
    } else {
        r->failed = true;
    }
    format_snippet(buf, len, out, out_cap);
}

static void read_ref_snippet(const wsap_ide *ide, ref_snippet_reader *r,
                             const char *path, uint32_t line_0based,
                             char *out, size_t out_cap)
{
    out[0] = '\0';
    const struct editor_document *doc = find_open_doc_in_node(ide->pane_root, path);
    if (doc) {
        const struct editor_text *text = editor_document_text(doc);
        struct editor_line li;
        if (editor_text_line(text, line_0based, &li)) {
            char buf[512];
            uint64_t want = li.length < sizeof(buf) ? li.length : sizeof(buf);
            uint64_t got = editor_text_copy(text, li.start, want, buf);
            format_snippet(buf, (size_t)got, out, out_cap);
        }
        return;
    }
    ref_snippet_read_file(r, path, line_0based, out, out_cap);
}

void wsap_modals_open(wsap_ide *ide, wsap_modal_kind kind)
{
    if (!ide) return;
    if (kind == WSAP_MODAL_NONE) {
        wsap_modals_close(ide);
        return;
    }
    if (kind == WSAP_MODAL_PROMPT) {
        wsap_modals_open_prompt(ide, ide->prompt_kind, ide->modal_title, ide->modal_query);
        return;
    }
    if (kind == WSAP_MODAL_KEYSTROKE && !ide->keymap_keystroke_search &&
        ide->keymap && ide->keymap_selected < wsap_keymap_count(ide->keymap)) {
        const wsap_keybinding *kb = wsap_keymap_get(ide->keymap, ide->keymap_selected);
        if (kb) {
            char keys[128] = { 0 };
            wsap_binding_format_keys(kb->strokes, kb->stroke_count, keys, sizeof(keys));
            const char *act = kb->is_unbind ? "(unbind)" : (kb->action_name ? kb->action_name : "");
            open_keymap_form(ide, WSAP_KM_MODE_EDIT, ide->keymap_selected,
                             keys, act, kb->context ? kb->context : "");
            return;
        }
    }
    wsap_modal_extra *ex = modal_extra_get(ide);
    if (ex) modal_extra_reset_state(ex);
    if (kind == WSAP_MODAL_LSP_COMMANDS) {
        wsap_modal_extra *lex = modal_extra_ensure(ide);
        if (lex) lex->lsp_args_payload[0] = '\0';
        ide->lsp_args_focused = false;
        ide->lsp_args_query[0] = '\0';
    }
    set_modal_input_hidden(ide, false);
    ide->prompt_kind = WSAP_PROMPT_NONE;
    ide->keystroke_recording = false;
    ide->modal_kind = kind;
    ide->modal_query[0] = '\0';
    if (modal_is_picker(kind) && kind != WSAP_MODAL_NEW_PROCESS &&
        kind != WSAP_MODAL_REFERENCES) {
        ide->last_picker_kind = kind;
    }
    populate_picker(ide, kind);
    activate_modal_input(ide);
}

void wsap_modals_open_references(wsap_ide *ide,
                                 const wsap_lsp_location *locs,
                                 size_t count)
{
    if (!ide) return;
    if (!locs || count == 0u) {
        wsap_ide_show_toast(ide, "No references found", NULL);
        return;
    }

    ref_item *refs = calloc(count, sizeof(*refs));
    if (!refs) {
        wsap_ide_show_toast(ide, "No references found", NULL);
        return;
    }
    size_t rcount = 0u;
    for (size_t i = 0u; i < count; i++) {
        char *path = wsap_lsp_uri_to_path(locs[i].uri);
        if (!path || !path[0]) {
            free(path);
            continue;
        }
        refs[rcount].path = path;
        refs[rcount].line = locs[i].range.start.line;
        refs[rcount].col = locs[i].range.start.character;
        refs[rcount].orig_index = i;
        rcount++;
    }
    if (rcount == 0u) {
        free(refs);
        wsap_ide_show_toast(ide, "No references found", NULL);
        return;
    }

    qsort(refs, rcount, sizeof(*refs), ref_item_cmp);

    wsap_picker_entry *items = NULL;
    size_t pcount = 0u;
    size_t pcap = 0u;
    ref_snippet_reader reader = { 0 };
    for (size_t i = 0u; i < rcount; i++) {
        uint32_t ln1 = refs[i].line + 1u;
        uint32_t col1 = refs[i].col + 1u;
        const char *rel = relative_to_root(ide, refs[i].path);
        char label[1088];
        snprintf(label, sizeof(label), "%s:%u:%u", rel, ln1, col1);
        char snippet[128];
        read_ref_snippet(ide, &reader, refs[i].path, refs[i].line,
                         snippet, sizeof(snippet));
        char payload[1280];
        snprintf(payload, sizeof(payload), "%s\t%u\t%u", refs[i].path, ln1, col1);
        picker_push(&items, &pcount, &pcap, label,
                    snippet[0] ? snippet : NULL, payload, (int)i);
        free(refs[i].path);
    }
    ref_snippet_reader_close(&reader);
    free(refs);

    if (pcount == 0u) {
        free(items);
        wsap_ide_show_toast(ide, "No references found", NULL);
        return;
    }

    cancel_symbol_scan_if_active(ide);
    picker_clear(ide);
    wsap_modal_extra *ex = modal_extra_get(ide);
    if (ex) modal_extra_reset_state(ex);
    set_modal_input_hidden(ide, false);
    ide->prompt_kind = WSAP_PROMPT_NONE;
    ide->keystroke_recording = false;
    ide->modal_kind = WSAP_MODAL_REFERENCES;
    ide->modal_query[0] = '\0';
    snprintf(ide->modal_title, sizeof(ide->modal_title), "References");
    ide->picker_items = items;
    ide->picker_count = pcount;
    ide->picker_selected = 0u;
    picker_mark_items_changed(ide);
    /* Do not update last_picker_kind: reopening an empty References modal is meaningless. */
    activate_modal_input(ide);
}

static const char *prompt_placeholder_for(wsap_prompt_kind kind)
{
    switch (kind) {
    case WSAP_PROMPT_SAVE_AS: return "File path...";
    case WSAP_PROMPT_NEW_FILE: return "New file name...";
    case WSAP_PROMPT_NEW_DIR: return "New folder name...";
    case WSAP_PROMPT_RENAME_FILE: return "New file or folder name...";
    case WSAP_PROMPT_RENAME_SYMBOL: return "New symbol name...";
    case WSAP_PROMPT_GIT_COMMIT: return "Commit message...";
    case WSAP_PROMPT_ADD_WATCH: return "Watch expression...";
    case WSAP_PROMPT_EDIT_VAR: return "New value...";
    case WSAP_PROMPT_ADD_TOOLCHAIN: return "name=/path/to/bin:lang";
    case WSAP_PROMPT_OPEN_FOLDER: return "Folder path...";
    case WSAP_PROMPT_BRANCH_CREATE: return "New branch name...";
    case WSAP_PROMPT_WORKTREE_ADD: return "branch [path]";
    case WSAP_PROMPT_KEYBINDING_FILTER: return "Filter keybindings...";
    case WSAP_PROMPT_OPEN_FILE: return "File path...";
    case WSAP_PROMPT_PYTHON_VENV: return "Path to virtualenv or python...";
    case WSAP_PROMPT_INSTALL_ICON_PACK: return "Extension ID, GitHub URL, or path...";
    case WSAP_PROMPT_NONE:
    default: return "Enter value...";
    }
}

static bool is_ident_byte(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') ||
           (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') ||
           c == '_';
}

static void read_word_at_caret(const wsap_ide *ide, char *out, size_t out_cap)
{
    if (!out || out_cap == 0u) return;
    out[0] = '\0';
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    if (!ev || !ev->doc) return;
    const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
    if (!pc) return;
    const struct editor_text *txt = editor_document_text(ev->doc);
    uint32_t line_idx = 0u;
    uint64_t col = 0u;
    editor_text_locate(txt, pc->head, &line_idx, &col);
    struct editor_line li;
    if (!editor_text_line(txt, line_idx, &li) || li.length == 0u) return;

    char line_buf[4096];
    uint64_t copy_len = li.length < sizeof(line_buf) ? li.length : sizeof(line_buf);
    uint64_t got = editor_text_copy(txt, li.start, copy_len, line_buf);
    if (got == 0u) return;
    size_t pos = col < got ? (size_t)col : (size_t)got;
    if (pos == got && pos > 0u) {
        pos--;
    } else if (pos > 0u && !is_ident_byte((unsigned char)line_buf[pos]) &&
               is_ident_byte((unsigned char)line_buf[pos - 1u])) {
        pos--;
    }
    if (!is_ident_byte((unsigned char)line_buf[pos])) return;
    size_t start = pos;
    while (start > 0u && is_ident_byte((unsigned char)line_buf[start - 1u])) start--;
    size_t end = pos + 1u;
    while (end < (size_t)got && is_ident_byte((unsigned char)line_buf[end])) end++;
    size_t n = end - start;
    if (n >= out_cap) n = out_cap - 1u;
    memcpy(out, line_buf + start, n);
    out[n] = '\0';
}

void wsap_modals_open_prompt(wsap_ide *ide, wsap_prompt_kind prompt_kind,
                             const char *title, const char *initial_text)
{
    if (!ide) return;
    if (prompt_kind == WSAP_PROMPT_KEYBINDING_FILTER &&
        title && strcmp(title, "Create Keybinding") == 0) {
        open_keymap_form(ide, WSAP_KM_MODE_CREATE, 0u, initial_text, "", "Editor");
        return;
    }
    picker_clear(ide);
    wsap_modal_extra *ex = modal_extra_ensure(ide);
    if (ex) modal_extra_reset_state(ex);
    set_modal_input_hidden(ide, false);
    ide->keystroke_recording = false;
    ide->modal_kind = WSAP_MODAL_PROMPT;
    ide->prompt_kind = prompt_kind;
    snprintf(ide->modal_title, sizeof(ide->modal_title), "%s",
             (title && title[0]) ? title : "Prompt");
    if (initial_text && initial_text[0]) {
        snprintf(ide->modal_query, sizeof(ide->modal_query), "%s", initial_text);
    } else if (prompt_kind == WSAP_PROMPT_RENAME_SYMBOL) {
        read_word_at_caret(ide, ide->modal_query, sizeof(ide->modal_query));
    } else {
        ide->modal_query[0] = '\0';
    }
    ide->focus_part = WSAP_FOCUS_MODAL;
    if (ide->modal_input) {
        bind_modal_input(ide);
        wui_tk_input_set_placeholder(ide->modal_input, prompt_placeholder_for(prompt_kind));
        wui_tk_input_set_text(ide->modal_input, ide->modal_query);
        wui_tk_input_select_all(ide->modal_input);
    }
    wsap_modals_refresh(ide);
    if (ide->modal_input) {
        wui_tk_widget_focus(wui_tk_input_widget(ide->modal_input));
    }
}

void wsap_modals_confirm_dirty(wsap_ide *ide, const char *title,
                               const char *message, wsap_dirty_cb cb, void *ud)
{
    if (!ide || !cb) return;
    open_confirm_dialog(ide, true, title, message, "Save", cb, ud, NULL, NULL);
}

void wsap_modals_confirm_action(wsap_ide *ide, const char *title,
                                const char *message, const char *confirm_label,
                                void (*on_confirm)(void *ud), void *ud)
{
    if (!ide) return;
    open_confirm_dialog(ide, false, title, message, confirm_label, NULL, NULL, on_confirm, ud);
}

void wsap_modals_prompt_text(wsap_ide *ide,
                             const char *title,
                             const char *placeholder,
                             const char *initial_text,
                             wsap_prompt_text_cb on_submit,
                             void *ud)
{
    if (!ide) return;
    wsap_modal_extra *ex = modal_extra_ensure(ide);
    if (!ex) return;
    cancel_symbol_scan_if_active(ide);
    picker_clear(ide);
    modal_extra_reset_state(ex);
    ex->text_prompt_active = true;
    snprintf(ex->text_prompt_placeholder, sizeof(ex->text_prompt_placeholder), "%s",
             (placeholder && placeholder[0]) ? placeholder
             : ((title && title[0]) ? title : "Enter text"));
    ex->text_prompt_cb = on_submit;
    ex->text_prompt_ud = ud;
    set_modal_input_hidden(ide, false);
    ide->keystroke_recording = false;
    ide->modal_kind = WSAP_MODAL_PROMPT;
    ide->prompt_kind = WSAP_PROMPT_NONE;
    snprintf(ide->modal_title, sizeof(ide->modal_title), "%s",
             (title && title[0]) ? title : "Prompt");
    snprintf(ide->modal_query, sizeof(ide->modal_query), "%s",
             initial_text ? initial_text : "");
    ide->focus_part = WSAP_FOCUS_MODAL;
    if (ide->modal_input) {
        bind_modal_input(ide);
        wui_tk_input_set_placeholder(ide->modal_input, ex->text_prompt_placeholder);
        wui_tk_input_set_text(ide->modal_input, ide->modal_query);
        wui_tk_input_select_all(ide->modal_input);
    }
    wsap_modals_refresh(ide);
    if (ide->modal_input) {
        wui_tk_widget_focus(wui_tk_input_widget(ide->modal_input));
    }
}

void wsap_modals_open_char_palette(wsap_ide *ide)
{
    if (!ide) return;
    wsap_modal_extra *ex = modal_extra_ensure(ide);
    if (!ex) return;
    cancel_symbol_scan_if_active(ide);
    picker_clear(ide);

    bool force_term = ex->force_char_target_term;
    wsap_focus_part prev_focus = force_term ? WSAP_FOCUS_TERMINAL : ide->focus_part;
    wsap_terminal_view *tv = (prev_focus == WSAP_FOCUS_TERMINAL)
        ? wsap_ide_active_term_view(ide)
        : NULL;
    wsap_editor_view *ev = (!tv) ? wsap_ide_active_editor(ide) : NULL;

    modal_extra_reset_state(ex);
    ex->char_palette_active = true;
    ex->char_target_focus = tv ? WSAP_FOCUS_TERMINAL : prev_focus;
    ex->char_target_ev = ev;
    ex->char_target_tv = tv;

    size_t n = sizeof(WSAP_CHAR_PALETTE_ITEMS) / sizeof(WSAP_CHAR_PALETTE_ITEMS[0]);
    wsap_picker_entry *items = NULL;
    size_t pcount = 0u;
    size_t pcap = 0u;
    for (size_t i = 0u; i < n; i++) {
        const wsap_char_entry *ce = &WSAP_CHAR_PALETTE_ITEMS[i];
        char label[128];
        char detail[96];
        snprintf(label, sizeof(label), "%s  %s", ce->glyph, ce->name);
        snprintf(detail, sizeof(detail), "%s · %s", ce->category, ce->codepoint);
        picker_push(&items, &pcount, &pcap, label, detail, ce->glyph, (int)i);
    }

    set_modal_input_hidden(ide, false);
    ide->prompt_kind = WSAP_PROMPT_NONE;
    ide->keystroke_recording = false;
    ide->modal_kind = WSAP_MODAL_PROMPT;
    ide->modal_query[0] = '\0';
    snprintf(ide->modal_title, sizeof(ide->modal_title), "Character Palette");
    ide->picker_items = items;
    ide->picker_count = pcount;
    ide->picker_selected = 0u;
    picker_mark_items_changed(ide);
    activate_modal_input(ide);
}

void wsap_modals_open_snippets(wsap_ide *ide)
{
    if (!ide) return;
    wsap_modal_extra *ex = modal_extra_ensure(ide);
    if (!ex) return;
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    if (!ev) {
        wsap_ide_show_toast(ide, "No active editor", NULL);
        return;
    }
    char err[128] = { 0 };
    wsap_snippet_list list;
    if (!wsap_snippets_load(&list, err, sizeof(err))) {
        wsap_ide_show_toast(ide, err[0] ? err : "Failed to load snippets", NULL);
        return;
    }
    if (list.count == 0u) {
        wsap_snippet_list_free(&list);
        wsap_ide_show_toast(ide,
                            "No VSIX snippets installed; install a local VSIX in Extensions",
                            NULL);
        return;
    }
    enum wsap_lang lang = ev->syntax ? wsap_syntax_lang(ev->syntax) : WSAP_LANG_PLAIN;
    wsap_picker_entry *items = NULL;
    size_t count = 0u;
    size_t cap = 0u;
    for (size_t i = 0u; i < list.count; i++) {
        const wsap_snippet *sn = &list.items[i];
        if (!wsap_snippet_matches_language(sn, lang)) continue;
        char label[320];
        char detail[384];
        char payload[32];
        const char *prefix = (sn->prefix && sn->prefix[0]) ? sn->prefix : "";
        const char *name = (sn->name && sn->name[0]) ? sn->name : "Snippet";
        if (prefix[0] && strcmp(prefix, name) != 0) {
            snprintf(label, sizeof(label), "%s  ·  %s", prefix, name);
        } else {
            snprintf(label, sizeof(label), "%s", prefix[0] ? prefix : name);
        }
        const char *desc = (sn->description && sn->description[0]) ? sn->description : NULL;
        snprintf(detail, sizeof(detail), "%s · %s%s%s",
                 (sn->language && sn->language[0]) ? sn->language : "all",
                 (sn->extension_name && sn->extension_name[0]) ? sn->extension_name : "VSIX",
                 desc ? " · " : "", desc ? desc : "");
        snprintf(payload, sizeof(payload), "%zu", i);
        picker_push(&items, &count, &cap, label, detail, payload, (int)i);
    }
    if (count == 0u) {
        free(items);
        wsap_snippet_list_free(&list);
        char msg[160];
        snprintf(msg, sizeof(msg), "No snippets for %s", wsap_lang_name(lang));
        wsap_ide_show_toast(ide, msg, NULL);
        return;
    }

    cancel_symbol_scan_if_active(ide);
    picker_clear(ide);
    modal_extra_reset_state(ex);
    ex->snippet_picker_active = true;
    ex->snippet_target_ev = ev;
    ex->snippet_items = list;

    set_modal_input_hidden(ide, false);
    ide->prompt_kind = WSAP_PROMPT_NONE;
    ide->keystroke_recording = false;
    ide->modal_kind = WSAP_MODAL_PROMPT;
    ide->modal_query[0] = '\0';
    if (lang == WSAP_LANG_PLAIN) {
        snprintf(ide->modal_title, sizeof(ide->modal_title), "Snippets");
    } else {
        snprintf(ide->modal_title, sizeof(ide->modal_title), "Snippets — %s",
                 wsap_lang_name(lang));
    }
    ide->picker_items = items;
    ide->picker_count = count;
    ide->picker_selected = 0u;
    picker_mark_items_changed(ide);
    activate_modal_input(ide);
}

void wsap_modals_open_extensions(wsap_ide *ide)
{
    if (!ide) return;
    wsap_modal_extra *ex = modal_extra_ensure(ide);
    if (!ex) return;
    cancel_symbol_scan_if_active(ide);
    picker_clear(ide);
    modal_extra_reset_state(ex);
    ex->extensions_active = true;

    set_modal_input_hidden(ide, true);
    ide->prompt_kind = WSAP_PROMPT_NONE;
    ide->keystroke_recording = false;
    ide->modal_kind = WSAP_MODAL_PROMPT;
    ide->modal_query[0] = '\0';
    snprintf(ide->modal_title, sizeof(ide->modal_title), "Extensions & Tooling");
    ide->focus_part = WSAP_FOCUS_MODAL;
    wsap_modals_refresh(ide);
    if (ex->ext_close_btn) {
        wui_tk_widget_focus(ex->ext_close_btn);
    }
}

static uint32_t overlay_now_ms(const wsap_ide *ide)
{
    return (ide && ide->window) ? (uint32_t)wui_tk_yasl_window_frame_time_ms(ide->window) : 0u;
}

static int32_t round_px(float v)
{
    return (int32_t)(v + (v >= 0.0f ? 0.5f : -0.5f));
}

static void apply_subtree_opacity(wui_tk_widget *w, float alpha)
{
    if (!w || w->impl.destroyed) return;
    if (alpha < 0.0f) alpha = 0.0f;
    if (alpha > 1.0f) alpha = 1.0f;
    w->style.opacity = alpha;
    w->style.has_flags |= WUI_TK_CSS_HAS_OPACITY;
    /* Keep any active CSS color-transition opacity in sync so fade curves never double-ease. */
    if (w->impl.style_anim.valid) {
        w->impl.style_anim.opacity_from = alpha;
        w->impl.style_anim.opacity_to = alpha;
        w->impl.style_anim.opacity_current = alpha;
    }
    for (wui_tk_widget *c = w->first_child; c; c = c->next_sibling) {
        apply_subtree_opacity(c, alpha);
    }
}

typedef enum wsap_overlay_role {
    WSAP_OVERLAY_ROLE_MODAL = 0,
    WSAP_OVERLAY_ROLE_WHICH_KEY,
    WSAP_OVERLAY_ROLE_TOAST,
} wsap_overlay_role;

typedef struct wsap_overlay_host {
    wui_tk_widget widget;
    wsap_ide *ide;
    wui_tk_widget *child;
    wsap_overlay_role role;
    bool has_scrim;
    float y_fraction;
    float slide_in_px;
    float slide_out_px;
    uint16_t dur_in_ms;
    uint16_t dur_out_ms;
} wsap_overlay_host;

static void overlay_host_refs(wsap_ide *ide, wsap_overlay_role role,
                              wui_tk_scalar_anim **anim,
                              float **progress,
                              bool **closing,
                              bool **open_visual)
{
    switch (role) {
    case WSAP_OVERLAY_ROLE_MODAL:
        *anim = &ide->modal_anim;
        *progress = &ide->modal_progress;
        *closing = &ide->modal_closing;
        *open_visual = &ide->modal_open_visual;
        break;
    case WSAP_OVERLAY_ROLE_WHICH_KEY:
        *anim = &ide->which_key_anim;
        *progress = &ide->which_key_progress;
        *closing = &ide->which_key_closing;
        *open_visual = &ide->which_key_open_visual;
        break;
    case WSAP_OVERLAY_ROLE_TOAST:
    default:
        *anim = &ide->toast_anim;
        *progress = &ide->toast_progress;
        *closing = &ide->toast_closing;
        *open_visual = &ide->toast_open_visual;
        break;
    }
}

static void clear_toast_actions(wsap_ide *ide)
{
    if (!ide || !ide->toast_overlay) return;
    wui_tk_widget *keep = ide->toast_label ? wui_tk_label_widget(ide->toast_label) : NULL;
    wui_tk_widget *child = ide->toast_overlay->first_child;
    while (child) {
        wui_tk_widget *next = child->next_sibling;
        if (child != keep) {
            wui_tk_widget_remove_child(ide->toast_overlay, child);
            wui_tk_widget_destroy(child);
        }
        child = next;
    }
}

static void finish_toast_clear(wsap_ide *ide)
{
    clear_toast_actions(ide);
    if (ide && ide->toast_label) {
        wui_tk_label_set_text(ide->toast_label, "");
    }
}

static void overlay_host_finish_close(wsap_overlay_host *h)
{
    wsap_ide *ide = h->ide;
    if (!ide) return;
    wui_tk_scalar_anim *anim = NULL;
    float *progress = NULL;
    bool *closing = NULL;
    bool *open_visual = NULL;
    overlay_host_refs(ide, h->role, &anim, &progress, &closing, &open_visual);
    *closing = false;
    *open_visual = false;
    *progress = 0.0f;
    if (h->child) {
        wui_tk_widget_set_hidden(h->child, true);
    }
    wui_tk_widget_set_hidden(&h->widget, true);
    switch (h->role) {
    case WSAP_OVERLAY_ROLE_MODAL:
        if (ide->modal_kind == WSAP_MODAL_NONE) {
            wsap_modal_extra *ex = modal_extra_get(ide);
            if (ex) modal_extra_clear_widgets(ex);
            set_modal_input_hidden(ide, false);
            if (ide->modal_input) wui_tk_input_set_text(ide->modal_input, "");
            wsap_ui_clear_children(ide->modal_list);
        }
        break;
    case WSAP_OVERLAY_ROLE_WHICH_KEY:
        if (!ide->which_key_visible) {
            wsap_ui_clear_children(ide->which_key_overlay);
        }
        break;
    case WSAP_OVERLAY_ROLE_TOAST:
        if (!ide->toast_text[0]) {
            finish_toast_clear(ide);
        }
        break;
    }
}

static void overlay_host_start_open(wsap_ide *ide, wsap_overlay_role role,
                                    wui_tk_widget *host_w, wui_tk_widget *child)
{
    if (!ide || !host_w || !child) return;
    wsap_overlay_host *h = WUI_TK_CONTAINER_OF(host_w, wsap_overlay_host, widget);
    wui_tk_scalar_anim *anim = NULL;
    float *progress = NULL;
    bool *closing = NULL;
    bool *open_visual = NULL;
    overlay_host_refs(ide, role, &anim, &progress, &closing, &open_visual);

    if (role == WSAP_OVERLAY_ROLE_MODAL) {
        wui_tk_widget_set_pointer_transparent(host_w, false);
    }
    wui_tk_widget_set_hidden(child, false);
    wui_tk_widget_set_hidden(host_w, false);
    if (role == WSAP_OVERLAY_ROLE_MODAL) {
        wui_tk_widget_set_modal(host_w, true);
    }

    if (!ide->window) {
        *closing = false;
        *open_visual = true;
        *progress = 1.0f;
        wui_tk_scalar_anim_retarget(anim, 1.0f, 0u, 0u, WUI_TK_EASING_LINEAR);
        apply_subtree_opacity(child, 1.0f);
        return;
    }

    uint32_t now_ms = overlay_now_ms(ide);
    if (!*open_visual || *closing) {
        if (!*open_visual && !*closing) {
            wui_tk_scalar_anim_retarget(anim, 0.0f, now_ms, 0u, WUI_TK_EASING_LINEAR);
        }
        *closing = false;
        *open_visual = true;
        wui_tk_scalar_anim_retarget(anim, 1.0f, now_ms, h->dur_in_ms,
                                    WUI_TK_EASING_OUT_EXPO);
        *progress = wui_tk_scalar_anim_sample(anim, now_ms);
        if (*progress < 0.0f) *progress = 0.0f;
        if (*progress > 1.0f) *progress = 1.0f;
    }
    apply_subtree_opacity(child, *progress);
    wui_tk_widget_invalidate_flags(host_w, WUI_TK_WIDGET_INVALIDATE_LAYOUT);
    wui_tk_yasl_window_redraw(ide->window);
}

static void overlay_host_start_close(wsap_ide *ide, wsap_overlay_role role,
                                     wui_tk_widget *host_w, wui_tk_widget *child)
{
    if (!ide || !host_w || !child) return;
    wsap_overlay_host *h = WUI_TK_CONTAINER_OF(host_w, wsap_overlay_host, widget);
    wui_tk_scalar_anim *anim = NULL;
    float *progress = NULL;
    bool *closing = NULL;
    bool *open_visual = NULL;
    overlay_host_refs(ide, role, &anim, &progress, &closing, &open_visual);

    if (role == WSAP_OVERLAY_ROLE_MODAL) {
        /* Release modal input blocking immediately so clicks/keys reach the editor during exit. */
        wui_tk_widget_set_pointer_transparent(host_w, true);
        wui_tk_widget_set_modal(host_w, false);
    }

    if (!ide->window || (!*open_visual && !*closing)) {
        overlay_host_finish_close(h);
        return;
    }

    uint32_t now_ms = overlay_now_ms(ide);
    if (!*closing) {
        *closing = true;
        wui_tk_scalar_anim_retarget(anim, 0.0f, now_ms, h->dur_out_ms,
                                    WUI_TK_EASING_EASE_OUT_CUBIC);
    }
    *progress = wui_tk_scalar_anim_sample(anim, now_ms);
    if (*progress < 0.0f) *progress = 0.0f;
    if (*progress > 1.0f) *progress = 1.0f;
    apply_subtree_opacity(child, *progress);
    wui_tk_widget_invalidate_flags(host_w, WUI_TK_WIDGET_INVALIDATE_LAYOUT);
    wui_tk_yasl_window_redraw(ide->window);
}

static wui_tk_vec2f overlay_host_measure(const wui_tk_widget *widget,
                                         wui_tk_constraintsf constraints)
{
    (void)widget;
    return constraints.max;
}

static void overlay_host_layout(wui_tk_widget *widget, wui_tk_rect2f bounds)
{
    wsap_overlay_host *h = WUI_TK_CONTAINER_OF(widget, wsap_overlay_host, widget);
    if (!h->ide || !h->child || h->child->impl.hidden) {
        return;
    }
    wui_tk_scalar_anim *anim = NULL;
    float *progress = NULL;
    bool *closing = NULL;
    bool *open_visual = NULL;
    overlay_host_refs(h->ide, h->role, &anim, &progress, &closing, &open_visual);

    wui_tk_vec2f size = wui_tk_custom_measure_child(h->child,
        (wui_tk_constraintsf){ .max = wui_tk_rect2f_size(bounds) });
    if (h->role == WSAP_OVERLAY_ROLE_MODAL && h->ide->modal_kind == WSAP_MODAL_PROJECT_SYMBOLS) {
        size.x = fminf(size.x, fmaxf(0, bounds.width - 16));
        size.y = fminf(size.y, fmaxf(0, bounds.height - 16));
    }
    float free_h = wui_tk_max_f(0.0f, bounds.height - size.y);
    float slide = *closing ? h->slide_out_px : h->slide_in_px;
    float y = free_h * h->y_fraction + (1.0f - *progress) * slide;
    wui_tk_custom_place_child(h->child, wui_tk_rect2f_make(
        (bounds.width - size.x) / 2.0f, wui_tk_clamp_f(y, 0, free_h), size.x, size.y));
}

static void overlay_host_paint(const wui_tk_widget *widget, wui_tk_canvas *canvas)
{
    const wsap_overlay_host *h = WUI_TK_CONTAINER_OF((wui_tk_widget *)widget,
                                                     wsap_overlay_host, widget);
    if (!h->has_scrim || !h->ide) return;
    float p = h->ide->modal_progress;
    if (p < 0.0f) p = 0.0f;
    if (p > 1.0f) p = 1.0f;
    float max_alpha = (h->ide->theme && !h->ide->theme->dark) ? 88.0f : 148.0f;
    uint8_t a = (uint8_t)round_px(p * max_alpha);
    if (a > 0u) {
        wui_tk_canvas_rect(canvas, canvas->bounds, wui_tk_rgba(0, 0, 0, a));
    }
}

static uint64_t overlay_host_tick(wui_tk_widget *widget, uint64_t now_ms)
{
    wsap_overlay_host *h = WUI_TK_CONTAINER_OF(widget, wsap_overlay_host, widget);
    if (!h->ide || !h->child) return 0u;
    wui_tk_scalar_anim *anim = NULL;
    float *progress = NULL;
    bool *closing = NULL;
    bool *open_visual = NULL;
    overlay_host_refs(h->ide, h->role, &anim, &progress, &closing, &open_visual);

    uint32_t t = (uint32_t)now_ms;
    float prev = *progress;
    float p = wui_tk_scalar_anim_sample(anim, t);
    if (p < 0.0f) p = 0.0f;
    if (p > 1.0f) p = 1.0f;
    bool active = wui_tk_scalar_anim_is_active(anim, t);
    *progress = p;

    if (*closing && !active) {
        overlay_host_finish_close(h);
        return 0u;
    }
    if (active || p != prev) {
        apply_subtree_opacity(h->child, p);
        wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_LAYOUT);
    }
    return active ? now_ms : 0u;
}

static bool modal_backdrop_event(wui_tk_widget *widget, const wui_tk_ui_event *event)
{
    wsap_overlay_host *h = WUI_TK_CONTAINER_OF(widget, wsap_overlay_host, widget);
    wsap_ide *ide = h->ide;
    if (!ide || !event || ide->modal_closing || ide->modal_kind == WSAP_MODAL_NONE) {
        return false;
    }
    if (event->kind == WUI_TK_EVENT_POINTER) {
        const wui_tk_pointer_event *pe = &event->data.pointer;
        if (pe->kind == WUI_TK_POINTER_PRESS) {
            if (!ide->modal_overlay ||
                !wui_tk_rect2i_contains(ide->modal_overlay->bounds, pe->pos)) {
                wsap_modals_close(ide);
            }
            return true;
        }
        if (pe->kind == WUI_TK_POINTER_SCROLL) {
            /* Let wheel events inside the modal card bubble into wui_tk's
             * modal-bounded scroll_wheel() handler, while blocking background panes. */
            if (ide->modal_overlay &&
                wui_tk_rect2i_contains(ide->modal_overlay->bounds, pe->pos)) {
                return false;
            }
            return true;
        }
        /* Keep remaining pointer moves/releases off background panes while open. */
        return true;
    }
    if (event->kind == WUI_TK_EVENT_KEY && event->data.key.pressed) {
        wui_tk_ui_key key = (wui_tk_ui_key)event->data.key.key;
        if (key == WUI_TK_UI_KEY_ESCAPE) {
            wsap_modals_close(ide);
            return true;
        }
        wsap_modal_extra *ex = modal_extra_get(ide);
        if (ex && ex->confirm_active) {
            if (key == WUI_TK_UI_KEY_TAB) {
                bool back = (event->data.key.mods & WUI_TK_UI_MOD_SHIFT) != 0u;
                return confirm_cycle_focus(ex, back);
            }
            if (!event->data.key.repeat &&
                (key == WUI_TK_UI_KEY_ENTER || key == WUI_TK_UI_KEY_KP_ENTER)) {
                if (ex->confirm_cancel_btn && wui_tk_widget_has_focus(ex->confirm_cancel_btn)) {
                    confirm_resolve(ide, WSAP_DIRTY_CANCEL);
                } else if (ex->confirm_discard_btn && wui_tk_widget_has_focus(ex->confirm_discard_btn)) {
                    confirm_resolve(ide, WSAP_DIRTY_DISCARD);
                } else {
                    confirm_resolve(ide, WSAP_DIRTY_SAVE);
                }
                return true;
            }
        }
        if (ex && ex->km_mode != WSAP_KM_MODE_NONE && key == WUI_TK_UI_KEY_TAB) {
            bool back = (event->data.key.mods & WUI_TK_UI_MOD_SHIFT) != 0u;
            return km_cycle_focus(ex, back);
        }
        if (ex && ex->extensions_active) {
            if (key == WUI_TK_UI_KEY_TAB) {
                wui_tk_widget *ring[4];
                size_t n = 0u;
                if (ex->ext_switch_btn) ring[n++] = ex->ext_switch_btn;
                if (ex->ext_snippets_btn) ring[n++] = ex->ext_snippets_btn;
                if (ex->ext_install_vsix_btn) ring[n++] = ex->ext_install_vsix_btn;
                if (ex->ext_close_btn) ring[n++] = ex->ext_close_btn;
                return cycle_focus_list(ring, n,
                                        (event->data.key.mods & WUI_TK_UI_MOD_SHIFT) != 0u);
            }
            if (!event->data.key.repeat &&
                (key == WUI_TK_UI_KEY_ENTER || key == WUI_TK_UI_KEY_KP_ENTER)) {
                if (ex->ext_switch_btn && wui_tk_widget_has_focus(ex->ext_switch_btn)) {
                    wsap_modals_open(ide, WSAP_MODAL_ICON_PACKS);
                } else if (ex->ext_snippets_btn && wui_tk_widget_has_focus(ex->ext_snippets_btn)) {
                    wsap_modals_open_snippets(ide);
                } else if (ex->ext_install_vsix_btn &&
                           wui_tk_widget_has_focus(ex->ext_install_vsix_btn)) {
                    wsap_modals_prompt_text(ide, "Install Local VSIX",
                                            "Path to local .vsix archive...", "",
                                            ext_vsix_prompt_submit, ide);
                } else {
                    wsap_modals_close(ide);
                }
                return true;
            }
        }
        if (ide->modal_kind == WSAP_MODAL_LSP_COMMANDS && key == WUI_TK_UI_KEY_TAB) {
            (void)wsap_modals_toggle_lsp_arguments_focus(ide);
            return true;
        }
    }
    return false;
}

static const wui_tk_widget_ops WSAP_OVERLAY_MODAL_OPS = {
    .name = "wsap_modal_backdrop",
    .measure = overlay_host_measure,
    .layout = overlay_host_layout,
    .event_px = modal_backdrop_event,
    .tick = overlay_host_tick,
    .paint = overlay_host_paint,
};

static const wui_tk_widget_ops WSAP_OVERLAY_PASSIVE_OPS = {
    .name = "wsap_overlay_host",
    .measure = overlay_host_measure,
    .layout = overlay_host_layout,
    .tick = overlay_host_tick,
};

static wsap_overlay_host *overlay_host_new(wsap_ide *ide, wsap_overlay_role role,
                                           wui_tk_widget *child, const char *cls,
                                           bool is_modal, bool has_scrim,
                                           float y_fraction,
                                           float slide_in_px, float slide_out_px,
                                           uint16_t dur_in_ms, uint16_t dur_out_ms)
{
    wsap_overlay_host *h = calloc(1u, sizeof(*h));
    if (!h) return NULL;
    h->ide = ide;
    h->child = child;
    h->role = role;
    h->has_scrim = has_scrim;
    h->y_fraction = y_fraction;
    h->slide_in_px = slide_in_px;
    h->slide_out_px = slide_out_px;
    h->dur_in_ms = dur_in_ms;
    h->dur_out_ms = dur_out_ms;
    wui_tk_widget_init(&h->widget,
                       is_modal ? &WSAP_OVERLAY_MODAL_OPS : &WSAP_OVERLAY_PASSIVE_OPS, h);
    /* Let wui_tk_widget_destroy() retire and free h after dispatch finishes. */
    h->widget.impl.owns_storage = true;
    wui_tk_widget_set_class(&h->widget, cls);
    wui_tk_widget_set_placement(&h->widget, (wui_tk_placement){
        .kind = WUI_TK_PLACE_FILL,
    });
    if (is_modal) {
        wui_tk_widget_set_modal(&h->widget, true);
    }
    wui_tk_widget_set_hidden(&h->widget, true);
    if (child && !wui_tk_widget_add_child(&h->widget, child)) {
        wui_tk_widget_destroy(&h->widget);
        return NULL;
    }
    return h;
}

void wsap_modals_build_overlays(wsap_ide *ide)
{
    if (!ide) return;
    ide->modal_overlay = wui_tk_column_new(NULL);
    wui_tk_widget_set_class(ide->modal_overlay, "ide-overlay");
    wui_tk_widget_set_hidden(ide->modal_overlay, true);
    ide->modal_input = wui_tk_input_new(ide->modal_overlay, "");
    ide->modal_list = wui_tk_column_new(ide->modal_overlay);
    wui_tk_widget_set_class(ide->modal_list, "ide-scroll-list");
    wsap_overlay_host *mh = overlay_host_new(
        ide, WSAP_OVERLAY_ROLE_MODAL, ide->modal_overlay,
        "ide-modal-backdrop", true, true, 0.14f, -24.0f, -14.0f, 210u, 150u);
    ide->modal_backdrop = mh ? &mh->widget : NULL;

    ide->which_key_overlay = wui_tk_column_new(NULL);
    wui_tk_widget_set_class(ide->which_key_overlay, "ide-which-key");
    wui_tk_widget_set_hidden(ide->which_key_overlay, true);
    wsap_overlay_host *wh = overlay_host_new(
        ide, WSAP_OVERLAY_ROLE_WHICH_KEY, ide->which_key_overlay,
        "ide-overlay-host", false, false, 0.72f, 16.0f, 10.0f, 180u, 130u);
    ide->which_key_host = wh ? &wh->widget : NULL;

    ide->toast_overlay = wui_tk_row_new(NULL);
    wui_tk_widget_set_class(ide->toast_overlay, "ide-toast");
    wui_tk_widget_set_hidden(ide->toast_overlay, true);
    ide->toast_label = wui_tk_label_new(ide->toast_overlay, "");
    wsap_overlay_host *th = overlay_host_new(
        ide, WSAP_OVERLAY_ROLE_TOAST, ide->toast_overlay,
        "ide-overlay-host", false, false, 0.90f, 18.0f, 12.0f, 220u, 180u);
    ide->toast_host = th ? &th->widget : NULL;
}

void wsap_modals_destroy_overlays(wsap_ide *ide)
{
    if (!ide) return;
    if (ide->window) {
        wui_tk_surface *surf = wui_tk_yasl_ui_surface(ide->window);
        if (surf) {
            if (ide->modal_backdrop) wui_tk_surface_remove_overlay(surf, ide->modal_backdrop);
            if (ide->which_key_host) wui_tk_surface_remove_overlay(surf, ide->which_key_host);
            if (ide->toast_host) wui_tk_surface_remove_overlay(surf, ide->toast_host);
        }
    }
    if (ide->modal_backdrop) {
        wui_tk_widget_destroy(ide->modal_backdrop);
    } else if (ide->modal_overlay) {
        wui_tk_widget_destroy(ide->modal_overlay);
    }
    if (ide->which_key_host) {
        wui_tk_widget_destroy(ide->which_key_host);
    } else if (ide->which_key_overlay) {
        wui_tk_widget_destroy(ide->which_key_overlay);
    }
    if (ide->toast_host) {
        wui_tk_widget_destroy(ide->toast_host);
    } else if (ide->toast_overlay) {
        wui_tk_widget_destroy(ide->toast_overlay);
    }
    ide->modal_backdrop = NULL;
    ide->modal_overlay = NULL;
    ide->modal_input = NULL;
    ide->modal_list = NULL;
    ide->which_key_host = NULL;
    ide->which_key_overlay = NULL;
    ide->toast_host = NULL;
    ide->toast_overlay = NULL;
    ide->toast_label = NULL;
    modal_extra_destroy(ide->modal_state);
    ide->modal_state = NULL;
}

void wsap_modals_close(wsap_ide *ide)
{
    if (!ide) return;
    bool save_as_prompt = ide->prompt_kind == WSAP_PROMPT_SAVE_AS;
    wsap_modal_extra *ex = modal_extra_get(ide);
    wsap_dirty_cb cancel_cb = NULL;
    void *cancel_ud = NULL;
    if (ex) {
        if (ex->confirm_active && ex->confirm_is_dirty && ex->dirty_cb) {
            cancel_cb = ex->dirty_cb;
            cancel_ud = ex->dirty_ud;
        }
        modal_extra_reset_state(ex);
    }
    if (ide->modal_kind == WSAP_MODAL_PROJECT_SYMBOLS && ide->sym_index) {
        wsap_symbol_index_cancel(ide->sym_index);
        wsap_symbol_index_invalidate_files(ide->sym_index);
    }
    ide->sym_scanning = false;
    ide->sym_partial = false;
    ide->sym_total_matched = 0u;
    picker_clear(ide);
    ide->modal_kind = WSAP_MODAL_NONE;
    ide->prompt_kind = WSAP_PROMPT_NONE;
    ide->keystroke_recording = false;
    ide->modal_query[0] = '\0';
    ide->modal_title[0] = '\0';
    ide->lsp_args_focused = false;
    ide->lsp_args_query[0] = '\0';
    if (ide->modal_backdrop && ide->modal_overlay) {
        overlay_host_start_close(ide, WSAP_OVERLAY_ROLE_MODAL,
                                 ide->modal_backdrop, ide->modal_overlay);
    } else {
        if (ex) modal_extra_clear_widgets(ex);
        set_modal_input_hidden(ide, false);
        if (ide->modal_input) wui_tk_input_set_text(ide->modal_input, "");
        wsap_ui_clear_children(ide->modal_list);
        if (ide->modal_overlay) wui_tk_widget_set_hidden(ide->modal_overlay, true);
    }
    focus_active_content(ide);
    if (cancel_cb) {
        cancel_cb(WSAP_DIRTY_CANCEL, cancel_ud);
    }
    if (save_as_prompt) wsap_ide_cancel_save_as(ide);
}

static void picker_list_scroll_to_selected(wsap_picker_list *pl);

void wsap_modals_move_selection(wsap_ide *ide, int delta, int edge)
{
    if (!ide) return;
    size_t visible = modal_visible_count(ide);
    if (visible == 0u) {
        ide->picker_selected = 0u;
        return;
    }
    size_t prev = ide->picker_selected;
    if (edge < 0) {
        ide->picker_selected = 0u;
    } else if (edge > 0) {
        ide->picker_selected = visible - 1u;
    } else if (delta != 0) {
        long long count = (long long)visible;
        long long next = (long long)ide->picker_selected + (long long)delta;
        next %= count;
        if (next < 0) next += count;
        ide->picker_selected = (size_t)next;
    }
    if (ide->modal_kind == WSAP_MODAL_LSP_COMMANDS) {
        lsp_selector_sync_selection(ide);
        lsp_selector_sync_chrome(ide);
    }
    wsap_modal_extra *ex = modal_extra_get(ide);
    if (ex && ex->preview_open && ide->picker_selected != prev)
        wsap_symbol_preview_update(ex->symbol_preview);
    if (ex && ex->picker_list) {
        ex->picker_list->ensure_selected_visible = true;
        picker_list_scroll_to_selected(ex->picker_list);
        if (ide->picker_selected != prev || delta != 0 || edge != 0) {
            wui_tk_widget_invalidate_flags(&ex->picker_list->widget,
                                           WUI_TK_WIDGET_INVALIDATE_PAINT);
            if (ide->window) wui_tk_yasl_window_redraw(ide->window);
        }
    }
}

static bool confirm_go_to_line(wsap_ide *ide)
{
    const char *p = ide->modal_query;
    while (*p && isspace((unsigned char)*p)) p++;
    if (!*p) {
        wsap_modals_close(ide);
        return false;
    }
    errno = 0;
    char *end = NULL;
    unsigned long line = strtoul(p, &end, 10);
    if (errno != 0 || end == p || line == 0u) {
        wsap_ide_show_toast(ide, "Invalid line number", NULL);
        return false;
    }
    unsigned long col = 1u;
    while (*end && isspace((unsigned char)*end)) end++;
    if (*end == ':') {
        end++;
        unsigned long parsed_col = strtoul(end, NULL, 10);
        if (parsed_col > 0u) col = parsed_col;
    }
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    wsap_modals_close(ide);
    if (!ev || !ev->doc) return false;
    if (jump_editor_to_line_col(ev, (uint32_t)line, (uint32_t)col)) {
        wsap_ide_update_statusbar(ide);
        return true;
    }
    return false;
}

static void normalize_path_input(char *buf, size_t cap)
{
    if (!buf || cap == 0u) return;
    size_t len = strlen(buf);
    size_t start = 0u;
    while (start < len && isspace((unsigned char)buf[start])) start++;
    while (len > start && isspace((unsigned char)buf[len - 1u])) len--;
    if (len >= start + 2u &&
        ((buf[start] == '"' && buf[len - 1u] == '"') ||
         (buf[start] == '\'' && buf[len - 1u] == '\''))) {
        start++;
        len--;
    }
    if (start > 0u) memmove(buf, buf + start, len - start);
    buf[len - start] = '\0';
    if (buf[0] == '~' && (buf[1] == '/' || buf[1] == '\0')) {
        const char *home = getenv("HOME");
        if (home && home[0]) {
            char expanded[1024];
            int n = snprintf(expanded, sizeof(expanded), "%s%s", home, buf + 1);
            if (n > 0 && (size_t)n < sizeof(expanded)) {
                size_t copy = (size_t)n < cap - 1u ? (size_t)n : cap - 1u;
                memcpy(buf, expanded, copy);
                buf[copy] = '\0';
            }
        }
    }
}

static bool confirm_prompt(wsap_ide *ide)
{
    wsap_prompt_kind prompt = ide->prompt_kind;
    char val[sizeof(ide->modal_query)];
    snprintf(val, sizeof(val), "%s", ide->modal_query);
    if (prompt == WSAP_PROMPT_RENAME_SYMBOL) {
        if (!val[0]) {
            wsap_modals_close(ide);
            return false;
        }
        if (ide->modal_input) {
            const char *cur = wui_tk_input_text(ide->modal_input);
            if (!cur || strcmp(cur, val) != 0) {
                wui_tk_input_set_text(ide->modal_input, val);
            }
            bool ok = wsap_dispatch_action(ide, WSAP_ACT_EDITOR_CONFIRM_RENAME, NULL);
            if (ide->modal_kind != WSAP_MODAL_NONE) {
                wsap_modals_close(ide);
            }
            return ok;
        }
        wsap_modals_close(ide);
        wsap_ide_show_toast(ide, "No active LSP for rename", NULL);
        return false;
    }
    /* Confirmation clears prompt_kind first so close does not treat the
     * resolved prompt as a cancellation. */
    ide->prompt_kind = WSAP_PROMPT_NONE;
    wsap_modals_close(ide);

    switch (prompt) {
    case WSAP_PROMPT_SAVE_AS:
        return wsap_ide_confirm_save_as(ide, val);

    case WSAP_PROMPT_NEW_FILE: {
        if (!val[0]) return false;
        char full[1024];
        if (!resolve_path(ide, val, NULL, full, sizeof(full))) return false;
        if (wsap_project_new_file(ide->project, full)) {
            file_cache_invalidate(ide);
            wsap_panels_rebuild_left(ide);
            wsap_ide_open_file(ide, full, 0u, 0u);
            wsap_ide_show_toast(ide, "Created file", NULL);
            return true;
        }
        wsap_ide_show_toast(ide, "Failed to create file", NULL);
        return false;
    }

    case WSAP_PROMPT_NEW_DIR: {
        if (!val[0]) return false;
        char full[1024];
        if (!resolve_path(ide, val, NULL, full, sizeof(full))) return false;
        if (wsap_project_new_dir(ide->project, full)) {
            file_cache_invalidate(ide);
            wsap_panels_rebuild_left(ide);
            wsap_ide_show_toast(ide, "Created directory", NULL);
            return true;
        }
        wsap_ide_show_toast(ide, "Failed to create directory", NULL);
        return false;
    }

    case WSAP_PROMPT_RENAME_FILE: {
        if (!val[0]) return false;
        const char *old_path = NULL;
        const wsap_project_entry *sel = wsap_project_entry_get(ide->project, ide->project_selected);
        if (sel && sel->path) {
            old_path = sel->path;
        } else {
            wsap_tab *tab = wsap_ide_active_tab(ide);
            if (tab) old_path = tab->path;
        }
        if (!old_path || !old_path[0]) return false;
        char base[1024];
        parent_dir_of(old_path, base, sizeof(base));
        char new_path[1024];
        if (!resolve_path(ide, val, strchr(val, '/') ? NULL : base, new_path, sizeof(new_path))) {
            return false;
        }
        if (wsap_project_rename(ide->project, old_path, new_path)) {
            file_cache_invalidate(ide);
            if (ide->active_pane) {
                for (size_t i = 0u; i < ide->active_pane->tab_count; i++) {
                    wsap_tab *t = ide->active_pane->tabs[i];
                    if (t->path && strcmp(t->path, old_path) == 0) {
                        free(t->path);
                        free(t->title);
                        t->path = strdup(new_path);
                        t->title = strdup(basename_of(new_path));
                    }
                }
            }
            wsap_panels_rebuild_left(ide);
            wsap_ide_rebuild_panes(ide);
            wsap_ide_show_toast(ide, "Renamed file", NULL);
            return true;
        }
        wsap_ide_show_toast(ide, "Rename failed", NULL);
        return false;
    }

    case WSAP_PROMPT_GIT_COMMIT: {
        if (!ide->git || !val[0]) return false;
        snprintf(ide->git_commit_msg, sizeof(ide->git_commit_msg), "%s", val);
        char hash[41] = { 0 };
        if (wsap_git_commit(ide->git, val, false, hash) == WSAP_GIT_OK) {
            char msg[96];
            snprintf(msg, sizeof(msg), "Committed %.7s", hash);
            wsap_panels_rebuild_left(ide);
            wsap_ide_refresh_git_for_active(ide);
            wsap_ide_show_toast(ide, msg, NULL);
            return true;
        }
        const char *err = wsap_git_last_error(ide->git);
        wsap_ide_show_toast(ide, (err && err[0]) ? err : "Commit failed", NULL);
        return false;
    }

    case WSAP_PROMPT_ADD_WATCH: {
        if (!ide->dap || !val[0]) return false;
        if (wsap_dap_add_watch(ide->dap, val)) {
            wsap_panels_rebuild_bottom(ide);
            wsap_ide_show_toast(ide, "Watch added", NULL);
            return true;
        }
        return false;
    }

    case WSAP_PROMPT_EDIT_VAR: {
        if (!ide->dap || !val[0]) return false;
        size_t vc = 0u;
        const wsap_dap_variable *vars = wsap_dap_variables(ide->dap, &vc);
        if (ide->var_selected >= vc || !vars[ide->var_selected].name) return false;
        size_t sc = 0u;
        const wsap_dap_scope *scopes = wsap_dap_scopes(ide->dap, &sc);
        int64_t ref = sc > 0u ? scopes[0].variables_ref : 0;
        if (wsap_dap_set_variable(ide->dap, ref, vars[ide->var_selected].name, val)) {
            wsap_panels_rebuild_bottom(ide);
            wsap_ide_show_toast(ide, "Variable updated", NULL);
            return true;
        }
        wsap_ide_show_toast(ide, "Failed to edit variable", NULL);
        return false;
    }

    case WSAP_PROMPT_ADD_TOOLCHAIN: {
        if (!val[0]) return false;
        char name[256];
        char path[512];
        char lang[64] = { 0 };
        const char *eq = strchr(val, '=');
        if (eq) {
            size_t nlen = (size_t)(eq - val);
            if (nlen >= sizeof(name)) nlen = sizeof(name) - 1u;
            memcpy(name, val, nlen);
            name[nlen] = '\0';
            const char *rest = eq + 1;
            const char *colon = strchr(rest, ':');
            if (colon) {
                size_t plen = (size_t)(colon - rest);
                if (plen >= sizeof(path)) plen = sizeof(path) - 1u;
                memcpy(path, rest, plen);
                path[plen] = '\0';
                snprintf(lang, sizeof(lang), "%s", colon + 1);
            } else {
                snprintf(path, sizeof(path), "%s", rest);
            }
        } else {
            snprintf(path, sizeof(path), "%s", val);
            snprintf(name, sizeof(name), "%s", basename_of(val));
        }
        if (wsap_toolchains_add(&ide->toolchains, name, path, lang[0] ? lang : NULL)) {
            wsap_ide_show_toast(ide, "Toolchain added", NULL);
            return true;
        }
        wsap_ide_show_toast(ide, "Failed to add toolchain", NULL);
        return false;
    }

    case WSAP_PROMPT_RENAME_SYMBOL:
        /* Handled before wsap_modals_close() via WSAP_ACT_EDITOR_CONFIRM_RENAME. */
        return false;

    case WSAP_PROMPT_OPEN_FOLDER: {
        normalize_path_input(val, sizeof(val));
        if (!val[0]) return false;
        struct stat st;
        if (stat(val, &st) == 0 && S_ISREG(st.st_mode)) {
            return wsap_ide_open_file(ide, val, 0u, 0u) != NULL;
        }
        wsap_ide_open_folder(ide, val);
        file_cache_invalidate(ide);
        return true;
    }

    case WSAP_PROMPT_BRANCH_CREATE: {
        if (!ide->git || !val[0]) return false;
        if (wsap_git_create_branch(ide->git, val, true) == WSAP_GIT_OK) {
            file_cache_invalidate(ide);
            wsap_ide_refresh_git_for_active(ide);
            wsap_ide_update_statusbar(ide);
            wsap_panels_rebuild_left(ide);
            wsap_ide_show_toast(ide, "Created branch", NULL);
            return true;
        }
        const char *err = wsap_git_last_error(ide->git);
        wsap_ide_show_toast(ide, (err && err[0]) ? err : "Failed to create branch", NULL);
        return false;
    }

    case WSAP_PROMPT_WORKTREE_ADD: {
        if (!ide->git || !val[0]) return false;
        char name[256];
        char wt_path[1024];
        const char *space = strchr(val, ' ');
        if (space) {
            size_t nlen = (size_t)(space - val);
            if (nlen >= sizeof(name)) nlen = sizeof(name) - 1u;
            memcpy(name, val, nlen);
            name[nlen] = '\0';
            while (*space == ' ') space++;
            snprintf(wt_path, sizeof(wt_path), "%s", space);
        } else {
            snprintf(name, sizeof(name), "%.*s", (int)(sizeof(name) - 1u), val);
            const char *wd = wsap_git_workdir(ide->git);
            if (wd && wd[0]) {
                char clean[1024];
                snprintf(clean, sizeof(clean), "%s", wd);
                size_t clen = strlen(clean);
                while (clen > 1u && clean[clen - 1u] == '/') clean[--clen] = '\0';
                int wn = snprintf(wt_path, sizeof(wt_path), "%s-%s", clean, name);
                if (wn < 0 || (size_t)wn >= sizeof(wt_path)) {
                    wsap_ide_show_toast(ide, "Worktree path too long", NULL);
                    return false;
                }
            } else {
                snprintf(wt_path, sizeof(wt_path), "%s", name);
            }
        }
        if (wsap_git_add_worktree(ide->git, name, wt_path, NULL) == WSAP_GIT_OK) {
            wsap_ide_show_toast(ide, "Added worktree", NULL);
            return true;
        }
        const char *err = wsap_git_last_error(ide->git);
        wsap_ide_show_toast(ide, (err && err[0]) ? err : "Failed to add worktree", NULL);
        return false;
    }

    case WSAP_PROMPT_KEYBINDING_FILTER: {
        snprintf(ide->keymap_filter_query, sizeof(ide->keymap_filter_query),
                 "%.*s", (int)(sizeof(ide->keymap_filter_query) - 1u), val);
        rebuild_active_keymap_tab(ide);
        return true;
    }

    case WSAP_PROMPT_OPEN_FILE: {
        normalize_path_input(val, sizeof(val));
        if (!val[0]) return false;
        char full[1024];
        if (!resolve_path(ide, val, NULL, full, sizeof(full))) return false;
        struct stat st;
        if (stat(full, &st) == 0 && S_ISDIR(st.st_mode)) {
            wsap_ide_open_folder(ide, full);
            return true;
        }
        return wsap_ide_open_file(ide, full, 0u, 0u) != NULL;
    }

    case WSAP_PROMPT_PYTHON_VENV: {
        normalize_path_input(val, sizeof(val));
        if (!val[0]) {
            wsap_ide_set_python_venv(ide, NULL);
            return true;
        }
        char full[1024];
        if (!resolve_path(ide, val, NULL, full, sizeof(full))) return false;
        char *norm = wsap_python_normalize_venv(full);
        if (!norm) {
            wsap_ide_show_toast(ide, "Not a valid Python environment (expected pyvenv.cfg or conda-meta)", NULL);
            return false;
        }
        wsap_ide_set_python_venv(ide, norm);
        free(norm);
        return true;
    }

    case WSAP_PROMPT_INSTALL_ICON_PACK: {
        if (!val[0]) return false;
        wsap_ide_install_icon_pack(ide, val);
        return true;
    }

    case WSAP_PROMPT_NONE:
    default:
        return false;
    }
}

static bool confirm_debug_config(wsap_ide *ide, size_t idx)
{
    if (!ide->dap) return false;
    const wsap_dap_config *cfg = wsap_dap_config_get(ide->dap, idx);
    if (!cfg) return false;
    bool ok = wsap_dap_start(ide->dap,
                             cfg->adapter,
                             (const char *const *)cfg->adapter_args,
                             cfg->adapter_arg_count,
                             cfg->program,
                             (const char *const *)cfg->args,
                             cfg->arg_count,
                             cfg->cwd,
                             cfg->attach_pid);
    if (ok) {
        ide->settings.bottom_dock_open = true;
        ide->bottom_panel = WSAP_BOTTOM_DEBUG;
        if (ide->dock_bottom) wui_tk_widget_set_hidden(ide->dock_bottom, false);
        wsap_panels_rebuild_bottom(ide);
        wsap_ide_show_toast(ide, "Debug session started", NULL);
        return true;
    }
    wsap_ide_show_toast(ide, "Failed to start debug session", NULL);
    return false;
}

static bool confirm_task(wsap_ide *ide, size_t idx)
{
    if (idx >= ide->tasks.count) return false;
    const wsap_task *t = &ide->tasks.items[idx];
    char cmd[512];
    if (!wsap_tasks_build_cmdline(t, cmd, sizeof(cmd))) {
        wsap_ide_show_toast(ide, "Task command too long", NULL);
        return false;
    }
    wsap_tasks_set_last_index(&ide->tasks, idx);
    snprintf(ide->last_task_cmd, sizeof(ide->last_task_cmd), "%s", cmd);
    wsap_ide_open_terminal_tab(ide, cmd, t->label ? t->label : cmd);
    return true;
}

static void apply_settings_profile(wsap_ide *ide, const char *name)
{
    if (!ide) return;
    if (!name || !name[0]) {
        free(ide->settings.profile_name);
        ide->settings.profile_name = strdup("Default");
        wsap_ide_show_toast(ide, "Profile: Default", NULL);
        return;
    }
    for (size_t i = 0u; i < ide->settings.profile_count; i++) {
        const wsap_settings_profile *p = &ide->settings.profiles[i];
        if (!p->name || strcmp(p->name, name) != 0) continue;
        free(ide->settings.profile_name);
        ide->settings.profile_name = strdup(p->name);
        ide->settings.dark_mode = p->dark_mode;
        if (p->ui_font_size > 0.0f) ide->settings.ui_font_size = p->ui_font_size;
        if (p->buffer_font_size > 0.0f) ide->settings.buffer_font_size = p->buffer_font_size;
        ide->settings.vim_mode = p->vim_mode;
        ide->settings.soft_wrap = p->soft_wrap;
        ide->settings.line_numbers = p->line_numbers;
        if (p->theme_name && p->theme_name[0]) {
            wsap_ide_apply_theme(ide, p->theme_name);
        } else {
            wsap_ide_refresh_style(ide);
        }
        wsap_ide_sync_fonts(ide);
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev) {
            ev->soft_wrap = p->soft_wrap;
            ev->line_numbers = p->line_numbers;
            wui_tk_widget_invalidate_flags(&ev->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
        }
        char msg[128];
        snprintf(msg, sizeof(msg), "Profile: %s", p->name);
        wsap_ide_show_toast(ide, msg, NULL);
        return;
    }
}

static bool confirm_snippet_selection(wsap_ide *ide, wsap_modal_extra *ex)
{
    size_t visible = modal_visible_count(ide);
    if (visible == 0u || ide->picker_selected >= visible) return false;
    const wsap_picker_entry *sel = &ide->picker_items[ide->picker_selected];
    size_t idx = 0u;
    if (!sel->payload || !parse_size_arg(sel->payload, &idx) ||
        idx >= ex->snippet_items.count) {
        return false;
    }
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    if (!ev || !ev->doc || ev != ex->snippet_target_ev) {
        wsap_ide_show_toast(ide, "No active editor", NULL);
        return false;
    }
    if (ev->read_only) {
        wsap_ide_show_toast(ide, "Active editor is read-only", NULL);
        return false;
    }
    const wsap_snippet *sn = &ex->snippet_items.items[idx];
    const struct editor_text *txt = editor_document_text(ev->doc);
    const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
    uint64_t base = 0u;
    uint32_t line_idx = 0u;
    uint64_t col = 0u;
    if (pc) {
        base = wsap_cursor_start(*pc);
        editor_text_locate(txt, base, &line_idx, &col);
    }
    char line_buf[1024] = { 0 };
    struct editor_line li = { 0 };
    if (editor_text_line(txt, line_idx, &li) && li.length > 0u) {
        uint64_t want = li.length < sizeof(line_buf) - 1u
            ? li.length : sizeof(line_buf) - 1u;
        editor_text_copy(txt, li.start, want, line_buf);
        line_buf[want] = '\0';
    }
    char indent[33] = { 0 };
    size_t ind_len = 0u;
    while (ind_len < 32u && (line_buf[ind_len] == ' ' || line_buf[ind_len] == '\t')) {
        indent[ind_len] = line_buf[ind_len];
        ind_len++;
    }
    indent[ind_len] = '\0';

    char filename[256] = { 0 };
    char dirname[1024] = { 0 };
    const char *path = editor_document_path(ev->doc);
    if (path && path[0]) {
        const char *slash = strrchr(path, '/');
        snprintf(filename, sizeof(filename), "%s", slash ? slash + 1 : path);
        if (!slash) {
            snprintf(dirname, sizeof(dirname), ".");
        } else if (slash == path) {
            snprintf(dirname, sizeof(dirname), "/");
        } else {
            size_t n = (size_t)(slash - path);
            if (n >= sizeof(dirname)) n = sizeof(dirname) - 1u;
            memcpy(dirname, path, n);
            dirname[n] = '\0';
        }
    }
    char selected[1024] = { 0 };
    if (pc) {
        uint64_t s = wsap_cursor_start(*pc);
        uint64_t e = wsap_cursor_end(*pc);
        if (e > s) {
            uint64_t len = e - s;
            if (len >= sizeof(selected)) len = sizeof(selected) - 1u;
            editor_text_copy(txt, s, len, selected);
        }
    }
    wsap_snippet_context ctx = {
        .filename = filename,
        .filepath = (path && path[0]) ? path : "",
        .directory = dirname,
        .current_line = line_buf,
        .selected_text = selected,
        .line_number = line_idx + 1u,
        .column_index = (uint32_t)col,
    };
    wsap_snippet_expansion exp;
    char exp_err[128] = { 0 };
    if (!wsap_snippet_expand(sn->body, indent, &ctx, &exp,
                             exp_err, sizeof(exp_err))) {
        wsap_ide_show_toast(ide, exp_err[0] ? exp_err : "Snippet expansion failed", NULL);
        return false;
    }
    wsap_modals_close(ide);
    wsap_editor_view_insert_text(ev, exp.text ? exp.text : "", exp.length);
    if (exp.stop_count > 0u) {
        struct wsap_tabstop *stops = calloc(exp.stop_count, sizeof(*stops));
        if (stops) {
            for (size_t i = 0u; i < exp.stop_count; i++) {
                stops[i] = exp.stops[i];
                stops[i].start += base;
                stops[i].end += base;
            }
            if (wsap_snippets_start(&ev->snippets, stops, exp.stop_count,
                                    &ev->cursors)) {
                wsap_editor_view_scroll_to_caret(ev);
            }
            free(stops);
        }
    }
    wsap_snippet_expansion_free(&exp);
    wui_tk_widget_invalidate_flags(&ev->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    wsap_ide_update_statusbar(ide);
    return true;
}

bool wsap_modals_confirm(wsap_ide *ide, bool secondary)
{
    if (!ide || ide->modal_kind == WSAP_MODAL_NONE) return false;

    wsap_modal_extra *ex = modal_extra_get(ide);
    if (ex && ex->confirm_active) {
        confirm_resolve(ide, secondary ? WSAP_DIRTY_DISCARD : WSAP_DIRTY_SAVE);
        return true;
    }
    if (ex && ex->km_mode != WSAP_KM_MODE_NONE) {
        return km_form_submit(ide);
    }
    if (ex && ex->extensions_active) {
        wsap_modals_close(ide);
        return true;
    }
    if (ex && ex->char_palette_active) {
        size_t visible = modal_visible_count(ide);
        if (visible == 0u || ide->picker_selected >= visible) {
            return false;
        }
        const wsap_picker_entry *sel = &ide->picker_items[ide->picker_selected];
        const char *glyph_src = sel->payload ? sel->payload : "";
        char glyph[32];
        snprintf(glyph, sizeof(glyph), "%s", glyph_src);
        wsap_focus_part target_focus = ex->char_target_focus;
        wsap_editor_view *target_ev = ex->char_target_ev;
        wsap_terminal_view *target_tv = ex->char_target_tv;
        wsap_modals_close(ide);
        if (!glyph[0]) return false;
        size_t glen = strlen(glyph);
        if (target_focus == WSAP_FOCUS_TERMINAL && target_tv &&
            target_tv == wsap_ide_active_term_view(ide)) {
            wsap_terminal_view_send_text(target_tv, glyph, glen);
            ide->focus_part = WSAP_FOCUS_TERMINAL;
            wui_tk_widget_focus(&target_tv->widget);
            return true;
        }
        if (target_ev && target_ev == wsap_ide_active_editor(ide)) {
            wsap_editor_view_insert_text(target_ev, glyph, glen);
            return true;
        }
        wsap_terminal_view *fallback_tv = (target_focus == WSAP_FOCUS_TERMINAL)
            ? wsap_ide_active_term_view(ide)
            : NULL;
        if (fallback_tv) {
            wsap_terminal_view_send_text(fallback_tv, glyph, glen);
            ide->focus_part = WSAP_FOCUS_TERMINAL;
            wui_tk_widget_focus(&fallback_tv->widget);
            return true;
        }
        wsap_editor_view *fallback_ev = wsap_ide_active_editor(ide);
        if (fallback_ev) {
            wsap_editor_view_insert_text(fallback_ev, glyph, glen);
            return true;
        }
        return false;
    }
    if (ex && ex->snippet_picker_active) {
        return confirm_snippet_selection(ide, ex);
    }
    if (ex && ex->text_prompt_active) {
        char val[sizeof(ide->modal_query)];
        if (ide->modal_input) {
            const char *cur = wui_tk_input_text(ide->modal_input);
            snprintf(val, sizeof(val), "%s", cur ? cur : "");
        } else {
            snprintf(val, sizeof(val), "%s", ide->modal_query);
        }
        wsap_prompt_text_cb cb = ex->text_prompt_cb;
        void *ud = ex->text_prompt_ud;
        modal_extra_reset_state(ex);
        wsap_modals_close(ide);
        if (cb) cb(val, ud);
        return true;
    }

    if (ide->modal_kind == WSAP_MODAL_WEB_THEMES) {
        return confirm_web_theme(ide);
    }
    if (ide->modal_kind == WSAP_MODAL_GO_TO_LINE) {
        return confirm_go_to_line(ide);
    }
    if (ide->modal_kind == WSAP_MODAL_KEYSTROKE) {
        char rec[sizeof(ide->keystroke_rec)];
        snprintf(rec, sizeof(rec), "%s", ide->keystroke_rec);
        wsap_modals_close(ide);
        if (!rec[0]) return false;
        if (ide->keymap_keystroke_search) {
            snprintf(ide->keymap_filter_query, sizeof(ide->keymap_filter_query), "%s", rec);
        }
        char msg[192];
        snprintf(msg, sizeof(msg), "Recorded: %s", rec);
        wsap_ide_show_toast(ide, msg, NULL);
        return true;
    }
    if (ide->modal_kind == WSAP_MODAL_PROMPT) {
        return confirm_prompt(ide);
    }
    if (ide->modal_kind == WSAP_MODAL_NEW_PROCESS) {
        if (ide->new_process_tab == 0) {
            char cmd[sizeof(ide->modal_query)];
            snprintf(cmd, sizeof(cmd), "%s", ide->modal_query);
            wsap_modals_close(ide);
            if (!cmd[0]) return false;
            snprintf(ide->last_task_cmd, sizeof(ide->last_task_cmd), "%s", cmd);
            return wsap_ide_open_terminal_tab(ide, cmd, cmd) != NULL;
        }
        if (ide->new_process_tab == 1) {
            int64_t pid = 0;
            bool ok = parse_int64_arg(ide->modal_query, &pid) && pid > 0;
            wsap_modals_close(ide);
            if (!ok || !ide->dap) {
                wsap_ide_show_toast(ide, "Invalid PID", NULL);
                return false;
            }
            if (wsap_dap_start(ide->dap, "gdb", NULL, 0u, NULL, NULL, 0u, NULL, (int)pid)) {
                ide->settings.bottom_dock_open = true;
                ide->bottom_panel = WSAP_BOTTOM_DEBUG;
                if (ide->dock_bottom) wui_tk_widget_set_hidden(ide->dock_bottom, false);
                wsap_panels_rebuild_bottom(ide);
                wsap_ide_show_toast(ide, "Attached debugger", NULL);
                return true;
            }
            wsap_ide_show_toast(ide, "Attach failed", NULL);
            return false;
        }
    }

    size_t visible = modal_visible_count(ide);
    if (visible == 0u || ide->picker_selected >= visible) {
        return false;
    }
    const wsap_picker_entry *sel = &ide->picker_items[ide->picker_selected];
    wsap_modal_kind kind = ide->modal_kind;
    if ((kind == WSAP_MODAL_THEMES || kind == WSAP_MODAL_COMMAND_PALETTE) &&
        !strcmp(sel->payload, THEME_SEARCH_COMMAND)) {
#ifdef WSAP_HAS_LIBARCHIVE
        char query[sizeof(ide->modal_query)] = { 0 };
        if (kind == WSAP_MODAL_THEMES && ide->modal_query[0] &&
            !is_subseq_ci(ide->modal_query, THEME_SEARCH_LABEL)) {
            snprintf(query, sizeof(query), "%s", ide->modal_query);
        }
        wsap_modals_open(ide, WSAP_MODAL_WEB_THEMES);
        if (query[0]) {
            snprintf(ide->modal_query, sizeof(ide->modal_query), "%s", query);
            if (ide->modal_input) wui_tk_input_set_text(ide->modal_input, query);
            return confirm_web_theme(ide);
        }
#else
        wsap_modals_close(ide);
        wsap_ide_show_toast(ide, "Theme downloads require a build with libarchive", NULL);
#endif
        return true;
    }
    int np_tab = ide->new_process_tab;
    char lsp_args[sizeof(ide->lsp_args_query)] = { 0 };
    if (kind == WSAP_MODAL_LSP_COMMANDS) {
        wsap_modal_extra *lex = modal_extra_get(ide);
        const char *args = (lex && lex->lsp_args_input)
            ? wui_tk_input_text(lex->lsp_args_input)
            : ide->lsp_args_query;
        snprintf(lsp_args, sizeof(lsp_args), "%s", args ? args : "");
    }
    uint32_t symbol_line = sel->line, symbol_col = sel->col;
    char *payload = sel->payload ? strdup(sel->payload) : strdup("");
    if (!payload) return false;

    /* Close before dispatching so a chosen action can open a fresh modal safely. */
    wsap_modals_close(ide);

    bool ok = false;
    switch (kind) {
    case WSAP_MODAL_COMMAND_PALETTE: {
        if (strcmp(payload, "__snippets__") == 0) {
            wsap_modals_open_snippets(ide);
            free(payload);
            return true;
        }
        wsap_action_id id = wsap_action_find(payload);
        wsap_modal_extra *cmd_ex = (id == WSAP_ACT_TERMINAL_SHOW_CHARACTER_PALETTE)
            ? modal_extra_ensure(ide)
            : NULL;
        /* Preserve terminal intent after closing Command Palette resets focus to the editor tab. */
        if (cmd_ex) {
            cmd_ex->force_char_target_term = true;
        }
        ok = (id != WSAP_ACT_NONE) && wsap_dispatch_action(ide, id, NULL);
        if (cmd_ex) {
            cmd_ex->force_char_target_term = false;
        }
        break;
    }

    case WSAP_MODAL_FILE_FINDER:
        ok = wsap_ide_open_file(ide, payload, 0u, 0u) != NULL;
        break;

    case WSAP_MODAL_PROJECT_SYMBOLS:
        ok = *payload ? wsap_ide_open_file(ide, payload, symbol_line, symbol_col) != NULL
                      : jump_editor_to_line_col(wsap_ide_active_editor(ide), symbol_line, symbol_col);
        break;

    case WSAP_MODAL_OUTLINE:
    case WSAP_MODAL_REFERENCES: {
        char path[1024];
        uint32_t line = 0u;
        uint32_t col = 0u;
        if (parse_location_payload(payload, path, sizeof(path), &line, &col)) {
            if (path[0]) {
                ok = wsap_ide_open_file(ide, path, line, col) != NULL;
            } else {
                ok = jump_editor_to_line_col(wsap_ide_active_editor(ide), line, col);
            }
        }
        break;
    }

    case WSAP_MODAL_TAB_SWITCHER: {
        size_t idx = 0u;
        if (parse_size_arg(payload, &idx) && ide->active_pane && idx < ide->active_pane->tab_count) {
            wsap_ide_activate_tab(ide, ide->active_pane, idx);
            ok = true;
        }
        break;
    }

    case WSAP_MODAL_RECENT_PROJECTS:
    case WSAP_MODAL_WORKTREES:
        wsap_ide_open_folder(ide, payload);
        file_cache_invalidate(ide);
        ok = true;
        break;

    case WSAP_MODAL_BRANCHES: {
        if (ide->git && payload[0]) {
            if (wsap_git_checkout_branch(ide->git, payload) == WSAP_GIT_OK) {
                file_cache_invalidate(ide);
                wsap_ide_refresh_git_for_active(ide);
                wsap_ide_update_statusbar(ide);
                wsap_panels_rebuild_left(ide);
                char msg[192];
                snprintf(msg, sizeof(msg), "Switched to %s", payload);
                wsap_ide_show_toast(ide, msg, NULL);
                ok = true;
            } else {
                const char *err = wsap_git_last_error(ide->git);
                wsap_ide_show_toast(ide, (err && err[0]) ? err : "Checkout failed", NULL);
            }
        }
        break;
    }

    case WSAP_MODAL_STASHES: {
        size_t idx = 0u;
        if (ide->git && parse_size_arg(payload, &idx)) {
            wsap_git_err err = secondary
                ? wsap_git_stash_pop(ide->git, idx)
                : wsap_git_stash_apply(ide->git, idx);
            if (err == WSAP_GIT_OK) {
                file_cache_invalidate(ide);
                wsap_ide_refresh_git_for_active(ide);
                wsap_panels_rebuild_left(ide);
                wsap_ide_show_toast(ide, secondary ? "Popped stash" : "Applied stash", NULL);
                ok = true;
            } else {
                const char *msg = wsap_git_last_error(ide->git);
                wsap_ide_show_toast(ide, (msg && msg[0]) ? msg : "Stash operation failed", NULL);
            }
        }
        break;
    }

    case WSAP_MODAL_UI_FONT:
    case WSAP_MODAL_BUFFER_FONT:
    case WSAP_MODAL_TERMINAL_FONT: {
        char **family = font_setting(&ide->settings, kind);
        free(*family);
        *family = payload;
        payload = NULL;
        if (kind != WSAP_MODAL_TERMINAL_FONT) wsap_ide_refresh_style(ide);
        wsap_ide_sync_fonts(ide);
        wsap_panels_refresh_settings(ide);
        ok = true;
        break;
    }

    case WSAP_MODAL_THEMES:
        select_theme(ide, payload, false);
        ok = true;
        break;

    case WSAP_MODAL_LANGUAGES: {
        size_t lv = 0u;
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && parse_size_arg(payload, &lv) && lv < (size_t)WSAP_LANG_COUNT) {
            wsap_editor_view_set_lang(ev, (enum wsap_lang)lv);
            wsap_ide_update_statusbar(ide);
            char msg[96];
            snprintf(msg, sizeof(msg), "Language: %s", wsap_lang_name((enum wsap_lang)lv));
            wsap_ide_show_toast(ide, msg, NULL);
            ok = true;
        }
        break;
    }

    case WSAP_MODAL_PYTHON_VENVS: {
        if (strcmp(payload, "__auto__") == 0) {
            wsap_ide_set_python_venv(ide, NULL);
            ok = true;
        } else if (strcmp(payload, "__custom__") == 0) {
            wsap_modals_open_prompt(ide, WSAP_PROMPT_PYTHON_VENV,
                                    "Python Venv or Interpreter Path",
                                    ide->settings.python_venv ? ide->settings.python_venv : "");
            return true;
        } else if (payload[0]) {
            wsap_ide_set_python_venv(ide, payload);
            ok = true;
        }
        break;
    }

    case WSAP_MODAL_ICON_PACKS: {
        if (strcmp(payload, "__builtin__") == 0) {
            wsap_ide_set_icon_pack(ide, NULL);
            ok = true;
        } else if (strcmp(payload, "__custom__") == 0) {
            wsap_modals_open_prompt(ide, WSAP_PROMPT_INSTALL_ICON_PACK,
                                    "Install Icon Pack (VS Code / GitHub / Path)", "");
            return true;
        } else if (strncmp(payload, "__install__:", 12) == 0) {
            wsap_ide_install_icon_pack(ide, payload + 12);
            ok = true;
        } else if (payload[0]) {
            wsap_ide_set_icon_pack(ide, payload);
            ok = true;
        }
        break;
    }

    case WSAP_MODAL_ENCODINGS: {
        size_t ev_idx = 0u;
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && parse_size_arg(payload, &ev_idx)) {
            size_t ne = sizeof(WSAP_ENCODING_ITEMS) / sizeof(WSAP_ENCODING_ITEMS[0]);
            for (size_t i = 0u; i < ne; i++) {
                if ((size_t)WSAP_ENCODING_ITEMS[i].encoding == ev_idx) {
                    struct editor_encoding_info info = {
                        .encoding = WSAP_ENCODING_ITEMS[i].encoding,
                        .bom = WSAP_ENCODING_ITEMS[i].bom,
                    };
                    editor_document_set_encoding(ev->doc, info);
                    wsap_ide_update_statusbar(ide);
                    char msg[96];
                    snprintf(msg, sizeof(msg), "Encoding: %s", WSAP_ENCODING_ITEMS[i].label);
                    wsap_ide_show_toast(ide, msg, NULL);
                    ok = true;
                    break;
                }
            }
        }
        break;
    }

    case WSAP_MODAL_PROFILES:
        apply_settings_profile(ide, payload);
        ok = true;
        break;

    case WSAP_MODAL_TASKS: {
        size_t idx = 0u;
        if (parse_size_arg(payload, &idx)) {
            ok = confirm_task(ide, idx);
        }
        break;
    }

    case WSAP_MODAL_LSP_COMMANDS: {
        if (strcmp(payload, "restart_lsp") == 0) {
            wsap_ide_restart_lsp(ide);
            wsap_ide_show_toast(ide, ide->lsp ? "LSP restarted" : "No LSP server found", NULL);
            ok = true;
        } else if (strcmp(payload, "project_symbols::Toggle") == 0 && lsp_args[0]) {
            wsap_modals_open(ide, WSAP_MODAL_PROJECT_SYMBOLS);
            snprintf(ide->modal_query, sizeof(ide->modal_query), "%s", lsp_args);
            if (ide->modal_input) wui_tk_input_set_text(ide->modal_input, lsp_args);
            dispatch_project_symbol_query(ide);
            wsap_modals_refresh(ide);
            ok = true;
        } else {
            wsap_action_id id = wsap_action_find(payload);
            char arg_json[2048];
            const char *action_arg = NULL;
            if (id == WSAP_ACT_EDITOR_RENAME && lsp_args[0] &&
                lsp_json_encode_string(lsp_args, arg_json, sizeof(arg_json))) {
                action_arg = arg_json;
            }
            ok = (id != WSAP_ACT_NONE) && wsap_dispatch_action(ide, id, action_arg);
        }
        break;
    }

    case WSAP_MODAL_DEBUG_SESSIONS: {
        size_t idx = 0u;
        if (parse_size_arg(payload, &idx)) {
            ok = confirm_debug_config(ide, idx);
        }
        break;
    }

    case WSAP_MODAL_DEBUG_THREADS: {
        int64_t tid = 0;
        if (ide->dap && parse_int64_arg(payload, &tid)) {
            ok = wsap_dap_request_stack(ide->dap, tid);
            ide->settings.bottom_dock_open = true;
            ide->bottom_panel = WSAP_BOTTOM_DEBUG;
            if (ide->dock_bottom) wui_tk_widget_set_hidden(ide->dock_bottom, false);
            wsap_panels_rebuild_bottom(ide);
        }
        break;
    }

    case WSAP_MODAL_DIAGNOSTICS: {
        size_t off = 0u;
        wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if (ev && ev->doc && parse_size_arg(payload, &off)) {
            uint64_t len = editor_text_length(editor_document_text(ev->doc));
            if (off > len) off = (size_t)len;
            wsap_cursors_set(&ev->cursors, (uint64_t)off, (uint64_t)off);
            wsap_editor_view_scroll_to_caret(ev);
            wui_tk_widget_invalidate_flags(&ev->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            wsap_ide_update_statusbar(ide);
            ok = true;
        }
        break;
    }

    case WSAP_MODAL_NEW_PROCESS: {
        size_t idx = 0u;
        if (parse_size_arg(payload, &idx)) {
            if (np_tab == 2) ok = confirm_debug_config(ide, idx);
            else if (np_tab == 3) ok = confirm_task(ide, idx);
        }
        break;
    }

    default:
        break;
    }

    free(payload);
    return ok;
}

void wsap_modals_remove_selected(wsap_ide *ide)
{
    if (!ide) return;
    size_t visible = modal_visible_count(ide);
    if (visible == 0u || ide->picker_selected >= visible) return;
    size_t saved_sel = ide->picker_selected;
    const wsap_picker_entry *sel = &ide->picker_items[saved_sel];

    if (ide->modal_kind == WSAP_MODAL_RECENT_PROJECTS) {
        if (!sel->payload || !sel->payload[0]) return;
        wsap_settings_remove_recent_project(&ide->settings, sel->payload);
        populate_picker(ide, WSAP_MODAL_RECENT_PROJECTS);
        if (saved_sel >= ide->picker_count && ide->picker_count > 0u) {
            ide->picker_selected = ide->picker_count - 1u;
        } else {
            ide->picker_selected = saved_sel;
        }
        wsap_modals_refresh(ide);
        return;
    }

    if (ide->modal_kind == WSAP_MODAL_TAB_SWITCHER) {
        size_t tab_idx = 0u;
        if (!ide->active_pane || !parse_size_arg(sel->payload, &tab_idx)) return;
        wsap_ide_close_tab(ide, ide->active_pane, tab_idx, false);
        populate_picker(ide, WSAP_MODAL_TAB_SWITCHER);
        if (saved_sel >= ide->picker_count && ide->picker_count > 0u) {
            ide->picker_selected = ide->picker_count - 1u;
        } else {
            ide->picker_selected = saved_sel;
        }
        wsap_modals_refresh(ide);
    }
}

static size_t hl_utf8_char_len(const char *s, size_t pos, size_t len)
{
    if (pos >= len) return 0u;
    unsigned char c = (unsigned char)s[pos];
    size_t step = 1u;
    if (c < 0x80u) step = 1u;
    else if ((c & 0xE0u) == 0xC0u) step = 2u;
    else if ((c & 0xF0u) == 0xE0u) step = 3u;
    else if ((c & 0xF8u) == 0xF0u) step = 4u;
    while (step > 1u && pos + step > len) step--;
    for (size_t k = 1u; k < step; k++) {
        if (((unsigned char)s[pos + k] & 0xC0u) != 0x80u) {
            return k;
        }
    }
    return step;
}

static bool hl_pos_matches(const uint32_t *match_pos, size_t match_count,
                           size_t start, size_t end, size_t *mi)
{
    while (*mi < match_count && match_pos[*mi] < start) {
        (*mi)++;
    }
    return *mi < match_count && match_pos[*mi] >= start && match_pos[*mi] < end;
}

static bool hl_next_run(const char *text, size_t len,
                        const uint32_t *match_pos, size_t match_count,
                        size_t *pos, size_t *mi,
                        size_t *out_start, size_t *out_end, bool *out_matched)
{
    if (*pos >= len) return false;
    size_t start = *pos;
    size_t c_len = hl_utf8_char_len(text, *pos, len);
    bool matched = hl_pos_matches(match_pos, match_count, *pos, *pos + c_len, mi);
    *pos += c_len;
    while (*pos < len) {
        size_t next_len = hl_utf8_char_len(text, *pos, len);
        bool next_matched = hl_pos_matches(match_pos, match_count, *pos, *pos + next_len, mi);
        if (next_matched != matched) break;
        *pos += next_len;
    }
    *out_start = start;
    *out_end = *pos;
    *out_matched = matched;
    return true;
}

static float picker_font_size(const wsap_ide *ide)
{
    if (ide && ide->settings.ui_font_size >= 8.0f && ide->settings.ui_font_size <= 36.0f) {
        return ide->settings.ui_font_size;
    }
    return 13.0f;
}

static float font_sample_size(const wsap_ide *ide)
{
    if (ide->modal_kind == WSAP_MODAL_BUFFER_FONT) return ide->settings.buffer_font_size;
    if (ide->modal_kind == WSAP_MODAL_TERMINAL_FONT) return ide->settings.terminal_font_size;
    return picker_font_size(ide);
}

static float picker_row_height(const wsap_ide *ide)
{
    if (ide && ide->modal_kind == WSAP_MODAL_PROJECT_SYMBOLS) return wsap_symbol_row_height(ide);
    float fs = picker_font_size(ide);
    bool fonts = ide && is_font_picker(ide->modal_kind);
    if (fonts) fs = fmaxf(fs, font_sample_size(ide));
    return fmaxf(ceilf(fs * 1.35f) + 6.0f, fonts ? 32.0f : 26.0f);
}

static float picker_preferred_height(const wsap_ide *ide)
{
    /* The symbol overlay sets its own height. Let its results shrink to
     * keep the search input and Preview button visible in short windows. */
    if (ide && ide->modal_kind == WSAP_MODAL_PROJECT_SYMBOLS) return 0.0f;
    float row_h = picker_row_height(ide);
    size_t visible = modal_visible_count(ide);
    float h = (visible > 0u) ? ((float)visible * row_h) : row_h;
    float max_h = row_h * (is_font_picker(ide->modal_kind) ? 10.0f : 14.0f);
    return h > max_h ? max_h : h;
}

static void picker_list_clamp_scroll_h(wsap_picker_list *pl, float vp_h)
{
    if (!pl || !pl->ide) return;
    size_t visible = modal_visible_count(pl->ide);
    float row_h = picker_row_height(pl->ide);
    float content_h = (float)visible * row_h;
    float max_scroll = (content_h > vp_h && vp_h > 0.0f) ? (content_h - vp_h) : 0.0f;
    if (pl->scroll_y < 0.0f) pl->scroll_y = 0.0f;
    if (pl->scroll_y > max_scroll) pl->scroll_y = max_scroll;
}

static void picker_list_scroll_to_selected_h(wsap_picker_list *pl, float vp_h)
{
    if (!pl || !pl->ide) return;
    size_t visible = modal_visible_count(pl->ide);
    if (visible == 0u) {
        pl->scroll_y = 0.0f;
        return;
    }
    float row_h = picker_row_height(pl->ide);
    if (vp_h <= 0.0f) {
        vp_h = picker_preferred_height(pl->ide);
    }
    float sel_top = (float)pl->ide->picker_selected * row_h;
    float sel_bot = sel_top + row_h;
    if (sel_top < pl->scroll_y) {
        pl->scroll_y = sel_top;
    } else if (sel_bot > pl->scroll_y + vp_h) {
        pl->scroll_y = sel_bot - vp_h;
    }
    picker_list_clamp_scroll_h(pl, vp_h);
}

static void picker_list_scroll_to_selected(wsap_picker_list *pl)
{
    if (!pl) return;
    float vp_h = wui_tk_custom_bounds(&pl->widget).height;
    picker_list_scroll_to_selected_h(pl, vp_h);
    if (vp_h > 0.0f) {
        pl->ensure_selected_visible = false;
    }
}

static ptrdiff_t picker_list_row_at(const wsap_picker_list *pl, wui_tk_vec2f pos)
{
    if (!pl || !pl->ide || pl->ide->modal_kind == WSAP_MODAL_NONE) return -1;
    wui_tk_rect2f bounds = wui_tk_custom_bounds(&pl->widget);
    if (pos.x < 0.0f || pos.x >= bounds.width || pos.y < 0.0f || pos.y >= bounds.height) {
        return -1;
    }
    size_t visible = modal_visible_count(pl->ide);
    if (visible == 0u) return -1;
    float row_h = picker_row_height(pl->ide);
    float content_h = (float)visible * row_h;
    float max_scroll = (content_h > bounds.height && bounds.height > 0.0f)
        ? (content_h - bounds.height) : 0.0f;
    float sy = pl->scroll_y;
    if (sy < 0.0f) sy = 0.0f;
    if (sy > max_scroll) sy = max_scroll;

    float doc_y = pos.y + sy;
    if (doc_y < 0.0f) return -1;
    size_t idx = (size_t)floorf(doc_y / row_h);
    float next_ry = (float)(idx + 1u) * row_h - sy;
    if (wui_tk_widget_px(&pl->widget, pos.y) >= wui_tk_widget_px(&pl->widget, next_ry)) {
        idx++;
    }
    return idx < visible ? (ptrdiff_t)idx : -1;
}

static const wsap_picker_hl_slot *picker_list_get_hl(wsap_picker_list *pl,
                                                     const char *label,
                                                     const char *query,
                                                     uint64_t query_gen)
{
    if (!pl || !label || !label[0] || !query || !query[0]) return NULL;
    size_t h = (size_t)(((uintptr_t)label >> 4) ^ ((uintptr_t)label >> 12));
    size_t set = (h & 31u) * 2u; /* 32 sets x 2 ways = 64 slots */
    for (size_t w = 0u; w < 2u; w++) {
        wsap_picker_hl_slot *s = &pl->hl_cache[set + w];
        if (s->valid && s->label_ptr == label && s->query_gen == query_gen) {
            return s;
        }
    }
    size_t victim = set;
    if (pl->hl_cache[set].valid && pl->hl_cache[set].query_gen == query_gen) {
        victim = set + 1u;
        if (pl->hl_cache[victim].valid && pl->hl_cache[victim].query_gen == query_gen) {
            victim = set + (pl->hl_replace_toggle++ & 1u);
        }
    }
    wsap_picker_hl_slot *dst = &pl->hl_cache[victim];
    size_t pos_count = 0u;
    int score = is_subseq_ci(query, label)
        ? wsap_fuzzy_score(query, label, dst->match_pos, 64u, &pos_count)
        : -1;
    dst->label_ptr = label;
    dst->query_gen = query_gen;
    dst->match_count = (score >= 0 && pos_count > 0u)
        ? (uint8_t)(pos_count > 64u ? 64u : pos_count)
        : 0u;
    dst->valid = true;
    return dst;
}

static bool picker_resolve_file_icon(const wsap_ide *ide,
                                     const char *name_or_path,
                                     uint32_t icon_px,
                                     wui_tk_image_ref *out_ref)
{
    if (!ide || !ide->icon_cache || !out_ref) return false;
    const wsap_theme *th = ide->theme ? ide->theme : wsap_theme_at(0);
    if (ide->icon_pack && name_or_path && name_or_path[0]) {
        const char *svg = wsap_icon_pack_resolve_file(ide->icon_pack, name_or_path);
        if (svg && wsap_icon_cache_get_path(ide->icon_cache, svg, th->fg_muted,
                                            icon_px, out_ref)) {
            return true;
        }
    }
    wsap_icon_id icon_id = WSAP_ICON_FILE;
    wui_tk_color icon_col = th->fg_muted;
    wsap_icon_for_file(th, name_or_path, &icon_id, &icon_col);
    return wsap_icon_cache_get(ide->icon_cache, icon_id, icon_col, icon_px, out_ref);
}

static bool picker_resolve_row_icon(const wsap_ide *ide,
                                    const wsap_picker_entry *e,
                                    uint32_t icon_px,
                                    wui_tk_image_ref *out_ref)
{
    if (!ide || !ide->icon_cache || !e || !out_ref) return false;
    const wsap_theme *th = ide->theme ? ide->theme : wsap_theme_at(0);
    if (ide->modal_kind == WSAP_MODAL_FILE_FINDER) {
        const char *ipath = (e->payload && e->payload[0]) ? e->payload : e->label;
        return picker_resolve_file_icon(ide, ipath, icon_px, out_ref);
    }
    if (ide->modal_kind == WSAP_MODAL_REFERENCES) {
        char ref_path[PATH_MAX];
        uint32_t ref_ln = 0u;
        uint32_t ref_col = 0u;
        if (parse_location_payload(e->payload, ref_path, sizeof(ref_path), &ref_ln, &ref_col)) {
            return picker_resolve_file_icon(ide, ref_path, icon_px, out_ref);
        }
        return false;
    }
    if (ide->modal_kind == WSAP_MODAL_TAB_SWITCHER &&
        ide->active_pane && e->index >= 0 &&
        (size_t)e->index < ide->active_pane->tab_count) {
        const wsap_tab *t = ide->active_pane->tabs[e->index];
        if (!t) return false;
        if (t->kind == WSAP_ITEM_TERMINAL) {
            return wsap_icon_cache_get(ide->icon_cache, WSAP_ICON_FILE_TERMINAL,
                                       th->git_added, icon_px, out_ref);
        }
        if (t->kind == WSAP_ITEM_SETTINGS || t->kind == WSAP_ITEM_KEYMAP) {
            return wsap_icon_cache_get(ide->icon_cache, WSAP_ICON_FILE_CONFIG,
                                       th->fg_muted, icon_px, out_ref);
        }
        if (t->kind == WSAP_ITEM_DIAGNOSTICS) {
            return wsap_icon_cache_get(ide->icon_cache, WSAP_ICON_DIAGNOSTICS,
                                       th->warning, icon_px, out_ref);
        }
        if (t->kind == WSAP_ITEM_GIT_GRAPH) {
            return wsap_icon_cache_get(ide->icon_cache, WSAP_ICON_FILE_GIT,
                                       th->tok[5], icon_px, out_ref);
        }
        return picker_resolve_file_icon(ide, t->path ? t->path : t->title, icon_px, out_ref);
    }
    return false;
}

static wui_tk_vec2f picker_list_measure(const wui_tk_widget *widget,
                                        wui_tk_constraintsf limits)
{
    const wsap_picker_list *pl = WUI_TK_CONTAINER_OF(widget, const wsap_picker_list, widget);
    const wsap_ide *ide = pl->ide;
    /* The symbol list and preview split the available width equally. */
    float pref_w = ide->modal_kind == WSAP_MODAL_PROJECT_SYMBOLS ? 0.0f : 680.0f;
    if (isfinite(limits.max.x) && limits.max.x < pref_w) {
        pref_w = limits.max.x;
    }
    if (pref_w < limits.min.x) pref_w = limits.min.x;

    float pref_h = picker_preferred_height(ide);
    ((wsap_picker_list *)pl)->last_measured_h = pref_h;
    if (isfinite(limits.max.y) && limits.max.y < pref_h) {
        pref_h = limits.max.y;
    }
    if (pref_h < limits.min.y) pref_h = limits.min.y;
    return wui_tk_vec2f_make(pref_w, pref_h);
}

static void picker_list_layout(wui_tk_widget *widget, wui_tk_rect2f bounds)
{
    wsap_picker_list *pl = WUI_TK_CONTAINER_OF(widget, wsap_picker_list, widget);
    if (pl->ensure_selected_visible && bounds.height > 0.0f) {
        picker_list_scroll_to_selected_h(pl, bounds.height);
        pl->ensure_selected_visible = false;
    } else {
        picker_list_clamp_scroll_h(pl, bounds.height);
    }
}

static void picker_list_paint(const wui_tk_widget *widget, wui_tk_canvas *canvas)
{
    const wsap_picker_list *pl = WUI_TK_CONTAINER_OF(widget, const wsap_picker_list, widget);
    const wsap_ide *ide = pl->ide;
    if (!ide) return;
    wui_tk_rect2f bounds = canvas->bounds;
    if (bounds.width <= 0.0f || bounds.height <= 0.0f) return;
    float opacity = wui_tk_css_effective_opacity(&widget->style);
    if (opacity <= 0.0f) return;

    if (!wui_tk_canvas_push_clip(canvas, bounds)) return;
    if (ide->modal_kind == WSAP_MODAL_NONE) {
        wui_tk_canvas_pop_clip(canvas);
        return;
    }

    const wsap_theme *th = ide->theme ? ide->theme : wsap_theme_at(0);
    float font_size = picker_font_size(ide);
    float row_h = picker_row_height(ide);
    size_t visible = modal_visible_count(ide);

    if (visible == 0u) {
        const char *msg = "No matching items";
        if (ide->modal_kind == WSAP_MODAL_PROJECT_SYMBOLS)
            msg = ide->sym_scanning ? "Searching project symbols..." : "No matching symbols";
        if (ide->modal_kind == WSAP_MODAL_WEB_THEMES && !modal_uses_fuzzy_filter(ide)) {
            msg = wsap_modals_theme_pending(ide) ? "Press Escape to cancel"
                                               : "Enter a theme name and press Enter to search";
        }
        wui_tk_text_spec empty_spec = {
            .family = ide->settings.ui_font_family,
            .role = WUI_TK_FONT_REGULAR,
            .weight = 400u,
            .size = font_size,
        };
        wui_tk_rect2f er = { 12.0f, 3.0f, fmaxf(0.0f, bounds.width - 24.0f), row_h - 6.0f };
        wui_tk_canvas_text(canvas, er, wui_tk_str_from(msg, strlen(msg)),
                           wui_tk_color_opacity(th->fg_muted, opacity), empty_spec);
        wui_tk_canvas_pop_clip(canvas);
        return;
    }

    float content_h = (float)visible * row_h;
    float max_scroll = content_h > bounds.height ? (content_h - bounds.height) : 0.0f;
    float sy = pl->scroll_y;
    if (sy < 0.0f) sy = 0.0f;
    if (sy > max_scroll) sy = max_scroll;

    size_t first_row = (size_t)floorf(sy / row_h);
    if (first_row > visible) first_row = visible;
    size_t vis_rows = (size_t)ceilf(bounds.height / row_h) + 1u;
    size_t end_row = first_row + vis_rows;
    if (end_row > visible) end_row = visible;

    bool scrollable = content_h > bounds.height + 0.5f;
    float right_pad = scrollable ? 18.0f : 10.0f;
    float right_edge = bounds.width - right_pad;

    bool has_icons = ide->icon_cache != NULL &&
                     (ide->modal_kind == WSAP_MODAL_FILE_FINDER ||
                      ide->modal_kind == WSAP_MODAL_TAB_SWITCHER ||
                      ide->modal_kind == WSAP_MODAL_REFERENCES);
    float scale = wui_tk_widget_scale(widget);
    uint32_t icon_px = (uint32_t)wui_tk_max_i32(1, wui_tk_min_i32(wui_tk_snap_px(scale, 16.0f), 4096));
    uint8_t img_alpha = (uint8_t)round_px(opacity * 255.0f);

    const wsap_modal_extra *ex = modal_extra_get(ide);
    uint64_t query_gen = ex ? ex->query_gen : 0u;
    bool do_hl = modal_uses_fuzzy_filter(ide) && ide->modal_query[0] != '\0';

    wui_tk_text_spec reg_spec = {
        .family = ide->settings.ui_font_family,
        .role = WUI_TK_FONT_REGULAR,
        .weight = 400u,
        .size = font_size,
    };
    wui_tk_text_spec bold_spec = {
        .family = ide->settings.ui_font_family,
        .role = WUI_TK_FONT_BOLD,
        .weight = 700u,
        .size = font_size,
    };
    wui_tk_color col_fg = wui_tk_color_opacity(th->fg, opacity);
    wui_tk_color col_muted = wui_tk_color_opacity(th->fg_muted, opacity);
    wui_tk_color col_accent = wui_tk_color_opacity(th->accent, opacity);
    wui_tk_color col_active = wui_tk_color_opacity(th->active, opacity);
    wui_tk_color col_hover = wui_tk_color_opacity(th->hover, opacity);

    for (size_t i = first_row; i < end_row; i++) {
        const wsap_picker_entry *e = &ide->picker_items[i];
        float ry = (float)i * row_h - sy;
        bool is_sel = (i == ide->picker_selected);
        bool is_hov = (!is_sel && pl->hovered >= 0 && (size_t)pl->hovered == i);
        if (ide->modal_kind == WSAP_MODAL_PROJECT_SYMBOLS) {
            const wsap_picker_hl_slot *hl = do_hl
                ? picker_list_get_hl((wsap_picker_list *)pl, e->label, ide->modal_query, query_gen)
                : NULL;
            wsap_symbol_row_paint(ide, widget, canvas, (wui_tk_rect2f){0, ry, bounds.width, row_h},
                                  i, is_hov, hl ? hl->match_pos : NULL, hl ? hl->match_count : 0);
            continue;
        }

        if (is_sel) {
            wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ 0.0f, ry, bounds.width, row_h }, col_active);
            wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ 0.0f, ry, 2.0f, row_h }, col_accent);
        } else if (is_hov) {
            wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ 0.0f, ry, bounds.width, row_h }, col_hover);
        }

        float x = 12.0f;
        if (has_icons) {
            wui_tk_image_ref img_ref;
            if (picker_resolve_row_icon(ide, e, icon_px, &img_ref)) {
                wui_tk_rect2f ir = { x, ry + (row_h - 16.0f) * 0.5f, 16.0f, 16.0f };
                wui_tk_canvas_image(canvas, ir, &img_ref, img_alpha);
            }
            x += 16.0f + 10.0f;
        }

        /* Snap label start X to an exact device pixel so fractional DPI scales
         * never introduce 1px drift between consecutive fuzzy-highlight runs. */
        float label_x = (float)wui_tk_snap_px(scale, x) / scale;
        float text_y = ry + 3.0f;
        float text_h = row_h - 6.0f;
        float avail = right_edge - label_x;
        float label_max_w = avail;

        if (is_font_picker(ide->modal_kind)) {
            /* Resolve only visible samples. The family names stay in the UI
             * font so symbol fonts and decorative faces remain searchable. */
            float sample_x = (float)wui_tk_snap_px(scale, label_x + avail * 0.53f) / scale;
            label_max_w = sample_x - label_x - 12;
            if (e->index == 0) {
                wui_tk_canvas_rounded_rect(canvas, (wui_tk_rect2f){label_x, ry + row_h / 2 - 3, 6, 6},
                                           3, col_accent);
                label_x += 12;
                label_max_w -= 12;
            }
            wui_tk_text_spec sample = reg_spec;
            sample.family = e->payload;
            sample.size = font_sample_size(ide);
            if (ide->modal_kind != WSAP_MODAL_UI_FONT) sample.role = WUI_TK_FONT_MONO;
            if (right_edge > sample_x) {
                wui_tk_canvas_text(canvas, (wui_tk_rect2f){sample_x, text_y, right_edge - sample_x, text_h},
                                   ide->modal_kind == WSAP_MODAL_UI_FONT
                                      ? WUI_TK_LIT("The quick brown fox  012345")
                                      : WUI_TK_LIT("0O  1Il  {} []  =>  fn(x)"),
                                   col_fg, sample);
            }
        } else if (e->detail && e->detail[0] && avail > 60.0f) {
            size_t dlen = strlen(e->detail);
            wui_tk_str dstr = wui_tk_str_from(e->detail, dlen);
            float det_w = wui_tk_widget_measure_text(widget, reg_spec, dstr).x;
            float max_det = avail * 0.55f;
            float det_box_w = det_w < max_det ? det_w : max_det;
            float det_x = right_edge - det_box_w;
            label_max_w = det_x - label_x - 10.0f;
            if (label_max_w < 0.0f) label_max_w = 0.0f;

            bool clip_det = det_w > det_box_w + 0.5f;
            if (!clip_det || wui_tk_canvas_push_clip(
                    canvas, (wui_tk_rect2f){ det_x, ry, det_box_w, row_h })) {
                wui_tk_canvas_text(canvas,
                                   (wui_tk_rect2f){ det_x, text_y, det_box_w + 8.0f, text_h },
                                   dstr, col_muted, reg_spec);
                if (clip_det) wui_tk_canvas_pop_clip(canvas);
            }
        }

        if (e->label && e->label[0] && label_max_w > 1.0f) {
            if (wui_tk_canvas_push_clip(
                    canvas, (wui_tk_rect2f){ label_x, ry, label_max_w, row_h })) {
                size_t llen = strlen(e->label);
                const wsap_picker_hl_slot *hl = do_hl
                    ? picker_list_get_hl((wsap_picker_list *)pl, e->label,
                                         ide->modal_query, query_gen)
                    : NULL;
                if (hl && hl->match_count > 0u) {
                    size_t pos = 0u;
                    size_t mi = 0u;
                    size_t rs = 0u;
                    size_t re = 0u;
                    bool matched = false;
                    float cur_x = label_x;
                    float limit_x = label_x + label_max_w;
                    while (cur_x < limit_x &&
                           hl_next_run(e->label, llen, hl->match_pos, hl->match_count,
                                       &pos, &mi, &rs, &re, &matched)) {
                        wui_tk_str rstr = wui_tk_str_from(e->label + rs, re - rs);
                        wui_tk_text_spec rspec = matched ? bold_spec : reg_spec;
                        float rw = wui_tk_widget_measure_text(widget, rspec, rstr).x;
                        wui_tk_canvas_text(canvas,
                                           (wui_tk_rect2f){ cur_x, text_y, rw + 8.0f, text_h },
                                           rstr, matched ? col_accent : col_fg, rspec);
                        cur_x += rw;
                    }
                } else {
                    wui_tk_canvas_text(canvas,
                                       (wui_tk_rect2f){ label_x, text_y, label_max_w + 8.0f, text_h },
                                       wui_tk_str_from(e->label, llen), col_fg, reg_spec);
                }
                wui_tk_canvas_pop_clip(canvas);
            }
        }
    }

    if (scrollable && (ide->modal_kind != WSAP_MODAL_PROJECT_SYMBOLS || pl->hovered >= 0)) {
        float track_pad = 4.0f;
        float track_h = bounds.height - track_pad * 2.0f;
        if (track_h >= 16.0f) {
            float thumb_h = track_h * (bounds.height / content_h);
            if (thumb_h < 24.0f) thumb_h = 24.0f;
            if (thumb_h > track_h) thumb_h = track_h;
            float travel = track_h - thumb_h;
            float frac = max_scroll > 0.0f ? fminf(fmaxf(sy / max_scroll, 0.0f), 1.0f) : 0.0f;
            float thumb_y = track_pad + frac * travel;
            wui_tk_rect2f thumb = { bounds.width - 9.0f, thumb_y, 6.0f, thumb_h };
            wui_tk_canvas_rounded_rect(
                canvas, thumb, 3.0f,
                wui_tk_color_opacity(wui_tk_color_scale_alpha(th->fg_muted, 0.35f), opacity));
        }
    }

    wui_tk_canvas_pop_clip(canvas);
}

static bool picker_list_event(wui_tk_widget *widget, const wui_tk_custom_event *event)
{
    wsap_picker_list *pl = WUI_TK_CONTAINER_OF(widget, wsap_picker_list, widget);
    wsap_ide *ide = pl->ide;
    const wui_tk_ui_event *ev = event ? event->raw : NULL;
    if (!ide || !ev || ide->modal_kind == WSAP_MODAL_NONE) return false;
    if (ev->kind != WUI_TK_EVENT_POINTER) return false;

    const wui_tk_pointer_event *p = &ev->data.pointer;
    if (p->kind == WUI_TK_POINTER_SCROLL) {
        size_t visible = modal_visible_count(ide);
        wui_tk_rect2f bounds = wui_tk_custom_bounds(widget);
        float row_h = picker_row_height(ide);
        float content_h = (float)visible * row_h;
        float max_scroll = (content_h > bounds.height && bounds.height > 0.0f)
            ? (content_h - bounds.height) : 0.0f;
        float step = p->notches ? row_h * 3.0f : row_h;
        float dy = wui_tk_scroll_delta(event, wui_tk_vec2f_splat(step)).y;
        if (dy == 0.0f) return false;
        if (max_scroll > 0.0f) {
            float next = pl->scroll_y + dy;
            if (next < 0.0f) next = 0.0f;
            if (next > max_scroll) next = max_scroll;
            pl->ensure_selected_visible = false;
            if (next != pl->scroll_y) {
                pl->scroll_y = next;
                pl->hovered = picker_list_row_at(pl, event->pos);
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            }
        }
        return true;
    }

    if (p->kind == WUI_TK_POINTER_MOTION) {
        ptrdiff_t row = picker_list_row_at(pl, event->pos);
        if (row != pl->hovered) {
            pl->hovered = row;
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
        }
        return true;
    }

    if (p->kind == WUI_TK_POINTER_LEAVE) {
        if (pl->hovered != -1) {
            pl->hovered = -1;
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
        }
        return false;
    }

    if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
        ptrdiff_t row = picker_list_row_at(pl, event->pos);
        if (row >= 0) {
            ide->picker_selected = (size_t)row;
            wsap_modals_confirm(ide, (p->mods & WUI_TK_UI_MOD_SHIFT) != 0u);
            return true;
        }
    }
    return false;
}

static wui_tk_cursor picker_list_cursor(const wui_tk_widget *widget, wui_tk_vec2f pos)
{
    const wsap_picker_list *pl = WUI_TK_CONTAINER_OF(widget, const wsap_picker_list, widget);
    return picker_list_row_at(pl, pos) >= 0 ? WUI_TK_CURSOR_HAND : WUI_TK_CURSOR_AUTO;
}

static void picker_list_destroy(wui_tk_widget *widget)
{
    wsap_picker_list *pl = WUI_TK_CONTAINER_OF(widget, wsap_picker_list, widget);
    wsap_modal_extra *ex = modal_extra_get(pl->ide);
    if (ex && ex->picker_list == pl) {
        ex->picker_list = NULL;
    }
}

static const wui_tk_widget_ops WSAP_PICKER_LIST_OPS = {
    .name = "wsap_picker_list",
    .measure = picker_list_measure,
    .layout = picker_list_layout,
    .paint = picker_list_paint,
    .event = picker_list_event,
    .cursor = picker_list_cursor,
    .destroy = picker_list_destroy,
};

static wsap_picker_list *wsap_picker_list_new(wui_tk_widget *parent, wsap_ide *ide)
{
    if (!parent || !ide) return NULL;
    wsap_picker_list *pl = calloc(1u, sizeof(*pl));
    if (!pl) return NULL;
    pl->ide = ide;
    pl->hovered = -1;
    pl->ensure_selected_visible = true;
    wui_tk_widget_init(&pl->widget, &WSAP_PICKER_LIST_OPS, pl);
    pl->widget.impl.owns_storage = true;
    wui_tk_widget_set_class(&pl->widget, "ide-pane-col");
    if (!wui_tk_widget_add_child(parent, &pl->widget)) {
        wui_tk_widget_destroy(&pl->widget);
        return NULL;
    }
    return pl;
}

static void modal_format_header(const wsap_ide *ide, size_t visible, char *out, size_t cap)
{
    if (!out || cap == 0u) return;
    if (!ide || !ide->modal_title[0]) {
        out[0] = '\0';
        return;
    }
    if (modal_uses_fuzzy_filter(ide) && ide->picker_count > 0u) {
        snprintf(out, cap, "%s  (%zu)", ide->modal_title, visible);
    } else {
        snprintf(out, cap, "%s", ide->modal_title);
    }
}

static void np_tabs_sync_chrome(wsap_ide *ide)
{
    wsap_modal_extra *ex = modal_extra_get(ide);
    if (!ex || ide->modal_kind != WSAP_MODAL_NEW_PROCESS) return;
    for (int i = 0; i < 4; i++) {
        if (ex->np_tab_btns[i]) {
            wui_tk_widget_set_class(
                wui_tk_button_widget(ex->np_tab_btns[i]),
                i == ide->new_process_tab ? "ide-dock-tab active" : "ide-dock-tab");
        }
    }
}

static void ensure_picker_ui(wsap_ide *ide)
{
    wsap_modal_extra *ex = modal_extra_ensure(ide);
    if (!ex || !ide->modal_list) return;
    if (ex->picker_ui_mounted &&
        ex->picker_ui_kind == ide->modal_kind &&
        ex->picker_list != NULL &&
        ide->modal_list->first_child != NULL) {
        return;
    }

    modal_extra_clear_widgets(ex);
    wsap_ui_clear_children(ide->modal_list);
    wui_tk_widget_set_class(ide->modal_list, "ide-pane-col");
    wui_tk_widget_set_scroll_offset(ide->modal_list, wui_tk_vec2i_make(0, 0));

    if (ide->modal_kind == WSAP_MODAL_PROJECT_SYMBOLS) {
        wui_tk_widget *results = wui_tk_row_new(ide->modal_list);
        if (!results) return;
        wui_tk_widget_set_class(results, "ide-symbol-results");
        ex->picker_list = wsap_picker_list_new(results, ide);
        ex->symbol_preview = wsap_symbol_preview_new(results, ide);
        wui_tk_widget *footer = wui_tk_row_new(ide->modal_list);
        if (footer && ex->symbol_preview) {
            wui_tk_widget_set_class(footer, "ide-symbol-footer");
            ex->preview_button = wui_tk_button_new(footer, "Preview  " SYMBOL_PREVIEW_KEY);
            if (ex->preview_button) {
                wui_tk_widget_set_class(wui_tk_button_widget(ex->preview_button), "ide-symbol-toggle");
                wui_tk_button_on_click(ex->preview_button, toggle_symbol_preview, ide);
            }
        }
        ex->picker_ui_mounted = ex->picker_list != NULL;
        ex->picker_ui_kind = ide->modal_kind;
        return;
    }

    ex->picker_title_lbl = wui_tk_label_new(ide->modal_list, "");
    if (ex->picker_title_lbl) {
        wui_tk_widget_set_class(wui_tk_label_widget(ex->picker_title_lbl), "ide-section-title");
    }

    if (ide->modal_kind == WSAP_MODAL_LSP_COMMANDS) {
        wui_tk_label *hint = wui_tk_label_new(ide->modal_list, "");
        if (hint) {
            wui_tk_widget_set_class(wui_tk_label_widget(hint), "ide-row-muted");
            ex->lsp_focus_hint = hint;
        }
        wui_tk_widget *args_row = wui_tk_row_new(ide->modal_list);
        if (args_row) {
            wui_tk_widget_set_class(args_row, "ide-picker-row");
            wui_tk_label *args_lbl = wui_tk_label_new(args_row, "Arguments");
            if (args_lbl) {
                wui_tk_widget_set_class(wui_tk_label_widget(args_lbl), "ide-picker-detail");
            }
            wui_tk_input *args_in = wui_tk_input_new(args_row, ide->lsp_args_query);
            if (args_in) {
                wui_tk_input_set_placeholder(args_in, "Arguments...");
                wui_tk_input_on_change(args_in, lsp_args_changed, ide);
                wui_tk_input_on_submit(args_in, lsp_args_submitted, ide);
                wui_tk_widget_set_key_capture(wui_tk_input_widget(args_in),
                                              lsp_args_key_capture, ide);
                ex->lsp_args_input = args_in;
            }
            ex->lsp_args_row = args_row;
        }
    }

    if (ide->modal_kind == WSAP_MODAL_NEW_PROCESS) {
        static const char *const TAB_NAMES[4] = { "Launch", "Attach", "Debug", "Task" };
        wui_tk_widget *tabs = wui_tk_row_new(ide->modal_list);
        if (tabs) {
            wui_tk_widget_set_class(tabs, "ide-dock-header");
            ex->np_tabs_row = tabs;
            for (int i = 0; i < 4; i++) {
                wui_tk_button *tb = wui_tk_button_new(tabs, TAB_NAMES[i]);
                if (tb) {
                    wui_tk_widget_set_class(
                        wui_tk_button_widget(tb),
                        i == ide->new_process_tab ? "ide-dock-tab active" : "ide-dock-tab");
                    wui_tk_button_widget(tb)->userdata = (void *)(intptr_t)i;
                    wui_tk_button_on_click(tb, new_process_tab_click, ide);
                    ex->np_tab_btns[i] = tb;
                }
            }
        }
    }

    ex->picker_list = wsap_picker_list_new(ide->modal_list, ide);
    ex->picker_ui_mounted = (ex->picker_list != NULL);
    ex->picker_ui_kind = ide->modal_kind;
}

static void modal_show_overlay(wsap_ide *ide)
{
    if (!ide || !ide->modal_overlay) return;
    if (ide->modal_backdrop) {
        if (ide->modal_open_visual && !ide->modal_closing &&
            ide->modal_progress >= 1.0f &&
            !ide->modal_backdrop->impl.hidden &&
            !ide->modal_overlay->impl.hidden) {
            if (ide->window) wui_tk_yasl_window_redraw(ide->window);
            return;
        }
        overlay_host_start_open(ide, WSAP_OVERLAY_ROLE_MODAL,
                                ide->modal_backdrop, ide->modal_overlay);
    } else {
        wui_tk_widget_set_hidden(ide->modal_overlay, false);
    }
}

void wsap_modals_refresh(wsap_ide *ide)
{
    if (!ide) return;
    if (ide->modal_kind == WSAP_MODAL_NONE) {
        if (ide->modal_backdrop && ide->modal_overlay) {
            overlay_host_start_close(ide, WSAP_OVERLAY_ROLE_MODAL,
                                     ide->modal_backdrop, ide->modal_overlay);
        } else if (ide->modal_overlay) {
            wui_tk_widget_set_hidden(ide->modal_overlay, true);
        }
        return;
    }

    score_and_sort_items(ide);
    size_t visible = modal_visible_count(ide);
    if (visible == 0u) {
        ide->picker_selected = 0u;
    } else if (ide->picker_selected >= visible) {
        ide->picker_selected = visible - 1u;
    }
    lsp_selector_sync_selection(ide);

    if (!ide->modal_overlay || !ide->modal_list) return;

    wsap_modal_extra *ex = modal_extra_get(ide);
    bool symbols = ide->modal_kind == WSAP_MODAL_PROJECT_SYMBOLS;
    bool preview = symbols && ex && ex->preview_open;
    wui_tk_widget_set_class(ide->modal_overlay, preview ? "ide-overlay ide-symbol-picker preview" :
                            symbols ? "ide-overlay ide-symbol-picker" : "ide-overlay");
    if (ide->modal_backdrop) {
        wsap_overlay_host *host = WUI_TK_CONTAINER_OF(ide->modal_backdrop, wsap_overlay_host, widget);
        host->has_scrim = !symbols;
    }

    if (modal_uses_picker_view(ide)) {
        set_modal_input_hidden(ide, false);
        ensure_picker_ui(ide);
        ex = modal_extra_get(ide);
        if (ex && ex->symbol_preview) {
            wui_tk_widget_set_hidden(ex->symbol_preview, !preview);
            if (preview) wsap_symbol_preview_update(ex->symbol_preview);
            if (ex->preview_button)
                wui_tk_button_set_text(ex->preview_button, preview ? "Hide Preview  " SYMBOL_PREVIEW_KEY
                                                                  : "Preview  " SYMBOL_PREVIEW_KEY);
        }
        if (ex && ex->picker_title_lbl) {
            if (ide->modal_title[0]) {
                char hdr[256];
                modal_format_header(ide, visible, hdr, sizeof(hdr));
                wui_tk_widget_set_hidden(wui_tk_label_widget(ex->picker_title_lbl), false);
                const char *cur = wui_tk_label_text(ex->picker_title_lbl);
                if (!cur || strcmp(cur, hdr) != 0) {
                    wui_tk_label_set_text(ex->picker_title_lbl, hdr);
                }
            } else {
                wui_tk_widget_set_hidden(wui_tk_label_widget(ex->picker_title_lbl), true);
            }
        }
        if (ide->modal_kind == WSAP_MODAL_LSP_COMMANDS) {
            lsp_selector_sync_chrome(ide);
        } else if (ide->modal_kind == WSAP_MODAL_NEW_PROCESS) {
            np_tabs_sync_chrome(ide);
        }
        if (ex && ex->picker_list) {
            wsap_picker_list *pl = ex->picker_list;
            pl->hovered = -1;
            pl->ensure_selected_visible = true;
            picker_list_scroll_to_selected(pl);
            float want_h = picker_preferred_height(ide);
            uint8_t flags = (want_h != pl->last_measured_h)
                ? (WUI_TK_WIDGET_INVALIDATE_MEASURE | WUI_TK_WIDGET_INVALIDATE_PAINT)
                : WUI_TK_WIDGET_INVALIDATE_PAINT;
            wui_tk_widget_invalidate_flags(&pl->widget, flags);
        }
        modal_show_overlay(ide);
        return;
    }

    if (ex) modal_extra_clear_widgets(ex);
    wsap_ui_clear_children(ide->modal_list);
    wui_tk_widget_set_class(ide->modal_list, "ide-scroll-list");

    if (ex && ex->confirm_active) {
        set_modal_input_hidden(ide, true);
        wui_tk_label *title = wui_tk_label_new(ide->modal_list, ex->confirm_title);
        if (title) wui_tk_widget_set_class(wui_tk_label_widget(title), "ide-section-title");
        if (ex->confirm_msg[0]) {
            wui_tk_label *msg = wui_tk_label_new(ide->modal_list, ex->confirm_msg);
            if (msg) wui_tk_widget_set_class(wui_tk_label_widget(msg), "ide-picker-label");
        }
        wui_tk_widget *actions = wui_tk_row_new(ide->modal_list);
        if (actions) {
            wui_tk_widget_set_class(actions, "ide-confirm-actions");
            wui_tk_widget *spacer = wui_tk_row_new(actions);
            if (spacer) wui_tk_widget_set_class(spacer, "ide-status-spacer");

            wui_tk_button *cancel_btn = wui_tk_button_new(actions, "Cancel");
            if (cancel_btn) {
                wui_tk_widget *cw = wui_tk_button_widget(cancel_btn);
                wui_tk_widget_set_class(cw, "ide-btn-compact");
                wui_tk_button_on_click(cancel_btn, confirm_cancel_click, ide);
                wui_tk_widget_set_key_capture(cw, confirm_button_key_capture, ide);
                ex->confirm_cancel_btn = cw;
            }
            if (ex->confirm_is_dirty) {
                wui_tk_button *disc_btn = wui_tk_button_new(actions, "Don't Save");
                if (disc_btn) {
                    wui_tk_widget *dw = wui_tk_button_widget(disc_btn);
                    wui_tk_widget_set_class(dw, "ide-btn-compact ide-btn-danger");
                    wui_tk_button_on_click(disc_btn, confirm_discard_click, ide);
                    wui_tk_widget_set_key_capture(dw, confirm_button_key_capture, ide);
                    ex->confirm_discard_btn = dw;
                }
            }
            wui_tk_button *ok_btn = wui_tk_button_new(actions, ex->confirm_label);
            if (ok_btn) {
                wui_tk_widget *ow = wui_tk_button_widget(ok_btn);
                bool destructive = !ex->confirm_is_dirty && label_is_destructive(ex->confirm_label);
                wui_tk_widget_set_class(ow, destructive ? "ide-btn-compact ide-btn-danger"
                                                        : "ide-btn-accent");
                wui_tk_button_on_click(ok_btn, confirm_save_click, ide);
                wui_tk_widget_set_key_capture(ow, confirm_button_key_capture, ide);
                ex->confirm_primary_btn = ow;
            }
        }
        modal_show_overlay(ide);
        return;
    }

    if (ex && ex->km_mode != WSAP_KM_MODE_NONE) {
        set_modal_input_hidden(ide, true);
        wui_tk_label *title = wui_tk_label_new(ide->modal_list, ide->modal_title);
        if (title) wui_tk_widget_set_class(wui_tk_label_widget(title), "ide-section-title");

        wui_tk_label *kl = wui_tk_label_new(ide->modal_list, "Keys (e.g. ctrl-shift-k)");
        if (kl) wui_tk_widget_set_class(wui_tk_label_widget(kl), "ide-row-muted");
        ex->km_keys_in = wui_tk_input_new(ide->modal_list, ex->km_keys_draft);
        if (ex->km_keys_in) {
            wui_tk_input_set_placeholder(ex->km_keys_in, "ctrl-shift-k");
            wui_tk_input_on_change(ex->km_keys_in, km_keys_changed, ide);
            wui_tk_input_on_submit(ex->km_keys_in, km_input_submitted, ide);
            wui_tk_widget_set_key_capture(wui_tk_input_widget(ex->km_keys_in),
                                          km_input_key_capture, ide);
        }

        wui_tk_label *al = wui_tk_label_new(ide->modal_list, "Action (leave empty or (unbind) to unbind)");
        if (al) wui_tk_widget_set_class(wui_tk_label_widget(al), "ide-row-muted");
        ex->km_action_in = wui_tk_input_new(ide->modal_list, ex->km_action_draft);
        if (ex->km_action_in) {
            wui_tk_input_set_placeholder(ex->km_action_in, "editor::Format");
            wui_tk_input_on_change(ex->km_action_in, km_action_changed, ide);
            wui_tk_input_on_submit(ex->km_action_in, km_input_submitted, ide);
            wui_tk_widget_set_key_capture(wui_tk_input_widget(ex->km_action_in),
                                          km_input_key_capture, ide);
        }

        wui_tk_label *cl = wui_tk_label_new(ide->modal_list, "Context (optional)");
        if (cl) wui_tk_widget_set_class(wui_tk_label_widget(cl), "ide-row-muted");
        ex->km_context_in = wui_tk_input_new(ide->modal_list, ex->km_context_draft);
        if (ex->km_context_in) {
            wui_tk_input_set_placeholder(ex->km_context_in, "Editor");
            wui_tk_input_on_change(ex->km_context_in, km_context_changed, ide);
            wui_tk_input_on_submit(ex->km_context_in, km_input_submitted, ide);
            wui_tk_widget_set_key_capture(wui_tk_input_widget(ex->km_context_in),
                                          km_input_key_capture, ide);
        }

        ex->km_conflict_lbl = wui_tk_label_new(ide->modal_list, "");
        if (ex->km_conflict_lbl) {
            wui_tk_widget_set_class(wui_tk_label_widget(ex->km_conflict_lbl), "ide-row-muted");
        }
        km_update_conflict_label(ide);

        wui_tk_widget *actions = wui_tk_row_new(ide->modal_list);
        if (actions) {
            wui_tk_widget_set_class(actions, "ide-confirm-actions");
            wui_tk_widget *spacer = wui_tk_row_new(actions);
            if (spacer) wui_tk_widget_set_class(spacer, "ide-status-spacer");
            wui_tk_button *cbtn = wui_tk_button_new(actions, "Cancel");
            if (cbtn) {
                wui_tk_widget *cw = wui_tk_button_widget(cbtn);
                wui_tk_widget_set_class(cw, "ide-btn-compact");
                wui_tk_button_on_click(cbtn, km_cancel_click, ide);
                wui_tk_widget_set_key_capture(cw, km_input_key_capture, ide);
                ex->km_cancel_btn = cw;
            }
            wui_tk_button *sbtn = wui_tk_button_new(
                actions, ex->km_mode == WSAP_KM_MODE_CREATE ? "Create Binding" : "Save Binding");
            if (sbtn) {
                wui_tk_widget *sw = wui_tk_button_widget(sbtn);
                wui_tk_widget_set_class(sw, "ide-btn-accent");
                wui_tk_button_on_click(sbtn, km_save_click, ide);
                wui_tk_widget_set_key_capture(sw, km_input_key_capture, ide);
                ex->km_save_btn = sw;
            }
        }
        modal_show_overlay(ide);
        return;
    }

    if (ex && ex->extensions_active) {
        set_modal_input_hidden(ide, true);
        wui_tk_label *title = wui_tk_label_new(ide->modal_list, "Extensions & Tooling");
        if (title) wui_tk_widget_set_class(wui_tk_label_widget(title), "ide-section-title");

        wui_tk_label *ic_sec = wui_tk_label_new(ide->modal_list, "Icon Theme");
        if (ic_sec) wui_tk_widget_set_class(wui_tk_label_widget(ic_sec), "ide-section-title");
        wui_tk_widget *ic_row = wui_tk_row_new(ide->modal_list);
        if (ic_row) {
            wui_tk_widget_set_class(ic_row, "ide-picker-row");
            const char *pname = ide->icon_pack ? wsap_icon_pack_name(ide->icon_pack) : NULL;
            wui_tk_label *pl = wui_tk_label_new(
                ic_row, (pname && pname[0]) ? pname : "Built-in Stroke Icons");
            if (pl) wui_tk_widget_set_class(wui_tk_label_widget(pl), "ide-picker-label");
            wui_tk_button *sbtn = wui_tk_button_new(ic_row, "Switch Icon Pack...");
            if (sbtn) {
                wui_tk_widget *sw = wui_tk_button_widget(sbtn);
                wui_tk_widget_set_class(sw, "ide-btn-accent");
                wui_tk_button_on_click(sbtn, ext_switch_icon_pack_click, ide);
                wui_tk_widget_set_key_capture(sw, ext_button_key_capture, ide);
                ex->ext_switch_btn = sw;
            }
        }

        wui_tk_label *sn_sec = wui_tk_label_new(ide->modal_list, "Snippets");
        if (sn_sec) wui_tk_widget_set_class(wui_tk_label_widget(sn_sec), "ide-section-title");
        wsap_snippet_list slist;
        char serr[128] = { 0 };
        bool sloaded = wsap_snippets_load(&slist, serr, sizeof(serr));
        if (!sloaded) memset(&slist, 0, sizeof(slist));
        size_t ext_sources = 0u;
        for (size_t si = 0u; si < slist.count; si++) {
            bool seen = false;
            const char *eid = slist.items[si].extension_id ? slist.items[si].extension_id : "";
            for (size_t sj = 0u; sj < si; sj++) {
                const char *prev = slist.items[sj].extension_id ? slist.items[sj].extension_id : "";
                if (strcmp(eid, prev) == 0) {
                    seen = true;
                    break;
                }
            }
            if (!seen) ext_sources++;
        }
        char sn_summary[160];
        if (!sloaded && serr[0]) {
            snprintf(sn_summary, sizeof(sn_summary), "Snippet store error: %.110s", serr);
        } else if (slist.count > 0u) {
            snprintf(sn_summary, sizeof(sn_summary), "%zu snippet%s from %zu extension%s",
                     slist.count, slist.count == 1u ? "" : "s",
                     ext_sources, ext_sources == 1u ? "" : "s");
        } else {
            snprintf(sn_summary, sizeof(sn_summary), "No VSIX snippets installed");
        }
        wsap_snippet_list_free(&slist);
        wui_tk_widget *sn_row = wui_tk_row_new(ide->modal_list);
        if (sn_row) {
            wui_tk_widget_set_class(sn_row, "ide-picker-row");
            wui_tk_label *sl_lbl = wui_tk_label_new(sn_row, sn_summary);
            if (sl_lbl) wui_tk_widget_set_class(wui_tk_label_widget(sl_lbl), "ide-picker-label");
            wui_tk_button *ibtn = wui_tk_button_new(sn_row, "Insert Snippet...");
            if (ibtn) {
                wui_tk_widget *iw = wui_tk_button_widget(ibtn);
                wui_tk_widget_set_class(iw, "ide-btn-accent");
                wui_tk_button_on_click(ibtn, ext_open_snippets_click, ide);
                wui_tk_widget_set_key_capture(iw, ext_button_key_capture, ide);
                ex->ext_snippets_btn = iw;
            }
        }
        wui_tk_widget *vsix_row = wui_tk_row_new(ide->modal_list);
        if (vsix_row) {
            wui_tk_widget_set_class(vsix_row, "ide-picker-row");
            wui_tk_label *vl_lbl = wui_tk_label_new(
                vsix_row, "Install local .vsix (declarative snippets only)");
            if (vl_lbl) wui_tk_widget_set_class(wui_tk_label_widget(vl_lbl), "ide-picker-label");
            wui_tk_button *vbtn = wui_tk_button_new(vsix_row, "Install VSIX...");
            if (vbtn) {
                wui_tk_widget *vw = wui_tk_button_widget(vbtn);
                wui_tk_widget_set_class(vw, "ide-btn-accent");
                wui_tk_button_on_click(vbtn, ext_install_vsix_click, ide);
                wui_tk_widget_set_key_capture(vw, ext_button_key_capture, ide);
                ex->ext_install_vsix_btn = vw;
            }
        }
        if (ide->vsix_status[0]) {
            wui_tk_label *st_lbl = wui_tk_label_new(ide->modal_list, ide->vsix_status);
            if (st_lbl) wui_tk_widget_set_class(wui_tk_label_widget(st_lbl), "ide-row-muted");
        }

        size_t lsp_count = 0u;
        const wsap_lsp_server_spec *specs = wsap_lsp_servers(&lsp_count);
        char lsp_hdr[64];
        snprintf(lsp_hdr, sizeof(lsp_hdr), "Language Servers (%zu)", lsp_count);
        wui_tk_label *lsec = wui_tk_label_new(ide->modal_list, lsp_hdr);
        if (lsec) wui_tk_widget_set_class(wui_tk_label_widget(lsec), "ide-section-title");
        for (size_t i = 0u; i < lsp_count; i++) {
            const wsap_lsp_server_spec *sp = &specs[i];
            wui_tk_widget *row = wui_tk_row_new(ide->modal_list);
            if (!row) continue;
            wui_tk_widget_set_class(row, "ide-picker-row");
            char left[160];
            snprintf(left, sizeof(left), "%s  ·  %s",
                     sp->language ? sp->language : "?",
                     sp->command ? sp->command : "?");
            wui_tk_label *ll = wui_tk_label_new(row, left);
            if (ll) wui_tk_widget_set_class(wui_tk_label_widget(ll), "ide-picker-label");
            const char *st = lsp_status_for_spec(ide, sp);
            wui_tk_label *sl = wui_tk_label_new(row, st);
            if (sl) wui_tk_widget_set_class(wui_tk_label_widget(sl), "ide-picker-detail");
        }

        size_t grammar_count = (size_t)(WSAP_LANG_COUNT - 1);
        char gram_hdr[64];
        snprintf(gram_hdr, sizeof(gram_hdr), "Built-in Language Grammars (%zu)", grammar_count);
        wui_tk_label *gsec = wui_tk_label_new(ide->modal_list, gram_hdr);
        if (gsec) wui_tk_widget_set_class(wui_tk_label_widget(gsec), "ide-section-title");
        char gram_buf[512];
        size_t off = 0u;
        gram_buf[0] = '\0';
        for (int g = (int)WSAP_LANG_C; g < (int)WSAP_LANG_COUNT; g++) {
            const char *gn = wsap_lang_name((enum wsap_lang)g);
            if (!gn || !gn[0]) continue;
            int w = snprintf(gram_buf + off, sizeof(gram_buf) - off,
                             "%s%s", off > 0u ? ", " : "", gn);
            if (w <= 0 || (size_t)w >= sizeof(gram_buf) - off) break;
            off += (size_t)w;
        }
        wui_tk_label *gl = wui_tk_label_new(ide->modal_list, gram_buf);
        if (gl) wui_tk_widget_set_class(wui_tk_label_widget(gl), "ide-row-muted");

        wui_tk_widget *actions = wui_tk_row_new(ide->modal_list);
        if (actions) {
            wui_tk_widget_set_class(actions, "ide-confirm-actions");
            wui_tk_widget *spacer = wui_tk_row_new(actions);
            if (spacer) wui_tk_widget_set_class(spacer, "ide-status-spacer");
            wui_tk_button *cbtn = wui_tk_button_new(actions, "Close");
            if (cbtn) {
                wui_tk_widget *cw = wui_tk_button_widget(cbtn);
                wui_tk_widget_set_class(cw, "ide-btn-compact");
                wui_tk_button_on_click(cbtn, ext_close_click, ide);
                wui_tk_widget_set_key_capture(cw, ext_button_key_capture, ide);
                ex->ext_close_btn = cw;
            }
        }
        modal_show_overlay(ide);
        return;
    }

    set_modal_input_hidden(ide, false);

    if (ide->modal_title[0]) {
        wui_tk_label *title = wui_tk_label_new(ide->modal_list, ide->modal_title);
        if (title) wui_tk_widget_set_class(wui_tk_label_widget(title), "ide-section-title");
    }

    if (ide->modal_kind == WSAP_MODAL_KEYSTROKE) {
        char info[192];
        if (ide->keystroke_rec[0]) {
            snprintf(info, sizeof(info), "Captured: %s  (Enter to confirm, Esc to cancel)",
                     ide->keystroke_rec);
        } else {
            snprintf(info, sizeof(info), "Press any key combination (Esc to cancel)");
        }
        wui_tk_label *hint = wui_tk_label_new(ide->modal_list, info);
        if (hint) wui_tk_widget_set_class(wui_tk_label_widget(hint), "ide-row-muted");
        modal_show_overlay(ide);
        return;
    }

    if (ide->modal_kind == WSAP_MODAL_PROMPT || ide->modal_kind == WSAP_MODAL_GO_TO_LINE) {
        wui_tk_label *hint = wui_tk_label_new(
            ide->modal_list,
            ide->modal_kind == WSAP_MODAL_GO_TO_LINE
                ? "Enter line or line:column, then press Enter (Esc to cancel)"
                : "Press Enter to confirm or Esc to cancel");
        if (hint) wui_tk_widget_set_class(wui_tk_label_widget(hint), "ide-row-muted");
        modal_show_overlay(ide);
        return;
    }

    modal_show_overlay(ide);
}

void wsap_modals_refresh_which_key(wsap_ide *ide)
{
    if (!ide || !ide->which_key_overlay) return;
    if (!ide->which_key_visible || ide->pending_hint_count == 0u) {
        if (ide->which_key_host) {
            overlay_host_start_close(ide, WSAP_OVERLAY_ROLE_WHICH_KEY,
                                     ide->which_key_host, ide->which_key_overlay);
        } else {
            wsap_ui_clear_children(ide->which_key_overlay);
            wui_tk_widget_set_hidden(ide->which_key_overlay, true);
        }
        return;
    }
    wsap_ui_clear_children(ide->which_key_overlay);

    char prefix[128] = { 0 };
    if (ide->pending_count > 0u) {
        wsap_binding_format_keys(ide->pending_strokes, ide->pending_count,
                                 prefix, sizeof(prefix));
    }
    char header[192];
    snprintf(header, sizeof(header), "Which Key  %s", prefix);
    wui_tk_label *hl = wui_tk_label_new(ide->which_key_overlay, header);
    wui_tk_widget_set_class(wui_tk_label_widget(hl), "ide-section-title");

    wui_tk_widget *list = wui_tk_column_new(ide->which_key_overlay);
    wui_tk_widget_set_class(list, "ide-scroll-list");

    size_t count = ide->pending_hint_count;
    if (count > 24u) count = 24u;
    for (size_t i = 0u; i < count; i++) {
        const wsap_key_hint *h = &ide->pending_hints[i];
        char key_buf[64] = { 0 };
        wsap_keystroke_format(&h->next_stroke, key_buf, sizeof(key_buf));
        const char *desc = h->is_prefix ? "+prefix"
                         : (h->label && h->label[0]) ? h->label
                         : (h->action_name ? h->action_name : "");
        wui_tk_widget *row = wui_tk_row_new(list ? list : ide->which_key_overlay);
        if (!row) continue;
        wui_tk_widget_set_class(row, "ide-picker-row");
        wui_tk_label *kl = wui_tk_label_new(row, key_buf);
        if (kl) wui_tk_widget_set_class(wui_tk_label_widget(kl), "ide-wk-key");
        wui_tk_label *dl = wui_tk_label_new(row, desc);
        if (dl) wui_tk_widget_set_class(wui_tk_label_widget(dl), "ide-wk-desc");
    }

    if (ide->which_key_host) {
        overlay_host_start_open(ide, WSAP_OVERLAY_ROLE_WHICH_KEY,
                                ide->which_key_host, ide->which_key_overlay);
    } else {
        wui_tk_widget_set_hidden(ide->which_key_overlay, false);
    }
}

void wsap_modals_refresh_toast(wsap_ide *ide)
{
    if (!ide || !ide->toast_overlay) return;
    if (!ide->toast_text[0]) {
        if (ide->toast_host) {
            overlay_host_start_close(ide, WSAP_OVERLAY_ROLE_TOAST,
                                     ide->toast_host, ide->toast_overlay);
        } else {
            finish_toast_clear(ide);
            wui_tk_widget_set_hidden(ide->toast_overlay, true);
        }
        return;
    }

    /* Preserve ide->toast_label while removing any previous action button. */
    clear_toast_actions(ide);

    if (ide->toast_label) {
        wui_tk_label_set_text(ide->toast_label, ide->toast_text);
    }
    if (ide->toast_action_name[0]) {
        wsap_action_id id = wsap_action_find(ide->toast_action_name);
        const wsap_action_info *info = wsap_action_get(id);
        const char *label = (info && info->label && info->label[0])
            ? info->label
            : ide->toast_action_name;
        wui_tk_button *btn = wui_tk_button_new(ide->toast_overlay, label);
        wui_tk_widget_set_class(wui_tk_button_widget(btn), "ide-btn-compact");
        wui_tk_button_on_click(btn, toast_action_click, ide);
    }
    if (ide->toast_host) {
        overlay_host_start_open(ide, WSAP_OVERLAY_ROLE_TOAST,
                                ide->toast_host, ide->toast_overlay);
    } else {
        wui_tk_widget_set_hidden(ide->toast_overlay, false);
    }
}

void wsap_modals_reopen_last_picker(wsap_ide *ide)
{
    if (!ide) return;
    wsap_modal_kind kind = modal_is_picker(ide->last_picker_kind)
        ? ide->last_picker_kind
        : WSAP_MODAL_COMMAND_PALETTE;
    wsap_modals_open(ide, kind);
}
