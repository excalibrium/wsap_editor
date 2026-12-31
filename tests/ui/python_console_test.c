#define _XOPEN_SOURCE 700
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "ide/python/python.h"
#include "ui/dispatch.h"
#include "ui/modals.h"
#include "ui/python/console.h"
#include "../test_support.h"

#include <time.h>

static void key(wui_tk_surface *surface, wui_tk_ui_key key)
{
    wui_tk_ui_event event = wui_tk_ui_event_key((wui_tk_key_event){
        .key = key, .pressed = true, .action = WUI_TK_UI_KEY_PRESS,
    }, 2);
    assert(wui_tk_surface_dispatch(surface, &event));
}

static void tick(wsap_ide *ide, int iteration)
{
    assert(iteration < 10000);
    wsap_ide_poll_io(ide);
    nanosleep(&(struct timespec){0, 1000000L}, NULL);
}

static void finish(wsap_ide *ide, struct wsap_python_console *c, int status, const char *expected)
{
    for (int i = 0; wsap_kernel_busy(c->kernel); ++i) tick(ide, i);
    assert(c->kernel && c->status == status && c->count);
    const struct wsap_console_line *tail = wsap_python_console_line(c, c->count - 1);
    assert(tail && strstr(tail->text, expected));
}

static void check_shortcut(wsap_ide *ide)
{
    wsap_context_env env;
    wsap_ctx_kv kv[8];
    wsap_ide_fill_context(ide, NULL, NULL, kv, 8, NULL, &env);
    wsap_keystroke key;
    wsap_key_match match;
    assert(wsap_keystroke_parse("alt-shift-e", &key));
    assert(wsap_keymap_resolve(ide->keymap, NULL, 0, &key, &env, &match, NULL, 0, NULL) == WSAP_KEY_MATCH);
    assert(match.action_id == WSAP_ACT_PYTHON_RUN_SELECTION);
}

static void submit(wsap_ide *ide, wui_tk_surface *surface, const char *code)
{
    wui_tk_input *in = ide->dock_python_input;
    assert(in && wui_tk_input_set_text(in, code) == WUI_TK_OK);
    wui_tk_widget_focus(wui_tk_input_widget(in));
    key(surface, WUI_TK_UI_KEY_ENTER);
    assert(!wui_tk_input_text(in)[0]);
}

static void test_console(wsap_ide *ide, wui_tk_surface *surface, const char *a, const char *b)
{
    char path[PATH_MAX];
    test_path_join(path, sizeof(path), a, "score.py");
    test_write_string(path, "# saved\n");
    wsap_tab *source = wsap_ide_open_file(ide, path, 1, 1);
    assert(source && !wsap_settings_is_path_trusted(&ide->settings, a));
    wsap_editor_view *ev = source->editor;
    const char definition[] = "def price(apples):\n    return apples * 3\n";
    wsap_editor_view_insert_text(ev, definition, sizeof(definition) - 1);
    wsap_editor_view_insert_text(ev, "price(14)\n", 10);
    wsap_cursors_set(&ev->cursors, 0, sizeof(definition) - 1);
    check_shortcut(ide);
    assert(wsap_dispatch_action(ide, WSAP_ACT_PYTHON_RUN_SELECTION, NULL));
    assert(ide->modal_kind == WSAP_MODAL_PROMPT && !ide->console_count);
    wsap_cursors_set(&ev->cursors, 0, 0);
    assert(wsap_modals_confirm(ide, false));
    assert(!ide->console_count && !wsap_settings_is_path_trusted(&ide->settings, a));

    /* A terminal reading the first line of stdin detects misrouted selections. */
    char *python = wsap_python_interpreter(NULL);
    const char *args[] = {python, "-u", "-c", "raise SystemExit(0 if input() == 'untouched' else 1)", NULL};
    struct wsap_term *term = wsap_ide_start_program(ide, a, "Other terminal", args, NULL);
    free(python);
    assert(term);
    wsap_ide_focus_dock_panel(ide, WSAP_PANEL_TERMINAL);
    wsap_cursors_set(&ev->cursors, sizeof(definition) - 1, 0);
    assert(wsap_dispatch_action(ide, WSAP_ACT_REPL_RUN, NULL));
    assert(ide->modal_kind == WSAP_MODAL_PROMPT && wsap_modals_confirm(ide, false));
    assert(ide->console_count == 1 && ide->dock_term_count == 1);
    struct wsap_python_console *first = wsap_python_current_console(ide);
    assert(first && !strcmp(first->root, a) && wsap_kernel_busy(first->kernel));
    assert(ide->dock_active_panel[WSAP_DOCK_BOTTOM] == WSAP_PANEL_PYTHON);
    int fds[WSAP_IDE_POLL_FD_MAX];
    size_t count = wsap_ide_poll_fds(ide, fds);
    bool found = false;
    for (size_t i = 0; i < count; ++i) if (fds[i] == wsap_kernel_fd(first->kernel)) found = true;
    assert(found);
    finish(ide, first, 0, "return apples");
    wsap_cursors_set(&ev->cursors, sizeof(definition), sizeof(definition));
    assert(wsap_dispatch_action(ide, WSAP_ACT_PYTHON_RUN_SELECTION, NULL));
    assert(first == wsap_python_current_console(ide));
    finish(ide, first, 0, "42");
    char *disk = editor_file_read(path, NULL);
    assert(disk && !strcmp(disk, "# saved\n") && editor_document_modified(ev->doc));
    free(disk);
    assert(wsap_term_send_text(term, "untouched\r", 10));
    for (int i = 0; !term->exited; ++i) {
        wsap_term_pump(term);
        tick(ide, i);
    }
    assert(!term->exit_status);

    submit(ide, surface, "price(7)");
    finish(ide, first, 0, "21");
    wui_tk_input *input = ide->dock_python_input;
    assert(wui_tk_input_set_text(input, "draft") == WUI_TK_OK);
    wui_tk_widget_focus(wui_tk_input_widget(input));
    key(surface, WUI_TK_UI_KEY_UP);
    assert(!strcmp(wui_tk_input_text(input), "price(7)"));
    key(surface, WUI_TK_UI_KEY_DOWN);
    assert(!strcmp(wui_tk_input_text(input), "draft"));

    submit(ide, surface, "name = input('Name? ')");
    for (int i = 0; !wsap_kernel_reading(first->kernel); ++i) tick(ide, i);
    assert(wsap_dispatch_action(ide, WSAP_ACT_PYTHON_RUN_SELECTION, NULL));
    assert(wsap_kernel_reading(first->kernel));
    size_t commands = first->history.count;
    submit(ide, surface, "Ada");
    finish(ide, first, 0, "Name?");
    assert(first->history.count == commands);
    submit(ide, surface, "print(name, price(5))");
    finish(ide, first, 0, "Ada 15");

    submit(ide, surface, "print(*range(1200), sep='\\n')");
    finish(ide, first, 0, "1199");
    assert(first->count == 1024 && !strcmp(wsap_python_console_line(first, 0)->text, "176"));
    assert(wsap_dispatch_action(ide, WSAP_ACT_PYTHON_CLEAR_CONSOLE, NULL) && !first->count);
    submit(ide, surface, "print('running'); exec('while True: pass')");
    for (int i = 0; first->count < 2; ++i) tick(ide, i);
    assert(wsap_dispatch_action(ide, WSAP_ACT_PYTHON_INTERRUPT_CONSOLE, NULL));
    finish(ide, first, 130, "KeyboardInterrupt");
    assert(wui_tk_input_set_text(input, "first draft") == WUI_TK_OK);
    test_path_join(path, sizeof(path), b, "market.py");
    test_write_string(path, "print('price' in globals())\n");
    assert(wsap_settings_add_trusted_path(&ide->settings, b));
    assert(wsap_ide_open_file(ide, path, 1, 1));
    assert(wsap_dispatch_action(ide, WSAP_ACT_PYTHON_RUN_SELECTION, NULL));
    struct wsap_python_console *second = wsap_python_current_console(ide);
    assert(second && second != first && ide->console_count == 2 && !strcmp(second->root, b));
    assert(!*wui_tk_input_text(ide->dock_python_input));
    finish(ide, second, 0, "False");
    wsap_python_cycle_console(ide, -1);
    assert(wsap_python_current_console(ide) == first);
    assert(!strcmp(wui_tk_input_text(ide->dock_python_input), "first draft"));
    submit(ide, surface, "price(8)");
    finish(ide, first, 0, "24");
    wsap_ide_close_folder(ide, 1);
    assert(ide->console_count == 1 && wsap_python_current_console(ide) == first);
    assert(wsap_dispatch_action(ide, WSAP_ACT_PYTHON_CLOSE_CONSOLE, NULL));
    assert(!ide->console_count);

    /* Calling wsap_python_open_console with a non-editor tab must return safely. */
    wsap_tab dummy = { .kind = WSAP_ITEM_DIAGNOSTICS, .editor = NULL };
    wsap_python_open_console(ide, a, "python3", NULL, &dummy);
    assert(!ide->console_count);
}

int main(void)
{
    char root[PATH_MAX], a[PATH_MAX], b[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "python-console");
    test_env_isolate(root);
    test_path_join(a, sizeof(a), root, "First Project");
    test_path_join(b, sizeof(b), root, "Second Project");
    test_mkdir_p(a);
    test_mkdir_p(b);
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;
    ide.session_disabled = true;
    wsap_ide_open_folder(&ide, a);
    wsap_ide_open_folder(&ide, b);
    wsap_ide_build_ui(&ide);
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    assert(wui_tk_surface_set_root(&surface, ide.ui_root));
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(1180, 710));
    test_console(&ide, &surface, a, b);
    assert(wui_tk_surface_finish(&surface));
    wsap_ide_destroy(&ide);
    test_temp_dir_remove(root);
    return 0;
}
