#ifndef WSAP_IDE_DEBUG_CONFIG_H
#define WSAP_IDE_DEBUG_CONFIG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "editor/syntax.h"
#include "ide/debug/dap.h"

/* What the suggested launches depend on. All strings are borrowed. */
struct wsap_debug_context {
    const char *root;    /* Absolute path of a folder. */
    const char *file;    /* Absolute path of the active file in that folder, or NULL. */
    const char *text;    /* Current text of file, or NULL. */
    enum wsap_lang lang; /* Language of file. */
    uint32_t line;       /* Zero-based line of the caret in file. */
    bool project;        /* Also search root for programs, web applications, and tests. */
};

/* Suggests launches for a folder, those for the active file first. Reads files but never runs
 * a program, and stops early in a large folder. The adapters have the names that Zed uses in
 * debug.json, so the caller has to pass each launch to wsap_debug_resolve(). Release *configs
 * with wsap_dap_configs_free. Returns false on allocation failure. */
bool wsap_debug_suggest(const struct wsap_debug_context *context, wsap_dap_config **configs, size_t *count);

/* Replaces an adapter name from Zed (Debugpy, CodeLLDB, GDB, Delve, or JavaScript) with the program
 * of this computer and its arguments. python is the interpreter for Debugpy, or NULL if there is
 * none. If the program is missing, uses its name, so that the launch fails with a useful message.
 * Leaves other adapters unchanged, and JavaScript until Node.js and js-debug are installed. Returns
 * false on allocation failure. */
bool wsap_debug_resolve(wsap_dap_config *config, const char *python);

/* Prepares json as another entry of the list in the debug.json content text, which can have
 * comments. Returns the text to insert at *offset, or NULL if text contains no complete list or
 * after an allocation failure. The caller frees it. */
char *wsap_debug_list_entry(const char *text, const char *json, size_t *offset);

#endif
