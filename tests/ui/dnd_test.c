#define _POSIX_C_SOURCE 200809L

#ifdef NDEBUG
#undef NDEBUG
#endif

#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include <wui_tk/scene.h>
#include <wui_tk/view.h>

#include "ui/dnd.h"
#include "ui/workspace.h"
#include "../test_support.h"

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
    assert(wui_tk_surface_tick(&surf, t) == true);
    assert(wui_tk_surface_next_deadline(&surf) == t);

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

static bool is_valid_utf8(const char *s, size_t n)
{
    size_t i = 0u;
    while (i < n) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80u) {
            i += 1u;
        } else if ((c & 0xE0u) == 0xC0u) {
            if (i + 1u >= n || ((unsigned char)s[i + 1u] & 0xC0u) != 0x80u) return false;
            i += 2u;
        } else if ((c & 0xF0u) == 0xE0u) {
            if (i + 2u >= n ||
                ((unsigned char)s[i + 1u] & 0xC0u) != 0x80u ||
                ((unsigned char)s[i + 2u] & 0xC0u) != 0x80u) return false;
            i += 3u;
        } else if ((c & 0xF8u) == 0xF0u) {
            if (i + 3u >= n ||
                ((unsigned char)s[i + 1u] & 0xC0u) != 0x80u ||
                ((unsigned char)s[i + 2u] & 0xC0u) != 0x80u ||
                ((unsigned char)s[i + 3u] & 0xC0u) != 0x80u) return false;
            i += 4u;
        } else {
            return false;
        }
    }
    return true;
}

static void test_ghost_cache_and_utf8_truncation(void)
{
    test_ctx ctx = {
        .next_hit = true,
        .next_target = {
            .kind = WSAP_DND_TARGET_PANE_RIGHT,
            .pane_idx = 0u,
            .preview_rect = wui_tk_rect2i_make(640, 40, 600, 700),
        },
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
    wsap_dnd_set_theme(&dnd, wsap_theme_at(0), fonts);
    wui_tk_surface_set_scale(&surf, (wui_tk_css_scale_ctx){ .dpi_scale = 2.0f });
    wui_tk_surface_resize(&surf, wui_tk_vec2i_make(1280, 800));

    /* Long multibyte UTF-8 label forces binary-search truncation on UTF-8 codepoint boundaries. */
    wsap_dnd_payload p = {
        .kind = WSAP_DND_FILE,
        .label = "alpha_\xce\xb2\xce\xb3\xce\xb4\xce\xb5\xce\xb6\xce\xb7\xce\xb8\xce\xb9_very_long_filename_truncation_cache_test.c",
        .path = "/work/alpha_long.c",
    };
    wsap_dnd_begin_candidate(&dnd, &p, wui_tk_vec2i_make(200, 200),
                             wui_tk_rect2i_make(140, 180, 120, 24));
    assert(wsap_dnd_pointer_move(&dnd, wui_tk_vec2i_make(240, 220), 100u));
    wui_tk_surface_tick(&surf, 400u);

    wui_tk_scene scene = {0};
    assert(wui_tk_surface_build_scene(&surf, &scene) == WUI_TK_OK);
    assert(dnd.ghost_cache.full_label_valid);
    assert(dnd.ghost_cache.badge_valid);
    assert(dnd.ghost_cache.trunc_valid);
    assert(dnd.ghost_cache.trunc_len > 3u);
    assert(strcmp(dnd.ghost_cache.trunc_label + dnd.ghost_cache.trunc_len - 3u, "...") == 0);
    assert(is_valid_utf8(dnd.ghost_cache.trunc_label, dnd.ghost_cache.trunc_len));
    assert(strcmp(dnd.ghost_cache.badge_text, "Split Right") == 0);
    float cached_badge_w = dnd.ghost_cache.badge_w;
    float cached_full_w = dnd.ghost_cache.full_label_w;
    assert(cached_badge_w > 0.0f && cached_full_w > 0.0f);

    /* Steady move preserves cached metrics identically. */
    char saved_trunc[sizeof(dnd.ghost_cache.trunc_label)];
    memcpy(saved_trunc, dnd.ghost_cache.trunc_label, sizeof(saved_trunc));
    assert(wsap_dnd_pointer_move(&dnd, wui_tk_vec2i_make(260, 230), 416u));
    wui_tk_surface_tick(&surf, 416u);
    assert(wui_tk_surface_build_scene(&surf, &scene) == WUI_TK_OK);
    assert(dnd.ghost_cache.full_label_valid && dnd.ghost_cache.trunc_valid);
    assert(dnd.ghost_cache.badge_w == cached_badge_w);
    assert(dnd.ghost_cache.full_label_w == cached_full_w);
    assert(strcmp(dnd.ghost_cache.trunc_label, saved_trunc) == 0);

    /* Target badge change updates cached badge and emitted TEXT_RUN. */
    ctx.next_target = (wsap_dnd_target){
        .kind = WSAP_DND_TARGET_TAB_BAR,
        .line_x = 400, .line_y = 40, .line_h = 30,
    };
    assert(wsap_dnd_pointer_move(&dnd, wui_tk_vec2i_make(280, 240), 432u));
    wui_tk_surface_tick(&surf, 432u);
    assert(wui_tk_surface_build_scene(&surf, &scene) == WUI_TK_OK);
    assert(strcmp(dnd.ghost_cache.badge_text, "Insert Tab") == 0);
    bool found_new_badge = false;
    for (uint32_t i = 0u; i < scene.op_count; i++) {
        if (scene.ops[i].kind == WUI_TK_OP_TEXT_RUN &&
            wui_tk_str_eq(wui_tk_scene_op_text(&scene, &scene.ops[i]), WUI_TK_LIT("Insert Tab"))) {
            found_new_badge = true;
        }
    }
    assert(found_new_badge);

    /* Theme switch invalidates icon cache while preserving font metrics; font switch clears metrics. */
    wsap_dnd_set_theme(&dnd, wsap_theme_at(1), fonts);
    assert(!dnd.ghost_cache.icon_valid);
    assert(dnd.ghost_cache.full_label_valid);
    assert(wui_tk_surface_build_scene(&surf, &scene) == WUI_TK_OK);
    assert(dnd.ghost_cache.icon_valid && dnd.ghost_cache.icon_theme == wsap_theme_at(1));

    wsap_dnd_set_theme(&dnd, wsap_theme_at(1), NULL);
    assert(!dnd.ghost_cache.full_label_valid);
    assert(!dnd.ghost_cache.badge_valid);
    assert(!dnd.ghost_cache.trunc_valid);
    wsap_dnd_set_theme(&dnd, wsap_theme_at(1), fonts);
    assert(wui_tk_surface_build_scene(&surf, &scene) == WUI_TK_OK);
    assert(dnd.ghost_cache.full_label_valid && dnd.ghost_cache.badge_valid);

    /* DPR change recomputes measurements for the new scale. */
    wui_tk_font_begin_frame(fonts, 1.0f);
    wui_tk_surface_set_scale(&surf, (wui_tk_css_scale_ctx){ .dpi_scale = 1.0f });
    wui_tk_widget_invalidate_flags(&dnd.overlay, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(&surf, &scene) == WUI_TK_OK);
    assert(dnd.ghost_cache.full_label_valid && dnd.ghost_cache.dpr == 1.0f);
    assert(dnd.ghost_cache.full_label_w < cached_full_w);

    wui_tk_scene_destroy(&scene);
    wsap_dnd_destroy(&dnd);
    assert(wui_tk_surface_finish(&surf));
    wui_tk_widget_destroy(root);
    wui_tk_font_done_session(fonts);
}

static void test_cancel_tab_drag(void)
{
    char root[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "tab-drag");
    test_env_isolate(root);
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;
    wsap_ide_build_ui(&ide);
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    assert(wui_tk_surface_set_root(&surface, ide.ui_root));
    wui_tk_surface_resize(&surface, (wui_tk_vec2i){1280, 800});
    wsap_ide_apply_theme(&ide, "One Dark");
    wsap_tab *first = wsap_ide_open_new_file(&ide);
    wsap_tab *second = wsap_ide_open_new_file(&ide);
    assert(first && second);
    wsap_pane *pane = ide.active_pane;

    uint64_t now = 0;
    for (int reorder = 0; reorder <= 1; ++reorder) {
        wui_tk_surface_prepare(&surface);
        wui_tk_rect2i tab = wui_tk_widget_bounds(pane->tabbar->first_child);
        wui_tk_pointer_event drag = {
            .kind = WUI_TK_POINTER_PRESS, .button = WUI_TK_POINTER_BUTTON_PRIMARY,
            .pos = {tab.x + tab.width / 2, tab.y + tab.height / 2},
        };
        wui_tk_ui_event event = wui_tk_ui_event_pointer(drag, ++now);
        assert(wui_tk_surface_dispatch(&surface, &event));
        drag.kind = WUI_TK_POINTER_MOTION;
        /* The release still hits a tab after cancellation. */
        drag.pos.x += 18;
        event = wui_tk_ui_event_pointer(drag, ++now);
        assert(wui_tk_surface_dispatch(&surface, &event));
        assert(wsap_dnd_is_active(ide.dnd) && wui_tk_widget_is_captured(ide.ui_root));
        if (reorder) {
            wsap_ide_swap_tab(&ide, pane, -1);
            wui_tk_surface_prepare(&surface);
            tab = wui_tk_widget_bounds(wui_tk_widget_child_at(pane->tabbar, 1));
            drag.pos.x = tab.x + tab.width / 2;
        } else {
            event = wui_tk_ui_event_key((wui_tk_key_event){
                .key = WUI_TK_UI_KEY_ESCAPE, .pressed = true, .action = WUI_TK_UI_KEY_PRESS
            }, ++now);
            assert(wui_tk_surface_dispatch(&surface, &event));
        }
        assert(!wsap_dnd_is_tracking(ide.dnd) && !wui_tk_surface_captured(&surface));
        drag.kind = WUI_TK_POINTER_RELEASE;
        event = wui_tk_ui_event_pointer(drag, ++now);
        (void)wui_tk_surface_dispatch(&surface, &event);
        assert(wsap_ide_active_tab(&ide) == second && pane->tabs[reorder] == first);
        assert(wui_tk_widget_has_focus(&second->editor->widget));
        event = wui_tk_ui_event_text("x", 1, ++now);
        assert(wui_tk_surface_dispatch(&surface, &event));
    }
    assert(editor_text_length(editor_document_text(second->editor->doc)) == 2);
    assert(editor_text_length(editor_document_text(first->editor->doc)) == 0);
    assert(wui_tk_surface_finish(&surface));
    wsap_ide_destroy(&ide);
    test_temp_dir_remove(root);
}

static void test_extreme_coords_and_guides(void)
{
    test_ctx ctx = {
        .next_hit = true,
        .next_target = { .kind = WSAP_DND_TARGET_FLOAT },
    };
    wsap_dnd_callbacks cb = { .ud = &ctx, .hit_test = test_hit_cb };
    wui_tk_surface surf = {0};
    wui_tk_surface_init(&surf, NULL, NULL);
    wui_tk_widget *root = wui_tk_row_new(NULL);
    assert(root && wui_tk_surface_set_root(&surf, root));
    wui_tk_surface_resize(&surf, wui_tk_vec2i_make(1280, 800));

    wsap_dnd dnd = {0};
    wsap_dnd_init(&dnd, &cb);
    assert(wsap_dnd_attach_surface(&dnd, &surf));
    wsap_dnd_set_theme(&dnd, wsap_theme_at(0), NULL);

    /* Extreme pointer deltas must not overflow signed distance arithmetic. */
    wsap_dnd_payload p = {
        .kind = WSAP_DND_DOCK_PANEL,
        .label = "Git",
        .dock_panel_id = 1,
        .src_dock = 0,
        .dock_area = wui_tk_rect2i_make(0, 0, 1280, 800),
    };
    wsap_dnd_begin_candidate(&dnd, &p, wui_tk_vec2i_make(INT32_MIN, INT32_MIN),
                             wui_tk_rect2i_make(0, 0, 40, 24));
    assert(wsap_dnd_pointer_move(&dnd, wui_tk_vec2i_make(INT32_MAX, INT32_MAX), 10u));
    assert(wsap_dnd_is_active(&dnd));
    assert(wsap_dnd_active_payload(&dnd)->kind == WSAP_DND_DOCK_PANEL);
    assert(wsap_dnd_active_target(&dnd)->kind == WSAP_DND_TARGET_FLOAT);
    assert(strcmp(wsap_dnd_target_badge(WSAP_DND_TARGET_FLOAT), "Float") == 0);

    assert(wui_tk_rect2i_is_empty(wsap_dnd_guide_rect(p.dock_area, -1, false, 1.0f)));
    assert(wui_tk_rect2i_is_empty(wsap_dnd_guide_rect(p.dock_area, 5, false, 1.0f)));
    assert(wui_tk_rect2i_is_empty(wsap_dnd_guide_rect((wui_tk_rect2i){0}, 0, false, 1.0f)));
    for (int edge = 0; edge <= 4; edge++) {
        assert(!wui_tk_rect2i_is_empty(wsap_dnd_guide_rect(p.dock_area, edge, false, 1.0f)));
        if (edge < 4) {
            assert(!wui_tk_rect2i_is_empty(wsap_dnd_guide_rect(p.dock_area, edge, true, 1.0f)));
        }
    }

    wui_tk_surface_tick(&surf, 200u);
    wui_tk_scene scene = {0};
    assert(wui_tk_surface_build_scene(&surf, &scene) == WUI_TK_OK);
    assert(scene.op_count > 0u);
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
    test_ghost_cache_and_utf8_truncation();
    test_cancel_tab_drag();
    test_extreme_coords_and_guides();
    printf("ui_dnd_test: PASS\n");
    return 0;
}
