#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include <assert.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "ide/watcher.h"
#include "../test_support.h"

static const struct wsap_watch_event *find_event(
    const struct wsap_watch_event *events, size_t count, const char *path)
{
    for (size_t i = 0u; i < count; i++) {
        if (strcmp(events[i].path, path) == 0) {
            return &events[i];
        }
    }
    return NULL;
}

static size_t count_path(
    const struct wsap_watch_event *events, size_t count, const char *path)
{
    size_t hits = 0u;
    for (size_t i = 0u; i < count; i++) {
        if (strcmp(events[i].path, path) == 0) {
            hits++;
        }
    }
    return hits;
}

/* Wait for the same asynchronous notifications as the application. */
static size_t read_changes(struct wsap_watcher *w, struct wsap_watch_event *events,
                           size_t capacity)
{
#if defined(__APPLE__) || defined(_WIN32)
    struct pollfd fd = { .fd = wsap_watcher_fd(w), .events = POLLIN };
    assert(poll(&fd, 1, 3000) == 1 && (fd.revents & POLLIN));
#endif
    return wsap_watcher_poll(w, events, capacity);
}

static void test_watcher_lifecycle_and_coalescing(const char *root)
{
    enum { SKIPPED_COUNT = 6 };
    static const char *const DIRS[] = {
        "root/sub",
        "root/node_modules/pkg",
        "root/build",
        "root/.scratch",
        "root/__pycache__",
        "root/.venv",
        "root/.git/objects/ab",
        "other",
    };
    static const char *const SKIPPED_REL[SKIPPED_COUNT] = {
        "node_modules/pkg/index.js",
        "build/out.o",
        ".scratch/tmp.txt",
        "__pycache__/x.pyc",
        ".venv/pyvenv.cfg",
        ".git/objects/ab/cd",
    };
    static const char *const SKIPPED_CONTENT[SKIPPED_COUNT] = {
        "module.exports={};\n",
        "obj",
        "tmp",
        "pyc",
        "home=/usr\n",
        "blob",
    };

    char root_dir[PATH_MAX];
    char other_dir[PATH_MAX];
    char path[PATH_MAX];
    char a_path[PATH_MAX];
    char b_path[PATH_MAX];
    char head_path[PATH_MAX];
    char dyn_dir[PATH_MAX];
    char dyn_file[PATH_MAX];
    char other_dyn_dir[PATH_MAX];
    char other_dyn_file[PATH_MAX];
    char q1_path[PATH_MAX];
    char q2_path[PATH_MAX];
    char skipped[SKIPPED_COUNT][PATH_MAX];

    test_path_join(root_dir, sizeof(root_dir), root, "root");
    test_path_join(other_dir, sizeof(other_dir), root, "other");
    for (size_t i = 0u; i < sizeof(DIRS) / sizeof(DIRS[0]); i++) {
        test_path_join(path, sizeof(path), root, DIRS[i]);
        test_mkdir_p(path);
    }

    struct wsap_watcher *w = wsap_watcher_create();
    assert(w != NULL);
    assert(wsap_watcher_fd(w) >= 0);
    test_path_join(path, sizeof(path), root, "missing");
    assert(!wsap_watcher_add_root(w, path));
    assert(wsap_watcher_add_root(w, root_dir));
    int written = snprintf(path, sizeof(path), "%s/", root_dir);
    assert(written > 0 && (size_t)written < sizeof(path));
    assert(wsap_watcher_add_root(w, path));

    struct wsap_watch_event events[64];
    assert(wsap_watcher_poll(w, events, 64u) == 0u);

    /* Multiple writes to the same file coalesce into one event per poll batch. */
    test_path_join(a_path, sizeof(a_path), root_dir, "a.txt");
    test_write_string(a_path, "first\n");
    test_write_string(a_path, "second\n");
    test_write_string(a_path, "third\n");

    /* Files created inside skipped directories must not emit events. */
    for (size_t i = 0u; i < SKIPPED_COUNT; i++) {
        test_path_join(skipped[i], sizeof(skipped[i]), root_dir, SKIPPED_REL[i]);
        test_write_string(skipped[i], SKIPPED_CONTENT[i]);
    }

    /* Non-object .git metadata remains watched. */
    test_path_join(head_path, sizeof(head_path), root_dir, ".git/HEAD");
    test_write_string(head_path, "ref: refs/heads/main\n");

    size_t n = read_changes(w, events, 64u);
    assert(count_path(events, n, a_path) == 1u);
    const struct wsap_watch_event *ae = find_event(events, n, a_path);
    assert(ae && (ae->kind & WSAP_WATCH_CREATED) && (ae->kind & WSAP_WATCH_MODIFIED));
    assert(find_event(events, n, head_path) != NULL);
    for (size_t i = 0u; i < SKIPPED_COUNT; i++) {
        assert(find_event(events, n, skipped[i]) == NULL);
    }

    /* Dynamically created subdirectory receives a watch on poll. */
    test_path_join(dyn_dir, sizeof(dyn_dir), root_dir, "dyn");
    test_mkdir_p(dyn_dir);
    n = read_changes(w, events, 64u);
    assert(find_event(events, n, dyn_dir) != NULL);
    test_path_join(dyn_file, sizeof(dyn_file), dyn_dir, "live.c");
    test_write_string(dyn_file, "int main(void){return 0;}\n");
    n = read_changes(w, events, 64u);
    const struct wsap_watch_event *de = find_event(events, n, dyn_file);
    assert(de && (de->kind & WSAP_WATCH_CREATED));

    /* Moving a file reports WSAP_WATCH_MOVED on both old and new paths. */
    test_path_join(b_path, sizeof(b_path), root_dir, "b.txt");
    assert(rename(a_path, b_path) == 0);
    n = read_changes(w, events, 64u);
    const struct wsap_watch_event *old_ev = find_event(events, n, a_path);
    const struct wsap_watch_event *new_ev = find_event(events, n, b_path);
    assert(old_ev && (old_ev->kind & WSAP_WATCH_MOVED));
    assert(new_ev && (new_ev->kind & WSAP_WATCH_MOVED));
    assert(unlink(b_path) == 0);
    n = read_changes(w, events, 64u);
    new_ev = find_event(events, n, b_path);
    assert(new_ev && (new_ev->kind & WSAP_WATCH_DELETED));

    /* Removing a watched subdirectory drops its watch cleanly. */
    test_path_join(other_dyn_dir, sizeof(other_dyn_dir), other_dir, "dyn");
    assert(rename(dyn_dir, other_dyn_dir) == 0);
    n = read_changes(w, events, 64u);
    assert(find_event(events, n, dyn_dir) != NULL);
    test_path_join(other_dyn_file, sizeof(other_dyn_file), other_dyn_dir, "after.c");
    test_write_string(other_dyn_file, "// moved out\n");
    assert(wsap_watcher_poll(w, events, 64u) == 0u);

    /* Excess coalesced events stay queued when max_events is smaller than the batch. */
    test_path_join(q1_path, sizeof(q1_path), root_dir, "q1.txt");
    test_path_join(q2_path, sizeof(q2_path), root_dir, "q2.txt");
    test_write_string(q1_path, "1");
    test_write_string(q2_path, "2");
    n = read_changes(w, events, 1u);
    assert(n == 1u);
    size_t n2 = read_changes(w, events + 1, 1u);
    assert(n2 == 1u);
    assert(strcmp(events[0].path, events[1].path) != 0);

    /* Removing the root stops future events from that root. */
    wsap_watcher_remove_root(w, root_dir);
    test_path_join(path, sizeof(path), root_dir, "after_rm.txt");
    test_write_string(path, "ignored");
    assert(wsap_watcher_poll(w, events, 64u) == 0u);

    wsap_watcher_clear(w);
    wsap_watcher_destroy(w);
    wsap_watcher_destroy(NULL);
    assert(wsap_watcher_fd(NULL) == -1);
    assert(wsap_watcher_poll(NULL, events, 64u) == 0u);
}

#ifdef __linux__
static void test_root_watch_failure_contract(const char *root)
{
    struct wsap_watcher *w = wsap_watcher_create();
    assert(w != NULL);

    /* Non-directory root must fail without registering. */
    char regular_file[PATH_MAX];
    test_path_join(regular_file, sizeof(regular_file), root, "not_a_dir.txt");
    test_write_string(regular_file, "file");
    assert(!wsap_watcher_add_root(w, regular_file));

    /* When inotify_add_watch fails on the root directory itself (e.g. EACCES on
     * a 0000 directory for non-root users), add_root must return false and must
     * NOT record the root as watched. */
    if (geteuid() != 0) {
        char blocked[PATH_MAX];
        test_path_join(blocked, sizeof(blocked), root, "blocked_root");
        test_mkdir_p(blocked);
        assert(chmod(blocked, 0000) == 0);
        assert(!wsap_watcher_add_root(w, blocked));

        /* Restore permissions: since add_root failed, no watch should exist yet,
         * and a subsequent add_root must now install the watch and emit events. */
        assert(chmod(blocked, 0700) == 0);
        struct wsap_watch_event events[16];
        char before_file[PATH_MAX];
        test_path_join(before_file, sizeof(before_file), blocked, "before.txt");
        test_write_string(before_file, "x");
        assert(wsap_watcher_poll(w, events, 16u) == 0u);

        assert(wsap_watcher_add_root(w, blocked));
        char after_file[PATH_MAX];
        test_path_join(after_file, sizeof(after_file), blocked, "after.txt");
        test_write_string(after_file, "y");
        size_t n = read_changes(w, events, 16u);
        assert(find_event(events, n, after_file) != NULL);
    }

    wsap_watcher_destroy(w);
}
#endif

#ifdef __linux__
static void test_remove_root_purges_pending_and_wd_grow(const char *root)
{
    char dir_a[PATH_MAX], dir_b[PATH_MAX], file_a[PATH_MAX], file_b[PATH_MAX];
    char many[PATH_MAX], sub[PATH_MAX];
    test_path_join(dir_a, sizeof(dir_a), root, "purge_a");
    test_path_join(dir_b, sizeof(dir_b), root, "purge_b");
    test_path_join(many, sizeof(many), root, "many_dirs");
    test_mkdir_p(dir_a);
    test_mkdir_p(dir_b);
    test_mkdir_p(many);

    /* Create >64 subdirectories so wd_map_grow triggers and rehashes tombstones. */
    for (int i = 0; i < 80; i++) {
        char name[32];
        snprintf(name, sizeof(name), "sub_%03d", i);
        test_path_join(sub, sizeof(sub), many, name);
        test_mkdir_p(sub);
    }

    struct wsap_watcher *w = wsap_watcher_create();
    assert(w != NULL);
    assert(wsap_watcher_poll(NULL, NULL, 0u) == 0u);
    assert(wsap_watcher_poll(w, NULL, 0u) == 0u);
    assert(wsap_watcher_add_root(w, dir_a));
    assert(wsap_watcher_add_root(w, dir_b));
    assert(wsap_watcher_add_root(w, many));

    /* Removing an unwatched path must be a harmless no-op. */
    char absent[PATH_MAX];
    test_path_join(absent, sizeof(absent), root, "does_not_exist");
    wsap_watcher_remove_root(w, absent);

    test_path_join(file_a, sizeof(file_a), dir_a, "a.txt");
    test_path_join(file_b, sizeof(file_b), dir_b, "b.txt");
    test_write_string(file_a, "a");
    test_write_string(file_b, "b");

    /* Drain inotify events into w->pending without consuming them. */
    struct pollfd pfd = { .fd = wsap_watcher_fd(w), .events = POLLIN };
    assert(poll(&pfd, 1, 2000) > 0);
    assert(wsap_watcher_poll(w, NULL, 0u) == 0u);

    /* Removing dir_a must drop queued pending events under dir_a while keeping dir_b. */
    wsap_watcher_remove_root(w, dir_a);
    struct wsap_watch_event events[32];
    size_t n = read_changes(w, events, 32u);
    assert(find_event(events, n, file_a) == NULL);
    assert(find_event(events, n, file_b) != NULL);

    /* Remove and recreate subdirs to exercise tombstone rehash on clear. */
    for (int i = 0; i < 40; i++) {
        char name[32];
        snprintf(name, sizeof(name), "sub_%03d", i);
        test_path_join(sub, sizeof(sub), many, name);
        assert(rmdir(sub) == 0);
    }
    wsap_watcher_clear(w);
    wsap_watcher_destroy(w);
}
#endif

int main(void)
{
#if defined(__linux__) || defined(__APPLE__) || defined(_WIN32)
    char root[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "watcher");
    test_env_isolate(root);
    test_watcher_lifecycle_and_coalescing(root);
#ifdef __linux__
    test_root_watch_failure_contract(root);
    test_remove_root_purges_pending_and_wd_grow(root);
#endif
    test_temp_dir_remove(root);
    printf("PASS: watcher tests\n");
#else
    assert(wsap_watcher_create() == NULL);
    printf("PASS: watcher stub tests\n");
#endif
    return 0;
}
