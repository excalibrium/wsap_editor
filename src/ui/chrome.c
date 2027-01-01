#include "ui/workspace.h"

#include <wui_tk/chrome.h>
#include <yasl/yasl.h>

#include "ui/docking/docking.h"
#include "ui/panels.h"
#include "ui/recording/controls.h"

const char *const wsap_app_menu_names[WSAP_APP_MENU_COUNT] = {
    "File", "Edit", "Selection", "View", "Go", "Debug", "Terminal", "Help"
};

static wui_tk_button *icon_button(wsap_ide *ide, wui_tk_widget *parent, const char *label,
                                  wsap_icon_id icon, wsap_action_id action)
{
    wui_tk_button *button = wui_tk_button_new(parent, label);
    wsap_icon_set_button(ide->icon_cache, button, icon);
    wui_tk_button_set_action_id(button, (int32_t)action);
    wui_tk_widget_set_class(wui_tk_button_widget(button), "ide-icon-btn");
    return button;
}

static void toggle_maximize(wui_tk_button *button, void *ud)
{
    (void)button;
    wsap_ide *ide = ud;
    if (!ide->window) return;
    yasl_surface *surface = wui_tk_yasl_window_surface(ide->window);
    unsigned state = yasl_surface_get_info(surface).state;
    yasl_surface_request(surface, (state & YASL_STATE_MAXIMIZED)
        ? YASL_REQUEST_RESTORE : YASL_REQUEST_MAXIMIZE);
}

static void build_controls(wsap_ide *ide, wui_tk_widget *parent,
                           const wui_tk_window_decoration_layout *layout)
{
    wui_tk_widget *row = wui_tk_row_new(parent);
    ide->window_controls = row;
    wui_tk_widget_set_class(row, "ide-window-controls");
    wui_tk_widget_set_hidden(row, true);
    /* Cocoa draws the native controls in the reserved area. */
    if (layout->style == WUI_TK_DECOR_MACOS) return;
    for (int i = 0; i < 3; ++i) {
        switch (layout->order[i]) {
        case WUI_TK_WIN_CTRL_MINIMIZE:
            icon_button(ide, row, "Minimize", WSAP_ICON_MINIMIZE, WSAP_ACT_ZED_MINIMIZE);
            break;
        case WUI_TK_WIN_CTRL_MAXIMIZE:
            ide->maximize_btn = icon_button(ide, row, "Maximize", WSAP_ICON_MAXIMIZE, WSAP_ACT_NONE);
            wui_tk_button_on_click(ide->maximize_btn, toggle_maximize, ide);
            break;
        case WUI_TK_WIN_CTRL_CLOSE: {
            wui_tk_button *close = icon_button(ide, row, "Close Window", WSAP_ICON_CLOSE, WSAP_ACT_ZED_QUIT);
            wui_tk_widget_set_class(wui_tk_button_widget(close), "ide-icon-btn ide-window-close");
            break;
        }
        }
    }
}

static bool choose_menu(wui_tk_widget *source, const wui_tk_action *action, void *ud)
{
    (void)source;
    if (action->kind != WUI_TK_ACTION_ACTIVATE || action->id < 1 || action->id > WSAP_APP_MENU_COUNT) {
        return false;
    }
    wsap_panels_open_app_menu(ud, action->id - 1);
    return true;
}

static void open_menu(wui_tk_button *button, void *ud)
{
    wsap_ide *ide = ud;
    wui_tk_widget *widget = wui_tk_button_widget(button);
    if (widget != ide->menu_toggle) {
        wsap_panels_open_app_menu(ide, (int)(intptr_t)widget->userdata);
        return;
    }
    wui_tk_menu_item items[WSAP_APP_MENU_COUNT];
    for (int i = 0; i < WSAP_APP_MENU_COUNT; ++i) {
        items[i] = (wui_tk_menu_item){ .label = wsap_app_menu_names[i], .action = i + 1 };
    }
    wui_tk_rect2i b = wui_tk_widget_bounds(widget);
    ide->app_menu_active = false;
    wui_tk_yasl_menu_open(ide->window, items, WSAP_APP_MENU_COUNT,
                          (wui_tk_vec2i){ b.x, b.y + b.height }, choose_menu, NULL, ide);
}

static bool switch_menu(wui_tk_widget *widget, const wui_tk_ui_event *ev, void *ud)
{
    wsap_ide *ide = ud;
    int index = (int)(intptr_t)widget->userdata;
    if (ev->kind != WUI_TK_EVENT_POINTER || ev->data.pointer.kind != WUI_TK_POINTER_MOTION ||
        !ide->app_menu_active || index == ide->app_menu_index || !wui_tk_yasl_menu_is_open(ide->window)) {
        return false;
    }
    wsap_panels_open_app_menu(ide, index);
    return true;
}

void wsap_ide_build_titlebar(wsap_ide *ide)
{
    wui_tk_widget *bar = wui_tk_row_new(ide->ui_root);
    ide->titlebar = bar;
    wui_tk_widget_set_class(bar, "ide-titlebar");
    wui_tk_window_decoration_layout layout = wui_tk_chrome_detect_layout();
    ide->controls_on_left = layout.on_left;
    wui_tk_widget *left = wui_tk_row_new(bar);
    wui_tk_widget_set_class(left, "ide-title-side");
    if (layout.on_left) build_controls(ide, left, &layout);
    wui_tk_button *menu = icon_button(ide, left, "Application Menu", WSAP_ICON_MENU, WSAP_ACT_NONE);
    wui_tk_button_on_click(menu, open_menu, ide);
    ide->menu_toggle = wui_tk_button_widget(menu);
    wui_tk_widget_set_hidden(ide->menu_toggle, true);
    ide->menu_strip = wui_tk_row_new(left);
    wui_tk_widget_set_class(ide->menu_strip, "ide-menu-strip");
    for (int i = 0; i < WSAP_APP_MENU_COUNT; ++i) {
        wui_tk_button *b = wui_tk_button_new(ide->menu_strip, wsap_app_menu_names[i]);
        if (!b) continue;
        wui_tk_widget *widget = wui_tk_button_widget(b);
        ide->menu_btns[i] = widget;
        widget->userdata = (void *)(intptr_t)i;
        wui_tk_widget_set_class(widget, "ide-menu-btn");
        wui_tk_widget_set_event_handler(widget, switch_menu, ide);
        wui_tk_button_on_click(b, open_menu, ide);
    }
    ide->title_drag[0] = wui_tk_row_new(left);
    wui_tk_widget_set_class(ide->title_drag[0], "ide-spacer");
    ide->title_back = wui_tk_button_widget(icon_button(
        ide, left, "Go Back", WSAP_ICON_ARROW_LEFT, WSAP_ACT_PANE_GO_BACK));
    ide->title_forward = wui_tk_button_widget(icon_button(
        ide, left, "Go Forward", WSAP_ICON_ARROW_RIGHT, WSAP_ACT_PANE_GO_FORWARD));

    wui_tk_widget *slot = wui_tk_stack_new(bar);
    wui_tk_widget_set_class(slot, "ide-title-slot");
    wui_tk_button *search = wsap_icon_label_button(ide->icon_cache, slot, WSAP_ICON_SEARCH,
        ide->theme->fg_muted, "Search files and commands", "wsap_editor", &ide->title_label);
    wui_tk_button_set_action_id(search, WSAP_ACT_FILE_FINDER_TOGGLE);
    ide->title_search = wui_tk_button_widget(search);
    wui_tk_widget_set_class(ide->title_search, "ide-title-search");
    wui_tk_widget_set_class(wui_tk_label_widget(ide->title_label), "ide-title-crumb");

    wui_tk_widget *right = wui_tk_row_new(bar);
    wui_tk_widget_set_class(right, "ide-title-side");
    ide->title_drag[1] = wui_tk_row_new(right);
    wui_tk_widget_set_class(ide->title_drag[1], "ide-spacer");
    ide->title_tools = wui_tk_row_new(right);
    wui_tk_widget_set_class(ide->title_tools, "ide-title-tools");
    icon_button(ide, ide->title_tools, "Command Palette", WSAP_ICON_PALETTE, WSAP_ACT_COMMAND_PALETTE_TOGGLE);
    icon_button(ide, ide->title_tools, "Settings", WSAP_ICON_FILE_GEAR, WSAP_ACT_ZED_OPEN_SETTINGS);
    ide->title_docks[WSAP_DOCK_LEFT] = icon_button(ide, right, "Toggle Primary Side Bar",
        WSAP_ICON_SIDEBAR, WSAP_ACT_WORKSPACE_TOGGLE_LEFT_DOCK);
    ide->title_docks[WSAP_DOCK_BOTTOM] = icon_button(ide, right, "Toggle Bottom Panel",
        WSAP_ICON_PANEL, WSAP_ACT_WORKSPACE_TOGGLE_BOTTOM_DOCK);
    ide->title_docks[WSAP_DOCK_RIGHT] = icon_button(ide, right, "Toggle Secondary Side Bar",
        WSAP_ICON_RIGHT_SIDEBAR, WSAP_ACT_WORKSPACE_TOGGLE_RIGHT_DOCK);
    if (!layout.on_left) build_controls(ide, right, &layout);
    ide->chrome_cache_valid = false;
}

static void size_titlebar(wsap_ide *ide, int width, bool controls_hidden, int overlay_ctrl_r)
{
    enum { button = 28, window_buttons = 98, tools = 64, inset = 8, min_gap = 10 };
    int controls = controls_hidden ? 0 : window_buttons;
    if (overlay_ctrl_r > 0 && ide->window) {
        double scale = wui_tk_yasl_window_scale(ide->window);
        if (scale > 0) controls = (int)(overlay_ctrl_r / scale + 0.5);
    }
    int left = ide->controls_on_left ? controls : 0;
    int right = 3 * button + (ide->controls_on_left ? 0 : controls);
    bool hide_tools = width < 640;
    bool hide_nav = width < 340;
    if (!hide_tools) right += tools;
    if (!hide_nav) left += 2 * button;
    int menu_width = (int)(ide->settings.ui_font_size * 22.0f) + WSAP_APP_MENU_COUNT * 12;
    bool compact = !ide->native_menu && width < 2 * (left + menu_width + inset + min_gap) + 224;
    if (!ide->native_menu) left += compact ? button : menu_width;
    /* Reserve both side groups before centering the search field. At small
     * widths the window controls can take more than half of the title bar. */
    int side = wui_tk_max_i32(left, right) + inset + min_gap;
    int field = wui_tk_min_i32(wui_tk_min_i32(width / 3, 560), width - 2 * side);
    bool hide_title = field < 104;
    if (hide_title) field = 32;
    int remaining = width - field - 2 * inset;
    int left_width = wui_tk_max_i32(left, wui_tk_min_i32(remaining / 2, remaining - right - min_gap));
    wui_tk_widget_set_fixed_size(ide->title_search->parent, (wui_tk_vec2i){ field, 0 });
    wui_tk_widget_set_fixed_size(ide->title_drag[0]->parent, (wui_tk_vec2i){ left_width, 0 });
    wui_tk_widget_set_hidden(ide->title_tools, hide_tools);
    wui_tk_widget_set_hidden(ide->title_back, hide_nav);
    wui_tk_widget_set_hidden(ide->title_forward, hide_nav);
    if (!ide->chrome_cache_valid || ide->chrome_compact != compact) {
        wui_tk_widget_set_hidden(ide->menu_strip, ide->native_menu || compact);
        wui_tk_widget_set_hidden(ide->menu_toggle, !compact);
    }
    if (ide->title_compact != hide_title) {
        ide->title_compact = hide_title;
        wui_tk_widget_set_hidden(wui_tk_label_widget(ide->title_label), hide_title);
        wsap_ide_update_title(ide);
    }
    ide->chrome_compact = compact;
}

void wsap_ide_sync_statusbar_width(wsap_ide *ide, int width)
{
    if (!ide) return;
    bool has_ed = ide->status_has_editor;
    bool wide = width <= 0;
    int reserved = wsap_recording_fit_status(ide, width);
    if (!wide) {
        width -= reserved;
        /* The optional labels and the position reserve grow with the UI font. */
        if (ide->settings.ui_font_size > 18.0f)
            width = (int)((float)width * 18.0f / ide->settings.ui_font_size);
    }
    if (ide->status_pos_lbl) {
        /* At 36 px, the usual 14ch position reserve can fill a 320 px window. */
        const char *cls = !wide && width < 240 ? "ide-status-position compact" : "ide-status-position";
        wui_tk_widget_set_class(wui_tk_label_widget(ide->status_pos_lbl), cls);
    }
    if (ide->status_branch_btn && ide->status_branch_btn->parent) {
        wui_tk_widget_set_hidden(ide->status_branch_btn->parent,
                                 !ide->git || (!wide && width < 360));
    }
    if (ide->status_wrap_btn)
        wui_tk_widget_set_hidden(ide->status_wrap_btn, !has_ed || (!wide && width < 760));
    if (ide->status_enc_btn)
        wui_tk_widget_set_hidden(ide->status_enc_btn, !has_ed || (!wide && width < 760));
    if (ide->status_eol_btn)
        wui_tk_widget_set_hidden(ide->status_eol_btn, !has_ed || (!wide && width < 760));
    if (ide->status_lsp_btn)
        wui_tk_widget_set_hidden(ide->status_lsp_btn, !ide->status_has_lsp || (!wide && width < 640));
    if (ide->status_indent_btn)
        wui_tk_widget_set_hidden(ide->status_indent_btn, !has_ed || (!wide && width < 640));
    if (ide->status_lang_btn)
        wui_tk_widget_set_hidden(ide->status_lang_btn, !has_ed || (!wide && width < 520));
    if (ide->status_vim_btn) {
        bool show_vim = (has_ed && (wide || width >= 520)) ||
                        (ide->settings.vim_mode && (wide || width >= 440));
        wui_tk_widget_set_hidden(ide->status_vim_btn, !show_vim);
    }
}

void wsap_ide_sync_chrome(wsap_ide *ide, unsigned state, int width, bool transparent)
{
    if (!ide || !ide->title_search) return;
    unsigned docks = (unsigned)wsap_dock_is_open(ide, WSAP_DOCK_LEFT) << WSAP_DOCK_LEFT |
                     (unsigned)wsap_dock_is_open(ide, WSAP_DOCK_BOTTOM) << WSAP_DOCK_BOTTOM |
                     (unsigned)wsap_dock_is_open(ide, WSAP_DOCK_RIGHT) << WSAP_DOCK_RIGHT;
    bool back = ide->nav_pos > 1;
    bool forward = ide->nav_pos > 0 && ide->nav_pos < ide->nav_count;
    float ui_font_size = ide->settings.ui_font_size;
    wui_tk_yasl_titlebar overlay = ide->window
        ? wui_tk_yasl_window_titlebar(ide->window)
        : (wui_tk_yasl_titlebar){ 0 };
    int overlay_h = overlay.height;
    int overlay_ctrl_r = overlay.controls.width > 0
        ? overlay.controls.x + overlay.controls.width : 0;
    if (overlay_ctrl_r < 0) overlay_ctrl_r = 0;

    if (ide->chrome_cache_valid &&
        ide->chrome_state == state &&
        ide->chrome_width == width &&
        ide->chrome_transparent == transparent &&
        ide->chrome_docks == docks && ide->chrome_back == back && ide->chrome_forward == forward &&
        ide->chrome_ui_font_size == ui_font_size &&
        ide->chrome_overlay_h == overlay_h &&
        ide->chrome_overlay_ctrl_r == overlay_ctrl_r) {
        return;
    }

    bool fullscreen = (state & YASL_STATE_FULLSCREEN) != 0;
    bool csd = (state & YASL_STATE_CSD) && !fullscreen;
    bool maximized = (state & YASL_STATE_MAXIMIZED) != 0;
    bool rounded = transparent && csd && !maximized && !(state & YASL_STATE_TILED);
    bool controls_hidden = !csd && !overlay_h;
    bool width_changed = !ide->chrome_cache_valid || ide->chrome_width != width;
    if (width_changed ||
        ide->chrome_ui_font_size != ui_font_size ||
        ide->chrome_controls_hidden != controls_hidden ||
        ide->chrome_overlay_ctrl_r != overlay_ctrl_r) {
        size_titlebar(ide, width, controls_hidden, overlay_ctrl_r);
    }
    if (width_changed || ide->chrome_ui_font_size != ui_font_size) {
        wsap_ide_sync_statusbar_width(ide, width);
    }
    wui_tk_widget_set_disabled(ide->title_back, !back);
    wui_tk_widget_set_disabled(ide->title_forward, !forward);

    ide->fullscreen = fullscreen;
    if (!ide->chrome_cache_valid || ide->chrome_rounded != rounded) {
        wui_tk_widget_set_class(ide->ui_root, rounded ? "ide-root floating" : "ide-root");
    }
    static const wsap_icon_id icons[][2] = {
        [WSAP_DOCK_LEFT] = { WSAP_ICON_SIDEBAR_OFF, WSAP_ICON_SIDEBAR },
        [WSAP_DOCK_RIGHT] = { WSAP_ICON_RIGHT_SIDEBAR_OFF, WSAP_ICON_RIGHT_SIDEBAR },
        [WSAP_DOCK_BOTTOM] = { WSAP_ICON_PANEL_OFF, WSAP_ICON_PANEL },
    };
    for (int i = 0; i < 3; i++) {
        if (ide->chrome_cache_valid && !((ide->chrome_docks ^ docks) & (1u << i))) continue;
        bool open = (docks & (1u << i)) != 0;
        wsap_icon_set_button(ide->icon_cache, ide->title_docks[i], icons[i][open]);
        wui_tk_widget_set_class(wui_tk_button_widget(ide->title_docks[i]),
                                open ? "ide-icon-btn active" : "ide-icon-btn");
    }
    if (!ide->chrome_cache_valid || ide->chrome_controls_hidden != controls_hidden) {
        wui_tk_widget_set_hidden(ide->window_controls, controls_hidden);
    }
    if (overlay_h && (!ide->chrome_cache_valid ||
                      ide->chrome_overlay_h != overlay_h ||
                      ide->chrome_overlay_ctrl_r != overlay_ctrl_r)) {
        wui_tk_yasl_window_set_titlebar_style(ide->window, WUI_TK_YASL_TITLEBAR_BUTTONS);
        wui_tk_widget_set_fixed_size_px(ide->window_controls,
            (wui_tk_vec2i){ overlay_ctrl_r, overlay_h });
    }
    if (ide->maximize_btn && (!ide->chrome_cache_valid || ide->chrome_maximized != maximized)) {
        wui_tk_button_set_text(ide->maximize_btn, maximized ? "Restore" : "Maximize");
        wsap_icon_set_button(ide->icon_cache, ide->maximize_btn,
                             maximized ? WSAP_ICON_RESTORE : WSAP_ICON_MAXIMIZE);
    }
    ide->chrome_cache_valid = true;
    ide->chrome_state = state;
    ide->chrome_width = width;
    ide->chrome_transparent = transparent;
    ide->chrome_docks = docks;
    ide->chrome_back = back;
    ide->chrome_forward = forward;
    ide->chrome_ui_font_size = ui_font_size;
    ide->chrome_overlay_h = overlay_h;
    ide->chrome_overlay_ctrl_r = overlay_ctrl_r;
    ide->chrome_rounded = rounded;
    ide->chrome_controls_hidden = controls_hidden;
    ide->chrome_maximized = maximized;
}
