#ifndef WSAP_IDE_SYMBOL_INDEX_H
#define WSAP_IDE_SYMBOL_INDEX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Maximum file size for workspace indexing and on-disk previews. */
#define WSAP_SYM_MAX_SCAN_BYTES (4u * 1024u * 1024u)

/* Default cap on returned matching hits per query and on empty-query preview rows. */
#define WSAP_SYMBOL_INDEX_DEFAULT_MAX_HITS 500u
#define WSAP_SYMBOL_INDEX_PREVIEW_LIMIT    100u

/* One symbol match produced by the background project symbol scanner. */
typedef struct wsap_symbol_hit {
    char *name;
    char *path;
    char *rel_path;
    uint8_t kind;
    uint8_t lang; /* Language detected while indexing, including shebangs. */
    uint32_t line; /* 1-based line number */
    uint32_t col;  /* 1-based column number */
    int score;
} wsap_symbol_hit;

/* Immutable snapshot copied out by wsap_symbol_index_poll(). */
typedef struct wsap_symbol_snapshot {
    wsap_symbol_hit *hits;
    size_t count;
    size_t total_matched;
    bool scanning;
    bool partial;
    uint64_t query_gen;
    uint64_t seq;
} wsap_symbol_snapshot;

/* Diagnostic counters describing cache residency and the last completed query. */
typedef struct wsap_symbol_index_stats {
    size_t cached_files;
    size_t parsed_files;
    size_t cached_symbols;
    uint64_t total_file_parses;
    uint64_t last_query_parsed_files;
    uint64_t last_query_ns;
    bool last_query_narrowed;
} wsap_symbol_index_stats;

/* Opaque asynchronous, lazy, cancelable project symbol searcher. */
typedef struct wsap_symbol_index wsap_symbol_index;

/* Allocates a symbol index and starts its idle background worker thread.
 * Release with wsap_symbol_index_destroy(). Returns NULL on failure. */
wsap_symbol_index *wsap_symbol_index_create(void);

/* Signals the worker thread to exit, joins it, and releases all memory.
 * Safe to call with NULL. */
void wsap_symbol_index_destroy(wsap_symbol_index *idx);

/* Replaces the project root directories scanned by future queries and cancels
 * any active scan. When roots are unchanged in content and order, the warm
 * parsed symbol cache is preserved and marked for incremental stat refresh.
 * Safe to call from the UI thread. */
void wsap_symbol_index_set_roots(wsap_symbol_index *idx,
                                 const char *const *roots,
                                 size_t root_count);

/* Marks the cached file list for incremental refresh on the next query without
 * discarding parsed symbols for unchanged files. Non-blocking. */
void wsap_symbol_index_invalidate_files(wsap_symbol_index *idx);

/* Marks a single file path as dirty so the next query re-stats and re-parses
 * only that file without re-walking the workspace when the path is already
 * cached. Changes to .gitignore, new or deleted paths, and large bursts
 * trigger an incremental workspace refresh. Non-blocking. */
void wsap_symbol_index_invalidate_path(wsap_symbol_index *idx,
                                       const char *path);

/* Submits a new query asynchronously, canceling any in-flight scan immediately.
 * An empty query collects at most WSAP_SYMBOL_INDEX_PREVIEW_LIMIT symbols and
 * stops without parsing the whole repository. exclude_path (optional) skips a
 * file already supplied from an in-memory buffer. Returns the new query generation. */
uint64_t wsap_symbol_index_query(wsap_symbol_index *idx,
                                 const char *query,
                                 const char *exclude_path);

/* Cancels any in-flight scan without blocking. */
void wsap_symbol_index_cancel(wsap_symbol_index *idx);

/* Copies the latest snapshot into *out when the worker has published state newer
 * than *last_seq (or when a query generation changed). Updates *last_seq and
 * returns true on update; returns false when nothing changed. */
bool wsap_symbol_index_poll(wsap_symbol_index *idx,
                            uint64_t *last_seq,
                            wsap_symbol_snapshot *out);

/* Copies diagnostic counters for the cache and most recently completed query
 * into *out. Safe to call from any thread. */
void wsap_symbol_index_get_stats(wsap_symbol_index *idx,
                                 wsap_symbol_index_stats *out);

/* Releases all allocations owned by snap and zeros snap. Safe to call with NULL. */
void wsap_symbol_snapshot_free(wsap_symbol_snapshot *snap);

#endif /* WSAP_IDE_SYMBOL_INDEX_H */
