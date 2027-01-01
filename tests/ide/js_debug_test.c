#define _XOPEN_SOURCE 700
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "ide/debug/js.h"
#include "platform/process.h"
#include "platform/program.h"
#include "../test_support.h"

#include <assert.h>
#include <dirent.h>
#include <time.h>

#ifndef _WIN32
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

static void test_profile(void)
{
    char *first = wsap_js_debug_profile("/a", "pwa-chrome"), *same = wsap_js_debug_profile("/a", "pwa-chrome");
    char *other = wsap_js_debug_profile("/b", "pwa-chrome"), *edge = wsap_js_debug_profile("/a", "pwa-msedge");
    assert(first && same && other && edge);
    assert(!strcmp(first, same) && strcmp(first, other) && strcmp(first, edge));
    free(edge);
    free(other);
    free(same);
    free(first);
}

static void test_checksum(void)
{
    static const struct { const char *text, *sum; } cases[] = {
        {"", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
        {"abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
        {"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
         "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"},
    };
    char sum[65];
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); i++) {
        wsap_sha256(cases[i].text, strlen(cases[i].text), sum);
        assert(!strcmp(sum, cases[i].sum));
    }
    enum { MILLION = 1000000 };
    char *many = malloc(MILLION);
    assert(many);
    memset(many, 'a', MILLION);
    wsap_sha256(many, MILLION, sum);
    assert(!strcmp(sum, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"));
    free(many);
}

#ifndef _WIN32
static int listen_locally(int port)
{
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port),
                                  .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    assert(fd >= 0 && !bind(fd, (struct sockaddr *)&address, sizeof(address)) && !listen(fd, 1));
    return fd;
}

static void test_inspector(void)
{
    /* Another program must not receive the signal, which would end it. */
    struct wsap_node_inspector inspector;
    char path[PATH_MAX];
    assert(wsap_process_program(getpid(), path, sizeof(path)) && strstr(path, "js_debug_test"));
    assert(!wsap_node_process(getpid()) && !wsap_node_open_inspector(&inspector, getpid()));
    assert(!wsap_node_open_inspector(NULL, getpid()));
    assert(!wsap_node_open_inspector(&inspector, 0));
    assert(!wsap_node_open_inspector(&inspector, -1));
    assert(!wsap_node_inspector_port(NULL));
    assert(!wsap_node_environment(NULL));

    int known = wsap_free_loopback_port();
    int first = listen_locally(known);
    inspector = (struct wsap_node_inspector){.pid = getpid()};
    inspector.count = wsap_process_ports(getpid(), inspector.ports, 32);
    assert(inspector.count == 1 && inspector.ports[0] == known && !wsap_node_inspector_port(&inspector));
    int port = wsap_free_loopback_port();
    int second = listen_locally(port);
    assert(port != known && wsap_node_inspector_port(&inspector) == port);
    close(second);
    close(first);
}

static void put_script(const char *root, const char *name, const char *text)
{
    char path[PATH_MAX];
    test_path_join(path, sizeof(path), root, name);
    char *slash = strrchr(path, '/');
    *slash = '\0';
    test_mkdir_p(path);
    *slash = '/';
    test_write_string(path, text);
    assert(!chmod(path, 0755));
}

static void test_node_lookup(const char *root)
{
    char home[PATH_MAX], expected[PATH_MAX], entry[2 * PATH_MAX];
    test_path_join(home, sizeof(home), root, "home");
    put_script(root, "home/.nvm/versions/node/v9.11.2/bin/node", "#!/bin/sh\n");
    put_script(root, "home/.nvm/versions/node/v24.3.0/bin/node", "#!/bin/sh\n");
    put_script(root, "home/.nvm/versions/node/v24.12.1/bin/node", "#!/bin/sh\n");
    put_script(root, "home/.nvm/versions/node/v999999999.0.0/bin/node", "#!/bin/sh\n");
    put_script(root, "home/.nvm/versions/node/v25.0.0/README", "");
    put_script(root, "bin/node", "#!/bin/sh\n");
    char *path = strdup(getenv("PATH")), *old_home = strdup(getenv("HOME")), *nvm = getenv("NVM_DIR");
    nvm = nvm ? strdup(nvm) : NULL;
    unsetenv("NVM_DIR");
    assert(path && old_home && !setenv("HOME", home, 1) && !setenv("PATH", "/nothing", 1));
    char *node = wsap_node_program();
    test_path_join(expected, sizeof(expected), home, ".nvm/versions/node/v24.12.1/bin/node");
    assert(node && !strcmp(node, expected));
    char *variable = wsap_node_environment(node);
    snprintf(entry, sizeof(entry), "PATH=%s/.nvm/versions/node/v24.12.1/bin:/nothing", home);
    assert(variable && !strcmp(variable, entry));
    free(variable);
    free(node);

    /* The program in PATH has priority, and its folder needs no other entry. */
    snprintf(entry, sizeof(entry), "/nothing:%s/bin", root);
    assert(!setenv("PATH", entry, 1));
    node = wsap_node_program();
    test_path_join(expected, sizeof(expected), root, "bin/node");
    assert(node && !strcmp(node, expected) && !wsap_node_environment(node));
    free(node);
    assert(!setenv("PATH", path, 1) && !setenv("HOME", old_home, 1));
    if (nvm) setenv("NVM_DIR", nvm, 1);
    free(nvm);
    free(old_home);
    free(path);
}

static size_t entries(const char *path)
{
    DIR *stream = opendir(path);
    size_t count = 0;
    while (stream && readdir(stream)) count++;
    if (stream) closedir(stream);
    return count > 2 ? count - 2 : 0;
}

static enum wsap_install_state finish(struct wsap_install *install, const char **error)
{
    enum wsap_install_state state = WSAP_INSTALL_RUNNING;
    for (int i = 0; (state = wsap_install_poll(install, error)) == WSAP_INSTALL_RUNNING; i++) {
        assert(i < 8000);
        nanosleep(&(struct timespec){0, 1000000L}, NULL);
    }
    return state;
}

/* Installs a small archive that a stand-in for curl writes. */
static void test_install(const char *root)
{
    char command[4 * PATH_MAX], path[2 * PATH_MAX], target[PATH_MAX], data[PATH_MAX], sum[65];
    put_script(root, "source/tool/src/server.js", "// server\n");
    snprintf(command, sizeof(command), "cd '%s/source' && tar -czf ../tool.tar.gz tool", root);
    assert(!system(command));
    test_path_join(path, sizeof(path), root, "tool.tar.gz");
    FILE *file = fopen(path, "rb");
    static char archive[65536];
    size_t size = file ? fread(archive, 1, sizeof(archive), file) : 0;
    assert(size && size < sizeof(archive) && !fclose(file));
    wsap_sha256(archive, size, sum);

    put_script(root, "tools/curl",
               "#!/bin/sh\n"
               "for url; do :; done\n"
               "case $url in\n"
               "https://example.com/tool) cat \"$WSAP_TEST_ARCHIVE\" ;;\n"
               "https://example.com/empty) : ;;\n"
               "https://example.com/slow) echo part; exec sleep 60 ;;\n"
               "*) exit 22 ;;\n"
               "esac\n");
    char *old = strdup(getenv("PATH"));
    assert(old && !setenv("WSAP_TEST_ARCHIVE", path, 1));
    snprintf(path, sizeof(path), "%s/tools:%s", root, old);
    assert(!setenv("PATH", path, 1));
    test_path_join(data, sizeof(data), root, "data/adapters");
    test_path_join(target, sizeof(target), data, "tool-1");
    const char *error;

    assert(!wsap_install_start(NULL, sum, "tool", target));
    const char *null_err = NULL;
    assert(wsap_install_poll(NULL, &null_err) == WSAP_INSTALL_FAILED);
    struct wsap_install *install = wsap_install_start("https://example.com/missing", sum, "tool", target);
    assert(install && finish(install, &error) == WSAP_INSTALL_FAILED && strstr(error, "download failed"));
    assert(wsap_install_poll(install, &error) == WSAP_INSTALL_FAILED && error);
    wsap_install_free(install);
    /* Even a matching checksum must not send an empty download to the staging directory. */
    install = wsap_install_start("https://example.com/empty",
                                 "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
                                 "tool", target);
    assert(install && finish(install, &error) == WSAP_INSTALL_FAILED && strstr(error, "unpack"));
    assert(!entries(data));
    wsap_install_free(install);
    char wrong[65];
    memcpy(wrong, sum, sizeof(wrong));
    wrong[0] = sum[0] == '0' ? '1' : '0';
    install = wsap_install_start("https://example.com/tool", wrong, "tool", target);
    assert(install && finish(install, &error) == WSAP_INSTALL_FAILED && strstr(error, "damaged"));
    wsap_install_free(install);
    install = wsap_install_start("https://example.com/tool", sum, "other", target);
    assert(install && finish(install, &error) == WSAP_INSTALL_FAILED && strstr(error, "data folder"));
    wsap_install_free(install);
    install = wsap_install_start("https://example.com/slow", sum, "tool", target);
    assert(install && wsap_install_poll(install, &error) == WSAP_INSTALL_RUNNING && !error);
    wsap_install_free(install);
    assert(!entries(data));

    /* A second editor can finish the same installation later. */
    for (int i = 0; i < 2; i++) {
        install = wsap_install_start("https://example.com/tool", sum, "tool", target);
        assert(install && finish(install, &error) == WSAP_INSTALL_DONE && !error);
        wsap_install_free(install);
        assert(entries(data) == 1);
    }
    struct stat st;
    test_path_join(path, sizeof(path), target, "src/server.js");
    assert(!stat(path, &st) && st.st_size);
    assert(!setenv("PATH", old, 1));
    free(old);
}
#endif

int main(void)
{
    test_checksum();
    test_profile();
#ifndef _WIN32
    char root[PATH_MAX], base[PATH_MAX];
    test_temp_dir_create(base, sizeof(base), "js_debug");
    assert(realpath(base, root));
    test_env_isolate(root);
    test_inspector();
    test_node_lookup(root);
    test_install(root);
    test_temp_dir_remove(root);
#endif
    return 0;
}
