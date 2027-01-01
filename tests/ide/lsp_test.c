#ifdef __linux__
#define _GNU_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <assert.h>
#include <ctype.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <yyjson.h>

#include "editor/position.h"
#include "ide/python/python.h"
#include "ide/lsp/lsp.h"
#ifdef _WIN32
#include "platform/win32/child.h"
#else
#include "ide/process/internal.h"
#endif
#include "ide/settings.h"
#include "../test_support.h"
#include "../test_frame.h"

static const char *json_method(const char *body)
{
    const char *p = strstr(body, "\"method\":\"");
    if (!p) return NULL;
    return p + 10;
}

static bool json_method_is(const char *body, const char *method)
{
    const char *m = json_method(body);
    if (!m) return false;
    size_t n = strlen(method);
    return strncmp(m, method, n) == 0 && m[n] == '"';
}

static long long json_request_id(const char *body)
{
    const char *p = strstr(body, "\"id\":");
    if (!p) return -1;
    return strtoll(p + 5, NULL, 10);
}

/* Server content and the Markdown that the client must report for it. */
static const struct {
    const char *json;
    const char *hover;
    const char *documentation;
} MARKUP[] = {
    { "{\"kind\":\"markdown\",\"value\":\"a\\\\_b\"}", "a\\_b", "a\\_b" },
    { "{\"kind\":\"plaintext\",\"value\":\"# a_b\"}", "```\n# a_b\n```", "```\n# a_b\n```" },
    { "{\"kind\":\"plaintext\",\"value\":\"x ```` y\"}", "`````\nx ```` y\n`````",
      "`````\nx ```` y\n`````" },
    /* A bare string is Markdown in a hover, but plain text in documentation. */
    { "\"*s*\"", "*s*", "```\n*s*\n```" },
    { "[{\"language\":\"c\",\"value\":\"int x;\"},\"*s*\"]", "```c\nint x;\n```\n\n*s*", NULL },
    { "{\"kind\":\"plaintext\",\"value\":\"\"}", "", "" },
};
#define MARKUP_CASES (sizeof(MARKUP) / sizeof(MARKUP[0]))

static void write_framing_reply(const char *body)
{
    static const char diag[] =
        "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\","
        "\"params\":{\"uri\":\"file:///framing/x.c\",\"diagnostics\":[]}}";
    char header[64];
    int written = snprintf(header, sizeof(header), "Content-Length: %zu\r\n\r\n",
                           strlen(diag));
    assert(written >= 11 && (size_t)written < sizeof(header));
    size_t header_len = (size_t)written;
    if (strstr(body, "burst.c")) {
        enum { BURST = 4000 };
        size_t frame_len = header_len + strlen(diag);
        char *all = malloc(frame_len * BURST);
        assert(all);
        for (int i = 0; i < BURST; i++) {
            memcpy(all + frame_len * (size_t)i, header, header_len);
            memcpy(all + frame_len * (size_t)i + header_len, diag, strlen(diag));
        }
        assert(fwrite(all, 1u, frame_len * BURST, stdout) == frame_len * BURST);
        free(all);
    } else if (strstr(body, "invalid.c")) {
        static const char bad[] = "Content-Length: 5abc\r\n\r\n";
        assert(fwrite(bad, 1u, sizeof(bad) - 1u, stdout) == sizeof(bad) - 1u);
        assert(fwrite(header, 1u, header_len, stdout) == header_len);
        assert(fwrite(diag, 1u, strlen(diag), stdout) == strlen(diag));
    } else if (strstr(body, "fragment")) {
        if (strstr(body, "fragment1.c")) {
            assert(fwrite(header, 1u, 7u, stdout) == 7u);
        } else if (strstr(body, "fragment2.c")) {
            /* Complete a 64 KiB header, then send just three separator bytes. */
            assert(fwrite(header + 7, 1, header_len - 11, stdout) == header_len - 11);
            int padding = 65536 - (written - 4);
            assert(fprintf(stdout, "%*s\r\n\r", padding, "") == padding + 3);
        } else {
            assert(fwrite(header + header_len - 1u, 1u, 1u, stdout) == 1u);
            assert(fwrite(diag, 1u, strlen(diag), stdout) == strlen(diag));
        }
    } else if (strstr(body, "partial")) {
        size_t half = strlen(diag) / 2u;
        if (strstr(body, "partial1.c")) {
            assert(fwrite(header, 1u, header_len, stdout) == header_len);
            assert(fwrite(diag, 1u, half, stdout) == half);
        } else {
            assert(fwrite(diag + half, 1u, strlen(diag) - half, stdout) ==
                   strlen(diag) - half);
        }
    }
    fflush(stdout);
}

static int fake_lsp_server(int argc, char **argv)
{
    const char *log_path = argc > 2 ? argv[2] : NULL;
    bool workspace = argc > 3 && !strcmp(argv[3], "workspace");
    bool no_highlight = argc > 3 && strcmp(argv[3], "no-highlight") == 0;
    bool extra = argc > 3 && strcmp(argv[3], "extra") == 0;
    bool oversize_hdr = argc > 3 && strcmp(argv[3], "oversize-hdr") == 0;
    bool framing = argc > 3 && strcmp(argv[3], "framing") == 0;
    char *body = NULL;
    size_t len = 0u;
    while (read_frame(stdin, &body, &len)) {
        if (json_method_is(body, "initialize")) {
            if (oversize_hdr) {
                char pad[70000];
                memset(pad, 'x', sizeof(pad));
                fputs("X-Pad: ", stdout);
                fwrite(pad, 1u, sizeof(pad), stdout);
                fputs("\r\n\r\n", stdout);
                fflush(stdout);
                free(body);
                body = NULL;
                continue;
            }
            long long id = json_request_id(body);
            char reply[512];
            assert(strstr(body, "\"documentChanges\":true"));
            /* All symbol kinds, for the document and for the workspace. */
            const char *kinds = strstr(body, "\"symbolKind\":{\"valueSet\":[1,2,");
            assert(kinds && strstr(kinds, ",25,26]}"));
            assert(strstr(kinds + 1, "\"symbolKind\":{\"valueSet\":[1,2,"));
            assert(strstr(body, "\"refactor.extract\""));
            if (workspace) {
                assert(strstr(body, "\"configuration\":true"));
                assert(!strstr(body, "\"refreshSupport\":true"));
                snprintf(reply, sizeof(reply),
                         "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"result\":{\"capabilities\":"
                         "{\"diagnosticProvider\":{\"identifier\":\"test\","
                         "\"workspaceDiagnostics\":true}}}}", id);
            } else if (extra) {
                /* 4294967298 == (1<<32)+2 must not truncate to incremental sync (2). */
                snprintf(reply, sizeof(reply),
                         "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"result\":{\"capabilities\":"
                         "{\"textDocumentSync\":4294967298,\"renameProvider\":{\"prepareProvider\":true}}}}", id);
            } else if (no_highlight) {
                snprintf(reply, sizeof(reply),
                         "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"result\":{\"capabilities\":"
                         "{\"textDocumentSync\":{\"change\":2}}}}",
                         id);
            } else {
                snprintf(reply, sizeof(reply),
                         "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"result\":{\"capabilities\":"
                         "{\"textDocumentSync\":{\"change\":2},"
                         "\"documentHighlightProvider\":true}}}",
                         id);
            }
            write_frame(stdout, reply);
        } else if (workspace && json_method_is(body, "initialized")) {
            write_frame(stdout, "{\"jsonrpc\":\"2.0\",\"id\":\"scope\",\"method\":\"workspace/configuration\","
                        "\"params\":{\"items\":[{\"section\":\"ty\"},{\"section\":\"unrelated\"}]}}");
        } else if (workspace && strstr(body, "\"id\":\"scope\"")) {
            assert(strstr(body, "\"result\":[{\"diagnosticMode\":\"workspace\"},null]"));
            write_frame(stdout, "{\"jsonrpc\":\"2.0\",\"id\":\"refresh\","
                        "\"method\":\"workspace/diagnostic/refresh\"}");
        } else if (json_method_is(body, "workspace/diagnostic")) {
            long long id = json_request_id(body);
            char reply[1024];
            assert(strstr(body, "\"identifier\":\"test\""));
            assert(strstr(body, "\"previousResultIds\":[]"));
            snprintf(reply, sizeof(reply), "\"partialResultToken\":%lld", id);
            assert(strstr(body, reply));
            write_frame(stdout, "{\"jsonrpc\":\"2.0\",\"method\":\"$/progress\","
                        "\"params\":{\"token\":\"unknown\",\"value\":{\"items\":[]}}}");
            snprintf(reply, sizeof(reply),
                "{\"jsonrpc\":\"2.0\",\"method\":\"$/progress\",\"params\":{\"token\":%lld,"
                "\"value\":{\"items\":[{\"kind\":\"full\",\"uri\":\"file:///project/first.c\","
                "\"version\":null,\"items\":[{\"message\":\"first\",\"code\":430,"
                "\"range\":{\"start\":{\"character\":4,\"line\":6}}}]}]}}}", id);
            write_frame(stdout, reply);
            snprintf(reply, sizeof(reply),
                "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"result\":{\"items\":["
                "{\"kind\":\"full\",\"uri\":\"file:///project/open.c\",\"version\":0,\"items\":[]},"
                "{\"kind\":\"full\",\"uri\":\"file:///project/second.c\",\"version\":null,\"items\":[]}]}}", id);
            write_frame(stdout, reply);
        } else if (json_method_is(body, "textDocument/didChange")) {
            if (extra) {
                assert(!strstr(body, "\"range\":") && strstr(body, "\"text\":\"abcXef\""));
            } else if (log_path && !strcmp(log_path, "--echo-change")) {
                yyjson_mut_doc *reply = yyjson_mut_doc_new(NULL);
                yyjson_mut_val *root = yyjson_mut_obj(reply);
                yyjson_mut_doc_set_root(reply, root);
                yyjson_mut_obj_add_str(reply, root, "jsonrpc", "2.0");
                yyjson_mut_obj_add_str(reply, root, "method", "window/logMessage");
                yyjson_mut_val *params = yyjson_mut_obj_add_obj(reply, root, "params");
                yyjson_mut_obj_add_int(reply, params, "type", 4);
                yyjson_mut_obj_add_strn(reply, params, "message", body, len);
                char *wire = yyjson_mut_write(reply, 0, NULL);
                assert(wire);
                write_frame(stdout, wire);
                free(wire);
                yyjson_mut_doc_free(reply);
            } else if (log_path) {
                FILE *fp = fopen(log_path, "wb");
                if (fp) {
                    fwrite(body, 1u, len, fp);
                    fclose(fp);
                }
            }
            /* A delayed error from the previous version must not replace the
             * current report. A server can also publish without a version. */
            write_frame(stdout, "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\","
                        "\"params\":{\"uri\":\"file:///project/example.c\",\"version\":2,\"diagnostics\":[]}}");
            write_frame(stdout, "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\","
                        "\"params\":{\"uri\":\"file:///project/example.c\",\"version\":1,"
                        "\"diagnostics\":[{\"message\":\"stale\"}]}}");
            write_frame(stdout, "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\","
                        "\"params\":{\"uri\":\"file:///project/example.c\",\"diagnostics\":[]}}");
        } else if (json_method_is(body, "initialized")) {
            if (extra) {
                /* Malformed capability and diagnostic notifications must not trigger UB. */
                write_frame(stdout, "{\"jsonrpc\":\"2.0\",\"id\":\"bad1\",\"method\":\"client/registerCapability\",\"params\":{}}");
                write_frame(stdout, "{\"jsonrpc\":\"2.0\",\"id\":\"bad2\",\"method\":\"client/unregisterCapability\",\"params\":{}}");
                write_frame(stdout, "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\","
                            "\"params\":{\"uri\":\"file:///x.c\",\"diagnostics\":[{\"message\":\"u64\","
                            "\"code\":18446744073709551615}]}}");
            } else {
                write_frame(stdout, "{\"jsonrpc\":\"2.0\",\"id\":\"r1\",\"method\":\"client/registerCapability\","
                            "\"params\":{\"registrations\":[{\"id\":\"src\",\"method\":\"workspace/didChangeWatchedFiles\","
                            "\"registerOptions\":{\"watchers\":[{\"globPattern\":\"**/*.{py,{c,h}pp}\"},"
                            "{\"globPattern\":\"conf/*.toml\",\"kind\":2},{\"globPattern\":\"**/v[0-9].txt\"},"
                            "{\"globPattern\":{\"baseUri\":\"file:///x\",\"pattern\":\"**\"}}]}},"
                            "{\"id\":\"other\",\"method\":\"textDocument/formatting\"}]}}");
            }
        } else if (json_method_is(body, "workspace/didChangeWatchedFiles")) {
            FILE *fp = log_path ? fopen(log_path, "wb") : NULL;
            assert(fp && fwrite(body, 1u, len, fp) == len && !fclose(fp));
            write_frame(stdout, "{\"jsonrpc\":\"2.0\",\"id\":\"r2\",\"method\":\"client/unregisterCapability\","
                        "\"params\":{\"unregisterations\":[{\"id\":\"src\","
                        "\"method\":\"workspace/didChangeWatchedFiles\"}]}}");
        } else if (framing && json_method_is(body, "textDocument/didSave")) {
            write_framing_reply(body);
        } else if (json_method_is(body, "textDocument/didSave")) {
            write_frame(stdout, "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\","
                        "\"params\":{\"uri\":\"file:///project/fix.c\",\"diagnostics\":["
                        "{\"range\":{\"start\":{\"line\":2,\"character\":4},"
                        "\"end\":{\"line\":2,\"character\":8}},\"message\":\"a\",\"code\":\"UP032\","
                        "\"codeDescription\":{\"href\":\"https://x.io/up032\"},\"data\":{\"fix\":7}},"
                        "{\"range\":{\"start\":{\"line\":3,\"character\":0},"
                        "\"end\":{\"line\":3,\"character\":1}},\"message\":\"b\"}]}}");
        } else if (json_method_is(body, "textDocument/codeAction")) {
            /* The title reports which of the published diagnostics came back intact. */
            char reply[256];
            snprintf(reply, sizeof(reply),
                     "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"result\":[{\"title\":\"%s%s\"}]}",
                     json_request_id(body), strstr(body, "\"data\":{\"fix\":7}") ? "a" : "",
                     strstr(body, "\"message\":\"b\"") ? "b" : "");
            write_frame(stdout, reply);
        } else if (json_method_is(body, "textDocument/documentHighlight")) {
            long long id = json_request_id(body);
            char reply[768];
            if (strstr(body, "\"character\":9")) {
                snprintf(reply, sizeof(reply),
                         "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"error\":{\"code\":-32601,"
                         "\"message\":\"Method not found\"}}",
                         id);
            } else {
                snprintf(reply, sizeof(reply),
                         "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"result\":["
                         "{\"range\":{\"start\":{\"line\":0,\"character\":4},"
                         "\"end\":{\"line\":0,\"character\":7}},\"kind\":3},"
                         "{\"range\":{\"start\":{\"line\":1,\"character\":0},"
                         "\"end\":{\"line\":1,\"character\":3}},\"kind\":2}]}",
                         id);
            }
            write_frame(stdout, reply);
        } else if (json_method_is(body, "textDocument/hover") ||
                   json_method_is(body, "textDocument/signatureHelp")) {
            bool hover = json_method_is(body, "textDocument/hover");
            const char *at = strstr(body, "\"character\":");
            size_t index = at ? strtoul(at + 12, NULL, 10) : 0u;
            assert(index < MARKUP_CASES);
            char reply[768];
            snprintf(reply, sizeof(reply),
                     hover ? "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"result\":{\"contents\":%s}}"
                           : "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"result\":{\"signatures\":"
                             "[{\"label\":\"f()\",\"documentation\":%s}]}}",
                     json_request_id(body), MARKUP[index].json);
            write_frame(stdout, reply);
        } else if (json_method_is(body, "textDocument/rename")) {
            static const char change[] = "{\"range\":{\"start\":{\"line\":0,\"character\":0},"
                "\"end\":{\"line\":0,\"character\":1}},\"newText\":\"x\"}";
            char reply[2048];
            const char *version = strstr(body, "\"old\"") ? "0" : "1";
            const char *suffix = strstr(body, "\"delete\"") ?
                ",{\"kind\":\"delete\",\"uri\":\"file:///project/b.c\"}" :
                strstr(body, "\"broken\"") ?
                ",{\"textDocument\":{\"uri\":\"file:///project/b.c\"},\"edits\":[{\"newText\":\"bad\"}]}" :
                strstr(body, "\"binary\"") ?
                ",{\"textDocument\":{\"uri\":\"file:///project/b\\u0000.c\"},\"edits\":[]}" : "";
            int n = snprintf(reply, sizeof(reply),
                "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"result\":{"
                "\"changes\":{\"file:///project/f.c\":[%s]},\"documentChanges\":["
                "{\"textDocument\":{\"uri\":\"file:///project/f.c\",\"version\":%s},"
                "\"edits\":[%s]}%s]}}", json_request_id(body), change, version, change, suffix);
            assert(n > 0 && (size_t)n < sizeof(reply));
            write_frame(stdout, reply);
        } else if (json_method_is(body, "shutdown")) {
            long long id = json_request_id(body);
            char reply[160];
            snprintf(reply, sizeof(reply),
                     "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"result\":null}", id);
            write_frame(stdout, reply);
        } else if (json_method_is(body, "textDocument/completion")) {
            fputs("Content-Length: 5abc\r\n\r\n", stdout);
            char reply[1024];
            snprintf(reply, sizeof(reply),
                     "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"result\":{\"items\":[{\"label\":\"foo\","
                     "\"kind\":3,\"detail\":\"int\",\"labelDetails\":{\"description\":\"desc\"},"
                     "\"textEdit\":{\"newText\":\"foo\",\"insert\":{\"start\":{\"line\":0,\"character\":0},"
                     "\"end\":{\"line\":0,\"character\":1}},\"replace\":{\"start\":{\"line\":0,\"character\":0},"
                     "\"end\":{\"line\":0,\"character\":3}}},\"additionalTextEdits\":["
                     "{\"range\":{\"start\":{\"line\":1,\"character\":0},\"end\":{\"line\":1,\"character\":0}},"
                     "\"newText\":\"# inc\\n\"}]}]}}", json_request_id(body));
            write_frame(stdout, reply);
        } else if (json_method_is(body, "textDocument/prepareRename")) {
            char reply[256];
            snprintf(reply, sizeof(reply),
                     "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"result\":{\"range\":{\"start\":{\"line\":0,\"character\":0},"
                     "\"end\":{\"line\":0,\"character\":3}},\"placeholder\":\"foo\"}}", json_request_id(body));
            write_frame(stdout, reply);
        } else if (json_method_is(body, "textDocument/documentSymbol") ||
                   json_method_is(body, "workspace/symbol")) {
            char reply[512];
            snprintf(reply, sizeof(reply),
                     "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"result\":[{\"name\":\"Outer\",\"kind\":5,"
                     "\"range\":{\"start\":{\"line\":0,\"character\":0},\"end\":{\"line\":5,\"character\":1}},"
                     "\"selectionRange\":{\"start\":{\"line\":0,\"character\":0},\"end\":{\"line\":0,\"character\":5}},"
                     "\"children\":[{\"name\":\"inner\",\"kind\":6,\"range\":{\"start\":{\"line\":1,\"character\":2},"
                     "\"end\":{\"line\":2,\"character\":3}}}]}]}", json_request_id(body));
            write_frame(stdout, reply);
        } else if (json_method_is(body, "textDocument/prepareCallHierarchy")) {
            char reply[512];
            snprintf(reply, sizeof(reply),
                     "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"result\":[{\"name\":\"fn\",\"kind\":12,"
                     "\"uri\":\"file:///x.c\",\"range\":{\"start\":{\"line\":0,\"character\":0},"
                     "\"end\":{\"line\":1,\"character\":0}},\"selectionRange\":{\"start\":{\"line\":0,\"character\":0},"
                     "\"end\":{\"line\":0,\"character\":2}}}]}", json_request_id(body));
            write_frame(stdout, reply);
        } else if (json_method_is(body, "callHierarchy/incomingCalls") ||
                   json_method_is(body, "callHierarchy/outgoingCalls")) {
            const char *key = json_method_is(body, "callHierarchy/incomingCalls") ? "from" : "to";
            char reply[512];
            snprintf(reply, sizeof(reply),
                     "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"result\":[{\"%s\":{\"name\":\"caller\",\"kind\":12,"
                     "\"uri\":\"file:///x.c\"},\"fromRanges\":[{\"start\":{\"line\":2,\"character\":0},"
                     "\"end\":{\"line\":2,\"character\":2}}]}]}", json_request_id(body), key);
            write_frame(stdout, reply);
        } else if (json_method_is(body, "textDocument/inlayHint")) {
            char reply[512];
            snprintf(reply, sizeof(reply),
                     "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"result\":[{\"position\":{\"line\":0,\"character\":2},"
                     "\"label\":[{\"value\":\": \"},{\"value\":\"int\"}],\"kind\":1,\"paddingLeft\":true}]}",
                     json_request_id(body));
            write_frame(stdout, reply);
        } else if (json_method_is(body, "textDocument/foldingRange")) {
            char reply[256];
            snprintf(reply, sizeof(reply),
                     "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"result\":[{\"startLine\":0,\"endLine\":4,\"kind\":\"region\"}]}",
                     json_request_id(body));
            write_frame(stdout, reply);
        } else if (json_method_is(body, "textDocument/formatting") ||
                   json_method_is(body, "textDocument/rangeFormatting")) {
            char reply[256];
            snprintf(reply, sizeof(reply),
                     "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"result\":[{\"range\":{\"start\":{\"line\":0,\"character\":0},"
                     "\"end\":{\"line\":0,\"character\":1}},\"newText\":\"X\"}]}", json_request_id(body));
            write_frame(stdout, reply);
        } else if (json_method_is(body, "textDocument/declaration") ||
                   json_method_is(body, "textDocument/typeDefinition") ||
                   json_method_is(body, "textDocument/implementation") ||
                   json_method_is(body, "textDocument/references")) {
            char reply[256];
            snprintf(reply, sizeof(reply),
                     "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"result\":{\"uri\":\"file:///x.c\",\"range\":"
                     "{\"start\":{\"line\":1,\"character\":0},\"end\":{\"line\":1,\"character\":1}}}}",
                     json_request_id(body));
            write_frame(stdout, reply);
        } else if (json_method_is(body, "exit")) {
            free(body);
            return 0;
        }
        free(body);
        body = NULL;
    }
    return 0;
}

static void pump_count(wsap_lsp_client *client, const int *count, int target)
{
    for (int i = 0; i < 400 && *count < target; ++i) {
        if (wsap_lsp_poll(client) < 0 || *count >= target) break;
        struct pollfd server = { .fd = wsap_lsp_poll_fd(client), .events = POLLIN };
        poll(&server, 1, 5);
    }
    assert(*count >= target);
}

static void pump_until(wsap_lsp_client *client, const int *flag)
{
    pump_count(client, flag, 1);
}

static void on_init(const wsap_lsp_response *resp, void *ud)
{
    int *calls = ud;
    assert(resp && !resp->has_error);
    assert(resp->kind == WSAP_LSP_REQ_INITIALIZE);
    (*calls)++;
}

struct workspace_fixture {
    wsap_lsp_client *client;
    int refreshes, reports, done;
    int64_t id;
};

static void on_workspace_report(const char *uri, const wsap_lsp_diagnostic *items, size_t n, void *data)
{
    struct workspace_fixture *fixture = data;
    assert(wsap_lsp_diagnostic_batch(fixture->client) == (uint64_t)fixture->id);
    if (fixture->reports++ == 0) {
        assert(!strcmp(uri, "file:///project/first.c") && n == 1);
        assert(!strcmp(items[0].message, "first") && !strcmp(items[0].code, "430"));
        assert(items[0].range.start.line == 6 && items[0].range.start.character == 4);
    } else {
        assert(!strcmp(uri, "file:///project/second.c") && !n);
    }
}

static void on_refresh(void *data)
{
    ((struct workspace_fixture *)data)->refreshes++;
}

static void on_workspace_done(const wsap_lsp_response *response, void *data)
{
    struct workspace_fixture *fixture = data;
    assert(response->kind == WSAP_LSP_REQ_WORKSPACE_DIAGNOSTIC);
    assert(response->id == fixture->id && !response->has_error);
    assert(!wsap_lsp_diagnostic_batch(fixture->client));
    fixture->done++;
}

static void test_workspace_diagnostics(const char *self, const char *root)
{
    const char *args[] = {"--fake-lsp", "none", "workspace"};
    struct workspace_fixture f = {0};
    wsap_lsp_callbacks callbacks = {
        .on_diagnostics = on_workspace_report, .on_workspace_refresh = on_refresh, .user_data = &f,
    };
    assert(wsap_lsp_start(self, args, 3, root, &callbacks, &f.client));
    assert(!wsap_lsp_supports_workspace_diagnostics(f.client));
    assert(wsap_lsp_check_workspace(f.client, on_workspace_done, &f) < 0);
    int ready = 0;
    assert(wsap_lsp_initialize(f.client, on_init, &ready) > 0);
    pump_until(f.client, &ready);
    assert(wsap_lsp_supports_workspace_diagnostics(f.client));
    assert(wsap_lsp_initialized(f.client));
    pump_until(f.client, &f.refreshes);
    assert(wsap_lsp_did_open(f.client, "file:///project/open.c", "c", "int x;"));
    int64_t first = wsap_lsp_check_workspace(f.client, on_workspace_done, &f);
    assert(first > 0 && wsap_lsp_check_workspace(f.client, NULL, NULL) < 0);
    assert(wsap_lsp_cancel_workspace(f.client));
    assert(!wsap_lsp_cancel_workspace(f.client));
    f.id = wsap_lsp_check_workspace(f.client, on_workspace_done, &f);
    assert(f.id > first);
    pump_until(f.client, &f.done);
    assert(f.reports == 2 && f.refreshes == 1 && f.done == 1);
    wsap_lsp_destroy(f.client);
}

struct highlight_result {
    uint64_t session_id;
    int calls;
    bool has_error;
    int error_code;
    size_t count;
    int kind[4];
    uint32_t start_line[4];
    uint32_t start_char[4];
    uint32_t end_line[4];
    uint32_t end_char[4];
};

static void on_highlight(const wsap_lsp_response *resp, void *ud)
{
    struct highlight_result *res = ud;
    assert(resp);
    assert(resp->kind == WSAP_LSP_REQ_DOCUMENT_HIGHLIGHT);
    res->session_id = resp->session_id;
    res->has_error = resp->has_error;
    res->error_code = resp->error_code;
    res->count = resp->highlight_count;
    assert(resp->highlight_count <= 4u);
    for (size_t i = 0u; i < resp->highlight_count; i++) {
        res->kind[i] = resp->highlights[i].kind;
        res->start_line[i] = resp->highlights[i].range.start.line;
        res->start_char[i] = resp->highlights[i].range.start.character;
        res->end_line[i] = resp->highlights[i].range.end.line;
        res->end_char[i] = resp->highlights[i].range.end.character;
    }
    res->calls++;
}

static void test_uri_conversion(void)
{
    assert(wsap_lsp_path_to_uri("relative.c") == NULL);
    assert(wsap_lsp_uri_to_path("https://example.com/x.c") == NULL);
    char *uri = wsap_lsp_path_to_uri("/home/user/a b-\xc3\xa9.c");
    assert(uri != NULL);
    assert(strcmp(uri, "file:///home/user/a%20b-%C3%A9.c") == 0);
    char *path = wsap_lsp_uri_to_path(uri);
    assert(path != NULL && strcmp(path, "/home/user/a b-\xc3\xa9.c") == 0);
    free(path);
    free(uri);
    assert(!wsap_lsp_uri_to_path("file:///bad%00file"));
#ifdef _WIN32
    uri = wsap_lsp_path_to_uri("D:\\src\\a #b-\xc3\xa9.c");
    assert(uri && !strcmp(uri, "file:///D:/src/a%20%23b-%C3%A9.c"));
    path = wsap_lsp_uri_to_path(uri);
    assert(path && !strcmp(path, "D:/src/a #b-\xc3\xa9.c"));
    free(path);
    free(uri);
    path = wsap_lsp_uri_to_path("file://localhost/C%3A/project/main.c");
    assert(path && !strcmp(path, "C:/project/main.c"));
    free(path);
#endif
    assert(!wsap_lsp_supports_document_highlight(NULL));
    assert(wsap_lsp_document_highlight(NULL, "file:///x.c",
                                       (wsap_lsp_position){ 0, 0 }, NULL, NULL) < 0);
}

static void on_diagnostics(const char *uri, const wsap_lsp_diagnostic *diags,
                           size_t count, void *ud)
{
    (void)diags;
    assert(strcmp(uri, "file:///project/example.c") == 0);
    assert(count == 0u);
    (*(int *)ud)++;
}

static void test_document_highlight_request(const char *self_exe, const char *root,
                                           const char *change_log, bool supported)
{
    wsap_lsp_client *client = NULL;
    const char *args[3];
    size_t arg_count = 0u;
    args[arg_count++] = "--fake-lsp";
    args[arg_count++] = change_log;
    if (!supported) args[arg_count++] = "no-highlight";
    int reports = 0;
    wsap_lsp_callbacks callbacks = { .on_diagnostics = on_diagnostics, .user_data = &reports };
    assert(wsap_lsp_start(self_exe, args, arg_count, root, &callbacks, &client));
    assert(client != NULL);
    assert(!wsap_lsp_supports_document_highlight(client));

    int init_calls = 0;
    int64_t init_id = wsap_lsp_initialize(client, on_init, &init_calls);
    assert(init_id > 0);
    pump_until(client, &init_calls);
    assert(init_calls == 1);
    assert(wsap_lsp_supports_document_highlight(client) == supported);
    if (!supported) {
        wsap_lsp_destroy(client);
        return;
    }

    const char *uri = "file:///project/example.c";
    const char *before = "a\xf0\x9f\x98\x80" "b\n";
    const char *after = "a\xf0\x9f\x98\x80" "Xb\n";
    assert(wsap_lsp_did_open(client, uri, "c", before));
    assert(wsap_lsp_did_change(client, uri, after));
    /* Refocusing a tab before polling must not roll back the tracked version. */
    assert(wsap_lsp_did_open(client, uri, "c", after));

    struct highlight_result res = { 0 };
    int64_t req_id = wsap_lsp_document_highlight(
        client, uri, (wsap_lsp_position){ 0, 4 }, on_highlight, &res);
    assert(req_id > 0);
    pump_until(client, &res.calls);
    assert(!res.has_error);
    assert(reports == 2);
    assert(res.session_id != 0u && res.session_id == wsap_lsp_client_session_id(client));
    assert(res.count == 2u);
    assert(res.kind[0] == 3 && res.start_line[0] == 0 && res.start_char[0] == 4 &&
           res.end_line[0] == 0 && res.end_char[0] == 7);
    assert(res.kind[1] == 2 && res.start_line[1] == 1 && res.start_char[1] == 0 &&
           res.end_line[1] == 1 && res.end_char[1] == 3);

    /* The fake server processed didChange before the highlight request, so the
     * logged payload must hold the incremental UTF-16 edit after the emoji. */
    FILE *fp = fopen(change_log, "rb");
    assert(fp != NULL);
    char logged[4096];
    size_t got = fread(logged, 1u, sizeof(logged) - 1u, fp);
    fclose(fp);
    logged[got] = '\0';
    assert(strstr(logged, "\"method\":\"textDocument/didChange\"") != NULL);
    assert(strstr(logged, "\"character\":3") != NULL);
    assert(strstr(logged, "\"text\":\"X\"") != NULL);
    assert(strstr(logged, "\"character\":5") == NULL);

    struct highlight_result err = { 0 };
    int64_t err_id = wsap_lsp_document_highlight(
        client, uri, (wsap_lsp_position){ 0, 9 }, on_highlight, &err);
    assert(err_id > 0);
    pump_until(client, &err.calls);
    assert(err.has_error && err.error_code == -32601);
    wsap_lsp_destroy(client);
}

struct markup_result {
    int calls;
    char text[128];
};

static void on_markup(const wsap_lsp_response *resp, void *ud)
{
    struct markup_result *res = ud;
    assert(resp && !resp->has_error);
    const char *text = resp->hover.markdown;
    if (resp->kind == WSAP_LSP_REQ_SIGNATURE_HELP) {
        assert(resp->signature_help.signature_count == 1u);
        text = resp->signature_help.signatures[0].documentation;
    }
    assert(text && strlen(text) < sizeof(res->text));
    strcpy(res->text, text);
    res->calls++;
}

static uint64_t range_offset(const struct editor_text *text, yyjson_val *point)
{
    struct editor_position pos = {
        (uint32_t)yyjson_get_uint(yyjson_obj_get(point, "line")),
        (uint32_t)yyjson_get_uint(yyjson_obj_get(point, "character")),
    };
    uint64_t offset;
    assert(editor_text_offset_at(text, pos, EDITOR_COLUMN_UTF16, &offset));
    return offset;
}

struct change_echo {
    yyjson_doc *doc;
    int received;
};

static void receive_change(int type, const char *message, void *ud)
{
    struct change_echo *echo = ud;
    assert(type == 4 && !echo->received);
    echo->doc = yyjson_read(message, strlen(message), 0);
    echo->received = 1;
}

/* Replay the exact wire notification on the previous server text. The
 * mock echoes the message over the pipe before accepting the next edit. */
static size_t check_sync(wsap_lsp_client *client, struct change_echo *echo, const char *uri,
                         struct editor_text *server, const struct editor_text *current,
                         bool partial)
{
    assert(wsap_lsp_did_change_text(client, uri, current));
    pump_until(client, &echo->received);
    yyjson_doc *doc = echo->doc;
    *echo = (struct change_echo){0};
    assert(doc);
    yyjson_val *params = yyjson_obj_get(yyjson_doc_get_root(doc), "params");
    yyjson_val *edit = yyjson_arr_get_first(yyjson_obj_get(params, "contentChanges"));
    yyjson_val *range = yyjson_obj_get(edit, "range");
    yyjson_val *value = yyjson_obj_get(edit, "text");
    assert(yyjson_is_str(value) && (range != NULL) == partial);
    uint64_t start = 0, end = editor_text_length(server);
    if (range) {
        start = range_offset(server, yyjson_obj_get(range, "start"));
        end = range_offset(server, yyjson_obj_get(range, "end"));
    }
    size_t sent = yyjson_get_len(value);
    assert(editor_text_replace(server, start, end - start, yyjson_get_str(value), sent));
    yyjson_doc_free(doc);
    char *a = editor_text_dup(server, NULL), *b = editor_text_dup(current, NULL);
    assert(a && b && editor_text_length(server) == editor_text_length(current));
    assert(!memcmp(a, b, editor_text_length(current)));
    free(a);
    free(b);
    return sent;
}

static void test_editor_text_sync(const char *self_exe, const char *root)
{
    struct change_echo echo = {0};
    const wsap_lsp_callbacks callbacks = { .on_message = receive_change, .user_data = &echo };
    const char *args[] = {"--fake-lsp", "--echo-change"};
    wsap_lsp_client *client = NULL;
    assert(wsap_lsp_start(self_exe, args, 2, root, &callbacks, &client));
    int initialized = 0;
    assert(wsap_lsp_initialize(client, on_init, &initialized) > 0);
    pump_until(client, &initialized);

    struct editor_text *text = editor_text_create(), *server = editor_text_create();
    const char *uri = "file:///project/example.c";
    const char *seed = "head\r\nword\r\ntail\n\xf0\x9f\x98\x80";
    assert(text && server && editor_text_set(text, seed, strlen(seed)));
    assert(editor_text_set(server, seed, strlen(seed)));
    assert(wsap_lsp_did_open_text(client, uri, "c", text));
    assert(editor_text_insert(text, 8, "a\nb", 3));
    assert(wsap_lsp_did_open_text(client, uri, "c", text));
    check_sync(client, &echo, uri, server, text, true);
    assert(editor_text_delete(text, 3, 10));
    check_sync(client, &echo, uri, server, text, true);
    assert(editor_text_insert(text, editor_text_length(text), "!", 1));
    check_sync(client, &echo, uri, server, text, true);
    assert(editor_text_replace(text, editor_text_length(text) - 5, 5, "last", 4));
    check_sync(client, &echo, uri, server, text, true);

    /* A different buffer can have the same URI and the expected revision. */
    struct editor_text *other = editor_text_create();
    assert(other);
    while (editor_text_revision(other) <= editor_text_revision(text))
        assert(editor_text_insert(other, 0, "x", 1));
    check_sync(client, &echo, uri, server, other, false);
    assert(editor_text_insert(other, 0, "a", 1));
    assert(editor_text_insert(other, 0, "b", 1));
    check_sync(client, &echo, uri, server, other, false);
    assert(editor_text_insert(other, 1, "\r", 1));
    check_sync(client, &echo, uri, server, other, true);
    assert(editor_text_delete(other, 1, 1));
    check_sync(client, &echo, uri, server, other, false);
    assert(editor_text_delete(other, 0, editor_text_length(other)));
    check_sync(client, &echo, uri, server, other, true);
    char wide[8192];
    memset(wide, 'q', sizeof(wide));
    memcpy(wide + 8, "😀", 4);
    assert(editor_text_set(other, wide, sizeof(wide)));
    check_sync(client, &echo, uri, server, other, false);
    assert(editor_text_insert(other, 7000, "x", 1));
    assert(check_sync(client, &echo, uri, server, other, true) == 1);
    assert(editor_text_insert(other, 7001, "ab", 2));
    assert(check_sync(client, &echo, uri, server, other, true) == 2);
    assert(editor_text_delete(other, 7002, 1));
    assert(check_sync(client, &echo, uri, server, other, true) == 0);
    assert(editor_text_replace(other, 7002, 1, "c", 1));
    assert(check_sync(client, &echo, uri, server, other, true) == 1);
    assert(editor_text_insert(other, 7003, "\r\n", 2));
    check_sync(client, &echo, uri, server, other, true);
    assert(editor_text_insert(other, 7000, "xyz", 3));
    assert(check_sync(client, &echo, uri, server, other, true) == 3);
    assert(editor_text_delete(other, 7006, 1));
    check_sync(client, &echo, uri, server, other, true);
    assert(editor_text_insert(other, 7100, "é", 2));
    check_sync(client, &echo, uri, server, other, true);
    editor_text_destroy(other);
    editor_text_destroy(server);
    editor_text_destroy(text);
    wsap_lsp_destroy(client);
}

static void test_markup_contents(const char *self_exe, const char *root)
{
    wsap_lsp_client *client = NULL;
    const char *args[] = { "--fake-lsp" };
    assert(wsap_lsp_start(self_exe, args, 1u, root, NULL, &client));
    int init_calls = 0;
    assert(wsap_lsp_initialize(client, on_init, &init_calls) > 0);
    pump_until(client, &init_calls);
    for (size_t i = 0u; i < MARKUP_CASES; i++) {
        wsap_lsp_position pos = { 0, (uint32_t)i };
        struct markup_result res = { 0 };
        assert(wsap_lsp_hover(client, "file:///x.c", pos, on_markup, &res) > 0);
        pump_until(client, &res.calls);
        assert(strcmp(res.text, MARKUP[i].hover) == 0);
        if (!MARKUP[i].documentation) continue;
        res = (struct markup_result){ 0 };
        assert(wsap_lsp_signature_help(client, "file:///x.c", pos, on_markup, &res) > 0);
        pump_until(client, &res.calls);
        assert(strcmp(res.text, MARKUP[i].documentation) == 0);
    }
    wsap_lsp_destroy(client);
}

static void on_fix_diagnostics(const char *uri, const wsap_lsp_diagnostic *diags,
                               size_t count, void *ud)
{
    if (strcmp(uri, "file:///project/fix.c") != 0) return;
    assert(count == 2u);
    assert(strcmp(diags[0].code, "UP032") == 0);
    assert(strcmp(diags[0].code_url, "https://x.io/up032") == 0);
    assert(!diags[1].code && !diags[1].code_url);
    (*(int *)ud)++;
}

static void on_action(const wsap_lsp_response *resp, void *ud)
{
    struct markup_result *res = ud;
    assert(!resp->has_error && resp->code_action_count == 1u);
    snprintf(res->text, sizeof(res->text), "%s", resp->code_actions[0].title);
    res->calls++;
}

struct rename_result {
    int calls;
    bool valid;
};

static void on_rename(const wsap_lsp_response *resp, void *ud)
{
    struct rename_result *result = ud;
    const wsap_lsp_workspace_edit *edit = &resp->workspace_edit;
    if (result->valid) {
        assert(!resp->has_error && edit->entry_count == 1);
        assert(!strcmp(edit->entries[0].uri, "file:///project/f.c"));
        assert(edit->entries[0].edit_count == 1);
        assert(!strcmp(edit->entries[0].edits[0].new_text, "x"));
    } else {
        assert(resp->has_error && !edit->entry_count && !edit->entries);
    }
    ++result->calls;
}

static void test_rename_response(const char *self_exe, const char *root)
{
    wsap_lsp_client *client = NULL;
    const char *args[] = {"--fake-lsp"};
    assert(wsap_lsp_start(self_exe, args, 1, root, NULL, &client));
    const char *uri = "file:///project/f.c";
    const char *other = "file:///project/b.c";
    assert(wsap_lsp_did_open(client, uri, "c", "a"));
    assert(wsap_lsp_did_open(client, other, "c", "a"));
    const char *names[] = {"valid", "old", "delete", "broken", "binary", "changed"};
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        struct rename_result result = {.valid = i == 0};
        assert(wsap_lsp_rename(client, uri, (wsap_lsp_position){0}, names[i], on_rename, &result) > 0);
        if (!strcmp(names[i], "changed")) assert(wsap_lsp_did_change(client, other, "b"));
        pump_until(client, &result.calls);
        assert(result.calls == 1);
    }
    wsap_lsp_destroy(client);
}

static void test_code_action_context(const char *self_exe, const char *root)
{
    int reports = 0, init_calls = 0;
    wsap_lsp_callbacks callbacks = { .on_diagnostics = on_fix_diagnostics, .user_data = &reports };
    wsap_lsp_client *client = NULL;
    const char *args[] = { "--fake-lsp" };
    assert(wsap_lsp_start(self_exe, args, 1u, root, &callbacks, &client));
    assert(wsap_lsp_initialize(client, on_init, &init_calls) > 0);
    pump_until(client, &init_calls);
    const char *uri = "file:///project/fix.c";
    static const struct {
        wsap_lsp_range range;
        const char *returned;
    } cases[] = {
        { { { 2, 4 }, { 2, 4 } }, "a" }, /* A caret at either edge touches the range. */
        { { { 2, 8 }, { 2, 8 } }, "a" },
        { { { 2, 9 }, { 2, 9 } }, "" },
        { { { 2, 8 }, { 3, 0 } }, "" },
        { { { 0, 0 }, { 9, 0 } }, "ab" },
    };
    assert(wsap_lsp_did_open(client, uri, "c", "x\n"));
    /* The second report replaces the first. */
    for (int i = 0; i < 2; i++) {
        reports = 0;
        assert(wsap_lsp_did_save(client, uri, NULL));
        pump_until(client, &reports);
    }
    for (size_t i = 0u; i < sizeof(cases) / sizeof(cases[0]); i++) {
        struct markup_result res = { 0 };
        assert(wsap_lsp_code_action(client, uri, cases[i].range, on_action, &res) > 0);
        pump_until(client, &res.calls);
        assert(strcmp(res.text, cases[i].returned) == 0);
    }
    /* Fixes for the previous text could edit the wrong place. */
    assert(wsap_lsp_did_change(client, uri, "xy\n"));
    struct markup_result res = { 0 };
    assert(wsap_lsp_code_action(client, uri, cases[4].range, on_action, &res) > 0);
    pump_until(client, &res.calls);
    assert(!res.text[0]);
    wsap_lsp_destroy(client);
}

static size_t report_file(wsap_lsp_client *client, const char *root, const char *name,
                          enum wsap_lsp_file_change change)
{
    char path[PATH_MAX];
    if (name[0] == '/') snprintf(path, sizeof(path), "%s", name);
    else test_path_join(path, sizeof(path), root, name);
    return wsap_lsp_did_change_files(client, &(wsap_lsp_file_event){ path, change }, 1u);
}

/* The server receives only the changes that it asked for, until it stops
 * asking. */
static void test_watched_files(const char *self_exe, const char *root, const char *log)
{
    int init_calls = 0;
    wsap_lsp_client *client = NULL;
    const char *args[] = { "--fake-lsp", log };
    assert(wsap_lsp_start(self_exe, args, 2u, root, NULL, &client));
    assert(wsap_lsp_initialize(client, on_init, &init_calls) > 0);
    pump_until(client, &init_calls);
    assert(!report_file(client, root, "a.py", WSAP_LSP_FILE_CHANGED));
    assert(wsap_lsp_initialized(client));
    for (int i = 0; i < 100; i++) {
        assert(wsap_lsp_poll(client) >= 0);
        nanosleep(&(struct timespec){ 0, 2000000L }, NULL);
    }

    static const struct { const char *name; enum wsap_lsp_file_change change; } ignored[] = {
        { "a.c", WSAP_LSP_FILE_CHANGED },
        { "a.pyc", WSAP_LSP_FILE_CHANGED },
        { ".git/a.py", WSAP_LSP_FILE_CHANGED },
        { "conf/a.toml", WSAP_LSP_FILE_CREATED }, /* Registered for changes only. */
        { "conf/sub/a.toml", WSAP_LSP_FILE_CHANGED },
        { "sub/conf/a.toml", WSAP_LSP_FILE_CHANGED },
        { "vx.py/readme", WSAP_LSP_FILE_CHANGED },
    };
    for (size_t i = 0u; i < sizeof(ignored) / sizeof(ignored[0]); i++)
        assert(!report_file(client, root, ignored[i].name, ignored[i].change));

    char paths[7][PATH_MAX];
    static const char *names[] = { "a.py", "sub/dir/b.cpp", "c.hpp", "conf/a.toml", "v1.txt", ".github/d.py", "e.c" };
    wsap_lsp_file_event events[8];
    for (size_t i = 0u; i < 7u; i++) {
        test_path_join(paths[i], sizeof(paths[i]), root, names[i]);
        events[i] = (wsap_lsp_file_event){ paths[i], i ? WSAP_LSP_FILE_CHANGED : WSAP_LSP_FILE_DELETED };
    }
    /* A project folder beside this server's root can still hold an import. */
    events[7] = (wsap_lsp_file_event){ "/elsewhere/lib/f.py", WSAP_LSP_FILE_CREATED };
    remove(log);
    assert(wsap_lsp_did_change_files(client, events, 8u) == 7u);
    char body[8192] = "";
    for (int i = 0; i < 400 && !strstr(body, "]}}"); i++) {
        assert(wsap_lsp_poll(client) >= 0);
        nanosleep(&(struct timespec){ 0, 5000000L }, NULL);
        FILE *fp = fopen(log, "rb");
        if (!fp) continue;
        body[fread(body, 1u, sizeof(body) - 1u, fp)] = '\0';
        fclose(fp);
    }
    assert(strstr(body, "/a.py\",\"type\":3}") && strstr(body, "/sub/dir/b.cpp\",\"type\":2}"));
    assert(strstr(body, "file:///elsewhere/lib/f.py\",\"type\":1}") && !strstr(body, "/e.c\""));

    /* The fake server unregisters after its first report. */
    size_t sent = 1u;
    for (int i = 0; i < 400 && sent; i++) {
        assert(wsap_lsp_poll(client) >= 0);
        sent = report_file(client, root, "a.py", WSAP_LSP_FILE_CHANGED);
        nanosleep(&(struct timespec){ 0, 5000000L }, NULL);
    }
    assert(!sent);
    wsap_lsp_destroy(client);
}

/* Reports how it was started, and ends like a server that rejects its options. */
static int broken_server(int argc, char **argv)
{
    const char *token = getenv("TOKEN"), *venv = getenv("VIRTUAL_ENV"), *path = getenv("PATH");
    fprintf(stderr, "starting\n\x1b[1;31merror\x1b[0m: %d %s [%s] [%s] [%.12s]\n\nUsage: server [OPTIONS]\n", argc,
            argv[argc - 1], token ? token : "", venv ? venv : "", path ? path : "");
    return 2;
}

static void test_words(void)
{
    static const struct {
        const char *text;
        size_t count;
        const char *words[3];
        const char *joined;
    } cases[] = {
        { "", 0, { 0 }, "" },
        { "  server\t--log  x ", 3, { "server", "--log", "x" }, "server --log x" },
        { "A='two words' \"b\\\"c\" d\\ e", 3, { "A=two words", "b\"c", "d e" }, "'A=two words' 'b\"c' 'd e'" },
        { "'' \"\"", 2, { "", "" }, "'' ''" },
        { "it\\'s '\\n' $HOME", 3, { "it's", "\\n", "$HOME" }, "'it'\\''s' '\\n' $HOME" },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        const char *text = cases[i].text;
        /* The second round reads the joined words. */
        for (int round = 0; round < 2; ++round) {
            char **words;
            size_t count;
            assert(wsap_words_split(text, &words, &count) && count == cases[i].count);
            for (size_t j = 0; j < count; ++j) assert(!strcmp(words[j], cases[i].words[j]));
            char *joined = wsap_words_join(words, count);
            assert(joined && !strcmp(joined, cases[i].joined));
            free(joined);
            wsap_words_free(words, count);
            text = cases[i].joined;
        }
    }
    char **words;
    size_t count;
    assert(!wsap_words_split("a 'b", &words, &count) && !words && !count);
    assert(!wsap_words_split("\"", &words, &count));
}

static void test_server_config(const char *self_exe, const char *root)
{
    const wsap_lsp_server_spec *ty = wsap_lsp_server_named("ty", "python");
    assert(ty && !wsap_lsp_server_named("ty", "c") && !wsap_lsp_server_named("none", NULL));
    struct wsap_lsp_config config;
    char error[256];
    static const char *const invalid[][3] = {
        { "bin/ty", "server", "" }, { "/no/such/program", "server", "" }, { "", "'server", "" },
        { "", "server", "A=\"" }, { "", "server", "TOKEN" }, { "", "server", "1A=b" }, { "", "server", "A B=c" },
    };
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        *error = '\0';
        assert(!wsap_lsp_config_parse(ty, invalid[i][0], invalid[i][1], invalid[i][2], &config, error, sizeof(error)));
        assert(*error && !config.name);
    }
    /* A folder is not a program. */
    assert(!wsap_lsp_config_parse(ty, root, "server", "", &config, error, sizeof(error)));

    wsap_settings settings;
    wsap_settings_init_defaults(&settings);
    assert(wsap_lsp_config_parse(ty, "", " server ", "", &config, error, sizeof(error)));
    assert(!config.path && !config.has_args && !config.env_count);
    assert(wsap_lsp_configs_put(&settings.lsp, &config) && !settings.lsp.count);

    char env[PATH_MAX];
    assert(wsap_lsp_config_parse(ty, self_exe, "--broken 'two words'", "TOKEN=old PATH=/opt/tools TOKEN='a = b'",
                                 &config, error, sizeof(error)));
    assert(config.has_args && config.arg_count == 2 && config.env_count == 2);
    assert(wsap_lsp_configs_put(&settings.lsp, &config) && settings.lsp.count == 1);
    const wsap_lsp_server_spec *ruff = wsap_lsp_server_named("ruff", NULL);
    assert(wsap_lsp_config_parse(ruff, "", "", "", &config, error, sizeof(error)) && config.has_args);
    assert(wsap_lsp_configs_put(&settings.lsp, &config) && settings.lsp.count == 2);

    char path[PATH_MAX];
    test_path_join(path, sizeof(path), root, "servers.json");
    assert(wsap_settings_save_file(&settings, path));
    wsap_settings loaded;
    wsap_settings_init_defaults(&loaded);
    assert(wsap_settings_load_file(&loaded, path) && loaded.lsp.count == 2);
    for (size_t i = 0; i < 2; ++i) {
        const char *name = settings.lsp.items[i].name;
        assert(wsap_lsp_config_equal(&settings.lsp.items[i], wsap_lsp_config_find(&loaded.lsp, name)));
    }
    const struct wsap_lsp_config *own = wsap_lsp_config_find(&loaded.lsp, "ty");
    assert(own && !wsap_lsp_config_equal(own, NULL) && wsap_lsp_config_equal(NULL, NULL));
    assert(!strcmp(own->env[1], "TOKEN=a = b"));

    /* Only the configured program exists in this PATH. */
    char *old_path = strdup(getenv("PATH"));
    assert(old_path && !setenv("PATH", root, 1));
    assert(!wsap_lsp_find_server("python", NULL));
    assert(wsap_lsp_find_server("python", &loaded.lsp) == ty);
    assert(!wsap_lsp_find_secondary_server("python", "ty", &loaded.lsp));
    /* The PATH of a server finds a program by its name. */
    char *folder = strdup(self_exe), *slash = strrchr(folder, '/');
    *slash = '\0';
    snprintf(env, sizeof(env), "PATH='%s'", folder);
    assert(wsap_lsp_config_parse(ruff, slash + 1, "server", env, &config, error, sizeof(error)));
    assert(wsap_lsp_configs_put(&loaded.lsp, &config) && loaded.lsp.count == 2);
    assert(wsap_lsp_find_secondary_server("python", "ty", &loaded.lsp) == ruff);
    free(folder);
    assert(!setenv("PATH", old_path, 1));
    free(old_path);

    /* The variables of the user replace those of the virtual environment. */
    wsap_lsp_client *client = NULL;
    assert(wsap_lsp_start_server(ty, wsap_lsp_config_find(&loaded.lsp, "ty"), root, "/venv", NULL, &client));
    struct timespec pause = { .tv_nsec = 5000000 };
    for (int i = 0; i < 400 && wsap_lsp_poll(client) >= 0; ++i) nanosleep(&pause, NULL);
    assert(!wsap_lsp_is_alive(client));
    wsap_lsp_describe_exit(client, error, sizeof(error));
    assert(!strcmp(error, "Exited with code 2: error: 3 two words [a = b] [/venv] [/opt/tools]"));
    /* An invalid argument vector must clear a previous client pointer. */
    wsap_lsp_client *output = client;
    assert(!wsap_lsp_start(self_exe, NULL, 1, root, NULL, &output) && !output);
    const char *missing[] = {NULL};
    assert(!wsap_lsp_start(self_exe, missing, 1, root, NULL, &output) && !output);
    assert(!wsap_lsp_start(self_exe, missing, SIZE_MAX, root, NULL, &output) && !output);
    wsap_lsp_destroy(client);
    wsap_settings_clear(&settings);
    wsap_settings_clear(&loaded);
}

/* A server can end between the check of its pipe and the write. */
static void test_closed_pipe(void)
{
#ifdef _WIN32
    wsap_pipe pipe = WSAP_NO_PIPE;
    HANDLE endpoint;
    assert(wsap_win_pipe_create(&pipe, &endpoint, true));
    assert(wsap_pipe_write(pipe, "a", 1) == 1);
    assert(CloseHandle(endpoint));
    assert(wsap_pipe_write(pipe, "b", 1) < 0 && errno == EPIPE);
    wsap_pipe_close(&pipe);
#else
    int fds[2];
    assert(wsap_ide_pipe_cloexec(fds));
    assert(wsap_ide_write_pipe(fds[1], "a", 1) == 1);
    close(fds[0]);
    assert(wsap_ide_write_pipe(fds[1], "b", 1) < 0 && errno == EPIPE);
    close(fds[1]);
#endif
}

struct extra_fixture {
    wsap_lsp_client *client;
    int done, diags_seen;
    wsap_lsp_completions *list;
    char *call_json;
};

static void on_extra_diag(const char *uri, const wsap_lsp_diagnostic *diags, size_t count, void *ud)
{
    struct extra_fixture *f = ud;
    if (!strcmp(uri, "file:///x.c") && count == 1) {
        assert(diags[0].code && !strcmp(diags[0].code, "18446744073709551615"));
        f->diags_seen++;
    }
}

static void on_extra_resp(const wsap_lsp_response *r, void *ud)
{
    struct extra_fixture *f = ud;
    assert(r && !r->has_error);
    switch (r->kind) {
    case WSAP_LSP_REQ_COMPLETION:
        assert(r->completion_count == 1 && r->completions);
        f->list = wsap_lsp_completions_retain(r->completions);
        break;
    case WSAP_LSP_REQ_PREPARE_RENAME:
        assert(r->has_prepare_rename_range && r->prepare_rename_placeholder &&
               !strcmp(r->prepare_rename_placeholder, "foo"));
        break;
    case WSAP_LSP_REQ_DOCUMENT_SYMBOL:
    case WSAP_LSP_REQ_WORKSPACE_SYMBOL:
        assert(r->symbol_count == 2 && !strcmp(r->symbols[1].container_name, "Outer"));
        break;
    case WSAP_LSP_REQ_CALL_HIERARCHY_PREPARE:
        assert(r->call_item_count == 1 && r->call_items[0].raw_json);
        f->call_json = strdup(r->call_items[0].raw_json);
        break;
    case WSAP_LSP_REQ_CALL_HIERARCHY_INCOMING:
    case WSAP_LSP_REQ_CALL_HIERARCHY_OUTGOING:
        assert(r->call_count == 1 && r->calls[0].from_range_count == 1);
        break;
    case WSAP_LSP_REQ_INLAY_HINT:
        assert(r->inlay_hint_count == 1 && !strcmp(r->inlay_hints[0].label, ": int"));
        break;
    case WSAP_LSP_REQ_FOLDING_RANGE:
        assert(r->folding_range_count == 1 && !strcmp(r->folding_ranges[0].kind, "region"));
        break;
    case WSAP_LSP_REQ_FORMATTING:
    case WSAP_LSP_REQ_RANGE_FORMATTING:
        assert(r->edit_count == 1 && !strcmp(r->edits[0].new_text, "X"));
        break;
    case WSAP_LSP_REQ_DECLARATION:
    case WSAP_LSP_REQ_TYPE_DEFINITION:
    case WSAP_LSP_REQ_IMPLEMENTATION:
    case WSAP_LSP_REQ_REFERENCES:
        assert(r->location_count == 1 && !strcmp(r->locations[0].uri, "file:///x.c"));
        break;
    case WSAP_LSP_REQ_SHUTDOWN:
        wsap_lsp_destroy(f->client); /* Deferred destroy inside callback. */
        break;
    default:
        break;
    }
    f->done++;
}

static void test_extra_requests(const char *self_exe, const char *root)
{
    struct extra_fixture f = {0};
    const char *args[] = {"--fake-lsp", "none", "extra"};
    wsap_lsp_callbacks cbs = {.on_diagnostics = on_extra_diag, .user_data = &f};
    assert(wsap_lsp_start(self_exe, args, 3, root, &cbs, &f.client));
    int ready = 0;
    assert(wsap_lsp_initialize(f.client, on_init, &ready) > 0);
    pump_until(f.client, &ready);
    assert(wsap_lsp_supports_prepare_rename(f.client));
    assert(wsap_lsp_initialized(f.client));
    pump_until(f.client, &f.diags_seen);

    /* Verify 4294967298 did not truncate to incremental sync (2). */
    assert(wsap_lsp_did_open(f.client, "file:///sync.c", "c", "abcdef"));
    assert(wsap_lsp_did_change(f.client, "file:///sync.c", "abcXef"));
    /* Invalid watch event enum values and NULL path must be ignored safely. */
    wsap_lsp_file_event bad_events[] = {
        {NULL, WSAP_LSP_FILE_CHANGED},
        {"/x.c", (enum wsap_lsp_file_change)0},
        {"/x.c", (enum wsap_lsp_file_change)99},
    };
    assert(!wsap_lsp_did_change_files(f.client, bad_events, 3));

    wsap_lsp_position pos = {0, 1};
    wsap_lsp_range rng = {{0, 0}, {0, 3}};
    assert(wsap_lsp_completion(f.client, "file:///x.c", pos, on_extra_resp, &f) > 0);
    pump_until(f.client, &f.done);
    wsap_lsp_completion_item item;
    assert(wsap_lsp_completion_at(f.list, 0, &item) && item.has_additional_edits);
    assert(!strcmp(item.label, "foo") && !strcmp(item.detail, "desc"));
    size_t edit_n = 0;
    wsap_lsp_text_edit *edits = wsap_lsp_completion_edits(f.list, 0, rng, true, &edit_n);
    assert(edits && edit_n == 2 && edits[1].range.end.character == 3);
    wsap_lsp_text_edits_free(edits, edit_n);
    wsap_lsp_completions_release(f.list);

    f.done = 0;
    assert(wsap_lsp_prepare_rename(f.client, "file:///x.c", pos, on_extra_resp, &f) > 0);
    pump_until(f.client, &f.done);
    f.done = 0;
    assert(wsap_lsp_document_symbol(f.client, "file:///x.c", on_extra_resp, &f) > 0);
    pump_until(f.client, &f.done);
    f.done = 0;
    assert(wsap_lsp_workspace_symbol(f.client, "Out", on_extra_resp, &f) > 0);
    pump_until(f.client, &f.done);
    f.done = 0;
    assert(wsap_lsp_call_hierarchy_prepare(f.client, "file:///x.c", pos, on_extra_resp, &f) > 0);
    pump_until(f.client, &f.done);
    f.done = 0;
    assert(wsap_lsp_call_hierarchy_incoming(f.client, f.call_json, on_extra_resp, &f) > 0);
    pump_until(f.client, &f.done);
    f.done = 0;
    assert(wsap_lsp_call_hierarchy_outgoing(f.client, f.call_json, on_extra_resp, &f) > 0);
    pump_until(f.client, &f.done);
    free(f.call_json);
    f.done = 0;
    assert(wsap_lsp_inlay_hint(f.client, "file:///x.c", rng, on_extra_resp, &f) > 0);
    pump_until(f.client, &f.done);
    f.done = 0;
    assert(wsap_lsp_folding_range(f.client, "file:///x.c", on_extra_resp, &f) > 0);
    pump_until(f.client, &f.done);
    f.done = 0;
    assert(wsap_lsp_formatting(f.client, "file:///x.c", 4, true, on_extra_resp, &f) > 0);
    pump_until(f.client, &f.done);
    f.done = 0;
    assert(wsap_lsp_range_formatting(f.client, "file:///x.c", rng, 4, true, on_extra_resp, &f) > 0);
    pump_until(f.client, &f.done);
    f.done = 0;
    assert(wsap_lsp_declaration(f.client, "file:///x.c", pos, on_extra_resp, &f) > 0);
    pump_until(f.client, &f.done);
    f.done = 0;
    assert(wsap_lsp_type_definition(f.client, "file:///x.c", pos, on_extra_resp, &f) > 0);
    pump_until(f.client, &f.done);
    f.done = 0;
    assert(wsap_lsp_implementation(f.client, "file:///x.c", pos, on_extra_resp, &f) > 0);
    pump_until(f.client, &f.done);
    f.done = 0;
    assert(wsap_lsp_references(f.client, "file:///x.c", pos, true, on_extra_resp, &f) > 0);
    pump_until(f.client, &f.done);
    /* Shutdown callback destroys client (deferred until poll returns). */
    f.done = 0;
    assert(wsap_lsp_shutdown(f.client, on_extra_resp, &f) > 0);
    pump_until(f.client, &f.done);

    /* An oversized header arriving with its separator must close the client. */
    struct extra_fixture hdr = {0};
    const char *hdr_args[] = {"--fake-lsp", "none", "oversize-hdr"};
    assert(wsap_lsp_start(self_exe, hdr_args, 3, root, NULL, &hdr.client));
    assert(wsap_lsp_initialize(hdr.client, on_init, &hdr.done) > 0);
    bool rejected = false;
    for (int i = 0; i < 400; i++) {
        if (wsap_lsp_poll(hdr.client) < 0) {
            rejected = true;
            break;
        }
        struct pollfd server = { .fd = wsap_lsp_poll_fd(hdr.client), .events = POLLIN };
        poll(&server, 1, 5);
    }
    assert(rejected && !wsap_lsp_is_alive(hdr.client));
    wsap_lsp_destroy(hdr.client);

    struct wsap_lsp_configs configs = {0};
    struct wsap_lsp_config bad_cfg = {0};
    assert(!wsap_lsp_configs_put(&configs, &bad_cfg));
    wsap_lsp_describe_exit(NULL, NULL, 0);
}

static void on_framing_diag(const char *uri, const wsap_lsp_diagnostic *diags,
                            size_t count, void *ud)
{
    (void)diags;
    assert(!strcmp(uri, "file:///framing/x.c") && !count);
    ++*(int *)ud;
}

static void test_poll_framing(const char *self_exe, const char *root)
{
    int reports = 0, init_calls = 0;
    wsap_lsp_callbacks callbacks = { .on_diagnostics = on_framing_diag, .user_data = &reports };
    const char *args[] = {"--fake-lsp", "none", "framing"};
    wsap_lsp_client *client;
    assert(wsap_lsp_start(self_exe, args, 3, root, &callbacks, &client));
    assert(wsap_lsp_initialize(client, on_init, &init_calls) > 0);
    pump_until(client, &init_calls);

    static const struct {
        const char *uri;
        int expected;
    } steps[] = {
        {"file:///framing/burst.c", 4000},
        {"file:///framing/invalid.c", 1},
        {"file:///framing/fragment1.c", 0},
        {"file:///framing/fragment2.c", 0},
        {"file:///framing/fragment3.c", 1},
        {"file:///framing/partial1.c", 0},
        {"file:///framing/partial2.c", 1},
    };
    for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); ++i) {
        reports = 0;
        assert(wsap_lsp_did_save(client, steps[i].uri, NULL));
        if (steps[i].expected) {
            pump_count(client, &reports, steps[i].expected);
        } else {
            /* Wait for the fragment to arrive before sending its continuation. */
            struct pollfd server = { .fd = wsap_lsp_poll_fd(client), .events = POLLIN };
            assert(poll(&server, 1, 2000) > 0);
        }
        assert(wsap_lsp_poll(client) >= 0);
        assert(reports == steps[i].expected);
    }
    wsap_lsp_destroy(client);
}

#ifdef _WIN32
static bool batch_arguments(int argc, char **argv)
{
    const char *extension = getenv("EXPECTED_SHIM");
    if (!extension || argc < 5 || _stricmp(argv[3], extension) || strcmp(argv[4], "--stdio"))
        return false;
    if (!strcmp(extension, ".cmd")) return argc == 5;
    static const char *const expected[] = {
        "two words", "", "a & (b) | !", "%PATH%", "a\"b", "ends in \\",
    };
    if (argc != 5 + (int)(sizeof(expected) / sizeof(expected[0]))) return false;
    for (int i = 5; i < argc; ++i)
        if (strcmp(argv[i], expected[i - 5])) return false;
    return true;
}

static void test_windows_cmd_server(const char *self_exe, const char *root)
{
    char bin[PATH_MAX], shim[PATH_MAX], script_path[PATH_MAX], script[PATH_MAX * 2];
    char exe[PATH_MAX], env[PATH_MAX + 128], error[256];
    test_path_join(bin, sizeof(bin), root, "win lsp & tools-\xC3\xA9");
    test_mkdir_p(bin);
    test_path_join(shim, sizeof(shim), bin, "pyright-langserver");
    test_write_string(shim, "#!/bin/sh\nexit 0\n");
    snprintf(exe, sizeof(exe), "%s", self_exe);
    for (char *p = exe; *p; ++p)
        if (*p == '/') *p = '\\';
    int n = snprintf(script, sizeof(script), "@echo off\r\n\"%s\" --fake-lsp --batch %%~x0 %%*\r\n", exe);
    assert(n > 0 && (size_t)n < sizeof(script));
    test_path_join(script_path, sizeof(script_path), bin, "pyright-langserver.cmd");
    test_write_string(script_path, script);
    test_path_join(script_path, sizeof(script_path), bin, "pyright-langserver.bat");
    test_write_string(script_path, script);

    const wsap_lsp_server_spec *pyright = wsap_lsp_server_named("pyright-langserver", "python");
    assert(pyright);
    struct wsap_lsp_config config;
    wsap_lsp_client *client = NULL;
    static const struct {
        const char *extensions;
        const char *expected;
        const char *args;
    } cases[] = {
        {".CMD;.BAT", ".cmd", "--stdio"},
        {".BAT;.CMD", ".bat", "--stdio 'two words' '' 'a & (b) | !' '%PATH%' 'a\"b' 'ends in \\'"},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        n = snprintf(env, sizeof(env), "PATH=ignored Path='%s' PATHEXT=.EXE PathExt=%s EXPECTED_SHIM=%s", bin,
                     cases[i].extensions, cases[i].expected);
        assert(n > 0 && (size_t)n < sizeof(env));
        assert(wsap_lsp_config_parse(pyright, "pyright-langserver", cases[i].args, env, &config,
                                     error, sizeof(error)));
        assert(config.env_count == 3 && wsap_lsp_installed(pyright, &config));
        assert(wsap_lsp_start_server(pyright, &config, root, root, NULL, &client));
        int init_calls = 0;
        assert(wsap_lsp_initialize(client, on_init, &init_calls) > 0);
        pump_until(client, &init_calls);
        wsap_lsp_destroy(client);
        wsap_lsp_config_clear(&config);
    }

    /* Extensionless shims and cmd.exe builtins are never servers. */
    test_path_join(shim, sizeof(shim), bin, "onlyextless");
    test_write_string(shim, "#!/bin/sh\nexit 0\n");
    test_path_join(script_path, sizeof(script_path), bin, "echo.cmd");
    test_write_string(script_path, "@echo off\r\n");
    assert(!wsap_lsp_config_parse(pyright, "onlyextless", "--stdio", env, &config,
                                  error, sizeof(error)));
    assert(!wsap_lsp_config_parse(pyright, "echo", "--stdio", env, &config,
                                  error, sizeof(error)));
    const char *args[] = {"--fake-lsp"};
    assert(!wsap_lsp_start("echo", args, 1, root, NULL, &client) && !client);
    assert(!wsap_lsp_start(shim, args, 1, root, NULL, &client) && !client);
    const char *bad[] = {"line\nbreak"};
    assert(!wsap_lsp_start(script_path, bad, 1, root, NULL, &client) && !client);
}
#endif

int main(int argc, char **argv)
{
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    if (argc >= 3 && !strcmp(argv[2], "--batch") && !batch_arguments(argc, argv)) {
        fprintf(stderr, "Unexpected batch arguments (%d)\n", argc);
        return 7;
    }
#endif
    if (argc >= 2 && strcmp(argv[1], "--fake-lsp") == 0) {
        return fake_lsp_server(argc, argv);
    }
    if (argc >= 2 && strcmp(argv[1], "--broken") == 0) return broken_server(argc, argv);
    char root[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "lsp");
    test_env_isolate(root);
#ifdef _WIN32
    char scripts[PATH_MAX], python[PATH_MAX], marker[PATH_MAX];
    test_path_join(scripts, sizeof(scripts), root, "Scripts");
    test_mkdir_p(scripts);
    test_path_join(python, sizeof(python), scripts, "python.exe");
    test_path_join(marker, sizeof(marker), root, "pyvenv.cfg");
    test_write_string(python, "");
    test_write_string(marker, "");
    for (char *p = python; *p; ++p)
        if (*p == '/') *p = '\\';
    char *normalized = wsap_python_normalize_venv(python);
    assert(normalized && !strcmp(normalized, root));
    free(normalized);
#endif
    char change_log[PATH_MAX];
    test_path_join(change_log, sizeof(change_log), root, "last_change.json");

    char self_exe[PATH_MAX];
    assert(realpath(argv[0], self_exe) != NULL);

    test_words();
    test_server_config(self_exe, root);
#ifdef _WIN32
    test_windows_cmd_server(self_exe, root);
#endif
    test_closed_pipe();
    test_uri_conversion();
    test_editor_text_sync(self_exe, root);
    test_document_highlight_request(self_exe, root, change_log, true);
    test_document_highlight_request(self_exe, root, change_log, false);
    test_workspace_diagnostics(self_exe, root);
    test_markup_contents(self_exe, root);
    test_code_action_context(self_exe, root);
    test_rename_response(self_exe, root);
    test_watched_files(self_exe, root, change_log);
    test_extra_requests(self_exe, root);
    test_poll_framing(self_exe, root);
    test_temp_dir_remove(root);
    return 0;
}
