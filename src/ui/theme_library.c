#define _POSIX_C_SOURCE 200809L

#include "ui/theme_import.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <yyjson.h>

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
    if (!valid_text(name, sizeof(entry->name)) || !valid_text(source, sizeof(entry->source))) {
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

static wsap_theme_entry *decode(yyjson_val *row)
{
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
    for (size_t i = 0; i < 20; i++) {
        if (!read_color(yyjson_arr_get(tok, i), &t.tok[i])) return NULL;
    }
    for (size_t i = 0; i < 16; i++) {
        yyjson_val *v = yyjson_arr_get(ansi, i);
        if (!yyjson_is_uint(v) || yyjson_get_uint(v) > UINT32_MAX) return NULL;
        t.ansi[i] = (uint32_t)yyjson_get_uint(v);
    }
    return wsap_theme_entry_new(&t, yyjson_get_str(yyjson_obj_get(row, "name")),
                                yyjson_get_str(yyjson_obj_get(row, "source")));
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
    for (size_t i = 0; i < 20; i++) {
        if (!yyjson_mut_arr_add_uint(doc, tok, wui_tk_color_to_argb32(t->tok[i]))) return false;
    }
    for (size_t i = 0; i < 16; i++) {
        if (!yyjson_mut_arr_add_uint(doc, ansi, t->ansi[i])) return false;
    }
    return true;
}

static bool load_store(const char *path, wsap_theme_entry **list)
{
    struct stat st;
    if (stat(path, &st) != 0) return errno == ENOENT;
    if (!S_ISREG(st.st_mode) || st.st_size > STORE_LIMIT) return false;
    yyjson_doc *doc = yyjson_read_file(path, 0, NULL, NULL);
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

static bool replace_file(char *path, const char *data, size_t len)
{
    for (char *p = path + 1; *p; p++) {
        if (*p != '/') continue;
        *p = 0;
        bool ok = mkdir(path, 0700) == 0 || errno == EEXIST;
        *p = '/';
        if (!ok) return false;
    }
    char tmp[PATH_MAX + 8];
    snprintf(tmp, sizeof(tmp), "%s.XXXXXX", path);
    int fd = mkstemp(tmp);
    if (fd < 0) return false;
    bool ok = write(fd, data, len) == (ssize_t)len;
    if (close(fd) != 0) ok = false;
    if (ok && rename(tmp, path) == 0) return true;
    unlink(tmp);
    return false;
}

bool wsap_theme_install(wsap_theme_entry **library, const wsap_theme_entry *entry)
{
    char path[PATH_MAX];
    wsap_theme_entry *saved = NULL;
    if (!library || !entry || !store_path(path) || !load_store(path, &saved)) return false;
    wsap_theme_entry *copy = wsap_theme_entry_new(&entry->theme, entry->name, entry->source);
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *rows = yyjson_mut_arr(doc);
    yyjson_mut_doc_set_root(doc, rows);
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
