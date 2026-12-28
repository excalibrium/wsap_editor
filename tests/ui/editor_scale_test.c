#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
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
    uint32_t paths = 0;
    for (uint32_t i = 0; i < scene.op_count; ++i) {
        if (scene.ops[i].kind == WUI_TK_OP_PATH) paths++;
    }
    assert(paths >= 1u);

    /* Scroll shifts minimap bitmap and bumps minimap_tex_gen. */
    mm_gen0 = view.minimap_tex_gen;
    view.scroll_y_lines += 20;
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(view.minimap_tex_gen != mm_gen0);
    uint64_t mm_gen1 = view.minimap_tex_gen;

    /* Single-line non-multiline edit on >16 KiB file defers full reparse and renders immediately. */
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
#ifndef WSAP_HAS_TREE_SITTER
    assert(view.reparse_deferred);
    assert(view.parsed_revision != editor_document_revision(doc));
    /* A second edit restarts the delay even when the document size stays the same. */
    wui_tk_surface_tick(&surface, 1000u);
    assert(view.reparse_deferred);
    assert(editor_document_replace(doc, edit_off, 3u, "JLK", 3u));
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(scene_contains_text(&scene, "JLK"));
    wui_tk_surface_tick(&surface, 1100u);

    /* Scrolling and repainting without another edit must not postpone the parse. */
    view.scroll_y_lines++;
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    wui_tk_surface_tick(&surface, 1200u);
    assert(view.reparse_deferred);
    wui_tk_surface_tick(&surface, 1250u);
    assert(!view.reparse_deferred);
    assert(view.parsed_revision == editor_document_revision(doc));

    /* Inserting a multiline comment delimiter forces synchronous reparse. */
    assert(editor_document_replace(doc, edit_off, 0u, "/*", 2u));
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(!view.reparse_deferred);
    assert(view.parsed_revision == editor_document_revision(doc));

    /* Inserting a newline also reparses synchronously. */
    assert(editor_document_replace(doc, edit_off, 2u, "\n", 1u));
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(!view.reparse_deferred);
    assert(view.parsed_revision == editor_document_revision(doc));
#endif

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
    wsap_editor_view_set_font_size(&view, 16);
    check_scale(&view, &surface, 2.0f, 16);
    check_scale(&view, &surface, 1.0f, 16);
    check_scale(&view, &surface, 1.5f, 16);
    check_scrolled_run(&view, &surface);
    wui_tk_surface_destroy(&surface);
    wsap_editor_view_destroy(&view);
    check_paint_optimizations(fonts);
    wui_tk_font_done_session(fonts);
    return 0;
}
