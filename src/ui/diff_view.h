#ifndef WSAP_UI_DIFF_VIEW_H
#define WSAP_UI_DIFF_VIEW_H

#include <stdbool.h>
#include <stdint.h>

#include "ide/diff.h"
#include "ui/editor/view.h"
#include "ui/icons/icons.h"

/* Read-only view of the changes in one or more files. Shows both versions side
 * by side or in one column, and hides long runs of unchanged lines. */
struct wsap_diff_view;

/* Where the changes come from, which decides what the toolbar offers. */
enum wsap_diff_origin {
    WSAP_DIFF_FROM_WORKTREE = 0, /* Not staged. Offers stage and discard. */
    WSAP_DIFF_FROM_INDEX,        /* Staged. Offers unstage. */
    WSAP_DIFF_FROM_COMMIT,       /* Shows the commit message. Offers no changes. */
    WSAP_DIFF_PREVIEW,           /* A proposed change, with no Git or file actions. */
};

enum wsap_diff_command {
    WSAP_DIFF_COMMAND_STAGE = 0, /* Unstages in a view of staged changes. */
    WSAP_DIFF_COMMAND_DISCARD,
    WSAP_DIFF_COMMAND_LINES, /* Applies only the selected rows or the changed line at the caret. */
};

/* What the owner does for the view. All calls run on the UI thread. */
struct wsap_diff_view_host {
    void *ud;
    /* The editor that has the caret changed, so commands have a new target. */
    void (*editor_changed)(void *ud, struct wsap_diff_view *view);
    /* The caret moved to another row. */
    void (*moved)(void *ud, struct wsap_diff_view *view);
    /* The user pressed a button for the current change. The owner can replace
     * the diff during the call. */
    void (*command)(void *ud, struct wsap_diff_view *view, enum wsap_diff_command command);
    /* The user asked for the file at a one-based line. */
    void (*open_file)(void *ud, const char *path, uint32_t line);
    /* The user chose a layout. */
    void (*layout_changed)(void *ud, bool split);
};

/* Maps a single selection or caret to changed source lines. Skips context,
 * headers and gaps. Returns false outside an editable Git diff or without changes. */
bool wsap_diff_view_selected_lines(const struct wsap_diff_view *view, struct wsap_diff_lines *lines);

/* Creates an empty view without a parent. Borrows theme, fonts, and icons.
 * Returns NULL on allocation failure. */
struct wsap_diff_view *wsap_diff_view_create(enum wsap_diff_origin origin, bool split,
                                             const struct wsap_diff_view_host *host,
                                             const wsap_theme *theme, wui_tk_font_session *fonts,
                                             wsap_icon_cache *icons, float font_size);

/* Destroys the widgets. An editor that is handling an event stays allocated
 * until the event ends. Accepts NULL. */
void wsap_diff_view_destroy(struct wsap_diff_view *view);

/* Returns the borrowed root widget. */
wui_tk_widget *wsap_diff_view_widget(struct wsap_diff_view *view);

/* Takes ownership of the contents of diff and resets it to zero. The first call
 * places the caret on the first change. Later calls keep the caret, the scroll
 * position, and expanded lines where the text still exists. Returns false and
 * keeps the old contents on allocation failure. */
bool wsap_diff_view_set_diff(struct wsap_diff_view *view, struct wsap_diff *diff);

/* Returns the borrowed contents. */
const struct wsap_diff *wsap_diff_view_diff(const struct wsap_diff_view *view);

/* Returns the editor that has the caret. */
wsap_editor_view *wsap_diff_view_editor(const struct wsap_diff_view *view);

/* Returns both editors for settings that apply to each. Index 0 shows the old
 * version, and is hidden in the one-column layout. */
wsap_editor_view *wsap_diff_view_side(const struct wsap_diff_view *view, int side);

/* Applies the options that the layout requires. Call after changing editor
 * settings. Lines wrap only in the one-column layout. */
void wsap_diff_view_sync(struct wsap_diff_view *view, bool soft_wrap);

/* Applies theme colors to both editors. */
void wsap_diff_view_set_theme(struct wsap_diff_view *view, const wsap_theme *theme);

/* Switches between two columns and one, and keeps the caret in view. */
void wsap_diff_view_set_split(struct wsap_diff_view *view, bool split);

/* Returns true while the view shows two columns. */
bool wsap_diff_view_split(const struct wsap_diff_view *view);

/* Moves the caret to the next or previous change and wraps around. Returns
 * false without a change to move to. */
bool wsap_diff_view_step(struct wsap_diff_view *view, int direction);

/* Shows all unchanged lines, or hides them again if none is hidden. */
void wsap_diff_view_toggle_unchanged(struct wsap_diff_view *view);

/* Finds the change that commands act on: the one at the caret, or the next one
 * below it. Returns the borrowed file and stores Git's hunk number, or
 * WSAP_DIFF_NONE for a file that changed without text. Returns NULL for an
 * empty diff. */
const struct wsap_diff_file *wsap_diff_view_current(const struct wsap_diff_view *view,
                                                    uint32_t *hunk);

/* Returns the file at the caret and stores its one-based line in the version
 * that the caret is in, or 0 on a row without one. NULL outside any file. */
const struct wsap_diff_file *wsap_diff_view_position(const struct wsap_diff_view *view,
                                                     uint32_t *line);

#endif /* WSAP_UI_DIFF_VIEW_H */
