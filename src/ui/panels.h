#ifndef WSAP_UI_PANELS_H
#define WSAP_UI_PANELS_H

#include "ui/workspace.h"

/* Rebuilds the contents of the left dock matching ide->left_panel. */
void wsap_panels_rebuild_left(wsap_ide *ide);

/* Rebuilds the contents of the right dock matching ide->right_panel. */
void wsap_panels_rebuild_right(wsap_ide *ide);

/* Rebuilds the contents of the bottom dock matching ide->bottom_panel. */
void wsap_panels_rebuild_bottom(wsap_ide *ide);

/* Rebuilds all three dock panels. */
void wsap_panels_rebuild_all(wsap_ide *ide);

/* Collapses the selected expandable variable in the Debug panel (or toggles
 * the Variables section when no expandable variable is selected) and rebuilds
 * the dock hosting the Debug panel. */
void wsap_panels_debug_collapse_selected(wsap_ide *ide);

/* Builds the interactive Settings Editor tab root widget. */
wui_tk_widget *wsap_panels_build_settings_view(wsap_ide *ide);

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
void wsap_panels_open_app_menu(wsap_ide *ide, int menu_index);

#endif /* WSAP_UI_PANELS_H */
