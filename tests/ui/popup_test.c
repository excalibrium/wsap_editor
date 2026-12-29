#ifdef NDEBUG
#undef NDEBUG
#endif

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <wui_tk/font.h>
#include <wui_tk/scene.h>

#include "ui/editor_view.h"

/* Returns the only painted text run equal to text, or NULL. */
static const wui_tk_scene_op *find_run(const wui_tk_scene *scene, const char *text)
{
    const wui_tk_scene_op *found = NULL;
    for (uint32_t i = 0; i < scene->op_count; i++) {
        const wui_tk_scene_op *op = &scene->ops[i];
        if (op->kind != WUI_TK_OP_TEXT_RUN) continue;
        wui_tk_str run = wui_tk_scene_op_text(scene, op);
        if (run.len != strlen(text) || memcmp(run.data, text, run.len) != 0) continue;
        assert(!found);
        found = op;
    }
    return found;
}

static wui_tk_rect2i run_bounds(const wui_tk_scene *scene, const char *text)
{
    const wui_tk_scene_op *op = find_run(scene, text);
    assert(op);
    return op->bounds_px;
}

static void build(wui_tk_surface *surface, wui_tk_scene *scene)
{
    assert(wui_tk_surface_build_scene(surface, scene) == WUI_TK_OK);
}

static uint64_t time_ms = 1000u;

static void pointer(wui_tk_surface *surface, wui_tk_pointer_kind kind, int x, int y)
{
    wui_tk_ui_event ev = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = kind, .button = WUI_TK_POINTER_BUTTON_PRIMARY, .pos = { x, y },
    }, time_ms += 1000u);
    wui_tk_surface_dispatch(surface, &ev);
}

/* Scrolls by dy pixels with the pointer over the popup. */
static void scroll(wui_tk_surface *surface, const wsap_editor_view *view, float dy)
{
    wui_tk_ui_event ev = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_SCROLL, .scroll_y = -dy,
        .pos = { view->popup_body_rect.x + 5, view->popup_body_rect.y + 5 },
    }, time_ms += 1000u);
    assert(wui_tk_surface_dispatch(surface, &ev));
}

static void check_copy(wui_tk_surface *surface, const wsap_editor_view *view,
                       wui_tk_vec2i from, wui_tk_vec2i to, const char *expected)
{
    pointer(surface, WUI_TK_POINTER_PRESS, from.x, from.y);
    pointer(surface, WUI_TK_POINTER_MOTION, to.x, to.y);
    pointer(surface, WUI_TK_POINTER_RELEASE, to.x, to.y);
    char *copied = wsap_editor_view_copy_selection(view);
    assert(copied && strcmp(copied, expected) == 0);
    free(copied);
}

static void check_markdown_hover(wsap_editor_view *view, wui_tk_surface *surface)
{
    static const char md[] =
        "```python\ndef load(\n    path: str\n) -> None\n```\n---\n"
        "## Returns\nthe deleted\\_items **list**\n\n"
        "- a list item whose text is long enough that the popup has to wrap it onto a "
        "second row, even at its maximum width";
    wsap_editor_view_set_hover_popup(view, NULL, md, 0u, 0u, 0u, 4u, true);
    wui_tk_scene scene = { 0 };
    build(surface, &scene);
    assert(view->popup_rect_valid);

    /* Markup must not be painted, and each style must start its own run. */
    wui_tk_rect2i keyword = run_bounds(&scene, "def");
    wui_tk_rect2i heading = run_bounds(&scene, "Returns");
    wui_tk_rect2i text = run_bounds(&scene, "the deleted_items ");
    wui_tk_rect2i bold = run_bounds(&scene, "list");
    assert(keyword.x == heading.x && heading.x == text.x);
    assert(heading.y + view->line_h == text.y && bold.y == text.y);
    assert(abs(bold.x - (text.x + text.width)) <= 1);

    /* The continuation row lines up with the item text, not with the bullet. */
    wui_tk_rect2i bullet = run_bounds(&scene, "\xE2\x80\xA2 ");
    wui_tk_rect2i item = { 0 }, rest = { 0 };
    for (uint32_t i = 0; i < scene.op_count; i++) {
        const wui_tk_scene_op *op = &scene.ops[i];
        if (op->kind != WUI_TK_OP_TEXT_RUN) continue;
        wui_tk_str run = wui_tk_scene_op_text(&scene, op);
        if (op->bounds_px.y == bullet.y && op->bounds_px.x > bullet.x &&
            run.len > 6u && !memcmp(run.data, "a list", 6u)) item = op->bounds_px;
        if (run.len > 13u && !memcmp(run.data + run.len - 13u, "maximum width", 13u)) {
            rest = op->bounds_px;
        }
    }
    assert(item.width > 0 && rest.width > 0);
    assert(rest.y > item.y && abs(rest.x - item.x) <= 1);
    assert(item.x + item.width <= view->popup_rect.x + view->popup_rect.width);

    /* Hit testing uses the painted rows, across styles and a wrapped indent. */
    int mid = view->line_h / 2;
    check_copy(surface, view, (wui_tk_vec2i){ text.x, text.y + mid },
               (wui_tk_vec2i){ bold.x + bold.width, bold.y + mid }, "the deleted_items list");
    check_copy(surface, view, (wui_tk_vec2i){ rest.x + rest.width, rest.y + mid },
               (wui_tk_vec2i){ rest.x, rest.y + mid },
               strstr(view->popup_text.text, "\n\xE2\x80\xA2") +
                   (strlen(strstr(view->popup_text.text, "\n\xE2\x80\xA2")) -
                    (size_t)((float)rest.width / view->mono_ascii_adv_px[0] + 0.5f)));
    wui_tk_scene_destroy(&scene);
}

static void check_literal_popups(wsap_editor_view *view, wui_tk_surface *surface)
{
    /* Commit messages and signature labels are not Markdown. */
    wsap_editor_view_set_popup(view, "Git Blame", "# fix *a_b_c*\n---", NULL, true);
    wui_tk_scene scene = { 0 };
    build(surface, &scene);
    assert(find_run(&scene, "# fix *a_b_c*") && find_run(&scene, "---"));

    wsap_editor_view_set_popup(view, "Signature Help", "__init__(self)", "Uses `x`.", true);
    build(surface, &scene);
    assert(find_run(&scene, "Uses ") && find_run(&scene, "x"));
    assert(strcmp(view->popup_text.text, "__init__(self)\nUses x.") == 0);

    wsap_editor_view_set_popup(view, "Title only", NULL, NULL, true);
    build(surface, &scene);
    assert(find_run(&scene, "Title only"));
    pointer(surface, WUI_TK_POINTER_PRESS, view->popup_rect.x + 12, view->popup_rect.y + 12);
    pointer(surface, WUI_TK_POINTER_RELEASE, view->popup_rect.x + 12, view->popup_rect.y + 12);

    /* Hidden popups draw nothing. */
    wsap_editor_view_set_popup(view, NULL, NULL, NULL, false);
    build(surface, &scene);
    assert(!view->popup_rect_valid);
    wui_tk_scene_destroy(&scene);
}

static void check_scrolling(wsap_editor_view *view, wui_tk_surface *surface, int width, int height)
{
    char md[1024] = "```\n";
    for (int i = 0; i < 40; i++) {
        snprintf(md + strlen(md), sizeof(md) - strlen(md), "row %02d\n", i);
    }
    const int lh = view->line_h;
    wui_tk_scene scene = { 0 };
    wsap_editor_view_set_hover_popup(view, NULL, md, 0u, 0u, 0u, 4u, true);
    build(surface, &scene);
    const wui_tk_rect2i body = view->popup_body_rect;
    assert(body.height == 16 * lh && view->popup_text_scroll_max == 24 * lh);
    assert(run_bounds(&scene, "row 00").y == body.y);
    assert(find_run(&scene, "row 15") && !find_run(&scene, "row 16"));

    /* Rows scroll by pixel inside a popup that stays in place. */
    scroll(surface, view, (float)(2 * lh + 3));
    build(surface, &scene);
    assert(!find_run(&scene, "row 01") && find_run(&scene, "row 18"));
    assert(run_bounds(&scene, "row 02").y == body.y - 3);
    assert(view->popup_body_rect.y == body.y && view->popup_body_rect.height == body.height);

    /* A refresh with the same content keeps the position, and other content resets it. */
    wsap_editor_view_set_hover_popup(view, NULL, md, 0u, 0u, 0u, 4u, true);
    assert(view->popup_text_scroll_px == 2 * lh + 3);
    wsap_editor_view_set_hover_popup(view, NULL, "short", 0u, 0u, 0u, 4u, true);
    build(surface, &scene);
    assert(view->popup_text_scroll_px == 0 && view->popup_text_scroll_max == 0);
    wsap_editor_view_set_hover_popup(view, NULL, md, 0u, 0u, 0u, 4u, true);
    build(surface, &scene);

    /* Scrolling past the end neither moves the editor nor dismisses the popup. */
    for (int i = 0; i < 2; i++) scroll(surface, view, 1e6f);
    build(surface, &scene);
    assert(view->popup_visible && view->scroll_y_lines == 0 && view->scroll_y_px == 0);
    wui_tk_rect2i last = run_bounds(&scene, "row 39");
    assert(last.y + lh == body.y + body.height && !find_run(&scene, "row 23"));
    check_copy(surface, view, (wui_tk_vec2i){ last.x, last.y + lh / 2 },
               (wui_tk_vec2i){ last.x + last.width, last.y + lh / 2 }, "row 39");

    /* A new showing of the same content starts at the top. */
    wsap_editor_view_dismiss_hover(view);
    wsap_editor_view_set_hover_popup(view, NULL, md, 0u, 0u, 0u, 4u, true);
    build(surface, &scene);
    assert(view->popup_text_scroll_px == 0);

    /* Dragging below the popup scrolls until the selection reaches the last row. */
    pointer(surface, WUI_TK_POINTER_PRESS, body.x, body.y + lh / 2);
    pointer(surface, WUI_TK_POINTER_MOTION, body.x + body.width, body.y + body.height + 30);
    for (int i = 0; i < 40; i++) wui_tk_surface_tick(surface, time_ms += 100u);
    assert(view->popup_text_scroll_px == view->popup_text_scroll_max);
    pointer(surface, WUI_TK_POINTER_RELEASE, body.x + body.width, body.y + body.height + 30);
    char *copied = wsap_editor_view_copy_selection(view);
    assert(copied && strcmp(copied, view->popup_text.text) == 0);
    free(copied);

    /* Every row stays reachable when the window has no room for 16 rows. */
    wui_tk_surface_resize(surface, wui_tk_vec2i_make(width, 10 * lh));
    build(surface, &scene);
    int room = view->popup_body_rect.height;
    assert(room > lh && room < 10 * lh && view->popup_text_scroll_max == 40 * lh - room);
    scroll(surface, view, 1e6f);
    build(surface, &scene);
    assert(run_bounds(&scene, "row 39").y + lh == view->popup_body_rect.y + room);
    wui_tk_surface_resize(surface, wui_tk_vec2i_make(width, height));
    wsap_editor_view_dismiss_hover(view);
    wui_tk_scene_destroy(&scene);
}

int main(void)
{
    wui_tk_font_session *fonts = NULL;
    assert(wui_tk_font_new_session(&fonts) == WUI_TK_OK);
    static const float scales[] = { 1.0f, 1.25f, 2.0f };
    for (size_t i = 0u; i < sizeof(scales) / sizeof(scales[0]); i++) {
        float scale = scales[i];
        wui_tk_font_begin_frame(fonts, scale);
        wui_tk_surface surface;
        wui_tk_surface_init(&surface, NULL, NULL);
        wui_tk_surface_set_fonts(&surface, fonts);
        wsap_editor_view view;
        assert(wsap_editor_view_init(&view, NULL, false, wsap_theme_at(0), fonts, 14));
        wsap_editor_view_insert_text(&view, "word\n", 5u);
        assert(wui_tk_surface_set_root(&surface, &view.widget));
        wui_tk_surface_set_scale(&surface, (wui_tk_css_scale_ctx){ .dpi_scale = scale });
        int width = wui_tk_px(scale, 1000), height = wui_tk_px(scale, 600);
        wui_tk_surface_resize(&surface, wui_tk_vec2i_make(width, height));
        check_markdown_hover(&view, &surface);
        check_literal_popups(&view, &surface);
        check_scrolling(&view, &surface, width, height);
        wui_tk_surface_destroy(&surface);
        wsap_editor_view_destroy(&view);
    }
    wui_tk_font_done_session(fonts);
    return 0;
}
