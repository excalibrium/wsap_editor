#define _XOPEN_SOURCE 700

#include "ui/python.h"
#include "ide/python.h"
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
};

static void confirm_python(enum wsap_dirty_choice choice, void *data)
{
    struct trust_request *request = data;
    wsap_ide *ide = request->ide;
    if (choice == WSAP_DIRTY_SAVE) {
        wsap_tab *tab = wsap_ide_active_tab(ide);
        char *root = wsap_python_source(tab) ? source_root(ide, tab->path) : NULL;
        if (!root || strcmp(root, request->root) || request->tab != tab->id ||
            request->revision != editor_document_revision(tab->editor->doc)) {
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

void wsap_python_action(wsap_ide *ide, wsap_action_id action)
{
    wsap_tab *tab = wsap_ide_active_tab(ide);
    if (!wsap_python_source(tab)) {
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
        *request = (struct trust_request){ide, tab->id, editor_document_revision(tab->editor->doc),
                                          action, root};
        char message[PATH_MAX + 128];
        snprintf(message, sizeof(message), "Allow code execution, tasks, and debug configurations in %s?", root);
        wsap_modals_confirm_overwrite(ide, "Trust this folder?", message, "Trust and Run",
                                      confirm_python, request);
        return;
    }

    const char *preference = wsap_settings_python_venv(&ide->settings, wsap_ide_python_root(ide));
    char *venv = preference && *preference ? wsap_python_normalize_venv(preference)
                                          : wsap_python_detect_venv(root, tab->path, NULL);
    char *python = preference && *preference && !venv ? NULL : wsap_python_interpreter(venv);
    if (!python) {
        wsap_ide_show_toast(ide, "Python not found. Select a Python interpreter.", NULL);
    } else if (save_source(ide, tab)) {
        if (action == WSAP_ACT_PYTHON_DEBUG_FILE) {
            if (wsap_dap_start_python(ide->dap, python, tab->path, root)) {
                wsap_ide_activate_dock_panel(ide, WSAP_PANEL_DEBUG);
                wsap_panels_rebuild_for(ide, WSAP_PANEL_DEBUG);
            } else {
                wsap_ide_show_toast(ide, "Could not start debugpy with the selected interpreter", NULL);
            }
        } else if (!run_file(ide, root, python, tab->path, venv)) {
            wsap_ide_show_toast(ide, "Could not run the Python file", NULL);
        }
    }
    free(python);
    free(venv);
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
