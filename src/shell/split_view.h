#ifndef WSAP_EDITOR_SHELL_SPLIT_VIEW_H
#define WSAP_EDITOR_SHELL_SPLIT_VIEW_H

#include <stdbool.h>
#include <stddef.h>

#include "ui/widget.h"

/* The split-pane widget. It holds two or more panes and one draggable divider
 * between each pair of neighbours. A drag moves the divider and resizes the
 * two panes that it joins. The split keeps the minimum extent of each pane. */

/* How the split places its panes. A horizontal split puts the panes side by
 * side, so its dividers are vertical. */
enum ui_split_orientation {
    UI_SPLIT_HORIZONTAL = 0,
    UI_SPLIT_VERTICAL,
};

struct ui_split_state;

struct ui_split_view {
    struct ui_widget widget;
    /* The widget allocates this state on first use. An all-zero view is a
     * valid empty view. */
    struct ui_split_state *state;
};

/* Sets the values of `split`. */
void ui_split_view_init(struct ui_split_view *split);
/* Removes the panes and destroys the widget of `split`. The split owns no
 * pane, so the caller still owns and clears each pane. */
void ui_split_view_clear(struct ui_split_view *split);
/* Returns the widget of `split`. A NULL split gives NULL. */
struct ui_widget *ui_split_view_widget(struct ui_split_view *split);

/* Adds `pane` after the last pane. Returns false when the pane has a parent
 * or when memory is short. The split does not own `pane`. */
bool ui_split_view_add_pane(struct ui_split_view *split, struct ui_widget *pane);
size_t ui_split_view_pane_count(const struct ui_split_view *split);
/* Returns pane `index`, or NULL when the index is out of range. */
struct ui_widget *ui_split_view_pane(const struct ui_split_view *split,
                                     size_t index);

void ui_split_view_set_orientation(struct ui_split_view *split,
                                   enum ui_split_orientation orientation);
enum ui_split_orientation ui_split_view_orientation(
    const struct ui_split_view *split);

/* The area of divider `index`, which sits between pane `index` and pane
 * `index + 1`, in surface coordinates. Returns false when no such divider has
 * an area. */
bool ui_split_view_divider_rect(const struct ui_split_view *split, size_t index,
                                struct rect2i *out);

#endif
