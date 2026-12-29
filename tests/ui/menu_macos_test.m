#ifdef NDEBUG
#undef NDEBUG
#endif
#import <AppKit/AppKit.h>

#include <assert.h>
#include "ui/panels.h"
#include "../test_support.h"

static NSMenuItem *add_menu(NSMenu *bar, NSString *title)
{
    NSMenuItem *item = [bar addItemWithTitle:title action:NULL keyEquivalent:@""];
    item.submenu = [[[NSMenu alloc] initWithTitle:title] autorelease];
    return item;
}

int main(void)
{
    @autoreleasepool {
        char root[PATH_MAX];
        test_temp_dir_create(root, sizeof(root), "menu-macos");
        test_env_isolate(root);
        [NSApplication sharedApplication];
        NSMenu *bar = [[[NSMenu alloc] initWithTitle:@""] autorelease];
        add_menu(bar, @"wsap_editor");
        NSMenuItem *systemEdit = add_menu(bar, @"Edit");
        NSMenuItem *systemWindow = add_menu(bar, @"Window");
        NSApp.mainMenu = bar;

        wsap_ide ide;
        assert(wsap_ide_init(&ide, true));
        wsap_ide_build_ui(&ide);
        wui_tk_surface surface;
        wui_tk_surface_init(&surface, NULL, NULL);
        assert(wui_tk_surface_set_root(&surface, ide.ui_root));
        wui_tk_surface_resize(&surface, wui_tk_vec2i_make(1280, 720));
        wsap_macos_menu_install(&ide);
        assert(ide.native_menu && systemEdit.hidden && !systemWindow.hidden);
        for (int i = 0; i < WSAP_APP_MENU_COUNT; i++) {
            NSString *name = [NSString stringWithUTF8String:wsap_app_menu_names[i]];
            NSMenuItem *item = [bar itemWithTitle:name];
            assert(item && !item.hidden && item.submenu.numberOfItems > 0);
        }
        wsap_ide_sync_chrome(&ide, 0, 1100, false);
        assert(wui_tk_widget_is_hidden(ide.menu_strip) && wui_tk_widget_is_hidden(ide.menu_toggle));
        wsap_ide_sync_chrome(&ide, 0, 350, false);
        assert(wui_tk_widget_is_hidden(ide.menu_strip) && wui_tk_widget_is_hidden(ide.menu_toggle));
        NSMenu *file = [bar itemWithTitle:@"File"].submenu;
        assert(![file itemWithTitle:@"Close Folder"]);
        assert(wsap_project_add_root(ide.project, root));
        [file.delegate menuNeedsUpdate:file];
        assert([file itemWithTitle:@"Close Folder"]);
        [file performActionForItemAtIndex:[file indexOfItemWithTitle:@"New File"]];
        assert(wsap_ide_active_editor(&ide));
        NSMenu *edit = [bar itemWithTitle:@"Edit"].submenu;
        [edit.delegate menuWillOpen:edit];
        assert([[[edit itemWithTitle:@"Find"] keyEquivalent] isEqualToString:@"f"]);
        NSMenuItem *project = [edit itemWithTitle:@"Find in Project"];
        assert([project.keyEquivalent isEqualToString:@"f"]);
        assert(project.keyEquivalentModifierMask == (NSEventModifierFlagCommand | NSEventModifierFlagShift));
        [edit.delegate menuDidClose:edit];
        assert([edit itemWithTitle:@"Find"].keyEquivalent.length == 0);
        [edit performActionForItemAtIndex:[edit indexOfItemWithTitle:@"Find"]];
        assert(ide.active_pane->buffer_search_open);
        [edit performActionForItemAtIndex:[edit indexOfItemWithTitle:@"Find in Project"]];
        assert(ide.dock_active_panel[WSAP_DOCK_LEFT] == WSAP_PANEL_SEARCH);
        assert(wui_tk_widget_has_focus(wui_tk_input_widget(ide.dock_search_input)));
        wsap_macos_menu_remove(&ide);
        assert(!systemEdit.hidden && ![bar itemWithTitle:@"File"]);
        assert(wui_tk_surface_finish(&surface));
        wsap_ide_destroy(&ide);
        test_temp_dir_remove(root);
    }
    return 0;
}
