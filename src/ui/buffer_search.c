#define _POSIX_C_SOURCE 200809L

#include "ui/buffer_search.h"
#include "ui/dispatch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct pane_search_ctx {
    wsap_ide *ide;
    wsap_pane *pane;
} pane_search_ctx;

static wsap_editor_view *pane_editor(const wsap_pane *pane)
{
    wsap_tab *tab = wsap_pane_active_tab(pane);
    return tab ? tab->editor : NULL;
}

static const char *query(const wsap_pane *pane)
{
    return pane->buffer_search_query ? pane->buffer_search_query : "";
}

static bool set_field(char **value, const char *text)
{
    if (*value && !strcmp(*value, text)) return true;
    char *copy = strdup(text);
    if (!copy) return false;
    free(*value);
    *value = copy;
    return true;
}

static bool set_query(wsap_pane *pane, const char *text)
{
    if (!pane || !text || !set_field(&pane->buffer_search_query, text)) return false;
    if (pane->search_input) wui_tk_input_set_text(pane->search_input, query(pane));
    return true;
}

bool wsap_ide_set_buffer_query(wsap_ide *ide, const char *text)
{
    wsap_pane *pane = ide ? ide->active_pane : NULL;
    if (!set_query(pane, text)) return false;
    if (pane->buffer_search_open || pane->search_editor)
        wsap_ide_pane_update_search(ide, pane);
    return true;
}

void wsap_buffer_search_dispose(wsap_pane *pane)
{
    if (!pane) return;
    if (pane->search_bar) wui_tk_widget_destroy(pane->search_bar);
    free(pane->buffer_search_query);
    free(pane->buffer_replace_query);
}

void wsap_buffer_search_forget(wsap_pane *pane, wsap_editor_view *editor)
{
    if (!editor || pane->search_editor != editor) return;
    wsap_editor_view_set_matches(editor, NULL, 0, 0);
    pane->search_editor = NULL;
    pane->search_opts.selection_only = false;
}

static void sync_button(wui_tk_button *button, bool active)
{
    if (button) wui_tk_widget_set_class(wui_tk_button_widget(button),
                                        active ? "ide-search-opt active" : "ide-search-opt");
}

static void sync_controls(wsap_ide *ide, wsap_pane *pane)
{
    sync_button(pane->search_case_btn, pane->search_opts.case_sensitive);
    sync_button(pane->search_word_btn, pane->search_opts.whole_word);
    sync_button(pane->search_regex_btn, pane->search_opts.regex);
    sync_button(pane->search_preserve_btn, pane->search_opts.preserve_case && !pane->search_opts.regex);
    if (pane->search_preserve_btn)
        wui_tk_widget_set_disabled(wui_tk_button_widget(pane->search_preserve_btn),
                                   pane->search_opts.regex);
    if (pane->search_replace_toggle_btn) {
        wsap_icon_set_button(ide->icon_cache, pane->search_replace_toggle_btn,
                             pane->buffer_replace_open ? WSAP_ICON_CHEVRON_DOWN : WSAP_ICON_CHEVRON_RIGHT);
        wui_tk_widget_set_class(wui_tk_button_widget(pane->search_replace_toggle_btn),
                                pane->buffer_replace_open ? "ide-icon-btn active" : "ide-icon-btn");
    }
    wui_tk_widget_set_hidden(pane->replace_row, !pane->buffer_replace_open);
    wui_tk_widget_set_hidden(pane->search_bar, !pane->buffer_search_open || !pane_editor(pane));
}

static void update_count(wsap_pane *pane, const char *error)
{
    if (!pane->search_count_lbl) return;
    const wsap_editor_view *ev = pane->search_editor;
    char count[64];
    const char *text = "";
    if (error) text = error;
    else if (ev && ev->search_match_count) {
        snprintf(count, sizeof(count), "%zu of %zu", ev->search_active_index + 1,
                 ev->search_match_count);
        text = count;
    } else if (query(pane)[0]) text = "No results";
    wui_tk_label_set_text(pane->search_count_lbl, text);
}

static size_t first_match_at(const wsap_editor_view *ev, uint64_t offset)
{
    size_t lo = 0, hi = ev->search_match_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (ev->search_matches[mid].start < offset) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

static void choose_match(wsap_pane *pane, int delta, bool select)
{
    wsap_editor_view *ev = pane->search_editor;
    size_t count = ev->search_match_count;
    if (!count) return;
    const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
    uint64_t start = pc ? wsap_cursor_start(*pc) : 0;
    size_t index = first_match_at(ev, start);
    /* A highlighted match is a preview until the user selects it. Enter
     * selects that first preview, then advances from the actual selection. */
    if (delta < 0) index = index ? index - 1 : count - 1;
    else if (delta > 0 && index < count && pc && ev->search_matches[index].start == start &&
             ev->search_matches[index].end == wsap_cursor_end(*pc)) ++index;
    if (index == count) index = 0;
    ev->search_active_index = index;
    if (select) {
        wsap_search_match match = ev->search_matches[index];
        wsap_cursors_set(&ev->cursors, match.start, match.end);
        wsap_editor_view_scroll_to_caret(ev);
    }
    wui_tk_widget_invalidate_flags(&ev->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

/* Use one byte range for highlighting and replacement. An intervening edit
 * invalidates a captured selection, so it cannot expand to the whole buffer. */
static bool search_range(const wsap_pane *pane, size_t *start, size_t *end)
{
    const wsap_editor_view *ev = pane->search_editor;
    uint64_t length = editor_text_length(editor_document_text(ev->doc));
    if (length > SIZE_MAX) return false;
    *start = 0;
    *end = (size_t)length;
    if (!pane->search_opts.selection_only) return true;
    wsap_search_match range = pane->search_scope;
    if (pane->search_scope_revision != editor_document_revision(ev->doc) ||
        range.start >= range.end || range.end > length) return false;
    *start = (size_t)range.start;
    *end = (size_t)range.end;
    return true;
}

void wsap_ide_pane_update_search(wsap_ide *ide, wsap_pane *pane)
{
    if (!ide) return;
    if (!pane) pane = ide->active_pane;
    if (!pane) return;
    wsap_editor_view *ev = pane_editor(pane);
    if (ev != pane->search_editor) wsap_buffer_search_forget(pane, pane->search_editor);
    pane->search_editor = ev;
    sync_controls(ide, pane);
    const char *error = NULL;
    wsap_search_match *matches = NULL;
    size_t count = 0;
    const char *pattern = query(pane);
    if (ev && ev->doc && *pattern) {
        size_t start, end;
        if (!search_range(pane, &start, &end)) {
            error = pane->search_opts.selection_only ? "Select text again" : "Search failed";
        } else if (!wsap_search_text(editor_document_text(ev->doc), start, end, pattern,
                                     &pane->search_opts, &matches, &count)) {
            error = pane->search_opts.regex ? "Invalid regex" : "Search failed";
        }
    }
    if (ev) {
        size_t fixed = pane->search_opts.regex ? 0 : strlen(pattern);
        wsap_editor_view_take_matches(ev, matches, count, fixed);
        choose_match(pane, 0, false);
    }
    update_count(pane, error);
}

void wsap_buffer_search_changed(wsap_ide *ide, wsap_editor_view *ev)
{
    for (wsap_pane_node *n = wsap_pane_first_leaf(ide->pane_root); n; n = wsap_pane_next_leaf(n)) {
        wsap_pane *pane = n->pane;
        if (ev != pane->search_editor) continue;
        if (pane->buffer_search_open) wsap_ide_pane_update_search(ide, pane);
        else wsap_buffer_search_forget(pane, ev);
        return;
    }
}

void wsap_ide_pane_search_step(wsap_ide *ide, wsap_pane *pane, int delta)
{
    if (!ide) return;
    if (!pane) pane = ide->active_pane;
    if (!pane) return;
    wsap_editor_view *ev = pane_editor(pane);
    if (!ev || !ev->doc || !query(pane)[0]) return;
    if (ev != pane->search_editor || ev->search_revision != editor_document_revision(ev->doc))
        wsap_ide_pane_update_search(ide, pane);
    if (!ev->search_match_count) return;
    wsap_search_history_push(&ide->search_history, query(pane));
    choose_match(pane, delta, true);
    update_count(pane, NULL);
    wsap_ide_update_statusbar(ide);
}

void wsap_buffer_search_toggle_selection(wsap_ide *ide)
{
    wsap_pane *pane = ide ? ide->active_pane : NULL;
    if (!pane) return;
    wsap_editor_view *ev = pane_editor(pane);
    if (!ev || !ev->doc) return;
    if (!pane->search_opts.selection_only) {
        const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
        if (!pc || wsap_cursor_empty(*pc)) {
            wsap_ide_show_toast(ide, "Select text to search within", NULL);
            return;
        }
        wsap_buffer_search_forget(pane, pane->search_editor);
        pane->search_scope = (wsap_search_match){ wsap_cursor_start(*pc), wsap_cursor_end(*pc) };
        pane->search_scope_revision = editor_document_revision(ev->doc);
    }
    pane->search_opts.selection_only = !pane->search_opts.selection_only;
    wsap_ide_show_toast(ide, pane->search_opts.selection_only ? "Searching selection" : "Searching file", NULL);
    wsap_ide_pane_update_search(ide, pane);
}

void wsap_buffer_search_replace(wsap_ide *ide, wsap_pane *pane, bool all)
{
    if (!ide || !pane) return;
    wsap_editor_view *ev = pane_editor(pane);
    if (!ev || !ev->doc || !query(pane)[0]) return;
    if (ev->read_only) {
        wsap_ide_show_toast(ide, "Buffer is read-only", NULL);
        return;
    }
    wsap_ide_pane_update_search(ide, pane);
    if (!ev->search_match_count || ev->search_active_index >= ev->search_match_count) return;
    size_t start, end;
    if (!search_range(pane, &start, &end)) return;
    size_t length = end - start;
    size_t count = 1;
    char message[128] = {0};
    wsap_search_match match = ev->search_matches[ev->search_active_index];
    if (!all && (match.start < start || match.end < match.start || match.end > end)) return;
    size_t offset = all ? 0 : match.start - start;
    size_t removed = all ? length : match.end - match.start;
    const char *replacement = pane->buffer_replace_query ? pane->buffer_replace_query : "";
    size_t inserted = strlen(replacement);
    char local[128];
    char *next = NULL;
    if (all || pane->search_opts.regex) {
        char *heap;
        const char *text = editor_text_read(editor_document_text(ev->doc), start, length,
                                            NULL, 0, &heap);
        if (!text) return;
        size_t size = 0;
        if (all) {
            next = wsap_search_replace_all(text, length, query(pane), replacement,
                                           &pane->search_opts, &size, &count, message, sizeof(message));
        } else {
            bool replaced = false;
            next = wsap_search_replace_one(text, length, query(pane), replacement,
                                           &pane->search_opts, offset, &size, &replaced,
                                           message, sizeof(message));
            count = replaced ? 1 : 0;
        }
        free(heap);
        if (!next || !count) {
            free(next);
            wsap_ide_show_toast(ide, message[0] ? message : "Replace failed", NULL);
            return;
        }
        if (removed > length || size < length - removed || offset > length - removed) {
            free(next);
            wsap_ide_show_toast(ide, "Replacement does not match the selected range", NULL);
            return;
        }
        inserted = size - (length - removed);
        replacement = next + offset;
    } else if (inserted && pane->search_opts.preserve_case) {
        /* The active literal match is already known. Read just those bytes,
         * even when a piece boundary splits the word. */
        char scratch[128], *heap;
        const char *original = editor_text_read(editor_document_text(ev->doc), match.start, removed,
                                                scratch, sizeof(scratch), &heap);
        char *adjusted = inserted <= sizeof(local) ? local : (next = malloc(inserted));
        if (!original || !adjusted) {
            free(heap);
            free(next);
            wsap_ide_show_toast(ide, "Could not prepare replacement", NULL);
            return;
        }
        memcpy(adjusted, replacement, inserted);
        wsap_search_preserve_case(original, removed, adjusted, inserted);
        free(heap);
        replacement = adjusted;
    }
    editor_document_break_undo(ev->doc);
    bool changed = editor_document_replace(ev->doc, start + offset, removed, replacement, inserted);
    free(next);
    if (!changed) {
        wsap_ide_show_toast(ide, "Replace failed", NULL);
        return;
    }
    if (pane->search_opts.selection_only) {
        pane->search_scope.end = end - removed + inserted;
        pane->search_scope_revision = editor_document_revision(ev->doc);
    }
    uint64_t caret = all ? start : start + offset + inserted;
    wsap_cursors_set(&ev->cursors, caret, caret);
    wsap_editor_view_notify_change(ev);
    if (!all && pane->search_editor == ev) {
        choose_match(pane, 0, true);
        update_count(pane, NULL);
    } else if (all) {
        snprintf(message, sizeof(message), "Replaced %zu occurrence%s", count, count == 1 ? "" : "s");
        wsap_ide_show_toast(ide, message, NULL);
    }
    wsap_editor_view_scroll_to_caret(ev);
    wsap_ide_update_statusbar(ide);
}

void wsap_buffer_search_sync_vim(wsap_ide *ide, enum wsap_vim_action_kind action)
{
    wsap_pane *pane = ide ? ide->active_pane : NULL;
    if (!pane) return;
    wsap_editor_view *ev = pane_editor(pane);
    if (!ev || !ev->doc || !ev->vim || !ev->vim->last_search) return;
    const char *text = ev->vim->last_search;
    bool whole = ev->vim->last_search_whole_word;
    if (action == WSAP_VIM_ACT_REPEAT_SEARCH && ev->search_match_count &&
        ev->search_revision == editor_document_revision(ev->doc) &&
        pane->search_opts.case_sensitive && !pane->search_opts.regex &&
        !pane->search_opts.selection_only && pane->search_opts.whole_word == whole &&
        !strcmp(query(pane), text)) {
        choose_match(pane, 0, false);
        update_count(pane, NULL);
        return;
    }
    if (!set_query(pane, text)) return;
    pane->search_opts = (wsap_search_options){ .case_sensitive = true, .whole_word = whole };
    if (action == WSAP_VIM_ACT_WORD_SEARCH) {
        pane->buffer_search_open = true;
        pane->buffer_replace_open = false;
        wsap_search_history_push(&ide->search_history, text);
    }
    wsap_ide_pane_update_search(ide, pane);
}

void wsap_ide_pane_set_search_open(wsap_ide *ide, wsap_pane *pane, bool open,
                                   bool show_replace, bool focus_replace)
{
    if (!ide) return;
    if (!pane) pane = ide->active_pane;
    wsap_editor_view *ev = pane_editor(pane);
    if (!pane || (open && !ev)) return;
    pane->buffer_search_open = open;
    pane->buffer_replace_open = open && show_replace;
    if (!open) {
        wsap_buffer_search_forget(pane, pane->search_editor);
        sync_controls(ide, pane);
        if (pane == ide->active_pane) wsap_ide_focus_active_content(ide);
        return;
    }
    if (pane != ide->active_pane) wsap_ide_activate_tab(ide, pane, pane->active_index);
    wsap_ide_pane_update_search(ide, pane);
    ide->focused_dock = -1;
    ide->focus_part = WSAP_FOCUS_BUFFER_SEARCH;
    if (focus_replace && pane->buffer_replace_open && pane->replace_input) {
        wui_tk_widget_focus(wui_tk_input_widget(pane->replace_input));
    } else if (pane->search_input) {
        wui_tk_widget_focus(wui_tk_input_widget(pane->search_input));
        wui_tk_input_select_all(pane->search_input);
    }
}

static void input_changed(wui_tk_input *input, void *ud)
{
    pane_search_ctx *ctx = ud;
    wsap_pane *pane = ctx->pane;
    const char *text = wui_tk_input_text(input);
    if (input == pane->replace_input) {
        set_field(&pane->buffer_replace_query, text);
    } else if (set_field(&pane->buffer_search_query, text)) {
        wsap_ide_pane_update_search(ctx->ide, pane);
    }
}

static bool input_focused(wui_tk_widget *widget, const wui_tk_ui_event *event, void *ud)
{
    if (event->kind == WUI_TK_EVENT_FOCUS_IN) wsap_ide_record_pane_focus(ud, widget);
    return false;
}

static bool input_key(wui_tk_widget *widget, const wui_tk_ui_event *event, void *ud)
{
    if (event->kind != WUI_TK_EVENT_KEY || !event->data.key.pressed) return false;
    pane_search_ctx *ctx = ud;
    const wui_tk_key_event *key = &event->data.key;
    if (key->key == WUI_TK_UI_KEY_ESCAPE) {
        wsap_ide_pane_set_search_open(ctx->ide, ctx->pane, false, false, false);
        return true;
    }
    if (key->key != WUI_TK_UI_KEY_ENTER && key->key != WUI_TK_UI_KEY_KP_ENTER) return false;
    if (wui_tk_input_of(widget) == ctx->pane->replace_input)
        wsap_buffer_search_replace(ctx->ide, ctx->pane, false);
    else
        wsap_ide_pane_search_step(ctx->ide, ctx->pane, (key->mods & WUI_TK_UI_MOD_SHIFT) ? -1 : 1);
    return true;
}

static void search_click(wui_tk_button *button, void *ud)
{
    pane_search_ctx *ctx = ud;
    wui_tk_widget *widget = wui_tk_button_widget(button);
    if (wsap_ide_record_pane_focus(ctx->ide, widget))
        wsap_dispatch_action(ctx->ide, (wsap_action_id)(uintptr_t)widget->userdata, NULL);
}

static wui_tk_button *add_button(pane_search_ctx *ctx, wui_tk_widget *row, const char *label,
                                 const char *tip, wsap_action_id action, wsap_icon_id icon)
{
    wui_tk_button *button = wui_tk_button_new(row, label);
    if (!button) return NULL;
    wui_tk_widget *widget = wui_tk_button_widget(button);
    widget->userdata = (void *)(uintptr_t)action;
    wui_tk_widget_set_class(widget, icon != WSAP_ICON_NONE ? "ide-icon-btn" : "ide-btn-compact");
    wsap_icon_set_button(ctx->ide->icon_cache, button, icon);
    if (tip) wui_tk_widget_set_tooltip(widget, tip);
    wui_tk_button_on_click(button, search_click, ctx);
    return button;
}

static wui_tk_input *add_input(pane_search_ctx *ctx, wui_tk_widget *row,
                               const char *text, const char *placeholder)
{
    wui_tk_input *input = wui_tk_input_new(row, text);
    if (!input) return NULL;
    wui_tk_input_set_placeholder(input, placeholder);
    wui_tk_input_on_change(input, input_changed, ctx);
    wui_tk_widget_set_key_capture(wui_tk_input_widget(input), input_key, ctx);
    wui_tk_widget_set_event_handler(wui_tk_input_widget(input), input_focused, ctx->ide);
    return input;
}

static void free_context(wui_tk_widget *widget, void *ud)
{
    (void)widget;
    free(ud);
}

static void build_bar(wsap_ide *ide, wsap_pane *pane, wui_tk_widget *parent)
{
    pane_search_ctx *ctx = malloc(sizeof(*ctx));
    if (!ctx) return;
    *ctx = (pane_search_ctx){ ide, pane };
    wui_tk_widget *bar = wui_tk_column_new(parent);
    if (!bar) {
        free(ctx);
        return;
    }
    pane->search_bar = bar;
    wui_tk_widget_set_class(bar, "ide-search-bar ide-buffer-search");
    wui_tk_widget_set_destroy_observer(bar, free_context, ctx);
    wui_tk_widget *find = wui_tk_row_new(bar);
    wui_tk_widget_set_class(find, "ide-search-row");
    pane->search_replace_toggle_btn = add_button(ctx, find, "Toggle Replace", NULL,
        WSAP_ACT_SEARCH_TOGGLE_REPLACE, WSAP_ICON_CHEVRON_RIGHT);
    pane->search_input = add_input(ctx, find, query(pane), "Find");
    pane->search_case_btn = add_button(ctx, find, "Aa", "Match Case",
        WSAP_ACT_SEARCH_TOGGLE_CASE_SENSITIVE, WSAP_ICON_CASE_SENSITIVE);
    pane->search_word_btn = add_button(ctx, find, "ab", "Whole Word",
        WSAP_ACT_SEARCH_TOGGLE_WHOLE_WORD, WSAP_ICON_WHOLE_WORD);
    pane->search_regex_btn = add_button(ctx, find, ".*", "Use Regular Expression",
        WSAP_ACT_SEARCH_TOGGLE_REGEX, WSAP_ICON_REGEX);
#ifndef WSAP_HAS_PCRE2
    if (pane->search_regex_btn) {
        wui_tk_widget *regex = wui_tk_button_widget(pane->search_regex_btn);
        wui_tk_widget_set_disabled(regex, true);
        wui_tk_widget_set_tooltip(regex, "Regular expressions require PCRE2 support");
    }
#endif
    pane->search_count_lbl = wui_tk_label_new(find, "");
    if (pane->search_count_lbl)
        wui_tk_widget_set_class(wui_tk_label_widget(pane->search_count_lbl), "ide-search-count");
    add_button(ctx, find, "Previous Match (Shift+Enter)", NULL,
               WSAP_ACT_SEARCH_SELECT_PREVIOUS_MATCH, WSAP_ICON_ARROW_UP);
    add_button(ctx, find, "Next Match (Enter)", NULL,
               WSAP_ACT_SEARCH_SELECT_NEXT_MATCH, WSAP_ICON_ARROW_DOWN);
    add_button(ctx, find, "Close (Escape)", NULL, WSAP_ACT_BUFFER_SEARCH_DISMISS, WSAP_ICON_CLOSE);

    wui_tk_widget *replace = wui_tk_row_new(bar);
    wui_tk_widget_set_class(replace, "ide-search-row");
    pane->replace_row = replace;
    pane->replace_input = add_input(ctx, replace, pane->buffer_replace_query, "Replace");
    pane->search_preserve_btn = add_button(ctx, replace, "AB", "Preserve Case (ASCII literals)",
        WSAP_ACT_SEARCH_TOGGLE_PRESERVE_CASE, WSAP_ICON_PRESERVE_CASE);
    add_button(ctx, replace, "Replace", "Replace Next Match", WSAP_ACT_SEARCH_REPLACE_NEXT, WSAP_ICON_NONE);
    add_button(ctx, replace, "Replace All", "Replace All Matches", WSAP_ACT_SEARCH_REPLACE_ALL, WSAP_ICON_NONE);
}

void wsap_buffer_search_attach(wsap_ide *ide, wsap_pane *pane, wui_tk_widget *parent)
{
    if (parent) {
        if (!pane->search_bar) build_bar(ide, pane, parent);
        else wui_tk_widget_add_child(parent, pane->search_bar);
    }

    wsap_editor_view *ev = pane_editor(pane);
    if (ev != pane->search_editor) wsap_buffer_search_forget(pane, pane->search_editor);
    if (ev && pane->buffer_search_open &&
        (ev != pane->search_editor || ev->search_revision != editor_document_revision(ev->doc)))
        wsap_ide_pane_update_search(ide, pane);
    else sync_controls(ide, pane);
}
