#ifdef __linux__
#define _GNU_SOURCE
#else
#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE
#endif

#include "ide/lsp/lsp.h"
#include "ide/config_file.h"
#include "ide/python/python.h"
#include "editor/position.h"
#include "ide/glob_internal.h"
#include "ide/process/subprocess.h"
#include "platform/program.h"
#include "platform/path.h"
#ifdef _WIN32
#include "ide/task/launch.h"
#include "platform/win32/child.h"
#include "platform/win32/utf.h"
#endif

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <yyjson.h>

#define WSAP_LSP_MAX_MSG_BYTES (64u * 1024u * 1024u)
#define WSAP_LSP_MAX_RECURSION 64

static _Atomic uint64_t g_client_session_counter;

typedef struct bytebuf {
    char *data;
    size_t len;
    size_t cap;
} bytebuf;

typedef struct pending_req {
    int64_t id;
    wsap_lsp_request_kind kind;
    wsap_lsp_response_cb cb;
    void *user_data;
} pending_req;

typedef struct open_doc {
    char *uri;
    int32_t version;
    char *text;
    uint64_t text_id;
    uint64_t revision;
    uint64_t edit_offset;
    uint32_t edit_column;
    wsap_lsp_position eof;
    /* The last publishDiagnostics message, or NULL if the text changed after it. Code
     * action requests return its diagnostics as received, because servers find fixes by
     * private fields. Those can hold edits that would land in the wrong place later. */
    yyjson_doc *diagnostics;
} open_doc;

/* One pattern from a workspace/didChangeWatchedFiles registration. */
typedef struct file_watch {
    char *id;
    char *pattern;
    unsigned kinds; /* Bit n - 1 selects the FileChangeType n. */
} file_watch;

struct wsap_lsp_client {
    uint64_t session_id;
    struct wsap_process child;
    char errors[2048]; /* The end of the error output. */
    size_t error_length;
    char *version;
    bool alive;
    bool dispatching;
    bool destroy_pending;
    int text_sync_kind; /* LSP TextDocumentSyncKind: 0=none, 1=full, 2=incremental. */
    bool document_highlight_supported;
    bool prepare_rename_supported;
    bool workspace_supported, workspace_incomplete;
    char *diagnostic_identifier;
    int64_t workspace_request;
    uint64_t diagnostic_batch;
    char *root_path;
    char *root_uri;
    wsap_lsp_callbacks callbacks;
    int64_t next_id;
    /* Unversioned rename replies can also name other open documents. */
    int64_t valid_rename_from;
    bytebuf in_buf;
    bytebuf out_buf;
    size_t out_pos;
    pending_req *pending;
    size_t pending_count;
    size_t pending_cap;
    open_doc *docs;
    size_t doc_count;
    size_t doc_cap;
    file_watch *watches;
    size_t watch_count;
    size_t watch_cap;
};

static char *dup_str(const char *src)
{
    if (!src)
        return NULL;
    size_t len = strlen(src);
    char *out = malloc(len + 1);
    if (!out)
        return NULL;
    memcpy(out, src, len + 1);
    return out;
}

static char *dup_json_str(yyjson_val *v)
{
    return yyjson_is_str(v) ? dup_str(yyjson_get_str(v)) : NULL;
}

static bool bb_append(bytebuf *bb, const char *src, size_t len)
{
    if (len == 0)
        return true;
    if (bb->len >= SIZE_MAX - 1u || len > SIZE_MAX - 1u - bb->len)
        return false;
    size_t need = bb->len + len + 1;
    if (need > bb->cap) {
        size_t cap = bb->cap ? bb->cap : 4096;
        while (cap < need)
            cap = (cap > SIZE_MAX / 2) ? need : cap * 2;
        char *next = realloc(bb->data, cap);
        if (!next)
            return false;
        bb->data = next;
        bb->cap = cap;
    }
    memcpy(bb->data + bb->len, src, len);
    bb->len += len;
    bb->data[bb->len] = '\0';
    return true;
}

static void bb_consume(bytebuf *bb, size_t n)
{
    if (n >= bb->len) {
        bb->len = 0;
        if (bb->data)
            bb->data[0] = '\0';
        return;
    }
    memmove(bb->data, bb->data + n, bb->len - n);
    bb->len -= n;
    bb->data[bb->len] = '\0';
}

char *wsap_lsp_path_to_uri(const char *path)
{
    if (!wsap_path_absolute(path)) return NULL;
    bool drive = wsap_drive_path(path);
    bytebuf bb = { 0 };
    if (!bb_append(&bb, "file:///", drive ? 8 : 7))
        return NULL;
    static const char hex[] = "0123456789ABCDEF";
    for (const unsigned char *p = (const unsigned char *)path; *p; p++) {
        unsigned char c = *p;
#ifdef _WIN32
        if (c == '\\') c = '/';
#endif
        if ((c < 128 && isalnum(c)) || c == '/' || c == '-' || c == '_' ||
            c == '.' || c == '~' || (c == ':' && drive && p == (const unsigned char *)path + 1)) {
            char ch = (char)c;
            if (!bb_append(&bb, &ch, 1)) {
                free(bb.data);
                return NULL;
            }
        } else {
            char enc[3] = { '%', hex[c >> 4], hex[c & 0x0f] };
            if (!bb_append(&bb, enc, 3)) {
                free(bb.data);
                return NULL;
            }
        }
    }
    return bb.data;
}

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

char *wsap_lsp_uri_to_path(const char *uri)
{
    if (!uri || strncasecmp(uri, "file://", 7) != 0)
        return NULL;
    const char *p = uri + 7;
    if (strncasecmp(p, "localhost/", 10) == 0)
        p += 9;
    if (*p != '/')
        return NULL;
    size_t len = strlen(p);
    char *out = malloc(len + 1);
    if (!out)
        return NULL;
    size_t oi = 0;
    for (size_t i = 0; i < len; i++) {
        if (p[i] == '%' && i + 2 < len) {
            int hi = hex_val(p[i + 1]);
            int lo = hex_val(p[i + 2]);
            if (hi >= 0 && lo >= 0) {
                if (!(hi | lo)) {
                    free(out);
                    return NULL;
                }
                out[oi++] = (char)((hi << 4) | lo);
                i += 2;
                continue;
            }
        }
        out[oi++] = p[i];
    }
    out[oi] = '\0';
    if (*out == '/' && wsap_drive_path(out + 1)) memmove(out, out + 1, oi);
    return out;
}

static void flush_out(wsap_lsp_client *client)
{
    if (!client->alive || client->child.in == WSAP_NO_PIPE || client->out_pos >= client->out_buf.len)
        return;
    struct pollfd pfd = { .fd = wsap_pipe_fd(client->child.in), .events = POLLOUT };
    if (poll(&pfd, 1, 0) <= 0)
        return;
    if (pfd.revents & (POLLERR | POLLHUP)) {
        client->alive = false;
        return;
    }
    while (client->out_pos < client->out_buf.len) {
        ssize_t nw = wsap_pipe_write(client->child.in,
                                         client->out_buf.data + client->out_pos,
                                         client->out_buf.len - client->out_pos);
        if (nw > 0) {
            client->out_pos += (size_t)nw;
        } else if (nw < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            break;
        } else if (nw < 0 && errno == EINTR) {
            continue;
        } else {
            client->alive = false;
            break;
        }
    }
    if (client->out_pos >= client->out_buf.len) {
        client->out_buf.len = 0;
        client->out_pos = 0;
        /* An incremental server receives a large file on open, then small
         * edits. Release the file-sized queue once the pipe drains. */
        if (client->text_sync_kind == 2 && client->out_buf.cap > 256 * 1024) {
            free(client->out_buf.data);
            client->out_buf = (bytebuf){0};
        }
    }
}

static bool send_json_doc(wsap_lsp_client *client, yyjson_mut_doc *mdoc)
{
    if (!client || !client->alive || !mdoc)
        return false;
    size_t body_len = 0;
    char *body = yyjson_mut_write(mdoc, 0, &body_len);
    if (!body)
        return false;
    char header[64];
    int hlen = snprintf(header, sizeof(header), "Content-Length: %zu\r\n\r\n", body_len);
    bool ok = (hlen > 0) &&
              bb_append(&client->out_buf, header, (size_t)hlen) &&
              bb_append(&client->out_buf, body, body_len);
    free(body);
    if (ok)
        flush_out(client);
    return ok;
}

static int64_t register_pending(wsap_lsp_client *client,
                                wsap_lsp_request_kind kind,
                                wsap_lsp_response_cb cb, void *user_data)
{
    if (client->next_id == INT64_MAX)
        return -1;
    if (client->pending_count == client->pending_cap) {
        if (client->pending_cap > SIZE_MAX / 2u / sizeof(*client->pending))
            return -1;
        size_t ncap = client->pending_cap ? client->pending_cap * 2 : 16;
        pending_req *next = realloc(client->pending, ncap * sizeof(*next));
        if (!next)
            return -1;
        client->pending = next;
        client->pending_cap = ncap;
    }
    int64_t id = client->next_id++;
    client->pending[client->pending_count++] = (pending_req){
        .id = id,
        .kind = kind,
        .cb = cb,
        .user_data = user_data,
    };
    return id;
}

static void pop_last_pending(wsap_lsp_client *client)
{
    if (client->pending_count > 0)
        client->pending_count--;
}

static int64_t send_request(wsap_lsp_client *client, const char *method,
                            wsap_lsp_request_kind kind, yyjson_mut_doc *mdoc,
                            yyjson_mut_val *params, wsap_lsp_response_cb cb,
                            void *user_data)
{
    if (!client || !client->alive) {
        yyjson_mut_doc_free(mdoc);
        return -1;
    }
    int64_t id = register_pending(client, kind, cb, user_data);
    if (id < 0) {
        yyjson_mut_doc_free(mdoc);
        return -1;
    }
    yyjson_mut_val *root = yyjson_mut_obj(mdoc);
    if (!root) {
        yyjson_mut_doc_free(mdoc);
        pop_last_pending(client);
        return -1;
    }
    yyjson_mut_doc_set_root(mdoc, root);
    yyjson_mut_obj_add_str(mdoc, root, "jsonrpc", "2.0");
    yyjson_mut_obj_add_int(mdoc, root, "id", id);
    yyjson_mut_obj_add_strcpy(mdoc, root, "method", method);
    if (params)
        yyjson_mut_obj_add_val(mdoc, root, "params", params);
    else
        yyjson_mut_obj_add_null(mdoc, root, "params");

    bool ok = send_json_doc(client, mdoc);
    yyjson_mut_doc_free(mdoc);
    if (!ok) {
        pop_last_pending(client);
        return -1;
    }
    return id;
}

static bool send_notification(wsap_lsp_client *client, const char *method,
                              yyjson_mut_doc *mdoc, yyjson_mut_val *params)
{
    if (!client || !client->alive) {
        yyjson_mut_doc_free(mdoc);
        return false;
    }
    yyjson_mut_val *root = yyjson_mut_obj(mdoc);
    if (!root) {
        yyjson_mut_doc_free(mdoc);
        return false;
    }
    yyjson_mut_doc_set_root(mdoc, root);
    yyjson_mut_obj_add_str(mdoc, root, "jsonrpc", "2.0");
    yyjson_mut_obj_add_strcpy(mdoc, root, "method", method);
    if (params)
        yyjson_mut_obj_add_val(mdoc, root, "params", params);
    bool ok = send_json_doc(client, mdoc);
    yyjson_mut_doc_free(mdoc);
    return ok;
}

static void add_pos(yyjson_mut_doc *mdoc, yyjson_mut_val *obj, const char *key,
                    wsap_lsp_position pos)
{
    yyjson_mut_val *pv = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_uint(mdoc, pv, "line", pos.line);
    yyjson_mut_obj_add_uint(mdoc, pv, "character", pos.character);
    yyjson_mut_obj_add_val(mdoc, obj, key, pv);
}

static void add_range(yyjson_mut_doc *mdoc, yyjson_mut_val *obj,
                      const char *key, wsap_lsp_range range)
{
    yyjson_mut_val *rv = yyjson_mut_obj(mdoc);
    add_pos(mdoc, rv, "start", range.start);
    add_pos(mdoc, rv, "end", range.end);
    yyjson_mut_obj_add_val(mdoc, obj, key, rv);
}

static void add_text_doc_id(yyjson_mut_doc *mdoc, yyjson_mut_val *obj,
                            const char *uri)
{
    yyjson_mut_val *td = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_strcpy(mdoc, td, "uri", uri);
    yyjson_mut_obj_add_val(mdoc, obj, "textDocument", td);
}

static bool json_int_in_range(yyjson_val *v, int min_val, int max_val, int *out)
{
    if (!yyjson_is_int(v))
        return false;
    if (yyjson_is_uint(v)) {
        uint64_t u = yyjson_get_uint(v);
        if (max_val < 0 || u > (uint64_t)max_val || (min_val > 0 && u < (uint64_t)min_val))
            return false;
        *out = (int)u;
        return true;
    }
    int64_t s = yyjson_get_sint(v);
    if (s < (int64_t)min_val || s > (int64_t)max_val)
        return false;
    *out = (int)s;
    return true;
}

static wsap_lsp_position parse_pos(yyjson_val *v)
{
    wsap_lsp_position p = { 0, 0 };
    if (yyjson_is_obj(v)) {
        yyjson_val *line = yyjson_obj_get(v, "line");
        yyjson_val *ch = yyjson_obj_get(v, "character");
        if (yyjson_is_uint(line) && yyjson_get_uint(line) <= UINT32_MAX)
            p.line = (uint32_t)yyjson_get_uint(line);
        if (yyjson_is_uint(ch) && yyjson_get_uint(ch) <= UINT32_MAX)
            p.character = (uint32_t)yyjson_get_uint(ch);
    }
    return p;
}

static wsap_lsp_range parse_range(yyjson_val *v)
{
    wsap_lsp_range r = { { 0, 0 }, { 0, 0 } };
    if (yyjson_is_obj(v)) {
        r.start = parse_pos(yyjson_obj_get(v, "start"));
        r.end = parse_pos(yyjson_obj_get(v, "end"));
    }
    return r;
}

/* Wraps text in a code fence, which Markdown shows as written. The fence is
 * longer than any backtick run in text. */
static char *fence_text(const char *lang, const char *text)
{
    size_t fence = 3;
    for (const char *p = text; *p;) {
        size_t run = strspn(p, "`");
        if (run >= fence)
            fence = run + 1;
        p += run ? run : strcspn(p, "`");
    }
    bytebuf bb = { 0 };
    bool ok = true;
    for (size_t i = 0; ok && i < fence; i++)
        ok = bb_append(&bb, "`", 1);
    ok = ok && bb_append(&bb, lang, strlen(lang)) && bb_append(&bb, "\n", 1) &&
         bb_append(&bb, text, strlen(text)) && bb_append(&bb, "\n", 1);
    for (size_t i = 0; ok && i < fence; i++)
        ok = bb_append(&bb, "`", 1);
    if (!ok) {
        free(bb.data);
        return NULL;
    }
    return bb.data;
}

/* Returns MarkupContent, MarkedString, or an array of MarkedString as Markdown.
 * A bare string is Markdown in hover contents but plain text in documentation. */
static char *parse_markup_depth(yyjson_val *v, bool string_is_markdown, int depth)
{
    if (depth > WSAP_LSP_MAX_RECURSION)
        return NULL;
    if (yyjson_is_str(v)) {
        const char *text = yyjson_get_str(v);
        return string_is_markdown || !text[0] ? dup_str(text) : fence_text("", text);
    }
    if (yyjson_is_obj(v)) {
        const char *text = yyjson_get_str(yyjson_obj_get(v, "value"));
        const char *lang = yyjson_get_str(yyjson_obj_get(v, "language"));
        const char *kind = yyjson_get_str(yyjson_obj_get(v, "kind"));
        if (!text || !text[0])
            return text ? dup_str(text) : NULL;
        if (lang)
            return fence_text(lang, text);
        return kind && strcmp(kind, "plaintext") == 0 ? fence_text("", text) : dup_str(text);
    }
    if (yyjson_is_arr(v)) {
        bytebuf bb = { 0 };
        size_t i, max;
        yyjson_val *el;
        yyjson_arr_foreach(v, i, max, el) {
            char *part = parse_markup_depth(el, string_is_markdown, depth + 1);
            if (!part)
                continue;
            if (bb.len > 0)
                (void)bb_append(&bb, "\n\n", 2);
            (void)bb_append(&bb, part, strlen(part));
            free(part);
        }
        return bb.data;
    }
    return NULL;
}

static char *parse_markup(yyjson_val *v, bool string_is_markdown)
{
    return parse_markup_depth(v, string_is_markdown, 0);
}

void wsap_lsp_text_edits_free(wsap_lsp_text_edit *edits, size_t count)
{
    for (size_t i = 0; i < count; i++)
        free(edits[i].new_text);
    free(edits);
}

struct wsap_lsp_completions {
    yyjson_doc *doc;
    size_t refs, count;
    yyjson_val *items[];
};

static wsap_lsp_completions *completion_list(yyjson_doc *doc, yyjson_val *result, size_t *count)
{
    yyjson_val *items = yyjson_is_arr(result) ? result : yyjson_obj_get(result, "items");
    size_t n = yyjson_arr_size(items);
    if (!n || n > (SIZE_MAX - sizeof(wsap_lsp_completions)) / sizeof(yyjson_val *)) return NULL;
    wsap_lsp_completions *list = malloc(sizeof(*list) + n * sizeof(*list->items));
    if (!list) return NULL;
    list->refs = 1;
    list->doc = doc;
    list->count = *count = n;
    size_t i, max;
    yyjson_val *item;
    yyjson_arr_foreach(items, i, max, item) list->items[i] = item;
    return list;
}

wsap_lsp_completions *wsap_lsp_completions_retain(wsap_lsp_completions *list)
{
    if (list) ++list->refs;
    return list;
}

void wsap_lsp_completions_release(wsap_lsp_completions *list)
{
    if (list && !--list->refs) {
        yyjson_doc_free(list->doc);
        free(list);
    }
}

bool wsap_lsp_completion_at(const wsap_lsp_completions *list, size_t index,
                            wsap_lsp_completion_item *out)
{
    if (!list || index >= list->count || !out) return false;
    yyjson_val *entry = list->items[index];
    const char *label = wsap_config_string(yyjson_obj_get(entry, "label"));
    if (!label || !*label || yyjson_get_int(yyjson_obj_get(entry, "insertTextFormat")) == 2)
        return false;
    yyjson_val *details = yyjson_obj_get(entry, "labelDetails");
    const char *detail = wsap_config_string(yyjson_obj_get(details, "description"));
    if (!detail || !*detail) detail = wsap_config_string(yyjson_obj_get(details, "detail"));
    if (!detail || !*detail) detail = wsap_config_string(yyjson_obj_get(entry, "detail"));
    *out = (wsap_lsp_completion_item){
        .label = label, .detail = detail,
        .filter_text = wsap_config_string(yyjson_obj_get(entry, "filterText")),
        .kind = (int)yyjson_get_int(yyjson_obj_get(entry, "kind")),
        .has_additional_edits = yyjson_arr_size(yyjson_obj_get(entry, "additionalTextEdits")) != 0,
    };
    return true;
}

static bool read_edit_position(yyjson_val *value, wsap_lsp_position *out)
{
    yyjson_val *line = yyjson_obj_get(value, "line"), *col = yyjson_obj_get(value, "character");
    if (!yyjson_is_uint(line) || !yyjson_is_uint(col) ||
        yyjson_get_uint(line) > INT32_MAX || yyjson_get_uint(col) > INT32_MAX) return false;
    *out = (wsap_lsp_position){(uint32_t)yyjson_get_uint(line), (uint32_t)yyjson_get_uint(col)};
    return true;
}

static bool read_edit_range(yyjson_val *value, wsap_lsp_range *out)
{
    return read_edit_position(yyjson_obj_get(value, "start"), &out->start) &&
           read_edit_position(yyjson_obj_get(value, "end"), &out->end) &&
           (out->start.line < out->end.line ||
            (out->start.line == out->end.line && out->start.character <= out->end.character));
}

static bool read_text_edit(yyjson_val *value, wsap_lsp_text_edit *edit)
{
    const char *text = wsap_config_string(yyjson_obj_get(value, "newText"));
    return text && read_edit_range(yyjson_obj_get(value, "range"), &edit->range) &&
           (edit->new_text = dup_str(text)) != NULL;
}

wsap_lsp_text_edit *wsap_lsp_completion_edits(const wsap_lsp_completions *list, size_t index,
                                              wsap_lsp_range fallback, bool replace,
                                              size_t *count)
{
    if (!count) return NULL;
    *count = 0;
    wsap_lsp_completion_item item;
    if (!wsap_lsp_completion_at(list, index, &item)) return NULL;
    yyjson_val *entry = list->items[index];
    yyjson_val *extra = yyjson_obj_get(entry, "additionalTextEdits");
    if (extra && !yyjson_is_arr(extra)) return NULL;
    size_t n = yyjson_arr_size(extra);
    wsap_lsp_text_edit *edits = calloc(n + 1, sizeof(*edits));
    if (!edits) return NULL;
    if (n) {
        size_t i, max;
        yyjson_val *value;
        yyjson_arr_foreach(extra, i, max, value) {
            if (!read_text_edit(value, &edits[i])) goto fail;
        }
    }
    yyjson_val *primary = yyjson_obj_get(entry, "textEdit");
    const char *text;
    if (primary) {
        text = wsap_config_string(yyjson_obj_get(primary, "newText"));
        yyjson_val *range = yyjson_obj_get(primary, "range");
        if (range) {
            if (!read_edit_range(range, &edits[n].range)) goto fail;
        } else {
            wsap_lsp_range ins, rep;
            if (!read_edit_range(yyjson_obj_get(primary, "insert"), &ins) ||
                !read_edit_range(yyjson_obj_get(primary, "replace"), &rep) ||
                ins.start.line != rep.start.line || ins.start.character != rep.start.character ||
                ins.end.line != rep.end.line || ins.end.character > rep.end.character) goto fail;
            edits[n].range = replace ? rep : ins;
        }
        if (edits[n].range.start.line != edits[n].range.end.line) goto fail;
    } else {
        yyjson_val *insert = yyjson_obj_get(entry, "insertText");
        text = insert ? wsap_config_string(insert) : item.label;
        edits[n].range = fallback;
    }
    if (!text || !(edits[n].new_text = dup_str(text))) goto fail;
    *count = n + 1;
    return edits;
fail:
    wsap_lsp_text_edits_free(edits, n + 1);
    return NULL;
}

static open_doc *doc_find(wsap_lsp_client *client, const char *uri)
{
    for (size_t i = 0; i < client->doc_count; i++) {
        if (strcmp(client->docs[i].uri, uri) == 0)
            return &client->docs[i];
    }
    return NULL;
}

void wsap_lsp_workspace_edit_clear(wsap_lsp_workspace_edit *we)
{
    for (size_t i = 0; i < we->entry_count; i++) {
        free(we->entries[i].uri);
        wsap_lsp_text_edits_free(we->entries[i].edits, we->entries[i].edit_count);
    }
    free(we->entries);
    memset(we, 0, sizeof(*we));
}

static bool parse_text_edits(yyjson_val *arr, wsap_lsp_text_edit **out, size_t *out_count)
{
    *out = NULL;
    *out_count = 0;
    if (!yyjson_is_arr(arr)) return false;
    size_t n = yyjson_arr_size(arr);
    if (!n) return true;
    wsap_lsp_text_edit *edits = calloc(n, sizeof(*edits));
    if (!edits) return false;
    size_t i, max;
    yyjson_val *value;
    yyjson_arr_foreach(arr, i, max, value) {
        if (!read_text_edit(value, &edits[i])) {
            wsap_lsp_text_edits_free(edits, i);
            return false;
        }
    }
    *out = edits;
    *out_count = n;
    return true;
}

static bool add_document_edit(wsap_lsp_workspace_edit *we, yyjson_val *uri, yyjson_val *edits)
{
    const char *path = wsap_config_string(uri);
    if (!path || !*path) return false;
    wsap_lsp_workspace_edit_entry *entry = &we->entries[we->entry_count++];
    entry->uri = dup_str(path);
    return entry->uri && parse_text_edits(edits, &entry->edits, &entry->edit_count);
}

static bool parse_workspace_edit(wsap_lsp_client *client, yyjson_val *value, wsap_lsp_workspace_edit *we)
{
    if (!yyjson_is_obj(value)) return false;
    yyjson_val *changes = yyjson_obj_get(value, "changes");
    yyjson_val *documents = yyjson_obj_get(value, "documentChanges");
    if (documents ? !yyjson_is_arr(documents) : changes && !yyjson_is_obj(changes)) return false;
    /* Versioned edits take precedence. Applying both representations can
     * duplicate insertions. Never keep a subset of a malformed workspace edit. */
    size_t count = documents ? yyjson_arr_size(documents) : yyjson_obj_size(changes);
    if (!count) return true;
    we->entries = calloc(count, sizeof(*we->entries));
    if (!we->entries) return false;
    if (documents) {
        size_t i, max;
        yyjson_val *dc;
        yyjson_arr_foreach(documents, i, max, dc) {
            yyjson_val *td = yyjson_obj_get(dc, "textDocument");
            yyjson_val *uri = yyjson_obj_get(td, "uri");
            yyjson_val *version = yyjson_obj_get(td, "version");
            const char *name = wsap_config_string(uri);
            if (!name || yyjson_obj_get(dc, "kind")) goto fail;
            if (version && !yyjson_is_null(version)) {
                const open_doc *open = doc_find(client, name);
                if (!open || !yyjson_is_int(version) || yyjson_get_sint(version) != open->version)
                    goto fail;
            }
            if (!add_document_edit(we, uri, yyjson_obj_get(dc, "edits"))) goto fail;
        }
    } else {
        size_t i, max;
        yyjson_val *key, *edits;
        yyjson_obj_foreach(changes, i, max, key, edits)
            if (!add_document_edit(we, key, edits)) goto fail;
    }
    return true;
fail:
    wsap_lsp_workspace_edit_clear(we);
    return false;
}

static bool parse_location_value(yyjson_val *el, wsap_lsp_location *loc)
{
    if (!yyjson_is_obj(el))
        return false;
    yyjson_val *uri = yyjson_obj_get(el, "uri");
    if (!uri)
        uri = yyjson_obj_get(el, "targetUri");
    if (!yyjson_is_str(uri))
        return false;
    yyjson_val *rng = yyjson_obj_get(el, "range");
    if (!rng)
        rng = yyjson_obj_get(el, "targetSelectionRange");
    if (!rng)
        rng = yyjson_obj_get(el, "targetRange");
    loc->uri = dup_str(yyjson_get_str(uri));
    if (!loc->uri)
        return false;
    loc->range = parse_range(rng);
    return true;
}

static void parse_locations(yyjson_val *v, wsap_lsp_location **out,
                            size_t *out_count)
{
    *out = NULL;
    *out_count = 0;
    if (!v || yyjson_is_null(v))
        return;
    size_t n = yyjson_is_arr(v) ? yyjson_arr_size(v) : (yyjson_is_obj(v) ? 1 : 0);
    if (n == 0)
        return;
    wsap_lsp_location *locs = calloc(n, sizeof(*locs));
    if (!locs)
        return;
    size_t count = 0;
    if (yyjson_is_obj(v)) {
        if (parse_location_value(v, &locs[count]))
            count++;
    } else if (yyjson_is_arr(v)) {
        size_t i, max;
        yyjson_val *el;
        yyjson_arr_foreach(v, i, max, el) {
            if (parse_location_value(el, &locs[count]))
                count++;
        }
    }
    *out = locs;
    *out_count = count;
}

static void collect_symbols_depth(yyjson_val *arr, const char *parent_name,
                                  wsap_lsp_symbol **out, size_t *count, size_t *cap,
                                  int depth)
{
    if (!yyjson_is_arr(arr) || depth > WSAP_LSP_MAX_RECURSION)
        return;
    size_t i, max;
    yyjson_val *sv;
    yyjson_arr_foreach(arr, i, max, sv) {
        if (!yyjson_is_obj(sv))
            continue;
        if (*count == *cap) {
            size_t ncap = *cap ? *cap * 2 : 16;
            wsap_lsp_symbol *next = realloc(*out, ncap * sizeof(*next));
            if (!next)
                return;
            *out = next;
            *cap = ncap;
        }
        wsap_lsp_symbol *sym = &(*out)[(*count)++];
        memset(sym, 0, sizeof(*sym));
        sym->name = dup_json_str(yyjson_obj_get(sv, "name"));
        sym->detail = dup_json_str(yyjson_obj_get(sv, "detail"));
        yyjson_val *cont = yyjson_obj_get(sv, "containerName");
        sym->container_name = yyjson_is_str(cont)
            ? dup_str(yyjson_get_str(cont))
            : dup_str(parent_name);
        yyjson_val *kind = yyjson_obj_get(sv, "kind");
        (void)json_int_in_range(kind, INT_MIN, INT_MAX, &sym->kind);

        yyjson_val *loc = yyjson_obj_get(sv, "location");
        if (yyjson_is_obj(loc)) {
            sym->uri = dup_json_str(yyjson_obj_get(loc, "uri"));
            sym->range = parse_range(yyjson_obj_get(loc, "range"));
            sym->selection_range = sym->range;
        } else {
            sym->range = parse_range(yyjson_obj_get(sv, "range"));
            yyjson_val *sr = yyjson_obj_get(sv, "selectionRange");
            sym->selection_range = sr ? parse_range(sr) : sym->range;
        }

        yyjson_val *children = yyjson_obj_get(sv, "children");
        if (yyjson_is_arr(children)) {
            const char *pname = sym->name;
            collect_symbols_depth(children, pname, out, count, cap, depth + 1);
        }
    }
}

static void collect_symbols(yyjson_val *arr, const char *parent_name,
                            wsap_lsp_symbol **out, size_t *count, size_t *cap)
{
    collect_symbols_depth(arr, parent_name, out, count, cap, 0);
}

static void parse_call_item(yyjson_val *v, wsap_lsp_call_hierarchy_item *item)
{
    memset(item, 0, sizeof(*item));
    if (!yyjson_is_obj(v))
        return;
    item->name = dup_json_str(yyjson_obj_get(v, "name"));
    item->detail = dup_json_str(yyjson_obj_get(v, "detail"));
    yyjson_val *kind = yyjson_obj_get(v, "kind");
    (void)json_int_in_range(kind, INT_MIN, INT_MAX, &item->kind);
    item->uri = dup_json_str(yyjson_obj_get(v, "uri"));
    item->range = parse_range(yyjson_obj_get(v, "range"));
    item->selection_range = parse_range(yyjson_obj_get(v, "selectionRange"));
    item->raw_json = yyjson_val_write(v, 0, NULL);
}

static void free_call_item(wsap_lsp_call_hierarchy_item *item)
{
    free(item->name);
    free(item->detail);
    free(item->uri);
    free(item->raw_json);
}

static void free_response(wsap_lsp_response *r)
{
    free(r->error_message);
    for (size_t i = 0; i < r->location_count; i++)
        free(r->locations[i].uri);
    free(r->locations);
    free(r->highlights);
    wsap_lsp_completions_release(r->completions);
    free(r->hover.markdown);
    for (size_t i = 0; i < r->signature_help.signature_count; i++) {
        free(r->signature_help.signatures[i].label);
        free(r->signature_help.signatures[i].documentation);
    }
    free(r->signature_help.signatures);
    free(r->prepare_rename_placeholder);
    wsap_lsp_workspace_edit_clear(&r->workspace_edit);
    for (size_t i = 0; i < r->code_action_count; i++) {
        free(r->code_actions[i].title);
        free(r->code_actions[i].kind);
        wsap_lsp_workspace_edit_clear(&r->code_actions[i].edit);
    }
    free(r->code_actions);
    wsap_lsp_text_edits_free(r->edits, r->edit_count);
    for (size_t i = 0; i < r->symbol_count; i++) {
        free(r->symbols[i].name);
        free(r->symbols[i].detail);
        free(r->symbols[i].container_name);
        free(r->symbols[i].uri);
    }
    free(r->symbols);
    for (size_t i = 0; i < r->call_item_count; i++)
        free_call_item(&r->call_items[i]);
    free(r->call_items);
    for (size_t i = 0; i < r->call_count; i++) {
        free_call_item(&r->calls[i].item);
        free(r->calls[i].from_ranges);
    }
    free(r->calls);
    for (size_t i = 0; i < r->inlay_hint_count; i++)
        free(r->inlay_hints[i].label);
    free(r->inlay_hints);
    for (size_t i = 0; i < r->folding_range_count; i++)
        free(r->folding_ranges[i].kind);
    free(r->folding_ranges);
}

static void populate_response(wsap_lsp_client *client, wsap_lsp_response *resp, yyjson_val *res)
{
    if (!res || yyjson_is_null(res))
        return;

    switch (resp->kind) {
    case WSAP_LSP_REQ_COMPLETION:
        break;
    case WSAP_LSP_REQ_HOVER:
        if (yyjson_is_obj(res)) {
            resp->hover.markdown = parse_markup(yyjson_obj_get(res, "contents"), true);
            yyjson_val *rng = yyjson_obj_get(res, "range");
            if (yyjson_is_obj(rng)) {
                resp->hover.has_range = true;
                resp->hover.range = parse_range(rng);
            }
        }
        break;
    case WSAP_LSP_REQ_SIGNATURE_HELP:
        if (yyjson_is_obj(res)) {
            yyjson_val *as = yyjson_obj_get(res, "activeSignature");
            yyjson_val *ap = yyjson_obj_get(res, "activeParameter");
            (void)json_int_in_range(as, INT_MIN, INT_MAX, &resp->signature_help.active_signature);
            (void)json_int_in_range(ap, INT_MIN, INT_MAX, &resp->signature_help.active_parameter);
            yyjson_val *sigs = yyjson_obj_get(res, "signatures");
            if (yyjson_is_arr(sigs)) {
                size_t n = yyjson_arr_size(sigs);
                resp->signature_help.signatures = n ? calloc(n, sizeof(*resp->signature_help.signatures)) : NULL;
                if (resp->signature_help.signatures) {
                    size_t i, max;
                    yyjson_val *sv;
                    yyjson_arr_foreach(sigs, i, max, sv) {
                        if (!yyjson_is_obj(sv))
                            continue;
                        wsap_lsp_signature_info *si =
                            &resp->signature_help.signatures[resp->signature_help.signature_count++];
                        si->label = dup_json_str(yyjson_obj_get(sv, "label"));
                        si->documentation = parse_markup(yyjson_obj_get(sv, "documentation"), false);
                    }
                }
            }
        }
        break;
    case WSAP_LSP_REQ_DEFINITION:
    case WSAP_LSP_REQ_DECLARATION:
    case WSAP_LSP_REQ_TYPE_DEFINITION:
    case WSAP_LSP_REQ_IMPLEMENTATION:
    case WSAP_LSP_REQ_REFERENCES:
        parse_locations(res, &resp->locations, &resp->location_count);
        break;
    case WSAP_LSP_REQ_DOCUMENT_HIGHLIGHT:
        if (yyjson_is_arr(res)) {
            size_t n = yyjson_arr_size(res);
            resp->highlights = n ? calloc(n, sizeof(*resp->highlights)) : NULL;
            if (resp->highlights) {
                size_t i, max;
                yyjson_val *hv;
                yyjson_arr_foreach(res, i, max, hv) {
                    if (!yyjson_is_obj(hv))
                        continue;
                    wsap_lsp_document_highlight_info *h =
                        &resp->highlights[resp->highlight_count++];
                    h->range = parse_range(yyjson_obj_get(hv, "range"));
                    yyjson_val *kind = yyjson_obj_get(hv, "kind");
                    (void)json_int_in_range(kind, INT_MIN, INT_MAX, &h->kind);
                }
            }
        }
        break;
    case WSAP_LSP_REQ_PREPARE_RENAME:
        if (yyjson_is_obj(res)) {
            yyjson_val *rng = yyjson_obj_get(res, "range");
            if (yyjson_is_obj(rng)) {
                resp->has_prepare_rename_range = true;
                resp->prepare_rename_range = parse_range(rng);
                resp->prepare_rename_placeholder = dup_json_str(yyjson_obj_get(res, "placeholder"));
            } else if (yyjson_obj_get(res, "start")) {
                resp->has_prepare_rename_range = true;
                resp->prepare_rename_range = parse_range(res);
            }
        }
        break;
    case WSAP_LSP_REQ_RENAME:
        if (resp->id < client->valid_rename_from || !parse_workspace_edit(client, res, &resp->workspace_edit)) {
            resp->has_error = true;
            resp->error_message = dup_str("Rename is stale or includes unsupported changes");
        }
        break;
    case WSAP_LSP_REQ_CODE_ACTION:
    case WSAP_LSP_REQ_ORGANIZE_IMPORTS:
        if (yyjson_is_arr(res)) {
            size_t n = yyjson_arr_size(res);
            resp->code_actions = n ? calloc(n, sizeof(*resp->code_actions)) : NULL;
            if (resp->code_actions) {
                size_t i, max;
                yyjson_val *av;
                yyjson_arr_foreach(res, i, max, av) {
                    if (!yyjson_is_obj(av))
                        continue;
                    wsap_lsp_code_action_info *ca = &resp->code_actions[resp->code_action_count];
                    yyjson_val *edit = yyjson_obj_get(av, "edit");
                    if (yyjson_obj_get(av, "disabled") ||
                        (edit && !parse_workspace_edit(client, edit, &ca->edit))) continue;
                    ca->title = dup_json_str(yyjson_obj_get(av, "title"));
                    ca->kind = dup_json_str(yyjson_obj_get(av, "kind"));
                    ++resp->code_action_count;
                }
            }
        }
        break;
    case WSAP_LSP_REQ_FORMATTING:
    case WSAP_LSP_REQ_RANGE_FORMATTING:
        resp->has_error = !parse_text_edits(res, &resp->edits, &resp->edit_count);
        break;
    case WSAP_LSP_REQ_DOCUMENT_SYMBOL:
    case WSAP_LSP_REQ_WORKSPACE_SYMBOL: {
        size_t cap = 0;
        collect_symbols(res, NULL, &resp->symbols, &resp->symbol_count, &cap);
        break;
    }
    case WSAP_LSP_REQ_CALL_HIERARCHY_PREPARE:
        if (yyjson_is_arr(res)) {
            size_t n = yyjson_arr_size(res);
            resp->call_items = n ? calloc(n, sizeof(*resp->call_items)) : NULL;
            if (resp->call_items) {
                size_t i, max;
                yyjson_val *cv;
                yyjson_arr_foreach(res, i, max, cv) {
                    if (yyjson_is_obj(cv))
                        parse_call_item(cv, &resp->call_items[resp->call_item_count++]);
                }
            }
        }
        break;
    case WSAP_LSP_REQ_CALL_HIERARCHY_INCOMING:
    case WSAP_LSP_REQ_CALL_HIERARCHY_OUTGOING:
        if (yyjson_is_arr(res)) {
            size_t n = yyjson_arr_size(res);
            resp->calls = n ? calloc(n, sizeof(*resp->calls)) : NULL;
            if (resp->calls) {
                const char *edge_key =
                    (resp->kind == WSAP_LSP_REQ_CALL_HIERARCHY_INCOMING) ? "from" : "to";
                size_t i, max;
                yyjson_val *cv;
                yyjson_arr_foreach(res, i, max, cv) {
                    if (!yyjson_is_obj(cv))
                        continue;
                    wsap_lsp_call_hierarchy_call *call = &resp->calls[resp->call_count++];
                    parse_call_item(yyjson_obj_get(cv, edge_key), &call->item);
                    yyjson_val *fr = yyjson_obj_get(cv, "fromRanges");
                    if (yyjson_is_arr(fr)) {
                        size_t fn = yyjson_arr_size(fr);
                        call->from_ranges = fn ? calloc(fn, sizeof(*call->from_ranges)) : NULL;
                        if (call->from_ranges) {
                            size_t fi, fmax;
                            yyjson_val *fv;
                            yyjson_arr_foreach(fr, fi, fmax, fv) {
                                if (yyjson_is_obj(fv))
                                    call->from_ranges[call->from_range_count++] = parse_range(fv);
                            }
                        }
                    }
                }
            }
        }
        break;
    case WSAP_LSP_REQ_INLAY_HINT:
        if (yyjson_is_arr(res)) {
            size_t n = yyjson_arr_size(res);
            resp->inlay_hints = n ? calloc(n, sizeof(*resp->inlay_hints)) : NULL;
            if (resp->inlay_hints) {
                size_t i, max;
                yyjson_val *hv;
                yyjson_arr_foreach(res, i, max, hv) {
                    if (!yyjson_is_obj(hv))
                        continue;
                    wsap_lsp_inlay_hint_info *h = &resp->inlay_hints[resp->inlay_hint_count++];
                    h->position = parse_pos(yyjson_obj_get(hv, "position"));
                    yyjson_val *lbl = yyjson_obj_get(hv, "label");
                    if (yyjson_is_str(lbl)) {
                        h->label = dup_str(yyjson_get_str(lbl));
                    } else if (yyjson_is_arr(lbl)) {
                        bytebuf bb = { 0 };
                        size_t li, lmax;
                        yyjson_val *part;
                        yyjson_arr_foreach(lbl, li, lmax, part) {
                            yyjson_val *pv = yyjson_is_obj(part) ? yyjson_obj_get(part, "value") : NULL;
                            if (yyjson_is_str(pv))
                                (void)bb_append(&bb, yyjson_get_str(pv), yyjson_get_len(pv));
                        }
                        h->label = bb.data;
                    }
                    yyjson_val *kind = yyjson_obj_get(hv, "kind");
                    (void)json_int_in_range(kind, INT_MIN, INT_MAX, &h->kind);
                    yyjson_val *pl = yyjson_obj_get(hv, "paddingLeft");
                    yyjson_val *pr = yyjson_obj_get(hv, "paddingRight");
                    h->padding_left = yyjson_is_true(pl);
                    h->padding_right = yyjson_is_true(pr);
                }
            }
        }
        break;
    case WSAP_LSP_REQ_FOLDING_RANGE:
        if (yyjson_is_arr(res)) {
            size_t n = yyjson_arr_size(res);
            resp->folding_ranges = n ? calloc(n, sizeof(*resp->folding_ranges)) : NULL;
            if (resp->folding_ranges) {
                size_t i, max;
                yyjson_val *fv;
                yyjson_arr_foreach(res, i, max, fv) {
                    if (!yyjson_is_obj(fv))
                        continue;
                    wsap_lsp_folding_range_info *fr = &resp->folding_ranges[resp->folding_range_count++];
                    yyjson_val *sl = yyjson_obj_get(fv, "startLine");
                    yyjson_val *el = yyjson_obj_get(fv, "endLine");
                    if (yyjson_is_uint(sl) && yyjson_get_uint(sl) <= UINT32_MAX)
                        fr->start_line = (uint32_t)yyjson_get_uint(sl);
                    if (yyjson_is_uint(el) && yyjson_get_uint(el) <= UINT32_MAX)
                        fr->end_line = (uint32_t)yyjson_get_uint(el);
                    fr->kind = dup_json_str(yyjson_obj_get(fv, "kind"));
                }
            }
        }
        break;
    case WSAP_LSP_REQ_INITIALIZE:
    case WSAP_LSP_REQ_SHUTDOWN:
    case WSAP_LSP_REQ_WORKSPACE_DIAGNOSTIC:
        break;
    }
}

static void parse_initialize_capabilities(wsap_lsp_client *client,
                                          yyjson_val *result)
{
    if (!client || !yyjson_is_obj(result))
        return;
    free(client->version);
    client->version = dup_json_str(yyjson_obj_get(yyjson_obj_get(result, "serverInfo"), "version"));
    yyjson_val *caps = yyjson_obj_get(result, "capabilities");
    if (!yyjson_is_obj(caps))
        return;
    yyjson_val *provider = yyjson_obj_get(caps, "diagnosticProvider");
    client->workspace_supported = yyjson_is_true(yyjson_obj_get(provider, "workspaceDiagnostics"));
    free(client->diagnostic_identifier);
    client->diagnostic_identifier = dup_json_str(yyjson_obj_get(provider, "identifier"));
    yyjson_val *sync = yyjson_obj_get(caps, "textDocumentSync");
    int kind = -1;
    if (json_int_in_range(sync, 0, 2, &kind)) {
        client->text_sync_kind = kind;
    } else if (yyjson_is_obj(sync) &&
               json_int_in_range(yyjson_obj_get(sync, "change"), 0, 2, &kind)) {
        client->text_sync_kind = kind;
    }
    if (client->text_sync_kind != 2) {
        /* Drop snapshots retained before initialize once full/no sync is confirmed. */
        for (size_t i = 0; i < client->doc_count; i++) {
            free(client->docs[i].text);
            client->docs[i].text = NULL;
        }
    }
    yyjson_val *dh = yyjson_obj_get(caps, "documentHighlightProvider");
    client->document_highlight_supported = yyjson_is_true(dh) || yyjson_is_obj(dh);
    yyjson_val *ren = yyjson_obj_get(caps, "renameProvider");
    if (yyjson_is_obj(ren)) {
        yyjson_val *pp = yyjson_obj_get(ren, "prepareProvider");
        client->prepare_rename_supported = yyjson_is_bool(pp) && yyjson_get_bool(pp);
    } else {
        client->prepare_rename_supported = false;
    }
}

#define FILE_WATCH_METHOD "workspace/didChangeWatchedFiles"

static void register_file_watches(wsap_lsp_client *client, yyjson_val *params)
{
    yyjson_val *regs = yyjson_obj_get(params, "registrations");
    if (!yyjson_is_arr(regs)) return;
    size_t i, max;
    yyjson_val *item;
    yyjson_arr_foreach(regs, i, max, item) {
        const char *method = yyjson_get_str(yyjson_obj_get(item, "method"));
        const char *id = yyjson_get_str(yyjson_obj_get(item, "id"));
        if (!method || !id || strcmp(method, FILE_WATCH_METHOD)) continue;
        yyjson_val *watchers = yyjson_obj_get(yyjson_obj_get(item, "registerOptions"), "watchers");
        if (!yyjson_is_arr(watchers)) continue;
        size_t j, count;
        yyjson_val *watcher;
        yyjson_arr_foreach(watchers, j, count, watcher) {
            const char *pattern = yyjson_get_str(yyjson_obj_get(watcher, "globPattern"));
            if (!pattern) continue;
            if (client->watch_count == client->watch_cap) {
                size_t cap = client->watch_cap ? client->watch_cap * 2u : 8u;
                file_watch *grown = realloc(client->watches, cap * sizeof(*grown));
                if (!grown) return;
                client->watches = grown;
                client->watch_cap = cap;
            }
            yyjson_val *kind = yyjson_obj_get(watcher, "kind");
            file_watch watch = {
                .id = dup_str(id), .pattern = dup_str(pattern),
                .kinds = yyjson_is_uint(kind) ? (unsigned)(yyjson_get_uint(kind) & 7u) : 7u,
            };
            if (!watch.id || !watch.pattern) {
                free(watch.id);
                free(watch.pattern);
                return;
            }
            client->watches[client->watch_count++] = watch;
        }
    }
}

static void unregister_file_watches(wsap_lsp_client *client, yyjson_val *params)
{
    /* The protocol misspells this name. */
    yyjson_val *unregs = yyjson_obj_get(params, "unregisterations");
    if (!yyjson_is_arr(unregs)) return;
    size_t i, max;
    yyjson_val *item;
    yyjson_arr_foreach(unregs, i, max, item) {
        const char *id = yyjson_get_str(yyjson_obj_get(item, "id"));
        for (size_t j = client->watch_count; id && j > 0u; j--) {
            file_watch *watch = &client->watches[j - 1u];
            if (strcmp(watch->id, id)) continue;
            free(watch->id);
            free(watch->pattern);
            *watch = client->watches[--client->watch_count];
        }
    }
}

/* Matches an LSP glob. Tries each alternative of a {a,b} group in turn, and
 * lets a [range] match any one character, which can only report too much.
 * Budget limits the alternatives that nested groups can produce. */
static bool watch_glob_match(const char *pattern, const char *path, int *budget)
{
    char expanded[1024];
    size_t length = strlen(pattern);
    if (length >= sizeof(expanded) || --*budget < 0) return false;
    const char *open = strchr(pattern, '{');
    const char *close = NULL;
    int depth = 0;
    for (const char *p = open; p && *p && !close; p++) {
        if (*p == '{') depth++;
        else if (*p == '}' && --depth == 0) close = p;
    }
    if (close) {
        size_t head = (size_t)(open - pattern);
        for (const char *start = open + 1, *p = start; p <= close; p++) {
            if (*p == '{') depth++;
            else if (*p == '}' && p < close) depth--;
            if (p < close && (depth || *p != ',')) continue;
            size_t body = (size_t)(p - start);
            memcpy(expanded, pattern, head);
            memcpy(expanded + head, start, body);
            strcpy(expanded + head + body, close + 1);
            if (watch_glob_match(expanded, path, budget)) return true;
            start = p + 1;
        }
        return false;
    }
    size_t n = 0u;
    for (const char *p = pattern; *p; p++) {
        const char *end = *p == '[' && p[1] ? strchr(p + 2, ']') : NULL;
        expanded[n++] = end ? '?' : *p;
        if (end) p = end;
    }
    expanded[n] = '\0';
    return wsap_ide_gitignore_glob(expanded, path);
}

static bool watches_file(const wsap_lsp_client *client, const wsap_lsp_file_event *event)
{
    if (!event->path || event->change < WSAP_LSP_FILE_CREATED ||
        event->change > WSAP_LSP_FILE_DELETED) return false;
    /* Git rewrites its own files on almost every command. */
    const char *git = strstr(event->path, "/.git");
    if (git && (git[5] == '/' || !git[5])) return false;
    const char *relative = NULL;
    size_t root = client->root_path ? strlen(client->root_path) : 0u;
    if (root && !strncmp(event->path, client->root_path, root)) {
        if (event->path[root] == '/') relative = event->path + root + 1;
        else if (!event->path[root]) relative = "";
    }
    for (size_t i = 0u; i < client->watch_count; i++) {
        const file_watch *watch = &client->watches[i];
        if (!(watch->kinds & 1u << (event->change - 1))) continue;
        int budget = 256;
        if (relative && watch_glob_match(watch->pattern, relative, &budget)) return true;
        /* Servers also write patterns for absolute paths, and an import can
         * lead to a project folder outside this server's root. */
        budget = 256;
        if (watch_glob_match(watch->pattern, event->path, &budget)) return true;
    }
    return false;
}

bool wsap_lsp_supports_workspace_diagnostics(const wsap_lsp_client *client)
{
    return client && client->workspace_supported;
}

uint64_t wsap_lsp_diagnostic_batch(const wsap_lsp_client *client)
{
    return client ? client->diagnostic_batch : 0;
}

int64_t wsap_lsp_check_workspace(wsap_lsp_client *client, wsap_lsp_response_cb cb, void *data)
{
    if (!wsap_lsp_supports_workspace_diagnostics(client) || client->workspace_request ||
        !client->callbacks.on_diagnostics) return -1;
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (!doc) return -1;
    yyjson_mut_val *params = yyjson_mut_obj(doc);
    if (client->diagnostic_identifier)
        yyjson_mut_obj_add_str(doc, params, "identifier", client->diagnostic_identifier);
    yyjson_mut_obj_add_arr(doc, params, "previousResultIds");
    yyjson_mut_obj_add_int(doc, params, "partialResultToken", client->next_id);
    int64_t id = send_request(client, "workspace/diagnostic", WSAP_LSP_REQ_WORKSPACE_DIAGNOSTIC,
                              doc, params, cb, data);
    if (id > 0) {
        client->workspace_request = id;
        client->workspace_incomplete = false;
    }
    return id;
}

bool wsap_lsp_cancel_workspace(wsap_lsp_client *client)
{
    int64_t id = client ? client->workspace_request : 0;
    if (!id) return false;
    client->workspace_request = 0;
    for (size_t i = 0; i < client->pending_count; ++i) {
        if (client->pending[i].id != id) continue;
        client->pending[i] = client->pending[--client->pending_count];
        break;
    }
    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    if (doc) {
        yyjson_mut_val *params = yyjson_mut_obj(doc);
        yyjson_mut_obj_add_int(doc, params, "id", id);
        send_notification(client, "$/cancelRequest", doc, params);
    }
    return true;
}

static bool deliver_report(wsap_lsp_client *client, const char *uri, yyjson_val *items, uint64_t batch)
{
    if (!uri || !yyjson_is_arr(items)) return false;
    size_t n = yyjson_arr_size(items);
    /* Borrow strings from the parsed message. Only numeric codes need storage. */
    if (n > SIZE_MAX / (sizeof(wsap_lsp_diagnostic) + 24u)) return false;
    wsap_lsp_diagnostic *diags = n ? malloc(n * (sizeof(*diags) + 24u)) : NULL;
    if (n && !diags) return false;
    char *codes = n ? (char *)(diags + n) : NULL;
    size_t i, max, count = 0;
    yyjson_val *dv;
    yyjson_arr_foreach(items, i, max, dv) {
        if (!yyjson_is_obj(dv)) continue;
        yyjson_val *sev = yyjson_obj_get(dv, "severity");
        yyjson_val *code = yyjson_obj_get(dv, "code");
        const char *rule = yyjson_get_str(code);
        if (yyjson_is_uint(code)) {
            snprintf(codes, 24, "%llu", (unsigned long long)yyjson_get_uint(code));
            rule = codes;
            codes += 24;
        } else if (yyjson_is_sint(code)) {
            snprintf(codes, 24, "%lld", (long long)yyjson_get_sint(code));
            rule = codes;
            codes += 24;
        }
        diags[count++] = (wsap_lsp_diagnostic){
            .range = parse_range(yyjson_obj_get(dv, "range")),
            .severity = yyjson_is_int(sev) ? (int)yyjson_get_int(sev) : 1,
            .code = rule,
            .code_url = yyjson_get_str(yyjson_obj_get(yyjson_obj_get(dv, "codeDescription"), "href")),
            .source = yyjson_get_str(yyjson_obj_get(dv, "source")),
            .message = yyjson_get_str(yyjson_obj_get(dv, "message")),
        };
    }
    client->diagnostic_batch = batch;
    client->callbacks.on_diagnostics(uri, diags, count, client->callbacks.user_data);
    client->diagnostic_batch = 0;
    free(diags);
    return true;
}

static void workspace_reports(wsap_lsp_client *client, yyjson_val *result)
{
    int64_t id = client->workspace_request;
    yyjson_val *items = yyjson_obj_get(result, "items");
    if (!yyjson_is_arr(items)) {
        client->workspace_incomplete = true;
        return;
    }
    size_t i, max;
    yyjson_val *file;
    yyjson_arr_foreach(items, i, max, file) {
        if (client->destroy_pending || client->workspace_request != id) return;
        const char *uri = yyjson_get_str(yyjson_obj_get(file, "uri"));
        const char *kind = yyjson_get_str(yyjson_obj_get(file, "kind"));
        if (!uri || !kind || strcmp(kind, "full")) {
            /* Without previousResultIds the server must return complete reports. */
            client->workspace_incomplete = true;
            continue;
        }
        yyjson_val *version = yyjson_obj_get(file, "version");
        const open_doc *tracked = doc_find(client, uri);
        if (tracked) {
            /* A direct publication wins over a workspace response for the same
             * revision. Its private fields can be required by code actions. */
            if (tracked->diagnostics || !yyjson_is_int(version) ||
                yyjson_get_sint(version) != tracked->version) continue;
        } else if (yyjson_is_int(version)) {
            continue;
        }
        if (!deliver_report(client, uri, yyjson_obj_get(file, "items"), (uint64_t)id))
            client->workspace_incomplete = true;
    }
}

static void dispatch_message(wsap_lsp_client *client, const char *json, size_t len)
{
    yyjson_doc *doc = yyjson_read(json, len, 0);
    if (!doc)
        return;
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (!yyjson_is_obj(root)) {
        yyjson_doc_free(doc);
        return;
    }

    yyjson_val *method_val = yyjson_obj_get(root, "method");
    yyjson_val *id_val = yyjson_obj_get(root, "id");

    /* Respond to server-initiated requests so servers do not stall. */
    if (yyjson_is_str(method_val) && id_val && !yyjson_is_null(id_val)) {
        const char *method = yyjson_get_str(method_val);
        yyjson_mut_doc *reply = yyjson_mut_doc_new(NULL);
        if (reply) {
            yyjson_mut_val *rr = yyjson_mut_obj(reply);
            yyjson_mut_doc_set_root(reply, rr);
            yyjson_mut_obj_add_str(reply, rr, "jsonrpc", "2.0");
            if (yyjson_is_int(id_val))
                yyjson_mut_obj_add_int(reply, rr, "id", yyjson_get_sint(id_val));
            else if (yyjson_is_str(id_val))
                yyjson_mut_obj_add_strcpy(reply, rr, "id", yyjson_get_str(id_val));
            else
                yyjson_mut_obj_add_null(reply, rr, "id");
            if (strcmp(method, "workspace/configuration") == 0) {
                /* LSP requires an array matching params.items length; bare null
                 * breaks deserialization in servers such as ty. */
                yyjson_mut_val *arr = yyjson_mut_arr(reply);
                yyjson_val *params = yyjson_obj_get(root, "params");
                yyjson_val *items = yyjson_is_obj(params)
                    ? yyjson_obj_get(params, "items") : NULL;
                size_t n = yyjson_is_arr(items) ? yyjson_arr_size(items) : 0u;
                for (size_t i = 0u; i < n; i++) {
                    yyjson_val *item = yyjson_arr_get(items, i);
                    const char *section = yyjson_get_str(yyjson_obj_get(item, "section"));
                    /* ty waits for a workspace pull only in workspace mode. Leave
                     * document diagnostics on the publication channel. */
                    if (client->callbacks.on_workspace_refresh && client->workspace_supported &&
                        section && !strcmp(section, "ty")) {
                        yyjson_mut_val *config = yyjson_mut_obj(reply);
                        yyjson_mut_obj_add_str(reply, config, "diagnosticMode", "workspace");
                        yyjson_mut_arr_add_val(arr, config);
                    } else {
                        yyjson_mut_arr_add_null(reply, arr);
                    }
                }
                yyjson_mut_obj_add_val(reply, rr, "result", arr);
            } else {
                yyjson_val *params = yyjson_obj_get(root, "params");
                if (!strcmp(method, "client/registerCapability"))
                    register_file_watches(client, params);
                else if (!strcmp(method, "client/unregisterCapability"))
                    unregister_file_watches(client, params);
                yyjson_mut_obj_add_null(reply, rr, "result");
            }
            (void)send_json_doc(client, reply);
            yyjson_mut_doc_free(reply);
        }
        if (!strcmp(method, "workspace/diagnostic/refresh") && client->callbacks.on_workspace_refresh)
            client->callbacks.on_workspace_refresh(client->callbacks.user_data);
        yyjson_doc_free(doc);
        return;
    }

    /* Server notification. */
    if (yyjson_is_str(method_val)) {
        const char *method = yyjson_get_str(method_val);
        yyjson_val *params = yyjson_obj_get(root, "params");
        if (strcmp(method, "textDocument/publishDiagnostics") == 0 &&
            client->callbacks.on_diagnostics && yyjson_is_obj(params)) {
            const char *uri = yyjson_get_str(yyjson_obj_get(params, "uri"));
            yyjson_val *version = yyjson_obj_get(params, "version");
            if (uri && yyjson_is_int(version)) {
                const open_doc *tracked = doc_find(client, uri);
                if (tracked && yyjson_get_sint(version) < tracked->version) {
                    yyjson_doc_free(doc);
                    return;
                }
            }
            if (!deliver_report(client, uri, yyjson_obj_get(params, "diagnostics"), 0)) {
                yyjson_doc_free(doc);
                return;
            }
            /* The callback can open or close documents, so look up the document now. */
            open_doc *published = uri ? doc_find(client, uri) : NULL;
            if (published) {
                yyjson_doc_free(published->diagnostics);
                published->diagnostics = doc;
                return;
            }
        } else if (!strcmp(method, "$/progress") && client->workspace_request) {
            yyjson_val *token = yyjson_obj_get(params, "token");
            if (yyjson_is_int(token) && yyjson_get_sint(token) == client->workspace_request)
                workspace_reports(client, yyjson_obj_get(params, "value"));
        } else if ((strcmp(method, "window/logMessage") == 0 ||
                    strcmp(method, "window/showMessage") == 0) &&
                   client->callbacks.on_message && yyjson_is_obj(params)) {
            yyjson_val *tv = yyjson_obj_get(params, "type");
            const char *msg = yyjson_get_str(yyjson_obj_get(params, "message"));
            int msg_type = 3;
            (void)json_int_in_range(tv, INT_MIN, INT_MAX, &msg_type);
            if (msg)
                client->callbacks.on_message(msg_type, msg, client->callbacks.user_data);
        }
        yyjson_doc_free(doc);
        return;
    }

    /* Correlated response. */
    if (yyjson_is_int(id_val)) {
        int64_t id = yyjson_get_sint(id_val);
        pending_req req = { 0 };
        bool found = false;
        for (size_t i = 0; i < client->pending_count; i++) {
            if (client->pending[i].id == id) {
                req = client->pending[i];
                client->pending[i] = client->pending[--client->pending_count];
                found = true;
                break;
            }
        }
        if (found) {
            wsap_lsp_response resp = {
                .session_id = client->session_id, .id = id, .kind = req.kind,
            };
            yyjson_val *err = yyjson_obj_get(root, "error");
            if (yyjson_is_obj(err)) {
                resp.has_error = true;
                yyjson_val *code = yyjson_obj_get(err, "code");
                (void)json_int_in_range(code, INT_MIN, INT_MAX, &resp.error_code);
                resp.error_message = dup_json_str(yyjson_obj_get(err, "message"));
            } else {
                yyjson_val *res = yyjson_obj_get(root, "result");
                if (req.kind == WSAP_LSP_REQ_INITIALIZE)
                    parse_initialize_capabilities(client, res);
                if (req.kind == WSAP_LSP_REQ_WORKSPACE_DIAGNOSTIC) {
                    workspace_reports(client, res);
                    if (client->workspace_incomplete) {
                        resp.has_error = true;
                        resp.error_message = dup_str("Incomplete workspace diagnostics");
                    }
                } else if (req.kind == WSAP_LSP_REQ_COMPLETION) {
                    resp.completions = completion_list(doc, res, &resp.completion_count);
                    if (resp.completions) doc = NULL;
                } else {
                    populate_response(client, &resp, res);
                }
            }
            if (req.kind == WSAP_LSP_REQ_WORKSPACE_DIAGNOSTIC) {
                if (client->workspace_request != id || client->destroy_pending) {
                    free_response(&resp);
                    yyjson_doc_free(doc);
                    return;
                }
                client->workspace_request = 0;
            }
            if (req.cb)
                req.cb(&resp, req.user_data);
            else if (client->callbacks.on_response)
                client->callbacks.on_response(&resp, client->callbacks.user_data);
            free_response(&resp);
        }
    }

    yyjson_doc_free(doc);
}

/* Starts a server in root_path. Each NAME=value entry of env replaces a
 * variable of the editor. */
static bool start_process(const char *command, const char *const *args, size_t arg_count,
                          const char *root_path, const char *const *env, size_t env_count,
                          const wsap_lsp_callbacks *callbacks, wsap_lsp_client **out_client)
{
    if (!command || !command[0] || !out_client || (arg_count && !args))
        return false;
    *out_client = NULL;

    wsap_lsp_client *client = calloc(1, sizeof(*client));
    if (!client) return false;
    struct wsap_spawn spec = {.cwd = root_path, .env = env, .env_count = env_count,
                              .input = true, .output = true, .errors = WSAP_CAPTURE};
#ifdef _WIN32
    char **env_array = NULL;
    char *resolved = NULL;
    bool shell = false;
    bool builtin = false;
    bool started = false;
    bool env_ok = true;
    if (env_count) {
        env_ok = env_count <= SIZE_MAX / sizeof(*env_array) - 1u;
        if (env_ok) env_array = calloc(env_count + 1u, sizeof(*env_array));
        if (env_ok && env_array)
            for (size_t i = 0; i < env_count; ++i) env_array[i] = (char *)env[i];
        env_ok = env_ok && env_array != NULL;
    }
    if (env_ok &&
        wsap_task_resolve_program(command, root_path, env_array, &resolved, &shell, &builtin) &&
        !builtin) {
        if (!shell) {
            started = wsap_start_tool(&client->child, spec, resolved, args, arg_count);
        } else {
            wsap_task task = {.args = (char **)(void *)args, .arg_count = arg_count};
            char *cmdline = wsap_task_win_build_cmd_line(resolved, false, &task,
                                                         wsap_task_win_cmd_max_units());
            if (cmdline) started = wsap_win_start_cmd(&client->child, &spec, cmdline);
            free(cmdline);
        }
    }
    free(resolved);
    free(env_array);
#else
    bool started = wsap_start_tool(&client->child, spec, command, args, arg_count);
#endif
    if (!started) {
        free(client);
        return false;
    }
    client->session_id = atomic_fetch_add_explicit(&g_client_session_counter, 1u,
                                                   memory_order_relaxed) + 1u;
    client->alive = true;
    client->text_sync_kind = 1;
    client->next_id = 1;
    if (root_path && root_path[0]) {
        client->root_path = dup_str(root_path);
        client->root_uri = wsap_lsp_path_to_uri(root_path);
    }
    if (callbacks)
        client->callbacks = *callbacks;
    *out_client = client;
    return true;
}

bool wsap_lsp_start(const char *command, const char *const *args,
                    size_t arg_count, const char *root_path,
                    const wsap_lsp_callbacks *callbacks,
                    wsap_lsp_client **out_client)
{
    return start_process(command, args, arg_count, root_path, NULL, 0, callbacks, out_client);
}

static bool sets_variable(const struct wsap_lsp_config *config, const char *entry)
{
    size_t length = strcspn(entry, "=") + 1;
    for (size_t i = 0; config && i < config->env_count; ++i)
        if (!strncmp(config->env[i], entry, length)) return true;
    return false;
}

bool wsap_lsp_start_server(const wsap_lsp_server_spec *spec, const struct wsap_lsp_config *config,
                           const char *root_dir, const char *python_venv,
                           const wsap_lsp_callbacks *cbs, wsap_lsp_client **out_client)
{
    if (out_client) *out_client = NULL;
    if (!spec || !spec->language) return false;
    size_t set = config ? config->env_count : 0, count = 0;
    if (set > SIZE_MAX / sizeof(char *) - 2u) return false;
    char *command = wsap_lsp_program(spec, config);
    const char **env = calloc(set + 2u, sizeof(*env));
    char *python[3] = {0};
    const char *venv = !strcasecmp(spec->language, "python") ? python_venv : NULL;
    bool ok = wsap_python_environment(venv, python) && command && env;
    if (ok) {
        for (size_t i = 0; python[i]; ++i)
            if (!sets_variable(config, python[i])) env[count++] = python[i];
        for (size_t i = 0; i < set; ++i) env[count++] = config->env[i];
        bool own_args = config && config->has_args;
        ok = start_process(command, own_args ? (const char *const *)config->args : spec->args,
                           own_args ? config->arg_count : spec->arg_count, root_dir, env, count,
                           cbs, out_client);
    }
    free(python[0]);
    free(python[1]);
    free(env);
    free(command);
    return ok;
}

/* Keeps the end of the error output, which says why a server stopped. */
static void read_errors(wsap_lsp_client *client, bool bounded)
{
    char bytes[2048];
    for (unsigned step = 0; client->child.err != WSAP_NO_PIPE && (!bounded || step < 16u); ++step) {
        ssize_t got = wsap_pipe_read(client->child.err, bytes, sizeof(bytes));
        if (got > 0) {
            size_t length = (size_t)got, room = sizeof(client->errors) - length;
            if (client->error_length > room) {
                memmove(client->errors, client->errors + client->error_length - room, room);
                client->error_length = room;
            }
            memcpy(client->errors + client->error_length, bytes, length);
            client->error_length += length;
        } else if (got < 0 && errno == EINTR) {
            continue;
        } else if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            return;
        } else {
            wsap_pipe_close(&client->child.err);
        }
    }
}

/* Copies one line without its color codes and control characters. */
static size_t copy_plain(const char *line, size_t length, char *out, size_t size)
{
    size_t used = 0;
    for (size_t i = 0; i < length && used + 1 < size; ++i) {
        if (line[i] == '\x1b' && i + 1 < length && line[i + 1] == '[') {
            i += 2;
            while (i < length && !isalpha((unsigned char)line[i])) i++;
        } else if ((unsigned char)line[i] >= ' ' && (used || line[i] != ' ')) {
            out[used++] = line[i];
        }
    }
    while (used && out[used - 1] == ' ') used--;
    out[used] = '\0';
    return used;
}

void wsap_lsp_describe_exit(wsap_lsp_client *client, char *text, size_t size)
{
    if (!client || !text || !size) return;
    bool ended = wsap_process_wait(&client->child, 100);
    read_errors(client, false);
    if (!ended) snprintf(text, size, "Closed its output");
    else if (client->child.signal_number)
        snprintf(text, size, "Ended by signal %d", client->child.signal_number);
    else snprintf(text, size, "Exited with code %d", client->child.code);

    /* Usage text often follows the line that names the problem. */
    char best[256] = "", line[256];
    bool named = false;
    for (size_t at = 0; at < client->error_length;) {
        const char *start = client->errors + at;
        const char *newline = memchr(start, '\n', client->error_length - at);
        size_t length = newline ? (size_t)(newline - start) : client->error_length - at;
        at += length + 1;
        if (!copy_plain(start, length, line, sizeof(line))) continue;
        bool names = strcasestr(line, "error") || strcasestr(line, "panicked") || strcasestr(line, "could not");
        if (named && !names) continue;
        named = names;
        memcpy(best, line, sizeof(best));
    }
    size_t used = strlen(text);
    if (*best && used < size) snprintf(text + used, size - used, ": %s", best);
}

void wsap_lsp_destroy(wsap_lsp_client *client)
{
    if (!client)
        return;
    if (client->dispatching) {
        client->destroy_pending = true;
        return;
    }
    if (client->alive && client->child.in != WSAP_NO_PIPE) {
        yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
        if (mdoc)
            (void)send_notification(client, "exit", mdoc, NULL);
    }
    wsap_process_stop(&client->child, 500);
    free(client->version);
    free(client->diagnostic_identifier);
    free(client->root_path);
    free(client->root_uri);
    free(client->in_buf.data);
    free(client->out_buf.data);
    free(client->pending);
    for (size_t i = 0; i < client->doc_count; i++) {
        free(client->docs[i].uri);
        free(client->docs[i].text);
        yyjson_doc_free(client->docs[i].diagnostics);
    }
    free(client->docs);
    for (size_t i = 0u; i < client->watch_count; i++) {
        free(client->watches[i].id);
        free(client->watches[i].pattern);
    }
    free(client->watches);
    free(client);
}

int wsap_lsp_poll_fd(const wsap_lsp_client *client)
{
    return (client && client->alive) ? wsap_pipe_fd(client->child.out) : -1;
}

int wsap_lsp_error_fd(const wsap_lsp_client *client)
{
    /* The end of the output also reports a server that closed its input. */
    return client ? wsap_pipe_fd(client->child.err) : -1;
}

const char *wsap_lsp_server_version(const wsap_lsp_client *client)
{
    return client ? client->version : NULL;
}

bool wsap_lsp_has_queued_output(const wsap_lsp_client *client)
{
    return client && client->alive && client->out_pos < client->out_buf.len;
}

bool wsap_lsp_is_alive(const wsap_lsp_client *client)
{
    return client && client->alive;
}

uint64_t wsap_lsp_client_session_id(const wsap_lsp_client *client)
{
    return client ? client->session_id : 0u;
}

static bool parse_content_length(const char *hdr, size_t hdr_len, size_t *out_len)
{
    const char *p = hdr;
    const char *end = hdr + hdr_len;
    while (p < end) {
        const char *eol = memchr(p, '\n', (size_t)(end - p));
        size_t line_len = eol ? (size_t)(eol - p) : (size_t)(end - p);
        if (line_len > 15 && strncasecmp(p, "Content-Length:", 15) == 0) {
            const char *vp = p + 15;
            const char *line_end = p + line_len;
            while (vp < line_end && (*vp == ' ' || *vp == '\t'))
                vp++;
            if (vp < line_end && isdigit((unsigned char)*vp)) {
                size_t val = 0u;
                bool overflow = false;
                while (vp < line_end && isdigit((unsigned char)*vp)) {
                    unsigned digit = (unsigned)(*vp - '0');
                    if (val > (WSAP_LSP_MAX_MSG_BYTES - digit) / 10u) {
                        overflow = true;
                        break;
                    }
                    val = val * 10u + digit;
                    vp++;
                }
                if (!overflow) {
                    while (vp < line_end && (*vp == ' ' || *vp == '\t' || *vp == '\r'))
                        vp++;
                    if (vp == line_end) {
                        *out_len = val;
                        return true;
                    }
                }
            }
        }
        if (!eol)
            break;
        p = eol + 1;
    }
    return false;
}

static const char *find_header_sep(const char *buf, size_t len)
{
    if (len < 4u)
        return NULL;
    for (size_t i = 0u; i + 4u <= len; i++) {
        if (buf[i] == '\r' && buf[i + 1u] == '\n' &&
            buf[i + 2u] == '\r' && buf[i + 3u] == '\n') {
            return buf + i;
        }
    }
    return NULL;
}

int wsap_lsp_poll(wsap_lsp_client *client)
{
    if (!client || !client->alive)
        return -1;
    if (client->dispatching)
        return 0;
    flush_out(client);
    read_errors(client, true);

    char tmp[8192];
    bool hit_eof = false;
    for (;;) {
        if (client->in_buf.len > WSAP_LSP_MAX_MSG_BYTES + 65536u)
            break;
        ssize_t nr = wsap_pipe_read(client->child.out, tmp, sizeof(tmp));
        if (nr > 0) {
            if (!bb_append(&client->in_buf, tmp, (size_t)nr)) {
                client->alive = false;
                return -1;
            }
        } else if (nr == 0) {
            hit_eof = true;
            break;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            break;
        } else if (errno == EINTR) {
            continue;
        } else {
            client->alive = false;
            return -1;
        }
    }

    int dispatched = 0;
    while (client->in_buf.len > 0) {
        const char *sep = find_header_sep(client->in_buf.data, client->in_buf.len);
        if (!sep) {
            if (client->in_buf.len > 65536u) {
                client->alive = false;
                return dispatched > 0 ? dispatched : -1;
            }
            break;
        }
        size_t hdr_len = (size_t)(sep - client->in_buf.data);
        if (hdr_len > 65536u) {
            client->alive = false;
            return dispatched > 0 ? dispatched : -1;
        }
        size_t content_len = 0;
        if (!parse_content_length(client->in_buf.data, hdr_len, &content_len)) {
            bb_consume(&client->in_buf, hdr_len + 4u);
            continue;
        }
        size_t body_avail = client->in_buf.len - (hdr_len + 4u);
        if (body_avail < content_len)
            break;
        /* A callback can stop its own server, including while saving settings. */
        client->dispatching = true;
        dispatch_message(client, client->in_buf.data + hdr_len + 4u, content_len);
        client->dispatching = false;
        dispatched++;
        if (client->destroy_pending) {
            wsap_lsp_destroy(client);
            return dispatched;
        }
        bb_consume(&client->in_buf, hdr_len + 4u + content_len);
    }

    if (hit_eof) {
        client->alive = false;
        return dispatched > 0 ? dispatched : -1;
    }
    return dispatched;
}

static int32_t doc_set_version(wsap_lsp_client *client, const char *uri,
                               int32_t version)
{
    client->valid_rename_from = client->next_id;
    open_doc *existing = doc_find(client, uri);
    if (existing) {
        existing->version = version;
        return version;
    }
    if (client->doc_count == client->doc_cap) {
        size_t ncap = client->doc_cap ? client->doc_cap * 2 : 16;
        open_doc *next = realloc(client->docs, ncap * sizeof(*next));
        if (!next)
            return version;
        client->docs = next;
        client->doc_cap = ncap;
    }
    char *uri_copy = dup_str(uri);
    if (!uri_copy)
        return version;
    client->docs[client->doc_count++] = (open_doc){.uri = uri_copy, .version = version};
    return version;
}

static void doc_set_text(wsap_lsp_client *client, const char *uri, const char *text)
{
    open_doc *d = doc_find(client, uri);
    if (!d)
        return;
    char *copy = text ? dup_str(text) : NULL;
    free(d->text);
    d->text = copy;
    d->text_id = 0;
}

static bool is_utf8_cont_byte(unsigned char c)
{
    return (c & 0xC0u) == 0x80u;
}

static void advance_utf16_pos(const char *s, size_t len,
                              uint32_t *line, uint32_t *col)
{
    size_t i = 0;
    while (i < len) {
        unsigned char c = (unsigned char)s[i];
        if (c == '\r') {
            if (i + 1 < len && s[i + 1] == '\n')
                i += 2;
            else
                i += 1;
            (*line)++;
            *col = 0;
        } else if (c == '\n') {
            i += 1;
            (*line)++;
            *col = 0;
        } else if (c < 0x80u) {
            i += 1;
            (*col)++;
        } else if ((c & 0xE0u) == 0xC0u) {
            i += (i + 2 <= len) ? 2 : (len - i);
            (*col)++;
        } else if ((c & 0xF0u) == 0xE0u) {
            i += (i + 3 <= len) ? 3 : (len - i);
            (*col)++;
        } else if ((c & 0xF8u) == 0xF0u) {
            i += (i + 4 <= len) ? 4 : (len - i);
            (*col) += 2;
        } else {
            i += 1;
            (*col)++;
        }
    }
}

static int32_t doc_bump_version(wsap_lsp_client *client, const char *uri)
{
    client->valid_rename_from = client->next_id;
    open_doc *d = doc_find(client, uri);
    if (d) {
        yyjson_doc_free(d->diagnostics);
        d->diagnostics = NULL;
        if (d->version < INT32_MAX)
            d->version++;
        return d->version;
    }
    return doc_set_version(client, uri, 2);
}

static void doc_remove(wsap_lsp_client *client, const char *uri)
{
    for (size_t i = 0; i < client->doc_count; i++) {
        if (strcmp(client->docs[i].uri, uri) == 0) {
            client->valid_rename_from = client->next_id;
            free(client->docs[i].uri);
            free(client->docs[i].text);
            yyjson_doc_free(client->docs[i].diagnostics);
            client->docs[i] = client->docs[--client->doc_count];
            return;
        }
    }
}

/* Without the kinds after Array, clangd reports a struct as a class and an enum
 * member as an enum. */
static void add_symbol_kinds(yyjson_mut_doc *mdoc, yyjson_mut_val *capability)
{
    enum { TYPE_PARAMETER = 26 };
    yyjson_mut_val *kinds = yyjson_mut_arr(mdoc);
    for (int kind = 1; kind <= TYPE_PARAMETER; ++kind) yyjson_mut_arr_add_int(mdoc, kinds, kind);
    yyjson_mut_val *symbol_kind = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_val(mdoc, symbol_kind, "valueSet", kinds);
    yyjson_mut_obj_add_val(mdoc, capability, "symbolKind", symbol_kind);
}

int64_t wsap_lsp_initialize(wsap_lsp_client *client, wsap_lsp_response_cb cb,
                            void *user_data)
{
    if (!client)
        return -1;
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc)
        return -1;
    yyjson_mut_val *params = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_int(mdoc, params, "processId", (int64_t)getpid());
    if (client->root_uri)
        yyjson_mut_obj_add_strcpy(mdoc, params, "rootUri", client->root_uri);
    else
        yyjson_mut_obj_add_null(mdoc, params, "rootUri");
    if (client->root_path)
        yyjson_mut_obj_add_strcpy(mdoc, params, "rootPath", client->root_path);
    if (client->root_uri) {
        const char *name = "workspace";
        if (client->root_path && client->root_path[0]) {
            const char *slash = strrchr(client->root_path, '/');
            name = (slash && slash[1]) ? slash + 1 : client->root_path;
        }
        yyjson_mut_val *wfs = yyjson_mut_arr(mdoc);
        yyjson_mut_val *wf = yyjson_mut_obj(mdoc);
        yyjson_mut_obj_add_strcpy(mdoc, wf, "uri", client->root_uri);
        yyjson_mut_obj_add_strcpy(mdoc, wf, "name", name);
        yyjson_mut_arr_add_val(wfs, wf);
        yyjson_mut_obj_add_val(mdoc, params, "workspaceFolders", wfs);
    }

    yyjson_mut_val *caps = yyjson_mut_obj(mdoc);
    yyjson_mut_val *td = yyjson_mut_obj(mdoc);
    yyjson_mut_val *sync = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_bool(mdoc, sync, "didSave", true);
    yyjson_mut_obj_add_val(mdoc, td, "synchronization", sync);
    yyjson_mut_val *completion = yyjson_mut_obj(mdoc);
    yyjson_mut_val *item = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_bool(mdoc, item, "labelDetailsSupport", true);
    yyjson_mut_obj_add_bool(mdoc, item, "insertReplaceSupport", true);
    yyjson_mut_obj_add_val(mdoc, completion, "completionItem", item);
    yyjson_mut_obj_add_val(mdoc, td, "completion", completion);
    yyjson_mut_val *ds = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_bool(mdoc, ds, "hierarchicalDocumentSymbolSupport", true);
    add_symbol_kinds(mdoc, ds);
    yyjson_mut_obj_add_val(mdoc, td, "documentSymbol", ds);
    yyjson_mut_val *hv = yyjson_mut_obj(mdoc);
    yyjson_mut_val *cf = yyjson_mut_arr(mdoc);
    yyjson_mut_arr_add_str(mdoc, cf, "markdown");
    yyjson_mut_arr_add_str(mdoc, cf, "plaintext");
    yyjson_mut_obj_add_val(mdoc, hv, "contentFormat", cf);
    yyjson_mut_obj_add_val(mdoc, td, "hover", hv);
    yyjson_mut_val *pd = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_bool(mdoc, pd, "codeDescriptionSupport", true);
    yyjson_mut_obj_add_bool(mdoc, pd, "dataSupport", true);
    yyjson_mut_obj_add_val(mdoc, td, "publishDiagnostics", pd);
    /* Without literal support, servers answer with commands that carry no edit. */
    yyjson_mut_val *kinds = yyjson_mut_arr(mdoc);
    yyjson_mut_arr_add_str(mdoc, kinds, "quickfix");
    yyjson_mut_arr_add_str(mdoc, kinds, "refactor");
    yyjson_mut_arr_add_str(mdoc, kinds, "refactor.extract");
    yyjson_mut_arr_add_str(mdoc, kinds, "source");
    yyjson_mut_val *ck = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_val(mdoc, ck, "valueSet", kinds);
    yyjson_mut_val *cl = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_val(mdoc, cl, "codeActionKind", ck);
    yyjson_mut_val *ca = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_val(mdoc, ca, "codeActionLiteralSupport", cl);
    yyjson_mut_obj_add_val(mdoc, td, "codeAction", ca);
    yyjson_mut_obj_add_val(mdoc, caps, "textDocument", td);
    /* Relative patterns are not declared. Servers use them to ask for folders
     * outside the project, which the editor does not watch. */
    yyjson_mut_val *files = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_bool(mdoc, files, "dynamicRegistration", true);
    yyjson_mut_val *workspace = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_val(mdoc, workspace, "didChangeWatchedFiles", files);
    yyjson_mut_val *workspace_edit = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_bool(mdoc, workspace_edit, "documentChanges", true);
    yyjson_mut_obj_add_val(mdoc, workspace, "workspaceEdit", workspace_edit);
    /* clangd reads the kinds for both requests from here. */
    yyjson_mut_val *symbol = yyjson_mut_obj(mdoc);
    add_symbol_kinds(mdoc, symbol);
    yyjson_mut_obj_add_val(mdoc, workspace, "symbol", symbol);
    /* Advertising diagnostics.refreshSupport suppresses ty publications after
     * a dependency changes. Open documents use publications even when the user
     * has disabled project checks. */
    if (client->callbacks.on_workspace_refresh)
        yyjson_mut_obj_add_bool(mdoc, workspace, "configuration", true);
    yyjson_mut_obj_add_val(mdoc, caps, "workspace", workspace);
    yyjson_mut_obj_add_val(mdoc, params, "capabilities", caps);

    return send_request(client, "initialize", WSAP_LSP_REQ_INITIALIZE,
                        mdoc, params, cb, user_data);
}

bool wsap_lsp_initialized(wsap_lsp_client *client)
{
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc)
        return false;
    return send_notification(client, "initialized", mdoc, yyjson_mut_obj(mdoc));
}

static bool send_open(wsap_lsp_client *client, const char *uri, const char *language_id,
                      const char *text, size_t length)
{
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc) return false;
    yyjson_mut_val *params = yyjson_mut_obj(mdoc);
    yyjson_mut_val *td = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_str(mdoc, td, "uri", uri);
    yyjson_mut_obj_add_str(mdoc, td, "languageId", language_id);
    yyjson_mut_obj_add_int(mdoc, td, "version", 1);
    yyjson_mut_obj_add_strn(mdoc, td, "text", text, length);
    yyjson_mut_obj_add_val(mdoc, params, "textDocument", td);
    if (!send_notification(client, "textDocument/didOpen", mdoc, params))
        return false;
    doc_set_version(client, uri, 1);
    return true;
}

bool wsap_lsp_did_open(wsap_lsp_client *client, const char *uri,
                       const char *language_id, const char *text)
{
    if (!client || !uri || !language_id || !text) return false;
    if (doc_find(client, uri)) return true;
    if (!send_open(client, uri, language_id, text, strlen(text))) return false;
    if (client->text_sync_kind == 2)
        doc_set_text(client, uri, text);
    return true;
}

static bool send_change(wsap_lsp_client *client, const char *uri, const char *text,
                        size_t length, const wsap_lsp_range *range)
{
    if (!client->alive) return false;
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc) return false;
    int32_t ver = doc_bump_version(client, uri);
    yyjson_mut_val *params = yyjson_mut_obj(mdoc);
    yyjson_mut_val *td = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_str(mdoc, td, "uri", uri);
    yyjson_mut_obj_add_int(mdoc, td, "version", ver);
    yyjson_mut_obj_add_val(mdoc, params, "textDocument", td);
    yyjson_mut_val *cc = yyjson_mut_arr(mdoc);
    yyjson_mut_val *ev = yyjson_mut_obj(mdoc);
    if (range) {
        yyjson_mut_val *rv = yyjson_mut_obj(mdoc);
        add_pos(mdoc, rv, "start", range->start);
        add_pos(mdoc, rv, "end", range->end);
        yyjson_mut_obj_add_val(mdoc, ev, "range", rv);
    }
    /* send_notification serializes the borrowed bytes before returning. */
    yyjson_mut_obj_add_strn(mdoc, ev, "text", text, length);
    yyjson_mut_arr_add_val(cc, ev);
    yyjson_mut_obj_add_val(mdoc, params, "contentChanges", cc);
    return send_notification(client, "textDocument/didChange", mdoc, params);
}

bool wsap_lsp_did_change(wsap_lsp_client *client, const char *uri,
                         const char *text)
{
    if (!client || !uri || !text)
        return false;
    if (client->text_sync_kind == 0)
        return true;

    open_doc *d = doc_find(client, uri);
    const char *prev = (client->text_sync_kind == 2 && d) ? d->text : NULL;
    size_t nlen = strlen(text);
    bool use_incremental = false;
    size_t pref = 0;
    size_t suff = 0;
    size_t plen = 0;
    wsap_lsp_range range = { 0 };

    if (prev) {
        plen = strlen(prev);
        if (plen == nlen && memcmp(prev, text, nlen) == 0)
            return true;
        while (pref < plen && pref < nlen && prev[pref] == text[pref])
            pref++;
        /* Never split a UTF-8 codepoint or CRLF pair at the edit boundary. */
        while (pref > 0 &&
               ((pref < plen && is_utf8_cont_byte((unsigned char)prev[pref])) ||
                (pref < nlen && is_utf8_cont_byte((unsigned char)text[pref])) ||
                (prev[pref - 1] == '\r' &&
                 ((pref < plen && prev[pref] == '\n') ||
                  (pref < nlen && text[pref] == '\n'))))) {
            pref--;
        }
        size_t max_suff = (plen < nlen ? plen : nlen) - pref;
        while (suff < max_suff && prev[plen - 1 - suff] == text[nlen - 1 - suff])
            suff++;
        while (suff > 0 &&
               (is_utf8_cont_byte((unsigned char)prev[plen - suff]) ||
                is_utf8_cont_byte((unsigned char)text[nlen - suff]) ||
                (plen - suff > 0 && prev[plen - suff] == '\n' &&
                 prev[plen - suff - 1] == '\r') ||
                (nlen - suff > 0 && text[nlen - suff] == '\n' &&
                 text[nlen - suff - 1] == '\r'))) {
            suff--;
        }
        if (pref > 0 || suff > 0) {
            uint32_t sl = 0, sc = 0;
            advance_utf16_pos(prev, pref, &sl, &sc);
            uint32_t el = sl, ec = sc;
            advance_utf16_pos(prev + pref, plen - pref - suff, &el, &ec);
            range.start = (wsap_lsp_position){ sl, sc };
            range.end = (wsap_lsp_position){ el, ec };
            use_incremental = true;
        }
    }

    bool sent = send_change(client, uri, text + pref, nlen - pref - suff,
                            use_incremental ? &range : NULL);
    if (sent && client->text_sync_kind == 2)
        doc_set_text(client, uri, text);
    return sent;
}

/* The text model counts LF, while LSP also treats a lone CR as a newline.
 * A change containing one disables line-based sync until a full update
 * confirms agreement again. */
static bool lsp_line_breaks_match(const char *p, size_t length)
{
    const char *end = p + length;
    while (p < end && (p = memchr(p, '\r', (size_t)(end - p)))) {
        if (++p == end || *p != '\n')
            return false;
        ++p;
    }
    return true;
}

/* Avoid copying a long line for each key. With ASCII on both sides, a
 * single removed byte is one UTF-16 unit unless it belongs to a CRLF.
 * The previous edit end supplies the column for typing and backspace. */
static const char *short_edit(const open_doc *doc, const struct editor_text *text,
                              const struct editor_text_change *edit, uint32_t line,
                              wsap_lsp_range *range)
{
    uint64_t removed = edit->old_end - edit->start;
    uint64_t inserted = edit->new_end - edit->start;
    if (removed > 1 || inserted > 256 || edit->removed_tail != removed) return NULL;
    char c;
    if (edit->start && (!editor_text_copy(text, edit->start - 1, 1, &c) ||
                         (unsigned char)c >= 128 || c == '\r'))
        return NULL;
    if (editor_text_copy(text, edit->new_end, 1, &c) &&
        ((unsigned char)c >= 128 || (removed && c == '\n')))
        return NULL;
    size_t length;
    const char *bytes = inserted ? editor_text_span(text, edit->start, &length) : "";
    if (inserted && length < inserted) return NULL;
    for (size_t i = 0; i < inserted; ++i)
        if ((unsigned char)bytes[i] >= 128 || bytes[i] == '\r' || bytes[i] == '\n') return NULL;

    uint32_t column;
    if (edit->start == doc->edit_offset) {
        column = doc->edit_column;
    } else if (edit->old_end == doc->edit_offset && doc->edit_column >= removed) {
        column = doc->edit_column - (uint32_t)removed;
    } else {
        struct editor_position pos;
        if (!editor_text_position(text, edit->start, EDITOR_COLUMN_UTF16, &pos)) return NULL;
        column = pos.character;
    }
    if (removed > UINT32_MAX - column || inserted > UINT32_MAX - column ||
        (line == doc->eof.line && (doc->eof.character < removed ||
         inserted > UINT32_MAX - (doc->eof.character - removed)))) return NULL;
    range->start = (wsap_lsp_position){line, column};
    range->end = (wsap_lsp_position){line, column + (uint32_t)removed};
    return bytes;
}

/* Use line boundaries so that the previous edit can split a UTF-8 character
 * or a CRLF pair. An unchanged suffix starts at column zero in both texts.
 * Only an edit through the last line needs the old UTF-16 column at EOF. */
static bool sync_text(wsap_lsp_client *client, const char *uri, const char *language_id,
                      const struct editor_text *text)
{
    open_doc *doc = doc_find(client, uri);
    if (language_id && doc) return true;
    if (!language_id && !client->text_sync_kind) return true;

    bool incremental = client->text_sync_kind == 2;
    uint32_t last = editor_text_line_count(text) - 1;
    uint64_t begin = 0, end = editor_text_length(text);
    wsap_lsp_range range;
    struct editor_text_change change;
    bool partial = incremental && doc && doc->text_id == editor_text_id(text) &&
                   editor_text_change_since(text, doc->revision, &change);
    char local[512], *heap;
    bool through_eof = true;
    if (partial) {
        uint32_t first, final;
        uint64_t column;
        editor_text_locate(text, change.start, &first, &column);
        begin = change.start - column;
        editor_text_locate(text, change.new_end, &final, NULL);
        range.start = (wsap_lsp_position){first, 0};
        range.end = doc->eof;
        if (final < last) {
            struct editor_line line;
            editor_text_line(text, final, &line);
            end = line.end;
            through_eof = false;
            range.end = (wsap_lsp_position){doc->eof.line - (last - final) + 1, 0};
        }
        if (end - begin > sizeof(local) && final == first && doc->eof.line == last) {
            const char *part = short_edit(doc, text, &change, first, &range);
            if (part) {
                uint32_t n = (uint32_t)(change.new_end - change.start);
                if (!send_change(client, uri, part, n, &range)) return false;
                doc->edit_offset = change.new_end;
                doc->edit_column = range.start.character + n;
                doc->revision = editor_text_revision(text);
                if (through_eof)
                    doc->eof.character = doc->eof.character - (range.end.character - range.start.character) + n;
                return true;
            }
        }
    }
    if (end - begin > SIZE_MAX) return false;
    size_t length = (size_t)(end - begin);
    const char *bytes = editor_text_read(text, begin, length, local, sizeof(local), &heap);
    if (!bytes) return false;
    bool sent = language_id ? send_open(client, uri, language_id, bytes, length)
                            : send_change(client, uri, bytes, length, partial ? &range : NULL);
    if (sent && incremental && (doc = doc_find(client, uri))) {
        free(doc->text);
        doc->text = NULL;
        doc->text_id = lsp_line_breaks_match(bytes, length) ? editor_text_id(text) : 0;
        doc->revision = editor_text_revision(text);
        doc->edit_offset = UINT64_MAX;
        doc->eof.line = last;
        if (through_eof) {
            struct editor_line line;
            editor_text_line(text, last, &line);
            uint64_t units = editor_column_units(bytes + (line.start - begin), line.length,
                                                 EDITOR_COLUMN_UTF16);
            if (units > UINT32_MAX) doc->text_id = 0;
            doc->eof.character = (uint32_t)units;
        }
    }
    free(heap);
    return sent;
}

bool wsap_lsp_did_open_text(wsap_lsp_client *client, const char *uri,
                            const char *language_id, const struct editor_text *text)
{
    return client && uri && language_id && text && sync_text(client, uri, language_id, text);
}

bool wsap_lsp_did_change_text(wsap_lsp_client *client, const char *uri,
                              const struct editor_text *text)
{
    return client && uri && text && sync_text(client, uri, NULL, text);
}

bool wsap_lsp_did_save(wsap_lsp_client *client, const char *uri,
                       const char *text)
{
    if (!client || !uri)
        return false;
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc)
        return false;
    yyjson_mut_val *params = yyjson_mut_obj(mdoc);
    add_text_doc_id(mdoc, params, uri);
    if (text)
        yyjson_mut_obj_add_strcpy(mdoc, params, "text", text);
    return send_notification(client, "textDocument/didSave", mdoc, params);
}

size_t wsap_lsp_did_change_files(wsap_lsp_client *client, const wsap_lsp_file_event *events,
                                 size_t count)
{
    if (!client || !client->alive || !events || !client->watch_count)
        return 0u;
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc)
        return 0u;
    yyjson_mut_val *params = yyjson_mut_obj(mdoc);
    yyjson_mut_val *changes = yyjson_mut_arr(mdoc);
    yyjson_mut_obj_add_val(mdoc, params, "changes", changes);
    size_t sent = 0u;
    for (size_t i = 0u; i < count; i++) {
        char *uri = watches_file(client, &events[i]) ? wsap_lsp_path_to_uri(events[i].path) : NULL;
        if (!uri) continue;
        yyjson_mut_val *change = yyjson_mut_obj(mdoc);
        yyjson_mut_obj_add_strcpy(mdoc, change, "uri", uri);
        yyjson_mut_obj_add_int(mdoc, change, "type", events[i].change);
        yyjson_mut_arr_add_val(changes, change);
        free(uri);
        sent++;
    }
    if (!sent) {
        yyjson_mut_doc_free(mdoc);
        return 0u;
    }
    return send_notification(client, FILE_WATCH_METHOD, mdoc, params) ? sent : 0u;
}

bool wsap_lsp_did_close(wsap_lsp_client *client, const char *uri)
{
    if (!client || !uri)
        return false;
    doc_remove(client, uri);
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc)
        return false;
    yyjson_mut_val *params = yyjson_mut_obj(mdoc);
    add_text_doc_id(mdoc, params, uri);
    return send_notification(client, "textDocument/didClose", mdoc, params);
}

static int64_t send_doc_pos_req(wsap_lsp_client *client, const char *method,
                                wsap_lsp_request_kind kind, const char *uri,
                                wsap_lsp_position pos, wsap_lsp_response_cb cb,
                                void *user_data)
{
    if (!client || !uri)
        return -1;
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc)
        return -1;
    yyjson_mut_val *params = yyjson_mut_obj(mdoc);
    add_text_doc_id(mdoc, params, uri);
    add_pos(mdoc, params, "position", pos);
    return send_request(client, method, kind, mdoc, params, cb, user_data);
}

int64_t wsap_lsp_completion(wsap_lsp_client *c, const char *u,
                            wsap_lsp_position p, wsap_lsp_response_cb cb, void *ud)
{
    return send_doc_pos_req(c, "textDocument/completion", WSAP_LSP_REQ_COMPLETION, u, p, cb, ud);
}

int64_t wsap_lsp_hover(wsap_lsp_client *c, const char *u,
                       wsap_lsp_position p, wsap_lsp_response_cb cb, void *ud)
{
    return send_doc_pos_req(c, "textDocument/hover", WSAP_LSP_REQ_HOVER, u, p, cb, ud);
}

int64_t wsap_lsp_signature_help(wsap_lsp_client *c, const char *u,
                                wsap_lsp_position p, wsap_lsp_response_cb cb, void *ud)
{
    return send_doc_pos_req(c, "textDocument/signatureHelp", WSAP_LSP_REQ_SIGNATURE_HELP, u, p, cb, ud);
}

int64_t wsap_lsp_definition(wsap_lsp_client *c, const char *u,
                            wsap_lsp_position p, wsap_lsp_response_cb cb, void *ud)
{
    return send_doc_pos_req(c, "textDocument/definition", WSAP_LSP_REQ_DEFINITION, u, p, cb, ud);
}

int64_t wsap_lsp_declaration(wsap_lsp_client *c, const char *u,
                             wsap_lsp_position p, wsap_lsp_response_cb cb, void *ud)
{
    return send_doc_pos_req(c, "textDocument/declaration", WSAP_LSP_REQ_DECLARATION, u, p, cb, ud);
}

int64_t wsap_lsp_type_definition(wsap_lsp_client *c, const char *u,
                                 wsap_lsp_position p, wsap_lsp_response_cb cb, void *ud)
{
    return send_doc_pos_req(c, "textDocument/typeDefinition", WSAP_LSP_REQ_TYPE_DEFINITION, u, p, cb, ud);
}

int64_t wsap_lsp_implementation(wsap_lsp_client *c, const char *u,
                                wsap_lsp_position p, wsap_lsp_response_cb cb, void *ud)
{
    return send_doc_pos_req(c, "textDocument/implementation", WSAP_LSP_REQ_IMPLEMENTATION, u, p, cb, ud);
}

bool wsap_lsp_supports_document_highlight(const wsap_lsp_client *client)
{
    return client && client->document_highlight_supported;
}

int64_t wsap_lsp_document_highlight(wsap_lsp_client *client, const char *uri,
                                    wsap_lsp_position pos,
                                    wsap_lsp_response_cb cb, void *user_data)
{
    return send_doc_pos_req(client, "textDocument/documentHighlight",
                            WSAP_LSP_REQ_DOCUMENT_HIGHLIGHT, uri, pos, cb,
                            user_data);
}

int64_t wsap_lsp_references(wsap_lsp_client *client, const char *uri,
                            wsap_lsp_position pos, bool include_declaration,
                            wsap_lsp_response_cb cb, void *user_data)
{
    if (!client || !uri)
        return -1;
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc)
        return -1;
    yyjson_mut_val *params = yyjson_mut_obj(mdoc);
    add_text_doc_id(mdoc, params, uri);
    add_pos(mdoc, params, "position", pos);
    yyjson_mut_val *ctx = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_bool(mdoc, ctx, "includeDeclaration", include_declaration);
    yyjson_mut_obj_add_val(mdoc, params, "context", ctx);
    return send_request(client, "textDocument/references",
                        WSAP_LSP_REQ_REFERENCES, mdoc, params, cb, user_data);
}

bool wsap_lsp_supports_prepare_rename(const wsap_lsp_client *client)
{
    return client && client->prepare_rename_supported;
}

int64_t wsap_lsp_prepare_rename(wsap_lsp_client *c, const char *u,
                                wsap_lsp_position p, wsap_lsp_response_cb cb, void *ud)
{
    return send_doc_pos_req(c, "textDocument/prepareRename", WSAP_LSP_REQ_PREPARE_RENAME, u, p, cb, ud);
}

int64_t wsap_lsp_rename(wsap_lsp_client *client, const char *uri,
                        wsap_lsp_position pos, const char *new_name,
                        wsap_lsp_response_cb cb, void *user_data)
{
    if (!client || !uri || !new_name)
        return -1;
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc)
        return -1;
    yyjson_mut_val *params = yyjson_mut_obj(mdoc);
    add_text_doc_id(mdoc, params, uri);
    add_pos(mdoc, params, "position", pos);
    yyjson_mut_obj_add_strcpy(mdoc, params, "newName", new_name);
    return send_request(client, "textDocument/rename",
                        WSAP_LSP_REQ_RENAME, mdoc, params, cb, user_data);
}

static int compare_positions(wsap_lsp_position a, wsap_lsp_position b)
{
    if (a.line != b.line)
        return a.line < b.line ? -1 : 1;
    return (a.character > b.character) - (a.character < b.character);
}

/* An empty range overlaps the ranges that it touches. */
static bool ranges_overlap(wsap_lsp_range a, wsap_lsp_range b)
{
    int before = compare_positions(a.start, b.end);
    int after = compare_positions(b.start, a.end);
    bool empty = compare_positions(a.start, a.end) == 0 ||
                 compare_positions(b.start, b.end) == 0;
    return empty ? before <= 0 && after <= 0 : before < 0 && after < 0;
}

static yyjson_mut_val *copy_diagnostics_in(wsap_lsp_client *client, yyjson_mut_doc *mdoc,
                                           const char *uri, wsap_lsp_range range)
{
    yyjson_mut_val *out = yyjson_mut_arr(mdoc);
    const open_doc *d = doc_find(client, uri);
    yyjson_val *params = d && d->diagnostics
        ? yyjson_obj_get(yyjson_doc_get_root(d->diagnostics), "params") : NULL;
    yyjson_val *diags = yyjson_obj_get(params, "diagnostics");
    if (!yyjson_is_arr(diags)) return out;
    size_t i, max;
    yyjson_val *dv;
    yyjson_arr_foreach(diags, i, max, dv) {
        if (yyjson_is_obj(dv) && ranges_overlap(parse_range(yyjson_obj_get(dv, "range")), range))
            yyjson_mut_arr_add_val(out, yyjson_val_mut_copy(mdoc, dv));
    }
    return out;
}

static int64_t send_code_action_req(wsap_lsp_client *client, const char *uri,
                                    wsap_lsp_range range, const char *only_kind,
                                    wsap_lsp_request_kind kind,
                                    wsap_lsp_response_cb cb, void *user_data)
{
    if (!client || !uri)
        return -1;
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc)
        return -1;
    yyjson_mut_val *params = yyjson_mut_obj(mdoc);
    add_text_doc_id(mdoc, params, uri);
    add_range(mdoc, params, "range", range);
    yyjson_mut_val *ctx = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_val(mdoc, ctx, "diagnostics",
                           copy_diagnostics_in(client, mdoc, uri, range));
    if (only_kind) {
        yyjson_mut_val *only = yyjson_mut_arr(mdoc);
        yyjson_mut_arr_add_strcpy(mdoc, only, only_kind);
        yyjson_mut_obj_add_val(mdoc, ctx, "only", only);
    }
    yyjson_mut_obj_add_val(mdoc, params, "context", ctx);
    return send_request(client, "textDocument/codeAction", kind, mdoc, params, cb, user_data);
}

int64_t wsap_lsp_code_action(wsap_lsp_client *c, const char *u,
                             wsap_lsp_range r, wsap_lsp_response_cb cb, void *ud)
{
    return send_code_action_req(c, u, r, NULL, WSAP_LSP_REQ_CODE_ACTION, cb, ud);
}

int64_t wsap_lsp_organize_imports(wsap_lsp_client *c, const char *u,
                                  wsap_lsp_range r, wsap_lsp_response_cb cb, void *ud)
{
    return send_code_action_req(c, u, r, "source.organizeImports",
                                WSAP_LSP_REQ_ORGANIZE_IMPORTS, cb, ud);
}

int64_t wsap_lsp_formatting(wsap_lsp_client *client, const char *uri,
                            uint32_t tab_size, bool insert_spaces,
                            wsap_lsp_response_cb cb, void *user_data)
{
    if (!client || !uri)
        return -1;
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc)
        return -1;
    yyjson_mut_val *params = yyjson_mut_obj(mdoc);
    add_text_doc_id(mdoc, params, uri);
    yyjson_mut_val *opts = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_uint(mdoc, opts, "tabSize", tab_size ? tab_size : 4);
    yyjson_mut_obj_add_bool(mdoc, opts, "insertSpaces", insert_spaces);
    yyjson_mut_obj_add_val(mdoc, params, "options", opts);
    return send_request(client, "textDocument/formatting",
                        WSAP_LSP_REQ_FORMATTING, mdoc, params, cb, user_data);
}

int64_t wsap_lsp_range_formatting(wsap_lsp_client *client, const char *uri,
                                  wsap_lsp_range range, uint32_t tab_size,
                                  bool insert_spaces, wsap_lsp_response_cb cb,
                                  void *user_data)
{
    if (!client || !uri)
        return -1;
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc)
        return -1;
    yyjson_mut_val *params = yyjson_mut_obj(mdoc);
    add_text_doc_id(mdoc, params, uri);
    add_range(mdoc, params, "range", range);
    yyjson_mut_val *opts = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_uint(mdoc, opts, "tabSize", tab_size ? tab_size : 4);
    yyjson_mut_obj_add_bool(mdoc, opts, "insertSpaces", insert_spaces);
    yyjson_mut_obj_add_val(mdoc, params, "options", opts);
    return send_request(client, "textDocument/rangeFormatting",
                        WSAP_LSP_REQ_RANGE_FORMATTING, mdoc, params, cb, user_data);
}

int64_t wsap_lsp_document_symbol(wsap_lsp_client *client, const char *uri,
                                 wsap_lsp_response_cb cb, void *user_data)
{
    if (!client || !uri)
        return -1;
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc)
        return -1;
    yyjson_mut_val *params = yyjson_mut_obj(mdoc);
    add_text_doc_id(mdoc, params, uri);
    return send_request(client, "textDocument/documentSymbol",
                        WSAP_LSP_REQ_DOCUMENT_SYMBOL, mdoc, params, cb, user_data);
}

int64_t wsap_lsp_workspace_symbol(wsap_lsp_client *client, const char *query,
                                  wsap_lsp_response_cb cb, void *user_data)
{
    if (!client)
        return -1;
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc)
        return -1;
    yyjson_mut_val *params = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_strcpy(mdoc, params, "query", query ? query : "");
    return send_request(client, "workspace/symbol",
                        WSAP_LSP_REQ_WORKSPACE_SYMBOL, mdoc, params, cb, user_data);
}

int64_t wsap_lsp_call_hierarchy_prepare(wsap_lsp_client *c, const char *u,
                                        wsap_lsp_position p,
                                        wsap_lsp_response_cb cb, void *ud)
{
    return send_doc_pos_req(c, "textDocument/prepareCallHierarchy",
                            WSAP_LSP_REQ_CALL_HIERARCHY_PREPARE, u, p, cb, ud);
}

static int64_t send_call_hierarchy_edge(wsap_lsp_client *client,
                                        const char *method,
                                        wsap_lsp_request_kind kind,
                                        const char *item_json,
                                        wsap_lsp_response_cb cb,
                                        void *user_data)
{
    if (!client || !item_json)
        return -1;
    yyjson_doc *idoc = yyjson_read(item_json, strlen(item_json), 0);
    if (!idoc)
        return -1;
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc) {
        yyjson_doc_free(idoc);
        return -1;
    }
    yyjson_mut_val *params = yyjson_mut_obj(mdoc);
    yyjson_mut_val *item_copy = yyjson_val_mut_copy(mdoc, yyjson_doc_get_root(idoc));
    yyjson_doc_free(idoc);
    if (!item_copy) {
        yyjson_mut_doc_free(mdoc);
        return -1;
    }
    yyjson_mut_obj_add_val(mdoc, params, "item", item_copy);
    return send_request(client, method, kind, mdoc, params, cb, user_data);
}

int64_t wsap_lsp_call_hierarchy_incoming(wsap_lsp_client *c, const char *json,
                                         wsap_lsp_response_cb cb, void *ud)
{
    return send_call_hierarchy_edge(c, "callHierarchy/incomingCalls",
                                    WSAP_LSP_REQ_CALL_HIERARCHY_INCOMING,
                                    json, cb, ud);
}

int64_t wsap_lsp_call_hierarchy_outgoing(wsap_lsp_client *c, const char *json,
                                         wsap_lsp_response_cb cb, void *ud)
{
    return send_call_hierarchy_edge(c, "callHierarchy/outgoingCalls",
                                    WSAP_LSP_REQ_CALL_HIERARCHY_OUTGOING,
                                    json, cb, ud);
}

int64_t wsap_lsp_inlay_hint(wsap_lsp_client *client, const char *uri,
                            wsap_lsp_range range, wsap_lsp_response_cb cb,
                            void *user_data)
{
    if (!client || !uri)
        return -1;
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc)
        return -1;
    yyjson_mut_val *params = yyjson_mut_obj(mdoc);
    add_text_doc_id(mdoc, params, uri);
    add_range(mdoc, params, "range", range);
    return send_request(client, "textDocument/inlayHint",
                        WSAP_LSP_REQ_INLAY_HINT, mdoc, params, cb, user_data);
}

int64_t wsap_lsp_folding_range(wsap_lsp_client *client, const char *uri,
                               wsap_lsp_response_cb cb, void *user_data)
{
    if (!client || !uri)
        return -1;
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc)
        return -1;
    yyjson_mut_val *params = yyjson_mut_obj(mdoc);
    add_text_doc_id(mdoc, params, uri);
    return send_request(client, "textDocument/foldingRange",
                        WSAP_LSP_REQ_FOLDING_RANGE, mdoc, params, cb, user_data);
}

int64_t wsap_lsp_shutdown(wsap_lsp_client *client, wsap_lsp_response_cb cb,
                          void *user_data)
{
    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    if (!mdoc)
        return -1;
    return send_request(client, "shutdown", WSAP_LSP_REQ_SHUTDOWN,
                        mdoc, NULL, cb, user_data);
}
