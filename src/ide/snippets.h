#ifndef WSAP_IDE_SNIPPETS_H
#define WSAP_IDE_SNIPPETS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "editor/multicursor.h"
#include "editor/syntax.h"

/* Upper bound on diagnostics retained in one VSIX report. */
#define WSAP_VSIX_MAX_DIAGNOSTICS 16u
/* Capacity in bytes of one VSIX diagnostic message, including the NUL. */
#define WSAP_VSIX_DIAG_CAP 256u

/* One declarative snippet loaded from a VSIX contributes.snippets entry or
 * from the persisted snippet store. */
typedef struct wsap_snippet {
    char *extension_id;
    char *extension_name;
    char *language;
    char *scope;
    char *name;
    char *prefix;
    char *description;
    char *body;
} wsap_snippet;

/* Owning collection of loaded snippets. */
typedef struct wsap_snippet_list {
    wsap_snippet *items;
    size_t count;
} wsap_snippet_list;

/* Optional editor context used to resolve TM_* variables during expansion. */
typedef struct wsap_snippet_context {
    const char *filename;
    const char *filepath;
    const char *directory;
    const char *current_line;
    const char *selected_text;
    uint32_t line_number;
    uint32_t column_index;
} wsap_snippet_context;

/* Expanded snippet text together with inserted tabstop byte ranges. */
typedef struct wsap_snippet_expansion {
    char *text;
    size_t length;
    struct wsap_tabstop *stops;
    size_t stop_count;
} wsap_snippet_expansion;

/* Result of a local VSIX install, including bounded warnings and errors. */
typedef struct wsap_vsix_report {
    bool ok;
    size_t snippet_count;
    char summary[256];
    char diagnostics[WSAP_VSIX_MAX_DIAGNOSTICS][WSAP_VSIX_DIAG_CAP];
    size_t diagnostic_count;
} wsap_vsix_report;

/* Returns a newly allocated path to $XDG_DATA_HOME/wsap_editor/snippets
 * (falling back to ~/.local/share/wsap_editor/snippets), or NULL when neither
 * variable is set or allocation fails. Free with free(). */
char *wsap_snippets_data_dir(void);

/* Initializes out to empty and loads persisted snippets from path. Returns
 * true with an empty out when path does not exist. Returns false and leaves
 * out empty when the file is unreadable, malformed, or exceeds the store size
 * limit; writes a diagnostic into err when err is non-NULL and err_cap is
 * nonzero. */
bool wsap_snippets_load_file(const char *path, wsap_snippet_list *out,
                             char *err, size_t err_cap);

/* Initializes out to empty and loads persisted snippets from the default user
 * data store. Returns true with an empty out when the store does not exist.
 * Returns false, leaves out empty, and writes a diagnostic into err on an
 * unreadable or malformed store. */
bool wsap_snippets_load(wsap_snippet_list *out, char *err, size_t err_cap);

/* Releases all memory owned by list and resets it to empty. Accepts NULL. */
void wsap_snippet_list_free(wsap_snippet_list *list);

/* Returns true when snippet applies to an editor whose language is lang.
 * WSAP_LANG_PLAIN matches every snippet; otherwise a nonempty scope list is
 * matched against lang and its accepted aliases, falling back to the
 * contributed language or an accepted language alias. */
bool wsap_snippet_matches_language(const wsap_snippet *snippet, enum wsap_lang lang);

/* Returns the canonical VS Code language ID for lang, or NULL for
 * WSAP_LANG_PLAIN or an out-of-range value. */
const char *wsap_snippet_vscode_language(enum wsap_lang lang);

/* Expands body into plain UTF-8 text plus tabstop byte ranges, resolving
 * numbered tabstops, ${n:default} placeholders, ${n|a,b|} choices, escapes,
 * and the common TM_* variables in ctx. Every non-NUL line after the first is
 * prefixed with indent when indent is non-NULL. Returns false and leaves out
 * empty with a diagnostic in err when body is malformed, exceeds 64 KiB, or
 * declares more than 128 tabstops. Free out with
 * wsap_snippet_expansion_free(). */
bool wsap_snippet_expand(const char *body, const char *indent,
                         const wsap_snippet_context *ctx,
                         wsap_snippet_expansion *out,
                         char *err, size_t err_cap);

/* Releases memory owned by expansion and resets it to empty. Accepts NULL. */
void wsap_snippet_expansion_free(wsap_snippet_expansion *expansion);

/* Installs snippets from the local VSIX archive at vsix_path into the
 * persisted store at dest_dir (or wsap_snippets_data_dir() when dest_dir is
 * NULL), replacing entries for the same extension ID. Reads package.json and
 * declared snippet JSON files directly from the archive with bounded memory:
 * no extraction, no network access, and no code execution. Returns true when
 * at least one snippet was persisted; report, when non-NULL, receives the
 * summary, snippet count, and bounded warnings or errors. Leaves an existing
 * store unchanged and returns false when the current store cannot be loaded
 * or the new store would exceed the 4 MiB limit. */
bool wsap_vsix_install_local(const char *vsix_path, const char *dest_dir,
                             wsap_vsix_report *report);

#endif /* WSAP_IDE_SNIPPETS_H */
