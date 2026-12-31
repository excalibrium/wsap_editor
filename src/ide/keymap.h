#ifndef WSAP_IDE_KEYMAP_H
#define WSAP_IDE_KEYMAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ide/actions.h"

/* Modifier bit flags stored in wsap_keystroke.mods. */
#define WSAP_MOD_SHIFT (1u << 0)
#define WSAP_MOD_CTRL  (1u << 1)
#define WSAP_MOD_ALT   (1u << 2)
#define WSAP_MOD_SUPER (1u << 3)
#define WSAP_MOD_FN    (1u << 4)

/* Maximum number of strokes in a single chord binding. */
#define WSAP_KEYMAP_MAX_CHORD 4u

/* Logical non-modifier key kinds recognized by the keymap parser and matcher. */
typedef enum wsap_key_kind {
    WSAP_KEY_KIND_NONE = 0,
    WSAP_KEY_CHAR,
    WSAP_KEY_ENTER,
    WSAP_KEY_ESCAPE,
    WSAP_KEY_TAB,
    WSAP_KEY_BACKSPACE,
    WSAP_KEY_DELETE,
    WSAP_KEY_INSERT,
    WSAP_KEY_UP,
    WSAP_KEY_DOWN,
    WSAP_KEY_LEFT,
    WSAP_KEY_RIGHT,
    WSAP_KEY_HOME,
    WSAP_KEY_END,
    WSAP_KEY_PAGE_UP,
    WSAP_KEY_PAGE_DOWN,
    WSAP_KEY_SPACE,
    WSAP_KEY_F1,
    WSAP_KEY_F2,
    WSAP_KEY_F3,
    WSAP_KEY_F4,
    WSAP_KEY_F5,
    WSAP_KEY_F6,
    WSAP_KEY_F7,
    WSAP_KEY_F8,
    WSAP_KEY_F9,
    WSAP_KEY_F10,
    WSAP_KEY_F11,
    WSAP_KEY_F12,
    WSAP_KEY_F13,
    WSAP_KEY_F14,
    WSAP_KEY_F15,
    WSAP_KEY_F16,
    WSAP_KEY_F17,
    WSAP_KEY_F18,
    WSAP_KEY_F19,
    WSAP_KEY_F20,
    WSAP_KEY_F21,
    WSAP_KEY_F22,
    WSAP_KEY_F23,
    WSAP_KEY_F24,
    WSAP_KEY_OPEN,
    WSAP_KEY_NEW,
    WSAP_KEY_SAVE,
    WSAP_KEY_FIND,
    WSAP_KEY_CUT,
    WSAP_KEY_COPY,
    WSAP_KEY_PASTE,
    WSAP_KEY_UNDO,
    WSAP_KEY_REDO,
    WSAP_KEY_BACK,
    WSAP_KEY_FORWARD,
    WSAP_KEY_MENU,
} wsap_key_kind;

/* Normalized representation of one key press with modifier bits. */
typedef struct wsap_keystroke {
    uint32_t codepoint;
    uint16_t key_kind;
    uint8_t mods;
} wsap_keystroke;

/* Key-value pair evaluated by keymap context predicates (`key == val`). */
typedef struct wsap_ctx_kv {
    const char *key;
    const char *value;
} wsap_ctx_kv;

/* Scope state passed to context predicate evaluation. */
typedef struct wsap_context_env {
    /* Active boolean scope flags (for example, "Editor" or "not_editing"). */
    const char *const *flags;
    size_t flag_count;
    /* Key-value attributes for equality and comparison predicates. */
    const wsap_ctx_kv *kv;
    size_t kv_count;
    /* Optional entry of flags that names the scope around the focused view, such as "Pane"
     * around "Editor". A built-in binding that needs this flag does not replace a binding of
     * the focused view, even if it loads later. */
    const char *enclosing_flag;
    /* Optional enclosing scope consulted by descendant (`Parent > Child`) rules. */
    const struct wsap_context_env *parent;
    /* Optional dynamic flag lookup callback used when flags do not contain name. */
    bool (*has_flag)(const char *name, void *user);
    /* Optional dynamic value lookup callback used when kv does not contain key. */
    const char *(*get_value)(const char *key, void *user);
    /* Caller context pointer forwarded to has_flag and get_value. */
    void *user;
} wsap_context_env;

/* Outcome returned by wsap_keymap_resolve for a key sequence. */
typedef enum wsap_key_match_result {
    WSAP_KEY_NONE = 0,
    WSAP_KEY_PENDING,
    WSAP_KEY_MATCH,
} wsap_key_match_result;

/* Candidate continuation stroke returned when a chord prefix is pending. */
typedef struct wsap_key_hint {
    wsap_keystroke next_stroke;
    wsap_action_id action_id;
    const char *action_name;
    const char *label;
    bool is_prefix;
} wsap_key_hint;

/* Binding metadata for WSAP_KEY_MATCH. On WSAP_KEY_NONE, unbound distinguishes
 * a deliberate unbinding from a key that has no entry in the current context. */
typedef struct wsap_key_match {
    wsap_action_id action_id;
    const char *action_name;
    const char *arg_json;
    const char *context;
    size_t binding_index;
    bool unbound;
} wsap_key_match;

/* One parsed binding stored inside a wsap_keymap instance. */
typedef struct wsap_keybinding {
    wsap_keystroke strokes[WSAP_KEYMAP_MAX_CHORD];
    size_t stroke_count;
    wsap_action_id action_id;
    const char *action_name;
    char *arg_json;
    const char *context;
    bool is_unbind;
    bool is_user;
} wsap_keybinding;

/* Opaque parsed context predicate expression. */
typedef struct wsap_context_expr wsap_context_expr;

/* Opaque container holding loaded default and user key bindings plus diagnostics. */
typedef struct wsap_keymap wsap_keymap;

/* Parses a single keystroke string (for example, "ctrl-shift-p" or "-") into out.
 * Maps "secondary" to WSAP_MOD_SUPER on macOS and WSAP_MOD_CTRL elsewhere.
 * Returns false if text is NULL, empty, or contains an unrecognized key token. */
bool wsap_keystroke_parse(const char *text, wsap_keystroke *out);

/* Parses a whitespace-separated chord sequence of up to WSAP_KEYMAP_MAX_CHORD
 * strokes into out. Sets *out_count on success. Returns false on invalid input. */
bool wsap_chord_parse(const char *text,
                      wsap_keystroke out[WSAP_KEYMAP_MAX_CHORD],
                      size_t *out_count);

/* Returns true when a and b encode the same key_kind, codepoint, and mods. */
bool wsap_keystroke_equal(const wsap_keystroke *a, const wsap_keystroke *b);

/* Formats one keystroke into canonical lowercase notation in buf and returns
 * the number of bytes required excluding the terminating NUL. */
size_t wsap_keystroke_format(const wsap_keystroke *ks, char *buf, size_t buf_size);

/* Formats count chord strokes separated by spaces into buf and returns the
 * number of bytes required excluding the terminating NUL. */
size_t wsap_binding_format_keys(const wsap_keystroke *strokes,
                                size_t count,
                                char *buf,
                                size_t buf_size);

/* Compiles a Zed context expression supporting &&, ||, !, parentheses, >, ==,
 * !=, in, and <. Returns NULL on syntax error; when err_buf_size > 0, writes a
 * diagnostic message to err_buf. Release with wsap_context_expr_free. */
wsap_context_expr *wsap_context_expr_parse(const char *expr,
                                           char *err_buf,
                                           size_t err_buf_size);

/* Releases a compiled context expression. Accepts NULL. */
void wsap_context_expr_free(wsap_context_expr *expr);

/* Evaluates a compiled context expression against env. A NULL expr matches
 * every environment. */
bool wsap_context_expr_eval(const wsap_context_expr *expr,
                            const wsap_context_env *env);

/* Creates an empty keymap. Returns NULL on allocation failure. */
wsap_keymap *wsap_keymap_create(void);

/* Releases a keymap and all owned bindings and diagnostics. Accepts NULL. */
void wsap_keymap_destroy(wsap_keymap *km);

/* Parses a JSONC keymap buffer and appends its bindings to km. Sets is_user on
 * each appended binding. Returns false if data fails JSON parsing; individual
 * unknown non-excluded action names increment wsap_keymap_unknown_count. */
bool wsap_keymap_load_memory(wsap_keymap *km,
                             const char *data,
                             size_t len,
                             bool is_user,
                             char *err_buf,
                             size_t err_buf_size);

/* Reads and loads a JSONC keymap file from path. Returns false if the file
 * cannot be read or fails JSON parsing. */
bool wsap_keymap_load_file(wsap_keymap *km,
                           const char *path,
                           bool is_user,
                           char *err_buf,
                           size_t err_buf_size);

/* Loads the platform defaults from the development assets, the installed
 * assets, or the embedded keymap, in that order. Returns false on failure. */
bool wsap_keymap_load_defaults(wsap_keymap *km,
                               char *err_buf,
                               size_t err_buf_size);

/* Resolves pending_strokes followed by new_stroke within env. Last matching
 * binding in file order wins; a null action unbinds earlier matches. On
 * WSAP_KEY_PENDING, fills up to max_hints entries in out_pending_hints and
 * writes the total stored count to *hint_count when non-NULL. Returned string
 * pointers borrow memory owned by km until km is modified or destroyed. */
wsap_key_match_result wsap_keymap_resolve(const wsap_keymap *km,
                                          const wsap_keystroke *pending_strokes,
                                          size_t pending_count,
                                          const wsap_keystroke *new_stroke,
                                          const wsap_context_env *env,
                                          wsap_key_match *out_match,
                                          wsap_key_hint *out_pending_hints,
                                          size_t max_hints,
                                          size_t *hint_count);

/* Returns the total number of stored bindings in km. */
size_t wsap_keymap_count(const wsap_keymap *km);

/* Returns the binding at index, borrowed until the next change to km.
 * Returns NULL when index is out of range. */
const wsap_keybinding *wsap_keymap_get(const wsap_keymap *km, size_t index);

/* Returns the number of parse errors recorded across loaded keymap sources. */
size_t wsap_keymap_parse_errors(const wsap_keymap *km);

/* Returns the number of non-excluded action names not registered in actions.h. */
size_t wsap_keymap_unknown_count(const wsap_keymap *km);

/* Returns the unknown action name recorded at index, or NULL out of range. */
const char *wsap_keymap_unknown_name(const wsap_keymap *km, size_t index);

/* Returns the number of excluded proprietary/cloud bindings skipped on load. */
size_t wsap_keymap_skipped_excluded_count(const wsap_keymap *km);

/* Finds conflicts between defaults or between user bindings with identical
 * strokes and context. Skips unbinds and overridden defaults. Writes up to
 * max_out indices and returns the total found. */
size_t wsap_keymap_find_conflicts(const wsap_keymap *km,
                                  size_t *out_indices,
                                  size_t max_out);

/* Filters binding indices by case-insensitive substring match against action,
 * key text, or context, optionally restricting results to conflicting bindings.
 * Omits defaults that a user binding overrides in the same context. Writes up
 * to max_out indices and returns the total number of matches. */
size_t wsap_keymap_filter(const wsap_keymap *km,
                          const char *query,
                          bool conflicts_only,
                          size_t *out_indices,
                          size_t max_out);

/* Appends a binding to km. Pass NULL or "" for action_name to create an unbind
 * entry. Writes the new index to *out_index when non-NULL. Returns false on
 * invalid keys, an unknown action, invalid context syntax, or allocation failure. */
bool wsap_keymap_add_binding(wsap_keymap *km,
                             const char *context,
                             const char *keys,
                             const char *action_name,
                             const char *arg_json,
                             bool is_user,
                             size_t *out_index);

/* Replaces context, keys, action_name, and arg_json for the binding at index.
 * Returns false if index is out of range or any new field fails validation. */
bool wsap_keymap_edit_binding(wsap_keymap *km,
                              size_t index,
                              const char *context,
                              const char *keys,
                              const char *action_name,
                              const char *arg_json);

/* Removes the binding at index, shifting subsequent bindings down. Returns
 * false when index is out of range. */
bool wsap_keymap_remove_binding(wsap_keymap *km, size_t index);

/* Applies a user edit to the binding at index. Pass NULL for keys to delete
 * the binding. A default stays in the map under a user override or unbind.
 * Retains arguments when the action stays the same. On success, writes the
 * resulting user index to out_index if supplied, or SIZE_MAX after removing
 * a user entry. Returns false without changes on invalid input or failure. */
bool wsap_keymap_update_user_binding(wsap_keymap *km, size_t index, const char *context,
                                    const char *keys, const char *action_name, size_t *out_index);

/* Writes user bindings in order, grouping adjacent bindings by context.
 * Creates parent directories if missing. Returns false on I/O or JSON failure. */
bool wsap_keymap_save_user(const wsap_keymap *km, const char *path);

#endif /* WSAP_IDE_KEYMAP_H */
