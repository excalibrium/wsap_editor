#include "editor/vim.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "editor/edit.h"
#include "editor/text.h"

#define VIM_MAX_COUNT 9999u
#define VIM_SHIFT_WIDTH 4u

static const struct editor_language VIM_BRACKET_LANG = {
    .name = "vim",
    .quotes = "\"'",
    .indent = "    ",
};

static bool is_utf8_cont(unsigned char b)
{
    return (b & 0xC0u) == 0x80u;
}

static size_t utf8_encode(uint32_t cp, char out[4])
{
    if (cp <= 0x7Fu) {
        out[0] = (char)cp;
        return 1u;
    }
    if (cp <= 0x7FFu) {
        out[0] = (char)(0xC0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 0x3Fu));
        return 2u;
    }
    if (cp <= 0xFFFFu) {
        out[0] = (char)(0xE0u | (cp >> 12));
        out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[2] = (char)(0x80u | (cp & 0x3Fu));
        return 3u;
    }
    if (cp <= 0x10FFFFu) {
        out[0] = (char)(0xF0u | (cp >> 18));
        out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        out[3] = (char)(0x80u | (cp & 0x3Fu));
        return 4u;
    }
    return 0u;
}

static bool is_word_byte(unsigned char c)
{
    return isalnum(c) || c == '_' || c >= 0x80u;
}

static bool is_space_byte(unsigned char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static int char_class(unsigned char c)
{
    if (is_space_byte(c)) {
        return 0;
    }
    if (is_word_byte(c)) {
        return 1;
    }
    return 2;
}

static char *copy_slice(const struct editor_text *text, uint64_t start, uint64_t end,
                        size_t *out_len)
{
    if (end < start) {
        end = start;
    }
    uint64_t len = end - start;
    char *buf = malloc((size_t)len + 1u);
    if (!buf) {
        if (out_len) {
            *out_len = 0u;
        }
        return NULL;
    }
    uint64_t got = len > 0u ? editor_text_copy(text, start, len, buf) : 0u;
    buf[got] = '\0';
    if (out_len) {
        *out_len = (size_t)got;
    }
    return buf;
}

static unsigned char byte_at(const struct editor_text *text, uint64_t off)
{
    char ch = 0;
    if (editor_text_copy(text, off, 1u, &ch) != 1u) {
        return 0u;
    }
    return (unsigned char)ch;
}

static uint64_t utf8_next(const struct editor_text *text, uint64_t off, uint64_t total)
{
    if (off >= total) {
        return total;
    }
    off++;
    while (off < total && is_utf8_cont(byte_at(text, off))) {
        off++;
    }
    return off;
}

static uint64_t utf8_prev(const struct editor_text *text, uint64_t off)
{
    if (off == 0u) {
        return 0u;
    }
    off--;
    while (off > 0u && is_utf8_cont(byte_at(text, off))) {
        off--;
    }
    return off;
}

static void reset_pending(struct wsap_vim_state *v)
{
    v->pending_count = 0u;
    v->pending_op = 0;
    v->pending_argument = 0;
}

static uint32_t take_count(struct wsap_vim_state *v)
{
    uint32_t c = v->pending_count > 0u ? v->pending_count : 1u;
    v->pending_count = 0u;
    return c;
}

static uint64_t clamp_line_normal(const struct editor_text *text, uint32_t line_idx,
                                  uint64_t off)
{
    struct editor_line ln;
    if (!editor_text_line(text, line_idx, &ln)) {
        return editor_text_length(text);
    }
    if (ln.length == 0u || off <= ln.start) {
        return ln.start;
    }
    if (off >= ln.start + ln.length) {
        return utf8_prev(text, ln.start + ln.length);
    }
    return off;
}

uint64_t wsap_vim_normal_offset(const struct editor_text *text, uint64_t off)
{
    uint64_t total = editor_text_length(text);
    /* Only line endings and EOF need a line lookup. */
    if (off < total) {
        unsigned char ch = byte_at(text, off);
        if (is_utf8_cont(ch)) return utf8_prev(text, off);
        if (ch != '\r' && ch != '\n') return off;
    }
    if (off > total) off = total;
    uint32_t line_idx;
    return editor_text_locate(text, off, &line_idx, NULL)
        ? clamp_line_normal(text, line_idx, off) : off;
}

uint64_t wsap_vim_caret_offset(const struct wsap_vim_state *v, const struct editor_text *text,
                               const struct wsap_cursor *cursor)
{
    if (wsap_vim_is_visual(v)) return v->visual_head;
    if (!cursor) return 0u;
    if (!v || !v->enabled || v->mode == WSAP_VIM_INSERT || cursor->head <= cursor->anchor)
        return cursor->head;
    /* Only the high end is exclusive. Normalize the final selected byte
     * to its UTF-8 character and keep a selected line break on that line. */
    uint64_t last = wsap_vim_normal_offset(text, cursor->head - 1u);
    return last < cursor->anchor ? cursor->anchor : last;
}

static uint64_t clamp_off_for_mode(const struct wsap_vim_state *v,
                                   const struct editor_text *text, uint64_t off)
{
    if (v->mode == WSAP_VIM_NORMAL) return wsap_vim_normal_offset(text, off);
    uint64_t total = editor_text_length(text);
    return off < total ? off : total;
}

static void set_caret(struct wsap_cursor *sel, uint64_t off, bool keep_col)
{
    sel->anchor = off;
    sel->head = off;
    if (!keep_col) {
        sel->has_preferred_col = false;
    }
}

static void set_visual_head(struct wsap_vim_state *v, const struct editor_text *text,
                            struct wsap_cursor *sel, uint64_t head, bool keep_col)
{
    uint64_t total = editor_text_length(text);
    uint64_t anchor = v->visual_anchor < total ? v->visual_anchor : total;
    v->visual_head = head = wsap_vim_normal_offset(text, head);
    if (v->mode == WSAP_VIM_VISUAL_LINE) {
        uint32_t al = 0u, hl = 0u;
        (void)editor_text_locate(text, anchor, &al, NULL);
        (void)editor_text_locate(text, head, &hl, NULL);
        struct editor_line la, lh;
        if (editor_text_line(text, al, &la) && editor_text_line(text, hl, &lh)) {
            if (al <= hl) {
                sel->anchor = la.start;
                sel->head = lh.end;
            } else {
                sel->anchor = la.end;
                sel->head = lh.start;
            }
        }
    } else {
        /* Vim includes both endpoint characters. The editor stores byte
         * ranges with an exclusive upper bound, also for backward motion. */
        uint64_t last = head >= anchor ? head : anchor;
        uint64_t end = utf8_next(text, last, total);
        if (end < total && byte_at(text, last) == '\r' && byte_at(text, end) == '\n') end++;
        sel->anchor = head >= anchor ? anchor : end;
        sel->head = head >= anchor ? end : head;
    }
    if (!keep_col) {
        sel->has_preferred_col = false;
    }
}

static void store_yank(struct wsap_vim_state *v, const struct editor_text *text,
                       uint64_t start, uint64_t end, bool linewise, bool publish)
{
    if (end <= start || end - start >= SIZE_MAX) return;
    size_t len = 0u;
    char *copy = copy_slice(text, start, end, &len);
    if (!copy) return;
    free(v->yank_buf);
    v->yank_buf = copy;
    v->yank_len = len;
    v->yank_linewise = linewise;
    if (!publish) return;
    v->yanked = (struct editor_edit_range){ start, len };
    if (v->on_yank) v->on_yank(v->yank_ud, copy);
}

static uint64_t first_non_blank(const struct editor_text *text, uint32_t line_idx)
{
    struct editor_line ln;
    if (!editor_text_line(text, line_idx, &ln)) {
        return 0u;
    }
    size_t len = 0u;
    char *s = copy_slice(text, ln.start, ln.start + ln.length, &len);
    if (!s) {
        return ln.start;
    }
    size_t i = 0u;
    while (i < len && (s[i] == ' ' || s[i] == '\t')) {
        i++;
    }
    free(s);
    if (i >= len && len > 0u) {
        return utf8_prev(text, ln.start + len);
    }
    return ln.start + i;
}

static uint64_t move_vertical(const struct editor_text *text, struct wsap_cursor *sel,
                              uint64_t caret, int delta, bool normal_clamp)
{
    uint32_t line_idx = 0u;
    uint64_t col = 0u;
    if (!editor_text_locate(text, caret, &line_idx, &col)) {
        return caret;
    }
    if (!sel->has_preferred_col) {
        sel->preferred_col = col;
        sel->has_preferred_col = true;
    }
    uint32_t lcount = editor_text_line_count(text);
    if (lcount == 0u) {
        return 0u;
    }
    int64_t target = (int64_t)line_idx + (int64_t)delta;
    if (target < 0) {
        target = 0;
    }
    if (target >= (int64_t)lcount) {
        target = (int64_t)lcount - 1;
    }
    struct editor_line ln;
    if (!editor_text_line(text, (uint32_t)target, &ln)) {
        return caret;
    }
    uint64_t next_col = sel->preferred_col < ln.length ? sel->preferred_col : ln.length;
    uint64_t off = ln.start + next_col;
    while (off > ln.start && is_utf8_cont(byte_at(text, off))) {
        off--;
    }
    return normal_clamp ? clamp_line_normal(text, (uint32_t)target, off) : off;
}

static uint64_t motion_word_fwd(const struct editor_text *text, uint64_t off, bool for_change)
{
    uint64_t total = editor_text_length(text);
    if (off >= total) {
        return total;
    }
    int cls = char_class(byte_at(text, off));
    if (cls != 0) {
        while (off < total && char_class(byte_at(text, off)) == cls) {
            off = utf8_next(text, off, total);
        }
        if (for_change) {
            return off;
        }
    }
    while (off < total && char_class(byte_at(text, off)) == 0) {
        off = utf8_next(text, off, total);
    }
    return off;
}

static uint64_t motion_word_end(const struct editor_text *text, uint64_t off, bool inclusive_end)
{
    uint64_t total = editor_text_length(text);
    if (off >= total) {
        return total;
    }
    uint64_t p = utf8_next(text, off, total);
    while (p < total && char_class(byte_at(text, p)) == 0) {
        p = utf8_next(text, p, total);
    }
    if (p >= total) {
        return inclusive_end ? total : utf8_prev(text, total);
    }
    int cls = char_class(byte_at(text, p));
    uint64_t last = p;
    while (p < total && char_class(byte_at(text, p)) == cls) {
        last = p;
        p = utf8_next(text, p, total);
    }
    return inclusive_end ? p : last;
}

static uint64_t motion_word_back(const struct editor_text *text, uint64_t off)
{
    if (off == 0u) {
        return 0u;
    }
    uint64_t p = utf8_prev(text, off);
    while (p > 0u && char_class(byte_at(text, p)) == 0) {
        p = utf8_prev(text, p);
    }
    int cls = char_class(byte_at(text, p));
    while (p > 0u) {
        uint64_t prev = utf8_prev(text, p);
        if (char_class(byte_at(text, prev)) != cls) {
            break;
        }
        p = prev;
    }
    return p;
}

static bool motion_find_char(const struct editor_text *text, uint64_t off,
                             char target, bool fwd, bool till, uint32_t count,
                             uint64_t *out_off)
{
    uint32_t line_idx = 0u;
    if (!editor_text_locate(text, off, &line_idx, NULL)) {
        return false;
    }
    struct editor_line ln;
    if (!editor_text_line(text, line_idx, &ln)) {
        return false;
    }
    size_t len = 0u;
    char *s = copy_slice(text, ln.start, ln.start + ln.length, &len);
    if (!s || len == 0u) {
        free(s);
        return false;
    }
    size_t cur = off > ln.start ? (size_t)(off - ln.start) : 0u;
    if (cur >= len) {
        cur = len - 1u;
    }
    bool found = false;
    for (uint32_t rep = 0u; rep < count; rep++) {
        found = false;
        if (fwd) {
            for (size_t i = cur + 1u; i < len; i++) {
                if (s[i] == target) {
                    cur = i;
                    found = true;
                    break;
                }
            }
        } else {
            for (size_t i = cur; i > 0u; i--) {
                if (s[i - 1u] == target) {
                    cur = i - 1u;
                    found = true;
                    break;
                }
            }
        }
        if (!found) {
            break;
        }
    }
    free(s);
    if (!found) {
        return false;
    }
    uint64_t pos = ln.start + cur;
    if (till) {
        if (fwd && pos > ln.start) {
            pos = utf8_prev(text, pos);
        } else if (!fwd && pos + 1u < ln.start + len) {
            pos = utf8_next(text, pos, ln.start + len);
        }
    }
    *out_off = pos;
    return true;
}

static bool motion_bracket_match(const struct editor_text *text, uint64_t off,
                                 uint64_t *out_off)
{
    uint64_t total = editor_text_length(text);
    if (total == 0u) {
        return false;
    }
    /* Match editor_bracket_match within a 128 KiB window centered on off. */
    uint64_t win_start = off > 65536u ? off - 65536u : 0u;
    uint64_t win_end = total - off > 65536u ? off + 65536u : total;
    size_t win_len = 0u;
    char *win = copy_slice(text, win_start, win_end, &win_len);
    if (!win) {
        return false;
    }
    size_t local = (size_t)(off - win_start);
    if (local < win_len && editor_bracket_kind(win[local]) == EDITOR_BRACKET_NONE) {
        uint32_t line_idx = 0u;
        struct editor_line ln;
        if (editor_text_locate(text, off, &line_idx, NULL) &&
            editor_text_line(text, line_idx, &ln)) {
            uint64_t line_end = ln.start + ln.length;
            size_t scan_end = line_end < win_end ? (size_t)(line_end - win_start) : win_len;
            for (size_t i = local; i < scan_end; i++) {
                if (editor_bracket_kind(win[i]) != EDITOR_BRACKET_NONE &&
                    win[i] != '<' && win[i] != '>') {
                    local = i;
                    break;
                }
            }
        }
    }
    size_t match = 0u;
    bool ok = local < win_len &&
              win[local] != '<' && win[local] != '>' &&
              editor_bracket_match(win, win_len, &VIM_BRACKET_LANG, local, &match);
    free(win);
    if (!ok) {
        return false;
    }
    *out_off = win_start + match;
    return true;
}

static bool line_is_blank(const struct editor_text *text, uint32_t idx)
{
    struct editor_line ln;
    if (!editor_text_line(text, idx, &ln)) {
        return true;
    }
    size_t len = 0u;
    char *s = copy_slice(text, ln.start, ln.start + ln.length, &len);
    if (!s) {
        return false;
    }
    bool blank = true;
    for (size_t i = 0u; i < len; i++) {
        if (s[i] != ' ' && s[i] != '\t') {
            blank = false;
            break;
        }
    }
    free(s);
    return blank;
}

static uint64_t motion_paragraph(const struct editor_text *text, uint64_t off, bool fwd)
{
    uint32_t lcount = editor_text_line_count(text);
    uint32_t line_idx = 0u;
    if (lcount == 0u || !editor_text_locate(text, off, &line_idx, NULL)) {
        return off;
    }
    int64_t i = (int64_t)line_idx;
    if (fwd) {
        while (i + 1 < (int64_t)lcount && line_is_blank(text, (uint32_t)i)) {
            i++;
        }
        while (i + 1 < (int64_t)lcount && !line_is_blank(text, (uint32_t)i)) {
            i++;
        }
        if (i == (int64_t)line_idx && i + 1 < (int64_t)lcount) {
            i++;
        }
    } else {
        while (i > 0 && line_is_blank(text, (uint32_t)i)) {
            i--;
        }
        while (i > 0 && !line_is_blank(text, (uint32_t)i)) {
            i--;
        }
    }
    struct editor_line ln;
    return editor_text_line(text, (uint32_t)i, &ln) ? ln.start : off;
}

static bool find_text_object(const struct editor_text *text, uint64_t off,
                             char kind, bool around, uint64_t *out_start, uint64_t *out_end)
{
    uint64_t total = editor_text_length(text);
    if (total == 0u) {
        return false;
    }
    if (kind == 'w') {
        if (off >= total) {
            return false;
        }
        uint64_t s = off;
        uint64_t e = utf8_next(text, off, total);
        int cls = char_class(byte_at(text, s));
        while (s > 0u) {
            uint64_t prev = utf8_prev(text, s);
            if (char_class(byte_at(text, prev)) != cls) {
                break;
            }
            s = prev;
        }
        while (e < total && char_class(byte_at(text, e)) == cls) {
            e = utf8_next(text, e, total);
        }
        if (around) {
            uint64_t e2 = e;
            while (e2 < total && char_class(byte_at(text, e2)) == 0) {
                e2 = utf8_next(text, e2, total);
            }
            if (e2 > e) {
                e = e2;
            } else {
                while (s > 0u) {
                    uint64_t prev = utf8_prev(text, s);
                    if (char_class(byte_at(text, prev)) != 0) {
                        break;
                    }
                    s = prev;
                }
            }
        }
        *out_start = s;
        *out_end = e;
        return e >= s;
    }
    if (kind == '"' || kind == '\'' || kind == '`') {
        uint32_t line_idx = 0u;
        struct editor_line ln;
        if (!editor_text_locate(text, off, &line_idx, NULL) ||
            !editor_text_line(text, line_idx, &ln)) {
            return false;
        }
        size_t len = 0u;
        char *buf = copy_slice(text, ln.start, ln.start + ln.length, &len);
        if (!buf) {
            return false;
        }
        size_t cur = off > ln.start ? (size_t)(off - ln.start) : 0u;
        size_t q_open = SIZE_MAX, q_close = SIZE_MAX;
        size_t i = 0u;
        while (i < len) {
            if (buf[i] == kind) {
                size_t open = i++;
                while (i < len) {
                    if (buf[i] == '\\' && i + 1u < len) {
                        i += 2u;
                        continue;
                    }
                    if (buf[i] == kind) {
                        break;
                    }
                    i++;
                }
                if (i < len) {
                    size_t close = i++;
                    if (cur >= open && cur <= close) {
                        q_open = open;
                        q_close = close;
                        break;
                    }
                    if (open > cur) {
                        q_open = open;
                        q_close = close;
                        break;
                    }
                }
            } else {
                i++;
            }
        }
        free(buf);
        if (q_open == SIZE_MAX || q_close == SIZE_MAX) {
            return false;
        }
        *out_start = ln.start + (around ? q_open : q_open + 1u);
        *out_end = ln.start + (around ? q_close + 1u : q_close);
        return true;
    }

    char open_ch, close_ch;
    if (kind == 'b') kind = '(';
    if (kind == 'B') kind = '{';
    if (!editor_delimiter_pair(kind, &open_ch, &close_ch)) return false;

    uint64_t win_start = off > 65536u ? off - 65536u : 0u;
    uint64_t win_end = total - off > 65536u ? off + 65536u : total;
    size_t win_len = 0u;
    char *win = copy_slice(text, win_start, win_end, &win_len);
    if (!win || win_len == 0u) {
        free(win);
        return false;
    }
    size_t cur = (size_t)(off - win_start);
    if (cur >= win_len) {
        cur = win_len - 1u;
    }
    int depth = 0;
    size_t found_open = SIZE_MAX;
    for (size_t i = cur + 1u; i > 0u; i--) {
        char c = win[i - 1u];
        if (i - 1u < cur && c == close_ch) {
            depth++;
        } else if (c == open_ch) {
            if (depth == 0) {
                found_open = i - 1u;
                break;
            }
            depth--;
        }
    }
    if (found_open == SIZE_MAX) {
        free(win);
        return false;
    }
    depth = 0;
    size_t found_close = SIZE_MAX;
    for (size_t i = found_open + 1u; i < win_len; i++) {
        char c = win[i];
        if (c == open_ch) {
            depth++;
        } else if (c == close_ch) {
            if (depth == 0) {
                found_close = i;
                break;
            }
            depth--;
        }
    }
    free(win);
    if (found_close == SIZE_MAX) {
        return false;
    }
    *out_start = win_start + (around ? found_open : found_open + 1u);
    *out_end = win_start + (around ? found_close + 1u : found_close);
    return true;
}

/* Prefer an enclosing pair to a quote pair later on the line. */
static bool find_any_pair(const struct editor_text *text, uint64_t off, char kind,
                          bool around, uint64_t *start, uint64_t *end)
{
    const char *pairs = kind == 'b' ? "([{<" : "\"'`";
    uint64_t first = 0u, last = 0u;
    for (; *pairs; pairs++) {
        uint64_t s, e;
        if (!find_text_object(text, off, *pairs, true, &s, &e)) continue;
        if (!last || (s <= off && (first > off || s > first)) ||
            (s > off && first > s)) {
            first = s;
            last = e;
        }
    }
    if (!last) return false;
    *start = first + (around ? 0u : 1u);
    *end = last - (around ? 0u : 1u);
    return true;
}

static void change_surround(struct editor_document *doc, uint64_t off, char kind, uint32_t cp)
{
    char open, close;
    uint64_t start, end;
    if (cp > 0x7f || !editor_delimiter_pair((char)cp, &open, &close) ||
        !find_any_pair(editor_document_text(doc), off, kind, true, &start, &end))
        return;
    size_t length = 0u;
    char *span = copy_slice(editor_document_text(doc), start, end, &length);
    if (!span || length < 2u) {
        free(span);
        return;
    }
    span[0] = open;
    span[length - 1u] = close;
    editor_document_break_undo(doc);
    editor_document_replace(doc, start, length, span, length);
    editor_document_break_undo(doc);
    free(span);
}

static bool line_range_offsets(const struct editor_text *text, uint32_t start_line,
                               uint32_t end_line, uint64_t *out_start, uint64_t *out_end)
{
    uint32_t lcount = editor_text_line_count(text);
    if (lcount == 0u || start_line >= lcount) {
        return false;
    }
    if (end_line >= lcount) {
        end_line = lcount - 1u;
    }
    struct editor_line la, lb;
    if (!editor_text_line(text, start_line, &la) || !editor_text_line(text, end_line, &lb)) {
        return false;
    }
    *out_start = la.start;
    *out_end = lb.end;
    return true;
}

static void indent_lines(struct editor_document *doc, struct wsap_cursor *sel,
                         uint32_t l0, uint32_t l1, bool shift_right)
{
    const struct editor_text *text = editor_document_text(doc);
    uint32_t lcount = editor_text_line_count(text);
    if (lcount == 0u || l0 >= lcount) {
        return;
    }
    if (l1 >= lcount) {
        l1 = lcount - 1u;
    }
    editor_document_break_undo(doc);
    static const char SPACES[] = "    ";
    for (uint32_t idx = l1;; idx--) {
        struct editor_line ln;
        if (!editor_text_line(editor_document_text(doc), idx, &ln)) {
            if (idx == l0) {
                break;
            }
            continue;
        }
        if (shift_right) {
            if (ln.length > 0u) {
                (void)editor_document_insert(doc, ln.start, SPACES, VIM_SHIFT_WIDTH);
            }
        } else {
            size_t len = 0u;
            char *s = copy_slice(editor_document_text(doc), ln.start, ln.start + ln.length, &len);
            if (s) {
                size_t rm = 0u;
                if (len > 0u && s[0] == '\t') {
                    rm = 1u;
                } else {
                    while (rm < len && rm < VIM_SHIFT_WIDTH && s[rm] == ' ') {
                        rm++;
                    }
                }
                free(s);
                if (rm > 0u) {
                    (void)editor_document_delete(doc, ln.start, rm);
                }
            }
        }
        if (idx == l0) {
            break;
        }
    }
    set_caret(sel, first_non_blank(editor_document_text(doc), l0), false);
}

static void apply_operator_range(struct wsap_vim_state *v, struct editor_document *doc,
                                 struct wsap_cursor *sel, char op,
                                 uint64_t start, uint64_t end, bool linewise)
{
    const struct editor_text *text = editor_document_text(doc);
    uint64_t total = editor_text_length(text);
    if (end < start) {
        uint64_t tmp = start;
        start = end;
        end = tmp;
    }
    if (start > total) {
        start = total;
    }
    if (end > total) {
        end = total;
    }
    if (op == '>' || op == '<') {
        uint32_t l0 = 0u, l1 = 0u;
        (void)editor_text_locate(text, start, &l0, NULL);
        uint64_t end_probe = (linewise && end > start) ? end - 1u : end;
        (void)editor_text_locate(text, end_probe, &l1, NULL);
        indent_lines(doc, sel, l0, l1, op == '>');
        v->mode = WSAP_VIM_NORMAL;
        reset_pending(v);
        return;
    }
    if (op == 'y') {
        store_yank(v, text, start, end, linewise, true);
        uint64_t dest = clamp_off_for_mode(v, text, start);
        v->mode = WSAP_VIM_NORMAL;
        set_caret(sel, clamp_off_for_mode(v, text, dest), false);
        reset_pending(v);
        return;
    }
    if (op == 'd' || op == 'c') {
        store_yank(v, text, start, end, linewise, false);
        editor_document_break_undo(doc);
        if (op == 'c' && linewise && end > start) {
            /* Keep the trailing line break when changing whole lines. */
            uint64_t last_byte = byte_at(text, end - 1u);
            if (last_byte == '\n') {
                end--;
                if (end > start && byte_at(text, end - 1u) == '\r') {
                    end--;
                }
            }
        }
        if (end > start) {
            (void)editor_document_delete(doc, start, end - start);
        }
        if (op == 'c') {
            v->mode = WSAP_VIM_INSERT;
            set_caret(sel, start, false);
        } else {
            v->mode = WSAP_VIM_NORMAL;
            uint64_t next = clamp_off_for_mode(v, editor_document_text(doc), start);
            set_caret(sel, next, false);
        }
        reset_pending(v);
    }
}

/* Scan candidate starts in bounded blocks so a nearby n/N match doesn't
 * require flattening a large document. Include both word boundaries. */
static bool search_range(const struct editor_text *text, const struct wsap_vim_state *v,
                         char *bytes, size_t len, uint64_t lo, uint64_t hi, bool fwd,
                         uint32_t *remaining, uint64_t *hit)
{
    size_t block = len > 8192u ? len : 8192u;
    while (lo < hi) {
        size_t n = hi - lo > block ? block : (size_t)(hi - lo);
        uint64_t base = fwd ? lo : hi - n;
        size_t prefix = (base > 0u);
        size_t got = (size_t)editor_text_copy(text, base - prefix, prefix + n + len, bytes);
        if (got < prefix + n + len - 1u) return false;
        for (size_t i = 0u; i < n; i++) {
            size_t at = prefix + (fwd ? i : n - 1u - i);
            if (bytes[at] != v->last_search[0]) continue;
            if (v->last_search_whole_word &&
                ((at && is_word_byte((unsigned char)bytes[at - 1u])) ||
                 (at + len < got && is_word_byte((unsigned char)bytes[at + len])))) continue;
            if (memcmp(bytes + at, v->last_search, len) != 0) continue;
            if (--*remaining == 0u) {
                *hit = base + at - prefix;
                return true;
            }
        }
        if (fwd) lo += n;
        else hi -= n;
    }
    return false;
}

static bool search_buffer_simple(const struct editor_text *text, const struct wsap_vim_state *v,
                                 uint64_t from, bool fwd, uint32_t count, uint64_t *hit)
{
    size_t len = v->last_search ? strlen(v->last_search) : 0u;
    uint64_t total = editor_text_length(text);
    if (!len || len > total) return false;
    uint64_t end = total - len + 1u;
    uint64_t split = from < end ? from + (fwd ? 1u : 0u) : end;
    char local[8192u + 128u];
    if (len > (SIZE_MAX - 1u) / 2u) return false;
    char *bytes = len < 128u ? local : malloc((len > 8192u ? len : 8192u) + len + 1u);
    if (!bytes) return false;
    uint32_t remaining = count;
    bool found = false;
    /* A large count needs at most one additional pass after wrapping. */
    for (int pass = 0; pass < 2; pass++) {
        found = search_range(text, v, bytes, len, fwd ? split : 0, fwd ? end : split,
                             fwd, &remaining, hit) ||
                search_range(text, v, bytes, len, fwd ? 0 : split, fwd ? split : end,
                             fwd, &remaining, hit);
        uint32_t matches = count - remaining;
        if (found || !matches) break;
        remaining = (remaining - 1u) % matches + 1u;
    }
    if (bytes != local) free(bytes);
    return found;
}

static void search_word(struct wsap_vim_state *v, const struct editor_text *text,
                        struct wsap_cursor *sel, bool fwd, bool whole_word,
                        struct wsap_vim_result *res)
{
    uint32_t count = take_count(v);
    reset_pending(v);
    uint32_t line;
    struct editor_line ln;
    if (!editor_text_locate(text, sel->head, &line, NULL) ||
        !editor_text_line(text, line, &ln)) return;
    uint64_t at = sel->head, limit = ln.start + ln.length;
    while (at < limit && is_space_byte(byte_at(text, at))) at++;
    if (at >= limit) return;
    uint64_t first = at;
    while (at < limit && !is_word_byte(byte_at(text, at))) at++;
    if (at == limit) {
        at = first;
        whole_word = false;
    }
    uint64_t start, end;
    if (!find_text_object(text, at, 'w', false, &start, &end) || end <= start) return;
    char *word = copy_slice(text, start, end, NULL);
    if (!word) return;
    free(v->last_search);
    v->last_search = word;
    v->last_search_whole_word = whole_word;
    v->last_search_fwd = fwd;
    res->action = WSAP_VIM_ACT_WORD_SEARCH;
    res->arg = fwd ? 1u : (uint32_t)-1;
    res->text = v->last_search;
    uint64_t hit;
    if (search_buffer_simple(text, v, start, fwd, count, &hit)) set_caret(sel, hit, false);
}

/* A put is one edit, even when a linewise register needs line breaks
 * around it. Keep the file's final newline convention at EOF. */
static void put_register(struct wsap_vim_state *v, struct editor_document *doc,
                         struct wsap_cursor *sel, uint32_t key)
{
    reset_pending(v);
    if (!v->yank_len) return;
    const struct editor_text *text = editor_document_text(doc);
    bool visual = wsap_vim_is_visual(v);
    bool linewise = v->mode == WSAP_VIM_VISUAL_LINE;
    bool whole_lines = linewise || v->yank_linewise;
    uint64_t start = visual ? wsap_cursor_start(*sel) : sel->head;
    uint64_t end = visual ? wsap_cursor_end(*sel) : start;
    uint32_t line;
    struct editor_line ln;
    if (!editor_text_locate(text, start, &line, NULL) || !editor_text_line(text, line, &ln))
        return;

    bool before_break = false, after_break = false;
    if (!visual) {
        if (v->yank_linewise) {
            bool below = key == 'p';
            start = below ? ln.end : ln.start;
            before_break = below && ln.end == ln.start + ln.length;
            after_break = !before_break;
            if (below) line++;
        } else if (key == 'p' && ln.length) {
            start = utf8_next(text, start, ln.start + ln.length);
        }
        end = start;
    } else if (whole_lines) {
        before_break = !linewise && start > ln.start;
        if (before_break) line++;
        after_break = linewise ? end > start && byte_at(text, end - 1u) == '\n'
                               : end < editor_text_length(text) && byte_at(text, end) != '\n' &&
                                 byte_at(text, end) != '\r';
    }

    const char *eol = editor_text_line_ending(text) == EDITOR_LINE_CRLF ? "\r\n" : "\n";
    const char *bytes = v->yank_buf;
    size_t len = v->yank_len;
    bool has_break = bytes[len - 1u] == '\n';
    if (v->yank_linewise && has_break && !after_break) {
        --len;
        if (len && bytes[len - 1u] == '\r') --len;
    }
    size_t prefix = before_break ? strlen(eol) : 0u;
    size_t suffix = after_break && !has_break ? strlen(eol) : 0u;
    bool swap = visual && key == 'p' && end > start;
    size_t old_len = 0;
    char *old = swap ? copy_slice(text, start, end, &old_len) : NULL;
    if (swap && !old) return;
    char *padded = NULL;
    if (prefix || suffix) {
        if (len > SIZE_MAX - prefix - suffix || !(padded = malloc(prefix + len + suffix))) {
            free(old);
            return;
        }
        memcpy(padded, eol, prefix);
        memcpy(padded + prefix, bytes, len);
        memcpy(padded + prefix + len, eol, suffix);
        bytes = padded;
        len += prefix + suffix;
    }
    editor_document_break_undo(doc);
    bool ok = editor_document_replace(doc, start, end - start, bytes, len);
    free(padded);
    if (!ok) {
        free(old);
        return;
    }
    /* p puts the displaced text into the unnamed register. P keeps the
     * original for repeated replacements. Neither publishes a new yank. */
    if (old) {
        free(v->yank_buf);
        v->yank_buf = old;
        v->yank_len = old_len;
        v->yank_linewise = linewise;
    }
    v->mode = WSAP_VIM_NORMAL;
    uint64_t pos = whole_lines ? first_non_blank(text, line) : utf8_prev(text, start + len);
    set_caret(sel, wsap_vim_normal_offset(text, pos), false);
}

static struct wsap_vim_result exec_command_line(struct wsap_vim_state *v,
                                                struct editor_document *doc,
                                                struct wsap_cursor *sel)
{
    struct wsap_vim_result res = { .consumed = true };
    v->cmd_buf[v->cmd_len] = '\0';
    char lead = v->cmd_len > 0u ? v->cmd_buf[0] : '\0';
    const char *arg = v->cmd_len > 1u ? v->cmd_buf + 1 : "";
    while (lead == ':' && (*arg == ' ' || *arg == '\t')) {
        arg++;
    }

    if (lead == '/' || lead == '?') {
        bool fwd = (lead == '/');
        if (arg[0] != '\0') {
            size_t size = strlen(arg) + 1u;
            char *pattern = malloc(size);
            if (pattern) {
                memcpy(pattern, arg, size);
                free(v->last_search);
                v->last_search = pattern;
                v->last_search_whole_word = false;
            }
        }
        v->last_search_fwd = fwd;
        res.action = WSAP_VIM_ACT_SEARCH;
        res.arg = fwd ? 1u : (uint32_t)-1;
        res.text = v->last_search;
        uint64_t hit = 0u;
        if (search_buffer_simple(editor_document_text(doc), v, sel->head, fwd, 1u, &hit)) {
            set_caret(sel, hit, false);
        }
    } else if (lead == ':') {
        if (strcmp(arg, "w") == 0 || strcmp(arg, "write") == 0) {
            res.action = WSAP_VIM_ACT_WRITE;
        } else if (strcmp(arg, "q") == 0 || strcmp(arg, "quit") == 0) {
            res.action = WSAP_VIM_ACT_QUIT;
        } else if (strcmp(arg, "wq") == 0 || strcmp(arg, "x") == 0) {
            res.action = WSAP_VIM_ACT_WRITE_QUIT;
        } else if (strcmp(arg, "q!") == 0 || strcmp(arg, "quit!") == 0) {
            res.action = WSAP_VIM_ACT_FORCE_QUIT;
        } else if (arg[0] >= '0' && arg[0] <= '9') {
            char *endp = NULL;
            unsigned long lno = strtoul(arg, &endp, 10);
            if (endp && *endp == '\0' && lno >= 1ul) {
                uint32_t target = lno > UINT32_MAX ? UINT32_MAX : (uint32_t)lno;
                uint32_t lcount = editor_text_line_count(editor_document_text(doc));
                if (lcount > 0u) {
                    uint32_t idx = target <= lcount ? target - 1u : lcount - 1u;
                    set_caret(sel, first_non_blank(editor_document_text(doc), idx), false);
                }
                res.action = WSAP_VIM_ACT_GOTO_LINE;
                res.arg = target;
            }
        }
    }
    v->mode = WSAP_VIM_NORMAL;
    v->cmd_len = 0u;
    v->cmd_buf[0] = '\0';
    reset_pending(v);
    return res;
}

static void start_command(struct wsap_vim_state *v, char prefix)
{
    reset_pending(v);
    v->mode = WSAP_VIM_COMMAND;
    v->cmd_buf[0] = prefix;
    v->cmd_buf[1] = '\0';
    v->cmd_len = 1u;
}

static bool resolve_motion(struct wsap_vim_state *v, const struct editor_text *text,
                           struct wsap_cursor *sel, uint32_t cp, uint32_t count,
                           char op, uint64_t *out_pos, bool *out_inclusive,
                           bool *out_linewise, bool *out_keep_col)
{
    uint64_t total = editor_text_length(text);
    uint64_t pos = wsap_vim_caret_offset(v, text, sel);
    if (pos > total) pos = total;
    uint32_t line_idx = 0u;
    struct editor_line ln = { 0 };
    (void)editor_text_locate(text, pos, &line_idx, NULL);
    (void)editor_text_line(text, line_idx, &ln);

    *out_inclusive = false;
    *out_linewise = false;
    *out_keep_col = false;

    switch (cp) {
    case 'h':
        for (uint32_t i = 0u; i < count; i++) {
            if (pos > ln.start) {
                pos = utf8_prev(text, pos);
            }
        }
        *out_pos = pos;
        return true;
    case 'l':
        for (uint32_t i = 0u; i < count; i++) {
            uint64_t next = utf8_next(text, pos, ln.start + ln.length);
            pos = (op == 0 && v->mode == WSAP_VIM_NORMAL)
                ? clamp_line_normal(text, line_idx, next) : next;
        }
        *out_pos = pos;
        return true;
    case 'j':
        *out_pos = move_vertical(text, sel, pos, (int)count, op == 0 && v->mode == WSAP_VIM_NORMAL);
        *out_linewise = (op != 0);
        *out_keep_col = true;
        return true;
    case 'k':
        *out_pos = move_vertical(text, sel, pos, -(int)count, op == 0 && v->mode == WSAP_VIM_NORMAL);
        *out_linewise = (op != 0);
        *out_keep_col = true;
        return true;
    case 'w':
        for (uint32_t i = 0u; i < count; i++) {
            pos = motion_word_fwd(text, pos, op == 'c' && i + 1u == count);
        }
        *out_pos = pos;
        return true;
    case 'b':
        for (uint32_t i = 0u; i < count; i++) {
            pos = motion_word_back(text, pos);
        }
        *out_pos = pos;
        return true;
    case 'e':
        for (uint32_t i = 0u; i < count; i++) {
            pos = motion_word_end(text, pos, op != 0 && i + 1u == count);
        }
        *out_pos = pos;
        return true;
    case '0':
        *out_pos = ln.start;
        return true;
    case '^':
        *out_pos = first_non_blank(text, line_idx);
        return true;
    case '$':
        if (op != 0 || v->mode != WSAP_VIM_NORMAL) {
            *out_pos = ln.start + ln.length;
        } else {
            *out_pos = clamp_line_normal(text, line_idx, ln.start + ln.length);
        }
        return true;
    case '%':
        *out_inclusive = true;
        return motion_bracket_match(text, pos, out_pos);
    case '{':
        for (uint32_t i = 0u; i < count; i++) {
            pos = motion_paragraph(text, pos, false);
        }
        *out_pos = pos;
        return true;
    case '}':
        for (uint32_t i = 0u; i < count; i++) {
            pos = motion_paragraph(text, pos, true);
        }
        *out_pos = pos;
        return true;
    case ';':
    case ',': {
        if (v->last_find_char == 0) {
            return false;
        }
        bool fwd = (cp == ';') ? v->last_find_fwd : !v->last_find_fwd;
        bool ok = motion_find_char(text, pos, v->last_find_char, fwd, v->last_find_till,
                                   count, &pos);
        if (!ok) {
            return false;
        }
        if (op != 0 && fwd) {
            pos = utf8_next(text, pos, total);
        }
        *out_pos = pos;
        return true;
    }
    case 'n':
    case 'N': {
        if (!v->last_search) {
            return false;
        }
        bool fwd = (cp == 'n') ? v->last_search_fwd : !v->last_search_fwd;
        return search_buffer_simple(text, v, pos, fwd, count, out_pos);
    }
    default:
        return false;
    }
}

static void apply_motion_or_op(struct wsap_vim_state *v, struct editor_document *doc,
                               struct wsap_cursor *sel, uint64_t dest,
                               bool inclusive, bool linewise, bool keep_col)
{
    const struct editor_text *text = editor_document_text(doc);
    if (v->pending_op != 0) {
        char op = v->pending_op;
        if (linewise) {
            uint32_t l0 = 0u, l1 = 0u;
            (void)editor_text_locate(text, sel->head, &l0, NULL);
            (void)editor_text_locate(text, dest, &l1, NULL);
            if (l1 < l0) {
                uint32_t tmp = l0;
                l0 = l1;
                l1 = tmp;
            }
            uint64_t rs = 0u, re = 0u;
            if (line_range_offsets(text, l0, l1, &rs, &re)) {
                apply_operator_range(v, doc, sel, op, rs, re, true);
            }
            return;
        }
        uint64_t start = sel->head;
        uint64_t end = dest;
        if (end < start) {
            uint64_t tmp = start;
            start = end;
            end = tmp;
        }
        if (inclusive) {
            end = utf8_next(text, end, editor_text_length(text));
        }
        apply_operator_range(v, doc, sel, op, start, end, false);
        return;
    }
    if (wsap_vim_is_visual(v)) {
        set_visual_head(v, text, sel, dest, keep_col);
    } else {
        set_caret(sel, clamp_off_for_mode(v, text, dest), keep_col);
    }
}

static void line_op_count(struct wsap_vim_state *v, struct editor_document *doc,
                          struct wsap_cursor *sel, char op, uint32_t count)
{
    const struct editor_text *text = editor_document_text(doc);
    uint32_t line_idx = 0u;
    (void)editor_text_locate(text, sel->head, &line_idx, NULL);
    uint32_t end_line = (count > 0u && count - 1u > UINT32_MAX - line_idx)
        ? UINT32_MAX : line_idx + (count > 0u ? count - 1u : 0u);
    uint64_t rs = 0u, re = 0u;
    if (line_range_offsets(text, line_idx, end_line, &rs, &re)) {
        apply_operator_range(v, doc, sel, op, rs, re, true);
    }
}

void wsap_vim_init(struct wsap_vim_state *v)
{
    if (!v) {
        return;
    }
    memset(v, 0, sizeof(*v));
}

void wsap_vim_destroy(struct wsap_vim_state *v)
{
    if (!v) return;
    free(v->yank_buf);
    free(v->last_search);
    memset(v, 0, sizeof(*v));
}

void wsap_vim_set_enabled(struct wsap_vim_state *v, bool enabled)
{
    if (!v || v->enabled == enabled) {
        return;
    }
    v->enabled = enabled;
    v->mode = WSAP_VIM_NORMAL;
    v->cmd_len = 0u;
    v->cmd_buf[0] = '\0';
    reset_pending(v);
}

const char *wsap_vim_status_label(const struct wsap_vim_state *v)
{
    if (!v || !v->enabled) {
        return "";
    }
    switch (v->mode) {
    case WSAP_VIM_NORMAL:      return "NORMAL";
    case WSAP_VIM_INSERT:      return "INSERT";
    case WSAP_VIM_VISUAL:      return "VISUAL";
    case WSAP_VIM_VISUAL_LINE: return "V-LINE";
    case WSAP_VIM_COMMAND:     return v->cmd_buf;
    default:                   return "NORMAL";
    }
}

static struct wsap_vim_result handle_command_key(struct wsap_vim_state *v,
                                                 struct editor_document *doc,
                                                 struct wsap_cursor *sel, uint32_t cp,
                                                 enum wsap_vim_special_key special)
{
    struct wsap_vim_result res = { .consumed = true };
    if (special == WSAP_VIM_KEY_ESC || (special == WSAP_VIM_KEY_BACKSPACE && v->cmd_len <= 1u)) {
        v->mode = WSAP_VIM_NORMAL;
        v->cmd_len = 0u;
        v->cmd_buf[0] = '\0';
        reset_pending(v);
        return res;
    }
    if (special == WSAP_VIM_KEY_BACKSPACE) {
        v->cmd_len--;
        while (v->cmd_len > 1u && is_utf8_cont((unsigned char)v->cmd_buf[v->cmd_len])) {
            v->cmd_len--;
        }
        v->cmd_buf[v->cmd_len] = '\0';
        return res;
    }
    if (special == WSAP_VIM_KEY_ENTER) {
        return exec_command_line(v, doc, sel);
    }
    if (cp >= 0x20u) {
        char enc[4];
        size_t elen = utf8_encode(cp, enc);
        if (elen > 0u && v->cmd_len + elen < sizeof(v->cmd_buf)) {
            memcpy(v->cmd_buf + v->cmd_len, enc, elen);
            v->cmd_len += elen;
            v->cmd_buf[v->cmd_len] = '\0';
        }
    }
    return res;
}

/* Both gg and G take a one-based count. Only their default line differs. */
static uint32_t jump_line(struct wsap_vim_state *v, const struct editor_text *text, bool last)
{
    uint32_t lines = editor_text_line_count(text);
    uint32_t target = v->pending_count ? v->pending_count : (last ? lines : 1u);
    v->pending_count = 0;
    return target <= lines ? target - 1u : lines - 1u;
}

static enum wsap_vim_action_kind handle_g_prefix(struct wsap_vim_state *v,
                                                 struct editor_document *doc,
                                                 struct wsap_cursor *sel, uint32_t cp)
{
    if (cp == 'g') {
        const struct editor_text *text = editor_document_text(doc);
        uint32_t line = jump_line(v, text, false);
        bool jump = !v->pending_op && wsap_vim_is_normal(v);
        apply_motion_or_op(v, doc, sel, first_non_blank(text, line), false, true, false);
        return jump ? WSAP_VIM_ACT_JUMP : WSAP_VIM_ACT_NONE;
    }
    if (v->pending_op) {
        reset_pending(v);
        return WSAP_VIM_ACT_NONE;
    }
    reset_pending(v);
    switch (cp) {
    case 'd': return WSAP_VIM_ACT_DEFINITION;
    case 'D': return WSAP_VIM_ACT_DECLARATION;
    case 'i': return WSAP_VIM_ACT_IMPLEMENTATION;
    case 'y': return WSAP_VIM_ACT_TYPE_DEFINITION;
    case 'A':
        if (wsap_vim_is_visual(v)) {
            v->mode = WSAP_VIM_INSERT;
            return WSAP_VIM_ACT_INSERT_LINE_ENDS;
        }
        return WSAP_VIM_ACT_REFERENCES;
    case 'r': return WSAP_VIM_ACT_REFERENCES;
    default: return WSAP_VIM_ACT_NONE;
    }
}

static void handle_operator_motion(struct wsap_vim_state *v, struct editor_document *doc,
                                   struct wsap_cursor *sel, uint32_t cp)
{
    const struct editor_text *text = editor_document_text(doc);
    char op = v->pending_op;
    if (cp == (unsigned char)op) {
        line_op_count(v, doc, sel, op, take_count(v));
        return;
    }
    if (cp == 'g' || cp == 'i' || cp == 'a' || cp == 'f' || cp == 'F' || cp == 't' || cp == 'T' ||
        (v->any_delimiters && op == 'c' && cp == 's')) {
        v->pending_argument = (char)cp;
        return;
    }
    if (cp == 'G') {
        uint32_t line = jump_line(v, text, true);
        apply_motion_or_op(v, doc, sel, first_non_blank(text, line), false, true, false);
        return;
    }
    uint64_t dest = sel->head;
    bool inclusive = false, linewise = false, keep_col = false;
    if (resolve_motion(v, text, sel, cp, take_count(v), op, &dest, &inclusive, &linewise, &keep_col))
        apply_motion_or_op(v, doc, sel, dest, inclusive, linewise, keep_col);
    else
        reset_pending(v);
}

static void wrap_selection(struct wsap_vim_state *v, struct editor_document *doc,
                           struct wsap_cursor *sel, char open, char close)
{
    const struct editor_text *text = editor_document_text(doc);
    struct wsap_cursor inner = *sel;
    bool forward = inner.head >= inner.anchor;
    if (v->mode == WSAP_VIM_VISUAL_LINE) {
        /* Linewise selections include the final line terminator. Keep that
         * terminator outside the pair, including when it is CRLF. */
        uint64_t last = forward ? v->visual_head : v->visual_anchor;
        uint32_t row;
        struct editor_line line;
        if (!editor_text_locate(text, last, &row, NULL) ||
            !editor_text_line(text, row, &line)) return;
        if (forward) inner.head = line.start + line.length;
        else inner.anchor = line.start + line.length;
    }
    if (!wsap_edit_wrap_selections(&inner, 1, doc, open, close)) return;
    *sel = inner;
    reset_pending(v);
    if (wsap_vim_is_normal(v) || wsap_cursor_empty(inner)) {
        v->mode = WSAP_VIM_NORMAL;
        return;
    }
    /* The inner range is now characterwise. Vim's high endpoint is the
     * start of its last character, while the editor uses an exclusive end. */
    uint64_t start = wsap_cursor_start(inner);
    uint64_t last = utf8_prev(text, wsap_cursor_end(inner));
    if (last > start && byte_at(text, last) == '\n' && byte_at(text, last - 1) == '\r')
        --last;
    v->mode = WSAP_VIM_VISUAL;
    v->visual_anchor = forward ? start : last;
    v->visual_head = forward ? last : start;
}

/* Return false for keys shared with Normal mode, such as motions and g. */
static bool handle_visual_key(struct wsap_vim_state *v, struct editor_document *doc,
                              struct wsap_cursor *sel, uint32_t cp)
{
    const struct editor_text *text = editor_document_text(doc);
    uint64_t caret = v->visual_head;
    bool linewise = (v->mode == WSAP_VIM_VISUAL_LINE);
    if (cp == 'p' || cp == 'P') {
        put_register(v, doc, sel, cp);
        return true;
    }
    if (cp == 'd' || cp == 'x' || cp == 'c' || cp == 'y' || cp == 'Y' ||
        cp == '>' || cp == '<') {
        uint64_t start = wsap_cursor_start(*sel);
        uint64_t end = wsap_cursor_end(*sel);
        if (cp == 'Y' && !linewise) {
            uint32_t first = 0, last = 0;
            editor_text_locate(text, start, &first, NULL);
            editor_text_locate(text, end > start ? end - 1u : end, &last, NULL);
            linewise = line_range_offsets(text, first, last, &start, &end);
        }
        char op = cp == 'x' ? 'd' : cp == 'Y' ? 'y' : (char)cp;
        apply_operator_range(v, doc, sel, op, start, end, linewise);
        return true;
    }
    if (cp == 'i' || cp == 'a') {
        v->pending_argument = (char)cp;
        return true;
    }
    if (cp == 'o') {
        uint64_t old_anchor = v->visual_anchor;
        v->visual_anchor = caret;
        set_visual_head(v, text, sel, old_anchor, false);
        return true;
    }
    if (cp == 'v' || cp == 'V') {
        if (linewise == (cp == 'V')) {
            v->mode = WSAP_VIM_NORMAL;
            set_caret(sel, wsap_vim_normal_offset(text, caret), false);
        } else {
            v->mode = cp == 'V' ? WSAP_VIM_VISUAL_LINE : WSAP_VIM_VISUAL;
            set_visual_head(v, text, sel, caret, false);
        }
        reset_pending(v);
        return true;
    }
    return false;
}

static struct wsap_vim_result handle_edit_key(struct wsap_vim_state *v,
                                              struct editor_document *doc,
                                              struct wsap_cursor *sel, uint32_t cp,
                                              uint64_t caret)
{
    const struct editor_text *text = editor_document_text(doc);
    struct wsap_vim_result res = { .consumed = true };
    /* Normal-mode editing, operators, and mode switches. */
    switch (cp) {
    case 'K':
        reset_pending(v);
        res.action = WSAP_VIM_ACT_HOVER;
        return res;
    case 'g':
    case 'Z':
    case 'f':
    case 'F':
    case 't':
    case 'T':
    case 'r':
        v->pending_argument = (char)cp;
        return res;
    case 'd':
    case 'c':
    case 'y':
    case '>':
    case '<':
        v->pending_op = (char)cp;
        return res;
    case 'Y':
        line_op_count(v, doc, sel, 'y', take_count(v));
        return res;
    case 'D':
    case 'C': {
        uint32_t line_idx = 0u;
        struct editor_line ln;
        if (editor_text_locate(text, sel->head, &line_idx, NULL) &&
            editor_text_line(text, line_idx, &ln)) {
            apply_operator_range(v, doc, sel, cp == 'D' ? 'd' : 'c',
                                 sel->head, ln.start + ln.length, false);
        }
        return res;
    }
    case 'x': {
        uint32_t count = take_count(v);
        uint32_t line_idx = 0u;
        struct editor_line ln;
        if (editor_text_locate(text, sel->head, &line_idx, NULL) &&
            editor_text_line(text, line_idx, &ln) && ln.length > 0u) {
            uint64_t end = sel->head;
            uint64_t line_end = ln.start + ln.length;
            for (uint32_t i = 0u; i < count && end < line_end; i++) {
                end = utf8_next(text, end, line_end);
            }
            apply_operator_range(v, doc, sel, 'd', sel->head, end, false);
        }
        return res;
    }
    case 'X': {
        uint32_t count = take_count(v);
        uint32_t line_idx = 0u;
        struct editor_line ln;
        if (editor_text_locate(text, sel->head, &line_idx, NULL) &&
            editor_text_line(text, line_idx, &ln) && sel->head > ln.start) {
            uint64_t start = sel->head;
            for (uint32_t i = 0u; i < count && start > ln.start; i++) {
                start = utf8_prev(text, start);
            }
            apply_operator_range(v, doc, sel, 'd', start, sel->head, false);
        }
        return res;
    }
    case 'p':
    case 'P':
        put_register(v, doc, sel, cp);
        return res;
    case 'u': {
        uint32_t count = take_count(v);
        struct editor_edit_range range;
        for (uint32_t i = 0u; i < count; i++) {
            if (!editor_document_undo(doc, &range)) {
                break;
            }
            v->mode = WSAP_VIM_NORMAL;
            set_caret(sel, clamp_off_for_mode(v, editor_document_text(doc), range.offset), false);
        }
        reset_pending(v);
        res.action = WSAP_VIM_ACT_UNDO;
        return res;
    }
    case 'i':
        v->mode = WSAP_VIM_INSERT;
        reset_pending(v);
        return res;
    case 'a': {
        uint32_t line_idx = 0u;
        struct editor_line ln;
        if (editor_text_locate(text, sel->head, &line_idx, NULL) &&
            editor_text_line(text, line_idx, &ln) && ln.length > 0u) {
            set_caret(sel, utf8_next(text, sel->head, ln.start + ln.length), false);
        }
        v->mode = WSAP_VIM_INSERT;
        reset_pending(v);
        return res;
    }
    case 'I': {
        uint32_t line_idx = 0u;
        (void)editor_text_locate(text, sel->head, &line_idx, NULL);
        set_caret(sel, first_non_blank(text, line_idx), false);
        v->mode = WSAP_VIM_INSERT;
        reset_pending(v);
        return res;
    }
    case 'A': {
        uint32_t line_idx = 0u;
        struct editor_line ln;
        if (editor_text_locate(text, sel->head, &line_idx, NULL) &&
            editor_text_line(text, line_idx, &ln)) {
            set_caret(sel, ln.start + ln.length, false);
        }
        v->mode = WSAP_VIM_INSERT;
        reset_pending(v);
        return res;
    }
    case 'o': {
        uint32_t line_idx = 0u;
        struct editor_line ln;
        if (editor_text_locate(text, sel->head, &line_idx, NULL) &&
            editor_text_line(text, line_idx, &ln)) {
            editor_document_break_undo(doc);
            uint64_t pos = ln.start + ln.length;
            (void)editor_document_insert(doc, pos, "\n", 1u);
            set_caret(sel, pos + 1u, false);
        }
        v->mode = WSAP_VIM_INSERT;
        reset_pending(v);
        return res;
    }
    case 'O': {
        uint32_t line_idx = 0u;
        struct editor_line ln;
        if (editor_text_locate(text, sel->head, &line_idx, NULL) &&
            editor_text_line(text, line_idx, &ln)) {
            editor_document_break_undo(doc);
            uint64_t pos = ln.start;
            (void)editor_document_insert(doc, pos, "\n", 1u);
            set_caret(sel, pos, false);
        }
        v->mode = WSAP_VIM_INSERT;
        reset_pending(v);
        return res;
    }
    case 'v':
    case 'V':
        v->mode = cp == 'V' ? WSAP_VIM_VISUAL_LINE : WSAP_VIM_VISUAL;
        v->visual_anchor = caret;
        set_visual_head(v, text, sel, caret, false);
        reset_pending(v);
        return res;
    case ':':
    case '/':
    case '?':
        start_command(v, (char)cp);
        return res;
    default:
        reset_pending(v);
        return res;
    }
}

static void replace_characters(struct editor_document *doc, struct wsap_cursor *sel,
                               uint32_t cp, uint32_t count)
{
    const struct editor_text *text = editor_document_text(doc);
    struct editor_line line;
    uint32_t index;
    char encoded[4];
    size_t width = utf8_encode(cp, encoded);
    if (!width || !editor_text_locate(text, sel->head, &index, NULL) ||
        !editor_text_line(text, index, &line)) return;

    uint64_t end = sel->head;
    for (uint32_t i = 0; i < count; ++i) {
        if (end >= line.start + line.length) return;
        end = utf8_next(text, end, line.start + line.length);
    }
    size_t len = count * width;
    char local[256];
    char *bytes = len <= sizeof(local) ? local : malloc(len);
    if (!bytes) return;
    for (size_t i = 0; i < len; i += width) memcpy(bytes + i, encoded, width);
    editor_document_break_undo(doc);
    if (editor_document_replace(doc, sel->head, end - sel->head, bytes, len))
        set_caret(sel, sel->head + len - width, false);
    if (bytes != local) free(bytes);
}

/* Consume literal arguments before parsing counts or ordinary motions. A find
 * motion uses the same path alone, in Visual mode, or following an operator. */
static struct wsap_vim_result handle_argument(struct wsap_vim_state *v,
                                              struct editor_document *doc,
                                              struct wsap_cursor *sel, uint32_t cp,
                                              uint64_t caret)
{
    const struct editor_text *text = editor_document_text(doc);
    struct wsap_vim_result res = { .consumed = true };
    char key = v->pending_argument;
    v->pending_argument = 0;
    switch (key) {
    case 'g':
        if (wsap_vim_is_normal(v) && !v->pending_op && (cp == '*' || cp == '#'))
            search_word(v, text, sel, cp == '*', false, &res);
        else
            res.action = handle_g_prefix(v, doc, sel, cp);
        return res;
    case 'Z':
        if (cp == 'Z') res.action = WSAP_VIM_ACT_WRITE_QUIT;
        if (cp == 'Q') res.action = WSAP_VIM_ACT_FORCE_QUIT;
        break;
    case 'r':
        replace_characters(doc, sel, cp, take_count(v));
        break;
    case 'f':
    case 'F':
    case 't':
    case 'T': {
        bool fwd = key == 'f' || key == 't';
        bool till = key == 't' || key == 'T';
        v->last_find_char = cp <= 0x7fu ? (char)cp : 0;
        v->last_find_fwd = fwd;
        v->last_find_till = till;
        uint64_t dest = caret;
        if (v->last_find_char && motion_find_char(text, caret, v->last_find_char, fwd, till,
                                                 take_count(v), &dest))
            apply_motion_or_op(v, doc, sel, dest, fwd, false, false);
        break;
    }
    case 's':
        if (cp == 'b' || cp == 'q') {
            v->pending_argument = (char)cp;
            return res;
        }
        break;
    case 'b':
    case 'q':
        change_surround(doc, caret, key, cp);
        break;
    case 'i':
    case 'a': {
        uint64_t start, end;
        bool any = v->any_delimiters && (cp == 'b' || cp == 'q');
        if (cp > 0x7fu || !(any ? find_any_pair : find_text_object)(
                text, caret, (char)cp, key == 'a', &start, &end)) break;
        if (v->pending_op) {
            apply_operator_range(v, doc, sel, v->pending_op, start, end, false);
        } else if (wsap_vim_is_visual(v)) {
            v->mode = WSAP_VIM_VISUAL;
            v->visual_anchor = sel->anchor = start;
            v->visual_head = end > start ? utf8_prev(text, end) : start;
            sel->head = end;
        }
        break;
    }
    }
    reset_pending(v);
    return res;
}

static struct wsap_vim_result handle_key(struct wsap_vim_state *v,
                                         struct editor_document *doc,
                                         struct wsap_cursor *sel,
                                         uint32_t cp,
                                         enum wsap_vim_special_key special,
                                         bool ctrl, bool alt)
{
    struct wsap_vim_result res = { 0 };
    if (!v || !v->enabled || !doc || !sel) {
        return res;
    }
    const struct editor_text *text = editor_document_text(doc);
    uint64_t total = editor_text_length(text);
    if (sel->head > total) {
        sel->head = total;
    }
    if (sel->anchor > total) {
        sel->anchor = total;
    }

    if (v->mode == WSAP_VIM_INSERT) {
        if (special == WSAP_VIM_KEY_ESC) {
            v->mode = WSAP_VIM_NORMAL;
            reset_pending(v);
            uint32_t line_idx = 0u;
            struct editor_line ln;
            if (editor_text_locate(text, sel->head, &line_idx, NULL) &&
                editor_text_line(text, line_idx, &ln) && sel->head > ln.start) {
                set_caret(sel, clamp_line_normal(text, line_idx, utf8_prev(text, sel->head)),
                          false);
            } else {
                set_caret(sel, clamp_off_for_mode(v, text, sel->head), false);
            }
            res.consumed = true;
            return res;
        }
        return res;
    }

    if (v->mode == WSAP_VIM_COMMAND)
        return handle_command_key(v, doc, sel, ctrl || alt ? 0u : cp, special);

    if (special == WSAP_VIM_KEY_ESC) {
        if (wsap_vim_is_normal(v) && !v->pending_op && !v->pending_argument && !v->pending_count)
            res.action = WSAP_VIM_ACT_ESCAPE;
        uint64_t head = wsap_vim_caret_offset(v, text, sel);
        v->mode = WSAP_VIM_NORMAL;
        reset_pending(v);
        set_caret(sel, clamp_off_for_mode(v, text, head), false);
        res.consumed = true;
        return res;
    }

    if (alt) {
        return res;
    }

    if (ctrl) {
        if (cp == 'r' || cp == 'R') {
            uint32_t count = take_count(v);
            struct editor_edit_range range;
            for (uint32_t i = 0u; i < count; i++) {
                if (!editor_document_redo(doc, &range)) {
                    break;
                }
                v->mode = WSAP_VIM_NORMAL;
                set_caret(sel, clamp_off_for_mode(v, editor_document_text(doc), range.offset),
                          false);
            }
            reset_pending(v);
            res.consumed = true;
            res.action = WSAP_VIM_ACT_REDO;
            return res;
        }
        return res;
    }

    if (cp == 0u) {
        return res;
    }

    res.consumed = true;

    uint64_t caret = wsap_vim_caret_offset(v, text, sel);
    if (caret > total) caret = total;

    if (v->pending_argument)
        return handle_argument(v, doc, sel, cp, caret);

    if (wsap_vim_is_normal(v) && !v->pending_op && (cp == '*' || cp == '#')) {
        search_word(v, text, sel, cp == '*', true, &res);
        return res;
    }

    /* Numeric count prefix ('0' stays line-start motion when no count is pending). */
    if ((cp >= '1' && cp <= '9') || (cp == '0' && v->pending_count > 0u)) {
        uint32_t digit = cp - '0';
        uint32_t next = v->pending_count * 10u + digit;
        v->pending_count = next <= VIM_MAX_COUNT ? next : VIM_MAX_COUNT;
        return res;
    }

    if (v->pending_op) {
        handle_operator_motion(v, doc, sel, cp);
        return res;
    }

    if (wsap_vim_is_visual(v) && handle_visual_key(v, doc, sel, cp)) return res;

    /* Give pending motions, text objects, and Visual indentation precedence.
     * The mouse can also leave a selection while Vim stays in Normal mode. */
    char open, close;
    if ((!wsap_cursor_empty(*sel) || wsap_vim_is_visual(v)) && cp <= 0x7f &&
        editor_delimiter_pair((char)cp, &open, &close)) {
        wrap_selection(v, doc, sel, open, close);
        return res;
    }

    /* Normal commands act on the displayed character. Entering Insert mode
     * with i keeps the range available for replacement or wrapping. */
    if (wsap_vim_is_normal(v) && !wsap_cursor_empty(*sel) && cp != 'i')
        set_caret(sel, caret, false);

    if (cp == 'G') {
        uint32_t line = jump_line(v, text, true);
        apply_motion_or_op(v, doc, sel, first_non_blank(text, line), false, false, false);
        if (v->mode == WSAP_VIM_NORMAL) res.action = WSAP_VIM_ACT_JUMP;
        return res;
    }

    /* Plain motions in Normal and Visual modes. */
    if (cp == 'h' || cp == 'j' || cp == 'k' || cp == 'l' ||
        cp == 'w' || cp == 'b' || cp == 'e' ||
        cp == '0' || cp == '^' || cp == '$' ||
        cp == '%' || cp == '{' || cp == '}' ||
        cp == ';' || cp == ',' || cp == 'n' || cp == 'N') {
        uint32_t count = take_count(v);
        uint64_t dest = caret;
        bool inclusive = false, linewise = false, keep_col = false;
        bool moved = resolve_motion(v, text, sel, cp, count, 0, &dest,
                                    &inclusive, &linewise, &keep_col);
        if (moved) {
            apply_motion_or_op(v, doc, sel, dest, inclusive, linewise, keep_col);
            if (v->mode == WSAP_VIM_NORMAL && cp == '%') res.action = WSAP_VIM_ACT_JUMP;
            if (v->mode == WSAP_VIM_NORMAL && (cp == 'n' || cp == 'N'))
                res.action = WSAP_VIM_ACT_REPEAT_SEARCH;
        }
        return res;
    }

    return handle_edit_key(v, doc, sel, cp, caret);
}

struct wsap_vim_result wsap_vim_handle_key(struct wsap_vim_state *v,
                                           struct editor_document *doc,
                                           struct wsap_cursor *sel,
                                           uint32_t cp,
                                           enum wsap_vim_special_key special,
                                           bool ctrl, bool alt)
{
    if (v) v->yanked = (struct editor_edit_range){ 0 };
    if (!v || !doc || !sel || !editor_document_read_only(doc))
        return handle_key(v, doc, sel, cp, special, ctrl, alt);
    /* The document refuses every edit, but a command still places the caret
     * where its edit would have left it. */
    uint64_t start = sel->head < sel->anchor ? sel->head : sel->anchor;
    struct wsap_vim_result res = handle_key(v, doc, sel, cp, special, ctrl, alt);
    if (v->mode == WSAP_VIM_INSERT) {
        v->mode = WSAP_VIM_NORMAL;
        reset_pending(v);
        sel->anchor = sel->head = start;
        res.action = WSAP_VIM_ACT_NONE;
    }
    if (wsap_vim_is_normal(v) && sel->anchor == sel->head)
        sel->anchor = sel->head = wsap_vim_normal_offset(editor_document_text(doc), sel->head);
    return res;
}
