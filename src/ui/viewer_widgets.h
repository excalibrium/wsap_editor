#ifndef WSAP_UI_VIEWER_WIDGETS_H
#define WSAP_UI_VIEWER_WIDGETS_H

#include <stdbool.h>
#include <stdint.h>

#include <wui_tk/view.h>

#include "ide/git.h"
#include "ide/tasks.h"
#include "ide/viewers.h"
#include "ui/theme.h"
#include "ui/scrollbar.h"

/* Preview font sizes, text layout, and scroll distances use logical pixels.
 * The attached surface supplies the font session for measurement and painting. */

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
    wsap_svg_info svg_info;
    wsap_image_view view_state;
    char *source_path;
    bool is_svg;
    const wsap_theme *theme;
    wui_tk_font_session *fonts;
    float pan_x;
    float pan_y;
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

void wsap_md_view_init(wsap_md_view *v, const char *path, const char *src, size_t len,
                       const wsap_theme *theme, wui_tk_font_session *fonts, float font_size_px);
void wsap_md_view_set_source(wsap_md_view *v, const char *src, size_t len);
/* Scrolls by delta_px logical pixels. Positive values scroll down. */
void wsap_md_view_scroll(wsap_md_view *v, int delta_px);
void wsap_md_view_scroll_edge(wsap_md_view *v, bool to_bottom);
void wsap_md_view_set_theme(wsap_md_view *v, const wsap_theme *theme);
void wsap_md_view_destroy(wsap_md_view *v);

bool wsap_img_view_init(wsap_img_view *v, const char *path, bool is_svg,
                        const wsap_theme *theme, wui_tk_font_session *fonts);
/* Returns the image area in widget-local device pixels, excluding the status bar. */
wui_tk_rect2i wsap_img_view_canvas_px(const wsap_img_view *v);
void wsap_img_view_set_theme(wsap_img_view *v, const wsap_theme *theme);
void wsap_img_view_destroy(wsap_img_view *v);

void wsap_table_view_init(wsap_table_view *v, const char *path, const char *src, size_t len,
                          const wsap_theme *theme, wui_tk_font_session *fonts, float font_size_px);
void wsap_table_view_set_theme(wsap_table_view *v, const wsap_theme *theme);
void wsap_table_view_destroy(wsap_table_view *v);

void wsap_notebook_view_init(wsap_notebook_view *v, const char *path,
                             const wsap_theme *theme, wui_tk_font_session *fonts, float font_size_px);
void wsap_notebook_view_set_theme(wsap_notebook_view *v, const wsap_theme *theme);
void wsap_notebook_view_destroy(wsap_notebook_view *v);

void wsap_git_graph_view_init(wsap_git_graph_view *v, const wsap_theme *theme,
                              wui_tk_font_session *fonts, float font_size_px);
void wsap_git_graph_view_set_commits(wsap_git_graph_view *v,
                                     const wsap_git_commit_info *commits,
                                     size_t count);
void wsap_git_graph_view_set_theme(wsap_git_graph_view *v, const wsap_theme *theme);
void wsap_git_graph_view_destroy(wsap_git_graph_view *v);

#endif /* WSAP_UI_VIEWER_WIDGETS_H */
