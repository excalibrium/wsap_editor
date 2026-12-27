#ifndef WSAP_IDE_ICON_PACK_H
#define WSAP_IDE_ICON_PACK_H

#include <stdbool.h>
#include <stddef.h>

/* Metadata describing a discovered icon theme pack entry. */
typedef struct wsap_icon_pack_info {
    char *id;
    char *name;
    char *source;          /* "Installed", "VS Code", or "Zed". */
    char *theme_json_path; /* Absolute path to the theme JSON file. */
    char *theme_dir;       /* Absolute directory containing theme_json_path. */
    bool is_zed;
} wsap_icon_pack_info;

/* Loaded icon pack lookup table mapping filenames, extensions, and folders to icon paths. */
typedef struct wsap_icon_pack wsap_icon_pack;

/* Background handle for an asynchronous icon pack installation request. */
typedef struct wsap_icon_install_job wsap_icon_install_job;

/* Returns a newly allocated path to $XDG_DATA_HOME/wsap_editor/icon_packs
 * (falling back to ~/.local/share/wsap_editor/icon_packs), or NULL if neither
 * environment variable is set. Caller must free() the returned string. */
char *wsap_icon_packs_dir(void);

/* Scans installed, VS Code, and Zed extension directories for icon packs,
 * deduplicating entries by canonical theme JSON path. Allocates the result
 * array in *out_infos (set to NULL when empty) and returns the entry count.
 * Release the array with wsap_icon_pack_info_free(). Returns 0 if out_infos
 * is NULL or no packs are found. */
size_t wsap_icon_pack_discover(wsap_icon_pack_info **out_infos);

/* Releases count entries in infos and frees the infos array. Accepts NULL. */
void wsap_icon_pack_info_free(wsap_icon_pack_info *infos, size_t count);

/* Loads a VS Code or Zed icon theme JSON file, or auto-detects a theme JSON
 * inside a pack directory, selecting light overrides or light appearance when
 * dark_mode is false. Returns NULL if theme_json_path is NULL, unreadable,
 * invalid, or not a recognized icon theme. Release with
 * wsap_icon_pack_destroy(). */
wsap_icon_pack *wsap_icon_pack_load(const char *theme_json_path, bool dark_mode);

/* Resolves the icon file path for a filename or path, stripping any directory
 * prefix and checking exact filenames (case-sensitive then ASCII
 * case-insensitive), multi-dot suffixes longest first (ASCII
 * case-insensitive), and the default file icon. Returns a borrowed path valid
 * until wsap_icon_pack_destroy(pack), or NULL if unmatched or invalid. */
const char *wsap_icon_pack_resolve_file(const wsap_icon_pack *pack, const char *name_or_path);

/* Resolves the icon file path for a folder name, checking expanded folder
 * names when expanded is true, then folder names (case-sensitive then ASCII
 * case-insensitive), then the default expanded or collapsed folder icon.
 * Returns a borrowed path valid until wsap_icon_pack_destroy(pack), or NULL
 * if unmatched or invalid. */
const char *wsap_icon_pack_resolve_folder(const wsap_icon_pack *pack, const char *name, bool expanded);

/* Returns the borrowed display name of pack, or NULL if pack is NULL. Valid
 * until wsap_icon_pack_destroy(pack). */
const char *wsap_icon_pack_name(const wsap_icon_pack *pack);

/* Releases all resources owned by pack. Accepts NULL. */
void wsap_icon_pack_destroy(wsap_icon_pack *pack);

/* Starts an asynchronous installation for spec (local directory, local
 * .vsix/.zip/.tar.gz/.tgz archive, HTTPS archive URL, GitHub repository, or
 * VS Code/Open VSX publisher.extension ID) into dest_root (or
 * wsap_icon_packs_dir() when dest_root is NULL). Returns NULL only if spec is
 * NULL or job allocation fails; validation and transfer errors are reported
 * through wsap_icon_pack_install_poll(). Release with
 * wsap_icon_pack_install_destroy(). */
wsap_icon_install_job *wsap_icon_pack_install_async(const char *spec, const char *dest_root);

/* Copies the current state of job into any non-NULL output parameters,
 * NUL-terminating out_msg and out_theme_json when their capacities are
 * nonzero. Returns false if job is NULL; otherwise returns true and sets
 * *out_done to true once the background worker finishes. */
bool wsap_icon_pack_install_poll(wsap_icon_install_job *job,
                                 bool *out_done,
                                 bool *out_ok,
                                 char *out_msg, size_t msg_cap,
                                 char *out_theme_json, size_t theme_cap);

/* Waits for job's worker thread to exit, if running, and releases all
 * resources owned by job. Accepts NULL. */
void wsap_icon_pack_install_destroy(wsap_icon_install_job *job);

/* Deletes pack_id from wsap_icon_packs_dir(). Rejects NULL, empty strings,
 * leading dots, path separators, and ".." substrings. Returns false if
 * pack_id fails validation, does not exist, or cannot be removed. */
bool wsap_icon_pack_remove(const char *pack_id);

#endif /* WSAP_IDE_ICON_PACK_H */
