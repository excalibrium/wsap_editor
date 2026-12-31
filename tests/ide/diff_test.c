#ifdef NDEBUG
#undef NDEBUG
#endif

#include "ide/diff.h"
#include "editor/syntax.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void set_side(struct wsap_diff_side *side, const char *text)
{
    size_t length = strlen(text);
    char *copy = malloc(length + 1);
    assert(copy);
    memcpy(copy, text, length + 1);
    assert(wsap_diff_side_set(side, copy, length));
}

static bool line_is(const struct wsap_diff_side *side, uint32_t line, const char *expected)
{
    size_t length;
    const char *text = wsap_diff_side_line(side, line, &length);
    return text && length == strlen(expected) && !memcmp(text, expected, length);
}

static void test_lines(void)
{
    struct wsap_diff_side side = {0};
    size_t length = 1;
    set_side(&side, "");
    assert(!side.line_count && !wsap_diff_side_line(&side, 0, &length) && !length);
    assert(!wsap_diff_side_unterminated(&side));
    set_side(&side, "one\r\n\ntwo\rthree\nlast");
    assert(side.line_count == 4 && wsap_diff_side_unterminated(&side));
    assert(line_is(&side, 0, "one") && line_is(&side, 1, ""));
    assert(line_is(&side, 2, "two\rthree") && line_is(&side, 3, "last"));
    set_side(&side, "end\n");
    assert(side.line_count == 1 && !wsap_diff_side_unterminated(&side));

    set_side(&side, "int main(void)\n{\n    call();\n}\n\nstatic void next(void)\n{\n");
    assert(wsap_diff_side_heading(&side, 3) == 0 && wsap_diff_side_heading(&side, 7) == 5);
    assert(wsap_diff_side_heading(&side, 0) == WSAP_DIFF_NONE);
    free(side.text);
    free(side.starts);
}

/* Compares one block. A marked string encloses each expected change in < >. */
static void check_words(const char *old_text, const char *new_text,
                        const char *old_marked, const char *new_marked)
{
    struct wsap_diff_file file = {0};
    set_side(&file.sides[0], old_text);
    set_side(&file.sides[1], new_text);
    assert(wsap_diff_file_add_block(&file, 0, file.sides[0].line_count, 0, file.sides[1].line_count));
    wsap_diff_file_finish(&file);
    const struct wsap_diff_words *words = wsap_diff_block_words(&file, 0);
    assert(words && wsap_diff_block_words(&file, 0) == words);
    const char *marked[2] = { old_marked, new_marked };
    for (int s = 0; s < 2; ++s) {
        char out[1024];
        size_t n = 0, at = 0;
        for (uint32_t line = 0; line < file.sides[s].line_count; ++line) {
            size_t length;
            const char *text = wsap_diff_side_line(&file.sides[s], line, &length);
            for (size_t i = 0; i <= length; ++i) {
                if (at && words->spans[s][at - 1].line == line && words->spans[s][at - 1].end == i) out[n++] = '>';
                if (at < words->counts[s] && words->spans[s][at].line == line &&
                    words->spans[s][at].start == i) {
                    assert(words->spans[s][at].end > i && words->spans[s][at].end <= length);
                    out[n++] = '<';
                    ++at;
                }
                out[n++] = i < length ? text[i] : '\n';
            }
        }
        out[n] = 0;
        assert(at == words->counts[s]);
        if (strcmp(out, marked[s])) {
            fprintf(stderr, "side %d\nexpected:\n%sactual:\n%s", s, marked[s], out);
            abort();
        }
    }
    wsap_diff_file_clear(&file);
    assert(!file.blocks && !file.sides[0].text);
}

static void test_words(void)
{
    check_words("int count = 0;\n", "int total = 0;\n", "int <count> = 0;\n", "int <total> = 0;\n");
    check_words("call(a, b);\n", "call(a, b, c);\n", "call(a, b);\n", "call(a, b<, c>);\n");
    /* The part of a name that stays the same is not a separate word. */
    check_words("load_file(path);\n", "load_files(path);\n", "<load_file>(path);\n", "<load_files>(path);\n");
    /* A lone mark between two changes joins them. */
    check_words("return left.right + tail;\n", "return first.second + tail;\n",
                "return <left.right> + tail;\n", "return <first.second> + tail;\n");
    /* Indentation counts as a change. */
    check_words("  go(now);\n", "    go(now);\n", "<  >go(now);\n", "<    >go(now);\n");
    /* A rewritten line has no useful common part. */
    check_words("alpha beta gamma\n", "x = compute(y, z);\n", "alpha beta gamma\n", "x = compute(y, z);\n");
    /* Lines align by content. A fully new line needs no word marks. */
    check_words("first(value);\nsecond(value);\n", "first(value);\nextra\nsecond(other);\n",
                "first(value);\nsecond(<value>);\n", "first(value);\nextra\nsecond(<other>);\n");
    check_words("", "added\n", "", "added\n");
    check_words("naïve = 1;\n", "naïf = 1;\n", "<naïve> = 1;\n", "<naïf> = 1;\n");
    /* Lines that differ only in their terminator have no changed words. */
    check_words("same\r\n", "same\n", "same\n", "same\n");
}

/* Writes each block as "old-start,count new-start,count;". */
static void check_compare(const char *old_text, const char *new_text, const char *expected)
{
    struct wsap_diff_file file = {0};
    set_side(&file.sides[0], old_text);
    set_side(&file.sides[1], new_text);
    assert(wsap_diff_file_compare(&file));
    char out[256] = "";
    for (size_t i = 0; i < file.block_count; ++i) {
        const struct wsap_diff_block *b = &file.blocks[i];
        size_t n = strlen(out);
        snprintf(out + n, sizeof(out) - n, "%u,%u %u,%u;", b->start[0], b->count[0], b->start[1], b->count[1]);
    }
    if (strcmp(out, expected)) {
        fprintf(stderr, "expected %s actual %s\n", expected, out);
        abort();
    }
    wsap_diff_file_clear(&file);
}

static void test_compare(void)
{
    check_compare("", "", "");
    check_compare("a\nb\n", "a\nb\n", "");
    check_compare("", "a\nb\n", "0,0 0,2;");
    check_compare("a\nb\n", "", "0,2 0,0;");
    check_compare("a\nb\nc\n", "a\nx\ny\nc\n", "1,1 1,2;");
    check_compare("a\nb\nc\nd\n", "b\nc\nz\nd\n", "0,1 0,0;3,0 2,1;");
    check_compare("a\na\na\n", "a\na\n", "2,1 2,0;");
    /* A line ending is part of its line. */
    check_compare("one\ntwo", "one\ntwo\nthree", "1,1 1,2;");
    check_compare("one\r\ntwo\r\n", "one\ntwo\r\n", "0,1 0,1;");
}

static void test_hunks(void)
{
    struct wsap_diff_file file = {0};
    assert(wsap_diff_file_add_block(&file, 4, 1, 4, 1));
    assert(wsap_diff_file_add_block(&file, 11, 0, 11, 2)); /* Six lines apart. */
    assert(wsap_diff_file_add_block(&file, 18, 3, 20, 0)); /* Seven lines apart. */
    wsap_diff_file_finish(&file);
    assert(file.hunk_count == 2 && file.blocks[1].hunk == 0 && file.blocks[2].hunk == 1);
    assert(file.deletions == 4 && file.additions == 3);
    assert(!wsap_diff_block_words(&file, 3));
    wsap_diff_file_clear(&file);
    wsap_diff_file_finish(&file);
    assert(!file.hunk_count);
}

static void test_large_blocks(void)
{
    /* Unrelated content must give up at a bounded cost. */
    enum { LINES = 30000 };
    char *text[2] = { malloc(LINES * 16), malloc(LINES * 16) };
    assert(text[0] && text[1]);
    for (int s = 0; s < 2; ++s) {
        size_t n = 0;
        for (int i = 0; i < LINES; ++i) n += (size_t)snprintf(text[s] + n, 16, "%c%d;\n", s ? 'a' : 'b', i);
    }
    struct wsap_diff_file file = {0};
    set_side(&file.sides[0], text[0]);
    set_side(&file.sides[1], text[1]);
    assert(wsap_diff_file_add_block(&file, 0, LINES, 0, LINES));
    assert(wsap_diff_file_add_block(&file, 0, 1500, 0, 1500));
    for (size_t i = 0; i < 2; ++i) {
        const struct wsap_diff_words *words = wsap_diff_block_words(&file, i);
        assert(words && !words->counts[0] && !words->counts[1]);
    }
    free(file.blocks[0].words);
    free(file.blocks[1].words);
    file.block_count = 0;
    assert(wsap_diff_file_compare(&file));
    assert(file.block_count == 1 && file.blocks[0].count[0] == LINES && file.blocks[0].count[1] == LINES);
    wsap_diff_file_clear(&file);
    free(text[0]);
    free(text[1]);
}

static void test_edges(void)
{
    struct wsap_diff_file file = {0};
    file.paths[0] = strdup("sample.c");
    file.paths[1] = strdup("sample.c");
    file.modes[0] = 0100644u;
    file.modes[1] = 0100644u;
    set_side(&file.sides[0], "int alpha(void) { return 1; }\n");
    set_side(&file.sides[1], "int beta(void) { return 1; }\n");
    assert(!wsap_diff_file_can_stage_lines(&file));
    assert(wsap_diff_file_compare(&file));
    assert(wsap_diff_file_can_stage_lines(&file));

    size_t count = 99;
    assert(wsap_diff_line_words(NULL, 0, 0, 0, &count) == NULL && count == 0);
    assert(wsap_diff_line_words(&file, 0, 2, 0, &count) == NULL && count == 0);
    assert(wsap_diff_line_words(&file, 99, 0, 0, &count) == NULL && count == 0);
    const struct wsap_diff_span *spans = wsap_diff_line_words(&file, 0, 0, 0, &count);
    assert(spans && count == 1);
    assert(wsap_diff_line_words(&file, 0, 0, 5, &count) == NULL && count == 0);

    struct wsap_syntax *syn = wsap_diff_file_parse(&file, 1);
    assert(syn != NULL);
    wsap_syntax_destroy(syn);

    file.status = WSAP_DIFF_FILE_RENAMED;
    assert(!wsap_diff_file_can_stage_lines(&file));
    file.status = WSAP_DIFF_FILE_MODIFIED;
    file.modes[0] = 0120000u;
    assert(!wsap_diff_file_can_stage_lines(&file));
    file.modes[0] = 0100644u;
    file.omission = WSAP_DIFF_BINARY;
    assert(!wsap_diff_file_can_stage_lines(&file));
    file.omission = WSAP_DIFF_SHOWN;
    assert(!wsap_diff_file_can_stage_lines(NULL));

    /* Oversized side (>2 MiB) returns NULL from wsap_diff_file_parse. */
    size_t big = 2u * 1024u * 1024u + 16u;
    char *big_buf = malloc(big + 1u);
    assert(big_buf);
    memset(big_buf, 'a', big);
    big_buf[big] = '\0';
    struct wsap_diff_file huge = {0};
    huge.paths[0] = strdup("huge.c");
    assert(wsap_diff_side_set(&huge.sides[0], big_buf, big));
    assert(wsap_diff_file_parse(&huge, 0) == NULL);
    wsap_diff_file_clear(&huge);

    /* Heading lookup past 4096 lines and clamped line > line_count. */
    size_t lines = 4120u;
    char *many = malloc(lines * 6u + 64u);
    assert(many);
    size_t pos = 0;
    memcpy(many + pos, "int top(void)\n", 14u);
    pos += 14u;
    for (size_t i = 1; i < lines; i++) {
        memcpy(many + pos, "  ;\n", 4u);
        pos += 4u;
    }
    many[pos] = '\0';
    struct wsap_diff_side side = {0};
    assert(wsap_diff_side_set(&side, many, pos));
    assert(wsap_diff_side_heading(&side, (uint32_t)lines + 10u) == WSAP_DIFF_NONE);
    assert(wsap_diff_side_heading(&side, 100u) == 0u);
    free(side.text);
    free(side.starts);
    wsap_diff_file_clear(&file);
}

int main(void)
{
    test_lines();
    test_words();
    test_compare();
    test_hunks();
    test_large_blocks();
    test_edges();
    struct wsap_diff diff = {0};
    wsap_diff_clear(&diff);
    wsap_diff_clear(NULL);
    printf("PASS: diff tests\n");
    return 0;
}
