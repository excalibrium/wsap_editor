#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "editor/document.h"
#include "ui/modals.h"
#include "ui/workspace.h"
#include "../test_support.h"

static void set_modal_query(wsap_ide *ide, const char *text)
{
    size_t cap = sizeof(ide->modal_query);
    size_t len = strlen(text);
    if (len >= cap) len = cap - 1u;
    memcpy(ide->modal_query, text, len);
    ide->modal_query[len] = '\0';
}

static char *read_text(const char *path)
{
    FILE *fp = fopen(path, "rb");
    assert(fp != NULL);
    assert(fseek(fp, 0, SEEK_END) == 0);
    long len = ftell(fp);
    assert(len >= 0);
    assert(fseek(fp, 0, SEEK_SET) == 0);
    char *buf = calloc(1u, (size_t)len + 1u);
    assert(buf != NULL);
    if (len > 0) assert(fread(buf, 1u, (size_t)len, fp) == (size_t)len);
    fclose(fp);
    return buf;
}

static void edit_append(wsap_tab *tab, const char *text)
{
    assert(tab && tab->editor && tab->editor->doc);
    const struct editor_text *doc_text = editor_document_text(tab->editor->doc);
    uint64_t len = editor_text_length(doc_text);
    assert(editor_document_insert(tab->editor->doc, len, text, strlen(text)));
}

static bool read_frame(FILE *in, char **out_body)
{
    size_t content_len = 0u;
    char line[512];
    for (;;) {
        if (!fgets(line, sizeof(line), in)) return false;
        if (strcmp(line, "\r\n") == 0 || strcmp(line, "\n") == 0) break;
        if (strncasecmp(line, "Content-Length:", 15) == 0) {
            content_len = (size_t)strtoul(line + 15, NULL, 10);
        }
    }
    if (content_len == 0u) return false;
    char *body = malloc(content_len + 1u);
    if (!body) return false;
    size_t got = fread(body, 1u, content_len, in);
    if (got != content_len) {
        free(body);
        return false;
    }
    body[got] = '\0';
    *out_body = body;
    return true;
}

static void write_frame(FILE *out, const char *body)
{
    size_t len = strlen(body);
    fprintf(out, "Content-Length: %zu\r\n\r\n", len);
    fwrite(body, 1u, len, out);
    fflush(out);
}

static int fake_lsp_server(int argc, char **argv)
{
    const char *mode = argc > 2 ? argv[2] : "format";
    char *body = NULL;
    while (read_frame(stdin, &body)) {
        const char *id_pos = strstr(body, "\"id\":");
        long long id = id_pos ? strtoll(id_pos + 5, NULL, 10) : -1;
        if (strstr(body, "\"method\":\"initialize\"")) {
            char reply[256];
            snprintf(reply, sizeof(reply),
                     "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"result\":{\"capabilities\":{}}}",
                     id);
            write_frame(stdout, reply);
        } else if (strstr(body, "\"method\":\"textDocument/formatting\"") &&
                   strcmp(mode, "silent") != 0) {
            char reply[512];
            snprintf(reply, sizeof(reply),
                     "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"result\":["
                     "{\"range\":{\"start\":{\"line\":0,\"character\":0},"
                     "\"end\":{\"line\":0,\"character\":0}},\"newText\":\"F\"}]}",
                     id);
            write_frame(stdout, reply);
        } else if (strstr(body, "\"method\":\"shutdown\"")) {
            char reply[160];
            snprintf(reply, sizeof(reply),
                     "{\"jsonrpc\":\"2.0\",\"id\":%lld,\"result\":null}", id);
            write_frame(stdout, reply);
        } else if (strstr(body, "\"method\":\"exit\"")) {
            free(body);
            return 0;
        }
        free(body);
        body = NULL;
    }
    return 0;
}

static void on_init_response(const wsap_lsp_response *resp, void *ud)
{
    assert(resp && !resp->has_error);
    assert(resp->kind == WSAP_LSP_REQ_INITIALIZE);
    (*(int *)ud)++;
}

static wsap_lsp_client *start_fake_lsp(const char *self_exe, const char *mode,
                                       const char *root)
{
    wsap_lsp_client *client = NULL;
    const char *args[2] = { "--fake-lsp", mode };
    assert(wsap_lsp_start(self_exe, args, 2u, root, NULL, &client));
    assert(client != NULL);
    int init_calls = 0;
    assert(wsap_lsp_initialize(client, on_init_response, &init_calls) > 0);
    for (int i = 0; i < 400 && init_calls == 0; i++) {
        if (wsap_lsp_poll(client) < 0) break;
        struct timespec ts = { 0, 5000000L };
        nanosleep(&ts, NULL);
    }
    assert(init_calls == 1);
    assert(wsap_lsp_initialized(client));
    return client;
}

static void attach_lsp_slot(wsap_lsp_pool_slot *slot, wsap_lsp_client *client, const char *lang)
{
    assert(slot->primary == NULL);
    slot->primary = client;
    slot->lang = strdup(lang);
    slot->name = strdup("save-test-lsp");
    slot->initialized = true;
}

static void test_save_all_named_and_clean_external(const char *root)
{
    char a_path[PATH_MAX], b_path[PATH_MAX], clean_path[PATH_MAX];
    test_path_join(a_path, sizeof(a_path), root, "a.c");
    test_path_join(b_path, sizeof(b_path), root, "b.c");
    test_path_join(clean_path, sizeof(clean_path), root, "clean.c");
    test_write_string(a_path, "a\n");
    test_write_string(b_path, "b\n");
    test_write_string(clean_path, "orig\n");

    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;
    wsap_tab *a = wsap_ide_open_file(&ide, a_path, 0u, 0u);
    wsap_tab *b = wsap_ide_open_file(&ide, b_path, 0u, 0u);
    wsap_tab *clean = wsap_ide_open_file(&ide, clean_path, 0u, 0u);
    assert(a && b && clean);
    edit_append(a, "A");
    edit_append(b, "B");
    test_write_string(clean_path, "external\n");
    assert(!editor_document_modified(clean->editor->doc));
    assert(editor_document_disk_changed(clean->editor->doc));

    assert(wsap_ide_save_all(&ide));
    assert(strcmp(ide.toast_text, "Saved all files") == 0);
    assert(!editor_document_modified(a->editor->doc));
    assert(!editor_document_modified(b->editor->doc));
    char *a_text = read_text(a_path);
    char *b_text = read_text(b_path);
    char *clean_text = read_text(clean_path);
    assert(strcmp(a_text, "a\nA") == 0);
    assert(strcmp(b_text, "b\nB") == 0);
    assert(strcmp(clean_text, "external\n") == 0);
    free(a_text);
    free(b_text);
    free(clean_text);
    wsap_ide_destroy(&ide);
}

static void test_save_all_untitled_prompt_target_and_cancel(const char *root)
{
    char anchor_path[PATH_MAX], out0[PATH_MAX], out1[PATH_MAX];
    test_path_join(anchor_path, sizeof(anchor_path), root, "anchor.c");
    test_path_join(out0, sizeof(out0), root, "untitled0.c");
    test_path_join(out1, sizeof(out1), root, "untitled1.c");
    test_write_string(anchor_path, "anchor\n");

    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;
    wsap_tab *t0 = wsap_ide_open_new_file(&ide);
    edit_append(t0, "draft0");
    wsap_tab *t1 = wsap_ide_open_new_file(&ide);
    edit_append(t1, "draft1");
    wsap_tab *anchor = wsap_ide_open_file(&ide, anchor_path, 0u, 0u);
    assert(t0 && t1 && anchor);
    assert(wsap_ide_active_tab(&ide) == anchor);

    assert(!wsap_ide_save_all(&ide));
    assert(ide.modal_kind == WSAP_MODAL_PROMPT);
    assert(ide.prompt_kind == WSAP_PROMPT_SAVE_AS);
    assert(ide.save_as_target == t0);

    /* Switching the active tab must not redirect the captured Save As target. */
    wsap_pane *pane = ide.active_pane;
    size_t t1_idx = 0u;
    for (size_t i = 0u; i < pane->tab_count; i++) {
        if (pane->tabs[i] == t1) t1_idx = i;
    }
    wsap_ide_activate_tab(&ide, pane, t1_idx);
    assert(wsap_ide_active_tab(&ide) == t1);
    set_modal_query(&ide, out0);
    assert(wsap_modals_confirm(&ide, false));

    /* First untitled tab saved; Save All advances to the next dirty untitled tab. */
    assert(!editor_document_modified(t0->editor->doc));
    assert(t0->path && strcmp(t0->path, out0) == 0);
    char *out0_text = read_text(out0);
    assert(strcmp(out0_text, "draft0") == 0);
    free(out0_text);
    assert(ide.modal_kind == WSAP_MODAL_PROMPT);
    assert(ide.prompt_kind == WSAP_PROMPT_SAVE_AS);
    assert(ide.save_as_target == t1);
    assert(editor_document_modified(t1->editor->doc));

    /* Escape cancels the sequence without prompting further or claiming success. */
    wsap_modals_close(&ide);
    assert(ide.modal_kind == WSAP_MODAL_NONE);
    assert(!ide.save_all_active);
    assert(editor_document_modified(t1->editor->doc));
    assert(strcmp(ide.toast_text, "Saved all files") != 0);
    assert(strcmp(ide.toast_text, "Save All cancelled") == 0);
    assert(access(out1, F_OK) != 0);

    assert(!wsap_ide_save_all(&ide));
    assert(ide.modal_kind == WSAP_MODAL_PROMPT);
    assert(ide.save_as_target == t1);
    set_modal_query(&ide, out1);
    assert(wsap_modals_confirm(&ide, false));
    assert(!editor_document_modified(t1->editor->doc));
    assert(ide.modal_kind == WSAP_MODAL_NONE);
    assert(strcmp(ide.toast_text, "Saved all files") == 0);
    char *out1_text = read_text(out1);
    assert(strcmp(out1_text, "draft1") == 0);
    free(out1_text);
    wsap_ide_destroy(&ide);
}

static void test_save_all_failures(const char *root)
{
    char sub[PATH_MAX], fail_path[PATH_MAX], bad_out[PATH_MAX];
    test_path_join(sub, sizeof(sub), root, "gone");
    assert(mkdir(sub, 0755) == 0);
    test_path_join(fail_path, sizeof(fail_path), sub, "fail.c");
    test_path_join(bad_out, sizeof(bad_out), root, "no-such-dir/out.c");
    test_write_string(fail_path, "fail\n");

    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;
    wsap_tab *failed = wsap_ide_open_file(&ide, fail_path, 0u, 0u);
    assert(failed);
    edit_append(failed, "X");
    assert(unlink(fail_path) == 0);
    assert(rmdir(sub) == 0);

    assert(!wsap_ide_save_all(&ide));
    assert(strcmp(ide.toast_text, "Saved all files") != 0);
    assert(strcmp(ide.toast_text, "Some files failed to save") == 0);
    assert(editor_document_modified(failed->editor->doc));
    wsap_ide_close_tab(&ide, ide.active_pane, 0u, true);

    /* A failed Save As aborts the sequence and leaves the untitled tab dirty. */
    wsap_tab *draft = wsap_ide_open_new_file(&ide);
    assert(draft);
    edit_append(draft, "draft");
    assert(!wsap_ide_save_all(&ide));
    assert(ide.modal_kind == WSAP_MODAL_PROMPT);
    assert(ide.prompt_kind == WSAP_PROMPT_SAVE_AS);
    assert(ide.save_as_target == draft);
    set_modal_query(&ide, bad_out);
    assert(!wsap_modals_confirm(&ide, false));
    assert(ide.modal_kind == WSAP_MODAL_NONE);
    assert(!ide.save_all_active);
    assert(editor_document_modified(draft->editor->doc));
    assert(strcmp(ide.toast_text, "Saved all files") != 0);
    assert(strcmp(ide.toast_text, "Save As failed") == 0);
    wsap_ide_destroy(&ide);
}

static void test_save_all_format_background_lsp(const char *root, const char *self_exe)
{
    char bg_path[PATH_MAX], front_path[PATH_MAX];
    test_path_join(bg_path, sizeof(bg_path), root, "bg.c");
    test_path_join(front_path, sizeof(front_path), root, "front.c");
    test_write_string(bg_path, "bg\n");
    test_write_string(front_path, "fg\n");

    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;
    wsap_tab *bg = wsap_ide_open_file(&ide, bg_path, 0u, 0u);
    wsap_tab *front = wsap_ide_open_file(&ide, front_path, 0u, 0u);
    assert(bg && front);
    edit_append(bg, "X");
    edit_append(front, "X");
    assert(wsap_ide_active_tab(&ide) == front);
    ide.settings.format_on_save = true;
    wsap_lsp_client *client = start_fake_lsp(self_exe, "format", root);
    attach_lsp_slot(&ide.lsp_pool[0], client, "c");

    assert(wsap_ide_save_all(&ide));
    assert(ide.fmt_save_pending);
    assert(ide.fmt_save_tab == bg);
    for (int i = 0; i < 400 && (editor_document_modified(bg->editor->doc) ||
                                editor_document_modified(front->editor->doc) ||
                                ide.fmt_save_pending); i++) {
        wsap_ide_poll_io(&ide);
        struct timespec ts = { 0, 5000000L };
        nanosleep(&ts, NULL);
    }
    assert(!ide.fmt_save_pending);
    assert(!ide.save_all_active);
    assert(!editor_document_modified(bg->editor->doc));
    assert(!editor_document_modified(front->editor->doc));
    char *bg_text = read_text(bg_path);
    char *front_text = read_text(front_path);
    assert(strcmp(bg_text, "Fbg\nX") == 0);
    assert(strcmp(front_text, "Ffg\nX") == 0);
    assert(strcmp(ide.toast_text, "Saved all files") == 0);
    free(bg_text);
    free(front_text);
    wsap_ide_destroy(&ide);
}

static void test_late_format_from_another_session(const char *root, const char *self_exe)
{
    char first[PATH_MAX], second[PATH_MAX];
    test_path_join(first, sizeof(first), root, "first.c");
    test_path_join(second, sizeof(second), root, "second.cpp");
    test_write_string(first, "a");
    test_write_string(second, "b");
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;
    ide.settings.format_on_save = true;
    wsap_tab *a = wsap_ide_open_file(&ide, first, 0u, 0u);
    wsap_tab *b = wsap_ide_open_file(&ide, second, 0u, 0u);
    edit_append(a, "1");
    edit_append(b, "2");
    wsap_lsp_client *c = start_fake_lsp(self_exe, "format", root);
    wsap_lsp_client *cpp = start_fake_lsp(self_exe, "silent", root);
    attach_lsp_slot(&ide.lsp_pool[0], c, "c");
    attach_lsp_slot(&ide.lsp_pool[1], cpp, "cpp");
    assert(wsap_ide_save_tab(&ide, a, true) && ide.fmt_save_pending);
    int64_t id = ide.fmt_save_req_id;
    wsap_ide_close_tab(&ide, ide.active_pane, 0u, true);
    assert(!ide.fmt_save_pending);
    assert(wsap_ide_save_tab(&ide, b, true) && ide.fmt_save_pending);
    assert(ide.fmt_save_req_id == id && ide.fmt_save_session_id == wsap_lsp_client_session_id(cpp));

    /* Deliver the closed C tab's reply while the C++ server owns the same ID. */
    int dispatched = 0;
    for (int i = 0; i < 400 && !dispatched; ++i) {
        dispatched = wsap_lsp_poll(c);
        if (!dispatched) nanosleep(&(struct timespec){ 0, 5000000L }, NULL);
    }
    assert(dispatched > 0 && ide.fmt_save_pending && ide.fmt_save_tab == b);
    assert(editor_document_modified(b->editor->doc));
    ide.fmt_save_deadline_ms = 1u;
    wsap_ide_poll_io(&ide);
    char *text = read_text(second);
    assert(strcmp(text, "b2") == 0);
    free(text);
    wsap_ide_destroy(&ide);
}

static void test_save_all_format_timeout(const char *root, const char *self_exe)
{
    char path[PATH_MAX];
    test_path_join(path, sizeof(path), root, "slow.c");
    test_write_string(path, "slow\n");

    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;
    wsap_tab *tab = wsap_ide_open_file(&ide, path, 0u, 0u);
    assert(tab);
    edit_append(tab, "X");
    ide.settings.format_on_save = true;
    wsap_lsp_client *client = start_fake_lsp(self_exe, "silent", root);
    attach_lsp_slot(&ide.lsp_pool[0], client, "c");

    assert(wsap_ide_save_all(&ide));
    assert(ide.fmt_save_pending);
    assert(editor_document_modified(tab->editor->doc));
    ide.fmt_save_deadline_ms = 1u;
    wsap_ide_poll_io(&ide);
    assert(!ide.fmt_save_pending);
    assert(!ide.save_all_active);
    assert(!editor_document_modified(tab->editor->doc));
    char *text = read_text(path);
    assert(strcmp(text, "slow\nX") == 0);
    assert(strcmp(ide.toast_text, "Saved all files") == 0);
    free(text);
    wsap_ide_destroy(&ide);
}

static void test_dirty_split_close(void)
{
    wsap_ide ide;
    assert(wsap_ide_init(&ide, false));
    wsap_ide_build_ui(&ide);
    wsap_tab *left = wsap_ide_open_new_file(&ide);
    assert(left);
    wsap_ide_split_pane(&ide, WSAP_SPLIT_HORIZONTAL, false);
    wsap_tab *right = wsap_ide_active_tab(&ide);
    assert(right && right != left);
    edit_append(right, "unsaved");

    wsap_ide_close_tab(&ide, ide.active_pane, 0, false);
    assert(ide.dirty_prompt_active);
    wsap_modals_close(&ide);
    assert(!ide.dirty_prompt_active && wsap_ide_active_tab(&ide) == right);
    assert(ide.pane_root->second->pane == ide.active_pane);

    wsap_ide_close_all_tabs(&ide, ide.active_pane);
    assert(ide.dirty_prompt_active);
    assert(wsap_modals_confirm(&ide, true)); /* Discard. */
    assert(!ide.dirty_prompt_active && !ide.pending_close_pane);
    assert(ide.pane_root->pane == ide.active_pane && wsap_ide_active_tab(&ide) == left);
    wsap_ide_destroy(&ide);
}

static void test_save_as_target_closed_lifetime(const char *root)
{
    char out[PATH_MAX];
    test_path_join(out, sizeof(out), root, "lost.c");

    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;
    wsap_tab *draft = wsap_ide_open_new_file(&ide);
    assert(draft);
    edit_append(draft, "lost");
    assert(!wsap_ide_save_all(&ide));
    assert(ide.modal_kind == WSAP_MODAL_PROMPT);
    assert(ide.save_as_target == draft);
    wsap_ide_close_tab(&ide, ide.active_pane, 0u, true);
    assert(ide.save_as_target == NULL);
    set_modal_query(&ide, out);
    assert(!wsap_modals_confirm(&ide, false));
    assert(ide.modal_kind == WSAP_MODAL_NONE);
    assert(!ide.save_all_active);
    assert(access(out, F_OK) != 0);
    assert(strcmp(ide.toast_text, "Saved all files") != 0);
    wsap_ide_destroy(&ide);
}

int main(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "--fake-lsp") == 0) {
        return fake_lsp_server(argc, argv);
    }
    char root[PATH_MAX], self_exe[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "save");
    test_env_isolate(root);
    assert(realpath(argv[0], self_exe) != NULL);

    test_save_all_named_and_clean_external(root);
    test_save_all_untitled_prompt_target_and_cancel(root);
    test_save_all_failures(root);
    test_save_all_format_background_lsp(root, self_exe);
    test_late_format_from_another_session(root, self_exe);
    test_save_all_format_timeout(root, self_exe);
    test_save_as_target_closed_lifetime(root);
    test_dirty_split_close();

    test_temp_dir_remove(root);
    printf("ui_save_test: PASS\n");
    return 0;
}
