#define _GNU_SOURCE
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "editor/edit.h"

static const struct editor_language c_language = {
    .name = "c",
    .comments = {.line = "//", .block_start = "/*", .block_end = "*/"},
    .quotes = "\"'",
    .indent = "    ",
};

static void test_bracket_match(void)
{
    const char text[] = "f(a[b]c)";
    size_t length = sizeof(text) - 1;
    size_t match = 0;
    assert(editor_bracket_match(text, length, &c_language, 1, &match));
    assert(match == 7);
    assert(editor_bracket_match(text, length, &c_language, 7, &match));
    assert(match == 1);
    assert(editor_bracket_match(text, length, &c_language, 3, &match));
    assert(match == 5);

    /* No pair. */
    assert(!editor_bracket_match("(a", 2, &c_language, 0, &match));
    /* Not a bracket. */
    assert(!editor_bracket_match("abc", 3, &c_language, 1, &match));
    /* The caret is past the end. */
    assert(!editor_bracket_match("(a)", 3, &c_language, 5, &match));
}

/* A bracket inside a quoted string does not pair with one outside it. */
static void test_bracket_match_skips_quotes(void)
{
    const char text[] = "f(\"(\")";
    size_t length = sizeof(text) - 1;
    size_t match = 0;
    assert(editor_bracket_match(text, length, &c_language, 1, &match));
    assert(match == 5);
    assert(editor_bracket_match(text, length, &c_language, 5, &match));
    assert(match == 1);

    /* Escaped quotes and multi-line backward scan with nested pairs. */
    const char multi[] = "a(\n  \"\\\"(\",\n  b(\")\"),\n  c(\")\")\n)";
    size_t mlen = sizeof(multi) - 1;
    assert(editor_bracket_match(multi, mlen, &c_language, 1, &match));
    assert(match == mlen - 1);
    assert(editor_bracket_match(multi, mlen, &c_language, mlen - 1, &match));
    assert(match == 1);

    /* Adjacent pairs on one line backward match the nearest opener. */
    const char adj[] = "()(())";
    assert(editor_bracket_match(adj, 6, &c_language, 5, &match));
    assert(match == 2);
    assert(editor_bracket_match(adj, 6, &c_language, 4, &match));
    assert(match == 3);
    assert(editor_bracket_match(adj, 6, &c_language, 1, &match));
    assert(match == 0);

    /* NUL character must not match as a quote delimiter in auto-close. */
    struct editor_auto_close_result nul_res =
        editor_auto_close("abc", 3, &c_language, 0, '\0');
    assert(nul_res.action == EDITOR_AUTO_CLOSE_NONE);
    assert(!editor_delimiter_pair('(', NULL, NULL));
}

static void test_bracket_kind(void)
{
    assert(editor_bracket_kind('{') == EDITOR_BRACKET_BRACE);
    assert(editor_bracket_kind(']') == EDITOR_BRACKET_SQUARE);
    assert(editor_bracket_kind('x') == EDITOR_BRACKET_NONE);
    assert(editor_bracket_closes(EDITOR_BRACKET_BRACE, '}'));
    assert(!editor_bracket_closes(EDITOR_BRACKET_BRACE, ')'));
    assert(editor_bracket_close(EDITOR_BRACKET_PAREN) == ')');
    assert(editor_bracket_open(EDITOR_BRACKET_SQUARE) == '[');
}

static void test_auto_close_pair(void)
{
    struct editor_auto_close_result result =
        editor_auto_close("", 0, &c_language, 0, '(');
    assert(result.action == EDITOR_AUTO_CLOSE_PAIR);
    assert(result.close == ')');

    /* A closing character that is already at the caret inserts nothing. */
    result = editor_auto_close("()", 2, &c_language, 1, ')');
    assert(result.action == EDITOR_AUTO_CLOSE_SKIP);

    /* A closing character elsewhere stays as typed. */
    result = editor_auto_close("(a)", 3, &c_language, 1, ')');
    assert(result.action == EDITOR_AUTO_CLOSE_NONE);

    /* A quote pairs. */
    result = editor_auto_close("", 0, &c_language, 0, '"');
    assert(result.action == EDITOR_AUTO_CLOSE_PAIR);
    assert(result.close == '"');

    /* A letter does nothing. */
    result = editor_auto_close("x", 1, &c_language, 1, 'a');
    assert(result.action == EDITOR_AUTO_CLOSE_NONE);
}

static const struct editor_language python = {
    .name = "python", .comments.line = "#", .quotes = "\"'", .indent = "  ", .blocks = EDITOR_BLOCKS_PYTHON,
};
static const struct editor_language shell = {
    .name = "shell", .comments.line = "#", .quotes = "\"'`", .indent = "  ", .blocks = EDITOR_BLOCKS_SHELL,
};
static const struct editor_language lua = {
    .name = "lua", .comments.line = "--", .quotes = "\"'", .indent = "  ", .blocks = EDITOR_BLOCKS_LUA,
};

static void test_indent_step(void)
{
    static const struct {
        const struct editor_language *language;
        const char *line;
        enum editor_indent_step step;
    } cases[] = {
        { &c_language, "if (x) {\n", EDITOR_INDENT_MORE },
        { &c_language, "    }", EDITOR_INDENT_KEEP },
        { &c_language, "  f(a, // (", EDITOR_INDENT_KEEP },
        { &c_language, "  f( // a", EDITOR_INDENT_MORE },
        { &c_language, "a <", EDITOR_INDENT_KEEP },
        { &c_language, "x:", EDITOR_INDENT_KEEP },
        { &c_language, "return x;", EDITOR_INDENT_KEEP },
        { &python, "\tif x: # y", EDITOR_INDENT_MORE },
        { &python, "x = '#':\r\n", EDITOR_INDENT_MORE },
        { &python, "  # x:", EDITOR_INDENT_KEEP },
        { &python, "  return", EDITOR_INDENT_LESS },
        { &python, "  raise A(')') # b", EDITOR_INDENT_LESS },
        { &python, "  return '''a", EDITOR_INDENT_KEEP },
        { &python, "  return {", EDITOR_INDENT_MORE },
        { &python, "  returns = 1", EDITOR_INDENT_KEEP },
        { &shell, "for a in b; do", EDITOR_INDENT_MORE },
        { &shell, "for a in", EDITOR_INDENT_KEEP },
        { &shell, "case $# in # a", EDITOR_INDENT_MORE },
        { &shell, "echo do", EDITOR_INDENT_KEEP },
        { &shell, "  a|b)", EDITOR_INDENT_PATTERN },
        { &shell, "  \"$(a)\"", EDITOR_INDENT_KEEP },
        { &shell, "  a ;;", EDITOR_INDENT_LESS },
        { &shell, "  a) b ;;", EDITOR_INDENT_KEEP },
        { &lua, "local a = function(b)", EDITOR_INDENT_MORE },
        { &lua, "function a.b:c()", EDITOR_INDENT_MORE },
        { &lua, "functions(b)", EDITOR_INDENT_KEEP },
        { &lua, "a(function() return b() end)", EDITOR_INDENT_KEEP },
        { NULL, "  f(", EDITOR_INDENT_MORE },
        { NULL, "", EDITOR_INDENT_KEEP },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i)
        assert(editor_indent_step(cases[i].line, strlen(cases[i].line), cases[i].language) == cases[i].step);
    assert(!editor_has_code("  # a", 5, &python) && editor_has_code("  # a", 5, NULL));
}

static void test_block_ends(void)
{
    assert(editor_ends_block("  else: a", 9, &python) && !editor_ends_block("  else: a", 9, &c_language));
    assert(editor_ends_block("end)", 4, &lua) && !editor_ends_block("ends", 4, &lua));
    assert(editor_starts_block("if a: b", 7, "else:", 5, &python));
    assert(!editor_starts_block("with a:", 7, "else:", 5, &python));
    assert(editor_starts_block("a | while b; do", 15, "  done", 6, &shell));
    assert(!editor_starts_block("a() {", 5, "fi", 2, &shell));

    static const struct {
        const struct editor_language *language;
        const char *line;
        size_t caret;
        enum editor_block_word word;
    } cases[] = {
        { &lua, "  en", 4, EDITOR_BLOCK_WORD_PART },
        { &lua, "  end", 5, EDITOR_BLOCK_WORD_DONE },
        { &lua, "  end)", 5, EDITOR_BLOCK_WORD_DONE },
        { &lua, "  end ", 6, EDITOR_BLOCK_WORD_PART },
        { &lua, "  ends", 5, EDITOR_BLOCK_WORD_NONE },
        { &lua, "  elsei", 7, EDITOR_BLOCK_WORD_PART },
        { &lua, "  -- end", 8, EDITOR_BLOCK_WORD_NONE },
        { &python, "  else", 6, EDITOR_BLOCK_WORD_PART },
        { &python, "  elif a:", 9, EDITOR_BLOCK_WORD_DONE },
        { &c_language, "  else", 6, EDITOR_BLOCK_WORD_NONE },
        { &lua, "", 0, EDITOR_BLOCK_WORD_NONE },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i)
        assert(editor_block_word(cases[i].line, strlen(cases[i].line), cases[i].caret, cases[i].language) ==
               cases[i].word);
}

static void test_block_prefix(void)
{
    assert(!editor_can_end_block(&c_language, "else", 4));
    assert(!editor_can_end_block(&python, "elif", 4));
    assert(editor_can_end_block(&python, ":", 1));
    assert(editor_can_end_block(&lua, NULL, 0));
    assert(editor_can_end_block(&shell, "fi", 2));
    assert(!editor_can_end_block(&lua, "_", 1));
    assert(editor_block_word_prefix("finally:", 8, 8, ':', &python) == EDITOR_BLOCK_WORD_DONE);
    assert(editor_block_word_prefix("finallyx", 8, 9, ':', &python) == EDITOR_BLOCK_WORD_NONE);
    assert(editor_block_word_prefix("elif con", 8, 4096, ':', &python) == EDITOR_BLOCK_WORD_DONE);
    assert(editor_block_word_prefix("elif con", 8, 4096, 'a', &python) == EDITOR_BLOCK_WORD_PART);
}

static void test_comment_start(void)
{
    const char text[] = "int x; // note\n";
    size_t length = sizeof(text) - 1;
    assert(editor_comment_start(text, length, &c_language, 0) == 7);
    /* A token inside a string does not count. */
    const char quoted[] = "a = \"//\";\n";
    assert(editor_comment_start(quoted, sizeof(quoted) - 1, &c_language, 0) ==
           sizeof(quoted) - 2);
    /* A language without a line comment gives the line length. */
    const struct editor_language plain = {.name = "plain"};
    assert(editor_comment_start(text, length, &plain, 0) == 14);
    /* Embedded NUL bytes must not match delimiter sets inside strchr(). */
    const char nul_shell[] = "a\0#note";
    assert(editor_comment_start(nul_shell, sizeof(nul_shell) - 1, &shell, 0) ==
           sizeof(nul_shell) - 1);
    const char nul_py[] = "return \0";
    assert(editor_indent_step(nul_py, sizeof(nul_py) - 1, &python) == EDITOR_INDENT_LESS);
    const char nul_lua_stmt[] = "function a\0()";
    assert(editor_indent_step(nul_lua_stmt, sizeof(nul_lua_stmt) - 1, &lua) == EDITOR_INDENT_KEEP);
    const char nul_sh[] = "echo\0do";
    assert(editor_indent_step(nul_sh, sizeof(nul_sh) - 1, &shell) == EDITOR_INDENT_KEEP);
}

int main(void)
{
    test_bracket_match();
    test_bracket_match_skips_quotes();
    test_bracket_kind();
    test_auto_close_pair();
    test_indent_step();
    test_block_ends();
    test_block_prefix();
    test_comment_start();
    printf("editor edit tests passed\n");
    return 0;
}
