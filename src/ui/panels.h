#ifndef WSAP_UI_PANELS_H
#define WSAP_UI_PANELS_H

#include "ui/workspace.h"

/* Rebuilds the contents of the left dock matching ide->left_panel. */
void wsap_panels_rebuild_left(wsap_ide *ide);

/* Rebuilds the contents of the right dock matching ide->right_panel. */
void wsap_panels_rebuild_right(wsap_ide *ide);

/* Rebuilds the contents of the bottom dock matching ide->bottom_panel. */
void wsap_panels_rebuild_bottom(wsap_ide *ide);

void wsap_panels_rebuild_for(wsap_ide *ide, wsap_dock_panel_id panel_id);
void wsap_panels_reset_project_scroll(wsap_ide *ide);
wui_tk_widget *wsap_panels_project_tree(wsap_ide *ide);
void wsap_panels_rebuild_slot(wsap_ide *ide, int dock);

/* Rebuilds all edge and floating groups. */
void wsap_panels_rebuild_all(wsap_ide *ide);

/* Collapses the selected expandable variable in the Debug panel (or toggles
 * the Variables section when no expandable variable is selected) and rebuilds
 * the dock hosting the Debug panel. */
void wsap_panels_debug_collapse_selected(wsap_ide *ide);

/* Allocates and attaches the private panel state for ide, including per-dock
 * animation and scroll state. Returns true without changing existing state
 * when ide->panel_state is non-NULL, and false when ide is NULL or allocation
 * fails, leaving ide->panel_state NULL. Call after clearing the wsap_ide
 * storage and before any other panel function. */
bool wsap_panels_init(wsap_ide *ide);

/* Releases panel-owned async jobs, overlay tickers, and the private panel state
 * attached to ide, and clears ide->panel_state. Does nothing when ide or its
 * panel state is NULL. Call from wsap_ide_destroy() before the wsap_ide storage
 * is freed or reused. */
void wsap_panels_cleanup(wsap_ide *ide);

/* Expands or collapses the selected Git status entry's inline hunks and
 * rebuilds the dock hosting the Git panel. Does nothing when the Changes tab
 * is inactive or the selected index does not name a status entry. */
void wsap_panels_git_set_selected_expanded(wsap_ide *ide, bool expanded);

/* Navigate or open the current Git History row. */
bool wsap_panels_git_history_action(wsap_ide *ide, wsap_action_id action);
/* Highlight the corresponding History row without taking editor focus. */
void wsap_panels_git_reveal_commit(wsap_ide *ide, const char *hash);
void wsap_panels_git_set_shortstat(wsap_ide *ide, const char *hash, wsap_git_shortstat totals);

/* Collapses or expands the selected outline symbol when it has visible child
 * symbols and rebuilds the dock hosting the Outline panel. Does nothing when
 * no outline symbol is selected or the selected symbol has no children. */
void wsap_panels_outline_set_selected_collapsed(wsap_ide *ide, bool collapsed);

/* Collapses or expands the active Settings Editor navigation category and
 * refreshes open Settings Editor views. Entries outside the supported range
 * select the first category. */
void wsap_panels_settings_set_nav_collapsed(wsap_ide *ide, bool collapsed);

/* Builds the interactive Settings Editor tab root widget. */
wui_tk_widget *wsap_panels_build_settings_view(wsap_ide *ide);

/* Refreshes the open Settings page after a picker changes an option. */
void wsap_panels_refresh_settings(wsap_ide *ide);

/* Builds the interactive Keymap Editor tab root widget. */
wui_tk_widget *wsap_panels_build_keymap_view(wsap_ide *ide);

/* Builds the Zed-style Project Diagnostics center tab root widget. */
wui_tk_widget *wsap_panels_build_diagnostics_view(wsap_ide *ide);

/* Builds the clean minimalist Welcome tab root widget. */
wui_tk_widget *wsap_panels_build_welcome_view(wsap_ide *ide);

/* Opens a contextual popup menu at pos for the active editor, project row, or tab. */
void wsap_panels_open_editor_context_menu(wsap_ide *ide, wui_tk_vec2i pos);
void wsap_panels_open_project_context_menu(wsap_ide *ide, wui_tk_vec2i pos);
void wsap_panels_open_tab_context_menu(wsap_ide *ide, size_t pane_idx,
                                       size_t tab_idx, wui_tk_vec2i pos);
void wsap_panels_open_terminal_context_menu(wsap_ide *ide,
                                            wsap_terminal_view *tv,
                                            wui_tk_vec2i pos);
enum { WSAP_APP_MENU_COUNT = 8 };
extern const char *const wsap_app_menu_names[WSAP_APP_MENU_COUNT];
typedef struct wsap_app_menu {
    wui_tk_menu_item items[32];
    int count;
} wsap_app_menu;

void wsap_panels_build_app_menu(wsap_ide *ide, int menu_index, wsap_app_menu *menu);
bool wsap_panels_invoke_menu(wsap_ide *ide, int32_t action_id);
#ifdef __APPLE__
void wsap_macos_menu_install(wsap_ide *ide);
void wsap_macos_menu_remove(wsap_ide *ide);
void wsap_macos_menu_open(wsap_ide *ide, int index);
#endif
void wsap_panels_open_app_menu(wsap_ide *ide, int menu_index);

#endif /* WSAP_UI_PANELS_H */
