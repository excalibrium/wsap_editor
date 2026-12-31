#ifndef WSAP_UI_TERMINAL_VIEW_H
#define WSAP_UI_TERMINAL_VIEW_H

#include <stdbool.h>
#include <stdint.h>

#include <wui_tk/grid.h>
#include <wui_tk/view.h>

#include "terminal/terminal.h"
#include "ui/caret.h"
#include "ui/mono.h"
#include "ui/theme/theme.h"
#include "ui/terminal/links.h"
#include "ui/scrollbar.h"

struct wsap_term_render_cache;

/* Open a resolved local file, optionally at a one-based line and column. */
typedef void (*wsap_term_open_file_cb)(void *ud, const char *path,
                                       uint32_t line, uint32_t col);

/* Sentinel indicating that a terminal view renders through scene text runs
 * rather than an embedded wui_tk_grid_frame slot. */
#define WSAP_TERM_GRID_SLOT_NONE UINT32_MAX

/* Maximum number of simultaneously visible terminal grid slots collected into
 * one wsap_term_grid_batch. */
#define WSAP_TERM_MAX_GRID_SLOTS 16u

/* Immutable per-frame terminal snapshot metadata borrowed by wui_tk_grid_view
 * callbacks during wui_tk_renderer_draw_grid(). */
typedef struct wsap_term_grid_entry {
    const struct wsap_vtcore_snapshot *snap;
    int cols;
    int rows;
    uint64_t palette_gen;
    uint32_t default_fg;
    uint32_t default_bg;
    uint32_t cursor_color;
    uint32_t selection_fg;
    uint32_t selection_bg;
    int cursor_x;
    int cursor_y;
    int cursor_style;
    bool has_selection;
    bool reverse_video;
    bool blink_on;
} wsap_term_grid_entry;

/* Frame-scoped array of embedded terminal grid views passed to
 * wui_tk_grid_frame.grid_slots. Zero-initialized storage is valid. */
typedef struct wsap_term_grid_batch {
    wsap_term_grid_entry entries[WSAP_TERM_MAX_GRID_SLOTS];
    wui_tk_grid_view views[WSAP_TERM_MAX_GRID_SLOTS];
    uint32_t count;
} wsap_term_grid_batch;

/* Retained wui_tk widget hosting an interactive wsap_vtcore terminal session. */
typedef struct wsap_terminal_view {
    wui_tk_widget widget;
    struct wsap_term *term;
    const wsap_theme *theme;
    struct wsap_icon_cache *icon_cache; /* Borrowed from the workspace. */
    wui_tk_font_session *fonts;
    float font_size_px; /* Logical pixels. */
    wsap_mono_metrics mono;
    /* Device pixels. */
    int pad_x;
    int pad_y;
    int cell_w;
    int cell_h;
    /* Fractions of grid cells, or of mouse reports when tracking is active. */
    wui_tk_vec2f scroll_remainder; /* Device pixels toward the next cell. */
    bool scroll_reports_mouse;
    wsap_scrollbar scrollbar;
    bool selecting;
    bool sel_drag_started;
    bool sel_anchor_right_half;
    int sel_anchor_col;
    int sel_anchor_row;
    uint64_t last_click_ms;
    wui_tk_vec2i last_click_pos;
    int click_count;
    wsap_caret caret;
    bool (*on_action)(void *ud, const char *action_name, const char *arg_json);
    bool (*on_key)(void *ud, const wui_tk_key_event *ev);
    void (*on_context_menu)(void *ud, struct wsap_terminal_view *view, wui_tk_vec2i pos);
    void *cb_ud;
    wsap_term_open_file_cb on_open_file;
    void *on_open_file_ud;
    /* Drag-select auto-scroll state. */
    wui_tk_vec2i sel_last_pos;
    int sel_last_col;
    bool sel_last_right_half;
    uint64_t next_autoscroll_ms;
    const wsap_project *project;
    void (*on_open_url)(void *ud, const char *url);
    /* The candidate is held during a click and revalidated on release. */
    bool hover_link_valid;
    bool link_pressed;
    wsap_terminal_link hover_link;
    uint64_t hover_link_version;
    int hover_link_offset;
    /* Inline scrollback search bar state. */
    bool search_open;
    bool search_selected;
    bool search_closing;
    bool search_anim_active;
    bool search_from_vi;
    bool search_retained;
    bool search_truncated;
    float search_anim;
    uint64_t search_anim_start_ms;
    char search_query[256];
    size_t search_query_len;
    struct wsap_term_match *search_matches;
    size_t search_match_count;
    size_t search_match_cap;
    size_t search_current;
    uint64_t search_version;
    uint64_t search_feed_seq;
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
    /* Embedded wui_tk_grid_frame slot state (WSAP_TERM_GRID_SLOT_NONE disables). */
    bool grid_enabled;
    bool grid_metrics_valid;
    uint32_t grid_slot;
    uint32_t last_margin_bg;
    wui_tk_grid_font grid_font;
    uint64_t grid_font_epoch;
} wsap_terminal_view;

/* Initializes caller-owned storage for a terminal view bound to term. The view
 * borrows term, theme, and fonts. Call wsap_terminal_view_destroy() before
 * freeing view or destroying term. */
void wsap_terminal_view_init(wsap_terminal_view *view,
                             struct wsap_term *term,
                             const wsap_theme *theme,
                             wui_tk_font_session *fonts,
                             float font_size_px);

/* Releases widget resources owned by view without freeing view or term. */
void wsap_terminal_view_destroy(wsap_terminal_view *view);

/* Updates the terminal theme colors and triggers a repaint. */
void wsap_terminal_view_set_theme(wsap_terminal_view *view,
                                  const wsap_theme *theme);

/* Copies the family and applies the logical pixel size to the view. */
void wsap_terminal_view_set_font(wsap_terminal_view *view, const char *family, float size_px);

/* Updates the terminal font size in logical pixels and recalculates cell grid. */
void wsap_terminal_view_set_font_size(wsap_terminal_view *view,
                                      float font_size_px);

/* Syncs PTY and vtcore dimensions to the current widget pixel bounds. */
void wsap_terminal_view_sync_size(wsap_terminal_view *view);

/* Requests a paste into the focused terminal or its Find field. Returns
 * false if the view lacks focus or its host cannot request the selection. */
bool wsap_terminal_view_request_paste(wsap_terminal_view *view, bool primary);

/* Inserts clipboard text in the Find field or sends it to the terminal. */
void wsap_terminal_view_paste(wsap_terminal_view *view,
                              const char *utf8, size_t len);

/* Copies the current terminal selection to the host clipboard. */
bool wsap_terminal_view_copy(wsap_terminal_view *view);

/* Cut is only available for selected Find text. Shell output is read-only. */
bool wsap_terminal_view_cut_query(wsap_terminal_view *view);

/* Registers the callback for local file links. Passing NULL clears the callback. */
void wsap_terminal_view_set_open_file_cb(struct wsap_terminal_view *tv,
                                         wsap_term_open_file_cb cb, void *ud);

/* Selects the next search match for nonnegative delta or the previous one for
 * negative delta. Wraps at either end and ignores an empty result set. */
void wsap_terminal_view_search_step(wsap_terminal_view *view, int delta);

/* Opens or closes the inline scrollback search bar. Safe on NULL. */
void wsap_terminal_view_set_search_open(struct wsap_terminal_view *tv,
                                        bool open);

/* Inserts text in terminal Find when open. Otherwise pastes to the PTY and
 * scrolls to the live screen. Safe on NULL or empty input. */
void wsap_terminal_view_send_text(struct wsap_terminal_view *tv,
                                  const char *utf8, size_t len);

/* Marks the terminal as the active or inactive side of a split. Ignores NULL. */
void wsap_terminal_view_set_active(struct wsap_terminal_view *tv, bool active);

/* Clears split decorations when a terminal becomes a standalone view. Ignores NULL. */
void wsap_terminal_view_clear_split(wsap_terminal_view *view);

/* Walks visible wsap_terminal_view widgets under root, enables grid-slot mode
 * on each with stable indices in [0, WSAP_TERM_MAX_GRID_SLOTS), populates
 * batch with borrowed wui_tk_grid_view descriptors valid until the next
 * snapshot update or terminal destruction, and sets batch->count. Call on the
 * UI thread after wui_tk_surface_prepare() and before building the scene, and
 * again after scene build if deferred layout can move or resize a terminal.
 * Retains no widget pointers in batch after returning. Safe on NULL inputs. */
void wsap_terminal_view_collect_grids(wui_tk_widget *root,
                                      wsap_term_grid_batch *batch);

#endif /* WSAP_UI_TERMINAL_VIEW_H */
