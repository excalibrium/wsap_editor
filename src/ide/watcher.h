#ifndef WSAP_IDE_WATCHER_H
#define WSAP_IDE_WATCHER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Bit flags describing filesystem changes reported by wsap_watcher_poll(). */
enum wsap_watch_kind {
    WSAP_WATCH_MODIFIED = 1,
    WSAP_WATCH_CREATED  = 2,
    WSAP_WATCH_DELETED  = 4,
    WSAP_WATCH_MOVED    = 8,
    WSAP_WATCH_RESCAN   = 16, /* Lost events. Recheck roots and open buffers. */
};

/* Coalesced filesystem change event for a single normalized path. */
struct wsap_watch_event {
    char path[1024];
    uint32_t kind;
};

/* Opaque recursive directory watcher using inotify, FSEvents or ReadDirectoryChangesW. */
struct wsap_watcher;

/* Creates an empty filesystem watcher. Returns NULL if initialization or allocation fails. */
struct wsap_watcher *wsap_watcher_create(void);

/* Releases w, removes all active watches, and closes its descriptor. Accepts NULL. */
void wsap_watcher_destroy(struct wsap_watcher *w);

/* Returns the non-blocking descriptor suitable for poll()/epoll(), or -1 if unavailable. */
int wsap_watcher_fd(const struct wsap_watcher *w);

/* Recursively watches root_path, normalizing via realpath and skipping generated directories
 * (.git/objects, node_modules, build, .scratch, __pycache__, .venv). Returns false if w is
 * NULL, root_path is not an existing directory, or registration fails before any watch exists.
 * Hits to OS watch limits stop further recursion cleanly while keeping installed watches active. */
bool wsap_watcher_add_root(struct wsap_watcher *w, const char *root_path);

#ifdef _WIN32
/* Returns true if path has an active watch with no unprocessed changes.
 * Windows directory timestamps alone can miss rapid create/delete pairs. */
bool wsap_watcher_root_clean(const struct wsap_watcher *w, const char *path);
#endif

/* Removes root_path from w and releases watches no longer covered by any remaining root. */
void wsap_watcher_remove_root(struct wsap_watcher *w, const char *root_path);

/* Removes all watched roots, releases all active watches, and clears queued events. */
void wsap_watcher_clear(struct wsap_watcher *w);

/* Reads pending filesystem events without blocking, updates watches for created or removed
 * subdirectories, coalesces duplicate paths within the batch, and copies up to max_events
 * entries into out. Excess coalesced events stay queued for subsequent calls. Returns the
 * number of events written to out. */
size_t wsap_watcher_poll(struct wsap_watcher *w, struct wsap_watch_event *out,
                         size_t max_events);

#endif /* WSAP_IDE_WATCHER_H */
