#ifdef NDEBUG
#undef NDEBUG
#endif

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <wui_tk/font.h>
#include <wui_tk/render.h>
#include <wui_tk/scene.h>

#include "ide/settings.h"

enum { WIDTH = 480, HEIGHT = 48 };
static const char sample[] = "HIMN  HHHH  ilmn";
static const float scales[] = { 1.0f, 1.25f, 2.0f, 1.0f };

enum expectation { SAME_CARETS, SHARPER, SAME_PIXELS };

static void draw(wui_tk_font_session *fonts, const char *family, float size, float scale,
                 wui_tk_font_hint_style hinting, wui_tk_font_aa_mode aa,
                 uint32_t *pixels, float *carets)
{
    wui_tk_font_settings settings = { .hinting = hinting, .antialias = aa };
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

struct coverage {
    uint64_t ink, partial, color;
};

/* A stroke split across columns has more partial coverage than a stroke
 * concentrated in one column. Count only differences between LCD channels
 * as color, so black, white and intermediate grays all contribute zero. */
static struct coverage measure(const uint32_t *pixels)
{
    struct coverage result = { 0 };
    for (size_t i = 0; i < WIDTH * HEIGHT; i++) {
        unsigned r = (pixels[i] >> 16) & 255u;
        unsigned g = (pixels[i] >> 8) & 255u;
        unsigned b = pixels[i] & 255u;
        unsigned a = (54 * r + 183 * g + 19 * b + 128) >> 8;
        result.ink += a;
        result.partial += a * (255u - a);
        result.color += (r > g ? r - g : g - r) + (b > g ? b - g : g - b);
    }
    return result;
}

static void check_alignment(wui_tk_font_session *fonts, const char *family, float size,
                            float scale, wui_tk_font_aa_mode aa, enum expectation expected)
{
    uint32_t plain[WIDTH * HEIGHT], aligned[WIDTH * HEIGHT];
    float before[sizeof(sample)], after[sizeof(sample)];
    draw(fonts, family, size, scale, WUI_TK_FONT_HINT_NONE, aa, plain, before);
    draw(fonts, family, size, scale, WUI_TK_FONT_HINT_AUTO, aa, aligned, after);
    assert(memcmp(before, after, sizeof(before)) == 0);
    struct coverage a = measure(plain), b = measure(aligned);
    assert(a.ink && b.ink);
    if (expected == SAME_CARETS) return;
    assert(b.partial > 0);
    if (expected == SAME_PIXELS) {
        assert(memcmp(plain, aligned, sizeof(plain)) == 0);
    } else {
        assert(b.partial < a.partial);
        assert(b.ink * 4 > a.ink * 3 && b.ink * 2 < a.ink * 3);
        if (aa == WUI_TK_FONT_AA_RGB || aa == WUI_TK_FONT_AA_BGR) {
            assert(b.color > 0 && b.color < a.color);
        } else if (aa == WUI_TK_FONT_AA_GRAYSCALE) {
            assert(!a.color && !b.color);
        }
    }
}

static bool supports_lcd(void)
{
    wui_tk_font_raster_modes modes;
    assert(wui_tk_font_get_raster_modes(&modes) == WUI_TK_OK);
    for (const wui_tk_enum_name *m = modes.antialias; m->name; m++) {
        if (m->value == WUI_TK_FONT_AA_RGB) return true;
    }
    return false;
}

static void check_noto(wui_tk_font_session *fonts)
{
    wui_tk_font_family_list *list = NULL;
    assert(wui_tk_font_new_family_list(fonts, &list) == WUI_TK_OK);
    for (size_t i = 0; i < list->count; i++) {
        const char *family = list->names[i];
        if (strcmp(family, "Noto Sans") && strcmp(family, "Noto Sans Mono")) continue;
        for (size_t j = 0; j < sizeof(scales) / sizeof(*scales); j++) {
            check_alignment(fonts, family, 10, scales[j], WUI_TK_FONT_AA_GRAYSCALE, SHARPER);
        }
        check_alignment(fonts, family, 10, 1, WUI_TK_FONT_AA_RGB, SHARPER);
        check_alignment(fonts, family, 10, 1, WUI_TK_FONT_AA_BGR, SHARPER);
    }
    wui_tk_font_done_family_list(list);
}

int main(void)
{
    wui_tk_font_session *fonts = NULL;
    assert(wui_tk_font_new_session(&fonts) == WUI_TK_OK);
    bool lcd = supports_lcd();
    const struct { const char *family; float size; } cases[] = {
        { "sans-serif", 14 }, { "monospace", 14 },
        { "sans-serif", WSAP_DEFAULT_UI_FONT_SIZE },
        { "monospace", WSAP_DEFAULT_BUFFER_FONT_SIZE },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
        for (size_t j = 0; j < sizeof(scales) / sizeof(*scales); j++) {
            /* Core Text aligns stems only at 1x. FreeType follows the resolved family. */
            enum expectation expected = lcd ? SAME_CARETS : (scales[j] == 1 ? SHARPER : SAME_PIXELS);
            check_alignment(fonts, cases[i].family, cases[i].size, scales[j],
                            WUI_TK_FONT_AA_AUTO, expected);
        }
    }
    if (lcd) check_noto(fonts);
    wui_tk_font_done_session(fonts);
    return 0;
}
