#ifndef WSAP_UI_FONT_PICKER_H
#define WSAP_UI_FONT_PICKER_H

#include "ui/workspace.h"

/* Size draft owned by the font picker. Invalid input leaves the preview at
 * the last valid size and prevents confirmation. */
typedef struct wsap_font_picker {
    wui_tk_input *input;
    float size;
    wsap_font_unit unit;
    bool valid;
} wsap_font_picker;

/* Adds a size field displaying the logical pixel size in unit. The parent
 * owns the result. Returns NULL on allocation failure. */
wsap_font_picker *wsap_font_picker_new(wui_tk_widget *parent, wsap_ide *ide, float size,
                                       wsap_font_unit unit);

/* Copies the selected family for the pixel preview. Pass NULL when the
 * search has no matches. */
void wsap_font_picker_select(wsap_font_picker *picker, const char *family);

/* Focuses the size field and selects its contents. Accepts NULL. */
void wsap_font_picker_focus(wsap_font_picker *picker);

#endif
