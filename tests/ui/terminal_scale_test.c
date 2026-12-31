#include <assert.h>
#include "../terminal/capture.h"
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <wui_tk/font.h>
#include <wui_tk/grid.h>
#include <wui_tk/render.h>
#include <wui_tk/scene.h>
#include <wui_tk/widgets.h>

#include "ide/settings.h"
#include "ui/icons/icons.h"
#include "ui/terminal/view.h"

static double now_sec(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void capture_reply(void *ud, const char *bytes, size_t len)
{
    assert(len < 64);
    memcpy(ud, bytes, len);
    ((char *)ud)[len] = '\0';
}

static void check_scale(wsap_terminal_view *view, wui_tk_surface *surface,
                        float scale, float logical_size, char *reply)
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
    int ch = wui_tk_snap_px(scale, logical_size + 2);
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
    /* Search buttons follow display scale independently of terminal font size. */
    int side = wui_tk_px(scale, 16);
    wui_tk_image_ref close;
    if (wsap_icon_cache_get(view->icon_cache, WSAP_ICON_CLOSE, wui_tk_rgb(255, 255, 255),
                            side, &close)) {
        bool painted = false;
        for (uint32_t i = 0; i < scene.op_count; ++i) {
            const wui_tk_scene_op *op = &scene.ops[i];
            const wui_tk_image_ref *img = wui_tk_scene_op_cpu_image(&scene, op);
            if (!img || img->pixels != close.pixels) continue;
            wui_tk_rect2i box = view->search_close_rect;
            assert(op->bounds_px.width == side && op->bounds_px.height == side);
            assert(abs(2 * (op->bounds_px.x - box.x) + side - box.width) <= 1);
            assert(abs(2 * (op->bounds_px.y - box.y) + side - box.height) <= 1);
            painted = true;
        }
        assert(painted);
    }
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
    p.pos.x = x + lroundf(7 * advance) - 1;
    ev = wui_tk_ui_event_pointer(p, ev.time_ms + 1);
    assert(wui_tk_surface_dispatch(surface, &ev));
    p.kind = WUI_TK_POINTER_RELEASE;
    p.pos.x = x + lroundf(8 * advance) - 1;
    ev = wui_tk_ui_event_pointer(p, ev.time_ms + 1);
    assert(wui_tk_surface_dispatch(surface, &ev));
    char *selection = wsap_term_copy_selection(view->term);
    assert(selection && !strcmp(selection, "bc"));
    free(selection);
    wsap_term_clear_selection(view->term);
}

static void check_scroll(wsap_terminal_view *view, wui_tk_surface *surface)
{
    struct wsap_term *term = view->term;
    for (int i = 0; i < term->rows + 10; i++) {
        assert(wsap_vtcore_feed(term->core, "line\r\n", 6, 0));
    }
    wui_tk_ui_event ev = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_SCROLL,
        .pos = { view->pad_x + 3, view->pad_y + 4 },
        .scroll_is_distance = true,
        .scroll_x = view->mono.advance * 2,
        .scroll_y = view->cell_h / 2.0f,
    }, 10000);
    assert(wui_tk_surface_dispatch(surface, &ev));
    assert(wsap_term_scroll_offset(term) == 0);
    assert(wui_tk_surface_dispatch(surface, &ev));
    assert(wsap_term_scroll_offset(term) == 1);
    ev.data.pointer.scroll_y = 0;
    assert(!wui_tk_surface_dispatch(surface, &ev));
    assert(wsap_term_scroll_offset(term) == 1);

    ev.data.pointer.scroll_is_distance = false;
    ev.data.pointer.notches = true;
    ev.data.pointer.scroll_x = 0;
    ev.data.pointer.scroll_y = 0.5f;
    assert(wui_tk_surface_dispatch(surface, &ev));
    assert(wsap_term_scroll_offset(term) == 2);
    assert(wui_tk_surface_dispatch(surface, &ev));
    assert(wsap_term_scroll_offset(term) == 4);
    wui_tk_ui_event line = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_SCROLL, .pos = ev.data.pointer.pos,
        .button = WUI_TK_POINTER_WHEEL_DOWN, .scroll_lines = -1,
    }, 10001);
    assert(wui_tk_surface_dispatch(surface, &line));
    assert(wsap_term_scroll_offset(term) == 3);
    line.data.pointer.mods = WUI_TK_UI_MOD_SHIFT;
    assert(!wui_tk_surface_dispatch(surface, &line));
    assert(wsap_term_scroll_offset(term) == 3);
    wsap_term_scroll_to_bottom(term);

    /* Dragging the terminal thumb upward reveals the oldest row. */
    wui_tk_scene scene = {0};
    wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    wui_tk_scene_destroy(&scene);
    wui_tk_rect2i thumb = view->scrollbar.thumb;
    assert(thumb.width > 0 && thumb.height > 0);
    wui_tk_ui_event drag = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_PRESS, .button = WUI_TK_POINTER_BUTTON_PRIMARY,
        .pos = { thumb.x + thumb.width / 2, thumb.y + thumb.height / 2 },
    }, 10002);
    assert(wui_tk_surface_dispatch(surface, &drag));
    assert(wui_tk_widget_is_captured(&view->widget));
    drag.data.pointer.kind = WUI_TK_POINTER_MOTION;
    drag.data.pointer.pos.y = 1;
    assert(wui_tk_surface_dispatch(surface, &drag));
    assert(wsap_term_scroll_offset(term) == wsap_vtcore_scrollback(term->core).total);
    drag.data.pointer.kind = WUI_TK_POINTER_RELEASE;
    drag.data.pointer.pos.y = view->widget.bounds.height;
    assert(wui_tk_surface_dispatch(surface, &drag));
    assert(!wui_tk_widget_is_captured(&view->widget));
    assert(wsap_term_scroll_offset(term) == 0);

    drag.data.pointer.kind = WUI_TK_POINTER_PRESS;
    drag.data.pointer.pos.y = thumb.y + thumb.height / 2;
    assert(wui_tk_surface_dispatch(surface, &drag));
    assert(wui_tk_widget_is_captured(&view->widget));
    wui_tk_vec2i viewport = wui_tk_surface_viewport(surface);
    wui_tk_surface_resize(surface, wui_tk_vec2i_make(viewport.x, 12));
    assert(!wui_tk_widget_is_captured(&view->widget) && !view->scrollbar.track.width);
    wui_tk_surface_resize(surface, viewport);

    int shell = test_terminal_capture(&term->pty);
    const char tracking[] = "\033[?1000h\033[?1016h";
    assert(wsap_vtcore_feed(term->core, tracking, sizeof(tracking) - 1, 0));
    assert(wui_tk_surface_dispatch(surface, &ev));
    assert(wui_tk_surface_dispatch(surface, &ev));
    ev.data.pointer.notches = false;
    ev.data.pointer.scroll_is_distance = true;
    ev.data.pointer.scroll_x = view->mono.advance / 2;
    ev.data.pointer.scroll_y = -view->cell_h / 2.0f;
    assert(wui_tk_surface_dispatch(surface, &ev));
    ev.data.pointer.pos.x++;
    assert(wui_tk_surface_dispatch(surface, &ev));
    assert(wsap_term_scroll_offset(term) == 0);
    const char reports[] = "\033[<64;4;5M\033[<67;5;5M\033[<65;5;5M";
    char buf[128];
    assert(test_terminal_read(shell, buf, sizeof(buf)) == (ssize_t)sizeof(reports) - 1);
    assert(!memcmp(buf, reports, sizeof(reports) - 1));
    close(shell);
    wsap_pty_destroy(&term->pty);
}

static void test_render_cache_spans_tick_and_search(wui_tk_font_session *fonts)
{
    struct wsap_vtcore_options opt = {
        .size = { 80, 20 },
        .scrollback = 5000,
    };
    struct wsap_term *term = calloc(1, sizeof(*term));
    assert(term != NULL);
    term->core = wsap_vtcore_new(&opt);
    term->snapshot = wsap_vtcore_snapshot_new();
    term->pty.master_fd = -1;
    term->pty.pid = -1;
    term->cols = 80;
    term->rows = 20;
    assert(term->core && term->snapshot);

    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);

    wsap_terminal_view view;
    wsap_terminal_view_init(&view, term, NULL, fonts, 14);
    assert(wui_tk_surface_set_root(&surface, &view.widget));

    wui_tk_font_begin_frame(fonts, 1.0f);
    wui_tk_surface_set_scale(&surface, (wui_tk_css_scale_ctx){ .dpi_scale = 1.0f });
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(900, 420));
    wui_tk_surface_prepare(&surface);

    /* Ensure grid dimensions match layout. */
    int cols = term->cols;
    int rows = term->rows;
    assert(cols >= 80 && rows >= 10);

    /* 1. Merged background spans: an 80-col solid-bg run must emit 1 bg rect, not 80! */
    const char clear_seq[] = "\033[2J\033[3J\033[H\033[6 q"; /* steady bar cursor */
    assert(wsap_vtcore_feed(term->core, clear_seq, sizeof(clear_seq) - 1, WSAP_VTCORE_FEED_ONLCR));
    char solid_line[512];
    int pos = snprintf(solid_line, sizeof(solid_line), "\033[2;1H\033[48;2;12;34;56m");
    for (int i = 0; i < 80; i++)
        solid_line[pos++] = (char)('a' + (i % 26));
    pos += snprintf(solid_line + pos, sizeof(solid_line) - (size_t)pos, "\033[0m");
    /* Row 3: two distinct 40-col bg runs -> must emit 2 bg rects. */
    pos += snprintf(solid_line + pos, sizeof(solid_line) - (size_t)pos, "\033[3;1H\033[48;2;77;88;99m");
    for (int i = 0; i < 40; i++)
        solid_line[pos++] = 'X';
    pos += snprintf(solid_line + pos, sizeof(solid_line) - (size_t)pos, "\033[48;2;99;88;77m");
    for (int i = 0; i < 40; i++)
        solid_line[pos++] = 'Y';
    pos += snprintf(solid_line + pos, sizeof(solid_line) - (size_t)pos, "\033[0m");
    /* Row 4: wide CJK chars with solid bg + single/double/curly underline + strike -> 1 merged bg rect! */
    pos += snprintf(solid_line + pos, sizeof(solid_line) - (size_t)pos,
                    "\033[4;1H\033[48;2;22;44;66m\033[4;9m\xe4\xb8\xad\xe6\x96\x87\xe6\x97\xa5\xe6\x9c\xac\033[4:3mAB\033[4:2mCD\033[0m");
    assert(wsap_vtcore_feed(term->core, solid_line, (size_t)pos, WSAP_VTCORE_FEED_ONLCR));
    term->snapshot_dirty = true;
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);

    wui_tk_scene scene = { 0 };
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    wui_tk_color bg_solid = wui_tk_rgb(12, 34, 56);
    wui_tk_color bg_left = wui_tk_rgb(77, 88, 99);
    wui_tk_color bg_right = wui_tk_rgb(99, 88, 77);
    wui_tk_color bg_cjk = wui_tk_rgb(22, 44, 66);
    int solid_rects = 0, left_rects = 0, right_rects = 0, cjk_rects = 0;
    int expected_row1_y = view.pad_y + 1 * view.cell_h;
    int expected_row2_y = view.pad_y + 2 * view.cell_h;
    int expected_row3_y = view.pad_y + 3 * view.cell_h;
    for (uint32_t i = 0; i < scene.op_count; i++) {
        const wui_tk_scene_op *op = &scene.ops[i];
        if (op->kind != WUI_TK_OP_RECT)
            continue;
        if (op->bounds_px.y == expected_row1_y && wui_tk_color_eq(op->color0, bg_solid)) {
            solid_rects++;
            assert(op->bounds_px.height == view.cell_h);
            /* The scene fallback positions columns using fractional font advances. */
            assert(op->bounds_px.width == (int)(80 * view.mono.advance + 0.5f));
        }
        if (op->bounds_px.y == expected_row2_y && wui_tk_color_eq(op->color0, bg_left))
            left_rects++;
        if (op->bounds_px.y == expected_row2_y && wui_tk_color_eq(op->color0, bg_right))
            right_rects++;
        if (op->bounds_px.y == expected_row3_y && wui_tk_color_eq(op->color0, bg_cjk))
            cjk_rects++;
    }
    assert(solid_rects == 1);
    assert(left_rects == 1);
    assert(right_rects == 1);
    assert(cjk_rects == 1);
    wui_tk_scene_destroy(&scene);

    /* 2. Per-row cache hits on identical repaint, and single-row miss on 1-row edit. */
    uint64_t hits_before = view.render_cache_hits;
    uint64_t misses_before = view.render_cache_misses;
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    memset(&scene, 0, sizeof(scene));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(view.render_cache_misses == misses_before);
    assert(view.render_cache_hits >= hits_before + (uint64_t)rows);
    wui_tk_scene_destroy(&scene);

    /* Move cursor from row 2 to row 4 (1-based row 5) and write -> vtcore bumps old & new
     * cursor row versions (2 misses), all other rows hit cache. */
    const char edit_row[] = "\033[5;1HSINGLE_ROW_UPDATE";
    assert(wsap_vtcore_feed(term->core, edit_row, sizeof(edit_row) - 1, 0));
    term->snapshot_dirty = true;
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    hits_before = view.render_cache_hits;
    misses_before = view.render_cache_misses;
    memset(&scene, 0, sizeof(scene));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(view.render_cache_misses == misses_before + 2u);
    assert(view.render_cache_hits >= hits_before + (uint64_t)(rows - 2));
    wui_tk_scene_destroy(&scene);

    /* Append on the SAME cursor row -> strictly 1 miss and (rows - 1) cache hits! */
    const char same_row[] = "_MORE";
    assert(wsap_vtcore_feed(term->core, same_row, sizeof(same_row) - 1, 0));
    term->snapshot_dirty = true;
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    hits_before = view.render_cache_hits;
    misses_before = view.render_cache_misses;
    memset(&scene, 0, sizeof(scene));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(view.render_cache_misses == misses_before + 1u);
    assert(view.render_cache_hits >= hits_before + (uint64_t)(rows - 1));
    wui_tk_scene_destroy(&scene);

    /* Selecting 1 row invalidates ONLY that row in the cache, and clearing invalidates ONLY that row. */
    wsap_term_set_selection(term, 2, 1, 10, 1);
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    hits_before = view.render_cache_hits;
    misses_before = view.render_cache_misses;
    memset(&scene, 0, sizeof(scene));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(view.render_cache_misses == misses_before + 1u);
    assert(view.render_cache_hits >= hits_before + (uint64_t)(rows - 1));
    wui_tk_scene_destroy(&scene);
    wsap_term_clear_selection(term);
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    hits_before = view.render_cache_hits;
    misses_before = view.render_cache_misses;
    memset(&scene, 0, sizeof(scene));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(view.render_cache_misses == misses_before + 1u);
    assert(view.render_cache_hits >= hits_before + (uint64_t)(rows - 1));
    wui_tk_scene_destroy(&scene);

    /* Palette LUT update: switching theme updates palette_version and re-renders cleanly. */
    wsap_terminal_view_set_theme(&view, wsap_theme_at(1));
    misses_before = view.render_cache_misses;
    memset(&scene, 0, sizeof(scene));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(view.render_cache_misses == misses_before + (uint64_t)rows);
    wui_tk_scene_destroy(&scene);
    wsap_terminal_view_set_theme(&view, wsap_theme_at(0));
    memset(&scene, 0, sizeof(scene));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    wui_tk_scene_destroy(&scene);

    /* 3. Scroll rotation: both output scrolling up and viewport scrolling up into history. */
    char fill_buf[64];
    for (int i = 0; i < 60; i++) {
        int n = snprintf(fill_buf, sizeof(fill_buf), "SCROLL_LINE_%03d\n", i);
        assert(wsap_vtcore_feed(term->core, fill_buf, (size_t)n, WSAP_VTCORE_FEED_ONLCR));
    }
    term->snapshot_dirty = true;
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    memset(&scene, 0, sizeof(scene));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    wui_tk_scene_destroy(&scene);

    /* Append 2 new lines (content scrolls UP by 2 rows) -> rotation + mostly cache hits! */
    const char two_lines[] = "SCROLL_LINE_060\nSCROLL_LINE_061\n";
    assert(wsap_vtcore_feed(term->core, two_lines, sizeof(two_lines) - 1, WSAP_VTCORE_FEED_ONLCR));
    term->snapshot_dirty = true;
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    uint64_t rot_before = view.render_cache_rotations;
    hits_before = view.render_cache_hits;
    misses_before = view.render_cache_misses;
    memset(&scene, 0, sizeof(scene));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(view.render_cache_rotations == rot_before + 1u);
    assert(view.render_cache_hits >= hits_before + (uint64_t)(rows - 3));
    assert(view.render_cache_misses <= misses_before + 3u);
    wui_tk_scene_destroy(&scene);

    /* The PTY can advance the snapshot twice before the next paint. */
    const char *bursts[] = { "SCROLL_LINE_062\n", "SCROLL_LINE_063\n" };
    for (int i = 0; i < 2; i++) {
        assert(wsap_vtcore_feed(term->core, bursts[i], strlen(bursts[i]), WSAP_VTCORE_FEED_ONLCR));
        term->snapshot_dirty = true;
        assert(wsap_term_pump(term));
    }
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    misses_before = view.render_cache_misses;
    memset(&scene, 0, sizeof(scene));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(view.render_cache_misses == misses_before + 3u);
    bool retained = false, appended = false;
    for (uint32_t i = 0; i < scene.op_count; i++) {
        const wui_tk_scene_op *op = &scene.ops[i];
        if (op->kind != WUI_TK_OP_TEXT_RUN) continue;
        wui_tk_str text = wui_tk_scene_op_text(&scene, op);
        if (text.len != strlen("SCROLL_LINE_061")) continue;
        if (!memcmp(text.data, "SCROLL_LINE_061", text.len))
            retained = op->bounds_px.y == view.pad_y + (rows - 4) * view.cell_h;
        if (!memcmp(text.data, "SCROLL_LINE_063", text.len))
            appended = op->bounds_px.y == view.pad_y + (rows - 2) * view.cell_h;
    }
    assert(retained && appended);
    wui_tk_scene_destroy(&scene);

    /* Scroll viewport UP into scrollback by 3 rows -> downward content shift rotation! */
    wsap_term_scroll_lines(term, 3);
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    rot_before = view.render_cache_rotations;
    hits_before = view.render_cache_hits;
    misses_before = view.render_cache_misses;
    memset(&scene, 0, sizeof(scene));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(view.render_cache_rotations == rot_before + 1u);
    assert(view.render_cache_hits >= hits_before + (uint64_t)(rows - 3));
    assert(view.render_cache_misses == misses_before + 3u);
    wui_tk_scene_destroy(&scene);

    /* Return to live bottom. */
    wsap_term_scroll_to_bottom(term);
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    memset(&scene, 0, sizeof(scene));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    wui_tk_scene_destroy(&scene);

    /* Reversing a scroll between paints leaves every cached row in place. */
    wsap_term_scroll_lines(term, 3);
    assert(wsap_term_pump(term));
    wsap_term_scroll_to_bottom(term);
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    misses_before = view.render_cache_misses;
    rot_before = view.render_cache_rotations;
    memset(&scene, 0, sizeof(scene));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(view.render_cache_rotations == rot_before);
    assert(view.render_cache_misses == misses_before);
    wui_tk_scene_destroy(&scene);

    /* 4. term_tick() unnecessary blink invalidation checks. */
    /* Steady cursor (\033[6 q is active) -> tick returns 0 and does NOT schedule a frame! */
    view.search_anim_active = false;
    view.search_open = false;
    view.search_closing = false;
    (void)wui_tk_surface_take_frame_request(&surface);
    assert(!wui_tk_surface_frame_pending(&surface));
    assert(!wui_tk_surface_tick(&surface, 1000));
    assert(wui_tk_surface_next_deadline(&surface) == 0u);
    assert(!wui_tk_surface_frame_pending(&surface));
    assert(!wui_tk_surface_tick(&surface, 5000));
    assert(wui_tk_surface_next_deadline(&surface) == 0u);
    assert(!wui_tk_surface_frame_pending(&surface));

    /* Switch to blinking cursor (\033[1 q) -> tick returns 530ms deadline and toggles! */
    const char blink_on[] = "\033[1 q";
    assert(wsap_vtcore_feed(term->core, blink_on, sizeof(blink_on) - 1, 0));
    term->snapshot_dirty = true;
    (void)wsap_term_snapshot(term);
    (void)wui_tk_surface_take_frame_request(&surface);
    wui_tk_surface_focus(&surface, NULL);
    assert(!wui_tk_surface_tick(&surface, 9500u));
    assert(wui_tk_surface_next_deadline(&surface) == 0u);
    wui_tk_widget_focus(&view.widget);
    (void)wui_tk_surface_take_frame_request(&surface);
    assert(!wui_tk_surface_tick(&surface, 10000));
    assert(wui_tk_surface_next_deadline(&surface) == 10530u);
    assert(!view.caret.off);
    assert(!wui_tk_surface_frame_pending(&surface));
    assert(!wui_tk_surface_tick(&surface, 10530));
    assert(view.caret.off);
    assert(wui_tk_surface_next_deadline(&surface) == 11060u);
    assert(wui_tk_surface_frame_pending(&surface));
    (void)wui_tk_surface_take_frame_request(&surface);
    wui_tk_ui_event shift = wui_tk_ui_event_key((wui_tk_key_event){
        .key = WUI_TK_UI_KEY_NONE, .mods = WUI_TK_UI_MOD_SHIFT, .pressed = true,
    }, 10550u);
    (void)wui_tk_widget_event(&view.widget, &shift);
    assert(!view.caret.off && wui_tk_surface_take_frame_request(&surface));
    wui_tk_ui_event activation = wui_tk_ui_event_window_focus(false, 10600u);
    (void)wui_tk_surface_dispatch(&surface, &activation);
    wui_tk_surface_tick(&surface, 11100u);
    assert(wui_tk_surface_next_deadline(&surface) == 0u);
    assert(wui_tk_widget_has_focus(&view.widget));
    activation = wui_tk_ui_event_window_focus(true, 11200u);
    (void)wui_tk_surface_dispatch(&surface, &activation);
    wui_tk_surface_tick(&surface, 11200u);
    assert(wui_tk_surface_next_deadline(&surface) == 11730u);
    assert(!view.caret.off);
    (void)wui_tk_surface_take_frame_request(&surface);
    memset(&scene, 0, sizeof(scene));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    wui_tk_scene_destroy(&scene);
    (void)wui_tk_surface_take_frame_request(&surface);

    /* Hidden cursor (\033[?25l) -> tick returns 0 without invalidating. */
    const char hide_cur[] = "\033[?25l";
    assert(wsap_vtcore_feed(term->core, hide_cur, sizeof(hide_cur) - 1, 0));
    term->snapshot_dirty = true;
    (void)wsap_term_snapshot(term);
    assert(!wui_tk_surface_tick(&surface, 12000));
    assert(wui_tk_surface_next_deadline(&surface) == 0u);
    assert(!wui_tk_surface_frame_pending(&surface));

    /* Show blinking cursor again, then scroll into history -> tick returns 0! */
    const char show_cur[] = "\033[?25h";
    assert(wsap_vtcore_feed(term->core, show_cur, sizeof(show_cur) - 1, 0));
    wsap_term_scroll_lines(term, 5);
    (void)wsap_term_snapshot(term);
    (void)wui_tk_surface_take_frame_request(&surface);
    assert(!wui_tk_surface_tick(&surface, 13000));
    assert(wui_tk_surface_next_deadline(&surface) == 0u);
    assert(!wui_tk_surface_frame_pending(&surface));

    /* Scroll back to bottom, enter vi mode -> tick returns 0! */
    wsap_term_scroll_to_bottom(term);
    wsap_term_toggle_vi_mode(term);
    (void)wsap_term_snapshot(term);
    (void)wui_tk_surface_take_frame_request(&surface);
    assert(!wui_tk_surface_tick(&surface, 14000));
    assert(wui_tk_surface_next_deadline(&surface) == 0u);
    assert(!wui_tk_surface_frame_pending(&surface));
    wsap_term_toggle_vi_mode(term);

    /* Exited terminal -> tick returns 0! */
    term->exited = true;
    (void)wui_tk_surface_take_frame_request(&surface);
    assert(!wui_tk_surface_tick(&surface, 15000));
    assert(wui_tk_surface_next_deadline(&surface) == 0u);
    assert(!wui_tk_surface_frame_pending(&surface));
    term->exited = false;

    /* 5. Binary-searched search match highlights (4,096 matches + multi-row soft-wrap straddling viewport). */
    wsap_term_scroll_to_bottom(term);
    view.search_matches = malloc(4096u * sizeof(*view.search_matches));
    assert(view.search_matches != NULL);
    view.search_match_cap = 4096u;
    view.search_match_count = 4096u;
    /* Populate 4096 matches in descending hist_row order:
     * indices 0..4093 at hist_rows 4500..407 (offscreen when scroll_offset == 0),
     * index 4094 is a multi-row soft-wrapped match spanning hist_row = rows + 2 down to rows - 2
     * (straddling the top of the viewport!),
     * index 4095 is a single-row match at hist_row = 2 (inside live viewport). */
    for (size_t i = 0; i < 4094u; i++) {
        int hr = 4500 - (int)i;
        view.search_matches[i] = (struct wsap_term_match){
            .hist_row = hr, .start_col = 2, .end_col = 8, .end_hist_row = hr,
        };
    }
    view.search_matches[4094] = (struct wsap_term_match){
        .hist_row = rows + 2, .start_col = 5, .end_col = 6, .end_hist_row = rows - 2,
    };
    view.search_matches[4095] = (struct wsap_term_match){
        .hist_row = 2, .start_col = 1, .end_col = 5, .end_hist_row = 2,
    };
    view.search_current = 4095u;
    view.search_open = false;

    const wsap_theme *th = view.theme ? view.theme : wsap_theme_at(0);
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    memset(&scene, 0, sizeof(scene));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    int match_rects = 0;
    int active_rects = 0;
    for (uint32_t i = 0; i < scene.op_count; i++) {
        const wui_tk_scene_op *op = &scene.ops[i];
        if (op->kind != WUI_TK_OP_RECT)
            continue;
        if (wui_tk_color_eq(op->color0, th->find_match))
            match_rects++;
        else if (wui_tk_color_eq(op->color0, th->find_active))
            active_rects++;
    }
    /* Match 4094 spans rows+2 down to rows-2 -> only hist_rows (rows-1) and (rows-2) are visible (2 rects!).
     * Match 4095 at hist_row=2 is active -> 1 active rect! All 4094 older matches skipped! */
    assert(match_rects == 2);
    assert(active_rects == 1);
    wui_tk_scene_destroy(&scene);

    /* 6. Microbenchmark: 100 repaints with cache hit vs 1-line scroll. */
    double t0 = now_sec();
    for (int it = 0; it < 100; it++) {
        wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
        memset(&scene, 0, sizeof(scene));
        assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
        wui_tk_scene_destroy(&scene);
    }
    double hit_ms = (now_sec() - t0) * 1000.0;

    double t1 = now_sec();
    for (int it = 0; it < 100; it++) {
        const char line[] = "BENCH_SCROLL_OUTPUT_LINE_WITH_CONTENT_0123456789\n";
        assert(wsap_vtcore_feed(term->core, line, sizeof(line) - 1, WSAP_VTCORE_FEED_ONLCR));
        term->snapshot_dirty = true;
        wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
        memset(&scene, 0, sizeof(scene));
        assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
        wui_tk_scene_destroy(&scene);
    }
    double scroll_ms = (now_sec() - t1) * 1000.0;
    printf("terminal_view bench: 100x_cached_paint=%.3f ms (%.3f ms/frame), 100x_scroll_paint=%.3f ms (%.3f ms/frame), hits=%llu, misses=%llu, rotations=%llu\n",
           hit_ms, hit_ms / 100.0, scroll_ms, scroll_ms / 100.0,
           (unsigned long long)view.render_cache_hits,
           (unsigned long long)view.render_cache_misses,
           (unsigned long long)view.render_cache_rotations);

    wui_tk_surface_destroy(&surface);
    wsap_terminal_view_destroy(&view);
    wsap_term_destroy(term);
}

static uint32_t sample_px(const uint32_t *px, int stride, int x, int y)
{
    return px[(size_t)y * (size_t)stride + (size_t)x];
}

static bool rect_has_color(const uint32_t *px, int stride, int w, int h,
                           wui_tk_rect2i r, uint32_t target)
{
    int x0 = r.x < 0 ? 0 : r.x;
    int y0 = r.y < 0 ? 0 : r.y;
    int x1 = r.x + r.width > w ? w : r.x + r.width;
    int y1 = r.y + r.height > h ? h : r.y + r.height;
    for (int y = y0; y < y1; y++) {
        for (int x = x0; x < x1; x++) {
            if (sample_px(px, stride, x, y) == target) {
                return true;
            }
        }
    }
    return false;
}

static struct wsap_term *make_test_term(int cols, int rows)
{
    struct wsap_vtcore_options opt = {
        .size = { cols, rows },
        .scrollback = 500,
    };
    struct wsap_term *term = calloc(1u, sizeof(*term));
    assert(term != NULL);
    term->core = wsap_vtcore_new(&opt);
    term->snapshot = wsap_vtcore_snapshot_new();
    term->pty.master_fd = -1;
    term->pty.pid = -1;
    term->cols = cols;
    term->rows = rows;
    assert(term->core && term->snapshot);
    return term;
}

static void test_search_refresh(wui_tk_font_session *fonts)
{
    wui_tk_font_begin_frame(fonts, 1);
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);
    struct wsap_term *term = make_test_term(80, 20);
    wsap_terminal_view view;
    wsap_terminal_view_init(&view, term, NULL, fonts, 14);
    assert(wui_tk_surface_set_root(&surface, &view.widget));
    wui_tk_widget_focus(&view.widget);
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(640, 420));
    wui_tk_surface_prepare(&surface);
    assert(wsap_vtcore_feed(term->core, "needle\r\n", 8, 0));
    term->snapshot_dirty = true;
    wsap_terminal_view_set_search_open(&view, true);
    wsap_terminal_view_paste(&view, "needle", 6);
    wui_tk_scene scene = {0};
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(view.search_match_count == 1 && view.search_matches[0].hist_row == term->rows - 1);

    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(500, 150));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    struct wsap_term_match fresh;
    bool truncated = false;
    assert(wsap_term_search_scrollback(term, "needle", false, &fresh, 1, &truncated) == 1);
    assert(view.search_matches[0].hist_row == fresh.hist_row);
    assert(wsap_vtcore_feed(term->core, "needle\r\n", 8, 0));
    term->snapshot_dirty = true;
    wsap_terminal_view_search_step(&view, 1);
    assert(view.search_match_count == 2 && view.search_current == 1);
    wsap_term_clear(term);
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(!view.search_match_count && !view.search_current);
    assert(wsap_vtcore_feed(term->core, "needle\r\n", 8, 0));
    term->snapshot_dirty = true;
    wui_tk_widget_invalidate_flags(&view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(view.search_match_count == 1 && !view.search_current);
    wsap_terminal_view_set_search_open(&view, false);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(!view.search_match_count);
    wui_tk_scene_destroy(&scene);
    wui_tk_surface_destroy(&surface);
    wsap_terminal_view_destroy(&view);
    wsap_term_destroy(term);
}

static void test_grid_fallback(wui_tk_font_session *fonts)
{
    wui_tk_font_begin_frame(fonts, 1);
    wui_tk_widget *root = wui_tk_column_new(NULL);
    assert(root);
    wsap_terminal_view views[WSAP_TERM_MAX_GRID_SLOTS + 1];
    for (size_t i = 0; i <= WSAP_TERM_MAX_GRID_SLOTS; i++) {
        wsap_terminal_view_init(&views[i], make_test_term(30, 8), NULL, fonts, 16);
        views[i].widget.bounds = (wui_tk_rect2i){0, 0, 320, 180};
        if (i < WSAP_TERM_MAX_GRID_SLOTS) assert(wui_tk_widget_add_child(root, &views[i].widget));
    }
    wsap_terminal_view *last = &views[WSAP_TERM_MAX_GRID_SLOTS];
    wsap_term_grid_batch batch;
    wsap_terminal_view_collect_grids(root, &batch);
    assert(batch.count == WSAP_TERM_MAX_GRID_SLOTS);
    wsap_terminal_view_collect_grids(&last->widget, &batch);
    assert(batch.count == 1 && last->grid_enabled);
    assert(wui_tk_widget_add_child(root, &last->widget));
    wsap_terminal_view_collect_grids(root, &batch);
    assert(batch.count == WSAP_TERM_MAX_GRID_SLOTS);
    assert(!last->grid_enabled && !last->grid_metrics_valid && last->grid_slot == WSAP_TERM_GRID_SLOT_NONE);
    assert(last->term->cell_w == last->cell_w && last->term->cell_h == last->cell_h);
    wui_tk_widget_set_hidden(&views[0].widget, true);
    wsap_terminal_view_collect_grids(root, &batch);
    assert(last->grid_enabled && last->grid_slot == 0);
    assert(last->term->cell_w == last->cell_w && last->term->cell_h == last->cell_h);
    for (size_t i = 0; i <= WSAP_TERM_MAX_GRID_SLOTS; i++) {
        wui_tk_widget_remove_child(root, &views[i].widget);
        wsap_terminal_view_destroy(&views[i]);
        wsap_term_destroy(views[i].term);
    }
    wui_tk_widget_destroy(root);
}

static void restore_terminal_pixels(void *ud, const wui_tk_damage *overwrite)
{
    /* A terminal can scroll from any previous row, including damaged rows. */
    bool *restored = ud;
    assert(!overwrite && !*restored);
    *restored = true;
}

static void render_grid_cpu_scene(wui_tk_renderer *rend, wui_tk_surface *surface,
                                  wui_tk_widget *root, wsap_term_grid_batch *batch,
                                  wui_tk_framebuffer_history *hist,
                                  uint32_t *px, int w, int h, bool repaint,
                                  wui_tk_scene *out_scene)
{
    wui_tk_surface_prepare(surface);
    wsap_terminal_view_collect_grids(root, batch);
    wui_tk_scene scene = {0};
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    wsap_terminal_view_collect_grids(root, batch);
    bool restored = false;
    wui_tk_framebuffer fb = {
        .pixels = px,
        .history = hist,
        .size = { w, h },
        .fresh = repaint,
        .restore_pixels = repaint ? NULL : restore_terminal_pixels,
        .acquire_pixels_ud = &restored,
    };
    wui_tk_grid_frame gf = {
        .grid = NULL,
        .grid_slots = batch->count ? batch->views : NULL,
        .grid_slot_count = batch->count,
        .ui = &scene,
        .ui_damage = NULL,
        .base = 0xFF111111u,
        .repaint = repaint,
        .cpu_only = true,
    };
    (void)wui_tk_renderer_draw_grid(rend, &fb, &gf);
    assert(restored == !repaint);
    if (out_scene) {
        *out_scene = scene;
    } else {
        wui_tk_scene_destroy(&scene);
    }
}

static void test_grid_slot_mode(wui_tk_font_session *fonts)
{
    const int W = 960, H = 480;
    wui_tk_renderer *rend = wui_tk_renderer_create(&(wui_tk_renderer_desc){
        .fonts = fonts,
        .disable_gpu = true,
    });
    assert(rend != NULL);
    uint32_t *px = calloc((size_t)W * (size_t)H, sizeof(uint32_t));
    uint32_t *px_ref = calloc((size_t)W * (size_t)H, sizeof(uint32_t));
    assert(px && px_ref);
    wui_tk_framebuffer_history hist = {0};

    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);

    wui_tk_css_sheet sheet = {0};
    assert(wsap_theme_build_css(wsap_theme_at(0), NULL, 13, &sheet));
    wui_tk_surface_set_sheet(&surface, &sheet);

    wui_tk_widget *root = wui_tk_row_new(NULL);
    assert(root != NULL);
    wui_tk_widget_set_class(root, "ide-pane-row");
    wui_tk_widget *left = wui_tk_column_new(root);
    wui_tk_widget *right = wui_tk_column_new(root);
    assert(left && right);
    wui_tk_widget_set_class(left, "ide-pane");
    wui_tk_widget_set_class(right, "ide-pane-content");

    struct wsap_term *term0 = make_test_term(80, 20);
    struct wsap_term *term1 = make_test_term(40, 20);
    wsap_terminal_view tv0, tv1;
    wsap_terminal_view_init(&tv0, term0, wsap_theme_at(0), fonts, 14);
    wsap_terminal_view_init(&tv1, term1, wsap_theme_at(0), fonts, 14);
    assert(tv0.grid_slot == WSAP_TERM_GRID_SLOT_NONE);
    assert(tv1.grid_slot == WSAP_TERM_GRID_SLOT_NONE);
    assert(wui_tk_widget_add_child(left, &tv0.widget));
    assert(wui_tk_widget_add_child(right, &tv1.widget));
    assert(wui_tk_surface_set_root(&surface, root));

    /* Verify slot assignment and stability when hiding/showing split pane. */
    wui_tk_font_begin_frame(fonts, 1.0f);
    wui_tk_surface_set_scale(&surface, (wui_tk_css_scale_ctx){ .dpi_scale = 1.0f });
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(W, H));
    wui_tk_surface_prepare(&surface);
    wsap_term_grid_batch batch = {0};
    wsap_terminal_view_collect_grids(root, &batch);
    assert(batch.count == 2u);
    assert(tv0.grid_enabled && tv1.grid_enabled);
    assert(tv0.grid_slot == 0u && tv1.grid_slot == 1u);
    wsap_terminal_view_set_active(&tv0, false);
    assert(tv0.has_split_state && !tv0.is_active_pane);
    wsap_terminal_view_clear_split(&tv0);
    assert(!tv0.has_split_state && tv0.is_active_pane);

    wui_tk_widget_set_hidden(right, true);
    wui_tk_surface_prepare(&surface);
    wsap_terminal_view_collect_grids(root, &batch);
    assert(batch.count == 1u);
    assert(tv0.grid_slot == 0u);

    /* Emit grid-slot op with colored cells, wide CJK, underline/strike, and overlays. */
    const char sample[] =
        "\033[2J\033[H\033[38;2;255;64;64;48;2;24;64;120mCOLOR_BG\033[0m "
        "\033[1mBOLD\033[0m \033[3mITAL\033[0m \033[4:3;58:2::80;255;80mCURLY\033[0m "
        "\033[4:2mDBL\033[0m \033[9mSTRK\033[0m \xe4\xb8\xad\xe6\x96\x87\r\n"
        "PLAIN_LINE_FOR_SCROLL_TEST\r\n";
    assert(wsap_vtcore_feed(term0->core, sample, sizeof(sample) - 1u, 0));
    term0->snapshot_dirty = true;
    wsap_term_set_selection(term0, 0, 1, 5, 1);
    wsap_terminal_view_set_active(&tv0, true);
    tv0.hover_link_valid = true;
    tv0.hover_link.start = term0->cols + 6;
    tv0.hover_link.end = term0->cols + 15;
    wui_tk_widget_focus(&tv0.widget);
    wui_tk_widget_invalidate_flags(&tv0.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);

    wui_tk_scene scene = {0};
    render_grid_cpu_scene(rend, &surface, root, &batch, &hist, px, W, H, true, &scene);
    bool saw_slot = false, saw_text_run = false;
    for (uint32_t i = 0; i < scene.op_count; i++) {
        const wui_tk_scene_op *op = &scene.ops[i];
        if (op->kind == WUI_TK_OP_GRID_SLOT && op->data_offset == 0u) {
            saw_slot = true;
        }
        if (op->kind == WUI_TK_OP_TEXT_RUN) {
            wui_tk_str s = wui_tk_scene_op_text(&scene, op);
            if (s.len == 8 && !memcmp(s.data, "COLOR_BG", 8)) {
                saw_text_run = true;
            }
        }
    }
    assert(saw_slot && !saw_text_run);
    wui_tk_scene_destroy(&scene);

    /* Confirm colored background, glyph foreground, and top active hairline rendered. */
    wui_tk_rect2i row0 = { tv0.pad_x, tv0.pad_y, 8 * tv0.cell_w, tv0.cell_h };
    assert(rect_has_color(px, W, W, H, row0, 0xFF184078u));
    assert(rect_has_color(px, W, W, H, row0, 0xFFFF4040u));
    const wsap_theme *th = wsap_theme_at(0);
    assert(sample_px(px, W, W / 2, 0) != wui_tk_color_to_argb32(th->panel));

    /* Verify incremental 1-line scroll matches a full repaint frame pixel-for-pixel. */
    const char next_ln[] = "INCREMENTAL_SCROLL_CHECK_LINE_42\r\n";
    assert(wsap_vtcore_feed(term0->core, next_ln, sizeof(next_ln) - 1u, 0));
    term0->snapshot_dirty = true;
    render_grid_cpu_scene(rend, &surface, root, &batch, &hist, px, W, H, false, NULL);
    render_grid_cpu_scene(rend, &surface, root, &batch, &hist, px_ref, W, H, true, NULL);
    assert(memcmp(px, px_ref, (size_t)W * (size_t)H * sizeof(uint32_t)) == 0);

    /* Verify HiDPI scale change updates grid_font.scale_120 and integer cell metrics. */
    const float scales[] = { 1.25f, 1.5f, 2.0f, 1.0f };
    for (size_t si = 0u; si < sizeof(scales) / sizeof(scales[0]); si++) {
        float sc = scales[si];
        wui_tk_font_begin_frame(fonts, sc);
        wui_tk_surface_set_scale(&surface, (wui_tk_css_scale_ctx){ .dpi_scale = sc });
        wui_tk_surface_prepare(&surface);
        wsap_terminal_view_collect_grids(root, &batch);
        assert(tv0.grid_font.scale_120 == (uint32_t)lroundf(sc * 120.0f));
        assert(tv0.cell_w > 0 && tv0.cell_h > 0);
        assert(tv0.mono.advance == (float)tv0.cell_w);
        assert(term0->cell_w == tv0.cell_w && term0->cell_h == tv0.cell_h);
    }

    /* Unhide second split pane and verify both render independently. */
    wui_tk_widget_set_hidden(right, false);
    const char split_msg[] = "\033[2J\033[H\033[48;2;20;100;40mSPLIT_RIGHT\033[0m";
    assert(wsap_vtcore_feed(term1->core, split_msg, sizeof(split_msg) - 1u, 0));
    term1->snapshot_dirty = true;
    wsap_terminal_view_set_active(&tv0, false);
    wsap_terminal_view_set_active(&tv1, true);
    render_grid_cpu_scene(rend, &surface, root, &batch, &hist, px, W, H, true, NULL);
    assert(batch.count == 2u);
    assert(tv0.grid_slot == 0u && tv1.grid_slot == 1u);
    wui_tk_rect2i right_row0 = {
        tv1.widget.bounds.x + tv1.pad_x,
        tv1.widget.bounds.y + tv1.pad_y,
        11 * tv1.cell_w,
        tv1.cell_h,
    };
    assert(rect_has_color(px, W, W, H, right_row0, 0xFF146428u));

    /* Verify overlays (search highlights, vi mode pill, exit badge, modal rect) draw above grid. */
    tv0.search_matches = calloc(1u, sizeof(*tv0.search_matches));
    assert(tv0.search_matches != NULL);
    tv0.search_match_cap = 1u;
    tv0.search_match_count = 1u;
    tv0.search_matches[0] = (struct wsap_term_match){
        .hist_row = term0->rows - 1, .start_col = 0, .end_col = 4, .end_hist_row = term0->rows - 1,
    };
    tv0.search_current = 0u;
    wsap_term_toggle_vi_mode(term0);
    term0->exited = true;
    term0->exit_status = 7;
    wui_tk_widget_invalidate_flags(&tv0.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    render_grid_cpu_scene(rend, &surface, root, &batch, &hist, px, W, H, true, &scene);
    assert(scene.op_count > 0u);
    wui_tk_scene_destroy(&scene);
    term0->exited = false;
    wsap_term_toggle_vi_mode(term0);

    /* Verify dynamic OSC 11 background requests a paint frame and updates both
     * grid and margin strips without re-invalidating on an unchanged frame. */
    wsap_terminal_view_set_active(&tv0, true);
    render_grid_cpu_scene(rend, &surface, root, &batch, &hist, px, W, H, false, NULL);
    (void)wui_tk_surface_take_frame_request(&surface);
    const char osc11[] = "\033]11;#224466\007";
    assert(wsap_vtcore_feed(term0->core, osc11, sizeof(osc11) - 1u, 0));
    term0->snapshot_dirty = true;
    wsap_terminal_view_collect_grids(root, &batch);
    assert(tv0.last_margin_bg == 0xFF224466u);
    assert(wui_tk_surface_take_frame_request(&surface));
    render_grid_cpu_scene(rend, &surface, root, &batch, &hist, px, W, H, false, NULL);
    assert(sample_px(px, W, 1, H - 1) == 0xFF224466u);
    assert(sample_px(px, W, tv0.pad_x / 2, H / 2) == 0xFF224466u);
    (void)wui_tk_surface_take_frame_request(&surface);
    wsap_terminal_view_collect_grids(root, &batch);
    assert(!wui_tk_surface_frame_pending(&surface));

    /* Live grid output can change history without invalidating the retained scene. */
    for (int i = 0; i < term0->rows + 10; i++) {
        assert(wsap_vtcore_feed(term0->core, "row\r\n", 5, 0));
    }
    term0->snapshot_dirty = true;
    wsap_terminal_view_collect_grids(root, &batch);
    assert(wui_tk_surface_take_frame_request(&surface));
    render_grid_cpu_scene(rend, &surface, root, &batch, &hist, px, W, H, false, NULL);
    assert(tv0.scrollbar.maximum > 0);
    (void)wui_tk_surface_take_frame_request(&surface);
    wsap_term_clear(term0);
    wsap_terminal_view_collect_grids(root, &batch);
    assert(wui_tk_surface_take_frame_request(&surface));
    render_grid_cpu_scene(rend, &surface, root, &batch, &hist, px, W, H, false, NULL);
    assert(!tv0.scrollbar.maximum);
    (void)wui_tk_surface_take_frame_request(&surface);

    /* Verify active output flood suppresses caret blink invalidations and
     * keeps the caret visible, then resumes normal 530 ms blinking once the
     * flood flag clears. */
    const char blink_cur[] = "\033[5 q";
    assert(wsap_vtcore_feed(term0->core, blink_cur, sizeof(blink_cur) - 1u, 0));
    term0->snapshot_dirty = true;
    wui_tk_widget_focus(&tv0.widget);
    wsap_caret_reset(&tv0.caret);
    (void)wsap_term_snapshot(term0);
    term0->sync_init = true;
    atomic_store_explicit(&term0->in_flood, false, memory_order_relaxed);
    uint64_t next_ms = tv0.widget.ops->tick(&tv0.widget, 1000u);
    assert(next_ms == 1530u && !tv0.caret.off);
    assert(tv0.widget.ops->tick(&tv0.widget, 1530u) == 2060u);
    assert(tv0.caret.off);
    (void)wui_tk_surface_take_frame_request(&surface);
    atomic_store_explicit(&term0->in_flood, true, memory_order_relaxed);
    assert(wsap_term_in_flood(term0));
    assert(tv0.widget.ops->tick(&tv0.widget, 2060u) == 0u);
    assert(!tv0.caret.off && tv0.caret.next_ms == 0u);
    assert(!wui_tk_surface_frame_pending(&surface));
    atomic_store_explicit(&term0->in_flood, false, memory_order_relaxed);
    assert(!wsap_term_in_flood(term0));
    next_ms = tv0.widget.ops->tick(&tv0.widget, 3000u);
    assert(next_ms == 3530u && !tv0.caret.off);
    assert(tv0.widget.ops->tick(&tv0.widget, 3530u) == 4060u);
    assert(tv0.caret.off);
    (void)wui_tk_surface_take_frame_request(&surface);
    term0->sync_init = false;

    /* Cover grid cell flags: grapheme cluster, overline, link, conceal, blink,
     * faint, underline color on wide chars, double-width/height lines,
     * reverse video, bar/underline cursor, and cursor shape queries. */
    const char rich_grid[] =
        "\033[2J\033[H"
        "\033[2;5;8;53mATTR\033[0m "
        "\033]8;;https://example.org\007LINK\033]8;;\007 "
        "e\xcc\x81 \xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x91\xa6 "
        "\033[4:3;58:2::200;100;50m\xe4\xb8\xad\xe6\x96\x87\033[0m\r\n"
        "\033#6DWL_TEXT\r\n"
        "\033#3DHL_TOP\r\n"
        "\033#4DHL_BOT\r\n"
        "\033[?5h\033[4 q";
    assert(wsap_vtcore_feed(term0->core, rich_grid, sizeof(rich_grid) - 1u, 0));
    term0->snapshot_dirty = true;
    render_grid_cpu_scene(rend, &surface, root, &batch, &hist, px, W, H, true, NULL);
    /* Exercise partial-column read_row starting at a wide tail cell. */
    wui_tk_grid_cell partial[4];
    for (int col = 1; col < 10; col++) {
        batch.views[0].ops->read_row(batch.views[0].source, fonts, 0, col, col + 2, partial);
    }
    const char bar_and_normal[] = "\033[?5l\033[6 q";
    assert(wsap_vtcore_feed(term0->core, bar_and_normal, sizeof(bar_and_normal) - 1u, 0));
    term0->snapshot_dirty = true;
    render_grid_cpu_scene(rend, &surface, root, &batch, &hist, px, W, H, true, NULL);

    /* Test cursor shapes and font family / out-of-range size clamping. */
    assert(tv0.widget.ops->cursor_px(&tv0.widget, (wui_tk_vec2i){ tv0.pad_x + 4, tv0.pad_y + 4 }) == WUI_TK_CURSOR_TEXT_INPUT);
    tv0.hover_link_valid = true;
    assert(tv0.widget.ops->cursor_px(&tv0.widget, (wui_tk_vec2i){ tv0.pad_x + 4, tv0.pad_y + 4 }) == WUI_TK_CURSOR_HAND);
    tv0.hover_link_valid = false;
    wsap_terminal_view_set_font(&tv0, "monospace", NAN);
    assert(tv0.font_size_px == WSAP_DEFAULT_TERMINAL_FONT_SIZE);
    wsap_terminal_view_set_font(&tv0, "monospace", 100.0f);
    assert(tv0.font_size_px == WSAP_DEFAULT_TERMINAL_FONT_SIZE);
    wsap_terminal_view_set_font(&tv0, "DejaVu Sans Mono", 14.0f);
    assert(tv0.font_size_px == 14.0f);

    wui_tk_surface_destroy(&surface);
    wui_tk_widget_remove_child(left, &tv0.widget);
    wui_tk_widget_remove_child(right, &tv1.widget);
    wui_tk_widget_destroy(root);
    wui_tk_css_sheet_destroy(&sheet);
    wsap_terminal_view_destroy(&tv0);
    wsap_terminal_view_destroy(&tv1);
    wsap_term_destroy(term0);
    wsap_term_destroy(term1);
    wui_tk_framebuffer_history_release(&hist);
    wui_tk_renderer_destroy(rend);
    free(px);
    free(px_ref);
}

int main(void)
{
    char reply[64];
    struct wsap_vtcore_options opt = {
        .scrollback = 100, .callbacks = { .ud = reply, .reply = capture_reply },
    };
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
    wsap_icon_cache *cache = wsap_icon_cache_create();
    assert(cache);
    view.icon_cache = cache;
    view.search_open = true;
    assert(wui_tk_surface_set_root(&surface, &view.widget));
    wui_tk_widget_focus(&view.widget);
    check_scale(&view, &surface, 2.0f, 14, reply);
    check_scale(&view, &surface, 1.25f, 14, reply);
    check_scale(&view, &surface, 1.0f, 14, reply);
    wsap_terminal_view_set_font_size(&view, 14.5f);
    check_scale(&view, &surface, 2.0f, 14.5f, reply);
    check_scale(&view, &surface, 1.0f, 14.5f, reply);
    wsap_terminal_view_set_font_size(&view, 16);
    check_scale(&view, &surface, 1.5f, 16, reply);
    check_scale(&view, &surface, 2.0f, 16, reply);
    check_scroll(&view, &surface);
    wui_tk_surface_destroy(&surface);
    wsap_terminal_view_destroy(&view);
    wsap_icon_cache_destroy(cache);
    wsap_vtcore_snapshot_free(term.snapshot);
    wsap_vtcore_free(term.core);
    free(term.write_buf);

    test_render_cache_spans_tick_and_search(fonts);
    test_search_refresh(fonts);
    test_grid_fallback(fonts);
    test_grid_slot_mode(fonts);
    wui_tk_font_done_session(fonts);
    puts("ui_terminal_scale_test: PASS");
    return 0;
}
