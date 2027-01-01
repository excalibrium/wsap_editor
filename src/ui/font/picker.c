#include "ui/font/picker.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <wui_tk/custom.h>

#include "ui/modals.h"
#include "ui/theme/theme.h"

enum { SIZE_ROW = 46 };

/* Keep the decimal separator independent of the process locale. A pasted
 * value can include the unit shown in Settings. */
static bool parse_size(const char *text, int maximum, float *out)
{
    while (isspace((unsigned char)*text)) ++text;
    if (!isdigit((unsigned char)*text)) return false;
    double value = 0;
    while (isdigit((unsigned char)*text)) {
        value = value * 10 + (*text++ - '0');
        if (value > maximum) return false;
    }
    if (*text == '.' || *text == ',') {
        ++text;
        double place = 0.1;
        while (isdigit((unsigned char)*text)) {
            value += (*text++ - '0') * place;
            place *= 0.1;
        }
    }
    while (isspace((unsigned char)*text)) ++text;
    if (text[0] == 'p' && text[1] == 'x') text += 2;
    while (isspace((unsigned char)*text)) ++text;
    if (*text || value < WSAP_MIN_FONT_SIZE || value > maximum) return false;
    *out = (float)value;
    return true;
}

static void size_changed(wui_tk_input *input, void *data)
{
    wsap_font_picker *picker = data;
    picker->valid = parse_size(wui_tk_input_text(input), picker->maximum, &picker->size);
    wui_tk_widget_invalidate_flags(&picker->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    wsap_modals_refresh(picker->ide);
}

static void size_submitted(wui_tk_input *input, void *data)
{
    (void)input;
    wsap_font_picker *picker = data;
    wsap_modals_confirm(picker->ide, false);
}

void wsap_font_picker_focus(wsap_font_picker *picker)
{
    if (!picker) return;
    wui_tk_widget_focus(wui_tk_input_widget(picker->input));
    wui_tk_input_select_all(picker->input);
}

static wui_tk_vec2f size_measure(const wui_tk_widget *widget, wui_tk_constraintsf limits)
{
    (void)widget;
    return (wui_tk_vec2f){ limits.min.x, SIZE_ROW };
}

static void size_layout(wui_tk_widget *widget, wui_tk_rect2f bounds)
{
    wsap_font_picker *picker = WUI_TK_CONTAINER_OF(widget, wsap_font_picker, widget);
    wui_tk_custom_place_child(wui_tk_input_widget(picker->input),
                              (wui_tk_rect2f){ 46, 8, 88, 30 });
    (void)bounds;
}

static void caption(const wui_tk_widget *widget, wui_tk_canvas *canvas, const char *text,
                    wui_tk_color color, wui_tk_rect2f rect)
{
    if (rect.width <= 0) return;
    wui_tk_text_spec font = { .family = widget->style.font_family, .size = 13 };
    wui_tk_canvas_text(canvas, rect, wui_tk_str_from(text, strlen(text)), color, font);
}

static void size_paint(const wui_tk_widget *widget, wui_tk_canvas *canvas)
{
    const wsap_font_picker *picker = WUI_TK_CONTAINER_OF(widget, wsap_font_picker, widget);
    const wsap_theme *theme = picker->ide->theme;
    if (!theme) theme = wsap_theme_at(0);
    float width = canvas->bounds.width;
    float scale = wui_tk_widget_scale(widget);
    caption(widget, canvas, "Size", theme->fg, (wui_tk_rect2f){ 12, 0, 34, SIZE_ROW });
    caption(widget, canvas, "px", theme->fg_muted, (wui_tk_rect2f){ 142, 0, 24, SIZE_ROW });
    char status[80];
    if (picker->valid)
        snprintf(status, sizeof(status), "%g device px at %g%%", picker->size * scale, scale * 100);
    else
        snprintf(status, sizeof(status), "Enter %d to %d px", WSAP_MIN_FONT_SIZE, picker->maximum);
    caption(widget, canvas, status, picker->valid ? theme->fg_muted : theme->error,
            (wui_tk_rect2f){ 176, 0, width - 188, SIZE_ROW });
    wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ 0, canvas->bounds.height - 1, width, 1 }, theme->border);
}

static const wui_tk_widget_ops SIZE_OPS = {
    .name = "wsap_font_size",
    .measure = size_measure,
    .layout = size_layout,
    .paint = size_paint,
    .clip_children = true,
};

wsap_font_picker *wsap_font_picker_new(wui_tk_widget *parent, wsap_ide *ide, float size)
{
    wsap_font_picker *picker = calloc(1, sizeof(*picker));
    if (!picker) return NULL;
    picker->ide = ide;
    picker->size = size;
    picker->valid = true;
    picker->maximum = ide->modal_kind == WSAP_MODAL_UI_FONT ? WSAP_MAX_UI_FONT_SIZE : WSAP_MAX_TEXT_FONT_SIZE;
    wui_tk_widget_init(&picker->widget, &SIZE_OPS, picker);
    picker->widget.impl.owns_storage = true;
    wui_tk_widget_set_class(&picker->widget, "ide-font-picker");
    char value[32];
    snprintf(value, sizeof(value), "%.7g", size);
    picker->input = wui_tk_input_new(&picker->widget, value);
    if (!picker->input || !wui_tk_widget_add_child(parent, &picker->widget)) {
        wui_tk_widget_destroy(&picker->widget);
        return NULL;
    }
    wui_tk_widget_set_accessible_name(wui_tk_input_widget(picker->input), "Font size in pixels");
    wui_tk_input_on_change(picker->input, size_changed, picker);
    wui_tk_input_on_submit(picker->input, size_submitted, picker);
    return picker;
}
