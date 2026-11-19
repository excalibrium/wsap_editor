#define _GNU_SOURCE
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "shell/split_view.h"
#include "ui/css.h"
#include "ui/event.h"
#include "ui/surface.h"
#include "ui/widget_ops.h"

/* The tests of the split-pane widget. They drive the public pointer events and
 * read the placed pane rectangles. */

struct fixture {
    struct ui_surface surface;
    struct ui_split_view split;
    struct ui_widget panes[2];
    struct css_sheet sheet;
};

static void init_scaled(struct fixture *f, const char *css,
                        struct vector2i size, float dpi_scale)
{
    *f = (struct fixture){0};
    const struct ui_surface_host host = {0};
    ui_surface_init(&f->surface, &host, f);
    ui_surface_set_scale(&f->surface, (struct css_scale_context){
        .dpi_scale = dpi_scale,
        .cell_w = 8 * dpi_scale,
        .cell_h = 16 * dpi_scale,
    });
    if (css) {
        assert(css_parse(&f->sheet, css));
        ui_surface_set_sheet(&f->surface, &f->sheet);
    }
    ui_split_view_init(&f->split);
    for (size_t i = 0; i < 2; i++) {
        ui_widget_init(&f->panes[i], NULL, NULL);
        ui_widget_set_style_identity(&f->panes[i], "pane", NULL, "pane");
        assert(ui_split_view_add_pane(&f->split, &f->panes[i]));
    }
    assert(ui_surface_set_root(&f->surface,
                               ui_split_view_widget(&f->split)));
    ui_surface_resize(&f->surface, size);
}

static void init(struct fixture *f, const char *css, struct vector2i size)
{
    init_scaled(f, css, size, 1.0f);
}

static void destroy(struct fixture *f)
{
    ui_split_view_clear(&f->split);
    for (size_t i = 0; i < 2; i++)
        ui_widget_destroy(&f->panes[i]);
    ui_surface_destroy(&f->surface);
    css_sheet_clear(&f->sheet);
}

static void pointer(struct fixture *f, enum ui_pointer_kind kind,
                    struct vector2i pos)
{
    assert(ui_surface_dispatch(&f->surface, &(struct ui_event){
        .kind = UI_EVENT_POINTER,
        .time_ms = 1,
        .data.pointer = { .kind = kind, .pos = pos, .button = 0 },
    }));
}

static int width(const struct fixture *f, size_t index)
{
    return f->panes[index].bounds.width;
}

static int height(const struct fixture *f, size_t index)
{
    return f->panes[index].bounds.height;
}

/* An equal split places the panes on each side of one divider. A drag of the
 * divider moves the boundary and keeps the total extent. */
static void test_drag_resizes_two_panes(void)
{
    struct fixture f;
    init(&f, ".split-divider { width: 10px; } .pane { min-width: 80px; }",
         (struct vector2i){ .x = 600, .y = 400 });
    assert(width(&f, 0) == 295);
    assert(width(&f, 1) == 295);
    assert(f.panes[0].bounds.x == 0);
    assert(f.panes[1].bounds.x == 305);

    struct rect2i divider;
    assert(ui_split_view_divider_rect(&f.split, 0, &divider));
    assert(divider.x == 295 && divider.width == 10 && divider.height == 400);

    pointer(&f, UI_POINTER_PRESS, (struct vector2i){ .x = 300, .y = 100 });
    pointer(&f, UI_POINTER_MOTION, (struct vector2i){ .x = 340, .y = 100 });
    pointer(&f, UI_POINTER_RELEASE, (struct vector2i){ .x = 340, .y = 100 });
    assert(width(&f, 0) == 335);
    assert(width(&f, 1) == 255);
    assert(f.panes[1].bounds.x == 345);
    destroy(&f);
    puts("ok drag resizes two panes");
}

/* A drag past the minimum stops at the min-width of the pane. */
static void test_drag_respects_minimum(void)
{
    struct fixture f;
    init(&f, ".split-divider { width: 10px; } .pane { min-width: 80px; }",
         (struct vector2i){ .x = 600, .y = 400 });
    pointer(&f, UI_POINTER_PRESS, (struct vector2i){ .x = 300, .y = 100 });
    pointer(&f, UI_POINTER_MOTION, (struct vector2i){ .x = 0, .y = 100 });
    pointer(&f, UI_POINTER_RELEASE, (struct vector2i){ .x = 0, .y = 100 });
    assert(width(&f, 0) == 80);
    assert(width(&f, 1) == 510);
    destroy(&f);
    puts("ok drag respects the minimum");
}

/* The divider shows the resize cursor on hover and during a drag. */
static void test_cursor(void)
{
    struct fixture f;
    init(&f, ".split-divider { width: 10px; } .pane { min-width: 80px; }",
         (struct vector2i){ .x = 600, .y = 400 });
    ui_surface_dispatch(&f.surface, &(struct ui_event){
        .kind = UI_EVENT_POINTER,
        .time_ms = 1,
        .data.pointer = { .kind = UI_POINTER_MOTION,
                          .pos = { .x = 300, .y = 100 } },
    });
    assert(ui_surface_cursor(&f.surface) == UI_CURSOR_RESIZE_EW);
    pointer(&f, UI_POINTER_PRESS, (struct vector2i){ .x = 300, .y = 100 });
    pointer(&f, UI_POINTER_MOTION, (struct vector2i){ .x = 200, .y = 100 });
    assert(ui_surface_cursor(&f.surface) == UI_CURSOR_RESIZE_EW);
    pointer(&f, UI_POINTER_RELEASE, (struct vector2i){ .x = 200, .y = 100 });
    destroy(&f);
    puts("ok cursor");
}

/* A vertical split stacks the panes. The divider is horizontal, so the cursor
 * is RESIZE_NS. A pane without a min-height rule keeps the fallback minimum. */
static void test_vertical(void)
{
    struct fixture f;
    init(&f, ".split-divider { height: 8px; }",
         (struct vector2i){ .x = 400, .y = 600 });
    ui_split_view_set_orientation(&f.split, UI_SPLIT_VERTICAL);
    ui_surface_prepare(&f.surface);
    assert(height(&f, 0) == 296);
    assert(height(&f, 1) == 296);
    assert(f.panes[1].bounds.y == 304);
    struct rect2i divider;
    assert(ui_split_view_divider_rect(&f.split, 0, &divider));
    assert(divider.y == 296 && divider.height == 8 && divider.width == 400);
    ui_surface_dispatch(&f.surface, &(struct ui_event){
        .kind = UI_EVENT_POINTER,
        .time_ms = 1,
        .data.pointer = { .kind = UI_POINTER_MOTION,
                          .pos = { .x = 100, .y = 300 } },
    });
    assert(ui_surface_cursor(&f.surface) == UI_CURSOR_RESIZE_NS);
    pointer(&f, UI_POINTER_PRESS, (struct vector2i){ .x = 100, .y = 300 });
    /* The fallback minimum is four rows. */
    pointer(&f, UI_POINTER_MOTION, (struct vector2i){ .x = 100, .y = 0 });
    pointer(&f, UI_POINTER_RELEASE, (struct vector2i){ .x = 100, .y = 0 });
    assert(height(&f, 0) == 64);
    assert(height(&f, 1) == 528);
    destroy(&f);
    puts("ok vertical");
}

/* A sheet without a divider rule keeps the fallback thickness. */
static void test_divider_fallback(void)
{
    struct fixture f;
    init(&f, NULL, (struct vector2i){ .x = 600, .y = 400 });
    assert(width(&f, 0) == 297);
    assert(width(&f, 1) == 297);
    struct rect2i divider;
    assert(ui_split_view_divider_rect(&f.split, 0, &divider));
    assert(divider.width == 6);
    destroy(&f);
    puts("ok divider fallback");
}

/* A split with three panes has two dividers, and a drag moves only the two
 * neighbours of the divider that it grabbed. */
static void test_three_panes(void)
{
    struct fixture f;
    init(&f, ".split-divider { width: 10px; } .pane { min-width: 60px; }",
         (struct vector2i){ .x = 630, .y = 400 });
    struct ui_widget third;
    ui_widget_init(&third, NULL, NULL);
    ui_widget_set_style_identity(&third, "pane", NULL, "pane");
    assert(ui_split_view_add_pane(&f.split, &third));
    assert(ui_split_view_pane_count(&f.split) == 3);
    ui_surface_prepare(&f.surface);
    assert(width(&f, 0) == 203);
    assert(width(&f, 1) == 203);
    assert(third.bounds.width == 204);
    struct rect2i divider;
    assert(ui_split_view_divider_rect(&f.split, 1, &divider));
    int first = width(&f, 0);
    pointer(&f, UI_POINTER_PRESS, (struct vector2i){ .x = divider.x + 3,
                                                     .y = 100 });
    pointer(&f, UI_POINTER_MOTION, (struct vector2i){ .x = divider.x + 23,
                                                     .y = 100 });
    pointer(&f, UI_POINTER_RELEASE, (struct vector2i){ .x = divider.x + 23,
                                                       .y = 100 });
    assert(width(&f, 0) == first);
    assert(width(&f, 1) == 223);
    assert(third.bounds.width == 184);
    ui_widget_destroy(&third);
    destroy(&f);
    puts("ok three panes");
}

/* A sheet without a divider rule keeps six logical pixels at any scale, so
 * the fallback divider is twelve pixels wide at scale two. */
static void test_divider_fallback_scale(void)
{
    struct fixture f;
    init_scaled(&f, NULL, (struct vector2i){ .x = 600, .y = 400 }, 2.0f);
    assert(width(&f, 0) == 294);
    assert(width(&f, 1) == 294);
    struct rect2i divider;
    assert(ui_split_view_divider_rect(&f.split, 0, &divider));
    assert(divider.width == 12);
    assert(f.panes[1].bounds.x == 306);
    destroy(&f);
    puts("ok divider fallback scale");
}

/* A click on the divider does not change the ratio. Only a drag moves the
 * boundary. In a window narrower than the two minimums, the panes do not show
 * the ratio, so the test grows the window after the click. */
static void test_click_keeps_ratio(void)
{
    struct fixture f;
    init(&f, ".split-divider { width: 10px; } .pane { min-width: 80px; }",
         (struct vector2i){ .x = 120, .y = 400 });
    struct rect2i divider;
    assert(ui_split_view_divider_rect(&f.split, 0, &divider));
    struct vector2i point = { .x = divider.x + 1, .y = 100 };
    pointer(&f, UI_POINTER_PRESS, point);
    pointer(&f, UI_POINTER_RELEASE, point);
    ui_surface_resize(&f.surface, (struct vector2i){ .x = 600, .y = 400 });
    ui_surface_prepare(&f.surface);
    assert(width(&f, 0) == 295);
    assert(width(&f, 1) == 295);
    destroy(&f);
    puts("ok click keeps the ratio");
}

/* A drag that comes back to its start point puts the divider back where it
 * was. */
static void test_drag_back_to_start(void)
{
    struct fixture f;
    init(&f, ".split-divider { width: 10px; } .pane { min-width: 80px; }",
         (struct vector2i){ .x = 600, .y = 400 });
    pointer(&f, UI_POINTER_PRESS, (struct vector2i){ .x = 300, .y = 100 });
    pointer(&f, UI_POINTER_MOTION, (struct vector2i){ .x = 340, .y = 100 });
    ui_surface_prepare(&f.surface);
    assert(width(&f, 0) == 335);
    pointer(&f, UI_POINTER_MOTION, (struct vector2i){ .x = 300, .y = 120 });
    pointer(&f, UI_POINTER_RELEASE, (struct vector2i){ .x = 300, .y = 120 });
    ui_surface_prepare(&f.surface);
    assert(width(&f, 0) == 295);
    assert(width(&f, 1) == 295);
    destroy(&f);
    puts("ok drag back to start");
}

/* A window narrower than the two minimums still holds both panes inside the
 * content rect. The minimums shrink in proportion. */
static void test_narrow_window_fits(void)
{
    struct fixture f;
    init(&f, ".split-divider { width: 10px; } .pane { min-width: 80px; }",
         (struct vector2i){ .x = 60, .y = 400 });
    assert(width(&f, 0) == 25);
    assert(width(&f, 1) == 25);
    assert(f.panes[0].bounds.x == 0);
    assert(f.panes[1].bounds.x == 35);
    assert(f.panes[1].bounds.x + f.panes[1].bounds.width <= 60);
    destroy(&f);
    puts("ok narrow window fits");
}

int main(void)
{
    test_drag_resizes_two_panes();
    test_drag_respects_minimum();
    test_cursor();
    test_vertical();
    test_divider_fallback();
    test_divider_fallback_scale();
    test_click_keeps_ratio();
    test_drag_back_to_start();
    test_narrow_window_fits();
    test_three_panes();
    ui_widget_shutdown();
    puts("split-view-test: all tests passed");
    return 0;
}
