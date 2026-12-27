#define _GNU_SOURCE
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "editor/syntax.h"

static bool has_tok_kind(const struct wsap_tok *toks, size_t count,
                         uint8_t kind)
{
    for (size_t i = 0; i < count; i++) {
        if (toks[i].kind == kind) {
            return true;
        }
    }
    return false;
}

static int tok_kind_at(const struct wsap_tok *toks, size_t count,
                       const char *line, const char *substr)
{
    const char *hit = strstr(line, substr);
    assert(hit != NULL);
    uint32_t start = (uint32_t)(hit - line);
    uint32_t len = (uint32_t)strlen(substr);
    for (size_t i = 0; i < count; i++) {
        if (toks[i].start == start && toks[i].len == len) {
            return (int)toks[i].kind;
        }
    }
    return -1;
}

static bool has_symbol(const struct wsap_symbol *syms, size_t count,
                       const char *name)
{
    for (size_t i = 0; i < count; i++) {
        if (strcmp(syms[i].name, name) == 0) {
            return true;
        }
    }
    return false;
}

static void test_lang_detect_and_meta(void)
{
    assert(wsap_lang_detect("src/main.c", NULL) == WSAP_LANG_C);
    assert(wsap_lang_detect("src/app.cpp", NULL) == WSAP_LANG_CPP);
    assert(wsap_lang_detect("lib.rs", NULL) == WSAP_LANG_RUST);
    assert(wsap_lang_detect("script.py", NULL) == WSAP_LANG_PYTHON);
    assert(wsap_lang_detect("index.ts", NULL) == WSAP_LANG_TS);
    assert(wsap_lang_detect("Makefile", NULL) == WSAP_LANG_MAKEFILE);
    assert(wsap_lang_detect("CMakeLists.txt", NULL) == WSAP_LANG_MAKEFILE);
    assert(wsap_lang_detect("script", "#!/usr/bin/env python3") == WSAP_LANG_PYTHON);
    assert(wsap_lang_detect("run", "#!/bin/bash") == WSAP_LANG_SHELL);
    assert(wsap_lang_detect("patch", "diff --git a/x b/x") == WSAP_LANG_DIFF);
    assert(wsap_lang_detect("init.lua", NULL) == WSAP_LANG_LUA);
    assert(wsap_lang_detect("README.md", NULL) == WSAP_LANG_MARKDOWN);
    assert(wsap_lang_detect("highlights.scm", NULL) == WSAP_LANG_QUERY);
    assert(wsap_lang_detect("doc.txt", NULL) == WSAP_LANG_PLAIN);

    assert(strcmp(wsap_lang_name(WSAP_LANG_RUST), "Rust") == 0);
    assert(strcmp(wsap_lang_comment_line(WSAP_LANG_C), "//") == 0);
    assert(strcmp(wsap_lang_comment_line(WSAP_LANG_PYTHON), "#") == 0);
    assert(strcmp(wsap_lang_comment_line(WSAP_LANG_LUA), "--") == 0);
    assert(wsap_lang_comment_line(WSAP_LANG_JSON) == NULL);

    const char *o = NULL, *c = NULL;
    assert(wsap_lang_comment_block(WSAP_LANG_C, &o, &c));
    assert(strcmp(o, "/*") == 0 && strcmp(c, "*/") == 0);
    assert(wsap_lang_comment_block(WSAP_LANG_HTML, &o, &c));
    assert(strcmp(o, "<!--") == 0 && strcmp(c, "-->") == 0);
    assert(!wsap_lang_comment_block(WSAP_LANG_JSON, &o, &c));
}

static void test_c_parse_folds_symbols_and_ast(void)
{
    const char *src =
        "#include <stdio.h>\n"
        "struct Pair {\n"
        "    int a;\n"
        "    int b;\n"
        "};\n"
        "/* multi\n"
        "   comment */\n"
        "int add(int x, int y) {\n"
        "    if (x > 0) {\n"
        "        return x + y;\n"
        "    }\n"
        "    return 0;\n"
        "}\n";
    struct wsap_syntax *syn = wsap_syntax_create(WSAP_LANG_C);
    assert(syn != NULL);
    assert(wsap_syntax_lang(syn) == WSAP_LANG_C);
    assert(wsap_syntax_parse(syn, src, strlen(src)));

    struct wsap_tok toks[32];
    const char *line0 = "#include <stdio.h>";
    size_t nt = wsap_syntax_tokens_for_line(syn, 0, 0, (uint32_t)strlen(line0),
                                            line0, toks, 32);
    assert(nt > 0);
    assert(has_tok_kind(toks, nt, WSAP_TOK_PREPROC) ||
           has_tok_kind(toks, nt, WSAP_TOK_STRING));

    /* Line 7: "int add(int x, int y) {" */
    const char *line7 = strstr(src, "int add");
    assert(line7 != NULL);
    uint32_t l7_start = (uint32_t)(line7 - src);
    nt = wsap_syntax_tokens_for_line(syn, 7, l7_start, 23, line7, toks, 32);
    assert(nt > 0);
    assert(has_tok_kind(toks, nt, WSAP_TOK_TYPE));

    /* Line 6: inside block comment. */
    const char *line6 = strstr(src, "   comment */");
    assert(line6 != NULL);
    nt = wsap_syntax_tokens_for_line(syn, 6, (uint32_t)(line6 - src), 13, line6,
                                     toks, 32);
    assert(nt > 0);
    assert(has_tok_kind(toks, nt, WSAP_TOK_COMMENT));

    /* Folds include nested if-block inside function body. */
    struct wsap_syntax_fold folds[32];
    size_t nf = wsap_syntax_folds(syn, folds, 32);
    assert(nf >= 2);
    bool has_nested = false;
    for (size_t i = 0; i < nf; i++) {
        assert(folds[i].end_line > folds[i].start_line);
        if (folds[i].depth >= 1) {
            has_nested = true;
        }
    }
    assert(has_nested);

    /* Symbols include Pair and add. */
    struct wsap_symbol syms[32];
    size_t ns = wsap_syntax_symbols(syn, syms, 32);
    assert(ns >= 2);
    assert(has_symbol(syms, ns, "Pair"));
    assert(has_symbol(syms, ns, "add"));

    /* Structural selection around "return x + y;". */
    const char *ret_pos = strstr(src, "x + y");
    assert(ret_pos != NULL);
    uint32_t off = (uint32_t)(ret_pos - src);
    uint32_t s = off, e = off;
    assert(wsap_syntax_select_larger(syn, s, e, &s, &e));
    assert(e > s);
    uint32_t s2 = 0, e2 = 0;
    assert(wsap_syntax_select_larger(syn, s, e, &s2, &e2));
    assert(s2 <= s && e2 >= e && (s2 < s || e2 > e));
    uint32_t s3 = 0, e3 = 0;
    assert(wsap_syntax_select_smaller(syn, s2, e2, &s3, &e3));
    assert(s3 >= s2 && e3 <= e2 && (s3 > s2 || e3 < e2));

    uint32_t sym_s = 0, sym_e = 0;
    assert(wsap_syntax_select_enclosing_symbol(syn, off, &sym_s, &sym_e));
    assert(sym_s <= off && sym_e > off);

    /* Sibling navigation. */
    uint32_t nx_s = 0, nx_e = 0;
    (void)wsap_syntax_select_next(syn, s, e, &nx_s, &nx_e);
    (void)wsap_syntax_select_prev(syn, nx_s, nx_e, &nx_s, &nx_e);

    /* Incremental edit notification followed by reparse. */
    wsap_syntax_edit(syn, off, off + 1, off + 2, 9, 15, 9, 16, 9, 17);
    const char *edited =
        "#include <stdio.h>\n"
        "struct Pair {\n"
        "    int a;\n"
        "    int b;\n"
        "};\n"
        "/* multi\n"
        "   comment */\n"
        "int add(int x, int y) {\n"
        "    if (x > 0) {\n"
        "        return xx + y;\n"
        "    }\n"
        "    return 0;\n"
        "}\n";
    assert(wsap_syntax_parse(syn, edited, strlen(edited)));
    assert(wsap_syntax_symbols(syn, syms, 32) >= 2);

    wsap_syntax_destroy(syn);
}

static void test_fallback_languages_and_other_ts(void)
{
    /* Python fallback lexer: triple quotes, keywords, decorators, folds, symbols. */
    const char *py =
        "@dec\n"
        "def greet(name):\n"
        "    \"\"\"doc\n"
        "    line\"\"\"\n"
        "    return f\"hi {name}\"\n";
    struct wsap_syntax *syn = wsap_syntax_create(WSAP_LANG_PYTHON);
    assert(syn != NULL);
    assert(wsap_syntax_parse(syn, py, strlen(py)));
    struct wsap_tok toks[32];
    const char *l3 = "    line\"\"\"";
    size_t nt = wsap_syntax_tokens_for_line(
        syn, 3, (uint32_t)(strstr(py, l3) - py), (uint32_t)strlen(l3), l3, toks,
        32);
    assert(nt > 0 && has_tok_kind(toks, nt, WSAP_TOK_STRING));
    struct wsap_symbol syms[16];
    assert(has_symbol(syms, wsap_syntax_symbols(syn, syms, 16), "greet"));
    struct wsap_syntax_fold folds[16];
    assert(wsap_syntax_folds(syn, folds, 16) >= 1);

    /* Python class declarations, base classes, PascalCase types, and calls. */
    const char *py_cls_l0 =
        "class WorkspaceSocialAccountViewSet(BaseGenericViewSet):";
    const char *py_cls_l1 = "    queryset = SocialAccount.objects.all()";
    const char *py_cls_l2 = "    service = WorkspaceService()";
    const char *py_cls_l3 = "    def foo(a: MyType) -> RetType:";
    const char *py_cls =
        "class WorkspaceSocialAccountViewSet(BaseGenericViewSet):\n"
        "    queryset = SocialAccount.objects.all()\n"
        "    service = WorkspaceService()\n"
        "    def foo(a: MyType) -> RetType:\n"
        "        pass\n";
    assert(wsap_syntax_parse(syn, py_cls, strlen(py_cls)));
    nt = wsap_syntax_tokens_for_line(syn, 0, 0, (uint32_t)strlen(py_cls_l0),
                                     py_cls_l0, toks, 32);
    assert(tok_kind_at(toks, nt, py_cls_l0, "class") == WSAP_TOK_KEYWORD);
    assert(tok_kind_at(toks, nt, py_cls_l0, "WorkspaceSocialAccountViewSet") ==
           WSAP_TOK_TYPE);
    assert(tok_kind_at(toks, nt, py_cls_l0, "BaseGenericViewSet") ==
           WSAP_TOK_TYPE);

    nt = wsap_syntax_tokens_for_line(
        syn, 1, (uint32_t)(strstr(py_cls, py_cls_l1) - py_cls),
        (uint32_t)strlen(py_cls_l1), py_cls_l1, toks, 32);
    assert(tok_kind_at(toks, nt, py_cls_l1, "SocialAccount") == WSAP_TOK_TYPE);
    assert(tok_kind_at(toks, nt, py_cls_l1, "objects") == WSAP_TOK_DEFAULT);
    assert(tok_kind_at(toks, nt, py_cls_l1, "all") == WSAP_TOK_FUNCTION);

    nt = wsap_syntax_tokens_for_line(
        syn, 2, (uint32_t)(strstr(py_cls, py_cls_l2) - py_cls),
        (uint32_t)strlen(py_cls_l2), py_cls_l2, toks, 32);
    assert(tok_kind_at(toks, nt, py_cls_l2, "WorkspaceService") ==
           WSAP_TOK_FUNCTION);

    nt = wsap_syntax_tokens_for_line(
        syn, 3, (uint32_t)(strstr(py_cls, py_cls_l3) - py_cls),
        (uint32_t)strlen(py_cls_l3), py_cls_l3, toks, 32);
    assert(tok_kind_at(toks, nt, py_cls_l3, "def") == WSAP_TOK_KEYWORD);
    assert(tok_kind_at(toks, nt, py_cls_l3, "foo") == WSAP_TOK_FUNCTION);
    assert(tok_kind_at(toks, nt, py_cls_l3, "MyType") == WSAP_TOK_TYPE);
    assert(tok_kind_at(toks, nt, py_cls_l3, "RetType") == WSAP_TOK_TYPE);

    /* Rust nested block comments. */
    wsap_syntax_set_lang(syn, WSAP_LANG_RUST);
    const char *rs =
        "/* outer /* inner */ still comment */\n"
        "pub fn main() {\n"
        "    let x: i32 = 42;\n"
        "}\n";
    assert(wsap_syntax_parse(syn, rs, strlen(rs)));
    const char *rl0 = "/* outer /* inner */ still comment */";
    nt = wsap_syntax_tokens_for_line(syn, 0, 0, (uint32_t)strlen(rl0), rl0, toks,
                                     32);
    assert(nt == 1 && toks[0].kind == WSAP_TOK_COMMENT &&
           toks[0].len == strlen(rl0));
    assert(has_symbol(syms, wsap_syntax_symbols(syn, syms, 16), "main"));

    /* JSON properties. */
    wsap_syntax_set_lang(syn, WSAP_LANG_JSON);
    const char *js = "{\"name\": \"wsap\", \"ok\": true}";
    assert(wsap_syntax_parse(syn, js, strlen(js)));
    nt = wsap_syntax_tokens_for_line(syn, 0, 0, (uint32_t)strlen(js), js, toks,
                                     32);
    assert(has_tok_kind(toks, nt, WSAP_TOK_PROPERTY));
    assert(has_tok_kind(toks, nt, WSAP_TOK_STRING));
    assert(has_tok_kind(toks, nt, WSAP_TOK_CONSTANT));

    /* Lua (tree-sitter when compiled in, lexer otherwise). */
    wsap_syntax_set_lang(syn, WSAP_LANG_LUA);
    const char *lua =
        "local function helper(a)\n"
        "    return a + 1\n"
        "end\n";
    assert(wsap_syntax_parse(syn, lua, strlen(lua)));
    assert(has_symbol(syms, wsap_syntax_symbols(syn, syms, 16), "helper"));
    assert(wsap_syntax_folds(syn, folds, 16) >= 1);

    /* Markdown (tree-sitter when compiled in, lexer otherwise). */
    wsap_syntax_set_lang(syn, WSAP_LANG_MARKDOWN);
    const char *md = "# Title\n\nSome text with `code`.\n";
    assert(wsap_syntax_parse(syn, md, strlen(md)));
    assert(has_symbol(syms, wsap_syntax_symbols(syn, syms, 16), "Title"));
    nt = wsap_syntax_tokens_for_line(syn, 0, 0, 7, "# Title", toks, 32);
    assert(nt > 0 && has_tok_kind(toks, nt, WSAP_TOK_HEADING));

    /* Query & Vimdoc parse safely without errors. */
    wsap_syntax_set_lang(syn, WSAP_LANG_QUERY);
    const char *q = "(identifier) @variable\n";
    assert(wsap_syntax_parse(syn, q, strlen(q)));
    nt = wsap_syntax_tokens_for_line(syn, 0, 0, (uint32_t)strlen(q) - 1, q,
                                     toks, 32);
    assert(nt > 0 && has_tok_kind(toks, nt, WSAP_TOK_VARIABLE));

    wsap_syntax_set_lang(syn, WSAP_LANG_VIMDOC);
    const char *vd = "*intro.txt*  Help file\n";
    assert(wsap_syntax_parse(syn, vd, strlen(vd)));
    nt = wsap_syntax_tokens_for_line(syn, 0, 0, (uint32_t)strlen(vd) - 1, vd,
                                     toks, 32);
    assert(nt > 0);

    wsap_syntax_destroy(syn);
}

int main(void)
{
    test_lang_detect_and_meta();
    test_c_parse_folds_symbols_and_ast();
    test_fallback_languages_and_other_ts();
    printf("editor syntax tests passed\n");
    return 0;
}
