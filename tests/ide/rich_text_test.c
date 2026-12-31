#ifdef NDEBUG
#undef NDEBUG
#endif

#include "ide/rich_text.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "editor/syntax.h"

static struct wsap_rich_text render(const char *md)
{
    struct wsap_rich_text rt = { 0 };
    assert(wsap_rich_text_append_markdown(&rt, md, strlen(md)));
    return rt;
}

static void check_text(const char *md, const char *expected)
{
    struct wsap_rich_text rt = render(md);
    if (strcmp(rt.text, expected) != 0) {
        fprintf(stderr, "--- got\n%s\n--- expected\n%s\n", rt.text, expected);
        assert(0);
    }
    assert(rt.len == strlen(expected));
    wsap_rich_text_free(&rt);
}

/* Asserts that one run covers exactly the first occurrence of needle. */
static void check_run(const struct wsap_rich_text *rt, const char *needle,
                      unsigned styles, uint8_t tok)
{
    const char *at = strstr(rt->text, needle);
    assert(at);
    const struct wsap_rich_run *run = wsap_rich_text_run_at(rt, (size_t)(at - rt->text));
    assert(run && run->start == (size_t)(at - rt->text) && run->len == strlen(needle));
    assert(run->styles == styles && run->tok == tok);
}

static void test_ty_hover(void)
{
    /* Captured from ty 1.5.0, which escapes identifiers and ends each docstring
     * line with a hard break. */
    struct wsap_rich_text rt = render(
        "```python\ndef get_metric(\n    self,\n    items: list[int]\n) -> None\n```\n---\n"
        "## Returns\n"
        "(metrics, deleted\\_content\\_accounts) - deleted\\_content\\_accounts holds the  \n"
        "ContentAccounts the platform reported as gone.");
    assert(strcmp(rt.text,
                  "def get_metric(\n    self,\n    items: list[int]\n) -> None\n"
                  "---\n"
                  "Returns\n"
                  "(metrics, deleted_content_accounts) - deleted_content_accounts holds the\n"
                  "ContentAccounts the platform reported as gone.") == 0);
    check_run(&rt, "def", WSAP_RICH_CODE_BLOCK, WSAP_TOK_KEYWORD);
    check_run(&rt, "get_metric", WSAP_RICH_CODE_BLOCK, WSAP_TOK_FUNCTION);
    check_run(&rt, "---", WSAP_RICH_RULE, WSAP_TOK_DEFAULT);
    check_run(&rt, "Returns", WSAP_RICH_BOLD, WSAP_TOK_DEFAULT);
    assert(wsap_rich_text_run_at(&rt, rt.len) == NULL);
    wsap_rich_text_free(&rt);

    check_text("## Arguments\n**alpha\\_one**  \nfirst arg\n\n**beta**  \nsecond arg",
               "Arguments\nalpha_one\nfirst arg\n\nbeta\nsecond arg");
}

static void test_basedpyright_hover(void)
{
    check_text("Do \\*a thing\\* with `code` and &lt;tags&gt; & 3 \\* 4.\n\n"
               "Args:  \n&nbsp;&nbsp;&nbsp;&nbsp;alpha\\_one: first arg\n\n"
               "```\n>>> g(1)\nNone\n```",
               "Do *a thing* with code and <tags> & 3 * 4.\n\n"
               "Args:\n    alpha_one: first arg\n\n"
               ">>> g(1)\nNone");
}

static void test_blocks(void)
{
    check_text("Text\n- one\n  - two  \n    more\n9. nine\n10. ten\n\n> quote  \n> next",
               "Text\n\xE2\x80\xA2 one\n  \xE2\x80\xA2 two\n    more\n9. nine\n10. ten\n\n"
               "  quote\n  next");
    check_text("| Name | T |\n|---|---|\n| `a` | int |\n| \xC3\xA9t\xC3\xA9 | |\n",
               "Name  T\na     int\n\xC3\xA9t\xC3\xA9   ");
    check_text("```go\ntype T struct {\n\tn int\n}\n```", "type T struct {\n    n int\n}");
    check_text("", "");

    struct wsap_rich_text rt = render("[a `b`](http://x) ***c***\n\n```\nx = 1\n```\n\n```rust,no_run\nfn f() {}\n```");
    check_run(&rt, "a ", WSAP_RICH_LINK, WSAP_TOK_DEFAULT);
    check_run(&rt, "b", WSAP_RICH_LINK | WSAP_RICH_CODE, WSAP_TOK_DEFAULT);
    check_run(&rt, "c", WSAP_RICH_BOLD | WSAP_RICH_ITALIC, WSAP_TOK_DEFAULT);
    check_run(&rt, "fn", WSAP_RICH_CODE_BLOCK, WSAP_TOK_KEYWORD);
    /* An untagged fence stays unstyled, so the next run is the Rust keyword. */
    const struct wsap_rich_run *next =
        wsap_rich_text_run_at(&rt, (size_t)(strstr(rt.text, "x = 1") - rt.text));
    assert(next && next->start == (size_t)(strstr(rt.text, "fn") - rt.text));
    wsap_rich_text_free(&rt);
}

static void test_literal_text(void)
{
    static const char text[] = "# not a heading\n---\n```\nsnake_case_name *x*";
    struct wsap_rich_text rt = { 0 };
    assert(wsap_rich_text_append(&rt, text, strlen(text), 0u));
    assert(strcmp(rt.text, text) == 0 && rt.run_count == 0u);
    assert(wsap_rich_text_append_rule(&rt));
    assert(wsap_rich_text_append_markdown(&rt, "**b**", 5u));
    assert(strcmp(rt.text + strlen(text), "\n---\nb") == 0);
    assert(rt.run_count == 2u && rt.runs[0].styles == WSAP_RICH_RULE);
    wsap_rich_text_free(&rt);
    assert(!rt.text && !rt.runs);
}

static void check_link(const struct wsap_rich_text *rt, const char *needle, const char *url)
{
    check_run(rt, needle, WSAP_RICH_LINK, WSAP_TOK_DEFAULT);
    const struct wsap_rich_run *run =
        wsap_rich_text_run_at(rt, (size_t)(strstr(rt->text, needle) - rt->text));
    assert(run->url && strcmp(run->url, url) == 0);
}

static void test_links(void)
{
    /* Captured from ty: the class name is not markup, and names in URLs are escaped. */
    struct wsap_rich_text rt = render(
        "```xml\n<class 'XProvider'>\n```\n---\nOAuth 1.0  \n"
        "&nbsp;https://x.com/get\\_users.py  \n(see http://a.io/b_(c)), xhttp://no http://");
    assert(strcmp(rt.text, "<class 'XProvider'>\n---\nOAuth 1.0\n"
                           " https://x.com/get_users.py\n"
                           "(see http://a.io/b_(c)), xhttp://no http://") == 0);
    check_link(&rt, "https://x.com/get_users.py", "https://x.com/get_users.py");
    check_link(&rt, "http://a.io/b_(c)", "http://a.io/b_(c)");
    check_run(&rt, "<class 'XProvider'>", WSAP_RICH_CODE_BLOCK, WSAP_TOK_DEFAULT);
    assert(rt.run_count == 4u);
    wsap_rich_text_free(&rt);

    rt = render("[a](http://x?a&amp;b)[b](http://y) `http://code`\n\n```xml\n<a>1</a>\n```");
    check_link(&rt, "a", "http://x?a&b");
    check_link(&rt, "b", "http://y");
    check_run(&rt, "http://code", WSAP_RICH_CODE, WSAP_TOK_DEFAULT);
    const struct wsap_rich_run *markup =
        wsap_rich_text_run_at(&rt, (size_t)(strstr(rt.text, "<a>") - rt.text));
    assert(markup && markup->styles == WSAP_RICH_CODE_BLOCK);
    wsap_rich_text_free(&rt);

    assert(wsap_rich_text_append(&rt, "go to https://x.io/a.", 21u, 0u));
    assert(wsap_rich_text_append_link(&rt, "UP032", 5u, "https://x.io/b"));
    check_link(&rt, "https://x.io/a", "https://x.io/a");
    check_link(&rt, "UP032", "https://x.io/b");
    wsap_rich_text_free(&rt);

    /* Consecutive links with identical URL merge; different URLs remain separate. */
    assert(wsap_rich_text_append_link(&rt, "ab", 2u, "https://same.test"));
    assert(wsap_rich_text_append_link(&rt, "cd", 2u, "https://same.test"));
    assert(rt.run_count == 1u && rt.runs[0].len == 4u);
    assert(wsap_rich_text_append_link(&rt, "ef", 2u, "https://other.test"));
    assert(rt.run_count == 2u);
    wsap_rich_text_free(&rt);

    /* NBSP (0xC2 0xA0) and tab inside link text expand cleanly, and empty/NULL calls are safe. */
    assert(wsap_rich_text_append_link(&rt, "a\xC2\xA0\tb", 5u, "https://ws.test"));
    assert(strcmp(rt.text, "a     b") == 0);
    wsap_rich_text_free(&rt);
    assert(!wsap_rich_text_append(NULL, "x", 1u, 0u));
    assert(!wsap_rich_text_append_link(NULL, "x", 1u, "https://x"));
    assert(!wsap_rich_text_append_markdown(NULL, "x", 1u));
    assert(!wsap_rich_text_append_markdown(&rt, NULL, 0u));
    assert(wsap_rich_text_append(&rt, "", 0u, WSAP_RICH_BOLD));
    assert(wsap_rich_text_run_at(NULL, 0u) == NULL);
    wsap_rich_text_free(&rt);
}

int main(void)
{
    test_ty_hover();
    test_basedpyright_hover();
    test_blocks();
    test_literal_text();
    test_links();
    printf("rich text tests passed\n");
    return 0;
}
