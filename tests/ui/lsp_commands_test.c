#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <assert.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <wui_tk/font.h>
#include <wui_tk/scene.h>

#include "editor/document.h"
#include "ide/actions.h"
#include "ide/lsp.h"
#include "ui/dispatch.h"
#include "ui/modals.h"
#include "ui/workspace.h"
#include "../test_support.h"

static const char SAMPLE_SOURCE[] =
    "int add(int a, int b) {\n"
    "    return a + b;\n"
    "}\n"
    "\n"
    "int main(void) {\n"
    "    return add(1, 2);\n"
    "}\n";

/* For definition requests name is the target URI. For code actions it
 * names the action to return, or "none" for an empty response. */
static int fake_action_server(const char *name)
{
    char header[128];
    while (fgets(header, sizeof(header), stdin)) {
        size_t len = 0u;
        if (sscanf(header, "Content-Length: %zu", &len) != 1) continue;
        assert(fgets(header, sizeof(header), stdin));
        char *body = calloc(1u, len + 1u);
        assert(body && fread(body, 1u, len, stdin) == len);
        const char *id = strstr(body, "\"id\":");
        if (id && strstr(body, "\"textDocument/definition\"")) {
            char reply[PATH_MAX + 256];
            int n = snprintf(reply, sizeof(reply),
                "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"result\":{\"uri\":\"%s\","
                "\"range\":{\"start\":{\"line\":0,\"character\":6},"
                "\"end\":{\"line\":0,\"character\":9}}}}", strtoll(id + 5, NULL, 10), name);
            assert(n > 0 && (size_t)n < sizeof(reply));
            printf("Content-Length: %d\r\n\r\n%s", n, reply);
            fflush(stdout);
        } else if (id && strstr(body, "\"textDocument/codeAction\"")) {
            char reply[256], action[128] = "";
            if (strcmp(name, "none") != 0) {
                snprintf(action, sizeof(action), "{\"title\":\"%s\",\"kind\":\"quickfix\"}", name);
            }
            int n = snprintf(reply, sizeof(reply), "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"result\":[%s]}",
                             strtoll(id + 5, NULL, 10), action);
            printf("Content-Length: %d\r\n\r\n%s", n, reply);
            fflush(stdout);
        }
        free(body);
    }
    return 0;
}

static int fake_lsp_server(const char *log_path)
{
    FILE *log = (log_path && log_path[0]) ? fopen(log_path, "wb") : NULL;
    char buffer[4096];
    ssize_t got = 0;
    while ((got = read(STDIN_FILENO, buffer, sizeof(buffer))) > 0) {
        if (log) {
            (void)fwrite(buffer, 1u, (size_t)got, log);
            (void)fflush(log);
        }
    }
    if (log) fclose(log);
    return 0;
}

static char *read_file_text(const char *path)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return NULL;
    }
    long len = ftell(fp);
    if (len < 0) {
        fclose(fp);
        return NULL;
    }
    rewind(fp);
    char *buf = calloc(1u, (size_t)len + 1u);
    assert(buf != NULL);
    if (len > 0) assert(fread(buf, 1u, (size_t)len, fp) == (size_t)len);
    fclose(fp);
    return buf;
}

static char *wait_log_contains(const char *path, const char *needle)
{
    for (int i = 0; i < 400; i++) {
        char *text = read_file_text(path);
        if (text && strstr(text, needle)) return text;
        free(text);
        struct timespec ts = { 0, 5000000L };
        nanosleep(&ts, NULL);
    }
    fprintf(stderr, "timed out waiting for '%s' in %s\n", needle, path);
    assert(!"log needle not found");
    return NULL;
}

static size_t find_payload_index(const wsap_ide *ide, const char *payload)
{
    for (size_t i = 0u; i < ide->picker_count; i++) {
        const char *item_payload = ide->picker_items[i].payload;
        if (item_payload && strcmp(item_payload, payload) == 0) return i;
    }
    return (size_t)-1;
}

static void select_payload(wsap_ide *ide, const char *payload)
{
    size_t target = find_payload_index(ide, payload);
    assert(target != (size_t)-1);
    size_t current = ide->picker_selected;
    wsap_modals_move_selection(ide, (int)target - (int)current, 0);
    assert(ide->picker_selected == target);
    assert(ide->picker_items[target].payload != NULL);
    assert(strcmp(ide->picker_items[target].payload, payload) == 0);
}

static void install_pool_client(wsap_ide *ide, wsap_lsp_client *client,
                                const char *root)
{
    wsap_lsp_pool_slot *slot = &ide->lsp_pool[0];
    assert(slot->primary == NULL && slot->lang == NULL);
    slot->primary = client;
    slot->lang = strdup("c");
    slot->name = strdup("fake-lsp");
    slot->root = strdup(root);
    assert(slot->lang && slot->name && slot->root);
    slot->initialized = false;
    slot->last_used_seq = ++ide->lsp_use_seq;
    ide->lsp_pool_active = 0u;
    ide->lsp = slot->primary;
    ide->lsp_lang = slot->lang;
    ide->lsp_name = slot->name;
    ide->lsp_root = slot->root;
    ide->lsp_initialized = false;
    ide->lsp_no_inlay = false;
    ide->lsp_no_folding = false;
    ide->lsp_aux = NULL;
    ide->lsp_aux_lang = NULL;
    ide->lsp_aux_name = NULL;
    ide->lsp_aux_initialized = false;
    ide->lsp_aux_no_inlay = false;
    ide->lsp_aux_no_folding = false;
    ide->python_venv_active = NULL;
}

static void test_highlighted_command_scale(void)
{
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    wui_tk_font_session *fonts = NULL;
    assert(wui_tk_font_new_session(&fonts) == WUI_TK_OK);
    ide.fonts = fonts;
    ide.settings.ui_font_size = 14.0f;
    wsap_modals_build_overlays(&ide);
    wsap_modals_open(&ide, WSAP_MODAL_LSP_COMMANDS);
    snprintf(ide.modal_query, sizeof(ide.modal_query), "For");
    wsap_modals_refresh(&ide);

    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);
    assert(wui_tk_surface_set_root(&surface, ide.modal_backdrop));
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(1600, 900));
    const float scales[] = {1.25f, 2.0f};
    for (size_t i = 0; i < sizeof(scales) / sizeof(scales[0]); i++) {
        float scale = scales[i];
        wui_tk_font_begin_frame(fonts, scale);
        wui_tk_surface_set_scale(&surface, (wui_tk_css_scale_ctx){ .dpi_scale = scale });
        wui_tk_scene scene = {0};
        assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
        const wui_tk_scene_op *match = NULL, *suffix = NULL;
        for (uint32_t j = 0; j < scene.op_count; j++) {
            const wui_tk_scene_op *op = &scene.ops[j];
            if (op->kind != WUI_TK_OP_TEXT_RUN) continue;
            wui_tk_str text = wui_tk_scene_op_text(&scene, op);
            if (wui_tk_str_eq(text, WUI_TK_LIT("For"))) match = op;
            if (wui_tk_str_eq(text, WUI_TK_LIT("mat"))) suffix = op;
        }
        assert(match && suffix);
        assert(match->font_role == WUI_TK_FONT_BOLD && suffix->font_role == WUI_TK_FONT_REGULAR);
        wui_tk_font_text_style bold = {
            .family = "sans-serif", .role = WUI_TK_FONT_BOLD, .weight = 700u,
            .size_px = 14.0f * scale, .device_pixel_ratio = scale,
        };
        assert(match->param0 == bold.size_px && suffix->param0 == bold.size_px);
        wui_tk_font_text_extent extent;
        assert(wui_tk_font_measure_text_px(fonts, &bold, WUI_TK_LIT("For"), 0, &extent) == WUI_TK_OK);
        assert(suffix->bounds_px.x == match->bounds_px.x + (int)(extent.width_px + 0.5f));
        wui_tk_scene_destroy(&scene);
    }
    assert(wui_tk_surface_finish(&surface));
    wsap_ide_destroy(&ide);
    wui_tk_font_done_session(fonts);
}

static void test_focus_state(void)
{
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;

    assert(wsap_dispatch_action(&ide, WSAP_ACT_LSP_TOOL_TOGGLE_MENU, NULL));
    assert(ide.modal_kind == WSAP_MODAL_LSP_COMMANDS);
    assert(ide.picker_count >= 11u);
    assert(ide.picker_selected == 0u);
    assert(!ide.lsp_args_focused);
    assert(ide.lsp_args_query[0] == '\0');
    assert(ide.picker_items[0].payload != NULL);
    assert(strcmp(ide.picker_items[0].payload, "editor::Format") == 0);

    /* Format takes no arguments, so the toggle keeps focus on the filter. */
    assert(!wsap_modals_toggle_lsp_arguments_focus(&ide));
    assert(!ide.lsp_args_focused);

    select_payload(&ide, "editor::Rename");
    assert(!ide.lsp_args_focused);
    assert(ide.lsp_args_query[0] == '\0');

    assert(wsap_modals_toggle_lsp_arguments_focus(&ide));
    assert(ide.lsp_args_focused);
    snprintf(ide.lsp_args_query, sizeof(ide.lsp_args_query), "stale");
    assert(wsap_modals_toggle_lsp_arguments_focus(&ide));
    assert(!ide.lsp_args_focused);
    assert(strcmp(ide.lsp_args_query, "stale") == 0);

    assert(wsap_dispatch_action(
        &ide, WSAP_ACT_LSP_COMMAND_SELECTOR_TOGGLE_ARGUMENTS_FOCUS, NULL));
    assert(ide.lsp_args_focused);
    snprintf(ide.lsp_args_query, sizeof(ide.lsp_args_query), "rename_me");

    /* Switching between argument-taking commands clears the old argument. */
    select_payload(&ide, "project_symbols::Toggle");
    assert(ide.lsp_args_focused);
    assert(ide.lsp_args_query[0] == '\0');
    snprintf(ide.lsp_args_query, sizeof(ide.lsp_args_query), "find_me");

    /* Switching to a command without arguments clears arguments and focus. */
    select_payload(&ide, "editor::Format");
    assert(!ide.lsp_args_focused);
    assert(ide.lsp_args_query[0] == '\0');

    wsap_modals_close(&ide);
    assert(ide.modal_kind == WSAP_MODAL_NONE);
    assert(!ide.lsp_args_focused);
    assert(ide.lsp_args_query[0] == '\0');

    ide.lsp_args_focused = true;
    snprintf(ide.lsp_args_query, sizeof(ide.lsp_args_query), "dirty");
    wsap_modals_open(&ide, WSAP_MODAL_LSP_COMMANDS);
    assert(!ide.lsp_args_focused);
    assert(ide.lsp_args_query[0] == '\0');
    wsap_modals_close(&ide);

    /* The action is a safe no-op while the selector is closed. */
    assert(wsap_dispatch_action(
        &ide, WSAP_ACT_LSP_COMMAND_SELECTOR_TOGGLE_ARGUMENTS_FOCUS, NULL));
    assert(ide.modal_kind == WSAP_MODAL_NONE);
    assert(!ide.lsp_args_focused);
    wsap_ide_destroy(&ide);
}

static void test_workspace_symbols_uses_typed_args(const char *root)
{
    char sample_path[PATH_MAX];
    test_path_join(sample_path, sizeof(sample_path), root, "symbols.c");
    test_write_string(sample_path, SAMPLE_SOURCE);

    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;
    assert(wsap_ide_open_file(&ide, sample_path, 1u, 1u) != NULL);
    wsap_editor_view *ev = wsap_ide_active_editor(&ide);
    assert(ev != NULL && ev->syntax != NULL);
    wsap_editor_view_reparse(ev, true);

    wsap_modals_open(&ide, WSAP_MODAL_LSP_COMMANDS);
    select_payload(&ide, "project_symbols::Toggle");
    assert(wsap_modals_toggle_lsp_arguments_focus(&ide));
    snprintf(ide.lsp_args_query, sizeof(ide.lsp_args_query), "add");
    assert(wsap_modals_confirm(&ide, false));

    assert(ide.modal_kind == WSAP_MODAL_PROJECT_SYMBOLS);
    assert(strcmp(ide.modal_query, "add") == 0);
    bool found_add = false;
    bool found_main = false;
    for (size_t i = 0u; i < ide.picker_count; i++) {
        const char *label = ide.picker_items[i].label;
        if (label && strcmp(label, "add") == 0) found_add = true;
        if (label && strcmp(label, "main") == 0) found_main = true;
    }
    assert(found_add);
    assert(!found_main);
    wsap_modals_close(&ide);
    wsap_ide_destroy(&ide);
}

static void test_restart_clears_pool(const char *root, const char *self_exe)
{
    char log_path[PATH_MAX];
    test_path_join(log_path, sizeof(log_path), root, "restart-lsp.log");
    const char *args[] = { "--fake-lsp", log_path };
    wsap_lsp_client *client = NULL;
    assert(wsap_lsp_start(self_exe, args, 2u, root, NULL, &client));
    assert(client != NULL && wsap_lsp_is_alive(client));

    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;
    install_pool_client(&ide, client, root);

    wsap_modals_open(&ide, WSAP_MODAL_LSP_COMMANDS);
    select_payload(&ide, "restart_lsp");
    assert(wsap_modals_confirm(&ide, false));
    assert(ide.modal_kind == WSAP_MODAL_NONE);
    assert(ide.lsp == NULL);
    assert(ide.lsp_pool_active == WSAP_LSP_POOL_MAX);
    assert(ide.lsp_pool[0].primary == NULL);
    assert(ide.lsp_pool[0].aux == NULL);
    assert(ide.lsp_pool[0].lang == NULL);
    assert(ide.lsp_pool[0].name == NULL);
    assert(ide.lsp_pool[0].root == NULL);
    assert(strstr(ide.toast_text, "No LSP server found") != NULL);
    wsap_ide_destroy(&ide);
}

static void test_edit_notifications(const char *root, const char *self_exe)
{
    char path[PATH_MAX], log_path[PATH_MAX];
    test_path_join(path, sizeof(path), root, "edit.c");
    test_path_join(log_path, sizeof(log_path), root, "edit-lsp.log");
    test_write_string(path, "\n");
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;
    assert(wsap_ide_open_file(&ide, path, 1u, 1u));
    wsap_editor_view *ev = wsap_ide_active_editor(&ide);
    assert(ev);

    const char *args[] = { "--fake-lsp", log_path };
    wsap_lsp_client *client = NULL;
    assert(wsap_lsp_start(self_exe, args, 2u, root, NULL, &client));
    install_pool_client(&ide, client, root);
    ide.lsp_pool[0].initialized = ide.lsp_initialized = true;
    char *uri = wsap_lsp_path_to_uri(path);
    assert(uri && wsap_lsp_did_open(client, uri, "c", "\n"));

    wsap_editor_view_insert_text(ev, "eeee", 4u);
    wsap_editor_view_set_hover_popup(ev, NULL, "stale", 0u, 0u, 0u, 4u, true);
    editor_document_break_undo(ev->doc);
    assert(wsap_dispatch_action(&ide, WSAP_ACT_EDITOR_BACKSPACE, NULL));
    assert(wsap_dispatch_action(&ide, WSAP_ACT_EDITOR_UNDO, NULL));
    assert(wsap_dispatch_action(&ide, WSAP_ACT_EDITOR_REDO, NULL));
    wsap_cursors_set(&ev->cursors, 0u, 3u);
    assert(wsap_dispatch_action(&ide, WSAP_ACT_EDITOR_DELETE, NULL));
    assert(wsap_dispatch_action(&ide, WSAP_ACT_EDITOR_BACKSPACE, NULL)); /* No change at start. */
    assert(wsap_lsp_did_save(client, uri, NULL));

    char *log = wait_log_contains(log_path, "textDocument/didSave");
    const char *expected[] = { "eeee\\n", "eee\\n", "eeee\\n", "eee\\n", "\\n" };
    const char *next = log;
    for (size_t i = 0u; i < sizeof(expected) / sizeof(*expected); i++) {
        next = strstr(next, "textDocument/didChange");
        assert(next);
        char payload[128];
        snprintf(payload, sizeof(payload),
                 "\"version\":%zu},\"contentChanges\":[{\"text\":\"%s\"}]", i + 2u, expected[i]);
        next = strstr(next, payload);
        assert(next);
    }
    assert(!strstr(next, "textDocument/didChange"));
    assert(!ev->popup_visible);
    free(log);
    free(uri);
    wsap_ide_destroy(&ide);
}

static void test_rename_uses_typed_args(const char *root, const char *self_exe)
{
    char sample_path[PATH_MAX];
    test_path_join(sample_path, sizeof(sample_path), root, "rename.c");
    test_write_string(sample_path, SAMPLE_SOURCE);

    char log_path[PATH_MAX];
    test_path_join(log_path, sizeof(log_path), root, "rename-lsp.log");
    const char *args[] = { "--fake-lsp", log_path };
    wsap_lsp_client *client = NULL;
    assert(wsap_lsp_start(self_exe, args, 2u, root, NULL, &client));
    assert(client != NULL && wsap_lsp_is_alive(client));

    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;
    assert(wsap_ide_open_file(&ide, sample_path, 1u, 1u) != NULL);
    assert(wsap_ide_active_editor(&ide) != NULL);
    install_pool_client(&ide, client, root);

    wsap_modals_open(&ide, WSAP_MODAL_LSP_COMMANDS);
    select_payload(&ide, "editor::Rename");
    assert(wsap_modals_toggle_lsp_arguments_focus(&ide));
    snprintf(ide.lsp_args_query, sizeof(ide.lsp_args_query), "renamed_symbol");
    assert(wsap_modals_confirm(&ide, false));
    assert(ide.modal_kind == WSAP_MODAL_NONE);
    assert(ide.prompt_kind == WSAP_PROMPT_NONE);

    char *logged = wait_log_contains(log_path, "renamed_symbol");
    assert(strstr(logged, "textDocument/rename") != NULL);
    assert(strstr(logged, "\"newName\":\"renamed_symbol\"") != NULL);
    free(logged);

    /* Without typed arguments, Rename still opens the prompt. */
    wsap_modals_open(&ide, WSAP_MODAL_LSP_COMMANDS);
    select_payload(&ide, "editor::Rename");
    assert(!ide.lsp_args_focused);
    assert(ide.lsp_args_query[0] == '\0');
    assert(wsap_modals_confirm(&ide, false));
    assert(ide.modal_kind == WSAP_MODAL_PROMPT);
    assert(ide.prompt_kind == WSAP_PROMPT_RENAME_SYMBOL);
    wsap_modals_close(&ide);

    wsap_ide_restart_lsp(&ide);
    assert(ide.lsp == NULL);
    assert(ide.lsp_pool_active == WSAP_LSP_POOL_MAX);
    assert(ide.lsp_pool[0].primary == NULL);
    wsap_ide_destroy(&ide);
}

static void pump(wsap_lsp_client *client)
{
    for (int i = 0; i < 60; i++) {
        assert(wsap_lsp_poll(client) >= 0);
        nanosleep(&(struct timespec){ 0, 5000000L }, NULL);
    }
}

static void test_vim_definition(const char *root, const char *self_exe)
{
    char path[PATH_MAX];
    test_path_join(path, sizeof(path), root, "jump.c");
    const char *source = "/*é*/ add();\n    add();";
    test_write_string(path, source);
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;
    ide.settings.vim_mode = true;
    assert(wsap_ide_open_file(&ide, path, 2, 1));
    wsap_editor_view *ev = wsap_ide_active_editor(&ide);
    const uint64_t origin = (uint64_t)(strrchr(source, 'a') - source);
    wsap_cursors_set(&ev->cursors, origin, origin);
    char *uri = wsap_lsp_path_to_uri(path);
    const char *args[] = { "--fake-actions", uri };
    wsap_lsp_client *client = NULL;
    assert(wsap_lsp_start(self_exe, args, 2, root, NULL, &client));
    free(uri);
    install_pool_client(&ide, client, root);
    ide.lsp_pool[0].initialized = ide.lsp_initialized = true;
    wui_tk_ui_event text = wui_tk_ui_event_text("gd", 2, 0);
    assert(wui_tk_widget_event(&ev->widget, &text));
    pump(client);
    /* UTF-16 column 6 follows seven bytes of UTF-8. */
    assert(wsap_cursors_primary_const(&ev->cursors)->head == 7);
    wui_tk_key_event control = { .key = WUI_TK_UI_KEY_CHAR, .text = 15,
                                 .mods = WUI_TK_UI_MOD_CTRL, .pressed = true };
    assert(wsap_ide_handle_key(&ide, &control));
    assert(wsap_cursors_primary_const(&ev->cursors)->head == origin);
    control.text = 9;
    assert(wsap_ide_handle_key(&ide, &control));
    assert(wsap_cursors_primary_const(&ev->cursors)->head == 7);
    assert(ide.nav_count == 2 && !editor_document_modified(ev->doc));
    wsap_ide_destroy(&ide);
}

/* Runs the code action command against two servers, and delivers the primary's
 * response last. */
static void test_code_actions_of_both_servers(const char *root, const char *self_exe,
                                              const char *primary, const char *aux)
{
    char path[PATH_MAX];
    test_path_join(path, sizeof(path), root, "actions.c");
    test_write_string(path, SAMPLE_SOURCE);
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;
    assert(wsap_ide_open_file(&ide, path, 1u, 1u));
    wsap_editor_view *ev = wsap_ide_active_editor(&ide);

    wsap_lsp_client *clients[2] = { NULL, NULL };
    const char *names[2] = { primary, aux };
    for (size_t i = 0u; i < 2u; i++) {
        const char *args[] = { "--fake-actions", names[i] };
        assert(wsap_lsp_start(self_exe, args, 2u, root, NULL, &clients[i]));
    }
    install_pool_client(&ide, clients[0], root);
    ide.lsp_pool[0].aux = ide.lsp_aux = clients[1];
    ide.lsp_pool[0].aux_initialized = ide.lsp_aux_initialized = true;
    ide.lsp_pool[0].initialized = ide.lsp_initialized = true;

    bool has_primary = strcmp(primary, "none") != 0, has_aux = strcmp(aux, "none") != 0;
    assert(wsap_dispatch_action(&ide, WSAP_ACT_EDITOR_TOGGLE_CODE_ACTIONS, NULL));
    pump(clients[1]);
    assert(ev->popup_visible == has_aux && !ide.toast_text[0]);
    pump(clients[0]);
    assert(ev->popup_visible == (has_primary || has_aux));
    assert((strstr(ide.toast_text, "No code actions") != NULL) == !ev->popup_visible);
    assert(ev->popup_item_count == (size_t)has_primary + (size_t)has_aux || !ev->popup_visible);
    if (has_primary && has_aux) {
        assert(ev->popup_mode == WSAP_POPUP_CODE_ACTIONS && ev->popup_selected == 0u);
        assert(strcmp(ev->popup_items[0].label, aux) == 0);
        assert(strcmp(ev->popup_items[1].label, primary) == 0);

        /* A response that arrives after the menu closed does not reopen it. */
        assert(wsap_dispatch_action(&ide, WSAP_ACT_EDITOR_TOGGLE_CODE_ACTIONS, NULL));
        pump(clients[1]);
        assert(ev->popup_visible);
        wsap_editor_view_popup_dismiss(ev);
        pump(clients[0]);
        assert(!ev->popup_visible);
    }
    wsap_ide_destroy(&ide);
}

int main(int argc, char **argv)
{
    if (argc >= 3 && strcmp(argv[1], "--fake-actions") == 0) {
        return fake_action_server(argv[2]);
    }
    if (argc >= 2 && strcmp(argv[1], "--fake-lsp") == 0) {
        return fake_lsp_server(argc >= 3 ? argv[2] : NULL);
    }
    char root[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "lsp-commands");
    test_env_isolate(root);

    char self_exe[PATH_MAX];
    assert(realpath(argv[0], self_exe) != NULL);

    test_highlighted_command_scale();
    test_focus_state();
    test_workspace_symbols_uses_typed_args(root);
    test_vim_definition(root, self_exe);
    test_restart_clears_pool(root, self_exe);
    test_edit_notifications(root, self_exe);
    test_rename_uses_typed_args(root, self_exe);
    test_code_actions_of_both_servers(root, self_exe, "Organize", "Fix");
    test_code_actions_of_both_servers(root, self_exe, "none", "Fix");
    test_code_actions_of_both_servers(root, self_exe, "none", "none");

    test_temp_dir_remove(root);
    printf("ui_lsp_commands_test: PASS\n");
    return 0;
}
