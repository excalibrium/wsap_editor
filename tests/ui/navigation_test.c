#define _POSIX_C_SOURCE 200809L
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "editor/syntax.h"
#include "ide/lsp/lsp.h"
#include "ui/dispatch.h"
#include "ui/modals.h"
#include "ui/panels.h"
#include "../test_support.h"

static uint64_t caret(const wsap_tab *tab)
{
    return wsap_cursors_primary_const(&tab->editor->cursors)->head;
}

static void test_split_history(wsap_ide *ide, const char *first, const char *second)
{
    wsap_tab *a = wsap_ide_open_file(ide, first, 1, 1);
    assert(a && editor_document_insert(a->editor->doc, 0, "local ", 6));
    wsap_cursors_set(&a->editor->cursors, 7, 7);
    wsap_pane *left = ide->active_pane;
    wsap_ide_split_pane(ide, WSAP_SPLIT_HORIZONTAL, false);
    wsap_pane *right = ide->active_pane;
    wsap_tab *b = wsap_ide_open_file(ide, second, 2, 2);
    assert(b && left != right);
    wsap_cursors_set(&b->editor->cursors, 6, 6);
    size_t count = right->tab_count;
    assert(wsap_dispatch_action(ide, WSAP_ACT_PANE_GO_BACK, NULL));
    assert(ide->active_pane == left && wsap_ide_active_tab(ide) == a);
    assert(wui_tk_widget_has_focus(&a->editor->widget));
    assert(caret(a) == 7 && editor_document_modified(a->editor->doc));
    assert(right->tab_count == count);
    assert(wsap_dispatch_action(ide, WSAP_ACT_PANE_GO_FORWARD, NULL));
    assert(ide->active_pane == right && wsap_ide_active_tab(ide) == b && caret(b) == 6);
    assert(wui_tk_widget_has_focus(&b->editor->widget));
}

static void test_go_to_line(wsap_ide *ide, const char *first)
{
    wsap_tab *a = wsap_ide_open_file(ide, first, 1, 2);
    assert(a && caret(a) == 1);
    wsap_modals_open(ide, WSAP_MODAL_GO_TO_LINE);
    strcpy(ide->modal_query, "2:3");
    assert(wsap_modals_confirm(ide, false));
    assert(caret(a) == 6);
    assert(wsap_dispatch_action(ide, WSAP_ACT_PANE_GO_BACK, NULL));
    assert(wsap_ide_active_tab(ide) == a && caret(a) == 1);
    assert(wsap_dispatch_action(ide, WSAP_ACT_PANE_GO_FORWARD, NULL));
    assert(wsap_ide_active_tab(ide) == a && caret(a) == 6);

    wsap_modals_open(ide, WSAP_MODAL_GO_TO_LINE);
    wsap_tab *other = wsap_ide_open_new_file(ide);
    assert(other && editor_document_insert(other->editor->doc, 0, "new\ntext", 8));
    strcpy(ide->modal_query, "2");
    assert(!wsap_modals_confirm(ide, false));
    assert(caret(a) == 6 && !caret(other));
    wsap_modals_open(ide, WSAP_MODAL_GO_TO_LINE);
    strcpy(ide->modal_query, "2:2foo");
    assert(!wsap_modals_confirm(ide, false));
    assert(!caret(other) && ide->modal_kind == WSAP_MODAL_GO_TO_LINE);
    strcpy(ide->modal_query, " 2 : 2 ");
    assert(wsap_modals_confirm(ide, false) && caret(other) == 5);
}

static void test_switcher(wsap_ide *ide, const char *first, const char *second, bool remove)
{
    wsap_tab *a = wsap_ide_open_file(ide, first, 1, 1);
    wsap_tab *b = wsap_ide_open_file(ide, second, 1, 1);
    assert(a && b);
    wsap_modals_open(ide, WSAP_MODAL_TAB_SWITCHER);
    assert(ide->picker_count == 2 && !strcmp(ide->picker_items[0].label, a->title));
    ide->picker_selected = 0;
    wsap_ide_swap_tab(ide, ide->active_pane, -1);
    assert(ide->active_pane->tabs[0] == b);
    if (remove) {
        wsap_modals_remove_selected(ide);
        assert(ide->active_pane->tab_count == 1 && ide->active_pane->tabs[0] == b);
        assert(ide->picker_count == 1 && !strcmp(ide->picker_items[0].label, b->title));
    } else {
        assert(wsap_modals_confirm(ide, false));
        assert(wsap_ide_active_tab(ide) == a);
    }
}

static void test_tree_refresh(wsap_ide *ide, const char *dir, const char *path)
{
    wsap_ide_open_folder(ide, dir);
    wsap_tab *tab = wsap_ide_open_file(ide, path, 0, 0);
    assert(tab);
    ptrdiff_t index = wsap_project_find_entry(ide->project, path);
    assert(index >= 0 && ide->project_selected == (size_t)index);
    assert(tab->project_row == (size_t)index);
    char before[PATH_MAX];
    test_path_join(before, sizeof(before), dir, "sub/aaa.txt");
    test_write_string(before, "before");
    ide->watch_refresh_pending = true;
    ide->watch_refresh_due_ms = 0;
    wsap_ide_poll_io(ide);
    ptrdiff_t next = wsap_project_find_entry(ide->project, path);
    assert(next > index);
    assert(ide->project_selected == (size_t)next);
    wui_tk_widget *tree = wsap_panels_project_tree(ide);
    assert(tree);
    wui_tk_widget *current = wui_tk_widget_child_at(tree, (size_t)next);
    wui_tk_widget *earlier = wui_tk_widget_child_at(tree, (size_t)index);
    assert(current && earlier && (wui_tk_widget_style_pseudo(current) & WUI_TK_CSS_PSEUDO_CHECKED));
    assert(wsap_ide_open_file(ide, before, 1, 1));
    assert(wui_tk_widget_style_pseudo(earlier) & WUI_TK_CSS_PSEUDO_CHECKED);
    assert(!(wui_tk_widget_style_pseudo(current) & WUI_TK_CSS_PSEUDO_CHECKED));
    assert(wsap_dispatch_action(ide, WSAP_ACT_PANE_GO_BACK, NULL));
    assert(wsap_ide_active_tab(ide) == tab && tab->project_row == (size_t)next);
    assert(wsap_panels_project_tree(ide) == tree);
    assert(!(wui_tk_widget_style_pseudo(earlier) & WUI_TK_CSS_PSEUDO_CHECKED));
    assert(wui_tk_widget_style_pseudo(current) & WUI_TK_CSS_PSEUDO_CHECKED);
}

static void test_reveal(wsap_ide *ide, const char *path)
{
    assert(wsap_dispatch_action(ide, WSAP_ACT_PROJECT_PANEL_COLLAPSE_ALL_ENTRIES, NULL));
    assert(wsap_project_find_entry(ide->project, path) < 0);
    assert(wsap_dispatch_action(ide, WSAP_ACT_PANE_REVEAL_IN_PROJECT_PANEL, NULL));
    ptrdiff_t selected = wsap_project_find_entry(ide->project, path);
    assert(selected >= 0 && ide->project_selected == (size_t)selected);
    assert(ide->focus_part == WSAP_FOCUS_PROJECT_PANEL);
}

static void test_outline(wsap_ide *ide, wui_tk_surface *surface, const char *dir, const char *other)
{
    char path[PATH_MAX];
    test_path_join(path, sizeof(path), dir, "outline.lua");
    const char *source = "local function outer()\n"
                         "  local function inner()\n    return 1\n  end\n"
                         "  return inner()\nend\n";
    test_write_string(path, source);
    wsap_tab *tab = wsap_ide_open_file(ide, path, 1, 1);
    assert(tab && tab->editor->syntax);
    wsap_ide_focus_dock_panel(ide, WSAP_PANEL_OUTLINE);
    wui_tk_surface_prepare(surface);
    struct wsap_symbol syms[4];
    assert(wsap_syntax_symbols(tab->editor->syntax, syms, 4) == 2);
    assert(syms[1].depth > syms[0].depth && syms[1].start_col > 0);
    uint64_t target = (uint64_t)(strchr(source, '\n') - source + 1) + syms[1].start_col;
    ide->outline_selected = 1;
    assert(wsap_dispatch_action(ide, WSAP_ACT_OUTLINE_PANEL_OPEN_SELECTED_ENTRY, NULL));
    assert(caret(tab) == target);
    assert(wui_tk_widget_has_focus(&tab->editor->widget) && ide->focused_dock < 0);
    assert(wsap_dispatch_action(ide, WSAP_ACT_PANE_GO_BACK, NULL));
    assert(caret(tab) == 0);
    assert(ide->outline_selected == 1);
    ide->outline_selected = 0;
    assert(wsap_dispatch_action(ide, WSAP_ACT_OUTLINE_PANEL_COLLAPSE_SELECTED_ENTRY, NULL));
    assert(wui_tk_widget_child_count(ide->dock_left_list) == 1);
    assert(wsap_ide_open_file(ide, other, 1, 1));
    wsap_ide_activate_tab(ide, ide->active_pane, 0);
    assert(wui_tk_widget_child_count(ide->dock_left_list) == 1);

    /* Inserting a sibling must preserve the original parent's collapsed state. */
    const char *before = "local function before()\nend\n";
    assert(editor_document_insert(tab->editor->doc, 0, before, strlen(before)));
    assert(wsap_editor_view_notify_change(tab->editor));
    wui_tk_surface_tick(surface, 500);
    wui_tk_surface_tick(surface, 800);
    wui_tk_surface_prepare(surface);
    assert(ide->outline_selected == 1);
    assert(wui_tk_widget_child_count(ide->dock_left_list) == 2);
    assert(wsap_dispatch_action(ide, WSAP_ACT_OUTLINE_PANEL_EXPAND_SELECTED_ENTRY, NULL));
    assert(wui_tk_widget_child_count(ide->dock_left_list) == 3);

    wsap_ide_focus_dock_panel(ide, WSAP_PANEL_OUTLINE);
    wui_tk_surface_prepare(surface);
    wui_tk_widget *row = wui_tk_widget_child_at(ide->dock_left_list, 2);
    wui_tk_rect2i r = wui_tk_widget_bounds(row);
    assert(r.width > 0 && r.height > 0);
    /* The user can still click the old row during the refresh delay. */
    const char *another = "local function another()\nend\n";
    assert(editor_document_insert(tab->editor->doc, 0, another, strlen(another)));
    assert(wsap_editor_view_notify_change(tab->editor));
    wui_tk_pointer_event p = {
        .kind = WUI_TK_POINTER_PRESS, .button = WUI_TK_POINTER_BUTTON_PRIMARY,
        .pos = {r.x + r.width / 2, r.y + r.height / 2},
    };
    wui_tk_ui_event event = wui_tk_ui_event_pointer(p, 820);
    assert(wui_tk_surface_dispatch(surface, &event));
    p.kind = WUI_TK_POINTER_RELEASE;
    event = wui_tk_ui_event_pointer(p, 830);
    assert(wui_tk_surface_dispatch(surface, &event));
    assert(caret(tab) == target + strlen(before) + strlen(another));
    assert(wui_tk_widget_has_focus(&tab->editor->widget) && ide->focused_dock < 0);

    test_path_join(path, sizeof(path), dir, "large.lua");
    FILE *fp = fopen(path, "w");
    assert(fp);
    for (int i = 0; i < 300; ++i) assert(fprintf(fp, "function item%d()\nend\n", i) > 0);
    assert(!fclose(fp));
    tab = wsap_ide_open_file(ide, path, 1, 1);
    assert(tab && wsap_syntax_symbols(tab->editor->syntax, NULL, 0) == 300);
    assert(wui_tk_widget_child_count(ide->dock_left_list) == 256);
    assert(ide->outline_selected == 0);

    wui_tk_surface_prepare(surface);
    wui_tk_widget_set_scroll_offset(ide->dock_left_list, (wui_tk_vec2i){0, 240});
    wui_tk_surface_prepare(surface);
    assert(wui_tk_widget_scroll_offset(ide->dock_left_list).y == 240);
    wsap_ide_activate_tab(ide, ide->active_pane, 1);
    wui_tk_surface_prepare(surface);
    assert(!wui_tk_widget_scroll_offset(ide->dock_left_list).y);
    wui_tk_surface_set_scale(surface, (wui_tk_css_scale_ctx){.dpi_scale = 1.25f});
    wsap_ide_activate_tab(ide, ide->active_pane, 2);
    wsap_panels_rebuild_for(ide, WSAP_PANEL_OUTLINE);
    wui_tk_surface_prepare(surface);
    assert(wui_tk_widget_scroll_offset(ide->dock_left_list).y == 300);
}

static void test_reopen(wsap_ide *ide, wui_tk_surface *surface, const char *path)
{
    char lines[4 * 100];
    for (size_t i = 0; i < sizeof(lines); i += 4) memcpy(lines + i, "abc\n", 4);
    test_write_file(path, lines, sizeof(lines));
    wsap_tab *tab = wsap_ide_open_file(ide, path, 22, 3);
    assert(tab && caret(tab) == 86);
    wui_tk_surface_prepare(surface);
    wsap_cursors_set(&tab->editor->cursors, 84, 86);
    tab->editor->scroll_y_lines = 18;
    wsap_ide_close_tab(ide, ide->active_pane, 0, false);
    assert(wsap_dispatch_action(ide, WSAP_ACT_PANE_REOPEN_CLOSED_ITEM, NULL));
    wui_tk_surface_prepare(surface);
    tab = wsap_ide_active_tab(ide);
    assert(tab && !strcmp(tab->path, path) && caret(tab) == 86);
    assert(wsap_cursors_primary_const(&tab->editor->cursors)->anchor == 84);
    assert(tab->editor->scroll_y_lines == 18);
}

static void test_relative_file(wsap_ide *ide, const char *project, const char *file)
{
    char cwd[PATH_MAX];
    assert(getcwd(cwd, sizeof(cwd)) && chdir(project) == 0);
    wsap_ide_open_folder(ide, ".");
    wsap_tab *tab = wsap_ide_open_file(ide, "./sub/first.txt", 2, 2);
    assert(tab && !strcmp(tab->path, file) && caret(tab) == 5);
    assert(!strcmp(editor_document_path(tab->editor->doc), file));
    char *uri = wsap_lsp_path_to_uri(tab->path);
    assert(uri && strstr(uri, "/sub/first.txt"));
    free(uri);
    assert(wsap_ide_open_file(ide, file, 0, 0) == tab);
    assert(wsap_ide_open_file(ide, "sub/../sub/first.txt", 0, 0) == tab);
    assert(ide->active_pane->tab_count == 1);
    assert(wsap_dispatch_action(ide, WSAP_ACT_WORKSPACE_COPY_FILE_LOCATION, NULL));
    assert(!strcmp(ide->toast_text, "sub/first.txt:2"));
    wsap_tab *split = wsap_ide_open_file_beside(ide, "sub/first.txt", NULL);
    assert(split && split != tab && !strcmp(split->path, file));
    wsap_tab *new_file = wsap_ide_open_file(ide, "sub/new.txt", 0, 0);
    assert(new_file && !strcmp(wsap_project_relative_path(ide->project, new_file->path, ""), "sub/new.txt"));
    assert(chdir(cwd) == 0);
}

static void start_editor(wsap_ide *ide, wui_tk_surface *surface)
{
    assert(wsap_ide_init(ide, true));
    ide->settings.lsp_enabled = false;
    wsap_ide_build_ui(ide);
    wui_tk_surface_init(surface, NULL, NULL);
    assert(wui_tk_surface_set_root(surface, ide->ui_root));
    wui_tk_surface_resize(surface, (wui_tk_vec2i){960, 540});
    wsap_ide_apply_theme(ide, "One Dark");
}

static void stop_editor(wsap_ide *ide, wui_tk_surface *surface)
{
    assert(wui_tk_surface_finish(surface));
    wsap_ide_destroy(ide);
}

int main(void)
{
    char root[PATH_MAX], project[PATH_MAX], first[PATH_MAX], second[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "navigation");
    test_env_isolate(root);
    test_path_join(project, sizeof(project), root, "project");
    test_path_join(first, sizeof(first), project, "sub");
    test_mkdir_p(first);
    test_path_join(first, sizeof(first), project, "sub/first.txt");
    test_path_join(second, sizeof(second), project, "second.txt");
    test_write_string(first, "one\ntwo\n");
    test_write_string(second, "abc\ndef\n");

    wsap_ide ide;
    wui_tk_surface surface;
    start_editor(&ide, &surface);
    test_relative_file(&ide, project, first);
    stop_editor(&ide, &surface);

    start_editor(&ide, &surface);
    test_split_history(&ide, first, second);
    stop_editor(&ide, &surface);

    start_editor(&ide, &surface);
    test_go_to_line(&ide, first);
    stop_editor(&ide, &surface);

    start_editor(&ide, &surface);
    test_switcher(&ide, first, second, false);
    stop_editor(&ide, &surface);

    start_editor(&ide, &surface);
    test_switcher(&ide, first, second, true);
    stop_editor(&ide, &surface);

    start_editor(&ide, &surface);
    test_tree_refresh(&ide, project, first);
    test_reveal(&ide, first);
    stop_editor(&ide, &surface);

    start_editor(&ide, &surface);
    test_outline(&ide, &surface, project, second);
    stop_editor(&ide, &surface);

    start_editor(&ide, &surface);
    test_reopen(&ide, &surface, first);
    stop_editor(&ide, &surface);
    test_temp_dir_remove(root);
    return 0;
}
