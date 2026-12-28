#define _POSIX_C_SOURCE 200809L
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <yasl/yasl.h>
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

        wsap_ide_sync_chrome(ide, YASL_STATE_CSD, 900, true);
        assert(!wui_tk_widget_is_hidden(ide->menu_strip) && !ide->title_compact);
        wsap_ide_sync_chrome(ide, YASL_STATE_CSD, 360, true);
        assert(wui_tk_widget_is_hidden(ide->menu_strip) && ide->title_compact);
    }
    wui_tk_surface_destroy(&surface);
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
    ide.settings.server_side_decorations = true;
    assert(wsap_settings_save(&ide.settings));
    wsap_ide_destroy(&ide);
    assert(wsap_ide_init(&ide, true));
    assert(ide.settings.server_side_decorations);
    wsap_ide_destroy(&ide);
    test_temp_dir_remove(root);
    return 0;
}
