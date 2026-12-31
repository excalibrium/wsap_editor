#define _POSIX_C_SOURCE 200809L
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "ide/snippets.h"

#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifdef WSAP_HAS_LIBARCHIVE
#include <archive.h>
#include <archive_entry.h>
#endif

#include "../test_support.h"

#ifdef WSAP_HAS_LIBARCHIVE

static void add_zip_entry(struct archive *a, const char *name, const char *content)
{
    struct archive_entry *e = archive_entry_new();
    assert(e != NULL);
    archive_entry_set_pathname(e, name);
    archive_entry_set_filetype(e, AE_IFREG);
    archive_entry_set_perm(e, 0644);
    archive_entry_set_size(e, (la_int64_t)strlen(content));
    assert(archive_write_header(a, e) == ARCHIVE_OK);
    size_t len = strlen(content);
    if (len > 0u) {
        assert(archive_write_data(a, content, len) == (la_ssize_t)len);
    }
    archive_entry_free(e);
}

static void write_zip(const char *path, const char *const *names,
                      const char *const *contents, size_t count)
{
    struct archive *a = archive_write_new();
    assert(a != NULL);
    assert(archive_write_set_format_zip(a) == ARCHIVE_OK);
    assert(archive_write_open_filename(a, path) == ARCHIVE_OK);
    for (size_t i = 0u; i < count; i++) {
        add_zip_entry(a, names[i], contents[i]);
    }
    assert(archive_write_close(a) == ARCHIVE_OK);
    assert(archive_write_free(a) == ARCHIVE_OK);
}

static void create_demo_vsix(const char *path)
{
    static const char *const names[] = {
        "extension/package.json",
        "extension/snippets/js.code-snippets",
        "extension/snippets/py.json",
        "../evil.txt",
    };
    static const char *const contents[] = {
        "{\n"
        "  \"publisher\": \"Acme\",\n"
        "  \"name\": \"demo-snippets\",\n"
        "  \"displayName\": \"Acme Snippets\",\n"
        "  \"contributes\": {\n"
        "    \"snippets\": [\n"
        "      { \"language\": \"javascript\", \"path\": \"./snippets/js.code-snippets\" },\n"
        "      { \"language\": \"python\", \"path\": \"./snippets/py.json\" }\n"
        "    ]\n"
        "  }\n"
        "}\n",
        "{\n"
        "  \"Log\": {\n"
        "    \"prefix\": [\"log\", \"clg\"],\n"
        "    \"body\": \"console.log(${1:value});$0\",\n"
        "    \"description\": \"Log a value\"\n"
        "  },\n"
        "  \"If block\": {\n"
        "    \"prefix\": \"if\",\n"
        "    \"body\": [\"if (${1:cond}) {\", \"\\t$2\", \"}\"],\n"
        "    \"scope\": \"javascript,typescript\"\n"
        "  }\n"
        "}\n",
        "{\n"
        "  \"Main guard\": {\n"
        "    \"prefix\": \"main\",\n"
        "    \"body\": \"if __name__ == \\\"${1:__main__}\\\":\\n    ${2:pass}\",\n"
        "    \"description\": \"Main guard\"\n"
        "  }\n"
        "}\n",
        "{ \"Traversal\": { \"prefix\": \"evil\", \"body\": \"bad\" } }\n",
    };
    write_zip(path, names, contents, sizeof(names) / sizeof(names[0]));
}

static char *read_file_all(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    assert(f != NULL);
    assert(fseek(f, 0, SEEK_END) == 0);
    long n = ftell(f);
    assert(n >= 0);
    rewind(f);
    char *buf = malloc((size_t)n + 1u);
    assert(buf != NULL);
    size_t got = n > 0 ? fread(buf, 1u, (size_t)n, f) : 0u;
    assert(got == (size_t)n);
    assert(fclose(f) == 0);
    buf[n] = '\0';
    *out_len = (size_t)n;
    return buf;
}

static void create_root_package_vsix_with_many_entries(const char *path)
{
    struct archive *a = archive_write_new();
    assert(a != NULL);
    assert(archive_write_set_format_zip(a) == ARCHIVE_OK);
    assert(archive_write_open_filename(a, path) == ARCHIVE_OK);
    add_zip_entry(a, "package.json",
                  "{\"publisher\":\"Acme\",\"name\":\"many\","
                  "\"contributes\":{\"snippets\":[{\"language\":\"javascript\","
                  "\"path\":\"s.json\"}]}}");
    add_zip_entry(a, "s.json", "{\"A\":{\"prefix\":\"a\",\"body\":\"b\"}}");
    for (unsigned i = 0u; i < 4096u; i++) {
        char name[32];
        snprintf(name, sizeof(name), "d/%u", i);
        add_zip_entry(a, name, "");
    }
    assert(archive_write_close(a) == ARCHIVE_OK);
    assert(archive_write_free(a) == ARCHIVE_OK);
}

static void create_store_limit_vsix(const char *path)
{
    enum { FILES = 6, PER_FILE = 11, BODY_LEN = 64000 };
    char *body = malloc(BODY_LEN + 1u);
    assert(body != NULL);
    memset(body, 'a', BODY_LEN);
    body[BODY_LEN] = '\0';

    struct archive *a = archive_write_new();
    assert(a != NULL);
    assert(archive_write_set_format_zip(a) == ARCHIVE_OK);
    assert(archive_write_open_filename(a, path) == ARCHIVE_OK);

    size_t manifest_cap = 2048u;
    char *manifest = malloc(manifest_cap);
    assert(manifest != NULL);
    size_t off = (size_t)snprintf(manifest, manifest_cap,
        "{\"publisher\":\"Acme\",\"name\":\"large\",\"contributes\":{\"snippets\":[");
    for (unsigned f = 0u; f < FILES; f++) {
        off += (size_t)snprintf(manifest + off, manifest_cap - off,
            "%s{\"language\":\"javascript\",\"path\":\"s%u.json\"}",
            f ? "," : "", f);
    }
    off += (size_t)snprintf(manifest + off, manifest_cap - off, "]}}");
    add_zip_entry(a, "extension/package.json", manifest);
    free(manifest);

    size_t json_cap = (size_t)PER_FILE * (BODY_LEN + 96u) + 128u;
    char *json = malloc(json_cap);
    assert(json != NULL);
    for (unsigned f = 0u; f < FILES; f++) {
        size_t pos = (size_t)snprintf(json, json_cap, "{\n");
        for (unsigned s = 0u; s < PER_FILE; s++) {
            pos += (size_t)snprintf(json + pos, json_cap - pos,
                "%s\"S%u\":{\"prefix\":\"p%u\",\"body\":\"%s\"}\n",
                s ? "," : "", s, s, body);
        }
        pos += (size_t)snprintf(json + pos, json_cap - pos, "}");
        char name[64];
        snprintf(name, sizeof(name), "extension/s%u.json", f);
        add_zip_entry(a, name, json);
    }
    free(json);
    free(body);
    assert(archive_write_close(a) == ARCHIVE_OK);
    assert(archive_write_free(a) == ARCHIVE_OK);
}

static void create_no_snippet_vsix(const char *path)
{
    static const char *const names[] = { "extension/package.json" };
    static const char *const contents[] = {
        "{ \"publisher\": \"Acme\", \"name\": \"theme-only\" }\n"
    };
    write_zip(path, names, contents, 1u);
}

#endif /* WSAP_HAS_LIBARCHIVE */

static void test_missing_store(const char *root)
{
    char path[PATH_MAX];
    test_path_join(path, sizeof(path), root, "no-store/installed.json");
    wsap_snippet_list list;
    char err[128] = { 0 };
    assert(wsap_snippets_load_file(path, &list, err, sizeof(err)));
    assert(list.count == 0u);
    wsap_snippet_list_free(&list);

    char malformed[PATH_MAX];
    test_path_join(malformed, sizeof(malformed), root, "malformed.json");
    test_write_string(malformed, "{ not json");
    assert(!wsap_snippets_load_file(malformed, &list, err, sizeof(err)));
    assert(err[0] != '\0');
    assert(list.count == 0u);
    wsap_snippet_list_free(&list);
}

#ifdef WSAP_HAS_LIBARCHIVE

static void test_install_and_load(const char *root)
{
    char vsix[PATH_MAX];
    test_path_join(vsix, sizeof(vsix), root, "demo.vsix");
    create_demo_vsix(vsix);

    char store[PATH_MAX];
    test_path_join(store, sizeof(store), root, "store");
    wsap_vsix_report report;
    assert(wsap_vsix_install_local(vsix, store, &report));
    assert(report.ok);
    /* "Log" defines prefix array ["log", "clg"] -> 2 entries + "If block" + "Main guard" = 4. */
    assert(report.snippet_count == 4u);
    assert(strstr(report.summary, "Acme.demo-snippets") != NULL);
    assert(report.diagnostic_count >= 1u);
    assert(strstr(report.diagnostics[0], "unsafe") != NULL);

    char evil[PATH_MAX];
    test_path_join(evil, sizeof(evil), root, "evil.txt");
    struct stat st;
    assert(stat(evil, &st) != 0);

    char store_file[PATH_MAX];
    test_path_join(store_file, sizeof(store_file), store, "installed.json");
    wsap_snippet_list list;
    char err[128] = { 0 };
    assert(wsap_snippets_load_file(store_file, &list, err, sizeof(err)));
    assert(list.count == 4u);

    const wsap_snippet *log = NULL;
    const wsap_snippet *clg = NULL;
    const wsap_snippet *guard = NULL;
    const wsap_snippet *iff = NULL;
    for (size_t i = 0u; i < list.count; i++) {
        if (strcmp(list.items[i].name, "Log") == 0) {
            if (strcmp(list.items[i].prefix, "log") == 0) log = &list.items[i];
            if (strcmp(list.items[i].prefix, "clg") == 0) clg = &list.items[i];
        }
        if (strcmp(list.items[i].name, "Main guard") == 0) guard = &list.items[i];
        if (strcmp(list.items[i].name, "If block") == 0) iff = &list.items[i];
        assert(strcmp(list.items[i].extension_id, "Acme.demo-snippets") == 0);
        assert(strcmp(list.items[i].extension_name, "Acme Snippets") == 0);
    }
    assert(log && clg && guard && iff);
    assert(strcmp(log->language, "javascript") == 0);
    assert(strcmp(log->prefix, "log") == 0);
    assert(strcmp(log->description, "Log a value") == 0);
    assert(strcmp(clg->language, "javascript") == 0);
    assert(strcmp(clg->prefix, "clg") == 0);
    assert(strcmp(clg->body, log->body) == 0);
    assert(strcmp(guard->language, "python") == 0);
    assert(strstr(guard->body, "\\n") != NULL || strchr(guard->body, '\n') != NULL);

    assert(wsap_snippet_matches_language(log, WSAP_LANG_JS));
    assert(wsap_snippet_matches_language(log, WSAP_LANG_PLAIN));
    assert(!wsap_snippet_matches_language(log, WSAP_LANG_PYTHON));
    assert(wsap_snippet_matches_language(clg, WSAP_LANG_JS));
    assert(wsap_snippet_matches_language(iff, WSAP_LANG_JS));
    assert(wsap_snippet_matches_language(iff, WSAP_LANG_TS));
    assert(!wsap_snippet_matches_language(iff, WSAP_LANG_GO));
    assert(wsap_snippet_matches_language(guard, WSAP_LANG_PYTHON));
    assert(!wsap_snippet_matches_language(guard, WSAP_LANG_JS));

    /* Reinstall replaces entries for the same extension ID. */
    assert(wsap_vsix_install_local(vsix, store, &report));
    assert(report.snippet_count == 4u);
    wsap_snippet_list_free(&list);
    assert(wsap_snippets_load_file(store_file, &list, err, sizeof(err)));
    assert(list.count == 4u);
    wsap_snippet_list_free(&list);

    char no_snips[PATH_MAX];
    test_path_join(no_snips, sizeof(no_snips), root, "no-snips.vsix");
    create_no_snippet_vsix(no_snips);
    assert(!wsap_vsix_install_local(no_snips, store, &report));
    assert(!report.ok);
    assert(report.diagnostic_count >= 1u);
    assert(strstr(report.summary, "contributes.snippets") != NULL);
}

static void test_xdg_default_store(const char *root)
{
    char xdg[PATH_MAX];
    char home[PATH_MAX];
    test_path_join(xdg, sizeof(xdg), root, "xdg_data");
    test_path_join(home, sizeof(home), root, "home");
    test_mkdir_p(xdg);
    test_mkdir_p(home);
    assert(setenv("XDG_DATA_HOME", xdg, 1) == 0);
    assert(setenv("HOME", home, 1) == 0);

    char *dir = wsap_snippets_data_dir();
    assert(dir != NULL);
    char expected[PATH_MAX];
    test_path_join(expected, sizeof(expected), xdg, "wsap_editor/snippets");
    assert(strcmp(dir, expected) == 0);

    char vsix[PATH_MAX];
    test_path_join(vsix, sizeof(vsix), root, "demo.vsix");
    wsap_vsix_report report;
    assert(wsap_vsix_install_local(vsix, NULL, &report));
    assert(report.snippet_count == 4u);

    wsap_snippet_list list;
    char err[128] = { 0 };
    assert(wsap_snippets_load(&list, err, sizeof(err)));
    assert(list.count == 4u);
    wsap_snippet_list_free(&list);

    char store_file[PATH_MAX];
    test_path_join(store_file, sizeof(store_file), dir, "installed.json");
    struct stat st;
    assert(stat(store_file, &st) == 0 && S_ISREG(st.st_mode));
    free(dir);
}

#endif /* WSAP_HAS_LIBARCHIVE */

static void test_expansion(void)
{
    wsap_snippet_context ctx = {
        .filename = "main.c",
        .filepath = "/work/main.c",
        .directory = "/work",
        .current_line = "int main() {}",
        .selected_text = "sel",
        .line_number = 3u,
        .column_index = 5u,
    };
    wsap_snippet_expansion exp;
    char err[128] = { 0 };

    assert(wsap_snippet_expand("console.log(${1:value});$0", NULL, &ctx,
                               &exp, err, sizeof(err)));
    assert(strcmp(exp.text, "console.log(value);") == 0);
    assert(exp.stop_count == 2u);
    bool saw_one = false;
    bool saw_zero = false;
    for (size_t i = 0u; i < exp.stop_count; i++) {
        if (exp.stops[i].index == 1u) {
            assert(exp.stops[i].start == 12u);
            assert(exp.stops[i].end == 17u);
            saw_one = true;
        }
        if (exp.stops[i].index == 0u) {
            assert(exp.stops[i].start == 19u);
            assert(exp.stops[i].end == 19u);
            saw_zero = true;
        }
    }
    assert(saw_one && saw_zero);
    wsap_snippet_expansion_free(&exp);

    assert(wsap_snippet_expand("a\n${1:hello}\nb", "  ", &ctx,
                               &exp, err, sizeof(err)));
    assert(strcmp(exp.text, "a\n  hello\n  b") == 0);
    assert(exp.stop_count == 2u);
    bool indented = false;
    for (size_t i = 0u; i < exp.stop_count; i++) {
        if (exp.stops[i].index == 1u) {
            assert(exp.stops[i].start == 4u);
            assert(exp.stops[i].end == 9u);
            indented = true;
        }
    }
    assert(indented);
    wsap_snippet_expansion_free(&exp);

    assert(wsap_snippet_expand("${1|one,two,three|}", NULL, &ctx,
                               &exp, err, sizeof(err)));
    assert(strcmp(exp.text, "one") == 0);
    assert(exp.stop_count == 2u);
    wsap_snippet_expansion_free(&exp);

    assert(wsap_snippet_expand("$TM_FILENAME ${TM_LINE_NUMBER}:${TM_LINE_INDEX} $TM_SELECTED_TEXT",
                               NULL, &ctx, &exp, err, sizeof(err)));
    assert(strcmp(exp.text, "main.c 3:2 sel") == 0);
    assert(exp.stop_count == 1u);
    assert(exp.stops[0].index == 0u && exp.stops[0].start == strlen(exp.text));
    wsap_snippet_expansion_free(&exp);

    /* TM_LINE_INDEX edge cases (line 1 -> 0, line 0 -> 0, NULL context -> 0). */
    wsap_snippet_context edge_ctx = ctx;
    edge_ctx.line_number = 1u;
    edge_ctx.column_index = 99u;
    assert(wsap_snippet_expand("${TM_LINE_INDEX}", NULL, &edge_ctx, &exp, err, sizeof(err)));
    assert(strcmp(exp.text, "0") == 0);
    wsap_snippet_expansion_free(&exp);

    edge_ctx.line_number = 0u;
    assert(wsap_snippet_expand("${TM_LINE_INDEX}", NULL, &edge_ctx, &exp, err, sizeof(err)));
    assert(strcmp(exp.text, "0") == 0);
    wsap_snippet_expansion_free(&exp);

    assert(wsap_snippet_expand("${TM_LINE_INDEX}", NULL, NULL, &exp, err, sizeof(err)));
    assert(strcmp(exp.text, "0") == 0);
    wsap_snippet_expansion_free(&exp);

    /* ${VAR:fallback} must emit fallback when the variable is known-but-empty. */
    wsap_snippet_context empty_ctx = {
        .filename = "",
        .selected_text = "",
        .line_number = 1u,
    };
    assert(wsap_snippet_expand("${TM_SELECTED_TEXT:fallback} ${TM_FILENAME:untitled.txt}",
                               NULL, &empty_ctx, &exp, err, sizeof(err)));
    assert(strcmp(exp.text, "fallback untitled.txt") == 0);
    wsap_snippet_expansion_free(&exp);

    assert(wsap_snippet_expand("${TM_SELECTED_TEXT:fallback}",
                               NULL, &ctx, &exp, err, sizeof(err)));
    assert(strcmp(exp.text, "sel") == 0);
    wsap_snippet_expansion_free(&exp);

    /* Long TM_FILENAME_BASE (> 31 chars) must not truncate. */
    wsap_snippet_context long_ctx = ctx;
    long_ctx.filename = "very_long_module_implementation_file_name.c";
    assert(wsap_snippet_expand("$TM_FILENAME_BASE", NULL, &long_ctx, &exp, err, sizeof(err)));
    assert(strcmp(exp.text, "very_long_module_implementation_file_name") == 0);
    wsap_snippet_expansion_free(&exp);

    assert(wsap_snippet_expand("\\$1 \\${2:x} ${UNKNOWN}", NULL, &ctx,
                               &exp, err, sizeof(err)));
    assert(strcmp(exp.text, "$1 ${2:x} ${UNKNOWN}") == 0);
    assert(exp.stop_count == 1u);
    wsap_snippet_expansion_free(&exp);

    assert(wsap_snippet_expand("tab:\t${1:end}", NULL, &ctx, &exp, err, sizeof(err)));
    assert(strcmp(exp.text, "tab:\tend") == 0);
    wsap_snippet_expansion_free(&exp);

    assert(!wsap_snippet_expand("${1:unterminated", NULL, &ctx,
                                &exp, err, sizeof(err)));
    assert(err[0] != '\0');
    assert(exp.text == NULL && exp.stop_count == 0u);

    char *big = malloc(65538u);
    assert(big != NULL);
    memset(big, 'a', 65536u);
    big[65536] = '\0';
    assert(wsap_snippet_expand(big, NULL, &ctx, &exp, err, sizeof(err)));
    assert(exp.length == 65536u);
    assert(exp.stop_count == 1u && exp.stops[0].index == 0u);
    wsap_snippet_expansion_free(&exp);
    big[65536] = 'a';
    big[65537] = '\0';
    assert(!wsap_snippet_expand(big, NULL, &ctx, &exp, err, sizeof(err)));
    assert(exp.text == NULL && exp.stop_count == 0u);
    free(big);

    char stops[128u * 2u + 3u];
    for (size_t i = 0u; i < 128u; i++) memcpy(stops + i * 2u, "$1", 2u);
    stops[128u * 2u] = '\0';
    assert(wsap_snippet_expand(stops, NULL, &ctx, &exp, err, sizeof(err)));
    assert(exp.stop_count == 128u);
    for (size_t i = 0u; i < exp.stop_count; i++) assert(exp.stops[i].index == 1u);
    wsap_snippet_expansion_free(&exp);
    memcpy(stops + 128u * 2u, "$1", 3u);
    assert(!wsap_snippet_expand(stops, NULL, &ctx, &exp, err, sizeof(err)));
    assert(exp.text == NULL && exp.stop_count == 0u);
}

#ifdef WSAP_HAS_LIBARCHIVE

static void test_invalid_store_preserved(const char *root)
{
    char vsix[PATH_MAX];
    test_path_join(vsix, sizeof(vsix), root, "demo.vsix");
    create_demo_vsix(vsix);

    char store[PATH_MAX];
    char store_file[PATH_MAX];
    test_path_join(store, sizeof(store), root, "preserve-store");
    test_path_join(store_file, sizeof(store_file), store, "installed.json");
    wsap_vsix_report report;
    assert(wsap_vsix_install_local(vsix, store, &report));

    static const char garbage[] = "{ not json";
    test_write_string(store_file, garbage);
    assert(!wsap_vsix_install_local(vsix, store, &report));
    assert(!report.ok);
    assert(strstr(report.summary, "store") != NULL);
    size_t len = 0u;
    char *after = read_file_all(store_file, &len);
    assert(len == strlen(garbage) && memcmp(after, garbage, len) == 0);
    free(after);

    static const char bad_entry[] =
        "{\"version\":1,\"snippets\":[{\"extension_id\":\"x\"}]}";
    test_write_string(store_file, bad_entry);
    wsap_snippet_list list;
    char err[128] = { 0 };
    assert(!wsap_snippets_load_file(store_file, &list, err, sizeof(err)));
    assert(err[0] != '\0' && list.count == 0u);
    wsap_snippet_list_free(&list);
    assert(!wsap_vsix_install_local(vsix, store, &report));
    assert(!report.ok);
    after = read_file_all(store_file, &len);
    assert(len == strlen(bad_entry) && memcmp(after, bad_entry, len) == 0);
    free(after);
}

static void test_archive_entry_limit(const char *root)
{
    char vsix[PATH_MAX];
    test_path_join(vsix, sizeof(vsix), root, "many.vsix");
    create_root_package_vsix_with_many_entries(vsix);
    char store[PATH_MAX];
    test_path_join(store, sizeof(store), root, "many-store");
    wsap_vsix_report report;
    assert(!wsap_vsix_install_local(vsix, store, &report));
    assert(!report.ok);
    assert(report.diagnostic_count >= 1u);
    assert(strstr(report.summary, "4096") != NULL);
}

static void test_store_limit_preserves_old_data(const char *root)
{
    char vsix[PATH_MAX];
    test_path_join(vsix, sizeof(vsix), root, "demo.vsix");
    create_demo_vsix(vsix);
    char store[PATH_MAX];
    char store_file[PATH_MAX];
    test_path_join(store, sizeof(store), root, "limit-store");
    test_path_join(store_file, sizeof(store_file), store, "installed.json");
    wsap_vsix_report report;
    assert(wsap_vsix_install_local(vsix, store, &report));
    size_t before_len = 0u;
    char *before = read_file_all(store_file, &before_len);

    char large[PATH_MAX];
    test_path_join(large, sizeof(large), root, "large.vsix");
    create_store_limit_vsix(large);
    assert(!wsap_vsix_install_local(large, store, &report));
    assert(!report.ok);
    assert(strstr(report.summary, "exceeds") != NULL);
    size_t after_len = 0u;
    char *after = read_file_all(store_file, &after_len);
    assert(after_len == before_len && memcmp(after, before, before_len) == 0);
    free(after);
    free(before);
}

static void test_jsonc_and_prefix_aliases(const char *root)
{
    static const char *const names[] = {
        "extension/package.json",
        "extension/snippets/c.code-snippets",
    };
    static const char *const contents[] = {
        "{\n"
        "  \"publisher\": \"Acme\",\n"
        "  \"name\": \"jsonc-pack\",\n"
        "  \"displayName\": \"JSONC Pack\",\n"
        "  \"contributes\": {\n"
        "    \"snippets\": [\n"
        "      { \"language\": \"c\", \"path\": \"./snippets/c.code-snippets\" }\n"
        "    ]\n"
        "  }\n"
        "}\n",
        "\xEF\xBB\xBF{\n"
        "  // Line comment in VS Code JSONC snippet file\n"
        "  \"Guard\": {\n"
        "    /* Block comment */\n"
        "    \"prefix\": [\"hdr\", \"\", \"guard\", \"hdr\", \"incg\",],\n"
        "    \"body\": [\"#pragma once\",],\n"
        "    \"description\": \"Header guard\",\n"
        "  },\n"
        "}\n",
    };
    char vsix[PATH_MAX];
    test_path_join(vsix, sizeof(vsix), root, "jsonc.vsix");
    write_zip(vsix, names, contents, 2u);

    char store[PATH_MAX];
    test_path_join(store, sizeof(store), root, "jsonc-store");
    wsap_vsix_report report;
    assert(wsap_vsix_install_local(vsix, store, &report));
    assert(report.ok);
    assert(report.snippet_count == 3u);

    char store_file[PATH_MAX];
    test_path_join(store_file, sizeof(store_file), store, "installed.json");
    wsap_snippet_list list;
    char err[128] = { 0 };
    assert(wsap_snippets_load_file(store_file, &list, err, sizeof(err)));
    assert(list.count == 3u);
    bool seen_hdr = false, seen_guard = false, seen_incg = false;
    for (size_t i = 0u; i < list.count; i++) {
        if (strcmp(list.items[i].prefix, "hdr") == 0) seen_hdr = true;
        if (strcmp(list.items[i].prefix, "guard") == 0) seen_guard = true;
        if (strcmp(list.items[i].prefix, "incg") == 0) seen_incg = true;
    }
    assert(seen_hdr && seen_guard && seen_incg);
    wsap_snippet_list_free(&list);
}

#endif /* WSAP_HAS_LIBARCHIVE */

static void test_audit_edges(const char *root)
{
    assert(wsap_snippet_vscode_language(WSAP_LANG_C) != NULL);
    assert(wsap_snippet_vscode_language(WSAP_LANG_PLAIN) == NULL);
    wsap_snippet any = { .language = "*", .scope = "" };
    assert(wsap_snippet_matches_language(&any, WSAP_LANG_C));
    assert(!wsap_snippet_matches_language(NULL, WSAP_LANG_C));

    wsap_snippet_expansion exp = {0};
    char err[128] = {0};
    assert(!wsap_snippet_expand(NULL, NULL, NULL, &exp, err, sizeof(err)));
    assert(!wsap_snippet_expand("${1:a${2:b${3:c${4:d${5:e${6:f${7:g${8:h"
                                "${9:i${10:j${11:k${12:l${13:m${14:n${15:o"
                                "${16:p${17:q}}}}}}}}}}}}}}}}}",
                                NULL, NULL, &exp, err, sizeof(err)));
    assert(!wsap_snippet_expand("${10000:x}", NULL, NULL, &exp, err, sizeof(err)));
    assert(!wsap_snippet_expand("${1|a,b}", NULL, NULL, &exp, err, sizeof(err)));
    assert(wsap_snippet_expand("${1|a\\,b,c\\|d|}", NULL, NULL, &exp, err, sizeof(err)));
    wsap_snippet_expansion_free(&exp);

    wsap_snippet_context ctx = {
        .filename = "a.c",
        .filepath = "/dir/a.c",
        .directory = "/dir",
        .current_line = "hello",
    };
    assert(wsap_snippet_expand("$TM_DIRECTORY $TM_FILEPATH $TM_CURRENT_LINE ${FOO:def}",
                               NULL, &ctx, &exp, err, sizeof(err)));
    assert(strstr(exp.text, "/dir /dir/a.c hello def") != NULL);
    wsap_snippet_expansion_free(&exp);

    /* Embedded NUL in persisted snippet store must be rejected. */
    char bad_store[PATH_MAX];
    test_path_join(bad_store, sizeof(bad_store), root, "nul-store.json");
    test_write_string(
        bad_store,
        "{\"version\":1,\"snippets\":[{\"extension_id\":\"a\",\"language\":\"c\","
        "\"name\":\"n\\u0000x\",\"prefix\":\"p\",\"body\":\"b\"}]}");
    wsap_snippet_list list = {0};
    assert(!wsap_snippets_load_file(bad_store, &list, err, sizeof(err)));
    wsap_snippet_list_free(&list);

#ifdef WSAP_HAS_LIBARCHIVE
    /* Drive-prefix path, duplicate snippet entry, and invalid snippet JSON. */
    char vsix[PATH_MAX];
    test_path_join(vsix, sizeof(vsix), root, "edges.vsix");
    const char *names[] = {
        "extension/package.json",
        "extension/snippets/good.json",
        "extension/snippets/good.json",
        "extension/snippets/bad.json",
    };
    const char *contents[] = {
        "{\"publisher\":\"p\",\"name\":\"e\",\"contributes\":{\"snippets\":["
        "{\"language\":\"c\",\"path\":\"C:evil.json\"},"
        "{\"language\":\"c\",\"path\":\"snippets/good.json\"},"
        "{\"language\":\"c\",\"path\":\"snippets/bad.json\"},"
        "{\"language\":\"c\",\"path\":\"snippets/missing.json\"}"
        "]}}",
        "{\"Ok\":{\"prefix\":\"okp\",\"body\":\"ok()\"}}",
        "{\"Dup\":{\"prefix\":\"dupp\",\"body\":\"dup()\"}}",
        "{invalid",
    };
    write_zip(vsix, names, contents, 4u);
    char dest[PATH_MAX];
    test_path_join(dest, sizeof(dest), root, "edge-store");
    wsap_vsix_report report = {0};
    assert(wsap_vsix_install_local(vsix, dest, &report));
    assert(report.ok && report.snippet_count == 1u && report.diagnostic_count >= 2u);
#endif
}

int main(void)
{
    char root[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "snippets");
    test_env_isolate(root);

    test_missing_store(root);
    test_expansion();
    test_audit_edges(root);
#ifdef WSAP_HAS_LIBARCHIVE
    test_install_and_load(root);
    test_xdg_default_store(root);
    test_invalid_store_preserved(root);
    test_archive_entry_limit(root);
    test_store_limit_preserves_old_data(root);
    test_jsonc_and_prefix_aliases(root);
#else
    wsap_vsix_report report;
    assert(!wsap_vsix_install_local("missing.vsix", NULL, &report));
    assert(!report.ok);
    assert(report.diagnostic_count >= 1u);
    assert(strstr(report.summary, "libarchive") != NULL);
#endif

    test_temp_dir_remove(root);
    printf("ide snippets tests passed\n");
    return 0;
}
