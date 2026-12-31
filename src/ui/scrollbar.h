#ifndef WSAP_UI_SCROLLBAR_H
#define WSAP_UI_SCROLLBAR_H

#include <wui_tk/view.h>
#include "ui/theme/theme.h"

/* The lane takes the pointer, also where the thin bar at rest does not show. */
enum { WSAP_SCROLLBAR_LANE = 10, WSAP_SCROLLBAR_MIN = 24 };

/* A custom widget's thumb geometry in local device pixels. The page and
 * maximum use the widget's scroll units, including subpixel offsets. */
typedef struct wsap_scrollbar {
    wui_tk_rect2i track;
    wui_tk_rect2i thumb;
    int start, travel, grab, last_pos;
    double maximum, page;
    bool horizontal, hover, dragging;
} wsap_scrollbar;

/* Releases a thumb drag on widget and clears the bar's hit targets and scroll range. */
void wsap_scrollbar_reset(wsap_scrollbar *bar, wui_tk_widget *widget);

/* Updates the thumb and hit targets without painting. Returns true if the
 * visible thumb moved, appeared, or disappeared. */
bool wsap_scrollbar_layout(wsap_scrollbar *bar, wui_tk_widget *widget,
                           wui_tk_rect2i viewport, bool horizontal,
                           double page, double content, double offset);

/* Updates a vertical scrollbar in widget-local logical pixels, including its hit targets. */
void wsap_scrollbar_layout_vertical(wsap_scrollbar *bar, wui_tk_widget *widget,
                                    wui_tk_rect2f viewport, double content, double offset);

/* Paints a thumb in widget-local device pixels using the current hover or drag state. */
void wsap_scrollbar_paint_thumb(const wsap_scrollbar *bar, wui_tk_paint_context *paint,
                                const wsap_theme *theme);

/* Paints a scrollbar in widget-local device pixels. Pass page, content, and offset
 * in the same units and NULL for a noninteractive indicator. Removes the hit
 * targets and ends any drag when the bar disappears. */
void wsap_scrollbar_paint(wsap_scrollbar *bar, wui_tk_paint_context *paint,
                          const wsap_theme *theme, wui_tk_rect2i viewport,
                          bool horizontal, double page, double content, double offset);

/* Paints a vertical scrollbar in logical pixels. Pass NULL for a noninteractive indicator. */
void wsap_scrollbar_vertical(wsap_scrollbar *bar, wui_tk_canvas *canvas,
                             const wsap_theme *theme, wui_tk_rect2f viewport,
                             double content, double offset);

/* Updates offset on a page click or drag. Returns true when the event belongs
 * to the bar, so a click cannot also activate a row behind it. */
bool wsap_scrollbar_event(wsap_scrollbar *bar, wui_tk_widget *widget,
                          const wui_tk_ui_event *event, double *offset);

#endif
