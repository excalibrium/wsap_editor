#define _POSIX_C_SOURCE 200809L
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "ui/dispatch.h"
#include "ui/modals.h"
#include "ui/panels.h"
#include "../test_support.h"

#include <time.h>
#include <wui_tk/scene.h>

static void type_field(wui_tk_surface *surface, wui_tk_input *input, const char *text)
{
    assert(input);
    wui_tk_widget_focus(wui_tk_input_widget(input));
    wui_tk_input_select_all(input);
    wui_tk_ui_event event = wui_tk_ui_event_text(text, strlen(text), 1);
    assert(wui_tk_surface_dispatch(surface, &event));
    assert(!strcmp(wui_tk_input_text(input), text));
}

static void press_key(wui_tk_surface *surface, wui_tk_ui_key key, uint32_t mods)
{
    wui_tk_ui_event event = wui_tk_ui_event_key((wui_tk_key_event){
        .key = key, .mods = mods, .pressed = true, .action = WUI_TK_UI_KEY_PRESS
    }, 2);
    assert(wui_tk_surface_dispatch(surface, &event));
}

static void submit(wui_tk_surface *surface, wui_tk_input *input)
{
    assert(wui_tk_widget_has_focus(wui_tk_input_widget(input)));
    press_key(surface, WUI_TK_UI_KEY_ENTER, 0);
}

static void click_widget(wui_tk_surface *surface, wui_tk_widget *widget)
{
    wui_tk_surface_prepare(surface);
    wui_tk_rect2i bounds = wui_tk_widget_bounds(widget);
    assert(bounds.width > 0 && bounds.height > 0);
    wui_tk_pointer_event click = {
        .kind = WUI_TK_POINTER_PRESS, .button = WUI_TK_POINTER_BUTTON_PRIMARY,
        .pos = {bounds.x + bounds.width / 2, bounds.y + bounds.height / 2},
    };
    wui_tk_ui_event event = wui_tk_ui_event_pointer(click, 3);
    assert(wui_tk_surface_dispatch(surface, &event));
    click.kind = WUI_TK_POINTER_RELEASE;
    event = wui_tk_ui_event_pointer(click, 4);
    (void)wui_tk_surface_dispatch(surface, &event);
}

static void test_dock_focus(wsap_ide *ide, wui_tk_surface *surface)
{
    assert(wsap_ide_open_new_file(ide));
    wsap_ide_focus_dock_panel(ide, WSAP_PANEL_SEARCH);
    wui_tk_input *query = ide->dock_search_input;
    wsap_tab *tab = wsap_ide_open_new_file(ide);
    assert(tab && wui_tk_widget_has_focus(&tab->editor->widget));
    wui_tk_widget *field = wui_tk_input_widget(query);
    click_widget(surface, field->next_sibling);
    assert(ide->project_search_opts.case_sensitive && !ide->active_pane->search_opts.case_sensitive);
    assert(wui_tk_widget_has_focus(field));
    click_widget(surface, field->next_sibling);
    assert(!ide->project_search_opts.case_sensitive);
    wsap_ide_focus_active_content(ide);
    click_widget(surface, field);
    assert(wui_tk_widget_has_focus(field));
    assert(ide->focused_dock == WSAP_DOCK_LEFT && ide->focus_part == WSAP_FOCUS_SEARCH_PANEL);
    /* Menu actions can run before any key event reconciles shortcut focus. */
    assert(wsap_panels_invoke_menu(ide, WSAP_ACT_SEARCH_TOGGLE_CASE_SENSITIVE));
    assert(ide->project_search_opts.case_sensitive && !ide->active_pane->search_opts.case_sensitive);
    assert(wsap_panels_invoke_menu(ide, WSAP_ACT_SEARCH_TOGGLE_CASE_SENSITIVE));

    wsap_ide_activate_dock_panel(ide, WSAP_PANEL_FILES);
    assert(ide->focused_dock == WSAP_DOCK_LEFT && ide->focus_part == WSAP_FOCUS_PROJECT_PANEL);
    assert(wui_tk_surface_focused(surface));
    wsap_ide_activate_dock_panel(ide, WSAP_PANEL_SEARCH);
    assert(wui_tk_widget_has_focus(wui_tk_input_widget(query)));
    assert(wsap_dispatch_action(ide, WSAP_ACT_SEARCH_TOGGLE_REPLACE, NULL));
    wui_tk_widget *replace = wui_tk_surface_focused(surface);
    assert(wui_tk_input_of(replace) && replace != field);
    assert(wsap_panels_project_replace_focused(ide));
    type_field(surface, wui_tk_input_of(replace), "replacement");
    click_widget(surface, field->parent->first_child);
    assert(!replace->parent && wui_tk_widget_has_focus(field));
    assert(!wsap_panels_project_replace_focused(ide));
    click_widget(surface, field->parent->first_child);
    assert(wui_tk_widget_has_focus(replace));
    assert(!strcmp(wui_tk_input_text(wui_tk_input_of(replace)), "replacement"));
    click_widget(surface, field->parent->first_child);
    assert(wsap_dispatch_action(ide, WSAP_ACT_PANE_DEPLOY_SEARCH, "{\"replace_enabled\":true}"));
    assert(wui_tk_widget_has_focus(replace));
    assert(wui_tk_input_command(wui_tk_input_of(replace), WUI_TK_EDIT_UNDO));
    wsap_ide_move_dock_panel(ide, WSAP_PANEL_SEARCH, WSAP_DOCK_RIGHT, 0);
    assert(ide->focused_dock == WSAP_DOCK_RIGHT && wui_tk_widget_has_focus(replace));
    wsap_ide_move_dock_panel(ide, WSAP_PANEL_SEARCH, WSAP_DOCK_LEFT, 1);
    assert(ide->focused_dock == WSAP_DOCK_LEFT && wui_tk_widget_has_focus(replace));
    wsap_ide_focus_active_content(ide);
    wsap_ide_activate_dock_panel(ide, WSAP_PANEL_FILES);
    assert(ide->focused_dock == -1 && wui_tk_widget_has_focus(&tab->editor->widget));
    wsap_ide_close_all_tabs(ide, ide->active_pane);
}

static void await_results(wsap_ide *ide, wui_tk_surface *surface, size_t count)
{
    static uint64_t now = 100;
    for (size_t i = 0; i < 3000 && !ide->project_hit_count; ++i) {
        nanosleep(&(struct timespec){ .tv_nsec = 1000000 }, NULL);
        wui_tk_surface_tick(surface, now += 40);
        wui_tk_surface_prepare(surface);
    }
    assert(ide->project_hit_count == count);
}

static void expect_file(const char *path, const char *expected)
{
    char *bytes = editor_file_read(path, NULL);
    assert(bytes && !strcmp(bytes, expected));
    free(bytes);
}

static void expect_editor(const wsap_editor_view *editor, const char *expected)
{
    char *bytes = editor_text_dup(editor_document_text(editor->doc), NULL);
    assert(bytes && !strcmp(bytes, expected));
    free(bytes);
}

static void expect_hit(const wsap_ide *ide, const char *path, size_t offset)
{
    size_t i = 0;
    while (i < ide->project_hit_count && strcmp(ide->project_hits[i].path, path)) i++;
    assert(i < ide->project_hit_count && ide->project_hits[i].offset == offset);
}

static void test_search_commands(wsap_ide *ide, wui_tk_surface *surface, wsap_editor_view *editor)
{
    assert(wsap_dispatch_action(ide, WSAP_ACT_SEARCH_TOGGLE_INCLUDE_IGNORED, NULL));
    await_results(ide, surface, 6);
    assert(!ide->active_pane->search_opts.include_ignored);
    assert(wsap_dispatch_action(ide, WSAP_ACT_SEARCH_TOGGLE_INCLUDE_IGNORED, NULL));
    await_results(ide, surface, 5);
    assert(wsap_dispatch_action(ide, WSAP_ACT_SEARCH_TOGGLE_CASE_SENSITIVE, NULL));
    await_results(ide, surface, 3);
    assert(wsap_dispatch_action(ide, WSAP_ACT_SEARCH_TOGGLE_WHOLE_WORD, NULL));
    await_results(ide, surface, 2);
    assert(!ide->active_pane->search_opts.case_sensitive && !ide->active_pane->search_opts.whole_word);

    const wsap_action_id actions[] = {
        WSAP_ACT_SEARCH_SELECT_NEXT_MATCH, WSAP_ACT_SEARCH_SELECT_PREVIOUS_MATCH,
        WSAP_ACT_SEARCH_SELECT_ALL_MATCHES, WSAP_ACT_SEARCH_TOGGLE_SELECTION,
        WSAP_ACT_SEARCH_REPLACE_NEXT,
    };
    wsap_cursors_set(&editor->cursors, 3, 3);
    for (size_t i = 0; i < sizeof(actions) / sizeof(*actions); i++) {
        assert(wsap_dispatch_action(ide, actions[i], NULL));
        const struct wsap_cursor *cursor = wsap_cursors_primary_const(&editor->cursors);
        assert(cursor && cursor->anchor == 3 && cursor->head == 3);
        assert(editor->cursors.count == 1 && !editor->search_match_count);
        assert(!ide->active_pane->buffer_search_open && !ide->active_pane->buffer_replace_open);
        assert(!ide->active_pane->search_opts.selection_only);
        assert(ide->focus_part == WSAP_FOCUS_SEARCH_PANEL);
    }
    expect_editor(editor, "draft draft");
}

static void test_replace_confirmation(wsap_ide *ide, wui_tk_surface *surface, const char *path)
{
    wui_tk_input *query = ide->dock_search_input;
    assert(wsap_dispatch_action(ide, WSAP_ACT_SEARCH_REPLACE_ALL, NULL));
    assert(ide->modal_kind == WSAP_MODAL_PROMPT);
    /* A queued search can finish before the user confirms the original query. */
    wui_tk_input_select_all(query);
    wui_tk_ui_event text = wui_tk_ui_event_text("beta", 4, 3);
    assert(wui_tk_widget_event(wui_tk_input_widget(query), &text));
    assert(!ide->project_hit_count);
    wsap_panels_run_project_search(ide);
    await_results(ide, surface, 1);
    assert(!strcmp(ide->project_hits[0].path, path));
    assert(wsap_modals_confirm(ide, false));
    expect_file(path, "alpha ALPHA\nbeta\n");
}

static void select_mode(wsap_ide *ide, const char *name)
{
    wui_tk_widget *row = ide->modal_list->first_child;
    for (wui_tk_widget *b = row->first_child; b; b = b->next_sibling) {
        wui_tk_str label = wui_tk_widget_text(b);
        if (label.len != strlen(name) || memcmp(label.data, name, label.len)) continue;
        wui_tk_ui_event enter = wui_tk_ui_event_key((wui_tk_key_event){
            .key = WUI_TK_UI_KEY_ENTER, .pressed = true, .action = WUI_TK_UI_KEY_PRESS,
        }, 3);
        assert(wui_tk_widget_event(b, &enter));
        return;
    }
    assert(0 && "missing search mode");
}

static void test_retained_query(wsap_ide *ide, wui_tk_surface *surface, const char *path)
{
    wui_tk_input *query = ide->dock_search_input;
    char long_query[514];
    memset(long_query, 'x', sizeof(long_query) - 1);
    long_query[sizeof(long_query) - 1] = '\0';
    test_write_string(path, long_query);
    type_field(surface, query, long_query);
    wui_tk_input_select_all(query);
    wsap_ide_move_dock_panel(ide, WSAP_PANEL_SEARCH, WSAP_DOCK_RIGHT, 0);
    wui_tk_surface_resize(surface, (wui_tk_vec2i){800, 480});
    wui_tk_surface_prepare(surface);
    wsap_ide_apply_theme(ide, "One Light");
    wui_tk_surface_resize(surface, (wui_tk_vec2i){1280, 800});
    wui_tk_surface_prepare(surface);
    assert(ide->dock_search_input == query && wui_tk_widget_has_focus(wui_tk_input_widget(query)));
    size_t start, end;
    assert(wui_tk_input_selection(query, &start, &end) && !start && end == strlen(long_query));
    assert(wui_tk_input_command(query, WUI_TK_EDIT_UNDO));
    assert(!strcmp(wui_tk_input_text(query), "alpha"));
    assert(wui_tk_input_command(query, WUI_TK_EDIT_REDO));
    assert(!strcmp(wui_tk_input_text(query), long_query));
    submit(surface, query);
    await_results(ide, surface, 1);
    assert(ide->project_hits[0].len == strlen(long_query));
    assert(strlen(ide->project_hits[0].preview) < strlen(long_query));
    wsap_ide_open_search_hit(ide, &ide->project_hits[0]);
    wsap_editor_view *view = wsap_ide_active_editor(ide);
    assert(view);
    const struct wsap_cursor *cursor = wsap_cursors_primary_const(&view->cursors);
    assert(cursor->anchor == 0 && cursor->head == strlen(long_query));
    assert(editor_document_replace(view->doc, strlen(long_query) - 1, 1, "y", 1));
    wsap_ide_open_search_hit(ide, &ide->project_hits[0]);
    cursor = wsap_cursors_primary_const(&view->cursors);
    assert(cursor->anchor == cursor->head && strstr(ide->toast_text, "match changed"));
    assert(editor_document_undo(view->doc, NULL));
    wsap_ide_close_tab(ide, ide->active_pane, ide->active_pane->active_index, true);
    test_write_string(path, "xxxx xxxx\nxxxxZ");
    wsap_modals_open(ide, WSAP_MODAL_FILE_FINDER);
    wui_tk_ui_event text = wui_tk_ui_event_text("xxxx", 4, 1);
    assert(wui_tk_widget_event(wui_tk_input_widget(ide->modal_input), &text));
    select_mode(ide, "Symbols");
    assert(ide->modal_kind == WSAP_MODAL_PROJECT_SYMBOLS);
    select_mode(ide, "Commands");
    assert(ide->modal_kind == WSAP_MODAL_COMMAND_PALETTE && !ide->sym_scanning);
    select_mode(ide, "Files");
    assert(!strcmp(ide->modal_query, "xxxx"));
    assert(!strcmp(wui_tk_input_text(ide->modal_input), "xxxx"));
    select_mode(ide, "Find in Files");
    assert(ide->modal_kind == WSAP_MODAL_NONE);
    assert(ide->focused_dock == WSAP_DOCK_RIGHT && ide->dock_search_input == query);
    assert(!strcmp(wui_tk_input_text(query), "xxxx"));
    await_results(ide, surface, 2);
    wsap_ide_close_folder(ide, 0);
    assert(!wsap_project_root_count(ide->project));
    assert(!ide->project_hits && !ide->project_hit_count);
    size_t history = ide->search_history.count;
    type_field(surface, query, "no roots");
    submit(surface, query);
    assert(ide->search_history.count == history && !ide->project_hit_count);
}

static void test_result_tabs(wsap_ide *ide, wui_tk_surface *surface, const char *root)
{
#ifdef __APPLE__
    const uint32_t accel = WUI_TK_UI_MOD_SUPER;
#else
    const uint32_t accel = WUI_TK_UI_MOD_CTRL;
#endif
    char dir[PATH_MAX], path[PATH_MAX];
    test_path_join(dir, sizeof(dir), root, "results");
    test_mkdir_p(dir);
    test_path_join(path, sizeof(path), dir, "notes.txt");
    test_write_string(path, "x token\r\n\xc3\xa9 token\r\n");
    wsap_ide_open_folder(ide, dir);
    wsap_ide_focus_dock_panel(ide, WSAP_PANEL_SEARCH);
    wui_tk_input *query = ide->dock_search_input;
    type_field(surface, query, "token");
    size_t initial = ide->active_pane->tab_count;
    press_key(surface, WUI_TK_UI_KEY_ENTER, accel);
    await_results(ide, surface, 2);
    wsap_tab *first = wsap_ide_active_tab(ide);
    assert(first && first->kind == WSAP_ITEM_SEARCH_RESULTS && !strcmp(first->title, "token"));
    assert(!first->editor && !first->path && ide->active_pane->tab_count == initial + 1);
    assert(wui_tk_widget_has_focus(first->custom_root->last_child));
    assert(ide->focus_part == WSAP_FOCUS_SEARCH_RESULTS);

    /* Two tabs can share hits while keeping independent row selections. */
    press_key(surface, WUI_TK_UI_KEY_DOWN, 0);
    wsap_ide_focus_dock_panel(ide, WSAP_PANEL_SEARCH);
    const wsap_project_search_hit *hits = ide->project_hits;
    assert(wsap_dispatch_action(ide, WSAP_ACT_PROJECT_SEARCH_SEARCH_IN_NEW, NULL));
    wsap_tab *second = wsap_ide_active_tab(ide);
    assert(second != first && second->kind == WSAP_ITEM_SEARCH_RESULTS && hits == ide->project_hits);
    wsap_ide_nav_step(ide, -1);
    assert(wsap_ide_active_tab(ide) == first);
    wsap_ide_nav_step(ide, 1);
    assert(wsap_ide_active_tab(ide) == second);
    press_key(surface, WUI_TK_UI_KEY_ENTER, 0);
    wsap_tab *source = wsap_ide_active_tab(ide);
    assert(source->editor && !strcmp(source->path, path));
    const struct wsap_cursor *cursor = wsap_cursors_primary_const(&source->editor->cursors);
    assert(cursor->anchor == 2 && cursor->head == 7);
    wsap_ide_nav_step(ide, -1);
    assert(wsap_ide_active_tab(ide) == second);
    press_key(surface, WUI_TK_UI_KEY_LEFT, 0);
    press_key(surface, WUI_TK_UI_KEY_LEFT, 0);

    /* Replace the live results and destroy one of the two snapshots. */
    wsap_ide_focus_dock_panel(ide, WSAP_PANEL_SEARCH);
    type_field(surface, query, "x");
    submit(surface, query);
    await_results(ide, surface, 1);
    wsap_ide_close_tab(ide, ide->active_pane, initial + 1, true);
    wsap_ide_activate_tab(ide, ide->active_pane, initial);
    assert(wsap_ide_active_tab(ide) == first);
    press_key(surface, WUI_TK_UI_KEY_ENTER, 0);
    assert(wsap_ide_active_tab(ide) == source);
    cursor = wsap_cursors_primary_const(&source->editor->cursors);
    assert(cursor->anchor == 12 && cursor->head == 17);
    assert(editor_document_replace(source->editor->doc, 12, 5, "other", 5));
    wsap_ide_nav_step(ide, -1);
    assert(wsap_ide_active_tab(ide) == first);
    press_key(surface, WUI_TK_UI_KEY_ENTER, 0);
    cursor = wsap_cursors_primary_const(&source->editor->cursors);
    assert(wsap_ide_active_tab(ide) == source && cursor->anchor == cursor->head);
    assert(strstr(ide->toast_text, "match changed"));
    assert(editor_document_undo(source->editor->doc, NULL));
    ide->headless = false;
    assert(wsap_ide_save_session(ide));
    ide->headless = true;
    char *session_path = wsap_settings_session_path();
    char *json = editor_file_read(session_path, NULL);
    assert(json && strstr(json, "notes.txt") && !strstr(json, "token"));
    free(session_path);
    free(json);
    wsap_ide_close_all_tabs(ide, ide->active_pane);
    wsap_ide_close_folder(ide, 0);
}

static void test_preview_fit(wsap_ide *ide, wui_tk_surface *surface, const char *root)
{
    char dir[PATH_MAX], path[PATH_MAX], line[160];
    test_path_join(dir, sizeof(dir), root, "preview");
    test_mkdir_p(dir);
    test_path_join(path, sizeof(path), dir, "graphemes.txt");
    size_t n = 0;
    for (size_t i = 0; i < 36; ++i) {
        memcpy(line + n, "e\xcc\x81", 3);
        n += 3;
    }
    const char marker[] = "needle\xf0\x9f\x8d\x95";
    memcpy(line + n, marker, sizeof(marker) - 1);
    n += sizeof(marker) - 1;
    memset(line + n, 'W', sizeof(line) - n - 1);
    line[sizeof(line) - 1] = '\0';
    test_write_string(path, line);
    wsap_ide_open_folder(ide, dir);
    wsap_ide_focus_dock_panel(ide, WSAP_PANEL_SEARCH);
    type_field(surface, ide->dock_search_input, "needle");
    assert(wsap_dispatch_action(ide, WSAP_ACT_PROJECT_SEARCH_SEARCH_IN_NEW, NULL));
    await_results(ide, surface, 1);
    wsap_tab *tab = wsap_ide_active_tab(ide);
    assert(tab && tab->kind == WSAP_ITEM_SEARCH_RESULTS);
    wui_tk_widget *view = tab->custom_root->last_child;
    wui_tk_font_session *fonts = wui_tk_surface_fonts(surface);
    wui_tk_scene scene = {0};
    for (int dpr = 2; dpr >= 1; --dpr) {
        const float scale = (float)dpr;
        wui_tk_font_begin_frame(fonts, scale);
        wui_tk_surface_set_scale(surface, (wui_tk_css_scale_ctx){ .dpi_scale = scale });
        wui_tk_surface_resize(surface, (wui_tk_vec2i){ 2560 * dpr, 960 * dpr });
        for (int frame = 0; frame < 2; ++frame) {
            wui_tk_widget_invalidate_flags(view, WUI_TK_WIDGET_INVALIDATE_PAINT);
            assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
            bool shortened = false, complete = false;
            for (uint32_t i = 0; i < scene.op_count; ++i) {
                const wui_tk_scene_op *op = &scene.ops[i];
                if (op->kind != WUI_TK_OP_TEXT_RUN) continue;
                wui_tk_str s = wui_tk_scene_op_text(&scene, op);
                if (s.len == strlen(line) && !memcmp(s.data, line, s.len)) complete = true;
                if (s.len < 12 || memcmp(s.data, "…", 3) ||
                    memcmp(s.data + s.len - 3, "…", 3)) continue;
                size_t pos = 3;
                while (pos + 3 <= s.len && !memcmp(s.data + pos, "e\xcc\x81", 3)) pos += 3;
                assert(pos + 6 <= s.len && !memcmp(s.data + pos, "needle", 6));
                shortened = true;
            }
            assert(shortened && complete);
        }
    }
    wui_tk_scene_destroy(&scene);
    wui_tk_surface_resize(surface, (wui_tk_vec2i){ 1280, 800 });
    wsap_ide_close_all_tabs(ide, ide->active_pane);
    wsap_ide_close_folder(ide, 0);
}

static void test_large_results_tab(wsap_ide *ide, wui_tk_surface *surface, const char *root)
{
    char dir[PATH_MAX], path[PATH_MAX];
    test_path_join(dir, sizeof(dir), root, "many-hits");
    test_mkdir_p(dir);
    test_path_join(path, sizeof(path), dir, "large.txt");
    char *rows = malloc(5001 * 5 + 1);
    assert(rows);
    for (size_t i = 0; i < 5001; ++i) memcpy(rows + i * 5, "word\n", 5);
    rows[5001 * 5] = '\0';
    test_write_string(path, rows);
    free(rows);
    wsap_ide_open_folder(ide, dir);
    wsap_ide_focus_dock_panel(ide, WSAP_PANEL_SEARCH);
    wui_tk_input *query = ide->dock_search_input;
    type_field(surface, query, "word");
    /* Menu and palette commands can start a search from the editor. */
    wsap_ide_focus_active_content(ide);
    assert(wsap_dispatch_action(ide, WSAP_ACT_PROJECT_SEARCH_SEARCH_IN_NEW, NULL));
    await_results(ide, surface, 5000);
    wsap_tab *tab = wsap_ide_active_tab(ide);
    assert(tab && tab->kind == WSAP_ITEM_SEARCH_RESULTS);
    wui_tk_surface_prepare(surface);
    wui_tk_widget *list = tab->custom_root->last_child;
    assert(list && !list->first_child);
    wui_tk_str label = wui_tk_widget_text(tab->custom_root->first_child);
    const char *summary = "5000 results in 1 file (truncated)";
    assert(label.len == strlen(summary) && !memcmp(label.data, summary, label.len));
    press_key(surface, WUI_TK_UI_KEY_PAGE_DOWN, 0);
    press_key(surface, WUI_TK_UI_KEY_END, 0);
    wui_tk_surface_prepare(surface);
    int scroll = wui_tk_widget_scroll_offset(list).y;
    assert(scroll > 5000 * 20);
    press_key(surface, WUI_TK_UI_KEY_ENTER, 0);
    wsap_editor_view *editor = wsap_ide_active_editor(ide);
    assert(editor);
    const struct wsap_cursor *cursor = wsap_cursors_primary_const(&editor->cursors);
    assert(cursor->anchor == 4999 * 5 && cursor->head == 4999 * 5 + 4);
    wsap_ide_nav_step(ide, -1);
    wui_tk_surface_prepare(surface);
    assert(wsap_ide_active_tab(ide) == tab && wui_tk_widget_scroll_offset(list).y == scroll);
    press_key(surface, WUI_TK_UI_KEY_HOME, 0);
    press_key(surface, WUI_TK_UI_KEY_RIGHT, 0);
    press_key(surface, WUI_TK_UI_KEY_ENTER, 0);
    assert(wsap_ide_active_editor(ide) == editor);
    cursor = wsap_cursors_primary_const(&editor->cursors);
    assert(cursor->anchor == 0 && cursor->head == 4);
    wsap_ide_close_all_tabs(ide, ide->active_pane);
    wsap_ide_close_folder(ide, 0);
}

static void test_project_search(wsap_ide *ide, wui_tk_surface *surface, const char *root)
{
    char dir[PATH_MAX], first[PATH_MAX], second[PATH_MAX];
    test_path_join(dir, sizeof(dir), root, "first");
    test_mkdir_p(dir);
    test_path_join(first, sizeof(first), dir, ".gitignore");
    test_write_string(first, "ignored.txt\n");
    test_path_join(first, sizeof(first), dir, "ignored.txt");
    test_write_string(first, "alpha");
    test_path_join(first, sizeof(first), dir, "one.txt");
    test_write_string(first, "alpha ALPHA\nalphas\n");
    wsap_ide_open_folder(ide, dir);
    test_path_join(dir, sizeof(dir), root, "second");
    test_mkdir_p(dir);
    test_path_join(second, sizeof(second), dir, "two.txt");
    test_write_string(second, "alpha ALPHA\nbeta\n");
    wsap_editor_view *editor = wsap_ide_open_new_file(ide)->editor;
    assert(editor_document_insert(editor->doc, 0, "draft draft", 11));
    assert(wsap_ide_set_buffer_query(ide, "draft"));
    wsap_ide_focus_dock_panel(ide, WSAP_PANEL_SEARCH);
    wui_tk_input *query = ide->dock_search_input;
    type_field(surface, query, "alpha");
    submit(surface, query);
    await_results(ide, surface, 3);
    wsap_ide_open_folder(ide, dir);
    assert(!ide->project_hits && !ide->project_hit_count);
    submit(surface, query);
    wsap_ide_focus_active_content(ide);
    await_results(ide, surface, 5);
    assert(wui_tk_widget_has_focus(&editor->widget));

    wsap_ide_focus_dock_panel(ide, WSAP_PANEL_SEARCH);
    test_search_commands(ide, surface, editor);
    expect_hit(ide, first, 0);
    expect_hit(ide, second, 0);
    test_replace_confirmation(ide, surface, second);
    expect_editor(editor, "draft draft");

    wsap_ide_focus_dock_panel(ide, WSAP_PANEL_SEARCH);
    assert(ide->dock_search_input == query);
    assert(wsap_dispatch_action(ide, WSAP_ACT_SEARCH_PREVIOUS_HISTORY_QUERY, NULL));
    assert(wsap_dispatch_action(ide, WSAP_ACT_SEARCH_PREVIOUS_HISTORY_QUERY, NULL));
    assert(!strcmp(wui_tk_input_text(query), "alpha"));
    assert(!ide->project_hit_count);
    assert(wsap_dispatch_action(ide, WSAP_ACT_SEARCH_NEXT_HISTORY_QUERY, NULL));
    assert(!strcmp(wui_tk_input_text(query), "beta"));
    assert(!strcmp(ide->active_pane->buffer_search_query, "draft"));
    submit(surface, query);
    await_results(ide, surface, 1);
    assert(!strcmp(ide->project_hits[0].path, second));
    type_field(surface, query, "alpha");
    assert(!ide->project_hits && !ide->project_hit_count);
    submit(surface, query);
    type_field(surface, query, "beta");
    submit(surface, query);
    await_results(ide, surface, 1);
    assert(!strcmp(ide->project_hits[0].path, second));
    type_field(surface, query, "alpha");
    submit(surface, query);
    wsap_ide_close_folder(ide, 1);
    assert(wsap_project_root_count(ide->project) == 1);
    assert(!ide->project_hits && !ide->project_hit_count);
    wsap_ide_focus_dock_panel(ide, WSAP_PANEL_SEARCH);
    submit(surface, query);
    await_results(ide, surface, 1);
    expect_hit(ide, first, 0);
    test_retained_query(ide, surface, first);
}

static void test_directory_search(wsap_ide *ide, wui_tk_surface *surface, const char *root)
{
    char project[2][PATH_MAX], dir[2][PATH_MAX], file[2][PATH_MAX], path[PATH_MAX];
    for (int i = 0; i < 2; ++i) {
        test_path_join(project[i], PATH_MAX, root, i ? "client" : "server");
        test_path_join(dir[i], PATH_MAX, project[i], "pkg[one], v1");
        test_mkdir_p(dir[i]);
        test_path_join(file[i], PATH_MAX, dir[i], "same.txt");
        test_write_string(file[i], "needle\n");
        test_path_join(path, PATH_MAX, project[i], ".gitignore");
        test_write_string(path, "ignored.txt\n");
        test_path_join(path, PATH_MAX, dir[i], "ignored.txt");
        test_write_string(path, "needle\n");
        wsap_ide_open_folder(ide, project[i]);
    }
    test_path_join(path, PATH_MAX, project[0], "sibling.txt");
    test_write_string(path, "needle\n");
    assert(wsap_project_expand_all(ide->project));
    ide->project_selected = (size_t)wsap_project_find_entry(ide->project, file[1]);
    assert(ide->project_selected != SIZE_MAX);
    wsap_panels_open_project_context_menu(ide, (wui_tk_vec2i){0});
    ide->project_selected = 0;
    assert(wsap_panels_invoke_project_menu(ide, WSAP_ACT_PROJECT_PANEL_NEW_SEARCH_IN_DIRECTORY));
    assert(ide->project_search_dir && !strcmp(ide->project_search_dir, dir[1]));
    wui_tk_input *query = ide->dock_search_input;
    type_field(surface, query, "needle");
    submit(surface, query);
    await_results(ide, surface, 1);
    expect_hit(ide, file[1], 0);
    wui_tk_widget *scope = wui_tk_input_widget(query)->parent->next_sibling;
    while (scope && (!scope->impl.style_class || strcmp(scope->impl.style_class, "ide-search-scope")))
        scope = scope->next_sibling;
    assert(scope && !strcmp(wui_tk_widget_tooltip(scope), dir[1]));
    click_widget(surface, scope->last_child);
    assert(!ide->project_search_dir);
    await_results(ide, surface, 3);

    ide->project_selected = (size_t)wsap_project_find_entry(ide->project, dir[0]);
    assert(ide->project_selected != SIZE_MAX);
    assert(wsap_dispatch_action(ide, WSAP_ACT_PROJECT_PANEL_NEW_SEARCH_IN_DIRECTORY, NULL));
    assert(!ide->project_hit_count && !strcmp(ide->project_search_dir, dir[0]));
    submit(surface, query);
    await_results(ide, surface, 1);
    expect_hit(ide, file[0], 0);
#ifdef WSAP_HAS_PCRE2
    test_write_string(file[1], "TODO outside\n");
    test_path_join(path, PATH_MAX, dir[0], "ignored.txt");
    test_write_string(path, "TODO ignored\n");
    test_path_join(path, PATH_MAX, dir[0], "closed.txt");
    test_write_string(path, "FIXME: test\nTODOs TODO_more todo FIXME2\n");
    wsap_tab *tab = wsap_ide_open_file(ide, file[0], 1, 1);
    assert(tab && editor_document_insert(tab->editor->doc, 0, "// TODO: fix\n", 13));
    assert(wsap_editor_view_notify_change(tab->editor));
    wsap_search_options saved = ide->project_search_opts;
    assert(wsap_dispatch_action(ide, WSAP_ACT_PROJECT_SEARCH_FIND_TODO_AND_FIXME, NULL));
    await_results(ide, surface, 2);
    expect_hit(ide, file[0], 3);
    expect_hit(ide, path, 0);
    assert(!strcmp(wui_tk_input_text(query), "TODO|FIXME"));
    assert(ide->project_search_opts.regex && ide->project_search_opts.whole_word);
    type_field(surface, query, "needle");
    assert(!ide->project_hit_count && ide->project_search_opts.regex == saved.regex &&
           ide->project_search_opts.whole_word == saved.whole_word &&
           ide->project_search_opts.case_sensitive == saved.case_sensitive);
    assert(editor_document_undo(tab->editor->doc, NULL));
    assert(wsap_editor_view_notify_change(tab->editor));
    wsap_ide_close_tab(ide, ide->active_pane, ide->active_pane->active_index, false);
#endif
    wsap_ide_close_folder(ide, 0);
    assert(!ide->project_search_dir && !ide->project_hit_count);
    wsap_ide_close_all_folders(ide);
}

static void test_changed_file(wsap_ide *ide, wui_tk_surface *surface, const char *path)
{
    wsap_ide_focus_dock_panel(ide, WSAP_PANEL_SEARCH);
    wui_tk_input *query = ide->dock_search_input;
    type_field(surface, query, "original");
    submit(surface, query);
    await_results(ide, surface, 1);
    expect_hit(ide, path, 0);
    if (!ide->project_search_show_filters)
        assert(wsap_dispatch_action(ide, WSAP_ACT_PROJECT_SEARCH_TOGGLE_FILTERS, NULL));
    /* Exclude is the last input in the project search form. */
    wui_tk_input *exclude = NULL;
    wui_tk_widget *query_row = wui_tk_input_widget(query)->parent;
    for (wui_tk_widget *row = query_row->next_sibling; row; row = row->next_sibling) {
        wui_tk_input *input = wui_tk_input_of(row->first_child);
        if (input) exclude = input;
    }
    const char *basename = strrchr(path, '/') + 1;
    type_field(surface, exclude, basename);
    size_t tab_count = ide->active_pane->tab_count;
    assert(wsap_dispatch_action(ide, WSAP_ACT_PROJECT_SEARCH_SEARCH_IN_NEW, NULL));
    assert(ide->active_pane->tab_count == tab_count);
    assert(strstr(ide->toast_text, "No results available for these filters"));
    assert(wsap_dispatch_action(ide, WSAP_ACT_PROJECT_SEARCH_TOGGLE_FILTERS, NULL));
    assert(wui_tk_widget_has_focus(wui_tk_input_widget(query)));
    assert(wsap_dispatch_action(ide, WSAP_ACT_PROJECT_SEARCH_TOGGLE_FILTERS, NULL));
    assert(!strcmp(wui_tk_input_text(exclude), basename));
    wsap_ide_focus_dock_panel(ide, WSAP_PANEL_SEARCH);
    assert(wsap_dispatch_action(ide, WSAP_ACT_SEARCH_REPLACE_ALL, NULL));
    assert(ide->modal_kind == WSAP_MODAL_NONE);
    type_field(surface, exclude, "*.log");
    assert(wsap_dispatch_action(ide, WSAP_ACT_SEARCH_REPLACE_ALL, NULL));
    assert(ide->modal_kind == WSAP_MODAL_PROMPT);
    /* The file size and the matching byte range stay the same. */
    test_write_string(path, "original edited");
    assert(wsap_modals_confirm(ide, false));
    expect_file(path, "original edited");
}

static void test_replace_files(wsap_ide *ide, wui_tk_surface *surface, const char *root)
{
    char dir[PATH_MAX], open[PATH_MAX], closed[PATH_MAX], external[PATH_MAX];
    test_path_join(dir, sizeof(dir), root, "replace");
    test_mkdir_p(dir);
    test_path_join(open, sizeof(open), dir, "open.txt");
    test_path_join(closed, sizeof(closed), dir, "closed.txt");
    char name[161];
    memset(name, 'z', sizeof(name) - 1);
    name[sizeof(name) - 1] = '\0';
    test_path_join(external, sizeof(external), dir, name);
    test_write_string(open, "target");
    test_write_string(closed, "target");
    test_write_string(external, "original before");
    wsap_ide_open_folder(ide, dir);
    test_changed_file(ide, surface, external);
    wsap_editor_view *editor = wsap_ide_open_file(ide, open, 0, 0)->editor;
    assert(editor_document_insert(editor->doc, 0, "local ", 6));
    assert(wsap_editor_view_notify_change(editor));
    wsap_ide_focus_dock_panel(ide, WSAP_PANEL_SEARCH);
    wui_tk_input *query = ide->dock_search_input;
    type_field(surface, query, "local");
    submit(surface, query);
    await_results(ide, surface, 1);
    expect_hit(ide, open, 0);
    type_field(surface, query, "target");
    submit(surface, query);
    await_results(ide, surface, 2);
    expect_hit(ide, open, 6);
    expect_hit(ide, closed, 0);

    assert(wsap_dispatch_action(ide, WSAP_ACT_SEARCH_TOGGLE_REPLACE, NULL));
    wui_tk_input *replacement = wui_tk_input_of(wui_tk_surface_focused(surface));
    assert(replacement && replacement != query && !ide->active_pane->buffer_search_open);
    type_field(surface, replacement, "first");
    assert(wsap_dispatch_action(ide, WSAP_ACT_SEARCH_TOGGLE_REPLACE, NULL));
    assert(wui_tk_widget_has_focus(wui_tk_input_widget(query)));
    assert(wsap_dispatch_action(ide, WSAP_ACT_SEARCH_REPLACE_ALL, NULL));
    assert(ide->modal_kind == WSAP_MODAL_PROMPT);
    wui_tk_input_select_all(replacement);
    wui_tk_ui_event text = wui_tk_ui_event_text("changed", 7, 4);
    assert(wui_tk_widget_event(wui_tk_input_widget(replacement), &text));
    assert(wsap_modals_confirm(ide, false));
    expect_file(closed, "target");
    expect_editor(editor, "local target");

    char value[512 + sizeof(" target")], expected[sizeof(value) + 6];
    memset(value, 'y', 512);
    memcpy(value + 512, " target", sizeof(" target"));
    snprintf(expected, sizeof(expected), "local %s", value);
    wsap_ide_focus_dock_panel(ide, WSAP_PANEL_SEARCH);
    type_field(surface, replacement, value);
    wsap_panels_rebuild_all(ide);
    submit(surface, replacement);
    assert(ide->modal_kind == WSAP_MODAL_PROMPT);
    assert(wsap_modals_confirm(ide, false));
    expect_file(closed, value);
    expect_file(open, "target");
    expect_editor(editor, expected);
    await_results(ide, surface, 2);
    expect_hit(ide, open, strlen(expected) - strlen("target"));
    expect_hit(ide, closed, strlen(value) - strlen("target"));
    assert(editor_document_undo(editor->doc, NULL));
    expect_editor(editor, "local target");

    assert(editor_document_replace(editor->doc, 0, 12, "Cat CAT", 7));
    assert(wsap_editor_view_notify_change(editor));
    test_write_string(closed, "cat cAt");
    ide->project_search_opts = (wsap_search_options){0};
    wsap_ide_focus_dock_panel(ide, WSAP_PANEL_SEARCH);
    type_field(surface, query, "cat");
    submit(surface, query);
    await_results(ide, surface, 4);
    type_field(surface, replacement, "doG cat");
    const wsap_project_search_hit *hits = ide->project_hits;
    wui_tk_widget *field = wui_tk_input_widget(replacement);
    wui_tk_widget *toggle = field->next_sibling;
    assert(strstr(wui_tk_widget_tooltip(toggle), "Preserve Case"));
    click_widget(surface, toggle);
    assert(ide->project_search_opts.preserve_case && !ide->active_pane->search_opts.preserve_case);
    assert(wui_tk_widget_has_focus(field));
    assert(ide->project_hits == hits && ide->project_hit_count == 4);
    submit(surface, replacement);
    assert(ide->modal_kind == WSAP_MODAL_PROMPT && wsap_modals_confirm(ide, false));
    await_results(ide, surface, 4);
    expect_file(closed, "dog cat doG cat");
    expect_file(open, "target");
    expect_editor(editor, "Dog cat DOG CAT");
    assert(editor_document_undo(editor->doc, NULL));
    expect_editor(editor, "Cat CAT");
}

static void test_debug_fields(wsap_ide *ide, wui_tk_surface *surface)
{
    wsap_ide_move_dock_panel(ide, WSAP_PANEL_DEBUG, WSAP_DOCK_LEFT, 0);
    wsap_ide_focus_dock_panel(ide, WSAP_PANEL_DEBUG);
    wui_tk_input *watch = ide->dock_watch_input;
    type_field(surface, watch, "frame.value");
    wsap_ide_focus_dock_panel(ide, WSAP_PANEL_CONSOLE);
    wui_tk_input *console = ide->dock_console_input;
    assert(console && console != watch);
    type_field(surface, console, "frame.index");
    wsap_panels_rebuild_all(ide);
    wui_tk_surface_prepare(surface);
    assert(ide->dock_console_input == console && ide->dock_watch_input == watch);
    assert(wui_tk_widget_has_focus(wui_tk_input_widget(console)));
    assert(!strcmp(wui_tk_input_text(watch), "frame.value"));
    wsap_ide_focus_active_content(ide);
    click_widget(surface, wui_tk_input_widget(watch));
    assert(wui_tk_widget_has_focus(wui_tk_input_widget(watch)));
    assert(ide->focused_dock == WSAP_DOCK_LEFT && ide->focus_part == WSAP_FOCUS_DEBUG_PANEL);
    submit(surface, watch);
    assert(wsap_dap_watch_count(ide->dap) == 1);
    assert(!strcmp(wsap_dap_watch_get(ide->dap, 0), "frame.value"));
    assert(!wui_tk_input_text(watch)[0]);
    assert(!strcmp(wui_tk_input_text(console), "frame.index"));
    type_field(surface, watch, "frame.next");
    wsap_ide_focus_dock_panel(ide, WSAP_PANEL_CONSOLE);
    submit(surface, console);
    assert(!wui_tk_input_text(console)[0]);
    assert(!strcmp(wui_tk_input_text(watch), "frame.next"));
}

int main(void)
{
    char root[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "project-search");
    test_env_isolate(root);
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;
    wsap_ide_build_ui(&ide);
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_font_session *fonts = NULL;
    assert(wui_tk_font_new_session(&fonts) == WUI_TK_OK);
    wui_tk_font_begin_frame(fonts, 1);
    wui_tk_surface_set_fonts(&surface, fonts);
    assert(wui_tk_surface_set_root(&surface, ide.ui_root));
    wui_tk_surface_resize(&surface, (wui_tk_vec2i){1280, 800});
    wsap_ide_apply_theme(&ide, "One Dark");
    test_dock_focus(&ide, &surface);
    test_result_tabs(&ide, &surface, root);
    test_preview_fit(&ide, &surface, root);
    test_large_results_tab(&ide, &surface, root);
    test_project_search(&ide, &surface, root);
    test_directory_search(&ide, &surface, root);
    test_replace_files(&ide, &surface, root);
    test_debug_fields(&ide, &surface);
    assert(wui_tk_surface_finish(&surface));
    wsap_ide_destroy(&ide);
    wui_tk_font_done_session(fonts);
    test_temp_dir_remove(root);
    return 0;
}
