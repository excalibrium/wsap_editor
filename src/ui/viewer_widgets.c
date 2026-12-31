#define _POSIX_C_SOURCE 200809L

#include "ui/viewer_widgets.h"
#include "ui/icons/raster.h"
#include "ui/text_fit.h"
#include "ide/settings.h"
#include "editor/file.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <wui_tk/color.h>
#include <wui_tk/custom.h>
#include <wui_tk/scene.h>

#define WSAP_GIT_MAX_LANES 16u
#define WSAP_GIT_MAX_EDGES 4u
#define WSAP_IMG_BAR_H 28
#define WSAP_TABLE_BAR_H 24
#define WSAP_GIT_HEADER_H 26
#define WSAP_NB_HEADER_H 34
#define WSAP_MAX_MD_LIST_DEPTH 8

/* -------------------------------------------------------------------------
 * Shared helpers
 * ------------------------------------------------------------------------- */

static wui_tk_rect2f pixel_rect(int x, int y, int width, int height)
{
    return (wui_tk_rect2f){ (float)x, (float)y, (float)width, (float)height };
}

static const wsap_theme *resolve_theme(const wsap_theme *theme)
{
    return theme ? theme : wsap_theme_at(0);
}

static char *dup_cstr(const char *s)
{
    if (!s) {
        return NULL;
    }
    return strdup(s);
}

static const char *path_basename(const char *path)
{
    if (!path || !path[0]) {
        return "";
    }
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static int clamp_i32(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static wui_tk_vec2f grid_scroll_delta(const wui_tk_custom_event *event, float width, float height)
{
    float lines = event->raw->data.pointer.notches ? 3.0f : 1.0f;
    return wui_tk_scroll_delta(event, wui_tk_vec2f_make(width * lines, height * lines));
}

/* Keep the first visible cell separate so a long grid retains subpixel motion. */
static bool grid_scroll(int *first, float *inset, int stride, size_t count,
                        float viewport, double delta)
{
    if (stride <= 0 || !isfinite(delta)) return false;
    double max_pos = (double)INT_MAX * stride;
    double limit = (double)count * stride - fmaxf(viewport, 1.0f);
    if (limit > max_pos) limit = max_pos;
    double position = (double)*first * stride + *inset + delta;
    if (!isfinite(position)) return false;
    position = fmax(0.0, fmin(limit, position));
    int next = (int)(position / stride);
    float partial = (float)(position - (double)next * stride);
    if (*first == next && *inset == partial) return false;
    *first = next;
    *inset = partial;
    return true;
}

static void grid_reveal(int *first, float *inset, int stride, size_t count,
                        float viewport, size_t focus)
{
    double start = ((double)focus - *first) * stride - *inset;
    double end = start + stride;
    double delta = start < 0.0 ? start : fmax(0.0, end - fmaxf(viewport, (float)stride));
    grid_scroll(first, inset, stride, count, viewport, delta);
}

/* A snapped cell edge can fall just before its logical coordinate. */
static int grid_index(const wui_tk_widget *widget, float pos, float origin, int stride)
{
    if (stride <= 0) return 0;
    double raw = ((double)pos - (double)origin) / (double)stride;
    if (!isfinite(raw)) return 0;
    raw = fmax((double)(INT_MIN + 1), fmin((double)(INT_MAX - 1), raw));
    int index = (int)raw;
    float next = origin + (float)((double)(index + 1) * stride);
    return index + (wui_tk_widget_px(widget, pos) >= wui_tk_widget_px(widget, next));
}

static float measure_text_w(const wui_tk_widget *widget, wui_tk_font_role role,
                            uint32_t weight, bool italic, float size, const char *s, size_t len)
{
    wui_tk_text_spec spec = { .role = role, .weight = weight, .italic = italic, .size = size };
    return wui_tk_widget_measure_text(widget, spec, wui_tk_str_from(s, len)).x;
}

static void draw_text(wui_tk_canvas *paint, wui_tk_rect2f box, const char *s, size_t len,
                      wui_tk_font_role role, uint32_t weight, bool italic, float size,
                      wui_tk_color color)
{
    wui_tk_text_spec spec = { .role = role, .weight = weight, .italic = italic, .size = size };
    wui_tk_canvas_text(paint, box, wui_tk_str_from(s, len), color, spec);
}

static void draw_centered_text(wui_tk_canvas *paint,
                               wui_tk_rect2f area,
                               const char *msg,
                               float size_px,
                               wui_tk_color color)
{
    if (!msg || !msg[0] || area.width <= 0 || area.height <= 0) {
        return;
    }
    size_t len = strlen(msg);
    float tw = measure_text_w(paint->pixels->widget, WUI_TK_FONT_REGULAR, 400u, false, size_px, msg, len);
    int lh = (int)(size_px * 1.4f + 0.5f);
    float x = area.x + (area.width - tw) / 2;
    float y = area.y + (area.height - lh) / 2;
    if (x < area.x + 8) x = area.x + 8;
    wui_tk_rect2f box = { x, y, area.width - (x - area.x), (float)lh };
    draw_text(paint, box, msg, len, WUI_TK_FONT_REGULAR, 400u, false,
              size_px, color);
}

static int document_page(int height)
{
    return wui_tk_max_i32(1, (int)((int64_t)height * 4 / 5));
}

static bool focus_on_press(wui_tk_widget *widget, const wui_tk_ui_event *ev)
{
    if (ev->kind != WUI_TK_EVENT_POINTER || ev->data.pointer.kind != WUI_TK_POINTER_PRESS ||
        ev->data.pointer.button != WUI_TK_POINTER_BUTTON_PRIMARY) return false;
    wui_tk_widget_focus(widget);
    return true;
}

static bool document_scrollbar_event(wsap_scrollbar *bar, wui_tk_widget *widget,
                                     const wui_tk_ui_event *ev, int *position, float *remainder)
{
    double offset = *position;
    if (!wsap_scrollbar_event(bar, widget, ev, &offset)) return false;
    if (offset != *position) {
        *position = (int)round(offset);
        *remainder = 0;
    }
    return true;
}

static bool grid_scrollbar_event(wsap_scrollbar *bar, wui_tk_widget *widget,
                                 const wui_tk_ui_event *ev, int *first, float *inset,
                                 int stride, size_t count, float viewport)
{
    double current = (double)*first * stride + *inset;
    double offset = current;
    if (!wsap_scrollbar_event(bar, widget, ev, &offset)) return false;
    if (offset != current) grid_scroll(first, inset, stride, count, viewport, offset - current);
    return true;
}

static size_t trim_trailing_newlines(const char *s, size_t len)
{
    while (len > 0u && (s[len - 1u] == '\n' || s[len - 1u] == '\r')) {
        len--;
    }
    return len;
}

static void draw_text_lines(wui_tk_canvas *paint,
                            int x,
                            int y,
                            int max_w,
                            const char *text,
                            size_t len,
                            wui_tk_font_role role,
                            uint32_t weight,
                            float size_px,
                            int line_h,
                            wui_tk_color color,
                            int clip_y0,
                            int clip_y1)
{
    if (!text || max_w <= 0 || line_h <= 0) {
        return;
    }
    size_t pos = 0u;
    int cy = y;
    while (pos <= len) {
        size_t nl = pos;
        while (nl < len && text[nl] != '\n') {
            nl++;
        }
        size_t seg_len = nl - pos;
        if (seg_len > 0u && text[pos + seg_len - 1u] == '\r') {
            seg_len--;
        }
        if (paint && seg_len > 0u && cy + line_h >= clip_y0 && cy <= clip_y1) {
            wui_tk_rect2f lr = pixel_rect(x, cy, max_w, line_h);
            draw_text(paint, lr, text + pos, seg_len,
                      role, weight, false, size_px, color);
        }
        cy += line_h;
        if (nl >= len) {
            break;
        }
        pos = nl + 1u;
    }
}

static int count_text_lines(const char *text, size_t len)
{
    if (!text || len == 0u) {
        return 1;
    }
    int lines = 1;
    for (size_t i = 0u; i < len; i++) {
        if (text[i] == '\n') {
            lines++;
        }
    }
    return lines;
}

/* -------------------------------------------------------------------------
 * Shared Markdown block & inline-span renderer (used by md_view & notebook)
 * ------------------------------------------------------------------------- */

typedef struct md_run_style {
    wui_tk_font_role role;
    uint32_t weight;
    bool italic;
    wui_tk_color color;
    bool is_code;
    bool is_link;
} md_run_style;

static md_run_style md_base_style(const wsap_theme *th,
                                  wui_tk_font_role role,
                                  uint32_t weight,
                                  bool italic,
                                  wui_tk_color color)
{
    (void)th;
    return (md_run_style){
        .role = role,
        .weight = weight,
        .italic = italic,
        .color = color,
    };
}

static md_run_style md_span_style(const wsap_theme *th,
                                  md_run_style base,
                                  unsigned styles)
{
    md_run_style st = base;
    if (styles & WSAP_MD_SPAN_BOLD) {
        st.role = WUI_TK_FONT_BOLD;
        st.weight = 700u;
        st.color = th->fg;
    }
    if (styles & WSAP_MD_SPAN_ITALIC) {
        st.italic = true;
    }
    if (styles & WSAP_MD_SPAN_CODE) {
        st.role = WUI_TK_FONT_MONO;
        st.weight = 400u;
        st.italic = false;
        st.color = th->tok[4].a ? th->tok[4] : th->accent;
        st.is_code = true;
    }
    if (styles & WSAP_MD_SPAN_LINK) {
        st.color = th->accent;
        st.is_link = true;
    }
    return st;
}

/* Renders or measures one inline segment, wrapping at word boundaries. */
static void flow_md_segment(wui_tk_canvas *paint,
                            const wui_tk_widget *widget,
                            const wsap_theme *th,
                            const char *text,
                            size_t len,
                            md_run_style st,
                            float size_px,
                            int line_h,
                            int x0,
                            int max_w,
                            int *cur_x,
                            int *cur_y,
                            int clip_y0,
                            int clip_y1)
{
    float draw_size = st.is_code ? fmaxf(10.0f, size_px * 0.90f) : size_px;
    int code_pad = st.is_code ? 4 : 0;
    int max_x = x0 + max_w;
    size_t i = 0u;

    while (i < len) {
        if (text[i] == '\n') {
            *cur_x = x0;
            *cur_y += line_h;
            i++;
            continue;
        }

        /* Group either contiguous whitespace or one non-whitespace word. */
        bool is_ws = (text[i] == ' ' || text[i] == '\t');
        size_t j = i;
        while (j < len && text[j] != '\n') {
            bool w = (text[j] == ' ' || text[j] == '\t');
            if (w != is_ws) {
                break;
            }
            j++;
        }
        size_t tlen = j - i;
        float tw = measure_text_w(widget, st.role, st.weight, st.italic, draw_size, text + i, tlen);
        int adv = (int)ceilf(tw) + (is_ws ? 0 : code_pad * 2);

        if (!is_ws && *cur_x > x0 && *cur_x + adv > max_x) {
            *cur_x = x0;
            *cur_y += line_h;
        }
        /* Skip leading spaces after a soft wrap so wrapped lines align left. */
        if (is_ws && *cur_x == x0) {
            i = j;
            continue;
        }

        if (paint && *cur_y + line_h >= clip_y0 && *cur_y <= clip_y1) {
            int draw_x = *cur_x;
            int text_w = (int)ceilf(tw);
            if (text_w < 1) text_w = 1;
            int avail_w = max_x - draw_x;
            if (avail_w > 0) {
                if (st.is_code && !is_ws) {
                    int pill_w = text_w + code_pad * 2;
                    if (pill_w > avail_w) pill_w = avail_w;
                    int pill_h = wui_tk_max_i32(1, line_h - 4);
                    int pill_y = *cur_y + (line_h - pill_h) / 2;
                    wui_tk_rect2f pill = pixel_rect(draw_x, pill_y, pill_w, pill_h);
                    wui_tk_canvas_rounded_rect(paint, pill, 3, th->panel);
                    draw_x += code_pad;
                    avail_w -= code_pad * 2;
                }
                if (avail_w > 0) {
                    int draw_w = text_w < avail_w ? text_w : avail_w;
                    wui_tk_rect2f tr = pixel_rect(draw_x, *cur_y, draw_w + 2, line_h);
                    draw_text(paint, tr, text + i, tlen,
                              st.role, st.weight, st.italic,
                              draw_size, st.color);
                    if (st.is_link && !is_ws) {
                        wui_tk_rect2f ul = pixel_rect(draw_x, *cur_y + line_h - 3, draw_w, 1);
                        wui_tk_canvas_rect(paint, ul, wui_tk_color_scale_alpha(th->accent, 0.72f));
                    }
                }
            }
        }
        *cur_x += adv;
        i = j;
    }
}

/* Lays out and optionally paints a Markdown block's text + inline spans.
 * Returns the height in logical pixels. */
static int flow_md_block_inline(wui_tk_canvas *paint,
                                const wui_tk_widget *widget,
                                const wsap_theme *th,
                                const wsap_md_block *blk,
                                md_run_style base,
                                float size_px,
                                int line_h,
                                int x0,
                                int y0,
                                int max_w,
                                int clip_y0,
                                int clip_y1)
{
    if (!blk || !blk->text || max_w <= 0) {
        return line_h;
    }
    size_t len = strlen(blk->text);
    if (len == 0u) {
        return line_h;
    }
    int cur_x = x0;
    int cur_y = y0;
    size_t pos = 0u;

    for (size_t s = 0u; s < blk->span_count; s++) {
        const wsap_md_span *sp = &blk->spans[s];
        if (sp->start > len) {
            continue;
        }
        size_t sstart = sp->start;
        size_t slen = sp->length;
        if (slen > len - sstart) {
            slen = len - sstart;
        }
        if (sstart > pos) {
            flow_md_segment(paint, widget, th, blk->text + pos, sstart - pos,
                            base, size_px, line_h, x0, max_w, &cur_x, &cur_y,
                            clip_y0, clip_y1);
            pos = sstart;
        }
        if (sstart == pos && slen > 0u) {
            md_run_style sst = md_span_style(th, base, sp->styles);
            flow_md_segment(paint, widget, th, blk->text + sstart, slen,
                            sst, size_px, line_h, x0, max_w, &cur_x, &cur_y,
                            clip_y0, clip_y1);
            pos = sstart + slen;
        }
    }
    if (pos < len) {
        flow_md_segment(paint, widget, th, blk->text + pos, len - pos,
                        base, size_px, line_h, x0, max_w, &cur_x, &cur_y,
                        clip_y0, clip_y1);
    }
    return (cur_y - y0) + line_h;
}

static size_t split_md_table_cells(const char *row, const char **starts, size_t *lens, size_t max_cols)
{
    size_t cols = 0u;
    while (row && cols < max_cols) {
        const char *end = strchr(row, '\n');
        starts[cols] = row;
        lens[cols] = end ? (size_t)(end - row) : strlen(row);
        cols++;
        row = end ? end + 1 : NULL;
    }
    return cols;
}

/* Lays out and optionally paints all blocks of doc inside [x0, x0 + content_w].
 * Returns the content height in logical pixels starting from y_origin. */
static int layout_md_doc(wui_tk_canvas *paint,
                         const wui_tk_widget *widget,
                         const wsap_theme *th,
                         const wsap_md_doc *doc,
                         float base_px,
                         int x0,
                         int y_origin,
                         int content_w,
                         int clip_y0,
                         int clip_y1)
{
    if (!doc || content_w < 40) {
        return 0;
    }
    int base_lh = (int)ceilf(base_px * 1.55f);
    int y = y_origin;
    bool prev_was_quote = false;
    bool prev_was_list = false;

    static const float h_scale[7] = { 1.0f, 1.85f, 1.50f, 1.28f, 1.12f, 1.00f, 0.92f };

    size_t i = 0u;
    while (i < doc->block_count) {
        const wsap_md_block *blk = &doc->blocks[i];

        if (blk->kind != WSAP_MD_LIST_ITEM) {
            prev_was_list = false;
        }
        if (blk->kind != WSAP_MD_QUOTE) {
            prev_was_quote = false;
        }

        switch (blk->kind) {
        case WSAP_MD_HEADING: {
            int lvl = clamp_i32((int)blk->level, 1, 6);
            float hsz = fmaxf(12.0f, base_px * h_scale[lvl]);
            int hlh = (int)ceilf(hsz * 1.32f);
            int top_gap = (i == 0u) ? 0 : (int)(base_px * (lvl <= 2 ? 1.25f : 0.90f));
            y = wui_tk_sat_i32((int64_t)y + top_gap);
            wui_tk_color hcol = (lvl == 6) ? th->fg_muted : th->fg;
            md_run_style hst = md_base_style(th, WUI_TK_FONT_BOLD, 700u, false, hcol);
            int bh = flow_md_block_inline(paint, widget, th, blk, hst, hsz, hlh,
                                          x0, y, content_w, clip_y0, clip_y1);
            y = wui_tk_sat_i32((int64_t)y + bh);
            if (lvl <= 2) {
                y = wui_tk_sat_i32((int64_t)y + 5);
                if (paint && y >= clip_y0 && y <= clip_y1) {
                    wui_tk_canvas_rect(paint, pixel_rect(x0, y, content_w, 1),
                                       wui_tk_color_scale_alpha(th->border, 0.70f));
                }
                y = wui_tk_sat_i32((int64_t)y + (int)(base_px * 0.70f));
            } else {
                y = wui_tk_sat_i32((int64_t)y + (int)(base_px * 0.45f));
            }
            i++;
            break;
        }
        case WSAP_MD_PARAGRAPH: {
            md_run_style pst = md_base_style(th, WUI_TK_FONT_REGULAR, 400u, false, th->fg);
            int bh = flow_md_block_inline(paint, widget, th, blk, pst, base_px, base_lh,
                                          x0, y, content_w, clip_y0, clip_y1);
            y = wui_tk_sat_i32((int64_t)y + bh + (int)(base_px * 0.72f));
            i++;
            break;
        }
        case WSAP_MD_CODE_BLOCK: {
            const char *txt = blk->text ? blk->text : "";
            size_t tlen = trim_trailing_newlines(txt, strlen(txt));
            float csz = fmaxf(10.0f, base_px * 0.92f);
            int clh = (int)ceilf(csz * 1.48f);
            int lines = count_text_lines(txt, tlen);
            bool has_lang = (blk->lang && blk->lang[0]);
            int pad_x = 14;
            int pad_y = 12;
            int lang_h = has_lang ? (int)(csz * 1.15f) : 0;
            int code_h = wui_tk_sat_i32((int64_t)lines * clh);
            int block_h = wui_tk_sat_i32((int64_t)pad_y * 2 + lang_h + code_h);
            if (paint && (int64_t)y + block_h >= clip_y0 && y <= clip_y1) {
                wui_tk_rect2f bg = pixel_rect(x0, y, content_w, block_h);
                wui_tk_canvas_rounded_rect(paint, bg, 6, th->panel);
                if (has_lang) {
                    float lsz = fmaxf(10.0f, base_px * 0.76f);
                    size_t llen = strlen(blk->lang);
                    float lw = measure_text_w(widget, WUI_TK_FONT_MONO, 400u, false, lsz,
                                              blk->lang, llen);
                    int lx = x0 + content_w - pad_x - (int)ceilf(lw);
                    if (lx < x0 + pad_x) lx = x0 + pad_x;
                    draw_text(paint,
                              pixel_rect(lx, y + 6, (int)ceilf(lw) + 4, (int)ceilf(lsz * 1.3f)),
                              blk->lang, llen, WUI_TK_FONT_MONO, 400u, false,
                              lsz, th->fg_muted);
                }
                wui_tk_canvas_push_clip(paint, pixel_rect(x0 + pad_x, y + pad_y + lang_h,
                                                           content_w - pad_x * 2, code_h));
                draw_text_lines(paint, x0 + pad_x, y + pad_y + lang_h,
                                content_w - pad_x * 2, txt, tlen,
                                WUI_TK_FONT_MONO, 400u, csz, clh, th->fg,
                                clip_y0, clip_y1);
                wui_tk_canvas_pop_clip(paint);
            }
            y = wui_tk_sat_i32((int64_t)y + block_h + (int)(base_px * 0.80f));
            i++;
            break;
        }
        case WSAP_MD_QUOTE: {
            int pad_top = prev_was_quote ? 2 : 4;
            int bar_y0 = y;
            y = wui_tk_sat_i32((int64_t)y + pad_top);
            md_run_style qst = md_base_style(th, WUI_TK_FONT_REGULAR, 400u, false, th->fg_muted);
            int qx = x0 + 16;
            int qw = content_w - 16;
            int bh = flow_md_block_inline(paint, widget, th, blk, qst, base_px, base_lh,
                                          qx, y, qw > 20 ? qw : 20, clip_y0, clip_y1);
            y = wui_tk_sat_i32((int64_t)y + bh + 4);
            bool next_is_quote = (i + 1u < doc->block_count && doc->blocks[i + 1u].kind == WSAP_MD_QUOTE);
            if (!next_is_quote) {
                y = wui_tk_sat_i32((int64_t)y + (int)(base_px * 0.55f));
            }
            int bar_h = wui_tk_sat_i32((int64_t)y - bar_y0 - (next_is_quote ? 0 : (int)(base_px * 0.55f)));
            if (paint && (int64_t)bar_y0 + bar_h >= clip_y0 && bar_y0 <= clip_y1) {
                wui_tk_canvas_rect(paint, pixel_rect(x0 + 2, bar_y0, 3, bar_h), th->accent);
            }
            prev_was_quote = true;
            i++;
            break;
        }
        case WSAP_MD_LIST_ITEM: {
            int depth = clamp_i32((int)blk->level, 0, WSAP_MAX_MD_LIST_DEPTH - 1);
            int indent = 22 + depth * 20;
            if (!prev_was_list) {
                y = wui_tk_sat_i32((int64_t)y + 2);
            }
            if (blk->ordered) {
                char num[24];
                int nn = snprintf(num, sizeof(num), "%u.", (unsigned)blk->ordinal);
                if (paint && nn > 0 && (int64_t)y + base_lh >= clip_y0 && y <= clip_y1) {
                    float nw = measure_text_w(widget, WUI_TK_FONT_REGULAR, 400u, false,
                                              base_px, num, (size_t)nn);
                    int nx = x0 + indent - 8 - (int)ceilf(nw);
                    if (nx < x0) nx = x0;
                    draw_text(paint,
                              pixel_rect(nx, y, (int)ceilf(nw) + 4, base_lh),
                              num, (size_t)nn, WUI_TK_FONT_REGULAR, 400u, false,
                              base_px, th->fg_muted);
                }
            } else {
                if (paint && paint->pixels->scene && (int64_t)y + base_lh >= clip_y0 && y <= clip_y1) {
                    wui_tk_vec2f dot = { (float)(x0 + indent - 11), (float)((int64_t)y + base_lh / 2) };
                    int r = (depth == 0) ? 3 : 2;
                    wui_tk_color dc = (depth == 0) ? th->accent : th->fg_muted;
                    wui_tk_canvas_circle(paint, dot, (float)r, dc);
                }
            }
            md_run_style lst = md_base_style(th, WUI_TK_FONT_REGULAR, 400u, false, th->fg);
            int lw = content_w - indent;
            int bh = flow_md_block_inline(paint, widget, th, blk, lst, base_px, base_lh,
                                          x0 + indent, y, lw > 20 ? lw : 20, clip_y0, clip_y1);
            y = wui_tk_sat_i32((int64_t)y + bh + 4);
            bool next_is_list = (i + 1u < doc->block_count && doc->blocks[i + 1u].kind == WSAP_MD_LIST_ITEM);
            if (!next_is_list) {
                y = wui_tk_sat_i32((int64_t)y + (int)(base_px * 0.50f));
            }
            prev_was_list = true;
            i++;
            break;
        }
        case WSAP_MD_RULE: {
            y = wui_tk_sat_i32((int64_t)y + (int)(base_px * 0.70f));
            if (paint && y >= clip_y0 && y <= clip_y1) {
                wui_tk_canvas_rect(paint, pixel_rect(x0, y, content_w, 1), th->border);
            }
            y = wui_tk_sat_i32((int64_t)y + (int)(base_px * 0.90f));
            i++;
            break;
        }
        case WSAP_MD_TABLE_ROW: {
            size_t run_end = i;
            size_t max_cols = 1u;
            bool has_sep = false;
            const char *tmp_s[32];
            size_t tmp_l[32];
            while (run_end < doc->block_count && doc->blocks[run_end].kind == WSAP_MD_TABLE_ROW) {
                const wsap_md_block *rb = &doc->blocks[run_end];
                if (rb->is_table_separator) {
                    has_sep = true;
                } else {
                    size_t nc = split_md_table_cells(rb->text, tmp_s, tmp_l, 32u);
                    if (nc > max_cols) {
                        max_cols = nc;
                    }
                }
                run_end++;
            }
            if (max_cols > 12u) max_cols = 12u;
            int col_w = content_w / (int)max_cols;
            if (col_w < 60) col_w = 60;
            int row_h = (int)ceilf(base_px * 1.95f);
            int table_w = col_w * (int)max_cols;
            if (table_w > content_w) table_w = content_w;

            for (size_t r = i; r < run_end; r++) {
                const wsap_md_block *rb = &doc->blocks[r];
                if (rb->is_table_separator) {
                    continue;
                }
                bool is_hdr = (r == i && has_sep);
                if (paint && (int64_t)y + row_h >= clip_y0 && y <= clip_y1) {
                    if (is_hdr) {
                        wui_tk_canvas_rect(paint, pixel_rect(x0, y, table_w, row_h), th->panel);
                    }
                    size_t nc = split_md_table_cells(rb->text, tmp_s, tmp_l, max_cols);
                    for (size_t c = 0u; c < nc; c++) {
                        int cx = x0 + (int)c * col_w + 10;
                        int cw = col_w - 16;
                        if (cw > 0 && tmp_l[c] > 0u) {
                            wui_tk_canvas_push_clip(paint, pixel_rect(cx, y, cw, row_h));
                            int line_h = (int)ceilf(base_px * 1.2f);
                            int ty = y + (row_h - line_h) / 2;
                            draw_text(paint, pixel_rect(cx, ty, cw, line_h),
                                      tmp_s[c], tmp_l[c],
                                      is_hdr ? WUI_TK_FONT_BOLD : WUI_TK_FONT_REGULAR,
                                      is_hdr ? 700u : 400u, false,
                                      base_px * 0.94f, th->fg);
                            wui_tk_canvas_pop_clip(paint);
                        }
                    }
                    wui_tk_color rule_col = is_hdr ? th->border : wui_tk_color_scale_alpha(th->border, 0.45f);
                    wui_tk_canvas_rect(paint, pixel_rect(x0, y + row_h - 1, table_w, 1), rule_col);
                }
                y = wui_tk_sat_i32((int64_t)y + row_h);
            }
            y = wui_tk_sat_i32((int64_t)y + (int)(base_px * 0.80f));
            i = run_end;
            break;
        }
        }
    }
    return wui_tk_sat_i32((int64_t)y - y_origin);
}

/* -------------------------------------------------------------------------
 * 1. wsap_md_view
 * ------------------------------------------------------------------------- */

static int md_content_origin_x(wui_tk_rect2f bounds, int *out_w)
{
    int pad_x = 32;
    int avail = (int)bounds.width - pad_x * 2;
    if (avail < 120) {
        pad_x = 12;
        avail = (int)bounds.width - pad_x * 2;
    }
    int max_prose = 840;
    if (avail > max_prose) {
        *out_w = max_prose;
        return ((int)bounds.width - max_prose) / 2;
    }
    *out_w = avail > 40 ? avail : 40;
    return pad_x;
}

static void md_clamp_scroll(wsap_md_view *v, wui_tk_rect2f bounds)
{
    int max_scroll = v->content_h_px - (int)bounds.height;
    v->scroll_y_px = (int)wui_tk_scroll_clamp(v->scroll_y_px, max_scroll, &v->scroll_remainder);
}

static void md_measure_content(wsap_md_view *v, wui_tk_rect2f bounds)
{
    if (!v->doc.block_count || bounds.width <= 0) {
        v->content_h_px = 0;
        return;
    }
    const wsap_theme *th = resolve_theme(v->theme);
    int content_w = 0;
    int x0 = md_content_origin_x(bounds, &content_w);
    int h = layout_md_doc(NULL, &v->widget, th, &v->doc, v->font_size_px,
                          x0, 28, content_w, 0, 0);
    v->content_h_px = h + 56;
}

static void md_paint(const wui_tk_widget *widget, wui_tk_canvas *canvas)
{
    wsap_md_view *v = WUI_TK_CONTAINER_OF((wui_tk_widget *)widget, wsap_md_view, widget);
    const wsap_theme *th = resolve_theme(v->theme);
    wui_tk_rect2f bounds = canvas->bounds;
    wui_tk_canvas_rect(canvas, bounds, th->bg);
    if (bounds.width <= 0 || bounds.height <= 0) {
        return;
    }

    if (v->doc.block_count == 0u) {
        wsap_scrollbar_reset(&v->scrollbar, &v->widget);
        draw_centered_text(canvas, bounds, "Empty Markdown document",
                           v->font_size_px, th->fg_muted);
        return;
    }

    int content_w = 0;
    int x0 = md_content_origin_x(bounds, &content_w);
    wui_tk_canvas_push_clip(canvas, bounds);
    int h = layout_md_doc(canvas, &v->widget, th, &v->doc, v->font_size_px,
                          x0, 28 - v->scroll_y_px, content_w,
                          -64, (int)bounds.height + 64);
    v->content_h_px = h + 56;
    md_clamp_scroll(v, bounds);
    wsap_scrollbar_vertical(&v->scrollbar, canvas, th, bounds, v->content_h_px, v->scroll_y_px);
    wui_tk_canvas_pop_clip(canvas);
}

static void md_layout(wui_tk_widget *widget, wui_tk_rect2f bounds)
{
    wsap_md_view *v = WUI_TK_CONTAINER_OF(widget, wsap_md_view, widget);
    md_measure_content(v, bounds);
    if (bounds.width > 0 || !v->doc.block_count) md_clamp_scroll(v, bounds);
    wsap_scrollbar_layout_vertical(&v->scrollbar, widget, bounds, v->content_h_px, v->scroll_y_px);
}

static bool md_event(wui_tk_widget *widget, const wui_tk_custom_event *event)
{
    const wui_tk_ui_event *ev = event ? event->raw : NULL;
    wsap_md_view *v = WUI_TK_CONTAINER_OF(widget, wsap_md_view, widget);
    if (!ev) {
        return false;
    }
    bool pressed = focus_on_press(widget, ev);
    if (document_scrollbar_event(&v->scrollbar, widget, ev,
                                 &v->scroll_y_px, &v->scroll_remainder)) return true;
    if (ev->kind == WUI_TK_EVENT_POINTER) {
        const wui_tk_pointer_event *p = &ev->data.pointer;
        if (p->kind == WUI_TK_POINTER_SCROLL) {
            float dy = wui_tk_scroll_delta(event, wui_tk_vec2f_splat(48)).y;
            if (dy == 0.0f) return false;
            int delta = wui_tk_scroll_accumulate(&v->scroll_remainder, dy);
            wsap_md_view_scroll(v, delta);
            return true;
        }
        return pressed;
    }
    if (ev->kind == WUI_TK_EVENT_KEY && ev->data.key.pressed) {
        switch ((wui_tk_ui_key)ev->data.key.key) {
        case WUI_TK_UI_KEY_UP:
            wsap_md_view_scroll(v, -48);
            return true;
        case WUI_TK_UI_KEY_DOWN:
            wsap_md_view_scroll(v, 48);
            return true;
        case WUI_TK_UI_KEY_PAGE_UP:
        case WUI_TK_UI_KEY_PAGE_DOWN:
            wsap_md_view_scroll_page(v, ev->data.key.key == WUI_TK_UI_KEY_PAGE_DOWN);
            return true;
        case WUI_TK_UI_KEY_HOME:
            wsap_md_view_scroll_edge(v, false);
            return true;
        case WUI_TK_UI_KEY_END:
            wsap_md_view_scroll_edge(v, true);
            return true;
        default:
            break;
        }
    }
    return false;
}

static void md_destroy_cb(wui_tk_widget *widget)
{
    wsap_md_view *v = WUI_TK_CONTAINER_OF(widget, wsap_md_view, widget);
    wsap_md_free(&v->doc);
    free(v->source_path);
    v->source_path = NULL;
    v->content_h_px = 0;
}

static const wui_tk_widget_ops WSAP_MD_VIEW_OPS = {
    .name = "wsap_md_view",
    .layout = md_layout,
    .event = md_event,
    .destroy = md_destroy_cb,
    .paint = md_paint,
    .clip_children = true,
};

void wsap_md_view_init(wsap_md_view *v, const char *path, const char *src, size_t len,
                       const wsap_theme *theme, wui_tk_font_session *fonts, float font_size_px)
{
    if (!v) {
        return;
    }
    memset(v, 0, sizeof(*v));
    v->source_path = dup_cstr(path);
    v->theme = resolve_theme(theme);
    v->fonts = fonts;
    v->font_size_px = (isfinite(font_size_px) && font_size_px > 0.0f)
        ? font_size_px : WSAP_DEFAULT_BUFFER_FONT_SIZE;
    wsap_md_parse(src ? src : "", src ? len : 0u, &v->doc);
    wui_tk_widget_init(&v->widget, &WSAP_MD_VIEW_OPS, v);
    wui_tk_widget_set_focusable(&v->widget, true);
    wui_tk_widget_set_class(&v->widget, "wsap-md-view");
}

void wsap_md_view_set_source(wsap_md_view *v, const char *src, size_t len)
{
    if (!v) {
        return;
    }
    wsap_scrollbar_reset(&v->scrollbar, &v->widget);
    wsap_md_free(&v->doc);
    wsap_md_parse(src ? src : "", src ? len : 0u, &v->doc);
    md_layout(&v->widget, wui_tk_custom_bounds(&v->widget));
    wui_tk_widget_invalidate_flags(&v->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

void wsap_md_view_scroll(wsap_md_view *v, int delta_px)
{
    if (!v) {
        return;
    }
    wui_tk_rect2f bounds = wui_tk_custom_bounds(&v->widget);
    if (v->content_h_px == 0) {
        md_measure_content(v, bounds);
    }
    int before = v->scroll_y_px;
    v->scroll_y_px = wui_tk_sat_i32((int64_t)before + delta_px);
    md_clamp_scroll(v, bounds);
    if (v->scroll_y_px != before) {
        wui_tk_widget_invalidate_flags(&v->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    }
}

void wsap_md_view_scroll_page(wsap_md_view *v, bool down)
{
    if (!v) return;
    int page = document_page((int)wui_tk_custom_bounds(&v->widget).height);
    v->scroll_remainder = 0;
    wsap_md_view_scroll(v, down ? page : -page);
}

void wsap_md_view_scroll_edge(wsap_md_view *v, bool to_bottom)
{
    if (!v) {
        return;
    }
    v->scroll_remainder = 0.0f;
    if (to_bottom) {
        wui_tk_rect2f bounds = wui_tk_custom_bounds(&v->widget);
        md_measure_content(v, bounds);
        v->scroll_y_px = v->content_h_px;
        md_clamp_scroll(v, bounds);
    } else {
        v->scroll_y_px = 0;
    }
    wui_tk_widget_invalidate_flags(&v->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

void wsap_md_view_set_theme(wsap_md_view *v, const wsap_theme *theme)
{
    if (!v) {
        return;
    }
    v->theme = resolve_theme(theme);
    wui_tk_widget_invalidate_flags(&v->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

void wsap_md_view_destroy(wsap_md_view *v)
{
    if (!v) {
        return;
    }
    wui_tk_widget_destroy(&v->widget);
}

/* -------------------------------------------------------------------------
 * 2. wsap_img_view (caches converted premultiplied 0xAARRGGBB CPU pixels)
 * ------------------------------------------------------------------------- */

/* Converts straight RGBA8 bytes into premultiplied 0xAARRGGBB words required by
 * wui_tk_image_ref, caching the buffer across frames with a unique generation. */
static void img_cache_set(wsap_img_view *v)
{
    static uint64_t next_generation = 1;
    const struct wsap_image *img = &v->image;
    if (!img->rgba || img->width == 0u || img->height == 0u ||
        img->width > (uint32_t)INT32_MAX || img->height > (uint32_t)INT32_MAX) {
        return;
    }
    size_t px_count = (size_t)img->width * (size_t)img->height;
    if (img->height > 0u && px_count / img->height != img->width) {
        return;
    }
    if (px_count > SIZE_MAX / sizeof(uint32_t)) {
        return;
    }
    uint32_t *argb = malloc(px_count * sizeof(uint32_t));
    if (!argb) {
        return;
    }
    const uint8_t *rgba = img->rgba;
    bool has_transparency = false;
    for (size_t i = 0u; i < px_count; i++) {
        uint32_t r = rgba[i * 4u + 0u];
        uint32_t g = rgba[i * 4u + 1u];
        uint32_t b = rgba[i * 4u + 2u];
        uint32_t a = rgba[i * 4u + 3u];
        has_transparency |= a < 255u;
        if (a == 0u) {
            argb[i] = 0u;
        } else if (a == 255u) {
            argb[i] = (0xFFu << 24) | (r << 16) | (g << 8) | b;
        } else {
            uint32_t pr = (r * a + 127u) / 255u;
            uint32_t pg = (g * a + 127u) / 255u;
            uint32_t pb = (b * a + 127u) / 255u;
            argb[i] = (a << 24) | (pr << 16) | (pg << 8) | pb;
        }
    }
    v->argb = argb;
    v->has_transparency = has_transparency;
    v->generation = next_generation++;
}

static void draw_checkerboard(wui_tk_paint_context *paint,
                              wui_tk_rect2i area,
                              const wsap_theme *th)
{
    if (area.width <= 0 || area.height <= 0) {
        return;
    }
    wui_tk_color c0 = th->dark ? wui_tk_rgb(38, 41, 48) : wui_tk_rgb(232, 235, 240);
    wui_tk_color c1 = th->dark ? wui_tk_rgb(28, 30, 36) : wui_tk_rgb(252, 253, 255);
    wui_tk_paint_rect(paint, area, c0);
    int tile = wui_tk_max_i32(1, wui_tk_widget_px(paint->widget, 12));
    int rows = (area.height + tile - 1) / tile;
    int cols = (area.width + tile - 1) / tile;
    for (int r = 0; r < rows; r++) {
        int ty = area.y + r * tile;
        int th_px = (ty + tile > area.y + area.height) ? (area.y + area.height - ty) : tile;
        for (int c = (r & 1); c < cols; c += 2) {
            int tx = area.x + c * tile;
            int tw_px = (tx + tile > area.x + area.width) ? (area.x + area.width - tx) : tile;
            wui_tk_paint_rect(paint, (wui_tk_rect2i){ tx, ty, tw_px, th_px }, c1);
        }
    }
}

wui_tk_rect2i wsap_img_view_canvas_px(const wsap_img_view *v)
{
    if (!v) return (wui_tk_rect2i){ 0 };
    wui_tk_rect2i bounds = v->widget.bounds;
    int bar_h = wui_tk_widget_px(&v->widget, WSAP_IMG_BAR_H);
    if (bounds.height / 2 > bar_h) {
        bounds.height -= bar_h;
    }
    return (wui_tk_rect2i){ 0, 0, bounds.width, bounds.height };
}

static void img_fit_canvas(wsap_img_view *v)
{
    wui_tk_rect2i canvas = wsap_img_view_canvas_px(v);
    if (canvas.width <= 0 || canvas.height <= 0) return;
    uint32_t width = v->image.width, height = v->image.height;
    if ((!width || !height) && v->is_svg &&
        v->svg_info.width >= 1 && v->svg_info.width <= UINT32_MAX &&
        v->svg_info.height >= 1 && v->svg_info.height <= UINT32_MAX) {
        width = (uint32_t)v->svg_info.width;
        height = (uint32_t)v->svg_info.height;
    }
    wsap_image_view_fit_to_view(&v->view_state, width, height,
                                (uint32_t)canvas.width, (uint32_t)canvas.height);
}

static void img_layout(wui_tk_widget *widget, wui_tk_rect2i bounds)
{
    (void)bounds;
    wsap_img_view *v = WUI_TK_CONTAINER_OF(widget, wsap_img_view, widget);
    if (v->fit_to_view) img_fit_canvas(v);
}

bool wsap_img_view_apply_action(wsap_img_view *v, wsap_action_id action)
{
    if (!v) return false;
    switch (action) {
    case WSAP_ACT_IMAGE_VIEWER_FIT_TO_VIEW:
    case WSAP_ACT_IMAGE_VIEWER_RESET_ZOOM:
    case WSAP_ACT_IMAGE_VIEWER_ZOOM_TO_ACTUAL_SIZE:
        v->pan_x = v->pan_y = 0;
        if (action == WSAP_ACT_IMAGE_VIEWER_FIT_TO_VIEW) img_fit_canvas(v);
        else if (action == WSAP_ACT_IMAGE_VIEWER_RESET_ZOOM) wsap_image_view_reset_zoom(&v->view_state);
        else wsap_image_view_actual_size(&v->view_state);
        break;
    case WSAP_ACT_IMAGE_VIEWER_ZOOM_IN:
        wsap_image_view_zoom_in(&v->view_state);
        break;
    case WSAP_ACT_IMAGE_VIEWER_ZOOM_OUT:
        wsap_image_view_zoom_out(&v->view_state);
        break;
    default:
        return false;
    }
    v->fit_to_view = action == WSAP_ACT_IMAGE_VIEWER_FIT_TO_VIEW;
    wui_tk_widget_invalidate_flags(&v->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    return true;
}

static void img_paint(const wui_tk_widget *widget, wui_tk_canvas *ui)
{
    wui_tk_paint_context *paint = ui->pixels;
    wsap_img_view *v = WUI_TK_CONTAINER_OF((wui_tk_widget *)widget, wsap_img_view, widget);
    const wsap_theme *th = resolve_theme(v->theme);
    wui_tk_rect2f bounds = ui->bounds;
    wui_tk_rect2i canvas = wsap_img_view_canvas_px(v);
    wui_tk_canvas_rect(ui, bounds, th->bg);
    if (canvas.width <= 0 || canvas.height <= 0) {
        return;
    }

    float canvas_h = wui_tk_rect_from_px(wui_tk_widget_scale(widget), canvas).height;
    bool has_pixels = v->argb != NULL;

    wui_tk_paint_push_clip(paint, canvas);
    if (has_pixels) {
        double dw_d = (double)v->image.width * v->view_state.zoom;
        double dh_d = (double)v->image.height * v->view_state.zoom;
        int dw = (isfinite(dw_d) && dw_d >= 1.0)
            ? (dw_d > (double)(INT32_MAX / 2) ? (INT32_MAX / 2) : (int)llround(dw_d))
            : 1;
        int dh = (isfinite(dh_d) && dh_d >= 1.0)
            ? (dh_d > (double)(INT32_MAX / 2) ? (INT32_MAX / 2) : (int)llround(dh_d))
            : 1;
        const float pan_lim = (float)(INT32_MAX / 2);
        double px_d = isfinite(v->pan_x) ? wui_tk_clamp_f(v->pan_x, -pan_lim, pan_lim) : 0.0;
        double py_d = isfinite(v->pan_y) ? wui_tk_clamp_f(v->pan_y, -pan_lim, pan_lim) : 0.0;
        int dx = wui_tk_sat_i32(((int64_t)canvas.width - dw) / 2 + llround(px_d));
        int dy = wui_tk_sat_i32(((int64_t)canvas.height - dh) / 2 + llround(py_d));
        wui_tk_rect2i dst = { dx, dy, dw, dh };
        if (v->has_transparency) {
            draw_checkerboard(paint, wui_tk_rect2i_intersect(dst, canvas), th);
        }

        wui_tk_image_ref ref = {
            .pixels = v->argb,
            .size = { (int32_t)v->image.width, (int32_t)v->image.height },
            .gen = v->generation,
        };
        wui_tk_cpu_image_options opt = {
            .opacity = 255u,
            .flags = v->view_state.zoom < 1.99 ? (uint16_t)WUI_TK_OP_FLAG_IMAGE_LINEAR : 0u,
        };
        wui_tk_scene_add_cpu_image_rect_px(paint->scene, dst, &ref, &opt);
        wui_tk_paint_rect_stroke(paint, dst, 1, wui_tk_color_scale_alpha(th->border, 0.70f));
    } else {
        const char *title = v->is_svg ? "SVG preview unavailable" : "Unable to decode image";
        draw_centered_text(ui,
                           (wui_tk_rect2f){ 0, canvas_h / 2 - 22, bounds.width, 24 },
                           title, 14.0f, th->fg);
        char sub[256];
        sub[0] = '\0';
        if (v->is_svg && (v->svg_info.has_width || v->svg_info.has_height || v->svg_info.has_viewbox)) {
            if (v->svg_info.has_width && v->svg_info.has_height && v->svg_info.has_viewbox) {
                snprintf(sub, sizeof(sub), "%.0f x %.0f  (viewBox %.0f %.0f %.0f %.0f)",
                         v->svg_info.width, v->svg_info.height,
                         v->svg_info.viewbox_x, v->svg_info.viewbox_y,
                         v->svg_info.viewbox_w, v->svg_info.viewbox_h);
            } else if (v->svg_info.has_width && v->svg_info.has_height) {
                snprintf(sub, sizeof(sub), "Dimensions: %.0f x %.0f",
                         v->svg_info.width, v->svg_info.height);
            } else if (v->svg_info.has_viewbox) {
                snprintf(sub, sizeof(sub), "viewBox: %.0f %.0f %.0f %.0f",
                         v->svg_info.viewbox_x, v->svg_info.viewbox_y,
                         v->svg_info.viewbox_w, v->svg_info.viewbox_h);
            }
        } else if (v->source_path && v->source_path[0]) {
            snprintf(sub, sizeof(sub), "%s", path_basename(v->source_path));
        }
        if (sub[0]) {
            draw_centered_text(ui,
                               (wui_tk_rect2f){ 0, canvas_h / 2 + 4, bounds.width, 20 },
                               sub, 12.0f, th->fg_muted);
        }
    }
    wui_tk_paint_pop_clip(paint);

    if (canvas.height < widget->bounds.height) {
        wui_tk_rect2f bar = { 0, canvas_h, bounds.width, bounds.height - canvas_h };
        wui_tk_canvas_rect(ui, bar, th->panel);
        wui_tk_canvas_rect(ui, (wui_tk_rect2f){ 0, bar.y, bar.width, 1 }, th->border);

        char left[256];
        const char *name = path_basename(v->source_path);
        if (has_pixels && v->is_svg && v->svg_info.has_viewbox) {
            snprintf(left, sizeof(left), "%s   %u x %u px   viewBox %.0f %.0f %.0f %.0f",
                     name, v->image.width, v->image.height,
                     v->svg_info.viewbox_x, v->svg_info.viewbox_y,
                     v->svg_info.viewbox_w, v->svg_info.viewbox_h);
        } else if (has_pixels) {
            snprintf(left, sizeof(left), "%s   %u x %u px",
                     name, v->image.width, v->image.height);
        } else if (v->is_svg && (v->svg_info.has_width || v->svg_info.has_height)) {
            snprintf(left, sizeof(left), "%s   SVG %.0f x %.0f",
                     name, v->svg_info.width, v->svg_info.height);
        } else if (v->is_svg && v->svg_info.has_viewbox) {
            snprintf(left, sizeof(left), "%s   SVG viewBox %.0f %.0f %.0f %.0f",
                     name, v->svg_info.viewbox_x, v->svg_info.viewbox_y,
                     v->svg_info.viewbox_w, v->svg_info.viewbox_h);
        } else {
            snprintf(left, sizeof(left), "%s   No image", name);
        }
        float ty = canvas_h + (WSAP_IMG_BAR_H - 16) / 2;
        char right[128];
        if (has_pixels) {
            int pct = (int)lround(v->view_state.zoom * 100.0);
            snprintf(right, sizeof(right),
                     "%d%%   wheel or Ctrl+scroll zoom  |  drag pan  |  0 reset  |  F fit", pct);
        } else {
            snprintf(right, sizeof(right), "SVG info");
        }
        size_t rlen = strlen(right);
        float rw = measure_text_w(&v->widget, WUI_TK_FONT_REGULAR, 400u, false, 12.0f, right, rlen);
        float rx = bounds.width - 12 - ceilf(rw);
        bool show_right = rx > bounds.width / 2;
        float left_w = show_right ? (rx - 24.0f) : fmaxf(0.0f, bounds.width - 24.0f);
        if (left_w > 0.0f) {
            wui_tk_rect2f lbox = { 12, ty, left_w, 16 };
            if (wui_tk_canvas_push_clip(ui, lbox)) {
                draw_text(ui, lbox, left, strlen(left), WUI_TK_FONT_REGULAR, 400u, false,
                          12.0f, th->fg_muted);
                wui_tk_canvas_pop_clip(ui);
            }
        }
        if (show_right) {
            draw_text(ui,
                      (wui_tk_rect2f){ rx, ty, (float)((int)ceilf(rw) + 4), 16 },
                      right, rlen, WUI_TK_FONT_REGULAR, 400u, false,
                      12.0f, th->fg_muted);
        }
    }
}

static void img_pan(wsap_img_view *v, float dx, float dy)
{
    if (!dx && !dy) return;
    v->fit_to_view = false;
    v->pan_x += dx;
    v->pan_y += dy;
    const float limit = (float)(INT32_MAX / 2);
    v->pan_x = isfinite(v->pan_x) ? wui_tk_clamp_f(v->pan_x, -limit, limit) : 0.0f;
    v->pan_y = isfinite(v->pan_y) ? wui_tk_clamp_f(v->pan_y, -limit, limit) : 0.0f;
}

static bool img_event(wui_tk_widget *widget, const wui_tk_custom_event *event)
{
    const wui_tk_ui_event *ev = event ? event->raw : NULL;
    wsap_img_view *v = WUI_TK_CONTAINER_OF(widget, wsap_img_view, widget);
    if (!ev) {
        return false;
    }
    if (ev->kind == WUI_TK_EVENT_CAPTURE_LOST) {
        v->dragging = false;
        return true;
    }
    if (ev->kind == WUI_TK_EVENT_POINTER) {
        const wui_tk_pointer_event *p = &ev->data.pointer;
        if (p->kind == WUI_TK_POINTER_SCROLL) {
            float step = 32.0f * wui_tk_widget_scale(widget);
            wui_tk_vec2f delta = wui_tk_scroll_delta_px(p, wui_tk_vec2f_splat(step));
            if ((delta.x == 0.0f && delta.y == 0.0f) ||
                !isfinite(delta.x) || !isfinite(delta.y)) return false;
            bool zoom = (p->mods & (WUI_TK_UI_MOD_CTRL | WUI_TK_UI_MOD_SUPER)) != 0u;
            if (delta.x == 0.0f && (!event->scroll_is_distance || zoom)) {
                v->fit_to_view = false;
                wsap_image_view *view = &v->view_state;
                double next = view->zoom * pow(1.25, -delta.y / step);
                view->zoom = fmin(view->max_zoom, fmax(view->min_zoom, next));
            } else {
                img_pan(v, -delta.x, -delta.y);
            }
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        }
        if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
            wui_tk_widget_focus(widget);
            v->dragging = true;
            v->drag_last = p->pos;
            wui_tk_widget_capture_pointer(widget);
            return true;
        }
        bool release = p->kind == WUI_TK_POINTER_RELEASE && p->button == WUI_TK_POINTER_BUTTON_PRIMARY;
        if (v->dragging && (p->kind == WUI_TK_POINTER_MOTION || release)) {
            if (!wui_tk_vec2i_eq(p->pos, v->drag_last)) {
                img_pan(v, (float)((int64_t)p->pos.x - v->drag_last.x),
                        (float)((int64_t)p->pos.y - v->drag_last.y));
                v->drag_last = p->pos;
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            }
            if (release) {
                v->dragging = false;
                wui_tk_widget_release_pointer(widget);
            }
            return true;
        }
        return false;
    }
    if (ev->kind == WUI_TK_EVENT_KEY && ev->data.key.pressed) {
        const wui_tk_key_event *k = &ev->data.key;
        switch (k->text) {
        case '+':
        case '=': return wsap_img_view_apply_action(v, WSAP_ACT_IMAGE_VIEWER_ZOOM_IN);
        case '-': return wsap_img_view_apply_action(v, WSAP_ACT_IMAGE_VIEWER_ZOOM_OUT);
        case '0': return wsap_img_view_apply_action(v, WSAP_ACT_IMAGE_VIEWER_RESET_ZOOM);
        case '1': return wsap_img_view_apply_action(v, WSAP_ACT_IMAGE_VIEWER_ZOOM_TO_ACTUAL_SIZE);
        case 'f':
        case 'F': return wsap_img_view_apply_action(v, WSAP_ACT_IMAGE_VIEWER_FIT_TO_VIEW);
        }
        switch (k->key) {
        case WUI_TK_UI_KEY_LEFT:  img_pan(v, 32, 0); break;
        case WUI_TK_UI_KEY_RIGHT: img_pan(v, -32, 0); break;
        case WUI_TK_UI_KEY_UP:    img_pan(v, 0, 32); break;
        case WUI_TK_UI_KEY_DOWN:  img_pan(v, 0, -32); break;
        default: return false;
        }
        wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
        return true;
    }
    return false;
}

static void img_cancel_interaction(wui_tk_widget *widget)
{
    wsap_img_view *v = WUI_TK_CONTAINER_OF(widget, wsap_img_view, widget);
    if (v->dragging) {
        v->dragging = false;
        wui_tk_widget_release_pointer(widget);
    }
}

static wui_tk_cursor img_cursor(const wui_tk_widget *widget, wui_tk_vec2f pos)
{
    (void)pos;
    const wsap_img_view *v = WUI_TK_CONTAINER_OF((wui_tk_widget *)widget, wsap_img_view, widget);
    if (v->image.rgba) {
        return v->dragging ? WUI_TK_CURSOR_RESIZE_ALL : WUI_TK_CURSOR_GRAB;
    }
    return WUI_TK_CURSOR_ARROW;
}

static void img_destroy_cb(wui_tk_widget *widget)
{
    wsap_img_view *v = WUI_TK_CONTAINER_OF(widget, wsap_img_view, widget);
    free(v->argb);
    v->argb = NULL;
    wsap_image_free(&v->image);
    free(v->source_path);
    v->source_path = NULL;
}

static const wui_tk_widget_ops WSAP_IMG_VIEW_OPS = {
    .name = "wsap_img_view",
    .layout_px = img_layout,
    .event = img_event,
    .destroy = img_destroy_cb,
    .paint = img_paint,
    .cursor = img_cursor,
    .cancel_interaction = img_cancel_interaction,
    .clip_children = true,
};

bool wsap_img_view_set_svg(wsap_img_view *v, const char *src, size_t len)
{
    if (!v || !v->is_svg) return false;
    img_cancel_interaction(&v->widget);
    wsap_image_free(&v->image);
    free(v->argb);
    v->argb = NULL;
    v->has_transparency = false;
    v->generation = 0u;
    v->svg_info = (wsap_svg_info){0};
    if (src && len) {
        wsap_svg_parse_info(src, len, &v->svg_info);
#if defined(__APPLE__) && !defined(WSAP_HAS_RSVG)
        wsap_appkit_svg_preview((const uint8_t *)src, len, &v->image);
#else
        wsap_svg_rasterize((const uint8_t *)src, len, 0, 0, &v->image);
#endif
        img_cache_set(v);
    }
    if (v->fit_to_view) img_fit_canvas(v);
    wui_tk_widget_invalidate_flags(&v->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    return v->argb != NULL;
}

bool wsap_img_view_init(wsap_img_view *v, const char *path, bool is_svg,
                        const wsap_theme *theme, wui_tk_font_session *fonts)
{
    if (!v) {
        return false;
    }
    memset(v, 0, sizeof(*v));
    wsap_image_view_init(&v->view_state);
    v->source_path = dup_cstr(path);
    v->is_svg = is_svg;
    v->theme = resolve_theme(theme);
    v->fonts = fonts;

    wui_tk_widget_init(&v->widget, &WSAP_IMG_VIEW_OPS, v);
    wui_tk_widget_set_focusable(&v->widget, true);
    wui_tk_widget_set_class(&v->widget, "wsap-img-view");
    if (!path || !*path) return false;
    if (is_svg) {
        size_t len = 0;
        char *src = editor_file_read_limited(path, WSAP_VIEWER_MAX_BYTES, &len, NULL);
        bool decoded = wsap_img_view_set_svg(v, src, len);
        free(src);
        return decoded;
    }
    if (wsap_image_load_file(path, &v->image)) img_cache_set(v);
    return v->argb != NULL;
}

void wsap_img_view_set_theme(wsap_img_view *v, const wsap_theme *theme)
{
    if (!v) {
        return;
    }
    v->theme = resolve_theme(theme);
    wui_tk_widget_invalidate_flags(&v->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

void wsap_img_view_destroy(wsap_img_view *v)
{
    if (!v) {
        return;
    }
    wui_tk_widget_destroy(&v->widget);
}

/* -------------------------------------------------------------------------
 * 3. wsap_table_view
 * ------------------------------------------------------------------------- */

static void table_col_label(size_t col, char *out, size_t cap)
{
    char rev[16];
    size_t n = 0u;
    size_t v = col + 1u;
    while (v > 0u && n < sizeof(rev)) {
        v--;
        rev[n++] = (char)('A' + (v % 26u));
        v /= 26u;
    }
    size_t k = 0u;
    while (n > 0u && k + 1u < cap) {
        out[k++] = rev[--n];
    }
    out[k] = '\0';
}

typedef struct table_layout {
    wui_tk_rect2f grid;
    int row_h, col_w, bar_h;
} table_layout;

static table_layout table_measure(const wsap_table_view *v, wui_tk_rect2f bounds)
{
    size_t digits = 2u;
    size_t n = v->doc.row_count;
    while (n >= 100u && digits < 8u) {
        n /= 10u;
        digits++;
    }
    int header = 18 + (int)digits * (int)ceilf(v->font_size_px * 0.62f);
    int rh = wui_tk_max_i32(24, (int)ceilf(v->font_size_px * 1.95f));
    int bar_h = bounds.height > rh * 3 ? WSAP_TABLE_BAR_H : 0;
    return (table_layout){
        .grid = { (float)header, (float)rh, bounds.width - header, bounds.height - rh - bar_h },
        .row_h = rh,
        .col_w = v->col_w > 0 ? v->col_w : 136,
        .bar_h = bar_h,
    };
}

wui_tk_vec2i wsap_table_view_page(const wsap_table_view *v)
{
    if (!v) return (wui_tk_vec2i){ 1, 1 };
    table_layout layout = table_measure(v, wui_tk_custom_bounds(&v->widget));
    return (wui_tk_vec2i){
        wui_tk_max_i32(1, (int)layout.grid.width / layout.col_w),
        wui_tk_max_i32(1, (int)layout.grid.height / layout.row_h),
    };
}

void wsap_table_view_move(wsap_table_view *v, int64_t dr, int64_t dc, bool extend)
{
    if (!v || !v->doc.row_count || !v->doc.col_count) return;
    if (extend) wsap_table_extend_selection(&v->doc, dr, dc);
    else wsap_table_move_cell(&v->doc, dr, dc);
    table_layout layout = table_measure(v, wui_tk_custom_bounds(&v->widget));
    grid_reveal(&v->scroll_row, &v->scroll_in_cell.y, layout.row_h, v->doc.row_count,
                layout.grid.height, v->doc.focus_row);
    grid_reveal(&v->scroll_col, &v->scroll_in_cell.x, layout.col_w, v->doc.col_count,
                layout.grid.width, v->doc.focus_col);
    wui_tk_widget_invalidate_flags(&v->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

static void table_sync_scroll(wsap_table_view *v, table_layout layout)
{
    int rh = layout.row_h, cw = layout.col_w;
    float width = layout.grid.width, height = layout.grid.height;
    grid_scroll(&v->scroll_col, &v->scroll_in_cell.x, cw, v->doc.col_count, width, 0);
    grid_scroll(&v->scroll_row, &v->scroll_in_cell.y, rh, v->doc.row_count, height, 0);
    if (!v->doc.row_count || !v->doc.col_count || width <= 0 || height <= 0) {
        wsap_scrollbar_reset(&v->vbar, &v->widget);
        wsap_scrollbar_reset(&v->hbar, &v->widget);
        return;
    }

    /* Leave the corner clear when both axes scroll. Neither the header nor the
     * info strip belongs to a track. */
    double content_w = (double)v->doc.col_count * cw;
    double content_h = (double)v->doc.row_count * rh;
    wui_tk_rect2i vertical = wui_tk_rect_to_px(wui_tk_widget_scale(&v->widget), layout.grid);
    wui_tk_rect2i horizontal = vertical;
    int lane = wui_tk_widget_px(&v->widget, WSAP_SCROLLBAR_LANE);
    if (content_w > width) vertical.height -= lane;
    if (content_h > height) horizontal.width -= lane;
    wsap_scrollbar_layout(&v->vbar, &v->widget, vertical, false, height, content_h,
                          (double)v->scroll_row * rh + v->scroll_in_cell.y);
    wsap_scrollbar_layout(&v->hbar, &v->widget, horizontal, true, width, content_w,
                          (double)v->scroll_col * cw + v->scroll_in_cell.x);
}

static void table_layout_cb(wui_tk_widget *widget, wui_tk_rect2f bounds)
{
    wsap_table_view *v = WUI_TK_CONTAINER_OF(widget, wsap_table_view, widget);
    table_sync_scroll(v, table_measure(v, bounds));
}

static void table_paint(const wui_tk_widget *widget, wui_tk_canvas *canvas)
{
    wsap_table_view *v = WUI_TK_CONTAINER_OF((wui_tk_widget *)widget, wsap_table_view, widget);
    const wsap_theme *th = resolve_theme(v->theme);
    wui_tk_rect2f bounds = canvas->bounds;
    wui_tk_canvas_rect(canvas, bounds, th->bg);
    if (bounds.width <= 0 || bounds.height <= 0) {
        return;
    }

    float fsize = v->font_size_px;
    table_layout layout = table_measure(v, bounds);
    table_sync_scroll(v, layout);
    int rh = layout.row_h, cw = layout.col_w, bar_h = layout.bar_h;
    int hdr_w = (int)layout.grid.x;
    float grid_x = layout.grid.x, grid_y = layout.grid.y;
    float grid_w = layout.grid.width, grid_h = layout.grid.height;
    bool empty = v->doc.row_count == 0u || v->doc.col_count == 0u;
    if (empty || grid_w <= 0 || grid_h <= 0) {
        if (empty) draw_centered_text(canvas,
            (wui_tk_rect2f){ 0, 0, bounds.width, bounds.height - bar_h },
            "Empty table", fsize, th->fg_muted);
        return;
    }

    wui_tk_color grid_line = wui_tk_color_scale_alpha(th->border, 0.55f);
    wui_tk_color sel_fill = wui_tk_color_scale_alpha(th->selection, 0.65f);

    size_t sr0 = 0u, sc0 = 0u, sr1 = 0u, sc1 = 0u;
    bool has_bounds = wsap_table_selection_bounds(&v->doc, &sr0, &sc0, &sr1, &sc1);
    bool multi_sel = has_bounds && (v->doc.has_selection || sr0 != sr1 || sc0 != sc1);

    float origin_x = grid_x - v->scroll_in_cell.x;
    float origin_y = grid_y - v->scroll_in_cell.y;
    float hdr_size = fmaxf(1.0f, fsize - 1.0f);
    double vis_r_d = ceil(((double)grid_h + (double)v->scroll_in_cell.y) / (double)rh);
    double vis_c_d = ceil(((double)grid_w + (double)v->scroll_in_cell.x) / (double)cw);
    size_t max_vis_rows = isfinite(vis_r_d) && vis_r_d > 0.0
        ? (vis_r_d > (double)v->doc.row_count ? v->doc.row_count : (size_t)vis_r_d) : 0u;
    size_t max_vis_cols = isfinite(vis_c_d) && vis_c_d > 0.0
        ? (vis_c_d > (double)v->doc.col_count ? v->doc.col_count : (size_t)vis_c_d) : 0u;
    size_t start_r = v->scroll_row > 0 ? (size_t)v->scroll_row : 0u;
    size_t start_c = v->scroll_col > 0 ? (size_t)v->scroll_col : 0u;
    size_t end_r = (start_r < v->doc.row_count && max_vis_rows < v->doc.row_count - start_r)
        ? start_r + max_vis_rows : v->doc.row_count;
    size_t end_c = (start_c < v->doc.col_count && max_vis_cols < v->doc.col_count - start_c)
        ? start_c + max_vis_cols : v->doc.col_count;

    /* Corner cell. */
    wui_tk_canvas_rect(canvas, pixel_rect(0, 0, hdr_w, rh), th->panel);
    wui_tk_canvas_rect(canvas, pixel_rect(hdr_w - 1, 0, 1, rh), th->border);
    wui_tk_canvas_rect(canvas, pixel_rect(0, rh - 1, hdr_w, 1), th->border);

    /* Pinned column headers. */
    wui_tk_canvas_push_clip(canvas, (wui_tk_rect2f){ grid_x, 0, grid_w, (float)rh });
    wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ grid_x, 0, grid_w, (float)rh }, th->panel);
    for (size_t c = start_c; c < end_c; c++) {
        float x = origin_x + (float)(c - start_c) * cw;
        bool active_col = has_bounds && c >= sc0 && c <= sc1;
        if (active_col) {
            wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ x, 0, (float)cw, (float)rh }, th->hover);
        }
        char label[24];
        table_col_label(c, label, sizeof(label));
        size_t llen = strlen(label);
        float lw = measure_text_w(&v->widget, WUI_TK_FONT_BOLD, 600u, false, hdr_size, label, llen);
        float lx = x + (cw - (int)ceilf(lw)) / 2;
        float ly = floorf((rh - fsize) * 0.5f);
        draw_text(canvas, (wui_tk_rect2f){ lx, ly, (float)cw, fsize + 2 },
                  label, llen, WUI_TK_FONT_BOLD, 600u, false,
                  hdr_size,
                  active_col ? th->accent : th->fg_muted);
        wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ x + cw - 1, 0, 1, (float)rh }, grid_line);
    }
    wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ grid_x, (float)(rh - 1), grid_w, 1 }, th->border);
    wui_tk_canvas_pop_clip(canvas);

    /* Pinned row headers. */
    wui_tk_canvas_push_clip(canvas, (wui_tk_rect2f){ 0, grid_y, (float)hdr_w, grid_h });
    wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ 0, grid_y, (float)hdr_w, grid_h }, th->panel);
    for (size_t r = start_r; r < end_r; r++) {
        float y = origin_y + (float)(r - start_r) * rh;
        bool active_row = has_bounds && r >= sr0 && r <= sr1;
        if (active_row) {
            wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ 0, y, (float)hdr_w, (float)rh }, th->hover);
        }
        char num[24];
        int nn = snprintf(num, sizeof(num), "%zu", r + 1u);
        if (nn > 0) {
            size_t nlen = (size_t)nn < sizeof(num) ? (size_t)nn : sizeof(num) - 1u;
            float nw = measure_text_w(&v->widget, WUI_TK_FONT_MONO, 400u, false,
                                      hdr_size, num, nlen);
            int nx = hdr_w - 10 - (int)ceilf(nw);
            float ny = y + floorf((rh - fsize) * 0.5f);
            draw_text(canvas, (wui_tk_rect2f){ (float)nx, ny, (float)hdr_w, fsize + 2 },
                      num, nlen, WUI_TK_FONT_MONO, 400u, false,
                      hdr_size,
                      active_row ? th->accent : th->fg_muted);
        }
        wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ 0, y + rh - 1, (float)hdr_w, 1 }, grid_line);
    }
    wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ (float)(hdr_w - 1), grid_y, 1, grid_h }, th->border);
    wui_tk_canvas_pop_clip(canvas);

    /* Data cells. */
    wui_tk_canvas_push_clip(canvas, layout.grid);
    for (size_t r = start_r; r < end_r; r++) {
        float y = origin_y + (float)(r - start_r) * rh;
        bool is_header_row = (r == 0u);
        for (size_t c = start_c; c < end_c; c++) {
            float x = origin_x + (float)(c - start_c) * cw;
            bool in_sel = multi_sel && r >= sr0 && r <= sr1 && c >= sc0 && c <= sc1;
            if (in_sel) {
                wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ x, y, (float)cw, (float)rh }, sel_fill);
            } else if (is_header_row) {
                wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ x, y, (float)cw, (float)rh },
                                   wui_tk_color_scale_alpha(th->panel, 0.55f));
            }
            const char *cell = wsap_table_cell(&v->doc, r, c);
            if (cell && cell[0]) {
                wui_tk_canvas_push_clip(canvas, (wui_tk_rect2f){ x + 6, y, (float)(cw - 12), (float)rh });
                float ty = y + floorf((rh - fsize) * 0.5f);
                draw_text(canvas,
                          (wui_tk_rect2f){ x + 8, ty, (float)(cw - 14), fsize + 2 },
                          cell, strlen(cell),
                          is_header_row ? WUI_TK_FONT_BOLD : WUI_TK_FONT_REGULAR,
                          is_header_row ? 600u : 400u, false,
                          fsize, th->fg);
                wui_tk_canvas_pop_clip(canvas);
            }
            wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ x + cw - 1, y, 1, (float)rh }, grid_line);
            wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ x, y + rh - 1, (float)cw, 1 }, grid_line);
        }
    }

    /* Selection bounding box and focused cell outline. */
    if (multi_sel) {
        double sx0 = (double)origin_x + (double)((int64_t)sc0 - (int64_t)v->scroll_col) * (double)cw;
        double sy0 = (double)origin_y + (double)((int64_t)sr0 - (int64_t)v->scroll_row) * (double)rh;
        double sx1 = sx0 + (double)((uint64_t)(sc1 - sc0) + 1u) * (double)cw;
        double sy1 = sy0 + (double)((uint64_t)(sr1 - sr0) + 1u) * (double)rh;
        double clip_x0 = (double)grid_x - 2.0;
        double clip_y0 = (double)grid_y - 2.0;
        double clip_x1 = (double)grid_x + (double)grid_w + 2.0;
        double clip_y1 = (double)grid_y + (double)grid_h + 2.0;
        if (sx1 > clip_x0 && sx0 < clip_x1 && sy1 > clip_y0 && sy0 < clip_y1) {
            if (sx0 < clip_x0) sx0 = clip_x0;
            if (sy0 < clip_y0) sy0 = clip_y0;
            if (sx1 > clip_x1) sx1 = clip_x1;
            if (sy1 > clip_y1) sy1 = clip_y1;
            wui_tk_rect2f sbox = {
                (float)sx0, (float)sy0, (float)(sx1 - sx0), (float)(sy1 - sy0),
            };
            wui_tk_canvas_stroke(canvas, sbox, 0, 1, wui_tk_color_scale_alpha(th->accent, 0.85f));
        }
    }
    if (v->doc.focus_row >= start_r && v->doc.focus_row < end_r &&
        v->doc.focus_col >= start_c && v->doc.focus_col < end_c) {
        wui_tk_rect2f fbox = {
            (float)((double)origin_x + (double)((int64_t)v->doc.focus_col - (int64_t)v->scroll_col) * (double)cw),
            (float)((double)origin_y + (double)((int64_t)v->doc.focus_row - (int64_t)v->scroll_row) * (double)rh),
            (float)cw,
            (float)rh,
        };
        wui_tk_canvas_stroke(canvas, fbox, 0, 2, th->accent);
    }
    wui_tk_canvas_pop_clip(canvas);

    wsap_scrollbar_paint_thumb(&v->vbar, canvas->pixels, th);
    wsap_scrollbar_paint_thumb(&v->hbar, canvas->pixels, th);

    /* Info bar. */
    if (bar_h > 0) {
        wui_tk_rect2f bar = { 0, bounds.height - bar_h, bounds.width, (float)bar_h };
        wui_tk_canvas_rect(canvas, bar, th->panel);
        wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ 0, bar.y, bounds.width, 1 }, th->border);

        char c0[16], c1[16], info[256];
        table_col_label(v->doc.focus_col, c0, sizeof(c0));
        const char *fmt = (v->doc.delimiter == '\t') ? "TSV"
                        : (v->doc.delimiter == ';') ? "Semicolon"
                        : "CSV";
        if (multi_sel) {
            char a0[16];
            table_col_label(sc0, a0, sizeof(a0));
            table_col_label(sc1, c1, sizeof(c1));
            snprintf(info, sizeof(info), "%s%zu:%s%zu   %s   %zu rows x %zu cols",
                     a0, sr0 + 1u, c1, sr1 + 1u, fmt, v->doc.row_count, v->doc.col_count);
        } else {
            snprintf(info, sizeof(info), "%s%zu   %s   %zu rows x %zu cols",
                     c0, v->doc.focus_row + 1u, fmt, v->doc.row_count, v->doc.col_count);
        }
        float ty = bar.y + (bar_h - 14) / 2;
        size_t ilen = strlen(info);
        draw_text(canvas, (wui_tk_rect2f){ 12, ty, 320, 14 },
                  info, ilen, WUI_TK_FONT_REGULAR, 400u, false,
                  11.5f, th->fg_muted);

        const char *val = wsap_table_cell(&v->doc, v->doc.focus_row, v->doc.focus_col);
        if (val && val[0] && bounds.width > 380) {
            wui_tk_canvas_push_clip(canvas, (wui_tk_rect2f){ 320, bar.y, bounds.width - 332, (float)bar_h });
            draw_text(canvas, (wui_tk_rect2f){ 320, ty, bounds.width - 332, 14 },
                      val, strlen(val), WUI_TK_FONT_MONO, 400u, false,
                      11.5f, th->fg);
            wui_tk_canvas_pop_clip(canvas);
        }
    }
}

static bool table_event(wui_tk_widget *widget, const wui_tk_custom_event *event)
{
    const wui_tk_ui_event *ev = event ? event->raw : NULL;
    wsap_table_view *v = WUI_TK_CONTAINER_OF(widget, wsap_table_view, widget);
    if (!ev) {
        return false;
    }
    bool pressed = focus_on_press(widget, ev);
    table_layout layout = table_measure(v, wui_tk_custom_bounds(widget));
    int rh = layout.row_h, cw = layout.col_w;
    wui_tk_rect2f grid = layout.grid;

    bool vertical = grid_scrollbar_event(&v->vbar, widget, ev, &v->scroll_row,
        &v->scroll_in_cell.y, rh, v->doc.row_count, grid.height);
    bool horizontal = grid_scrollbar_event(&v->hbar, widget, ev, &v->scroll_col,
        &v->scroll_in_cell.x, cw, v->doc.col_count, grid.width);
    if (vertical || horizontal) return true;
    if (ev->kind == WUI_TK_EVENT_POINTER) {
        const wui_tk_pointer_event *p = &ev->data.pointer;
        if (p->kind == WUI_TK_POINTER_SCROLL) {
            if (v->doc.row_count == 0u || v->doc.col_count == 0u) {
                return false;
            }
            wui_tk_vec2f delta = grid_scroll_delta(event, (float)cw, (float)rh);
            if ((delta.x == 0.0f && delta.y == 0.0f) ||
                !isfinite(delta.x) || !isfinite(delta.y)) return false;
            bool moved_x = grid_scroll(&v->scroll_col, &v->scroll_in_cell.x, cw, v->doc.col_count,
                                       grid.width, delta.x);
            bool moved_y = grid_scroll(&v->scroll_row, &v->scroll_in_cell.y, rh, v->doc.row_count,
                                       grid.height, delta.y);
            if (moved_x || moved_y) {
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            }
            return true;
        }
        if (pressed) {
            if (v->doc.row_count == 0u || v->doc.col_count == 0u) {
                return false;
            }
            if (wui_tk_custom_contains(widget, grid, event->pos)) {
                int64_t r = (int64_t)v->scroll_row + grid_index(widget, event->pos.y, grid.y - v->scroll_in_cell.y, rh);
                int64_t c = (int64_t)v->scroll_col + grid_index(widget, event->pos.x, grid.x - v->scroll_in_cell.x, cw);
                if (r < 0) r = 0;
                if ((uint64_t)r >= v->doc.row_count) r = (int64_t)(v->doc.row_count - 1u);
                if (c < 0) c = 0;
                if ((uint64_t)c >= v->doc.col_count) c = (int64_t)(v->doc.col_count - 1u);
                int64_t dr = r - (int64_t)v->doc.focus_row;
                int64_t dc = c - (int64_t)v->doc.focus_col;
                wsap_table_view_move(v, dr, dc, (p->mods & WUI_TK_UI_MOD_SHIFT) != 0);
                return true;
            }
        }
        return false;
    }

    if (ev->kind == WUI_TK_EVENT_KEY && ev->data.key.pressed) {
        const wui_tk_key_event *k = &ev->data.key;
        bool shift = (k->mods & WUI_TK_UI_MOD_SHIFT) != 0u;
        int64_t dr = 0, dc = 0;
        switch ((wui_tk_ui_key)k->key) {
        case WUI_TK_UI_KEY_UP: dr = -1; break;
        case WUI_TK_UI_KEY_DOWN: dr = 1; break;
        case WUI_TK_UI_KEY_LEFT: dc = -1; break;
        case WUI_TK_UI_KEY_RIGHT: dc = 1; break;
        case WUI_TK_UI_KEY_PAGE_UP: dr = -wsap_table_view_page(v).y; break;
        case WUI_TK_UI_KEY_PAGE_DOWN: dr = wsap_table_view_page(v).y; break;
        case WUI_TK_UI_KEY_HOME:
            dc = -(int64_t)v->doc.focus_col;
            break;
        case WUI_TK_UI_KEY_END:
            if (v->doc.col_count > 0u) {
                dc = (int64_t)(v->doc.col_count - 1u) - (int64_t)v->doc.focus_col;
            }
            break;
        case WUI_TK_UI_KEY_ESCAPE:
            wsap_table_clear_selection(&v->doc);
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        default:
            return false;
        }
        wsap_table_view_move(v, dr, dc, shift);
        return true;
    }
    return false;
}

static void table_destroy_cb(wui_tk_widget *widget)
{
    wsap_table_view *v = WUI_TK_CONTAINER_OF(widget, wsap_table_view, widget);
    wsap_table_free(&v->doc);
    free(v->source_path);
    v->source_path = NULL;
}

static const wui_tk_widget_ops WSAP_TABLE_VIEW_OPS = {
    .name = "wsap_table_view",
    .layout = table_layout_cb,
    .event = table_event,
    .destroy = table_destroy_cb,
    .paint = table_paint,
    .clip_children = true,
};

void wsap_table_view_init(wsap_table_view *v, const char *path, const char *src, size_t len,
                          const wsap_theme *theme, wui_tk_font_session *fonts, float font_size_px)
{
    if (!v) {
        return;
    }
    memset(v, 0, sizeof(*v));
    v->source_path = dup_cstr(path);
    v->theme = resolve_theme(theme);
    v->fonts = fonts;
    v->font_size_px = (isfinite(font_size_px) && font_size_px > 0.0f)
        ? font_size_px : WSAP_DEFAULT_BUFFER_FONT_SIZE;
    v->col_w = 136;
    wsap_table_parse(src ? src : "", src ? len : 0u, 0, &v->doc);
    wui_tk_widget_init(&v->widget, &WSAP_TABLE_VIEW_OPS, v);
    wui_tk_widget_set_focusable(&v->widget, true);
    wui_tk_widget_set_class(&v->widget, "wsap-table-view");
}

void wsap_table_view_set_source(wsap_table_view *v, const char *src, size_t len)
{
    if (!v) return;
    wsap_table_doc next = {0};
    wsap_table_parse(src ? src : "", src ? len : 0, 0, &next);
    if (next.row_count && next.col_count) {
        next.focus_row = v->doc.focus_row < next.row_count ? v->doc.focus_row : next.row_count - 1;
        next.focus_col = v->doc.focus_col < next.col_count ? v->doc.focus_col : next.col_count - 1;
        next.anchor_row = v->doc.anchor_row < next.row_count ? v->doc.anchor_row : next.row_count - 1;
        next.anchor_col = v->doc.anchor_col < next.col_count ? v->doc.anchor_col : next.col_count - 1;
        next.has_selection = v->doc.has_selection;
    }
    wsap_scrollbar_reset(&v->vbar, &v->widget);
    wsap_scrollbar_reset(&v->hbar, &v->widget);
    wsap_table_free(&v->doc);
    v->doc = next;
    table_layout_cb(&v->widget, wui_tk_custom_bounds(&v->widget));
    wui_tk_widget_invalidate_flags(&v->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

void wsap_table_view_set_theme(wsap_table_view *v, const wsap_theme *theme)
{
    if (!v) {
        return;
    }
    v->theme = resolve_theme(theme);
    wui_tk_widget_invalidate_flags(&v->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

void wsap_table_view_destroy(wsap_table_view *v)
{
    if (!v) {
        return;
    }
    wui_tk_widget_destroy(&v->widget);
}

/* -------------------------------------------------------------------------
 * 4. wsap_notebook_view
 * ------------------------------------------------------------------------- */

static int nb_content_origin_x(wui_tk_rect2f bounds, int *out_w)
{
    int pad_x = 28;
    int avail = (int)bounds.width - pad_x * 2;
    if (avail < 160) {
        pad_x = 12;
        avail = (int)bounds.width - pad_x * 2;
    }
    int max_w = 900;
    if (avail > max_w) {
        *out_w = max_w;
        return ((int)bounds.width - max_w) / 2;
    }
    *out_w = avail > 60 ? avail : 60;
    return pad_x;
}

static bool nb_output_looks_error(const char *s, size_t len)
{
    if (!s || len == 0u) {
        return false;
    }
    return (len >= 9u && strncmp(s, "Traceback", 9u) == 0) ||
           (len >= 6u && strncmp(s, "Error:", 6u) == 0) ||
           (len >= 7u && strncmp(s, "STDERR:", 7u) == 0);
}

typedef struct wsap_nb_md_entry {
    wsap_md_doc doc;
    const char *src_ptr;
    size_t src_len;
    uint64_t src_hash;
    bool parsed;
} wsap_nb_md_entry;

struct wsap_nb_layout_cache {
    wsap_nb_md_entry *md_entries;
    size_t md_count;
    int *cell_heights;
    size_t height_count;
    int cached_content_w;
    float cached_font_size;
    float cached_scale;
    uint64_t cached_layout_sig;
    int cached_total_h;
    bool heights_valid;
};

static uint64_t nb_hash_bytes(const char *s, size_t len)
{
    uint64_t h = UINT64_C(14695981039346656037) ^ (uint64_t)len;
    for (size_t i = 0u; i < len; i++) {
        h ^= (uint8_t)s[i];
        h *= UINT64_C(1099511628211);
    }
    return h;
}

static void nb_layout_cache_destroy(struct wsap_nb_layout_cache *c)
{
    if (!c) return;
    for (size_t i = 0u; i < c->md_count; i++) {
        if (c->md_entries[i].parsed) {
            wsap_md_free(&c->md_entries[i].doc);
        }
    }
    free(c->md_entries);
    free(c->cell_heights);
    free(c);
}

static struct wsap_nb_layout_cache *nb_sync_layout_cache(wsap_notebook_view *v,
                                                         int content_w,
                                                         bool *out_heights_valid)
{
    *out_heights_valid = false;
    size_t n = v->nb.cell_count;
    if (!v->layout_cache) {
        v->layout_cache = calloc(1u, sizeof(*v->layout_cache));
        if (!v->layout_cache) return NULL;
    }
    struct wsap_nb_layout_cache *c = v->layout_cache;
    if (n != c->md_count) {
        for (size_t i = 0u; i < c->md_count; i++) {
            if (c->md_entries[i].parsed) {
                wsap_md_free(&c->md_entries[i].doc);
            }
        }
        free(c->md_entries);
        free(c->cell_heights);
        c->md_entries = n > 0u ? calloc(n, sizeof(*c->md_entries)) : NULL;
        c->cell_heights = n > 0u ? calloc(n, sizeof(*c->cell_heights)) : NULL;
        if (n > 0u && (!c->md_entries || !c->cell_heights)) {
            free(c->md_entries);
            free(c->cell_heights);
            c->md_entries = NULL;
            c->cell_heights = NULL;
            c->md_count = 0u;
            c->height_count = 0u;
            c->heights_valid = false;
            return NULL;
        }
        c->md_count = n;
        c->height_count = n;
        c->heights_valid = false;
    }
    uint64_t sig = UINT64_C(0x9e3779b97f4a7c15) ^ (uint64_t)n;
    for (size_t i = 0u; i < n; i++) {
        const wsap_notebook_cell *cell = &v->nb.cells[i];
        const char *src = cell->source ? cell->source : "";
        size_t slen = strlen(src);
        uint64_t sh = nb_hash_bytes(src, slen);
        sig ^= ((uint64_t)cell->kind << 56) ^ sh;
        sig *= UINT64_C(1099511628211);
        if (cell->kind == WSAP_CELL_CODE) {
            const char *out = cell->outputs_text ? cell->outputs_text : "";
            size_t olen = strlen(out);
            sig ^= nb_hash_bytes(out, olen);
            sig *= UINT64_C(1099511628211);
        } else {
            wsap_nb_md_entry *me = &c->md_entries[i];
            if (!me->parsed || me->src_ptr != src || me->src_len != slen || me->src_hash != sh) {
                if (me->parsed) {
                    wsap_md_free(&me->doc);
                }
                memset(&me->doc, 0, sizeof(me->doc));
                wsap_md_parse(src, slen, &me->doc);
                me->src_ptr = src;
                me->src_len = slen;
                me->src_hash = sh;
                me->parsed = true;
                c->heights_valid = false;
            }
        }
    }
    float scale = wui_tk_widget_scale(&v->widget);
    if (c->heights_valid &&
        c->cached_content_w == content_w &&
        c->cached_font_size == v->font_size_px &&
        c->cached_scale == scale &&
        c->cached_layout_sig == sig) {
        *out_heights_valid = true;
    } else {
        c->heights_valid = false;
        c->cached_content_w = content_w;
        c->cached_font_size = v->font_size_px;
        c->cached_scale = scale;
        c->cached_layout_sig = sig;
    }
    return c;
}

/* Lays out and optionally paints notebook cells. Hit testing uses local
 * coordinates. The active cell's vertical range uses document coordinates. */
static int layout_notebook(wui_tk_canvas *paint,
                           wsap_notebook_view *v,
                           int y_origin,
                           int x0,
                           int content_w,
                           int clip_y0,
                           int clip_y1,
                           const wui_tk_vec2f *hit_pos,
                           size_t *out_hit,
                           int *out_active_top,
                           int *out_active_bot)
{
    const wsap_theme *th = resolve_theme(v->theme);
    float csz = v->font_size_px;
    int clh = (int)ceilf(csz * 1.48f);
    int gutter_w = 52;
    int body_x = x0 + gutter_w;
    int body_w = content_w - gutter_w;
    if (body_w < 40) body_w = 40;
    int y = y_origin;

    float hit_width = hit_pos ? wui_tk_custom_bounds(&v->widget).width : 0;
    if (out_hit) *out_hit = SIZE_MAX;

    bool heights_valid = false;
    struct wsap_nb_layout_cache *cache = nb_sync_layout_cache(v, content_w, &heights_valid);

    for (size_t i = 0u; i < v->nb.cell_count; i++) {
        const wsap_notebook_cell *cell = &v->nb.cells[i];
        bool active = (i == v->nb.active_cell);
        int cell_top = y;
        int cell_h = 0;

        if (heights_valid && (!paint || (int64_t)cell_top + cache->cell_heights[i] < clip_y0 || cell_top > clip_y1)) {
            /* Reuse cached cell height for measure-only passes and offscreen cells. */
            cell_h = cache->cell_heights[i];
        } else if (cell->kind == WSAP_CELL_CODE) {
            const char *src = cell->source ? cell->source : "";
            size_t slen = trim_trailing_newlines(src, strlen(src));
            int slines = count_text_lines(src, slen);
            int src_h = wui_tk_sat_i32(20 + (int64_t)slines * clh);

            const char *out = cell->outputs_text ? cell->outputs_text : "";
            size_t olen = trim_trailing_newlines(out, strlen(out));
            bool has_out = (olen > 0u);
            int out_h = has_out ? wui_tk_sat_i32(16 + (int64_t)count_text_lines(out, olen) * clh) : 0;
            cell_h = wui_tk_sat_i32((int64_t)src_h + out_h);

            if (paint && (int64_t)y + cell_h >= clip_y0 && y <= clip_y1) {
                /* Source surface tint (borderless, Zed-inspired). */
                if (has_out) {
                    wui_tk_canvas_rect(paint, pixel_rect(body_x, y, body_w, src_h), th->panel);
                } else {
                    wui_tk_canvas_rounded_rect(paint, pixel_rect(body_x, y, body_w, src_h),
                                               6, th->panel);
                }

                /* Execution count badge [N] or [ ]. */
                char badge[24];
                if (cell->execution_count >= 0) {
                    snprintf(badge, sizeof(badge), "[%d]", cell->execution_count);
                } else {
                    snprintf(badge, sizeof(badge), "[ ]");
                }
                size_t blen = strlen(badge);
                float bw = measure_text_w(&v->widget, WUI_TK_FONT_MONO, 400u, false,
                                          csz * 0.90f, badge, blen);
                int bx = x0 + gutter_w - 10 - (int)ceilf(bw);
                if (bx < x0 + 6) bx = x0 + 6;
                draw_text(paint,
                          pixel_rect(bx, y + 10, gutter_w, clh),
                          badge, blen, WUI_TK_FONT_MONO, 400u, false,
                          csz * 0.90f,
                          active ? th->accent : th->fg_muted);

                wui_tk_canvas_push_clip(paint, pixel_rect(body_x + 12, y + 10, body_w - 24, src_h - 16));
                draw_text_lines(paint, body_x + 12, y + 10, body_w - 24,
                                src, slen, WUI_TK_FONT_MONO, 400u, csz, clh, th->fg,
                                clip_y0, clip_y1);
                wui_tk_canvas_pop_clip(paint);

                if (has_out) {
                    int oy = wui_tk_sat_i32((int64_t)y + src_h);
                    wui_tk_canvas_rect(paint, pixel_rect(body_x, oy, body_w, out_h),
                                       th->surface);
                    wui_tk_canvas_rect(paint, pixel_rect(body_x, oy, body_w, 1),
                                       wui_tk_color_scale_alpha(th->border, 0.55f));
                    wui_tk_color ocol = nb_output_looks_error(out, olen) ? th->error : th->fg_muted;
                    wui_tk_canvas_push_clip(paint, pixel_rect(body_x + 12, oy + 8, body_w - 24, out_h - 12));
                    draw_text_lines(paint, body_x + 12, oy + 8, body_w - 24,
                                    out, olen, WUI_TK_FONT_MONO, 400u, csz, clh, ocol,
                                    clip_y0, clip_y1);
                    wui_tk_canvas_pop_clip(paint);
                }
            }
        } else {
            int mh = 0;
            if (cache && i < cache->md_count && cache->md_entries[i].parsed) {
                mh = layout_md_doc(paint, &v->widget, th, &cache->md_entries[i].doc, csz,
                                   body_x + 4, y + 4, body_w - 8, clip_y0, clip_y1);
            } else {
                const char *src = cell->source ? cell->source : "";
                wsap_md_doc mdoc = { 0 };
                wsap_md_parse(src, strlen(src), &mdoc);
                mh = layout_md_doc(paint, &v->widget, th, &mdoc, csz,
                                   body_x + 4, y + 4, body_w - 8, clip_y0, clip_y1);
                wsap_md_free(&mdoc);
            }
            cell_h = wui_tk_sat_i32((int64_t)mh + 8);
            if (cell_h < clh + 8) cell_h = clh + 8;
        }
        if (cache && i < cache->height_count) {
            cache->cell_heights[i] = cell_h;
        }

        if (paint && active && (int64_t)cell_top + cell_h >= clip_y0 && cell_top <= clip_y1) {
            wui_tk_canvas_rect(paint, pixel_rect(x0, cell_top, 3, cell_h), th->accent);
        }

        if (out_active_top && active) {
            *out_active_top = wui_tk_sat_i32((int64_t)cell_top - y_origin);
            *out_active_bot = wui_tk_sat_i32((int64_t)cell_top + cell_h - y_origin);
        }
        if (out_hit && hit_pos && wui_tk_custom_contains(&v->widget,
                (wui_tk_rect2f){ 0, (float)cell_top, hit_width, (float)((int64_t)cell_h + 18) }, *hit_pos)) {
            *out_hit = i;
        }
        y = wui_tk_sat_i32((int64_t)y + cell_h + 18);
    }
    int total = wui_tk_sat_i32((int64_t)y - y_origin);
    if (cache) {
        cache->cached_total_h = total;
        cache->heights_valid = true;
    }
    return total;
}

enum nb_toolbar_btn {
    NB_BTN_RUN = 0,
    NB_BTN_INTERRUPT = 1,
    NB_BTN_RESTART = 2,
    NB_BTN_SAVE = 3,
    NB_BTN_COUNT = 4,
};

static const char *const NB_BTN_LABELS[NB_BTN_COUNT] = {
    "Run",
    "Interrupt",
    "Restart",
    "Save",
};

static void nb_toolbar_layout(const wui_tk_widget *widget,
                              wui_tk_rect2f bounds,
                              int hdr_h,
                              wui_tk_rect2f out_rects[NB_BTN_COUNT])
{
    int btn_h = hdr_h - 10;
    if (btn_h < 18) btn_h = 18;
    int y = (hdr_h - btn_h) / 2;
    float x = bounds.width - 12;
    for (int i = NB_BTN_COUNT - 1; i >= 0; i--) {
        const char *lbl = NB_BTN_LABELS[i];
        float tw = measure_text_w(widget, WUI_TK_FONT_REGULAR, 500u, false, 11.5f, lbl, strlen(lbl));
        int bw = (int)ceilf(tw) + 16;
        if (bw < 46) bw = 46;
        x -= bw;
        out_rects[i] = (wui_tk_rect2f){ x, (float)y, (float)bw, (float)btn_h };
        x -= 6;
    }
}

static int nb_toolbar_hit(const wsap_notebook_view *v,
                          wui_tk_rect2f bounds,
                          int hdr_h,
                          wui_tk_vec2f pos)
{
    if (hdr_h <= 0 || pos.y < 0 || pos.y >= hdr_h) {
        return -1;
    }
    wui_tk_rect2f rects[NB_BTN_COUNT];
    nb_toolbar_layout(&v->widget, bounds, hdr_h, rects);
    for (int i = 0; i < NB_BTN_COUNT; i++) {
        if (rects[i].x >= 4 && wui_tk_custom_contains(&v->widget, rects[i], pos)) {
            return i;
        }
    }
    return -1;
}

static int nb_header_h(const wsap_notebook_view *v, wui_tk_rect2f bounds)
{
    (void)v;
    return bounds.height > WSAP_NB_HEADER_H * 3 ? WSAP_NB_HEADER_H : 0;
}

static int nb_measure_total(wsap_notebook_view *v)
{
    if (!v->nb.cell_count) return 0;
    int cw = 0;
    int x0 = nb_content_origin_x(wui_tk_custom_bounds(&v->widget), &cw);
    bool heights_valid = false;
    struct wsap_nb_layout_cache *cache = nb_sync_layout_cache(v, cw, &heights_valid);
    if (heights_valid && cache) {
        return cache->cached_total_h + 48;
    }
    return layout_notebook(NULL, v, 0, x0, cw, 0, 0, NULL, NULL, NULL, NULL) + 48;
}

static void nb_clamp_scroll(wsap_notebook_view *v, int total_h, int view_h)
{
    int max_scroll = total_h - view_h;
    v->scroll_y_px = (int)wui_tk_scroll_clamp(v->scroll_y_px, max_scroll, &v->scroll_remainder);
}

static void nb_ensure_active_visible(wsap_notebook_view *v)
{
    wui_tk_rect2f bounds = wui_tk_custom_bounds(&v->widget);
    int hdr_h = nb_header_h(v, bounds);
    int view_h = (int)bounds.height - hdr_h;
    if (view_h <= 0 || v->nb.cell_count == 0u) {
        return;
    }
    int cw = 0;
    int x0 = nb_content_origin_x(bounds, &cw);
    int top = 0, bot = 0;
    int total_h = layout_notebook(NULL, v, 0, x0, cw, 0, 0, NULL, NULL, &top, &bot) + 48;
    if (top + 20 < v->scroll_y_px) {
        v->scroll_y_px = top;
    } else if (bot + 40 > v->scroll_y_px + view_h) {
        v->scroll_y_px = bot + 40 - view_h;
    }
    nb_clamp_scroll(v, total_h, view_h);
}

static void nb_layout(wui_tk_widget *widget, wui_tk_rect2f bounds)
{
    wsap_notebook_view *v = WUI_TK_CONTAINER_OF(widget, wsap_notebook_view, widget);
    int header = nb_header_h(v, bounds);
    wui_tk_rect2f body = {0, (float)header, bounds.width, bounds.height - header};
    int content = v->nb.cell_count && bounds.width > 0 ? nb_measure_total(v) : 0;
    if (bounds.width > 0 || !v->nb.cell_count) nb_clamp_scroll(v, content, (int)body.height);
    wsap_scrollbar_layout_vertical(&v->scrollbar, widget, body, content, v->scroll_y_px);
}

static void nb_paint(const wui_tk_widget *widget, wui_tk_canvas *canvas)
{
    wsap_notebook_view *v = WUI_TK_CONTAINER_OF((wui_tk_widget *)widget, wsap_notebook_view, widget);
    const wsap_theme *th = resolve_theme(v->theme);
    wui_tk_rect2f bounds = canvas->bounds;
    wui_tk_canvas_rect(canvas, bounds, th->bg);
    if (bounds.width <= 0 || bounds.height <= 0) {
        return;
    }

    int hdr_h = nb_header_h(v, bounds);
    if (hdr_h > 0) {
        wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ 0, 0, bounds.width, (float)hdr_h }, th->panel);
        wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ 0, (float)(hdr_h - 1), bounds.width, 1 }, th->border);

        wui_tk_rect2f btn_rects[NB_BTN_COUNT];
        nb_toolbar_layout(&v->widget, bounds, hdr_h, btn_rects);
        float left_max = btn_rects[0].x - 12;

        bool running = wsap_notebook_kernel_running(&v->nb);
        if (left_max > 40) {
            wui_tk_color dot_c = running ? th->git_added : th->fg_muted;
            wui_tk_canvas_circle(canvas, wui_tk_vec2f_make(16, (float)(hdr_h / 2)), 3,
                                 wui_tk_color_scale_alpha(dot_c, (running ? 235.0f : 150.0f) / 255.0f));

            const char *kernel = (v->nb.kernel_name && v->nb.kernel_name[0]) ? v->nb.kernel_name
                               : (v->nb.language && v->nb.language[0]) ? v->nb.language
                               : "notebook";
            char meta[192];
            if (left_max >= 230) {
                snprintf(meta, sizeof(meta), "%s  ·  %zu cell%s  ·  Kernel: %s",
                         kernel, v->nb.cell_count, v->nb.cell_count == 1u ? "" : "s",
                         running ? "running" : "idle");
            } else {
                snprintf(meta, sizeof(meta), "Kernel: %s", running ? "running" : "idle");
            }
            wui_tk_rect2f mbox = { 26, (float)((hdr_h - 15) / 2), left_max - 26, 15 };
            wui_tk_canvas_push_clip(canvas, mbox);
            draw_text(canvas, mbox, meta, strlen(meta),
                      WUI_TK_FONT_REGULAR, 400u, false, 12.0f, th->fg_muted);
            wui_tk_canvas_pop_clip(canvas);
        }

        bool can_run = (v->nb.active_cell < v->nb.cell_count &&
                        v->nb.cells[v->nb.active_cell].kind == WSAP_CELL_CODE);
        bool can_save = (v->source_path && v->source_path[0]);
        for (int i = 0; i < NB_BTN_COUNT; i++) {
            wui_tk_rect2f br = btn_rects[i];
            if (br.x < 4) continue;
            bool enabled = (i == NB_BTN_RUN) ? can_run
                         : (i == NB_BTN_INTERRUPT) ? running
                         : (i == NB_BTN_SAVE) ? can_save
                         : true;
            bool accent = (i == NB_BTN_RUN && enabled);
            wui_tk_color fill = accent ? th->accent : th->elevated;
            wui_tk_color stroke = accent ? th->accent : th->border;
            wui_tk_color fg = accent ? th->accent_fg : (enabled ? th->fg : th->fg_muted);
            if (!enabled && !accent) {
                fill = wui_tk_color_scale_alpha(th->elevated, 0.55f);
                stroke = wui_tk_color_scale_alpha(th->border, 0.55f);
            }
            wui_tk_canvas_rounded_rect(canvas, br, 4, fill);
            wui_tk_canvas_stroke(canvas, br, 4, 1, stroke);
            const char *lbl = NB_BTN_LABELS[i];
            float tw = measure_text_w(&v->widget, WUI_TK_FONT_REGULAR, 500u, false, 11.5f, lbl, strlen(lbl));
            float tx = br.x + (br.width - tw) / 2;
            if (tx < br.x + 4) tx = br.x + 4;
            wui_tk_rect2f tbox = { tx, br.y + (br.height - 15) / 2, br.width - (tx - br.x), 15 };
            draw_text(canvas, tbox, lbl, strlen(lbl),
                      WUI_TK_FONT_REGULAR, 500u, false, 11.5f, fg);
        }
    }

    wui_tk_rect2f body = { 0, (float)hdr_h, bounds.width, bounds.height - hdr_h };
    if (v->nb.cell_count == 0u) {
        wsap_scrollbar_reset(&v->scrollbar, &v->widget);
        v->scroll_y_px = 0;
        v->scroll_remainder = 0;
        draw_centered_text(canvas, body, "Empty notebook",
                           v->font_size_px, th->fg_muted);
        return;
    }

    if (v->scroll_y_px != 0) {
        nb_clamp_scroll(v, nb_measure_total(v), (int)body.height);
    }
    int cw = 0;
    int x0 = nb_content_origin_x(bounds, &cw);
    wui_tk_canvas_push_clip(canvas, body);
    int total_h = layout_notebook(canvas, v, hdr_h + 24 - v->scroll_y_px, x0, cw,
                                  hdr_h - 64, (int)bounds.height + 64,
                                  NULL, NULL, NULL, NULL) + 48;
    wsap_scrollbar_vertical(&v->scrollbar, canvas, th, body, total_h, v->scroll_y_px);
    wui_tk_canvas_pop_clip(canvas);
}

static bool nb_event(wui_tk_widget *widget, const wui_tk_custom_event *event)
{
    const wui_tk_ui_event *ev = event ? event->raw : NULL;
    wsap_notebook_view *v = WUI_TK_CONTAINER_OF(widget, wsap_notebook_view, widget);
    if (!ev) {
        return false;
    }
    bool pressed = focus_on_press(widget, ev);
    wui_tk_rect2f bounds = wui_tk_custom_bounds(widget);
    int hdr_h = nb_header_h(v, bounds);
    int view_h = (int)bounds.height - hdr_h;

    if (document_scrollbar_event(&v->scrollbar, widget, ev,
                                 &v->scroll_y_px, &v->scroll_remainder)) return true;
    if (ev->kind == WUI_TK_EVENT_POINTER) {
        const wui_tk_pointer_event *p = &ev->data.pointer;
        if (p->kind == WUI_TK_POINTER_SCROLL) {
            float dy = wui_tk_scroll_delta(event, wui_tk_vec2f_splat(56)).y;
            if (dy == 0.0f) return false;
            int delta = wui_tk_scroll_accumulate(&v->scroll_remainder, dy);
            int before = v->scroll_y_px;
            v->scroll_y_px = wui_tk_sat_i32((int64_t)before + delta);
            nb_clamp_scroll(v, nb_measure_total(v), view_h);
            if (before != v->scroll_y_px) {
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            }
            return true;
        }
        if (pressed) {
            int hit_btn = nb_toolbar_hit(v, bounds, hdr_h, event->pos);
            if (hit_btn >= 0) {
                if (hit_btn == NB_BTN_RUN) {
                    if (v->nb.active_cell < v->nb.cell_count &&
                        v->nb.cells[v->nb.active_cell].kind == WSAP_CELL_CODE) {
                        wsap_notebook_run_cell(&v->nb, v->nb.active_cell, NULL);
                        wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                    }
                } else if (hit_btn == NB_BTN_INTERRUPT) {
                    if (wsap_notebook_kernel_interrupt(&v->nb)) {
                        wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                    }
                } else if (hit_btn == NB_BTN_RESTART) {
                    wsap_notebook_kernel_restart(&v->nb);
                    wsap_notebook_clear_outputs(&v->nb);
                    v->nb.next_exec_count = 1;
                    wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                } else if (hit_btn == NB_BTN_SAVE) {
                    if (v->source_path && v->source_path[0]) {
                        wsap_notebook_save(&v->nb, v->source_path);
                        wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                    }
                }
                return true;
            }
            wui_tk_rect2f body = { 0, (float)hdr_h, bounds.width, bounds.height - hdr_h };
            if (v->nb.cell_count > 0u && wui_tk_custom_contains(widget, body, event->pos)) {
                int cw = 0;
                int x0 = nb_content_origin_x(bounds, &cw);
                size_t hit = SIZE_MAX;
                layout_notebook(NULL, v, hdr_h + 24 - v->scroll_y_px, x0, cw,
                                0, 0, &event->pos, &hit, NULL, NULL);
                if (hit != SIZE_MAX && hit < v->nb.cell_count) {
                    v->nb.active_cell = hit;
                    wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                    return true;
                }
            }
        }
        return false;
    }

    if (ev->kind == WUI_TK_EVENT_KEY && ev->data.key.pressed) {
        switch ((wui_tk_ui_key)ev->data.key.key) {
        case WUI_TK_UI_KEY_UP:
            if (v->nb.active_cell > 0u) {
                v->nb.active_cell--;
                nb_ensure_active_visible(v);
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            }
            return true;
        case WUI_TK_UI_KEY_DOWN:
            if (v->nb.active_cell + 1u < v->nb.cell_count) {
                v->nb.active_cell++;
                nb_ensure_active_visible(v);
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            }
            return true;
        case WUI_TK_UI_KEY_PAGE_UP:
        case WUI_TK_UI_KEY_PAGE_DOWN: {
            int page = document_page(view_h);
            int delta = ev->data.key.key == WUI_TK_UI_KEY_PAGE_DOWN ? page : -page;
            v->scroll_remainder = 0;
            v->scroll_y_px = wui_tk_sat_i32((int64_t)v->scroll_y_px + delta);
            nb_clamp_scroll(v, nb_measure_total(v), view_h);
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        }
        case WUI_TK_UI_KEY_HOME:
            v->scroll_remainder = 0.0f;
            v->scroll_y_px = 0;
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        case WUI_TK_UI_KEY_END: {
            int total_h = nb_measure_total(v);
            v->scroll_remainder = 0.0f;
            v->scroll_y_px = total_h > view_h ? total_h - view_h : 0;
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        }
        default:
            break;
        }
    }
    return false;
}

static void nb_destroy_cb(wui_tk_widget *widget)
{
    wsap_notebook_view *v = WUI_TK_CONTAINER_OF(widget, wsap_notebook_view, widget);
    nb_layout_cache_destroy(v->layout_cache);
    v->layout_cache = NULL;
    wsap_notebook_free(&v->nb);
    free(v->source_path);
    v->source_path = NULL;
}

static wui_tk_cursor nb_cursor(const wui_tk_widget *widget, wui_tk_vec2f pos)
{
    const wsap_notebook_view *v = WUI_TK_CONTAINER_OF((wui_tk_widget *)widget,
                                                      wsap_notebook_view, widget);
    wui_tk_rect2f bounds = wui_tk_custom_bounds(widget);
    int hdr_h = nb_header_h(v, bounds);
    if (nb_toolbar_hit(v, bounds, hdr_h, pos) >= 0) {
        return WUI_TK_CURSOR_HAND;
    }
    return WUI_TK_CURSOR_ARROW;
}

static const wui_tk_widget_ops WSAP_NOTEBOOK_VIEW_OPS = {
    .name = "wsap_notebook_view",
    .layout = nb_layout,
    .event = nb_event,
    .destroy = nb_destroy_cb,
    .paint = nb_paint,
    .cursor = nb_cursor,
    .clip_children = true,
};

void wsap_notebook_view_init(wsap_notebook_view *v, const char *path,
                             const wsap_theme *theme, wui_tk_font_session *fonts, float font_size_px)
{
    if (!v) {
        return;
    }
    memset(v, 0, sizeof(*v));
    v->source_path = dup_cstr(path);
    v->theme = resolve_theme(theme);
    v->fonts = fonts;
    v->font_size_px = (isfinite(font_size_px) && font_size_px > 0.0f)
        ? font_size_px : WSAP_DEFAULT_BUFFER_FONT_SIZE;
    wsap_notebook_init(&v->nb);
    if (path && path[0]) {
        wsap_notebook_load(&v->nb, path);
    }
    wui_tk_widget_init(&v->widget, &WSAP_NOTEBOOK_VIEW_OPS, v);
    wui_tk_widget_set_focusable(&v->widget, true);
    wui_tk_widget_set_class(&v->widget, "wsap-notebook-view");
}

void wsap_notebook_view_set_theme(wsap_notebook_view *v, const wsap_theme *theme)
{
    if (!v) {
        return;
    }
    v->theme = resolve_theme(theme);
    wui_tk_widget_invalidate_flags(&v->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

void wsap_notebook_view_destroy(wsap_notebook_view *v)
{
    if (!v) {
        return;
    }
    wui_tk_widget_destroy(&v->widget);
}

/* -------------------------------------------------------------------------
 * 5. wsap_git_graph_view
 * ------------------------------------------------------------------------- */

typedef struct wsap_git_lane_row {
    uint32_t in_mask;
    uint32_t out_mask;
    uint8_t col;
    uint8_t edge_count;
    uint8_t edge_from[WSAP_GIT_MAX_EDGES];
    uint8_t edge_to[WSAP_GIT_MAX_EDGES];
    bool is_merge;
} git_lane_row;

static uint8_t build_git_lanes(const wsap_git_commit_info *commits,
                               size_t count,
                               git_lane_row *rows)
{
    char active[WSAP_GIT_MAX_LANES][41];
    memset(active, 0, sizeof(active));
    uint8_t max_lane = 0u;

    for (size_t i = 0u; i < count; i++) {
        const wsap_git_commit_info *c = &commits[i];
        git_lane_row *row = &rows[i];
        memset(row, 0, sizeof(*row));

        uint32_t in_mask = 0u;
        int col = -1;
        for (uint32_t l = 0u; l < WSAP_GIT_MAX_LANES; l++) {
            if (active[l][0]) {
                in_mask |= (1u << l);
                if (col < 0 && c->hash[0] && strcmp(active[l], c->hash) == 0) {
                    col = (int)l;
                }
            }
        }
        if (col < 0) {
            for (uint32_t l = 0u; l < WSAP_GIT_MAX_LANES; l++) {
                if (!active[l][0]) {
                    col = (int)l;
                    break;
                }
            }
            if (col < 0) {
                col = (int)(WSAP_GIT_MAX_LANES - 1u);
            }
        }
        if ((uint8_t)col > max_lane) {
            max_lane = (uint8_t)col;
        }
        row->in_mask = in_mask;
        row->col = (uint8_t)col;
        row->is_merge = (c->parent_count > 1u);

        /* Assign parent hashes to lanes and record branch/merge connectors. */
        active[col][0] = '\0';
        for (uint8_t p = 0u; p < c->parent_count && p < 4u; p++) {
            const char *ph = c->parent_hashes[p];
            if (!ph[0]) {
                continue;
            }
            int existing = -1;
            for (uint32_t l = 0u; l < WSAP_GIT_MAX_LANES; l++) {
                if (active[l][0] && strcmp(active[l], ph) == 0) {
                    existing = (int)l;
                    break;
                }
            }
            if (p == 0u) {
                if (existing >= 0 && existing != col) {
                    if (row->edge_count < WSAP_GIT_MAX_EDGES) {
                        row->edge_from[row->edge_count] = (uint8_t)col;
                        row->edge_to[row->edge_count] = (uint8_t)existing;
                        row->edge_count++;
                    }
                } else {
                    memcpy(active[col], ph, 41u);
                }
            } else {
                int target = existing;
                if (target < 0) {
                    for (uint32_t l = 0u; l < WSAP_GIT_MAX_LANES; l++) {
                        if (!active[l][0]) {
                            target = (int)l;
                            memcpy(active[target], ph, 41u);
                            break;
                        }
                    }
                }
                if (target >= 0 && target != col) {
                    if ((uint8_t)target > max_lane) {
                        max_lane = (uint8_t)target;
                    }
                    if (row->edge_count < WSAP_GIT_MAX_EDGES) {
                        row->edge_from[row->edge_count] = (uint8_t)col;
                        row->edge_to[row->edge_count] = (uint8_t)target;
                        row->edge_count++;
                    }
                }
            }
        }

        uint32_t out_mask = 0u;
        for (uint32_t l = 0u; l < WSAP_GIT_MAX_LANES; l++) {
            if (active[l][0]) {
                out_mask |= (1u << l);
                if ((uint8_t)l > max_lane) {
                    max_lane = (uint8_t)l;
                }
            }
        }
        row->out_mask = out_mask;
    }
    return (uint8_t)(max_lane + 1u);
}

static wui_tk_color git_lane_color(const wsap_theme *th, unsigned lane)
{
    wui_tk_color palette[8] = {
        th->accent,
        th->git_added,
        th->git_modified,
        th->info,
        th->tok[3].a ? th->tok[3] : th->warning,
        th->tok[6].a ? th->tok[6] : th->hint,
        th->git_deleted,
        th->tok[9].a ? th->tok[9] : th->accent_hover,
    };
    wui_tk_color c = palette[lane % 8u];
    return c.a ? c : th->accent;
}

static int git_row_h(const wsap_git_graph_view *v)
{
    int rh = (int)ceilf(v->font_size_px * 2.0f);
    return rh < 26 ? 26 : rh;
}

static wui_tk_rect2f git_list_area(wui_tk_rect2f bounds, int row_h)
{
    int header = bounds.height > row_h * 3 ? WSAP_GIT_HEADER_H : 0;
    return (wui_tk_rect2f){ 0, (float)header, bounds.width, bounds.height - header };
}

static void git_layout(wui_tk_widget *widget, wui_tk_rect2f bounds)
{
    wsap_git_graph_view *v = WUI_TK_CONTAINER_OF(widget, wsap_git_graph_view, widget);
    int rh = git_row_h(v);
    wui_tk_rect2f list = git_list_area(bounds, rh);
    grid_scroll(&v->scroll_row, &v->scroll_in_row, rh, v->commit_count, list.height, 0);
    wsap_scrollbar_layout_vertical(&v->scrollbar, widget, list, (double)v->commit_count * rh,
                                   (double)v->scroll_row * rh + v->scroll_in_row);
}

static const char *git_row_tooltip(const wui_tk_widget *widget, wui_tk_vec2f pos)
{
    wsap_git_graph_view *v = WUI_TK_CONTAINER_OF((wui_tk_widget *)widget, wsap_git_graph_view, widget);
    int rh = git_row_h(v);
    int header = (int)git_list_area(wui_tk_custom_bounds(widget), rh).y;
    if (pos.y < header) return NULL;
    int row = v->scroll_row + grid_index(widget, pos.y, header - v->scroll_in_row, rh);
    if (row < 0 || (size_t)row >= v->commit_count) return NULL;
    const wsap_git_commit_info *c = &v->commits[row];
    char stats[64] = "";
    if (c->shortstat.available)
        snprintf(stats, sizeof(stats), "  ·  -%zu +%zu", c->shortstat.deletions, c->shortstat.additions);
    snprintf(v->tooltip, sizeof(v->tooltip), "%s  ·  %s%s\n%s", c->short_hash,
             c->author ? c->author : "", stats, c->summary ? c->summary : "");
    return v->tooltip;
}

static void git_stat_cell(wui_tk_canvas *canvas, wui_tk_rect2f box, float size,
                          char sign, size_t count, wui_tk_color color)
{
    char text[32];
    int n = snprintf(text, sizeof(text), "%c%zu", sign, count);
    if (n <= 0) return;
    size_t len = (size_t)n < sizeof(text) ? (size_t)n : sizeof(text) - 1u;
    float width = measure_text_w(canvas->pixels->widget, WUI_TK_FONT_MONO, 400u, false,
                                 size, text, len);
    box.x += fmaxf(0, box.width - width);
    box.width = fminf(box.width, width);
    draw_text(canvas, box, text, len, WUI_TK_FONT_MONO, 400u, false, size, color);
}

/* Fit at grapheme boundaries so long subjects and author names don't run
 * together or end in half a glyph at the column edge. */
static void git_cell_text(wui_tk_canvas *canvas, wui_tk_rect2f box, const char *text,
                          float size, bool bold, wui_tk_color color)
{
    const wui_tk_widget *widget = canvas->pixels->widget;
    wui_tk_text_spec spec = { .role = bold ? WUI_TK_FONT_BOLD : WUI_TK_FONT_REGULAR,
                              .weight = bold ? 600u : 400u, .size = size };
    wui_tk_str str = wui_tk_cstr(text);
    float width;
    size_t fit = wsap_elide_text(widget, spec, str, box.width, &width);
    if (fit < str.len) {
        str.len = fit;
        wui_tk_rect2f tail = box;
        tail.x += width;
        tail.width -= width;
        wui_tk_canvas_text(canvas, tail, WUI_TK_LIT("…"), color, spec);
    }
    if (str.len) wui_tk_canvas_text(canvas, box, str, color, spec);
}

static void git_paint(const wui_tk_widget *widget, wui_tk_canvas *canvas)
{
    wsap_git_graph_view *v = WUI_TK_CONTAINER_OF((wui_tk_widget *)widget, wsap_git_graph_view, widget);
    const wsap_theme *th = resolve_theme(v->theme);
    wui_tk_rect2f bounds = canvas->bounds;
    wui_tk_canvas_rect(canvas, bounds, th->bg);
    if (bounds.width <= 0 || bounds.height <= 0) {
        return;
    }

    float fsize = v->font_size_px;
    int rh = git_row_h(v);

    if (v->commit_count == 0u || !v->commits) {
        wsap_scrollbar_reset(&v->scrollbar, &v->widget);
        draw_centered_text(canvas, bounds, "No commits to display",
                           fsize, th->fg_muted);
        return;
    }

    const git_lane_row *rows = v->lane_rows;
    if (!rows) {
        return;
    }
    uint8_t lane_count = v->lane_count >= 1u ? v->lane_count : 1u;

    int lane_step = 14;
    int graph_x = 18;
    int graph_w = (int)lane_count * lane_step + 14;
    if (graph_w < 40) graph_w = 40;
    if (graph_w > bounds.width / 3) {
        graph_w = (int)bounds.width / 3;
    }
    float meta_size = fmaxf(1.0f, fsize - 1.0f);
    float mono_adv = measure_text_w(widget, WUI_TK_FONT_MONO, 400u, false, meta_size, "M", 1u);
    int hash_x = graph_x + graph_w + 8;
    int hash_w = (int)ceilf(mono_adv * 8.5f);
    /* Keep the counters aligned across rows, even while scrolling. On a
     * narrow split retain the subject and counts ahead of author and hash. */
    size_t max_lines = 9999;
    for (size_t i = 0; i < v->commit_count; ++i) {
        wsap_git_shortstat stat = v->commits[i].shortstat;
        if (stat.deletions > max_lines) max_lines = stat.deletions;
        if (stat.additions > max_lines) max_lines = stat.additions;
    }
    int digits = 1;
    do { digits++; } while ((max_lines /= 10) != 0);
    float counter = ceilf(mono_adv * digits) + 1;
    float stats_w = counter * 2 + 10;
    if (bounds.width - hash_x - hash_w - stats_w < 118) hash_w = 0;
    int msg_x = hash_x + (hash_w ? hash_w + 14 : 0);
    float available = bounds.width - msg_x - 14;
    int author_w = available > stats_w + 350 ? 160 : (available > stats_w + 238 ? 110 : 0);
    float stats_end = bounds.width - 14 - (author_w ? author_w + 20 : 0);
    bool show_stats = available >= stats_w + 68;
    float msg_w = stats_end - msg_x - (show_stats ? stats_w + 12 : 0);

    wui_tk_rect2f list_area = git_list_area(bounds, rh);
    int hdr_h = (int)list_area.y;
    if (hdr_h > 0) {
        wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ 0, 0, bounds.width, (float)hdr_h }, th->panel);
        wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ 0, (float)(hdr_h - 1), bounds.width, 1 }, th->border);
        int hy = (hdr_h - 14) / 2;
        draw_text(canvas, pixel_rect(graph_x, hy, graph_w, 14),
                  "Graph", 5u, WUI_TK_FONT_BOLD, 600u, false, 11.0f, th->fg_muted);
        if (hash_w > 0)
            draw_text(canvas, pixel_rect(hash_x, hy, hash_w, 14),
                      "Commit", 6u, WUI_TK_FONT_BOLD, 600u, false, 11.0f, th->fg_muted);
        if (msg_w > 0) {
            draw_text(canvas, (wui_tk_rect2f){ (float)msg_x, (float)hy, msg_w, 14 },
                      "Message", 7u, WUI_TK_FONT_BOLD, 600u, false, 11.0f, th->fg_muted);
        }
        if (show_stats) {
            draw_text(canvas, (wui_tk_rect2f){ stats_end - stats_w, (float)hy, stats_w, 14 },
                      "Changes", 7u, WUI_TK_FONT_BOLD, 600u, false, 11.0f, th->fg_muted);
        }
        if (author_w > 0) {
            draw_text(canvas,
                      (wui_tk_rect2f){ bounds.width - author_w - 12, (float)hy, (float)author_w, 14 },
                      "Author", 6u, WUI_TK_FONT_BOLD, 600u, false, 11.0f, th->fg_muted);
        }
    }

    wui_tk_canvas_push_clip(canvas, list_area);

    git_layout(&v->widget, bounds);
    double vis_r_d = ceil(((double)list_area.height + (double)v->scroll_in_row) / (double)rh);
    size_t vis_rows = isfinite(vis_r_d) && vis_r_d > 0.0
        ? (vis_r_d > (double)v->commit_count ? v->commit_count : (size_t)vis_r_d) : 0u;
    size_t start_row = v->scroll_row > 0 ? (size_t)v->scroll_row : 0u;
    size_t end_row = (start_row < v->commit_count && vis_rows < v->commit_count - start_row)
        ? start_row + vis_rows : v->commit_count;

    wui_tk_color sel_bg = wui_tk_color_scale_alpha(th->selection, 0.55f);
    for (size_t i = start_row; i < end_row; i++) {
        const wsap_git_commit_info *c = &v->commits[i];
        const git_lane_row *lr = &rows[i];
        float y = hdr_h - v->scroll_in_row + (float)(i - start_row) * rh;
        float cy = y + rh * 0.5f;
        bool is_sel = (i == v->selected);
        wui_tk_color sel_rgb = wui_tk_rgb(th->selection.r, th->selection.g, th->selection.b);
        wui_tk_color row_bg = is_sel
            ? wui_tk_color_lerp(th->bg, sel_rgb, (float)sel_bg.a / 255.0f)
            : th->bg;

        if (is_sel) {
            wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ 0, y, bounds.width, (float)rh }, sel_bg);
            wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ 0, y, 2, (float)rh }, th->accent);
        }

        bool clip_lanes = (int)lane_count * lane_step + 14 > graph_w;
        if (clip_lanes)
            wui_tk_canvas_push_clip(canvas, (wui_tk_rect2f){ 0, y, (float)(hash_x - 4), (float)rh });
        /* Vertical lane connectors entering top half and leaving bottom half. */
        for (uint32_t l = 0u; l < lane_count; l++) {
            int lx = graph_x + (int)l * lane_step + 4;
            wui_tk_color lcol = git_lane_color(th, l);
            if (lr->in_mask & (1u << l)) {
                wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ (float)(lx - 1), y, 2, cy - y }, lcol);
            }
            if (lr->out_mask & (1u << l)) {
                wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ (float)(lx - 1), cy, 2, (y + rh) - cy }, lcol);
            }
        }

        /* Branch / merge connectors drawn as crisp elbow polylines. */
        if (canvas->pixels->scene) {
            for (uint8_t e = 0u; e < lr->edge_count; e++) {
                float fx = (float)(graph_x + (int)lr->edge_from[e] * lane_step + 4);
                float tx = (float)(graph_x + (int)lr->edge_to[e] * lane_step + 4);
                wui_tk_vec2f pts[3] = {
                    { fx, (float)cy },
                    { fx, (float)(cy + rh / 4) },
                    { tx, (float)(y + rh) },
                };
                wui_tk_scene_style st = {
                    .color = git_lane_color(th, lr->edge_to[e]),
                };
                float scale = wui_tk_widget_scale(widget);
                for (size_t p = 0; p < 3; p++) {
                    pts[p].x *= scale;
                    pts[p].y *= scale;
                }
                wui_tk_scene_add_path_px(canvas->pixels->scene, pts, 3u, false, false, 2.0f * scale, &st);
            }

            /* Commit node circle on top of lane strokes. */
            int nx = graph_x + (int)lr->col * lane_step + 4;
            wui_tk_color ncol = git_lane_color(th, lr->col);
            if (is_sel) {
                wui_tk_canvas_circle(canvas, (wui_tk_vec2f){ (float)nx, cy }, 7,
                                     wui_tk_color_scale_alpha(th->accent, 0.35f));
            }
            if (lr->is_merge) {
                wui_tk_canvas_circle(canvas, (wui_tk_vec2f){ (float)nx, cy }, 5, ncol);
                wui_tk_canvas_circle(canvas, (wui_tk_vec2f){ (float)nx, cy }, 2, row_bg);
            } else {
                wui_tk_canvas_circle(canvas, (wui_tk_vec2f){ (float)nx, cy }, 4, ncol);
            }
        }

        if (clip_lanes) wui_tk_canvas_pop_clip(canvas);
        /* Keep both text sizes centered on the commit node. The canvas
         * snaps each edge once, after converting to device pixels. */
        float meta_y = cy - (fsize + 1) * 0.5f;
        float msg_y = cy - (fsize + 2) * 0.5f;
        const char *sh = c->short_hash[0] ? c->short_hash : c->hash;
        size_t sh_len = strlen(sh);
        if (!c->short_hash[0] && sh_len > 7u) {
            sh_len = 7u;
        }
        if (hash_w > 0)
            draw_text(canvas, (wui_tk_rect2f){ (float)hash_x, meta_y, (float)hash_w, fsize + 1 },
                      sh, sh_len, WUI_TK_FONT_MONO, 400u, false,
                      meta_size, is_sel ? th->fg : th->accent);

        if (show_stats && c->shortstat.available) {
            wui_tk_rect2f box = { stats_end - stats_w, meta_y, counter, fsize + 1 };
            git_stat_cell(canvas, box, meta_size, '-', c->shortstat.deletions, th->git_deleted);
            box.x = stats_end - counter;
            git_stat_cell(canvas, box, meta_size, '+', c->shortstat.additions, th->git_added);
        }

        if (c->summary && c->summary[0] && msg_w > 0) {
            wui_tk_canvas_push_clip(canvas, (wui_tk_rect2f){ (float)msg_x, y, msg_w, (float)rh });
            git_cell_text(canvas, (wui_tk_rect2f){ (float)msg_x, msg_y, msg_w, fsize + 2 },
                          c->summary, fsize, is_sel, th->fg);
            wui_tk_canvas_pop_clip(canvas);
        }

        if (c->author && c->author[0] && author_w > 0) {
            float ax = bounds.width - author_w - 12;
            wui_tk_canvas_push_clip(canvas, (wui_tk_rect2f){ ax, y, (float)author_w, (float)rh });
            git_cell_text(canvas, (wui_tk_rect2f){ ax, meta_y, (float)author_w, fsize + 1 },
                          c->author, meta_size, false, th->fg_muted);
            wui_tk_canvas_pop_clip(canvas);
        }

        wui_tk_canvas_rect(canvas, (wui_tk_rect2f){ 0, y + rh - 1, bounds.width, 1 },
                           wui_tk_color_scale_alpha(th->border, 0.25f));
    }

    wsap_scrollbar_paint_thumb(&v->scrollbar, canvas->pixels, th);
    wui_tk_canvas_pop_clip(canvas);
}

static bool git_event(wui_tk_widget *widget, const wui_tk_custom_event *event)
{
    const wui_tk_ui_event *ev = event ? event->raw : NULL;
    wsap_git_graph_view *v = WUI_TK_CONTAINER_OF(widget, wsap_git_graph_view, widget);
    if (!ev || v->commit_count == 0u) {
        return false;
    }
    int rh = git_row_h(v);
    wui_tk_rect2f bounds = wui_tk_custom_bounds(widget);
    wui_tk_rect2f list = git_list_area(bounds, rh);
    int hdr_h = (int)list.y;
    int vis_rows = (int)list.height / rh;
    if (vis_rows < 1) vis_rows = 1;

    if (grid_scrollbar_event(&v->scrollbar, widget, ev, &v->scroll_row, &v->scroll_in_row,
                             rh, v->commit_count, bounds.height - hdr_h)) return true;
    if (ev->kind == WUI_TK_EVENT_POINTER) {
        const wui_tk_pointer_event *p = &ev->data.pointer;
        if (p->kind == WUI_TK_POINTER_SCROLL) {
            float dy = grid_scroll_delta(event, (float)rh, (float)rh).y;
            if (dy == 0.0f) return false;
            if (grid_scroll(&v->scroll_row, &v->scroll_in_row, rh, v->commit_count,
                            bounds.height - hdr_h, dy)) {
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            }
            return true;
        }
        if ((p->kind == WUI_TK_POINTER_PRESS || p->kind == WUI_TK_POINTER_RELEASE) &&
            p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
            size_t idx = SIZE_MAX;
            if (wui_tk_custom_contains(widget, list, event->pos)) {
                int64_t row = (int64_t)v->scroll_row + grid_index(widget, event->pos.y, hdr_h - v->scroll_in_row, rh);
                if (row >= 0) idx = (size_t)row;
            }
            if (p->kind == WUI_TK_POINTER_RELEASE) {
                if (!wui_tk_widget_is_captured(widget)) return false;
                wui_tk_widget_release_pointer(widget);
                if (idx == v->selected && idx < v->commit_count && v->on_open_commit)
                    v->on_open_commit(v->open_commit_ud, v->commits[idx].hash);
                return true;
            }
            if (idx >= v->commit_count) return false;
            v->selected = idx;
            wui_tk_widget_focus(widget);
            if (v->on_open_commit) wui_tk_widget_capture_pointer(widget);
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        }
        return false;
    }

    if (ev->kind == WUI_TK_EVENT_KEY && ev->data.key.pressed) {
        switch ((wui_tk_ui_key)ev->data.key.key) {
        case WUI_TK_UI_KEY_ENTER:
        case WUI_TK_UI_KEY_KP_ENTER:
            if (!v->on_open_commit || v->selected >= v->commit_count) return false;
            v->on_open_commit(v->open_commit_ud, v->commits[v->selected].hash);
            return true;
        case WUI_TK_UI_KEY_UP:
            if (v->selected > 0u) v->selected--;
            break;
        case WUI_TK_UI_KEY_DOWN:
            if (v->selected + 1u < v->commit_count) v->selected++;
            break;
        case WUI_TK_UI_KEY_PAGE_UP:
            v->selected = (v->selected > (size_t)vis_rows) ? (v->selected - (size_t)vis_rows) : 0u;
            break;
        case WUI_TK_UI_KEY_PAGE_DOWN:
            v->selected += (size_t)vis_rows;
            if (v->selected >= v->commit_count) v->selected = v->commit_count - 1u;
            break;
        case WUI_TK_UI_KEY_HOME:
            v->selected = 0u;
            break;
        case WUI_TK_UI_KEY_END:
            v->selected = v->commit_count - 1u;
            break;
        default:
            return false;
        }
        grid_reveal(&v->scroll_row, &v->scroll_in_row, rh, v->commit_count,
                    bounds.height - hdr_h, v->selected);
        wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
        return true;
    }
    return false;
}

static void clear_git_commits(wsap_git_graph_view *v)
{
    free(v->lane_rows);
    v->lane_rows = NULL;
    v->lane_count = 0u;
    wsap_git_commits_free(v->commits, v->commit_count);
    v->commits = NULL;
    v->commit_count = 0u;
    v->selected = 0u;
    v->scroll_row = 0;
    v->scroll_in_row = 0.0f;
}

static void git_destroy_cb(wui_tk_widget *widget)
{
    clear_git_commits(WUI_TK_CONTAINER_OF(widget, wsap_git_graph_view, widget));
}

static const wui_tk_widget_ops WSAP_GIT_GRAPH_VIEW_OPS = {
    .name = "wsap_git_graph_view",
    .layout = git_layout,
    .tooltip = git_row_tooltip,
    .event = git_event,
    .destroy = git_destroy_cb,
    .paint = git_paint,
    .clip_children = true,
};

void wsap_git_graph_view_init(wsap_git_graph_view *v, const wsap_theme *theme,
                              wui_tk_font_session *fonts, float font_size_px)
{
    if (!v) {
        return;
    }
    memset(v, 0, sizeof(*v));
    v->theme = resolve_theme(theme);
    v->fonts = fonts;
    v->font_size_px = (isfinite(font_size_px) && font_size_px > 0.0f)
        ? font_size_px : WSAP_DEFAULT_BUFFER_FONT_SIZE;
    wui_tk_widget_init(&v->widget, &WSAP_GIT_GRAPH_VIEW_OPS, v);
    wui_tk_widget_set_focusable(&v->widget, true);
    wui_tk_widget_set_class(&v->widget, "wsap-git-graph-view");
}

void wsap_git_graph_view_set_commits(wsap_git_graph_view *v,
                                     const wsap_git_commit_info *commits,
                                     size_t count)
{
    if (!v) return;
    wsap_git_commit_info *copy = NULL;
    git_lane_row *rows = NULL;
    if (!commits) count = 0;
    if (count > 0) {
        if (count > SIZE_MAX / sizeof(*copy) || count > SIZE_MAX / sizeof(*rows)) return;
        copy = calloc(count, sizeof(*copy));
        rows = malloc(count * sizeof(*rows));
        if (!copy || !rows) {
            free(copy);
            free(rows);
            return;
        }
        for (size_t i = 0; i < count; ++i) {
            copy[i] = commits[i];
            copy[i].body = NULL;
            copy[i].author = dup_cstr(commits[i].author);
            copy[i].summary = dup_cstr(commits[i].summary);
            if ((commits[i].author && !copy[i].author) ||
                (commits[i].summary && !copy[i].summary)) {
                wsap_git_commits_free(copy, i + 1);
                free(rows);
                return;
            }
        }
    }
    /* A release must not open a different commit at the same row after a refresh. */
    wui_tk_widget_release_pointer(&v->widget);
    wsap_scrollbar_reset(&v->scrollbar, &v->widget);
    clear_git_commits(v);
    v->commits = copy;
    v->commit_count = count;
    v->lane_rows = rows;
    if (count) v->lane_count = build_git_lanes(copy, count, rows);
    wui_tk_widget_invalidate_flags(&v->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

void wsap_git_graph_view_set_theme(wsap_git_graph_view *v, const wsap_theme *theme)
{
    if (!v) {
        return;
    }
    v->theme = resolve_theme(theme);
    wui_tk_widget_invalidate_flags(&v->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

void wsap_git_graph_view_destroy(wsap_git_graph_view *v)
{
    if (!v) {
        return;
    }
    wui_tk_widget_destroy(&v->widget);
}
