#ifndef WSAP_IDE_DIFF_H
#define WSAP_IDE_DIFF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Unchanged lines Git keeps around each change. Hunk numbers depend on it. */
#define WSAP_DIFF_CONTEXT 3u

/* Marks a missing line, change, or hunk. */
#define WSAP_DIFF_NONE UINT32_MAX

/* What happened to a file between the two sides. */
enum wsap_diff_status {
    WSAP_DIFF_FILE_MODIFIED = 0,
    WSAP_DIFF_FILE_ADDED,
    WSAP_DIFF_FILE_DELETED,
    WSAP_DIFF_FILE_RENAMED,
    WSAP_DIFF_FILE_COPIED,
    WSAP_DIFF_FILE_CONFLICTED,
};

/* Why a file carries no text. */
enum wsap_diff_omission {
    WSAP_DIFF_SHOWN = 0,
    WSAP_DIFF_BINARY,
    WSAP_DIFF_TOO_LARGE,
};

/* Full UTF-8 text of one version of a file. */
struct wsap_diff_side {
    char *text;
    size_t length;
    uint32_t *starts; /* Byte offset of each line, then the text length. */
    uint32_t line_count;
};

/* A changed byte range within one line. */
struct wsap_diff_span {
    uint32_t line; /* Zero-based line of its side. */
    uint32_t start;
    uint32_t end;
};

/* Changed words of one block, sorted by line and start for each side. */
struct wsap_diff_words {
    struct wsap_diff_span *spans[2]; /* Old side, then new side. */
    size_t counts[2];
};

/* One run of replaced lines. A count of zero marks a pure insertion or
 * deletion, whose start is the line that follows it. */
struct wsap_diff_block {
    uint32_t start[2]; /* Zero-based. Old side, then new side. */
    uint32_t count[2];
    uint32_t hunk; /* Git's hunk number within the file. */
    struct wsap_diff_words *words; /* Filled on first use. */
};

struct wsap_syntax;

struct wsap_diff_file {
    char *paths[2]; /* Repository-relative. Equal unless renamed or copied. */
    enum wsap_diff_status status;
    enum wsap_diff_omission omission;
    bool untracked;
    uint32_t modes[2]; /* Git file modes. Zero when that side does not exist. */
    uint64_t content_hash[2]; /* Original bytes of an editable Git diff, before decoding. */
    struct wsap_diff_side sides[2]; /* Old side, then new side. */
    struct wsap_diff_block *blocks;
    size_t block_count;
    size_t block_cap;
    uint32_t hunk_count;
    size_t deletions;
    size_t additions;
};

/* Half-open ranges of zero-based source lines. A split selection pairs
 * corresponding lines of a replacement. A unified selection keeps them independent. */
struct wsap_diff_lines {
    uint32_t start[2], count[2];
    bool paired;
};

/* Returns true for changes to regular text files that can be staged by line. */
bool wsap_diff_file_can_stage_lines(const struct wsap_diff_file *file);

/* Commit metadata shown above its files. */
struct wsap_diff_commit {
    char hash[41];
    char *author; /* Name and email address. */
    char *date;
    char *message;
    char *parents; /* Abbreviated parent IDs of a merge. NULL otherwise. */
};

struct wsap_diff {
    struct wsap_diff_file *files;
    size_t file_count;
    size_t omitted_files; /* Changed files beyond the size limits. */
    size_t deletions;
    size_t additions;
    /* Hash of the patch behind Git's hunk numbers. Zero for a commit. */
    uint64_t patch_hash;
    struct wsap_diff_commit *commit; /* NULL for working tree changes. */
    bool base_missing; /* A shallow clone lacks the parent, so files is empty. */
};

/* Releases everything owned by diff and resets it to zero. Accepts NULL. */
void wsap_diff_clear(struct wsap_diff *diff);

/* Releases everything owned by file and resets it to zero. */
void wsap_diff_file_clear(struct wsap_diff_file *file);

/* Removes every block of file, so that its sides can be compared again. */
void wsap_diff_file_reset(struct wsap_diff_file *file);

/* Releases an array of blocks with their words. */
void wsap_diff_blocks_free(struct wsap_diff_block *blocks, size_t count);

/* Takes ownership of text, a malloc() allocation of length bytes, and indexes
 * its lines. Frees text and returns false on allocation failure. */
bool wsap_diff_side_set(struct wsap_diff_side *side, char *text, size_t length);

/* Returns the borrowed bytes of a zero-based line and stores their count
 * without the line terminator. Returns NULL past the last line. */
const char *wsap_diff_side_line(const struct wsap_diff_side *side, uint32_t line, size_t *length);

/* Returns true when the last line of side has no terminator. */
bool wsap_diff_side_unterminated(const struct wsap_diff_side *side);

/* Appends a block. Blocks must arrive in line order. Returns false on
 * allocation failure. */
bool wsap_diff_file_add_block(struct wsap_diff_file *file, uint32_t old_start, uint32_t old_count,
                              uint32_t new_start, uint32_t new_count);

/* Numbers the hunks as Git does with WSAP_DIFF_CONTEXT lines of context, and
 * counts the changed lines. Call after adding every block. */
void wsap_diff_file_finish(struct wsap_diff_file *file);

/* Finds the changes between the lines of both sides, including their line
 * endings, adds a block for each, and finishes the file. Sides that differ a
 * lot give one large block. Call on a file without blocks. Returns false on
 * allocation failure. */
bool wsap_diff_file_compare(struct wsap_diff_file *file);

/* Returns the changed words of a block, computing them on first use. The
 * result has no spans when one side is empty, or when the sides have too
 * little in common. Borrowed from the block. NULL on allocation failure. */
const struct wsap_diff_words *wsap_diff_block_words(struct wsap_diff_file *file, size_t block);

/* Returns the changed words of a block on one line of a side, and stores their
 * count. Borrowed from the block until its file changes. */
const struct wsap_diff_span *wsap_diff_line_words(struct wsap_diff_file *file, size_t block, int side,
                                                  uint32_t line, size_t *count);

/* Parses one side for syntax colors, choosing the language from its path and
 * first line. Returns NULL if the side is too large or on failure. Release it
 * with wsap_syntax_destroy. */
struct wsap_syntax *wsap_diff_file_parse(const struct wsap_diff_file *file, int side);

/* Returns the line of new text that names the function or section enclosing
 * a zero-based line, or WSAP_DIFF_NONE. Uses the default rule of Git. */
uint32_t wsap_diff_side_heading(const struct wsap_diff_side *side, uint32_t line);

#endif /* WSAP_IDE_DIFF_H */
