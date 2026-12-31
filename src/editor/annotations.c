#define _GNU_SOURCE

#include "editor/annotations.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* Two servers can publish the same source label, or several labels each. */
struct diagnostic_entry {
    struct editor_diagnostic diagnostic;
    uint64_t provider;
};

struct editor_diagnostics {
    struct diagnostic_entry *items;
    size_t by_severity[EDITOR_SEVERITY_HINT + 1];
    size_t count;
    size_t capacity;
    uint64_t generation;
};

static char *string_copy(const char *text)
{
    if (!text)
        return NULL;
    size_t length = strlen(text);
    char *copy = malloc(length + 1);
    if (!copy)
        return NULL;
    memcpy(copy, text, length + 1);
    return copy;
}

struct editor_diagnostics *editor_diagnostics_create(void)
{
    return calloc(1, sizeof(struct editor_diagnostics));
}

static void diagnostic_free(struct editor_diagnostic *diagnostic)
{
    free((char *)diagnostic->source);
    free((char *)diagnostic->message);
    free((char *)diagnostic->code);
    free((char *)diagnostic->code_url);
    diagnostic->source = NULL;
    diagnostic->message = NULL;
    diagnostic->code = NULL;
    diagnostic->code_url = NULL;
}

void editor_diagnostics_clear(struct editor_diagnostics *diagnostics)
{
    if (!diagnostics)
        return;
    if (diagnostics->count == 0)
        return;
    for (size_t i = 0; i < diagnostics->count; i++)
        diagnostic_free(&diagnostics->items[i].diagnostic);
    diagnostics->count = 0;
    memset(diagnostics->by_severity, 0, sizeof(diagnostics->by_severity));
    diagnostics->generation++;
}

static void remove_diagnostics(struct editor_diagnostics *diagnostics,
                               const char *source, uint64_t provider)
{
    size_t kept = 0;
    for (size_t i = 0; i < diagnostics->count; i++) {
        struct editor_diagnostic *item = &diagnostics->items[i].diagnostic;
        if (source ? item->source && strcasecmp(item->source, source) == 0
                   : diagnostics->items[i].provider == provider) {
            diagnostics->by_severity[item->severity]--;
            diagnostic_free(item);
        } else
            diagnostics->items[kept++] = diagnostics->items[i];
    }
    if (kept != diagnostics->count) {
        diagnostics->count = kept;
        diagnostics->generation++;
    }
}

void editor_diagnostics_remove_source(struct editor_diagnostics *diagnostics,
                                      const char *source)
{
    if (diagnostics && source) remove_diagnostics(diagnostics, source, 0);
}

static bool reserve_diagnostics(struct editor_diagnostics *diagnostics, size_t count)
{
    if (count <= diagnostics->capacity) return true;
    if (count > SIZE_MAX / sizeof(*diagnostics->items)) return false;
    size_t capacity = diagnostics->capacity ? diagnostics->capacity : 16u;
    while (capacity < count && capacity <= SIZE_MAX / 2 / sizeof(*diagnostics->items)) {
        capacity *= 2u;
    }
    if (capacity < count) capacity = count;
    struct diagnostic_entry *grown = realloc(diagnostics->items, capacity * sizeof(*grown));
    if (!grown) return false;
    diagnostics->items = grown;
    diagnostics->capacity = capacity;
    return true;
}

bool editor_diagnostics_replace_provider(struct editor_diagnostics *diagnostics,
                                         uint64_t provider, struct editor_diagnostics *report)
{
    if (!diagnostics || !provider || diagnostics == report) return false;
    size_t count = report ? report->count : 0;
    if (!reserve_diagnostics(diagnostics, diagnostics->count + count)) return false;
    remove_diagnostics(diagnostics, NULL, provider);
    if (count) {
        for (size_t i = 0; i < count; ++i) {
            report->items[i].provider = provider;
            diagnostics->items[diagnostics->count++] = report->items[i];
        }
        diagnostics->generation++;
        for (size_t i = 0; i <= EDITOR_SEVERITY_HINT; ++i) {
            diagnostics->by_severity[i] += report->by_severity[i];
            report->by_severity[i] = 0;
        }
        report->count = 0;
        report->generation++;
    }
    return true;
}

void editor_diagnostics_destroy(struct editor_diagnostics *diagnostics)
{
    if (!diagnostics)
        return;
    editor_diagnostics_clear(diagnostics);
    free(diagnostics->items);
    free(diagnostics);
}

bool editor_diagnostics_add(struct editor_diagnostics *diagnostics,
                            const struct editor_diagnostic *diagnostic)
{
    if (!diagnostics || !diagnostic || (unsigned)diagnostic->severity > EDITOR_SEVERITY_HINT)
        return false;
    if (!reserve_diagnostics(diagnostics, diagnostics->count + 1)) return false;
    struct editor_diagnostic copy = *diagnostic;
    copy.source = string_copy(diagnostic->source);
    copy.message = string_copy(diagnostic->message);
    copy.code = string_copy(diagnostic->code);
    copy.code_url = string_copy(diagnostic->code_url);
    if ((diagnostic->source && !copy.source) || (diagnostic->message && !copy.message) ||
        (diagnostic->code && !copy.code) || (diagnostic->code_url && !copy.code_url)) {
        diagnostic_free(&copy);
        return false;
    }
    diagnostics->items[diagnostics->count++] = (struct diagnostic_entry){ .diagnostic = copy };
    diagnostics->by_severity[copy.severity]++;
    diagnostics->generation++;
    return true;
}

uint64_t editor_diagnostics_generation(const struct editor_diagnostics *diagnostics)
{
    return diagnostics ? diagnostics->generation : 0u;
}

size_t editor_diagnostics_count(const struct editor_diagnostics *diagnostics)
{
    return diagnostics ? diagnostics->count : 0;
}

bool editor_diagnostics_get(const struct editor_diagnostics *diagnostics, size_t index,
                            struct editor_diagnostic *diagnostic)
{
    if (!diagnostics || index >= diagnostics->count)
        return false;
    if (diagnostic)
        *diagnostic = diagnostics->items[index].diagnostic;
    return true;
}

bool editor_diagnostics_at(const struct editor_diagnostics *diagnostics, uint64_t offset,
                           struct editor_diagnostic *diagnostic)
{
    if (!diagnostics)
        return false;
    for (size_t i = 0; i < diagnostics->count; i++) {
        const struct editor_diagnostic *item = &diagnostics->items[i].diagnostic;
        if (offset == item->range.start ||
            (offset > item->range.start && offset - item->range.start < item->range.length)) {
            if (diagnostic)
                *diagnostic = *item;
            return true;
        }
    }
    return false;
}

size_t editor_diagnostics_count_severity(const struct editor_diagnostics *diagnostics,
                                         enum editor_severity severity)
{
    return diagnostics && (unsigned)severity <= EDITOR_SEVERITY_HINT
        ? diagnostics->by_severity[severity] : 0;
}

struct editor_folds {
    struct editor_fold_range *items;
    uint64_t revision;
    bool unsorted;
    size_t count;
    size_t capacity;
};

struct editor_folds *editor_folds_create(void)
{
    return calloc(1, sizeof(struct editor_folds));
}

void editor_folds_clear(struct editor_folds *folds)
{
    if (!folds)
        return;
    for (size_t i = 0; i < folds->count; i++)
        free((char *)folds->items[i].label);
    folds->count = 0;
    folds->unsorted = false;
}

void editor_folds_destroy(struct editor_folds *folds)
{
    if (!folds)
        return;
    editor_folds_clear(folds);
    free(folds->items);
    free(folds);
}

bool editor_folds_add(struct editor_folds *folds, uint32_t start_line,
                      uint32_t end_line, const char *label)
{
    if (!folds || start_line > end_line)
        return false;
    if (folds->count == folds->capacity) {
        if (folds->capacity > SIZE_MAX / 2u / sizeof(*folds->items))
            return false;
        size_t capacity = folds->capacity ? folds->capacity * 2u : 16u;
        struct editor_fold_range *grown =
            realloc(folds->items, capacity * sizeof(*grown));
        if (!grown)
            return false;
        folds->items = grown;
        folds->capacity = capacity;
    }
    char *copy = string_copy(label);
    if (label && !copy)
        return false;
    if (folds->count) {
        const struct editor_fold_range *prev = &folds->items[folds->count - 1];
        if (start_line <= prev->start_line || end_line <= prev->end_line)
            folds->unsorted = true;
    }
    ++folds->revision;
    folds->items[folds->count++] = (struct editor_fold_range){
        .start_line = start_line,
        .end_line = end_line,
        .label = copy,
    };
    return true;
}

size_t editor_folds_count(const struct editor_folds *folds)
{
    return folds ? folds->count : 0;
}

uint64_t editor_folds_revision(const struct editor_folds *folds)
{
    return folds && folds->count ? folds->revision : 0;
}

bool editor_folds_get(const struct editor_folds *folds, size_t index,
                      struct editor_fold_range *range)
{
    if (!folds || index >= folds->count)
        return false;
    if (range)
        *range = folds->items[index];
    return true;
}

static size_t fold_lower_bound(const struct editor_folds *folds, uint32_t line)
{
    size_t lo = 0, hi = folds->count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (folds->items[mid].start_line < line) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

static size_t fold_at(const struct editor_folds *folds, uint32_t line)
{
    if (!folds) return SIZE_MAX;
    if (folds->unsorted) {
        for (size_t i = 0; i < folds->count; ++i)
            if (folds->items[i].start_line == line) return i;
        return SIZE_MAX;
    }
    size_t i = fold_lower_bound(folds, line);
    return i < folds->count && folds->items[i].start_line == line ? i : SIZE_MAX;
}

bool editor_folds_starting(const struct editor_folds *folds, uint32_t line, uint32_t *end)
{
    size_t i = fold_at(folds, line);
    if (i == SIZE_MAX) return false;
    if (end) *end = folds->items[i].end_line;
    return true;
}

bool editor_folds_hidden(const struct editor_folds *folds, uint32_t line)
{
    if (!folds) return false;
    if (!folds->unsorted) {
        /* After normalization, end lines increase with start lines. */
        size_t i = fold_lower_bound(folds, line);
        return i && line <= folds->items[i - 1].end_line;
    }
    for (size_t i = 0; i < folds->count; i++) {
        const struct editor_fold_range *range = &folds->items[i];
        if (line > range->start_line && line <= range->end_line)
            return true;
    }
    return false;
}

bool editor_folds_remove_start(struct editor_folds *folds, uint32_t line)
{
    size_t i = fold_at(folds, line);
    if (i == SIZE_MAX) return false;
    free((char *)folds->items[i].label);
    --folds->count;
    memmove(folds->items + i, folds->items + i + 1, (folds->count - i) * sizeof(*folds->items));
    ++folds->revision;
    return true;
}

bool editor_folds_remove(struct editor_folds *folds, uint32_t first, uint32_t last,
                         bool contained_only)
{
    if (!folds || first > last) return false;
    size_t kept = 0;
    for (size_t i = 0; i < folds->count; ++i) {
        const struct editor_fold_range *r = &folds->items[i];
        bool remove = contained_only ? r->start_line >= first && r->end_line <= last
                                     : r->start_line <= last && r->end_line >= first;
        if (remove) free((char *)r->label);
        else folds->items[kept++] = *r;
    }
    if (kept == folds->count) return false;
    folds->count = kept;
    ++folds->revision;
    return true;
}

static int fold_compare(const void *a, const void *b)
{
    const struct editor_fold_range *left = a;
    const struct editor_fold_range *right = b;
    if (left->start_line != right->start_line)
        return left->start_line < right->start_line ? -1 : 1;
    if (left->end_line != right->end_line)
        return left->end_line > right->end_line ? -1 : 1;
    return 0;
}

void editor_folds_normalize(struct editor_folds *folds)
{
    if (!folds || !folds->unsorted) return;
    folds->unsorted = false;
    if (folds->count < 2) return;
    ++folds->revision;
    qsort(folds->items, folds->count, sizeof(*folds->items), fold_compare);
    size_t kept = 0;
    for (size_t i = 0; i < folds->count; i++) {
        struct editor_fold_range *range = &folds->items[i];
        /* Sorted by start ascending then end descending, so the last kept fold
         * always has the largest end line seen so far. */
        if (kept > 0 && range->end_line <= folds->items[kept - 1].end_line) {
            free((char *)range->label);
            continue;
        }
        folds->items[kept++] = *range;
    }
    folds->count = kept;
}
