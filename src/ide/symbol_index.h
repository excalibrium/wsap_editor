#ifndef WSAP_IDE_SYMBOL_INDEX_H
#define WSAP_IDE_SYMBOL_INDEX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Default cap on returned matching hits per query and on empty-query preview rows. */
#define WSAP_SYMBOL_INDEX_DEFAULT_MAX_HITS 500u
#define WSAP_SYMBOL_INDEX_PREVIEW_LIMIT    100u

/* One symbol match produced by the background project symbol scanner. */
typedef struct wsap_symbol_hit {
    char *name;
    char *path;
    char *rel_path;
    uint8_t kind;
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

/* Opaque asynchronous, lazy, cancelable project symbol searcher. */
typedef struct wsap_symbol_index wsap_symbol_index;

/* Allocates a symbol index and starts its idle background worker thread.
 * Release with wsap_symbol_index_destroy(). Returns NULL on failure. */
wsap_symbol_index *wsap_symbol_index_create(void);

/* Signals the worker thread to exit, joins it, and releases all memory.
 * Safe to call with NULL. */
void wsap_symbol_index_destroy(wsap_symbol_index *idx);

/* Replaces the project root directories scanned by future queries, clears the
 * cached file list, and cancels any active scan. Safe to call from the UI thread. */
void wsap_symbol_index_set_roots(wsap_symbol_index *idx,
                                 const char *const *roots,
                                 size_t root_count);

/* Drops the cached walked file list so the next query re-scans disk for newly
 * created or removed files. Non-blocking. */
void wsap_symbol_index_invalidate_files(wsap_symbol_index *idx);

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

/* Releases all allocations owned by snap and zeros snap. Safe to call with NULL. */
void wsap_symbol_snapshot_free(wsap_symbol_snapshot *snap);

#endif /* WSAP_IDE_SYMBOL_INDEX_H */
