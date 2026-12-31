#ifndef WSAP_IDE_SEARCH_H
#define WSAP_IDE_SEARCH_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct editor_document;
struct editor_text;

/* Project searches skip files larger than this many bytes. */
#define WSAP_SEARCH_MAX_FILE_BYTES (8u * 1024u * 1024u)

/* Maximum byte length of a project search preview, excluding the terminator. */
#define WSAP_SEARCH_PREVIEW_MAX 240u

/* Capacity of the search query history ring buffer. */
#define WSAP_SEARCH_HISTORY_CAP 32u

/* Search options shared by buffer search, replace, and project search. */
typedef struct wsap_search_options {
    bool case_sensitive;
    bool whole_word;
    bool regex;
    bool selection_only;
    bool include_ignored;
    bool preserve_case; /* Applies to literal replacements only. */
} wsap_search_options;

/* Byte range [start, end) of one buffer search match. */
typedef struct wsap_search_match {
    uint64_t start;
    uint64_t end;
} wsap_search_match;

/* Fixed-size ring buffer storing recent search queries for navigation. */
typedef struct wsap_search_history {
    char *entries[WSAP_SEARCH_HISTORY_CAP];
    size_t count;
    size_t head;
    size_t cursor;
} wsap_search_history;

/* One line-level match returned by wsap_search_project. */
typedef struct wsap_project_search_hit {
    char *path;
    uint32_t line;
    uint32_t col;
    uint64_t offset;
    uint32_t len;
    /* Byte offset of the match within the clipped preview. */
    uint32_t preview_offset;
    char *preview;
    /* Replace All compares the current text with the version that produced this hit. */
    uint64_t content_hash;
} wsap_project_search_hit;

/* Searches [begin, end) and returns sorted, nonoverlapping matches in
 * document coordinates. Free the resulting array with free(). Returns
 * false for invalid ranges or patterns and on allocation failure. */
bool wsap_search_text(const struct editor_text *text, size_t begin, size_t end,
                      const char *query, const wsap_search_options *opts,
                      wsap_search_match **matches, size_t *count);

/* Searches text for query using PCRE2 when compiled with WSAP_HAS_PCRE2, or
 * literal matching otherwise. Allocates *out_matches (release with free()) and
 * sets *out_count. Empty query succeeds with NULL and 0. Returns false on
 * invalid regex syntax or allocation failure, writing details to err_buf. */
bool wsap_search_buffer(const char *text,
                        size_t text_len,
                        const char *query,
                        const wsap_search_options *opts,
                        wsap_search_match **out_matches,
                        size_t *out_count,
                        char *err_buf,
                        size_t err_buf_size);

/* Applies the lowercase, uppercase, or initial-capital pattern of a literal
 * match to a writable replacement of fixed length. Leaves mixed-case and
 * uncased matches alone. If either span contains non-ASCII bytes, the
 * replacement remains unchanged. Neither span requires a terminator. */
void wsap_search_preserve_case(const char *match, size_t length, char *replacement, size_t size);

/* Replaces the first match of query at or after from_offset with replacement.
 * Supports PCRE2 backreferences ($1) when opts->regex is true and
 * WSAP_HAS_PCRE2 is enabled. Returns a newly allocated string (caller must
 * free()), setting *out_len and *out_replaced, or NULL on error. */
char *wsap_search_replace_one(const char *text,
                              size_t text_len,
                              const char *query,
                              const char *replacement,
                              const wsap_search_options *opts,
                              size_t from_offset,
                              size_t *out_len,
                              bool *out_replaced,
                              char *err_buf,
                              size_t err_buf_size);

/* Replaces all non-overlapping matches of query with replacement. Supports
 * PCRE2 backreferences ($1) when opts->regex is true and WSAP_HAS_PCRE2 is
 * enabled. Returns a newly allocated string (caller must free()), setting
 * *out_len and *out_count, or NULL on error. */
char *wsap_search_replace_all(const char *text,
                              size_t text_len,
                              const char *query,
                              const char *replacement,
                              const wsap_search_options *opts,
                              size_t *out_len,
                              size_t *out_count,
                              char *err_buf,
                              size_t err_buf_size);

/* Initializes an empty search history ring. */
void wsap_search_history_init(wsap_search_history *h);

/* Releases all stored history strings and resets h. Accepts NULL. */
void wsap_search_history_clear(wsap_search_history *h);

/* Pushes query to h, ignoring empty strings and consecutive duplicates, and
 * resets navigation to the newest position. */
void wsap_search_history_push(wsap_search_history *h, const char *query);

/* Moves backward toward older queries and returns the borrowed entry, or NULL
 * when h is empty. */
const char *wsap_search_history_prev(wsap_search_history *h);

/* Moves forward toward newer queries and returns the borrowed entry, or NULL
 * once navigation passes the newest entry. */
const char *wsap_search_history_next(wsap_search_history *h);

/* Recursively searches root_dir while skipping .git, files larger than 8 MiB,
 * binary files containing NUL in the first 4 KiB, and basic .gitignore matches
 * unless opts->include_ignored is true. Stops early when cancel becomes true.
 * Passing max_hits == 0 caps results at 10000. Release hits with
 * wsap_search_project_hits_free. Returns false on error. */
bool wsap_search_project(const char *root_dir,
                         const char *query,
                         const wsap_search_options *opts,
                         size_t max_hits,
                         const volatile bool *cancel,
                         wsap_project_search_hit **out_hits,
                         size_t *out_count,
                         char *err_buf,
                         size_t err_buf_size);

/* Releases an array of hits allocated by wsap_search_project. Accepts NULL. */
void wsap_search_project_hits_free(wsap_project_search_hit *hits, size_t count);

/* Opaque handle for an asynchronous cancellable multi-root project search. */
typedef struct wsap_search_job wsap_search_job;

/* Result transferred from a finished asynchronous multi-root search. Release
 * hits with wsap_search_project_hits_free(). */
typedef struct wsap_search_job_result {
    bool ok;
    bool cancelled;
    bool truncated;
    uint64_t generation;
    wsap_project_search_hit *hits;
    size_t count;
    char error[160];
} wsap_search_job_result;

/* Starts a background worker scanning root_dirs[0..root_count-1] for query
 * under opts (copies all inputs). Passing max_hits == 0 caps results at 10000.
 * Returns NULL on invalid arguments or allocation failure. Runs synchronously
 * if thread creation fails. */
wsap_search_job *wsap_search_job_start(const char *const *root_dirs,
                                       size_t root_count,
                                       const char *query,
                                       const wsap_search_options *opts,
                                       size_t max_hits,
                                       uint64_t generation);

/* Snapshots unsaved and decoded documents before starting the search. The
 * caller retains all inputs. An optional subdirectory names a literal path
 * under a single root. Ignore rules in its ancestors still apply. */
wsap_search_job *wsap_search_job_start_with_documents(
    const char *const *root_dirs, size_t root_count, const char *query,
    const wsap_search_options *opts, size_t max_hits, uint64_t generation,
    const struct editor_document *const *documents, size_t document_count, const char *subdirectory);

/* Requests early cancellation of job without waiting for the worker. Safe to
 * call with NULL. */
void wsap_search_job_cancel(wsap_search_job *job);

/* Returns true once the worker thread has finished. Returns false for NULL or
 * while still scanning. */
bool wsap_search_job_is_done(const wsap_search_job *job);

/* Returns the generation ID supplied to wsap_search_job_start(), or 0 for NULL. */
uint64_t wsap_search_job_generation(const wsap_search_job *job);

/* Joins job, moves ownership of hits into *out_result, and frees job. Returns
 * false when job or out_result is NULL. */
bool wsap_search_job_finish(wsap_search_job *job,
                            wsap_search_job_result *out_result);

/* Cancels, joins, releases any unconsumed hits, and frees job. Safe with NULL. */
void wsap_search_job_destroy(wsap_search_job *job);

/* Computes a fuzzy match score for query against candidate, rewarding prefix
 * hits, word boundaries, camelCase transitions, and consecutive runs. Writes up
 * to max_pos matched byte offsets into positions and sets *out_pos_count when
 * non-NULL. Returns a negative value when candidate does not match query. */
int wsap_fuzzy_score(const char *query,
                     const char *candidate,
                     uint32_t *positions,
                     size_t max_pos,
                     size_t *out_pos_count);

/* Scores path for a file finder query. Spaces separate the words of the query.
 * Every word must match the path, in any order, and matches in the file name,
 * which starts at byte offset name, rank above matches in a folder. An unbroken
 * match ranks above scattered letters. Writes up to max_pos matched byte offsets
 * into path in ascending order without duplicates and sets *out_pos_count when
 * non-NULL. Returns a negative value when a word does not match, and 0 for a
 * query without words. */
int wsap_file_match_score(const char *query, const char *path, size_t name,
                          uint32_t *positions, size_t max_pos, size_t *out_pos_count);

/* Splits "path:line" or "path:line:column" at the end of a file finder query.
 * Returns the length of the path. Sets *line and *col to the 1-based position,
 * or to 0 where the query has none. A final colon belongs to neither part. */
size_t wsap_split_location(const char *query, uint32_t *line, uint32_t *col);

#endif /* WSAP_IDE_SEARCH_H */
