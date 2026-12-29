#ifndef WSAP_UI_SYMBOL_PICKER_H
#define WSAP_UI_SYMBOL_PICKER_H

#include <wui_tk/custom.h>

#include "ui/workspace.h"

/* Height of both lines, including row padding, in logical pixels. */
float wsap_symbol_row_height(const wsap_ide *ide);

/* Paints a project symbol and its location. Matches are byte offsets into the name. */
void wsap_symbol_row_paint(const wsap_ide *ide, const wui_tk_widget *widget,
                           wui_tk_canvas *canvas, wui_tk_rect2f row, size_t index,
                           bool hovered, const uint32_t *matches, size_t count);

/* Creates a non-editable source pane owned by parent. */
wui_tk_widget *wsap_symbol_preview_new(wui_tk_widget *parent, wsap_ide *ide);

/* Centers the preview on the current selection without opening a workspace tab. */
void wsap_symbol_preview_update(wui_tk_widget *widget);

#endif
