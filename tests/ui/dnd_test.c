#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include <wui_tk/scene.h>
#include <wui_tk/view.h>

#include "ui/dnd.h"

typedef struct test_ctx {
    int hit_calls;
    int drop_calls;
    int cancel_calls;
    wsap_dnd_target next_target;
    bool next_hit;
    wsap_dnd_payload last_drop_payload;
    wsap_dnd_target last_drop_target;
    wsap_dnd_payload last_cancel_payload;
} test_ctx;

static bool test_hit_cb(void *ud,
                        wui_tk_vec2i pos,
                        const wsap_dnd_payload *payload,
                        wsap_dnd_target *out_target)
{
    (void)pos;
    (void)payload;
    test_ctx *ctx = ud;
    ctx->hit_calls++;
    if (!ctx->next_hit) return false;
    *out_target = ctx->next_target;
    return true;
}

static void test_drop_cb(void *ud,
                         const wsap_dnd_payload *payload,
                         const wsap_dnd_target *target)
{
    test_ctx *ctx = ud;
    ctx->drop_calls++;
    ctx->last_drop_payload = *payload;
    ctx->last_drop_target = *target;
}

static void test_cancel_cb(void *ud, const wsap_dnd_payload *payload)
{
    test_ctx *ctx = ud;
    ctx->cancel_calls++;
    ctx->last_cancel_payload = *payload;
}

static void test_pane_zones(void)
{
    wui_tk_rect2i pane = wui_tk_rect2i_make(100, 50, 400, 200);
    wui_tk_rect2i preview = {0};

    assert(wsap_dnd_compute_pane_zone(pane, wui_tk_vec2i_make(300, 150), &preview) ==
           WSAP_DND_TARGET_PANE_CENTER);
    assert(preview.x == 100 && preview.y == 50 && preview.width == 400 && preview.height == 200);

    assert(wsap_dnd_compute_pane_zone(pane, wui_tk_vec2i_make(120, 150), &preview) ==
           WSAP_DND_TARGET_PANE_LEFT);
    assert(preview.x == 100 && preview.y == 50 && preview.width == 200 && preview.height == 200);

    assert(wsap_dnd_compute_pane_zone(pane, wui_tk_vec2i_make(480, 150), &preview) ==
           WSAP_DND_TARGET_PANE_RIGHT);
    assert(preview.x == 300 && preview.y == 50 && preview.width == 200 && preview.height == 200);

    assert(wsap_dnd_compute_pane_zone(pane, wui_tk_vec2i_make(300, 70), &preview) ==
           WSAP_DND_TARGET_PANE_TOP);
    assert(preview.x == 100 && preview.y == 50 && preview.width == 400 && preview.height == 100);

    assert(wsap_dnd_compute_pane_zone(pane, wui_tk_vec2i_make(300, 230), &preview) ==
           WSAP_DND_TARGET_PANE_BOTTOM);
    assert(preview.x == 100 && preview.y == 150 && preview.width == 400 && preview.height == 100);

    /* Outside and empty rects return NONE and clear out_preview. */
    assert(wsap_dnd_compute_pane_zone(pane, wui_tk_vec2i_make(99, 150), &preview) ==
           WSAP_DND_TARGET_NONE);
    assert(preview.width == 0 && preview.height == 0);
    assert(wsap_dnd_compute_pane_zone(wui_tk_rect2i_make(0, 0, 0, 100),
                                      wui_tk_vec2i_make(0, 10), &preview) ==
           WSAP_DND_TARGET_NONE);
    assert(wsap_dnd_target_badge(WSAP_DND_TARGET_PANE_RIGHT) != NULL);
    assert(strcmp(wsap_dnd_target_badge(WSAP_DND_TARGET_PANE_RIGHT), "Split Right") == 0);
    assert(strcmp(wsap_dnd_target_badge(WSAP_DND_TARGET_BOTTOM_TERM_DOCK), "Dock Terminal") == 0);
    assert(wsap_dnd_target_badge(WSAP_DND_TARGET_NONE) == NULL);
}

static void test_threshold_and_click(void)
{
    test_ctx ctx = {0};
    wsap_dnd_callbacks cb = {
        .ud = &ctx,
        .hit_test = test_hit_cb,
        .on_drop = test_drop_cb,
        .on_cancel = test_cancel_cb,
    };
    wsap_dnd dnd = {0};
    wsap_dnd_init(&dnd, &cb);
    assert(!wsap_dnd_is_tracking(&dnd));
    assert(!wsap_dnd_is_active(&dnd));
    assert(wsap_dnd_tick(&dnd, 100u) == 0u);

    wsap_dnd_payload p = {
        .kind = WSAP_DND_FILE,
        .label = "main.c",
        .path = "/work/main.c",
    };
    wsap_dnd_begin_candidate(&dnd, &p, wui_tk_vec2i_make(100, 100),
                             wui_tk_rect2i_make(80, 90, 120, 22));
    assert(wsap_dnd_is_tracking(&dnd));
    assert(!wsap_dnd_is_active(&dnd));
    assert(wui_tk_widget_is_hidden(&dnd.overlay));
    assert(wsap_dnd_tick(&dnd, 116u) == 0u);

    /* Sub-threshold motion leaves drag inactive. */
    assert(!wsap_dnd_pointer_move(&dnd, wui_tk_vec2i_make(104, 103), 120u));
    assert(!wsap_dnd_is_active(&dnd));
    assert(wui_tk_widget_is_hidden(&dnd.overlay));

    /* Release below threshold returns false and fires neither drop nor cancel. */
    assert(!wsap_dnd_pointer_release(&dnd, wui_tk_vec2i_make(104, 103), 130u));
    assert(!wsap_dnd_is_tracking(&dnd));
    assert(!wsap_dnd_is_active(&dnd));
    assert(ctx.drop_calls == 0);
    assert(ctx.cancel_calls == 0);
    assert(ctx.hit_calls == 0);

    /* Reaching exact 6 px displacement activates drag. */
    wsap_dnd_begin_candidate(&dnd, &p, wui_tk_vec2i_make(100, 100),
                             wui_tk_rect2i_make(80, 90, 120, 22));
    assert(wsap_dnd_pointer_move(&dnd, wui_tk_vec2i_make(106, 100), 200u));
    assert(wsap_dnd_is_active(&dnd));
    assert(!wui_tk_widget_is_hidden(&dnd.overlay));

    wsap_dnd_destroy(&dnd);
}

static void test_ghost_scale(void)
{
    test_ctx ctx = {
        .next_hit = true,
        .next_target = { .kind = WSAP_DND_TARGET_TAB_BAR, .line_x = 400, .line_y = 50, .line_h = 60 },
    };
    wsap_dnd_callbacks cb = { .ud = &ctx, .hit_test = test_hit_cb };
    wsap_dnd dnd;
    wsap_dnd_init(&dnd, &cb);
    wui_tk_font_session *fonts = NULL;
    assert(wui_tk_font_new_session(&fonts) == WUI_TK_OK);
    wui_tk_font_begin_frame(fonts, 2.0f);
    wui_tk_surface surf;
    wui_tk_surface_init(&surf, NULL, NULL);
    wui_tk_surface_set_fonts(&surf, fonts);
    wui_tk_widget *root = wui_tk_row_new(NULL);
    assert(wui_tk_surface_set_root(&surf, root));
    assert(wsap_dnd_attach_surface(&dnd, &surf));
    wsap_dnd_set_theme(&dnd, NULL, fonts);
    wui_tk_surface_set_scale(&surf, (wui_tk_css_scale_ctx){ .dpi_scale = 2.0f });
    wui_tk_surface_resize(&surf, wui_tk_vec2i_make(1280, 800));

    wsap_dnd_payload payload = { .kind = WSAP_DND_FILE, .label = "main.c" };
    wsap_dnd_begin_candidate(&dnd, &payload, wui_tk_vec2i_make(300, 200), (wui_tk_rect2i){0});
    assert(!wsap_dnd_pointer_move(&dnd, wui_tk_vec2i_make(311, 200), 100u));
    assert(wsap_dnd_pointer_move(&dnd, wui_tk_vec2i_make(312, 200), 110u));
    assert(dnd.ghost_x.target == 340.0f && dnd.ghost_y.target == 224.0f);
    wui_tk_surface_tick(&surf, 310u);
    wui_tk_scene scene = {0};
    assert(wui_tk_surface_build_scene(&surf, &scene) == WUI_TK_OK);
    bool label = false, badge = false, shadow = false;
    for (uint32_t i = 0; i < scene.op_count; i++) {
        const wui_tk_scene_op *op = &scene.ops[i];
        if (op->kind == WUI_TK_OP_SHADOW) {
            assert(op->stroke_width == 28.0f);
            shadow = true;
        }
        if (op->kind != WUI_TK_OP_TEXT_RUN) continue;
        wui_tk_str text = wui_tk_scene_op_text(&scene, op);
        /* The pickup animation settles at 1.04 independently of the display scale. */
        if (wui_tk_str_eq(text, WUI_TK_LIT("main.c"))) {
            assert(fabsf(op->param0 - 24.0f * 1.04f) < 0.001f);
            assert(op->bounds_px.height == 62);
            label = true;
        } else if (wui_tk_str_eq(text, WUI_TK_LIT("Insert Tab"))) {
            assert(fabsf(op->param0 - 22.0f * 1.04f) < 0.001f);
            assert(op->bounds_px.height == 42);
            wui_tk_font_text_style font = {
                .role = WUI_TK_FONT_BOLD, .weight = 600u,
                .size_px = op->param0, .device_pixel_ratio = 2.0f,
            };
            wui_tk_font_text_extent extent;
            assert(wui_tk_font_measure_text_px(fonts, &font, text, 0, &extent) == WUI_TK_OK);
            assert(op->bounds_px.width == (int32_t)ceilf(extent.width_px));
            badge = true;
        }
    }
    assert(label && badge && shadow);
    wui_tk_scene_destroy(&scene);
    wsap_dnd_destroy(&dnd);
    assert(wui_tk_surface_finish(&surf));
    wui_tk_widget_destroy(root);
    wui_tk_font_done_session(fonts);
}

static void test_target_switch_scene_and_settle(void)
{
    test_ctx ctx = {0};
    wsap_dnd_callbacks cb = {
        .ud = &ctx,
        .hit_test = test_hit_cb,
        .on_drop = test_drop_cb,
        .on_cancel = test_cancel_cb,
    };
    wui_tk_surface surf = {0};
    wui_tk_surface_init(&surf, NULL, NULL);
    wui_tk_widget *root = wui_tk_row_new(NULL);
    assert(root != NULL);
    assert(wui_tk_surface_set_root(&surf, root));
    wui_tk_surface_resize(&surf, wui_tk_vec2i_make(1280, 800));

    wsap_dnd dnd = {0};
    wsap_dnd_init(&dnd, &cb);
    assert(wsap_dnd_attach_surface(&dnd, &surf));
    assert(wui_tk_surface_overlay_count(&surf) == 1u);
    wsap_dnd_set_theme(&dnd, wsap_theme_at(0), NULL);

    ctx.next_hit = true;
    ctx.next_target = (wsap_dnd_target){
        .kind = WSAP_DND_TARGET_PANE_CENTER,
        .pane_idx = 0u,
        .preview_rect = wui_tk_rect2i_make(240, 60, 800, 600),
    };

    wsap_dnd_payload p = {
        .kind = WSAP_DND_TAB,
        .label = "workspace.c",
        .path = "/work/workspace.c",
        .src_pane_idx = 0u,
        .src_tab_idx = 1u,
    };
    uint64_t t = 1000u;
    wsap_dnd_begin_candidate(&dnd, &p, wui_tk_vec2i_make(300, 40),
                             wui_tk_rect2i_make(260, 28, 120, 24));
    assert(wsap_dnd_pointer_move(&dnd, wui_tk_vec2i_make(340, 120), t));

    /* Switch to right split, then tab bar insertion pill, then tree directory row. */
    t += 16u;
    ctx.next_target = (wsap_dnd_target){
        .kind = WSAP_DND_TARGET_PANE_RIGHT,
        .pane_idx = 0u,
        .preview_rect = wui_tk_rect2i_make(640, 60, 400, 600),
    };
    assert(wsap_dnd_pointer_move(&dnd, wui_tk_vec2i_make(980, 240), t));
    assert(wui_tk_surface_tick(&surf, t) == false);
    assert(wui_tk_surface_next_deadline(&surf) == t + 16u);

    wui_tk_scene scene = {0};
    assert(wui_tk_surface_build_scene(&surf, &scene) == WUI_TK_OK);
    assert(scene.op_count > 0u);
    /* Verify no shadow op exceeds the 18 px blur cap. */
    for (uint32_t i = 0u; i < scene.op_count; i++) {
        if (scene.ops[i].kind == WUI_TK_OP_SHADOW) {
            assert(scene.ops[i].stroke_width <= 18.0f);
        }
    }

    t += 32u;
    ctx.next_target = (wsap_dnd_target){
        .kind = WSAP_DND_TARGET_TAB_BAR,
        .pane_idx = 1u,
        .insert_idx = 2u,
        .line_x = 520,
        .line_y = 32,
        .line_h = 28,
    };
    assert(wsap_dnd_pointer_move(&dnd, wui_tk_vec2i_make(520, 44), t));
    wui_tk_surface_tick(&surf, t);
    assert(wui_tk_surface_build_scene(&surf, &scene) == WUI_TK_OK);

    t += 32u;
    ctx.next_target = (wsap_dnd_target){
        .kind = WSAP_DND_TARGET_TREE_DIR,
        .row_rect = wui_tk_rect2i_make(8, 120, 210, 24),
    };
    snprintf(ctx.next_target.target_path, sizeof(ctx.next_target.target_path), "/work/src");
    assert(wsap_dnd_pointer_move(&dnd, wui_tk_vec2i_make(80, 130), t));
    wui_tk_surface_tick(&surf, t);
    assert(wui_tk_surface_build_scene(&surf, &scene) == WUI_TK_OK);

    /* Drop commits callback and settles back to idle with 0 deadline. */
    t += 16u;
    assert(wsap_dnd_pointer_release(&dnd, wui_tk_vec2i_make(80, 130), t));
    assert(ctx.drop_calls == 1);
    assert(ctx.cancel_calls == 0);
    assert(ctx.last_drop_target.kind == WSAP_DND_TARGET_TREE_DIR);
    assert(strcmp(ctx.last_drop_target.target_path, "/work/src") == 0);
    assert(strcmp(ctx.last_drop_payload.label, "workspace.c") == 0);
    assert(!wsap_dnd_is_active(&dnd));
    assert(wsap_dnd_is_settling(&dnd));

    for (int step = 0; step < 60 && wsap_dnd_is_settling(&dnd); step++) {
        t += 16u;
        wui_tk_surface_tick(&surf, t);
    }
    assert(!wsap_dnd_is_settling(&dnd));
    assert(wui_tk_widget_is_hidden(&dnd.overlay));
    assert(wui_tk_surface_next_deadline(&surf) == 0u);

    /* Cancel path invokes on_cancel and settles to idle. */
    t += 16u;
    wsap_dnd_begin_candidate(&dnd, &p, wui_tk_vec2i_make(300, 40),
                             wui_tk_rect2i_make(260, 28, 120, 24));
    assert(wsap_dnd_pointer_move(&dnd, wui_tk_vec2i_make(360, 90), t));
    wsap_dnd_cancel(&dnd, t + 16u);
    assert(ctx.cancel_calls == 1);
    assert(wsap_dnd_is_settling(&dnd));
    for (int step = 0; step < 80 && wsap_dnd_is_settling(&dnd); step++) {
        t += 16u;
        wui_tk_surface_tick(&surf, t);
    }
    assert(!wsap_dnd_is_settling(&dnd));
    assert(wui_tk_surface_next_deadline(&surf) == 0u);

    wui_tk_scene_destroy(&scene);
    wsap_dnd_destroy(&dnd);
    assert(wui_tk_surface_overlay_count(&surf) == 0u);
    assert(wui_tk_surface_finish(&surf));
    wui_tk_widget_destroy(root);
}

static void test_release_on_no_target_cancels(void)
{
    test_ctx ctx = { .next_hit = false };
    wsap_dnd_callbacks cb = {
        .ud = &ctx,
        .hit_test = test_hit_cb,
        .on_drop = test_drop_cb,
        .on_cancel = test_cancel_cb,
    };
    wsap_dnd dnd = {0};
    wsap_dnd_init(&dnd, &cb);
    wsap_dnd_payload p = { .kind = WSAP_DND_DOCK_TERM, .label = "Terminal 1", .dock_term_idx = 0u };
    wsap_dnd_begin_candidate(&dnd, &p, wui_tk_vec2i_make(50, 700),
                             wui_tk_rect2i_make(10, 690, 96, 24));
    assert(wsap_dnd_pointer_move(&dnd, wui_tk_vec2i_make(50, 640), 100u));
    assert(wsap_dnd_pointer_release(&dnd, wui_tk_vec2i_make(50, 640), 120u));
    assert(ctx.drop_calls == 0);
    assert(ctx.cancel_calls == 1);
    assert(ctx.last_cancel_payload.kind == WSAP_DND_DOCK_TERM);
    wsap_dnd_destroy(&dnd);
}

static void test_dock_panel_header_dnd(void)
{
    test_ctx ctx = {0};
    wsap_dnd_callbacks cb = {
        .ud = &ctx,
        .hit_test = test_hit_cb,
        .on_drop = test_drop_cb,
        .on_cancel = test_cancel_cb,
    };
    wui_tk_surface surf = {0};
    wui_tk_surface_init(&surf, NULL, NULL);
    wui_tk_widget *root = wui_tk_row_new(NULL);
    assert(root != NULL);
    assert(wui_tk_surface_set_root(&surf, root));
    wui_tk_surface_resize(&surf, wui_tk_vec2i_make(1280, 800));

    wsap_dnd dnd = {0};
    wsap_dnd_init(&dnd, &cb);
    assert(wsap_dnd_attach_surface(&dnd, &surf));
    wsap_dnd_set_theme(&dnd, wsap_theme_at(0), NULL);

    wsap_dnd_payload p = {
        .kind = WSAP_DND_DOCK_PANEL,
        .label = "Files",
        .dock_panel_id = 0,
        .src_dock = 0,
        .icon_id = WSAP_ICON_FOLDER,
    };

    /* Verify context-aware dock header badges. */
    wsap_dnd_target t_same = { .kind = WSAP_DND_TARGET_DOCK_HEADER, .dst_dock = 0 };
    wsap_dnd_target t_left = { .kind = WSAP_DND_TARGET_DOCK_HEADER, .dst_dock = 0 };
    wsap_dnd_target t_right = { .kind = WSAP_DND_TARGET_DOCK_HEADER, .dst_dock = 1 };
    wsap_dnd_target t_bottom = { .kind = WSAP_DND_TARGET_DOCK_HEADER, .dst_dock = 2 };
    assert(strcmp(wsap_dnd_target_badge(WSAP_DND_TARGET_DOCK_HEADER), "Move to Dock") == 0);
    assert(strcmp(wsap_dnd_target_badge_for(&p, &t_same), "Reorder Tab") == 0);
    assert(strcmp(wsap_dnd_target_badge_for(&p, &t_right), "Move to Right Dock") == 0);
    assert(strcmp(wsap_dnd_target_badge_for(&p, &t_bottom), "Move to Bottom Dock") == 0);
    p.src_dock = 1;
    assert(strcmp(wsap_dnd_target_badge_for(&p, &t_left), "Move to Left Dock") == 0);
    p.src_dock = 0;

    /* Reorder inside left dock -> header highlight + insertion pill. */
    ctx.next_hit = true;
    ctx.next_target = (wsap_dnd_target){
        .kind = WSAP_DND_TARGET_DOCK_HEADER,
        .dst_dock = 0,
        .insert_idx = 2u,
        .line_x = 128,
        .line_y = 32,
        .line_h = 26,
        .preview_rect = wui_tk_rect2i_make(0, 28, 240, 32),
    };
    uint64_t t = 2000u;
    wsap_dnd_begin_candidate(&dnd, &p, wui_tk_vec2i_make(24, 42),
                             wui_tk_rect2i_make(4, 28, 52, 28));
    assert(wsap_dnd_pointer_move(&dnd, wui_tk_vec2i_make(128, 42), t));
    wui_tk_surface_tick(&surf, t);

    wui_tk_scene scene = {0};
    assert(wui_tk_surface_build_scene(&surf, &scene) == WUI_TK_OK);
    assert(scene.op_count > 0u);
    for (uint32_t i = 0u; i < scene.op_count; i++) {
        if (scene.ops[i].kind == WUI_TK_OP_SHADOW) {
            assert(scene.ops[i].stroke_width <= 18.0f);
        }
    }

    /* Move to collapsed right dock edge strip (line_h == 0 -> preview_rect only). */
    t += 16u;
    ctx.next_target = (wsap_dnd_target){
        .kind = WSAP_DND_TARGET_DOCK_HEADER,
        .dst_dock = 1,
        .insert_idx = 0u,
        .preview_rect = wui_tk_rect2i_make(1244, 28, 36, 740),
    };
    assert(wsap_dnd_pointer_move(&dnd, wui_tk_vec2i_make(1260, 200), t));
    wui_tk_surface_tick(&surf, t);
    assert(wui_tk_surface_build_scene(&surf, &scene) == WUI_TK_OK);

    t += 16u;
    assert(wsap_dnd_pointer_release(&dnd, wui_tk_vec2i_make(1260, 200), t));
    assert(ctx.drop_calls == 1);
    assert(ctx.last_drop_payload.kind == WSAP_DND_DOCK_PANEL);
    assert(ctx.last_drop_payload.src_dock == 0);
    assert(ctx.last_drop_target.kind == WSAP_DND_TARGET_DOCK_HEADER);
    assert(ctx.last_drop_target.dst_dock == 1);
    assert(ctx.last_drop_target.insert_idx == 0u);

    for (int step = 0; step < 60 && wsap_dnd_is_settling(&dnd); step++) {
        t += 16u;
        wui_tk_surface_tick(&surf, t);
    }
    assert(!wsap_dnd_is_settling(&dnd));
    assert(wui_tk_surface_next_deadline(&surf) == 0u);

    wui_tk_scene_destroy(&scene);
    wsap_dnd_destroy(&dnd);
    assert(wui_tk_surface_finish(&surf));
    wui_tk_widget_destroy(root);
}

int main(void)
{
    test_pane_zones();
    test_threshold_and_click();
    test_ghost_scale();
    test_target_switch_scene_and_settle();
    test_release_on_no_target_cancels();
    test_dock_panel_header_dnd();
    printf("ui_dnd_test: PASS\n");
    return 0;
}
