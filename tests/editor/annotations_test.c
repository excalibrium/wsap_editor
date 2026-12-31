#define _GNU_SOURCE
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "editor/annotations.h"

static void test_diagnostics(void)
{
    struct editor_diagnostics *diagnostics = editor_diagnostics_create();
    assert(diagnostics);
    assert(editor_diagnostics_count(diagnostics) == 0);

    char message[] = "unused variable";
    assert(editor_diagnostics_add(diagnostics,
                                  &(struct editor_diagnostic){
                                      .range = {10, 3},
                                      .severity = EDITOR_SEVERITY_WARNING,
                                      .source = "clang",
                                      .message = message,
                                      .code = "W1",
                                      .code_url = "https://x.io/w1",
                                  }));
    /* The set copies the message. */
    message[0] = 'X';
    assert(editor_diagnostics_add(diagnostics,
                                  &(struct editor_diagnostic){
                                      .range = {0, 5},
                                      .severity = EDITOR_SEVERITY_ERROR,
                                      .message = "syntax error",
                                  }));
    assert(editor_diagnostics_count(diagnostics) == 2);
    assert(editor_diagnostics_count_severity(diagnostics, EDITOR_SEVERITY_WARNING) == 1);
    assert(editor_diagnostics_count_severity(diagnostics, EDITOR_SEVERITY_ERROR) == 1);

    struct editor_diagnostic found;
    assert(editor_diagnostics_get(diagnostics, 0, &found));
    assert(strcmp(found.message, "unused variable") == 0);
    assert(strcmp(found.source, "clang") == 0);
    assert(strcmp(found.code, "W1") == 0 && strcmp(found.code_url, "https://x.io/w1") == 0);
    assert(!editor_diagnostics_get(diagnostics, 2, &found));

    /* A lookup by offset finds the range that holds it. */
    assert(editor_diagnostics_at(diagnostics, 11, &found));
    assert(found.severity == EDITOR_SEVERITY_WARNING);
    assert(!editor_diagnostics_at(diagnostics, 6, &found));

    editor_diagnostics_remove_source(diagnostics, "Clang");
    assert(editor_diagnostics_count(diagnostics) == 1);
    assert(editor_diagnostics_get(diagnostics, 0, &found));
    assert(strcmp(found.message, "syntax error") == 0 && !found.code);
    struct editor_diagnostics *report = editor_diagnostics_create();
    assert(report);
    struct editor_diagnostic item = { .range = { 9, 0 }, .source = "clang", .message = "first" };
    assert(editor_diagnostics_add(report, &item));
    assert(!editor_diagnostics_replace_provider(diagnostics, 0, report));
    assert(!editor_diagnostics_replace_provider(report, 1, report));
    assert(editor_diagnostics_replace_provider(diagnostics, 1, report));
    assert(editor_diagnostics_at(diagnostics, 9, &found));
    assert(strcmp(found.message, "first") == 0);
    assert(!editor_diagnostics_at(diagnostics, 10, &found));
    assert(!editor_diagnostics_count(report));
    item.message = "second";
    assert(editor_diagnostics_add(report, &item));
    assert(editor_diagnostics_replace_provider(diagnostics, 2, report));
    assert(editor_diagnostics_count(diagnostics) == 3);
    assert(!editor_diagnostics_count_severity(diagnostics, EDITOR_SEVERITY_WARNING));
    assert(editor_diagnostics_count_severity(diagnostics, EDITOR_SEVERITY_ERROR) == 3);
    assert(!editor_diagnostics_count_severity(report, EDITOR_SEVERITY_ERROR));
    item.severity = (enum editor_severity)99;
    assert(!editor_diagnostics_add(report, &item));
    assert(!editor_diagnostics_count_severity(report, item.severity));
    item.severity = EDITOR_SEVERITY_INFO;
    item.source = "clang-tidy";
    item.message = "updated";
    for (size_t i = 0; i < 25; ++i) assert(editor_diagnostics_add(report, &item));
    assert(editor_diagnostics_replace_provider(diagnostics, 1, report));
    editor_diagnostics_destroy(report);
    assert(editor_diagnostics_count(diagnostics) == 27);
    assert(editor_diagnostics_count_severity(diagnostics, EDITOR_SEVERITY_ERROR) == 2);
    assert(editor_diagnostics_count_severity(diagnostics, EDITOR_SEVERITY_INFO) == 25);
    assert(editor_diagnostics_get(diagnostics, 1, &found) && !strcmp(found.message, "second"));
    assert(editor_diagnostics_get(diagnostics, 2, &found) && !strcmp(found.message, "updated"));
    assert(editor_diagnostics_replace_provider(diagnostics, 1, NULL));
    assert(editor_diagnostics_count(diagnostics) == 2);
    assert(editor_diagnostics_replace_provider(diagnostics, 2, NULL));
    assert(editor_diagnostics_count(diagnostics) == 1);
    assert(!editor_diagnostics_count_severity(diagnostics, EDITOR_SEVERITY_INFO));
    editor_diagnostics_clear(diagnostics);
    assert(!editor_diagnostics_count_severity(diagnostics, EDITOR_SEVERITY_ERROR));
    assert(editor_diagnostics_count(diagnostics) == 0);
    editor_diagnostics_destroy(diagnostics);
}

static void test_folds(void)
{
    struct editor_folds *folds = editor_folds_create();
    assert(folds);
    assert(editor_folds_add(folds, 4, 9, "helper"));
    assert(editor_folds_add(folds, 12, 20, "main"));
    assert(editor_folds_add(folds, 9, 4, NULL) == false);
    assert(editor_folds_count(folds) == 2);

    /* The first line of a range stays. The lines inside hide. */
    assert(!editor_folds_hidden(folds, 4));
    assert(editor_folds_hidden(folds, 5));
    assert(editor_folds_hidden(folds, 9));
    assert(!editor_folds_hidden(folds, 10));

    struct editor_fold_range range;
    assert(editor_folds_get(folds, 1, &range));
    assert(range.start_line == 12 && range.end_line == 20);
    assert(strcmp(range.label, "main") == 0);
    assert(!editor_folds_get(folds, 2, &range));
    editor_folds_destroy(folds);
}

/* A range that another range holds is dropped. The order becomes the start
 * line. */
static void test_folds_normalize(void)
{
    struct editor_folds *folds = editor_folds_create();
    assert(folds);
    assert(editor_folds_add(folds, 10, 20, "outer"));
    assert(editor_folds_add(folds, 12, 14, "inner"));
    assert(editor_folds_add(folds, 1, 3, "first"));
    editor_folds_normalize(folds);
    assert(editor_folds_count(folds) == 2);
    struct editor_fold_range range;
    assert(editor_folds_get(folds, 0, &range));
    assert(strcmp(range.label, "first") == 0);
    assert(editor_folds_get(folds, 1, &range));
    assert(strcmp(range.label, "outer") == 0);

    /* Equal starts, overlapping spans, and nested folds normalize in O(N log N). */
    editor_folds_clear(folds);
    assert(editor_folds_add(folds, 10, 30, "a-outer"));
    assert(editor_folds_add(folds, 10, 15, "a-same-start"));
    assert(editor_folds_add(folds, 12, 25, "a-nested"));
    assert(editor_folds_add(folds, 20, 40, "b-overlap"));
    assert(editor_folds_add(folds, 25, 35, "b-nested"));
    assert(editor_folds_add(folds, 45, 50, "c-disjoint"));
    uint32_t end;
    assert(editor_folds_starting(folds, 10, &end) && end == 30);
    assert(editor_folds_hidden(folds, 28));
    editor_folds_normalize(folds);
    assert(editor_folds_count(folds) == 3);
    assert(editor_folds_hidden(folds, 20));
    assert(editor_folds_hidden(folds, 40));
    assert(!editor_folds_hidden(folds, 41));
    assert(editor_folds_starting(folds, 20, &end) && end == 40);
    assert(editor_folds_get(folds, 0, &range) && strcmp(range.label, "a-outer") == 0);
    assert(editor_folds_get(folds, 1, &range) && strcmp(range.label, "b-overlap") == 0);
    assert(editor_folds_get(folds, 2, &range) && strcmp(range.label, "c-disjoint") == 0);
    const char *label = range.label;
    uint64_t rev = editor_folds_revision(folds);
    assert(rev && !editor_folds_remove(folds, 15, 35, true));
    assert(!editor_folds_remove_start(folds, 15));
    assert(editor_folds_revision(folds) == rev);
    assert(editor_folds_remove(folds, 15, 40, true));
    assert(editor_folds_revision(folds) != rev);
    assert(editor_folds_count(folds) == 2 && editor_folds_hidden(folds, 30));
    assert(!editor_folds_hidden(folds, 31));
    assert(editor_folds_remove(folds, 30, 30, false));
    assert(editor_folds_get(folds, 0, &range) && range.label == label);
    assert(editor_folds_remove_start(folds, 45));
    assert(editor_folds_revision(folds) == 0);
    for (uint32_t i = 0; i < 4096; ++i)
        assert(editor_folds_add(folds, i * 3, i * 3 + 1, NULL));
    assert(editor_folds_remove_start(folds, 300));
    for (uint32_t i = 0; i < 4096 * 3; ++i) {
        assert(editor_folds_starting(folds, i, NULL) == (i % 3 == 0 && i != 300));
        assert(editor_folds_hidden(folds, i) == (i % 3 == 1 && i != 301));
    }
    editor_folds_destroy(folds);
}

int main(void)
{
    test_diagnostics();
    test_folds();
    test_folds_normalize();
    printf("editor annotations tests passed\n");
    return 0;
}
