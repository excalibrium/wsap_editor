#include "ui/terminal_view.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/wait.h>
#include <unistd.h>

#include <wui_tk/color.h>
#include <wui_tk/font.h>
#include <wui_tk/scene.h>

#define TERM_SEARCH_MAX_MATCHES 4096u
#define TERM_AUTOSCROLL_MS 45u
#define TERM_SEARCH_OPEN_MS 160.0f
#define TERM_SEARCH_CLOSE_MS 120.0f

static void update_cell_metrics(wsap_terminal_view *view)
{
    int fsize = view->font_size_px > 0 ? view->font_size_px : 13;
    int cw = (int)((float)fsize * 0.62f + 0.5f);
    int ch = (int)((float)fsize * 1.35f + 0.5f);
    if (cw < 6) cw = 6;
    if (ch < 10) ch = 10;

    if (view->fonts) {
        wui_tk_font_text_style st = { 0 };
        st.family = "monospace";
        st.role = WUI_TK_FONT_MONO;
        st.size_px = (float)fsize;
        st.device_pixel_ratio = 1.0f;
        wui_tk_font_text_metrics tm = { 0 };
        wui_tk_font_text_extent ext = { 0 };
        if (wui_tk_font_get_text_metrics(view->fonts, &st, &tm) == WUI_TK_OK &&
            tm.line_height_px > 1.0f) {
            ch = (int)(tm.line_height_px + 2.0f);
        }
        if (wui_tk_font_measure_text_px(view->fonts, &st, WUI_TK_LIT("0123456789abcdef"), 0.0f, &ext) == WUI_TK_OK &&
            ext.width_px > 16.0f) {
            float cwf = ext.width_px / 16.0f;
            view->cell_wf = cwf;
            cw = (int)(cwf + 0.5f);
        }
    }
    if (view->cell_wf < 1.0f) {
        view->cell_wf = (float)cw;
    }
    view->cell_w = cw;
    view->cell_h = ch;
}

static int col_to_x(const wsap_terminal_view *view, int col)
{
    float cwf = view->cell_wf > 1.0f ? view->cell_wf : (float)(view->cell_w > 0 ? view->cell_w : 8);
    return 8 + (int)((float)col * cwf + 0.5f);
}

static size_t encode_utf8(uint32_t cp, char out[4])
{
    if (cp == 0 || cp > 0x10FFFFu) {
        return 0u;
    }
    if (cp < 0x80u) {
        out[0] = (char)cp;
        return 1u;
    }
    if (cp < 0x800u) {
        out[0] = (char)(0xC0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2u;
    }
    if (cp < 0x10000u) {
        out[0] = (char)(0xE0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3u;
    }
    out[0] = (char)(0xF0u | (cp >> 18));
    out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
    out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    out[3] = (char)(0x80u | (cp & 0x3Fu));
    return 4u;
}

static size_t cell_to_utf8(const struct wsap_vtcore_snapshot *snap,
                           const struct wsap_vtcore_cell *cell,
                           char *out, size_t cap)
{
    if (!cell || cap < 4u) {
        return 0u;
    }
    if (cell->text == 0u) {
        out[0] = ' ';
        return 1u;
    }
    if (cell->text & WSAP_VTCORE_TEXT_CLUSTER) {
        int count = 0;
        const uint32_t *cps = wsap_vtcore_snapshot_cluster_direct(snap, cell->text, &count);
        size_t off = 0u;
        for (int i = 0; cps && i < count && off + 4u <= cap; i++) {
            off += encode_utf8(cps[i], out + off);
        }
        if (off == 0u) {
            out[0] = ' ';
            return 1u;
        }
        return off;
    }
    size_t n = encode_utf8(cell->text, out);
    if (n == 0u) {
        out[0] = ' ';
        return 1u;
    }
    return n;
}

static uint32_t key_event_cp(const wui_tk_key_event *k)
{
    uint32_t cp = k->text;
    if (cp < 0x20u && k->keycode >= 0x20u && k->keycode <= 0x10FFFFu) {
        cp = k->keycode;
    }
    return cp;
}

static void term_search_step(wsap_terminal_view *view, int delta);

static bool handle_vi_char(wsap_terminal_view *view, uint32_t cp, bool ctrl)
{
    bool was_g = view->term->vi_pending_g;
    view->term->vi_pending_g = false;

    if (!ctrl && cp == 'q') {
        wsap_term_toggle_vi_mode(view->term);
        return true;
    }
    if (ctrl && (cp == 'd' || cp == 'D')) {
        wsap_term_vi_half_page(view->term, 1);
        return true;
    }
    if (ctrl && (cp == 'u' || cp == 'U')) {
        wsap_term_vi_half_page(view->term, -1);
        return true;
    }
    if (ctrl) {
        return false;
    }
    switch (cp) {
    case 'h': wsap_term_vi_move(view->term, -1, 0); return true;
    case 'l': wsap_term_vi_move(view->term, 1, 0); return true;
    case 'j': wsap_term_vi_move(view->term, 0, 1); return true;
    case 'k': wsap_term_vi_move(view->term, 0, -1); return true;
    case 'w': wsap_term_vi_word_next(view->term, false); return true;
    case 'e': wsap_term_vi_word_next(view->term, true); return true;
    case 'b': wsap_term_vi_word_prev(view->term); return true;
    case '0': wsap_term_vi_move(view->term, -view->term->vi_col, 0); return true;
    case '$': wsap_term_vi_line_end(view->term); return true;
    case 'g':
        if (was_g) {
            wsap_term_vi_jump_top(view->term);
        } else {
            view->term->vi_pending_g = true;
        }
        return true;
    case 'G': wsap_term_vi_jump_bottom(view->term); return true;
    case 'v':
        wsap_term_vi_set_visual(view->term, view->term->vi_visual == 1 ? 0 : 1);
        return true;
    case 'V':
        wsap_term_vi_set_visual(view->term, view->term->vi_visual == 2 ? 0 : 2);
        return true;
    case '/':
        view->search_from_vi = true;
        view->search_open = true;
        view->search_closing = false;
        view->search_anim_active = true;
        view->search_anim_start_ms = 0u;
        view->search_anim = 0.2f;
        view->search_query[0] = '\0';
        view->search_query_len = 0u;
        view->search_match_count = 0u;
        view->search_current = 0u;
        return true;
    case 'n': term_search_step(view, 1); return true;
    case 'N': term_search_step(view, -1); return true;
    case 'y':
        (void)wsap_terminal_view_copy(view);
        if (view->term->vi_visual != 0) {
            wsap_term_vi_set_visual(view->term, 0);
        }
        return true;
    default:
        return false;
    }
}

static uint16_t map_ui_key_to_vtcore(uint8_t key)
{
    switch ((wui_tk_ui_key)key) {
    case WUI_TK_UI_KEY_ENTER: return WSAP_VTCORE_KEY_RETURN;
    case WUI_TK_UI_KEY_ESCAPE: return WSAP_VTCORE_KEY_ESCAPE;
    case WUI_TK_UI_KEY_TAB: return WSAP_VTCORE_KEY_TAB;
    case WUI_TK_UI_KEY_BACKSPACE: return WSAP_VTCORE_KEY_BACKSPACE;
    case WUI_TK_UI_KEY_DELETE: return WSAP_VTCORE_KEY_DELETE;
    case WUI_TK_UI_KEY_INSERT: return WSAP_VTCORE_KEY_INSERT;
    case WUI_TK_UI_KEY_UP: return WSAP_VTCORE_KEY_UP;
    case WUI_TK_UI_KEY_DOWN: return WSAP_VTCORE_KEY_DOWN;
    case WUI_TK_UI_KEY_LEFT: return WSAP_VTCORE_KEY_LEFT;
    case WUI_TK_UI_KEY_RIGHT: return WSAP_VTCORE_KEY_RIGHT;
    case WUI_TK_UI_KEY_HOME: return WSAP_VTCORE_KEY_HOME;
    case WUI_TK_UI_KEY_END: return WSAP_VTCORE_KEY_END;
    case WUI_TK_UI_KEY_PAGE_UP: return WSAP_VTCORE_KEY_PAGE_UP;
    case WUI_TK_UI_KEY_PAGE_DOWN: return WSAP_VTCORE_KEY_PAGE_DOWN;
    case WUI_TK_UI_KEY_F1: return WSAP_VTCORE_KEY_F1;
    case WUI_TK_UI_KEY_F2: return WSAP_VTCORE_KEY_F2;
    case WUI_TK_UI_KEY_F3: return WSAP_VTCORE_KEY_F3;
    case WUI_TK_UI_KEY_F4: return WSAP_VTCORE_KEY_F4;
    case WUI_TK_UI_KEY_F5: return WSAP_VTCORE_KEY_F5;
    case WUI_TK_UI_KEY_F6: return WSAP_VTCORE_KEY_F6;
    case WUI_TK_UI_KEY_F7: return WSAP_VTCORE_KEY_F7;
    case WUI_TK_UI_KEY_F8: return WSAP_VTCORE_KEY_F8;
    case WUI_TK_UI_KEY_F9: return WSAP_VTCORE_KEY_F9;
    case WUI_TK_UI_KEY_F10: return WSAP_VTCORE_KEY_F10;
    case WUI_TK_UI_KEY_F11: return WSAP_VTCORE_KEY_F11;
    case WUI_TK_UI_KEY_F12: return WSAP_VTCORE_KEY_F12;
    case WUI_TK_UI_KEY_KP_ENTER: return WSAP_VTCORE_KEY_KP_ENTER;
    default: return WSAP_VTCORE_KEY_NONE;
    }
}

static wui_tk_color resolve_vt_color(const struct wsap_vtcore_view *v,
                                     wsap_vtcore_color c,
                                     wui_tk_color fallback)
{
    uint32_t argb = wsap_vtcore_view_color(v, c);
    if (argb == 0u) {
        return fallback;
    }
    return wui_tk_color_from_argb32(argb);
}

static void draw_term_text(const wsap_terminal_view *view,
                           wui_tk_paint_context *paint,
                           wui_tk_rect2i r,
                           const char *utf8, size_t len,
                           int fsize, int cw, int ch,
                           bool bold, wui_tk_color fg)
{
    if (!utf8 || len == 0u || r.width <= 0 || r.height <= 0) {
        return;
    }
    if (view->fonts) {
        wui_tk_scene_text_style tst = {
            .family = "monospace",
            .role = bold ? WUI_TK_FONT_MONO_BOLD : WUI_TK_FONT_MONO,
            .weight = bold ? 700u : 400u,
            .size_px = (float)fsize,
            .line_height_px = (float)ch,
            .color = fg,
        };
        wui_tk_scene_add_text_run_px(paint->scene, r, wui_tk_str_from(utf8, len), &tst);
    } else {
        wui_tk_grid_text_style gs = {
            .advance = cw,
            .cell_h = ch,
            .flags = bold ? WUI_TK_GRID_TEXT_BOLD : WUI_TK_GRID_TEXT_PLAIN,
        };
        wui_tk_paint_text(paint, r, gs, fg, wui_tk_str_from(utf8, len));
    }
}

static void term_search_refresh(wsap_terminal_view *view, bool jump_to_nearest)
{
    if (!view || !view->term) {
        return;
    }
    if (view->search_query_len == 0u || view->search_query[0] == '\0') {
        view->search_match_count = 0u;
        view->search_current = 0u;
        view->search_truncated = false;
        return;
    }
    if (!view->search_matches) {
        view->search_matches = malloc(TERM_SEARCH_MAX_MATCHES * sizeof(*view->search_matches));
        if (!view->search_matches) {
            view->search_match_count = 0u;
            return;
        }
        view->search_match_cap = TERM_SEARCH_MAX_MATCHES;
    }
    view->search_match_count = wsap_term_search_scrollback(
        view->term, view->search_query, false,
        view->search_matches, view->search_match_cap,
        &view->search_truncated);
    if (view->search_match_count == 0u) {
        view->search_current = 0u;
        return;
    }
    if (jump_to_nearest) {
        int cur_off = wsap_term_scroll_offset(view->term);
        int rows = view->term->rows > 0 ? view->term->rows : 1;
        int cur_top = cur_off + rows - 1;
        /* Pick the newest match visible at or above the current viewport bottom. */
        size_t best = view->search_match_count - 1u;
        for (size_t i = view->search_match_count; i > 0u; i--) {
            if (view->search_matches[i - 1u].hist_row >= cur_off &&
                view->search_matches[i - 1u].hist_row <= cur_top) {
                best = i - 1u;
                break;
            }
        }
        view->search_current = best;
        if (view->search_matches[best].hist_row < cur_off ||
            view->search_matches[best].hist_row > cur_top) {
            wsap_term_scroll_to_hist_row(view->term, view->search_matches[best].hist_row);
        }
    } else if (view->search_current >= view->search_match_count) {
        view->search_current = view->search_match_count - 1u;
    }
}

static void term_search_step(wsap_terminal_view *view, int delta)
{
    if (!view || !view->term || view->search_match_count == 0u) {
        return;
    }
    if (delta >= 0) {
        view->search_current = (view->search_current + 1u) % view->search_match_count;
    } else {
        view->search_current = (view->search_current == 0u)
            ? view->search_match_count - 1u : view->search_current - 1u;
    }
    const struct wsap_term_match *m = &view->search_matches[view->search_current];
    if (view->term->vi_mode) {
        wsap_term_vi_goto_hist(view->term, m->hist_row, m->start_col);
    } else {
        wsap_term_scroll_to_hist_row(view->term, m->hist_row);
    }
    wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

static float ease_out_expo(float t)
{
    if (t <= 0.0f) return 0.0f;
    if (t >= 1.0f) return 1.0f;
    return 1.0f - powf(2.0f, -10.0f * t);
}

static void paint_search_bar(wsap_terminal_view *view, wui_tk_paint_context *paint,
                             wui_tk_rect2i bounds, const wsap_theme *th,
                             int cw, int ch)
{
    float alpha = view->search_anim_active ? view->search_anim : (view->search_open ? 1.0f : 0.0f);
    if (alpha <= 0.01f) {
        return;
    }
    int slide_y = (int)((1.0f - alpha) * -10.0f);

    int bar_w = bounds.width - 20;
    if (bar_w > 340) bar_w = 340;
    if (bar_w < 160) bar_w = bounds.width - 8;
    int bar_h = ch + 10;
    if (bar_h < 28) bar_h = 28;
    int bx = bounds.width - bar_w - 10;
    int by = 6 + slide_y;
    if (bx < 4) bx = 4;

    wui_tk_rect2i bar = { bx, by, bar_w, bar_h };
    view->search_bar_rect = bar;
    wui_tk_scene_add_shadow_px(paint->scene, bar, 5, 12,
                               wui_tk_color_scale_alpha(wui_tk_rgba(0, 0, 0, 105), alpha));
    wui_tk_scene_add_rounded_rect_px(paint->scene, bar, 5,
                                     wui_tk_color_scale_alpha(th->elevated, alpha));
    /* Subtle accent focus ring while the find bar is open. */
    wui_tk_color ring = view->search_closing
        ? wui_tk_color_scale_alpha(th->border, alpha)
        : wui_tk_color_scale_alpha(th->accent, 0.72f * alpha);
    wui_tk_scene_add_rounded_rect_stroke_px(paint->scene, bar, 5, 1, ring);

    int btn_w = 22;
    int close_x = bx + bar_w - btn_w - 4;
    int next_x = close_x - btn_w - 2;
    int prev_x = next_x - btn_w - 2;
    int btn_y = by + 3;
    int btn_h = bar_h - 6;
    view->search_prev_rect = (wui_tk_rect2i){ prev_x, btn_y, btn_w, btn_h };
    view->search_next_rect = (wui_tk_rect2i){ next_x, btn_y, btn_w, btn_h };
    view->search_close_rect = (wui_tk_rect2i){ close_x, btn_y, btn_w, btn_h };

    const struct { int id; wui_tk_rect2i r; const char *lbl; } btns[3] = {
        { 1, view->search_prev_rect, "\xe2\x86\x91" },
        { 2, view->search_next_rect, "\xe2\x86\x93" },
        { 3, view->search_close_rect, "\xc3\x97" },
    };
    int ui_sz = view->font_size_px > 12 ? view->font_size_px - 1 : 12;
    for (int i = 0; i < 3; i++) {
        if (view->search_hover_btn == btns[i].id) {
            wui_tk_scene_add_rounded_rect_px(paint->scene, btns[i].r, 3,
                                             wui_tk_color_scale_alpha(th->hover, alpha));
        }
        wui_tk_rect2i tr = { btns[i].r.x + 6, btns[i].r.y + (btn_h - ch) / 2, btn_w - 6, ch };
        wui_tk_color bfg = view->search_hover_btn == btns[i].id ? th->fg : th->fg_muted;
        draw_term_text(view, paint, tr, btns[i].lbl, strlen(btns[i].lbl),
                       ui_sz, cw, ch, false, wui_tk_color_scale_alpha(bfg, alpha));
    }

    char count_buf[48];
    if (view->search_query_len == 0u) {
        count_buf[0] = '\0';
    } else if (view->search_match_count == 0u) {
        snprintf(count_buf, sizeof(count_buf), "0/0");
    } else {
        snprintf(count_buf, sizeof(count_buf), "%zu/%zu%s",
                 view->search_current + 1u, view->search_match_count,
                 view->search_truncated ? "+" : "");
    }
    int count_w = count_buf[0] ? (int)strlen(count_buf) * 7 + 8 : 0;
    int count_x = prev_x - count_w;
    if (count_buf[0] && count_w > 0) {
        wui_tk_rect2i cr = { count_x, by + (bar_h - ch) / 2, count_w, ch };
        wui_tk_color cfg = view->search_match_count == 0u ? th->error : th->fg_muted;
        draw_term_text(view, paint, cr, count_buf, strlen(count_buf),
                       11, cw, ch, false, wui_tk_color_scale_alpha(cfg, alpha));
    }

    int qx = bx + 8;
    int qw = count_x - qx - 6;
    if (qw > 10) {
        wui_tk_rect2i qr = { qx, by + (bar_h - ch) / 2, qw, ch };
        wui_tk_paint_push_clip(paint, qr);
        if (view->search_query_len > 0u) {
            const char *prefix = view->search_from_vi ? "/" : "";
            char disp[260];
            int dn = snprintf(disp, sizeof(disp), "%s%s", prefix, view->search_query);
            if (dn > 0) {
                draw_term_text(view, paint, qr, disp, (size_t)dn,
                               ui_sz, cw, ch, false,
                               wui_tk_color_scale_alpha(th->fg, alpha));
                int caret_off = (int)((float)dn * (float)(cw > 0 ? cw : 7) * 0.92f);
                if (view->fonts) {
                    wui_tk_font_text_style fst = {
                        .family = "monospace",
                        .role = WUI_TK_FONT_MONO,
                        .size_px = (float)ui_sz,
                        .device_pixel_ratio = 1.0f,
                    };
                    wui_tk_font_text_extent ext = { 0 };
                    if (wui_tk_font_measure_text_px(
                            view->fonts, &fst, wui_tk_str_from(disp, (size_t)dn),
                            0.0f, &ext) == WUI_TK_OK) {
                        caret_off = (int)(ext.width_px + 1.0f);
                    }
                }
                int caret_x = qx + caret_off;
                if (caret_x > qx + qw - 2) caret_x = qx + qw - 2;
                wui_tk_paint_rect(paint, (wui_tk_rect2i){ caret_x, qr.y + 2, 1, ch - 4 },
                                  wui_tk_color_scale_alpha(th->caret, alpha));
            }
        } else {
            const char *ph = view->search_from_vi ? "/ Search..." : "Find in terminal...";
            draw_term_text(view, paint, qr, ph, strlen(ph),
                           ui_sz, cw, ch, false,
                           wui_tk_color_scale_alpha(th->fg_muted, alpha));
        }
        wui_tk_paint_pop_clip(paint);
    }
}

static void term_paint(const wui_tk_widget *widget, wui_tk_paint_context *paint)
{
    wsap_terminal_view *view = WUI_TK_CONTAINER_OF((wui_tk_widget *)widget,
                                                   wsap_terminal_view, widget);
    const wsap_theme *th = view->theme ? view->theme : wsap_theme_at(0);
    wui_tk_rect2i bounds = wui_tk_paint_bounds(paint);
    wui_tk_paint_rect(paint, bounds, th->panel);

    if (!view->term || bounds.width <= 0 || bounds.height <= 0) {
        return;
    }
    const struct wsap_vtcore_snapshot *snap = wsap_term_snapshot(view->term);
    if (!snap) {
        return;
    }
    const struct wsap_vtcore_view *v = wsap_vtcore_snapshot_view(snap);
    if (!v || v->size.x <= 0 || v->size.y <= 0) {
        return;
    }

    int cw = view->cell_w > 0 ? view->cell_w : 8;
    int ch = view->cell_h > 0 ? view->cell_h : 16;
    int pad_x = 8;
    int pad_y = 6;
    int fsize = view->font_size_px > 0 ? view->font_size_px : 13;

    wui_tk_paint_push_clip(paint, bounds);

    wui_tk_color default_bg = resolve_vt_color(v, WSAP_VTCORE_COLOR_BG, th->panel);
    wui_tk_color default_fg = resolve_vt_color(v, WSAP_VTCORE_COLOR_FG, th->fg);
    wui_tk_color cursor_color = resolve_vt_color(v, wsap_vtcore_color_index(258), th->caret);
    (void)cursor_color;

    int max_rows = (bounds.height - pad_y) / ch + 1;
    if (max_rows > v->size.y) {
        max_rows = v->size.y;
    }

    wui_tk_grid_text_style gstyle = {
        .advance = cw,
        .cell_h = ch,
        .flags = WUI_TK_GRID_TEXT_PLAIN,
    };

    char run_buf[1024];
    for (int y = 0; y < max_rows; y++) {
        const struct wsap_vtcore_cell *row = wsap_vtcore_snapshot_row(snap, y);
        if (!row) {
            continue;
        }
        struct wsap_vtcore_span sel = wsap_vtcore_snapshot_row_selection(snap, y);
        const wsap_vtcore_color *ul_colors = wsap_vtcore_snapshot_row_underline_colors(snap, y);
        int py = pad_y + y * ch;

        int x = 0;
        while (x < v->size.x) {
            const struct wsap_vtcore_cell *cell = &row[x];
            if (cell->width == 0 || (cell->attrs & WSAP_VTCORE_ATTR_WRAP_PAD) != 0u) {
                x++;
                continue;
            }
            wui_tk_color fg = resolve_vt_color(v, cell->fg, default_fg);
            wui_tk_color bg = resolve_vt_color(v, cell->bg, default_bg);
            bool in_sel = (sel.end > sel.begin && x >= sel.begin && x < sel.end);
            if (v->reverse_video) {
                wui_tk_color tmp = fg;
                fg = bg;
                bg = tmp;
            }
            if (in_sel) {
                bg = th->selection;
            }
            if (cell->attrs & WSAP_VTCORE_ATTR_FAINT) {
                fg = wui_tk_color_scale_alpha(fg, 0.65f);
            }
            if (!wui_tk_color_eq(bg, default_bg)) {
                int w_cells = cell->width > 1 ? cell->width : 1;
                int x0 = col_to_x(view, x);
                int x1 = col_to_x(view, x + w_cells);
                wui_tk_rect2i bgr = { x0, py, x1 - x0, ch };
                wui_tk_paint_rect(paint, bgr, bg);
            }

            /* Batch contiguous ASCII/UTF-8 cells sharing the same fg/attrs/ul. */
            if (cell->attrs & WSAP_VTCORE_ATTR_CONCEAL) {
                x += (cell->width > 1) ? cell->width : 1;
                continue;
            }
            uint16_t mask = (uint16_t)(WSAP_VTCORE_ATTR_BOLD | WSAP_VTCORE_ATTR_ITALIC |
                                       WSAP_VTCORE_ATTR_UNDERLINE_MASK | WSAP_VTCORE_ATTR_STRIKE |
                                       WSAP_VTCORE_ATTR_FAINT | WSAP_VTCORE_ATTR_CONCEAL);
            uint16_t style_bits = (uint16_t)(cell->attrs & mask);
            int run_start = x;
            int run_cols = 0;
            size_t run_len = 0u;
            bool has_text = false;

            while (x < v->size.x && run_len + 16u < sizeof(run_buf)) {
                const struct wsap_vtcore_cell *c = &row[x];
                if (c->width == 0 || (c->attrs & WSAP_VTCORE_ATTR_WRAP_PAD) != 0u) {
                    x++;
                    break;
                }
                wui_tk_color cfg = resolve_vt_color(v, c->fg, default_fg);
                wui_tk_color cbg = resolve_vt_color(v, c->bg, default_bg);
                bool c_sel = (sel.end > sel.begin && x >= sel.begin && x < sel.end);
                if (v->reverse_video) {
                    wui_tk_color tmp = cfg;
                    cfg = cbg;
                    cbg = tmp;
                }
                if (c_sel) {
                    cbg = th->selection;
                }
                if (c->attrs & WSAP_VTCORE_ATTR_FAINT) {
                    cfg = wui_tk_color_scale_alpha(cfg, 0.65f);
                }
                if (c_sel != in_sel || !wui_tk_color_eq(cfg, fg) ||
                    (uint16_t)(c->attrs & mask) != style_bits) {
                    break;
                }
                if (x > run_start && !wui_tk_color_eq(cbg, default_bg)) {
                    int w_cells = c->width > 1 ? c->width : 1;
                    int x0 = col_to_x(view, x);
                    int x1 = col_to_x(view, x + w_cells);
                    wui_tk_paint_rect(paint, (wui_tk_rect2i){ x0, py, x1 - x0, ch }, cbg);
                }
                if (c->text != 0u && c->text != ' ') {
                    has_text = true;
                }
                run_len += cell_to_utf8(snap, c, run_buf + run_len, sizeof(run_buf) - run_len);
                int adv = c->width > 1 ? c->width : 1;
                run_cols += adv;
                x += adv;
                if (adv > 1) {
                    break;
                }
            }

            if (has_text && run_len > 0u) {
                int rx0 = col_to_x(view, run_start);
                int rx1 = col_to_x(view, run_start + run_cols);
                wui_tk_rect2i tr = { rx0, py, rx1 - rx0, ch };
                if (view->fonts) {
                    wui_tk_scene_text_style tst = {
                        .family = "monospace",
                        .role = (style_bits & WSAP_VTCORE_ATTR_BOLD)
                            ? WUI_TK_FONT_MONO_BOLD : WUI_TK_FONT_MONO,
                        .weight = (style_bits & WSAP_VTCORE_ATTR_BOLD) ? 700u : 400u,
                        .italic = (style_bits & WSAP_VTCORE_ATTR_ITALIC) != 0u,
                        .size_px = (float)fsize,
                        .line_height_px = (float)ch,
                        .color = fg,
                    };
                    wui_tk_scene_add_text_run_px(paint->scene, tr,
                                                 wui_tk_str_from(run_buf, run_len), &tst);
                } else {
                    gstyle.flags = 0u;
                    if (style_bits & WSAP_VTCORE_ATTR_BOLD) gstyle.flags |= WUI_TK_GRID_TEXT_BOLD;
                    if (style_bits & WSAP_VTCORE_ATTR_ITALIC) gstyle.flags |= WUI_TK_GRID_TEXT_ITALIC;
                    wui_tk_paint_text(paint, tr, gstyle, fg, wui_tk_str_from(run_buf, run_len));
                }
            }

            enum wsap_vtcore_underline ul = wsap_vtcore_attr_underline(style_bits);
            if (ul != WSAP_VTCORE_UNDERLINE_NONE && run_cols > 0) {
                wui_tk_color ulc = fg;
                if (ul_colors && ul_colors[run_start] != WSAP_VTCORE_COLOR_NONE) {
                    ulc = resolve_vt_color(v, ul_colors[run_start], fg);
                }
                int ux0 = col_to_x(view, run_start);
                int ux1 = col_to_x(view, run_start + run_cols);
                wui_tk_rect2i ur = { ux0, py + ch - 2, ux1 - ux0, 2 };
                if (ul == WSAP_VTCORE_UNDERLINE_CURLY) {
                    wui_tk_scene_add_wavy_underline_px(paint->scene, ur, 2, 6, 1, ulc);
                } else {
                    wui_tk_paint_rect(paint, (wui_tk_rect2i){ ur.x, py + ch - 2, ur.width, 1 }, ulc);
                    if (ul == WSAP_VTCORE_UNDERLINE_DOUBLE) {
                        wui_tk_paint_rect(paint, (wui_tk_rect2i){ ur.x, py + ch - 4, ur.width, 1 }, ulc);
                    }
                }
            }
            if ((style_bits & WSAP_VTCORE_ATTR_STRIKE) != 0u && run_cols > 0) {
                int sx0 = col_to_x(view, run_start);
                int sx1 = col_to_x(view, run_start + run_cols);
                wui_tk_paint_rect(paint, (wui_tk_rect2i){ sx0, py + ch / 2, sx1 - sx0, 1 }, fg);
            }
        }
    }

    /* Highlight visible search matches, spanning multiple rows for soft-wrapped hits. */
    if (view->search_match_count > 0u && view->search_matches) {
        for (size_t mi = 0u; mi < view->search_match_count; mi++) {
            const struct wsap_term_match *m = &view->search_matches[mi];
            bool active = (mi == view->search_current);
            int end_hr = (m->end_hist_row <= m->hist_row) ? m->end_hist_row : m->hist_row;
            for (int hr = m->hist_row; hr >= end_hr; hr--) {
                int vy = v->scroll_offset + (v->size.y - 1) - hr;
                if (vy < 0 || vy >= max_rows) {
                    continue;
                }
                int sc = (hr == m->hist_row) ? m->start_col : 0;
                int ec = (hr == end_hr) ? m->end_col : v->size.x;
                if (ec <= sc) {
                    continue;
                }
                int x0 = col_to_x(view, sc);
                int x1 = col_to_x(view, ec);
                wui_tk_rect2i mr = { x0, pad_y + vy * ch, x1 - x0, ch };
                wui_tk_paint_rect(paint, mr, active ? th->find_active : th->find_match);
                if (active) {
                    wui_tk_paint_rect_stroke(paint, mr, 1, th->accent);
                }
            }
        }
    }

    /* Draw hover underline on detected URL or file:line[:col] reference. */
    if (view->hover_link_valid && view->hover_link_row >= 0 &&
        view->hover_link_row < max_rows && view->hover_link_end > view->hover_link_start) {
        int ux0 = col_to_x(view, view->hover_link_start);
        int ux1 = col_to_x(view, view->hover_link_end);
        int uy = pad_y + view->hover_link_row * ch + ch - 2;
        wui_tk_paint_rect(paint, (wui_tk_rect2i){ ux0, uy, ux1 - ux0, 1 }, th->accent);
    }

    /* Draw vi-mode or live terminal cursor. */
    if (view->term->vi_mode) {
        int vx = view->term->vi_col;
        int vy = view->term->vi_row;
        if (vx >= 0 && vx < v->size.x && vy >= 0 && vy < max_rows) {
            int cx0 = col_to_x(view, vx);
            wui_tk_rect2i cr = { cx0, pad_y + vy * ch, col_to_x(view, vx + 1) - cx0, ch };
            wui_tk_paint_rect_stroke(paint, cr, 2, th->accent);
        }
        const char *mode_lbl = view->term->vi_visual == 2
            ? "-- VISUAL LINE --"
            : (view->term->vi_visual == 1 ? "-- VISUAL --" : "-- VI --");
        int ml = (int)strlen(mode_lbl);
        int pill_w = ml * 7 + 16;
        int pill_h = ch + 2;
        wui_tk_rect2i pill = { bounds.width - pill_w - 8, bounds.height - pill_h - 6,
                               pill_w, pill_h };
        wui_tk_scene_add_rounded_rect_px(paint->scene, pill, 4, th->elevated);
        wui_tk_scene_add_rounded_rect_stroke_px(paint->scene, pill, 4, 1, th->accent);
        draw_term_text(view, paint,
                       (wui_tk_rect2i){ pill.x + 8, pill.y + 1, pill_w - 12, ch },
                       mode_lbl, (size_t)ml, 11, cw, ch, true, th->accent);
    } else if (v->scroll_offset == 0 && v->cursor.visible &&
               (!v->cursor.blink || view->cursor_blink_on)) {
        int cx = v->cursor.pos.x;
        int cy = v->cursor.pos.y;
        if (cx >= 0 && cx < v->size.x && cy >= 0 && cy < max_rows) {
            int cx0 = col_to_x(view, cx);
            wui_tk_rect2i cr = { cx0, pad_y + cy * ch, col_to_x(view, cx + 1) - cx0, ch };
            wui_tk_color cc = wui_tk_color_scale_alpha(th->caret, 0.85f);
            switch (v->cursor.style) {
            case WSAP_VTCORE_CURSOR_BAR:
                cr.width = 2;
                wui_tk_paint_rect(paint, cr, cc);
                break;
            case WSAP_VTCORE_CURSOR_UNDERLINE:
                cr.y += ch - 2;
                cr.height = 2;
                wui_tk_paint_rect(paint, cr, cc);
                break;
            default:
                wui_tk_paint_rect(paint, cr, wui_tk_color_scale_alpha(th->caret, 0.55f));
                break;
            }
        }
    }

    if (view->search_open || view->search_closing) {
        paint_search_bar(view, paint, bounds, th, cw, ch);
    }

    if (view->term->exited) {
        wui_tk_rect2i badge = { pad_x, bounds.height - ch - 4, bounds.width - 2 * pad_x, ch };
        wui_tk_paint_rect(paint, badge, wui_tk_color_scale_alpha(th->surface, 0.9f));
        char msg[128];
        int mn = snprintf(msg, sizeof(msg), "[Process exited with status %d]",
                          view->term->exit_status);
        if (mn > 0) {
            wui_tk_grid_text_style gs = { .advance = cw, .cell_h = ch };
            wui_tk_paint_text(paint, badge, gs, th->fg_muted,
                              wui_tk_str_from(msg, (size_t)mn));
        }
    }

    if (view->has_split_state) {
        if (view->is_active_pane) {
            wui_tk_paint_rect(paint, (wui_tk_rect2i){ 0, 0, bounds.width, 2 },
                              wui_tk_color_scale_alpha(th->accent, 0.85f));
        } else {
            wui_tk_paint_rect(paint, (wui_tk_rect2i){ 0, 0, bounds.width, bounds.height },
                              wui_tk_color_scale_alpha(th->panel, 0.30f));
        }
    }

    wui_tk_paint_pop_clip(paint);
}

static void term_layout(wui_tk_widget *widget, wui_tk_rect2i bounds)
{
    widget->bounds = bounds;
    wsap_terminal_view *view = WUI_TK_CONTAINER_OF(widget, wsap_terminal_view, widget);
    wsap_terminal_view_sync_size(view);
}

static void open_url_safe(const char *url)
{
    if (!url || !url[0]) {
        return;
    }
    if (strncmp(url, "http://", 7) != 0 &&
        strncmp(url, "https://", 8) != 0 &&
        strncmp(url, "file://", 7) != 0) {
        return;
    }
    /* Double-fork so init reaps xdg-open and the editor never accumulates zombies. */
    pid_t pid = fork();
    if (pid == 0) {
        (void)setsid();
        pid_t pid2 = fork();
        if (pid2 == 0) {
            int devnull = open("/dev/null", O_RDWR);
            if (devnull >= 0) {
                (void)dup2(devnull, STDIN_FILENO);
                (void)dup2(devnull, STDOUT_FILENO);
                (void)dup2(devnull, STDERR_FILENO);
                if (devnull > STDERR_FILENO) {
                    close(devnull);
                }
            }
            char *const args[] = { "xdg-open", (char *)url, NULL };
            execvp("xdg-open", args);
            _exit(127);
        }
        _exit(pid2 < 0 ? 127 : 0);
    } else if (pid > 0) {
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
        }
    }
}

static bool is_url_char(unsigned char c)
{
    return c > 0x20u && c < 0x7fu && strchr("<>\"'`(){}[]", (int)c) == NULL;
}

static bool is_path_delim(unsigned char c)
{
    return c <= 0x20u || c >= 0x7fu || strchr("<>\"'`()[]{},;!?=", (int)c) != NULL;
}

static bool parse_file_ref(const char *tok, size_t len,
                           char *out_path, size_t path_cap,
                           uint32_t *out_line, uint32_t *out_col)
{
    if (!tok || len < 3u || len >= path_cap) {
        return false;
    }
    /* Strip trailing punctuation like "." or ":" that follows sentences/diagnostics. */
    while (len > 0u && (tok[len - 1u] == '.' || tok[len - 1u] == ':')) {
        len--;
    }
    /* Find trailing :line[:col]. */
    size_t c1 = len;
    while (c1 > 0u && isdigit((unsigned char)tok[c1 - 1u])) {
        c1--;
    }
    if (c1 == len || c1 == 0u || tok[c1 - 1u] != ':') {
        return false;
    }
    size_t num1_start = c1;
    size_t num1_len = len - c1;
    size_t p_end = c1 - 1u;
    uint32_t line = 0u;
    uint32_t col = 0u;

    /* Check whether there is a second :line before :col. */
    size_t c0 = p_end;
    while (c0 > 0u && isdigit((unsigned char)tok[c0 - 1u])) {
        c0--;
    }
    if (c0 < p_end && c0 > 0u && tok[c0 - 1u] == ':') {
        for (size_t i = c0; i < p_end; i++) {
            line = line * 10u + (uint32_t)(tok[i] - '0');
            if (line > 10000000u) return false;
        }
        for (size_t i = num1_start; i < len; i++) {
            col = col * 10u + (uint32_t)(tok[i] - '0');
            if (col > 10000000u) return false;
        }
        p_end = c0 - 1u;
    } else {
        (void)num1_len;
        for (size_t i = num1_start; i < len; i++) {
            line = line * 10u + (uint32_t)(tok[i] - '0');
            if (line > 10000000u) return false;
        }
    }
    if (line == 0u || p_end == 0u || p_end >= path_cap) {
        return false;
    }
    if (strncasecmp(tok, "http", 4) == 0 && p_end == 4u) {
        return false;
    }
    if (strncasecmp(tok, "https", 5) == 0 && p_end == 5u) {
        return false;
    }
    if (strncasecmp(tok, "file", 4) == 0 && p_end == 4u) {
        return false;
    }
    bool has_slash = false;
    bool has_ext = false;
    bool all_digits = true;
    for (size_t i = 0u; i < p_end; i++) {
        unsigned char ch = (unsigned char)tok[i];
        if (ch == '/') {
            has_slash = true;
            has_ext = false;
        } else if (ch == '.' && i > 0u && i + 1u < p_end &&
                   isalpha((unsigned char)tok[i + 1u])) {
            has_ext = true;
        }
        if (!isdigit(ch)) {
            all_digits = false;
        }
    }
    if (all_digits || (!has_slash && !has_ext &&
        !(p_end == 8u && strncasecmp(tok, "Makefile", 8) == 0) &&
        !(p_end == 10u && strncasecmp(tok, "Dockerfile", 10) == 0))) {
        return false;
    }
    memcpy(out_path, tok, p_end);
    out_path[p_end] = '\0';
    *out_line = line;
    *out_col = col;
    return true;
}

static bool detect_link_at(wsap_terminal_view *view, int col, int row,
                           bool *out_is_url, int *out_start, int *out_end,
                           char *out_target, size_t target_cap,
                           uint32_t *out_line, uint32_t *out_col)
{
    if (!view || !view->term || col < 0 || row < 0) {
        return false;
    }
    const struct wsap_vtcore_snapshot *snap = wsap_term_snapshot(view->term);
    if (!snap) {
        return false;
    }
    const struct wsap_vtcore_view *v = wsap_vtcore_snapshot_view(snap);
    if (!v || row >= v->size.y || col >= v->size.x) {
        return false;
    }

    char *osc_url = wsap_term_link_at(view->term, col, row);
    if (osc_url) {
        int s = col;
        int e = col + 1;
        while (s > 0) {
            char *u = wsap_term_link_at(view->term, s - 1, row);
            bool same = u && strcmp(u, osc_url) == 0;
            free(u);
            if (!same) break;
            s--;
        }
        while (e < v->size.x) {
            char *u = wsap_term_link_at(view->term, e, row);
            bool same = u && strcmp(u, osc_url) == 0;
            free(u);
            if (!same) break;
            e++;
        }
        snprintf(out_target, target_cap, "%s", osc_url);
        free(osc_url);
        *out_is_url = true;
        *out_start = s;
        *out_end = e;
        *out_line = 0u;
        *out_col = 0u;
        return true;
    }

    const struct wsap_vtcore_cell *cells = wsap_vtcore_snapshot_row(snap, row);
    if (!cells) {
        return false;
    }
    char line_buf[1024];
    int col_of_byte[1024];
    size_t len = 0u;
    int target_byte = -1;
    for (int x = 0; x < v->size.x && len + 4u < sizeof(line_buf); x++) {
        if (x == col) {
            target_byte = (int)len;
        }
        uint32_t cp = cells[x].text;
        if (cp == 0u || (cp & WSAP_VTCORE_TEXT_CLUSTER) != 0u || cp >= 0x80u) {
            line_buf[len] = (cp == 0u) ? ' ' : (char)0x7fu;
            col_of_byte[len] = x;
            len++;
        } else {
            line_buf[len] = (char)cp;
            col_of_byte[len] = x;
            len++;
        }
    }
    line_buf[len] = '\0';
    if (target_byte < 0 || (size_t)target_byte >= len) {
        return false;
    }

    /* Check plain http://, https://, and file:// URLs first. */
    static const char *const schemes[] = { "https://", "http://", "file://" };
    for (size_t i = 0u; i < len; i++) {
        size_t slen = 0u;
        for (size_t k = 0u; k < 3u; k++) {
            size_t kl = strlen(schemes[k]);
            if (i + kl <= len && strncasecmp(line_buf + i, schemes[k], kl) == 0) {
                slen = kl;
                break;
            }
        }
        if (slen == 0u) {
            continue;
        }
        size_t j = i + slen;
        while (j < len && is_url_char((unsigned char)line_buf[j])) {
            j++;
        }
        while (j > i + slen && strchr(".,;:!?", line_buf[j - 1u]) != NULL) {
            j--;
        }
        if ((size_t)target_byte >= i && (size_t)target_byte < j) {
            size_t ulen = j - i;
            if (ulen >= target_cap) ulen = target_cap - 1u;
            memcpy(out_target, line_buf + i, ulen);
            out_target[ulen] = '\0';
            *out_is_url = true;
            *out_start = col_of_byte[i];
            *out_end = col_of_byte[j - 1u] + 1;
            *out_line = 0u;
            *out_col = 0u;
            return true;
        }
        i = j;
    }

    /* Check file:line[:col] references. */
    size_t s = (size_t)target_byte;
    if (is_path_delim((unsigned char)line_buf[s])) {
        return false;
    }
    while (s > 0u && !is_path_delim((unsigned char)line_buf[s - 1u])) {
        s--;
    }
    size_t e = (size_t)target_byte + 1u;
    while (e < len && !is_path_delim((unsigned char)line_buf[e])) {
        e++;
    }
    char rel[1024];
    uint32_t ln = 0u;
    uint32_t cl = 0u;
    if (!parse_file_ref(line_buf + s, e - s, rel, sizeof(rel), &ln, &cl)) {
        return false;
    }
    /* Tighten visual underline to exclude trailing prose punctuation. */
    size_t vis_end = e;
    while (vis_end > s && (line_buf[vis_end - 1u] == '.' || line_buf[vis_end - 1u] == ':')) {
        vis_end--;
    }
    if (rel[0] != '/') {
        char *cwd = wsap_vtcore_cwd(view->term->core);
        bool used_joined = false;
        if (cwd && cwd[0]) {
            size_t clen = strlen(cwd);
            size_t rlen = strlen(rel);
            char joined[1024];
            if (clen + 1u + rlen < sizeof(joined)) {
                memcpy(joined, cwd, clen);
                joined[clen] = '/';
                memcpy(joined + clen + 1u, rel, rlen + 1u);
                if (access(joined, F_OK) == 0 && clen + 1u + rlen < target_cap) {
                    memcpy(out_target, joined, clen + 1u + rlen + 1u);
                    used_joined = true;
                }
            }
        }
        if (!used_joined) {
            snprintf(out_target, target_cap, "%s", rel);
        }
        if (cwd) {
            wsap_vtcore_text_free(cwd);
        }
    } else {
        snprintf(out_target, target_cap, "%s", rel);
    }
    *out_is_url = false;
    *out_start = col_of_byte[s];
    *out_end = col_of_byte[vis_end > s ? vis_end - 1u : s] + 1;
    *out_line = ln;
    *out_col = cl;
    return true;
}

static void search_query_backspace(wsap_terminal_view *view)
{
    if (view->search_query_len == 0u) {
        return;
    }
    size_t i = view->search_query_len - 1u;
    while (i > 0u && (((unsigned char)view->search_query[i]) & 0xC0u) == 0x80u) {
        i--;
    }
    view->search_query[i] = '\0';
    view->search_query_len = i;
    term_search_refresh(view, true);
}

static void search_query_append(wsap_terminal_view *view, const char *utf8, size_t len)
{
    if (!utf8 || len == 0u) {
        return;
    }
    size_t avail = sizeof(view->search_query) - 1u - view->search_query_len;
    if (avail == 0u) {
        return;
    }
    size_t wrote = 0u;
    for (size_t i = 0u; i < len && wrote < avail; i++) {
        char c = utf8[i];
        if (c == '\r' || c == '\n' || c == '\0') {
            break;
        }
        view->search_query[view->search_query_len + wrote++] = c;
    }
    if (wrote == 0u) {
        return;
    }
    view->search_query_len += wrote;
    view->search_query[view->search_query_len] = '\0';
    term_search_refresh(view, true);
}

static void update_hover_link(wsap_terminal_view *view, int col, int row)
{
    bool is_url = false;
    int s = 0, e = 0;
    uint32_t ln = 0u, cl = 0u;
    char target[1024];
    bool found = detect_link_at(view, col, row, &is_url, &s, &e,
                                target, sizeof(target), &ln, &cl);
    bool changed = (found != view->hover_link_valid) ||
                   (found && (row != view->hover_link_row ||
                              s != view->hover_link_start ||
                              e != view->hover_link_end ||
                              is_url != view->hover_link_is_url ||
                              strcmp(target, view->hover_link_target) != 0));
    view->hover_link_valid = found;
    if (found) {
        view->hover_link_is_url = is_url;
        view->hover_link_row = row;
        view->hover_link_start = s;
        view->hover_link_end = e;
        view->hover_link_line = ln;
        view->hover_link_col = cl;
        snprintf(view->hover_link_target, sizeof(view->hover_link_target), "%s", target);
    }
    if (changed) {
        wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    }
}

static void apply_drag_autoscroll(wsap_terminal_view *view, wui_tk_vec2i pos)
{
    int ch = view->cell_h > 0 ? view->cell_h : 16;
    int pad_y = 6;
    int rows = view->term->rows > 0 ? view->term->rows : 1;
    int top_y = view->widget.bounds.y + pad_y;
    int bot_y = top_y + rows * ch;
    int dir = 0;
    int delta_px = 0;
    if (pos.y < top_y) {
        dir = 1;
        delta_px = top_y - pos.y;
    } else if (pos.y >= bot_y) {
        dir = -1;
        delta_px = pos.y - bot_y + 1;
    }
    if (dir == 0) {
        return;
    }
    int lines = 1 + delta_px / (ch * 2);
    if (lines > 3) lines = 3;
    wsap_term_scroll_lines(view->term, dir * lines);
    int edge_row = (dir > 0) ? 0 : (rows - 1);
    if (!view->sel_drag_started) {
        wsap_term_select_start(view->term, view->sel_anchor_col, view->sel_anchor_row,
                               view->sel_anchor_right_half, WSAP_VTCORE_SELECT_CELL);
        view->sel_drag_started = true;
    }
    wsap_term_select_extend(view->term, view->sel_last_col, edge_row,
                            view->sel_last_right_half);
    wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

static enum wsap_vtcore_mouse_button map_mouse_btn(uint8_t btn)
{
    switch (btn) {
    case WUI_TK_POINTER_BUTTON_PRIMARY:   return WSAP_VTCORE_MOUSE_BUTTON_PRIMARY;
    case WUI_TK_POINTER_BUTTON_SECONDARY: return WSAP_VTCORE_MOUSE_BUTTON_SECONDARY;
    case WUI_TK_POINTER_BUTTON_MIDDLE:    return WSAP_VTCORE_MOUSE_BUTTON_MIDDLE;
    default:                              return WSAP_VTCORE_MOUSE_BUTTON_NONE;
    }
}

static bool term_event(wui_tk_widget *widget, const wui_tk_ui_event *ev)
{
    wsap_terminal_view *view = WUI_TK_CONTAINER_OF(widget, wsap_terminal_view, widget);
    if (!view->term || !ev) {
        return false;
    }

    int cw = view->cell_w > 0 ? view->cell_w : 8;
    int ch = view->cell_h > 0 ? view->cell_h : 16;
    int pad_x = 8;
    int pad_y = 6;

    switch (ev->kind) {
    case WUI_TK_EVENT_POINTER: {
        const wui_tk_pointer_event *p = &ev->data.pointer;
        float cwf = view->cell_wf > 1.0f ? view->cell_wf : (float)cw;
        int rel_x = p->pos.x - widget->bounds.x - pad_x;
        int rel_y = p->pos.y - widget->bounds.y - pad_y;
        int col = rel_x >= 0 ? (int)((float)rel_x / cwf) : 0;
        int row = rel_y >= 0 ? (rel_y / ch) : 0;
        float frac = rel_x >= 0 ? ((float)rel_x / cwf - (float)col) : 0.0f;
        bool right_half = rel_x >= 0 && frac >= 0.5f;
        bool shift = (p->mods & WUI_TK_UI_MOD_SHIFT) != 0u;
        bool ctrl = (p->mods & WUI_TK_UI_MOD_CTRL) != 0u;
        bool app_mouse = !shift && wsap_term_mouse_reporting(view->term);
        uint32_t vt_mods = p->mods & (WSAP_VTCORE_MOD_SHIFT | WSAP_VTCORE_MOD_ALT |
                                      WSAP_VTCORE_MOD_CTRL | WSAP_VTCORE_MOD_SUPER);

        if (p->kind == WUI_TK_POINTER_LEAVE) {
            bool dirty = view->hover_link_valid || view->search_hover_btn != 0;
            view->hover_link_valid = false;
            view->search_hover_btn = 0;
            if (dirty) {
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            }
            return false;
        }
        if (p->kind == WUI_TK_POINTER_SCROLL) {
            int delta = p->scroll_lines != 0 ? p->scroll_lines : (p->scroll_delta > 0.0f ? -3 : 3);
            if (app_mouse && delta != 0) {
                int steps = abs(delta);
                if (steps > 5) steps = 5;
                struct wsap_vtcore_mouse_event mev = {
                    .kind = WSAP_VTCORE_MOUSE_SCROLL,
                    .button = delta < 0 ? WSAP_VTCORE_MOUSE_WHEEL_UP
                                        : WSAP_VTCORE_MOUSE_WHEEL_DOWN,
                    .pos = { col, row },
                    .pixel = { rel_x, rel_y },
                    .mods = vt_mods,
                };
                for (int s = 0; s < steps; s++) {
                    (void)wsap_term_send_mouse(view->term, &mev);
                }
                return true;
            }
            wsap_term_scroll_lines(view->term, delta);
            view->hover_link_valid = false;
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        }
        if (p->kind == WUI_TK_POINTER_PRESS) {
            wui_tk_widget_focus(widget);
            wui_tk_vec2i local_pos = { p->pos.x - widget->bounds.x, p->pos.y - widget->bounds.y };
            if (view->search_open && p->button == WUI_TK_POINTER_BUTTON_PRIMARY &&
                wui_tk_rect2i_contains(view->search_bar_rect, local_pos)) {
                if (wui_tk_rect2i_contains(view->search_prev_rect, local_pos)) {
                    term_search_step(view, -1);
                } else if (wui_tk_rect2i_contains(view->search_next_rect, local_pos)) {
                    term_search_step(view, 1);
                } else if (wui_tk_rect2i_contains(view->search_close_rect, local_pos)) {
                    wsap_terminal_view_set_search_open(view, false);
                }
                return true;
            }
            if (app_mouse) {
                struct wsap_vtcore_mouse_event mev = {
                    .kind = WSAP_VTCORE_MOUSE_PRESS,
                    .button = map_mouse_btn(p->button),
                    .pos = { col, row },
                    .pixel = { rel_x, rel_y },
                    .mods = vt_mods,
                };
                if (mev.button != WSAP_VTCORE_MOUSE_BUTTON_NONE) {
                    (void)wsap_term_send_mouse(view->term, &mev);
                    return true;
                }
            }
            if (p->button == WUI_TK_POINTER_BUTTON_SECONDARY) {
                if (view->on_context_menu) {
                    view->on_context_menu(view->cb_ud, view, p->pos);
                    return true;
                }
                return false;
            }
            if (p->button == WUI_TK_POINTER_BUTTON_MIDDLE) {
                if (view->on_paste_request) {
                    view->on_paste_request(view->cb_ud, view, true);
                    return true;
                }
                return false;
            }
            if (p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
                if (ctrl) {
                    bool is_url = false;
                    int ls = 0, le = 0;
                    uint32_t ln = 0u, cl = 0u;
                    char target[1024];
                    if (detect_link_at(view, col, row, &is_url, &ls, &le,
                                       target, sizeof(target), &ln, &cl)) {
                        if (is_url) {
                            open_url_safe(target);
                        } else if (view->on_open_file) {
                            view->on_open_file(view->on_open_file_ud, target, ln, cl);
                        }
                        return true;
                    }
                }
                uint64_t dt = ev->time_ms >= view->last_click_ms
                    ? (ev->time_ms - view->last_click_ms) : 1000u;
                if (dt <= 450u &&
                    abs(p->pos.x - view->last_click_pos.x) < 6 &&
                    abs(p->pos.y - view->last_click_pos.y) < 6) {
                    view->click_count++;
                } else {
                    view->click_count = 1;
                }
                view->last_click_ms = ev->time_ms;
                view->last_click_pos = p->pos;

                view->selecting = true;
                view->sel_anchor_col = col;
                view->sel_anchor_row = row;
                view->sel_anchor_right_half = right_half;
                view->sel_last_pos = p->pos;
                view->sel_last_col = col;
                view->sel_last_right_half = right_half;
                view->next_autoscroll_ms = ev->time_ms + TERM_AUTOSCROLL_MS;
                wui_tk_widget_capture_pointer(widget);

                if (view->click_count >= 3) {
                    view->sel_drag_started = true;
                    wsap_term_select_start(view->term, col, row, right_half,
                                           WSAP_VTCORE_SELECT_LINE);
                } else if (view->click_count == 2) {
                    view->sel_drag_started = true;
                    wsap_term_select_start(view->term, col, row, right_half,
                                           WSAP_VTCORE_SELECT_WORD);
                } else if (shift && view->term->has_selection) {
                    view->sel_drag_started = true;
                    wsap_term_select_extend(view->term, col, row, right_half);
                } else {
                    view->sel_drag_started = false;
                    wsap_term_clear_selection(view->term);
                }
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                return true;
            }
            return false;
        }
        if (p->kind == WUI_TK_POINTER_MOTION) {
            wui_tk_vec2i local_pos = { p->pos.x - widget->bounds.x, p->pos.y - widget->bounds.y };
            if (view->search_open) {
                int hb = 0;
                if (wui_tk_rect2i_contains(view->search_prev_rect, local_pos)) hb = 1;
                else if (wui_tk_rect2i_contains(view->search_next_rect, local_pos)) hb = 2;
                else if (wui_tk_rect2i_contains(view->search_close_rect, local_pos)) hb = 3;
                if (hb != view->search_hover_btn) {
                    view->search_hover_btn = hb;
                    wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                }
            }
            if (view->selecting) {
                view->sel_last_pos = p->pos;
                view->sel_last_col = col;
                view->sel_last_right_half = right_half;
                if (!view->sel_drag_started) {
                    if (col == view->sel_anchor_col && row == view->sel_anchor_row &&
                        right_half == view->sel_anchor_right_half) {
                        return true;
                    }
                    wsap_term_select_start(view->term, view->sel_anchor_col,
                                           view->sel_anchor_row,
                                           view->sel_anchor_right_half,
                                           WSAP_VTCORE_SELECT_CELL);
                    view->sel_drag_started = true;
                }
                int rows = view->term->rows > 0 ? view->term->rows : 1;
                int top_y = widget->bounds.y + pad_y;
                int bot_y = top_y + rows * ch;
                if (p->pos.y < top_y || p->pos.y >= bot_y) {
                    apply_drag_autoscroll(view, p->pos);
                    view->next_autoscroll_ms = ev->time_ms + TERM_AUTOSCROLL_MS;
                } else {
                    wsap_term_select_extend(view->term, col, row, right_half);
                    wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                }
                return true;
            }
            if (view->search_open && wui_tk_rect2i_contains(view->search_bar_rect, local_pos)) {
                if (view->hover_link_valid) {
                    view->hover_link_valid = false;
                    wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                }
                return true;
            }
            update_hover_link(view, col, row);
            if (app_mouse) {
                struct wsap_vtcore_mouse_event mev = {
                    .kind = WSAP_VTCORE_MOUSE_MOTION,
                    .button = map_mouse_btn(p->button),
                    .pos = { col, row },
                    .pixel = { rel_x, rel_y },
                    .mods = vt_mods,
                };
                (void)wsap_term_send_mouse(view->term, &mev);
                return true;
            }
            return false;
        }
        if (p->kind == WUI_TK_POINTER_RELEASE) {
            if (view->selecting && p->button == WUI_TK_POINTER_BUTTON_PRIMARY) {
                view->selecting = false;
                view->next_autoscroll_ms = 0u;
                wui_tk_widget_release_pointer(widget);
                return true;
            }
            if (app_mouse) {
                struct wsap_vtcore_mouse_event mev = {
                    .kind = WSAP_VTCORE_MOUSE_RELEASE,
                    .button = map_mouse_btn(p->button),
                    .pos = { col, row },
                    .pixel = { rel_x, rel_y },
                    .mods = vt_mods,
                };
                if (mev.button != WSAP_VTCORE_MOUSE_BUTTON_NONE) {
                    (void)wsap_term_send_mouse(view->term, &mev);
                    return true;
                }
            }
            return false;
        }
        return false;
    }
    case WUI_TK_EVENT_KEY: {
        const wui_tk_key_event *k = &ev->data.key;
        if (!k->pressed) {
            return false;
        }
        bool ctrl = (k->mods & WUI_TK_UI_MOD_CTRL) != 0u;
        bool shift = (k->mods & WUI_TK_UI_MOD_SHIFT) != 0u;
        uint32_t key_cp = key_event_cp(k);

        if (view->search_open) {
            if (k->key == WUI_TK_UI_KEY_ESCAPE) {
                wsap_terminal_view_set_search_open(view, false);
                return true;
            }
            if (k->key == WUI_TK_UI_KEY_ENTER || k->key == WUI_TK_UI_KEY_KP_ENTER) {
                if (view->search_match_count > 0u) {
                    if (view->search_from_vi) {
                        const struct wsap_term_match *m = &view->search_matches[view->search_current];
                        wsap_term_vi_goto_hist(view->term, m->hist_row, m->start_col);
                        view->search_open = false;
                        view->search_from_vi = false;
                        view->search_hover_btn = 0;
                    } else {
                        term_search_step(view, shift ? -1 : 1);
                    }
                } else if (view->search_from_vi) {
                    view->search_open = false;
                    view->search_from_vi = false;
                }
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                return true;
            }
            if (k->key == WUI_TK_UI_KEY_BACKSPACE) {
                search_query_backspace(view);
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                return true;
            }
            if (ctrl && (key_cp == 'f' || key_cp == 'F')) {
                return true;
            }
            if (!ctrl && !(k->mods & WUI_TK_UI_MOD_ALT) &&
                k->key == WUI_TK_UI_KEY_CHAR && k->text >= 0x20u && !k->text_deferred) {
                char u8[4];
                size_t n = encode_utf8(k->text, u8);
                search_query_append(view, u8, n);
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                return true;
            }
            return true;
        }
        if (ctrl && shift && (key_cp == 'f' || key_cp == 'F')) {
            wsap_terminal_view_set_search_open(view, true);
            return true;
        }
        if (ctrl && shift && (key_cp == 'c' || key_cp == 'C')) {
            if (view->term->has_selection || view->term->vi_mode) {
                (void)wsap_terminal_view_copy(view);
                if (view->term->vi_mode && view->term->vi_visual != 0) {
                    wsap_term_vi_set_visual(view->term, 0);
                    wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
                }
                return true;
            }
        }
        if (view->on_key && view->on_key(view->cb_ud, k)) {
            return true;
        }
        if (view->term->vi_mode) {
            if (k->key == WUI_TK_UI_KEY_ESCAPE) {
                view->term->vi_pending_g = false;
                if (view->term->vi_visual != 0) {
                    wsap_term_vi_set_visual(view->term, 0);
                } else {
                    wsap_term_toggle_vi_mode(view->term);
                }
            } else if (k->key == WUI_TK_UI_KEY_LEFT) {
                view->term->vi_pending_g = false;
                wsap_term_vi_move(view->term, -1, 0);
            } else if (k->key == WUI_TK_UI_KEY_RIGHT) {
                view->term->vi_pending_g = false;
                wsap_term_vi_move(view->term, 1, 0);
            } else if (k->key == WUI_TK_UI_KEY_DOWN) {
                view->term->vi_pending_g = false;
                wsap_term_vi_move(view->term, 0, 1);
            } else if (k->key == WUI_TK_UI_KEY_UP) {
                view->term->vi_pending_g = false;
                wsap_term_vi_move(view->term, 0, -1);
            } else if (ctrl || !k->text_deferred) {
                (void)handle_vi_char(view, key_cp, ctrl);
            }
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        }
        struct wsap_vtcore_key_event vkev = {
            .action = k->repeat ? WSAP_VTCORE_KEY_REPEAT : WSAP_VTCORE_KEY_PRESS,
            .key = map_ui_key_to_vtcore(k->key),
            .mods = k->mods & (WSAP_VTCORE_MOD_SHIFT | WSAP_VTCORE_MOD_ALT |
                               WSAP_VTCORE_MOD_CTRL | WSAP_VTCORE_MOD_SUPER),
            .codepoint = k->text,
            .text = k->text,
            .text_deferred = k->text_deferred != 0u,
        };
        bool printable = (k->key == WUI_TK_UI_KEY_CHAR && k->text >= 0x20u &&
                          !vkev.text_deferred);
        if (vkev.key != WSAP_VTCORE_KEY_NONE || printable ||
            (vkev.mods & (WSAP_VTCORE_MOD_CTRL | WSAP_VTCORE_MOD_ALT))) {
            wsap_term_send_key(view->term, &vkev);
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        }
        return false;
    }
    case WUI_TK_EVENT_TEXT:
        if (view->search_open && ev->data.text.data && ev->data.text.len > 0u) {
            search_query_append(view, ev->data.text.data, ev->data.text.len);
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        }
        if (view->term->vi_mode && ev->data.text.data && ev->data.text.len > 0u) {
            bool changed = false;
            for (size_t i = 0u; i < ev->data.text.len; i++) {
                unsigned char ch = (unsigned char)ev->data.text.data[i];
                if (ch >= 0x20u && ch < 0x7fu) {
                    changed |= handle_vi_char(view, ch, false);
                    if (view->search_open && i + 1u < ev->data.text.len) {
                        search_query_append(view, ev->data.text.data + i + 1u,
                                            ev->data.text.len - (i + 1u));
                        changed = true;
                        break;
                    }
                    if (!view->term->vi_mode) {
                        break;
                    }
                }
            }
            if (changed) {
                wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            }
            return true;
        }
        if (!view->term->vi_mode && ev->data.text.data && ev->data.text.len > 0u) {
            wsap_term_send_text(view->term, ev->data.text.data, ev->data.text.len);
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        }
        return false;
    case WUI_TK_EVENT_PASTE:
        if (view->search_open && ev->data.text.data && ev->data.text.len > 0u) {
            search_query_append(view, ev->data.text.data, ev->data.text.len);
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
            return true;
        }
        if (ev->data.text.data && ev->data.text.len > 0u) {
            wsap_terminal_view_paste(view, ev->data.text.data, ev->data.text.len);
            return true;
        }
        return false;
    default:
        return false;
    }
}

static uint64_t term_tick(wui_tk_widget *widget, uint64_t now_ms)
{
    wsap_terminal_view *view = WUI_TK_CONTAINER_OF(widget, wsap_terminal_view, widget);
    if (!view->term) {
        return 0u;
    }
    uint64_t next = 0u;
    if (view->search_anim_active) {
        if (view->search_anim_start_ms == 0u) {
            view->search_anim_start_ms = now_ms;
        }
        float dur = view->search_closing ? TERM_SEARCH_CLOSE_MS : TERM_SEARCH_OPEN_MS;
        float t = (float)(now_ms - view->search_anim_start_ms) / dur;
        if (t >= 1.0f) {
            view->search_anim = view->search_closing ? 0.0f : 1.0f;
            view->search_anim_active = false;
            view->search_closing = false;
        } else {
            float e = ease_out_expo(t);
            float next_a = view->search_closing ? (1.0f - e) : e;
            view->search_anim = (!view->search_closing && next_a < 0.2f) ? 0.2f : next_a;
            next = now_ms + 16u;
        }
        wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    }
    if (view->selecting) {
        int ch = view->cell_h > 0 ? view->cell_h : 16;
        int rows = view->term->rows > 0 ? view->term->rows : 1;
        int top_y = widget->bounds.y + 6;
        int bot_y = top_y + rows * ch;
        if (view->sel_last_pos.y < top_y || view->sel_last_pos.y >= bot_y) {
            if (view->next_autoscroll_ms == 0u || now_ms >= view->next_autoscroll_ms) {
                apply_drag_autoscroll(view, view->sel_last_pos);
                view->next_autoscroll_ms = now_ms + TERM_AUTOSCROLL_MS;
            }
            if (next == 0u || view->next_autoscroll_ms < next) {
                next = view->next_autoscroll_ms;
            }
        }
    }
    if (!view->term->exited) {
        if (view->next_blink_ms == 0u || now_ms >= view->next_blink_ms) {
            view->cursor_blink_on = !view->cursor_blink_on;
            view->next_blink_ms = now_ms + 530u;
            wui_tk_widget_invalidate_flags(widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
        }
        if (next == 0u || view->next_blink_ms < next) {
            next = view->next_blink_ms;
        }
    }
    return next;
}

static wui_tk_cursor term_cursor(const wui_tk_widget *widget, wui_tk_vec2i pos)
{
    const wsap_terminal_view *view = WUI_TK_CONTAINER_OF(
        (wui_tk_widget *)widget, wsap_terminal_view, widget);
    if (view->search_open) {
        wui_tk_vec2i lp = { pos.x - widget->bounds.x, pos.y - widget->bounds.y };
        if (wui_tk_rect2i_contains(view->search_prev_rect, lp) ||
            wui_tk_rect2i_contains(view->search_next_rect, lp) ||
            wui_tk_rect2i_contains(view->search_close_rect, lp)) {
            return WUI_TK_CURSOR_HAND;
        }
        if (wui_tk_rect2i_contains(view->search_bar_rect, lp)) {
            return WUI_TK_CURSOR_TEXT_INPUT;
        }
    }
    if (view->hover_link_valid) {
        return WUI_TK_CURSOR_HAND;
    }
    return WUI_TK_CURSOR_TEXT_INPUT;
}

static const wui_tk_widget_ops WSAP_TERMINAL_VIEW_OPS = {
    .name = "wsap_terminal_view",
    .layout = term_layout,
    .event = term_event,
    .tick = term_tick,
    .paint = term_paint,
    .cursor = term_cursor,
    .clip_children = true,
};

void wsap_terminal_view_init(wsap_terminal_view *view,
                             struct wsap_term *term,
                             const wsap_theme *theme,
                             wui_tk_font_session *fonts,
                             int font_size_px)
{
    if (!view) {
        return;
    }
    memset(view, 0, sizeof(*view));
    view->term = term;
    view->theme = theme ? theme : wsap_theme_at(0);
    view->fonts = fonts;
    view->font_size_px = font_size_px > 0 ? font_size_px : 13;
    view->cursor_blink_on = true;
    view->is_active_pane = true;
    update_cell_metrics(view);
    wui_tk_widget_init(&view->widget, &WSAP_TERMINAL_VIEW_OPS, view);
    wui_tk_widget_set_focusable(&view->widget, true);
    wui_tk_widget_set_class(&view->widget, "wsap-terminal");
    if (view->term && view->theme) {
        struct wsap_vtcore_theme vt_theme;
        wsap_theme_fill_vtcore(view->theme, &vt_theme);
        wsap_term_set_theme(view->term, &vt_theme);
    }
}

void wsap_terminal_view_destroy(wsap_terminal_view *view)
{
    if (!view) {
        return;
    }
    free(view->search_matches);
    view->search_matches = NULL;
    view->search_match_count = 0u;
    view->search_match_cap = 0u;
    wui_tk_widget_destroy(&view->widget);
}

void wsap_terminal_view_set_theme(wsap_terminal_view *view,
                                  const wsap_theme *theme)
{
    if (!view) {
        return;
    }
    view->theme = theme ? theme : wsap_theme_at(0);
    if (view->term && view->theme) {
        struct wsap_vtcore_theme vt_theme;
        wsap_theme_fill_vtcore(view->theme, &vt_theme);
        wsap_term_set_theme(view->term, &vt_theme);
    }
    wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

void wsap_terminal_view_set_font_size(wsap_terminal_view *view,
                                      int font_size_px)
{
    if (!view) {
        return;
    }
    view->font_size_px = (font_size_px >= 8 && font_size_px <= 48) ? font_size_px : 13;
    update_cell_metrics(view);
    wsap_terminal_view_sync_size(view);
    wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

void wsap_terminal_view_sync_size(wsap_terminal_view *view)
{
    if (!view || !view->term) {
        return;
    }
    int cw = view->cell_w > 0 ? view->cell_w : 8;
    int ch = view->cell_h > 0 ? view->cell_h : 16;
    int cols = (view->widget.bounds.width - 16) / cw;
    int rows = (view->widget.bounds.height - 12) / ch;
    if (cols < 10) cols = 10;
    if (rows < 4) rows = 4;
    if (cols != view->term->cols || rows != view->term->rows) {
        wsap_term_resize(view->term, cols, rows, cw, ch);
    }
}

void wsap_terminal_view_paste(wsap_terminal_view *view,
                              const char *utf8, size_t len)
{
    if (!view || !view->term || !utf8 || len == 0u) {
        return;
    }
    wsap_term_send_paste(view->term, utf8, len);
    wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

bool wsap_terminal_view_copy(wsap_terminal_view *view)
{
    if (!view || !view->term) {
        return false;
    }
    char *text = wsap_term_copy_selection(view->term);
    if (!text) {
        return false;
    }
    bool ok = view->widget.impl.surface
        ? wui_tk_surface_copy_text(view->widget.impl.surface, text)
        : false;
    free(text);
    return ok;
}

void wsap_terminal_view_set_open_file_cb(struct wsap_terminal_view *tv,
                                         wsap_term_open_file_cb cb, void *ud)
{
    if (!tv) {
        return;
    }
    tv->on_open_file = cb;
    tv->on_open_file_ud = ud;
}

void wsap_terminal_view_set_search_open(struct wsap_terminal_view *tv,
                                        bool open)
{
    if (!tv) {
        return;
    }
    tv->search_hover_btn = 0;
    if (!open) {
        bool was_open = tv->search_open;
        tv->search_open = false;
        tv->search_from_vi = false;
        tv->search_match_count = 0u;
        tv->search_current = 0u;
        tv->search_truncated = false;
        if (was_open && !tv->search_closing) {
            tv->search_closing = true;
            tv->search_anim_active = true;
            tv->search_anim_start_ms = 0u;
            tv->search_anim = 1.0f;
        } else if (!tv->search_closing) {
            tv->search_anim_active = false;
            tv->search_anim = 0.0f;
        }
    } else {
        tv->search_open = true;
        tv->search_closing = false;
        tv->search_anim_active = true;
        tv->search_anim_start_ms = 0u;
        if (tv->search_anim < 0.2f) {
            tv->search_anim = 0.2f;
        }
        if (tv->search_query_len > 0u) {
            term_search_refresh(tv, true);
        }
    }
    wui_tk_widget_invalidate_flags(&tv->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

void wsap_terminal_view_send_text(struct wsap_terminal_view *tv,
                                  const char *utf8, size_t len)
{
    if (!tv || !tv->term || !utf8 || len == 0u) {
        return;
    }
    if (wsap_term_scroll_offset(tv->term) > 0) {
        wsap_term_scroll_to_bottom(tv->term);
    }
    (void)wsap_term_send_paste(tv->term, utf8, len);
    wui_tk_widget_invalidate_flags(&tv->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

void wsap_terminal_view_set_active(struct wsap_terminal_view *tv, bool active)
{
    if (!tv) {
        return;
    }
    if (tv->has_split_state && tv->is_active_pane == active) {
        return;
    }
    tv->has_split_state = true;
    tv->is_active_pane = active;
    wui_tk_widget_invalidate_flags(&tv->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}
