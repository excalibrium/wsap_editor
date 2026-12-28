#ifndef WSAP_UI_ICONS_H
#define WSAP_UI_ICONS_H

#include <stdint.h>

#include <wui_tk/color.h>
#include <wui_tk/scene.h>

struct wui_tk_widget;
struct wsap_theme;
struct wsap_icon_pack;

/* Built-in stroke icons cached by icon ID, tint color, and pixel size. */
typedef enum wsap_icon_id {
    WSAP_ICON_CHEVRON_RIGHT = 0,
    WSAP_ICON_CHEVRON_DOWN,
    WSAP_ICON_FOLDER,
    WSAP_ICON_FOLDER_OPEN,
    WSAP_ICON_FILE,
    WSAP_ICON_FILE_CODE,
    WSAP_ICON_FILE_PYTHON,
    WSAP_ICON_FILE_BRACKETS,
    WSAP_ICON_FILE_HTML,
    WSAP_ICON_FILE_HASH,
    WSAP_ICON_FILE_TERMINAL,
    WSAP_ICON_FILE_TEXT,
    WSAP_ICON_FILE_BRACES,
    WSAP_ICON_FILE_IMAGE,
    WSAP_ICON_FILE_DB,
    WSAP_ICON_FILE_GIT,
    WSAP_ICON_FILE_LOCK,
    WSAP_ICON_FILE_CONFIG,
    WSAP_ICON_FILE_ARCHIVE,
    WSAP_ICON_FILE_GEAR,
    WSAP_ICON_DIAGNOSTICS,
    WSAP_ICON_FILE_PLUS,
    WSAP_ICON_FOLDER_PLUS,
    WSAP_ICON_FOLDER_MINUS,
    WSAP_ICON_REFRESH,
    WSAP_ICON_COLLAPSE,
    WSAP_ICON_COUNT,
} wsap_icon_id;

/* Opaque per-IDE cache of rasterized premultiplied ARGB32 icon bitmaps. */
typedef struct wsap_icon_cache wsap_icon_cache;

/* Allocates an empty icon cache. Release with wsap_icon_cache_destroy(). */
wsap_icon_cache *wsap_icon_cache_create(void);

/* Releases cache and every bitmap it owns. Safe to call with NULL. */
void wsap_icon_cache_destroy(wsap_icon_cache *cache);

/* Returns a borrowed wui_tk_image_ref for id tinted to color at size_px by
 * size_px, rasterizing and caching on first miss. The returned pixels remain
 * valid until cache is destroyed. Returns false if rasterization or
 * allocation fails. */
bool wsap_icon_cache_get(wsap_icon_cache *cache,
                         wsap_icon_id id,
                         wui_tk_color color,
                         uint32_t size_px,
                         wui_tk_image_ref *out_ref);

/* Maps a filename or path to a semantic file icon and theme-tinted color.
 * Strips directory prefixes before matching extensions and exact names. */
void wsap_icon_for_file(const struct wsap_theme *theme,
                        const char *name_or_path,
                        wsap_icon_id *out_id,
                        wui_tk_color *out_color);

/* Appends an icon slot that borrows cache and resolves size_px in logical pixels
 * at layout. Tree and row slots promote 14 px requests to 16 px. */
void wsap_icon_add_widget(wsap_icon_cache *cache,
                          struct wui_tk_widget *parent,
                          wsap_icon_id id,
                          wui_tk_color color,
                          uint32_t size_px,
                          const char *slot_cls);

/* Attaches or clears the active external icon pack borrowed by cache. Evicts
 * cached external-pack SVG bitmaps whenever pack changes. */
void wsap_icon_cache_set_pack(wsap_icon_cache *cache,
                              const struct wsap_icon_pack *pack);

/* Returns a cached premultiplied ARGB32 bitmap rasterized from an SVG file on
 * disk at size_px by size_px with aspect-preserving centering. Replaces CSS
 * currentColor (ASCII case-insensitive) with color when color.a > 0; preserves
 * the SVG's native colors otherwise. Returns false when rasterization is
 * unavailable, the file cannot be read, or allocation fails. */
bool wsap_icon_cache_get_path(wsap_icon_cache *cache,
                              const char *svg_path,
                              wui_tk_color color,
                              uint32_t size_px,
                              wui_tk_image_ref *out_ref);

/* Appends a file icon that borrows cache and follows wsap_icon_add_widget()
 * sizing. Falls back to a themed built-in icon if the pack has no usable SVG. */
void wsap_icon_add_file(wsap_icon_cache *cache,
                        const struct wsap_theme *theme,
                        struct wui_tk_widget *parent,
                        const char *name_or_path,
                        uint32_t size_px,
                        const char *slot_cls);

/* Appends a folder icon with the same sizing and cache lifetime as a file
 * icon. Tints the built-in fallback with fallback_tint. */
void wsap_icon_add_folder(wsap_icon_cache *cache,
                          const struct wsap_theme *theme,
                          struct wui_tk_widget *parent,
                          const char *name,
                          bool expanded,
                          wui_tk_color fallback_tint,
                          uint32_t size_px,
                          const char *slot_cls);

#endif /* WSAP_UI_ICONS_H */
