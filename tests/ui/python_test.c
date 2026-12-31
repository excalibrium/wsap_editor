#define _XOPEN_SOURCE 700
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "ide/python.h"
#include "ui/dispatch.h"
#include "ui/modals.h"
#include "ui/panels.h"
#include "ui/workspace.h"
#include "../test_support.h"

#include <assert.h>
#include <time.h>

static void prompt(wsap_ide *ide, wsap_action_id action, const char *text)
{
    assert(wsap_dispatch_action(ide, action, NULL));
    assert(ide->modal_kind == WSAP_MODAL_PROMPT);
    if (ide->modal_input) wui_tk_input_set_text(ide->modal_input, text);
    else snprintf(ide->modal_query, sizeof(ide->modal_query), "%s", text);
    assert(wsap_modals_confirm(ide, false));
}

static void tick(wsap_ide *ide, unsigned i)
{
    if (i > 8000) {
        for (size_t j = 0; j < wsap_dap_console_count(ide->dap); j++)
            fprintf(stderr, "%s\n", wsap_dap_console_get(ide->dap, j));
        assert(0 && "debugger timed out");
    }
    wsap_ide_poll_io(ide);
    nanosleep(&(struct timespec){0, 1000000L}, NULL);
}

static size_t find_variable(wsap_ide *ide, const char *name)
{
    size_t count;
    const wsap_dap_variable *vars = wsap_dap_variables(ide->dap, &count);
    for (size_t i = 0; i < count; ++i)
        if (vars[i].name && !strcmp(vars[i].name, name)) return i;
    return SIZE_MAX;
}

static void test_debugger(wsap_ide *ide, const char *root)
{
    char program[PATH_MAX], module[PATH_MAX];
    test_path_join(program, sizeof(program), root, "program.py");
    test_path_join(module, sizeof(module), root, "values.py");
    test_write_string(program, "import values\nvalues.calculate()\n");
    test_write_string(module, "def calculate():\n    items = [10, 20]\n"
                              "    for n in items:\n        print(n)\n");
    wsap_tab *source = wsap_ide_open_file(ide, module, 4, 1);
    assert(source && source->editor->on_breakpoint_toggle);
    prompt(ide, WSAP_ACT_EDITOR_EDIT_BREAKPOINT_CONDITION, "n == 20");
    prompt(ide, WSAP_ACT_EDITOR_EDIT_LOG_BREAKPOINT, "n={n}");
    struct wsap_breakpoints *points = &source->editor->breakpoints;
    assert(points->count == 1 && points->items[0].line == 3);
    assert(!strcmp(points->items[0].condition, "n == 20"));
    assert(!strcmp(points->items[0].log_message, "n={n}"));
    prompt(ide, WSAP_ACT_EDITOR_EDIT_LOG_BREAKPOINT, "");
    assert(!points->items[0].log_message[0]);
    assert(wsap_dispatch_action(ide, WSAP_ACT_DEBUGGER_TOGGLE_ENABLE_BREAKPOINT, NULL));
    assert(!points->items[0].enabled);
    assert(wsap_dispatch_action(ide, WSAP_ACT_DEBUGGER_TOGGLE_ENABLE_BREAKPOINT, NULL));
    assert(points->items[0].enabled);
    assert(wsap_ide_open_file(ide, program, 1, 1));
    const char *python = getenv("WSAP_TEST_PYTHON");
    if (!python || !*python) return;
    assert(wsap_dap_add_watch(ide->dap, "n + 2"));
    assert(wsap_dap_start_python(ide->dap, python, program, root));
    wsap_ide_activate_dock_panel(ide, WSAP_PANEL_DEBUG);
    for (unsigned i = 0; find_variable(ide, "items") == SIZE_MAX || !wsap_dap_watch_result(ide->dap, 0); ++i)
        tick(ide, i);
    assert(!strcmp(wsap_dap_watch_result(ide->dap, 0), "22"));
    wsap_context_env env;
    wsap_ctx_kv kv[8];
    wsap_ide_fill_context(ide, NULL, NULL, kv, 8, NULL, &env);
    wsap_key_match match;
    assert(wsap_keymap_resolve(ide->keymap, NULL, 0, &(wsap_keystroke){.key_kind = WSAP_KEY_F5},
                               &env, &match, NULL, 0, NULL) == WSAP_KEY_MATCH);
    assert(match.action_id == WSAP_ACT_DEBUGGER_CONTINUE);
    assert(wsap_ide_active_tab(ide) == source && source->editor->debug_line == 4);
    int64_t parent = wsap_dap_variables_ref(ide->dap);
    ide->var_selected = find_variable(ide, "items");
    assert(wsap_dispatch_action(ide, WSAP_ACT_VARIABLE_LIST_EXPAND_SELECTED_ENTRY, NULL));
    assert(wsap_dap_variables_ref(ide->dap) != parent);
    for (unsigned i = 0; find_variable(ide, "0") == SIZE_MAX; ++i) tick(ide, i);
    assert(wsap_dispatch_action(ide, WSAP_ACT_VARIABLE_LIST_COLLAPSE_SELECTED_ENTRY, NULL));
    assert(wsap_dap_variables_ref(ide->dap) == parent);
    for (unsigned i = 0; find_variable(ide, "items") == SIZE_MAX; ++i) tick(ide, i);
    assert(wsap_dispatch_action(ide, WSAP_ACT_DEBUGGER_CONTINUE, NULL));
    for (unsigned i = 0; wsap_dap_get_state(ide->dap) != WSAP_DAP_EXITED; ++i) tick(ide, i);
    assert(!source->editor->debug_line && !wsap_dap_exit_code(ide->dap));
}

int main(void)
{
    char root[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "python");
    test_env_isolate(root);
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;
    char a[PATH_MAX], b[PATH_MAX], path[PATH_MAX];
    test_path_join(a, sizeof(a), root, "First Project");
    test_path_join(b, sizeof(b), root, "Second Project");
    test_mkdir_p(a);
    test_mkdir_p(b);
    wsap_ide_open_folder(&ide, a);
    wsap_ide_open_folder(&ide, b);
    test_debugger(&ide, a);
    const char *python = getenv("WSAP_TEST_PYTHON");
    if (python && *python) {
        char *venv = wsap_python_normalize_venv(python);
        if (venv) {
            wsap_ide_set_python_venv(&ide, venv);
            assert(!strcmp(wsap_ide_active_python_venv(&ide), venv));
            assert(!strcmp(wsap_ide_python_root(&ide), a));
            test_path_join(path, sizeof(path), b, "other.py");
            test_write_string(path, "x = 1\\n");
            assert(wsap_ide_open_file(&ide, path, 1, 1));
            assert(!strcmp(wsap_ide_python_root(&ide), b));
            assert(!wsap_settings_python_venv(&ide.settings, b));
            assert(!strcmp(wsap_settings_python_venv(&ide.settings, a), venv));
            assert(!ide.lsp);
            free(venv);
        }
    }
    wsap_ide_destroy(&ide);
    test_temp_dir_remove(root);
    return 0;
}
