#include "editor/multicursor.h"
#include "editor/edit.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define WSAP_DEFAULT_TAB_SIZE 4u
#define WSAP_DEFAULT_REWRAP_WIDTH 80u

static uint64_t u64_min(uint64_t a, uint64_t b)
{
    return a < b ? a : b;
}

static uint64_t u64_max(uint64_t a, uint64_t b)
{
    return a > b ? a : b;
}

static bool grow_array(void **ptr, size_t *cap, size_t needed, size_t elem_size)
{
    if (needed <= *cap) {
        return true;
    }
    size_t next = *cap ? *cap * 2 : 16;
    while (next < needed) {
        if (next > SIZE_MAX / 2) {
            next = needed;
            break;
        }
        next *= 2;
    }
    if (elem_size != 0 && next > SIZE_MAX / elem_size) {
        return false;
    }
    void *mem = realloc(*ptr, next * elem_size);
    if (!mem) {
        return false;
    }
    *ptr = mem;
    *cap = next;
    return true;
}

static void copy_bounded(char *dst, size_t dst_cap, const char *src)
{
    if (dst_cap == 0) {
        return;
    }
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= dst_cap) {
        n = dst_cap - 1;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

/* --- UTF-8 helpers --- */

static bool is_utf8_cont(unsigned char b)
{
    return (b & 0xC0u) == 0x80u;
}

static size_t utf8_char_len(const char *s, size_t len, size_t pos)
{
    if (pos >= len) {
        return 0;
    }
    unsigned char b = (unsigned char)s[pos];
    size_t need = 1;
    if ((b & 0x80u) == 0) {
        need = 1;
    } else if ((b & 0xE0u) == 0xC0u) {
        need = 2;
    } else if ((b & 0xF0u) == 0xE0u) {
        need = 3;
    } else if ((b & 0xF8u) == 0xF0u) {
        need = 4;
    } else {
        return 1;
    }
    if (pos + need > len) {
        return 1;
    }
    for (size_t i = 1; i < need; i++) {
        if (!is_utf8_cont((unsigned char)s[pos + i])) {
            return 1;
        }
    }
    return need;
}

static uint32_t utf8_decode_one(const char *s, size_t len, size_t pos,
                                size_t *out_len)
{
    size_t n = utf8_char_len(s, len, pos);
    if (out_len) {
        *out_len = n;
    }
    if (n == 0) {
        return 0;
    }
    unsigned char b0 = (unsigned char)s[pos];
    if (n == 1) {
        return b0;
    }
    if (n == 2) {
        return ((uint32_t)(b0 & 0x1Fu) << 6) |
               (uint32_t)((unsigned char)s[pos + 1] & 0x3Fu);
    }
    if (n == 3) {
        return ((uint32_t)(b0 & 0x0Fu) << 12) |
               ((uint32_t)((unsigned char)s[pos + 1] & 0x3Fu) << 6) |
               (uint32_t)((unsigned char)s[pos + 2] & 0x3Fu);
    }
    return ((uint32_t)(b0 & 0x07u) << 18) |
           ((uint32_t)((unsigned char)s[pos + 1] & 0x3Fu) << 12) |
           ((uint32_t)((unsigned char)s[pos + 2] & 0x3Fu) << 6) |
           (uint32_t)((unsigned char)s[pos + 3] & 0x3Fu);
}

static size_t utf8_prev_pos(const char *s, size_t pos)
{
    if (pos == 0) {
        return 0;
    }
    size_t p = pos - 1;
    size_t back = 0;
    while (p > 0 && back < 3 && is_utf8_cont((unsigned char)s[p])) {
        p--;
        back++;
    }
    return p;
}

static size_t utf8_align_down(const char *s, size_t len, size_t pos)
{
    if (pos >= len) {
        return len;
    }
    size_t p = pos;
    size_t back = 0;
    while (p > 0 && back < 3 && is_utf8_cont((unsigned char)s[p])) {
        p--;
        back++;
    }
    if (is_utf8_cont((unsigned char)s[p])) {
        return pos;
    }
    size_t clen = utf8_char_len(s, len, p);
    if (p + clen <= pos) {
        return pos;
    }
    return p;
}

static uint64_t text_clamp_utf8(const struct editor_text *text, uint64_t offset)
{
    uint64_t total = editor_text_length(text);
    if (offset >= total) {
        return total;
    }
    /* A valid UTF-8 code point spans at most four bytes. */
    uint64_t win_start = offset >= 3 ? offset - 3 : 0;
    uint64_t win_len = u64_min(total - win_start, (offset - win_start) + 4);
    char buf[8];
    uint64_t copied = editor_text_copy(text, win_start, win_len, buf);
    size_t rel = (size_t)(offset - win_start);
    return win_start + utf8_align_down(buf, (size_t)copied, rel);
}

static uint64_t text_utf8_prev(const struct editor_text *text, uint64_t offset)
{
    if (offset == 0) {
        return 0;
    }
    uint64_t total = editor_text_length(text);
    if (offset > total) {
        offset = total;
    }
    uint64_t win_start = offset >= 4 ? offset - 4 : 0;
    char buf[8];
    uint64_t copied = editor_text_copy(text, win_start, offset - win_start, buf);
    return win_start + utf8_prev_pos(buf, (size_t)copied);
}

static uint64_t text_utf8_next(const struct editor_text *text, uint64_t offset)
{
    uint64_t total = editor_text_length(text);
    if (offset >= total) {
        return total;
    }
    char buf[8];
    uint64_t copied = editor_text_copy(text, offset, u64_min(total - offset, 4), buf);
    size_t step = utf8_char_len(buf, (size_t)copied, 0);
    return u64_min(total, offset + (step ? step : 1));
}

static const char *doc_eol(const struct editor_document *doc, size_t *out_len)
{
    const struct editor_text *text = editor_document_text(doc);
    if (text && editor_text_line_ending(text) == EDITOR_LINE_CRLF) {
        *out_len = 2;
        return "\r\n";
    }
    *out_len = 1;
    return "\n";
}

/* Copies one line (without terminator) into a malloc'd buffer. */
static char *copy_line_bytes(const struct editor_text *text, uint32_t line_idx,
                             struct editor_line *out_line)
{
    struct editor_line line;
    if (!editor_text_line(text, line_idx, &line)) {
        return NULL;
    }
    if (out_line) {
        *out_line = line;
    }
    char *buf = malloc((size_t)line.length + 1);
    if (!buf) {
        return NULL;
    }
    if (line.length > 0) {
        editor_text_copy(text, line.start, line.length, buf);
    }
    buf[line.length] = '\0';
    return buf;
}

static uint64_t display_col_of(const char *line, size_t byte_len,
                               size_t byte_col, uint32_t tab_size)
{
    if (tab_size == 0) {
        tab_size = WSAP_DEFAULT_TAB_SIZE;
    }
    if (byte_col > byte_len) {
        byte_col = byte_len;
    }
    uint64_t col = 0;
    size_t pos = 0;
    while (pos < byte_col) {
        size_t clen = 0;
        uint32_t cp = utf8_decode_one(line, byte_len, pos, &clen);
        if (clen == 0) {
            break;
        }
        if (cp == '\t') {
            col += tab_size - (col % tab_size);
        } else {
            col += 1;
        }
        pos += clen;
    }
    return col;
}

static size_t byte_col_for_display_col(const char *line, size_t byte_len,
                                       uint64_t target_col, uint32_t tab_size)
{
    if (tab_size == 0) {
        tab_size = WSAP_DEFAULT_TAB_SIZE;
    }
    uint64_t col = 0;
    size_t pos = 0;
    while (pos < byte_len) {
        size_t clen = 0;
        uint32_t cp = utf8_decode_one(line, byte_len, pos, &clen);
        if (clen == 0) {
            break;
        }
        uint64_t w = (cp == '\t') ? (tab_size - (col % tab_size)) : 1u;
        if (col + w > target_col) {
            break;
        }
        col += w;
        pos += clen;
    }
    return pos;
}

static uint64_t offset_display_col(const struct editor_text *text,
                                   uint64_t offset, uint32_t tab_size)
{
    uint32_t line_idx = 0;
    uint64_t byte_col = 0;
    if (!editor_text_locate(text, offset, &line_idx, &byte_col)) {
        return 0;
    }
    struct editor_line line;
    char *buf = copy_line_bytes(text, line_idx, &line);
    if (!buf) {
        return byte_col;
    }
    uint64_t col = display_col_of(buf, (size_t)line.length, (size_t)byte_col, tab_size);
    free(buf);
    return col;
}

static uint64_t line_col_to_offset(const struct editor_text *text,
                                   uint32_t line_idx, uint64_t target_col,
                                   uint32_t tab_size)
{
    struct editor_line line;
    char *buf = copy_line_bytes(text, line_idx, &line);
    if (!buf) {
        if (editor_text_line(text, line_idx, &line)) {
            return line.start;
        }
        return editor_text_length(text);
    }
    size_t bcol = byte_col_for_display_col(buf, (size_t)line.length, target_col, tab_size);
    free(buf);
    return line.start + bcol;
}

/* --- Cursor lifecycle and normalization --- */

uint64_t wsap_cursor_start(struct wsap_cursor cursor)
{
    return u64_min(cursor.anchor, cursor.head);
}

uint64_t wsap_cursor_end(struct wsap_cursor cursor)
{
    return u64_max(cursor.anchor, cursor.head);
}

bool wsap_cursor_empty(struct wsap_cursor cursor)
{
    return cursor.anchor == cursor.head;
}

bool wsap_cursors_init(struct wsap_cursors *cursors)
{
    if (!cursors) {
        return false;
    }
    memset(cursors, 0, sizeof(*cursors));
    if (!grow_array((void **)&cursors->items, &cursors->capacity, 4,
                    sizeof(*cursors->items))) {
        return false;
    }
    cursors->items[0] = (struct wsap_cursor){0, 0, 0, false};
    cursors->count = 1;
    cursors->primary = 0;
    return true;
}

static void snapshot_free(struct wsap_cursor_snapshot *snap)
{
    free(snap->items);
    snap->items = NULL;
    snap->count = 0;
    snap->primary = 0;
}

void wsap_cursors_free(struct wsap_cursors *cursors)
{
    if (!cursors) {
        return;
    }
    free(cursors->items);
    for (size_t i = 0; i < cursors->history_count; i++) {
        size_t slot = (cursors->history_start + i) % WSAP_CURSOR_HISTORY_CAP;
        snapshot_free(&cursors->history[slot]);
    }
    memset(cursors, 0, sizeof(*cursors));
}

void wsap_cursors_clear(struct wsap_cursors *cursors)
{
    if (!cursors) {
        return;
    }
    if (!cursors->items) {
        wsap_cursors_init(cursors);
        return;
    }
    cursors->items[0] = (struct wsap_cursor){0, 0, 0, false};
    cursors->count = 1;
    cursors->primary = 0;
}

void wsap_cursors_set(struct wsap_cursors *cursors, uint64_t anchor,
                      uint64_t head)
{
    if (!cursors) {
        return;
    }
    if (!cursors->items && !wsap_cursors_init(cursors)) {
        return;
    }
    cursors->items[0] = (struct wsap_cursor){anchor, head, 0, false};
    cursors->count = 1;
    cursors->primary = 0;
}

bool wsap_cursors_set_line_ends(struct wsap_cursors *cursors, const struct editor_document *doc,
                                uint64_t anchor, uint64_t head)
{
    if (!cursors || !doc) return false;
    const struct editor_text *text = editor_document_text(doc);
    uint32_t a, h;
    if (!editor_text_locate(text, anchor, &a, NULL) ||
        !editor_text_locate(text, head, &h, NULL)) return false;
    uint32_t first = a < h ? a : h;
    size_t count = (size_t)(a < h ? h : a) - first + 1u;
    /* These carets are already sorted and distinct. Build them in one pass
     * to avoid sorting the entire set after adding each line. */
    if (!grow_array((void **)&cursors->items, &cursors->capacity, count,
                    sizeof(*cursors->items))) return false;
    for (size_t i = 0; i < count; ++i) {
        struct editor_line line;
        if (!editor_text_line(text, first + (uint32_t)i, &line)) return false;
        uint64_t end = line.start + line.length;
        cursors->items[i] = (struct wsap_cursor){ .anchor = end, .head = end };
    }
    cursors->count = count;
    cursors->primary = h - first;
    return true;
}

struct wsap_cursor *wsap_cursors_primary(struct wsap_cursors *cursors)
{
    return &cursors->items[cursors->primary < cursors->count ? cursors->primary : 0];
}

const struct wsap_cursor *wsap_cursors_primary_const(
    const struct wsap_cursors *cursors)
{
    return &cursors->items[cursors->primary < cursors->count ? cursors->primary : 0];
}

struct sort_cursor {
    struct wsap_cursor c;
    bool primary;
};

static int cmp_sort_cursor(const void *pa, const void *pb)
{
    const struct sort_cursor *a = (const struct sort_cursor *)pa;
    const struct sort_cursor *b = (const struct sort_cursor *)pb;
    uint64_t as = wsap_cursor_start(a->c);
    uint64_t bs = wsap_cursor_start(b->c);
    if (as != bs) {
        return as < bs ? -1 : 1;
    }
    uint64_t ae = wsap_cursor_end(a->c);
    uint64_t be = wsap_cursor_end(b->c);
    if (ae != be) {
        return ae < be ? -1 : 1;
    }
    if (a->c.head != b->c.head) {
        return a->c.head < b->c.head ? -1 : 1;
    }
    return 0;
}

void wsap_cursors_normalize(struct wsap_cursors *cursors,
                            const struct editor_document *doc)
{
    if (!cursors) {
        return;
    }
    if (cursors->count == 0) {
        if (!grow_array((void **)&cursors->items, &cursors->capacity, 1,
                        sizeof(*cursors->items))) {
            return;
        }
        cursors->items[0] = (struct wsap_cursor){0, 0, 0, false};
        cursors->count = 1;
        cursors->primary = 0;
        return;
    }
    if (cursors->primary >= cursors->count) {
        cursors->primary = cursors->count - 1;
    }
    const struct editor_text *text = doc ? editor_document_text(doc) : NULL;
    if (text) {
        for (size_t i = 0; i < cursors->count; i++) {
            cursors->items[i].anchor = text_clamp_utf8(text, cursors->items[i].anchor);
            cursors->items[i].head = text_clamp_utf8(text, cursors->items[i].head);
        }
    }
    if (cursors->count == 1) {
        cursors->primary = 0;
        return;
    }

    struct sort_cursor *tmp = malloc(cursors->count * sizeof(*tmp));
    if (!tmp) {
        return;
    }
    for (size_t i = 0; i < cursors->count; i++) {
        tmp[i].c = cursors->items[i];
        tmp[i].primary = (i == cursors->primary);
    }
    qsort(tmp, cursors->count, sizeof(*tmp), cmp_sort_cursor);

    size_t out = 0;
    size_t primary_idx = 0;
    for (size_t i = 0; i < cursors->count; i++) {
        struct wsap_cursor cur = tmp[i].c;
        bool cur_primary = tmp[i].primary;
        if (out == 0) {
            cursors->items[out] = cur;
            if (cur_primary) {
                primary_idx = out;
            }
            out++;
            continue;
        }
        struct wsap_cursor *prev = &cursors->items[out - 1];
        uint64_t ps = wsap_cursor_start(*prev);
        uint64_t pe = wsap_cursor_end(*prev);
        uint64_t cs = wsap_cursor_start(cur);
        uint64_t ce = wsap_cursor_end(cur);
        bool both_empty = (ps == pe && cs == ce && ps == cs);
        /* Strict interior overlap merges while adjacent non-empty line
         * selections stay distinct. */
        if (both_empty || cs < pe) {
            bool prev_primary = (primary_idx == out - 1);
            bool forward = cur.head >= cur.anchor;
            uint64_t pref = cur.preferred_col;
            bool has_pref = cur.has_preferred_col;
            if (prev_primary && !cur_primary) {
                forward = prev->head >= prev->anchor;
                pref = prev->preferred_col;
                has_pref = prev->has_preferred_col;
            }
            uint64_t ns = u64_min(ps, cs);
            uint64_t ne = u64_max(pe, ce);
            prev->anchor = forward ? ns : ne;
            prev->head = forward ? ne : ns;
            prev->preferred_col = pref;
            prev->has_preferred_col = has_pref;
            if (cur_primary) {
                primary_idx = out - 1;
            }
        } else {
            cursors->items[out] = cur;
            if (cur_primary) {
                primary_idx = out;
            }
            out++;
        }
    }
    free(tmp);
    cursors->count = out;
    cursors->primary = primary_idx;
}

bool wsap_cursors_add(struct wsap_cursors *cursors, struct wsap_cursor cursor,
                      const struct editor_document *doc)
{
    if (!cursors) {
        return false;
    }
    if (!grow_array((void **)&cursors->items, &cursors->capacity,
                    cursors->count + 1, sizeof(*cursors->items))) {
        return false;
    }
    cursors->items[cursors->count] = cursor;
    cursors->primary = cursors->count;
    cursors->count++;
    wsap_cursors_normalize(cursors, doc);
    return true;
}

/* --- Selection undo/redo history --- */

static struct wsap_cursor_snapshot *history_at(struct wsap_cursors *cursors,
                                               size_t idx)
{
    size_t slot = (cursors->history_start + idx) % WSAP_CURSOR_HISTORY_CAP;
    return &cursors->history[slot];
}

static bool cursors_equal_snapshot(const struct wsap_cursors *cursors,
                                   const struct wsap_cursor_snapshot *snap)
{
    if (cursors->count != snap->count || cursors->primary != snap->primary) {
        return false;
    }
    for (size_t i = 0; i < cursors->count; i++) {
        if (cursors->items[i].anchor != snap->items[i].anchor ||
            cursors->items[i].head != snap->items[i].head) {
            return false;
        }
    }
    return true;
}

static bool snapshot_capture(const struct wsap_cursors *cursors,
                             struct wsap_cursor_snapshot *dst)
{
    struct wsap_cursor *copy = malloc(cursors->count * sizeof(*copy));
    if (!copy) {
        return false;
    }
    memcpy(copy, cursors->items, cursors->count * sizeof(*copy));
    dst->items = copy;
    dst->count = cursors->count;
    dst->primary = cursors->primary;
    return true;
}

static bool snapshot_restore(struct wsap_cursors *cursors,
                             const struct wsap_cursor_snapshot *src,
                             const struct editor_document *doc)
{
    if (!grow_array((void **)&cursors->items, &cursors->capacity, src->count,
                    sizeof(*cursors->items))) {
        return false;
    }
    memcpy(cursors->items, src->items, src->count * sizeof(*src->items));
    cursors->count = src->count;
    cursors->primary = src->primary < src->count ? src->primary : 0;
    wsap_cursors_normalize(cursors, doc);
    return true;
}

static void history_trim_after(struct wsap_cursors *cursors, size_t keep_count)
{
    while (cursors->history_count > keep_count) {
        cursors->history_count--;
        snapshot_free(history_at(cursors, cursors->history_count));
    }
}

static bool history_append(struct wsap_cursors *cursors)
{
    struct wsap_cursor_snapshot snap;
    if (!snapshot_capture(cursors, &snap)) {
        return false;
    }
    if (cursors->history_count == WSAP_CURSOR_HISTORY_CAP) {
        snapshot_free(&cursors->history[cursors->history_start]);
        cursors->history_start =
            (cursors->history_start + 1) % WSAP_CURSOR_HISTORY_CAP;
        cursors->history_count--;
        if (cursors->history_pos > 0) {
            cursors->history_pos--;
        }
    }
    *history_at(cursors, cursors->history_count) = snap;
    cursors->history_pos = cursors->history_count;
    cursors->history_count++;
    return true;
}

bool wsap_cursors_snapshot_push(struct wsap_cursors *cursors)
{
    if (!cursors || cursors->count == 0) {
        return false;
    }
    if (cursors->history_count > 0 &&
        cursors_equal_snapshot(cursors, history_at(cursors, cursors->history_pos))) {
        return true;
    }
    if (cursors->history_count > 0 &&
        cursors->history_pos + 1 < cursors->history_count) {
        history_trim_after(cursors, cursors->history_pos + 1);
    }
    return history_append(cursors);
}

bool wsap_cursors_undo(struct wsap_cursors *cursors,
                       const struct editor_document *doc)
{
    if (!cursors || cursors->history_count == 0) {
        return false;
    }
    const struct wsap_cursor_snapshot *cur =
        history_at(cursors, cursors->history_pos);
    if (!cursors_equal_snapshot(cursors, cur)) {
        /* Preserve the unsaved live selection as a redo step before stepping
         * back to the stored snapshot. */
        size_t restore_idx = cursors->history_pos;
        if (cursors->history_pos + 1 < cursors->history_count) {
            history_trim_after(cursors, cursors->history_pos + 1);
        }
        size_t old_count = cursors->history_count;
        if (!history_append(cursors)) {
            return false;
        }
        if (old_count == WSAP_CURSOR_HISTORY_CAP && restore_idx > 0) {
            restore_idx--;
        }
        cursors->history_pos = restore_idx;
        return snapshot_restore(cursors, history_at(cursors, restore_idx), doc);
    }
    if (cursors->history_pos == 0) {
        return false;
    }
    cursors->history_pos--;
    return snapshot_restore(cursors, history_at(cursors, cursors->history_pos),
                            doc);
}

bool wsap_cursors_redo(struct wsap_cursors *cursors,
                       const struct editor_document *doc)
{
    if (!cursors || cursors->history_count == 0) {
        return false;
    }
    if (cursors->history_pos + 1 >= cursors->history_count) {
        return false;
    }
    cursors->history_pos++;
    return snapshot_restore(cursors, history_at(cursors, cursors->history_pos),
                            doc);
}

/* --- Character classification and word/subword scanning --- */

enum char_class {
    CHAR_SPACE = 0,
    CHAR_WORD,
    CHAR_PUNCT,
};

static bool is_ascii_space(uint32_t cp)
{
    return cp == ' ' || cp == '\t' || cp == '\r' || cp == '\n' || cp == '\v' ||
           cp == '\f';
}

static bool is_word_cp(uint32_t cp)
{
    if (cp >= 0x80u) {
        return true;
    }
    return isalnum((int)cp) || cp == '_';
}

static enum char_class classify_cp(uint32_t cp)
{
    if (is_ascii_space(cp)) {
        return CHAR_SPACE;
    }
    if (is_word_cp(cp)) {
        return CHAR_WORD;
    }
    return CHAR_PUNCT;
}

enum sub_kind {
    SUB_UPPER = 0,
    SUB_LOWER,
    SUB_DIGIT,
    SUB_SEP,
    SUB_SPACE,
    SUB_PUNCT,
};

static enum sub_kind classify_sub(uint32_t cp)
{
    if (is_ascii_space(cp)) {
        return SUB_SPACE;
    }
    if (cp == '_') {
        return SUB_SEP;
    }
    if (cp >= 'A' && cp <= 'Z') {
        return SUB_UPPER;
    }
    if (cp >= 'a' && cp <= 'z') {
        return SUB_LOWER;
    }
    if (cp >= '0' && cp <= '9') {
        return SUB_DIGIT;
    }
    if (cp >= 0x80u) {
        return SUB_LOWER;
    }
    return SUB_PUNCT;
}

/* Tokenizes the next non-space word run starting at or after pos. */
static bool next_word_token(const char *buf, size_t len, size_t pos,
                            size_t *out_s, size_t *out_e)
{
    while (pos < len) {
        size_t clen = 0;
        uint32_t cp = utf8_decode_one(buf, len, pos, &clen);
        if (clen == 0) {
            return false;
        }
        if (classify_cp(cp) != CHAR_SPACE) {
            break;
        }
        pos += clen;
    }
    if (pos >= len) {
        return false;
    }
    size_t start = pos;
    size_t clen = 0;
    uint32_t first = utf8_decode_one(buf, len, pos, &clen);
    enum char_class cls = classify_cp(first);
    pos += clen;
    while (pos < len) {
        uint32_t cp = utf8_decode_one(buf, len, pos, &clen);
        if (clen == 0 || classify_cp(cp) != cls) {
            break;
        }
        pos += clen;
    }
    *out_s = start;
    *out_e = pos;
    return true;
}

static size_t word_prev_start(const char *buf, size_t len, size_t pos)
{
    while (pos > 0) {
        size_t p = utf8_prev_pos(buf, pos);
        uint32_t cp = utf8_decode_one(buf, len, p, NULL);
        if (classify_cp(cp) != CHAR_SPACE) {
            break;
        }
        pos = p;
    }
    if (pos == 0) {
        return 0;
    }
    size_t p = utf8_prev_pos(buf, pos);
    enum char_class cls = classify_cp(utf8_decode_one(buf, len, p, NULL));
    pos = p;
    while (pos > 0) {
        size_t prev = utf8_prev_pos(buf, pos);
        uint32_t cp = utf8_decode_one(buf, len, prev, NULL);
        if (classify_cp(cp) != cls) {
            break;
        }
        pos = prev;
    }
    return pos;
}

static size_t word_prev_end(const char *buf, size_t len, size_t pos)
{
    size_t s = 0, e = 0;
    /* Find the last word token that ends strictly before pos. */
    size_t last_end = 0;
    size_t cur = 0;
    while (cur < pos && next_word_token(buf, len, cur, &s, &e)) {
        if (e < pos) {
            last_end = e;
            cur = e;
        } else {
            break;
        }
    }
    return last_end;
}

static size_t word_next_start(const char *buf, size_t len, size_t pos)
{
    if (pos >= len) {
        return len;
    }
    size_t clen = 0;
    uint32_t cp = utf8_decode_one(buf, len, pos, &clen);
    enum char_class cls = classify_cp(cp);
    if (cls != CHAR_SPACE) {
        while (pos < len) {
            cp = utf8_decode_one(buf, len, pos, &clen);
            if (clen == 0 || classify_cp(cp) != cls) {
                break;
            }
            pos += clen;
        }
    }
    while (pos < len) {
        cp = utf8_decode_one(buf, len, pos, &clen);
        if (clen == 0 || classify_cp(cp) != CHAR_SPACE) {
            break;
        }
        pos += clen;
    }
    return pos;
}

static size_t word_next_end(const char *buf, size_t len, size_t pos)
{
    size_t s = 0, e = 0;
    if (!next_word_token(buf, len, pos, &s, &e)) {
        return len;
    }
    if (e > pos) {
        return e;
    }
    if (next_word_token(buf, len, e, &s, &e)) {
        return e;
    }
    return len;
}

/* Scans one subword token starting at or after pos, skipping spaces and '_'. */
static bool next_subword_token(const char *buf, size_t len, size_t pos,
                               size_t *out_s, size_t *out_e)
{
    while (pos < len) {
        size_t clen = 0;
        uint32_t cp = utf8_decode_one(buf, len, pos, &clen);
        if (clen == 0) {
            return false;
        }
        enum sub_kind k = classify_sub(cp);
        if (k != SUB_SPACE && k != SUB_SEP) {
            break;
        }
        pos += clen;
    }
    if (pos >= len) {
        return false;
    }
    size_t start = pos;
    size_t clen = 0;
    uint32_t first = utf8_decode_one(buf, len, pos, &clen);
    enum sub_kind k = classify_sub(first);
    pos += clen;
    if (k == SUB_PUNCT) {
        while (pos < len) {
            uint32_t cp = utf8_decode_one(buf, len, pos, &clen);
            if (clen == 0 || classify_sub(cp) != SUB_PUNCT) {
                break;
            }
            pos += clen;
        }
    } else if (k == SUB_DIGIT) {
        while (pos < len) {
            uint32_t cp = utf8_decode_one(buf, len, pos, &clen);
            if (clen == 0 || classify_sub(cp) != SUB_DIGIT) {
                break;
            }
            pos += clen;
        }
    } else if (k == SUB_LOWER) {
        while (pos < len) {
            uint32_t cp = utf8_decode_one(buf, len, pos, &clen);
            if (clen == 0 || classify_sub(cp) != SUB_LOWER) {
                break;
            }
            pos += clen;
        }
    } else if (k == SUB_UPPER) {
        size_t uppers = 1;
        size_t prev_pos = pos;
        while (pos < len) {
            uint32_t cp = utf8_decode_one(buf, len, pos, &clen);
            if (clen == 0) {
                break;
            }
            enum sub_kind nk = classify_sub(cp);
            if (nk == SUB_UPPER) {
                prev_pos = pos;
                pos += clen;
                uppers++;
            } else if (nk == SUB_LOWER) {
                if (uppers > 1) {
                    /* Leave the final uppercase letter attached to the
                     * lowercase tail (e.g. HTTPServer -> HTTP + Server). */
                    pos = prev_pos;
                } else {
                    while (pos < len) {
                        uint32_t lc = utf8_decode_one(buf, len, pos, &clen);
                        if (clen == 0 || classify_sub(lc) != SUB_LOWER) {
                            break;
                        }
                        pos += clen;
                    }
                }
                break;
            } else {
                break;
            }
        }
    }
    *out_s = start;
    *out_e = pos;
    return true;
}

static size_t subword_scan_limit(const char *buf, size_t pos, bool backward)
{
    /* Bound token scans to the enclosing line when possible so repeated
     * subword jumps stay fast even on large files. */
    if (backward) {
        size_t p = pos;
        while (p > 0 && buf[p - 1] != '\n') {
            p--;
        }
        return p;
    }
    return pos;
}

static size_t subword_prev_start(const char *buf, size_t len, size_t pos)
{
    while (pos > 0) {
        size_t line_s = subword_scan_limit(buf, pos, true);
        if (line_s == pos) {
            pos--;
            continue;
        }
        size_t last_s = line_s;
        bool found = false;
        size_t cur = line_s;
        size_t s = 0, e = 0;
        while (cur < pos && next_subword_token(buf, len, cur, &s, &e)) {
            if (s < pos) {
                last_s = s;
                found = true;
                cur = e;
            } else {
                break;
            }
        }
        if (found) {
            return last_s;
        }
        pos = line_s;
    }
    return 0;
}

static size_t subword_prev_end(const char *buf, size_t len, size_t pos)
{
    while (pos > 0) {
        size_t line_s = subword_scan_limit(buf, pos, true);
        if (line_s == pos) {
            pos--;
            continue;
        }
        size_t last_e = 0;
        bool found = false;
        size_t cur = line_s;
        size_t s = 0, e = 0;
        while (cur < pos && next_subword_token(buf, len, cur, &s, &e)) {
            if (e < pos) {
                last_e = e;
                found = true;
                cur = e;
            } else {
                break;
            }
        }
        if (found) {
            return last_e;
        }
        pos = line_s;
    }
    return 0;
}

static size_t subword_next_start(const char *buf, size_t len, size_t pos)
{
    size_t s = 0, e = 0;
    size_t cur = subword_scan_limit(buf, pos, true);
    /* Re-tokenize from the line start so acronym splits stay consistent even
     * when pos sits inside an identifier. */
    while (next_subword_token(buf, len, cur, &s, &e)) {
        if (s > pos) {
            return s;
        }
        cur = e;
    }
    return len;
}

static size_t subword_next_end(const char *buf, size_t len, size_t pos)
{
    size_t s = 0, e = 0;
    size_t cur = subword_scan_limit(buf, pos, true);
    while (next_subword_token(buf, len, cur, &s, &e)) {
        if (e > pos) {
            return e;
        }
        cur = e;
    }
    return len;
}

/* --- Movement helpers --- */

static void apply_target(struct wsap_cursor *c, uint64_t target, bool extend)
{
    c->head = target;
    if (!extend) {
        c->anchor = target;
    }
}

void wsap_cursors_move_left(struct wsap_cursors *cursors,
                            const struct editor_document *doc, bool extend)
{
    if (!cursors || !doc) {
        return;
    }
    const struct editor_text *text = editor_document_text(doc);
    for (size_t i = 0; i < cursors->count; i++) {
        struct wsap_cursor *c = &cursors->items[i];
        c->has_preferred_col = false;
        if (!extend && !wsap_cursor_empty(*c)) {
            uint64_t s = wsap_cursor_start(*c);
            c->anchor = s;
            c->head = s;
        } else {
            apply_target(c, text_utf8_prev(text, c->head), extend);
        }
    }
    wsap_cursors_normalize(cursors, doc);
}

void wsap_cursors_move_right(struct wsap_cursors *cursors,
                             const struct editor_document *doc, bool extend)
{
    if (!cursors || !doc) {
        return;
    }
    const struct editor_text *text = editor_document_text(doc);
    for (size_t i = 0; i < cursors->count; i++) {
        struct wsap_cursor *c = &cursors->items[i];
        c->has_preferred_col = false;
        if (!extend && !wsap_cursor_empty(*c)) {
            uint64_t e = wsap_cursor_end(*c);
            c->anchor = e;
            c->head = e;
        } else {
            apply_target(c, text_utf8_next(text, c->head), extend);
        }
    }
    wsap_cursors_normalize(cursors, doc);
}

static void move_vertical(struct wsap_cursors *cursors,
                          const struct editor_document *doc, int64_t delta,
                          bool extend)
{
    if (!cursors || !doc) {
        return;
    }
    const struct editor_text *text = editor_document_text(doc);
    uint32_t line_count = editor_text_line_count(text);
    if (line_count == 0) {
        return;
    }
    for (size_t i = 0; i < cursors->count; i++) {
        struct wsap_cursor *c = &cursors->items[i];
        uint32_t cur_line = 0;
        if (!editor_text_locate(text, c->head, &cur_line, NULL)) {
            continue;
        }
        if (!c->has_preferred_col) {
            c->preferred_col =
                offset_display_col(text, c->head, WSAP_DEFAULT_TAB_SIZE);
            c->has_preferred_col = true;
        }
        int64_t target_line = (int64_t)cur_line + delta;
        if (target_line < 0) {
            target_line = 0;
        } else if (target_line >= (int64_t)line_count) {
            target_line = (int64_t)line_count - 1;
        }
        uint64_t off = line_col_to_offset(text, (uint32_t)target_line,
                                          c->preferred_col,
                                          WSAP_DEFAULT_TAB_SIZE);
        apply_target(c, off, extend);
    }
    wsap_cursors_normalize(cursors, doc);
}

void wsap_cursors_move_up(struct wsap_cursors *cursors,
                          const struct editor_document *doc, bool extend)
{
    move_vertical(cursors, doc, -1, extend);
}

void wsap_cursors_move_down(struct wsap_cursors *cursors,
                            const struct editor_document *doc, bool extend)
{
    move_vertical(cursors, doc, 1, extend);
}

void wsap_cursors_move_page_up(struct wsap_cursors *cursors,
                               const struct editor_document *doc,
                               uint32_t page_lines, bool extend)
{
    uint32_t step = page_lines ? page_lines : 1;
    move_vertical(cursors, doc, -(int64_t)step, extend);
}

void wsap_cursors_move_page_down(struct wsap_cursors *cursors,
                                 const struct editor_document *doc,
                                 uint32_t page_lines, bool extend)
{
    uint32_t step = page_lines ? page_lines : 1;
    move_vertical(cursors, doc, (int64_t)step, extend);
}

void wsap_cursors_move_line_start(struct wsap_cursors *cursors,
                                  const struct editor_document *doc,
                                  bool extend)
{
    if (!cursors || !doc) {
        return;
    }
    const struct editor_text *text = editor_document_text(doc);
    for (size_t i = 0; i < cursors->count; i++) {
        struct wsap_cursor *c = &cursors->items[i];
        c->has_preferred_col = false;
        uint32_t line_idx = 0;
        if (!editor_text_locate(text, c->head, &line_idx, NULL)) {
            continue;
        }
        struct editor_line line;
        char *buf = copy_line_bytes(text, line_idx, &line);
        if (!buf) {
            continue;
        }
        size_t first_nb = 0;
        while (first_nb < line.length &&
               (buf[first_nb] == ' ' || buf[first_nb] == '\t')) {
            first_nb++;
        }
        free(buf);
        uint64_t fn_off = line.start + first_nb;
        uint64_t target = (c->head == fn_off) ? line.start : fn_off;
        apply_target(c, target, extend);
    }
    wsap_cursors_normalize(cursors, doc);
}

void wsap_cursors_move_line_start_hard(struct wsap_cursors *cursors,
                                       const struct editor_document *doc,
                                       bool extend)
{
    if (!cursors || !doc) {
        return;
    }
    const struct editor_text *text = editor_document_text(doc);
    for (size_t i = 0; i < cursors->count; i++) {
        struct wsap_cursor *c = &cursors->items[i];
        c->has_preferred_col = false;
        uint32_t line_idx = 0;
        if (!editor_text_locate(text, c->head, &line_idx, NULL)) {
            continue;
        }
        struct editor_line line;
        if (editor_text_line(text, line_idx, &line)) {
            apply_target(c, line.start, extend);
        }
    }
    wsap_cursors_normalize(cursors, doc);
}

void wsap_cursors_move_line_end(struct wsap_cursors *cursors,
                                const struct editor_document *doc,
                                bool extend)
{
    if (!cursors || !doc) {
        return;
    }
    const struct editor_text *text = editor_document_text(doc);
    for (size_t i = 0; i < cursors->count; i++) {
        struct wsap_cursor *c = &cursors->items[i];
        c->has_preferred_col = false;
        uint32_t line_idx = 0;
        if (!editor_text_locate(text, c->head, &line_idx, NULL)) {
            continue;
        }
        struct editor_line line;
        if (editor_text_line(text, line_idx, &line)) {
            apply_target(c, line.start + line.length, extend);
        }
    }
    wsap_cursors_normalize(cursors, doc);
}

void wsap_cursors_move_doc_start(struct wsap_cursors *cursors,
                                 const struct editor_document *doc,
                                 bool extend)
{
    if (!cursors || !doc) {
        return;
    }
    for (size_t i = 0; i < cursors->count; i++) {
        cursors->items[i].has_preferred_col = false;
        apply_target(&cursors->items[i], 0, extend);
    }
    wsap_cursors_normalize(cursors, doc);
}

void wsap_cursors_move_doc_end(struct wsap_cursors *cursors,
                               const struct editor_document *doc, bool extend)
{
    if (!cursors || !doc) {
        return;
    }
    uint64_t total = editor_text_length(editor_document_text(doc));
    for (size_t i = 0; i < cursors->count; i++) {
        cursors->items[i].has_preferred_col = false;
        apply_target(&cursors->items[i], total, extend);
    }
    wsap_cursors_normalize(cursors, doc);
}

static bool line_is_blank(const struct editor_text *text, uint32_t line_idx)
{
    struct editor_line line;
    char *buf = copy_line_bytes(text, line_idx, &line);
    if (!buf) {
        return true;
    }
    bool blank = true;
    for (size_t i = 0; i < line.length; i++) {
        if (buf[i] != ' ' && buf[i] != '\t' && buf[i] != '\r') {
            blank = false;
            break;
        }
    }
    free(buf);
    return blank;
}

void wsap_cursors_move_paragraph_prev(struct wsap_cursors *cursors,
                                      const struct editor_document *doc,
                                      bool extend)
{
    if (!cursors || !doc) {
        return;
    }
    const struct editor_text *text = editor_document_text(doc);
    for (size_t i = 0; i < cursors->count; i++) {
        struct wsap_cursor *c = &cursors->items[i];
        c->has_preferred_col = false;
        uint32_t line_idx = 0;
        if (!editor_text_locate(text, c->head, &line_idx, NULL)) {
            continue;
        }
        uint32_t l = line_idx;
        if (l > 0) {
            l--;
        }
        while (l > 0 && line_is_blank(text, l)) {
            l--;
        }
        while (l > 0 && !line_is_blank(text, l - 1)) {
            l--;
        }
        struct editor_line line;
        if (editor_text_line(text, l, &line)) {
            apply_target(c, line.start, extend);
        }
    }
    wsap_cursors_normalize(cursors, doc);
}

void wsap_cursors_move_paragraph_next(struct wsap_cursors *cursors,
                                      const struct editor_document *doc,
                                      bool extend)
{
    if (!cursors || !doc) {
        return;
    }
    const struct editor_text *text = editor_document_text(doc);
    uint32_t line_count = editor_text_line_count(text);
    for (size_t i = 0; i < cursors->count; i++) {
        struct wsap_cursor *c = &cursors->items[i];
        c->has_preferred_col = false;
        uint32_t line_idx = 0;
        if (!editor_text_locate(text, c->head, &line_idx, NULL)) {
            continue;
        }
        uint32_t l = line_idx;
        while (l + 1 < line_count && !line_is_blank(text, l)) {
            l++;
        }
        while (l + 1 < line_count && line_is_blank(text, l)) {
            l++;
        }
        struct editor_line line;
        if (editor_text_line(text, l, &line)) {
            apply_target(c, line.start, extend);
        }
    }
    wsap_cursors_normalize(cursors, doc);
}

typedef size_t (*motion_fn)(const char *buf, size_t len, size_t pos);

static void apply_buffer_motion(struct wsap_cursors *cursors,
                                const struct editor_document *doc,
                                motion_fn fn, bool extend)
{
    if (!cursors || !doc) {
        return;
    }
    size_t len = 0;
    char *buf = editor_text_dup(editor_document_text(doc), &len);
    if (!buf) {
        return;
    }
    for (size_t i = 0; i < cursors->count; i++) {
        struct wsap_cursor *c = &cursors->items[i];
        c->has_preferred_col = false;
        size_t pos = c->head <= len ? (size_t)c->head : len;
        size_t target = fn(buf, len, pos);
        apply_target(c, (uint64_t)target, extend);
    }
    free(buf);
    wsap_cursors_normalize(cursors, doc);
}

void wsap_cursors_move_word_prev_start(struct wsap_cursors *cursors,
                                       const struct editor_document *doc,
                                       bool extend)
{
    apply_buffer_motion(cursors, doc, word_prev_start, extend);
}

void wsap_cursors_move_word_prev_end(struct wsap_cursors *cursors,
                                     const struct editor_document *doc,
                                     bool extend)
{
    apply_buffer_motion(cursors, doc, word_prev_end, extend);
}

void wsap_cursors_move_word_next_start(struct wsap_cursors *cursors,
                                       const struct editor_document *doc,
                                       bool extend)
{
    apply_buffer_motion(cursors, doc, word_next_start, extend);
}

void wsap_cursors_move_word_next_end(struct wsap_cursors *cursors,
                                     const struct editor_document *doc,
                                     bool extend)
{
    apply_buffer_motion(cursors, doc, word_next_end, extend);
}

void wsap_cursors_move_subword_prev_start(struct wsap_cursors *cursors,
                                          const struct editor_document *doc,
                                          bool extend)
{
    apply_buffer_motion(cursors, doc, subword_prev_start, extend);
}

void wsap_cursors_move_subword_prev_end(struct wsap_cursors *cursors,
                                        const struct editor_document *doc,
                                        bool extend)
{
    apply_buffer_motion(cursors, doc, subword_prev_end, extend);
}

void wsap_cursors_move_subword_next_start(struct wsap_cursors *cursors,
                                          const struct editor_document *doc,
                                          bool extend)
{
    apply_buffer_motion(cursors, doc, subword_next_start, extend);
}

void wsap_cursors_move_subword_next_end(struct wsap_cursors *cursors,
                                        const struct editor_document *doc,
                                        bool extend)
{
    apply_buffer_motion(cursors, doc, subword_next_end, extend);
}

static bool is_open_bracket(char c)
{
    return c == '(' || c == '[' || c == '{';
}

static bool is_close_bracket(char c)
{
    return c == ')' || c == ']' || c == '}';
}

static char matching_bracket(char c)
{
    switch (c) {
    case '(':
        return ')';
    case ')':
        return '(';
    case '[':
        return ']';
    case ']':
        return '[';
    case '{':
        return '}';
    case '}':
        return '{';
    default:
        return '\0';
    }
}

/* Marks code bytes that lie outside quoted strings and line/block comments. */
static unsigned char *build_code_mask(const char *buf, size_t len)
{
    unsigned char *mask = malloc(len ? len : 1);
    if (!mask) {
        return NULL;
    }
    memset(mask, 1, len);
    bool in_line_cmt = false;
    bool in_block_cmt = false;
    char quote = 0;
    for (size_t i = 0; i < len; i++) {
        char c = buf[i];
        char next = (i + 1 < len) ? buf[i + 1] : '\0';
        if (in_line_cmt) {
            mask[i] = 0;
            if (c == '\n') {
                in_line_cmt = false;
            }
            continue;
        }
        if (in_block_cmt) {
            mask[i] = 0;
            if (c == '*' && next == '/') {
                mask[i + 1] = 0;
                i++;
                in_block_cmt = false;
            }
            continue;
        }
        if (quote != 0) {
            mask[i] = 0;
            if (c == '\\' && i + 1 < len) {
                mask[i + 1] = 0;
                i++;
            } else if (c == quote) {
                quote = 0;
            }
            continue;
        }
        if (c == '/' && next == '/') {
            mask[i] = 0;
            mask[i + 1] = 0;
            i++;
            in_line_cmt = true;
            continue;
        }
        if (c == '/' && next == '*') {
            mask[i] = 0;
            mask[i + 1] = 0;
            i++;
            in_block_cmt = true;
            continue;
        }
        if (c == '"' || c == '\'') {
            mask[i] = 0;
            quote = c;
        }
    }
    return mask;
}

static bool find_pair_from(const char *buf, const unsigned char *mask,
                           size_t len, size_t pos, size_t *out_match)
{
    if (pos >= len || !mask[pos]) {
        return false;
    }
    char c = buf[pos];
    if (is_open_bracket(c)) {
        char target = matching_bracket(c);
        size_t depth = 1;
        for (size_t i = pos + 1; i < len; i++) {
            if (!mask[i]) {
                continue;
            }
            if (buf[i] == c) {
                depth++;
            } else if (buf[i] == target) {
                depth--;
                if (depth == 0) {
                    *out_match = i;
                    return true;
                }
            }
        }
        return false;
    }
    if (is_close_bracket(c)) {
        char target = matching_bracket(c);
        size_t depth = 1;
        for (size_t i = pos; i > 0; i--) {
            size_t idx = i - 1;
            if (!mask[idx]) {
                continue;
            }
            if (buf[idx] == c) {
                depth++;
            } else if (buf[idx] == target) {
                depth--;
                if (depth == 0) {
                    *out_match = idx;
                    return true;
                }
            }
        }
        return false;
    }
    return false;
}

void wsap_cursors_move_enclosing_bracket(struct wsap_cursors *cursors,
                                         const struct editor_document *doc,
                                         bool extend)
{
    if (!cursors || !doc) {
        return;
    }
    size_t len = 0;
    char *buf = editor_text_dup(editor_document_text(doc), &len);
    if (!buf) {
        return;
    }
    unsigned char *mask = build_code_mask(buf, len);
    if (!mask) {
        free(buf);
        return;
    }
    for (size_t i = 0; i < cursors->count; i++) {
        struct wsap_cursor *c = &cursors->items[i];
        c->has_preferred_col = false;
        size_t pos = c->head <= len ? (size_t)c->head : len;
        size_t match = 0;
        if (pos < len && mask[pos] &&
            (is_open_bracket(buf[pos]) || is_close_bracket(buf[pos])) &&
            find_pair_from(buf, mask, len, pos, &match)) {
            apply_target(c, (uint64_t)match, extend);
            continue;
        }
        /* Scan backward for the nearest unmatched opening bracket. */
        size_t stack_depth[3] = {0, 0, 0};
        for (size_t k = pos; k > 0; k--) {
            size_t idx = k - 1;
            if (!mask[idx]) {
                continue;
            }
            char ch = buf[idx];
            int kind = -1;
            bool opening = false;
            if (ch == '(') { kind = 0; opening = true; }
            else if (ch == ')') { kind = 0; }
            else if (ch == '[') { kind = 1; opening = true; }
            else if (ch == ']') { kind = 1; }
            else if (ch == '{') { kind = 2; opening = true; }
            else if (ch == '}') { kind = 2; }
            if (kind < 0) {
                continue;
            }
            if (!opening) {
                stack_depth[kind]++;
            } else if (stack_depth[kind] > 0) {
                stack_depth[kind]--;
            } else {
                apply_target(c, (uint64_t)idx, extend);
                break;
            }
        }
    }
    free(mask);
    free(buf);
    wsap_cursors_normalize(cursors, doc);
}

bool wsap_cursors_add_above(struct wsap_cursors *cursors,
                            const struct editor_document *doc)
{
    if (!cursors || !doc || cursors->count == 0) {
        return false;
    }
    const struct editor_text *text = editor_document_text(doc);
    struct wsap_cursor *top = &cursors->items[0];
    uint32_t line_idx = 0;
    if (!editor_text_locate(text, top->head, &line_idx, NULL) || line_idx == 0) {
        return false;
    }
    uint64_t pref = top->has_preferred_col
                        ? top->preferred_col
                        : offset_display_col(text, top->head, WSAP_DEFAULT_TAB_SIZE);
    top->preferred_col = pref;
    top->has_preferred_col = true;
    uint64_t off = line_col_to_offset(text, line_idx - 1, pref, WSAP_DEFAULT_TAB_SIZE);
    struct wsap_cursor added = {off, off, pref, true};
    return wsap_cursors_add(cursors, added, doc);
}

bool wsap_cursors_add_below(struct wsap_cursors *cursors,
                            const struct editor_document *doc)
{
    if (!cursors || !doc || cursors->count == 0) {
        return false;
    }
    const struct editor_text *text = editor_document_text(doc);
    uint32_t line_count = editor_text_line_count(text);
    struct wsap_cursor *bot = &cursors->items[cursors->count - 1];
    uint32_t line_idx = 0;
    if (!editor_text_locate(text, bot->head, &line_idx, NULL) ||
        line_idx + 1 >= line_count) {
        return false;
    }
    uint64_t pref = bot->has_preferred_col
                        ? bot->preferred_col
                        : offset_display_col(text, bot->head, WSAP_DEFAULT_TAB_SIZE);
    bot->preferred_col = pref;
    bot->has_preferred_col = true;
    uint64_t off = line_col_to_offset(text, line_idx + 1, pref, WSAP_DEFAULT_TAB_SIZE);
    struct wsap_cursor added = {off, off, pref, true};
    return wsap_cursors_add(cursors, added, doc);
}

void wsap_cursors_select_line(struct wsap_cursors *cursors,
                              const struct editor_document *doc)
{
    if (!cursors || !doc) {
        return;
    }
    const struct editor_text *text = editor_document_text(doc);
    for (size_t i = 0; i < cursors->count; i++) {
        struct wsap_cursor *c = &cursors->items[i];
        uint64_t s = wsap_cursor_start(*c);
        uint64_t e = wsap_cursor_end(*c);
        uint32_t l0 = 0, l1 = 0;
        if (!editor_text_locate(text, s, &l0, NULL) ||
            !editor_text_locate(text, e, &l1, NULL)) {
            continue;
        }
        struct editor_line line0, line1;
        if (!editor_text_line(text, l0, &line0) ||
            !editor_text_line(text, l1, &line1)) {
            continue;
        }
        c->anchor = line0.start;
        c->head = line1.end;
        c->has_preferred_col = false;
    }
    wsap_cursors_normalize(cursors, doc);
}

void wsap_cursors_select_all(struct wsap_cursors *cursors,
                             const struct editor_document *doc)
{
    if (!cursors || !doc) {
        return;
    }
    uint64_t total = editor_text_length(editor_document_text(doc));
    wsap_cursors_set(cursors, 0, total);
}

void wsap_cursors_collapse_to_primary(struct wsap_cursors *cursors)
{
    if (!cursors || cursors->count == 0) {
        return;
    }
    struct wsap_cursor p = *wsap_cursors_primary_const(cursors);
    cursors->items[0] = p;
    cursors->count = 1;
    cursors->primary = 0;
}

static unsigned char ascii_fold(unsigned char c, bool case_sensitive)
{
    if (case_sensitive) {
        return c;
    }
    return (unsigned char)tolower(c);
}

static bool match_at(const char *hay, size_t hay_len, size_t pos,
                     const char *needle, size_t needle_len, bool case_sensitive)
{
    if (needle_len == 0 || pos + needle_len > hay_len) {
        return false;
    }
    for (size_t i = 0; i < needle_len; i++) {
        if (ascii_fold((unsigned char)hay[pos + i], case_sensitive) !=
            ascii_fold((unsigned char)needle[i], case_sensitive)) {
            return false;
        }
    }
    return true;
}

static bool word_bounds_at(const char *buf, size_t len, size_t pos,
                           size_t *out_s, size_t *out_e)
{
    if (len == 0) {
        return false;
    }
    size_t p = pos < len ? pos : len - 1;
    size_t clen = 0;
    uint32_t cp = utf8_decode_one(buf, len, p, &clen);
    if (!is_word_cp(cp)) {
        if (pos == 0) {
            return false;
        }
        p = utf8_prev_pos(buf, pos);
        cp = utf8_decode_one(buf, len, p, &clen);
        if (!is_word_cp(cp)) {
            return false;
        }
    }
    size_t s = p;
    while (s > 0) {
        size_t prev = utf8_prev_pos(buf, s);
        if (!is_word_cp(utf8_decode_one(buf, len, prev, NULL))) {
            break;
        }
        s = prev;
    }
    size_t e = p + clen;
    while (e < len) {
        size_t nlen = 0;
        if (!is_word_cp(utf8_decode_one(buf, len, e, &nlen))) {
            break;
        }
        e += nlen;
    }
    *out_s = s;
    *out_e = e;
    return e > s;
}

static bool select_match_step(struct wsap_cursors *cursors,
                              const struct editor_document *doc, bool forward,
                              bool case_sensitive)
{
    if (!cursors || !doc || cursors->count == 0) {
        return false;
    }
    size_t len = 0;
    char *buf = editor_text_dup(editor_document_text(doc), &len);
    if (!buf) {
        return false;
    }
    struct wsap_cursor *p = wsap_cursors_primary(cursors);
    if (wsap_cursor_empty(*p)) {
        size_t ws = 0, we = 0;
        bool ok = word_bounds_at(buf, len, (size_t)p->head, &ws, &we);
        free(buf);
        if (!ok) {
            return false;
        }
        p->anchor = ws;
        p->head = we;
        p->has_preferred_col = false;
        wsap_cursors_normalize(cursors, doc);
        return true;
    }
    size_t ns = (size_t)wsap_cursor_start(*p);
    size_t ne = (size_t)wsap_cursor_end(*p);
    size_t nlen = ne - ns;
    const char *needle = buf + ns;

    bool found = false;
    size_t hit_s = 0;
    if (forward) {
        size_t start_from = (size_t)wsap_cursor_end(cursors->items[cursors->count - 1]);
        for (size_t pass = 0; pass < 2 && !found; pass++) {
            size_t begin = pass == 0 ? start_from : 0;
            size_t limit = pass == 0 ? len : start_from;
            for (size_t pos = begin; pos + nlen <= limit; pos++) {
                if (match_at(buf, len, pos, needle, nlen, case_sensitive)) {
                    bool already = false;
                    for (size_t k = 0; k < cursors->count; k++) {
                        if (wsap_cursor_start(cursors->items[k]) == pos &&
                            wsap_cursor_end(cursors->items[k]) == pos + nlen) {
                            already = true;
                            break;
                        }
                    }
                    if (!already) {
                        hit_s = pos;
                        found = true;
                        break;
                    }
                }
            }
        }
    } else {
        size_t start_from = (size_t)wsap_cursor_start(cursors->items[0]);
        for (size_t pass = 0; pass < 2 && !found; pass++) {
            size_t high = pass == 0 ? start_from : len;
            size_t low = pass == 0 ? 0 : start_from;
            if (high < nlen) {
                continue;
            }
            for (size_t pos = high - nlen + 1; pos > low; pos--) {
                size_t idx = pos - 1;
                if (idx + nlen <= high &&
                    match_at(buf, len, idx, needle, nlen, case_sensitive)) {
                    bool already = false;
                    for (size_t k = 0; k < cursors->count; k++) {
                        if (wsap_cursor_start(cursors->items[k]) == idx &&
                            wsap_cursor_end(cursors->items[k]) == idx + nlen) {
                            already = true;
                            break;
                        }
                    }
                    if (!already) {
                        hit_s = idx;
                        found = true;
                        break;
                    }
                }
            }
        }
    }
    free(buf);
    if (!found) {
        return false;
    }
    struct wsap_cursor added = {hit_s, hit_s + nlen, 0, false};
    return wsap_cursors_add(cursors, added, doc);
}

bool wsap_cursors_select_next_match(struct wsap_cursors *cursors,
                                    const struct editor_document *doc,
                                    bool case_sensitive)
{
    return select_match_step(cursors, doc, true, case_sensitive);
}

bool wsap_cursors_select_prev_match(struct wsap_cursors *cursors,
                                    const struct editor_document *doc,
                                    bool case_sensitive)
{
    return select_match_step(cursors, doc, false, case_sensitive);
}

size_t wsap_cursors_select_all_matches(struct wsap_cursors *cursors,
                                       const struct editor_document *doc,
                                       bool case_sensitive)
{
    if (!cursors || !doc || cursors->count == 0) {
        return 0;
    }
    size_t len = 0;
    char *buf = editor_text_dup(editor_document_text(doc), &len);
    if (!buf) {
        return 0;
    }
    const struct wsap_cursor *p = wsap_cursors_primary_const(cursors);
    size_t ns = 0, ne = 0;
    if (wsap_cursor_empty(*p)) {
        if (!word_bounds_at(buf, len, (size_t)p->head, &ns, &ne)) {
            free(buf);
            return 0;
        }
    } else {
        ns = (size_t)wsap_cursor_start(*p);
        ne = (size_t)wsap_cursor_end(*p);
    }
    size_t nlen = ne - ns;
    char *needle = malloc(nlen + 1);
    if (!needle) {
        free(buf);
        return 0;
    }
    memcpy(needle, buf + ns, nlen);
    needle[nlen] = '\0';

    struct wsap_cursor *matches = NULL;
    size_t mcount = 0, mcap = 0;
    size_t primary_idx = 0;
    size_t pos = 0;
    while (pos + nlen <= len) {
        if (match_at(buf, len, pos, needle, nlen, case_sensitive)) {
            if (!grow_array((void **)&matches, &mcap, mcount + 1,
                            sizeof(*matches))) {
                break;
            }
            if (pos == ns) {
                primary_idx = mcount;
            }
            matches[mcount++] = (struct wsap_cursor){pos, pos + nlen, 0, false};
            pos += nlen;
        } else {
            pos++;
        }
    }
    free(needle);
    free(buf);
    if (mcount == 0) {
        free(matches);
        return 0;
    }
    free(cursors->items);
    cursors->items = matches;
    cursors->count = mcount;
    cursors->capacity = mcap;
    cursors->primary = primary_idx;
    wsap_cursors_normalize(cursors, doc);
    return mcount;
}

/* --- Multi-cursor edit helpers --- */

static void shift_cursors_after(struct wsap_cursors *cursors, size_t start_idx,
                                uint64_t ins_len, uint64_t remove)
{
    for (size_t j = start_idx; j < cursors->count; j++) {
        if (ins_len >= remove) {
            uint64_t add = ins_len - remove;
            cursors->items[j].anchor += add;
            cursors->items[j].head += add;
        } else {
            uint64_t sub = remove - ins_len;
            cursors->items[j].anchor =
                cursors->items[j].anchor > sub ? cursors->items[j].anchor - sub : 0;
            cursors->items[j].head =
                cursors->items[j].head > sub ? cursors->items[j].head - sub : 0;
        }
    }
}

static bool apply_cursor_replace(struct wsap_cursors *cursors,
                                 struct editor_document *doc, size_t idx,
                                 uint64_t del_start, uint64_t del_end,
                                 const char *ins, size_t ins_len,
                                 uint64_t new_anchor, uint64_t new_head)
{
    uint64_t remove = del_end - del_start;
    if (remove == 0 && ins_len == 0) {
        cursors->items[idx].anchor = new_anchor;
        cursors->items[idx].head = new_head;
        cursors->items[idx].has_preferred_col = false;
        return true;
    }
    if (!editor_document_replace(doc, del_start, remove, ins ? ins : "",
                                 ins_len)) {
        return false;
    }
    cursors->items[idx].anchor = new_anchor;
    cursors->items[idx].head = new_head;
    cursors->items[idx].has_preferred_col = false;
    shift_cursors_after(cursors, idx + 1, ins_len, remove);
    return true;
}

bool wsap_edit_try_wrap(struct wsap_cursors *cursors, struct editor_document *doc,
                        uint32_t typed)
{
    char open, close;
    if (!cursors || !doc || typed > 0x7f ||
        !editor_delimiter_pair((char)typed, &open, &close)) return false;
    for (size_t i = 0; i < cursors->count; ++i) {
        if (wsap_cursor_empty(cursors->items[i])) continue;
        /* Even on failure, never fall through to replacing selected text. */
        wsap_edit_wrap_selections(cursors->items, cursors->count, doc, open, close);
        return true;
    }
    return false;
}

bool wsap_edit_wrap_selections(struct wsap_cursor *items, size_t count,
                               struct editor_document *doc, char open, char close)
{
    struct editor_replacement single[2];
    if (!items || !count || count > SIZE_MAX / sizeof(single)) return false;
    struct editor_replacement *edits = count == 1u ? single : malloc(count * sizeof(single));
    if (!edits) return false;
    for (size_t i = 0; i < count; ++i) {
        edits[2 * i] = (struct editor_replacement){wsap_cursor_start(items[i]), 0, &open, 1};
        edits[2 * i + 1] = (struct editor_replacement){wsap_cursor_end(items[i]), 0, &close, 1};
    }
    bool ok = editor_document_replace_many(doc, edits, 2 * count);
    if (edits != single) free(edits);
    if (!ok) return false;

    for (size_t i = 0; i < count; ++i) {
        /* Both delimiters of each earlier range, then our opening one. */
        items[i].anchor += 2 * i + 1;
        items[i].head += 2 * i + 1;
        items[i].has_preferred_col = false;
    }
    return true;
}

bool wsap_edit_insert(struct wsap_cursors *cursors,
                      struct editor_document *doc, const char *utf8,
                      size_t len)
{
    if (!cursors || !doc) {
        return false;
    }
    if (!utf8 && len > 0) {
        return false;
    }
    if (cursors->count > 1) {
        editor_document_break_undo(doc);
    }
    bool ok = true;
    for (size_t i = cursors->count; i > 0; i--) {
        size_t idx = i - 1;
        uint64_t s = wsap_cursor_start(cursors->items[idx]);
        uint64_t e = wsap_cursor_end(cursors->items[idx]);
        if (!apply_cursor_replace(cursors, doc, idx, s, e, utf8, len,
                                  s + len, s + len)) {
            ok = false;
            break;
        }
    }
    if (cursors->count > 1) {
        editor_document_break_undo(doc);
    }
    wsap_cursors_normalize(cursors, doc);
    return ok;
}

bool wsap_edit_backspace(struct wsap_cursors *cursors,
                         struct editor_document *doc)
{
    if (!cursors || !doc) {
        return false;
    }
    const struct editor_text *text = editor_document_text(doc);
    if (cursors->count > 1) {
        editor_document_break_undo(doc);
    }
    bool ok = true;
    for (size_t i = cursors->count; i > 0; i--) {
        size_t idx = i - 1;
        uint64_t s = wsap_cursor_start(cursors->items[idx]);
        uint64_t e = wsap_cursor_end(cursors->items[idx]);
        if (s == e) {
            s = text_utf8_prev(text, s);
        }
        if (!apply_cursor_replace(cursors, doc, idx, s, e, "", 0, s, s)) {
            ok = false;
            break;
        }
    }
    wsap_cursors_normalize(cursors, doc);
    return ok;
}

bool wsap_edit_delete(struct wsap_cursors *cursors,
                      struct editor_document *doc)
{
    if (!cursors || !doc) {
        return false;
    }
    const struct editor_text *text = editor_document_text(doc);
    if (cursors->count > 1) {
        editor_document_break_undo(doc);
    }
    bool ok = true;
    for (size_t i = cursors->count; i > 0; i--) {
        size_t idx = i - 1;
        uint64_t s = wsap_cursor_start(cursors->items[idx]);
        uint64_t e = wsap_cursor_end(cursors->items[idx]);
        if (s == e) {
            e = text_utf8_next(text, e);
        }
        if (!apply_cursor_replace(cursors, doc, idx, s, e, "", 0, s, s)) {
            ok = false;
            break;
        }
    }
    wsap_cursors_normalize(cursors, doc);
    return ok;
}

static bool edit_delete_motion(struct wsap_cursors *cursors,
                               struct editor_document *doc, motion_fn fn,
                               bool backward)
{
    if (!cursors || !doc) {
        return false;
    }
    size_t len = 0;
    char *buf = editor_text_dup(editor_document_text(doc), &len);
    if (!buf) {
        return false;
    }
    editor_document_break_undo(doc);
    bool ok = true;
    for (size_t i = cursors->count; i > 0; i--) {
        size_t idx = i - 1;
        uint64_t s = wsap_cursor_start(cursors->items[idx]);
        uint64_t e = wsap_cursor_end(cursors->items[idx]);
        if (s == e) {
            size_t pos = s <= len ? (size_t)s : len;
            size_t target = fn(buf, len, pos);
            if (backward) {
                s = target;
            } else {
                e = target;
            }
        }
        if (!apply_cursor_replace(cursors, doc, idx, s, e, "", 0, s, s)) {
            ok = false;
            break;
        }
    }
    free(buf);
    wsap_cursors_normalize(cursors, doc);
    return ok;
}

bool wsap_edit_delete_word_prev(struct wsap_cursors *cursors,
                                struct editor_document *doc)
{
    return edit_delete_motion(cursors, doc, word_prev_start, true);
}

bool wsap_edit_delete_word_next(struct wsap_cursors *cursors,
                                struct editor_document *doc)
{
    return edit_delete_motion(cursors, doc, word_next_end, false);
}

bool wsap_edit_delete_subword_prev(struct wsap_cursors *cursors,
                                   struct editor_document *doc)
{
    return edit_delete_motion(cursors, doc, subword_prev_start, true);
}

bool wsap_edit_delete_subword_next(struct wsap_cursors *cursors,
                                   struct editor_document *doc)
{
    return edit_delete_motion(cursors, doc, subword_next_end, false);
}

bool wsap_edit_delete_to_line_start(struct wsap_cursors *cursors,
                                    struct editor_document *doc)
{
    if (!cursors || !doc) {
        return false;
    }
    const struct editor_text *text = editor_document_text(doc);
    editor_document_break_undo(doc);
    bool ok = true;
    for (size_t i = cursors->count; i > 0; i--) {
        size_t idx = i - 1;
        uint64_t s = wsap_cursor_start(cursors->items[idx]);
        uint64_t e = wsap_cursor_end(cursors->items[idx]);
        if (s == e) {
            uint32_t l = 0;
            struct editor_line line;
            if (editor_text_locate(text, s, &l, NULL) &&
                editor_text_line(text, l, &line)) {
                s = line.start;
            }
        }
        if (!apply_cursor_replace(cursors, doc, idx, s, e, "", 0, s, s)) {
            ok = false;
            break;
        }
    }
    wsap_cursors_normalize(cursors, doc);
    return ok;
}

static bool delete_to_line_end_impl(struct wsap_cursors *cursors,
                                    struct editor_document *doc,
                                    struct wsap_kill_ring *ring)
{
    if (!cursors || !doc) {
        return false;
    }
    const struct editor_text *text = editor_document_text(doc);
    editor_document_break_undo(doc);
    char *killed = NULL;
    size_t killed_len = 0;
    bool ok = true;
    for (size_t i = cursors->count; i > 0; i--) {
        size_t idx = i - 1;
        uint64_t s = wsap_cursor_start(cursors->items[idx]);
        uint64_t e = wsap_cursor_end(cursors->items[idx]);
        if (s == e) {
            uint32_t l = 0;
            struct editor_line line;
            if (editor_text_locate(text, s, &l, NULL) &&
                editor_text_line(text, l, &line)) {
                uint64_t line_content_end = line.start + line.length;
                e = (s < line_content_end) ? line_content_end : line.end;
            }
        }
        if (ring && idx == cursors->primary && e > s) {
            killed_len = (size_t)(e - s);
            killed = malloc(killed_len + 1);
            if (!killed) {
                ok = false;
                break;
            }
            editor_text_copy(text, s, e - s, killed);
            killed[killed_len] = '\0';
        }
        if (!apply_cursor_replace(cursors, doc, idx, s, e, "", 0, s, s)) {
            ok = false;
            break;
        }
    }
    if (ok && ring && killed && killed_len > 0) {
        ok = wsap_kill_ring_push(ring, killed, killed_len);
    }
    free(killed);
    wsap_cursors_normalize(cursors, doc);
    return ok;
}

bool wsap_edit_delete_to_line_end(struct wsap_cursors *cursors,
                                  struct editor_document *doc)
{
    return delete_to_line_end_impl(cursors, doc, NULL);
}

/* --- Line-span grouping for line-oriented edits --- */

struct line_span {
    uint32_t start_line;
    uint32_t end_line;
};

static struct line_span *collect_line_spans(const struct wsap_cursors *cursors,
                                            const struct editor_text *text,
                                            size_t *out_count)
{
    struct line_span *spans = malloc(cursors->count * sizeof(*spans));
    if (!spans) {
        return NULL;
    }
    size_t count = 0;
    for (size_t i = 0; i < cursors->count; i++) {
        uint64_t s = wsap_cursor_start(cursors->items[i]);
        uint64_t e = wsap_cursor_end(cursors->items[i]);
        uint32_t l0 = 0, l1 = 0;
        if (!editor_text_locate(text, s, &l0, NULL) ||
            !editor_text_locate(text, e, &l1, NULL)) {
            continue;
        }
        /* A selection ending right at column 0 of the next line covers only
         * the preceding line(s). */
        if (e > s && l1 > l0) {
            struct editor_line end_line;
            if (editor_text_line(text, l1, &end_line) && e == end_line.start) {
                l1--;
            }
        }
        if (count > 0 && l0 <= spans[count - 1].end_line + 1) {
            if (l1 > spans[count - 1].end_line) {
                spans[count - 1].end_line = l1;
            }
        } else {
            spans[count++] = (struct line_span){l0, l1};
        }
    }
    *out_count = count;
    return spans;
}

struct cursor_lc {
    uint32_t anchor_line;
    uint64_t anchor_col;
    uint32_t head_line;
    uint64_t head_col;
};

static struct cursor_lc *save_cursor_lc(const struct wsap_cursors *cursors,
                                        const struct editor_text *text)
{
    struct cursor_lc *saved = malloc(cursors->count * sizeof(*saved));
    if (!saved) {
        return NULL;
    }
    for (size_t i = 0; i < cursors->count; i++) {
        editor_text_locate(text, cursors->items[i].anchor,
                           &saved[i].anchor_line, &saved[i].anchor_col);
        editor_text_locate(text, cursors->items[i].head,
                           &saved[i].head_line, &saved[i].head_col);
    }
    return saved;
}

static void restore_cursor_lc(struct wsap_cursors *cursors,
                              const struct editor_text *text,
                              const struct cursor_lc *saved)
{
    uint32_t line_count = editor_text_line_count(text);
    if (line_count == 0) {
        return;
    }
    for (size_t i = 0; i < cursors->count; i++) {
        uint32_t al = saved[i].anchor_line < line_count
                          ? saved[i].anchor_line
                          : line_count - 1;
        uint32_t hl = saved[i].head_line < line_count
                          ? saved[i].head_line
                          : line_count - 1;
        struct editor_line la, lh;
        editor_text_line(text, al, &la);
        editor_text_line(text, hl, &lh);
        uint64_t ac = u64_min(saved[i].anchor_col, la.length);
        uint64_t hc = u64_min(saved[i].head_col, lh.length);
        cursors->items[i].anchor = la.start + ac;
        cursors->items[i].head = lh.start + hc;
        cursors->items[i].has_preferred_col = false;
    }
}

bool wsap_edit_delete_line(struct wsap_cursors *cursors,
                           struct editor_document *doc)
{
    if (!cursors || !doc) {
        return false;
    }
    const struct editor_text *text = editor_document_text(doc);
    size_t span_count = 0;
    struct line_span *spans = collect_line_spans(cursors, text, &span_count);
    struct cursor_lc *saved = save_cursor_lc(cursors, text);
    if (!spans || !saved) {
        free(spans);
        free(saved);
        return false;
    }
    editor_document_break_undo(doc);
    bool ok = true;
    for (size_t i = span_count; i > 0; i--) {
        struct line_span sp = spans[i - 1];
        struct editor_line first, last;
        if (!editor_text_line(text, sp.start_line, &first) ||
            !editor_text_line(text, sp.end_line, &last)) {
            continue;
        }
        uint64_t del_s = first.start;
        uint64_t del_e = last.end;
        uint32_t line_count = editor_text_line_count(text);
        /* When deleting the final line without a trailing newline, also remove
         * the previous line's terminator so no dangling blank line remains. */
        if (sp.end_line + 1 == line_count && sp.start_line > 0 &&
            last.end == last.start + last.length) {
            struct editor_line prev;
            if (editor_text_line(text, sp.start_line - 1, &prev)) {
                del_s = prev.start + prev.length;
            }
        }
        if (!editor_document_delete(doc, del_s, del_e - del_s)) {
            ok = false;
            break;
        }
        uint32_t removed = sp.end_line - sp.start_line + 1;
        for (size_t c = 0; c < cursors->count; c++) {
            if (saved[c].anchor_line >= sp.start_line &&
                saved[c].anchor_line <= sp.end_line) {
                saved[c].anchor_line = sp.start_line;
                saved[c].anchor_col = 0;
            } else if (saved[c].anchor_line > sp.end_line) {
                saved[c].anchor_line -= removed;
            }
            if (saved[c].head_line >= sp.start_line &&
                saved[c].head_line <= sp.end_line) {
                saved[c].head_line = sp.start_line;
                saved[c].head_col = 0;
            } else if (saved[c].head_line > sp.end_line) {
                saved[c].head_line -= removed;
            }
        }
    }
    if (ok) {
        restore_cursor_lc(cursors, text, saved);
    }
    free(spans);
    free(saved);
    wsap_cursors_normalize(cursors, doc);
    return ok;
}

static bool is_blank(char c)
{
    return c == ' ' || c == '\t';
}

static size_t blanks_of(const char *line, size_t length)
{
    size_t count = 0;
    while (count < length && is_blank(line[count])) count++;
    return count;
}

/* Finds the nearest line above row that has code and less than limit bytes of
 * indentation. With end, finds the line that starts the block that end ends
 * instead. Returns a copy that the caller frees, or NULL. */
static char *line_around(const struct editor_text *text, uint32_t row, size_t limit, const char *end,
                         const struct editor_language *language, size_t *length)
{
    while (row-- > 0 && limit > 0) {
        struct editor_line line;
        char *bytes = copy_line_bytes(text, row, &line);
        if (!bytes) return NULL;
        *length = (size_t)line.length;
        size_t blanks = blanks_of(bytes, *length);
        if (blanks < limit && editor_has_code(bytes, *length, language)) {
            if (!end || editor_starts_block(bytes, *length, end, strlen(end), language)) return bytes;
            /* This line is inside the block too, so the block starts further to the left. */
            limit = blanks;
        }
        free(bytes);
    }
    return NULL;
}

/* Replaces the item at idx with a new line. */
static bool insert_newline(struct wsap_cursors *cursors, struct editor_document *doc, size_t idx,
                           const struct editor_language *language, enum wsap_newline where)
{
    const struct editor_text *text = editor_document_text(doc);
    uint64_t start = wsap_cursor_start(cursors->items[idx]);
    uint64_t end = wsap_cursor_end(cursors->items[idx]);
    struct editor_line line, last;
    uint32_t row = 0, last_row = 0;
    if (!editor_text_locate(text, where == WSAP_NEWLINE_BELOW ? end : start, &row, NULL) ||
        !editor_text_locate(text, end, &last_row, NULL)) return false;
    char *before = copy_line_bytes(text, row, &line);
    char *after = copy_line_bytes(text, last_row, &last);
    if (!before || !after) {
        free(before);
        free(after);
        return false;
    }
    size_t length = (size_t)line.length, first = blanks_of(before, length);
    size_t column = where == WSAP_NEWLINE_HERE ? (size_t)u64_min(start - line.start, length) : length;
    enum editor_indent_step step = editor_indent_step(before, column, language);
    bool deeper = step == EDITOR_INDENT_MORE, split = false;
    size_t next = (size_t)u64_min(end - last.start, last.length);
    if (where == WSAP_NEWLINE_HERE) {
        /* Blanks at the break would add to the indentation of the text after it. */
        size_t opening = column;
        while (column > first && next < last.length && is_blank(after[next])) next++;
        while (opening > first && is_blank(before[opening - 1])) opening--;
        split = deeper && next < last.length && opening && strchr("([{", before[opening - 1]) &&
                after[next] == editor_bracket_close(editor_bracket_kind(before[opening - 1]));
        if (split) start = line.start + opening;
        if (column > first) end = last.start + next;
    } else {
        start = end = line.start + (where == WSAP_NEWLINE_BELOW ? length : 0);
        next = (size_t)last.length;
    }

    /* The new line starts with these bytes of a line, and one level if it is deeper. */
    const char *base = before;
    size_t base_len = column < first ? column : first, own_len = base_len;
    char *around = NULL;
    if (where == WSAP_NEWLINE_ABOVE) {
        /* The line above the end of a block belongs to the block. */
        deeper = (first < length && strchr(")]}", before[first])) || editor_ends_block(before, length, language);
    } else if (step == EDITOR_INDENT_LESS || step == EDITOR_INDENT_PATTERN) {
        size_t around_len = 0;
        around = line_around(text, row, first, NULL, language, &around_len);
        bool in_case = around && editor_starts_block(around, around_len, "esac", 4, language);
        deeper = in_case && step == EDITOR_INDENT_PATTERN;
        if (around && !in_case && step == EDITOR_INDENT_LESS && next == last.length) {
            base = around;
            base_len = blanks_of(around, around_len);
        }
    }
    const char *unit = deeper && language && language->indent ? language->indent : "";

    size_t eol_len = 0, unit_len = strlen(unit), used = 0;
    const char *eol = doc_eol(doc, &eol_len);
    char *ins = malloc(2 * eol_len + base_len + unit_len + own_len + 1);
    bool ok = ins != NULL;
    if (ok) {
        if (where != WSAP_NEWLINE_ABOVE) {
            memcpy(ins, eol, eol_len);
            used = eol_len;
        }
        memcpy(ins + used, base, base_len);
        memcpy(ins + used + base_len, unit, unit_len);
        used += base_len + unit_len;
        uint64_t caret = start + used;
        if (where == WSAP_NEWLINE_ABOVE || split) {
            memcpy(ins + used, eol, eol_len);
            used += eol_len;
        }
        if (split) {
            memcpy(ins + used, before, own_len);
            used += own_len;
        }
        ok = apply_cursor_replace(cursors, doc, idx, start, end, ins, used, caret, caret);
    }
    free(ins);
    free(around);
    free(before);
    free(after);
    return ok;
}

bool wsap_edit_newline(struct wsap_cursors *cursors, struct editor_document *doc,
                       const struct editor_language *language, enum wsap_newline where)
{
    if (!cursors || !doc) return false;
    editor_document_break_undo(doc);
    bool ok = true;
    for (size_t i = cursors->count; ok && i > 0; i--)
        ok = insert_newline(cursors, doc, i - 1, language, where);
    wsap_cursors_normalize(cursors, doc);
    return ok;
}

/* Replaces the indentation of the line of the only cursor. */
static bool replace_indentation(struct wsap_cursors *cursors, struct editor_document *doc, uint64_t line,
                                const char *old, size_t old_len, const char *new, size_t new_len)
{
    size_t same = 0;
    while (same < old_len && same < new_len && old[same] == new[same]) same++;
    uint64_t caret = cursors->items[0].head - old_len + new_len;
    return apply_cursor_replace(cursors, doc, 0, line + same, line + old_len, new + same, new_len - same,
                                caret, caret);
}

bool wsap_edit_type(struct wsap_cursors *cursors, struct editor_document *doc,
                    const struct editor_language *language, const char *utf8, size_t len,
                    struct wsap_block_move *move)
{
    if (!cursors || !doc || !move) return false;
    const struct editor_text *text = editor_document_text(doc);
    struct editor_line line;
    uint32_t row = 0;
    uint64_t column = 0;
    char *before = NULL, *typed = NULL;
    if (cursors->count == 1 && wsap_cursor_empty(cursors->items[0]) &&
        editor_text_locate(text, cursors->items[0].head, &row, &column))
        before = copy_line_bytes(text, row, &line);
    if (before && column <= line.length) typed = malloc((size_t)line.length + len + 1);
    if (!typed) {
        free(before);
        move->length = 0;
        return wsap_edit_insert(cursors, doc, utf8, len);
    }
    size_t length = (size_t)line.length + len, blanks = blanks_of(before, (size_t)column);
    memcpy(typed, before, (size_t)column);
    if (len) memcpy(typed + column, utf8, len);
    memcpy(typed + column + len, before + column, (size_t)(line.length - column));
    typed[length] = '\0';

    if (move->revision != editor_document_revision(doc) || move->line != line.start) move->length = 0;
    enum editor_block_word word = editor_block_word(typed, length, (size_t)column + len, language);
    bool ok = true;
    if (word == EDITOR_BLOCK_WORD_DONE && !move->length && blanks <= sizeof(move->indentation)) {
        size_t mark = editor_document_mark_undo(doc), around_len = 0;
        char *around = line_around(text, row, blanks + 1, typed, language, &around_len);
        size_t level = around ? blanks_of(around, around_len) : blanks;
        if (level != blanks) {
            ok = replace_indentation(cursors, doc, line.start, before, blanks, around, level);
            memcpy(move->indentation, before, blanks);
            move->length = blanks;
        }
        free(around);
        ok = ok && wsap_edit_insert(cursors, doc, utf8, len);
        editor_document_join_undo(doc, mark);
    } else if (word == EDITOR_BLOCK_WORD_NONE && move->length) {
        size_t mark = editor_document_mark_undo(doc);
        ok = replace_indentation(cursors, doc, line.start, before, blanks, move->indentation, move->length) &&
             wsap_edit_insert(cursors, doc, utf8, len);
        editor_document_join_undo(doc, mark);
        move->length = 0;
    } else {
        ok = wsap_edit_insert(cursors, doc, utf8, len);
    }
    move->revision = editor_document_revision(doc);
    move->line = line.start;
    free(typed);
    free(before);
    return ok;
}

bool wsap_edit_indent(struct wsap_cursors *cursors,
                      struct editor_document *doc, uint32_t tab_size,
                      bool soft_tabs)
{
    if (!cursors || !doc) {
        return false;
    }
    if (tab_size == 0) {
        tab_size = WSAP_DEFAULT_TAB_SIZE;
    }
    const struct editor_text *text = editor_document_text(doc);
    size_t span_count = 0;
    struct line_span *spans = collect_line_spans(cursors, text, &span_count);
    struct cursor_lc *saved = save_cursor_lc(cursors, text);
    if (!spans || !saved) {
        free(spans);
        free(saved);
        return false;
    }
    size_t pad_len = soft_tabs ? tab_size : 1;
    char *pad = malloc(pad_len + 1);
    if (!pad) {
        free(spans);
        free(saved);
        return false;
    }
    memset(pad, soft_tabs ? ' ' : '\t', pad_len);
    pad[pad_len] = '\0';

    editor_document_break_undo(doc);
    bool ok = true;
    for (size_t i = span_count; i > 0; i--) {
        struct line_span sp = spans[i - 1];
        for (uint32_t l = sp.end_line + 1; l > sp.start_line; l--) {
            uint32_t line_idx = l - 1;
            struct editor_line line;
            if (!editor_text_line(text, line_idx, &line)) {
                continue;
            }
            if (!editor_document_insert(doc, line.start, pad, pad_len)) {
                ok = false;
                break;
            }
            for (size_t c = 0; c < cursors->count; c++) {
                if (saved[c].anchor_line == line_idx) {
                    saved[c].anchor_col += pad_len;
                }
                if (saved[c].head_line == line_idx) {
                    saved[c].head_col += pad_len;
                }
            }
        }
        if (!ok) {
            break;
        }
    }
    if (ok) {
        restore_cursor_lc(cursors, text, saved);
    }
    free(pad);
    free(spans);
    free(saved);
    wsap_cursors_normalize(cursors, doc);
    return ok;
}

bool wsap_edit_outdent(struct wsap_cursors *cursors,
                       struct editor_document *doc, uint32_t tab_size,
                       bool soft_tabs)
{
    (void)soft_tabs;
    if (!cursors || !doc) {
        return false;
    }
    if (tab_size == 0) {
        tab_size = WSAP_DEFAULT_TAB_SIZE;
    }
    const struct editor_text *text = editor_document_text(doc);
    size_t span_count = 0;
    struct line_span *spans = collect_line_spans(cursors, text, &span_count);
    struct cursor_lc *saved = save_cursor_lc(cursors, text);
    if (!spans || !saved) {
        free(spans);
        free(saved);
        return false;
    }
    editor_document_break_undo(doc);
    bool ok = true;
    for (size_t i = span_count; i > 0; i--) {
        struct line_span sp = spans[i - 1];
        for (uint32_t l = sp.end_line + 1; l > sp.start_line; l--) {
            uint32_t line_idx = l - 1;
            struct editor_line line;
            char *buf = copy_line_bytes(text, line_idx, &line);
            if (!buf) {
                continue;
            }
            size_t rm = 0;
            if (line.length > 0 && buf[0] == '\t') {
                rm = 1;
            } else {
                while (rm < line.length && rm < tab_size && buf[rm] == ' ') {
                    rm++;
                }
            }
            free(buf);
            if (rm == 0) {
                continue;
            }
            if (!editor_document_delete(doc, line.start, rm)) {
                ok = false;
                break;
            }
            for (size_t c = 0; c < cursors->count; c++) {
                if (saved[c].anchor_line == line_idx) {
                    saved[c].anchor_col = saved[c].anchor_col > rm
                                              ? saved[c].anchor_col - rm
                                              : 0;
                }
                if (saved[c].head_line == line_idx) {
                    saved[c].head_col = saved[c].head_col > rm
                                            ? saved[c].head_col - rm
                                            : 0;
                }
            }
        }
        if (!ok) {
            break;
        }
    }
    if (ok) {
        restore_cursor_lc(cursors, text, saved);
    }
    free(spans);
    free(saved);
    wsap_cursors_normalize(cursors, doc);
    return ok;
}

bool wsap_edit_tab(struct wsap_cursors *cursors, struct editor_document *doc,
                   uint32_t tab_size, bool soft_tabs)
{
    if (!cursors || !doc) {
        return false;
    }
    if (tab_size == 0) {
        tab_size = WSAP_DEFAULT_TAB_SIZE;
    }
    for (size_t i = 0; i < cursors->count; i++) {
        if (!wsap_cursor_empty(cursors->items[i])) {
            return wsap_edit_indent(cursors, doc, tab_size, soft_tabs);
        }
    }
    if (!soft_tabs) {
        return wsap_edit_insert(cursors, doc, "\t", 1);
    }
    const struct editor_text *text = editor_document_text(doc);
    editor_document_break_undo(doc);
    bool ok = true;
    for (size_t i = cursors->count; i > 0; i--) {
        size_t idx = i - 1;
        uint64_t pos = cursors->items[idx].head;
        uint64_t col = offset_display_col(text, pos, tab_size);
        size_t spaces = (size_t)(tab_size - (col % tab_size));
        char *pad = malloc(spaces + 1);
        if (!pad) {
            ok = false;
            break;
        }
        memset(pad, ' ', spaces);
        pad[spaces] = '\0';
        ok = apply_cursor_replace(cursors, doc, idx, pos, pos, pad, spaces,
                                  pos + spaces, pos + spaces);
        free(pad);
        if (!ok) {
            break;
        }
    }
    wsap_cursors_normalize(cursors, doc);
    return ok;
}

bool wsap_edit_backtab(struct wsap_cursors *cursors,
                       struct editor_document *doc, uint32_t tab_size,
                       bool soft_tabs)
{
    return wsap_edit_outdent(cursors, doc, tab_size, soft_tabs);
}

static bool swap_line_span_up(struct editor_document *doc,
                              const struct editor_text *text,
                              struct line_span sp)
{
    if (sp.start_line == 0) {
        return true;
    }
    struct editor_line above, first, last;
    if (!editor_text_line(text, sp.start_line - 1, &above) ||
        !editor_text_line(text, sp.start_line, &first) ||
        !editor_text_line(text, sp.end_line, &last)) {
        return false;
    }
    size_t eol_len = 0;
    const char *eol = doc_eol(doc, &eol_len);
    bool last_has_eol = (last.end > last.start + last.length);
    uint64_t span_len = last.start + last.length - first.start;
    uint64_t above_eol_len = above.end - (above.start + above.length);

    char *above_buf = malloc((size_t)above.length + 1);
    char *span_buf = malloc((size_t)span_len + 1);
    size_t sep_len = above_eol_len ? (size_t)above_eol_len : eol_len;
    size_t total_len = (size_t)span_len + sep_len + (size_t)above.length +
                       (last_has_eol ? (size_t)(last.end - (last.start + last.length)) : 0);
    char *combined = malloc(total_len + 1);
    if (!above_buf || !span_buf || !combined) {
        free(above_buf);
        free(span_buf);
        free(combined);
        return false;
    }
    if (above.length > 0) {
        editor_text_copy(text, above.start, above.length, above_buf);
    }
    if (span_len > 0) {
        editor_text_copy(text, first.start, span_len, span_buf);
    }
    size_t off = 0;
    memcpy(combined + off, span_buf, (size_t)span_len);
    off += (size_t)span_len;
    if (above_eol_len > 0) {
        editor_text_copy(text, above.start + above.length, above_eol_len,
                         combined + off);
        off += (size_t)above_eol_len;
    } else {
        memcpy(combined + off, eol, eol_len);
        off += eol_len;
    }
    memcpy(combined + off, above_buf, (size_t)above.length);
    off += (size_t)above.length;
    if (last_has_eol) {
        uint64_t leol = last.end - (last.start + last.length);
        editor_text_copy(text, last.start + last.length, leol, combined + off);
        off += (size_t)leol;
    }
    free(above_buf);
    free(span_buf);
    bool ok = editor_document_replace(doc, above.start, last.end - above.start,
                                      combined, off);
    free(combined);
    return ok;
}

bool wsap_edit_move_line_up(struct wsap_cursors *cursors,
                            struct editor_document *doc)
{
    if (!cursors || !doc) {
        return false;
    }
    const struct editor_text *text = editor_document_text(doc);
    size_t span_count = 0;
    struct line_span *spans = collect_line_spans(cursors, text, &span_count);
    struct cursor_lc *saved = save_cursor_lc(cursors, text);
    if (!spans || !saved) {
        free(spans);
        free(saved);
        return false;
    }
    editor_document_break_undo(doc);
    bool ok = true;
    uint32_t pinned_end = 0;
    for (size_t i = 0; i < span_count; i++) {
        struct line_span sp = spans[i];
        if (sp.start_line == pinned_end) {
            pinned_end = sp.end_line + 1;
            continue;
        }
        if (!swap_line_span_up(doc, text, sp)) {
            ok = false;
            break;
        }
        for (size_t c = 0; c < cursors->count; c++) {
            if (saved[c].anchor_line >= sp.start_line &&
                saved[c].anchor_line <= sp.end_line) {
                saved[c].anchor_line--;
            } else if (saved[c].anchor_line == sp.start_line - 1) {
                saved[c].anchor_line = sp.end_line;
            }
            if (saved[c].head_line >= sp.start_line &&
                saved[c].head_line <= sp.end_line) {
                saved[c].head_line--;
            } else if (saved[c].head_line == sp.start_line - 1) {
                saved[c].head_line = sp.end_line;
            }
        }
    }
    if (ok) {
        restore_cursor_lc(cursors, text, saved);
    }
    free(spans);
    free(saved);
    wsap_cursors_normalize(cursors, doc);
    return ok;
}

bool wsap_edit_move_line_down(struct wsap_cursors *cursors,
                              struct editor_document *doc)
{
    if (!cursors || !doc) {
        return false;
    }
    const struct editor_text *text = editor_document_text(doc);
    uint32_t line_count = editor_text_line_count(text);
    size_t span_count = 0;
    struct line_span *spans = collect_line_spans(cursors, text, &span_count);
    struct cursor_lc *saved = save_cursor_lc(cursors, text);
    if (!spans || !saved) {
        free(spans);
        free(saved);
        return false;
    }
    editor_document_break_undo(doc);
    bool ok = true;
    uint32_t pinned_start = line_count;
    for (size_t i = span_count; i > 0; i--) {
        struct line_span sp = spans[i - 1];
        if (sp.end_line + 1 >= pinned_start) {
            pinned_start = sp.start_line;
            continue;
        }
        /* Moving span [start..end] down one line is identical to moving line
         * (end + 1) up across the span. */
        struct line_span below = {sp.end_line + 1, sp.end_line + 1};
        struct editor_line first, last, b;
        if (!editor_text_line(text, sp.start_line, &first) ||
            !editor_text_line(text, sp.end_line, &last) ||
            !editor_text_line(text, below.start_line, &b)) {
            ok = false;
            break;
        }
        size_t eol_len = 0;
        const char *eol = doc_eol(doc, &eol_len);
        uint64_t span_content_len = last.start + last.length - first.start;
        uint64_t last_eol_len = last.end - (last.start + last.length);
        uint64_t b_eol_len = b.end - (b.start + b.length);
        size_t sep_len = last_eol_len ? (size_t)last_eol_len : eol_len;
        size_t total = (size_t)b.length + sep_len + (size_t)span_content_len +
                       (size_t)b_eol_len;
        char *combined = malloc(total + 1);
        if (!combined) {
            ok = false;
            break;
        }
        size_t off = 0;
        if (b.length > 0) {
            editor_text_copy(text, b.start, b.length, combined + off);
            off += (size_t)b.length;
        }
        if (last_eol_len > 0) {
            editor_text_copy(text, last.start + last.length, last_eol_len,
                             combined + off);
            off += (size_t)last_eol_len;
        } else {
            memcpy(combined + off, eol, eol_len);
            off += eol_len;
        }
        if (span_content_len > 0) {
            editor_text_copy(text, first.start, span_content_len, combined + off);
            off += (size_t)span_content_len;
        }
        if (b_eol_len > 0) {
            editor_text_copy(text, b.start + b.length, b_eol_len, combined + off);
            off += (size_t)b_eol_len;
        }
        ok = editor_document_replace(doc, first.start, b.end - first.start,
                                     combined, off);
        free(combined);
        if (!ok) {
            break;
        }
        for (size_t c = 0; c < cursors->count; c++) {
            if (saved[c].anchor_line >= sp.start_line &&
                saved[c].anchor_line <= sp.end_line) {
                saved[c].anchor_line++;
            } else if (saved[c].anchor_line == sp.end_line + 1) {
                saved[c].anchor_line = sp.start_line;
            }
            if (saved[c].head_line >= sp.start_line &&
                saved[c].head_line <= sp.end_line) {
                saved[c].head_line++;
            } else if (saved[c].head_line == sp.end_line + 1) {
                saved[c].head_line = sp.start_line;
            }
        }
    }
    if (ok) {
        restore_cursor_lc(cursors, text, saved);
    }
    free(spans);
    free(saved);
    wsap_cursors_normalize(cursors, doc);
    return ok;
}

static bool duplicate_lines(struct wsap_cursors *cursors,
                            struct editor_document *doc, bool below)
{
    if (!cursors || !doc) {
        return false;
    }
    const struct editor_text *text = editor_document_text(doc);
    size_t eol_len = 0;
    const char *eol = doc_eol(doc, &eol_len);
    size_t span_count = 0;
    struct line_span *spans = collect_line_spans(cursors, text, &span_count);
    struct cursor_lc *saved = save_cursor_lc(cursors, text);
    if (!spans || !saved) {
        free(spans);
        free(saved);
        return false;
    }
    editor_document_break_undo(doc);
    bool ok = true;
    for (size_t i = span_count; i > 0; i--) {
        struct line_span sp = spans[i - 1];
        struct editor_line first, last;
        if (!editor_text_line(text, sp.start_line, &first) ||
            !editor_text_line(text, sp.end_line, &last)) {
            continue;
        }
        uint64_t content_len = last.start + last.length - first.start;
        char *ins = malloc((size_t)content_len + eol_len + 1);
        if (!ins) {
            ok = false;
            break;
        }
        uint64_t at = below ? (last.start + last.length) : first.start;
        if (below) {
            memcpy(ins, eol, eol_len);
            if (content_len > 0) {
                editor_text_copy(text, first.start, content_len, ins + eol_len);
            }
        } else {
            if (content_len > 0) {
                editor_text_copy(text, first.start, content_len, ins);
            }
            memcpy(ins + content_len, eol, eol_len);
        }
        ok = editor_document_insert(doc, at, ins, (size_t)content_len + eol_len);
        free(ins);
        if (!ok) {
            break;
        }
        uint32_t added = sp.end_line - sp.start_line + 1;
        for (size_t c = 0; c < cursors->count; c++) {
            if (below) {
                if (saved[c].anchor_line >= sp.start_line) {
                    saved[c].anchor_line += added;
                }
                if (saved[c].head_line >= sp.start_line) {
                    saved[c].head_line += added;
                }
            } else {
                if (saved[c].anchor_line > sp.end_line) {
                    saved[c].anchor_line += added;
                }
                if (saved[c].head_line > sp.end_line) {
                    saved[c].head_line += added;
                }
            }
        }
    }
    if (ok) {
        restore_cursor_lc(cursors, text, saved);
    }
    free(spans);
    free(saved);
    wsap_cursors_normalize(cursors, doc);
    return ok;
}

bool wsap_edit_duplicate_line_up(struct wsap_cursors *cursors,
                                 struct editor_document *doc)
{
    return duplicate_lines(cursors, doc, false);
}

bool wsap_edit_duplicate_line_down(struct wsap_cursors *cursors,
                                   struct editor_document *doc)
{
    return duplicate_lines(cursors, doc, true);
}

bool wsap_edit_join_lines(struct wsap_cursors *cursors,
                          struct editor_document *doc)
{
    if (!cursors || !doc) {
        return false;
    }
    const struct editor_text *text = editor_document_text(doc);
    uint32_t line_count = editor_text_line_count(text);
    size_t span_count = 0;
    struct line_span *spans = collect_line_spans(cursors, text, &span_count);
    if (!spans) {
        return false;
    }
    editor_document_break_undo(doc);
    bool ok = true;
    for (size_t i = span_count; i > 0; i--) {
        struct line_span sp = spans[i - 1];
        uint32_t start_l = sp.start_line;
        uint32_t end_l = sp.end_line;
        if (start_l == end_l && end_l + 1 < line_count) {
            end_l++;
        }
        if (end_l <= start_l) {
            continue;
        }
        for (uint32_t l = end_l; l > start_l; l--) {
            struct editor_line prev, cur;
            if (!editor_text_line(text, l - 1, &prev) ||
                !editor_text_line(text, l, &cur)) {
                continue;
            }
            char *buf = copy_line_bytes(text, l, &cur);
            if (!buf) {
                ok = false;
                break;
            }
            size_t ws = 0;
            while (ws < cur.length && (buf[ws] == ' ' || buf[ws] == '\t')) {
                ws++;
            }
            bool has_content = (ws < cur.length);
            free(buf);
            uint64_t rm_start = prev.start + prev.length;
            uint64_t rm_end = cur.start + ws;
            const char *rep = has_content ? " " : "";
            size_t rep_len = has_content ? 1 : 0;
            if (!editor_document_replace(doc, rm_start, rm_end - rm_start, rep,
                                         rep_len)) {
                ok = false;
                break;
            }
            uint64_t rm_len = rm_end - rm_start;
            for (size_t c = 0; c < cursors->count; c++) {
                struct wsap_cursor *cur_c = &cursors->items[c];
                if (cur_c->anchor > rm_start) {
                    cur_c->anchor = cur_c->anchor <= rm_end
                                        ? rm_start
                                        : cur_c->anchor - rm_len + rep_len;
                }
                if (cur_c->head > rm_start) {
                    cur_c->head = cur_c->head <= rm_end
                                      ? rm_start
                                      : cur_c->head - rm_len + rep_len;
                }
            }
        }
        if (!ok) {
            break;
        }
    }
    free(spans);
    wsap_cursors_normalize(cursors, doc);
    return ok;
}

static size_t detect_rewrap_prefix(const char *line, size_t len)
{
    size_t p = 0;
    while (p < len && (line[p] == ' ' || line[p] == '\t')) {
        p++;
    }
    if (p + 1 < len && line[p] == '/' && line[p + 1] == '/') {
        p += 2;
        if (p < len && line[p] == ' ') {
            p++;
        }
    } else if (p < len && (line[p] == '#' || line[p] == '>' || line[p] == '*')) {
        if (p + 1 == len || line[p + 1] == ' ') {
            p++;
            if (p < len && line[p] == ' ') {
                p++;
            }
        }
    } else if (p + 1 < len && line[p] == '-' && line[p + 1] == '-') {
        p += 2;
        if (p < len && line[p] == ' ') {
            p++;
        }
    }
    return p;
}

static bool rewrap_line_span(struct editor_document *doc,
                             const struct editor_text *text,
                             uint32_t start_line, uint32_t end_line,
                             uint32_t target_width)
{
    struct editor_line first, last;
    if (!editor_text_line(text, start_line, &first) ||
        !editor_text_line(text, end_line, &last)) {
        return false;
    }
    char *first_buf = copy_line_bytes(text, start_line, NULL);
    if (!first_buf) {
        return false;
    }
    size_t pref_len = detect_rewrap_prefix(first_buf, (size_t)first.length);
    char *prefix = malloc(pref_len + 1);
    if (!prefix) {
        free(first_buf);
        return false;
    }
    memcpy(prefix, first_buf, pref_len);
    prefix[pref_len] = '\0';
    free(first_buf);
    uint64_t pref_cols = display_col_of(prefix, pref_len, pref_len,
                                        WSAP_DEFAULT_TAB_SIZE);

    size_t words_len = 0, words_cap = 0;
    char *words_buf = NULL;
    for (uint32_t l = start_line; l <= end_line; l++) {
        struct editor_line line;
        char *buf = copy_line_bytes(text, l, &line);
        if (!buf) {
            free(prefix);
            free(words_buf);
            return false;
        }
        size_t lp = detect_rewrap_prefix(buf, (size_t)line.length);
        size_t pos = lp;
        while (pos < line.length) {
            while (pos < line.length &&
                   (buf[pos] == ' ' || buf[pos] == '\t' || buf[pos] == '\r')) {
                pos++;
            }
            if (pos >= line.length) {
                break;
            }
            size_t ws = pos;
            while (pos < line.length && buf[pos] != ' ' && buf[pos] != '\t' &&
                   buf[pos] != '\r') {
                pos++;
            }
            size_t wl = pos - ws;
            if (!grow_array((void **)&words_buf, &words_cap,
                            words_len + wl + 2, 1)) {
                free(buf);
                free(prefix);
                free(words_buf);
                return false;
            }
            if (words_len > 0) {
                words_buf[words_len++] = ' ';
            }
            memcpy(words_buf + words_len, buf + ws, wl);
            words_len += wl;
        }
        free(buf);
    }
    if (words_len == 0) {
        free(prefix);
        free(words_buf);
        return true;
    }
    words_buf[words_len] = '\0';

    size_t eol_len = 0;
    const char *eol = doc_eol(doc, &eol_len);
    size_t out_len = 0, out_cap = 0;
    char *out = NULL;
    size_t pos = 0;
    uint64_t line_cols = 0;
    bool line_has_word = false;
    while (pos < words_len) {
        while (pos < words_len && words_buf[pos] == ' ') {
            pos++;
        }
        size_t ws = pos;
        while (pos < words_len && words_buf[pos] != ' ') {
            pos++;
        }
        size_t wl = pos - ws;
        if (wl == 0) {
            break;
        }
        uint64_t wcols = display_col_of(words_buf + ws, wl, wl,
                                        WSAP_DEFAULT_TAB_SIZE);
        if (!line_has_word) {
            if (!grow_array((void **)&out, &out_cap, out_len + pref_len + wl + 1, 1)) {
                free(prefix);
                free(words_buf);
                free(out);
                return false;
            }
            memcpy(out + out_len, prefix, pref_len);
            out_len += pref_len;
            memcpy(out + out_len, words_buf + ws, wl);
            out_len += wl;
            line_cols = pref_cols + wcols;
            line_has_word = true;
        } else if (line_cols + 1 + wcols <= target_width) {
            if (!grow_array((void **)&out, &out_cap, out_len + 1 + wl + 1, 1)) {
                free(prefix);
                free(words_buf);
                free(out);
                return false;
            }
            out[out_len++] = ' ';
            memcpy(out + out_len, words_buf + ws, wl);
            out_len += wl;
            line_cols += 1 + wcols;
        } else {
            if (!grow_array((void **)&out, &out_cap,
                            out_len + eol_len + pref_len + wl + 1, 1)) {
                free(prefix);
                free(words_buf);
                free(out);
                return false;
            }
            memcpy(out + out_len, eol, eol_len);
            out_len += eol_len;
            memcpy(out + out_len, prefix, pref_len);
            out_len += pref_len;
            memcpy(out + out_len, words_buf + ws, wl);
            out_len += wl;
            line_cols = pref_cols + wcols;
        }
    }
    free(prefix);
    free(words_buf);
    uint64_t rep_start = first.start;
    uint64_t rep_len = last.start + last.length - first.start;
    bool ok = editor_document_replace(doc, rep_start, rep_len, out, out_len);
    free(out);
    return ok;
}

bool wsap_edit_rewrap(struct wsap_cursors *cursors,
                      struct editor_document *doc, uint32_t target_width)
{
    if (!cursors || !doc) {
        return false;
    }
    if (target_width == 0) {
        target_width = WSAP_DEFAULT_REWRAP_WIDTH;
    }
    const struct editor_text *text = editor_document_text(doc);
    uint32_t line_count = editor_text_line_count(text);
    size_t span_count = 0;
    struct line_span *spans = collect_line_spans(cursors, text, &span_count);
    if (!spans) {
        return false;
    }
    /* Expand single-line spans to their full non-blank paragraph. */
    for (size_t i = 0; i < span_count; i++) {
        if (spans[i].start_line == spans[i].end_line &&
            !line_is_blank(text, spans[i].start_line)) {
            while (spans[i].start_line > 0 &&
                   !line_is_blank(text, spans[i].start_line - 1)) {
                spans[i].start_line--;
            }
            while (spans[i].end_line + 1 < line_count &&
                   !line_is_blank(text, spans[i].end_line + 1)) {
                spans[i].end_line++;
            }
        }
    }
    /* Merge overlapping expanded paragraphs. */
    size_t merged = 0;
    for (size_t i = 0; i < span_count; i++) {
        if (merged > 0 && spans[i].start_line <= spans[merged - 1].end_line + 1) {
            if (spans[i].end_line > spans[merged - 1].end_line) {
                spans[merged - 1].end_line = spans[i].end_line;
            }
        } else {
            spans[merged++] = spans[i];
        }
    }
    editor_document_break_undo(doc);
    bool ok = true;
    for (size_t i = merged; i > 0; i--) {
        if (!rewrap_line_span(doc, text, spans[i - 1].start_line,
                              spans[i - 1].end_line, target_width)) {
            ok = false;
            break;
        }
    }
    free(spans);
    wsap_cursors_normalize(cursors, doc);
    return ok;
}

bool wsap_edit_transpose(struct wsap_cursors *cursors,
                         struct editor_document *doc)
{
    if (!cursors || !doc) {
        return false;
    }
    const struct editor_text *text = editor_document_text(doc);
    editor_document_break_undo(doc);
    bool ok = true;
    for (size_t i = cursors->count; i > 0; i--) {
        size_t idx = i - 1;
        if (!wsap_cursor_empty(cursors->items[idx])) {
            continue;
        }
        uint64_t pos = cursors->items[idx].head;
        uint32_t l = 0;
        struct editor_line line;
        if (!editor_text_locate(text, pos, &l, NULL) ||
            !editor_text_line(text, l, &line)) {
            continue;
        }
        char *buf = copy_line_bytes(text, l, &line);
        if (!buf) {
            ok = false;
            break;
        }
        size_t rel = (size_t)(pos - line.start);
        if (line.length < 2) {
            free(buf);
            continue;
        }
        size_t pivot = rel;
        if (pivot == 0) {
            free(buf);
            continue;
        }
        if (pivot >= line.length) {
            pivot = utf8_prev_pos(buf, (size_t)line.length);
        }
        size_t a_start = utf8_prev_pos(buf, pivot);
        size_t a_len = pivot - a_start;
        size_t b_len = utf8_char_len(buf, (size_t)line.length, pivot);
        if (a_len == 0 || b_len == 0 || pivot + b_len > line.length) {
            free(buf);
            continue;
        }
        char swapped[16];
        size_t total = a_len + b_len;
        if (total > sizeof(swapped)) {
            free(buf);
            continue;
        }
        memcpy(swapped, buf + pivot, b_len);
        memcpy(swapped + b_len, buf + a_start, a_len);
        free(buf);
        uint64_t new_pos = (rel >= line.length) ? (line.start + line.length)
                                                : (line.start + a_start + total);
        if (!apply_cursor_replace(cursors, doc, idx, line.start + a_start,
                                  line.start + a_start + total, swapped, total,
                                  new_pos, new_pos)) {
            ok = false;
            break;
        }
    }
    wsap_cursors_normalize(cursors, doc);
    return ok;
}

bool wsap_edit_toggle_line_comment(struct wsap_cursors *cursors,
                                   struct editor_document *doc,
                                   const char *prefix)
{
    if (!cursors || !doc || !prefix || prefix[0] == '\0') {
        return false;
    }
    const struct editor_text *text = editor_document_text(doc);
    size_t plen = strlen(prefix);
    size_t span_count = 0;
    struct line_span *spans = collect_line_spans(cursors, text, &span_count);
    struct cursor_lc *saved = save_cursor_lc(cursors, text);
    if (!spans || !saved) {
        free(spans);
        free(saved);
        return false;
    }

    bool any_nonblank = false;
    bool all_commented = true;
    size_t min_indent = SIZE_MAX;
    for (size_t i = 0; i < span_count; i++) {
        for (uint32_t l = spans[i].start_line; l <= spans[i].end_line; l++) {
            struct editor_line line;
            char *buf = copy_line_bytes(text, l, &line);
            if (!buf) {
                continue;
            }
            size_t ws = 0;
            while (ws < line.length && (buf[ws] == ' ' || buf[ws] == '\t')) {
                ws++;
            }
            if (ws < line.length) {
                any_nonblank = true;
                if (ws < min_indent) {
                    min_indent = ws;
                }
                if (ws + plen > line.length ||
                    memcmp(buf + ws, prefix, plen) != 0) {
                    all_commented = false;
                }
            }
            free(buf);
        }
    }
    if (min_indent == SIZE_MAX) {
        min_indent = 0;
    }
    bool uncomment = any_nonblank && all_commented;

    char *ins = malloc(plen + 2);
    if (!ins) {
        free(spans);
        free(saved);
        return false;
    }
    memcpy(ins, prefix, plen);
    ins[plen] = ' ';
    ins[plen + 1] = '\0';
    size_t ins_len = plen + 1;

    editor_document_break_undo(doc);
    bool ok = true;
    for (size_t i = span_count; i > 0; i--) {
        struct line_span sp = spans[i - 1];
        for (uint32_t l = sp.end_line + 1; l > sp.start_line; l--) {
            uint32_t line_idx = l - 1;
            struct editor_line line;
            char *buf = copy_line_bytes(text, line_idx, &line);
            if (!buf) {
                continue;
            }
            size_t ws = 0;
            while (ws < line.length && (buf[ws] == ' ' || buf[ws] == '\t')) {
                ws++;
            }
            if (any_nonblank && ws == line.length) {
                free(buf);
                continue;
            }
            if (uncomment) {
                if (ws + plen <= line.length &&
                    memcmp(buf + ws, prefix, plen) == 0) {
                    size_t rm = plen;
                    if (ws + plen < line.length && buf[ws + plen] == ' ') {
                        rm++;
                    }
                    free(buf);
                    if (!editor_document_delete(doc, line.start + ws, rm)) {
                        ok = false;
                        break;
                    }
                    for (size_t c = 0; c < cursors->count; c++) {
                        if (saved[c].anchor_line == line_idx &&
                            saved[c].anchor_col > ws) {
                            saved[c].anchor_col =
                                saved[c].anchor_col > ws + rm
                                    ? saved[c].anchor_col - rm
                                    : ws;
                        }
                        if (saved[c].head_line == line_idx &&
                            saved[c].head_col > ws) {
                            saved[c].head_col = saved[c].head_col > ws + rm
                                                    ? saved[c].head_col - rm
                                                    : ws;
                        }
                    }
                } else {
                    free(buf);
                }
            } else {
                free(buf);
                size_t at_col = min_indent <= line.length ? min_indent : ws;
                if (!editor_document_insert(doc, line.start + at_col, ins,
                                            ins_len)) {
                    ok = false;
                    break;
                }
                for (size_t c = 0; c < cursors->count; c++) {
                    if (saved[c].anchor_line == line_idx &&
                        saved[c].anchor_col >= at_col) {
                        saved[c].anchor_col += ins_len;
                    }
                    if (saved[c].head_line == line_idx &&
                        saved[c].head_col >= at_col) {
                        saved[c].head_col += ins_len;
                    }
                }
            }
        }
        if (!ok) {
            break;
        }
    }
    if (ok) {
        restore_cursor_lc(cursors, text, saved);
    }
    free(ins);
    free(spans);
    free(saved);
    wsap_cursors_normalize(cursors, doc);
    return ok;
}

bool wsap_edit_toggle_block_comment(struct wsap_cursors *cursors,
                                    struct editor_document *doc,
                                    const char *open, const char *close)
{
    if (!cursors || !doc || !open || !close || open[0] == '\0' ||
        close[0] == '\0') {
        return false;
    }
    const struct editor_text *text = editor_document_text(doc);
    size_t olen = strlen(open);
    size_t clen = strlen(close);
    editor_document_break_undo(doc);
    bool ok = true;
    for (size_t i = cursors->count; i > 0; i--) {
        size_t idx = i - 1;
        uint64_t s = wsap_cursor_start(cursors->items[idx]);
        uint64_t e = wsap_cursor_end(cursors->items[idx]);
        if (s == e) {
            uint32_t l = 0;
            struct editor_line line;
            if (!editor_text_locate(text, s, &l, NULL) ||
                !editor_text_line(text, l, &line)) {
                continue;
            }
            s = line.start;
            e = line.start + line.length;
        }
        size_t rlen = (size_t)(e - s);
        char *buf = malloc(rlen + 1);
        if (!buf) {
            ok = false;
            break;
        }
        if (rlen > 0) {
            editor_text_copy(text, s, rlen, buf);
        }
        buf[rlen] = '\0';

        size_t ls = 0;
        while (ls < rlen && (buf[ls] == ' ' || buf[ls] == '\t')) {
            ls++;
        }
        size_t le = rlen;
        while (le > ls && (buf[le - 1] == ' ' || buf[le - 1] == '\t')) {
            le--;
        }
        if (le - ls >= olen + clen &&
            memcmp(buf + ls, open, olen) == 0 &&
            memcmp(buf + le - clen, close, clen) == 0) {
            size_t inner_s = ls + olen;
            size_t inner_e = le - clen;
            if (inner_s < inner_e && buf[inner_s] == ' ') {
                inner_s++;
            }
            if (inner_e > inner_s && buf[inner_e - 1] == ' ') {
                inner_e--;
            }
            size_t new_len = inner_e - inner_s;
            ok = apply_cursor_replace(cursors, doc, idx, s, e, buf + inner_s,
                                      new_len, s, s + new_len);
        } else {
            size_t new_len = olen + 1 + rlen + 1 + clen;
            char *wrapped = malloc(new_len + 1);
            if (!wrapped) {
                free(buf);
                ok = false;
                break;
            }
            size_t off = 0;
            memcpy(wrapped + off, open, olen);
            off += olen;
            wrapped[off++] = ' ';
            memcpy(wrapped + off, buf, rlen);
            off += rlen;
            wrapped[off++] = ' ';
            memcpy(wrapped + off, close, clen);
            off += clen;
            ok = apply_cursor_replace(cursors, doc, idx, s, e, wrapped, off,
                                      s, s + off);
            free(wrapped);
        }
        free(buf);
        if (!ok) {
            break;
        }
    }
    wsap_cursors_normalize(cursors, doc);
    return ok;
}

/* --- Kill ring --- */

void wsap_kill_ring_init(struct wsap_kill_ring *ring)
{
    if (!ring) {
        return;
    }
    memset(ring, 0, sizeof(*ring));
}

void wsap_kill_ring_free(struct wsap_kill_ring *ring)
{
    if (!ring) {
        return;
    }
    for (size_t i = 0; i < WSAP_KILL_RING_CAP; i++) {
        free(ring->entries[i]);
        ring->entries[i] = NULL;
        ring->lengths[i] = 0;
    }
    ring->head = 0;
    ring->count = 0;
}

bool wsap_kill_ring_push(struct wsap_kill_ring *ring, const char *utf8,
                         size_t len)
{
    if (!ring || !utf8 || len == 0) {
        return ring != NULL;
    }
    char *copy = malloc(len + 1);
    if (!copy) {
        return false;
    }
    memcpy(copy, utf8, len);
    copy[len] = '\0';
    size_t slot = (ring->head + 1) % WSAP_KILL_RING_CAP;
    if (ring->count == 0) {
        slot = 0;
    }
    free(ring->entries[slot]);
    ring->entries[slot] = copy;
    ring->lengths[slot] = len;
    ring->head = slot;
    if (ring->count < WSAP_KILL_RING_CAP) {
        ring->count++;
    }
    return true;
}

const char *wsap_kill_ring_get(const struct wsap_kill_ring *ring, size_t age,
                               size_t *out_len)
{
    if (!ring || age >= ring->count) {
        if (out_len) {
            *out_len = 0;
        }
        return NULL;
    }
    size_t slot = (ring->head + WSAP_KILL_RING_CAP - age) % WSAP_KILL_RING_CAP;
    if (out_len) {
        *out_len = ring->lengths[slot];
    }
    return ring->entries[slot];
}

const char *wsap_kill_ring_top(const struct wsap_kill_ring *ring,
                               size_t *out_len)
{
    return wsap_kill_ring_get(ring, 0, out_len);
}

size_t wsap_kill_ring_count(const struct wsap_kill_ring *ring)
{
    return ring ? ring->count : 0;
}

bool wsap_edit_cut_to_line_end(struct wsap_cursors *cursors,
                               struct editor_document *doc,
                               struct wsap_kill_ring *ring)
{
    return delete_to_line_end_impl(cursors, doc, ring);
}

bool wsap_edit_yank(struct wsap_cursors *cursors, struct editor_document *doc,
                    const struct wsap_kill_ring *ring)
{
    size_t len = 0;
    const char *top = wsap_kill_ring_top(ring, &len);
    if (!top || len == 0) {
        return false;
    }
    return wsap_edit_insert(cursors, doc, top, len);
}

/* --- Breakpoints --- */

void wsap_breakpoints_init(struct wsap_breakpoints *bp)
{
    if (bp) {
        memset(bp, 0, sizeof(*bp));
    }
}

void wsap_breakpoints_free(struct wsap_breakpoints *bp)
{
    if (!bp) {
        return;
    }
    free(bp->items);
    memset(bp, 0, sizeof(*bp));
}

void wsap_breakpoints_clear(struct wsap_breakpoints *bp)
{
    if (bp && bp->count > 0) {
        bp->count = 0;
        bp->generation++;
    }
}

static size_t bp_lower_bound(const struct wsap_breakpoints *bp, uint32_t line)
{
    size_t lo = 0, hi = bp->count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (bp->items[mid].line < line) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

bool wsap_breakpoints_toggle(struct wsap_breakpoints *bp, uint32_t line)
{
    if (!bp) {
        return false;
    }
    size_t idx = bp_lower_bound(bp, line);
    if (idx < bp->count && bp->items[idx].line == line) {
        if (idx + 1 < bp->count) {
            memmove(&bp->items[idx], &bp->items[idx + 1],
                    (bp->count - idx - 1) * sizeof(*bp->items));
        }
        bp->count--;
        bp->generation++;
        return false;
    }
    if (!grow_array((void **)&bp->items, &bp->capacity, bp->count + 1,
                    sizeof(*bp->items))) {
        return false;
    }
    if (idx < bp->count) {
        memmove(&bp->items[idx + 1], &bp->items[idx],
                (bp->count - idx) * sizeof(*bp->items));
    }
    bp->items[idx] = (struct wsap_breakpoint){.line = line, .enabled = true};
    bp->count++;
    bp->generation++;
    return true;
}

bool wsap_breakpoints_set_enabled(struct wsap_breakpoints *bp, uint32_t line,
                                  bool enabled)
{
    if (!bp) {
        return false;
    }
    size_t idx = bp_lower_bound(bp, line);
    if (idx >= bp->count || bp->items[idx].line != line) {
        return false;
    }
    if (bp->items[idx].enabled != enabled) {
        bp->items[idx].enabled = enabled;
        bp->generation++;
    }
    return true;
}

bool wsap_breakpoints_set_log(struct wsap_breakpoints *bp, uint32_t line,
                              const char *msg)
{
    if (!bp) {
        return false;
    }
    size_t idx = bp_lower_bound(bp, line);
    if (idx >= bp->count || bp->items[idx].line != line) {
        return false;
    }
    copy_bounded(bp->items[idx].log_message,
                 sizeof(bp->items[idx].log_message), msg);
    bp->generation++;
    return true;
}

const struct wsap_breakpoint *wsap_breakpoints_find(
    const struct wsap_breakpoints *bp, uint32_t line)
{
    if (!bp) {
        return NULL;
    }
    size_t idx = bp_lower_bound(bp, line);
    if (idx < bp->count && bp->items[idx].line == line) {
        return &bp->items[idx];
    }
    return NULL;
}

bool wsap_breakpoints_next(const struct wsap_breakpoints *bp,
                           uint32_t from_line, uint32_t *out_line)
{
    if (!bp || bp->count == 0) {
        return false;
    }
    for (size_t i = 0; i < bp->count; i++) {
        if (bp->items[i].line > from_line) {
            if (out_line) {
                *out_line = bp->items[i].line;
            }
            return true;
        }
    }
    if (out_line) {
        *out_line = bp->items[0].line;
    }
    return true;
}

bool wsap_breakpoints_prev(const struct wsap_breakpoints *bp,
                           uint32_t from_line, uint32_t *out_line)
{
    if (!bp || bp->count == 0) {
        return false;
    }
    for (size_t i = bp->count; i > 0; i--) {
        if (bp->items[i - 1].line < from_line) {
            if (out_line) {
                *out_line = bp->items[i - 1].line;
            }
            return true;
        }
    }
    if (out_line) {
        *out_line = bp->items[bp->count - 1].line;
    }
    return true;
}

/* --- Inlay hints --- */

void wsap_inlay_hints_init(struct wsap_inlay_hints *hints)
{
    if (hints) {
        memset(hints, 0, sizeof(*hints));
    }
}

void wsap_inlay_hints_free(struct wsap_inlay_hints *hints)
{
    if (!hints) {
        return;
    }
    free(hints->items);
    memset(hints, 0, sizeof(*hints));
}

void wsap_inlay_hints_clear(struct wsap_inlay_hints *hints)
{
    if (hints && hints->count > 0) {
        hints->count = 0;
        hints->generation++;
    }
}

static int cmp_inlay_col(const void *pa, const void *pb)
{
    const struct wsap_inlay_hint *a = (const struct wsap_inlay_hint *)pa;
    const struct wsap_inlay_hint *b = (const struct wsap_inlay_hint *)pb;
    if (a->byte_col != b->byte_col) {
        return a->byte_col < b->byte_col ? -1 : 1;
    }
    return 0;
}

bool wsap_inlay_hints_add(struct wsap_inlay_hints *hints, uint32_t line,
                          uint32_t byte_col, const char *label,
                          enum wsap_inlay_kind kind)
{
    if (!hints) {
        return false;
    }
    if (!grow_array((void **)&hints->items, &hints->capacity, hints->count + 1,
                    sizeof(*hints->items))) {
        return false;
    }
    struct wsap_inlay_hint *h = &hints->items[hints->count++];
    h->line = line;
    h->byte_col = byte_col;
    h->kind = (uint8_t)kind;
    copy_bounded(h->label, sizeof(h->label), label);
    hints->generation++;
    return true;
}

size_t wsap_inlay_hints_for_line(const struct wsap_inlay_hints *hints,
                                 uint32_t line,
                                 struct wsap_inlay_hint *out_buf,
                                 size_t max_out)
{
    if (!hints || !out_buf || max_out == 0) {
        return 0;
    }
    size_t n = 0;
    for (size_t i = 0; i < hints->count && n < max_out; i++) {
        if (hints->items[i].line == line) {
            out_buf[n++] = hints->items[i];
        }
    }
    if (n > 1) {
        qsort(out_buf, n, sizeof(*out_buf), cmp_inlay_col);
    }
    return n;
}

/* --- Git diff hunks --- */

void wsap_diff_hunks_init(struct wsap_diff_hunks *hunks)
{
    if (hunks) {
        memset(hunks, 0, sizeof(*hunks));
    }
}

void wsap_diff_hunks_free(struct wsap_diff_hunks *hunks)
{
    if (!hunks) {
        return;
    }
    free(hunks->items);
    memset(hunks, 0, sizeof(*hunks));
}

void wsap_diff_hunks_clear(struct wsap_diff_hunks *hunks)
{
    if (hunks && hunks->count > 0) {
        hunks->count = 0;
        hunks->generation++;
    }
}

bool wsap_diff_hunks_add(struct wsap_diff_hunks *hunks, uint32_t start_line,
                         uint32_t count, enum wsap_diff_kind kind)
{
    if (!hunks) {
        return false;
    }
    if (!grow_array((void **)&hunks->items, &hunks->capacity, hunks->count + 1,
                    sizeof(*hunks->items))) {
        return false;
    }
    size_t idx = hunks->count;
    while (idx > 0 && hunks->items[idx - 1].start_line > start_line) {
        hunks->items[idx] = hunks->items[idx - 1];
        idx--;
    }
    hunks->items[idx] = (struct wsap_diff_hunk){
        .start_line = start_line,
        .count = count,
        .kind = (uint8_t)kind,
    };
    hunks->count++;
    hunks->generation++;
    return true;
}

bool wsap_diff_hunks_kind_for_line(const struct wsap_diff_hunks *hunks,
                                   uint32_t line, uint8_t *out_kind)
{
    if (!hunks) {
        return false;
    }
    for (size_t i = 0; i < hunks->count; i++) {
        const struct wsap_diff_hunk *h = &hunks->items[i];
        uint32_t span = h->count ? h->count : 1;
        if (line >= h->start_line && line - h->start_line < span) {
            if (out_kind) {
                *out_kind = h->kind;
            }
            return true;
        }
    }
    return false;
}

bool wsap_diff_hunks_next(const struct wsap_diff_hunks *hunks,
                          uint32_t from_line, uint32_t *out_line)
{
    if (!hunks || hunks->count == 0) {
        return false;
    }
    for (size_t i = 0; i < hunks->count; i++) {
        if (hunks->items[i].start_line > from_line) {
            if (out_line) {
                *out_line = hunks->items[i].start_line;
            }
            return true;
        }
    }
    if (out_line) {
        *out_line = hunks->items[0].start_line;
    }
    return true;
}

bool wsap_diff_hunks_prev(const struct wsap_diff_hunks *hunks,
                          uint32_t from_line, uint32_t *out_line)
{
    if (!hunks || hunks->count == 0) {
        return false;
    }
    for (size_t i = hunks->count; i > 0; i--) {
        if (hunks->items[i - 1].start_line < from_line) {
            if (out_line) {
                *out_line = hunks->items[i - 1].start_line;
            }
            return true;
        }
    }
    if (out_line) {
        *out_line = hunks->items[hunks->count - 1].start_line;
    }
    return true;
}

/* --- Blame line cache --- */

void wsap_blame_init(struct wsap_blame_info *blame)
{
    if (blame) {
        memset(blame, 0, sizeof(*blame));
    }
}

void wsap_blame_free(struct wsap_blame_info *blame)
{
    if (!blame) {
        return;
    }
    free(blame->items);
    memset(blame, 0, sizeof(*blame));
}

void wsap_blame_clear(struct wsap_blame_info *blame)
{
    if (blame) {
        blame->count = 0;
    }
}

static size_t blame_lower_bound(const struct wsap_blame_info *blame,
                                uint32_t line)
{
    size_t lo = 0, hi = blame->count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (blame->items[mid].line < line) {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    return lo;
}

bool wsap_blame_set(struct wsap_blame_info *blame,
                    const struct wsap_blame_line *entry)
{
    if (!blame || !entry) {
        return false;
    }
    size_t idx = blame_lower_bound(blame, entry->line);
    if (idx < blame->count && blame->items[idx].line == entry->line) {
        blame->items[idx] = *entry;
        return true;
    }
    if (!grow_array((void **)&blame->items, &blame->capacity, blame->count + 1,
                    sizeof(*blame->items))) {
        return false;
    }
    if (idx < blame->count) {
        memmove(&blame->items[idx + 1], &blame->items[idx],
                (blame->count - idx) * sizeof(*blame->items));
    }
    blame->items[idx] = *entry;
    blame->count++;
    return true;
}

const struct wsap_blame_line *wsap_blame_get(
    const struct wsap_blame_info *blame, uint32_t line)
{
    if (!blame) {
        return NULL;
    }
    size_t idx = blame_lower_bound(blame, line);
    if (idx < blame->count && blame->items[idx].line == line) {
        return &blame->items[idx];
    }
    return NULL;
}

/* --- Snippet tabstops --- */

void wsap_snippets_init(struct wsap_snippets *snips)
{
    if (snips) {
        memset(snips, 0, sizeof(*snips));
    }
}

void wsap_snippets_free(struct wsap_snippets *snips)
{
    if (!snips) {
        return;
    }
    free(snips->items);
    memset(snips, 0, sizeof(*snips));
}

void wsap_snippets_clear(struct wsap_snippets *snips)
{
    if (!snips) {
        return;
    }
    snips->count = 0;
    snips->current = 0;
    snips->active = false;
}

static int cmp_tabstop(const void *pa, const void *pb)
{
    const struct wsap_tabstop *a = (const struct wsap_tabstop *)pa;
    const struct wsap_tabstop *b = (const struct wsap_tabstop *)pb;
    /* Place $0 (final exit stop) after numbered stops when both appear. */
    if (a->index != b->index) {
        if (a->index == 0) {
            return 1;
        }
        if (b->index == 0) {
            return -1;
        }
        return a->index < b->index ? -1 : 1;
    }
    if (a->start != b->start) {
        return a->start < b->start ? -1 : 1;
    }
    return 0;
}

bool wsap_snippets_start(struct wsap_snippets *snips,
                         const struct wsap_tabstop *stops, size_t count,
                         struct wsap_cursors *cursors)
{
    if (!snips || !stops || count == 0) {
        return false;
    }
    if (!grow_array((void **)&snips->items, &snips->capacity, count,
                    sizeof(*snips->items))) {
        return false;
    }
    memcpy(snips->items, stops, count * sizeof(*stops));
    qsort(snips->items, count, sizeof(*snips->items), cmp_tabstop);
    snips->count = count;
    snips->current = 0;
    snips->active = true;
    if (cursors) {
        wsap_cursors_set(cursors, snips->items[0].start, snips->items[0].end);
    }
    return true;
}

bool wsap_snippets_next(struct wsap_snippets *snips,
                        struct wsap_cursors *cursors)
{
    if (!snips || !snips->active || snips->count == 0) {
        return false;
    }
    if (snips->current + 1 >= snips->count) {
        snips->active = false;
        return false;
    }
    snips->current++;
    if (cursors) {
        const struct wsap_tabstop *t = &snips->items[snips->current];
        wsap_cursors_set(cursors, t->start, t->end);
    }
    return true;
}

bool wsap_snippets_prev(struct wsap_snippets *snips,
                        struct wsap_cursors *cursors)
{
    if (!snips || !snips->active || snips->count == 0 || snips->current == 0) {
        return false;
    }
    snips->current--;
    if (cursors) {
        const struct wsap_tabstop *t = &snips->items[snips->current];
        wsap_cursors_set(cursors, t->start, t->end);
    }
    return true;
}

static uint64_t shift_point(uint64_t p, uint64_t offset, uint64_t removed,
                            uint64_t inserted)
{
    uint64_t end = offset + removed;
    if (p <= offset) {
        return p;
    }
    if (p >= end) {
        return p - removed + inserted;
    }
    return offset + inserted;
}

void wsap_snippets_adjust_edit(struct wsap_snippets *snips, uint64_t offset,
                               uint64_t removed, uint64_t inserted)
{
    if (!snips || !snips->active) {
        return;
    }
    for (size_t i = 0; i < snips->count; i++) {
        struct wsap_tabstop *t = &snips->items[i];
        t->start = shift_point(t->start, offset, removed, inserted);
        t->end = shift_point(t->end, offset, removed, inserted);
        if (t->end < t->start) {
            t->end = t->start;
        }
    }
}

/* --- Soft-wrap helper --- */

static bool is_wrap_break_cp(uint32_t cp)
{
    return cp == ' ' || cp == '\t' || cp == '-' || cp == '/' || cp == ',' ||
           cp == ';' || cp == ':';
}

size_t wsap_wrap_line(const char *utf8, size_t byte_len, uint32_t max_cols,
                      uint32_t tab_size, struct wsap_wrap_seg *out,
                      size_t max_out)
{
    if (tab_size == 0) {
        tab_size = WSAP_DEFAULT_TAB_SIZE;
    }
    if (!utf8 || byte_len == 0) {
        if (out && max_out > 0) {
            out[0] = (struct wsap_wrap_seg){0, 0, 0, 0};
        }
        return 1;
    }
    if (max_cols == 0) {
        uint32_t total_cols = (uint32_t)display_col_of(utf8, byte_len, byte_len,
                                                       tab_size);
        if (out && max_out > 0) {
            out[0] = (struct wsap_wrap_seg){0, (uint32_t)byte_len, 0, total_cols};
        }
        return 1;
    }
    size_t seg_count = 0;
    size_t pos = 0;
    uint32_t col = 0;
    while (pos < byte_len) {
        size_t seg_start = pos;
        uint32_t seg_col_start = col;
        uint32_t seg_cols = 0;
        size_t break_pos = 0;
        uint32_t break_cols = 0;
        bool has_break = false;

        while (pos < byte_len) {
            size_t clen = 0;
            uint32_t cp = utf8_decode_one(utf8, byte_len, pos, &clen);
            if (clen == 0) {
                break;
            }
            uint32_t w = (cp == '\t') ? (tab_size - (col % tab_size)) : 1u;
            if (seg_cols > 0 && (uint64_t)seg_cols + w > max_cols) {
                if (has_break && break_pos > seg_start) {
                    pos = break_pos;
                    seg_cols = break_cols;
                    col = seg_col_start + seg_cols;
                }
                break;
            }
            pos += clen;
            col += w;
            seg_cols += w;
            if (is_wrap_break_cp(cp)) {
                break_pos = pos;
                break_cols = seg_cols;
                has_break = true;
            }
        }
        if (out && seg_count < max_out) {
            out[seg_count] = (struct wsap_wrap_seg){
                .byte_start = (uint32_t)seg_start,
                .byte_len = (uint32_t)(pos - seg_start),
                .col_start = seg_col_start,
                .col_len = seg_cols,
            };
        }
        seg_count++;
    }
    return seg_count;
}
