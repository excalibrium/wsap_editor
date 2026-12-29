#include "ui/scrollbar.h"

#include <math.h>
#include <wui_tk/dpi.h>

void wsap_scrollbar_paint_thumb(wui_tk_paint_context *paint, const wsap_theme *theme,
                                wui_tk_rect2i thumb, bool horizontal, bool hot)
{
    int thickness = wui_tk_widget_px(paint->widget, hot ? 6 : 4);
    int radius = wui_tk_widget_px(paint->widget, hot ? 3 : 2);
    if (horizontal) {
        thumb.y += (thumb.height - thickness) / 2;
        thumb.height = thickness;
    } else {
        thumb.x += (thumb.width - thickness) / 2;
        thumb.width = thickness;
    }
    wui_tk_color color = wui_tk_color_scale_alpha(theme->fg_muted, hot ? 0.65f : 0.35f);
    float opacity = paint->widget ? wui_tk_css_effective_opacity(&paint->widget->style) : 1;
    wui_tk_paint_rounded_rect(paint, thumb, radius, wui_tk_color_opacity(color, opacity));
}

void wsap_scrollbar_paint(wsap_scrollbar *bar, wui_tk_paint_context *paint,
                          const wsap_theme *theme, wui_tk_rect2i viewport,
                          bool horizontal, float page, float content, float offset)
{
    wsap_scrollbar indicator = { 0 };
    if (!bar) bar = &indicator;
    int lane = wui_tk_widget_px(paint->widget, WSAP_SCROLLBAR_LANE);
    int pad = wui_tk_widget_px(paint->widget, WSAP_SCROLLBAR_PAD);
    int run = (horizontal ? viewport.width : viewport.height) - pad * 2;
    int cross = horizontal ? viewport.height : viewport.width;
    if (!isfinite(page) || !isfinite(content) || !isfinite(offset) ||
        content <= page || page <= 0 || run <= 0 || cross < lane) {
        bar->track = (wui_tk_rect2i){0};
        bar->hover = false;
        bar->travel = 0;
        return;
    }

    bar->horizontal = horizontal;
    bar->maximum = content - page;
    bar->page = page;
    int minimum = wui_tk_widget_px(paint->widget, WSAP_SCROLLBAR_MIN);
    double thumb_ratio = (double)page / (double)content;
    if (!isfinite(thumb_ratio)) thumb_ratio = 0.0;
    if (thumb_ratio < 0.0) thumb_ratio = 0.0;
    if (thumb_ratio > 1.0) thumb_ratio = 1.0;
    int length = wui_tk_clamp_i32((int)((double)run * thumb_ratio), wui_tk_min_i32(minimum, run), run);
    bar->travel = run - length;
    bar->start = (horizontal ? viewport.x : viewport.y) + pad;
    double pos_ratio = bar->maximum > 0.0f ? (double)offset / (double)bar->maximum : 0.0;
    if (!isfinite(pos_ratio) || pos_ratio < 0.0) pos_ratio = 0.0;
    if (pos_ratio > 1.0) pos_ratio = 1.0;
    int at = bar->start + (int)((double)bar->travel * pos_ratio);
    bar->track = viewport;
    if (horizontal) {
        bar->track.y += viewport.height - lane;
        bar->track.height = lane;
        bar->thumb = (wui_tk_rect2i){ at, bar->track.y, length, lane };
    } else {
        bar->track.x += viewport.width - lane;
        bar->track.width = lane;
        bar->thumb = (wui_tk_rect2i){ bar->track.x, at, lane, length };
    }
    wsap_scrollbar_paint_thumb(paint, theme, bar->thumb, horizontal, bar->hover || bar->dragging);
}

void wsap_scrollbar_vertical(wsap_scrollbar *bar, wui_tk_canvas *canvas,
                             const wsap_theme *theme, wui_tk_rect2f viewport,
                             float content, float offset)
{
    float scale = wui_tk_widget_scale(canvas->pixels->widget);
    wsap_scrollbar_paint(bar, canvas->pixels, theme, wui_tk_rect_to_px(scale, viewport),
                         false, viewport.height, content, offset);
}

bool wsap_scrollbar_event(wsap_scrollbar *bar, wui_tk_widget *widget,
                          const wui_tk_ui_event *event, float *offset)
{
    if (event->kind == WUI_TK_EVENT_CAPTURE_LOST) {
        if (bar->dragging) {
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
    if (bar->dragging) {
        if (p->kind == WUI_TK_POINTER_RELEASE && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
            bar->dragging = false;
            wui_tk_widget_release_pointer(widget);
        } else if (p->kind == WUI_TK_POINTER_MOTION && bar->travel > 0) {
            int at = wui_tk_clamp_i32(along - bar->grab - bar->start, 0, bar->travel);
            *offset = bar->maximum * ((float)at / bar->travel);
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
            wui_tk_widget_capture_pointer(widget);
        } else {
            float delta = along < start ? -bar->page : bar->page;
            *offset = wui_tk_clamp_f(*offset + delta, 0, bar->maximum);
        }
        wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
        return true;
    }
    return p->kind == WUI_TK_POINTER_MOTION;
}
