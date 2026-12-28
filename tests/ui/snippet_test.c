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

#include <wui_tk/view.h>

#include "editor/document.h"
#include "editor/multicursor.h"
#include "editor/text.h"
#include "ui/dispatch.h"
#include "ui/modals.h"
#include "ui/workspace.h"
#include "../test_support.h"

static void write_snippet_store(void)
{
    const char *data = getenv("XDG_DATA_HOME");
    assert(data != NULL && data[0] != '\0');
    char store_dir[PATH_MAX];
    test_path_join(store_dir, sizeof(store_dir), data, "wsap_editor/snippets");
    test_mkdir_p(store_dir);
    char store_file[PATH_MAX];
    test_path_join(store_file, sizeof(store_file), store_dir, "installed.json");
    test_write_string(store_file,
        "{\n"
        "  \"version\": 1,\n"
        "  \"snippets\": [\n"
        "    {\n"
        "      \"extension_id\": \"Test.snippets\",\n"
        "      \"extension_name\": \"Test Snippets\",\n"
        "      \"language\": \"javascript\",\n"
        "      \"scope\": \"\",\n"
        "      \"name\": \"Log call\",\n"
        "      \"prefix\": \"log\",\n"
        "      \"description\": \"Log a call\",\n"
        "      \"body\": \"log(${1:first}, ${2:second});$0\"\n"
        "    }\n"
        "  ]\n"
        "}\n");
}

static bool has_context_flag(const wsap_ide *ide, const char *flag)
{
    const char *const *flags = NULL;
    size_t count = 0u;
    wsap_ide_fill_context(ide, &flags, &count, NULL, 0u, NULL, NULL);
    for (size_t i = 0u; i < count; i++) {
        if (strcmp(flags[i], flag) == 0) return true;
    }
    return false;
}

static void send_key(wsap_ide *ide, uint32_t key, uint32_t mods)
{
    wui_tk_key_event ev = { 0 };
    ev.pressed = 1u;
    ev.key = (uint8_t)key;
    ev.mods = mods;
    assert(wsap_ide_handle_key(ide, &ev));
}

static void send_text(wsap_editor_view *ev, const char *text)
{
    wui_tk_ui_event event = wui_tk_ui_event_text(text, strlen(text), 0u);
    assert(wui_tk_widget_event(&ev->widget, &event));
}

static void assert_selection(const wsap_editor_view *ev, uint64_t start, uint64_t end)
{
    const struct wsap_cursor *pc = wsap_cursors_primary_const(&ev->cursors);
    assert(pc != NULL);
    assert(wsap_cursor_start(*pc) == start);
    assert(wsap_cursor_end(*pc) == end);
}

static void assert_doc_text(const wsap_editor_view *ev, const char *expected)
{
    size_t len = 0u;
    char *text = editor_text_dup(editor_document_text(ev->doc), &len);
    assert(text != NULL);
    assert(strcmp(text, expected) == 0);
    free(text);
}

static void open_snippet(wsap_ide *ide, wsap_editor_view **out_ev,
                         const char *root, const char *name, uint64_t *out_base)
{
    char path[PATH_MAX];
    test_path_join(path, sizeof(path), root, name);
    test_write_string(path, "const x = 1;\n");

    assert(wsap_ide_init(ide, true));
    ide->settings.lsp_enabled = false;
    assert(wsap_ide_open_file(ide, path, 0u, 0u) != NULL);
    wsap_editor_view *ev = wsap_ide_active_editor(ide);
    assert(ev && ev->doc);
    ide->focus_part = WSAP_FOCUS_EDITOR;

    uint64_t base = editor_text_length(editor_document_text(ev->doc));
    wsap_cursors_set(&ev->cursors, base, base);
    wsap_modals_open_snippets(ide);
    assert(ide->modal_kind == WSAP_MODAL_PROMPT);
    assert(wsap_modals_confirm(ide, false));
    assert(ide->modal_kind == WSAP_MODAL_NONE);
    assert(ev->snippets.active);
    assert(ev->snippets.count == 3u);
    assert_selection(ev, base + 4u, base + 9u);
    *out_ev = ev;
    *out_base = base;
}

static void test_snippet_typing_and_tabstops(const char *root)
{
    wsap_ide ide;
    wsap_editor_view *ev = NULL;
    uint64_t base = 0u;
    open_snippet(&ide, &ev, root, "typing.js", &base);

    assert(has_context_flag(&ide, "in_snippet"));
    assert(has_context_flag(&ide, "has_next_tabstop"));
    assert(!has_context_flag(&ide, "has_previous_tabstop"));

    /* Replace the first tabstop default; later ranges shift with the edit. */
    wsap_editor_view_insert_text(ev, "obj", 3u);
    assert_doc_text(ev, "const x = 1;\nlog(obj, second);");
    assert(ev->snippets.items[0].start == base + 4u);
    assert(ev->snippets.items[0].end == base + 7u);
    assert(ev->snippets.items[1].start == base + 9u);
    assert(ev->snippets.items[1].end == base + 15u);
    assert(ev->snippets.items[2].start == base + 17u);
    assert(ev->snippets.items[2].end == base + 17u);

    send_key(&ide, WUI_TK_UI_KEY_TAB, 0u);
    assert(ev->snippets.current == 1u);
    assert_selection(ev, base + 9u, base + 15u);
    assert(has_context_flag(&ide, "has_next_tabstop"));
    assert(has_context_flag(&ide, "has_previous_tabstop"));

    send_key(&ide, WUI_TK_UI_KEY_TAB, WUI_TK_UI_MOD_SHIFT);
    assert(ev->snippets.current == 0u);
    assert_selection(ev, base + 4u, base + 7u);

    send_key(&ide, WUI_TK_UI_KEY_TAB, 0u);
    assert(ev->snippets.current == 1u);
    assert_selection(ev, base + 9u, base + 15u);
    wsap_editor_view_insert_text(ev, "x", 1u);
    assert_doc_text(ev, "const x = 1;\nlog(obj, x);");
    assert(ev->snippets.items[2].start == base + 12u);
    assert(ev->snippets.items[2].end == base + 12u);

    send_key(&ide, WUI_TK_UI_KEY_TAB, 0u);
    assert(ev->snippets.current == 2u);
    assert_selection(ev, base + 12u, base + 12u);
    assert(!has_context_flag(&ide, "has_next_tabstop"));
    assert(has_context_flag(&ide, "has_previous_tabstop"));

    /* Escape leaves snippet mode without changing the inserted text. */
    send_key(&ide, WUI_TK_UI_KEY_ESCAPE, 0u);
    assert(!ev->snippets.active);
    assert(!has_context_flag(&ide, "in_snippet"));
    assert_doc_text(ev, "const x = 1;\nlog(obj, x);");

    wsap_ide_destroy(&ide);
}

static void test_snippet_indent_and_outdent(const char *root)
{
    wsap_ide ide;
    wsap_editor_view *ev = NULL;
    uint64_t base = 0u;
    open_snippet(&ide, &ev, root, "indent.js", &base);

    /* Indent and outdent edit the document outside the cursor edit path, so
     * the doc-level tracker must keep every tabstop aligned with the text. */
    assert(wsap_dispatch_action(&ide, WSAP_ACT_EDITOR_INDENT, NULL));
    assert_doc_text(ev, "const x = 1;\n    log(first, second);");
    assert(ev->snippets.items[0].start == base + 8u);
    assert(ev->snippets.items[0].end == base + 13u);
    assert(ev->snippets.items[1].start == base + 15u);
    assert(ev->snippets.items[1].end == base + 21u);
    assert(ev->snippets.items[2].start == base + 23u);
    assert(ev->snippets.items[2].end == base + 23u);

    send_key(&ide, WUI_TK_UI_KEY_TAB, 0u);
    assert(ev->snippets.current == 1u);
    assert_selection(ev, base + 15u, base + 21u);

    assert(wsap_dispatch_action(&ide, WSAP_ACT_EDITOR_OUTDENT, NULL));
    assert_doc_text(ev, "const x = 1;\nlog(first, second);");
    assert(ev->snippets.items[0].start == base + 4u);
    assert(ev->snippets.items[0].end == base + 9u);
    assert(ev->snippets.items[1].start == base + 11u);
    assert(ev->snippets.items[1].end == base + 17u);
    assert(ev->snippets.items[2].start == base + 19u);
    assert(ev->snippets.items[2].end == base + 19u);
    assert_selection(ev, base + 11u, base + 17u);

    send_key(&ide, WUI_TK_UI_KEY_TAB, WUI_TK_UI_MOD_SHIFT);
    assert(ev->snippets.current == 0u);
    assert_selection(ev, base + 4u, base + 9u);

    wsap_ide_destroy(&ide);
}

static void test_snippet_undo_and_redo(const char *root)
{
    wsap_ide ide;
    wsap_editor_view *ev = NULL;
    uint64_t base = 0u;
    open_snippet(&ide, &ev, root, "undo.js", &base);
    assert_selection(ev, base + 4u, base + 9u);

    wsap_editor_view_insert_text(ev, "obj", 3u);
    assert_doc_text(ev, "const x = 1;\nlog(obj, second);");
    assert(ev->snippets.active);

    /* Undo changes text in one aggregated range, so active tabstops cannot
     * follow it and snippet mode cancels instead of keeping stale offsets. */
    assert(wsap_dispatch_action(&ide, WSAP_ACT_EDITOR_UNDO, NULL));
    assert_doc_text(ev, "const x = 1;\nlog(first, second);");
    assert(!ev->snippets.active);
    assert(!has_context_flag(&ide, "in_snippet"));

    assert(wsap_dispatch_action(&ide, WSAP_ACT_EDITOR_REDO, NULL));
    assert_doc_text(ev, "const x = 1;\nlog(obj, second);");
    assert(!ev->snippets.active);
    assert(!has_context_flag(&ide, "in_snippet"));

    wsap_ide_destroy(&ide);
}

static void test_snippet_auto_pair(const char *root)
{
    wsap_ide ide;
    wsap_editor_view *ev = NULL;
    uint64_t base = 0u;
    open_snippet(&ide, &ev, root, "pair.js", &base);

    /* Auto-pair edits the document directly, so its inserted pair must shift
     * the tabstops through the same doc-level tracker. */
    wsap_cursors_set(&ev->cursors, base + 10u, base + 10u);
    send_text(ev, "(");
    assert_doc_text(ev, "const x = 1;\nlog(first,() second);");
    assert(ev->snippets.active);
    assert(ev->snippets.items[0].start == base + 4u);
    assert(ev->snippets.items[0].end == base + 9u);
    assert(ev->snippets.items[1].start == base + 13u);
    assert(ev->snippets.items[1].end == base + 19u);
    assert(ev->snippets.items[2].start == base + 21u);
    assert(ev->snippets.items[2].end == base + 21u);

    send_key(&ide, WUI_TK_UI_KEY_ESCAPE, 0u);
    assert(!ev->snippets.active);

    wsap_ide_destroy(&ide);
}

static void test_snippet_document_tracking(void)
{
    struct editor_document *doc = editor_document_create();
    assert(doc != NULL);
    assert(editor_document_insert(doc, 0u, "0123456789", 10u));
    struct wsap_snippets snips;
    wsap_snippets_init(&snips);
    struct wsap_tabstop stops[2] = {
        { 2, 5, 1 },
        { 8, 8, 0 },
    };
    assert(wsap_snippets_start(&snips, stops, 2, NULL));
    editor_document_set_snippets(doc, &snips);

    assert(editor_document_insert(doc, 0u, "ab", 2u));
    assert(snips.items[0].start == 4u && snips.items[0].end == 7u);
    assert(snips.items[1].start == 10u && snips.items[1].end == 10u);
    assert(editor_document_delete(doc, 4u, 1u));
    assert(snips.items[0].start == 4u && snips.items[0].end == 6u);
    assert(snips.items[1].start == 9u && snips.items[1].end == 9u);

    assert(editor_document_undo(doc, NULL));
    assert(!snips.active);

    /* An unbind must leave no pointer from the document to freed snippets. */
    editor_document_set_snippets(doc, NULL);
    wsap_snippets_free(&snips);
    memset(&snips, 0xA5, sizeof(snips));
    assert(editor_document_insert(doc, 0u, "z", 1u));
    editor_document_destroy(doc);
}

int main(void)
{
    char root[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "snippet");
    test_env_isolate(root);
    write_snippet_store();

    test_snippet_document_tracking();
    test_snippet_typing_and_tabstops(root);
    test_snippet_indent_and_outdent(root);
    test_snippet_undo_and_redo(root);
    test_snippet_auto_pair(root);

    /* Closing the window must release the picker even without confirmation. */
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    assert(wsap_ide_open_new_file(&ide));
    wsap_modals_open_snippets(&ide);
    assert(ide.modal_kind == WSAP_MODAL_PROMPT && ide.picker_count > 0u);
    wsap_ide_destroy(&ide);
    assert(!ide.modal_state);
    test_temp_dir_remove(root);
    printf("ui_snippet_test: PASS\n");
    return 0;
}
