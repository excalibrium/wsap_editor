#ifndef WSAP_IDE_CONFIG_FILE_H
#define WSAP_IDE_CONFIG_FILE_H

#include <stdbool.h>
#include <stddef.h>
#include <yyjson.h>

/* Reads up to 16 MiB of settings or keymap data. Returns an owned buffer
 * with length bytes, or NULL on failure or a concurrent in-place change. */
char *wsap_config_read(const char *path, size_t *length);

/* Returns a string borrowed from value, or NULL for a non-string value or
 * a string with an embedded NUL that a C string cannot represent. */
const char *wsap_config_string(const yyjson_val *value);

/* Returns true if key was added, removed, or changed between the two JSON
 * objects. Numeric values with different spellings compare by value. */
bool wsap_config_key_changed(const yyjson_val *before, const yyjson_val *after, const char *key);

/* Creates any missing parent directories for path. Returns false if a
 * component cannot be created or an existing component is not a directory. */
bool wsap_config_prepare_path(const char *path);

/* Writes pretty JSON through a unique sibling of the resolved file. Creates
 * missing parent directories and preserves existing links. Hard-linked files
 * are written in place. The caller retains ownership of doc. */
bool wsap_config_write_json(const char *path, yyjson_mut_doc *doc);

#endif
