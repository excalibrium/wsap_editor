#define _XOPEN_SOURCE 700

#include "ide/config_file.h"
#include "editor/file.h"
#include "platform/path.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

char *wsap_config_read(const char *path, size_t *length)
{
    struct editor_file_state state;
    return editor_file_read_limited(path, 16u * 1024u * 1024u, length, &state);
}

const char *wsap_config_string(const yyjson_val *value)
{
    const char *text = yyjson_get_str(value);
    return text && strlen(text) == yyjson_get_len(value) ? text : NULL;
}

bool wsap_config_key_changed(const yyjson_val *before, const yyjson_val *after, const char *key)
{
    yyjson_val *a = yyjson_obj_get(before, key);
    yyjson_val *b = yyjson_obj_get(after, key);
    if (!a || !b) return a != b;
    if (yyjson_is_int(a) && yyjson_is_int(b)) {
        if (yyjson_is_sint(a) && yyjson_is_sint(b)) return yyjson_get_sint(a) != yyjson_get_sint(b);
        if (yyjson_is_uint(a) && yyjson_is_uint(b)) return yyjson_get_uint(a) != yyjson_get_uint(b);
        if (yyjson_is_sint(a)) return yyjson_get_sint(a) < 0 || (uint64_t)yyjson_get_sint(a) != yyjson_get_uint(b);
        return yyjson_get_sint(b) < 0 || yyjson_get_uint(a) != (uint64_t)yyjson_get_sint(b);
    }
    if (yyjson_is_num(a) && yyjson_is_num(b)) return yyjson_get_num(a) != yyjson_get_num(b);
    return !yyjson_equals(a, b);
}

bool wsap_config_prepare_path(const char *path)
{
    if (!path || !*path) return false;
    char *copy = strdup(path);
    if (!copy) return false;
#ifdef _WIN32
    for (char *p = copy; *p; ++p)
        if (*p == '\\') *p = '/';
#endif
    for (char *p = copy + (wsap_drive_path(copy) ? 3 : 1); *p; ++p) {
        if (*p != '/') continue;
        *p = '\0';
        struct stat st;
        if (mkdir(copy, 0755) != 0 &&
            (errno != EEXIST || stat(copy, &st) != 0 || !S_ISDIR(st.st_mode))) {
            free(copy);
            return false;
        }
        *p = '/';
    }
    free(copy);
    return true;
}

static bool write_json(const char *path, const char *json, size_t length)
{
    struct stat st;
    bool exists = stat(path, &st) == 0;
    if (exists ? !S_ISREG(st.st_mode) : errno != ENOENT) return false;

    struct editor_file_state before = {0};
    if (exists && !editor_file_state_get(path, &before)) return false;
    /* Replacing an inode would disconnect the other names of a hard link. */
    if (exists && st.st_nlink > 1)
        return editor_file_save_checked(path, json, length, &before, NULL);

    size_t capacity = strlen(path) + sizeof(".XXXXXX");
    char *tmp = malloc(capacity);
    if (!tmp) return false;
    snprintf(tmp, capacity, "%s.XXXXXX", path);
    int fd = mkstemp(tmp);
    bool saved = false;
    if (fd >= 0) {
        FILE *file = fdopen(fd, "wb");
        if (file) {
            bool written = fwrite(json, 1, length, file) == length;
            if (written) written = fflush(file) == 0;
#ifndef _WIN32
            if (written && exists) written = fchmod(fd, st.st_mode & 0777) == 0;
            while (written && fsync(fd) != 0) {
                if (errno != EINTR) {
                    written = false;
                    break;
                }
            }
#endif
            saved = fclose(file) == 0 && written &&
                    editor_file_check(&before, path) == EDITOR_FILE_UNCHANGED &&
                    rename(tmp, path) == 0;
        } else {
            close(fd);
        }
        if (!saved) unlink(tmp);
    }
    free(tmp);
    return saved;
}

bool wsap_config_write_json(const char *path, yyjson_mut_doc *doc)
{
    if (!doc || !wsap_config_prepare_path(path)) return false;
    struct stat st;
    char *target = NULL;
    if (lstat(path, &st) == 0 && S_ISLNK(st.st_mode)) {
        target = realpath(path, NULL);
        if (!target) return false;
    }
    size_t length;
    char *json = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY_TWO_SPACES, &length);
    bool saved = json && write_json(target ? target : path, json, length);
    free(json);
    free(target);
    return saved;
}
