#define _GNU_SOURCE
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "editor/syntax.h"
#include "editor/text.h"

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

static const struct wsap_symbol *find_symbol(const struct wsap_symbol *syms,
                                             size_t count, const char *name)
{
    for (size_t i = 0; i < count; i++) {
        if (strcmp(syms[i].name, name) == 0) {
            return &syms[i];
        }
    }
    return NULL;
}

static bool has_symbol(const struct wsap_symbol *syms, size_t count,
                       const char *name)
{
    return find_symbol(syms, count, name) != NULL;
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
    assert(wsap_lang_from_id("Python", 6u) == WSAP_LANG_PYTHON);
    assert(wsap_lang_from_id("rust,no_run", 4u) == WSAP_LANG_RUST);
    assert(wsap_lang_from_id("pyth", 4u) == WSAP_LANG_PLAIN);
    assert(wsap_lang_from_id("", 0u) == WSAP_LANG_PLAIN);
    assert(wsap_lang_from_id(NULL, 0u) == WSAP_LANG_PLAIN);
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

static void test_diff_file_headers_and_changes(void)
{
    const char *patch = "--- a/file\n+++ b/file\n---counter\n+++counter\n";
    const uint8_t kinds[] = { WSAP_TOK_HEADING, WSAP_TOK_HEADING,
                              WSAP_TOK_ERROR, WSAP_TOK_STRING };
    struct wsap_syntax *syn = wsap_syntax_create(WSAP_LANG_DIFF);
    assert(syn && wsap_syntax_parse(syn, patch, strlen(patch)));
    const char *line = patch;
    for (uint32_t i = 0; i < 4; ++i) {
        uint32_t len = (uint32_t)strcspn(line, "\n");
        struct wsap_tok tok[2];
        size_t n = wsap_syntax_tokens_for_line(syn, i, (uint32_t)(line - patch), len, line, tok, 2);
        assert(n == 1 && has_tok_kind(tok, n, kinds[i]));
        line += len + 1;
    }

    /* Exact 1-byte non-NUL-terminated '@' buffer must not read past len. */
    char *at = malloc(1u);
    assert(at != NULL);
    at[0] = '@';
    struct wsap_tok tok[2];
    size_t n = wsap_syntax_tokens_for_line(syn, 0, 0, 1, at, tok, 2);
    assert(n == 0);
    free(at);

    wsap_syntax_destroy(syn);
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
    assert(tok_kind_at(toks, nt, line7, "x") == WSAP_TOK_VARIABLE);
    assert(tok_kind_at(toks, nt, line7, "add") == WSAP_TOK_FUNCTION);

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

    /* A second parse reuses the tree of the first one. */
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
    assert(tok_kind_at(toks, nt, py_cls_l1, "queryset") == WSAP_TOK_VARIABLE);
    assert(tok_kind_at(toks, nt, py_cls_l1, "SocialAccount") == WSAP_TOK_TYPE);
    assert(tok_kind_at(toks, nt, py_cls_l1, "objects") == WSAP_TOK_FIELD);
    assert(tok_kind_at(toks, nt, py_cls_l1, "all") == WSAP_TOK_FUNCTION);

    nt = wsap_syntax_tokens_for_line(
        syn, 2, (uint32_t)(strstr(py_cls, py_cls_l2) - py_cls),
        (uint32_t)strlen(py_cls_l2), py_cls_l2, toks, 32);
    assert(tok_kind_at(toks, nt, py_cls_l2, "WorkspaceService") == WSAP_TOK_TYPE);

    nt = wsap_syntax_tokens_for_line(
        syn, 3, (uint32_t)(strstr(py_cls, py_cls_l3) - py_cls),
        (uint32_t)strlen(py_cls_l3), py_cls_l3, toks, 32);
    assert(tok_kind_at(toks, nt, py_cls_l3, "def") == WSAP_TOK_KEYWORD);
    assert(tok_kind_at(toks, nt, py_cls_l3, "foo") == WSAP_TOK_FUNCTION);
    assert(tok_kind_at(toks, nt, py_cls_l3, "a") == WSAP_TOK_VARIABLE);
    assert(tok_kind_at(toks, nt, py_cls_l3, "MyType") == WSAP_TOK_TYPE);
    assert(tok_kind_at(toks, nt, py_cls_l3, "RetType") == WSAP_TOK_TYPE);

    const char *expr = "return account.name + f\"!\"";
    assert(wsap_syntax_parse(syn, expr, strlen(expr)));
    nt = wsap_syntax_tokens_for_line(syn, 0, 0, (uint32_t)strlen(expr), expr, toks, 32);
    assert(tok_kind_at(toks, nt, expr, "account") == WSAP_TOK_VARIABLE);
    assert(tok_kind_at(toks, nt, expr, "name") == WSAP_TOK_FIELD);
    assert(tok_kind_at(toks, nt, expr, "f\"!\"") == WSAP_TOK_STRING);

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
    assert(!has_tok_kind(toks, nt, WSAP_TOK_VARIABLE));

    /* Lua (tree-sitter when compiled in, lexer otherwise). */
    wsap_syntax_set_lang(syn, WSAP_LANG_LUA);
    const char *lua =
        "local function helper(a)\n"
        "    return a + 1\n"
        "end\n";
    assert(wsap_syntax_parse(syn, lua, strlen(lua)));
    const char *ret = strstr(lua, "    return a + 1");
    nt = wsap_syntax_tokens_for_line(syn, 1, (uint32_t)(ret - lua),
                                     (uint32_t)strcspn(ret, "\n"), ret, toks, 32);
    assert(has_tok_kind(toks, nt, WSAP_TOK_VARIABLE));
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

static void test_class_instances_are_types(void)
{
    static const struct {
        enum wsap_lang lang;
        const char *line, *name;
        int kind;
    } cases[] = {
        { WSAP_LANG_PYTHON, "a = UserService()", "UserService", WSAP_TOK_TYPE },
        { WSAP_LANG_PYTHON, "a = models.CharField(max_length=5)", "CharField", WSAP_TOK_TYPE },
        { WSAP_LANG_PYTHON, "a = _Private()", "_Private", WSAP_TOK_TYPE },
        { WSAP_LANG_PYTHON, "a = UUID(b)", "UUID", WSAP_TOK_TYPE },
        { WSAP_LANG_PYTHON, "a = service()", "service", WSAP_TOK_FUNCTION },
        { WSAP_LANG_PYTHON, "a = _(b)", "_", WSAP_TOK_FUNCTION },
        { WSAP_LANG_PYTHON, "    def GET(self):", "GET", WSAP_TOK_FUNCTION },
        { WSAP_LANG_JS, "const a = new Map()", "Map", WSAP_TOK_TYPE },
        { WSAP_LANG_TS, "const a = new three.Vector3(1)", "Vector3", WSAP_TOK_TYPE },
        { WSAP_LANG_TS, "const a = renew(Foo(1))", "Foo", WSAP_TOK_FUNCTION },
        { WSAP_LANG_CPP, "auto a = new ns::Widget(1);", "Widget", WSAP_TOK_TYPE },
        { WSAP_LANG_GO, "fmt.Println(a)", "Println", WSAP_TOK_FUNCTION },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        const char *line = cases[i].line;
        struct wsap_syntax *syn = wsap_syntax_create(cases[i].lang);
        assert(syn && wsap_syntax_parse(syn, line, strlen(line)));
        struct wsap_tok toks[32];
        size_t nt = wsap_syntax_tokens_for_line(syn, 0, 0, (uint32_t)strlen(line), line, toks, 32);
        if (tok_kind_at(toks, nt, line, cases[i].name) != cases[i].kind) {
            fprintf(stderr, "wrong kind for %s in: %s\n", cases[i].name, line);
            abort();
        }
        wsap_syntax_destroy(syn);
    }
}

static void test_lua_nested_symbols_and_blocks(void)
{
    struct wsap_syntax *syn = wsap_syntax_create(WSAP_LANG_LUA);
    assert(syn != NULL);

    /* Basic nested functions matching panels_test outline expand/collapse. */
    const char *basic =
        "local function outer()\n"
        "  local function inner()\n"
        "    return 1\n"
        "  end\n"
        "  return inner()\n"
        "end\n";
    assert(wsap_syntax_parse(syn, basic, strlen(basic)));
    struct wsap_symbol syms[32];
    size_t ns = wsap_syntax_symbols(syn, syms, 32);
    assert(ns == 2);
    assert(strcmp(syms[0].name, "outer") == 0);
    assert(syms[0].depth == 0);
    assert(syms[0].start_line == 0 && syms[0].end_line == 5);
    assert(strcmp(syms[1].name, "inner") == 0);
    assert(syms[1].depth == 1);
    assert(syms[1].start_line == 1 && syms[1].end_line == 3);

    /* Complex Lua blocks: if/elseif/else, for..do, while..do, repeat..until,
     * standalone do..end, anonymous functions, methods, single-line functions,
     * and sibling top-level functions returning to depth 0. */
    const char *complex_lua =
        "local function outer()\n"
        "  if cond then\n"
        "    for i = 1, 10 do\n"
        "      local function in_loop()\n"
        "        return i\n"
        "      end\n"
        "    end\n"
        "  elseif other then\n"
        "    while running do\n"
        "      repeat\n"
        "        do\n"
        "          local f = function(a) return a + 1 end\n"
        "          local cb = function()\n"
        "            local function inside_anon()\n"
        "              return f(1)\n"
        "            end\n"
        "            return inside_anon()\n"
        "          end\n"
        "        end\n"
        "      until done\n"
        "    end\n"
        "  else\n"
        "    local function in_else()\n"
        "      return 2\n"
        "    end\n"
        "  end\n"
        "  local function one_line() return 3 end\n"
        "  local function deep_parent()\n"
        "    local function deep_child()\n"
        "      return 4\n"
        "    end\n"
        "    return deep_child()\n"
        "  end\n"
        "  return deep_parent()\n"
        "end\n"
        "\n"
        "function M:method_top()\n"
        "  return 5\n"
        "end\n"
        "\n"
        "local function sibling_top()\n"
        "  return 6\n"
        "end\n";
    assert(wsap_syntax_parse(syn, complex_lua, strlen(complex_lua)));
    ns = wsap_syntax_symbols(syn, syms, 32);
    assert(ns == 9);
    const struct wsap_symbol *s_outer = find_symbol(syms, ns, "outer");
    const struct wsap_symbol *s_in_loop = find_symbol(syms, ns, "in_loop");
    const struct wsap_symbol *s_inside_anon = find_symbol(syms, ns, "inside_anon");
    const struct wsap_symbol *s_in_else = find_symbol(syms, ns, "in_else");
    const struct wsap_symbol *s_one_line = find_symbol(syms, ns, "one_line");
    const struct wsap_symbol *s_dp = find_symbol(syms, ns, "deep_parent");
    const struct wsap_symbol *s_dc = find_symbol(syms, ns, "deep_child");
    const struct wsap_symbol *s_method = find_symbol(syms, ns, "M:method_top");
    const struct wsap_symbol *s_sib = find_symbol(syms, ns, "sibling_top");
    assert(s_outer && s_outer->depth == 0);
    assert(s_in_loop && s_in_loop->depth == 1);
    assert(s_inside_anon && s_inside_anon->depth == 1);
    assert(s_in_else && s_in_else->depth == 1);
    assert(s_one_line && s_one_line->depth == 1);
    assert(s_dp && s_dp->depth == 1);
    assert(s_dc && s_dc->depth == 2);
    assert(s_method && s_method->depth == 0 &&
           s_method->kind == WSAP_SYM_METHOD);
    assert(s_sib && s_sib->depth == 0);

    /* Top-level if block must not attach a following function to an earlier one. */
    const char *cond_top =
        "local function first()\n"
        "  return 1\n"
        "end\n"
        "if cond then\n"
        "  local function second()\n"
        "    return 2\n"
        "  end\n"
        "end\n";
    assert(wsap_syntax_parse(syn, cond_top, strlen(cond_top)));
    ns = wsap_syntax_symbols(syn, syms, 32);
    assert(ns == 2);
    assert(strcmp(syms[0].name, "first") == 0 && syms[0].depth == 0);
    assert(strcmp(syms[1].name, "second") == 0 && syms[1].depth == 0);

    wsap_syntax_destroy(syn);
}

static void test_lua_comments_and_strings_do_not_corrupt_depth(void)
{
    struct wsap_syntax *syn = wsap_syntax_create(WSAP_LANG_LUA);
    assert(syn != NULL);

    const char *src =
        "local function real_outer()\n"
        "  -- local function fake_line_cmt() end end\n"
        "  local a = \"local function fake_dq() end \\\"end\\\"\"\n"
        "  local b = 'function fake_sq() end \\'end\\''\n"
        "  local c = [[ inline end ]] --[[ inline function fake_inline() end ]]\n"
        "  local d = [[\n"
        "    local function fake_long_str()\n"
        "      end\n"
        "    end\n"
        "  ]]\n"
        "  --[[\n"
        "    local function fake_long_cmt()\n"
        "      end\n"
        "    end\n"
        "  ]]\n"
        "  local e = [=[\n"
        "    ]]\n"
        "    local function fake_eq_str()\n"
        "      end\n"
        "    end\n"
        "  ]=]\n"
        "  --[=[\n"
        "    ]]\n"
        "    function fake_eq_cmt()\n"
        "    end\n"
        "  ]=] local function after_long_cmt()\n"
        "    return a .. b .. c .. d .. e\n"
        "  end\n"
        "  return after_long_cmt()\n"
        "end\n"
        "local function real_sibling()\n"
        "  return 0\n"
        "end\n";

    assert(wsap_syntax_parse(syn, src, strlen(src)));
    struct wsap_symbol syms[32];
    size_t ns = wsap_syntax_symbols(syn, syms, 32);
    assert(ns == 3);
    assert(strcmp(syms[0].name, "real_outer") == 0 && syms[0].depth == 0);
    assert(strcmp(syms[1].name, "after_long_cmt") == 0 && syms[1].depth == 1);
    assert(strcmp(syms[2].name, "real_sibling") == 0 && syms[2].depth == 0);
    assert(!has_symbol(syms, ns, "fake_line_cmt"));
    assert(!has_symbol(syms, ns, "fake_dq"));
    assert(!has_symbol(syms, ns, "fake_sq"));
    assert(!has_symbol(syms, ns, "fake_inline"));
    assert(!has_symbol(syms, ns, "fake_long_str"));
    assert(!has_symbol(syms, ns, "fake_long_cmt"));
    assert(!has_symbol(syms, ns, "fake_eq_str"));
    assert(!has_symbol(syms, ns, "fake_eq_cmt"));

    struct wsap_syntax_fold folds[32];
    size_t nf = wsap_syntax_folds(syn, folds, 32);
    assert(nf >= 2);

    wsap_syntax_destroy(syn);
}

static void test_nested_symbols_python_and_brace_languages(void)
{
    struct wsap_syntax *syn = wsap_syntax_create(WSAP_LANG_PYTHON);
    assert(syn != NULL);
    struct wsap_symbol syms[32];
    size_t ns = 0;

    /* Python: 2-space indent, nested methods/functions, multi-line header,
     * if-block not inflating depth, and tab-indented class. */
    const char *py =
        "class Outer:\n"
        "  def method(self):  # trailing comment\n"
        "    if True:\n"
        "      def inner():\n"
        "        return 1\n"
        "    return inner()\n"
        "  async def second_method(\n"
        "    self,\n"
        "    x: int,\n"
        "  ):\n"
        "    def deep():\n"
        "      return x\n"
        "    return deep()\n"
        "\n"
        "if __name__ == '__main__':\n"
        "  def cond_top():\n"
        "    pass\n"
        "\n"
        "class Tabbed:\n"
        "\tdef tab_method(self):\n"
        "\t\treturn 0\n";
    assert(wsap_syntax_parse(syn, py, strlen(py)));
    ns = wsap_syntax_symbols(syn, syms, 32);
    assert(ns == 8);
    assert(strcmp(syms[0].name, "Outer") == 0 && syms[0].depth == 0 &&
           syms[0].kind == WSAP_SYM_CLASS);
    assert(strcmp(syms[1].name, "method") == 0 && syms[1].depth == 1 &&
           syms[1].kind == WSAP_SYM_METHOD);
    assert(strcmp(syms[2].name, "inner") == 0 && syms[2].depth == 2 &&
           syms[2].kind == WSAP_SYM_FUNCTION);
    assert(strcmp(syms[3].name, "second_method") == 0 && syms[3].depth == 1 &&
           syms[3].kind == WSAP_SYM_METHOD);
    assert(strcmp(syms[4].name, "deep") == 0 && syms[4].depth == 2);
    assert(strcmp(syms[5].name, "cond_top") == 0 && syms[5].depth == 0);
    assert(strcmp(syms[6].name, "Tabbed") == 0 && syms[6].depth == 0 &&
           syms[6].kind == WSAP_SYM_CLASS);
    assert(strcmp(syms[7].name, "tab_method") == 0 && syms[7].depth == 1 &&
           syms[7].kind == WSAP_SYM_METHOD);

    const char *bindings =
        "MAX_COUNT = 2\n"
        "seen == 1\n"
        "data = dict(\n"
        "    named_argument=2,\n"
        ")\n"
        "class Post:\n"
        "    expiration: int\n"
        "    max_per_post = 42\n"
        "    def update(self):\n"
        "        local = 1\n"
        "        self.attr = local\n"
        "    label: str = 'test'\n";
    assert(wsap_syntax_parse(syn, bindings, strlen(bindings)));
    ns = wsap_syntax_symbols(syn, syms, 32);
    assert(ns == 7);
    assert(syms[0].kind == WSAP_SYM_CONSTANT && !strcmp(syms[0].name, "MAX_COUNT"));
    assert(syms[1].kind == WSAP_SYM_VARIABLE && !strcmp(syms[1].name, "data"));
    assert(syms[3].kind == WSAP_SYM_VARIABLE && !strcmp(syms[3].name, "expiration"));
    assert(!strcmp(syms[4].name, "max_per_post") && syms[4].depth == 1);
    assert(syms[4].start_line == 7 && syms[4].start_col == 4);
    assert(!strcmp(syms[6].name, "label") && syms[6].depth == 1);
    assert(!has_symbol(syms, ns, "local") && !has_symbol(syms, ns, "named_argument"));

    /* TypeScript: class methods, nested function inside if, backtick braces. */
    wsap_syntax_set_lang(syn, WSAP_LANG_TS);
    const char *ts =
        "export class Service {\n"
        "  constructor() {\n"
        "  }\n"
        "  async run(x: number): Promise<number> {\n"
        "    const tpl = `{ fake } /* { */`;\n"
        "    if (x > 0) {\n"
        "      function helper() {\n"
        "        return 1;\n"
        "      }\n"
        "      return helper();\n"
        "    }\n"
        "    return 0;\n"
        "  }\n"
        "}\n"
        "export function main() {\n"
        "  return new Service();\n"
        "}\n";
    assert(wsap_syntax_parse(syn, ts, strlen(ts)));
    ns = wsap_syntax_symbols(syn, syms, 32);
    assert(ns == 5);
    assert(strcmp(syms[0].name, "Service") == 0 && syms[0].depth == 0 &&
           syms[0].kind == WSAP_SYM_CLASS);
    assert(strcmp(syms[1].name, "constructor") == 0 && syms[1].depth == 1 &&
           syms[1].kind == WSAP_SYM_METHOD);
    assert(strcmp(syms[2].name, "run") == 0 && syms[2].depth == 1 &&
           syms[2].kind == WSAP_SYM_METHOD);
    assert(strcmp(syms[3].name, "helper") == 0 && syms[3].depth == 2 &&
           syms[3].kind == WSAP_SYM_FUNCTION);
    assert(strcmp(syms[4].name, "main") == 0 && syms[4].depth == 0 &&
           syms[4].kind == WSAP_SYM_FUNCTION);

    /* Rust: lifetimes, char literals with '{', block comments with '{',
     * nested mod/struct/trait/fn. */
    wsap_syntax_set_lang(syn, WSAP_LANG_RUST);
    const char *rs =
        "pub mod outer {\n"
        "    pub struct S {\n"
        "        x: i32,\n"
        "    }\n"
        "    pub trait T {\n"
        "        fn req(&self);\n"
        "        fn def(&self) {\n"
        "        }\n"
        "    }\n"
        "    pub fn run<'a>(s: &'a str) {\n"
        "        /* { */ let c = '{';\n"
        "        if true {\n"
        "            fn inner() {\n"
        "            }\n"
        "        }\n"
        "    }\n"
        "}\n"
        "pub fn top() {\n"
        "}\n";
    assert(wsap_syntax_parse(syn, rs, strlen(rs)));
    ns = wsap_syntax_symbols(syn, syms, 32);
    assert(ns == 8);
    assert(strcmp(syms[0].name, "outer") == 0 && syms[0].depth == 0);
    assert(strcmp(syms[1].name, "S") == 0 && syms[1].depth == 1);
    assert(strcmp(syms[2].name, "T") == 0 && syms[2].depth == 1);
    assert(strcmp(syms[3].name, "req") == 0 && syms[3].depth == 2);
    assert(strcmp(syms[4].name, "def") == 0 && syms[4].depth == 2);
    assert(strcmp(syms[5].name, "run") == 0 && syms[5].depth == 1);
    assert(strcmp(syms[6].name, "inner") == 0 && syms[6].depth == 2);
    assert(strcmp(syms[7].name, "top") == 0 && syms[7].depth == 0);

    /* C++: namespace -> class -> constructor/method + namespace function. */
    wsap_syntax_set_lang(syn, WSAP_LANG_CPP);
    const char *cpp =
        "namespace app {\n"
        "class Widget {\n"
        "public:\n"
        "    Widget() {\n"
        "    }\n"
        "    void draw() const {\n"
        "        if (true) {\n"
        "        }\n"
        "    }\n"
        "};\n"
        "void init() {\n"
        "}\n"
        "}\n"
        "int main() {\n"
        "    return 0;\n"
        "}\n";
    assert(wsap_syntax_parse(syn, cpp, strlen(cpp)));
    ns = wsap_syntax_symbols(syn, syms, 32);
    assert(ns == 6);
    assert(strcmp(syms[0].name, "app") == 0 && syms[0].depth == 0);
    assert(strcmp(syms[1].name, "Widget") == 0 && syms[1].depth == 1);
    assert(strcmp(syms[2].name, "Widget") == 0 && syms[2].depth == 2 &&
           syms[2].kind == WSAP_SYM_METHOD);
    assert(strcmp(syms[3].name, "draw") == 0 && syms[3].depth == 2 &&
           syms[3].kind == WSAP_SYM_METHOD);
    assert(strcmp(syms[4].name, "init") == 0 && syms[4].depth == 1 &&
           syms[4].kind == WSAP_SYM_FUNCTION);
    assert(strcmp(syms[5].name, "main") == 0 && syms[5].depth == 0);

    /* C: struct pointer return type and local struct vars must not emit bogus
     * struct symbols; nested struct definition inside function gets depth 1. */
    wsap_syntax_set_lang(syn, WSAP_LANG_C);
    const char *c_src =
        "struct Pair {\n"
        "    int a;\n"
        "};\n"
        "struct Pair *make_pair(int x)\n"
        "{\n"
        "    struct Local {\n"
        "        int v;\n"
        "    };\n"
        "    struct Pair tmp;\n"
        "    (void)tmp;\n"
        "    return 0;\n"
        "}\n";
    assert(wsap_syntax_parse(syn, c_src, strlen(c_src)));
    ns = wsap_syntax_symbols(syn, syms, 32);
    assert(ns == 3);
    assert(strcmp(syms[0].name, "Pair") == 0 && syms[0].depth == 0 &&
           syms[0].kind == WSAP_SYM_STRUCT);
    assert(strcmp(syms[1].name, "make_pair") == 0 && syms[1].depth == 0 &&
           syms[1].kind == WSAP_SYM_FUNCTION);
    assert(strcmp(syms[2].name, "Local") == 0 && syms[2].depth == 1 &&
           syms[2].kind == WSAP_SYM_STRUCT);

    /* Go: struct type, receiver method, raw backtick brace string, and main. */
    wsap_syntax_set_lang(syn, WSAP_LANG_GO);
    const char *go =
        "type Server struct {\n"
        "    port int\n"
        "}\n"
        "func (s *Server) Start() {\n"
        "    raw := `{\\`\n"
        "    _ = raw\n"
        "}\n"
        "func main() {\n"
        "}\n";
    assert(wsap_syntax_parse(syn, go, strlen(go)));
    ns = wsap_syntax_symbols(syn, syms, 32);
    assert(ns == 3);
    assert(strcmp(syms[0].name, "Server") == 0 && syms[0].depth == 0 &&
           syms[0].kind == WSAP_SYM_STRUCT);
    assert(strcmp(syms[1].name, "Start") == 0 && syms[1].depth == 0 &&
           syms[1].kind == WSAP_SYM_METHOD);
    assert(strcmp(syms[2].name, "main") == 0 && syms[2].depth == 0 &&
           syms[2].kind == WSAP_SYM_FUNCTION);

    /* Zig: struct with nested method and top-level main. */
    wsap_syntax_set_lang(syn, WSAP_LANG_ZIG);
    const char *zig =
        "pub const Point = struct {\n"
        "    x: i32,\n"
        "    pub fn init(x: i32) Point {\n"
        "        return .{ .x = x };\n"
        "    }\n"
        "};\n"
        "pub fn main() void {\n"
        "}\n";
    assert(wsap_syntax_parse(syn, zig, strlen(zig)));
    ns = wsap_syntax_symbols(syn, syms, 32);
    assert(ns == 3);
    assert(strcmp(syms[0].name, "Point") == 0 && syms[0].depth == 0 &&
           syms[0].kind == WSAP_SYM_STRUCT);
    assert(strcmp(syms[1].name, "init") == 0 && syms[1].depth == 1 &&
           syms[1].kind == WSAP_SYM_METHOD);
    assert(strcmp(syms[2].name, "main") == 0 && syms[2].depth == 0 &&
           syms[2].kind == WSAP_SYM_FUNCTION);

    wsap_syntax_destroy(syn);
}

static uint32_t next_random(uint32_t *state)
{
    *state = *state * 1664525u + 1013904223u;
    return *state >> 8;
}

/* The view needs only multiline symbols. Compare the overlapping entries
 * in both queries with their names, positions, depths, and order in the file. */
static void check_outline_slice(struct wsap_syntax *syn, struct wsap_syntax *fresh,
                                uint32_t first, uint32_t after, bool view)
{
    struct wsap_syntax_outline all = wsap_syntax_outline_for_lines(syn, 0, UINT32_MAX);
    struct wsap_syntax_outline part = view ? wsap_syntax_view_outline(fresh, first, after)
                                           : wsap_syntax_outline_for_lines(fresh, first, after);
    size_t j = 0;
    for (size_t i = 0; i < all.fold_count; ++i) {
        const struct wsap_syntax_fold *a = &all.folds[i];
        if (a->end_line < first || a->start_line >= after) continue;
        while (j < part.fold_count && (part.folds[j].end_line < first ||
                                       part.folds[j].start_line >= after)) ++j;
        assert(j < part.fold_count);
        const struct wsap_syntax_fold *b = &part.folds[j++];
        assert(a->start_line == b->start_line && a->end_line == b->end_line &&
               a->depth == b->depth && a->kind == b->kind);
    }
    j = 0;
    for (size_t i = 0; i < all.symbol_count; ++i) {
        const struct wsap_symbol *a = &all.symbols[i];
        if (a->end_line < first || a->start_line >= after) continue;
        if (view && a->start_line == a->end_line) continue;
        while (j < part.symbol_count && (part.symbols[j].end_line < first ||
                                         part.symbols[j].start_line >= after ||
                                         (view && part.symbols[j].start_line ==
                                                  part.symbols[j].end_line))) ++j;
        assert(j < part.symbol_count);
        const struct wsap_symbol *b = &part.symbols[j++];
        assert(!strcmp(a->name, b->name) && a->kind == b->kind &&
               a->start_line == b->start_line && a->end_line == b->end_line &&
               a->start_col == b->start_col && a->depth == b->depth);
    }
}

static void test_view_outline(void)
{
    const char *src =
        "int small(void) { return 1; }\n"
        "int larger(int x) {\n"
        "    if (x) {\n"
        "        return small();\n"
        "    }\n"
        "    return 0;\n"
        "}\n";
    struct wsap_syntax *view = wsap_syntax_create(WSAP_LANG_C);
    struct wsap_syntax *full = wsap_syntax_create(WSAP_LANG_C);
    assert(view && full);
    assert(wsap_syntax_parse(view, src, strlen(src)));
    assert(wsap_syntax_parse(full, src, strlen(src)));
    check_outline_slice(full, view, 3, 4, true);
    check_outline_slice(full, view, 0, UINT32_MAX, true);
    /* A gutter query covering the entire file must leave the one-line
     * function available to navigation commands. */
    check_outline_slice(full, view, 0, UINT32_MAX, false);
    wsap_syntax_destroy(full);
    wsap_syntax_destroy(view);
}

/* Requires the results of syn, which saw every edit, to equal those of a new
 * engine that sees only text. */
static void check_same_as_new_parse(struct wsap_syntax *syn, enum wsap_lang lang,
                                    const char *text, size_t len,
                                    bool structure)
{
    struct wsap_syntax *fresh = wsap_syntax_create(lang);
    assert(fresh && wsap_syntax_parse(fresh, text, len));
    uint32_t line = 0;
    for (size_t at = 0; at <= len; line++) {
        const char *nl = memchr(text + at, '\n', len - at);
        size_t end = nl ? (size_t)(nl - text) : len;
        struct wsap_tok a[256], b[256];
        size_t na = wsap_syntax_tokens_for_line(syn, line, (uint32_t)at,
                                                (uint32_t)(end - at), text + at,
                                                a, 256);
        size_t nb = wsap_syntax_tokens_for_line(fresh, line, (uint32_t)at,
                                                (uint32_t)(end - at), text + at,
                                                b, 256);
        assert(na == nb);
        for (size_t i = 0; i < na; i++) {
            assert(a[i].start == b[i].start && a[i].len == b[i].len &&
                   a[i].kind == b[i].kind);
        }
        at = end + 1;
    }
    if (structure) {
        assert(!wsap_syntax_outline_for_lines(fresh, line, line).fold_count);
        check_outline_slice(syn, fresh, line / 2, line / 2 + 1, true);
        check_outline_slice(syn, fresh, line / 2, line / 2 + 1, false);
        check_outline_slice(syn, fresh, line / 3, line - line / 4, false);
        static struct wsap_syntax_fold fa[4096], fb[4096];
        size_t nf = wsap_syntax_folds(syn, fa, 4096);
        assert(nf == wsap_syntax_folds(fresh, fb, 4096) && nf <= 4096);
        for (size_t i = 0; i < nf; i++) {
            assert(fa[i].start_line == fb[i].start_line &&
                   fa[i].end_line == fb[i].end_line &&
                   fa[i].depth == fb[i].depth && fa[i].kind == fb[i].kind);
        }
        static struct wsap_symbol sa[4096], sb[4096];
        size_t ns = wsap_syntax_symbols(syn, sa, 4096);
        assert(ns == wsap_syntax_symbols(fresh, sb, 4096) && ns <= 4096);
        for (size_t i = 0; i < ns; i++) {
            assert(!strcmp(sa[i].name, sb[i].name) && sa[i].kind == sb[i].kind &&
                   sa[i].start_line == sb[i].start_line &&
                   sa[i].end_line == sb[i].end_line &&
                   sa[i].start_col == sb[i].start_col &&
                   sa[i].depth == sb[i].depth);
        }
    }
    wsap_syntax_destroy(fresh);
}

/* Inserts valid snippets at line starts. After a syntax error, tree-sitter can
 * recover differently in a reparse than in a new parse, so its languages get no
 * random text. */
static size_t insert_snippet(struct editor_text *pieces, char *text, size_t len,
                             enum wsap_lang lang, uint32_t *rng)
{
    static const char *const c[] = {
        "int f(void) {\n    return 0;\n}\n", "struct S {\n    int a;\n};\n",
        "/* c\n \xc3\xa9 */\n", "#define K 1\n\n",
    };
    static const char *const lua[] = {
        "function h()\n    print(1)\nend\n", "--[[ c\n \xc3\xa9 ]]\n",
        "local a = { 1,\n 2 }\n", "\n",
    };
    static const char *const text_lines[] = {
        "# Title\n\ntext\n\n", "\xc3\xa9 text\n\n", "text\n\n", "\n",
    };
    const char *const *from = lang == WSAP_LANG_C     ? c
                              : lang == WSAP_LANG_LUA ? lua
                                                      : text_lines;
    const char *snippet = from[next_random(rng) % 4u];
    size_t at = next_random(rng) % (len + 1);
    if (lang == WSAP_LANG_C || lang == WSAP_LANG_LUA) {
        at = at < len / 2 ? 0 : len;
    }
    while (at > 0 && at < len && text[at - 1] != '\n') {
        at--;
    }
    assert(editor_text_insert(pieces, at, snippet, strlen(snippet)));
    memmove(text + at + strlen(snippet), text + at, len - at);
    memcpy(text + at, snippet, strlen(snippet));
    return len + strlen(snippet);
}

/* Replaces random parts of text with pieces that open and close every kind of
 * multi-line token. */
static size_t edit_at_random(struct editor_text *buffer, char *text,
                             size_t len, uint32_t *rng)
{
    static const char *const pieces[] = {
        "/*", "*/", "\"\"\"", "'''", "`", "<!--", "-->", "--[[", "]]", "[==[",
        "]==]", "\n", "\r\n", "\n\n", "{", "}", "}\n", "\"", "'", "//", "#", "--",
        "\\", "\xc3\xa9", "\xc3\xa8", "\xe2\x82\xac", " ", "    ", "x", "12",
        "int f(void) {\n    return 0;\n}\n", "def g(a):\n    pass\n",
        "function h()\n    return 1\nend\n", "struct S {\n    int a;\n};\n",
        "# Title\n\ntext\n", "```\ncode\n```\n", "a = [1, 2]\n", "/* c\n c */\n",
    };
    enum { PIECES = sizeof(pieces) / sizeof(pieces[0]) };
    uint32_t action = next_random(rng) % 10u;
    size_t at = next_random(rng) % (len + 1);
    size_t cut = 0;
    if (action < 4u) {
        cut = next_random(rng) % (len > 3000 ? 600u : 12u);
        if (cut > len - at) {
            cut = len - at;
        }
    }
    char add[512];
    size_t add_len = 0;
    for (uint32_t n = action == 9u ? 8u : action ? 1u : 0u; n > 0; n--) {
        const char *p = pieces[next_random(rng) % PIECES];
        memcpy(add + add_len, p, strlen(p));
        add_len += strlen(p);
    }
    assert(editor_text_replace(buffer, at, cut, add_len ? add : "", add_len));
    memmove(text + at + add_len, text + at + cut, len - at - cut);
    if (add_len) {
        memcpy(text + at, add, add_len);
    }
    return len - cut + add_len;
}

static void test_edits_match_new_parse(void)
{
    enum { STEPS = 200 };
    static char text[STEPS * 512];
    for (int l = 0; l < WSAP_LANG_COUNT; l++) {
        enum wsap_lang lang = (enum wsap_lang)l;
        bool grammar = lang == WSAP_LANG_C || lang == WSAP_LANG_LUA ||
                       lang == WSAP_LANG_MARKDOWN || lang == WSAP_LANG_QUERY ||
                       lang == WSAP_LANG_VIMDOC;
        uint32_t rng = 7u + (uint32_t)l;
        struct wsap_syntax *syn = wsap_syntax_create(lang);
        struct wsap_syntax *live = wsap_syntax_create(lang);
        struct editor_text *pieces = editor_text_create();
        assert(syn && live && pieces);
        wsap_syntax_bind(live, pieces);
        size_t len = 0;
        for (int step = 0; step < STEPS; step++) {
            char *accent = memchr(text, '\xc3', len);
            if (accent && step % 4 == 0) {
                /* The change starts inside a character. */
                accent[1] ^= '\x01';
                assert(editor_text_replace(pieces, (size_t)(accent - text) + 1, 1,
                                           accent + 1, 1));
            } else if (grammar) {
                len = insert_snippet(pieces, text, len, lang, &rng);
            } else {
                len = edit_at_random(pieces, text, len, &rng);
            }
            assert(wsap_syntax_parse(syn, text, len));
            check_same_as_new_parse(syn, lang, text, len, step % 3 == 0);
            /* Skip occasional queries to cover multiple edits between paints. */
            if (step % 17)
                check_same_as_new_parse(live, lang, text, len, step % 3 == 0);
        }
        /* A language change must drop the state of the other language. */
        enum wsap_lang other = (enum wsap_lang)((l + 5) % WSAP_LANG_COUNT);
        wsap_syntax_set_lang(live, other);
        check_same_as_new_parse(live, other, text, len, true);
        wsap_syntax_destroy(live);
        editor_text_destroy(pieces);
        wsap_syntax_set_lang(syn, other);
        assert(wsap_syntax_folds(syn, NULL, 0) == 0);
        assert(wsap_syntax_parse(syn, text, len));
        check_same_as_new_parse(syn, other, text, len, true);
        wsap_syntax_destroy(syn);
    }
}

static void check_c_document(struct wsap_syntax *syn, const struct editor_text *text)
{
    size_t len;
    char *copy = editor_text_dup(text, &len);
    assert(copy);
    check_same_as_new_parse(syn, WSAP_LANG_C, copy, len, true);
    free(copy);
}

static void check_comment_line(struct wsap_syntax *syn, const struct editor_text *text,
                               uint32_t line, bool comment)
{
    struct editor_line info;
    struct wsap_tok tokens[32];
    char bytes[80];
    assert(editor_text_line(text, line, &info) && info.length <= sizeof(bytes));
    assert(editor_text_copy(text, info.start, info.length, bytes) == info.length);
    size_t n = wsap_syntax_tokens_for_line(syn, line, (uint32_t)info.start,
                                          (uint32_t)info.length, bytes, tokens, 32);
    assert(n && has_tok_kind(tokens, n, WSAP_TOK_COMMENT) == comment);
}

static void test_lexer_prefix(void)
{
    const char *src = "int a;\n/*\nint b;\nint c;\n*/\nint d;\n";
    struct wsap_syntax *syn = wsap_syntax_create(WSAP_LANG_CPP);
    struct editor_text *text = editor_text_create();
    assert(syn && text && editor_text_set(text, src, strlen(src)));
    wsap_syntax_enable_interactive(syn);
    wsap_syntax_bind(syn, text);
    check_comment_line(syn, text, 2, true);
    /* Shift the cached prefix, then change the state of lines beyond it. */
    assert(editor_text_insert(text, 0, "\n", 1));
    check_comment_line(syn, text, 3, true);
    assert(editor_text_delete(text, 8, 2));
    check_comment_line(syn, text, 4, false);
    assert(editor_text_insert(text, 8, "/*", 2));
    check_comment_line(syn, text, 4, true);
    check_comment_line(syn, text, 6, false);
    wsap_syntax_clear_cache(syn);
    check_comment_line(syn, text, 3, true);
    wsap_syntax_destroy(syn);
    editor_text_destroy(text);
}

static void test_interactive_recovery(void)
{
    struct wsap_syntax *syn = wsap_syntax_create(WSAP_LANG_C);
    struct editor_text *text = editor_text_create();
    struct wsap_syntax_change ch;
    assert(syn && text && !wsap_syntax_pending(NULL) && !wsap_syntax_resume(NULL));
    wsap_syntax_enable_interactive(syn);
    wsap_syntax_bind(syn, text);
    const char line[] = "int f(int a) { return a; }\n";
    for (int i = 0; i < 1000; ++i)
        assert(editor_text_insert(text, editor_text_length(text), line, sizeof(line) - 1));
    check_c_document(syn, text);
    assert(!wsap_syntax_pending(syn) && !wsap_syntax_resume(syn));
    uint64_t rev = editor_text_revision(text);
    assert(editor_text_insert(text, 0, "\n", 1));
    bool incremental = wsap_syntax_changed_lines(syn, rev, &ch);
#if defined(WSAP_HAS_TS_PROGRESS) && defined(WSAP_HAS_TS_C)
    assert(!incremental && wsap_syntax_pending(syn));
    assert(!wsap_syntax_resume(syn));

    /* Change text before the snapshot can be adopted. The fallback lexer
     * has to find a comment that starts outside the requested rows. */
    rev = editor_text_revision(text);
    assert(editor_text_insert(text, 0, "/*", 2));
    assert(!wsap_syntax_resume(syn));
    assert(wsap_syntax_changed_lines(syn, rev, &ch));
    check_comment_line(syn, text, 51, true);
    rev = editor_text_revision(text);
    struct editor_line info;
    assert(editor_text_line(text, 51, &info));
    assert(editor_text_insert(text, info.start, "*/\n", 3));
    assert(wsap_syntax_changed_lines(syn, rev, &ch));
    check_comment_line(syn, text, 52, false);
    bool restored = false;
    for (int i = 0; !restored && i < 5000; ++i) {
        restored = wsap_syntax_resume(syn);
        if (!restored) nanosleep(&(struct timespec){.tv_nsec = 1000000}, NULL);
    }
    assert(restored && !wsap_syntax_pending(syn) && !wsap_syntax_resume(syn));
    assert(!wsap_syntax_changed_lines(syn, rev, &ch));
#else
    (void)incremental;
    assert(!wsap_syntax_pending(syn));
#endif
    check_c_document(syn, text);

    /* Dropping an inactive tab's cache can race a worker finishing. */
    rev = editor_text_revision(text);
    assert(editor_text_insert(text, 0, "{", 1));
    wsap_syntax_changed_lines(syn, rev, &ch);
    wsap_syntax_resume(syn);
    wsap_syntax_clear_cache(syn);
    assert(!wsap_syntax_pending(syn) && wsap_syntax_cache_size(syn) == 0);
    check_c_document(syn, text);
    rev = editor_text_revision(text);
    assert(editor_text_insert(text, 0, "\n", 1));
    wsap_syntax_changed_lines(syn, rev, &ch);
    wsap_syntax_resume(syn);
    wsap_syntax_set_lang(syn, WSAP_LANG_PLAIN);
    assert(!wsap_syntax_pending(syn) && !wsap_syntax_resume(syn));
    wsap_syntax_destroy(syn);
    editor_text_destroy(text);
}

static void test_cache_rebuild(void)
{
    const char *src = "int f(void) {\n  return 42;\n}\n";
    struct wsap_syntax *syn = wsap_syntax_create(WSAP_LANG_C);
    struct editor_text *text = editor_text_create();
    assert(syn && text && editor_text_set(text, src, strlen(src)));
    assert(wsap_syntax_parse(syn, src, strlen(src)));
    for (unsigned pass = 0; pass < 2; ++pass) {
        if (pass) wsap_syntax_bind(syn, text);
        check_same_as_new_parse(syn, WSAP_LANG_C, src, strlen(src), true);
        assert(wsap_syntax_cache_size(syn));
        wsap_syntax_clear_cache(syn);
        assert(!wsap_syntax_cache_size(syn));
        check_same_as_new_parse(syn, WSAP_LANG_C, src, strlen(src), true);
    }
    wsap_syntax_clear_cache(syn);
    assert(editor_text_insert(text, 0, "// note\n", 8));
    check_c_document(syn, text);
    wsap_syntax_destroy(syn);
    editor_text_destroy(text);
}

static void test_content_edits(void)
{
    const char *src = "/* Comment */ int f(void) {\n"
                      "   const char *s = \"hello world\"; // Comment\n"
                      "   return 0;\n}\n";
    struct wsap_syntax *syn = wsap_syntax_create(WSAP_LANG_C);
    struct editor_text *text = editor_text_create();
    assert(syn && text && editor_text_set(text, src, strlen(src)));
    wsap_syntax_bind(syn, text);
    check_same_as_new_parse(syn, WSAP_LANG_C, src, strlen(src), true);
    const char *words[] = { "Comment", "hello", "world", "// Comment" };
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i) {
        size_t at = (size_t)(strstr(src, words[i]) - src) + strlen(words[i]) - 2;
        const char *edits[] = { "word", "hello", "*/ /*", "\\n", "\n", "x" };
        size_t removed = 0;
        for (size_t j = 0; j < sizeof(edits) / sizeof(edits[0]); ++j) {
            assert(editor_text_replace(text, at, removed, edits[j], strlen(edits[j])));
            removed = strlen(edits[j]);
            check_c_document(syn, text);
        }
        assert(editor_text_delete(text, at, removed));
        check_same_as_new_parse(syn, WSAP_LANG_C, src, strlen(src), true);
    }
    wsap_syntax_destroy(syn);
    editor_text_destroy(text);
}

static void test_local_function_edits(void)
{
    const char *src = "  int compute(int value) {\n"
                      "    /* local name */\n"
                      "    int x = tRue;\n"
                      "    return value + x;\n"
                      "}\n";
    struct wsap_syntax *syn = wsap_syntax_create(WSAP_LANG_C);
    struct editor_text *text = editor_text_create();
    assert(syn && text);
    for (int i = 0; i < 128; ++i)
        assert(editor_text_insert(text, editor_text_length(text), src, strlen(src)));
    wsap_syntax_bind(syn, text);
    assert(wsap_syntax_symbols(syn, NULL, 0) == 128);
    const char *words[] = {"compute", "value", "return value", "tRue"};
    size_t offsets[] = {3, 5, 9, 1};
    const char *edits[] = {"extra", "_", "r", "Z9"};
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i) {
        size_t at = 63 * strlen(src) + (size_t)(strstr(src, words[i]) - src) + offsets[i];
        size_t old = i == 3 ? 1 : 0;
        for (size_t j = 0; j <= sizeof(edits) / sizeof(edits[0]); ++j) {
            const char *next = j == sizeof(edits) / sizeof(edits[0]) ? (i == 3 ? "R" : "") : edits[j];
            assert(editor_text_replace(text, at, old, next, strlen(next)));
            old = strlen(next);
            check_c_document(syn, text);
        }
    }
    /* Switch functions, shift a comment, and revisit the first line.
     * Its origin is two columns into the document. */
    const char *sites[] = {"compute", "compute", "local", "compute", "return value", "value"};
    const size_t functions[] = {63, 64, 64, 64, 64, 64};
    for (size_t i = 0; i < sizeof(sites) / sizeof(sites[0]); ++i) {
        size_t at = functions[i] * strlen(src) + (size_t)(strstr(src, sites[i]) - src) +
                    strlen(sites[i]) - 1;
        assert(editor_text_insert(text, at, "added", 5));
        check_c_document(syn, text);
        if (i == 4) wsap_syntax_clear_cache(syn);
        assert(editor_text_delete(text, at, 5));
        check_c_document(syn, text);
    }
    wsap_syntax_destroy(syn);
    editor_text_destroy(text);
}

static void test_local_statement_edits(void)
{
    const char *prefix = "#include <stdio.h>\n";
    const char *suffix = "\n#include <stdint.h>\nint previous;\nint total = 5;\nint next;\n";
    struct wsap_syntax *syn = wsap_syntax_create(WSAP_LANG_C);
    struct editor_text *text = editor_text_create();
    assert(syn && text);
    assert(editor_text_set(text, prefix, strlen(prefix)));
    assert(editor_text_insert(text, strlen(prefix), suffix, strlen(suffix)));
    for (int i = 0; i < 256; ++i) {
        const char *fn = "int compute(int x) { return x; }\n";
        assert(editor_text_insert(text, editor_text_length(text), fn, strlen(fn)));
    }
    wsap_syntax_bind(syn, text);
    assert(wsap_syntax_symbols(syn, NULL, 0) == 256);
    const char *words[] = { "t", "tru", "true", "trues", "t", "typedef", "type", "t", "t;" };
    for (int pass = 0; pass < 2; ++pass) {
        size_t at = strlen(prefix) + 1;
        if (pass) at += 2 + (size_t)(strstr(suffix, "total") - suffix);
        size_t remove = pass ? 4 : 0;
        if (!pass) assert(editor_text_insert(text, at - 1, "t", 1));
        for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); ++i) {
            const char *next = words[i] + 1;
            assert(editor_text_replace(text, at, remove, next, strlen(next)));
            remove = strlen(next);
            check_c_document(syn, text);
        }
    }
    wsap_syntax_destroy(syn);
    editor_text_destroy(text);
}

/* Exercise the same edit in a declaration, a function body, and a
 * statement that still lacks a semicolon. Keep the first letter in place
 * so an edit can change an identifier into a keyword or a literal. */
static void test_c_name_boundaries(void)
{
    const char *src = "#include <stdio.h>\n"
                      "total\n"
                      "#include <stdint.h>\n"
                      "int value;\n"
                      "int fn(void) { return value; }\n";
    const char *sites[] = {"total", "value;", "value; }"};
    const char *names[] = {"typed", "time", "true", "trueValue", "typedef", "typo",
                           "volatile", "value", "void", "var", "value", "VALUE",
                           "false", "float", "flag", "file", "NULL", "None",
                           "int", "index", "int64_t", "index", "extra_name", "extra",
                           "extravagantlyLongIdentifier", "enum", "example",
                           "unsignedLongIdentifier", "unsigned", "user",
                           "continuingToType", "constexpr", "context"};
    for (size_t i = 0; i < sizeof(sites) / sizeof(*sites); ++i) {
        struct wsap_syntax *syn = wsap_syntax_create(WSAP_LANG_C);
        struct editor_text *text = editor_text_create();
        assert(syn && text && editor_text_set(text, src, strlen(src)));
        wsap_syntax_bind(syn, text);
        check_c_document(syn, text);
        size_t at = (size_t)(strstr(src, sites[i]) - src);
        const char *prev = i ? "value" : "total";
        for (size_t j = 0; j < sizeof(names) / sizeof(*names); ++j) {
            const char *name = names[j];
            size_t keep = name[0] == prev[0];
            assert(editor_text_replace(text, at + keep, strlen(prev) - keep,
                                       name + keep, strlen(name) - keep));
            check_c_document(syn, text);
            prev = name;
        }
        wsap_syntax_destroy(syn);
        editor_text_destroy(text);
    }
}

static void test_adjacent_edits(void)
{
    struct wsap_syntax *syn = wsap_syntax_create(WSAP_LANG_C);
    struct editor_text *text = editor_text_create();
    const char *src = "int abc;\nint y;\nint z;\n";
    assert(syn && text && editor_text_set(text, src, strlen(src)));
    wsap_syntax_bind(syn, text);
    check_same_as_new_parse(syn, WSAP_LANG_C, src, strlen(src), true);
    for (unsigned batch = 0; batch < 6; ++batch) {
        uint64_t revision = editor_text_revision(text);
        struct wsap_syntax_change change;
        for (unsigned i = 0; i < 32; ++i) {
            switch (batch) {
            case 0: assert(editor_text_insert(text, 4 + i, "q", 1)); break;
            case 1: assert(editor_text_delete(text, 4 + 31 - i, 1)); break;
            case 2: assert(editor_text_insert(text, 4 + i * 2, "é", 2)); break;
            case 3: assert(editor_text_delete(text, 4, 2)); break;
            case 4: assert(editor_text_insert(text, 4 + i, "x", 1)); break;
            case 5: assert(editor_text_replace(text, 4 + i * 2, 1, "q_", 2)); break;
            }
        }
        assert(wsap_syntax_changed_lines(syn, revision, &change));
        assert(change.first == 0 && change.new_after >= 1);
        check_c_document(syn, text);
    }
    wsap_syntax_destroy(syn);
    editor_text_destroy(text);
}

static void test_changes_between_frames(void)
{
    const char src[] = "int a;\nint b;\nint c;\n";
    struct editor_text *text = editor_text_create();
    struct wsap_syntax *syn = wsap_syntax_create(WSAP_LANG_C);
    assert(syn && text && editor_text_set(text, src, sizeof(src) - 1));
    wsap_syntax_bind(syn, text);
    struct wsap_syntax_change change;
    uint64_t first = editor_text_revision(text);
    assert(!wsap_syntax_changed_lines(syn, first, &change));
    for (unsigned i = 0; i < 24; ++i) {
        uint64_t rev = editor_text_revision(text);
        assert(editor_text_insert(text, 5 + i, "x", 1));
        assert(wsap_syntax_changed_lines(syn, rev, &change));
        assert(change.first == 0 && change.old_after == 1 && change.new_after == 1);
    }
    uint64_t last = editor_text_revision(text);
    for (uint64_t rev = first; rev < last; ++rev) {
        assert(wsap_syntax_changed_lines(syn, rev, &change));
        assert(change.first == 0 && change.old_after == 1 && change.new_after == 1);
    }
    assert(!wsap_syntax_changed_lines(syn, last, &change));
    assert(!wsap_syntax_changed_lines(syn, last + 1, &change));
    size_t second = strlen("int a;\nint b") + 24;
    assert(editor_text_insert(text, second, "y", 1));
    assert(wsap_syntax_changed_lines(syn, last, &change));
    assert(change.first == 1 && change.old_after == 2 && change.new_after == 2);
    assert(!wsap_syntax_changed_lines(syn, first, &change));

    uint64_t before = editor_text_revision(text);
    assert(editor_text_insert(text, second + 1, "y", 1));
    assert(editor_text_insert(text, second + 2, "y", 1));
    assert(wsap_syntax_changed_lines(syn, before, &change));
    assert(!wsap_syntax_changed_lines(syn, before + 1, &change));
    wsap_syntax_set_lang(syn, WSAP_LANG_PLAIN);
    assert(!wsap_syntax_changed_lines(syn, before, &change));
    wsap_syntax_destroy(syn);
    editor_text_destroy(text);
}

static void test_syntax_change_ranges(void)
{
    struct wsap_syntax *syn = wsap_syntax_create(WSAP_LANG_CPP);
    struct editor_text *text = editor_text_create();
    const char *src = "int x;\nint y;\nint z;\n*/\nint a;\n";
    assert(syn && text && editor_text_set(text, src, strlen(src)));
    wsap_syntax_bind(syn, text);
    uint64_t rev = editor_text_revision(text);
    struct wsap_syntax_change change;
    assert(!wsap_syntax_changed_lines(syn, rev, &change));
    assert(editor_text_insert(text, 7, "/*", 2));
    assert(wsap_syntax_changed_lines(syn, rev, &change));
    assert(change.first == 1 && change.new_after == 4);
    rev = editor_text_revision(text);
    assert(editor_text_replace(text, 7, 2, "  ", 2));
    assert(wsap_syntax_changed_lines(syn, rev, &change));
    assert(change.first == 1 && change.new_after == 4);
    rev = editor_text_revision(text);
    assert(editor_text_delete(text, 7, 2));
    assert(wsap_syntax_changed_lines(syn, rev, &change));
    assert(change.first == 1 && change.new_after == 2 && change.old_after == 2);
    rev = editor_text_revision(text);
    assert(editor_text_insert(text, 7, "/*\n", 3));
    assert(wsap_syntax_changed_lines(syn, rev, &change));
    assert(change.first == 1 && change.old_after == 4 && change.new_after == 5);
    rev = editor_text_revision(text);
    assert(editor_text_delete(text, 7, 3));
    assert(wsap_syntax_changed_lines(syn, rev, &change));
    assert(change.first == 1 && change.old_after == 5 && change.new_after == 4);
    assert(editor_text_set(text, src, strlen(src)));
    assert(!wsap_syntax_changed_lines(syn, rev, &change));
    wsap_syntax_set_lang(syn, WSAP_LANG_PLAIN);
    assert(wsap_syntax_folds(syn, NULL, 0) == 0);
    assert(editor_text_insert(text, 7, "{\r\n}\n", 4));
    assert(wsap_syntax_folds(syn, NULL, 0) == 1);
    assert(editor_text_delete(text, 7, 4));
    assert(wsap_syntax_folds(syn, NULL, 0) == 0);
    wsap_syntax_destroy(syn);
    editor_text_destroy(text);
}

int main(void)
{
    test_lang_detect_and_meta();
    test_diff_file_headers_and_changes();
    test_c_parse_folds_symbols_and_ast();
    test_view_outline();
    test_fallback_languages_and_other_ts();
    test_class_instances_are_types();
    test_lua_nested_symbols_and_blocks();
    test_lua_comments_and_strings_do_not_corrupt_depth();
    test_nested_symbols_python_and_brace_languages();
    test_edits_match_new_parse();
    test_cache_rebuild();
    test_lexer_prefix();
    test_interactive_recovery();
    test_content_edits();
    test_local_function_edits();
    test_local_statement_edits();
    test_c_name_boundaries();
    test_adjacent_edits();
    test_syntax_change_ranges();
    test_changes_between_frames();
    printf("editor syntax tests passed\n");
    return 0;
}
