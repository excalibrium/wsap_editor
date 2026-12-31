#define _XOPEN_SOURCE 700
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "ui/debug.h"
#include "ui/dispatch.h"
#include "ui/modals.h"
#include "ui/workspace.h"
#include "../test_frame.h"
#include "../test_support.h"

#include <assert.h>
#include <time.h>
#include <yyjson.h>

/* --- Programs that this test starts --- */

static int next_request(const char *command, const char *expected)
{
    char *body;
    assert(read_frame(stdin, &body, NULL));
    yyjson_doc *doc = yyjson_read(body, strlen(body), 0);
    yyjson_val *root = yyjson_doc_get_root(doc);
    assert(yyjson_equals_str(yyjson_obj_get(root, "command"), command));
    assert(!expected || strstr(body, expected));
    int seq = (int)yyjson_get_int(yyjson_obj_get(root, "seq"));
    yyjson_doc_free(doc);
    free(body);
    return seq;
}

static void answer(int seq, const char *command)
{
    char text[256];
    snprintf(text, sizeof(text), "{\"type\":\"response\",\"command\":\"%s\",\"request_seq\":%d,"
             "\"success\":true,\"body\":{}}", command, seq);
    write_frame(stdout, text);
}

static int fake_debugger(void)
{
    answer(next_request("initialize", NULL), "initialize");
    answer(next_request("launch", "/out/app\""), "launch");
    char *body;
    while (read_frame(stdin, &body, NULL)) free(body);
    return 0;
}

/* The command "build STATUS FILE" adds a line to FILE. */
static int fake_build(const char *status, const char *path)
{
    FILE *file = fopen(path, "ab");
    assert(file && fputs("built\n", file) >= 0 && !fclose(file));
    return atoi(status);
}

/* --- Tests --- */

static char self[PATH_MAX], root[PATH_MAX], built[2 * PATH_MAX];

static void tick(wsap_ide *ide, unsigned i)
{
    assert(i < 8000 && "The program timed out");
    for (size_t t = 0; t < ide->dock_term_count; t++) wsap_term_pump(ide->dock_terms[t].term);
    wsap_ide_poll_io(ide);
    nanosleep(&(struct timespec){0, 1000000L}, NULL);
}

static void put(const char *name, const char *text)
{
    char path[2 * PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s", root, name);
    char *slash = strrchr(path, '/');
    *slash = '\0';
    test_mkdir_p(path);
    *slash = '/';
    test_write_string(path, text);
}

static void remove_file(const char *name)
{
    char path[2 * PATH_MAX];
    test_path_join(path, sizeof(path), root, name);
    assert(!remove(path));
}

/* Writes the build data of Meson for one program. */
static void put_program(void)
{
    char targets[4 * PATH_MAX];
    snprintf(targets, sizeof(targets), "[{\"name\":\"app\",\"type\":\"executable\",\"filename\":[\"%s/out/app\"]}]", root);
    put("out/meson-info/intro-targets.json", targets);
}

static size_t builds(void)
{
    struct stat st;
    return stat(built, &st) ? 0 : (size_t)st.st_size / strlen("built\n");
}

/* Writes debug.json with one entry that has the JSON value build as its build step. */
static void configure(const char *build)
{
    char text[8 * PATH_MAX];
    snprintf(text, sizeof(text), "[{\"label\":\"App\",\"adapter\":\"%s\",\"adapterArgs\":[\"debugger\"],"
             "\"program\":\"%s/out/app\",\"build\":%s}]", self, root, build);
    put(".wsap/debug.json", text);
}

static void configure_command(const char *status)
{
    char build[4 * PATH_MAX];
    snprintf(build, sizeof(build), "{\"command\":\"%s\",\"args\":[\"build\",\"%s\",\"%s\"]}", self, status, built);
    configure(build);
}

static void start_first(wsap_ide *ide)
{
    ide->toast_text[0] = '\0';
    ide->new_process_tab = 2;
    wsap_modals_open(ide, WSAP_MODAL_NEW_PROCESS);
    assert(ide->picker_count == 1);
    (void)wsap_modals_confirm(ide, false);
}

static void test_build(wsap_ide *ide)
{
    size_t terminals = ide->dock_term_count, before = builds();
    configure_command("0");
    start_first(ide);
    assert(ide->debug_build && ide->dock_term_count == terminals + 1);
    assert(wsap_dap_poll_fd(ide->dap) < 0);
    /* The end of the build asks for the next poll at once. */
    ide->toast_until_ms = 0;
    assert(wsap_ide_poll_delay_ms(ide, 1) > WSAP_IDE_POLL_MS);
    struct wsap_term *term = ide->dock_terms[ide->dock_term_active].term;
    for (unsigned i = 0; !term->exited; i++) {
        assert(i < 8000);
        wsap_term_pump(term);
        wsap_ide_poll_terminals(ide);
        nanosleep(&(struct timespec){0, 1000000L}, NULL);
    }
    assert(ide->debug_build && wsap_ide_poll_delay_ms(ide, 1) == WSAP_IDE_POLL_MS);
    for (unsigned i = 0; ide->debug_build; i++) tick(ide, i);
    assert(builds() == before + 1 && ide->dock_term_count == terminals);
    for (unsigned i = 0; wsap_dap_get_state(ide->dap) != WSAP_DAP_RUNNING; i++) tick(ide, i);

    /* A restart ends the program before it builds again. */
    assert(wsap_dispatch_action(ide, WSAP_ACT_DEBUGGER_RERUN, NULL));
    assert(ide->debug_build && wsap_dap_poll_fd(ide->dap) < 0);
    for (unsigned i = 0; ide->debug_build; i++) tick(ide, i);
    assert(builds() == before + 2 && wsap_dap_poll_fd(ide->dap) >= 0);
    assert(wsap_dispatch_action(ide, WSAP_ACT_DEBUGGER_STOP, NULL));

    /* The output of a failed build stays open until the next build. */
    configure_command("3");
    for (int run = 0; run < 2; run++) {
        start_first(ide);
        for (unsigned i = 0; ide->debug_build; i++) tick(ide, i);
        assert(!strcmp(ide->toast_text, "The build failed") && ide->dock_term_count == terminals + 1);
        assert(wsap_dap_poll_fd(ide->dap) < 0);
    }
    configure_command("0");
    start_first(ide);
    assert(ide->debug_build && ide->dock_term_count == terminals + 1);
    assert(wsap_dispatch_action(ide, WSAP_ACT_DEBUGGER_STOP, NULL));
    assert(!ide->debug_build && ide->dock_term_count == terminals && !strcmp(ide->toast_text, "Build canceled"));

    /* Closing the terminal cancels the launch as well. */
    start_first(ide);
    assert(ide->debug_build);
    wsap_ide_close_dock_terminal(ide, ide->dock_term_active);
    tick(ide, 0);
    assert(!ide->debug_build && wsap_dap_poll_fd(ide->dap) < 0);

    configure("{\"command\":\"no such program\"}");
    start_first(ide);
    assert(!ide->debug_build && strstr(ide->toast_text, "needs the program \"no such program\""));
    configure("\"Missing\"");
    start_first(ide);
    assert(!ide->debug_build && !strcmp(ide->toast_text, "No task with the name \"Missing\""));
    char tasks[4 * PATH_MAX];
    snprintf(tasks, sizeof(tasks), "[{\"label\":\"Compile\",\"command\":\"%s\",\"args\":[\"build\",\"0\",\"%s\"]}]",
             self, built);
    put(".zed/tasks.json", tasks);
    wsap_ide_reload_project_configs(ide);
    configure("\"Compile\"");
    before = builds();
    start_first(ide);
    for (unsigned i = 0; ide->debug_build; i++) tick(ide, i);
    assert(builds() == before + 1 && wsap_dap_poll_fd(ide->dap) >= 0);
    assert(wsap_dap_stop(ide->dap));
    remove_file(".wsap/debug.json");
}

static char *document(wsap_tab *tab) { return editor_text_dup(editor_document_text(tab->editor->doc), NULL); }

/* path is the file that receives the suggestion. */
static void test_edit(wsap_ide *ide, const char *path)
{
    ide->new_process_tab = 2;
    wsap_modals_open(ide, WSAP_MODAL_NEW_PROCESS);
    assert(ide->picker_count == 1 && ide->debug_suggestion_count == 1 && !wsap_dap_config_count(ide->dap));
    assert(wsap_modals_confirm(ide, true));
    wsap_tab *tab = wsap_ide_active_tab(ide);
    assert(tab && strstr(tab->path, path) && !editor_document_modified(tab->editor->doc));
    char *text = document(tab);
    assert(strstr(text, "\"label\": \"out/app\"") && strstr(text, "\"$ZED_WORKTREE_ROOT/out/app\""));
    free(text);
    assert(wsap_editor_view_cursor_line(tab->editor) == 2);

    /* The entry replaces the suggestion, and the same shortcut now opens it. */
    ide->new_process_tab = 2;
    wsap_modals_open(ide, WSAP_MODAL_NEW_PROCESS);
    assert(ide->picker_count == 1 && !ide->debug_suggestion_count && wsap_dap_config_count(ide->dap) == 1);
    wsap_ide_open_file(ide, tab->path, 1, 1);
    assert(wsap_modals_confirm(ide, true) && wsap_editor_view_cursor_line(tab->editor) == 2);
    assert(!editor_document_modified(tab->editor->doc));
    wsap_modals_close(ide);
    remove_file(path);
}

#ifndef _WIN32
/* Runs a suggestion with stand-ins for meson and lldb-dap. */
static void test_suggestion(wsap_ide *ide)
{
    char path[2 * PATH_MAX], source[2 * PATH_MAX];
    static const char *const tools[] = {"meson", "lldb-dap"};
    test_path_join(path, sizeof(path), root, "tools");
    test_mkdir_p(path);
    assert(!setenv("PATH", path, 1) && !setenv("WSAP_TEST_BUILT", built, 1));
    for (size_t i = 0; i < 2; i++) {
        snprintf(path, sizeof(path), "%s/tools/%s", root, tools[i]);
        assert(!symlink(self, path));
    }
    test_path_join(source, sizeof(source), root, "app.c");
    wsap_tab *tab = wsap_ide_open_file(ide, source, 1, 1);
    assert(tab);
    wsap_editor_view_insert_text(tab->editor, "/**/", 4);
    assert(editor_document_modified(tab->editor->doc));

    size_t before = builds();
    assert(!wsap_settings_is_path_trusted(&ide->settings, root));
    assert(wsap_dispatch_action(ide, WSAP_ACT_DEBUGGER_START, NULL));
    assert(ide->modal_kind == WSAP_MODAL_NEW_PROCESS && ide->picker_count == 1);
    assert(wsap_modals_confirm(ide, false));
    assert(ide->modal_kind == WSAP_MODAL_PROMPT && !ide->debug_build);
    wsap_modals_close(ide);
    assert(!wsap_settings_is_path_trusted(&ide->settings, root) && !ide->debug_build);
    assert(editor_document_modified(tab->editor->doc));

    assert(wsap_dispatch_action(ide, WSAP_ACT_DEBUGGER_START, NULL));
    assert(wsap_modals_confirm(ide, false) && wsap_modals_confirm(ide, false));
    assert(wsap_settings_is_path_trusted(&ide->settings, root) && ide->debug_build);
    assert(!editor_document_modified(tab->editor->doc));
    for (unsigned i = 0; wsap_dap_get_state(ide->dap) != WSAP_DAP_RUNNING; i++) tick(ide, i);
    assert(builds() == before + 1 && !strcmp(wsap_dap_direct_launch(ide->dap)->label, "out/app"));

    /* A restart saves the source again and repeats the build. */
    wsap_editor_view_insert_text(tab->editor, "/**/", 4);
    assert(editor_document_modified(tab->editor->doc));
    assert(wsap_dispatch_action(ide, WSAP_ACT_DEBUGGER_RERUN, NULL));
    assert(!editor_document_modified(tab->editor->doc));
    for (unsigned i = 0; ide->debug_build; i++) tick(ide, i);
    assert(builds() == before + 2 && wsap_dap_stop(ide->dap));
}
#endif

int main(int argc, char **argv)
{
#ifndef _WIN32
    const char *name = strrchr(argv[0], '/');
    name = name ? name + 1 : argv[0];
    if (!strcmp(name, "lldb-dap")) return fake_debugger();
    if (!strcmp(name, "meson")) {
        assert(argc == 5 && !strcmp(argv[1], "compile") && !strcmp(argv[4], "app:executable"));
        return fake_build("0", getenv("WSAP_TEST_BUILT"));
    }
#endif
    if (argc > 1 && !strcmp(argv[1], "debugger")) return fake_debugger();
    if (argc > 3 && !strcmp(argv[1], "build")) return fake_build(argv[2], argv[3]);

    char base[PATH_MAX];
    assert(realpath(argv[0], self));
    test_temp_dir_create(base, sizeof(base), "debug");
    test_env_isolate(base);
    test_path_join(root, sizeof(root), base, "project");
    test_path_join(built, sizeof(built), base, "built.txt");
    put("app.c", "int main(void) { return 0; }\n");
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;
    wsap_ide_open_folder(&ide, root);

    /* Without programs, the picker is empty. */
    ide.new_process_tab = 2;
    wsap_modals_open(&ide, WSAP_MODAL_NEW_PROCESS);
    assert(!ide.picker_count && !wsap_modals_confirm(&ide, false));
    wsap_modals_close(&ide);
    put_program();
#ifndef _WIN32
    test_suggestion(&ide);
#endif
    assert(wsap_settings_add_trusted_path(&ide.settings, root));
    test_edit(&ide, ".wsap/debug.json");
    remove_file("out/meson-info/intro-targets.json");
    test_build(&ide);
    put_program();
    test_edit(&ide, ".zed/debug.json");
    wsap_ide_destroy(&ide);
    test_temp_dir_remove(base);
    return 0;
}
