#include "ui/inline_changes.h"

#include <stdlib.h>
#include <string.h>

#include "editor/syntax.h"
#include "editor/text.h"
#include "ide/git.h"

/* Editors cache by generation, also across two of these objects. */
static uint64_t next_generation(void)
{
    static uint64_t generation;
    return ++generation;
}

static void free_items(struct wsap_inline_change *items, size_t count)
{
    for (size_t i = 0; items && i < count; ++i) free(items[i].row_starts);
    free(items);
}

static bool has_crlf(const struct wsap_diff_side *side)
{
    if (!side || !side->text || !side->length) return false;
    for (const char *at = side->text, *end = at + side->length;
         at < end && (at = memchr(at, '\n', (size_t)(end - at))); ++at)
        if (at > side->text && at[-1] == '\r') return true;
    return false;
}

static void drop_carriage_returns(char *text, size_t *length)
{
    size_t kept = 0;
    for (size_t i = 0; i < *length; ++i)
        if (text[i] != '\r' || i + 1 == *length || text[i + 1] != '\n') text[kept++] = text[i];
    text[kept] = '\0';
    *length = kept;
}

struct wsap_inline_changes *wsap_inline_changes_create(struct wsap_diff_file *file)
{
    struct wsap_inline_changes *changes = calloc(1, sizeof(*changes));
    if (changes) wsap_inline_changes_set_base(changes, file);
    return changes;
}

void wsap_inline_changes_destroy(struct wsap_inline_changes *changes)
{
    if (!changes) return;
    free_items(changes->items, changes->file.block_count);
    wsap_diff_file_clear(&changes->file);
    wsap_syntax_destroy(changes->syntax);
    free(changes);
}

void wsap_inline_changes_set_base(struct wsap_inline_changes *changes, struct wsap_diff_file *file)
{
    changes->ignore_cr = !has_crlf(&file->sides[1]);
    changes->revision = UINT64_MAX;
    wsap_syntax_destroy(changes->syntax);
    changes->syntax = NULL;
    changes->parsed = false;
    /* The blocks on screen describe the editor text, so keep them until the
     * update maps the open ones to the new comparison. */
    for (int side = 0; side < 2; ++side) {
        char *path = changes->file.paths[side];
        changes->file.paths[side] = file->paths[side];
        file->paths[side] = path;
    }
    struct wsap_diff_side old = changes->file.sides[0];
    changes->file.sides[0] = file->sides[0];
    file->sides[0] = old;
    wsap_diff_file_clear(file);
}

/* Returns true if both ranges share a line. An empty range marks the place
 * between two lines and shares it with a change on either side. */
static bool touches(const struct wsap_diff_block *a, const struct wsap_diff_block *b, int side)
{
    return (uint64_t)a->start[side] <= (uint64_t)b->start[side] + b->count[side] &&
           (uint64_t)b->start[side] <= (uint64_t)a->start[side] + a->count[side];
}

bool wsap_inline_changes_update(struct wsap_inline_changes *changes, const struct editor_text *text,
                                uint64_t revision)
{
    if (changes->revision == revision) return true;
    /* The side that did not change tells which change is still the same one. */
    int fixed = changes->revision == UINT64_MAX ? 1 : 0;
    struct wsap_diff_block *before = changes->file.blocks;
    struct wsap_inline_change *items = changes->items;
    size_t count = changes->file.block_count, length = 0;
    changes->file.blocks = NULL;
    changes->file.block_count = changes->file.block_cap = 0;
    changes->items = NULL;
    changes->open_count = 0;
    changes->revision = revision;
    changes->generation = next_generation();

    char *copy = editor_text_dup(text, &length);
    if (copy && changes->ignore_cr) drop_carriage_returns(copy, &length);
    bool ok = copy && wsap_diff_side_set(&changes->file.sides[1], copy, length) &&
              wsap_git_compare_text(&changes->file) == WSAP_GIT_OK;
    if (ok && changes->file.block_count) {
        changes->items = calloc(changes->file.block_count, sizeof(*changes->items));
        ok = changes->items;
    }
    for (size_t i = 0, first = 0; ok && i < changes->file.block_count; ++i) {
        const struct wsap_diff_block *block = &changes->file.blocks[i];
        while (first < count &&
               (uint64_t)before[first].start[fixed] + before[first].count[fixed] < block->start[fixed])
            ++first;
        for (size_t j = first; j < count && touches(block, &before[j], fixed); ++j)
            if (items && items[j].open) changes->items[i].open = true;
        changes->open_count += changes->items[i].open;
    }
    if (!ok) {
        wsap_diff_file_reset(&changes->file);
        changes->revision = UINT64_MAX;
    }
    free_items(items, count);
    wsap_diff_blocks_free(before, count);
    return ok;
}

uint32_t wsap_inline_changes_find(const struct wsap_inline_changes *changes, uint32_t line)
{
    size_t low = 0, high = changes->file.block_count;
    while (low < high) {
        size_t middle = low + (high - low) / 2;
        if (changes->file.blocks[middle].start[1] <= line) low = middle + 1;
        else high = middle;
    }
    if (!low) return WSAP_DIFF_NONE;
    const struct wsap_diff_block *block = &changes->file.blocks[low - 1];
    uint32_t count = block->count[1] ? block->count[1] : 1;
    return line - block->start[1] < count ? (uint32_t)(low - 1) : WSAP_DIFF_NONE;
}

void wsap_inline_changes_set_open(struct wsap_inline_changes *changes, uint32_t block, bool open)
{
    if (block >= changes->file.block_count || changes->items[block].open == open) return;
    changes->items[block].open = open;
    changes->open_count = open ? changes->open_count + 1 : changes->open_count - 1;
    changes->generation = next_generation();
}

uint32_t wsap_inline_changes_rows_above(const struct wsap_inline_changes *changes, uint32_t line)
{
    uint32_t block = changes ? wsap_inline_changes_find(changes, line) : WSAP_DIFF_NONE;
    return block != WSAP_DIFF_NONE && changes->file.blocks[block].start[1] == line
        ? changes->items[block].rows : 0;
}

struct wsap_syntax *wsap_inline_changes_syntax(struct wsap_inline_changes *changes)
{
    if (!changes->parsed) changes->syntax = wsap_diff_file_parse(&changes->file, 0);
    changes->parsed = true;
    return changes->syntax;
}
