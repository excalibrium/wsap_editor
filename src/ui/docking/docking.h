#ifndef WSAP_UI_DOCKING_H
#define WSAP_UI_DOCKING_H

#include "ui/workspace.h"
#include "ui/dnd.h"

static inline bool wsap_is_float(int dock)
{
    return dock >= WSAP_DOCK_COUNT && dock < WSAP_DOCK_CAP;
}

bool wsap_dock_is_open(const wsap_ide *ide, int dock);
wui_tk_widget *wsap_dock_body_for(const wsap_ide *ide, int dock);
wui_tk_widget *wsap_dock_anim_create(wsap_ide *ide, int slot);
void wsap_dock_anim_destroy(wui_tk_widget *host);
void wsap_dock_set_tab_fade(wsap_ide *ide, int slot, float fade);
bool wsap_tabbar_scroll_event(wui_tk_widget *widget, const wui_tk_ui_event *ev,
                              void *remainder);
void wsap_dock_bind_root(wsap_ide *ide, wui_tk_widget *root);
void wsap_dock_bind_handle(wsap_ide *ide, wui_tk_widget *widget, int slot);
void wsap_dock_transfer(wsap_ide *ide, wsap_dock_panel_id panel, bool group,
                        int dst, size_t index);

wui_tk_yasl_window *wsap_widget_window(const wsap_ide *ide, const wui_tk_widget *widget);
bool wsap_dock_local_point(const wsap_ide *ide, int dock, wui_tk_vec2i pos, wui_tk_vec2i *local);
void wsap_dock_raise(wsap_ide *ide, int dock);
void wsap_dock_float_at(wsap_ide *ide, const wsap_dnd_payload *payload, wui_tk_vec2i pos);
wui_tk_vec2i wsap_dock_main_point(const wsap_ide *ide, const wui_tk_widget *source,
                                   wui_tk_vec2i pos);

#endif
