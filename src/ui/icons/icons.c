#define _POSIX_C_SOURCE 200809L

#include "ui/icons/icons.h"
#include "ui/icons/raster.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#ifdef WSAP_HAS_RSVG
#include <cairo.h>
#include <librsvg/rsvg.h>
#elif defined(WSAP_HAS_LUNASVG)
#include "ide/svg.h"
#endif

#include <wui_tk/dpi.h>
#include <wui_tk/widgets.h>

#include "codicons.h"

#include "editor/syntax.h"
#include "ide/icon_pack.h"
#include "ide/viewers.h"
#include "platform/path.h"
#include "ui/theme/theme.h"

typedef struct icon_cache_entry {
    struct icon_cache_entry *next;
    uint32_t argb_key;
    uint32_t size_px;
    uint32_t *pixels;
    uint64_t gen;
} icon_cache_entry;

typedef struct icon_path_entry {
    char *path;
    uint32_t argb_key;
    uint32_t size_px;
    uint32_t *pixels;
    uint64_t gen;
} icon_path_entry;

/* Buttons using the same icon share their paint callback and cache binding.
 * Keep widget userdata and destroy observers available for click handlers. */
typedef struct icon_button {
    wui_tk_widget_ops ops;
    const wui_tk_widget_ops *base;
    wsap_icon_cache *cache;
    wsap_icon_id id;
} icon_button;

struct wsap_icon_cache {
    icon_cache_entry *entries[WSAP_ICON_COUNT];
    icon_button buttons[WSAP_ICON_COUNT];
    icon_button modified_close;
    wui_tk_color modified_color;
    icon_path_entry *path_entries;
    size_t path_count;
    size_t path_cap;
    const wsap_icon_pack *pack;
    uint64_t next_gen;
};

/* The toolkit icon supplies the automatic tooltip and serves as the
 * fallback on systems without an SVG renderer. */
static const struct {
    const char *svg;
    wui_tk_svg_icon_id fallback;
} icons[WSAP_ICON_COUNT] = {
    [WSAP_ICON_CHEVRON_RIGHT] = { svg_chevron_right, WUI_TK_SVG_CHEVRON_RIGHT },
    [WSAP_ICON_CHEVRON_DOWN] = { svg_chevron_down, WUI_TK_SVG_CHEVRON_DOWN },
    [WSAP_ICON_FOLDER] = { svg_folder, WUI_TK_SVG_FOLDER },
    [WSAP_ICON_FOLDER_OPEN] = { svg_folder_opened, WUI_TK_SVG_FOLDER },
    [WSAP_ICON_FILE] = { svg_file, WUI_TK_SVG_FILE },
    [WSAP_ICON_FILE_CODE] = { svg_file_code, WUI_TK_SVG_FILE },
    [WSAP_ICON_FILE_PYTHON] = { svg_python, WUI_TK_SVG_FILE },
    [WSAP_ICON_FILE_BRACKETS] = { svg_symbol_array, WUI_TK_SVG_FILE },
    [WSAP_ICON_FILE_HTML] = { svg_code, WUI_TK_SVG_FILE },
    [WSAP_ICON_FILE_HASH] = { svg_symbol_numeric, WUI_TK_SVG_FILE },
    [WSAP_ICON_FILE_TERMINAL] = { svg_terminal, WUI_TK_SVG_TERMINAL },
    [WSAP_ICON_FILE_TEXT] = { svg_file_text, WUI_TK_SVG_FILE },
    [WSAP_ICON_FILE_BRACES] = { svg_json, WUI_TK_SVG_FILE },
    [WSAP_ICON_FILE_IMAGE] = { svg_file_media, WUI_TK_SVG_FILE },
    [WSAP_ICON_FILE_DB] = { svg_database, WUI_TK_SVG_FILE },
    [WSAP_ICON_FILE_GIT] = { svg_git_branch, WUI_TK_SVG_GIT },
    [WSAP_ICON_DIFF] = { svg_diff, WUI_TK_SVG_GIT },
    [WSAP_ICON_FILE_LOCK] = { svg_lock, WUI_TK_SVG_FILE },
    [WSAP_ICON_FILE_CONFIG] = { svg_settings, WUI_TK_SVG_SETTINGS },
    [WSAP_ICON_FILE_ARCHIVE] = { svg_file_zip, WUI_TK_SVG_FILE },
    [WSAP_ICON_FILE_GEAR] = { svg_gear, WUI_TK_SVG_SETTINGS },
    [WSAP_ICON_FILE_MARKDOWN] = { svg_markdown, WUI_TK_SVG_FILE },
    [WSAP_ICON_FILE_NOTEBOOK] = { svg_notebook, WUI_TK_SVG_FILE },
    [WSAP_ICON_FILE_TABLE] = { svg_table, WUI_TK_SVG_FILE },
    [WSAP_ICON_DIAGNOSTICS] = { svg_warning, WUI_TK_SVG_WARNING },
    [WSAP_ICON_FILE_PLUS] = { svg_new_file, WUI_TK_SVG_FILE_PLUS },
    [WSAP_ICON_FOLDER_PLUS] = { svg_new_folder, WUI_TK_SVG_FOLDER_PLUS },
    [WSAP_ICON_FOLDER_MINUS] = { svg_close_folder, WUI_TK_SVG_FOLDER_MINUS },
    [WSAP_ICON_REFRESH] = { svg_refresh, WUI_TK_SVG_REFRESH },
    [WSAP_ICON_COLLAPSE] = { svg_collapse_all, WUI_TK_SVG_COLLAPSE },
    [WSAP_ICON_EXPAND] = { svg_expand_all, WUI_TK_SVG_EXPAND },
    [WSAP_ICON_CLOSE] = { svg_close, WUI_TK_SVG_CLOSE },
    [WSAP_ICON_PLUS] = { svg_add, WUI_TK_SVG_PLUS },
    [WSAP_ICON_MINUS] = { svg_remove, WUI_TK_SVG_MINUS },
    [WSAP_ICON_SIDEBAR] = { svg_layout_sidebar_left, WUI_TK_SVG_SIDEBAR },
    [WSAP_ICON_SIDEBAR_OFF] = { svg_layout_sidebar_left_off, WUI_TK_SVG_SIDEBAR },
    [WSAP_ICON_KEYMAP] = { svg_record_keys, WUI_TK_SVG_SETTINGS },
    [WSAP_ICON_PINNED] = { svg_pinned, WUI_TK_SVG_NONE },
    [WSAP_ICON_PALETTE] = { svg_list_selection, WUI_TK_SVG_PALETTE },
    [WSAP_ICON_MINIMIZE] = { svg_chrome_minimize, WUI_TK_SVG_MINIMIZE },
    [WSAP_ICON_MAXIMIZE] = { svg_chrome_maximize, WUI_TK_SVG_MAXIMIZE },
    [WSAP_ICON_RESTORE] = { svg_chrome_restore, WUI_TK_SVG_RESTORE },
    [WSAP_ICON_ARROW_UP] = { svg_arrow_up, WUI_TK_SVG_ARROW_UP },
    [WSAP_ICON_ARROW_DOWN] = { svg_arrow_down, WUI_TK_SVG_ARROW_DOWN },
    [WSAP_ICON_DEBUG] = { svg_bug, WUI_TK_SVG_DEBUG },
    [WSAP_ICON_PLAY] = { svg_play, WUI_TK_SVG_PLAY },
    [WSAP_ICON_CONTINUE] = { svg_debug_continue, WUI_TK_SVG_CONTINUE },
    [WSAP_ICON_PAUSE] = { svg_debug_pause, WUI_TK_SVG_PAUSE },
    [WSAP_ICON_STOP] = { svg_debug_stop, WUI_TK_SVG_STOP },
    [WSAP_ICON_STEP_OVER] = { svg_debug_step_over, WUI_TK_SVG_STEP_OVER },
    [WSAP_ICON_STEP_INTO] = { svg_debug_step_into, WUI_TK_SVG_STEP_INTO },
    [WSAP_ICON_STEP_OUT] = { svg_debug_step_out, WUI_TK_SVG_STEP_OUT },
    [WSAP_ICON_RESTART] = { svg_debug_restart, WUI_TK_SVG_RESTART },
    [WSAP_ICON_SEARCH] = { svg_search, WUI_TK_SVG_SEARCH },
    [WSAP_ICON_FILTER] = { svg_filter, WUI_TK_SVG_FILTER },
    [WSAP_ICON_EDIT] = { svg_edit, WUI_TK_SVG_EDIT },
    [WSAP_ICON_TRASH] = { svg_trash, WUI_TK_SVG_TRASH },
    [WSAP_ICON_SPLIT] = { svg_split_horizontal, WUI_TK_SVG_SPLIT },
    [WSAP_ICON_OUTLINE] = { svg_list_tree, WUI_TK_SVG_OUTLINE },
    [WSAP_ICON_MENU] = { svg_menu, WUI_TK_SVG_MENU },
    [WSAP_ICON_ROOTS] = { svg_root_folder, WUI_TK_SVG_FOLDER },
    [WSAP_ICON_CONSOLE] = { svg_debug_console, WUI_TK_SVG_TERMINAL },
    [WSAP_ICON_PROBLEMS] = { svg_error, WUI_TK_SVG_WARNING },
    [WSAP_ICON_CALL_HIERARCHY] = { svg_type_hierarchy, WUI_TK_SVG_OUTLINE },
    [WSAP_ICON_OPEN_IN_TAB] = { svg_open_in_window, WUI_TK_SVG_EXPAND },
    [WSAP_ICON_CASE_SENSITIVE] = { svg_case_sensitive, WUI_TK_SVG_NONE },
    [WSAP_ICON_WHOLE_WORD] = { svg_whole_word, WUI_TK_SVG_NONE },
    [WSAP_ICON_REGEX] = { svg_regex, WUI_TK_SVG_NONE },
    [WSAP_ICON_ARROW_LEFT] = { svg_arrow_left, WUI_TK_SVG_ARROW_UP },
    [WSAP_ICON_ARROW_RIGHT] = { svg_arrow_right, WUI_TK_SVG_ARROW_DOWN },
    [WSAP_ICON_PANEL] = { svg_layout_panel, WUI_TK_SVG_SIDEBAR },
    [WSAP_ICON_PANEL_OFF] = { svg_layout_panel_off, WUI_TK_SVG_SIDEBAR },
    [WSAP_ICON_RIGHT_SIDEBAR] = { svg_layout_sidebar_right, WUI_TK_SVG_SIDEBAR },
    [WSAP_ICON_RIGHT_SIDEBAR_OFF] = { svg_layout_sidebar_right_off, WUI_TK_SVG_SIDEBAR },
    [WSAP_ICON_CLEAR_ALL] = { svg_clear_all, WUI_TK_SVG_CLOSE },
    [WSAP_ICON_REPLACE_ALL] = { svg_replace_all, WUI_TK_SVG_EDIT },
    [WSAP_ICON_SEARCH_STOP] = { svg_search_stop, WUI_TK_SVG_STOP },
    [WSAP_ICON_EYE] = { svg_eye, WUI_TK_SVG_FILTER },
    [WSAP_ICON_CHECK] = { svg_check, WUI_TK_SVG_CHECK },
    [WSAP_ICON_SOURCE_CONTROL] = { svg_source_control, WUI_TK_SVG_GIT },
    [WSAP_ICON_GIT_FETCH] = { svg_git_fetch, WUI_TK_SVG_REFRESH },
    [WSAP_ICON_GIT_PULL] = { svg_repo_pull, WUI_TK_SVG_ARROW_DOWN },
    [WSAP_ICON_GIT_PUSH] = { svg_repo_push, WUI_TK_SVG_ARROW_UP },
    [WSAP_ICON_GIT_STASH] = { svg_git_stash, WUI_TK_SVG_FOLDER },
    [WSAP_ICON_OPEN_FILE] = { svg_go_to_file, WUI_TK_SVG_FILE },
    [WSAP_ICON_DISCARD] = { svg_discard, WUI_TK_SVG_TRASH },
    [WSAP_ICON_COPY] = { svg_copy, WUI_TK_SVG_FILE },
    [WSAP_ICON_HISTORY] = { svg_history, WUI_TK_SVG_GIT },
    [WSAP_ICON_PRESERVE_CASE] = { svg_preserve_case, WUI_TK_SVG_NONE },
    [WSAP_ICON_SYMBOL_CLASS] = { svg_symbol_class, WUI_TK_SVG_NONE },
    [WSAP_ICON_SYMBOL_CONSTANT] = { svg_symbol_constant, WUI_TK_SVG_NONE },
    [WSAP_ICON_SYMBOL_ENUM] = { svg_symbol_enum, WUI_TK_SVG_NONE },
    [WSAP_ICON_SYMBOL_ENUM_MEMBER] = { svg_symbol_enum_member, WUI_TK_SVG_NONE },
    [WSAP_ICON_SYMBOL_EVENT] = { svg_symbol_event, WUI_TK_SVG_NONE },
    [WSAP_ICON_SYMBOL_FIELD] = { svg_symbol_field, WUI_TK_SVG_NONE },
    [WSAP_ICON_SYMBOL_INTERFACE] = { svg_symbol_interface, WUI_TK_SVG_NONE },
    [WSAP_ICON_SYMBOL_KEYWORD] = { svg_symbol_keyword, WUI_TK_SVG_NONE },
    [WSAP_ICON_SYMBOL_METHOD] = { svg_symbol_method, WUI_TK_SVG_NONE },
    [WSAP_ICON_SYMBOL_NAMESPACE] = { svg_symbol_namespace, WUI_TK_SVG_NONE },
    [WSAP_ICON_SYMBOL_OPERATOR] = { svg_symbol_operator, WUI_TK_SVG_NONE },
    [WSAP_ICON_SYMBOL_PARAMETER] = { svg_symbol_parameter, WUI_TK_SVG_NONE },
    [WSAP_ICON_SYMBOL_PROPERTY] = { svg_symbol_property, WUI_TK_SVG_NONE },
    [WSAP_ICON_SYMBOL_STRING] = { svg_symbol_string, WUI_TK_SVG_NONE },
    [WSAP_ICON_SYMBOL_STRUCTURE] = { svg_symbol_structure, WUI_TK_SVG_NONE },
    [WSAP_ICON_SYMBOL_VARIABLE] = { svg_symbol_variable, WUI_TK_SVG_NONE },
    [WSAP_ICON_BEAKER] = { svg_beaker, WUI_TK_SVG_NONE },
    [WSAP_ICON_PASS_FILLED] = { svg_pass_filled, WUI_TK_SVG_NONE },
    [WSAP_ICON_SKIP] = { svg_skip, WUI_TK_SVG_NONE },
    [WSAP_ICON_LIGHTBULB] = { svg_lightbulb_compact, WUI_TK_SVG_NONE },
    [WSAP_ICON_CHEVRON_RIGHT_SMALL] = { svg_chevron_right_compact, WUI_TK_SVG_CHEVRON_RIGHT },
    [WSAP_ICON_CHEVRON_DOWN_SMALL] = { svg_chevron_down_compact, WUI_TK_SVG_CHEVRON_DOWN },
};

wsap_icon_cache *wsap_icon_cache_create(void)
{
    wsap_icon_cache *cache = calloc(1u, sizeof(*cache));
    if (!cache) {
        return NULL;
    }
    cache->next_gen = 1u;
    return cache;
}

static void clear_path_entries(wsap_icon_cache *cache)
{
    for (size_t i = 0u; i < cache->path_count; i++) {
        free(cache->path_entries[i].path);
        free(cache->path_entries[i].pixels);
    }
    free(cache->path_entries);
    cache->path_entries = NULL;
    cache->path_count = 0u;
    cache->path_cap = 0u;
}

void wsap_icon_cache_set_pack(wsap_icon_cache *cache,
                              const wsap_icon_pack *pack)
{
    if (!cache) {
        return;
    }
    cache->pack = pack;
    clear_path_entries(cache);
}

void wsap_icon_cache_destroy(wsap_icon_cache *cache)
{
    if (!cache) {
        return;
    }
    for (size_t i = 0u; i < WSAP_ICON_COUNT; i++) {
        icon_cache_entry *e = cache->entries[i];
        while (e) {
            icon_cache_entry *next = e->next;
            free(e->pixels);
            free(e);
            e = next;
        }
    }
    clear_path_entries(cache);
    free(cache);
}

#if !defined(WSAP_HAS_RSVG) && !defined(WSAP_HAS_LUNASVG) && !defined(__APPLE__)
/* The toolkit has vertical arrows and a single sidebar symbol. Keep the
 * title controls distinct on builds without an SVG renderer. */
static bool title_ink(wsap_icon_id id, float x, float y)
{
    if (id == WSAP_ICON_SEARCH) {
        float dx = x - 6.5f, dy = y - 6.5f;
        float r2 = dx * dx + dy * dy;
        return (r2 >= 18 && r2 <= 31) ||
               (x + y >= 20 && x + y <= 29 && fabsf(x - y) <= 1);
    }
    if (id == WSAP_ICON_ARROW_LEFT || id == WSAP_ICON_ARROW_RIGHT) {
        if (id == WSAP_ICON_ARROW_RIGHT) x = 16 - x;
        return (x >= 2 && x <= 14 && fabsf(y - 8) <= 0.75f) ||
               (x >= 1 && x <= 7 && fabsf(x - 2 - fabsf(y - 8)) <= 1);
    }
    if (x < 1 || x > 15 || y < 2 || y > 14) return false;
    if (x < 2 || x > 14 || y < 3 || y > 13) return true;
    switch (id) {
    case WSAP_ICON_SIDEBAR: return x < 6;
    case WSAP_ICON_SIDEBAR_OFF: return x >= 5 && x < 6;
    case WSAP_ICON_RIGHT_SIDEBAR: return x >= 10;
    case WSAP_ICON_RIGHT_SIDEBAR_OFF: return x >= 10 && x < 11;
    case WSAP_ICON_PANEL: return y >= 9;
    default: return y >= 9 && y < 10;
    }
}

static uint32_t *title_mask(wsap_icon_id id, uint32_t size)
{
    switch (id) {
    case WSAP_ICON_SEARCH:
    case WSAP_ICON_ARROW_LEFT:
    case WSAP_ICON_ARROW_RIGHT:
    case WSAP_ICON_SIDEBAR:
    case WSAP_ICON_SIDEBAR_OFF:
    case WSAP_ICON_RIGHT_SIDEBAR:
    case WSAP_ICON_RIGHT_SIDEBAR_OFF:
    case WSAP_ICON_PANEL:
    case WSAP_ICON_PANEL_OFF: break;
    default: return NULL;
    }
    uint32_t *mask = malloc((size_t)size * size * sizeof(*mask));
    if (!mask) return NULL;
    unsigned samples = size <= 48 ? 4 : 1;
    float step = 16.0f / (size * samples);
    for (uint32_t y = 0; y < size; ++y) {
        for (uint32_t x = 0; x < size; ++x) {
            unsigned hits = 0;
            for (unsigned j = 0; j < samples; ++j)
                for (unsigned i = 0; i < samples; ++i)
                    hits += title_ink(id, (x * samples + i + 0.5f) * step,
                                     (y * samples + j + 0.5f) * step);
            mask[y * size + x] = (hits * 255u / (samples * samples)) * UINT32_C(0x01010101);
        }
    }
    return mask;
}
#endif

static uint32_t *render_icon(wsap_icon_cache *cache, wsap_icon_id id, wui_tk_color color,
                             uint32_t size_px)
{
    if (wui_tk_color_to_argb32(color) == 0xffffffffu) {
#if !defined(WSAP_HAS_RSVG) && !defined(WSAP_HAS_LUNASVG) && !defined(__APPLE__)
        return title_mask(id, size_px);
#else
        const char *svg = icons[id].svg;
        return wsap_icon_rasterize_svg((const uint8_t *)svg, strlen(svg), size_px);
#endif
    }

    /* The same shape appears in many tints. Rasterize it once at each
     * physical size and cache premultiplied copies for static file icons. */
    wui_tk_image_ref mask;
    if (!wsap_icon_cache_get(cache, id, wui_tk_rgb(255, 255, 255), size_px, &mask))
        return NULL;
    size_t count = (size_t)size_px * size_px;
    uint32_t *pixels = malloc(count * sizeof(*pixels));
    if (!pixels) return NULL;
    for (size_t i = 0; i < count; ++i) {
        uint32_t a = ((mask.pixels[i] >> 24) * color.a + 127u) / 255u;
        uint32_t r = (color.r * a + 127u) / 255u;
        uint32_t g = (color.g * a + 127u) / 255u;
        uint32_t b = (color.b * a + 127u) / 255u;
        pixels[i] = (a << 24) | (r << 16) | (g << 8) | b;
    }
    return pixels;
}

bool wsap_icon_cache_get(wsap_icon_cache *cache,
                         wsap_icon_id id,
                         wui_tk_color color,
                         uint32_t size_px,
                         wui_tk_image_ref *out_ref)
{
    if (!cache || !out_ref || id < 0 || id >= WSAP_ICON_COUNT || !icons[id].svg ||
        !size_px || size_px > 4096u) return false;

    uint32_t key = wui_tk_color_to_argb32(color);
    icon_cache_entry *e = cache->entries[id];
    while (e && (e->argb_key != key || e->size_px != size_px)) e = e->next;
    if (!e) {
        uint32_t *pixels = render_icon(cache, id, color, size_px);
        if (!pixels) return false;
        e = malloc(sizeof(*e));
        if (!e) {
            free(pixels);
            return false;
        }
        *e = (icon_cache_entry){
            .next = cache->entries[id], .argb_key = key, .size_px = size_px,
            .pixels = pixels, .gen = cache->next_gen++,
        };
        cache->entries[id] = e;
    }
    *out_ref = (wui_tk_image_ref){
        .pixels = e->pixels,
        .size = { (int32_t)size_px, (int32_t)size_px },
        .gen = e->gen,
    };
    return true;
}

static wui_tk_rect2i centered_icon(const wui_tk_widget *widget, wsap_icon_id id, wui_tk_rect2i box)
{
    bool compact = id == WSAP_ICON_CHEVRON_DOWN_SMALL || id == WSAP_ICON_CHEVRON_RIGHT_SMALL ||
                   id == WSAP_ICON_LIGHTBULB;
    int32_t size = wui_tk_widget_px(widget, compact ? 12.0f : 16.0f);
    int32_t side = wui_tk_min_i32(size, wui_tk_min_i32(box.width, box.height));
    return (wui_tk_rect2i){
        box.x + (box.width - side + 1) / 2, box.y + (box.height - side + 1) / 2, side, side,
    };
}

bool wsap_icon_paint(wsap_icon_cache *cache, wui_tk_paint_context *paint,
                     wsap_icon_id id, wui_tk_rect2i box, wui_tk_color color)
{
    if (!paint || !cache || wui_tk_rect2i_is_empty(box)) return false;
    if (!color.a) return true;
    wui_tk_rect2i dst = centered_icon(paint->widget, id, box);
    wui_tk_image_ref mask;
    if (!wsap_icon_cache_get(cache, id, wui_tk_rgb(255, 255, 255), dst.width, &mask)) return false;
    wui_tk_cpu_image_options opt = { .tint = color };
    return wui_tk_scene_add_cpu_image_rect_px(paint->scene, dst, &mask, &opt) == WUI_TK_OK;
}

static void paint_icon_button(const wui_tk_widget *widget, wui_tk_paint_context *paint)
{
    const icon_button *icon = WUI_TK_CONTAINER_OF(widget->ops, const icon_button, ops);
    wui_tk_rect2i box = wui_tk_paint_bounds(paint);
    wui_tk_rect2i dst = centered_icon(widget, icon->id, box);
    if (dst.width <= 0) return;
    wui_tk_image_ref mask;
    if (!wsap_icon_cache_get(icon->cache, icon->id, wui_tk_rgb(255, 255, 255), dst.width, &mask)) {
        icon->base->paint_px(widget, paint);
        return;
    }

    /* Idle toolbar buttons have transparent backgrounds and borders. Resolve
     * the rounded box only when the current transition can paint it. */
    const wui_tk_css_style *css = &widget->style;
    bool bordered = false;
    if (((css->has_flags & WUI_TK_CSS_HAS_BG_COLOR) && css->bg_color.a) ||
        ((css->has_flags & WUI_TK_CSS_HAS_BORDER_COLOR) && css->border_color.a)) {
        wui_tk_paint_box_style style = wui_tk_paint_box_style_of(css, &widget->style_scale);
        if (!wui_tk_paint_box(paint, box, &style, NULL)) return;
        bordered = style.border_width && style.border_color.a;
    }
    wui_tk_color fg = css->has_flags & WUI_TK_CSS_HAS_TEXT_COLOR
        ? css->text_color : wui_tk_rgb(255, 255, 255);
    fg = wui_tk_color_opacity(fg, wui_tk_css_effective_opacity(css));
    if (!fg.a) return;
    if (!bordered && (wui_tk_widget_style_pseudo(widget) & WUI_TK_CSS_PSEUDO_FOCUS_VISIBLE)) {
        wui_tk_paint_rect_stroke(paint, box, wui_tk_max_i32(1, wui_tk_widget_px(widget, 1)), fg);
    }

    /* Keep one texel per device pixel. Tint at draw time so a hover
     * transition never allocates a bitmap for each intermediate color. */
    wui_tk_cpu_image_options options = { .tint = fg };
    wui_tk_scene_add_cpu_image_rect_px(paint->scene, dst, &mask, &options);
}

static void paint_modified_close(const wui_tk_widget *widget, wui_tk_paint_context *paint)
{
    if (wui_tk_widget_style_pseudo(widget) & (WUI_TK_CSS_PSEUDO_HOVER |
        WUI_TK_CSS_PSEUDO_ACTIVE | WUI_TK_CSS_PSEUDO_FOCUS_VISIBLE)) {
        paint_icon_button(widget, paint);
        return;
    }
    const icon_button *icon = WUI_TK_CONTAINER_OF(widget->ops, const icon_button, ops);
    wui_tk_color color = wui_tk_color_opacity(icon->cache->modified_color,
                                               wui_tk_css_effective_opacity(&widget->style));
    wui_tk_scene_add_circle_px(paint->scene, wui_tk_rect2i_center(wui_tk_paint_bounds(paint)),
                                wui_tk_widget_px(widget, 3), color, color.a);
}

static void set_button_icon(wsap_icon_cache *cache, wui_tk_button *button, wsap_icon_id id,
                            const wui_tk_color *mark)
{
    wui_tk_widget *widget = wui_tk_button_widget(button);
    if (!widget || wui_tk_widget_is_destroyed(widget)) return;
    bool valid = id >= 0 && id < WSAP_ICON_COUNT;
    wui_tk_button_set_icon(button, valid ? icons[id].fallback : WUI_TK_SVG_NONE);
    const wui_tk_widget_ops *base = widget->ops;
    if (base->paint_px == paint_icon_button || base->paint_px == paint_modified_close)
        base = WUI_TK_CONTAINER_OF(base, const icon_button, ops)->base;
    const wui_tk_widget_ops *ops = base;
    if (valid && cache) {
        icon_button *icon = mark ? &cache->modified_close : &cache->buttons[id];
        if (mark) cache->modified_color = *mark;
        if (!icon->base) {
            /* Keep the toolkit's sizing, keyboard handling, accessibility
             * and action callbacks. Only the icon presentation changes. */
            *icon = (icon_button){ .ops = *base, .base = base, .cache = cache, .id = id };
            icon->ops.paint_px = mark ? paint_modified_close : paint_icon_button;
        }
        ops = &icon->ops;
    }
    if (widget->ops != ops) {
        widget->ops = ops;
        wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    }
}

void wsap_icon_set_button(wsap_icon_cache *cache, wui_tk_button *button, wsap_icon_id id)
{
    set_button_icon(cache, button, id, NULL);
}

void wsap_icon_set_tab_close(wsap_icon_cache *cache, wui_tk_button *button,
                             const wui_tk_color *mark)
{
    set_button_icon(cache, button, WSAP_ICON_CLOSE, mark);
}

wui_tk_button *wsap_icon_label_button(wsap_icon_cache *cache, wui_tk_widget *stack,
                                      wsap_icon_id id, wui_tk_color color,
                                      const char *name, const char *text, wui_tk_label **caption)
{
    wui_tk_button *button = wui_tk_button_new(stack, "");
    wui_tk_widget *target = wui_tk_button_widget(button);
    wui_tk_widget_set_accessible_name(target, name);
    wui_tk_widget_set_tooltip(target, name);

    /* The button owns input and focus. The other layer supplies intrinsic
     * width and ellipsizes its caption without shrinking the icon. */
    wui_tk_widget *content = wui_tk_row_new(stack);
    wui_tk_widget_set_class(content, "ide-action-content");
    wui_tk_widget_set_pointer_transparent(content, true);
    wui_tk_widget_set_accessibility_ignored(content, true);
    wui_tk_image_ref image;
    if (wsap_icon_cache_get(cache, id, color, 16, &image))
        wsap_icon_add_widget(cache, content, id, color, 16, "ide-row-icon");
    wui_tk_label *label = wui_tk_label_new(content, text);
    wui_tk_label_set_wrap(label, WUI_TK_LABEL_ELLIPSIS);
    if (caption) *caption = label;
    return button;
}

static bool name_has_ext_ci(const char *name, const char *ext)
{
    size_t nlen = strlen(name);
    size_t elen = strlen(ext);
    return nlen >= elen && strcasecmp(name + nlen - elen, ext) == 0;
}

void wsap_icon_for_file(const wsap_theme *th,
                        const char *name_or_path,
                        wsap_icon_id *out_id,
                        wui_tk_color *out_color)
{
    wsap_icon_id id = WSAP_ICON_FILE;
    wui_tk_color col = th ? th->fg_muted : wui_tk_rgb(140, 148, 160);
    if (name_or_path && name_or_path[0]) {
        const char *slash = wsap_last_path_sep(name_or_path);
        const char *name = slash ? slash + 1 : name_or_path;
        if (strcasecmp(name, ".gitignore") == 0 ||
            strcasecmp(name, ".gitattributes") == 0 ||
            strcasecmp(name, ".gitmodules") == 0) {
            id = WSAP_ICON_FILE_GIT;
            if (th) col = th->tok[5];
        } else if (name_has_ext_ci(name, ".lock")) {
            id = WSAP_ICON_FILE_LOCK;
            if (th) col = th->fg_muted;
        } else if (strcasecmp(name, "Dockerfile") == 0 ||
                   strcasecmp(name, "Containerfile") == 0 ||
                   strcasecmp(name, "Makefile") == 0 ||
                   strcasecmp(name, "CMakeLists.txt") == 0 ||
                   strcasecmp(name, "meson.build") == 0 ||
                   strcasecmp(name, "meson_options.txt") == 0 ||
                   strcasecmp(name, "meson.options") == 0) {
            id = WSAP_ICON_FILE_CONFIG;
            if (th) col = th->info;
        } else if (name_has_ext_ci(name, ".ipynb")) {
            id = WSAP_ICON_FILE_NOTEBOOK;
            if (th) col = th->git_modified;
        } else if (name_has_ext_ci(name, ".py") || name_has_ext_ci(name, ".pyi")) {
            id = WSAP_ICON_FILE_PYTHON;
            if (th) col = th->git_modified;
        } else if (name_has_ext_ci(name, ".rs")) {
            id = WSAP_ICON_FILE_GEAR;
            if (th) col = th->tok[5];
        } else if (name_has_ext_ci(name, ".c") || name_has_ext_ci(name, ".h") ||
                   name_has_ext_ci(name, ".cc") || name_has_ext_ci(name, ".cpp") ||
                   name_has_ext_ci(name, ".cxx") || name_has_ext_ci(name, ".hpp") ||
                   name_has_ext_ci(name, ".go") || name_has_ext_ci(name, ".zig") ||
                   name_has_ext_ci(name, ".java") || name_has_ext_ci(name, ".kt") ||
                   name_has_ext_ci(name, ".cs") || name_has_ext_ci(name, ".lua") ||
                   name_has_ext_ci(name, ".rb") || name_has_ext_ci(name, ".swift") ||
                   name_has_ext_ci(name, ".php")) {
            id = WSAP_ICON_FILE_CODE;
            if (th) {
                if (name_has_ext_ci(name, ".h") || name_has_ext_ci(name, ".hpp") ||
                    name_has_ext_ci(name, ".lua")) {
                    col = th->tok[1];
                } else if (name_has_ext_ci(name, ".go") || name_has_ext_ci(name, ".zig")) {
                    col = th->hint;
                } else if (name_has_ext_ci(name, ".rb") || name_has_ext_ci(name, ".swift")) {
                    col = th->error;
                } else {
                    col = th->accent;
                }
            }
        } else if (name_has_ext_ci(name, ".js") || name_has_ext_ci(name, ".mjs") ||
                   name_has_ext_ci(name, ".cjs") || name_has_ext_ci(name, ".jsx")) {
            id = WSAP_ICON_FILE_BRACKETS;
            if (th) col = th->git_modified;
        } else if (name_has_ext_ci(name, ".ts") || name_has_ext_ci(name, ".mts") ||
                   name_has_ext_ci(name, ".cts") || name_has_ext_ci(name, ".tsx")) {
            id = WSAP_ICON_FILE_BRACKETS;
            if (th) col = th->accent;
        } else if (name_has_ext_ci(name, ".html") || name_has_ext_ci(name, ".htm") ||
                   name_has_ext_ci(name, ".xml") || name_has_ext_ci(name, ".vue") ||
                   name_has_ext_ci(name, ".svelte")) {
            id = WSAP_ICON_FILE_HTML;
            if (th) col = th->tok[5];
        } else if (name_has_ext_ci(name, ".css") || name_has_ext_ci(name, ".scss") ||
                   name_has_ext_ci(name, ".sass") || name_has_ext_ci(name, ".less")) {
            id = WSAP_ICON_FILE_HASH;
            if (th) col = th->hint;
        } else if (name_has_ext_ci(name, ".sh") || name_has_ext_ci(name, ".bash") ||
                   name_has_ext_ci(name, ".zsh") || name_has_ext_ci(name, ".fish") ||
                   name_has_ext_ci(name, ".ps1") || name_has_ext_ci(name, ".bat")) {
            id = WSAP_ICON_FILE_TERMINAL;
            if (th) col = th->git_added;
        } else if (name_has_ext_ci(name, ".json") || name_has_ext_ci(name, ".jsonc") ||
                   name_has_ext_ci(name, ".toml") || name_has_ext_ci(name, ".yaml") ||
                   name_has_ext_ci(name, ".yml") || name_has_ext_ci(name, ".ini") ||
                   name_has_ext_ci(name, ".cfg") || name_has_ext_ci(name, ".conf") ||
                   name_has_ext_ci(name, ".env") || name_has_ext_ci(name, ".build") ||
                   name_has_ext_ci(name, ".options") || name_has_ext_ci(name, ".wrap") ||
                   name_has_ext_ci(name, ".cmake")) {
            id = WSAP_ICON_FILE_BRACES;
            if (th) col = th->git_added;
        } else if (name_has_ext_ci(name, ".sql") || name_has_ext_ci(name, ".db") ||
                   name_has_ext_ci(name, ".sqlite") || name_has_ext_ci(name, ".sqlite3")) {
            id = WSAP_ICON_FILE_DB;
            if (th) col = th->hint;
        } else if (name_has_ext_ci(name, ".csv") || name_has_ext_ci(name, ".tsv") ||
                   name_has_ext_ci(name, ".parquet")) {
            id = WSAP_ICON_FILE_TABLE;
            if (th) col = th->hint;
        } else if (name_has_ext_ci(name, ".md") || name_has_ext_ci(name, ".markdown")) {
            id = WSAP_ICON_FILE_MARKDOWN;
            if (th) col = th->info;
        } else if (name_has_ext_ci(name, ".rst") || name_has_ext_ci(name, ".txt") ||
                   name_has_ext_ci(name, ".log") || strcasecmp(name, "LICENSE") == 0 ||
                   strncasecmp(name, "README", 6) == 0) {
            id = WSAP_ICON_FILE_TEXT;
            if (th) col = th->fg_muted;
        } else if (name_has_ext_ci(name, ".png") || name_has_ext_ci(name, ".jpg") ||
                   name_has_ext_ci(name, ".jpeg") || name_has_ext_ci(name, ".gif") ||
                   name_has_ext_ci(name, ".bmp") || name_has_ext_ci(name, ".svg") ||
                   name_has_ext_ci(name, ".webp") || name_has_ext_ci(name, ".ico") ||
                   name_has_ext_ci(name, ".avif")) {
            id = WSAP_ICON_FILE_IMAGE;
            if (th) col = th->tok[1];
        } else if (name_has_ext_ci(name, ".zip") || name_has_ext_ci(name, ".tar") ||
                   name_has_ext_ci(name, ".gz") || name_has_ext_ci(name, ".xz") ||
                   name_has_ext_ci(name, ".bz2") || name_has_ext_ci(name, ".zst") ||
                   name_has_ext_ci(name, ".7z")) {
            id = WSAP_ICON_FILE_ARCHIVE;
            if (th) col = th->warning;
        }
    }
    if (out_id) *out_id = id;
    if (out_color) *out_color = col;
}

void wsap_icon_for_symbol(const wsap_theme *th,
                          uint8_t kind,
                          wsap_icon_id *out_id,
                          wui_tk_color *out_color)
{
    static const struct {
        wsap_icon_id icon;
        enum wsap_tok_kind token;
    } icons[] = {
        [WSAP_SYM_FUNCTION] = {WSAP_ICON_SYMBOL_METHOD, WSAP_TOK_FUNCTION},
        [WSAP_SYM_METHOD] = {WSAP_ICON_SYMBOL_METHOD, WSAP_TOK_FUNCTION},
        [WSAP_SYM_STRUCT] = {WSAP_ICON_SYMBOL_STRUCTURE, WSAP_TOK_TYPE},
        [WSAP_SYM_ENUM] = {WSAP_ICON_SYMBOL_ENUM, WSAP_TOK_TYPE},
        [WSAP_SYM_TYPE] = {WSAP_ICON_SYMBOL_PARAMETER, WSAP_TOK_TYPE},
        [WSAP_SYM_CLASS] = {WSAP_ICON_SYMBOL_CLASS, WSAP_TOK_TYPE},
        [WSAP_SYM_INTERFACE] = {WSAP_ICON_SYMBOL_INTERFACE, WSAP_TOK_TYPE},
        [WSAP_SYM_MODULE] = {WSAP_ICON_SYMBOL_NAMESPACE, WSAP_TOK_PREPROC},
        [WSAP_SYM_CONSTANT] = {WSAP_ICON_SYMBOL_CONSTANT, WSAP_TOK_CONSTANT},
        [WSAP_SYM_VARIABLE] = {WSAP_ICON_SYMBOL_VARIABLE, WSAP_TOK_VARIABLE},
        [WSAP_SYM_HEADING] = {WSAP_ICON_FILE_HASH, WSAP_TOK_HEADING},
        [WSAP_SYM_SECTION] = {WSAP_ICON_FILE_BRACKETS, WSAP_TOK_HEADING},
        [WSAP_SYM_FIELD] = {WSAP_ICON_SYMBOL_FIELD, WSAP_TOK_FIELD},
        [WSAP_SYM_PROPERTY] = {WSAP_ICON_SYMBOL_PROPERTY, WSAP_TOK_PROPERTY},
        [WSAP_SYM_ENUM_MEMBER] = {WSAP_ICON_SYMBOL_ENUM_MEMBER, WSAP_TOK_CONSTANT},
    };
    size_t i = kind < sizeof(icons) / sizeof(*icons) ? kind : WSAP_SYM_VARIABLE;
    if (out_id) *out_id = icons[i].icon;
    if (out_color) *out_color = th ? th->tok[icons[i].token] : wui_tk_rgb(140, 148, 160);
}

/* Tree and row slots have 16 logical pixels of inner width in editor.css. */
static int32_t resolve_slot_icon_size(uint32_t size_px, const char *slot_cls)
{
    if (size_px == 14u && slot_cls &&
        (strcmp(slot_cls, "ide-tree-icon-slot") == 0 ||
         strcmp(slot_cls, "ide-row-icon") == 0)) {
        return 16;
    }
    return wui_tk_max_i32(1, wui_tk_sat_i32(size_px));
}

typedef struct icon_source {
    wsap_icon_cache *cache;
    wsap_icon_id id;
    wui_tk_color color;
    wui_tk_color tint;
    char path[];
} icon_source;

static bool resolve_icon_image(void *userdata, wui_tk_vec2i target_px, wui_tk_image_ref *out_image)
{
    const icon_source *source = userdata;
    if (!source || target_px.x <= 0 || target_px.y <= 0) {
        return false;
    }
    /* The fitted target is square. Limit the raster to the SVG renderer's maximum. */
    uint32_t size = (uint32_t)wui_tk_min_i32(target_px.x, 4096);
    if (source->path[0] &&
        wsap_icon_cache_get_path(source->cache, source->path, source->tint, size, out_image)) {
        return true;
    }
    return wsap_icon_cache_get(source->cache, source->id, source->color, size, out_image);
}

static void free_icon_source(wui_tk_widget *widget, void *userdata)
{
    (void)widget;
    free(userdata);
}

static void add_icon(wsap_icon_cache *cache, wui_tk_widget *parent,
                     wsap_icon_id id, wui_tk_color color, uint32_t size_px,
                     const char *slot_cls, const char *path, const wsap_theme *theme)
{
    if (!parent) return;
    wui_tk_widget *slot = wui_tk_row_new(parent);
    if (!slot) return;
    if (slot_cls) wui_tk_widget_set_class(slot, slot_cls);
    if (!cache) return;

    size_t len = path ? strlen(path) : 0;
    if (len > SIZE_MAX - sizeof(icon_source) - 1u) return;
    icon_source *source = calloc(1, sizeof(*source) + len + 1u);
    if (!source) return;
    source->cache = cache;
    source->id = id;
    source->color = color;
    source->tint = theme ? theme->fg_muted : wui_tk_rgb(160, 168, 180);
    if (len) memcpy(source->path, path, len);

    wui_tk_icon *icon = wui_tk_icon_new(slot);
    if (!icon) {
        free(source);
        return;
    }
    wui_tk_widget *widget = wui_tk_icon_widget(icon);
    wui_tk_widget_set_destroy_observer(widget, free_icon_source, source);
    wui_tk_widget_set_pointer_transparent(widget, true);
    wui_tk_widget_set_accessibility_ignored(widget, true);
    int32_t size = resolve_slot_icon_size(size_px, slot_cls);
    wui_tk_icon_set_image_source(icon, wui_tk_vec2i_make(size, size), resolve_icon_image, source);
}

void wsap_icon_add_widget(wsap_icon_cache *cache,
                          wui_tk_widget *parent,
                          wsap_icon_id id,
                          wui_tk_color color,
                          uint32_t size_px,
                          const char *slot_cls)
{
    add_icon(cache, parent, id, color, size_px, slot_cls, NULL, NULL);
}

#if defined(WSAP_HAS_RSVG) || defined(WSAP_HAS_LUNASVG)
static float srgb_to_linear_u8(uint8_t u)
{
    float c = (float)u / 255.0f;
    return (c <= 0.04045f) ? (c / 12.92f) : powf((c + 0.055f) / 1.055f, 2.4f);
}

static float srgb_to_linear_f(float c)
{
    if (c <= 0.0f) return 0.0f;
    if (c >= 1.0f) return 1.0f;
    return (c <= 0.04045f) ? (c / 12.92f) : powf((c + 0.055f) / 1.055f, 2.4f);
}

static float linear_to_srgb_f(float c)
{
    if (c <= 0.0f) return 0.0f;
    if (c >= 1.0f) return 1.0f;
    return (c <= 0.0031308f) ? (c * 12.92f) : (1.055f * powf(c, 1.0f / 2.4f) - 0.055f);
}

static uint32_t round_clamp_u8(float v)
{
    if (v <= 0.0f) return 0u;
    if (v >= 255.0f) return 255u;
    return (uint32_t)(v + 0.5f);
}

#ifdef WSAP_HAS_RSVG
static RsvgRectangle centered_svg_viewport(RsvgHandle *handle,
                                           const uint8_t *svg, size_t len,
                                           double target_w, double target_h)
{
    double src_w = 0.0;
    double src_h = 0.0;
#if LIBRSVG_CHECK_VERSION(2, 46, 0)
    gboolean has_w = FALSE;
    gboolean has_h = FALSE;
    gboolean has_vb = FALSE;
    RsvgLength iw = { 0 };
    RsvgLength ih = { 0 };
    RsvgRectangle vb = { 0 };
    rsvg_handle_get_intrinsic_dimensions(handle, &has_w, &iw, &has_h, &ih, &has_vb, &vb);
    if (has_vb && vb.width > 0.0 && vb.height > 0.0) {
        src_w = vb.width;
        src_h = vb.height;
    } else
#endif
    if (!rsvg_handle_get_intrinsic_size_in_pixels(handle, &src_w, &src_h) ||
        src_w <= 0.0 || src_h <= 0.0) {
        wsap_svg_info info = { 0 };
        if (wsap_svg_parse_info((const char *)svg, len, &info)) {
            src_w = info.has_viewbox ? info.viewbox_w : (info.has_width ? info.width : 0.0);
            src_h = info.has_viewbox ? info.viewbox_h : (info.has_height ? info.height : 0.0);
        }
    }
    RsvgRectangle vp = { 0.0, 0.0, target_w, target_h };
    if (isfinite(src_w) && isfinite(src_h) && src_w > 0.0 && src_h > 0.0 &&
        fabs(src_w - src_h) > 1e-3) {
        if (src_w > src_h) {
            vp.height = target_w * (src_h / src_w);
            vp.y = (target_h - vp.height) * 0.5;
        } else {
            vp.width = target_h * (src_w / src_h);
            vp.x = (target_w - vp.width) * 0.5;
        }
    }
    return vp;
}
#endif

static uint32_t *downsample_premul_linear(const uint8_t *src_data, int stride,
                                          uint32_t size_px, uint32_t ss)
{
    size_t px_count = (size_t)size_px * (size_t)size_px;
    if (px_count / size_px != size_px || px_count > SIZE_MAX / sizeof(uint32_t)) {
        return NULL;
    }
    uint32_t *out = malloc(px_count * sizeof(*out));
    if (!out) {
        return NULL;
    }
    if (ss == 1u) {
        for (uint32_t y = 0u; y < size_px; y++) {
            const uint32_t *row = (const uint32_t *)(src_data + (size_t)y * (size_t)stride);
            memcpy(out + (size_t)y * (size_t)size_px, row, (size_t)size_px * sizeof(*out));
        }
        return out;
    }

    float inv_cnt = 1.0f / (float)(ss * ss);
    for (uint32_t y = 0u; y < size_px; y++) {
        for (uint32_t x = 0u; x < size_px; x++) {
            const uint32_t *r0 = (const uint32_t *)(src_data + (size_t)(y * ss) * (size_t)stride);
            uint32_t first = r0[x * ss];
            bool uniform = true;
            float sa = 0.0f;
            float sr = 0.0f;
            float sg = 0.0f;
            float sb = 0.0f;
            for (uint32_t dy = 0u; dy < ss; dy++) {
                const uint32_t *row = (const uint32_t *)(src_data + (size_t)(y * ss + dy) * (size_t)stride);
                for (uint32_t dx = 0u; dx < ss; dx++) {
                    uint32_t p = row[x * ss + dx];
                    if (p != first) {
                        uniform = false;
                    }
                    uint32_t a = (p >> 24) & 0xffu;
                    if (a == 0u) {
                        continue;
                    }
                    if (a == 255u) {
                        sa += 1.0f;
                        sr += srgb_to_linear_u8((uint8_t)((p >> 16) & 0xffu));
                        sg += srgb_to_linear_u8((uint8_t)((p >> 8) & 0xffu));
                        sb += srgb_to_linear_u8((uint8_t)(p & 0xffu));
                    } else {
                        float af = (float)a / 255.0f;
                        float inv_a = 1.0f / (float)a;
                        sa += af;
                        sr += srgb_to_linear_f((float)((p >> 16) & 0xffu) * inv_a) * af;
                        sg += srgb_to_linear_f((float)((p >> 8) & 0xffu) * inv_a) * af;
                        sb += srgb_to_linear_f((float)(p & 0xffu) * inv_a) * af;
                    }
                }
            }
            if (uniform) {
                /* Preserve uniform flat fills and transparent pixels bit-exact. */
                out[(size_t)y * (size_t)size_px + x] = first;
            } else if (sa <= 0.0f) {
                out[(size_t)y * (size_t)size_px + x] = 0u;
            } else {
                float a = sa * inv_cnt;
                float inv_sa = 1.0f / sa;
                uint32_t ia = round_clamp_u8(a * 255.0f);
                uint32_t ir = round_clamp_u8(linear_to_srgb_f(sr * inv_sa) * a * 255.0f);
                uint32_t ig = round_clamp_u8(linear_to_srgb_f(sg * inv_sa) * a * 255.0f);
                uint32_t ib = round_clamp_u8(linear_to_srgb_f(sb * inv_sa) * a * 255.0f);
                /* Keep premultiplied channels within alpha so GPU sRGB unpremul cannot overshoot. */
                if (ir > ia) ir = ia;
                if (ig > ia) ig = ia;
                if (ib > ia) ib = ia;
                out[(size_t)y * (size_t)size_px + x] = (ia << 24) | (ir << 16) | (ig << 8) | ib;
            }
        }
    }
    return out;
}

uint32_t *wsap_icon_rasterize_svg(const uint8_t *svg, size_t len, uint32_t size_px)
{
    if (!svg || len == 0u || size_px == 0u || size_px > 4096u) {
        return NULL;
    }
    uint32_t ss = (size_px <= 16u) ? 4u : ((size_px <= 48u) ? 2u : 1u);
    uint32_t rw = size_px * ss;
    uint32_t rh = size_px * ss;
#ifdef WSAP_HAS_LUNASVG
    uint8_t *raw = wsap_svg_render(svg, len, &rw, &rh, 4096u, true);
    if (!raw || ss == 1) return (uint32_t *)raw;
    uint32_t *argb = downsample_premul_linear(raw, (int)rw * 4, size_px, ss);
    free(raw);
    return argb;
#else
    GError *err = NULL;
    RsvgHandle *handle = rsvg_handle_new_from_data(svg, len, &err);
    if (!handle) {
        if (err) {
            g_error_free(err);
        }
        return NULL;
    }

    /* Render directly into Cairo premultiplied ARGB32 (matching wui_tk's native
     * 0xAARRGGBB layout) to skip the straight-RGBA round-trip in wsap_svg_rasterize(). */
    cairo_surface_t *surface = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)rw, (int)rh);
    if (cairo_surface_status(surface) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surface);
        g_object_unref(handle);
        return NULL;
    }
    cairo_t *cr = cairo_create(surface);
    cairo_set_antialias(cr, CAIRO_ANTIALIAS_BEST);
    RsvgRectangle viewport = centered_svg_viewport(handle, svg, len, (double)rw, (double)rh);
    gboolean rendered = rsvg_handle_render_document(handle, cr, &viewport, &err);
    cairo_destroy(cr);
    g_object_unref(handle);
    if (!rendered) {
        if (err) {
            g_error_free(err);
        }
        cairo_surface_destroy(surface);
        return NULL;
    }
    cairo_surface_flush(surface);
    uint32_t *argb = downsample_premul_linear(
        cairo_image_surface_get_data(surface),
        cairo_image_surface_get_stride(surface),
        size_px, ss);
    cairo_surface_destroy(surface);
    return argb;
#endif
}
#elif !defined(__APPLE__)
uint32_t *wsap_icon_rasterize_svg(const uint8_t *svg, size_t len, uint32_t size_px)
{
    (void)svg;
    (void)len;
    (void)size_px;
    return NULL;
}
#endif

static bool match_ascii_ci(const uint8_t *buf, const char *needle, size_t nlen)
{
    for (size_t i = 0u; i < nlen; i++) {
        if (tolower((unsigned char)buf[i]) != tolower((unsigned char)needle[i])) {
            return false;
        }
    }
    return true;
}

size_t wsap_svg_format_color(char out[32], wui_tk_color color)
{
    if (color.a == 255u)
        return (size_t)snprintf(out, 32, "#%02x%02x%02x", color.r, color.g, color.b);
    /* AppKit treats eight-digit hex fills as black. Format the opacity
     * without relying on the process locale's decimal separator. */
    return (size_t)snprintf(out, 32, "rgba(%u,%u,%u,0.%03u)", color.r, color.g, color.b,
                            (color.a * 1000u + 127u) / 255u);
}

static uint8_t *replace_current_color(const uint8_t *src, size_t len,
                                      wui_tk_color color, size_t *out_len)
{
    static const char needle[] = "currentColor";
    const size_t nlen = sizeof(needle) - 1u;
    size_t matches = 0u;
    for (size_t i = 0u; i + nlen <= len; i++) {
        if (match_ascii_ci(src + i, needle, nlen)) {
            matches++;
            i += nlen - 1u;
        }
    }
    if (!matches) {
        return NULL;
    }
    char css[32];
    size_t css_len = wsap_svg_format_color(css, color);
    /* The input file is limited to 512 KiB. */
    uint8_t *out = malloc(len - matches * nlen + matches * css_len + 1u);
    if (!out) {
        return NULL;
    }
    size_t oi = 0u;
    for (size_t i = 0u; i < len;) {
        if (i + nlen <= len && match_ascii_ci(src + i, needle, nlen)) {
            memcpy(out + oi, css, css_len);
            oi += css_len;
            i += nlen;
        } else {
            out[oi++] = src[i++];
        }
    }
    out[oi] = '\0';
    *out_len = oi;
    return out;
}

bool wsap_icon_cache_get_path(wsap_icon_cache *cache,
                              const char *svg_path,
                              wui_tk_color color,
                              uint32_t size_px,
                              wui_tk_image_ref *out_ref)
{
    if (!cache || !svg_path || !svg_path[0] || !out_ref || size_px == 0u || size_px > 4096u) {
        return false;
    }
    uint32_t key = wui_tk_color_to_argb32(color);
    for (size_t i = 0u; i < cache->path_count; i++) {
        const icon_path_entry *e = &cache->path_entries[i];
        if (e->size_px == size_px && e->argb_key == key &&
            strcmp(e->path, svg_path) == 0) {
            if (!e->pixels) {
                return false;
            }
            *out_ref = (wui_tk_image_ref){
                .pixels = e->pixels,
                .size = { (int32_t)size_px, (int32_t)size_px },
                .gen = e->gen,
            };
            return true;
        }
    }

    /* Open non-blocking before fstat so a FIFO cannot stall the UI thread. */
    FILE *fp = NULL;
#ifdef _WIN32
    fp = fopen(svg_path, "rb");
#else
    int fd = open(svg_path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd >= 0) {
        struct stat st;
        if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
            fp = fdopen(fd, "rb");
        }
        if (!fp) {
            close(fd);
        }
    }
#endif
    uint32_t *argb = NULL;
    if (fp) {
        if (fseek(fp, 0, SEEK_END) == 0) {
            long sz = ftell(fp);
            if (sz > 0 && sz <= 512 * 1024 && fseek(fp, 0, SEEK_SET) == 0) {
                size_t len = (size_t)sz;
                uint8_t *raw = malloc(len + 1u);
                if (raw) {
                    if (fread(raw, 1u, len, fp) == len) {
                        raw[len] = '\0';
                        size_t patched_len = 0u;
                        uint8_t *patched = (color.a > 0u)
                            ? replace_current_color(raw, len, color, &patched_len) : NULL;
                        const uint8_t *svg = patched ? patched : raw;
                        size_t slen = patched ? patched_len : len;
                        argb = wsap_icon_rasterize_svg(svg, slen, size_px);
                        free(patched);
                    }
                    free(raw);
                }
            }
        }
        fclose(fp);
    }

    /* Cache negative hits too so missing/bad SVGs are not re-read every paint. */
    if (cache->path_count == cache->path_cap) {
        size_t ncap = cache->path_cap ? cache->path_cap * 2u : 32u;
        icon_path_entry *grown = realloc(cache->path_entries, ncap * sizeof(*grown));
        if (!grown) {
            free(argb);
            return false;
        }
        cache->path_entries = grown;
        cache->path_cap = ncap;
    }
    char *pdup = strdup(svg_path);
    if (!pdup) {
        free(argb);
        return false;
    }
    uint64_t gen = cache->next_gen++;
    cache->path_entries[cache->path_count++] = (icon_path_entry){
        .path = pdup,
        .argb_key = key,
        .size_px = size_px,
        .pixels = argb,
        .gen = gen,
    };
    if (!argb) {
        return false;
    }
    *out_ref = (wui_tk_image_ref){
        .pixels = argb,
        .size = { (int32_t)size_px, (int32_t)size_px },
        .gen = gen,
    };
    return true;
}

void wsap_icon_add_file(wsap_icon_cache *cache,
                        const wsap_theme *theme,
                        wui_tk_widget *parent,
                        const char *name_or_path,
                        uint32_t size_px,
                        const char *slot_cls)
{
    if (!parent) return;
    const char *svg = cache && cache->pack ? wsap_icon_pack_resolve_file(cache->pack, name_or_path) : NULL;
    wsap_icon_id fid = WSAP_ICON_FILE;
    wui_tk_color fcol = theme ? theme->fg_muted : wui_tk_rgb(140, 148, 160);
    wsap_icon_for_file(theme, name_or_path, &fid, &fcol);
    add_icon(cache, parent, fid, fcol, size_px, slot_cls, svg, theme);
}

void wsap_icon_add_folder(wsap_icon_cache *cache,
                          const wsap_theme *theme,
                          wui_tk_widget *parent,
                          const char *name,
                          bool expanded,
                          wui_tk_color fallback_tint,
                          uint32_t size_px,
                          const char *slot_cls)
{
    if (!parent) return;
    const char *svg = cache && cache->pack ? wsap_icon_pack_resolve_folder(cache->pack, name, expanded) : NULL;
    add_icon(cache, parent, expanded ? WSAP_ICON_FOLDER_OPEN : WSAP_ICON_FOLDER,
             fallback_tint, size_px, slot_cls, svg, theme);
}
