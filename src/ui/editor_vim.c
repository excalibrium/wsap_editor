#include "ui/editor_vim.h"

#include <stdlib.h>
#include <wui_tk/unicode.h>

void wsap_editor_view_set_vim_enabled(struct wsap_editor_view *ev, bool enabled)
{
    if (!ev) return;
    bool was_enabled = ev->vim && ev->vim->enabled;
    if (was_enabled == enabled) {
        return;
    }
    if (enabled) {
        if (!ev->vim) {
            ev->vim = calloc(1u, sizeof(*ev->vim));
            if (!ev->vim) return;
            wsap_vim_init(ev->vim);
        }
        wsap_vim_set_enabled(ev->vim, true);
        wsap_editor_view_normalize_carets(ev);
    } else if (ev->vim) {
        wsap_vim_set_enabled(ev->vim, false);
    }
    wsap_caret_reset(&ev->caret);
    wui_tk_widget_invalidate_flags(&ev->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
}

void wsap_editor_view_set_vim_cmd_cb(struct wsap_editor_view *ev,
                                     wsap_vim_cmd_cb cb, void *ud)
{
    if (!ev) return;
    ev->on_vim_cmd = cb;
    ev->vim_cmd_ud = ud;
}

const char *wsap_editor_view_vim_status(const struct wsap_editor_view *ev)
{
    if (!ev || !ev->vim) {
        return "";
    }
    return wsap_vim_status_label(ev->vim);
}

/* Editor actions, session restore and reload can all supply insertion
 * positions. Leave half-open selections and preferred columns intact. */
void wsap_editor_view_normalize_carets(wsap_editor_view *view)
{
    if (!view || !view->doc || !wsap_vim_is_normal(view->vim)) return;
    const struct editor_text *text = editor_document_text(view->doc);
    bool changed = false;
    for (size_t i = 0u; i < view->cursors.count; ++i) {
        struct wsap_cursor *c = &view->cursors.items[i];
        if (c->anchor != c->head) continue;
        uint64_t off = wsap_vim_normal_offset(text, c->head);
        if (off != c->head) {
            c->anchor = c->head = off;
            changed = true;
        }
    }
    if (changed && view->cursors.count > 1u)
        wsap_cursors_normalize(&view->cursors, view->doc);
}

uint64_t wsap_editor_view_caret_offset(const wsap_editor_view *view)
{
    if (!view || !view->cursors.count) return 0u;
    return wsap_vim_caret_offset(view->vim, editor_document_text(view->doc),
                                 wsap_cursors_primary_const(&view->cursors));
}

void wsap_editor_vim_cancel_visual(wsap_editor_view *view)
{
    if (wsap_vim_is_visual(view->vim)) {
        wsap_vim_handle_key(view->vim, view->doc, wsap_cursors_primary(&view->cursors),
                            0u, WSAP_VIM_KEY_ESC, false, false);
    }
}

static bool dispatch_key(wsap_editor_view *view, uint32_t cp, enum wsap_vim_special_key special,
                         bool ctrl, bool alt)
{
    struct wsap_vim_state *vim = view->vim;
    enum wsap_vim_mode previous = vim->mode;
    uint64_t origin = wsap_editor_view_caret_offset(view);
    /* Normal mode can also have multiple selections made by the host.
     * Handle those before reducing a Vim command to the primary cursor. */
    if (view->cursors.count > 1 && wsap_vim_is_normal(vim) &&
        !ctrl && !alt && special == WSAP_VIM_KEY_NONE &&
        !vim->pending_argument && !vim->pending_op && !vim->pending_count &&
        wsap_edit_try_wrap(&view->cursors, view->doc, cp)) {
        wsap_editor_view_popup_dismiss(view);
        wsap_editor_view_notify_change(view);
        wsap_editor_view_refresh_caret(view);
        return true;
    }
    struct wsap_cursor selection = *wsap_cursors_primary(&view->cursors);
    struct wsap_vim_result result = wsap_vim_handle_key(vim, view->doc, &selection,
                                                       cp, special, ctrl, alt);
    if (!result.consumed) return false;
    if (vim->yanked.length) wsap_editor_view_flash(view, &vim->yanked, 1u);

    if (result.action == WSAP_VIM_ACT_INSERT_LINE_ENDS) {
        if (!wsap_cursors_set_line_ends(&view->cursors, view->doc,
                                       vim->visual_anchor, vim->visual_head)) {
            vim->mode = previous;
            return true;
        }
    } else {
        view->cursors.items[0] = selection;
        view->cursors.count = 1;
        view->cursors.primary = 0;
    }
    wsap_editor_view_notify_change(view);
    switch (result.action) {
    case WSAP_VIM_ACT_NONE:
    case WSAP_VIM_ACT_INSERT_LINE_ENDS:
    case WSAP_VIM_ACT_UNDO:
    case WSAP_VIM_ACT_REDO:
        break;
    default:
        if (view->on_vim_cmd) view->on_vim_cmd(view->vim_cmd_ud, result.action, origin);
        if (wui_tk_widget_is_destroyed(&view->widget)) return true;
        break;
    }
    if (previous != vim->mode || vim->mode == WSAP_VIM_COMMAND ||
        origin != wsap_editor_view_caret_offset(view))
        view->last_caret_line_valid = false;
    wsap_editor_view_refresh_caret(view);
    return true;
}

static bool accepts_input(const wsap_editor_view *view)
{
    return view->vim && view->vim->enabled && view->doc && view->cursors.count &&
           (!view->read_only || editor_document_read_only(view->doc));
}

bool wsap_editor_vim_key(wsap_editor_view *view, const wui_tk_key_event *key)
{
    if (!accepts_input(view) || !key->pressed) return false;
    bool ctrl = (key->mods & WUI_TK_UI_MOD_CTRL) != 0u;
    bool alt = (key->mods & WUI_TK_UI_MOD_ALT) != 0u;
    if (key->mods & WUI_TK_UI_MOD_SUPER) return false;

    enum wsap_vim_special_key special = WSAP_VIM_KEY_NONE;
    uint32_t cp = key->text;
    switch (key->key) {
    case WUI_TK_UI_KEY_ESCAPE: special = WSAP_VIM_KEY_ESC; break;
    case WUI_TK_UI_KEY_ENTER: special = WSAP_VIM_KEY_ENTER; break;
    case WUI_TK_UI_KEY_BACKSPACE: special = WSAP_VIM_KEY_BACKSPACE; break;
    case WUI_TK_UI_KEY_CHAR:
        /* Keyboards with a separate commit deliver the character via
         * wsap_editor_vim_text. Run a standalone printable key here. */
        if (alt || (!ctrl && (key->text_deferred || view->vim->mode == WSAP_VIM_INSERT)))
            return false;
        if (cp < 0x20u && key->keycode >= 0x20u && key->keycode <= 0x10ffffu)
            cp = key->keycode;
        if (ctrl && cp >= 1 && cp <= 26) cp += 'a' - 1;
        if (cp < 0x20u) return false;
        break;
    default:
        if (ctrl || alt || !wsap_vim_is_visual(view->vim)) return false;
        switch (key->key) {
        case WUI_TK_UI_KEY_LEFT:  cp = 'h'; break;
        case WUI_TK_UI_KEY_DOWN:  cp = 'j'; break;
        case WUI_TK_UI_KEY_UP:    cp = 'k'; break;
        case WUI_TK_UI_KEY_RIGHT: cp = 'l'; break;
        default: return false;
        }
    }
    return dispatch_key(view, cp, special, ctrl, alt);
}

bool wsap_editor_vim_text(wsap_editor_view *view, const char *text, size_t len)
{
    if (!accepts_input(view) || view->vim->mode == WSAP_VIM_INSERT || !text || !len)
        return false;
    if (len == 1u && (unsigned char)text[0] < 0x20u) return false;
    /* A single commit can include a command and the first inserted bytes. */
    while (len && view->vim->mode != WSAP_VIM_INSERT) {
        uint32_t cp;
        int n = wui_tk_utf8_decode_one(wui_tk_str_from(text, len), &cp);
        if (!n) return true;
        dispatch_key(view, cp, WSAP_VIM_KEY_NONE, false, false);
        if (wui_tk_widget_is_destroyed(&view->widget)) return true;
        text += n;
        len -= (size_t)n;
    }
    if (len) wsap_editor_view_insert_text(view, text, len);
    return true;
}
