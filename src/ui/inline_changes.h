#ifndef WSAP_UI_INLINE_CHANGES_H
#define WSAP_UI_INLINE_CHANGES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ide/diff.h"

struct editor_text;
struct wsap_syntax;

/* A change whose removed lines can take up screen rows above a document line.
 * The editor sets the rows when it lays out its lines. */
struct wsap_inline_change {
    bool open;
    uint32_t rows;        /* Zero until an open change is laid out. */
    uint32_t *row_starts; /* First row of each removed line, or NULL for one row each. */
};

/* The changes between the Git version of a file and the text of an editor.
 * Entry i of items describes block i of file. */
struct wsap_inline_changes {
    struct wsap_diff_file file; /* Git version, then a copy of the editor text. */
    struct wsap_inline_change *items;
    size_t open_count;
    uint64_t revision;   /* Document revision that file.sides[1] holds. */
    uint64_t generation; /* Unique to these blocks and to what is open. */
    bool ignore_cr;      /* Git converts the line endings of this file. */
    bool parsed;
    struct wsap_syntax *syntax; /* Of the Git version. NULL if not parsed. */
};

/* Takes the contents of file, which must describe the working tree version of
 * a file with its text. Leaves file empty. Returns NULL on allocation failure. */
struct wsap_inline_changes *wsap_inline_changes_create(struct wsap_diff_file *file);
void wsap_inline_changes_destroy(struct wsap_inline_changes *changes);

/* Replaces the Git version with the contents of file and leaves file empty.
 * Call wsap_inline_changes_update before any other use. */
void wsap_inline_changes_set_base(struct wsap_inline_changes *changes, struct wsap_diff_file *file);

/* Compares the Git version with text. A change stays open if it still covers
 * lines of an open change. Returns false and closes every change on failure. */
bool wsap_inline_changes_update(struct wsap_inline_changes *changes, const struct editor_text *text,
                                uint64_t revision);

/* Returns the block that covers a document line or whose removed lines appear
 * above it, or WSAP_DIFF_NONE. */
uint32_t wsap_inline_changes_find(const struct wsap_inline_changes *changes, uint32_t line);

void wsap_inline_changes_set_open(struct wsap_inline_changes *changes, uint32_t block, bool open);

/* Returns the laid out rows of removed lines above a line. Accepts NULL. */
uint32_t wsap_inline_changes_rows_above(const struct wsap_inline_changes *changes, uint32_t line);

/* Returns the syntax of the Git version, parsing it on first use. NULL if the
 * language is unknown or the file is too large. */
const struct wsap_syntax *wsap_inline_changes_syntax(struct wsap_inline_changes *changes);

#endif /* WSAP_UI_INLINE_CHANGES_H */
