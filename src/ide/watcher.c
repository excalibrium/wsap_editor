#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#endif

#include "ide/watcher.h"

#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)

#ifdef __APPLE__
#include <CoreServices/CoreServices.h>
#include <dispatch/dispatch.h>
#include <fcntl.h>
#elif defined(_WIN32)
#include <windows.h>
#include "platform/path.h"
#include "platform/win32/utf.h"
#else
#include <dirent.h>
#include <sys/inotify.h>
#endif
#include <errno.h>
#include <limits.h>
#include <stdalign.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define WATCH_PENDING_LIMIT 4096u

#ifdef __APPLE__
struct mac_root {
    struct wsap_watcher *owner;
    FSEventStreamRef stream;
    char *path;
    struct mac_root *next;
};
#elif defined(_WIN32)
struct win_root {
    struct win_root *next;
    char *path;
    HANDLE dir;
    PTP_WAIT wait;
    OVERLAPPED io;
    bool active;
    alignas(FILE_NOTIFY_INFORMATION) DWORD buffer[4096];
};
#else
#define WATCH_EVENT_MASK \
    (IN_MODIFY | IN_CLOSE_WRITE | IN_ATTRIB | IN_CREATE | IN_DELETE | \
     IN_MOVED_FROM | IN_MOVED_TO | IN_DELETE_SELF | IN_MOVE_SELF)

#define WATCH_READ_BUF_SIZE 65536u
#define WATCH_EMPTY_SLOT    (-1)
#define WATCH_TOMB_SLOT     (-2)

struct watch_entry {
    int wd;
    char *path;
};

#endif

struct wsap_watcher {
    int fd;
#ifdef __APPLE__
    int wake_fd;
    dispatch_queue_t queue;
    struct mac_root *roots;
#elif defined(_WIN32)
    struct win_root *roots;
#else
    bool watch_limit_hit;

    char **roots;
    size_t root_count;
    size_t root_cap;

    struct watch_entry *watches;
    size_t watch_count;
    size_t watch_cap;

    /* Open-addressed map from watch descriptor (wd) to index in watches[]. */
    int *wd_keys;
    int *wd_vals;
    size_t wd_map_cap;
    size_t wd_map_used;

#endif
    struct wsap_watch_event *pending;
    size_t pending_count;
    size_t pending_cap;
    bool rescan;
};

#ifdef __linux__
static uint32_t hash_int(int v)
{
    uint32_t x = (uint32_t)v;
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

#endif

static void strip_trailing_slashes(char *path)
{
    size_t len = strlen(path);
    size_t min_len = 1;
#ifdef _WIN32
    if (wsap_drive_path(path)) min_len = 3;
#endif
    while (len > min_len && path[len - 1u] == '/') {
        path[--len] = '\0';
    }
}

static char *normalize_dir_path(const char *path)
{
    if (!path || !path[0]) {
        return NULL;
    }
    char resolved[PATH_MAX];
    const char *src = path;
    if (realpath(path, resolved) != NULL) {
        src = resolved;
    }
    char *copy = strdup(src);
    if (!copy) {
        return NULL;
    }
    strip_trailing_slashes(copy);
    return copy;
}

static bool path_is_same_or_under(const char *path, const char *prefix)
{
    size_t plen = strlen(prefix);
    if (plen && prefix[plen - 1] == '/') return !strncmp(path, prefix, plen);
    if (strncmp(path, prefix, plen) != 0) {
        return false;
    }
    return path[plen] == '\0' || path[plen] == '/';
}

static const char *path_basename(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

#ifdef __linux__
static bool is_skipped_dir_name(const char *parent_path, const char *name)
{
    if (!name || !name[0] || strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        return true;
    }
    if (strcmp(name, "node_modules") == 0 ||
        strcmp(name, "build") == 0 ||
        strcmp(name, ".scratch") == 0 ||
        strcmp(name, "__pycache__") == 0 ||
        strcmp(name, ".venv") == 0) {
        return true;
    }
    if (strcmp(name, "objects") == 0 && parent_path &&
        strcmp(path_basename(parent_path), ".git") == 0) {
        return true;
    }
    return false;
}

#endif

static bool path_has_skipped_segment(const char *rel_path, const char *parent_tail)
{
    if (!rel_path || !rel_path[0]) {
        return false;
    }
    const char *prev_start = parent_tail;
    size_t prev_len = parent_tail ? strlen(parent_tail) : 0u;
    const char *p = rel_path;
    while (*p) {
        while (*p == '/') {
            p++;
        }
        if (!*p) {
            break;
        }
        const char *seg_start = p;
        while (*p && *p != '/') {
            p++;
        }
        size_t seg_len = (size_t)(p - seg_start);
        if ((seg_len == 12u && memcmp(seg_start, "node_modules", 12u) == 0) ||
            (seg_len == 5u && memcmp(seg_start, "build", 5u) == 0) ||
            (seg_len == 8u && memcmp(seg_start, ".scratch", 8u) == 0) ||
            (seg_len == 11u && memcmp(seg_start, "__pycache__", 11u) == 0) ||
            (seg_len == 5u && memcmp(seg_start, ".venv", 5u) == 0)) {
            return true;
        }
        if (seg_len == 7u && memcmp(seg_start, "objects", 7u) == 0 &&
            prev_len == 4u && prev_start && memcmp(prev_start, ".git", 4u) == 0) {
            return true;
        }
        prev_start = seg_start;
        prev_len = seg_len;
    }
    return false;
}

#ifdef __linux__
static bool skipped_under_any_root(const struct wsap_watcher *w, const char *path)
{
    for (size_t i = 0u; i < w->root_count; i++) {
        const char *root = w->roots[i];
        if (!path_is_same_or_under(path, root)) {
            continue;
        }
        size_t rlen = strlen(root);
        const char *rel = (rlen == 1u && root[0] == '/') ? path + 1 : path + rlen;
        if (!path_has_skipped_segment(rel, path_basename(root))) {
            return false;
        }
    }
    return w->root_count > 0u;
}

static bool path_join_buf(const char *dir, const char *name, char *out, size_t out_size)
{
    size_t dlen = strlen(dir);
    size_t nlen = strlen(name);
    bool need_slash = !(dlen == 1u && dir[0] == '/');
    size_t sep = need_slash ? 1u : 0u;
    if (nlen >= out_size || sep >= out_size - nlen || dlen >= out_size - nlen - sep) {
        return false;
    }
    memcpy(out, dir, dlen);
    size_t off = dlen;
    if (need_slash) {
        out[off++] = '/';
    }
    memcpy(out + off, name, nlen);
    out[off + nlen] = '\0';
    return true;
}

static bool wd_map_grow(struct wsap_watcher *w, size_t new_cap)
{
    if (new_cap == 0u || new_cap > SIZE_MAX / sizeof(int)) {
        return false;
    }
    int *keys = malloc(new_cap * sizeof(*keys));
    int *vals = malloc(new_cap * sizeof(*vals));
    if (!keys || !vals) {
        free(keys);
        free(vals);
        return false;
    }
    for (size_t i = 0u; i < new_cap; i++) {
        keys[i] = WATCH_EMPTY_SLOT;
        vals[i] = -1;
    }
    size_t mask = new_cap - 1u;
    for (size_t i = 0u; i < w->wd_map_cap; i++) {
        if (w->wd_keys[i] >= 0) {
            size_t slot = hash_int(w->wd_keys[i]) & mask;
            while (keys[slot] != WATCH_EMPTY_SLOT) {
                slot = (slot + 1u) & mask;
            }
            keys[slot] = w->wd_keys[i];
            vals[slot] = w->wd_vals[i];
        }
    }
    free(w->wd_keys);
    free(w->wd_vals);
    w->wd_keys = keys;
    w->wd_vals = vals;
    w->wd_map_cap = new_cap;
    w->wd_map_used = w->watch_count;
    return true;
}

static ptrdiff_t wd_map_find(const struct wsap_watcher *w, int wd)
{
    if (wd < 0 || w->wd_map_cap == 0u) {
        return -1;
    }
    size_t mask = w->wd_map_cap - 1u;
    size_t slot = hash_int(wd) & mask;
    for (size_t probes = 0u; probes < w->wd_map_cap; probes++) {
        int key = w->wd_keys[slot];
        if (key == wd) {
            return (ptrdiff_t)w->wd_vals[slot];
        }
        if (key == WATCH_EMPTY_SLOT) {
            return -1;
        }
        slot = (slot + 1u) & mask;
    }
    return -1;
}

static bool wd_map_set(struct wsap_watcher *w, int wd, int watch_idx)
{
    if (w->wd_map_cap == 0u ||
        w->wd_map_cap > SIZE_MAX / 10u ||
        w->wd_map_used >= SIZE_MAX / 10u ||
        (w->wd_map_used + 1u) * 10u >= w->wd_map_cap * 7u) {
        if (w->wd_map_cap > SIZE_MAX / 2u) {
            return false;
        }
        size_t new_cap = w->wd_map_cap ? w->wd_map_cap * 2u : 64u;
        if (w->watch_count * 2u < w->wd_map_cap && w->wd_map_cap >= 64u) {
            /* Rehash at the same capacity to clear tombstones without growing. */
            new_cap = w->wd_map_cap;
        }
        if (!wd_map_grow(w, new_cap)) {
            return false;
        }
    }
    size_t mask = w->wd_map_cap - 1u;
    size_t slot = hash_int(wd) & mask;
    size_t first_tomb = SIZE_MAX;
    for (;;) {
        int key = w->wd_keys[slot];
        if (key == wd) {
            w->wd_vals[slot] = watch_idx;
            return true;
        }
        if (key == WATCH_TOMB_SLOT && first_tomb == SIZE_MAX) {
            first_tomb = slot;
        } else if (key == WATCH_EMPTY_SLOT) {
            size_t dst = first_tomb != SIZE_MAX ? first_tomb : slot;
            if (dst == slot) {
                w->wd_map_used++;
            }
            w->wd_keys[dst] = wd;
            w->wd_vals[dst] = watch_idx;
            return true;
        }
        slot = (slot + 1u) & mask;
    }
}

static void wd_map_remove(struct wsap_watcher *w, int wd)
{
    if (wd < 0 || w->wd_map_cap == 0u) {
        return;
    }
    size_t mask = w->wd_map_cap - 1u;
    size_t slot = hash_int(wd) & mask;
    for (size_t probes = 0u; probes < w->wd_map_cap; probes++) {
        int key = w->wd_keys[slot];
        if (key == wd) {
            w->wd_keys[slot] = WATCH_TOMB_SLOT;
            w->wd_vals[slot] = -1;
            return;
        }
        if (key == WATCH_EMPTY_SLOT) {
            return;
        }
        slot = (slot + 1u) & mask;
    }
}

static void wd_map_update_existing(struct wsap_watcher *w, int wd, int watch_idx)
{
    if (wd < 0 || w->wd_map_cap == 0u) {
        return;
    }
    size_t mask = w->wd_map_cap - 1u;
    size_t slot = hash_int(wd) & mask;
    for (size_t probes = 0u; probes < w->wd_map_cap; probes++) {
        int key = w->wd_keys[slot];
        if (key == wd) {
            w->wd_vals[slot] = watch_idx;
            return;
        }
        if (key == WATCH_EMPTY_SLOT) {
            return;
        }
        slot = (slot + 1u) & mask;
    }
}

static void remove_watch_index(struct wsap_watcher *w, size_t idx, bool rm_kernel)
{
    if (idx >= w->watch_count) {
        return;
    }
    int wd = w->watches[idx].wd;
    if (rm_kernel && w->fd >= 0 && wd >= 0) {
        (void)inotify_rm_watch(w->fd, wd);
    }
    wd_map_remove(w, wd);
    free(w->watches[idx].path);
    size_t last = w->watch_count - 1u;
    if (idx != last) {
        w->watches[idx] = w->watches[last];
        wd_map_update_existing(w, w->watches[idx].wd, (int)idx);
    }
    w->watch_count = last;
}

static void remove_watches_under(struct wsap_watcher *w, const char *prefix)
{
    for (size_t i = w->watch_count; i > 0u; i--) {
        if (path_is_same_or_under(w->watches[i - 1u].path, prefix)) {
            remove_watch_index(w, i - 1u, true);
        }
    }
}

static bool covered_by_any_root(const struct wsap_watcher *w, const char *path)
{
    for (size_t i = 0u; i < w->root_count; i++) {
        if (path_is_same_or_under(path, w->roots[i])) {
            return true;
        }
    }
    return false;
}

static bool add_watch_one(struct wsap_watcher *w, const char *dir_path)
{
    if (w->watch_limit_hit || w->fd < 0) {
        return false;
    }
    int wd = inotify_add_watch(w->fd, dir_path, WATCH_EVENT_MASK | IN_DONT_FOLLOW);
    if (wd < 0) {
        if (errno == ENOSPC || errno == EMFILE) {
            w->watch_limit_hit = true;
        }
        return false;
    }
    ptrdiff_t existing = wd_map_find(w, wd);
    if (existing >= 0) {
        /* Update stored path if a watched directory was renamed in place. */
        char *old = w->watches[existing].path;
        if (strcmp(old, dir_path) != 0) {
            char *copy = strdup(dir_path);
            if (copy) {
                w->watches[existing].path = copy;
                free(old);
            }
        }
        return true;
    }
    if (w->watch_count >= (size_t)INT_MAX) {
        (void)inotify_rm_watch(w->fd, wd);
        return false;
    }
    if (w->watch_count == w->watch_cap) {
        if (w->watch_cap > SIZE_MAX / (2u * sizeof(*w->watches))) {
            (void)inotify_rm_watch(w->fd, wd);
            return false;
        }
        size_t new_cap = w->watch_cap ? w->watch_cap * 2u : 64u;
        struct watch_entry *grown = realloc(w->watches, new_cap * sizeof(*grown));
        if (!grown) {
            (void)inotify_rm_watch(w->fd, wd);
            return false;
        }
        w->watches = grown;
        w->watch_cap = new_cap;
    }
    char *copy = strdup(dir_path);
    if (!copy) {
        (void)inotify_rm_watch(w->fd, wd);
        return false;
    }
    size_t idx = w->watch_count;
    if (!wd_map_set(w, wd, (int)idx)) {
        free(copy);
        (void)inotify_rm_watch(w->fd, wd);
        return false;
    }
    w->watches[idx].wd = wd;
    w->watches[idx].path = copy;
    w->watch_count++;
    return true;
}

static bool add_dir_recursive(struct wsap_watcher *w, const char *root_dir)
{
    if (w->watch_limit_hit) {
        return false;
    }
    struct stat st;
    if (lstat(root_dir, &st) != 0 || !S_ISDIR(st.st_mode)) {
        return false;
    }
    bool added_root = add_watch_one(w, root_dir);
    if (!added_root) {
        return false;
    }

    /* Walk iteratively with a heap stack so deep directory trees cannot overflow the C stack. */
    char **stack = malloc(16u * sizeof(*stack));
    if (!stack) {
        return added_root;
    }
    size_t stack_cap = 16u;
    size_t stack_len = 0u;
    char *first = strdup(root_dir);
    if (!first) {
        free(stack);
        return added_root;
    }
    stack[stack_len++] = first;

    while (stack_len > 0u) {
        char *dir_path = stack[--stack_len];
        if (!w->watch_limit_hit) {
            DIR *dp = opendir(dir_path);
            if (dp) {
                struct dirent *ent;
                while ((ent = readdir(dp)) != NULL && !w->watch_limit_hit) {
                    if (is_skipped_dir_name(dir_path, ent->d_name)) {
                        continue;
                    }
                    char child[PATH_MAX];
                    if (!path_join_buf(dir_path, ent->d_name, child, sizeof(child))) {
                        continue;
                    }
                    struct stat cst;
                    if (lstat(child, &cst) != 0 || !S_ISDIR(cst.st_mode)) {
                        continue;
                    }
                    if (!add_watch_one(w, child)) {
                        continue;
                    }
                    if (stack_len == stack_cap) {
                        size_t new_cap = stack_cap * 2u;
                        char **grown = realloc(stack, new_cap * sizeof(*grown));
                        if (!grown) {
                            break;
                        }
                        stack = grown;
                        stack_cap = new_cap;
                    }
                    char *copy = strdup(child);
                    if (copy) {
                        stack[stack_len++] = copy;
                    }
                }
                closedir(dp);
            }
        }
        free(dir_path);
    }
    free(stack);
    return added_root;
}

#endif

static void queue_event_coalesced(struct wsap_watcher *w, const char *path, uint32_t kind)
{
    if (!path || !path[0] || kind == 0u) {
        return;
    }
    size_t plen = strlen(path);
    if (plen >= sizeof(w->pending[0].path)) {
        w->rescan = true;
        return;
    }
    for (size_t i = 0u; i < w->pending_count; i++) {
        if (strcmp(w->pending[i].path, path) == 0) {
            w->pending[i].kind |= kind;
            return;
        }
    }
    if (w->pending_count >= WATCH_PENDING_LIMIT) {
        w->rescan = true;
        return;
    }
    if (w->pending_count == w->pending_cap) {
        size_t new_cap = w->pending_cap ? w->pending_cap * 2u : 64u;
        if (new_cap > WATCH_PENDING_LIMIT) {
            new_cap = WATCH_PENDING_LIMIT;
        }
        struct wsap_watch_event *grown = realloc(w->pending, new_cap * sizeof(*grown));
        if (!grown) {
            w->rescan = true;
            return;
        }
        w->pending = grown;
        w->pending_cap = new_cap;
    }
    struct wsap_watch_event *ev = &w->pending[w->pending_count++];
    memcpy(ev->path, path, plen + 1u);
    ev->kind = kind;
}

static size_t take_pending(struct wsap_watcher *w, struct wsap_watch_event *out,
                           size_t max_events)
{
    if (w->rescan) {
        w->rescan = false;
        w->pending_count = 0;
        out[0] = (struct wsap_watch_event){ .kind = WSAP_WATCH_RESCAN };
        return 1;
    }
    size_t count = w->pending_count < max_events ? w->pending_count : max_events;
    if (count > 0u) {
        memcpy(out, w->pending, count * sizeof(*out));
        size_t rem = w->pending_count - count;
        if (rem > 0u) {
            memmove(w->pending, w->pending + count, rem * sizeof(*w->pending));
        }
        w->pending_count = rem;
    }
    return count;
}

#endif

#ifdef __linux__
static uint32_t map_event_kind(uint32_t mask)
{
    uint32_t kind = 0u;
    if (mask & (IN_MODIFY | IN_CLOSE_WRITE | IN_ATTRIB)) {
        kind |= WSAP_WATCH_MODIFIED;
    }
    if (mask & IN_CREATE) {
        kind |= WSAP_WATCH_CREATED;
    }
    if (mask & (IN_DELETE | IN_DELETE_SELF)) {
        kind |= WSAP_WATCH_DELETED;
    }
    if (mask & (IN_MOVED_FROM | IN_MOVED_TO | IN_MOVE_SELF)) {
        kind |= WSAP_WATCH_MOVED;
    }
    return kind;
}

struct wsap_watcher *wsap_watcher_create(void)
{
    struct wsap_watcher *w = calloc(1u, sizeof(*w));
    if (!w) {
        return NULL;
    }
    w->fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (w->fd < 0) {
        free(w);
        return NULL;
    }
    return w;
}

void wsap_watcher_clear(struct wsap_watcher *w)
{
    if (!w) {
        return;
    }
    for (size_t i = w->watch_count; i > 0u; i--) {
        if (w->fd >= 0 && w->watches[i - 1u].wd >= 0) {
            (void)inotify_rm_watch(w->fd, w->watches[i - 1u].wd);
        }
        free(w->watches[i - 1u].path);
    }
    free(w->watches);
    w->watches = NULL;
    w->watch_count = 0u;
    w->watch_cap = 0u;

    free(w->wd_keys);
    free(w->wd_vals);
    w->wd_keys = NULL;
    w->wd_vals = NULL;
    w->wd_map_cap = 0u;
    w->wd_map_used = 0u;

    for (size_t i = 0u; i < w->root_count; i++) {
        free(w->roots[i]);
    }
    free(w->roots);
    w->roots = NULL;
    w->root_count = 0u;
    w->root_cap = 0u;

    free(w->pending);
    w->pending = NULL;
    w->pending_count = 0u;
    w->pending_cap = 0u;
    w->rescan = false;
    w->watch_limit_hit = false;
}

void wsap_watcher_destroy(struct wsap_watcher *w)
{
    if (!w) {
        return;
    }
    wsap_watcher_clear(w);
    if (w->fd >= 0) {
        close(w->fd);
        w->fd = -1;
    }
    free(w);
}

int wsap_watcher_fd(const struct wsap_watcher *w)
{
    return w ? w->fd : -1;
}

bool wsap_watcher_add_root(struct wsap_watcher *w, const char *root_path)
{
    if (!w || w->fd < 0 || !root_path || !root_path[0]) {
        return false;
    }
    char *norm = normalize_dir_path(root_path);
    if (!norm) {
        return false;
    }
    struct stat st;
    if (lstat(norm, &st) != 0 || !S_ISDIR(st.st_mode)) {
        free(norm);
        return false;
    }
    for (size_t i = 0u; i < w->root_count; i++) {
        if (strcmp(w->roots[i], norm) == 0) {
            free(norm);
            return true;
        }
    }
    if (w->root_count == w->root_cap) {
        size_t new_cap = w->root_cap ? w->root_cap * 2u : 4u;
        char **grown = realloc(w->roots, new_cap * sizeof(*grown));
        if (!grown) {
            free(norm);
            return false;
        }
        w->roots = grown;
        w->root_cap = new_cap;
    }
    if (!add_dir_recursive(w, norm)) {
        free(norm);
        return false;
    }
    w->roots[w->root_count++] = norm;
    return true;
}

void wsap_watcher_remove_root(struct wsap_watcher *w, const char *root_path)
{
    if (!w || !root_path || !root_path[0]) {
        return;
    }
    char *norm = normalize_dir_path(root_path);
    if (!norm) {
        return;
    }
    size_t found = SIZE_MAX;
    for (size_t i = 0u; i < w->root_count; i++) {
        if (strcmp(w->roots[i], norm) == 0) {
            found = i;
            break;
        }
    }
    free(norm);
    if (found == SIZE_MAX) {
        return;
    }
    free(w->roots[found]);
    w->roots[found] = w->roots[--w->root_count];

    for (size_t i = w->watch_count; i > 0u; i--) {
        if (!covered_by_any_root(w, w->watches[i - 1u].path)) {
            remove_watch_index(w, i - 1u, true);
        }
    }
    size_t kept = 0u;
    for (size_t i = 0u; i < w->pending_count; i++) {
        if (covered_by_any_root(w, w->pending[i].path)) {
            if (kept != i) {
                w->pending[kept] = w->pending[i];
            }
            kept++;
        }
    }
    w->pending_count = kept;
    if (w->root_count == 0u) {
        w->rescan = false;
    }
    /* Removing watches may free kernel slots below the OS watch limit. */
    w->watch_limit_hit = false;
}

size_t wsap_watcher_poll(struct wsap_watcher *w, struct wsap_watch_event *out,
                         size_t max_events)
{
    if (!w || w->fd < 0 || !out || max_events == 0u) {
        return 0u;
    }
    alignas(struct inotify_event) unsigned char buf[WATCH_READ_BUF_SIZE];
    for (;;) {
        ssize_t n = read(w->fd, buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            break;
        }
        if (n == 0) {
            break;
        }
        size_t off = 0u;
        while (off + sizeof(struct inotify_event) <= (size_t)n) {
            struct inotify_event ev;
            memcpy(&ev, buf + off, sizeof(ev));
            const char *ev_name = (const char *)(buf + off + sizeof(ev));
            size_t avail = (size_t)n - off - sizeof(ev);
            if (ev.len > avail) {
                break;
            }
            off += sizeof(ev) + ev.len;
            if (ev.mask & IN_Q_OVERFLOW) {
                w->rescan = true;
                continue;
            }
            if (ev.mask & IN_IGNORED) {
                ptrdiff_t idx = wd_map_find(w, ev.wd);
                if (idx >= 0) {
                    remove_watch_index(w, (size_t)idx, false);
                    w->watch_limit_hit = false;
                }
                continue;
            }
            ptrdiff_t idx = wd_map_find(w, ev.wd);
            if (idx < 0) {
                continue;
            }
            /* Duplicate w->watches[idx].path before adding or removing watches, which may
               reallocate or reorder w->watches[]. */
            char base_path[PATH_MAX];
            size_t base_len = strlen(w->watches[idx].path);
            if (base_len >= sizeof(base_path)) {
                continue;
            }
            memcpy(base_path, w->watches[idx].path, base_len + 1u);

            char full_path[PATH_MAX];
            char name_buf[NAME_MAX + 1];
            bool has_name = false;
            if (ev.len > 0u && ev_name[0] != '\0') {
                size_t nlen = strnlen(ev_name, ev.len);
                if (nlen == 0u || nlen >= sizeof(name_buf)) {
                    continue;
                }
                memcpy(name_buf, ev_name, nlen);
                name_buf[nlen] = '\0';
                has_name = true;
            }
            if (has_name) {
                if (is_skipped_dir_name(base_path, name_buf)) {
                    continue;
                }
                if (!path_join_buf(base_path, name_buf, full_path, sizeof(full_path))) {
                    continue;
                }
            } else {
                memcpy(full_path, base_path, base_len + 1u);
            }

            if (skipped_under_any_root(w, full_path)) {
                continue;
            }

            if ((ev.mask & IN_ISDIR) != 0u && has_name) {
                if ((ev.mask & (IN_CREATE | IN_MOVED_TO)) != 0u) {
                    (void)add_dir_recursive(w, full_path);
                } else if ((ev.mask & (IN_DELETE | IN_MOVED_FROM)) != 0u) {
                    remove_watches_under(w, full_path);
                    w->watch_limit_hit = false;
                }
            } else if ((ev.mask & (IN_DELETE_SELF | IN_MOVE_SELF)) != 0u) {
                /* Only emit self events for watched roots; parent watches already report
                   descendant removals and renames. */
                bool is_root = false;
                for (size_t r = 0u; r < w->root_count; r++) {
                    if (strcmp(w->roots[r], base_path) == 0) {
                        is_root = true;
                        break;
                    }
                }
                if (!is_root) {
                    continue;
                }
            }

            uint32_t kind = map_event_kind(ev.mask);
            if (kind != 0u) {
                queue_event_coalesced(w, full_path, kind);
            }
        }
    }

    return take_pending(w, out, max_events);
}

#elif defined(__APPLE__)

/* The serial queue owns the pending batch. One pipe byte makes the host
 * loop readable until the UI has taken the entire batch. */
static void signal_pending(struct wsap_watcher *w)
{
    ssize_t n;
    do {
        n = write(w->wake_fd, "w", 1);
    } while (n < 0 && errno == EINTR);
}

static void receive_events(ConstFSEventStreamRef stream, void *context, size_t count,
                           void *paths, const FSEventStreamEventFlags flags[],
                           const FSEventStreamEventId ids[])
{
    (void)stream;
    (void)ids;
    const struct mac_root *root = context;
    struct wsap_watcher *w = root->owner;
    bool empty = !w->pending_count && !w->rescan;
    for (size_t i = 0; i < count && !w->rescan; ++i) {
        FSEventStreamEventFlags f = flags[i];
        if (f & (kFSEventStreamEventFlagMustScanSubDirs | kFSEventStreamEventFlagUserDropped |
                 kFSEventStreamEventFlagKernelDropped | kFSEventStreamEventFlagRootChanged)) {
            w->rescan = true;
            break;
        }
        const char *path = ((char **)paths)[i];
        if (!path_is_same_or_under(path, root->path) ||
            path_has_skipped_segment(path + strlen(root->path), path_basename(root->path)))
            continue;
        uint32_t kind = 0;
        if (f & kFSEventStreamEventFlagItemCreated) kind |= WSAP_WATCH_CREATED;
        if (f & kFSEventStreamEventFlagItemRemoved) kind |= WSAP_WATCH_DELETED;
        if (f & kFSEventStreamEventFlagItemRenamed) kind |= WSAP_WATCH_MOVED;
        if (f & (kFSEventStreamEventFlagItemModified | kFSEventStreamEventFlagItemInodeMetaMod))
            kind |= WSAP_WATCH_MODIFIED;
        queue_event_coalesced(w, path, kind);
    }
    if (empty && (w->pending_count || w->rescan)) signal_pending(w);
}

struct wsap_watcher *wsap_watcher_create(void)
{
    int fds[2];
    if (pipe(fds) != 0) return NULL;
    struct wsap_watcher *w = calloc(1, sizeof(*w));
    if (!w || fcntl(fds[0], F_SETFL, O_NONBLOCK) < 0 ||
        fcntl(fds[1], F_SETFL, O_NONBLOCK) < 0 ||
        fcntl(fds[0], F_SETFD, FD_CLOEXEC) < 0 ||
        fcntl(fds[1], F_SETFD, FD_CLOEXEC) < 0 ||
        !(w->queue = dispatch_queue_create("wsap.editor.watch", DISPATCH_QUEUE_SERIAL))) {
        close(fds[0]);
        close(fds[1]);
        free(w);
        return NULL;
    }
    w->fd = fds[0];
    w->wake_fd = fds[1];
    return w;
}

int wsap_watcher_fd(const struct wsap_watcher *w)
{
    return w ? w->fd : -1;
}

bool wsap_watcher_add_root(struct wsap_watcher *w, const char *root_path)
{
    if (!w) return false;
    char *path = normalize_dir_path(root_path);
    struct stat st;
    if (!path || stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) {
        free(path);
        return false;
    }
    for (struct mac_root *r = w->roots; r; r = r->next) {
        if (!strcmp(path, r->path)) {
            free(path);
            return true;
        }
    }
    struct mac_root *root = calloc(1, sizeof(*root));
    if (!root) {
        free(path);
        return false;
    }
    root->owner = w;
    root->path = path;
    CFStringRef name = CFStringCreateWithFileSystemRepresentation(NULL, path);
    if (name) {
        const void *values[] = { name };
        CFArrayRef dirs = CFArrayCreate(NULL, values, 1, &kCFTypeArrayCallBacks);
        if (dirs) {
            FSEventStreamContext ctx = { .info = root };
            root->stream = FSEventStreamCreate(NULL, receive_events, &ctx, dirs,
                kFSEventStreamEventIdSinceNow, 0.08, kFSEventStreamCreateFlagFileEvents |
                                                       kFSEventStreamCreateFlagWatchRoot);
            CFRelease(dirs);
        }
        CFRelease(name);
    }
    if (root->stream) {
        FSEventStreamSetDispatchQueue(root->stream, w->queue);
        if (FSEventStreamStart(root->stream)) {
            root->next = w->roots;
            w->roots = root;
            return true;
        }
        FSEventStreamInvalidate(root->stream);
        FSEventStreamRelease(root->stream);
    }
    free(path);
    free(root);
    return false;
}

/* Runs after the invalidated stream's last callback. Keep events that are
 * still covered by another open root. */
static void discard_unwatched(void *context)
{
    struct wsap_watcher *w = context;
    size_t kept = 0;
    for (size_t i = 0; i < w->pending_count; ++i) {
        for (struct mac_root *r = w->roots; r; r = r->next) {
            if (path_is_same_or_under(w->pending[i].path, r->path)) {
                w->pending[kept++] = w->pending[i];
                break;
            }
        }
    }
    w->pending_count = kept;
    if (!w->roots) w->rescan = false;
}

static void stop_root(struct wsap_watcher *w, struct mac_root **link)
{
    struct mac_root *root = *link;
    *link = root->next;
    FSEventStreamStop(root->stream);
    FSEventStreamInvalidate(root->stream);
    dispatch_sync_f(w->queue, w, discard_unwatched);
    FSEventStreamRelease(root->stream);
    free(root->path);
    free(root);
}

void wsap_watcher_remove_root(struct wsap_watcher *w, const char *root_path)
{
    if (!w) return;
    char *path = normalize_dir_path(root_path);
    if (!path) return;
    for (struct mac_root **link = &w->roots; *link; link = &(*link)->next) {
        if (!strcmp((*link)->path, path)) {
            stop_root(w, link);
            break;
        }
    }
    free(path);
}

void wsap_watcher_clear(struct wsap_watcher *w)
{
    if (!w) return;
    while (w->roots) stop_root(w, &w->roots);
    char buf[64];
    for (;;) {
        ssize_t n = read(w->fd, buf, sizeof(buf));
        if (n > 0) continue;
        if (n < 0 && errno == EINTR) continue;
        break;
    }
}

void wsap_watcher_destroy(struct wsap_watcher *w)
{
    if (!w) return;
    wsap_watcher_clear(w);
    dispatch_release(w->queue);
    close(w->wake_fd);
    close(w->fd);
    free(w->pending);
    free(w);
}

struct mac_batch {
    struct wsap_watcher *watcher;
    struct wsap_watch_event *out;
    size_t capacity;
    size_t count;
};

static void take_batch(void *context)
{
    struct mac_batch *batch = context;
    struct wsap_watcher *w = batch->watcher;
    batch->count = take_pending(w, batch->out, batch->capacity);
    if (w->pending_count) signal_pending(w);
}

size_t wsap_watcher_poll(struct wsap_watcher *w, struct wsap_watch_event *out,
                         size_t max_events)
{
    if (!w || !out || !max_events) return 0;
    char buf[64];
    bool drained = false;
    for (;;) {
        ssize_t n = read(w->fd, buf, sizeof(buf));
        if (n > 0) {
            drained = true;
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        break;
    }
    if (!drained) return 0;
    struct mac_batch batch = { w, out, max_events, 0 };
    dispatch_sync_f(w->queue, &batch, take_batch);
    return batch.count;
}

#elif defined(_WIN32)

/* One kernel request per root. The thread pool only signals readiness. The
 * editor thread owns the root list, notification buffers and pending paths. */
static void CALLBACK win_wake(PTP_CALLBACK_INSTANCE instance, void *context,
                              PTP_WAIT wait, TP_WAIT_RESULT result)
{
    (void)instance;
    (void)wait;
    (void)result;
    SetEvent(context);
}

static bool win_arm(struct win_root *root)
{
    DWORD filter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                   FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE;
    HANDLE event = root->io.hEvent;
    ResetEvent(event);
    root->io = (OVERLAPPED){ .hEvent = event };
    root->active = ReadDirectoryChangesW(root->dir, root->buffer, sizeof(root->buffer),
                                          TRUE, filter, NULL, &root->io, NULL) != FALSE;
    return root->active;
}

static void win_stop(struct win_root *root)
{
    if (root->wait) {
        SetThreadpoolWait(root->wait, NULL, NULL);
        WaitForThreadpoolWaitCallbacks(root->wait, TRUE);
        CloseThreadpoolWait(root->wait);
    }
    if (root->active) {
        DWORD bytes;
        CancelIoEx(root->dir, &root->io);
        GetOverlappedResult(root->dir, &root->io, &bytes, TRUE);
    }
    if (root->dir != INVALID_HANDLE_VALUE) CloseHandle(root->dir);
    if (root->io.hEvent) CloseHandle(root->io.hEvent);
    free(root->path);
    free(root);
}

struct wsap_watcher *wsap_watcher_create(void)
{
    struct wsap_watcher *w = calloc(1, sizeof(*w));
    if (!w) return NULL;
    HANDLE event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!event) {
        free(w);
        return NULL;
    }
    /* Windows kernel event handles fit in 32 bits on Win64; reject any value
     * that collides with the negative error sentinel or fails round-trip. */
    int fd = HandleToLong(event);
    if (fd < 0 || LongToHandle(fd) != event) {
        CloseHandle(event);
        free(w);
        return NULL;
    }
    w->fd = fd;
    return w;
}

int wsap_watcher_fd(const struct wsap_watcher *w)
{
    return w ? w->fd : -1;
}

bool wsap_watcher_add_root(struct wsap_watcher *w, const char *root_path)
{
    if (!w) return false;
    char *path = normalize_dir_path(root_path);
    if (!path) return false;
    for (struct win_root *r = w->roots; r; r = r->next) {
        if (!strcmp(r->path, path)) {
            free(path);
            return true;
        }
    }
    struct win_root *r = calloc(1, sizeof(*r));
    if (!r) {
        free(path);
        return false;
    }
    r->path = path;
    wchar_t *wide = wsap_native_path(path);
    r->dir = wide ? CreateFileW(wide, FILE_LIST_DIRECTORY,
                                 FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                 NULL, OPEN_EXISTING,
                                 FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, NULL)
                  : INVALID_HANDLE_VALUE;
    free(wide);
    r->io.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    r->wait = CreateThreadpoolWait(win_wake, LongToHandle(w->fd), NULL);
    if (r->dir == INVALID_HANDLE_VALUE || !r->io.hEvent || !r->wait || !win_arm(r)) {
        win_stop(r);
        return false;
    }
    SetThreadpoolWait(r->wait, r->io.hEvent, NULL);
    r->next = w->roots;
    w->roots = r;
    return true;
}

bool wsap_watcher_root_clean(const struct wsap_watcher *w, const char *path)
{
    if (!w || !path || w->rescan || w->pending_count) return false;
    for (struct win_root *r = w->roots; r; r = r->next) {
        if (!strcmp(r->path, path))
            return WaitForSingleObject(r->io.hEvent, 0) == WAIT_TIMEOUT;
    }
    return false;
}

void wsap_watcher_remove_root(struct wsap_watcher *w, const char *root_path)
{
    if (!w) return;
    char *path = normalize_dir_path(root_path);
    if (!path) return;
    for (struct win_root **p = &w->roots; *p; p = &(*p)->next) {
        struct win_root *r = *p;
        if (strcmp(r->path, path)) continue;
        *p = r->next;
        win_stop(r);
        size_t count = 0;
        for (size_t i = 0; i < w->pending_count; ++i) {
            for (r = w->roots; r; r = r->next) {
                if (path_is_same_or_under(w->pending[i].path, r->path)) {
                    if (count != i) w->pending[count] = w->pending[i];
                    ++count;
                    break;
                }
            }
        }
        w->pending_count = count;
        if (!w->roots) {
            w->rescan = false;
            ResetEvent(LongToHandle(w->fd));
        }
        break;
    }
    free(path);
}

void wsap_watcher_clear(struct wsap_watcher *w)
{
    if (!w) return;
    while (w->roots) {
        struct win_root *r = w->roots;
        w->roots = r->next;
        win_stop(r);
    }
    w->pending_count = 0;
    w->rescan = false;
    ResetEvent(LongToHandle(w->fd));
}

void wsap_watcher_destroy(struct wsap_watcher *w)
{
    if (!w) return;
    wsap_watcher_clear(w);
    CloseHandle(LongToHandle(w->fd));
    free(w->pending);
    free(w);
}

static uint32_t win_kind(DWORD action)
{
    switch (action) {
    case FILE_ACTION_ADDED: return WSAP_WATCH_CREATED;
    case FILE_ACTION_REMOVED: return WSAP_WATCH_DELETED;
    case FILE_ACTION_MODIFIED: return WSAP_WATCH_MODIFIED;
    case FILE_ACTION_RENAMED_OLD_NAME: return WSAP_WATCH_DELETED | WSAP_WATCH_MOVED;
    case FILE_ACTION_RENAMED_NEW_NAME: return WSAP_WATCH_CREATED | WSAP_WATCH_MOVED;
    default: return WSAP_WATCH_RESCAN;
    }
}

static void win_changes(struct wsap_watcher *w, struct win_root *r, DWORD bytes)
{
    char path[sizeof(w->pending[0].path)];
    size_t prefix = strlen(r->path);
    if (!bytes || bytes > sizeof(r->buffer) || !prefix || prefix + 2u >= sizeof(path)) {
        w->rescan = true;
        return;
    }
    memcpy(path, r->path, prefix);
    if (path[prefix - 1] != '/') path[prefix++] = '/';
    char *name = path + prefix;
    const size_t header_size = offsetof(FILE_NOTIFY_INFORMATION, FileName);
    const size_t align = alignof(FILE_NOTIFY_INFORMATION);
    for (DWORD offset = 0; offset < bytes;) {
        if ((offset % align) != 0u || bytes - offset < header_size) {
            w->rescan = true;
            return;
        }
        const FILE_NOTIFY_INFORMATION *info =
            (const FILE_NOTIFY_INFORMATION *)((const char *)r->buffer + offset);
        DWORD avail = bytes - offset - (DWORD)header_size;
        if (info->FileNameLength == 0u ||
            (info->FileNameLength % sizeof(wchar_t)) != 0u ||
            info->FileNameLength > avail) {
            w->rescan = true;
            return;
        }
        int len = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, info->FileName,
                                      (int)(info->FileNameLength / sizeof(wchar_t)),
                                      name, (int)(sizeof(path) - prefix - 1u), NULL, NULL);
        if (!len) {
            w->rescan = true;
            return;
        }
        name[len] = '\0';
        wsap_forward_slashes(name);
        if (!path_has_skipped_segment(name, path_basename(r->path)))
            queue_event_coalesced(w, path, win_kind(info->Action));
        if (!info->NextEntryOffset) break;
        DWORD min_step = (DWORD)(header_size + info->FileNameLength);
        if ((info->NextEntryOffset % align) != 0u ||
            info->NextEntryOffset < min_step ||
            info->NextEntryOffset >= bytes - offset) {
            w->rescan = true;
            return;
        }
        offset += info->NextEntryOffset;
    }
}

size_t wsap_watcher_poll(struct wsap_watcher *w, struct wsap_watch_event *out,
                         size_t max_events)
{
    if (!w || !out || !max_events) return 0;
    HANDLE event = LongToHandle(w->fd);
    if (WaitForSingleObject(event, 0) == WAIT_TIMEOUT) return 0;
    ResetEvent(event);
    for (struct win_root **p = &w->roots; *p;) {
        struct win_root *r = *p;
        if (WaitForSingleObject(r->io.hEvent, 0) == WAIT_OBJECT_0) {
            SetThreadpoolWait(r->wait, NULL, NULL);
            WaitForThreadpoolWaitCallbacks(r->wait, TRUE);
            /* The kernel queues changes while we consume the previous buffer.
             * Bound work per poll when a producer writes continuously. */
            for (unsigned i = 0; i < 32; ++i) {
                DWORD bytes;
                BOOL ok = GetOverlappedResult(r->dir, &r->io, &bytes, FALSE);
                if (ok) win_changes(w, r, bytes);
                else w->rescan = true;
                if (!win_arm(r) || WaitForSingleObject(r->io.hEvent, 0) != WAIT_OBJECT_0)
                    break;
            }
            if (!r->active) {
                *p = r->next;
                win_stop(r);
                w->rescan = true;
                continue;
            }
            SetThreadpoolWait(r->wait, r->io.hEvent, NULL);
        }
        p = &r->next;
    }
    size_t count = take_pending(w, out, max_events);
    if (w->pending_count) SetEvent(event);
    return count;
}

#else

#include <stdlib.h>

struct wsap_watcher {
    int unused;
};

struct wsap_watcher *wsap_watcher_create(void)
{
    return NULL;
}

void wsap_watcher_destroy(struct wsap_watcher *w)
{
    free(w);
}

int wsap_watcher_fd(const struct wsap_watcher *w)
{
    (void)w;
    return -1;
}

bool wsap_watcher_add_root(struct wsap_watcher *w, const char *root_path)
{
    (void)w;
    (void)root_path;
    return false;
}

void wsap_watcher_remove_root(struct wsap_watcher *w, const char *root_path)
{
    (void)w;
    (void)root_path;
}

void wsap_watcher_clear(struct wsap_watcher *w)
{
    (void)w;
}

size_t wsap_watcher_poll(struct wsap_watcher *w, struct wsap_watch_event *out,
                         size_t max_events)
{
    (void)w;
    (void)out;
    (void)max_events;
    return 0u;
}

#endif /* platform */
