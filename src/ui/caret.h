#ifndef WSAP_UI_CARET_H
#define WSAP_UI_CARET_H

#include <wui_tk/view.h>

/* A surface keeps its keyboard target when the window loses activation.
 * Workspace views borrow the window flag so a focus change or a new split
 * in a background window cannot restart the blink timer. */
typedef struct wsap_caret {
    const bool *window_inactive;
    uint64_t next_ms;
    bool local_inactive;
    bool off;
} wsap_caret;

/* Returns true when the widget has keyboard focus in the active window. */
static inline bool wsap_caret_active(const wsap_caret *caret, const wui_tk_widget *widget)
{
    return wui_tk_widget_has_focus(widget) &&
           !(caret->window_inactive ? *caret->window_inactive : caret->local_inactive);
}

/* Restores the visible phase without requesting a frame. */
static inline void wsap_caret_reset(wsap_caret *caret)
{
    caret->next_ms = 0u;
    caret->off = false;
}

/* An input event can restore the caret without changing any content. */
static inline void wsap_caret_restart(wsap_caret *caret, wui_tk_widget *widget)
{
    bool hidden = caret->off;
    wsap_caret_reset(caret);
    if (hidden) wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

/* Restarts the blink cycle and repaints after a focus change. */
static inline void wsap_caret_focus(wsap_caret *caret, wui_tk_widget *widget,
                                    const wui_tk_ui_event *event)
{
    if (event->kind == WUI_TK_EVENT_WINDOW_FOCUS) {
        caret->local_inactive = !event->data.window_focused;
    }
    wsap_caret_reset(caret);
    wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

/* Returns zero when this caret needs no animation. Other widget timers
 * (hover, autoscroll, and deferred parsing) run independently. */
static inline uint64_t wsap_caret_tick(wsap_caret *caret, wui_tk_widget *widget,
                                       uint64_t now_ms, bool blinking)
{
    if (!blinking || !wsap_caret_active(caret, widget)) {
        wsap_caret_reset(caret);
    } else if (!caret->next_ms || now_ms >= caret->next_ms) {
        if (caret->next_ms) {
            caret->off = !caret->off;
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
        }
        caret->next_ms = now_ms + 530u;
    }
    return caret->next_ms;
}

#endif
