#define _POSIX_C_SOURCE 200809L

#include <assert.h>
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

static void press_key(wsap_editor_view *view, wui_tk_ui_key key, uint32_t text, uint32_t mods)
{
    wui_tk_ui_event event = wui_tk_ui_event_key((wui_tk_key_event){
        .key = key, .text = text, .mods = mods, .pressed = true,
    }, 0);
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

#ifdef __APPLE__
    const uint32_t accel = WUI_TK_UI_MOD_SUPER;
#else
    const uint32_t accel = WUI_TK_UI_MOD_CTRL;
#endif
    bool open = ide.settings.bottom_dock_open;
    press_key(view, WUI_TK_UI_KEY_CHAR, 'j', accel);
    assert(ide.settings.bottom_dock_open == !open);
    press_key(view, WUI_TK_UI_KEY_CHAR, 'p', accel);
    assert(ide.modal_kind == WSAP_MODAL_FILE_FINDER);
    wsap_ide_destroy(&ide);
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
#ifdef __APPLE__
    press_key(tab->editor, WUI_TK_UI_KEY_CHAR, 'w', WUI_TK_UI_MOD_SUPER);
#else
    press_key(tab->editor, WUI_TK_UI_KEY_CHAR, 'w', WUI_TK_UI_MOD_CTRL);
#endif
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
    test_close_during_dispatch();
    test_all_actions_exhaustive(root);
    test_targeted_behavior(root);
    test_temp_dir_remove(root);
    printf("dispatch_test: PASS (%zu actions verified)\n", wsap_action_count());
    return 0;
}
