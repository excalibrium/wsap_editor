#define _POSIX_C_SOURCE 200809L

#include "terminal/terminal.h"

#include <ctype.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define WSAP_TERM_DEFAULT_COLS 80
#define WSAP_TERM_DEFAULT_ROWS 24
#define WSAP_TERM_READ_CHUNK 8192
#define WSAP_TERM_MAX_CHUNKS_PER_PUMP 64

static char *dup_range(const char *s, size_t len)
{
    char *copy = malloc(len + 1);
    if (!copy)
        return NULL;
    if (len)
        memcpy(copy, s, len);
    copy[len] = '\0';
    return copy;
}

static char *dup_cstr(const char *s)
{
    return s ? dup_range(s, strlen(s)) : NULL;
}

static bool write_buf_append(struct wsap_term *t, const char *data, size_t len)
{
    if (!len)
        return true;
    if (t->write_head == t->write_len) {
        t->write_head = 0;
        t->write_len = 0;
    }
    if (len > SIZE_MAX - t->write_len)
        return false;
    if (t->write_head > 0 && t->write_len + len > t->write_cap) {
        size_t rem = t->write_len - t->write_head;
        memmove(t->write_buf, t->write_buf + t->write_head, rem);
        t->write_head = 0;
        t->write_len = rem;
    }
    if (t->write_len + len > t->write_cap) {
        size_t need = t->write_len + len;
        size_t next = t->write_cap ? t->write_cap : 256;
        while (next < need) {
            if (next > SIZE_MAX / 2) {
                next = need;
                break;
            }
            next *= 2;
        }
        char *grown = realloc(t->write_buf, next);
        if (!grown)
            return false;
        t->write_buf = grown;
        t->write_cap = next;
    }
    memcpy(t->write_buf + t->write_len, data, len);
    t->write_len += len;
    return true;
}

static bool write_buf_flush(struct wsap_term *t)
{
    while (t->write_head < t->write_len) {
        if (t->exited || t->pty.master_fd < 0)
            return false;
        ssize_t n = wsap_pty_write(&t->pty,
                                   t->write_buf + t->write_head,
                                   t->write_len - t->write_head);
        if (n > 0) {
            t->write_head += (size_t)n;
        } else if (n == 0) {
            return true;
        } else {
            return false;
        }
    }
    t->write_head = 0;
    t->write_len = 0;
    return true;
}

static bool queue_and_flush(struct wsap_term *t, const char *data, size_t len)
{
    if (!write_buf_append(t, data, len))
        return false;
    return write_buf_flush(t);
}

/* wsap_vtcore invokes callbacks under its internal lock, so callbacks only
 * mutate wrapper-owned fields and never re-enter wsap_vtcore. */
static void on_vt_reply(void *ud, const char *bytes, size_t len)
{
    struct wsap_term *t = ud;
    if (t && bytes && len && !t->exited)
        (void)write_buf_append(t, bytes, len);
}

static void on_vt_title(void *ud, const char *title)
{
    struct wsap_term *t = ud;
    if (!t)
        return;
    char *copy = dup_cstr(title ? title : "");
    if (!copy)
        return;
    free(t->title);
    t->title = copy;
}

static void on_vt_bell(void *ud)
{
    struct wsap_term *t = ud;
    if (t)
        t->bell_pending = true;
}

static int clamp_int(int val, int lo, int hi)
{
    if (val < lo)
        return lo;
    if (val > hi)
        return hi;
    return val;
}

static void sync_scroll_offset(struct wsap_term *t)
{
    t->scroll_offset = wsap_vtcore_scrollback(t->core).offset;
}

static bool send_encoded_key(struct wsap_term *t,
                             const struct wsap_vtcore_key_event *ev,
                             bool update_keyboard)
{
    struct wsap_vtcore_modes modes = wsap_vtcore_modes(t->core);
    char stack_buf[128];
    char *buf = stack_buf;
    size_t cap = sizeof(stack_buf);
    struct wsap_vtcore_input_result res;

    for (;;) {
        res = wsap_vtcore_input_encode_key(&t->keyboard, ev, &modes, buf, cap);
        if (res.status != WSAP_VTCORE_INPUT_BUFFER_FULL)
            break;
        size_t next_cap = cap > SIZE_MAX / 2 ? 0 : cap * 2;
        if (!next_cap) {
            if (buf != stack_buf)
                free(buf);
            return false;
        }
        char *grown = buf == stack_buf ? malloc(next_cap) : realloc(buf, next_cap);
        if (!grown) {
            if (buf != stack_buf)
                free(buf);
            return false;
        }
        buf = grown;
        cap = next_cap;
    }

    if (update_keyboard)
        wsap_vtcore_keyboard_update(&t->keyboard, ev);

    bool ok = false;
    if (res.status == WSAP_VTCORE_INPUT_BYTES)
        ok = queue_and_flush(t, buf, res.len);
    else if (res.status == WSAP_VTCORE_INPUT_CONSUMED)
        ok = true;

    if (buf != stack_buf)
        free(buf);
    return ok;
}

static bool ascii_ieq(const char *a, size_t a_len, const char *b)
{
    size_t b_len = strlen(b);
    if (a_len != b_len)
        return false;
    for (size_t i = 0; i < a_len; i++) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i]))
            return false;
    }
    return true;
}

static int decode_utf8_scalar(const char *s, size_t len, uint32_t *out)
{
    if (!len)
        return 0;
    unsigned char b0 = (unsigned char)s[0];
    if (b0 < 0x80) {
        *out = b0;
        return 1;
    }
    if ((b0 & 0xE0) == 0xC0 && len >= 2) {
        unsigned char b1 = (unsigned char)s[1];
        if ((b1 & 0xC0) != 0x80)
            return 0;
        uint32_t cp = ((uint32_t)(b0 & 0x1F) << 6) | (uint32_t)(b1 & 0x3F);
        if (cp < 0x80)
            return 0;
        *out = cp;
        return 2;
    }
    if ((b0 & 0xF0) == 0xE0 && len >= 3) {
        unsigned char b1 = (unsigned char)s[1];
        unsigned char b2 = (unsigned char)s[2];
        if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80)
            return 0;
        uint32_t cp = ((uint32_t)(b0 & 0x0F) << 12) |
                      ((uint32_t)(b1 & 0x3F) << 6) |
                      (uint32_t)(b2 & 0x3F);
        if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF))
            return 0;
        *out = cp;
        return 3;
    }
    if ((b0 & 0xF8) == 0xF0 && len >= 4) {
        unsigned char b1 = (unsigned char)s[1];
        unsigned char b2 = (unsigned char)s[2];
        unsigned char b3 = (unsigned char)s[3];
        if ((b1 & 0xC0) != 0x80 || (b2 & 0xC0) != 0x80 || (b3 & 0xC0) != 0x80)
            return 0;
        uint32_t cp = ((uint32_t)(b0 & 0x07) << 18) |
                      ((uint32_t)(b1 & 0x3F) << 12) |
                      ((uint32_t)(b2 & 0x3F) << 6) |
                      (uint32_t)(b3 & 0x3F);
        if (cp < 0x10000 || cp > 0x10FFFF)
            return 0;
        *out = cp;
        return 4;
    }
    return 0;
}

static bool match_mod_prefix(const char **p, size_t *rem, unsigned *mods)
{
    static const struct {
        const char *name;
        unsigned bit;
    } prefixes[] = {
        { "control-", WSAP_VTCORE_MOD_CTRL },
        { "ctrl-",    WSAP_VTCORE_MOD_CTRL },
        { "option-",  WSAP_VTCORE_MOD_ALT },
        { "alt-",     WSAP_VTCORE_MOD_ALT },
        { "shift-",   WSAP_VTCORE_MOD_SHIFT },
        { "super-",   WSAP_VTCORE_MOD_SUPER },
        { "cmd-",     WSAP_VTCORE_MOD_SUPER },
        { "meta-",    WSAP_VTCORE_MOD_META },
    };
    for (size_t i = 0; i < sizeof(prefixes) / sizeof(prefixes[0]); i++) {
        size_t plen = strlen(prefixes[i].name);
        if (*rem > plen && ascii_ieq(*p, plen, prefixes[i].name)) {
            *mods |= prefixes[i].bit;
            *p += plen;
            *rem -= plen;
            return true;
        }
    }
    return false;
}

static bool parse_named_key(const char *s, size_t len,
                            struct wsap_vtcore_key_event *ev)
{
    static const struct {
        const char *name;
        enum wsap_vtcore_key key;
    } named[] = {
        { "enter",     WSAP_VTCORE_KEY_RETURN },
        { "return",    WSAP_VTCORE_KEY_RETURN },
        { "tab",       WSAP_VTCORE_KEY_TAB },
        { "escape",    WSAP_VTCORE_KEY_ESCAPE },
        { "esc",       WSAP_VTCORE_KEY_ESCAPE },
        { "backspace", WSAP_VTCORE_KEY_BACKSPACE },
        { "delete",    WSAP_VTCORE_KEY_DELETE },
        { "del",       WSAP_VTCORE_KEY_DELETE },
        { "insert",    WSAP_VTCORE_KEY_INSERT },
        { "ins",       WSAP_VTCORE_KEY_INSERT },
        { "home",      WSAP_VTCORE_KEY_HOME },
        { "end",       WSAP_VTCORE_KEY_END },
        { "up",        WSAP_VTCORE_KEY_UP },
        { "down",      WSAP_VTCORE_KEY_DOWN },
        { "left",      WSAP_VTCORE_KEY_LEFT },
        { "right",     WSAP_VTCORE_KEY_RIGHT },
        { "pageup",    WSAP_VTCORE_KEY_PAGE_UP },
        { "page_up",   WSAP_VTCORE_KEY_PAGE_UP },
        { "page-up",   WSAP_VTCORE_KEY_PAGE_UP },
        { "pagedown",  WSAP_VTCORE_KEY_PAGE_DOWN },
        { "page_down", WSAP_VTCORE_KEY_PAGE_DOWN },
        { "page-down", WSAP_VTCORE_KEY_PAGE_DOWN },
    };
    for (size_t i = 0; i < sizeof(named) / sizeof(named[0]); i++) {
        if (ascii_ieq(s, len, named[i].name)) {
            ev->key = named[i].key;
            return true;
        }
    }
    if (len >= 2 && (s[0] == 'f' || s[0] == 'F')) {
        int num = 0;
        for (size_t i = 1; i < len; i++) {
            if (!isdigit((unsigned char)s[i]))
                return false;
            num = num * 10 + (s[i] - '0');
            if (num > 35)
                return false;
        }
        if (num >= 1 && num <= 35) {
            ev->key = (uint16_t)(WSAP_VTCORE_KEY_F1 + (num - 1));
            return true;
        }
    }
    if (ascii_ieq(s, len, "space")) {
        ev->codepoint = ' ';
        ev->base = ' ';
        ev->text = ' ';
        return true;
    }
    return false;
}

static bool parse_keystroke_token(const char *tok, size_t len,
                                  struct wsap_vtcore_key_event *out)
{
    if (!len)
        return false;
    struct wsap_vtcore_key_event ev = {
        .action = WSAP_VTCORE_KEY_PRESS,
    };
    const char *p = tok;
    size_t rem = len;
    while (match_mod_prefix(&p, &rem, &ev.mods))
        continue;
    if (!rem)
        return false;

    if (parse_named_key(p, rem, &ev)) {
        *out = ev;
        return true;
    }

    uint32_t cp = 0;
    int used = decode_utf8_scalar(p, rem, &cp);
    if (!used || (size_t)used != rem || cp < 0x20 || cp == 0x7F)
        return false;

    if (cp >= 'A' && cp <= 'Z') {
        ev.mods |= WSAP_VTCORE_MOD_SHIFT;
        ev.codepoint = cp + ('a' - 'A');
        ev.base = ev.codepoint;
        ev.shifted = cp;
        ev.text = cp;
    } else {
        ev.codepoint = cp;
        ev.base = cp;
        if (cp >= 'a' && cp <= 'z')
            ev.shifted = cp - ('a' - 'A');
        ev.text = (ev.mods & WSAP_VTCORE_MOD_SHIFT) && ev.shifted ? ev.shifted : cp;
    }
    *out = ev;
    return true;
}

struct wsap_term *wsap_term_create(int cols, int rows, const char *cwd,
                                   const char *cmd, const char *title)
{
    struct wsap_term *t = calloc(1, sizeof(*t));
    if (!t)
        return NULL;
    t->pty.master_fd = -1;
    t->pty.pid = -1;
    t->cols = cols > 0 ? cols : WSAP_TERM_DEFAULT_COLS;
    t->rows = rows > 0 ? rows : WSAP_TERM_DEFAULT_ROWS;

    if (title) {
        t->title = dup_cstr(title);
        if (!t->title)
            goto fail;
    }
    if (cmd && cmd[0]) {
        t->last_command = dup_cstr(cmd);
        if (!t->last_command)
            goto fail;
    }

    struct wsap_vtcore_options opt = {0};
    opt.size.x = t->cols;
    opt.size.y = t->rows;
    opt.scrollback = WSAP_VTCORE_SCROLLBACK_DEFAULT;
    opt.name = "wsap_editor";
    opt.callbacks.ud = t;
    opt.callbacks.reply = on_vt_reply;
    opt.callbacks.title = on_vt_title;
    opt.callbacks.bell = on_vt_bell;

    t->core = wsap_vtcore_new(&opt);
    if (!t->core)
        goto fail;

    t->snapshot = wsap_vtcore_snapshot_new();
    if (!t->snapshot)
        goto fail;

    struct wsap_pty_spec spec = {
        .cols = t->cols,
        .rows = t->rows,
        .cell_w = 0,
        .cell_h = 0,
        .shell_or_cmd = cmd,
        .cwd = cwd,
        .term_env = "xterm-256color",
        .extra_env = NULL,
    };
    if (wsap_pty_spawn(&t->pty, &spec) < 0)
        goto fail;

    (void)wsap_vtcore_snapshot_update(t->snapshot, t->core);
    sync_scroll_offset(t);
    return t;

fail:
    wsap_term_destroy(t);
    return NULL;
}

void wsap_term_destroy(struct wsap_term *t)
{
    if (!t)
        return;
    wsap_pty_destroy(&t->pty);
    wsap_vtcore_free(t->core);
    wsap_vtcore_snapshot_free(t->snapshot);
    wsap_vtcore_snapshot_free(t->search_snap);
    free(t->write_buf);
    free(t->title);
    free(t->last_command);
    free(t);
}

int wsap_term_fd(const struct wsap_term *t)
{
    if (!t || t->exited || t->pty.master_fd < 0)
        return -1;
    return t->pty.master_fd;
}

static bool drain_pty_reads(struct wsap_term *t, bool flush_replies,
                            bool *eof, bool *truncated)
{
    char buf[WSAP_TERM_READ_CHUNK];
    bool changed = false;
    int i;
    for (i = 0; i < WSAP_TERM_MAX_CHUNKS_PER_PUMP; i++) {
        ssize_t n = wsap_pty_read(&t->pty, buf, sizeof(buf));
        if (n > 0) {
            (void)wsap_vtcore_feed(t->core, buf, (size_t)n, 0);
            changed = true;
            if (flush_replies)
                (void)write_buf_flush(t);
        } else if (n == 0) {
            break;
        } else {
            *eof = true;
            break;
        }
    }
    *truncated = (i == WSAP_TERM_MAX_CHUNKS_PER_PUMP && !*eof);
    return changed;
}

bool wsap_term_pump(struct wsap_term *t)
{
    if (!t)
        return false;

    bool changed = false;
    bool eof = false;
    bool truncated = false;

    if (!t->exited)
        (void)write_buf_flush(t);

    if (!t->exited && t->pty.master_fd >= 0)
        changed = drain_pty_reads(t, true, &eof, &truncated);

    if (!t->exited && !truncated && (eof || t->pty.pid > 0) &&
        wsap_pty_poll_exit(&t->pty)) {
        /* Drain any output queued between the read loop and waitpid before closing master_fd. */
        if (!eof && t->pty.master_fd >= 0)
            changed = drain_pty_reads(t, false, &eof, &truncated) || changed;
        if (!truncated) {
            t->exited = true;
            t->exit_status = t->pty.exit_status;
            if (t->pty.master_fd >= 0) {
                close(t->pty.master_fd);
                t->pty.master_fd = -1;
            }
            wsap_vtcore_sync_end(t->core);
            changed = true;
        }
    }

    if (changed || t->snapshot_dirty) {
        if (t->snapshot && wsap_vtcore_snapshot_update(t->snapshot, t->core))
            t->snapshot_dirty = false;
        sync_scroll_offset(t);
        return true;
    }
    return false;
}

bool wsap_term_resize(struct wsap_term *t, int cols, int rows,
                      int cell_w, int cell_h)
{
    if (!t || cols <= 0 || rows <= 0)
        return false;
    struct wsap_vtcore_vector2i size = { cols, rows };
    if (!wsap_vtcore_resize(t->core, size))
        return false;

    wsap_vtcore_set_cell_pixels(t->core, (struct wsap_vtcore_vector2i){ cell_w, cell_h });
    t->cols = cols;
    t->rows = rows;
    t->cell_w = cell_w;
    t->cell_h = cell_h;
    t->vi_col = clamp_int(t->vi_col, 0, cols - 1);
    t->vi_row = clamp_int(t->vi_row, 0, rows - 1);

    if (!t->exited && t->pty.master_fd >= 0)
        (void)wsap_pty_resize(&t->pty, cols, rows, cell_w, cell_h);

    sync_scroll_offset(t);
    t->snapshot_dirty = true;
    return true;
}

bool wsap_term_send_text(struct wsap_term *t, const char *utf8, size_t len)
{
    if (!t || t->exited || (!utf8 && len > 0))
        return false;
    if (!len)
        return true;
    return queue_and_flush(t, utf8, len);
}

bool wsap_term_send_paste(struct wsap_term *t, const char *utf8, size_t len)
{
    if (!t || t->exited || (!utf8 && len > 0))
        return false;
    if (!len)
        return true;
    if (len > SIZE_MAX - WSAP_VTCORE_PASTE_EXTRA)
        return false;

    size_t cap = len + WSAP_VTCORE_PASTE_EXTRA;
    char stack_buf[1024];
    char *buf = cap <= sizeof(stack_buf) ? stack_buf : malloc(cap);
    if (!buf)
        return false;

    struct wsap_vtcore_modes modes = wsap_vtcore_modes(t->core);
    struct wsap_vtcore_input_result res =
        wsap_vtcore_input_encode_paste(&modes, utf8, len, buf, cap);

    bool ok = false;
    if (res.status == WSAP_VTCORE_INPUT_BYTES)
        ok = queue_and_flush(t, buf, res.len);
    else if (res.status == WSAP_VTCORE_INPUT_CONSUMED)
        ok = true;

    if (buf != stack_buf)
        free(buf);
    return ok;
}

bool wsap_term_send_key(struct wsap_term *t,
                        const struct wsap_vtcore_key_event *ev)
{
    if (!t || t->exited || !ev)
        return false;
    return send_encoded_key(t, ev, true);
}

bool wsap_term_send_keystroke_spec(struct wsap_term *t, const char *spec)
{
    if (!t || t->exited || !spec || !spec[0])
        return false;

    struct wsap_vtcore_key_event stack_evs[16];
    struct wsap_vtcore_key_event *evs = stack_evs;
    size_t count = 0;
    size_t cap = sizeof(stack_evs) / sizeof(stack_evs[0]);
    bool ok = false;

    const char *p = spec;
    while (*p) {
        while (*p && isspace((unsigned char)*p))
            p++;
        if (!*p)
            break;
        const char *start = p;
        while (*p && !isspace((unsigned char)*p))
            p++;
        if (count == cap) {
            if (cap > SIZE_MAX / 2 / sizeof(*evs))
                goto out;
            size_t next_cap = cap * 2;
            struct wsap_vtcore_key_event *grown = (evs == stack_evs)
                ? malloc(next_cap * sizeof(*evs))
                : realloc(evs, next_cap * sizeof(*evs));
            if (!grown)
                goto out;
            if (evs == stack_evs)
                memcpy(grown, stack_evs, count * sizeof(*evs));
            evs = grown;
            cap = next_cap;
        }
        if (!parse_keystroke_token(start, (size_t)(p - start), &evs[count]))
            goto out;
        count++;
    }
    if (!count)
        goto out;

    ok = true;
    for (size_t i = 0; i < count; i++) {
        if (!send_encoded_key(t, &evs[i], false)) {
            ok = false;
            break;
        }
    }

out:
    if (evs != stack_evs)
        free(evs);
    return ok;
}

void wsap_term_clear(struct wsap_term *t)
{
    if (!t)
        return;
    wsap_term_clear_selection(t);
    wsap_vtcore_scroll_to(t->core, 0);
    static const char seq[] = "\033[3J\033[2J\033[H";
    (void)wsap_vtcore_feed(t->core, seq, sizeof(seq) - 1, 0);
    t->vi_row = 0;
    t->vi_col = 0;
    t->scroll_offset = 0;
    t->snapshot_dirty = true;
}

void wsap_term_scroll_lines(struct wsap_term *t, int delta)
{
    if (!t || !delta)
        return;
    wsap_vtcore_scroll(t->core, delta);
    sync_scroll_offset(t);
    t->snapshot_dirty = true;
}

void wsap_term_scroll_page(struct wsap_term *t, int dir)
{
    if (!t || !dir)
        return;
    int page = t->rows > 1 ? t->rows - 1 : 1;
    int64_t delta = (int64_t)dir * (int64_t)page;
    if (delta > INT_MAX)
        delta = INT_MAX;
    else if (delta < INT_MIN)
        delta = INT_MIN;
    wsap_term_scroll_lines(t, (int)delta);
}

void wsap_term_scroll_to_top(struct wsap_term *t)
{
    if (!t)
        return;
    struct wsap_vtcore_scrollback sb = wsap_vtcore_scrollback(t->core);
    wsap_vtcore_scroll_to(t->core, sb.total);
    sync_scroll_offset(t);
    t->snapshot_dirty = true;
}

void wsap_term_scroll_to_bottom(struct wsap_term *t)
{
    if (!t)
        return;
    wsap_vtcore_scroll_to(t->core, 0);
    sync_scroll_offset(t);
    t->snapshot_dirty = true;
}

int wsap_term_scroll_offset(const struct wsap_term *t)
{
    if (!t)
        return 0;
    return wsap_vtcore_scrollback(t->core).offset;
}

void wsap_term_set_selection(struct wsap_term *t, int c1, int r1,
                             int c2, int r2)
{
    if (!t || t->cols <= 0 || t->rows <= 0)
        return;
    c1 = clamp_int(c1, 0, t->cols - 1);
    r1 = clamp_int(r1, 0, t->rows - 1);
    c2 = clamp_int(c2, 0, t->cols - 1);
    r2 = clamp_int(r2, 0, t->rows - 1);

    if (r1 > r2 || (r1 == r2 && c1 > c2)) {
        int tc = c1;
        int tr = r1;
        c1 = c2;
        r1 = r2;
        c2 = tc;
        r2 = tr;
    }

    t->sel_start_col = c1;
    t->sel_start_row = r1;
    t->sel_end_col = c2;
    t->sel_end_row = r2;
    t->has_selection = true;

    /* Pass right_half=true on the end cell so wsap_vtcore includes it. */
    (void)wsap_vtcore_select_start(t->core,
                                   (struct wsap_vtcore_vector2i){ c1, r1 },
                                   false, WSAP_VTCORE_SELECT_CELL);
    (void)wsap_vtcore_select_extend(t->core,
                                    (struct wsap_vtcore_vector2i){ c2, r2 },
                                    true);
    t->snapshot_dirty = true;
}

void wsap_term_select_start(struct wsap_term *t, int col, int row,
                            bool right_half, enum wsap_vtcore_select_unit unit)
{
    if (!t || !t->core || t->cols <= 0 || t->rows <= 0)
        return;
    col = clamp_int(col, 0, t->cols - 1);
    row = clamp_int(row, 0, t->rows - 1);
    (void)wsap_vtcore_select_start(t->core,
                                   (struct wsap_vtcore_vector2i){ col, row },
                                   right_half, unit);
    t->has_selection = wsap_vtcore_has_selection(t->core);
    t->snapshot_dirty = true;
}

void wsap_term_select_extend(struct wsap_term *t, int col, int row,
                             bool right_half)
{
    if (!t || !t->core || t->cols <= 0 || t->rows <= 0)
        return;
    col = clamp_int(col, 0, t->cols - 1);
    row = clamp_int(row, 0, t->rows - 1);
    (void)wsap_vtcore_select_extend(t->core,
                                    (struct wsap_vtcore_vector2i){ col, row },
                                    right_half);
    t->has_selection = wsap_vtcore_has_selection(t->core);
    t->snapshot_dirty = true;
}

void wsap_term_select_all(struct wsap_term *t)
{
    if (!t || !t->core || t->cols <= 0 || t->rows <= 0)
        return;
    wsap_term_set_selection(t, 0, 0, t->cols - 1, t->rows - 1);
}

bool wsap_term_mouse_reporting(const struct wsap_term *t)
{
    if (!t || !t->core)
        return false;
    return wsap_vtcore_modes(t->core).mouse != WSAP_VTCORE_MOUSE_OFF;
}

bool wsap_term_send_mouse(struct wsap_term *t,
                          const struct wsap_vtcore_mouse_event *ev)
{
    if (!t || !t->core || t->exited || !ev)
        return false;
    struct wsap_vtcore_modes modes = wsap_vtcore_modes(t->core);
    if (modes.mouse == WSAP_VTCORE_MOUSE_OFF)
        return false;
    char buf[64];
    struct wsap_vtcore_input_result res =
        wsap_vtcore_input_encode_mouse(ev, &modes, buf, sizeof(buf));
    if (res.status == WSAP_VTCORE_INPUT_BYTES && res.len > 0u)
        return queue_and_flush(t, buf, res.len);
    return res.status == WSAP_VTCORE_INPUT_CONSUMED;
}

char *wsap_term_link_at(const struct wsap_term *t, int col, int row)
{
    if (!t || !t->core || t->cols <= 0 || t->rows <= 0)
        return NULL;
    col = clamp_int(col, 0, t->cols - 1);
    row = clamp_int(row, 0, t->rows - 1);
    char *vt_url = wsap_vtcore_link_at(t->core,
                                       (struct wsap_vtcore_vector2i){ col, row });
    if (!vt_url)
        return NULL;
    char *copy = dup_cstr(vt_url);
    wsap_vtcore_text_free(vt_url);
    return copy;
}

void wsap_term_clear_selection(struct wsap_term *t)
{
    if (!t)
        return;
    wsap_vtcore_select_clear(t->core);
    t->has_selection = false;
    t->sel_start_col = 0;
    t->sel_start_row = 0;
    t->sel_end_col = 0;
    t->sel_end_row = 0;
    t->snapshot_dirty = true;
}

char *wsap_term_copy_selection(const struct wsap_term *t)
{
    if (!t)
        return NULL;
    char *vt_text = wsap_vtcore_selection_text(t->core);
    if (!vt_text)
        return NULL;
    char *copy = dup_cstr(vt_text);
    wsap_vtcore_text_free(vt_text);
    return copy;
}

void wsap_term_toggle_vi_mode(struct wsap_term *t)
{
    if (!t)
        return;
    t->vi_mode = !t->vi_mode;
    t->vi_visual = 0;
    t->vi_pending_g = false;
    if (t->vi_mode) {
        struct wsap_vtcore_cursor cur = wsap_vtcore_cursor(t->core);
        t->vi_col = clamp_int(cur.pos.x, 0, t->cols > 0 ? t->cols - 1 : 0);
        t->vi_row = clamp_int(cur.pos.y, 0, t->rows > 0 ? t->rows - 1 : 0);
    }
}

bool wsap_term_is_vi_mode(const struct wsap_term *t)
{
    return t && t->vi_mode;
}

static void vi_update_visual(struct wsap_term *t)
{
    if (t->vi_visual != 0 && t->core && t->cols > 0 && t->rows > 0) {
        wsap_term_select_extend(t, t->vi_col, t->vi_row, true);
    }
}

void wsap_term_vi_move(struct wsap_term *t, int dx, int dy)
{
    if (!t || !t->vi_mode || t->cols <= 0 || t->rows <= 0)
        return;

    int64_t nx = (int64_t)t->vi_col + (int64_t)dx;
    if (nx < 0)
        nx = 0;
    else if (nx >= t->cols)
        nx = t->cols - 1;
    t->vi_col = (int)nx;

    int64_t ny = (int64_t)t->vi_row + (int64_t)dy;
    if (ny < 0) {
        int64_t up = -ny;
        if (up > INT_MAX)
            up = INT_MAX;
        wsap_term_scroll_lines(t, (int)up);
        ny = 0;
    } else if (ny >= t->rows) {
        int64_t down = ny - (t->rows - 1);
        if (down > INT_MAX)
            down = INT_MAX;
        wsap_term_scroll_lines(t, -(int)down);
        ny = t->rows - 1;
    }
    t->vi_row = (int)ny;
    vi_update_visual(t);
}

static int vi_char_class(const struct wsap_vtcore_cell *cell)
{
    if (!cell || cell->text == 0u)
        return 0; /* whitespace */
    if (cell->text & WSAP_VTCORE_TEXT_CLUSTER)
        return 2; /* word */
    uint32_t cp = cell->text;
    if (cp == ' ' || cp == '\t' || cp == '\r' || cp == '\n')
        return 0;
    if (cp >= 0x80u || cp == '_' ||
        (cp >= '0' && cp <= '9') ||
        (cp >= 'A' && cp <= 'Z') ||
        (cp >= 'a' && cp <= 'z')) {
        return 2;
    }
    return 1; /* punctuation */
}

static int vi_row_class(const struct wsap_vtcore_snapshot *snap, int row, int col, int cols)
{
    const struct wsap_vtcore_cell *cells = wsap_vtcore_snapshot_row(snap, row);
    if (!cells || col < 0 || col >= cols)
        return 0;
    return vi_char_class(&cells[col]);
}

void wsap_term_vi_word_next(struct wsap_term *t, bool end_of_word)
{
    if (!t || !t->vi_mode || t->cols <= 0 || t->rows <= 0)
        return;
    const struct wsap_vtcore_snapshot *snap = wsap_term_snapshot(t);
    if (!snap)
        return;
    int col = t->vi_col;
    int row = t->vi_row;
    if (end_of_word) {
        int c0 = col;
        int r0 = row;
        int cls = vi_row_class(snap, row, col, t->cols);
        /* Move at least one cell forward so repeated 'e' advances to the next word. */
        if (col + 1 < t->cols) {
            col++;
        } else if (row + 1 < t->rows) {
            row++;
            col = 0;
        }
        while (row < t->rows && vi_row_class(snap, row, col, t->cols) == 0) {
            col++;
            if (col >= t->cols) {
                col = 0;
                row++;
            }
        }
        if (row >= t->rows) {
            t->vi_col = c0;
            t->vi_row = r0;
            return;
        }
        cls = vi_row_class(snap, row, col, t->cols);
        while (col + 1 < t->cols && vi_row_class(snap, row, col + 1, t->cols) == cls) {
            col++;
        }
        t->vi_col = col;
        t->vi_row = row;
        vi_update_visual(t);
        return;
    }

    int cls = vi_row_class(snap, row, col, t->cols);
    while (row < t->rows && cls != 0 && vi_row_class(snap, row, col, t->cols) == cls) {
        col++;
        if (col >= t->cols) {
            col = 0;
            row++;
            break;
        }
    }
    while (row < t->rows && vi_row_class(snap, row, col, t->cols) == 0) {
        col++;
        if (col >= t->cols) {
            col = 0;
            row++;
        }
    }
    if (row >= t->rows) {
        row = t->rows - 1;
        col = t->cols - 1;
    }
    t->vi_col = col;
    t->vi_row = row;
    vi_update_visual(t);
}

void wsap_term_vi_word_prev(struct wsap_term *t)
{
    if (!t || !t->vi_mode || t->cols <= 0 || t->rows <= 0)
        return;
    const struct wsap_vtcore_snapshot *snap = wsap_term_snapshot(t);
    if (!snap)
        return;
    int col = t->vi_col;
    int row = t->vi_row;
    if (col > 0) {
        col--;
    } else if (row > 0) {
        row--;
        col = t->cols - 1;
    } else {
        t->vi_col = 0;
        t->vi_row = 0;
        vi_update_visual(t);
        return;
    }
    while (row >= 0 && vi_row_class(snap, row, col, t->cols) == 0) {
        if (col > 0) {
            col--;
        } else {
            row--;
            col = t->cols - 1;
        }
    }
    if (row < 0) {
        t->vi_col = 0;
        t->vi_row = 0;
        vi_update_visual(t);
        return;
    }
    int cls = vi_row_class(snap, row, col, t->cols);
    while (col > 0 && vi_row_class(snap, row, col - 1, t->cols) == cls) {
        col--;
    }
    t->vi_col = col;
    t->vi_row = row;
    vi_update_visual(t);
}

void wsap_term_vi_line_end(struct wsap_term *t)
{
    if (!t || !t->vi_mode || t->cols <= 0 || t->rows <= 0)
        return;
    const struct wsap_vtcore_snapshot *snap = wsap_term_snapshot(t);
    if (!snap)
        return;
    int last = 0;
    for (int x = t->cols - 1; x >= 0; x--) {
        if (vi_row_class(snap, t->vi_row, x, t->cols) != 0) {
            last = x;
            break;
        }
    }
    t->vi_col = last;
    vi_update_visual(t);
}

void wsap_term_vi_jump_top(struct wsap_term *t)
{
    if (!t || !t->vi_mode || t->cols <= 0 || t->rows <= 0)
        return;
    wsap_term_scroll_to_top(t);
    t->vi_row = 0;
    t->vi_col = 0;
    vi_update_visual(t);
}

void wsap_term_vi_jump_bottom(struct wsap_term *t)
{
    if (!t || !t->vi_mode || t->cols <= 0 || t->rows <= 0)
        return;
    wsap_term_scroll_to_bottom(t);
    t->vi_row = t->rows - 1;
    t->vi_col = 0;
    vi_update_visual(t);
}

void wsap_term_vi_half_page(struct wsap_term *t, int dir)
{
    if (!t || !t->vi_mode || !dir || t->rows <= 0)
        return;
    int half = t->rows / 2;
    if (half < 1)
        half = 1;
    if (dir < 0) {
        wsap_term_scroll_lines(t, half);
    } else {
        wsap_term_scroll_lines(t, -half);
    }
    vi_update_visual(t);
}

void wsap_term_vi_set_visual(struct wsap_term *t, int mode)
{
    if (!t || !t->vi_mode || t->cols <= 0 || t->rows <= 0)
        return;
    if (mode <= 0) {
        t->vi_visual = 0;
        wsap_term_clear_selection(t);
        return;
    }
    t->vi_visual = (mode == 2) ? 2 : 1;
    wsap_term_select_start(t, t->vi_col, t->vi_row, false,
                           t->vi_visual == 2 ? WSAP_VTCORE_SELECT_LINE
                                             : WSAP_VTCORE_SELECT_CELL);
}

void wsap_term_scroll_to_hist_row(struct wsap_term *t, int hist_row)
{
    if (!t || !t->core || t->rows <= 0)
        return;
    struct wsap_vtcore_scrollback sb = wsap_vtcore_scrollback(t->core);
    int target = hist_row - t->rows / 2;
    if (target < 0)
        target = 0;
    if (target > sb.total)
        target = sb.total;
    wsap_vtcore_scroll_to(t->core, target);
    sync_scroll_offset(t);
    t->snapshot_dirty = true;
}

void wsap_term_vi_goto_hist(struct wsap_term *t, int hist_row, int col)
{
    if (!t || !t->core || t->cols <= 0 || t->rows <= 0)
        return;
    wsap_term_scroll_to_hist_row(t, hist_row);
    int view_row = t->scroll_offset + (t->rows - 1) - hist_row;
    t->vi_row = clamp_int(view_row, 0, t->rows - 1);
    t->vi_col = clamp_int(col, 0, t->cols - 1);
    vi_update_visual(t);
}

static size_t encode_utf8_term(uint32_t cp, char out[4])
{
    if (cp == 0u || cp > 0x10FFFFu)
        return 0u;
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

static bool match_bytes(const char *hay, size_t hay_len, const char *needle,
                        size_t needle_len, bool case_sensitive)
{
    if (needle_len > hay_len)
        return false;
    if (case_sensitive)
        return memcmp(hay, needle, needle_len) == 0;
    for (size_t i = 0u; i < needle_len; i++) {
        if (tolower((unsigned char)hay[i]) != tolower((unsigned char)needle[i]))
            return false;
    }
    return true;
}

struct term_logical_line {
    char *text;
    int *hist_of_byte;
    int *col_of_byte;
    int *end_col_of_byte;
    size_t len;
    size_t cap;
};

static bool logical_line_reserve(struct term_logical_line *ln, size_t extra)
{
    const size_t max_line_bytes = 65536u;
    if (ln->len >= max_line_bytes)
        return false;
    if (extra > max_line_bytes - ln->len)
        return false;
    size_t need = ln->len + extra;
    if (need <= ln->cap)
        return true;
    size_t next = ln->cap ? ln->cap : 512u;
    while (next < need) {
        next = (next > max_line_bytes / 2u) ? max_line_bytes : next * 2u;
    }
    char *nt = realloc(ln->text, next);
    if (!nt)
        return false;
    ln->text = nt;
    int *nh = realloc(ln->hist_of_byte, next * sizeof(*nh));
    if (!nh)
        return false;
    ln->hist_of_byte = nh;
    int *nc = realloc(ln->col_of_byte, next * sizeof(*nc));
    if (!nc)
        return false;
    ln->col_of_byte = nc;
    int *ne = realloc(ln->end_col_of_byte, next * sizeof(*ne));
    if (!ne)
        return false;
    ln->end_col_of_byte = ne;
    ln->cap = next;
    return true;
}

static void logical_line_free(struct term_logical_line *ln)
{
    free(ln->text);
    free(ln->hist_of_byte);
    free(ln->col_of_byte);
    free(ln->end_col_of_byte);
    memset(ln, 0, sizeof(*ln));
}

static bool logical_line_append_row(struct term_logical_line *ln,
                                    const struct wsap_vtcore_snapshot *snap,
                                    int y, int cols, int hist_row)
{
    const struct wsap_vtcore_cell *cells = wsap_vtcore_snapshot_row(snap, y);
    if (!cells || cols <= 0)
        return false;
    for (int x = 0; x < cols; x++) {
        const struct wsap_vtcore_cell *c = &cells[x];
        /* Skip both wrap pads (width 1, WRAP_PAD attr) and trailing halves of
         * wide characters (width 0) so joined logical lines match seamlessly. */
        if (c->width == 0 || (c->attrs & WSAP_VTCORE_ATTR_WRAP_PAD) != 0u)
            continue;
        int cell_end = x + (c->width > 1 ? c->width : 1);
        char utf8[16];
        size_t n = 0u;
        if (c->text == 0u) {
            utf8[0] = ' ';
            n = 1u;
        } else if (c->text & WSAP_VTCORE_TEXT_CLUSTER) {
            int cc = 0;
            const uint32_t *cps = wsap_vtcore_snapshot_cluster_direct(snap, c->text, &cc);
            for (int i = 0; cps && i < cc && n + 4u <= sizeof(utf8); i++) {
                n += encode_utf8_term(cps[i], utf8 + n);
            }
            if (n == 0u) {
                utf8[0] = ' ';
                n = 1u;
            }
        } else {
            n = encode_utf8_term(c->text, utf8);
            if (n == 0u) {
                utf8[0] = ' ';
                n = 1u;
            }
        }
        if (!logical_line_reserve(ln, n))
            return false;
        for (size_t k = 0u; k < n; k++) {
            ln->text[ln->len + k] = utf8[k];
            ln->hist_of_byte[ln->len + k] = hist_row;
            ln->col_of_byte[ln->len + k] = x;
            ln->end_col_of_byte[ln->len + k] = cell_end;
        }
        ln->len += n;
    }
    return true;
}

static size_t flush_logical_line(struct term_logical_line *ln,
                                 const char *query, size_t qlen,
                                 bool case_sensitive,
                                 struct wsap_term_match *out, size_t max_out,
                                 size_t count, bool *truncated)
{
    for (size_t i = 0u; i + qlen <= ln->len;) {
        if (match_bytes(ln->text + i, ln->len - i, query, qlen, case_sensitive)) {
            if (count >= max_out) {
                if (truncated)
                    *truncated = true;
                break;
            }
            size_t last = i + qlen - 1u;
            int sh = ln->hist_of_byte[i];
            int eh = ln->hist_of_byte[last];
            int sc = ln->col_of_byte[i];
            int ec = ln->end_col_of_byte[last];
            if (eh == sh && ec <= sc)
                ec = sc + 1;
            out[count++] = (struct wsap_term_match){
                .hist_row = sh,
                .start_col = sc,
                .end_col = ec,
                .end_hist_row = eh,
            };
            i += qlen;
        } else {
            i++;
        }
    }
    ln->len = 0u;
    return count;
}

size_t wsap_term_search_scrollback(struct wsap_term *t, const char *query,
                                   bool case_sensitive,
                                   struct wsap_term_match *out, size_t max_out,
                                   bool *out_truncated)
{
    if (out_truncated)
        *out_truncated = false;
    if (!t || !t->core || !query || !query[0] || !out || max_out == 0u ||
        t->cols <= 0 || t->rows <= 0) {
        return 0u;
    }
    if (!t->search_snap) {
        t->search_snap = wsap_vtcore_snapshot_new();
        if (!t->search_snap)
            return 0u;
    }
    size_t qlen = strlen(query);
    struct wsap_vtcore_scrollback sb = wsap_vtcore_scrollback(t->core);
    int orig_offset = sb.offset;
    int max_history = sb.total;
    const int history_cap = 10000;
    if (max_history > history_cap) {
        max_history = history_cap;
        if (out_truncated)
            *out_truncated = true;
    }

    struct term_logical_line logical = { 0 };
    size_t count = 0u;
    int total_rows = max_history + t->rows;
    /* Page downward from oldest to newest so matches stay ordered top-to-bottom
     * and soft-wrapped rows accumulate seamlessly across snapshot pages. */
    for (int top_hist = total_rows - 1; top_hist >= 0; top_hist -= t->rows) {
        int page_off = top_hist - (t->rows - 1);
        if (page_off < 0)
            page_off = 0;
        if (page_off > max_history)
            page_off = max_history;
        wsap_vtcore_scroll_to(t->core, page_off);
        if (!wsap_vtcore_snapshot_update(t->search_snap, t->core))
            break;
        int y_start = page_off + (t->rows - 1) - top_hist;
        if (y_start < 0)
            y_start = 0;
        for (int y = y_start; y < t->rows; y++) {
            int hist_row = page_off + (t->rows - 1 - y);
            if (hist_row < 0 || hist_row > total_rows - 1)
                continue;
            bool fits = logical_line_append_row(&logical, t->search_snap, y, t->cols, hist_row);
            bool wrapped = fits && hist_row > 0 &&
                           wsap_vtcore_snapshot_row_wrapped(t->search_snap, y);
            if (!wrapped) {
                count = flush_logical_line(&logical, query, qlen, case_sensitive,
                                           out, max_out, count, out_truncated);
                if (count >= max_out)
                    goto done;
            }
        }
        if (page_off == 0)
            break;
    }
    if (logical.len > 0u && count < max_out) {
        count = flush_logical_line(&logical, query, qlen, case_sensitive,
                                   out, max_out, count, out_truncated);
    }

done:
    logical_line_free(&logical);
    wsap_vtcore_scroll_to(t->core, orig_offset);
    sync_scroll_offset(t);
    return count;
}

void wsap_term_set_theme(struct wsap_term *t,
                         const struct wsap_vtcore_theme *theme)
{
    if (!t || !theme)
        return;
    wsap_vtcore_set_theme(t->core, theme);
    t->snapshot_dirty = true;
}

const struct wsap_vtcore_snapshot *wsap_term_snapshot(struct wsap_term *t)
{
    if (!t || !t->snapshot)
        return NULL;
    if (t->snapshot_dirty) {
        if (wsap_vtcore_snapshot_update(t->snapshot, t->core))
            t->snapshot_dirty = false;
        sync_scroll_offset(t);
    }
    return t->snapshot;
}

bool wsap_term_run_command(struct wsap_term *t, const char *cmdline)
{
    if (!t || t->exited || !cmdline || !cmdline[0])
        return false;

    char *saved = dup_cstr(cmdline);
    if (!saved)
        return false;
    free(t->last_command);
    t->last_command = saved;

    size_t len = strlen(cmdline);
    if (!write_buf_append(t, cmdline, len) || !write_buf_append(t, "\r", 1))
        return false;
    return write_buf_flush(t);
}
