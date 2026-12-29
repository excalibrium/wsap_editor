#ifdef NDEBUG
#undef NDEBUG
#endif
#import <AppKit/AppKit.h>

#include <assert.h>
#include "ui/dnd.h"
#include "ui/panels.h"
#include "../test_support.h"

static NSMenuItem *add_menu(NSMenu *bar, NSString *title)
{
    NSMenuItem *item = [bar addItemWithTitle:title action:NULL keyEquivalent:@""];
    item.submenu = [[[NSMenu alloc] initWithTitle:title] autorelease];
    return item;
}

static bool enabled(NSMenuItem *item)
{
    assert(item && item.target);
    return [(id<NSMenuItemValidation>)item.target validateMenuItem:item];
}

/* Advertise clipboard support so Cut is enabled for a selected search field. */
static void unexpected_copy(void *userdata, wui_tk_str text)
{
    (void)userdata;
    (void)text;
    assert(!"The inactive main window received a clipboard command");
}

static void invoke(NSMenuItem *item)
{
    assert(enabled(item));
    [item.menu performActionForItemAtIndex:[item.menu indexOfItem:item]];
}

static void test_terminal_menus(wsap_ide *ide, NSMenu *bar)
{
    NSMenu *file = [bar itemWithTitle:@"File"].submenu;
    NSMenu *edit = [bar itemWithTitle:@"Edit"].submenu;
    NSMenu *go = [bar itemWithTitle:@"Go"].submenu;
    NSMenuItem *close = [file itemWithTitle:@"Close Tab"];
    NSMenuItem *next = [go itemWithTitle:@"Next Tab"];
    NSMenuItem *prev = [go itemWithTitle:@"Previous Tab"];
    wsap_tab *document = wsap_ide_active_tab(ide);
    assert(document && document->editor && ide->active_pane->tab_count == 2);

    /* Exercise the same terminal views and menu actions without spawning a shell. */
    ide->dock_terms = calloc(4, sizeof(*ide->dock_terms));
    assert(ide->dock_terms);
    ide->dock_term_count = ide->dock_term_cap = 4;
    for (size_t i = 0; i < ide->dock_term_count; i++) {
        wsap_dock_terminal *dt = &ide->dock_terms[i];
        dt->term = calloc(1, sizeof(*dt->term));
        dt->view = calloc(1, sizeof(*dt->view));
        assert(dt->term && dt->view);
        dt->term->pty.master_fd = dt->term->pty.pid = -1;
        dt->term->cols = 80;
        dt->term->rows = 20;
        dt->term->core = wsap_vtcore_new(&(struct wsap_vtcore_options){ .size = {80, 20} });
        assert(dt->term->core);
        wsap_terminal_view_init(dt->view, dt->term, NULL, NULL, 14);
    }
    wsap_ide_select_dock_terminal(ide, 0);
    [file.delegate menuWillOpen:file];
    assert([close.keyEquivalent isEqualToString:@"w"]);
    assert(close.keyEquivalentModifierMask == NSEventModifierFlagCommand);
    assert(!enabled([file itemWithTitle:@"Save"]) && ![file itemWithTitle:@"Save"].keyEquivalent.length);
    assert(!enabled([file itemWithTitle:@"Save As"]));
    [file.delegate menuDidClose:file];
    [edit.delegate menuWillOpen:edit];
    assert(!enabled([edit itemWithTitle:@"Undo"]) && !enabled([edit itemWithTitle:@"Cut"]));
    assert(!enabled([edit itemWithTitle:@"Replace"]));
    assert([[edit itemWithTitle:@"Copy"].keyEquivalent isEqualToString:@"c"]);
    assert([[edit itemWithTitle:@"Paste"].keyEquivalent isEqualToString:@"v"]);
    assert([[edit itemWithTitle:@"Find"].keyEquivalent isEqualToString:@"f"]);
    [edit.delegate menuDidClose:edit];
    const char bindings[] = "[{\"context\":\"Terminal\",\"bindings\":{\"cmd-alt-c\":\"editor::Copy\"}}]";
    assert(wsap_keymap_load_memory(ide->keymap, bindings, sizeof(bindings) - 1, true, NULL, 0));
    [edit.delegate menuWillOpen:edit];
    assert([edit itemWithTitle:@"Copy"].keyEquivalentModifierMask ==
           (NSEventModifierFlagCommand | NSEventModifierFlagOption));
    [edit.delegate menuDidClose:edit];
    [go.delegate menuWillOpen:go];
    assert(!enabled([go itemWithTitle:@"Go to Definition"]));
    assert(!enabled([go itemWithTitle:@"Go to Line"]));
    assert([next.keyEquivalent isEqualToString:@"\t"] && [prev.keyEquivalent isEqualToString:@"\t"]);
    assert(next.keyEquivalentModifierMask == NSEventModifierFlagControl);
    assert(prev.keyEquivalentModifierMask == (NSEventModifierFlagControl | NSEventModifierFlagShift));
    [go.delegate menuDidClose:go];
    invoke(prev);
    assert(ide->dock_term_active == 3 && wsap_ide_active_tab(ide) == document);
    invoke(next);
    assert(ide->dock_term_active == 0);
    [file.delegate menuWillOpen:file];
    NSEvent *cmdW = [NSEvent keyEventWithType:NSEventTypeKeyDown location:NSZeroPoint
                                modifierFlags:NSEventModifierFlagCommand timestamp:1 windowNumber:0
                                      context:nil characters:@"w" charactersIgnoringModifiers:@"w"
                                    isARepeat:NO keyCode:13];
    assert([file performKeyEquivalent:cmdW]);
    [file.delegate menuDidClose:file];
    assert(!close.keyEquivalent.length);
    assert(ide->dock_term_count == 3 && wsap_ide_active_tab(ide) == document);

    /* The main surface keeps its search field selected while the floating
     * terminal is active. Cut must stay disabled in that window. */
    assert(wsap_ide_toggle_float(ide, WSAP_PANEL_TERMINAL, false));
    int slot = wsap_ide_dock_of_panel(ide, WSAP_PANEL_TERMINAL);
    assert(slot >= WSAP_DOCK_COUNT);
    wui_tk_surface tool;
    wui_tk_surface_init(&tool, NULL, NULL);
    assert(wui_tk_surface_set_root(&tool, ide->floating[slot - WSAP_DOCK_COUNT].root));
    wsap_ide_focus_dock_panel(ide, WSAP_PANEL_SEARCH);
    wui_tk_input *input = ide->dock_search_input;
    wui_tk_input_set_text(input, "retained");
    wui_tk_input_select_all(input);
    NSMenuItem *cut = [edit itemWithTitle:@"Cut"];
    assert(enabled(cut));
    wsap_ide_select_dock_terminal(ide, 1);
    assert(wui_tk_widget_has_focus(wui_tk_input_widget(input)));
    assert(!enabled(cut));
    [NSApp sendAction:cut.action to:cut.target from:cut];
    assert(wsap_vtcore_feed(ide->dock_term->core, "hello", 5, 0));
    invoke([[bar itemWithTitle:@"Selection"].submenu itemWithTitle:@"Select All"]);
    assert(ide->dock_term->has_selection);
    invoke([edit itemWithTitle:@"Find"]);
    assert(ide->dock_term_view->search_open);
    invoke(close);
    assert(ide->dock_term_count == 2);
    assert(!strcmp(wui_tk_input_text(input), "retained") && wsap_ide_active_tab(ide) == document);
    assert(wui_tk_surface_finish(&tool));
    invoke([file itemWithTitle:@"Close Window"]);
    assert(wsap_ide_dock_of_panel(ide, WSAP_PANEL_TERMINAL) == WSAP_DOCK_BOTTOM);

    /* A terminal tab dragged out of the dock closes within its new pane. */
    wsap_dnd_payload drag = { .kind = WSAP_DND_DOCK_TERM };
    wsap_dnd_target drop = { .kind = WSAP_DND_TARGET_PANE_CENTER };
    ide->dnd->cb.on_drop(ide, &drag, &drop);
    assert(wsap_ide_active_tab(ide)->term_view && ide->active_pane->tab_count == 3);
    invoke(close);
    assert(wsap_ide_active_tab(ide) == document && ide->active_pane->tab_count == 2);

    /* A dock terminal can be the only open tab in the whole workspace. */
    wsap_ide_close_all_tabs(ide, ide->active_pane);
    wsap_ide_select_dock_terminal(ide, 0);
    assert(!wsap_ide_active_tab(ide) && !enabled(next) && !enabled(prev));
    invoke(close);
    assert(!ide->dock_term_count && !enabled(close));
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
        wui_tk_surface_init(&surface, &(wui_tk_surface_host){ .copy_text = unexpected_copy }, NULL);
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
        NSMenuItem *newFile = [file itemWithTitle:@"New File"];
        NSMenu *terminal = [bar itemWithTitle:@"Terminal"].submenu;
        NSMenuItem *newTerminal = [terminal itemWithTitle:@"New Terminal Tab"];
        [file.delegate menuWillOpen:file];
        assert([newFile.keyEquivalent isEqualToString:@"n"]);
        [file.delegate menuDidClose:file];
        wsap_ide_focus_dock_panel(&ide, WSAP_PANEL_TERMINAL);
        [file.delegate menuWillOpen:file];
        assert(!newFile.keyEquivalent.length);
        assert(!enabled([file itemWithTitle:@"Close Tab"]));
        assert(!enabled([terminal itemWithTitle:@"Clear Terminal"]));
        [file.delegate menuDidClose:file];
        [terminal.delegate menuWillOpen:terminal];
        assert([newTerminal.keyEquivalent isEqualToString:@"n"]);
        assert(newTerminal.keyEquivalentModifierMask == NSEventModifierFlagCommand);
        [terminal.delegate menuDidClose:terminal];
        assert(!newTerminal.keyEquivalent.length);
        [file performActionForItemAtIndex:[file indexOfItem:newFile]];
        assert(ide.active_pane->tab_count == 2 && wsap_ide_active_editor(&ide));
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
        test_terminal_menus(&ide, bar);
        wsap_macos_menu_remove(&ide);
        assert(!systemEdit.hidden && ![bar itemWithTitle:@"File"]);
        assert(wui_tk_surface_finish(&surface));
        wsap_ide_destroy(&ide);
        test_temp_dir_remove(root);
    }
    return 0;
}
