#import <AppKit/AppKit.h>

#include "ui/panels.h"
#include "ui/dispatch.h"
#include "ui/docking/docking.h"

/* YASL owns the application and Window menus, including Quit and its
 * unsaved-document handling. Keep its Edit menu for native dialogs. */
@interface WSAPMenuController : NSObject <NSMenuDelegate, NSMenuItemValidation> {
@public
    wsap_ide *ide;
    NSMenu *bar;
    NSMenuItem *originalEdit;
    NSMenu *originalHelp;
    NSMutableArray<NSMenuItem *> *entries;
    size_t roots;
}
@end

static wui_tk_input *focused_input(wsap_ide *ide)
{
    /* Inactive surfaces retain their focused widget. A search field in the
     * main window must not consume a floating terminal's edit commands. */
    wui_tk_widget *root = ide->ui_root;
    if (ide->modal_kind == WSAP_MODAL_NONE && wsap_is_float(ide->focused_dock))
        root = ide->floating[ide->focused_dock - WSAP_DOCK_COUNT].root;
    wui_tk_surface *surface = root ? wui_tk_widget_surface(root) : NULL;
    wui_tk_widget *focus = surface ? wui_tk_surface_focused(surface) : NULL;
    return focus ? wui_tk_input_of(focus) : NULL;
}

/* Both action names use the same Edit menu item when a terminal owns focus. */
static wsap_action_id menu_action(const wsap_ide *ide, wsap_action_id action)
{
    if (ide->focus_part == WSAP_FOCUS_TERMINAL) {
        if (action == WSAP_ACT_TERMINAL_COPY) return WSAP_ACT_EDITOR_COPY;
        if (action == WSAP_ACT_TERMINAL_PASTE) return WSAP_ACT_EDITOR_PASTE;
    }
    return action;
}

static wui_tk_edit_command edit_command(NSInteger action)
{
    switch (action) {
    case WSAP_ACT_EDITOR_COPY: return WUI_TK_EDIT_COPY;
    case WSAP_ACT_EDITOR_CUT: return WUI_TK_EDIT_CUT;
    case WSAP_ACT_EDITOR_PASTE: return WUI_TK_EDIT_PASTE;
    case WSAP_ACT_EDITOR_SELECT_ALL: return WUI_TK_EDIT_SELECT_ALL;
    case WSAP_ACT_EDITOR_UNDO: return WUI_TK_EDIT_UNDO;
    case WSAP_ACT_EDITOR_REDO: return WUI_TK_EDIT_REDO;
    default: return WUI_TK_EDIT_NONE;
    }
}

/* Only display a shortcut if it resolves to this action in the current
 * context, including any user overrides. */
static void show_shortcut(wsap_ide *ide, NSMenuItem *item, const wsap_context_env *env)
{
    item.keyEquivalent = @"";
    wsap_action_id action = (wsap_action_id)item.tag;
    if (!wsap_action_enabled_for_focus(ide, action)) return;
    for (size_t i = wsap_keymap_count(ide->keymap); i > 0; i--) {
        const wsap_keybinding *b = wsap_keymap_get(ide->keymap, i - 1);
        if (b->stroke_count != 1 || b->is_unbind || menu_action(ide, b->action_id) != action) continue;
        const wsap_keystroke *k = &b->strokes[0];
        unichar key;
        if (k->key_kind == WSAP_KEY_CHAR && k->codepoint <= 0xffff && k->mods)
            key = (unichar)k->codepoint;
        else if (k->key_kind == WSAP_KEY_TAB && k->mods)
            key = NSTabCharacter;
        else if (k->key_kind >= WSAP_KEY_F1 && k->key_kind <= WSAP_KEY_F24)
            key = NSF1FunctionKey + k->key_kind - WSAP_KEY_F1;
        else continue;
        wsap_key_match m = { 0 };
        if (wsap_keymap_resolve(ide->keymap, NULL, 0, k, env, &m, NULL, 0, NULL) != WSAP_KEY_MATCH ||
            menu_action(ide, m.action_id) != action) continue;
        NSEventModifierFlags mods = 0;
        if (k->mods & WSAP_MOD_SUPER) mods |= NSEventModifierFlagCommand;
        if (k->mods & WSAP_MOD_SHIFT) mods |= NSEventModifierFlagShift;
        if (k->mods & WSAP_MOD_ALT) mods |= NSEventModifierFlagOption;
        if (k->mods & WSAP_MOD_CTRL) mods |= NSEventModifierFlagControl;
        item.keyEquivalent = [NSString stringWithCharacters:&key length:1];
        item.keyEquivalentModifierMask = mods;
        return;
    }
}

@implementation WSAPMenuController

- (void)fill:(NSMenu *)menu index:(int)index
{
    wsap_app_menu model;
    wsap_panels_build_app_menu(ide, index, &model);
    [menu removeAllItems];
    for (int i = 0; i < model.count; i++) {
        const wui_tk_menu_item *entry = &model.items[i];
        if (!entry->label) {
            [menu addItem:[NSMenuItem separatorItem]];
            continue;
        }
        if (entry->action == WSAP_ACT_ZED_QUIT) continue;
        NSString *title = [NSString stringWithUTF8String:entry->label];
        if (!title) continue;
        NSMenuItem *item = [menu addItemWithTitle:title
                                           action:@selector(performEditorAction:) keyEquivalent:@""];
        item.tag = entry->action;
        item.target = self;
    }
}

- (void)keyWindowChanged:(NSNotification *)notification
{
    NSWindow *window = notification.object;
    BOOL dialog = [window isKindOfClass:[NSPanel class]] || window.sheetParent != nil;
    originalEdit.hidden = !dialog;
    for (NSMenuItem *item in entries) item.hidden = dialog;
}

- (void)menuNeedsUpdate:(NSMenu *)menu
{
    if (entries.count > 0 && menu == [entries objectAtIndex:0].submenu) {
        size_t count = ide->project ? wsap_project_root_count(ide->project) : 0;
        if (count != roots) {
            roots = count;
            [self fill:menu index:0];
        }
    }
}

/* AppKit checks key equivalents before delivering key events. Set them
 * only during menu tracking so typing goes through the editor keymap. */
- (void)menuWillOpen:(NSMenu *)menu
{
    wsap_ctx_kv kv[8];
    wsap_context_env env;
    wsap_ide_fill_context(ide, NULL, NULL, kv, 8, NULL, &env);
    for (NSMenuItem *item in menu.itemArray)
        if (item.target == self && item.tag > 0) show_shortcut(ide, item, &env);
}

- (void)menuDidClose:(NSMenu *)menu
{
    for (NSMenuItem *item in menu.itemArray)
        if (item.target == self) item.keyEquivalent = @"";
}

- (BOOL)validateMenuItem:(NSMenuItem *)item
{
    wui_tk_edit_command edit = edit_command(item.tag);
    wui_tk_input *input = edit ? focused_input(ide) : NULL;
    if (input) return wui_tk_input_can_command(input, edit);
    if (ide->modal_kind != WSAP_MODAL_NONE) return NO;
    if (item.tag > 0 && !wsap_action_enabled_for_focus(ide, (wsap_action_id)item.tag)) return NO;
    if (ide->focus_part == WSAP_FOCUS_TERMINAL &&
        (edit || item.tag == WSAP_ACT_BUFFER_SEARCH_DEPLOY || item.tag == WSAP_ACT_TERMINAL_CLEAR ||
         item.tag == WSAP_ACT_TERMINAL_TOGGLE_VI_MODE))
        return wsap_focused_tab_count(ide) > 0 && wsap_ide_active_term_view(ide);
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    if (edit == WUI_TK_EDIT_UNDO) return ev && editor_document_can_undo(ev->doc);
    if (edit == WUI_TK_EDIT_REDO) return ev && editor_document_can_redo(ev->doc);
    if (edit || item.tag == WSAP_ACT_BUFFER_SEARCH_DEPLOY ||
        item.tag == WSAP_ACT_BUFFER_SEARCH_DEPLOY_REPLACE) return ev != NULL;
    if (item.tag == WSAP_ACT_PANE_GO_BACK) return ide->nav_pos > 1;
    if (item.tag == WSAP_ACT_PANE_GO_FORWARD) return ide->nav_pos > 0 && ide->nav_pos < ide->nav_count;
    if (item.tag == WSAP_ACT_PANE_CLOSE_ACTIVE_ITEM) return wsap_focused_tab_count(ide) > 0;
    if (item.tag == WSAP_ACT_PANE_ACTIVATE_NEXT_ITEM ||
        item.tag == WSAP_ACT_PANE_ACTIVATE_PREVIOUS_ITEM) return wsap_focused_tab_count(ide) > 1;
    return YES;
}

- (void)performEditorAction:(NSMenuItem *)item
{
    if (![self validateMenuItem:item]) return;
    wui_tk_edit_command edit = edit_command(item.tag);
    wui_tk_input *input = edit ? focused_input(ide) : NULL;
    if (input) {
        wui_tk_input_command(input, edit);
    } else {
        wsap_panels_invoke_menu(ide, (int32_t)item.tag);
    }
    if (ide->window) wui_tk_yasl_window_redraw(ide->window);
    if (wsap_is_float(ide->focused_dock)) {
        wui_tk_yasl_window *tool = ide->floating[ide->focused_dock - WSAP_DOCK_COUNT].window;
        if (tool) wui_tk_yasl_window_redraw(tool);
    }
}

- (void)detach
{
    [[NSNotificationCenter defaultCenter] removeObserver:self];
    for (NSMenuItem *item in entries) {
        item.submenu.delegate = nil;
        for (NSMenuItem *command in item.submenu.itemArray)
            if (command.target == self) command.target = nil;
        if (item.menu == bar) [bar removeItem:item];
    }
    originalEdit.hidden = NO;
    NSApp.helpMenu = originalHelp;
    ide = NULL;
}

- (void)dealloc
{
    [entries release];
    [originalHelp release];
    [originalEdit release];
    [bar release];
    [super dealloc];
}
@end

void wsap_macos_menu_install(wsap_ide *ide)
{
    if (!ide || ide->native_menu || !NSApp.mainMenu) return;
    @autoreleasepool {
        WSAPMenuController *controller = [[WSAPMenuController alloc] init];
        NSMenu *bar = NSApp.mainMenu;
        controller->ide = ide;
        controller->bar = [bar retain];
        controller->originalEdit = [[bar itemWithTitle:@"Edit"] retain];
        controller->originalEdit.hidden = YES;
        controller->originalHelp = [NSApp.helpMenu retain];
        controller->entries = [[NSMutableArray alloc] init];
        controller->roots = ide->project ? wsap_project_root_count(ide->project) : 0;
        for (int i = 0; i < WSAP_APP_MENU_COUNT; i++) {
            NSString *name = [NSString stringWithUTF8String:wsap_app_menu_names[i]];
            NSMenu *menu = [[[NSMenu alloc] initWithTitle:name] autorelease];
            [controller fill:menu index:i];
            NSMenuItem *item = [[[NSMenuItem alloc] initWithTitle:name action:NULL
                                                   keyEquivalent:@""] autorelease];
            item.submenu = menu;
            [controller->entries addObject:item];
            menu.delegate = controller;
            if (i == WSAP_APP_MENU_COUNT - 1) {
                [bar addItem:item];
                NSApp.helpMenu = menu;
            } else {
                [bar insertItem:item atIndex:MIN(i + 1, bar.numberOfItems)];
            }
        }
        [[NSNotificationCenter defaultCenter] addObserver:controller selector:@selector(keyWindowChanged:)
                                                   name:NSWindowDidBecomeKeyNotification object:nil];
        ide->native_menu = controller;
        ide->chrome_cache_valid = false;
    }
}

void wsap_macos_menu_remove(wsap_ide *ide)
{
    if (!ide || !ide->native_menu) return;
    @autoreleasepool {
        WSAPMenuController *controller = ide->native_menu;
        [controller detach];
        [controller release];
        ide->native_menu = NULL;
        ide->chrome_cache_valid = false;
    }
}

void wsap_macos_menu_open(wsap_ide *ide, int index)
{
    if (!ide || !ide->native_menu || index < 0 || index >= WSAP_APP_MENU_COUNT) return;
    WSAPMenuController *controller = ide->native_menu;
    NSMenu *menu = [controller->entries objectAtIndex:index].submenu;
    [menu popUpMenuPositioningItem:nil atLocation:[NSEvent mouseLocation] inView:nil];
}
