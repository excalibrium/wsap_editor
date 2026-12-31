#ifndef WSAP_UI_TEXT_FIT_H
#define WSAP_UI_TEXT_FIT_H

#include <wui_tk/dpi.h>
#include <wui_tk/widget_text.h>

/* Returns the byte length of a prefix that fits in logical pixels and ends
 * at a grapheme boundary. Without a font session the caller's clip applies. */
static inline size_t wsap_fit_text(const wui_tk_widget *widget, wui_tk_text_spec spec,
                                   wui_tk_str text, float available, float *advance)
{
    if (advance) *advance = 0.0f;
    wui_tk_font_session *fonts = wui_tk_surface_fonts(wui_tk_widget_surface(widget));
    if (!fonts) return text.len;
    wui_tk_font_text_style font = wui_tk_widget_text_font(widget, spec);
    float scale = wui_tk_widget_scale(widget), width = 0;
    size_t fit = 0;
    if (wui_tk_font_fit_text(fonts, &font, text, available * scale, &fit, &width) != WUI_TK_OK)
        return text.len;
    if (advance) *advance = width / scale;
    return fit;
}

/* Reserves space for a trailing ellipsis if the line overflows. On truncation,
 * advance receives the logical width of the retained prefix when non-NULL. */
static inline size_t wsap_elide_text(const wui_tk_widget *widget, wui_tk_text_spec spec,
                                     wui_tk_str text, float available, float *advance)
{
    if (wui_tk_widget_measure_text(widget, spec, text).x <= available) return text.len;
    float dots = wui_tk_widget_measure_text(widget, spec, WUI_TK_LIT("…")).x;
    return wsap_fit_text(widget, spec, text, available - dots, advance);
}

#endif
