#include "shell/split_view.h"

#include "ui/css.h"
#include "ui/debug.h"
#include "ui/paint.h"
#include "ui/widget_ops.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The thickness of a divider and the minimum extent of a pane when its CSS
 * says nothing. */
#define SPLIT_DIVIDER_FALLBACK 6
#define SPLIT_PANE_MIN_CELLS 4

struct ui_split_pane {
    struct ui_widget *widget;
    /* The share of the free extent. One is an equal share. */
    float weight;
    /* The placed area, in surface coordinates. */
    struct rect2i bounds;
};

struct ui_split_state {
    struct ui_split_pane *panes;
    size_t count;
    size_t capacity;
    /* The placed dividers, in coordinates local to the widget. */
    struct rect2i *dividers;
    enum ui_split_orientation orientation;
    /* The divider under the pointer, or -1. */
    int hover;
    /* The divider that a drag moves, or -1. */
    int drag;
    struct vector2i drag_start;
    /* The extents and the weights of the two neighbours at the start of the
     * drag. */
    int drag_lead;
    int drag_trail;
    float drag_lead_weight;
    float drag_trail_weight;
};

static struct ui_split_view *split_of(const struct ui_widget *widget)
{
    return ui_container_of((struct ui_widget *)widget, struct ui_split_view,
                           widget);
}

static int split_axis(const struct ui_split_view *split)
{
    return split->state->orientation == UI_SPLIT_HORIZONTAL ? 0 : 1;
}

/* Resolves the thickness of a divider. The split-divider part of the sheet
 * sets it on the main axis. The fallback is in logical pixels, so it follows
 * the scale of the surface. */
static int split_divider_extent(const struct ui_widget *widget)
{
    const struct ui_split_view *split = split_of(widget);
    int axis = split_axis(split);
    struct css_style style =
        ui_widget_part_style(widget, "split-divider", CSS_PSEUDO_NONE);
    int fallback = ui_px(widget->style_scale.dpi_scale,
                         SPLIT_DIVIDER_FALLBACK);
    int extent = ui_css_resolve_int(style.size[axis], 0, (float)fallback,
                                    &widget->style_scale, true);
    return extent > 0 ? extent : fallback;
}

/* Resolves the minimum extent of a pane. The min-width or min-height rule of
 * the pane sets it. A pane without a rule keeps SPLIT_PANE_MIN_CELLS cells. */
static int split_pane_min(const struct ui_widget *pane, int axis)
{
    struct ui_text_style cells = ui_widget_text_style(&pane->style_scale);
    int fallback = axis == 0
        ? SPLIT_PANE_MIN_CELLS * cells.advance
        : SPLIT_PANE_MIN_CELLS * cells.cell_h;
    int value = ui_css_resolve_int(pane->style.min_size[axis], 0, 0,
                                   &pane->style_scale, true);
    return value > 0 ? value : fallback;
}

static struct rect2i split_content_rect(const struct ui_widget *widget,
                                        struct rect2i bounds)
{
    struct rect2i fill = rect2i_inset(bounds, ui_widget_border_width(widget));
    return rect2i_apply_insets(fill,
        ui_ctx_insets(&widget->style_scale, widget->style.padding, 0));
}

/* Returns the divider under the surface point `pos`, or -1. */
static int split_divider_at(const struct ui_split_view *split,
                            struct vector2i pos)
{
    if (!split->state)
        return -1;
    struct vector2i local = ui_widget_to_local(&split->widget, pos);
    for (size_t i = 0; i + 1 < split->state->count; i++)
        if (rect2i_contains(split->state->dividers[i], local))
            return (int)i;
    return -1;
}

static int pane_extent(const struct ui_split_pane *pane, int axis)
{
    return axis == 0 ? pane->bounds.width : pane->bounds.height;
}

static void let_go(struct ui_split_view *split)
{
    struct ui_split_state *state = split->state;
    if (state->drag < 0)
        return;
    state->drag = -1;
    ui_widget_release_pointer(&split->widget);
}

/* Gives the divider a new place. The two neighbours keep the sum of their
 * extents. A neighbour cannot shrink below the minimum of its pane. A pointer
 * at the start point on the split axis puts back the start weights. Thus a
 * click keeps the ratio, and a drag that comes back to its start point undoes
 * itself. */
static void drag_divider(struct ui_split_view *split, struct vector2i pos)
{
    struct ui_split_state *state = split->state;
    if (state->drag < 0 || (size_t)state->drag + 1 >= state->count)
        return;
    int axis = split_axis(split);
    int delta = pos.v[axis] - state->drag_start.v[axis];
    struct ui_split_pane *lead = &state->panes[state->drag];
    struct ui_split_pane *trail = &state->panes[state->drag + 1];
    if (delta == 0) {
        /* The extents at the start can differ from the weights, for example
         * when the minimums clamp them. Only the start weights give the start
         * layout back at every size. */
        if (lead->weight == state->drag_lead_weight &&
            trail->weight == state->drag_trail_weight)
            return;
        lead->weight = state->drag_lead_weight;
        trail->weight = state->drag_trail_weight;
        ui_widget_invalidate(&split->widget, UI_WIDGET_INVALIDATE_LAYOUT);
        return;
    }
    int min_lead = split_pane_min(lead->widget, axis);
    int min_trail = split_pane_min(trail->widget, axis);
    int pair = state->drag_lead + state->drag_trail;
    int new_lead = geom_clamp_i(state->drag_lead + delta, min_lead,
                                geom_max_i(min_lead, pair - min_trail));
    /* Keep the sum of the two weights. The other panes then keep their share
     * of the split. */
    float pair_weight = lead->weight + trail->weight;
    if (pair > 0) {
        lead->weight = pair_weight * (float)new_lead / (float)pair;
        trail->weight = pair_weight - lead->weight;
    }
    ui_widget_invalidate(&split->widget, UI_WIDGET_INVALIDATE_LAYOUT);
}

/* --- widget operations ------------------------------------------------- */

static struct vector2i split_measure(const struct ui_widget *widget,
                                     struct ui_constraints constraints)
{
    struct ui_text_style cells = ui_widget_text_style(&widget->style_scale);
    int width = constraints.max.x;
    int height = constraints.max.y;
    if (width == INT_MAX)
        width = 80 * cells.advance;
    if (height == INT_MAX)
        height = 40 * cells.cell_h;
    return ui_constraints_clamp(constraints, (struct vector2i){
        .x = geom_sat_i(width),
        .y = geom_sat_i(height),
    });
}

static void split_layout(struct ui_widget *widget, struct rect2i bounds)
{
    struct ui_split_view *split = split_of(widget);
    struct ui_split_state *state = split->state;
    if (!state || !state->count)
        return;
    struct rect2i content = split_content_rect(widget, bounds);
    int axis = split_axis(split);
    int other = axis == 0 ? 1 : 0;
    size_t count = state->count;
    int divider = count > 1 ? split_divider_extent(widget) : 0;
    int total = content.size.v[axis];
    int64_t gaps = (int64_t)(count - 1) * divider;
    int available = geom_sat_i((int64_t)total - gaps);
    if (available < 0)
        available = 0;

    float total_weight = 0.0f;
    int64_t min_sum = 0;
    for (size_t i = 0; i < count; i++) {
        total_weight += state->panes[i].weight;
        min_sum += split_pane_min(state->panes[i].widget, axis);
    }
    if (!(total_weight > 0.0f))
        total_weight = (float)count;
    /* The minimums cannot win over the content rect. When they do not fit,
     * every minimum shrinks in proportion, so that each pane keeps a place of
     * its own and no pane leaves the content rect. */
    int64_t fit_sum = min_sum > available ? available : min_sum;

    int cursor = content.pos.v[axis];
    int used = 0;
    int64_t reserve = fit_sum;
    for (size_t i = 0; i < count; i++) {
        struct ui_split_pane *pane = &state->panes[i];
        int minimum = split_pane_min(pane->widget, axis);
        if (fit_sum < min_sum && min_sum > 0)
            minimum = (int)((int64_t)minimum * fit_sum / min_sum);
        reserve -= minimum;
        int share;
        if (i + 1 == count) {
            share = available - used;
        } else {
            double want = (double)available *
                          ((double)pane->weight / (double)total_weight);
            share = (int)llround(want);
            int limit = (int)(available - used - reserve);
            if (limit < minimum)
                limit = minimum;
            share = geom_clamp_i(share, minimum, limit);
        }
        if (share < 0)
            share = 0;
        pane->bounds = (struct rect2i){0};
        pane->bounds.pos.v[axis] = cursor;
        pane->bounds.pos.v[other] = content.pos.v[other];
        pane->bounds.size.v[axis] = share;
        pane->bounds.size.v[other] = content.size.v[other];
        ui_widget_place(pane->widget, pane->bounds);
        cursor += share;
        used += share;
        if (i + 1 < count) {
            struct rect2i rect = {0};
            rect.pos.v[axis] = cursor;
            rect.pos.v[other] = content.pos.v[other];
            rect.size.v[axis] = divider;
            rect.size.v[other] = content.size.v[other];
            state->dividers[i] = rect2i_translate(rect, (struct vector2i){
                .x = -bounds.pos.x,
                .y = -bounds.pos.y,
            });
            cursor += divider;
        }
    }
}

static void split_paint(const struct ui_widget *widget,
                        struct ui_paint_context *paint)
{
    const struct ui_split_view *split = split_of(widget);
    const struct ui_split_state *state = split->state;
    if (!state)
        return;
    for (size_t i = 0; i + 1 < state->count; i++) {
        unsigned pseudo = state->drag == (int)i ? CSS_PSEUDO_ACTIVE
                        : state->hover == (int)i ? CSS_PSEUDO_HOVER
                                                 : CSS_PSEUDO_NONE;
        struct css_style style =
            ui_widget_part_style(widget, "split-divider", pseudo);
        struct ui_paint_box_style box =
            ui_paint_box_style_of(&style, &widget->style_scale);
        if (!style.has_bg_color)
            box.bg_color = pseudo == CSS_PSEUDO_NONE ? 0xFF3C3C3C : 0xFF5A5A5A;
        ui_paint_box(paint, state->dividers[i], &box, NULL);
    }
}

static enum ui_cursor split_cursor(const struct ui_widget *widget,
                                   struct vector2i pos)
{
    const struct ui_split_view *split = split_of(widget);
    if (!split->state)
        return UI_CURSOR_AUTO;
    if (split->state->drag >= 0 || split_divider_at(split, pos) >= 0)
        return split->state->orientation == UI_SPLIT_HORIZONTAL
            ? UI_CURSOR_RESIZE_EW : UI_CURSOR_RESIZE_NS;
    return UI_CURSOR_AUTO;
}

static void split_hover(struct ui_split_view *split, int index)
{
    if (!split->state || split->state->hover == index)
        return;
    split->state->hover = index;
    ui_widget_invalidate(&split->widget, UI_WIDGET_INVALIDATE_PAINT);
}

static bool split_event(struct ui_widget *widget, const struct ui_event *event)
{
    struct ui_split_view *split = split_of(widget);
    struct ui_split_state *state = split->state;
    if (!state)
        return false;
    if (event->kind == UI_EVENT_CAPTURE_LOST) {
        state->drag = -1;
        return true;
    }
    if (event->kind != UI_EVENT_POINTER)
        return false;
    const struct ui_pointer_event *pointer = &event->data.pointer;
    switch (pointer->kind) {
    case UI_POINTER_PRESS: {
        if (pointer->button != 0)
            return false;
        int index = split_divider_at(split, pointer->pos);
        if (index < 0)
            return false;
        state->drag = index;
        state->drag_start = pointer->pos;
        state->drag_lead = pane_extent(&state->panes[index],
                                       split_axis(split));
        state->drag_trail = pane_extent(&state->panes[index + 1],
                                        split_axis(split));
        state->drag_lead_weight = state->panes[index].weight;
        state->drag_trail_weight = state->panes[index + 1].weight;
        split_hover(split, index);
        ui_widget_capture_pointer(widget);
        return true;
    }
    case UI_POINTER_MOTION:
        if (state->drag >= 0) {
            drag_divider(split, pointer->pos);
            return true;
        }
        split_hover(split, split_divider_at(split, pointer->pos));
        return false;
    case UI_POINTER_RELEASE:
        if (state->drag < 0)
            return false;
        drag_divider(split, pointer->pos);
        let_go(split);
        split_hover(split, split_divider_at(split, pointer->pos));
        return true;
    case UI_POINTER_LEAVE:
        if (state->drag < 0)
            split_hover(split, -1);
        return false;
    default:
        return false;
    }
}

static void split_debug_parts(const struct ui_widget *widget,
                              struct ui_debug_parts *out)
{
    const struct ui_split_view *split = split_of(widget);
    if (!split->state)
        return;
    for (size_t i = 0; i + 1 < split->state->count; i++)
        ui_debug_part(out, "divider", (int)i,
                      ui_widget_rect_to_surface(widget,
                                                split->state->dividers[i]));
}

static void split_destroy(struct ui_widget *widget)
{
    struct ui_split_view *split = split_of(widget);
    free(split->state ? split->state->panes : NULL);
    free(split->state ? split->state->dividers : NULL);
    free(split->state);
    split->state = NULL;
}

static const struct ui_widget_ops SPLIT_OPS = {
    .name = "split-view",
    .width_sensitive = true,
    .measure = split_measure,
    .layout = split_layout,
    .event = split_event,
    .paint = split_paint,
    .cursor = split_cursor,
    .debug_parts = split_debug_parts,
    .destroy = split_destroy,
};

static bool ensure_state(struct ui_split_view *split)
{
    if (!split)
        return false;
    if (split->widget.ops)
        return split->state != NULL;
    struct ui_split_state *state = calloc(1, sizeof(*state));
    if (!state)
        return false;
    state->orientation = UI_SPLIT_HORIZONTAL;
    state->hover = -1;
    state->drag = -1;
    split->state = state;
    ui_widget_init(&split->widget, &SPLIT_OPS, NULL);
    ui_widget_set_style_identity(&split->widget, "split-view", NULL,
                                 "split-view");
    return true;
}

void ui_split_view_init(struct ui_split_view *split)
{
    if (!split)
        return;
    *split = (struct ui_split_view){0};
    ensure_state(split);
}

void ui_split_view_clear(struct ui_split_view *split)
{
    if (!split)
        return;
    if (split->widget.ops) {
        while (split->widget.first_child)
            ui_widget_remove_child(&split->widget,
                                   split->widget.first_child);
        ui_widget_destroy(&split->widget);
    }
    free(split->state);
    split->state = NULL;
}

struct ui_widget *ui_split_view_widget(struct ui_split_view *split)
{
    if (!split)
        return NULL;
    if (!ensure_state(split))
        return NULL;
    return &split->widget;
}

bool ui_split_view_add_pane(struct ui_split_view *split, struct ui_widget *pane)
{
    if (!ensure_state(split) || !pane || pane->parent)
        return false;
    struct ui_split_state *state = split->state;
    if (state->count == state->capacity) {
        size_t capacity = state->capacity ? state->capacity * 2 : 4;
        struct ui_split_pane *panes =
            realloc(state->panes, capacity * sizeof(*panes));
        if (!panes)
            return false;
        state->panes = panes;
        struct rect2i *dividers =
            realloc(state->dividers, capacity * sizeof(*dividers));
        if (!dividers)
            return false;
        state->dividers = dividers;
        state->capacity = capacity;
    }
    if (!ui_widget_add_child(&split->widget, pane))
        return false;
    state->panes[state->count] = (struct ui_split_pane){
        .widget = pane,
        .weight = 1.0f,
    };
    state->count++;
    ui_widget_invalidate(&split->widget,
                         UI_WIDGET_INVALIDATE_MEASURE |
                         UI_WIDGET_INVALIDATE_LAYOUT);
    return true;
}

size_t ui_split_view_pane_count(const struct ui_split_view *split)
{
    return split && split->state ? split->state->count : 0;
}

struct ui_widget *ui_split_view_pane(const struct ui_split_view *split,
                                     size_t index)
{
    if (!split || !split->state || index >= split->state->count)
        return NULL;
    return split->state->panes[index].widget;
}

void ui_split_view_set_orientation(struct ui_split_view *split,
                                   enum ui_split_orientation orientation)
{
    if (!ensure_state(split) ||
        split->state->orientation == orientation)
        return;
    split->state->orientation = orientation;
    ui_widget_invalidate(&split->widget, UI_WIDGET_INVALIDATE_MEASURE);
}

enum ui_split_orientation ui_split_view_orientation(
    const struct ui_split_view *split)
{
    return split && split->state ? split->state->orientation
                                 : UI_SPLIT_HORIZONTAL;
}

bool ui_split_view_divider_rect(const struct ui_split_view *split, size_t index,
                                struct rect2i *out)
{
    if (!split || !split->state || index + 1 >= split->state->count)
        return false;
    struct rect2i rect = split->state->dividers[index];
    if (rect.width <= 0 && rect.height <= 0)
        return false;
    if (out)
        *out = ui_widget_rect_to_surface(&split->widget, rect);
    return true;
}
