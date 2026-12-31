#ifndef WSAP_UI_THEME_IMPORT_H
#define WSAP_UI_THEME_IMPORT_H

#include "ui/theme/theme.h"

/* One imported palette. The source and variant together identify a theme
 * even when another package or a built-in theme has the same display name. */
typedef struct wsap_theme_entry {
    wsap_theme theme;
    char name[160];
    char source[224];
    char key[400];
    struct wsap_theme_entry *next;
} wsap_theme_entry;

/* Copies the palette, name, and source into a new entry. Returns NULL for
 * invalid names or allocation failure. */
wsap_theme_entry *wsap_theme_entry_new(const wsap_theme *theme, const char *name,
                                        const char *source);

/* Reads a Zed tarball or Open VSX archive from memory. Returns an owned
 * list of variants, or NULL if the archive has no supported color themes. */
wsap_theme_entry *wsap_theme_import(const char *data, size_t len, bool zed,
                                    const char *source);

/* Returns the saved palettes as an owned list, or NULL for an empty store. */
wsap_theme_entry *wsap_theme_library_load(void);

/* Saves a copy of entry and adds or updates it in library. On failure the
 * library and its file remain unchanged. Existing theme pointers stay valid. */
bool wsap_theme_install(wsap_theme_entry **library, const wsap_theme_entry *entry);

/* Finds a stored key or a built-in name. Falls back to One Dark. */
const wsap_theme *wsap_theme_resolve(const wsap_theme_entry *library, const char *key);

/* Releases a list returned by the importer or library loader. */
void wsap_theme_entries_free(wsap_theme_entry *list);

#endif
