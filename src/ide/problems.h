#ifndef WSAP_IDE_PROBLEMS_H
#define WSAP_IDE_PROBLEMS_H

#include "editor/annotations.h"
#include "ide/lsp/lsp.h"

/* One provider's diagnostics for a project file, in UTF-16 coordinates. */
struct wsap_problem_report {
    const char *path;
    uint64_t provider;
    bool pending; /* Apply on resume if the document stays unchanged. */
    size_t count;
    const wsap_lsp_diagnostic *items;
};

/* Reports for files on disk. Open documents supply their own live rows.
 * Initialize to zero. The severity counts exclude open files and paused updates. */
struct wsap_problems {
    struct wsap_problem_entry **buckets;
    size_t capacity, size;
    struct wsap_problem_entry *first, *last;
    size_t counts[4];
    size_t pending;
};

/* Converts a protocol severity to its editor equivalent. */
enum editor_severity wsap_problem_severity(int severity);

/* Borrows each report until the callback returns. Returning false stops traversal. */
typedef bool (*wsap_problem_visitor)(const struct wsap_problem_report *report, void *data);

/* Copies a report for a canonical path. An empty report clears the provider's
 * entries for this path. A paused update replaces any previous pending report.
 * Returns true if visible rows changed. A zero batch denotes a pushed report. */
bool wsap_problems_publish(struct wsap_problems *problems, const char *path, uint64_t provider,
                            const char *source, const wsap_lsp_diagnostic *items, size_t count,
                            bool open, bool paused, uint64_t batch);

/* Visits the reports for closed files in arrival order. Do not mutate the store
 * in the callback. */
void wsap_problems_visit(const struct wsap_problems *problems, wsap_problem_visitor visit, void *data);

/* Hides the reports for a newly opened file or restores them on its last close.
 * Visits the current and then the pending report when opening. Returns true on a change. */
bool wsap_problems_set_open(struct wsap_problems *problems, const char *path, bool open,
                            wsap_problem_visitor visit, void *data);

/* Applies outstanding reports that still match the files on disk. */
void wsap_problems_resume(struct wsap_problems *problems);

/* Removes obsolete reports from a completed workspace request. A zero batch
 * removes every report from the provider. Returns true if visible rows changed. */
bool wsap_problems_finish(struct wsap_problems *problems, uint64_t provider, uint64_t batch,
                          bool paused);

/* Removes reports for changed files at or below path. NULL checks all files.
 * Returns true if visible rows changed. */
bool wsap_problems_recheck(struct wsap_problems *problems, const char *path);

/* Releases reports and resets the store. */
void wsap_problems_clear(struct wsap_problems *problems);

#endif
