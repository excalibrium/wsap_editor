#define _POSIX_C_SOURCE 200809L

#include "ui/theme/catalog.h"
#include "ide/process/subprocess.h"

#include <ctype.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <yyjson.h>

#define CATALOG_LIMIT (4u * 1024u * 1024u)
#define DOWNLOAD_LIMIT (32u * 1024u * 1024u)

struct wsap_theme_job {
    atomic_uint refs;
    atomic_bool done;
    char query[256];
    wsap_theme_result selection;
    wsap_theme_response response;
};

static char *fetch(const char *url, size_t limit, size_t *len)
{
    char *argv[] = {
        "curl", "-q", "-fgsSL", "--proto", "=https", "--proto-redir", "=https",
        "--max-redirs", "5", "--connect-timeout", "6", "--max-time",
        limit == CATALOG_LIMIT ? "12" : "45", "--", (char *)url, NULL
    };
    char *data = NULL;
    int code = -1;
    if (len) *len = 0u;
    if (!wsap_run_cmd(argv, &data, len, limit, &code) || code != 0 || !*len) {
        free(data);
        return NULL;
    }
    return data;
}

static const char *field(yyjson_val *obj, const char *name)
{
    yyjson_val *v = yyjson_obj_get(obj, name);
    const char *s = yyjson_get_str(v);
    if (!s || !*s || strlen(s) != yyjson_get_len(v)) return NULL;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p < 32 || *p == 127) return NULL;
    }
    return s;
}

static bool valid_id(const char *s)
{
    return s && *s && strlen(s) <= 100 && s[0] != '.' &&
           s[strspn(s, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_.+")] == 0;
}

static bool vsix_url(yyjson_val *files, char *dest, size_t cap)
{
    const char *url = field(files, "download");
    const char prefix[] = "https://open-vsx.org/api/";
    if (!url || strncmp(url, prefix, sizeof(prefix) - 1u) || strlen(url) >= cap) return false;
    snprintf(dest, cap, "%s", url);
    return true;
}

static bool parse_result(yyjson_val *obj, bool zed, wsap_theme_result *result)
{
    const char *name = field(obj, "name");
    const char *label = name;
    if (zed) {
        const char *id = field(obj, "id");
        const char *version = field(obj, "version");
        if (!valid_id(id)) return false;
        snprintf(result->source, sizeof(result->source), "Zed · %s", id);
        if (valid_id(version)) {
            snprintf(result->url, sizeof(result->url),
                     "https://api.zed.dev/extensions/%s/%s/download", id, version);
        } else {
            snprintf(result->url, sizeof(result->url),
                     "https://api.zed.dev/extensions/%s/download?max_schema_version=1", id);
        }
    } else {
        const char *ns = field(obj, "namespace");
        if (!valid_id(ns) || !valid_id(name)) return false;
        yyjson_val *files = yyjson_obj_get(obj, "files");
        result->needs_metadata = !yyjson_obj_get(files, "download");
        if (result->needs_metadata) {
            const char *version = field(obj, "version");
            snprintf(result->url, sizeof(result->url), "https://open-vsx.org/api/%s/%s/%s",
                     ns, name, valid_id(version) ? version : "latest");
        } else if (!vsix_url(files, result->url, sizeof(result->url))) {
            return false;
        }
        label = field(obj, "displayName");
        if (!label) label = name;
        snprintf(result->source, sizeof(result->source), "Open VSX · %s.%s", ns, name);
    }
    if (!label || strlen(label) >= sizeof(result->label)) return false;
    snprintf(result->label, sizeof(result->label), "%s", label);
    result->zed = zed;
    return true;
}

static yyjson_doc *fetch_json(const char *url)
{
    size_t len;
    char *data = fetch(url, CATALOG_LIMIT, &len);
    if (!data) return NULL;
    yyjson_doc *doc = yyjson_read(data, len, 0);
    free(data);
    return doc;
}

static bool is_url_unreserved(unsigned char c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
}

static bool search_catalog(wsap_theme_response *out, bool zed, const char *encoded)
{
    char url[1024];
    int nurl = snprintf(url, sizeof(url), zed
             ? "https://api.zed.dev/extensions?max_schema_version=1&provides=themes&filter=%s"
             : "https://open-vsx.org/api/-/search?category=Themes&size=30&query=%s", encoded);
    if (nurl < 0 || (size_t)nurl >= sizeof(url)) return false;
    yyjson_doc *doc = fetch_json(url);
    yyjson_val *rows = yyjson_obj_get(yyjson_doc_get_root(doc), zed ? "data" : "extensions");
    size_t i, n, start = out->count;
    size_t max_results = sizeof(out->results) / sizeof(out->results[0]);
    yyjson_val *row;
    yyjson_arr_foreach(rows, i, n, row) {
        if (out->count >= max_results || out->count - start >= 30u) break;
        wsap_theme_result *item = &out->results[out->count];
        if (!parse_result(row, zed, item)) continue;
        /* Alternate providers while preserving each catalog's ranking. */
        item->rank = 2 * (int)(out->count - start) + (zed ? 0 : 1);
        out->count++;
    }
    bool ok = yyjson_is_arr(rows) && (!yyjson_arr_size(rows) || out->count > start);
    yyjson_doc_free(doc);
    return ok;
}

static int compare_rank(const void *a, const void *b)
{
    const wsap_theme_result *x = a, *y = b;
    return (x->rank > y->rank) - (x->rank < y->rank);
}

static void search(wsap_theme_job *job)
{
    char encoded[3 * sizeof(job->query)];
    size_t pos = 0;
    for (const unsigned char *p = (const unsigned char *)job->query; *p; p++) {
        if (is_url_unreserved(*p)) encoded[pos++] = (char)*p;
        else pos += (size_t)snprintf(encoded + pos, 4, "%%%02X", *p);
    }
    encoded[pos] = 0;
    wsap_theme_response *out = &job->response;
    bool zed = search_catalog(out, true, encoded);
    if (atomic_load_explicit(&job->refs, memory_order_acquire) == 1u) return;
    bool vsx = search_catalog(out, false, encoded);
    if (out->count > 1u) {
        qsort(out->results, out->count, sizeof(out->results[0]), compare_rank);
    }
    const char *warning = !zed ? " · Zed unavailable" : !vsx ? " · Open VSX unavailable" : "";
    if (!zed && !vsx) {
        snprintf(out->status, sizeof(out->status), "Search failed. Check your connection and curl, then press Enter to retry.");
    } else if (!out->count) {
        snprintf(out->status, sizeof(out->status), "No matching themes%s", warning);
    } else {
        snprintf(out->status, sizeof(out->status), "Select a theme to download%s", warning);
    }
}

static void download(wsap_theme_job *job)
{
    wsap_theme_result *item = &job->selection;
    wsap_theme_response *out = &job->response;
    if (item->needs_metadata) {
        yyjson_doc *doc = fetch_json(item->url);
        yyjson_val *files = yyjson_obj_get(yyjson_doc_get_root(doc), "files");
        bool ok = vsix_url(files, item->url, sizeof(item->url));
        yyjson_doc_free(doc);
        if (!ok) {
            snprintf(out->status, sizeof(out->status), "No VSIX download available on Open VSX");
            return;
        }
    }
    if (atomic_load_explicit(&job->refs, memory_order_acquire) == 1u) return;
    size_t len = 0u;
    char *data = fetch(item->url, DOWNLOAD_LIMIT, &len);
    if (!data) {
        snprintf(out->status, sizeof(out->status), "Download failed. Check your connection or try a smaller package.");
        return;
    }
    if (atomic_load_explicit(&job->refs, memory_order_acquire) == 1u) {
        free(data);
        return;
    }
    out->variants = wsap_theme_import(data, len, item->zed, item->source);
    free(data);
    snprintf(out->status, sizeof(out->status), "%s", out->variants
             ? "Choose a variant to install" : "No supported color themes in this package");
}

void wsap_theme_job_release(wsap_theme_job *job)
{
    if (job && atomic_fetch_sub_explicit(&job->refs, 1u, memory_order_acq_rel) == 1u) {
        wsap_theme_entries_free(job->response.variants);
        free(job);
    }
}

static void *worker(void *arg)
{
    wsap_theme_job *job = arg;
    if (job->query[0]) search(job);
    else download(job);
    atomic_store_explicit(&job->done, true, memory_order_release);
    wsap_theme_job_release(job);
    return NULL;
}

static wsap_theme_job *start(wsap_theme_job *job)
{
    atomic_init(&job->refs, 2u);
    atomic_init(&job->done, false);
    pthread_t thread;
    if (pthread_create(&thread, NULL, worker, job) != 0) {
        free(job);
        return NULL;
    }
    pthread_detach(thread);
    return job;
}

wsap_theme_job *wsap_theme_search_async(const char *query)
{
    if (!query) return NULL;
    while (isspace((unsigned char)*query)) query++;
    size_t len = strlen(query);
    while (len && isspace((unsigned char)query[len - 1])) len--;
    /* Both endpoints already filter by category. A literal suffix can hide
     * packages such as "VSCode Dark Modern" for "VSCode Dark Theme". */
    if (len > 6 && !strncasecmp(query + len - 6, " theme", 6)) {
        len -= 6;
        while (len && isspace((unsigned char)query[len - 1])) len--;
    }
    wsap_theme_job *job;
    if (!len || len >= sizeof(job->query)) return NULL;
    job = calloc(1, sizeof(*job));
    if (!job) return NULL;
    memcpy(job->query, query, len);
    return start(job);
}

wsap_theme_job *wsap_theme_download_async(const wsap_theme_result *selection)
{
    if (!selection || !selection->url[0]) return NULL;
    wsap_theme_job *job = calloc(1, sizeof(*job));
    if (!job) return NULL;
    job->selection = *selection;
    return start(job);
}

const wsap_theme_response *wsap_theme_job_poll(const wsap_theme_job *job)
{
    return job && atomic_load_explicit(&job->done, memory_order_acquire) ? &job->response : NULL;
}
