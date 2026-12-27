#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE

#include <assert.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "ide/watcher.h"

#define SCRATCH_ROOT "/mnt/HDD/GitHub/guistuff/.scratch/wsap-watcher-test"

static void mkdir_p(const char *path)
{
    char buf[1024];
    snprintf(buf, sizeof(buf), "%s", path);
    for (char *p = buf + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            (void)mkdir(buf, 0755);
            *p = '/';
        }
    }
    (void)mkdir(buf, 0755);
}

static void rm_rf(const char *path)
{
    struct stat st;
    if (lstat(path, &st) != 0) {
        return;
    }
    if (S_ISDIR(st.st_mode)) {
        DIR *dp = opendir(path);
        if (dp) {
            struct dirent *ent;
            while ((ent = readdir(dp)) != NULL) {
                if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
                    continue;
                }
                char child[1024];
                snprintf(child, sizeof(child), "%s/%s", path, ent->d_name);
                rm_rf(child);
            }
            closedir(dp);
        }
        (void)rmdir(path);
    } else {
        (void)unlink(path);
    }
}

static void write_file(const char *path, const char *content)
{
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    assert(fwrite(content, 1u, strlen(content), fp) == strlen(content));
    assert(fclose(fp) == 0);
}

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

static void test_watcher_lifecycle_and_coalescing(void)
{
    rm_rf(SCRATCH_ROOT);
    mkdir_p(SCRATCH_ROOT "/root/sub");
    mkdir_p(SCRATCH_ROOT "/root/node_modules/pkg");
    mkdir_p(SCRATCH_ROOT "/root/build");
    mkdir_p(SCRATCH_ROOT "/root/.scratch");
    mkdir_p(SCRATCH_ROOT "/root/__pycache__");
    mkdir_p(SCRATCH_ROOT "/root/.venv");
    mkdir_p(SCRATCH_ROOT "/root/.git/objects/ab");
    mkdir_p(SCRATCH_ROOT "/other");

    struct wsap_watcher *w = wsap_watcher_create();
    assert(w != NULL);
    assert(wsap_watcher_fd(w) >= 0);
    assert(!wsap_watcher_add_root(w, SCRATCH_ROOT "/missing"));
    assert(wsap_watcher_add_root(w, SCRATCH_ROOT "/root"));
    assert(wsap_watcher_add_root(w, SCRATCH_ROOT "/root/"));

    struct wsap_watch_event events[64];
    assert(wsap_watcher_poll(w, events, 64u) == 0u);

    /* Multiple writes to the same file coalesce into one event per poll batch. */
    write_file(SCRATCH_ROOT "/root/a.txt", "first\n");
    write_file(SCRATCH_ROOT "/root/a.txt", "second\n");
    write_file(SCRATCH_ROOT "/root/a.txt", "third\n");

    /* Files created inside skipped directories must not emit events. */
    write_file(SCRATCH_ROOT "/root/node_modules/pkg/index.js", "module.exports={};\n");
    write_file(SCRATCH_ROOT "/root/build/out.o", "obj");
    write_file(SCRATCH_ROOT "/root/.scratch/tmp.txt", "tmp");
    write_file(SCRATCH_ROOT "/root/__pycache__/x.pyc", "pyc");
    write_file(SCRATCH_ROOT "/root/.venv/pyvenv.cfg", "home=/usr\n");
    write_file(SCRATCH_ROOT "/root/.git/objects/ab/cd", "blob");

    /* Non-object .git metadata remains watched. */
    write_file(SCRATCH_ROOT "/root/.git/HEAD", "ref: refs/heads/main\n");

    size_t n = wsap_watcher_poll(w, events, 64u);
    assert(count_path(events, n, SCRATCH_ROOT "/root/a.txt") == 1u);
    const struct wsap_watch_event *ae = find_event(events, n, SCRATCH_ROOT "/root/a.txt");
    assert(ae && (ae->kind & WSAP_WATCH_CREATED) && (ae->kind & WSAP_WATCH_MODIFIED));
    assert(find_event(events, n, SCRATCH_ROOT "/root/.git/HEAD") != NULL);
    assert(find_event(events, n, SCRATCH_ROOT "/root/node_modules/pkg/index.js") == NULL);
    assert(find_event(events, n, SCRATCH_ROOT "/root/build/out.o") == NULL);
    assert(find_event(events, n, SCRATCH_ROOT "/root/.scratch/tmp.txt") == NULL);
    assert(find_event(events, n, SCRATCH_ROOT "/root/__pycache__/x.pyc") == NULL);
    assert(find_event(events, n, SCRATCH_ROOT "/root/.venv/pyvenv.cfg") == NULL);
    assert(find_event(events, n, SCRATCH_ROOT "/root/.git/objects/ab/cd") == NULL);

    /* Dynamically created subdirectory receives a watch on poll. */
    mkdir_p(SCRATCH_ROOT "/root/dyn");
    n = wsap_watcher_poll(w, events, 64u);
    assert(find_event(events, n, SCRATCH_ROOT "/root/dyn") != NULL);
    write_file(SCRATCH_ROOT "/root/dyn/live.c", "int main(void){return 0;}\n");
    n = wsap_watcher_poll(w, events, 64u);
    const struct wsap_watch_event *de = find_event(events, n, SCRATCH_ROOT "/root/dyn/live.c");
    assert(de && (de->kind & WSAP_WATCH_CREATED));

    /* Moving a file reports WSAP_WATCH_MOVED on both old and new paths. */
    assert(rename(SCRATCH_ROOT "/root/a.txt", SCRATCH_ROOT "/root/b.txt") == 0);
    assert(unlink(SCRATCH_ROOT "/root/b.txt") == 0);
    n = wsap_watcher_poll(w, events, 64u);
    const struct wsap_watch_event *old_ev = find_event(events, n, SCRATCH_ROOT "/root/a.txt");
    const struct wsap_watch_event *new_ev = find_event(events, n, SCRATCH_ROOT "/root/b.txt");
    assert(old_ev && (old_ev->kind & WSAP_WATCH_MOVED));
    assert(new_ev && (new_ev->kind & WSAP_WATCH_MOVED) && (new_ev->kind & WSAP_WATCH_DELETED));

    /* Removing a watched subdirectory drops its watch cleanly. */
    assert(rename(SCRATCH_ROOT "/root/dyn", SCRATCH_ROOT "/other/dyn") == 0);
    n = wsap_watcher_poll(w, events, 64u);
    assert(find_event(events, n, SCRATCH_ROOT "/root/dyn") != NULL);
    write_file(SCRATCH_ROOT "/other/dyn/after.c", "// moved out\n");
    assert(wsap_watcher_poll(w, events, 64u) == 0u);

    /* Excess coalesced events stay queued when max_events is smaller than the batch. */
    write_file(SCRATCH_ROOT "/root/q1.txt", "1");
    write_file(SCRATCH_ROOT "/root/q2.txt", "2");
    n = wsap_watcher_poll(w, events, 1u);
    assert(n == 1u);
    size_t n2 = wsap_watcher_poll(w, events + 1, 1u);
    assert(n2 == 1u);
    assert(strcmp(events[0].path, events[1].path) != 0);

    /* Removing the root stops future events from that root. */
    wsap_watcher_remove_root(w, SCRATCH_ROOT "/root");
    write_file(SCRATCH_ROOT "/root/after_rm.txt", "ignored");
    assert(wsap_watcher_poll(w, events, 64u) == 0u);

    wsap_watcher_clear(w);
    wsap_watcher_destroy(w);
    wsap_watcher_destroy(NULL);
    assert(wsap_watcher_fd(NULL) == -1);
    assert(wsap_watcher_poll(NULL, events, 64u) == 0u);

    rm_rf(SCRATCH_ROOT);
}

int main(void)
{
#ifdef __linux__
    test_watcher_lifecycle_and_coalescing();
    printf("PASS: watcher tests\n");
#else
    assert(wsap_watcher_create() == NULL);
    printf("PASS: watcher stub tests\n");
#endif
    return 0;
}
