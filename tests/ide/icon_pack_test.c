#define _XOPEN_SOURCE 700

#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "../test_tool.h"
#include <time.h>
#include <unistd.h>

#include "ide/icon_pack.h"
#include "ide/process/subprocess.h"
#include "../test_curl.h"

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 3, 4)))
#endif
static void fmt_path(char *buf, size_t cap, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, cap, fmt, ap);
    va_end(ap);
    assert(n >= 0 && (size_t)n < cap);
}

static void wait_install(wsap_icon_install_job *job,
                         bool *out_ok,
                         char *out_msg, size_t msg_cap,
                         char *out_theme, size_t theme_cap)
{
    assert(job != NULL);
    struct timespec nap = { .tv_sec = 0, .tv_nsec = 5 * 1000 * 1000 };
    for (int i = 0; i < 2000; i++) {
        bool done = false;
        assert(wsap_icon_pack_install_poll(job, &done, out_ok,
                                           out_msg, msg_cap,
                                           out_theme, theme_cap));
        if (done) {
            return;
        }
        nanosleep(&nap, NULL);
    }
    fprintf(stderr, "icon_pack_test: timed out waiting for install job\n");
    abort();
}

static void create_zip_from_dir(const char *cwd, const char *zip_path, const char *entry)
{
#ifdef _WIN32
    test_run_tool(cwd, (const char *const[]){"tar", "-caf", zip_path, entry, NULL});
#else
    test_run_tool(cwd, (const char *const[]){"zip", "-qr", zip_path, entry, NULL});
#endif
}

static void create_zip_slip_archive(const char *zip_path)
{
    /* Craft a minimal uncompressed ZIP containing a "../evil.txt" entry so
     * the test does not depend on zip stripping leading "../" segments. */
    static const char name[] = "../evil.txt";
    static const char data[] = "bad";
    uint16_t name_len = (uint16_t)(sizeof(name) - 1u);
    uint32_t data_len = (uint32_t)(sizeof(data) - 1u);
    /* CRC-32 of "bad". */
    uint32_t crc = 0x822b39fbu;

    FILE *f = fopen(zip_path, "wb");
    assert(f != NULL);

    uint8_t lfh[30] = {
        0x50, 0x4b, 0x03, 0x04,
        20, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        (uint8_t)(crc & 0xffu), (uint8_t)((crc >> 8) & 0xffu),
        (uint8_t)((crc >> 16) & 0xffu), (uint8_t)((crc >> 24) & 0xffu),
        (uint8_t)(data_len & 0xffu), 0, 0, 0,
        (uint8_t)(data_len & 0xffu), 0, 0, 0,
        (uint8_t)(name_len & 0xffu), 0, 0, 0
    };
    assert(fwrite(lfh, 1u, sizeof(lfh), f) == sizeof(lfh));
    assert(fwrite(name, 1u, name_len, f) == name_len);
    assert(fwrite(data, 1u, data_len, f) == data_len);

    uint32_t cd_off = (uint32_t)(sizeof(lfh) + name_len + data_len);
    uint8_t cdh[46] = {
        0x50, 0x4b, 0x01, 0x02,
        20, 0, 20, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        (uint8_t)(crc & 0xffu), (uint8_t)((crc >> 8) & 0xffu),
        (uint8_t)((crc >> 16) & 0xffu), (uint8_t)((crc >> 24) & 0xffu),
        (uint8_t)(data_len & 0xffu), 0, 0, 0,
        (uint8_t)(data_len & 0xffu), 0, 0, 0,
        (uint8_t)(name_len & 0xffu), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0
    };
    assert(fwrite(cdh, 1u, sizeof(cdh), f) == sizeof(cdh));
    assert(fwrite(name, 1u, name_len, f) == name_len);

    uint32_t cd_size = (uint32_t)(sizeof(cdh) + name_len);
    uint8_t eocd[22] = {
        0x50, 0x4b, 0x05, 0x06,
        0, 0, 0, 0,
        1, 0, 1, 0,
        (uint8_t)(cd_size & 0xffu), 0, 0, 0,
        (uint8_t)(cd_off & 0xffu), (uint8_t)((cd_off >> 8) & 0xffu),
        (uint8_t)((cd_off >> 16) & 0xffu), (uint8_t)((cd_off >> 24) & 0xffu),
        0, 0
    };
    assert(fwrite(eocd, 1u, sizeof(eocd), f) == sizeof(eocd));
    assert(fclose(f) == 0);
}

static void create_tar_gz_from_dir(const char *cwd, const char *tar_path, const char *entry)
{
    test_run_tool(cwd, (const char *const[]){"tar", "-czf", tar_path, entry, NULL});
}

static bool ends_with(const char *s, const char *suffix)
{
    assert(s != NULL);
    size_t slen = strlen(s);
    size_t suflen = strlen(suffix);
    return suflen <= slen && strcmp(s + (slen - suflen), suffix) == 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--emit")) {
        fputs("subproc-ok", stdout);
        return 0;
    }
    if (argc > 1 && getenv("WSAP_TEST_CURL_LOG")) {
        FILE *log = fopen(getenv("WSAP_TEST_CURL_LOG"), "a");
        assert(log);
        fprintf(log, "%s\n", argv[argc - 1]);
        fclose(log);
        return 1;
    }
    char root[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "icon-pack");
    test_env_isolate(root);

    char p[PATH_MAX];
    char home_dir[PATH_MAX];
    test_path_join(home_dir, sizeof(home_dir), root, "home");

    /* Escape target outside the VS Code pack directory. */
    fmt_path(p, sizeof(p), "%s/escape.svg", root);
    test_write_string(p, "<svg></svg>");

    /* Synthetic VS Code icon pack. */
    char vsc_dir[PATH_MAX];
    fmt_path(vsc_dir, sizeof(vsc_dir), "%s/vscode_pack", root);
    fmt_path(p, sizeof(p), "%s/svg", vsc_dir);
    test_mkdir_p(p);

    const char *vsc_svgs[] = {
        "file.svg", "file_light.svg", "folder.svg", "folder_open.svg",
        "makefile.svg", "ts.svg", "ts_light.svg", "dts.svg",
        "src.svg", "src_open.svg", "py.svg", "test_py.svg"
    };
    for (size_t i = 0u; i < sizeof(vsc_svgs) / sizeof(vsc_svgs[0]); i++) {
        fmt_path(p, sizeof(p), "%s/svg/%s", vsc_dir, vsc_svgs[i]);
        test_write_string(p, "<svg></svg>");
    }

    fmt_path(p, sizeof(p), "%s/package.json", vsc_dir);
    test_write_string(p,
               "{\n"
               "  \"name\": \"test-vscode-icons\",\n"
               "  \"contributes\": {\n"
               "    \"iconThemes\": [\n"
               "      { \"id\": \"test-icons\", \"label\": \"Test VS Code\", \"path\": \"./icons.json\" }\n"
               "    ]\n"
               "  }\n"
               "}\n");

    fmt_path(p, sizeof(p), "%s/icons.json", vsc_dir);
    test_write_string(p,
               "{\n"
               "  \"iconDefinitions\": {\n"
               "    \"_file\": { \"iconPath\": \"./svg/file.svg\" },\n"
               "    \"_file_light\": { \"iconPath\": \"./svg/file_light.svg\" },\n"
               "    \"_folder\": { \"iconPath\": \"./svg/folder.svg\" },\n"
               "    \"_folder_open\": { \"iconPath\": \"./svg/folder_open.svg\" },\n"
               "    \"_makefile\": { \"iconPath\": \"./svg/makefile.svg\" },\n"
               "    \"_ts\": { \"iconPath\": \"./svg/ts.svg\" },\n"
               "    \"_ts_light\": { \"iconPath\": \"./svg/ts_light.svg\" },\n"
               "    \"_dts\": { \"iconPath\": \"./svg/dts.svg\" },\n"
               "    \"_py\": { \"iconPath\": \"./svg/py.svg\" },\n"
               "    \"_test_py\": { \"iconPath\": \"./svg/test_py.svg\" },\n"
               "    \"_src\": { \"iconPath\": \"./svg/src.svg\" },\n"
               "    \"_src_open\": { \"iconPath\": \"./svg/src_open.svg\" },\n"
               "    \"_font_only\": { \"fontCharacter\": \"\\\\e001\" },\n"
               "    \"_escape\": { \"iconPath\": \"../escape.svg\" },\n"
               "    \"_abs\": { \"iconPath\": \"/etc/passwd\" }\n"
               "  },\n"
               "  \"file\": \"_file\",\n"
               "  \"folder\": \"_folder\",\n"
               "  \"folderExpanded\": \"_folder_open\",\n"
               "  \"fileNames\": {\n"
               "    \"Makefile\": \"_makefile\",\n"
               "    \"evil.txt\": \"_escape\",\n"
               "    \"abs.txt\": \"_abs\",\n"
               "    \"font.txt\": \"_font_only\"\n"
               "  },\n"
               "  \"fileExtensions\": {\n"
               "    \"ts\": \"_ts\",\n"
               "    \"d.ts\": \"_dts\",\n"
               "    \"py\": \"_py\",\n"
               "    \"test.py\": \"_test_py\"\n"
               "  },\n"
               "  \"folderNames\": { \"src\": \"_src\" },\n"
               "  \"folderNamesExpanded\": { \"src\": \"_src_open\" },\n"
               "  \"light\": {\n"
               "    \"file\": \"_file_light\",\n"
               "    \"fileExtensions\": { \"ts\": \"_ts_light\" }\n"
               "  }\n"
               "}\n");

    /* Verify VS Code loading (dark mode + directory auto-detect). */
    wsap_icon_pack *vsc_dark = wsap_icon_pack_load(vsc_dir, true);
    assert(vsc_dark != NULL);
    assert(strcmp(wsap_icon_pack_name(vsc_dark), "Test VS Code") == 0);
    assert(ends_with(wsap_icon_pack_resolve_file(vsc_dark, "a/b/Makefile"), "/svg/makefile.svg"));
    assert(ends_with(wsap_icon_pack_resolve_file(vsc_dark, "a/b/makefile"), "/svg/makefile.svg"));
    assert(ends_with(wsap_icon_pack_resolve_file(vsc_dark, "types/INDEX.D.TS"), "/svg/dts.svg"));
    assert(ends_with(wsap_icon_pack_resolve_file(vsc_dark, "src/app.ts"), "/svg/ts.svg"));
    assert(ends_with(wsap_icon_pack_resolve_file(vsc_dark, "tests/app.test.py"), "/svg/test_py.svg"));
    assert(ends_with(wsap_icon_pack_resolve_file(vsc_dark, "tests/app.py"), "/svg/py.svg"));
    /* Malicious, absolute, and font-only definitions must be rejected and fall back to default. */
    assert(ends_with(wsap_icon_pack_resolve_file(vsc_dark, "evil.txt"), "/svg/file.svg"));
    assert(ends_with(wsap_icon_pack_resolve_file(vsc_dark, "abs.txt"), "/svg/file.svg"));
    assert(ends_with(wsap_icon_pack_resolve_file(vsc_dark, "font.txt"), "/svg/file.svg"));
    assert(ends_with(wsap_icon_pack_resolve_file(vsc_dark, "unknown.xyz"), "/svg/file.svg"));
    assert(ends_with(wsap_icon_pack_resolve_folder(vsc_dark, "src", false), "/svg/src.svg"));
    assert(ends_with(wsap_icon_pack_resolve_folder(vsc_dark, "SRC", true), "/svg/src_open.svg"));
    assert(ends_with(wsap_icon_pack_resolve_folder(vsc_dark, "other", false), "/svg/folder.svg"));
    assert(ends_with(wsap_icon_pack_resolve_folder(vsc_dark, "other", true), "/svg/folder_open.svg"));
    wsap_icon_pack_destroy(vsc_dark);

    /* Verify VS Code light mode overrides. */
    char vsc_json[PATH_MAX];
    fmt_path(vsc_json, sizeof(vsc_json), "%s/icons.json", vsc_dir);
    wsap_icon_pack *vsc_light = wsap_icon_pack_load(vsc_json, false);
    assert(vsc_light != NULL);
    assert(ends_with(wsap_icon_pack_resolve_file(vsc_light, "main.ts"), "/svg/ts_light.svg"));
    assert(ends_with(wsap_icon_pack_resolve_file(vsc_light, "unknown.xyz"), "/svg/file_light.svg"));
    wsap_icon_pack_destroy(vsc_light);

    /* Synthetic Zed icon pack. */
    char zed_dir[PATH_MAX];
    fmt_path(zed_dir, sizeof(zed_dir), "%s/zed_pack", root);
    fmt_path(p, sizeof(p), "%s/icon_themes", zed_dir);
    test_mkdir_p(p);
    fmt_path(p, sizeof(p), "%s/icons", zed_dir);
    test_mkdir_p(p);
    const char *zed_svgs[] = {
        "dark_default.svg", "light_default.svg", "rust.svg", "rust_light.svg",
        "cargo.svg", "folder.svg", "folder_open.svg", "src.svg", "src_open.svg"
    };
    for (size_t i = 0u; i < sizeof(zed_svgs) / sizeof(zed_svgs[0]); i++) {
        fmt_path(p, sizeof(p), "%s/icons/%s", zed_dir, zed_svgs[i]);
        test_write_string(p, "<svg></svg>");
    }
    fmt_path(p, sizeof(p), "%s/icon_themes/test.json", zed_dir);
    test_write_string(p,
               "{\n"
               "  \"name\": \"Test Zed Icons\",\n"
               "  \"themes\": [\n"
               "    {\n"
               "      \"name\": \"Test Zed Dark\",\n"
               "      \"appearance\": \"dark\",\n"
               "      \"directory_icons\": {\n"
               "        \"collapsed\": \"./icons/folder.svg\",\n"
               "        \"expanded\": \"./icons/folder_open.svg\"\n"
               "      },\n"
               "      \"named_directory_icons\": {\n"
               "        \"src\": {\n"
               "          \"collapsed\": \"./icons/src.svg\",\n"
               "          \"expanded\": \"./icons/src_open.svg\"\n"
               "        }\n"
               "      },\n"
               "      \"file_stems\": { \"Cargo.toml\": \"cargo\" },\n"
               "      \"file_suffixes\": { \"rs\": \"rust\" },\n"
               "      \"file_icons\": {\n"
               "        \"default\": { \"path\": \"./icons/dark_default.svg\" },\n"
               "        \"rust\": { \"path\": \"./icons/rust.svg\" },\n"
               "        \"cargo\": { \"path\": \"./icons/cargo.svg\" }\n"
               "      }\n"
               "    },\n"
               "    {\n"
               "      \"name\": \"Test Zed Light\",\n"
               "      \"appearance\": \"light\",\n"
               "      \"directory_icons\": {\n"
               "        \"collapsed\": \"./icons/folder.svg\",\n"
               "        \"expanded\": \"./icons/folder_open.svg\"\n"
               "      },\n"
               "      \"file_suffixes\": { \"rs\": \"rust\" },\n"
               "      \"file_icons\": {\n"
               "        \"default\": { \"path\": \"./icons/light_default.svg\" },\n"
               "        \"rust\": { \"path\": \"./icons/rust_light.svg\" }\n"
               "      }\n"
               "    }\n"
               "  ]\n"
               "}\n");

    wsap_icon_pack *zed_dark = wsap_icon_pack_load(zed_dir, true);
    assert(zed_dark != NULL);
    assert(strcmp(wsap_icon_pack_name(zed_dark), "Test Zed Icons") == 0);
    assert(ends_with(wsap_icon_pack_resolve_file(zed_dark, "Cargo.toml"), "/icons/cargo.svg"));
    assert(ends_with(wsap_icon_pack_resolve_file(zed_dark, "src/lib.rs"), "/icons/rust.svg"));
    assert(ends_with(wsap_icon_pack_resolve_file(zed_dark, "notes.txt"), "/icons/dark_default.svg"));
    assert(ends_with(wsap_icon_pack_resolve_folder(zed_dark, "src", false), "/icons/src.svg"));
    assert(ends_with(wsap_icon_pack_resolve_folder(zed_dark, "src", true), "/icons/src_open.svg"));
    assert(ends_with(wsap_icon_pack_resolve_folder(zed_dark, "docs", false), "/icons/folder.svg"));
    assert(ends_with(wsap_icon_pack_resolve_folder(zed_dark, "docs", true), "/icons/folder_open.svg"));
    wsap_icon_pack_destroy(zed_dark);

    wsap_icon_pack *zed_light = wsap_icon_pack_load(zed_dir, false);
    assert(zed_light != NULL);
    assert(ends_with(wsap_icon_pack_resolve_file(zed_light, "src/lib.rs"), "/icons/rust_light.svg"));
    assert(ends_with(wsap_icon_pack_resolve_file(zed_light, "notes.txt"), "/icons/light_default.svg"));
    wsap_icon_pack_destroy(zed_light);

    /* Async install from local directory. */
    char *packs_dir = wsap_icon_packs_dir();
    assert(packs_dir != NULL);
    char msg[512];
    char installed_theme[PATH_MAX];
    bool ok = false;

    wsap_icon_install_job *dir_job = wsap_icon_pack_install_async(vsc_dir, packs_dir);
    wait_install(dir_job, &ok, msg, sizeof(msg), installed_theme, sizeof(installed_theme));
    assert(ok);
    assert(installed_theme[0] != '\0');
    wsap_icon_pack_install_destroy(dir_job);

    /* Discovery finds installed pack. */
    wsap_icon_pack_info *infos = NULL;
    size_t count = wsap_icon_pack_discover(&infos);
    assert(count == 1u);
    assert(strcmp(infos[0].source, "Installed") == 0);
    assert(strcmp(infos[0].name, "Test VS Code") == 0);
    assert(strcmp(infos[0].id, "vscode_pack") == 0);
    assert(!infos[0].is_zed);
    wsap_icon_pack_info_free(infos, count);

    /* Remove rejects unsafe IDs and deletes valid ID. */
    assert(!wsap_icon_pack_remove("../escape"));
    assert(!wsap_icon_pack_remove(".hidden"));
    assert(!wsap_icon_pack_remove("a/b"));
    assert(wsap_icon_pack_remove("vscode_pack"));
    assert(!wsap_icon_pack_remove("vscode_pack"));

    /* Async install from local zip containing a valid Zed extension. */
    char zip_path[PATH_MAX];
    fmt_path(zip_path, sizeof(zip_path), "%s/good_zed.zip", root);
    create_zip_from_dir(zed_dir, zip_path, ".");
    wsap_icon_install_job *zip_job = wsap_icon_pack_install_async(zip_path, packs_dir);
    wait_install(zip_job, &ok, msg, sizeof(msg), installed_theme, sizeof(installed_theme));
    if (!ok) fprintf(stderr, "Local icon archive failed: %s\n", msg);
    assert(ok);
    assert(ends_with(installed_theme, "/icon_themes/test.json"));
    wsap_icon_pack_install_destroy(zip_job);
    assert(wsap_icon_pack_remove("good_zed"));

    /* Async install rejects Zip-Slip archive. */
    char evil_zip[PATH_MAX];
    fmt_path(evil_zip, sizeof(evil_zip), "%s/evil.zip", root);
    create_zip_slip_archive(evil_zip);
    wsap_icon_install_job *evil_job = wsap_icon_pack_install_async(evil_zip, packs_dir);
    wait_install(evil_job, &ok, msg, sizeof(msg), installed_theme, sizeof(installed_theme));
    assert(!ok);
    assert(strstr(msg, "unsafe") != NULL || strstr(msg, "Archive") != NULL);
    wsap_icon_pack_install_destroy(evil_job);
    char escaped_file[PATH_MAX];
    fmt_path(escaped_file, sizeof(escaped_file), "%s/evil.txt", root);
    struct stat st;
    assert(lstat(escaped_file, &st) != 0);

    /* Async install from local tar.gz with a single top-level directory. */
    char tgz_path[PATH_MAX];
    fmt_path(tgz_path, sizeof(tgz_path), "%s/packed_vscode.tar.gz", root);
    create_tar_gz_from_dir(root, tgz_path, "vscode_pack");
    wsap_icon_install_job *tgz_job = wsap_icon_pack_install_async(tgz_path, packs_dir);
    wait_install(tgz_job, &ok, msg, sizeof(msg), installed_theme, sizeof(installed_theme));
    assert(ok);
    assert(ends_with(installed_theme, "/packed_vscode/icons.json"));
    wsap_icon_pack_install_destroy(tgz_job);
    assert(wsap_icon_pack_remove("packed_vscode"));

    /* A lone regular file is not a directory to unwrap. */
    create_tar_gz_from_dir(root, tgz_path, "escape.svg");
    tgz_job = wsap_icon_pack_install_async(tgz_path, packs_dir);
    wait_install(tgz_job, &ok, msg, sizeof(msg), installed_theme, sizeof(installed_theme));
    assert(!ok && strstr(msg, "No valid") != NULL);
    wsap_icon_pack_install_destroy(tgz_job);

    /* A missing archive is not a GitHub or Open VSX ID. Trap every curl call. */
    char calls[PATH_MAX];
    test_path_join(calls, sizeof(calls), root, "curl.log");
    char *original_path = strdup(getenv("PATH"));
    assert(original_path && !setenv("WSAP_TEST_CURL_LOG", calls, 1));
    test_install_curl(root, argv[0]);
    const char *missing[] = { "missing.vsix", "icons/missing.VSIX", "missing.zip" };
    for (size_t i = 0; i < sizeof(missing) / sizeof(missing[0]); ++i) {
        wsap_icon_install_job *job = wsap_icon_pack_install_async(missing[i], packs_dir);
        wait_install(job, &ok, msg, sizeof(msg), installed_theme, sizeof(installed_theme));
        assert(!ok && strstr(msg, "Local path") != NULL);
        wsap_icon_pack_install_destroy(job);
    }
    assert(access(calls, F_OK) != 0 && errno == ENOENT);
    wsap_icon_install_job *remote = wsap_icon_pack_install_async("example.icons", packs_dir);
    wait_install(remote, &ok, msg, sizeof(msg), installed_theme, sizeof(installed_theme));
    wsap_icon_pack_install_destroy(remote);
    assert(!ok && strstr(msg, "Open VSX") != NULL);
    FILE *requests = fopen(calls, "r");
    assert(requests && fgets(msg, sizeof(msg), requests));
    assert(strcmp(msg, "https://open-vsx.org/api/example/icons/latest\n") == 0);
    assert(fgetc(requests) == EOF);
    fclose(requests);
    assert(setenv("PATH", original_path, 1) == 0);
    free(original_path);
    assert(!unsetenv("WSAP_TEST_CURL_LOG"));

    /* Specifier validation rejects insecure URLs and traversal IDs without network calls. */
    const char *bad_specs[] = {
        "http://example.com/icons.zip",
        "bad..owner/repo",
        "owner/repo;evil",
        "bad..pub.ext",
        "   "
    };
    for (size_t i = 0u; i < sizeof(bad_specs) / sizeof(bad_specs[0]); i++) {
        wsap_icon_install_job *bad = wsap_icon_pack_install_async(bad_specs[i], packs_dir);
        wait_install(bad, &ok, msg, sizeof(msg), installed_theme, sizeof(installed_theme));
        assert(!ok);
        wsap_icon_pack_install_destroy(bad);
    }

    /* VS Code pack with themes/ subdir may reference ../icons/ inside pack root,
     * while ../../escape.svg must still be rejected. */
    char nested_vsc[PATH_MAX];
    fmt_path(nested_vsc, sizeof(nested_vsc), "%s/nested_vsc", root);
    fmt_path(p, sizeof(p), "%s/themes", nested_vsc);
    test_mkdir_p(p);
    fmt_path(p, sizeof(p), "%s/icons", nested_vsc);
    test_mkdir_p(p);
    fmt_path(p, sizeof(p), "%s/icons/ok.svg", nested_vsc);
    test_write_string(p, "<svg></svg>");
    fmt_path(p, sizeof(p), "%s/package.json", nested_vsc);
    test_write_string(p,
               "{\"name\":\"nested\",\"contributes\":{\"iconThemes\":["
               "{\"label\":\"Nested Icons\",\"path\":\"./themes/icons.json\"}]}}");
    fmt_path(p, sizeof(p), "%s/themes/icons.json", nested_vsc);
    test_write_string(p,
               "{\"iconDefinitions\":{"
               "\"_ok\":{\"iconPath\":\"../icons/ok.svg\"},"
               "\"_bad\":{\"iconPath\":\"../../escape.svg\"}},"
               "\"fileExtensions\":{\"ok\":\"_ok\",\"bad\":\"_bad\"}}");
    wsap_icon_pack *nested = wsap_icon_pack_load(nested_vsc, true);
    assert(nested != NULL);
    assert(ends_with(wsap_icon_pack_resolve_file(nested, "a.ok"), "/icons/ok.svg"));
    assert(wsap_icon_pack_resolve_file(nested, "a.bad") == NULL);
    wsap_icon_pack_destroy(nested);

    /* Discovery finds VS Code, Zed (skipping non-icon extensions), and deduplicates. */
    char vsc_ext[PATH_MAX];
    fmt_path(vsc_ext, sizeof(vsc_ext), "%s/.vscode/extensions/pub.nested-1.0.0", home_dir);
    test_mkdir_p(vsc_ext);
    fmt_path(p, sizeof(p), "%s/package.json", vsc_ext);
    test_write_string(p,
               "{\"name\":\"nested\",\"contributes\":{\"iconThemes\":["
               "{\"label\":\"Home VS Code\",\"path\":\"./t.json\"}]}}");
    fmt_path(p, sizeof(p), "%s/t.json", vsc_ext);
    test_write_string(p, "{\"iconDefinitions\":{}}");

    char zed_ext[PATH_MAX];
    fmt_path(zed_ext, sizeof(zed_ext), "%s/.local/share/zed/extensions/installed/my-zed", home_dir);
    fmt_path(p, sizeof(p), "%s/icon_themes", zed_ext);
    test_mkdir_p(p);
    fmt_path(p, sizeof(p), "%s/icon_themes/z.json", zed_ext);
    test_write_string(p, "{\"name\":\"Home Zed\",\"themes\":[{\"name\":\"Z\",\"appearance\":\"dark\"}]}");
    fmt_path(p, sizeof(p), "%s/icon_themes/not_a_theme.json", zed_ext);
    test_write_string(p, "{\"foo\":123}");

    char zed_non_icon[PATH_MAX];
    fmt_path(zed_non_icon, sizeof(zed_non_icon),
             "%s/.local/share/zed/extensions/installed/plain-ext", home_dir);
    test_mkdir_p(zed_non_icon);

    size_t dcount = wsap_icon_pack_discover(&infos);
    assert(dcount == 2u);
    assert(strcmp(infos[0].source, "VS Code") == 0);
    assert(strcmp(infos[0].name, "Home VS Code") == 0);
    assert(!infos[0].is_zed);
    assert(strcmp(infos[1].source, "Zed") == 0);
    assert(strcmp(infos[1].name, "Home Zed") == 0);
    assert(infos[1].is_zed);
    wsap_icon_pack_info_free(infos, dcount);

    /* Large pack (2,200 extension entries) lookup check. */
    char big_dir[PATH_MAX];
    fmt_path(big_dir, sizeof(big_dir), "%s/big_pack", root);
    test_mkdir_p(big_dir);
    fmt_path(p, sizeof(p), "%s/item.svg", big_dir);
    test_write_string(p, "<svg></svg>");
    fmt_path(p, sizeof(p), "%s/big.json", big_dir);
    FILE *bf = fopen(p, "wb");
    assert(bf != NULL);
    fputs("{\"iconDefinitions\":{\"_i\":{\"iconPath\":\"./item.svg\"}},\"fileExtensions\":{", bf);
    for (int i = 0; i < 2200; i++) {
        fprintf(bf, "%s\"e%d\":\"_i\"", i == 0 ? "" : ",", i);
    }
    fputs("}}", bf);
    assert(fclose(bf) == 0);
    wsap_icon_pack *big = wsap_icon_pack_load(p, true);
    assert(big != NULL);
    assert(ends_with(wsap_icon_pack_resolve_file(big, "x.e0"), "/big_pack/item.svg"));
    assert(ends_with(wsap_icon_pack_resolve_file(big, "x.E2199"), "/big_pack/item.svg"));
    assert(wsap_icon_pack_resolve_file(big, "x.missing") == NULL);
    wsap_icon_pack_destroy(big);

    /* Subprocess regression checks: invalid args, SIZE_MAX cap, and closed stdio FDs
     * where pipe_fds[1] lands directly on STDOUT_FILENO. */
    {
        char *out = NULL;
        size_t out_len = 0u;
        int exit_code = -1;
        assert(!wsap_run_cmd(NULL, &out, &out_len, 1024u, &exit_code));

        char *const ok_argv[] = { argv[0], "--emit", NULL };
        assert(wsap_run_cmd(ok_argv, &out, &out_len, SIZE_MAX, &exit_code));
        assert(exit_code == 0 && out != NULL && out_len == 10u && strcmp(out, "subproc-ok") == 0);
        free(out);

        /* Output reaching max_bytes must fail cleanly without leaking buffer. */
        out = NULL;
        out_len = 0u;
        assert(!wsap_run_cmd(ok_argv, &out, &out_len, 4u, &exit_code));
        assert(out == NULL && out_len == 0u);

#ifndef _WIN32
        /* Close STDIN and STDOUT temporarily so the child pipe gets FD 0 and FD 1. */
        fflush(stdout);
        int saved_in = fcntl(STDIN_FILENO, F_DUPFD_CLOEXEC, 3);
        int saved_out = fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 3);
        assert(saved_in >= 3 && saved_out >= 3);
        assert(close(STDIN_FILENO) == 0);
        assert(close(STDOUT_FILENO) == 0);
        out = NULL;
        out_len = 0u;
        exit_code = -1;
        bool fd_ok = wsap_run_cmd(ok_argv, &out, &out_len, 1024u, &exit_code);
        assert(dup2(saved_in, STDIN_FILENO) == STDIN_FILENO);
        assert(dup2(saved_out, STDOUT_FILENO) == STDOUT_FILENO);
        close(saved_in);
        close(saved_out);
        assert(fd_ok && exit_code == 0 && out != NULL &&
               out_len == 10u && strcmp(out, "subproc-ok") == 0);
        free(out);
#endif
    }

    /* Edge coverage: NULL guards, leading-'-' archive filenames, invalid JSON, Zed discovery. */
    assert(!wsap_icon_pack_install_poll(NULL, NULL, NULL, NULL, 0u, NULL, 0u));
    assert(wsap_icon_pack_install_async(NULL, NULL) == NULL);
    assert(!wsap_icon_pack_remove(NULL));
    assert(!wsap_icon_pack_remove(""));
    assert(!wsap_icon_pack_remove("../escape"));
    assert(wsap_icon_pack_load(NULL, true) == NULL);

    char edge_dir[PATH_MAX], pack_src[PATH_MAX], pack_dest[PATH_MAX], bad_json[PATH_MAX];
    test_path_join(edge_dir, sizeof(edge_dir), root, "icon_edges");
    test_path_join(pack_src, sizeof(pack_src), edge_dir, "src");
    test_path_join(pack_dest, sizeof(pack_dest), edge_dir, "dest");
    test_mkdir_p(pack_src);
    test_mkdir_p(pack_dest);
    test_path_join(bad_json, sizeof(bad_json), edge_dir, "bad.json");
    test_write_string(bad_json, "{not valid");
    assert(wsap_icon_pack_load(bad_json, true) == NULL);
    test_write_string(bad_json, "[1,2,3]");
    assert(wsap_icon_pack_load(bad_json, true) == NULL);

    char theme_file[PATH_MAX], icon_file[PATH_MAX];
    test_path_join(theme_file, sizeof(theme_file), pack_src, "icon-theme.json");
    test_path_join(icon_file, sizeof(icon_file), pack_src, "file.svg");
    test_write_string(icon_file, "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"16\" height=\"16\"/>");
    test_write_string(
        theme_file,
        "{\"iconDefinitions\":{\"f\":{\"iconPath\":\"./file.svg\"}},"
        "\"file\":\"f\",\"languageIds\":{\"c\":\"f\"},\"fileExtensions\":{\"h\":\"f\"}}");
    char pkg_file[PATH_MAX];
    test_path_join(pkg_file, sizeof(pkg_file), pack_src, "package.json");
    test_write_string(
        pkg_file,
        "{\"name\":\"dash-pack\",\"displayName\":\"Dash Pack\","
        "\"contributes\":{\"iconThemes\":[{\"id\":\"d\",\"label\":\"Dash Pack\",\"path\":\"./icon-theme.json\"}]}}");

#ifndef _WIN32
    char dash_zip[PATH_MAX], dash_tar[PATH_MAX];
    test_path_join(dash_zip, sizeof(dash_zip), edge_dir, "-pack.zip");
    test_path_join(dash_tar, sizeof(dash_tar), edge_dir, "-pack.tar.gz");
    create_zip_from_dir(pack_src, dash_zip, ".");
    create_tar_gz_from_dir(pack_src, dash_tar, ".");

    char saved_cwd[PATH_MAX];
    assert(getcwd(saved_cwd, sizeof(saved_cwd)) != NULL);
    assert(chdir(edge_dir) == 0);
    const char *dash_specs[2] = { "-pack.zip", "-pack.tar.gz" };
    for (int i = 0; i < 2; i++) {
        wsap_icon_install_job *j = wsap_icon_pack_install_async(dash_specs[i], pack_dest);
        assert(j != NULL);
        bool done = false, ok = false;
        char msg[256] = {0}, out_theme[PATH_MAX] = {0};
        for (int t = 0; t < 200 && !done; t++) {
            assert(wsap_icon_pack_install_poll(j, &done, &ok, msg, sizeof(msg),
                                               out_theme, sizeof(out_theme)));
            if (!done) {
                struct timespec ts = { 0, 10000000 };
                nanosleep(&ts, NULL);
            }
        }
        wsap_icon_pack_install_destroy(j);
        assert(done && ok && out_theme[0]);
    }
    assert(chdir(saved_cwd) == 0);

    /* XDG_DATA_HOME Zed pack discovery. */
    char edge_zed_dir[PATH_MAX], edge_zed_theme[PATH_MAX];
    test_path_join(edge_zed_dir, sizeof(edge_zed_dir), root, "data/zed/extensions/installed/my-zed/icon_themes");
    test_mkdir_p(edge_zed_dir);
    test_path_join(edge_zed_theme, sizeof(edge_zed_theme), edge_zed_dir, "icons.json");
    test_write_string(
        edge_zed_theme,
        "{\"name\":\"My Zed\",\"themes\":[{\"name\":\"My Zed\",\"appearance\":\"dark\","
        "\"directory_icons\":{},\"file_stems\":{},\"file_suffixes\":{}}]}");
    wsap_icon_pack_info *edge_infos = NULL;
    size_t n_infos = wsap_icon_pack_discover(&edge_infos);
    bool saw_zed = false;
    for (size_t i = 0; i < n_infos; i++) {
        if (edge_infos[i].is_zed && edge_infos[i].name && strcmp(edge_infos[i].name, "My Zed") == 0) {
            saw_zed = true;
        }
    }
    wsap_icon_pack_info_free(edge_infos, n_infos);
    assert(saw_zed);
#endif

    free(packs_dir);
    test_temp_dir_remove(root);
    printf("icon_pack_test: ok\n");
    return 0;
}
