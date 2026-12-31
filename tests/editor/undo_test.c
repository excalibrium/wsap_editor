#define _GNU_SOURCE
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "editor/text.h"
#include "editor/undo.h"

static void expect_text(const struct editor_text *text, const char *expected)
{
    size_t length = strlen(expected);
    char copy[64];
    assert(length < sizeof(copy));
    assert(editor_text_length(text) == length);
    assert(editor_text_copy(text, 0, length, copy) == length);
    assert(memcmp(copy, expected, length) == 0);
}

static void replace(struct editor_undo *undo, struct editor_text *text,
                    enum editor_edit_kind kind, uint64_t offset, uint64_t remove,
                    const char *insert)
{
    size_t length = insert ? strlen(insert) : 0;
    assert(editor_undo_replace(undo, text, kind, offset, remove, insert, length));
}

static void test_typing_group(void)
{
    struct editor_text *text = editor_text_create();
    struct editor_undo *undo = editor_undo_create();
    assert(text && undo);
    assert(!editor_undo_can_undo(undo));
    assert(!editor_undo_can_redo(undo));

    replace(undo, text, EDITOR_EDIT_TYPING, 0, 0, "a");
    replace(undo, text, EDITOR_EDIT_TYPING, 1, 0, "b");
    replace(undo, text, EDITOR_EDIT_TYPING, 2, 0, "c");
    expect_text(text, "abc");
    assert(editor_undo_can_undo(undo));
    assert(editor_undo_undo(undo, text, NULL));
    expect_text(text, "");
    assert(!editor_undo_can_undo(undo));
    assert(editor_undo_can_redo(undo));
    assert(editor_undo_redo(undo, text, NULL));
    expect_text(text, "abc");

    editor_undo_destroy(undo);
    editor_text_destroy(text);
}

static void test_grouped_insertions(void)
{
    struct editor_text *text = editor_text_create();
    struct editor_undo *undo = editor_undo_create();
    assert(text && undo);
    replace(undo, text, EDITOR_EDIT_TYPING, 0, 0, "abcd");
    /* Adjacent selections share an offset. The closing bracket must
     * precede the next opening bracket there, even after redo. */
    struct editor_replacement edits[] = {
        {1, 0, "(", 1}, {2, 0, ")", 1}, {2, 0, "[", 1}, {3, 0, "]", 1},
    };
    assert(editor_undo_replace_many(undo, text, edits, 4));
    expect_text(text, "a(b)[c]d");
    assert(editor_undo_node_count(undo) == 3);
    struct editor_edit_range range;
    assert(editor_undo_undo(undo, text, &range));
    assert(range.offset == 1 && range.length == 2);
    expect_text(text, "abcd");

    edits[1].offset = 3;
    assert(!editor_undo_replace_many(undo, text, edits, 4));
    edits[1].offset = 2;
    edits[3].offset = 5;
    assert(!editor_undo_replace_many(undo, text, edits, 4));
    expect_text(text, "abcd");
    assert(editor_undo_node_count(undo) == 3);
    assert(editor_undo_redo(undo, text, &range));
    assert(range.offset == 1 && range.length == 6);
    expect_text(text, "a(b)[c]d");
    assert(editor_undo_undo(undo, text, NULL));
    assert(editor_undo_undo(undo, text, NULL));
    expect_text(text, "");
    editor_undo_destroy(undo);
    editor_text_destroy(text);
}

static void test_grouped_replacements(void)
{
    struct editor_text *text = editor_text_create();
    struct editor_undo *undo = editor_undo_create();
    assert(text && undo);
    replace(undo, text, EDITOR_EDIT_TYPING, 0, 0, "abc DEF ghi");
    struct editor_replacement edits[] = {
        {1, 2, "lpha", 4}, {4, 0, "-", 1}, {4, 3, "d", 1}, {8, 2, NULL, 0},
    };
    assert(editor_undo_replace_many(undo, text, edits, 4));
    expect_text(text, "alpha -d i");
    struct editor_edit_range range;
    assert(editor_undo_undo(undo, text, &range));
    assert(range.offset == 1 && range.length == 9);
    expect_text(text, "abc DEF ghi");
    edits[0].remove = 4;
    assert(!editor_undo_replace_many(undo, text, edits, 4));
    expect_text(text, "abc DEF ghi");
    assert(editor_undo_redo(undo, text, &range));
    assert(range.offset == 1 && range.length == 8);
    expect_text(text, "alpha -d i");
    editor_undo_destroy(undo);
    editor_text_destroy(text);
}

static void test_disjoint_runs(void)
{
    enum { width = 32000, gap = 101 };
    static char original[width * 2 + gap], changed[sizeof(original)], actual[sizeof(original)];
    memset(original, 'x', width);
    memset(original + width, '!', gap);
    memset(original + width + gap, 'y', width);
    memcpy(changed, original, sizeof(original));
    memset(changed, 'a', width);
    memset(changed + width + gap, 'b', width);
    for (size_t i = 23; i < width; i += 40) changed[i] = '\n';
    struct editor_text *text = editor_text_create();
    struct editor_undo *undo = editor_undo_create();
    assert(text && undo && editor_text_set(text, original, sizeof(original)));
    struct editor_replacement edits[] = {
        {0, width, changed, width},
        {width + gap, width, changed + width + gap, width},
    };
    assert(editor_undo_replace_many(undo, text, edits, 2));
    for (int i = 0; i < 24; ++i) {
        assert(editor_undo_undo(undo, text, NULL));
        assert(editor_text_copy(text, 0, sizeof(actual), actual) == sizeof(actual));
        assert(!memcmp(actual, original, sizeof(actual)));
        assert(editor_undo_redo(undo, text, NULL));
        assert(editor_text_copy(text, 0, sizeof(actual), actual) == sizeof(actual));
        assert(!memcmp(actual, changed, sizeof(actual)));
    }
    editor_undo_destroy(undo);
    editor_text_destroy(text);
}

static void test_join_coalesced_runs(void)
{
    struct editor_text *text = editor_text_create();
    struct editor_undo *undo = editor_undo_create();
    assert(text && undo && editor_text_set(text, "abcdef", 6));
    size_t mark = editor_undo_mark(undo);

    /* Deleting in both directions leaves unused space around the removed bytes. */
    replace(undo, text, EDITOR_EDIT_DELETE, 3, 1, "");
    replace(undo, text, EDITOR_EDIT_DELETE, 2, 1, "");
    replace(undo, text, EDITOR_EDIT_DELETE, 2, 1, "");
    replace(undo, text, EDITOR_EDIT_TYPING, 2, 0, "X");
    replace(undo, text, EDITOR_EDIT_TYPING, 3, 0, "Y");
    assert(editor_undo_node_count(undo) == 3);
    editor_undo_mark_saved(undo);
    editor_undo_join(undo, mark);
    assert(editor_undo_node_count(undo) == 2);
    assert(!editor_undo_modified(undo));
    struct editor_edit_range range;
    assert(editor_undo_undo(undo, text, &range));
    assert(editor_undo_modified(undo));
    assert(range.offset == 2 && range.length == 3);
    expect_text(text, "abcdef");
    assert(editor_undo_redo(undo, text, &range));
    assert(!editor_undo_modified(undo));
    assert(range.offset == 2 && range.length == 2);
    expect_text(text, "abXYf");
    editor_undo_destroy(undo);
    editor_text_destroy(text);
}

static void test_join(void)
{
    struct editor_undo *undo = editor_undo_create();
    struct editor_text *text = editor_text_create();
    assert(undo && text);
    replace(undo, text, EDITOR_EDIT_TYPING, 0, 0, "one two three");

    /* Kinds and the order of the offsets do not matter. */
    size_t mark = editor_undo_mark(undo);
    replace(undo, text, EDITOR_EDIT_DELETE, 4, 4, "");
    replace(undo, text, EDITOR_EDIT_TYPING, 9, 0, "!");
    const struct editor_replacement items[] = {{0, 3, "1", 1}, {4, 5, "3", 1}};
    assert(editor_undo_replace_many(undo, text, items, 2));
    expect_text(text, "1 3!");
    assert(editor_undo_node_count(undo) == 5);
    editor_undo_join(undo, mark);
    assert(editor_undo_node_count(undo) == 3);

    /* Typing after the step starts a new one. */
    replace(undo, text, EDITOR_EDIT_TYPING, 4, 0, "?");
    expect_text(text, "1 3!?");
    assert(editor_undo_undo(undo, text, NULL));
    struct editor_edit_range range;
    assert(editor_undo_undo(undo, text, &range));
    expect_text(text, "one two three");
    assert(range.offset == 0 && range.length == 13);
    assert(editor_undo_redo(undo, text, &range));
    expect_text(text, "1 3!");
    assert(range.offset == 0 && range.length == 4);

    /* An undo between the edits keeps them apart, and so does a save. */
    mark = editor_undo_mark(undo);
    replace(undo, text, EDITOR_EDIT_TYPING, 0, 0, "a");
    assert(editor_undo_undo(undo, text, NULL));
    size_t nodes = editor_undo_node_count(undo);
    editor_undo_join(undo, mark);
    assert(editor_undo_node_count(undo) == nodes);
    mark = editor_undo_mark(undo);
    replace(undo, text, EDITOR_EDIT_COMMAND, 0, 0, "b");
    editor_undo_mark_saved(undo);
    replace(undo, text, EDITOR_EDIT_COMMAND, 0, 0, "c");
    replace(undo, text, EDITOR_EDIT_COMMAND, 0, 0, "d");
    editor_undo_join(undo, mark);
    expect_text(text, "dcb1 3!");
    assert(editor_undo_undo(undo, text, NULL));
    expect_text(text, "b1 3!");
    assert(!editor_undo_modified(undo));
    editor_undo_destroy(undo);
    editor_text_destroy(text);
}

static void test_break(void)
{
    struct editor_text *text = editor_text_create();
    struct editor_undo *undo = editor_undo_create();
    assert(text && undo);
    replace(undo, text, EDITOR_EDIT_TYPING, 0, 0, "abc");
    editor_undo_break(undo);
    replace(undo, text, EDITOR_EDIT_TYPING, 3, 0, "d");
    expect_text(text, "abcd");
    assert(editor_undo_undo(undo, text, NULL));
    expect_text(text, "abc");
    assert(editor_undo_undo(undo, text, NULL));
    expect_text(text, "");
    assert(!editor_undo_undo(undo, text, NULL));
    editor_undo_destroy(undo);
    editor_text_destroy(text);
}

static void test_delete_runs(void)
{
    struct editor_text *text = editor_text_create();
    struct editor_undo *undo = editor_undo_create();
    assert(text && undo);
    assert(editor_text_set(text, "abcd", 4));

    replace(undo, text, EDITOR_EDIT_DELETE, 3, 1, NULL);
    replace(undo, text, EDITOR_EDIT_DELETE, 2, 1, NULL);
    replace(undo, text, EDITOR_EDIT_DELETE, 1, 1, NULL);
    expect_text(text, "a");
    assert(editor_undo_undo(undo, text, NULL));
    expect_text(text, "abcd");
    assert(editor_undo_redo(undo, text, NULL));
    expect_text(text, "a");

    editor_undo_clear(undo);
    assert(editor_text_set(text, "abcd", 4));
    for (int i = 0; i < 3; i++)
        replace(undo, text, EDITOR_EDIT_DELETE, 0, 1, NULL);
    expect_text(text, "d");
    assert(editor_undo_undo(undo, text, NULL));
    expect_text(text, "abcd");
    editor_undo_destroy(undo);
    editor_text_destroy(text);
}

static void test_long_runs(void)
{
    struct editor_text *text = editor_text_create();
    struct editor_undo *undo = editor_undo_create();
    struct editor_undo_node_info info;
    struct editor_edit_range range;
    assert(text && undo);
    char expected[1025];
    for (size_t i = 0; i < sizeof(expected); ++i) {
        expected[i] = (char)('a' + i % 26);
        assert(editor_undo_replace(undo, text, EDITOR_EDIT_TYPING, i,
                                   0, &expected[i], 1));
    }
    assert(editor_undo_node_count(undo) == 3);
    assert(editor_undo_get_node(undo, 1, &info));
    assert(strcmp(info.label, "Type 1024B") == 0);
    assert(editor_undo_undo(undo, text, &range));
    assert(range.offset == 1024 && range.length == 0);
    assert(editor_undo_undo(undo, text, NULL));
    expect_text(text, "");
    assert(editor_undo_redo(undo, text, &range));
    assert(range.offset == 0 && range.length == 1024);
    editor_undo_mark_saved(undo);

    /* Alternating Backspace and Delete grows both ends of one run. */
    for (unsigned i = 0; i < 250; ++i) {
        replace(undo, text, EDITOR_EDIT_DELETE, 510 - 2 * i, 2, NULL);
        replace(undo, text, EDITOR_EDIT_DELETE, 510 - 2 * i, 2, NULL);
    }
    assert(editor_undo_node_count(undo) == 4);
    assert(editor_undo_get_node(undo, 3, &info));
    assert(strcmp(info.label, "Delete 1000B") == 0);
    assert(editor_undo_undo(undo, text, &range));
    assert(!editor_undo_modified(undo));
    assert(range.offset == 12 && range.length == 1000);
    char copy[1024];
    assert(editor_text_copy(text, 0, sizeof(copy), copy) == sizeof(copy));
    assert(memcmp(expected, copy, sizeof(copy)) == 0);
    assert(editor_undo_redo(undo, text, &range));
    assert(range.offset == 12 && range.length == 0);
    assert(editor_text_copy(text, 0, sizeof(copy), copy) == 24);
    assert(memcmp(expected, copy, 12) == 0);
    assert(memcmp(expected + 1012, copy + 12, 12) == 0);
    editor_undo_destroy(undo);
    editor_text_destroy(text);
}

static void test_groups_stay_apart(void)
{
    struct editor_text *text = editor_text_create();
    struct editor_undo *undo = editor_undo_create();
    assert(text && undo);

    replace(undo, text, EDITOR_EDIT_TYPING, 0, 0, "a");
    replace(undo, text, EDITOR_EDIT_COMMAND, 1, 0, "b");
    expect_text(text, "ab");
    assert(editor_undo_undo(undo, text, NULL));
    expect_text(text, "a");
    assert(editor_undo_undo(undo, text, NULL));
    expect_text(text, "");

    replace(undo, text, EDITOR_EDIT_TYPING, 0, 0, "a");
    replace(undo, text, EDITOR_EDIT_TYPING, 0, 0, "x");
    expect_text(text, "xa");
    assert(editor_undo_undo(undo, text, NULL));
    expect_text(text, "a");
    assert(editor_undo_undo(undo, text, NULL));
    expect_text(text, "");

    replace(undo, text, EDITOR_EDIT_COMMAND, 0, 0, "abc");
    replace(undo, text, EDITOR_EDIT_TYPING, 0, 0, "z");
    expect_text(text, "zabc");
    assert(editor_undo_undo(undo, text, NULL));
    expect_text(text, "abc");
    assert(editor_undo_undo(undo, text, NULL));
    expect_text(text, "");
    editor_undo_destroy(undo);
    editor_text_destroy(text);
}

static void test_replace_and_undo(void)
{
    struct editor_text *text = editor_text_create();
    struct editor_undo *undo = editor_undo_create();
    assert(text && undo);
    assert(editor_text_set(text, "abcdef", 6));
    replace(undo, text, EDITOR_EDIT_COMMAND, 2, 3, "XY");
    expect_text(text, "abXYf");
    assert(editor_undo_undo(undo, text, NULL));
    expect_text(text, "abcdef");
    assert(editor_undo_redo(undo, text, NULL));
    expect_text(text, "abXYf");

    /* A failed edit leaves the text and the history alone. */
    assert(!editor_undo_replace(undo, text, EDITOR_EDIT_TYPING, 100, 0, "x", 1));
    assert(!editor_undo_replace(undo, text, EDITOR_EDIT_TYPING, 0, 0, NULL, 3));
    expect_text(text, "abXYf");
    assert(editor_undo_undo(undo, text, NULL));
    expect_text(text, "abcdef");

    /* Long UTF-8 preview truncation must not leave an orphan UTF-8 lead byte. */
    const char *wide = "1234567890123456789012\xE2\x82\xAC";
    assert(editor_undo_replace(undo, text, EDITOR_EDIT_COMMAND, 0, 0, wide, strlen(wide)));
    struct editor_undo_node_info info;
    assert(editor_undo_get_node(undo, editor_undo_current_node(undo), &info));
    assert(strstr(info.label, "1234567890123456789012") != NULL);
    for (size_t i = 0; info.label[i] != '\0'; i++) {
        assert((unsigned char)info.label[i] < 0x80u);
    }
    const char *fit = "123456789012345678901€";
    replace(undo, text, EDITOR_EDIT_COMMAND, 0, 0, fit);
    assert(editor_undo_get_node(undo, editor_undo_current_node(undo), &info));
    assert(strstr(info.label, fit));
    replace(undo, text, EDITOR_EDIT_TYPING, 0, 0, "菜单");
    assert(editor_undo_get_node(undo, editor_undo_current_node(undo), &info));
    assert(!strcmp(info.label, "Type \"菜单\""));
    editor_undo_destroy(undo);
    editor_text_destroy(text);
}

static void test_modified_state(void)
{
    struct editor_text *text = editor_text_create();
    struct editor_undo *undo = editor_undo_create();
    assert(text && undo);
    assert(!editor_undo_modified(undo));

    replace(undo, text, EDITOR_EDIT_TYPING, 0, 0, "a");
    editor_undo_break(undo);
    replace(undo, text, EDITOR_EDIT_TYPING, 1, 0, "b");
    assert(editor_undo_modified(undo));
    editor_undo_mark_saved(undo);
    assert(!editor_undo_modified(undo));

    editor_undo_break(undo);
    replace(undo, text, EDITOR_EDIT_TYPING, 2, 0, "c");
    assert(editor_undo_modified(undo));
    assert(editor_undo_undo(undo, text, NULL));
    assert(!editor_undo_modified(undo));
    assert(editor_undo_undo(undo, text, NULL));
    assert(editor_undo_modified(undo));
    assert(editor_undo_redo(undo, text, NULL));
    assert(!editor_undo_modified(undo));

    editor_undo_mark_modified(undo);
    assert(editor_undo_modified(undo));
    editor_undo_mark_saved(undo);
    assert(!editor_undo_modified(undo));

    /* A new edit drops the redo part of the history. */
    assert(editor_undo_undo(undo, text, NULL));
    editor_undo_break(undo);
    replace(undo, text, EDITOR_EDIT_TYPING, 1, 0, "z");
    assert(!editor_undo_can_redo(undo));
    assert(editor_undo_modified(undo));
    editor_undo_destroy(undo);
    editor_text_destroy(text);
}

static void test_redo_cleared(void)
{
    struct editor_text *text = editor_text_create();
    struct editor_undo *undo = editor_undo_create();
    assert(text && undo);
    replace(undo, text, EDITOR_EDIT_TYPING, 0, 0, "a");
    editor_undo_break(undo);
    replace(undo, text, EDITOR_EDIT_TYPING, 1, 0, "b");
    assert(editor_undo_undo(undo, text, NULL));
    expect_text(text, "a");
    assert(editor_undo_can_redo(undo));
    replace(undo, text, EDITOR_EDIT_TYPING, 1, 0, "c");
    expect_text(text, "ac");
    assert(!editor_undo_can_redo(undo));
    assert(editor_undo_undo(undo, text, NULL));
    expect_text(text, "a");
    assert(editor_undo_undo(undo, text, NULL));
    expect_text(text, "");
    editor_undo_destroy(undo);
    editor_text_destroy(text);
}

static void test_branching_undo_tree(void)
{
    struct editor_text *text = editor_text_create();
    struct editor_undo *undo = editor_undo_create();
    assert(text && undo);
    assert(editor_undo_node_count(undo) == 1u);
    assert(editor_undo_current_node(undo) == 0u);

    /* Create root -> 1 ("a") -> 2 ("ab"). */
    replace(undo, text, EDITOR_EDIT_TYPING, 0, 0, "a");
    editor_undo_break(undo);
    uint32_t node_a = editor_undo_current_node(undo);
    replace(undo, text, EDITOR_EDIT_TYPING, 1, 0, "b");
    uint32_t node_ab = editor_undo_current_node(undo);
    editor_undo_mark_saved(undo);
    expect_text(text, "ab");

    /* Undo back to "a" and fork sibling branch -> 3 ("ac") -> 4 ("acd"). */
    assert(editor_undo_undo(undo, text, NULL));
    assert(editor_undo_current_node(undo) == node_a);
    replace(undo, text, EDITOR_EDIT_TYPING, 1, 0, "c");
    uint32_t node_ac = editor_undo_current_node(undo);
    editor_undo_break(undo);
    replace(undo, text, EDITOR_EDIT_TYPING, 2, 0, "d");
    uint32_t node_acd = editor_undo_current_node(undo);
    expect_text(text, "acd");
    assert(editor_undo_node_count(undo) == 5u);
    assert(!editor_undo_can_redo(undo));
    assert(editor_undo_modified(undo));

    /* Verify tree metadata before jumping. */
    struct editor_undo_node_info info;
    assert(editor_undo_get_node(undo, node_a, &info));
    assert(info.parent_id == 0 && info.depth == 1u && info.child_count == 2u);
    assert(info.on_active_path && !info.is_current);
    assert(editor_undo_get_node(undo, node_ab, &info));
    assert(info.parent_id == (int32_t)node_a && info.depth == 2u && !info.on_active_path);
    assert(editor_undo_get_node(undo, node_acd, &info));
    assert(info.is_current && info.on_active_path && info.timestamp_ms > 0u && info.label[0] != '\0');
    assert(!editor_undo_get_node(undo, 99u, &info));
    assert(!editor_undo_jump_to(undo, text, 99u, NULL));

    /* Jump from branch "acd" back to saved sibling branch "ab". */
    struct editor_edit_range range = {0};
    assert(editor_undo_jump_to(undo, text, node_ab, &range));
    expect_text(text, "ab");
    assert(editor_undo_current_node(undo) == node_ab);
    assert(!editor_undo_modified(undo));
    assert(editor_undo_get_node(undo, node_ab, &info) && info.on_active_path && info.is_current);
    assert(editor_undo_get_node(undo, node_ac, &info) && !info.on_active_path);

    /* Normal undo/redo now follows branch "ab". */
    assert(editor_undo_undo(undo, text, NULL));
    expect_text(text, "a");
    assert(editor_undo_redo(undo, text, NULL));
    expect_text(text, "ab");

    /* Jump to root 0, then back to "acd", and verify coalesced typing does not mutate branch point. */
    assert(editor_undo_jump_to(undo, text, 0u, NULL));
    expect_text(text, "");
    assert(editor_undo_jump_to(undo, text, node_acd, NULL));
    expect_text(text, "acd");
    assert(editor_undo_jump_to(undo, text, node_a, NULL));
    expect_text(text, "a");
    replace(undo, text, EDITOR_EDIT_TYPING, 1, 0, "X");
    expect_text(text, "aX");
    assert(editor_undo_node_count(undo) == 6u);
    assert(editor_undo_get_node(undo, node_a, &info) && info.child_count == 3u);
    assert(editor_undo_jump_to(undo, text, node_ab, NULL));
    expect_text(text, "ab");

    /* Clear resets tree back to root node 0. */
    editor_undo_clear(undo);
    assert(editor_undo_node_count(undo) == 1u);
    assert(editor_undo_current_node(undo) == 0u);
    assert(!editor_undo_can_undo(undo) && !editor_undo_can_redo(undo));
    assert(editor_undo_node_count(NULL) == 0u);
    assert(editor_undo_current_node(NULL) == 0u);
    struct editor_undo_change ch;
    assert(!editor_undo_applied(NULL, false, 0, &ch));
    assert(!editor_undo_applied(undo, false, 0, NULL));

    editor_undo_destroy(undo);
    editor_text_destroy(text);
}

int main(void)
{
    test_typing_group();
    test_grouped_insertions();
    test_grouped_replacements();
    test_disjoint_runs();
    test_join();
    test_join_coalesced_runs();
    test_break();
    test_delete_runs();
    test_long_runs();
    test_groups_stay_apart();
    test_replace_and_undo();
    test_modified_state();
    test_redo_cleared();
    test_branching_undo_tree();
    printf("PASS: editor undo tests\n");
    return 0;
}
