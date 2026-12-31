#ifndef WSAP_UI_DND_H
#define WSAP_UI_DND_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <wui_tk/anim.h>
#include <wui_tk/font.h>
#include <wui_tk/geom.h>
#include <wui_tk/view.h>

#include "ui/icons/icons.h"
#include "ui/theme/theme.h"

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

/* Minimum pointer movement in logical pixels before a drag candidate activates. */
#define WSAP_DND_DRAG_THRESHOLD_PX 6

/* Single-layer Gaussian shadow blur radius in logical pixels for the drag ghost. */
#define WSAP_DND_GHOST_SHADOW_BLUR_PX 14

/* Payload category carried by an active drag operation. */
typedef enum wsap_dnd_kind {
    WSAP_DND_NONE = 0,
    WSAP_DND_FILE,
    WSAP_DND_DIR,
    WSAP_DND_TAB,
    WSAP_DND_DOCK_TERM,
    WSAP_DND_DOCK_PANEL,
} wsap_dnd_kind;

/* Drop zone category reported by the hit-test callback. */
typedef enum wsap_dnd_target_kind {
    WSAP_DND_TARGET_NONE = 0,
    WSAP_DND_TARGET_TAB_BAR,
    WSAP_DND_TARGET_PANE_CENTER,
    WSAP_DND_TARGET_PANE_LEFT,
    WSAP_DND_TARGET_PANE_RIGHT,
    WSAP_DND_TARGET_PANE_TOP,
    WSAP_DND_TARGET_PANE_BOTTOM,
    WSAP_DND_TARGET_TREE_DIR,
    WSAP_DND_TARGET_BOTTOM_TERM_BAR,
    WSAP_DND_TARGET_BOTTOM_TERM_DOCK,
    WSAP_DND_TARGET_DOCK_HEADER,
    WSAP_DND_TARGET_FLOAT,
} wsap_dnd_target_kind;

/* Internal lifecycle phase of a drag-and-drop controller. */
typedef enum wsap_dnd_phase {
    WSAP_DND_PHASE_IDLE = 0,
    WSAP_DND_PHASE_TRACKING,
    WSAP_DND_PHASE_ACTIVE,
    WSAP_DND_PHASE_SETTLING_DROP,
    WSAP_DND_PHASE_SETTLING_CANCEL,
} wsap_dnd_phase;

/* Value-copied descriptor of the item being dragged. */
typedef struct wsap_dnd_payload {
    wsap_dnd_kind kind;
    char label[128];
    char path[PATH_MAX];
    size_t src_pane_idx;
    size_t src_tab_idx;
    size_t dock_term_idx;
    int dock_panel_id;
    int src_dock;
    bool whole_group;
    bool suppress_snap;
    wui_tk_rect2i dock_area;
    wui_tk_vec2f grab; /* Logical offset in the source window. */
    wsap_icon_id icon_id;
    bool is_dir;
    wui_tk_rect2i origin_rect;
} wsap_dnd_payload;

/* Visual preview geometry and destination metadata returned by hit testing. */
typedef struct wsap_dnd_target {
    wsap_dnd_target_kind kind;
    size_t pane_idx;
    size_t insert_idx;
    int dst_dock;
    int32_t line_x;
    int32_t line_y;
    int32_t line_h;
    wui_tk_rect2i preview_rect;
    char target_path[PATH_MAX];
    wui_tk_rect2i row_rect;
} wsap_dnd_target;

/* Application callbacks decoupling the drag-and-drop overlay from workspace internals.
 * Callbacks run synchronously during pointer moves, releases, or cancellation. Keep ud
 * and the wsap_dnd controller alive for the duration of each callback. */
typedef struct wsap_dnd_callbacks {
    void *ud;
    /* Queries the drop target under pos (surface pixels) for payload. Return true and
     * populate out_target when pos accepts payload, or return false for no drop target. */
    bool (*hit_test)(void *ud,
                     wui_tk_vec2i pos,
                     const wsap_dnd_payload *payload,
                     wsap_dnd_target *out_target);
    /* Commits a completed drop of payload onto target. Required for active drops. */
    void (*on_drop)(void *ud,
                    const wsap_dnd_payload *payload,
                    const wsap_dnd_target *target);
    /* Notifies the application when an active drag cancels or releases over no target. */
    void (*on_cancel)(void *ud, const wsap_dnd_payload *payload);
} wsap_dnd_callbacks;

/* Animated rectangle channel interpolated smoothly via scalar animations. */
typedef struct wsap_dnd_rect_anim {
    wui_tk_scalar_anim x;
    wui_tk_scalar_anim y;
    wui_tk_scalar_anim w;
    wui_tk_scalar_anim h;
    wui_tk_scalar_anim opacity;
    bool snapped;
} wsap_dnd_rect_anim;

/* Animated vertical insertion pill channel for tab bars and terminal strips. */
typedef struct wsap_dnd_line_anim {
    wui_tk_scalar_anim x;
    wui_tk_scalar_anim y;
    wui_tk_scalar_anim h;
    wui_tk_scalar_anim opacity;
    bool snapped;
} wsap_dnd_line_anim;

/* Cached ghost card layout measurements avoiding per-frame font shaping during drag. */
typedef struct wsap_dnd_ghost_cache {
    wui_tk_font_session *fonts;
    uint64_t font_epoch;
    float dpr;

    const char *badge_ptr;
    char badge_text[64];
    size_t badge_len;
    float badge_w;
    bool badge_valid;

    char raw_label[128];
    size_t raw_label_len;
    float full_label_w;
    bool full_label_valid;

    char trunc_label[128];
    size_t trunc_len;
    int32_t trunc_w;
    int32_t trunc_max_w;
    bool trunc_valid;

    const wsap_theme *icon_theme;
    wsap_icon_id icon_id;
    wui_tk_color icon_tint;
    bool icon_valid;
} wsap_dnd_ghost_cache;

/* Retained overlay widget and animation state for in-window drag and drop. */
typedef struct wsap_dnd {
    wui_tk_widget overlay;
    wui_tk_surface *surface;
    wsap_dnd_callbacks cb;
    const wsap_theme *theme;
    wui_tk_font_session *fonts;
    wsap_icon_cache *icon_cache;

    wsap_dnd_phase phase;
    wsap_dnd_payload payload;
    wsap_dnd_target target;
    wsap_dnd_target badge_target;

    wui_tk_vec2i press_pos;
    wui_tk_vec2i pointer_pos;
    wui_tk_rect2i origin_rect;
    wui_tk_vec2f settle_pos;
    uint64_t last_tick_ms;

    wui_tk_spring_state ghost_x;
    wui_tk_spring_state ghost_y;
    wui_tk_scalar_anim ghost_scale;
    wui_tk_scalar_anim ghost_opacity;
    wui_tk_scalar_anim badge_opacity;

    wsap_dnd_rect_anim preview;
    wsap_dnd_line_anim insert_line;
    wsap_dnd_rect_anim tree_row;
    wsap_dnd_ghost_cache ghost_cache;
    bool initialized;
} wsap_dnd;

/* Initializes dnd to an idle controller borrowing cb->ud until destruction. Safe to call
 * with NULL cb (installs no-op callbacks). Call wsap_dnd_destroy() to release the overlay. */
void wsap_dnd_init(wsap_dnd *dnd, const wsap_dnd_callbacks *cb);

/* Detaches the overlay widget from its surface (when still attached), destroys the
 * widget state, and zeroes dnd. Safe to call with NULL or an uninitialized struct. */
void wsap_dnd_destroy(wsap_dnd *dnd);

/* Attaches the drag overlay widget as a pointer-transparent topmost overlay on surf,
 * detaching it from any previous surface first. The overlay stays hidden while idle.
 * Returns false when dnd or surf is NULL or surf rejects the overlay. */
bool wsap_dnd_attach_surface(wsap_dnd *dnd, wui_tk_surface *surf);

/* Updates borrowed theme colors and the font session used when painting the overlay.
 * Pass NULL for theme or fonts to fall back to default dark colors or cell-grid text. */
void wsap_dnd_set_theme(wsap_dnd *dnd, const wsap_theme *theme, wui_tk_font_session *fonts);

/* Updates the borrowed icon cache used to draw crisp ghost card icons. Pass NULL to
 * disable cached SVG icons and draw a minimal geometric fallback icon instead. */
void wsap_dnd_set_icon_cache(wsap_dnd *dnd, wsap_icon_cache *icon_cache);

/* Begins tracking a potential drag from press_pos without activating the overlay until
 * the pointer moves at least WSAP_DND_DRAG_THRESHOLD_PX logical pixels. Copies payload and
 * origin_rect (used for snap-back on cancel). Cancels any prior tracking or active drag
 * silently without invoking on_cancel. No-op when dnd or payload is NULL or
 * payload->kind is WSAP_DND_NONE. */
void wsap_dnd_begin_candidate(wsap_dnd *dnd,
                              const wsap_dnd_payload *payload,
                              wui_tk_vec2i press_pos,
                              wui_tk_rect2i origin_rect);

/* Updates drag tracking or active drag state for a pointer motion event at pos (surface
 * pixels) and time_ms. Activates the drag and unhides the overlay once displacement from
 * press_pos reaches WSAP_DND_DRAG_THRESHOLD_PX. Returns true when the drag is active
 * (either newly activated or already active), and false when idle, settling, or still
 * below the threshold. */
bool wsap_dnd_pointer_move(wsap_dnd *dnd, wui_tk_vec2i pos, uint64_t time_ms);

/* Finishes the current candidate or active drag at pos (surface pixels) and time_ms.
 * When a drag was active, re-evaluates hit_test at pos, starts the drop or snap-back
 * settle animation, invokes on_drop (for a valid target) or on_cancel (when no target
 * matched), and returns true. When only tracking below threshold or idle, clears
 * candidate state and returns false so normal click handling proceeds untouched. */
bool wsap_dnd_pointer_release(wsap_dnd *dnd, wui_tk_vec2i pos, uint64_t time_ms);

/* Cancels tracking or an active drag at time_ms. For an active drag, starts the
 * snap-back settle animation and invokes on_cancel when registered. For a pre-threshold
 * candidate, returns to idle without invoking on_cancel or unhiding the overlay. */
void wsap_dnd_cancel(wsap_dnd *dnd, uint64_t time_ms);

/* Returns true while a drag has crossed the threshold and has not been released or
 * canceled. Returns false when idle, pre-threshold tracking, or settling. */
bool wsap_dnd_is_active(const wsap_dnd *dnd);

/* Returns true while a candidate press is being tracked or a drag is active. Returns
 * false when idle or settling. */
bool wsap_dnd_is_tracking(const wsap_dnd *dnd);

/* Returns true while a drop fade or cancel snap-back animation is still running. */
bool wsap_dnd_is_settling(const wsap_dnd *dnd);

/* Returns a borrowed pointer to the current drag payload while tracking or active, or
 * NULL otherwise. */
const wsap_dnd_payload *wsap_dnd_active_payload(const wsap_dnd *dnd);

/* Returns a borrowed pointer to the current drop target while active, or NULL otherwise. */
const wsap_dnd_target *wsap_dnd_active_target(const wsap_dnd *dnd);

/* Advances drag spring and transition animations to now_ms and hides the overlay once
 * settling finishes. Returns now_ms while animations remain active (requesting the next
 * display refresh), or 0 when settled or idle. */
uint64_t wsap_dnd_tick(wsap_dnd *dnd, uint64_t now_ms);

/* Computes the drop zone inside pane_rect containing pos using 25% edge split strips
 * (resolving corner overlap by nearest normalized edge) and a 50% center zone. Writes
 * the resulting split or full-pane preview rectangle into out_preview when non-NULL.
 * Returns WSAP_DND_TARGET_NONE and zeroes out_preview when pane_rect is empty or pos
 * lies outside pane_rect. */
wsap_dnd_target_kind wsap_dnd_compute_pane_zone(wui_tk_rect2i pane_rect,
                                                wui_tk_vec2i pos,
                                                wui_tk_rect2i *out_preview);

/* Four edge targets form a directional cluster around the workspace center.
 * Each direction also has a matching target on the outer edge. */
wui_tk_rect2i wsap_dnd_guide_rect(wui_tk_rect2i area, int dock, bool outer, float scale);

/* Returns a static human-readable badge label for target kind, or NULL for
 * WSAP_DND_TARGET_NONE or an unrecognized value. */
const char *wsap_dnd_target_badge(wsap_dnd_target_kind kind);

/* Returns a static human-readable badge label for target in the context of payload.
 * For WSAP_DND_TARGET_DOCK_HEADER, distinguishes reordering within the same dock
 * ("Reorder Tab") from moving to the left, right, or bottom dock. Falls back to
 * wsap_dnd_target_badge() for all other target kinds. Returns NULL when target is NULL
 * or target->kind is WSAP_DND_TARGET_NONE. */
const char *wsap_dnd_target_badge_for(const wsap_dnd_payload *payload,
                                      const wsap_dnd_target *target);

#endif /* WSAP_UI_DND_H */
