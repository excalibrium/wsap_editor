#include "shell/status_bar.h"

#include "paint/text_run.h"
#include "ui/css.h"
#include "ui/debug.h"
#include "ui/paint.h"
#include "ui/widget_ops.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The colors of the bar when the sheet sets none. */
#define STATUS_BG 0xFF252526
#define STATUS_FG 0xFFCCCCCC

struct ui_status_state {
    char *name;
    uint32_t line;
    uint32_t column;
    char encoding[16];
    char ending[8];
    bool modified;
};

static struct ui_status_bar *bar_of(const struct ui_widget *widget)
{
    return ui_container_of((struct ui_widget *)widget, struct ui_status_bar,
                           widget);
}

static const char *status_name(const struct ui_status_state *state)
{
    return state && state->name ? state->name : "Untitled";
}

/* Returns the last path component of `name`. */
static const char *base_name(const char *name)
{
    const char *slash = name ? strrchr(name, '/') : NULL;
    return slash && slash[1] ? slash + 1 : name;
}

/* Returns the largest length up to `room` that ends after a whole code point
 * of `name`. A name that ends inside a UTF-8 sequence loses that sequence. */
static size_t name_cut(const char *name, size_t length, size_t room)
{
    size_t cut = length <= room ? length : room;
    if (cut < length)
        while (cut > 0 && ((unsigned char)name[cut] & 0xC0) == 0x80)
            cut--;
    /* Find the lead byte of the last sequence, and drop the sequence if it
     * has fewer bytes than its lead byte asks for. */
    size_t lead = cut;
    while (lead > 0 && cut - lead < 3 &&
           ((unsigned char)name[lead - 1] & 0xC0) == 0x80)
        lead--;
    if (lead == 0)
        return cut;
    unsigned char byte = (unsigned char)name[lead - 1];
    size_t need = (byte & 0xE0) == 0xC0 ? 2
                : (byte & 0xF0) == 0xE0 ? 3
                : (byte & 0xF8) == 0xF0 ? 4 : 1;
    return cut - (lead - 1) < need ? lead - 1 : cut;
}

/* Writes the status line. The fixed fields come first: the modified flag, the
 * caret, the encoding, and the line ending. The name gets the space that is
 * left, and a cut ends on a code point boundary. */
static size_t status_text(const struct ui_status_state *state, char *out,
                          size_t capacity)
{
    if (out && capacity)
        out[0] = '\0';
    if (!state || !out || !capacity)
        return 0;
    char tail[96];
    int tail_length = snprintf(tail, sizeof(tail), "%s  Ln %llu, Col %llu  %s  %s",
                               state->modified ? "*" : "",
                               (unsigned long long)state->line + 1,
                               (unsigned long long)state->column + 1,
                               state->encoding[0] ? state->encoding : "UTF-8",
                               state->ending[0] ? state->ending : "LF");
    if (tail_length < 0)
        return 0;
    size_t fixed = (size_t)tail_length < sizeof(tail) ? (size_t)tail_length
                                                      : sizeof(tail) - 1;
    if (fixed >= capacity) {
        /* The buffer cannot hold the fixed fields. The fields are ASCII, so
         * any cut is a code point boundary. */
        memcpy(out, tail, capacity - 1);
        out[capacity - 1] = '\0';
        return capacity - 1;
    }
    const char *name = base_name(status_name(state));
    size_t take = name_cut(name, strlen(name), capacity - 1 - fixed);
    memcpy(out, name, take);
    memcpy(out + take, tail, fixed);
    out[take + fixed] = '\0';
    return take + fixed;
}

/* The inner area of the bar, in local coordinates. */
static struct insets2i status_padding(const struct ui_widget *widget)
{
    struct insets2i pad =
        ui_ctx_insets(&widget->style_scale, widget->style.padding, 0);
    int border = ui_widget_border_width(widget);
    pad.top += border;
    pad.right += border;
    pad.bottom += border;
    pad.left += border;
    return pad;
}

static struct rect2i status_content_rect(const struct ui_widget *widget,
                                         struct vector2i size)
{
    return rect2i_apply_insets((struct rect2i){ .size = size },
                               status_padding(widget));
}

static int status_content_height(const struct ui_widget *widget)
{
    struct ui_text_style cells = ui_widget_text_style(&widget->style_scale);
    int height = ui_css_resolve_int(widget->style.height, 0, 2 * cells.cell_h,
                                    &widget->style_scale, true);
    return height > 0 ? height : cells.cell_h;
}

static struct vector2i status_measure(const struct ui_widget *widget,
                                      struct ui_constraints constraints)
{
    struct ui_text_style cells = ui_widget_text_style(&widget->style_scale);
    const struct ui_status_bar *bar = bar_of(widget);
    char text[UI_STATUS_BAR_TEXT_MAX];
    size_t length = status_text(bar->state, text, sizeof(text));
    struct insets2i pad = status_padding(widget);
    int width = ui_text_run_cells(text, length) * cells.advance +
                pad.left + pad.right;
    int height = status_content_height(widget) + pad.top + pad.bottom;
    return ui_constraints_clamp(constraints, (struct vector2i){
        .x = geom_sat_i(width),
        .y = geom_sat_i(height),
    });
}

static void status_paint(const struct ui_widget *widget,
                         struct ui_paint_context *paint)
{
    struct ui_paint_box_style box = ui_paint_box_style_of(
        &widget->style, &widget->style_scale);
    if (!widget->style.has_bg_color)
        box.bg_color = STATUS_BG;
    struct rect2i bounds = ui_paint_bounds(paint);
    if (!ui_paint_box(paint, bounds, &box, NULL))
        return;
    const struct ui_status_bar *bar = bar_of(widget);
    char text[UI_STATUS_BAR_TEXT_MAX];
    size_t length = status_text(bar->state, text, sizeof(text));
    struct rect2i content = status_content_rect(widget, bounds.size);
    if (!length || content.width <= 0 || content.height <= 0)
        return;
    uint32_t color = ui_color_opacity(
        widget->style.has_text_color ? widget->style.text_color : STATUS_FG,
        css_style_effective_opacity(&widget->style));
    if (!ui_paint_push_clip(paint, content))
        return;
    struct ui_text_style cells = ui_widget_text_style(&widget->style_scale);
    int pad = 2 * cells.advance;
    int text_y = content.y + (content.height - cells.cell_h) / 2;
    ui_paint_text(paint, (struct rect2i){
        .pos = { .x = content.x + pad, .y = text_y },
        .size = { .x = content.width - pad, .y = cells.cell_h },
    }, cells, color, text, length);
    ui_paint_pop_clip(paint);
}

static void status_debug_parts(const struct ui_widget *widget,
                               struct ui_debug_parts *out)
{
    struct rect2i content = status_content_rect(widget, widget->bounds.size);
    ui_debug_part(out, "content", -1,
                  ui_widget_rect_to_surface(widget, content));
    char text[UI_STATUS_BAR_TEXT_MAX];
    const struct ui_status_bar *bar = bar_of(widget);
    size_t length = status_text(bar->state, text, sizeof(text));
    if (length)
        ui_debug_part_text(out, "text", 0,
                           ui_widget_rect_to_surface(widget, content),
                           text, length);
}

static void status_destroy(struct ui_widget *widget)
{
    struct ui_status_bar *bar = bar_of(widget);
    if (bar->state)
        free(bar->state->name);
    free(bar->state);
    bar->state = NULL;
}

static const struct ui_widget_ops STATUS_OPS = {
    .name = "status-bar",
    .width_sensitive = true,
    .measure = status_measure,
    .paint = status_paint,
    .debug_parts = status_debug_parts,
    .destroy = status_destroy,
};

static bool ensure_state(struct ui_status_bar *bar)
{
    if (!bar)
        return false;
    if (bar->widget.ops)
        return bar->state != NULL;
    struct ui_status_state *state = calloc(1, sizeof(*state));
    if (!state)
        return false;
    bar->state = state;
    ui_widget_init(&bar->widget, &STATUS_OPS, NULL);
    ui_widget_set_style_identity(&bar->widget, "status-bar", NULL,
                                 "status-bar");
    return true;
}

/* Asks for a paint of the new text. */
static void status_changed(struct ui_status_bar *bar)
{
    ui_widget_invalidate(&bar->widget, UI_WIDGET_INVALIDATE_PAINT);
}

void ui_status_bar_init(struct ui_status_bar *bar)
{
    if (!bar)
        return;
    *bar = (struct ui_status_bar){0};
    ensure_state(bar);
}

void ui_status_bar_clear(struct ui_status_bar *bar)
{
    if (!bar)
        return;
    if (bar->widget.ops)
        ui_widget_destroy(&bar->widget);
    free(bar->state);
    bar->state = NULL;
}

struct ui_widget *ui_status_bar_widget(struct ui_status_bar *bar)
{
    if (!bar)
        return NULL;
    if (!ensure_state(bar))
        return NULL;
    return &bar->widget;
}

/* Replaces a short text field. An empty text shows the fallback. Returns true
 * when the field changed, so an unchanged field asks for no paint. */
static bool set_field(char *field, size_t capacity, const char *value)
{
    if (!capacity)
        return false;
    const char *text = value ? value : "";
    if (strncmp(field, text, capacity - 1) == 0)
        return false;
    snprintf(field, capacity, "%s", text);
    return true;
}

void ui_status_bar_set_name(struct ui_status_bar *bar, const char *name)
{
    if (!ensure_state(bar))
        return;
    const char *current = bar->state->name;
    if ((!current && !name) || (current && name && strcmp(current, name) == 0))
        return;
    char *copy = name ? strdup(name) : NULL;
    if (name && !copy)
        return;
    free(bar->state->name);
    bar->state->name = copy;
    status_changed(bar);
}

void ui_status_bar_set_caret(struct ui_status_bar *bar, uint32_t line,
                             uint32_t column)
{
    if (!ensure_state(bar))
        return;
    if (bar->state->line == line && bar->state->column == column)
        return;
    bar->state->line = line;
    bar->state->column = column;
    status_changed(bar);
}

void ui_status_bar_set_encoding(struct ui_status_bar *bar,
                                const char *encoding)
{
    if (!ensure_state(bar))
        return;
    if (set_field(bar->state->encoding, sizeof(bar->state->encoding),
                  encoding))
        status_changed(bar);
}

void ui_status_bar_set_line_ending(struct ui_status_bar *bar,
                                   const char *ending)
{
    if (!ensure_state(bar))
        return;
    if (set_field(bar->state->ending, sizeof(bar->state->ending), ending))
        status_changed(bar);
}

void ui_status_bar_set_modified(struct ui_status_bar *bar, bool modified)
{
    if (!ensure_state(bar))
        return;
    if (bar->state->modified == modified)
        return;
    bar->state->modified = modified;
    status_changed(bar);
}

size_t ui_status_bar_text(const struct ui_status_bar *bar, char *out,
                          size_t capacity)
{
    return status_text(bar ? bar->state : NULL, out, capacity);
}

int ui_status_bar_height(const struct ui_status_bar *bar)
{
    if (!bar)
        return 0;
    const struct ui_widget *widget = &bar->widget;
    struct insets2i pad = status_padding(widget);
    return geom_sat_i((int64_t)status_content_height(widget) + pad.top +
                      pad.bottom);
}
