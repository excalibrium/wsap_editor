#ifndef WSAP_EDITOR_TERMINAL_H
#define WSAP_EDITOR_TERMINAL_H

#include "terminal/pty/pty.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wsap_vtcore/wsap_vtcore.h>

#ifdef __cplusplus
extern "C" {
#endif

struct wsap_term_search_cache;

/* Integrated terminal instance combining a pseudoterminal, wsap_vtcore state, a
 * snapshot cache, outbound byte buffering, selection coordinates, and vi-mode
 * navigation state. */
struct wsap_term {
    struct wsap_vtcore *core;
    struct wsap_vtcore_snapshot *snapshot;
    struct wsap_pty pty;
    struct wsap_vtcore_keyboard_state keyboard;
    char *write_buf;
    size_t write_head;
    size_t write_len;
    size_t write_cap;
    int cols;
    int rows;
    int cell_w;
    int cell_h;
    int scroll_offset;
    bool has_selection;
    int sel_start_col;
    int sel_start_row;
    int sel_end_col;
    int sel_end_row;
    bool vi_mode;
    int vi_row;
    int vi_col;
    char *title;
    char *initial_cwd;
    bool exited;
    int exit_status;
    char *last_command;
    bool bell_pending;
    bool snapshot_dirty;
    int vi_visual;       /* 0 = off, 1 = char, 2 = line. */
    bool vi_pending_g;
    struct wsap_vtcore_snapshot *search_snap;
    struct wsap_term_search_cache *search_cache;

    /* Dedicated reader worker and synchronized mailbox state (initialized only
     * when sync_init is true). */
    bool sync_init;
    bool worker_active;
    bool read_buf_mmap;
    pthread_t worker_thread;
    pthread_mutex_t write_lock;
    pthread_mutex_t host_lock;
    char *read_buf;
    int worker_fd;
    int req_fd;
    int req_wr;
    int wake_fd;
    int wake_wr;
    void (*wake_cb)(void *ud);
    void *wake_cb_ud;
    _Atomic int wake_pending;
    _Atomic bool worker_stop;
    _Atomic bool worker_end_requested;
    _Atomic bool worker_eof;
    _Atomic bool worker_done;
    _Atomic bool write_pending;
    _Atomic bool host_mailbox_dirty;
    _Atomic bool in_flood;
    _Atomic uint64_t feed_seq;
    _Atomic uint64_t worker_sync_frame;
    char *pending_title;
    size_t pending_title_len;
    size_t pending_title_cap;
    bool has_pending_title;
    bool pending_bell;
    uint64_t last_polled_feed_seq;
    uint64_t snapshot_feed_seq;
    uint64_t last_sync_frame;
    uint64_t sync_since_ns;
};

/* Scrollback search match anchored by row indices measured upward from the
 * bottom live screen row (0 = bottom live row, increasing into history).
 * For matches spanning soft-wrapped rows, end_hist_row < hist_row and end_col
 * is the exclusive column on end_hist_row. */
struct wsap_term_match {
    int hist_row;
    int start_col;
    int end_col;
    int end_hist_row;
};

/* Creates a terminal session backed by a newly spawned PTY. Dimensions <= 0
 * default to 80x24. cwd, cmd, and title are copied when non-NULL; cmd is
 * passed to the platform shell and stored in last_command. Returns NULL on
 * allocation or PTY spawn failure. */
struct wsap_term *wsap_term_create(int cols, int rows, const char *cwd,
                                   const char *cmd, const char *title);

/* Runs an absolute program path and its arguments in a fresh PTY. argv and
 * optional KEY=VALUE overrides are borrowed NULL-terminated arrays. Returns
 * NULL if the terminal cannot start. Direct launches have no shell history. */
struct wsap_term *wsap_term_create_program(int cols, int rows, const char *cwd, const char *title,
                                           const char *const *argv, const char *const *env);

/* Creates a terminal session running cmd through the platform shell with
 * optional KEY=VALUE environment overrides. Dimensions <= 0 default to 80x24.
 * cwd, cmd, and title are copied when non-NULL; a NULL or empty cmd starts an
 * interactive shell, and a non-empty cmd is stored in last_command. env is a
 * borrowed NULL-terminated array (or NULL) applied after TERM and COLORTERM.
 * Returns NULL on allocation or PTY spawn failure. */
struct wsap_term *wsap_term_create_shell(int cols, int rows, const char *cwd, const char *cmd,
                                         const char *title, const char *const *env);

/* Terminates the PTY child, releases wsap_vtcore and snapshot state, and frees
 * t. Passing NULL is safe. */
void wsap_term_destroy(struct wsap_term *t);

/* Returns the PTY master descriptor for event-loop polling, or -1 if t is NULL
 * or the child process has exited. */
int wsap_term_fd(const struct wsap_term *t);

/* Returns a nonblocking descriptor that becomes readable when the reader worker
 * parses output, queues a title/bell event, or finishes draining on EOF.
 * Returns -1 if t is NULL, exited, or has no reader worker. */
int wsap_term_wake_fd(const struct wsap_term *t);

/* Installs or clears an external wakeup callback invoked from the reader worker
 * when new output, host events, or EOF become pending. The callback must be
 * async-light (for example writing to an eventfd) and must never call back into
 * t or wsap_vtcore. Passing NULL clears the callback. Keep ud valid until
 * cleared or wsap_term_destroy() returns. Safe on NULL t. */
void wsap_term_set_wake_cb(struct wsap_term *t, void (*cb)(void *ud), void *ud);

/* Returns true while the reader worker is actively coalescing a sustained
 * output flood. Safe on NULL (returns false). */
bool wsap_term_in_flood(const struct wsap_term *t);

/* Drains queued wakeups and mailbox events, checks child exit status, and
 * marks snapshot_dirty without rebuilding the cached snapshot. Returns true
 * when visible output, title/bell events, or exit state changed (coalescing
 * active mode 2026 synchronized output frames up to 1 second). */
bool wsap_term_poll_events(struct wsap_term *t);

/* Returns the longest time in milliseconds until the next wsap_term_poll_events()
 * call when the wake callback does not run first, or UINT32_MAX when the child
 * has exited. */
uint32_t wsap_term_poll_delay_ms(const struct wsap_term *t);

/* Flushes queued writes, drains pending reader worker updates (or reads PTY
 * output directly when running without a worker), checks child exit status, and
 * refreshes the cached snapshot when output or state changes occur. Returns
 * true if the screen content changed or the child exited during this call. */
bool wsap_term_pump(struct wsap_term *t);

/* Resizes both wsap_vtcore and the underlying PTY. cell_w and cell_h specify
 * cell pixel dimensions (values <= 0 mark pixel dimensions unknown). Returns
 * false without changing PTY dimensions if t is NULL, cols/rows are
 * nonpositive, or wsap_vtcore rejects the resize. */
bool wsap_term_resize(struct wsap_term *t, int cols, int rows,
                      int cell_w, int cell_h);

/* Queues raw UTF-8 bytes for transmission to the PTY and attempts an immediate
 * flush. Returns false if t is NULL, exited, utf8 is NULL with nonzero len,
 * queueing runs out of memory, or writing hits a fatal error. */
bool wsap_term_send_text(struct wsap_term *t, const char *utf8, size_t len);

/* Encodes UTF-8 text using wsap_vtcore_input_encode_paste() (honoring
 * bracketed paste mode, normalizing newlines to CR, and stripping directional
 * format controls), queues the result, and attempts an immediate flush.
 * Returns false on invalid arguments, exited session, or write failure. */
bool wsap_term_send_paste(struct wsap_term *t, const char *utf8, size_t len);

/* Encodes ev through wsap_vtcore_input_encode_key(), updates keyboard modifier
 * tracking, queues any resulting bytes, and attempts an immediate flush.
 * Returns true if the event produced bytes or was consumed, and false on
 * invalid arguments, exited session, unhandled event, or write failure. */
bool wsap_term_send_key(struct wsap_term *t,
                        const struct wsap_vtcore_key_event *ev);

/* Parses a whitespace-separated sequence of Zed-style keystroke strings (such
 * as "ctrl-c", "ctrl-d", "enter", "up", "escape", "alt-b", or "ctrl-x ctrl-c")
 * and transmits their encoded bytes without mutating physical keyboard state.
 * Validates every token before writing. Returns false on invalid specs, exited
 * session, or write failure. */
bool wsap_term_send_keystroke_spec(struct wsap_term *t, const char *spec);

/* Clears selection, scrollback history, and visible screen contents, and homes
 * the cursor without injecting bytes into the child PTY. Safe on NULL. */
void wsap_term_clear(struct wsap_term *t);

/* Scrolls the viewport by delta rows. Positive values move upward into older
 * history; negative values move downward toward the live screen. Safe on
 * NULL. */
void wsap_term_scroll_lines(struct wsap_term *t, int delta);

/* Scrolls the viewport by dir pages (each page is rows - 1 lines, minimum 1).
 * Positive dir scrolls upward into history; negative dir scrolls downward.
 * Safe on NULL. */
void wsap_term_scroll_page(struct wsap_term *t, int dir);

/* Scrolls the viewport to the oldest available scrollback row. Safe on NULL. */
void wsap_term_scroll_to_top(struct wsap_term *t);

/* Scrolls the viewport back to the live screen (offset 0). Safe on NULL. */
void wsap_term_scroll_to_bottom(struct wsap_term *t);

/* Returns the current scrollback offset in rows above the live screen, or 0 if
 * t is NULL. */
int wsap_term_scroll_offset(const struct wsap_term *t);

/* Selects viewport cells from (c1, r1) through (c2, r2) inclusive after
 * clamping to viewport bounds and normalizing endpoint order. Safe on NULL. */
void wsap_term_set_selection(struct wsap_term *t, int c1, int r1,
                             int c2, int r2);

/* Starts a cell, word, or line selection at viewport cell (col, row). */
void wsap_term_select_start(struct wsap_term *t, int col, int row,
                            bool right_half, enum wsap_vtcore_select_unit unit);

/* Extends the active selection to viewport cell (col, row). */
void wsap_term_select_extend(struct wsap_term *t, int col, int row,
                             bool right_half);

/* Selects the entire visible viewport. */
void wsap_term_select_all(struct wsap_term *t);

/* Returns true when the running application requested mouse reporting. */
bool wsap_term_mouse_reporting(const struct wsap_term *t);

/* Encodes and queues ev to the PTY according to active vtcore mouse modes. */
bool wsap_term_send_mouse(struct wsap_term *t,
                          const struct wsap_vtcore_mouse_event *ev);

/* Returns a heap-allocated hyperlink URL at viewport cell (col, row), or NULL. */
char *wsap_term_link_at(const struct wsap_term *t, int col, int row);

/* The shell's reported directory, with process and launch-directory fallbacks.
 * The caller owns the result. */
char *wsap_term_cwd(const struct wsap_term *t);

/* Clears any active selection in both wrapper state and wsap_vtcore. Safe on
 * NULL. */
void wsap_term_clear_selection(struct wsap_term *t);

/* Copies the currently selected UTF-8 text into a newly allocated NUL-terminated
 * buffer. The caller releases the returned pointer with free(). Returns NULL
 * if t is NULL, no selection exists, or allocation fails. */
char *wsap_term_copy_selection(const struct wsap_term *t);

/* Toggles vi-mode cursor navigation. Entering vi mode initializes vi_col and
 * vi_row to the current cursor position clamped to the viewport. Safe on
 * NULL. */
void wsap_term_toggle_vi_mode(struct wsap_term *t);

/* Returns whether vi-mode navigation is active, or false if t is NULL. */
bool wsap_term_is_vi_mode(const struct wsap_term *t);

/* Moves the vi-mode cursor by (dx, dy) cells while vi mode is active. Clamps
 * vi_col to the viewport width and scrolls the viewport when dy moves past the
 * top or bottom viewport row. Extends active visual selection. Safe on NULL. */
void wsap_term_vi_move(struct wsap_term *t, int dx, int dy);

/* Moves the vi-mode cursor to the start of the next word (or end of the
 * current/next word when end_of_word is true). Safe on NULL. */
void wsap_term_vi_word_next(struct wsap_term *t, bool end_of_word);

/* Moves the vi-mode cursor to the start of the previous word. Safe on NULL. */
void wsap_term_vi_word_prev(struct wsap_term *t);

/* Moves the vi-mode cursor to the last non-whitespace column of the current
 * row (or column 0 if blank). Safe on NULL. */
void wsap_term_vi_line_end(struct wsap_term *t);

/* Moves the vi-mode cursor to the oldest scrollback row (top). Safe on NULL. */
void wsap_term_vi_jump_top(struct wsap_term *t);

/* Moves the vi-mode cursor to the bottom live screen row. Safe on NULL. */
void wsap_term_vi_jump_bottom(struct wsap_term *t);

/* Moves the vi-mode cursor by dir half-pages (+1 down, -1 up). Safe on NULL. */
void wsap_term_vi_half_page(struct wsap_term *t, int dir);

/* Sets vi-mode visual selection state (0 = off, 1 = cell, 2 = line). Passing
 * 0 clears any active selection. Safe on NULL. */
void wsap_term_vi_set_visual(struct wsap_term *t, int mode);

/* Scrolls the viewport so hist_row (measured upward from the bottom live row)
 * is centered, and places the vi-mode cursor on (col, target_row). Safe on NULL. */
void wsap_term_vi_goto_hist(struct wsap_term *t, int hist_row, int col);

/* Scrolls the viewport to center hist_row (measured upward from the bottom
 * live row). Safe on NULL. */
void wsap_term_scroll_to_hist_row(struct wsap_term *t, int hist_row);

/* Searches visible screen and scrollback history (up to 10,000 rows) for query,
 * storing matches ordered from oldest to newest in out (up to max_out) and
 * setting *out_truncated when additional matches or rows exceed the limit.
 * Restores the current scroll offset before returning. Returns total stored
 * match count, or 0 on NULL/empty query. */
size_t wsap_term_search_scrollback(struct wsap_term *t, const char *query,
                                   bool case_sensitive,
                                   struct wsap_term_match *out, size_t max_out,
                                   bool *out_truncated);

/* Applies theme to wsap_vtcore and marks the snapshot dirty. Safe on NULL. */
void wsap_term_set_theme(struct wsap_term *t,
                         const struct wsap_vtcore_theme *theme);

/* Refreshes the cached snapshot when marked dirty and returns a borrowed
 * pointer owned by t. The pointer remains valid until the next snapshot update
 * or wsap_term_destroy(). Returns NULL if t is NULL or lacks a snapshot. */
const struct wsap_vtcore_snapshot *wsap_term_snapshot(struct wsap_term *t);

/* Stores cmdline in last_command, queues cmdline followed by '\r' to the PTY,
 * and attempts an immediate flush. Returns false if t is NULL, exited, cmdline
 * is NULL or empty, allocation fails, or writing fails. */
bool wsap_term_run_command(struct wsap_term *t, const char *cmdline);

#ifdef __cplusplus
}
#endif

#endif
