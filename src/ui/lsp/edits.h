#ifndef WSAP_UI_LSP_EDITS_H
#define WSAP_UI_LSP_EDITS_H

#include "ui/workspace.h"

/* Converts a UTF-16 edit list to ordered replacements in the original text.
 * Returns an owned array that borrows the replacement strings, or NULL on
 * invalid or overlapping ranges. When caret is supplied, the last edit in
 * server order must contain it. On success caret follows that insertion. */
struct editor_replacement *wsap_lsp_plan_edits(const struct editor_text *text,
                                               const wsap_lsp_text_edit *edits, size_t count,
                                               size_t *used, uint64_t *caret);

/* Adds the changed rows of a code action to the popup preview. */
void wsap_preview_code_action(wsap_ide *ide, const wsap_editor_view *active,
                              const wsap_lsp_workspace_edit *edit, struct wsap_change_preview *out);

/* Applies a chosen code action and reports skipped files in the editor. */
void wsap_apply_code_action(wsap_ide *ide, const wsap_lsp_workspace_edit *edit);

/* Applies an in-file rename or opens an all-files review. Copies proposed
 * changes and rechecks file identity, revisions, and text before accepting. */
void wsap_review_rename(wsap_ide *ide, const wsap_editor_view *source,
                        const wsap_lsp_workspace_edit *edit);

#endif
