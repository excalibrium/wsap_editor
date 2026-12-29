#define _POSIX_C_SOURCE 200809L
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <yasl/yasl.h>
#include "ui/dispatch.h"
#include "ui/panels.h"
#include "ui/workspace.h"
#include "../test_support.h"

static bool rounded(const wsap_ide *ide)
{
    return strstr(ide->ui_root->impl.style_class, "floating") != NULL;
}

static void check_controls(wsap_ide *ide, const char *title)
{
    if (!ide->maximize_btn) return;
    wui_tk_widget *button = wui_tk_button_widget(ide->maximize_btn);
    assert(strcmp(wui_tk_widget_tooltip(button), title) == 0);
    wui_tk_str label = wui_tk_widget_text(button);
    assert(label.len == strlen(title) && !memcmp(label.data, title, label.len));
}

static void check_tabbar_scroll(wui_tk_widget *bar)
{
    /* Before layout the strip retains its requested offset without clamping. */
    bar->bounds = wui_tk_rect2i_make(0, 0, 180, 30);
    wui_tk_ui_event ev = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_SCROLL, .pos = {10, 10}, .scroll_x = 2.5f, .scroll_y = -9,
    }, 1);
    assert(wui_tk_widget_event(bar, &ev));
    assert(wui_tk_widget_scroll_offset(bar).x == 2);
    assert(wui_tk_widget_event(bar, &ev));
    assert(wui_tk_widget_scroll_offset(bar).x == 5);
    ev.data.pointer.scroll_x = 0;
    ev.data.pointer.scroll_y = -0.5f;
    ev.data.pointer.notches = true;
    assert(wui_tk_widget_event(bar, &ev));
    assert(wui_tk_widget_scroll_offset(bar).x == 25);
    ev.data.pointer.mods = WUI_TK_UI_MOD_SHIFT;
    ev.data.pointer.scroll_y = 0.25f;
    assert(wui_tk_widget_event(bar, &ev));
    assert(wui_tk_widget_scroll_offset(bar).x == 15);
}

static void check_workspace_scale(wsap_ide *ide)
{
    wsap_tab *tab = wsap_ide_active_tab(ide);
    assert(tab && tab->dirty_dot);
    wui_tk_widget_set_hidden(tab->dirty_dot, false);
    wui_tk_widget_set_hidden(ide->dock_left, false);
    wui_tk_widget_set_hidden(ide->dock_right, false);
    wui_tk_widget_set_hidden(ide->dock_bottom, false);

    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    assert(wui_tk_surface_set_root(&surface, ide->ui_root));
    const float scales[] = { 2.0f, 1.25f, 1.0f };
    for (size_t i = 0; i < sizeof(scales) / sizeof(scales[0]); ++i) {
        float scale = scales[i];
        wui_tk_surface_set_scale(&surface, (wui_tk_css_scale_ctx){ .dpi_scale = scale });
        /* Sync on a high-DPI display, then move displays without reapplying settings. */
        if (i == 0) wsap_ide_sync_dock_sizes(ide);
        wui_tk_constraints limits = wui_tk_constraints_unbounded();
        assert(wui_tk_widget_measure(ide->dock_left, limits).x ==
               wui_tk_px(scale, (int)ide->settings.left_dock_width));
        assert(wui_tk_widget_measure(ide->dock_right, limits).x ==
               wui_tk_px(scale, (int)ide->settings.right_dock_width));
        assert(wui_tk_widget_measure(ide->dock_bottom, limits).y ==
               wui_tk_px(scale, (int)ide->settings.bottom_dock_height));
        wui_tk_vec2i dot = wui_tk_widget_measure(tab->dirty_dot, limits);
        assert(dot.x == wui_tk_px(scale, 8) && dot.y == dot.x);

        /* At the same width the inline menu leaves less room for the
         * title when switching from a saved 14 px UI to the new default. */
        ide->settings.ui_font_size = 14;
        wsap_ide_sync_chrome(ide, YASL_STATE_CSD, 900, true);
        assert(!wui_tk_widget_is_hidden(ide->menu_strip) && !ide->title_compact);
        wsap_settings_zoom_ui(&ide->settings, 0);
        wsap_ide_sync_chrome(ide, YASL_STATE_CSD, 900, true);
        assert(!wui_tk_widget_is_hidden(ide->menu_strip) && ide->title_compact);
        wsap_ide_sync_chrome(ide, YASL_STATE_CSD, 1024, true);
        assert(!wui_tk_widget_is_hidden(ide->menu_strip) && !ide->title_compact);
        wsap_ide_sync_chrome(ide, YASL_STATE_CSD, 360, true);
        assert(wui_tk_widget_is_hidden(ide->menu_strip) && ide->title_compact);
    }
    wui_tk_surface_destroy(&surface);
}

static void check_bottom_dock_resize(wsap_ide *ide)
{
    wui_tk_css_sheet sheet = { 0 };
    assert(wsap_theme_build_css(ide->theme, "sans-serif", 14, &sheet));
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_sheet(&surface, &sheet);
    const float scale = 1.25f;
    wui_tk_surface_set_scale(&surface, (wui_tk_css_scale_ctx){ .dpi_scale = scale });
    assert(wui_tk_surface_set_root(&surface, ide->ui_root));
    wsap_ide_focus_dock_panel(ide, WSAP_PANEL_PROBLEMS);
    wui_tk_widget *panel = wui_tk_surface_focused(&surface);
    assert(panel && panel != &wsap_ide_active_editor(ide)->widget);
    wui_tk_vec2i tall = wui_tk_vec2i_make(1600, 1800);
    wui_tk_surface_resize(&surface, tall);
    wui_tk_rect2i sash = wui_tk_widget_bounds(ide->sash_bottom);
    wui_tk_ui_event drag = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_PRESS, .button = WUI_TK_POINTER_BUTTON_PRIMARY,
        .pos = {sash.x + sash.width / 2, sash.y + sash.height / 2},
    }, 1);
    assert(wui_tk_surface_dispatch(&surface, &drag));
    drag.data.pointer.kind = WUI_TK_POINTER_MOTION;
    drag.data.pointer.pos.y -= wui_tk_px(scale, 600);
    assert(wui_tk_surface_dispatch(&surface, &drag));
    drag.data.pointer.kind = WUI_TK_POINTER_RELEASE;
    assert(wui_tk_surface_dispatch(&surface, &drag));
    assert(wui_tk_widget_bounds(ide->dock_bottom).height == wui_tk_px(scale, 820));
    assert(wui_tk_surface_focused(&surface) == panel);
    assert(wsap_dispatch_action(ide, WSAP_ACT_WORKSPACE_INCREASE_ACTIVE_DOCK_SIZE, "{\"px\":300}"));
    wui_tk_surface_prepare(&surface);
    assert(wui_tk_widget_bounds(ide->dock_bottom).height == wui_tk_px(scale, 1120));

    /* A full-height dock keeps its sash visible and retains its preferred size. */
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(1600, 720));
    wui_tk_rect2i dock = wui_tk_widget_bounds(ide->dock_bottom);
    assert(dock.height > 0 && wui_tk_rect2i_end(dock).y == wui_tk_widget_bounds(ide->statusbar).y);
    wui_tk_rect2i center = wui_tk_widget_bounds(ide->center_area);
    assert(dock.y == center.y && dock.height == center.height);
    sash = wui_tk_widget_bounds(ide->sash_bottom);
    assert(sash.y == center.y && sash.height > 0);
    assert(wui_tk_widget_bounds(ide->panes_host).height == 0);
    wui_tk_surface_resize(&surface, tall);
    assert(wui_tk_widget_bounds(ide->dock_bottom).height == wui_tk_px(scale, 1120));

    /* A diagnostics refresh rebuilds the panel without taking away its focus. */
    wsap_panels_rebuild_bottom(ide);
    assert(wui_tk_surface_focused(&surface) == ide->dock_bottom_body->last_child);
    assert(wui_tk_surface_finish(&surface));
    wui_tk_css_sheet_destroy(&sheet);
}

static void check_welcome(const wsap_ide *ide, bool visible)
{
    assert(!wsap_ide_active_tab(ide) && ide->pane_root->pane == ide->active_pane);
    wui_tk_widget *child = ide->panes_host->first_child;
    if (visible) {
        assert(child && child->impl.style_class && strstr(child->impl.style_class, "ide-welcome"));
    } else {
        assert(!child);
    }
}

static void check_tool_ownership(const wsap_ide *ide)
{
    bool seen[WSAP_PANEL_COUNT] = {0};
    for (int d = 0; d < WSAP_DOCK_CAP; ++d) {
        bool active = false;
        for (size_t i = 0; i < ide->dock_panel_count[d]; ++i) {
            wsap_dock_panel_id id = ide->dock_panels[d][i];
            assert(id < WSAP_PANEL_COUNT && !seen[id]);
            seen[id] = true;
            if (ide->dock_active_panel[d] == id) active = true;
        }
        assert(active || !ide->dock_panel_count[d]);
    }
    for (int id = 0; id < WSAP_PANEL_COUNT; ++id) assert(seen[id]);
}

static void test_dock_session(void)
{
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    wsap_ide_build_ui(&ide);
    wsap_ide_move_dock_panel(&ide, WSAP_PANEL_SEARCH, WSAP_DOCK_TOP, 0);
    ide.top_dock_height = 312;
    assert(wsap_ide_toggle_float(&ide, WSAP_PANEL_GIT, false));
    int group = wsap_ide_dock_of_panel(&ide, WSAP_PANEL_GIT);
    assert(group >= WSAP_DOCK_COUNT);
    wsap_ide_move_dock_panel(&ide, WSAP_PANEL_OUTLINE, group, 1);
    wsap_floating_dock *f = &ide.floating[group - WSAP_DOCK_COUNT];
    f->size = (wui_tk_vec2i){ 565, 430 };
    f->position = (wui_tk_vec2i){ -750, 82 };
    f->has_position = true;
    assert(wsap_ide_toggle_float(&ide, WSAP_PANEL_DIAGNOSTICS, true));
    check_tool_ownership(&ide);
    /* Use the normal session writer after creating the groups without OS windows. */
    ide.headless = false;
    assert(wsap_ide_save_session(&ide));
    ide.headless = true;
    wsap_ide_destroy(&ide);

    assert(wsap_ide_init(&ide, true));
    wsap_ide_build_ui(&ide);
    (void)wsap_ide_restore_session(&ide);
    check_tool_ownership(&ide);
    group = wsap_ide_dock_of_panel(&ide, WSAP_PANEL_GIT);
    assert(group >= WSAP_DOCK_COUNT && ide.dock_panel_count[group] == 2);
    assert(ide.dock_panels[group][0] == WSAP_PANEL_GIT);
    assert(ide.dock_active_panel[group] == WSAP_PANEL_OUTLINE);
    f = &ide.floating[group - WSAP_DOCK_COUNT];
    assert(f->root && f->body && f->home == WSAP_DOCK_LEFT && f->home_index == 1);
    assert(f->size.x == 565 && f->size.y == 430 && f->has_position);
    assert(f->position.x == -750 && f->position.y == 82);
    assert(ide.top_dock_open && ide.top_dock_height == 312);
    assert(wsap_ide_dock_of_panel(&ide, WSAP_PANEL_SEARCH) == WSAP_DOCK_TOP);
    int right = wsap_ide_dock_of_panel(&ide, WSAP_PANEL_DIAGNOSTICS);
    assert(right >= WSAP_DOCK_COUNT && right != group && ide.dock_panel_count[right] == 2);
    assert(wsap_ide_toggle_float(&ide, WSAP_PANEL_GIT, true));
    assert(ide.dock_panels[WSAP_DOCK_LEFT][1] == WSAP_PANEL_GIT);
    assert(ide.dock_panels[WSAP_DOCK_LEFT][2] == WSAP_PANEL_OUTLINE);
    wsap_ide_reset_dock_layout(&ide);
    check_tool_ownership(&ide);
    assert(!ide.top_dock_open && ide.dock_panel_count[WSAP_DOCK_TOP] == 0);
    assert(ide.dock_panel_count[WSAP_DOCK_LEFT] == 5 && ide.dock_panel_count[WSAP_DOCK_RIGHT] == 2);
    for (size_t i = 0; i < WSAP_PANEL_COUNT; ++i) assert(!ide.floating[i].root);
    wsap_ide_destroy(&ide);

    /* An unavailable window host must return the tools to accessible edges. */
    assert(wsap_ide_init(&ide, false));
    wsap_ide_build_ui(&ide);
    (void)wsap_ide_restore_session(&ide);
    check_tool_ownership(&ide);
    assert(wsap_ide_dock_of_panel(&ide, WSAP_PANEL_GIT) == WSAP_DOCK_LEFT);
    assert(wsap_ide_dock_of_panel(&ide, WSAP_PANEL_DIAGNOSTICS) == WSAP_DOCK_RIGHT);
    wsap_ide_destroy(&ide);

    char *path = wsap_settings_session_path();
    assert(path);
    test_write_string(path, "{\"docks\":{\"panels\":[[2,0,2,-1],[1,9],[5,6,999]],"
                            "\"active_panel\":[2,1,8]}}");
    free(path);
    assert(wsap_ide_init(&ide, true));
    (void)wsap_ide_restore_session(&ide);
    check_tool_ownership(&ide);
    assert(ide.dock_active_panel[WSAP_DOCK_LEFT] == WSAP_PANEL_GIT);
    assert(ide.dock_active_panel[WSAP_DOCK_RIGHT] == WSAP_PANEL_SEARCH);
    assert(ide.dock_panel_count[WSAP_DOCK_TOP] == 0 && !ide.top_dock_open);
    wsap_ide_destroy(&ide);
}

static void test_empty_workspace(const char *root)
{
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    wsap_ide_build_ui(&ide);
    check_welcome(&ide, true);
    wsap_ide_open_folder(&ide, root);
    check_welcome(&ide, false);
    wsap_ide_split_pane(&ide, WSAP_SPLIT_HORIZONTAL, false);
    assert(ide.pane_root->pane == ide.active_pane && wsap_ide_active_editor(&ide));
    wsap_ide_close_tab(&ide, ide.active_pane, 0, false);
    check_welcome(&ide, false);
    assert(!ide.active_pane->tabbar && !ide.active_pane->search_input);
    assert(wsap_ide_open_new_file(&ide));
    wsap_ide_close_all_tabs(&ide, ide.active_pane);
    check_welcome(&ide, false);
    wsap_ide_close_folder(&ide, 0);
    check_welcome(&ide, true);

    /* Legacy sessions could contain both a Welcome tab (kind 0) and empty splits. */
    char *path = wsap_settings_session_path();
    assert(path);
    char session[PATH_MAX + 256];
    snprintf(session, sizeof(session),
             "{\"roots\":[\"%s\"],\"pane_tree\":{\"dir\":\"horizontal\","
             "\"first\":{\"tabs\":[{\"kind\":0}]},\"second\":{\"tabs\":[],\"active_pane\":true}}}",
             root);
    test_write_string(path, session);
    (void)wsap_ide_restore_session(&ide);
    assert(wsap_project_root_count(ide.project) == 1);
    check_welcome(&ide, false);
    wsap_ide_close_all_folders(&ide);
    check_welcome(&ide, true);

    assert(wsap_dispatch_action(&ide, WSAP_ACT_WELCOME_OPEN_RECENT_PROJECT, NULL));
    check_welcome(&ide, false);

    /* Dropping a legacy tab before the selected file must not change the selection. */
    char first[PATH_MAX], second[PATH_MAX], mixed[3 * PATH_MAX + 512];
    test_path_join(first, sizeof(first), root, "first.txt");
    test_path_join(second, sizeof(second), root, "second.txt");
    test_write_string(first, "a");
    test_write_string(second, "b");
    snprintf(mixed, sizeof(mixed),
             "{\"pane_tree\":{\"dir\":\"vertical\","
             "\"first\":{\"active_pane\":true,\"tabs\":[{\"kind\":1,\"path\":\"%s/gone\"}]},"
             "\"second\":{\"active_index\":1,\"tabs\":[{\"kind\":0},"
             "{\"kind\":1,\"path\":\"%s\"},{\"kind\":1,\"path\":\"%s\"}]}}}",
             root, first, second);
    test_write_string(path, mixed);
    free(path);
    assert(wsap_ide_restore_session(&ide));
    assert(ide.pane_root->pane == ide.active_pane && ide.active_pane->tab_count == 2);
    assert(!strcmp(wsap_ide_active_tab(&ide)->path, first));
    wsap_ide_destroy(&ide);
}

int main(void)
{
    char root[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "chrome");
    test_env_isolate(root);
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    assert(!ide.settings.server_side_decorations);
    wsap_ide_build_ui(&ide);
    assert(wsap_ide_open_new_file(&ide));
    wsap_ide_sync_chrome(&ide, YASL_STATE_CSD, 1280, true);
    assert(!wui_tk_widget_is_hidden(ide.window_controls));
    assert(rounded(&ide));
    assert(wui_tk_widget_is_hidden(ide.menu_toggle));
    assert(!wui_tk_widget_is_hidden(ide.menu_strip));
    assert(strcmp(wui_tk_label_text(ide.title_label), "Untitled") == 0);
    check_controls(&ide, "Maximize");

    wsap_ide_sync_chrome(&ide, YASL_STATE_CSD | YASL_STATE_MAXIMIZED, 1280, true);
    assert(!rounded(&ide));
    check_controls(&ide, "Restore");
    wsap_ide_sync_chrome(&ide, YASL_STATE_CSD | YASL_STATE_TILED, 360, true);
    assert(!rounded(&ide));
    assert(!wui_tk_widget_is_hidden(ide.menu_toggle));
    assert(wui_tk_widget_is_hidden(ide.menu_strip));
    assert(!wui_tk_label_text(ide.title_label)[0]);
    check_controls(&ide, "Maximize");
    wsap_ide_sync_chrome(&ide, YASL_STATE_CSD | YASL_STATE_FULLSCREEN, 1280, true);
    assert(wui_tk_widget_is_hidden(ide.window_controls));
    assert(ide.fullscreen && !rounded(&ide));
    wsap_ide_sync_chrome(&ide, YASL_STATE_CSD, 1280, false);
    assert(!ide.fullscreen && !rounded(&ide));
    assert(!wui_tk_widget_is_hidden(ide.window_controls));
    wsap_ide_sync_chrome(&ide, 0, 1280, true);
    assert(wui_tk_widget_is_hidden(ide.window_controls));
    assert(!rounded(&ide));
    check_tabbar_scroll(ide.active_pane->tabbar);
    check_workspace_scale(&ide);
    check_bottom_dock_resize(&ide);
    ide.settings.server_side_decorations = true;
    assert(wsap_settings_save(&ide.settings));
    wsap_ide_destroy(&ide);
    assert(wsap_ide_init(&ide, false));
    assert(ide.settings.server_side_decorations);
    assert(ide.settings.bottom_dock_height == 1120);
    char path[PATH_MAX];
    test_path_join(path, sizeof(path), root, "session.txt");
    test_write_string(path, "test");
    assert(wsap_ide_open_file(&ide, path, 1, 1));
    assert(wsap_ide_save_session(&ide));
    wsap_ide_destroy(&ide);
    assert(wsap_ide_init(&ide, true));
    ide.settings.bottom_dock_height = 220;
    assert(wsap_ide_restore_session(&ide));
    assert(ide.settings.bottom_dock_height == 1120);
    wsap_ide_destroy(&ide);
    test_dock_session();
    test_empty_workspace(root);
    test_temp_dir_remove(root);
    return 0;
}
