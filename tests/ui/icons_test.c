#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <wui_tk/widgets.h>

#include "ide/icon_pack.h"
#include "ui/icons.h"
#include "../test_support.h"

static void test_tree_icons(wsap_icon_cache *cache, uint32_t scale)
{
    wui_tk_color tint = wui_tk_rgba(231, 112, 29, 192);
    for (int id = 0; id < WSAP_ICON_COUNT; ++id) {
        bool chevron = id == WSAP_ICON_CHEVRON_DOWN || id == WSAP_ICON_CHEVRON_RIGHT;
        uint32_t size = (chevron ? 12u : 16u) * scale;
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
    test_temp_dir_remove(dir);
}

int main(void)
{
    wsap_icon_cache *cache = wsap_icon_cache_create();
    assert(cache);
    test_tree_icons(cache, 1);
    test_tree_icons(cache, 2);
    test_slot_scale(cache, NULL);
    wui_tk_image_ref image = {0};
    wui_tk_color tint = wui_tk_rgba(255, 0, 0, 0);
    assert(wsap_icon_cache_get(cache, WSAP_ICON_FILE, tint, 16, &image));
    for (size_t i = 0; i < 16 * 16; ++i) assert(image.pixels[i] == 0);
    assert(!wsap_icon_cache_get(cache, WSAP_ICON_FILE, tint, 4097, &image));
    test_pack_icon(cache);
    wsap_icon_cache_destroy(cache);
    return 0;
}
