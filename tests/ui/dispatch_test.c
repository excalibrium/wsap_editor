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

#define SCRATCH_ROOT "/mnt/HDD/GitHub/guistuff/.scratch/wsap-editor-tests/dispatch"

static void ensure_dir(const char *path)
{
    char buf[512];
    snprintf(buf, sizeof(buf), "%s", path);
    for (char *p = buf + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(buf, 0755);
            *p = '/';
        }
    }
    mkdir(buf, 0755);
}

static void write_sample_file(const char *path)
{
    FILE *f = fopen(path, "wb");
    assert(f != NULL);
    const char *sample =
        "int add(int a, int b) {\n"
        "    int sum = a + b;\n"
        "    return sum;\n"
        "}\n"
        "\n"
        "int main(void) {\n"
        "    return add(1, 2);\n"
        "}\n";
    size_t n = fwrite(sample, 1u, strlen(sample), f);
    assert(n == strlen(sample));
    fclose(f);
}

static void test_all_actions_exhaustive(void)
{
    ensure_dir(SCRATCH_ROOT "/config");
    ensure_dir(SCRATCH_ROOT "/data");
    ensure_dir(SCRATCH_ROOT "/home");

    assert(setenv("XDG_CONFIG_HOME", SCRATCH_ROOT "/config", 1) == 0);
    assert(setenv("XDG_DATA_HOME", SCRATCH_ROOT "/data", 1) == 0);
    assert(setenv("HOME", SCRATCH_ROOT "/home", 1) == 0);

    const char *sample_path = SCRATCH_ROOT "/sample.c";
    write_sample_file(sample_path);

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

static void test_targeted_behavior(void)
{
    const char *sample_path = SCRATCH_ROOT "/behavior.c";
    write_sample_file(sample_path);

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
    test_all_actions_exhaustive();
    test_targeted_behavior();
    printf("dispatch_test: PASS (%zu actions verified)\n", wsap_action_count());
    return 0;
}
