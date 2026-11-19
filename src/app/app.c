#define _XOPEN_SOURCE 700

#include "app/app.h"

#include "editor/position.h"
#include "editor/text.h"
#include "font/font.h"
#include "paint/text_run.h"
#include "ui/debug.h"
#include "render/render.h"
#include "render/scene_paint.h"
#include "ui/ui.h"
#include "ui/widget_ops.h"

#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* The app rules. The Save As prompt takes the colors of the status bar that
 * it replaces. */
static const char APP_CSS[] =
    ".save-prompt { background: #252526; }\n"
    ".save-prompt-label { color: #cccccc; padding: 0 0 0 8px; }\n";

static void app_usage(FILE *out)
{
    fprintf(out,
            "usage: wsap_editor [OPTIONS] [FILE[:LINE[:COL]]]...\n"
            "\n"
            "  --debug-socket PATH  listen for wsap-debug commands on PATH\n"
            "  --width N            window width in pixels (default 1100)\n"
            "  --height N           window height in pixels (default 760)\n"
            "  --help               show this text\n");
}

static bool all_digits(const char *s)
{
    if (!s || !*s)
        return false;
    for (; *s; s++)
        if (*s < '0' || *s > '9')
            return false;
    return true;
}

/* Splits FILE:LINE:COL. The file name keeps both colons when the two fields
 * after the last colon are not numbers. */
static char *parse_location(const char *arg, struct app *a)
{
    char *copy = strdup(arg);
    if (!copy)
        return NULL;
    char *last = strrchr(copy, ':');
    if (!last || !all_digits(last + 1))
        return copy;
    *last = '\0';
    char *prev = strrchr(copy, ':');
    if (prev && all_digits(prev + 1)) {
        a->line = (uint32_t)strtoul(prev + 1, NULL, 10);
        a->column = (uint32_t)strtoul(last + 1, NULL, 10);
        a->has_location = true;
        *prev = '\0';
        return copy;
    }
    a->line = (uint32_t)strtoul(last + 1, NULL, 10);
    a->column = 1;
    a->has_location = true;
    return copy;
}

static unsigned ui_mods(unsigned mods)
{
    unsigned out = 0;
    if (mods & YASL_MOD_SHIFT)
        out |= UI_MOD_SHIFT;
    if (mods & YASL_MOD_ALT)
        out |= UI_MOD_ALT;
    if (mods & YASL_MOD_CTRL)
        out |= UI_MOD_CTRL;
    if (mods & YASL_MOD_SUPER)
        out |= UI_MOD_SUPER;
    return out;
}

static enum ui_key ui_key_of(enum yasl_key key)
{
    if (key >= YASL_KEY_F1 && key <= YASL_KEY_F25)
        return (enum ui_key)(UI_KEY_F1 + (key - YASL_KEY_F1));
    if (key >= YASL_KEY_KP_0 && key <= YASL_KEY_KP_9)
        return (enum ui_key)(UI_KEY_KP_0 + (key - YASL_KEY_KP_0));
    if (key >= YASL_KEY_A && key <= YASL_KEY_Z)
        return UI_KEY_CHAR;
    if (key >= YASL_KEY_0 && key <= YASL_KEY_9)
        return UI_KEY_CHAR;
    switch (key) {
    case YASL_KEY_ENTER:        return UI_KEY_ENTER;
    case YASL_KEY_ESCAPE:       return UI_KEY_ESCAPE;
    case YASL_KEY_TAB:          return UI_KEY_TAB;
    case YASL_KEY_BACKSPACE:    return UI_KEY_BACKSPACE;
    case YASL_KEY_DELETE:       return UI_KEY_DELETE;
    case YASL_KEY_INSERT:       return UI_KEY_INSERT;
    case YASL_KEY_UP:           return UI_KEY_UP;
    case YASL_KEY_DOWN:         return UI_KEY_DOWN;
    case YASL_KEY_LEFT:         return UI_KEY_LEFT;
    case YASL_KEY_RIGHT:        return UI_KEY_RIGHT;
    case YASL_KEY_HOME:         return UI_KEY_HOME;
    case YASL_KEY_END:          return UI_KEY_END;
    case YASL_KEY_PAGE_UP:      return UI_KEY_PAGE_UP;
    case YASL_KEY_PAGE_DOWN:    return UI_KEY_PAGE_DOWN;
    case YASL_KEY_KP_ENTER:     return UI_KEY_KP_ENTER;
    case YASL_KEY_KP_DECIMAL:   return UI_KEY_KP_DECIMAL;
    case YASL_KEY_KP_ADD:       return UI_KEY_KP_ADD;
    case YASL_KEY_KP_SUBTRACT:  return UI_KEY_KP_SUBTRACT;
    case YASL_KEY_KP_MULTIPLY:  return UI_KEY_KP_MULTIPLY;
    case YASL_KEY_KP_DIVIDE:    return UI_KEY_KP_DIVIDE;
    case YASL_KEY_KP_EQUAL:     return UI_KEY_KP_EQUAL;
    case YASL_KEY_KP_COMMA:     return UI_KEY_KP_SEPARATOR;
    case YASL_KEY_KP_CLEAR:     return UI_KEY_KP_BEGIN;
    default:
        break;
    }
    if (key >= YASL_KEY_SPACE && key < 0x100)
        return UI_KEY_CHAR;
    return UI_KEY_NONE;
}

static uint32_t ui_key_text(const struct yasl_event *event, enum ui_key key)
{
    if (key != UI_KEY_CHAR)
        return 0;
    uint32_t base = event->key.codepoint;
    if (!base)
        base = event->key.key;
    bool shift = (event->mods & YASL_MOD_SHIFT) != 0;
    bool caps = (event->mods & YASL_MOD_CAPS) != 0;
    bool letter = base >= 'a' && base <= 'z';
    bool shifted = letter ? shift != caps : shift;
    return shifted && event->key.shifted ? event->key.shifted : base;
}

static struct ui_event ui_key(const struct yasl_event *event)
{
    enum ui_key key = ui_key_of(event->key.key);
    uint32_t text = ui_key_text(event, key);
    unsigned mods = ui_mods(event->mods);
#if defined(__APPLE__)
    enum ui_edit_bindings bindings = UI_EDIT_BINDINGS_MACOS;
#else
    enum ui_edit_bindings bindings = UI_EDIT_BINDINGS_DEFAULT;
#endif
    enum ui_key_action action = UI_KEY_PRESS;
    if (event->action == YASL_KEY_RELEASE)
        action = UI_KEY_RELEASE;
    else if (event->action == YASL_KEY_REPEAT)
        action = UI_KEY_REPEAT;
    return ui_event_key((struct ui_key_event){
        .mods = mods,
        .text = text,
        .key = key,
        .edit_unit = ui_edit_unit_for_mods(mods, bindings),
        .edit_command = ui_edit_command_for_key(key, text, mods, bindings),
        .action = action,
    }, event->time_ns / 1000000u);
}

static int ui_button(unsigned button)
{
    switch (button) {
    case YASL_BUTTON_PRIMARY:   return POINTER_BUTTON_PRIMARY;
    case YASL_BUTTON_MIDDLE:    return POINTER_BUTTON_MIDDLE;
    case YASL_BUTTON_SECONDARY: return POINTER_BUTTON_SECONDARY;
    case YASL_BUTTON_BACK:      return POINTER_BUTTON_EXTRA_1;
    case YASL_BUTTON_FORWARD:   return POINTER_BUTTON_EXTRA_2;
    default:                    return POINTER_BUTTON_NONE;
    }
}

static struct ui_event ui_pointer(const struct app *a,
                                  const struct yasl_event *event)
{
    struct vector2i pos =
        app_point_pixels(event->x, event->y, a->scale.dpi_scale);
    enum ui_pointer_kind kind = UI_POINTER_MOTION;
    if (event->action == YASL_POINTER_DOWN)
        kind = UI_POINTER_PRESS;
    else if (event->action == YASL_POINTER_UP)
        kind = UI_POINTER_RELEASE;
    else if (event->action == YASL_POINTER_LEAVE)
        kind = UI_POINTER_LEAVE;
    return ui_event_pointer((struct ui_pointer_event){
        .pos = pos,
        .button = ui_button(event->pointer.button),
        .mods = ui_mods(event->mods),
        .kind = kind,
    }, event->time_ns / 1000000u);
}

static struct ui_event ui_scroll(const struct app *a,
                                 const struct yasl_event *event)
{
    struct vector2i pos =
        app_point_pixels(event->x, event->y, a->scale.dpi_scale);
    int lines = (int)event->scroll.lines_y;
    if (lines == 0 && event->scroll.pixels_y != 0)
        lines = (int)(event->scroll.pixels_y / 20.0);
    return ui_event_pointer((struct ui_pointer_event){
        .pos = pos,
        .button = POINTER_WHEEL_UP,
        .scroll_lines = -lines,
        .mods = ui_mods(event->mods),
        .kind = UI_POINTER_SCROLL,
    }, event->time_ns / 1000000u);
}

static struct ui_event ui_ime(const struct yasl_event *event, bool edit)
{
    struct ui_ime_text_event ime = {
        .data = event->text ? event->text : "",
        .len = event->length,
        .begin = (int)event->ime.begin,
        .end = (int)event->ime.end,
        .revision = event->ime.revision,
    };
    return edit ? ui_event_text_edit(&ime, event->time_ns / 1000000u)
                : ui_event_composition(&ime, event->time_ns / 1000000u);
}

static void app_ui_request_frame(void *userdata)
{
    struct app *a = userdata;
    a->draw_pending = true;
}
static void app_ui_copy_text(void *userdata, const char *text)
{
    struct app *a = userdata;
    if (a->surface && text)
        yasl_clipboard_set(YASL_CLIPBOARD, text);
}

static void app_ui_paste_text(void *userdata)
{
    struct app *a = userdata;
    if (a->surface)
        yasl_clipboard_request(a->surface, YASL_CLIPBOARD);
}

static void app_ui_copy_primary(void *userdata, const char *text)
{
    struct app *a = userdata;
    if (a->surface && text)
        yasl_clipboard_set(YASL_PRIMARY, text);
}

static void app_ui_paste_primary(void *userdata)
{
    struct app *a = userdata;
    if (a->surface)
        yasl_clipboard_request(a->surface, YASL_PRIMARY);
}

static void app_ui_set_text_input(void *userdata,
                                  const struct ui_text_input *input)
{
    struct app *a = userdata;
    if (!a->surface)
        return;
    if (!input) {
        yasl_surface_set_text_input(a->surface, NULL);
        return;
    }
    struct yasl_text_input native = {
        .purpose = (enum yasl_text_purpose)input->purpose,
        .text = input->text,
        .length = input->length,
        .selection_begin = input->selection_begin,
        .selection_end = input->selection_end,
        .revision = input->revision,
        .caret_x = input->caret_x,
        .caret_y = input->caret_y,
        .caret_width = input->caret_width,
        .caret_height = input->caret_height,
    };
    yasl_surface_set_text_input(a->surface, &native);
}

/* The view that owns the keyboard focus. The status bar, the save, and the
 * close policy follow it. */
static struct ui_editor_view *app_active_view(struct app *a)
{
    struct ui_widget *focused = ui_surface_focused(&a->ui);
    if (focused && focused == ui_editor_view_widget(&a->alt_view))
        return &a->alt_view;
    return &a->view;
}

/* Shows `text` as the window title. */
static void app_show_title(struct app *a, const char *text)
{
    snprintf(a->title, sizeof(a->title), "%s", text);
    if (a->surface)
        yasl_surface_set_title(a->surface, a->title);
}

/* Shows a formatted window title. */
[[gnu::format(printf, 2, 3)]]
static void app_show_titlef(struct app *a, const char *format, ...)
{
    char text[sizeof(a->title)];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    app_show_title(a, text);
}

/* The last path component of the document path, or "Untitled". */
static const char *document_name(const struct editor_document *document)
{
    const char *path = editor_document_path(document);
    if (!path)
        return "Untitled";
    const char *slash = strrchr(path, '/');
    return slash && slash[1] ? slash + 1 : path;
}

/* Saves `document` to `path`, or to its own path when `path` is NULL. */
static bool save_once(struct editor_document *document, const char *path)
{
    return path ? editor_document_save_as(document, path)
                : editor_document_save(document);
}

/* Saves `document` and shows the result in the title. A NULL `path` keeps the
 * document path. Some failures arm a fallback, and the next request for the
 * same document applies it:
 * - A file that changed on disk since the load or the last save: the next
 *   request overwrites it.
 * - A lossy load: the next request accepts the loss.
 * - A character that the file encoding cannot hold: the next request first
 *   tries the file encoding again. If that fails in the same way, it saves
 *   the text as UTF-8 without a byte order mark and makes UTF-8 the encoding
 *   of the document. */
static bool app_save_document(struct app *a, struct editor_document *document,
                              const char *path)
{
    bool overwrite = a->save_fallback == document && a->save_overwrite;
    bool armed = a->save_fallback == document && !a->save_overwrite;
    a->save_fallback = NULL;
    a->save_overwrite = false;
    const char *current = editor_document_path(document);
    bool own_file = !path || (current && strcmp(current, path) == 0);
    if (own_file && !overwrite && editor_document_disk_changed(document)) {
        a->save_fallback = document;
        a->save_overwrite = true;
        app_show_titlef(a, "wsap_editor - %s changed on disk - "
                        "save again to overwrite", document_name(document));
        fprintf(stderr, "%s\n", a->title);
        errno = EEXIST;
        return false;
    }
    bool accepted = false;
    if (armed && editor_document_lossy(document)) {
        editor_document_accept_loss(document);
        accepted = true;
    }
    bool converted = false;
    bool ok = save_once(document, path);
    if (!ok && errno == EILSEQ && armed && !accepted) {
        struct editor_encoding_info before = editor_document_encoding(document);
        editor_document_set_encoding(document,
                                     (struct editor_encoding_info){0});
        ok = save_once(document, path);
        if (!ok) {
            int error = errno;
            editor_document_set_encoding(document, before);
            errno = error;
        }
        converted = ok;
    }
    char title[sizeof(a->title)];
    if (ok) {
        if (converted)
            snprintf(title, sizeof(title), "%s - saved as UTF-8",
                     editor_document_path(document));
        else
            snprintf(title, sizeof(title), "%s",
                     editor_document_path(document));
        app_show_title(a, title);
        return true;
    }
    int error = errno;
    if (error == EILSEQ && editor_document_lossy(document)) {
        a->save_fallback = document;
        snprintf(title, sizeof(title),
                 "wsap_editor - %s lost bytes on load - "
                 "save again to write U+FFFD for them",
                 document_name(document));
    } else if (error == EILSEQ && editor_document_mark_ignored(document)) {
        a->save_fallback = document;
        snprintf(title, sizeof(title),
                 "wsap_editor - %s cannot hold a character of %s - "
                 "the file starts with a UTF-8 mark but is not UTF-8 - "
                 "save again to write UTF-8, which re-encodes every "
                 "non-ASCII byte",
                 editor_encoding_name(editor_document_encoding(document).encoding),
                 document_name(document));
    } else if (error == EILSEQ) {
        a->save_fallback = document;
        snprintf(title, sizeof(title),
                 "wsap_editor - %s cannot hold a character of %s - "
                 "save again to write UTF-8",
                 editor_encoding_name(editor_document_encoding(document).encoding),
                 document_name(document));
    } else {
        snprintf(title, sizeof(title), "wsap_editor - cannot save %s: %s",
                 document_name(document), strerror(error));
    }
    fprintf(stderr, "%s\n", title);
    app_show_title(a, title);
    errno = error;
    return false;
}

/* Saves the focused document and reports a failure. */
static bool app_save(struct app *a)
{
    struct editor_document *document =
        ui_editor_view_document(app_active_view(a));
    if (!document || !editor_document_path(document)) {
        fprintf(stderr, "wsap_editor: no file name to save\n");
        return false;
    }
    return app_save_document(a, document, NULL);
}

void app_sync_status(struct app *a)
{
    if (!a)
        return;
    struct ui_editor_view *view = app_active_view(a);
    struct editor_document *document = ui_editor_view_document(view);
    if (!document)
        return;
    ui_status_bar_set_name(&a->status, editor_document_path(document));
    struct editor_position caret = ui_editor_view_caret(view);
    ui_status_bar_set_caret(&a->status, caret.line, caret.character);
    struct editor_encoding_info encoding = editor_document_encoding(document);
    ui_status_bar_set_encoding(&a->status,
                               editor_encoding_name(encoding.encoding));
    ui_status_bar_set_line_ending(&a->status,
        editor_text_line_ending(editor_document_text(document)) ==
                EDITOR_LINE_CRLF ? "CRLF" : "LF");
    ui_status_bar_set_modified(&a->status,
                               editor_document_modified(document));
}

bool app_mount(struct app *a)
{
    if (!a || a->shell.widget.ops)
        return a && a->shell.widget.ops;
    ui_editor_view_init(&a->view);
    ui_editor_view_set_gutter(&a->view, true);
    ui_editor_view_init(&a->alt_view);
    ui_editor_view_set_gutter(&a->alt_view, true);
    ui_split_view_init(&a->split);
    ui_split_view_set_orientation(&a->split, UI_SPLIT_HORIZONTAL);
    if (!ui_split_view_add_pane(&a->split, ui_editor_view_widget(&a->view)) ||
        !ui_split_view_add_pane(&a->split,
                                ui_editor_view_widget(&a->alt_view))) {
        return false;
    }
    ui_status_bar_init(&a->status);
    ui_box_init(&a->prompt);
    ui_box_set_direction(&a->prompt, UI_BOX_ROW);
    ui_widget_set_style_identity(&a->prompt.widget, "save-prompt", NULL,
                                 "save-prompt");
    ui_label_init(&a->prompt_label);
    ui_label_set_wrap(&a->prompt_label, UI_LABEL_CLIP);
    ui_widget_set_style_identity(&a->prompt_label.widget, "save-prompt-label",
                                 NULL, "label");
    ui_input_init(&a->prompt_input);
    if (!ui_label_set_text(&a->prompt_label, "Save as:") ||
        !ui_widget_add_child(&a->prompt.widget,
                             ui_label_widget(&a->prompt_label)) ||
        !ui_widget_add_child(&a->prompt.widget,
                             ui_input_widget(&a->prompt_input)))
        return false;
    /* A modal prompt holds the focus and the pointer until it closes. Then
     * the surface gives the focus back to the pane. */
    ui_widget_set_hidden(&a->prompt.widget, true);
    ui_widget_set_modal(&a->prompt.widget, true);
    ui_box_init(&a->shell);
    ui_box_set_direction(&a->shell, UI_BOX_COLUMN);
    ui_widget_set_style_identity(&a->shell.widget, "app-shell", NULL,
                                 "app-shell");
    if (!ui_widget_add_child(&a->shell.widget,
                             ui_split_view_widget(&a->split)) ||
        !ui_widget_add_child(&a->shell.widget, &a->prompt.widget) ||
        !ui_widget_add_child(&a->shell.widget,
                             ui_status_bar_widget(&a->status))) {
        return false;
    }
    if (!ui_surface_set_root(&a->ui, &a->shell.widget))
        return false;
    struct ui_widget *primary = ui_editor_view_widget(&a->view);
    ui_surface_set_default_focus(&a->ui, primary);
    /* The clipboard host needs a focused widget. The editor takes the focus
     * before the first click so that Ctrl+V works at once. */
    ui_surface_focus(&a->ui, primary);
    app_sync_status(a);
    return true;
}

void app_unmount(struct app *a)
{
    if (!a)
        return;
    ui_surface_set_root(&a->ui, NULL);
    ui_split_view_clear(&a->split);
    ui_status_bar_clear(&a->status);
    /* The shell destroys its children: the prompt, its label, and its
     * entry. */
    if (a->shell.widget.ops)
        ui_widget_destroy(&a->shell.widget);
    else if (a->prompt.widget.ops)
        ui_widget_destroy(&a->prompt.widget);
    ui_editor_view_clear(&a->view);
    ui_editor_view_clear(&a->alt_view);
    a->prompt_view = NULL;
    free(a->prompt_replace);
    a->prompt_replace = NULL;
}

/* Sets the window title to the file name of the active document. */
static void app_set_title(struct app *a)
{
    struct editor_document *document =
        ui_editor_view_document(app_active_view(a));
    const char *path = document ? editor_document_path(document) : NULL;
    app_show_title(a, path ? path : "wsap_editor");
}

/* Opens the Save As prompt for the focused pane. The entry starts with the
 * document path. */
static void app_prompt_open(struct app *a)
{
    struct ui_editor_view *view = app_active_view(a);
    const char *path = editor_document_path(ui_editor_view_document(view));
    if (!ui_input_set_text(&a->prompt_input, path ? path : ""))
        return;
    ui_label_set_text(&a->prompt_label, "Save as:");
    free(a->prompt_replace);
    a->prompt_replace = NULL;
    a->prompt_view = view;
    ui_widget_set_hidden(ui_status_bar_widget(&a->status), true);
    ui_widget_set_hidden(&a->prompt.widget, false);
    app_show_title(a,
        "wsap_editor - Save as: type a path, Enter saves, Escape cancels");
}

/* Closes the prompt. The status bar comes back, and the pane gets the focus
 * back. `keep_title` keeps a title that a save set. */
static void app_prompt_close(struct app *a, bool keep_title)
{
    struct ui_editor_view *view = a->prompt_view;
    a->prompt_view = NULL;
    free(a->prompt_replace);
    a->prompt_replace = NULL;
    ui_widget_set_hidden(&a->prompt.widget, true);
    ui_widget_set_hidden(ui_status_bar_widget(&a->status), false);
    if (view && ui_surface_focused(&a->ui) != ui_editor_view_widget(view))
        ui_surface_focus(&a->ui, ui_editor_view_widget(view));
    if (!keep_title)
        app_set_title(a);
}

/* Writes the absolute path of `path` to `out`, with no symbolic link in it.
 * A missing file resolves through its directory, so the path of a new file
 * resolves too. Returns false when the directory does not exist. */
static bool resolve_path(const char *path, char *out, size_t size)
{
    char *real = realpath(path, NULL);
    if (real) {
        snprintf(out, size, "%s", real);
        free(real);
        return true;
    }
    const char *slash = strrchr(path, '/');
    const char *name = slash ? slash + 1 : path;
    if (!*name)
        return false;
    char directory[PATH_MAX];
    if (!slash)
        snprintf(directory, sizeof(directory), ".");
    else if (slash == path)
        snprintf(directory, sizeof(directory), "/");
    else
        snprintf(directory, sizeof(directory), "%.*s", (int)(slash - path),
                 path);
    real = realpath(directory, NULL);
    if (!real)
        return false;
    snprintf(out, size, "%s/%s", strcmp(real, "/") ? real : "", name);
    free(real);
    return true;
}

/* True when `path` names the file of the document in the other pane. */
static bool other_pane_has(struct app *a, const char *path)
{
    struct ui_editor_view *other =
        a->prompt_view == &a->view ? &a->alt_view : &a->view;
    const char *open = editor_document_path(ui_editor_view_document(other));
    char mine[PATH_MAX];
    char theirs[PATH_MAX];
    if (!open || !resolve_path(path, mine, sizeof(mine)) ||
        !resolve_path(open, theirs, sizeof(theirs)))
        return false;
    return strcmp(mine, theirs) == 0;
}

/* Saves the pane of the prompt to the path in the entry. A path that names
 * another file that exists needs a second Enter. The prompt refuses the file
 * of the other pane, because two panes on one file overwrite each other. A
 * failed save keeps the prompt open, and the title states why. */
static void app_prompt_accept(struct app *a)
{
    struct editor_document *document =
        ui_editor_view_document(a->prompt_view);
    const char *path = ui_input_text(&a->prompt_input);
    if (!document) {
        app_prompt_close(a, false);
        return;
    }
    if (!path || !*path) {
        app_show_title(a, "wsap_editor - Save as: type a path");
        return;
    }
    struct stat info;
    if (stat(path, &info) == 0 && S_ISDIR(info.st_mode)) {
        ui_label_set_text(&a->prompt_label, "Save as:");
        app_show_titlef(a, "wsap_editor - %s is a directory - "
                        "type a file name", path);
        return;
    }
    if (other_pane_has(a, path)) {
        app_show_titlef(a, "wsap_editor - the other pane has %s open - "
                        "choose another path", path);
        return;
    }
    const char *current = editor_document_path(document);
    if ((!current || strcmp(current, path) != 0) && stat(path, &info) == 0 &&
        (!a->prompt_replace || strcmp(a->prompt_replace, path) != 0)) {
        char *copy = strdup(path);
        if (!copy)
            return;
        free(a->prompt_replace);
        a->prompt_replace = copy;
        ui_label_set_text(&a->prompt_label, "Replace:");
        app_show_titlef(a, "wsap_editor - %s exists - Enter again replaces it",
                        path);
        return;
    }
    if (app_save_document(a, document, path))
        app_prompt_close(a, true);
}

/* Applies the close policy to every open document. A modified document with a
 * path saves, with the fallback of app_save_document. A modified untitled
 * document needs a second request. On refusal the window stays open and its
 * title states why. */
bool app_request_quit(struct app *a, bool discard)
{
    bool take = discard || a->quit_armed;
    struct ui_editor_view *views[] = { &a->view, &a->alt_view };
    for (size_t i = 0; i < sizeof(views) / sizeof(views[0]); i++) {
        struct editor_document *document = ui_editor_view_document(views[i]);
        if (document && editor_document_path(document) &&
            editor_document_modified(document)) {
            if (!app_save_document(a, document, NULL))
                return false;
            continue;
        }
        enum ui_editor_close_result result =
            ui_editor_view_request_close(views[i], take);
        switch (result) {
        case UI_EDITOR_CLOSE_READY:
        case UI_EDITOR_CLOSE_DISCARDED:
            continue;
        case UI_EDITOR_CLOSE_UNSAVED:
            a->quit_armed = true;
            fprintf(stderr,
                    "wsap_editor: unsaved changes; press Ctrl+Q again to discard\n");
            app_show_title(a,
                "wsap_editor - unsaved changes - Ctrl+Q again to discard");
            return false;
        case UI_EDITOR_CLOSE_FAILED:
            fprintf(stderr, "wsap_editor: cannot save the document: %s\n",
                    strerror(errno));
            app_show_title(a,
                "wsap_editor - save failed - the window stays open");
            return false;
        }
    }
    /* Every document is safe. The confirmation is spent. */
    a->quit_armed = false;
    yasl_loop_quit(a->loop);
    return true;
}

/* Rebuilds the font and the layout scale for a surface scale. */
static bool app_apply_scale(struct app *a, double scale)
{
    if (!a)
        return false;
    if (!isfinite(scale) || scale <= 0.0)
        scale = 1.0;
    float dpi = (float)scale;
    if (a->font && fabsf(dpi - a->scale.dpi_scale) < 0.001f) {
        /* The font already matches. The surface still needs the scale. */
        ui_surface_set_scale(&a->ui, a->scale);
        return true;
    }
    struct font_desc desc = {
        .size = { .pt = 13, .scale_120 = (uint32_t)lround(scale * 120.0) },
    };
    struct font_instance *font = font_instance_acquire(&desc);
    if (!font)
        return false;
    if (a->font)
        font_instance_unref(a->font);
    a->font = font;
    font_bind_thread(font);
    const struct font_metrics *metrics = font_instance_metrics(font);
    a->scale = (struct css_scale_context){
        .dpi_scale = dpi,
        .cell_w = (float)metrics->cell_w,
        .cell_h = (float)metrics->cell_h,
    };
    ui_surface_set_scale(&a->ui, a->scale);
    return true;
}

void app_event(void *userdata, const yasl_event *event)
{
    struct app *a = userdata;
    /* An edit of a pane disarms a save fallback. The user confirms the
     * fallback for the text that the title described. */
    uint64_t revisions[2] = {
        ui_editor_view_text_revision(&a->view),
        ui_editor_view_text_revision(&a->alt_view),
    };
    switch (event->type) {
    case YASL_EVENT_CLOSE:
    case YASL_EVENT_QUIT:
        app_request_quit(a, false);
        return;
    case YASL_EVENT_REFRESH:
        app_draw(a);
        return;
    case YASL_EVENT_WINDOW:
        app_apply_scale(a, event->window.scale);
        app_draw(a);
        return;
    case YASL_EVENT_KEY: {
        if (a->prompt_view && event->action != YASL_KEY_RELEASE &&
            (event->key.key == YASL_KEY_ESCAPE ||
             (event->action == YASL_KEY_PRESS &&
              (event->key.key == YASL_KEY_ENTER ||
               event->key.key == YASL_KEY_KP_ENTER)))) {
            if (event->key.key == YASL_KEY_ESCAPE)
                app_prompt_close(a, false);
            else
                app_prompt_accept(a);
            break;
        }
        if (event->action == YASL_KEY_PRESS &&
            (event->mods & YASL_MOD_CTRL) &&
            event->key.key == YASL_KEY_Q) {
            app_request_quit(a, false);
            return;
        }
        if (event->action != YASL_KEY_RELEASE &&
            event->key.key == YASL_KEY_ESCAPE &&
            (a->quit_armed || a->save_fallback)) {
            /* The user cancels the discard confirmation or the UTF-8
             * fallback. */
            a->quit_armed = false;
            a->save_fallback = NULL;
            app_set_title(a);
            return;
        }
        if (event->action == YASL_KEY_PRESS &&
            (event->mods & YASL_MOD_CTRL) &&
            event->key.key == YASL_KEY_S) {
            /* Ctrl+Shift+S, and Ctrl+S on a pane with no path, ask for a
             * path. The open prompt ignores both. */
            struct editor_document *document =
                ui_editor_view_document(app_active_view(a));
            if (a->prompt_view)
                return;
            if ((event->mods & YASL_MOD_SHIFT) || !document ||
                !editor_document_path(document))
                app_prompt_open(a);
            else if (app_save(a))
                app_draw(a);
            break;
        }
        /* A key release and a caret move are not document changes, so a
         * discard confirmation stays. A key press that changes the text
         * cancels it. */
        struct ui_event ui = ui_key(event);
        bool handled = ui_surface_dispatch(&a->ui, &ui);
        /* The editor takes Tab, and the surface ignores a Tab chord with
         * Ctrl. Ctrl+Tab and Ctrl+Shift+Tab move the focus between panes. */
        if (!handled && event->action == YASL_KEY_PRESS &&
            event->key.key == YASL_KEY_TAB &&
            (event->mods & (YASL_MOD_CTRL | YASL_MOD_ALT | YASL_MOD_SUPER)) ==
                YASL_MOD_CTRL) {
            if (event->mods & YASL_MOD_SHIFT)
                ui_surface_focus_prev(&a->ui);
            else
                ui_surface_focus_next(&a->ui);
        }
        if (a->quit_armed &&
            (ui_editor_view_text_revision(&a->view) != revisions[0] ||
             ui_editor_view_text_revision(&a->alt_view) != revisions[1])) {
            a->quit_armed = false;
            app_set_title(a);
        }
        break;
    }
    case YASL_EVENT_TEXT: {
        a->quit_armed = false;
        struct ui_event ui = ui_event_text(event->text ? event->text : "",
                                           event->length,
                                           event->time_ns / 1000000u);
        ui_surface_dispatch(&a->ui, &ui);
        break;
    }
    case YASL_EVENT_POINTER: {
        struct ui_event ui = ui_pointer(a, event);
        ui_surface_dispatch(&a->ui, &ui);
        break;
    }
    case YASL_EVENT_SCROLL: {
        struct ui_event ui = ui_scroll(a, event);
        ui_surface_dispatch(&a->ui, &ui);
        break;
    }
    case YASL_EVENT_COMPOSITION: {
        a->quit_armed = false;
        struct ui_event ui = ui_ime(event, false);
        ui_surface_dispatch(&a->ui, &ui);
        break;
    }
    case YASL_EVENT_TEXT_EDIT: {
        a->quit_armed = false;
        struct ui_event ui = ui_ime(event, true);
        ui_surface_dispatch(&a->ui, &ui);
        break;
    }
    case YASL_EVENT_CLIPBOARD:
        if (event->action == YASL_TRANSFER_OK && event->text) {
            a->quit_armed = false;
            struct ui_event ui = ui_event_paste(event->text, event->length,
                                                event->time_ns / 1000000u);
            ui_surface_dispatch(&a->ui, &ui);
        }
        break;
    default:
        break;
    }
    if (a->save_fallback &&
        (ui_editor_view_text_revision(&a->view) != revisions[0] ||
         ui_editor_view_text_revision(&a->alt_view) != revisions[1])) {
        a->save_fallback = NULL;
        app_set_title(a);
    }
    app_sync_status(a);
    if (a->draw_pending) {
        a->draw_pending = false;
        app_draw(a);
    }
}

struct app *app_create(int argc, char **argv, int *status)
{
    /* Every failure path reports 2 until the app is complete. */
    if (status)
        *status = 2;
    struct app *a = calloc(1, sizeof(*a));
    if (!a)
        return NULL;
    a->debug_fd = -1;
    a->debug_watch = -1;
    a->width = 1100;
    a->height = 760;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--help")) {
            app_usage(stdout);
            if (status)
                *status = 0;
            app_destroy(a);
            return NULL;
        } else if (!strcmp(argv[i], "--debug-socket") && i + 1 < argc) {
            a->debug_path = argv[++i];
        } else if (!strcmp(argv[i], "--width") && i + 1 < argc) {
            a->width = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--height") && i + 1 < argc) {
            a->height = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--")) {
            for (i++; i < argc; i++) {
                if (a->path)
                    fprintf(stderr, "wsap_editor: open only %s; ignore %s\n",
                            a->path, argv[i]);
                else
                    a->path = parse_location(argv[i], a);
            }
        } else if (argv[i][0] == '-' && argv[i][1] != '\0') {
            fprintf(stderr, "wsap_editor: unknown option %s\n", argv[i]);
            app_usage(stderr);
            app_destroy(a);
            return NULL;
        } else {
            if (a->path) {
                fprintf(stderr, "wsap_editor: open only %s; ignore %s\n",
                        a->path, argv[i]);
                continue;
            }
            a->path = parse_location(argv[i], a);
        }
    }
    if (a->width < 64 || a->height < 64) {
        fprintf(stderr, "wsap_editor: window size is too small\n");
        app_destroy(a);
        return NULL;
    }

    struct font_settings settings = {
        .family = NULL,
        .size_pt = 13,
    };
    font_apply_settings(NULL, &settings);
    if (!render_init()) {
        fprintf(stderr, "wsap_editor: cannot start the font system\n");
        app_destroy(a);
        return NULL;
    }
    struct font_desc font_desc = {
        .size = { .pt = 13, .scale_120 = 120 },
    };
    a->font = font_instance_acquire(&font_desc);
    if (!a->font) {
        fprintf(stderr, "wsap_editor: no font instance\n");
        render_shutdown();
        app_destroy(a);
        return NULL;
    }
    font_bind_thread(a->font);
    const struct font_metrics *metrics = font_instance_metrics(a->font);
    a->scale = (struct css_scale_context){
        .dpi_scale = 1.0f,
        .cell_w = (float)metrics->cell_w,
        .cell_h = (float)metrics->cell_h,
    };

    a->loop = yasl_loop_create();
    if (!a->loop) {
        fprintf(stderr, "wsap_editor: cannot create the event loop\n");
        app_destroy(a);
        return NULL;
    }
    struct yasl_options options = {
        .app_id = "org.wsap.editor",
        .loop = a->loop,
        .on_event = app_event,
        .userdata = a,
    };
    if (yasl_init(&options) != 0) {
        fprintf(stderr, "wsap_editor: cannot start the window system\n");
        app_destroy(a);
        return NULL;
    }
    struct yasl_surface_options surface_options = {
        .title = a->path ? a->path : "wsap_editor",
        .width = a->width,
        .height = a->height,
        .type = YASL_SURFACE_CPU,
    };
    a->surface = yasl_surface_create(&surface_options);
    if (!a->surface) {
        fprintf(stderr, "wsap_editor: cannot create the window\n");
        app_destroy(a);
        return NULL;
    }

    struct ui_surface_host host = {
        .request_frame = app_ui_request_frame,
        .copy_text = app_ui_copy_text,
        .paste_text = app_ui_paste_text,
        .copy_primary = app_ui_copy_primary,
        .paste_primary = app_ui_paste_primary,
        .set_text_input = app_ui_set_text_input,
    };
    ui_surface_init(&a->ui, &host, a);
    ui_surface_set_sheet(&a->ui, css_default_sheet());
    if (css_parse(&a->sheet, APP_CSS))
        ui_surface_set_overlay_sheet(&a->ui, &a->sheet);
    app_apply_scale(a, yasl_surface_get_info(a->surface).scale);
    ui_surface_resize(&a->ui, (struct vector2i){.x = a->width, .y = a->height});

    if (!app_mount(a)) {
        fprintf(stderr, "wsap_editor: cannot mount the editor shell\n");
        app_destroy(a);
        return NULL;
    }
    if (!ui_editor_view_open(&a->view, a->path)) {
        fprintf(stderr, "wsap_editor: cannot open %s\n",
                a->path ? a->path : "the new document");
        app_destroy(a);
        return NULL;
    }
    if (!ui_editor_view_open(&a->alt_view, NULL)) {
        fprintf(stderr, "wsap_editor: cannot open the second pane\n");
        app_destroy(a);
        return NULL;
    }
    if (a->has_location) {
        struct editor_position pos = {
            .line = a->line > 0 ? a->line - 1 : 0,
            .character = a->column > 0 ? a->column - 1 : 0,
        };
        ui_editor_view_set_caret(&a->view, pos);
        ui_editor_view_scroll_to_line(&a->view, pos.line);
    }
    app_sync_status(a);
    app_set_title(a);

    if (a->debug_path && !app_debug_start(a)) {
        fprintf(stderr, "wsap_editor: cannot listen on %s\n", a->debug_path);
        app_destroy(a);
        return NULL;
    }
    app_draw(a);
    if (status)
        *status = 0;
    return a;
}

int app_main(int argc, char **argv)
{
    int status = 0;
    struct app *app = app_create(argc, argv, &status);
    if (!app)
        return status;
    int result = app_run(app);
    app_destroy(app);
    ui_shutdown();
    return result;
}

int app_run(struct app *a)
{
    if (!a || !a->loop)
        return 1;
    return yasl_loop_run(a->loop);
}

void app_scroll(struct app *a, int lines)
{
    if (!a || lines == 0)
        return;
    ui_editor_view_scroll_lines(&a->view, lines);
    app_draw(a);
}

void app_draw(struct app *a)
{
    if (!a || !a->surface || !a->shell.widget.ops)
        return;
    struct yasl_surface_info info = yasl_surface_get_info(a->surface);
    if (info.pixel_width <= 0 || info.pixel_height <= 0)
        return;
    int pw = 0, ph = 0;
    uint32_t *pixels = yasl_cpu_pixels(a->surface, &pw, &ph);
    if (!pixels || pw <= 0 || ph <= 0)
        return;

    int status_h = ui_status_bar_height(&a->status);
    if (status_h < 1)
        status_h = 1;
    if (status_h > ph - 1)
        status_h = ph - 1;
    struct ui_widget *root = &a->shell.widget;
    ui_widget_set_fixed_size(ui_split_view_widget(&a->split),
                             (struct vector2i){ .x = pw, .y = ph - status_h });
    ui_widget_set_fixed_size(ui_status_bar_widget(&a->status),
                             (struct vector2i){ .x = pw, .y = status_h });
    /* The prompt takes the place of the status bar. Its label keeps the
     * width of its text, and the entry takes the rest of the row. */
    ui_widget_set_fixed_size(&a->prompt.widget,
                             (struct vector2i){ .x = pw, .y = status_h });
    const char *label = ui_label_text(&a->prompt_label);
    int label_w = (ui_text_run_cells(label, strlen(label)) + 2) *
                  ui_widget_text_style(&a->scale).advance;
    if (label_w > pw)
        label_w = pw;
    ui_widget_set_fixed_size(ui_label_widget(&a->prompt_label),
                             (struct vector2i){ .x = label_w, .y = status_h });
    ui_widget_set_fixed_size(ui_input_widget(&a->prompt_input),
                             (struct vector2i){ .x = pw - label_w,
                                                .y = status_h });
    ui_widget_set_fixed_size(root, (struct vector2i){.x = pw, .y = ph});
    ui_surface_resize(&a->ui, (struct vector2i){.x = pw, .y = ph});
    app_sync_status(a);
    ui_surface_prepare(&a->ui);

    ui_scene_destroy(&a->scene);
    if (!ui_surface_build_scene(&a->ui, &a->scene))
        return;
    if (a->overlay_flags) {
        struct ui_debug_view view = {
            .name = "wsap_editor",
            .root = root,
            .surface = &a->ui,
            .scene = &a->scene,
        };
        struct ui_debug_overlay overlay = {
            .selected = a->overlay_selected,
            .pointer = a->pointer,
            .flags = a->overlay_flags,
            .has_pointer = a->has_pointer,
        };
        ui_debug_overlay_append(&a->scene, &view, &overlay);
    }

    for (int i = 0; i < pw * ph; i++)
        pixels[i] = 0xFF1E1E1E;
    ui_scene_paint(a->font, pixels, pw, ph, &a->scene);

    if (a->frame_width != pw || a->frame_height != ph) {
        uint32_t *grown = realloc(a->frame, (size_t)pw * (size_t)ph * sizeof(uint32_t));
        if (grown) {
            a->frame = grown;
            a->frame_width = pw;
            a->frame_height = ph;
        }
    }
    if (a->frame && a->frame_width == pw && a->frame_height == ph)
        memcpy(a->frame, pixels, (size_t)pw * (size_t)ph * sizeof(uint32_t));
    yasl_cpu_present(a->surface);
}

void app_destroy(struct app *a)
{
    if (!a)
        return;
    app_debug_stop(a);
    app_unmount(a);
    ui_surface_destroy(&a->ui);
    css_sheet_clear(&a->sheet);
    ui_scene_destroy(&a->scene);
    if (a->surface)
        yasl_surface_destroy(a->surface);
    if (a->loop) {
        yasl_shutdown();
        yasl_loop_destroy(a->loop);
    }
    if (a->font) {
        font_instance_unref(a->font);
        a->font = NULL;
    }
    render_shutdown();
    free(a->frame);
    free(a->path);
    free(a);
}
