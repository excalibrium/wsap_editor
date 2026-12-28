#include <assert.h>
#include <math.h>
#include <string.h>

#include <wui_tk/font.h>
#include <wui_tk/scene.h>

#include "ui/editor_view.h"

static void check_scale(wsap_editor_view *view, wui_tk_surface *surface,
                        float scale, int logical_size)
{
    wui_tk_font_begin_frame(view->fonts, scale);
    wui_tk_surface_set_scale(surface, (wui_tk_css_scale_ctx){ .dpi_scale = scale });
    wui_tk_surface_resize(surface, wui_tk_vec2i_make(wui_tk_px(scale, 800), wui_tk_px(scale, 408)));

    wui_tk_scene scene = {0};
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    assert(view->font_size_px == logical_size);
    int line_h = wui_tk_px(scale, logical_size + 6);
    assert(view->line_h == line_h);
    assert(wsap_editor_view_page_lines(view) == 400u / (logical_size + 6));
    assert(view->minimap_visible && view->minimap_rect.width == wui_tk_px(scale, 72));

    wui_tk_font_text_style font = {
        .family = "monospace", .role = WUI_TK_FONT_MONO,
        .size_px = logical_size * scale, .device_pixel_ratio = scale,
    };
    wui_tk_font_text_extent prefix = {0};
    assert(wui_tk_font_measure_text_px(view->fonts, &font, WUI_TK_LIT("ab"), 0, &prefix) == WUI_TK_OK);

    wui_tk_rect2i code = {0};
    bool found_number = false;
    for (uint32_t i = 0; i < scene.op_count; ++i) {
        const wui_tk_scene_op *op = &scene.ops[i];
        if (op->kind != WUI_TK_OP_TEXT_RUN) continue;
        wui_tk_str text = wui_tk_scene_op_text(&scene, op);
        /* Text runs store the physical em size in param0. */
        assert(op->param0 == font.size_px);
        assert(op->bounds_px.height == line_h);
        if (text.len == 1 && text.data[0] == '2') found_number = true;
        if (text.len == 4 && !memcmp(text.data, "abcd", 4)) code = op->bounds_px;
    }
    assert(found_number && code.x == view->gutter_w + wui_tk_px(scale, 7));
    assert(code.y == wui_tk_px(scale, 4) + line_h);

    /* A click just inside the bottom of row two must stay on that row. */
    wui_tk_pointer_event pointer = {
        .kind = WUI_TK_POINTER_PRESS,
        .button = WUI_TK_POINTER_BUTTON_PRIMARY,
        .pos = {code.x + (int)(prefix.width_px + 0.5f), code.y + line_h - 1},
    };
    wui_tk_ui_event event = wui_tk_ui_event_pointer(pointer, view->click_at_ms + 1000);
    assert(wui_tk_surface_dispatch(surface, &event));
    assert(wsap_cursors_primary_const(&view->cursors)->head == 4);
    pointer.kind = WUI_TK_POINTER_RELEASE;
    event = wui_tk_ui_event_pointer(pointer, event.time_ms + 1);
    wui_tk_surface_dispatch(surface, &event);
    wui_tk_scene_destroy(&scene);
}

static void check_scrolled_run(wsap_editor_view *view, wui_tk_surface *surface)
{
    enum { run_len = 1024 };
    /* The tab ends the run. The suffix leaves room to scroll to its last few glyphs. */
    char line[1 + run_len + 1 + 256 + 1];
    memset(line, 'x', sizeof(line));
    line[0] = '\n';
    line[1 + run_len] = '\t';
    line[sizeof(line) - 1] = '\n';
    wsap_editor_view_insert_text(view, line, sizeof(line));

    wui_tk_font_text_style font = wsap_mono_font(&view->widget, view->font_size_px, false, false);
    wui_tk_font_text_extent run = {0};
    assert(wui_tk_font_measure_text_px(view->fonts, &font, wui_tk_str_from(line + 1, run_len),
                                       0, &run) == WUI_TK_OK);
    view->scroll_x_px = (int)run.width_px - 32;
    wui_tk_scene scene = {0};
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    bool found = false;
    for (uint32_t i = 0; i < scene.op_count; ++i) {
        const wui_tk_scene_op *op = &scene.ops[i];
        if (op->kind != WUI_TK_OP_TEXT_RUN) continue;
        wui_tk_str text = wui_tk_scene_op_text(&scene, op);
        if (text.len != run_len || memcmp(text.data, line + 1, run_len)) continue;
        assert(op->bounds_px.x < 0);
        assert(op->bounds_px.width == (int)ceilf(run.width_px));
        assert(op->bounds_px.x + op->bounds_px.width > view->gutter_w);
        found = true;
    }
    assert(found);
    wui_tk_scene_destroy(&scene);
}

int main(void)
{
    wui_tk_font_session *fonts = NULL;
    assert(wui_tk_font_new_session(&fonts) == WUI_TK_OK);
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);
    wsap_editor_view view;
    assert(wsap_editor_view_init(&view, NULL, false, NULL, fonts, 14));
    wsap_editor_view_insert_text(&view, "x\nabcd\ny", 8);
    assert(wui_tk_surface_set_root(&surface, &view.widget));
    check_scale(&view, &surface, 1.0f, 14);
    check_scale(&view, &surface, 1.25f, 14);
    check_scale(&view, &surface, 2.0f, 14);
    wsap_editor_view_set_font_size(&view, 16);
    check_scale(&view, &surface, 2.0f, 16);
    check_scale(&view, &surface, 1.0f, 16);
    check_scale(&view, &surface, 1.5f, 16);
    check_scrolled_run(&view, &surface);
    wui_tk_surface_destroy(&surface);
    wsap_editor_view_destroy(&view);
    wui_tk_font_done_session(fonts);
    return 0;
}
