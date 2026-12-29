#include <assert.h>
#include <math.h>
#include <string.h>

#include <wui_tk/dpi.h>
#include <wui_tk/font.h>
#include <wui_tk/scene.h>

#include "ui/dispatch.h"
#include "ui/viewer_widgets.h"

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
    wui_tk_surface_resize(surface, viewport);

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
    wui_tk_surface_focus(surface, &nb.widget);
    wui_tk_ui_event end = wui_tk_ui_event_key((wui_tk_key_event){
        .pressed = true, .key = WUI_TK_UI_KEY_END,
    }, 3);
    assert(wui_tk_surface_dispatch(surface, &end));
    assert(nb.scroll_y_px > 0);
    wui_tk_surface_resize(surface, viewport);
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    wui_tk_rect2i resized = text_bounds(&scene, "prose", 13 * scale);
    assert(nb.scroll_y_px == 0 && resized.y == prose.y);
    click(surface, resized.x, resized.y);
    assert(nb.nb.active_cell == 1);
    wui_tk_scene_destroy(&scene);

    wsap_git_graph_view graph;
    const wsap_git_commit_info commits[] = {
        { .summary = "first" }, { .summary = "second" }, { .summary = "third" },
    };
    wsap_git_graph_view_init(&graph, NULL, fonts, 13);
    wsap_git_graph_view_set_commits(&graph, commits, 3);
    const char *opened = NULL;
    graph.on_open_commit = record_open_commit;
    graph.open_commit_ud = &opened;
    assert(wui_tk_surface_set_root(surface, &graph.widget));
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    wui_tk_rect2i summary = text_bounds(&scene, "second", 13 * scale);
    assert(summary.y == wui_tk_snap_px(scale, 26 + 26 + 6));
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
    assert(text_bounds(&scene, "second", 13 * scale).y == wui_tk_snap_px(scale, 26 + 26 + 6 - 8));
    click(surface, summary.x, wui_tk_snap_px(scale, 26 + 26 - 8));
    assert(graph.selected == 1 && opened == graph.commits[1].hash);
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
    drag.pos = wui_tk_vec2i_make(27, 17);
    pan = wui_tk_ui_event_pointer(drag, 5);
    assert(wui_tk_surface_dispatch(surface, &pan));
    assert(image.pan_x == 7 && image.pan_y == -3);
    drag.kind = WUI_TK_POINTER_RELEASE;
    pan = wui_tk_ui_event_pointer(drag, 6);
    assert(wui_tk_surface_dispatch(surface, &pan));
    assert(!image.dragging);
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

    wsap_tab tab = { .kind = WSAP_ITEM_IMAGE, .img_view = &image };
    wsap_tab *tabs[] = { &tab };
    wsap_pane pane = { .tabs = tabs, .tab_count = 1 };
    wsap_ide ide = { .active_pane = &pane };
    wsap_image_view_zoom_in(&image.view_state);
    assert(wsap_dispatch_action(&ide, WSAP_ACT_IMAGE_VIEWER_FIT_TO_VIEW, NULL));
    assert(image.view_state.zoom == (double)canvas_h / image.image.height);
    assert(image.pan_x == 0 && image.pan_y == 0);
    wui_tk_scene_destroy(&scene);

    assert(wui_tk_surface_set_root(surface, NULL));
    wsap_img_view_destroy(&image);
    wsap_git_graph_view_destroy(&graph);
    wsap_notebook_view_destroy(&nb);
    wsap_table_view_destroy(&table);
    wsap_md_view_destroy(&md);
}

int main(void)
{
    wui_tk_font_session *fonts = NULL;
    assert(wui_tk_font_new_session(&fonts) == WUI_TK_OK);
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);
    check_viewers(&surface, fonts, 1.0f);
    check_viewers(&surface, fonts, 1.25f);
    check_viewers(&surface, fonts, 1.375f);
    check_viewers(&surface, fonts, 2.0f);
    wui_tk_surface_destroy(&surface);
    wui_tk_font_done_session(fonts);
    return 0;
}
