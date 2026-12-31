#define _POSIX_C_SOURCE 200809L

#include "ui/python/console.h"
#include "ui/panels.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>

enum { LOG_BYTES = 1024 * 1024, LINE_BYTES = 8192, MAX_SELECTION = 4 * 1024 * 1024 };

struct wsap_python_console *wsap_python_current_console(const wsap_ide *ide)
{
    return ide && ide->console_index < ide->console_count ? ide->consoles[ide->console_index] : NULL;
}

static size_t row_index(const struct wsap_python_console *c, size_t index)
{
    return (c->start + index) % (sizeof(c->lines) / sizeof(c->lines[0]));
}

const struct wsap_console_line *wsap_python_console_line(const struct wsap_python_console *c,
                                                         size_t index)
{
    return c && index < c->count ? &c->lines[row_index(c, index)] : NULL;
}

static void drop_line(struct wsap_python_console *c)
{
    char *old = c->lines[c->start].text;
    c->bytes -= strlen(old) + 1;
    free(old);
    c->start = row_index(c, 1);
    --c->count;
}

static void append(struct wsap_python_console *c, enum wsap_console_kind kind,
                   const char *prefix, const char *text, size_t length)
{
    size_t start = strlen(prefix);
    bool truncate = length > LINE_BYTES;
    if (truncate) {
        length = LINE_BYTES;
        while (length && ((unsigned char)text[length] & 0xc0) == 0x80) --length;
    }
    size_t bytes = start + length + (truncate ? 4 : 1);
    char *line = malloc(bytes);
    if (!line) return;
    memcpy(line, prefix, start);
    memcpy(line + start, text, length);
    memcpy(line + start + length, truncate ? "..." : "", truncate ? 4 : 1);
    while (c->count > 0 &&
           (c->count == sizeof(c->lines) / sizeof(c->lines[0]) || c->bytes + bytes > LOG_BYTES))
        drop_line(c);
    c->lines[row_index(c, c->count)] = (struct wsap_console_line){line, kind};
    ++c->count;
    c->bytes += bytes;
    ++c->generation;
}

static void receive(void *data, const char *line, size_t length)
{
    append(data, WSAP_CONSOLE_OUTPUT, "", line, length);
}

static void clear(struct wsap_python_console *c)
{
    while (c->count) drop_line(c);
    ++c->generation;
}

static void dispose(struct wsap_python_console *c)
{
    wsap_kernel_free(c->kernel);
    wsap_search_history_clear(&c->history);
    clear(c);
    free(c->root);
    free(c->interpreter);
    free(c->draft);
    free(c->pending);
    free(c);
}

static void remember_draft(wsap_ide *ide)
{
    struct wsap_python_console *c = wsap_python_current_console(ide);
    if (!c || !ide->dock_python_input) return;
    free(c->draft);
    c->draft = strdup(wui_tk_input_text(ide->dock_python_input));
}

static void restore_draft(wsap_ide *ide)
{
    struct wsap_python_console *c = wsap_python_current_console(ide);
    if (ide->dock_python_input)
        wui_tk_input_set_text(ide->dock_python_input, c && c->draft ? c->draft : "");
}

static void remove_console(wsap_ide *ide, size_t index)
{
    dispose(ide->consoles[index]);
    --ide->console_count;
    if (index < ide->console_count) {
        memmove(ide->consoles + index, ide->consoles + index + 1,
                (ide->console_count - index) * sizeof(*ide->consoles));
    }
    if (ide->console_index && (index < ide->console_index || ide->console_index == ide->console_count))
        --ide->console_index;
}

void wsap_python_close_consoles(wsap_ide *ide, const char *root, bool refresh)
{
    size_t before = ide->console_count;
    if (refresh && root) remember_draft(ide);
    for (size_t i = before; i; --i) {
        if (!root || !strcmp(root, ide->consoles[i - 1]->root)) remove_console(ide, i - 1);
    }
    if (refresh && before != ide->console_count) {
        wsap_panels_rebuild_for(ide, WSAP_PANEL_PYTHON);
        restore_draft(ide);
    }
}

void wsap_python_cycle_console(wsap_ide *ide, int direction)
{
    if (ide->console_count < 2) return;
    remember_draft(ide);
    size_t shift = direction < 0 ? ide->console_count - 1 : 1;
    ide->console_index = (ide->console_index + shift) % ide->console_count;
    wsap_ide_focus_dock_panel(ide, WSAP_PANEL_PYTHON);
    restore_draft(ide);
}

static bool start(wsap_ide *ide, const char *root, const char *python, const char *venv)
{
    for (size_t i = 0; i < ide->console_count; ++i) {
        struct wsap_python_console *c = ide->consoles[i];
        if (strcmp(root, c->root) || strcmp(python, c->interpreter)) continue;
        if (c->kernel && wsap_kernel_running(c->kernel)) {
            ide->console_index = i;
            return true;
        }
        remove_console(ide, i);
        break;
    }
    if (ide->console_count == WSAP_CONSOLE_MAX) {
        wsap_ide_show_toast(ide, "Close a Python console before opening another", NULL);
        return false;
    }
    struct wsap_python_console *c = calloc(1, sizeof(*c));
    if (!c) return false;
    c->root = strdup(root);
    c->interpreter = strdup(python);
    if (!c->root || !c->interpreter || !(c->kernel = wsap_kernel_start(python, root, venv))) {
        dispose(c);
        wsap_ide_show_toast(ide, "Could not start the selected Python interpreter", NULL);
        return false;
    }
    ide->console_index = ide->console_count;
    ide->consoles[ide->console_count++] = c;
    return true;
}

static char *selected_code(const wsap_editor_view *ev, uint32_t *first)
{
    const struct editor_text *text = editor_document_text(ev->doc);
    const struct wsap_cursor *cursor = wsap_cursors_primary_const(&ev->cursors);
    if (!cursor) return NULL;
    uint64_t start = wsap_cursor_start(*cursor), end = wsap_cursor_end(*cursor);
    if (!editor_text_locate(text, start, first, NULL)) return NULL;
    if (start == end) {
        struct editor_line line;
        if (!editor_text_line(text, *first, &line)) return NULL;
        start = line.start;
        end = start + line.length;
    }
    ++*first;
    if (end - start > MAX_SELECTION || start == end) return NULL;
    size_t size = (size_t)(end - start);
    char *code = malloc(size + 1);
    if (!code) return NULL;
    if (editor_text_copy(text, start, size, code) != size || memchr(code, 0, size)) {
        free(code);
        return NULL;
    }
    code[size] = 0;
    return code;
}

static bool submit(wsap_ide *ide, const char *code, const char *path, uint32_t first)
{
    struct wsap_python_console *c = wsap_python_current_console(ide);
    if (!c || !wsap_settings_is_path_trusted(&ide->settings, c->root)) {
        wsap_ide_show_toast(ide, "Open a Python console in a trusted project first", NULL);
        return false;
    }
    if (wsap_kernel_busy(c->kernel)) {
        wsap_ide_show_toast(ide, wsap_kernel_reading(c->kernel) ?
            "Python is waiting for input in the console" : "The Python console is busy", NULL);
        return false;
    }
    if (!wsap_kernel_submit(c->kernel, code, path, first)) {
        wsap_ide_show_toast(ide, "Python stopped. Reopen the console.", NULL);
        return false;
    }
    c->status = 0;
    const char *line = code;
    for (size_t i = 0; *line; ++i) {
        if (i == 100) {
            append(c, WSAP_CONSOLE_COMMAND, "", "...", 3);
            break;
        }
        size_t size = strcspn(line, "\r\n");
        append(c, WSAP_CONSOLE_COMMAND, i ? "... " : ">>> ", line, size);
        line += size;
        if (*line == '\r') ++line;
        if (*line == '\n') ++line;
    }
    size_t size = strcspn(code, "\r\n");
    if (size <= LINE_BYTES && !code[size + strspn(code + size, "\r\n")]) {
        char *command = strndup(code, size);
        if (command) wsap_search_history_push(&c->history, command);
        free(command);
    }
    free(c->pending);
    c->pending = NULL;
    return true;
}

void wsap_python_open_console(wsap_ide *ide, const char *root, const char *interpreter,
                              const char *venv, const wsap_tab *source)
{
    if (!wsap_settings_is_path_trusted(&ide->settings, root)) return;
    if (source && !source->editor) return;
    uint32_t first = 0;
    char *code = source ? selected_code(source->editor, &first) : NULL;
    if (source && (!code || !code[strspn(code, " \t\n\r")])) {
        wsap_ide_show_toast(ide, "Select Python code or place the cursor on a non-empty line (up to 4 MiB)", NULL);
        free(code);
        return;
    }
    remember_draft(ide);
    if (start(ide, root, interpreter, venv)) {
        if (source) {
            submit(ide, code, source->path, first);
            wsap_ide_activate_dock_panel(ide, WSAP_PANEL_PYTHON);
        } else {
            wsap_ide_focus_dock_panel(ide, WSAP_PANEL_PYTHON);
        }
        restore_draft(ide);
    }
    free(code);
}

bool wsap_python_console_submit(wsap_ide *ide, const char *command)
{
    struct wsap_python_console *c = wsap_python_current_console(ide);
    if (!c || !command) return false;
    if (wsap_kernel_reading(c->kernel)) {
        if (!wsap_settings_is_path_trusted(&ide->settings, c->root) ||
            !wsap_kernel_reply(c->kernel, command)) return false;
    } else if (!*command || !submit(ide, command, "<console>", 1)) return false;
    free(c->draft);
    c->draft = NULL;
    wsap_panels_rebuild_for(ide, WSAP_PANEL_PYTHON);
    return true;
}

void wsap_python_console_action(wsap_ide *ide, wsap_action_id action)
{
    struct wsap_python_console *c = wsap_python_current_console(ide);
    if (!c) return;
    switch (action) {
    case WSAP_ACT_PYTHON_CLEAR_CONSOLE:
        clear(c);
        break;
    case WSAP_ACT_PYTHON_CLOSE_CONSOLE:
        remove_console(ide, ide->console_index);
        restore_draft(ide);
        break;
    case WSAP_ACT_PYTHON_INTERRUPT_CONSOLE:
        if (wsap_kernel_reading(c->kernel)) wsap_kernel_reply(c->kernel, NULL);
        else if (wsap_kernel_busy(c->kernel)) wsap_kernel_interrupt(c->kernel);
        break;
    default:
        return;
    }
    wsap_panels_rebuild_for(ide, WSAP_PANEL_PYTHON);
}

bool wsap_python_poll_consoles(wsap_ide *ide)
{
    bool changed = false;
    for (size_t i = 0; i < ide->console_count; ++i) {
        struct wsap_python_console *c = ide->consoles[i];
        if (!wsap_kernel_busy(c->kernel)) continue;
        uint64_t generation = c->generation;
        bool reading = wsap_kernel_reading(c->kernel);
        if (!wsap_kernel_poll(c->kernel, receive, c, &c->status)) {
            wsap_kernel_free(c->kernel);
            c->kernel = NULL;
            c->status = -1;
            const char *msg = "Python stopped. Reopen the console to start a new session.";
            append(c, WSAP_CONSOLE_ERROR, "", msg, strlen(msg));
        } else if (!wsap_kernel_busy(c->kernel) && c->status && c->count) {
            c->lines[row_index(c, c->count - 1)].kind = WSAP_CONSOLE_ERROR;
        }
        if (i != ide->console_index) continue;
        if (!wsap_kernel_busy(c->kernel) || wsap_kernel_reading(c->kernel) != reading) {
            wsap_panels_rebuild_for(ide, WSAP_PANEL_PYTHON);
            changed = true;
        }
        if (generation != c->generation) changed = true;
    }
    return changed;
}
