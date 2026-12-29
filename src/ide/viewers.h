#ifndef WSAP_IDE_VIEWERS_H
#define WSAP_IDE_VIEWERS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Structural block classification produced by the Markdown parser. */
typedef enum wsap_md_block_kind {
    WSAP_MD_HEADING = 0,
    WSAP_MD_PARAGRAPH,
    WSAP_MD_CODE_BLOCK,
    WSAP_MD_QUOTE,
    WSAP_MD_LIST_ITEM,
    WSAP_MD_RULE,
    WSAP_MD_TABLE_ROW,
} wsap_md_block_kind;

/* Inline formatting bits. Nested Markdown formatting combines them. */
enum wsap_md_span_style {
    WSAP_MD_SPAN_BOLD = 1u << 0,
    WSAP_MD_SPAN_ITALIC = 1u << 1,
    WSAP_MD_SPAN_CODE = 1u << 2,
    WSAP_MD_SPAN_LINK = 1u << 3,
};

/* Inline formatting span referencing byte range [start, start + length) in the
 * enclosing block's text buffer. styles combines wsap_md_span_style bits. url is
 * NULL unless WSAP_MD_SPAN_LINK is set. */
typedef struct wsap_md_span {
    unsigned styles;
    size_t start;
    size_t length;
    char *url;
} wsap_md_span;

/* One parsed Markdown block with stripped plain text and inline spans. Spans are
 * sorted and do not overlap. A newline in text is a hard line break, except in a
 * table row, where it separates cells. level is the heading level (1 to 6) or the
 * 0-based nesting depth of a list item. ordinal numbers an ordered list item. */
typedef struct wsap_md_block {
    wsap_md_block_kind kind;
    uint8_t level;
    bool ordered;
    uint32_t ordinal;
    bool is_table_separator;
    char *lang;
    char *text;
    wsap_md_span *spans;
    size_t span_count;
} wsap_md_block;

/* Parsed Markdown document consisting of an ordered array of blocks. */
typedef struct wsap_md_doc {
    wsap_md_block *blocks;
    size_t block_count;
} wsap_md_doc;

/* One parsed row of a CSV or TSV document. */
typedef struct wsap_table_row {
    char **cells;
    size_t col_count;
} wsap_table_row;

/* Parsed RFC 4180 tabular document and rectangular cell selection state. */
typedef struct wsap_table_doc {
    char delimiter;
    wsap_table_row *rows;
    size_t row_count;
    size_t col_count;
    size_t focus_row;
    size_t focus_col;
    size_t anchor_row;
    size_t anchor_col;
    bool has_selection;
} wsap_table_doc;

/* Straight-alpha RGBA8 pixel buffer (4 bytes per pixel, tightly packed). */
struct wsap_image {
    uint32_t width;
    uint32_t height;
    uint8_t *rgba;
};

/* Dimensions and optional viewBox parsed from an SVG root element. */
typedef struct wsap_svg_info {
    double width;
    double height;
    double viewbox_x;
    double viewbox_y;
    double viewbox_w;
    double viewbox_h;
    bool has_width;
    bool has_height;
    bool has_viewbox;
} wsap_svg_info;

/* Zoom state for an image viewer viewport. */
typedef struct wsap_image_view {
    double zoom;
    double min_zoom;
    double max_zoom;
} wsap_image_view;

/* Parses len bytes of UTF-8 CommonMark, including pipe tables, into blocks and
 * inline spans. Raw HTML stays in the text as written. Release doc with
 * wsap_md_free. Returns false and leaves doc empty on allocation failure. */
bool wsap_md_parse(const char *src, size_t len, wsap_md_doc *doc);

/* Releases all memory owned by doc and zeros doc. Safe to call with NULL. */
void wsap_md_free(wsap_md_doc *doc);

/* Detects delimiter (',' vs '\t' vs ';') unless forced_delim is nonzero, and
 * parses RFC 4180 tabular data into doc. Release doc with wsap_table_free.
 * Returns true on success. */
bool wsap_table_parse(const char *src, size_t len, char forced_delim,
                      wsap_table_doc *doc);

/* Releases all memory owned by doc and zeros doc. Safe to call with NULL. */
void wsap_table_free(wsap_table_doc *doc);

/* Returns the borrowed cell string at (row, col), or NULL when out of bounds. */
const char *wsap_table_cell(const wsap_table_doc *doc, size_t row, size_t col);

/* Moves the focused cell by (drow, dcol), clamping to table bounds, and resets
 * the anchor to the new focused cell. */
void wsap_table_move_cell(wsap_table_doc *doc, int64_t drow, int64_t dcol);

/* Moves the focused cell by (drow, dcol) while preserving the anchor to extend
 * the rectangular selection. */
void wsap_table_extend_selection(wsap_table_doc *doc, int64_t drow,
                                 int64_t dcol);

/* Clears the multi-cell selection and collapses the anchor onto the focused
 * cell. */
void wsap_table_clear_selection(wsap_table_doc *doc);

/* Writes the normalized inclusive selection bounds to *r0, *c0, *r1, and *c1.
 * Returns false when the table is empty or doc is NULL. */
bool wsap_table_selection_bounds(const wsap_table_doc *doc, size_t *r0,
                                 size_t *c0, size_t *r1, size_t *c1);

/* Releases rgba memory owned by img and zeros img. Safe to call with NULL. */
void wsap_image_free(struct wsap_image *img);

/* Decodes image bytes into straight RGBA8 pixels in *out. Always supports PPM
 * (P3/P6) and uncompressed 24/32-bit BMP. Supports PNG, JPEG, WebP, and SVG
 * rasterization when the corresponding WSAP_HAS_* build feature is enabled.
 * Release *out with wsap_image_free. Returns true on success. */
bool wsap_image_decode(const uint8_t *data, size_t len,
                       struct wsap_image *out);

/* Reads path from disk and decodes it with wsap_image_decode. Returns true on
 * success. */
bool wsap_image_load_file(const char *path, struct wsap_image *out);

/* Parses width, height, and viewBox attributes from an SVG root tag without
 * requiring librsvg. Returns true when an <svg> opening tag is found. */
bool wsap_svg_parse_info(const char *svg, size_t len, wsap_svg_info *out);

/* Rasterizes SVG bytes into a straight RGBA8 buffer sized width x height. When
 * width or height is 0, derives dimensions from the SVG intrinsic size or
 * viewBox. Requires WSAP_HAS_RSVG; returns false otherwise. */
bool wsap_svg_rasterize(const uint8_t *svg, size_t len, uint32_t width,
                        uint32_t height, struct wsap_image *out);

/* Initializes view with zoom = 1.0, min_zoom = 0.05, and max_zoom = 32.0. */
void wsap_image_view_init(wsap_image_view *view);

/* Increases zoom by a multiplicative step of 1.25, clamped to max_zoom. */
void wsap_image_view_zoom_in(wsap_image_view *view);

/* Decreases zoom by a factor of 1.25, clamped to min_zoom. */
void wsap_image_view_zoom_out(wsap_image_view *view);

/* Resets zoom to 1.0. */
void wsap_image_view_reset_zoom(wsap_image_view *view);

/* Sets zoom to 1.0 (one image pixel per viewport pixel). */
void wsap_image_view_actual_size(wsap_image_view *view);

/* Computes the uniform zoom that fits img_w x img_h inside view_w x view_h,
 * clamped to [min_zoom, max_zoom]. Returns false when any dimension is zero. */
bool wsap_image_view_fit_to_view(wsap_image_view *view, uint32_t img_w,
                                 uint32_t img_h, uint32_t view_w,
                                 uint32_t view_h);

#endif /* WSAP_IDE_VIEWERS_H */
