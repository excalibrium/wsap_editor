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

/* Host-level action emitted by wsap_vim_handle_key() for the editor view or workspace. */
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
    WSAP_VIM_ACT_DEFINITION,
    WSAP_VIM_ACT_DECLARATION,
    WSAP_VIM_ACT_IMPLEMENTATION,
    WSAP_VIM_ACT_TYPE_DEFINITION,
    WSAP_VIM_ACT_REFERENCES,
    WSAP_VIM_ACT_INSERT_LINE_ENDS, /* Place carets across the visual range for insertion. */
    WSAP_VIM_ACT_HOVER,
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
    enum wsap_vim_action_kind action;
    uint32_t arg;
    const char *text; /* Borrowed until the next search or wsap_vim_destroy. */
};

/* Modal editing state owns the last search and the current register. */
struct wsap_vim_state {
    bool enabled;
    bool any_delimiters; /* b and q select the nearest bracket or quote pair. */
    enum wsap_vim_mode mode;
    uint32_t pending_count;
    char pending_op;         /* Operator waiting for a range: d/c/y/>/<. */
    char pending_argument;   /* Key waiting for another character, e.g. g, f, i in yiw. */
    char last_find_char;
    bool last_find_fwd;
    bool last_find_till;
    char cmd_buf[128];
    size_t cmd_len;
    char *last_search;
    bool last_search_fwd;
    bool last_search_whole_word;
    char *yank_buf;
    /* Only explicit yanks publish text. Deleting or changing updates the register locally. */
    void (*on_yank)(void *ud, const char *text);
    void *yank_ud;
    size_t yank_len;
    bool yank_linewise;
    struct editor_edit_range yanked; /* What the last key yanked. Empty if it yanked nothing. */
    uint64_t visual_anchor;
    uint64_t visual_head; /* Character under the block, independent of selection direction. */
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

/* Convert an insertion position to a Normal-mode cursor on the same line. */
uint64_t wsap_vim_normal_offset(const struct editor_text *text, uint64_t off);

/* Return the visible character for a block cursor, or the insertion point
 * for ordinary editing. Does not change the selection used by edits. */
uint64_t wsap_vim_caret_offset(const struct wsap_vim_state *v, const struct editor_text *text,
                               const struct wsap_cursor *cursor);

/* Returns the status label for the current mode ("NORMAL", "INSERT", "VISUAL", "V-LINE",
 * or the live command-line buffer while in WSAP_VIM_COMMAND). Returns "" when disabled or NULL. */
const char *wsap_vim_status_label(const struct wsap_vim_state *v);

/* Processes one key or character event against doc and sel (struct wsap_cursor from
 * editor/multicursor.h). Returns consumed=false when disabled, when NULL pointers are passed,
 * or when Insert mode lets ordinary input pass through to the editor view. A read-only
 * document allows motions, searches, and yanks, and never enters Insert mode. */
struct wsap_vim_result wsap_vim_handle_key(struct wsap_vim_state *v,
                                           struct editor_document *doc,
                                           struct wsap_cursor *sel,
                                           uint32_t cp,
                                           enum wsap_vim_special_key special,
                                           bool ctrl, bool alt);

#endif /* WSAP_EDITOR_VIM_H */
