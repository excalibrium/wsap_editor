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
    WSAP_VIM_ACT_UNDO,        /* u */
    WSAP_VIM_ACT_REDO,        /* Ctrl+R */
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
    char text[128];
};

/* Self-contained modal editing state with zero heap allocations. */
struct wsap_vim_state {
    bool enabled;
    enum wsap_vim_mode mode;
    uint32_t pending_count;
    char pending_op;          /* 0, 'd', 'c', 'y', '>', '<', 'g', 'f', 'F', 't', 'T', 'r', 'Z' */
    char pending_textobj;     /* 0, 'i', 'a' */
    char last_find_char;
    bool last_find_fwd;
    bool last_find_till;
    char cmd_buf[128];
    size_t cmd_len;
    char last_search[128];
    bool last_search_fwd;
    char yank_buf[4096];
    size_t yank_len;
    bool yank_linewise;
    size_t visual_anchor;
    bool active_reg_valid;
};

/* Initializes v to a disabled Normal-mode state. Accepts NULL safely. */
void wsap_vim_init(struct wsap_vim_state *v);

/* Enables or disables Vim mode, resetting mode and pending operators to Normal. Accepts NULL. */
void wsap_vim_set_enabled(struct wsap_vim_state *v, bool enabled);

/* Returns the status label for the current mode ("NORMAL", "INSERT", "VISUAL", "V-LINE",
 * or the live command-line buffer while in WSAP_VIM_COMMAND). Returns "" when disabled or NULL. */
const char *wsap_vim_status_label(const struct wsap_vim_state *v);

/* Processes one key or character event against doc and sel (struct wsap_cursor from
 * editor/multicursor.h). Returns consumed=false when disabled, when NULL pointers are passed,
 * or when Insert mode lets ordinary input pass through to the editor view. */
struct wsap_vim_result wsap_vim_handle_key(struct wsap_vim_state *v,
                                           struct editor_document *doc,
                                           struct wsap_cursor *sel,
                                           uint32_t cp,
                                           enum wsap_vim_special_key special,
                                           bool ctrl, bool alt);

#endif /* WSAP_EDITOR_VIM_H */
