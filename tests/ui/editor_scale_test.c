#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <wui_tk/dpi.h>
#include <wui_tk/font.h>
#include <wui_tk/scene.h>

#include "ui/editor/view.h"
#include "ui/editor/vim.h"
#include "ui/text_fit.h"
#include <limits.h>

static void check_scale(wsap_editor_view *view, wui_tk_surface *surface,
                        float scale, float logical_size)
{
    wui_tk_font_begin_frame(view->fonts, scale);
    wui_tk_surface_set_scale(surface, (wui_tk_css_scale_ctx){ .dpi_scale = scale });
    wui_tk_surface_resize(surface, wui_tk_vec2i_make(wui_tk_px(scale, 800), wui_tk_px(scale, 408)));

    wui_tk_scene scene = {0};
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    assert(view->font_size_px == logical_size);
    int line_h = wui_tk_snap_px(scale, logical_size + 6);
    assert(view->line_h == line_h);
    assert(wsap_editor_view_page_lines(view) == (uint32_t)(wui_tk_px(scale, 400) / line_h));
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
    assert(found_number && code.x == view->gutter_w + wui_tk_px(scale, 2));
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

static bool scene_has_caret(wui_tk_surface *surface, int height)
{
    wui_tk_scene scene = {0};
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    bool found = false;
    for (uint32_t i = 0; i < scene.op_count; i++) {
        const wui_tk_scene_op *op = &scene.ops[i];
        if (op->kind == WUI_TK_OP_RECT && op->bounds_px.width == 2 && op->bounds_px.height == height - 2 &&
            wui_tk_color_eq(op->color0, wsap_theme_at(0)->caret)) found = true;
    }
    wui_tk_scene_destroy(&scene);
    return found;
}

static void check_caret_focus(wui_tk_font_session *fonts)
{
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);
    wsap_editor_view view;
    assert(wsap_editor_view_init(&view, NULL, false, NULL, fonts, 14));
    assert(wui_tk_surface_set_root(&surface, &view.widget));
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(640, 400));
    wui_tk_surface_tick(&surface, 1000u);
    assert(wui_tk_surface_next_deadline(&surface) == 0u);
    assert(!scene_has_caret(&surface, view.line_h));

    wui_tk_widget_focus(&view.widget);
    wui_tk_surface_tick(&surface, 1100u);
    assert(scene_has_caret(&surface, view.line_h));
    assert(wui_tk_surface_next_deadline(&surface) == 1630u);
    wui_tk_surface_tick(&surface, 1630u);
    assert(!scene_has_caret(&surface, view.line_h));

    wui_tk_ui_event focus = wui_tk_ui_event_window_focus(false, 1700u);
    wui_tk_surface_deliver_window_focus(&surface, &view.widget, &focus);
    assert(wui_tk_widget_has_focus(&view.widget));
    wui_tk_surface_tick(&surface, 2200u);
    assert(wui_tk_surface_next_deadline(&surface) == 0u);
    assert(!scene_has_caret(&surface, view.line_h));
    focus = wui_tk_ui_event_window_focus(true, 2300u);
    wui_tk_surface_deliver_window_focus(&surface, &view.widget, &focus);
    wui_tk_surface_tick(&surface, 2300u);
    assert(scene_has_caret(&surface, view.line_h));
    assert(wui_tk_surface_next_deadline(&surface) == 2830u);

    wui_tk_surface_focus(&surface, NULL);
    wui_tk_surface_tick(&surface, 2400u);
    assert(!scene_has_caret(&surface, view.line_h));
    assert(wui_tk_surface_next_deadline(&surface) == 0u);
    wui_tk_surface_destroy(&surface);
    wsap_editor_view_destroy(&view);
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

    wui_tk_font_text_style font = wsap_mono_font(&view->mono, &view->widget, view->font_size_px, false, false);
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

static wui_tk_rect2i text_bounds(const wui_tk_scene *scene, const char *text)
{
    for (uint32_t i = 0; i < scene->op_count; i++) {
        const wui_tk_scene_op *op = &scene->ops[i];
        if (op->kind != WUI_TK_OP_TEXT_RUN) continue;
        wui_tk_str run = wui_tk_scene_op_text(scene, op);
        if (run.len == strlen(text) && !memcmp(run.data, text, run.len)) return op->bounds_px;
    }
    assert(0 && "missing text run");
    return (wui_tk_rect2i){0};
}

static bool pointer(wui_tk_surface *surface, wui_tk_pointer_event p)
{
    static uint64_t time_ms = 1000u;
    wui_tk_ui_event ev = wui_tk_ui_event_pointer(p, time_ms += 1000u);
    return wui_tk_surface_dispatch(surface, &ev);
}

static bool scroll(wui_tk_surface *surface, float dx, float dy)
{
    return pointer(surface, (wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_SCROLL, .pos = {20, 20}, .scroll_x = dx, .scroll_y = -dy,
    });
}

static void click(wui_tk_surface *surface, int x, int y)
{
    wui_tk_pointer_event p = {
        .kind = WUI_TK_POINTER_PRESS, .button = WUI_TK_POINTER_BUTTON_PRIMARY, .pos = {x, y},
    };
    assert(pointer(surface, p));
    p.kind = WUI_TK_POINTER_RELEASE;
    pointer(surface, p);
}

static void check_wide_line(wui_tk_font_session *fonts, float scale, bool mixed)
{
    enum { width = 100000, mark = width - 7 };
    wui_tk_font_begin_frame(fonts, scale);
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);
    wsap_editor_view view;
    assert(wsap_editor_view_init(&view, NULL, false, NULL, fonts, 13));
    char *line = malloc(width);
    assert(line);
    memset(line, 'a', width);
    if (mixed) memcpy(line + width / 2, "é", 2);
    line[mark] = 'Z';
    assert(editor_document_insert(view.doc, 0, line, width));
    free(line);
    assert(wui_tk_surface_set_root(&surface, &view.widget));
    wui_tk_surface_set_scale(&surface, (wui_tk_css_scale_ctx){ .dpi_scale = scale });
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(wui_tk_px(scale, 1000), wui_tk_px(scale, 400)));
    wui_tk_scene scene = {0};
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    wsap_editor_view_set_caret(&view, 0, mark);
    wsap_editor_view_scroll_to_caret(&view);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(view.scroll_x_px > 0);
    bool found = false;
    for (uint32_t i = 0; i < scene.op_count; ++i) {
        const wui_tk_scene_op *op = &scene.ops[i];
        if (op->kind != WUI_TK_OP_TEXT_RUN) continue;
        wui_tk_str text = wui_tk_scene_op_text(&scene, op);
        const char *z = memchr(text.data, 'Z', text.len);
        if (!z) continue;
        found = true;
        if (view.mono_all_styles_uniform) {
            /* The scene contains only a small window into this line. The
             * glyph and hit test must use the same fractional advance. */
            assert(text.len < 1024);
            int x = op->bounds_px.x + (int)roundf((float)(z - text.data) * view.mono_ascii_adv_px[0]);
            assert(x > view.gutter_w && x < view.minimap_rect.x);
            click(&surface, x, view.pad_y + view.line_h / 2);
            assert(wsap_editor_view_caret_offset(&view) == mark);
        }
    }
    assert(found);
    wui_tk_scene_destroy(&scene);
    wui_tk_surface_destroy(&surface);
    wsap_editor_view_destroy(&view);
}

static wui_tk_rect2i check_vim_scene(wui_tk_surface *surface, wsap_editor_view *view, bool visible)
{
    wui_tk_scene scene = {0};
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    wui_tk_rect2i text = text_bounds(&scene, "(auth)");
    wui_tk_rect2i block = {0}, pairs[2] = {0};
    unsigned n = 0;
    bool inverted = false;
    for (uint32_t i = 0; i < scene.op_count; ++i) {
        const wui_tk_scene_op *op = &scene.ops[i];
        wui_tk_rect2i r = op->bounds_px;
        if (op->kind == WUI_TK_OP_RECT && r.x >= text.x && r.x < text.x + text.width &&
            r.y >= text.y && r.y < text.y + text.height) {
            /* A stroked cell would also emit one-pixel edge rectangles. */
            assert(r.y == text.y && r.height == text.height && r.width > 1);
            if (wui_tk_color_eq(op->color0, view->theme->caret)) {
                assert(!block.width && op->color0.a == 255);
                block = r;
            } else {
                assert(n < 2 && op->color0.a < 100);
                pairs[n++] = r;
            }
        }
        if (op->kind == WUI_TK_OP_TEXT_RUN && wui_tk_rect2i_eq(r, text) &&
            wui_tk_color_eq(op->color0, view->theme->bg)) {
            assert(i && scene.ops[i - 1].kind == WUI_TK_OP_PUSH_CLIP);
            assert(wui_tk_rect2i_eq(scene.ops[i - 1].bounds_px, block));
            inverted = true;
        }
    }
    assert(n == 2);
    unsigned left = pairs[0].x < pairs[1].x ? 0 : 1;
    wui_tk_rect2i right = pairs[1 - left];
    assert(pairs[left].x == text.x);
    assert(abs(right.x + right.width - text.x - text.width) <= 1);
    assert(visible == (block.width > 0) && visible == inverted);
    if (visible) assert(wui_tk_rect2i_eq(block, right));
    wui_tk_scene_destroy(&scene);
    return text;
}

static void check_selection_block(wui_tk_surface *surface, wsap_editor_view *view,
                                  bool forward, bool visible)
{
    wui_tk_scene scene = {0};
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    wui_tk_rect2i selection = {0}, block = {0};
    for (uint32_t i = 0; i < scene.op_count; ++i) {
        const wui_tk_scene_op *op = &scene.ops[i];
        if (op->kind != WUI_TK_OP_RECT || op->bounds_px.y != view->pad_y) continue;
        if (wui_tk_color_eq(op->color0, view->theme->selection)) selection = op->bounds_px;
        if (wui_tk_color_eq(op->color0, view->theme->caret)) block = op->bounds_px;
    }
    assert(selection.width > view->cell_w && visible == (block.width > 0));
    if (visible) {
        assert(block.y == selection.y && block.height == selection.height);
        if (forward) assert(block.x + block.width == selection.x + selection.width);
        else assert(block.x == selection.x);
    }
    wui_tk_scene_destroy(&scene);
}

static void check_vim_caret(wui_tk_font_session *fonts, float scale)
{
    const char sample[] = "(auth)\r\nx \n\né";
    struct editor_document *doc = editor_document_create();
    assert(doc && editor_document_replace(doc, 0, 0, sample, sizeof(sample) - 1));
    wui_tk_font_begin_frame(fonts, scale);
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);
    wsap_editor_view view;
    assert(wsap_editor_view_init(&view, doc, true, NULL, fonts, 14));
    assert(wui_tk_surface_set_root(&surface, &view.widget));
    wui_tk_surface_set_scale(&surface, (wui_tk_css_scale_ctx){ .dpi_scale = scale });
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(wui_tk_px(scale, 400), wui_tk_px(scale, 200)));
    wui_tk_widget_focus(&view.widget);
    wsap_cursors_set(&view.cursors, 6, 6);
    wsap_editor_view_set_vim_enabled(&view, true);
    const struct wsap_cursor *pc = wsap_cursors_primary_const(&view.cursors);
    assert(pc->head == 5 && pc->anchor == 5);
    wui_tk_surface_tick(&surface, 1000);
    wui_tk_rect2i text = check_vim_scene(&surface, &view, true);
    wui_tk_surface_tick(&surface, 1530);
    check_vim_scene(&surface, &view, false);
    wui_tk_surface_tick(&surface, 2060);
    check_vim_scene(&surface, &view, true);

    /* Drag over "auth". The selection ends at ')', but the block must blink
     * on 'h'. Moving the active endpoint to the left keeps it on 'a'. */
    int y = text.y + text.height / 2;
    wui_tk_pointer_event drag = {
        .kind = WUI_TK_POINTER_PRESS, .button = WUI_TK_POINTER_BUTTON_PRIMARY,
        .pos = {text.x + (int)lroundf(1.25f * view.mono.advance), y},
    };
    assert(pointer(&surface, drag));
    drag.kind = WUI_TK_POINTER_MOTION;
    drag.pos.x = text.x + (int)lroundf(3 * view.mono.advance);
    assert(pointer(&surface, drag));
    drag.kind = WUI_TK_POINTER_RELEASE;
    drag.pos.x = text.x + (int)lroundf(5 * view.mono.advance);
    assert(pointer(&surface, drag));
    assert(pc->anchor == 1 && pc->head == 5 && wsap_editor_view_caret_offset(&view) == 4);
    wui_tk_surface_tick(&surface, 3000);
    check_selection_block(&surface, &view, true, true);
    wui_tk_surface_tick(&surface, 3530);
    check_selection_block(&surface, &view, true, false);
    wui_tk_surface_tick(&surface, 4060);
    check_selection_block(&surface, &view, true, true);
    /* Add a primary selection on line two. The original, now secondary,
     * block on the first line must still match the same selection edge. */
    assert(wsap_cursors_add(&view.cursors, (struct wsap_cursor){.anchor = 8, .head = 10}, doc));
    wsap_editor_view_refresh_caret(&view);
    assert(wsap_editor_view_caret_offset(&view) == 9);
    check_selection_block(&surface, &view, true, true);
    wsap_cursors_set(&view.cursors, 5, 1);
    pc = wsap_cursors_primary_const(&view.cursors);
    wsap_editor_view_refresh_caret(&view);
    assert(wsap_editor_view_caret_offset(&view) == 1);
    check_selection_block(&surface, &view, false, true);

    /* The right side of a glyph targets the glyph. A click beyond the
     * line targets its final character, including an actual space. */
    click(&surface, text.x + view.cell_w - 2, y);
    assert(pc->head == 0);
    int past = text.x + text.width + 50;
    click(&surface, past, y);
    assert(pc->head == 5);
    click(&surface, past, y + text.height);
    assert(pc->head == 9);
    click(&surface, past, y + 2 * text.height);
    assert(pc->head == 11);
    click(&surface, past, y + 3 * text.height);
    assert(pc->head == 12);
    wsap_cursors_set(&view.cursors, 14, 14);
    wsap_editor_view_scroll_to_caret(&view);
    assert(pc->head == 12 && pc->anchor == 12);
    wsap_cursors_set(&view.cursors, 0, 6);
    wsap_editor_view_scroll_to_caret(&view);
    assert(pc->head == 6 && pc->anchor == 0 && wsap_editor_view_caret_offset(&view) == 5);
    wsap_cursors_set(&view.cursors, 0, 8);
    assert(wsap_editor_view_caret_offset(&view) == 5);
    wsap_cursors_set(&view.cursors, 12, 14);
    assert(wsap_editor_view_caret_offset(&view) == 12);
    wsap_editor_view_set_vim_enabled(&view, false);
    assert(wsap_editor_view_caret_offset(&view) == 14);
    click(&surface, past, y);
    assert(pc->head == 6);

    /* With 16 px Menlo a boundary lands exactly on a half pixel after 64
     * cells at 1x and 32 at 2x. Hit testing must match the painted block. */
    char row[72];
    memset(row, 'x', sizeof(row));
    assert(editor_document_replace(doc, 0, sizeof(sample) - 1, row, sizeof(row)));
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(wui_tk_px(scale, 1200), wui_tk_px(scale, 200)));
    wsap_editor_view_set_font_size(&view, 16);
    wsap_editor_view_set_vim_enabled(&view, true);
    uint64_t col = scale == 1.0f ? 64 : 32;
    wsap_cursors_set(&view.cursors, col, col);
    wsap_editor_view_refresh_caret(&view);
    wui_tk_scene scene = {0};
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    wui_tk_rect2i block = {0};
    for (uint32_t i = 0; i < scene.op_count; ++i) {
        const wui_tk_scene_op *op = &scene.ops[i];
        if (op->kind == WUI_TK_OP_RECT && wui_tk_color_eq(op->color0, view.theme->caret))
            block = op->bounds_px;
    }
    assert(block.x > view.gutter_w && block.height == view.line_h);
    click(&surface, block.x - 1, block.y + block.height / 2);
    assert(wsap_cursors_primary_const(&view.cursors)->head == col - 1);
    click(&surface, block.x, block.y + block.height / 2);
    assert(wsap_cursors_primary_const(&view.cursors)->head == col);
    wui_tk_scene_destroy(&scene);
    wui_tk_surface_destroy(&surface);
    wsap_editor_view_destroy(&view);
}

static wui_tk_rect2i caret_bounds(wui_tk_surface *surface, wsap_editor_view *view, wui_tk_scene *scene)
{
    wsap_caret_reset(&view->caret);
    wsap_editor_view_refresh_caret(view);
    assert(wui_tk_surface_build_scene(surface, scene) == WUI_TK_OK);
    for (uint32_t i = 0; i < scene->op_count; i++) {
        const wui_tk_scene_op *op = &scene->ops[i];
        if (op->kind == WUI_TK_OP_RECT && wui_tk_color_eq(op->color0, view->theme->caret)) return op->bounds_px;
    }
    assert(0 && "missing caret");
    return (wui_tk_rect2i){0};
}

/* Moving up and down past a hint keeps the caret where the user sees it. */
static void check_hint_caret(wui_tk_font_session *fonts, float scale, bool vim)
{
    static const char first[] = "owned_ids = list(service.get(user, every, workspace))\n";
    static const char second[] = "service.delete_workspaces(owned_ids, force, every, workspace)\n";
    enum { NAME_END = 9, ARGUMENT = 29, FIRST = sizeof(first) - 1, SECOND = sizeof(second) - 1 };
    struct editor_document *doc = editor_document_create();
    assert(doc && editor_document_replace(doc, 0, 0, first, FIRST) &&
           editor_document_replace(doc, FIRST, 0, second, SECOND));
    wui_tk_font_begin_frame(fonts, scale);
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);
    wsap_editor_view view;
    assert(wsap_editor_view_init(&view, doc, true, NULL, fonts, 14));
    assert(wui_tk_surface_set_root(&surface, &view.widget));
    wui_tk_surface_set_scale(&surface, (wui_tk_css_scale_ctx){ .dpi_scale = scale });
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(wui_tk_px(scale, 1000), wui_tk_px(scale, 200)));
    wui_tk_widget_focus(&view.widget);
    wsap_editor_view_set_vim_enabled(&view, vim);
    assert(wsap_inlay_hints_add(&view.inlay_hints, 0, NAME_END, ": list[Any]", WSAP_INLAY_TYPE));
    assert(wsap_inlay_hints_add(&view.inlay_hints, 0, ARGUMENT, "user_id=", WSAP_INLAY_PARAMETER));

    wui_tk_scene scene = {0};
    const struct wsap_cursor *pc = wsap_cursors_primary_const(&view.cursors);
    wsap_cursors_set(&view.cursors, NAME_END, NAME_END);
    wui_tk_rect2i caret = caret_bounds(&surface, &view, &scene);
    wui_tk_rect2i type = text_bounds(&scene, ": list[Any]"), argument = text_bounds(&scene, "user_id=");
    assert(vim ? caret.x >= type.x + type.width : caret.x <= type.x && caret.x > type.x - view.cell_w);
    wsap_cursors_set(&view.cursors, vim ? NAME_END - 1 : NAME_END + 1, vim ? NAME_END - 1 : NAME_END + 1);
    int hint_span = abs(caret_bounds(&surface, &view, &scene).x - caret.x);
    wsap_cursors_set(&view.cursors, ARGUMENT, ARGUMENT);
    caret = caret_bounds(&surface, &view, &scene);
    assert(caret.x >= argument.x + argument.width && caret.x < argument.x + argument.width + view.cell_w);

    for (uint64_t at = FIRST; at < FIRST + SECOND - 1; at++) {
        wsap_cursors_set(&view.cursors, at, at);
        int x = caret_bounds(&surface, &view, &scene).x;
        wui_tk_ui_event up = wui_tk_ui_event_text("k", 1, 0), down = wui_tk_ui_event_text("j", 1, 0);
        if (vim) wui_tk_surface_dispatch(&surface, &up);
        else wsap_cursors_move_up(&view.cursors, doc, false);
        assert(pc->head < FIRST);
        int above = caret_bounds(&surface, &view, &scene).x;
        bool in_hint = (x > type.x - view.cell_w && x < type.x + type.width + view.cell_w) ||
                       (x > argument.x - view.cell_w && x < argument.x + argument.width + view.cell_w);
        assert(abs(above - x) <= (in_hint ? (hint_span + 1) / 2 + view.cell_w : view.cell_w));
        if (vim) wui_tk_surface_dispatch(&surface, &down);
        else wsap_cursors_move_down(&view.cursors, doc, false);
        assert(pc->head == at);
    }
    wui_tk_scene_destroy(&scene);
    wui_tk_surface_destroy(&surface);
    wsap_editor_view_destroy(&view);
}

static void check_pixel_scroll(wui_tk_font_session *fonts)
{
    char text[1024] = "first\nsecond\n";
    size_t long_start = strlen(text);
    memset(text + long_start, 'x', 256);
    for (int i = 0; i < 60; i++) strcat(text, "\ntail");
    struct editor_document *doc = editor_document_create();
    assert(doc && editor_document_replace(doc, 0, 0, text, strlen(text)));
    wui_tk_font_begin_frame(fonts, 1.5f);
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);
    wsap_editor_view view;
    assert(wsap_editor_view_init(&view, doc, true, wsap_theme_at(0), fonts, 14));
    assert(wui_tk_surface_set_root(&surface, &view.widget));
    wui_tk_surface_set_scale(&surface, (wui_tk_css_scale_ctx){ .dpi_scale = 1.5f });
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(1200, 612));
    wui_tk_scene scene = {0};
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(view.line_h == 30 && view.vbar.track.width && view.hbar.track.width);
    wui_tk_rect2i second = text_bounds(&scene, "second");
    int thumb_y = view.vbar.thumb.y;
    uint64_t gen = view.minimap_tex_gen;

    /* Native distances are device pixels, even at fractional display scale. */
    assert(scroll(&surface, 0.75f, 0.25f));
    assert(view.scroll_x_px == 0 && view.scroll_y_px == 0);
    assert(scroll(&surface, 2.25f, 10.75f));
    assert(view.scroll_x_px == 3 && view.scroll_y_px == 11 && view.scroll_y_lines == 0);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(text_bounds(&scene, "second").x == second.x - 3);
    assert(text_bounds(&scene, "second").y == second.y - 11);
    assert(text_bounds(&scene, "2").y == second.y - 11);
    assert(view.vbar.thumb.y > thumb_y && view.minimap_tex_gen == gen);

    /* The same cached batch must translate again without accumulating drift. */
    assert(scroll(&surface, 0, 2));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    int y = second.y - 13;
    assert(text_bounds(&scene, "second").y == y && text_bounds(&scene, "2").y == y);
    click(&surface, second.x - 3, y);
    assert(wsap_cursors_primary_const(&view.cursors)->head == 6u);
    click(&surface, 2, y);
    assert(wsap_breakpoints_find(&view.breakpoints, 1u));

    struct wsap_popup_item items[15] = {0};
    wsap_editor_view_show_items(&view, WSAP_POPUP_CODE_ACTIONS, items, 15u, NULL, NULL);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(view.popup_rect_valid && view.popup_anchor_rect.y == y);
    assert(scroll(&surface, 0, 1.5f));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(view.popup_anchor_rect.y == y - 1);
    wui_tk_pointer_event list = {
        .kind = WUI_TK_POINTER_SCROLL, .pos = {view.popup_rect.x + 10, view.popup_rect.y + 10},
        .scroll_y = -18.0f,
    };
    assert(pointer(&surface, list) && view.popup_scroll == 0u);
    assert(pointer(&surface, list) && view.popup_scroll == 1u);
    list.scroll_y = -1e10f;
    assert(pointer(&surface, list) && view.popup_scroll == 5u);
    assert(view.scroll_y_px == 14 && view.scroll_remainder_px.y == 0.5f);
    wsap_editor_view_popup_dismiss(&view);
    assert(scroll(&surface, 0, 0.5f) && view.scroll_y_px == 15);

    wui_tk_pointer_event wheel = {
        .kind = WUI_TK_POINTER_SCROLL, .pos = {20, 20}, .notches = true, .scroll_y = -0.5f,
    };
    assert(pointer(&surface, wheel) && view.scroll_y_lines == 2 && view.scroll_y_px == 0);
    wheel.mods = WUI_TK_UI_MOD_SHIFT;
    assert(pointer(&surface, wheel) && view.scroll_x_px == 57 && view.scroll_y_lines == 2);
    wheel = (wui_tk_pointer_event){.kind = WUI_TK_POINTER_SCROLL, .pos = {20, 20}, .scroll_lines = 1};
    assert(pointer(&surface, wheel) && view.scroll_y_lines == 1);
    assert(scroll(&surface, 1e10f, 1e10f));
    assert(view.scroll_y_lines == 43 && view.scroll_y_px == 0);
    assert(view.scroll_x_px == view.cached_scroll_x_max);
    assert(scroll(&surface, 0.75f, 0.75f) && scroll(&surface, -1, -1));
    assert(view.scroll_y_lines == 42 && view.scroll_y_px == 29);
    assert(view.scroll_x_px == view.cached_scroll_x_max - 1);
    assert(scroll(&surface, -1e10f, -1e10f));
    assert(view.scroll_y_lines == 0 && view.scroll_y_px == 0 && view.scroll_x_px == 0);

    /* A folded line consumes no space. Crossing a wrap boundary in either
     * direction must keep the top document line and change only the subrow. */
    assert(editor_folds_add(view.folds, 0, 1, NULL));
    view.soft_wrap = true;
    assert(scroll(&surface, 9, 61));
    assert(view.scroll_x_px == 0 && view.scroll_y_lines == 2);
    assert(view.scroll_y_subrow == 1 && view.scroll_y_px == 1);
    assert(!scroll(&surface, 9, 0));
    assert(scroll(&surface, 0, -2));
    assert(view.scroll_y_lines == 2 && view.scroll_y_subrow == 0 && view.scroll_y_px == 29);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(!view.hbar.track.width);
    click(&surface, second.x, view.pad_y + 1);
    uint64_t head = wsap_cursors_primary_const(&view.cursors)->head;
    assert(head > long_start && head < long_start + 256u);
    wsap_editor_view_scroll_to_caret(&view);
    assert(view.scroll_y_px == 29);
    assert(scroll(&surface, 0, 2.25f));
    wsap_editor_view_scroll_to_caret(&view);
    assert(view.scroll_y_subrow == 1 && view.scroll_y_px == 0 && view.scroll_remainder_px.y == 0);
    assert(scroll(&surface, 0, 1.25f));
    click(&surface, view.minimap_rect.x + 5, view.pad_y);
    assert(view.scroll_y_lines == 0 && view.scroll_y_subrow == 0 && view.scroll_y_px == 0);
    assert(view.scroll_remainder_px.y == 0);

    /* Row commands use the same visual mapping and discard partial wheel movement. */
    assert(scroll(&surface, 0, 2.75f));
    wsap_editor_view_scroll_rows(&view, 1);
    assert(view.scroll_y_lines == 2 && view.scroll_y_subrow == 0 && view.scroll_y_px == 0);
    assert(scroll(&surface, 0, 0.25f) && view.scroll_y_px == 0);
    wsap_editor_view_scroll_rows(&view, 1);
    assert(view.scroll_y_lines == 2 && view.scroll_y_subrow == 1);
    wsap_editor_view_scroll_rows(&view, -2);
    assert(view.scroll_y_lines == 0 && view.scroll_y_subrow == 0);

    /* Dragging a thumb uses pixel travel rather than snapping to whole rows. */
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    wui_tk_pointer_event bar = {
        .kind = WUI_TK_POINTER_PRESS, .button = WUI_TK_POINTER_BUTTON_PRIMARY,
        .pos = {view.vbar.thumb.x + 2, view.vbar.thumb.y + 2},
    };
    assert(pointer(&surface, bar) && view.vbar.dragging);
    bar.kind = WUI_TK_POINTER_MOTION;
    bar.pos.y++;
    assert(pointer(&surface, bar));
    assert(view.scroll_y_lines == 0 && view.scroll_y_px > 0);
    bar.kind = WUI_TK_POINTER_RELEASE;
    pointer(&surface, bar);
    assert(!view.vbar.dragging);

    /* The bounded wrap index must follow a jump past the first 4,000 lines. */
    char prefix[4100];
    memset(prefix, '\n', sizeof(prefix));
    assert(editor_document_replace(doc, 0u, 0u, prefix, sizeof(prefix)));
    view.scroll_y_lines = 4102;
    view.scroll_y_px = 0;
    assert(scroll(&surface, 0, 45.25f));
    assert(view.scroll_y_lines == 4102 && view.scroll_y_subrow == 1 && view.scroll_y_px == 15);
    wui_tk_font_begin_frame(fonts, 1.0f);
    wui_tk_surface_set_scale(&surface, (wui_tk_css_scale_ctx){ .dpi_scale = 1.0f });
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(800, 408));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(view.line_h == 20 && view.scroll_y_px == 10 && view.scroll_remainder_px.y == 0);

    /* Shrinking the document clamps both axes before emitting the next frame. */
    view.soft_wrap = false;
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(scroll(&surface, 200, 0) && view.scroll_x_px == 200);
    assert(editor_document_replace(doc, 0u, editor_text_length(editor_document_text(doc)), "short", 5));
    wsap_cursors_set(&view.cursors, 0u, 0u);
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(!view.scroll_x_px && !view.scroll_y_lines && !view.scroll_y_subrow && !view.scroll_y_px);
    assert(text_bounds(&scene, "short").x > view.gutter_w);

    wui_tk_scene_destroy(&scene);
    wui_tk_surface_destroy(&surface);
    wsap_editor_view_destroy(&view);
}

static bool scene_contains_text(const wui_tk_scene *scene, const char *needle)
{
    size_t nlen = strlen(needle);
    for (uint32_t i = 0; i < scene->op_count; ++i) {
        const wui_tk_scene_op *op = &scene->ops[i];
        if (op->kind != WUI_TK_OP_TEXT_RUN) continue;
        wui_tk_str s = wui_tk_scene_op_text(scene, op);
        if (s.len >= nlen) {
            for (size_t off = 0; off + nlen <= s.len; ++off) {
                if (memcmp(s.data + off, needle, nlen) == 0) return true;
            }
        }
    }
    return false;
}

static void press_handle(wui_tk_surface *surface, wui_tk_rect2i handle)
{
    assert(handle.width > 2 && handle.height > 2);
    assert(pointer(surface, (wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_PRESS, .button = WUI_TK_POINTER_BUTTON_PRIMARY,
        .pos = {handle.x + 1, handle.y + 1},
    }));
    assert(wui_tk_surface_captured(surface) != NULL);
}

static void release_handle(wui_tk_surface *surface, int x, int y)
{
    assert(pointer(surface, (wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_RELEASE, .button = WUI_TK_POINTER_BUTTON_PRIMARY,
        .pos = {x, y},
    }));
    assert(!wui_tk_surface_captured(surface));
}

static void check_resize_interactions(wui_tk_font_session *fonts)
{
    wui_tk_font_begin_frame(fonts, 1);
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);
    wsap_editor_view view;
    assert(wsap_editor_view_init(&view, NULL, false, NULL, fonts, 14));
    const char text[] = "first\n2\n3\n4\n5\n6\n7\n8\n9\nlast";
    assert(editor_document_replace(view.doc, 0, 0, text, sizeof(text) - 1));
    assert(wui_tk_surface_set_root(&surface, &view.widget));
    wui_tk_scene scene = {0};
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(800, 120));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    press_handle(&surface, view.minimap_rect);
    assert(view.minimap_dragging);
    release_handle(&surface, 750, 119);
    assert(view.scroll_y_lines > 0);
    press_handle(&surface, view.minimap_rect);
    assert(!view.scroll_y_lines);
    wsap_editor_view_set_show_minimap(&view, false);
    assert(!view.minimap_dragging && !wui_tk_surface_captured(&surface));
    wsap_editor_view_set_show_minimap(&view, true);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    press_handle(&surface, view.minimap_rect);
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(240, 120));
    assert(!view.minimap_dragging && !wui_tk_surface_captured(&surface));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(!view.minimap_visible && !view.minimap_dragging && !wui_tk_surface_captured(&surface));

    press_handle(&surface, view.vbar.thumb);
    assert(view.vbar.dragging);
    release_handle(&surface, 236, 119);
    assert(view.scroll_y_lines > 0);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    press_handle(&surface, view.vbar.thumb);
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(240, 460));
    assert(!view.vbar.dragging && !wui_tk_surface_captured(&surface));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(!view.vbar.track.width && !view.vbar.dragging && !wui_tk_surface_captured(&surface));

    assert(wsap_inlay_hints_add(&view.inlay_hints, 0, 0, "a very long hint that forces horizontal scrolling",
                                WSAP_INLAY_TYPE));
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(view.hbar.track.width && scroll(&surface, 120, 0) && view.scroll_x_px == 120);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    press_handle(&surface, view.hbar.thumb);
    assert(view.hbar.dragging);
    release_handle(&surface, 239, 459);
    assert(view.scroll_x_px == view.cached_scroll_x_max && view.scroll_x_px > 120);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    press_handle(&surface, view.hbar.thumb);
    view.show_inlay_hints = false;
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(!view.hbar.track.width && !view.hbar.dragging && !wui_tk_surface_captured(&surface));
    assert(view.scroll_x_px == 0 && text_bounds(&scene, "first").x > view.gutter_w);
    wui_tk_scene_destroy(&scene);
    wui_tk_surface_destroy(&surface);
    wsap_editor_view_destroy(&view);
}

static void check_viewport_reflow(wui_tk_font_session *fonts)
{
    wui_tk_font_begin_frame(fonts, 1);
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);
    wsap_editor_view view;
    assert(wsap_editor_view_init(&view, NULL, false, NULL, fonts, 14));
    wsap_editor_view_set_show_minimap(&view, false);
    const char text[] = "1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n"
                        "abcdefghijklmnopqrstuvwxyzabcdefghijklmnopqrstuvwxyzabcdefghij\n"
                        "12\n13\n14\n15\n16\n17\n18\n19\n20\n";
    assert(editor_document_replace(view.doc, 0, 0, text, sizeof(text) - 1));
    wsap_cursors_set(&view.cursors, 80, 80);
    assert(wui_tk_surface_set_root(&surface, &view.widget));
    wui_tk_widget_focus(&view.widget);
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(800, 420));
    assert(scene_has_caret(&surface, view.line_h));
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(320, 120));
    assert(scene_has_caret(&surface, view.line_h));
    assert(view.scroll_x_px > 0 && view.scroll_y_lines > 0);
    int scroll_x = view.scroll_x_px;
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(40, 120));
    (void)scene_has_caret(&surface, view.line_h);
    assert(!view.hbar.track.width && view.scroll_x_px == scroll_x);
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(320, 120));
    assert(scene_has_caret(&surface, view.line_h) && view.scroll_x_px == scroll_x);
    view.soft_wrap = true;
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(scene_has_caret(&surface, view.line_h) && !view.scroll_x_px);
    wsap_editor_view_set_font_size(&view, 20);
    assert(scene_has_caret(&surface, view.line_h));

    /* Resizing while reading another part of the file must leave the caret offscreen. */
    assert(scroll(&surface, 0, -1e6f));
    assert(!scene_has_caret(&surface, view.line_h));
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(240, 160));
    assert(!scene_has_caret(&surface, view.line_h));
    assert(view.scroll_y_lines == 0);

    /* Repeated reflow must preserve the first visible byte within a wrapped line. */
    char line[1000];
    memset(line, 'x', sizeof(line));
    assert(editor_document_replace(view.doc, 0, sizeof(text) - 1, line, sizeof(line)));
    wsap_cursors_set(&view.cursors, 0, 0);
    view.scroll_y_subrow = 12;
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(!scene_has_caret(&surface, view.line_h));
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(400, 160));
    assert(!scene_has_caret(&surface, view.line_h));
    assert(view.scroll_y_subrow > 0 && view.scroll_y_subrow < 12);
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(240, 160));
    assert(!scene_has_caret(&surface, view.line_h));
    assert(view.scroll_y_subrow == 12);
    assert(wsap_editor_view_last_visible_line(&view) == 0);
    assert(wsap_inlay_hints_add(&view.inlay_hints, 0, 2, "long type label", WSAP_INLAY_TYPE));
    assert(wsap_inlay_hints_add(&view.inlay_hints, 0, 20, "long type label", WSAP_INLAY_TYPE));
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(!scene_has_caret(&surface, view.line_h));
    assert(view.scroll_y_subrow > 12);
    view.show_inlay_hints = false;
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(!scene_has_caret(&surface, view.line_h));
    assert(view.scroll_y_subrow == 12);
    wui_tk_surface_destroy(&surface);
    wsap_editor_view_destroy(&view);
}

static void check_text_runs(const wui_tk_scene *before, const wui_tk_scene *after)
{
    uint32_t a = 0, b = 0;
    for (;;) {
        while (a < before->op_count && before->ops[a].kind != WUI_TK_OP_TEXT_RUN) ++a;
        while (b < after->op_count && after->ops[b].kind != WUI_TK_OP_TEXT_RUN) ++b;
        if (a == before->op_count || b == after->op_count) break;
        wui_tk_rect2i r = before->ops[a].bounds_px, t = after->ops[b].bounds_px;
        assert(r.x == t.x && r.y == t.y && r.width == t.width && r.height == t.height);
        assert(wui_tk_color_eq(before->ops[a].color0, after->ops[b].color0));
        assert(before->ops[a].font_role == after->ops[b].font_role);
        assert(before->ops[a].param0 == after->ops[b].param0);
        assert(before->ops[a].param2 == after->ops[b].param2);
        wui_tk_str left = wui_tk_scene_op_text(before, &before->ops[a++]);
        wui_tk_str right = wui_tk_scene_op_text(after, &after->ops[b++]);
        assert(left.len == right.len && !memcmp(left.data, right.data, left.len));
    }
    assert(a == before->op_count && b == after->op_count);
}

static void setup_text_view(wsap_editor_view *view, wui_tk_surface *surface,
                            wui_tk_font_session *fonts)
{
    wui_tk_surface_init(surface, NULL, NULL);
    wui_tk_surface_set_fonts(surface, fonts);
    assert(wsap_editor_view_init(view, NULL, false, NULL, fonts, 13));
    wsap_editor_view_set_show_minimap(view, false);
    assert(wui_tk_surface_set_root(surface, &view->widget));
    wui_tk_surface_resize(surface, wui_tk_vec2i_make(440, 330));
}

static void check_text_fallback(wui_tk_font_session *fonts)
{
    for (int use_fonts = 0; use_fonts <= 1; ++use_fonts) {
        wui_tk_surface surface;
        wsap_editor_view view;
        setup_text_view(&view, &surface, use_fonts ? fonts : NULL);
        assert(editor_document_insert(view.doc, 0, "alpha\nbeta", 10));
        wui_tk_scene scene = {0};
        assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
        int lines = 0;
        for (uint32_t i = 0; i < scene.op_count; ++i) {
            const wui_tk_scene_op *op = &scene.ops[i];
            wui_tk_str text = wui_tk_scene_op_text(&scene, op);
            if (!wui_tk_str_eq(text, WUI_TK_LIT("alpha")) &&
                !wui_tk_str_eq(text, WUI_TK_LIT("beta"))) continue;
            assert(op->kind == (use_fonts ? WUI_TK_OP_TEXT_RUN : WUI_TK_OP_GRID_TEXT));
            assert(op->bounds_px.height == view.line_h);
            if (use_fonts) assert(op->font_role == WUI_TK_FONT_MONO);
            ++lines;
        }
        assert(lines == 2);
        wui_tk_scene_destroy(&scene);
        wui_tk_surface_destroy(&surface);
        wsap_editor_view_destroy(&view);
    }
}

static void check_large_outline(wui_tk_font_session *fonts)
{
    enum { count = 650, line = 610 * 4 };
    char *source = malloc(64 * count);
    assert(source);
    size_t pos = 0;
    for (int i = 0; i < count; ++i) {
        int n = snprintf(source + pos, 64, "int func_%d(void) {\n    return 42;\n}\n\n", i);
        assert(n > 0 && n < 64);
        pos += (size_t)n;
    }
    wsap_editor_view view;
    wui_tk_surface surface;
    setup_text_view(&view, &surface, fonts);
    assert(editor_document_replace(view.doc, 0, 0, source, pos));
    free(source);
    wsap_editor_view_set_lang(&view, WSAP_LANG_C);
    wui_tk_scene scene = {0};
    const int tops[] = {line + 1, 1, line + 1};
    for (size_t i = 0; i < sizeof(tops) / sizeof(*tops); ++i) {
        view.scroll_y_lines = tops[i];
        wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
        assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
        assert(view.sticky_count == 1 && view.sticky_lines[0] == (uint32_t)tops[i] - 1);
    }
    assert(editor_document_replace(view.doc, 0, 0, "\n", 1));
    view.scroll_y_lines = line + 2;
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(view.sticky_count == 1 && view.sticky_lines[0] == line + 1);
    assert(editor_document_replace(view.doc, 0, 1, "", 0));
    wui_tk_scene_destroy(&scene);
    assert(wsap_editor_view_toggle_fold(&view, line));
    assert(editor_folds_hidden(view.folds, line + 1));
    assert(wsap_editor_view_toggle_fold(&view, line));
    assert(!editor_folds_hidden(view.folds, line + 1));
    wsap_editor_view_fold_at_level(&view, 0);
    assert(editor_folds_count(view.folds) == count);
    assert(editor_folds_hidden(view.folds, 4 * count - 2));
    wui_tk_surface_destroy(&surface);
    wsap_editor_view_destroy(&view);
}

static void check_row_repaint(wsap_editor_view *view, wui_tk_surface *surface)
{
    wui_tk_scene actual = {0}, reference = {0};
    wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(surface, &actual) == WUI_TK_OK);
    int width = view->cached_max_line_w;
    /* Applying the theme discards the viewport batches without advancing
     * the deferred fold refresh or changing the syntax tree. */
    wsap_editor_view_set_theme(view, view->theme);
    assert(wui_tk_surface_build_scene(surface, &reference) == WUI_TK_OK);
    assert(view->cached_max_line_w == width);
    assert(actual.op_key_count && actual.op_key_count == reference.op_key_count);
    for (uint32_t i = 0; i < actual.op_key_count; ++i)
        assert(actual.op_keys[i].hash == reference.op_keys[i].hash);
    check_text_runs(&actual, &reference);
    wui_tk_scene_destroy(&reference);
    wui_tk_scene_destroy(&actual);
}

static void check_single_row_edits(wui_tk_font_session *fonts)
{
    wui_tk_font_begin_frame(fonts, 2);
    wui_tk_surface surface;
    wsap_editor_view view;
    setup_text_view(&view, &surface, fonts);
    wui_tk_surface_set_scale(&surface, (wui_tk_css_scale_ctx){ .dpi_scale = 2.0f });
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(1100, 800));
    view.show_whitespaces = WSAP_SHOW_WHITESPACES_ALL;
    const char *source = "int first;\r\n\tint alpha;\r\n    int beta;\r\n"
                         "\tint gamma;  \r\n    int last;\r\n";
    const char *values[] = { "beta", "betaz", "betaxy", "alpha", "a + 1", "漢字",
                             "x\t  ", "/*", "/*b", "abc", "abc\nint x", "abc" };
    for (int lang = 0; lang < 2; ++lang) {
        wsap_editor_view_set_lang(&view, lang ? WSAP_LANG_C : WSAP_LANG_PLAIN);
        const struct editor_text *text = editor_document_text(view.doc);
        assert(editor_document_replace(view.doc, 0, editor_text_length(text), source, strlen(source)));
        size_t at = (size_t)(strstr(source, "beta") - source);
        size_t length = 4;
        for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); ++i) {
            assert(editor_document_replace(view.doc, at, length, values[i], strlen(values[i])));
            length = strlen(values[i]);
            wsap_cursors_set(&view.cursors, at + length, at + length);
            check_row_repaint(&view, &surface);
        }
        wsap_cursors_set(&view.cursors, 0, at + length);
        check_row_repaint(&view, &surface);
        wsap_cursors_set(&view.cursors, at, at);
        check_row_repaint(&view, &surface);
        assert(editor_document_insert(view.doc, 4, "other", 5));
        check_row_repaint(&view, &surface);
    }
    wui_tk_surface_destroy(&surface);
    wsap_editor_view_destroy(&view);
}

static void check_incremental_wrap(wui_tk_font_session *fonts)
{
    wui_tk_font_begin_frame(fonts, 1);
    wui_tk_surface surface;
    wsap_editor_view view;
    setup_text_view(&view, &surface, fonts);
    view.soft_wrap = true;
    char text[4096];
    memset(text, 'a', sizeof(text));
    memcpy(text, "top\r\n", 5);
    memcpy(text + sizeof(text) - 5, "\nlast", 5);
    assert(editor_document_insert(view.doc, 0, text, sizeof(text)));
    const char *edits[] = {"", "xyz", " ", " / ", "-", " ", "\t", "é", "漢字", "💡",
                           "a", "\r\n", "b", " ", "abc", ")", "", "123", ""};
    size_t remove = 0;
    for (size_t i = 0; i < sizeof(edits) / sizeof(edits[0]); ++i) {
        if (i) assert(editor_document_replace(view.doc, 19, remove, edits[i], strlen(edits[i])));
        remove = strlen(edits[i]);
        wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
        wui_tk_scene actual = {0}, reference = {0};
        assert(wui_tk_surface_build_scene(&surface, &actual) == WUI_TK_OK);
        wui_tk_surface fresh_surface;
        wsap_editor_view fresh;
        setup_text_view(&fresh, &fresh_surface, fonts);
        fresh.soft_wrap = true;
        size_t len;
        char *copy = editor_text_dup(editor_document_text(view.doc), &len);
        assert(copy && editor_document_insert(fresh.doc, 0, copy, len));
        free(copy);
        assert(wui_tk_surface_build_scene(&fresh_surface, &reference) == WUI_TK_OK);
        assert(view.cached_wrap_total_rows == fresh.cached_wrap_total_rows);
        check_text_runs(&actual, &reference);
        wui_tk_scene_destroy(&reference);
        wui_tk_scene_destroy(&actual);
        wui_tk_surface_destroy(&fresh_surface);
        wsap_editor_view_destroy(&fresh);
    }
    wui_tk_surface_destroy(&surface);
    wsap_editor_view_destroy(&view);
}

/* Compare the incremental minimap and text colors with an uncached paint of
 * the same syntax tree. The syntax tests compare that tree with a fresh parse. */
static void check_repaint(wsap_editor_view *view, wui_tk_surface *surface)
{
    wui_tk_scene before = {0}, after = {0};
    wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(surface, &before) == WUI_TK_OK);
    size_t bytes = (size_t)view->minimap_tex_w * view->minimap_tex_h * sizeof(uint32_t);
    assert(bytes && view->minimap_pixels);
    uint32_t *copy = malloc(bytes);
    assert(copy);
    memcpy(copy, view->minimap_pixels, bytes);
    wsap_editor_view_drop_minimap_bitmap(view);
    assert(!view->minimap_pixels && !view->minimap_pixel_cap);
    wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(surface, &after) == WUI_TK_OK);
    assert(memcmp(copy, view->minimap_pixels, bytes) == 0);
    wsap_editor_view_reparse(view, true);
    wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(surface, &after) == WUI_TK_OK);
    assert((size_t)view->minimap_tex_w * view->minimap_tex_h * sizeof(uint32_t) == bytes);
    assert(memcmp(copy, view->minimap_pixels, bytes) == 0);
    free(copy);
    check_text_runs(&before, &after);
    wui_tk_scene_destroy(&before);
    wui_tk_scene_destroy(&after);
}

static void check_minimap_columns(wui_tk_font_session *fonts)
{
    wui_tk_surface surface;
    wsap_editor_view view;
    setup_text_view(&view, &surface, fonts);
    wsap_editor_view_set_show_minimap(&view, true);
    view.tab_size = 4;
    char source[256];
    int n = snprintf(source, sizeof(source), "\t  X  Y\n%*sZ\n%*sQ\n", 72, "", 128, "");
    assert(n > 0 && (size_t)n < sizeof(source));
    assert(editor_document_insert(view.doc, 0, source, (size_t)n));
    const float scales[] = { 1.0f, 1.25f, 1.5f, 2.0f, 3.0f };
    for (size_t i = 0; i < sizeof(scales) / sizeof(scales[0]); ++i) {
        float scale = scales[i];
        wui_tk_font_begin_frame(fonts, scale);
        wui_tk_surface_set_scale(&surface, (wui_tk_css_scale_ctx){ .dpi_scale = scale });
        wui_tk_surface_resize(&surface, wui_tk_vec2i_make(wui_tk_px(scale, 800), wui_tk_px(scale, 400)));
        check_repaint(&view, &surface);
        int pitch = view.minimap_pitch * view.minimap_tex_w;
        int band = wui_tk_px(scale, 1);
        float step = 0.85f * scale;
        int a = (int)(6 * step), b = (int)(9 * step), c = (int)(72 * step);
        assert(c < view.minimap_tex_w);
        for (int x = 0; x < view.minimap_tex_w; ++x) {
            bool first = (x >= a && x < a + band) || (x >= b && x < b + band);
            assert((view.minimap_pixels[x] != 0) == first);
            assert((view.minimap_pixels[pitch + x] != 0) == (x >= c && x < c + band));
            assert(!view.minimap_pixels[2 * pitch + x]);
        }
    }
    wui_tk_surface_destroy(&surface);
    wsap_editor_view_destroy(&view);
}

#if defined(WSAP_HAS_TS_PROGRESS) && defined(WSAP_HAS_TS_C)
static void check_syntax_recovery(wui_tk_font_session *fonts)
{
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);
    wsap_editor_view view;
    assert(wsap_editor_view_init(&view, NULL, false, NULL, fonts, 14));
    wsap_editor_view_set_lang(&view, WSAP_LANG_C);
    assert(wui_tk_surface_set_root(&surface, &view.widget));
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(1024, 640));
    const char line[] = "int f(int x) { return x; }\n";
    for (int i = 0; i < 1000; ++i)
        assert(editor_document_insert(view.doc, (sizeof(line) - 1) * i, line, sizeof(line) - 1));
    wui_tk_scene scene = {0};
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(editor_document_insert(view.doc, 0, "\n", 1));
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(view.structure_deferred && wsap_syntax_pending(view.syntax));
    wui_tk_surface_tick(&surface, 1000u);
    wui_tk_surface_tick(&surface, 1149u);
    assert(view.structure_deferred && wsap_syntax_pending(view.syntax));
    for (int i = 0; view.structure_deferred && i < 5000; ++i) {
        wui_tk_surface_tick(&surface, 1150u + 17u * i);
        if (view.structure_deferred) nanosleep(&(struct timespec){.tv_nsec = 1000000}, NULL);
    }
    assert(!view.structure_deferred && !wsap_syntax_pending(view.syntax));
    check_repaint(&view, &surface);
    wui_tk_scene_destroy(&scene);
    wui_tk_surface_destroy(&surface);
    wsap_editor_view_destroy(&view);
}
#endif

static void check_paint_optimizations(wui_tk_font_session *fonts)
{
    /* Build a >20 KiB indented C source document so minimap, indent guides, space dots,
     * batch caching, and debounced single-line reparse are all exercised. */
    size_t cap = 32768u;
    char *buf = malloc(cap);
    assert(buf != NULL);
    size_t pos = 0u;
    for (int f = 0; f < 80; ++f) {
        int n = snprintf(buf + pos, cap - pos,
                         "static int func_%02d(int alpha, int beta)\n"
                         "{\n"
                         "    if (alpha > beta) {\n"
                         "        int total = alpha + beta;\n"
                         "        int delta = alpha - beta;\n"
                         "        int prod = total * delta;\n"
                         "        return prod + %d;\n"
                         "    }\n"
                         "    return alpha + beta;\n"
                         "}\n\n",
                         f, f);
        assert(n > 0 && pos + (size_t)n < cap);
        pos += (size_t)n;
    }
    assert(pos > 16384u);

    wui_tk_font_begin_frame(fonts, 1.0f);
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);

    struct editor_document *doc = editor_document_create();
    assert(doc != NULL);
    assert(editor_document_replace(doc, 0u, 0u, buf, pos));
    free(buf);

    wsap_editor_view view;
    assert(wsap_editor_view_init(&view, doc, true, wsap_theme_at(0), fonts, 13));
    wsap_editor_view_set_lang(&view, WSAP_LANG_C);
    view.scroll_y_lines = 40;
    view.show_whitespaces = WSAP_SHOW_WHITESPACES_BOUNDARY;
    assert(wui_tk_surface_set_root(&surface, &view.widget));
    wui_tk_surface_set_scale(&surface, (wui_tk_css_scale_ctx){ .dpi_scale = 1.0f });
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(1200, 700));

    wui_tk_scene scene = {0};
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(view.minimap_visible);
    assert(view.minimap_tex_gen != 0u);
    assert(view.ws_dot_tex_gen != 0u);

    uint32_t push_clips = 0, pop_clips = 0, space_only_runs = 0;
    uint32_t minimap_imgs = 0, ws_dot_imgs = 0, dot_2x2_rects = 0, tall_guides = 0;
    for (uint32_t i = 0; i < scene.op_count; ++i) {
        const wui_tk_scene_op *op = &scene.ops[i];
        if (op->kind == WUI_TK_OP_PUSH_CLIP) push_clips++;
        else if (op->kind == WUI_TK_OP_POP_CLIP) pop_clips++;
        else if (op->kind == WUI_TK_OP_IMAGE) {
            const wui_tk_image_ref *img = wui_tk_scene_op_cpu_image(&scene, op);
            if (img && img->pixels == view.minimap_pixels) minimap_imgs++;
            else if (img && img->pixels == view.ws_dot_pixels) ws_dot_imgs++;
        } else if (op->kind == WUI_TK_OP_RECT) {
            if (op->bounds_px.width == 2 && op->bounds_px.height == 2) dot_2x2_rects++;
            if (op->bounds_px.width == 1 && op->bounds_px.height > view.line_h &&
                op->bounds_px.x > view.gutter_w && op->bounds_px.x < view.minimap_rect.x) {
                tall_guides++;
            }
        } else if (op->kind == WUI_TK_OP_TEXT_RUN) {
            wui_tk_str s = wui_tk_scene_op_text(&scene, op);
            bool all_sp = s.len > 0;
            for (size_t j = 0; j < s.len; ++j) {
                if (s.data[j] != ' ') { all_sp = false; break; }
            }
            if (all_sp) space_only_runs++;
        }
    }
    assert(minimap_imgs == 1u);
    assert(ws_dot_imgs > 0u);
    assert(dot_2x2_rects == 0u);
    assert(tall_guides > 0u);
    assert(space_only_runs == 0u);
    assert(push_clips == pop_clips && push_clips <= 4u);

    /* Steady repaint hits viewport batch cache and preserves image gens & op count. */
    uint64_t mm_gen0 = view.minimap_tex_gen;
    uint64_t ws_gen0 = view.ws_dot_tex_gen;
    uint32_t ops0 = scene.op_count;
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(view.minimap_tex_gen == mm_gen0);
    assert(view.ws_dot_tex_gen == ws_gen0);
    assert(scene.op_count == ops0);

    /* Returning to the same scroll position must restore the enclosing function. */
    assert(view.sticky_count == 1u && scene_contains_text(&scene, "func_03"));
    view.scroll_y_lines = 0;
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(view.sticky_count == 0u);
    view.scroll_y_lines = 40;
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(view.sticky_count == 1u && scene_contains_text(&scene, "func_03"));

    /* The sticky header stays pinned while the document moves beneath it. */
    int header_y = text_bounds(&scene, "func_03").y;
    assert(scroll(&surface, 0, 5));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(text_bounds(&scene, "func_03").y == header_y);
    assert(scroll(&surface, 0, -5));

    /* Direct annotation mutations must invalidate the viewport batch cache. */
    uint32_t vis_line = (uint32_t)view.scroll_y_lines + 3u;
    struct editor_line vli;
    assert(editor_text_line(editor_document_text(doc), vis_line, &vli));

    assert(wsap_breakpoints_toggle(&view.breakpoints, vis_line));
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    uint32_t circles = 0;
    for (uint32_t i = 0; i < scene.op_count; ++i) {
        if (scene.ops[i].kind == WUI_TK_OP_CIRCLE) circles++;
    }
    assert(circles >= 1u);

    struct editor_diagnostic diag = {
        .range = { .start = vli.start + 4u, .length = 6u },
        .severity = EDITOR_SEVERITY_ERROR,
    };
    assert(editor_diagnostics_add(view.diagnostics, &diag));
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    uint32_t paths = 0, waves = 0;
    for (uint32_t i = 0; i < scene.op_count; ++i) {
        if (scene.ops[i].kind == WUI_TK_OP_PATH) paths++;
        if (scene.ops[i].kind == WUI_TK_OP_WAVY_UNDERLINE) {
            const wui_tk_scene_op *wave = &scene.ops[i];
            assert(wave->wave.half_period == 3 && wave->wave.steps == 2);
            assert(wave->bounds_px.width > 6 && wave->bounds_px.height == 2);
            waves++;
        }
    }
    assert(paths >= 1u);
    assert(waves == 1u);

    /* The marks of the change and the error end on one line, clear of the thin bar. */
    assert(wsap_diff_hunks_add(&view.diff_hunks, 1, 2, WSAP_DIFF_ADDED));
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    int bar_right = view.vbar.track.x + view.vbar.track.width, marks = 0;
    for (uint32_t i = 0; i < scene.op_count; ++i) {
        wui_tk_rect2i b = scene.ops[i].bounds_px;
        if (scene.ops[i].kind != WUI_TK_OP_RECT || b.x < view.vbar.track.x || b.x + b.width >= bar_right) continue;
        assert(b.x + b.width == bar_right - wui_tk_widget_px(&view.widget, 3));
        marks++;
    }
    assert(marks == 2);
    wsap_diff_hunks_clear(&view.diff_hunks);

    /* Scroll shifts minimap bitmap and bumps minimap_tex_gen. */
    mm_gen0 = view.minimap_tex_gen;
    view.scroll_y_lines += 20;
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(view.minimap_tex_gen != mm_gen0);
    uint64_t mm_gen1 = view.minimap_tex_gen;

    /* An edit inside a line parses at once and delays only the folds and scopes. */
    uint32_t edit_line = (uint32_t)view.scroll_y_lines + 4u;
    struct editor_line eli;
    assert(editor_text_line(editor_document_text(doc), edit_line, &eli));
    uint64_t edit_off = eli.start + (eli.length > 8u ? 8u : eli.length);
    wsap_cursors_set(&view.cursors, edit_off, edit_off);
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);

    assert(editor_document_replace(doc, edit_off, 0u, "QZX", 3u));
    wsap_cursors_set(&view.cursors, edit_off + 3u, edit_off + 3u);
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(scene_contains_text(&scene, "QZX"));
    assert(view.minimap_tex_gen != mm_gen1);
    assert(view.structure_deferred);
    assert(view.parsed_revision == editor_document_revision(doc));
    /* A second edit restarts the delay even when the document size stays the same. */
    wui_tk_surface_tick(&surface, 1000u);
    assert(view.structure_deferred);
    assert(editor_document_replace(doc, edit_off, 3u, "JLK", 3u));
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(scene_contains_text(&scene, "JLK"));
    wui_tk_surface_tick(&surface, 1100u);

    /* Scrolling and repainting without another edit must not postpone the refresh. */
    view.scroll_y_lines++;
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    wui_tk_surface_tick(&surface, 1200u);
    assert(view.structure_deferred);
    wui_tk_surface_tick(&surface, 1250u);
    assert(!view.structure_deferred);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(!view.structure_deferred);

    /* A new line moves the folds below it, so they refresh in the same frame. */
    assert(editor_document_replace(doc, edit_off, 2u, "\n", 1u));
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(!view.structure_deferred);
    assert(view.parsed_revision == editor_document_revision(doc));

    wui_tk_scene_destroy(&scene);
    view.scroll_y_lines = 0;
    const struct editor_text *text = editor_document_text(doc);
    struct editor_line line;
    assert(editor_text_line(text, 4, &line));
    check_repaint(&view, &surface);
    /* Move cached tokens across the end of the slot table in both
     * directions. The inserted comment also changes token colors. */
    view.scroll_y_lines = 251;
    struct editor_line middle;
    assert(editor_text_line(text, 254, &middle));
    check_repaint(&view, &surface);
    const char comment[] = "/*\r\nline\n*/\n";
    assert(editor_document_insert(doc, middle.start, comment, sizeof(comment) - 1));
    check_repaint(&view, &surface);
    assert(editor_document_delete(doc, middle.start, sizeof(comment) - 1));
    check_repaint(&view, &surface);
    /* Shift both window edges while the edit falls above the minimap. */
    assert(view.minimap_start_line > 3);
    assert(editor_document_insert(doc, 0, "\n\n\n", 3));
    view.scroll_y_lines += 2;
    check_repaint(&view, &surface);
    assert(editor_document_delete(doc, 0, 3));
    view.scroll_y_lines -= 2;
    check_repaint(&view, &surface);
    assert(editor_document_insert(doc, middle.start, "\n", 1));
    wsap_editor_view_drop_minimap_bitmap(&view);
    check_repaint(&view, &surface);
    assert(editor_document_delete(doc, middle.start, 1));
    check_repaint(&view, &surface);
    view.scroll_y_lines = 0;
    check_repaint(&view, &surface);
    assert(editor_document_insert(doc, line.start, "/*", 2));
    check_repaint(&view, &surface);
    assert(editor_document_delete(doc, line.start, 2));
    check_repaint(&view, &surface);
    wsap_editor_view_set_lang(&view, WSAP_LANG_CPP);
    check_repaint(&view, &surface);
    assert(editor_document_insert(doc, line.start, "/*", 2));
    check_repaint(&view, &surface);
    assert(editor_document_undo(doc, NULL));
    check_repaint(&view, &surface);
    assert(editor_document_insert(doc, line.start, "//\r\n", 4));
    check_repaint(&view, &surface);
    assert(editor_document_insert(doc, line.start, "X", 1));
    assert(editor_document_insert(doc, line.start, "Y", 1));
    check_repaint(&view, &surface);
    wsap_editor_view_set_lang(&view, WSAP_LANG_PLAIN);
    check_repaint(&view, &surface);
    uint64_t before = view.minimap_tex_gen;
    assert(editor_document_insert(doc, editor_text_length(text), "more", 4));
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(view.minimap_tex_gen == before);

    /* A repeated local edit changes only the image that covers that line.
     * Include a band that crosses the boundary of a 160-pixel strip. */
    const uint32_t lines[] = { 4, 53, 107, 4 };
    for (size_t n = 0; n < sizeof(lines) / sizeof(lines[0]); ++n) {
        assert(editor_text_line(text, lines[n], &line));
        for (int edit = 0; edit < 3; ++edit) {
            uint64_t old = view.minimap_tex_gen;
            assert(editor_document_insert(doc, line.start, "abc", 3));
            wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
            assert(view.minimap_tex_gen != old);
            if (edit == 0) continue;
            int height = 0;
            for (uint32_t i = 0; i < scene.op_count; ++i) {
                const wui_tk_image_ref *img = wui_tk_scene_op_cpu_image(&scene, &scene.ops[i]);
                if (img && img->gen == view.minimap_tex_gen) {
                    assert(img->size.x == view.minimap_tex_w);
                    height += img->size.y;
                }
            }
            assert(height == view.minimap_cache_band_h);
        }
    }
    check_repaint(&view, &surface);
    wui_tk_scene_destroy(&scene);
    wui_tk_surface_destroy(&surface);
    wsap_editor_view_destroy(&view);
}

static void check_edge_cases(wui_tk_font_session *fonts)
{
    wui_tk_surface surface;
    wui_tk_scene scene = { 0 };
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);
    wsap_editor_view view;
    assert(wsap_editor_view_init(&view, NULL, false, wsap_theme_at(0), fonts, 14));
    wsap_editor_view_insert_text(&view, "line one\nline two\nline three\n", 29);
    assert(wui_tk_surface_set_root(&surface, &view.widget));
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(400, 110));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);

    /* Extreme scroll_columns counts must clamp without float-to-int UB. */
    wsap_editor_view_scroll_columns(&view, INT_MAX, false);
    wsap_editor_view_scroll_columns(&view, INT_MIN, true);
    assert(view.scroll_x_px >= 0);

    /* Overflowing counts and NULL pointers are safely ignored. */
    wsap_editor_view_set_doc_highlights(&view, NULL, SIZE_MAX, 0);
    wsap_editor_view_flash(&view, NULL, SIZE_MAX);
    uint64_t ws = 99u, we = 99u;
    wsap_editor_view_caret_word(NULL, &ws, &we);
    assert(ws == 0u && we == 0u);

    /* Moving Visual selection upward must adjust offsets without wrapping. */
    wsap_editor_view_set_vim_enabled(&view, true);
    wsap_editor_view_set_caret(&view, 2, 0);
    view.vim->mode = WSAP_VIM_VISUAL;
    view.vim->visual_anchor = 18;
    view.vim->visual_head = 22;
    wsap_cursors_set(&view.cursors, 9, 13);
    wsap_editor_vim_moved(&view, 18);
    assert(view.vim->visual_anchor == 9 && view.vim->visual_head == 13);
    view.vim_wait.cp = 'p';
    wsap_editor_view_set_vim_enabled(&view, false);
    assert(view.vim_wait.cp == 0u);

    /* caret_offset returns 0 when doc is temporarily NULL. */
    struct editor_document *saved_doc = view.doc;
    view.doc = NULL;
    assert(wsap_editor_view_caret_offset(&view) == 0u);
    view.doc = saved_doc;

    /* Clamped debug hover popup clips to the painted card height. */
    wsap_editor_view_show_debug_hover(&view, "obj", "a\nb\nc\nd\ne\nf\ng\nh\ni\nj\nk\nl", true);
    wsap_editor_view_debug_hover_expand(&view, true);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(view.popup_rect_valid && view.popup_rect.height <= 110);

    /* wsap_fit_text initializes *advance even when no font session is attached. */
    wui_tk_surface_set_fonts(&surface, NULL);
    float advance = -1.0f;
    wui_tk_text_spec spec = { .family = "monospace", .role = WUI_TK_FONT_MONO, .size = 14 };
    assert(wsap_fit_text(&view.widget, spec, WUI_TK_LIT("abc"), 10.0f, &advance) == 3u);
    assert(advance == 0.0f);

    wui_tk_scene_destroy(&scene);
    wui_tk_surface_destroy(&surface);
    wsap_editor_view_destroy(&view);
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
    wsap_editor_view_set_font_size(&view, 15.75f);
    check_scale(&view, &surface, 2.0f, 15.75f);
    check_scale(&view, &surface, 1.25f, 15.75f);
    check_scale(&view, &surface, 1.0f, 15.75f);
    wsap_editor_view_set_font_size(&view, 16);
    check_scale(&view, &surface, 2.0f, 16);
    check_scale(&view, &surface, 1.0f, 16);
    check_scale(&view, &surface, 1.5f, 16);
    check_scrolled_run(&view, &surface);
    wui_tk_surface_destroy(&surface);
    wsap_editor_view_destroy(&view);
    check_wide_line(fonts, 1.0f, false);
    check_wide_line(fonts, 1.0f, true);
    check_wide_line(fonts, 1.25f, false);
    check_wide_line(fonts, 1.25f, true);
    check_wide_line(fonts, 2.0f, false);
    check_wide_line(fonts, 2.0f, true);
    check_caret_focus(fonts);
    check_vim_caret(fonts, 1.0f);
    check_vim_caret(fonts, 2.0f);
    check_hint_caret(fonts, 1.0f, false);
    check_hint_caret(fonts, 1.25f, false);
    check_hint_caret(fonts, 2.0f, true);
    check_pixel_scroll(fonts);
    check_resize_interactions(fonts);
    check_viewport_reflow(fonts);
    check_incremental_wrap(fonts);
    check_text_fallback(fonts);
    check_large_outline(fonts);
    check_single_row_edits(fonts);
    check_minimap_columns(fonts);
    check_paint_optimizations(fonts);
    check_edge_cases(fonts);
#if defined(WSAP_HAS_TS_PROGRESS) && defined(WSAP_HAS_TS_C)
    check_syntax_recovery(fonts);
#endif
    wui_tk_font_done_session(fonts);
    return 0;
}
