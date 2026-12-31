#define _XOPEN_SOURCE 700

#include "ui/python.h"
#include "ui/python_console.h"
#include "ide/python.h"
#include "ide/pytest.h"
#include "platform/clock.h"
#include "platform/path.h"
#include "ui/modals.h"
#include "ui/panels.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool wsap_python_source(const wsap_tab *tab)
{
    return tab && tab->kind == WSAP_ITEM_EDITOR && tab->path && *tab->path && tab->editor &&
           tab->editor->syntax && wsap_syntax_lang(tab->editor->syntax) == WSAP_LANG_PYTHON;
}

static char *source_root(const wsap_ide *ide, const char *path)
{
    const char *root = wsap_project_root_for_path(ide->project, path);
    if (root) return strdup(root);
    char *dir = realpath(path, NULL);
    char *slash = dir ? strrchr(dir, '/') : NULL;
    if (!slash) {
        free(dir);
        return NULL;
    }
    if (slash == dir || (wsap_drive_path(dir) && slash == dir + 2)) ++slash;
    *slash = '\0';
    return dir;
}

struct trust_request {
    wsap_ide *ide;
    uint64_t tab, revision;
    wsap_action_id action;
    char *root;
    struct wsap_cursor selection;
};

static void confirm_python(enum wsap_dirty_choice choice, void *data)
{
    struct trust_request *request = data;
    wsap_ide *ide = request->ide;
    if (choice == WSAP_DIRTY_SAVE) {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        char *root = wsap_python_source(tab) ? source_root(ide, tab->path) : NULL;
        const struct wsap_cursor *cursor = root ? wsap_cursors_primary_const(&tab->editor->cursors) : NULL;
        if (!root || strcmp(root, request->root) || request->tab != tab->id ||
            request->revision != editor_document_revision(tab->editor->doc) ||
            (request->action == WSAP_ACT_PYTHON_RUN_SELECTION && (!cursor ||
             cursor->anchor != request->selection.anchor || cursor->head != request->selection.head))) {
            wsap_ide_show_toast(ide, "Source changed. Run the command again.", NULL);
        } else if (wsap_settings_add_trusted_path(&ide->settings, root)) {
            wsap_ide_reload_project_configs(ide);
            if (!wsap_ide_save_settings(ide))
                wsap_ide_show_toast(ide, "This folder is trusted for the current session", NULL);
            wsap_python_action(ide, request->action);
        }
        free(root);
    }
    free(request->root);
    free(request);
}

static bool save_source(wsap_ide *ide, wsap_tab *tab)
{
    if (tab->disk_conflict) {
        wsap_ide_show_toast(ide, "Resolve the file conflict before running Python", NULL);
        return false;
    }
    return !editor_document_modified(tab->editor->doc) || wsap_ide_save_tab(ide, tab, false);
}

static bool run_file(wsap_ide *ide, const char *root, const char *python,
                     const char *path, const char *venv)
{
    const char *name = strrchr(path, '/');
    char title[64];
    snprintf(title, sizeof(title), "Run  %.56s", name ? name + 1 : path);
    char *env[3];
    if (!wsap_python_environment(venv, env)) return false;
    const char *args[] = {python, "-u", path, NULL};
    struct wsap_term *term = wsap_ide_start_program(ide, root, title, args, (const char *const *)env);
    free(env[0]);
    free(env[1]);
    if (!term) return false;
    uint64_t tab = wsap_ide_active_tab(ide)->id;
    ide->dock_terms[ide->dock_term_active].run_source_tab = tab;
    for (size_t i = 0; i + 1 < ide->dock_term_count; ++i) {
        wsap_dock_terminal *old = &ide->dock_terms[i];
        if (old->run_source_tab == tab && !old->split_term && old->term->exited) {
            wsap_ide_close_dock_terminal(ide, i);
            break;
        }
    }
    return true;
}

static void refresh_tests(wsap_ide *ide)
{
    ide->tests_dirty = false;
    wsap_panels_rebuild_for(ide, WSAP_PANEL_TESTS);
}

void wsap_python_clear_tests(wsap_ide *ide)
{
    if (!ide->tests) return;
    wsap_pytest_free(ide->tests);
    ide->tests = NULL;
    ide->test_selected = 0;
    refresh_tests(ide);
}

bool wsap_python_poll_tests(wsap_ide *ide)
{
    struct wsap_pytest *run = ide->tests;
    if (!run || !run->io) return false;
    size_t previous = run->count;
    if (wsap_pytest_poll(run)) {
        ide->tests_dirty = true;
        if (ide->test_selected == SIZE_MAX && run->failed) {
            for (size_t i = previous; i < run->count; ++i)
                if (run->items[i].status == WSAP_TEST_FAILED) {
                    ide->test_selected = i;
                    break;
                }
        }
    }
    if (!ide->tests_dirty) return false;
    /* Batch progress while a fast test suite writes many small reports. */
    uint64_t now = wsap_clock_ns() / 1000000u;
    if (run->io && now - ide->tests_last_refresh_ms < 50) return false;
    ide->tests_last_refresh_ms = now;
    refresh_tests(ide);
    return true;
}

static void start_tests(wsap_ide *ide, const char *root, const char *python, const char *path,
                        const char *venv, uint32_t line, bool rerun)
{
    struct wsap_pytest *run = wsap_pytest_start(root, path, python, venv, line,
                                               rerun ? ide->tests : NULL);
    if (!run) {
        wsap_ide_show_toast(ide, "Could not start pytest with the selected interpreter", NULL);
        return;
    }
    wsap_pytest_free(ide->tests);
    ide->tests = run;
    ide->test_selected = SIZE_MAX;
    ide->tests_dirty = false;
    ide->tests_last_refresh_ms = 0;
    wsap_ide_activate_dock_panel(ide, WSAP_PANEL_TESTS);
}

static void execute(wsap_ide *ide, wsap_action_id action, wsap_tab *tab,
                    const char *root, const char *path)
{
    const char *project = wsap_project_root_for_path(ide->project, path);
    const char *preference = wsap_settings_python_venv(&ide->settings, project);
    char *venv = preference && *preference ? wsap_python_normalize_venv(preference)
                                          : wsap_python_detect_venv(root, path, NULL);
    char *python = preference && *preference && !venv ? NULL : wsap_python_interpreter(venv);
    if (!python) {
        wsap_ide_show_toast(ide, "Python not found. Select a Python interpreter.", NULL);
    } else if (action == WSAP_ACT_PYTHON_RUN_SELECTION || action == WSAP_ACT_PYTHON_SHOW_CONSOLE) {
        wsap_python_open_console(ide, root, python, venv, action == WSAP_ACT_PYTHON_RUN_SELECTION ? tab : NULL);
    } else if (!tab || save_source(ide, tab)) {
        switch (action) {
        case WSAP_ACT_PYTHON_DEBUG_FILE:
            if (wsap_dap_start_python(ide->dap, python, path, root)) {
                wsap_ide_activate_dock_panel(ide, WSAP_PANEL_DEBUG);
                wsap_panels_rebuild_for(ide, WSAP_PANEL_DEBUG);
            } else {
                wsap_ide_show_toast(ide, "Could not start debugpy with the selected interpreter", NULL);
            }
            break;
        case WSAP_ACT_PYTHON_RUN_FILE:
            if (!run_file(ide, root, python, path, venv))
                wsap_ide_show_toast(ide, "Could not run the Python file", NULL);
            break;
        case WSAP_ACT_PYTHON_RUN_TEST_AT_CURSOR:
        case WSAP_ACT_PYTHON_RUN_TESTS_IN_FILE:
        case WSAP_ACT_PYTHON_RERUN_FAILED_TESTS: {
            uint32_t line = action == WSAP_ACT_PYTHON_RUN_TEST_AT_CURSOR
                          ? wsap_editor_view_cursor_line(tab->editor) + 1 : 0;
            start_tests(ide, root, python, path, venv, line,
                        action == WSAP_ACT_PYTHON_RERUN_FAILED_TESTS);
            break;
        }
        default: break;
        }
    }
    free(python);
    free(venv);
}

static void rerun_failures(wsap_ide *ide)
{
    const struct wsap_pytest *run = ide->tests;
    if (!run || !run->failed) {
        wsap_ide_show_toast(ide, "No failed tests to rerun", NULL);
        return;
    }
    char *path = realpath(run->path, NULL);
    char *root = path ? source_root(ide, path) : NULL;
    if (!root || strcmp(root, run->root) || !wsap_settings_is_path_trusted(&ide->settings, root)) {
        wsap_ide_show_toast(ide, "Open the test file in a trusted folder and run it again", NULL);
    } else {
        wsap_pane *pane;
        size_t index;
        wsap_tab *tab = wsap_ide_last_file_tab(ide, path, &pane, &index) ? pane->tabs[index] : NULL;
        if (!tab || wsap_python_source(tab))
            execute(ide, WSAP_ACT_PYTHON_RERUN_FAILED_TESTS, tab, root, path);
    }
    free(root);
    free(path);
}

void wsap_python_action(wsap_ide *ide, wsap_action_id action)
{
    if (action == WSAP_ACT_PYTHON_CLEAR_CONSOLE || action == WSAP_ACT_PYTHON_CLOSE_CONSOLE ||
        action == WSAP_ACT_PYTHON_INTERRUPT_CONSOLE) {
        wsap_python_console_action(ide, action);
        return;
    }
    if (action == WSAP_ACT_PYTHON_SHOW_TESTS) {
        wsap_ide_focus_dock_panel(ide, WSAP_PANEL_TESTS);
        return;
    }
    if (action == WSAP_ACT_PYTHON_STOP_TESTS) {
        if (ide->tests && ide->tests->io) {
            wsap_pytest_cancel(ide->tests);
            refresh_tests(ide);
        }
        return;
    }
    if (ide->tests && ide->tests->io && (action == WSAP_ACT_PYTHON_RUN_TEST_AT_CURSOR ||
        action == WSAP_ACT_PYTHON_RUN_TESTS_IN_FILE || action == WSAP_ACT_PYTHON_RERUN_FAILED_TESTS)) {
        wsap_ide_show_toast(ide, "Stop the current test run first", NULL);
        return;
    }
    if (action == WSAP_ACT_PYTHON_RERUN_FAILED_TESTS) {
        rerun_failures(ide);
        return;
    }
    wsap_tab *tab = wsap_ide_active_tab(ide);
    if (!wsap_python_source(tab)) {
        if (action == WSAP_ACT_PYTHON_SHOW_CONSOLE && ide->console_count) {
            wsap_ide_focus_dock_panel(ide, WSAP_PANEL_PYTHON);
            return;
        }
        wsap_ide_show_toast(ide, "Open a saved Python source file first", NULL);
        return;
    }
    char *root = source_root(ide, tab->path);
    if (!root) {
        wsap_ide_show_toast(ide, "Could not locate the Python project", NULL);
        return;
    }
    if (!wsap_settings_is_path_trusted(&ide->settings, root)) {
        struct trust_request *request = malloc(sizeof(*request));
        if (!request) {
            free(root);
            return;
        }
        *request = (struct trust_request){
            .ide = ide, .tab = tab->id, .revision = editor_document_revision(tab->editor->doc),
            .action = action, .root = root,
        };
        const struct wsap_cursor *cursor = wsap_cursors_primary_const(&tab->editor->cursors);
        if (cursor) request->selection = *cursor;
        char message[PATH_MAX + 128];
        snprintf(message, sizeof(message), "Allow code execution, tasks, and debug configurations in %s?", root);
        wsap_modals_confirm_overwrite(ide, "Trust this folder?", message, "Trust and Run",
                                      confirm_python, request);
        return;
    }

    execute(ide, action, tab, root, tab->path);
    free(root);
}

bool wsap_debug_rerun(wsap_ide *ide)
{
    const wsap_dap_config *launch = wsap_dap_python_launch(ide->dap);
    if (launch) {
        if (!wsap_settings_is_path_trusted(&ide->settings, launch->cwd)) {
            wsap_ide_show_toast(ide, "Trust the project before restarting Python", NULL);
            return false;
        }
        wsap_pane *pane;
        size_t index;
        if (wsap_ide_last_file_tab(ide, launch->program, &pane, &index) &&
            !save_source(ide, pane->tabs[index])) return false;
    }
    return wsap_dap_rerun(ide->dap);
}
