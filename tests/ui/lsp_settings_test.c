#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <assert.h>
#include <time.h>

#include "ide/lsp/config.h"
#include "ui/dispatch.h"
#include "ui/modals.h"
#include "ui/panels.h"
#include "ui/workspace.h"
#include "../test_support.h"

/* A server that answers initialize with its version. It can fail in the ways
 * that the variable FAIL names. */
static int fake_server(int argc, char **argv)
{
    const char *fail = getenv("FAIL"), *log = getenv("LOG"), *token = getenv("TOKEN");
    if (log) {
        FILE *file = fopen(log, "ab");
        assert(file);
        fprintf(file, "%s|%s\n", argv[argc - 1], token ? token : "");
        fclose(file);
    }
    if (fail && !strcmp(fail, "start")) {
        fprintf(stderr, "error: no such option\n");
        return 2;
    }
    char header[128];
    while (fgets(header, sizeof(header), stdin)) {
        size_t size = 0;
        if (sscanf(header, "Content-Length: %zu", &size) != 1) continue;
        assert(fgets(header, sizeof(header), stdin));
        char *body = calloc(1, size + 1), reply[256];
        assert(body && fread(body, 1, size, stdin) == size);
        const char *id = strstr(body, "\"id\":");
        if (id && strstr(body, "\"initialize\"")) {
            int n = snprintf(reply, sizeof(reply), "{\"jsonrpc\":\"2.0\",\"id\":%lld,%s}", strtoll(id + 5, NULL, 10),
                             fail ? "\"error\":{\"code\":1,\"message\":\"bad options\"}"
                                  : "\"result\":{\"capabilities\":{},\"serverInfo\":{\"name\":\"x\","
                                    "\"version\":\"1.2.3\"}}");
            printf("Content-Length: %d\r\n\r\n%s", n, reply);
            fflush(stdout);
        }
        free(body);
    }
    return 0;
}

struct fixture {
    wsap_ide ide;
    wui_tk_surface surface;
    char root[PATH_MAX], source[PATH_MAX], log[PATH_MAX], self[PATH_MAX];
};

static bool text_is(const wui_tk_widget *widget, const char *text)
{
    wui_tk_str own = wui_tk_widget_text(widget);
    return own.data && own.len == strlen(text) && !memcmp(own.data, text, own.len);
}

/* Returns the first visible widget with a text that starts with prefix. */
static wui_tk_widget *find_text(wui_tk_widget *widget, const char *prefix)
{
    if (wui_tk_widget_is_hidden(widget)) return NULL;
    wui_tk_str text = wui_tk_widget_text(widget);
    size_t length = strlen(prefix);
    if (text.data && text.len >= length && !memcmp(text.data, prefix, length)) return widget;
    for (wui_tk_widget *child = widget->first_child; child; child = child->next_sibling) {
        wui_tk_widget *found = find_text(child, prefix);
        if (found) return found;
    }
    return NULL;
}

/* Returns the part of the Settings tab that belongs to a server. */
static wui_tk_widget *server_entry(struct fixture *f, const char *name)
{
    char title[64];
    snprintf(title, sizeof(title), "%s  ·", name);
    wsap_tab *tab = wsap_ide_active_tab(&f->ide);
    assert(tab && tab->kind == WSAP_ITEM_SETTINGS);
    wui_tk_widget *label = find_text(tab->custom_root, title);
    assert(label);
    return label->parent->parent->parent;
}

static void press_key(struct fixture *f, wui_tk_ui_key key)
{
    wui_tk_ui_event event = wui_tk_ui_event_key((wui_tk_key_event){ .key = key, .pressed = true }, 0);
    wui_tk_surface_dispatch(&f->surface, &event);
}

static void press_button(struct fixture *f, wui_tk_widget *parent, const char *text)
{
    wui_tk_widget *button = find_text(parent, text);
    assert(button);
    while (!wui_tk_widget_is_focusable(button)) button = button->parent;
    wui_tk_widget_focus(button);
    press_key(f, WUI_TK_UI_KEY_ENTER);
}

/* Replaces the text of the focused field and moves to the next one. */
static void fill_field(struct fixture *f, const char *text)
{
    wui_tk_widget *field = wui_tk_surface_focused(&f->surface);
    assert(field);
    wui_tk_key_event select = { .key = WUI_TK_UI_KEY_CHAR, .text = 'a', .mods = WUI_TK_UI_MOD_CTRL,
                                .edit_command = WUI_TK_EDIT_SELECT_ALL, .pressed = true };
    wui_tk_ui_event event = wui_tk_ui_event_key(select, 0);
    wui_tk_surface_dispatch(&f->surface, &event);
    press_key(f, WUI_TK_UI_KEY_BACKSPACE);
    if (*text) {
        event = wui_tk_ui_event_text(text, strlen(text), 0);
        wui_tk_surface_dispatch(&f->surface, &event);
    }
    assert(text_is(field, text));
    press_key(f, WUI_TK_UI_KEY_TAB);
}

static void wait_for_state(struct fixture *f, const char *name, enum wsap_lsp_state state, const char *detail)
{
    char text[400];
    enum wsap_lsp_state now = WSAP_LSP_MISSING;
    for (int i = 0; i < 600; ++i) {
        wsap_ide_poll_io(&f->ide);
        now = wsap_ide_lsp_state(&f->ide, name, text, sizeof(text));
        if (now == state && strstr(text, detail)) return;
        nanosleep(&(struct timespec){ .tv_nsec = 5000000 }, NULL);
    }
    fprintf(stderr, "%s: %s · %s\n", name, wsap_lsp_state_label(now), text);
    assert(!"the server did not reach its state");
}

static uint64_t session_of(const struct fixture *f, const char *name)
{
    for (size_t i = 0; i < WSAP_LSP_POOL_MAX; ++i) {
        const wsap_lsp_pool_slot *slot = &f->ide.lsp_pool[i];
        if (slot->primary && !strcmp(slot->name, name)) return wsap_lsp_client_session_id(slot->primary);
        if (slot->aux && !strcmp(slot->aux_name, name)) return wsap_lsp_client_session_id(slot->aux);
    }
    return 0;
}

static char *read_text(const char *path)
{
    FILE *file = fopen(path, "rb");
    char *text = calloc(1, 65536);
    assert(file && text);
    (void)!fread(text, 1, 65535, file);
    fclose(file);
    return text;
}

static void poll_settings(struct fixture *f)
{
    f->ide.watch_check_due_ms = 0;
    assert(wsap_ide_poll_io(&f->ide));
}

static void init(struct fixture *f)
{
    assert(wsap_ide_init(&f->ide, true));
    wsap_ide_build_ui(&f->ide);
    wui_tk_surface_init(&f->surface, NULL, NULL);
    assert(wui_tk_surface_set_root(&f->surface, f->ide.ui_root));
    wui_tk_surface_resize(&f->surface, (wui_tk_vec2i){ 1280, 800 });
    wsap_ide_open_folder(&f->ide, f->root);
    assert(wsap_ide_open_file(&f->ide, f->source, 1, 1));
}

static void finish(struct fixture *f)
{
    assert(wui_tk_surface_finish(&f->surface));
    wsap_ide_destroy(&f->ide);
}

static void test_form(struct fixture *f)
{
    init(f);
    wsap_ide *ide = &f->ide;
    char detail[400], env[PATH_MAX + 64];
    assert(wsap_ide_lsp_state(ide, "ty", detail, sizeof(detail)) == WSAP_LSP_MISSING);
    assert(!strcmp(detail, "ty is not in PATH"));
    assert(wui_tk_widget_is_hidden(ide->status_lsp_btn));

    assert(wsap_dispatch_action(ide, WSAP_ACT_LANGUAGE_SERVERS_CONFIGURE, NULL));
    wui_tk_widget *ty = server_entry(f, "ty");
    assert(find_text(ty, "Not installed · ty is not in PATH") && !find_text(ty, "Restart"));
    assert(find_text(server_entry(f, "clangd"), "clangd  ·  C, C++"));
    press_button(f, ty, "Configure");
    assert(find_text(ty, "Close") && find_text(ty, "server"));

    /* A field that is not valid keeps the form and saves nothing. */
    fill_field(f, "bin/ty");
    press_button(f, ty, "Save and Restart");
#ifdef _WIN32
    assert(find_text(ty, "Start the path with a drive, // or ~/") && !ide->settings.lsp.count);
#else
    assert(find_text(ty, "Start the path with / or ~/") && !ide->settings.lsp.count);
#endif

    /* A refresh must keep the text that the user is writing. */
    press_button(f, ty, "Close");
    press_button(f, ty, "Configure");
    fill_field(f, f->self);
    fill_field(f, "--fake 'two words'");
    wsap_panels_refresh_settings(ide);
    assert(find_text(ty, f->self) && find_text(ty, "--fake 'two words'"));
    snprintf(env, sizeof(env), "LOG='%s' TOKEN='a b'", f->log);
    wui_tk_widget *field = wui_tk_surface_focused(&f->surface);
    fill_field(f, env);
    /* Left at the start of a field must not collapse the settings. */
    wui_tk_widget_focus(field);
    press_key(f, WUI_TK_UI_KEY_HOME);
    press_key(f, WUI_TK_UI_KEY_LEFT);
    assert(wui_tk_surface_focused(&f->surface) == field && server_entry(f, "ty") == ty);
    press_key(f, WUI_TK_UI_KEY_ENTER);
    assert(!find_text(ty, "Start the path"));
    wait_for_state(f, "ty", WSAP_LSP_RUNNING, "1.2.3");
    assert(find_text(ty, "Running · 1.2.3 · project") && find_text(ty, "Restart"));
    char *text = read_text(f->log);
    assert(!strcmp(text, "two words|a b\n"));
    free(text);
    text = read_text(ide->settings_file.path);
    assert(strstr(text, "\"binary\"") && strstr(text, "\"TOKEN\"") && strstr(text, "two words"));
    free(text);

    /* The settings survive a restart of the editor. */
    finish(f);
    init(f);
    wait_for_state(f, "ty", WSAP_LSP_RUNNING, "1.2.3");
    assert(!wui_tk_widget_is_hidden(ide->status_lsp_btn) && text_is(wui_tk_label_widget(ide->status_lsp_lbl), "ty"));
    assert(strstr(wui_tk_widget_tooltip(ide->status_lsp_btn), "ty: Running · 1.2.3 · project"));

    /* The button starts a new process while the Settings tab is active. */
    assert(wsap_dispatch_action(ide, WSAP_ACT_LANGUAGE_SERVERS_CONFIGURE, NULL));
    uint64_t session = session_of(f, "ty");
    ty = server_entry(f, "ty");
    press_button(f, ty, "Restart");
    assert(session_of(f, "ty") && session_of(f, "ty") != session);
    assert(find_text(ty, "Starting"));
    wait_for_state(f, "ty", WSAP_LSP_RUNNING, "1.2.3");

    /* Escape closes the form, and the defaults come back with one button. */
    press_button(f, ty, "Configure");
    assert(find_text(ty, "--fake 'two words'"));
    press_key(f, WUI_TK_UI_KEY_ESCAPE);
    assert(!find_text(ty, "--fake 'two words'") && server_entry(f, "ty") == ty);
    press_button(f, ty, "Configure");
    /* Only one form is open at a time. */
    wui_tk_widget *ruff = server_entry(f, "ruff");
    press_button(f, ruff, "Configure");
    assert(find_text(ruff, "Close") && !find_text(ty, "Close"));
    press_button(f, ty, "Configure");
    press_button(f, ty, "Use Defaults");
    assert(!ide->settings.lsp.count && !session_of(f, "ty") && !find_text(ty, f->self));
    assert(find_text(ty, "Not installed"));
    text = read_text(ide->settings_file.path);
    assert(!strstr(text, "\"lsp\""));
    free(text);
    finish(f);
}

static void write_settings(struct fixture *f, const char *ty_env, bool ruff)
{
    char text[3 * PATH_MAX];
    int n = snprintf(text, sizeof(text), "{\"lsp\":{\"ty\":{\"binary\":{\"path\":\"%s\",\"arguments\":[\"--fake\"],"
                     "\"env\":{%s}}}", f->self, ty_env);
    if (ruff)
        n += snprintf(text + n, sizeof(text) - (size_t)n,
                      ",\"ruff\":{\"binary\":{\"path\":\"%s\",\"arguments\":[\"--fake\"]}}", f->self);
    snprintf(text + n, sizeof(text) - (size_t)n, "}}");
    test_write_string(f->ide.settings_file.path, text);
    poll_settings(f);
}

static void restart_from_palette(struct fixture *f, wsap_modal_kind kind, const char *payload)
{
    wsap_modals_open(&f->ide, kind);
    for (size_t i = 0; i < f->ide.picker_count; ++i) {
        if (!f->ide.picker_items[i].payload || strcmp(f->ide.picker_items[i].payload, payload)) continue;
        wsap_modals_move_selection(&f->ide, (int)i - (int)f->ide.picker_selected, 0);
        assert(wsap_modals_confirm(&f->ide, false) && f->ide.modal_kind == WSAP_MODAL_NONE);
        return;
    }
    assert(!"the command is missing");
}

static void test_states(struct fixture *f)
{
    init(f);
    wsap_ide *ide = &f->ide;
    write_settings(f, "", true);
    wait_for_state(f, "ty", WSAP_LSP_RUNNING, "1.2.3");
    wait_for_state(f, "ruff", WSAP_LSP_RUNNING, "1.2.3");
    wsap_ide_update_statusbar(ide);
    assert(text_is(wui_tk_label_widget(ide->status_lsp_lbl), "ty, ruff"));

    /* A restart of one server leaves the other one alone. */
    uint64_t ty = session_of(f, "ty"), ruff = session_of(f, "ruff");
    restart_from_palette(f, WSAP_MODAL_COMMAND_PALETTE, "restart_server:ruff");
    assert(session_of(f, "ty") == ty && session_of(f, "ruff") != ruff);
    wait_for_state(f, "ruff", WSAP_LSP_RUNNING, "1.2.3");
    ruff = session_of(f, "ruff");
    restart_from_palette(f, WSAP_MODAL_LSP_COMMANDS, "restart_server:ty");
    assert(session_of(f, "ty") != ty && session_of(f, "ruff") == ruff);
    wait_for_state(f, "ty", WSAP_LSP_RUNNING, "1.2.3");
    ty = session_of(f, "ty");
    assert(wsap_dispatch_action(ide, WSAP_ACT_EDITOR_RESTART_LANGUAGE_SERVER, NULL));
    assert(session_of(f, "ty") != ty && session_of(f, "ruff") != ruff);
    assert(!strcmp(ide->toast_text, "Restarting the language server"));

    /* An edited settings file starts the server again, and a failure of one
     * server does not stop the other one. */
    write_settings(f, "\"FAIL\":\"start\"", true);
    wait_for_state(f, "ty", WSAP_LSP_FAILED, "Exited with code 2: error: no such option");
    wait_for_state(f, "ruff", WSAP_LSP_RUNNING, "1.2.3");
    assert(text_is(wui_tk_label_widget(ide->status_lsp_lbl), "ty failed, ruff"));
    assert(strstr(wui_tk_widget_tooltip(ide->status_lsp_btn), "no such option"));
    ruff = session_of(f, "ruff");
    restart_from_palette(f, WSAP_MODAL_COMMAND_PALETTE, "restart_server:ty");
    assert(session_of(f, "ty") && session_of(f, "ruff") == ruff);
    wait_for_state(f, "ty", WSAP_LSP_FAILED, "no such option");

    write_settings(f, "\"FAIL\":\"reply\"", false);
    wait_for_state(f, "ty", WSAP_LSP_FAILED, "bad options");
    assert(!session_of(f, "ruff"));
    write_settings(f, "", false);
    wait_for_state(f, "ty", WSAP_LSP_RUNNING, "1.2.3");

    /* Turning the servers off forgets their failures. */
    write_settings(f, "\"FAIL\":\"start\"", false);
    wait_for_state(f, "ty", WSAP_LSP_FAILED, "no such option");
    char detail[400];
    wsap_ide_set_lsp_enabled(ide, false);
    assert(wsap_ide_lsp_state(ide, "ty", detail, sizeof(detail)) == WSAP_LSP_IDLE);
    assert(!strcmp(detail, "Language servers are off") && wui_tk_widget_is_hidden(ide->status_lsp_btn));
    finish(f);
}

int main(int argc, char **argv)
{
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    if (argc >= 2 && !strcmp(argv[1], "--fake")) return fake_server(argc, argv);
    struct fixture f = {0};
    char folder[PATH_MAX];
    test_temp_dir_create(folder, sizeof(folder), "lsp-settings");
    test_env_isolate(folder);
    assert(realpath(argv[0], f.self));
    test_path_join(f.root, sizeof(f.root), folder, "project");
    test_path_join(f.source, sizeof(f.source), f.root, "a.py");
    test_path_join(f.log, sizeof(f.log), folder, "server log.txt");
    test_mkdir_p(f.root);
    test_write_string(f.source, "x = 1\n");
    /* No real server may start. */
    assert(!setenv("PATH", f.root, 1) && !unsetenv("VIRTUAL_ENV"));
    test_form(&f);
    test_states(&f);
    test_temp_dir_remove(folder);
    return 0;
}
