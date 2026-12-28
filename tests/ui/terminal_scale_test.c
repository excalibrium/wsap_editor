#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <wui_tk/font.h>
#include <wui_tk/scene.h>

#include "ui/terminal_view.h"

static void capture_reply(void *ud, const char *bytes, size_t len)
{
    assert(len < 64);
    memcpy(ud, bytes, len);
    ((char *)ud)[len] = '\0';
}

static void check_scale(wsap_terminal_view *view, wui_tk_surface *surface,
                        float scale, int logical_size, char *reply)
{
    wui_tk_font_begin_frame(view->fonts, scale);
    wui_tk_surface_set_scale(surface, (wui_tk_css_scale_ctx){ .dpi_scale = scale });
    wui_tk_font_text_style font = {
        .family = "monospace", .role = WUI_TK_FONT_MONO,
        .size_px = logical_size * scale, .device_pixel_ratio = scale,
    };
    wui_tk_font_text_extent ext = {0};
    assert(wui_tk_font_measure_text_px(view->fonts, &font, WUI_TK_LIT("0123456789abcdef"),
                                      0, &ext) == WUI_TK_OK);
    float advance = ext.width_px / 16;
    int ch = wui_tk_px(scale, logical_size + 2);
    int x = wui_tk_px(scale, 8), y = wui_tk_px(scale, 6);
    /* Keep the grid constant so a scale change alone must update the cell pixel report. */
    wui_tk_surface_resize(surface, wui_tk_vec2i_make(2 * x + lroundf(90 * advance), 2 * y + 20 * ch));
    wui_tk_surface_prepare(surface);
    assert(view->font_size_px == logical_size && view->cell_h == ch);
    assert(view->term->cols == 90 && view->term->rows == 20);
    char expected[64];
    snprintf(expected, sizeof(expected), "\033[6;%d;%ldt", ch, lroundf(advance));
    reply[0] = '\0';
    /* Query the cell size, select a steady bar cursor, and write a colored run. */
    const char sample[] = "\033[16t\033[6 q\033[5;6H\033[31mabcd\033[0m";
    assert(wsap_vtcore_feed(view->term->core, sample, sizeof(sample) - 1, 0));
    assert(!strcmp(reply, expected));
    view->term->snapshot_dirty = true;
    wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    wui_tk_scene scene = {0};
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    bool found = false, cursor = false;
    for (uint32_t i = 0; i < scene.op_count; ++i) {
        const wui_tk_scene_op *op = &scene.ops[i];
        if (op->kind == WUI_TK_OP_RECT && op->bounds_px.x == x + lroundf(9 * advance) &&
            op->bounds_px.y == y + 4 * ch) {
            assert(op->bounds_px.width == wui_tk_px(scale, 2) && op->bounds_px.height == ch);
            cursor = true;
        }
        if (op->kind != WUI_TK_OP_TEXT_RUN) continue;
        wui_tk_str s = wui_tk_scene_op_text(&scene, op);
        if (s.len != 4 || memcmp(s.data, "abcd", 4)) continue;
        assert(op->param0 == font.size_px && op->bounds_px.height == ch);
        assert(op->bounds_px.x == x + lroundf(5 * advance));
        assert(op->bounds_px.y == y + 4 * ch);
        found = true;
    }
    assert(found && cursor);
    assert(view->search_bar_rect.width == wui_tk_px(scale, 340));
    assert(view->search_close_rect.width == wui_tk_px(scale, 22));
    wui_tk_scene_destroy(&scene);

    /* Drag from the first pixel of b through the last pixel of c. */
    wui_tk_pointer_event p = {
        .kind = WUI_TK_POINTER_PRESS, .button = WUI_TK_POINTER_BUTTON_PRIMARY,
        .pos = {x + lroundf(6 * advance), y + 5 * ch - 1},
    };
    wui_tk_ui_event ev = wui_tk_ui_event_pointer(p, view->last_click_ms + 1000);
    assert(wui_tk_surface_dispatch(surface, &ev));
    assert(view->sel_anchor_col == 6 && view->sel_anchor_row == 4 && !view->sel_anchor_right_half);
    p.kind = WUI_TK_POINTER_MOTION;
    p.pos.x = x + lroundf(8 * advance) - 1;
    ev = wui_tk_ui_event_pointer(p, ev.time_ms + 1);
    assert(wui_tk_surface_dispatch(surface, &ev));
    p.kind = WUI_TK_POINTER_RELEASE;
    ev = wui_tk_ui_event_pointer(p, ev.time_ms + 1);
    assert(wui_tk_surface_dispatch(surface, &ev));
    char *selection = wsap_term_copy_selection(view->term);
    assert(selection && !strcmp(selection, "bc"));
    free(selection);
    wsap_term_clear_selection(view->term);
}

int main(void)
{
    char reply[64];
    struct wsap_vtcore_options opt = { .callbacks = { .ud = reply, .reply = capture_reply } };
    struct wsap_term term = {
        .core = wsap_vtcore_new(&opt), .snapshot = wsap_vtcore_snapshot_new(),
        .pty.master_fd = -1,
    };
    assert(term.core && term.snapshot);
    wui_tk_font_session *fonts = NULL;
    assert(wui_tk_font_new_session(&fonts) == WUI_TK_OK);
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);
    wsap_terminal_view view;
    wsap_terminal_view_init(&view, &term, NULL, fonts, 14);
    view.search_open = true;
    assert(wui_tk_surface_set_root(&surface, &view.widget));
    check_scale(&view, &surface, 2.0f, 14, reply);
    check_scale(&view, &surface, 1.25f, 14, reply);
    check_scale(&view, &surface, 1.0f, 14, reply);
    wsap_terminal_view_set_font_size(&view, 16);
    check_scale(&view, &surface, 1.5f, 16, reply);
    check_scale(&view, &surface, 2.0f, 16, reply);
    wui_tk_surface_destroy(&surface);
    wsap_terminal_view_destroy(&view);
    wui_tk_font_done_session(fonts);
    wsap_vtcore_snapshot_free(term.snapshot);
    wsap_vtcore_free(term.core);
    return 0;
}
