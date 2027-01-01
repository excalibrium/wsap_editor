#define _POSIX_C_SOURCE 200809L
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <wui_tk/session_spi.h>

#include "ui/app.h"
#include "ui/dispatch.h"
#include "ui/workspace.h"
#include "../test_support.h"

static void check_line(wui_tk_surface *surface, const char *label, const char *value)
{
    wui_tk_scene scene = {0};
    wui_tk_surface_prepare(surface);
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    char expected[96];
    int len = snprintf(expected, sizeof(expected), "%s  %s", label, value);
    assert(len > 0 && (size_t)len < sizeof(expected));
    bool found = false;
    for (uint32_t i = 0; i < scene.op_count; ++i) {
        const wui_tk_scene_op *op = &scene.ops[i];
        wui_tk_str text = wui_tk_scene_op_text(&scene, op);
        if (text.data && text.len == (size_t)len && !memcmp(text.data, expected, text.len)) {
            found = true;
            break;
        }
    }
    wui_tk_scene_destroy(&scene);
    if (!found) fprintf(stderr, "Missing overlay line '%s'\n", expected);
    assert(found);
}

static void sample(wui_tk_session_track *track, bool tracked, bool estimated)
{
    wui_tk_session_input input;
    assert(wui_tk_session_input_begin(track, &input));
    wui_tk_session_note_redraw(track);
    wui_tk_session_input_end(track, &input, WUI_TK_SESSION_POINTER_PRESS);
    wui_tk_session *s = wui_tk_session_track_begin(track);
    assert(s);
    const wui_tk_host_observer *o = wui_tk_session_observer(s);
    uint64_t token = tracked ? o->begin_present(o->userdata) : 0;
    wui_tk_session_frame_end(s, true);
    if (tracked) {
        uint64_t shown = wui_tk_time_now_ns() + WUI_TK_MS_TO_NS(2100);
        o->on_presented(o->userdata, &(wui_tk_host_presentation){
            .token = token, .presented_ns = shown, .received_ns = shown + WUI_TK_MS_TO_NS(400),
            .refresh_ns = 8333333u,
            .flags = estimated ? WUI_TK_HOST_PRESENT_ESTIMATED : 0,
        });
    }
}

static void test_timing_overlay(void)
{
    wsap_ide ide;
    assert(wsap_ide_init(&ide, false));
    wui_tk_session *s = wui_tk_session_create();
    assert(s);
    ide.timing_session = s;
    ide.settings.show_fps_overlay = true;
    ide.settings.fps_overlay_flags = WSAP_FPS_METRIC_INPUT_PRESENT | WSAP_FPS_METRIC_INPUT_SCREEN |
                                     WSAP_FPS_METRIC_PRESENT_TIME | WSAP_FPS_METRIC_DISPLAY_TIME |
                                     WSAP_FPS_METRIC_CPU_TIME | WSAP_FPS_METRIC_GPU_TIME;
    wsap_ide_apply_fps_overlay_settings(&ide);
    wsap_ide_build_ui(&ide);
    wui_tk_css_sheet sheet = {0};
    wui_tk_surface surface;
    assert(wsap_theme_build_css(ide.theme, "sans-serif", 14, &sheet));
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_sheet(&surface, &sheet);
    assert(wui_tk_surface_set_root(&surface, ide.ui_root));
    assert(ide.dev_overlay_host);
    wui_tk_surface_add_overlay(&surface, ide.dev_overlay_host);
    wui_tk_surface_resize(&surface, (wui_tk_vec2i){1280, 800});
    wsap_ide_record_frame_time(&ide, WUI_TK_MS_TO_NS(100), true, 4250000);
    check_line(&surface, "GPU time", "4.25 ms");
    wsap_ide_record_frame_time(&ide, WUI_TK_MS_TO_NS(120), true, 0);
    wsap_ide_apply_fps_overlay_settings(&ide);
    check_line(&surface, "GPU time", "n/a");
    wsap_ide_record_frame_time(&ide, WUI_TK_MS_TO_NS(1600), false, 4250000);
    assert(ide.fps_gpu_ns == 0);
    check_line(&surface, "UI thread CPU", "n/a");
    check_line(&surface, "refresh", "n/a");
    check_line(&surface, "present->screen", "n/a");
    check_line(&surface, "input->screen", "n/a");

    wui_tk_session_track track;
    wui_tk_session_attach(&track, wui_tk_session_observer(s));
    sample(&track, false, false);
    wsap_ide_record_frame_time(&ide, WUI_TK_MS_TO_NS(2000), false, 0);
    wsap_ide_apply_fps_overlay_settings(&ide);
    assert(wui_tk_session_get_timing(s).has_input_present);
    check_line(&surface, "input->screen", "n/a");
    assert(wui_tk_session_start(s, 128u) == WUI_TK_OK);
    for (int i = 0; i < 2; ++i) {
        bool estimated = i != 0;
        sample(&track, true, estimated);
        wsap_ide_apply_fps_overlay_settings(&ide);
        wui_tk_session_timing timing = wui_tk_session_get_timing(s);
        assert(timing.has_input_screen && timing.input_to_screen_ns >= WUI_TK_MS_TO_NS(2100));
        assert(timing.input_screen_estimated == estimated);
        char expected[64];
        snprintf(expected, sizeof(expected), "%s%.2f ms", estimated ? "~" : "",
                 (double)timing.input_to_screen_ns / 1e6);
        check_line(&surface, "input->screen", expected);
        check_line(&surface, "refresh", "8.33 ms");
        uint64_t cpu = timing.frame_cpu_ns;
        snprintf(expected, sizeof(expected), "%.2f ms",
                 (double)(cpu ? cpu : timing.frame_elapsed_ns) / 1e6);
        check_line(&surface, cpu ? "UI thread CPU" : "Frame elapsed", expected);
    }
    assert(ide.fps_total_frames == 4);
    assert(ide.fps_intervals == 3 && ide.fps_long_gaps == 3);
    assert(wsap_dispatch_action(&ide, WSAP_ACT_DEV_RESET_FRAME_OVERLAY_STATS, NULL));
    assert(!ide.fps_total_frames && !ide.fps_sample_count);
    assert(!ide.fps_intervals && !ide.fps_long_gaps);
    assert(wui_tk_session_get_stats(s).recording);
    check_line(&surface, "UI thread CPU", "n/a");
    check_line(&surface, "input->present", "n/a");
    check_line(&surface, "input->screen", "n/a");
    ide.settings.show_fps_overlay = false;
    wsap_ide_apply_fps_overlay_settings(&ide);
    size_t before = wui_tk_session_get_stats(s).count;
    sample(&track, true, false);
    assert(!wui_tk_session_get_timing(s).has_input_screen);
    assert(wui_tk_session_get_stats(s).count > before);
    ide.settings.show_fps_overlay = true;
    wsap_ide_apply_fps_overlay_settings(&ide);
    check_line(&surface, "input->screen", "n/a");
    assert(wui_tk_surface_finish(&surface));
    wui_tk_css_sheet_destroy(&sheet);
    wsap_ide_destroy(&ide);
    wui_tk_session_destroy(s);
}

static int ascending(const void *a, const void *b)
{
    float x = *(const float *)a, y = *(const float *)b;
    return (x > y) - (x < y);
}

static void test_cadence(void)
{
    wsap_ide ide = {0};
    ide.show_fps = true;
    ide.settings.fps_overlay_flags = WSAP_FPS_METRIC_FRAME_TIME | WSAP_FPS_METRIC_PACING_JITTER |
                                     WSAP_FPS_METRIC_ONE_PCT_LOW;
    uint64_t now = 1;
    wsap_ide_record_frame_time(&ide, now, false, 0);
    enum { CAP = sizeof(ide.fps_samples) / sizeof(ide.fps_samples[0]) };
    float history[CAP] = {0}, sorted[CAP];
    for (size_t i = 0; i < CAP * 5; ++i) {
        size_t n = i < CAP ? i + 1 : CAP;
        if (i >= CAP) memmove(history, history + 1, (CAP - 1) * sizeof(float));
        unsigned ms = i < CAP ? (unsigned)(i + 1u) : (unsigned)(i * 79u % 47u + 1u);
        history[n - 1] = (float)ms;
        now += WUI_TK_MS_TO_NS(ms);
        wsap_ide_record_frame_time(&ide, now, false, 0);
        memcpy(sorted, history, n * sizeof(float));
        qsort(sorted, n, sizeof(float), ascending);
        float sum = 0, jitter = 0;
        for (size_t j = 0; j < n; ++j) {
            sum += history[j];
            if (j) jitter += fabsf(history[j] - history[j - 1]);
        }
        assert(ide.fps_sample_count == n);
        assert(ide.fps_p99_ms == sorted[(size_t)((double)(n - 1) * 0.99)]);
        assert(ide.fps_max_ms == sorted[n - 1]);
        assert(ide.fps_avg_ms == sum / (float)n);
        assert(ide.fps_jitter_ms == (n > 1 ? jitter / (float)(n - 1) : 0.0f));
    }
    float last = ide.fps_p99_ms;
    wsap_ide_record_frame_time(&ide, now + WUI_TK_MS_TO_NS(2400), false, 0);
    assert(ide.fps_p99_ms == last && ide.fps_intervals == 5u * CAP);
}

static void test_poll_deadline(void)
{
    uint64_t interval = WUI_TK_MS_TO_NS(20);
    uint64_t due = WUI_TK_MS_TO_NS(100);
    assert(wsap_app_next_poll_ns(due, due + 1, interval) == due + interval);
    assert(wsap_app_next_poll_ns(due, due + interval, interval) == due + 2 * interval);
    /* The first 55 ms callback leaves the next 20 ms poll 35 ms overdue. */
    uint64_t next = wsap_app_next_poll_ns(due, due, interval);
    uint64_t end = due + WUI_TK_MS_TO_NS(55);
    assert(end - next == WUI_TK_MS_TO_NS(35));
    assert(wsap_app_next_poll_ns(next, end, interval) == end + interval);
}

int main(void)
{
    char root[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "timing");
    test_env_isolate(root);
    test_timing_overlay();
    test_cadence();
    test_poll_deadline();
    test_temp_dir_remove(root);
    return 0;
}
