#define _POSIX_C_SOURCE 200809L

#include "ide/lsp/config.h"
#include "platform/path.h"
#ifdef _WIN32
#include "ide/task/launch.h"
#include "platform/win32/utf.h"
#endif
#include "platform/program.h"

#include <ctype.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *const STDIO_ARGS[] = { "--stdio" };
static const char *const SERVER_ARGS[] = { "server" };

static const wsap_lsp_server_spec SERVERS[] = {
    { "c", "clangd", NULL, 0 },
    { "cpp", "clangd", NULL, 0 },
    { "rust", "rust-analyzer", NULL, 0 },
    { "python", "ty", SERVER_ARGS, 1 },
    { "python", "ruff", SERVER_ARGS, 1 },
    { "python", "pyright-langserver", STDIO_ARGS, 1 },
    { "go", "gopls", NULL, 0 },
    { "lua", "lua-language-server", NULL, 0 },
    { "typescript", "typescript-language-server", STDIO_ARGS, 1 },
    { "javascript", "typescript-language-server", STDIO_ARGS, 1 },
    { "zig", "zls", NULL, 0 },
};
enum { SERVER_COUNT = sizeof(SERVERS) / sizeof(*SERVERS) };

/* --- Words --- */

void wsap_words_free(char **words, size_t count)
{
    for (size_t i = 0; i < count; ++i) free(words[i]);
    free(words);
}

bool wsap_words_split(const char *text, char ***words, size_t *count)
{
    size_t length = strlen(text), used = 0, total = 0;
    *words = NULL;
    *count = 0;
    /* Every word needs at least one byte and a separator. */
    char **list = calloc(length / 2 + 1, sizeof(*list));
    char *word = malloc(length + 1);
    bool open = false;
    char quote = 0;
    if (!list || !word) goto fail;
    for (const char *c = text;; ++c) {
        bool space = *c == ' ' || *c == '\t' || *c == '\n' || *c == '\r';
        if (!*c || (space && !quote)) {
            if (quote) goto fail;
            if (open) {
                word[used] = '\0';
                if (!(list[total] = strdup(word))) goto fail;
                total++;
            }
            open = false;
            used = 0;
            if (!*c) break;
            continue;
        }
        open = true;
        if (*c == quote) {
            quote = 0;
        } else if (!quote && (*c == '\'' || *c == '"')) {
            quote = *c;
        } else if (*c == '\\' && c[1] && (!quote || (quote == '"' && (c[1] == '"' || c[1] == '\\')))) {
            word[used++] = *++c;
        } else {
            word[used++] = *c;
        }
    }
    free(word);
    *words = list;
    *count = total;
    return true;
fail:
    free(word);
    wsap_words_free(list, total);
    return false;
}

char *wsap_words_join(char *const *words, size_t count)
{
    size_t size = 1;
    /* A single quote becomes four bytes, and each word can get two quotes. */
    for (size_t i = 0; i < count; ++i) {
        size_t len = strlen(words[i]);
        if (len > (SIZE_MAX - 3u) / 4u || 4u * len + 3u > SIZE_MAX - size) return NULL;
        size += 4u * len + 3u;
    }
    char *out = malloc(size);
    if (!out) return NULL;
    size_t used = 0;
    for (size_t i = 0; i < count; ++i) {
        const char *word = words[i];
        if (i) out[used++] = ' ';
        if (*word && !strpbrk(word, " \t\r\n'\"\\")) {
            size_t length = strlen(word);
            memcpy(out + used, word, length);
            used += length;
            continue;
        }
        out[used++] = '\'';
        for (; *word; ++word) {
            if (*word == '\'') {
                memcpy(out + used, "'\\''", 4);
                used += 4;
            } else {
                out[used++] = *word;
            }
        }
        out[used++] = '\'';
    }
    out[used] = '\0';
    return out;
}

/* --- Settings --- */

/* Returns the length of the name of a NAME=value entry, or 0. */
static size_t env_name(const char *entry)
{
    size_t length = 0;
    if (isdigit((unsigned char)*entry)) return 0;
    while (isalnum((unsigned char)entry[length]) || entry[length] == '_') length++;
    return entry[length] == '=' ? length : 0;
}

bool wsap_lsp_env_valid(const char *entry)
{
    return entry && env_name(entry);
}

#ifndef _WIN32
static const char *env_value(const struct wsap_lsp_config *config, const char *name)
{
    size_t length = strlen(name);
    for (size_t i = 0; config && i < config->env_count; ++i) {
        if (!strncmp(config->env[i], name, length) && config->env[i][length] == '=')
            return config->env[i] + length + 1;
    }
    return NULL;
}
#endif

void wsap_lsp_config_clear(struct wsap_lsp_config *config)
{
    free(config->name);
    free(config->path);
    wsap_words_free(config->args, config->arg_count);
    wsap_words_free(config->env, config->env_count);
    *config = (struct wsap_lsp_config){0};
}

void wsap_lsp_configs_clear(struct wsap_lsp_configs *configs)
{
    for (size_t i = 0; i < configs->count; ++i) wsap_lsp_config_clear(&configs->items[i]);
    free(configs->items);
    *configs = (struct wsap_lsp_configs){0};
}

const struct wsap_lsp_config *wsap_lsp_config_find(const struct wsap_lsp_configs *configs, const char *name)
{
    for (size_t i = 0; configs && name && i < configs->count; ++i)
        if (!strcmp(configs->items[i].name, name)) return &configs->items[i];
    return NULL;
}

bool wsap_lsp_configs_put(struct wsap_lsp_configs *configs, struct wsap_lsp_config *config)
{
    if (!configs || !config || !config->name) return false;
    struct wsap_lsp_config *old = (struct wsap_lsp_config *)wsap_lsp_config_find(configs, config->name);
    bool empty = !config->path && !config->has_args && !config->env_count;
    if (empty) {
        if (old) {
            wsap_lsp_config_clear(old);
            *old = configs->items[--configs->count];
        }
        wsap_lsp_config_clear(config);
        return true;
    }
    if (old) {
        wsap_lsp_config_clear(old);
    } else {
        if (configs->count >= SIZE_MAX / sizeof(*configs->items) - 1u) return false;
        struct wsap_lsp_config *items = realloc(configs->items, (configs->count + 1) * sizeof(*items));
        if (!items) return false;
        configs->items = items;
        old = &items[configs->count++];
    }
    *old = *config;
    *config = (struct wsap_lsp_config){0};
    return true;
}

static bool same_words(char *const *a, size_t a_count, char *const *b, size_t b_count)
{
    if (a_count != b_count) return false;
    for (size_t i = 0; i < a_count; ++i)
        if (strcmp(a[i], b[i])) return false;
    return true;
}

bool wsap_lsp_config_equal(const struct wsap_lsp_config *a, const struct wsap_lsp_config *b)
{
    static const struct wsap_lsp_config none = {0};
    if (!a) a = &none;
    if (!b) b = &none;
    return !strcmp(a->path ? a->path : "", b->path ? b->path : "") && a->has_args == b->has_args &&
           same_words(a->args, a->arg_count, b->args, b->arg_count) &&
           same_words(a->env, a->env_count, b->env, b->env_count);
}

static bool set_path(struct wsap_lsp_config *config, const char *path)
{
    while (isspace((unsigned char)*path)) path++;
    size_t length = strlen(path);
    while (length && isspace((unsigned char)path[length - 1])) length--;
    if (!length) return true;
    config->path = strndup(path, length);
    return config->path;
}

/* Keeps the last value of a name that is set twice. */
static void drop_repeated_names(struct wsap_lsp_config *config)
{
    size_t kept = 0;
    for (size_t i = 0; i < config->env_count; ++i) {
        size_t length = env_name(config->env[i]) + 1;
        bool repeated = false;
        for (size_t j = i + 1; j < config->env_count && !repeated; ++j)
            repeated = !strncmp(config->env[i], config->env[j], length);
        if (repeated) free(config->env[i]);
        else config->env[kept++] = config->env[i];
    }
    config->env_count = kept;
}

bool wsap_lsp_config_parse(const wsap_lsp_server_spec *spec, const char *path, const char *args,
                           const char *env, struct wsap_lsp_config *config, char *error, size_t error_size)
{
    *config = (struct wsap_lsp_config){ .name = strdup(spec->command) };
    if (!config->name || !set_path(config, path)) {
        snprintf(error, error_size, "Out of memory");
        goto fail;
    }
#ifdef _WIN32
    wsap_forward_slashes(config->path);
#endif
    if (config->path && strchr(config->path, '/') && !wsap_path_absolute(config->path) &&
        strncmp(config->path, "~/", 2)) {
#ifdef _WIN32
        snprintf(error, error_size, "Start the path with a drive, // or ~/");
#else
        snprintf(error, error_size, "Start the path with / or ~/");
#endif
        goto fail;
    }
    if (!wsap_words_split(args, &config->args, &config->arg_count)) {
        snprintf(error, error_size, "Arguments contain an unclosed quote");
        goto fail;
    }
    config->has_args = !same_words(config->args, config->arg_count, (char *const *)spec->args, spec->arg_count);
    if (!config->has_args) {
        wsap_words_free(config->args, config->arg_count);
        config->args = NULL;
        config->arg_count = 0;
    }
    if (!wsap_words_split(env, &config->env, &config->env_count)) {
        snprintf(error, error_size, "Environment variables contain an unclosed quote");
        goto fail;
    }
    for (size_t i = 0; i < config->env_count; ++i) {
        if (env_name(config->env[i])) continue;
        snprintf(error, error_size, "Write %.60s as NAME=value", config->env[i]);
        goto fail;
    }
    drop_repeated_names(config);
    if (config->path && !wsap_lsp_installed(spec, config)) {
        snprintf(error, error_size, "Executable not found: %.200s", config->path);
        goto fail;
    }
    return true;
fail:
    wsap_lsp_config_clear(config);
    return false;
}

/* --- Servers --- */

const wsap_lsp_server_spec *wsap_lsp_servers(size_t *out_count)
{
    if (out_count) *out_count = SERVER_COUNT;
    return SERVERS;
}

const wsap_lsp_server_spec *wsap_lsp_server_named(const char *command, const char *lang)
{
    for (size_t i = 0; command && i < SERVER_COUNT; ++i)
        if (!strcmp(SERVERS[i].command, command) && (!lang || !strcasecmp(SERVERS[i].language, lang)))
            return &SERVERS[i];
    return NULL;
}

char *wsap_lsp_program(const wsap_lsp_server_spec *spec, const struct wsap_lsp_config *config)
{
    const char *path = config && config->path ? config->path : spec->command;
    const char *home = getenv("HOME");
    if (strncmp(path, "~/", 2) || !home) return strdup(path);
    size_t hlen = strlen(home), plen = strlen(path);
    if (hlen > SIZE_MAX - plen) return NULL;
    size_t size = hlen + plen;
    char *full = malloc(size);
    if (full) snprintf(full, size, "%s%s", home, path + 1);
    return full;
}

bool wsap_lsp_installed(const wsap_lsp_server_spec *spec, const struct wsap_lsp_config *config)
{
    char *program = wsap_lsp_program(spec, config);
    if (!program) return false;
#ifdef _WIN32
    bool found = false;
    if (!wsap_task_win_is_explicit_path(program) || wsap_path_absolute(program)) {
        size_t count = config ? config->env_count : 0;
        char **env = NULL;
        bool env_ok = true;
        if (count) {
            env_ok = count <= SIZE_MAX / sizeof(*env) - 1u;
            if (env_ok) env = calloc(count + 1u, sizeof(*env));
            if (env_ok && env)
                for (size_t i = 0; i < count; ++i) env[i] = config->env[i];
            env_ok = env_ok && env != NULL;
        }
        if (env_ok) {
            char *resolved = NULL;
            bool shell = false;
            bool builtin = false;
            if (wsap_task_resolve_program(program, NULL, env, &resolved, &shell, &builtin) &&
                !builtin)
                found = true;
            free(resolved);
        }
        free(env);
    }
    free(program);
    return found;
#else
    bool allowed = !strchr(program, '/') || wsap_path_absolute(program);
    char *file = allowed ? wsap_find_program(program, env_value(config, "PATH")) : NULL;
    bool found = file != NULL;
    free(file);
    free(program);
    return found;
#endif
}

const wsap_lsp_server_spec *wsap_lsp_find_secondary_server(const char *lang, const char *primary_cmd,
                                                           const struct wsap_lsp_configs *configs)
{
    for (size_t i = 0; lang && i < SERVER_COUNT; ++i) {
        const wsap_lsp_server_spec *spec = &SERVERS[i];
        if (strcasecmp(spec->language, lang) || (primary_cmd && !strcmp(spec->command, primary_cmd))) continue;
        if (wsap_lsp_installed(spec, wsap_lsp_config_find(configs, spec->command))) return spec;
    }
    return NULL;
}

const wsap_lsp_server_spec *wsap_lsp_find_server(const char *lang, const struct wsap_lsp_configs *configs)
{
    return wsap_lsp_find_secondary_server(lang, NULL, configs);
}
