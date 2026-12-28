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
    ide.settings.server_side_decorations = true;
    assert(wsap_settings_save(&ide.settings));
    wsap_ide_destroy(&ide);
    assert(wsap_ide_init(&ide, true));
    assert(ide.settings.server_side_decorations);
    wsap_ide_destroy(&ide);
    test_temp_dir_remove(root);
    return 0;
}
