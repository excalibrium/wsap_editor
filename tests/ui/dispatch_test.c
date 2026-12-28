#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "editor/document.h"
#include "editor/text.h"
#include "ide/actions.h"
#include "ui/dispatch.h"
#include "ui/workspace.h"
#include "../test_support.h"

static const char SAMPLE_SOURCE[] =
    "int add(int a, int b) {\n"
    "    int sum = a + b;\n"
    "    return sum;\n"
    "}\n"
    "\n"
    "int main(void) {\n"
    "    return add(1, 2);\n"
    "}\n";

#ifdef __APPLE__
static const uint32_t ACCEL = WUI_TK_UI_MOD_SUPER;
#else
static const uint32_t ACCEL = WUI_TK_UI_MOD_CTRL;
#endif

static wui_tk_ui_event make_key_press(wui_tk_ui_key key, uint32_t text, uint32_t mods)
{
    return wui_tk_ui_event_key((wui_tk_key_event){
        .key = key, .text = text, .mods = mods, .pressed = true,
    }, 0);
}

static void press_key(wsap_editor_view *view, wui_tk_ui_key key, uint32_t text, uint32_t mods)
{
    wui_tk_ui_event event = make_key_press(key, text, mods);
    assert(wui_tk_widget_event(&view->widget, &event));
}

static void test_default_shortcuts(const char *root)
{
    char path[PATH_MAX];
    test_path_join(path, sizeof(path), root, "keys.txt");
    test_write_string(path, "abc\ndef\n");

    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    assert(wsap_ide_open_file(&ide, path, 1u, 1u));
    wsap_editor_view *view = wsap_ide_active_editor(&ide);
    assert(view);
    press_key(view, WUI_TK_UI_KEY_RIGHT, 0, 0);
    assert(wsap_cursors_primary_const(&view->cursors)->head == 1);
    press_key(view, WUI_TK_UI_KEY_DOWN, 0, 0);
    assert(wsap_cursors_primary_const(&view->cursors)->head == 5);
    press_key(view, WUI_TK_UI_KEY_LEFT, 0, 0);
    assert(wsap_cursors_primary_const(&view->cursors)->head == 4);
    press_key(view, WUI_TK_UI_KEY_UP, 0, 0);
    assert(wsap_cursors_primary_const(&view->cursors)->head == 0);

    bool open = ide.settings.bottom_dock_open;
    press_key(view, WUI_TK_UI_KEY_CHAR, 'j', ACCEL);
    assert(ide.settings.bottom_dock_open == !open);
    press_key(view, WUI_TK_UI_KEY_CHAR, 'p', ACCEL);
    assert(ide.modal_kind == WSAP_MODAL_FILE_FINDER);
    wsap_ide_destroy(&ide);
}

static void check_editor(const wsap_editor_view *view, const char *expected, uint64_t caret)
{
    char *text = editor_text_dup(editor_document_text(view->doc), NULL);
    assert(text && strcmp(text, expected) == 0);
    free(text);
    const struct wsap_cursor *cursor = wsap_cursors_primary_const(&view->cursors);
    assert(cursor && cursor->head == caret && cursor->anchor == caret);
}

static void test_tab_focus(const char *root)
{
    char path[PATH_MAX];
    test_path_join(path, sizeof(path), root, "left.txt");
    test_write_string(path, "abc");

    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    wsap_ide_build_ui(&ide);
    wui_tk_css_sheet sheet = { 0 };
    assert(wsap_theme_build_css(ide.theme, "sans-serif", 14, &sheet));
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_sheet(&surface, &sheet);
    assert(wui_tk_surface_set_root(&surface, ide.ui_root));
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(1280, 720));

    /* Closing a background tab must not move focus to the next document. */
    assert(wsap_ide_open_new_file(&ide));
    wsap_tab *middle = wsap_ide_open_file(&ide, path, 1u, 1u);
    assert(middle && middle->editor);
    assert(wsap_ide_open_new_file(&ide));
    wsap_ide_activate_tab(&ide, ide.active_pane, 1u);
    wsap_ide_close_tab(&ide, ide.active_pane, 0u, false);
    assert(wsap_ide_active_tab(&ide) == middle);
    wsap_editor_view *left = middle->editor;
    assert(wui_tk_widget_has_focus(&left->widget));

    wsap_ide_split_pane(&ide, WSAP_SPLIT_HORIZONTAL, false);
    wsap_editor_view *right = wsap_ide_active_editor(&ide);
    assert(right && left != right);
    wui_tk_surface_tick(&surface, 500);
    assert(wui_tk_widget_has_focus(&right->widget));
    wui_tk_ui_event event = wui_tk_ui_event_text("xyz", 3, 0);
    assert(wui_tk_surface_dispatch(&surface, &event));

    /* Click past the end of the first line, not on the tab header. */
    wui_tk_rect2i bounds = wui_tk_widget_bounds(&left->widget);
    wui_tk_pointer_event click = {
        .kind = WUI_TK_POINTER_PRESS, .button = WUI_TK_POINTER_BUTTON_PRIMARY,
        .pos = { bounds.x + bounds.width / 2, bounds.y + left->line_h / 2 },
    };
    event = wui_tk_ui_event_pointer(click, 1000);
    assert(wui_tk_surface_dispatch(&surface, &event));
    click.kind = WUI_TK_POINTER_RELEASE;
    event = wui_tk_ui_event_pointer(click, 1001);
    wui_tk_surface_dispatch(&surface, &event);
    assert(wui_tk_widget_has_focus(&left->widget));
    assert(wsap_ide_active_editor(&ide) == left);
    assert(strcmp(wui_tk_label_text(ide.title_label), "left.txt") == 0);
    assert(strcmp(wui_tk_label_text(ide.status_pos_lbl), "Ln 1, Col 4") == 0);

    event = wui_tk_ui_event_text("q", 1, 1002);
    assert(wui_tk_surface_dispatch(&surface, &event));
    check_editor(left, "abcq", 4);
    event = make_key_press(WUI_TK_UI_KEY_LEFT, 0, 0);
    assert(wui_tk_surface_dispatch(&surface, &event));
    check_editor(left, "abcq", 3);
    event = make_key_press(WUI_TK_UI_KEY_BACKSPACE, 0, 0);
    assert(wui_tk_surface_dispatch(&surface, &event));
    check_editor(left, "abq", 2);
    check_editor(right, "xyz", 3);

    /* A pane selected while the window is inactive must stay idle, even
     * though the old keyboard target received the deactivation event. */
    event = wui_tk_ui_event_window_focus(false, 1003);
    wui_tk_surface_deliver_window_focus(&surface, ide.ui_root, &event);
    wui_tk_widget_focus(&right->widget);
    wui_tk_surface_tick(&surface, 1004);
    assert(!left->caret.next_ms && !right->caret.next_ms);
    event = wui_tk_ui_event_window_focus(true, 1005);
    wui_tk_surface_deliver_window_focus(&surface, ide.ui_root, &event);
    wui_tk_surface_tick(&surface, 1005);
    assert(!left->caret.next_ms && right->caret.next_ms == 1535u);

    /* Modified shortcuts run at the root before the editor sees the key. */
    event = make_key_press(WUI_TK_UI_KEY_CHAR, 'a', ACCEL);
    assert(wui_tk_surface_dispatch(&surface, &event));
    event = wui_tk_ui_event_text("r", 1, 1400);
    assert(wui_tk_surface_dispatch(&surface, &event));
    wui_tk_surface_tick(&surface, 1400);
    assert(!right->caret.off && right->caret.next_ms == 1930u);
    check_editor(right, "r", 1);
    check_editor(left, "abq", 2);
    assert(wui_tk_surface_finish(&surface));
    wui_tk_css_sheet_destroy(&sheet);
    wsap_ide_destroy(&ide);
}

static void test_empty_splits(void)
{
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    wsap_ide_build_ui(&ide);
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    assert(wui_tk_surface_set_root(&surface, ide.ui_root));
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(1280, 720));

    wsap_tab *left = wsap_ide_open_new_file(&ide);
    assert(left);
    wsap_pane *original = ide.active_pane;
    wsap_ide_split_pane(&ide, WSAP_SPLIT_HORIZONTAL, false);
    assert(ide.active_pane != original);
    wui_tk_ui_event close = make_key_press(WUI_TK_UI_KEY_CHAR, 'w', ACCEL);
    assert(wui_tk_surface_dispatch(&surface, &close));
    assert(ide.pane_root->pane == original && ide.active_pane == original);
    assert(wui_tk_widget_has_focus(&left->editor->widget));
    wui_tk_ui_event text = wui_tk_ui_event_text("x", 1, 1);
    assert(wui_tk_surface_dispatch(&surface, &text));
    check_editor(left->editor, "x", 1);

    /* Removing a background leaf keeps the active nested split intact. */
    wsap_ide_split_pane(&ide, WSAP_SPLIT_HORIZONTAL, true);
    wsap_pane *upper = ide.active_pane;
    wsap_ide_split_pane(&ide, WSAP_SPLIT_VERTICAL, false);
    wsap_pane *lower = ide.active_pane;
    wsap_ide_close_tab(&ide, original, 0, true);
    assert(ide.pane_root->dir == WSAP_SPLIT_VERTICAL && ide.active_pane == lower);
    assert(ide.pane_root->first->pane == upper && ide.pane_root->second->pane == lower);

    wsap_tab *pinned = wsap_ide_active_tab(&ide);
    pinned->pinned = true;
    wsap_ide_close_clean_tabs(&ide, lower);
    assert(wsap_ide_active_tab(&ide) == pinned);
    pinned->pinned = false;
    wsap_ide_close_clean_tabs(&ide, lower);
    assert(ide.pane_root->pane == upper && ide.active_pane == upper);

    wsap_ide_split_pane(&ide, WSAP_SPLIT_HORIZONTAL, false);
    assert(wsap_ide_open_new_file(&ide));
    wsap_ide_close_all_tabs(&ide, ide.active_pane);
    assert(ide.pane_root->pane == upper && ide.active_pane == upper);
    assert(wui_tk_surface_finish(&surface));
    wsap_ide_destroy(&ide);
}

static wsap_terminal_view *test_terminal_view(struct wsap_term **term, int fd)
{
    *term = calloc(1, sizeof(**term));
    wsap_terminal_view *view = calloc(1, sizeof(*view));
    assert(*term && view);
    (*term)->pty.master_fd = fd;
    (*term)->pty.pid = -1;
    (*term)->core = wsap_vtcore_new(&(struct wsap_vtcore_options){ .size = {80, 20} });
    assert((*term)->core);
    wsap_terminal_view_init(view, *term, NULL, NULL, 14);
    return view;
}

static void test_bottom_dock_focus(void)
{
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    wsap_ide_build_ui(&ide);
    wui_tk_css_sheet sheet = { 0 };
    assert(wsap_theme_build_css(ide.theme, "sans-serif", 14, &sheet));
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_sheet(&surface, &sheet);
    assert(wui_tk_surface_set_root(&surface, ide.ui_root));
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(1280, 720));
    assert(wsap_ide_open_new_file(&ide));
    wsap_editor_view *editor = wsap_ide_active_editor(&ide);

    /* Capture terminal input without launching a shell in the test environment. */
    int fds[2];
    assert(pipe(fds) == 0 && fcntl(fds[0], F_SETFL, O_NONBLOCK) == 0);
    wsap_dock_terminal *session = calloc(1, sizeof(*session));
    assert(session);
    ide.dock_terms = session;
    ide.dock_term_count = ide.dock_term_cap = 1;
    session->view = test_terminal_view(&session->term, -1);
    session->split_view = test_terminal_view(&session->split_term, fds[1]);
    wsap_ide_select_dock_terminal(&ide, 0);
    wui_tk_widget_focus(&session->split_view->widget);

    wui_tk_ui_event toggle = make_key_press(WUI_TK_UI_KEY_CHAR, 'j', ACCEL);
    assert(wui_tk_surface_dispatch(&surface, &toggle));
    assert(wui_tk_widget_has_focus(&editor->widget));
    assert(wui_tk_surface_dispatch(&surface, &toggle));
    assert(wui_tk_widget_has_focus(&session->split_view->widget));
    wui_tk_ui_event text = wui_tk_ui_event_text("abc", 3, 10);
    assert(wui_tk_surface_dispatch(&surface, &text));
    char bytes[8];
    assert(read(fds[0], bytes, sizeof(bytes)) == 3 && !memcmp(bytes, "abc", 3));
    wui_tk_ui_event back_word = make_key_press(WUI_TK_UI_KEY_CHAR, 'b', WUI_TK_UI_MOD_ALT);
    assert(wui_tk_surface_dispatch(&surface, &back_word));
    assert(read(fds[0], bytes, sizeof(bytes)) == 2 && !memcmp(bytes, "\033b", 2));
    check_editor(editor, "", 0);

    assert(wui_tk_surface_dispatch(&surface, &toggle));
    assert(wui_tk_surface_dispatch(&surface, &text));
    check_editor(editor, "abc", 3);

    /* The workspace shortcut reopens the selected panel; Ctrl+` selects Terminal. */
    wsap_ide_activate_dock_panel(&ide, WSAP_PANEL_CONSOLE);
    assert(wui_tk_surface_dispatch(&surface, &toggle));
    assert(wui_tk_surface_dispatch(&surface, &toggle));
    assert(wui_tk_surface_dispatch(&surface, &text));
    assert(ide.dock_watch_input && !strcmp(wui_tk_input_text(ide.dock_watch_input), "abc"));
    wui_tk_ui_event terminal = make_key_press(WUI_TK_UI_KEY_CHAR, '`', WUI_TK_UI_MOD_CTRL);
    assert(wui_tk_surface_dispatch(&surface, &terminal));
    assert(wui_tk_widget_has_focus(&session->split_view->widget));
    assert(wui_tk_surface_dispatch(&surface, &terminal));
    assert(wui_tk_widget_has_focus(&editor->widget));
    assert(wui_tk_surface_finish(&surface));
    wui_tk_css_sheet_destroy(&sheet);
    wsap_ide_destroy(&ide);
    close(fds[0]);
}

static void test_close_during_dispatch(void)
{
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    wsap_tab *keep = wsap_ide_open_new_file(&ide);
    assert(keep);

    wsap_tab *tab = wsap_ide_open_new_file(&ide);
    assert(tab);
    wsap_editor_view_set_vim_enabled(tab->editor, true);
    wui_tk_ui_event text = wui_tk_ui_event_text(":q!", 3u, 0u);
    assert(wui_tk_widget_event(&tab->editor->widget, &text));
    press_key(tab->editor, WUI_TK_UI_KEY_ENTER, 0, 0);
    assert(wsap_ide_active_tab(&ide) == keep);

    /* A text event can contain more than one command. Stop at the first close. */
    tab = wsap_ide_open_new_file(&ide);
    assert(tab);
    wsap_editor_view_set_vim_enabled(tab->editor, true);
    text = wui_tk_ui_event_text("ZQZQ", 4u, 0u);
    assert(wui_tk_widget_event(&tab->editor->widget, &text));
    assert(wsap_ide_active_tab(&ide) == keep);

    tab = wsap_ide_open_new_file(&ide);
    assert(tab);
    press_key(tab->editor, WUI_TK_UI_KEY_CHAR, 'w', ACCEL);
    assert(wsap_ide_active_tab(&ide) == keep);
    wsap_ide_destroy(&ide);
}

static void test_all_actions_exhaustive(const char *root)
{
    char sample_path[PATH_MAX];
    test_path_join(sample_path, sizeof(sample_path), root, "sample.c");
    test_write_string(sample_path, SAMPLE_SOURCE);

    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    assert(wsap_ide_open_file(&ide, sample_path, 1u, 1u) != NULL);

    /* Invalid IDs must return false. */
    assert(!wsap_dispatch_action(&ide, WSAP_ACT_NONE, NULL));
    assert(!wsap_dispatch_action(&ide, WSAP_ACT_COUNT, NULL));
    assert(!wsap_dispatch_action(NULL, WSAP_ACT_EDITOR_MOVE_RIGHT, NULL));

    /* Exercise every registered action with NULL arguments. */
    size_t total = wsap_action_count();
    assert(total == (size_t)(WSAP_ACT_COUNT - 1));
    for (int id = (int)WSAP_ACT_NONE + 1; id < (int)WSAP_ACT_COUNT; id++) {
        wsap_action_id act = (wsap_action_id)id;
        if (act == WSAP_ACT_ZED_QUIT || act == WSAP_ACT_WORKSPACE_CLOSE_WINDOW) {
            ide.quit_requested = false;
            assert(wsap_dispatch_action(&ide, act, NULL));
            assert(ide.quit_requested);
            ide.quit_requested = false;
            continue;
        }
        bool handled = wsap_dispatch_action(&ide, act, NULL);
        if (!handled) {
            const wsap_action_info *info = wsap_action_get(act);
            fprintf(stderr, "Unhandled action %d (%s)\n", id, info ? info->name : "?");
        }
        assert(handled);
    }

    wsap_ide_destroy(&ide);
}

static void test_targeted_behavior(const char *root)
{
    char sample_path[PATH_MAX];
    test_path_join(sample_path, sizeof(sample_path), root, "behavior.c");
    test_write_string(sample_path, SAMPLE_SOURCE);

    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    wsap_tab *t1 = wsap_ide_open_file(&ide, sample_path, 1u, 1u);
    assert(t1 != NULL);
    wsap_editor_view *ev = wsap_ide_active_editor(&ide);
    assert(ev != NULL);

    /* Selection and multi-cursor collapse on Cancel. */
    assert(wsap_dispatch_action(&ide, WSAP_ACT_EDITOR_SELECT_ALL, NULL));
    const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
    assert(wsap_cursor_end(*pc) == editor_text_length(editor_document_text(ev->doc)));

    assert(wsap_dispatch_action(&ide, WSAP_ACT_EDITOR_CANCEL, NULL));
    pc = wsap_cursors_primary_const(&ev->cursors);
    assert(wsap_cursor_empty(*pc));

    assert(wsap_dispatch_action(&ide, WSAP_ACT_EDITOR_MOVE_TO_BEGINNING, NULL));
    assert(wsap_dispatch_action(&ide, WSAP_ACT_EDITOR_ADD_SELECTION_BELOW, NULL));
    assert(ev->cursors.count >= 2u);
    assert(wsap_dispatch_action(&ide, WSAP_ACT_EDITOR_CANCEL, NULL));
    assert(ev->cursors.count == 1u);

    /* Toggles update IDE settings and active view. */
    bool orig_wrap = ide.settings.soft_wrap;
    assert(wsap_dispatch_action(&ide, WSAP_ACT_EDITOR_TOGGLE_SOFT_WRAP, NULL));
    assert(ide.settings.soft_wrap == !orig_wrap);
    assert(ev->soft_wrap == !orig_wrap);

    bool orig_inlay = ide.settings.inlay_hints;
    assert(wsap_dispatch_action(&ide, WSAP_ACT_EDITOR_TOGGLE_INLAY_HINTS, NULL));
    assert(ide.settings.inlay_hints == !orig_inlay);

    uint8_t orig_ln = ide.settings.line_numbers;
    assert(wsap_dispatch_action(&ide, WSAP_ACT_EDITOR_TOGGLE_LINE_NUMBERS, NULL));
    assert(ide.settings.line_numbers == (uint8_t)((orig_ln + 1u) % 3u));

    /* Breakpoint toggle and unset. */
    assert(wsap_dispatch_action(&ide, WSAP_ACT_EDITOR_MOVE_TO_BEGINNING, NULL));
    assert(wsap_dispatch_action(&ide, WSAP_ACT_EDITOR_TOGGLE_BREAKPOINT, NULL));
    assert(wsap_breakpoints_find(&ev->breakpoints, 0u) != NULL);
    assert(wsap_dispatch_action(&ide, WSAP_ACT_DEBUGGER_UNSET_BREAKPOINT, NULL));
    assert(wsap_breakpoints_find(&ev->breakpoints, 0u) == NULL);

    /* Modal open and Cancel close. */
    assert(wsap_dispatch_action(&ide, WSAP_ACT_COMMAND_PALETTE_TOGGLE, NULL));
    assert(ide.modal_kind == WSAP_MODAL_COMMAND_PALETTE);
    assert(wsap_dispatch_action(&ide, WSAP_ACT_EDITOR_CANCEL, NULL));
    assert(ide.modal_kind == WSAP_MODAL_NONE);

    /* Dock toggles and size args. */
    bool orig_left = ide.settings.left_dock_open;
    assert(wsap_dispatch_action(&ide, WSAP_ACT_WORKSPACE_TOGGLE_LEFT_DOCK, NULL));
    assert(ide.settings.left_dock_open == !orig_left);
    ide.active_dock = 0;
    float w0 = ide.settings.left_dock_width;
    assert(wsap_dispatch_action(&ide, WSAP_ACT_WORKSPACE_INCREASE_ACTIVE_DOCK_SIZE, "{\"px\": 25}"));
    assert(ide.settings.left_dock_width >= w0);

    /* Font zoom and reset. */
    float f0 = ide.settings.buffer_font_size;
    assert(wsap_dispatch_action(&ide, WSAP_ACT_ZED_INCREASE_BUFFER_FONT_SIZE, "{\"persist\": false}"));
    assert(ide.settings.buffer_font_size > f0);
    assert(wsap_dispatch_action(&ide, WSAP_ACT_ZED_RESET_BUFFER_FONT_SIZE, "{\"persist\": false}"));
    assert(ide.settings.buffer_font_size == 14.0f);

    /* Tab creation and numeric pane::ActivateItem. */
    assert(wsap_dispatch_action(&ide, WSAP_ACT_WORKSPACE_NEW_FILE, NULL));
    assert(ide.active_pane->tab_count == 2u);
    assert(ide.active_pane->active_index == 1u);
    assert(wsap_dispatch_action(&ide, WSAP_ACT_PANE_ACTIVATE_ITEM, "0"));
    assert(ide.active_pane->active_index == 0u);
    assert(wsap_dispatch_action(&ide, WSAP_ACT_PANE_ACTIVATE_ITEM, "1"));
    assert(ide.active_pane->active_index == 1u);

    /* Search toggles. */
    bool orig_case = ide.search_opts.case_sensitive;
    assert(wsap_dispatch_action(&ide, WSAP_ACT_SEARCH_TOGGLE_CASE_SENSITIVE, NULL));
    assert(ide.search_opts.case_sensitive == !orig_case);

    /* Theme toggle. */
    bool orig_dark = ide.theme->dark;
    assert(wsap_dispatch_action(&ide, WSAP_ACT_THEME_TOGGLE_MODE, NULL));
    assert(ide.theme->dark == !orig_dark);

    wsap_ide_destroy(&ide);
}

int main(void)
{
    char root[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "dispatch");
    test_env_isolate(root);
    test_default_shortcuts(root);
    test_tab_focus(root);
    test_empty_splits();
    test_bottom_dock_focus();
    test_close_during_dispatch();
    test_all_actions_exhaustive(root);
    test_targeted_behavior(root);
    test_temp_dir_remove(root);
    printf("dispatch_test: PASS (%zu actions verified)\n", wsap_action_count());
    return 0;
}
