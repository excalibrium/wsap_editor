#ifdef __linux__
#define _GNU_SOURCE
#else
#define _DARWIN_C_SOURCE
#endif

#include "ide/debug/js.h"
#include "ide/config_file.h"
#include "ide/project.h"
#include "ide/process/subprocess.h"
#include "platform/program.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>

#define JS_DEBUG_VERSION "1.151.0"

enum { MAX_ARCHIVE = 64 * 1024 * 1024 };

static bool join(char out[PATH_MAX], const char *dir, const char *name)
{
    int n = snprintf(out, PATH_MAX, "%s/%s", dir, name);
    return n > 0 && n < PATH_MAX;
}

static const char *home_folder(void)
{
    const char *home = getenv("HOME");
#ifdef _WIN32
    if (!home || !*home) home = getenv("USERPROFILE");
#endif
    return home && *home ? home : NULL;
}

/* --- Node.js --- */

#ifndef _WIN32
/* Finds the newest version that nvm installed. */
static char *nvm_node(const char *home)
{
    char folder[PATH_MAX], path[PATH_MAX + 300];
    const char *custom = getenv("NVM_DIR");
    int n = custom && *custom ? snprintf(folder, sizeof(folder), "%s/versions/node", custom)
                              : snprintf(folder, sizeof(folder), "%s/.nvm/versions/node", home);
    DIR *stream = n > 0 && n < (int)sizeof(folder) ? opendir(folder) : NULL;
    struct dirent *entry;
    int64_t best = -1;
    char *found = NULL;
    while (stream && (entry = readdir(stream))) {
        int major, minor, patch;
        if (sscanf(entry->d_name, "v%d.%d.%d", &major, &minor, &patch) != 3) continue;
        if (major < 0 || major > 1000000 || minor < 0 || minor >= 1000 || patch < 0 || patch >= 1000) continue;
        int64_t version = ((int64_t)major * 1000 + minor) * 1000 + patch;
        int len = snprintf(path, sizeof(path), "%s/%s/bin/node", folder, entry->d_name);
        if (len <= 0 || len >= (int)sizeof(path) || version <= best || !wsap_program_file(path)) continue;
        best = version;
        free(found);
        found = strdup(path);
    }
    if (stream) closedir(stream);
    return found;
}
#endif

char *wsap_node_program(void)
{
    char *node = wsap_find_program("node", NULL);
#ifdef _WIN32
    return node ? node : wsap_find_program("C:/Program Files/nodejs/node", NULL);
#else
    static const char *const managers[] = {
        ".volta/bin/node", ".local/share/mise/shims/node", ".asdf/shims/node",
        ".local/share/fnm/aliases/default/bin/node", "Library/Application Support/fnm/aliases/default/bin/node",
    };
    static const char *const places[] = {
        "/opt/homebrew/bin/node", "/usr/local/bin/node", "/home/linuxbrew/.linuxbrew/bin/node", "/usr/bin/nodejs",
    };
    const char *home = home_folder();
    char path[PATH_MAX];
    if (!node && home) node = nvm_node(home);
    for (size_t i = 0; !node && home && i < sizeof(managers) / sizeof(*managers); i++)
        if (join(path, home, managers[i])) node = wsap_find_program(path, NULL);
    for (size_t i = 0; !node && i < sizeof(places) / sizeof(*places); i++) node = wsap_find_program(places[i], NULL);
    return node;
#endif
}

char *wsap_node_environment(const char *program)
{
    if (!program) return NULL;
    const char *path = getenv("PATH"), *slash = strrchr(program, '/');
#ifdef _WIN32
    const char *other = strrchr(program, '\\');
    if (other && (!slash || other > slash)) slash = other;
#endif
    if (!slash) return NULL;
    size_t length = (size_t)(slash - program);
    if (length > INT_MAX) return NULL;
    for (const char *entry = path; entry && *entry;) {
        size_t n = strcspn(entry, WSAP_PATH_SEPARATOR);
        if (n == length && !strncmp(entry, program, n)) return NULL;
        entry += n + (entry[n] != '\0');
    }
    size_t size = length + (path ? strlen(path) : 0) + sizeof("PATH=" WSAP_PATH_SEPARATOR);
    char *entry = malloc(size);
    if (entry) snprintf(entry, size, "PATH=%.*s%s%s", (int)length, program, path && *path ? WSAP_PATH_SEPARATOR : "",
                        path ? path : "");
    return entry;
}

/* --- Inspector --- */

bool wsap_node_process(int pid)
{
    char path[PATH_MAX];
    if (!wsap_process_program(pid, path, sizeof(path))) return false;
    const char *name = path;
    for (const char *p = path; *p; p++)
        if (*p == '/' || *p == '\\') name = p + 1;
    if (strncasecmp(name, "node", 4)) return false;
    name += 4;
    if (!strncmp(name, "js", 2)) name += 2;
    /* Some distributions add the version, as in "node-22" or "nodejs22". */
    while (isdigit((unsigned char)*name) || *name == '-' || (*name == '.' && isdigit((unsigned char)name[1]))) name++;
    return !*name || !strcasecmp(name, ".exe");
}

bool wsap_node_open_inspector(struct wsap_node_inspector *inspector, int pid)
{
    if (!inspector || pid <= 0) return false;
    *inspector = (struct wsap_node_inspector){.pid = pid};
    if (!wsap_node_process(pid)) return false;
    inspector->count = wsap_process_ports(pid, inspector->ports, sizeof(inspector->ports) / sizeof(*inspector->ports));
#ifdef _WIN32
    /* Node.js listens for an event that only its own function knows how to raise. */
    char id[16], *node = wsap_node_program();
    snprintf(id, sizeof(id), "%d", pid);
    int code = -1;
    bool sent = node && wsap_run_cmd((char *[]){node, "-e", "process._debugProcess(+process.argv[1])", id, NULL},
                                     NULL, NULL, 0, &code) && !code;
    free(node);
    return sent;
#else
    return !kill(pid, SIGUSR1);
#endif
}

int wsap_node_inspector_port(const struct wsap_node_inspector *inspector)
{
    if (!inspector || inspector->pid <= 0) return 0;
    uint16_t ports[32];
    size_t count = wsap_process_ports(inspector->pid, ports, sizeof(ports) / sizeof(*ports));
    for (size_t i = 0; i < count; i++) {
        bool known = false;
        for (size_t j = 0; j < inspector->count; j++) known = known || inspector->ports[j] == ports[i];
        if (!known) return ports[i];
    }
    /* The program was started with an open inspector. 9229 is the default, and tools that start
     * several programs count up from there. */
    for (size_t i = 0; i < count; i++)
        if (ports[i] >= 9229 && ports[i] < 9329) return ports[i];
    return 0;
}

/* --- Installation --- */

struct wsap_install {
    struct wsap_process child;
    struct wsap_capture archive;
    bool staged, unpacking;
    enum wsap_install_state state;
    const char *error;
    char sha256[65];
    char *folder, *target;
    char stage[PATH_MAX];
};

static inline uint32_t rotate(uint32_t value, int bits)
{
    return value >> bits | value << (32 - bits);
}

static void sha256_block(uint32_t state[8], const uint8_t *data)
{
    static const uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
    };
    uint32_t w[64], v[8];
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)data[4 * i] << 24 | (uint32_t)data[4 * i + 1] << 16 | (uint32_t)data[4 * i + 2] << 8 | data[4 * i + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t a = w[i - 15], b = w[i - 2];
        w[i] = w[i - 16] + w[i - 7] + (rotate(a, 7) ^ rotate(a, 18) ^ a >> 3) + (rotate(b, 17) ^ rotate(b, 19) ^ b >> 10);
    }
    memcpy(v, state, sizeof(v));
    for (int i = 0; i < 64; i++) {
        uint32_t a = v[0], e = v[4];
        uint32_t first = v[7] + (rotate(e, 6) ^ rotate(e, 11) ^ rotate(e, 25)) + ((e & v[5]) ^ (~e & v[6])) + k[i] + w[i];
        uint32_t second = (rotate(a, 2) ^ rotate(a, 13) ^ rotate(a, 22)) + ((a & v[1]) ^ (a & v[2]) ^ (v[1] & v[2]));
        memmove(v + 1, v, 7 * sizeof(*v));
        v[4] += first;
        v[0] = first + second;
    }
    for (int i = 0; i < 8; i++) state[i] += v[i];
}

void wsap_sha256(const void *data, size_t size, char out[65])
{
    uint32_t state[8] = {
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
    };
    const uint8_t *bytes = data;
    size_t left = size;
    for (; left >= 64; left -= 64, bytes += 64) sha256_block(state, bytes);
    uint8_t tail[128] = {0};
    if (left) memcpy(tail, bytes, left);
    tail[left] = 0x80;
    size_t length = left < 56 ? 64 : 128;
    uint64_t bits = (uint64_t)size * 8;
    for (int i = 0; i < 8; i++) tail[length - 1 - i] = (uint8_t)(bits >> 8 * i);
    sha256_block(state, tail);
    if (length == 128) sha256_block(state, tail + 64);
    for (int i = 0; i < 8; i++) snprintf(out + 8 * i, 9, "%08x", state[i]);
}

/* Writes the path of a file in the folder for debug adapters. */
static bool adapter_path(char out[PATH_MAX], const char *name)
{
    const char *data = getenv("XDG_DATA_HOME"), *home = home_folder();
    int n = data && *data ? snprintf(out, PATH_MAX, "%s/wsap_editor/debug_adapters/%s", data, name)
                          : home ? snprintf(out, PATH_MAX, "%s/.local/share/wsap_editor/debug_adapters/%s", home, name) : 0;
    return n > 0 && n < PATH_MAX;
}

char *wsap_js_debug_server(void)
{
    char path[PATH_MAX];
    struct stat st;
    bool found = adapter_path(path, "js-debug-" JS_DEBUG_VERSION "/src/dapDebugServer.js") && !stat(path, &st) &&
                 S_ISREG(st.st_mode);
    return found ? strdup(path) : NULL;
}

char *wsap_js_debug_profile(const char *project, const char *type)
{
    char checksum[65], name[128], path[PATH_MAX];
    wsap_sha256(project, strlen(project), checksum);
    snprintf(name, sizeof(name), "profiles/%s-%.16s", type, checksum);
    return adapter_path(path, name) ? strdup(path) : NULL;
}

struct wsap_install *wsap_js_debug_install(void)
{
    char target[PATH_MAX];
    if (!adapter_path(target, "js-debug-" JS_DEBUG_VERSION)) return NULL;
    return wsap_install_start("https://github.com/microsoft/vscode-js-debug/releases/download/v" JS_DEBUG_VERSION
                              "/js-debug-dap-v" JS_DEBUG_VERSION ".tar.gz",
                              "e106f4b93e28240a6d02587709c9b243b866f0fa4a2db3fc44d6e7f69bef27d4", "js-debug", target);
}

struct wsap_install *wsap_install_start(const char *url, const char *sha256, const char *folder, const char *target)
{
    if (!url || !sha256 || !folder || !target) return NULL;
    struct wsap_install *install = calloc(1, sizeof(*install));
    if (!install) return NULL;
    install->child = (struct wsap_process){.in = WSAP_NO_PIPE, .out = WSAP_NO_PIPE, .err = WSAP_NO_PIPE};
    snprintf(install->sha256, sizeof(install->sha256), "%s", sha256);
    install->folder = strdup(folder);
    install->target = strdup(target);
    char *command[] = {
        "curl", "-q", "-fgsSL", "--proto", "=https", "--proto-redir", "=https", "--max-redirs", "5",
        "--connect-timeout", "10", "--max-time", "120", "--", (char *)url, NULL,
    };
    int n = snprintf(install->stage, sizeof(install->stage), "%s.%d.part", target, (int)getpid());
    if (!install->folder || !install->target || n < 0 || n >= (int)sizeof(install->stage) ||
        !wsap_process_start(&install->child, &(struct wsap_spawn){.argv = command, .output = true})) {
        wsap_install_free(install);
        return NULL;
    }
    return install;
}

/* Writes the archive to an empty folder beside the target and starts to unpack it. */
static const char *unpack(struct wsap_install *install)
{
    char checksum[65], path[PATH_MAX];
    if (install->child.code) return "The download failed. Check your connection.";
    wsap_sha256(install->archive.data, install->archive.size, checksum);
    if (strcmp(checksum, install->sha256)) return "The download is damaged.";
    /* bsdtar accepts a zero-byte file as an archive with no entries. */
    if (!install->archive.size) return "Could not unpack an empty archive.";
    (void)wsap_project_remove_tree(install->stage);
    install->staged = true;
    FILE *file = join(path, install->stage, "archive.tar.gz") && wsap_config_prepare_path(path) ? fopen(path, "wb") : NULL;
    bool written = file && fwrite(install->archive.data, 1, install->archive.size, file) == install->archive.size;
    if (file && fclose(file)) written = false;
    if (!written) return "Could not write to the data folder.";
    char *command[] = {"tar", "-xzf", "archive.tar.gz", NULL};
    install->unpacking = true;
    return wsap_process_start(&install->child, &(struct wsap_spawn){.argv = command, .cwd = install->stage})
               ? NULL : "Could not start tar.";
}

/* Another editor can finish the same installation first. */
static const char *move_to_target(struct wsap_install *install)
{
    char path[PATH_MAX];
    struct stat st;
    if (install->child.code || !join(path, install->stage, install->folder)) return "Could not unpack the archive.";
    return !rename(path, install->target) || !stat(install->target, &st) ? NULL : "Could not write to the data folder.";
}

enum wsap_install_state wsap_install_poll(struct wsap_install *install, const char **error)
{
    if (!install || !error) return WSAP_INSTALL_FAILED;
    *error = install->error;
    if (install->state != WSAP_INSTALL_RUNNING) return install->state;
    for (int i = 0; i < 64 && install->child.out != WSAP_NO_PIPE; i++) {
        size_t before = install->archive.size;
        if (!wsap_collect_pipe(&install->child.out, &install->archive, MAX_ARCHIVE)) {
            install->error = "The download failed.";
            break;
        }
        if (install->archive.size == before) break;
    }
    if (!install->error) {
        if (install->child.out != WSAP_NO_PIPE || !wsap_process_wait(&install->child, 0)) return WSAP_INSTALL_RUNNING;
        bool moved = install->unpacking;
        install->error = moved ? move_to_target(install) : unpack(install);
        if (!install->error && !moved) return WSAP_INSTALL_RUNNING;
    }
    *error = install->error;
    return install->state = install->error ? WSAP_INSTALL_FAILED : WSAP_INSTALL_DONE;
}

void wsap_install_free(struct wsap_install *install)
{
    if (!install) return;
    wsap_process_stop(&install->child, 0);
    if (install->staged) (void)wsap_project_remove_tree(install->stage);
    free(install->archive.data);
    free(install->folder);
    free(install->target);
    free(install);
}
