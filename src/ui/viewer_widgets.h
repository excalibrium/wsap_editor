#ifndef WSAP_UI_VIEWER_WIDGETS_H
#define WSAP_UI_VIEWER_WIDGETS_H

#include <stdbool.h>
#include <stdint.h>

#include <wui_tk/view.h>

#include "ide/actions.h"
#include "ide/git.h"
#include "ide/task/tasks.h"
#include "ide/viewers.h"
#include "ui/theme/theme.h"
#include "ui/scrollbar.h"

/* Preview font sizes, text layout, and scroll distances use logical pixels.
 * The attached surface supplies the font session for measurement and painting. */

/* File size limit for previews that need the whole source in memory. */
#define WSAP_VIEWER_MAX_BYTES (64u * 1024u * 1024u)

/* Retained Markdown preview widget rendering parsed wsap_md_doc blocks. */
typedef struct wsap_md_view {
    wui_tk_widget widget;
    wsap_md_doc doc;
    char *source_path;
    const wsap_theme *theme;
    wui_tk_font_session *fonts;
    float font_size_px;
    wsap_scrollbar scrollbar;
    int scroll_y_px;
    float scroll_remainder;
    int content_h_px;
} wsap_md_view;

/* Raster image and SVG preview. At 100% zoom, each image pixel spans one
 * device pixel. Pan offsets and drag positions use device pixels. */
typedef struct wsap_img_view {
    wui_tk_widget widget;
    struct wsap_image image;
    uint32_t *argb;
    uint64_t generation;
    bool has_transparency;
    wsap_svg_info svg_info;
    wsap_image_view view_state;
    char *source_path;
    bool is_svg;
    const wsap_theme *theme;
    wui_tk_font_session *fonts;
    float pan_x;
    float pan_y;
    bool fit_to_view;
    bool dragging;
    wui_tk_vec2i drag_last;
} wsap_img_view;

/* Retained CSV/TSV tabular grid widget supporting cell navigation and selection. */
typedef struct wsap_table_view {
    wui_tk_widget widget;
    wsap_table_doc doc;
    char *source_path;
    const wsap_theme *theme;
    wui_tk_font_session *fonts;
    float font_size_px;
    int scroll_row;
    wsap_scrollbar vbar, hbar;
    int scroll_col;
    wui_tk_vec2f scroll_in_cell;
    int col_w;
} wsap_table_view;

struct wsap_nb_layout_cache;
struct wsap_git_lane_row;

/* Retained Jupyter notebook viewer/editor widget backed by wsap_notebook. */
typedef struct wsap_notebook_view {
    wui_tk_widget widget;
    wsap_notebook nb;
    char *source_path;
    const wsap_theme *theme;
    wui_tk_font_session *fonts;
    float font_size_px;
    wsap_scrollbar scrollbar;
    int scroll_y_px;
    float scroll_remainder;
    struct wsap_nb_layout_cache *layout_cache;
} wsap_notebook_view;

/* Retained Git commit graph viewer rendering topology lanes and summaries. */
typedef struct wsap_git_graph_view {
    wui_tk_widget widget;
    wsap_git_commit_info *commits;
    size_t commit_count;
    struct wsap_git_lane_row *lane_rows;
    uint8_t lane_count;
    size_t selected;
    void (*on_open_commit)(void *ud, const char *hash);
    void *open_commit_ud;
    char tooltip[1024];
    const wsap_theme *theme;
    wui_tk_font_session *fonts;
    float font_size_px;
    int scroll_row;
    wsap_scrollbar scrollbar;
    float scroll_in_row;
} wsap_git_graph_view;

/* Parses len bytes of Markdown and initializes a preview at the top. */
void wsap_md_view_init(wsap_md_view *v, const char *path, const char *src, size_t len,
                       const wsap_theme *theme, wui_tk_font_session *fonts, float font_size_px);
/* Replaces the Markdown source and clamps the current scroll offset to the new content. */
void wsap_md_view_set_source(wsap_md_view *v, const char *src, size_t len);
/* Scrolls by delta_px logical pixels. Positive values scroll down. */
void wsap_md_view_scroll(wsap_md_view *v, int delta_px);
/* Scrolls by one overlapping page in the current viewport. */
void wsap_md_view_scroll_page(wsap_md_view *v, bool down);
/* Jumps to the bottom when to_bottom is true or to the top otherwise. */
void wsap_md_view_scroll_edge(wsap_md_view *v, bool to_bottom);
/* Applies the preview theme and schedules a repaint. */
void wsap_md_view_set_theme(wsap_md_view *v, const wsap_theme *theme);
/* Releases the widget, parsed document, and source path. */
void wsap_md_view_destroy(wsap_md_view *v);

/* Initializes the widget even if decoding fails. Returns true for a decoded image. */
bool wsap_img_view_init(wsap_img_view *v, const char *path, bool is_svg,
                        const wsap_theme *theme, wui_tk_font_session *fonts);
/* Replaces SVG pixels from the editor buffer without changing the user's zoom.
 * An invalid source clears stale pixels and returns false. */
bool wsap_img_view_set_svg(wsap_img_view *v, const char *src, size_t len);
/* Returns the image area in widget-local device pixels, excluding the status bar. */
wui_tk_rect2i wsap_img_view_canvas_px(const wsap_img_view *v);
/* Applies image zoom commands. Fit follows the canvas until a manual zoom or pan. */
bool wsap_img_view_apply_action(wsap_img_view *v, wsap_action_id action);
/* Applies the preview theme and schedules a repaint. */
void wsap_img_view_set_theme(wsap_img_view *v, const wsap_theme *theme);
/* Releases the widget, cached pixels, and source path. */
void wsap_img_view_destroy(wsap_img_view *v);

/* Parses len bytes of delimited text and initializes the table widget. */
void wsap_table_view_init(wsap_table_view *v, const char *path, const char *src, size_t len,
                          const wsap_theme *theme, wui_tk_font_session *fonts, float font_size_px);
/* Reparses the current table and clamps its selection and viewport to the new data. */
void wsap_table_view_set_source(wsap_table_view *v, const char *src, size_t len);
/* Returns the number of columns and rows in a page, each at least one. */
wui_tk_vec2i wsap_table_view_page(const wsap_table_view *v);
/* Moves and reveals the focused cell, preserving the anchor when extend is true. */
void wsap_table_view_move(wsap_table_view *v, int64_t dr, int64_t dc, bool extend);
/* Applies the table theme and schedules a repaint. */
void wsap_table_view_set_theme(wsap_table_view *v, const wsap_theme *theme);
/* Releases the widget, table data, and source path. */
void wsap_table_view_destroy(wsap_table_view *v);

/* Loads the notebook at path or starts an empty notebook for NULL. */
void wsap_notebook_view_init(wsap_notebook_view *v, const char *path,
                             const wsap_theme *theme, wui_tk_font_session *fonts, float font_size_px);
/* Applies the notebook theme and schedules a repaint. */
void wsap_notebook_view_set_theme(wsap_notebook_view *v, const wsap_theme *theme);
/* Releases the widget, notebook, layout cache, and source path. */
void wsap_notebook_view_destroy(wsap_notebook_view *v);

/* Initializes an empty Git history widget. */
void wsap_git_graph_view_init(wsap_git_graph_view *v, const wsap_theme *theme,
                              wui_tk_font_session *fonts, float font_size_px);
/* Copies the new history before replacing the old list and clearing selection. */
void wsap_git_graph_view_set_commits(wsap_git_graph_view *v,
                                     const wsap_git_commit_info *commits,
                                     size_t count);
/* Applies the history theme and schedules a repaint. */
void wsap_git_graph_view_set_theme(wsap_git_graph_view *v, const wsap_theme *theme);
/* Releases the widget, copied commits, and graph layout. */
void wsap_git_graph_view_destroy(wsap_git_graph_view *v);

#endif /* WSAP_UI_VIEWER_WIDGETS_H */
