#include "ui/editor_view.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <wui_tk/color.h>
#include <wui_tk/font.h>
#include <wui_tk/scene.h>

#include "editor/edit.h"
#include "editor/position.h"
#include "editor/text.h"
#include "editor/vim.h"

static int editor_px(const wsap_editor_view *view, int logical_px)
{
    return wui_tk_px(view->mono.scale, logical_px);
}

static void update_metrics(wsap_editor_view *view)
{
    float old_scale = view->mono.scale;
    if (!wsap_mono_sync(&view->mono, &view->widget, view->fonts, view->font_size_px)) return;
    if (old_scale > 0.0f && old_scale != view->mono.scale) {
        /* Keep the same horizontal position when moving between displays. */
        view->scroll_x_px = wui_tk_px(view->mono.scale / old_scale, view->scroll_x_px);
    }
    view->minimap_cache_rev = UINT64_MAX;
    view->cell_w = (int)(view->mono.advance + 0.5f);
    int lh = view->mono.line_height > 0.0f
        ? wui_tk_max_i32(editor_px(view, view->font_size_px + 6), (int)(view->mono.line_height * 1.32f + 0.5f))
        : wui_tk_max_i32(editor_px(view, 12), (int)(view->mono.size_px * 1.48f + 0.5f));
    view->line_h = wui_tk_max_i32(1, lh);
    view->pad_y = editor_px(view, 4);
    view->scrollbar_lane = editor_px(view, 10);
    view->scrollbar_pad = editor_px(view, 2);
    view->minimap_pitch = wui_tk_max_i32(1, editor_px(view, 3));
    view->popup_pad = editor_px(view, 10);
    view->popup_rule_h = editor_px(view, 9);
    view->cached_max_line_w = 0;
    view->cached_max_line_rev = UINT64_MAX;
    view->cached_wrap_rows_valid = false;
    view->popup_rect_valid = false;
}

struct gutter_layout {
    int bp_cx;
    int num_left_x;
    int num_right_x;
    int fold_x;
    int fold_w;
    int diff_x;
    int gutter_w;
    int text_x0;
};

static struct gutter_layout compute_gutter_layout(const wsap_editor_view *view)
{
    struct gutter_layout gl = { 0 };
    gl.bp_cx = editor_px(view, 9);
    gl.num_left_x = editor_px(view, 16);
    gl.fold_w = editor_px(view, 12);
    if (!view->doc || view->line_numbers == 0u) {
        gl.num_right_x = 0;
        gl.fold_x = gl.num_left_x;
    } else {
        uint32_t total = editor_text_line_count(editor_document_text(view->doc));
        int digits = 2;
        while (total >= 100u && digits < 7) {
            total /= 10u;
            digits++;
        }
        int cw = view->cell_w > 0 ? view->cell_w : 8;
        gl.num_right_x = gl.num_left_x + digits * cw;
        gl.fold_x = gl.num_right_x + editor_px(view, 3);
    }
    gl.diff_x = gl.fold_x + gl.fold_w + editor_px(view, 1);
    gl.gutter_w = gl.diff_x + editor_px(view, 3);
    gl.text_x0 = gl.gutter_w + editor_px(view, 7);
    return gl;
}

static void editor_layout(wui_tk_widget *widget, wui_tk_rect2i bounds)
{
    (void)bounds;
    wsap_editor_view *view = WUI_TK_CONTAINER_OF(widget, wsap_editor_view, widget);
    update_metrics(view);
    view->gutter_w = compute_gutter_layout(view).gutter_w;
}

static void draw_fold_chevron(wui_tk_paint_context *paint, int cx, int cy,
                              float scale, bool collapsed, wui_tk_color color)
{
    wui_tk_vec2f pts[3];
    if (collapsed) {
        pts[0] = (wui_tk_vec2f){ (float)cx - 1.5f * scale, (float)cy - 3.5f * scale };
        pts[1] = (wui_tk_vec2f){ (float)cx + 2.0f * scale, (float)cy };
        pts[2] = (wui_tk_vec2f){ (float)cx - 1.5f * scale, (float)cy + 3.5f * scale };
    } else {
        pts[0] = (wui_tk_vec2f){ (float)cx - 3.5f * scale, (float)cy - 1.5f * scale };
        pts[1] = (wui_tk_vec2f){ (float)cx,        (float)cy + 2.0f * scale };
        pts[2] = (wui_tk_vec2f){ (float)cx + 3.5f * scale, (float)cy - 1.5f * scale };
    }
    wui_tk_scene_style st = {
        .color = color,
        .blend = WUI_TK_BLEND_PREMUL,
        .xform = wui_tk_xform_identity(),
    };
    (void)wui_tk_scene_add_path_px(paint->scene, pts, 3u, false, false, 1.25f * scale, &st);
}

static uint32_t byte_col_to_visual_col(const char *line, uint64_t len,
                                       uint64_t byte_col, uint32_t tab_size)
{
    if (tab_size == 0u) tab_size = 4u;
    uint32_t vcol = 0u;
    uint64_t i = 0u;
    while (i < len && i < byte_col) {
        unsigned char c = (unsigned char)line[i];
        if (c == '\t') {
            vcol += tab_size - (vcol % tab_size);
            i++;
        } else if ((c & 0xC0u) == 0x80u) {
            i++;
        } else {
            vcol++;
            if (c < 0x80u) i += 1u;
            else if ((c & 0xE0u) == 0xC0u) i += 2u;
            else if ((c & 0xF0u) == 0xE0u) i += 3u;
            else i += 4u;
        }
    }
    return vcol;
}

static char *read_line_into(const struct editor_text *txt, uint32_t line_idx,
                            struct editor_line *out_info,
                            char *stack_buf, size_t stack_cap, bool *out_heap)
{
    *out_heap = false;
    if (!editor_text_line(txt, line_idx, out_info)) {
        return NULL;
    }
    size_t n = (size_t)out_info->length;
    char *buf = stack_buf;
    if (n + 1u > stack_cap) {
        buf = malloc(n + 1u);
        if (!buf) {
            return NULL;
        }
        *out_heap = true;
    }
    if (n > 0u) {
        editor_text_copy(txt, out_info->start, out_info->length, buf);
    }
    buf[n] = '\0';
    return buf;
}

static char *read_line_copy(const struct editor_text *txt, uint32_t line_idx,
                            struct editor_line *out_info)
{
    if (!editor_text_line(txt, line_idx, out_info)) {
        return NULL;
    }
    size_t n = (size_t)out_info->length;
    char *buf = malloc(n + 1u);
    if (!buf) {
        return NULL;
    }
    if (n > 0u) {
        editor_text_copy(txt, out_info->start, out_info->length, buf);
    }
    buf[n] = '\0';
    return buf;
}

static bool has_fold_starting(const wsap_editor_view *view, uint32_t line,
                              uint32_t *out_end)
{
    if (!view->folds) {
        return false;
    }
    size_t n = editor_folds_count(view->folds);
    for (size_t i = 0u; i < n; i++) {
        struct editor_fold_range r;
        if (editor_folds_get(view->folds, i, &r) && r.start_line == line) {
            if (out_end) *out_end = r.end_line;
            return true;
        }
    }
    return false;
}

static bool has_fold_candidate_starting(const wsap_editor_view *view, uint32_t line,
                                        uint32_t *out_end)
{
    if (!view->fold_candidates) {
        return false;
    }
    for (size_t i = 0u; i < view->fold_candidate_count; i++) {
        const struct wsap_fold_candidate *c = &view->fold_candidates[i];
        if (c->start_line == line && c->end_line > c->start_line) {
            if (out_end) *out_end = c->end_line;
            return true;
        }
    }
    return false;
}

static bool has_syntax_fold_starting(const struct wsap_syntax_fold *folds,
                                     size_t count, uint32_t line)
{
    for (size_t i = 0u; i < count; i++) {
        if (folds[i].start_line == line && folds[i].end_line > folds[i].start_line) {
            return true;
        }
    }
    return false;
}

static float measure_segment_px(const wsap_editor_view *view,
                                const char *utf8, size_t len, bool bold, bool italic)
{
    int cw = view->cell_w > 0 ? view->cell_w : 8;
    if (!utf8 || len == 0u) return 0.0f;
    wui_tk_font_text_style font = wsap_mono_font(&view->widget, view->font_size_px, bold, italic);
    return wui_tk_measure_font_px(view->fonts, wui_tk_str_from(utf8, len), &font,
                                  (wui_tk_grid_text_style){ .advance = cw }).x;
}

static float space_advance_px(const wsap_editor_view *view)
{
    float sw = measure_segment_px(view, " ", 1u, false, false);
    if (sw >= 1.0f) return sw;
    return (float)(view->cell_w > 0 ? view->cell_w : 8);
}

#define WSAP_MAX_LINE_HINTS 16u
#define WSAP_INLAY_PAD_X 3
#define WSAP_INLAY_GAP_BEFORE 2
#define WSAP_INLAY_GAP_AFTER 3

struct span_inlay_hint {
    uint64_t rel_byte;
    float gap_before;
    float pill_w;
    float total_adv;
    uint8_t kind;
    const char *label;
    size_t label_len;
};

static size_t collect_span_inlay_hints(const wsap_editor_view *view,
                                       uint32_t line,
                                       uint64_t span_s,
                                       uint64_t span_e,
                                       bool is_last_wrap,
                                       struct wsap_inlay_hint raw_buf[WSAP_MAX_LINE_HINTS],
                                       struct span_inlay_hint out[WSAP_MAX_LINE_HINTS])
{
    if (!view || !view->show_inlay_hints || view->inlay_hints.count == 0u) {
        return 0u;
    }
    size_t nh = wsap_inlay_hints_for_line(&view->inlay_hints, line, raw_buf,
                                          WSAP_MAX_LINE_HINTS);
    if (nh == 0u) {
        return 0u;
    }
    size_t count = 0u;
    for (size_t i = 0u; i < nh && count < WSAP_MAX_LINE_HINTS; i++) {
        uint64_t hcol = raw_buf[i].byte_col;
        if (hcol < span_s || (is_last_wrap ? hcol > span_e : hcol >= span_e)) {
            continue;
        }
        size_t llen = strlen(raw_buf[i].label);
        if (llen == 0u) {
            continue;
        }
        uint64_t rel_b = hcol - span_s;
        float text_w = measure_segment_px(view, raw_buf[i].label, llen, false, true);
        float gap_before = rel_b > 0u ? editor_px(view, WSAP_INLAY_GAP_BEFORE) : 0.0f;
        float pill_w = text_w + editor_px(view, WSAP_INLAY_PAD_X) * 2.0f;
        struct span_inlay_hint item = {
            .rel_byte = rel_b,
            .gap_before = gap_before,
            .pill_w = pill_w,
            .total_adv = gap_before + pill_w + editor_px(view, WSAP_INLAY_GAP_AFTER),
            .kind = raw_buf[i].kind,
            .label = raw_buf[i].label,
            .label_len = llen,
        };
        /* Insertion-sort stably by rel_byte so painting, wrapping, and hit-testing agree. */
        size_t pos = count;
        while (pos > 0u && out[pos - 1u].rel_byte > item.rel_byte) {
            out[pos] = out[pos - 1u];
            pos--;
        }
        out[pos] = item;
        count++;
    }
    return count;
}

static float inlay_advance_at(const struct span_inlay_hint *sh, size_t nsh,
                              uint64_t rel_byte, bool include_at)
{
    float adv = 0.0f;
    for (size_t i = 0u; i < nsh; i++) {
        if (include_at ? (sh[i].rel_byte <= rel_byte) : (sh[i].rel_byte < rel_byte)) {
            adv += sh[i].total_adv;
        } else {
            break;
        }
    }
    return adv;
}

/* Computes the pixel offset from the line origin for byte_col using the same
 * token boundaries, tab stops, inlay hints, and shaped advances as editor_paint(). */
static int line_byte_to_x_px_h(const wsap_editor_view *view,
                               const char *bytes, uint64_t len,
                               const struct wsap_tok *toks, size_t ntoks,
                               uint64_t target_byte, uint32_t tab_size,
                               const struct span_inlay_hint *sh, size_t nsh,
                               bool include_hint_at_target)
{
    if (target_byte > len) target_byte = len;
    if ((!bytes || len == 0u) && nsh == 0u) return 0;
    if (tab_size == 0u) tab_size = 4u;

    float space_w = space_advance_px(view);
    float cur_x = 0.0f;
    size_t pos_b = 0u;
    size_t ti = 0u;
    size_t shi = 0u;
    uint32_t vcol = 0u;

    while (pos_b < (size_t)len && pos_b < (size_t)target_byte) {
        while (shi < nsh && sh[shi].rel_byte <= pos_b) {
            cur_x += sh[shi].total_adv;
            shi++;
        }
        while (ti < ntoks && (size_t)(toks[ti].start + toks[ti].len) <= pos_b) {
            ti++;
        }
        uint8_t tkind = WSAP_TOK_DEFAULT;
        size_t run_end = (size_t)len;
        if (ti < ntoks) {
            if (pos_b < toks[ti].start) {
                run_end = toks[ti].start;
            } else {
                tkind = toks[ti].kind < 20u ? toks[ti].kind : 0u;
                run_end = (size_t)toks[ti].start + (size_t)toks[ti].len;
                if (run_end > (size_t)len) run_end = (size_t)len;
            }
        }
        if (shi < nsh && sh[shi].rel_byte < run_end) {
            run_end = (size_t)sh[shi].rel_byte;
        }
        bool italic = (tkind == WSAP_TOK_COMMENT || tkind == WSAP_TOK_EMPHASIS);
        bool bold = (tkind == WSAP_TOK_HEADING);
        size_t seg_start = pos_b;
        while (seg_start < run_end && seg_start < (size_t)target_byte) {
            if (bytes[seg_start] == '\t') {
                uint32_t adv = tab_size - (vcol % tab_size);
                vcol += adv;
                cur_x += (float)adv * space_w;
                seg_start++;
                continue;
            }
            size_t seg_end = seg_start;
            while (seg_end < run_end && bytes[seg_end] != '\t') {
                seg_end++;
            }
            if ((size_t)target_byte < seg_end) {
                cur_x += measure_segment_px(view, bytes + seg_start,
                                            (size_t)target_byte - seg_start, bold, italic);
                return (int)(cur_x + 0.5f);
            }
            cur_x += measure_segment_px(view, bytes + seg_start,
                                        seg_end - seg_start, bold, italic);
            vcol += byte_col_to_visual_col(bytes + seg_start, seg_end - seg_start,
                                           seg_end - seg_start, tab_size);
            seg_start = seg_end;
        }
        pos_b = run_end;
    }
    while (shi < nsh && (include_hint_at_target
                         ? (sh[shi].rel_byte <= target_byte)
                         : (sh[shi].rel_byte < target_byte))) {
        cur_x += sh[shi].total_adv;
        shi++;
    }
    return (int)(cur_x + 0.5f);
}

static uint64_t byte_col_from_x_px_h(const wsap_editor_view *view,
                                     const char *bytes, uint64_t len,
                                     float rel_x, uint32_t tab_size,
                                     const struct span_inlay_hint *sh, size_t nsh)
{
    if (!bytes || len == 0u || rel_x <= 0.0f) return 0u;
    if (tab_size == 0u) tab_size = 4u;
    float space_w = space_advance_px(view);
    float cur_x = 0.0f;
    uint32_t vcol = 0u;
    uint64_t i = 0u;
    size_t shi = 0u;

    while (i < len) {
        while (shi < nsh && sh[shi].rel_byte <= i) {
            if (rel_x < cur_x + sh[shi].total_adv) {
                return i;
            }
            cur_x += sh[shi].total_adv;
            shi++;
        }
        if (bytes[i] == '\t') {
            uint32_t adv = tab_size - (vcol % tab_size);
            float w = (float)adv * space_w;
            if (rel_x < cur_x + w * 0.5f) return i;
            cur_x += w;
            vcol += adv;
            i++;
            continue;
        }
        uint64_t next = i + 1u;
        while (next < len && ((unsigned char)bytes[next] & 0xC0u) == 0x80u) {
            next++;
        }
        float w = measure_segment_px(view, bytes + i, (size_t)(next - i), false, false);
        if (rel_x < cur_x + w * 0.5f) return i;
        cur_x += w;
        vcol++;
        i = next;
    }
    return len;
}

struct wrap_span {
    uint64_t byte_start;
    uint64_t byte_end;
};

#define WSAP_WRAP_SCAN_LINE_CAP 4000u

#define WSAP_MINIMAP_W 72
#define WSAP_MINIMAP_MIN_VIEW_W 640
#define WSAP_MINIMAP_MIN_VIEW_H 80
#define WSAP_MINIMAP_MAX_BANDS_PER_LINE 6u

struct wsap_minimap_band {
    uint32_t rel_row;
    uint16_t x_px;
    uint16_t w_px;
    uint8_t tok_kind;
    uint8_t pad_;
};

static bool minimap_should_show(const wsap_editor_view *view, int bounds_w, int bounds_h)
{
    return view && view->show_minimap && view->doc &&
           bounds_w >= editor_px(view, WSAP_MINIMAP_MIN_VIEW_W) &&
           bounds_h >= editor_px(view, WSAP_MINIMAP_MIN_VIEW_H);
}

static int minimap_width_px(const wsap_editor_view *view, int bounds_w, int bounds_h)
{
    return minimap_should_show(view, bounds_w, bounds_h) ? editor_px(view, WSAP_MINIMAP_W) : 0;
}

static int editor_wrap_width_px(const wsap_editor_view *view, int bounds_w)
{
    struct gutter_layout gl = compute_gutter_layout(view);
    int mm_w = minimap_width_px(view, bounds_w, view->widget.bounds.height);
    /* Always reserve the vertical scrollbar lane while wrapping so line breaks do not oscillate
     * when total visual rows cross page_lines. */
    int w = bounds_w - mm_w - gl.text_x0 - view->scrollbar_lane - editor_px(view, 6);
    return w > 24 ? w : 24;
}

static bool is_wrap_break_byte(unsigned char c)
{
    return c == ' ' || c == '\t' || c == '-' || c == '/' || c == ',' || c == ';' ||
           c == ')' || c == ']' || c == '}';
}

static size_t compute_line_wrap_spans_alloc(const wsap_editor_view *view,
                                            uint32_t line_idx,
                                            const char *bytes,
                                            uint64_t len,
                                            int wrap_w_px,
                                            uint32_t tab_sz,
                                            struct wrap_span *stack_buf,
                                            size_t stack_cap,
                                            struct wrap_span **out_spans)
{
    if (!view->soft_wrap || wrap_w_px < 24 || !bytes || len == 0u) {
        stack_buf[0] = (struct wrap_span){ 0u, len };
        *out_spans = stack_buf;
        return 1u;
    }
    if (tab_sz == 0u) tab_sz = 4u;
    float space_w = space_advance_px(view);
    float max_w = (float)wrap_w_px;
    struct wsap_inlay_hint raw_hints[WSAP_MAX_LINE_HINTS];
    struct span_inlay_hint sh[WSAP_MAX_LINE_HINTS];
    size_t nsh = collect_span_inlay_hints(view, line_idx, 0u, len, true, raw_hints, sh);
    size_t shi = 0u;

    struct wrap_span *arr = stack_buf;
    size_t cap = stack_cap;
    size_t count = 0u;
    bool heap = false;

    uint64_t row_start = 0u;
    uint32_t vcol = 0u;
    float cur_x = 0.0f;
    uint64_t last_break = 0u;
    bool has_break = false;
    uint64_t i = 0u;

    while (i < len) {
        float hint_adv = 0.0f;
        size_t next_shi = shi;
        while (next_shi < nsh && sh[next_shi].rel_byte <= i) {
            hint_adv += sh[next_shi].total_adv;
            next_shi++;
        }
        uint64_t next = i + 1u;
        float adv_w = 0.0f;
        uint32_t next_vcol = vcol;
        unsigned char c = (unsigned char)bytes[i];
        if (c == '\t') {
            uint32_t adv = tab_sz - (vcol % tab_sz);
            adv_w = (float)adv * space_w;
            next_vcol = vcol + adv;
        } else {
            while (next < len && ((unsigned char)bytes[next] & 0xC0u) == 0x80u) {
                next++;
            }
            if (c < 0x80u && next == i + 1u) {
                adv_w = space_w;
            } else {
                adv_w = measure_segment_px(view, bytes + i, (size_t)(next - i), false, false);
            }
            next_vcol = vcol + 1u;
        }

        if (i > row_start && cur_x + hint_adv + adv_w > max_w) {
            uint64_t cut = (has_break && last_break > row_start) ? last_break : i;
            if (count == cap) {
                size_t ncap = cap * 2u;
                struct wrap_span *grown = malloc(ncap * sizeof(*grown));
                if (!grown) {
                    break;
                }
                memcpy(grown, arr, count * sizeof(*grown));
                if (heap) free(arr);
                arr = grown;
                cap = ncap;
                heap = true;
            }
            arr[count++] = (struct wrap_span){ row_start, cut };
            row_start = cut;
            i = cut;
            shi = 0u;
            while (shi < nsh && sh[shi].rel_byte < cut) shi++;
            vcol = 0u;
            cur_x = 0.0f;
            has_break = false;
            continue;
        }

        cur_x += hint_adv + adv_w;
        shi = next_shi;
        vcol = next_vcol;
        if (is_wrap_break_byte(c)) {
            last_break = next;
            has_break = true;
        }
        i = next;
    }

    if (count == cap) {
        size_t ncap = cap * 2u;
        struct wrap_span *grown = malloc(ncap * sizeof(*grown));
        if (grown) {
            memcpy(grown, arr, count * sizeof(*grown));
            if (heap) free(arr);
            arr = grown;
            cap = ncap;
            heap = true;
        }
    }
    if (count < cap) {
        arr[count++] = (struct wrap_span){ row_start, len };
    }
    *out_spans = arr;
    return count;
}

static uint32_t count_line_wrap_rows_from_bytes(const wsap_editor_view *view,
                                                uint32_t line_idx,
                                                const char *bytes,
                                                uint64_t len,
                                                int wrap_w_px,
                                                uint32_t tab_sz,
                                                float space_w,
                                                bool has_any_hints)
{
    if (!view->soft_wrap || wrap_w_px < 24 || !bytes || len == 0u) {
        return 1u;
    }
    if (!has_any_hints) {
        bool simple_ascii = true;
        for (uint64_t i = 0u; i < len; i++) {
            unsigned char c = (unsigned char)bytes[i];
            if (c >= 0x80u || c == '\t') {
                simple_ascii = false;
                break;
            }
        }
        if (simple_ascii) {
            float max_w = (float)wrap_w_px;
            if ((float)(len + 1u) * space_w <= max_w) {
                return 1u;
            }
            uint32_t rows = 1u;
            uint64_t row_start = 0u;
            float cur_x = 0.0f;
            uint64_t last_break = 0u;
            bool has_break = false;
            uint64_t i = 0u;
            while (i < len) {
                if (i > row_start && cur_x + space_w > max_w) {
                    uint64_t cut = (has_break && last_break > row_start) ? last_break : i;
                    rows++;
                    row_start = cut;
                    i = cut;
                    cur_x = 0.0f;
                    has_break = false;
                    continue;
                }
                cur_x += space_w;
                if (is_wrap_break_byte((unsigned char)bytes[i])) {
                    last_break = i + 1u;
                    has_break = true;
                }
                i++;
            }
            return rows;
        }
    }
    struct wrap_span stack_spans[16];
    struct wrap_span *spans = stack_spans;
    size_t n = compute_line_wrap_spans_alloc(view, line_idx, bytes, len, wrap_w_px,
                                             tab_sz, stack_spans, 16u, &spans);
    if (spans != stack_spans) free(spans);
    return n > 0u ? (uint32_t)n : 1u;
}

static bool append_carry_bytes(char **carry, size_t *len, size_t *cap,
                               const char *src, size_t n)
{
    if (n == 0u) return true;
    size_t need = *len + n;
    if (need > *cap) {
        size_t ncap = *cap ? *cap * 2u : 1024u;
        while (ncap < need) {
            if (ncap > SIZE_MAX / 2u) return false;
            ncap *= 2u;
        }
        char *grown = realloc(*carry, ncap);
        if (!grown) return false;
        *carry = grown;
        *cap = ncap;
    }
    memcpy(*carry + *len, src, n);
    *len = need;
    return true;
}

/* Streams lines [0, scan_limit) sequentially in 16 KiB chunks via editor_text_copy()
 * so soft-wrap row counting avoids O(N^2) per-line piece scans and heap allocations. */
static uint32_t scan_wrap_rows_stream(const wsap_editor_view *view,
                                      const struct editor_text *txt,
                                      uint32_t scan_limit,
                                      int wrap_w,
                                      uint32_t tab_sz,
                                      bool has_folds,
                                      bool stop_at_target,
                                      uint32_t target_row,
                                      bool *out_hit,
                                      uint32_t *out_line,
                                      uint32_t *out_subrow,
                                      uint32_t *out_last_line,
                                      uint32_t *out_last_sub)
{
    if (out_hit) *out_hit = false;
    if (scan_limit == 0u) {
        return 0u;
    }
    float space_w = space_advance_px(view);
    bool has_any_hints = (view->show_inlay_hints && view->inlay_hints.count > 0u);
    uint64_t total_bytes = editor_text_length(txt);

    char chunk[16384];
    char *carry = NULL;
    size_t carry_len = 0u;
    size_t carry_cap = 0u;
    uint64_t offset = 0u;
    uint32_t line_idx = 0u;
    uint32_t rows = 0u;
    uint32_t last_line = 0u;
    uint32_t last_sub = 0u;
    bool hit = false;

    while (offset < total_bytes && line_idx < scan_limit && !hit) {
        uint64_t want = total_bytes - offset;
        if (want > sizeof(chunk)) want = sizeof(chunk);
        uint64_t got = editor_text_copy(txt, offset, want, chunk);
        if (got == 0u) break;
        offset += got;

        size_t pos = 0u;
        while (pos < (size_t)got && line_idx < scan_limit) {
            const char *nl = memchr(chunk + pos, '\n', (size_t)got - pos);
            if (!nl) {
                (void)append_carry_bytes(&carry, &carry_len, &carry_cap,
                                         chunk + pos, (size_t)got - pos);
                break;
            }
            size_t seg_len = (size_t)(nl - (chunk + pos));
            const char *line_ptr = NULL;
            size_t line_len = 0u;
            if (carry_len == 0u) {
                line_ptr = chunk + pos;
                line_len = seg_len;
                if (line_len > 0u && line_ptr[line_len - 1u] == '\r') {
                    line_len--;
                }
            } else {
                if (append_carry_bytes(&carry, &carry_len, &carry_cap,
                                       chunk + pos, seg_len)) {
                    line_ptr = carry;
                    line_len = carry_len;
                    if (line_len > 0u && line_ptr[line_len - 1u] == '\r') {
                        line_len--;
                    }
                }
                carry_len = 0u;
            }

            if (!has_folds || !editor_folds_hidden(view->folds, line_idx)) {
                uint32_t span_rows = count_line_wrap_rows_from_bytes(
                    view, line_idx, line_ptr, (uint64_t)line_len,
                    wrap_w, tab_sz, space_w, has_any_hints);
                if (stop_at_target && target_row < rows + span_rows) {
                    if (out_line) *out_line = line_idx;
                    if (out_subrow) *out_subrow = target_row - rows;
                    hit = true;
                    break;
                }
                rows += span_rows;
                last_line = line_idx;
                last_sub = span_rows > 0u ? span_rows - 1u : 0u;
            }
            line_idx++;
            pos += seg_len + 1u;
        }
    }

    if (!hit && line_idx < scan_limit) {
        if (!has_folds || !editor_folds_hidden(view->folds, line_idx)) {
            uint32_t span_rows = count_line_wrap_rows_from_bytes(
                view, line_idx, carry ? carry : "", (uint64_t)carry_len,
                wrap_w, tab_sz, space_w, has_any_hints);
            if (stop_at_target && target_row < rows + span_rows) {
                if (out_line) *out_line = line_idx;
                if (out_subrow) *out_subrow = target_row - rows;
                hit = true;
            } else {
                rows += span_rows;
                last_line = line_idx;
                last_sub = span_rows > 0u ? span_rows - 1u : 0u;
            }
        }
    }

    free(carry);
    if (out_hit) *out_hit = hit;
    if (out_last_line) *out_last_line = last_line;
    if (out_last_sub) *out_last_sub = last_sub;
    return rows;
}

static uint32_t line_byte_to_wrap_subrow(const wsap_editor_view *view,
                                         uint32_t line_idx,
                                         const char *bytes,
                                         uint64_t len,
                                         uint64_t bcol,
                                         int wrap_w_px,
                                         uint32_t tab_sz)
{
    if (!view->soft_wrap || !bytes || len == 0u) {
        return 0u;
    }
    struct wrap_span stack_spans[16];
    struct wrap_span *spans = stack_spans;
    size_t n = compute_line_wrap_spans_alloc(view, line_idx, bytes, len, wrap_w_px,
                                             tab_sz, stack_spans, 16u, &spans);
    uint32_t sub = 0u;
    for (size_t i = 0u; i < n; i++) {
        bool last = (i + 1u == n);
        if (bcol >= spans[i].byte_start && (last ? bcol <= spans[i].byte_end : bcol < spans[i].byte_end)) {
            sub = (uint32_t)i;
            break;
        }
    }
    if (spans != stack_spans) free(spans);
    return sub;
}

static void resolve_visual_row_at(const wsap_editor_view *view,
                                  int vis_row,
                                  uint32_t *out_doc_line,
                                  uint32_t *out_subrow,
                                  struct wrap_span *out_span)
{
    const struct editor_text *txt = editor_document_text(view->doc);
    uint32_t total = editor_text_line_count(txt);
    if (total == 0u) {
        if (out_doc_line) *out_doc_line = 0u;
        if (out_subrow) *out_subrow = 0u;
        if (out_span) *out_span = (struct wrap_span){ 0u, 0u };
        return;
    }
    if (vis_row < 0) vis_row = 0;
    uint32_t tab_sz = view->tab_size > 0u ? view->tab_size : 4u;
    int wrap_w = view->soft_wrap ? editor_wrap_width_px(view, view->widget.bounds.width) : 0;

    uint32_t line = (uint32_t)(view->scroll_y_lines > 0 ? view->scroll_y_lines : 0);
    if (line >= total) line = total - 1u;
    while (line + 1u < total && view->folds && editor_folds_hidden(view->folds, line)) {
        line++;
    }

    uint32_t sub_start = view->soft_wrap && view->scroll_y_subrow > 0
        ? (uint32_t)view->scroll_y_subrow : 0u;
    int walked = 0;

    while (line < total) {
        if (view->folds && editor_folds_hidden(view->folds, line)) {
            line++;
            continue;
        }
        if (!view->soft_wrap) {
            if (walked == vis_row || line + 1u >= total) {
                if (out_doc_line) *out_doc_line = line;
                if (out_subrow) *out_subrow = 0u;
                if (out_span) {
                    struct editor_line li;
                    uint64_t len = editor_text_line(txt, line, &li) ? li.length : 0u;
                    *out_span = (struct wrap_span){ 0u, len };
                }
                return;
            }
            walked++;
            line++;
            continue;
        }
        struct editor_line li;
        char *bytes = read_line_copy(txt, line, &li);
        if (!bytes) {
            if (out_doc_line) *out_doc_line = line;
            if (out_subrow) *out_subrow = 0u;
            if (out_span) *out_span = (struct wrap_span){ 0u, 0u };
            return;
        }
        struct wrap_span stack_spans[16];
        struct wrap_span *spans = stack_spans;
        size_t n = compute_line_wrap_spans_alloc(view, line, bytes, li.length, wrap_w,
                                                 tab_sz, stack_spans, 16u, &spans);
        if (sub_start >= n) sub_start = (uint32_t)(n > 0u ? n - 1u : 0u);
        for (size_t si = sub_start; si < n; si++) {
            if (walked == vis_row || (line + 1u >= total && si + 1u == n)) {
                if (out_doc_line) *out_doc_line = line;
                if (out_subrow) *out_subrow = (uint32_t)si;
                if (out_span) *out_span = spans[si];
                if (spans != stack_spans) free(spans);
                free(bytes);
                return;
            }
            walked++;
        }
        if (spans != stack_spans) free(spans);
        free(bytes);
        sub_start = 0u;
        line++;
    }
    if (out_doc_line) *out_doc_line = total - 1u;
    if (out_subrow) *out_subrow = 0u;
    if (out_span) *out_span = (struct wrap_span){ 0u, 0u };
}

static uint64_t offset_from_pos(const wsap_editor_view *view, wui_tk_vec2i pos)
{
    const struct editor_text *txt = editor_document_text(view->doc);
    int rel_y = pos.y - view->widget.bounds.y - view->pad_y;
    if (rel_y < 0) rel_y = 0;
    int vis_row = rel_y / (view->line_h > 0 ? view->line_h : 20);

    uint32_t line = 0u;
    struct wrap_span span = { 0u, 0u };
    resolve_visual_row_at(view, vis_row, &line, NULL, &span);

    struct editor_line li;
    char *bytes = read_line_copy(txt, line, &li);
    if (!bytes) {
        return 0u;
    }
    int scroll_x = view->soft_wrap ? 0 : view->scroll_x_px;
    struct gutter_layout gl = compute_gutter_layout(view);
    int rel_x = pos.x - view->widget.bounds.x - gl.text_x0 + scroll_x;
    if (rel_x < 0) rel_x = 0;
    uint64_t se = span.byte_end <= li.length ? span.byte_end : li.length;
    uint64_t ss = span.byte_start <= se ? span.byte_start : se;
    bool is_last = (se == li.length);
    struct wsap_inlay_hint raw_hints[WSAP_MAX_LINE_HINTS];
    struct span_inlay_hint sh[WSAP_MAX_LINE_HINTS];
    size_t nsh = collect_span_inlay_hints(view, line, ss, se, is_last, raw_hints, sh);
    uint64_t byte_col = byte_col_from_x_px_h(view, bytes + ss, se - ss,
                                             (float)rel_x, view->tab_size, sh, nsh);
    free(bytes);
    return li.start + ss + byte_col;
}

#define WSAP_INDENT_SCAN_LIMIT 32u

struct line_sel_span {
    uint64_t start;
    uint64_t end;
};

static uint32_t count_visible_lines(wsap_editor_view *view,
                                    const struct editor_text *txt,
                                    uint32_t total_lines,
                                    int bounds_w)
{
    if (!view->soft_wrap) {
        if (!view->folds || editor_folds_count(view->folds) == 0u) {
            return total_lines;
        }
        uint32_t vis = 0u;
        for (uint32_t i = 0u; i < total_lines; i++) {
            if (!editor_folds_hidden(view->folds, i)) {
                vis++;
            }
        }
        return vis;
    }
    uint32_t tab_sz = view->tab_size > 0u ? view->tab_size : 4u;
    int wrap_w = editor_wrap_width_px(view, bounds_w);
    if (view->cached_wrap_rows_valid && view->cached_wrap_w_px == wrap_w) {
        return view->cached_wrap_total_rows;
    }
    bool has_folds = (view->folds && editor_folds_count(view->folds) > 0u);
    uint32_t scan_limit = total_lines < WSAP_WRAP_SCAN_LINE_CAP
        ? total_lines : WSAP_WRAP_SCAN_LINE_CAP;
    uint32_t rows = scan_wrap_rows_stream(view, txt, scan_limit, wrap_w, tab_sz, has_folds,
                                          false, 0u, NULL, NULL, NULL, NULL, NULL);
    if (total_lines > scan_limit) {
        if (!has_folds) {
            rows += total_lines - scan_limit;
        } else {
            for (uint32_t i = scan_limit; i < total_lines; i++) {
                if (!editor_folds_hidden(view->folds, i)) {
                    rows++;
                }
            }
        }
    }
    view->cached_wrap_w_px = wrap_w;
    view->cached_wrap_total_rows = rows;
    view->cached_wrap_rows_valid = true;
    return rows;
}

static uint32_t doc_line_to_visual_row(const wsap_editor_view *view,
                                       uint32_t doc_line,
                                       uint32_t total_lines)
{
    if (doc_line > total_lines) doc_line = total_lines;
    if (!view->folds || editor_folds_count(view->folds) == 0u) {
        return doc_line;
    }
    uint32_t row = 0u;
    for (uint32_t i = 0u; i < doc_line; i++) {
        if (!editor_folds_hidden(view->folds, i)) {
            row++;
        }
    }
    return row;
}

static uint32_t visual_row_to_doc_line(const wsap_editor_view *view,
                                       uint32_t target_row,
                                       uint32_t total_lines)
{
    if (total_lines == 0u) {
        return 0u;
    }
    if (!view->folds || editor_folds_count(view->folds) == 0u) {
        return target_row < total_lines ? target_row : total_lines - 1u;
    }
    uint32_t row = 0u;
    uint32_t last_vis = 0u;
    for (uint32_t i = 0u; i < total_lines; i++) {
        if (editor_folds_hidden(view->folds, i)) {
            continue;
        }
        last_vis = i;
        if (row == target_row) {
            return i;
        }
        row++;
    }
    return last_vis;
}

static uint32_t doc_pos_to_visual_row_wrap(const wsap_editor_view *view,
                                           const struct editor_text *txt,
                                           uint32_t doc_line,
                                           uint32_t subrow,
                                           uint32_t total_lines,
                                           int wrap_w,
                                           uint32_t tab_sz)
{
    if (doc_line > total_lines) doc_line = total_lines;
    if (!view->soft_wrap) {
        return doc_line_to_visual_row(view, doc_line, total_lines);
    }
    bool has_folds = (view->folds && editor_folds_count(view->folds) > 0u);
    uint32_t scan_limit = doc_line < WSAP_WRAP_SCAN_LINE_CAP ? doc_line : WSAP_WRAP_SCAN_LINE_CAP;
    uint32_t row = scan_wrap_rows_stream(view, txt, scan_limit, wrap_w, tab_sz, has_folds,
                                         false, 0u, NULL, NULL, NULL, NULL, NULL);
    if (doc_line > scan_limit) {
        if (!has_folds) {
            row += doc_line - scan_limit;
        } else {
            for (uint32_t i = scan_limit; i < doc_line; i++) {
                if (!editor_folds_hidden(view->folds, i)) {
                    row++;
                }
            }
        }
    }
    return row + subrow;
}

static void visual_row_to_doc_pos_wrap(const wsap_editor_view *view,
                                       const struct editor_text *txt,
                                       uint32_t target_row,
                                       uint32_t total_lines,
                                       int wrap_w,
                                       uint32_t tab_sz,
                                       uint32_t *out_line,
                                       uint32_t *out_subrow)
{
    if (total_lines == 0u) {
        *out_line = 0u;
        *out_subrow = 0u;
        return;
    }
    if (!view->soft_wrap) {
        *out_line = visual_row_to_doc_line(view, target_row, total_lines);
        *out_subrow = 0u;
        return;
    }
    bool has_folds = (view->folds && editor_folds_count(view->folds) > 0u);
    uint32_t scan_limit = total_lines < WSAP_WRAP_SCAN_LINE_CAP
        ? total_lines : WSAP_WRAP_SCAN_LINE_CAP;
    bool hit = false;
    uint32_t last_line = 0u;
    uint32_t last_sub = 0u;
    uint32_t row = scan_wrap_rows_stream(view, txt, scan_limit, wrap_w, tab_sz, has_folds,
                                         true, target_row, &hit, out_line, out_subrow,
                                         &last_line, &last_sub);
    if (hit) {
        return;
    }
    for (uint32_t i = scan_limit; i < total_lines; i++) {
        if (has_folds && editor_folds_hidden(view->folds, i)) {
            continue;
        }
        if (target_row < row + 1u) {
            *out_line = i;
            *out_subrow = 0u;
            return;
        }
        row++;
        last_line = i;
        last_sub = 0u;
    }
    *out_line = last_line;
    *out_subrow = last_sub;
}

static void scroll_step_visual_rows(wsap_editor_view *view, int delta)
{
    if (!view || !view->doc || delta == 0) {
        return;
    }
    const struct editor_text *txt = editor_document_text(view->doc);
    uint32_t total_lines = editor_text_line_count(txt);
    if (total_lines == 0u) {
        view->scroll_y_lines = 0;
        view->scroll_y_subrow = 0;
        return;
    }
    uint32_t tab_sz = view->tab_size > 0u ? view->tab_size : 4u;
    int wrap_w = view->soft_wrap ? editor_wrap_width_px(view, view->widget.bounds.width) : 0;
    uint32_t vis_total = count_visible_lines(view, txt, total_lines, view->widget.bounds.width);
    uint32_t cur_line = (uint32_t)(view->scroll_y_lines > 0 ? view->scroll_y_lines : 0);
    uint32_t cur_sub = view->soft_wrap && view->scroll_y_subrow > 0
        ? (uint32_t)view->scroll_y_subrow : 0u;
    int cur_row = (int)doc_pos_to_visual_row_wrap(view, txt, cur_line, cur_sub,
                                                  total_lines, wrap_w, tab_sz);
    int max_row = vis_total > 0u ? (int)vis_total - 1 : 0;
    int next_row = cur_row + delta;
    if (next_row < 0) next_row = 0;
    if (next_row > max_row) next_row = max_row;
    uint32_t nline = 0u, nsub = 0u;
    visual_row_to_doc_pos_wrap(view, txt, (uint32_t)next_row, total_lines,
                               wrap_w, tab_sz, &nline, &nsub);
    view->scroll_y_lines = (int)nline;
    view->scroll_y_subrow = view->soft_wrap ? (int)nsub : 0;
}

static void update_scrollbar_layout(wsap_editor_view *view,
                                    wui_tk_rect2i bounds,
                                    uint32_t total_lines)
{
    view->vbar_visible = false;
    view->hbar_visible = false;
    view->minimap_visible = false;
    view->minimap_rect = (wui_tk_rect2i){ 0 };
    view->cached_scroll_y_max = 0;
    view->cached_scroll_x_max = 0;
    view->vbar_track_rect = (wui_tk_rect2i){ 0 };
    view->vbar_thumb_rect = (wui_tk_rect2i){ 0 };
    view->hbar_track_rect = (wui_tk_rect2i){ 0 };
    view->hbar_thumb_rect = (wui_tk_rect2i){ 0 };

    if (!view->doc || bounds.width <= 0 || bounds.height <= 0) {
        view->minimap_hover = false;
        view->minimap_dragging = false;
        return;
    }

    int mm_w = minimap_width_px(view, bounds.width, bounds.height);
    int content_right = bounds.width - mm_w;
    if (mm_w > 0) {
        view->minimap_visible = true;
        view->minimap_rect = (wui_tk_rect2i){ content_right, 0, mm_w, bounds.height };
    } else {
        view->minimap_hover = false;
        view->minimap_dragging = false;
    }

    int page_lines = (int)wsap_editor_view_page_lines(view);
    if (page_lines < 1) page_lines = 1;
    const struct editor_text *txt = editor_document_text(view->doc);
    uint32_t vis_total = count_visible_lines(view, txt, total_lines, bounds.width);
    bool has_vbar = (vis_total > (uint32_t)page_lines);
    int max_scroll_y = has_vbar ? (int)vis_total - page_lines : 0;

    struct gutter_layout gl = compute_gutter_layout(view);
    int gw = gl.gutter_w;
    int text_viewport_w = content_right - gl.text_x0 - (has_vbar ? view->scrollbar_lane : 0);
    bool has_hbar = (!view->soft_wrap &&
                     text_viewport_w > 0 &&
                     view->cached_max_line_w > text_viewport_w);
    int content_w = view->cached_max_line_w + editor_px(view, 24);
    int max_scroll_x = has_hbar ? (content_w - text_viewport_w) : 0;
    if (max_scroll_x < 0) max_scroll_x = 0;

    int min_thumb = editor_px(view, 24);
    int v_track_full_h = bounds.height - (has_hbar ? view->scrollbar_lane : 0);
    if (has_vbar && v_track_full_h < min_thumb + view->scrollbar_pad * 2) {
        has_vbar = false;
        max_scroll_y = 0;
    }
    int h_track_full_w = content_right - gw - 1 - (has_vbar ? view->scrollbar_lane : 0);
    if (has_hbar && h_track_full_w < min_thumb + view->scrollbar_pad * 2) {
        has_hbar = false;
        max_scroll_x = 0;
    }

    if (has_vbar) {
        int track_y = 0;
        int track_h = v_track_full_h - view->scrollbar_pad * 2;
        int thumb_h = (int)((int64_t)track_h * page_lines / (int64_t)vis_total);
        if (thumb_h < min_thumb) thumb_h = min_thumb;
        if (thumb_h > track_h) thumb_h = track_h;
        int travel_h = track_h - thumb_h;

        uint32_t cur_line = (uint32_t)(view->scroll_y_lines > 0 ? view->scroll_y_lines : 0);
        uint32_t cur_sub = view->soft_wrap && view->scroll_y_subrow > 0
            ? (uint32_t)view->scroll_y_subrow : 0u;
        uint32_t tab_sz = view->tab_size > 0u ? view->tab_size : 4u;
        int wrap_w = view->soft_wrap ? editor_wrap_width_px(view, bounds.width) : 0;
        uint32_t vis_scroll_y = doc_pos_to_visual_row_wrap(
            view, txt, cur_line, cur_sub, total_lines, wrap_w, tab_sz);
        float frac = max_scroll_y > 0 ? (float)vis_scroll_y / (float)max_scroll_y : 0.0f;
        if (frac < 0.0f) frac = 0.0f;
        if (frac > 1.0f) frac = 1.0f;
        int thumb_y = track_y + view->scrollbar_pad + (int)(frac * (float)travel_h + 0.5f);

        view->vbar_visible = true;
        view->cached_scroll_y_max = max_scroll_y;
        view->vbar_track_rect = (wui_tk_rect2i){
            content_right - view->scrollbar_lane, track_y, view->scrollbar_lane, v_track_full_h
        };
        view->vbar_thumb_rect = (wui_tk_rect2i){
            content_right - view->scrollbar_lane, thumb_y, view->scrollbar_lane, thumb_h
        };
    } else {
        view->vbar_hover = false;
        view->vbar_dragging = false;
    }

    if (has_hbar) {
        int track_x = gw + 1;
        int track_w = h_track_full_w - view->scrollbar_pad * 2;
        int thumb_w = (int)((int64_t)track_w * text_viewport_w / (int64_t)content_w);
        if (thumb_w < min_thumb) thumb_w = min_thumb;
        if (thumb_w > track_w) thumb_w = track_w;
        int travel_w = track_w - thumb_w;

        float frac = max_scroll_x > 0 ? (float)view->scroll_x_px / (float)max_scroll_x : 0.0f;
        if (frac < 0.0f) frac = 0.0f;
        if (frac > 1.0f) frac = 1.0f;
        int thumb_x = track_x + view->scrollbar_pad + (int)(frac * (float)travel_w + 0.5f);

        view->hbar_visible = true;
        view->cached_scroll_x_max = max_scroll_x;
        view->hbar_track_rect = (wui_tk_rect2i){
            track_x, bounds.height - view->scrollbar_lane, h_track_full_w, view->scrollbar_lane
        };
        view->hbar_thumb_rect = (wui_tk_rect2i){
            thumb_x, bounds.height - view->scrollbar_lane, thumb_w, view->scrollbar_lane
        };
    } else {
        view->hbar_hover = false;
        view->hbar_dragging = false;
    }
}

static void draw_overview_ruler(wui_tk_paint_context *paint,
                                const wsap_editor_view *view,
                                const wsap_theme *th,
                                wui_tk_rect2i bounds,
                                const struct editor_text *txt,
                                uint32_t total_lines)
{
    int content_right = bounds.width - view->minimap_rect.width;
    if (total_lines == 0u || !txt || content_right <= view->scrollbar_lane) {
        return;
    }
    size_t nh = view->diff_hunks.count;
    size_t nm = view->search_match_count;
    size_t nd = view->diagnostics ? editor_diagnostics_count(view->diagnostics) : 0u;
    if (nh == 0u && nm == 0u && nd == 0u) {
        return;
    }
    wui_tk_rect2i lane = view->vbar_visible
        ? view->vbar_track_rect
        : (wui_tk_rect2i){
              content_right - view->scrollbar_lane,
              0,
              view->scrollbar_lane,
              bounds.height - (view->hbar_visible ? view->scrollbar_lane : 0),
          };
    int tx = lane.x;
    int ty = lane.y + view->scrollbar_pad;
    int tick = editor_px(view, 2);
    int track_h = lane.height - view->scrollbar_pad * 2;
    if (track_h < 8) {
        return;
    }

    /* Git diff hunk bands along the inner edge of the vertical scrollbar lane. */
    if (nh > 512u) nh = 512u;
    for (size_t i = 0u; i < nh; i++) {
        const struct wsap_diff_hunk *h = &view->diff_hunks.items[i];
        uint32_t span = h->count > 0u ? h->count : 1u;
        int y0 = ty + (int)((uint64_t)h->start_line * (uint64_t)track_h / (uint64_t)total_lines);
        int y1 = ty + (int)((uint64_t)(h->start_line + span) * (uint64_t)track_h / (uint64_t)total_lines);
        int hh = y1 - y0;
        if (hh < tick) hh = tick;
        if (y0 + hh > ty + track_h) hh = ty + track_h - y0;
        if (hh <= 0) continue;
        wui_tk_color dc = h->kind == WSAP_DIFF_ADDED ? th->git_added
                        : h->kind == WSAP_DIFF_MODIFIED ? th->git_modified
                        : th->git_deleted;
        wui_tk_paint_rect(paint, (wui_tk_rect2i){ tx + editor_px(view, 1), y0, tick, hh },
                          wui_tk_color_scale_alpha(dc, 0.78f));
    }

    /* Search match ticks centered in the scrollbar lane. */
    if (nm > 512u) nm = 512u;
    for (size_t i = 0u; i < nm; i++) {
        uint32_t mline = 0u;
        if (!editor_text_locate(txt, view->search_matches[i].start, &mline, NULL)) {
            continue;
        }
        int my = ty + (int)((uint64_t)mline * (uint64_t)track_h / (uint64_t)total_lines);
        if (my + tick > ty + track_h) my = ty + track_h - tick;
        wui_tk_color mc = (i == view->search_active_index)
            ? th->find_active
            : wui_tk_color_scale_alpha(th->warning, 0.72f);
        wui_tk_paint_rect(paint, (wui_tk_rect2i){ tx + editor_px(view, 3), my, editor_px(view, 4), tick }, mc);
    }

    /* Diagnostic severity ticks drawn last so errors remain legible over hunk bands. */
    if (nd > 512u) nd = 512u;
    for (size_t i = 0u; i < nd; i++) {
        struct editor_diagnostic d;
        if (!editor_diagnostics_get(view->diagnostics, i, &d)) {
            continue;
        }
        uint32_t dline = 0u;
        if (!editor_text_locate(txt, d.range.start, &dline, NULL)) {
            continue;
        }
        int dy = ty + (int)((uint64_t)dline * (uint64_t)track_h / (uint64_t)total_lines);
        if (dy + tick > ty + track_h) dy = ty + track_h - tick;
        wui_tk_color dc = d.severity == EDITOR_SEVERITY_ERROR ? th->error
                        : d.severity == EDITOR_SEVERITY_WARNING ? th->warning
                        : d.severity == EDITOR_SEVERITY_INFO ? th->info
                        : th->hint;
        float alpha = (d.severity == EDITOR_SEVERITY_ERROR || d.severity == EDITOR_SEVERITY_WARNING)
            ? 0.92f : 0.65f;
        wui_tk_paint_rect(paint, (wui_tk_rect2i){ tx + editor_px(view, 4), dy, editor_px(view, 5), tick },
                          wui_tk_color_scale_alpha(dc, alpha));
    }
}

static void minimap_push_band(wsap_editor_view *view, uint32_t rel_row,
                              int x_px, int w_px, uint8_t tok_kind)
{
    if (w_px <= 0) {
        return;
    }
    if (view->minimap_band_count == view->minimap_band_cap) {
        size_t ncap = view->minimap_band_cap > 0u ? view->minimap_band_cap * 2u : 256u;
        struct wsap_minimap_band *grown = realloc(view->minimap_bands, ncap * sizeof(*grown));
        if (!grown) {
            return;
        }
        view->minimap_bands = grown;
        view->minimap_band_cap = ncap;
    }
    view->minimap_bands[view->minimap_band_count++] = (struct wsap_minimap_band){
        .rel_row = rel_row,
        .x_px = (uint16_t)x_px,
        .w_px = (uint16_t)w_px,
        .tok_kind = tok_kind < 20u ? tok_kind : 0u,
    };
}

static void minimap_compute_window(const wsap_editor_view *view,
                                   uint32_t total_lines,
                                   int bounds_h,
                                   uint32_t *out_start,
                                   uint32_t *out_shown)
{
    int avail_h = bounds_h - editor_px(view, 4) * 2;
    uint32_t cap_rows = avail_h >= view->minimap_pitch
        ? (uint32_t)(avail_h / view->minimap_pitch)
        : 1u;
    if (total_lines <= cap_rows) {
        *out_start = 0u;
        *out_shown = total_lines;
        return;
    }
    uint32_t cur_line = (uint32_t)(view->scroll_y_lines > 0 ? view->scroll_y_lines : 0);
    uint32_t page = wsap_editor_view_page_lines(view);
    uint32_t max_scroll = total_lines > page ? total_lines - page : 1u;
    float frac = (float)cur_line / (float)max_scroll;
    if (frac < 0.0f) frac = 0.0f;
    if (frac > 1.0f) frac = 1.0f;
    uint32_t max_start = total_lines - cap_rows;
    *out_start = (uint32_t)(frac * (float)max_start + 0.5f);
    if (*out_start > max_start) *out_start = max_start;
    *out_shown = cap_rows;
}

static void minimap_scroll_to_y(wsap_editor_view *view, int ly, int bounds_h)
{
    if (!view || !view->doc || view->minimap_lines_shown == 0u) {
        return;
    }
    const struct editor_text *txt = editor_document_text(view->doc);
    uint32_t total_lines = editor_text_line_count(txt);
    uint32_t page = wsap_editor_view_page_lines(view);
    int max_scroll = total_lines > page ? (int)(total_lines - page) : 0;
    int avail_h = bounds_h - editor_px(view, 4) * 2;
    if (avail_h < view->minimap_pitch) {
        return;
    }
    int rel_y = ly - view->minimap_rect.y - editor_px(view, 4);
    int row_idx = rel_y / view->minimap_pitch;
    if (row_idx < 0) row_idx = 0;
    if ((uint32_t)row_idx >= view->minimap_lines_shown) {
        row_idx = (int)view->minimap_lines_shown - 1;
    }
    int target_line = (int)view->minimap_start_line + row_idx - (int)(page / 2u);
    if (target_line < 0) target_line = 0;
    if (target_line > max_scroll) target_line = max_scroll;
    view->scroll_y_lines = target_line;
    view->scroll_y_subrow = 0;
}

static void draw_minimap(wui_tk_paint_context *paint,
                         wsap_editor_view *view,
                         const wsap_theme *th,
                         wui_tk_rect2i bounds,
                         const struct editor_text *txt,
                         uint32_t total_lines,
                         uint64_t doc_rev)
{
    if (!view->minimap_visible || !txt || total_lines == 0u) {
        return;
    }
    wui_tk_rect2i mr = view->minimap_rect;
    int inner_w = mr.width - editor_px(view, 5) * 2;
    if (inner_w < 8) {
        return;
    }
    uint32_t start_line = 0u, shown = 0u;
    minimap_compute_window(view, total_lines, bounds.height, &start_line, &shown);
    view->minimap_start_line = start_line;
    view->minimap_lines_shown = shown;

    /* Cache simplified syntax bands per document revision, theme, and visible window. */
    if (view->minimap_cache_rev != doc_rev ||
        view->minimap_cache_theme != th ||
        view->minimap_cache_start != start_line ||
        view->minimap_cache_lines != shown) {
        view->minimap_band_count = 0u;
        float column_w = 0.85f * view->mono.scale;
        int min_band_w = wui_tk_max_i32(1, editor_px(view, 1));
        uint32_t tab_sz = view->tab_size > 0u ? view->tab_size : 4u;
        struct wsap_tok toks[64];
        for (uint32_t ri = 0u; ri < shown; ri++) {
            uint32_t li_idx = start_line + ri;
            struct editor_line li;
            char *bytes = read_line_copy(txt, li_idx, &li);
            if (!bytes) {
                continue;
            }
            size_t ntoks = view->syntax
                ? wsap_syntax_tokens_for_line(view->syntax, li_idx, (uint32_t)li.start,
                                              (uint32_t)li.length, bytes, toks,
                                              sizeof(toks) / sizeof(toks[0]))
                : 0u;
            uint32_t vcol = 0u;
            size_t ti = 0u;
            size_t emitted = 0u;
            bool run_open = false;
            int run_x0 = 0, run_x1 = 0;
            uint8_t run_kind = WSAP_TOK_DEFAULT;
            uint32_t gap_cols = 0u;
            for (size_t bi = 0u; bi < (size_t)li.length && emitted < WSAP_MINIMAP_MAX_BANDS_PER_LINE; ) {
                unsigned char c = (unsigned char)bytes[bi];
                if (c == '\t') {
                    uint32_t adv = tab_sz - (vcol % tab_sz);
                    vcol += adv;
                    gap_cols += adv;
                    bi++;
                    continue;
                }
                if (c == ' ' || c == '\r') {
                    vcol++;
                    gap_cols++;
                    bi++;
                    continue;
                }
                while (ti < ntoks && toks[ti].start + toks[ti].len <= bi) ti++;
                uint8_t tk = WSAP_TOK_DEFAULT;
                if (ti < ntoks && bi >= toks[ti].start) {
                    tk = toks[ti].kind < 20u ? toks[ti].kind : 0u;
                }
                int x0 = (int)((float)vcol * column_w);
                if (x0 >= inner_w) {
                    break;
                }
                int x1 = wui_tk_min_i32(inner_w, x0 + min_band_w);
                if (run_open && tk == run_kind && gap_cols <= 1u) {
                    run_x1 = x1;
                } else {
                    if (run_open) {
                        minimap_push_band(view, ri, run_x0, run_x1 - run_x0, run_kind);
                        emitted++;
                        if (emitted >= WSAP_MINIMAP_MAX_BANDS_PER_LINE) {
                            run_open = false;
                            break;
                        }
                    }
                    run_open = true;
                    run_x0 = x0;
                    run_x1 = x1;
                    run_kind = tk;
                }
                gap_cols = 0u;
                vcol++;
                if (c < 0x80u) bi += 1u;
                else if ((c & 0xE0u) == 0xC0u) bi += 2u;
                else if ((c & 0xF0u) == 0xE0u) bi += 3u;
                else bi += 4u;
            }
            if (run_open && emitted < WSAP_MINIMAP_MAX_BANDS_PER_LINE) {
                int clamped_w = (run_x1 > inner_w ? inner_w : run_x1) - run_x0;
                minimap_push_band(view, ri, run_x0, clamped_w, run_kind);
            }
            free(bytes);
        }
        view->minimap_cache_rev = doc_rev;
        view->minimap_cache_theme = th;
        view->minimap_cache_start = start_line;
        view->minimap_cache_lines = shown;
    }

    wui_tk_paint_push_clip(paint, mr);
    wui_tk_paint_rect(paint, mr, wui_tk_color_scale_alpha(th->elevated, 0.25f));
    wui_tk_paint_rect(paint, (wui_tk_rect2i){ mr.x, mr.y, 1, mr.height },
                      wui_tk_color_scale_alpha(th->border, 0.55f));

    uint32_t cur_line = (uint32_t)(view->scroll_y_lines > 0 ? view->scroll_y_lines : 0);
    uint32_t page = wsap_editor_view_page_lines(view);
    int lens_y0 = mr.y + editor_px(view, 4) +
                  (int)((int64_t)cur_line - (int64_t)start_line) * view->minimap_pitch;
    int lens_h = (int)page * view->minimap_pitch;
    if (lens_h < 10) lens_h = 10;
    if (lens_y0 < mr.y) {
        lens_h -= (mr.y - lens_y0);
        lens_y0 = mr.y;
    }
    if (lens_y0 + lens_h > mr.y + mr.height) {
        lens_h = mr.y + mr.height - lens_y0;
    }
    if (lens_h > 0) {
        bool hot = view->minimap_hover || view->minimap_dragging;
        wui_tk_paint_rect(paint, (wui_tk_rect2i){ mr.x + 1, lens_y0, mr.width - 1, lens_h },
                          wui_tk_color_scale_alpha(th->fg_muted, hot ? 0.16f : 0.10f));
        wui_tk_paint_rect(paint, (wui_tk_rect2i){ mr.x + 1, lens_y0, mr.width - 1, 1 },
                          wui_tk_color_scale_alpha(th->border, 0.35f));
        wui_tk_paint_rect(paint, (wui_tk_rect2i){ mr.x + 1, lens_y0 + lens_h - 1, mr.width - 1, 1 },
                          wui_tk_color_scale_alpha(th->border, 0.35f));
    }

    int band_h = editor_px(view, 2);
    int base_y = mr.y + editor_px(view, 4);
    int base_x = mr.x + editor_px(view, 5);
    for (size_t i = 0u; i < view->minimap_band_count; i++) {
        const struct wsap_minimap_band *b = &view->minimap_bands[i];
        int by = base_y + (int)b->rel_row * view->minimap_pitch;
        if (by + band_h > mr.y + mr.height) {
            break;
        }
        wui_tk_color bc = wui_tk_color_scale_alpha(th->tok[b->tok_kind], 0.48f);
        wui_tk_paint_rect(paint, (wui_tk_rect2i){ base_x + b->x_px, by, b->w_px, band_h }, bc);
    }
    wui_tk_paint_pop_clip(paint);
}

static void draw_overlay_scrollbars(wui_tk_paint_context *paint,
                                    const wsap_editor_view *view,
                                    const wsap_theme *th,
                                    wui_tk_rect2i bounds,
                                    const struct editor_text *txt,
                                    uint32_t total_lines)
{
    draw_overview_ruler(paint, view, th, bounds, txt, total_lines);
    if (view->vbar_visible) {
        bool hot = view->vbar_hover || view->vbar_dragging;
        int pill_w = editor_px(view, hot ? 6 : 4);
        int radius = editor_px(view, hot ? 3 : 2);
        int rx = view->vbar_thumb_rect.x + view->vbar_thumb_rect.width - editor_px(view, hot ? 2 : 3) - pill_w;
        wui_tk_color col = wui_tk_color_scale_alpha(th->fg_muted, hot ? 0.65f : 0.35f);
        wui_tk_paint_rounded_rect(
            paint,
            (wui_tk_rect2i){ rx, view->vbar_thumb_rect.y, pill_w, view->vbar_thumb_rect.height },
            radius, col);
    }
    if (view->hbar_visible) {
        bool hot = view->hbar_hover || view->hbar_dragging;
        int pill_h = editor_px(view, hot ? 6 : 4);
        int radius = editor_px(view, hot ? 3 : 2);
        int ry = view->hbar_thumb_rect.y + view->hbar_thumb_rect.height - editor_px(view, hot ? 2 : 3) - pill_h;
        wui_tk_color col = wui_tk_color_scale_alpha(th->fg_muted, hot ? 0.65f : 0.35f);
        wui_tk_paint_rounded_rect(
            paint,
            (wui_tk_rect2i){ view->hbar_thumb_rect.x, ry, view->hbar_thumb_rect.width, pill_h },
            radius, col);
    }
}

static uint32_t advance_leading_ws(const char *bytes, uint64_t len, uint32_t tab_sz,
                                   uint32_t vcol, uint64_t *out_used, bool *out_all_ws)
{
    uint64_t i = 0u;
    while (i < len) {
        char c = bytes[i];
        if (c == ' ') {
            vcol++;
            i++;
        } else if (c == '\t') {
            vcol += tab_sz - (vcol % tab_sz);
            i++;
        } else {
            break;
        }
    }
    if (out_used) *out_used = i;
    if (out_all_ws) *out_all_ws = (i == len);
    return vcol;
}

static uint32_t line_leading_ws_vcol_fast(const struct editor_text *txt,
                                          uint32_t line_idx,
                                          uint32_t tab_sz,
                                          bool *out_all_ws)
{
    struct editor_line li;
    if (!editor_text_line(txt, line_idx, &li)) {
        if (out_all_ws) *out_all_ws = true;
        return 0u;
    }
    uint32_t vcol = 0u;
    uint64_t off = 0u;
    char chunk[128];
    /* Cap the scan so very long whitespace-only lines stay bounded without heap allocation. */
    uint64_t max_scan = li.length < 512u ? li.length : 512u;
    while (off < max_scan) {
        uint64_t take = max_scan - off;
        if (take > sizeof(chunk)) take = sizeof(chunk);
        editor_text_copy(txt, li.start + off, take, chunk);
        bool chunk_all_ws = false;
        vcol = advance_leading_ws(chunk, take, tab_sz, vcol, NULL, &chunk_all_ws);
        if (!chunk_all_ws) {
            if (out_all_ws) *out_all_ws = false;
            return vcol;
        }
        off += take;
    }
    if (out_all_ws) *out_all_ws = (off == li.length);
    return vcol;
}

static uint32_t blank_line_indent_vcol(const struct editor_text *txt,
                                       uint32_t line_idx,
                                       uint32_t total_lines,
                                       uint32_t tab_sz,
                                       bool has_prev_hint,
                                       uint32_t prev_hint,
                                       bool *out_has_next,
                                       uint32_t *out_next_line,
                                       uint32_t *out_next_vcol)
{
    uint32_t prev_vcol = prev_hint;
    bool found_prev = has_prev_hint;
    if (!found_prev) {
        for (uint32_t step = 1u; step <= WSAP_INDENT_SCAN_LIMIT && step <= line_idx; step++) {
            bool all_ws = false;
            uint32_t v = line_leading_ws_vcol_fast(txt, line_idx - step, tab_sz, &all_ws);
            if (!all_ws) {
                prev_vcol = v;
                found_prev = true;
                break;
            }
        }
    }
    if (!found_prev || prev_vcol == 0u) {
        return 0u;
    }
    if (out_has_next && *out_has_next && out_next_line && line_idx < *out_next_line) {
        uint32_t nv = *out_next_vcol;
        return prev_vcol < nv ? prev_vcol : nv;
    }
    for (uint32_t step = 1u; step <= WSAP_INDENT_SCAN_LIMIT && line_idx + step < total_lines; step++) {
        uint32_t cand = line_idx + step;
        bool all_ws = false;
        uint32_t v = line_leading_ws_vcol_fast(txt, cand, tab_sz, &all_ws);
        if (!all_ws) {
            if (out_has_next) *out_has_next = true;
            if (out_next_line) *out_next_line = cand;
            if (out_next_vcol) *out_next_vcol = v;
            return prev_vcol < v ? prev_vcol : v;
        }
    }
    return 0u;
}

static bool is_line_byte_selected(const wsap_editor_view *view,
                                  uint64_t line_start,
                                  uint64_t byte_col,
                                  const struct line_sel_span *sels,
                                  size_t sel_count,
                                  bool sel_overflow)
{
    for (size_t i = 0u; i < sel_count; i++) {
        if (byte_col >= sels[i].start && byte_col < sels[i].end) {
            return true;
        }
    }
    if (!sel_overflow) {
        return false;
    }
    uint64_t off = line_start + byte_col;
    for (size_t ci = 0u; ci < view->cursors.count; ci++) {
        struct wsap_cursor c = view->cursors.items[ci];
        uint64_t s = wsap_cursor_start(c);
        uint64_t e = wsap_cursor_end(c);
        if (off >= s && off < e) {
            return true;
        }
    }
    return false;
}

static void draw_space_dot(wui_tk_paint_context *paint,
                           float sx, float space_w, int py, int lh,
                           int gw, int max_x, wui_tk_color color)
{
    if (color.a == 0u) {
        return;
    }
    int dot_sz = wui_tk_ctx_px(paint->widget ? &paint->widget->style_scale : NULL, 2);
    int dx = (int)(sx + (space_w - (float)dot_sz) * 0.5f + 0.5f);
    if (dx + dot_sz <= gw || dx >= max_x) {
        return;
    }
    int dy = py + (lh - dot_sz) / 2;
    wui_tk_paint_rect(paint, (wui_tk_rect2i){ dx, dy, dot_sz, dot_sz }, color);
}

static void draw_tab_arrow(wui_tk_paint_context *paint, const wsap_editor_view *view,
                           float sx, float tw, int py, int lh,
                           int gw, int max_x, wui_tk_color color)
{
    float scale = view->mono.scale;
    if (tw <= 2.0f * scale || color.a == 0u) {
        return;
    }
    int x0 = (int)(sx + 2.0f * scale + 0.5f);
    int x1 = (int)(sx + tw - 2.0f * scale + 0.5f);
    if (x1 <= x0 + 1) {
        x0 = (int)(sx + 1.0f * scale + 0.5f);
        x1 = (int)(sx + tw - 1.0f * scale + 0.5f);
    }
    if (x1 <= x0) {
        draw_space_dot(paint, sx, tw, py, lh, gw, max_x, color);
        return;
    }
    if (x1 + 2 <= gw || x0 - 2 >= max_x) {
        return;
    }
    int mid_y = py + lh / 2;
    wui_tk_paint_rect(paint, (wui_tk_rect2i){ x0, mid_y, x1 - x0 + 1, editor_px(view, 1) }, color);

    float head = (float)(x1 - x0) - 1.0f;
    if (head > 3.0f * scale) head = 3.0f * scale;
    if (head >= 2.0f) {
        /* Draw the chevron as a vector path so diagonal strokes stay connected on both CPU and GPU backends. */
        float tip_x = (float)x1 + 0.5f;
        float cy = (float)mid_y + 0.5f * scale;
        wui_tk_vec2f chev[3] = {
            wui_tk_vec2f_make(tip_x - head, cy - head),
            wui_tk_vec2f_make(tip_x, cy),
            wui_tk_vec2f_make(tip_x - head, cy + head),
        };
        wui_tk_scene_style st = {
            .color = color,
            .blend = WUI_TK_BLEND_PREMUL,
            .xform = wui_tk_xform_identity(),
        };
        (void)wui_tk_scene_add_path_px(paint->scene, chev, 3u, false, false, 1.1f * scale, &st);
    }
}

static void draw_segment_space_markers(wui_tk_paint_context *paint,
                                       const wsap_editor_view *view,
                                       const char *bytes,
                                       size_t seg_start,
                                       size_t seg_end,
                                       uint64_t lead_bytes,
                                       const struct line_sel_span *sels,
                                       size_t sel_count,
                                       bool sel_overflow,
                                       uint64_t line_start_off,
                                       float seg_x,
                                       float space_w,
                                       int py,
                                       int lh,
                                       int gw,
                                       int max_x,
                                       bool bold,
                                       bool italic,
                                       wui_tk_color ws_unsel,
                                       wui_tk_color ws_sel)
{
    bool can_have_lead = (uint64_t)seg_start < lead_bytes;
    bool can_have_sel = (sel_count > 0u || sel_overflow);
    if (!can_have_lead && !can_have_sel) {
        return;
    }
    float sx = seg_x;
    size_t run_pos = seg_start;
    while (run_pos < seg_end) {
        size_t sp = run_pos;
        while (sp < seg_end && bytes[sp] != ' ') {
            sp++;
        }
        if (sp >= seg_end) {
            break;
        }
        if (!can_have_sel && (uint64_t)sp >= lead_bytes) {
            break;
        }
        if (sp > run_pos) {
            sx += measure_segment_px(view, bytes + run_pos, sp - run_pos, bold, italic);
        }
        bool sel = can_have_sel &&
                   is_line_byte_selected(view, line_start_off, (uint64_t)sp,
                                         sels, sel_count, sel_overflow);
        if ((uint64_t)sp < lead_bytes || sel) {
            draw_space_dot(paint, sx, space_w, py, lh, gw, max_x, sel ? ws_sel : ws_unsel);
        }
        sx += space_w;
        run_pos = sp + 1u;
    }
}

static void draw_measured_line_text(wui_tk_paint_context *paint,
                                    const wsap_editor_view *view,
                                    int x, int y, int h,
                                    const char *utf8, size_t len, float advance,
                                    wui_tk_color color, bool italic, bool bold)
{
    if (!utf8 || len == 0u || color.a == 0u) {
        return;
    }
    int cw = view->cell_w > 0 ? view->cell_w : 8;
    wui_tk_rect2i r = { x, y, wui_tk_max_i32(1, (int)ceilf(advance)), h };
    wsap_mono_paint(paint, r, wui_tk_str_from(utf8, len), color, view->fonts,
                    wsap_mono_font(&view->widget, view->font_size_px, bold, italic), cw);
}

static void draw_line_text(wui_tk_paint_context *paint,
                           const wsap_editor_view *view,
                           int x, int y, int h,
                           const char *utf8, size_t len,
                           wui_tk_color color, bool italic, bool bold)
{
    float advance = measure_segment_px(view, utf8, len, bold, italic);
    draw_measured_line_text(paint, view, x, y, h, utf8, len, advance, color, italic, bold);
}

static float draw_line_segment(wui_tk_paint_context *paint,
                               const wsap_editor_view *view,
                               float x, int y, int h, int clip_left, int clip_right,
                               const char *utf8, size_t len,
                               wui_tk_color color, bool italic, bool bold)
{
    float advance = measure_segment_px(view, utf8, len, bold, italic);
    int tx = (int)roundf(x);
    /* The scene extends the run's ink bounds by one em on each side. */
    float pad = ceilf(view->mono.size_px);
    if (tx - pad < clip_right && tx + advance + pad > clip_left) {
        draw_measured_line_text(paint, view, tx, y, h, utf8, len, advance, color, italic, bold);
    }
    return advance;
}

#define WSAP_POPUP_MAX_LINES 16
#define WSAP_POPUP_MAX_WIDTH 520
#define WSAP_HOVER_DWELL_MS 360u
#define WSAP_BLAME_HOVER_DWELL_MS 250u
#define WSAP_BLAME_LINK_LABEL "Open commit diff"

struct popup_line_slice {
    const char *ptr;
    size_t len;
    bool is_hr;
    bool is_diag;
};

static bool is_ident_byte(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '_' || c >= 0x80u;
}

static bool is_modifier_key(uint8_t key)
{
    return key == WUI_TK_UI_KEY_LSHIFT || key == WUI_TK_UI_KEY_RSHIFT ||
           key == WUI_TK_UI_KEY_LCTRL || key == WUI_TK_UI_KEY_RCTRL ||
           key == WUI_TK_UI_KEY_LALT || key == WUI_TK_UI_KEY_RALT ||
           key == WUI_TK_UI_KEY_LSUPER || key == WUI_TK_UI_KEY_RSUPER ||
           key == WUI_TK_UI_KEY_LHYPER || key == WUI_TK_UI_KEY_RHYPER ||
           key == WUI_TK_UI_KEY_LMETA || key == WUI_TK_UI_KEY_RMETA ||
           key == WUI_TK_UI_KEY_ISO_LEVEL3_SHIFT || key == WUI_TK_UI_KEY_ISO_LEVEL5_SHIFT;
}

static size_t utf8_next_char(const char *s, size_t len, size_t pos)
{
    if (pos >= len) return len;
    size_t next = pos + 1u;
    while (next < len && ((unsigned char)s[next] & 0xC0u) == 0x80u) {
        next++;
    }
    return next;
}

static bool is_fence_marker_line(const char *s, size_t len)
{
    size_t i = 0u;
    while (i < len && (s[i] == ' ' || s[i] == '\t')) {
        i++;
    }
    return (len - i >= 3u && s[i] == '`' && s[i + 1u] == '`' && s[i + 2u] == '`');
}

static bool is_hr_marker_line(const char *s, size_t len)
{
    size_t i = 0u;
    while (i < len && (s[i] == ' ' || s[i] == '\t')) {
        i++;
    }
    if (i >= len) {
        return false;
    }
    char ch = s[i];
    if (ch != '-' && ch != '*' && ch != '_') {
        return false;
    }
    size_t marks = 0u;
    for (; i < len; i++) {
        if (s[i] == ch) {
            marks++;
        } else if (s[i] != ' ' && s[i] != '\t') {
            return false;
        }
    }
    return marks >= 3u;
}

static bool word_bounds_at(const wsap_editor_view *view, uint64_t off,
                           uint64_t *out_start, uint64_t *out_end)
{
    if (!view || !view->doc) return false;
    const struct editor_text *txt = editor_document_text(view->doc);
    uint32_t line = 0u;
    uint64_t col = 0u;
    if (!editor_text_locate(txt, off, &line, &col)) {
        return false;
    }
    struct editor_line li;
    char *bytes = read_line_copy(txt, line, &li);
    if (!bytes) {
        return false;
    }
    if (col >= li.length || !is_ident_byte((unsigned char)bytes[col])) {
        free(bytes);
        return false;
    }
    uint64_t s = col;
    while (s > 0u && is_ident_byte((unsigned char)bytes[s - 1u])) {
        s--;
    }
    uint64_t e = col + 1u;
    while (e < li.length && is_ident_byte((unsigned char)bytes[e])) {
        e++;
    }
    free(bytes);
    if (out_start) *out_start = li.start + s;
    if (out_end) *out_end = li.start + e;
    return true;
}

static void clear_popup_sel(wsap_editor_view *view)
{
    view->popup_has_sel = false;
    wui_tk_text_select_clear(&view->popup_sel);
}

static void clear_popup_anchor(wsap_editor_view *view)
{
    view->popup_is_hover = false;
    view->popup_has_anchor = false;
    view->popup_anchor_line = 0u;
    view->popup_anchor_off = 0u;
    view->popup_hl_start = 0u;
    view->popup_hl_end = 0u;
    view->popup_rect_valid = false;
    view->popup_diag[0] = '\0';
    view->popup_diag_end = 0u;
    view->popup_diag_severity = EDITOR_SEVERITY_HINT;
    view->blame_popup_active = false;
    view->blame_popup_hash[0] = '\0';
    view->blame_popup_link_rect = (wui_tk_rect2i){ 0 };
    view->blame_popup_hash_rect = (wui_tk_rect2i){ 0 };
    view->blame_popup_link_hover = false;
    view->debug_hover_active = false;
    view->debug_hover_expandable = false;
    view->debug_hover_expanded = false;
    view->debug_hover_selected = 0;
    view->debug_hover_expr[0] = '\0';
    view->debug_hover_value[0] = '\0';
    clear_popup_sel(view);
}

#define WSAP_DEBUG_HOVER_MAX_ROWS 13

struct debug_hover_row {
    const char *text;
    size_t len;
    bool is_child;
    char owned[160];
};

static void trim_ws_range(const char *s, size_t *io_start, size_t *io_end)
{
    size_t a = *io_start;
    size_t b = *io_end;
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) a++;
    while (b > a && (s[b - 1u] == ' ' || s[b - 1u] == '\t' || s[b - 1u] == '\r' || s[b - 1u] == '\n')) b--;
    *io_start = a;
    *io_end = b;
}

static int debug_hover_push_owned(struct debug_hover_row *rows, int count,
                                  const char *src, size_t len, bool is_child)
{
    if (count >= WSAP_DEBUG_HOVER_MAX_ROWS) {
        return count;
    }
    struct debug_hover_row *r = &rows[count];
    size_t max_len = sizeof(r->owned) - 1u;
    if (len > max_len) len = max_len;
    if (len > 0u) memcpy(r->owned, src, len);
    r->owned[len] = '\0';
    r->text = r->owned;
    r->len = len;
    r->is_child = is_child;
    return count + 1;
}

static int debug_hover_build_rows(const wsap_editor_view *view,
                                  struct debug_hover_row rows[WSAP_DEBUG_HOVER_MAX_ROWS])
{
    if (!view || !view->debug_hover_active) {
        return 0;
    }
    const char *val = view->debug_hover_value;
    size_t vlen = strlen(val);
    const char *nl = memchr(val, '\n', vlen);
    size_t summary_len = nl ? (size_t)(nl - val) : vlen;
    while (summary_len > 0u && (val[summary_len - 1u] == '\r' || val[summary_len - 1u] == ' ')) {
        summary_len--;
    }
    if (summary_len > 96u) summary_len = 96u;
    int n = debug_hover_push_owned(rows, 0, val, summary_len, false);
    if (!view->debug_hover_expandable || !view->debug_hover_expanded) {
        return n;
    }

    if (nl) {
        size_t pos = (size_t)(nl - val) + 1u;
        while (pos < vlen && n < WSAP_DEBUG_HOVER_MAX_ROWS) {
            const char *next = memchr(val + pos, '\n', vlen - pos);
            size_t end = next ? (size_t)(next - val) : vlen;
            size_t a = pos, b = end;
            trim_ws_range(val, &a, &b);
            if (b > a) {
                n = debug_hover_push_owned(rows, n, val + a, b - a, true);
            }
            if (!next) break;
            pos = end + 1u;
        }
        return n;
    }

    /* Split GDB/LLDB-style single-line "{a = 1, b = 2}" struct readouts into child rows. */
    const char *lbrace = memchr(val, '{', vlen);
    const char *rbrace = vlen > 0u ? val + vlen - 1u : NULL;
    while (rbrace && rbrace > val && (*rbrace == ' ' || *rbrace == '\t')) rbrace--;
    if (lbrace && rbrace && rbrace > lbrace + 1 && *rbrace == '}') {
        size_t inner_s = (size_t)(lbrace - val) + 1u;
        size_t inner_e = (size_t)(rbrace - val);
        size_t seg_s = inner_s;
        int depth = 0;
        bool in_quote = false;
        char qchar = '\0';
        for (size_t i = inner_s; i <= inner_e && n < WSAP_DEBUG_HOVER_MAX_ROWS; i++) {
            char c = (i < inner_e) ? val[i] : ',';
            if (in_quote) {
                if (c == '\\' && i + 1u < inner_e) {
                    i++;
                } else if (c == qchar) {
                    in_quote = false;
                }
                continue;
            }
            if (c == '"' || c == '\'') {
                in_quote = true;
                qchar = c;
            } else if (c == '{' || c == '[' || c == '(') {
                depth++;
            } else if (c == '}' || c == ']' || c == ')') {
                if (depth > 0) depth--;
            } else if (c == ',' && depth == 0) {
                size_t a = seg_s, b = i;
                trim_ws_range(val, &a, &b);
                if (b > a) {
                    n = debug_hover_push_owned(rows, n, val + a, b - a, true);
                }
                seg_s = i + 1u;
            }
        }
    }
    if (n == 1 && vlen > 0u) {
        n = debug_hover_push_owned(rows, n, val, vlen, true);
    }
    return n;
}

static bool has_committed_hash(const char *hash)
{
    if (!hash || !hash[0]) {
        return false;
    }
    for (size_t i = 0u; hash[i]; i++) {
        if (hash[i] != '0') {
            return true;
        }
    }
    return false;
}

static bool is_over_blame_link(const wsap_editor_view *view, wui_tk_vec2i lpos)
{
    if (!view->popup_visible || !view->blame_popup_active || !view->blame_popup_hash[0]) {
        return false;
    }
    return (view->blame_popup_link_rect.width > 0 &&
            wui_tk_rect2i_contains(view->blame_popup_link_rect, lpos)) ||
           (view->blame_popup_hash_rect.width > 0 &&
            wui_tk_rect2i_contains(view->blame_popup_hash_rect, lpos));
}

static size_t bounded_strlen(const char *s, size_t max_len)
{
    const char *nul = memchr(s, '\0', max_len);
    return nul ? (size_t)(nul - s) : max_len;
}

static void rebuild_popup_combined(wsap_editor_view *view)
{
    char prev[sizeof(view->popup_combined)];
    memcpy(prev, view->popup_combined, sizeof(prev));

    size_t off = 0u;
    size_t cap = sizeof(view->popup_combined);
    view->popup_combined[0] = '\0';
    view->popup_diag_end = 0u;

    if (view->popup_diag[0]) {
        const size_t max_dl = sizeof(view->popup_diag) - 1u;
        size_t dl = bounded_strlen(view->popup_diag, max_dl);
        if (dl > max_dl) dl = max_dl;
        if (dl >= cap) dl = cap - 1u;
        memcpy(view->popup_combined, view->popup_diag, dl);
        off = dl;
        view->popup_diag_end = off;
        if (view->popup_body[0] && off + 5u < cap) {
            memcpy(view->popup_combined + off, "\n---\n", 5u);
            off += 5u;
        }
    }
    if (view->popup_body[0] && off + 1u < cap) {
        const size_t max_bl = sizeof(view->popup_body) - 1u;
        size_t bl = bounded_strlen(view->popup_body, max_bl);
        if (bl > max_bl) bl = max_bl;
        size_t room = cap - 1u - off;
        if (bl > room) bl = room;
        memcpy(view->popup_combined + off, view->popup_body, bl);
        off += bl;
    }
    view->popup_combined[off] = '\0';

    if (strcmp(prev, view->popup_combined) != 0) {
        clear_popup_sel(view);
    }
}

static bool collect_diagnostics_at(const wsap_editor_view *view,
                                   uint64_t off,
                                   char *out_buf,
                                   size_t out_cap,
                                   uint8_t *out_sev,
                                   uint64_t *out_start,
                                   uint64_t *out_end)
{
    if (out_buf && out_cap > 0u) out_buf[0] = '\0';
    if (out_sev) *out_sev = EDITOR_SEVERITY_HINT;
    if (out_start) *out_start = 0u;
    if (out_end) *out_end = 0u;
    if (!view || !view->diagnostics) return false;

    size_t nd = editor_diagnostics_count(view->diagnostics);
    size_t pos = 0u;
    bool found = false;
    uint8_t worst = EDITOR_SEVERITY_HINT;
    uint64_t span_s = 0u, span_e = 0u;

    for (size_t i = 0u; i < nd; i++) {
        struct editor_diagnostic d;
        if (!editor_diagnostics_get(view->diagnostics, i, &d) || !d.message || !d.message[0]) {
            continue;
        }
        uint64_t ds = d.range.start;
        uint64_t de = ds + (d.range.length > 0u ? d.range.length : 1u);
        if (off < ds || off > de) {
            continue;
        }
        if (!found) {
            found = true;
            worst = (uint8_t)d.severity;
            span_s = ds;
            span_e = de;
        } else {
            if ((uint8_t)d.severity < worst) worst = (uint8_t)d.severity;
            if (ds < span_s) span_s = ds;
            if (de > span_e) span_e = de;
        }
        if (out_buf && out_cap > 0u && pos + 2u < out_cap) {
            if (pos > 0u) out_buf[pos++] = '\n';
            int n = snprintf(out_buf + pos, out_cap - pos, "%s%s%s",
                             (d.source && d.source[0]) ? d.source : "",
                             (d.source && d.source[0]) ? ": " : "",
                             d.message);
            if (n > 0) {
                pos = (pos + (size_t)n < out_cap) ? pos + (size_t)n : out_cap - 1u;
            }
        }
    }
    if (found) {
        if (out_sev) *out_sev = worst;
        if (out_start) *out_start = span_s;
        if (out_end) *out_end = span_e;
    }
    return found;
}

static void notify_caret_line_if_changed(wsap_editor_view *view)
{
    if (!view || !view->on_caret_line_changed || !view->doc) {
        return;
    }
    const struct wsap_cursor *pc = wsap_cursors_primary_const(&view->cursors);
    uint32_t primary_line = 0u;
    if (!editor_text_locate(editor_document_text(view->doc), pc ? pc->head : 0u,
                            &primary_line, NULL)) {
        return;
    }
    if (!view->last_blame_line_valid || primary_line != view->last_blame_line) {
        view->last_blame_line = primary_line;
        view->last_blame_line_valid = true;
        view->on_caret_line_changed(view->cb_ud, view, primary_line);
    }
}

static void format_relative_time(int64_t ts, char *out, size_t cap)
{
    if (!out || cap == 0u) return;
    out[0] = '\0';
    if (ts <= 0) return;
    int64_t diff = (int64_t)time(NULL) - ts;
    if (diff < 0) diff = 0;
    if (diff < 60) {
        snprintf(out, cap, "just now");
    } else if (diff < 3600) {
        long long m = (long long)(diff / 60);
        snprintf(out, cap, m == 1 ? "%lld min ago" : "%lld mins ago", m);
    } else if (diff < 86400) {
        long long h = (long long)(diff / 3600);
        snprintf(out, cap, h == 1 ? "%lld hr ago" : "%lld hrs ago", h);
    } else if (diff < 172800) {
        snprintf(out, cap, "yesterday");
    } else if (diff < 86400 * 14) {
        snprintf(out, cap, "%lld days ago", (long long)(diff / 86400));
    } else if (diff < 86400 * 60) {
        snprintf(out, cap, "%lld weeks ago", (long long)(diff / (86400 * 7)));
    } else if (diff < 86400 * 365) {
        snprintf(out, cap, "%lld months ago", (long long)(diff / (86400 * 30)));
    } else {
        long long y = (long long)(diff / (86400 * 365));
        snprintf(out, cap, y <= 1 ? "1 year ago" : "%lld years ago", y);
    }
}

static void format_blame_summary(const char *src, char *out, size_t cap)
{
    if (!out || cap == 0u) return;
    out[0] = '\0';
    if (!src || !src[0]) return;
    size_t len = 0u;
    while (src[len] && src[len] != '\n' && src[len] != '\r') {
        len++;
    }
    size_t limit = cap - 1u;
    if (limit > 72u) limit = 72u;
    if (len <= limit) {
        memcpy(out, src, len);
        out[len] = '\0';
        return;
    }
    size_t cut = limit > 3u ? limit - 3u : limit;
    while (cut > 0u && ((unsigned char)src[cut] & 0xC0u) == 0x80u) {
        cut--;
    }
    memcpy(out, src, cut);
    if (cut + 3u < cap) {
        memcpy(out + cut, "...", 3u);
        out[cut + 3u] = '\0';
    } else {
        out[cut] = '\0';
    }
}

static size_t format_inline_blame(const struct wsap_blame_line *bl, char *out, size_t cap)
{
    if (!bl || !out || cap == 0u) return 0u;
    char rel[48];
    char sum[80];
    format_relative_time(bl->timestamp, rel, sizeof(rel));
    format_blame_summary(bl->summary, sum, sizeof(sum));
    bool ha = bl->author[0] != '\0';
    bool ht = rel[0] != '\0';
    bool hs = sum[0] != '\0';
    int n = 0;
    if (ha && ht && hs) {
        n = snprintf(out, cap, "%s, %s \xC2\xB7 %s", bl->author, rel, sum);
    } else if (ha && ht) {
        n = snprintf(out, cap, "%s, %s", bl->author, rel);
    } else if (ha && hs) {
        n = snprintf(out, cap, "%s \xC2\xB7 %s", bl->author, sum);
    } else if (ht && hs) {
        n = snprintf(out, cap, "%s \xC2\xB7 %s", rel, sum);
    } else if (ha) {
        n = snprintf(out, cap, "%s", bl->author);
    } else if (ht) {
        n = snprintf(out, cap, "%s", rel);
    } else if (hs) {
        n = snprintf(out, cap, "%s", sum);
    }
    return n > 0 ? ((size_t)n < cap ? (size_t)n : cap - 1u) : 0u;
}

static void open_blame_hover_popup(wsap_editor_view *view, uint32_t line)
{
    if (!view || !view->blame_inline_valid || view->blame_inline_line != line) {
        return;
    }
    const struct wsap_blame_line *bl = wsap_blame_get(&view->blame, line);
    if (!bl) {
        return;
    }
    char rel[48];
    format_relative_time(bl->timestamp, rel, sizeof(rel));
    bool has_hash = has_committed_hash(bl->hash);
    bool has_author = bl->author[0] != '\0';
    bool has_time = rel[0] != '\0';

    size_t pos = 0u;
    view->popup_title[0] = '\0';
    if (has_hash) {
        int n = snprintf(view->popup_title + pos, sizeof(view->popup_title) - pos, "%s", bl->hash);
        if (n > 0) pos += (size_t)n < sizeof(view->popup_title) - pos ? (size_t)n : sizeof(view->popup_title) - pos - 1u;
    }
    if (has_author) {
        int n = snprintf(view->popup_title + pos, sizeof(view->popup_title) - pos,
                         "%s%s", pos > 0u ? " \xC2\xB7 " : "", bl->author);
        if (n > 0) pos += (size_t)n < sizeof(view->popup_title) - pos ? (size_t)n : sizeof(view->popup_title) - pos - 1u;
    }
    if (has_time) {
        (void)snprintf(view->popup_title + pos, sizeof(view->popup_title) - pos,
                       "%s%s", pos > 0u ? " \xC2\xB7 " : "", rel);
    }

    snprintf(view->popup_body, sizeof(view->popup_body), "%s",
             bl->summary[0] ? bl->summary : "No commit message");
    view->popup_diag[0] = '\0';
    view->popup_diag_end = 0u;
    view->popup_diag_severity = EDITOR_SEVERITY_HINT;
    rebuild_popup_combined(view);

    view->hover_pending = false;
    view->popup_visible = true;
    view->popup_is_hover = true;
    view->popup_has_anchor = true;
    view->popup_anchor_line = line;
    view->popup_anchor_off = 0u;
    view->popup_hl_start = 0u;
    view->popup_hl_end = 0u;
    view->blame_popup_active = true;
    view->blame_popup_link_hover = false;
    view->blame_popup_link_rect = (wui_tk_rect2i){ 0 };
    view->blame_popup_hash_rect = (wui_tk_rect2i){ 0 };
    if (has_hash) {
        snprintf(view->blame_popup_hash, sizeof(view->blame_popup_hash), "%s", bl->hash);
    } else {
        view->blame_popup_hash[0] = '\0';
    }
    wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

/* Splits popup markdown text into wrapped slices referencing body directly,
 * dropping code fence marker lines and collapsing extra blank lines. */
static size_t wrap_popup_body(const wsap_editor_view *view,
                              const char *body,
                              float max_w,
                              struct popup_line_slice *out_lines,
                              size_t max_lines,
                              float *out_max_w)
{
    if (out_max_w) *out_max_w = 0.0f;
    if (!body || !body[0] || !out_lines || max_lines == 0u) return 0u;

    size_t count = 0u;
    float max_seen = 0.0f;
    bool prev_blank = true;
    const char *p = body;

    while (*p && count < max_lines) {
        const char *ls = p;
        while (*p && *p != '\n' && *p != '\r') {
            p++;
        }
        size_t llen = (size_t)(p - ls);
        if (*p == '\r') p++;
        if (*p == '\n') p++;

        if (is_fence_marker_line(ls, llen)) {
            continue;
        }
        while (llen > 0u && (ls[llen - 1u] == ' ' || ls[llen - 1u] == '\t')) {
            llen--;
        }
        if (llen == 0u) {
            if (!prev_blank && count < max_lines) {
                out_lines[count].ptr = ls;
                out_lines[count].len = 0u;
                out_lines[count].is_hr = false;
                out_lines[count].is_diag = false;
                count++;
                prev_blank = true;
            }
            continue;
        }
        if (is_hr_marker_line(ls, llen)) {
            if (count > 0u && !out_lines[count - 1u].is_hr) {
                out_lines[count].ptr = ls;
                out_lines[count].len = 0u;
                out_lines[count].is_hr = true;
                out_lines[count].is_diag = false;
                count++;
            }
            prev_blank = true;
            continue;
        }
        prev_blank = false;
        bool line_is_diag = (view->popup_diag_end > 0u &&
                             (size_t)(ls - body) < view->popup_diag_end);

        size_t pos = 0u;
        while (pos < llen && count < max_lines) {
            size_t rem = llen - pos;
            float rem_w = measure_segment_px(view, ls + pos, rem, false, false);
            if (rem_w <= max_w) {
                out_lines[count].ptr = ls + pos;
                out_lines[count].len = rem;
                out_lines[count].is_hr = false;
                out_lines[count].is_diag = line_is_diag;
                count++;
                if (rem_w > max_seen) max_seen = rem_w;
                break;
            }
            size_t scan = pos;
            size_t best_end = pos;
            size_t next_pos = pos;
            float best_w = 0.0f;
            while (scan < llen) {
                size_t ws_end = scan;
                while (ws_end < llen && (ls[ws_end] == ' ' || ls[ws_end] == '\t')) {
                    ws_end++;
                }
                size_t word_end = ws_end;
                while (word_end < llen && ls[word_end] != ' ' && ls[word_end] != '\t') {
                    word_end++;
                }
                if (word_end == scan) break;
                float w = measure_segment_px(view, ls + pos, word_end - pos, false, false);
                if (w <= max_w) {
                    best_end = word_end;
                    best_w = w;
                    next_pos = word_end;
                    while (next_pos < llen && (ls[next_pos] == ' ' || ls[next_pos] == '\t')) {
                        next_pos++;
                    }
                    scan = word_end;
                } else {
                    break;
                }
            }
            if (best_end > pos) {
                out_lines[count].ptr = ls + pos;
                out_lines[count].len = best_end - pos;
                out_lines[count].is_hr = false;
                out_lines[count].is_diag = line_is_diag;
                count++;
                if (best_w > max_seen) max_seen = best_w;
                pos = next_pos;
            } else {
                size_t cp_end = utf8_next_char(ls, llen, pos);
                float w = measure_segment_px(view, ls + pos, cp_end - pos, false, false);
                while (cp_end < llen) {
                    size_t cand = utf8_next_char(ls, llen, cp_end);
                    float cw_px = measure_segment_px(view, ls + pos, cand - pos, false, false);
                    if (cw_px > max_w) break;
                    cp_end = cand;
                    w = cw_px;
                }
                out_lines[count].ptr = ls + pos;
                out_lines[count].len = cp_end - pos;
                out_lines[count].is_hr = false;
                out_lines[count].is_diag = line_is_diag;
                count++;
                if (w > max_seen) max_seen = w;
                pos = cp_end;
            }
        }
    }

    while (count > 0u && out_lines[count - 1u].len == 0u) {
        count--;
    }
    if (out_max_w) *out_max_w = max_seen;
    return count;
}

static wui_tk_rect2i position_popup_rect(const wsap_editor_view *view,
                                         wui_tk_rect2i bounds,
                                         int anchor_x,
                                         int anchor_y,
                                         bool anchor_found,
                                         int pw,
                                         int ph)
{
    int gw = view->gutter_w;
    int lh = view->line_h > 0 ? view->line_h : 20;
    int top_pad = view->pad_y;
    if (!anchor_found) {
        anchor_x = gw + editor_px(view, 24);
        anchor_y = (view->popup_anchor_line < (uint32_t)(view->scroll_y_lines > 0 ? view->scroll_y_lines : 0))
            ? top_pad
            : bounds.height - ph - lh - 2 * top_pad;
    }

    int edge = editor_px(view, 6);
    int gap = top_pad;
    int below_y = anchor_y + lh + gap;
    int above_y = anchor_y - ph - gap;
    bool fits_above = above_y >= top_pad;
    bool fits_below = below_y + ph <= bounds.height - edge;
    int space_above = anchor_y - gap - top_pad;
    int space_below = bounds.height - edge - below_y;
    bool place_above = view->popup_is_hover
        ? (fits_above || (!fits_below && space_above >= space_below))
        : (!fits_below && (fits_above || space_above > space_below));
    int py;
    if (place_above) {
        py = fits_above ? above_y : top_pad;
        if (!fits_above && space_above >= view->popup_pad * 2 + lh && ph > space_above) {
            ph = space_above;
        }
    } else {
        py = below_y;
        if (!fits_below && space_below >= view->popup_pad * 2 + lh && ph > space_below) {
            ph = space_below;
        }
    }
    if (py + ph > bounds.height - top_pad) py = bounds.height - ph - top_pad;
    if (py < top_pad) py = top_pad;

    int px = wui_tk_max_i32(anchor_x, gw + edge);
    px = wui_tk_max_i32(edge, wui_tk_min_i32(px, bounds.width - pw - edge));
    return (wui_tk_rect2i){ px, py, pw, ph };
}

static size_t compute_popup_layout(const wsap_editor_view *view,
                                   wui_tk_rect2i bounds,
                                   int anchor_x,
                                   int anchor_y,
                                   bool anchor_found,
                                   struct popup_line_slice *body_lines,
                                   size_t max_lines,
                                   wui_tk_rect2i *out_pr,
                                   bool *out_has_title,
                                   int *out_title_gap)
{
    int gw = view->gutter_w;
    int lh = view->line_h > 0 ? view->line_h : 20;

    int max_pw = editor_px(view, WSAP_POPUP_MAX_WIDTH);
    int avail_w = bounds.width - gw - 24;
    if (avail_w < 120) avail_w = bounds.width - 16;
    if (max_pw > avail_w) max_pw = avail_w;
    if (max_pw < 120) max_pw = 120;

    int max_content_w = max_pw - view->popup_pad * 2;
    if (max_content_w < 60) max_content_w = 60;

    bool has_title = view->popup_title[0] != '\0';
    size_t title_len = has_title ? strlen(view->popup_title) : 0u;
    float title_w = has_title
        ? measure_segment_px(view, view->popup_title, title_len, true, false)
        : 0.0f;

    float body_max_w = 0.0f;
    size_t body_count = view->popup_combined[0]
        ? wrap_popup_body(view, view->popup_combined, (float)max_content_w,
                          body_lines, max_lines, &body_max_w)
        : 0u;

    if (!has_title && body_count == 0u) {
        return 0u;
    }

    bool has_blame_link = view->blame_popup_active && view->blame_popup_hash[0] != '\0';
    float link_w = has_blame_link
        ? measure_segment_px(view, WSAP_BLAME_LINK_LABEL,
                             sizeof(WSAP_BLAME_LINK_LABEL) - 1u, false, false)
        : 0.0f;
    float content_w = title_w > body_max_w ? title_w : body_max_w;
    if (link_w > content_w) content_w = link_w;
    if (content_w > (float)max_content_w) content_w = (float)max_content_w;
    int pw = (int)(content_w + 0.5f) + view->popup_pad * 2;
    if (pw < 80) pw = 80;
    if (pw > max_pw) pw = max_pw;

    int body_h = 0;
    for (size_t i = 0u; i < body_count; i++) {
        body_h += body_lines[i].is_hr ? view->popup_rule_h : lh;
    }
    int title_gap = (has_title && body_count > 0u) ? editor_px(view, 4) : 0;
    int footer_h = has_blame_link ? (view->popup_rule_h + lh) : 0;
    int ph = view->popup_pad * 2 + (has_title ? lh : 0) + title_gap + body_h + footer_h;

    if (out_pr) *out_pr = position_popup_rect(view, bounds, anchor_x, anchor_y, anchor_found, pw, ph);
    if (out_has_title) *out_has_title = has_title;
    if (out_title_gap) *out_title_gap = title_gap;
    return body_count;
}

static void debug_hover_paint_popup(wui_tk_paint_context *paint,
                                    wsap_editor_view *view,
                                    const wsap_theme *th,
                                    wui_tk_rect2i bounds,
                                    int anchor_x,
                                    int anchor_y,
                                    bool anchor_found,
                                    wui_tk_rect2i anchor_rect)
{
    struct debug_hover_row rows[WSAP_DEBUG_HOVER_MAX_ROWS];
    int row_count = debug_hover_build_rows(view, rows);
    if (row_count <= 0) {
        return;
    }
    int lh = view->line_h > 0 ? view->line_h : 20;
    int max_pw = editor_px(view, WSAP_POPUP_MAX_WIDTH);
    int avail_w = bounds.width - view->gutter_w - 24;
    if (avail_w < 120) avail_w = bounds.width - 16;
    if (max_pw > avail_w) max_pw = avail_w;
    if (max_pw < 120) max_pw = 120;

    const char *expr = view->debug_hover_expr[0] ? view->debug_hover_expr : "expr";
    size_t expr_len = strlen(expr);
    float root_w = editor_px(view, 16) + measure_segment_px(view, expr, expr_len, true, false) +
                   measure_segment_px(view, " = ", 3u, false, false) +
                   measure_segment_px(view, rows[0].text, rows[0].len, false, false);
    float content_w = root_w;
    for (int i = 1; i < row_count; i++) {
        float rw = editor_px(view, 20) + measure_segment_px(view, rows[i].text, rows[i].len, false, false);
        if (rw > content_w) content_w = rw;
    }
    int pw = (int)(content_w + 0.5f) + view->popup_pad * 2 + 6;
    if (pw < 120) pw = 120;
    if (pw > max_pw) pw = max_pw;
    int ph = view->popup_pad * 2 + row_count * lh;

    wui_tk_rect2i pr = position_popup_rect(view, bounds, anchor_x, anchor_y, anchor_found, pw, ph);
    int px = pr.x, py = pr.y;
    pw = pr.width;
    ph = pr.height;
    view->popup_rect = pr;
    view->popup_anchor_rect = anchor_rect;
    view->popup_rect_valid = true;

    int sel = view->debug_hover_selected;
    if (sel < 0) sel = 0;
    if (sel >= row_count) sel = row_count - 1;
    view->debug_hover_selected = sel;

    wui_tk_paint_shadow(paint, pr, 6, 12, wui_tk_rgba(0, 0, 0, 120));
    wui_tk_paint_rounded_rect(paint, pr, 6, th->elevated);
    wui_tk_scene_add_rounded_rect_stroke_px(paint->scene, pr, 6, 1, th->border);
    wui_tk_paint_push_clip(paint, (wui_tk_rect2i){ px + 1, py + 1, pw - 2, ph - 2 });

    int cur_y = py + view->popup_pad;
    for (int i = 0; i < row_count && cur_y + lh <= py + ph - view->popup_pad + 1; i++) {
        if (i == sel) {
            wui_tk_rect2i row_r = { px + 4, cur_y, pw - 8, lh };
            wui_tk_paint_rounded_rect(paint, row_r, 4, wui_tk_color_scale_alpha(th->accent, 0.16f));
            wui_tk_paint_rect(paint, (wui_tk_rect2i){ px + 4, cur_y + 2, 2, lh - 4 }, th->accent);
        }
        int rx = px + view->popup_pad;
        if (i == 0) {
            if (view->debug_hover_expandable) {
                const char *chev = view->debug_hover_expanded ? "v" : ">";
                draw_line_text(paint, view, rx, cur_y, lh, chev, 1u, th->fg_muted, false, false);
            }
            rx += editor_px(view, 14);
            draw_line_text(paint, view, rx, cur_y, lh, expr, expr_len, th->accent, false, true);
            rx += (int)(measure_segment_px(view, expr, expr_len, true, false) + 0.5f);
            draw_line_text(paint, view, rx, cur_y, lh, " = ", 3u, th->fg_muted, false, false);
            rx += (int)(measure_segment_px(view, " = ", 3u, false, false) + 0.5f);
            draw_line_text(paint, view, rx, cur_y, lh, rows[0].text, rows[0].len, th->fg, false, false);
        } else {
            rx += editor_px(view, 18);
            const char *eq = memchr(rows[i].text, '=', rows[i].len);
            const char *colon = eq ? eq : memchr(rows[i].text, ':', rows[i].len);
            if (colon && colon > rows[i].text) {
                size_t klen = (size_t)(colon - rows[i].text) + 1u;
                draw_line_text(paint, view, rx, cur_y, lh, rows[i].text, klen, th->fg_muted, false, false);
                rx += (int)(measure_segment_px(view, rows[i].text, klen, false, false) + 0.5f);
                if (klen < rows[i].len) {
                    draw_line_text(paint, view, rx, cur_y, lh,
                                   rows[i].text + klen, rows[i].len - klen, th->fg, false, false);
                }
            } else {
                draw_line_text(paint, view, rx, cur_y, lh, rows[i].text, rows[i].len, th->fg, false, false);
            }
        }
        cur_y += lh;
    }
    wui_tk_paint_pop_clip(paint);
}

static size_t popup_hit_offset(const wsap_editor_view *view, wui_tk_vec2i local_pos)
{
    if (!view || !view->popup_rect_valid || !view->popup_combined[0]) {
        return 0u;
    }
    int lh = view->line_h > 0 ? view->line_h : 20;
    wui_tk_rect2i pr = view->popup_rect;
    int max_content_w = pr.width - view->popup_pad * 2;
    if (max_content_w < 60) max_content_w = 60;

    struct popup_line_slice lines[WSAP_POPUP_MAX_LINES];
    size_t count = wrap_popup_body(view, view->popup_combined, (float)max_content_w,
                                   lines, WSAP_POPUP_MAX_LINES, NULL);
    if (count == 0u) return 0u;

    int start_y = pr.y + view->popup_pad;
    if (view->popup_title[0]) {
        start_y += lh + editor_px(view, 4);
    }
    int cur_y = start_y;
    size_t pick = count - 1u;
    for (size_t i = 0u; i < count; i++) {
        int row_h = lines[i].is_hr ? view->popup_rule_h : lh;
        if (local_pos.y < cur_y + row_h) {
            pick = i;
            break;
        }
        cur_y += row_h;
    }
    if (lines[pick].is_hr) {
        if (pick + 1u < count) pick++;
        else if (pick > 0u) pick--;
    }
    size_t base = (size_t)(lines[pick].ptr - view->popup_combined);
    if (lines[pick].len == 0u || lines[pick].is_hr) {
        return base;
    }
    float rel_x = (float)(local_pos.x - (pr.x + view->popup_pad));
    uint64_t col = byte_col_from_x_px_h(view, lines[pick].ptr, lines[pick].len,
                                        rel_x, view->tab_size, NULL, 0u);
    return base + (size_t)col;
}

static bool point_in_popup_or_bridge(const wsap_editor_view *view, wui_tk_vec2i local_pos)
{
    if (!view->popup_visible || !view->popup_is_hover || !view->popup_rect_valid) {
        return false;
    }
    wui_tk_rect2i pr = view->popup_rect;
    if (wui_tk_rect2i_contains(pr, local_pos)) {
        return true;
    }
    wui_tk_rect2i ar = view->popup_anchor_rect;
    if (ar.width <= 0 || ar.height <= 0) {
        return false;
    }
    int bx0 = ar.x - 4;
    int bx1 = ar.x + ar.width + 4;
    int py0 = pr.y;
    int py1 = pr.y + pr.height;
    int ay0 = ar.y;
    int ay1 = ar.y + ar.height;
    if (local_pos.x < bx0 || local_pos.x > bx1) {
        return false;
    }
    /* Bridge covers only the gap between anchor rect and popup card. */
    if (py1 <= ay0 && local_pos.y >= py1 - 2 && local_pos.y <= ay0 + 2) {
        return true;
    }
    if (py0 >= ay1 && local_pos.y >= ay1 - 2 && local_pos.y <= py0 + 2) {
        return true;
    }
    return false;
}

#define WSAP_POPUP_LIST_MAX_VIS 10u
#define WSAP_POPUP_LIST_MIN_W 240
#define WSAP_POPUP_LIST_MAX_W 460
#define WSAP_DRAG_AUTOSCROLL_MS 45u
#define WSAP_BRACKET_SCAN_WINDOW 65536u

static unsigned char ascii_lower(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') ? (unsigned char)(c + ('a' - 'A')) : c;
}

static bool is_ident_ascii(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '_';
}

static bool str_starts_with_ci(const char *hay, const char *prefix, size_t plen)
{
    for (size_t i = 0u; i < plen; i++) {
        if (!hay[i] || ascii_lower((unsigned char)hay[i]) != ascii_lower((unsigned char)prefix[i])) {
            return false;
        }
    }
    return true;
}

static bool str_contains_ci(const char *hay, const char *needle, size_t nlen)
{
    if (nlen == 0u) return true;
    size_t hlen = strlen(hay);
    if (nlen > hlen) return false;
    for (size_t i = 0u; i + nlen <= hlen; i++) {
        if (str_starts_with_ci(hay + i, needle, nlen)) {
            return true;
        }
    }
    return false;
}

static void build_editor_language(const wsap_editor_view *view,
                                  struct editor_language *out,
                                  char indent_buf[17])
{
    memset(out, 0, sizeof(*out));
    enum wsap_lang lang = view->syntax ? wsap_syntax_lang(view->syntax) : WSAP_LANG_PLAIN;
    uint32_t tab_sz = view->tab_size > 0u ? view->tab_size : 4u;
    if (view->soft_tabs) {
        size_t n = tab_sz <= 16u ? tab_sz : 16u;
        memset(indent_buf, ' ', n);
        indent_buf[n] = '\0';
    } else {
        indent_buf[0] = '\t';
        indent_buf[1] = '\0';
    }
    out->name = wsap_lang_name(lang);
    out->comments.line = wsap_lang_comment_line(lang);
    (void)wsap_lang_comment_block(lang, &out->comments.block_start, &out->comments.block_end);
    /* Omit single quotes in prose and Rust (where ' starts lifetime annotations). */
    switch (lang) {
    case WSAP_LANG_PLAIN:
    case WSAP_LANG_MARKDOWN:
    case WSAP_LANG_JSON:
    case WSAP_LANG_RUST:
        out->quotes = "\"";
        break;
    case WSAP_LANG_JS:
    case WSAP_LANG_TS:
    case WSAP_LANG_SHELL:
    case WSAP_LANG_GO:
        out->quotes = "\"'`";
        break;
    default:
        out->quotes = "\"'";
        break;
    }
    out->indent = indent_buf;
}

static bool is_pairable_bracket(char c)
{
    return c == '(' || c == ')' || c == '[' || c == ']' || c == '{' || c == '}';
}

static bool is_matching_empty_pair(const struct editor_language *lang, char left, char right)
{
    if ((left == '(' && right == ')') ||
        (left == '[' && right == ']') ||
        (left == '{' && right == '}')) {
        return true;
    }
    return left == right && lang && lang->quotes && left != '\0' && strchr(lang->quotes, left) != NULL;
}

static bool doc_detect_crlf(const struct editor_text *txt, uint64_t total_len)
{
    if (!txt || total_len < 2u) return false;
    char sample[512];
    uint64_t take = total_len < sizeof(sample) ? total_len : sizeof(sample);
    editor_text_copy(txt, 0u, take, sample);
    for (uint64_t i = 0u; i < take; i++) {
        if (sample[i] == '\n') {
            return i > 0u && sample[i - 1u] == '\r';
        }
    }
    return false;
}

static bool find_matching_bracket_pair(const wsap_editor_view *view,
                                       uint64_t caret_off,
                                       uint64_t *out_a,
                                       uint64_t *out_b)
{
    if (!view || !view->doc) return false;
    const struct editor_text *txt = editor_document_text(view->doc);
    uint64_t total_len = editor_text_length(txt);
    if (total_len < 2u) return false;

    uint64_t probe = UINT64_MAX;
    char ch = '\0';
    if (caret_off < total_len) {
        editor_text_copy(txt, caret_off, 1u, &ch);
        if (is_pairable_bracket(ch)) probe = caret_off;
    }
    if (probe == UINT64_MAX && caret_off > 0u) {
        editor_text_copy(txt, caret_off - 1u, 1u, &ch);
        if (is_pairable_bracket(ch)) probe = caret_off - 1u;
    }
    if (probe == UINT64_MAX) return false;

    uint64_t half = WSAP_BRACKET_SCAN_WINDOW / 2u;
    uint64_t win_start = probe > half ? probe - half : 0u;
    uint64_t win_end = total_len - win_start > WSAP_BRACKET_SCAN_WINDOW
        ? win_start + WSAP_BRACKET_SCAN_WINDOW
        : total_len;
    size_t win_len = (size_t)(win_end - win_start);
    char *buf = malloc(win_len + 1u);
    if (!buf) return false;
    editor_text_copy(txt, win_start, win_len, buf);
    buf[win_len] = '\0';

    char indent_buf[17];
    struct editor_language lang;
    build_editor_language(view, &lang, indent_buf);

    size_t match_rel = 0u;
    bool found = editor_bracket_match(buf, win_len, &lang, (size_t)(probe - win_start), &match_rel);
    free(buf);
    if (!found) return false;

    uint64_t other = win_start + (uint64_t)match_rel;
    if (other == probe) return false;
    if (out_a) *out_a = probe;
    if (out_b) *out_b = other;
    return true;
}

static bool apply_auto_close_char(wsap_editor_view *view, char typed)
{
    if (!view || !view->doc || view->cursors.count == 0u) return false;
    bool is_quote = false;
    char indent_buf[17];
    struct editor_language lang;
    build_editor_language(view, &lang, indent_buf);
    if (lang.quotes && strchr(lang.quotes, typed) != NULL) {
        is_quote = true;
    }
    bool is_open_b = (typed == '(' || typed == '[' || typed == '{');
    bool is_close_b = (typed == ')' || typed == ']' || typed == '}');
    /* Skip '<' and '>' so comparison operators never auto-insert a matching delimiter. */
    if (!is_quote && !is_open_b && !is_close_b) {
        return false;
    }
    for (size_t i = 0u; i < view->cursors.count; i++) {
        if (wsap_cursor_start(view->cursors.items[i]) != wsap_cursor_end(view->cursors.items[i])) {
            return false;
        }
    }

    const struct editor_text *txt = editor_document_text(view->doc);
    uint64_t total_len = editor_text_length(txt);
    char pair[2] = { typed, '\0' };

    enum editor_auto_close_action first_act = EDITOR_AUTO_CLOSE_NONE;
    char close_ch = '\0';
    for (size_t i = 0u; i < view->cursors.count; i++) {
        uint64_t pos = view->cursors.items[i].head;
        char ctx[2] = { 0, 0 };
        size_t ctx_len = 0u;
        size_t ctx_off = 0u;
        if (pos > 0u) {
            editor_text_copy(txt, pos - 1u, 1u, &ctx[ctx_len++]);
            ctx_off = 1u;
        }
        if (pos < total_len) {
            editor_text_copy(txt, pos, 1u, &ctx[ctx_len++]);
        }
        struct editor_auto_close_result res = editor_auto_close(ctx, ctx_len, &lang, ctx_off, typed);
        if (res.action == EDITOR_AUTO_CLOSE_PAIR) {
            if (is_quote && pos > 0u && is_ident_ascii((unsigned char)ctx[0])) {
                return false;
            }
            if (is_open_b && ctx_off < ctx_len && is_ident_ascii((unsigned char)ctx[ctx_off])) {
                return false;
            }
        }
        if (i == 0u) {
            first_act = res.action;
            close_ch = res.close;
        } else if (res.action != first_act || res.close != close_ch) {
            return false;
        }
    }

    if (first_act == EDITOR_AUTO_CLOSE_SKIP) {
        for (size_t i = 0u; i < view->cursors.count; i++) {
            uint64_t next = view->cursors.items[i].head + 1u;
            view->cursors.items[i].anchor = next;
            view->cursors.items[i].head = next;
            view->cursors.items[i].has_preferred_col = false;
        }
        wsap_cursors_normalize(&view->cursors, view->doc);
        return true;
    }
    if (first_act == EDITOR_AUTO_CLOSE_PAIR) {
        pair[1] = close_ch;
        editor_document_break_undo(view->doc);
        for (size_t i = view->cursors.count; i > 0u; i--) {
            size_t idx = i - 1u;
            uint64_t pos = view->cursors.items[idx].head;
            if (!editor_document_replace(view->doc, pos, 0u, pair, 2u)) {
                break;
            }
            view->cursors.items[idx].anchor = pos + 1u;
            view->cursors.items[idx].head = pos + 1u;
            view->cursors.items[idx].has_preferred_col = false;
            for (size_t j = idx + 1u; j < view->cursors.count; j++) {
                view->cursors.items[j].anchor += 2u;
                view->cursors.items[j].head += 2u;
            }
        }
        wsap_cursors_normalize(&view->cursors, view->doc);
        return true;
    }
    return false;
}

static bool apply_backspace_pair(wsap_editor_view *view)
{
    if (!view || !view->doc || view->cursors.count == 0u) return false;
    const struct editor_text *txt = editor_document_text(view->doc);
    uint64_t total_len = editor_text_length(txt);
    char indent_buf[17];
    struct editor_language lang;
    build_editor_language(view, &lang, indent_buf);

    for (size_t i = 0u; i < view->cursors.count; i++) {
        uint64_t s = wsap_cursor_start(view->cursors.items[i]);
        uint64_t e = wsap_cursor_end(view->cursors.items[i]);
        if (s != e || s == 0u || s >= total_len) return false;
        char around[2];
        editor_text_copy(txt, s - 1u, 2u, around);
        if (!is_matching_empty_pair(&lang, around[0], around[1])) {
            return false;
        }
    }

    editor_document_break_undo(view->doc);
    for (size_t i = view->cursors.count; i > 0u; i--) {
        size_t idx = i - 1u;
        uint64_t pos = view->cursors.items[idx].head;
        if (!editor_document_delete(view->doc, pos - 1u, 2u)) {
            break;
        }
        view->cursors.items[idx].anchor = pos - 1u;
        view->cursors.items[idx].head = pos - 1u;
        view->cursors.items[idx].has_preferred_col = false;
        for (size_t j = idx + 1u; j < view->cursors.count; j++) {
            view->cursors.items[j].anchor -= 2u;
            view->cursors.items[j].head -= 2u;
        }
    }
    wsap_cursors_normalize(&view->cursors, view->doc);
    return true;
}

static bool apply_smart_enter(wsap_editor_view *view)
{
    if (!view || !view->doc || view->cursors.count == 0u) return false;
    const struct editor_text *txt = editor_document_text(view->doc);
    bool crlf = doc_detect_crlf(txt, editor_text_length(txt));
    const char *eol = crlf ? "\r\n" : "\n";
    size_t eol_len = crlf ? 2u : 1u;
    char indent_buf[17];
    struct editor_language lang;
    build_editor_language(view, &lang, indent_buf);

    editor_document_break_undo(view->doc);
    for (size_t i = view->cursors.count; i > 0u; i--) {
        size_t idx = i - 1u;
        uint64_t s = wsap_cursor_start(view->cursors.items[idx]);
        uint64_t e = wsap_cursor_end(view->cursors.items[idx]);
        uint32_t line_idx = 0u;
        uint64_t col = 0u;
        struct editor_line li = { 0 };
        size_t smart_len = 0u;
        size_t base_len = 0u;
        char smart_buf[128];
        char base_buf[128];
        bool split_pair = false;

        if (editor_text_locate(txt, s, &line_idx, &col) &&
            editor_text_line(txt, line_idx, &li)) {
            char *lbytes = read_line_copy(txt, line_idx, &li);
            if (lbytes) {
                size_t prefix = (size_t)(col <= li.length ? col : li.length);
                while (base_len < prefix && base_len < sizeof(base_buf) &&
                       (lbytes[base_len] == ' ' || lbytes[base_len] == '\t')) {
                    base_buf[base_len] = lbytes[base_len];
                    base_len++;
                }
                size_t last = prefix;
                while (last > 0u && (lbytes[last - 1u] == ' ' || lbytes[last - 1u] == '\t')) {
                    last--;
                }
                char prev = last > 0u ? lbytes[last - 1u] : '\0';
                smart_len = editor_smart_indent(lbytes, prefix, &lang, prefix,
                                                smart_buf, sizeof(smart_buf));
                /* editor_smart_indent() dedents after ')', ']', and '>'; preserve base indent
                 * unless closing a block brace. */
                if ((prev == ')' || prev == ']' || prev == '>') && smart_len < base_len) {
                    memcpy(smart_buf, base_buf, base_len);
                    smart_len = base_len;
                }
                if (s == e && col < li.length) {
                    char next_ch = lbytes[col];
                    if ((prev == '{' && next_ch == '}') ||
                        (prev == '[' && next_ch == ']') ||
                        (prev == '(' && next_ch == ')')) {
                        split_pair = true;
                    }
                }
                free(lbytes);
            }
        }

        size_t ins_len = eol_len + smart_len + (split_pair ? eol_len + base_len : 0u);
        char *ins = malloc(ins_len + 1u);
        if (!ins) {
            break;
        }
        size_t off = 0u;
        memcpy(ins + off, eol, eol_len);
        off += eol_len;
        if (smart_len > 0u) {
            memcpy(ins + off, smart_buf, smart_len);
            off += smart_len;
        }
        size_t caret_adv = off;
        if (split_pair) {
            memcpy(ins + off, eol, eol_len);
            off += eol_len;
            if (base_len > 0u) {
                memcpy(ins + off, base_buf, base_len);
                off += base_len;
            }
        }
        ins[off] = '\0';

        uint64_t rem = e - s;
        if (!editor_document_replace(view->doc, s, rem, ins, off)) {
            free(ins);
            break;
        }
        free(ins);
        int64_t delta = (int64_t)off - (int64_t)rem;
        view->cursors.items[idx].anchor = s + caret_adv;
        view->cursors.items[idx].head = s + caret_adv;
        view->cursors.items[idx].has_preferred_col = false;
        for (size_t j = idx + 1u; j < view->cursors.count; j++) {
            view->cursors.items[j].anchor = (uint64_t)((int64_t)view->cursors.items[j].anchor + delta);
            view->cursors.items[j].head = (uint64_t)((int64_t)view->cursors.items[j].head + delta);
        }
        txt = editor_document_text(view->doc);
    }
    wsap_cursors_normalize(&view->cursors, view->doc);
    return true;
}

static bool is_offset_in_comment_or_string(const wsap_editor_view *view,
                                           uint64_t off,
                                           bool skip_strings)
{
    if (!view || !view->doc || !view->syntax) return false;
    const struct editor_text *txt = editor_document_text(view->doc);
    uint32_t line = 0u;
    uint64_t col = 0u;
    if (!editor_text_locate(txt, off, &line, &col)) return false;
    struct editor_line li;
    char *bytes = read_line_copy(txt, line, &li);
    if (!bytes) return false;
    struct wsap_tok toks[256];
    size_t ntoks = wsap_syntax_tokens_for_line(view->syntax, line, (uint32_t)li.start,
                                               (uint32_t)li.length, bytes, toks,
                                               sizeof(toks) / sizeof(toks[0]));
    free(bytes);
    uint64_t check = col > 0u ? col - 1u : 0u;
    for (size_t i = 0u; i < ntoks; i++) {
        uint64_t s = toks[i].start;
        uint64_t e = s + toks[i].len;
        if (check >= s && check < e) {
            if (toks[i].kind == WSAP_TOK_COMMENT) return true;
            if (skip_strings && toks[i].kind == WSAP_TOK_STRING) return true;
            return false;
        }
    }
    return false;
}

static void popup_clear_interactive(wsap_editor_view *view)
{
    free(view->popup_items);
    free(view->popup_filtered);
    view->popup_items = NULL;
    view->popup_filtered = NULL;
    view->popup_item_count = 0u;
    view->popup_filtered_count = 0u;
    view->popup_selected = 0u;
    view->popup_scroll = 0u;
    view->popup_hover_idx = 0u;
    view->popup_hover_valid = false;
    view->popup_filter_anchor = 0u;
    view->popup_filter_anchor_valid = false;
    view->popup_mode = WSAP_POPUP_TEXT;
    view->popup_on_accept = NULL;
    view->popup_accept_ud = NULL;
}

static void popup_ensure_selected_visible(wsap_editor_view *view)
{
    size_t vis = WSAP_POPUP_LIST_MAX_VIS;
    if (view->popup_selected < view->popup_scroll) {
        view->popup_scroll = view->popup_selected;
    } else if (view->popup_selected >= view->popup_scroll + vis) {
        view->popup_scroll = view->popup_selected - vis + 1u;
    }
    if (view->popup_filtered_count <= vis) {
        view->popup_scroll = 0u;
    } else if (view->popup_scroll + vis > view->popup_filtered_count) {
        view->popup_scroll = view->popup_filtered_count - vis;
    }
}

static void popup_refilter_items(wsap_editor_view *view, bool keep_all_on_empty)
{
    if (!view || view->popup_mode == WSAP_POPUP_TEXT || view->popup_item_count == 0u ||
        !view->popup_filtered) {
        return;
    }
    if (view->popup_mode != WSAP_POPUP_COMPLETIONS || !view->popup_filter_anchor_valid || !view->doc) {
        for (size_t i = 0u; i < view->popup_item_count; i++) {
            view->popup_filtered[i] = i;
        }
        view->popup_filtered_count = view->popup_item_count;
        if (view->popup_selected >= view->popup_filtered_count) view->popup_selected = 0u;
        popup_ensure_selected_visible(view);
        return;
    }

    const struct wsap_cursor *pc = wsap_cursors_primary_const(&view->cursors);
    if (!pc || pc->head < view->popup_filter_anchor) {
        wsap_editor_view_popup_dismiss(view);
        return;
    }
    uint64_t plen_u = pc->head - view->popup_filter_anchor;
    if (plen_u > 127u) {
        wsap_editor_view_popup_dismiss(view);
        return;
    }
    char prefix[128];
    size_t plen = (size_t)plen_u;
    if (plen > 0u) {
        editor_text_copy(editor_document_text(view->doc), view->popup_filter_anchor, plen, prefix);
        for (size_t i = 0u; i < plen; i++) {
            if (!is_ident_ascii((unsigned char)prefix[i])) {
                wsap_editor_view_popup_dismiss(view);
                return;
            }
        }
    }
    prefix[plen] = '\0';

    size_t out = 0u;
    if (plen == 0u) {
        for (size_t i = 0u; i < view->popup_item_count; i++) {
            view->popup_filtered[out++] = i;
        }
    } else {
        for (size_t i = 0u; i < view->popup_item_count; i++) {
            const char *key = view->popup_items[i].filter_text[0]
                ? view->popup_items[i].filter_text : view->popup_items[i].label;
            if (str_starts_with_ci(key, prefix, plen)) {
                view->popup_filtered[out++] = i;
            }
        }
        for (size_t i = 0u; i < view->popup_item_count; i++) {
            const char *key = view->popup_items[i].filter_text[0]
                ? view->popup_items[i].filter_text : view->popup_items[i].label;
            if (!str_starts_with_ci(key, prefix, plen) && str_contains_ci(key, prefix, plen)) {
                view->popup_filtered[out++] = i;
            }
        }
    }

    if (out == 0u) {
        if (keep_all_on_empty) {
            for (size_t i = 0u; i < view->popup_item_count; i++) {
                view->popup_filtered[out++] = i;
            }
        } else {
            wsap_editor_view_popup_dismiss(view);
            return;
        }
    }
    view->popup_filtered_count = out;
    if (view->popup_selected >= out) view->popup_selected = 0u;
    view->popup_hover_valid = false;
    popup_ensure_selected_visible(view);
}

static size_t compute_interactive_popup_rect(const wsap_editor_view *view,
                                             wui_tk_rect2i bounds,
                                             int anchor_x,
                                             int anchor_y,
                                             wui_tk_rect2i *out_pr,
                                             int *out_row_h,
                                             size_t *out_vis_count)
{
    int lh = view->line_h > 0 ? view->line_h : 20;
    int pad = editor_px(view, 4);
    int row_h = lh + pad;
    size_t count = view->popup_filtered_count;
    size_t vis = count < WSAP_POPUP_LIST_MAX_VIS ? count : WSAP_POPUP_LIST_MAX_VIS;
    if (vis == 0u) return 0u;

    int max_pw = editor_px(view, WSAP_POPUP_LIST_MAX_W);
    max_pw = wui_tk_min_i32(max_pw, bounds.width - editor_px(view, 16));
    if (max_pw < editor_px(view, 160)) max_pw = bounds.width - 2 * pad;
    max_pw = wui_tk_max_i32(max_pw, editor_px(view, 80));

    float max_row_w = (float)editor_px(view, WSAP_POPUP_LIST_MIN_W);
    size_t end = view->popup_scroll + vis;
    if (end > count) end = count;
    for (size_t i = view->popup_scroll; i < end; i++) {
        const struct wsap_popup_item *it = &view->popup_items[view->popup_filtered[i]];
        float lw = measure_segment_px(view, it->label, strlen(it->label), true, false);
        float dw = it->detail[0]
            ? measure_segment_px(view, it->detail, strlen(it->detail), false, false) + editor_px(view, 20)
            : 0.0f;
        float tw = lw + dw + editor_px(view, 44);
        if (tw > max_row_w) max_row_w = tw;
    }
    int pw = (int)(max_row_w + 0.5f);
    if (pw > max_pw) pw = max_pw;

    int ph = (int)vis * row_h + 2 * pad;
    int gap = pad;
    int below_y = anchor_y + lh + gap;
    int above_y = anchor_y - ph - gap;
    int py = (below_y + ph <= bounds.height - pad || above_y < pad) ? below_y : above_y;
    if (py + ph > bounds.height - pad) py = bounds.height - ph - pad;
    if (py < pad) py = pad;
    int px = anchor_x - editor_px(view, 20);
    if (px + pw > bounds.width - editor_px(view, 6)) px = bounds.width - pw - editor_px(view, 6);
    if (px < view->gutter_w + pad) px = view->gutter_w + pad;
    if (px < pad) px = pad;

    if (out_pr) *out_pr = (wui_tk_rect2i){ px, py, pw, ph };
    if (out_row_h) *out_row_h = row_h;
    if (out_vis_count) *out_vis_count = vis;
    return vis;
}

static bool interactive_popup_row_at(const wsap_editor_view *view,
                                     wui_tk_vec2i lpos,
                                     size_t *out_idx)
{
    if (!wsap_editor_view_popup_is_interactive(view) || !view->popup_rect_valid) {
        return false;
    }
    if (!wui_tk_rect2i_contains(view->popup_rect, lpos)) {
        return false;
    }
    int lh = view->line_h > 0 ? view->line_h : 20;
    int row_h = lh + editor_px(view, 4);
    int ry = lpos.y - (view->popup_rect.y + editor_px(view, 4));
    if (ry < 0) return false;
    size_t row = (size_t)(ry / row_h);
    if (row >= WSAP_POPUP_LIST_MAX_VIS) return false;
    size_t idx = view->popup_scroll + row;
    if (idx >= view->popup_filtered_count) return false;
    if (out_idx) *out_idx = idx;
    return true;
}

static void popup_kind_badge(enum wsap_popup_mode mode, int32_t kind,
                             const wsap_theme *th, const char **out_ch,
                             wui_tk_color *out_col)
{
    if (mode == WSAP_POPUP_CODE_ACTIONS) {
        *out_ch = "*";
        *out_col = th->warning;
        return;
    }
    switch (kind) {
    case 2: /* Method */
    case 3: /* Function */
    case 4: /* Constructor */
        *out_ch = "f";
        *out_col = th->tok[WSAP_TOK_FUNCTION];
        break;
    case 5: /* Field */
    case 6: /* Variable */
    case 10: /* Property */
        *out_ch = "v";
        *out_col = th->tok[WSAP_TOK_VARIABLE];
        break;
    case 7: /* Class */
    case 8: /* Interface */
    case 22: /* Struct */
    case 13: /* Enum */
        *out_ch = "t";
        *out_col = th->tok[WSAP_TOK_TYPE];
        break;
    case 9: /* Module */
        *out_ch = "m";
        *out_col = th->tok[WSAP_TOK_PREPROC];
        break;
    case 14: /* Keyword */
        *out_ch = "k";
        *out_col = th->tok[WSAP_TOK_KEYWORD];
        break;
    case 21: /* Constant */
    case 20: /* EnumMember */
        *out_ch = "c";
        *out_col = th->tok[WSAP_TOK_CONSTANT];
        break;
    default:
        *out_ch = "\xC2\xB7";
        *out_col = th->fg_muted;
        break;
    }
}

static void paint_interactive_popup(wui_tk_paint_context *paint,
                                    wsap_editor_view *view,
                                    const wsap_theme *th,
                                    wui_tk_rect2i bounds,
                                    int anchor_x,
                                    int anchor_y)
{
    wui_tk_rect2i pr = { 0 };
    int row_h = 0;
    size_t vis = 0u;
    if (compute_interactive_popup_rect(view, bounds, anchor_x, anchor_y,
                                       &pr, &row_h, &vis) == 0u) {
        return;
    }
    view->popup_rect = pr;
    view->popup_anchor_rect = (wui_tk_rect2i){ anchor_x, anchor_y, view->cell_w, view->line_h };
    view->popup_rect_valid = true;

    wui_tk_paint_shadow(paint, pr, 6, 12, wui_tk_rgba(0, 0, 0, 120));
    wui_tk_paint_rounded_rect(paint, pr, 6, th->elevated);
    wui_tk_scene_add_rounded_rect_stroke_px(paint->scene, pr, 6, 1, th->border);

    wui_tk_paint_push_clip(paint, (wui_tk_rect2i){ pr.x + 1, pr.y + 1, pr.width - 2, pr.height - 2 });
    int lh = view->line_h > 0 ? view->line_h : 20;
    int bar_pad = (view->popup_filtered_count > vis) ? editor_px(view, 8) : 0;

    for (size_t ri = 0u; ri < vis; ri++) {
        size_t idx = view->popup_scroll + ri;
        if (idx >= view->popup_filtered_count) break;
        const struct wsap_popup_item *it = &view->popup_items[view->popup_filtered[idx]];
        int ry = pr.y + editor_px(view, 4) + (int)ri * row_h;
        bool is_sel = (idx == view->popup_selected);
        bool is_hov = (view->popup_hover_valid && idx == view->popup_hover_idx);
        if (is_sel) {
            wui_tk_paint_rect(paint, (wui_tk_rect2i){ pr.x + 1, ry, pr.width - 2, row_h }, th->active);
            wui_tk_paint_rect(paint, (wui_tk_rect2i){ pr.x + 1, ry, 2, row_h }, th->accent);
        } else if (is_hov) {
            wui_tk_paint_rect(paint, (wui_tk_rect2i){ pr.x + 1, ry, pr.width - 2, row_h }, th->hover);
        }

        const char *badge = "*";
        wui_tk_color bcol = th->accent;
        popup_kind_badge(view->popup_mode, it->kind, th, &badge, &bcol);
        int text_y = ry + (row_h - lh) / 2;
        draw_line_text(paint, view, pr.x + editor_px(view, 10), text_y, lh, badge, strlen(badge), bcol, false, true);

        int lx = pr.x + editor_px(view, 26);
        int avail_w = pr.x + pr.width - editor_px(view, 10) - bar_pad - lx;
        int dw = 0;
        size_t dlen = strlen(it->detail);
        if (dlen > 0u && avail_w > 120) {
            dw = (int)(measure_segment_px(view, it->detail, dlen, false, false) + 0.5f);
            int max_dw = avail_w / 2;
            if (dw > max_dw) dw = max_dw;
            int dx = pr.x + pr.width - editor_px(view, 10) - bar_pad - dw;
            wui_tk_paint_push_clip(paint, (wui_tk_rect2i){ dx, ry, dw, row_h });
            draw_line_text(paint, view, dx, text_y, lh, it->detail, dlen, th->fg_muted, false, false);
            wui_tk_paint_pop_clip(paint);
        }
        int label_w = avail_w - (dw > 0 ? dw + editor_px(view, 12) : 0);
        if (label_w > 8) {
            wui_tk_paint_push_clip(paint, (wui_tk_rect2i){ lx, ry, label_w, row_h });
            draw_line_text(paint, view, lx, text_y, lh, it->label, strlen(it->label),
                           th->fg, false, is_sel);
            wui_tk_paint_pop_clip(paint);
        }
    }

    if (view->popup_filtered_count > vis) {
        int track_h = pr.height - 2 * editor_px(view, 4);
        int thumb_h = (int)((int64_t)track_h * (int64_t)vis / (int64_t)view->popup_filtered_count);
        if (thumb_h < 18) thumb_h = 18;
        if (thumb_h > track_h) thumb_h = track_h;
        size_t max_scroll = view->popup_filtered_count - vis;
        int travel = track_h - thumb_h;
        float fraction = max_scroll > 0u ? (float)view->popup_scroll / (float)max_scroll : 0.0f;
        int ty = pr.y + editor_px(view, 4) + (int)(fraction * (float)travel + 0.5f);
        wui_tk_paint_rounded_rect(paint, (wui_tk_rect2i){ pr.x + pr.width - 6, ty, 3, thumb_h },
                                  2, wui_tk_color_scale_alpha(th->fg_muted, 0.45f));
    }
    wui_tk_paint_pop_clip(paint);
}

static void maybe_trigger_completion(wsap_editor_view *view, char ch, uint64_t inserted_end_off)
{
    if (!view || !view->on_completion_trigger || !view->doc) return;
    const struct editor_text *txt = editor_document_text(view->doc);
    bool is_dot = (ch == '.');
    bool is_scope = false;
    bool is_arrow = false;
    bool is_ident = is_ident_ascii((unsigned char)ch);

    if (ch == ':' && inserted_end_off >= 2u) {
        char prev2[2];
        editor_text_copy(txt, inserted_end_off - 2u, 2u, prev2);
        is_scope = (prev2[0] == ':' && prev2[1] == ':');
    } else if (ch == '>' && inserted_end_off >= 2u) {
        char prev2[2];
        editor_text_copy(txt, inserted_end_off - 2u, 2u, prev2);
        is_arrow = (prev2[0] == '-' && prev2[1] == '>');
    }
    if (!is_dot && !is_scope && !is_arrow && !is_ident) {
        if (view->popup_mode == WSAP_POPUP_COMPLETIONS && view->popup_visible) {
            wsap_editor_view_popup_dismiss(view);
        }
        return;
    }

    if (is_offset_in_comment_or_string(view, inserted_end_off, is_ident)) {
        return;
    }
    if (is_dot || is_scope || is_arrow) {
        wsap_editor_view_popup_dismiss(view);
    }
    view->on_completion_trigger(view->completion_trigger_ud, ch, false);
}

static void update_drag_selection(wsap_editor_view *view, uint64_t off)
{
    struct wsap_cursor *pc = wsap_cursors_primary(&view->cursors);
    if (!pc) return;
    if (view->drag_mode == 1u) {
        uint64_t ws = off, we = off;
        (void)word_bounds_at(view, off, &ws, &we);
        if (ws < view->drag_anchor_start) {
            pc->anchor = view->drag_anchor_end;
            pc->head = ws;
        } else if (we > view->drag_anchor_end) {
            pc->anchor = view->drag_anchor_start;
            pc->head = we;
        } else {
            pc->anchor = view->drag_anchor_start;
            pc->head = view->drag_anchor_end;
        }
    } else if (view->drag_mode == 2u) {
        uint32_t dline = 0u;
        struct editor_line li;
        if (editor_text_locate(editor_document_text(view->doc), off, &dline, NULL) &&
            editor_text_line(editor_document_text(view->doc), dline, &li)) {
            if (li.start < view->drag_anchor_start) {
                pc->anchor = view->drag_anchor_end;
                pc->head = li.start;
            } else if (li.end > view->drag_anchor_end) {
                pc->anchor = view->drag_anchor_start;
                pc->head = li.end;
            } else {
                pc->anchor = view->drag_anchor_start;
                pc->head = view->drag_anchor_end;
            }
        } else {
            pc->head = off;
        }
    } else {
        pc->head = off;
    }
    pc->has_preferred_col = false;
    wsap_cursors_normalize(&view->cursors, view->doc);
}

static size_t slice_tokens_for_span(const struct wsap_tok *src, size_t nsrc,
                                    uint64_t span_s, uint64_t span_e,
                                    struct wsap_tok *dst, size_t max_dst)
{
    size_t out = 0u;
    for (size_t i = 0u; i < nsrc && out < max_dst; i++) {
        uint64_t ts = src[i].start;
        uint64_t te = ts + src[i].len;
        if (te <= span_s || ts >= span_e) {
            continue;
        }
        uint64_t cs = ts > span_s ? ts - span_s : 0u;
        uint64_t ce = te < span_e ? te - span_s : span_e - span_s;
        if (ce > cs) {
            dst[out].start = (uint32_t)cs;
            dst[out].len = (uint32_t)(ce - cs);
            dst[out].kind = src[i].kind;
            out++;
        }
    }
    return out;
}

static bool line_has_diagnostic(const wsap_editor_view *view,
                                uint64_t li_start, uint64_t li_end)
{
    if (!view->diagnostics) {
        return false;
    }
    size_t nd = editor_diagnostics_count(view->diagnostics);
    for (size_t i = 0u; i < nd; i++) {
        struct editor_diagnostic d;
        if (!editor_diagnostics_get(view->diagnostics, i, &d)) {
            continue;
        }
        uint64_t ds = d.range.start;
        uint64_t de = ds + (d.range.length > 0u ? d.range.length : 1u);
        if (de > li_start && ds < li_end) {
            return true;
        }
    }
    return false;
}

static void draw_lightbulb_icon(wui_tk_paint_context *paint, const wsap_editor_view *view,
                                const wsap_theme *th)
{
    wui_tk_rect2i rect = view->lightbulb_rect;
    int cx = rect.x + rect.width / 2;
    int cy = rect.y + rect.height / 2 - editor_px(view, 1);
    bool hover = view->lightbulb_hover;
    if (hover) {
        wui_tk_paint_rounded_rect(paint, rect, editor_px(view, 3),
                                  wui_tk_color_scale_alpha(th->warning, 0.18f));
    }
    wui_tk_color col = hover ? th->warning : wui_tk_color_scale_alpha(th->warning, 0.88f);
    int unit = editor_px(view, 1);
    wui_tk_scene_add_circle_px(paint->scene, (wui_tk_vec2i){ cx, cy - unit },
                               editor_px(view, 4), col, col.a);
    wui_tk_paint_rect(paint, (wui_tk_rect2i){ cx - editor_px(view, 2), cy + editor_px(view, 3),
                                             editor_px(view, 5), unit }, col);
    wui_tk_paint_rect(paint, (wui_tk_rect2i){ cx - unit, cy + editor_px(view, 5),
                                             editor_px(view, 3), unit },
                      wui_tk_color_scale_alpha(th->fg_muted, hover ? 0.9f : 0.7f));
}

static bool find_caret_highlight_word(const wsap_editor_view *view,
                                      const struct wsap_cursor *pc,
                                      char out_word[128],
                                      size_t *out_len,
                                      uint64_t *out_self_s,
                                      uint64_t *out_self_e)
{
    if (!view || !view->doc || !pc || pc->anchor != pc->head) {
        return false;
    }
    uint64_t ws = 0u, we = 0u;
    if (!word_bounds_at(view, pc->head, &ws, &we)) {
        if (pc->head == 0u || !word_bounds_at(view, pc->head - 1u, &ws, &we)) {
            return false;
        }
    }
    uint64_t len = we - ws;
    if (len == 0u || len >= 128u) {
        return false;
    }
    editor_text_copy(editor_document_text(view->doc), ws, len, out_word);
    out_word[len] = '\0';
    if (out_len) *out_len = (size_t)len;
    if (out_self_s) *out_self_s = ws;
    if (out_self_e) *out_self_e = we;
    return true;
}

static bool token_skips_doc_highlight(const struct wsap_tok *toks, size_t ntoks, size_t byte_col)
{
    for (size_t i = 0u; i < ntoks; i++) {
        if (byte_col >= toks[i].start && byte_col < (size_t)(toks[i].start + toks[i].len)) {
            return toks[i].kind == WSAP_TOK_COMMENT || toks[i].kind == WSAP_TOK_STRING;
        }
    }
    return false;
}

static void draw_inlay_hint_pill(wui_tk_paint_context *paint,
                                 const wsap_editor_view *view,
                                 const wsap_theme *th,
                                 float cur_x,
                                 int py,
                                 int lh,
                                 int clip_left,
                                 int clip_right,
                                 const struct span_inlay_hint *sh)
{
    int px = (int)(cur_x + sh->gap_before + 0.5f);
    int pw = (int)(sh->pill_w + 0.5f);
    if (pw <= 0 || px >= clip_right || px + pw <= clip_left) {
        return;
    }
    wui_tk_paint_rounded_rect(paint, (wui_tk_rect2i){ px, py + 2, pw, lh - 4 },
                              3, wui_tk_color_scale_alpha(th->fg_muted, 0.13f));
    int pad = editor_px(view, WSAP_INLAY_PAD_X);
    draw_measured_line_text(paint, view, px + pad, py, lh, sh->label, sh->label_len,
                            sh->pill_w - 2 * pad, wui_tk_color_scale_alpha(th->fg_muted, 0.90f),
                            true, false);
}

static void draw_doc_highlights_for_span(wui_tk_paint_context *paint,
                                         const wsap_editor_view *view,
                                         const wsap_theme *th,
                                         const char *rbytes, uint64_t rlen,
                                         const struct wsap_tok *rtoks, size_t nrtoks,
                                         uint64_t r_start,
                                         const char *word, size_t wlen,
                                         uint64_t self_s, uint64_t self_e,
                                         int text_x0, int py, int lh, uint32_t tab_sz,
                                         const struct span_inlay_hint *sh, size_t nsh)
{
    if (!word || wlen == 0u || rlen < (uint64_t)wlen) {
        return;
    }
    size_t i = 0u;
    size_t limit = (size_t)rlen - wlen;
    while (i <= limit) {
        if (rbytes[i] != word[0] || memcmp(rbytes + i, word, wlen) != 0) {
            i++;
            continue;
        }
        bool left_ok = (i == 0u) || !is_ident_byte((unsigned char)rbytes[i - 1u]);
        bool right_ok = (i + wlen >= (size_t)rlen) || !is_ident_byte((unsigned char)rbytes[i + wlen]);
        if (left_ok && right_ok && !token_skips_doc_highlight(rtoks, nrtoks, i)) {
            uint64_t abs_s = r_start + (uint64_t)i;
            uint64_t abs_e = abs_s + (uint64_t)wlen;
            bool is_self = (abs_s == self_s && abs_e == self_e);
            int hx = text_x0 - view->scroll_x_px +
                     line_byte_to_x_px_h(view, rbytes, rlen, rtoks, nrtoks,
                                         (uint64_t)i, tab_sz, sh, nsh, true);
            int ex = text_x0 - view->scroll_x_px +
                     line_byte_to_x_px_h(view, rbytes, rlen, rtoks, nrtoks,
                                         (uint64_t)(i + wlen), tab_sz, sh, nsh, false);
            wui_tk_paint_rounded_rect(
                paint,
                (wui_tk_rect2i){ hx - 1, py + 1, (ex - hx > 2 ? ex - hx : 2) + 2, lh - 2 },
                2, wui_tk_color_scale_alpha(th->accent, is_self ? 0.19f : 0.11f));
            i += wlen;
        } else {
            i++;
        }
    }
}

static void draw_lsp_doc_highlights_for_span(wui_tk_paint_context *paint,
                                             const wsap_editor_view *view,
                                             const wsap_theme *th,
                                             const char *rbytes, uint64_t rlen,
                                             const struct wsap_tok *rtoks, size_t nrtoks,
                                             uint64_t r_start,
                                             int text_x0, int py, int lh, uint32_t tab_sz,
                                             const struct span_inlay_hint *sh, size_t nsh)
{
    uint64_t r_end = r_start + rlen;
    for (size_t i = 0u; i < view->doc_highlight_count; i++) {
        const struct wsap_doc_highlight *h = &view->doc_highlights[i];
        if (h->end <= r_start || h->start >= r_end) {
            continue;
        }
        uint64_t cs = h->start > r_start ? h->start - r_start : 0u;
        uint64_t ce = h->end < r_end ? h->end - r_start : rlen;
        if (ce <= cs) {
            continue;
        }
        int hx = text_x0 - view->scroll_x_px +
                 line_byte_to_x_px_h(view, rbytes, rlen, rtoks, nrtoks,
                                     cs, tab_sz, sh, nsh, true);
        int ex = text_x0 - view->scroll_x_px +
                 line_byte_to_x_px_h(view, rbytes, rlen, rtoks, nrtoks,
                                     ce, tab_sz, sh, nsh, false);
        float alpha = h->kind == 3 ? 0.24f : (h->kind == 2 ? 0.17f : 0.14f);
        wui_tk_paint_rounded_rect(
            paint,
            (wui_tk_rect2i){ hx - 1, py + 1, (ex - hx > 2 ? ex - hx : 2) + 2, lh - 2 },
            2, wui_tk_color_scale_alpha(th->accent, alpha));
    }
}

static int find_active_param_index(const wsap_editor_view *view, uint64_t caret_off)
{
    if (!view || !view->doc || caret_off == 0u) {
        return -1;
    }
    const struct editor_text *txt = editor_document_text(view->doc);
    uint64_t win_len = caret_off < 2048u ? caret_off : 2048u;
    uint64_t win_start = caret_off - win_len;
    char buf[2048];
    editor_text_copy(txt, win_start, win_len, buf);

    int paren_depth = 0;
    int bracket_depth = 0;
    int brace_depth = 0;
    int commas = 0;
    for (size_t i = (size_t)win_len; i > 0u; i--) {
        char c = buf[i - 1u];
        if (c == ';') {
            return -1;
        }
        if (c == ')') paren_depth++;
        else if (c == ']') bracket_depth++;
        else if (c == '}') brace_depth++;
        else if (c == '(') {
            if (paren_depth == 0 && bracket_depth == 0 && brace_depth == 0) {
                return commas;
            }
            if (paren_depth > 0) paren_depth--;
        } else if (c == '[' && bracket_depth > 0) bracket_depth--;
        else if (c == '{' && brace_depth > 0) brace_depth--;
        else if (c == ',' && paren_depth == 0 && bracket_depth == 0 && brace_depth == 0) {
            commas++;
        }
    }
    return -1;
}

static bool find_signature_param_span(const char *sig, size_t sig_len, int param_idx,
                                      size_t *out_s, size_t *out_e)
{
    if (!sig || sig_len == 0u || param_idx < 0) {
        return false;
    }
    size_t open = 0u;
    while (open < sig_len && sig[open] != '(') {
        open++;
    }
    if (open >= sig_len) {
        return false;
    }
    int cur = 0;
    int p_depth = 0, b_depth = 0, a_depth = 0, c_depth = 0;
    size_t p_start = open + 1u;
    for (size_t i = open + 1u; i < sig_len; i++) {
        char ch = sig[i];
        if (ch == '(') p_depth++;
        else if (ch == ')') {
            if (p_depth == 0 && b_depth == 0 && a_depth == 0 && c_depth == 0) {
                if (cur == param_idx) {
                    size_t s = p_start, e = i;
                    while (s < e && (sig[s] == ' ' || sig[s] == '\t')) s++;
                    while (e > s && (sig[e - 1u] == ' ' || sig[e - 1u] == '\t')) e--;
                    if (e > s) {
                        *out_s = s;
                        *out_e = e;
                        return true;
                    }
                }
                return false;
            }
            if (p_depth > 0) p_depth--;
        } else if (ch == '[') b_depth++;
        else if (ch == ']' && b_depth > 0) b_depth--;
        else if (ch == '<') a_depth++;
        else if (ch == '>' && a_depth > 0) a_depth--;
        else if (ch == '{') c_depth++;
        else if (ch == '}' && c_depth > 0) c_depth--;
        else if (ch == ',' && p_depth == 0 && b_depth == 0 && a_depth == 0 && c_depth == 0) {
            if (cur == param_idx) {
                size_t s = p_start, e = i;
                while (s < e && (sig[s] == ' ' || sig[s] == '\t')) s++;
                while (e > s && (sig[e - 1u] == ' ' || sig[e - 1u] == '\t')) e--;
                if (e > s) {
                    *out_s = s;
                    *out_e = e;
                    return true;
                }
                return false;
            }
            cur++;
            p_start = i + 1u;
        }
    }
    return false;
}

static bool is_sticky_scope_kind(uint8_t kind)
{
    return kind == WSAP_SYM_FUNCTION || kind == WSAP_SYM_METHOD ||
           kind == WSAP_SYM_STRUCT || kind == WSAP_SYM_ENUM ||
           kind == WSAP_SYM_CLASS || kind == WSAP_SYM_INTERFACE ||
           kind == WSAP_SYM_MODULE || kind == WSAP_SYM_HEADING ||
           kind == WSAP_SYM_SECTION;
}

static void compute_sticky_scroll(wsap_editor_view *view,
                                  uint32_t total_lines,
                                  int bounds_h,
                                  int lh)
{
    view->sticky_count = 0u;
    view->sticky_height_px = 0;
    if (!view->syntax || bounds_h < lh * 8 ||
        (view->scroll_y_lines <= 0 && view->scroll_y_subrow <= 0)) {
        view->sticky_hover_idx = -1;
        return;
    }
    uint32_t top_line = (uint32_t)(view->scroll_y_lines > 0 ? view->scroll_y_lines : 0);
    if (top_line >= total_lines) {
        view->sticky_hover_idx = -1;
        return;
    }
    struct wsap_symbol syms[512];
    size_t nsyms = wsap_syntax_symbols(view->syntax, syms, sizeof(syms) / sizeof(syms[0]));
    if (nsyms > sizeof(syms) / sizeof(syms[0])) {
        nsyms = sizeof(syms) / sizeof(syms[0]);
    }
    uint32_t chosen[3];
    size_t nchosen = 0u;
    for (size_t i = 0u; i < nsyms; i++) {
        if (!is_sticky_scope_kind(syms[i].kind)) {
            continue;
        }
        uint32_t sl = syms[i].start_line;
        uint32_t el = syms[i].end_line;
        if (sl >= top_line || el < top_line || el <= sl) {
            continue;
        }
        if (view->folds && editor_folds_hidden(view->folds, sl)) {
            continue;
        }
        bool dup = false;
        for (size_t j = 0u; j < nchosen; j++) {
            if (chosen[j] == sl) {
                dup = true;
                break;
            }
        }
        if (dup) {
            continue;
        }
        /* Insert sorted by start_line and retain the 3 outermost enclosing scopes. */
        if (nchosen < 3u) {
            size_t pos = nchosen;
            while (pos > 0u && chosen[pos - 1u] > sl) {
                chosen[pos] = chosen[pos - 1u];
                pos--;
            }
            chosen[pos] = sl;
            nchosen++;
        } else if (sl < chosen[2]) {
            size_t pos = 2u;
            while (pos > 0u && chosen[pos - 1u] > sl) {
                chosen[pos] = chosen[pos - 1u];
                pos--;
            }
            chosen[pos] = sl;
        }
    }
    for (size_t i = 0u; i < nchosen; i++) {
        view->sticky_lines[i] = chosen[i];
    }
    view->sticky_count = nchosen;
    view->sticky_height_px = nchosen > 0u ? (int)nchosen * lh + 1 : 0;
    if (view->sticky_hover_idx >= (int)nchosen) {
        view->sticky_hover_idx = -1;
    }
}

static void paint_sticky_scroll(wui_tk_paint_context *paint,
                                const wsap_editor_view *view,
                                const wsap_theme *th,
                                const struct editor_text *txt,
                                wui_tk_rect2i bounds,
                                int gw,
                                int text_x0,
                                int lh,
                                uint32_t tab_sz)
{
    if (view->sticky_count == 0u || view->sticky_height_px <= 0) {
        return;
    }
    int avail_w = bounds.width - view->minimap_rect.width -
                  (view->vbar_visible ? view->scrollbar_lane : 0);
    if (avail_w <= gw + 16) {
        return;
    }
    int hdr_h = view->sticky_height_px;
    wui_tk_paint_rect(paint, (wui_tk_rect2i){ 0, 0, avail_w, hdr_h - 1 }, th->bg);
    wui_tk_paint_rect(paint, (wui_tk_rect2i){ 0, hdr_h - 1, avail_w, 1 },
                      wui_tk_color_scale_alpha(th->border, 0.85f));
    wui_tk_paint_rect(paint, (wui_tk_rect2i){ gw, 0, 1, hdr_h - 1 },
                      wui_tk_color_scale_alpha(th->border, 0.45f));

    struct wsap_tok toks[256];
    float space_w = space_advance_px(view);
    int scroll_x = view->soft_wrap ? 0 : view->scroll_x_px;

    for (size_t si = 0u; si < view->sticky_count; si++) {
        uint32_t sline = view->sticky_lines[si];
        int py = (int)si * lh;
        if ((int)si == view->sticky_hover_idx) {
            wui_tk_paint_rect(paint, (wui_tk_rect2i){ 0, py, avail_w, lh }, th->hover);
        }
        if (view->line_numbers != 0u) {
            char num[16];
            int nn = snprintf(num, sizeof(num), "%u", sline + 1u);
            if (nn > 0) {
                struct gutter_layout sgl = compute_gutter_layout(view);
                float num_w = measure_segment_px(view, num, (size_t)nn, false, false);
                int nx = sgl.num_right_x - (int)(num_w + 0.5f);
                if (nx < sgl.num_left_x) nx = sgl.num_left_x;
                draw_measured_line_text(paint, view, nx, py, lh, num, (size_t)nn, num_w,
                                        th->gutter_fg, false, false);
            }
        }
        struct editor_line li;
        char *bytes = read_line_copy(txt, sline, &li);
        if (!bytes) {
            continue;
        }
        size_t ntoks = view->syntax
            ? wsap_syntax_tokens_for_line(view->syntax, sline, (uint32_t)li.start,
                                          (uint32_t)li.length, bytes, toks,
                                          sizeof(toks) / sizeof(toks[0]))
            : 0u;
        wui_tk_paint_push_clip(paint, (wui_tk_rect2i){ gw + 1, py, avail_w - gw - 1, lh });
        float cur_x = (float)(text_x0 - scroll_x);
        size_t pos_b = 0u;
        size_t ti = 0u;
        uint32_t vcol = 0u;
        while (pos_b < li.length) {
            while (ti < ntoks && toks[ti].start + toks[ti].len <= pos_b) ti++;
            uint8_t tkind = WSAP_TOK_DEFAULT;
            size_t run_end = (size_t)li.length;
            if (ti < ntoks) {
                if (pos_b < toks[ti].start) {
                    run_end = toks[ti].start;
                } else {
                    tkind = toks[ti].kind < 20u ? toks[ti].kind : 0u;
                    run_end = toks[ti].start + toks[ti].len;
                    if (run_end > (size_t)li.length) run_end = (size_t)li.length;
                }
            }
            size_t seg_start = pos_b;
            while (seg_start < run_end) {
                if (bytes[seg_start] == '\t') {
                    uint32_t adv = tab_sz - (vcol % tab_sz);
                    vcol += adv;
                    cur_x += (float)adv * space_w;
                    seg_start++;
                    continue;
                }
                size_t seg_end = seg_start;
                while (seg_end < run_end && bytes[seg_end] != '\t') seg_end++;
                bool italic = (tkind == WSAP_TOK_COMMENT || tkind == WSAP_TOK_EMPHASIS);
                bool bold = (tkind == WSAP_TOK_HEADING);
                cur_x += draw_line_segment(paint, view, cur_x, py, lh, gw, avail_w,
                                           bytes + seg_start, seg_end - seg_start,
                                           th->tok[tkind], italic, bold);
                vcol += byte_col_to_visual_col(bytes + seg_start, seg_end - seg_start,
                                               seg_end - seg_start, tab_sz);
                seg_start = seg_end;
            }
            pos_b = run_end;
        }
        wui_tk_paint_pop_clip(paint);
        free(bytes);
    }
}

static void ensure_vim_state(wsap_editor_view *view)
{
    if (!view || view->vim) {
        return;
    }
    view->vim = calloc(1u, sizeof(*view->vim));
    if (view->vim) {
        wsap_vim_init(view->vim);
    }
}

static void vim_sync_search_matches(wsap_editor_view *view, const char *pattern, uint64_t caret_off)
{
    if (!view || !view->doc) {
        return;
    }
    if (!pattern || !pattern[0]) {
        wsap_editor_view_set_matches(view, NULL, 0u, 0u);
        return;
    }
    size_t len = 0u;
    char *all = editor_text_dup(editor_document_text(view->doc), &len);
    if (!all) {
        return;
    }
    wsap_search_options opts = { 0 };
    wsap_search_match *matches = NULL;
    size_t count = 0u;
    if (wsap_search_buffer(all, len, pattern, &opts, &matches, &count, NULL, 0u)) {
        size_t active = 0u;
        for (size_t i = 0u; i < count; i++) {
            if (matches[i].start == caret_off) {
                active = i;
                break;
            }
            if (matches[i].start > caret_off) {
                active = i;
                break;
            }
        }
        wsap_editor_view_set_matches(view, matches, count, active);
        free(matches);
    }
    free(all);
}

static bool dispatch_vim_key(wsap_editor_view *view, uint32_t cp,
                             enum wsap_vim_special_key special, bool ctrl, bool alt)
{
    if (!view || !view->vim || !view->vim->enabled || !view->doc || view->read_only) {
        return false;
    }
    struct wsap_cursor *pc = wsap_cursors_primary(&view->cursors);
    if (!pc) {
        return false;
    }
    uint64_t rev_before = editor_document_revision(view->doc);
    struct wsap_cursor sel = *pc;
    struct wsap_vim_result res = wsap_vim_handle_key(view->vim, view->doc, &sel,
                                                     cp, special, ctrl, alt);
    if (!res.consumed) {
        return false;
    }
    uint64_t doc_len = editor_text_length(editor_document_text(view->doc));
    if (sel.anchor > doc_len) sel.anchor = doc_len;
    if (sel.head > doc_len) sel.head = doc_len;
    view->cursors.items[0] = sel;
    if (view->cursors.count > 1u) {
        view->cursors.count = 1u;
    }
    if (editor_document_revision(view->doc) != rev_before) {
        view->hover_pending = false;
        view->hover_has_sent = false;
        wsap_editor_view_dismiss_hover(view);
        if (view->on_change) {
            view->on_change(view->cb_ud, view);
        }
    }
    switch (res.action) {
    case WSAP_VIM_ACT_WRITE:
    case WSAP_VIM_ACT_QUIT:
    case WSAP_VIM_ACT_WRITE_QUIT:
    case WSAP_VIM_ACT_FORCE_QUIT:
    case WSAP_VIM_ACT_GOTO_LINE:
        if (view->on_vim_cmd) {
            view->on_vim_cmd(view->vim_cmd_ud, (int)res.action, res.arg, res.text);
            if (wui_tk_widget_is_destroyed(&view->widget)) return true;
        }
        break;
    case WSAP_VIM_ACT_SEARCH:
        vim_sync_search_matches(view, res.text, sel.head);
        break;
    case WSAP_VIM_ACT_UNDO:
    case WSAP_VIM_ACT_REDO:
    case WSAP_VIM_ACT_NONE:
    default:
        break;
    }
    wsap_editor_view_scroll_to_caret(view);
    notify_caret_line_if_changed(view);
    wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    return true;
}

static void draw_vim_command_bar(wui_tk_paint_context *paint,
                                 const wsap_editor_view *view,
                                 const wsap_theme *th,
                                 wui_tk_rect2i bounds,
                                 int content_right,
                                 int lh)
{
    if (!view->vim || !view->vim->enabled || view->vim->mode != WSAP_VIM_COMMAND) {
        return;
    }
    int bar_h = lh + 4;
    int bar_y = bounds.height - (view->hbar_visible ? view->scrollbar_lane : 0) - bar_h;
    if (bar_y < 0 || content_right <= 12) {
        return;
    }
    wui_tk_paint_rect(paint, (wui_tk_rect2i){ 0, bar_y, content_right, bar_h }, th->elevated);
    wui_tk_paint_rect(paint, (wui_tk_rect2i){ 0, bar_y, content_right, 1 },
                      wui_tk_color_scale_alpha(th->border, 0.75f));
    const char *label = wsap_vim_status_label(view->vim);
    if (label && label[0]) {
        draw_line_text(paint, view, 10, bar_y + 2, lh, label, strlen(label), th->fg, false, false);
    }
}

static void editor_paint(const wui_tk_widget *widget, wui_tk_paint_context *paint)
{
    wsap_editor_view *view = WUI_TK_CONTAINER_OF((wui_tk_widget *)widget,
                                                 wsap_editor_view, widget);
    const wsap_theme *th = view->theme ? view->theme : wsap_theme_at(0);
    wui_tk_rect2i bounds = wui_tk_paint_bounds(paint);
    wui_tk_paint_rect(paint, bounds, th->bg);

    if (!view->doc || bounds.width <= 0 || bounds.height <= 0) {
        return;
    }

    wsap_editor_view_reparse(view, false);
    const struct editor_text *txt = editor_document_text(view->doc);
    uint32_t total_lines = editor_text_line_count(txt);
    int cw = view->cell_w > 0 ? view->cell_w : 8;
    int lh = view->line_h > 0 ? view->line_h : 20;
    struct gutter_layout gl = compute_gutter_layout(view);
    view->gutter_w = gl.gutter_w;
    int gw = gl.gutter_w;
    int text_x0 = gl.text_x0;
    int top_pad = view->pad_y;

    uint32_t primary_line = 0u;
    uint64_t primary_col = 0u;
    const struct wsap_cursor *pc = wsap_cursors_primary_const(&view->cursors);
    editor_text_locate(txt, pc ? pc->head : 0u, &primary_line, &primary_col);

    /* Subtle gutter surface without heavy nested borders. */
    wui_tk_paint_rect(paint, (wui_tk_rect2i){ 0, 0, gw, bounds.height }, th->bg);
    wui_tk_paint_rect(paint, (wui_tk_rect2i){ gw, 0, 1, bounds.height },
                      wui_tk_color_scale_alpha(th->border, 0.45f));

    wui_tk_paint_push_clip(paint, bounds);

    uint32_t tab_sz = view->tab_size > 0u ? view->tab_size : 4u;
    uint64_t doc_rev = editor_document_revision(view->doc);
    bool max_w_cache_valid = (view->cached_max_line_rev == doc_rev &&
                              view->cached_max_line_tab_sz == tab_sz);
    if (!max_w_cache_valid) {
        view->cached_max_line_w = 0;
        view->cached_max_line_rev = doc_rev;
        view->cached_max_line_tab_sz = tab_sz;
        view->cached_wrap_rows_valid = false;
    } else if (!view->soft_wrap) {
        /* Clamp horizontal scroll before painting lines so widening the viewport snaps back immediately. */
        view->scroll_y_subrow = 0;
        update_scrollbar_layout(view, bounds, total_lines);
        if (view->scroll_x_px > view->cached_scroll_x_max) {
            view->scroll_x_px = view->cached_scroll_x_max;
        }
    }
    if (view->soft_wrap) {
        view->scroll_x_px = 0;
    }
    if (view->scroll_x_px < 0) {
        view->scroll_x_px = 0;
    }

    int mm_w = minimap_width_px(view, bounds.width, bounds.height);
    int content_right = bounds.width - mm_w;
    wui_tk_rect2i content_bounds = { bounds.x, bounds.y, content_right, bounds.height };
    int wrap_w = view->soft_wrap ? editor_wrap_width_px(view, bounds.width) : 0;
    uint64_t bmatch_a = 0u, bmatch_b = 0u;
    bool has_bmatch = pc && find_matching_bracket_pair(view, pc->head, &bmatch_a, &bmatch_b);
    char hl_word[128];
    size_t hl_word_len = 0u;
    uint64_t hl_self_s = 0u, hl_self_e = 0u;
    bool has_hl_word = find_caret_highlight_word(view, pc, hl_word, &hl_word_len,
                                                 &hl_self_s, &hl_self_e);
    bool has_lsp_highlights = pc && pc->anchor == pc->head &&
                              view->doc_highlights && view->doc_highlight_count > 0u &&
                              view->doc_highlights_rev == doc_rev;
    view->lightbulb_visible = false;
    view->lightbulb_rect = (wui_tk_rect2i){ 0 };

    int vis_max_line_w = 0;
    /* Use lower alpha for unselected leading markers and muted foreground inside selections so
     * indentation remains clear without adding visual noise to code or disappearing over selection. */
    wui_tk_color guide_col = wui_tk_color_scale_alpha(th->border, 0.55f);
    wui_tk_color ws_unsel_col = wui_tk_color_scale_alpha(th->whitespace, 0.72f);
    wui_tk_color ws_sel_col = wui_tk_color_scale_alpha(th->fg_muted, 0.65f);
    int max_vis_rows = (bounds.height - top_pad) / lh + 2;
    uint32_t line = (uint32_t)(view->scroll_y_lines > 0 ? view->scroll_y_lines : 0);
    size_t sub_start = (view->soft_wrap && view->scroll_y_subrow > 0)
        ? (size_t)view->scroll_y_subrow : 0u;
    int vis_row = 0;

    bool has_prev_nonblank = false;
    uint32_t prev_nonblank_vcol = 0u;
    bool has_next_nonblank = false;
    uint32_t next_nonblank_line = 0u;
    uint32_t next_nonblank_vcol = 0u;

    uint32_t anchor_line = view->popup_has_anchor ? view->popup_anchor_line : primary_line;
    uint64_t anchor_off = view->popup_has_anchor ? view->popup_anchor_off : (pc ? pc->head : 0u);
    bool anchor_found = false;
    int anchor_x = text_x0;
    int anchor_y = top_pad;
    wui_tk_rect2i anchor_rect = { 0 };
    view->blame_inline_valid = false;
    view->blame_inline_rect = (wui_tk_rect2i){ 0 };

    struct wsap_tok toks[256];
    struct wsap_tok rtoks[256];
    struct wsap_inlay_hint raw_hints[WSAP_MAX_LINE_HINTS];
    struct span_inlay_hint span_hints[WSAP_MAX_LINE_HINTS];
    struct wrap_span stack_spans[16];
    struct wsap_syntax_fold syn_folds[512];
    size_t n_syn_folds = view->syntax
        ? wsap_syntax_folds(view->syntax, syn_folds, sizeof(syn_folds) / sizeof(syn_folds[0]))
        : 0u;
    if (n_syn_folds > sizeof(syn_folds) / sizeof(syn_folds[0])) {
        n_syn_folds = sizeof(syn_folds) / sizeof(syn_folds[0]);
    }

    while (line < total_lines && vis_row < max_vis_rows) {
        if (view->folds && editor_folds_hidden(view->folds, line)) {
            has_prev_nonblank = false;
            line++;
            sub_start = 0u;
            continue;
        }
        struct editor_line li;
        char stack_line[512];
        bool bytes_heap = false;
        char *bytes = read_line_into(txt, line, &li, stack_line, sizeof(stack_line), &bytes_heap);
        if (!bytes) {
            break;
        }
        size_t ntoks = view->syntax
            ? wsap_syntax_tokens_for_line(view->syntax, line, (uint32_t)li.start,
                                          (uint32_t)li.length, bytes, toks,
                                          sizeof(toks) / sizeof(toks[0]))
            : 0u;
        float space_w = space_advance_px(view);
        float text_x0_f = (float)(text_x0 - view->scroll_x_px);
        uint64_t lead_bytes = 0u;
        bool all_ws = false;
        uint32_t lead_vcol = advance_leading_ws(bytes, li.length, tab_sz, 0u,
                                                &lead_bytes, &all_ws);
        uint32_t guide_vcol = lead_vcol;
        if (all_ws) {
            uint32_t inferred = blank_line_indent_vcol(
                txt, line, total_lines, tab_sz,
                has_prev_nonblank, prev_nonblank_vcol,
                &has_next_nonblank, &next_nonblank_line, &next_nonblank_vcol);
            if (inferred > guide_vcol) {
                guide_vcol = inferred;
            }
        } else {
            has_prev_nonblank = true;
            prev_nonblank_vcol = lead_vcol;
        }

        struct wrap_span *spans = stack_spans;
        size_t nspans = compute_line_wrap_spans_alloc(
            view, line, bytes, li.length, wrap_w, tab_sz, stack_spans, 16u, &spans);
        if (sub_start >= nspans) {
            sub_start = nspans > 0u ? nspans - 1u : 0u;
        }

        for (size_t si = sub_start; si < nspans && vis_row < max_vis_rows; si++) {
            bool is_first_wrap = (si == 0u);
            bool is_last_wrap = (si + 1u == nspans);
            uint64_t span_s = spans[si].byte_start;
            uint64_t span_e = spans[si].byte_end;
            const char *rbytes = bytes + span_s;
            uint64_t rlen = span_e - span_s;
            uint64_t r_start = li.start + span_s;
            uint64_t r_end = li.start + span_e;
            uint64_t r_lead = is_first_wrap ? (lead_bytes < rlen ? lead_bytes : rlen) : 0u;
            const struct wsap_tok *use_toks = toks;
            size_t use_ntoks = ntoks;
            if (view->soft_wrap && nspans > 1u) {
                use_ntoks = slice_tokens_for_span(toks, ntoks, span_s, span_e,
                                                  rtoks, sizeof(rtoks) / sizeof(rtoks[0]));
                use_toks = rtoks;
            }
            size_t nsh = collect_span_inlay_hints(view, line, span_s, span_e, is_last_wrap,
                                                  raw_hints, span_hints);
            float col0_hint_adv = (nsh > 0u && span_hints[0].rel_byte == 0u)
                ? inlay_advance_at(span_hints, nsh, 0u, true)
                : 0.0f;
            int py = top_pad + vis_row * lh;

            if (line == primary_line) {
                wui_tk_paint_rect(paint, (wui_tk_rect2i){ gw + 1, py, content_right - gw - 1, lh },
                                  th->line_active);
            }

            uint32_t fold_end = 0u;
            bool is_collapsed_fold = has_fold_starting(view, line, &fold_end);
            uint32_t cand_end = 0u;
            bool has_cand_fold = !is_collapsed_fold &&
                                 (has_fold_candidate_starting(view, line, &cand_end) ||
                                  has_syntax_fold_starting(syn_folds, n_syn_folds, line));
            if (is_first_wrap) {
                const struct wsap_breakpoint *bp = wsap_breakpoints_find(&view->breakpoints, line);
                bool hov_bp = !bp && ((int)line == view->gutter_hover_line);
                if (bp) {
                    wui_tk_color bc = bp->enabled ? th->error : th->fg_muted;
                    wui_tk_scene_add_circle_px(paint->scene,
                                               (wui_tk_vec2i){ gl.bp_cx, py + lh / 2 }, editor_px(view, 4), bc, 255u);
                } else if (hov_bp) {
                    wui_tk_scene_add_circle_px(paint->scene,
                                               (wui_tk_vec2i){ gl.bp_cx, py + lh / 2 }, editor_px(view, 4),
                                               wui_tk_color_scale_alpha(th->error, 0.42f), 255u);
                }

                uint8_t dkind = 0u;
                if (wsap_diff_hunks_kind_for_line(&view->diff_hunks, line, &dkind)) {
                    wui_tk_color dc = dkind == WSAP_DIFF_ADDED ? th->git_added
                                    : dkind == WSAP_DIFF_MODIFIED ? th->git_modified
                                    : th->git_deleted;
                    wui_tk_paint_rect(paint, (wui_tk_rect2i){ gl.diff_x, py + 1, editor_px(view, 2), lh - 2 }, dc);
                }

                if (view->line_numbers != 0u) {
                    char num[16];
                    uint32_t display_num = line + 1u;
                    if (view->line_numbers == 2u && line != primary_line) {
                        display_num = line > primary_line ? line - primary_line : primary_line - line;
                    }
                    int nn = snprintf(num, sizeof(num), "%u", display_num);
                    if (nn > 0) {
                        wui_tk_color lc = (line == primary_line) ? th->gutter_active_fg : th->gutter_fg;
                        float num_w = measure_segment_px(view, num, (size_t)nn,
                                                         line == primary_line, false);
                        int nx = gl.num_right_x - (int)(num_w + 0.5f);
                        if (nx < gl.num_left_x) nx = gl.num_left_x;
                        draw_measured_line_text(paint, view, nx, py, lh, num, (size_t)nn,
                                                num_w, lc, false, line == primary_line);
                    }
                }

                if (is_collapsed_fold) {
                    draw_fold_chevron(paint, gl.fold_x + gl.fold_w / 2, py + lh / 2,
                                      view->mono.scale, true, th->fg_muted);
                } else if (has_cand_fold) {
                    draw_fold_chevron(paint, gl.fold_x + gl.fold_w / 2, py + lh / 2,
                                      view->mono.scale, false,
                                      wui_tk_color_scale_alpha(th->fg_muted, 0.58f));
                }

                if (line == primary_line &&
                    (view->has_code_actions || line_has_diagnostic(view, li.start, li.end))) {
                    int offset = editor_px(view, 6);
                    int bx = gl.bp_cx + ((bp || hov_bp) ? offset : -offset);
                    view->lightbulb_rect = (wui_tk_rect2i){ bx, py + 1, editor_px(view, 13), lh - 2 };
                    draw_lightbulb_icon(paint, view, th);
                    view->lightbulb_visible = true;
                }
            }

            wui_tk_paint_push_clip(paint, (wui_tk_rect2i){ gw + 1, 0, content_right - gw - 1, bounds.height });

            if (is_first_wrap && guide_vcol > 0u && guide_col.a > 0u) {
                uint32_t start_col = 0u;
                float guide_x0_f = text_x0_f + col0_hint_adv;
                if (guide_x0_f <= (float)gw && space_w >= 1.0f) {
                    float skip = ((float)gw - guide_x0_f) / space_w;
                    if (skip > 0.0f) {
                        start_col = ((uint32_t)(skip / (float)tab_sz)) * tab_sz;
                    }
                }
                for (uint32_t gcol = start_col; gcol < guide_vcol; gcol += tab_sz) {
                    int gx = (int)(guide_x0_f + (float)gcol * space_w + 0.5f);
                    if (gx >= content_right) {
                        break;
                    }
                    if (gx > gw) {
                        wui_tk_paint_rect(paint, (wui_tk_rect2i){ gx, py, 1, lh }, guide_col);
                    }
                }
            }

            if (line == anchor_line && !view->blame_popup_active &&
                anchor_off >= r_start && (is_last_wrap ? anchor_off <= r_end : anchor_off < r_end)) {
                uint64_t acol = anchor_off - r_start;
                anchor_x = text_x0 - view->scroll_x_px +
                           line_byte_to_x_px_h(view, rbytes, rlen, use_toks, use_ntoks,
                                               acol, tab_sz, span_hints, nsh, acol < rlen);
                anchor_y = py;
                anchor_found = true;
                anchor_rect = (wui_tk_rect2i){ anchor_x, py, cw * 4, lh };
                if (view->popup_hl_end > view->popup_hl_start &&
                    view->popup_hl_end > r_start && view->popup_hl_start < r_end) {
                    uint64_t hs = view->popup_hl_start > r_start ? view->popup_hl_start - r_start : 0u;
                    uint64_t he = view->popup_hl_end < r_end ? view->popup_hl_end - r_start : rlen;
                    int ax0 = text_x0 - view->scroll_x_px +
                              line_byte_to_x_px_h(view, rbytes, rlen, use_toks, use_ntoks,
                                                  hs, tab_sz, span_hints, nsh, true);
                    int ax1 = text_x0 - view->scroll_x_px +
                              line_byte_to_x_px_h(view, rbytes, rlen, use_toks, use_ntoks,
                                                  he, tab_sz, span_hints, nsh, false);
                    anchor_rect = (wui_tk_rect2i){ ax0, py, ax1 - ax0 > 4 ? ax1 - ax0 : 4, lh };
                }
            }

            if (view->popup_visible && view->popup_is_hover &&
                view->popup_hl_end > view->popup_hl_start &&
                view->popup_hl_end > r_start && view->popup_hl_start < r_end) {
                uint64_t cs = view->popup_hl_start > r_start ? view->popup_hl_start - r_start : 0u;
                uint64_t ce = view->popup_hl_end < r_end ? view->popup_hl_end - r_start : rlen;
                int hx = text_x0 - view->scroll_x_px +
                         line_byte_to_x_px_h(view, rbytes, rlen, use_toks, use_ntoks,
                                             cs, tab_sz, span_hints, nsh, true);
                int ex = text_x0 - view->scroll_x_px +
                         line_byte_to_x_px_h(view, rbytes, rlen, use_toks, use_ntoks,
                                             ce, tab_sz, span_hints, nsh, false);
                wui_tk_paint_rounded_rect(
                    paint,
                    (wui_tk_rect2i){ hx - 1, py + 1, (ex - hx > 2 ? ex - hx : 2) + 2, lh - 2 },
                    3, wui_tk_color_scale_alpha(th->accent, 0.16f));
            }

            if (has_lsp_highlights) {
                draw_lsp_doc_highlights_for_span(paint, view, th, rbytes, rlen, use_toks,
                                                 use_ntoks, r_start, text_x0, py, lh, tab_sz,
                                                 span_hints, nsh);
            } else if (has_hl_word && hl_word_len > 0u) {
                draw_doc_highlights_for_span(paint, view, th, rbytes, rlen, use_toks, use_ntoks,
                                             r_start, hl_word, hl_word_len, hl_self_s, hl_self_e,
                                             text_x0, py, lh, tab_sz, span_hints, nsh);
            }

            for (size_t mi = 0u; mi < view->search_match_count; mi++) {
                uint64_t ms = view->search_matches[mi].start;
                uint64_t me = view->search_matches[mi].end;
                if (me <= r_start || ms >= r_end) {
                    continue;
                }
                uint64_t cs = ms > r_start ? ms - r_start : 0u;
                uint64_t ce = me < r_end ? me - r_start : rlen;
                int sx = text_x0 - view->scroll_x_px +
                         line_byte_to_x_px_h(view, rbytes, rlen, use_toks, use_ntoks,
                                             cs, tab_sz, span_hints, nsh, true);
                int ex = text_x0 - view->scroll_x_px +
                         line_byte_to_x_px_h(view, rbytes, rlen, use_toks, use_ntoks,
                                             ce, tab_sz, span_hints, nsh, false);
                wui_tk_color mc = (mi == view->search_active_index) ? th->find_active : th->find_match;
                wui_tk_paint_rect(paint, (wui_tk_rect2i){ sx, py + 1, ex - sx > 2 ? ex - sx : 2, lh - 2 }, mc);
            }

            struct line_sel_span line_sels[16];
            size_t line_sel_count = 0u;
            bool line_sel_overflow = false;
            for (size_t ci = 0u; ci < view->cursors.count; ci++) {
                struct wsap_cursor c = view->cursors.items[ci];
                uint64_t s = wsap_cursor_start(c);
                uint64_t e = wsap_cursor_end(c);
                if (s == e || e <= r_start || s >= (is_last_wrap ? li.end : r_end)) {
                    continue;
                }
                uint64_t cs = s > r_start ? s - r_start : 0u;
                uint64_t ce = e < r_end ? e - r_start : rlen;
                if (ce > cs) {
                    if (line_sel_count < sizeof(line_sels) / sizeof(line_sels[0])) {
                        line_sels[line_sel_count++] = (struct line_sel_span){ cs, ce };
                    } else {
                        line_sel_overflow = true;
                    }
                }
                int sx = text_x0 - view->scroll_x_px +
                         line_byte_to_x_px_h(view, rbytes, rlen, use_toks, use_ntoks,
                                             cs, tab_sz, span_hints, nsh, true);
                int ex = text_x0 - view->scroll_x_px +
                         line_byte_to_x_px_h(view, rbytes, rlen, use_toks, use_ntoks,
                                             ce, tab_sz, span_hints, nsh, false);
                if (is_last_wrap && e > li.start + li.length && ex <= sx) {
                    ex = sx + cw;
                }
                wui_tk_paint_rect(paint, (wui_tk_rect2i){ sx, py, ex - sx > 2 ? ex - sx : 2, lh },
                                  th->selection);
            }

            if (has_bmatch) {
                uint64_t pairs[2] = { bmatch_a, bmatch_b };
                for (int bi = 0; bi < 2; bi++) {
                    if (pairs[bi] >= r_start && pairs[bi] < r_end) {
                        uint64_t bc = pairs[bi] - r_start;
                        int bx0 = text_x0 - view->scroll_x_px +
                                  line_byte_to_x_px_h(view, rbytes, rlen, use_toks, use_ntoks,
                                                      bc, tab_sz, span_hints, nsh, true);
                        int bx1 = text_x0 - view->scroll_x_px +
                                  line_byte_to_x_px_h(view, rbytes, rlen, use_toks, use_ntoks,
                                                      bc + 1u, tab_sz, span_hints, nsh, false);
                        int bw = bx1 - bx0 > cw ? bx1 - bx0 : cw;
                        wui_tk_rect2i br = { bx0, py + 1, bw, lh - 2 };
                        wui_tk_paint_rect(paint, br, wui_tk_color_scale_alpha(th->accent, 0.16f));
                        wui_tk_scene_add_rect_stroke_px(
                            paint->scene, br, 1, wui_tk_color_scale_alpha(th->accent, 0.55f));
                    }
                }
            }

            size_t pos_b = 0u;
            size_t ti = 0u;
            size_t shi = 0u;
            uint32_t vcol = 0u;
            float cur_x = text_x0_f;
            while (pos_b < rlen) {
                /* Emit inline inlay hints before subsequent code tokens so pills never overlap text. */
                while (shi < nsh && span_hints[shi].rel_byte <= pos_b) {
                    draw_inlay_hint_pill(paint, view, th, cur_x, py, lh,
                                         gw, content_right, &span_hints[shi]);
                    cur_x += span_hints[shi].total_adv;
                    shi++;
                }
                while (ti < use_ntoks && use_toks[ti].start + use_toks[ti].len <= pos_b) {
                    ti++;
                }
                uint8_t tkind = WSAP_TOK_DEFAULT;
                size_t run_end = (size_t)rlen;
                if (ti < use_ntoks) {
                    if (pos_b < use_toks[ti].start) {
                        run_end = use_toks[ti].start;
                    } else {
                        tkind = use_toks[ti].kind < 20u ? use_toks[ti].kind : 0u;
                        run_end = use_toks[ti].start + use_toks[ti].len;
                        if (run_end > (size_t)rlen) run_end = (size_t)rlen;
                    }
                }
                if (shi < nsh && span_hints[shi].rel_byte < run_end) {
                    run_end = (size_t)span_hints[shi].rel_byte;
                }
                size_t seg_start = pos_b;
                while (seg_start < run_end) {
                    if (rbytes[seg_start] == '\t') {
                        uint32_t adv = tab_sz - (vcol % tab_sz);
                        float tab_w = (float)adv * space_w;
                        bool sel = (line_sel_count > 0u || line_sel_overflow) &&
                                   is_line_byte_selected(view, r_start, (uint64_t)seg_start,
                                                         line_sels, line_sel_count,
                                                         line_sel_overflow);
                        if ((uint64_t)seg_start < r_lead || sel) {
                            draw_tab_arrow(paint, view, cur_x, tab_w, py, lh, gw, content_right,
                                           sel ? ws_sel_col : ws_unsel_col);
                        }
                        vcol += adv;
                        cur_x += tab_w;
                        seg_start++;
                        continue;
                    }
                    size_t seg_end = seg_start;
                    while (seg_end < run_end && rbytes[seg_end] != '\t') {
                        seg_end++;
                    }
                    wui_tk_color tc = th->tok[tkind];
                    bool italic = (tkind == WSAP_TOK_COMMENT || tkind == WSAP_TOK_EMPHASIS);
                    bool bold = (tkind == WSAP_TOK_HEADING);
                    /* Draw whitespace markers after selection fills and before glyphs so dots stay
                     * legible over selection without obscuring text. */
                    draw_segment_space_markers(paint, view, rbytes, seg_start, seg_end,
                                               r_lead, line_sels, line_sel_count,
                                               line_sel_overflow, r_start, cur_x, space_w,
                                               py, lh, gw, content_right, bold, italic,
                                               ws_unsel_col, ws_sel_col);
                    cur_x += draw_line_segment(paint, view, cur_x, py, lh, gw, content_right,
                                               rbytes + seg_start, seg_end - seg_start,
                                               tc, italic, bold);
                    vcol += byte_col_to_visual_col(rbytes + seg_start, seg_end - seg_start,
                                                   seg_end - seg_start, tab_sz);
                    seg_start = seg_end;
                }
                pos_b = run_end;
            }
            while (shi < nsh) {
                draw_inlay_hint_pill(paint, view, th, cur_x, py, lh,
                                     gw, content_right, &span_hints[shi]);
                cur_x += span_hints[shi].total_adv;
                shi++;
            }

            float line_end_x = cur_x;
            if (is_last_wrap && is_collapsed_fold) {
                int fx = (int)(cur_x + space_w + 0.5f);
                int pad = editor_px(view, 5);
                float dots_w = measure_segment_px(view, "...", 3u, false, false);
                int width = (int)(dots_w + 0.5f) + 2 * pad;
                int inset = editor_px(view, 2);
                wui_tk_paint_rounded_rect(paint, (wui_tk_rect2i){ fx, py + inset, width, lh - 2 * inset },
                                          editor_px(view, 3), th->elevated);
                draw_measured_line_text(paint, view, fx + pad, py, lh, "...", 3u, dots_w,
                                        th->fg_muted, false, false);
                line_end_x = (float)(fx + width);
            }

            if (!view->soft_wrap) {
                int line_content_w = (int)(line_end_x - text_x0_f + 0.5f);
                if (line_content_w > vis_max_line_w) {
                    vis_max_line_w = line_content_w;
                }
            }
            if (is_last_wrap && view->inline_blame_enabled && line == primary_line) {
                const struct wsap_blame_line *bl = wsap_blame_get(&view->blame, line);
                if (bl) {
                    char blame_buf[200];
                    size_t blen = format_inline_blame(bl, blame_buf, sizeof(blame_buf));
                    if (blen > 0u) {
                        int bx = (int)(line_end_x + editor_px(view, 36) + 0.5f);
                        if (bx < content_right) {
                            bool hot_blame = view->blame_hover_pending ||
                                             (view->blame_popup_active && view->popup_visible);
                            float blame_w = measure_segment_px(view, blame_buf, blen, false, true);
                            wui_tk_color color = wui_tk_color_scale_alpha(
                                th->fg_muted, hot_blame ? 0.88f : 0.62f);
                            draw_measured_line_text(paint, view, bx, py, lh, blame_buf, blen,
                                                    blame_w, color, true, false);
                            int bw = (int)(blame_w + 0.5f);
                            int vis_bw = content_right - bx;
                            if (bw < vis_bw) vis_bw = bw;
                            if (vis_bw > 0) {
                                view->blame_inline_rect = (wui_tk_rect2i){ bx, py, vis_bw, lh };
                                view->blame_inline_line = line;
                                view->blame_inline_valid = true;
                                if (view->blame_popup_active && line == anchor_line) {
                                    anchor_x = bx;
                                    anchor_y = py;
                                    anchor_rect = view->blame_inline_rect;
                                    anchor_found = true;
                                }
                            }
                        }
                    }
                }
            }

            if (view->diagnostics) {
                size_t nd = editor_diagnostics_count(view->diagnostics);
                for (size_t di = 0u; di < nd; di++) {
                    struct editor_diagnostic diag;
                    if (!editor_diagnostics_get(view->diagnostics, di, &diag)) {
                        continue;
                    }
                    uint64_t ds = diag.range.start;
                    uint64_t de = ds + (diag.range.length > 0u ? diag.range.length : 1u);
                    if (de <= r_start || ds >= (is_last_wrap ? li.end : r_end)) {
                        continue;
                    }
                    uint64_t cs = ds > r_start ? ds - r_start : 0u;
                    uint64_t ce = de < r_end ? de - r_start : rlen;
                    int ux = text_x0 - view->scroll_x_px +
                             line_byte_to_x_px_h(view, rbytes, rlen, use_toks, use_ntoks,
                                                 cs, tab_sz, span_hints, nsh, true);
                    int ex = text_x0 - view->scroll_x_px +
                             line_byte_to_x_px_h(view, rbytes, rlen, use_toks, use_ntoks,
                                                 ce, tab_sz, span_hints, nsh, false);
                    wui_tk_color dc = diag.severity == EDITOR_SEVERITY_ERROR ? th->error
                                    : diag.severity == EDITOR_SEVERITY_WARNING ? th->warning
                                    : diag.severity == EDITOR_SEVERITY_INFO ? th->info
                                    : th->hint;
                    int height = editor_px(view, 3);
                    int period = editor_px(view, 6);
                    wui_tk_scene_add_wavy_underline_px(
                        paint->scene,
                        (wui_tk_rect2i){ ux, py + lh - height, wui_tk_max_i32(ex - ux, period), height },
                        editor_px(view, 2), period, editor_px(view, 1), dc);
                }
            }

            if (view->ctrl_link_active && view->ctrl_link_end > view->ctrl_link_start &&
                line == view->ctrl_link_line &&
                view->ctrl_link_end > r_start && view->ctrl_link_start < r_end) {
                uint64_t cs = view->ctrl_link_start > r_start ? view->ctrl_link_start - r_start : 0u;
                uint64_t ce = view->ctrl_link_end < r_end ? view->ctrl_link_end - r_start : rlen;
                int ux = text_x0 - view->scroll_x_px +
                         line_byte_to_x_px_h(view, rbytes, rlen, use_toks, use_ntoks,
                                             cs, tab_sz, span_hints, nsh, true);
                int ex = text_x0 - view->scroll_x_px +
                         line_byte_to_x_px_h(view, rbytes, rlen, use_toks, use_ntoks,
                                             ce, tab_sz, span_hints, nsh, false);
                wui_tk_paint_rect(paint,
                                  (wui_tk_rect2i){ ux, py + lh - 2, ex - ux > 2 ? ex - ux : 2, 1 },
                                  th->accent);
            }

            bool vim_block = view->vim && view->vim->enabled && view->vim->mode != WSAP_VIM_INSERT;
            if (view->cursor_blink_on || vim_block) {
                for (size_t ci = 0u; ci < view->cursors.count; ci++) {
                    uint64_t head = view->cursors.items[ci].head;
                    if (head < r_start || (is_last_wrap ? head > r_end : head >= r_end)) {
                        continue;
                    }
                    uint64_t hcol = head - r_start;
                    int cx = text_x0 - view->scroll_x_px +
                             line_byte_to_x_px_h(view, rbytes, rlen, use_toks, use_ntoks,
                                                 hcol, tab_sz, span_hints, nsh, hcol < rlen);
                    if (vim_block) {
                        int bw = cw;
                        if (hcol < rlen && rbytes[hcol] != '\t') {
                            uint64_t next = hcol + 1u;
                            while (next < rlen && ((unsigned char)rbytes[next] & 0xC0u) == 0x80u) {
                                next++;
                            }
                            int nx = text_x0 - view->scroll_x_px +
                                     line_byte_to_x_px_h(view, rbytes, rlen, use_toks, use_ntoks,
                                                         next, tab_sz, span_hints, nsh, false);
                            if (nx - cx > bw) bw = nx - cx;
                        }
                        wui_tk_rect2i br = { cx, py + 1, bw, lh - 2 };
                        wui_tk_paint_rect(paint, br, wui_tk_color_scale_alpha(th->caret, 0.42f));
                        wui_tk_scene_add_rect_stroke_px(paint->scene, br, 1, th->caret);
                    } else {
                        wui_tk_paint_rect(paint, (wui_tk_rect2i){ cx, py + 1, editor_px(view, 2), lh - 2 }, th->caret);
                    }
                }
            }

            wui_tk_paint_pop_clip(paint);
            vis_row++;
        }

        if (spans != stack_spans) free(spans);
        if (bytes_heap) free(bytes);
        line++;
        sub_start = 0u;
    }

    if (vis_max_line_w > view->cached_max_line_w) {
        view->cached_max_line_w = vis_max_line_w;
    }
    update_scrollbar_layout(view, bounds, total_lines);
    if (view->scroll_x_px > view->cached_scroll_x_max) {
        view->scroll_x_px = view->cached_scroll_x_max;
    }
    compute_sticky_scroll(view, total_lines, bounds.height, lh);
    paint_sticky_scroll(paint, view, th, txt, bounds, gw, text_x0, lh, tab_sz);
    draw_minimap(paint, view, th, bounds, txt, total_lines, doc_rev);
    draw_overlay_scrollbars(paint, view, th, bounds, txt, total_lines);
    draw_vim_command_bar(paint, view, th, bounds, content_right, lh);

    /* Floating auto-sized unified hover/diagnostic/completion/code-action/rename popup. */
    view->popup_rect_valid = false;
    view->blame_popup_link_rect = (wui_tk_rect2i){ 0 };
    view->blame_popup_hash_rect = (wui_tk_rect2i){ 0 };
    if (wsap_editor_view_popup_is_interactive(view)) {
        paint_interactive_popup(paint, view, th, content_bounds, anchor_x, anchor_y);
    } else if (view->popup_visible && view->debug_hover_active &&
               (!view->popup_is_hover || anchor_found)) {
        debug_hover_paint_popup(paint, view, th, content_bounds,
                                anchor_x, anchor_y, anchor_found, anchor_rect);
    } else if (view->popup_visible && (view->popup_title[0] || view->popup_combined[0]) &&
               (!view->popup_is_hover || anchor_found)) {
        struct popup_line_slice body_lines[WSAP_POPUP_MAX_LINES];
        wui_tk_rect2i pr = { 0 };
        bool has_title = false;
        int title_gap = 0;
        size_t body_count = compute_popup_layout(
            view, content_bounds, anchor_x, anchor_y, anchor_found,
            body_lines, WSAP_POPUP_MAX_LINES, &pr, &has_title, &title_gap);

        if (has_title || body_count > 0u) {
            int px = pr.x, py = pr.y, pw = pr.width, ph = pr.height;
            bool has_blame_link = view->blame_popup_active && view->blame_popup_hash[0] != '\0';
            view->popup_rect = pr;
            view->popup_anchor_rect = anchor_rect;
            view->popup_rect_valid = true;

            wui_tk_paint_shadow(paint, pr, 6, 12, wui_tk_rgba(0, 0, 0, 120));
            wui_tk_paint_rounded_rect(paint, pr, 6, th->elevated);
            wui_tk_scene_add_rounded_rect_stroke_px(paint->scene, pr, 6, 1, th->border);

            wui_tk_paint_push_clip(paint, (wui_tk_rect2i){ px + 1, py + 1, pw - 2, ph - 2 });
            int cur_y = py + view->popup_pad;
            if (has_title) {
                draw_line_text(paint, view, px + view->popup_pad, cur_y, lh,
                               view->popup_title, strlen(view->popup_title),
                               th->accent, false, true);
                if (has_blame_link) {
                    size_t hlen = strlen(view->blame_popup_hash);
                    int hw = (int)(measure_segment_px(view, view->popup_title, hlen, true, false) + 0.5f);
                    if (hw > 0) {
                        view->blame_popup_hash_rect = (wui_tk_rect2i){
                            px + view->popup_pad, cur_y, hw, lh
                        };
                    }
                }
                cur_y += lh + title_gap;
            }
            size_t sel_s = 0u, sel_e = 0u;
            bool show_sel = view->popup_has_sel &&
                            wui_tk_text_select_range(&view->popup_sel, &sel_s, &sel_e);
            wui_tk_color diag_col = view->popup_diag_severity == EDITOR_SEVERITY_ERROR ? th->error
                                  : view->popup_diag_severity == EDITOR_SEVERITY_WARNING ? th->warning
                                  : view->popup_diag_severity == EDITOR_SEVERITY_INFO ? th->info
                                  : th->hint;

            int footer_h = has_blame_link ? (view->popup_rule_h + lh) : 0;
            int body_limit_y = py + ph - view->popup_pad - footer_h;
            bool is_sig_help = (strncmp(view->popup_title, "Signature Help", 14) == 0);
            size_t sig_param_s = 0u, sig_param_e = 0u;
            bool has_sig_param = false;
            if (is_sig_help && pc && view->popup_combined[0]) {
                int p_idx = find_active_param_index(view, pc->head);
                const char *nl = strchr(view->popup_combined, '\n');
                size_t first_len = nl ? (size_t)(nl - view->popup_combined) : strlen(view->popup_combined);
                has_sig_param = find_signature_param_span(view->popup_combined, first_len,
                                                          p_idx, &sig_param_s, &sig_param_e);
            }
            for (size_t i = 0u; i < body_count; i++) {
                int row_h = body_lines[i].is_hr ? view->popup_rule_h : lh;
                if (cur_y + row_h > body_limit_y + 1) break;
                if (body_lines[i].is_hr) {
                    wui_tk_paint_rect(
                        paint,
                        (wui_tk_rect2i){ px + view->popup_pad, cur_y + row_h / 2,
                                         pw - view->popup_pad * 2, 1 },
                        wui_tk_color_scale_alpha(th->border, 0.85f));
                } else if (body_lines[i].len > 0u) {
                    size_t ls = (size_t)(body_lines[i].ptr - view->popup_combined);
                    size_t le = ls + body_lines[i].len;
                    if (show_sel) {
                        size_t hs = sel_s > ls ? sel_s : ls;
                        size_t he = sel_e < le ? sel_e : le;
                        if (he > hs) {
                            int sx = px + view->popup_pad +
                                     (int)(measure_segment_px(view, body_lines[i].ptr,
                                                              hs - ls, false, false) + 0.5f);
                            int ex = px + view->popup_pad +
                                     (int)(measure_segment_px(view, body_lines[i].ptr,
                                                              he - ls, false, false) + 0.5f);
                            wui_tk_paint_rect(paint,
                                              (wui_tk_rect2i){ sx, cur_y, ex - sx > 2 ? ex - sx : 2, lh },
                                              th->selection);
                        }
                    }
                    if (has_sig_param && sig_param_e > ls && sig_param_s < le) {
                        size_t ps = sig_param_s > ls ? sig_param_s : ls;
                        size_t pe = sig_param_e < le ? sig_param_e : le;
                        int base_x = px + view->popup_pad;
                        int sx = base_x + (int)(measure_segment_px(view, body_lines[i].ptr,
                                                                   ps - ls, false, false) + 0.5f);
                        int ex = sx + (int)(measure_segment_px(view, view->popup_combined + ps,
                                                               pe - ps, true, false) + 0.5f);
                        wui_tk_paint_rounded_rect(paint,
                                                  (wui_tk_rect2i){ sx - 1, cur_y + 1, ex - sx + 2, lh - 2 },
                                                  3, wui_tk_color_scale_alpha(th->accent, 0.18f));
                        if (ps > ls) {
                            draw_line_text(paint, view, base_x, cur_y, lh,
                                           body_lines[i].ptr, ps - ls, th->fg, false, false);
                        }
                        draw_line_text(paint, view, sx, cur_y, lh,
                                       view->popup_combined + ps, pe - ps, th->accent, false, true);
                        if (pe < le) {
                            draw_line_text(paint, view, ex, cur_y, lh,
                                           view->popup_combined + pe, le - pe, th->fg, false, false);
                        }
                    } else {
                        draw_line_text(paint, view, px + view->popup_pad, cur_y, lh,
                                       body_lines[i].ptr, body_lines[i].len,
                                       body_lines[i].is_diag ? diag_col : th->fg,
                                       false, false);
                    }
                }
                cur_y += row_h;
            }
            if (has_blame_link && cur_y + view->popup_rule_h + lh <= py + ph - view->popup_pad + 1) {
                wui_tk_paint_rect(
                    paint,
                    (wui_tk_rect2i){ px + view->popup_pad, cur_y + view->popup_rule_h / 2,
                                     pw - view->popup_pad * 2, 1 },
                    wui_tk_color_scale_alpha(th->border, 0.85f));
                cur_y += view->popup_rule_h;
                size_t llen = sizeof(WSAP_BLAME_LINK_LABEL) - 1u;
                int lw = (int)(measure_segment_px(view, WSAP_BLAME_LINK_LABEL, llen, false, false) + 0.5f);
                wui_tk_color lcol = view->blame_popup_link_hover ? th->accent_hover : th->accent;
                draw_line_text(paint, view, px + view->popup_pad, cur_y, lh,
                               WSAP_BLAME_LINK_LABEL, llen, lcol, false, false);
                if (view->blame_popup_link_hover && lw > 0) {
                    wui_tk_paint_rect(paint,
                                      (wui_tk_rect2i){ px + view->popup_pad, cur_y + lh - 2, lw, 1 },
                                      lcol);
                }
                view->blame_popup_link_rect = (wui_tk_rect2i){
                    px + view->popup_pad, cur_y, lw > 0 ? lw : pw - view->popup_pad * 2, lh
                };
            }
            wui_tk_paint_pop_clip(paint);
        }
    }

    wui_tk_paint_pop_clip(paint);
}

static bool editor_event(wui_tk_widget *widget, const wui_tk_ui_event *ev)
{
    wsap_editor_view *view = WUI_TK_CONTAINER_OF(widget, wsap_editor_view, widget);
    if (!view->doc || !ev) {
        return false;
    }

    switch (ev->kind) {
    case WUI_TK_EVENT_POINTER: {
        const wui_tk_pointer_event *p = &ev->data.pointer;
        if (p->kind == WUI_TK_POINTER_SCROLL) {
            wui_tk_vec2i lpos = { p->pos.x - widget->bounds.x, p->pos.y - widget->bounds.y };
            int dy = p->scroll_lines != 0 ? -p->scroll_lines : (p->scroll_delta > 0.0f ? -3 : 3);
            if (wsap_editor_view_popup_is_interactive(view) && view->popup_rect_valid &&
                wui_tk_rect2i_contains(view->popup_rect, lpos)) {
                size_t vis = view->popup_filtered_count < WSAP_POPUP_LIST_MAX_VIS
                    ? view->popup_filtered_count : WSAP_POPUP_LIST_MAX_VIS;
                size_t max_sc = view->popup_filtered_count > vis ? view->popup_filtered_count - vis : 0u;
                int64_t next = (int64_t)view->popup_scroll + (int64_t)dy;
                if (next < 0) next = 0;
                if ((size_t)next > max_sc) next = (int64_t)max_sc;
                view->popup_scroll = (size_t)next;
                view->popup_hover_valid = false;
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                return true;
            }
            view->hover_pending = false;
            view->hover_has_sent = false;
            view->blame_hover_pending = false;
            view->gutter_hover_line = -1;
            view->ctrl_link_active = false;
            view->ctrl_link_start = 0u;
            view->ctrl_link_end = 0u;
            wsap_editor_view_dismiss_hover(view);
            if (p->mods & WUI_TK_UI_MOD_SHIFT) {
                if (!view->soft_wrap) {
                    view->scroll_x_px += dy * editor_px(view, 24);
                    if (view->scroll_x_px < 0) view->scroll_x_px = 0;
                }
            } else {
                scroll_step_visual_rows(view, dy);
            }
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        }
        if (p->kind == WUI_TK_POINTER_LEAVE) {
            bool need_paint = view->ctrl_link_active;
            if (!view->vbar_dragging && view->vbar_hover) {
                view->vbar_hover = false;
                need_paint = true;
            }
            if (!view->hbar_dragging && view->hbar_hover) {
                view->hbar_hover = false;
                need_paint = true;
            }
            if (!view->minimap_dragging && view->minimap_hover) {
                view->minimap_hover = false;
                need_paint = true;
            }
            if (view->lightbulb_hover) {
                view->lightbulb_hover = false;
                need_paint = true;
            }
            if (view->sticky_hover_idx >= 0) {
                view->sticky_hover_idx = -1;
                need_paint = true;
            }
            if (view->gutter_hover_line != -1) {
                view->gutter_hover_line = -1;
                need_paint = true;
            }
            if (view->popup_sel.pressed) {
                if (need_paint) {
                    wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                }
                return false;
            }
            view->hover_pending = false;
            view->hover_has_sent = false;
            view->blame_hover_pending = false;
            view->ctrl_link_active = false;
            view->ctrl_link_start = 0u;
            view->ctrl_link_end = 0u;
            wsap_editor_view_dismiss_hover(view);
            if (need_paint) {
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            }
            return false;
        }
        if (p->kind == WUI_TK_POINTER_RELEASE && p->button == WUI_TK_POINTER_BUTTON_PRIMARY &&
            (view->vbar_dragging || view->hbar_dragging || view->minimap_dragging)) {
            wui_tk_vec2i lpos = { p->pos.x - widget->bounds.x, p->pos.y - widget->bounds.y };
            view->vbar_dragging = false;
            view->hbar_dragging = false;
            view->minimap_dragging = false;
            view->vbar_hover = view->vbar_visible &&
                               wui_tk_rect2i_contains(view->vbar_track_rect, lpos);
            view->hbar_hover = view->hbar_visible &&
                               wui_tk_rect2i_contains(view->hbar_track_rect, lpos);
            view->minimap_hover = view->minimap_visible &&
                                  wui_tk_rect2i_contains(view->minimap_rect, lpos);
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        }
        if (p->kind == WUI_TK_POINTER_MOTION && view->minimap_dragging) {
            wui_tk_vec2i lpos = { p->pos.x - widget->bounds.x, p->pos.y - widget->bounds.y };
            minimap_scroll_to_y(view, lpos.y, widget->bounds.height);
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        }
        if (p->kind == WUI_TK_POINTER_MOTION && view->vbar_dragging) {
            wui_tk_vec2i lpos = { p->pos.x - widget->bounds.x, p->pos.y - widget->bounds.y };
            int track_h = view->vbar_track_rect.height - view->scrollbar_pad * 2;
            int travel_h = track_h - view->vbar_thumb_rect.height;
            int desired_y = lpos.y - view->scrollbar_drag_offset -
                            (view->vbar_track_rect.y + view->scrollbar_pad);
            if (desired_y < 0) desired_y = 0;
            if (desired_y > travel_h) desired_y = travel_h;
            uint32_t target_row = travel_h > 0
                ? (uint32_t)((float)desired_y / (float)travel_h * (float)view->cached_scroll_y_max + 0.5f)
                : 0u;
            if ((int)target_row > view->cached_scroll_y_max) {
                target_row = (uint32_t)view->cached_scroll_y_max;
            }
            uint32_t total_lines = editor_text_line_count(editor_document_text(view->doc));
            uint32_t tab_sz = view->tab_size > 0u ? view->tab_size : 4u;
            int wrap_w = view->soft_wrap ? editor_wrap_width_px(view, widget->bounds.width) : 0;
            uint32_t next_line = 0u, next_sub = 0u;
            visual_row_to_doc_pos_wrap(view, editor_document_text(view->doc), target_row,
                                       total_lines, wrap_w, tab_sz, &next_line, &next_sub);
            if ((int)next_line != view->scroll_y_lines ||
                (view->soft_wrap && (int)next_sub != view->scroll_y_subrow)) {
                view->scroll_y_lines = (int)next_line;
                view->scroll_y_subrow = view->soft_wrap ? (int)next_sub : 0;
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            }
            return true;
        }
        if (p->kind == WUI_TK_POINTER_MOTION && view->hbar_dragging) {
            wui_tk_vec2i lpos = { p->pos.x - widget->bounds.x, p->pos.y - widget->bounds.y };
            int track_w = view->hbar_track_rect.width - view->scrollbar_pad * 2;
            int travel_w = track_w - view->hbar_thumb_rect.width;
            int desired_x = lpos.x - view->scrollbar_drag_offset -
                            (view->hbar_track_rect.x + view->scrollbar_pad);
            if (desired_x < 0) desired_x = 0;
            if (desired_x > travel_w) desired_x = travel_w;
            int next_x = travel_w > 0
                ? (int)((float)desired_x / (float)travel_w * (float)view->cached_scroll_x_max + 0.5f)
                : 0;
            if (next_x < 0) next_x = 0;
            if (next_x > view->cached_scroll_x_max) next_x = view->cached_scroll_x_max;
            if (next_x != view->scroll_x_px) {
                view->scroll_x_px = next_x;
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            }
            return true;
        }
        if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_SECONDARY) {
            wui_tk_widget_focus(widget);
            wui_tk_vec2i lpos = { p->pos.x - widget->bounds.x, p->pos.y - widget->bounds.y };
            if (view->popup_visible && view->popup_rect_valid &&
                wui_tk_rect2i_contains(view->popup_rect, lpos)) {
                return true;
            }
            if (view->on_context_menu) {
                view->on_context_menu(view->cb_ud, view, p->pos);
                return true;
            }
            return false;
        }
        if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
            int lx = p->pos.x - widget->bounds.x;
            int ly = p->pos.y - widget->bounds.y;
            wui_tk_vec2i lpos = { lx, ly };
            /* Intercept scrollbar hits before gutter, popup, and text handling so dragging a thumb
             * never moves the caret or dismisses hover. */
            if (view->vbar_visible && wui_tk_rect2i_contains(view->vbar_track_rect, lpos)) {
                if (wui_tk_rect2i_contains(view->vbar_thumb_rect, lpos)) {
                    view->vbar_dragging = true;
                    view->vbar_hover = true;
                    view->scrollbar_drag_offset = ly - view->vbar_thumb_rect.y;
                } else {
                    const struct editor_text *txt = editor_document_text(view->doc);
                    uint32_t total_lines = editor_text_line_count(txt);
                    uint32_t tab_sz = view->tab_size > 0u ? view->tab_size : 4u;
                    int wrap_w = view->soft_wrap ? editor_wrap_width_px(view, widget->bounds.width) : 0;
                    int page = (int)wsap_editor_view_page_lines(view);
                    int cur_row = (int)doc_pos_to_visual_row_wrap(
                        view, txt,
                        (uint32_t)(view->scroll_y_lines > 0 ? view->scroll_y_lines : 0),
                        (uint32_t)(view->soft_wrap && view->scroll_y_subrow > 0 ? view->scroll_y_subrow : 0),
                        total_lines, wrap_w, tab_sz);
                    int next_row = cur_row + (ly < view->vbar_thumb_rect.y ? -page : page);
                    if (next_row < 0) next_row = 0;
                    if (next_row > view->cached_scroll_y_max) next_row = view->cached_scroll_y_max;
                    uint32_t nl = 0u, ns = 0u;
                    visual_row_to_doc_pos_wrap(view, txt, (uint32_t)next_row, total_lines,
                                               wrap_w, tab_sz, &nl, &ns);
                    view->scroll_y_lines = (int)nl;
                    view->scroll_y_subrow = view->soft_wrap ? (int)ns : 0;
                }
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                return true;
            }
            if (view->hbar_visible && wui_tk_rect2i_contains(view->hbar_track_rect, lpos)) {
                if (wui_tk_rect2i_contains(view->hbar_thumb_rect, lpos)) {
                    view->hbar_dragging = true;
                    view->hbar_hover = true;
                    view->scrollbar_drag_offset = lx - view->hbar_thumb_rect.x;
                } else {
                    struct gutter_layout gl = compute_gutter_layout(view);
                    int page_w = widget->bounds.width -
                                 view->minimap_rect.width -
                                 gl.text_x0 -
                                 (view->vbar_visible ? view->scrollbar_lane : 0);
                    if (page_w < 40) page_w = 40;
                    int next_x = view->scroll_x_px + (lx < view->hbar_thumb_rect.x ? -page_w : page_w);
                    if (next_x < 0) next_x = 0;
                    if (next_x > view->cached_scroll_x_max) next_x = view->cached_scroll_x_max;
                    view->scroll_x_px = next_x;
                }
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                return true;
            }
            if (view->minimap_visible && wui_tk_rect2i_contains(view->minimap_rect, lpos)) {
                wui_tk_widget_focus(widget);
                view->minimap_dragging = true;
                view->minimap_hover = true;
                minimap_scroll_to_y(view, ly, widget->bounds.height);
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                return true;
            }
            wui_tk_widget_focus(widget);
            if (wsap_editor_view_popup_is_interactive(view) && view->popup_rect_valid &&
                wui_tk_rect2i_contains(view->popup_rect, lpos)) {
                size_t hit_idx = 0u;
                if (interactive_popup_row_at(view, lpos, &hit_idx)) {
                    view->popup_selected = hit_idx;
                    (void)wsap_editor_view_popup_accept(view, false);
                }
                return true;
            }
            if (view->popup_visible && view->popup_rect_valid &&
                wui_tk_rect2i_contains(view->popup_rect, lpos)) {
                if (view->debug_hover_active) {
                    struct debug_hover_row rows[WSAP_DEBUG_HOVER_MAX_ROWS];
                    int row_count = debug_hover_build_rows(view, rows);
                    int lh = view->line_h > 0 ? view->line_h : 20;
                    int ri = (ly - (view->popup_rect.y + view->popup_pad)) / lh;
                    if (ri >= 0 && ri < row_count) {
                        if (ri == 0 && view->debug_hover_expandable) {
                            view->debug_hover_expanded = !view->debug_hover_expanded;
                            if (!view->debug_hover_expanded) {
                                view->debug_hover_selected = 0;
                            }
                        } else {
                            view->debug_hover_selected = ri;
                        }
                        wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                    }
                    return true;
                }
                if (is_over_blame_link(view, lpos)) {
                    char hash_copy[sizeof(view->blame_popup_hash)];
                    snprintf(hash_copy, sizeof(hash_copy), "%s", view->blame_popup_hash);
                    view->blame_hover_pending = false;
                    view->popup_visible = false;
                    clear_popup_anchor(view);
                    if (view->on_open_commit_diff) {
                        view->on_open_commit_diff(view->cb_ud, view, hash_copy);
                    }
                    wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                    return true;
                }
                size_t hit = popup_hit_offset(view, lpos);
                size_t plen = strlen(view->popup_combined);
                wui_tk_text_select_click clk = {
                    .pos = p->pos,
                    .time_ms = ev->time_ms,
                    .offset = hit,
                    .interval_ms = 400u,
                    .threshold_px = editor_px(view, 6),
                    .mods = p->mods,
                    .clicks = p->clicks,
                    .selects = true,
                    .multiline = true,
                };
                wui_tk_text_select_press(&view->popup_sel, view->popup_combined, plen, &clk);
                view->popup_has_sel = true;
                view->hover_pending = false;
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                return true;
            }
            if (view->sticky_count > 0u && ly >= 0 && ly < view->sticky_height_px - 1) {
                int lh = view->line_h > 0 ? view->line_h : 20;
                size_t si = (size_t)(ly / lh);
                if (si < view->sticky_count) {
                    view->scroll_y_lines = (int)view->sticky_lines[si];
                    view->scroll_y_subrow = 0;
                    wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                    return true;
                }
            }
            if (view->lightbulb_visible &&
                wui_tk_rect2i_contains(view->lightbulb_rect, lpos)) {
                if (view->on_code_action_click) {
                    view->on_code_action_click(view->code_action_ud);
                }
                return true;
            }
            if (lx < view->gutter_w) {
                int rel_y = p->pos.y - widget->bounds.y - view->pad_y;
                if (rel_y < 0) rel_y = 0;
                int vis_row = rel_y / (view->line_h > 0 ? view->line_h : 20);
                uint32_t clicked = 0u;
                resolve_visual_row_at(view, vis_row, &clicked, NULL, NULL);
                struct gutter_layout gl = compute_gutter_layout(view);
                if (lx >= gl.fold_x) {
                    wsap_editor_view_toggle_fold(view, clicked);
                } else {
                    wsap_breakpoints_toggle(&view->breakpoints, clicked);
                    if (view->on_breakpoint_toggle) {
                        view->on_breakpoint_toggle(view->cb_ud, view, clicked);
                    }
                }
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                return true;
            }

            uint64_t off = offset_from_pos(view, p->pos);
            if (ev->time_ms - view->click_at_ms < 400u &&
                abs(p->pos.x - view->last_click_pos.x) < editor_px(view, 6) &&
                abs(p->pos.y - view->last_click_pos.y) < editor_px(view, 6)) {
                view->click_count++;
            } else {
                view->click_count = 1;
            }
            view->click_at_ms = ev->time_ms;
            view->last_click_pos = p->pos;
            view->cursor_blink_on = true;
            view->hover_pending = false;
            view->hover_has_sent = false;
            view->blame_hover_pending = false;
            view->ctrl_link_active = false;
            view->ctrl_link_start = 0u;
            view->ctrl_link_end = 0u;
            wsap_editor_view_popup_dismiss(view);
            view->popup_visible = false;
            clear_popup_anchor(view);

            if (view->click_count == 1 &&
                (p->mods & (WUI_TK_UI_MOD_CTRL | WUI_TK_UI_MOD_SUPER)) != 0u &&
                (p->mods & WUI_TK_UI_MOD_ALT) == 0u) {
                wsap_cursors_set(&view->cursors, off, off);
                view->dragging = false;
                notify_caret_line_if_changed(view);
                uint32_t gline = 0u;
                uint64_t gcol = 0u;
                if (editor_text_locate(editor_document_text(view->doc), off, &gline, &gcol) &&
                    view->on_goto_def) {
                    view->on_goto_def(view->cb_ud, view, gline, (uint32_t)gcol, off);
                }
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                return true;
            }

            view->drag_mode = 0u;
            if (p->mods & WUI_TK_UI_MOD_ALT) {
                wsap_cursors_add(&view->cursors, (struct wsap_cursor){ off, off, 0, false }, view->doc);
            } else if (view->click_count >= 3) {
                wsap_cursors_set(&view->cursors, off, off);
                wsap_cursors_select_line(&view->cursors, view->doc);
                const struct wsap_cursor *pc = wsap_cursors_primary_const(&view->cursors);
                if (pc) {
                    view->drag_mode = 2u;
                    view->drag_anchor_start = wsap_cursor_start(*pc);
                    view->drag_anchor_end = wsap_cursor_end(*pc);
                }
            } else if (view->click_count == 2) {
                wsap_cursors_set(&view->cursors, off, off);
                wsap_cursors_select_next_match(&view->cursors, view->doc, true);
                const struct wsap_cursor *pc = wsap_cursors_primary_const(&view->cursors);
                if (pc) {
                    view->drag_mode = 1u;
                    view->drag_anchor_start = wsap_cursor_start(*pc);
                    view->drag_anchor_end = wsap_cursor_end(*pc);
                }
            } else if (p->mods & WUI_TK_UI_MOD_SHIFT) {
                struct wsap_cursor *pc = wsap_cursors_primary(&view->cursors);
                if (pc) {
                    pc->head = off;
                    wsap_cursors_normalize(&view->cursors, view->doc);
                }
            } else {
                wsap_cursors_set(&view->cursors, off, off);
            }
            view->dragging = true;
            view->drag_last_pos = p->pos;
            view->drag_autoscroll_due_ms = 0u;
            notify_caret_line_if_changed(view);
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        }
        if (p->kind == WUI_TK_POINTER_MOTION && view->popup_sel.pressed) {
            wui_tk_vec2i lpos = { p->pos.x - widget->bounds.x, p->pos.y - widget->bounds.y };
            size_t hit = popup_hit_offset(view, lpos);
            if (wui_tk_text_select_drag(&view->popup_sel, view->popup_combined,
                                        strlen(view->popup_combined), hit, p->pos, 2)) {
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            }
            return true;
        }
        if (p->kind == WUI_TK_POINTER_MOTION && !view->dragging) {
            int lx = p->pos.x - widget->bounds.x;
            wui_tk_vec2i lpos = { lx, p->pos.y - widget->bounds.y };
            bool vh = view->vbar_visible && wui_tk_rect2i_contains(view->vbar_track_rect, lpos);
            bool hh = view->hbar_visible && wui_tk_rect2i_contains(view->hbar_track_rect, lpos);
            bool mh = view->minimap_visible && wui_tk_rect2i_contains(view->minimap_rect, lpos);
            bool sb_changed = (vh != view->vbar_hover || hh != view->hbar_hover ||
                               mh != view->minimap_hover);
            view->vbar_hover = vh;
            view->hbar_hover = hh;
            view->minimap_hover = mh;
            if (vh || hh || mh) {
                if (view->gutter_hover_line != -1) {
                    view->gutter_hover_line = -1;
                    sb_changed = true;
                }
                if (sb_changed) {
                    wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                }
                return true;
            }
            if (wsap_editor_view_popup_is_interactive(view) && view->popup_rect_valid &&
                wui_tk_rect2i_contains(view->popup_rect, lpos)) {
                size_t hit_idx = 0u;
                bool over = interactive_popup_row_at(view, lpos, &hit_idx);
                if (over != view->popup_hover_valid || (over && hit_idx != view->popup_hover_idx)) {
                    view->popup_hover_valid = over;
                    view->popup_hover_idx = hit_idx;
                    sb_changed = true;
                }
                if (sb_changed) {
                    wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                }
                return true;
            }
            if (view->popup_hover_valid) {
                view->popup_hover_valid = false;
                sb_changed = true;
            }
            if (point_in_popup_or_bridge(view, lpos)) {
                bool in_card = wui_tk_rect2i_contains(view->popup_rect, lpos);
                bool link_hot = in_card && is_over_blame_link(view, lpos);
                if (link_hot != view->blame_popup_link_hover) {
                    view->blame_popup_link_hover = link_hot;
                    sb_changed = true;
                }
                if (in_card && view->ctrl_link_active) {
                    view->ctrl_link_active = false;
                    view->ctrl_link_start = 0u;
                    view->ctrl_link_end = 0u;
                    sb_changed = true;
                }
                if (sb_changed) {
                    wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                }
                return in_card;
            }
            if (view->blame_popup_link_hover) {
                view->blame_popup_link_hover = false;
                sb_changed = true;
            }
            int sticky_hov = -1;
            if (view->sticky_count > 0u && lpos.y >= 0 && lpos.y < view->sticky_height_px - 1) {
                int lh = view->line_h > 0 ? view->line_h : 20;
                int si = lpos.y / lh;
                if (si >= 0 && (size_t)si < view->sticky_count) {
                    sticky_hov = si;
                }
            }
            if (sticky_hov != view->sticky_hover_idx) {
                view->sticky_hover_idx = sticky_hov;
                sb_changed = true;
            }
            if (sticky_hov >= 0) {
                view->lightbulb_hover = false;
                if (view->gutter_hover_line != -1) {
                    view->gutter_hover_line = -1;
                    sb_changed = true;
                }
                if (sb_changed) {
                    wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                }
                return true;
            }
            bool lb_hov = view->lightbulb_visible &&
                          wui_tk_rect2i_contains(view->lightbulb_rect, lpos);
            if (lb_hov != view->lightbulb_hover) {
                view->lightbulb_hover = lb_hov;
                sb_changed = true;
            }
            if (lb_hov) {
                if (view->gutter_hover_line != -1) {
                    view->gutter_hover_line = -1;
                    sb_changed = true;
                }
                if (sb_changed) {
                    wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                }
                return true;
            }
            if (view->blame_inline_valid &&
                wui_tk_rect2i_contains(view->blame_inline_rect, lpos)) {
                view->hover_pending = false;
                view->hover_has_sent = false;
                if (view->ctrl_link_active) {
                    view->ctrl_link_active = false;
                    view->ctrl_link_start = 0u;
                    view->ctrl_link_end = 0u;
                    sb_changed = true;
                }
                bool same_blame = (view->blame_popup_active && view->popup_visible &&
                                   view->popup_anchor_line == view->blame_inline_line) ||
                                  (view->blame_hover_pending &&
                                   view->blame_hover_line == view->blame_inline_line);
                if (!same_blame) {
                    wsap_editor_view_dismiss_hover(view);
                    view->blame_hover_pending = true;
                    view->blame_hover_line = view->blame_inline_line;
                    view->blame_hover_due_ms = ev->time_ms ? ev->time_ms + WSAP_BLAME_HOVER_DWELL_MS : 0u;
                    sb_changed = true;
                }
                if (sb_changed) {
                    wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                }
                return true;
            }
            if (view->blame_hover_pending) {
                view->blame_hover_pending = false;
                sb_changed = true;
            }
            if (lx < view->gutter_w) {
                view->hover_pending = false;
                view->hover_has_sent = false;
                bool need_paint = sb_changed || view->ctrl_link_active;
                view->ctrl_link_active = false;
                view->ctrl_link_start = 0u;
                view->ctrl_link_end = 0u;
                wsap_editor_view_dismiss_hover(view);
                int next_hov = -1;
                struct gutter_layout gl = compute_gutter_layout(view);
                if (lx >= 0 && lx < gl.fold_x && lpos.y >= view->pad_y) {
                    int rel_y = lpos.y - view->pad_y;
                    int vis_row = rel_y / (view->line_h > 0 ? view->line_h : 20);
                    uint32_t hline = 0u, hsub = 0u;
                    resolve_visual_row_at(view, vis_row, &hline, &hsub, NULL);
                    uint32_t total = editor_text_line_count(editor_document_text(view->doc));
                    if (hline < total && hsub == 0u) {
                        next_hov = (int)hline;
                    }
                }
                if (next_hov != view->gutter_hover_line) {
                    view->gutter_hover_line = next_hov;
                    need_paint = true;
                }
                if (need_paint) {
                    wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                }
                return false;
            }
            if (view->gutter_hover_line != -1) {
                view->gutter_hover_line = -1;
                sb_changed = true;
            }
            uint64_t off = offset_from_pos(view, p->pos);
            uint64_t ws = 0u, we = 0u;
            bool on_word = word_bounds_at(view, off, &ws, &we);
            uint64_t ds = 0u, de = 0u;
            bool on_diag = collect_diagnostics_at(view, off, NULL, 0u, NULL, &ds, &de);
            uint32_t hline = 0u;
            uint64_t hcol = 0u;
            if (on_word || on_diag) {
                editor_text_locate(editor_document_text(view->doc), off, &hline, &hcol);
            }
            bool need_paint = sb_changed;
            bool want_link = on_word &&
                             ((p->mods & (WUI_TK_UI_MOD_CTRL | WUI_TK_UI_MOD_SUPER)) != 0u);
            if (want_link) {
                if (!view->ctrl_link_active || view->ctrl_link_line != hline ||
                    view->ctrl_link_start != ws || view->ctrl_link_end != we) {
                    view->ctrl_link_active = true;
                    view->ctrl_link_line = hline;
                    view->ctrl_link_start = ws;
                    view->ctrl_link_end = we;
                    need_paint = true;
                }
            } else if (view->ctrl_link_active) {
                view->ctrl_link_active = false;
                view->ctrl_link_start = 0u;
                view->ctrl_link_end = 0u;
                need_paint = true;
            }
            if (!on_word && !on_diag) {
                view->hover_pending = false;
                view->hover_has_sent = false;
                wsap_editor_view_dismiss_hover(view);
            } else {
                uint64_t tws = on_word ? ws : ds;
                uint64_t twe = on_word ? we : de;
                bool same_target = (tws == view->hover_word_start && twe == view->hover_word_end);
                if (!same_target || (!view->hover_pending && !view->hover_has_sent)) {
                    wsap_editor_view_dismiss_hover(view);
                    view->hover_pending = true;
                    view->hover_has_sent = false;
                    view->hover_due_ms = ev->time_ms ? ev->time_ms + WSAP_HOVER_DWELL_MS : 0u;
                    view->hover_line = hline;
                    view->hover_col = (uint32_t)hcol;
                    view->hover_off = off;
                    view->hover_word_start = tws;
                    view->hover_word_end = twe;
                    view->hover_pos = p->pos;
                    need_paint = true;
                } else if (view->hover_pending) {
                    view->hover_line = hline;
                    view->hover_col = (uint32_t)hcol;
                    view->hover_off = off;
                    view->hover_pos = p->pos;
                }
            }
            if (need_paint) {
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            }
            return false;
        }
        if (p->kind == WUI_TK_POINTER_MOTION && view->dragging) {
            view->drag_last_pos = p->pos;
            int top_edge = widget->bounds.y + view->pad_y;
            int bot_edge = widget->bounds.y + widget->bounds.height - view->pad_y;
            bool outside_y = (p->pos.y < top_edge || p->pos.y >= bot_edge);
            if (outside_y) {
                if (view->drag_autoscroll_due_ms == 0u) {
                    view->drag_autoscroll_due_ms = ev->time_ms
                        ? ev->time_ms + WSAP_DRAG_AUTOSCROLL_MS : 0u;
                }
            } else {
                view->drag_autoscroll_due_ms = 0u;
            }
            wui_tk_vec2i clamped = p->pos;
            if (clamped.y < top_edge) clamped.y = top_edge;
            if (clamped.y >= bot_edge && bot_edge > top_edge) clamped.y = bot_edge - 1;
            uint64_t off = offset_from_pos(view, clamped);
            update_drag_selection(view, off);
            if (!outside_y) {
                wsap_editor_view_scroll_to_caret(view);
            }
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        }
        if (p->kind == WUI_TK_POINTER_RELEASE && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
            view->dragging = false;
            view->drag_mode = 0u;
            view->drag_autoscroll_due_ms = 0u;
            wui_tk_text_select_release(&view->popup_sel);
            return true;
        }
        return false;
    }
    case WUI_TK_EVENT_KEY: {
        const wui_tk_key_event *k = &ev->data.key;
        if (!k->pressed) {
            if (view->ctrl_link_active &&
                (k->key == WUI_TK_UI_KEY_LCTRL || k->key == WUI_TK_UI_KEY_RCTRL ||
                 k->key == WUI_TK_UI_KEY_LSUPER || k->key == WUI_TK_UI_KEY_RSUPER)) {
                view->ctrl_link_active = false;
                view->ctrl_link_start = 0u;
                view->ctrl_link_end = 0u;
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            }
            return false;
        }
        view->cursor_blink_on = true;
        bool accel = (k->mods & (WUI_TK_UI_MOD_CTRL | WUI_TK_UI_MOD_SUPER)) != 0u;
        bool alt = (k->mods & WUI_TK_UI_MOD_ALT) != 0u;
        if (wsap_editor_view_popup_is_interactive(view)) {
            if (!accel && !alt) {
                if (k->key == WUI_TK_UI_KEY_UP) {
                    wsap_editor_view_popup_move(view, -1);
                    return true;
                }
                if (k->key == WUI_TK_UI_KEY_DOWN) {
                    wsap_editor_view_popup_move(view, 1);
                    return true;
                }
                if (k->key == WUI_TK_UI_KEY_PAGE_UP) {
                    wsap_editor_view_popup_move(view, -(int)WSAP_POPUP_LIST_MAX_VIS + 2);
                    return true;
                }
                if (k->key == WUI_TK_UI_KEY_PAGE_DOWN) {
                    wsap_editor_view_popup_move(view, (int)WSAP_POPUP_LIST_MAX_VIS - 2);
                    return true;
                }
                if (k->key == WUI_TK_UI_KEY_HOME) {
                    wsap_editor_view_popup_move(view, INT_MIN);
                    return true;
                }
                if (k->key == WUI_TK_UI_KEY_END) {
                    wsap_editor_view_popup_move(view, INT_MAX);
                    return true;
                }
                if (k->key == WUI_TK_UI_KEY_ENTER || k->key == WUI_TK_UI_KEY_TAB) {
                    (void)wsap_editor_view_popup_accept(view, false);
                    return true;
                }
                if (k->key == WUI_TK_UI_KEY_ESCAPE) {
                    wsap_editor_view_popup_dismiss(view);
                    return true;
                }
                if (k->key == WUI_TK_UI_KEY_BACKSPACE && !view->read_only) {
                    bool handled = false;
                    if (apply_backspace_pair(view)) {
                        if (view->on_change) view->on_change(view->cb_ud, view);
                        handled = true;
                    } else if (view->on_key && view->on_key(view->cb_ud, view, k)) {
                        if (wui_tk_widget_is_destroyed(widget)) return true;
                        handled = true;
                    }
                    if (handled) {
                        if (view->popup_mode == WSAP_POPUP_COMPLETIONS) {
                            popup_refilter_items(view, false);
                        } else {
                            wsap_editor_view_popup_dismiss(view);
                        }
                        wsap_editor_view_scroll_to_caret(view);
                        notify_caret_line_if_changed(view);
                        wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                        return true;
                    }
                }
            } else if (k->key == WUI_TK_UI_KEY_ESCAPE) {
                wsap_editor_view_popup_dismiss(view);
                return true;
            }
        }
        if (view->popup_visible && view->popup_has_sel) {
            if (accel && (k->text == 'c' || k->text == 'C' || k->text == 3u)) {
                return view->on_key ? view->on_key(view->cb_ud, view, k) : false;
            }
            if (accel && (k->text == 'a' || k->text == 'A' || k->text == 1u)) {
                wui_tk_text_select_all(&view->popup_sel, strlen(view->popup_combined));
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                return true;
            }
            if (k->key == WUI_TK_UI_KEY_ESCAPE) {
                view->popup_visible = false;
                clear_popup_anchor(view);
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                return true;
            }
        }
        if (!is_modifier_key(k->key)) {
            view->hover_pending = false;
            view->hover_has_sent = false;
            view->blame_hover_pending = false;
            if (view->ctrl_link_active) {
                view->ctrl_link_active = false;
                view->ctrl_link_start = 0u;
                view->ctrl_link_end = 0u;
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            }
            wsap_editor_view_dismiss_hover(view);
        }
        if (view->vim && view->vim->enabled && !view->read_only) {
            enum wsap_vim_special_key vkey = WSAP_VIM_KEY_NONE;
            if (k->key == WUI_TK_UI_KEY_ESCAPE) vkey = WSAP_VIM_KEY_ESC;
            else if (k->key == WUI_TK_UI_KEY_ENTER) vkey = WSAP_VIM_KEY_ENTER;
            else if (k->key == WUI_TK_UI_KEY_BACKSPACE) vkey = WSAP_VIM_KEY_BACKSPACE;
            uint32_t vcp = k->text;
            if (vcp < 0x20u && k->keycode >= 0x20u && k->keycode <= 0x10FFFFu) {
                vcp = k->keycode;
            }
            if (accel && vcp >= 1u && vcp <= 26u) {
                vcp = vcp - 1u + 'a';
            }
            if (vkey != WSAP_VIM_KEY_NONE || (accel && vcp != 0u)) {
                if (dispatch_vim_key(view, vcp, vkey, accel, alt)) {
                    return true;
                }
            }
        }
        if (!view->read_only && !accel && !alt && k->key == WUI_TK_UI_KEY_ENTER) {
            if (apply_smart_enter(view)) {
                wsap_editor_view_popup_dismiss(view);
                if (view->on_change) view->on_change(view->cb_ud, view);
                wsap_editor_view_scroll_to_caret(view);
                notify_caret_line_if_changed(view);
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                return true;
            }
        }
        if (!view->read_only && !accel && !alt && k->key == WUI_TK_UI_KEY_BACKSPACE) {
            if (apply_backspace_pair(view)) {
                if (view->on_change) view->on_change(view->cb_ud, view);
                wsap_editor_view_scroll_to_caret(view);
                notify_caret_line_if_changed(view);
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                return true;
            }
        }
        if (view->on_key && view->on_key(view->cb_ud, view, k)) {
            if (wui_tk_widget_is_destroyed(widget)) return true;
            wsap_editor_view_scroll_to_caret(view);
            notify_caret_line_if_changed(view);
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        }
        return false;
    }
    case WUI_TK_EVENT_TEXT:
        if (view->vim && view->vim->enabled && view->vim->mode != WSAP_VIM_INSERT &&
            !view->read_only && ev->data.text.data && ev->data.text.len > 0u) {
            if (ev->data.text.len == 1u && (unsigned char)ev->data.text.data[0] < 0x20u) {
                return false;
            }
            const unsigned char *s = (const unsigned char *)ev->data.text.data;
            size_t len = ev->data.text.len;
            size_t i = 0u;
            while (i < len && view->vim->mode != WSAP_VIM_INSERT) {
                uint32_t cp = s[i];
                size_t step = 1u;
                if ((cp & 0xE0u) == 0xC0u && i + 1u < len) {
                    cp = ((cp & 0x1Fu) << 6) | (s[i + 1u] & 0x3Fu);
                    step = 2u;
                } else if ((cp & 0xF0u) == 0xE0u && i + 2u < len) {
                    cp = ((cp & 0x0Fu) << 12) | ((s[i + 1u] & 0x3Fu) << 6) | (s[i + 2u] & 0x3Fu);
                    step = 3u;
                } else if ((cp & 0xF8u) == 0xF0u && i + 3u < len) {
                    cp = ((cp & 0x07u) << 18) | ((s[i + 1u] & 0x3Fu) << 12) |
                         ((s[i + 2u] & 0x3Fu) << 6) | (s[i + 3u] & 0x3Fu);
                    step = 4u;
                }
                dispatch_vim_key(view, cp, WSAP_VIM_KEY_NONE, false, false);
                if (wui_tk_widget_is_destroyed(widget)) return true;
                i += step;
            }
            if (i < len && view->vim->mode == WSAP_VIM_INSERT) {
                uint64_t rev_before = editor_document_revision(view->doc);
                wsap_edit_insert(&view->cursors, view->doc,
                                 ev->data.text.data + i, len - i);
                if (editor_document_revision(view->doc) != rev_before && view->on_change) {
                    view->on_change(view->cb_ud, view);
                }
                wsap_editor_view_scroll_to_caret(view);
                notify_caret_line_if_changed(view);
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            }
            return true;
        }
        if (!view->read_only && ev->data.text.data && ev->data.text.len > 0u) {
            /* Ignore ASCII control characters delivered alongside Ctrl combos. */
            if (ev->data.text.len == 1u && (unsigned char)ev->data.text.data[0] < 0x20u) {
                return false;
            }
            view->hover_pending = false;
            view->hover_has_sent = false;
            view->blame_hover_pending = false;
            view->ctrl_link_active = false;
            view->ctrl_link_start = 0u;
            view->ctrl_link_end = 0u;
            if (view->popup_mode == WSAP_POPUP_TEXT) {
                view->popup_visible = false;
                clear_popup_anchor(view);
            }
            bool single_ascii = (ev->data.text.len == 1u && (unsigned char)ev->data.text.data[0] < 0x80u);
            char typed = single_ascii ? ev->data.text.data[0] : '\0';
            uint64_t rev_before = editor_document_revision(view->doc);
            if (!(single_ascii && apply_auto_close_char(view, typed))) {
                wsap_edit_insert(&view->cursors, view->doc, ev->data.text.data, ev->data.text.len);
            }
            if (editor_document_revision(view->doc) != rev_before && view->on_change) {
                view->on_change(view->cb_ud, view);
            }
            if (view->popup_mode == WSAP_POPUP_COMPLETIONS && view->popup_visible) {
                popup_refilter_items(view, false);
            }
            if (single_ascii && view->cursors.count == 1u) {
                maybe_trigger_completion(view, typed, view->cursors.items[0].head);
            } else if (view->popup_mode != WSAP_POPUP_COMPLETIONS) {
                wsap_editor_view_popup_dismiss(view);
            }
            wsap_editor_view_scroll_to_caret(view);
            notify_caret_line_if_changed(view);
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        }
        return false;
    case WUI_TK_EVENT_PASTE:
        if (!view->read_only && ev->data.text.data && ev->data.text.len > 0u) {
            view->hover_pending = false;
            view->hover_has_sent = false;
            view->blame_hover_pending = false;
            view->ctrl_link_active = false;
            view->ctrl_link_start = 0u;
            view->ctrl_link_end = 0u;
            wsap_editor_view_popup_dismiss(view);
            view->popup_visible = false;
            clear_popup_anchor(view);
            editor_document_break_undo(view->doc);
            wsap_edit_insert(&view->cursors, view->doc, ev->data.text.data, ev->data.text.len);
            if (view->on_change) view->on_change(view->cb_ud, view);
            wsap_editor_view_scroll_to_caret(view);
            notify_caret_line_if_changed(view);
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        }
        return false;
    default:
        return false;
    }
}

static uint64_t editor_tick(wui_tk_widget *widget, uint64_t now_ms)
{
    wsap_editor_view *view = WUI_TK_CONTAINER_OF(widget, wsap_editor_view, widget);
    if (view->next_blink_ms == 0u || now_ms >= view->next_blink_ms) {
        view->cursor_blink_on = !view->cursor_blink_on;
        view->next_blink_ms = now_ms + 530u;
        wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    }
    if (view->hover_pending && !view->hover_has_sent) {
        if (view->hover_due_ms == 0u) {
            view->hover_due_ms = now_ms + WSAP_HOVER_DWELL_MS;
        } else if (now_ms >= view->hover_due_ms) {
            view->hover_pending = false;
            view->hover_has_sent = true;
            char diag_buf[sizeof(view->popup_diag)];
            uint8_t diag_sev = EDITOR_SEVERITY_HINT;
            if (collect_diagnostics_at(view, view->hover_off, diag_buf, sizeof(diag_buf),
                                       &diag_sev, NULL, NULL)) {
                uint64_t ws = 0u, we = 0u;
                bool on_word = word_bounds_at(view, view->hover_off, &ws, &we);
                snprintf(view->popup_diag, sizeof(view->popup_diag), "%s", diag_buf);
                view->popup_diag_severity = diag_sev;
                view->popup_title[0] = '\0';
                view->popup_body[0] = '\0';
                rebuild_popup_combined(view);
                view->popup_visible = true;
                view->popup_is_hover = true;
                view->popup_has_anchor = true;
                view->popup_anchor_line = view->hover_line;
                view->popup_anchor_off = on_word ? ws : view->hover_off;
                view->popup_hl_start = on_word ? ws : 0u;
                view->popup_hl_end = on_word ? we : 0u;
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            }
            if (view->on_hover_request) {
                view->on_hover_request(view->cb_ud, view,
                                       view->hover_line, view->hover_col,
                                       view->hover_off,
                                       view->hover_word_start, view->hover_word_end);
            }
        }
    }
    if (view->blame_hover_pending) {
        if (view->blame_hover_due_ms == 0u) {
            view->blame_hover_due_ms = now_ms + WSAP_BLAME_HOVER_DWELL_MS;
        } else if (now_ms >= view->blame_hover_due_ms) {
            uint32_t bline = view->blame_hover_line;
            view->blame_hover_pending = false;
            open_blame_hover_popup(view, bline);
        }
    }
    if (view->dragging && view->doc) {
        int top_edge = widget->bounds.y + view->pad_y;
        int bot_edge = widget->bounds.y + widget->bounds.height - view->pad_y;
        int step = 0;
        if (view->drag_last_pos.y < top_edge) {
            int over = top_edge - view->drag_last_pos.y;
            step = -(1 + over / 24);
            if (step < -4) step = -4;
        } else if (view->drag_last_pos.y >= bot_edge) {
            int over = view->drag_last_pos.y - bot_edge;
            step = 1 + over / 24;
            if (step > 4) step = 4;
        }
        if (step != 0) {
            if (view->drag_autoscroll_due_ms == 0u) {
                view->drag_autoscroll_due_ms = now_ms + WSAP_DRAG_AUTOSCROLL_MS;
            } else if (now_ms >= view->drag_autoscroll_due_ms) {
                view->drag_autoscroll_due_ms = now_ms + WSAP_DRAG_AUTOSCROLL_MS;
                scroll_step_visual_rows(view, step);
                wui_tk_vec2i clamped = view->drag_last_pos;
                clamped.y = step < 0 ? top_edge : (bot_edge > top_edge ? bot_edge - 1 : top_edge);
                update_drag_selection(view, offset_from_pos(view, clamped));
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            }
        } else {
            view->drag_autoscroll_due_ms = 0u;
        }
    }
    notify_caret_line_if_changed(view);
    uint64_t next = view->next_blink_ms;
    if (view->hover_pending && view->hover_due_ms > 0u &&
        (next == 0u || view->hover_due_ms < next)) {
        next = view->hover_due_ms;
    }
    if (view->blame_hover_pending && view->blame_hover_due_ms > 0u &&
        (next == 0u || view->blame_hover_due_ms < next)) {
        next = view->blame_hover_due_ms;
    }
    if (view->dragging && view->drag_autoscroll_due_ms > 0u &&
        (next == 0u || view->drag_autoscroll_due_ms < next)) {
        next = view->drag_autoscroll_due_ms;
    }
    return next;
}

static wui_tk_cursor editor_cursor_cb(const wui_tk_widget *widget, wui_tk_vec2i pos)
{
    const wsap_editor_view *view = WUI_TK_CONTAINER_OF((wui_tk_widget *)widget,
                                                       wsap_editor_view, widget);
    wui_tk_vec2i lpos = { pos.x - widget->bounds.x, pos.y - widget->bounds.y };
    if (view->vbar_dragging || view->hbar_dragging || view->minimap_dragging ||
        (view->vbar_visible && wui_tk_rect2i_contains(view->vbar_track_rect, lpos)) ||
        (view->hbar_visible && wui_tk_rect2i_contains(view->hbar_track_rect, lpos)) ||
        (view->minimap_visible && wui_tk_rect2i_contains(view->minimap_rect, lpos))) {
        return WUI_TK_CURSOR_ARROW;
    }
    if (is_over_blame_link(view, lpos) ||
        (view->blame_inline_valid && wui_tk_rect2i_contains(view->blame_inline_rect, lpos))) {
        return WUI_TK_CURSOR_HAND;
    }
    if ((view->sticky_count > 0u && lpos.y >= 0 && lpos.y < view->sticky_height_px - 1) ||
        (view->lightbulb_visible && wui_tk_rect2i_contains(view->lightbulb_rect, lpos))) {
        return WUI_TK_CURSOR_HAND;
    }
    if ((wsap_editor_view_popup_is_interactive(view) ||
         (view->popup_visible && view->debug_hover_active)) &&
        view->popup_rect_valid &&
        wui_tk_rect2i_contains(view->popup_rect, lpos)) {
        return WUI_TK_CURSOR_HAND;
    }
    if (view->popup_visible && view->popup_rect_valid &&
        wui_tk_rect2i_contains(view->popup_rect, lpos)) {
        return WUI_TK_CURSOR_TEXT_INPUT;
    }
    if (pos.x - widget->bounds.x < view->gutter_w || view->ctrl_link_active) {
        return WUI_TK_CURSOR_HAND;
    }
    return WUI_TK_CURSOR_TEXT_INPUT;
}

static const wui_tk_widget_ops WSAP_EDITOR_VIEW_OPS = {
    .name = "wsap_editor_view",
    .layout_px = editor_layout,
    .event_px = editor_event,
    .tick = editor_tick,
    .paint_px = editor_paint,
    .cursor_px = editor_cursor_cb,
    .clip_children = true,
};

bool wsap_editor_view_init(wsap_editor_view *view,
                           struct editor_document *doc,
                           bool take_ownership,
                           const wsap_theme *theme,
                           wui_tk_font_session *fonts,
                           int font_size_px)
{
    if (!view) {
        return false;
    }
    memset(view, 0, sizeof(*view));
    if (doc) {
        view->doc = doc;
        view->owns_doc = take_ownership;
    } else {
        view->doc = editor_document_create();
        if (!view->doc) {
            return false;
        }
        view->owns_doc = true;
    }
    if (!wsap_cursors_init(&view->cursors)) {
        if (view->owns_doc) editor_document_destroy(view->doc);
        return false;
    }
    view->folds = editor_folds_create();
    view->diagnostics = editor_diagnostics_create();
    wsap_breakpoints_init(&view->breakpoints);
    wsap_inlay_hints_init(&view->inlay_hints);
    wsap_diff_hunks_init(&view->diff_hunks);
    wsap_blame_init(&view->blame);
    wsap_snippets_init(&view->snippets);
    editor_document_set_snippets(view->doc, &view->snippets);
    wsap_kill_ring_init(&view->kill_ring);

    const char *path = editor_document_path(view->doc);
    char first_line[256] = { 0 };
    struct editor_line li;
    const struct editor_text *txt = editor_document_text(view->doc);
    if (editor_text_line(txt, 0u, &li) && li.length > 0u) {
        size_t n = li.length < sizeof(first_line) - 1u ? (size_t)li.length : sizeof(first_line) - 1u;
        editor_text_copy(txt, li.start, n, first_line);
        first_line[n] = '\0';
    }
    view->syntax = wsap_syntax_create(wsap_lang_detect(path, first_line));
    view->parsed_revision = UINT64_MAX;
    view->minimap_cache_rev = UINT64_MAX;
    view->show_minimap = true;
    view->sticky_hover_idx = -1;
    view->gutter_hover_line = -1;
    view->theme = theme ? theme : wsap_theme_at(0);
    view->fonts = fonts;
    view->font_size_px = font_size_px > 0 ? font_size_px : 14;
    view->tab_size = 4u;
    view->soft_tabs = true;
    view->line_numbers = 1u;
    view->show_inlay_hints = true;
    view->inline_blame_enabled = true;
    view->cursor_blink_on = true;
    wui_tk_widget_init(&view->widget, &WSAP_EDITOR_VIEW_OPS, view);
    update_metrics(view);
    view->gutter_w = compute_gutter_layout(view).gutter_w;

    wui_tk_widget_set_focusable(&view->widget, true);
    wui_tk_widget_set_class(&view->widget, "wsap-editor");
    wsap_editor_view_reparse(view, true);
    return true;
}

void wsap_editor_view_destroy(wsap_editor_view *view)
{
    if (!view) {
        return;
    }
    wui_tk_widget_destroy(&view->widget);
    wsap_syntax_destroy(view->syntax);
    editor_folds_destroy(view->folds);
    editor_diagnostics_destroy(view->diagnostics);
    wsap_cursors_free(&view->cursors);
    wsap_breakpoints_free(&view->breakpoints);
    wsap_inlay_hints_free(&view->inlay_hints);
    wsap_diff_hunks_free(&view->diff_hunks);
    wsap_blame_free(&view->blame);
    editor_document_set_snippets(view->doc, NULL);
    wsap_snippets_free(&view->snippets);
    wsap_kill_ring_free(&view->kill_ring);
    popup_clear_interactive(view);
    free(view->fold_candidates);
    free(view->doc_highlights);
    free(view->minimap_bands);
    free(view->vim);
    free(view->search_matches);
    if (view->owns_doc) {
        editor_document_destroy(view->doc);
    }
    memset(view, 0, sizeof(*view));
}

void wsap_editor_view_set_theme(wsap_editor_view *view, const wsap_theme *theme)
{
    if (!view) return;
    view->theme = theme ? theme : wsap_theme_at(0);
    wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

void wsap_editor_view_set_font_size(wsap_editor_view *view, int font_size_px)
{
    if (!view) return;
    view->font_size_px = (font_size_px >= 8 && font_size_px <= 48) ? font_size_px : 14;
    update_metrics(view);
    view->gutter_w = compute_gutter_layout(view).gutter_w;
    wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

void wsap_editor_view_set_lang(wsap_editor_view *view, enum wsap_lang lang)
{
    if (!view || !view->syntax) return;
    wsap_syntax_set_lang(view->syntax, lang);
    wsap_editor_view_reparse(view, true);
    wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

void wsap_editor_view_reparse(wsap_editor_view *view, bool force)
{
    if (!view || !view->doc || !view->syntax) return;
    uint64_t rev = editor_document_revision(view->doc);
    if (!force && view->parsed_revision == rev) {
        return;
    }
    size_t len = 0u;
    char *all = editor_text_dup(editor_document_text(view->doc), &len);
    if (all) {
        wsap_syntax_parse(view->syntax, all, len);
        free(all);
    }
    view->parsed_revision = rev;
    view->minimap_cache_rev = UINT64_MAX;
}

void wsap_editor_view_set_matches(wsap_editor_view *view,
                                  const struct wsap_search_match *matches,
                                  size_t count,
                                  size_t active_index)
{
    if (!view) return;
    free(view->search_matches);
    view->search_matches = NULL;
    view->search_match_count = 0u;
    view->search_active_index = 0u;
    if (matches && count > 0u) {
        view->search_matches = malloc(count * sizeof(*matches));
        if (view->search_matches) {
            memcpy(view->search_matches, matches, count * sizeof(*matches));
            view->search_match_count = count;
            view->search_active_index = active_index < count ? active_index : 0u;
        }
    }
    wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

void wsap_editor_view_set_doc_highlights(wsap_editor_view *view,
                                         const struct wsap_doc_highlight *ranges,
                                         size_t count, uint64_t revision)
{
    if (!view) return;
    free(view->doc_highlights);
    view->doc_highlights = NULL;
    view->doc_highlight_count = 0u;
    view->doc_highlights_rev = revision;
    if (ranges && count > 0u) {
        view->doc_highlights = malloc(count * sizeof(*ranges));
        if (view->doc_highlights) {
            size_t kept = 0u;
            for (size_t i = 0u; i < count; i++) {
                if (ranges[i].end > ranges[i].start) {
                    view->doc_highlights[kept++] = ranges[i];
                }
            }
            if (kept == 0u) {
                free(view->doc_highlights);
                view->doc_highlights = NULL;
            } else {
                view->doc_highlight_count = kept;
            }
        }
    }
    wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

void wsap_editor_view_clear_doc_highlights(wsap_editor_view *view)
{
    if (!view) return;
    free(view->doc_highlights);
    view->doc_highlights = NULL;
    view->doc_highlight_count = 0u;
    view->doc_highlights_rev = UINT64_MAX;
    view->doc_highlight_req_id = 0;
    view->doc_highlight_req_rev = 0u;
    view->doc_highlight_req_off = 0u;
    view->doc_highlight_client_id = 0u;
    view->doc_highlight_seen_off = 0u;
    view->doc_highlight_seen_rev = 0u;
    view->doc_highlight_due_ms = 0u;
    view->doc_highlight_seen_valid = false;
    view->doc_highlight_due_valid = false;
    wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

uint32_t wsap_editor_view_page_lines(const wsap_editor_view *view)
{
    if (!view || view->line_h <= 0 || view->widget.bounds.height <= 2 * view->pad_y) {
        return 20u;
    }
    int n = (view->widget.bounds.height - 2 * view->pad_y) / view->line_h;
    return n > 1 ? (uint32_t)n : 1u;
}

void wsap_editor_view_scroll_to_caret(wsap_editor_view *view)
{
    if (!view || !view->doc) return;
    const struct wsap_cursor *pc = wsap_cursors_primary_const(&view->cursors);
    const struct editor_text *txt = editor_document_text(view->doc);
    uint32_t total_lines = editor_text_line_count(txt);
    uint32_t line = 0u;
    uint64_t bcol = 0u;
    if (!pc || !editor_text_locate(txt, pc->head, &line, &bcol)) {
        return;
    }
    int page = (int)wsap_editor_view_page_lines(view);
    uint32_t tab_sz = view->tab_size > 0u ? view->tab_size : 4u;
    int wrap_w = view->soft_wrap ? editor_wrap_width_px(view, view->widget.bounds.width) : 0;

    uint32_t cur_line = (uint32_t)(view->scroll_y_lines > 0 ? view->scroll_y_lines : 0);
    uint32_t cur_sub = (view->soft_wrap && view->scroll_y_subrow > 0)
        ? (uint32_t)view->scroll_y_subrow : 0u;
    uint32_t caret_sub = 0u;
    struct editor_line li;
    char *bytes = read_line_copy(txt, line, &li);
    if (view->soft_wrap && bytes) {
        caret_sub = line_byte_to_wrap_subrow(view, line, bytes, li.length, bcol, wrap_w, tab_sz);
    }

    int scroll_vrow = (int)doc_pos_to_visual_row_wrap(
        view, txt, cur_line, cur_sub, total_lines, wrap_w, tab_sz);
    int caret_vrow = (int)doc_pos_to_visual_row_wrap(
        view, txt, line, caret_sub, total_lines, wrap_w, tab_sz);
    int new_vrow = scroll_vrow;
    if (caret_vrow < scroll_vrow) {
        new_vrow = caret_vrow;
    } else if (caret_vrow >= scroll_vrow + page - 1) {
        new_vrow = caret_vrow - page + 2;
        if (new_vrow < 0) new_vrow = 0;
    }
    if (new_vrow != scroll_vrow) {
        uint32_t nl = 0u, ns = 0u;
        visual_row_to_doc_pos_wrap(view, txt, (uint32_t)new_vrow, total_lines,
                                   wrap_w, tab_sz, &nl, &ns);
        view->scroll_y_lines = (int)nl;
        view->scroll_y_subrow = view->soft_wrap ? (int)ns : 0;
    }

    if (view->soft_wrap) {
        view->scroll_x_px = 0;
    } else if (bytes) {
        struct wsap_inlay_hint raw_hints[WSAP_MAX_LINE_HINTS];
        struct span_inlay_hint sh[WSAP_MAX_LINE_HINTS];
        size_t nsh = collect_span_inlay_hints(view, line, 0u, li.length, true, raw_hints, sh);
        int caret_x = line_byte_to_x_px_h(view, bytes, li.length, NULL, 0u,
                                          bcol, tab_sz, sh, nsh, bcol < li.length);
        struct gutter_layout gl = compute_gutter_layout(view);
        int avail = view->widget.bounds.width -
                    view->minimap_rect.width -
                    gl.text_x0 - editor_px(view, 18);
        if (avail > 20) {
            if (caret_x < view->scroll_x_px) {
                view->scroll_x_px = caret_x;
            } else if (caret_x > view->scroll_x_px + avail) {
                view->scroll_x_px = caret_x - avail;
            }
        }
    }
    free(bytes);
}

bool wsap_editor_view_toggle_fold(wsap_editor_view *view, uint32_t line)
{
    if (!view || !view->folds || !view->syntax) {
        return false;
    }
    size_t n = editor_folds_count(view->folds);
    for (size_t i = 0u; i < n; i++) {
        struct editor_fold_range r;
        if (editor_folds_get(view->folds, i, &r) && r.start_line == line) {
            /* Rebuild folds excluding this start_line. */
            struct editor_folds *next = editor_folds_create();
            if (!next) return false;
            for (size_t j = 0u; j < n; j++) {
                if (j == i) continue;
                struct editor_fold_range keep;
                if (editor_folds_get(view->folds, j, &keep)) {
                    editor_folds_add(next, keep.start_line, keep.end_line, keep.label);
                }
            }
            editor_folds_destroy(view->folds);
            view->folds = next;
            view->cached_wrap_rows_valid = false;
            wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        }
    }
    uint32_t cand_end = 0u;
    if (has_fold_candidate_starting(view, line, &cand_end)) {
        editor_folds_add(view->folds, line, cand_end, "...");
        editor_folds_normalize(view->folds);
        view->cached_wrap_rows_valid = false;
        wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
        return true;
    }
    wsap_editor_view_reparse(view, false);
    struct wsap_syntax_fold sf[512];
    size_t nf = wsap_syntax_folds(view->syntax, sf, sizeof(sf) / sizeof(sf[0]));
    for (size_t i = 0u; i < nf; i++) {
        if (sf[i].start_line == line && sf[i].end_line > sf[i].start_line) {
            editor_folds_add(view->folds, sf[i].start_line, sf[i].end_line, "...");
            editor_folds_normalize(view->folds);
            view->cached_wrap_rows_valid = false;
            wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        }
    }
    return false;
}

void wsap_editor_view_fold_at_level(wsap_editor_view *view, uint32_t min_depth)
{
    if (!view || !view->folds || !view->syntax) return;
    wsap_editor_view_reparse(view, false);
    editor_folds_clear(view->folds);
    struct wsap_syntax_fold sf[512];
    size_t nf = wsap_syntax_folds(view->syntax, sf, sizeof(sf) / sizeof(sf[0]));
    for (size_t i = 0u; i < nf; i++) {
        if (sf[i].depth >= min_depth && sf[i].end_line > sf[i].start_line) {
            editor_folds_add(view->folds, sf[i].start_line, sf[i].end_line, "...");
        }
    }
    editor_folds_normalize(view->folds);
    view->cached_wrap_rows_valid = false;
    wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

void wsap_editor_view_unfold_all(wsap_editor_view *view)
{
    if (!view || !view->folds) return;
    editor_folds_clear(view->folds);
    view->cached_wrap_rows_valid = false;
    wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

char *wsap_editor_view_copy_selection(const wsap_editor_view *view)
{
    if (!view) return NULL;
    size_t ps = 0u, pe = 0u;
    if (view->popup_visible && view->popup_has_sel &&
        wui_tk_text_select_range(&view->popup_sel, &ps, &pe)) {
        size_t plen = strlen(view->popup_combined);
        if (ps > plen) ps = plen;
        if (pe > plen) pe = plen;
        if (pe > ps) {
            char *out = malloc(pe - ps + 1u);
            if (!out) return NULL;
            memcpy(out, view->popup_combined + ps, pe - ps);
            out[pe - ps] = '\0';
            return out;
        }
    }
    if (!view->doc) return NULL;
    const struct editor_text *txt = editor_document_text(view->doc);
    size_t total = 0u;
    for (size_t i = 0u; i < view->cursors.count; i++) {
        uint64_t s = wsap_cursor_start(view->cursors.items[i]);
        uint64_t e = wsap_cursor_end(view->cursors.items[i]);
        if (e > s) total += (size_t)(e - s) + 1u;
    }
    if (total == 0u) return NULL;
    char *out = malloc(total + 1u);
    if (!out) return NULL;
    size_t off = 0u;
    bool first = true;
    for (size_t i = 0u; i < view->cursors.count; i++) {
        uint64_t s = wsap_cursor_start(view->cursors.items[i]);
        uint64_t e = wsap_cursor_end(view->cursors.items[i]);
        if (e <= s) continue;
        if (!first) out[off++] = '\n';
        first = false;
        editor_text_copy(txt, s, e - s, out + off);
        off += (size_t)(e - s);
    }
    out[off] = '\0';
    return out;
}

char *wsap_editor_view_cut_selection(wsap_editor_view *view)
{
    if (!view || !view->doc || view->read_only) return NULL;
    char *copied = wsap_editor_view_copy_selection(view);
    if (!copied) return NULL;
    editor_document_break_undo(view->doc);
    wsap_edit_insert(&view->cursors, view->doc, "", 0u);
    if (view->on_change) view->on_change(view->cb_ud, view);
    wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    return copied;
}

void wsap_editor_view_set_popup(wsap_editor_view *view,
                                const char *title,
                                const char *body,
                                bool visible)
{
    if (!view) return;
    popup_clear_interactive(view);
    snprintf(view->popup_title, sizeof(view->popup_title), "%s", title ? title : "");
    snprintf(view->popup_body, sizeof(view->popup_body), "%s", body ? body : "");
    view->popup_visible = visible;
    view->hover_pending = false;
    clear_popup_anchor(view);
    rebuild_popup_combined(view);
    wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

void wsap_editor_view_set_hover_popup(wsap_editor_view *view,
                                      const char *title,
                                      const char *body,
                                      uint32_t line,
                                      uint32_t col,
                                      uint64_t word_start,
                                      uint64_t word_end,
                                      bool visible)
{
    if (!view) return;
    if (!visible || ((!title || !title[0]) && (!body || !body[0]))) {
        wsap_editor_view_dismiss_hover(view);
        return;
    }
    if (view->popup_mode != WSAP_POPUP_TEXT) {
        return;
    }
    uint64_t anchor_off = 0u;
    if (word_end > word_start) {
        anchor_off = word_start;
    } else if (view->doc) {
        struct editor_line li;
        if (editor_text_line(editor_document_text(view->doc), line, &li)) {
            anchor_off = li.start + (col <= li.length ? col : li.length);
        }
    }
    uint64_t diag_off = (view->hover_off >= word_start && view->hover_off <= word_end &&
                         word_end > word_start)
        ? view->hover_off
        : anchor_off;
    char diag_buf[sizeof(view->popup_diag)];
    uint8_t diag_sev = EDITOR_SEVERITY_HINT;
    if (collect_diagnostics_at(view, diag_off, diag_buf, sizeof(diag_buf),
                               &diag_sev, NULL, NULL)) {
        snprintf(view->popup_diag, sizeof(view->popup_diag), "%s", diag_buf);
        view->popup_diag_severity = diag_sev;
    } else {
        view->popup_diag[0] = '\0';
        view->popup_diag_severity = EDITOR_SEVERITY_HINT;
    }
    snprintf(view->popup_title, sizeof(view->popup_title), "%s", title ? title : "");
    snprintf(view->popup_body, sizeof(view->popup_body), "%s", body ? body : "");
    rebuild_popup_combined(view);
    view->hover_pending = false;
    view->popup_visible = true;
    view->popup_is_hover = true;
    view->popup_has_anchor = true;
    view->popup_anchor_line = line;
    view->popup_anchor_off = anchor_off;
    view->popup_hl_start = word_start;
    view->popup_hl_end = word_end;
    wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

void wsap_editor_view_dismiss_hover(wsap_editor_view *view)
{
    if (!view) return;
    view->hover_pending = false;
    view->blame_hover_pending = false;
    if (view->popup_is_hover && view->popup_mode == WSAP_POPUP_TEXT) {
        bool was_visible = view->popup_visible || view->popup_hl_end > view->popup_hl_start;
        view->popup_visible = false;
        clear_popup_anchor(view);
        if (was_visible) {
            wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
        }
    }
}

void wsap_editor_view_show_items(struct wsap_editor_view *ev,
                                 enum wsap_popup_mode mode,
                                 const struct wsap_popup_item *items,
                                 size_t count,
                                 wsap_popup_accept_cb on_accept, void *ud)
{
    if (!ev) return;
    if (mode == WSAP_POPUP_TEXT || !items || count == 0u) {
        wsap_editor_view_popup_dismiss(ev);
        return;
    }
    struct wsap_popup_item *copy = malloc(count * sizeof(*copy));
    size_t *filt = malloc(count * sizeof(*filt));
    if (!copy || !filt) {
        free(copy);
        free(filt);
        return;
    }
    memcpy(copy, items, count * sizeof(*copy));

    popup_clear_interactive(ev);
    clear_popup_anchor(ev);
    ev->hover_pending = false;
    ev->blame_hover_pending = false;
    ev->popup_items = copy;
    ev->popup_item_count = count;
    ev->popup_filtered = filt;
    ev->popup_filtered_count = 0u;
    ev->popup_mode = mode;
    ev->popup_on_accept = on_accept;
    ev->popup_accept_ud = ud;
    ev->popup_visible = true;
    ev->popup_is_hover = false;

    const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
    uint64_t head = pc ? pc->head : 0u;
    uint32_t pline = 0u;
    if (ev->doc) {
        (void)editor_text_locate(editor_document_text(ev->doc), head, &pline, NULL);
    }
    ev->popup_has_anchor = true;
    ev->popup_anchor_line = pline;
    ev->popup_anchor_off = head;

    if (mode == WSAP_POPUP_COMPLETIONS && ev->doc) {
        const struct editor_text *txt = editor_document_text(ev->doc);
        uint64_t anchor = head;
        while (anchor > 0u) {
            char c = '\0';
            editor_text_copy(txt, anchor - 1u, 1u, &c);
            if (!is_ident_ascii((unsigned char)c)) {
                break;
            }
            anchor--;
        }
        ev->popup_filter_anchor = anchor;
        ev->popup_filter_anchor_valid = true;
        ev->popup_anchor_off = anchor;
    }
    popup_refilter_items(ev, true);
    wui_tk_widget_invalidate_flags(&ev->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

bool wsap_editor_view_popup_is_interactive(const struct wsap_editor_view *ev)
{
    return ev && ev->popup_visible && ev->popup_mode != WSAP_POPUP_TEXT &&
           ev->popup_filtered_count > 0u && ev->popup_items && ev->popup_filtered;
}

void wsap_editor_view_popup_move(struct wsap_editor_view *ev, int delta)
{
    if (!wsap_editor_view_popup_is_interactive(ev)) return;
    size_t count = ev->popup_filtered_count;
    if (delta == INT_MIN) {
        ev->popup_selected = 0u;
    } else if (delta == INT_MAX) {
        ev->popup_selected = count - 1u;
    } else {
        int64_t next = (int64_t)ev->popup_selected + (int64_t)delta;
        if (next < 0) next = 0;
        if ((size_t)next >= count) next = (int64_t)(count - 1u);
        ev->popup_selected = (size_t)next;
    }
    ev->popup_hover_valid = false;
    popup_ensure_selected_visible(ev);
    wui_tk_widget_invalidate_flags(&ev->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

bool wsap_editor_view_popup_accept(struct wsap_editor_view *ev, bool replace_word)
{
    if (!wsap_editor_view_popup_is_interactive(ev)) return false;
    struct wsap_popup_item chosen = ev->popup_items[ev->popup_filtered[ev->popup_selected]];
    enum wsap_popup_mode mode = ev->popup_mode;
    wsap_popup_accept_cb cb = ev->popup_on_accept;
    void *ud = ev->popup_accept_ud;
    wsap_editor_view_popup_dismiss(ev);
    if (!cb) return false;
    cb(ud, mode, &chosen, replace_word);
    return true;
}

void wsap_editor_view_popup_dismiss(struct wsap_editor_view *ev)
{
    if (!ev) return;
    bool was_open = (ev->popup_mode != WSAP_POPUP_TEXT) || ev->popup_items != NULL;
    popup_clear_interactive(ev);
    if (was_open) {
        ev->popup_visible = false;
        clear_popup_anchor(ev);
        wui_tk_widget_invalidate_flags(&ev->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    }
}

void wsap_editor_view_set_completion_trigger_cb(struct wsap_editor_view *ev,
                                                wsap_popup_trigger_cb cb,
                                                void *ud)
{
    if (!ev) return;
    ev->on_completion_trigger = cb;
    ev->completion_trigger_ud = ud;
}

void wsap_editor_view_set_code_action_cb(struct wsap_editor_view *ev,
                                         wsap_code_action_click_cb cb,
                                         void *ud)
{
    if (!ev) return;
    ev->on_code_action_click = cb;
    ev->code_action_ud = ud;
}

void wsap_editor_view_set_has_code_actions(struct wsap_editor_view *ev,
                                           bool has_actions)
{
    if (!ev) return;
    if (ev->has_code_actions != has_actions) {
        ev->has_code_actions = has_actions;
        wui_tk_widget_invalidate_flags(&ev->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    }
}

void wsap_editor_view_set_fold_candidates(struct wsap_editor_view *ev,
                                          const struct wsap_fold_candidate *cands,
                                          size_t count)
{
    if (!ev) return;
    free(ev->fold_candidates);
    ev->fold_candidates = NULL;
    ev->fold_candidate_count = 0u;
    if (cands && count > 0u) {
        struct wsap_fold_candidate *copy = malloc(count * sizeof(*copy));
        if (copy) {
            size_t out = 0u;
            for (size_t i = 0u; i < count; i++) {
                if (cands[i].end_line <= cands[i].start_line) {
                    continue;
                }
                bool dup = false;
                for (size_t j = 0u; j < out; j++) {
                    if (copy[j].start_line == cands[i].start_line) {
                        if (cands[i].end_line > copy[j].end_line) {
                            copy[j].end_line = cands[i].end_line;
                        }
                        dup = true;
                        break;
                    }
                }
                if (!dup) {
                    copy[out++] = cands[i];
                }
            }
            if (out > 0u) {
                ev->fold_candidates = copy;
                ev->fold_candidate_count = out;
            } else {
                free(copy);
            }
        }
    }
    wui_tk_widget_invalidate_flags(&ev->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

void wsap_editor_view_set_show_minimap(struct wsap_editor_view *ev, bool show)
{
    if (!ev) return;
    if (ev->show_minimap != show) {
        ev->show_minimap = show;
        ev->cached_wrap_rows_valid = false;
        if (!show) {
            ev->minimap_visible = false;
            ev->minimap_hover = false;
            ev->minimap_dragging = false;
            ev->minimap_rect = (wui_tk_rect2i){ 0 };
        }
        wui_tk_widget_invalidate_flags(&ev->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    }
}

bool wsap_editor_view_show_minimap(const struct wsap_editor_view *ev)
{
    return ev ? ev->show_minimap : false;
}

void wsap_editor_view_set_vim_enabled(struct wsap_editor_view *ev, bool enabled)
{
    if (!ev) return;
    bool was_enabled = ev->vim && ev->vim->enabled;
    if (was_enabled == enabled) {
        return;
    }
    if (enabled) {
        ensure_vim_state(ev);
        wsap_vim_set_enabled(ev->vim, true);
    } else if (ev->vim) {
        wsap_vim_set_enabled(ev->vim, false);
    }
    wui_tk_widget_invalidate_flags(&ev->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

void wsap_editor_view_set_vim_cmd_cb(struct wsap_editor_view *ev,
                                     wsap_vim_cmd_cb cb, void *ud)
{
    if (!ev) return;
    ev->on_vim_cmd = cb;
    ev->vim_cmd_ud = ud;
}

const char *wsap_editor_view_vim_status(const struct wsap_editor_view *ev)
{
    if (!ev || !ev->vim) {
        return "";
    }
    return wsap_vim_status_label(ev->vim);
}

void wsap_editor_view_insert_text(struct wsap_editor_view *ev,
                                  const char *utf8, size_t len)
{
    if (!ev || !ev->doc || ev->read_only || !utf8 || len == 0u) {
        return;
    }
    ev->hover_pending = false;
    ev->hover_has_sent = false;
    ev->blame_hover_pending = false;
    ev->ctrl_link_active = false;
    ev->ctrl_link_start = 0u;
    ev->ctrl_link_end = 0u;
    wsap_editor_view_popup_dismiss(ev);
    ev->popup_visible = false;
    clear_popup_anchor(ev);
    editor_document_break_undo(ev->doc);
    uint64_t rev_before = editor_document_revision(ev->doc);
    wsap_edit_insert(&ev->cursors, ev->doc, utf8, len);
    if (editor_document_revision(ev->doc) != rev_before && ev->on_change) {
        ev->on_change(ev->cb_ud, ev);
    }
    wsap_editor_view_scroll_to_caret(ev);
    notify_caret_line_if_changed(ev);
    wui_tk_widget_invalidate_flags(&ev->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

void wsap_editor_view_show_debug_hover(struct wsap_editor_view *ev,
                                       const char *expr, const char *value,
                                       bool expandable)
{
    if (!ev || !ev->doc) {
        return;
    }
    uint32_t anchor_line = ev->popup_has_anchor ? ev->popup_anchor_line : ev->hover_line;
    uint64_t anchor_off = ev->popup_has_anchor ? ev->popup_anchor_off : ev->hover_off;
    uint64_t hl_s = ev->popup_has_anchor ? ev->popup_hl_start : ev->hover_word_start;
    uint64_t hl_e = ev->popup_has_anchor ? ev->popup_hl_end : ev->hover_word_end;
    if (!ev->popup_has_anchor && !ev->hover_has_sent && !ev->hover_pending) {
        const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
        anchor_off = pc ? pc->head : 0u;
        editor_text_locate(editor_document_text(ev->doc), anchor_off, &anchor_line, NULL);
        hl_s = 0u;
        hl_e = 0u;
    }
    ev->hover_pending = false;
    ev->blame_hover_pending = false;
    popup_clear_interactive(ev);
    clear_popup_anchor(ev);

    snprintf(ev->debug_hover_expr, sizeof(ev->debug_hover_expr), "%s", expr ? expr : "");
    snprintf(ev->debug_hover_value, sizeof(ev->debug_hover_value), "%s", value ? value : "");
    snprintf(ev->popup_title, sizeof(ev->popup_title), "%s", ev->debug_hover_expr);
    snprintf(ev->popup_body, sizeof(ev->popup_body), "%s", ev->debug_hover_value);
    rebuild_popup_combined(ev);
    ev->debug_hover_active = true;
    ev->debug_hover_expandable = expandable;
    ev->debug_hover_expanded = false;
    ev->debug_hover_selected = 0;
    ev->popup_visible = true;
    ev->popup_is_hover = true;
    ev->popup_has_anchor = true;
    ev->popup_anchor_line = anchor_line;
    ev->popup_anchor_off = anchor_off;
    ev->popup_hl_start = hl_s;
    ev->popup_hl_end = hl_e;
    wui_tk_widget_invalidate_flags(&ev->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

void wsap_editor_view_debug_hover_move(struct wsap_editor_view *ev, int delta)
{
    if (!ev || !ev->popup_visible || !ev->debug_hover_active) {
        return;
    }
    struct debug_hover_row rows[WSAP_DEBUG_HOVER_MAX_ROWS];
    int row_count = debug_hover_build_rows(ev, rows);
    if (row_count <= 0) {
        return;
    }
    int next = ev->debug_hover_selected;
    if (delta == INT_MIN) {
        next = 0;
    } else if (delta == INT_MAX) {
        next = row_count - 1;
    } else {
        int64_t sum = (int64_t)next + (int64_t)delta;
        if (sum < 0) next = 0;
        else if (sum >= row_count) next = row_count - 1;
        else next = (int)sum;
    }
    if (next != ev->debug_hover_selected) {
        ev->debug_hover_selected = next;
        wui_tk_widget_invalidate_flags(&ev->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    }
}

void wsap_editor_view_debug_hover_expand(struct wsap_editor_view *ev,
                                         bool expand)
{
    if (!ev || !ev->popup_visible || !ev->debug_hover_active ||
        !ev->debug_hover_expandable) {
        return;
    }
    if (ev->debug_hover_expanded == expand) {
        return;
    }
    ev->debug_hover_expanded = expand;
    if (!expand) {
        ev->debug_hover_selected = 0;
    }
    wui_tk_widget_invalidate_flags(&ev->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}
