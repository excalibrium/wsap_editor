#ifndef WSAP_UI_ICONS_H
#define WSAP_UI_ICONS_H

#include <stdint.h>

#include <wui_tk/color.h>
#include <wui_tk/scene.h>

struct wui_tk_widget;
struct wui_tk_button;
struct wui_tk_label;
struct wui_tk_paint_context;
struct wsap_theme;
struct wsap_icon_pack;

/* Built-in icons shared by the toolbar, tabs, panels and editor. */
typedef enum wsap_icon_id {
    WSAP_ICON_NONE = -1,
    WSAP_ICON_CHEVRON_RIGHT,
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
    WSAP_ICON_DIFF,
    WSAP_ICON_FILE_LOCK,
    WSAP_ICON_FILE_CONFIG,
    WSAP_ICON_FILE_ARCHIVE,
    WSAP_ICON_FILE_GEAR,
    WSAP_ICON_FILE_MARKDOWN,
    WSAP_ICON_FILE_NOTEBOOK,
    WSAP_ICON_FILE_TABLE,
    WSAP_ICON_DIAGNOSTICS,
    WSAP_ICON_FILE_PLUS,
    WSAP_ICON_FOLDER_PLUS,
    WSAP_ICON_FOLDER_MINUS,
    WSAP_ICON_REFRESH,
    WSAP_ICON_COLLAPSE,
    WSAP_ICON_EXPAND,
    WSAP_ICON_CLOSE,
    WSAP_ICON_PLUS,
    WSAP_ICON_MINUS,
    WSAP_ICON_SIDEBAR,
    WSAP_ICON_SIDEBAR_OFF,
    WSAP_ICON_KEYMAP,
    WSAP_ICON_PINNED,
    WSAP_ICON_PALETTE,
    WSAP_ICON_MINIMIZE,
    WSAP_ICON_MAXIMIZE,
    WSAP_ICON_RESTORE,
    WSAP_ICON_ARROW_UP,
    WSAP_ICON_ARROW_DOWN,
    WSAP_ICON_DEBUG,
    WSAP_ICON_PLAY,
    WSAP_ICON_CONTINUE,
    WSAP_ICON_PAUSE,
    WSAP_ICON_STOP,
    WSAP_ICON_STEP_OVER,
    WSAP_ICON_STEP_INTO,
    WSAP_ICON_STEP_OUT,
    WSAP_ICON_RESTART,
    WSAP_ICON_SEARCH,
    WSAP_ICON_FILTER,
    WSAP_ICON_EDIT,
    WSAP_ICON_TRASH,
    WSAP_ICON_SPLIT,
    WSAP_ICON_OUTLINE,
    WSAP_ICON_MENU,
    WSAP_ICON_ROOTS,
    WSAP_ICON_CONSOLE,
    WSAP_ICON_PROBLEMS,
    WSAP_ICON_CALL_HIERARCHY,
    WSAP_ICON_OPEN_IN_TAB,
    WSAP_ICON_CASE_SENSITIVE,
    WSAP_ICON_WHOLE_WORD,
    WSAP_ICON_REGEX,
    WSAP_ICON_LIGHTBULB,
    WSAP_ICON_CHEVRON_RIGHT_SMALL,
    WSAP_ICON_CHEVRON_DOWN_SMALL,
    WSAP_ICON_ARROW_LEFT,
    WSAP_ICON_ARROW_RIGHT,
    WSAP_ICON_PANEL,
    WSAP_ICON_PANEL_OFF,
    WSAP_ICON_RIGHT_SIDEBAR,
    WSAP_ICON_RIGHT_SIDEBAR_OFF,
    WSAP_ICON_CLEAR_ALL,
    WSAP_ICON_REPLACE_ALL,
    WSAP_ICON_SEARCH_STOP,
    WSAP_ICON_EYE,
    WSAP_ICON_CHECK,
    WSAP_ICON_SOURCE_CONTROL,
    WSAP_ICON_GIT_FETCH,
    WSAP_ICON_GIT_PULL,
    WSAP_ICON_GIT_PUSH,
    WSAP_ICON_GIT_STASH,
    WSAP_ICON_OPEN_FILE,
    WSAP_ICON_DISCARD,
    WSAP_ICON_COPY,
    WSAP_ICON_HISTORY,
    WSAP_ICON_PRESERVE_CASE,
    WSAP_ICON_SYMBOL_CLASS,
    WSAP_ICON_SYMBOL_CONSTANT,
    WSAP_ICON_SYMBOL_ENUM,
    WSAP_ICON_SYMBOL_ENUM_MEMBER,
    WSAP_ICON_SYMBOL_EVENT,
    WSAP_ICON_SYMBOL_FIELD,
    WSAP_ICON_SYMBOL_INTERFACE,
    WSAP_ICON_SYMBOL_KEYWORD,
    WSAP_ICON_SYMBOL_METHOD,
    WSAP_ICON_SYMBOL_NAMESPACE,
    WSAP_ICON_SYMBOL_OPERATOR,
    WSAP_ICON_SYMBOL_PARAMETER,
    WSAP_ICON_SYMBOL_PROPERTY,
    WSAP_ICON_SYMBOL_STRING,
    WSAP_ICON_SYMBOL_STRUCTURE,
    WSAP_ICON_SYMBOL_VARIABLE,
    WSAP_ICON_BEAKER,
    WSAP_ICON_PASS_FILLED,
    WSAP_ICON_SKIP,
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

/* Draws an icon at the center of box in widget-local device pixels.
 * Returns false if the icon is unavailable so the caller can draw a fallback. */
bool wsap_icon_paint(wsap_icon_cache *cache, struct wui_tk_paint_context *paint,
                     wsap_icon_id id, wui_tk_rect2i box, wui_tk_color color);

/* Sets a centered 16 logical pixel icon on a button, or 12 for a small
 * chevron. Keeps the button's text, tooltip and input behavior. The button
 * borrows cache until destruction.
 * Pass WSAP_ICON_NONE to restore the text, or NULL for cache to use the
 * toolkit's fallback icon. */
void wsap_icon_set_button(wsap_icon_cache *cache, struct wui_tk_button *button, wsap_icon_id id);

/* Displays the close icon on hover and keyboard focus. For a modified tab,
 * pass the workspace accent to draw a dot at rest. The cache copies the
 * accent for all modified tabs. Pass NULL for mark to keep the icon visible. */
void wsap_icon_set_tab_close(wsap_icon_cache *cache, struct wui_tk_button *button,
                             const wui_tk_color *mark);

/* Adds a button with an icon and a caption to an empty stack. The stack owns
 * both layers and borrows cache. Set the returned button's action and style.
 * If caption is non-NULL, it receives the label for subsequent text changes. */
struct wui_tk_button *wsap_icon_label_button(wsap_icon_cache *cache, struct wui_tk_widget *stack,
                                             wsap_icon_id id, wui_tk_color color,
                                             const char *name, const char *text,
                                             struct wui_tk_label **caption);

/* Maps a filename or path to a semantic file icon and theme-tinted color.
 * Strips directory prefixes before matching extensions and exact names. */
void wsap_icon_for_file(const struct wsap_theme *theme,
                        const char *name_or_path,
                        wsap_icon_id *out_id,
                        wui_tk_color *out_color);

/* Maps a kind of enum wsap_symbol_kind to its icon and syntax color. */
void wsap_icon_for_symbol(const struct wsap_theme *theme,
                          uint8_t kind,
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
