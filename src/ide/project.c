#ifdef __linux__
#define _GNU_SOURCE
#else
#define _XOPEN_SOURCE 700
#endif

#include "ide/project.h"
#include "ide/glob_internal.h"
#include "ide/proc_internal.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define WSAP_PROJECT_DEFAULT_MAX_FILES 100000u

typedef enum undo_op_kind {
    UNDO_CREATE_FILE = 0,
    UNDO_CREATE_DIR,
    UNDO_RENAME,
    UNDO_COPY,
} undo_op_kind;

typedef struct undo_record {
    undo_op_kind kind;
    char *src;
    char *dst;
    bool is_dir;
} undo_record;

typedef struct str_set {
    char **items;
    size_t count;
    size_t cap;
} str_set;

struct wsap_project {
    char **roots;
    size_t root_count;
    size_t root_cap;

    wsap_project_entry *entries;
    size_t entry_count;
    size_t entry_cap;

    str_set expanded;
    str_set marked;

    char *clipboard_path;
    bool clipboard_is_cut;

    undo_record *undo_stack;
    size_t undo_count;
    size_t undo_cap;

    undo_record *redo_stack;
    size_t redo_count;
    size_t redo_cap;
};

static char *dup_str_n(const char *s, size_t n)
{
    char *out = malloc(n + 1u);
    if (!out) {
        return NULL;
    }
    if (n > 0u) {
        memcpy(out, s, n);
    }
    out[n] = '\0';
    return out;
}

static char *dup_str(const char *s)
{
    return s ? dup_str_n(s, strlen(s)) : NULL;
}

static const char *path_basename(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash && slash[1] ? slash + 1 : path;
}

static char *path_dirname(const char *path)
{
    const char *slash = strrchr(path, '/');
    if (!slash) {
        return dup_str(".");
    }
    if (slash == path) {
        return dup_str("/");
    }
    return dup_str_n(path, (size_t)(slash - path));
}

static char *path_join(const char *dir, const char *name)
{
    size_t dlen = strlen(dir);
    while (dlen > 1u && dir[dlen - 1u] == '/') {
        dlen--;
    }
    size_t nlen = strlen(name);
    bool need_slash = !(dlen == 1u && dir[0] == '/');
    char *out = malloc(dlen + (need_slash ? 1u : 0u) + nlen + 1u);
    if (!out) {
        return NULL;
    }
    memcpy(out, dir, dlen);
    size_t pos = dlen;
    if (need_slash) {
        out[pos++] = '/';
    }
    memcpy(out + pos, name, nlen);
    out[pos + nlen] = '\0';
    return out;
}

static char *strip_trailing_slashes(const char *path)
{
    char *copy = dup_str(path);
    if (!copy) {
        return NULL;
    }
    size_t len = strlen(copy);
    while (len > 1u && copy[len - 1u] == '/') {
        copy[--len] = '\0';
    }
    return copy;
}

static bool path_exists(const char *path)
{
    struct stat st;
    return lstat(path, &st) == 0;
}

static bool path_is_dir(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

/* ---------- String set helpers ---------- */

static void set_clear(str_set *set)
{
    for (size_t i = 0u; i < set->count; i++) {
        free(set->items[i]);
    }
    free(set->items);
    memset(set, 0, sizeof(*set));
}

static bool set_contains(const str_set *set, const char *s)
{
    for (size_t i = 0u; i < set->count; i++) {
        if (strcmp(set->items[i], s) == 0) {
            return true;
        }
    }
    return false;
}

static bool set_add(str_set *set, const char *s)
{
    if (set_contains(set, s)) {
        return true;
    }
    if (set->count == set->cap) {
        size_t ncap = set->cap ? set->cap * 2u : 16u;
        char **ni = realloc(set->items, ncap * sizeof(*ni));
        if (!ni) {
            return false;
        }
        set->items = ni;
        set->cap = ncap;
    }
    char *copy = dup_str(s);
    if (!copy) {
        return false;
    }
    set->items[set->count++] = copy;
    return true;
}

static void set_remove(str_set *set, const char *s)
{
    for (size_t i = 0u; i < set->count; i++) {
        if (strcmp(set->items[i], s) == 0) {
            free(set->items[i]);
            if (i + 1u < set->count) {
                memmove(&set->items[i], &set->items[i + 1u],
                        (set->count - i - 1u) * sizeof(char *));
            }
            set->count--;
            return;
        }
    }
}

static void set_rename_prefix(str_set *set, const char *old_p, const char *new_p)
{
    size_t olen = strlen(old_p);
    for (size_t i = 0u; i < set->count; i++) {
        if (strcmp(set->items[i], old_p) == 0) {
            char *np = dup_str(new_p);
            if (np) {
                free(set->items[i]);
                set->items[i] = np;
            }
        } else if (new_p && strncmp(set->items[i], old_p, olen) == 0 &&
                   set->items[i][olen] == '/') {
            const char *rest = set->items[i] + olen;
            size_t nlen = strlen(new_p) + strlen(rest) + 1u;
            char *np = malloc(nlen);
            if (np) {
                snprintf(np, nlen, "%s%s", new_p, rest);
                free(set->items[i]);
                set->items[i] = np;
            }
        }
    }
}

/* ---------- Undo / redo stack helpers ---------- */

static void undo_free_record(undo_record *r)
{
    free(r->src);
    free(r->dst);
    r->src = NULL;
    r->dst = NULL;
}

static void undo_clear_stack(undo_record **stack, size_t *count, size_t *cap)
{
    for (size_t i = 0u; i < *count; i++) {
        undo_free_record(&(*stack)[i]);
    }
    free(*stack);
    *stack = NULL;
    *count = 0u;
    *cap = 0u;
}

static bool undo_push_raw(undo_record **stack, size_t *count, size_t *cap,
                          undo_op_kind kind, const char *src, const char *dst,
                          bool is_dir)
{
    if (*count == *cap) {
        size_t ncap = *cap ? *cap * 2u : 16u;
        undo_record *ns = realloc(*stack, ncap * sizeof(*ns));
        if (!ns) {
            return false;
        }
        *stack = ns;
        *cap = ncap;
    }
    undo_record *r = &(*stack)[*count];
    r->kind = kind;
    r->src = src ? dup_str(src) : NULL;
    r->dst = dst ? dup_str(dst) : NULL;
    r->is_dir = is_dir;
    if ((src && !r->src) || (dst && !r->dst)) {
        undo_free_record(r);
        return false;
    }
    (*count)++;
    return true;
}

static void record_undo(wsap_project *proj, undo_op_kind kind,
                        const char *src, const char *dst, bool is_dir)
{
    undo_clear_stack(&proj->redo_stack, &proj->redo_count, &proj->redo_cap);
    (void)undo_push_raw(&proj->undo_stack, &proj->undo_count, &proj->undo_cap,
                        kind, src, dst, is_dir);
}

/* ---------- Recursive filesystem helpers ---------- */

static bool mkdir_p(const char *path)
{
    char *copy = strip_trailing_slashes(path);
    if (!copy) {
        return false;
    }
    for (char *p = copy + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(copy, 0755) != 0 && errno != EEXIST) {
                free(copy);
                return false;
            }
            *p = '/';
        }
    }
    bool ok = (mkdir(copy, 0755) == 0 || errno == EEXIST);
    free(copy);
    return ok;
}

static bool remove_recursive(const char *path)
{
    struct stat st;
    if (lstat(path, &st) != 0) {
        return false;
    }
    if (!S_ISDIR(st.st_mode)) {
        return unlink(path) == 0;
    }
    DIR *dir = opendir(path);
    if (!dir) {
        return false;
    }
    bool ok = true;
    struct dirent *ent = NULL;
    while ((ent = readdir(dir)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        char *child = path_join(path, ent->d_name);
        if (!child || !remove_recursive(child)) {
            ok = false;
        }
        free(child);
    }
    closedir(dir);
    if (rmdir(path) != 0) {
        ok = false;
    }
    return ok;
}

static bool copy_file_raw(const char *src, const char *dst, mode_t mode)
{
    int in_fd = open(src, O_RDONLY | O_CLOEXEC);
    if (in_fd < 0) {
        return false;
    }
    int out_fd = open(dst, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, mode & 0777u);
    if (out_fd < 0) {
        close(in_fd);
        return false;
    }
    char buf[16384];
    bool ok = true;
    for (;;) {
        ssize_t n = read(in_fd, buf, sizeof(buf));
        if (n == 0) {
            break;
        }
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            ok = false;
            break;
        }
        ssize_t written = 0;
        while (written < n) {
            ssize_t w = write(out_fd, buf + written, (size_t)(n - written));
            if (w < 0) {
                if (errno == EINTR) {
                    continue;
                }
                ok = false;
                break;
            }
            if (w == 0) {
                ok = false;
                break;
            }
            written += w;
        }
        if (!ok) {
            break;
        }
    }
    if (close(out_fd) != 0) {
        ok = false;
    }
    close(in_fd);
    if (!ok) {
        unlink(dst);
    }
    return ok;
}

#define WSAP_PROJECT_MAX_COPY_DEPTH 64

static bool copy_recursive_depth(const char *src, const char *dst, int depth)
{
    if (depth > WSAP_PROJECT_MAX_COPY_DEPTH) {
        return false;
    }
    struct stat st;
    if (lstat(src, &st) != 0) {
        return false;
    }
    if (S_ISREG(st.st_mode)) {
        return copy_file_raw(src, dst, st.st_mode);
    }
    if (S_ISLNK(st.st_mode)) {
        char target[4096];
        ssize_t n = readlink(src, target, sizeof(target) - 1u);
        if (n < 0) {
            return false;
        }
        target[n] = '\0';
        return symlink(target, dst) == 0;
    }
    if (!S_ISDIR(st.st_mode)) {
        return false;
    }
    if (mkdir(dst, st.st_mode & 0777u) != 0) {
        return false;
    }
    DIR *dir = opendir(src);
    if (!dir) {
        return false;
    }
    bool ok = true;
    struct dirent *ent = NULL;
    while ((ent = readdir(dir)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        char *sc = path_join(src, ent->d_name);
        char *dc = path_join(dst, ent->d_name);
        if (!sc || !dc || !copy_recursive_depth(sc, dc, depth + 1)) {
            ok = false;
        }
        free(sc);
        free(dc);
        if (!ok) {
            break;
        }
    }
    closedir(dir);
    return ok;
}

static bool copy_recursive(const char *src, const char *dst)
{
    return copy_recursive_depth(src, dst, 0);
}

static bool path_is_same_or_descendant(const char *cand, const char *ancestor)
{
    char *cand_real = realpath(cand, NULL);
    char *anc_real = realpath(ancestor, NULL);
    if (!cand_real || !anc_real) {
        free(cand_real);
        free(anc_real);
        return false;
    }
    size_t alen = strlen(anc_real);
    bool inside = false;
    if (alen == 1u && anc_real[0] == '/') {
        inside = cand_real[0] == '/';
    } else if (strncmp(cand_real, anc_real, alen) == 0 &&
               (cand_real[alen] == '\0' || cand_real[alen] == '/')) {
        inside = true;
    }
    free(cand_real);
    free(anc_real);
    return inside;
}

static char *unique_copy_path(const char *src_path, const char *dest_dir)
{
    const char *base = path_basename(src_path);
    char *direct = path_join(dest_dir, base);
    if (!direct) {
        return NULL;
    }
    if (!path_exists(direct)) {
        return direct;
    }
    free(direct);

    bool is_dir = path_is_dir(src_path);
    const char *dot = is_dir ? NULL : strrchr(base, '.');
    size_t stem_len = (dot && dot != base) ? (size_t)(dot - base) : strlen(base);
    const char *ext = (dot && dot != base) ? dot : "";

    for (unsigned n = 1u; n < 10000u; n++) {
        char candidate_name[1024];
        if (n == 1u) {
            snprintf(candidate_name, sizeof(candidate_name), "%.*s copy%s",
                     (int)stem_len, base, ext);
        } else {
            snprintf(candidate_name, sizeof(candidate_name), "%.*s copy %u%s",
                     (int)stem_len, base, n, ext);
        }
        char *full = path_join(dest_dir, candidate_name);
        if (!full) {
            return NULL;
        }
        if (!path_exists(full)) {
            return full;
        }
        free(full);
    }
    return NULL;
}

/* ---------- Tree building ---------- */

static void free_entries(wsap_project *proj)
{
    for (size_t i = 0u; i < proj->entry_count; i++) {
        free(proj->entries[i].path);
        free(proj->entries[i].name);
    }
    free(proj->entries);
    proj->entries = NULL;
    proj->entry_count = 0u;
    proj->entry_cap = 0u;
}

static bool push_entry(wsap_project *proj, const char *path, const char *name,
                       uint32_t depth, bool is_dir, bool is_expanded,
                       size_t root_index)
{
    if (proj->entry_count == proj->entry_cap) {
        size_t ncap = proj->entry_cap ? proj->entry_cap * 2u : 64u;
        wsap_project_entry *ne = realloc(proj->entries, ncap * sizeof(*ne));
        if (!ne) {
            return false;
        }
        proj->entries = ne;
        proj->entry_cap = ncap;
    }
    wsap_project_entry *e = &proj->entries[proj->entry_count];
    e->path = dup_str(path);
    e->name = dup_str(name);
    if (!e->path || !e->name) {
        free(e->path);
        free(e->name);
        return false;
    }
    e->depth = depth;
    e->is_dir = is_dir;
    e->is_expanded = is_expanded;
    e->is_marked = set_contains(&proj->marked, path);
    e->root_index = root_index;
    proj->entry_count++;
    return true;
}

typedef struct dir_item {
    char *name;
    char *path;
    bool is_dir;
} dir_item;

static int cmp_dir_item(const void *a, const void *b)
{
    const dir_item *da = (const dir_item *)a;
    const dir_item *db = (const dir_item *)b;
    if (da->is_dir != db->is_dir) {
        return da->is_dir ? -1 : 1;
    }
    const char *sa = da->name;
    const char *sb = db->name;
    while (*sa && *sb) {
        int ca = tolower((unsigned char)*sa);
        int cb = tolower((unsigned char)*sb);
        if (ca != cb) {
            return ca - cb;
        }
        sa++;
        sb++;
    }
    if (*sa || *sb) {
        return *sa ? 1 : -1;
    }
    return strcmp(da->name, db->name);
}

static bool build_dir_rows(wsap_project *proj, const char *dir_path,
                           uint32_t depth, size_t root_index)
{
    DIR *dir = opendir(dir_path);
    if (!dir) {
        return true;
    }
    dir_item *items = NULL;
    size_t count = 0u;
    size_t cap = 0u;
    struct dirent *ent = NULL;
    while ((ent = readdir(dir)) != NULL) {
        const char *name = ent->d_name;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0 ||
            strcmp(name, ".git") == 0) {
            continue;
        }
        char *full = path_join(dir_path, name);
        if (!full) {
            continue;
        }
        struct stat st;
        if (lstat(full, &st) != 0) {
            free(full);
            continue;
        }
        if (count == cap) {
            size_t ncap = cap ? cap * 2u : 32u;
            dir_item *ni = realloc(items, ncap * sizeof(*ni));
            if (!ni) {
                free(full);
                break;
            }
            items = ni;
            cap = ncap;
        }
        items[count].name = dup_str(name);
        items[count].path = full;
        items[count].is_dir = S_ISDIR(st.st_mode);
        if (!items[count].name) {
            free(full);
            break;
        }
        count++;
    }
    closedir(dir);

    if (count > 1u) {
        qsort(items, count, sizeof(*items), cmp_dir_item);
    }

    bool ok = true;
    for (size_t i = 0u; i < count; i++) {
        bool exp = items[i].is_dir && set_contains(&proj->expanded, items[i].path);
        if (!push_entry(proj, items[i].path, items[i].name, depth,
                        items[i].is_dir, exp, root_index)) {
            ok = false;
            break;
        }
        if (exp && !build_dir_rows(proj, items[i].path, depth + 1u, root_index)) {
            ok = false;
            break;
        }
    }

    for (size_t i = 0u; i < count; i++) {
        free(items[i].name);
        free(items[i].path);
    }
    free(items);
    return ok;
}

/* ---------- Public project API ---------- */

wsap_project *wsap_project_create(void)
{
    return calloc(1u, sizeof(wsap_project));
}

void wsap_project_destroy(wsap_project *proj)
{
    if (!proj) {
        return;
    }
    for (size_t i = 0u; i < proj->root_count; i++) {
        free(proj->roots[i]);
    }
    free(proj->roots);
    free_entries(proj);
    set_clear(&proj->expanded);
    set_clear(&proj->marked);
    free(proj->clipboard_path);
    undo_clear_stack(&proj->undo_stack, &proj->undo_count, &proj->undo_cap);
    undo_clear_stack(&proj->redo_stack, &proj->redo_count, &proj->redo_cap);
    free(proj);
}

bool wsap_project_refresh(wsap_project *proj)
{
    if (!proj) {
        return false;
    }
    free_entries(proj);
    for (size_t r = 0u; r < proj->root_count; r++) {
        const char *rp = proj->roots[r];
        bool exp = set_contains(&proj->expanded, rp);
        if (!push_entry(proj, rp, path_basename(rp), 0u, true, exp, r)) {
            return false;
        }
        if (exp && !build_dir_rows(proj, rp, 1u, r)) {
            return false;
        }
    }
    return true;
}

bool wsap_project_add_root(wsap_project *proj, const char *path)
{
    if (!proj || !path || !path[0]) {
        return false;
    }
    char *norm = realpath(path, NULL);
    if (!norm || !path_is_dir(norm)) {
        free(norm);
        return false;
    }
    for (size_t i = 0u; i < proj->root_count; i++) {
        if (strcmp(proj->roots[i], norm) == 0) {
            free(norm);
            return true;
        }
    }
    if (proj->root_count == proj->root_cap) {
        size_t ncap = proj->root_cap ? proj->root_cap * 2u : 4u;
        char **nr = realloc(proj->roots, ncap * sizeof(*nr));
        if (!nr) {
            free(norm);
            return false;
        }
        proj->roots = nr;
        proj->root_cap = ncap;
    }
    proj->roots[proj->root_count++] = norm;
    set_add(&proj->expanded, norm);
    return wsap_project_refresh(proj);
}

bool wsap_project_remove_root(wsap_project *proj, size_t root_index)
{
    if (!proj || root_index >= proj->root_count) {
        return false;
    }
    free(proj->roots[root_index]);
    if (root_index + 1u < proj->root_count) {
        memmove(&proj->roots[root_index], &proj->roots[root_index + 1u],
                (proj->root_count - root_index - 1u) * sizeof(char *));
    }
    proj->root_count--;
    return wsap_project_refresh(proj);
}

size_t wsap_project_root_count(const wsap_project *proj)
{
    return proj ? proj->root_count : 0u;
}

const char *wsap_project_root_path(const wsap_project *proj, size_t root_index)
{
    if (!proj || root_index >= proj->root_count) {
        return NULL;
    }
    return proj->roots[root_index];
}

size_t wsap_project_entry_count(const wsap_project *proj)
{
    return proj ? proj->entry_count : 0u;
}

const wsap_project_entry *wsap_project_entry_get(const wsap_project *proj,
                                                 size_t index)
{
    if (!proj || index >= proj->entry_count) {
        return NULL;
    }
    return &proj->entries[index];
}

ptrdiff_t wsap_project_find_entry(const wsap_project *proj, const char *path)
{
    if (!proj || !path) {
        return -1;
    }
    for (size_t i = 0u; i < proj->entry_count; i++) {
        if (strcmp(proj->entries[i].path, path) == 0) {
            return (ptrdiff_t)i;
        }
    }
    return -1;
}

bool wsap_project_set_expanded(wsap_project *proj,
                               size_t entry_index,
                               bool expanded)
{
    if (!proj || entry_index >= proj->entry_count || !proj->entries[entry_index].is_dir) {
        return false;
    }
    if (expanded) {
        set_add(&proj->expanded, proj->entries[entry_index].path);
    } else {
        set_remove(&proj->expanded, proj->entries[entry_index].path);
    }
    return wsap_project_refresh(proj);
}

bool wsap_project_toggle_expanded(wsap_project *proj, size_t entry_index)
{
    if (!proj || entry_index >= proj->entry_count || !proj->entries[entry_index].is_dir) {
        return false;
    }
    return wsap_project_set_expanded(proj, entry_index,
                                     !proj->entries[entry_index].is_expanded);
}

static void expand_recursive(wsap_project *proj, const char *dir_path)
{
    set_add(&proj->expanded, dir_path);
    DIR *dir = opendir(dir_path);
    if (!dir) {
        return;
    }
    struct dirent *ent = NULL;
    while ((ent = readdir(dir)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0 ||
            strcmp(ent->d_name, ".git") == 0) {
            continue;
        }
        char *child = path_join(dir_path, ent->d_name);
        if (!child) {
            continue;
        }
        struct stat st;
        if (lstat(child, &st) == 0 && S_ISDIR(st.st_mode)) {
            expand_recursive(proj, child);
        }
        free(child);
    }
    closedir(dir);
}

bool wsap_project_expand_all(wsap_project *proj)
{
    if (!proj) {
        return false;
    }
    for (size_t i = 0u; i < proj->root_count; i++) {
        expand_recursive(proj, proj->roots[i]);
    }
    return wsap_project_refresh(proj);
}

bool wsap_project_collapse_all(wsap_project *proj)
{
    if (!proj) {
        return false;
    }
    set_clear(&proj->expanded);
    return wsap_project_refresh(proj);
}

bool wsap_project_toggle_mark(wsap_project *proj, size_t entry_index)
{
    if (!proj || entry_index >= proj->entry_count) {
        return false;
    }
    const char *p = proj->entries[entry_index].path;
    if (set_contains(&proj->marked, p)) {
        set_remove(&proj->marked, p);
        proj->entries[entry_index].is_marked = false;
    } else {
        if (!set_add(&proj->marked, p)) {
            return false;
        }
        proj->entries[entry_index].is_marked = true;
    }
    return true;
}

void wsap_project_clear_marks(wsap_project *proj)
{
    if (!proj) {
        return;
    }
    set_clear(&proj->marked);
    for (size_t i = 0u; i < proj->entry_count; i++) {
        proj->entries[i].is_marked = false;
    }
}

size_t wsap_project_marked_count(const wsap_project *proj)
{
    return proj ? proj->marked.count : 0u;
}

bool wsap_project_get_compare_pair(const wsap_project *proj,
                                   const char **out_first,
                                   const char **out_second)
{
    if (!proj || proj->marked.count != 2u) {
        return false;
    }
    if (out_first) {
        *out_first = proj->marked.items[0];
    }
    if (out_second) {
        *out_second = proj->marked.items[1];
    }
    return true;
}

/* ---------- Filesystem operations & undo/redo ---------- */

bool wsap_project_new_file(wsap_project *proj, const char *path)
{
    if (!proj || !path || !path[0]) {
        return false;
    }
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) {
        return false;
    }
    close(fd);
    record_undo(proj, UNDO_CREATE_FILE, NULL, path, false);
    return wsap_project_refresh(proj);
}

bool wsap_project_new_dir(wsap_project *proj, const char *path)
{
    if (!proj || !path || !path[0]) {
        return false;
    }
    if (mkdir(path, 0755) != 0) {
        return false;
    }
    record_undo(proj, UNDO_CREATE_DIR, NULL, path, true);
    return wsap_project_refresh(proj);
}

bool wsap_project_rename(wsap_project *proj,
                         const char *old_path,
                         const char *new_path)
{
    if (!proj || !old_path || !new_path || !old_path[0] || !new_path[0]) {
        return false;
    }
    if (path_exists(new_path)) {
        return false;
    }
    bool is_dir = path_is_dir(old_path);
    if (rename(old_path, new_path) != 0) {
        return false;
    }
    set_rename_prefix(&proj->expanded, old_path, new_path);
    set_rename_prefix(&proj->marked, old_path, new_path);
    record_undo(proj, UNDO_RENAME, old_path, new_path, is_dir);
    return wsap_project_refresh(proj);
}

bool wsap_project_duplicate(wsap_project *proj,
                            const char *src_path,
                            char **out_dst_path)
{
    if (!proj || !src_path || !path_exists(src_path)) {
        return false;
    }
    char *dir = path_dirname(src_path);
    if (!dir) {
        return false;
    }
    char *dst = unique_copy_path(src_path, dir);
    free(dir);
    if (!dst) {
        return false;
    }
    bool is_dir = path_is_dir(src_path);
    if (!copy_recursive(src_path, dst)) {
        free(dst);
        return false;
    }
    record_undo(proj, UNDO_COPY, src_path, dst, is_dir);
    bool ok = wsap_project_refresh(proj);
    if (out_dst_path) {
        *out_dst_path = dst;
    } else {
        free(dst);
    }
    return ok;
}

bool wsap_project_delete_permanent(wsap_project *proj, const char *path)
{
    if (!proj || !path || !path[0]) {
        return false;
    }
    if (!remove_recursive(path)) {
        return false;
    }
    set_remove(&proj->expanded, path);
    set_remove(&proj->marked, path);
    return wsap_project_refresh(proj);
}

static char *xdg_trash_root(void)
{
    const char *xdg = getenv("XDG_DATA_HOME");
    if (xdg && xdg[0]) {
        char *clean = strip_trailing_slashes(xdg);
        if (!clean) {
            return NULL;
        }
        char *out = path_join(clean, "Trash");
        free(clean);
        return out;
    }
    const char *home = getenv("HOME");
    if (!home || !home[0]) {
        return NULL;
    }
    char *clean = strip_trailing_slashes(home);
    if (!clean) {
        return NULL;
    }
    size_t len = strlen(clean) + sizeof("/.local/share/Trash");
    char *out = malloc(len);
    if (out) {
        snprintf(out, len, "%s/.local/share/Trash", clean);
    }
    free(clean);
    return out;
}

static char *percent_encode_path(const char *path)
{
    size_t len = strlen(path);
    if (len > (SIZE_MAX - 1u) / 3u) {
        return NULL;
    }
    char *out = malloc(len * 3u + 1u);
    if (!out) {
        return NULL;
    }
    static const char HEX[] = "0123456789ABCDEF";
    size_t pos = 0u;
    for (size_t i = 0u; i < len; i++) {
        unsigned char c = (unsigned char)path[i];
        if (isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') {
            out[pos++] = (char)c;
        } else {
            out[pos++] = '%';
            out[pos++] = HEX[c >> 4];
            out[pos++] = HEX[c & 0x0Fu];
        }
    }
    out[pos] = '\0';
    return out;
}

bool wsap_project_trash(wsap_project *proj, const char *path)
{
    if (!proj || !path || !path[0] || !path_exists(path)) {
        return false;
    }
    char *abs_path = realpath(path, NULL);
    if (!abs_path) {
        return false;
    }
    char *trash = xdg_trash_root();
    if (!trash) {
        free(abs_path);
        return false;
    }
    char *files_dir = path_join(trash, "files");
    char *info_dir = path_join(trash, "info");
    free(trash);
    if (!files_dir || !info_dir || !mkdir_p(files_dir) || !mkdir_p(info_dir)) {
        free(files_dir);
        free(info_dir);
        free(abs_path);
        return false;
    }

    const char *base = path_basename(abs_path);
    char *dest_name = dup_str(base);
    char *dest_file = dest_name ? path_join(files_dir, dest_name) : NULL;
    for (unsigned n = 2u; dest_file && path_exists(dest_file) && n < 10000u; n++) {
        free(dest_name);
        free(dest_file);
        char buf[1024];
        snprintf(buf, sizeof(buf), "%s.%u", base, n);
        dest_name = dup_str(buf);
        dest_file = dest_name ? path_join(files_dir, dest_name) : NULL;
    }
    free(files_dir);
    if (!dest_name || !dest_file || path_exists(dest_file)) {
        free(dest_name);
        free(dest_file);
        free(info_dir);
        free(abs_path);
        return false;
    }

    size_t iname_len = strlen(dest_name) + sizeof(".trashinfo");
    char *info_name = malloc(iname_len);
    char *info_path = NULL;
    if (info_name) {
        snprintf(info_name, iname_len, "%s.trashinfo", dest_name);
        info_path = path_join(info_dir, info_name);
    }
    free(info_name);
    free(info_dir);
    free(dest_name);
    if (!info_path) {
        free(dest_file);
        free(abs_path);
        return false;
    }

    char *enc = percent_encode_path(abs_path);
    time_t now = time(NULL);
    struct tm tm_buf;
    char ts[32];
    if (localtime_r(&now, &tm_buf)) {
        strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%S", &tm_buf);
    } else {
        snprintf(ts, sizeof(ts), "1970-01-01T00:00:00");
    }

    FILE *fp = enc ? fopen(info_path, "wb") : NULL;
    bool info_ok = false;
    if (fp) {
        int written = fprintf(fp, "[Trash Info]\nPath=%s\nDeletionDate=%s\n", enc, ts);
        info_ok = (written > 0 && fclose(fp) == 0);
    }
    free(enc);
    if (!info_ok) {
        unlink(info_path);
        free(info_path);
        free(dest_file);
        free(abs_path);
        return false;
    }

    bool moved = (rename(abs_path, dest_file) == 0);
    if (!moved && errno == EXDEV) {
        if (copy_recursive(abs_path, dest_file) && remove_recursive(abs_path)) {
            moved = true;
        } else {
            remove_recursive(dest_file);
        }
    }
    if (!moved) {
        unlink(info_path);
        free(info_path);
        free(dest_file);
        free(abs_path);
        return false;
    }

    set_remove(&proj->expanded, path);
    set_remove(&proj->marked, path);
    set_remove(&proj->expanded, abs_path);
    set_remove(&proj->marked, abs_path);
    free(info_path);
    free(dest_file);
    free(abs_path);
    return wsap_project_refresh(proj);
}

bool wsap_project_clipboard_cut(wsap_project *proj, const char *path)
{
    if (!proj || !path || !path[0]) {
        return false;
    }
    char *copy = dup_str(path);
    if (!copy) {
        return false;
    }
    free(proj->clipboard_path);
    proj->clipboard_path = copy;
    proj->clipboard_is_cut = true;
    return true;
}

bool wsap_project_clipboard_copy(wsap_project *proj, const char *path)
{
    if (!proj || !path || !path[0]) {
        return false;
    }
    char *copy = dup_str(path);
    if (!copy) {
        return false;
    }
    free(proj->clipboard_path);
    proj->clipboard_path = copy;
    proj->clipboard_is_cut = false;
    return true;
}

bool wsap_project_clipboard_paste(wsap_project *proj,
                                  const char *dest_dir,
                                  char **out_dst_path)
{
    if (!proj || !proj->clipboard_path || !dest_dir || !path_is_dir(dest_dir)) {
        return false;
    }
    const char *src = proj->clipboard_path;
    if (!path_exists(src)) {
        return false;
    }
    bool is_dir = path_is_dir(src);
    if (is_dir && path_is_same_or_descendant(dest_dir, src)) {
        return false;
    }
    char *dst = NULL;
    if (proj->clipboard_is_cut) {
        dst = path_join(dest_dir, path_basename(src));
        if (!dst || path_exists(dst)) {
            free(dst);
            return false;
        }
        if (rename(src, dst) != 0) {
            if (errno == EXDEV && copy_recursive(src, dst) && remove_recursive(src)) {
                /* Cross-device move completed via copy and delete. */
            } else {
                remove_recursive(dst);
                free(dst);
                return false;
            }
        }
        set_rename_prefix(&proj->expanded, src, dst);
        set_rename_prefix(&proj->marked, src, dst);
        record_undo(proj, UNDO_RENAME, src, dst, is_dir);
        free(proj->clipboard_path);
        proj->clipboard_path = NULL;
        proj->clipboard_is_cut = false;
    } else {
        dst = unique_copy_path(src, dest_dir);
        if (!dst || !copy_recursive(src, dst)) {
            free(dst);
            return false;
        }
        record_undo(proj, UNDO_COPY, src, dst, is_dir);
    }

    bool ok = wsap_project_refresh(proj);
    if (out_dst_path) {
        *out_dst_path = dst;
    } else {
        free(dst);
    }
    return ok;
}

bool wsap_project_can_undo(const wsap_project *proj)
{
    return proj && proj->undo_count > 0u;
}

bool wsap_project_can_redo(const wsap_project *proj)
{
    return proj && proj->redo_count > 0u;
}

bool wsap_project_undo(wsap_project *proj)
{
    if (!proj || proj->undo_count == 0u) {
        return false;
    }
    undo_record rec = proj->undo_stack[--proj->undo_count];
    bool ok = false;
    switch (rec.kind) {
    case UNDO_CREATE_FILE:
    case UNDO_CREATE_DIR:
    case UNDO_COPY:
        ok = remove_recursive(rec.dst);
        if (ok) {
            set_remove(&proj->expanded, rec.dst);
            set_remove(&proj->marked, rec.dst);
        }
        break;
    case UNDO_RENAME:
        if (!path_exists(rec.src) && rename(rec.dst, rec.src) == 0) {
            set_rename_prefix(&proj->expanded, rec.dst, rec.src);
            set_rename_prefix(&proj->marked, rec.dst, rec.src);
            ok = true;
        }
        break;
    }
    if (ok) {
        (void)undo_push_raw(&proj->redo_stack, &proj->redo_count, &proj->redo_cap,
                            rec.kind, rec.src, rec.dst, rec.is_dir);
        undo_free_record(&rec);
        return wsap_project_refresh(proj);
    }
    proj->undo_stack[proj->undo_count++] = rec;
    return false;
}

bool wsap_project_redo(wsap_project *proj)
{
    if (!proj || proj->redo_count == 0u) {
        return false;
    }
    undo_record rec = proj->redo_stack[--proj->redo_count];
    bool ok = false;
    switch (rec.kind) {
    case UNDO_CREATE_FILE: {
        int fd = open(rec.dst, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
        if (fd >= 0) {
            close(fd);
            ok = true;
        }
        break;
    }
    case UNDO_CREATE_DIR:
        ok = (mkdir(rec.dst, 0755) == 0);
        break;
    case UNDO_COPY:
        if (!path_exists(rec.dst)) {
            ok = copy_recursive(rec.src, rec.dst);
        }
        break;
    case UNDO_RENAME:
        if (!path_exists(rec.dst) && rename(rec.src, rec.dst) == 0) {
            set_rename_prefix(&proj->expanded, rec.src, rec.dst);
            set_rename_prefix(&proj->marked, rec.src, rec.dst);
            ok = true;
        }
        break;
    }
    if (ok) {
        (void)undo_push_raw(&proj->undo_stack, &proj->undo_count, &proj->undo_cap,
                            rec.kind, rec.src, rec.dst, rec.is_dir);
        undo_free_record(&rec);
        return wsap_project_refresh(proj);
    }
    proj->redo_stack[proj->redo_count++] = rec;
    return false;
}

/* ---------- Recursive file listing with .gitignore ---------- */

typedef struct gi_rule {
    char *pattern;
    size_t base_len;
    bool negated;
    bool dir_only;
    bool anchored;
} gi_rule;

typedef struct gi_list {
    gi_rule *rules;
    size_t count;
    size_t cap;
} gi_list;

static bool gi_glob(const char *pat, const char *str)
{
    return wsap_ide_gitignore_glob(pat, str);
}

static void gi_load(gi_list *list, const char *dir_path, size_t root_len)
{
    char *p = path_join(dir_path, ".gitignore");
    if (!p) {
        return;
    }
    FILE *fp = fopen(p, "rb");
    free(p);
    if (!fp) {
        return;
    }
    size_t dlen = strlen(dir_path);
    size_t base_len = dlen > root_len ? dlen - root_len : 0u;
    char line[1024];
    while (fgets(line, sizeof(line), fp)) {
        size_t len = strlen(line);
        while (len > 0u && (line[len - 1u] == '\n' || line[len - 1u] == '\r')) {
            line[--len] = '\0';
        }
        if (len == 0u || line[0] == '#') {
            continue;
        }
        char *pat = line;
        bool negated = false;
        bool dir_only = false;
        bool anchored = false;
        if (pat[0] == '!') {
            negated = true;
            pat++;
            len--;
        }
        if (len == 0u) {
            continue;
        }
        if (pat[len - 1u] == '/') {
            dir_only = true;
            pat[--len] = '\0';
        }
        if (len == 0u) {
            continue;
        }
        if (pat[0] == '/') {
            anchored = true;
            pat++;
        } else if (strchr(pat, '/')) {
            anchored = true;
        }
        if (list->count == list->cap) {
            size_t ncap = list->cap ? list->cap * 2u : 16u;
            gi_rule *nr = realloc(list->rules, ncap * sizeof(*nr));
            if (!nr) {
                break;
            }
            list->rules = nr;
            list->cap = ncap;
        }
        gi_rule *r = &list->rules[list->count];
        r->pattern = dup_str(pat);
        if (!r->pattern) {
            break;
        }
        r->base_len = base_len;
        r->negated = negated;
        r->dir_only = dir_only;
        r->anchored = anchored;
        list->count++;
    }
    fclose(fp);
}

static bool gi_ignored(const gi_list *list, const char *rel, const char *name, bool is_dir)
{
    bool ignored = false;
    for (size_t i = 0u; i < list->count; i++) {
        const gi_rule *r = &list->rules[i];
        if (r->dir_only && !is_dir) {
            continue;
        }
        const char *sub = rel;
        if (r->base_len > 0u) {
            if (strlen(rel) <= r->base_len) {
                continue;
            }
            sub = rel + r->base_len;
            if (*sub == '/') {
                sub++;
            }
        }
        bool hit = r->anchored ? gi_glob(r->pattern, sub)
                               : (gi_glob(r->pattern, name) || gi_glob(r->pattern, sub));
        if (hit) {
            ignored = !r->negated;
        }
    }
    return ignored;
}

typedef struct list_ctx {
    size_t root_len;
    bool include_ignored;
    size_t max_files;
    gi_list gi;
    char **paths;
    size_t count;
    size_t cap;
} list_ctx;

static void list_walk(list_ctx *ctx, const char *dir_path)
{
    if (ctx->count >= ctx->max_files) {
        return;
    }
    size_t saved = ctx->gi.count;
    if (!ctx->include_ignored) {
        gi_load(&ctx->gi, dir_path, ctx->root_len);
    }
    DIR *dir = opendir(dir_path);
    if (!dir) {
        while (ctx->gi.count > saved) {
            free(ctx->gi.rules[--ctx->gi.count].pattern);
        }
        return;
    }
    struct dirent *ent = NULL;
    while ((ent = readdir(dir)) != NULL && ctx->count < ctx->max_files) {
        const char *name = ent->d_name;
        if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0 ||
            strcmp(name, ".git") == 0) {
            continue;
        }
        char *full = path_join(dir_path, name);
        if (!full) {
            break;
        }
        struct stat st;
        if (lstat(full, &st) != 0) {
            free(full);
            continue;
        }
        bool is_dir = S_ISDIR(st.st_mode);
        bool is_reg = S_ISREG(st.st_mode);
        if (!is_dir && !is_reg) {
            free(full);
            continue;
        }
        const char *rel = full + ctx->root_len;
        if (*rel == '/') {
            rel++;
        }
        if (!ctx->include_ignored && gi_ignored(&ctx->gi, rel, name, is_dir)) {
            free(full);
            continue;
        }
        if (is_dir) {
            list_walk(ctx, full);
            free(full);
        } else {
            if (ctx->count == ctx->cap) {
                size_t ncap = ctx->cap ? ctx->cap * 2u : 64u;
                char **np = realloc(ctx->paths, ncap * sizeof(*np));
                if (!np) {
                    free(full);
                    break;
                }
                ctx->paths = np;
                ctx->cap = ncap;
            }
            ctx->paths[ctx->count++] = full;
        }
    }
    closedir(dir);
    while (ctx->gi.count > saved) {
        free(ctx->gi.rules[--ctx->gi.count].pattern);
    }
}

bool wsap_project_list_files(const wsap_project *proj,
                             bool include_ignored,
                             size_t max_files,
                             char ***out_paths,
                             size_t *out_count)
{
    if (!proj || !out_paths || !out_count) {
        return false;
    }
    *out_paths = NULL;
    *out_count = 0u;
    list_ctx ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.include_ignored = include_ignored;
    ctx.max_files = max_files == 0u ? WSAP_PROJECT_DEFAULT_MAX_FILES : max_files;

    for (size_t i = 0u; i < proj->root_count && ctx.count < ctx.max_files; i++) {
        ctx.root_len = strlen(proj->roots[i]);
        list_walk(&ctx, proj->roots[i]);
        for (size_t g = 0u; g < ctx.gi.count; g++) {
            free(ctx.gi.rules[g].pattern);
        }
        free(ctx.gi.rules);
        ctx.gi.rules = NULL;
        ctx.gi.count = 0u;
        ctx.gi.cap = 0u;
    }

    *out_paths = ctx.paths;
    *out_count = ctx.count;
    return true;
}

void wsap_project_free_file_list(char **paths, size_t count)
{
    if (!paths) {
        return;
    }
    for (size_t i = 0u; i < count; i++) {
        free(paths[i]);
    }
    free(paths);
}

/* ---------- Safe external open helpers (no shell) ---------- */

static bool spawn_detached_exec(char *const argv[])
{
    int err_pipe[2] = { -1, -1 };
    if (!wsap_ide_pipe_cloexec(err_pipe)) {
        return false;
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(err_pipe[0]);
        close(err_pipe[1]);
        return false;
    }
    if (pid == 0) {
        close(err_pipe[0]);
        if (!wsap_ide_move_fd_above_stdio(&err_pipe[1])) {
            _exit(127);
        }
        pid_t grand = fork();
        if (grand < 0) {
            int err = errno;
            ssize_t ignored = write(err_pipe[1], &err, sizeof(err));
            (void)ignored;
            _exit(127);
        }
        if (grand > 0) {
            _exit(0);
        }
        /* The new process must outlive the terminal that started the editor. */
        (void)setsid();
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            if (devnull != STDIN_FILENO) {
                (void)wsap_ide_dup2_retry(devnull, STDIN_FILENO);
            }
            if (devnull != STDOUT_FILENO) {
                (void)wsap_ide_dup2_retry(devnull, STDOUT_FILENO);
            }
            if (devnull != STDERR_FILENO) {
                (void)wsap_ide_dup2_retry(devnull, STDERR_FILENO);
            }
            if (devnull > STDERR_FILENO) {
                close(devnull);
            }
        }
        execvp(argv[0], argv);
        int err = errno;
        ssize_t ignored = write(err_pipe[1], &err, sizeof(err));
        (void)ignored;
        _exit(127);
    }

    close(err_pipe[1]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    int child_err = 0;
    ssize_t n;
    do {
        n = read(err_pipe[0], &child_err, sizeof(child_err));
    } while (n < 0 && errno == EINTR);
    close(err_pipe[0]);
    return n == 0;
}

static bool open_with_system(const char *target)
{
#if defined(__APPLE__)
    char *argv[] = { "open", (char *)(uintptr_t)target, NULL };
#else
    char *argv[] = { "xdg-open", (char *)(uintptr_t)target, NULL };
#endif
    return spawn_detached_exec(argv);
}

bool wsap_project_open_with_system(const char *path)
{
    return path && path[0] && path_exists(path) && open_with_system(path);
}

bool wsap_project_open_url(const char *url)
{
    if (!url) {
        return false;
    }
    bool allowed = strncmp(url, "http://", 7) == 0 || strncmp(url, "https://", 8) == 0;
#if !defined(__APPLE__)
    /* open(1) on macOS would run an application that a link points to. */
    allowed = allowed || strncmp(url, "file://", 7) == 0;
#endif
    return allowed && open_with_system(url);
}

bool wsap_project_reveal_in_file_manager(const char *path)
{
    if (!path || !path[0] || !path_exists(path)) {
        return false;
    }
#if defined(__APPLE__)
    char *argv[] = { "open", "-R", (char *)(uintptr_t)path, NULL };
    return spawn_detached_exec(argv);
#else
    char *target = path_is_dir(path) ? dup_str(path) : path_dirname(path);
    if (!target) {
        return false;
    }
    char *argv[] = { "xdg-open", target, NULL };
    bool ok = spawn_detached_exec(argv);
    free(target);
    return ok;
#endif
}
