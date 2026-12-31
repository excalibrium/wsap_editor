#include "platform/win32/utf.h"

#include <windows.h>
#include <errno.h>
#include <stdlib.h>
#include <wchar.h>

wchar_t *wsap_wide(const char *text)
{
    if (!text) {
        errno = EINVAL;
        return NULL;
    }
    int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, NULL, 0);
    if (!count) {
        errno = EILSEQ;
        return NULL;
    }
    wchar_t *wide = malloc((size_t)count * sizeof(*wide));
    if (wide && !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text, -1, wide, count)) {
        free(wide);
        errno = EILSEQ;
        return NULL;
    }
    return wide;
}

wchar_t *wsap_native_path(const char *path)
{
    wchar_t *wide = wsap_wide(path);
    if (!wide) return NULL;
    for (wchar_t *p = wide; *p; ++p)
        if (*p == L'/') *p = L'\\';
    if (wcslen(wide) < MAX_PATH - 12 || !wcsncmp(wide, L"\\\\?\\", 4))
        return wide;

    /* The extended path prefix disables normalization. Resolve . and .. first. */
    DWORD required = GetFullPathNameW(wide, 0, NULL, NULL);
    wchar_t *out = required ? malloc(((size_t)required + 8) * sizeof(*out)) : NULL;
    DWORD n = out ? GetFullPathNameW(wide, required, out + 8, NULL) : 0;
    free(wide);
    if (!n || n >= required) {
        free(out);
        errno = ENAMETOOLONG;
        return NULL;
    }
    if (out[8] == L'\\' && out[9] == L'\\') {
        memmove(out + 8, out + 10, (n - 1) * sizeof(*out));
        memcpy(out, L"\\\\?\\UNC\\", 8 * sizeof(*out));
    } else {
        memmove(out + 4, out + 8, (n + 1) * sizeof(*out));
        memcpy(out, L"\\\\?\\", 4 * sizeof(*out));
    }
    return out;
}

char *wsap_utf8(const wchar_t *text)
{
    if (!text) {
        errno = EINVAL;
        return NULL;
    }
    int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1, NULL, 0, NULL, NULL);
    if (!count) {
        errno = EILSEQ;
        return NULL;
    }
    char *utf8 = malloc((size_t)count);
    if (utf8 && !WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text, -1, utf8, count, NULL, NULL)) {
        free(utf8);
        errno = EILSEQ;
        return NULL;
    }
    return utf8;
}

char *wsap_forward_slashes(char *path)
{
    if (path) {
        for (char *p = path; *p; ++p)
            if (*p == '\\') *p = '/';
    }
    return path;
}

int wsap_file_error(unsigned long code)
{
    switch (code) {
    case ERROR_PATH_NOT_FOUND: case ERROR_FILE_NOT_FOUND: case ERROR_INVALID_DRIVE:
        errno = ENOENT; break;
    case ERROR_DIRECTORY: errno = ENOTDIR; break;
    case ERROR_DIR_NOT_EMPTY: errno = ENOTEMPTY; break;
    case ERROR_ALREADY_EXISTS: case ERROR_FILE_EXISTS: errno = EEXIST; break;
    case ERROR_ACCESS_DENIED: case ERROR_SHARING_VIOLATION: case ERROR_LOCK_VIOLATION:
    case ERROR_WRITE_PROTECT: case ERROR_PRIVILEGE_NOT_HELD: errno = EACCES; break;
    case ERROR_DISK_FULL: case ERROR_HANDLE_DISK_FULL: errno = ENOSPC; break;
    case ERROR_FILENAME_EXCED_RANGE: errno = ENAMETOOLONG; break;
    case ERROR_NOT_SAME_DEVICE: errno = EXDEV; break;
    case ERROR_NOT_ENOUGH_MEMORY: case ERROR_OUTOFMEMORY: errno = ENOMEM; break;
    case ERROR_INVALID_PARAMETER: case ERROR_INVALID_NAME: errno = EINVAL; break;
    case ERROR_TOO_MANY_OPEN_FILES: errno = EMFILE; break;
    case ERROR_BROKEN_PIPE: case ERROR_NO_DATA: errno = EPIPE; break;
    default: errno = EIO; break;
    }
    return -1;
}
