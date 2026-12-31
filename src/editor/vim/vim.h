#ifndef WSAP_EDITOR_VIM_H
#define WSAP_EDITOR_VIM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "editor/document.h"
#include "editor/multicursor.h"

/* Operating mode of the modal Vim key engine. */
enum wsap_vim_mode {
    WSAP_VIM_NORMAL = 0,
    WSAP_VIM_INSERT = 1,
    WSAP_VIM_VISUAL = 2,
    WSAP_VIM_VISUAL_LINE = 3,
    WSAP_VIM_COMMAND = 4,
};

/* What the host has to do after a key. The engine changes text and cursors
 * itself. */
enum wsap_vim_action_kind {
    WSAP_VIM_ACT_NONE = 0,
    WSAP_VIM_ACT_WRITE,       /* :w */
    WSAP_VIM_ACT_QUIT,        /* :q */
    WSAP_VIM_ACT_WRITE_QUIT,  /* :wq / :x / ZZ */
    WSAP_VIM_ACT_FORCE_QUIT,  /* :q! / ZQ */
    WSAP_VIM_ACT_GOTO_LINE,   /* :<num> (arg = 1-based line) */
    WSAP_VIM_ACT_SEARCH,      /* / or ? (text = pattern, arg = 1 fwd / (uint32_t)-1 back) */
    WSAP_VIM_ACT_WORD_SEARCH, /* *, #, g*, g# */
    WSAP_VIM_ACT_REPEAT_SEARCH, /* n, N */
    WSAP_VIM_ACT_ESCAPE,
    WSAP_VIM_ACT_UNDO,        /* u */
    WSAP_VIM_ACT_REDO,        /* Ctrl+R */
    WSAP_VIM_ACT_JUMP,        /* Completed jump within the buffer. */
    WSAP_VIM_ACT_COMMAND,     /* Run the action named text, arg times, with the JSON in args. */
    WSAP_VIM_ACT_UNKNOWN,     /* The command line does not know the command in text. */
    WSAP_VIM_ACT_TAB,         /* 3gt (arg = 1-based tab) */
    WSAP_VIM_ACT_HUNK,        /* do dO dp du dU (arg = the second key) */
    WSAP_VIM_ACT_OPEN_URL,    /* gx */
    WSAP_VIM_ACT_OPEN_FILE,   /* gf */
    WSAP_VIM_ACT_INSERT_LINE_ENDS,   /* Place carets across the visual range for insertion. */
    WSAP_VIM_ACT_INSERT_LINE_STARTS,
    WSAP_VIM_ACT_SCROLL,         /* Scroll by delta lines. */
    WSAP_VIM_ACT_SCROLL_COLUMNS, /* Scroll by delta columns, or half views if arg is 1. */
    WSAP_VIM_ACT_SCROLL_CARET,   /* Put the caret line at the top (0), center (1), or bottom (2). */
};

/* Non-printable control key passed to wsap_vim_handle_key(). */
enum wsap_vim_special_key {
    WSAP_VIM_KEY_NONE = 0,
    WSAP_VIM_KEY_ESC = 1,
    WSAP_VIM_KEY_ENTER = 2,
    WSAP_VIM_KEY_BACKSPACE = 3,
};

/* Outcome returned by wsap_vim_handle_key(). */
struct wsap_vim_result {
    bool consumed;
    bool collapse; /* The key acted on the primary cursor only. The others must go. */
    enum wsap_vim_action_kind action;
    uint32_t arg;
    int32_t delta;
    const char *text; /* Borrowed until the next key or wsap_vim_destroy. */
    const char *args; /* Static, or NULL. */
};

/* Positions that follow the text. The first ones stay before text that is
 * inserted at them. */
enum wsap_vim_mark {
    WSAP_VIM_MARK_INSERT_START,
    WSAP_VIM_MARK_EXCHANGE_START,
    WSAP_VIM_MARK_STAY,
    WSAP_VIM_MARK_INSERT_END = WSAP_VIM_MARK_STAY,
    WSAP_VIM_MARK_EXCHANGE_END,
    WSAP_VIM_MARK_LAST_INSERT,
    WSAP_VIM_MARK_VISUAL_ANCHOR,
    WSAP_VIM_MARK_VISUAL_HEAD,
    WSAP_VIM_MARK_CHANGES,
    WSAP_VIM_MARK_COUNT = WSAP_VIM_MARK_CHANGES + 32,
};

#define WSAP_VIM_REPEAT_KEYS 16u

struct wsap_vim_key {
    uint32_t cp;
    enum wsap_vim_special_key special;
    bool ctrl;
};

/* The size of a Visual selection, for a repeat at another place. */
struct wsap_vim_shape {
    enum wsap_vim_mode mode; /* Normal if there was no selection. */
    uint32_t lines;          /* Line breaks inside the selection. */
    uint64_t length;         /* Characters, or bytes on the last of several lines. */
};

/* A change that . repeats: its keys, and the text typed in Insert mode. */
struct wsap_vim_change {
    struct wsap_vim_key keys[WSAP_VIM_REPEAT_KEYS];
    size_t key_count;
    uint32_t count;
    struct wsap_vim_shape shape;
};

struct wsap_vim_piece {
    size_t start, length;
};

/* What yanks, deletes, and changes keep for a put. Release the members with
 * wsap_vim_register_clear(). */
struct wsap_vim_register {
    char *bytes; /* NUL-terminated, or NULL. */
    size_t length;
    bool linewise;
    /* The part of each cursor in bytes. Empty after a yank with one cursor. */
    struct wsap_vim_piece *pieces;
    size_t piece_count;
};

/* Modal editing state owns the last search and a register. */
struct wsap_vim_state {
    bool enabled;
    bool any_delimiters; /* b selects the nearest bracket pair, not parentheses. */
    enum wsap_vim_mode mode;
    uint32_t pending_count;
    uint32_t op_count;       /* Count before the operator. It multiplies pending_count. */
    char pending_op;         /* Operator waiting for a range. See enum operator in vim.c. */
    char pending_argument;   /* Key waiting for another character, e.g. g, f, i in yiw. */
    char surround;           /* Delimiter that cs replaces. */
    char last_find_char;
    bool last_find_fwd;
    bool last_find_till;
    char cmd_buf[128];
    size_t cmd_len;
    char *last_search;
    bool last_search_fwd;
    bool last_search_whole_word;
    struct wsap_vim_register own;
    struct wsap_vim_register *shared; /* Borrowed. Replaces own if it is not NULL. */
    /* With system_clipboard, every write to the register also goes to on_yank,
     * and p in Visual mode leaves the register alone. The host has to pass the
     * clipboard to wsap_vim_set_register() before a key that
     * wsap_vim_reads_register() names. */
    bool system_clipboard;
    void (*on_yank)(void *ud, const char *text);
    void *yank_ud;
    /* What the last key yanked or marked. Empty if it did neither. */
    struct editor_edit_range *yanked;
    size_t yanked_count;
    size_t yanked_capacity;
    uint64_t visual_anchor;
    uint64_t visual_head; /* Character under the block, independent of selection direction. */

    /* Borrowed, and set by the host before a key. syntax can be NULL. It must
     * describe the current text whenever pending_argument is set. */
    struct wsap_syntax *syntax;
    const struct editor_language *language; /* For new lines and > and <. Can be NULL. */
    struct wsap_line_gaps gaps; /* Keeps the visible column when j and k change the line. */
    const struct editor_folds *folds; /* A collapsed section counts as one line. Can be NULL. */
    uint32_t view_first; /* First and last visible line. */
    uint32_t view_last;

    uint64_t mark_offsets[WSAP_VIM_MARK_COUNT];
    struct editor_marks marks;
    size_t change_count; /* Used change marks, and the one that g; reached. */
    size_t change_at;
    bool has_last_insert;
    enum wsap_vim_mode last_visual; /* Normal if there is no selection for gv. */
    bool exchange;
    bool exchange_linewise;

    struct wsap_vim_change change;    /* The command that is being typed. */
    struct wsap_vim_change repeat;
    char *repeat_text;
    size_t repeat_length;
    uint32_t insert_count; /* 3i inserts its text three times. */
    size_t insert_undo;    /* Undo mark of the command that entered Insert mode. */
    uint64_t insert_revision;
};

static inline bool wsap_vim_is_visual(const struct wsap_vim_state *v)
{
    return v && v->enabled && (v->mode == WSAP_VIM_VISUAL || v->mode == WSAP_VIM_VISUAL_LINE);
}

static inline bool wsap_vim_is_normal(const struct wsap_vim_state *v)
{
    return v && v->enabled && v->mode == WSAP_VIM_NORMAL;
}

/* Initializes v to a disabled Normal-mode state. Accepts NULL safely. */
void wsap_vim_init(struct wsap_vim_state *v);
void wsap_vim_destroy(struct wsap_vim_state *v);

/* Enables or disables Vim mode, resetting mode and pending operators to Normal. Accepts NULL. */
void wsap_vim_set_enabled(struct wsap_vim_state *v, bool enabled);

/* Frees the text of reg and leaves it empty. Accepts NULL. */
void wsap_vim_register_clear(struct wsap_vim_register *reg);

/* Copies text from the system clipboard into the register. Text that ends with
 * a line break becomes whole lines. Does nothing if the register already put
 * the same text there, or if length is 0. */
void wsap_vim_set_register(struct wsap_vim_state *v, const char *text, size_t length);

/* Returns true if cp starts a command that reads the register: p, P, gR, or .
 * after one of them. Accepts NULL. */
bool wsap_vim_reads_register(const struct wsap_vim_state *v, uint32_t cp);

/* Convert an insertion position to a Normal-mode cursor on the same line. */
uint64_t wsap_vim_normal_offset(const struct editor_text *text, uint64_t off);

/* Returns the character under the block caret of a selection. */
uint64_t wsap_vim_selection_caret(const struct editor_text *text, const struct wsap_cursor *cursor);

/* Return the visible character for the primary block cursor, or the insertion point
 * for ordinary editing. Does not change the selection used by edits. */
uint64_t wsap_vim_caret_offset(const struct wsap_vim_state *v, const struct editor_text *text,
                               const struct wsap_cursor *cursor);

/* Returns the status label for the current mode ("NORMAL", "INSERT", "VISUAL", "V-LINE",
 * or the live command-line buffer while in WSAP_VIM_COMMAND). Returns "" when disabled or NULL. */
const char *wsap_vim_status_label(const struct wsap_vim_state *v);

/* Processes one key at every cursor. The items must be sorted and must not
 * overlap. The caller merges those that meet afterward. Returns consumed=false
 * when disabled, when NULL pointers are passed, or when Insert mode lets
 * ordinary input pass through to the editor view. A read-only document allows
 * motions, searches, and yanks, and never enters Insert mode. */
struct wsap_vim_result wsap_vim_handle_keys(struct wsap_vim_state *v,
                                            struct editor_document *doc,
                                            struct wsap_cursor *items, size_t count, size_t primary,
                                            uint32_t cp, enum wsap_vim_special_key special,
                                            bool ctrl, bool alt);

/* Processes one key at a single cursor. */
struct wsap_vim_result wsap_vim_handle_key(struct wsap_vim_state *v,
                                           struct editor_document *doc,
                                           struct wsap_cursor *sel,
                                           uint32_t cp,
                                           enum wsap_vim_special_key special,
                                           bool ctrl, bool alt);

/* Follows the selections after the host changed them: Visual mode for a range,
 * and Normal mode without one. After an edit, Visual line mode stays and selects
 * whole lines again. Does nothing in Insert mode. */
void wsap_vim_follow_selections(struct wsap_vim_state *v, const struct editor_text *text,
                                struct wsap_cursors *cursors, bool edited);

/* Lets the host move Visual selections like carets. Opening one puts its ends on
 * its first and last character, and closing it selects those characters. A move
 * to the end of a word starts and stops after a character, so set past for it. */
void wsap_vim_open_selections(const struct wsap_vim_state *v, const struct editor_text *text,
                              struct wsap_cursors *cursors, bool past);
void wsap_vim_close_selections(struct wsap_vim_state *v, const struct editor_text *text,
                               struct wsap_cursors *cursors, bool past);

/* Returns the name of the index-th action that a key or a command can request
 * with WSAP_VIM_ACT_COMMAND, or NULL after the last one. */
const char *wsap_vim_command_name(size_t index);

#endif /* WSAP_EDITOR_VIM_H */
