#ifndef WSAP_EDITOR_SHELL_STATUS_BAR_H
#define WSAP_EDITOR_SHELL_STATUS_BAR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ui/widget.h"

/* The status bar widget. It shows the file name, the caret position, the
 * encoding, the line ending, and the modified flag. A caller sets the fields.
 * The widget makes no choice about the document. */

#define UI_STATUS_BAR_TEXT_MAX 512

struct ui_status_state;

struct ui_status_bar {
    struct ui_widget widget;
    /* The widget allocates this state on first use. An all-zero bar is a
     * valid empty bar. */
    struct ui_status_state *state;
};

/* Sets the values of `bar`. */
void ui_status_bar_init(struct ui_status_bar *bar);
/* Destroys the widget of `bar`. */
void ui_status_bar_clear(struct ui_status_bar *bar);
/* Returns the widget of `bar`. A NULL bar gives NULL. */
struct ui_widget *ui_status_bar_widget(struct ui_status_bar *bar);

/* Sets the file name or path. The status bar shows the last path component
 * and shows "Untitled" for a NULL name. */
void ui_status_bar_set_name(struct ui_status_bar *bar, const char *name);
/* Sets the caret position. `line` and `column` count from zero. The status
 * bar shows them from one. */
void ui_status_bar_set_caret(struct ui_status_bar *bar, uint32_t line,
                             uint32_t column);
/* Sets the encoding name, such as "UTF-8". A NULL value shows "UTF-8". */
void ui_status_bar_set_encoding(struct ui_status_bar *bar,
                                const char *encoding);
/* Sets the line ending name, such as "LF" or "CRLF". A NULL value shows
 * "LF". */
void ui_status_bar_set_line_ending(struct ui_status_bar *bar,
                                   const char *ending);
/* Sets the modified flag. A modified document shows a star after the file
 * name. */
void ui_status_bar_set_modified(struct ui_status_bar *bar, bool modified);

/* Writes the status line to `out`. The line has the form
 * "name[*]  Ln L, Col C  encoding  ending". Returns the length of the line
 * without its terminator. A small buffer cuts the name first, on a code point
 * boundary. The fixed fields stay. */
size_t ui_status_bar_text(const struct ui_status_bar *bar, char *out,
                          size_t capacity);
/* The preferred height of the bar in pixels. It resolves the height rule of
 * the bar, with a fallback of two text rows, and it adds the padding and the
 * border. */
int ui_status_bar_height(const struct ui_status_bar *bar);

#endif
