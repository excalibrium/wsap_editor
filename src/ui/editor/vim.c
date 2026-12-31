#include "ui/editor/vim.h"

#include <stdlib.h>
#include <string.h>
#include <wui_tk/platform.h>
#include <wui_tk/unicode.h>

#include "editor/vim/text.h"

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
            ev->vim->folds = ev->folds;
        }
        wsap_vim_set_enabled(ev->vim, true);
        wsap_editor_view_normalize_carets(ev);
    } else if (ev->vim) {
        if (ev->vim_wait.cp) {
            wui_tk_widget_cancel_paste(&ev->widget);
            wsap_editor_vim_wait_clear(&ev->vim_wait);
        }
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
    if (!view || !view->doc || !view->cursors.count) return 0u;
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

void wsap_editor_vim_follow(wsap_editor_view *view, bool edited)
{
    if (view->vim)
        wsap_vim_follow_selections(view->vim, editor_document_text(view->doc), &view->cursors, edited);
}

void wsap_editor_vim_moved(wsap_editor_view *view, uint64_t from)
{
    if (!view || !wsap_vim_is_visual(view->vim)) return;
    const struct wsap_cursor *pc = wsap_cursors_primary_const(&view->cursors);
    if (!pc) return;
    uint64_t to = wsap_cursor_start(*pc);
    if (to >= from) {
        uint64_t by = to - from;
        view->vim->visual_anchor += by;
        view->vim->visual_head += by;
    } else {
        uint64_t by = from - to;
        view->vim->visual_anchor = view->vim->visual_anchor > by ? view->vim->visual_anchor - by : 0u;
        view->vim->visual_head = view->vim->visual_head > by ? view->vim->visual_head - by : 0u;
    }
}

bool wsap_editor_vim_open(wsap_editor_view *view, bool past)
{
    if (!wsap_vim_is_visual(view->vim)) return false;
    wsap_vim_open_selections(view->vim, editor_document_text(view->doc), &view->cursors, past);
    return true;
}

void wsap_editor_vim_close(wsap_editor_view *view, bool past)
{
    wsap_vim_close_selections(view->vim, editor_document_text(view->doc), &view->cursors, past);
}

/* The host inserts at each line of the last Visual selection. */
static bool insert_at_lines(wsap_editor_view *view, bool ends)
{
    const struct wsap_vim_state *vim = view->vim;
    const struct editor_text *text = editor_document_text(view->doc);
    if (!wsap_cursors_set_line_ends(&view->cursors, view->doc, vim->visual_anchor, vim->visual_head))
        return false;
    for (size_t i = 0u; !ends && i < view->cursors.count; ++i) {
        struct wsap_cursor *cursor = &view->cursors.items[i];
        cursor->anchor = cursor->head = vim_first_non_blank(text, vim_line_of(text, cursor->head));
    }
    return true;
}

static void put_caret_line(wsap_editor_view *view, uint32_t place)
{
    if (place == 1u) {
        wsap_editor_view_center_caret(view);
        return;
    }
    uint32_t page = wsap_editor_view_page_lines(view);
    uint32_t line = vim_line_of(editor_document_text(view->doc), wsap_editor_view_caret_offset(view));
    int bottom = page > 1u ? (int)(page - 1u) * view->line_h : 0;
    wsap_editor_view_scroll_line_to(view, line, place ? bottom : view->sticky_height_px);
}

static bool run_key(wsap_editor_view *view, uint32_t cp, enum wsap_vim_special_key special,
                    bool ctrl, bool alt)
{
    struct wsap_vim_state *vim = view->vim;
    enum wsap_vim_mode previous = vim->mode;
    uint64_t origin = wsap_editor_view_caret_offset(view);
    /* Normal mode can also have multiple selections made by the host.
     * Handle those before Vim reads a delimiter as a motion. */
    if (view->cursors.count > 1 && wsap_vim_is_normal(vim) &&
        !ctrl && !alt && special == WSAP_VIM_KEY_NONE &&
        !vim->pending_argument && !vim->pending_op && !vim->pending_count &&
        wsap_edit_try_wrap(&view->cursors, view->doc, cp)) {
        wsap_editor_view_popup_dismiss(view);
        wsap_editor_view_notify_change(view);
        wsap_editor_view_refresh_caret(view);
        return true;
    }
    /* Objects and motions between symbols read the syntax of the current text. */
    if (vim->pending_argument) wsap_editor_view_reparse(view, false);
    char indent[17];
    struct editor_language language;
    wsap_editor_view_language(view, &language, indent);
    vim->syntax = view->syntax;
    vim->language = &language;
    vim->gaps = view->cursors.gaps;
    vim->view_first = view->scroll_y_lines > 0 ? (uint32_t)view->scroll_y_lines : 0u;
    vim->view_last = wsap_editor_view_last_visible_line(view);
    struct wsap_vim_result result = wsap_vim_handle_keys(
        vim, view->doc, view->cursors.items, view->cursors.count, view->cursors.primary, cp, special,
        ctrl, alt);
    vim->language = NULL;
    if (!result.consumed) return false;
    if (vim->yanked_count) wsap_editor_view_flash(view, vim->yanked, vim->yanked_count);

    if (result.collapse) wsap_cursors_collapse_to_primary(&view->cursors);
    else if (view->cursors.count > 1u) wsap_cursors_normalize(&view->cursors, view->doc);
    if (result.action == WSAP_VIM_ACT_INSERT_LINE_ENDS || result.action == WSAP_VIM_ACT_INSERT_LINE_STARTS) {
        if (!insert_at_lines(view, result.action == WSAP_VIM_ACT_INSERT_LINE_ENDS)) {
            vim->mode = previous;
            return true;
        }
    }
    wsap_editor_view_notify_change(view);
    bool reveal = true;
    switch (result.action) {
    case WSAP_VIM_ACT_NONE:
    case WSAP_VIM_ACT_INSERT_LINE_ENDS:
    case WSAP_VIM_ACT_INSERT_LINE_STARTS:
    case WSAP_VIM_ACT_UNDO:
    case WSAP_VIM_ACT_REDO:
        break;
    case WSAP_VIM_ACT_SCROLL: wsap_editor_view_scroll_rows(view, result.delta); break;
    case WSAP_VIM_ACT_SCROLL_COLUMNS:
        wsap_editor_view_scroll_columns(view, result.delta, result.arg);
        reveal = false;
        break;
    case WSAP_VIM_ACT_SCROLL_CARET:
        put_caret_line(view, result.arg);
        reveal = false;
        break;
    default: {
        struct wsap_cursor before = *wsap_cursors_primary(&view->cursors);
        if (view->on_vim_cmd) view->on_vim_cmd(view->vim_cmd_ud, &result, origin);
        if (wui_tk_widget_is_destroyed(&view->widget)) return true;
        /* A command such as gl selects text. Visual mode shows that. */
        const struct wsap_cursor *after = wsap_cursors_primary(&view->cursors);
        if (after->anchor != before.anchor || after->head != before.head)
            wsap_editor_vim_follow(view, false);
        break;
    }
    }
    if (previous != vim->mode || vim->mode == WSAP_VIM_COMMAND ||
        origin != wsap_editor_view_caret_offset(view))
        view->last_caret_line_valid = false;
    if (reveal) wsap_editor_view_refresh_caret(view);
    else wui_tk_widget_invalidate_flags(&view->widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    return true;
}

/* Another application can hold the clipboard and never answer. */
#define CLIPBOARD_WAIT_MS 1000u
#define CLIPBOARD_POLL_MS 50u

/* Asks for the clipboard if the key needs it. The answer runs the key. */
static bool wait_for_clipboard(wsap_editor_view *view, uint32_t cp)
{
    const struct wsap_vim_state *vim = view->vim;
    if (!vim->system_clipboard || editor_document_read_only(view->doc) || !wsap_vim_reads_register(vim, cp) ||
        !wui_tk_widget_has_focus(&view->widget)) return false;
    /* The host refuses longer text, so only the register has all of it. */
    const struct wsap_vim_register *reg = vim->shared ? vim->shared : &vim->own;
    if (reg->length > WUI_TK_TEXT_LIMIT_INPUT) return false;
    if (!wui_tk_surface_paste_text(wui_tk_widget_surface(&view->widget)) ||
        !wui_tk_widget_paste_pending(&view->widget)) return false;
    view->vim_wait.cp = cp;
    view->vim_wait.since_ms = 0u;
    return true;
}

static bool dispatch_key(wsap_editor_view *view, uint32_t cp, enum wsap_vim_special_key special,
                         bool ctrl, bool alt)
{
    if (!special && !ctrl && !alt && wait_for_clipboard(view, cp)) return true;
    return run_key(view, cp, special, ctrl, alt);
}

static bool keep_input(struct wsap_vim_wait *wait, size_t at, const wui_tk_key_event *key,
                       const char *text, size_t len)
{
    if (wait->count == wait->capacity) {
        size_t capacity = wait->capacity ? 2u * wait->capacity : 8u;
        struct wsap_vim_input *grown = realloc(wait->inputs, capacity * sizeof(*grown));
        if (!grown) return false;
        wait->inputs = grown;
        wait->capacity = capacity;
    }
    struct wsap_vim_input input = {.length = len};
    if (key) input.key = *key;
    input.key.native = NULL; /* Only valid during its event. */
    if (len) {
        input.text = malloc(len);
        if (!input.text) return false;
        memcpy(input.text, text, len);
    }
    memmove(wait->inputs + at + 1, wait->inputs + at, (wait->count++ - at) * sizeof(input));
    wait->inputs[at] = input;
    return true;
}

/* Sends the kept input through the view again, up to the next command that
 * waits. */
static void replay_input(wsap_editor_view *view)
{
    struct wsap_vim_wait *wait = &view->vim_wait;
    while (wait->count && !wait->cp) {
        struct wsap_vim_input input = wait->inputs[0];
        memmove(wait->inputs, wait->inputs + 1, --wait->count * sizeof(*wait->inputs));
        wui_tk_ui_event event = input.length ? wui_tk_ui_event_text(input.text, input.length, 0u)
                                             : wui_tk_ui_event_key(input.key, 0u);
        wui_tk_widget_event(&view->widget, &event);
        free(input.text);
        if (wui_tk_widget_is_destroyed(&view->widget)) return;
    }
}

bool wsap_editor_vim_hold(wsap_editor_view *view, const wui_tk_ui_event *event)
{
    struct wsap_vim_wait *wait = &view->vim_wait;
    if (wait->cp && !wui_tk_widget_paste_pending(&view->widget)) {
        wsap_editor_vim_paste(view, NULL, 0u);
        if (wui_tk_widget_is_destroyed(&view->widget)) return true;
    }
    if (!wait->cp) return false;
    if (event->kind == WUI_TK_EVENT_TEXT) {
        if (event->data.text.len)
            keep_input(wait, wait->count, NULL, event->data.text.data, event->data.text.len);
        return true;
    }
    const wui_tk_key_event *key = &event->data.key;
    if (!key->pressed) return false;
    /* The text of this key comes in its own event. */
    if (key->text_deferred && key->key == WUI_TK_UI_KEY_CHAR &&
        !(key->mods & (WUI_TK_UI_MOD_CTRL | WUI_TK_UI_MOD_ALT | WUI_TK_UI_MOD_SUPER))) return false;
    keep_input(wait, wait->count, key, NULL, 0u);
    return true;
}

bool wsap_editor_vim_paste(wsap_editor_view *view, const char *text, size_t len)
{
    uint32_t cp = view->vim_wait.cp;
    if (!cp) return false;
    view->vim_wait.cp = 0u;
    if (len && view->vim && view->vim->enabled) {
        wsap_vim_set_register(view->vim, text, len);
        run_key(view, cp, WSAP_VIM_KEY_NONE, false, false);
        if (wui_tk_widget_is_destroyed(&view->widget)) return true;
    }
    replay_input(view);
    return true;
}

uint64_t wsap_editor_vim_tick(wsap_editor_view *view, uint64_t now_ms)
{
    struct wsap_vim_wait *wait = &view->vim_wait;
    if (!wait->cp) return 0u;
    if (!wait->since_ms) wait->since_ms = now_ms;
    if (wui_tk_widget_paste_pending(&view->widget) && now_ms - wait->since_ms < CLIPBOARD_WAIT_MS)
        return now_ms + CLIPBOARD_POLL_MS;
    /* A late answer must not arrive as an ordinary paste. */
    wui_tk_widget_cancel_paste(&view->widget);
    wsap_editor_vim_paste(view, NULL, 0u);
    return 0u;
}

void wsap_editor_vim_wait_clear(struct wsap_vim_wait *wait)
{
    for (size_t i = 0u; i < wait->count; ++i) free(wait->inputs[i].text);
    free(wait->inputs);
    *wait = (struct wsap_vim_wait){0};
}

static bool accepts_input(const wsap_editor_view *view)
{
    return view->vim && view->vim->enabled && view->doc && view->cursors.count &&
           (!view->read_only || editor_document_read_only(view->doc));
}

bool wsap_editor_vim_control(wsap_editor_view *view, uint32_t cp)
{
    if (view->vim_wait.cp)
        return keep_input(&view->vim_wait, view->vim_wait.count, &(wui_tk_key_event){
            .key = WUI_TK_UI_KEY_CHAR, .text = cp, .mods = WUI_TK_UI_MOD_CTRL, .pressed = true,
        }, NULL, 0u);
    return accepts_input(view) && view->vim->mode != WSAP_VIM_INSERT &&
           dispatch_key(view, cp, WSAP_VIM_KEY_NONE, true, false);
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
        if (ctrl && (cp == '[' || cp == 0x1bu || cp == 'c')) {
            special = WSAP_VIM_KEY_ESC;
            ctrl = false;
            break;
        }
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
        /* Input that already waits came after this text. */
        if (view->vim_wait.cp) return !len || keep_input(&view->vim_wait, 0u, NULL, text, len);
    }
    if (len) wsap_editor_view_insert_text(view, text, len);
    return true;
}
