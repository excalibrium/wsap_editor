#ifndef WSAP_UI_SCROLLBAR_H
#define WSAP_UI_SCROLLBAR_H

#include <wui_tk/view.h>
#include "ui/theme.h"

enum { WSAP_SCROLLBAR_LANE = 10, WSAP_SCROLLBAR_PAD = 2, WSAP_SCROLLBAR_MIN = 24 };

/* For custom-painted widgets. Hit testing uses the last painted geometry.
 * Ordinary containers get the corresponding toolkit parts from editor.css. */
typedef struct wsap_scrollbar {
    wui_tk_rect2i track;
    wui_tk_rect2i thumb;
    int start, travel, grab;
    float maximum, page;
    bool horizontal, hover, dragging;
} wsap_scrollbar;

void wsap_scrollbar_paint_thumb(wui_tk_paint_context *paint, const wsap_theme *theme,
                                wui_tk_rect2i thumb, bool horizontal, bool hot);

/* viewport is local to the widget, in device pixels. page, content and offset
 * use the same unit as one another, e.g. lines or logical pixels. Pass NULL for
 * an indicator whose input is handled by its parent. */
void wsap_scrollbar_paint(wsap_scrollbar *bar, wui_tk_paint_context *paint,
                          const wsap_theme *theme, wui_tk_rect2i viewport,
                          bool horizontal, float page, float content, float offset);

void wsap_scrollbar_vertical(wsap_scrollbar *bar, wui_tk_canvas *canvas,
                             const wsap_theme *theme, wui_tk_rect2f viewport,
                             float content, float offset);

/* Updates offset on a page click or drag. Returns true when the event belongs
 * to the bar, so a click cannot also activate a row behind it. */
bool wsap_scrollbar_event(wsap_scrollbar *bar, wui_tk_widget *widget,
                          const wui_tk_ui_event *event, float *offset);

#endif
