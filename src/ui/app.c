#define _POSIX_C_SOURCE 200809L
#include "ui/app.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include <wui_tk/color.h>
#include <wui_tk/damage.h>
#include <wui_tk/font.h>
#include <wui_tk/gpu.h>
#include <wui_tk/grid.h>
#include <wui_tk/host_yasl.h>
#include <wui_tk/host_yasl_inspector.h>
#include <wui_tk/render.h>
#include <wui_tk/scene.h>
#include <yasl/yasl.h>

#include "ui/dispatch.h"
#include "ui/dnd.h"
#include "ui/modals.h"
#include "ui/panels.h"
#include "ui/workspace.h"

#define WSAP_PRESENT_RING_SIZE 16u

typedef struct wsap_present_slot {
    _Atomic uint64_t token;
    _Atomic uint64_t begin_ns;
    _Atomic uint64_t input_ns;
} wsap_present_slot;

typedef struct wsap_present_telemetry {
    wsap_present_slot ring[WSAP_PRESENT_RING_SIZE];
    _Atomic uint64_t next_token;
    _Atomic uint64_t last_key_ns;
    _Atomic uint64_t last_present_screen_ns;
    _Atomic uint64_t last_input_present_ns;
    _Atomic uint64_t last_input_screen_ns;
    _Atomic uint32_t last_refresh_ns;
    _Atomic uint32_t last_flags;
    _Atomic bool enabled;
} wsap_present_telemetry;

typedef struct wsap_app_ctx {
    wsap_ide ide;
    yasl_loop *loop;
    wui_tk_yasl_host host;
    wui_tk_yasl_config host_cfg;
    wui_tk_font_session *fonts;
    wui_tk_renderer *renderer;
    wui_tk_gpu_native_handles gpu_handles;
    wsap_present_telemetry telemetry;
    uint64_t poll_timer;
    const char *debug_socket;
    bool cpu_mode;
    bool quit_loop;
} wsap_app_ctx;

static void obs_on_key_input(void *ud)
{
    wsap_app_ctx *ctx = ud;
    if (!ctx || !atomic_load_explicit(&ctx->telemetry.enabled, memory_order_relaxed)) {
        return;
    }
    atomic_store_explicit(&ctx->telemetry.last_key_ns, wui_tk_time_now_ns(),
                          memory_order_release);
}

static uint64_t obs_begin_present(void *ud)
{
    wsap_app_ctx *ctx = ud;
    if (!ctx || !atomic_load_explicit(&ctx->telemetry.enabled, memory_order_relaxed)) {
        return 0u;
    }
    uint64_t tok = atomic_fetch_add_explicit(&ctx->telemetry.next_token, 1u,
                                             memory_order_relaxed) + 1u;
    uint64_t now = wui_tk_time_now_ns();
    uint64_t in = atomic_exchange_explicit(&ctx->telemetry.last_key_ns, 0u,
                                           memory_order_acq_rel);
    wsap_present_slot *slot = &ctx->telemetry.ring[tok % WSAP_PRESENT_RING_SIZE];
    atomic_store_explicit(&slot->begin_ns, now, memory_order_relaxed);
    atomic_store_explicit(&slot->input_ns, in, memory_order_relaxed);
    atomic_store_explicit(&slot->token, tok, memory_order_release);
    if (in > 0u && now >= in) {
        atomic_store_explicit(&ctx->telemetry.last_input_present_ns, now - in,
                              memory_order_release);
    }
    return tok;
}

static void obs_on_presented(void *ud, const wui_tk_host_presentation *info)
{
    wsap_app_ctx *ctx = ud;
    if (!ctx || !info || info->discarded || info->presented_ns == 0u) {
        return;
    }
    if (info->refresh_ns > 0u) {
        atomic_store_explicit(&ctx->telemetry.last_refresh_ns, info->refresh_ns,
                              memory_order_relaxed);
    }
    atomic_store_explicit(&ctx->telemetry.last_flags, info->flags, memory_order_relaxed);
    if (info->token == 0u) {
        return;
    }
    wsap_present_slot *slot = &ctx->telemetry.ring[info->token % WSAP_PRESENT_RING_SIZE];
    if (atomic_load_explicit(&slot->token, memory_order_acquire) != info->token) {
        return;
    }
    uint64_t begin = atomic_load_explicit(&slot->begin_ns, memory_order_relaxed);
    uint64_t in = atomic_load_explicit(&slot->input_ns, memory_order_relaxed);
    if (begin > 0u && info->presented_ns >= begin) {
        atomic_store_explicit(&ctx->telemetry.last_present_screen_ns,
                              info->presented_ns - begin, memory_order_release);
    }
    if (in > 0u && info->presented_ns >= in) {
        atomic_store_explicit(&ctx->telemetry.last_input_screen_ns,
                              info->presented_ns - in, memory_order_release);
    }
}

static bool app_wants_cpu(void)
{
    const char *env_cpu = getenv("WSAP_EDITOR_CPU");
    if (env_cpu && (strcmp(env_cpu, "1") == 0 ||
                    strcasecmp(env_cpu, "true") == 0 ||
                    strcasecmp(env_cpu, "on") == 0)) {
        return true;
    }
    const char *env_gpu = getenv("WSAP_RENDER_GPU");
    if (env_gpu && (strcmp(env_gpu, "0") == 0 || strcasecmp(env_gpu, "off") == 0)) {
        return true;
    }
    const char *env_rend = getenv("WSAP_RENDERER");
    if (env_rend && (strcasecmp(env_rend, "cpu") == 0 || strcasecmp(env_rend, "shm") == 0)) {
        return true;
    }
    return false;
}

static void *app_acquire_device(void *ud)
{
    wsap_app_ctx *ctx = ud;
    if (!ctx || ctx->cpu_mode || !ctx->renderer) {
        return NULL;
    }
    if (!wui_tk_renderer_native_gpu_device(ctx->renderer, &ctx->gpu_handles)) {
        return NULL;
    }
    return &ctx->gpu_handles;
}

static bool parse_file_arg(const char *arg, char **out_path, uint32_t *out_line, uint32_t *out_col)
{
    *out_path = NULL;
    *out_line = 0u;
    *out_col = 0u;
    if (!arg || !arg[0]) return false;

    const char *colon1 = strrchr(arg, ':');
    if (colon1 && colon1[1] >= '0' && colon1[1] <= '9') {
        char *end = NULL;
        unsigned long v1 = strtoul(colon1 + 1, &end, 10);
        if (end && *end == '\0') {
            const char *prefix = arg;
            size_t plen = (size_t)(colon1 - arg);
            const char *colon2 = NULL;
            for (size_t i = plen; i > 0u; i--) {
                if (prefix[i - 1u] == ':') {
                    colon2 = prefix + i - 1u;
                    break;
                }
            }
            if (colon2 && colon2[1] >= '0' && colon2[1] <= '9') {
                char *end2 = NULL;
                unsigned long v0 = strtoul(colon2 + 1, &end2, 10);
                if (end2 == colon1) {
                    *out_path = strndup(arg, (size_t)(colon2 - arg));
                    *out_line = (uint32_t)v0;
                    *out_col = (uint32_t)v1;
                    return *out_path != NULL;
                }
            }
            *out_path = strndup(arg, plen);
            *out_line = (uint32_t)v1;
            return *out_path != NULL;
        }
    }
    *out_path = strdup(arg);
    return *out_path != NULL;
}

static uint64_t app_mono_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) {
        return 0u;
    }
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static void compose_frame(wui_tk_yasl_window *w, wui_tk_yasl_frame *frame, void *ud)
{
    wsap_app_ctx *ctx = ud;
    bool track_fps = ctx->ide.show_fps;
    atomic_store_explicit(&ctx->telemetry.enabled, track_fps, memory_order_release);
    if (ctx->ide.debug_stats_reset || (track_fps && ctx->ide.fps_total_frames == 0u)) {
        atomic_store_explicit(&ctx->telemetry.last_key_ns, 0u, memory_order_relaxed);
        atomic_store_explicit(&ctx->telemetry.last_input_present_ns, 0u, memory_order_relaxed);
        atomic_store_explicit(&ctx->telemetry.last_input_screen_ns, 0u, memory_order_relaxed);
        atomic_store_explicit(&ctx->telemetry.last_present_screen_ns, 0u, memory_order_relaxed);
        atomic_store_explicit(&ctx->telemetry.last_refresh_ns, 0u, memory_order_relaxed);
    }
    if (track_fps) {
        uint64_t obs_ip = atomic_load_explicit(&ctx->telemetry.last_input_present_ns,
                                               memory_order_acquire);
        uint64_t obs_is = atomic_load_explicit(&ctx->telemetry.last_input_screen_ns,
                                               memory_order_acquire);
        uint64_t obs_ps = atomic_load_explicit(&ctx->telemetry.last_present_screen_ns,
                                               memory_order_acquire);
        uint32_t obs_ref = atomic_load_explicit(&ctx->telemetry.last_refresh_ns,
                                                memory_order_relaxed);
        if (obs_ip > 0u) {
            ctx->ide.fps_input_present_ms = (float)obs_ip / 1000000.0f;
            ctx->ide.fps_input_present_valid = true;
        }
        if (obs_is > 0u) {
            ctx->ide.fps_input_screen_ms = (float)obs_is / 1000000.0f;
            ctx->ide.fps_input_screen_valid = true;
        }
        if (obs_ps > 0u) {
            ctx->ide.fps_present_ms = (float)obs_ps / 1000000.0f;
        }
        if (obs_ref > 0u) {
            ctx->ide.fps_display_ms = (float)obs_ref / 1000000.0f;
        }
    }
    uint64_t t_start_ns = (track_fps || ctx->ide.debug_stats_reset) ? app_mono_ns() : 0u;
    if (track_fps && ctx->ide.fps_input_await_screen && !ctx->ide.fps_input_await_present &&
        t_start_ns > ctx->ide.fps_input_pending_ns) {
        ctx->ide.fps_input_screen_ms = (float)(t_start_ns - ctx->ide.fps_input_pending_ns) / 1000000.0f;
        ctx->ide.fps_input_screen_valid = true;
        ctx->ide.fps_input_await_screen = false;
    }
    uint64_t now_ms = wui_tk_yasl_window_frame_time_ms(w);
    if (ctx->ide.icon_cache) {
        float cur_dpr = (float)wui_tk_yasl_window_scale(w);
        if (cur_dpr > 0.0f && fabsf(cur_dpr - wsap_icon_cache_dpr(ctx->ide.icon_cache)) > 0.01f) {
            wsap_icon_cache_set_dpr(ctx->ide.icon_cache, cur_dpr);
            wsap_ide_sync_dock_sizes(&ctx->ide);
            wsap_ide_rebuild_panes(&ctx->ide);
            wsap_panels_rebuild_all(&ctx->ide);
            wsap_ide_update_statusbar(&ctx->ide);
        }
    }
    wsap_ide_tick_dock_anims(&ctx->ide, now_ms);
    wsap_ide_sync_title_compact(&ctx->ide);
    if (ctx->ide.settings.vim_mode) {
        wsap_ide_sync_vim_statusbar(&ctx->ide);
    }
    wui_tk_yasl_ui_prepare_frame(w, now_ms);
    wui_tk_surface_prepare(wui_tk_yasl_ui_surface(w));

    wui_tk_yasl_ui_frame ui = { 0 };
    if (!wui_tk_yasl_ui_build_frame(w, frame->surface, now_ms, &ui)) {
        ui.repaint = true;
    }

    wui_tk_vec2i sz = frame->target.size;
    if (ui.suspended || sz.x <= 0 || sz.y <= 0) {
        wui_tk_yasl_ui_frame_done(w, frame, now_ms);
        return;
    }

    bool main_surf = (frame->surface == wui_tk_yasl_window_surface(w));
    bool use_gpu = main_surf && !ui.gpu_off && wui_tk_yasl_window_has_gpu(w) &&
                   (frame->target.drawable != NULL || frame->target.acquire != NULL);
    if (track_fps) {
        ctx->ide.fps_scene_ops = ui.scene ? ui.scene->op_count : 0u;
        ctx->ide.fps_damage_rects = ui.damage.count > 0 ? (uint32_t)ui.damage.count : 0u;
        ctx->ide.fps_viewport_w = sz.x;
        ctx->ide.fps_viewport_h = sz.y;
    }
    wsap_ide_record_frame_time(&ctx->ide, now_ms, use_gpu);
    if (use_gpu) {
        wui_tk_grid_frame gf = {
            .ui = ui.scene,
            .ui_font = ui.font,
            .ui_damage = &ui.damage,
            .base = ui.background,
            .repaint = ui.repaint,
            .cpu_only = false,
        };
        wui_tk_grid_result res = wui_tk_renderer_draw_grid(ctx->renderer, &frame->target, &gf);
        uint64_t t_pres0 = track_fps ? app_mono_ns() : 0u;
        wui_tk_yasl_window_present(w, frame, &res.damage, res.presented);
        if (track_fps) {
            uint64_t t_pres1 = app_mono_ns();
            if (res.damage.count > 0) ctx->ide.fps_damage_rects = (uint32_t)res.damage.count;
            if (t_pres0 >= t_start_ns) ctx->ide.fps_cpu_ms = (float)(t_pres0 - t_start_ns) / 1000000.0f;
            if (atomic_load_explicit(&ctx->telemetry.last_present_screen_ns, memory_order_relaxed) == 0u &&
                t_pres1 >= t_pres0) {
                ctx->ide.fps_present_ms = (float)(t_pres1 - t_pres0) / 1000000.0f;
            }
            if (ctx->ide.fps_input_await_present && t_pres1 >= ctx->ide.fps_input_pending_ns) {
                ctx->ide.fps_input_present_ms = (float)(t_pres1 - ctx->ide.fps_input_pending_ns) / 1000000.0f;
                ctx->ide.fps_input_present_valid = true;
                ctx->ide.fps_input_await_present = false;
            }
        }
        wui_tk_yasl_ui_frame_done(w, frame, now_ms);
        return;
    }

    uint32_t *pixels = frame->target.pixels;
    if (!pixels && frame->target.acquire_pixels) {
        pixels = frame->target.acquire_pixels(frame->target.acquire_pixels_ud, sz);
    }
    if (pixels) {
        /* Popup surfaces return ui.background == 0 so shadow margins stay transparent. */
        uint32_t bg = ui.background;
        size_t total = (size_t)sz.x * (size_t)sz.y;
        if (bg == 0u) {
            memset(pixels, 0, total * sizeof(*pixels));
        } else {
            for (size_t i = 0u; i < total; i++) {
                pixels[i] = bg;
            }
        }
        if (ui.scene) {
            wui_tk_rect2i full = { 0, 0, sz.x, sz.y };
            if (ctx->renderer) {
                wui_tk_renderer_sync_font_atlas(ctx->renderer);
            }
            wui_tk_render_scene_cpu_clipped(ui.scene, ctx->fonts, &ui.font,
                                            pixels, sz.x, sz.y, sz.x, full);
        }
    }

    wui_tk_damage dmg = { 0 };
    wui_tk_damage_add_all(&dmg);
    uint64_t t_pres0 = track_fps ? app_mono_ns() : 0u;
    wui_tk_yasl_window_present(w, frame, &dmg, true);
    if (track_fps) {
        uint64_t t_pres1 = app_mono_ns();
        if (t_pres0 >= t_start_ns) ctx->ide.fps_cpu_ms = (float)(t_pres0 - t_start_ns) / 1000000.0f;
        if (atomic_load_explicit(&ctx->telemetry.last_present_screen_ns, memory_order_relaxed) == 0u &&
            t_pres1 >= t_pres0) {
            ctx->ide.fps_present_ms = (float)(t_pres1 - t_pres0) / 1000000.0f;
        }
        if (ctx->ide.fps_input_await_present && t_pres1 >= ctx->ide.fps_input_pending_ns) {
            ctx->ide.fps_input_present_ms = (float)(t_pres1 - ctx->ide.fps_input_pending_ns) / 1000000.0f;
            ctx->ide.fps_input_present_valid = true;
            ctx->ide.fps_input_await_present = false;
        }
    }
    wui_tk_yasl_ui_frame_done(w, frame, now_ms);
}

static uint64_t on_poll_timer(void *ud, uint64_t id, uint64_t delay_ns)
{
    (void)id;
    (void)delay_ns;
    wsap_app_ctx *ctx = ud;
    if (ctx->quit_loop || ctx->ide.quit_requested) {
        yasl_loop_quit(ctx->loop);
        return 0u;
    }
    bool dirty = wsap_ide_poll_io(&ctx->ide);
    if (ctx->ide.window) {
        uint64_t now_ms = wui_tk_yasl_window_frame_time_ms(ctx->ide.window);
        if (ctx->ide.toast_until_ms > 0u && now_ms >= ctx->ide.toast_until_ms) {
            ctx->ide.toast_until_ms = 0u;
            ctx->ide.toast_text[0] = '\0';
            wsap_modals_refresh_toast(&ctx->ide);
            dirty = true;
        }
        bool dev_vis = ctx->ide.show_fps || ctx->ide.show_inspector;
        if (dev_vis != ctx->ide.dev_overlay_prev_visible || ctx->ide.debug_stats_reset) {
            ctx->ide.dev_overlay_prev_visible = dev_vis;
            if (ctx->ide.dev_overlay_host) {
                wui_tk_widget_invalidate_flags(ctx->ide.dev_overlay_host,
                                               WUI_TK_WIDGET_INVALIDATE_PAINT);
            }
            dirty = true;
        }
        if (dirty) {
            wui_tk_yasl_window_redraw(ctx->ide.window);
        }
    }
    return 20ULL * 1000000ULL; /* 20 ms */
}

static bool host_close_cb(void *ud, wui_tk_yasl_window *w)
{
    (void)w;
    wsap_app_ctx *ctx = ud;
    if (!ctx->ide.quit_requested && wsap_ide_has_dirty_tabs(&ctx->ide)) {
        wsap_ide_request_quit(&ctx->ide);
        return false;
    }
    ctx->quit_loop = true;
    yasl_loop_quit(ctx->loop);
    return true;
}

static bool host_quit_req_cb(void *ud)
{
    wsap_app_ctx *ctx = ud;
    if (!ctx->ide.quit_requested && wsap_ide_has_dirty_tabs(&ctx->ide)) {
        wsap_ide_request_quit(&ctx->ide);
        return false;
    }
    ctx->quit_loop = true;
    yasl_loop_quit(ctx->loop);
    return true;
}

static void host_quit_cb(void *ud)
{
    wsap_app_ctx *ctx = ud;
    ctx->quit_loop = true;
    yasl_loop_quit(ctx->loop);
}

static void host_service_cb(void *ud, uint64_t now_ms, bool modal)
{
    (void)now_ms;
    (void)modal;
    wsap_app_ctx *ctx = ud;
    if (ctx->ide.quit_requested) {
        ctx->quit_loop = true;
        yasl_loop_quit(ctx->loop);
    }
}

static void ui_destroy_cb(wui_tk_yasl_window *w)
{
    (void)w;
}

int wsap_app_run(int argc, char **argv)
{
    int width = 1280;
    int height = 800;
    const char *debug_socket = NULL;
    const char *open_dir = NULL;
    const char *files[64];
    int file_count = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--width") == 0 && i + 1 < argc) {
            width = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--height") == 0 && i + 1 < argc) {
            height = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--debug-socket") == 0 && i + 1 < argc) {
            debug_socket = argv[++i];
        } else if (strcmp(argv[i], "--dir") == 0 && i + 1 < argc) {
            open_dir = argv[++i];
        } else if (argv[i][0] != '-' && file_count < 64) {
            files[file_count++] = argv[i];
        }
    }
    if (width < 320) width = 1280;
    if (height < 240) height = 800;

    wsap_app_ctx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.debug_socket = debug_socket;

    ctx.loop = yasl_loop_create();
    if (!ctx.loop) {
        fprintf(stderr, "wsap_editor: failed to create event loop\n");
        return 1;
    }

    if (wui_tk_font_new_session(&ctx.fonts) != WUI_TK_OK) {
        ctx.fonts = NULL;
    }
    ctx.cpu_mode = app_wants_cpu();
    ctx.renderer = wui_tk_renderer_create(&(wui_tk_renderer_desc){
        .fonts = ctx.fonts,
        .disable_gpu = ctx.cpu_mode,
    });

    ctx.host_cfg.size = (wui_tk_vec2i){ width, height };
    ctx.host_cfg.font_size = 11;
    wui_tk_yasl_host_hooks hooks = {
        .close = host_close_cb,
        .quit_request = host_quit_req_cb,
        .quit = host_quit_cb,
        .service = host_service_cb,
        .ud = &ctx,
    };
    wui_tk_yasl_host_init(&ctx.host, ctx.loop, &ctx.host_cfg, &hooks);
    wui_tk_host_observer obs = {
        .on_key_input = obs_on_key_input,
        .begin_present = obs_begin_present,
        .on_presented = obs_on_presented,
        .userdata = &ctx,
    };
    wui_tk_yasl_host_set_observer(&ctx.host, &obs);
    /* Keep the host keymap empty so wsap_editor's Zed-compatible keymap owns all shortcuts. */
    wui_tk_keymap_init(&ctx.host.keymap);
    ctx.host.keymap_loaded = true;
    if (ctx.fonts) {
        wui_tk_yasl_host_set_fonts(&ctx.host, ctx.fonts);
    }

    if (!wsap_ide_init(&ctx.ide, false)) {
        fprintf(stderr, "wsap_editor: failed to initialize IDE state\n");
        wui_tk_yasl_host_destroy(&ctx.host);
        wui_tk_renderer_destroy(ctx.renderer);
        wui_tk_font_done_session(ctx.fonts);
        yasl_loop_destroy(ctx.loop);
        return 1;
    }
    ctx.ide.loop = ctx.loop;
    ctx.ide.host = &ctx.host;
    ctx.ide.fonts = ctx.fonts;

    wsap_ide_build_ui(&ctx.ide);

    wui_tk_yasl_window *w = wui_tk_yasl_window_open(&ctx.host, &(wui_tk_yasl_open_spec){
        .title = "wsap_editor",
        .acquire_device = ctx.cpu_mode ? NULL : app_acquire_device,
        .device_ud = &ctx,
        .compose = compose_frame,
        .compose_ud = &ctx,
        .size = (wui_tk_vec2i){ width, height },
        .windowed = true,
    });
    if (!w) {
        fprintf(stderr, "wsap_editor: failed to open window\n");
        wsap_ide_destroy(&ctx.ide);
        wui_tk_yasl_host_destroy(&ctx.host);
        wui_tk_renderer_destroy(ctx.renderer);
        wui_tk_font_done_session(ctx.fonts);
        yasl_loop_destroy(ctx.loop);
        return 1;
    }
    if (!wui_tk_yasl_window_has_gpu(w)) {
        wui_tk_renderer_drop_gpu(ctx.renderer);
    }
    ctx.ide.dev_renderer_gpu = wui_tk_yasl_window_has_gpu(w);
    if (getenv("WSAP_DEBUG_GPU")) {
        fprintf(stderr, "wsap_editor: renderer=%s\n",
                wui_tk_yasl_window_has_gpu(w) ? "gpu" : "cpu");
    }
    ctx.ide.window = w;

    int ui_pt = (int)(ctx.ide.settings.ui_font_size * 0.75f + 0.5f);
    if (ui_pt < 7) ui_pt = 7;
    ctx.host_cfg.font_size = ui_pt;
    wui_tk_yasl_ui_spec ui_spec = {
        .name = "wsap_editor",
        .root = ctx.ide.ui_root,
        .content = &ctx.ide,
        .destroy = ui_destroy_cb,
        .ui_font_size = ui_pt,
    };
    if (!wui_tk_yasl_ui_mount(w, &ui_spec)) {
        fprintf(stderr, "wsap_editor: failed to mount UI tree\n");
        wui_tk_yasl_window_close(w);
        wsap_ide_destroy(&ctx.ide);
        wui_tk_yasl_host_destroy(&ctx.host);
        wui_tk_renderer_destroy(ctx.renderer);
        wui_tk_font_done_session(ctx.fonts);
        yasl_loop_destroy(ctx.loop);
        return 1;
    }
    wui_tk_surface *surf = wui_tk_yasl_ui_surface(w);
    if (surf) {
        if (ctx.ide.modal_backdrop) wui_tk_surface_add_overlay(surf, ctx.ide.modal_backdrop);
        if (ctx.ide.which_key_host) wui_tk_surface_add_overlay(surf, ctx.ide.which_key_host);
        if (ctx.ide.toast_host) wui_tk_surface_add_overlay(surf, ctx.ide.toast_host);
        if (ctx.ide.dock_anim_host) wui_tk_surface_add_overlay(surf, ctx.ide.dock_anim_host);
        if (ctx.ide.dev_overlay_host) wui_tk_surface_add_overlay(surf, ctx.ide.dev_overlay_host);
        if (ctx.ide.dnd) wsap_dnd_attach_surface(ctx.ide.dnd, surf);
    }

    if (ctx.ide.icon_cache) {
        wsap_icon_cache_set_dpr(ctx.ide.icon_cache, (float)wui_tk_yasl_window_scale(w));
    }
    wsap_ide_sync_dock_sizes(&ctx.ide);
    wsap_ide_apply_theme(&ctx.ide, ctx.ide.settings.theme_name);

    bool no_session = wsap_ide_session_env_disabled();
    bool has_cli_args = (open_dir != NULL || file_count > 0);
    ctx.ide.session_disabled = no_session;
    ctx.ide.session_save_disabled = no_session || (has_cli_args && wsap_ide_has_saved_session());

    if (has_cli_args) {
        if (open_dir) {
            wsap_ide_open_folder(&ctx.ide, open_dir);
        }
        if (file_count > 0) {
            for (int i = 0; i < file_count; i++) {
                char *p = NULL;
                uint32_t ln = 0u, cl = 0u;
                if (parse_file_arg(files[i], &p, &ln, &cl)) {
                    wsap_ide_open_file(&ctx.ide, p, ln, cl);
                    free(p);
                }
            }
        } else {
            wsap_ide_open_special_tab(&ctx.ide, WSAP_ITEM_WELCOME, "Welcome", NULL);
        }
    } else if (!no_session && wsap_ide_restore_session(&ctx.ide)) {
        /* Restored previous workspace session. */
    } else {
        wsap_ide_open_special_tab(&ctx.ide, WSAP_ITEM_WELCOME, "Welcome", NULL);
    }

    if (ctx.debug_socket && ctx.debug_socket[0]) {
        if (!wui_tk_yasl_debug_server_start(ctx.loop, &ctx.host, ctx.debug_socket)) {
            fprintf(stderr, "wsap_editor: failed to start debug socket at %s\n",
                    ctx.debug_socket);
        }
    }

    ctx.poll_timer = yasl_loop_add_timer(ctx.loop, 20ULL * 1000000ULL, on_poll_timer, &ctx);
    wui_tk_yasl_window_redraw(w);

    int rc = yasl_loop_run(ctx.loop);

    if (ctx.debug_socket && ctx.debug_socket[0]) {
        wui_tk_yasl_debug_server_stop();
    }
    if (ctx.poll_timer) {
        yasl_loop_del_timer(ctx.loop, ctx.poll_timer);
    }
    wui_tk_yasl_host_set_observer(&ctx.host, NULL);
    if (!ctx.ide.headless && !ctx.ide.session_disabled && !ctx.ide.session_save_disabled) {
        (void)wsap_ide_save_session(&ctx.ide);
    }
    wsap_ide_destroy(&ctx.ide);
    wui_tk_yasl_host_destroy(&ctx.host);
    wui_tk_renderer_destroy(ctx.renderer);
    wui_tk_font_done_session(ctx.fonts);
    yasl_loop_destroy(ctx.loop);
    return rc;
}
