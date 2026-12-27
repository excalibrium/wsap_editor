#define _POSIX_C_SOURCE 200809L

#include "ui/viewer_widgets.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <wui_tk/color.h>
#include <wui_tk/font.h>
#include <wui_tk/scene.h>

#define WSAP_GIT_MAX_LANES 16u
#define WSAP_GIT_MAX_EDGES 4u
#define WSAP_IMG_BAR_H 28
#define WSAP_TABLE_BAR_H 24
#define WSAP_GIT_HEADER_H 26
#define WSAP_NB_HEADER_H 34
#define WSAP_SCROLLBAR_W 6
#define WSAP_MAX_MD_LIST_DEPTH 8

/* -------------------------------------------------------------------------
 * Shared helpers
 * ------------------------------------------------------------------------- */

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

static float clamp_f32(float v, float lo, float hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

/* Maps pointer wheel events across lines, float delta, scroll_y, and wheel buttons. */
static int scroll_steps_from_pointer(const wui_tk_pointer_event *p)
{
    if (p->scroll_lines != 0) {
        return -p->scroll_lines;
    }
    if (p->scroll_delta != 0.0f) {
        return p->scroll_delta > 0.0f ? -3 : 3;
    }
    if (p->scroll_y != 0.0f) {
        return p->scroll_y > 0.0f ? -3 : 3;
    }
    if (p->button == WUI_TK_POINTER_WHEEL_UP) {
        return -3;
    }
    if (p->button == WUI_TK_POINTER_WHEEL_DOWN) {
        return 3;
    }
    return 0;
}

static int hscroll_steps_from_pointer(const wui_tk_pointer_event *p)
{
    if (p->scroll_x != 0.0f) {
        return p->scroll_x > 0.0f ? 3 : -3;
    }
    if (p->button == WUI_TK_POINTER_WHEEL_LEFT) {
        return -3;
    }
    if (p->button == WUI_TK_POINTER_WHEEL_RIGHT) {
        return 3;
    }
    if (p->mods & WUI_TK_UI_MOD_SHIFT) {
        return scroll_steps_from_pointer(p);
    }
    return 0;
}

static uint8_t *read_file_bytes(const char *path, size_t *out_len)
{
    if (out_len) {
        *out_len = 0u;
    }
    if (!path || !path[0]) {
        return NULL;
    }
    FILE *fp = fopen(path, "rb");
    if (!fp) {
        return NULL;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    long sz = ftell(fp);
    if (sz <= 0 || fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        return NULL;
    }
    uint8_t *buf = malloc((size_t)sz + 1u);
    if (!buf) {
        fclose(fp);
        return NULL;
    }
    size_t got = fread(buf, 1u, (size_t)sz, fp);
    fclose(fp);
    buf[got] = '\0';
    if (out_len) {
        *out_len = got;
    }
    return buf;
}

static size_t utf8_codepoint_count(const char *s, size_t len)
{
    size_t n = 0u;
    for (size_t i = 0u; i < len; i++) {
        if (((unsigned char)s[i] & 0xC0u) != 0x80u) {
            n++;
        }
    }
    return n;
}

static float measure_text_w(wui_tk_font_session *fonts,
                          wui_tk_font_role role,
                          uint32_t weight,
                          bool italic,
                          float size_px,
                          const char *s,
                          size_t len)
{
    if (!s || len == 0u || size_px <= 0.0f) {
        return 0.0f;
    }
    if (fonts) {
        wui_tk_font_text_style st = {
            .role = role,
            .weight = weight,
            .italic = italic,
            .size_px = size_px,
            .device_pixel_ratio = 1.0f,
        };
        wui_tk_font_text_extent ext = { 0 };
        if (wui_tk_font_measure_text_px(fonts, &st, wui_tk_str_from(s, len), 0.0f, &ext) == WUI_TK_OK) {
            return ext.width_px;
        }
    }
    bool is_mono = (role == WUI_TK_FONT_MONO || role == WUI_TK_FONT_MONO_BOLD);
    float avg = is_mono ? 0.60f : (weight >= 600u ? 0.56f : 0.52f);
    return (float)utf8_codepoint_count(s, len) * size_px * avg;
}

static float measure_mono_advance(wui_tk_font_session *fonts, float size_px)
{
    float w = measure_text_w(fonts, WUI_TK_FONT_MONO, 400u, false, size_px, "M", 1u);
    return w >= 4.0f ? w : size_px * 0.60f;
}

static void draw_text_px(wui_tk_paint_context *paint,
                         wui_tk_font_session *fonts,
                         wui_tk_rect2i box,
                         const char *s,
                         size_t len,
                         wui_tk_font_role role,
                         uint32_t weight,
                         bool italic,
                         float size_px,
                         float line_h_px,
                         float wrap_w_px,
                         wui_tk_color color)
{
    if (!paint || !paint->scene || !s || len == 0u || color.a == 0u ||
        box.width <= 0 || box.height <= 0 || size_px <= 0.0f) {
        return;
    }
    float clamped_size = clamp_f32(size_px, 1.0f, WUI_TK_SCENE_TEXT_MAX_SIZE_PX);
    float lh = line_h_px > 0.0f ? line_h_px : clamped_size;
    if (fonts) {
        wui_tk_scene_text_style tst = {
            .role = role,
            .weight = weight > 1000u ? 1000u : weight,
            .italic = italic,
            .size_px = clamped_size,
            .line_height_px = lh,
            .wrap_width_px = wrap_w_px > 0.0f ? wrap_w_px : 0.0f,
            .color = color,
        };
        wui_tk_scene_add_text_run_px(paint->scene, box, wui_tk_str_from(s, len), &tst);
    } else {
        int adv = (int)(clamped_size * 0.60f + 0.5f);
        if (adv < 5) adv = 5;
        int ch = (int)(lh + 0.5f);
        if (ch < 8) ch = 8;
        uint16_t flags = WUI_TK_GRID_TEXT_PLAIN;
        if (weight >= 600u || role == WUI_TK_FONT_BOLD || role == WUI_TK_FONT_MONO_BOLD) {
            flags |= WUI_TK_GRID_TEXT_BOLD;
        }
        if (italic) {
            flags |= WUI_TK_GRID_TEXT_ITALIC;
        }
        wui_tk_grid_text_style gs = {
            .advance = adv,
            .cell_h = ch,
            .flags = flags,
        };
        wui_tk_paint_text(paint, box, gs, color, wui_tk_str_from(s, len));
    }
}

static void draw_centered_text(wui_tk_paint_context *paint,
                               wui_tk_font_session *fonts,
                               wui_tk_rect2i area,
                               const char *msg,
                               float size_px,
                               wui_tk_color color)
{
    if (!msg || !msg[0] || area.width <= 0 || area.height <= 0) {
        return;
    }
    size_t len = strlen(msg);
    float tw = measure_text_w(fonts, WUI_TK_FONT_REGULAR, 400u, false, size_px, msg, len);
    int lh = (int)(size_px * 1.4f + 0.5f);
    int x = area.x + (area.width - (int)ceilf(tw)) / 2;
    int y = area.y + (area.height - lh) / 2;
    if (x < area.x + 8) x = area.x + 8;
    wui_tk_rect2i box = { x, y, area.width - (x - area.x), lh };
    draw_text_px(paint, fonts, box, msg, len, WUI_TK_FONT_REGULAR, 400u, false,
                 size_px, (float)lh, 0.0f, color);
}

static void draw_vscrollbar(wui_tk_paint_context *paint,
                            wui_tk_rect2i viewport,
                            int content_h,
                            int scroll_y,
                            const wsap_theme *th)
{
    if (!paint || !th || viewport.height <= 0 || content_h <= viewport.height) {
        return;
    }
    int track_pad = 4;
    int track_h = viewport.height - track_pad * 2;
    if (track_h < 16) {
        return;
    }
    int max_scroll = content_h - viewport.height;
    int thumb_h = (int)((int64_t)track_h * viewport.height / content_h);
    if (thumb_h < 24) thumb_h = 24;
    if (thumb_h > track_h) thumb_h = track_h;
    int travel = track_h - thumb_h;
    int thumb_y = viewport.y + track_pad + (max_scroll > 0 ? (int)((int64_t)scroll_y * travel / max_scroll) : 0);
    wui_tk_rect2i thumb = {
        viewport.x + viewport.width - WSAP_SCROLLBAR_W - 4,
        thumb_y,
        WSAP_SCROLLBAR_W,
        thumb_h,
    };
    wui_tk_paint_rounded_rect(paint, thumb, WSAP_SCROLLBAR_W / 2,
                              wui_tk_color_scale_alpha(th->fg_muted, 0.35f));
}

static size_t trim_trailing_newlines(const char *s, size_t len)
{
    while (len > 0u && (s[len - 1u] == '\n' || s[len - 1u] == '\r')) {
        len--;
    }
    return len;
}

static void draw_text_lines(wui_tk_paint_context *paint,
                            wui_tk_font_session *fonts,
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
            wui_tk_rect2i lr = { x, cy, max_w, line_h };
            draw_text_px(paint, fonts, lr, text + pos, seg_len,
                         role, weight, false, size_px, (float)line_h, 0.0f, color);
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
                                  wsap_md_span_kind kind)
{
    md_run_style st = base;
    switch (kind) {
    case WSAP_MD_SPAN_BOLD:
        st.role = WUI_TK_FONT_BOLD;
        st.weight = 700u;
        st.color = th->fg;
        break;
    case WSAP_MD_SPAN_ITALIC:
        st.italic = true;
        break;
    case WSAP_MD_SPAN_CODE:
        st.role = WUI_TK_FONT_MONO;
        st.weight = 400u;
        st.italic = false;
        st.color = th->tok[4].a ? th->tok[4] : th->accent;
        st.is_code = true;
        break;
    case WSAP_MD_SPAN_LINK:
        st.color = th->accent;
        st.is_link = true;
        break;
    }
    return st;
}

/* Renders or measures one inline segment, wrapping at word boundaries. */
static void flow_md_segment(wui_tk_paint_context *paint,
                            wui_tk_font_session *fonts,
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
        float tw = measure_text_w(fonts, st.role, st.weight, st.italic, draw_size, text + i, tlen);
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
                    wui_tk_rect2i pill = { draw_x, *cur_y + 2, pill_w, line_h - 4 };
                    wui_tk_paint_rounded_rect(paint, pill, 3, th->panel);
                    draw_x += code_pad;
                    avail_w -= code_pad * 2;
                }
                if (avail_w > 0) {
                    int draw_w = text_w < avail_w ? text_w : avail_w;
                    wui_tk_rect2i tr = { draw_x, *cur_y, draw_w + 2, line_h };
                    draw_text_px(paint, fonts, tr, text + i, tlen,
                                 st.role, st.weight, st.italic,
                                 draw_size, (float)line_h, 0.0f, st.color);
                    if (st.is_link && !is_ws) {
                        wui_tk_rect2i ul = {
                            draw_x, *cur_y + line_h - 3, draw_w, 1,
                        };
                        wui_tk_paint_rect(paint, ul, wui_tk_color_scale_alpha(th->accent, 0.72f));
                    }
                }
            }
        }
        *cur_x += adv;
        i = j;
    }
}

/* Lays out and optionally paints a Markdown block's text + inline spans.
 * Returns total height in pixels. */
static int flow_md_block_inline(wui_tk_paint_context *paint,
                                wui_tk_font_session *fonts,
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
        if (sstart + slen > len) {
            slen = len - sstart;
        }
        if (sstart > pos) {
            flow_md_segment(paint, fonts, th, blk->text + pos, sstart - pos,
                            base, size_px, line_h, x0, max_w, &cur_x, &cur_y,
                            clip_y0, clip_y1);
            pos = sstart;
        }
        if (sstart == pos && slen > 0u) {
            md_run_style sst = md_span_style(th, base, sp->kind);
            flow_md_segment(paint, fonts, th, blk->text + sstart, slen,
                            sst, size_px, line_h, x0, max_w, &cur_x, &cur_y,
                            clip_y0, clip_y1);
            pos = sstart + slen;
        }
    }
    if (pos < len) {
        flow_md_segment(paint, fonts, th, blk->text + pos, len - pos,
                        base, size_px, line_h, x0, max_w, &cur_x, &cur_y,
                        clip_y0, clip_y1);
    }
    return (cur_y - y0) + line_h;
}

static size_t split_md_table_cells(const char *line, const char **starts, size_t *lens, size_t max_cols)
{
    if (!line || max_cols == 0u) {
        return 0u;
    }
    size_t len = strlen(line);
    size_t i = 0u;
    if (i < len && line[i] == '|') {
        i++;
    }
    if (len > i && line[len - 1u] == '|') {
        len--;
    }
    size_t cols = 0u;
    while (i <= len && cols < max_cols) {
        size_t start = i;
        while (i < len && line[i] != '|') {
            i++;
        }
        size_t cs = start;
        size_t ce = i;
        while (cs < ce && (line[cs] == ' ' || line[cs] == '\t')) cs++;
        while (ce > cs && (line[ce - 1u] == ' ' || line[ce - 1u] == '\t')) ce--;
        starts[cols] = line + cs;
        lens[cols] = ce - cs;
        cols++;
        if (i >= len) {
            break;
        }
        i++;
    }
    return cols;
}

/* Lays out and optionally paints all blocks of doc inside [x0, x0 + content_w].
 * Returns total content height in pixels starting from y_origin. */
static int layout_md_doc(wui_tk_paint_context *paint,
                         wui_tk_font_session *fonts,
                         const wsap_theme *th,
                         const wsap_md_doc *doc,
                         int base_font_px,
                         int x0,
                         int y_origin,
                         int content_w,
                         int clip_y0,
                         int clip_y1)
{
    if (!doc || content_w < 40) {
        return 0;
    }
    float base_px = (float)(base_font_px > 0 ? base_font_px : 14);
    int base_lh = (int)ceilf(base_px * 1.55f);
    int y = y_origin;
    int ol_counts[WSAP_MAX_MD_LIST_DEPTH] = { 0 };
    bool prev_was_quote = false;
    bool prev_was_list = false;

    static const float h_scale[7] = { 1.0f, 1.85f, 1.50f, 1.28f, 1.12f, 1.00f, 0.92f };

    size_t i = 0u;
    while (i < doc->block_count) {
        const wsap_md_block *blk = &doc->blocks[i];

        if (blk->kind != WSAP_MD_LIST_ITEM) {
            memset(ol_counts, 0, sizeof(ol_counts));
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
            y += top_gap;
            wui_tk_color hcol = (lvl == 6) ? th->fg_muted : th->fg;
            md_run_style hst = md_base_style(th, WUI_TK_FONT_BOLD, 700u, false, hcol);
            int bh = flow_md_block_inline(paint, fonts, th, blk, hst, hsz, hlh,
                                          x0, y, content_w, clip_y0, clip_y1);
            y += bh;
            if (lvl <= 2) {
                y += 5;
                if (paint && y >= clip_y0 && y <= clip_y1) {
                    wui_tk_paint_rect(paint, (wui_tk_rect2i){ x0, y, content_w, 1 },
                                      wui_tk_color_scale_alpha(th->border, 0.70f));
                }
                y += (int)(base_px * 0.70f);
            } else {
                y += (int)(base_px * 0.45f);
            }
            i++;
            break;
        }
        case WSAP_MD_PARAGRAPH: {
            md_run_style pst = md_base_style(th, WUI_TK_FONT_REGULAR, 400u, false, th->fg);
            int bh = flow_md_block_inline(paint, fonts, th, blk, pst, base_px, base_lh,
                                          x0, y, content_w, clip_y0, clip_y1);
            y += bh + (int)(base_px * 0.72f);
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
            int block_h = pad_y * 2 + lang_h + lines * clh;
            if (paint && y + block_h >= clip_y0 && y <= clip_y1) {
                wui_tk_rect2i bg = { x0, y, content_w, block_h };
                wui_tk_paint_rounded_rect(paint, bg, 6, th->panel);
                if (has_lang) {
                    float lsz = fmaxf(10.0f, base_px * 0.76f);
                    size_t llen = strlen(blk->lang);
                    float lw = measure_text_w(fonts, WUI_TK_FONT_MONO, 400u, false, lsz,
                                              blk->lang, llen);
                    int lx = x0 + content_w - pad_x - (int)ceilf(lw);
                    if (lx < x0 + pad_x) lx = x0 + pad_x;
                    draw_text_px(paint, fonts,
                                 (wui_tk_rect2i){ lx, y + 6, (int)ceilf(lw) + 4, (int)ceilf(lsz * 1.3f) },
                                 blk->lang, llen, WUI_TK_FONT_MONO, 400u, false,
                                 lsz, lsz * 1.3f, 0.0f, th->fg_muted);
                }
                wui_tk_paint_push_clip(paint, (wui_tk_rect2i){ x0 + pad_x, y + pad_y + lang_h,
                                                               content_w - pad_x * 2, lines * clh });
                draw_text_lines(paint, fonts, x0 + pad_x, y + pad_y + lang_h,
                                content_w - pad_x * 2, txt, tlen,
                                WUI_TK_FONT_MONO, 400u, csz, clh, th->fg,
                                clip_y0, clip_y1);
                wui_tk_paint_pop_clip(paint);
            }
            y += block_h + (int)(base_px * 0.80f);
            i++;
            break;
        }
        case WSAP_MD_QUOTE: {
            int pad_top = prev_was_quote ? 2 : 4;
            int bar_y0 = y;
            y += pad_top;
            md_run_style qst = md_base_style(th, WUI_TK_FONT_REGULAR, 400u, false, th->fg_muted);
            int qx = x0 + 16;
            int qw = content_w - 16;
            int bh = flow_md_block_inline(paint, fonts, th, blk, qst, base_px, base_lh,
                                          qx, y, qw > 20 ? qw : 20, clip_y0, clip_y1);
            y += bh + 4;
            bool next_is_quote = (i + 1u < doc->block_count && doc->blocks[i + 1u].kind == WSAP_MD_QUOTE);
            if (!next_is_quote) {
                y += (int)(base_px * 0.55f);
            }
            int bar_h = y - bar_y0 - (next_is_quote ? 0 : (int)(base_px * 0.55f));
            if (paint && bar_y0 + bar_h >= clip_y0 && bar_y0 <= clip_y1) {
                wui_tk_paint_rect(paint, (wui_tk_rect2i){ x0 + 2, bar_y0, 3, bar_h }, th->accent);
            }
            prev_was_quote = true;
            i++;
            break;
        }
        case WSAP_MD_LIST_ITEM: {
            int depth = clamp_i32((int)blk->level, 0, WSAP_MAX_MD_LIST_DEPTH - 1);
            for (int d = depth + 1; d < WSAP_MAX_MD_LIST_DEPTH; d++) {
                ol_counts[d] = 0;
            }
            int indent = 22 + depth * 20;
            if (!prev_was_list) {
                y += 2;
            }
            if (blk->ordered) {
                ol_counts[depth]++;
                char num[24];
                int nn = snprintf(num, sizeof(num), "%d.", ol_counts[depth]);
                if (paint && nn > 0 && y + base_lh >= clip_y0 && y <= clip_y1) {
                    float nw = measure_text_w(fonts, WUI_TK_FONT_REGULAR, 400u, false,
                                              base_px, num, (size_t)nn);
                    int nx = x0 + indent - 8 - (int)ceilf(nw);
                    if (nx < x0) nx = x0;
                    draw_text_px(paint, fonts,
                                 (wui_tk_rect2i){ nx, y, (int)ceilf(nw) + 4, base_lh },
                                 num, (size_t)nn, WUI_TK_FONT_REGULAR, 400u, false,
                                 base_px, (float)base_lh, 0.0f, th->fg_muted);
                }
            } else {
                ol_counts[depth] = 0;
                if (paint && paint->scene && y + base_lh >= clip_y0 && y <= clip_y1) {
                    wui_tk_vec2i dot = { x0 + indent - 11, y + base_lh / 2 };
                    int r = (depth == 0) ? 3 : 2;
                    wui_tk_color dc = (depth == 0) ? th->accent : th->fg_muted;
                    wui_tk_scene_add_circle_px(paint->scene, dot, r, dc, 255u);
                }
            }
            md_run_style lst = md_base_style(th, WUI_TK_FONT_REGULAR, 400u, false, th->fg);
            int lw = content_w - indent;
            int bh = flow_md_block_inline(paint, fonts, th, blk, lst, base_px, base_lh,
                                          x0 + indent, y, lw > 20 ? lw : 20, clip_y0, clip_y1);
            y += bh + 4;
            bool next_is_list = (i + 1u < doc->block_count && doc->blocks[i + 1u].kind == WSAP_MD_LIST_ITEM);
            if (!next_is_list) {
                y += (int)(base_px * 0.50f);
            }
            prev_was_list = true;
            i++;
            break;
        }
        case WSAP_MD_RULE: {
            y += (int)(base_px * 0.70f);
            if (paint && y >= clip_y0 && y <= clip_y1) {
                wui_tk_paint_rect(paint, (wui_tk_rect2i){ x0, y, content_w, 1 }, th->border);
            }
            y += (int)(base_px * 0.90f);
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
                if (paint && y + row_h >= clip_y0 && y <= clip_y1) {
                    if (is_hdr) {
                        wui_tk_paint_rect(paint, (wui_tk_rect2i){ x0, y, table_w, row_h }, th->panel);
                    }
                    size_t nc = split_md_table_cells(rb->text, tmp_s, tmp_l, max_cols);
                    for (size_t c = 0u; c < nc; c++) {
                        int cx = x0 + (int)c * col_w + 10;
                        int cw = col_w - 16;
                        if (cw > 0 && tmp_l[c] > 0u) {
                            wui_tk_paint_push_clip(paint, (wui_tk_rect2i){ cx, y, cw, row_h });
                            int ty = y + (row_h - (int)ceilf(base_px * 1.2f)) / 2;
                            draw_text_px(paint, fonts, (wui_tk_rect2i){ cx, ty, cw, row_h },
                                         tmp_s[c], tmp_l[c],
                                         is_hdr ? WUI_TK_FONT_BOLD : WUI_TK_FONT_REGULAR,
                                         is_hdr ? 700u : 400u, false,
                                         base_px * 0.94f, base_px * 1.2f, 0.0f, th->fg);
                            wui_tk_paint_pop_clip(paint);
                        }
                    }
                    wui_tk_color rule_col = is_hdr ? th->border : wui_tk_color_scale_alpha(th->border, 0.45f);
                    wui_tk_paint_rect(paint, (wui_tk_rect2i){ x0, y + row_h - 1, table_w, 1 }, rule_col);
                }
                y += row_h;
            }
            y += (int)(base_px * 0.80f);
            i = run_end;
            break;
        }
        }
    }
    return y - y_origin;
}

/* -------------------------------------------------------------------------
 * 1. wsap_md_view
 * ------------------------------------------------------------------------- */

static int md_content_origin_x(wui_tk_rect2i bounds, int *out_w)
{
    int pad_x = 32;
    int avail = bounds.width - pad_x * 2;
    if (avail < 120) {
        pad_x = 12;
        avail = bounds.width - pad_x * 2;
    }
    int max_prose = 840;
    if (avail > max_prose) {
        *out_w = max_prose;
        return (bounds.width - max_prose) / 2;
    }
    *out_w = avail > 40 ? avail : 40;
    return pad_x;
}

static void md_clamp_scroll(wsap_md_view *v)
{
    int view_h = v->widget.bounds.height;
    int max_scroll = v->content_h_px - view_h;
    if (max_scroll < 0) max_scroll = 0;
    v->scroll_y_px = clamp_i32(v->scroll_y_px, 0, max_scroll);
}

static void md_measure_content(wsap_md_view *v)
{
    if (!v || v->widget.bounds.width <= 0) {
        return;
    }
    const wsap_theme *th = resolve_theme(v->theme);
    int content_w = 0;
    int x0 = md_content_origin_x(v->widget.bounds, &content_w);
    int h = layout_md_doc(NULL, v->fonts, th, &v->doc, v->font_size_px,
                          x0, 28, content_w, 0, 0);
    v->content_h_px = h + 56;
}

static void md_paint(const wui_tk_widget *widget, wui_tk_paint_context *paint)
{
    wsap_md_view *v = WUI_TK_CONTAINER_OF((wui_tk_widget *)widget, wsap_md_view, widget);
    const wsap_theme *th = resolve_theme(v->theme);
    wui_tk_rect2i bounds = wui_tk_paint_bounds(paint);
    wui_tk_paint_rect(paint, bounds, th->bg);
    if (bounds.width <= 0 || bounds.height <= 0) {
        return;
    }

    if (v->doc.block_count == 0u) {
        draw_centered_text(paint, v->fonts, bounds, "Empty Markdown document",
                           (float)(v->font_size_px > 0 ? v->font_size_px : 14), th->fg_muted);
        return;
    }

    int content_w = 0;
    int x0 = md_content_origin_x(bounds, &content_w);
    wui_tk_paint_push_clip(paint, bounds);
    int h = layout_md_doc(paint, v->fonts, th, &v->doc, v->font_size_px,
                          x0, 28 - v->scroll_y_px, content_w,
                          -64, bounds.height + 64);
    v->content_h_px = h + 56;
    md_clamp_scroll(v);
    draw_vscrollbar(paint, bounds, v->content_h_px, v->scroll_y_px, th);
    wui_tk_paint_pop_clip(paint);
}

static void md_layout(wui_tk_widget *widget, wui_tk_rect2i bounds)
{
    widget->bounds = bounds;
    wsap_md_view *v = WUI_TK_CONTAINER_OF(widget, wsap_md_view, widget);
    md_measure_content(v);
    md_clamp_scroll(v);
}

static bool md_event(wui_tk_widget *widget, const wui_tk_ui_event *ev)
{
    wsap_md_view *v = WUI_TK_CONTAINER_OF(widget, wsap_md_view, widget);
    if (!ev) {
        return false;
    }
    if (ev->kind == WUI_TK_EVENT_POINTER) {
        const wui_tk_pointer_event *p = &ev->data.pointer;
        if (p->kind == WUI_TK_POINTER_SCROLL) {
            int steps = scroll_steps_from_pointer(p);
            if (steps != 0) {
                wsap_md_view_scroll(v, steps * 48);
                return true;
            }
        }
        return false;
    }
    if (ev->kind == WUI_TK_EVENT_KEY && ev->data.key.pressed) {
        int page = v->widget.bounds.height > 80 ? (v->widget.bounds.height * 4) / 5 : 240;
        switch ((wui_tk_ui_key)ev->data.key.key) {
        case WUI_TK_UI_KEY_UP:
            wsap_md_view_scroll(v, -48);
            return true;
        case WUI_TK_UI_KEY_DOWN:
            wsap_md_view_scroll(v, 48);
            return true;
        case WUI_TK_UI_KEY_PAGE_UP:
            wsap_md_view_scroll(v, -page);
            return true;
        case WUI_TK_UI_KEY_PAGE_DOWN:
            wsap_md_view_scroll(v, page);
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
                       const wsap_theme *theme, wui_tk_font_session *fonts, int font_size_px)
{
    if (!v) {
        return;
    }
    memset(v, 0, sizeof(*v));
    v->source_path = dup_cstr(path);
    v->theme = resolve_theme(theme);
    v->fonts = fonts;
    v->font_size_px = font_size_px > 0 ? font_size_px : 14;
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
    wsap_md_free(&v->doc);
    wsap_md_parse(src ? src : "", src ? len : 0u, &v->doc);
    v->scroll_y_px = 0;
    md_measure_content(v);
    md_clamp_scroll(v);
    wui_tk_widget_invalidate_flags(&v->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

void wsap_md_view_scroll(wsap_md_view *v, int delta_px)
{
    if (!v) {
        return;
    }
    if (v->content_h_px == 0 && v->widget.bounds.width > 0) {
        md_measure_content(v);
    }
    v->scroll_y_px += delta_px;
    md_clamp_scroll(v);
    wui_tk_widget_invalidate_flags(&v->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

void wsap_md_view_scroll_edge(wsap_md_view *v, bool to_bottom)
{
    if (!v) {
        return;
    }
    if (to_bottom) {
        md_measure_content(v);
        int max_scroll = v->content_h_px - v->widget.bounds.height;
        v->scroll_y_px = max_scroll > 0 ? max_scroll : 0;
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

typedef struct img_argb_entry {
    const wsap_img_view *owner;
    uint32_t *argb;
    uint32_t width;
    uint32_t height;
    uint64_t gen;
} img_argb_entry;

static img_argb_entry *g_img_cache = NULL;
static size_t g_img_cache_count = 0u;
static size_t g_img_cache_cap = 0u;
static uint64_t g_next_img_gen = 1u;

static img_argb_entry *img_cache_find(const wsap_img_view *owner)
{
    for (size_t i = 0u; i < g_img_cache_count; i++) {
        if (g_img_cache[i].owner == owner) {
            return &g_img_cache[i];
        }
    }
    return NULL;
}

static void img_cache_remove(const wsap_img_view *owner)
{
    for (size_t i = 0u; i < g_img_cache_count; i++) {
        if (g_img_cache[i].owner == owner) {
            free(g_img_cache[i].argb);
            g_img_cache[i] = g_img_cache[--g_img_cache_count];
            if (g_img_cache_count == 0u) {
                free(g_img_cache);
                g_img_cache = NULL;
                g_img_cache_cap = 0u;
            }
            return;
        }
    }
}

/* Converts straight RGBA8 bytes into premultiplied 0xAARRGGBB words required by
 * wui_tk_image_ref, caching the buffer across frames with a unique generation. */
static void img_cache_set(const wsap_img_view *owner, const struct wsap_image *img)
{
    img_cache_remove(owner);
    if (!owner || !img || !img->rgba || img->width == 0u || img->height == 0u) {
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
    for (size_t i = 0u; i < px_count; i++) {
        uint32_t r = rgba[i * 4u + 0u];
        uint32_t g = rgba[i * 4u + 1u];
        uint32_t b = rgba[i * 4u + 2u];
        uint32_t a = rgba[i * 4u + 3u];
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
    if (g_img_cache_count == g_img_cache_cap) {
        size_t ncap = g_img_cache_cap ? g_img_cache_cap * 2u : 4u;
        img_argb_entry *next = realloc(g_img_cache, ncap * sizeof(*next));
        if (!next) {
            free(argb);
            return;
        }
        g_img_cache = next;
        g_img_cache_cap = ncap;
    }
    g_img_cache[g_img_cache_count++] = (img_argb_entry){
        .owner = owner,
        .argb = argb,
        .width = img->width,
        .height = img->height,
        .gen = g_next_img_gen++,
    };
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
    int tile = 12;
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

static void img_paint(const wui_tk_widget *widget, wui_tk_paint_context *paint)
{
    wsap_img_view *v = WUI_TK_CONTAINER_OF((wui_tk_widget *)widget, wsap_img_view, widget);
    const wsap_theme *th = resolve_theme(v->theme);
    wui_tk_rect2i bounds = wui_tk_paint_bounds(paint);
    wui_tk_paint_rect(paint, bounds, th->bg);
    if (bounds.width <= 0 || bounds.height <= 0) {
        return;
    }

    int bar_h = bounds.height > WSAP_IMG_BAR_H * 2 ? WSAP_IMG_BAR_H : 0;
    wui_tk_rect2i canvas = { 0, 0, bounds.width, bounds.height - bar_h };
    const img_argb_entry *entry = img_cache_find(v);
    bool has_pixels = (entry && entry->argb && entry->width > 0u && entry->height > 0u);

    wui_tk_paint_push_clip(paint, canvas);
    if (has_pixels) {
        int dw = (int)lround((double)entry->width * v->view_state.zoom);
        int dh = (int)lround((double)entry->height * v->view_state.zoom);
        if (dw < 1) dw = 1;
        if (dh < 1) dh = 1;
        int dx = (canvas.width - dw) / 2 + v->pan_x;
        int dy = (canvas.height - dh) / 2 + v->pan_y;
        wui_tk_rect2i dst = { dx, dy, dw, dh };
        wui_tk_rect2i vis = wui_tk_rect2i_intersect(dst, canvas);
        draw_checkerboard(paint, vis, th);

        wui_tk_image_ref ref = {
            .pixels = entry->argb,
            .size = { (int32_t)entry->width, (int32_t)entry->height },
            .gen = entry->gen,
        };
        wui_tk_cpu_image_options opt = {
            .opacity = 255u,
            .flags = v->view_state.zoom < 1.99 ? (uint16_t)WUI_TK_OP_FLAG_IMAGE_LINEAR : 0u,
        };
        wui_tk_scene_add_cpu_image_rect_px(paint->scene, dst, &ref, &opt);
        wui_tk_paint_rect_stroke(paint, dst, 1, wui_tk_color_scale_alpha(th->border, 0.70f));
    } else {
        const char *title = v->is_svg
            ? "SVG preview unavailable (built without librsvg)"
            : "Unable to decode image";
        draw_centered_text(paint, v->fonts,
                           (wui_tk_rect2i){ 0, canvas.height / 2 - 22, canvas.width, 24 },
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
            draw_centered_text(paint, v->fonts,
                               (wui_tk_rect2i){ 0, canvas.height / 2 + 4, canvas.width, 20 },
                               sub, 12.0f, th->fg_muted);
        }
    }
    wui_tk_paint_pop_clip(paint);

    if (bar_h > 0) {
        wui_tk_rect2i bar = { 0, bounds.height - bar_h, bounds.width, bar_h };
        wui_tk_paint_rect(paint, bar, th->panel);
        wui_tk_paint_rect(paint, (wui_tk_rect2i){ 0, bar.y, bounds.width, 1 }, th->border);

        char left[256];
        const char *name = path_basename(v->source_path);
        if (has_pixels && v->is_svg && v->svg_info.has_viewbox) {
            snprintf(left, sizeof(left), "%s   %u x %u px   viewBox %.0f %.0f %.0f %.0f",
                     name, entry->width, entry->height,
                     v->svg_info.viewbox_x, v->svg_info.viewbox_y,
                     v->svg_info.viewbox_w, v->svg_info.viewbox_h);
        } else if (has_pixels) {
            snprintf(left, sizeof(left), "%s   %u x %u px",
                     name, entry->width, entry->height);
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
        int ty = bar.y + (bar_h - 16) / 2;
        draw_text_px(paint, v->fonts,
                     (wui_tk_rect2i){ 12, ty, bounds.width / 2, 18 },
                     left, strlen(left), WUI_TK_FONT_REGULAR, 400u, false,
                     12.0f, 16.0f, 0.0f, th->fg_muted);

        char right[128];
        if (has_pixels) {
            int pct = (int)lround(v->view_state.zoom * 100.0);
            snprintf(right, sizeof(right), "%d%%   wheel zoom  |  drag pan  |  0 reset  |  F fit", pct);
        } else {
            snprintf(right, sizeof(right), "SVG info");
        }
        size_t rlen = strlen(right);
        float rw = measure_text_w(v->fonts, WUI_TK_FONT_REGULAR, 400u, false, 12.0f, right, rlen);
        int rx = bounds.width - 12 - (int)ceilf(rw);
        if (rx > bounds.width / 2) {
            draw_text_px(paint, v->fonts,
                         (wui_tk_rect2i){ rx, ty, (int)ceilf(rw) + 4, 18 },
                         right, rlen, WUI_TK_FONT_REGULAR, 400u, false,
                         12.0f, 16.0f, 0.0f, th->fg_muted);
        }
    }
}

static bool img_event(wui_tk_widget *widget, const wui_tk_ui_event *ev)
{
    wsap_img_view *v = WUI_TK_CONTAINER_OF(widget, wsap_img_view, widget);
    if (!ev) {
        return false;
    }
    if (ev->kind == WUI_TK_EVENT_POINTER) {
        const wui_tk_pointer_event *p = &ev->data.pointer;
        if (p->kind == WUI_TK_POINTER_SCROLL) {
            int steps = scroll_steps_from_pointer(p);
            if (steps < 0) {
                wsap_image_view_zoom_in(&v->view_state);
            } else if (steps > 0) {
                wsap_image_view_zoom_out(&v->view_state);
            }
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        }
        if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
            v->dragging = true;
            v->drag_last = p->pos;
            wui_tk_widget_capture_pointer(widget);
            return true;
        }
        if (p->kind == WUI_TK_POINTER_MOTION && v->dragging) {
            v->pan_x += p->pos.x - v->drag_last.x;
            v->pan_y += p->pos.y - v->drag_last.y;
            v->drag_last = p->pos;
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        }
        if (p->kind == WUI_TK_POINTER_RELEASE && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
            v->dragging = false;
            wui_tk_widget_release_pointer(widget);
            return true;
        }
        return false;
    }
    if (ev->kind == WUI_TK_EVENT_KEY && ev->data.key.pressed) {
        const wui_tk_key_event *k = &ev->data.key;
        if (k->text == '+' || k->text == '=') {
            wsap_image_view_zoom_in(&v->view_state);
        } else if (k->text == '-') {
            wsap_image_view_zoom_out(&v->view_state);
        } else if (k->text == '0') {
            wsap_image_view_reset_zoom(&v->view_state);
            v->pan_x = 0;
            v->pan_y = 0;
        } else if (k->text == '1') {
            wsap_image_view_actual_size(&v->view_state);
            v->pan_x = 0;
            v->pan_y = 0;
        } else if (k->text == 'f' || k->text == 'F') {
            int vh = widget->bounds.height > WSAP_IMG_BAR_H * 2
                ? widget->bounds.height - WSAP_IMG_BAR_H
                : widget->bounds.height;
            if (widget->bounds.width > 0 && vh > 0) {
                wsap_image_view_fit_to_view(&v->view_state, v->image.width, v->image.height,
                                            (uint32_t)widget->bounds.width, (uint32_t)vh);
                v->pan_x = 0;
                v->pan_y = 0;
            }
        } else if (k->key == WUI_TK_UI_KEY_LEFT) {
            v->pan_x += 32;
        } else if (k->key == WUI_TK_UI_KEY_RIGHT) {
            v->pan_x -= 32;
        } else if (k->key == WUI_TK_UI_KEY_UP) {
            v->pan_y += 32;
        } else if (k->key == WUI_TK_UI_KEY_DOWN) {
            v->pan_y -= 32;
        } else {
            return false;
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

static wui_tk_cursor img_cursor(const wui_tk_widget *widget, wui_tk_vec2i pos)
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
    img_cache_remove(v);
    wsap_image_free(&v->image);
    free(v->source_path);
    v->source_path = NULL;
}

static const wui_tk_widget_ops WSAP_IMG_VIEW_OPS = {
    .name = "wsap_img_view",
    .event = img_event,
    .destroy = img_destroy_cb,
    .paint = img_paint,
    .cursor = img_cursor,
    .cancel_interaction = img_cancel_interaction,
    .clip_children = true,
};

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

    bool decoded = false;
    if (path && path[0]) {
        if (is_svg) {
            size_t len = 0u;
            uint8_t *bytes = read_file_bytes(path, &len);
            if (bytes) {
                wsap_svg_parse_info((const char *)bytes, len, &v->svg_info);
                decoded = wsap_svg_rasterize(bytes, len, 0u, 0u, &v->image);
                free(bytes);
            }
        } else {
            decoded = wsap_image_load_file(path, &v->image);
        }
    }
    if (decoded && v->image.rgba && v->image.width > 0u && v->image.height > 0u) {
        img_cache_set(v, &v->image);
    } else {
        decoded = false;
    }

    wui_tk_widget_init(&v->widget, &WSAP_IMG_VIEW_OPS, v);
    wui_tk_widget_set_focusable(&v->widget, true);
    wui_tk_widget_set_class(&v->widget, "wsap-img-view");
    return decoded;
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

static int table_row_hdr_w(const wsap_table_view *v)
{
    size_t digits = 2u;
    size_t n = v->doc.row_count;
    while (n >= 100u && digits < 8u) {
        n /= 10u;
        digits++;
    }
    return 18 + (int)digits * (int)ceilf((float)v->font_size_px * 0.62f);
}

static void table_ensure_focus_visible(wsap_table_view *v)
{
    if (v->doc.row_count == 0u || v->doc.col_count == 0u) {
        v->scroll_row = 0;
        v->scroll_col = 0;
        return;
    }
    int rh = v->row_h > 0 ? v->row_h : 26;
    int cw = v->col_w > 0 ? v->col_w : 136;
    int hdr_w = table_row_hdr_w(v);
    int bar_h = v->widget.bounds.height > rh * 3 ? WSAP_TABLE_BAR_H : 0;
    int vis_rows = (v->widget.bounds.height - rh - bar_h) / rh;
    int vis_cols = (v->widget.bounds.width - hdr_w) / cw;
    if (vis_rows < 1) vis_rows = 1;
    if (vis_cols < 1) vis_cols = 1;

    int fr = (int)v->doc.focus_row;
    int fc = (int)v->doc.focus_col;
    if (fr < v->scroll_row) v->scroll_row = fr;
    if (fr >= v->scroll_row + vis_rows) v->scroll_row = fr - vis_rows + 1;
    if (fc < v->scroll_col) v->scroll_col = fc;
    if (fc >= v->scroll_col + vis_cols) v->scroll_col = fc - vis_cols + 1;

    int max_r = (int)v->doc.row_count > vis_rows ? (int)v->doc.row_count - vis_rows : 0;
    int max_c = (int)v->doc.col_count > vis_cols ? (int)v->doc.col_count - vis_cols : 0;
    v->scroll_row = clamp_i32(v->scroll_row, 0, max_r);
    v->scroll_col = clamp_i32(v->scroll_col, 0, max_c);
}

static void table_paint(const wui_tk_widget *widget, wui_tk_paint_context *paint)
{
    wsap_table_view *v = WUI_TK_CONTAINER_OF((wui_tk_widget *)widget, wsap_table_view, widget);
    const wsap_theme *th = resolve_theme(v->theme);
    wui_tk_rect2i bounds = wui_tk_paint_bounds(paint);
    wui_tk_paint_rect(paint, bounds, th->bg);
    if (bounds.width <= 0 || bounds.height <= 0) {
        return;
    }

    int fsize = v->font_size_px > 0 ? v->font_size_px : 13;
    int rh = v->row_h > 0 ? v->row_h : 26;
    int cw = v->col_w > 0 ? v->col_w : 136;
    int bar_h = bounds.height > rh * 3 ? WSAP_TABLE_BAR_H : 0;

    if (v->doc.row_count == 0u || v->doc.col_count == 0u) {
        draw_centered_text(paint, v->fonts,
                           (wui_tk_rect2i){ 0, 0, bounds.width, bounds.height - bar_h },
                           "Empty table", (float)fsize, th->fg_muted);
        return;
    }

    int hdr_w = table_row_hdr_w(v);
    int grid_x = hdr_w;
    int grid_y = rh;
    int grid_w = bounds.width - grid_x;
    int grid_h = bounds.height - grid_y - bar_h;
    if (grid_w <= 0 || grid_h <= 0) {
        return;
    }

    wui_tk_color grid_line = wui_tk_color_scale_alpha(th->border, 0.55f);
    wui_tk_color sel_fill = wui_tk_color_scale_alpha(th->selection, 0.65f);

    size_t sr0 = 0u, sc0 = 0u, sr1 = 0u, sc1 = 0u;
    bool has_bounds = wsap_table_selection_bounds(&v->doc, &sr0, &sc0, &sr1, &sc1);
    bool multi_sel = has_bounds && (v->doc.has_selection || sr0 != sr1 || sc0 != sc1);

    int max_vis_rows = (grid_h + rh - 1) / rh;
    int max_vis_cols = (grid_w + cw - 1) / cw;
    int end_r = v->scroll_row + max_vis_rows;
    int end_c = v->scroll_col + max_vis_cols;
    if (end_r > (int)v->doc.row_count) end_r = (int)v->doc.row_count;
    if (end_c > (int)v->doc.col_count) end_c = (int)v->doc.col_count;

    /* Corner cell. */
    wui_tk_paint_rect(paint, (wui_tk_rect2i){ 0, 0, hdr_w, rh }, th->panel);
    wui_tk_paint_rect(paint, (wui_tk_rect2i){ hdr_w - 1, 0, 1, rh }, th->border);
    wui_tk_paint_rect(paint, (wui_tk_rect2i){ 0, rh - 1, hdr_w, 1 }, th->border);

    /* Pinned column headers. */
    wui_tk_paint_push_clip(paint, (wui_tk_rect2i){ grid_x, 0, grid_w, rh });
    wui_tk_paint_rect(paint, (wui_tk_rect2i){ grid_x, 0, grid_w, rh }, th->panel);
    for (int c = v->scroll_col; c < end_c; c++) {
        int x = grid_x + (c - v->scroll_col) * cw;
        bool active_col = has_bounds && (size_t)c >= sc0 && (size_t)c <= sc1;
        if (active_col) {
            wui_tk_paint_rect(paint, (wui_tk_rect2i){ x, 0, cw, rh }, th->hover);
        }
        char label[24];
        table_col_label((size_t)c, label, sizeof(label));
        size_t llen = strlen(label);
        float lw = measure_text_w(v->fonts, WUI_TK_FONT_BOLD, 600u, false, (float)(fsize - 1), label, llen);
        int lx = x + (cw - (int)ceilf(lw)) / 2;
        int ly = (rh - fsize) / 2;
        draw_text_px(paint, v->fonts, (wui_tk_rect2i){ lx, ly, cw, fsize + 4 },
                     label, llen, WUI_TK_FONT_BOLD, 600u, false,
                     (float)(fsize - 1), (float)(fsize + 2), 0.0f,
                     active_col ? th->accent : th->fg_muted);
        wui_tk_paint_rect(paint, (wui_tk_rect2i){ x + cw - 1, 0, 1, rh }, grid_line);
    }
    wui_tk_paint_rect(paint, (wui_tk_rect2i){ grid_x, rh - 1, grid_w, 1 }, th->border);
    wui_tk_paint_pop_clip(paint);

    /* Pinned row headers. */
    wui_tk_paint_push_clip(paint, (wui_tk_rect2i){ 0, grid_y, hdr_w, grid_h });
    wui_tk_paint_rect(paint, (wui_tk_rect2i){ 0, grid_y, hdr_w, grid_h }, th->panel);
    for (int r = v->scroll_row; r < end_r; r++) {
        int y = grid_y + (r - v->scroll_row) * rh;
        bool active_row = has_bounds && (size_t)r >= sr0 && (size_t)r <= sr1;
        if (active_row) {
            wui_tk_paint_rect(paint, (wui_tk_rect2i){ 0, y, hdr_w, rh }, th->hover);
        }
        char num[24];
        int nn = snprintf(num, sizeof(num), "%d", r + 1);
        if (nn > 0) {
            float nw = measure_text_w(v->fonts, WUI_TK_FONT_MONO, 400u, false,
                                      (float)(fsize - 1), num, (size_t)nn);
            int nx = hdr_w - 10 - (int)ceilf(nw);
            int ny = y + (rh - fsize) / 2;
            draw_text_px(paint, v->fonts, (wui_tk_rect2i){ nx, ny, hdr_w, fsize + 4 },
                         num, (size_t)nn, WUI_TK_FONT_MONO, 400u, false,
                         (float)(fsize - 1), (float)(fsize + 2), 0.0f,
                         active_row ? th->accent : th->fg_muted);
        }
        wui_tk_paint_rect(paint, (wui_tk_rect2i){ 0, y + rh - 1, hdr_w, 1 }, grid_line);
    }
    wui_tk_paint_rect(paint, (wui_tk_rect2i){ hdr_w - 1, grid_y, 1, grid_h }, th->border);
    wui_tk_paint_pop_clip(paint);

    /* Data cells. */
    wui_tk_paint_push_clip(paint, (wui_tk_rect2i){ grid_x, grid_y, grid_w, grid_h });
    for (int r = v->scroll_row; r < end_r; r++) {
        int y = grid_y + (r - v->scroll_row) * rh;
        bool is_header_row = (r == 0);
        for (int c = v->scroll_col; c < end_c; c++) {
            int x = grid_x + (c - v->scroll_col) * cw;
            bool in_sel = multi_sel && (size_t)r >= sr0 && (size_t)r <= sr1 &&
                          (size_t)c >= sc0 && (size_t)c <= sc1;
            if (in_sel) {
                wui_tk_paint_rect(paint, (wui_tk_rect2i){ x, y, cw, rh }, sel_fill);
            } else if (is_header_row) {
                wui_tk_paint_rect(paint, (wui_tk_rect2i){ x, y, cw, rh },
                                  wui_tk_color_scale_alpha(th->panel, 0.55f));
            }
            const char *cell = wsap_table_cell(&v->doc, (size_t)r, (size_t)c);
            if (cell && cell[0]) {
                wui_tk_paint_push_clip(paint, (wui_tk_rect2i){ x + 6, y, cw - 12, rh });
                int ty = y + (rh - fsize) / 2;
                draw_text_px(paint, v->fonts,
                             (wui_tk_rect2i){ x + 8, ty, cw - 14, fsize + 4 },
                             cell, strlen(cell),
                             is_header_row ? WUI_TK_FONT_BOLD : WUI_TK_FONT_REGULAR,
                             is_header_row ? 600u : 400u, false,
                             (float)fsize, (float)(fsize + 2), 0.0f, th->fg);
                wui_tk_paint_pop_clip(paint);
            }
            wui_tk_paint_rect(paint, (wui_tk_rect2i){ x + cw - 1, y, 1, rh }, grid_line);
            wui_tk_paint_rect(paint, (wui_tk_rect2i){ x, y + rh - 1, cw, 1 }, grid_line);
        }
    }

    /* Selection bounding box and focused cell outline. */
    if (multi_sel) {
        wui_tk_rect2i sbox = {
            grid_x + ((int)sc0 - v->scroll_col) * cw,
            grid_y + ((int)sr0 - v->scroll_row) * rh,
            ((int)(sc1 - sc0) + 1) * cw,
            ((int)(sr1 - sr0) + 1) * rh,
        };
        wui_tk_paint_rect_stroke(paint, sbox, 1, wui_tk_color_scale_alpha(th->accent, 0.85f));
    }
    if ((int)v->doc.focus_row >= v->scroll_row && (int)v->doc.focus_row < end_r &&
        (int)v->doc.focus_col >= v->scroll_col && (int)v->doc.focus_col < end_c) {
        wui_tk_rect2i fbox = {
            grid_x + ((int)v->doc.focus_col - v->scroll_col) * cw,
            grid_y + ((int)v->doc.focus_row - v->scroll_row) * rh,
            cw,
            rh,
        };
        wui_tk_paint_rect_stroke(paint, fbox, 2, th->accent);
    }
    wui_tk_paint_pop_clip(paint);

    /* Info bar. */
    if (bar_h > 0) {
        wui_tk_rect2i bar = { 0, bounds.height - bar_h, bounds.width, bar_h };
        wui_tk_paint_rect(paint, bar, th->panel);
        wui_tk_paint_rect(paint, (wui_tk_rect2i){ 0, bar.y, bounds.width, 1 }, th->border);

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
        int ty = bar.y + (bar_h - 14) / 2;
        size_t ilen = strlen(info);
        draw_text_px(paint, v->fonts, (wui_tk_rect2i){ 12, ty, 320, 16 },
                     info, ilen, WUI_TK_FONT_REGULAR, 400u, false,
                     11.5f, 14.0f, 0.0f, th->fg_muted);

        const char *val = wsap_table_cell(&v->doc, v->doc.focus_row, v->doc.focus_col);
        if (val && val[0] && bounds.width > 380) {
            wui_tk_paint_push_clip(paint, (wui_tk_rect2i){ 320, bar.y, bounds.width - 332, bar_h });
            draw_text_px(paint, v->fonts, (wui_tk_rect2i){ 320, ty, bounds.width - 332, 16 },
                         val, strlen(val), WUI_TK_FONT_MONO, 400u, false,
                         11.5f, 14.0f, 0.0f, th->fg);
            wui_tk_paint_pop_clip(paint);
        }
    }
}

static bool table_event(wui_tk_widget *widget, const wui_tk_ui_event *ev)
{
    wsap_table_view *v = WUI_TK_CONTAINER_OF(widget, wsap_table_view, widget);
    if (!ev) {
        return false;
    }
    int rh = v->row_h > 0 ? v->row_h : 26;
    int cw = v->col_w > 0 ? v->col_w : 136;
    int hdr_w = table_row_hdr_w(v);

    if (ev->kind == WUI_TK_EVENT_POINTER) {
        const wui_tk_pointer_event *p = &ev->data.pointer;
        if (p->kind == WUI_TK_POINTER_SCROLL) {
            if (v->doc.row_count == 0u || v->doc.col_count == 0u) {
                return false;
            }
            int bar_h = widget->bounds.height > rh * 3 ? WSAP_TABLE_BAR_H : 0;
            int vis_rows = (widget->bounds.height - rh - bar_h) / rh;
            int vis_cols = (widget->bounds.width - hdr_w) / cw;
            if (vis_rows < 1) vis_rows = 1;
            if (vis_cols < 1) vis_cols = 1;
            int hsteps = hscroll_steps_from_pointer(p);
            if (hsteps != 0) {
                int max_c = (int)v->doc.col_count > vis_cols ? (int)v->doc.col_count - vis_cols : 0;
                v->scroll_col = clamp_i32(v->scroll_col + hsteps, 0, max_c);
            } else {
                int vsteps = scroll_steps_from_pointer(p);
                int max_r = (int)v->doc.row_count > vis_rows ? (int)v->doc.row_count - vis_rows : 0;
                v->scroll_row = clamp_i32(v->scroll_row + vsteps, 0, max_r);
            }
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        }
        if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
            if (v->doc.row_count == 0u || v->doc.col_count == 0u) {
                return false;
            }
            int bar_h = widget->bounds.height > rh * 3 ? WSAP_TABLE_BAR_H : 0;
            int grid_h = widget->bounds.height - rh - bar_h;
            int lx = p->pos.x - widget->bounds.x - hdr_w;
            int ly = p->pos.y - widget->bounds.y - rh;
            if (lx >= 0 && ly >= 0 && ly < grid_h) {
                int r = v->scroll_row + ly / rh;
                int c = v->scroll_col + lx / cw;
                r = clamp_i32(r, 0, (int)v->doc.row_count - 1);
                c = clamp_i32(c, 0, (int)v->doc.col_count - 1);
                int64_t dr = (int64_t)r - (int64_t)v->doc.focus_row;
                int64_t dc = (int64_t)c - (int64_t)v->doc.focus_col;
                if (p->mods & WUI_TK_UI_MOD_SHIFT) {
                    wsap_table_extend_selection(&v->doc, dr, dc);
                } else {
                    wsap_table_move_cell(&v->doc, dr, dc);
                }
                table_ensure_focus_visible(v);
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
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
        case WUI_TK_UI_KEY_PAGE_UP: {
            int bar_h = widget->bounds.height > rh * 3 ? WSAP_TABLE_BAR_H : 0;
            int page = (widget->bounds.height - rh - bar_h) / rh;
            dr = -(page > 1 ? page : 10);
            break;
        }
        case WUI_TK_UI_KEY_PAGE_DOWN: {
            int bar_h = widget->bounds.height > rh * 3 ? WSAP_TABLE_BAR_H : 0;
            int page = (widget->bounds.height - rh - bar_h) / rh;
            dr = (page > 1 ? page : 10);
            break;
        }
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
        if (shift) {
            wsap_table_extend_selection(&v->doc, dr, dc);
        } else {
            wsap_table_move_cell(&v->doc, dr, dc);
        }
        table_ensure_focus_visible(v);
        wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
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
    .event = table_event,
    .destroy = table_destroy_cb,
    .paint = table_paint,
    .clip_children = true,
};

void wsap_table_view_init(wsap_table_view *v, const char *path, const char *src, size_t len,
                          const wsap_theme *theme, wui_tk_font_session *fonts, int font_size_px)
{
    if (!v) {
        return;
    }
    memset(v, 0, sizeof(*v));
    v->source_path = dup_cstr(path);
    v->theme = resolve_theme(theme);
    v->fonts = fonts;
    v->font_size_px = font_size_px > 0 ? font_size_px : 13;
    v->col_w = 136;
    v->row_h = (int)ceilf((float)v->font_size_px * 1.95f);
    if (v->row_h < 24) v->row_h = 24;
    wsap_table_parse(src ? src : "", src ? len : 0u, 0, &v->doc);
    wui_tk_widget_init(&v->widget, &WSAP_TABLE_VIEW_OPS, v);
    wui_tk_widget_set_focusable(&v->widget, true);
    wui_tk_widget_set_class(&v->widget, "wsap-table-view");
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

static int nb_content_origin_x(wui_tk_rect2i bounds, int *out_w)
{
    int pad_x = 28;
    int avail = bounds.width - pad_x * 2;
    if (avail < 160) {
        pad_x = 12;
        avail = bounds.width - pad_x * 2;
    }
    int max_w = 900;
    if (avail > max_w) {
        *out_w = max_w;
        return (bounds.width - max_w) / 2;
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

/* Lays out and optionally paints notebook cells. When hit_y >= 0, writes the
 * matching cell index to *out_hit. When focus_top/focus_bot are non-NULL,
 * records the vertical range of active_cell in document coordinates. */
static int layout_notebook(wui_tk_paint_context *paint,
                           wsap_notebook_view *v,
                           int y_origin,
                           int x0,
                           int content_w,
                           int clip_y0,
                           int clip_y1,
                           int hit_y,
                           size_t *out_hit,
                           int *out_active_top,
                           int *out_active_bot)
{
    const wsap_theme *th = resolve_theme(v->theme);
    int fsize = v->font_size_px > 0 ? v->font_size_px : 13;
    float csz = (float)fsize;
    int clh = (int)ceilf(csz * 1.48f);
    int gutter_w = 52;
    int body_x = x0 + gutter_w;
    int body_w = content_w - gutter_w;
    if (body_w < 40) body_w = 40;
    int y = y_origin;

    if (out_hit) *out_hit = SIZE_MAX;

    for (size_t i = 0u; i < v->nb.cell_count; i++) {
        const wsap_notebook_cell *cell = &v->nb.cells[i];
        bool active = (i == v->nb.active_cell);
        int cell_top = y;
        int cell_h = 0;

        if (cell->kind == WSAP_CELL_CODE) {
            const char *src = cell->source ? cell->source : "";
            size_t slen = trim_trailing_newlines(src, strlen(src));
            int slines = count_text_lines(src, slen);
            int src_h = 20 + slines * clh;

            const char *out = cell->outputs_text ? cell->outputs_text : "";
            size_t olen = trim_trailing_newlines(out, strlen(out));
            bool has_out = (olen > 0u);
            int out_h = has_out ? (16 + count_text_lines(out, olen) * clh) : 0;
            cell_h = src_h + out_h;

            if (paint && y + cell_h >= clip_y0 && y <= clip_y1) {
                /* Source surface tint (borderless, Zed-inspired). */
                if (has_out) {
                    wui_tk_paint_rect(paint, (wui_tk_rect2i){ body_x, y, body_w, src_h }, th->panel);
                } else {
                    wui_tk_paint_rounded_rect(paint, (wui_tk_rect2i){ body_x, y, body_w, src_h },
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
                float bw = measure_text_w(v->fonts, WUI_TK_FONT_MONO, 400u, false,
                                          csz * 0.90f, badge, blen);
                int bx = x0 + gutter_w - 10 - (int)ceilf(bw);
                if (bx < x0 + 6) bx = x0 + 6;
                draw_text_px(paint, v->fonts,
                             (wui_tk_rect2i){ bx, y + 10, gutter_w, clh },
                             badge, blen, WUI_TK_FONT_MONO, 400u, false,
                             csz * 0.90f, (float)clh, 0.0f,
                             active ? th->accent : th->fg_muted);

                wui_tk_paint_push_clip(paint, (wui_tk_rect2i){ body_x + 12, y + 10,
                                                               body_w - 24, src_h - 16 });
                draw_text_lines(paint, v->fonts, body_x + 12, y + 10, body_w - 24,
                                src, slen, WUI_TK_FONT_MONO, 400u, csz, clh, th->fg,
                                clip_y0, clip_y1);
                wui_tk_paint_pop_clip(paint);

                if (has_out) {
                    int oy = y + src_h;
                    wui_tk_paint_rect(paint, (wui_tk_rect2i){ body_x, oy, body_w, out_h },
                                      th->surface);
                    wui_tk_paint_rect(paint, (wui_tk_rect2i){ body_x, oy, body_w, 1 },
                                      wui_tk_color_scale_alpha(th->border, 0.55f));
                    wui_tk_color ocol = nb_output_looks_error(out, olen) ? th->error : th->fg_muted;
                    wui_tk_paint_push_clip(paint, (wui_tk_rect2i){ body_x + 12, oy + 8,
                                                                   body_w - 24, out_h - 12 });
                    draw_text_lines(paint, v->fonts, body_x + 12, oy + 8, body_w - 24,
                                    out, olen, WUI_TK_FONT_MONO, 400u, csz, clh, ocol,
                                    clip_y0, clip_y1);
                    wui_tk_paint_pop_clip(paint);
                }
            }
        } else {
            const char *src = cell->source ? cell->source : "";
            wsap_md_doc mdoc = { 0 };
            wsap_md_parse(src, strlen(src), &mdoc);
            int mh = layout_md_doc(paint, v->fonts, th, &mdoc, fsize,
                                   body_x + 4, y + 4, body_w - 8, clip_y0, clip_y1);
            wsap_md_free(&mdoc);
            cell_h = mh + 8;
            if (cell_h < clh + 8) cell_h = clh + 8;
        }

        if (paint && active && cell_top + cell_h >= clip_y0 && cell_top <= clip_y1) {
            wui_tk_paint_rect(paint, (wui_tk_rect2i){ x0, cell_top, 3, cell_h }, th->accent);
        }

        if (out_active_top && active) {
            *out_active_top = cell_top - y_origin;
            *out_active_bot = cell_top + cell_h - y_origin;
        }
        if (out_hit && hit_y >= cell_top && hit_y < cell_top + cell_h + 18) {
            *out_hit = i;
        }
        y += cell_h + 18;
    }
    return y - y_origin;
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

static void nb_toolbar_layout(wui_tk_font_session *fonts,
                              wui_tk_rect2i bounds,
                              int hdr_h,
                              wui_tk_rect2i out_rects[NB_BTN_COUNT])
{
    int btn_h = hdr_h - 10;
    if (btn_h < 18) btn_h = 18;
    int y = (hdr_h - btn_h) / 2;
    int x = bounds.width - 12;
    for (int i = NB_BTN_COUNT - 1; i >= 0; i--) {
        const char *lbl = NB_BTN_LABELS[i];
        float tw = measure_text_w(fonts, WUI_TK_FONT_REGULAR, 500u, false, 11.5f, lbl, strlen(lbl));
        int bw = (int)ceilf(tw) + 16;
        if (bw < 46) bw = 46;
        x -= bw;
        out_rects[i] = (wui_tk_rect2i){ x, y, bw, btn_h };
        x -= 6;
    }
}

static int nb_toolbar_hit(const wsap_notebook_view *v,
                          wui_tk_rect2i bounds,
                          int hdr_h,
                          int lx,
                          int ly)
{
    if (hdr_h <= 0 || ly < 0 || ly >= hdr_h) {
        return -1;
    }
    wui_tk_rect2i rects[NB_BTN_COUNT];
    nb_toolbar_layout(v->fonts, bounds, hdr_h, rects);
    for (int i = 0; i < NB_BTN_COUNT; i++) {
        if (lx >= rects[i].x && lx < rects[i].x + rects[i].width &&
            ly >= rects[i].y && ly < rects[i].y + rects[i].height) {
            return i;
        }
    }
    return -1;
}

static int nb_header_h(const wsap_notebook_view *v, wui_tk_rect2i bounds)
{
    (void)v;
    return bounds.height > WSAP_NB_HEADER_H * 3 ? WSAP_NB_HEADER_H : 0;
}

static int nb_measure_total(wsap_notebook_view *v)
{
    int cw = 0;
    int x0 = nb_content_origin_x(v->widget.bounds, &cw);
    return layout_notebook(NULL, v, 0, x0, cw, 0, 0, -1, NULL, NULL, NULL) + 48;
}

static void nb_clamp_scroll(wsap_notebook_view *v, int total_h, int view_h)
{
    int max_scroll = total_h - view_h;
    if (max_scroll < 0) max_scroll = 0;
    v->scroll_y_px = clamp_i32(v->scroll_y_px, 0, max_scroll);
}

static void nb_ensure_active_visible(wsap_notebook_view *v)
{
    int hdr_h = nb_header_h(v, v->widget.bounds);
    int view_h = v->widget.bounds.height - hdr_h;
    if (view_h <= 0 || v->nb.cell_count == 0u) {
        return;
    }
    int cw = 0;
    int x0 = nb_content_origin_x(v->widget.bounds, &cw);
    int top = 0, bot = 0;
    int total_h = layout_notebook(NULL, v, 0, x0, cw, 0, 0, -1, NULL, &top, &bot) + 48;
    if (top + 20 < v->scroll_y_px) {
        v->scroll_y_px = top;
    } else if (bot + 40 > v->scroll_y_px + view_h) {
        v->scroll_y_px = bot + 40 - view_h;
    }
    nb_clamp_scroll(v, total_h, view_h);
}

static void nb_paint(const wui_tk_widget *widget, wui_tk_paint_context *paint)
{
    wsap_notebook_view *v = WUI_TK_CONTAINER_OF((wui_tk_widget *)widget, wsap_notebook_view, widget);
    const wsap_theme *th = resolve_theme(v->theme);
    wui_tk_rect2i bounds = wui_tk_paint_bounds(paint);
    wui_tk_paint_rect(paint, bounds, th->bg);
    if (bounds.width <= 0 || bounds.height <= 0) {
        return;
    }

    int hdr_h = nb_header_h(v, bounds);
    if (hdr_h > 0) {
        wui_tk_paint_rect(paint, (wui_tk_rect2i){ 0, 0, bounds.width, hdr_h }, th->panel);
        wui_tk_paint_rect(paint, (wui_tk_rect2i){ 0, hdr_h - 1, bounds.width, 1 }, th->border);

        wui_tk_rect2i btn_rects[NB_BTN_COUNT];
        nb_toolbar_layout(v->fonts, bounds, hdr_h, btn_rects);
        int left_max = btn_rects[0].x - 12;

        bool running = wsap_notebook_kernel_running(&v->nb);
        if (left_max > 40) {
            wui_tk_color dot_c = running ? th->git_added : th->fg_muted;
            wui_tk_scene_add_circle_px(
                paint->scene,
                wui_tk_vec2i_make(16, hdr_h / 2),
                3,
                dot_c,
                running ? 235u : 150u);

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
            wui_tk_rect2i mbox = { 26, (hdr_h - 15) / 2, left_max - 26, 18 };
            wui_tk_paint_push_clip(paint, mbox);
            draw_text_px(paint, v->fonts, mbox, meta, strlen(meta),
                         WUI_TK_FONT_REGULAR, 400u, false, 12.0f, 15.0f, 0.0f, th->fg_muted);
            wui_tk_paint_pop_clip(paint);
        }

        bool can_run = (v->nb.active_cell < v->nb.cell_count &&
                        v->nb.cells[v->nb.active_cell].kind == WSAP_CELL_CODE);
        bool can_save = (v->source_path && v->source_path[0]);
        for (int i = 0; i < NB_BTN_COUNT; i++) {
            wui_tk_rect2i br = btn_rects[i];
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
            wui_tk_scene_add_rounded_rect_px(paint->scene, br, 4, fill);
            wui_tk_scene_add_rounded_rect_stroke_px(paint->scene, br, 4, 1, stroke);
            const char *lbl = NB_BTN_LABELS[i];
            float tw = measure_text_w(v->fonts, WUI_TK_FONT_REGULAR, 500u, false, 11.5f, lbl, strlen(lbl));
            int tx = br.x + (br.width - (int)ceilf(tw)) / 2;
            if (tx < br.x + 4) tx = br.x + 4;
            wui_tk_rect2i tbox = { tx, br.y + (br.height - 15) / 2, br.width - (tx - br.x), 16 };
            draw_text_px(paint, v->fonts, tbox, lbl, strlen(lbl),
                         WUI_TK_FONT_REGULAR, 500u, false, 11.5f, 15.0f, 0.0f, fg);
        }
    }

    wui_tk_rect2i body = { 0, hdr_h, bounds.width, bounds.height - hdr_h };
    if (v->nb.cell_count == 0u) {
        draw_centered_text(paint, v->fonts, body, "Empty notebook",
                           (float)(v->font_size_px > 0 ? v->font_size_px : 13), th->fg_muted);
        return;
    }

    int cw = 0;
    int x0 = nb_content_origin_x(bounds, &cw);
    wui_tk_paint_push_clip(paint, body);
    int total_h = layout_notebook(paint, v, hdr_h + 24 - v->scroll_y_px, x0, cw,
                                  hdr_h - 64, bounds.height + 64,
                                  -1, NULL, NULL, NULL) + 48;
    nb_clamp_scroll(v, total_h, body.height);
    draw_vscrollbar(paint, body, total_h, v->scroll_y_px, th);
    wui_tk_paint_pop_clip(paint);
}

static bool nb_event(wui_tk_widget *widget, const wui_tk_ui_event *ev)
{
    wsap_notebook_view *v = WUI_TK_CONTAINER_OF(widget, wsap_notebook_view, widget);
    if (!ev) {
        return false;
    }
    int hdr_h = nb_header_h(v, widget->bounds);
    int view_h = widget->bounds.height - hdr_h;

    if (ev->kind == WUI_TK_EVENT_POINTER) {
        const wui_tk_pointer_event *p = &ev->data.pointer;
        if (p->kind == WUI_TK_POINTER_SCROLL) {
            int steps = scroll_steps_from_pointer(p);
            if (steps != 0) {
                int total_h = nb_measure_total(v);
                v->scroll_y_px += steps * 56;
                nb_clamp_scroll(v, total_h, view_h);
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                return true;
            }
        }
        if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
            int lx = p->pos.x - widget->bounds.x;
            int ly = p->pos.y - widget->bounds.y;
            int hit_btn = nb_toolbar_hit(v, widget->bounds, hdr_h, lx, ly);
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
            if (ly >= hdr_h && v->nb.cell_count > 0u) {
                int cw = 0;
                int x0 = nb_content_origin_x(widget->bounds, &cw);
                size_t hit = SIZE_MAX;
                layout_notebook(NULL, v, hdr_h + 24 - v->scroll_y_px, x0, cw,
                                0, 0, ly, &hit, NULL, NULL);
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
        case WUI_TK_UI_KEY_PAGE_UP: {
            int total_h = nb_measure_total(v);
            v->scroll_y_px -= (view_h > 80 ? (view_h * 4) / 5 : 240);
            nb_clamp_scroll(v, total_h, view_h);
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        }
        case WUI_TK_UI_KEY_PAGE_DOWN: {
            int total_h = nb_measure_total(v);
            v->scroll_y_px += (view_h > 80 ? (view_h * 4) / 5 : 240);
            nb_clamp_scroll(v, total_h, view_h);
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        }
        case WUI_TK_UI_KEY_HOME:
            v->scroll_y_px = 0;
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        case WUI_TK_UI_KEY_END: {
            int total_h = nb_measure_total(v);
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
    wsap_notebook_free(&v->nb);
    free(v->source_path);
    v->source_path = NULL;
}

static wui_tk_cursor nb_cursor(const wui_tk_widget *widget, wui_tk_vec2i pos)
{
    const wsap_notebook_view *v = WUI_TK_CONTAINER_OF((wui_tk_widget *)widget,
                                                      wsap_notebook_view, widget);
    int hdr_h = nb_header_h(v, widget->bounds);
    int lx = pos.x - widget->bounds.x;
    int ly = pos.y - widget->bounds.y;
    if (nb_toolbar_hit(v, widget->bounds, hdr_h, lx, ly) >= 0) {
        return WUI_TK_CURSOR_HAND;
    }
    return WUI_TK_CURSOR_ARROW;
}

static const wui_tk_widget_ops WSAP_NOTEBOOK_VIEW_OPS = {
    .name = "wsap_notebook_view",
    .event = nb_event,
    .destroy = nb_destroy_cb,
    .paint = nb_paint,
    .cursor = nb_cursor,
    .clip_children = true,
};

void wsap_notebook_view_init(wsap_notebook_view *v, const char *path,
                             const wsap_theme *theme, wui_tk_font_session *fonts, int font_size_px)
{
    if (!v) {
        return;
    }
    memset(v, 0, sizeof(*v));
    v->source_path = dup_cstr(path);
    v->theme = resolve_theme(theme);
    v->fonts = fonts;
    v->font_size_px = font_size_px > 0 ? font_size_px : 13;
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

typedef struct git_lane_row {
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
    int fsize = v->font_size_px > 0 ? v->font_size_px : 13;
    int rh = (int)ceilf((float)fsize * 2.0f);
    return rh < 26 ? 26 : rh;
}

static void git_ensure_selected_visible(wsap_git_graph_view *v)
{
    if (v->commit_count == 0u) {
        v->scroll_row = 0;
        return;
    }
    int rh = git_row_h(v);
    int hdr_h = v->widget.bounds.height > rh * 3 ? WSAP_GIT_HEADER_H : 0;
    int vis_rows = (v->widget.bounds.height - hdr_h) / rh;
    if (vis_rows < 1) vis_rows = 1;
    int sel = (int)v->selected;
    if (sel < v->scroll_row) v->scroll_row = sel;
    if (sel >= v->scroll_row + vis_rows) v->scroll_row = sel - vis_rows + 1;
    int max_scroll = (int)v->commit_count > vis_rows ? (int)v->commit_count - vis_rows : 0;
    v->scroll_row = clamp_i32(v->scroll_row, 0, max_scroll);
}

static void git_paint(const wui_tk_widget *widget, wui_tk_paint_context *paint)
{
    wsap_git_graph_view *v = WUI_TK_CONTAINER_OF((wui_tk_widget *)widget, wsap_git_graph_view, widget);
    const wsap_theme *th = resolve_theme(v->theme);
    wui_tk_rect2i bounds = wui_tk_paint_bounds(paint);
    wui_tk_paint_rect(paint, bounds, th->bg);
    if (bounds.width <= 0 || bounds.height <= 0) {
        return;
    }

    int fsize = v->font_size_px > 0 ? v->font_size_px : 13;
    int rh = git_row_h(v);

    if (v->commit_count == 0u || !v->commits) {
        draw_centered_text(paint, v->fonts, bounds, "No commits to display",
                           (float)fsize, th->fg_muted);
        return;
    }

    git_lane_row inline_rows[256];
    git_lane_row *rows = inline_rows;
    if (v->commit_count > 256u) {
        rows = malloc(v->commit_count * sizeof(*rows));
        if (!rows) {
            return;
        }
    }
    uint8_t lane_count = build_git_lanes(v->commits, v->commit_count, rows);
    if (lane_count < 1u) lane_count = 1u;

    int lane_step = 14;
    int graph_x = 18;
    int graph_w = (int)lane_count * lane_step + 14;
    if (graph_w > bounds.width / 3 && bounds.width > 300) {
        graph_w = bounds.width / 3;
    }
    float mono_adv = measure_mono_advance(v->fonts, (float)(fsize - 1));
    int hash_x = graph_x + graph_w + 8;
    int hash_w = (int)ceilf(mono_adv * 8.5f);
    int msg_x = hash_x + hash_w + 14;
    int author_w = bounds.width > 640 ? 160 : (bounds.width > 420 ? 110 : 0);
    int msg_w = bounds.width - msg_x - author_w - 16;
    if (msg_w < 60) {
        author_w = 0;
        msg_w = bounds.width - msg_x - 12;
    }

    int hdr_h = bounds.height > rh * 3 ? WSAP_GIT_HEADER_H : 0;
    if (hdr_h > 0) {
        wui_tk_paint_rect(paint, (wui_tk_rect2i){ 0, 0, bounds.width, hdr_h }, th->panel);
        wui_tk_paint_rect(paint, (wui_tk_rect2i){ 0, hdr_h - 1, bounds.width, 1 }, th->border);
        int hy = (hdr_h - 14) / 2;
        draw_text_px(paint, v->fonts, (wui_tk_rect2i){ graph_x, hy, graph_w, 16 },
                     "Graph", 5u, WUI_TK_FONT_BOLD, 600u, false, 11.0f, 14.0f, 0.0f, th->fg_muted);
        draw_text_px(paint, v->fonts, (wui_tk_rect2i){ hash_x, hy, hash_w, 16 },
                     "Commit", 6u, WUI_TK_FONT_BOLD, 600u, false, 11.0f, 14.0f, 0.0f, th->fg_muted);
        if (msg_w > 0) {
            draw_text_px(paint, v->fonts, (wui_tk_rect2i){ msg_x, hy, msg_w, 16 },
                         "Message", 7u, WUI_TK_FONT_BOLD, 600u, false, 11.0f, 14.0f, 0.0f, th->fg_muted);
        }
        if (author_w > 0) {
            draw_text_px(paint, v->fonts,
                         (wui_tk_rect2i){ bounds.width - author_w - 12, hy, author_w, 16 },
                         "Author", 6u, WUI_TK_FONT_BOLD, 600u, false, 11.0f, 14.0f, 0.0f, th->fg_muted);
        }
    }

    wui_tk_rect2i list_area = { 0, hdr_h, bounds.width, bounds.height - hdr_h };
    wui_tk_paint_push_clip(paint, list_area);

    int vis_rows = (list_area.height + rh - 1) / rh;
    int end_row = v->scroll_row + vis_rows;
    if (end_row > (int)v->commit_count) end_row = (int)v->commit_count;

    wui_tk_color sel_bg = wui_tk_color_scale_alpha(th->selection, 0.55f);
    for (int i = v->scroll_row; i < end_row; i++) {
        const wsap_git_commit_info *c = &v->commits[i];
        const git_lane_row *lr = &rows[i];
        int y = hdr_h + (i - v->scroll_row) * rh;
        int cy = y + rh / 2;
        bool is_sel = ((size_t)i == v->selected);
        wui_tk_color sel_rgb = wui_tk_rgb(th->selection.r, th->selection.g, th->selection.b);
        wui_tk_color row_bg = is_sel
            ? wui_tk_color_lerp(th->bg, sel_rgb, (float)sel_bg.a / 255.0f)
            : th->bg;

        if (is_sel) {
            wui_tk_paint_rect(paint, (wui_tk_rect2i){ 0, y, bounds.width, rh }, sel_bg);
            wui_tk_paint_rect(paint, (wui_tk_rect2i){ 0, y, 2, rh }, th->accent);
        }

        /* Vertical lane connectors entering top half and leaving bottom half. */
        for (uint32_t l = 0u; l < lane_count; l++) {
            int lx = graph_x + (int)l * lane_step + 4;
            wui_tk_color lcol = git_lane_color(th, l);
            if (lr->in_mask & (1u << l)) {
                wui_tk_paint_rect(paint, (wui_tk_rect2i){ lx - 1, y, 2, cy - y }, lcol);
            }
            if (lr->out_mask & (1u << l)) {
                wui_tk_paint_rect(paint, (wui_tk_rect2i){ lx - 1, cy, 2, (y + rh) - cy }, lcol);
            }
        }

        /* Branch / merge connectors drawn as crisp elbow polylines. */
        if (paint->scene) {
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
                wui_tk_scene_add_path_px(paint->scene, pts, 3u, false, false, 2.0f, &st);
            }

            /* Commit node circle on top of lane strokes. */
            int nx = graph_x + (int)lr->col * lane_step + 4;
            wui_tk_color ncol = git_lane_color(th, lr->col);
            if (is_sel) {
                wui_tk_scene_add_circle_px(paint->scene, (wui_tk_vec2i){ nx, cy }, 7,
                                           wui_tk_color_scale_alpha(th->accent, 0.35f), 255u);
            }
            if (lr->is_merge) {
                wui_tk_scene_add_circle_px(paint->scene, (wui_tk_vec2i){ nx, cy }, 5, ncol, 255u);
                wui_tk_scene_add_circle_px(paint->scene, (wui_tk_vec2i){ nx, cy }, 2, row_bg, 255u);
            } else {
                wui_tk_scene_add_circle_px(paint->scene, (wui_tk_vec2i){ nx, cy }, 4, ncol, 255u);
            }
        }

        int ty = y + (rh - fsize) / 2;
        const char *sh = c->short_hash[0] ? c->short_hash : c->hash;
        size_t sh_len = strlen(sh);
        if (!c->short_hash[0] && sh_len > 7u) {
            sh_len = 7u;
        }
        draw_text_px(paint, v->fonts, (wui_tk_rect2i){ hash_x, ty + 1, hash_w, fsize + 2 },
                     sh, sh_len, WUI_TK_FONT_MONO, 400u, false,
                     (float)(fsize - 1), (float)(fsize + 1), 0.0f, th->accent);

        if (c->summary && c->summary[0] && msg_w > 0) {
            wui_tk_paint_push_clip(paint, (wui_tk_rect2i){ msg_x, y, msg_w, rh });
            draw_text_px(paint, v->fonts, (wui_tk_rect2i){ msg_x, ty, msg_w, fsize + 4 },
                         c->summary, strlen(c->summary),
                         is_sel ? WUI_TK_FONT_BOLD : WUI_TK_FONT_REGULAR,
                         is_sel ? 600u : 400u, false,
                         (float)fsize, (float)(fsize + 2), 0.0f, th->fg);
            wui_tk_paint_pop_clip(paint);
        }

        if (c->author && c->author[0] && author_w > 0) {
            int ax = bounds.width - author_w - 12;
            wui_tk_paint_push_clip(paint, (wui_tk_rect2i){ ax, y, author_w, rh });
            draw_text_px(paint, v->fonts, (wui_tk_rect2i){ ax, ty + 1, author_w, fsize + 2 },
                         c->author, strlen(c->author),
                         WUI_TK_FONT_REGULAR, 400u, false,
                         (float)(fsize - 1), (float)(fsize + 1), 0.0f, th->fg_muted);
            wui_tk_paint_pop_clip(paint);
        }

        wui_tk_paint_rect(paint, (wui_tk_rect2i){ 0, y + rh - 1, bounds.width, 1 },
                          wui_tk_color_scale_alpha(th->border, 0.25f));
    }

    draw_vscrollbar(paint, list_area, (int)v->commit_count * rh, v->scroll_row * rh, th);
    wui_tk_paint_pop_clip(paint);

    if (rows != inline_rows) {
        free(rows);
    }
}

static bool git_event(wui_tk_widget *widget, const wui_tk_ui_event *ev)
{
    wsap_git_graph_view *v = WUI_TK_CONTAINER_OF(widget, wsap_git_graph_view, widget);
    if (!ev || v->commit_count == 0u) {
        return false;
    }
    int rh = git_row_h(v);
    int hdr_h = widget->bounds.height > rh * 3 ? WSAP_GIT_HEADER_H : 0;
    int vis_rows = (widget->bounds.height - hdr_h) / rh;
    if (vis_rows < 1) vis_rows = 1;

    if (ev->kind == WUI_TK_EVENT_POINTER) {
        const wui_tk_pointer_event *p = &ev->data.pointer;
        if (p->kind == WUI_TK_POINTER_SCROLL) {
            int steps = scroll_steps_from_pointer(p);
            int max_scroll = (int)v->commit_count > vis_rows ? (int)v->commit_count - vis_rows : 0;
            v->scroll_row = clamp_i32(v->scroll_row + steps, 0, max_scroll);
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        }
        if (p->kind == WUI_TK_POINTER_PRESS && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
            int ly = p->pos.y - widget->bounds.y - hdr_h;
            if (ly >= 0) {
                size_t idx = (size_t)(v->scroll_row + ly / rh);
                if (idx < v->commit_count) {
                    v->selected = idx;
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
        git_ensure_selected_visible(v);
        wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
        return true;
    }
    return false;
}

static void git_destroy_cb(wui_tk_widget *widget)
{
    wsap_git_graph_view *v = WUI_TK_CONTAINER_OF(widget, wsap_git_graph_view, widget);
    wsap_git_commits_free(v->commits, v->commit_count);
    v->commits = NULL;
    v->commit_count = 0u;
    v->selected = 0u;
}

static const wui_tk_widget_ops WSAP_GIT_GRAPH_VIEW_OPS = {
    .name = "wsap_git_graph_view",
    .event = git_event,
    .destroy = git_destroy_cb,
    .paint = git_paint,
    .clip_children = true,
};

void wsap_git_graph_view_init(wsap_git_graph_view *v, const wsap_theme *theme,
                              wui_tk_font_session *fonts, int font_size_px)
{
    if (!v) {
        return;
    }
    memset(v, 0, sizeof(*v));
    v->theme = resolve_theme(theme);
    v->fonts = fonts;
    v->font_size_px = font_size_px > 0 ? font_size_px : 13;
    wui_tk_widget_init(&v->widget, &WSAP_GIT_GRAPH_VIEW_OPS, v);
    wui_tk_widget_set_focusable(&v->widget, true);
    wui_tk_widget_set_class(&v->widget, "wsap-git-graph-view");
}

void wsap_git_graph_view_set_commits(wsap_git_graph_view *v,
                                     const wsap_git_commit_info *commits,
                                     size_t count)
{
    if (!v) {
        return;
    }
    wsap_git_commits_free(v->commits, v->commit_count);
    v->commits = NULL;
    v->commit_count = 0u;
    v->selected = 0u;
    v->scroll_row = 0;

    if (commits && count > 0u) {
        wsap_git_commit_info *copy = calloc(count, sizeof(*copy));
        if (copy) {
            for (size_t i = 0u; i < count; i++) {
                memcpy(copy[i].hash, commits[i].hash, sizeof(copy[i].hash));
                memcpy(copy[i].short_hash, commits[i].short_hash, sizeof(copy[i].short_hash));
                copy[i].author = dup_cstr(commits[i].author);
                copy[i].summary = dup_cstr(commits[i].summary);
                copy[i].timestamp = commits[i].timestamp;
                copy[i].parent_count = commits[i].parent_count;
                memcpy(copy[i].parent_hashes, commits[i].parent_hashes,
                       sizeof(copy[i].parent_hashes));
            }
            v->commits = copy;
            v->commit_count = count;
        }
    }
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
