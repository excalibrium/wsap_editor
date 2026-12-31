#define _POSIX_C_SOURCE 200809L

#include "platform/fd_io.h"
#include "ide/snippets.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef WSAP_HAS_LIBARCHIVE
#include <archive.h>
#include <archive_entry.h>
#endif

#include <yyjson.h>

#define WSAP_VSIX_MAX_ARCHIVE_BYTES (64u * 1024u * 1024u)
#define WSAP_VSIX_MAX_READ_BUDGET (8u * 1024u * 1024u)
#define WSAP_VSIX_MAX_PACKAGE_BYTES (1024u * 1024u)
#define WSAP_VSIX_MAX_SNIPPET_FILE_BYTES (1024u * 1024u)
#define WSAP_VSIX_MAX_STORE_BYTES (4u * 1024u * 1024u)
#define WSAP_VSIX_MAX_ENTRIES 4096u
#define WSAP_VSIX_MAX_CONTRIB_FILES 64u
#define WSAP_VSIX_MAX_SNIPPETS 512u
#define WSAP_VSIX_MAX_PATH 512u
#define WSAP_VSIX_MAX_LANG 64u
#define WSAP_VSIX_MAX_SCOPE 256u
#define WSAP_VSIX_MAX_TEXT 256u
#define WSAP_SNIPPET_MAX_BODY (64u * 1024u)
#define WSAP_SNIPPET_MAX_STOPS 128u
#define WSAP_SNIPPET_MAX_DEPTH 16u

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

/* ---- Small string and path helpers ---- */

static char *slice_dup(const char *s, size_t n)
{
    char *out = malloc(n + 1u);
    if (!out) return NULL;
    if (n > 0u) memcpy(out, s, n);
    out[n] = '\0';
    return out;
}

static char *str_dup_or_null(const char *s)
{
    return s ? strdup(s) : NULL;
}

static char *path_join(const char *a, const char *b)
{
    if (!a || !b) return NULL;
    size_t al = strlen(a);
    size_t bl = strlen(b);
    bool slash = al > 0u && a[al - 1u] != '/';
    char *out = malloc(al + (slash ? 1u : 0u) + bl + 1u);
    if (!out) return NULL;
    memcpy(out, a, al);
    size_t pos = al;
    if (slash) out[pos++] = '/';
    memcpy(out + pos, b, bl);
    out[pos + bl] = '\0';
    return out;
}

static char *strip_trailing_slashes(const char *s)
{
    size_t n = strlen(s);
    while (n > 1u && s[n - 1u] == '/') n--;
    return slice_dup(s, n);
}

static void copy_lower_trimmed(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0u) return;
    dst[0] = '\0';
    if (!src) return;
    while (*src && isspace((unsigned char)*src)) src++;
    size_t len = strlen(src);
    while (len > 0u && isspace((unsigned char)src[len - 1u])) len--;
    if (len >= cap) len = cap - 1u;
    for (size_t i = 0u; i < len; i++) {
        dst[i] = (char)tolower((unsigned char)src[i]);
    }
    dst[len] = '\0';
}

#ifdef WSAP_HAS_LIBARCHIVE

static void copy_trimmed(char *dst, size_t cap, const char *src)
{
    if (!dst || cap == 0u) return;
    dst[0] = '\0';
    if (!src) return;
    while (*src && isspace((unsigned char)*src)) src++;
    size_t len = strlen(src);
    while (len > 0u && isspace((unsigned char)src[len - 1u])) len--;
    if (len >= cap) len = cap - 1u;
    memcpy(dst, src, len);
    dst[len] = '\0';
}

static const char *path_basename(const char *path)
{
    if (!path) return "";
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

static bool mkdir_p(const char *path)
{
    if (!path || !path[0]) return false;
    char buf[PATH_MAX];
    if (strlen(path) >= sizeof(buf)) return false;
    snprintf(buf, sizeof(buf), "%s", path);
    size_t len = strlen(buf);
    while (len > 1u && buf[len - 1u] == '/') buf[--len] = '\0';
    for (char *p = buf + 1; *p; p++) {
        if (*p != '/') continue;
        *p = '\0';
        if (mkdir(buf, 0755) != 0 && errno != EEXIST) return false;
        *p = '/';
    }
    if (mkdir(buf, 0755) != 0 && errno != EEXIST) return false;
    struct stat st;
    return stat(buf, &st) == 0 && S_ISDIR(st.st_mode);
}

#endif /* WSAP_HAS_LIBARCHIVE */

/* ---- Report diagnostics ---- */

#if defined(__GNUC__) || defined(__clang__)
#define WSAP_SNIPPET_PRINTF(fmt_idx, arg_idx) __attribute__((format(printf, fmt_idx, arg_idx)))
#else
#define WSAP_SNIPPET_PRINTF(fmt_idx, arg_idx)
#endif

WSAP_SNIPPET_PRINTF(2, 3)
static void report_diag(wsap_vsix_report *report, const char *fmt, ...)
{
    if (!report || report->diagnostic_count >= WSAP_VSIX_MAX_DIAGNOSTICS) return;
    va_list ap;
    va_start(ap, fmt);
    char *dst = report->diagnostics[report->diagnostic_count];
    vsnprintf(dst, sizeof(report->diagnostics[0]), fmt, ap);
    va_end(ap);
    report->diagnostic_count++;
}

#ifdef WSAP_HAS_LIBARCHIVE

WSAP_SNIPPET_PRINTF(2, 3)
static void report_summary(wsap_vsix_report *report, const char *fmt, ...)
{
    if (!report) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(report->summary, sizeof(report->summary), fmt, ap);
    va_end(ap);
}

#endif /* WSAP_HAS_LIBARCHIVE */

WSAP_SNIPPET_PRINTF(2, 3)
static void report_fail(wsap_vsix_report *report, const char *fmt, ...)
{
    if (!report) return;
    report->ok = false;
    va_list ap;
    va_start(ap, fmt);
    char buf[WSAP_VSIX_DIAG_CAP];
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    snprintf(report->summary, sizeof(report->summary), "%s", buf);
    report_diag(report, "%s", buf);
}

/* ---- Snippet list lifecycle ---- */

static void snippet_free_fields(wsap_snippet *s)
{
    if (!s) return;
    free(s->extension_id);
    free(s->extension_name);
    free(s->language);
    free(s->scope);
    free(s->name);
    free(s->prefix);
    free(s->description);
    free(s->body);
    memset(s, 0, sizeof(*s));
}

void wsap_snippet_list_free(wsap_snippet_list *list)
{
    if (!list) return;
    for (size_t i = 0u; i < list->count; i++) {
        snippet_free_fields(&list->items[i]);
    }
    free(list->items);
    list->items = NULL;
    list->count = 0u;
}

static bool snippet_list_push(wsap_snippet_list *list, const wsap_snippet *src)
{
    wsap_snippet *grown = realloc(list->items, (list->count + 1u) * sizeof(*grown));
    if (!grown) return false;
    list->items = grown;
    wsap_snippet *dst = &list->items[list->count];
    memset(dst, 0, sizeof(*dst));
    dst->extension_id = str_dup_or_null(src->extension_id ? src->extension_id : "");
    dst->extension_name = str_dup_or_null(src->extension_name ? src->extension_name : "");
    dst->language = str_dup_or_null(src->language ? src->language : "");
    dst->scope = str_dup_or_null(src->scope ? src->scope : "");
    dst->name = str_dup_or_null(src->name ? src->name : "");
    dst->prefix = str_dup_or_null(src->prefix ? src->prefix : "");
    dst->description = str_dup_or_null(src->description ? src->description : "");
    dst->body = str_dup_or_null(src->body ? src->body : "");
    if (!dst->extension_id || !dst->extension_name || !dst->language ||
        !dst->scope || !dst->name || !dst->prefix || !dst->description ||
        !dst->body) {
        snippet_free_fields(dst);
        return false;
    }
    list->count++;
    return true;
}

/* ---- Language filtering ---- */

const char *wsap_snippet_vscode_language(enum wsap_lang lang)
{
    switch (lang) {
    case WSAP_LANG_C: return "c";
    case WSAP_LANG_CPP: return "cpp";
    case WSAP_LANG_RUST: return "rust";
    case WSAP_LANG_PYTHON: return "python";
    case WSAP_LANG_JS: return "javascript";
    case WSAP_LANG_TS: return "typescript";
    case WSAP_LANG_JSON: return "json";
    case WSAP_LANG_TOML: return "toml";
    case WSAP_LANG_YAML: return "yaml";
    case WSAP_LANG_SHELL: return "shellscript";
    case WSAP_LANG_HTML: return "html";
    case WSAP_LANG_CSS: return "css";
    case WSAP_LANG_GO: return "go";
    case WSAP_LANG_ZIG: return "zig";
    case WSAP_LANG_SQL: return "sql";
    case WSAP_LANG_MAKEFILE: return "makefile";
    case WSAP_LANG_DIFF: return "diff";
    case WSAP_LANG_LUA: return "lua";
    case WSAP_LANG_MARKDOWN: return "markdown";
    case WSAP_LANG_QUERY: return "query";
    case WSAP_LANG_VIMDOC: return "vimdoc";
    case WSAP_LANG_PLAIN:
    case WSAP_LANG_COUNT:
    default: return NULL;
    }
}

static bool lang_id_matches(const char *candidate, enum wsap_lang lang)
{
    if (!candidate || !candidate[0]) return false;
    char lower[WSAP_VSIX_MAX_LANG];
    copy_lower_trimmed(lower, sizeof(lower), candidate);
    return lang != WSAP_LANG_PLAIN && wsap_lang_from_id(lower, strlen(lower)) == lang;
}

static bool scope_matches(const char *scope, enum wsap_lang lang)
{
    if (!scope || !scope[0]) return true;
    char buf[WSAP_VSIX_MAX_SCOPE];
    snprintf(buf, sizeof(buf), "%s", scope);
    char *save = NULL;
    for (char *tok = strtok_r(buf, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        if (lang_id_matches(tok, lang)) return true;
    }
    return false;
}

bool wsap_snippet_matches_language(const wsap_snippet *snippet, enum wsap_lang lang)
{
    if (!snippet) return false;
    if (lang == WSAP_LANG_PLAIN) return true;
    if (snippet->scope && snippet->scope[0]) {
        return scope_matches(snippet->scope, lang);
    }
    if (!snippet->language || !snippet->language[0] ||
        strcmp(snippet->language, "*") == 0) {
        return true;
    }
    return lang_id_matches(snippet->language, lang);
}

/* ---- Persisted snippet store ---- */

char *wsap_snippets_data_dir(void)
{
    const char *xdg = getenv("XDG_DATA_HOME");
    char *base = NULL;
    if (xdg && xdg[0]) {
        base = strip_trailing_slashes(xdg);
    } else {
        const char *home = getenv("HOME");
        if (!home || !home[0]) return NULL;
        char *h = strip_trailing_slashes(home);
        if (!h) return NULL;
        base = path_join(h, ".local/share");
        free(h);
    }
    if (!base) return NULL;
    char *out = path_join(base, "wsap_editor/snippets");
    free(base);
    return out;
}

static bool read_regular_file(const char *path, size_t max_bytes,
                              unsigned char **out_data, size_t *out_len)
{
    *out_data = NULL;
    *out_len = 0u;
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    struct stat st;
    if (fstat(fileno(f), &st) != 0 || !S_ISREG(st.st_mode) ||
        st.st_size < 0 || (uint64_t)st.st_size > (uint64_t)max_bytes) {
        fclose(f);
        return false;
    }
    size_t size = (size_t)st.st_size;
    unsigned char *buf = malloc(size + 1u);
    if (!buf) {
        fclose(f);
        return false;
    }
    size_t got = size > 0u ? fread(buf, 1u, size, f) : 0u;
    int close_err = fclose(f);
    if (got != size || close_err != 0) {
        free(buf);
        return false;
    }
    buf[size] = '\0';
    *out_data = buf;
    *out_len = size;
    return true;
}

static const char *json_cstr(yyjson_val *v)
{
    if (!yyjson_is_str(v)) return NULL;
    const char *s = yyjson_get_str(v);
    if (!s || strlen(s) != yyjson_get_len(v)) return NULL;
    return s;
}

static bool store_load_internal(const char *path, wsap_snippet_list *out,
                                char *err, size_t err_cap)
{
    if (!path || !out) {
        if (err && err_cap) snprintf(err, err_cap, "Invalid snippet store path");
        return false;
    }
    memset(out, 0, sizeof(*out));
    FILE *probe = fopen(path, "rb");
    if (!probe) {
        if (errno == ENOENT) return true;
        if (err && err_cap) {
            snprintf(err, err_cap, "Cannot open snippet store: %s", strerror(errno));
        }
        return false;
    }
    fclose(probe);

    unsigned char *data = NULL;
    size_t len = 0u;
    if (!read_regular_file(path, WSAP_VSIX_MAX_STORE_BYTES, &data, &len)) {
        if (err && err_cap) {
            snprintf(err, err_cap, "Snippet store is unreadable or exceeds %u bytes",
                     (unsigned)WSAP_VSIX_MAX_STORE_BYTES);
        }
        return false;
    }
    yyjson_doc *doc = yyjson_read((const char *)data, len, 0);
    free(data);
    if (!doc) {
        if (err && err_cap) snprintf(err, err_cap, "Snippet store contains invalid JSON");
        return false;
    }
    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *arr = yyjson_is_obj(root) ? yyjson_obj_get(root, "snippets") : NULL;
    if (!yyjson_is_arr(arr)) {
        if (err && err_cap) snprintf(err, err_cap, "Snippet store has no snippets array");
        yyjson_doc_free(doc);
        return false;
    }
    size_t idx = 0u;
    size_t max = 0u;
    yyjson_val *item = NULL;
    yyjson_arr_foreach(arr, idx, max, item) {
        if (!yyjson_is_obj(item)) {
            if (err && err_cap) snprintf(err, err_cap, "Snippet store entry is not an object");
            wsap_snippet_list_free(out);
            yyjson_doc_free(doc);
            return false;
        }
        yyjson_val *v_ext = yyjson_obj_get(item, "extension_id");
        yyjson_val *v_ext_name = yyjson_obj_get(item, "extension_name");
        yyjson_val *v_lang = yyjson_obj_get(item, "language");
        yyjson_val *v_scope = yyjson_obj_get(item, "scope");
        yyjson_val *v_name = yyjson_obj_get(item, "name");
        yyjson_val *v_prefix = yyjson_obj_get(item, "prefix");
        yyjson_val *v_desc = yyjson_obj_get(item, "description");
        yyjson_val *v_body = yyjson_obj_get(item, "body");
        const char *ext = json_cstr(v_ext);
        const char *ext_name = json_cstr(v_ext_name);
        const char *lang = json_cstr(v_lang);
        const char *scope = json_cstr(v_scope);
        const char *name = json_cstr(v_name);
        const char *prefix = json_cstr(v_prefix);
        const char *desc = json_cstr(v_desc);
        const char *body = json_cstr(v_body);
        if (!ext || !lang || !name || !prefix || !body ||
            (v_ext_name && !yyjson_is_null(v_ext_name) && !ext_name) ||
            (v_scope && !yyjson_is_null(v_scope) && !scope) ||
            (v_desc && !yyjson_is_null(v_desc) && !desc)) {
            if (err && err_cap) snprintf(err, err_cap, "Snippet store entry is missing a required string");
            wsap_snippet_list_free(out);
            yyjson_doc_free(doc);
            return false;
        }
        wsap_snippet s = {
            .extension_id = (char *)ext,
            .extension_name = (char *)(ext_name ? ext_name : ""),
            .language = (char *)lang,
            .scope = (char *)(scope ? scope : ""),
            .name = (char *)name,
            .prefix = (char *)prefix,
            .description = (char *)(desc ? desc : ""),
            .body = (char *)body,
        };
        if (strlen(s.body) > WSAP_SNIPPET_MAX_BODY || !snippet_list_push(out, &s)) {
            if (err && err_cap) snprintf(err, err_cap, "Snippet store entry is invalid or too large");
            wsap_snippet_list_free(out);
            yyjson_doc_free(doc);
            return false;
        }
    }
    yyjson_doc_free(doc);
    return true;
}

bool wsap_snippets_load_file(const char *path, wsap_snippet_list *out,
                             char *err, size_t err_cap)
{
    return store_load_internal(path, out, err, err_cap);
}

bool wsap_snippets_load(wsap_snippet_list *out, char *err, size_t err_cap)
{
    if (!out) {
        if (err && err_cap) snprintf(err, err_cap, "Invalid snippet list");
        return false;
    }
    memset(out, 0, sizeof(*out));
    char *dir = wsap_snippets_data_dir();
    if (!dir) {
        if (err && err_cap) snprintf(err, err_cap, "Cannot determine user data directory");
        return false;
    }
    char *path = path_join(dir, "installed.json");
    free(dir);
    if (!path) {
        if (err && err_cap) snprintf(err, err_cap, "Out of memory");
        return false;
    }
    bool ok = store_load_internal(path, out, err, err_cap);
    free(path);
    return ok;
}

#ifdef WSAP_HAS_LIBARCHIVE

static bool store_write_internal(const char *dir, const wsap_snippet_list *list,
                                 char *err, size_t err_cap)
{
    if (!dir || !dir[0] || !list) {
        if (err && err_cap) snprintf(err, err_cap, "Invalid snippet store destination");
        return false;
    }
    if (!mkdir_p(dir)) {
        if (err && err_cap) snprintf(err, err_cap, "Cannot create snippet store directory");
        return false;
    }

    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) {
        if (err && err_cap) snprintf(err, err_cap, "Out of memory");
        return false;
    }
    yyjson_mut_val *root = yyjson_mut_obj(doc);
    if (!root) {
        yyjson_mut_doc_free(doc);
        if (err && err_cap) snprintf(err, err_cap, "Out of memory");
        return false;
    }
    yyjson_mut_doc_set_root(doc, root);
    bool ok = yyjson_mut_obj_add_int(doc, root, "version", 1);
    yyjson_mut_val *arr = yyjson_mut_arr(doc);
    if (!ok || !arr || !yyjson_mut_obj_add_val(doc, root, "snippets", arr)) {
        ok = false;
    }
    for (size_t i = 0u; ok && i < list->count; i++) {
        const wsap_snippet *s = &list->items[i];
        yyjson_mut_val *o = yyjson_mut_arr_add_obj(doc, arr);
        if (!o) {
            ok = false;
            break;
        }
        const char *fields[8][2] = {
            { "extension_id", s->extension_id ? s->extension_id : "" },
            { "extension_name", s->extension_name ? s->extension_name : "" },
            { "language", s->language ? s->language : "" },
            { "scope", s->scope ? s->scope : "" },
            { "name", s->name ? s->name : "" },
            { "prefix", s->prefix ? s->prefix : "" },
            { "description", s->description ? s->description : "" },
            { "body", s->body ? s->body : "" },
        };
        for (size_t f = 0u; f < 8u; f++) {
            if (!yyjson_mut_obj_add_strcpy(doc, o, fields[f][0], fields[f][1])) {
                ok = false;
                break;
            }
        }
    }
    char *json = ok ? yyjson_mut_write(doc, YYJSON_WRITE_PRETTY, NULL) : NULL;
    yyjson_mut_doc_free(doc);
    if (!json) {
        if (err && err_cap) snprintf(err, err_cap, "Out of memory serializing snippet store");
        return false;
    }
    size_t json_len = strlen(json);
    if (json_len > WSAP_VSIX_MAX_STORE_BYTES) {
        if (err && err_cap) {
            snprintf(err, err_cap, "Snippet store exceeds %u bytes",
                     (unsigned)WSAP_VSIX_MAX_STORE_BYTES);
        }
        free(json);
        return false;
    }

    char *final_path = path_join(dir, "installed.json");
    char *tmp_path = NULL;
    if (final_path) {
#ifdef _WIN32
        char tmp_name[96];
        snprintf(tmp_name, sizeof(tmp_name), "installed.json.tmp.%ld", (long)getpid());
        tmp_path = path_join(dir, tmp_name);
#else
        tmp_path = path_join(dir, "installed.json.tmp.XXXXXX");
#endif
    }
    if (!final_path || !tmp_path) {
        free(json);
        free(final_path);
        free(tmp_path);
        if (err && err_cap) snprintf(err, err_cap, "Out of memory");
        return false;
    }
#ifdef _WIN32
    int fd = open(tmp_path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
#else
    int fd = mkstemp(tmp_path);
    if (fd >= 0) {
        (void)fchmod(fd, 0644);
        int fl = fcntl(fd, F_GETFD);
        if (fl >= 0) {
            (void)fcntl(fd, F_SETFD, fl | FD_CLOEXEC);
        }
    }
#endif
    if (fd < 0) {
        if (err && err_cap) snprintf(err, err_cap, "Cannot create snippet store file: %s", strerror(errno));
        free(json);
        free(final_path);
        free(tmp_path);
        return false;
    }
    bool write_ok = wsap_fd_write_all(fd, json, json_len);
    while (write_ok && fsync(fd) != 0) {
        if (errno == EINTR) continue;
        write_ok = false;
    }
    if (close(fd) != 0) write_ok = false;
    if (write_ok && rename(tmp_path, final_path) != 0) write_ok = false;
    if (!write_ok) {
        unlink(tmp_path);
        if (err && err_cap) snprintf(err, err_cap, "Cannot write snippet store: %s", strerror(errno));
    }
    free(json);
    free(final_path);
    free(tmp_path);
    return write_ok;
}

#endif /* WSAP_HAS_LIBARCHIVE */

/* ---- Snippet body expansion ---- */

typedef struct exp_buf {
    char *data;
    size_t len;
    size_t cap;
    struct wsap_tabstop *stops;
    size_t stop_count;
    size_t stop_cap;
    const char *indent;
    size_t indent_len;
    bool pending_indent;
    bool has_zero;
    char err[WSAP_VSIX_DIAG_CAP];
} exp_buf;

WSAP_SNIPPET_PRINTF(2, 3)
static void exp_fail(exp_buf *b, const char *fmt, ...)
{
    if (b->err[0]) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b->err, sizeof(b->err), fmt, ap);
    va_end(ap);
}

static bool exp_reserve(exp_buf *b, size_t extra)
{
    if (extra > WSAP_SNIPPET_MAX_BODY || b->len > WSAP_SNIPPET_MAX_BODY - extra) {
        exp_fail(b, "Snippet expansion exceeds %u bytes", (unsigned)WSAP_SNIPPET_MAX_BODY);
        return false;
    }
    if (b->len + extra + 1u <= b->cap) return true;
    size_t ncap = b->cap ? b->cap : 256u;
    while (ncap < b->len + extra + 1u) ncap *= 2u;
    if (ncap > WSAP_SNIPPET_MAX_BODY + 1u) ncap = WSAP_SNIPPET_MAX_BODY + 1u;
    char *grown = realloc(b->data, ncap);
    if (!grown) {
        exp_fail(b, "Out of memory expanding snippet");
        return false;
    }
    b->data = grown;
    b->cap = ncap;
    return true;
}

static bool exp_append_bytes(exp_buf *b, const char *s, size_t n)
{
    if (n == 0u) return true;
    if (!exp_reserve(b, n)) return false;
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
    return true;
}

static bool exp_flush_indent(exp_buf *b)
{
    if (!b->pending_indent) return true;
    b->pending_indent = false;
    return exp_append_bytes(b, b->indent ? b->indent : "", b->indent_len);
}

static bool exp_emit_char_raw(exp_buf *b, char c)
{
    if (b->pending_indent && c != '\n') {
        if (!exp_flush_indent(b)) return false;
    }
    if (c == '\n') {
        if (!exp_append_bytes(b, "\n", 1u)) return false;
        b->pending_indent = true;
        return true;
    }
    return exp_append_bytes(b, &c, 1u);
}

static bool exp_emit_string(exp_buf *b, const char *s, size_t n)
{
    for (size_t i = 0u; i < n; i++) {
        if (!exp_emit_char_raw(b, s[i])) return false;
    }
    return true;
}

static bool exp_add_stop(exp_buf *b, uint32_t index, size_t start, size_t end)
{
    if (index == 0u) b->has_zero = true;
    if (b->stop_count >= WSAP_SNIPPET_MAX_STOPS) {
        exp_fail(b, "Snippet expansion exceeds %u tabstops", (unsigned)WSAP_SNIPPET_MAX_STOPS);
        return false;
    }
    if (b->stop_count == b->stop_cap) {
        size_t ncap = b->stop_cap ? b->stop_cap * 2u : 16u;
        struct wsap_tabstop *grown = realloc(b->stops, ncap * sizeof(*grown));
        if (!grown) {
            exp_fail(b, "Out of memory expanding snippet");
            return false;
        }
        b->stops = grown;
        b->stop_cap = ncap;
    }
    b->stops[b->stop_count++] = (struct wsap_tabstop){
        .start = start,
        .end = end,
        .index = index,
    };
    return true;
}

typedef struct exp_parser {
    exp_buf *out;
    const wsap_snippet_context *ctx;
    bool selected_used;
} exp_parser;

static bool parse_fragment(exp_parser *p, const char *s, size_t len,
                           int depth, bool in_placeholder);

static bool resolve_variable(const exp_parser *p, const char *name,
                             char *buf, size_t cap, const char **out)
{
    *out = NULL;
    const wsap_snippet_context *ctx = p->ctx;
    if (strcmp(name, "TM_FILENAME") == 0) {
        *out = (ctx && ctx->filename) ? ctx->filename : "";
        return true;
    }
    if (strcmp(name, "TM_FILEPATH") == 0) {
        *out = (ctx && ctx->filepath) ? ctx->filepath : "";
        return true;
    }
    if (strcmp(name, "TM_DIRECTORY") == 0) {
        *out = (ctx && ctx->directory) ? ctx->directory : "";
        return true;
    }
    if (strcmp(name, "TM_SELECTED_TEXT") == 0) {
        *out = (ctx && ctx->selected_text) ? ctx->selected_text : "";
        return true;
    }
    if (strcmp(name, "TM_CURRENT_LINE") == 0) {
        *out = (ctx && ctx->current_line) ? ctx->current_line : "";
        return true;
    }
    if (strcmp(name, "TM_LINE_NUMBER") == 0) {
        snprintf(buf, cap, "%u", ctx ? (unsigned)ctx->line_number : 0u);
        *out = buf;
        return true;
    }
    if (strcmp(name, "TM_LINE_INDEX") == 0) {
        unsigned line_idx = (ctx && ctx->line_number > 0u)
            ? (unsigned)(ctx->line_number - 1u) : 0u;
        snprintf(buf, cap, "%u", line_idx);
        *out = buf;
        return true;
    }
    if (strcmp(name, "TM_FILENAME_BASE") == 0) {
        const char *base = (ctx && ctx->filename) ? ctx->filename : "";
        const char *dot = strrchr(base, '.');
        size_t n = (dot && dot != base) ? (size_t)(dot - base) : strlen(base);
        if (n >= cap) n = cap - 1u;
        memcpy(buf, base, n);
        buf[n] = '\0';
        *out = buf;
        return true;
    }
    return false;
}

static bool parse_choice(exp_parser *p, const char *s, size_t len, size_t *pos,
                         uint32_t index)
{
    /* *pos points just after the opening '|'. Collect the first choice and
     * skip the remaining alternatives until the closing "|}". */
    exp_buf *b = p->out;
    if (!exp_flush_indent(b)) return false;
    size_t start = b->len;
    bool first = true;
    bool done = false;
    while (*pos < len && !done) {
        char c = s[(*pos)++];
        if (c == '\\' && *pos < len) {
            char next = s[(*pos)++];
            if (first && !exp_emit_char_raw(b, next)) return false;
            continue;
        }
        if (c == '|') {
            if (*pos < len && s[*pos] == '}') {
                (*pos)++;
                done = true;
            }
            continue;
        }
        if (c == ',') {
            first = false;
            continue;
        }
        if (first && !exp_emit_char_raw(b, c)) return false;
    }
    if (!done) {
        exp_fail(b, "Unterminated snippet choice");
        return false;
    }
    return exp_add_stop(b, index, start, b->len);
}

static bool parse_braced(exp_parser *p, const char *s, size_t len, size_t *pos,
                         int depth)
{
    /* *pos points just after "${". */
    exp_buf *b = p->out;
    if (depth >= (int)WSAP_SNIPPET_MAX_DEPTH) {
        exp_fail(b, "Snippet placeholder nesting exceeds %u", (unsigned)WSAP_SNIPPET_MAX_DEPTH);
        return false;
    }
    size_t start_pos = *pos;
    if (start_pos >= len) {
        exp_fail(b, "Unterminated snippet placeholder");
        return false;
    }
    if (isdigit((unsigned char)s[start_pos])) {
        size_t i = start_pos;
        unsigned long num = 0u;
        while (i < len && isdigit((unsigned char)s[i])) {
            num = num * 10u + (unsigned long)(s[i] - '0');
            if (num > 9999u) {
                exp_fail(b, "Snippet tabstop index exceeds 9999");
                return false;
            }
            i++;
        }
        if (i >= len) {
            exp_fail(b, "Unterminated snippet placeholder");
            return false;
        }
        *pos = i;
        if (s[*pos] == '}') {
            (*pos)++;
            if (!exp_flush_indent(b)) return false;
            return exp_add_stop(b, (uint32_t)num, b->len, b->len);
        }
        if (s[*pos] == ':') {
            (*pos)++;
            if (!exp_flush_indent(b)) return false;
            size_t start = b->len;
            bool closed = false;
            const char *sub = s + *pos;
            size_t sub_start = *pos;
            /* Find the matching closing brace while respecting nesting and escapes. */
            int nested = 0;
            size_t j = *pos;
            for (; j < len; j++) {
                char c = s[j];
                if (c == '\\' && j + 1u < len) {
                    j++;
                    continue;
                }
                if (c == '$' && j + 1u < len && s[j + 1u] == '{') {
                    nested++;
                    j++;
                    continue;
                }
                if (c == '}') {
                    if (nested == 0) {
                        closed = true;
                        break;
                    }
                    nested--;
                }
            }
            if (!closed) {
                exp_fail(b, "Unterminated snippet placeholder");
                return false;
            }
            exp_parser subp = *p;
            if (!parse_fragment(&subp, sub, j - sub_start, depth + 1, true)) return false;
            p->selected_used = subp.selected_used;
            *pos = j + 1u;
            return exp_add_stop(b, (uint32_t)num, start, b->len);
        }
        if (s[*pos] == '|') {
            (*pos)++;
            return parse_choice(p, s, len, pos, (uint32_t)num);
        }
        exp_fail(b, "Malformed snippet tabstop at byte %zu", start_pos);
        return false;
    }

    /* Variable or unknown braced token. */
    size_t i = start_pos;
    while (i < len && (isalnum((unsigned char)s[i]) || s[i] == '_')) i++;
    if (i == start_pos) {
        exp_fail(b, "Malformed snippet placeholder at byte %zu", start_pos);
        return false;
    }
    char name[64];
    size_t nlen = i - start_pos;
    if (nlen >= sizeof(name)) nlen = sizeof(name) - 1u;
    memcpy(name, s + start_pos, nlen);
    name[nlen] = '\0';
    char valbuf[256];
    const char *val = NULL;
    bool known = resolve_variable(p, name, valbuf, sizeof(valbuf), &val);
    if (i < len && s[i] == '}') {
        *pos = i + 1u;
        if (known) {
            if (!exp_flush_indent(b)) return false;
            return exp_emit_string(b, val, strlen(val));
        }
        if (!exp_emit_string(b, "${", 2u)) return false;
        if (!exp_emit_string(b, name, strlen(name))) return false;
        return exp_emit_string(b, "}", 1u);
    }
    if (i < len && s[i] == ':') {
        i++;
        int nested = 0;
        size_t j = i;
        bool closed = false;
        for (; j < len; j++) {
            char c = s[j];
            if (c == '\\' && j + 1u < len) {
                j++;
                continue;
            }
            if (c == '$' && j + 1u < len && s[j + 1u] == '{') {
                nested++;
                j++;
                continue;
            }
            if (c == '}') {
                if (nested == 0) {
                    closed = true;
                    break;
                }
                nested--;
            }
        }
        if (!closed) {
            exp_fail(b, "Unterminated snippet placeholder");
            return false;
        }
        *pos = j + 1u;
        if (known && val && val[0] != '\0') {
            if (!exp_flush_indent(b)) return false;
            return exp_emit_string(b, val, strlen(val));
        }
        /* Unknown or empty variable with default: insert the parsed default text. */
        exp_parser subp = *p;
        if (!parse_fragment(&subp, s + i, j - i, depth + 1, true)) return false;
        p->selected_used = subp.selected_used;
        return true;
    }
    exp_fail(b, "Malformed snippet placeholder at byte %zu", start_pos);
    return false;
}

static bool parse_fragment(exp_parser *p, const char *s, size_t len,
                           int depth, bool in_placeholder)
{
    exp_buf *b = p->out;
    size_t i = 0u;
    int brace_depth = in_placeholder ? 1 : 0;
    while (i < len) {
        char c = s[i];
        if (c == '\\' && i + 1u < len) {
            char next = s[i + 1u];
            if (next == '$' || next == '}' || next == '\\' ||
                next == ',' || next == '|') {
                if (!exp_emit_char_raw(b, next)) return false;
                i += 2u;
                continue;
            }
            if (!exp_emit_char_raw(b, c)) return false;
            i++;
            continue;
        }
        if (in_placeholder && c == '}' && brace_depth == 1) {
            /* Caller handles placement of the closing brace; stop before it. */
            break;
        }
        if (c == '$' && i + 1u < len) {
            char next = s[i + 1u];
            if (next == '$') {
                if (!exp_emit_char_raw(b, '$')) return false;
                i += 2u;
                continue;
            }
            if (isdigit((unsigned char)next)) {
                size_t j = i + 1u;
                unsigned long num = 0u;
                while (j < len && isdigit((unsigned char)s[j])) {
                    num = num * 10u + (unsigned long)(s[j] - '0');
                    if (num > 9999u) {
                        exp_fail(b, "Snippet tabstop index exceeds 9999");
                        return false;
                    }
                    j++;
                }
                if (!exp_flush_indent(b)) return false;
                if (!exp_add_stop(b, (uint32_t)num, b->len, b->len)) return false;
                i = j;
                continue;
            }
            if (next == '{') {
                i += 2u;
                if (!parse_braced(p, s, len, &i, depth)) return false;
                continue;
            }
            if (isalpha((unsigned char)next) || next == '_') {
                size_t j = i + 1u;
                while (j < len && (isalnum((unsigned char)s[j]) || s[j] == '_')) j++;
                char name[64];
                size_t nlen = j - (i + 1u);
                if (nlen >= sizeof(name)) nlen = sizeof(name) - 1u;
                memcpy(name, s + i + 1u, nlen);
                name[nlen] = '\0';
                char valbuf[256];
                const char *val = NULL;
                if (resolve_variable(p, name, valbuf, sizeof(valbuf), &val)) {
                    if (!exp_emit_string(b, val, strlen(val))) return false;
                } else {
                    if (!exp_emit_char_raw(b, '$')) return false;
                    if (!exp_emit_string(b, name, strlen(name))) return false;
                }
                i = j;
                continue;
            }
        }
        if (!exp_emit_char_raw(b, c)) return false;
        i++;
    }
    return true;
}

bool wsap_snippet_expand(const char *body, const char *indent,
                         const wsap_snippet_context *ctx,
                         wsap_snippet_expansion *out,
                         char *err, size_t err_cap)
{
    if (err && err_cap) err[0] = '\0';
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (!body) {
        if (err && err_cap) snprintf(err, err_cap, "Snippet body is empty");
        return false;
    }
    exp_buf b = { 0 };
    b.indent = indent ? indent : "";
    b.indent_len = strlen(b.indent);
    exp_parser p = { .out = &b, .ctx = ctx };
    bool ok = parse_fragment(&p, body, strlen(body), 0, false);
    if (ok && !b.has_zero && b.stop_count < WSAP_SNIPPET_MAX_STOPS) {
        ok = exp_add_stop(&b, 0u, b.len, b.len);
    }
    if (!ok) {
        if (err && err_cap) {
            snprintf(err, err_cap, "%s", b.err[0] ? b.err : "Snippet expansion failed");
        }
        free(b.data);
        free(b.stops);
        return false;
    }
    if (!b.data) {
        b.data = strdup("");
        if (!b.data) {
            if (err && err_cap) snprintf(err, err_cap, "Out of memory expanding snippet");
            free(b.stops);
            return false;
        }
    }
    out->text = b.data;
    out->length = b.len;
    out->stops = b.stops;
    out->stop_count = b.stop_count;
    return true;
}

void wsap_snippet_expansion_free(wsap_snippet_expansion *expansion)
{
    if (!expansion) return;
    free(expansion->text);
    free(expansion->stops);
    memset(expansion, 0, sizeof(*expansion));
}

/* ---- VSIX archive reading ---- */

#ifdef WSAP_HAS_LIBARCHIVE

typedef struct contrib_file {
    char archive_path[WSAP_VSIX_MAX_PATH];
    char language[WSAP_VSIX_MAX_LANG];
    bool loaded;
} contrib_file;

static bool normalize_archive_path(const char *in, char *out, size_t cap)
{
    if (!in || !in[0] || !out || cap == 0u) return false;
    if (in[0] == '/' || in[0] == '\\') return false;
    if (isalpha((unsigned char)in[0]) && in[1] == ':') return false;
    size_t olen = 0u;
    const char *p = in;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *seg = p;
        while (*p && *p != '/') {
            if (*p == '\\') return false;
            p++;
        }
        size_t slen = (size_t)(p - seg);
        if (slen == 0u) continue;
        if (slen == 1u && seg[0] == '.') continue;
        if (slen == 2u && seg[0] == '.' && seg[1] == '.') return false;
        size_t need = (olen > 0u ? 1u : 0u) + slen;
        if (olen + need >= cap) return false;
        if (olen > 0u) out[olen++] = '/';
        memcpy(out + olen, seg, slen);
        olen += slen;
    }
    if (olen == 0u || olen >= cap) return false;
    out[olen] = '\0';
    return true;
}

static bool read_entry_bounded(struct archive *ar, struct archive_entry *entry,
                               const char *label, size_t max_entry,
                               size_t budget[1],
                               unsigned char **out, size_t *out_len,
                               wsap_vsix_report *report)
{
    *out = NULL;
    *out_len = 0u;
    if (archive_entry_filetype(entry) != AE_IFREG) {
        report_diag(report, "Skipped non-regular archive entry: %s", label);
        return false;
    }
    if (max_entry > WSAP_VSIX_MAX_READ_BUDGET) max_entry = WSAP_VSIX_MAX_READ_BUDGET;
    size_t cap = max_entry;
    if (archive_entry_size_is_set(entry)) {
        la_int64_t sz = archive_entry_size(entry);
        if (sz < 0 || (uint64_t)sz > (uint64_t)max_entry) {
            report_diag(report, "Archive entry %s exceeds %zu bytes", label, max_entry);
            return false;
        }
        cap = (size_t)sz;
    }
    size_t alloc = cap + 1u;
    if (alloc == 0u) return false;
    unsigned char *buf = malloc(alloc);
    if (!buf) {
        report_diag(report, "Out of memory reading %s", label);
        return false;
    }
    size_t total = 0u;
    char chunk[16384];
    for (;;) {
        la_ssize_t n = archive_read_data(ar, chunk, sizeof(chunk));
        if (n < 0) {
            report_diag(report, "Cannot read archive entry %s", label);
            free(buf);
            return false;
        }
        if (n == 0) break;
        if ((size_t)n > cap - total) {
            report_diag(report, "Archive entry %s exceeds %zu bytes", label, max_entry);
            free(buf);
            return false;
        }
        if ((size_t)n > budget[0]) {
            report_diag(report, "Archive content exceeds %zu-byte read budget",
                        (size_t)WSAP_VSIX_MAX_READ_BUDGET);
            free(buf);
            return false;
        }
        memcpy(buf + total, chunk, (size_t)n);
        total += (size_t)n;
        budget[0] -= (size_t)n;
    }
    buf[total] = '\0';
    *out = buf;
    *out_len = total;
    return true;
}

static bool find_package_entry(const unsigned char *archive_data, size_t archive_len,
                               unsigned char **out_data, size_t *out_len,
                               char *out_dir, size_t out_dir_cap,
                               wsap_vsix_report *report)
{
    *out_data = NULL;
    *out_len = 0u;
    out_dir[0] = '\0';
    struct archive *ar = archive_read_new();
    if (!ar) {
        report_fail(report, "Out of memory opening VSIX archive");
        return false;
    }
    archive_read_support_format_zip(ar);
    if (archive_read_open_memory(ar, archive_data, archive_len) != ARCHIVE_OK) {
        report_fail(report, "Cannot read VSIX archive: %s",
                    archive_error_string(ar) ? archive_error_string(ar) : "invalid zip");
        archive_read_free(ar);
        return false;
    }
    size_t budget = WSAP_VSIX_MAX_READ_BUDGET;
    size_t entries = 0u;
    bool found_ext = false;
    bool found_root = false;
    bool fatal = false;
    unsigned char *root_data = NULL;
    size_t root_len = 0u;
    struct archive_entry *entry = NULL;
    int rc = ARCHIVE_OK;
    while ((rc = archive_read_next_header(ar, &entry)) == ARCHIVE_OK) {
        entries++;
        if (entries > WSAP_VSIX_MAX_ENTRIES) {
            report_fail(report, "VSIX archive contains more than %u entries",
                        (unsigned)WSAP_VSIX_MAX_ENTRIES);
            fatal = true;
            break;
        }
        const char *raw_name = archive_entry_pathname(entry);
        char name[WSAP_VSIX_MAX_PATH];
        if (!raw_name || !normalize_archive_path(raw_name, name, sizeof(name))) {
            if (raw_name) report_diag(report, "Skipped unsafe archive entry name");
            continue;
        }
        if (strcmp(name, "extension/package.json") == 0) {
            if (found_ext) continue;
            unsigned char *data = NULL;
            size_t len = 0u;
            if (read_entry_bounded(ar, entry, name, WSAP_VSIX_MAX_PACKAGE_BYTES,
                                   &budget, &data, &len, report)) {
                free(*out_data);
                *out_data = data;
                *out_len = len;
                snprintf(out_dir, out_dir_cap, "extension");
                found_ext = true;
            }
        } else if (strcmp(name, "package.json") == 0) {
            if (found_root) continue;
            unsigned char *data = NULL;
            size_t len = 0u;
            if (read_entry_bounded(ar, entry, name, WSAP_VSIX_MAX_PACKAGE_BYTES,
                                   &budget, &data, &len, report)) {
                root_data = data;
                root_len = len;
                found_root = true;
            }
        }
        archive_read_data_skip(ar);
        if (found_ext) break;
    }
    if (rc != ARCHIVE_OK && rc != ARCHIVE_EOF && !found_ext) {
        report_fail(report, "Cannot scan VSIX archive: %s",
                    archive_error_string(ar) ? archive_error_string(ar) : "archive error");
        fatal = true;
    }
    archive_read_free(ar);
    if (fatal) {
        free(root_data);
        free(*out_data);
        *out_data = NULL;
        *out_len = 0u;
        return false;
    }
    if (!found_ext && found_root) {
        *out_data = root_data;
        *out_len = root_len;
        out_dir[0] = '\0';
        return true;
    }
    free(root_data);
    if (!found_ext) {
        report_fail(report, "VSIX does not contain package.json");
        return false;
    }
    return true;
}

static bool parse_contributes(yyjson_val *root, const char *package_dir,
                              contrib_file *files, size_t *file_count,
                              wsap_vsix_report *report)
{
    yyjson_val *contribs = yyjson_obj_get(root, "contributes");
    yyjson_val *snips = yyjson_is_obj(contribs) ? yyjson_obj_get(contribs, "snippets") : NULL;
    if (!yyjson_is_arr(snips)) {
        report_fail(report, "VSIX manifest does not declare contributes.snippets");
        return false;
    }
    size_t idx = 0u;
    size_t max = 0u;
    yyjson_val *item = NULL;
    yyjson_arr_foreach(snips, idx, max, item) {
        if (!yyjson_is_obj(item)) {
            report_diag(report, "Ignored contributes.snippets entry %zu: not an object", idx);
            continue;
        }
        yyjson_val *v_lang = yyjson_obj_get(item, "language");
        yyjson_val *v_path = yyjson_obj_get(item, "path");
        const char *lang_str = json_cstr(v_lang);
        const char *path_str = json_cstr(v_path);
        if (!lang_str || !path_str) {
            report_diag(report, "Ignored contributes.snippets entry %zu: missing language or path", idx);
            continue;
        }
        char rel[WSAP_VSIX_MAX_PATH];
        if (!normalize_archive_path(path_str, rel, sizeof(rel))) {
            report_diag(report, "Ignored unsafe snippet path in entry %zu", idx);
            continue;
        }
        if (*file_count >= WSAP_VSIX_MAX_CONTRIB_FILES) {
            report_diag(report, "Ignored contributes.snippets entries beyond %u",
                        (unsigned)WSAP_VSIX_MAX_CONTRIB_FILES);
            break;
        }
        char full[WSAP_VSIX_MAX_PATH];
        if (package_dir && package_dir[0]) {
            int n = snprintf(full, sizeof(full), "%s/%s", package_dir, rel);
            if (n <= 0 || (size_t)n >= sizeof(full)) {
                report_diag(report, "Ignored snippet path longer than %u bytes",
                            (unsigned)(WSAP_VSIX_MAX_PATH - 1u));
                continue;
            }
        } else {
            snprintf(full, sizeof(full), "%s", rel);
        }
        contrib_file *cf = &files[(*file_count)++];
        snprintf(cf->archive_path, sizeof(cf->archive_path), "%s", full);
        copy_lower_trimmed(cf->language, sizeof(cf->language), lang_str);
        cf->loaded = false;
        if (!cf->language[0]) {
            report_diag(report, "Ignored contributes.snippets entry %zu: empty language", idx);
            (*file_count)--;
        }
    }
    if (*file_count == 0u) {
        report_fail(report, "VSIX contributes.snippets declares no readable snippet files");
        return false;
    }
    return true;
}

static bool json_text_or_lines(yyjson_val *v, char **out, size_t max_len)
{
    *out = NULL;
    if (yyjson_is_str(v)) {
        const char *s = json_cstr(v);
        if (!s || strlen(s) > max_len) return false;
        *out = strdup(s);
        return *out != NULL;
    }
    if (!yyjson_is_arr(v)) return false;
    size_t total = 0u;
    size_t idx = 0u;
    size_t max = 0u;
    yyjson_val *line = NULL;
    yyjson_arr_foreach(v, idx, max, line) {
        const char *s = json_cstr(line);
        if (!s) return false;
        size_t len = strlen(s);
        size_t sep = (idx + 1u < max) ? 1u : 0u;
        if (len > max_len || sep > max_len - len || total > max_len - len - sep) return false;
        total += len + sep;
    }
    char *buf = malloc(total + 1u);
    if (!buf) return false;
    size_t off = 0u;
    yyjson_arr_foreach(v, idx, max, line) {
        const char *s = yyjson_get_str(line);
        size_t len = strlen(s);
        if (len > 0u) memcpy(buf + off, s, len);
        off += len;
        if (idx + 1u < max) buf[off++] = '\n';
    }
    buf[off] = '\0';
    *out = buf;
    return true;
}

static void free_prefix_list(char **prefixes, size_t count)
{
    if (!prefixes) return;
    for (size_t i = 0u; i < count; i++) free(prefixes[i]);
    free(prefixes);
}

static bool json_collect_prefixes(yyjson_val *v, char ***out_prefixes, size_t *out_count)
{
    *out_prefixes = NULL;
    *out_count = 0u;
    if (yyjson_is_str(v)) {
        const char *s = json_cstr(v);
        if (!s || !s[0]) return false;
        char **list = malloc(sizeof(*list));
        if (!list) return false;
        list[0] = strdup(s);
        if (!list[0]) {
            free(list);
            return false;
        }
        *out_prefixes = list;
        *out_count = 1u;
        return true;
    }
    if (!yyjson_is_arr(v)) return false;
    size_t arr_len = yyjson_arr_size(v);
    if (arr_len == 0u) return false;
    char **list = calloc(arr_len, sizeof(*list));
    if (!list) return false;
    size_t count = 0u;
    size_t idx = 0u;
    size_t max = 0u;
    yyjson_val *item = NULL;
    yyjson_arr_foreach(v, idx, max, item) {
        const char *s = json_cstr(item);
        if (!s || !s[0]) continue;
        bool dup = false;
        for (size_t k = 0u; k < count; k++) {
            if (strcmp(list[k], s) == 0) {
                dup = true;
                break;
            }
        }
        if (dup) continue;
        list[count] = strdup(s);
        if (!list[count]) {
            free_prefix_list(list, count);
            return false;
        }
        count++;
    }
    if (count == 0u) {
        free(list);
        return false;
    }
    *out_prefixes = list;
    *out_count = count;
    return true;
}

static bool json_scope_string(yyjson_val *v, char *out, size_t cap)
{
    out[0] = '\0';
    if (!v || yyjson_is_null(v)) return true;
    if (yyjson_is_str(v)) {
        const char *s = json_cstr(v);
        if (!s) return false;
        copy_trimmed(out, cap, s);
        return true;
    }
    if (!yyjson_is_arr(v)) return false;
    size_t idx = 0u;
    size_t max = 0u;
    yyjson_val *item = NULL;
    size_t off = 0u;
    yyjson_arr_foreach(v, idx, max, item) {
        const char *s = json_cstr(item);
        if (!s) continue;
        if (off > 0u && off + 1u < cap) out[off++] = ',';
        int n = snprintf(out + off, cap - off, "%s", s);
        if (n <= 0 || (size_t)n >= cap - off) {
            out[cap - 1u] = '\0';
            break;
        }
        off += (size_t)n;
    }
    return true;
}

static bool parse_snippet_file(const unsigned char *data, size_t len,
                               const contrib_file *cf,
                               const char *ext_id, const char *ext_name,
                               wsap_snippet_list *list,
                               wsap_vsix_report *report)
{
    yyjson_read_flag flags = YYJSON_READ_ALLOW_COMMENTS |
                             YYJSON_READ_ALLOW_TRAILING_COMMAS |
                             YYJSON_READ_ALLOW_BOM;
    yyjson_doc *doc = yyjson_read((const char *)data, len, flags);
    if (!doc) {
        report_diag(report, "Skipped %s: invalid JSON", cf->archive_path);
        return false;
    }
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (!yyjson_is_obj(root)) {
        report_diag(report, "Skipped %s: root is not an object", cf->archive_path);
        yyjson_doc_free(doc);
        return false;
    }
    yyjson_obj_iter iter = yyjson_obj_iter_with(root);
    yyjson_val *key = NULL;
    size_t added = 0u;
    bool limit_hit = false;
    while (!limit_hit && (key = yyjson_obj_iter_next(&iter))) {
        yyjson_val *val = yyjson_obj_iter_get_val(key);
        const char *key_name = json_cstr(key);
        if (!key_name || !yyjson_is_obj(val)) {
            report_diag(report, "Skipped malformed snippet in %s", cf->archive_path);
            continue;
        }
        if (list->count >= WSAP_VSIX_MAX_SNIPPETS) {
            report_diag(report, "Reached %u-snippet limit; remaining snippets ignored",
                        (unsigned)WSAP_VSIX_MAX_SNIPPETS);
            break;
        }
        char **prefixes = NULL;
        size_t prefix_count = 0u;
        char *body = NULL;
        char *description = NULL;
        yyjson_val *v_prefix = yyjson_obj_get(val, "prefix");
        yyjson_val *v_body = yyjson_obj_get(val, "body");
        yyjson_val *v_desc = yyjson_obj_get(val, "description");
        yyjson_val *v_scope = yyjson_obj_get(val, "scope");
        char scope[WSAP_VSIX_MAX_SCOPE];
        if (!json_collect_prefixes(v_prefix, &prefixes, &prefix_count)) {
            report_diag(report, "Skipped snippet '%s' in %s: missing prefix",
                        key_name, cf->archive_path);
            continue;
        }
        if (!json_text_or_lines(v_body, &body, WSAP_SNIPPET_MAX_BODY) || !body[0]) {
            report_diag(report, "Skipped snippet '%s' in %s: invalid or oversized body",
                        key_name, cf->archive_path);
            free_prefix_list(prefixes, prefix_count);
            free(body);
            continue;
        }
        if (yyjson_is_str(v_desc)) {
            const char *desc_str = json_cstr(v_desc);
            if (!desc_str) {
                report_diag(report, "Skipped snippet '%s' in %s: invalid description",
                            key_name, cf->archive_path);
                free_prefix_list(prefixes, prefix_count);
                free(body);
                continue;
            }
            description = strdup(desc_str);
        } else {
            description = strdup("");
        }
        if (!description || !json_scope_string(v_scope, scope, sizeof(scope))) {
            report_diag(report, "Skipped snippet '%s' in %s: invalid scope",
                        key_name, cf->archive_path);
            free_prefix_list(prefixes, prefix_count);
            free(body);
            free(description);
            continue;
        }
        for (size_t pi = 0u; pi < prefix_count; pi++) {
            if (list->count >= WSAP_VSIX_MAX_SNIPPETS) {
                report_diag(report, "Reached %u-snippet limit; remaining snippets ignored",
                            (unsigned)WSAP_VSIX_MAX_SNIPPETS);
                limit_hit = true;
                break;
            }
            wsap_snippet s = {
                .extension_id = (char *)ext_id,
                .extension_name = (char *)ext_name,
                .language = (char *)cf->language,
                .scope = scope,
                .name = (char *)key_name,
                .prefix = prefixes[pi],
                .description = description,
                .body = body,
            };
            if (!snippet_list_push(list, &s)) {
                report_diag(report, "Out of memory loading snippet '%s'", key_name);
                limit_hit = true;
                break;
            }
            added++;
        }
        free_prefix_list(prefixes, prefix_count);
        free(body);
        free(description);
    }
    yyjson_doc_free(doc);
    return added > 0u;
}

static bool load_snippet_files(const unsigned char *archive_data, size_t archive_len,
                               contrib_file *files, size_t file_count,
                               const char *ext_id, const char *ext_name,
                               wsap_snippet_list *list,
                               wsap_vsix_report *report)
{
    struct archive *ar = archive_read_new();
    if (!ar) {
        report_fail(report, "Out of memory opening VSIX archive");
        return false;
    }
    archive_read_support_format_zip(ar);
    if (archive_read_open_memory(ar, archive_data, archive_len) != ARCHIVE_OK) {
        report_fail(report, "Cannot read VSIX archive: %s",
                    archive_error_string(ar) ? archive_error_string(ar) : "invalid zip");
        archive_read_free(ar);
        return false;
    }
    size_t budget = WSAP_VSIX_MAX_READ_BUDGET;
    size_t entries = 0u;
    bool fatal = false;
    struct archive_entry *entry = NULL;
    int rc = ARCHIVE_OK;
    while ((rc = archive_read_next_header(ar, &entry)) == ARCHIVE_OK) {
        entries++;
        if (entries > WSAP_VSIX_MAX_ENTRIES) {
            report_fail(report, "VSIX archive contains more than %u entries",
                        (unsigned)WSAP_VSIX_MAX_ENTRIES);
            fatal = true;
            break;
        }
        const char *raw_name = archive_entry_pathname(entry);
        char name[WSAP_VSIX_MAX_PATH];
        if (!raw_name || !normalize_archive_path(raw_name, name, sizeof(name))) {
            if (raw_name) report_diag(report, "Skipped unsafe archive entry name");
            continue;
        }
        for (size_t i = 0u; i < file_count; i++) {
            if (strcmp(name, files[i].archive_path) != 0) continue;
            if (files[i].loaded) {
                report_diag(report, "Ignored duplicate archive entry for %s", name);
                break;
            }
            files[i].loaded = true;
            unsigned char *data = NULL;
            size_t len = 0u;
            if (read_entry_bounded(ar, entry, name, WSAP_VSIX_MAX_SNIPPET_FILE_BYTES,
                                   &budget, &data, &len, report)) {
                parse_snippet_file(data, len, &files[i], ext_id, ext_name,
                                   list, report);
                free(data);
            }
            break;
        }
        archive_read_data_skip(ar);
    }
    if (rc != ARCHIVE_OK && rc != ARCHIVE_EOF) {
        report_fail(report, "Cannot scan VSIX archive: %s",
                    archive_error_string(ar) ? archive_error_string(ar) : "archive error");
        fatal = true;
    }
    archive_read_free(ar);
    if (fatal) return false;
    for (size_t i = 0u; i < file_count; i++) {
        if (!files[i].loaded) {
            report_diag(report, "Snippet file not found in VSIX: %s", files[i].archive_path);
        }
    }
    return list->count > 0u;
}

#endif /* WSAP_HAS_LIBARCHIVE */

bool wsap_vsix_install_local(const char *vsix_path, const char *dest_dir,
                             wsap_vsix_report *report)
{
    wsap_vsix_report local_report;
    if (!report) report = &local_report;
    memset(report, 0, sizeof(*report));
    if (!vsix_path || !vsix_path[0]) {
        report_fail(report, "VSIX path is empty");
        return false;
    }
#ifndef WSAP_HAS_LIBARCHIVE
    (void)dest_dir;
    report_fail(report, "libarchive support is not compiled in");
    return false;
#else
    struct stat st;
    if (stat(vsix_path, &st) != 0 || !S_ISREG(st.st_mode)) {
        report_fail(report, "VSIX is not a readable regular file: %s", vsix_path);
        return false;
    }
    if (st.st_size <= 0 || (uint64_t)st.st_size > (uint64_t)WSAP_VSIX_MAX_ARCHIVE_BYTES) {
        report_fail(report, "VSIX size exceeds %u bytes or is empty",
                    (unsigned)WSAP_VSIX_MAX_ARCHIVE_BYTES);
        return false;
    }
    unsigned char *archive_data = NULL;
    size_t archive_len = 0u;
    if (!read_regular_file(vsix_path, WSAP_VSIX_MAX_ARCHIVE_BYTES,
                           &archive_data, &archive_len)) {
        report_fail(report, "Cannot read VSIX file: %s", vsix_path);
        return false;
    }

    unsigned char *pkg_data = NULL;
    size_t pkg_len = 0u;
    char package_dir[64] = { 0 };
    if (!find_package_entry(archive_data, archive_len, &pkg_data, &pkg_len,
                            package_dir, sizeof(package_dir), report)) {
        free(archive_data);
        free(pkg_data);
        if (!report->summary[0]) report_summary(report, "VSIX package.json not found");
        return false;
    }
    yyjson_doc *pkg_doc = yyjson_read((const char *)pkg_data, pkg_len,
                                      YYJSON_READ_ALLOW_BOM);
    free(pkg_data);
    if (!pkg_doc) {
        report_fail(report, "VSIX package.json contains invalid JSON");
        free(archive_data);
        return false;
    }
    yyjson_val *pkg_root = yyjson_doc_get_root(pkg_doc);
    if (!yyjson_is_obj(pkg_root)) {
        report_fail(report, "VSIX package.json root is not an object");
        yyjson_doc_free(pkg_doc);
        free(archive_data);
        return false;
    }
    char ext_id[WSAP_VSIX_MAX_TEXT];
    char ext_name[WSAP_VSIX_MAX_TEXT];
    const char *publisher = json_cstr(yyjson_obj_get(pkg_root, "publisher"));
    const char *name = json_cstr(yyjson_obj_get(pkg_root, "name"));
    const char *display = json_cstr(yyjson_obj_get(pkg_root, "displayName"));
    if (publisher && publisher[0] && name && name[0]) {
        snprintf(ext_id, sizeof(ext_id), "%s.%s", publisher, name);
    } else if (name && name[0]) {
        snprintf(ext_id, sizeof(ext_id), "%s", name);
    } else {
        copy_trimmed(ext_id, sizeof(ext_id), path_basename(vsix_path));
    }
    copy_trimmed(ext_name, sizeof(ext_name), (display && display[0]) ? display : ext_id);
    if (!ext_id[0]) snprintf(ext_id, sizeof(ext_id), "local-vsix");
    if (!ext_name[0]) snprintf(ext_name, sizeof(ext_name), "%s", ext_id);

    contrib_file files[WSAP_VSIX_MAX_CONTRIB_FILES];
    memset(files, 0, sizeof(files));
    size_t file_count = 0u;
    if (!parse_contributes(pkg_root, package_dir, files, &file_count, report)) {
        yyjson_doc_free(pkg_doc);
        free(archive_data);
        return false;
    }
    yyjson_doc_free(pkg_doc);

    wsap_snippet_list fresh = { 0 };
    if (!load_snippet_files(archive_data, archive_len, files, file_count,
                            ext_id, ext_name, &fresh, report)) {
        free(archive_data);
        wsap_snippet_list_free(&fresh);
        if (!report->summary[0]) {
            report_fail(report, "VSIX contains no usable declarative snippets");
        }
        return false;
    }
    free(archive_data);

    char *owned_dir = NULL;
    const char *store_dir = dest_dir;
    if (!store_dir || !store_dir[0]) {
        owned_dir = wsap_snippets_data_dir();
        store_dir = owned_dir;
    }
    if (!store_dir || !store_dir[0]) {
        free(owned_dir);
        wsap_snippet_list_free(&fresh);
        report_fail(report, "Cannot determine snippet store directory");
        return false;
    }

    char *store_path = path_join(store_dir, "installed.json");
    if (!store_path) {
        free(owned_dir);
        wsap_snippet_list_free(&fresh);
        report_fail(report, "Out of memory");
        return false;
    }
    wsap_snippet_list existing = { 0 };
    char load_err[128] = { 0 };
    bool existing_ok = store_load_internal(store_path, &existing, load_err, sizeof(load_err));
    free(store_path);
    if (!existing_ok) {
        free(owned_dir);
        wsap_snippet_list_free(&fresh);
        report_fail(report, "Existing snippet store is invalid: %s",
                    load_err[0] ? load_err : "store could not be loaded");
        return false;
    }

    size_t kept = 0u;
    for (size_t i = 0u; i < existing.count; i++) {
        if (existing.items[i].extension_id &&
            strcmp(existing.items[i].extension_id, ext_id) == 0) {
            snippet_free_fields(&existing.items[i]);
            continue;
        }
        if (kept != i) existing.items[kept] = existing.items[i];
        kept++;
    }
    existing.count = kept;

    size_t fresh_count = fresh.count;
    if (fresh_count > 0u) {
        if (fresh_count > SIZE_MAX / sizeof(wsap_snippet) - existing.count) {
            free(owned_dir);
            wsap_snippet_list_free(&fresh);
            wsap_snippet_list_free(&existing);
            report_fail(report, "Out of memory");
            return false;
        }
        wsap_snippet *grown = realloc(existing.items,
                                      (existing.count + fresh_count) * sizeof(*grown));
        if (!grown) {
            free(owned_dir);
            wsap_snippet_list_free(&fresh);
            wsap_snippet_list_free(&existing);
            report_fail(report, "Out of memory");
            return false;
        }
        existing.items = grown;
        memcpy(&existing.items[existing.count], fresh.items,
               fresh_count * sizeof(*fresh.items));
        existing.count += fresh_count;
        free(fresh.items);
        memset(&fresh, 0, sizeof(fresh));
    }

    char write_err[128] = { 0 };
    bool wrote = store_write_internal(store_dir, &existing, write_err, sizeof(write_err));
    wsap_snippet_list_free(&existing);
    free(owned_dir);
    if (!wrote) {
        report_fail(report, "Failed to persist snippets: %s",
                    write_err[0] ? write_err : "store write error");
        return false;
    }
    report->ok = true;
    report->snippet_count = fresh_count;
    report_summary(report, "Installed %zu snippet%s from %s",
                   fresh_count, fresh_count == 1u ? "" : "s", ext_id);
    return true;
#endif
}
