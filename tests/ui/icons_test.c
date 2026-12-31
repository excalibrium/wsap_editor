#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/stat.h>
#endif
#include <wui_tk/widgets.h>

#include "ide/icon_pack.h"
#include "editor/syntax.h"
#include "ui/icons/icons.h"
#include "ui/theme/theme.h"
#include "../test_support.h"

static void test_builtin_icons(wsap_icon_cache *cache, uint32_t scale)
{
    wui_tk_color tint = wui_tk_rgba(231, 112, 29, 192);
    for (int id = 0; id < WSAP_ICON_COUNT; ++id) {
        bool compact = id == WSAP_ICON_CHEVRON_DOWN_SMALL || id == WSAP_ICON_CHEVRON_RIGHT_SMALL ||
                       id == WSAP_ICON_LIGHTBULB;
        uint32_t size = (compact ? 12u : 16u) * scale;
        wui_tk_image_ref image = {0};
        assert(wsap_icon_cache_get(cache, id, tint, size, &image));
        assert(image.pixels && image.size.x == (int32_t)size && image.size.y == (int32_t)size);

        wui_tk_color ink = {0};
        for (uint32_t i = 0; i < size * size; ++i) {
            wui_tk_color p = wui_tk_color_from_argb32(image.pixels[i]);
            assert(p.r <= p.a && p.g <= p.a && p.b <= p.a);
            if (p.a > ink.a) ink = p;
        }
        assert(ink.a > 64 && ink.r > ink.g && ink.g > ink.b);

        wui_tk_image_ref hit = {0};
        assert(wsap_icon_cache_get(cache, id, tint, size, &hit));
        assert(hit.pixels == image.pixels && hit.gen == image.gen);
    }
}

static void count_click(wui_tk_button *button, void *userdata)
{
    (void)button;
    ++*(int *)userdata;
}

static void test_file_types(void)
{
    static const struct { const char *path; wsap_icon_id id; } cases[] = {
        { "src/provider.py", WSAP_ICON_FILE_PYTHON },
        { "project/README.MD", WSAP_ICON_FILE_MARKDOWN },
        { "notes.ipynb", WSAP_ICON_FILE_NOTEBOOK },
        { "data.csv", WSAP_ICON_FILE_TABLE },
        { "data.tsv", WSAP_ICON_FILE_TABLE },
        { "raw.parquet", WSAP_ICON_FILE_TABLE },
        { ".gitignore", WSAP_ICON_FILE_GIT },
        { "Cargo.lock", WSAP_ICON_FILE_LOCK },
        { "Makefile", WSAP_ICON_FILE_CONFIG },
        { "lib.rs", WSAP_ICON_FILE_GEAR },
        { "api.h", WSAP_ICON_FILE_CODE },
        { "main.go", WSAP_ICON_FILE_CODE },
        { "app.rb", WSAP_ICON_FILE_CODE },
        { "index.js", WSAP_ICON_FILE_BRACKETS },
        { "app.ts", WSAP_ICON_FILE_BRACKETS },
        { "page.html", WSAP_ICON_FILE_HTML },
        { "style.css", WSAP_ICON_FILE_HASH },
        { "run.sh", WSAP_ICON_FILE_TERMINAL },
        { "config.json", WSAP_ICON_FILE_BRACES },
        { "schema.sql", WSAP_ICON_FILE_DB },
        { "LICENSE", WSAP_ICON_FILE_TEXT },
        { "logo.png", WSAP_ICON_FILE_IMAGE },
        { "bundle.tar.gz", WSAP_ICON_FILE_ARCHIVE },
        { "unknown", WSAP_ICON_FILE },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        wsap_icon_id id;
        wsap_icon_for_file(NULL, cases[i].path, &id, NULL);
        assert(id == cases[i].id);
    }
}

static void test_symbol_kinds(void)
{
    static const struct { uint8_t kind; wsap_icon_id id; enum wsap_tok_kind token; } cases[] = {
        { WSAP_SYM_FUNCTION, WSAP_ICON_SYMBOL_METHOD, WSAP_TOK_FUNCTION },
        { WSAP_SYM_CLASS, WSAP_ICON_SYMBOL_CLASS, WSAP_TOK_TYPE },
        { WSAP_SYM_HEADING, WSAP_ICON_FILE_HASH, WSAP_TOK_HEADING },
        { WSAP_SYM_FIELD, WSAP_ICON_SYMBOL_FIELD, WSAP_TOK_FIELD },
        { WSAP_SYM_ENUM_MEMBER, WSAP_ICON_SYMBOL_ENUM_MEMBER, WSAP_TOK_CONSTANT },
        { UINT8_MAX, WSAP_ICON_SYMBOL_VARIABLE, WSAP_TOK_VARIABLE },
    };
    const wsap_theme *theme = wsap_theme_at(0);
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        wsap_icon_id id;
        wui_tk_color color;
        wsap_icon_for_symbol(theme, cases[i].kind, &id, &color);
        assert(id == cases[i].id && wui_tk_color_eq(color, theme->tok[cases[i].token]));
    }
}

static void test_button(wsap_icon_cache *cache)
{
    wui_tk_css_sheet sheet = {0};
    assert(wsap_theme_build_css(wsap_theme_at(0), "sans-serif", 14, &sheet));
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_sheet(&surface, &sheet);
    wui_tk_widget *root = wui_tk_row_new(NULL);
    wui_tk_button *button = wui_tk_button_new(root, "Search");
    wui_tk_widget *widget = wui_tk_button_widget(button);
    wui_tk_widget_set_class(widget, "ide-icon-btn");
    int clicks = 0;
    wui_tk_button_on_click(button, count_click, &clicks);
    wsap_icon_set_button(cache, button, WSAP_ICON_SEARCH);
    assert(strcmp(wui_tk_widget_tooltip(widget), "Search") == 0);
    assert(wui_tk_surface_set_root(&surface, root));
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(128, 128));

    const float scales[] = {1, 1.25f, 1.5f, 2, 1};
    for (size_t i = 0; i < sizeof(scales) / sizeof(scales[0]); ++i) {
        wui_tk_surface_set_scale(&surface, (wui_tk_css_scale_ctx){ .dpi_scale = scales[i] });
        wui_tk_scene scene = {0};
        assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
        assert(scene.cpu_image_count == 1);
        int size = wui_tk_px(scales[i], 16);
        wui_tk_image_ref mask;
        assert(wsap_icon_cache_get(cache, WSAP_ICON_SEARCH, wui_tk_rgb(255, 255, 255), size, &mask));
        assert(scene.cpu_images[0].pixels == mask.pixels && scene.cpu_images[0].gen == mask.gen);
        wui_tk_rect2i box = wui_tk_widget_bounds(widget);
        bool painted = false;
        for (uint32_t j = 0; j < scene.op_count; ++j) {
            const wui_tk_scene_op *op = &scene.ops[j];
            if (!wui_tk_scene_op_cpu_image(&scene, op)) continue;
            assert(!(op->flags & WUI_TK_OP_FLAG_IMAGE_LINEAR));
            assert(wui_tk_color_to_argb32(op->color0) == wui_tk_color_to_argb32(widget->style.text_color));
            assert(op->bounds_px.width == size && op->bounds_px.height == size);
            assert(abs(2 * (op->bounds_px.x - box.x) + size - box.width) <= 1);
            assert(abs(2 * (op->bounds_px.y - box.y) + size - box.height) <= 1);
            painted = true;
        }
        assert(painted);
        wui_tk_scene_destroy(&scene);
    }

    /* Changing the image keeps the original button's label, tooltip and bindings. */
    wui_tk_widget_set_tooltip(widget, "Find in project");
    wsap_icon_set_button(cache, button, WSAP_ICON_CHEVRON_RIGHT);
    assert(strcmp(wui_tk_button_text(button), "Search") == 0);
    assert(strcmp(wui_tk_widget_tooltip(widget), "Find in project") == 0);
    wui_tk_scene scene = {0};
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    wui_tk_image_ref chevron;
    assert(wsap_icon_cache_get(cache, WSAP_ICON_CHEVRON_RIGHT, wui_tk_rgb(255, 255, 255), 16, &chevron));
    assert(scene.cpu_image_count == 1 && scene.cpu_images[0].pixels == chevron.pixels);
    assert(!widget->style.bg_color.a && !widget->style.border_color.a);
    uint32_t idle_ops = scene.op_count;
    wui_tk_surface_tick(&surface, 1000);
    wui_tk_ui_event move = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_MOTION,
        .pos = { widget->bounds.x + 5, widget->bounds.y + 5 },
    }, 1000);
    wui_tk_surface_dispatch(&surface, &move);
    wui_tk_surface_prepare(&surface);
    wui_tk_surface_tick(&surface, 1200);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(widget->style.bg_color.a && scene.op_count > idle_ops);
    assert(scene.cpu_image_count == 1 && scene.cpu_images[0].pixels == chevron.pixels);
    uint32_t hover_ops = scene.op_count;
    wui_tk_ui_event tab = wui_tk_ui_event_key((wui_tk_key_event){
        .key = WUI_TK_UI_KEY_TAB, .action = WUI_TK_UI_KEY_PRESS,
    }, 1201);
    assert(wui_tk_surface_dispatch(&surface, &tab));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(wui_tk_widget_style_pseudo(widget) & WUI_TK_CSS_PSEUDO_FOCUS_VISIBLE);
    assert(scene.op_count > hover_ops);
    wui_tk_ui_event enter = wui_tk_ui_event_key((wui_tk_key_event){
        .key = WUI_TK_UI_KEY_ENTER, .action = WUI_TK_UI_KEY_PRESS,
    }, 1202);
    assert(wui_tk_surface_dispatch(&surface, &enter));
    assert(clicks == 1);
    wsap_icon_set_button(cache, button, WSAP_ICON_NONE);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(scene.cpu_image_count == 0);
    wui_tk_scene_destroy(&scene);
    wui_tk_surface_destroy(&surface);
    wui_tk_widget_destroy(root);
    wui_tk_css_sheet_destroy(&sheet);
}

static void test_slot_scale(wsap_icon_cache *cache, const char *pack_path)
{
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_widget *root = wui_tk_row_new(NULL);
    wsap_icon_add_file(cache, NULL, root, "main.c", 14, "ide-tree-icon-slot");
    assert(wui_tk_surface_set_root(&surface, root));
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(128, 128));

    /* Moving between displays must resize existing slots without rebuilding the tree. */
    const float scales[] = {1.0f, 1.25f, 2.0f, 1.0f};
    for (size_t i = 0; i < sizeof(scales) / sizeof(scales[0]); ++i) {
        wui_tk_surface_set_scale(&surface, (wui_tk_css_scale_ctx){ .dpi_scale = scales[i] });
        wui_tk_scene scene = {0};
        assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
        int size = wui_tk_px(scales[i], 16);
        assert(scene.cpu_image_count == 1);
        assert(scene.cpu_images[0].size.x == size && scene.cpu_images[0].size.y == size);
        if (pack_path) {
            wui_tk_image_ref packed = {0};
            assert(wsap_icon_cache_get_path(cache, pack_path, wui_tk_rgb(160, 168, 180), size, &packed));
            assert(scene.cpu_images[0].pixels == packed.pixels);
        }
        bool painted = false;
        for (uint32_t j = 0; j < scene.op_count; ++j) {
            const wui_tk_scene_op *op = &scene.ops[j];
            if (!wui_tk_scene_op_cpu_image(&scene, op)) continue;
            assert(op->bounds_px.width == size && op->bounds_px.height == size);
            painted = true;
        }
        assert(painted);
        wui_tk_scene_destroy(&scene);
    }
    wui_tk_surface_destroy(&surface);
    wui_tk_widget_destroy(root);
}

static void test_pack_icon(wsap_icon_cache *cache)
{
    char dir[PATH_MAX], path[PATH_MAX];
    test_temp_dir_create(dir, sizeof(dir), "wsap-icons");
    test_path_join(path, sizeof(path), dir, "folder.svg");
    test_write_string(path,
        "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 16 8\">"
        "<rect width=\"16\" height=\"4\" fill=\"currentColor\"/></svg>");

    wui_tk_image_ref image = {0};
    assert(wsap_icon_cache_get_path(cache, path, wui_tk_rgb(255, 0, 0), 16, &image));
    /* The top half of a centered 2:1 icon covers rows 4 through 7, not 8 through 11. */
    assert(image.pixels[2 * 16 + 8] == 0);
    assert(image.pixels[6 * 16 + 8] == 0xffff0000u);
    assert(image.pixels[10 * 16 + 8] == 0);

    /* A theme's translucent currentColor affects only the requested paint.
     * The SVG's own opacity multiplies it, and fixed colors stay unchanged. */
    char mixed[PATH_MAX];
    test_path_join(mixed, sizeof(mixed), dir, "mixed.svg");
    test_write_string(mixed,
        "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 16 16\">"
        "<rect width=\"8\" height=\"8\" fill=\"currentColor\"/>"
        "<rect y=\"8\" width=\"8\" height=\"8\" fill=\"currentcolor\" fill-opacity=\"0.5\"/>"
        "<rect x=\"8\" width=\"8\" height=\"16\" fill=\"#0000ff\"/></svg>");
    for (int scale = 1; scale <= 2; ++scale) {
        int size = 16 * scale;
        wui_tk_color tint = wui_tk_rgba(255, 0, 0, 128);
        assert(wsap_icon_cache_get_path(cache, mixed, tint, size, &image));
        assert(image.pixels[(4 * size + 4) * scale] == 0x80800000u);
        assert(image.pixels[(12 * size + 4) * scale] == 0x40400000u);
        assert(image.pixels[(4 * size + 12) * scale] == 0xff0000ffu);
    }

#if defined(__APPLE__) && !defined(WSAP_HAS_RSVG)
    /* A hex-shaped gradient ID is a reference, not a color literal. */
    char gradient[PATH_MAX];
    test_path_join(gradient, sizeof(gradient), dir, "gradient.svg");
    test_write_string(gradient,
        "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 16 16'>"
        "<defs><linearGradient id='ffff0080'>"
        "<stop offset='0%' stop-color='#ffffff80' stop-opacity='0.5'/>"
        "<stop offset='100%' stop-color='#ffffff40'/></linearGradient></defs>"
        "<rect width='16' height='16' fill='url(#ffff0080)'/></svg>");
    assert(wsap_icon_cache_get_path(cache, gradient, wui_tk_rgb(0, 0, 0), 16, &image));
    assert(image.pixels[8 * 16 + 8] == 0x40404040u);
    test_path_join(gradient, sizeof(gradient), dir, "integer-alpha.svg");
    test_write_string(gradient,
        "<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 16 16'>"
        "<defs><linearGradient id='fade'>"
        "<stop offset='25%' stop-color='rgba(255,255,255,0)'/>"
        "<stop offset='75%' stop-color='rgba(255,255,255,1)'/></linearGradient></defs>"
        "<rect width='16' height='16' fill='url(#fade)'/></svg>");
    assert(wsap_icon_cache_get_path(cache, gradient, wui_tk_rgb(0, 0, 0), 16, &image));
    assert(image.pixels[8 * 16 + 1] == 0u);
    assert(image.pixels[8 * 16 + 14] == 0xffffffffu);
#endif

    char theme[PATH_MAX];
    test_path_join(theme, sizeof(theme), dir, "icons.json");
    test_write_string(theme,
        "{\"iconDefinitions\":{\"_c\":{\"iconPath\":\"./folder.svg\"}},"
        "\"fileExtensions\":{\"c\":\"_c\"}}");
    wsap_icon_pack *pack = wsap_icon_pack_load(theme, true);
    assert(pack);
    wsap_icon_cache_set_pack(cache, pack);
    test_slot_scale(cache, path);
    wsap_icon_cache_set_pack(cache, NULL);
    wsap_icon_pack_destroy(pack);

    test_path_join(path, sizeof(path), dir, "bad.svg");
    test_write_string(path, "not an SVG");
    assert(!wsap_icon_cache_get_path(cache, path, wui_tk_rgb(255, 0, 0), 16, &image));
    /* Directories and FIFOs must be rejected without blocking. */
    assert(!wsap_icon_cache_get_path(cache, dir, wui_tk_rgb(255, 0, 0), 16, &image));
#ifndef _WIN32
    char fifo[PATH_MAX];
    test_path_join(fifo, sizeof(fifo), dir, "pipe.svg");
    assert(mkfifo(fifo, 0600) == 0);
    assert(!wsap_icon_cache_get_path(cache, fifo, wui_tk_rgb(255, 0, 0), 16, &image));
#endif
    /* Out-of-range sizes must be rejected immediately without caching or disk reads. */
    assert(!wsap_icon_cache_get_path(cache, path, wui_tk_rgb(255, 0, 0), 0, &image));
    assert(!wsap_icon_cache_get_path(cache, path, wui_tk_rgb(255, 0, 0), 4097, &image));
    test_temp_dir_remove(dir);
}

int main(void)
{
    wsap_icon_cache *cache = wsap_icon_cache_create();
    assert(cache);
    test_builtin_icons(cache, 1);
    test_builtin_icons(cache, 2);
    test_file_types();
    test_symbol_kinds();
    test_button(cache);
    test_slot_scale(cache, NULL);
    wui_tk_image_ref image = {0};
    wui_tk_color tint = wui_tk_rgba(255, 0, 0, 0);
    assert(!wsap_icon_cache_get(cache, WSAP_ICON_NONE, tint, 16, &image));
    assert(!wsap_icon_cache_get(cache, WSAP_ICON_COUNT, tint, 16, &image));
    assert(wsap_icon_cache_get(cache, WSAP_ICON_FILE, tint, 16, &image));
    for (size_t i = 0; i < 16 * 16; ++i) assert(image.pixels[i] == 0);
    assert(!wsap_icon_cache_get(cache, WSAP_ICON_FILE, tint, 4097, &image));
    test_pack_icon(cache);
    wsap_icon_cache_destroy(cache);
    return 0;
}
