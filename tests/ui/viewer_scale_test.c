#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <wui_tk/dpi.h>
#include <wui_tk/font.h>
#include <wui_tk/scene.h>

#include "ui/dispatch.h"
#include "ui/viewer_widgets.h"
#include "../test_support.h"

#if defined(__APPLE__) || defined(WSAP_HAS_RSVG)
static void check_svg_preview(wui_tk_surface *surface, wui_tk_font_session *fonts)
{
    char dir[PATH_MAX], path[PATH_MAX];
    test_temp_dir_create(dir, sizeof(dir), "wsap-preview");
    test_path_join(path, sizeof(path), dir, "wide.svg");
    test_write_string(path,
        "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 32 16\">"
        "<rect width=\"16\" height=\"8\" fill=\"#ff0000\" fill-opacity=\"0.5\"/>"
#if defined(__APPLE__) && !defined(WSAP_HAS_RSVG)
        "<rect x='8' y='8' width='4' height='8' fill='#00FF0080'/>"
        "<rect x='12' y='8' width='4' height='8' style='fill: #f0f8;'/>"
#endif
        "<rect x=\"16\" width=\"16\" height=\"16\" fill=\"#0000ff\"/></svg>");
    wsap_img_view image;
    assert(wsap_img_view_init(&image, path, true, NULL, fonts));
    assert(image.image.width == 32 && image.image.height == 16);
    assert(image.image.rgba[0] == 255 && image.image.rgba[3] == 128);
    assert(wui_tk_surface_set_root(surface, &image.widget));
    wui_tk_surface_resize(surface, wui_tk_vec2i_make(200, 150));
    wui_tk_scene scene = {0};
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    assert(scene.cpu_image_count == 1);
    const uint32_t *pixels = scene.cpu_images[0].pixels;
    assert(pixels[4 * 32 + 4] == 0x80800000u);
    assert(pixels[12 * 32 + 4] == 0);
#if defined(__APPLE__) && !defined(WSAP_HAS_RSVG)
    assert(pixels[12 * 32 + 10] == 0x80008000u);
    assert(pixels[12 * 32 + 14] == 0x88880088u);
#endif
    assert(pixels[12 * 32 + 20] == 0xff0000ffu);
    wui_tk_scene_destroy(&scene);
    assert(wui_tk_surface_set_root(surface, NULL));
    wsap_img_view_destroy(&image);
    test_temp_dir_remove(dir);
}
#endif

static void check_checkerboard(wui_tk_surface *surface, wui_tk_font_session *fonts)
{
    char dir[PATH_MAX], path[PATH_MAX];
    test_temp_dir_create(dir, sizeof(dir), "wsap-checker");
    test_path_join(path, sizeof(path), dir, "tiny.bmp");
    /* One BGRA pixel, magnified to show the backing tiles. */
    uint8_t bmp[58] = {
        'B', 'M', 58, [10] = 54, [14] = 40, [18] = 1, [22] = 1,
        [26] = 1, [28] = 32, [54] = 0, 0, 255, 255,
    };
    const uint8_t alphas[] = {255, 128, 0};
    for (size_t j = 0; j < sizeof(alphas) / sizeof(*alphas); ++j) {
        uint8_t alpha = alphas[j];
        bmp[57] = alpha;
        test_write_file(path, bmp, sizeof(bmp));
        wsap_img_view image;
        assert(wsap_img_view_init(&image, path, false, wsap_theme_at(0), fonts));
        image.view_state.zoom = 32;
        assert(wui_tk_surface_set_root(surface, &image.widget));
        for (int scale = 1; scale <= 2; ++scale) {
            wui_tk_surface_set_scale(surface, (wui_tk_css_scale_ctx){ .dpi_scale = (float)scale });
            wui_tk_surface_resize(surface, wui_tk_vec2i_make(200 * scale, 150 * scale));
            wui_tk_scene scene = {0};
            assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
            assert(scene.cpu_image_count == 1);
            assert(scene.cpu_images[0].pixels[0] == (uint32_t)alpha * 0x01010000u);
            bool tiles = false;
            for (uint32_t i = 0; i < scene.op_count; ++i) {
                const wui_tk_scene_op *op = &scene.ops[i];
                if (wui_tk_color_to_argb32(op->color0) != 0xff1c1e24u) continue;
                if (!tiles) {
                    assert(op->bounds_px.width == 12 * scale && op->bounds_px.height == 12 * scale);
                }
                tiles = true;
            }
            assert(tiles == (alpha < 255));
            wui_tk_scene_destroy(&scene);
        }
        assert(wui_tk_surface_set_root(surface, NULL));
        wsap_img_view_destroy(&image);
    }
    test_temp_dir_remove(dir);
}

static wui_tk_rect2i text_bounds(const wui_tk_scene *scene, const char *label, float size_px)
{
    for (uint32_t i = 0; i < scene->op_count; ++i) {
        const wui_tk_scene_op *op = &scene->ops[i];
        if (op->kind != WUI_TK_OP_TEXT_RUN) continue;
        wui_tk_str text = wui_tk_scene_op_text(scene, op);
        if (text.len == strlen(label) && !memcmp(text.data, label, text.len)) {
            assert(op->param0 == size_px);
            return op->bounds_px;
        }
    }
    assert(0 && "Missing viewer text run");
    return (wui_tk_rect2i){0};
}

static void record_open_commit(void *userdata, const char *hash)
{
    const char **opened = userdata;
    *opened = hash;
}

static void click(wui_tk_surface *surface, int x, int y)
{
    wui_tk_pointer_event p = {
        .kind = WUI_TK_POINTER_PRESS, .button = WUI_TK_POINTER_BUTTON_PRIMARY, .pos = {x, y},
    };
    wui_tk_ui_event event = wui_tk_ui_event_pointer(p, 1);
    assert(wui_tk_surface_dispatch(surface, &event));
    p.kind = WUI_TK_POINTER_RELEASE;
    event = wui_tk_ui_event_pointer(p, 2);
    wui_tk_surface_dispatch(surface, &event);
}

static bool scroll_view(wui_tk_surface *surface, float x, float y, bool notches, uint32_t mods)
{
    wui_tk_ui_event ev = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_SCROLL, .pos = {20, 20}, .scroll_x = x, .scroll_y = y,
        .notches = notches, .mods = mods,
    }, 1);
    return wui_tk_surface_dispatch(surface, &ev);
}

static void press_key(wui_tk_surface *surface, wui_tk_ui_key key)
{
    wui_tk_ui_event ev = wui_tk_ui_event_key((wui_tk_key_event){ .pressed = true, .key = key }, 3);
    assert(wui_tk_surface_dispatch(surface, &ev));
}

static void expand_past_thumb(wui_tk_surface *surface, wsap_scrollbar *bar, wui_tk_vec2i viewport)
{
    assert(bar->thumb.width > 2 && bar->thumb.height > 2);
    wui_tk_ui_event ev = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_PRESS, .button = WUI_TK_POINTER_BUTTON_PRIMARY,
        .pos = {bar->thumb.x + 1, bar->thumb.y + 1},
    }, 1);
    assert(wui_tk_surface_dispatch(surface, &ev));
    assert(bar->dragging && wui_tk_surface_captured(surface));
    wui_tk_surface_resize(surface, viewport);
    /* The host can deliver more input before it repaints the new viewport. */
    assert(!bar->dragging && !bar->track.width && !wui_tk_surface_captured(surface));
}

static void check_viewers(wui_tk_surface *surface, wui_tk_font_session *fonts, float scale)
{
    wui_tk_font_begin_frame(fonts, scale);
    wui_tk_surface_set_scale(surface, (wui_tk_css_scale_ctx){ .dpi_scale = scale });
    wui_tk_vec2i viewport = wui_tk_vec2i_make(wui_tk_snap_px(scale, 800), wui_tk_snap_px(scale, 200));
    wui_tk_surface_resize(surface, viewport);
    wui_tk_scene scene = {0};
    const char markdown[] = "intro\n\n```\n1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n```\n";
    wsap_md_view md;
    wsap_md_view_init(&md, NULL, markdown, sizeof(markdown) - 1, NULL, fonts, 14);
    assert(wui_tk_surface_set_root(surface, &md.widget));
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    wui_tk_rect2i intro = text_bounds(&scene, "intro", 14 * scale);
    assert(intro.x == wui_tk_snap_px(scale, 32) && intro.y == wui_tk_snap_px(scale, 28));
    wui_tk_ui_event scroll = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_SCROLL, .pos = {20, 20}, .scroll_y = -8 * scale,
    }, 1);
    assert(wui_tk_surface_dispatch(surface, &scroll));
    assert(md.scroll_y_px == 8);
    assert(!scroll_view(surface, scale, 0, false, 0));
    assert(!scroll_view(surface, 0, -1, true, WUI_TK_UI_MOD_SHIFT));
    for (int i = 0; i < 4; ++i) {
        assert(scroll_view(surface, scale, -0.25f * scale, false, 0));
    }
    assert(md.scroll_y_px == 9);
    scroll = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_SCROLL, .pos = {20, 20}, .scroll_lines = -1,
    }, 2);
    assert(wui_tk_surface_dispatch(surface, &scroll));
    assert(md.scroll_y_px == 9 + 48);
    assert(scroll_view(surface, 0, 0.5f, true, 0));
    assert(md.scroll_y_px == 9 + 24);
    wsap_md_view_scroll_edge(&md, true);
    assert(md.scroll_y_px > 0 && md.scroll_y_px == md.content_h_px - 200);
    wui_tk_scene_destroy(&scene);

    wsap_tab tab = { .kind = WSAP_ITEM_MARKDOWN, .md_view = &md };
    wsap_tab *tabs[] = { &tab };
    wsap_pane pane = { .tabs = tabs, .tab_count = 1 };
    wsap_ide ide = { .active_pane = &pane };
    const wui_tk_vec2i short_pane = { viewport.x, wui_tk_snap_px(scale, 64) };
    wui_tk_surface_resize(surface, short_pane);
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    wui_tk_scene_destroy(&scene);
    click(surface, 20, 20);
    assert(wui_tk_surface_focused(surface) == &md.widget);
    press_key(surface, WUI_TK_UI_KEY_HOME);
    press_key(surface, WUI_TK_UI_KEY_PAGE_DOWN);
    int md_page = md.scroll_y_px;
    assert(md_page > 0 && md_page <= 64);
    assert(wsap_dispatch_action(&ide, WSAP_ACT_MARKDOWN_SCROLL_PAGE_UP, NULL));
    assert(md.scroll_y_px == 0);
    assert(wsap_dispatch_action(&ide, WSAP_ACT_MARKDOWN_SCROLL_PAGE_DOWN, NULL));
    assert(md.scroll_y_px == md_page);
    wui_tk_surface_resize(surface, viewport);

    const char csv[] = "a,b,c\nd,e,f\ng,h,i\n";
    wsap_table_view table;
    wsap_table_view_init(&table, NULL, csv, sizeof(csv) - 1, NULL, fonts, 13);
    assert(wui_tk_surface_set_root(surface, &table.widget));
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    wui_tk_rect2i cell = text_bounds(&scene, "e", 13 * scale);
    assert(cell.x == wui_tk_snap_px(scale, 36 + 136 + 8));
    /* At 1.375x the row edge rounds down and the column edge rounds up. */
    int edge = wui_tk_snap_px(scale, 3 * 26);
    int column = wui_tk_snap_px(scale, 36 + 136);
    click(surface, column - 1, edge - 1);
    assert(table.doc.focus_row == 1 && table.doc.focus_col == 0);
    click(surface, column, edge);
    assert(table.doc.focus_row == 2 && table.doc.focus_col == 1);
    wui_tk_scene_destroy(&scene);

    /* Partial cells must move together with their headers and hit targets. */
    wui_tk_surface_resize(surface, wui_tk_vec2i_make(wui_tk_snap_px(scale, 340),
                                                     wui_tk_snap_px(scale, 112)));
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    wui_tk_scene_destroy(&scene);
    for (int i = 0; i < 2; ++i) {
        assert(scroll_view(surface, 8.5f * scale, -3.5f * scale, false, 0));
    }
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    wui_tk_rect2i shifted = text_bounds(&scene, "e", 13 * scale);
    assert(shifted.x == wui_tk_snap_px(scale, 36 + 136 + 8 - 17));
    assert(shifted.y == wui_tk_snap_px(scale, 2 * 26 + 6 - 7));
    click(surface, wui_tk_snap_px(scale, 36 + 136 - 17), wui_tk_snap_px(scale, 2 * 26 - 7));
    assert(table.doc.focus_row == 1 && table.doc.focus_col == 1);
    assert(scroll_view(surface, 0, -0.125f, true, WUI_TK_UI_MOD_SHIFT));
    assert(table.scroll_in_cell.x == 17 + 51 && table.scroll_in_cell.y == 7);
    assert(scroll_view(surface, -12 * scale, 0, false, 0));
    assert(table.scroll_in_cell.x == 56 && table.scroll_in_cell.y == 7);
    wui_tk_scene_destroy(&scene);

    wui_tk_surface_resize(surface, wui_tk_vec2i_make(wui_tk_snap_px(scale, 180),
                                                     wui_tk_snap_px(scale, 90)));
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    wui_tk_scene_destroy(&scene);
    assert(scroll_view(surface, 84 * scale, -22 * scale, false, 0));
    assert(table.scroll_col == 1 && table.scroll_in_cell.x == 4);
    assert(table.scroll_row == 1 && table.scroll_in_cell.y == 3);
    assert(scroll_view(surface, -5 * scale, 4 * scale, false, 0));
    assert(table.scroll_col == 0 && table.scroll_in_cell.x == 135);
    assert(table.scroll_row == 0 && table.scroll_in_cell.y == 25);
    assert(wui_tk_surface_focused(surface) == &table.widget);
    tab = (wsap_tab){ .kind = WSAP_ITEM_TABLE, .table_view = &table };
    wui_tk_surface_resize(surface, wui_tk_vec2i_make(wui_tk_snap_px(scale, 180), short_pane.y));
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    wui_tk_scene_destroy(&scene);
    press_key(surface, WUI_TK_UI_KEY_PAGE_DOWN);
    assert(table.doc.focus_row == 2);
    press_key(surface, WUI_TK_UI_KEY_PAGE_UP);
    assert(table.doc.focus_row == 1);
    assert(wsap_dispatch_action(&ide, WSAP_ACT_TABULAR_DATA_MOVE_FOCUSED_CELL,
                                "{\"direction\":\"up\",\"unit\":\"page\"}"));
    assert(table.doc.focus_row == 0 && table.scroll_row == 0 && table.scroll_in_cell.y == 0);
    assert(wsap_dispatch_action(&ide, WSAP_ACT_TABULAR_DATA_EXTEND_SELECTION,
                                "{\"direction\":\"down\",\"unit\":\"page\"}"));
    assert(table.doc.focus_row == 1 && table.doc.anchor_row == 0 && table.scroll_in_cell.y > 0);
    assert(wsap_dispatch_action(&ide, WSAP_ACT_TABULAR_DATA_MOVE_FOCUSED_CELL,
                                "{\"direction\":\"right\",\"unit\":\"edge\"}"));
    assert(table.doc.focus_col == 2 && table.scroll_col > 0 && !table.doc.has_selection);
    expand_past_thumb(surface, &table.hbar, viewport);
    assert(!table.scroll_col && !table.scroll_in_cell.x && !table.scroll_in_cell.y);

    wsap_notebook_view nb;
    wsap_notebook_view_init(&nb, NULL, NULL, fonts, 13);
    assert(wsap_notebook_add_cell(&nb.nb, WSAP_CELL_CODE, 0, "code"));
    assert(wsap_notebook_add_cell(&nb.nb, WSAP_CELL_MARKDOWN, 1, "prose"));
    nb.nb.active_cell = 0;
    assert(wui_tk_surface_set_root(surface, &nb.widget));
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    wui_tk_rect2i run = text_bounds(&scene, "Run", 11.5f * scale);
    wui_tk_ui_event motion = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_MOTION, .pos = wui_tk_rect2i_pos(run),
    }, 1);
    wui_tk_surface_dispatch(surface, &motion);
    assert(wui_tk_surface_cursor(surface) == WUI_TK_CURSOR_HAND);
    wui_tk_rect2i prose = text_bounds(&scene, "prose", 13 * scale);
    assert(prose.y == wui_tk_snap_px(scale, 34 + 24 + 40 + 18 + 4));
    int cell_edge = wui_tk_snap_px(scale, 34 + 24 + 40 + 18);
    click(surface, prose.x, cell_edge);
    assert(nb.nb.active_cell == 1);
    click(surface, prose.x, cell_edge - 1);
    assert(nb.nb.active_cell == 0);
    wui_tk_scene_destroy(&scene);

    /* The first frame after enlarging the notebook must match hit testing. */
    wui_tk_surface_resize(surface, wui_tk_vec2i_make(viewport.x, wui_tk_snap_px(scale, 120)));
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    wui_tk_scene_destroy(&scene);
    assert(!scroll_view(surface, 3 * scale, 0, false, 0));
    assert(scroll_view(surface, 0, -0.5f * scale, false, 0));
    assert(scroll_view(surface, 0, -0.5f * scale, false, 0));
    assert(nb.scroll_y_px == 1);
    assert(wui_tk_surface_focused(surface) == &nb.widget);
    press_key(surface, WUI_TK_UI_KEY_END);
    assert(nb.scroll_y_px > 0);
    assert(scroll_view(surface, 0, -0.5f * scale, false, 0));
    assert(nb.scroll_remainder == 0);
    wui_tk_surface_resize(surface, short_pane);
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    wui_tk_scene_destroy(&scene);
    press_key(surface, WUI_TK_UI_KEY_HOME);
    press_key(surface, WUI_TK_UI_KEY_PAGE_DOWN);
    assert(nb.scroll_y_px > 0 && nb.scroll_y_px <= 64);
    press_key(surface, WUI_TK_UI_KEY_PAGE_UP);
    assert(nb.scroll_y_px == 0);
    press_key(surface, WUI_TK_UI_KEY_END);
    expand_past_thumb(surface, &nb.scrollbar, viewport);
    assert(!nb.scroll_y_px);
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    wui_tk_rect2i resized = text_bounds(&scene, "prose", 13 * scale);
    assert(nb.scroll_y_px == 0 && resized.y == prose.y);
    click(surface, resized.x, resized.y);
    assert(nb.nb.active_cell == 1);
    wui_tk_scene_destroy(&scene);

    wsap_git_graph_view graph;
    const wsap_git_commit_info commits[] = {
        { .summary = "first" },
        { .summary = "second", .author = "Maria", .short_hash = "aa12bee",
          .shortstat = { .deletions = 1104, .additions = 768, .available = true } },
        { .summary = "third" },
    };
    wsap_git_graph_view_init(&graph, NULL, fonts, 13);
    wsap_git_graph_view_set_commits(&graph, commits, 3);
    const char *opened = NULL;
    graph.on_open_commit = record_open_commit;
    graph.open_commit_ud = &opened;
    assert(wui_tk_surface_set_root(surface, &graph.widget));
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    wui_tk_rect2i summary = text_bounds(&scene, "second", 13 * scale);
    assert(summary.y == wui_tk_snap_px(scale, 26 + 26 + 5.5f));
    wui_tk_rect2i hash = text_bounds(&scene, "aa12bee", 12 * scale);
    wui_tk_rect2i deleted = text_bounds(&scene, "-1104", 12 * scale);
    wui_tk_rect2i added = text_bounds(&scene, "+768", 12 * scale);
    wui_tk_rect2i author = text_bounds(&scene, "Maria", 12 * scale);
    assert(hash.y == deleted.y && deleted.y == added.y && added.y == author.y);
    assert(fabsf(deleted.y + deleted.height * 0.5f - 65 * scale) <= 0.5f);
    assert(fabsf(summary.y + summary.height * 0.5f - 65 * scale) <= 0.5f);
    assert(wui_tk_rect2i_end(summary).x <= deleted.x);
    assert(wui_tk_rect2i_end(deleted).x <= added.x);
    assert(wui_tk_rect2i_end(added).x <= author.x);
    const char *tip = graph.widget.ops->tooltip(&graph.widget, (wui_tk_vec2f){60, 60});
    assert(tip && strstr(tip, "-1104 +768") && strstr(tip, "second"));
    click(surface, summary.x, edge - 1);
    assert(graph.selected == 1 && opened == graph.commits[1].hash);
    click(surface, summary.x, edge);
    assert(graph.selected == 2 && opened == graph.commits[2].hash);
    wui_tk_scene_destroy(&scene);
    wui_tk_surface_resize(surface, wui_tk_vec2i_make(viewport.x, wui_tk_snap_px(scale, 84)));
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    wui_tk_scene_destroy(&scene);
    assert(!scroll_view(surface, 3 * scale, 0, false, 0));
    assert(scroll_view(surface, 0, -8 * scale, false, 0));
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    assert(text_bounds(&scene, "second", 13 * scale).y == wui_tk_snap_px(scale, 26 + 26 + 5.5f - 8));
    click(surface, summary.x, wui_tk_snap_px(scale, 26 + 26 - 8));
    assert(graph.selected == 1 && opened == graph.commits[1].hash);
    opened = NULL;
    expand_past_thumb(surface, &graph.scrollbar, viewport);
    assert(!graph.scroll_row && !graph.scroll_in_row);
    wui_tk_surface_resize(surface, wui_tk_vec2i_make(viewport.x, wui_tk_snap_px(scale, 84)));
    assert(scroll_view(surface, 0, -8 * scale, false, 0));
    wui_tk_pointer_event press = {
        .kind = WUI_TK_POINTER_PRESS, .button = WUI_TK_POINTER_BUTTON_PRIMARY,
        .pos = {summary.x, wui_tk_snap_px(scale, 26 + 26 - 8)},
    };
    wui_tk_ui_event commit = wui_tk_ui_event_pointer(press, 1);
    assert(wui_tk_surface_dispatch(surface, &commit));
    assert(wui_tk_surface_captured(surface) == &graph.widget);
    wsap_git_graph_view_set_commits(&graph, graph.commits + 1, graph.commit_count - 1);
    assert(!wui_tk_surface_captured(surface));
    assert(graph.commit_count == 2 && !strcmp(graph.commits[0].summary, "second"));
    press.kind = WUI_TK_POINTER_RELEASE;
    commit = wui_tk_ui_event_pointer(press, 2);
    wui_tk_surface_dispatch(surface, &commit);
    assert(!opened);
    wui_tk_scene_destroy(&scene);
    wui_tk_surface_resize(surface, viewport);

    wsap_img_view image;
    assert(!wsap_img_view_init(&image, NULL, false, NULL, fonts));
    assert(wui_tk_surface_set_root(surface, &image.widget));
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    text_bounds(&scene, "Unable to decode image", 14 * scale);
    /* Both fit commands exclude the scaled status bar, even without a decoder. */
    image.image.width = 400;
    image.image.height = 172;
    wui_tk_ui_event fit = wui_tk_ui_event_key((wui_tk_key_event){ .pressed = true, .text = 'f' }, 3);
    wui_tk_surface_focus(surface, &image.widget);
    assert(wui_tk_surface_dispatch(surface, &fit));
    int canvas_h = wui_tk_snap_px(scale, 200) - wui_tk_snap_px(scale, 28);
    assert(image.view_state.zoom == (double)canvas_h / image.image.height);
    wui_tk_pointer_event drag = {
        .kind = WUI_TK_POINTER_PRESS, .button = WUI_TK_POINTER_BUTTON_PRIMARY, .pos = {20, 20},
    };
    wui_tk_ui_event pan = wui_tk_ui_event_pointer(drag, 4);
    assert(wui_tk_surface_dispatch(surface, &pan));
    drag.kind = WUI_TK_POINTER_MOTION;
    drag.pos = wui_tk_vec2i_make(25, 16);
    pan = wui_tk_ui_event_pointer(drag, 5);
    assert(wui_tk_surface_dispatch(surface, &pan));
    assert(image.pan_x == 5 && image.pan_y == -4);
    drag.kind = WUI_TK_POINTER_RELEASE;
    drag.pos = wui_tk_vec2i_make(27, 17);
    pan = wui_tk_ui_event_pointer(drag, 6);
    assert(wui_tk_surface_dispatch(surface, &pan));
    assert(!image.dragging && image.pan_x == 7 && image.pan_y == -3);
    double zoom = image.view_state.zoom;
    assert(scroll_view(surface, 1.5f, -2.5f, false, 0));
    assert(image.pan_x == 5.5f && image.pan_y == -5.5f && image.view_state.zoom == zoom);
    assert(scroll_view(surface, 0, 0.5f, false, 0));
    assert(image.pan_y == -5 && image.view_state.zoom == zoom);
    assert(scroll_view(surface, 0, -0.5f, true, WUI_TK_UI_MOD_SHIFT));
    assert(image.pan_x == 5.5f - 16 * scale && image.view_state.zoom == zoom);
    assert(scroll_view(surface, 0, 1, true, 0));
    assert(image.view_state.zoom == zoom * 1.25);
    assert(scroll_view(surface, 0, -32 * scale, false, WUI_TK_UI_MOD_CTRL));
    assert(fabs(image.view_state.zoom - zoom) < 1e-10);

    tab = (wsap_tab){ .kind = WSAP_ITEM_IMAGE, .img_view = &image };
    wsap_image_view_zoom_in(&image.view_state);
    assert(wsap_dispatch_action(&ide, WSAP_ACT_IMAGE_VIEWER_FIT_TO_VIEW, NULL));
    assert(image.view_state.zoom == (double)canvas_h / image.image.height);
    assert(image.pan_x == 0 && image.pan_y == 0);
    wui_tk_scene_destroy(&scene);

    const wui_tk_vec2i narrow = { wui_tk_snap_px(scale, 240), viewport.y };
    wui_tk_surface_resize(surface, narrow);
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    assert(image.view_state.zoom == (double)narrow.x / image.image.width);
    wui_tk_scene_destroy(&scene);
    assert(wsap_dispatch_action(&ide, WSAP_ACT_IMAGE_VIEWER_ZOOM_IN, NULL));
    zoom = image.view_state.zoom;
    wui_tk_surface_resize(surface, viewport);
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    assert(image.view_state.zoom == zoom);
    wui_tk_scene_destroy(&scene);
    assert(wui_tk_surface_dispatch(surface, &fit));
    wui_tk_surface_resize(surface, narrow);
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    assert(image.view_state.zoom == (double)narrow.x / image.image.width);
    wui_tk_scene_destroy(&scene);
    assert(scroll_view(surface, 1.5f, -2.5f, false, 0));
    wui_tk_surface_resize(surface, viewport);
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    assert(image.view_state.zoom == (double)narrow.x / image.image.width);
    assert(image.pan_x != 0 && image.pan_y != 0);
    assert(wsap_dispatch_action(&ide, WSAP_ACT_IMAGE_VIEWER_ZOOM_TO_ACTUAL_SIZE, NULL));
    assert(image.view_state.zoom == 1 && image.pan_x == 0 && image.pan_y == 0);
    wui_tk_scene_destroy(&scene);

    /* Buffer zoom updates both attached and background preview tabs. */
    wsap_tab *previews[] = {
        &(wsap_tab){ .md_view = &md }, &(wsap_tab){ .table_view = &table },
        &(wsap_tab){ .nb_view = &nb }, &(wsap_tab){ .graph_view = &graph },
    };
    pane.tabs = previews;
    pane.tab_count = sizeof(previews) / sizeof(*previews);
    ide.pane_root = &(wsap_pane_node){ .pane = &pane };
    ide.settings.buffer_font_size = 15.75f;
    assert(wui_tk_surface_set_root(surface, &table.widget));
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    wsap_ide_sync_fonts(&ide);
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    assert(md.font_size_px == 15.75f && nb.font_size_px == 15.75f && graph.font_size_px == 15.75f);
    wui_tk_rect2i first = text_bounds(&scene, "a", 15.75f * scale);
    wui_tk_rect2i second = text_bounds(&scene, "d", 15.75f * scale);
    assert(abs(second.y - first.y - wui_tk_snap_px(scale, 31)) <= 1);
    click(surface, first.x, wui_tk_snap_px(scale, 62) - 1);
    assert(table.doc.focus_row == 0);
    click(surface, first.x, wui_tk_snap_px(scale, 62));
    assert(table.doc.focus_row == 1);
    wui_tk_scene_destroy(&scene);

    assert(wui_tk_surface_set_root(surface, NULL));
    wsap_img_view_destroy(&image);
    wsap_git_graph_view_destroy(&graph);
    wsap_notebook_view_destroy(&nb);
    wsap_table_view_destroy(&table);
    wsap_md_view_destroy(&md);
}

static void check_viewer_safety_regressions(wui_tk_surface *surface, wui_tk_font_session *fonts)
{
    char dir[PATH_MAX];
    test_temp_dir_create(dir, sizeof(dir), "viewer_safety");

    /* NULL img_view returns an empty canvas rectangle. */
    wui_tk_rect2i empty = wsap_img_view_canvas_px(NULL);
    assert(empty.x == 0 && empty.y == 0 && empty.width == 0 && empty.height == 0);

    /* Opening a directory as an SVG must fail cleanly without reading a directory stream. */
    wsap_img_view dir_img;
    assert(!wsap_img_view_init(&dir_img, dir, true, wsap_theme_at(0), fonts));
    wsap_img_view_destroy(&dir_img);

    /* Invalid SVG replacement clears stale pixels, transparency flag, and generation. */
    wsap_img_view svg;
    (void)wsap_img_view_init(&svg, NULL, true, wsap_theme_at(0), fonts);
    svg.has_transparency = true;
    svg.generation = 42u;
    assert(!wsap_img_view_set_svg(&svg, "<not-svg", 8));
    assert(svg.argb == NULL && !svg.has_transparency && svg.generation == 0u);
    wsap_img_view_destroy(&svg);

    /* Capture-lost clears img dragging and extreme pan stays clamped within safe range. */
    wsap_img_view img;
    (void)wsap_img_view_init(&img, NULL, false, wsap_theme_at(0), fonts);
    assert(wui_tk_surface_set_root(surface, &img.widget));
    img.dragging = true;
    img.pan_x = 1e20f;
    img.pan_y = -1e20f;
    wui_tk_ui_event lost = { .kind = WUI_TK_EVENT_CAPTURE_LOST };
    assert(wui_tk_widget_event(&img.widget, &lost));
    assert(!img.dragging);
    wui_tk_ui_event bad_scroll = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_SCROLL, .scroll_x = NAN, .scroll_y = INFINITY,
    }, 0);
    assert(!wui_tk_widget_event(&img.widget, &bad_scroll));
    wui_tk_ui_event left = wui_tk_ui_event_key((wui_tk_key_event){
        .key = WUI_TK_UI_KEY_LEFT, .pressed = true,
    }, 0);
    assert(wui_tk_widget_event(&img.widget, &left));
    assert(isfinite(img.pan_x) && fabsf(img.pan_x) <= (float)(INT32_MAX / 2));
    assert(isfinite(img.pan_y) && fabsf(img.pan_y) <= (float)(INT32_MAX / 2));

    /* Long filename in the image status bar stays clipped left of right-side metadata. */
    char long_path[PATH_MAX];
    test_path_join(long_path, sizeof(long_path), dir,
                   "very_long_image_filename_that_would_otherwise_collide_with_status_controls_abcdefghijklmnopqrstuvwxyz_0123456789.png");
    free(img.source_path);
    img.source_path = strdup(long_path);
    uint8_t rgba[4] = { 40, 120, 220, 255 };
    img.image = (struct wsap_image){ .rgba = malloc(4), .width = 1, .height = 1 };
    assert(img.image.rgba != NULL);
    memcpy(img.image.rgba, rgba, 4);
    img.argb = malloc(sizeof(uint32_t));
    assert(img.argb != NULL);
    img.argb[0] = 0xFF2878DCu;
    img.generation = 1u;
    wui_tk_surface_set_scale(surface, (wui_tk_css_scale_ctx){ .dpi_scale = 1.0f });
    wui_tk_surface_resize(surface, wui_tk_vec2i_make(1000, 200));
    wui_tk_scene scene = {0};
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    wui_tk_rect2i right_box = text_bounds(
        &scene, "100%   wheel or Ctrl+scroll zoom  |  drag pan  |  0 reset  |  F fit", 12.0f);
    assert(right_box.width > 0);
    bool saw_left = false;
    wui_tk_rect2i clip_stack[16];
    uint32_t clip_depth = 0u;
    for (uint32_t i = 0; i < scene.op_count; ++i) {
        const wui_tk_scene_op *op = &scene.ops[i];
        if (op->kind == WUI_TK_OP_PUSH_CLIP) {
            assert(clip_depth < 16u);
            clip_stack[clip_depth++] = op->bounds_px;
            continue;
        }
        if (op->kind == WUI_TK_OP_POP_CLIP) {
            if (clip_depth > 0u) clip_depth--;
            continue;
        }
        if (op->kind != WUI_TK_OP_TEXT_RUN) continue;
        wui_tk_str txt = wui_tk_scene_op_text(&scene, op);
        if (wui_tk_str_find(txt, WUI_TK_LIT("very_long_image_filename"), NULL)) {
            saw_left = true;
            assert(clip_depth > 0u);
            assert(clip_stack[clip_depth - 1u].x + clip_stack[clip_depth - 1u].width <= right_box.x);
            assert(op->bounds_px.x + op->bounds_px.width <= right_box.x);
        }
    }
    assert(saw_left);
    wui_tk_scene_destroy(&scene);
    assert(wui_tk_surface_set_root(surface, NULL));
    wsap_img_view_destroy(&img);

    /* Non-finite font sizes fall back to WSAP_DEFAULT_BUFFER_FONT_SIZE. */
    wsap_md_view md;
    wsap_md_view_init(&md, NULL, "hello `code`\n", 13, wsap_theme_at(0), fonts, INFINITY);
    assert(md.font_size_px == WSAP_DEFAULT_BUFFER_FONT_SIZE);
    if (md.doc.block_count > 0 && md.doc.blocks[0].span_count > 0) {
        md.doc.blocks[0].spans[0].start = 1u;
        md.doc.blocks[0].spans[0].length = SIZE_MAX;
    }
    md.font_size_px = 0.5f;
    assert(wui_tk_surface_set_root(surface, &md.widget));
    wui_tk_surface_resize(surface, wui_tk_vec2i_make(320, 180));
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    wui_tk_scene_destroy(&scene);
    assert(wui_tk_surface_set_root(surface, NULL));
    wsap_md_view_destroy(&md);

    /* Multi-cell table selection renders its bounding stroke cleanly. */
    wsap_table_view table;
    const char *csv = "a,b,c\n1,2,3\n4,5,6\n";
    wsap_table_view_init(&table, NULL, csv, strlen(csv), wsap_theme_at(0), fonts, NAN);
    assert(table.font_size_px == WSAP_DEFAULT_BUFFER_FONT_SIZE);
    wsap_table_view_move(&table, 1, 1, true);
    assert(table.doc.has_selection);
    assert(wui_tk_surface_set_root(surface, &table.widget));
    wui_tk_surface_resize(surface, wui_tk_vec2i_make(480, 240));
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    wui_tk_scene_destroy(&scene);
    assert(wui_tk_surface_set_root(surface, NULL));
    wsap_table_view_destroy(&table);

    /* Empty notebook does not scroll on Page Down or End. */
    wsap_notebook_view nb;
    wsap_notebook_view_init(&nb, NULL, wsap_theme_at(0), fonts, INFINITY);
    assert(nb.font_size_px == WSAP_DEFAULT_BUFFER_FONT_SIZE);
    assert(wui_tk_surface_set_root(surface, &nb.widget));
    wui_tk_surface_resize(surface, wui_tk_vec2i_make(320, 40));
    wui_tk_ui_event end_key = wui_tk_ui_event_key((wui_tk_key_event){
        .key = WUI_TK_UI_KEY_END, .pressed = true,
    }, 1);
    (void)wui_tk_widget_event(&nb.widget, &end_key);
    assert(nb.scroll_y_px == 0);
    assert(wui_tk_surface_set_root(surface, NULL));
    wsap_notebook_view_destroy(&nb);

    /* Git graph rejects non-finite font size, tolerates NULL commits, and paints shortstat. */
    wsap_git_graph_view graph;
    wsap_git_graph_view_init(&graph, wsap_theme_at(0), fonts, NAN);
    assert(graph.font_size_px == WSAP_DEFAULT_BUFFER_FONT_SIZE);
    wsap_git_graph_view_set_commits(&graph, NULL, 5);
    assert(graph.commit_count == 0u);
    wsap_git_commit_info ci = {
        .author = "Alice",
        .summary = "Initial commit",
        .shortstat = { .available = true, .additions = 12, .deletions = 3 },
    };
    snprintf(ci.hash, sizeof(ci.hash), "0123456789abcdef0123456789abcdef01234567");
    snprintf(ci.short_hash, sizeof(ci.short_hash), "0123456");
    wsap_git_graph_view_set_commits(&graph, &ci, 1);
    assert(wui_tk_surface_set_root(surface, &graph.widget));
    wui_tk_surface_resize(surface, wui_tk_vec2i_make(640, 200));
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    wui_tk_scene_destroy(&scene);
    assert(wui_tk_surface_set_root(surface, NULL));
    wsap_git_graph_view_destroy(&graph);

    test_temp_dir_remove(dir);
}

int main(void)
{
    wui_tk_font_session *fonts = NULL;
    assert(wui_tk_font_new_session(&fonts) == WUI_TK_OK);
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);
    check_checkerboard(&surface, fonts);
#if defined(__APPLE__) || defined(WSAP_HAS_RSVG)
    check_svg_preview(&surface, fonts);
#endif
    check_viewers(&surface, fonts, 1.0f);
    check_viewers(&surface, fonts, 1.25f);
    check_viewers(&surface, fonts, 1.375f);
    check_viewers(&surface, fonts, 2.0f);
    check_viewer_safety_regressions(&surface, fonts);
    wui_tk_surface_destroy(&surface);
    wui_tk_font_done_session(fonts);
    return 0;
}
