#define _POSIX_C_SOURCE 200809L
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "ui/dispatch.h"
#include "ui/dnd.h"
#include "ui/modals.h"
#include "ui/panels.h"
#include "../test_support.h"

static void expect_active_visible(wsap_pane *pane)
{
    wui_tk_widget *chip = wui_tk_widget_child_at(pane->tabbar, pane->active_index);
    assert(chip);
    wui_tk_rect2i tab = wui_tk_widget_bounds(chip);
    wui_tk_rect2i bar = wui_tk_widget_bounds(pane->tabbar);
    assert(tab.width > 0 && bar.width > tab.width);
    assert(tab.x >= bar.x && tab.x + tab.width <= bar.x + bar.width);
}

static void test_tab_visibility(wsap_ide *ide, wui_tk_surface *surface)
{
    wsap_ide_set_dock_open(ide, WSAP_DOCK_LEFT, false);
    for (int i = 0; i < 10; ++i) assert(wsap_ide_open_new_file(ide));
    wsap_pane *pane = ide->active_pane;
    wui_tk_surface_prepare(surface);
    expect_active_visible(pane);
    wsap_ide_sync_tab_bars(ide);
    wsap_ide_activate_tab(ide, pane, 0);
    wui_tk_surface_prepare(surface);
    expect_active_visible(pane);
    wsap_ide_sync_tab_bars(ide);
    wsap_ide_activate_tab(ide, pane, 8);
    wui_tk_surface_prepare(surface);
    expect_active_visible(pane);
    wsap_ide_sync_tab_bars(ide);
    wui_tk_widget_set_scroll_offset(pane->tabbar, (wui_tk_vec2i){20, 0});
    wsap_ide_rebuild_panes(ide);
    wui_tk_surface_prepare(surface);
    wsap_ide_sync_tab_bars(ide);
    assert(wui_tk_widget_scroll_offset(pane->tabbar).x == 20);
    wui_tk_surface_resize(surface, (wui_tk_vec2i){380, 480});
    wui_tk_surface_prepare(surface);
    wsap_ide_sync_tab_bars(ide);
    expect_active_visible(pane);
    wui_tk_surface_set_scale(surface, (wui_tk_css_scale_ctx){.dpi_scale = 1.25f});
    wui_tk_surface_prepare(surface);
    wsap_ide_sync_tab_bars(ide);
    expect_active_visible(pane);
}

static void test_menu_targets(wsap_ide *ide, const char *root)
{
    char folder[PATH_MAX], file[PATH_MAX], earlier[PATH_MAX];
    test_path_join(folder, sizeof(folder), root, "workspace");
    test_mkdir_p(folder);
    test_path_join(file, sizeof(file), folder, "notes.txt");
    test_write_string(file, "notes\nsecond\nthird");
    test_path_join(earlier, sizeof(earlier), folder, "earlier.txt");
    wsap_pane *pane = ide->active_pane;
    wsap_ide_close_all_tabs(ide, pane);
    wsap_ide_open_folder(ide, folder);
    wsap_tab *notes = wsap_ide_open_file(ide, file, 0, 0);
    assert(notes && notes->editor);
    wsap_cursors_set(&notes->editor->cursors, 6, 6);
    assert(wsap_dispatch_action(ide, WSAP_ACT_WORKSPACE_COPY_FILE_LOCATION, NULL));
    assert(!strcmp(ide->toast_text, "notes.txt:2"));
    wsap_cursors_set(&notes->editor->cursors, 13, 2);
    assert(wsap_dispatch_action(ide, WSAP_ACT_WORKSPACE_COPY_FILE_LOCATION, NULL));
    assert(!strcmp(ide->toast_text, "notes.txt:1-2"));
    wsap_tab *other = wsap_ide_open_new_file(ide);
    assert(notes && other && pane->tab_count == 2);
    wui_tk_vec2i pos = {0};
    wsap_panels_open_tab_context_menu(ide, 0, 0, pos);
    wsap_ide_swap_tab(ide, pane, -1);
    assert(wsap_panels_invoke_tab_menu(ide, WSAP_ACT_PANE_TOGGLE_PIN_TAB));
    assert(notes->pinned && !other->pinned && wsap_ide_active_tab(ide) == other);
    wsap_panels_open_tab_context_menu(ide, 0, 1, pos);
    assert(wsap_panels_invoke_tab_menu(ide, WSAP_ACT_WORKSPACE_COPY_RELATIVE_PATH));
    assert(!strcmp(ide->toast_text, "notes.txt") && wsap_ide_active_tab(ide) == other);
    wsap_panels_open_tab_context_menu(ide, 0, 1, pos);
    assert(wsap_panels_invoke_tab_menu(ide, WSAP_ACT_WORKSPACE_COPY_FILE_LOCATION));
    assert(!strcmp(ide->toast_text, "notes.txt:1-2") && wsap_ide_active_tab(ide) == other);

    assert(wsap_project_expand_all(ide->project));
    ide->project_selected = (size_t)wsap_project_find_entry(ide->project, file);
    assert(ide->project_selected != SIZE_MAX);
    wsap_panels_open_project_context_menu(ide, pos);
    test_write_string(earlier, "earlier");
    assert(wsap_project_refresh(ide->project));
    ide->project_selected = (size_t)wsap_project_find_entry(ide->project, earlier);
    assert(wsap_panels_invoke_project_menu(ide, WSAP_ACT_WORKSPACE_COPY_RELATIVE_PATH));
    assert(!strcmp(ide->toast_text, "notes.txt"));
    ide->project_selected = (size_t)wsap_project_find_entry(ide->project, earlier);
    wsap_panels_open_project_context_menu(ide, pos);
    assert(unlink(earlier) == 0 && wsap_project_refresh(ide->project));
    assert(!wsap_panels_invoke_project_menu(ide, WSAP_ACT_PROJECT_PANEL_OPEN));

    wsap_dnd_payload drag = {.kind = WSAP_DND_TAB, .src_tab_idx = 1};
    wsap_dnd_begin_candidate(ide->dnd, &drag, pos, (wui_tk_rect2i){0, 0, 30, 30});
    assert(wsap_dnd_is_tracking(ide->dnd));
    wsap_ide_swap_tab(ide, pane, 1);
    assert(!wsap_dnd_is_tracking(ide->dnd));
    wsap_panels_open_tab_context_menu(ide, 0, 0, pos);
    wsap_ide_close_tab(ide, pane, 0, true);
    assert(wsap_ide_open_new_file(ide));
    assert(!wsap_panels_invoke_tab_menu(ide, WSAP_ACT_PANE_CLOSE_ACTIVE_ITEM));
    assert(pane->tab_count == 2 && pane->tabs[0] == other);
    wsap_ide_close_folder(ide, 0);
}

static void replace_text(wsap_tab *tab, const char *text)
{
    uint64_t len = editor_text_length(editor_document_text(tab->editor->doc));
    wsap_cursors_set(&tab->editor->cursors, 0, len);
    wsap_editor_view_insert_text(tab->editor, text, strlen(text));
}

static void test_previews(wsap_ide *ide, wui_tk_surface *surface, const char *root)
{
    wsap_pane *pane = ide->active_pane;
    wsap_ide_close_all_tabs(ide, pane);
    wsap_tab *source = wsap_ide_open_new_file(ide);
    assert(source);
    replace_text(source, "# Draft\n");
    assert(wsap_dispatch_action(ide, WSAP_ACT_MARKDOWN_OPEN_PREVIEW_TO_THE_SIDE, NULL));
    wsap_pane *side = ide->active_pane;
    wsap_tab *preview = wsap_ide_active_tab(ide);
    assert(side != pane && side->tab_count == 1 && preview->md_view);
    assert(preview->md_view->doc.block_count && !strcmp(preview->md_view->doc.blocks[0].text, "Draft"));
    wsap_ide_activate_tab(ide, pane, 0);
    replace_text(source, "# Revised\n");
    assert(wsap_ide_poll_io(ide));
    assert(!strcmp(preview->md_view->doc.blocks[0].text, "Revised"));
    char path[PATH_MAX];
    test_path_join(path, sizeof(path), root, "draft.md");
    assert(wsap_ide_confirm_save_as(ide, path));
    assert(!strcmp(preview->path, path) && !strcmp(preview->md_view->source_path, path));
    assert(!strcmp(preview->title, "draft.md"));
    assert(wsap_dispatch_action(ide, WSAP_ACT_MARKDOWN_OPEN_PREVIEW_TO_THE_SIDE, NULL));
    assert(wsap_ide_active_tab(ide) == preview && !wsap_ide_pane_at(ide, 2));
    wsap_ide_activate_tab(ide, pane, 0);
    assert(wsap_ide_open_new_file(ide));
    wsap_ide_swap_tab(ide, pane, -1);
    wsap_ide_activate_tab(ide, side, 0);
    preview->pinned = true;
    assert(wsap_dispatch_action(ide, WSAP_ACT_MARKDOWN_CLOSE_AND_RETURN_TO_EDITOR, NULL));
    assert(ide->focus_part == WSAP_FOCUS_MARKDOWN && wsap_ide_active_tab(ide) == preview);
    preview->pinned = false;
    assert(wsap_dispatch_action(ide, WSAP_ACT_MARKDOWN_CLOSE_AND_RETURN_TO_EDITOR, NULL));
    assert(wsap_ide_active_tab(ide) == source && pane->active_index == 1 && !source->preview_count);
    assert(wui_tk_surface_focused(surface) == &source->editor->widget);

    replace_text(source, "a,b\n1,2\n");
    assert(wsap_dispatch_action(ide, WSAP_ACT_TABULAR_DATA_OPEN_PREVIEW, NULL));
    wsap_tab *table = wsap_ide_active_tab(ide);
    assert(table->table_view && !strcmp(wsap_table_cell(&table->table_view->doc, 1, 1), "2"));
    wsap_ide_activate_tab(ide, pane, 1);
    replace_text(source, "x,y\n3,4\n");
    assert(wsap_ide_poll_io(ide));
    assert(!strcmp(wsap_table_cell(&table->table_view->doc, 1, 1), "4"));
    wsap_ide_close_tab(ide, pane, 2, false);
    replace_text(source, "<svg xmlns='http://www.w3.org/2000/svg' width='32' height='16'/>");
    assert(wsap_dispatch_action(ide, WSAP_ACT_SVG_OPEN_PREVIEW, NULL));
    wsap_tab *svg = wsap_ide_active_tab(ide);
    assert(svg->img_view && svg->img_view->svg_info.width == 32);
    wsap_ide_activate_tab(ide, pane, 1);
    replace_text(source, "<svg xmlns='http://www.w3.org/2000/svg' width='64' height='16'/>");
    assert(wsap_ide_poll_io(ide));
    assert(svg->img_view->svg_info.width == 64);
    wsap_ide_close_tab(ide, pane, 2, false);
    replace_text(source, "# Discard me\n");
    assert(wsap_dispatch_action(ide, WSAP_ACT_MARKDOWN_OPEN_PREVIEW, NULL));
    preview = wsap_ide_active_tab(ide);
    assert(preview->md_view && !strcmp(preview->md_view->doc.blocks[0].text, "Discard me"));
    wsap_ide_close_tab(ide, pane, 1, true);
    assert(!preview->preview_source_id && !strcmp(preview->md_view->doc.blocks[0].text, "Revised"));
    wsap_ide_reopen_closed_tab(ide);
    source = wsap_ide_active_tab(ide);
    assert(source->editor && preview->preview_source_id == source->id);
}

static void test_split_selection(wsap_ide *ide)
{
    wsap_pane *pane = ide->active_pane;
    wsap_ide_close_all_tabs(ide, pane);
    wsap_tab *source = wsap_ide_open_new_file(ide);
    assert(source && wsap_dispatch_action(ide, WSAP_ACT_EDITOR_OPEN_EXCERPTS_SPLIT, NULL));
    assert(ide->active_pane == pane && !wsap_ide_pane_at(ide, 1));
    replace_text(source, "first second third");
    wsap_cursors_set(&source->editor->cursors, 6, 12);
    assert(wsap_dispatch_action(ide, WSAP_ACT_EDITOR_OPEN_EXCERPTS_SPLIT, NULL));
    assert(ide->active_pane != pane && ide->active_pane->tab_count == 1);
    wsap_tab *result = wsap_ide_active_tab(ide);
    char *text = editor_text_dup(editor_document_text(result->editor->doc), NULL);
    assert(text && !strcmp(text, "second") && editor_document_modified(result->editor->doc));
    free(text);
    wsap_ide_close_tab(ide, ide->active_pane, 0, true);
    assert(wsap_ide_active_tab(ide) == source);
    wsap_ide_close_tab(ide, pane, 0, true);
}

static void test_move_between_splits(wsap_ide *ide, wui_tk_surface *surface)
{
    wsap_tab *left_tab = wsap_ide_open_new_file(ide);
    wsap_pane *left = ide->active_pane;
    assert(left_tab && !wsap_ide_move_tab_to_split(ide, left, 0, true));
    assert(wsap_ide_split_pane(ide, WSAP_SPLIT_HORIZONTAL, false));
    wsap_pane *middle = ide->active_pane;
    wsap_tab *moved = wsap_ide_split_pane(ide, WSAP_SPLIT_VERTICAL, false);
    assert(moved && wsap_ide_pane_at(ide, 2) == ide->active_pane);
    replace_text(moved, "unsaved selection");
    wsap_cursors_set(&moved->editor->cursors, 12, 3);
    wsap_ide_toggle_tab_pin(ide, moved);
    wsap_ide_pane_set_search_open(ide, ide->active_pane, true, false, false);
    assert(wsap_ide_set_buffer_query(ide, "unsaved"));
    assert(moved->editor->search_match_count == 1);
    wsap_ide_focus_active_content(ide);

    wui_tk_key_event key = {
        .key = WUI_TK_UI_KEY_PAGE_DOWN, .pressed = true, .action = WUI_TK_UI_KEY_PRESS,
        .mods = WUI_TK_UI_MOD_CTRL | WUI_TK_UI_MOD_ALT,
    };
    /* Wrapping to the first split removes the now empty third pane. */
    assert(wsap_ide_handle_key(ide, &key));
    assert(ide->active_pane == left && left->tab_count == 2 && left->tabs[0] == left_tab);
    assert(wsap_ide_active_tab(ide) == moved && !wsap_ide_pane_at(ide, 2));
    assert(!moved->editor->search_match_count);
    key.key = WUI_TK_UI_KEY_PAGE_UP;
    assert(wsap_ide_handle_key(ide, &key));
    assert(ide->active_pane == middle && wsap_ide_active_tab(ide) == moved);
    assert(wui_tk_widget_has_focus(&moved->editor->widget));

    /* The menu targets its original tab even after the active tab changes. */
    wsap_panels_open_tab_context_menu(ide, 1, 1, (wui_tk_vec2i){0});
    wsap_ide_activate_tab(ide, middle, 0);
    assert(wsap_panels_invoke_tab_menu(ide, WSAP_ACT_PANE_MOVE_TAB_TO_PREVIOUS_SPLIT));
    assert(ide->active_pane == left && wsap_ide_active_tab(ide) == moved);
    wsap_dnd_payload payload = {.kind = WSAP_DND_TAB, .src_pane_idx = 0, .src_tab_idx = 1};
    wsap_dnd_target target = {.kind = WSAP_DND_TARGET_TAB_BAR, .pane_idx = 1, .insert_idx = 0};
    ide->dnd->cb.on_drop(ide, &payload, &target);
    assert(ide->active_pane == middle && middle->tabs[0] == moved);
    wui_tk_surface_prepare(surface);
    assert(moved->pinned && editor_document_modified(moved->editor->doc));
    const struct wsap_cursor *c = wsap_cursors_primary_const(&moved->editor->cursors);
    assert(c && c->anchor == 12 && c->head == 3);
    assert(!ide->dirty_prompt_active && editor_document_undo(moved->editor->doc, NULL));
    assert(editor_text_length(editor_document_text(moved->editor->doc)) == 0);
    wsap_ide_close_tab(ide, middle, 0, true);
    wsap_ide_close_tab(ide, middle, 0, true);
    assert(ide->active_pane == left && wsap_ide_active_tab(ide) == left_tab);
}

static void test_recent_split_positions(const char *root)
{
    char path[PATH_MAX], other[PATH_MAX];
    test_path_join(path, sizeof(path), root, "split.c");
    test_path_join(other, sizeof(other), root, "other.c");
    test_write_string(path, "first\nsecond\nthird\n");
    test_write_string(other, "other\n");
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;
    wsap_ide_build_ui(&ide);
    wsap_tab *first = wsap_ide_open_file(&ide, path, 1, 2);
    wsap_pane *left = ide.active_pane;
    wsap_tab *second = wsap_ide_open_file_beside(&ide, path, NULL);
    assert(first && second && first != second && ide.active_pane != left);
    wsap_cursors_set(&second->editor->cursors, 13, 6);
    wsap_pane *right = ide.active_pane;
    assert(wsap_ide_open_file(&ide, other, 1, 1));
    wsap_recent_file recent[3];
    assert(wsap_ide_recent_files(&ide, recent, 3) == 2 && recent[1].tab == second);

    /* The most recently visited split closes first. */
    wsap_ide_close_tab(&ide, right, 0, false);
    wsap_ide_close_tab(&ide, left, left->active_index, false);
    assert(ide.closed_count == 2 && ide.closed_tabs[0].last_visit > ide.closed_tabs[1].last_visit);
    assert(wsap_ide_recent_files(&ide, recent, 3) == 2 && !recent[1].tab);
    assert(recent[1].last_visit == ide.closed_tabs[0].last_visit);
    assert(wsap_ide_open_recent_file(&ide, recent[1].path));
    const wsap_tab *tab = wsap_ide_active_tab(&ide);
    const struct wsap_cursor *c = wsap_cursors_primary_const(&tab->editor->cursors);
    assert(c && c->head == 6 && c->anchor == 13);
    assert(ide.closed_count == 1);
    wsap_ide_reopen_closed_tab(&ide);
    assert(!ide.closed_count && wsap_editor_view_caret_offset(tab->editor) == 1);
    wsap_ide_destroy(&ide);
}

static void test_recent_files(const char *root)
{
    char dir[PATH_MAX], a[PATH_MAX], b[PATH_MAX], moved[PATH_MAX];
    test_path_join(dir, sizeof(dir), root, "recent");
    test_mkdir_p(dir);
    test_path_join(a, sizeof(a), dir, "first.c");
    test_path_join(b, sizeof(b), dir, "second.c");
    test_path_join(moved, sizeof(moved), dir, "renamed.c");
    test_write_string(a, "first\nsecond\nthird\n");
    test_write_string(b, "other file\n");
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;
    ide.session_disabled = true;
    wsap_ide_build_ui(&ide);
    wsap_ide_open_folder(&ide, dir);
    wsap_tab *first = wsap_ide_open_file(&ide, a, 1, 1);
    assert(first && wsap_ide_split_pane(&ide, WSAP_SPLIT_HORIZONTAL, false));
    wsap_pane *right = ide.active_pane;
    wsap_tab *other = wsap_ide_open_file(&ide, b, 1, 1);
    assert(other);
    wsap_cursors_set(&first->editor->cursors, 13, 6);
    wsap_recent_file top[1];
    assert(wsap_ide_recent_files(&ide, top, 1) == 1 && top[0].tab == other);
    assert(wsap_dispatch_action(&ide, WSAP_ACT_WORKSPACE_OPEN_RECENT_FILES, NULL));
    assert(ide.modal_kind == WSAP_MODAL_RECENT_FILES && ide.picker_count == 2);
    assert(ide.picker_items[0].tab_id == other->id && ide.picker_items[1].tab_id == first->id);
    assert(ide.picker_items[1].line == 2);
    wui_tk_ui_event query = wui_tk_ui_event_text("frst", 4, 1);
    assert(wui_tk_widget_event(wui_tk_input_widget(ide.modal_input), &query));
    assert(wsap_modals_confirm(&ide, false));
    assert(wsap_ide_active_tab(&ide) == first && ide.active_pane != right && right->tab_count == 2);
    const struct wsap_cursor *c = wsap_cursors_primary_const(&first->editor->cursors);
    assert(c && c->head == 6 && c->anchor == 13);
    assert(wsap_ide_recent_files(&ide, top, 1) == 1 && top[0].tab == first);

    wsap_ide_close_tab(&ide, ide.active_pane, ide.active_pane->active_index, false);
    assert(ide.active_pane == right && wsap_ide_active_tab(&ide) == other);
    assert(wsap_project_rename(ide.project, a, moved));
    wsap_modals_open(&ide, WSAP_MODAL_RECENT_FILES);
    assert(ide.picker_count == 2 && !strcmp(ide.picker_items[1].payload, moved));
    ide.picker_selected = 1;
    assert(wsap_modals_confirm(&ide, false));
    wsap_tab *restored = wsap_ide_active_tab(&ide);
    assert(restored && !strcmp(restored->path, moved));
    c = wsap_cursors_primary_const(&restored->editor->cursors);
    assert(c && c->head == 6 && c->anchor == 13);

    wsap_ide_close_tab(&ide, right, right->active_index, false);
    assert(wsap_ide_open_file(&ide, moved, 1, 1));
    wsap_modals_open(&ide, WSAP_MODAL_RECENT_FILES);
    assert(ide.picker_count == 2 && !strcmp(ide.picker_items[0].payload, moved));
    wsap_modals_close(&ide);
    wsap_ide_close_tab(&ide, right, right->active_index, false);
    wsap_modals_open(&ide, WSAP_MODAL_RECENT_FILES);
    assert(ide.picker_count == 2 && !strcmp(ide.picker_items[1].payload, moved));
    assert(unlink(moved) == 0);
    ide.picker_selected = 1;
    assert(!wsap_modals_confirm(&ide, false));
    assert(wsap_ide_active_tab(&ide) == other && right->tab_count == 2);
    wsap_modals_open(&ide, WSAP_MODAL_RECENT_FILES);
    assert(ide.picker_count == 1 && !strcmp(ide.picker_items[0].payload, b));
    wsap_modals_close(&ide);
    wsap_ide_destroy(&ide);
}

static void test_session_restore(wsap_ide *ide, wui_tk_surface *surface, const char *root)
{
    wsap_ide_close_all_tabs(ide, ide->active_pane);
    char path[PATH_MAX];
    test_path_join(path, sizeof(path), root, "article.md");
    test_write_string(path, "# Example\n");
    wsap_tab *preview = wsap_ide_open_special_tab(ide, WSAP_ITEM_MARKDOWN, "Preview", path);
    assert(preview && preview->md_view);
    wsap_tab *source = wsap_ide_open_file(ide, path, 0, 0);
    assert(source && source != preview && source->editor);
    wsap_cursors_set(&source->editor->cursors, 2, 7);
    ide->headless = false;
    ide->session_dirty = false;
    assert(wsap_dispatch_action(ide, WSAP_ACT_PANE_TOGGLE_PIN_TAB, NULL));
    assert(source->pinned && ide->session_dirty);
    assert(wsap_ide_open_new_file(ide));
    assert(wsap_ide_save_session(ide));
    size_t history = ide->nav_count;
    wsap_panels_open_tab_context_menu(ide, 0, 1, (wui_tk_vec2i){0});
    assert(wsap_ide_restore_session(ide));
    assert(!wsap_panels_invoke_tab_menu(ide, WSAP_ACT_PANE_CLOSE_ACTIVE_ITEM));
    assert(ide->nav_count == history && !ide->session_dirty);
    assert(ide->active_pane->tab_count == 2 && ide->active_pane->active_index == 1);
    assert(ide->active_pane->tabs[0]->md_view);
    wsap_tab *restored = wsap_ide_active_tab(ide);
    assert(restored->editor && restored->pinned);
    assert(ide->active_pane->tabs[0]->preview_source_id == restored->id);
    assert(!strcmp(restored->path, path));
    const struct wsap_cursor *cursor = wsap_cursors_primary_const(&restored->editor->cursors);
    assert(cursor && cursor->anchor == 2 && cursor->head == 7);
    assert(wui_tk_surface_focused(surface) == &restored->editor->widget);
    assert(editor_document_insert(restored->editor->doc, 0, "unsaved", 7));
    assert(!wsap_ide_restore_session(ide));
    assert(wsap_ide_active_tab(ide) == restored && editor_document_modified(restored->editor->doc));
    ide->headless = true;
}

int main(void)
{
    char root[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "panes");
    test_env_isolate(root);
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;
    wsap_ide_build_ui(&ide);
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    assert(wui_tk_surface_set_root(&surface, ide.ui_root));
    wui_tk_surface_resize(&surface, (wui_tk_vec2i){560, 480});
    wsap_ide_apply_theme(&ide, "One Dark");
    test_tab_visibility(&ide, &surface);
    test_menu_targets(&ide, root);
    test_previews(&ide, &surface, root);
    test_split_selection(&ide);
    test_move_between_splits(&ide, &surface);
    test_session_restore(&ide, &surface, root);
    test_recent_files(root);
    test_recent_split_positions(root);
    assert(wui_tk_surface_finish(&surface));
    wsap_ide_destroy(&ide);
    test_temp_dir_remove(root);
    return 0;
}
