#include "ui/mono.h"

#include <math.h>
#include <string.h>

bool wsap_mono_set_family(wsap_mono_metrics *metrics, const char *family)
{
    if (!family || !*family || !strcmp(family, "monospace") ||
        strlen(family) >= sizeof(metrics->family)) family = "";
    if (!strcmp(metrics->family, family)) return false;
    memcpy(metrics->family, family, strlen(family) + 1);
    metrics->size_px = 0;
    return true;
}

bool wsap_mono_sync(wsap_mono_metrics *metrics, const wui_tk_widget *widget,
                    wui_tk_font_session *fonts, float logical_px)
{
    wui_tk_font_text_style font = wsap_mono_font(metrics, widget, logical_px, false, false);
    float scale = font.device_pixel_ratio;
    uint64_t epoch = 0;
    if (fonts) wui_tk_font_get_epoch(fonts, &epoch);
    if (metrics->scale == scale && metrics->size_px == font.size_px &&
        metrics->font_epoch == epoch) return false;

    /* Average a run instead of rounding each column. Only the grid fallback
     * places every cell at a whole-pixel advance. */
    float est = isfinite(font.size_px) ? font.size_px * 0.60f + 0.5f : 0.0f;
    if (est < 0.0f) est = 0.0f;
    if (est > 16384.0f) est = 16384.0f;
    int fallback = wui_tk_max_i32(wui_tk_px(scale, 6), (int)est);
    wui_tk_grid_text_style grid = { .advance = wui_tk_max_i32(1, fallback) };
    wui_tk_str sample = WUI_TK_LIT("0123456789abcdef");
    wui_tk_vec2f size = wui_tk_measure_font_px(fonts, sample, &font, grid);
    if (fonts) wui_tk_font_get_epoch(fonts, &epoch);
    metrics->font_epoch = epoch;
    metrics->scale = scale;
    metrics->size_px = font.size_px;
    metrics->advance = size.x > (float)sample.len ? size.x / (float)sample.len : (float)grid.advance;
    metrics->line_height = size.y;
    return true;
}

void wsap_mono_paint(wui_tk_paint_context *paint, wui_tk_rect2i rect, wui_tk_str text,
                     wui_tk_color color, wui_tk_font_session *fonts,
                     wui_tk_font_text_style font, int cell_w)
{
    wui_tk_grid_text_style grid = {
        .advance = cell_w,
        .cell_h = rect.height,
        .flags = (uint16_t)((font.weight >= 600u ? WUI_TK_GRID_TEXT_BOLD : 0u) |
                            (font.italic ? WUI_TK_GRID_TEXT_ITALIC : 0u)),
    };
    wui_tk_paint_font_px(paint, rect, text, color, fonts ? &font : NULL, grid);
}
