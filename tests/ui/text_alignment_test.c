#ifdef NDEBUG
#undef NDEBUG
#endif

#include <assert.h>
#include <stdint.h>
#include <string.h>

#include <wui_tk/font.h>
#include <wui_tk/render.h>
#include <wui_tk/scene.h>

#include "ide/settings.h"

enum { WIDTH = 480, HEIGHT = 48 };
static const char sample[] = "HIMN  HHHH  ilmn";

static void draw(wui_tk_font_session *fonts, const char *family, float size, float scale,
                 wui_tk_font_hint_style hinting, uint32_t *pixels, float *carets)
{
    wui_tk_font_settings settings = { .hinting = hinting };
    assert(wui_tk_font_set_settings(fonts, &settings) == WUI_TK_OK);
    wui_tk_font_begin_frame(fonts, scale);
    wui_tk_font_text_style font = {
        .family = family, .size_px = size * scale, .device_pixel_ratio = scale,
    };
    wui_tk_str text = WUI_TK_LIT(sample);
    for (size_t i = 0; i <= text.len; i++) {
        assert(wui_tk_font_get_caret_x(fonts, &font, text, i, &carets[i]) == WUI_TK_OK);
    }
    wui_tk_scene scene = { 0 };
    wui_tk_scene_text_style style = {
        .family = family, .size_px = font.size_px, .color = wui_tk_rgb(255, 255, 255),
    };
    wui_tk_rect2i bounds = wui_tk_rect2i_make(0, 0, WIDTH, HEIGHT);
    assert(wui_tk_scene_reset(&scene, wui_tk_rect2f_make(0, 0, WIDTH, HEIGHT)) == WUI_TK_OK);
    assert(wui_tk_scene_add_text_run_px(&scene, bounds, text, &style) == WUI_TK_OK);
    for (size_t i = 0; i < WIDTH * HEIGHT; i++) pixels[i] = 0xff000000;
    wui_tk_render_scene_cpu_clipped(&scene, fonts, NULL, pixels, WIDTH, HEIGHT, WIDTH, bounds);
    wui_tk_scene_destroy(&scene);
}

/* A stroke split evenly between two columns has more partial coverage
 * than one concentrated in a single column. Black and white both score zero. */
static uint64_t partial_coverage(const uint32_t *pixels)
{
    uint64_t sum = 0;
    for (size_t i = 0; i < WIDTH * HEIGHT; i++) {
        unsigned a = pixels[i] & 255u;
        sum += a * (255u - a);
    }
    return sum;
}

int main(void)
{
    wui_tk_font_session *fonts = NULL;
    assert(wui_tk_font_new_session(&fonts) == WUI_TK_OK);
    const struct { const char *family; float size; } cases[] = {
        { "sans-serif", 14 }, { "monospace", 14 },
        { "sans-serif", WSAP_DEFAULT_UI_FONT_SIZE },
        { "monospace", WSAP_DEFAULT_BUFFER_FONT_SIZE },
    };
    const float scales[] = { 1.0f, 1.25f, 2.0f, 1.0f };
    uint32_t plain[WIDTH * HEIGHT], aligned[WIDTH * HEIGHT];
    float before[sizeof(sample)], after[sizeof(sample)];
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
        for (size_t j = 0; j < sizeof(scales) / sizeof(*scales); j++) {
            draw(fonts, cases[i].family, cases[i].size, scales[j], WUI_TK_FONT_HINT_NONE, plain, before);
            draw(fonts, cases[i].family, cases[i].size, scales[j], WUI_TK_FONT_HINT_AUTO, aligned, after);
            assert(memcmp(before, after, sizeof(before)) == 0);
            assert(partial_coverage(aligned) > 0);
            if (scales[j] == 1.0f) {
                assert(partial_coverage(aligned) < partial_coverage(plain));
            } else {
                assert(memcmp(plain, aligned, sizeof(plain)) == 0);
            }
        }
    }
    wui_tk_font_done_session(fonts);
    return 0;
}
