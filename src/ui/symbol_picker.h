#ifndef WSAP_UI_SYMBOL_PICKER_H
#define WSAP_UI_SYMBOL_PICKER_H

#include <wui_tk/custom.h>

#include "ui/workspace.h"

/* Shared by virtualized layout, hit testing and painting. */
wui_tk_text_spec wsap_picker_font(const wsap_ide *ide);
float wsap_picker_row_height(const wsap_ide *ide);

/* Paint the text after any file or pin icons. Matches are UTF-8 byte offsets
 * into the label, or into the detail for a path-only or description match. */
void wsap_picker_row_text(const wsap_ide *ide, const wui_tk_widget *widget,
                          wui_tk_canvas *canvas, wui_tk_rect2f box,
                          const wsap_picker_entry *entry, bool detail_match,
                          const uint32_t *matches, size_t count);

/* Paints a file on one line: its name, then its folder, which loses its start
 * when the row is too narrow. The name starts at offset name of path, and the
 * label begins with it. Matches are byte offsets into path. */
void wsap_picker_file_text(const wsap_ide *ide, const wui_tk_widget *widget,
                           wui_tk_canvas *canvas, wui_tk_rect2f box, const char *label,
                           const char *path, size_t name, const uint32_t *matches, size_t count);

/* Creates a non-editable source pane owned by parent. */
wui_tk_widget *wsap_symbol_preview_new(wui_tk_widget *parent, wsap_ide *ide);

/* Center on a source location without opening a workspace tab. A null entry
 * clears the preview when there are no matching results. The scroll position
 * stays while the same location of an unchanged file is shown. */
void wsap_symbol_preview_update(wui_tk_widget *widget, const wsap_picker_entry *entry);

#endif
