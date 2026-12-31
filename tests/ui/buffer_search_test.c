#define _POSIX_C_SOURCE 200809L
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "ui/buffer_search.h"
#include "ui/dispatch.h"
#include "../test_support.h"

static void type_field(wui_tk_surface *surface, wui_tk_input *input, const char *text)
{
    wui_tk_widget_focus(wui_tk_input_widget(input));
    wui_tk_input_select_all(input);
    wui_tk_ui_event event = wui_tk_ui_event_text(text, strlen(text), 1);
    assert(wui_tk_surface_dispatch(surface, &event));
    assert(!strcmp(wui_tk_input_text(input), text));
}

static void expect_document(wsap_editor_view *ev, const char *expected)
{
    char *text = editor_text_dup(editor_document_text(ev->doc), NULL);
    assert(text && !strcmp(text, expected));
    free(text);
    const struct wsap_cursor *cursor = wsap_cursors_primary_const(&ev->cursors);
    assert(cursor && wsap_cursor_end(*cursor) <= strlen(expected));
}

static void test_split_queries(wsap_ide *ide, wui_tk_surface *surface)
{
    wsap_pane *left = ide->active_pane;
    wsap_editor_view *first = wsap_ide_open_new_file(ide)->editor;
    assert(editor_document_insert(first->doc, 0, "a b a A", 7));
    wsap_ide_pane_set_search_open(ide, left, true, true, false);
    type_field(surface, left->search_input, "a");
    type_field(surface, left->replace_input, "left");
    assert(wsap_dispatch_action(ide, WSAP_ACT_SEARCH_TOGGLE_CASE_SENSITIVE, NULL));
    assert(first->search_match_count == 2);

    wsap_ide_split_pane(ide, WSAP_SPLIT_HORIZONTAL, false);
    wsap_pane *right = ide->active_pane;
    wsap_editor_view *second = wsap_ide_active_editor(ide);
    assert(second && second != first && right != left);
    assert(editor_document_insert(second->doc, 0, "b B a", 5));
    wsap_ide_pane_set_search_open(ide, right, true, true, false);
    type_field(surface, right->search_input, "b");
    type_field(surface, right->replace_input, "right");
    assert(second->search_match_count == 2);
    wsap_ide_rebuild_panes(ide);
    assert(wui_tk_widget_has_focus(wui_tk_input_widget(right->replace_input)));
    assert(!strcmp(wui_tk_input_text(left->search_input), "a"));
    assert(!strcmp(wui_tk_input_text(left->replace_input), "left"));
    assert(!strcmp(wui_tk_input_text(right->search_input), "b"));
    assert(!strcmp(wui_tk_input_text(right->replace_input), "right"));

    wui_tk_widget_focus(wui_tk_input_widget(left->search_input));
    wui_tk_ui_event enter = wui_tk_ui_event_key((wui_tk_key_event){
        .key = WUI_TK_UI_KEY_ENTER, .pressed = true, .action = WUI_TK_UI_KEY_PRESS
    }, 2);
    assert(wui_tk_surface_dispatch(surface, &enter));
    const struct wsap_cursor *cursor = wsap_cursors_primary_const(&first->cursors);
    assert(ide->active_pane == left && cursor && cursor->anchor == 0 && cursor->head == 1);
    assert(wui_tk_surface_dispatch(surface, &enter));
    assert(!strcmp(wui_tk_label_text(left->search_count_lbl), "2 of 2"));
    wsap_ide_rebuild_panes(ide);
    assert(!strcmp(wui_tk_label_text(left->search_count_lbl), "2 of 2"));
    assert(wsap_dispatch_action(ide, WSAP_ACT_SEARCH_REPLACE_NEXT, NULL));
    expect_document(first, "a b left A");
    assert(wsap_dispatch_action(ide, WSAP_ACT_SEARCH_REPLACE_ALL, NULL));
    expect_document(first, "left b left A");
    expect_document(second, "b B a");
    assert(first->search_match_count == 0 && second->search_match_count == 2);

    wsap_ide_activate_tab(ide, right, 0);
    char replacement[513];
    memset(replacement, 'q', sizeof(replacement) - 1);
    replacement[sizeof(replacement) - 1] = 0;
    type_field(surface, right->replace_input, replacement);
    assert(wsap_dispatch_action(ide, WSAP_ACT_SEARCH_REPLACE_ALL, NULL));
    char expected[1100];
    snprintf(expected, sizeof(expected), "%s %s a", replacement, replacement);
    expect_document(second, expected);
}

static void test_selection_and_edits(wsap_ide *ide, wui_tk_surface *surface)
{
    wsap_pane *pane = ide->active_pane;
    wsap_editor_view *ev = wsap_ide_open_new_file(ide)->editor;
    assert(editor_document_insert(ev->doc, 0, "abc abc abc", 11));
    wsap_cursors_set(&ev->cursors, 4, 7);
    wsap_ide_pane_set_search_open(ide, pane, true, true, false);
    type_field(surface, pane->search_input, "abc");
    type_field(surface, pane->replace_input, "x");
    assert(wsap_dispatch_action(ide, WSAP_ACT_SEARCH_TOGGLE_SELECTION, NULL));
    assert(ev->search_match_count == 1 && ev->search_matches[0].start == 4);
    assert(wsap_dispatch_action(ide, WSAP_ACT_SEARCH_REPLACE_ALL, NULL));
    expect_document(ev, "abc x abc");
    assert(wsap_dispatch_action(ide, WSAP_ACT_SEARCH_TOGGLE_SELECTION, NULL));
    assert(ev->search_match_count == 2);
    assert(editor_document_insert(ev->doc, 0, "abc ", 4));
    assert(wsap_editor_view_notify_change(ev));
    assert(ev->search_match_count == 3);
    wsap_ide_open_new_file(ide);
    wsap_ide_pane_set_search_open(ide, pane, false, false, false);
    wsap_ide_activate_tab(ide, pane, pane->tab_count - 2);
    assert(!ev->search_match_count);
}

static void test_preserve_case(wsap_ide *ide, wui_tk_surface *surface)
{
    wsap_pane *pane = ide->active_pane;
    wsap_editor_view *ev = wsap_ide_open_new_file(ide)->editor;
    assert(editor_document_insert(ev->doc, 0, "CA Cat cat cAt", 14));
    assert(editor_document_insert(ev->doc, 2, "T", 1));
    pane->search_opts = (wsap_search_options){0};
    wsap_ide_pane_set_search_open(ide, pane, true, true, false);
    type_field(surface, pane->search_input, "cat");
    type_field(surface, pane->replace_input, "dog");
    assert(ev->search_match_count == 4 && !pane->search_opts.preserve_case);
    const wsap_search_match *matches = ev->search_matches;
    wui_tk_widget *toggle = wui_tk_button_widget(pane->search_preserve_btn);
    wui_tk_ui_event enter = wui_tk_ui_event_key((wui_tk_key_event){
        .key = WUI_TK_UI_KEY_ENTER, .pressed = true, .action = WUI_TK_UI_KEY_PRESS
    }, 3);
    assert(wui_tk_widget_event(toggle, &enter));
    assert(ev->search_matches == matches && pane->search_opts.preserve_case);
    assert(!ide->project_search_opts.preserve_case);
    assert(wsap_dispatch_action(ide, WSAP_ACT_SEARCH_REPLACE_NEXT, NULL));
    expect_document(ev, "DOG Cat cat cAt");
    assert(wsap_dispatch_action(ide, WSAP_ACT_SEARCH_REPLACE_ALL, NULL));
    expect_document(ev, "DOG Dog dog dog");
    assert(editor_document_undo(ev->doc, NULL));
    expect_document(ev, "DOG Cat cat cAt");
    assert(wsap_editor_view_notify_change(ev));
    assert(wsap_dispatch_action(ide, WSAP_ACT_SEARCH_TOGGLE_REGEX, NULL));
#ifdef WSAP_HAS_PCRE2
    assert(wui_tk_widget_is_disabled(toggle));
    assert(wsap_dispatch_action(ide, WSAP_ACT_SEARCH_TOGGLE_REGEX, NULL));
#else
    assert(!pane->search_opts.regex && wui_tk_widget_is_disabled(wui_tk_button_widget(pane->search_regex_btn)));
    assert(strstr(ide->toast_text, "PCRE2"));
#endif
    assert(!wui_tk_widget_is_disabled(toggle) && pane->search_opts.preserve_case);
    assert(wsap_dispatch_action(ide, WSAP_ACT_SEARCH_TOGGLE_PRESERVE_CASE, NULL));
    wsap_ide_pane_set_search_open(ide, pane, false, false, false);
}

static void test_query_change(wsap_ide *ide, wui_tk_surface *surface)
{
    wsap_pane *pane = ide->active_pane;
    wsap_editor_view *ev = wsap_ide_open_new_file(ide)->editor;
    assert(editor_document_insert(ev->doc, 0, "old new old", 11));
    wsap_ide_pane_set_search_open(ide, pane, true, true, false);
    type_field(surface, pane->search_input, "old");
    type_field(surface, pane->replace_input, "one");
    assert(ev->search_match_count == 2);
    assert(wsap_ide_set_buffer_query(ide, "new"));
    wsap_ide_pane_search_step(ide, pane, 1);
    const struct wsap_cursor *cursor = wsap_cursors_primary_const(&ev->cursors);
    assert(cursor && cursor->anchor == 4 && cursor->head == 7);
    assert(ev->search_match_count == 1);
    wsap_ide_pane_set_search_open(ide, pane, false, false, false);
    assert(wsap_dispatch_action(ide, WSAP_ACT_SEARCH_REPLACE_NEXT, NULL));
    expect_document(ev, "old one old");
    assert(!pane->buffer_search_open && !ev->search_match_count);
}

static void test_null_and_readonly_edges(wsap_ide *ide)
{
    wsap_buffer_search_dispose(NULL);
    wsap_pane *saved = ide->active_pane;
    ide->active_pane = NULL;
    wsap_ide_pane_search_step(ide, NULL, 1);
    wsap_buffer_search_toggle_selection(ide);
    wsap_buffer_search_sync_vim(ide, WSAP_VIM_ACT_WORD_SEARCH);
    wsap_buffer_search_replace(ide, NULL, false);
    ide->active_pane = saved;

    wsap_editor_view *ev = wsap_ide_open_new_file(ide)->editor;
    assert(editor_document_insert(ev->doc, 0, "hello hello", 11));
    wsap_ide_pane_set_search_open(ide, saved, true, true, false);
    assert(wsap_ide_set_buffer_query(ide, "hello"));
    ev->read_only = true;
    wsap_buffer_search_replace(ide, saved, false);
    expect_document(ev, "hello hello");
    ev->read_only = false;

    wsap_editor_view_set_vim_enabled(ev, true);
    free(ev->vim->last_search);
    ev->vim->last_search = strdup("hello");
    assert(ev->vim->last_search);
    ev->vim->last_search_whole_word = true;
    wsap_buffer_search_sync_vim(ide, WSAP_VIM_ACT_WORD_SEARCH);
    assert(saved->search_opts.whole_word && saved->search_opts.case_sensitive);
    wsap_ide_pane_set_search_open(ide, saved, false, false, false);
}

int main(void)
{
    char root[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "pane-search");
    test_env_isolate(root);
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;
    wsap_ide_build_ui(&ide);
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    assert(wui_tk_surface_set_root(&surface, ide.ui_root));
    wui_tk_surface_resize(&surface, (wui_tk_vec2i){1280, 800});
    test_split_queries(&ide, &surface);
    test_selection_and_edits(&ide, &surface);
    test_query_change(&ide, &surface);
    test_preserve_case(&ide, &surface);
    test_null_and_readonly_edges(&ide);
    assert(wui_tk_surface_finish(&surface));
    wsap_ide_destroy(&ide);
    test_temp_dir_remove(root);
    return 0;
}
