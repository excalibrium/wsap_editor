#include "ui/icons.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifdef WSAP_HAS_RSVG
#include <cairo.h>
#include <librsvg/rsvg.h>
#endif

#include <wui_tk/widgets.h>

#include "ide/icon_pack.h"
#include "ide/viewers.h"
#include "ui/theme.h"

typedef struct icon_cache_entry {
    wsap_icon_id id;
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

struct wsap_icon_cache {
    icon_cache_entry *entries;
    size_t count;
    size_t cap;
    icon_path_entry *path_entries;
    size_t path_count;
    size_t path_cap;
    const wsap_icon_pack *pack;
    uint64_t next_gen;
    float dpr;
};

static const char *icon_svg_body(wsap_icon_id id)
{
    /* Authored on a 16x16 grid with half-pixel stroke centers so horizontal and
     * vertical edges align cleanly at 16 px without blurring across pixels. */
    switch (id) {
    case WSAP_ICON_CHEVRON_RIGHT:
        return "<path d=\"m6 3.5 4.5 4.5L6 12.5\"/>";
    case WSAP_ICON_CHEVRON_DOWN:
        return "<path d=\"m3.5 6 4.5 4.5L12.5 6\"/>";
    case WSAP_ICON_FOLDER:
        return "<path d=\"M1.5 3.5a1 1 0 0 1 1-1h3.2l1.3 2h6.5a1 1 0 0 1 1 1v7a1 1 0 0 1-1 1h-11a1 1 0 0 1-1-1Z\"/>";
    case WSAP_ICON_FOLDER_OPEN:
        return "<path d=\"M1.5 13.5v-10a1 1 0 0 1 1-1h3.2l1.3 2h5.5a1 1 0 0 1 1 1v2\"/>"
               "<path d=\"M1.5 13.5 3.1 8.2a1 1 0 0 1 1-.7h9.7a.7.7 0 0 1 .67.9l-1.47 4.4a1 1 0 0 1-.95.7Z\"/>";
    case WSAP_ICON_FILE:
        return "<path d=\"M9.5 1.5h-5a1 1 0 0 0-1 1v11a1 1 0 0 0 1 1h8a1 1 0 0 0 1-1v-8Z\"/>"
               "<path d=\"M9.5 1.5v4h4\"/>";
    case WSAP_ICON_FILE_CODE:
        return "<path d=\"M9.5 1.5h-6a1 1 0 0 0-1 1v11a1 1 0 0 0 1 1h9a1 1 0 0 0 1-1v-8Z\"/>"
               "<path d=\"M9.5 1.5v4h4\"/>"
               "<path d=\"m6.6 8.3-1.6 1.7 1.6 1.7\"/>"
               "<path d=\"m9.4 11.7 1.6-1.7-1.6-1.7\"/>";
    case WSAP_ICON_FILE_PYTHON:
        return "<path d=\"M8 1.5c-2 0-2 1-2 2v1.5h4V3.5c0-1-.4-2-2-2Z\"/>"
               "<path d=\"M6 5H4a1.5 1.5 0 0 0-1.5 1.5v2A1.5 1.5 0 0 0 4 10h1.5V8.5A1.5 1.5 0 0 1 7 7h3\"/>"
               "<path d=\"M8 14.5c2 0 2-1 2-2V11H6v1.5c0 1 .4 2 2 2Z\"/>"
               "<path d=\"M10 11h2a1.5 1.5 0 0 0 1.5-1.5v-2A1.5 1.5 0 0 0 12 6h-1.5\"/>";
    case WSAP_ICON_FILE_BRACKETS:
        return "<path d=\"M6 2.5H3.5v11H6\"/>"
               "<path d=\"M10 2.5h2.5v11H10\"/>"
               "<path d=\"M6.5 8h3\"/>";
    case WSAP_ICON_FILE_HTML:
        return "<path d=\"m5 4.5-3.5 3.5L5 11.5\"/>"
               "<path d=\"m11 4.5 3.5 3.5L11 11.5\"/>"
               "<path d=\"m9.3 2.5-2.6 11\"/>";
    case WSAP_ICON_FILE_HASH:
        return "<path d=\"M2.5 5.5h11\"/>"
               "<path d=\"M2.5 10.5h11\"/>"
               "<path d=\"m6.8 2.5-1.6 11\"/>"
               "<path d=\"m10.8 2.5-1.6 11\"/>";
    case WSAP_ICON_FILE_TERMINAL:
        return "<path d=\"m2.5 4.5 4 3.5-4 3.5\"/>"
               "<path d=\"M7.5 12.5h6\"/>";
    case WSAP_ICON_FILE_TEXT:
        return "<path d=\"M9.5 1.5h-6a1 1 0 0 0-1 1v11a1 1 0 0 0 1 1h9a1 1 0 0 0 1-1v-8Z\"/>"
               "<path d=\"M9.5 1.5v4h4\"/>"
               "<path d=\"M5 6.5h2.5\"/><path d=\"M5 9.5h6\"/><path d=\"M5 11.5h6\"/>";
    case WSAP_ICON_FILE_BRACES:
        return "<path d=\"M6 2.5h-.8a1.2 1.2 0 0 0-1.2 1.2v2.6c0 .9-.6 1.7-1.5 1.7.9 0 1.5.8 1.5 1.7v2.6a1.2 1.2 0 0 0 1.2 1.2H6\"/>"
               "<path d=\"M10 2.5h.8a1.2 1.2 0 0 1 1.2 1.2v2.6c0 .9.6 1.7 1.5 1.7-.9 0-1.5.8-1.5 1.7v2.6a1.2 1.2 0 0 1-1.2 1.2H10\"/>";
    case WSAP_ICON_FILE_IMAGE:
        return "<rect x=\"1.5\" y=\"2.5\" width=\"13\" height=\"11\" rx=\"1.5\"/>"
               "<circle cx=\"5.5\" cy=\"6\" r=\"1.2\"/>"
               "<path d=\"m14.5 10.5-3-3-6.5 6\"/>";
    case WSAP_ICON_FILE_DB:
        return "<ellipse cx=\"8\" cy=\"4\" rx=\"5.5\" ry=\"2\"/>"
               "<path d=\"M2.5 4v8c0 1.1 2.46 2 5.5 2s5.5-.9 5.5-2V4\"/>"
               "<path d=\"M2.5 8c0 1.1 2.46 2 5.5 2s5.5-.9 5.5-2\"/>";
    case WSAP_ICON_FILE_GIT:
        return "<path d=\"M4.5 4.5v7\"/>"
               "<circle cx=\"11.5\" cy=\"4.5\" r=\"2\"/>"
               "<circle cx=\"4.5\" cy=\"11.5\" r=\"2\"/>"
               "<path d=\"M11.5 6.5a5 5 0 0 1-5 5\"/>";
    case WSAP_ICON_FILE_LOCK:
        return "<rect x=\"2.5\" y=\"6.5\" width=\"11\" height=\"7\" rx=\"1.2\"/>"
               "<path d=\"M5.5 6.5v-2a2.5 2.5 0 0 1 5 0v2\"/>";
    case WSAP_ICON_FILE_CONFIG:
        return "<path d=\"M2 2.5h6.5\"/><path d=\"M12.5 2.5H14\"/><circle cx=\"10.5\" cy=\"2.5\" r=\"1.5\"/>"
               "<path d=\"M2 7.5h2\"/><path d=\"M8 7.5h6\"/><circle cx=\"6\" cy=\"7.5\" r=\"1.5\"/>"
               "<path d=\"M2 12.5h6.5\"/><path d=\"M12.5 12.5H14\"/><circle cx=\"10.5\" cy=\"12.5\" r=\"1.5\"/>";
    case WSAP_ICON_FILE_ARCHIVE:
        return "<rect x=\"1.5\" y=\"2.5\" width=\"13\" height=\"3\" rx=\".7\"/>"
               "<path d=\"M2.5 5.5v7a1 1 0 0 0 1 1h9a1 1 0 0 0 1-1v-7\"/>"
               "<path d=\"M6.5 9h3\"/>";
    case WSAP_ICON_FILE_GEAR:
        return "<circle cx=\"8\" cy=\"8\" r=\"2.8\"/>"
               "<path d=\"M8 1.5v2\"/><path d=\"M8 12.5v2\"/>"
               "<path d=\"M1.5 8h2\"/><path d=\"M12.5 8h2\"/>"
               "<path d=\"m3.4 3.4 1.4 1.4\"/><path d=\"m11.2 11.2 1.4 1.4\"/>"
               "<path d=\"m3.4 12.6 1.4-1.4\"/><path d=\"m11.2 4.8 1.4-1.4\"/>";
    case WSAP_ICON_DIAGNOSTICS:
        return "<path d=\"M7.65 2.4 1.9 12.2a1 1 0 0 0 .87 1.3h11.46a1 1 0 0 0 .87-1.3L9.35 2.4a1 1 0 0 0-1.7 0Z\"/>"
               "<path d=\"M8.5 6.2v3\"/><path d=\"M8.5 11.2v.1\"/>";
    case WSAP_ICON_FILE_PLUS:
        return "<path d=\"M9.5 1.5h-5a1 1 0 0 0-1 1v11a1 1 0 0 0 1 1h8a1 1 0 0 0 1-1v-8Z\"/>"
               "<path d=\"M9.5 1.5v4h4\"/>"
               "<path d=\"M6 9.5h5\"/><path d=\"M8.5 7v5\"/>";
    case WSAP_ICON_FOLDER_PLUS:
        return "<path d=\"M1.5 3.5a1 1 0 0 1 1-1h3.2l1.3 2h6.5a1 1 0 0 1 1 1v7a1 1 0 0 1-1 1h-11a1 1 0 0 1-1-1Z\"/>"
               "<path d=\"M5.5 9.5h5\"/><path d=\"M8 7v5\"/>";
    case WSAP_ICON_FOLDER_MINUS:
        return "<path d=\"M1.5 3.5a1 1 0 0 1 1-1h3.2l1.3 2h6.5a1 1 0 0 1 1 1v7a1 1 0 0 1-1 1h-11a1 1 0 0 1-1-1Z\"/>"
               "<path d=\"M5.5 9.5h5\"/>";
    case WSAP_ICON_REFRESH:
        return "<path d=\"M13.3 8.5a5.5 5.5 0 1 1-1.6-4.4L13.5 6\"/>"
               "<path d=\"M13.5 2.5V6H10\"/>";
    case WSAP_ICON_COLLAPSE:
        return "<path d=\"m5.5 1.5 2.5 2.5 2.5-2.5\"/>"
               "<path d=\"M2.5 7.5h11\"/>"
               "<path d=\"m5.5 13.5 2.5-2.5 2.5 2.5\"/>";
    default:
        return NULL;
    }
}

wsap_icon_cache *wsap_icon_cache_create(void)
{
    wsap_icon_cache *cache = calloc(1u, sizeof(*cache));
    if (!cache) {
        return NULL;
    }
    cache->next_gen = 1u;
    cache->dpr = 1.0f;
    return cache;
}

static float sanitize_dpr(float dpr)
{
    return (isfinite(dpr) && dpr > 0.0f) ? dpr : 1.0f;
}

static uint32_t scale_icon_px(const wsap_icon_cache *cache, uint32_t logical_px)
{
    float dpr = cache ? sanitize_dpr(cache->dpr) : 1.0f;
    double scaled = (double)logical_px * (double)dpr;
    if (scaled < 1.0) {
        return 1u;
    }
    if (scaled > 4096.0) {
        return 4096u;
    }
    return (uint32_t)lround(scaled);
}

void wsap_icon_cache_set_dpr(wsap_icon_cache *cache, float dpr)
{
    if (!cache) {
        return;
    }
    cache->dpr = sanitize_dpr(dpr);
}

float wsap_icon_cache_dpr(const wsap_icon_cache *cache)
{
    return cache ? sanitize_dpr(cache->dpr) : 1.0f;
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
    for (size_t i = 0u; i < cache->count; i++) {
        free(cache->entries[i].pixels);
    }
    free(cache->entries);
    clear_path_entries(cache);
    free(cache);
}

static uint32_t *rasterize_svg_premul_argb(const uint8_t *svg, size_t len,
                                           uint32_t size_px);

bool wsap_icon_cache_get(wsap_icon_cache *cache,
                         wsap_icon_id id,
                         wui_tk_color color,
                         uint32_t size_px,
                         wui_tk_image_ref *out_ref)
{
    if (!cache || !out_ref || id < 0 || id >= WSAP_ICON_COUNT || size_px == 0u) {
        return false;
    }
    uint32_t key = wui_tk_color_to_argb32(color);
    for (size_t i = 0u; i < cache->count; i++) {
        const icon_cache_entry *e = &cache->entries[i];
        if (e->id == id && e->argb_key == key && e->size_px == size_px) {
            *out_ref = (wui_tk_image_ref){
                .pixels = e->pixels,
                .size = { (int32_t)size_px, (int32_t)size_px },
                .gen = e->gen,
            };
            return true;
        }
    }

    const char *body = icon_svg_body(id);
    if (!body) {
        return false;
    }
    char stroke[8];
    snprintf(stroke, sizeof(stroke), "#%02x%02x%02x", color.r, color.g, color.b);
    float opacity = (float)color.a / 255.0f;
    /* Scale stroke width inversely with output size so lines stay near 1 px
     * across 12-16 px icons instead of thinning into faint gray fuzz. */
    double stroke_w = 16.0 / (double)size_px;
    if (stroke_w < 1.05) {
        stroke_w = 1.05;
    } else if (stroke_w > 1.55) {
        stroke_w = 1.55;
    }
    char svg[1024];
    int n = snprintf(
        svg, sizeof(svg),
        "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 16 16\" "
        "width=\"%u\" height=\"%u\" fill=\"none\" stroke=\"%s\" "
        "stroke-opacity=\"%.3f\" stroke-width=\"%.2f\" "
        "stroke-linecap=\"round\" stroke-linejoin=\"round\">%s</svg>",
        size_px, size_px, stroke, (double)opacity, stroke_w, body);
    if (n <= 0 || (size_t)n >= sizeof(svg)) {
        return false;
    }

    uint32_t *argb = rasterize_svg_premul_argb((const uint8_t *)svg, (size_t)n, size_px);
    if (!argb) {
        return false;
    }

    if (cache->count == cache->cap) {
        size_t ncap = cache->cap ? cache->cap * 2u : 16u;
        icon_cache_entry *grown = realloc(cache->entries, ncap * sizeof(*grown));
        if (!grown) {
            free(argb);
            return false;
        }
        cache->entries = grown;
        cache->cap = ncap;
    }
    uint64_t gen = cache->next_gen++;
    cache->entries[cache->count++] = (icon_cache_entry){
        .id = id,
        .argb_key = key,
        .size_px = size_px,
        .pixels = argb,
        .gen = gen,
    };
    *out_ref = (wui_tk_image_ref){
        .pixels = argb,
        .size = { (int32_t)size_px, (int32_t)size_px },
        .gen = gen,
    };
    return true;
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
        const char *slash = strrchr(name_or_path, '/');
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
        } else if (name_has_ext_ci(name, ".py") || name_has_ext_ci(name, ".pyi") ||
                   name_has_ext_ci(name, ".ipynb")) {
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
                   name_has_ext_ci(name, ".sqlite") || name_has_ext_ci(name, ".sqlite3") ||
                   name_has_ext_ci(name, ".csv") || name_has_ext_ci(name, ".tsv") ||
                   name_has_ext_ci(name, ".parquet")) {
            id = WSAP_ICON_FILE_DB;
            if (th) col = th->hint;
        } else if (name_has_ext_ci(name, ".md") || name_has_ext_ci(name, ".markdown") ||
                   name_has_ext_ci(name, ".rst") || name_has_ext_ci(name, ".txt") ||
                   name_has_ext_ci(name, ".log") || strcasecmp(name, "LICENSE") == 0 ||
                   strncasecmp(name, "README", 6) == 0) {
            id = WSAP_ICON_FILE_TEXT;
            if (th) col = name_has_ext_ci(name, ".md") ? th->info : th->fg_muted;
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

/* Tree and row icon slots expose 16 px of inner width in theme.c, so 16 px
 * icons match 16x16 icon packs natively and 32x32 packs at an exact 2:1 ratio. */
static uint32_t resolve_slot_icon_size(uint32_t size_px, const char *slot_cls)
{
    if (size_px == 14u && slot_cls &&
        (strcmp(slot_cls, "ide-tree-icon-slot") == 0 ||
         strcmp(slot_cls, "ide-row-icon") == 0)) {
        return 16u;
    }
    return size_px;
}

void wsap_icon_add_widget(wsap_icon_cache *cache,
                          wui_tk_widget *parent,
                          wsap_icon_id id,
                          wui_tk_color color,
                          uint32_t size_px,
                          const char *slot_cls)
{
    if (!parent) return;
    wui_tk_widget *slot = wui_tk_row_new(parent);
    if (!slot) return;
    if (slot_cls) {
        wui_tk_widget_set_class(slot, slot_cls);
    }
    uint32_t resolved = scale_icon_px(cache, resolve_slot_icon_size(size_px, slot_cls));
    wui_tk_image_ref ref = { 0 };
    if (cache && wsap_icon_cache_get(cache, id, color, resolved, &ref)) {
        wui_tk_icon *ic = wui_tk_icon_new(slot);
        if (ic) {
            wui_tk_icon_set_image(ic, &ref);
            /* Pin physical size to the rasterized bitmap so wui_tk_icon renders
             * 1:1 on HiDPI displays instead of scaling by dpi_scale a second time. */
            wui_tk_widget_set_fixed_size(
                wui_tk_icon_widget(ic),
                (wui_tk_vec2i){ (int32_t)resolved, (int32_t)resolved });
        }
    }
}

#ifdef WSAP_HAS_RSVG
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
    if (src_w > 0.0 && src_h > 0.0 && fabs(src_w - src_h) > 1e-3) {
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

static uint32_t *rasterize_svg_premul_argb(const uint8_t *svg, size_t len,
                                           uint32_t size_px)
{
    if (!svg || len == 0u || size_px == 0u || size_px > 4096u) {
        return NULL;
    }
    GError *err = NULL;
    RsvgHandle *handle = rsvg_handle_new_from_data(svg, len, &err);
    if (!handle) {
        if (err) {
            g_error_free(err);
        }
        return NULL;
    }

    uint32_t ss = (size_px <= 16u) ? 4u : ((size_px <= 48u) ? 2u : 1u);
    uint32_t rw = size_px * ss;
    uint32_t rh = size_px * ss;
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
}
#else
static uint32_t *rasterize_svg_premul_argb(const uint8_t *svg, size_t len,
                                           uint32_t size_px)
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

static uint8_t *replace_current_color(const uint8_t *src, size_t len,
                                      wui_tk_color color, size_t *out_len)
{
    static const char needle[] = "currentColor";
    const size_t nlen = sizeof(needle) - 1u;
    bool found = false;
    if (len >= nlen) {
        for (size_t i = 0u; i + nlen <= len; i++) {
            if (match_ascii_ci(src + i, needle, nlen)) {
                found = true;
                break;
            }
        }
    }
    if (!found) {
        return NULL;
    }
    char hex[8];
    snprintf(hex, sizeof(hex), "#%02x%02x%02x", color.r, color.g, color.b);
    size_t cap = len + 64u;
    uint8_t *out = malloc(cap + 1u);
    if (!out) {
        return NULL;
    }
    size_t oi = 0u;
    for (size_t i = 0u; i < len;) {
        if (i + nlen <= len && match_ascii_ci(src + i, needle, nlen)) {
            if (oi + 7u >= cap) {
                cap *= 2u;
                uint8_t *grown = realloc(out, cap + 1u);
                if (!grown) {
                    free(out);
                    return NULL;
                }
                out = grown;
            }
            memcpy(out + oi, hex, 7u);
            oi += 7u;
            i += nlen;
        } else {
            if (oi + 1u >= cap) {
                cap *= 2u;
                uint8_t *grown = realloc(out, cap + 1u);
                if (!grown) {
                    free(out);
                    return NULL;
                }
                out = grown;
            }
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
    if (!cache || !svg_path || !svg_path[0] || !out_ref || size_px == 0u) {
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

    FILE *fp = fopen(svg_path, "rb");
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
                        argb = rasterize_svg_premul_argb(svg, slen, size_px);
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

static bool add_external_svg(wsap_icon_cache *cache, const wsap_theme *th,
                             wui_tk_widget *parent, const char *svg_path,
                             uint32_t size_px, const char *slot_cls)
{
    if (!cache || !parent || !svg_path || !svg_path[0]) {
        return false;
    }
    wui_tk_color tint = th ? th->fg_muted : wui_tk_rgb(160, 168, 180);
    uint32_t phys_px = scale_icon_px(cache, size_px);
    wui_tk_image_ref ref = { 0 };
    if (!wsap_icon_cache_get_path(cache, svg_path, tint, phys_px, &ref)) {
        return false;
    }
    wui_tk_widget *slot = wui_tk_row_new(parent);
    if (!slot) return true;
    if (slot_cls) {
        wui_tk_widget_set_class(slot, slot_cls);
    }
    wui_tk_icon *ic = wui_tk_icon_new(slot);
    if (ic) {
        wui_tk_icon_set_image(ic, &ref);
        wui_tk_widget_set_fixed_size(
            wui_tk_icon_widget(ic),
            (wui_tk_vec2i){ (int32_t)phys_px, (int32_t)phys_px });
    }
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
    uint32_t resolved = resolve_slot_icon_size(size_px, slot_cls);
    if (cache && cache->pack) {
        const char *svg = wsap_icon_pack_resolve_file(cache->pack, name_or_path);
        if (svg && add_external_svg(cache, theme, parent, svg, resolved, slot_cls)) {
            return;
        }
    }
    wsap_icon_id fid = WSAP_ICON_FILE;
    wui_tk_color fcol = theme ? theme->fg_muted : wui_tk_rgb(140, 148, 160);
    wsap_icon_for_file(theme, name_or_path, &fid, &fcol);
    wsap_icon_add_widget(cache, parent, fid, fcol, resolved, slot_cls);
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
    uint32_t resolved = resolve_slot_icon_size(size_px, slot_cls);
    if (cache && cache->pack) {
        const char *svg = wsap_icon_pack_resolve_folder(cache->pack, name, expanded);
        if (svg && add_external_svg(cache, theme, parent, svg, resolved, slot_cls)) {
            return;
        }
    }
    wsap_icon_add_widget(cache, parent,
                         expanded ? WSAP_ICON_FOLDER_OPEN : WSAP_ICON_FOLDER,
                         fallback_tint, resolved, slot_cls);
}
