#ifndef WSAP_IDE_LSP_CONFIG_H
#define WSAP_IDE_LSP_CONFIG_H

#include <stdbool.h>
#include <stddef.h>

/* How to start a language server for one language by default. */
typedef struct wsap_lsp_server_spec {
    const char *language;
    const char *command; /* Also the name of the server in the settings. */
    const char *const *args;
    size_t arg_count;
} wsap_lsp_server_spec;

/* What the user set for one server. The other parts keep their defaults. */
struct wsap_lsp_config {
    char *name;  /* The command of its specification. */
    char *path;  /* An absolute path, a path from ~/, or a command in PATH. */
    char **args; /* Replaces the default arguments if has_args is true. */
    size_t arg_count;
    bool has_args;
    char **env; /* NAME=value entries with unique names. */
    size_t env_count;
};

struct wsap_lsp_configs {
    struct wsap_lsp_config *items;
    size_t count;
};

/* Splits text at white space. Quotes and backslashes work as in a shell, but
 * nothing is expanded. Returns false if a quote does not end, or on allocation
 * failure. Release words with wsap_words_free. */
bool wsap_words_split(const char *text, char ***words, size_t *count);
/* Returns text that wsap_words_split turns back into words, or NULL. */
char *wsap_words_join(char *const *words, size_t count);
void wsap_words_free(char **words, size_t count);

/* Returns true if entry has the form NAME=value with a valid name. */
bool wsap_lsp_env_valid(const char *entry);

void wsap_lsp_config_clear(struct wsap_lsp_config *config);
void wsap_lsp_configs_clear(struct wsap_lsp_configs *configs);
/* Returns the settings of a server, or NULL if it has none. */
const struct wsap_lsp_config *wsap_lsp_config_find(const struct wsap_lsp_configs *configs, const char *name);
/* Takes the contents of config, and replaces the entry with its name. Removes
 * the entry if config sets nothing. Returns false on allocation failure. */
bool wsap_lsp_configs_put(struct wsap_lsp_configs *configs, struct wsap_lsp_config *config);
/* Compares two settings. NULL sets nothing. */
bool wsap_lsp_config_equal(const struct wsap_lsp_config *a, const struct wsap_lsp_config *b);

/* Reads settings from the text of a form. Arguments that match the defaults
 * and empty fields set nothing. Returns false with a message in error if a
 * field is not valid or the program does not exist. */
bool wsap_lsp_config_parse(const wsap_lsp_server_spec *spec, const char *path, const char *args,
                           const char *env, struct wsap_lsp_config *config, char *error, size_t error_size);

/* Returns the built-in servers, in order of preference for each language. */
const wsap_lsp_server_spec *wsap_lsp_servers(size_t *out_count);
/* Returns a server by its command, for lang or for any language if lang is
 * NULL. Returns NULL if there is none. */
const wsap_lsp_server_spec *wsap_lsp_server_named(const char *command, const char *lang);

/* Returns the program that starts a server, with ~/ expanded. The caller frees
 * it. config can be NULL. */
char *wsap_lsp_program(const wsap_lsp_server_spec *spec, const struct wsap_lsp_config *config);
/* Checks the configured server using its PATH override. Windows honors
 * PATHEXT for .exe, .com, .bat, and .cmd files and excludes shell builtins. */
bool wsap_lsp_installed(const wsap_lsp_server_spec *spec, const struct wsap_lsp_config *config);

/* Returns the first installed server for lang, or NULL. */
const wsap_lsp_server_spec *wsap_lsp_find_server(const char *lang, const struct wsap_lsp_configs *configs);
/* Returns the next installed server for lang besides primary_cmd, or NULL. */
const wsap_lsp_server_spec *wsap_lsp_find_secondary_server(const char *lang, const char *primary_cmd,
                                                           const struct wsap_lsp_configs *configs);

#endif /* WSAP_IDE_LSP_CONFIG_H */
