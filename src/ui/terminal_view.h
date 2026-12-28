#ifndef WSAP_UI_TERMINAL_VIEW_H
#define WSAP_UI_TERMINAL_VIEW_H

#include <stdbool.h>
#include <stdint.h>

#include <wui_tk/view.h>

#include "terminal/terminal.h"
#include "ui/mono.h"
#include "ui/theme.h"

struct wsap_term_render_cache;

/* Invoked when the user Ctrl+Clicks a detected file:line[:col] reference. */
typedef void (*wsap_term_open_file_cb)(void *ud, const char *path,
                                       uint32_t line, uint32_t col);

/* Retained wui_tk widget hosting an interactive wsap_vtcore terminal session. */
typedef struct wsap_terminal_view {
    wui_tk_widget widget;
    struct wsap_term *term;
    const wsap_theme *theme;
    wui_tk_font_session *fonts;
    int font_size_px; /* Logical pixels. */
    wsap_mono_metrics mono;
    /* Device pixels. */
    int pad_x;
    int pad_y;
    int cell_w;
    int cell_h;
    /* Fractions of grid cells, or of mouse reports when tracking is active. */
    wui_tk_vec2f scroll_remainder; /* Device pixels toward the next cell. */
    bool scroll_reports_mouse;
    bool selecting;
    bool sel_drag_started;
    bool sel_anchor_right_half;
    int sel_anchor_col;
    int sel_anchor_row;
    uint64_t last_click_ms;
    wui_tk_vec2i last_click_pos;
    int click_count;
    bool cursor_blink_on;
    uint64_t next_blink_ms;
    bool (*on_action)(void *ud, const char *action_name, const char *arg_json);
    bool (*on_key)(void *ud, const wui_tk_key_event *ev);
    void (*on_context_menu)(void *ud, struct wsap_terminal_view *view, wui_tk_vec2i pos);
    void (*on_paste_request)(void *ud, struct wsap_terminal_view *view, bool primary);
    void *cb_ud;
    wsap_term_open_file_cb on_open_file;
    void *on_open_file_ud;
    /* Drag-select auto-scroll state. */
    wui_tk_vec2i sel_last_pos;
    int sel_last_col;
    bool sel_last_right_half;
    uint64_t next_autoscroll_ms;
    /* Hovered OSC 8 URL, plain URL, or file:line[:col] span. */
    bool hover_link_valid;
    bool hover_link_is_url;
    int hover_link_row;
    int hover_link_start;
    int hover_link_end;
    uint32_t hover_link_line;
    uint32_t hover_link_col;
    char hover_link_target[1024];
    /* Inline scrollback search bar state. */
    bool search_open;
    bool search_closing;
    bool search_anim_active;
    bool search_from_vi;
    bool search_truncated;
    float search_anim;
    uint64_t search_anim_start_ms;
    char search_query[256];
    size_t search_query_len;
    struct wsap_term_match *search_matches;
    size_t search_match_count;
    size_t search_match_cap;
    size_t search_current;
    int search_hover_btn;
    wui_tk_rect2i search_bar_rect;
    wui_tk_rect2i search_prev_rect;
    wui_tk_rect2i search_next_rect;
    wui_tk_rect2i search_close_rect;
    /* Side-by-side split pane active/inactive decoration state. */
    bool has_split_state;
    bool is_active_pane;
    /* Retained per-row display cache and hit/miss/rotation telemetry. */
    struct wsap_term_render_cache *render_cache;
    uint64_t render_cache_hits;
    uint64_t render_cache_misses;
    uint64_t render_cache_rotations;
} wsap_terminal_view;

/* Initializes caller-owned storage for a terminal view bound to term. The view
 * borrows term, theme, and fonts. Call wsap_terminal_view_destroy() before
 * freeing view or destroying term. */
void wsap_terminal_view_init(wsap_terminal_view *view,
                             struct wsap_term *term,
                             const wsap_theme *theme,
                             wui_tk_font_session *fonts,
                             int font_size_px);

/* Releases widget resources owned by view without freeing view or term. */
void wsap_terminal_view_destroy(wsap_terminal_view *view);

/* Updates the terminal theme colors and triggers a repaint. */
void wsap_terminal_view_set_theme(wsap_terminal_view *view,
                                  const wsap_theme *theme);

/* Updates the terminal font size in logical pixels and recalculates cell grid. */
void wsap_terminal_view_set_font_size(wsap_terminal_view *view,
                                      int font_size_px);

/* Syncs PTY and vtcore dimensions to the current widget pixel bounds. */
void wsap_terminal_view_sync_size(wsap_terminal_view *view);

/* Handles a paste payload received from the host clipboard. */
void wsap_terminal_view_paste(wsap_terminal_view *view,
                              const char *utf8, size_t len);

/* Copies the current terminal selection to the host clipboard. */
bool wsap_terminal_view_copy(wsap_terminal_view *view);

/* Registers the callback invoked when the user Ctrl+Clicks a detected
 * file:line[:col] reference. Passing NULL clears the callback. */
void wsap_terminal_view_set_open_file_cb(struct wsap_terminal_view *tv,
                                         wsap_term_open_file_cb cb, void *ud);

/* Opens or closes the inline scrollback search bar. Safe on NULL. */
void wsap_terminal_view_set_search_open(struct wsap_terminal_view *tv,
                                        bool open);

/* Writes UTF-8 text to the terminal PTY (honoring bracketed paste mode when
 * active and writing raw bytes otherwise), scrolling back to the live screen
 * if scrolled into history. Safe on NULL or empty input. */
void wsap_terminal_view_send_text(struct wsap_terminal_view *tv,
                                  const char *utf8, size_t len);

/* Sets active visual state for side-by-side split dock terminals (top accent
 * hairline on the active pane, subtle dimming overlay on inactive panes).
 * Safe on NULL. */
void wsap_terminal_view_set_active(struct wsap_terminal_view *tv, bool active);

#endif /* WSAP_UI_TERMINAL_VIEW_H */
