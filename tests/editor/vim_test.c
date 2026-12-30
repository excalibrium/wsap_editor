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
    wsap_vim_destroy(&v);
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

    wsap_vim_destroy(&v);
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

    wsap_vim_destroy(&v);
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

    /* Visual character delete includes the space under the block. */
    send_str(&v, doc, &sel, "gg0v3l");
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

    wsap_vim_destroy(&v);
    editor_document_destroy(doc);
}

static void test_pending_arguments(void)
{
    struct wsap_vim_state v;
    wsap_vim_init(&v);
    wsap_vim_set_enabled(&v, true);
    struct editor_document *doc = editor_document_create();
    struct wsap_cursor sel;
    set_doc(doc, &sel, "top\nabc2def\nend");
    send_str(&v, doc, &sel, "jvf2y");
    assert(!strcmp(v.yank_buf, "abc2") && sel.head == 4);
    send_str(&v, doc, &sel, "yt2");
    assert(!strcmp(v.yank_buf, "abc") && sel.head == 4);
    send_str(&v, doc, &sel, "dg");
    assert(v.pending_op == 'd' && v.pending_argument == 'g');
    send_str(&v, doc, &sel, "g");
    assert(!v.pending_op && !v.pending_argument);
    char *s = dup_doc(doc);
    assert(!strcmp(s, "end"));
    free(s);
    /* A replacement count can exceed the temporary UTF-8 buffer. */
    char line[301];
    memset(line, 'a', sizeof(line) - 1u);
    line[300] = 0;
    set_doc(doc, &sel, line);
    send_str(&v, doc, &sel, "300r");
    send_key(&v, doc, &sel, 0xe9, WSAP_VIM_KEY_NONE, false);
    s = dup_doc(doc);
    assert(strlen(s) == 600 && sel.head == 598 && !strcmp(s + sel.head, "é"));
    free(s);
    wsap_vim_destroy(&v);
    editor_document_destroy(doc);
}

static void test_navigation_and_pairs(void)
{
    struct wsap_vim_state v;
    wsap_vim_init(&v);
    wsap_vim_set_enabled(&v, true);
    struct editor_document *doc = editor_document_create();
    struct wsap_cursor sel;
    set_doc(doc, &sel, "fn([abc])\nnext");
    assert(send_str(&v, doc, &sel, "gd").action == WSAP_VIM_ACT_DEFINITION);
    assert(send_str(&v, doc, &sel, "gD").action == WSAP_VIM_ACT_DECLARATION);
    assert(send_str(&v, doc, &sel, "gi").action == WSAP_VIM_ACT_IMPLEMENTATION);
    assert(send_str(&v, doc, &sel, "gy").action == WSAP_VIM_ACT_TYPE_DEFINITION);
    assert(send_str(&v, doc, &sel, "gr").action == WSAP_VIM_ACT_REFERENCES);
    assert(send_str(&v, doc, &sel, "gA").action == WSAP_VIM_ACT_REFERENCES);
    assert(send_str(&v, doc, &sel, "ga").action == WSAP_VIM_ACT_NONE);
    assert(send_str(&v, doc, &sel, "K").action == WSAP_VIM_ACT_HOVER);
    assert(send_str(&v, doc, &sel, "G").action == WSAP_VIM_ACT_JUMP);
    assert(send_str(&v, doc, &sel, "gg").action == WSAP_VIM_ACT_JUMP && sel.head == 0);
    send_str(&v, doc, &sel, "g");
    send_key(&v, doc, &sel, 0, WSAP_VIM_KEY_ESC, false);
    assert(send_str(&v, doc, &sel, "d").action == WSAP_VIM_ACT_NONE && v.pending_op == 'd');
    send_key(&v, doc, &sel, 0, WSAP_VIM_KEY_ESC, false);
    send_str(&v, doc, &sel, "4ldib");
    char *s = dup_doc(doc);
    assert(!strcmp(s, "fn()\nnext"));
    free(s);

    v.any_delimiters = true;
    set_doc(doc, &sel, "fn([abc])");
    send_str(&v, doc, &sel, "4lcsb}");
    s = dup_doc(doc);
    assert(!strcmp(s, "fn({abc})"));
    free(s);
    send_str(&v, doc, &sel, "dib");
    s = dup_doc(doc);
    assert(!strcmp(s, "fn({})"));
    free(s);
    set_doc(doc, &sel, "x 'word' \"rest\"");
    send_str(&v, doc, &sel, "3lcsq\"");
    s = dup_doc(doc);
    assert(!strcmp(s, "x \"word\" \"rest\""));
    free(s);
    send_str(&v, doc, &sel, "daq");
    s = dup_doc(doc);
    assert(!strcmp(s, "x  \"rest\""));
    free(s);
    wsap_vim_destroy(&v);
    editor_document_destroy(doc);
}

static void capture_yank(void *ud, const char *text)
{
    char **copy = ud;
    free(*copy);
    *copy = malloc(strlen(text) + 1u);
    assert(*copy);
    strcpy(*copy, text);
}

static void expect_doc(const struct editor_document *doc, const char *expected)
{
    char *s = dup_doc(doc);
    assert(!strcmp(s, expected));
    free(s);
}

static void test_visual_wrap(void)
{
    struct wsap_vim_state v;
    wsap_vim_init(&v);
    wsap_vim_set_enabled(&v, true);
    struct editor_document *doc = editor_document_create();
    struct wsap_cursor sel;
    set_doc(doc, &sel, "éλ next");
    send_str(&v, doc, &sel, "yiwlvh)");
    expect_doc(doc, "(éλ) next");
    assert(v.mode == WSAP_VIM_VISUAL && sel.anchor == 5 && sel.head == 1);
    assert(v.visual_anchor == 3 && v.visual_head == 1);
    assert(!strcmp(v.yank_buf, "éλ"));
    send_str(&v, doc, &sel, "o[");
    expect_doc(doc, "([éλ]) next");
    assert(sel.anchor == 2 && sel.head == 6);
    assert(v.visual_anchor == 2 && v.visual_head == 4);
    send_str(&v, doc, &sel, "u");
    expect_doc(doc, "(éλ) next");
    assert(v.mode == WSAP_VIM_NORMAL && sel.head == 1 && sel.anchor == 1);
    send_key(&v, doc, &sel, 'r', WSAP_VIM_KEY_NONE, true);
    expect_doc(doc, "([éλ]) next");

    set_doc(doc, &sel, "one\r\ntwo\r\nthree");
    send_str(&v, doc, &sel, "jVk}");
    expect_doc(doc, "{one\r\ntwo}\r\nthree");
    assert(v.mode == WSAP_VIM_VISUAL && sel.anchor == 9 && sel.head == 1);
    send_str(&v, doc, &sel, "y");
    assert(!v.yank_linewise && !strcmp(v.yank_buf, "one\r\ntwo"));
    set_doc(doc, &sel, "\r\ntwo");
    send_str(&v, doc, &sel, "V(");
    expect_doc(doc, "()\r\ntwo");
    assert(v.mode == WSAP_VIM_NORMAL && sel.anchor == 1 && sel.head == 1);

    /* Motions and text objects get first claim on their delimiter. */
    set_doc(doc, &sel, "(abc)");
    send_str(&v, doc, &sel, "lvi(");
    expect_doc(doc, "(abc)");
    assert(sel.anchor == 1 && sel.head == 4);
    send_str(&v, doc, &sel, "f)");
    expect_doc(doc, "(abc)");
    assert(v.visual_head == 4);
    send_str(&v, doc, &sel, "`");
    expect_doc(doc, "(`abc)`");
    wsap_vim_destroy(&v);
    editor_document_destroy(doc);
}

static void test_visual_yank_and_put(void)
{
    struct wsap_vim_state v;
    wsap_vim_init(&v);
    wsap_vim_set_enabled(&v, true);
    struct editor_document *doc = editor_document_create();
    struct wsap_cursor sel;
    char *copy = NULL;
    v.on_yank = capture_yank;
    v.yank_ud = &copy;
    set_doc(doc, &sel, "éab\nxzy\n");
    send_str(&v, doc, &sel, "vy");
    assert(v.mode == WSAP_VIM_NORMAL && !strcmp(copy, "é"));
    send_str(&v, doc, &sel, "lvhy");
    assert(!strcmp(copy, "éa") && sel.head == 0 && !v.pending_op);
    send_str(&v, doc, &sel, "jvlp");
    assert(v.mode == WSAP_VIM_NORMAL && !strcmp(v.yank_buf, "xz"));
    assert(!strcmp(copy, "éa"));
    char *s = dup_doc(doc);
    assert(!strcmp(s, "éab\néay\n"));
    free(s);
    send_str(&v, doc, &sel, "u");
    s = dup_doc(doc);
    assert(!strcmp(s, "éab\nxzy\n"));
    free(s);
    send_str(&v, doc, &sel, "ggviwy");
    assert(!strcmp(copy, "éab"));
    send_str(&v, doc, &sel, "jVP");
    s = dup_doc(doc);
    assert(!strcmp(s, "éab\néab\n") && !strcmp(v.yank_buf, "éab"));
    free(s);
    set_doc(doc, &sel, "first\r\nsecond\r\nthird");
    send_str(&v, doc, &sel, "GVYggVp");
    s = dup_doc(doc);
    assert(!strcmp(s, "third\r\nsecond\r\nthird"));
    assert(v.mode == WSAP_VIM_NORMAL && !strcmp(copy, "third"));
    free(s);
    set_doc(doc, &sel, "first\r\nlast");
    send_str(&v, doc, &sel, "VyGp");
    s = dup_doc(doc);
    assert(!strcmp(s, "first\r\nlast\r\nfirst") && sel.head == 13);
    free(s);
    send_str(&v, doc, &sel, "u");
    s = dup_doc(doc);
    assert(!strcmp(s, "first\r\nlast"));
    free(s);
    send_str(&v, doc, &sel, "GVyp");
    s = dup_doc(doc);
    assert(!strcmp(s, "first\r\nlast\r\nlast") && sel.head == 13);
    free(s);
    send_str(&v, doc, &sel, "ggVyGVp");
    s = dup_doc(doc);
    assert(!strcmp(s, "first\r\nlast\r\nfirst") && !strcmp(v.yank_buf, "last"));
    free(s);
    free(copy);
    wsap_vim_destroy(&v);
    editor_document_destroy(doc);
}

static void test_yank_clipboard(void)
{
    struct wsap_vim_state v;
    wsap_vim_init(&v);
    wsap_vim_set_enabled(&v, true);
    struct editor_document *doc = editor_document_create();
    struct wsap_cursor sel;
    char *copy = NULL;
    v.on_yank = capture_yank;
    v.yank_ud = &copy;
    set_doc(doc, &sel, "a café_name!\nsecond");
    send_str(&v, doc, &sel, "4lyiw");
    assert(copy && !strcmp(copy, "café_name") && !strcmp(copy, v.yank_buf));
    assert(v.yanked.offset == 2 && v.yanked.length == strlen("café_name"));
    send_str(&v, doc, &sel, "h");
    assert(!v.yanked.length);
    send_str(&v, doc, &sel, "dd");
    assert(!strcmp(copy, "café_name") && !v.yanked.length);
    send_str(&v, doc, &sel, "viwy");
    assert(!strcmp(copy, "second"));
    char large[9001];
    memset(large, 'x', sizeof(large) - 1u);
    large[sizeof(large) - 1u] = 0;
    set_doc(doc, &sel, large);
    send_str(&v, doc, &sel, "yy");
    assert(!strcmp(copy, large) && !strcmp(v.yank_buf, large));
    free(copy);
    wsap_vim_destroy(&v);
    editor_document_destroy(doc);
}

static void test_word_search(void)
{
    struct wsap_vim_state v;
    wsap_vim_init(&v);
    wsap_vim_set_enabled(&v, true);
    struct editor_document *doc = editor_document_create();
    struct wsap_cursor sel;
    set_doc(doc, &sel, "name name_tag surname Name éname name! name?");
    struct wsap_vim_result result = send_str(&v, doc, &sel, "ll*");
    assert(result.action == WSAP_VIM_ACT_WORD_SEARCH && !strcmp(result.text, "name"));
    assert(sel.head == offset_of(doc, "name!"));
    send_str(&v, doc, &sel, "n");
    assert(sel.head == offset_of(doc, "name?"));
    send_str(&v, doc, &sel, "n");
    assert(sel.head == 0);
    send_str(&v, doc, &sel, "ll#");
    assert(sel.head == offset_of(doc, "name?"));
    send_str(&v, doc, &sel, "n");
    assert(sel.head == offset_of(doc, "name!"));
    send_str(&v, doc, &sel, "N");
    assert(sel.head == offset_of(doc, "name?"));
    send_str(&v, doc, &sel, "5*");
    assert(sel.head == offset_of(doc, "name!"));
    send_str(&v, doc, &sel, "0g*");
    assert(sel.head == offset_of(doc, "name_tag"));
    send_str(&v, doc, &sel, "g#");
    assert(sel.head == offset_of(doc, "name_tag")); /* Only one name_tag. */
    send_str(&v, doc, &sel, "0*/name");
    send_key(&v, doc, &sel, 0, WSAP_VIM_KEY_ENTER, false);
    assert(!v.last_search_whole_word);
    /* Identifier searches aren't limited to the Ex command input length. */
    char long_words[602];
    memset(long_words, 'x', sizeof(long_words));
    long_words[300] = ' ';
    long_words[601] = 0;
    set_doc(doc, &sel, long_words);
    result = send_str(&v, doc, &sel, "*");
    assert(sel.head == 301 && strlen(result.text) == 300);
    /* Matches spanning a search block must see both sides of the word. */
    char large[8300];
    memset(large, ' ', sizeof(large));
    memcpy(large, "word", 4);
    strcpy(large + 8191, "word word_other");
    set_doc(doc, &sel, large);
    send_str(&v, doc, &sel, "*");
    assert(sel.head == 8191);
    send_str(&v, doc, &sel, "n");
    assert(sel.head == 0);
    send_str(&v, doc, &sel, "#");
    assert(sel.head == 8191);
    wsap_vim_destroy(&v);
    editor_document_destroy(doc);
}

/* A read-only document moves, searches, and yanks, and every edit is refused. */
static void test_read_only(void)
{
    static const char content[] = "one two\nthree four\nfive";
    struct editor_document *doc = editor_document_create_snapshot(content, strlen(content));
    struct wsap_vim_state v;
    struct wsap_cursor sel = { 0 };
    assert(doc);
    wsap_vim_init(&v);
    wsap_vim_set_enabled(&v, true);
    editor_document_set_read_only(doc, true);
    assert(editor_document_read_only(doc));
    static const char *const edits[] = {
        "ix", "ax", "Ax", "Ix", "ox", "Ox", "cwx", "ccx", "sx", "Cx", "vcx", "Vd", "x", "dd", "dw", "D",
        "J", ">>", "<<", "yyp", "yyP", "rz", "~", "u", "vS)", "GA", "Gox", "Gp", "Gdd",
    };
    for (size_t i = 0; i < sizeof(edits) / sizeof(edits[0]); ++i) {
        sel = (struct wsap_cursor){ 0 };
        send_str(&v, doc, &sel, edits[i]);
        send_key(&v, doc, &sel, 0, WSAP_VIM_KEY_ESC, false);
        size_t length = 0;
        char *text = editor_text_dup(editor_document_text(doc), &length);
        assert(text && length == strlen(content) && !strcmp(text, content));
        assert(v.mode == WSAP_VIM_NORMAL && sel.head < length && sel.anchor == sel.head);
        free(text);
    }
    assert(!editor_document_modified(doc) && !editor_document_can_undo(doc));
    sel = (struct wsap_cursor){ 0 };
    send_str(&v, doc, &sel, "jw");
    assert(sel.head == 14);
    send_str(&v, doc, &sel, "yiw");
    assert(v.yank_len == 4 && !memcmp(v.yank_buf, "four", 4));
    editor_document_set_read_only(doc, false);
    send_str(&v, doc, &sel, "x");
    assert(editor_document_modified(doc));
    wsap_vim_destroy(&v);
    editor_document_destroy(doc);
}

int main(void)
{
    test_yank_clipboard();
    test_visual_yank_and_put();
    test_visual_wrap();
    test_word_search();
    test_navigation_and_pairs();
    test_disabled_and_null_safety();
    test_motions_and_counts();
    test_operators_text_objects_and_undo();
    test_pending_arguments();
    test_insert_visual_and_ex_commands();
    test_read_only();
    printf("PASS: vim tests\n");
    return 0;
}
