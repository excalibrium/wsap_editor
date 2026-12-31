#ifndef WSAP_UI_REVIEW_H
#define WSAP_UI_REVIEW_H

#include "ui/workspace.h"

/* One list of files or revisions. The review owns data. Describe writes a
 * short label, preview fills one owned diff file, and apply revalidates the
 * underlying documents after the user accepts the review. */
struct wsap_review_source {
    void *data;
    size_t count, selected;
    wsap_icon_id icon;
    void (*describe)(void *data, size_t index, char *label, size_t capacity);
    bool (*preview)(void *data, size_t index, struct wsap_diff_file *file);
    void (*apply)(void *data, size_t index);
    void (*destroy)(void *data);
};

struct wsap_review;

/* Builds a text diff in a zeroed file. Takes ownership of both input strings
 * even on failure. The caller clears the file with wsap_diff_file_clear. */
bool wsap_review_compare(struct wsap_diff_file *file, const char *path,
                         char *before, size_t before_size, char *after, size_t after_size);

/* Shows a review with file navigation and a read-only diff. Consumes the
 * source even when no preview can be built. Strings are copied. */
bool wsap_review_open(wsap_ide *ide, const char *title, const char *message,
                      const char *accept, struct wsap_review_source source);

/* Mounts the retained review widgets under the modal list. */
void wsap_review_mount(struct wsap_review *review, wui_tk_widget *parent);

/* Detaches the retained widgets before rebuilding a dialog. Accepts NULL. */
void wsap_review_detach(struct wsap_review *review);

/* Previews a different entry. A nonzero edge selects the first or last
 * entry. A zero edge moves by delta and clamps at the ends. */
void wsap_review_move(struct wsap_review *review, int delta, int edge);

/* Closes the view, optionally applies the selection, then destroys the model.
 * Accepts NULL. */
void wsap_review_finish(struct wsap_review *review, bool apply);

#endif
