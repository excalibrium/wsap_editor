#define _POSIX_C_SOURCE 200809L
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <wui_tk/font.h>
#include <wui_tk/scene.h>
#include <wui_tk/widgets.h>

#include "ui/panels.h"
#include "ui/viewer_widgets.h"
#include "ui/workspace.h"
#include "../test_support.h"

static void pointer(wui_tk_surface *surface, wui_tk_pointer_event pointer)
{
    wui_tk_ui_event event = wui_tk_ui_event_pointer(pointer, 1u);
    wui_tk_surface_dispatch(surface, &event);
}

enum thumb_state { REST, HOVER, DRAG };

/* Check the final pixels, not just CSS values. A toolkit part and a custom
 * overlay should have the same radius, tint, opacity and edge inset. */
static void check_thumb(wui_tk_surface *surface, const wsap_theme *theme, int scale,
                        wui_tk_rect2i viewport, bool horizontal, enum thumb_state state)
{
    wui_tk_scene scene = { 0 };
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    int thickness = scale * (state == REST ? 2 : 6);
    int inset = scale * (state == REST ? 0 : 1);
    wui_tk_color color = wui_tk_color_scale_alpha(theme->fg_muted, state == DRAG ? 1.0f : state == HOVER ? 0.65f : 0.5f);
    bool found = false;
    for (uint32_t i = 0; i < scene.op_count; i++) {
        const wui_tk_scene_op *op = &scene.ops[i];
        if (op->kind != WUI_TK_OP_RECT || !wui_tk_color_eq(op->color0, color)) continue;
        wui_tk_rect2i b = op->bounds_px;
        if (horizontal) {
            if (b.height != thickness || b.width < 24 * scale ||
                b.y + b.height != viewport.y + viewport.height - inset) continue;
        } else {
            if (b.width != thickness || b.height < 24 * scale ||
                b.x + b.width != viewport.x + viewport.width - inset) continue;
        }
        assert(op->corner_radii[0] == thickness / 2);
        found = true;
        break;
    }
    assert(found);
    wui_tk_scene_destroy(&scene);
}

static void check_files(wsap_ide *ide, wui_tk_surface *surface, int scale)
{
    wui_tk_surface_set_scale(surface, (wui_tk_css_scale_ctx){ .dpi_scale = (float)scale });
    wui_tk_surface_resize(surface, wui_tk_vec2i_make(172 * scale, 228 * scale));
    wui_tk_surface_prepare(surface);
    wui_tk_widget *tree = wsap_panels_project_tree(ide);
    assert(tree && tree->first_child);
    wui_tk_rect2i box = tree->bounds;
    wui_tk_widget *row = tree->first_child;
    assert(box.width == 172 * scale);
    assert(box.height >= 138 * scale); /* Long project title remains a single line. */
    wui_tk_widget *widest = row;
    for (wui_tk_widget *r = row; r; r = r->next_sibling) {
        assert(r->bounds.height == 24 * scale);
        if (r->bounds.width > widest->bounds.width) widest = r;
    }
    assert(widest->bounds.width >= 420 * scale);
    assert(tree->last_child->bounds.width == widest->bounds.width);
    check_thumb(surface, ide->theme, scale, box, true, REST);
    check_thumb(surface, ide->theme, scale, box, false, REST);
    int x = box.x + 20 * scale, y = box.y + 10 * scale;
    pointer(surface, (wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_SCROLL, .pos = {x, y}, .scroll_x = 13 * (float)scale, .scroll_y = -7 * (float)scale,
    });
    wui_tk_vec2i offset = wui_tk_widget_scroll_offset(tree);
    assert(offset.x == 13 * scale && offset.y == 7 * scale);
    assert(row->bounds.x == box.x - offset.x);
    pointer(surface, (wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_SCROLL, .pos = {x, y}, .scroll_y = -1, .notches = true,
        .mods = WUI_TK_UI_MOD_SHIFT,
    });
    offset = wui_tk_widget_scroll_offset(tree);
    assert(offset.x > 13 * scale && offset.y == 7 * scale);

    wsap_panels_rebuild_left(ide);
    wui_tk_surface_prepare(surface);
    tree = wsap_panels_project_tree(ide);
    assert(tree && wui_tk_vec2i_eq(wui_tk_widget_scroll_offset(tree), offset));
    assert(tree->first_child->bounds.x == box.x - offset.x);

    int other = scale == 1 ? 2 : 1;
    wui_tk_surface_set_scale(surface, (wui_tk_css_scale_ctx){ .dpi_scale = (float)other });
    wui_tk_vec2i moved = wui_tk_widget_scroll_offset(tree);
    assert(moved.x == wui_tk_snap_px((float)other, (float)offset.x / scale));
    assert(moved.y == 7 * other);
    assert(tree->first_child->bounds.x == tree->bounds.x - moved.x);
    wui_tk_surface_set_scale(surface, (wui_tk_css_scale_ctx){ .dpi_scale = (float)scale });

    wsap_panels_reset_project_scroll(ide);
    pointer(surface, (wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_MOTION, .pos = {x, box.y + box.height - 5 * scale},
    });
    check_thumb(surface, ide->theme, scale, box, true, HOVER);
    pointer(surface, (wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_PRESS, .pos = {x, box.y + box.height - 5 * scale},
        .button = WUI_TK_POINTER_BUTTON_PRIMARY,
    });
    check_thumb(surface, ide->theme, scale, box, true, DRAG);
    int end = box.x + box.width;
    pointer(surface, (wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_MOTION, .pos = {end, box.y + box.height - 5 * scale},
    });
    pointer(surface, (wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_RELEASE, .pos = {end, box.y + box.height - 5 * scale},
        .button = WUI_TK_POINTER_BUTTON_PRIMARY,
    });
    offset = wui_tk_widget_scroll_offset(tree);
    widest = tree->first_child;
    assert(widest != NULL);
    for (wui_tk_widget *r = widest; r; r = r->next_sibling)
        if (r->bounds.width > widest->bounds.width) widest = r;
    assert(offset.x == widest->bounds.width - box.width && offset.y == 0);
    assert(wui_tk_rect2i_end(widest->bounds).x == end);

    wui_tk_surface_resize(surface, wui_tk_vec2i_make(1200 * scale, 228 * scale));
    wui_tk_surface_prepare(surface);
    assert(wui_tk_widget_scroll_offset(tree).x == 0);
    assert(tree->first_child->bounds.width == tree->bounds.width);
}

static void check_preview(wui_tk_surface *surface, const wsap_theme *theme,
                          wui_tk_font_session *fonts, int scale)
{
    const char markdown[] = "preview\n\n```\n1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n```\n";
    wsap_md_view md;
    wsap_md_view_init(&md, NULL, markdown, sizeof(markdown) - 1, theme, fonts, 14);
    assert(wui_tk_surface_set_root(surface, &md.widget));
    wui_tk_surface_resize(surface, wui_tk_vec2i_make(420 * scale, 160 * scale));
    wui_tk_surface_prepare(surface);
    wui_tk_rect2i box = md.widget.bounds;
    check_thumb(surface, theme, scale, box, false, REST);
    wui_tk_pointer_event p = {
        .kind = WUI_TK_POINTER_MOTION, .pos = { box.width - 5 * scale, 10 * scale },
    };
    pointer(surface, p);
    check_thumb(surface, theme, scale, box, false, HOVER);
    p.button = WUI_TK_POINTER_BUTTON_PRIMARY;
    p.kind = WUI_TK_POINTER_PRESS;
    pointer(surface, p);
    assert(wui_tk_widget_is_captured(&md.widget));
    check_thumb(surface, theme, scale, box, false, DRAG);
    p.kind = WUI_TK_POINTER_MOTION;
    p.pos = wui_tk_vec2i_make(20 * scale, box.height - 1);
    pointer(surface, p);
    assert(md.scroll_y_px == md.content_h_px - 160);
    p.kind = WUI_TK_POINTER_RELEASE;
    pointer(surface, p);
    assert(!wui_tk_widget_is_captured(&md.widget));
    wui_tk_scene scene = {0};
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    p.kind = WUI_TK_POINTER_PRESS;
    p.pos = wui_tk_vec2i_make(md.scrollbar.thumb.x + 1, md.scrollbar.thumb.y + 1);
    pointer(surface, p);
    assert(wui_tk_widget_is_captured(&md.widget));
    p.kind = WUI_TK_POINTER_RELEASE;
    p.pos.y = 0;
    pointer(surface, p);
    assert(!wui_tk_widget_is_captured(&md.widget) && !md.scroll_y_px);
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    p.kind = WUI_TK_POINTER_PRESS;
    p.pos = wui_tk_vec2i_make(md.scrollbar.thumb.x + 1, md.scrollbar.thumb.y + 1);
    pointer(surface, p);
    assert(wui_tk_widget_is_captured(&md.widget));
    wui_tk_surface_resize(surface, wui_tk_vec2i_make(420 * scale, 1200 * scale));
    assert(!md.scrollbar.dragging && !wui_tk_widget_is_captured(&md.widget));
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    assert(!md.scroll_y_px && !md.scrollbar.dragging && !md.scrollbar.hover);
    assert(!wui_tk_widget_is_captured(&md.widget));
    assert(!md.scrollbar.track.width && !md.scrollbar.thumb.height && !md.scrollbar.maximum);
    wui_tk_scene_destroy(&scene);
    assert(wui_tk_surface_set_root(surface, NULL));
    /* Non-finite scrollbar metrics must not trigger float-to-int UB. */
    wui_tk_paint_context dummy_paint = { .widget = &md.widget };
    wsap_scrollbar bad_bar = { 0 };
    wui_tk_rect2i vp = wui_tk_rect2i_make(0, 0, 200, 200);
    wsap_scrollbar_paint(&bad_bar, &dummy_paint, theme, vp, false, NAN, 100.0f, 0.0f);
    assert(bad_bar.travel == 0);
    wsap_scrollbar_paint(&bad_bar, &dummy_paint, theme, vp, false, 10.0f, INFINITY, 0.0f);
    assert(bad_bar.travel == 0);
    wsap_scrollbar_paint(&bad_bar, &dummy_paint, theme, vp, false, 10.0f, 100.0f, NAN);
    assert(bad_bar.travel == 0);
    wsap_scrollbar_paint_thumb(NULL, &dummy_paint, theme);
    wsap_scrollbar_paint_thumb(&bad_bar, NULL, theme);
    wsap_scrollbar_paint_thumb(&bad_bar, &dummy_paint, NULL);
    bad_bar.thumb = (wui_tk_rect2i){ 0, 0, 10, 0 };
    wsap_scrollbar_paint_thumb(&bad_bar, &dummy_paint, theme);
    wsap_md_view_destroy(&md);
}

int main(void)
{
    char dir[PATH_MAX], subdir[PATH_MAX], path[PATH_MAX];
    test_temp_dir_create(dir, sizeof(dir), "wsap-scroll");
    test_path_join(subdir, sizeof(subdir), dir, "services/clients/billing");
    test_mkdir_p(subdir);
    test_path_join(path, sizeof(path), subdir, "a_very_long_filename_that_should_still_be_readable_when_the_dock_is_narrow.c");
    test_write_string(path, "");
    for (int i = 0; i < 24; i++) {
        char name[32];
        snprintf(name, sizeof(name), "sample%02d.c", i);
        test_path_join(path, sizeof(path), dir, name);
        test_write_string(path, "");
    }

    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    assert(wsap_project_add_root(ide.project, dir));
    assert(wsap_project_expand_all(ide.project));
    ide.dock_left_body = wui_tk_column_new(NULL);
    wui_tk_widget_set_class(ide.dock_left_body, "ide-root");
    ide.settings.left_dock_open = true;
    ide.dock_active_panel[WSAP_DOCK_LEFT] = WSAP_PANEL_FILES;
    wsap_panels_rebuild_left(&ide);

    wui_tk_font_session *fonts = NULL;
    assert(wui_tk_font_new_session(&fonts) == WUI_TK_OK);
    wui_tk_css_sheet sheet = { 0 };
    assert(wsap_theme_build_css(ide.theme, "sans-serif", 14, &sheet));
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);
    wui_tk_surface_set_sheet(&surface, &sheet);
    for (int scale = 1; scale <= 2; scale++) {
        wui_tk_font_begin_frame(fonts, (float)scale);
        assert(wui_tk_surface_set_root(&surface, ide.dock_left_body));
        check_files(&ide, &surface, scale);
        assert(wui_tk_surface_set_root(&surface, NULL));
        check_preview(&surface, ide.theme, fonts, scale);
    }
    /* A label skips painting when its row shrinks below one line of text. */
    wui_tk_css_sheet large = { 0 };
    assert(wsap_theme_build_css(ide.theme, "sans-serif", 24, &large));
    wui_tk_surface_set_sheet(&surface, &large);
    assert(wui_tk_surface_set_root(&surface, ide.dock_left_body));
    for (int scale = 1; scale <= 2; scale++) {
        wui_tk_font_begin_frame(fonts, (float)scale);
        wui_tk_surface_set_scale(&surface, (wui_tk_css_scale_ctx){ .dpi_scale = (float)scale });
        wui_tk_surface_resize(&surface, wui_tk_vec2i_make(360 * scale, 228 * scale));
        wui_tk_surface_prepare(&surface);
        wui_tk_widget *tree = wsap_panels_project_tree(&ide);
        assert(tree && tree->first_child);
        for (const wui_tk_widget *row = tree->first_child; row; row = row->next_sibling) {
            const wui_tk_widget *label = row->last_child;
            assert(label && label->bounds.height >= label->measured_size.y);
        }
    }
    assert(wui_tk_surface_set_root(&surface, NULL));
    assert(wui_tk_surface_finish(&surface));
    wui_tk_css_sheet_destroy(&large);
    wui_tk_css_sheet_destroy(&sheet);
    wui_tk_font_done_session(fonts);
    wui_tk_widget_destroy(ide.dock_left_body);
    ide.dock_left_body = ide.dock_left_list = NULL;
    wsap_panels_cleanup(&ide);
    wsap_ide_destroy(&ide);
    test_temp_dir_remove(dir);
    return 0;
}
