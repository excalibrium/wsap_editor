#include "ui/scrollbar.h"

#include <math.h>
#include <wui_tk/dpi.h>

void wsap_scrollbar_reset(wsap_scrollbar *bar, wui_tk_widget *widget)
{
    if (bar->dragging) wui_tk_widget_release_pointer(widget);
    *bar = (wsap_scrollbar){0};
}

void wsap_scrollbar_paint_thumb(const wsap_scrollbar *bar, wui_tk_paint_context *paint,
                                const wsap_theme *theme)
{
    if (!bar || !paint || !theme || !bar->thumb.width || !bar->thumb.height) return;
    /* The same sizes and opacities as the scrollbar parts in editor.css. */
    wui_tk_rect2i thumb = bar->thumb;
    bool hot = bar->hover || bar->dragging;
    int thickness = wui_tk_widget_px(paint->widget, hot ? 6.0f : 2.0f);
    int radius = wui_tk_widget_px(paint->widget, hot ? 3.0f : 1.0f);
    int inset = wui_tk_widget_px(paint->widget, hot ? 1.0f : 0.0f);
    if (bar->horizontal) {
        thumb.y += thumb.height - inset - thickness;
        thumb.height = thickness;
    } else {
        thumb.x += thumb.width - inset - thickness;
        thumb.width = thickness;
    }
    wui_tk_color color = wui_tk_color_scale_alpha(theme->fg_muted, bar->dragging ? 1.0f : hot ? 0.65f : 0.5f);
    float opacity = paint->widget ? wui_tk_css_effective_opacity(&paint->widget->style) : 1;
    wui_tk_paint_rounded_rect(paint, thumb, radius, wui_tk_color_opacity(color, opacity));
}

bool wsap_scrollbar_layout(wsap_scrollbar *bar, wui_tk_widget *widget,
                           wui_tk_rect2i viewport, bool horizontal,
                           double page, double content, double offset)
{
    wui_tk_rect2i previous = bar->thumb;
    int lane = wui_tk_widget_px(widget, WSAP_SCROLLBAR_LANE);
    int minimum = wui_tk_max_i32(1, wui_tk_widget_px(widget, WSAP_SCROLLBAR_MIN));
    int run = horizontal ? viewport.width : viewport.height;
    int cross = horizontal ? viewport.height : viewport.width;
    if (!isfinite(page) || !isfinite(content) || !isfinite(offset) ||
        content <= page || page <= 0 || run <= minimum || lane <= 0 || cross < lane) {
        wsap_scrollbar_reset(bar, widget);
        return previous.width > 0;
    }

    bar->horizontal = horizontal;
    bar->maximum = content - page;
    bar->page = page;
    int length = wui_tk_clamp_i32((int)(run * (page / content)), minimum, run - 1);
    bar->travel = run - length;
    if (bar->dragging) bar->grab = wui_tk_min_i32(bar->grab, length - 1);
    bar->start = horizontal ? viewport.x : viewport.y;
    double pos_ratio = fmax(0, fmin(1, offset / bar->maximum));
    int at = wui_tk_sat_i32((int64_t)bar->start + (int)round(bar->travel * pos_ratio));
    bar->track = viewport;
    if (horizontal) {
        bar->track.y = wui_tk_sat_i32((int64_t)viewport.y + viewport.height - lane);
        bar->track.height = lane;
        bar->thumb = (wui_tk_rect2i){ at, bar->track.y, length, lane };
    } else {
        bar->track.x = wui_tk_sat_i32((int64_t)viewport.x + viewport.width - lane);
        bar->track.width = lane;
        bar->thumb = (wui_tk_rect2i){ bar->track.x, at, lane, length };
    }
    return !wui_tk_rect2i_eq(previous, bar->thumb);
}

void wsap_scrollbar_layout_vertical(wsap_scrollbar *bar, wui_tk_widget *widget,
                                    wui_tk_rect2f viewport, double content, double offset)
{
    wsap_scrollbar_layout(bar, widget, wui_tk_rect_to_px(wui_tk_widget_scale(widget), viewport),
                          false, viewport.height, content, offset);
}

void wsap_scrollbar_paint(wsap_scrollbar *bar, wui_tk_paint_context *paint,
                          const wsap_theme *theme, wui_tk_rect2i viewport,
                          bool horizontal, double page, double content, double offset)
{
    wsap_scrollbar indicator = { 0 };
    if (!bar) bar = &indicator;
    wsap_scrollbar_layout(bar, (wui_tk_widget *)paint->widget, viewport, horizontal, page, content, offset);
    wsap_scrollbar_paint_thumb(bar, paint, theme);
}

void wsap_scrollbar_vertical(wsap_scrollbar *bar, wui_tk_canvas *canvas,
                             const wsap_theme *theme, wui_tk_rect2f viewport,
                             double content, double offset)
{
    wsap_scrollbar indicator = {0};
    if (!bar) bar = &indicator;
    wsap_scrollbar_layout_vertical(bar, (wui_tk_widget *)canvas->pixels->widget, viewport, content, offset);
    wsap_scrollbar_paint_thumb(bar, canvas->pixels, theme);
}

bool wsap_scrollbar_event(wsap_scrollbar *bar, wui_tk_widget *widget,
                          const wui_tk_ui_event *event, double *offset)
{
    if (event->kind == WUI_TK_EVENT_CAPTURE_LOST) {
        if (bar->dragging || bar->hover) {
            bar->hover = bar->dragging = false;
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
        }
        return false;
    }
    if (event->kind != WUI_TK_EVENT_POINTER) return false;
    const wui_tk_pointer_event *p = &event->data.pointer;
    if (p->kind == WUI_TK_POINTER_SCROLL) return false;
    wui_tk_vec2i pos = wui_tk_widget_to_local(widget, p->pos);
    bool inside = p->kind != WUI_TK_POINTER_LEAVE &&
                  (bar->dragging || !wui_tk_widget_is_captured(widget)) &&
                  wui_tk_rect2i_contains(bar->track, pos);
    if (inside != bar->hover) {
        bar->hover = inside;
        wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    }
    int along = bar->horizontal ? pos.x : pos.y;
    int pointer = bar->horizontal ? p->pos.x : p->pos.y;
    if (bar->dragging) {
        bool release = p->kind == WUI_TK_POINTER_RELEASE && p->button == WUI_TK_POINTER_BUTTON_PRIMARY;
        /* A release can include the final motion. A stationary click must
         * preserve the exact offset even when many rows share a thumb pixel. */
        if ((p->kind == WUI_TK_POINTER_MOTION || release) && pointer != bar->last_pos && bar->travel > 0) {
            bar->last_pos = pointer;
            int at = wui_tk_clamp_i32(wui_tk_sat_i32((int64_t)along - bar->grab - bar->start),
                                      0, bar->travel);
            *offset = bar->maximum * ((double)at / bar->travel);
        }
        if (release) {
            bar->dragging = false;
            wui_tk_widget_release_pointer(widget);
        }
        wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
        return true;
    }
    if (!inside) return false;
    if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
        int start = bar->horizontal ? bar->thumb.x : bar->thumb.y;
        if (wui_tk_rect2i_contains(bar->thumb, pos)) {
            bar->dragging = true;
            bar->grab = along - start;
            bar->last_pos = pointer;
            wui_tk_widget_capture_pointer(widget);
        } else {
            double delta = along < start ? -bar->page : bar->page;
            *offset = fmax(0, fmin(bar->maximum, *offset + delta));
        }
        wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
        return true;
    }
    return p->kind == WUI_TK_POINTER_MOTION;
}
