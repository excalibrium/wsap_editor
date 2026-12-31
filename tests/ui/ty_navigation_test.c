#define _POSIX_C_SOURCE 200809L
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "ide/watcher.h"
#include "ui/dispatch.h"
#include "ui/docking/docking.h"
#include "ui/modals.h"
#include "ui/workspace.h"
#include "../test_support.h"

static void poll_server(wsap_ide *ide)
{
    assert(wsap_lsp_poll(ide->lsp) >= 0);
    if (ide->lsp_aux) assert(wsap_lsp_poll(ide->lsp_aux) >= 0);
    nanosleep(&(struct timespec){ 0, 5000000L }, NULL);
}

static void expect_location(wsap_ide *ide, const char *path, uint64_t offset)
{
    wsap_tab *tab = wsap_ide_active_tab(ide);
    uint64_t actual = wsap_cursors_primary_const(&tab->editor->cursors)->head;
    if (strcmp(tab->path, path) || actual != offset) {
        fprintf(stderr, "Expected %s at byte %llu, got %s at byte %llu (%s)\n",
                path, (unsigned long long)offset, tab->path, (unsigned long long)actual,
                ide->toast_text);
        abort();
    }
}

static void jump_and_return(wsap_ide *ide, wui_tk_surface *surface,
                            const char *from, uint64_t origin, const char *to, uint64_t dest)
{
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    wsap_cursors_set(&ev->cursors, origin, origin);
    expect_location(ide, from, origin);
    for (const char *key = "gd"; *key; key++) {
        wui_tk_ui_event text = wui_tk_ui_event_text(key, 1, 0);
        assert(wui_tk_surface_dispatch(surface, &text));
    }
    for (int i = 0; i < 1000 && wsap_ide_active_editor(ide) == ev; i++) poll_server(ide);
    expect_location(ide, to, dest);

    wui_tk_ui_event back = wui_tk_ui_event_key((wui_tk_key_event){
        .pressed = true, .key = WUI_TK_UI_KEY_CHAR, .text = 'o', .mods = WUI_TK_UI_MOD_CTRL
    }, 0);
    assert(wui_tk_surface_dispatch(surface, &back));
    expect_location(ide, from, origin);
    assert(wui_tk_widget_has_focus(&ev->widget));
}

/* Waits until the file open in the active tab has, or no longer has, errors. */
static bool wait_for_errors(wsap_ide *ide, bool expected, int polls)
{
    for (int i = 0; i < polls; i++) {
        (void)wsap_ide_poll_io(ide);
        const wsap_editor_view *ev = wsap_ide_active_editor(ide);
        if ((editor_diagnostics_count(ev->diagnostics) > 0u) == expected) return true;
        nanosleep(&(struct timespec){ 0, 5000000L }, NULL);
    }
    return false;
}

/* Another program changes a module while the server runs. Both a file that is
 * open and a file that opens later must see the new version. */
static void check_outside_changes(wsap_ide *ide, const char *root)
{
    char user[PATH_MAX], service[PATH_MAX], temporary[PATH_MAX];
    test_path_join(user, sizeof(user), root, "user.py");
    test_path_join(service, sizeof(service), root, "service.py");
    test_path_join(temporary, sizeof(temporary), root, "service.tmp");
    test_write_string(service, "class Service:\n    pass\n");
    test_write_string(user, "from service import Service\n\nService().run()\n");
    assert(wsap_ide_open_file(ide, user, 1, 1));
    assert(wait_for_errors(ide, true, 600));

    test_write_string(service, "class Service:\n    def run(self) -> None: ...\n");
    assert(wait_for_errors(ide, false, 600));

    /* Many editors save by replacing the file. */
    test_write_string(temporary, "class Service:\n    pass\n");
    assert(rename(temporary, service) == 0);
    assert(wait_for_errors(ide, true, 600));

    assert(wsap_dispatch_action(ide, WSAP_ACT_PANE_CLOSE_ACTIVE_ITEM, NULL));
    test_write_string(service, "class Service:\n    def run(self) -> None: ...\n");
    for (int i = 0; i < 100; i++) {
        (void)wsap_ide_poll_io(ide);
        nanosleep(&(struct timespec){ 0, 5000000L }, NULL);
    }
    assert(wsap_ide_open_file(ide, user, 1, 1));
    assert(!wait_for_errors(ide, true, 200));

    assert(unlink(service) == 0);
    assert(wait_for_errors(ide, true, 600));
}

static void check_workspace_reports(wsap_ide *ide, const char *root)
{
    char closed[PATH_MAX];
    test_path_join(closed, sizeof(closed), root, "closed.py");
    test_write_string(closed, "value: int = 'oops'\n");
    const wsap_tab *before = wsap_ide_active_tab(ide);
    assert(!ide->workspace_checks);
    assert(wsap_dispatch_action(ide, WSAP_ACT_DIAGNOSTICS_CHECK_WORKSPACE, NULL));
    assert(ide->workspace_checks);
    int dock = wsap_ide_dock_of_panel(ide, WSAP_PANEL_PROBLEMS);
    assert(dock >= 0 && wsap_dock_is_open(ide, dock));
    assert(ide->dock_active_panel[dock] == WSAP_PANEL_PROBLEMS);
    for (int i = 0; i < 1200 && !ide->problems.counts[EDITOR_SEVERITY_ERROR]; ++i) {
        wsap_ide_poll_io(ide);
        nanosleep(&(struct timespec){0, 5000000L}, NULL);
    }
    assert(ide->problems.counts[EDITOR_SEVERITY_ERROR] == 1);
    assert(before == wsap_ide_active_tab(ide));
    assert(!wsap_ide_find_editor_tab(ide, closed, NULL));
    test_write_string(closed, "value: int = 1\n");
    for (int i = 0; i < 600 && ide->problems.counts[EDITOR_SEVERITY_ERROR]; ++i) {
        wsap_ide_poll_io(ide);
        nanosleep(&(struct timespec){0, 5000000L}, NULL);
    }
    assert(!ide->problems.counts[EDITOR_SEVERITY_ERROR]);
    test_write_string(closed, "value: int = 'again'\n");
    for (int i = 0; i < 1200 && !ide->problems.counts[EDITOR_SEVERITY_ERROR]; ++i) {
        wsap_ide_poll_io(ide);
        nanosleep(&(struct timespec){0, 5000000L}, NULL);
    }
    assert(ide->problems.counts[EDITOR_SEVERITY_ERROR] == 1);
    assert(wsap_dispatch_action(ide, WSAP_ACT_DIAGNOSTICS_STOP_WORKSPACE_CHECKS, NULL));
    assert(!ide->workspace_checks && !ide->workspace_check_due_ms);
    assert(!ide->problems.counts[EDITOR_SEVERITY_ERROR]);
    assert(unlink(closed) == 0);
}

static void check_auto_import(wsap_ide *ide, const char *root)
{
    char path[PATH_MAX];
    test_path_join(path, sizeof(path), root, "auto_import.py");
    const char *source = "file = Pat";
    test_write_string(path, source);
    wsap_tab *tab = wsap_ide_open_file(ide, path, 1, 1);
    assert(tab);
    wsap_editor_view *ev = tab->editor;
    wui_tk_ui_event append = wui_tk_ui_event_text("A", 1, 0);
    assert(wui_tk_widget_event(&ev->widget, &append));
    assert(wsap_cursors_primary_const(&ev->cursors)->head == strlen(source));
    wsap_dispatch_trigger_completion(ide, 0, true);
    for (int i = 0; i < 1600 && !ev->popup_visible; ++i) poll_server(ide);
    assert(ev->popup_visible && ev->popup_mode == WSAP_POPUP_COMPLETIONS);
    size_t i;
    for (i = 0; i < ev->popup_filtered_count; ++i) {
        const struct wsap_popup_item *item = &ev->popup_items[ev->popup_filtered[i]];
        if (!strcmp(item->label, "Path") && strstr(item->detail, "pathlib")) break;
    }
    assert(i < ev->popup_filtered_count);
    ev->popup_selected = i;
    assert(wsap_editor_view_popup_accept(ev, false));
    char *text = editor_text_dup(editor_document_text(ev->doc), NULL);
    assert(!strcmp(text, "from pathlib import Path\nfile = Path"));
    assert(wsap_cursors_primary_const(&ev->cursors)->head == strlen(text));
    free(text);
    assert(editor_document_undo(ev->doc, NULL));
    text = editor_text_dup(editor_document_text(ev->doc), NULL);
    assert(!strcmp(text, source));
    free(text);
    assert(wsap_dispatch_action(ide, WSAP_ACT_PANE_CLOSE_ACTIVE_ITEM, NULL));
    assert(unlink(path) == 0);
}

int main(void)
{
    char root[PATH_MAX], base[PATH_MAX], child[PATH_MAX], main_py[PATH_MAX], ty_toml[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "ty-navigation");
    test_env_isolate(root);
    /* In-tree build directories fall under the repository's .gitignore, so ty
     * ignores temp workspaces created under build/ unless ignore files are off. */
    test_path_join(ty_toml, sizeof(ty_toml), root, "ty.toml");
    test_write_string(ty_toml, "[src]\nrespect-ignore-files = false\n");
    test_path_join(base, sizeof(base), root, "base.py");
    test_path_join(child, sizeof(child), root, "message.py");
    test_path_join(main_py, sizeof(main_py), root, "main.py");
    const char *base_src =
        "from abc import ABC, abstractmethod\n\n"
        "class BaseAbstractClass(ABC):\n"
        "    @abstractmethod\n"
        "    def render(self) -> str: ...\n\n"
        "    def describe(self) -> str:\n"
        "        return self.render()\n";
    const char *child_src =
        "from base import BaseAbstractClass\n\n"
        "class Message(BaseAbstractClass):\n"
        "    def render(self) -> str:\n"
        "        return 'hello'\n";
    const char *main_src =
        "from message import Message\n"
        "from base import BaseAbstractClass\n\n"
        "def show(item: BaseAbstractClass) -> str:\n"
        "    return item.render()\n\n"
        "message = Message()\n"
        "message.describe()\n"
        "message.render()\n";
    test_write_string(base, base_src);
    test_write_string(child, child_src);
    test_write_string(main_py, main_src);

    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.vim_mode = true;
    ide.settings.lsp_enabled = true;
    assert(wsap_project_add_root(ide.project, root));
    /* Opening a folder in the window also starts its watcher. */
    assert(wsap_watcher_add_root(ide.watcher, root));
    wsap_ide_build_ui(&ide);
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    assert(wui_tk_surface_set_root(&surface, ide.ui_root));
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(1280, 720));
    assert(wsap_ide_open_file(&ide, child, 1, 1));
    assert(ide.lsp && ide.lsp_name && !strcmp(ide.lsp_name, "ty"));
    for (int i = 0; i < 1000 && !ide.lsp_initialized; i++) poll_server(&ide);
    assert(ide.lsp_initialized);

    /* Inheritance, then an abstract method, an inherited method, and an override. */
    jump_and_return(&ide, &surface, child, strstr(child_src, "(Base") + 3 - child_src,
                    base, strstr(base_src, "BaseAbstractClass") - base_src);
    assert(wsap_ide_open_file(&ide, main_py, 1, 1));
    jump_and_return(&ide, &surface, main_py, strstr(main_src, "item.render") + 6 - main_src,
                    base, strstr(base_src, "render") - base_src);
    jump_and_return(&ide, &surface, main_py, strstr(main_src, "describe") + 1 - main_src,
                    base, strstr(base_src, "describe") - base_src);
    jump_and_return(&ide, &surface, main_py, strstr(main_src, "message.render") + 9 - main_src,
                    child, strstr(child_src, "render") - child_src);

    /* g followed by uppercase A opens references for the class across files. */
    uint64_t at = strstr(main_src, "Message()") - main_src;
    wsap_cursors_set(&wsap_ide_active_editor(&ide)->cursors, at, at);
    for (const char *key = "gA"; *key; ++key) {
        wui_tk_ui_event event = wui_tk_ui_event_text(key, 1, 0);
        assert(wui_tk_surface_dispatch(&surface, &event));
    }
    for (int i = 0; i < 1000 && ide.modal_kind != WSAP_MODAL_REFERENCES; ++i) poll_server(&ide);
    assert(ide.modal_kind == WSAP_MODAL_REFERENCES);
    bool definition = false, call = false;
    for (size_t i = 0; i < ide.picker_count; ++i) {
        const char *row = ide.picker_items[i].label;
        if (strstr(row, "message.py:3:")) definition = true;
        if (strstr(row, "main.py:7:")) call = true;
    }
    assert(definition && call);
    wsap_modals_close(&ide);
    check_workspace_reports(&ide, root);
    check_outside_changes(&ide, root);
    check_auto_import(&ide, root);

    assert(wui_tk_surface_finish(&surface));
    wsap_ide_destroy(&ide);

    /* A check from the project tree starts the server with no Python tabs. */
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = true;
    wsap_ide_build_ui(&ide);
    assert(unlink(child) == 0 && unlink(main_py) == 0);
    char user[PATH_MAX];
    test_path_join(user, sizeof(user), root, "user.py");
    assert(unlink(user) == 0);
    wsap_ide_open_folder(&ide, root);
    check_workspace_reports(&ide, root);

    /* A configured task can supply project problems with LSP disabled. */
    wsap_ide_set_lsp_enabled(&ide, false);
    char task_path[PATH_MAX];
    test_path_join(task_path, sizeof(task_path), root, "tasks.json");
    test_write_string(task_path, "[{\"command\":\"ty\",\"args\":[\"check\",\"--output-format\","
                                 "\"concise\"],\"problem_matcher\":\"file:line\"}]");
    size_t idx = ide.tasks.count;
    assert(wsap_tasks_load_file(&ide.tasks, task_path));
    test_write_string(user, "x: int = 'bad'\n");
    for (int n = 0; n < 2; ++n) {
        assert(wsap_ide_run_task(&ide, idx));
        for (int i = 0; i < 1200 && ide.checker; ++i) {
            wsap_ide_poll_io(&ide);
            nanosleep(&(struct timespec){0, 5000000L}, NULL);
        }
        assert(!ide.checker && ide.checker_batch == (uint64_t)n + 1);
        assert(ide.problems.counts[EDITOR_SEVERITY_ERROR] == (n == 0 ? 1u : 0u));
        test_write_string(user, "x: int = 0\n");
    }
    wsap_ide_destroy(&ide);
    test_temp_dir_remove(root);
    puts("PASS: ty navigation");
    return 0;
}
