#ifndef EDITOR_ANNOTATIONS_H
#define EDITOR_ANNOTATIONS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* A byte range of the text. Folding uses the line range of the file. */
struct editor_range {
    uint64_t start;
    uint64_t length;
};

/* How bad a diagnostic is. The value orders the severities. */
enum editor_severity {
    EDITOR_SEVERITY_ERROR = 0,
    EDITOR_SEVERITY_WARNING,
    EDITOR_SEVERITY_INFO,
    EDITOR_SEVERITY_HINT,
};

/* One problem of the text, such as a compiler error. */
struct editor_diagnostic {
    struct editor_range range;
    enum editor_severity severity;
    /* The source of the message, such as "clang". It can be NULL. */
    const char *source;
    const char *message;
    /* The rule or error code, such as "E0308", and the URL of its description.
     * Either can be NULL. */
    const char *code;
    const char *code_url;
};

/* A set of diagnostics. The set copies the strings that it is given. */
struct editor_diagnostics;

/* Returns an empty set or NULL if allocation fails. */
struct editor_diagnostics *editor_diagnostics_create(void);
/* Frees the set and all its copied strings. Accepts NULL. */
void editor_diagnostics_destroy(struct editor_diagnostics *diagnostics);

/* Removes all diagnostics. */
void editor_diagnostics_clear(struct editor_diagnostics *diagnostics);
/* Removes the diagnostics whose source equals `source`, ignoring ASCII case. */
void editor_diagnostics_remove_source(struct editor_diagnostics *diagnostics,
                                      const char *source);
/* Moves report into the set, replacing the previous report from the same
 * nonzero provider. A NULL report removes that provider. Returns false and
 * leaves both sets unchanged on invalid input or allocation failure. */
bool editor_diagnostics_replace_provider(struct editor_diagnostics *diagnostics,
                                         uint64_t provider, struct editor_diagnostics *report);
/* Copies one diagnostic. Returns false for an invalid severity, a NULL argument,
 * or allocation failure. */
bool editor_diagnostics_add(struct editor_diagnostics *diagnostics,
                            const struct editor_diagnostic *diagnostic);
/* Returns the number of diagnostics across all providers, or zero for NULL. */
size_t editor_diagnostics_count(const struct editor_diagnostics *diagnostics);
/* Reads one diagnostic. Returns false past the last one. */
bool editor_diagnostics_get(const struct editor_diagnostics *diagnostics, size_t index,
                            struct editor_diagnostic *diagnostic);
/* Returns the first diagnostic covering offset. A zero-length diagnostic
 * matches only its start. Returns false when no diagnostic matches. */
bool editor_diagnostics_at(const struct editor_diagnostics *diagnostics, uint64_t offset,
                           struct editor_diagnostic *diagnostic);
/* The number of diagnostics of one severity. */
size_t editor_diagnostics_count_severity(const struct editor_diagnostics *diagnostics,
                                         enum editor_severity severity);
/* Monotonic counter incremented whenever diagnostics are added or removed. */
uint64_t editor_diagnostics_generation(const struct editor_diagnostics *diagnostics);

/* One folded region. The first line stays and the lines inside it hide. */
struct editor_fold_range {
    uint32_t start_line;
    uint32_t end_line;
    /* The text that gives the region a name, such as a function name. */
    const char *label;
};

/* Stores the collapsed ranges of one view. */
struct editor_folds;

/* Creates an empty set of folds or returns NULL on allocation failure. */
struct editor_folds *editor_folds_create(void);
/* Releases the ranges, their labels, and the set. Accepts NULL. */
void editor_folds_destroy(struct editor_folds *folds);
/* Removes all folds and retains the storage for reuse. */
void editor_folds_clear(struct editor_folds *folds);
/* Copies the label and adds an inclusive range. Returns false if the range
 * is reversed or allocation fails. */
bool editor_folds_add(struct editor_folds *folds, uint32_t start_line,
                      uint32_t end_line, const char *label);
/* Returns the number of collapsed ranges. */
size_t editor_folds_count(const struct editor_folds *folds);
/* Returns zero for an empty set. Otherwise the value changes whenever
 * the ranges or their order change. */
uint64_t editor_folds_revision(const struct editor_folds *folds);
/* Returns false for an invalid index. A non-NULL range borrows its label
 * until removal or destruction. */
bool editor_folds_get(const struct editor_folds *folds, size_t index,
                      struct editor_fold_range *range);
/* Reports whether a fold starts on line and optionally writes its last line. */
bool editor_folds_starting(const struct editor_folds *folds, uint32_t line, uint32_t *end);
/* Returns true if a collapsed range hides line. The first line stays visible. */
bool editor_folds_hidden(const struct editor_folds *folds, uint32_t line);
/* Removes the first fold starting on line and reports whether it existed. */
bool editor_folds_remove_start(struct editor_folds *folds, uint32_t line);
/* Removes ranges intersecting [first, last], or only those contained in it
 * when contained_only is true. Returns whether any range was removed. */
bool editor_folds_remove(struct editor_folds *folds, uint32_t first, uint32_t last,
                         bool contained_only);
/* Sorts the ranges by start line and drops a range that another range holds. */
void editor_folds_normalize(struct editor_folds *folds);

#endif
