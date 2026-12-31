#define _GNU_SOURCE

#include "terminal/terminal.h"
#include "platform/bytes.h"
#include "platform/path.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/ioctl.h>
#include <sys/mman.h>
#endif
#include "platform/clock.h"
#include <unistd.h>
#include <wsap_vtcore/unicode/grapheme.h>
#include <wsap_vtcore/unicode/width.h>

#if defined(__linux__)
#include <sys/eventfd.h>
#endif

static void term_search_cache_free(struct wsap_term_search_cache *cache);

#define WSAP_TERM_DEFAULT_COLS 80
#define WSAP_TERM_DEFAULT_ROWS 24
#define WSAP_TERM_READ_CHUNK (256u * 1024u)
#define WSAP_TERM_FEED_PIECE (64u * 1024u)
#define WSAP_TERM_WAKE_BYTES (32u * 1024u)
#define WSAP_TERM_BATCH_SMALL_READ 1024u
#define WSAP_TERM_BATCH_TARGET (32u * 1024u)
#define WSAP_TERM_FLOOD_ENTER_BYTES (64u * 1024u)
#define WSAP_TERM_FLOOD_COALESCE_NS (8ULL * 1000000ULL)
#define WSAP_TERM_CHECK_STRIDE_MAX (1024u * 1024u)
#define WSAP_TERM_PASS_BYTES (2u * 1024u * 1024u)
#define WSAP_TERM_WRITE_BUDGET (64u * 1024u)
#define WSAP_TERM_REPLY_LIMIT (64u * 1024u)
#define WSAP_TERM_SYNC_MAX_NS (1000ULL * 1000000ULL)
#define WSAP_TERM_LEGACY_CHUNK 8192
#define WSAP_TERM_LEGACY_MAX_CHUNKS 64

static _Thread_local bool tls_in_worker_feed;

#ifdef _WIN32
static int create_wakeup_fd(int *wr_fd)
{
    HANDLE event = CreateEventW(NULL, TRUE, FALSE, NULL);
    int fd = event ? HandleToLong(event) : -1;
    if (wr_fd) *wr_fd = fd;
    return fd;
}

static void close_wakeup_fd(int *rd_fd, int *wr_fd)
{
    if (*rd_fd >= 0) CloseHandle(LongToHandle(*rd_fd));
    *rd_fd = *wr_fd = -1;
}

static void signal_wakeup_fd(int fd)
{
    if (fd >= 0) SetEvent(LongToHandle(fd));
}

static void drain_wakeup_fd(int fd)
{
    if (fd >= 0) ResetEvent(LongToHandle(fd));
}
#else
static int create_wakeup_fd(int *wr_fd)
{
    if (wr_fd)
        *wr_fd = -1;
#if defined(__linux__)
    int efd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (efd >= 0) {
        if (wr_fd)
            *wr_fd = efd;
        return efd;
    }
#endif
    int fds[2] = { -1, -1 };
#if defined(__linux__)
    if (pipe2(fds, O_NONBLOCK | O_CLOEXEC) < 0)
        return -1;
#else
    if (pipe(fds) < 0)
        return -1;
    for (int i = 0; i < 2; i++) {
        int fl = fcntl(fds[i], F_GETFL, 0);
        if (fl < 0 || fcntl(fds[i], F_SETFL, fl | O_NONBLOCK) < 0 ||
            fcntl(fds[i], F_SETFD, FD_CLOEXEC) < 0) {
            close(fds[0]);
            close(fds[1]);
            return -1;
        }
    }
#endif
    if (wr_fd)
        *wr_fd = fds[1];
    return fds[0];
}

static void close_wakeup_fd(int *rd_fd, int *wr_fd)
{
    int r = rd_fd ? *rd_fd : -1;
    int w = wr_fd ? *wr_fd : -1;
    if (r >= 0)
        close(r);
    if (w >= 0 && w != r)
        close(w);
    if (rd_fd)
        *rd_fd = -1;
    if (wr_fd)
        *wr_fd = -1;
}

static void signal_wakeup_fd(int fd)
{
    if (fd < 0)
        return;
    uint64_t one = 1u;
    ssize_t n;
    do {
        n = write(fd, &one, sizeof(one));
    } while (n < 0 && errno == EINTR);
    (void)n;
}

static void drain_wakeup_fd(int fd)
{
    if (fd < 0)
        return;
    char drain[64];
    for (;;) {
        ssize_t n = read(fd, drain, sizeof(drain));
        if (n > 0)
            continue;
        if (n < 0 && errno == EINTR)
            continue;
        break;
    }
}

#endif

static void term_wake_main(struct wsap_term *t)
{
    if (!t || !t->sync_init)
        return;
    /* Establish seq_cst ordering between prior release writes (feed_seq,
     * host_mailbox_dirty, worker_eof) and wake_pending via seq_cst RMW. */
    if (atomic_exchange_explicit(&t->wake_pending, 1, memory_order_seq_cst) != 0)
        return;
    signal_wakeup_fd(t->wake_wr);
    void (*cb)(void *) = NULL;
    void *ud = NULL;
    pthread_mutex_lock(&t->host_lock);
    cb = t->wake_cb;
    ud = t->wake_cb_ud;
    if (cb)
        cb(ud);
    pthread_mutex_unlock(&t->host_lock);
}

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

static bool write_buf_append_locked(struct wsap_term *t, const char *data, size_t len)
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

/* Returns 1 when drained, 0 when EAGAIN left bytes queued, or -1 on fatal error.
 * Caller holds t->write_lock when t->sync_init is true. */
static int write_buf_flush_locked(struct wsap_term *t, int fd)
{
    size_t budget = WSAP_TERM_WRITE_BUDGET;
    while (t->write_head < t->write_len && budget > 0u) {
        if (fd < 0
#ifdef _WIN32
            || t->pty.child.in == WSAP_NO_PIPE
#endif
        ) {
            t->write_head = 0;
            t->write_len = 0;
            if (t->sync_init)
                atomic_store_explicit(&t->write_pending, false, memory_order_release);
            return -1;
        }
        size_t rem = t->write_len - t->write_head;
        size_t to_write = rem < budget ? rem : budget;
        ssize_t n;
        do {
#ifdef _WIN32
            n = wsap_pipe_write(t->pty.child.in, t->write_buf + t->write_head, to_write);
#else
            n = write(fd, t->write_buf + t->write_head, to_write);
#endif
        } while (n < 0 && errno == EINTR);
        if (n > 0) {
            t->write_head += (size_t)n;
            budget = (size_t)n < budget ? budget - (size_t)n : 0u;
        } else if (n == 0 || (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))) {
            if (t->sync_init)
                atomic_store_explicit(&t->write_pending, true, memory_order_release);
            return 0;
        } else {
            t->write_head = 0;
            t->write_len = 0;
            if (t->sync_init)
                atomic_store_explicit(&t->write_pending, false, memory_order_release);
            return -1;
        }
    }
    if (t->write_head == t->write_len) {
        t->write_head = 0;
        t->write_len = 0;
        if (t->write_cap > 4096u) {
            free(t->write_buf);
            t->write_buf = NULL;
            t->write_cap = 0u;
        }
        if (t->sync_init)
            atomic_store_explicit(&t->write_pending, false, memory_order_release);
        return 1;
    }
    if (t->sync_init)
        atomic_store_explicit(&t->write_pending, true, memory_order_release);
    return 0;
}

static bool write_buf_flush(struct wsap_term *t)
{
    if (!t->sync_init)
        return write_buf_flush_locked(t, t->exited ? -1 : t->pty.master_fd) >= 0;
    pthread_mutex_lock(&t->write_lock);
    int rc = write_buf_flush_locked(t, t->exited ? -1 : t->pty.master_fd);
    pthread_mutex_unlock(&t->write_lock);
    if (rc == 0 && t->worker_active)
        signal_wakeup_fd(t->req_wr);
    return rc >= 0;
}

static int worker_flush_writes(struct wsap_term *t, int fd)
{
    if (!atomic_load_explicit(&t->write_pending, memory_order_acquire))
        return 1;
    pthread_mutex_lock(&t->write_lock);
    int rc = write_buf_flush_locked(t, fd);
    pthread_mutex_unlock(&t->write_lock);
    return rc;
}

static bool queue_and_flush(struct wsap_term *t, const char *data, size_t len)
{
    if (!t->sync_init) {
        if (!write_buf_append_locked(t, data, len))
            return false;
        return write_buf_flush_locked(t, t->exited ? -1 : t->pty.master_fd) >= 0;
    }
    pthread_mutex_lock(&t->write_lock);
    bool appended = write_buf_append_locked(t, data, len);
    int rc = appended ? write_buf_flush_locked(t, t->exited ? -1 : t->pty.master_fd) : -1;
    pthread_mutex_unlock(&t->write_lock);
    if (rc == 0 && t->worker_active)
        signal_wakeup_fd(t->req_wr);
    return appended && rc >= 0;
}

static bool host_mailbox_is_empty(const struct wsap_term *t)
{
    return !t->has_pending_title && !t->pending_bell;
}

/* wsap_vtcore invokes callbacks under its internal lock, so callbacks only
 * mutate mailbox/buffer fields under leaf locks (never re-entering wsap_vtcore
 * or performing blocking syscalls). */
static void on_vt_reply(void *ud, const char *bytes, size_t len)
{
    struct wsap_term *t = ud;
    if (!t || !bytes || !len)
        return;
    if (!t->sync_init) {
        if (!t->exited)
            (void)write_buf_append_locked(t, bytes, len);
        return;
    }
    if (atomic_load_explicit(&t->worker_eof, memory_order_relaxed) ||
        atomic_load_explicit(&t->worker_stop, memory_order_relaxed)) {
        return;
    }
    bool notify_worker = false;
    pthread_mutex_lock(&t->write_lock);
    size_t pending = t->write_len - t->write_head;
    if (len <= WSAP_TERM_REPLY_LIMIT && pending <= WSAP_TERM_REPLY_LIMIT - len &&
        write_buf_append_locked(t, bytes, len)) {
        atomic_store_explicit(&t->write_pending, true, memory_order_release);
        notify_worker = t->worker_active && !tls_in_worker_feed;
    }
    pthread_mutex_unlock(&t->write_lock);
    if (notify_worker)
        signal_wakeup_fd(t->req_wr);
}

static void on_vt_title(void *ud, const char *title)
{
    struct wsap_term *t = ud;
    if (!t)
        return;
    const char *src = title ? title : "";
    if (!t->sync_init) {
        char *copy = dup_cstr(src);
        if (!copy)
            return;
        free(t->title);
        t->title = copy;
        return;
    }
    size_t len = strlen(src);
    pthread_mutex_lock(&t->host_lock);
    bool was_empty = host_mailbox_is_empty(t);
    if (len > 0u) {
        if (len + 1u > t->pending_title_cap) {
            size_t cap = len + 1u < 64u ? 64u : len + 1u;
            char *buf = realloc(t->pending_title, cap);
            if (!buf) {
                pthread_mutex_unlock(&t->host_lock);
                return;
            }
            t->pending_title = buf;
            t->pending_title_cap = cap;
        }
        memcpy(t->pending_title, src, len + 1u);
    }
    t->pending_title_len = len;
    t->has_pending_title = true;
    atomic_store_explicit(&t->host_mailbox_dirty, true, memory_order_release);
    pthread_mutex_unlock(&t->host_lock);
    if (was_empty)
        term_wake_main(t);
}

static void on_vt_bell(void *ud)
{
    struct wsap_term *t = ud;
    if (!t)
        return;
    if (!t->sync_init) {
        t->bell_pending = true;
        return;
    }
    pthread_mutex_lock(&t->host_lock);
    bool was_empty = host_mailbox_is_empty(t);
    t->pending_bell = true;
    atomic_store_explicit(&t->host_mailbox_dirty, true, memory_order_release);
    pthread_mutex_unlock(&t->host_lock);
    if (was_empty)
        term_wake_main(t);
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

enum read_pass_result {
    READ_PASS_EMPTY = 0,
    READ_PASS_EOF = 1,
};

static void publish_worker_sync_frame(struct wsap_term *t, uint64_t frame)
{
    if (atomic_load_explicit(&t->worker_sync_frame, memory_order_relaxed) != frame)
        atomic_store_explicit(&t->worker_sync_frame, frame, memory_order_release);
}

/* Feeds one read chunk in WSAP_TERM_FEED_PIECE slices so UI snapshot calls do
 * not stall behind a full 256 KiB flood parse. */
static void feed_chunk_to_core(struct wsap_term *t, int fd, const char *buf,
                               size_t len)
{
    while (len > 0u && !atomic_load_explicit(&t->worker_stop, memory_order_relaxed)) {
        size_t piece = len < WSAP_TERM_FEED_PIECE ? len : WSAP_TERM_FEED_PIECE;
        wsap_vtcore_lock(t->core);
        tls_in_worker_feed = true;
        (void)wsap_vtcore_feed(t->core, buf, piece, 0);
        tls_in_worker_feed = false;
        publish_worker_sync_frame(t, wsap_vtcore_sync_frame(t->core));
        wsap_vtcore_unlock(t->core);
        atomic_fetch_add_explicit(&t->feed_seq, 1u, memory_order_release);
        if (atomic_load_explicit(&t->write_pending, memory_order_acquire))
            (void)worker_flush_writes(t, fd);
        buf += piece;
        len -= piece;
    }
}

struct worker_coalesce {
    uint64_t last_wake_ns;
    uint64_t window_start_ns;
    size_t window_bytes;
    size_t unsignaled;
    size_t check_stride;
    size_t next_check_bytes;
    bool flood_active;
};

static size_t clamp_check_stride(size_t bytes)
{
    if (bytes < WSAP_TERM_WAKE_BYTES)
        return WSAP_TERM_WAKE_BYTES;
    if (bytes > WSAP_TERM_CHECK_STRIDE_MAX)
        return WSAP_TERM_CHECK_STRIDE_MAX;
    return bytes;
}

static void coalesce_set_flood(struct wsap_term *t, struct worker_coalesce *c,
                               bool active)
{
    if (c->flood_active == active)
        return;
    c->flood_active = active;
    atomic_store_explicit(&t->in_flood, active, memory_order_relaxed);
}

static void coalesce_wake_now(struct wsap_term *t, struct worker_coalesce *c,
                              uint64_t now, bool keep_flood)
{
    size_t sent = c->unsignaled;
    if (sent > 0u) {
        term_wake_main(t);
        c->unsignaled = 0u;
    }
    /* Scale the clock-check stride from observed bytes/window so fast floods
     * avoid calling wsap_clock_ns() on every 32 KiB batch; poll() timeout still
     * caps wake latency at WSAP_TERM_FLOOD_COALESCE_NS. */
    c->check_stride = keep_flood ? clamp_check_stride(sent / 2u) : WSAP_TERM_WAKE_BYTES;
    c->next_check_bytes = c->check_stride;
    c->last_wake_ns = now;
    c->window_start_ns = now;
    c->window_bytes = 0u;
    coalesce_set_flood(t, c, keep_flood);
}

static void coalesce_after_read(struct wsap_term *t, struct worker_coalesce *c,
                                size_t n)
{
    c->unsignaled += n;
    c->window_bytes += n;
    if (!c->flood_active) {
        if (c->window_bytes >= WSAP_TERM_FLOOD_ENTER_BYTES) {
            uint64_t now = wsap_clock_ns();
            coalesce_set_flood(t, c, true);
            if (c->last_wake_ns == 0u ||
                (now >= c->last_wake_ns &&
                 now - c->last_wake_ns >= WSAP_TERM_FLOOD_COALESCE_NS)) {
                coalesce_wake_now(t, c, now, true);
            } else {
                c->check_stride = WSAP_TERM_WAKE_BYTES;
                c->next_check_bytes = c->unsignaled + c->check_stride;
            }
        }
        return;
    }
    if (c->unsignaled >= c->next_check_bytes) {
        uint64_t now = wsap_clock_ns();
        if (now >= c->last_wake_ns &&
            now - c->last_wake_ns >= WSAP_TERM_FLOOD_COALESCE_NS) {
            coalesce_wake_now(t, c, now, true);
        } else {
            size_t stride = c->check_stride < WSAP_TERM_WAKE_BYTES
                ? WSAP_TERM_WAKE_BYTES : c->check_stride;
            c->next_check_bytes = c->unsignaled + stride;
        }
    }
}

static void coalesce_on_drain(struct wsap_term *t, struct worker_coalesce *c)
{
    if (c->unsignaled == 0u)
        return;
    if (c->flood_active && c->unsignaled < c->next_check_bytes)
        return;
    uint64_t now = wsap_clock_ns();
    if (!c->flood_active) {
        term_wake_main(t);
        c->unsignaled = 0u;
        c->last_wake_ns = now;
        if (c->window_start_ns == 0u ||
            (now >= c->window_start_ns &&
             now - c->window_start_ns >= WSAP_TERM_FLOOD_COALESCE_NS)) {
            c->window_start_ns = now;
            c->window_bytes = 0u;
        }
        return;
    }
    if (now >= c->last_wake_ns &&
        now - c->last_wake_ns >= WSAP_TERM_FLOOD_COALESCE_NS) {
        coalesce_wake_now(t, c, now, c->window_bytes >= WSAP_TERM_FLOOD_ENTER_BYTES);
    } else {
        size_t stride = c->check_stride < WSAP_TERM_WAKE_BYTES
            ? WSAP_TERM_WAKE_BYTES : c->check_stride;
        c->next_check_bytes = c->unsignaled + stride;
    }
}

static void coalesce_on_timeout(struct wsap_term *t, struct worker_coalesce *c)
{
    uint64_t now = wsap_clock_ns();
    coalesce_wake_now(t, c, now, c->window_bytes >= WSAP_TERM_FLOOD_ENTER_BYTES);
}

static int coalesce_timeout_ms(const struct worker_coalesce *c)
{
    if (!c->flood_active && c->unsignaled == 0u)
        return -1;
    uint64_t now = wsap_clock_ns();
    uint64_t elapsed = now >= c->last_wake_ns ? (now - c->last_wake_ns) : 0u;
    if (elapsed >= WSAP_TERM_FLOOD_COALESCE_NS)
        return 0;
    uint64_t rem = WSAP_TERM_FLOOD_COALESCE_NS - elapsed;
    int ms = (int)((rem + 999999ULL) / 1000000ULL);
    return ms < 1 ? 1 : ms;
}

static enum read_pass_result term_worker_read_pass(struct wsap_term *t, int fd,
                                                   struct worker_coalesce *c,
                                                   bool saw_hup)
{
    enum read_pass_result result = READ_PASS_EMPTY;
    bool drained = false;
#ifdef _WIN32
    (void)saw_hup;
#else
    bool last_short_read = false;
#endif
    size_t pending = 0u;
    size_t total = 0u;
    while (total + pending < WSAP_TERM_PASS_BYTES &&
           !atomic_load_explicit(&t->worker_stop, memory_order_relaxed)) {
#ifndef _WIN32
        /* Avoid ~104k EAGAIN read() calls during short cooked n_tty floods
         * without adding an ioctl per chunk on LongLine/FG/FGBG; skip on the
         * first read or after POLLHUP/POLLERR so EOF is never missed. */
        if (last_short_read && c->flood_active && !saw_hup && (total + pending > 0u)) {
            int ready = 0;
            if (ioctl(fd, FIONREAD, &ready) == 0 && ready <= 0) {
                if (pending > 0u) {
                    feed_chunk_to_core(t, fd, t->read_buf, pending);
                    total += pending;
                    coalesce_after_read(t, c, pending);
                    pending = 0u;
                }
                coalesce_on_drain(t, c);
                drained = true;
                break;
            }
        }
#endif
        size_t avail = WSAP_TERM_READ_CHUNK - pending;
#ifdef _WIN32
        ssize_t n = wsap_pipe_read(t->pty.child.out, t->read_buf + pending, avail);
#else
        ssize_t n = read(fd, t->read_buf + pending, avail);
#endif
        if (n <= 0) {
            if (n < 0 && errno == EINTR)
                continue;
            if (pending > 0u) {
                feed_chunk_to_core(t, fd, t->read_buf, pending);
                total += pending;
                coalesce_after_read(t, c, pending);
                pending = 0u;
            }
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                coalesce_on_drain(t, c);
                drained = true;
                break;
            }
            if (c->unsignaled > 0u) {
                term_wake_main(t);
                c->unsignaled = 0u;
            }
            coalesce_set_flood(t, c, false);
            c->window_bytes = 0u;
            result = READ_PASS_EOF;
            break;
        }
        bool short_read = (size_t)n < WSAP_TERM_BATCH_SMALL_READ;
#ifndef _WIN32
        last_short_read = short_read;
#endif
        pending += (size_t)n;
        /* Coalesce short cooked n_tty reads (< 1 KiB) during active floods to cut
         * per-read vtcore lock and feed_seq overhead; larger reads feed right away
         * to stay L1-hot, and interactive bursts flush immediately. */
        if (c->flood_active && short_read &&
            pending < WSAP_TERM_BATCH_TARGET &&
            total + pending < WSAP_TERM_PASS_BYTES &&
            pending < WSAP_TERM_READ_CHUNK) {
            continue;
        }
        feed_chunk_to_core(t, fd, t->read_buf, pending);
        total += pending;
        coalesce_after_read(t, c, pending);
        pending = 0u;
    }
    if (pending > 0u && !atomic_load_explicit(&t->worker_stop, memory_order_relaxed)) {
        feed_chunk_to_core(t, fd, t->read_buf, pending);
        coalesce_after_read(t, c, pending);
    }
    if (result == READ_PASS_EMPTY && !drained)
        coalesce_on_drain(t, c);
    return result;
}

static void *term_reader_worker(void *arg)
{
    struct wsap_term *t = arg;
    int fd = t->worker_fd;
    struct pollfd pfd[] = {
        { .fd = fd, .events = POLLIN },
        { .fd = t->req_fd, .events = POLLIN },
#ifdef _WIN32
        { .fd = wsap_pipe_fd(t->pty.child.in) },
#endif
    };
    struct worker_coalesce c = { .check_stride = WSAP_TERM_WAKE_BYTES };
    bool read_open = (fd >= 0);
    bool want_pollout = false;

    while (!atomic_load_explicit(&t->worker_stop, memory_order_relaxed) &&
           (read_open || want_pollout)) {
        if (read_open && atomic_load_explicit(&t->worker_end_requested, memory_order_acquire)) {
            (void)term_worker_read_pass(t, fd, &c, true);
            if (c.unsignaled > 0u) {
                term_wake_main(t);
                c.unsignaled = 0u;
            }
            read_open = false;
            want_pollout = false;
            atomic_store_explicit(&t->worker_eof, true, memory_order_release);
            break;
        }
        int timeout_ms = coalesce_timeout_ms(&c);
        if (timeout_ms == 0) {
            coalesce_on_timeout(t, &c);
            timeout_ms = coalesce_timeout_ms(&c);
        }
        pfd[0].fd = (read_open || want_pollout) ? fd : -1;
#ifdef _WIN32
        pfd[0].events = read_open ? POLLIN : 0;
        pfd[2].events = want_pollout ? POLLOUT : 0;
        int pr = poll(pfd, 3, timeout_ms);
        pfd[0].revents |= pfd[2].revents;
#else
        pfd[0].events = (short)((read_open ? POLLIN : 0) | (want_pollout ? POLLOUT : 0));
        int pr = poll(pfd, 2, timeout_ms);
#endif
        if (pr < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (pr == 0) {
            coalesce_on_timeout(t, &c);
            continue;
        }
        if (pfd[1].revents & POLLIN) {
            drain_wakeup_fd(t->req_fd);
            if (atomic_load_explicit(&t->worker_stop, memory_order_relaxed))
                break;
            if (read_open &&
                atomic_load_explicit(&t->worker_end_requested, memory_order_acquire)) {
                (void)term_worker_read_pass(t, fd, &c, true);
                if (c.unsignaled > 0u) {
                    term_wake_main(t);
                    c.unsignaled = 0u;
                }
                read_open = false;
                want_pollout = false;
                atomic_store_explicit(&t->worker_eof, true, memory_order_release);
                break;
            }
            if (atomic_load_explicit(&t->write_pending, memory_order_acquire)) {
                int wrc = worker_flush_writes(t, fd);
                want_pollout = (wrc == 0);
            }
        }
        if (read_open && pfd[0].fd >= 0 &&
            (pfd[0].revents & (POLLIN | POLLHUP | POLLERR | POLLNVAL))) {
            bool saw_hup = (pfd[0].revents & (POLLHUP | POLLERR | POLLNVAL)) != 0;
            if (term_worker_read_pass(t, fd, &c, saw_hup) == READ_PASS_EOF) {
                read_open = false;
                want_pollout = false;
                atomic_store_explicit(&t->worker_eof, true, memory_order_release);
            } else if (atomic_load_explicit(&t->write_pending, memory_order_acquire)) {
                int wrc = worker_flush_writes(t, fd);
                want_pollout = (wrc == 0);
            }
        } else if (want_pollout && pfd[0].fd >= 0 && (pfd[0].revents & POLLOUT)) {
            int wrc = worker_flush_writes(t, fd);
            want_pollout = (wrc == 0);
        }
    }

    coalesce_set_flood(t, &c, false);
    if (c.unsignaled > 0u && !atomic_load_explicit(&t->worker_stop, memory_order_relaxed)) {
        term_wake_main(t);
        c.unsignaled = 0u;
    }
    atomic_store_explicit(&t->worker_done, true, memory_order_release);
    if (!atomic_load_explicit(&t->worker_stop, memory_order_relaxed)) {
        if (atomic_load_explicit(&t->worker_end_requested, memory_order_acquire))
            atomic_store_explicit(&t->worker_eof, true, memory_order_release);
        term_wake_main(t);
    }
    return NULL;
}

static bool term_alloc_read_buf(struct wsap_term *t)
{
#if defined(MAP_ANONYMOUS)
    void *mem = mmap(NULL, WSAP_TERM_READ_CHUNK, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem && mem != MAP_FAILED) {
#if defined(__linux__) && defined(MADV_DONTFORK)
        (void)madvise(mem, WSAP_TERM_READ_CHUNK, MADV_DONTFORK);
#endif
#if defined(__linux__) && defined(MADV_NOHUGEPAGE)
        (void)madvise(mem, WSAP_TERM_READ_CHUNK, MADV_NOHUGEPAGE);
#endif
        t->read_buf = mem;
        t->read_buf_mmap = true;
        return true;
    }
#endif
    t->read_buf = malloc(WSAP_TERM_READ_CHUNK);
    t->read_buf_mmap = false;
    return t->read_buf != NULL;
}

static bool term_drain_host_mailbox(struct wsap_term *t)
{
    if (!t->sync_init || !atomic_load_explicit(&t->host_mailbox_dirty, memory_order_acquire))
        return false;
    char *title_copy = NULL;
    bool title_ready = false;
    bool bell = false;

    pthread_mutex_lock(&t->host_lock);
    atomic_store_explicit(&t->host_mailbox_dirty, false, memory_order_relaxed);
    if (t->has_pending_title) {
        if (t->pending_title_len > 0u) {
            title_copy = malloc(t->pending_title_len + 1u);
            if (title_copy) {
                memcpy(title_copy, t->pending_title, t->pending_title_len + 1u);
                title_ready = true;
            }
        } else {
            title_ready = true;
        }
        t->has_pending_title = false;
        t->pending_title_len = 0u;
        if (t->pending_title_cap > 4096u) {
            free(t->pending_title);
            t->pending_title = NULL;
            t->pending_title_cap = 0u;
        }
    }
    if (t->pending_bell) {
        bell = true;
        t->pending_bell = false;
    }
    pthread_mutex_unlock(&t->host_lock);

    bool changed = false;
    if (title_ready) {
        free(t->title);
        t->title = title_copy;
        changed = true;
    }
    if (bell) {
        t->bell_pending = true;
        changed = true;
    }
    return changed;
}

static struct wsap_term *create_terminal(int cols, int rows, const char *cwd, const char *title,
                                         const char *cmd, const char *const *argv,
                                         const char *const *env)
{
    struct wsap_term *t = calloc(1, sizeof(*t));
    if (!t)
        return NULL;
    t->pty.master_fd = -1;
    t->pty.pid = -1;
    t->worker_fd = -1;
    t->req_fd = -1;
    t->req_wr = -1;
    t->wake_fd = -1;
    t->wake_wr = -1;
    t->cols = cols > 0 ? cols : WSAP_TERM_DEFAULT_COLS;
    t->rows = rows > 0 ? rows : WSAP_TERM_DEFAULT_ROWS;

    if (pthread_mutex_init(&t->write_lock, NULL) != 0)
        goto fail;
    if (pthread_mutex_init(&t->host_lock, NULL) != 0) {
        pthread_mutex_destroy(&t->write_lock);
        goto fail;
    }
    t->sync_init = true;
    t->initial_cwd = realpath(cwd && *cwd ? cwd : ".", NULL);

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

    if (!term_alloc_read_buf(t))
        goto fail;
    t->req_fd = create_wakeup_fd(&t->req_wr);
    if (t->req_fd < 0)
        goto fail;
    t->wake_fd = create_wakeup_fd(&t->wake_wr);
    if (t->wake_fd < 0)
        goto fail;

    struct wsap_pty_spec spec = {
        .cols = t->cols,
        .rows = t->rows,
        .cell_w = 0,
        .cell_h = 0,
        .shell_or_cmd = cmd,
        .argv = argv,
        .cwd = cwd,
        .term_env = "xterm-256color",
        .extra_env = env,
    };
    if (wsap_pty_spawn(&t->pty, &spec) < 0)
        goto fail;

    (void)wsap_vtcore_snapshot_update(t->snapshot, t->core);
    sync_scroll_offset(t);

    t->worker_fd = t->pty.master_fd;
    /* Set worker_active before thread creation so on_vt_reply reads it without racing. */
    t->worker_active = true;
    if (pthread_create(&t->worker_thread, NULL, term_reader_worker, t) != 0) {
        t->worker_active = false;
        goto fail;
    }
    return t;

fail:
    wsap_term_destroy(t);
    return NULL;
}

struct wsap_term *wsap_term_create(int cols, int rows, const char *cwd,
                                   const char *cmd, const char *title)
{
    return create_terminal(cols, rows, cwd, title, cmd, NULL, NULL);
}

struct wsap_term *wsap_term_create_program(int cols, int rows, const char *cwd, const char *title,
                                           const char *const *argv, const char *const *env)
{
    if (!argv || !argv[0] || !*argv[0]) return NULL;
    return create_terminal(cols, rows, cwd, title, NULL, argv, env);
}

struct wsap_term *wsap_term_create_shell(int cols, int rows, const char *cwd, const char *cmd,
                                         const char *title, const char *const *env)
{
    return create_terminal(cols, rows, cwd, title, cmd, NULL, env);
}

void wsap_term_destroy(struct wsap_term *t)
{
    if (!t)
        return;
    /* Stop and join the reader worker before closing master_fd or freeing core. */
    if (t->worker_active) {
        atomic_store_explicit(&t->worker_stop, true, memory_order_release);
        signal_wakeup_fd(t->req_wr);
        pthread_join(t->worker_thread, NULL);
        t->worker_active = false;
    }
    if (t->sync_init) {
        close_wakeup_fd(&t->req_fd, &t->req_wr);
        close_wakeup_fd(&t->wake_fd, &t->wake_wr);
    }
    wsap_pty_destroy(&t->pty);
    wsap_vtcore_free(t->core);
    wsap_vtcore_snapshot_free(t->snapshot);
    wsap_vtcore_snapshot_free(t->search_snap);
    term_search_cache_free(t->search_cache);
    if (t->read_buf) {
#if defined(MAP_ANONYMOUS)
        if (t->read_buf_mmap)
            munmap(t->read_buf, WSAP_TERM_READ_CHUNK);
        else
#endif
            free(t->read_buf);
        t->read_buf = NULL;
    }
    free(t->pending_title);
    free(t->write_buf);
    free(t->title);
    free(t->initial_cwd);
    free(t->last_command);
    if (t->sync_init) {
        pthread_mutex_destroy(&t->host_lock);
        pthread_mutex_destroy(&t->write_lock);
        t->sync_init = false;
    }
    free(t);
}

int wsap_term_fd(const struct wsap_term *t)
{
    if (!t || t->exited || t->pty.master_fd < 0)
        return -1;
    return t->pty.master_fd;
}

int wsap_term_wake_fd(const struct wsap_term *t)
{
    if (!t || !t->sync_init || !t->worker_active || t->exited || t->wake_fd < 0)
        return -1;
    return t->wake_fd;
}

void wsap_term_set_wake_cb(struct wsap_term *t, void (*cb)(void *ud), void *ud)
{
    if (!t || !t->sync_init)
        return;
    pthread_mutex_lock(&t->host_lock);
    t->wake_cb = cb;
    t->wake_cb_ud = ud;
    pthread_mutex_unlock(&t->host_lock);

    if (cb && t->worker_active) {
        bool pending =
            atomic_load_explicit(&t->feed_seq, memory_order_acquire) != t->last_polled_feed_seq ||
            atomic_load_explicit(&t->host_mailbox_dirty, memory_order_acquire) ||
            atomic_load_explicit(&t->worker_eof, memory_order_acquire);
        if (pending)
            cb(ud);
    }
}

bool wsap_term_in_flood(const struct wsap_term *t)
{
    return t && t->sync_init && atomic_load_explicit(&t->in_flood, memory_order_relaxed);
}

static bool drain_pty_reads(struct wsap_term *t, bool flush_replies,
                            bool *eof, bool *truncated)
{
    char buf[WSAP_TERM_LEGACY_CHUNK];
    bool changed = false;
    int i;
    for (i = 0; i < WSAP_TERM_LEGACY_MAX_CHUNKS; i++) {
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
    *truncated = (i == WSAP_TERM_LEGACY_MAX_CHUNKS && !*eof);
    return changed;
}

static bool term_sync_events(struct wsap_term *t, bool update_snapshot)
{
    if (!t)
        return false;

    bool changed = false;
    bool event_changed = false;
    bool exit_changed = false;

    if (t->worker_active) {
        if (atomic_load_explicit(&t->wake_pending, memory_order_relaxed) != 0)
            drain_wakeup_fd(t->wake_fd);
        (void)atomic_exchange_explicit(&t->wake_pending, 0, memory_order_seq_cst);

        event_changed = term_drain_host_mailbox(t);

        uint64_t seq = atomic_load_explicit(&t->feed_seq, memory_order_acquire);
        if (seq != t->last_polled_feed_seq) {
            t->last_polled_feed_seq = seq;
            t->snapshot_dirty = true;
            changed = true;
        }

        if (!update_snapshot) {
            uint64_t sync_frame =
                atomic_load_explicit(&t->worker_sync_frame, memory_order_acquire);
            if (sync_frame != 0u) {
                uint64_t now = wsap_clock_ns();
                if (sync_frame == t->last_sync_frame) {
                    if (now >= t->sync_since_ns &&
                        now - t->sync_since_ns >= WSAP_TERM_SYNC_MAX_NS) {
                        wsap_vtcore_lock(t->core);
                        wsap_vtcore_sync_end(t->core);
                        publish_worker_sync_frame(t, 0u);
                        wsap_vtcore_unlock(t->core);
                        t->last_sync_frame = 0u;
                        t->snapshot_dirty = true;
                        changed = true;
                    } else {
                        changed = false;
                    }
                } else {
                    t->last_sync_frame = sync_frame;
                    t->sync_since_ns = now;
                }
            } else {
                t->last_sync_frame = 0u;
            }
        }

        if (!t->exited) {
            bool eof = atomic_load_explicit(&t->worker_eof, memory_order_acquire);
            if ((eof || t->pty.pid > 0) && wsap_pty_poll_exit(&t->pty)) {
                /* ConPTY closes the output stream on exit. Wait for its final
                 * read instead of requesting the drain used for a POSIX PTY. */
#ifndef _WIN32
                if (!eof && !atomic_load_explicit(&t->worker_end_requested, memory_order_relaxed)) {
                    atomic_store_explicit(&t->worker_end_requested, true, memory_order_release);
                    signal_wakeup_fd(t->req_wr);
                }
#endif
                if (atomic_load_explicit(&t->worker_done, memory_order_acquire)) {
                    pthread_join(t->worker_thread, NULL);
                    t->worker_active = false;
                    event_changed = term_drain_host_mailbox(t) || event_changed;
                    uint64_t final_seq = atomic_load_explicit(&t->feed_seq, memory_order_acquire);
                    if (final_seq != t->last_polled_feed_seq) {
                        t->last_polled_feed_seq = final_seq;
                        t->snapshot_dirty = true;
                        changed = true;
                    }
                    t->exited = true;
                    t->exit_status = t->pty.exit_status;
                    wsap_pty_destroy(&t->pty);
                    t->worker_fd = -1;
                    wsap_vtcore_lock(t->core);
                    wsap_vtcore_sync_end(t->core);
                    publish_worker_sync_frame(t, 0u);
                    wsap_vtcore_unlock(t->core);
                    t->last_sync_frame = 0u;
                    t->snapshot_dirty = true;
                    exit_changed = true;
                }
            }
        }

        bool any = changed || event_changed || exit_changed;
        if (update_snapshot) {
            if (any || t->snapshot_dirty) {
                uint64_t snap_seq = atomic_load_explicit(&t->feed_seq, memory_order_acquire);
                if (t->snapshot && wsap_vtcore_snapshot_update(t->snapshot, t->core)) {
                    t->snapshot_dirty = false;
                    t->snapshot_feed_seq = snap_seq;
                }
                sync_scroll_offset(t);
                return true;
            }
            return false;
        }
        return any;
    }

    bool eof = false;
    bool truncated = false;
    if (!t->exited)
        (void)write_buf_flush(t);
    if (!t->exited && t->pty.master_fd >= 0)
        changed = drain_pty_reads(t, true, &eof, &truncated);
    if (!t->exited && !truncated && (eof || t->pty.pid > 0) &&
        wsap_pty_poll_exit(&t->pty)) {
        if (!eof && t->pty.master_fd >= 0)
            changed = drain_pty_reads(t, false, &eof, &truncated) || changed;
        if (!truncated) {
            t->exited = true;
            t->exit_status = t->pty.exit_status;
            wsap_pty_destroy(&t->pty);
            wsap_vtcore_sync_end(t->core);
            changed = true;
        }
    }
    if (t->sync_init)
        event_changed = term_drain_host_mailbox(t);
    bool any = changed || event_changed;
    if (update_snapshot) {
        if (any || t->snapshot_dirty) {
            uint64_t snap_seq = t->sync_init
                ? atomic_load_explicit(&t->feed_seq, memory_order_acquire)
                : 0u;
            if (t->snapshot && wsap_vtcore_snapshot_update(t->snapshot, t->core)) {
                t->snapshot_dirty = false;
                t->snapshot_feed_seq = snap_seq;
            }
            sync_scroll_offset(t);
            return true;
        }
        return false;
    }
    return any;
}

bool wsap_term_poll_events(struct wsap_term *t)
{
    return term_sync_events(t, false);
}

uint32_t wsap_term_poll_delay_ms(const struct wsap_term *t)
{
    if (!t || t->exited)
        return UINT32_MAX;
    /* Without a reader thread, only the poll reads the PTY. After the end of the
     * output, the child is about to exit. A synchronized frame can time out. */
    if (!t->worker_active || t->last_sync_frame != 0u ||
        atomic_load_explicit(&t->worker_eof, memory_order_acquire))
        return 20u;
    /* A child can exit while a background process keeps the PTY open. Then no
     * wake reports the exit. */
    return 250u;
}

bool wsap_term_pump(struct wsap_term *t)
{
    return term_sync_events(t, true);
}

bool wsap_term_resize(struct wsap_term *t, int cols, int rows,
                      int cell_w, int cell_h)
{
    if (!t || !t->core || cols <= 0 || rows <= 0)
        return false;
    struct wsap_vtcore_vector2i size = { cols, rows };
    wsap_vtcore_lock(t->core);
    bool resized = wsap_vtcore_resize(t->core, size);
    if (resized)
        wsap_vtcore_set_cell_pixels(t->core, (struct wsap_vtcore_vector2i){ cell_w, cell_h });
    wsap_vtcore_unlock(t->core);
    if (!resized)
        return false;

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
    if (!t || !t->core)
        return;
    wsap_vtcore_lock(t->core);
    wsap_term_clear_selection(t);
    wsap_vtcore_scroll_to(t->core, 0);
    static const char seq[] = "\033[2J\033[3J\033[H";
    (void)wsap_vtcore_feed(t->core, seq, sizeof(seq) - 1, 0);
    wsap_vtcore_unlock(t->core);
    t->vi_row = 0;
    t->vi_col = 0;
    t->scroll_offset = 0;
    t->snapshot_dirty = true;
}

void wsap_term_scroll_lines(struct wsap_term *t, int delta)
{
    if (!t || !t->core || !delta)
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
    if (!t || !t->core)
        return;
    wsap_vtcore_lock(t->core);
    struct wsap_vtcore_scrollback sb = wsap_vtcore_scrollback(t->core);
    wsap_vtcore_scroll_to(t->core, sb.total);
    wsap_vtcore_unlock(t->core);
    sync_scroll_offset(t);
    t->snapshot_dirty = true;
}

void wsap_term_scroll_to_bottom(struct wsap_term *t)
{
    if (!t || !t->core)
        return;
    wsap_vtcore_scroll_to(t->core, 0);
    sync_scroll_offset(t);
    t->snapshot_dirty = true;
}

int wsap_term_scroll_offset(const struct wsap_term *t)
{
    if (!t || !t->core)
        return 0;
    return wsap_vtcore_scrollback(t->core).offset;
}

void wsap_term_set_selection(struct wsap_term *t, int c1, int r1,
                             int c2, int r2)
{
    if (!t || !t->core || t->cols <= 0 || t->rows <= 0)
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
    wsap_vtcore_lock(t->core);
    (void)wsap_vtcore_select_start(t->core,
                                   (struct wsap_vtcore_vector2i){ c1, r1 },
                                   false, WSAP_VTCORE_SELECT_CELL);
    (void)wsap_vtcore_select_extend(t->core,
                                    (struct wsap_vtcore_vector2i){ c2, r2 },
                                    true);
    wsap_vtcore_unlock(t->core);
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

char *wsap_term_cwd(const struct wsap_term *t)
{
    if (!t) return NULL;
    char *reported = t->core ? wsap_vtcore_cwd(t->core) : NULL;
    const char *path = reported;
    if (path && path[0] == '/' && wsap_drive_path(path + 1)) ++path;
    char *cwd = wsap_path_absolute(path) ? dup_cstr(path) : NULL;
    wsap_vtcore_text_free(reported);
    if (!cwd) cwd = wsap_pty_cwd(&t->pty);
    if (!cwd && t->initial_cwd) cwd = dup_cstr(t->initial_cwd);
    return cwd;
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
    if (t->core)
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
    if (!t || !t->core)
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
    if (t->vi_mode && t->core) {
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
    wsap_vtcore_lock(t->core);
    struct wsap_vtcore_scrollback sb = wsap_vtcore_scrollback(t->core);
    int64_t target = (int64_t)hist_row - (int64_t)(t->rows / 2);
    if (target < 0)
        target = 0;
    if (target > sb.total)
        target = sb.total;
    wsap_vtcore_scroll_to(t->core, (int)target);
    wsap_vtcore_unlock(t->core);
    sync_scroll_offset(t);
    t->snapshot_dirty = true;
}

void wsap_term_vi_goto_hist(struct wsap_term *t, int hist_row, int col)
{
    if (!t || !t->core || t->cols <= 0 || t->rows <= 0)
        return;
    wsap_term_scroll_to_hist_row(t, hist_row);
    int64_t view_row = (int64_t)t->scroll_offset + (int64_t)(t->rows - 1) - (int64_t)hist_row;
    if (view_row < 0)
        view_row = 0;
    else if (view_row >= t->rows)
        view_row = t->rows - 1;
    t->vi_row = (int)view_row;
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

static const uint8_t ASCII_LOWER_LUT[256] = {
    0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0A,0x0B,0x0C,0x0D,0x0E,0x0F,
    0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17,0x18,0x19,0x1A,0x1B,0x1C,0x1D,0x1E,0x1F,
    0x20,0x21,0x22,0x23,0x24,0x25,0x26,0x27,0x28,0x29,0x2A,0x2B,0x2C,0x2D,0x2E,0x2F,
    0x30,0x31,0x32,0x33,0x34,0x35,0x36,0x37,0x38,0x39,0x3A,0x3B,0x3C,0x3D,0x3E,0x3F,
    0x40, 'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k', 'l', 'm', 'n', 'o',
     'p', 'q', 'r', 's', 't', 'u', 'v', 'w', 'x', 'y', 'z',0x5B,0x5C,0x5D,0x5E,0x5F,
    0x60, 'a', 'b', 'c', 'd', 'e', 'f', 'g', 'h', 'i', 'j', 'k', 'l', 'm', 'n', 'o',
     'p', 'q', 'r', 's', 't', 'u', 'v', 'w', 'x', 'y', 'z',0x7B,0x7C,0x7D,0x7E,0x7F,
    0x80,0x81,0x82,0x83,0x84,0x85,0x86,0x87,0x88,0x89,0x8A,0x8B,0x8C,0x8D,0x8E,0x8F,
    0x90,0x91,0x92,0x93,0x94,0x95,0x96,0x97,0x98,0x99,0x9A,0x9B,0x9C,0x9D,0x9E,0x9F,
    0xA0,0xA1,0xA2,0xA3,0xA4,0xA5,0xA6,0xA7,0xA8,0xA9,0xAA,0xAB,0xAC,0xAD,0xAE,0xAF,
    0xB0,0xB1,0xB2,0xB3,0xB4,0xB5,0xB6,0xB7,0xB8,0xB9,0xBA,0xBB,0xBC,0xBD,0xBE,0xBF,
    0xC0,0xC1,0xC2,0xC3,0xC4,0xC5,0xC6,0xC7,0xC8,0xC9,0xCA,0xCB,0xCC,0xCD,0xCE,0xCF,
    0xD0,0xD1,0xD2,0xD3,0xD4,0xD5,0xD6,0xD7,0xD8,0xD9,0xDA,0xDB,0xDC,0xDD,0xDE,0xDF,
    0xE0,0xE1,0xE2,0xE3,0xE4,0xE5,0xE6,0xE7,0xE8,0xE9,0xEA,0xEB,0xEC,0xED,0xEE,0xEF,
    0xF0,0xF1,0xF2,0xF3,0xF4,0xF5,0xF6,0xF7,0xF8,0xF9,0xFA,0xFB,0xFC,0xFD,0xFE,0xFF,
};

#define WSAP_TERM_SEARCH_HISTORY_CAP 10000
#define WSAP_TERM_SEARCH_CACHE_MAX_ROWS 65536

struct term_search_line {
    size_t text_off;    /* monotonic byte offset; actual = text_off - text_origin */
    uint64_t row_start; /* monotonic 0-based history row; actual = row_start - row_origin */
    uint32_t text_len;  /* byte length excluding trailing '\n' */
    uint32_t row_count; /* terminal rows spanned by this logical line */
    uint8_t is_ascii;   /* 1 if all bytes in line are < 0x80 */
};

struct term_live_line {
    size_t text_off;
    uint32_t text_len;
    int start_hist_row; /* hist_row of top physical row of this logical line */
    uint8_t is_ascii;
};

struct term_prev_match_line {
    uint32_t line_idx;
    uint32_t first_off;
    uint32_t last_off;
};

struct wsap_term_search_cache {
    struct term_search_line *hist_lines;
    size_t hist_line_first;
    size_t hist_line_count;
    size_t hist_line_cap;
    uint64_t row_origin;

    char *hist_text;
    size_t hist_text_head;
    size_t hist_text_len;
    size_t hist_text_cap;
    size_t text_origin;

    bool hist_valid;
    bool hist_open_line;
    uint64_t hist_gen;
    uint64_t hist_epoch;
    uint64_t hist_first_line;
    int hist_rows;
    int hist_base_row;
    int cols;

    bool *wrap_scratch;
    size_t wrap_scratch_cap;

    struct term_live_line *live_lines;
    size_t live_line_count;
    size_t live_line_cap;
    char *live_text;
    size_t live_text_len;
    size_t live_text_cap;
    bool live_valid;
    uint64_t live_version;
    uint64_t live_hist_gen;
    bool live_had_open_line;
    int live_cols;
    int live_rows;

    char *prev_query;
    size_t prev_query_len;
    size_t prev_query_cap;
    bool prev_valid;
    bool prev_case_sensitive;
    bool prev_matches_truncated;
    uint64_t prev_hist_gen;
    int prev_hist_rows;
    uint64_t prev_live_version;
    int prev_cols;
    int prev_rows;

    struct term_prev_match_line *prev_lines;
    size_t prev_line_count;
    size_t prev_line_cap;

    struct term_prev_match_line *next_lines;
    size_t next_line_cap;

    struct wsap_term_match *prev_matches;
    size_t prev_match_count;
    size_t prev_match_cap;
    size_t prev_max_out;
};

static void term_search_cache_free(struct wsap_term_search_cache *c)
{
    if (!c)
        return;
    free(c->hist_lines);
    free(c->hist_text);
    free(c->wrap_scratch);
    free(c->live_lines);
    free(c->live_text);
    free(c->prev_query);
    free(c->prev_lines);
    free(c->next_lines);
    free(c->prev_matches);
    free(c);
}

static bool is_ascii_span(const char *s, size_t len)
{
    size_t i = 0u;
    uint64_t acc = 0u;
    for (; i + 8u <= len; i += 8u) {
        uint64_t w;
        memcpy(&w, s + i, 8u);
        acc |= w;
    }
    if (acc & UINT64_C(0x8080808080808080))
        return false;
    for (; i < len; i++) {
        if ((unsigned char)s[i] >= 0x80u)
            return false;
    }
    return true;
}

static bool hist_text_reserve(struct wsap_term_search_cache *c, size_t extra)
{
    if (c->hist_text_head > 0u &&
        (c->hist_text_head >= c->hist_text_cap / 2u ||
         extra > c->hist_text_cap - c->hist_text_len)) {
        size_t live = c->hist_text_len - c->hist_text_head;
        if (live > 0u)
            memmove(c->hist_text, c->hist_text + c->hist_text_head, live);
        c->text_origin += c->hist_text_head;
        c->hist_text_len = live;
        c->hist_text_head = 0u;
    }
    if (extra > SIZE_MAX - c->hist_text_len)
        return false;
    size_t need = c->hist_text_len + extra;
    if (need <= c->hist_text_cap)
        return true;
    size_t next = c->hist_text_cap ? c->hist_text_cap : 4096u;
    while (next < need) {
        if (next > SIZE_MAX / 2u) {
            next = need;
            break;
        }
        next *= 2u;
    }
    char *grown = realloc(c->hist_text, next);
    if (!grown)
        return false;
    c->hist_text = grown;
    c->hist_text_cap = next;
    return true;
}

static bool hist_lines_push(struct wsap_term_search_cache *c,
                            struct term_search_line ln)
{
    if (c->hist_line_count == c->hist_line_cap) {
        if (c->hist_line_first > 0u &&
            c->hist_line_first >= c->hist_line_cap / 4u) {
            size_t active = c->hist_line_count - c->hist_line_first;
            if (active > 0u) {
                memmove(c->hist_lines, c->hist_lines + c->hist_line_first,
                        active * sizeof(*c->hist_lines));
            }
            c->hist_line_count = active;
            c->hist_line_first = 0u;
        } else {
            size_t next = c->hist_line_cap ? c->hist_line_cap * 2u : 256u;
            if (next > SIZE_MAX / sizeof(*c->hist_lines))
                return false;
            struct term_search_line *grown =
                realloc(c->hist_lines, next * sizeof(*c->hist_lines));
            if (!grown)
                return false;
            c->hist_lines = grown;
            c->hist_line_cap = next;
        }
    }
    c->hist_lines[c->hist_line_count++] = ln;
    return true;
}

static bool hist_parse_and_append(struct wsap_term_search_cache *c,
                                  const char *text, size_t text_len,
                                  const bool *wrapped, int first_row,
                                  int row_count)
{
    if (row_count <= 0) {
        c->hist_open_line = false;
        return true;
    }
    if (!hist_text_reserve(c, text_len))
        return false;
    size_t base_off = c->text_origin + c->hist_text_len;
    if (text_len > 0u) {
        memcpy(c->hist_text + c->hist_text_len, text, text_len);
        c->hist_text_len += text_len;
    }
    size_t pos = 0u;
    int r = 0;
    while (r < row_count) {
        int line_rows = 1;
        while (r + line_rows < row_count && wrapped[r + line_rows - 1])
            line_rows++;
        const char *nl = (pos < text_len)
            ? memchr(text + pos, '\n', text_len - pos)
            : NULL;
        size_t line_bytes = nl ? (size_t)(nl - (text + pos)) : (text_len - pos);
        size_t next_pos = nl ? (size_t)(nl - text) + 1u : text_len;
        struct term_search_line ln = {
            .text_off = base_off + pos,
            .row_start = (uint64_t)(first_row + r) + c->row_origin,
            .text_len = (uint32_t)(line_bytes > UINT32_MAX ? UINT32_MAX : line_bytes),
            .row_count = (uint32_t)line_rows,
            .is_ascii = (uint8_t)(is_ascii_span(text + pos, line_bytes) ? 1u : 0u),
        };
        if (!hist_lines_push(c, ln))
            return false;
        pos = next_pos;
        r += line_rows;
    }
    c->hist_open_line = wrapped[row_count - 1];
    return true;
}

static void hist_cache_reset(struct wsap_term_search_cache *c)
{
    c->hist_line_first = 0u;
    c->hist_line_count = 0u;
    c->row_origin = 0u;
    c->hist_text_head = 0u;
    c->hist_text_len = 0u;
    c->text_origin = 0u;
    c->hist_open_line = false;
    c->hist_base_row = 0;
    c->hist_rows = 0;
}

static bool hist_cache_fetch_range(struct wsap_term_search_cache *c,
                                   struct wsap_vtcore *core,
                                   int first_row, int row_count,
                                   int rel_first_row)
{
    if (row_count <= 0)
        return true;
    if ((size_t)row_count > c->wrap_scratch_cap) {
        size_t next = c->wrap_scratch_cap ? c->wrap_scratch_cap : 256u;
        while (next < (size_t)row_count) {
            if (next > SIZE_MAX / 2u / sizeof(*c->wrap_scratch)) {
                next = (size_t)row_count;
                break;
            }
            next *= 2u;
        }
        if (next > SIZE_MAX / sizeof(*c->wrap_scratch))
            return false;
        bool *grown = realloc(c->wrap_scratch, next * sizeof(*grown));
        if (!grown)
            return false;
        c->wrap_scratch = grown;
        c->wrap_scratch_cap = next;
    }
    char *text = wsap_vtcore_history_text_range(core, first_row, row_count,
                                                c->wrap_scratch);
    if (!text)
        return false;
    size_t len = strlen(text);
    bool ok = hist_parse_and_append(c, text, len, c->wrap_scratch,
                                    rel_first_row, row_count);
    wsap_vtcore_text_free(text);
    return ok;
}

/* Synchronizes the cached history logical lines with core while caller holds
 * wsap_vtcore_lock(core). Never modifies viewport scroll offset. */
static bool search_cache_sync_history(struct wsap_term_search_cache *c,
                                      struct wsap_vtcore *core, int cols)
{
    int hist_rows = wsap_vtcore_history_rows(core);
    if (hist_rows < 0)
        hist_rows = 0;
    uint64_t gen = wsap_vtcore_history_generation(core);
    if (c->hist_valid && c->hist_gen == gen && c->hist_rows == hist_rows &&
        c->cols == cols) {
        return true;
    }

    uint64_t epoch = wsap_vtcore_history_epoch(core);
    uint64_t first_line = hist_rows > 0 ? wsap_vtcore_history_first_line(core) : 0u;

    if (hist_rows == 0) {
        hist_cache_reset(c);
        c->hist_valid = true;
        c->hist_gen = gen;
        c->hist_epoch = epoch;
        c->hist_first_line = 0u;
        c->hist_rows = 0;
        c->cols = cols;
        return true;
    }

    if (hist_rows > WSAP_TERM_SEARCH_CACHE_MAX_ROWS) {
        hist_cache_reset(c);
        int base = hist_rows - WSAP_TERM_SEARCH_HISTORY_CAP;
        c->hist_base_row = base;
        bool ok = hist_cache_fetch_range(c, core, base,
                                         WSAP_TERM_SEARCH_HISTORY_CAP, 0);
        c->hist_valid = ok;
        if (ok) {
            c->hist_gen = gen;
            c->hist_epoch = epoch;
            c->hist_first_line = first_line;
            c->hist_rows = hist_rows;
            c->cols = cols;
        }
        return ok;
    }

    bool rebuild = !c->hist_valid || c->hist_base_row != 0 ||
                   c->hist_epoch != epoch || c->cols != cols;
    size_t active = c->hist_line_count - c->hist_line_first;
    if (!rebuild && active > 0u && first_line != c->hist_first_line) {
        if (first_line < c->hist_first_line) {
            rebuild = true;
        } else {
            uint64_t gone = first_line - c->hist_first_line;
            if (gone >= active) {
                rebuild = true;
            } else {
                c->hist_line_first += (size_t)gone;
                const struct term_search_line *first =
                    &c->hist_lines[c->hist_line_first];
                uint64_t dropped_rows = first->row_start - c->row_origin;
                c->row_origin = first->row_start;
                if ((uint64_t)c->hist_rows < dropped_rows) {
                    rebuild = true;
                } else {
                    c->hist_rows -= (int)dropped_rows;
                    c->hist_text_head = first->text_off - c->text_origin;
                    c->hist_first_line = first_line;
                }
            }
        }
    }
    if (!rebuild && hist_rows < c->hist_rows)
        rebuild = true;

    bool ok;
    if (rebuild) {
        hist_cache_reset(c);
        ok = hist_cache_fetch_range(c, core, 0, hist_rows, 0);
    } else {
        int fetch_from = c->hist_rows;
        if (c->hist_open_line && c->hist_line_count > c->hist_line_first) {
            struct term_search_line last = c->hist_lines[c->hist_line_count - 1u];
            fetch_from = (int)(last.row_start - c->row_origin);
            c->hist_text_len = last.text_off - c->text_origin;
            c->hist_line_count--;
            c->hist_open_line = false;
            if (c->hist_line_count == c->hist_line_first) {
                c->hist_line_first = 0u;
                c->hist_line_count = 0u;
                c->row_origin = 0u;
                c->hist_text_head = 0u;
                c->hist_text_len = 0u;
                c->text_origin = 0u;
            }
        }
        if (fetch_from < hist_rows) {
            ok = hist_cache_fetch_range(c, core, fetch_from,
                                        hist_rows - fetch_from, fetch_from);
        } else {
            ok = true;
        }
    }

    c->hist_valid = ok;
    if (ok) {
        c->hist_gen = gen;
        c->hist_epoch = epoch;
        c->hist_first_line = first_line;
        c->hist_rows = hist_rows;
        c->cols = cols;
    }
    return ok;
}

static bool live_text_append(struct wsap_term_search_cache *c,
                             const char *data, size_t len)
{
    if (!len)
        return true;
    if (len > SIZE_MAX - c->live_text_len)
        return false;
    size_t need = c->live_text_len + len;
    if (need > c->live_text_cap) {
        size_t next = c->live_text_cap ? c->live_text_cap : 1024u;
        while (next < need) {
            if (next > SIZE_MAX / 2u) {
                next = need;
                break;
            }
            next *= 2u;
        }
        char *grown = realloc(c->live_text, next);
        if (!grown)
            return false;
        c->live_text = grown;
        c->live_text_cap = next;
    }
    memcpy(c->live_text + c->live_text_len, data, len);
    c->live_text_len += len;
    return true;
}

static bool live_lines_push(struct wsap_term_search_cache *c,
                            struct term_live_line ln)
{
    if (c->live_line_count == c->live_line_cap) {
        if (c->live_line_cap > SIZE_MAX / 2u / sizeof(*c->live_lines))
            return false;
        size_t next = c->live_line_cap ? c->live_line_cap * 2u : 64u;
        struct term_live_line *grown =
            realloc(c->live_lines, next * sizeof(*c->live_lines));
        if (!grown)
            return false;
        c->live_lines = grown;
        c->live_line_cap = next;
    }
    c->live_lines[c->live_line_count++] = ln;
    return true;
}

static bool live_append_snapshot_row(struct wsap_term_search_cache *c,
                                     const struct wsap_vtcore_snapshot *snap,
                                     int y, int cols)
{
    const struct wsap_vtcore_cell *cells = wsap_vtcore_snapshot_row(snap, y);
    if (!cells || cols <= 0)
        return true;
    int text_cols = cols;
    if (wsap_vtcore_snapshot_row_size(snap, y) != WSAP_VTCORE_LINE_SINGLE) {
        text_cols = cols > 1 ? cols / 2 : 1;
        if (text_cols > 0 && cells[text_cols - 1].width == 2)
            text_cols--;
    }
    char stack_buf[512];
    size_t chunk = 0u;
    for (int x = 0; x < text_cols; x++) {
        const struct wsap_vtcore_cell *cell = &cells[x];
        if (cell->width == 0 || (cell->attrs & WSAP_VTCORE_ATTR_WRAP_PAD) != 0u)
            continue;
        if (cell->text == 0u) {
            if (chunk == sizeof(stack_buf)) {
                if (!live_text_append(c, stack_buf, chunk))
                    return false;
                chunk = 0u;
            }
            stack_buf[chunk++] = ' ';
        } else if (!(cell->text & WSAP_VTCORE_TEXT_CLUSTER) && cell->text < 0x80u) {
            if (chunk == sizeof(stack_buf)) {
                if (!live_text_append(c, stack_buf, chunk))
                    return false;
                chunk = 0u;
            }
            stack_buf[chunk++] = (char)cell->text;
        } else {
            if (chunk > 0u) {
                if (!live_text_append(c, stack_buf, chunk))
                    return false;
                chunk = 0u;
            }
            char utf8[WSAP_VTCORE_GRAPHEME_MAX_LEN * 4];
            size_t n = 0u;
            if (cell->text & WSAP_VTCORE_TEXT_CLUSTER) {
                int cc = 0;
                const uint32_t *cps =
                    wsap_vtcore_snapshot_cluster_direct(snap, cell->text, &cc);
                for (int i = 0; cps && i < cc && n + 4u <= sizeof(utf8); i++)
                    n += encode_utf8_term(cps[i], utf8 + n);
            } else {
                n = encode_utf8_term(cell->text, utf8);
            }
            if (n == 0u) {
                utf8[0] = ' ';
                n = 1u;
            }
            if (!live_text_append(c, utf8, n))
                return false;
        }
    }
    if (chunk > 0u && !live_text_append(c, stack_buf, chunk))
        return false;
    return true;
}

static bool search_cache_sync_live(struct wsap_term_search_cache *c,
                                   const struct wsap_vtcore_snapshot *snap,
                                   uint64_t live_ver, int cols, int rows)
{
    bool has_open = c->hist_open_line && c->hist_line_count > c->hist_line_first;
    if (c->live_valid && c->live_version == live_ver &&
        c->live_cols == cols && c->live_rows == rows &&
        c->live_had_open_line == has_open &&
        (!has_open || c->live_hist_gen == c->hist_gen)) {
        return true;
    }

    c->live_line_count = 0u;
    c->live_text_len = 0u;

    int y = 0;
    while (y < rows) {
        size_t line_off = c->live_text_len;
        int start_hr;
        if (y == 0 && has_open) {
            const struct term_search_line *open_ln =
                &c->hist_lines[c->hist_line_count - 1u];
            if (open_ln->text_len > 0u) {
                const char *open_ptr = c->hist_text + (open_ln->text_off - c->text_origin);
                if (!live_text_append(c, open_ptr, open_ln->text_len)) {
                    c->live_valid = false;
                    return false;
                }
            }
            start_hr = (int)(open_ln->row_count - 1u) + rows;
        } else {
            start_hr = (rows - 1) - y;
        }

        for (;;) {
            if (!live_append_snapshot_row(c, snap, y, cols)) {
                c->live_valid = false;
                return false;
            }
            bool wrapped = (y + 1 < rows) && wsap_vtcore_snapshot_row_wrapped(snap, y);
            y++;
            if (!wrapped)
                break;
        }

        /* Strip trailing blanks at the end of a logical line to match
         * wsap_vtcore_history_text_range(). */
        while (c->live_text_len > line_off &&
               (unsigned char)c->live_text[c->live_text_len - 1u] <= ' ') {
            c->live_text_len--;
        }
        size_t line_len = c->live_text_len - line_off;
        struct term_live_line ln = {
            .text_off = line_off,
            .text_len = (uint32_t)(line_len > UINT32_MAX ? UINT32_MAX : line_len),
            .start_hist_row = start_hr,
            .is_ascii = (uint8_t)((line_len == 0u ||
                is_ascii_span(c->live_text + line_off, line_len)) ? 1u : 0u),
        };
        if (!live_lines_push(c, ln)) {
            c->live_valid = false;
            return false;
        }
    }

    c->live_valid = true;
    c->live_version = live_ver;
    c->live_hist_gen = c->hist_gen;
    c->live_had_open_line = has_open;
    c->live_cols = cols;
    c->live_rows = rows;
    return true;
}

static size_t next_cluster_cell(const char *s, size_t len, size_t pos,
                                int cols, int *out_width)
{
    unsigned char b0 = (unsigned char)s[pos];
    if (b0 < 0x80u) {
        if (pos + 1u >= len || (unsigned char)s[pos + 1u] < 0x80u) {
            *out_width = 1;
            return pos + 1u;
        }
    }

    uint32_t cp0 = 0u;
    int n0 = decode_utf8_scalar(s + pos, len - pos, &cp0);
    if (n0 <= 0) {
        *out_width = 1;
        return pos + 1u;
    }

    size_t cur = pos + (size_t)n0;
    int n_cps = 1;
    bool ri_pair = wsap_vtcore_grapheme_regional_indicator(cp0);
    bool base_ep = wsap_vtcore_unicode_extended_pictographic(cp0);
    int pres = 0; /* 0 = unset, 1 = emoji, -1 = text */
    bool emoji_seq = false;

    while (cur < len && n_cps < WSAP_VTCORE_GRAPHEME_MAX_LEN) {
        unsigned char nb = (unsigned char)s[cur];
        if (nb < 0x80u)
            break;
        uint32_t ncp = 0u;
        int nn = decode_utf8_scalar(s + cur, len - cur, &ncp);
        if (nn <= 0)
            break;
        if (ncp == 0x200Du) { /* ZWJ */
            cur += (size_t)nn;
            n_cps++;
            if (base_ep)
                emoji_seq = true;
            if (cur < len && n_cps < WSAP_VTCORE_GRAPHEME_MAX_LEN &&
                (unsigned char)s[cur] >= 0x80u) {
                uint32_t after = 0u;
                int na = decode_utf8_scalar(s + cur, len - cur, &after);
                if (na > 0 && wsap_vtcore_unicode_extended_pictographic(after)) {
                    cur += (size_t)na;
                    n_cps++;
                }
            }
            continue;
        }
        if (ncp == 0xFE0Fu) {
            if (pres == 0)
                pres = 1;
            cur += (size_t)nn;
            n_cps++;
            continue;
        }
        if (ncp == 0xFE0Eu) {
            if (pres == 0)
                pres = -1;
            cur += (size_t)nn;
            n_cps++;
            continue;
        }
        if (ncp == 0x20E3u) {
            emoji_seq = true;
            cur += (size_t)nn;
            n_cps++;
            continue;
        }
        if (wsap_vtcore_grapheme_emoji_modifier(ncp) && base_ep) {
            emoji_seq = true;
            cur += (size_t)nn;
            n_cps++;
            continue;
        }
        if (ri_pair && wsap_vtcore_grapheme_regional_indicator(ncp)) {
            emoji_seq = true;
            ri_pair = false;
            cur += (size_t)nn;
            n_cps++;
            continue;
        }
        if (ncp >= 0xE0020u && ncp <= 0xE007Fu && base_ep) {
            emoji_seq = true;
            cur += (size_t)nn;
            n_cps++;
            continue;
        }
        int nw = wsap_vtcore_unicode_width(ncp);
        if (nw == 0 || wsap_vtcore_unicode_spacing_mark(ncp)) {
            cur += (size_t)nn;
            n_cps++;
            continue;
        }
        break;
    }

    int base_w = wsap_vtcore_unicode_width(cp0);
    bool is_emoji = (pres == 1) || (pres == 0 && emoji_seq);
    bool is_text = (pres == -1);
    int w = (!is_text && (base_w == 2 || is_emoji)) ? 2 : 1;
    if (w == 2 && cols <= 1)
        w = 1;
    *out_width = w;
    return cur;
}

struct utf8_col_cursor {
    const char *text;
    size_t len;
    int cols;
    size_t b0;
    size_t b1;
    int row_off;
    int col;
    int end_col;
    bool has_cur;
};

static void utf8_cursor_advance_to_byte(struct utf8_col_cursor *cur, size_t target_byte)
{
    while (!cur->has_cur || cur->b1 <= target_byte) {
        size_t pos = cur->has_cur ? cur->b1 : 0u;
        if (pos >= cur->len)
            break;
        int next_row = cur->has_cur ? cur->row_off : 0;
        int next_col = cur->has_cur ? cur->end_col : 0;
        int w = 1;
        size_t nb1 = next_cluster_cell(cur->text, cur->len, pos, cur->cols, &w);
        if (next_col >= cur->cols || (w == 2 && next_col + 2 > cur->cols)) {
            next_row++;
            next_col = 0;
        }
        cur->b0 = pos;
        cur->b1 = nb1;
        cur->row_off = next_row;
        cur->col = next_col;
        cur->end_col = next_col + w;
        cur->has_cur = true;
    }
}

static size_t utf8_cursor_skip_rows(struct utf8_col_cursor *cur, int skip_rows)
{
    while (cur->b1 < cur->len || !cur->has_cur) {
        size_t pos = cur->has_cur ? cur->b1 : 0u;
        if (pos >= cur->len)
            return cur->len;
        int next_row = cur->has_cur ? cur->row_off : 0;
        int next_col = cur->has_cur ? cur->end_col : 0;
        int w = 1;
        size_t nb1 = next_cluster_cell(cur->text, cur->len, pos, cur->cols, &w);
        if (next_col >= cur->cols || (w == 2 && next_col + 2 > cur->cols)) {
            next_row++;
            next_col = 0;
        }
        cur->b0 = pos;
        cur->b1 = nb1;
        cur->row_off = next_row;
        cur->col = next_col;
        cur->end_col = next_col + w;
        cur->has_cur = true;
        if (cur->row_off >= skip_rows)
            return cur->b0;
    }
    return cur->len;
}

static inline bool match_tail_ci(const char *p, const char *q_lower, size_t qlen)
{
    if (ASCII_LOWER_LUT[(unsigned char)p[qlen - 1u]] != (unsigned char)q_lower[qlen - 1u])
        return false;
    for (size_t k = 1u; k + 1u < qlen; k++) {
        if (ASCII_LOWER_LUT[(unsigned char)p[k]] != (unsigned char)q_lower[k])
            return false;
    }
    return true;
}

struct search_scan_ctx {
    const char *query;
    const char *q_lower;
    size_t qlen;
    unsigned char first_byte;
    bool first_is_alpha;
    bool case_sensitive;
    int cols;
    int max_hist_row;
    struct wsap_term_match *out;
    size_t max_out;
    size_t count;
    bool matches_truncated;

    struct term_prev_match_line *rec_lines;
    size_t rec_count;
    size_t rec_cap;
    bool rec_oom;
};

static bool record_match_line(struct search_scan_ctx *ctx, uint32_t line_idx,
                              uint32_t first_off, uint32_t last_off)
{
    if (ctx->rec_oom)
        return false;
    if (ctx->rec_count == ctx->rec_cap) {
        if (ctx->rec_cap > SIZE_MAX / 2u / sizeof(*ctx->rec_lines)) {
            ctx->rec_oom = true;
            return false;
        }
        size_t next = ctx->rec_cap ? ctx->rec_cap * 2u : 128u;
        struct term_prev_match_line *grown =
            realloc(ctx->rec_lines, next * sizeof(*ctx->rec_lines));
        if (!grown) {
            ctx->rec_oom = true;
            return false;
        }
        ctx->rec_lines = grown;
        ctx->rec_cap = next;
    }
    ctx->rec_lines[ctx->rec_count++] = (struct term_prev_match_line){
        .line_idx = line_idx,
        .first_off = first_off,
        .last_off = last_off,
    };
    return true;
}

static void scan_one_line(struct search_scan_ctx *ctx, uint32_t line_idx,
                          const char *text, size_t len, int top_hr,
                          bool is_ascii, size_t range_begin, size_t range_max_start)
{
    size_t qlen = ctx->qlen;
    if (len < qlen)
        return;

    struct utf8_col_cursor ucur = {
        .text = text,
        .len = len,
        .cols = ctx->cols,
    };

    size_t min_start = range_begin;
    if (top_hr > ctx->max_hist_row) {
        int skip_rows = top_hr - ctx->max_hist_row;
        size_t cutoff = is_ascii
            ? (size_t)skip_rows * (size_t)ctx->cols
            : utf8_cursor_skip_rows(&ucur, skip_rows);
        if (cutoff > min_start)
            min_start = cutoff;
    }
    size_t max_start = len - qlen;
    if (range_max_start < max_start)
        max_start = range_max_start;
    if (min_start > max_start)
        return;

    const char *p = text + min_start;
    const char *scan_end = text + max_start + 1u;
    bool line_matched = false;
    uint32_t first_off = 0u;
    uint32_t last_off = 0u;

    while (p < scan_end) {
        const char *hit = ctx->case_sensitive
            ? memchr(p, (int)ctx->first_byte, (size_t)(scan_end - p))
            : wsap_find_first_byte(p, (size_t)(scan_end - p), ctx->first_byte,
                                   ctx->first_is_alpha);
        if (!hit)
            break;
        bool ok;
        if (qlen == 1u) {
            ok = true;
        } else if (ctx->case_sensitive) {
            ok = (hit[qlen - 1u] == ctx->query[qlen - 1u]) &&
                 (qlen == 2u || memcmp(hit + 1u, ctx->query + 1u, qlen - 2u) == 0);
        } else {
            ok = match_tail_ci(hit, ctx->q_lower, qlen);
        }
        if (!ok) {
            p = hit + 1u;
            continue;
        }

        if (ctx->count >= ctx->max_out) {
            ctx->matches_truncated = true;
            break;
        }

        size_t off = (size_t)(hit - text);
        size_t last_byte = off + qlen - 1u;
        int sh, sc, eh, ec;
        if (is_ascii) {
            int srow = (int)(off / (size_t)ctx->cols);
            int erow = (int)(last_byte / (size_t)ctx->cols);
            sh = top_hr - srow;
            eh = top_hr - erow;
            sc = (int)(off - (size_t)srow * (size_t)ctx->cols);
            ec = (int)(last_byte - (size_t)erow * (size_t)ctx->cols) + 1;
        } else {
            utf8_cursor_advance_to_byte(&ucur, off);
            sh = top_hr - ucur.row_off;
            sc = ucur.col;
            utf8_cursor_advance_to_byte(&ucur, last_byte);
            eh = top_hr - ucur.row_off;
            ec = ucur.end_col;
            if (eh == sh && ec <= sc)
                ec = sc + 1;
        }

        ctx->out[ctx->count++] = (struct wsap_term_match){
            .hist_row = sh,
            .start_col = sc,
            .end_col = ec,
            .end_hist_row = eh,
        };
        if (!line_matched) {
            line_matched = true;
            first_off = (uint32_t)off;
        }
        last_off = (uint32_t)off;
        p = hit + qlen;
    }

    if (line_matched && !ctx->matches_truncated)
        (void)record_match_line(ctx, line_idx, first_off, last_off);
}

static size_t hist_find_first_searchable(const struct wsap_term_search_cache *c,
                                         size_t searchable_count,
                                         int min_abs_row)
{
    if (min_abs_row <= c->hist_base_row || searchable_count == 0u)
        return 0u;
    size_t lo = 0u;
    size_t hi = searchable_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        const struct term_search_line *ln = &c->hist_lines[c->hist_line_first + mid];
        int end_row = (int)(ln->row_start - c->row_origin) +
                      c->hist_base_row + (int)ln->row_count;
        if (end_row <= min_abs_row)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return lo;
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
    if (!t->search_cache) {
        t->search_cache = calloc(1, sizeof(*t->search_cache));
        if (!t->search_cache)
            return 0u;
    }
    struct wsap_term_search_cache *c = t->search_cache;

    /* Capture live screen + sync history atomically without moving viewport scroll. */
    wsap_vtcore_lock(t->core);
    bool snap_ok = wsap_vtcore_snapshot_update_live(t->search_snap, t->core);
    const struct wsap_vtcore_view *live_view =
        snap_ok ? wsap_vtcore_snapshot_view(t->search_snap) : NULL;
    int cols = (live_view && live_view->size.x > 0) ? live_view->size.x : t->cols;
    int rows = (live_view && live_view->size.y > 0) ? live_view->size.y : t->rows;
    bool hist_ok = snap_ok && search_cache_sync_history(c, t->core, cols);
    wsap_vtcore_unlock(t->core);

    if (!snap_ok || !live_view || !hist_ok)
        return 0u;

    uint64_t live_ver = live_view->version;
    if (!search_cache_sync_live(c, t->search_snap, live_ver, cols, rows))
        return 0u;

    bool rows_truncated = (c->hist_rows > WSAP_TERM_SEARCH_HISTORY_CAP);
    int max_history = rows_truncated ? WSAP_TERM_SEARCH_HISTORY_CAP : c->hist_rows;
    int max_hist_row = max_history + rows - 1;
    int min_abs_row = c->hist_rows - max_history;

    size_t qlen = strlen(query);
    char q_lower_stack[256];
    char *q_lower = q_lower_stack;
    if (!case_sensitive) {
        if (qlen > sizeof(q_lower_stack)) {
            q_lower = malloc(qlen);
            if (!q_lower)
                return 0u;
        }
        for (size_t i = 0u; i < qlen; i++)
            q_lower[i] = (char)ASCII_LOWER_LUT[(unsigned char)query[i]];
    }
    const char *q_norm = case_sensitive ? query : q_lower;

    bool same_state = c->prev_valid &&
                      c->prev_case_sensitive == case_sensitive &&
                      c->prev_hist_gen == c->hist_gen &&
                      c->prev_hist_rows == c->hist_rows &&
                      c->prev_live_version == live_ver &&
                      c->prev_cols == cols &&
                      c->prev_rows == rows;

    /* Instant replay when the exact same query repeats on unchanged terminal state. */
    if (same_state && qlen == c->prev_query_len &&
        memcmp(q_norm, c->prev_query, qlen) == 0 &&
        (!c->prev_matches_truncated || max_out <= c->prev_max_out)) {
        size_t copy_n = c->prev_match_count < max_out ? c->prev_match_count : max_out;
        if (copy_n > 0u)
            memcpy(out, c->prev_matches, copy_n * sizeof(*out));
        if (out_truncated) {
            *out_truncated = rows_truncated || c->prev_matches_truncated ||
                             (c->prev_match_count > max_out);
        }
        if (q_lower != q_lower_stack)
            free(q_lower);
        return copy_n;
    }

    /* Prefix query extension on unchanged state with complete prior results:
     * scan only lines (and byte windows) that matched prev_query. */
    bool narrow = same_state && !c->prev_matches_truncated &&
                  c->prev_query_len > 0u && qlen > c->prev_query_len &&
                  memcmp(q_norm, c->prev_query, c->prev_query_len) == 0;

    unsigned char first_byte = (unsigned char)q_norm[0];
    bool first_is_alpha = !case_sensitive &&
                          first_byte >= 'a' && first_byte <= 'z';

    struct search_scan_ctx ctx = {
        .query = query,
        .q_lower = q_lower,
        .qlen = qlen,
        .first_byte = first_byte,
        .first_is_alpha = first_is_alpha,
        .case_sensitive = case_sensitive,
        .cols = cols,
        .max_hist_row = max_hist_row,
        .out = out,
        .max_out = max_out,
        .rec_lines = c->next_lines,
        .rec_count = 0u,
        .rec_cap = c->next_line_cap,
    };

    size_t active_hist = c->hist_line_count - c->hist_line_first;
    size_t hist_search_count = active_hist - ((c->hist_open_line && active_hist > 0u) ? 1u : 0u);
    size_t total_lines = hist_search_count + c->live_line_count;

    if (narrow) {
        for (size_t pi = 0u; pi < c->prev_line_count; pi++) {
            const struct term_prev_match_line *pm = &c->prev_lines[pi];
            uint32_t lidx = pm->line_idx;
            if ((size_t)lidx >= total_lines)
                continue;
            const char *ltext;
            size_t llen;
            int top_hr;
            bool is_ascii;
            if ((size_t)lidx < hist_search_count) {
                const struct term_search_line *ln =
                    &c->hist_lines[c->hist_line_first + lidx];
                ltext = c->hist_text + (ln->text_off - c->text_origin);
                llen = ln->text_len;
                int abs_row = (int)(ln->row_start - c->row_origin) + c->hist_base_row;
                top_hr = (c->hist_rows - 1 - abs_row) + rows;
                is_ascii = ln->is_ascii != 0u;
            } else {
                const struct term_live_line *ln = &c->live_lines[(size_t)lidx - hist_search_count];
                ltext = c->live_text + ln->text_off;
                llen = ln->text_len;
                top_hr = ln->start_hist_row;
                is_ascii = ln->is_ascii != 0u;
            }
            size_t max_start = (size_t)pm->last_off + c->prev_query_len - 1u;
            scan_one_line(&ctx, lidx, ltext, llen, top_hr, is_ascii,
                          pm->first_off, max_start);
            if (ctx.matches_truncated)
                break;
        }
    } else {
        size_t start_hi = hist_find_first_searchable(c, hist_search_count, min_abs_row);
        for (size_t hi = start_hi; hi < hist_search_count; hi++) {
            const struct term_search_line *ln = &c->hist_lines[c->hist_line_first + hi];
            if (ln->text_len < qlen)
                continue;
            const char *ltext = c->hist_text + (ln->text_off - c->text_origin);
            int abs_row = (int)((size_t)ln->row_start - c->row_origin) + c->hist_base_row;
            int top_hr = (c->hist_rows - 1 - abs_row) + rows;
            scan_one_line(&ctx, (uint32_t)hi, ltext, ln->text_len, top_hr,
                          ln->is_ascii != 0u, 0u, SIZE_MAX);
            if (ctx.matches_truncated)
                break;
        }
        if (!ctx.matches_truncated) {
            for (size_t li = 0u; li < c->live_line_count; li++) {
                const struct term_live_line *ln = &c->live_lines[li];
                if (ln->text_len < qlen)
                    continue;
                scan_one_line(&ctx, (uint32_t)(hist_search_count + li),
                              c->live_text + ln->text_off, ln->text_len,
                              ln->start_hist_row, ln->is_ascii != 0u, 0u, SIZE_MAX);
                if (ctx.matches_truncated)
                    break;
            }
        }
    }

    /* Update previous query cache (swap next_lines <-> prev_lines). */
    c->next_lines = c->prev_lines;
    c->next_line_cap = c->prev_line_cap;
    c->prev_lines = ctx.rec_lines;
    c->prev_line_count = ctx.rec_count;
    c->prev_line_cap = ctx.rec_cap;

    bool prev_saved = !ctx.rec_oom;
    if (qlen > c->prev_query_cap) {
        size_t next = c->prev_query_cap ? c->prev_query_cap : 64u;
        while (next < qlen) {
            if (next > SIZE_MAX / 2u) {
                next = qlen;
                break;
            }
            next *= 2u;
        }
        char *grown = realloc(c->prev_query, next);
        if (grown) {
            c->prev_query = grown;
            c->prev_query_cap = next;
        } else {
            prev_saved = false;
        }
    }
    if (prev_saved && ctx.count > c->prev_match_cap) {
        size_t next = c->prev_match_cap ? c->prev_match_cap : 256u;
        while (next < ctx.count) {
            if (next > SIZE_MAX / 2u / sizeof(*c->prev_matches)) {
                next = ctx.count;
                break;
            }
            next *= 2u;
        }
        struct wsap_term_match *grown = (next <= SIZE_MAX / sizeof(*grown))
            ? realloc(c->prev_matches, next * sizeof(*grown)) : NULL;
        if (grown) {
            c->prev_matches = grown;
            c->prev_match_cap = next;
        } else {
            prev_saved = false;
        }
    }
    if (prev_saved) {
        memcpy(c->prev_query, q_norm, qlen);
        c->prev_query_len = qlen;
        if (ctx.count > 0u)
            memcpy(c->prev_matches, out, ctx.count * sizeof(*out));
        c->prev_match_count = ctx.count;
        c->prev_max_out = max_out;
        c->prev_case_sensitive = case_sensitive;
        c->prev_matches_truncated = ctx.matches_truncated;
        c->prev_hist_gen = c->hist_gen;
        c->prev_hist_rows = c->hist_rows;
        c->prev_live_version = live_ver;
        c->prev_cols = cols;
        c->prev_rows = rows;
        c->prev_valid = true;
    } else {
        c->prev_valid = false;
    }

    if (out_truncated)
        *out_truncated = rows_truncated || ctx.matches_truncated;
    if (q_lower != q_lower_stack)
        free(q_lower);
    return ctx.count;
}

void wsap_term_set_theme(struct wsap_term *t,
                         const struct wsap_vtcore_theme *theme)
{
    if (!t || !t->core || !theme)
        return;
    wsap_vtcore_set_theme(t->core, theme);
    t->snapshot_dirty = true;
}

const struct wsap_vtcore_snapshot *wsap_term_snapshot(struct wsap_term *t)
{
    if (!t || !t->snapshot)
        return NULL;
    uint64_t seq = t->sync_init
        ? atomic_load_explicit(&t->feed_seq, memory_order_acquire)
        : 0u;
    if (t->snapshot_dirty || (t->sync_init && seq != t->snapshot_feed_seq)) {
        if (wsap_vtcore_snapshot_update(t->snapshot, t->core)) {
            t->snapshot_dirty = false;
            t->snapshot_feed_seq = seq;
        }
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
    if (!t->sync_init) {
        if (!write_buf_append_locked(t, cmdline, len) || !write_buf_append_locked(t, "\r", 1))
            return false;
        return write_buf_flush_locked(t, t->exited ? -1 : t->pty.master_fd) >= 0;
    }
    pthread_mutex_lock(&t->write_lock);
    bool appended = write_buf_append_locked(t, cmdline, len) &&
                    write_buf_append_locked(t, "\r", 1);
    int rc = appended ? write_buf_flush_locked(t, t->exited ? -1 : t->pty.master_fd) : -1;
    pthread_mutex_unlock(&t->write_lock);
    if (rc == 0 && t->worker_active)
        signal_wakeup_fd(t->req_wr);
    return appended && rc >= 0;
}
