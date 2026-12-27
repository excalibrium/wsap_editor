#define _XOPEN_SOURCE 700

#include "ide/icon_pack.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <yyjson.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#define WSAP_ICON_MAX_JSON_BYTES (32u * 1024u * 1024u)
#define WSAP_ICON_MAX_CMD_BYTES  (16u * 1024u * 1024u)
#define WSAP_ICON_MAX_API_BYTES  (2u * 1024u * 1024u)
#define WSAP_ICON_MAX_COPY_DEPTH 32
#define WSAP_ICON_MSG_CAP        512u
#define WSAP_ICON_SLUG_MAX       96u

typedef struct str_kv_entry {
    char *key;
    char *val;
    size_t seq;
} str_kv_entry;

typedef struct map_builder {
    str_kv_entry *items;
    size_t count;
    size_t cap;
    size_t next_seq;
} map_builder;

typedef struct map_entry {
    char *key;
    char *val;
} map_entry;

typedef struct icon_map {
    map_entry *exact;
    size_t exact_count;
    map_entry *ci;
    size_t ci_count;
} icon_map;

struct wsap_icon_pack {
    char *name;
    char **paths;
    size_t path_count;
    size_t path_cap;
    icon_map file_names;
    icon_map file_extensions;
    icon_map lang_ids;
    icon_map folder_names;
    icon_map folder_names_expanded;
    char *default_file;
    char *default_folder;
    char *default_folder_expanded;
};

struct wsap_icon_install_job {
    pthread_t thread;
    bool thread_started;
    pthread_mutex_t mu;
    bool done;
    bool ok;
    char msg[WSAP_ICON_MSG_CAP];
    char theme_json[PATH_MAX];
    char *spec;
    char *dest_root;
};

typedef struct info_vec {
    wsap_icon_pack_info *items;
    size_t count;
    size_t cap;
} info_vec;

typedef struct str_vec {
    char **items;
    size_t count;
    size_t cap;
} str_vec;

static _Atomic unsigned long g_stage_seq = 1u;

/* ---- String and path helpers ---- */

static unsigned char ascii_tolower_byte(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') {
        return (unsigned char)(c + ('a' - 'A'));
    }
    return c;
}

static bool ascii_streq_ci(const char *a, const char *b)
{
    if (!a || !b) {
        return false;
    }
    while (*a && *b) {
        if (ascii_tolower_byte((unsigned char)*a) != ascii_tolower_byte((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static int ascii_strcmp_ci(const char *a, const char *b)
{
    while (*a && *b) {
        unsigned char ca = ascii_tolower_byte((unsigned char)*a);
        unsigned char cb = ascii_tolower_byte((unsigned char)*b);
        if (ca != cb) {
            return (int)ca - (int)cb;
        }
        a++;
        b++;
    }
    return (int)ascii_tolower_byte((unsigned char)*a) -
           (int)ascii_tolower_byte((unsigned char)*b);
}

static bool ascii_ends_with_ci(const char *s, const char *suffix)
{
    size_t slen = strlen(s);
    size_t suflen = strlen(suffix);
    if (suflen > slen) {
        return false;
    }
    return ascii_streq_ci(s + (slen - suflen), suffix);
}

static char *dup_strn(const char *s, size_t n)
{
    if (!s) {
        return NULL;
    }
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
    if (!s) {
        return NULL;
    }
    return dup_strn(s, strlen(s));
}

static char *dup_lower_ascii(const char *s)
{
    if (!s) {
        return NULL;
    }
    size_t n = strlen(s);
    char *out = malloc(n + 1u);
    if (!out) {
        return NULL;
    }
    for (size_t i = 0u; i < n; i++) {
        out[i] = (char)ascii_tolower_byte((unsigned char)s[i]);
    }
    out[n] = '\0';
    return out;
}

static char *trim_ascii(const char *s)
{
    if (!s) {
        return NULL;
    }
    while (*s && isspace((unsigned char)*s)) {
        s++;
    }
    size_t len = strlen(s);
    while (len > 0u && isspace((unsigned char)s[len - 1u])) {
        len--;
    }
    return dup_strn(s, len);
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

static char *path_join(const char *a, const char *b)
{
    if (!a || !b) {
        return NULL;
    }
    size_t alen = strlen(a);
    while (alen > 1u && a[alen - 1u] == '/') {
        alen--;
    }
    while (*b == '/') {
        b++;
    }
    size_t blen = strlen(b);
    bool need_slash = (alen > 0u && a[alen - 1u] != '/');
    size_t total = alen + (need_slash ? 1u : 0u) + blen + 1u;
    char *out = malloc(total);
    if (!out) {
        return NULL;
    }
    memcpy(out, a, alen);
    size_t pos = alen;
    if (need_slash) {
        out[pos++] = '/';
    }
    memcpy(out + pos, b, blen);
    out[pos + blen] = '\0';
    return out;
}

static char *path_dirname(const char *path)
{
    if (!path || !path[0]) {
        return NULL;
    }
    size_t len = strlen(path);
    while (len > 1u && path[len - 1u] == '/') {
        len--;
    }
    const char *slash = NULL;
    for (size_t i = 0u; i < len; i++) {
        if (path[i] == '/') {
            slash = path + i;
        }
    }
    if (!slash) {
        return dup_str(".");
    }
    if (slash == path) {
        return dup_str("/");
    }
    return dup_strn(path, (size_t)(slash - path));
}

static const char *path_basename_ptr(const char *path)
{
    if (!path || !path[0]) {
        return "";
    }
    const char *slash = strrchr(path, '/');
    return slash ? (slash + 1) : path;
}

static char *path_basename_dup(const char *path)
{
    if (!path || !path[0]) {
        return NULL;
    }
    size_t len = strlen(path);
    while (len > 1u && path[len - 1u] == '/') {
        len--;
    }
    if (len == 1u && path[0] == '/') {
        return dup_str("/");
    }
    size_t start = len;
    while (start > 0u && path[start - 1u] != '/') {
        start--;
    }
    return dup_strn(path + start, len - start);
}

static char *path_stem_dup(const char *path)
{
    char *base = path_basename_dup(path);
    if (!base) {
        return NULL;
    }
    char *dot = strrchr(base, '.');
    if (dot && dot != base) {
        *dot = '\0';
    }
    return base;
}

static bool is_dir(const char *path)
{
    struct stat st;
    return path && path[0] && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static bool is_regular_file(const char *path)
{
    struct stat st;
    return path && path[0] && stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static bool ensure_dir_p(const char *path)
{
    if (!path || !path[0]) {
        return false;
    }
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
    if (mkdir(copy, 0755) != 0 && errno != EEXIST) {
        free(copy);
        return false;
    }
    bool ok = is_dir(copy);
    free(copy);
    return ok;
}

static bool is_path_within(const char *root_real, const char *cand_real)
{
    if (!root_real || !cand_real) {
        return false;
    }
    size_t rlen = strlen(root_real);
    if (rlen == 1u && root_real[0] == '/') {
        return cand_real[0] == '/';
    }
    if (strncmp(cand_real, root_real, rlen) != 0) {
        return false;
    }
    return cand_real[rlen] == '\0' || cand_real[rlen] == '/';
}

static bool has_parent_segment(const char *rel)
{
    const char *p = rel;
    while (*p) {
        while (*p == '/' || *p == '\\') {
            p++;
        }
        const char *start = p;
        while (*p && *p != '/' && *p != '\\') {
            p++;
        }
        size_t len = (size_t)(p - start);
        if (len == 2u && start[0] == '.' && start[1] == '.') {
            return true;
        }
    }
    return false;
}

/* Validates a relative asset path from JSON and confirms the resolved target
 * is an existing regular file contained within pack_root_real. */
static char *resolve_safe_file(const char *base_dir,
                               const char *pack_root_real,
                               const char *rel_path)
{
    if (!base_dir || !pack_root_real || !rel_path || !rel_path[0]) {
        return NULL;
    }
    if (rel_path[0] == '/' || strchr(rel_path, '\\') != NULL) {
        return NULL;
    }
    char *joined = path_join(base_dir, rel_path);
    if (!joined) {
        return NULL;
    }
    char *resolved = realpath(joined, NULL);
    free(joined);
    if (!resolved) {
        return NULL;
    }
    if (!is_path_within(pack_root_real, resolved) || !is_regular_file(resolved)) {
        free(resolved);
        return NULL;
    }
    return resolved;
}

static void str_vec_free(str_vec *v)
{
    for (size_t i = 0u; i < v->count; i++) {
        free(v->items[i]);
    }
    free(v->items);
    v->items = NULL;
    v->count = 0u;
    v->cap = 0u;
}

static bool str_vec_push(str_vec *v, char *owned)
{
    if (!owned) {
        return false;
    }
    if (v->count == v->cap) {
        size_t ncap = v->cap ? (v->cap * 2u) : 16u;
        char **next = realloc(v->items, ncap * sizeof(*next));
        if (!next) {
            free(owned);
            return false;
        }
        v->items = next;
        v->cap = ncap;
    }
    v->items[v->count++] = owned;
    return true;
}

static int cmp_str_ptr(const void *a, const void *b)
{
    const char *const *sa = a;
    const char *const *sb = b;
    return strcmp(*sa, *sb);
}

static bool rm_rf_inner(const char *path, int depth)
{
    if (!path || !path[0] || strcmp(path, "/") == 0 || depth > WSAP_ICON_MAX_COPY_DEPTH) {
        return false;
    }
    struct stat st;
    if (lstat(path, &st) != 0) {
        return errno == ENOENT;
    }
    if (!S_ISDIR(st.st_mode)) {
        return unlink(path) == 0;
    }
    DIR *d = opendir(path);
    if (!d) {
        return false;
    }
    bool ok = true;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        char *child = path_join(path, ent->d_name);
        if (!child || !rm_rf_inner(child, depth + 1)) {
            ok = false;
        }
        free(child);
    }
    closedir(d);
    if (rmdir(path) != 0) {
        ok = false;
    }
    return ok;
}

static bool rm_rf(const char *path)
{
    return rm_rf_inner(path, 0);
}

static bool copy_file_contents(const char *src, const char *dst, mode_t mode)
{
    int in_fd = open(src, O_RDONLY);
    if (in_fd < 0) {
        return false;
    }
    mode_t safe_mode = (mode & 0111) ? 0755 : 0644;
    int out_fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC, safe_mode);
    if (out_fd < 0) {
        close(in_fd);
        return false;
    }
    char buf[32768];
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
        size_t off = 0u;
        while (off < (size_t)n) {
            ssize_t w = write(out_fd, buf + off, (size_t)n - off);
            if (w < 0) {
                if (errno == EINTR) {
                    continue;
                }
                ok = false;
                break;
            }
            off += (size_t)w;
        }
        if (!ok) {
            break;
        }
    }
    if (close(out_fd) != 0) {
        ok = false;
    }
    close(in_fd);
    return ok;
}

static bool copy_tree_safe(const char *src_root_real,
                           const char *src_dir,
                           const char *dst_dir,
                           int depth,
                           char *err,
                           size_t err_cap)
{
    if (depth > WSAP_ICON_MAX_COPY_DEPTH) {
        snprintf(err, err_cap, "Directory nesting exceeds safety limit");
        return false;
    }
    if (mkdir(dst_dir, 0755) != 0 && errno != EEXIST) {
        snprintf(err, err_cap, "Failed to create destination directory");
        return false;
    }
    DIR *d = opendir(src_dir);
    if (!d) {
        snprintf(err, err_cap, "Failed to open source directory");
        return false;
    }
    bool ok = true;
    struct dirent *ent;
    while (ok && (ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 ||
            strcmp(ent->d_name, "..") == 0 ||
            strcmp(ent->d_name, ".git") == 0) {
            continue;
        }
        char *sp = path_join(src_dir, ent->d_name);
        char *dp = path_join(dst_dir, ent->d_name);
        if (!sp || !dp) {
            free(sp);
            free(dp);
            snprintf(err, err_cap, "Out of memory while copying icon pack");
            ok = false;
            break;
        }
        struct stat st;
        if (lstat(sp, &st) != 0) {
            snprintf(err, err_cap, "Failed to inspect source entry");
            ok = false;
        } else if (S_ISLNK(st.st_mode)) {
            char link_target[PATH_MAX];
            ssize_t ln = readlink(sp, link_target, sizeof(link_target) - 1u);
            if (ln < 0) {
                snprintf(err, err_cap, "Failed to read symbolic link");
                ok = false;
            } else {
                link_target[ln] = '\0';
                char *resolved = realpath(sp, NULL);
                if (link_target[0] == '/' || !resolved ||
                    !is_path_within(src_root_real, resolved)) {
                    free(resolved);
                    snprintf(err, err_cap, "Rejected symbolic link pointing outside pack");
                    ok = false;
                } else {
                    free(resolved);
                    if (symlink(link_target, dp) != 0) {
                        snprintf(err, err_cap, "Failed to copy symbolic link");
                        ok = false;
                    }
                }
            }
        } else if (S_ISDIR(st.st_mode)) {
            ok = copy_tree_safe(src_root_real, sp, dp, depth + 1, err, err_cap);
        } else if (S_ISREG(st.st_mode)) {
            if (!copy_file_contents(sp, dp, st.st_mode)) {
                snprintf(err, err_cap, "Failed to copy file");
                ok = false;
            }
        }
        free(sp);
        free(dp);
    }
    closedir(d);
    return ok;
}

static bool validate_extracted_tree_inner(const char *root_real,
                                          const char *dir,
                                          int depth,
                                          char *err,
                                          size_t err_cap)
{
    if (depth > WSAP_ICON_MAX_COPY_DEPTH) {
        snprintf(err, err_cap, "Extracted archive nesting exceeds safety limit");
        return false;
    }
    DIR *d = opendir(dir);
    if (!d) {
        snprintf(err, err_cap, "Failed to inspect extracted archive");
        return false;
    }
    bool ok = true;
    struct dirent *ent;
    while (ok && (ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        char *p = path_join(dir, ent->d_name);
        if (!p) {
            snprintf(err, err_cap, "Out of memory while validating archive");
            ok = false;
            break;
        }
        struct stat st;
        if (lstat(p, &st) != 0) {
            snprintf(err, err_cap, "Failed to inspect extracted entry");
            ok = false;
        } else if (S_ISLNK(st.st_mode)) {
            char link_target[PATH_MAX];
            ssize_t ln = readlink(p, link_target, sizeof(link_target) - 1u);
            char *resolved = realpath(p, NULL);
            if (ln < 0 || link_target[0] == '/' || !resolved ||
                !is_path_within(root_real, resolved)) {
                snprintf(err, err_cap, "Archive rejected: unsafe symbolic link");
                ok = false;
            }
            free(resolved);
        } else if (S_ISDIR(st.st_mode)) {
            ok = validate_extracted_tree_inner(root_real, p, depth + 1, err, err_cap);
        } else if (!S_ISREG(st.st_mode)) {
            snprintf(err, err_cap, "Archive rejected: unsupported special file");
            ok = false;
        }
        free(p);
    }
    closedir(d);
    return ok;
}

static bool validate_extracted_tree(const char *dir, char *err, size_t err_cap)
{
    char *root_real = realpath(dir, NULL);
    if (!root_real) {
        snprintf(err, err_cap, "Failed to resolve extracted archive directory");
        return false;
    }
    bool ok = validate_extracted_tree_inner(root_real, dir, 0, err, err_cap);
    free(root_real);
    return ok;
}

/* ---- JSON helpers ---- */

static char *read_file_all(const char *path, size_t max_bytes, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return NULL;
    }
    struct stat st;
    if (fstat(fileno(f), &st) != 0 || !S_ISREG(st.st_mode)) {
        fclose(f);
        return NULL;
    }
    if ((uint64_t)st.st_size > max_bytes) {
        fclose(f);
        return NULL;
    }
    size_t sz = (size_t)st.st_size;
    char *buf = malloc(sz + 1u);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    size_t got = sz > 0u ? fread(buf, 1u, sz, f) : 0u;
    fclose(f);
    if (got != sz) {
        free(buf);
        return NULL;
    }
    buf[sz] = '\0';
    if (out_len) {
        *out_len = sz;
    }
    return buf;
}

static yyjson_doc *parse_json_file(const char *path)
{
    size_t len = 0u;
    char *buf = read_file_all(path, WSAP_ICON_MAX_JSON_BYTES, &len);
    if (!buf) {
        return NULL;
    }
    yyjson_read_flag flags = YYJSON_READ_ALLOW_COMMENTS | YYJSON_READ_ALLOW_TRAILING_COMMAS;
    yyjson_doc *doc = yyjson_read_opts(buf, len, flags, NULL, NULL);
    free(buf);
    return doc;
}

static const char *json_str(yyjson_val *obj, const char *key)
{
    if (!obj || !yyjson_is_obj(obj)) {
        return NULL;
    }
    yyjson_val *v = yyjson_obj_get(obj, key);
    if (!v || !yyjson_is_str(v)) {
        return NULL;
    }
    const char *s = yyjson_get_str(v);
    return (s && s[0]) ? s : NULL;
}

/* ---- Lookup maps ---- */

static void map_builder_clear(map_builder *b)
{
    for (size_t i = 0u; i < b->count; i++) {
        free(b->items[i].key);
        free(b->items[i].val);
    }
    free(b->items);
    b->items = NULL;
    b->count = 0u;
    b->cap = 0u;
}

static bool map_builder_put(map_builder *b, const char *key, const char *val)
{
    if (!key || !key[0] || !val || !val[0]) {
        return false;
    }
    if (b->count == b->cap) {
        size_t ncap = b->cap ? (b->cap * 2u) : 64u;
        str_kv_entry *next = realloc(b->items, ncap * sizeof(*next));
        if (!next) {
            return false;
        }
        b->items = next;
        b->cap = ncap;
    }
    char *kcopy = dup_str(key);
    char *vcopy = dup_str(val);
    if (!kcopy || !vcopy) {
        free(kcopy);
        free(vcopy);
        return false;
    }
    b->items[b->count].key = kcopy;
    b->items[b->count].val = vcopy;
    b->items[b->count].seq = b->next_seq++;
    b->count++;
    return true;
}

static int cmp_kv_entry(const void *a, const void *b)
{
    const str_kv_entry *ea = a;
    const str_kv_entry *eb = b;
    int c = strcmp(ea->key, eb->key);
    if (c != 0) {
        return c;
    }
    if (ea->seq < eb->seq) {
        return -1;
    }
    if (ea->seq > eb->seq) {
        return 1;
    }
    return 0;
}

static int cmp_map_entry_key(const void *key_ptr, const void *elem_ptr)
{
    const char *key = key_ptr;
    const map_entry *elem = elem_ptr;
    return strcmp(key, elem->key);
}

static const char *intern_path(wsap_icon_pack *pack, const char *path)
{
    for (size_t i = 0u; i < pack->path_count; i++) {
        if (strcmp(pack->paths[i], path) == 0) {
            return pack->paths[i];
        }
    }
    if (pack->path_count == pack->path_cap) {
        size_t ncap = pack->path_cap ? (pack->path_cap * 2u) : 64u;
        char **next = realloc(pack->paths, ncap * sizeof(*next));
        if (!next) {
            return NULL;
        }
        pack->paths = next;
        pack->path_cap = ncap;
    }
    char *copy = dup_str(path);
    if (!copy) {
        return NULL;
    }
    pack->paths[pack->path_count++] = copy;
    return copy;
}

static void icon_map_clear(icon_map *m)
{
    for (size_t i = 0u; i < m->exact_count; i++) {
        free(m->exact[i].key);
    }
    free(m->exact);
    for (size_t i = 0u; i < m->ci_count; i++) {
        free(m->ci[i].key);
    }
    free(m->ci);
    m->exact = NULL;
    m->exact_count = 0u;
    m->ci = NULL;
    m->ci_count = 0u;
}

static bool finalize_sorted_map(wsap_icon_pack *pack,
                                const str_kv_entry *sorted,
                                size_t count,
                                map_entry **out_entries,
                                size_t *out_count)
{
    *out_entries = NULL;
    *out_count = 0u;
    if (count == 0u) {
        return true;
    }
    map_entry *arr = calloc(count, sizeof(*arr));
    if (!arr) {
        return false;
    }
    size_t w = 0u;
    for (size_t i = 0u; i < count; i++) {
        /* Keep the highest seq entry when duplicate keys exist so light overrides win. */
        if (i + 1u < count && strcmp(sorted[i].key, sorted[i + 1u].key) == 0) {
            continue;
        }
        const char *interned = intern_path(pack, sorted[i].val);
        char *kcopy = dup_str(sorted[i].key);
        if (!interned || !kcopy) {
            free(kcopy);
            for (size_t j = 0u; j < w; j++) {
                free(arr[j].key);
            }
            free(arr);
            return false;
        }
        arr[w].key = kcopy;
        arr[w].val = (char *)interned;
        w++;
    }
    *out_entries = arr;
    *out_count = w;
    return true;
}

static bool icon_map_build(wsap_icon_pack *pack, map_builder *b, icon_map *out, bool ci_only)
{
    icon_map_clear(out);
    if (b->count == 0u) {
        return true;
    }
    if (!ci_only) {
        qsort(b->items, b->count, sizeof(*b->items), cmp_kv_entry);
        if (!finalize_sorted_map(pack, b->items, b->count, &out->exact, &out->exact_count)) {
            return false;
        }
    }
    str_kv_entry *lower = calloc(b->count, sizeof(*lower));
    if (!lower) {
        icon_map_clear(out);
        return false;
    }
    for (size_t i = 0u; i < b->count; i++) {
        lower[i].key = dup_lower_ascii(b->items[i].key);
        lower[i].val = b->items[i].val;
        lower[i].seq = b->items[i].seq;
        if (!lower[i].key) {
            for (size_t j = 0u; j < i; j++) {
                free(lower[j].key);
            }
            free(lower);
            icon_map_clear(out);
            return false;
        }
    }
    qsort(lower, b->count, sizeof(*lower), cmp_kv_entry);
    bool ok = finalize_sorted_map(pack, lower, b->count, &out->ci, &out->ci_count);
    for (size_t i = 0u; i < b->count; i++) {
        free(lower[i].key);
    }
    free(lower);
    if (!ok) {
        icon_map_clear(out);
        return false;
    }
    return true;
}

static const char *icon_map_lookup_exact(const icon_map *m, const char *key)
{
    if (!m->exact || m->exact_count == 0u) {
        return NULL;
    }
    const map_entry *e = bsearch(key, m->exact, m->exact_count,
                                 sizeof(*m->exact), cmp_map_entry_key);
    return e ? e->val : NULL;
}

static const char *icon_map_lookup_ci(const icon_map *m, const char *key)
{
    if (!m->ci || m->ci_count == 0u) {
        return NULL;
    }
    char stack_buf[256];
    size_t len = strlen(key);
    char *low = (len < sizeof(stack_buf)) ? stack_buf : malloc(len + 1u);
    if (!low) {
        return NULL;
    }
    for (size_t i = 0u; i < len; i++) {
        low[i] = (char)ascii_tolower_byte((unsigned char)key[i]);
    }
    low[len] = '\0';
    const map_entry *e = bsearch(low, m->ci, m->ci_count,
                                 sizeof(*m->ci), cmp_map_entry_key);
    if (low != stack_buf) {
        free(low);
    }
    return e ? e->val : NULL;
}

static const char *icon_map_lookup_exact_then_ci(const icon_map *m, const char *key)
{
    const char *hit = icon_map_lookup_exact(m, key);
    if (hit) {
        return hit;
    }
    return icon_map_lookup_ci(m, key);
}

static const char *builder_find_latest(const map_builder *b, const char *key)
{
    if (!key || !key[0]) {
        return NULL;
    }
    for (size_t i = b->count; i > 0u; i--) {
        if (strcmp(b->items[i - 1u].key, key) == 0) {
            return b->items[i - 1u].val;
        }
    }
    return NULL;
}

/* ---- Theme detection and parsing ---- */

static bool is_valid_theme_json_file(const char *path, bool *out_is_zed)
{
    yyjson_doc *doc = parse_json_file(path);
    if (!doc) {
        return false;
    }
    yyjson_val *root = yyjson_doc_get_root(doc);
    bool valid = false;
    bool is_zed = false;
    if (root && yyjson_is_obj(root)) {
        yyjson_val *themes = yyjson_obj_get(root, "themes");
        yyjson_val *defs = yyjson_obj_get(root, "iconDefinitions");
        if (themes && yyjson_is_arr(themes)) {
            valid = true;
            is_zed = true;
        } else if (defs && yyjson_is_obj(defs)) {
            valid = true;
            is_zed = false;
        }
    }
    yyjson_doc_free(doc);
    if (valid && out_is_zed) {
        *out_is_zed = is_zed;
    }
    return valid;
}

/* Searches package.json in dir for a contributes.iconThemes entry matching
 * target_real. Returns the theme label if found and sets *out_matched. */
static char *match_package_json_theme(const char *pkg_dir,
                                      const char *target_real,
                                      bool *out_matched)
{
    *out_matched = false;
    char *pkg_path = path_join(pkg_dir, "package.json");
    if (!pkg_path || !is_regular_file(pkg_path)) {
        free(pkg_path);
        return NULL;
    }
    char *pkg_real = realpath(pkg_dir, NULL);
    yyjson_doc *doc = parse_json_file(pkg_path);
    free(pkg_path);
    if (!pkg_real || !doc) {
        free(pkg_real);
        yyjson_doc_free(doc);
        return NULL;
    }
    char *label_out = NULL;
    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *contributes = root ? yyjson_obj_get(root, "contributes") : NULL;
    yyjson_val *icon_themes = contributes ? yyjson_obj_get(contributes, "iconThemes") : NULL;
    if (icon_themes && yyjson_is_arr(icon_themes)) {
        size_t idx = 0u, max = 0u;
        yyjson_val *item = NULL;
        yyjson_arr_foreach(icon_themes, idx, max, item) {
            const char *rel = json_str(item, "path");
            char *resolved = resolve_safe_file(pkg_dir, pkg_real, rel);
            if (resolved && strcmp(resolved, target_real) == 0) {
                *out_matched = true;
                const char *lbl = json_str(item, "label");
                if (!lbl) {
                    lbl = json_str(root, "displayName");
                }
                if (!lbl) {
                    lbl = json_str(root, "name");
                }
                if (lbl) {
                    label_out = dup_str(lbl);
                }
                free(resolved);
                break;
            }
            free(resolved);
        }
    }
    yyjson_doc_free(doc);
    free(pkg_real);
    return label_out;
}

static bool collect_json_files_sorted(const char *dir, str_vec *out)
{
    DIR *d = opendir(dir);
    if (!d) {
        return false;
    }
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.' || !ascii_ends_with_ci(ent->d_name, ".json")) {
            continue;
        }
        if (ascii_streq_ci(ent->d_name, "package.json") ||
            ascii_streq_ci(ent->d_name, "package-lock.json") ||
            ascii_streq_ci(ent->d_name, "tsconfig.json")) {
            continue;
        }
        char *p = path_join(dir, ent->d_name);
        if (p && is_regular_file(p)) {
            str_vec_push(out, p);
        } else {
            free(p);
        }
    }
    closedir(d);
    if (out->count > 1u) {
        qsort(out->items, out->count, sizeof(*out->items), cmp_str_ptr);
    }
    return true;
}

static char *find_theme_in_single_root(const char *root_dir)
{
    char *root_real = realpath(root_dir, NULL);
    if (!root_real) {
        return NULL;
    }
    char *pkg_path = path_join(root_dir, "package.json");
    if (pkg_path && is_regular_file(pkg_path)) {
        yyjson_doc *doc = parse_json_file(pkg_path);
        if (doc) {
            yyjson_val *root = yyjson_doc_get_root(doc);
            yyjson_val *contributes = root ? yyjson_obj_get(root, "contributes") : NULL;
            yyjson_val *icon_themes = contributes ? yyjson_obj_get(contributes, "iconThemes") : NULL;
            if (icon_themes && yyjson_is_arr(icon_themes)) {
                size_t idx = 0u, max = 0u;
                yyjson_val *item = NULL;
                yyjson_arr_foreach(icon_themes, idx, max, item) {
                    const char *rel = json_str(item, "path");
                    char *resolved = resolve_safe_file(root_dir, root_real, rel);
                    if (resolved && is_valid_theme_json_file(resolved, NULL)) {
                        yyjson_doc_free(doc);
                        free(pkg_path);
                        free(root_real);
                        return resolved;
                    }
                    free(resolved);
                }
            }
            yyjson_doc_free(doc);
        }
    }
    free(pkg_path);

    const char *subdirs[] = { "icon_themes", "themes", NULL };
    for (size_t s = 0u; s < 3u; s++) {
        char *scan_dir = subdirs[s] ? path_join(root_dir, subdirs[s]) : dup_str(root_dir);
        if (!scan_dir) {
            continue;
        }
        str_vec files = { 0 };
        if (is_dir(scan_dir) && collect_json_files_sorted(scan_dir, &files)) {
            for (size_t i = 0u; i < files.count; i++) {
                if (is_valid_theme_json_file(files.items[i], NULL)) {
                    char *found = realpath(files.items[i], NULL);
                    str_vec_free(&files);
                    free(scan_dir);
                    free(root_real);
                    return found;
                }
            }
        }
        str_vec_free(&files);
        free(scan_dir);
    }

    free(root_real);
    return NULL;
}

static char *find_theme_in_dir(const char *dir)
{
    char *found = find_theme_in_single_root(dir);
    if (found) {
        return found;
    }
    char *ext_dir = path_join(dir, "extension");
    if (ext_dir && is_dir(ext_dir)) {
        found = find_theme_in_single_root(ext_dir);
    }
    free(ext_dir);
    return found;
}

static void apply_vscode_mapping_section(yyjson_val *section,
                                         const map_builder *defs,
                                         const char *key_name,
                                         map_builder *target,
                                         bool strip_leading_dot)
{
    yyjson_val *obj = section ? yyjson_obj_get(section, key_name) : NULL;
    if (!obj || !yyjson_is_obj(obj)) {
        return;
    }
    size_t idx = 0u, max = 0u;
    yyjson_val *k = NULL, *v = NULL;
    yyjson_obj_foreach(obj, idx, max, k, v) {
        if (!yyjson_is_str(v)) {
            continue;
        }
        const char *kstr = yyjson_get_str(k);
        const char *def_id = yyjson_get_str(v);
        if (!kstr || !kstr[0] || !def_id || !def_id[0]) {
            continue;
        }
        if (strip_leading_dot && kstr[0] == '.' && kstr[1] != '\0') {
            kstr++;
        }
        const char *resolved = builder_find_latest(defs, def_id);
        if (resolved) {
            map_builder_put(target, kstr, resolved);
        }
    }
}

static void load_vscode_defs(yyjson_val *section,
                             const char *theme_dir,
                             const char *pack_root_real,
                             map_builder *defs)
{
    yyjson_val *obj = section ? yyjson_obj_get(section, "iconDefinitions") : NULL;
    if (!obj || !yyjson_is_obj(obj)) {
        return;
    }
    size_t idx = 0u, max = 0u;
    yyjson_val *k = NULL, *v = NULL;
    yyjson_obj_foreach(obj, idx, max, k, v) {
        const char *id = yyjson_get_str(k);
        const char *icon_path = json_str(v, "iconPath");
        if (!id || !id[0] || !icon_path) {
            continue;
        }
        char *resolved = resolve_safe_file(theme_dir, pack_root_real, icon_path);
        if (resolved) {
            map_builder_put(defs, id, resolved);
            free(resolved);
        }
    }
}

static void apply_vscode_defaults(yyjson_val *section,
                                  const map_builder *defs,
                                  const char **def_file,
                                  const char **def_folder,
                                  const char **def_folder_exp)
{
    const char *f = json_str(section, "file");
    if (f) {
        const char *r = builder_find_latest(defs, f);
        if (r) {
            *def_file = r;
        }
    }
    const char *d = json_str(section, "folder");
    if (d) {
        const char *r = builder_find_latest(defs, d);
        if (r) {
            *def_folder = r;
        }
    }
    const char *de = json_str(section, "folderExpanded");
    if (de) {
        const char *r = builder_find_latest(defs, de);
        if (r) {
            *def_folder_exp = r;
        }
    }
}

static bool load_vscode_pack(wsap_icon_pack *pack,
                             yyjson_val *root,
                             const char *theme_real,
                             const char *theme_dir,
                             bool dark_mode)
{
    /* Walk up to 4 ancestors so nested themes (e.g. dist/mocha/theme.json)
     * find their declaring package.json and label safely. */
    char *pack_root = dup_str(theme_dir);
    bool matched = false;
    char *pkg_label = match_package_json_theme(theme_dir, theme_real, &matched);
    if (!matched) {
        char *cur = dup_str(theme_dir);
        for (int depth = 0; depth < 4 && cur; depth++) {
            char *parent = path_dirname(cur);
            if (!parent || strcmp(parent, cur) == 0) {
                free(parent);
                break;
            }
            bool pmatched = false;
            char *plabel = match_package_json_theme(parent, theme_real, &pmatched);
            if (pmatched) {
                free(pack_root);
                pack_root = parent;
                parent = NULL;
                free(pkg_label);
                pkg_label = plabel;
                plabel = NULL;
                free(cur);
                cur = NULL;
                break;
            }
            free(plabel);
            free(cur);
            cur = parent;
        }
        free(cur);
    }

    char *pack_root_real = pack_root ? realpath(pack_root, NULL) : NULL;
    free(pack_root);
    if (!pack_root_real) {
        free(pkg_label);
        return false;
    }

    if (pkg_label) {
        pack->name = pkg_label;
    } else {
        const char *n = json_str(root, "name");
        if (!n) {
            n = json_str(root, "displayName");
        }
        pack->name = n ? dup_str(n) : path_stem_dup(theme_real);
    }

    map_builder defs = { 0 };
    map_builder file_names = { 0 };
    map_builder file_exts = { 0 };
    map_builder lang_ids = { 0 };
    map_builder folder_names = { 0 };
    map_builder folder_names_exp = { 0 };

    load_vscode_defs(root, theme_dir, pack_root_real, &defs);
    yyjson_val *light = !dark_mode ? yyjson_obj_get(root, "light") : NULL;
    if (light && yyjson_is_obj(light)) {
        load_vscode_defs(light, theme_dir, pack_root_real, &defs);
    }

    apply_vscode_mapping_section(root, &defs, "fileNames", &file_names, false);
    apply_vscode_mapping_section(root, &defs, "fileExtensions", &file_exts, true);
    apply_vscode_mapping_section(root, &defs, "languageIds", &lang_ids, true);
    apply_vscode_mapping_section(root, &defs, "folderNames", &folder_names, false);
    apply_vscode_mapping_section(root, &defs, "folderNamesExpanded", &folder_names_exp, false);

    const char *def_file = NULL;
    const char *def_folder = NULL;
    const char *def_folder_exp = NULL;
    apply_vscode_defaults(root, &defs, &def_file, &def_folder, &def_folder_exp);

    if (light && yyjson_is_obj(light)) {
        apply_vscode_mapping_section(light, &defs, "fileNames", &file_names, false);
        apply_vscode_mapping_section(light, &defs, "fileExtensions", &file_exts, true);
        apply_vscode_mapping_section(light, &defs, "languageIds", &lang_ids, true);
        apply_vscode_mapping_section(light, &defs, "folderNames", &folder_names, false);
        apply_vscode_mapping_section(light, &defs, "folderNamesExpanded", &folder_names_exp, false);
        apply_vscode_defaults(light, &defs, &def_file, &def_folder, &def_folder_exp);
    }

    bool ok = icon_map_build(pack, &file_names, &pack->file_names, false) &&
              icon_map_build(pack, &file_exts, &pack->file_extensions, true) &&
              icon_map_build(pack, &lang_ids, &pack->lang_ids, true) &&
              icon_map_build(pack, &folder_names, &pack->folder_names, false) &&
              icon_map_build(pack, &folder_names_exp, &pack->folder_names_expanded, false);
    if (ok && def_file) {
        pack->default_file = (char *)intern_path(pack, def_file);
        ok = pack->default_file != NULL;
    }
    if (ok && def_folder) {
        pack->default_folder = (char *)intern_path(pack, def_folder);
        ok = pack->default_folder != NULL;
    }
    if (ok && def_folder_exp) {
        pack->default_folder_expanded = (char *)intern_path(pack, def_folder_exp);
        ok = pack->default_folder_expanded != NULL;
    }

    map_builder_clear(&defs);
    map_builder_clear(&file_names);
    map_builder_clear(&file_exts);
    map_builder_clear(&lang_ids);
    map_builder_clear(&folder_names);
    map_builder_clear(&folder_names_exp);
    free(pack_root_real);
    return ok;
}

static char *resolve_zed_path(const char *pack_root,
                              const char *pack_root_real,
                              const char *theme_dir,
                              const char *theme_dir_real,
                              const char *rel_path)
{
    char *r = resolve_safe_file(pack_root, pack_root_real, rel_path);
    if (!r && strcmp(pack_root_real, theme_dir_real) != 0) {
        r = resolve_safe_file(theme_dir, theme_dir_real, rel_path);
    }
    return r;
}

static bool load_zed_pack(wsap_icon_pack *pack,
                          yyjson_val *root,
                          const char *theme_real,
                          const char *theme_dir,
                          bool dark_mode)
{
    yyjson_val *themes = yyjson_obj_get(root, "themes");
    if (!themes || !yyjson_is_arr(themes) || yyjson_arr_size(themes) == 0u) {
        return false;
    }
    const char *want = dark_mode ? "dark" : "light";
    yyjson_val *chosen = yyjson_arr_get_first(themes);
    size_t idx = 0u, max = 0u;
    yyjson_val *item = NULL;
    yyjson_arr_foreach(themes, idx, max, item) {
        const char *app = json_str(item, "appearance");
        if (app && ascii_streq_ci(app, want)) {
            chosen = item;
            break;
        }
    }
    if (!chosen || !yyjson_is_obj(chosen)) {
        return false;
    }

    const char *pname = json_str(root, "name");
    if (!pname) {
        pname = json_str(chosen, "name");
    }
    pack->name = pname ? dup_str(pname) : path_stem_dup(theme_real);

    char *theme_dir_real = realpath(theme_dir, NULL);
    if (!theme_dir_real) {
        return false;
    }
    char *dir_base = path_basename_dup(theme_dir_real);
    char *pack_root = NULL;
    if (dir_base && ascii_streq_ci(dir_base, "icon_themes")) {
        pack_root = path_dirname(theme_dir_real);
    } else {
        pack_root = dup_str(theme_dir_real);
    }
    free(dir_base);
    char *pack_root_real = pack_root ? realpath(pack_root, NULL) : NULL;
    free(pack_root);
    if (!pack_root_real) {
        free(theme_dir_real);
        return false;
    }

    map_builder defs = { 0 };
    map_builder file_names = { 0 };
    map_builder file_exts = { 0 };
    map_builder folder_names = { 0 };
    map_builder folder_names_exp = { 0 };

    yyjson_val *file_icons = yyjson_obj_get(chosen, "file_icons");
    if (file_icons && yyjson_is_obj(file_icons)) {
        yyjson_val *k = NULL, *v = NULL;
        yyjson_obj_foreach(file_icons, idx, max, k, v) {
            const char *id = yyjson_get_str(k);
            const char *rel = json_str(v, "path");
            if (!id || !id[0] || !rel) {
                continue;
            }
            char *resolved = resolve_zed_path(pack_root_real, pack_root_real,
                                              theme_dir_real, theme_dir_real, rel);
            if (resolved) {
                map_builder_put(&defs, id, resolved);
                free(resolved);
            }
        }
    }

    apply_vscode_mapping_section(chosen, &defs, "file_stems", &file_names, false);
    apply_vscode_mapping_section(chosen, &defs, "file_suffixes", &file_exts, true);

    const char *def_file = builder_find_latest(&defs, "default");
    char *def_folder = NULL;
    char *def_folder_exp = NULL;

    yyjson_val *dir_icons = yyjson_obj_get(chosen, "directory_icons");
    if (dir_icons && yyjson_is_obj(dir_icons)) {
        const char *col = json_str(dir_icons, "collapsed");
        if (col) {
            def_folder = resolve_zed_path(pack_root_real, pack_root_real,
                                          theme_dir_real, theme_dir_real, col);
        }
        const char *exp = json_str(dir_icons, "expanded");
        if (exp) {
            def_folder_exp = resolve_zed_path(pack_root_real, pack_root_real,
                                              theme_dir_real, theme_dir_real, exp);
        }
    }

    yyjson_val *named_dirs = yyjson_obj_get(chosen, "named_directory_icons");
    if (named_dirs && yyjson_is_obj(named_dirs)) {
        yyjson_val *k = NULL, *v = NULL;
        yyjson_obj_foreach(named_dirs, idx, max, k, v) {
            const char *dname = yyjson_get_str(k);
            if (!dname || !dname[0] || !yyjson_is_obj(v)) {
                continue;
            }
            const char *col = json_str(v, "collapsed");
            if (col) {
                char *r = resolve_zed_path(pack_root_real, pack_root_real,
                                           theme_dir_real, theme_dir_real, col);
                if (r) {
                    map_builder_put(&folder_names, dname, r);
                    free(r);
                }
            }
            const char *exp = json_str(v, "expanded");
            if (exp) {
                char *r = resolve_zed_path(pack_root_real, pack_root_real,
                                           theme_dir_real, theme_dir_real, exp);
                if (r) {
                    map_builder_put(&folder_names_exp, dname, r);
                    free(r);
                }
            }
        }
    }

    bool ok = icon_map_build(pack, &file_names, &pack->file_names, false) &&
              icon_map_build(pack, &file_exts, &pack->file_extensions, true) &&
              icon_map_build(pack, &folder_names, &pack->folder_names, false) &&
              icon_map_build(pack, &folder_names_exp, &pack->folder_names_expanded, false);
    if (ok && def_file) {
        pack->default_file = (char *)intern_path(pack, def_file);
        ok = pack->default_file != NULL;
    }
    if (ok && def_folder) {
        pack->default_folder = (char *)intern_path(pack, def_folder);
        ok = pack->default_folder != NULL;
    }
    if (ok && def_folder_exp) {
        pack->default_folder_expanded = (char *)intern_path(pack, def_folder_exp);
        ok = pack->default_folder_expanded != NULL;
    }

    free(def_folder);
    free(def_folder_exp);
    map_builder_clear(&defs);
    map_builder_clear(&file_names);
    map_builder_clear(&file_exts);
    map_builder_clear(&folder_names);
    map_builder_clear(&folder_names_exp);
    free(pack_root_real);
    free(theme_dir_real);
    return ok;
}

/* ---- Public path and discovery API ---- */

char *wsap_icon_packs_dir(void)
{
    const char *xdg = getenv("XDG_DATA_HOME");
    char *base = NULL;
    if (xdg && xdg[0]) {
        base = strip_trailing_slashes(xdg);
    } else {
        const char *home = getenv("HOME");
        if (!home || !home[0]) {
            return NULL;
        }
        char *h = strip_trailing_slashes(home);
        if (!h) {
            return NULL;
        }
        base = path_join(h, ".local/share");
        free(h);
    }
    if (!base) {
        return NULL;
    }
    char *out = path_join(base, "wsap_editor/icon_packs");
    free(base);
    return out;
}

static bool info_vec_has_path(const info_vec *v, const char *theme_json_path)
{
    for (size_t i = 0u; i < v->count; i++) {
        if (strcmp(v->items[i].theme_json_path, theme_json_path) == 0) {
            return true;
        }
    }
    return false;
}

static bool info_vec_push(info_vec *v,
                          const char *id,
                          const char *name,
                          const char *source,
                          const char *theme_real,
                          bool is_zed)
{
    if (info_vec_has_path(v, theme_real)) {
        return false;
    }
    if (v->count == v->cap) {
        size_t ncap = v->cap ? (v->cap * 2u) : 16u;
        wsap_icon_pack_info *next = realloc(v->items, ncap * sizeof(*next));
        if (!next) {
            return false;
        }
        v->items = next;
        v->cap = ncap;
    }
    wsap_icon_pack_info info = { 0 };
    info.id = dup_str(id);
    info.name = dup_str(name);
    info.source = dup_str(source);
    info.theme_json_path = dup_str(theme_real);
    info.theme_dir = path_dirname(theme_real);
    info.is_zed = is_zed;
    if (!info.id || !info.name || !info.source || !info.theme_json_path || !info.theme_dir) {
        free(info.id);
        free(info.name);
        free(info.source);
        free(info.theme_json_path);
        free(info.theme_dir);
        return false;
    }
    v->items[v->count++] = info;
    return true;
}

static size_t scan_vscode_package_dir(info_vec *out,
                                      const char *id,
                                      const char *source,
                                      const char *pkg_dir)
{
    char *pkg_path = path_join(pkg_dir, "package.json");
    if (!pkg_path || !is_regular_file(pkg_path)) {
        free(pkg_path);
        return 0u;
    }
    char *pkg_real = realpath(pkg_dir, NULL);
    yyjson_doc *doc = parse_json_file(pkg_path);
    free(pkg_path);
    if (!pkg_real || !doc) {
        free(pkg_real);
        yyjson_doc_free(doc);
        return 0u;
    }
    size_t added = 0u;
    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *contributes = root ? yyjson_obj_get(root, "contributes") : NULL;
    yyjson_val *icon_themes = contributes ? yyjson_obj_get(contributes, "iconThemes") : NULL;
    if (icon_themes && yyjson_is_arr(icon_themes)) {
        size_t idx = 0u, max = 0u;
        yyjson_val *item = NULL;
        yyjson_arr_foreach(icon_themes, idx, max, item) {
            const char *rel = json_str(item, "path");
            char *resolved = resolve_safe_file(pkg_dir, pkg_real, rel);
            if (!resolved) {
                continue;
            }
            const char *name = json_str(item, "label");
            if (!name) {
                name = json_str(root, "displayName");
            }
            if (!name) {
                name = json_str(root, "name");
            }
            char *stem = NULL;
            if (!name) {
                stem = path_stem_dup(resolved);
                name = stem ? stem : id;
            }
            if (info_vec_push(out, id, name, source, resolved, false)) {
                added++;
            }
            free(stem);
            free(resolved);
        }
    }
    yyjson_doc_free(doc);
    free(pkg_real);
    return added;
}

static size_t scan_zed_ext_dir(info_vec *out,
                               const char *id,
                               const char *source,
                               const char *ext_dir)
{
    char *themes_dir = path_join(ext_dir, "icon_themes");
    if (!themes_dir || !is_dir(themes_dir)) {
        free(themes_dir);
        return 0u;
    }
    str_vec files = { 0 };
    collect_json_files_sorted(themes_dir, &files);
    free(themes_dir);
    size_t added = 0u;
    for (size_t i = 0u; i < files.count; i++) {
        yyjson_doc *doc = parse_json_file(files.items[i]);
        if (!doc) {
            continue;
        }
        yyjson_val *root = yyjson_doc_get_root(doc);
        yyjson_val *themes = root ? yyjson_obj_get(root, "themes") : NULL;
        if (themes && yyjson_is_arr(themes)) {
            char *resolved = realpath(files.items[i], NULL);
            if (resolved) {
                const char *name = json_str(root, "name");
                if (!name && yyjson_arr_size(themes) > 0u) {
                    name = json_str(yyjson_arr_get_first(themes), "name");
                }
                char *stem = NULL;
                if (!name) {
                    stem = path_stem_dup(resolved);
                    name = stem ? stem : id;
                }
                if (info_vec_push(out, id, name, source, resolved, true)) {
                    added++;
                }
                free(stem);
                free(resolved);
            }
        }
        yyjson_doc_free(doc);
    }
    str_vec_free(&files);
    return added;
}

static void scan_extensions_root(info_vec *out,
                                 const char *root_dir,
                                 const char *source,
                                 bool scan_vscode,
                                 bool scan_zed,
                                 bool allow_fallback)
{
    if (!root_dir || !is_dir(root_dir)) {
        return;
    }
    DIR *d = opendir(root_dir);
    if (!d) {
        return;
    }
    str_vec entries = { 0 };
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (ent->d_name[0] == '.') {
            continue;
        }
        char *child = path_join(root_dir, ent->d_name);
        if (child && is_dir(child)) {
            str_vec_push(&entries, child);
        } else {
            free(child);
        }
    }
    closedir(d);
    if (entries.count > 1u) {
        qsort(entries.items, entries.count, sizeof(*entries.items), cmp_str_ptr);
    }
    for (size_t i = 0u; i < entries.count; i++) {
        const char *entry_dir = entries.items[i];
        const char *id = path_basename_ptr(entry_dir);
        size_t added = 0u;
        if (scan_vscode) {
            added += scan_vscode_package_dir(out, id, source, entry_dir);
            if (allow_fallback) {
                char *ext_sub = path_join(entry_dir, "extension");
                if (ext_sub && is_dir(ext_sub)) {
                    added += scan_vscode_package_dir(out, id, source, ext_sub);
                }
                free(ext_sub);
            }
        }
        if (scan_zed) {
            added += scan_zed_ext_dir(out, id, source, entry_dir);
            if (allow_fallback) {
                char *ext_sub = path_join(entry_dir, "extension");
                if (ext_sub && is_dir(ext_sub)) {
                    added += scan_zed_ext_dir(out, id, source, ext_sub);
                }
                free(ext_sub);
            }
        }
        if (allow_fallback && added == 0u) {
            char *found = find_theme_in_dir(entry_dir);
            if (found) {
                bool is_zed = false;
                if (is_valid_theme_json_file(found, &is_zed)) {
                    char *stem = path_stem_dup(found);
                    info_vec_push(out, id, stem ? stem : id, source, found, is_zed);
                    free(stem);
                }
                free(found);
            }
        }
    }
    str_vec_free(&entries);
}

static int source_rank(const char *s)
{
    if (strcmp(s, "Installed") == 0) {
        return 0;
    }
    if (strcmp(s, "VS Code") == 0) {
        return 1;
    }
    return 2;
}

static int cmp_pack_info(const void *a, const void *b)
{
    const wsap_icon_pack_info *ia = a;
    const wsap_icon_pack_info *ib = b;
    int ra = source_rank(ia->source);
    int rb = source_rank(ib->source);
    if (ra != rb) {
        return ra - rb;
    }
    int nc = ascii_strcmp_ci(ia->name, ib->name);
    if (nc != 0) {
        return nc;
    }
    return strcmp(ia->theme_json_path, ib->theme_json_path);
}

size_t wsap_icon_pack_discover(wsap_icon_pack_info **out_infos)
{
    if (!out_infos) {
        return 0u;
    }
    *out_infos = NULL;
    info_vec vec = { 0 };

    char *installed = wsap_icon_packs_dir();
    if (installed) {
        scan_extensions_root(&vec, installed, "Installed", true, true, true);
        free(installed);
    }

    const char *home = getenv("HOME");
    if (home && home[0]) {
        char *h = strip_trailing_slashes(home);
        if (h) {
            char *vscode = path_join(h, ".vscode/extensions");
            char *vscoss = path_join(h, ".vscode-oss/extensions");
            char *zed_home = path_join(h, ".local/share/zed/extensions/installed");
            scan_extensions_root(&vec, vscode, "VS Code", true, false, false);
            scan_extensions_root(&vec, vscoss, "VS Code", true, false, false);
            scan_extensions_root(&vec, zed_home, "Zed", false, true, false);
            free(vscode);
            free(vscoss);
            free(zed_home);
            free(h);
        }
    }

    const char *xdg = getenv("XDG_DATA_HOME");
    if (xdg && xdg[0]) {
        char *x = strip_trailing_slashes(xdg);
        if (x) {
            char *zed_xdg = path_join(x, "zed/extensions/installed");
            scan_extensions_root(&vec, zed_xdg, "Zed", false, true, false);
            free(zed_xdg);
            free(x);
        }
    }

    if (vec.count > 1u) {
        qsort(vec.items, vec.count, sizeof(*vec.items), cmp_pack_info);
    }
    *out_infos = vec.items;
    return vec.count;
}

void wsap_icon_pack_info_free(wsap_icon_pack_info *infos, size_t count)
{
    if (!infos) {
        return;
    }
    for (size_t i = 0u; i < count; i++) {
        free(infos[i].id);
        free(infos[i].name);
        free(infos[i].source);
        free(infos[i].theme_json_path);
        free(infos[i].theme_dir);
    }
    free(infos);
}

/* ---- Public load and lookup API ---- */

wsap_icon_pack *wsap_icon_pack_load(const char *theme_json_path, bool dark_mode)
{
    if (!theme_json_path || !theme_json_path[0]) {
        return NULL;
    }
    char *theme_real = NULL;
    if (is_dir(theme_json_path)) {
        theme_real = find_theme_in_dir(theme_json_path);
    } else {
        theme_real = realpath(theme_json_path, NULL);
    }
    if (!theme_real || !is_regular_file(theme_real)) {
        free(theme_real);
        return NULL;
    }
    yyjson_doc *doc = parse_json_file(theme_real);
    if (!doc) {
        free(theme_real);
        return NULL;
    }
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (!root || !yyjson_is_obj(root)) {
        yyjson_doc_free(doc);
        free(theme_real);
        return NULL;
    }
    char *theme_dir = path_dirname(theme_real);
    wsap_icon_pack *pack = calloc(1u, sizeof(*pack));
    if (!theme_dir || !pack) {
        free(pack);
        free(theme_dir);
        yyjson_doc_free(doc);
        free(theme_real);
        return NULL;
    }

    bool ok = false;
    yyjson_val *themes = yyjson_obj_get(root, "themes");
    yyjson_val *defs = yyjson_obj_get(root, "iconDefinitions");
    if (themes && yyjson_is_arr(themes)) {
        ok = load_zed_pack(pack, root, theme_real, theme_dir, dark_mode);
    } else if (defs && yyjson_is_obj(defs)) {
        ok = load_vscode_pack(pack, root, theme_real, theme_dir, dark_mode);
    }

    yyjson_doc_free(doc);
    free(theme_dir);
    free(theme_real);
    if (!ok) {
        wsap_icon_pack_destroy(pack);
        return NULL;
    }
    return pack;
}

static const char *vscode_lang_id_for_file(const char *base)
{
    static const struct {
        const char *name;
        const char *lang_id;
    } k_names[] = {
        { "dockerfile", "dockerfile" },
        { "containerfile", "dockerfile" },
        { "makefile", "makefile" },
        { "cmakelists.txt", "cmake" },
        { "meson.build", "meson" },
        { "meson_options.txt", "meson" },
        { "meson.options", "meson" },
        { ".env", "dotenv" },
    };
    for (size_t i = 0u; i < sizeof(k_names) / sizeof(k_names[0]); i++) {
        if (ascii_streq_ci(base, k_names[i].name)) {
            return k_names[i].lang_id;
        }
    }
    const char *dot = strrchr(base, '.');
    if (!dot || !dot[1]) {
        return NULL;
    }
    const char *ext = dot + 1;
    static const struct {
        const char *ext;
        const char *lang_id;
    } k_exts[] = {
        { "py", "python" }, { "pyi", "python" }, { "pyw", "python" },
        { "c", "c" }, { "h", "c" },
        { "cc", "cpp" }, { "cpp", "cpp" }, { "cxx", "cpp" },
        { "hpp", "cpp" }, { "hh", "cpp" }, { "hxx", "cpp" },
        { "rs", "rust" },
        { "go", "go" },
        { "js", "javascript" }, { "mjs", "javascript" }, { "cjs", "javascript" },
        { "jsx", "javascriptreact" },
        { "ts", "typescript" }, { "mts", "typescript" }, { "cts", "typescript" },
        { "tsx", "typescriptreact" },
        { "html", "html" }, { "htm", "html" },
        { "css", "css" }, { "scss", "scss" }, { "sass", "sass" }, { "less", "less" },
        { "json", "json" }, { "jsonc", "jsonc" },
        { "yaml", "yaml" }, { "yml", "yaml" },
        { "toml", "toml" },
        { "xml", "xml" }, { "svg", "svg" },
        { "md", "markdown" }, { "markdown", "markdown" },
        { "sh", "shellscript" }, { "bash", "shellscript" }, { "zsh", "shellscript" }, { "fish", "shellscript" },
        { "ps1", "powershell" }, { "bat", "bat" }, { "cmd", "bat" },
        { "sql", "sql" },
        { "java", "java" },
        { "kt", "kotlin" }, { "kts", "kotlin" },
        { "cs", "csharp" },
        { "fs", "fsharp" }, { "fsx", "fsharp" }, { "fsi", "fsharp" },
        { "rb", "ruby" }, { "php", "php" }, { "lua", "lua" },
        { "swift", "swift" }, { "dart", "dart" }, { "zig", "zig" },
        { "vue", "vue" }, { "svelte", "svelte" },
        { "cmake", "cmake" },
        { "ini", "ini" }, { "cfg", "ini" }, { "conf", "ini" },
        { "proto", "proto" },
        { "graphql", "graphql" }, { "gql", "graphql" },
        { "tf", "terraform" }, { "tfvars", "terraform" },
        { "nix", "nix" }, { "r", "r" },
        { "ex", "elixir" }, { "exs", "elixir" },
        { "erl", "erlang" }, { "hrl", "erlang" },
        { "hs", "haskell" }, { "lhs", "haskell" },
        { "ml", "ocaml" }, { "mli", "ocaml" },
        { "clj", "clojure" }, { "cljs", "clojure" }, { "cljc", "clojure" },
        { "scala", "scala" }, { "sc", "scala" },
        { "pl", "perl" }, { "pm", "perl" },
        { "tex", "latex" }, { "rst", "restructuredtext" },
        { "diff", "diff" }, { "patch", "diff" },
        { "log", "log" }, { "txt", "plaintext" },
        { "gd", "gdscript" },
        { "glsl", "glsl" }, { "vert", "glsl" }, { "frag", "glsl" },
        { "wgsl", "wgsl" },
        { "groovy", "groovy" }, { "gradle", "groovy" },
        { "jl", "julia" },
        { "v", "verilog" }, { "sv", "verilog" },
        { "vim", "viml" },
        { "env", "dotenv" },
    };
    for (size_t i = 0u; i < sizeof(k_exts) / sizeof(k_exts[0]); i++) {
        if (ascii_streq_ci(ext, k_exts[i].ext)) {
            return k_exts[i].lang_id;
        }
    }
    return NULL;
}

const char *wsap_icon_pack_resolve_file(const wsap_icon_pack *pack, const char *name_or_path)
{
    if (!pack || !name_or_path || !name_or_path[0]) {
        return NULL;
    }
    const char *base = path_basename_ptr(name_or_path);
    if (!base[0]) {
        return NULL;
    }
    const char *hit = icon_map_lookup_exact_then_ci(&pack->file_names, base);
    if (hit) {
        return hit;
    }
    const char *dot = strchr(base, '.');
    while (dot) {
        const char *ext = dot + 1;
        if (ext[0] != '\0') {
            hit = icon_map_lookup_ci(&pack->file_extensions, ext);
            if (hit) {
                return hit;
            }
        }
        dot = strchr(dot + 1, '.');
    }
    if (pack->lang_ids.ci_count > 0u) {
        const char *lang_id = vscode_lang_id_for_file(base);
        if (lang_id) {
            hit = icon_map_lookup_ci(&pack->lang_ids, lang_id);
            if (hit) {
                return hit;
            }
        }
    }
    return pack->default_file;
}

const char *wsap_icon_pack_resolve_folder(const wsap_icon_pack *pack, const char *name, bool expanded)
{
    if (!pack || !name || !name[0]) {
        return NULL;
    }
    size_t len = strlen(name);
    while (len > 0u && name[len - 1u] == '/') {
        len--;
    }
    if (len == 0u) {
        return NULL;
    }
    char stack_buf[256];
    size_t start = len;
    while (start > 0u && name[start - 1u] != '/') {
        start--;
    }
    size_t blen = len - start;
    char *base = (blen < sizeof(stack_buf)) ? stack_buf : malloc(blen + 1u);
    if (!base) {
        return NULL;
    }
    memcpy(base, name + start, blen);
    base[blen] = '\0';

    const char *hit = NULL;
    if (expanded) {
        hit = icon_map_lookup_exact_then_ci(&pack->folder_names_expanded, base);
    }
    if (!hit) {
        hit = icon_map_lookup_exact_then_ci(&pack->folder_names, base);
    }
    if (base != stack_buf) {
        free(base);
    }
    if (hit) {
        return hit;
    }
    if (expanded && pack->default_folder_expanded) {
        return pack->default_folder_expanded;
    }
    return pack->default_folder;
}

const char *wsap_icon_pack_name(const wsap_icon_pack *pack)
{
    return pack ? pack->name : NULL;
}

void wsap_icon_pack_destroy(wsap_icon_pack *pack)
{
    if (!pack) {
        return;
    }
    icon_map_clear(&pack->file_names);
    icon_map_clear(&pack->file_extensions);
    icon_map_clear(&pack->lang_ids);
    icon_map_clear(&pack->folder_names);
    icon_map_clear(&pack->folder_names_expanded);
    for (size_t i = 0u; i < pack->path_count; i++) {
        free(pack->paths[i]);
    }
    free(pack->paths);
    free(pack->name);
    free(pack);
}

/* ---- Subprocess and archive helpers ---- */

static bool run_cmd(char *const argv[],
                    char **out_buf,
                    size_t *out_len,
                    size_t max_bytes,
                    int *out_exit)
{
    if (out_buf) {
        *out_buf = NULL;
    }
    if (out_len) {
        *out_len = 0u;
    }
    if (out_exit) {
        *out_exit = -1;
    }
    int pipe_fds[2] = { -1, -1 };
    if (out_buf && pipe(pipe_fds) != 0) {
        return false;
    }
    pid_t pid = fork();
    if (pid < 0) {
        if (out_buf) {
            close(pipe_fds[0]);
            close(pipe_fds[1]);
        }
        return false;
    }
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (!out_buf) {
                dup2(devnull, STDOUT_FILENO);
            }
            if (devnull > STDERR_FILENO) {
                close(devnull);
            }
        }
        if (out_buf) {
            dup2(pipe_fds[1], STDOUT_FILENO);
            close(pipe_fds[0]);
            close(pipe_fds[1]);
        }
        execvp(argv[0], argv);
        _exit(127);
    }

    bool read_ok = true;
    char *buf = NULL;
    size_t len = 0u;
    if (out_buf) {
        close(pipe_fds[1]);
        size_t cap = 4096u;
        buf = malloc(cap);
        if (!buf) {
            read_ok = false;
        }
        bool overflow = false;
        while (read_ok && !overflow) {
            if (len + 1u >= cap) {
                size_t ncap = cap * 2u;
                if (ncap > max_bytes + 1u) {
                    ncap = max_bytes + 1u;
                }
                if (ncap <= cap) {
                    overflow = true;
                    break;
                }
                char *next = realloc(buf, ncap);
                if (!next) {
                    read_ok = false;
                    break;
                }
                buf = next;
                cap = ncap;
            }
            ssize_t n = read(pipe_fds[0], buf + len, cap - len - 1u);
            if (n == 0) {
                break;
            }
            if (n < 0) {
                if (errno == EINTR) {
                    continue;
                }
                read_ok = false;
                break;
            }
            len += (size_t)n;
        }
        close(pipe_fds[0]);
        if (overflow) {
            kill(pid, SIGKILL);
            read_ok = false;
        } else if (buf) {
            buf[len] = '\0';
        }
    }

    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) {
            free(buf);
            return false;
        }
    }
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    if (out_exit) {
        *out_exit = code;
    }
    if (!read_ok) {
        free(buf);
        return false;
    }
    if (out_buf) {
        *out_buf = buf;
        if (out_len) {
            *out_len = len;
        }
    }
    return true;
}

static bool archive_entry_is_safe(const char *entry)
{
    if (!entry || !entry[0]) {
        return true;
    }
    if (entry[0] == '/' || entry[0] == '\\') {
        return false;
    }
    if (isalpha((unsigned char)entry[0]) && entry[1] == ':') {
        return false;
    }
    return !has_parent_segment(entry);
}

static bool validate_archive_listing(char *const argv[], char *err, size_t err_cap)
{
    char *output = NULL;
    size_t len = 0u;
    int exit_code = -1;
    if (!run_cmd(argv, &output, &len, WSAP_ICON_MAX_CMD_BYTES, &exit_code) || exit_code != 0) {
        free(output);
        snprintf(err, err_cap, "Archive validation failed or tool is unavailable");
        return false;
    }
    size_t non_empty = 0u;
    char *p = output;
    while (p && *p) {
        char *nl = strchr(p, '\n');
        if (nl) {
            *nl = '\0';
        }
        size_t l = strlen(p);
        while (l > 0u && p[l - 1u] == '\r') {
            p[--l] = '\0';
        }
        if (l > 0u) {
            non_empty++;
            if (!archive_entry_is_safe(p)) {
                free(output);
                snprintf(err, err_cap, "Archive rejected: unsafe path entry");
                return false;
            }
        }
        p = nl ? (nl + 1) : NULL;
    }
    free(output);
    if (non_empty == 0u) {
        snprintf(err, err_cap, "Archive is empty");
        return false;
    }
    return true;
}

static bool extract_zip_safe(const char *archive,
                             const char *extract_dir,
                             char *err,
                             size_t err_cap)
{
    char *list_argv[] = { "unzip", "-Z1", (char *)archive, NULL };
    if (!validate_archive_listing(list_argv, err, err_cap)) {
        return false;
    }
    char *extract_argv[] = { "unzip", "-q", "-o", (char *)archive, "-d", (char *)extract_dir, NULL };
    int exit_code = -1;
    if (!run_cmd(extract_argv, NULL, NULL, 0u, &exit_code) || exit_code != 0) {
        snprintf(err, err_cap, "Failed to extract zip archive");
        return false;
    }
    return validate_extracted_tree(extract_dir, err, err_cap);
}

static bool extract_tar_gz_safe(const char *archive,
                                const char *extract_dir,
                                char *err,
                                size_t err_cap)
{
    char *list_argv[] = { "tar", "-tzf", (char *)archive, NULL };
    if (!validate_archive_listing(list_argv, err, err_cap)) {
        return false;
    }
    char *extract_argv[] = {
        "tar", "-xzf", (char *)archive, "-C", (char *)extract_dir, "--no-same-owner", NULL
    };
    int exit_code = -1;
    if (!run_cmd(extract_argv, NULL, NULL, 0u, &exit_code) || exit_code != 0) {
        snprintf(err, err_cap, "Failed to extract tar.gz archive");
        return false;
    }
    return validate_extracted_tree(extract_dir, err, err_cap);
}

static char *unwrap_single_top_dir(const char *extract_dir)
{
    DIR *d = opendir(extract_dir);
    if (!d) {
        return dup_str(extract_dir);
    }
    char *only_name = NULL;
    size_t count = 0u;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        count++;
        if (count == 1u) {
            only_name = dup_str(ent->d_name);
        } else {
            free(only_name);
            only_name = NULL;
            break;
        }
    }
    closedir(d);
    if (count == 1u && only_name) {
        char *child = path_join(extract_dir, only_name);
        free(only_name);
        if (child && is_dir(child)) {
            return child;
        }
        free(child);
    }
    free(only_name);
    return dup_str(extract_dir);
}

static bool curl_download(const char *url, const char *dest_file, char *err, size_t err_cap)
{
    if (strncmp(url, "https://", 8u) != 0) {
        snprintf(err, err_cap, "Only HTTPS URLs are supported");
        return false;
    }
    char *argv[] = {
        "curl", "-fsSL", "--max-time", "60", "-o", (char *)dest_file, "--", (char *)url, NULL
    };
    int exit_code = -1;
    if (!run_cmd(argv, NULL, NULL, 0u, &exit_code) || exit_code != 0) {
        snprintf(err, err_cap, "Download failed");
        return false;
    }
    if (!is_regular_file(dest_file)) {
        snprintf(err, err_cap, "Download did not produce a file");
        return false;
    }
    return true;
}

typedef enum archive_kind {
    ARCHIVE_UNKNOWN = 0,
    ARCHIVE_ZIP,
    ARCHIVE_TAR_GZ
} archive_kind;

static archive_kind archive_kind_from_name(const char *path)
{
    const char *q = strpbrk(path, "?#");
    char *clean = q ? dup_strn(path, (size_t)(q - path)) : dup_str(path);
    if (!clean) {
        return ARCHIVE_UNKNOWN;
    }
    archive_kind k = ARCHIVE_UNKNOWN;
    if (ascii_ends_with_ci(clean, ".vsix") || ascii_ends_with_ci(clean, ".zip")) {
        k = ARCHIVE_ZIP;
    } else if (ascii_ends_with_ci(clean, ".tar.gz") || ascii_ends_with_ci(clean, ".tgz")) {
        k = ARCHIVE_TAR_GZ;
    }
    free(clean);
    return k;
}

static archive_kind archive_kind_from_magic(const char *path)
{
    unsigned char hdr[4] = { 0 };
    FILE *f = fopen(path, "rb");
    if (!f) {
        return ARCHIVE_UNKNOWN;
    }
    size_t n = fread(hdr, 1u, sizeof(hdr), f);
    fclose(f);
    if (n >= 4u && hdr[0] == 'P' && hdr[1] == 'K' && hdr[2] == 0x03 && hdr[3] == 0x04) {
        return ARCHIVE_ZIP;
    }
    if (n >= 2u && hdr[0] == 0x1f && hdr[1] == 0x8b) {
        return ARCHIVE_TAR_GZ;
    }
    return ARCHIVE_UNKNOWN;
}

static bool is_valid_ident(const char *s)
{
    if (!s || !s[0] || s[0] == '.' || s[0] == '-') {
        return false;
    }
    if (strstr(s, "..") != NULL) {
        return false;
    }
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (!isalnum(*p) && *p != '.' && *p != '_' && *p != '-') {
            return false;
        }
    }
    return true;
}

static bool is_safe_pack_id(const char *pack_id)
{
    if (!pack_id || !pack_id[0] || pack_id[0] == '.') {
        return false;
    }
    if (strchr(pack_id, '/') != NULL || strchr(pack_id, '\\') != NULL) {
        return false;
    }
    if (strstr(pack_id, "..") != NULL) {
        return false;
    }
    return true;
}

static char *sanitize_slug(const char *raw)
{
    char buf[WSAP_ICON_SLUG_MAX + 1u];
    size_t w = 0u;
    if (raw) {
        for (const unsigned char *p = (const unsigned char *)raw;
             *p && w < WSAP_ICON_SLUG_MAX;
             p++) {
            char c = (isalnum(*p) || *p == '.' || *p == '_' || *p == '-') ? (char)*p : '-';
            if (c == '.' && w > 0u && buf[w - 1u] == '.') {
                continue;
            }
            buf[w++] = c;
        }
    }
    buf[w] = '\0';
    size_t start = 0u;
    while (buf[start] == '.' || buf[start] == '-') {
        start++;
    }
    size_t end = w;
    while (end > start && (buf[end - 1u] == '.' || buf[end - 1u] == '-')) {
        end--;
    }
    if (end <= start) {
        return dup_str("icon-pack");
    }
    char *slug = dup_strn(buf + start, end - start);
    if (!slug || !is_safe_pack_id(slug)) {
        free(slug);
        return dup_str("icon-pack");
    }
    return slug;
}

static char *slug_from_archive_path(const char *path)
{
    const char *q = strpbrk(path, "?#");
    char *clean = q ? dup_strn(path, (size_t)(q - path)) : dup_str(path);
    if (!clean) {
        return dup_str("icon-pack");
    }
    char *base = path_basename_dup(clean);
    free(clean);
    if (!base) {
        return dup_str("icon-pack");
    }
    size_t len = strlen(base);
    if (ascii_ends_with_ci(base, ".tar.gz")) {
        base[len - 7u] = '\0';
    } else if (ascii_ends_with_ci(base, ".vsix")) {
        base[len - 5u] = '\0';
    } else if (ascii_ends_with_ci(base, ".zip") || ascii_ends_with_ci(base, ".tgz")) {
        base[len - 4u] = '\0';
    }
    char *slug = sanitize_slug(base);
    free(base);
    return slug;
}

static bool parse_github_owner_repo(const char *spec, char **out_owner, char **out_repo)
{
    const char *p = spec;
    if (strncmp(p, "https://github.com/", 19u) == 0) {
        p += 19u;
    } else if (strncmp(p, "github.com/", 11u) == 0) {
        p += 11u;
    } else if (strstr(p, "://") != NULL) {
        return false;
    }
    const char *q = strpbrk(p, "?#");
    char *rest = q ? dup_strn(p, (size_t)(q - p)) : dup_str(p);
    if (!rest) {
        return false;
    }
    size_t len = strlen(rest);
    while (len > 0u && rest[len - 1u] == '/') {
        rest[--len] = '\0';
    }
    char *slash = strchr(rest, '/');
    if (!slash || strchr(slash + 1, '/') != NULL) {
        free(rest);
        return false;
    }
    *slash = '\0';
    char *owner = dup_str(rest);
    char *repo = dup_str(slash + 1);
    free(rest);
    if (!owner || !repo) {
        free(owner);
        free(repo);
        return false;
    }
    size_t rlen = strlen(repo);
    if (rlen > 4u && strcmp(repo + rlen - 4u, ".git") == 0) {
        repo[rlen - 4u] = '\0';
    }
    if (!is_valid_ident(owner) || !is_valid_ident(repo)) {
        free(owner);
        free(repo);
        return false;
    }
    *out_owner = owner;
    *out_repo = repo;
    return true;
}

static char *expand_tilde_path(const char *spec)
{
    if (spec[0] == '~' && (spec[1] == '/' || spec[1] == '\0')) {
        const char *home = getenv("HOME");
        if (home && home[0]) {
            return spec[1] == '/' ? path_join(home, spec + 2) : dup_str(home);
        }
    }
    return dup_str(spec);
}

static char *fetch_openvsx_download_url(const char *pub, const char *ext)
{
    size_t cap = strlen(pub) + strlen(ext) + 64u;
    char *api_url = malloc(cap);
    if (!api_url) {
        return NULL;
    }
    snprintf(api_url, cap, "https://open-vsx.org/api/%s/%s/latest", pub, ext);
    char *argv[] = { "curl", "-fsSL", "--max-time", "20", "--", api_url, NULL };
    char *body = NULL;
    size_t body_len = 0u;
    int exit_code = -1;
    bool ok = run_cmd(argv, &body, &body_len, WSAP_ICON_MAX_API_BYTES, &exit_code) &&
              exit_code == 0 && body && body_len > 0u;
    free(api_url);
    if (!ok) {
        free(body);
        return NULL;
    }
    yyjson_doc *doc = yyjson_read(body, body_len, 0);
    free(body);
    if (!doc) {
        return NULL;
    }
    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *files = root ? yyjson_obj_get(root, "files") : NULL;
    const char *dl = json_str(files, "download");
    char *out = (dl && strncmp(dl, "https://", 8u) == 0) ? dup_str(dl) : NULL;
    yyjson_doc_free(doc);
    return out;
}

static void job_set_status(wsap_icon_install_job *job,
                           bool done,
                           bool ok,
                           const char *msg,
                           const char *theme_json)
{
    pthread_mutex_lock(&job->mu);
    job->done = done;
    job->ok = ok;
    if (msg) {
        snprintf(job->msg, sizeof(job->msg), "%s", msg);
    }
    if (theme_json) {
        snprintf(job->theme_json, sizeof(job->theme_json), "%s", theme_json);
    }
    pthread_mutex_unlock(&job->mu);
}

static char *make_stage_dir(const char *dest_root)
{
    pid_t pid = getpid();
    for (int attempt = 0; attempt < 32; attempt++) {
        unsigned long seq = atomic_fetch_add(&g_stage_seq, 1u);
        char name[96];
        snprintf(name, sizeof(name), ".tmp-%ld-%lu", (long)pid, seq);
        char *stage = path_join(dest_root, name);
        if (!stage) {
            return NULL;
        }
        if (mkdir(stage, 0700) == 0) {
            return stage;
        }
        free(stage);
        if (errno != EEXIST) {
            return NULL;
        }
    }
    return NULL;
}

static bool install_execute(wsap_icon_install_job *job,
                            char *err,
                            size_t err_cap,
                            char *out_theme,
                            size_t theme_cap)
{
    char *spec = trim_ascii(job->spec);
    if (!spec || !spec[0]) {
        free(spec);
        snprintf(err, err_cap, "Icon pack specifier is empty");
        return false;
    }

    if (!ensure_dir_p(job->dest_root)) {
        free(spec);
        snprintf(err, err_cap, "Failed to create icon packs directory");
        return false;
    }

    char *stage = make_stage_dir(job->dest_root);
    if (!stage) {
        free(spec);
        snprintf(err, err_cap, "Failed to create staging directory");
        return false;
    }

    char *extract_dir = path_join(stage, "extract");
    char *content_root = NULL;
    char *slug = NULL;
    char *expanded = expand_tilde_path(spec);
    char *owner = NULL;
    char *repo = NULL;
    bool ok = false;

    if (!extract_dir || !expanded) {
        snprintf(err, err_cap, "Out of memory");
        goto cleanup;
    }

    if (is_dir(expanded)) {
        job_set_status(job, false, false, "Copying local icon pack...", NULL);
        char *src_real = realpath(expanded, NULL);
        if (!src_real) {
            snprintf(err, err_cap, "Failed to resolve local directory");
            goto cleanup;
        }
        if (!copy_tree_safe(src_real, src_real, extract_dir, 0, err, err_cap)) {
            free(src_real);
            goto cleanup;
        }
        free(src_real);
        char *base = path_basename_dup(expanded);
        slug = sanitize_slug(base);
        free(base);
        content_root = dup_str(extract_dir);
    } else if (is_regular_file(expanded)) {
        archive_kind kind = archive_kind_from_name(expanded);
        if (kind == ARCHIVE_UNKNOWN) {
            kind = archive_kind_from_magic(expanded);
        }
        if (kind == ARCHIVE_UNKNOWN) {
            snprintf(err, err_cap, "Unsupported archive format");
            goto cleanup;
        }
        if (mkdir(extract_dir, 0700) != 0) {
            snprintf(err, err_cap, "Failed to create extraction directory");
            goto cleanup;
        }
        job_set_status(job, false, false, "Validating and extracting archive...", NULL);
        if (kind == ARCHIVE_ZIP) {
            if (!extract_zip_safe(expanded, extract_dir, err, err_cap)) {
                goto cleanup;
            }
            content_root = dup_str(extract_dir);
        } else {
            if (!extract_tar_gz_safe(expanded, extract_dir, err, err_cap)) {
                goto cleanup;
            }
            content_root = unwrap_single_top_dir(extract_dir);
        }
        slug = slug_from_archive_path(expanded);
    } else if (expanded[0] == '/' ||
               strncmp(expanded, "./", 2u) == 0 ||
               strncmp(expanded, "../", 3u) == 0) {
        snprintf(err, err_cap, "Local path does not exist");
        goto cleanup;
    } else if (strstr(spec, "://") != NULL && strncmp(spec, "https://", 8u) != 0) {
        snprintf(err, err_cap, "Only HTTPS URLs are supported");
        goto cleanup;
    } else if (strncmp(spec, "https://", 8u) == 0 &&
               archive_kind_from_name(spec) != ARCHIVE_UNKNOWN) {
        archive_kind kind = archive_kind_from_name(spec);
        char *dl = path_join(stage, kind == ARCHIVE_ZIP ? "download.zip" : "download.tar.gz");
        if (!dl) {
            snprintf(err, err_cap, "Out of memory");
            goto cleanup;
        }
        job_set_status(job, false, false, "Downloading icon pack...", NULL);
        if (!curl_download(spec, dl, err, err_cap)) {
            free(dl);
            goto cleanup;
        }
        if (mkdir(extract_dir, 0700) != 0) {
            free(dl);
            snprintf(err, err_cap, "Failed to create extraction directory");
            goto cleanup;
        }
        job_set_status(job, false, false, "Validating and extracting archive...", NULL);
        if (kind == ARCHIVE_ZIP) {
            ok = extract_zip_safe(dl, extract_dir, err, err_cap);
            content_root = ok ? dup_str(extract_dir) : NULL;
        } else {
            ok = extract_tar_gz_safe(dl, extract_dir, err, err_cap);
            content_root = ok ? unwrap_single_top_dir(extract_dir) : NULL;
        }
        free(dl);
        if (!ok) {
            goto cleanup;
        }
        ok = false;
        slug = slug_from_archive_path(spec);
    } else if (parse_github_owner_repo(spec, &owner, &repo)) {
        size_t ucap = strlen(owner) + strlen(repo) + 64u;
        char *url = malloc(ucap);
        char *dl = path_join(stage, "github.tar.gz");
        if (!url || !dl) {
            free(url);
            free(dl);
            snprintf(err, err_cap, "Out of memory");
            goto cleanup;
        }
        snprintf(url, ucap, "https://github.com/%s/%s/archive/HEAD.tar.gz", owner, repo);
        job_set_status(job, false, false, "Downloading from GitHub...", NULL);
        if (!curl_download(url, dl, err, err_cap)) {
            free(url);
            free(dl);
            goto cleanup;
        }
        free(url);
        if (mkdir(extract_dir, 0700) != 0) {
            free(dl);
            snprintf(err, err_cap, "Failed to create extraction directory");
            goto cleanup;
        }
        job_set_status(job, false, false, "Validating and extracting archive...", NULL);
        if (!extract_tar_gz_safe(dl, extract_dir, err, err_cap)) {
            free(dl);
            goto cleanup;
        }
        free(dl);
        content_root = unwrap_single_top_dir(extract_dir);
        size_t scap = strlen(owner) + strlen(repo) + 4u;
        char *raw_slug = malloc(scap);
        if (raw_slug) {
            snprintf(raw_slug, scap, "%s-%s", owner, repo);
            slug = sanitize_slug(raw_slug);
            free(raw_slug);
        }
    } else if (strncmp(spec, "https://", 8u) == 0) {
        char *dl = path_join(stage, "download.archive");
        if (!dl) {
            snprintf(err, err_cap, "Out of memory");
            goto cleanup;
        }
        job_set_status(job, false, false, "Downloading icon pack...", NULL);
        if (!curl_download(spec, dl, err, err_cap)) {
            free(dl);
            goto cleanup;
        }
        archive_kind kind = archive_kind_from_magic(dl);
        if (kind == ARCHIVE_UNKNOWN) {
            free(dl);
            snprintf(err, err_cap, "Downloaded file is not a supported zip or tar.gz archive");
            goto cleanup;
        }
        if (mkdir(extract_dir, 0700) != 0) {
            free(dl);
            snprintf(err, err_cap, "Failed to create extraction directory");
            goto cleanup;
        }
        job_set_status(job, false, false, "Validating and extracting archive...", NULL);
        if (kind == ARCHIVE_ZIP) {
            ok = extract_zip_safe(dl, extract_dir, err, err_cap);
            content_root = ok ? dup_str(extract_dir) : NULL;
        } else {
            ok = extract_tar_gz_safe(dl, extract_dir, err, err_cap);
            content_root = ok ? unwrap_single_top_dir(extract_dir) : NULL;
        }
        free(dl);
        if (!ok) {
            goto cleanup;
        }
        ok = false;
        slug = slug_from_archive_path(spec);
    } else if (strchr(spec, '.') != NULL && strchr(spec, '/') == NULL) {
        const char *dot = strchr(spec, '.');
        char *pub = dup_strn(spec, (size_t)(dot - spec));
        char *ext = dup_str(dot + 1);
        if (!is_valid_ident(pub) || !is_valid_ident(ext)) {
            free(pub);
            free(ext);
            snprintf(err, err_cap, "Invalid extension identifier");
            goto cleanup;
        }
        job_set_status(job, false, false, "Querying Open VSX...", NULL);
        char *dl_url = fetch_openvsx_download_url(pub, ext);
        if (!dl_url) {
            size_t ucap = strlen(pub) * 2u + strlen(ext) + 160u;
            dl_url = malloc(ucap);
            if (dl_url) {
                snprintf(dl_url, ucap,
                         "https://%s.gallery.vsassets.io/_apis/public/gallery/publisher/%s/"
                         "extension/%s/latest/assetbyname/Microsoft.VisualStudio.Services.VSIXPackage",
                         pub, pub, ext);
            }
        }
        char *dl = path_join(stage, "extension.vsix");
        if (!dl_url || !dl) {
            free(dl_url);
            free(dl);
            free(pub);
            free(ext);
            snprintf(err, err_cap, "Out of memory");
            goto cleanup;
        }
        job_set_status(job, false, false, "Downloading extension package...", NULL);
        bool downloaded = curl_download(dl_url, dl, err, err_cap);
        free(dl_url);
        if (!downloaded) {
            free(dl);
            free(pub);
            free(ext);
            goto cleanup;
        }
        if (mkdir(extract_dir, 0700) != 0) {
            free(dl);
            free(pub);
            free(ext);
            snprintf(err, err_cap, "Failed to create extraction directory");
            goto cleanup;
        }
        job_set_status(job, false, false, "Validating and extracting package...", NULL);
        bool extracted = extract_zip_safe(dl, extract_dir, err, err_cap);
        free(dl);
        if (!extracted) {
            free(pub);
            free(ext);
            goto cleanup;
        }
        content_root = dup_str(extract_dir);
        slug = sanitize_slug(spec);
        free(pub);
        free(ext);
    } else {
        snprintf(err, err_cap, "Unrecognized icon pack specifier");
        goto cleanup;
    }

    if (!content_root || !slug) {
        snprintf(err, err_cap, "Out of memory");
        goto cleanup;
    }
    char *staged_theme = find_theme_in_dir(content_root);
    if (!staged_theme) {
        snprintf(err, err_cap, "No valid VS Code or Zed icon theme found");
        goto cleanup;
    }
    free(staged_theme);

    char *final_dir = path_join(job->dest_root, slug);
    if (!final_dir) {
        snprintf(err, err_cap, "Out of memory");
        goto cleanup;
    }
    char *backup_dir = NULL;
    if (is_dir(final_dir) || is_regular_file(final_dir)) {
        backup_dir = path_join(stage, "old");
        if (!backup_dir || rename(final_dir, backup_dir) != 0) {
            free(backup_dir);
            free(final_dir);
            snprintf(err, err_cap, "Failed to replace existing icon pack");
            goto cleanup;
        }
    }
    if (rename(content_root, final_dir) != 0) {
        if (backup_dir) {
            (void)rename(backup_dir, final_dir);
        }
        free(backup_dir);
        free(final_dir);
        snprintf(err, err_cap, "Failed to move icon pack into destination");
        goto cleanup;
    }
    free(backup_dir);

    char *final_theme = find_theme_in_dir(final_dir);
    free(final_dir);
    if (!final_theme) {
        snprintf(err, err_cap, "Installed icon pack is missing its theme file");
        goto cleanup;
    }
    snprintf(out_theme, theme_cap, "%s", final_theme);
    free(final_theme);
    ok = true;

cleanup:
    free(owner);
    free(repo);
    free(slug);
    free(content_root);
    free(expanded);
    free(extract_dir);
    rm_rf(stage);
    free(stage);
    free(spec);
    return ok;
}

static void *install_worker(void *arg)
{
    wsap_icon_install_job *job = arg;
    char err[WSAP_ICON_MSG_CAP];
    char theme_json[PATH_MAX];
    err[0] = '\0';
    theme_json[0] = '\0';
    bool ok = install_execute(job, err, sizeof(err), theme_json, sizeof(theme_json));
    if (ok) {
        job_set_status(job, true, true, "Icon pack installed", theme_json);
    } else {
        job_set_status(job, true, false,
                       err[0] ? err : "Icon pack installation failed", "");
    }
    return NULL;
}

wsap_icon_install_job *wsap_icon_pack_install_async(const char *spec, const char *dest_root)
{
    if (!spec) {
        return NULL;
    }
    wsap_icon_install_job *job = calloc(1u, sizeof(*job));
    if (!job) {
        return NULL;
    }
    if (pthread_mutex_init(&job->mu, NULL) != 0) {
        free(job);
        return NULL;
    }
    job->spec = dup_str(spec);
    job->dest_root = (dest_root && dest_root[0]) ? dup_str(dest_root) : wsap_icon_packs_dir();
    if (!job->spec || !job->dest_root) {
        job_set_status(job, true, false,
                       !job->dest_root ? "Cannot determine icon packs directory" : "Out of memory",
                       "");
        return job;
    }
    snprintf(job->msg, sizeof(job->msg), "Starting installation...");
    if (pthread_create(&job->thread, NULL, install_worker, job) != 0) {
        job_set_status(job, true, false, "Failed to start installation thread", "");
        return job;
    }
    job->thread_started = true;
    return job;
}

bool wsap_icon_pack_install_poll(wsap_icon_install_job *job,
                                 bool *out_done,
                                 bool *out_ok,
                                 char *out_msg, size_t msg_cap,
                                 char *out_theme_json, size_t theme_cap)
{
    if (!job) {
        if (out_done) {
            *out_done = true;
        }
        if (out_ok) {
            *out_ok = false;
        }
        if (out_msg && msg_cap > 0u) {
            out_msg[0] = '\0';
        }
        if (out_theme_json && theme_cap > 0u) {
            out_theme_json[0] = '\0';
        }
        return false;
    }
    pthread_mutex_lock(&job->mu);
    if (out_done) {
        *out_done = job->done;
    }
    if (out_ok) {
        *out_ok = job->ok;
    }
    if (out_msg && msg_cap > 0u) {
        snprintf(out_msg, msg_cap, "%s", job->msg);
    }
    if (out_theme_json && theme_cap > 0u) {
        snprintf(out_theme_json, theme_cap, "%s", job->theme_json);
    }
    pthread_mutex_unlock(&job->mu);
    return true;
}

void wsap_icon_pack_install_destroy(wsap_icon_install_job *job)
{
    if (!job) {
        return;
    }
    if (job->thread_started) {
        pthread_join(job->thread, NULL);
    }
    pthread_mutex_destroy(&job->mu);
    free(job->spec);
    free(job->dest_root);
    free(job);
}

bool wsap_icon_pack_remove(const char *pack_id)
{
    if (!is_safe_pack_id(pack_id)) {
        return false;
    }
    char *root = wsap_icon_packs_dir();
    if (!root) {
        return false;
    }
    char *target = path_join(root, pack_id);
    if (!target) {
        free(root);
        return false;
    }
    struct stat st;
    if (lstat(target, &st) != 0) {
        free(target);
        free(root);
        return false;
    }
    bool ok = false;
    if (S_ISLNK(st.st_mode)) {
        ok = (unlink(target) == 0);
    } else {
        char *root_real = realpath(root, NULL);
        char *target_real = realpath(target, NULL);
        if (root_real && target_real &&
            is_path_within(root_real, target_real) &&
            strcmp(root_real, target_real) != 0) {
            ok = rm_rf(target_real);
        }
        free(root_real);
        free(target_real);
    }
    free(target);
    free(root);
    return ok;
}
