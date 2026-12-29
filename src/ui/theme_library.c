#define _POSIX_C_SOURCE 200809L

#include "ui/theme_import.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <yyjson.h>

#ifndef O_DIRECTORY
#define O_DIRECTORY 0
#endif

#define STORE_LIMIT (2u * 1024u * 1024u)
#define THEME_LIMIT 512u

static bool valid_text(const char *s, size_t cap)
{
    if (!s || !*s || strlen(s) >= cap) return false;
    for (; *s; s++) {
        if ((unsigned char)*s < 32 || *s == 127) return false;
    }
    return true;
}

wsap_theme_entry *wsap_theme_entry_new(const wsap_theme *theme, const char *name,
                                        const char *source)
{
    wsap_theme_entry *entry;
    if (!theme || !valid_text(name, sizeof(entry->name)) ||
        !valid_text(source, sizeof(entry->source))) {
        return NULL;
    }
    entry = calloc(1, sizeof(*entry));
    if (!entry) return NULL;
    snprintf(entry->name, sizeof(entry->name), "%s", name);
    snprintf(entry->source, sizeof(entry->source), "%s", source);
    snprintf(entry->key, sizeof(entry->key), "%s / %s", source, name);
    entry->theme = *theme;
    entry->theme.name = entry->name;
    entry->theme.key = entry->key;
    return entry;
}

void wsap_theme_entries_free(wsap_theme_entry *list)
{
    while (list) {
        wsap_theme_entry *next = list->next;
        free(list);
        list = next;
    }
}

const wsap_theme *wsap_theme_resolve(const wsap_theme_entry *library, const char *key)
{
    for (const wsap_theme_entry *e = library; key && e; e = e->next) {
        if (!strcmp(e->key, key)) return &e->theme;
    }
    return wsap_theme_find(key);
}

static bool store_path(char path[PATH_MAX])
{
    const char *xdg = getenv("XDG_DATA_HOME");
    const char *home = getenv("HOME");
    if ((!xdg || !*xdg) && (!home || !*home)) return false;
    int n = snprintf(path, PATH_MAX, "%s%s/wsap_editor/themes/installed.json",
                     xdg && *xdg ? xdg : home, xdg && *xdg ? "" : "/.local/share");
    return n > 0 && n < PATH_MAX;
}

/* The on-disk format stores named ARGB colors, independent of struct padding. */
#define PALETTE_FIELDS(X) \
    X(bg) X(surface) X(panel) X(elevated) X(border) X(fg) X(fg_muted) \
    X(accent) X(accent_hover) X(accent_fg) X(hover) X(active) X(selection) \
    X(find_match) X(find_active) X(line_active) X(gutter_fg) X(gutter_active_fg) \
    X(caret) X(error) X(warning) X(info) X(hint) X(git_added) X(git_modified) \
    X(git_deleted) X(whitespace)

#define DIFF_FIELDS(X) X(diff_added) X(diff_modified) X(diff_deleted)

static bool read_color(yyjson_val *v, wui_tk_color *out)
{
    if (!yyjson_is_uint(v) || yyjson_get_uint(v) > UINT32_MAX) return false;
    *out = wui_tk_color_from_argb32((uint32_t)yyjson_get_uint(v));
    return true;
}

static const char *read_string(yyjson_val *row, const char *key)
{
    yyjson_val *v = yyjson_obj_get(row, key);
    const char *s = yyjson_get_str(v);
    return s && strlen(s) == yyjson_get_len(v) ? s : NULL;
}

static wsap_theme_entry *decode(yyjson_val *row)
{
    if (!yyjson_is_obj(row)) return NULL;
    wsap_theme t = { 0 };
    yyjson_val *dark = yyjson_obj_get(row, "dark");
    if (!yyjson_is_bool(dark)) return NULL;
    t.dark = yyjson_get_bool(dark);
#define READ_FIELD(f) if (!read_color(yyjson_obj_get(row, #f), &t.f)) return NULL;
    PALETTE_FIELDS(READ_FIELD)
#undef READ_FIELD
    /* Earlier installations stored one shared set of Git colors. */
#define READ_DIFF(f) if (yyjson_obj_get(row, #f) && !read_color(yyjson_obj_get(row, #f), &t.f)) return NULL;
    DIFF_FIELDS(READ_DIFF)
#undef READ_DIFF
    yyjson_val *tok = yyjson_obj_get(row, "tok");
    yyjson_val *ansi = yyjson_obj_get(row, "ansi");
    if (!yyjson_is_arr(tok) || !yyjson_is_arr(ansi)) return NULL;
    for (size_t i = 0; i < 20; i++) {
        if (!read_color(yyjson_arr_get(tok, i), &t.tok[i])) return NULL;
    }
    for (size_t i = 0; i < 16; i++) {
        yyjson_val *v = yyjson_arr_get(ansi, i);
        if (!yyjson_is_uint(v) || yyjson_get_uint(v) > UINT32_MAX) return NULL;
        t.ansi[i] = (uint32_t)yyjson_get_uint(v);
    }
    return wsap_theme_entry_new(&t, read_string(row, "name"), read_string(row, "source"));
}

static bool encode(yyjson_mut_doc *doc, yyjson_mut_val *array, const wsap_theme_entry *e)
{
    const wsap_theme *t = &e->theme;
    yyjson_mut_val *row = yyjson_mut_arr_add_obj(doc, array);
    if (!row || !yyjson_mut_obj_add_str(doc, row, "name", e->name) ||
        !yyjson_mut_obj_add_str(doc, row, "source", e->source) ||
        !yyjson_mut_obj_add_bool(doc, row, "dark", t->dark)) return false;
#define WRITE_FIELD(f) if (!yyjson_mut_obj_add_uint(doc, row, #f, wui_tk_color_to_argb32(t->f))) return false;
    PALETTE_FIELDS(WRITE_FIELD)
#define WRITE_DIFF(f) if (t->f.a) { WRITE_FIELD(f) }
    DIFF_FIELDS(WRITE_DIFF)
#undef WRITE_DIFF
#undef WRITE_FIELD
    yyjson_mut_val *tok = yyjson_mut_obj_add_arr(doc, row, "tok");
    yyjson_mut_val *ansi = yyjson_mut_obj_add_arr(doc, row, "ansi");
    if (!tok || !ansi) return false;
    for (size_t i = 0; i < 20; i++) {
        if (!yyjson_mut_arr_add_uint(doc, tok, wui_tk_color_to_argb32(t->tok[i]))) return false;
    }
    for (size_t i = 0; i < 16; i++) {
        if (!yyjson_mut_arr_add_uint(doc, ansi, t->ansi[i])) return false;
    }
    return true;
}

static bool read_store_file(const char *path, char **out_data, size_t *out_len, bool *missing)
{
    *out_data = NULL;
    *out_len = 0u;
    *missing = false;
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        if (errno == ENOENT) {
            *missing = true;
            return true;
        }
        return false;
    }
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
        (uint64_t)st.st_size > STORE_LIMIT) {
        close(fd);
        return false;
    }
    size_t cap = st.st_size > 0 ? (size_t)st.st_size : 4096u;
    if (cap > STORE_LIMIT) cap = STORE_LIMIT;
    char *buf = malloc(cap + 1u);
    if (!buf) {
        close(fd);
        return false;
    }
    size_t got = 0u;
    for (;;) {
        if (got == cap) {
            if (cap == STORE_LIMIT) {
                char extra;
                ssize_t n;
                do {
                    n = read(fd, &extra, 1u);
                } while (n < 0 && errno == EINTR);
                if (n != 0) {
                    free(buf);
                    close(fd);
                    return false;
                }
                break;
            }
            size_t next = cap <= STORE_LIMIT / 2u ? cap * 2u : STORE_LIMIT;
            char *grown = realloc(buf, next + 1u);
            if (!grown) {
                free(buf);
                close(fd);
                return false;
            }
            buf = grown;
            cap = next;
        }
        ssize_t n = read(fd, buf + got, cap - got);
        if (n < 0) {
            if (errno == EINTR) continue;
            free(buf);
            close(fd);
            return false;
        }
        if (n == 0) break;
        got += (size_t)n;
    }
    close(fd);
    buf[got] = '\0';
    *out_data = buf;
    *out_len = got;
    return true;
}

static bool load_store(const char *path, wsap_theme_entry **list)
{
    char *data = NULL;
    size_t len = 0u;
    bool missing = false;
    if (!read_store_file(path, &data, &len, &missing)) return false;
    if (missing) return true;
    yyjson_doc *doc = yyjson_read(data, len, 0);
    free(data);
    yyjson_val *array = yyjson_doc_get_root(doc);
    bool ok = yyjson_is_arr(array) && yyjson_arr_size(array) <= THEME_LIMIT;
    wsap_theme_entry **tail = list;
    if (ok) {
        size_t i, n;
        yyjson_val *row;
        yyjson_arr_foreach(array, i, n, row) {
            *tail = decode(row);
            if (!*tail) {
                ok = false;
                break;
            }
            tail = &(*tail)->next;
        }
    }
    yyjson_doc_free(doc);
    if (!ok) {
        wsap_theme_entries_free(*list);
        *list = NULL;
    }
    return ok;
}

wsap_theme_entry *wsap_theme_library_load(void)
{
    char path[PATH_MAX];
    wsap_theme_entry *list = NULL;
    if (store_path(path)) load_store(path, &list);
    return list;
}

static void sync_parent_dir(const char *path)
{
    const char *slash = strrchr(path, '/');
    char dir[PATH_MAX];
    if (!slash) {
        snprintf(dir, sizeof(dir), ".");
    } else {
        size_t n = slash == path ? 1u : (size_t)(slash - path);
        if (n >= sizeof(dir)) return;
        memcpy(dir, path, n);
        dir[n] = '\0';
    }
    int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd < 0) return;
    while (fsync(dfd) != 0 && errno == EINTR) {}
    close(dfd);
}

static bool replace_file(char *path, const char *data, size_t len)
{
    if (!path || !path[0] || (!data && len > 0u)) return false;
    for (char *p = path + 1; *p; p++) {
        if (*p != '/') continue;
        *p = '\0';
        bool ok = mkdir(path, 0700) == 0 || errno == EEXIST;
        *p = '/';
        if (!ok) return false;
    }
    static atomic_uint tmp_seq = 0u;
    char tmp[PATH_MAX + 64];
    int fd = -1;
    long pid = (long)getpid();
    for (unsigned attempt = 0u; attempt < 64u; attempt++) {
        unsigned seq = atomic_fetch_add_explicit(&tmp_seq, 1u, memory_order_relaxed);
        int n = snprintf(tmp, sizeof(tmp), "%s.tmp.%ld.%u", path, pid, seq);
        if (n < 0 || (size_t)n >= sizeof(tmp)) return false;
        fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (fd >= 0) break;
        if (errno != EEXIST) return false;
    }
    if (fd < 0) return false;

    size_t written = 0u;
    bool ok = true;
    while (written < len) {
        ssize_t n = write(fd, data + written, len - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        if (n == 0) {
            errno = EIO;
            ok = false;
            break;
        }
        written += (size_t)n;
    }
    while (ok && fsync(fd) != 0) {
        if (errno == EINTR) continue;
        ok = false;
        break;
    }
    if (close(fd) != 0) ok = false;
    if (ok && rename(tmp, path) == 0) {
        sync_parent_dir(path);
        return true;
    }
    unlink(tmp);
    return false;
}

bool wsap_theme_install(wsap_theme_entry **library, const wsap_theme_entry *entry)
{
    char path[PATH_MAX];
    wsap_theme_entry *saved = NULL;
    if (!library || !entry || !store_path(path) || !load_store(path, &saved)) return false;
    wsap_theme_entry *copy = wsap_theme_entry_new(&entry->theme, entry->name, entry->source);
    yyjson_mut_doc *doc = copy ? yyjson_mut_doc_new(NULL) : NULL;
    yyjson_mut_val *rows = doc ? yyjson_mut_arr(doc) : NULL;
    if (doc && rows) yyjson_mut_doc_set_root(doc, rows);
    bool ok = copy && rows && encode(doc, rows, entry);
    for (wsap_theme_entry *e = saved; ok && e; e = e->next) {
        if (strcmp(e->key, entry->key)) ok = encode(doc, rows, e);
    }
    size_t len = 0;
    char *data = ok && yyjson_mut_arr_size(rows) <= THEME_LIMIT
        ? yyjson_mut_write(doc, 0, &len) : NULL;
    ok = data && len <= STORE_LIMIT && replace_file(path, data, len);
    free(data);
    yyjson_mut_doc_free(doc);
    wsap_theme_entries_free(saved);
    if (ok) {
        for (wsap_theme_entry *e = *library; e; e = e->next) {
            if (strcmp(e->key, entry->key)) continue;
            e->theme = entry->theme;
            e->theme.name = e->name;
            e->theme.key = e->key;
            free(copy);
            return true;
        }
        copy->next = *library;
        *library = copy;
    } else {
        free(copy);
    }
    return ok;
}
