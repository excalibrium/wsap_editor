#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "editor/vim.h"

static void set_doc(struct editor_document *doc, struct wsap_cursor *sel, const char *text)
{
    assert(editor_document_open(doc, NULL));
    if (text[0] != '\0') {
        assert(editor_document_insert(doc, 0u, text, strlen(text)));
    }
    editor_document_break_undo(doc);
    *sel = (struct wsap_cursor){ 0 };
}

static char *dup_doc(const struct editor_document *doc)
{
    size_t len = 0u;
    char *s = editor_text_dup(editor_document_text(doc), &len);
    assert(s != NULL);
    return s;
}

static uint64_t offset_of(const struct editor_document *doc, const char *needle)
{
    char *s = dup_doc(doc);
    const char *p = strstr(s, needle);
    assert(p != NULL);
    uint64_t off = (uint64_t)(p - s);
    free(s);
    return off;
}

static struct wsap_vim_result send_key(struct wsap_vim_state *v,
                                       struct editor_document *doc,
                                       struct wsap_cursor *sel,
                                       uint32_t cp,
                                       enum wsap_vim_special_key special,
                                       bool ctrl)
{
    return wsap_vim_handle_key(v, doc, sel, cp, special, ctrl, false);
}

static struct wsap_vim_result send_str(struct wsap_vim_state *v,
                                       struct editor_document *doc,
                                       struct wsap_cursor *sel,
                                       const char *keys)
{
    struct wsap_vim_result last = { 0 };
    for (size_t i = 0u; keys[i] != '\0'; i++) {
        last = send_key(v, doc, sel, (unsigned char)keys[i], WSAP_VIM_KEY_NONE, false);
    }
    return last;
}

static void test_disabled_and_null_safety(void)
{
    struct wsap_vim_state v;
    wsap_vim_init(&v);
    assert(strcmp(wsap_vim_status_label(&v), "") == 0);
    struct editor_document *doc = editor_document_create();
    struct wsap_cursor sel = { 0 };
    assert(!send_key(&v, doc, &sel, 'j', WSAP_VIM_KEY_NONE, false).consumed);
    assert(!wsap_vim_handle_key(NULL, doc, &sel, 'j', WSAP_VIM_KEY_NONE, false, false).consumed);
    wsap_vim_set_enabled(&v, true);
    assert(strcmp(wsap_vim_status_label(&v), "NORMAL") == 0);
    editor_document_destroy(doc);
}

static void test_motions_and_counts(void)
{
    struct wsap_vim_state v;
    wsap_vim_init(&v);
    wsap_vim_set_enabled(&v, true);
    struct editor_document *doc = editor_document_create();
    struct wsap_cursor sel;
    set_doc(doc, &sel, "  alpha beta gamma\nsecond line\n\nlast (ok) line\n");

    send_str(&v, doc, &sel, "^");
    assert(sel.head == offset_of(doc, "alpha"));
    send_str(&v, doc, &sel, "w");
    assert(sel.head == offset_of(doc, "beta"));
    send_str(&v, doc, &sel, "e");
    assert(sel.head == offset_of(doc, "beta") + 3u);
    send_str(&v, doc, &sel, "b");
    assert(sel.head == offset_of(doc, "beta"));
    send_str(&v, doc, &sel, "0");
    assert(sel.head == 0u);
    send_str(&v, doc, &sel, "$");
    assert(sel.head == offset_of(doc, "gamma") + 4u);

    /* f/t/;/, on line 0: "  alpha beta gamma". */
    send_str(&v, doc, &sel, "0fa");
    assert(sel.head == 2u);
    send_str(&v, doc, &sel, ";");
    assert(sel.head == 6u);
    send_str(&v, doc, &sel, ";");
    assert(sel.head == 11u);
    send_str(&v, doc, &sel, ",");
    assert(sel.head == 6u);
    send_str(&v, doc, &sel, "0ta");
    assert(sel.head == 1u);

    /* Line jump motions: 2j, gg, 4G, G. */
    send_str(&v, doc, &sel, "02j");
    uint32_t ln = 0u;
    assert(editor_text_locate(editor_document_text(doc), sel.head, &ln, NULL) && ln == 2u);
    send_str(&v, doc, &sel, "gg");
    assert(editor_text_locate(editor_document_text(doc), sel.head, &ln, NULL) && ln == 0u);
    send_str(&v, doc, &sel, "4G");
    assert(editor_text_locate(editor_document_text(doc), sel.head, &ln, NULL) && ln == 3u);

    /* Bracket match % and paragraph motions. */
    send_str(&v, doc, &sel, "0%");
    assert(sel.head == offset_of(doc, ") line"));
    send_str(&v, doc, &sel, "%");
    assert(sel.head == offset_of(doc, "(ok)"));
    send_str(&v, doc, &sel, "{");
    assert(editor_text_locate(editor_document_text(doc), sel.head, &ln, NULL) && ln == 2u);
    send_str(&v, doc, &sel, "}");
    assert(editor_text_locate(editor_document_text(doc), sel.head, &ln, NULL) && ln == 4u);

    editor_document_destroy(doc);
}

static void test_operators_text_objects_and_undo(void)
{
    struct wsap_vim_state v;
    wsap_vim_init(&v);
    wsap_vim_set_enabled(&v, true);
    struct editor_document *doc = editor_document_create();
    struct wsap_cursor sel;

    set_doc(doc, &sel, "call(hello) \"world\" [1, 2]\n");
    send_str(&v, doc, &sel, "0f(ldiw");
    char *s = dup_doc(doc);
    assert(strcmp(s, "call() \"world\" [1, 2]\n") == 0);
    free(s);

    assert(send_str(&v, doc, &sel, "u").action == WSAP_VIM_ACT_UNDO);
    s = dup_doc(doc);
    assert(strcmp(s, "call(hello) \"world\" [1, 2]\n") == 0);
    free(s);

    assert(send_key(&v, doc, &sel, 'r', WSAP_VIM_KEY_NONE, true).action == WSAP_VIM_ACT_REDO);
    s = dup_doc(doc);
    assert(strcmp(s, "call() \"world\" [1, 2]\n") == 0);
    free(s);
    send_str(&v, doc, &sel, "u");

    /* Inner quotes, parens, and brackets. */
    send_str(&v, doc, &sel, "0f\"ldi\"");
    s = dup_doc(doc);
    assert(strcmp(s, "call(hello) \"\" [1, 2]\n") == 0);
    free(s);
    send_str(&v, doc, &sel, "u");

    send_str(&v, doc, &sel, "0f(di)");
    s = dup_doc(doc);
    assert(strcmp(s, "call() \"world\" [1, 2]\n") == 0);
    free(s);
    send_str(&v, doc, &sel, "u");

    send_str(&v, doc, &sel, "0f[da]");
    s = dup_doc(doc);
    assert(strcmp(s, "call(hello) \"world\" \n") == 0);
    free(s);
    send_str(&v, doc, &sel, "u");

    /* Operator + char find (df / dt). */
    send_str(&v, doc, &sel, "0dt(");
    s = dup_doc(doc);
    assert(strcmp(s, "(hello) \"world\" [1, 2]\n") == 0);
    free(s);
    send_str(&v, doc, &sel, "0df)");
    s = dup_doc(doc);
    assert(strcmp(s, " \"world\" [1, 2]\n") == 0);
    free(s);

    /* dd, yy, p, P, x, X, r, D, C, cw, cc. */
    set_doc(doc, &sel, "one\ntwo\nthree\n");
    send_str(&v, doc, &sel, "ddp");
    s = dup_doc(doc);
    assert(strcmp(s, "two\none\nthree\n") == 0);
    free(s);

    send_str(&v, doc, &sel, "yyP");
    s = dup_doc(doc);
    assert(strcmp(s, "two\none\none\nthree\n") == 0);
    free(s);

    send_str(&v, doc, &sel, "0rXx");
    s = dup_doc(doc);
    assert(strcmp(s, "two\nne\none\nthree\n") == 0);
    free(s);

    send_str(&v, doc, &sel, "D");
    s = dup_doc(doc);
    assert(strcmp(s, "two\n\none\nthree\n") == 0);
    free(s);

    send_str(&v, doc, &sel, "jcc");
    assert(v.mode == WSAP_VIM_INSERT);
    send_key(&v, doc, &sel, 0u, WSAP_VIM_KEY_ESC, false);
    s = dup_doc(doc);
    assert(strcmp(s, "two\n\n\nthree\n") == 0);
    free(s);

    editor_document_destroy(doc);
}

static void test_insert_visual_and_ex_commands(void)
{
    struct wsap_vim_state v;
    wsap_vim_init(&v);
    wsap_vim_set_enabled(&v, true);
    struct editor_document *doc = editor_document_create();
    struct wsap_cursor sel;
    set_doc(doc, &sel, "foo bar\nbaz qux\n");

    send_str(&v, doc, &sel, "i");
    assert(v.mode == WSAP_VIM_INSERT);
    assert(strcmp(wsap_vim_status_label(&v), "INSERT") == 0);
    /* Re-enabling an already-enabled state must preserve Insert mode. */
    wsap_vim_set_enabled(&v, true);
    assert(v.mode == WSAP_VIM_INSERT);
    assert(!send_key(&v, doc, &sel, 'z', WSAP_VIM_KEY_NONE, false).consumed);
    assert(send_key(&v, doc, &sel, 0u, WSAP_VIM_KEY_ESC, false).consumed);
    assert(v.mode == WSAP_VIM_NORMAL);

    /* Open line below/above (o/O). */
    send_str(&v, doc, &sel, "o");
    assert(v.mode == WSAP_VIM_INSERT);
    send_key(&v, doc, &sel, 0u, WSAP_VIM_KEY_ESC, false);
    char *s = dup_doc(doc);
    assert(strcmp(s, "foo bar\n\nbaz qux\n") == 0);
    free(s);
    send_str(&v, doc, &sel, "dd");

    /* Visual character delete. */
    send_str(&v, doc, &sel, "gg0vw");
    assert(v.mode == WSAP_VIM_VISUAL);
    assert(strcmp(wsap_vim_status_label(&v), "VISUAL") == 0);
    send_str(&v, doc, &sel, "d");
    assert(v.mode == WSAP_VIM_NORMAL);
    s = dup_doc(doc);
    assert(strcmp(s, "bar\nbaz qux\n") == 0);
    free(s);

    /* Visual line indent V> and 2<<. */
    send_str(&v, doc, &sel, "Vj>");
    s = dup_doc(doc);
    assert(strcmp(s, "    bar\n    baz qux\n") == 0);
    free(s);
    send_str(&v, doc, &sel, "2<<");
    s = dup_doc(doc);
    assert(strcmp(s, "bar\nbaz qux\n") == 0);
    free(s);

    /* Ex commands and search (/ ? n N). */
    send_str(&v, doc, &sel, ":w");
    assert(strcmp(wsap_vim_status_label(&v), ":w") == 0);
    assert(send_key(&v, doc, &sel, 0u, WSAP_VIM_KEY_ENTER, false).action == WSAP_VIM_ACT_WRITE);

    send_str(&v, doc, &sel, ":q");
    assert(send_key(&v, doc, &sel, 0u, WSAP_VIM_KEY_ENTER, false).action == WSAP_VIM_ACT_QUIT);

    send_str(&v, doc, &sel, ":wq");
    assert(send_key(&v, doc, &sel, 0u, WSAP_VIM_KEY_ENTER, false).action ==
           WSAP_VIM_ACT_WRITE_QUIT);

    send_str(&v, doc, &sel, ":q!");
    assert(send_key(&v, doc, &sel, 0u, WSAP_VIM_KEY_ENTER, false).action ==
           WSAP_VIM_ACT_FORCE_QUIT);

    assert(send_str(&v, doc, &sel, "ZZ").action == WSAP_VIM_ACT_WRITE_QUIT);
    assert(send_str(&v, doc, &sel, "ZQ").action == WSAP_VIM_ACT_FORCE_QUIT);

    send_str(&v, doc, &sel, ":2");
    struct wsap_vim_result g = send_key(&v, doc, &sel, 0u, WSAP_VIM_KEY_ENTER, false);
    assert(g.action == WSAP_VIM_ACT_GOTO_LINE && g.arg == 2u);
    uint32_t ln = 0u;
    assert(editor_text_locate(editor_document_text(doc), sel.head, &ln, NULL) && ln == 1u);

    send_str(&v, doc, &sel, "/qux");
    struct wsap_vim_result sr = send_key(&v, doc, &sel, 0u, WSAP_VIM_KEY_ENTER, false);
    assert(sr.action == WSAP_VIM_ACT_SEARCH && sr.arg == 1u && strcmp(sr.text, "qux") == 0);
    assert(sel.head == offset_of(doc, "qux"));

    send_str(&v, doc, &sel, "?ar");
    sr = send_key(&v, doc, &sel, 0u, WSAP_VIM_KEY_ENTER, false);
    assert(sr.action == WSAP_VIM_ACT_SEARCH && sr.arg == (uint32_t)-1 &&
           strcmp(sr.text, "ar") == 0);
    assert(sel.head == offset_of(doc, "ar"));

    send_str(&v, doc, &sel, "n");
    assert(sel.head == offset_of(doc, "ar")); /* wraps to sole match */

    /* Backspace past ':' exits command mode cleanly. */
    send_str(&v, doc, &sel, ":");
    assert(v.mode == WSAP_VIM_COMMAND);
    send_key(&v, doc, &sel, 0u, WSAP_VIM_KEY_BACKSPACE, false);
    assert(v.mode == WSAP_VIM_NORMAL);

    editor_document_destroy(doc);
}

int main(void)
{
    test_disabled_and_null_safety();
    test_motions_and_counts();
    test_operators_text_objects_and_undo();
    test_insert_visual_and_ex_commands();
    printf("PASS: vim tests\n");
    return 0;
}
