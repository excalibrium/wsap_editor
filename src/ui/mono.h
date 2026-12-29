#ifndef WSAP_UI_MONO_H
#define WSAP_UI_MONO_H

#include <wui_tk/widget_text.h>

/* Cached device-pixel measurements for one view. Keep the fractional
 * advance until layout resolves a column boundary. */
typedef struct wsap_mono_metrics {
    char family[128]; /* Same capacity as a toolkit font-family declaration. */
    uint64_t font_epoch;
    float scale;
    float size_px;
    float advance;
    float line_height; /* Zero when the view must supply a fallback. */
} wsap_mono_metrics;

/* Copies a family name and invalidates its measurements. Returns true on change. */
bool wsap_mono_set_family(wsap_mono_metrics *metrics, const char *family);

/* Use the same family for layout, painting, and cursor positioning. */
static inline wui_tk_font_text_style wsap_mono_font(const wsap_mono_metrics *metrics,
                                                    const wui_tk_widget *widget,
                                                    int logical_px, bool bold, bool italic)
{
    return wui_tk_widget_text_font(widget, (wui_tk_text_spec){
        .family = metrics->family[0] ? metrics->family : "monospace",
        .role = bold ? WUI_TK_FONT_MONO_BOLD : WUI_TK_FONT_MONO,
        .weight = bold ? 700u : 400u,
        .italic = italic,
        .size = (float)logical_px,
    });
}

/* Refreshes zero-initialized metrics when the display scale, logical font size,
 * or font epoch changes. Returns true when the view must recalculate its geometry.
 * Pass the same font session throughout the view's lifetime, or NULL for grid text. */
bool wsap_mono_sync(wsap_mono_metrics *metrics, const wui_tk_widget *widget,
                    wui_tk_font_session *fonts, int logical_px);

/* Draws one line with the measured style, or grid text at cell_w when fonts is NULL. */
void wsap_mono_paint(wui_tk_paint_context *paint, wui_tk_rect2i rect, wui_tk_str text,
                     wui_tk_color color, wui_tk_font_session *fonts,
                     wui_tk_font_text_style font, int cell_w);

#endif
