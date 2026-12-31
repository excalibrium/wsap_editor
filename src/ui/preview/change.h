#ifndef WSAP_UI_CHANGE_PREVIEW_H
#define WSAP_UI_CHANGE_PREVIEW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "editor/syntax.h"

/* What a row of a change view shows. Rows from WSAP_ROW_FILLER on are not part
 * of any file. */
enum wsap_row_kind {
    WSAP_ROW_CONTEXT = 0,
    WSAP_ROW_ADDED,
    WSAP_ROW_REMOVED,
    WSAP_ROW_FILLER, /* Keeps two views aligned. */
    WSAP_ROW_GAP,    /* Stands for hidden lines. */
    WSAP_ROW_HEADER,
    WSAP_ROW_NOTE,
};

/* Changed bytes within a row. */
struct wsap_row_span {
    uint32_t start;
    uint32_t end;
};

/* One line of a preview. Tabs are expanded, and the indentation that all lines
 * between two gaps share is removed. */
struct wsap_preview_row {
    enum wsap_row_kind kind;
    char *text;
    uint32_t length;
    struct wsap_tok *tokens; /* Sorted by start. */
    size_t token_count;
    struct wsap_row_span *spans; /* Changed words, sorted by start. */
    size_t span_count;
};

/* What an edit would change, as rows to show in a popup. */
struct wsap_change_preview {
    struct wsap_preview_row *rows;
    size_t count;
    size_t cap;
};

/* Releases all rows and resets preview to zero. Accepts NULL. */
void wsap_change_preview_clear(struct wsap_change_preview *preview);

/* Appends one row with a copy of text. Returns false on allocation failure. */
bool wsap_change_preview_add_row(struct wsap_change_preview *preview, enum wsap_row_kind kind,
                                 const char *text);

/* Appends the differences between two versions of a file with a little context.
 * Takes ownership of before and after, which come from malloc(), even on
 * failure. A non-NULL name adds a header. Shows long changes in part. Returns
 * false on allocation failure. */
bool wsap_change_preview_add_file(struct wsap_change_preview *preview, const char *name,
                                  char *before, size_t before_length,
                                  char *after, size_t after_length,
                                  enum wsap_lang lang, uint32_t tab_size);

#endif /* WSAP_UI_CHANGE_PREVIEW_H */
