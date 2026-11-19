#define _POSIX_C_SOURCE 200809L

#include "app/app.h"

#include "ui/debug.h"
#include "util/json.h"
#include "util/png.h"
#include "util/unicode/utf8.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#define DEBUG_LINE_MAX 4096
#define DEBUG_ARG_MAX 24

struct debug_client {
    struct app *app;
    struct debug_client *next;
    int fd;
    int watch;
    char line[DEBUG_LINE_MAX];
    size_t length;
};

static int write_all(int fd, const char *data, size_t length)
{
    while (length > 0) {
        ssize_t n = send(fd, data, length, 0);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            return -1;
        data += n;
        length -= (size_t)n;
    }
    return 0;
}

static void reply(struct debug_client *client, struct json_writer *j, bool ok,
                  const char *error)
{
    struct json_writer out = {0};
    json_obj_begin(&out);
    json_key(&out, "ok");
    json_bool(&out, ok);
    json_key(&out, ok ? "result" : "error");
    if (ok)
        json_append(&out, j);
    else
        json_str(&out, error ? error : "unknown error");
    json_obj_end(&out);
    size_t length = 0;
    char *line = json_take(&out, &length);
    if (line) {
        write_all(client->fd, line, length);
        write_all(client->fd, "\n", 1);
        free(line);
    }
    json_reset(j);
}

static void finish(struct debug_client *client)
{
    struct app *a = client->app;
    for (struct debug_client **slot = &a->debug_clients; *slot;
         slot = &(*slot)->next) {
        if (*slot == client) {
            *slot = client->next;
            break;
        }
    }
    if (client->watch > 0)
        yasl_loop_del_fd(a->loop, client->watch);
    close(client->fd);
    free(client);
}

static int split(char *line, char **argv, int cap)
{
    int argc = 0;
    char *read = line, *write = line;
    while (*read) {
        while (*read == ' ' || *read == '\t')
            read++;
        if (!*read)
            break;
        if (argc == cap)
            break;
        argv[argc++] = write;
        bool quoted = false;
        while (*read && (quoted || (*read != ' ' && *read != '\t'))) {
            if (*read == '"') {
                quoted = !quoted;
                read++;
            } else if (*read == '\\' && read[1]) {
                *write++ = read[1];
                read += 2;
            } else {
                *write++ = *read++;
            }
        }
        if (*read)
            read++;
        *write++ = '\0';
    }
    return argc;
}

static bool fail(char *error, size_t capacity, const char *format, ...)
{
    va_list ap;
    va_start(ap, format);
    vsnprintf(error, capacity, format, ap);
    va_end(ap);
    return false;
}

static bool parse_int(const char *text, int *out)
{
    if (!text || !*text)
        return false;
    char *end = NULL;
    long value = strtol(text, &end, 10);
    if (!end || *end || value < -1000000 || value > 1000000)
        return false;
    *out = (int)value;
    return true;
}

static struct ui_debug_view view_of(struct app *a)
{
    return (struct ui_debug_view){
        .name = "wsap_editor",
        .root = ui_surface_root(&a->ui),
        .surface = &a->ui,
        .scene = &a->scene,
    };
}

static bool build_scene(struct app *a)
{
    ui_surface_prepare(&a->ui);
    ui_scene_destroy(&a->scene);
    return ui_surface_build_scene(&a->ui, &a->scene);
}

static void write_widget_ref(struct json_writer *j,
                             const struct ui_debug_view *view,
                             const struct ui_widget *widget)
{
    char path[256];
    if (!widget || !ui_debug_path(view->root, widget, path, sizeof(path))) {
        json_null(j);
        return;
    }
    json_obj_begin(j);
    json_key(j, "type");
    json_str(j, ui_debug_type_name(widget));
    json_key(j, "path");
    json_str(j, path);
    json_obj_end(j);
}

static bool cmd_tree(struct app *a, int argc, char **argv,
                     struct json_writer *j, char *error, size_t capacity)
{
    struct ui_debug_view view = view_of(a);
    const struct ui_widget *start = NULL;
    int depth = -1;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--depth") && i + 1 < argc) {
            if (!parse_int(argv[++i], &depth))
                return fail(error, capacity, "expected an integer depth");
        } else {
            start = ui_debug_find(view.root, argv[i]);
            if (!start)
                return fail(error, capacity, "no widget matches '%s'",
                            argv[i]);
        }
    }
    ui_debug_write_tree(j, &view, start, depth);
    return true;
}

static bool cmd_widget(struct app *a, int argc, char **argv,
                       struct json_writer *j, char *error, size_t capacity)
{
    struct ui_debug_view view = view_of(a);
    const struct ui_widget *widget =
        ui_debug_find(view.root, argc > 1 ? argv[1] : "/");
    if (!widget)
        return fail(error, capacity, "no widget matches '%s'",
                    argc > 1 ? argv[1] : "/");
    ui_debug_write_widget(j, &view, widget);
    return true;
}

static bool cmd_hit(struct app *a, int argc, char **argv,
                    struct json_writer *j, char *error, size_t capacity)
{
    if (argc < 3)
        return fail(error, capacity, "usage: hit X Y");
    struct vector2i point;
    if (!parse_int(argv[1], &point.x) || !parse_int(argv[2], &point.y))
        return fail(error, capacity, "expected integer coordinates");
    a->pointer = point;
    a->has_pointer = true;
    struct ui_debug_view view = view_of(a);
    ui_debug_write_hit(j, &view, point);
    return true;
}

static bool cmd_scene(struct app *a, int argc, char **argv,
                      struct json_writer *j, char *error, size_t capacity)
{
    struct ui_debug_view view = view_of(a);
    const struct ui_widget *filter = NULL;
    if (argc > 1) {
        filter = ui_debug_find(view.root, argv[1]);
        if (!filter)
            return fail(error, capacity, "no widget matches '%s'", argv[1]);
    }
    if (!build_scene(a))
        return fail(error, capacity, "cannot build the scene");
    ui_debug_write_scene(j, &view, filter);
    return true;
}

static bool cmd_lint(struct app *a, int argc, char **argv,
                     struct json_writer *j, char *error, size_t capacity)
{
    (void)argc;
    (void)argv;
    if (!build_scene(a))
        return fail(error, capacity, "cannot build the scene");
    struct ui_debug_view view = view_of(a);
    ui_debug_write_lint(j, &view);
    return true;
}

static const struct {
    const char *name;
    unsigned flag;
} OVERLAY_FLAGS[] = {
    { "bounds", UI_DEBUG_OVERLAY_BOUNDS },
    { "box", UI_DEBUG_OVERLAY_BOX },
    { "text", UI_DEBUG_OVERLAY_TEXT },
    { "parts", UI_DEBUG_OVERLAY_PARTS },
    { "label", UI_DEBUG_OVERLAY_LABEL },
    { "lint", UI_DEBUG_OVERLAY_LINT },
};

#define OVERLAY_FLAG_COUNT (sizeof(OVERLAY_FLAGS) / sizeof(OVERLAY_FLAGS[0]))

static bool overlay_flag(const char *name, unsigned *out)
{
    if (!strcmp(name, "all")) {
        *out = ~0u;
        return true;
    }
    if (!strcmp(name, "default") || !strcmp(name, "on")) {
        *out = UI_DEBUG_OVERLAY_DEFAULT;
        return true;
    }
    for (size_t i = 0; i < OVERLAY_FLAG_COUNT; i++) {
        if (!strcmp(name, OVERLAY_FLAGS[i].name)) {
            *out = OVERLAY_FLAGS[i].flag;
            return true;
        }
    }
    return false;
}

static bool cmd_overlay(struct app *a, int argc, char **argv,
                        struct json_writer *j, char *error, size_t capacity)
{
    struct ui_debug_view view = view_of(a);
    unsigned flags = a->overlay_flags;
    const struct ui_widget *selected = a->overlay_selected;
    bool replaced = false;
    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        unsigned flag = 0;
        if (!strcmp(arg, "off")) {
            flags = 0;
        } else if (!strcmp(arg, "toggle")) {
            flags = flags ? 0 : UI_DEBUG_OVERLAY_DEFAULT;
        } else if (!strcmp(arg, "select") && i + 1 < argc) {
            const char *selector = argv[++i];
            if (!strcmp(selector, "none")) {
                selected = NULL;
            } else {
                selected = ui_debug_find(view.root, selector);
                if (!selected)
                    return fail(error, capacity, "no widget matches '%s'",
                                selector);
            }
        } else if ((arg[0] == '+' || arg[0] == '-') &&
                   overlay_flag(arg + 1, &flag)) {
            flags = arg[0] == '+' ? flags | flag : flags & ~flag;
        } else if (overlay_flag(arg, &flag)) {
            flags = replaced ? flags | flag : flag;
            replaced = true;
        } else {
            return fail(error, capacity, "unknown overlay argument '%s'", arg);
        }
    }
    a->overlay_flags = flags;
    a->overlay_selected = selected;
    app_draw(a);
    json_obj_begin(j);
    json_key(j, "flags");
    json_arr_begin(j);
    for (size_t i = 0; i < OVERLAY_FLAG_COUNT; i++)
        if (flags & OVERLAY_FLAGS[i].flag)
            json_str(j, OVERLAY_FLAGS[i].name);
    json_arr_end(j);
    json_key(j, "selected");
    write_widget_ref(j, &view, selected);
    json_obj_end(j);
    return true;
}

static bool cmd_frame(struct app *a, int argc, char **argv,
                      struct json_writer *j, char *error, size_t capacity)
{
    (void)argc;
    (void)argv;
    app_draw(a);
    if (!build_scene(a))
        return fail(error, capacity, "cannot build the scene");
    json_obj_begin(j);
    json_key(j, "size");
    json_vec(j, ui_surface_viewport(&a->ui));
    json_key(j, "ops");
    json_uint(j, a->scene.n_ops);
    json_key(j, "frame");
    json_obj_begin(j);
    json_key(j, "width");
    json_int(j, a->frame_width);
    json_key(j, "height");
    json_int(j, a->frame_height);
    json_obj_end(j);
    json_obj_end(j);
    return true;
}

static bool cmd_screenshot(struct app *a, int argc, char **argv,
                           struct json_writer *j, char *error, size_t capacity)
{
    if (argc < 2)
        return fail(error, capacity, "usage: screenshot PATH.png");
    if (!a->frame || a->frame_width <= 0)
        app_draw(a);
    if (!a->frame || a->frame_width <= 0)
        return fail(error, capacity, "no frame to capture");
    if (!png_write_xrgb(argv[1], a->frame,
                        (struct vector2i){.x = a->frame_width,
                                          .y = a->frame_height},
                        a->frame_width))
        return fail(error, capacity, "cannot write %s: %s", argv[1],
                    strerror(errno));
    json_obj_begin(j);
    json_key(j, "path");
    json_str(j, argv[1]);
    json_key(j, "size");
    json_vec(j, (struct vector2i){.x = a->frame_width,
                                  .y = a->frame_height});
    json_obj_end(j);
    return true;
}

static const struct {
    const char *name;
    enum ui_key key;
} KEY_NAMES[] = {
    { "enter", UI_KEY_ENTER },
    { "return", UI_KEY_ENTER },
    { "escape", UI_KEY_ESCAPE },
    { "esc", UI_KEY_ESCAPE },
    { "tab", UI_KEY_TAB },
    { "backspace", UI_KEY_BACKSPACE },
    { "delete", UI_KEY_DELETE },
    { "del", UI_KEY_DELETE },
    { "insert", UI_KEY_INSERT },
    { "up", UI_KEY_UP },
    { "down", UI_KEY_DOWN },
    { "left", UI_KEY_LEFT },
    { "right", UI_KEY_RIGHT },
    { "home", UI_KEY_HOME },
    { "end", UI_KEY_END },
    { "pageup", UI_KEY_PAGE_UP },
    { "page-up", UI_KEY_PAGE_UP },
    { "page_up", UI_KEY_PAGE_UP },
    { "pagedown", UI_KEY_PAGE_DOWN },
    { "page-down", UI_KEY_PAGE_DOWN },
    { "page_down", UI_KEY_PAGE_DOWN },
    { "space", UI_KEY_CHAR },
};

static bool key_name(const char *name, enum ui_key *key)
{
    if (name[0] == 'f' && name[1] >= '1' && name[1] <= '9') {
        char *end = NULL;
        long index = strtol(name + 1, &end, 10);
        if (end && !*end && index >= 1 && index <= 25) {
            *key = (enum ui_key)(UI_KEY_F1 + index - 1);
            return true;
        }
    }
    for (size_t i = 0; i < sizeof(KEY_NAMES) / sizeof(KEY_NAMES[0]); i++) {
        if (!strcmp(name, KEY_NAMES[i].name)) {
            *key = KEY_NAMES[i].key;
            return true;
        }
    }
    return false;
}

struct debug_chord {
    unsigned mods;
    enum ui_key key;
    uint32_t text;
    char bytes[8];
    size_t byte_count;
    bool printable;
};

static bool parse_chord(const char *text, struct debug_chord *out)
{
    char copy[128];
    if (strlen(text) >= sizeof(copy))
        return false;
    strcpy(copy, text);
    char *tokens[8];
    int count = 0;
    char *save = NULL;
    for (char *token = strtok_r(copy, "+", &save);
         token && count < 8;
         token = strtok_r(NULL, "+", &save))
        tokens[count++] = token;
    if (!count)
        return false;
    *out = (struct debug_chord){0};
    for (int i = 0; i + 1 < count; i++) {
        if (!strcmp(tokens[i], "ctrl") || !strcmp(tokens[i], "control"))
            out->mods |= UI_MOD_CTRL;
        else if (!strcmp(tokens[i], "shift"))
            out->mods |= UI_MOD_SHIFT;
        else if (!strcmp(tokens[i], "alt"))
            out->mods |= UI_MOD_ALT;
        else if (!strcmp(tokens[i], "super"))
            out->mods |= UI_MOD_SUPER;
        else
            return false;
    }
    const char *name = tokens[count - 1];
    if (!strcmp(name, "space")) {
        out->key = UI_KEY_CHAR;
        out->text = ' ';
    } else if (key_name(name, &out->key)) {
        if (out->key == UI_KEY_CHAR)
            out->text = ' ';
    } else {
        uint32_t codepoint = 0;
        int length = unicode_utf8_decode_one(name, strlen(name), &codepoint);
        if (length <= 0 || (size_t)length != strlen(name))
            return false;
        out->key = UI_KEY_CHAR;
        out->text = codepoint;
    }
    if (out->key == UI_KEY_CHAR) {
        if ((out->mods & UI_MOD_SHIFT) && out->text >= 'a' && out->text <= 'z')
            out->text -= 'a' - 'A';
        int length = unicode_utf8_encode(out->text, out->bytes);
        if (length <= 0)
            return false;
        out->byte_count = (size_t)length;
        out->printable =
            (out->mods & (UI_MOD_CTRL | UI_MOD_ALT | UI_MOD_SUPER)) == 0;
    }
    return true;
}

static uint64_t now_ms(void)
{
    return yasl_time_ns() / 1000000u;
}

static bool inject_chord(struct app *a, const struct debug_chord *chord)
{
#if defined(__APPLE__)
    enum ui_edit_bindings bindings = UI_EDIT_BINDINGS_MACOS;
#else
    enum ui_edit_bindings bindings = UI_EDIT_BINDINGS_DEFAULT;
#endif
    struct ui_key_event key = {
        .mods = chord->mods,
        .text = chord->text,
        .key = chord->key,
        .edit_unit = ui_edit_unit_for_mods(chord->mods, bindings),
        .edit_command = ui_edit_command_for_key(chord->key, chord->text,
                                                chord->mods, bindings),
        .action = UI_KEY_PRESS,
    };
    struct ui_event event = ui_event_key(key, now_ms());
    ui_surface_dispatch(&a->ui, &event);
    if (chord->printable) {
        struct ui_event text = ui_event_text(chord->bytes, chord->byte_count,
                                             now_ms());
        ui_surface_dispatch(&a->ui, &text);
    }
    key.action = UI_KEY_RELEASE;
    event = ui_event_key(key, now_ms());
    ui_surface_dispatch(&a->ui, &event);
    return true;
}

static bool cmd_key(struct app *a, int argc, char **argv,
                    struct json_writer *j, char *error, size_t capacity)
{
    if (argc < 2)
        return fail(error, capacity, "usage: key CHORD...");
    for (int i = 1; i < argc; i++) {
        struct debug_chord chord;
        if (!parse_chord(argv[i], &chord))
            return fail(error, capacity, "cannot parse key chord '%s'",
                        argv[i]);
        inject_chord(a, &chord);
    }
    json_int(j, argc - 1);
    app_draw(a);
    return true;
}

static bool cmd_text(struct app *a, int argc, char **argv,
                     struct json_writer *j, char *error, size_t capacity)
{
    (void)error;
    (void)capacity;
    size_t total = 0;
    for (int i = 1; i < argc; i++) {
        if (i > 1) {
            struct ui_event space = ui_event_text(" ", 1, now_ms());
            ui_surface_dispatch(&a->ui, &space);
            total++;
        }
        struct ui_event event = ui_event_text(argv[i], strlen(argv[i]),
                                              now_ms());
        ui_surface_dispatch(&a->ui, &event);
        total += strlen(argv[i]);
    }
    json_uint(j, total);
    app_draw(a);
    return true;
}

static bool parse_button(const char *text, int *button)
{
    if (!strcmp(text, "left"))
        *button = POINTER_BUTTON_PRIMARY;
    else if (!strcmp(text, "middle"))
        *button = POINTER_BUTTON_MIDDLE;
    else if (!strcmp(text, "right"))
        *button = POINTER_BUTTON_SECONDARY;
    else if (text[0] >= '0' && text[0] <= '9' && !text[1])
        *button = text[0] - '0';
    else
        return false;
    return true;
}

static void inject_pointer(struct app *a, enum ui_pointer_kind kind,
                           struct vector2i point, int button, int lines)
{
    a->pointer = point;
    /* A leave event means that the pointer is not inside. */
    a->has_pointer = kind != UI_POINTER_LEAVE;
    struct ui_event event = ui_event_pointer((struct ui_pointer_event){
        .pos = point,
        .button = button,
        .scroll_lines = lines,
        .kind = kind,
    }, now_ms());
    ui_surface_dispatch(&a->ui, &event);
}

static bool cmd_pointer(struct app *a, int argc, char **argv,
                        struct json_writer *j, char *error, size_t capacity)
{
    const char *verb = argv[0];
    if (!strcmp(verb, "leave")) {
        inject_pointer(a, UI_POINTER_LEAVE, a->pointer, 0, 0);
        json_str(j, verb);
        app_draw(a);
        return true;
    }
    if (argc < 3)
        return fail(error, capacity, "usage: %s X Y%s", verb,
                    !strcmp(verb, "scroll") ? " LINES" : " [BUTTON]");
    struct vector2i point;
    if (!parse_int(argv[1], &point.x) || !parse_int(argv[2], &point.y))
        return fail(error, capacity, "expected integer coordinates");
    int button = POINTER_BUTTON_PRIMARY;
    int lines = 0;
    if (!strcmp(verb, "scroll")) {
        if (argc < 4 || !parse_int(argv[3], &lines))
            return fail(error, capacity, "usage: scroll X Y LINES");
    } else if (argc > 3 && !parse_button(argv[3], &button)) {
        return fail(error, capacity, "unknown button '%s'", argv[3]);
    }
    inject_pointer(a, UI_POINTER_MOTION, point, POINTER_BUTTON_NONE, 0);
    if (!strcmp(verb, "down") || !strcmp(verb, "click"))
        inject_pointer(a, UI_POINTER_PRESS, point, button, 0);
    if (!strcmp(verb, "up") || !strcmp(verb, "click"))
        inject_pointer(a, UI_POINTER_RELEASE, point, button, 0);
    if (!strcmp(verb, "scroll"))
        inject_pointer(a, UI_POINTER_SCROLL, point, POINTER_WHEEL_UP, lines);
    json_str(j, verb);
    app_draw(a);
    return true;
}

static bool cmd_scroll(struct app *a, int argc, char **argv,
                       struct json_writer *j, char *error, size_t capacity)
{
    if (argc == 2) {
        int lines = 0;
        if (!parse_int(argv[1], &lines))
            return fail(error, capacity, "expected an integer line count");
        app_scroll(a, lines);
        json_obj_begin(j);
        json_key(j, "first_line");
        json_uint(j, ui_editor_view_first_line(&a->view));
        json_obj_end(j);
        return true;
    }
    return cmd_pointer(a, argc, argv, j, error, capacity);
}

static bool cmd_quit(struct app *a, int argc, char **argv,
                     struct json_writer *j, char *error, size_t capacity)
{
    (void)argc;
    (void)argv;
    (void)error;
    (void)capacity;
    /* A debug quit follows the same policy as Ctrl+Q. */
    json_bool(j, app_request_quit(a, false));
    return true;
}

static bool cmd_state(struct app *a, int argc, char **argv,
                      struct json_writer *j, char *error, size_t capacity)
{
    (void)argc;
    (void)argv;
    (void)error;
    (void)capacity;
    struct ui_debug_view view = view_of(a);
    json_obj_begin(j);
    json_key(j, "surface");
    json_obj_begin(j);
    json_key(j, "viewport");
    json_vec(j, ui_surface_viewport(&a->ui));
    json_key(j, "frame_width");
    json_int(j, a->frame_width);
    json_key(j, "frame_height");
    json_int(j, a->frame_height);
    json_obj_end(j);
    json_key(j, "pointer");
    json_obj_begin(j);
    json_key(j, "pos");
    json_vec(j, a->pointer);
    json_key(j, "inside");
    json_bool(j, a->has_pointer);
    json_obj_end(j);
    json_key(j, "document");
    json_obj_begin(j);
    const struct editor_text *text =
        editor_document_text(ui_editor_view_document(&a->view));
    json_key(j, "length");
    json_uint(j, editor_text_length(text));
    json_key(j, "lines");
    json_uint(j, editor_text_line_count(text));
    json_key(j, "modified");
    json_bool(j, editor_document_modified(ui_editor_view_document(&a->view)));
    json_key(j, "caret");
    json_uint(j, ui_editor_view_caret_offset(&a->view));
    json_key(j, "first_line");
    json_uint(j, ui_editor_view_first_line(&a->view));
    json_obj_end(j);
    json_key(j, "focused");
    write_widget_ref(j, &view, ui_surface_focused(&a->ui));
    json_key(j, "captured");
    write_widget_ref(j, &view, ui_surface_captured(&a->ui));
    json_key(j, "overlay");
    json_uint(j, a->overlay_flags);
    json_obj_end(j);
    return true;
}

static bool cmd_windows(struct app *a, int argc, char **argv,
                        struct json_writer *j, char *error, size_t capacity)
{
    (void)argc;
    (void)argv;
    (void)error;
    (void)capacity;
    json_arr_begin(j);
    json_obj_begin(j);
    json_key(j, "index");
    json_int(j, 0);
    json_key(j, "type");
    json_str(j, "editor");
    json_key(j, "primary");
    json_bool(j, true);
    json_key(j, "title");
    json_str(j, a->path ? a->path : "wsap_editor");
    json_key(j, "size");
    json_vec(j, ui_surface_viewport(&a->ui));
    json_key(j, "frame");
    json_obj_begin(j);
    json_key(j, "width");
    json_int(j, a->frame_width);
    json_key(j, "height");
    json_int(j, a->frame_height);
    json_obj_end(j);
    json_obj_end(j);
    json_arr_end(j);
    return true;
}

static bool cmd_help(struct app *a, int argc, char **argv,
                     struct json_writer *j, char *error, size_t capacity)
{
    (void)a;
    (void)argc;
    (void)argv;
    (void)error;
    (void)capacity;
    static const char *const commands[] = {
        "help",
        "windows",
        "state",
        "tree [SELECTOR] [--depth N]",
        "widget SELECTOR",
        "hit X Y",
        "scene [SELECTOR]",
        "lint",
        "overlay [on|off|toggle|all|FLAG|+FLAG|-FLAG] [select SELECTOR|none]",
        "frame",
        "screenshot PATH.png",
        "key CHORD...",
        "type TEXT...",
        "text TEXT...",
        "move X Y",
        "down X Y [left|middle|right]",
        "up X Y [left|middle|right]",
        "click X Y [left|middle|right]",
        "scroll X Y LINES",
        "scroll LINES",
        "leave",
        "quit",
    };
    json_obj_begin(j);
    json_key(j, "commands");
    json_arr_begin(j);
    for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); i++)
        json_str(j, commands[i]);
    json_arr_end(j);
    json_obj_end(j);
    return true;
}

static bool handle_command(struct debug_client *client, char *line)
{
    struct app *a = client->app;
    char *argv[DEBUG_ARG_MAX];
    int argc = split(line, argv, DEBUG_ARG_MAX);
    struct json_writer j = {0};
    char error[512] = "unknown command";
    bool ok = false;
    if (!argc) {
        error[0] = '\0';
    } else if (!strcmp(argv[0], "help")) {
        ok = cmd_help(a, argc, argv, &j, error, sizeof(error));
    } else if (!strcmp(argv[0], "windows")) {
        ok = cmd_windows(a, argc, argv, &j, error, sizeof(error));
    } else if (!strcmp(argv[0], "state")) {
        ok = cmd_state(a, argc, argv, &j, error, sizeof(error));
    } else if (!strcmp(argv[0], "tree")) {
        ok = cmd_tree(a, argc, argv, &j, error, sizeof(error));
    } else if (!strcmp(argv[0], "widget")) {
        ok = cmd_widget(a, argc, argv, &j, error, sizeof(error));
    } else if (!strcmp(argv[0], "hit")) {
        ok = cmd_hit(a, argc, argv, &j, error, sizeof(error));
    } else if (!strcmp(argv[0], "scene")) {
        ok = cmd_scene(a, argc, argv, &j, error, sizeof(error));
    } else if (!strcmp(argv[0], "lint")) {
        ok = cmd_lint(a, argc, argv, &j, error, sizeof(error));
    } else if (!strcmp(argv[0], "overlay")) {
        ok = cmd_overlay(a, argc, argv, &j, error, sizeof(error));
    } else if (!strcmp(argv[0], "frame")) {
        ok = cmd_frame(a, argc, argv, &j, error, sizeof(error));
    } else if (!strcmp(argv[0], "screenshot")) {
        ok = cmd_screenshot(a, argc, argv, &j, error, sizeof(error));
    } else if (!strcmp(argv[0], "key")) {
        ok = cmd_key(a, argc, argv, &j, error, sizeof(error));
    } else if (!strcmp(argv[0], "type") || !strcmp(argv[0], "text")) {
        ok = cmd_text(a, argc, argv, &j, error, sizeof(error));
    } else if (!strcmp(argv[0], "move") || !strcmp(argv[0], "down") ||
               !strcmp(argv[0], "up") || !strcmp(argv[0], "click") ||
               !strcmp(argv[0], "leave")) {
        ok = cmd_pointer(a, argc, argv, &j, error, sizeof(error));
    } else if (!strcmp(argv[0], "scroll")) {
        ok = cmd_scroll(a, argc, argv, &j, error, sizeof(error));
    } else if (!strcmp(argv[0], "quit")) {
        ok = cmd_quit(a, argc, argv, &j, error, sizeof(error));
    }
    reply(client, &j, ok, error);
    return true;
}

/* Runs the complete lines in the client buffer. */
static void drain(struct debug_client *client)
{
    size_t start = 0;
    for (;;) {
        char *newline = memchr(client->line + start, '\n',
                               client->length - start);
        if (!newline)
            break;
        *newline = '\0';
        if (client->line[start] != '\0')
            handle_command(client, client->line + start);
        start = (size_t)(newline - client->line) + 1;
    }
    if (start > 0) {
        client->length -= start;
        memmove(client->line, client->line + start, client->length);
    }
}

static void client_ready(void *userdata, int fd, short revents)
{
    (void)fd;
    struct debug_client *client = userdata;
    if (!(revents & POLLIN)) {
        finish(client);
        return;
    }
    char buffer[1024];
    ssize_t n = read(client->fd, buffer, sizeof(buffer));
    if (n > 0) {
        if (client->length + (size_t)n > sizeof(client->line)) {
            static const char message[] =
                "{\"ok\":false,\"error\":\"command line is too long\"}\n";
            write_all(client->fd, message, sizeof(message) - 1);
            finish(client);
            return;
        }
        memcpy(client->line + client->length, buffer, (size_t)n);
        client->length += (size_t)n;
        drain(client);
        return;
    }
    if (n < 0 && errno != EINTR && errno != EAGAIN) {
        finish(client);
        return;
    }
    if (client->length > 0) {
        client->line[client->length] = '\0';
        if (client->line[0] != '\0')
            handle_command(client, client->line);
    }
    finish(client);
}

static void listen_ready(void *userdata, int fd, short revents)
{
    (void)revents;
    struct app *a = userdata;
    int cfd = accept(fd, NULL, NULL);
    if (cfd < 0)
        return;
    struct debug_client *client = calloc(1, sizeof(*client));
    if (!client) {
        close(cfd);
        return;
    }
    client->app = a;
    client->fd = cfd;
    client->watch = yasl_loop_add_fd(a->loop, cfd, POLLIN, client_ready, client);
    if (client->watch <= 0) {
        close(cfd);
        free(client);
        return;
    }
    client->next = a->debug_clients;
    a->debug_clients = client;
}

bool app_debug_start(struct app *a)
{
    if (!a || !a->debug_path || !a->loop)
        return false;
    struct sockaddr_un addr = {.sun_family = AF_UNIX};
    if (strlen(a->debug_path) >= sizeof(addr.sun_path))
        return false;
    strcpy(addr.sun_path, a->debug_path);
    unlink(a->debug_path);
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return false;
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        listen(fd, 8) != 0) {
        close(fd);
        return false;
    }
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0)
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    a->debug_fd = fd;
    a->debug_watch = yasl_loop_add_fd(a->loop, fd, POLLIN, listen_ready, a);
    if (a->debug_watch <= 0) {
        close(fd);
        a->debug_fd = -1;
        return false;
    }
    return true;
}

void app_debug_stop(struct app *a)
{
    if (!a)
        return;
    while (a->debug_clients)
        finish(a->debug_clients);
    if (a->debug_watch > 0) {
        yasl_loop_del_fd(a->loop, a->debug_watch);
        a->debug_watch = -1;
    }
    if (a->debug_fd >= 0) {
        close(a->debug_fd);
        a->debug_fd = -1;
    }
    if (a->debug_path)
        unlink(a->debug_path);
}
