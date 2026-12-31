#define _POSIX_C_SOURCE 200809L

#include "ui/dnd.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include <wui_tk/color.h>
#include <wui_tk/dpi.h>
#include <wui_tk/scene.h>
#include <wui_tk/unicode.h>
#include <wui_tk/widget_text.h>

#define WSAP_DND_SPRING_OMEGA 34.0f
#define WSAP_DND_SPRING_ZETA 0.88f
#define WSAP_DND_SPRING_EPSILON 0.25f

#define WSAP_DND_DUR_PICKUP_MS 140u
#define WSAP_DND_DUR_FADE_IN_MS 120u
#define WSAP_DND_DUR_PREVIEW_MOVE_MS 170u
#define WSAP_DND_DUR_PREVIEW_FADE_MS 120u
#define WSAP_DND_DUR_PILL_MOVE_MS 140u
#define WSAP_DND_DUR_PILL_FADE_MS 100u
#define WSAP_DND_DUR_HIDE_FADE_MS 130u
#define WSAP_DND_DUR_DROP_SETTLE_MS 140u
#define WSAP_DND_DUR_CANCEL_SETTLE_MS 210u

#define WSAP_DND_CARD_H_PX 30
#define WSAP_DND_CARD_RADIUS_PX 8
#define WSAP_DND_CARD_PAD_X_PX 10
#define WSAP_DND_CARD_ICON_PX 16
#define WSAP_DND_CARD_ICON_GAP_PX 6
#define WSAP_DND_CARD_BADGE_GAP_PX 8
#define WSAP_DND_CARD_MIN_W_PX 96
#define WSAP_DND_CARD_MAX_W_PX 360
#define WSAP_DND_CURSOR_OFFSET_X_PX 14.0f
#define WSAP_DND_CURSOR_OFFSET_Y_PX 12.0f
#define WSAP_DND_VIEWPORT_PAD_PX 8.0f

static float clamp_f32(float v, float lo, float hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static int32_t round_i32(float v)
{
    return (int32_t)(v >= 0.0f ? (v + 0.5f) : (v - 0.5f));
}

static uint8_t scale_alpha(uint8_t base, float opacity)
{
    float a = (float)base * clamp_f32(opacity, 0.0f, 1.0f);
    if (a <= 0.0f) return 0u;
    if (a >= 255.0f) return 255u;
    return (uint8_t)(a + 0.5f);
}

static wui_tk_color with_alpha(wui_tk_color c, uint8_t a)
{
    return wui_tk_rgba(c.r, c.g, c.b, a);
}

static wui_tk_color lerp_color(wui_tk_color a, wui_tk_color b, float t)
{
    float u = clamp_f32(t, 0.0f, 1.0f);
    float inv = 1.0f - u;
    return wui_tk_rgba(
        (uint8_t)round_i32((float)a.r * inv + (float)b.r * u),
        (uint8_t)round_i32((float)a.g * inv + (float)b.g * u),
        (uint8_t)round_i32((float)a.b * inv + (float)b.b * u),
        (uint8_t)round_i32((float)a.a * inv + (float)b.a * u));
}

static bool rect_equal(wui_tk_rect2i a, wui_tk_rect2i b)
{
    return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
}

static bool is_pane_preview_target(wsap_dnd_target_kind kind)
{
    return kind == WSAP_DND_TARGET_PANE_CENTER ||
           kind == WSAP_DND_TARGET_PANE_LEFT ||
           kind == WSAP_DND_TARGET_PANE_RIGHT ||
           kind == WSAP_DND_TARGET_PANE_TOP ||
           kind == WSAP_DND_TARGET_PANE_BOTTOM ||
           kind == WSAP_DND_TARGET_BOTTOM_TERM_DOCK ||
           kind == WSAP_DND_TARGET_DOCK_HEADER;
}

static bool is_insert_line_target(wsap_dnd_target_kind kind)
{
    return kind == WSAP_DND_TARGET_TAB_BAR ||
           kind == WSAP_DND_TARGET_BOTTOM_TERM_BAR ||
           kind == WSAP_DND_TARGET_DOCK_HEADER;
}

static bool target_equal(const wsap_dnd_target *a, const wsap_dnd_target *b)
{
    if (a->kind != b->kind) return false;
    switch (a->kind) {
    case WSAP_DND_TARGET_NONE:
        return true;
    case WSAP_DND_TARGET_TAB_BAR:
        return a->pane_idx == b->pane_idx &&
               a->insert_idx == b->insert_idx &&
               a->line_x == b->line_x &&
               a->line_y == b->line_y &&
               a->line_h == b->line_h;
    case WSAP_DND_TARGET_BOTTOM_TERM_BAR:
        return a->insert_idx == b->insert_idx &&
               a->line_x == b->line_x &&
               a->line_y == b->line_y &&
               a->line_h == b->line_h;
    case WSAP_DND_TARGET_DOCK_HEADER:
        return a->dst_dock == b->dst_dock &&
               a->insert_idx == b->insert_idx &&
               a->line_x == b->line_x &&
               a->line_y == b->line_y &&
               a->line_h == b->line_h &&
               rect_equal(a->preview_rect, b->preview_rect);
    case WSAP_DND_TARGET_TREE_DIR:
        return rect_equal(a->row_rect, b->row_rect) &&
               strcmp(a->target_path, b->target_path) == 0;
    default:
        return a->pane_idx == b->pane_idx &&
               rect_equal(a->preview_rect, b->preview_rect);
    }
}

static wui_tk_vec2f ghost_anchor_for_pointer(const wsap_dnd *dnd, wui_tk_vec2i pos)
{
    float scale = wui_tk_widget_scale(&dnd->overlay);
    float x = (float)pos.x + WSAP_DND_CURSOR_OFFSET_X_PX * scale;
    float y = (float)pos.y + WSAP_DND_CURSOR_OFFSET_Y_PX * scale;
    wui_tk_rect2i b = dnd->overlay.bounds;
    if (b.width > 0 && b.height > 0) {
        float pad = WSAP_DND_VIEWPORT_PAD_PX * scale;
        float max_x = (float)b.width - 180.0f * scale - pad;
        float max_y = (float)b.height - WSAP_DND_CARD_H_PX * scale - pad;
        x = clamp_f32(x, pad, fmaxf(pad, max_x));
        y = clamp_f32(y, pad, fmaxf(pad, max_y));
    }
    return wui_tk_vec2f_make(x, y);
}

static wui_tk_vec2f ghost_origin(const wsap_dnd *dnd)
{
    wui_tk_rect2i rect = dnd->origin_rect;
    float scale = wui_tk_widget_scale(&dnd->overlay);
    wui_tk_vec2f center = wui_tk_vec2f_make((float)dnd->press_pos.x, (float)dnd->press_pos.y);
    if (rect.width > 0 && rect.height > 0) {
        center.x = (float)rect.x + (float)rect.width * 0.5f;
        center.y = (float)rect.y + (float)rect.height * 0.5f;
    }
    return wui_tk_vec2f_make(center.x - 64.0f * scale,
                             center.y - WSAP_DND_CARD_H_PX * 0.5f * scale);
}

static void rect_anim_clear(wsap_dnd_rect_anim *ra)
{
    memset(ra, 0, sizeof(*ra));
}

static void rect_anim_retarget(wsap_dnd_rect_anim *ra,
                               wui_tk_rect2i rect,
                               float opacity,
                               uint32_t now_ms,
                               uint16_t move_ms,
                               uint16_t fade_ms)
{
    if (opacity > 0.0f && rect.width > 0 && rect.height > 0) {
        float cur_op = ra->opacity.initialized
            ? wui_tk_scalar_anim_sample(&ra->opacity, now_ms)
            : 0.0f;
        /* Snap bounds when fading in from hidden so previews do not fly in from (0, 0). */
        uint16_t geom_ms = (!ra->snapped || cur_op < 0.04f) ? 0u : move_ms;
        wui_tk_scalar_anim_retarget(&ra->x, (float)rect.x, now_ms, geom_ms, WUI_TK_EASING_OUT_EXPO);
        wui_tk_scalar_anim_retarget(&ra->y, (float)rect.y, now_ms, geom_ms, WUI_TK_EASING_OUT_EXPO);
        wui_tk_scalar_anim_retarget(&ra->w, (float)rect.width, now_ms, geom_ms, WUI_TK_EASING_OUT_EXPO);
        wui_tk_scalar_anim_retarget(&ra->h, (float)rect.height, now_ms, geom_ms, WUI_TK_EASING_OUT_EXPO);
        wui_tk_scalar_anim_retarget(&ra->opacity, opacity, now_ms, fade_ms, WUI_TK_EASING_OUT_EXPO);
        ra->snapped = true;
    } else if (ra->snapped) {
        wui_tk_scalar_anim_retarget(&ra->opacity, 0.0f, now_ms, fade_ms, WUI_TK_EASING_OUT_EXPO);
    }
}

static bool rect_anim_active(const wsap_dnd_rect_anim *ra, uint32_t now_ms)
{
    return wui_tk_scalar_anim_is_active(&ra->x, now_ms) ||
           wui_tk_scalar_anim_is_active(&ra->y, now_ms) ||
           wui_tk_scalar_anim_is_active(&ra->w, now_ms) ||
           wui_tk_scalar_anim_is_active(&ra->h, now_ms) ||
           wui_tk_scalar_anim_is_active(&ra->opacity, now_ms);
}

static bool rect_anim_sample(const wsap_dnd_rect_anim *ra,
                             uint32_t now_ms,
                             wui_tk_rect2i *out_rect,
                             float *out_opacity)
{
    if (!ra->snapped) return false;
    float op = clamp_f32(wui_tk_scalar_anim_sample(&ra->opacity, now_ms), 0.0f, 1.0f);
    if (op <= 0.005f) return false;
    int32_t x = round_i32(wui_tk_scalar_anim_sample(&ra->x, now_ms));
    int32_t y = round_i32(wui_tk_scalar_anim_sample(&ra->y, now_ms));
    int32_t w = round_i32(wui_tk_scalar_anim_sample(&ra->w, now_ms));
    int32_t h = round_i32(wui_tk_scalar_anim_sample(&ra->h, now_ms));
    if (w <= 0 || h <= 0) return false;
    *out_rect = wui_tk_rect2i_make(x, y, w, h);
    *out_opacity = op;
    return true;
}

static void line_anim_clear(wsap_dnd_line_anim *la)
{
    memset(la, 0, sizeof(*la));
}

static void line_anim_retarget(wsap_dnd_line_anim *la,
                               int32_t x,
                               int32_t y,
                               int32_t h,
                               float opacity,
                               uint32_t now_ms,
                               uint16_t move_ms,
                               uint16_t fade_ms)
{
    if (opacity > 0.0f && h > 0) {
        float cur_op = la->opacity.initialized
            ? wui_tk_scalar_anim_sample(&la->opacity, now_ms)
            : 0.0f;
        uint16_t geom_ms = (!la->snapped || cur_op < 0.04f) ? 0u : move_ms;
        wui_tk_scalar_anim_retarget(&la->x, (float)x, now_ms, geom_ms, WUI_TK_EASING_OUT_EXPO);
        wui_tk_scalar_anim_retarget(&la->y, (float)y, now_ms, geom_ms, WUI_TK_EASING_OUT_EXPO);
        wui_tk_scalar_anim_retarget(&la->h, (float)h, now_ms, geom_ms, WUI_TK_EASING_OUT_EXPO);
        wui_tk_scalar_anim_retarget(&la->opacity, opacity, now_ms, fade_ms, WUI_TK_EASING_OUT_EXPO);
        la->snapped = true;
    } else if (la->snapped) {
        wui_tk_scalar_anim_retarget(&la->opacity, 0.0f, now_ms, fade_ms, WUI_TK_EASING_OUT_EXPO);
    }
}

static bool line_anim_active(const wsap_dnd_line_anim *la, uint32_t now_ms)
{
    return wui_tk_scalar_anim_is_active(&la->x, now_ms) ||
           wui_tk_scalar_anim_is_active(&la->y, now_ms) ||
           wui_tk_scalar_anim_is_active(&la->h, now_ms) ||
           wui_tk_scalar_anim_is_active(&la->opacity, now_ms);
}

static bool line_anim_sample(const wsap_dnd_line_anim *la,
                             uint32_t now_ms,
                             int32_t *out_x,
                             int32_t *out_y,
                             int32_t *out_h,
                             float *out_opacity)
{
    if (!la->snapped) return false;
    float op = clamp_f32(wui_tk_scalar_anim_sample(&la->opacity, now_ms), 0.0f, 1.0f);
    if (op <= 0.005f) return false;
    int32_t h = round_i32(wui_tk_scalar_anim_sample(&la->h, now_ms));
    if (h <= 0) return false;
    *out_x = round_i32(wui_tk_scalar_anim_sample(&la->x, now_ms));
    *out_y = round_i32(wui_tk_scalar_anim_sample(&la->y, now_ms));
    *out_h = h;
    *out_opacity = op;
    return true;
}

static void apply_target_anims(wsap_dnd *dnd, const wsap_dnd_target *next, uint32_t now_ms)
{
    if (is_pane_preview_target(next->kind) &&
        next->preview_rect.width > 0 && next->preview_rect.height > 0) {
        rect_anim_retarget(&dnd->preview, next->preview_rect, 1.0f, now_ms,
                           WSAP_DND_DUR_PREVIEW_MOVE_MS, WSAP_DND_DUR_PREVIEW_FADE_MS);
    } else {
        rect_anim_retarget(&dnd->preview, (wui_tk_rect2i){0}, 0.0f, now_ms,
                           WSAP_DND_DUR_PREVIEW_MOVE_MS, WSAP_DND_DUR_HIDE_FADE_MS);
    }

    if (is_insert_line_target(next->kind) && next->line_h > 0) {
        line_anim_retarget(&dnd->insert_line, next->line_x, next->line_y, next->line_h, 1.0f,
                           now_ms, WSAP_DND_DUR_PILL_MOVE_MS, WSAP_DND_DUR_PILL_FADE_MS);
    } else {
        line_anim_retarget(&dnd->insert_line, 0, 0, 0, 0.0f,
                           now_ms, WSAP_DND_DUR_PILL_MOVE_MS, WSAP_DND_DUR_HIDE_FADE_MS);
    }

    if (next->kind == WSAP_DND_TARGET_TREE_DIR) {
        rect_anim_retarget(&dnd->tree_row, next->row_rect, 1.0f, now_ms,
                           WSAP_DND_DUR_PILL_MOVE_MS, WSAP_DND_DUR_PILL_FADE_MS);
    } else {
        rect_anim_retarget(&dnd->tree_row, (wui_tk_rect2i){0}, 0.0f, now_ms,
                           WSAP_DND_DUR_PILL_MOVE_MS, WSAP_DND_DUR_HIDE_FADE_MS);
    }

    if (next->kind != WSAP_DND_TARGET_NONE) {
        dnd->badge_target = *next;
        wui_tk_scalar_anim_retarget(&dnd->badge_opacity, 1.0f, now_ms,
                                    WSAP_DND_DUR_PREVIEW_FADE_MS, WUI_TK_EASING_OUT_EXPO);
    } else {
        wui_tk_scalar_anim_retarget(&dnd->badge_opacity, 0.0f, now_ms,
                                    WSAP_DND_DUR_HIDE_FADE_MS, WUI_TK_EASING_OUT_EXPO);
    }
}

static void fade_all_targets(wsap_dnd *dnd, uint32_t now_ms, uint16_t fade_ms)
{
    rect_anim_retarget(&dnd->preview, (wui_tk_rect2i){0}, 0.0f, now_ms, fade_ms, fade_ms);
    line_anim_retarget(&dnd->insert_line, 0, 0, 0, 0.0f, now_ms, fade_ms, fade_ms);
    rect_anim_retarget(&dnd->tree_row, (wui_tk_rect2i){0}, 0.0f, now_ms, fade_ms, fade_ms);
    wui_tk_scalar_anim_retarget(&dnd->badge_opacity, 0.0f, now_ms, fade_ms, WUI_TK_EASING_OUT_EXPO);
}

static void evaluate_target(wsap_dnd *dnd, wui_tk_vec2i pos, uint32_t now_ms, bool force_anims)
{
    wsap_dnd_target next = {0};
    if (dnd->cb.hit_test) {
        if (!dnd->cb.hit_test(dnd->cb.ud, pos, &dnd->payload, &next)) {
            memset(&next, 0, sizeof(next));
        }
    }
    if (force_anims || !target_equal(&dnd->target, &next)) {
        dnd->target = next;
        apply_target_anims(dnd, &next, now_ms);
    }
}

static void invalidate_overlay(wsap_dnd *dnd)
{
    if (dnd && dnd->initialized) {
        wui_tk_widget_invalidate_flags(&dnd->overlay, WUI_TK_WIDGET_INVALIDATE_PAINT);
    }
}

static void reset_to_idle(wsap_dnd *dnd)
{
    dnd->phase = WSAP_DND_PHASE_IDLE;
    memset(&dnd->payload, 0, sizeof(dnd->payload));
    memset(&dnd->target, 0, sizeof(dnd->target));
    memset(&dnd->badge_target, 0, sizeof(dnd->badge_target));
    dnd->last_tick_ms = 0u;
    rect_anim_clear(&dnd->preview);
    line_anim_clear(&dnd->insert_line);
    rect_anim_clear(&dnd->tree_row);
    memset(&dnd->ghost_x, 0, sizeof(dnd->ghost_x));
    memset(&dnd->ghost_y, 0, sizeof(dnd->ghost_y));
    memset(&dnd->ghost_scale, 0, sizeof(dnd->ghost_scale));
    memset(&dnd->ghost_opacity, 0, sizeof(dnd->ghost_opacity));
    memset(&dnd->badge_opacity, 0, sizeof(dnd->badge_opacity));
    memset(&dnd->ghost_cache, 0, sizeof(dnd->ghost_cache));
    if (dnd->initialized) {
        wui_tk_widget_set_hidden(&dnd->overlay, true);
    }
}

static wui_tk_grid_text_style ghost_grid(const wui_tk_font_text_style *font)
{
    return (wui_tk_grid_text_style){
        .advance = wui_tk_max_i32(1, round_i32(font->size_px * 0.56f)),
        .cell_h = wui_tk_max_i32(1, round_i32(font->size_px * 1.25f)),
        .flags = font->weight >= 600u ? WUI_TK_GRID_TEXT_BOLD : WUI_TK_GRID_TEXT_PLAIN,
    };
}

static float measure_text_w(wui_tk_font_session *fonts, const wui_tk_font_text_style *font,
                            const char *s, size_t len)
{
    if (!s || len == 0u) return 0.0f;
    wui_tk_str text = wui_tk_str_from(s, len);
    wui_tk_font_text_extent ext = {0};
    if (fonts && wui_tk_font_measure_text_px(fonts, font, text, 0.0f, &ext) == WUI_TK_OK) {
        return ext.width_px;
    }
    return (float)wui_tk_utf8_run_cells(text) * (float)ghost_grid(font).advance;
}

static void draw_text_px(wui_tk_paint_context *paint, wui_tk_font_session *fonts,
                         wui_tk_rect2i box, wui_tk_str text,
                         const wui_tk_font_text_style *font, wui_tk_color color)
{
    wui_tk_grid_text_style grid = {0};
    if (!fonts) {
        grid = ghost_grid(font);
        box.y += (box.height - grid.cell_h) / 2;
        box.height = grid.cell_h;
    }
    wui_tk_paint_font_px(paint, box, text, color, fonts ? font : NULL, grid);
}

static size_t utf8_floor_boundary(const char *src, size_t idx)
{
    while (idx > 0u && (((unsigned char)src[idx] & 0xC0u) == 0x80u)) {
        idx--;
    }
    return idx;
}

static size_t truncate_utf8_to_width(wui_tk_font_session *fonts,
                                     const wui_tk_font_text_style *font,
                                     const char *src,
                                     size_t src_len,
                                     float full_w,
                                     float max_w,
                                     char *out,
                                     size_t out_cap,
                                     float *out_w)
{
    if (out_w) *out_w = 0.0f;
    if (!src || !out || out_cap == 0u) return 0u;
    if (src_len == 0u) {
        out[0] = '\0';
        return 0u;
    }
    if (src_len < out_cap && full_w <= max_w) {
        memcpy(out, src, src_len);
        out[src_len] = '\0';
        if (out_w) *out_w = full_w;
        return src_len;
    }
    const char *ell = "...";
    size_t ell_len = 3u;
    if (out_cap <= ell_len + 1u) {
        out[0] = '\0';
        return 0u;
    }
    float ell_w = measure_text_w(fonts, font, ell, ell_len);
    size_t max_keep = src_len < (out_cap - ell_len - 1u) ? src_len : (out_cap - ell_len - 1u);
    max_keep = utf8_floor_boundary(src, max_keep);

    /* Binary-search the longest UTF-8 prefix that fits alongside "...". */
    size_t lo = 0u;
    size_t hi = max_keep;
    size_t best = 0u;
    if (ell_w <= max_w && max_keep > 0u) {
        while (lo <= hi) {
            size_t mid_raw = lo + (hi - lo) / 2u;
            size_t mid = utf8_floor_boundary(src, mid_raw);
            if (mid < lo) {
                mid = mid_raw;
                while (mid < hi && (((unsigned char)src[mid] & 0xC0u) == 0x80u)) {
                    mid++;
                }
            }
            float w = mid > 0u ? measure_text_w(fonts, font, src, mid) : 0.0f;
            if (w + ell_w <= max_w) {
                best = mid;
                size_t next = mid + 1u;
                while (next <= hi && (((unsigned char)src[next] & 0xC0u) == 0x80u)) {
                    next++;
                }
                if (next > hi) break;
                lo = next;
            } else {
                if (mid == 0u || mid <= lo) break;
                hi = mid - 1u;
            }
        }
    }
    if (best > 0u) {
        memcpy(out, src, best);
    }
    memcpy(out + best, ell, ell_len);
    out[best + ell_len] = '\0';
    size_t total_len = best + ell_len;
    if (out_w) {
        *out_w = measure_text_w(fonts, font, out, total_len);
    }
    return total_len;
}

static void resolve_ghost_palette(const wsap_theme *theme,
                                  bool *out_dark,
                                  wui_tk_color *out_elevated,
                                  wui_tk_color *out_border,
                                  wui_tk_color *out_fg,
                                  wui_tk_color *out_fg_muted,
                                  wui_tk_color *out_accent)
{
    if (theme) {
        *out_dark = theme->dark;
        *out_elevated = theme->elevated;
        *out_border = theme->border;
        *out_fg = theme->fg;
        *out_fg_muted = theme->fg_muted;
        *out_accent = theme->accent;
    } else {
        *out_dark = true;
        *out_elevated = wui_tk_rgb(44, 49, 60);
        *out_border = wui_tk_rgb(62, 68, 81);
        *out_fg = wui_tk_rgb(171, 178, 191);
        *out_fg_muted = wui_tk_rgb(127, 132, 142);
        *out_accent = wui_tk_rgb(97, 175, 239);
    }
}

static void resolve_payload_icon(const wsap_dnd *dnd,
                                 wui_tk_color fg_muted,
                                 wui_tk_color accent,
                                 wsap_icon_id *out_id,
                                 wui_tk_color *out_tint)
{
    const wsap_dnd_payload *p = &dnd->payload;
    if (p->icon_id > WSAP_ICON_CHEVRON_RIGHT && p->icon_id < WSAP_ICON_COUNT) {
        *out_id = p->icon_id;
        *out_tint = (p->kind == WSAP_DND_DIR || p->is_dir ||
                     p->kind == WSAP_DND_DOCK_TERM ||
                     p->kind == WSAP_DND_DOCK_PANEL)
            ? accent
            : fg_muted;
        return;
    }
    if (p->kind == WSAP_DND_DIR || p->is_dir) {
        *out_id = WSAP_ICON_FOLDER;
        *out_tint = accent;
        return;
    }
    if (p->kind == WSAP_DND_DOCK_TERM) {
        *out_id = WSAP_ICON_FILE_TERMINAL;
        *out_tint = accent;
        return;
    }
    if (p->kind == WSAP_DND_DOCK_PANEL) {
        *out_id = WSAP_ICON_FILE_GEAR;
        *out_tint = accent;
        return;
    }
    const char *name = p->path[0] ? p->path : p->label;
    if (name[0]) {
        wsap_icon_for_file(dnd->theme, name, out_id, out_tint);
    } else {
        *out_id = WSAP_ICON_FILE;
        *out_tint = fg_muted;
    }
}

static void paint_fallback_icon(wui_tk_scene *scene,
                                wui_tk_rect2i box,
                                const wsap_dnd_payload *p,
                                wui_tk_color tint,
                                float opacity)
{
    uint8_t a = scale_alpha(220u, opacity);
    if (a == 0u) return;
    wui_tk_color c = with_alpha(tint, a);
    float scale = (float)box.width / WSAP_DND_CARD_ICON_PX;
    wui_tk_vec2i origin = wui_tk_vec2i_make(box.x, box.y);
    int32_t stroke = wui_tk_max_i32(1, wui_tk_snap_px(scale, 1));
    int32_t radius = wui_tk_snap_px(scale, 2);
    if (p->kind == WSAP_DND_DIR || p->is_dir) {
        wui_tk_rect2i tab = wui_tk_rect_to_px(scale, wui_tk_rect2f_make(2, 3, 6, 3));
        wui_tk_rect2i body = wui_tk_rect_to_px(scale, wui_tk_rect2f_make(2, 5, 12, 8));
        wui_tk_scene_add_rounded_rect_px(scene, wui_tk_rect2i_translate(tab, origin), stroke, c);
        wui_tk_scene_add_rounded_rect_stroke_px(scene, wui_tk_rect2i_translate(body, origin),
                                                radius, stroke, c);
    } else {
        wui_tk_rect2i doc = wui_tk_rect_to_px(scale, wui_tk_rect2f_make(3, 2, 10, 12));
        wui_tk_scene_add_rounded_rect_stroke_px(scene, wui_tk_rect2i_translate(doc, origin),
                                                radius, stroke, c);
    }
}

static void paint_preview_rect(wui_tk_scene *scene,
                               wui_tk_rect2i rect,
                               wui_tk_color accent,
                               bool dark,
                               int32_t radius,
                               int32_t stroke,
                               float opacity)
{
    uint8_t fill_a = scale_alpha(dark ? 40u : 34u, opacity);
    uint8_t stroke_a = scale_alpha(208u, opacity);
    if (fill_a > 0u) {
        wui_tk_scene_add_rounded_rect_px(scene, rect, radius, with_alpha(accent, fill_a));
    }
    if (stroke_a > 0u) {
        wui_tk_scene_add_rounded_rect_stroke_px(scene, rect, radius, stroke, with_alpha(accent, stroke_a));
    }
}

static void paint_insert_line(wui_tk_scene *scene,
                              float scale,
                              int32_t x,
                              int32_t y,
                              int32_t h,
                              wui_tk_color accent,
                              float opacity)
{
    uint8_t a = scale_alpha(255u, opacity);
    if (a == 0u) return;
    wui_tk_color c = with_alpha(accent, a);
    int32_t width = wui_tk_snap_px(scale, 2);
    int32_t radius = wui_tk_snap_px(scale, 3);
    wui_tk_rect2i bar = wui_tk_rect2i_make(x - width / 2, y, width, h);
    wui_tk_scene_add_rounded_rect_px(scene, bar, wui_tk_snap_px(scale, 1), c);
    wui_tk_scene_add_circle_px(scene, wui_tk_vec2i_make(x, y + width), radius, accent, a);
    wui_tk_scene_add_circle_px(scene, wui_tk_vec2i_make(x, y + h - width), radius, accent, a);
}

static void paint_ghost_card(wsap_dnd *dnd,
                             wui_tk_paint_context *paint,
                             uint32_t now_ms,
                             bool dark,
                             wui_tk_color elevated,
                             wui_tk_color border,
                             wui_tk_color fg,
                             wui_tk_color fg_muted,
                             wui_tk_color accent)
{
    float opacity = clamp_f32(wui_tk_scalar_anim_sample(&dnd->ghost_opacity, now_ms), 0.0f, 1.0f);
    if (opacity <= 0.005f) return;

    float zoom = clamp_f32(wui_tk_scalar_anim_sample(&dnd->ghost_scale, now_ms), 0.75f, 1.15f);
    float dpr = wui_tk_widget_scale(&dnd->overlay);
    float card_scale = dpr * zoom;
    float badge_op = clamp_f32(wui_tk_scalar_anim_sample(&dnd->badge_opacity, now_ms), 0.0f, 1.0f);
    const char *badge = (badge_op > 0.02f)
        ? wsap_dnd_target_badge_for(&dnd->payload, &dnd->badge_target)
        : NULL;

    /* Keep text and rasterized icon lookups fixed at the lifted scale (1.04x)
     * rather than tracking every transient zoom value so pickup/drop/cancel
     * animations never churn CoreText fonts, glyph atlas pages, or AppKit SVG
     * rasterizations on every frame. The icon quad scales linearly on the GPU,
     * and the card frame/padding animate smoothly around crisp text. */
    const float lifted_zoom = 1.04f;
    wui_tk_font_text_style label_font = wui_tk_widget_text_font(&dnd->overlay, (wui_tk_text_spec){
        .role = WUI_TK_FONT_REGULAR, .weight = 500u, .size = 12.0f * lifted_zoom,
    });
    wui_tk_font_text_style badge_font = wui_tk_widget_text_font(&dnd->overlay, (wui_tk_text_spec){
        .role = WUI_TK_FONT_BOLD, .weight = 600u, .size = 11.0f * lifted_zoom,
    });

    wsap_dnd_ghost_cache *gc = &dnd->ghost_cache;
    uint64_t font_epoch = 0u;
    if (dnd->fonts) {
        wui_tk_font_get_epoch(dnd->fonts, &font_epoch);
    }
    if (gc->fonts != dnd->fonts || gc->font_epoch != font_epoch || gc->dpr != dpr) {
        gc->fonts = dnd->fonts;
        gc->font_epoch = font_epoch;
        gc->dpr = dpr;
        gc->badge_valid = false;
        gc->full_label_valid = false;
        gc->trunc_valid = false;
    }

    int32_t pad_x = wui_tk_snap_px(card_scale, WSAP_DND_CARD_PAD_X_PX);
    int32_t icon_sz = wui_tk_snap_px(card_scale, WSAP_DND_CARD_ICON_PX);
    uint32_t raster_icon_sz =
        (uint32_t)wui_tk_max_i32(1, wui_tk_snap_px(dpr * lifted_zoom, WSAP_DND_CARD_ICON_PX));
    int32_t icon_gap = wui_tk_snap_px(card_scale, WSAP_DND_CARD_ICON_GAP_PX);
    int32_t fixed_w = pad_x * 2 + icon_sz + icon_gap;
    int32_t badge_pad = wui_tk_snap_px(card_scale, 7);
    int32_t pill_w = 0;
    size_t badge_len = 0u;
    if (badge) {
        if (!gc->badge_valid ||
            (gc->badge_ptr != badge && strcmp(gc->badge_text, badge) != 0)) {
            size_t blen = strlen(badge);
            float bw = measure_text_w(dnd->fonts, &badge_font, badge, blen);
            gc->badge_ptr = badge;
            size_t copy_n = blen < sizeof(gc->badge_text) - 1u ? blen : sizeof(gc->badge_text) - 1u;
            if (copy_n > 0u) memcpy(gc->badge_text, badge, copy_n);
            gc->badge_text[copy_n] = '\0';
            gc->badge_len = blen;
            gc->badge_w = bw;
            gc->badge_valid = true;
        }
        badge_len = gc->badge_len;
        pill_w = (int32_t)ceilf(gc->badge_w) + badge_pad * 2;
        fixed_w += wui_tk_snap_px(card_scale, WSAP_DND_CARD_BADGE_GAP_PX) + pill_w;
    }

    int32_t max_w = wui_tk_snap_px(card_scale, WSAP_DND_CARD_MAX_W_PX);
    int32_t overhang = wui_tk_snap_px(card_scale, 2);
    int32_t max_label_w = wui_tk_max_i32(wui_tk_snap_px(card_scale, 32), max_w - fixed_w - overhang);
    const char *raw_label = dnd->payload.label[0] ? dnd->payload.label : "Item";
    if (!gc->full_label_valid || strcmp(gc->raw_label, raw_label) != 0) {
        size_t rlen = strlen(raw_label);
        size_t copy_n = rlen < sizeof(gc->raw_label) - 1u ? rlen : sizeof(gc->raw_label) - 1u;
        if (copy_n > 0u) memcpy(gc->raw_label, raw_label, copy_n);
        gc->raw_label[copy_n] = '\0';
        gc->raw_label_len = copy_n;
        gc->full_label_w = measure_text_w(dnd->fonts, &label_font, gc->raw_label, gc->raw_label_len);
        gc->full_label_valid = true;
        gc->trunc_valid = false;
    }

    const char *label_ptr = gc->raw_label;
    size_t label_len = gc->raw_label_len;
    int32_t label_w = (int32_t)ceilf(gc->full_label_w);
    if (gc->full_label_w > (float)max_label_w) {
        if (!gc->trunc_valid || gc->trunc_max_w != max_label_w) {
            float tw = 0.0f;
            gc->trunc_len = truncate_utf8_to_width(
                dnd->fonts, &label_font, gc->raw_label, gc->raw_label_len,
                gc->full_label_w, (float)max_label_w,
                gc->trunc_label, sizeof(gc->trunc_label), &tw);
            gc->trunc_w = (int32_t)ceilf(tw);
            gc->trunc_max_w = max_label_w;
            gc->trunc_valid = true;
        }
        label_ptr = gc->trunc_label;
        label_len = gc->trunc_len;
        label_w = gc->trunc_w;
    }
    int32_t card_w = wui_tk_clamp_i32(fixed_w + label_w,
                                      wui_tk_snap_px(card_scale, WSAP_DND_CARD_MIN_W_PX), max_w);
    int32_t card_h = wui_tk_snap_px(card_scale, WSAP_DND_CARD_H_PX);
    int32_t radius = wui_tk_snap_px(card_scale, WSAP_DND_CARD_RADIUS_PX);
    int32_t stroke = wui_tk_max_i32(1, wui_tk_snap_px(card_scale, 1));
    /* Keep the unzoomed card's center fixed relative to the spring. */
    float inset = (1.0f / zoom - 1.0f) * 0.5f;
    wui_tk_rect2i card = wui_tk_rect2i_make(
        round_i32(dnd->ghost_x.position + (float)card_w * inset),
        round_i32(dnd->ghost_y.position + (float)card_h * inset), card_w, card_h);

    /* Spring velocity is already in device pixels per second. */
    int32_t shadow_dx = round_i32(clamp_f32(-dnd->ghost_x.velocity * 0.004f, -3.0f * dpr, 3.0f * dpr));
    int32_t shadow_dy = round_i32(4.0f * dpr + clamp_f32(-dnd->ghost_y.velocity * 0.003f,
                                                       -2.0f * dpr, 2.0f * dpr));
    uint8_t shadow_a = scale_alpha(dark ? 112u : 68u, opacity);
    if (shadow_a > 0u) {
        wui_tk_rect2i shadow_box = wui_tk_rect2i_make(
            card.x + shadow_dx, card.y + shadow_dy, card.width, card.height);
        wui_tk_scene_add_shadow_px(paint->scene, shadow_box, radius,
                                   wui_tk_snap_px(dpr, WSAP_DND_GHOST_SHADOW_BLUR_PX),
                                   wui_tk_rgba(0, 0, 0, shadow_a));
    }

    wui_tk_color stroke_rgb = lerp_color(border, accent, badge_op);
    uint8_t fill_a = scale_alpha(244u, opacity);
    uint8_t stroke_a = scale_alpha(badge_op > 0.02f ? 225u : 190u, opacity);
    wui_tk_scene_add_rounded_rect_px(paint->scene, card, radius,
                                     with_alpha(elevated, fill_a));
    wui_tk_scene_add_rounded_rect_stroke_px(paint->scene, card, radius, stroke,
                                            with_alpha(stroke_rgb, stroke_a));

    int32_t cursor_x = card.x + pad_x;
    wui_tk_rect2i icon_box = wui_tk_rect2i_make(
        cursor_x, card.y + (card.height - icon_sz) / 2, icon_sz, icon_sz);

    if (!gc->icon_valid || gc->icon_theme != dnd->theme) {
        resolve_payload_icon(dnd, fg_muted, accent, &gc->icon_id, &gc->icon_tint);
        gc->icon_theme = dnd->theme;
        gc->icon_valid = true;
    }
    wsap_icon_id icon_id = gc->icon_id;
    wui_tk_color icon_tint = gc->icon_tint;
    wui_tk_image_ref ref = {0};
    if (dnd->icon_cache &&
        wsap_icon_cache_get(dnd->icon_cache, icon_id, icon_tint, raster_icon_sz, &ref)) {
        wui_tk_cpu_image_options opt = {
            .opacity = scale_alpha(255u, opacity),
            .flags = WUI_TK_OP_FLAG_IMAGE_LINEAR,
        };
        wui_tk_scene_add_cpu_image_rect_px(paint->scene, icon_box, &ref, &opt);
    } else {
        paint_fallback_icon(paint->scene, icon_box, &dnd->payload, icon_tint, opacity);
    }
    cursor_x += icon_sz + icon_gap;

    wui_tk_rect2i label_box = wui_tk_rect2i_make(
        cursor_x, card.y, label_w + overhang, card.height);
    draw_text_px(paint, dnd->fonts, label_box, wui_tk_str_from(label_ptr, label_len), &label_font,
                 with_alpha(fg, scale_alpha(255u, opacity)));

    if (badge) {
        int32_t pill_h = wui_tk_snap_px(card_scale, 20);
        int32_t pill_x = card.x + card.width - pad_x - pill_w;
        int32_t pill_radius = wui_tk_snap_px(card_scale, 6);
        wui_tk_rect2i pill = wui_tk_rect2i_make(
            pill_x, card.y + (card.height - pill_h) / 2, pill_w, pill_h);
        float eff = opacity * badge_op;
        wui_tk_scene_add_rounded_rect_px(
            paint->scene, pill, pill_radius, with_alpha(accent, scale_alpha(dark ? 56u : 42u, eff)));
        wui_tk_scene_add_rounded_rect_stroke_px(
            paint->scene, pill, pill_radius, stroke, with_alpha(accent, scale_alpha(128u, eff)));
        wui_tk_rect2i btext_box = wui_tk_rect2i_make(
            pill.x + badge_pad, pill.y, pill.width - badge_pad * 2, pill.height);
        draw_text_px(paint, dnd->fonts, btext_box, wui_tk_str_from(badge, badge_len), &badge_font,
                     with_alpha(accent, scale_alpha(255u, eff)));
    }
}

static wui_tk_vec2i overlay_measure(const wui_tk_widget *widget,
                                    wui_tk_constraints constraints)
{
    (void)widget;
    return constraints.max;
}

static bool overlay_hit_test(const wui_tk_widget *widget, wui_tk_vec2i pos)
{
    (void)widget;
    (void)pos;
    return false;
}

static uint64_t overlay_tick(wui_tk_widget *widget, uint64_t now_ms)
{
    wsap_dnd *dnd = WUI_TK_CONTAINER_OF(widget, wsap_dnd, overlay);
    return wsap_dnd_tick(dnd, now_ms);
}

/* The same rectangles drive hit testing and painting. The first four tiles
 * follow the order of the workspace edges, the hub represents floating. */
static const wui_tk_vec2i directions[] = { {-1,0}, {1,0}, {0,1}, {0,-1}, {0,0} };

wui_tk_rect2i wsap_dnd_guide_rect(wui_tk_rect2i area, int dock, bool outer, float scale)
{
    if (dock < 0 || dock > 4 || area.width <= 0 || area.height <= 0) return (wui_tk_rect2i){0};
    wui_tk_vec2i dir = directions[dock];
    int size = wui_tk_snap_px(scale, outer ? 32.0f : 36.0f);
    int step = size + wui_tk_snap_px(scale, 3);
    int inset = size / 2 + wui_tk_snap_px(scale, 10);
    return wui_tk_rect2i_make(area.x + (area.width - size) / 2 +
                              dir.x * (outer ? area.width / 2 - inset : step),
                              area.y + (area.height - size) / 2 +
                              dir.y * (outer ? area.height / 2 - inset : step), size, size);
}

static void paint_guides(wsap_dnd *dnd, wui_tk_scene *scene, uint32_t now_ms, float scale,
                         wui_tk_color panel, wui_tk_color fg, wui_tk_color accent)
{
    if (dnd->payload.kind != WSAP_DND_DOCK_PANEL || dnd->payload.suppress_snap ||
        wui_tk_rect2i_is_empty(dnd->payload.dock_area)) return;
    float opacity = clamp_f32(wui_tk_scalar_anim_sample(&dnd->ghost_opacity, now_ms), 0, 1);
    int radius = wui_tk_snap_px(scale, 6);
    int stroke = wui_tk_snap_px(scale, 1);
    for (int i = 0; i < 9; i++) {
        bool outer = i >= 5;
        int edge = outer ? i - 5 : i;
        wui_tk_rect2i r = wsap_dnd_guide_rect(dnd->payload.dock_area, edge, outer, scale);
        if (wui_tk_rect2i_is_empty(r)) continue;
        bool hot = edge == 4 ? dnd->target.kind == WSAP_DND_TARGET_FLOAT :
            dnd->target.kind == WSAP_DND_TARGET_DOCK_HEADER && dnd->target.dst_dock == edge;
        wui_tk_color ink = with_alpha(hot ? accent : fg, scale_alpha(255, opacity));
        wui_tk_scene_add_shadow_px(scene, r, radius, wui_tk_snap_px(scale, 9),
                                    wui_tk_rgba(0, 0, 0, scale_alpha(102, opacity)));
        wui_tk_scene_add_rounded_rect_px(scene, r, radius,
            with_alpha(lerp_color(panel, accent, hot ? .20f : .04f), scale_alpha(252, opacity)));
        wui_tk_scene_add_rounded_rect_stroke_px(scene, r, radius, stroke,
            with_alpha(accent, scale_alpha(hot ? 255 : 150, opacity)));
        int x = r.x + r.width / 2, y = r.y + r.height / 2;
        if (edge == 4) {
            int u = wui_tk_snap_px(scale, 4);
            for (int j = -1; j <= 1; j += 2) {
                wui_tk_rect2i box = {x - 2*u + j*u/2, y - 2*u - j*u/2, 4*u, 4*u};
                wui_tk_scene_add_rounded_rect_px(scene, box, stroke,
                                                 with_alpha(panel, scale_alpha(248, opacity)));
                wui_tk_scene_add_rounded_rect_stroke_px(scene, box, stroke, stroke, ink);
            }
        } else {
            float dx = directions[edge].x * scale, dy = directions[edge].y * scale;
            wui_tk_vec2f path[] = {
                {x - 3*dx + 6*dy, y - 3*dy - 6*dx},
                {x + 3*dx, y + 3*dy},
                {x - 3*dx - 6*dy, y - 3*dy + 6*dx},
            };
            wui_tk_scene_style st = { .color = ink, .blend = WUI_TK_BLEND_PREMUL,
                                      .xform = wui_tk_xform_identity() };
            wui_tk_scene_add_path_px(scene, path, 3u, false, false, scale*2, &st);
            wui_tk_vec2f bar[] = {{x + 8*dx + 8*dy, y + 8*dy - 8*dx},
                                   {x + 8*dx - 8*dy, y + 8*dy + 8*dx}};
            wui_tk_scene_add_path_px(scene, bar, 2u, false, false, scale*2, &st);
        }
    }
}

static void overlay_paint(const wui_tk_widget *widget, wui_tk_paint_context *paint)
{
    wsap_dnd *dnd = WUI_TK_CONTAINER_OF((wui_tk_widget *)widget, wsap_dnd, overlay);
    if (!paint || !paint->scene ||
        dnd->phase == WSAP_DND_PHASE_IDLE ||
        dnd->phase == WSAP_DND_PHASE_TRACKING) {
        return;
    }

    uint32_t now_ms = (uint32_t)dnd->last_tick_ms;
    bool dark = true;
    wui_tk_color elevated, border, fg, fg_muted, accent;
    resolve_ghost_palette(dnd->theme, &dark, &elevated, &border, &fg, &fg_muted, &accent);

    float scale = wui_tk_widget_scale(widget);
    wui_tk_rect2i preview_r = {0};
    float preview_op = 0.0f;
    if (rect_anim_sample(&dnd->preview, now_ms, &preview_r, &preview_op)) {
        if (dnd->badge_target.kind == WSAP_DND_TARGET_DOCK_HEADER) {
            int32_t radius = wui_tk_snap_px(scale, 5);
            uint8_t fill_a = scale_alpha(dark ? 28u : 22u, preview_op);
            uint8_t stroke_a = scale_alpha(168u, preview_op);
            if (fill_a > 0u) {
                wui_tk_scene_add_rounded_rect_px(paint->scene, preview_r, radius,
                                                 with_alpha(accent, fill_a));
            }
            if (stroke_a > 0u) {
                wui_tk_scene_add_rounded_rect_stroke_px(paint->scene, preview_r, radius,
                                                        wui_tk_snap_px(scale, 1),
                                                        with_alpha(accent, stroke_a));
            }
        } else {
            paint_preview_rect(paint->scene, preview_r, accent, dark, wui_tk_snap_px(scale, 6),
                               wui_tk_snap_px(scale, 2), preview_op);
        }
    }

    wui_tk_rect2i row_r = {0};
    float row_op = 0.0f;
    if (rect_anim_sample(&dnd->tree_row, now_ms, &row_r, &row_op)) {
        paint_preview_rect(paint->scene, row_r, accent, dark, wui_tk_snap_px(scale, 4),
                           wui_tk_snap_px(scale, 2), row_op);
    }

    int32_t lx = 0, ly = 0, lh = 0;
    float line_op = 0.0f;
    if (line_anim_sample(&dnd->insert_line, now_ms, &lx, &ly, &lh, &line_op)) {
        paint_insert_line(paint->scene, scale, lx, ly, lh, accent, line_op);
    }

    paint_ghost_card(dnd, paint, now_ms, dark, elevated, border, fg, fg_muted, accent);
    paint_guides(dnd, paint->scene, now_ms, scale, elevated, fg, accent);
}

static const wui_tk_widget_ops WSAP_DND_OVERLAY_OPS = {
    .name = "wsap_dnd_overlay",
    .measure_px = overlay_measure,
    .hit_test_px = overlay_hit_test,
    .tick = overlay_tick,
    .paint_px = overlay_paint,
};

void wsap_dnd_init(wsap_dnd *dnd, const wsap_dnd_callbacks *cb)
{
    if (!dnd) return;
    memset(dnd, 0, sizeof(*dnd));
    if (cb) {
        dnd->cb = *cb;
    }
    wui_tk_widget_init(&dnd->overlay, &WSAP_DND_OVERLAY_OPS, dnd);
    wui_tk_widget_set_pointer_transparent(&dnd->overlay, true);
    wui_tk_widget_set_accessibility_ignored(&dnd->overlay, true);
    wui_tk_widget_set_hidden(&dnd->overlay, true);
    dnd->initialized = true;
}

void wsap_dnd_destroy(wsap_dnd *dnd)
{
    if (!dnd) return;
    if (dnd->initialized) {
        wui_tk_surface *attached = wui_tk_widget_surface(&dnd->overlay);
        if (attached) {
            wui_tk_surface_remove_overlay(attached, &dnd->overlay);
        }
        wui_tk_widget_destroy(&dnd->overlay);
    }
    memset(dnd, 0, sizeof(*dnd));
}

bool wsap_dnd_attach_surface(wsap_dnd *dnd, wui_tk_surface *surf)
{
    if (!dnd || !dnd->initialized || !surf) return false;
    wui_tk_surface *prev = wui_tk_widget_surface(&dnd->overlay);
    if (prev == surf) {
        dnd->surface = surf;
        return true;
    }
    if (prev) {
        wui_tk_surface_remove_overlay(prev, &dnd->overlay);
    }
    dnd->surface = NULL;
    if (!wui_tk_surface_add_overlay(surf, &dnd->overlay)) {
        return false;
    }
    dnd->surface = surf;
    return true;
}

void wsap_dnd_set_theme(wsap_dnd *dnd, const wsap_theme *theme, wui_tk_font_session *fonts)
{
    if (!dnd) return;
    if (dnd->theme != theme) {
        dnd->ghost_cache.icon_valid = false;
    }
    if (dnd->fonts != fonts) {
        dnd->ghost_cache.badge_valid = false;
        dnd->ghost_cache.full_label_valid = false;
        dnd->ghost_cache.trunc_valid = false;
    }
    dnd->theme = theme;
    dnd->fonts = fonts;
    if (dnd->phase == WSAP_DND_PHASE_ACTIVE ||
        dnd->phase == WSAP_DND_PHASE_SETTLING_DROP ||
        dnd->phase == WSAP_DND_PHASE_SETTLING_CANCEL) {
        invalidate_overlay(dnd);
    }
}

void wsap_dnd_set_icon_cache(wsap_dnd *dnd, wsap_icon_cache *icon_cache)
{
    if (!dnd) return;
    dnd->icon_cache = icon_cache;
    if (dnd->phase == WSAP_DND_PHASE_ACTIVE ||
        dnd->phase == WSAP_DND_PHASE_SETTLING_DROP ||
        dnd->phase == WSAP_DND_PHASE_SETTLING_CANCEL) {
        invalidate_overlay(dnd);
    }
}

void wsap_dnd_begin_candidate(wsap_dnd *dnd,
                              const wsap_dnd_payload *payload,
                              wui_tk_vec2i press_pos,
                              wui_tk_rect2i origin_rect)
{
    if (!dnd || !dnd->initialized || !payload || payload->kind == WSAP_DND_NONE) {
        return;
    }
    reset_to_idle(dnd);
    dnd->phase = WSAP_DND_PHASE_TRACKING;
    dnd->payload = *payload;
    dnd->payload.label[sizeof(dnd->payload.label) - 1u] = '\0';
    dnd->payload.path[sizeof(dnd->payload.path) - 1u] = '\0';
    dnd->payload.origin_rect = origin_rect;
    dnd->press_pos = press_pos;
    dnd->pointer_pos = press_pos;
    dnd->origin_rect = origin_rect;
}

static void activate_drag(wsap_dnd *dnd, wui_tk_vec2i pos, uint64_t time_ms)
{
    uint32_t t = (uint32_t)time_ms;
    dnd->phase = WSAP_DND_PHASE_ACTIVE;
    dnd->pointer_pos = pos;
    dnd->last_tick_ms = time_ms;

    wui_tk_vec2f start = ghost_origin(dnd);
    wui_tk_spring_snap(&dnd->ghost_x, start.x);
    wui_tk_spring_snap(&dnd->ghost_y, start.y);
    wui_tk_vec2f anchor = ghost_anchor_for_pointer(dnd, pos);
    wui_tk_spring_set_target(&dnd->ghost_x, anchor.x);
    wui_tk_spring_set_target(&dnd->ghost_y, anchor.y);

    wui_tk_scalar_anim_retarget(&dnd->ghost_scale, 1.0f, t, 0u, WUI_TK_EASING_LINEAR);
    wui_tk_scalar_anim_retarget(&dnd->ghost_scale, 1.04f, t,
                                WSAP_DND_DUR_PICKUP_MS, WUI_TK_EASING_OUT_BACK);
    wui_tk_scalar_anim_retarget(&dnd->ghost_opacity, 0.0f, t, 0u, WUI_TK_EASING_LINEAR);
    wui_tk_scalar_anim_retarget(&dnd->ghost_opacity, 1.0f, t,
                                WSAP_DND_DUR_FADE_IN_MS, WUI_TK_EASING_OUT_EXPO);
    wui_tk_scalar_anim_retarget(&dnd->badge_opacity, 0.0f, t, 0u, WUI_TK_EASING_LINEAR);

    rect_anim_clear(&dnd->preview);
    line_anim_clear(&dnd->insert_line);
    rect_anim_clear(&dnd->tree_row);
    memset(&dnd->target, 0, sizeof(dnd->target));
    memset(&dnd->badge_target, 0, sizeof(dnd->badge_target));

    evaluate_target(dnd, pos, t, true);
    wui_tk_widget_set_hidden(&dnd->overlay, false);
    invalidate_overlay(dnd);
}

bool wsap_dnd_pointer_move(wsap_dnd *dnd, wui_tk_vec2i pos, uint64_t time_ms)
{
    if (!dnd || !dnd->initialized) return false;
    if (dnd->phase == WSAP_DND_PHASE_TRACKING) {
        int64_t dx = (int64_t)pos.x - (int64_t)dnd->press_pos.x;
        int64_t dy = (int64_t)pos.y - (int64_t)dnd->press_pos.y;
        uint64_t adx = (uint64_t)(dx < 0 ? -dx : dx);
        uint64_t ady = (uint64_t)(dy < 0 ? -dy : dy);
        int64_t thresh = wui_tk_widget_px(&dnd->overlay, WSAP_DND_DRAG_THRESHOLD_PX);
        uint64_t uthresh = thresh > 0 ? (uint64_t)thresh : 0u;
        if (adx < uthresh && ady < uthresh && adx * adx + ady * ady < uthresh * uthresh) {
            return false;
        }
        activate_drag(dnd, pos, time_ms);
        return true;
    }
    if (dnd->phase == WSAP_DND_PHASE_ACTIVE) {
        dnd->pointer_pos = pos;
        wui_tk_vec2f anchor = ghost_anchor_for_pointer(dnd, pos);
        wui_tk_spring_set_target(&dnd->ghost_x, anchor.x);
        wui_tk_spring_set_target(&dnd->ghost_y, anchor.y);
        evaluate_target(dnd, pos, (uint32_t)time_ms, false);
        invalidate_overlay(dnd);
        return true;
    }
    return false;
}

static void start_settle(wsap_dnd *dnd, bool accepted, uint64_t time_ms)
{
    uint32_t t = (uint32_t)time_ms;
    dnd->last_tick_ms = time_ms;
    if (accepted) {
        dnd->phase = WSAP_DND_PHASE_SETTLING_DROP;
        wui_tk_scalar_anim_retarget(&dnd->ghost_scale, 0.88f, t,
                                    WSAP_DND_DUR_DROP_SETTLE_MS, WUI_TK_EASING_OUT_EXPO);
        wui_tk_scalar_anim_retarget(&dnd->ghost_opacity, 0.0f, t,
                                    WSAP_DND_DUR_DROP_SETTLE_MS, WUI_TK_EASING_OUT_EXPO);
        fade_all_targets(dnd, t, WSAP_DND_DUR_DROP_SETTLE_MS);
    } else {
        dnd->phase = WSAP_DND_PHASE_SETTLING_CANCEL;
        dnd->settle_pos = ghost_origin(dnd);
        wui_tk_spring_set_target(&dnd->ghost_x, dnd->settle_pos.x);
        wui_tk_spring_set_target(&dnd->ghost_y, dnd->settle_pos.y);
        wui_tk_scalar_anim_retarget(&dnd->ghost_scale, 0.96f, t,
                                    WSAP_DND_DUR_CANCEL_SETTLE_MS, WUI_TK_EASING_OUT_EXPO);
        wui_tk_scalar_anim_retarget(&dnd->ghost_opacity, 0.0f, t,
                                    WSAP_DND_DUR_CANCEL_SETTLE_MS, WUI_TK_EASING_OUT_EXPO);
        fade_all_targets(dnd, t, WSAP_DND_DUR_HIDE_FADE_MS);
    }
    invalidate_overlay(dnd);
}

bool wsap_dnd_pointer_release(wsap_dnd *dnd, wui_tk_vec2i pos, uint64_t time_ms)
{
    if (!dnd || !dnd->initialized) return false;
    if (dnd->phase == WSAP_DND_PHASE_TRACKING) {
        reset_to_idle(dnd);
        return false;
    }
    if (dnd->phase != WSAP_DND_PHASE_ACTIVE) {
        return false;
    }

    dnd->pointer_pos = pos;
    evaluate_target(dnd, pos, (uint32_t)time_ms, false);
    wsap_dnd_payload payload = dnd->payload;
    wsap_dnd_target target = dnd->target;
    void (*on_drop)(void *, const wsap_dnd_payload *, const wsap_dnd_target *) = dnd->cb.on_drop;
    void (*on_cancel)(void *, const wsap_dnd_payload *) = dnd->cb.on_cancel;
    void *ud = dnd->cb.ud;
    bool accepted = (target.kind != WSAP_DND_TARGET_NONE);

    /* Configure settle state before invoking callbacks in case a callback destroys dnd. */
    start_settle(dnd, accepted, time_ms);
    if (accepted) {
        if (on_drop) on_drop(ud, &payload, &target);
    } else if (on_cancel) {
        on_cancel(ud, &payload);
    }
    return true;
}

void wsap_dnd_cancel(wsap_dnd *dnd, uint64_t time_ms)
{
    if (!dnd || !dnd->initialized) return;
    if (dnd->phase == WSAP_DND_PHASE_TRACKING) {
        reset_to_idle(dnd);
        return;
    }
    if (dnd->phase != WSAP_DND_PHASE_ACTIVE) {
        return;
    }
    wsap_dnd_payload payload = dnd->payload;
    void (*on_cancel)(void *, const wsap_dnd_payload *) = dnd->cb.on_cancel;
    void *ud = dnd->cb.ud;

    start_settle(dnd, false, time_ms);
    if (on_cancel) {
        on_cancel(ud, &payload);
    }
}

bool wsap_dnd_is_active(const wsap_dnd *dnd)
{
    return dnd && dnd->phase == WSAP_DND_PHASE_ACTIVE;
}

bool wsap_dnd_is_tracking(const wsap_dnd *dnd)
{
    return dnd && (dnd->phase == WSAP_DND_PHASE_TRACKING ||
                   dnd->phase == WSAP_DND_PHASE_ACTIVE);
}

bool wsap_dnd_is_settling(const wsap_dnd *dnd)
{
    return dnd && (dnd->phase == WSAP_DND_PHASE_SETTLING_DROP ||
                   dnd->phase == WSAP_DND_PHASE_SETTLING_CANCEL);
}

const wsap_dnd_payload *wsap_dnd_active_payload(const wsap_dnd *dnd)
{
    if (!wsap_dnd_is_tracking(dnd)) return NULL;
    return &dnd->payload;
}

const wsap_dnd_target *wsap_dnd_active_target(const wsap_dnd *dnd)
{
    if (!wsap_dnd_is_active(dnd)) return NULL;
    return &dnd->target;
}

uint64_t wsap_dnd_tick(wsap_dnd *dnd, uint64_t now_ms)
{
    if (!dnd || !dnd->initialized) return 0u;
    if (dnd->phase == WSAP_DND_PHASE_IDLE ||
        dnd->phase == WSAP_DND_PHASE_TRACKING) {
        return 0u;
    }

    float dt = 0.0f;
    if (dnd->last_tick_ms == 0u) {
        dt = 0.016f;
    } else if (now_ms > dnd->last_tick_ms) {
        dt = clamp_f32((float)(now_ms - dnd->last_tick_ms) * 0.001f, 0.001f, 0.050f);
    }
    dnd->last_tick_ms = now_ms;

    wui_tk_spring_desc spring = {
        .omega = WSAP_DND_SPRING_OMEGA,
        .zeta = WSAP_DND_SPRING_ZETA,
        .settle_epsilon = WSAP_DND_SPRING_EPSILON * wui_tk_widget_scale(&dnd->overlay),
    };
    float prev_gx = dnd->ghost_x.position;
    float prev_gy = dnd->ghost_y.position;
    bool spring_active = false;
    if (dt > 0.0f) {
        bool sx = wui_tk_spring_step(&dnd->ghost_x, &spring, dt);
        bool sy = wui_tk_spring_step(&dnd->ghost_y, &spring, dt);
        spring_active = sx || sy;
    } else {
        spring_active = !wui_tk_spring_is_settled(&dnd->ghost_x, spring.settle_epsilon) ||
                        !wui_tk_spring_is_settled(&dnd->ghost_y, spring.settle_epsilon);
    }

    uint32_t t = (uint32_t)now_ms;
    bool anim_active = spring_active ||
                       wui_tk_scalar_anim_is_active(&dnd->ghost_scale, t) ||
                       wui_tk_scalar_anim_is_active(&dnd->ghost_opacity, t) ||
                       wui_tk_scalar_anim_is_active(&dnd->badge_opacity, t) ||
                       rect_anim_active(&dnd->preview, t) ||
                       line_anim_active(&dnd->insert_line, t) ||
                       rect_anim_active(&dnd->tree_row, t);

    if (dnd->phase == WSAP_DND_PHASE_ACTIVE) {
        if (anim_active || prev_gx != dnd->ghost_x.position || prev_gy != dnd->ghost_y.position) {
            invalidate_overlay(dnd);
        }
        return anim_active ? now_ms : 0u;
    }

    if (!anim_active) {
        reset_to_idle(dnd);
        return 0u;
    }

    invalidate_overlay(dnd);
    return now_ms;
}

wsap_dnd_target_kind wsap_dnd_compute_pane_zone(wui_tk_rect2i pane_rect,
                                                wui_tk_vec2i pos,
                                                wui_tk_rect2i *out_preview)
{
    if (out_preview) {
        *out_preview = (wui_tk_rect2i){0};
    }
    if (pane_rect.width <= 0 || pane_rect.height <= 0 ||
        !wui_tk_rect2i_contains(pane_rect, pos)) {
        return WSAP_DND_TARGET_NONE;
    }

    float rx = ((float)(pos.x - pane_rect.x) + 0.5f) / (float)pane_rect.width;
    float ry = ((float)(pos.y - pane_rect.y) + 0.5f) / (float)pane_rect.height;
    float dl = rx;
    float dr = 1.0f - rx;
    float dt = ry;
    float db = 1.0f - ry;
    float dx = dl < dr ? dl : dr;
    float dy = dt < db ? dt : db;

    wsap_dnd_target_kind zone = WSAP_DND_TARGET_PANE_CENTER;
    if (dx < 0.25f || dy < 0.25f) {
        if (dx <= dy) {
            zone = (dl <= dr) ? WSAP_DND_TARGET_PANE_LEFT : WSAP_DND_TARGET_PANE_RIGHT;
        } else {
            zone = (dt <= db) ? WSAP_DND_TARGET_PANE_TOP : WSAP_DND_TARGET_PANE_BOTTOM;
        }
    }

    if (out_preview) {
        int32_t hw = pane_rect.width / 2;
        int32_t hh = pane_rect.height / 2;
        switch (zone) {
        case WSAP_DND_TARGET_PANE_LEFT:
            *out_preview = wui_tk_rect2i_make(pane_rect.x, pane_rect.y, hw, pane_rect.height);
            break;
        case WSAP_DND_TARGET_PANE_RIGHT:
            *out_preview = wui_tk_rect2i_make(pane_rect.x + hw, pane_rect.y,
                                              pane_rect.width - hw, pane_rect.height);
            break;
        case WSAP_DND_TARGET_PANE_TOP:
            *out_preview = wui_tk_rect2i_make(pane_rect.x, pane_rect.y, pane_rect.width, hh);
            break;
        case WSAP_DND_TARGET_PANE_BOTTOM:
            *out_preview = wui_tk_rect2i_make(pane_rect.x, pane_rect.y + hh,
                                              pane_rect.width, pane_rect.height - hh);
            break;
        default:
            *out_preview = pane_rect;
            break;
        }
    }
    return zone;
}

const char *wsap_dnd_target_badge(wsap_dnd_target_kind kind)
{
    switch (kind) {
    case WSAP_DND_TARGET_PANE_RIGHT:
        return "Split Right";
    case WSAP_DND_TARGET_PANE_LEFT:
        return "Split Left";
    case WSAP_DND_TARGET_PANE_TOP:
        return "Split Top";
    case WSAP_DND_TARGET_PANE_BOTTOM:
        return "Split Bottom";
    case WSAP_DND_TARGET_PANE_CENTER:
        return "Open in Pane";
    case WSAP_DND_TARGET_TAB_BAR:
        return "Insert Tab";
    case WSAP_DND_TARGET_TREE_DIR:
        return "Move Here";
    case WSAP_DND_TARGET_BOTTOM_TERM_BAR:
        return "Insert Tab";
    case WSAP_DND_TARGET_BOTTOM_TERM_DOCK:
        return "Dock Terminal";
    case WSAP_DND_TARGET_DOCK_HEADER:
        return "Move to Dock";
    case WSAP_DND_TARGET_FLOAT:
        return "Float";
    default:
        return NULL;
    }
}

const char *wsap_dnd_target_badge_for(const wsap_dnd_payload *payload,
                                      const wsap_dnd_target *target)
{
    if (!target) return NULL;
    if (target->kind == WSAP_DND_TARGET_DOCK_HEADER) {
        if (payload && payload->kind == WSAP_DND_DOCK_PANEL &&
            payload->src_dock == target->dst_dock) {
            return "Reorder Tab";
        }
        switch (target->dst_dock) {
        case 0:
            return "Move to Left Dock";
        case 1:
            return "Move to Right Dock";
        case 2:
            return "Move to Bottom Dock";
        case 3:
            return "Move to Top Dock";
        default:
            return "Move to Dock";
        }
    }
    return wsap_dnd_target_badge(target->kind);
}
