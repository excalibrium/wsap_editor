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
    if (count > SIZE_MAX - diagnostics->count) return false;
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
    if (diagnostics->count == SIZE_MAX) return false;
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
    /* The start of the first line and the end of the last line of each item. */
    struct editor_marks starts;
    struct editor_marks ends;
    uint64_t text_revision; /* The text that the lines of the items describe. */
};

static const struct editor_text *folds_text(const struct editor_folds *folds)
{
    return editor_document_text(folds->starts.document);
}

static void mark_fold(struct editor_folds *folds, size_t i)
{
    const struct editor_text *text = folds_text(folds);
    if (!text) return;
    uint64_t total = editor_text_length(text);
    struct editor_line line;
    folds->starts.offsets[i] = editor_text_line(text, folds->items[i].start_line, &line) ? line.start : total;
    folds->ends.offsets[i] = editor_text_line(text, folds->items[i].end_line, &line)
        ? line.start + line.length : total;
}

static void mark_folds(struct editor_folds *folds)
{
    folds->starts.count = folds->ends.count = folds->ends.stay = folds->count;
    folds->text_revision = editor_text_revision(folds_text(folds));
    for (size_t i = 0; i < folds->count; ++i) mark_fold(folds, i);
}

/* Returns false if the edits since revision left every line break in place. */
static bool lines_changed(const struct editor_text *text, uint64_t revision)
{
    struct editor_text_change change;
    uint32_t first, last;
    return !editor_text_change_since(text, revision, &change) ||
           change.removed_tail != change.old_end - change.start ||
           !editor_text_locate(text, change.start, &first, NULL) ||
           !editor_text_locate(text, change.new_end, &last, NULL) || first != last;
}

/* Edits only move the marks. The lines catch up when something reads them. */
static void follow_edits(struct editor_folds *folds)
{
    const struct editor_text *text = folds_text(folds);
    uint64_t revision = editor_text_revision(text), before = folds->text_revision;
    if (!text || !folds->count || before == revision) return;
    folds->text_revision = revision;
    if (!lines_changed(text, before)) return;
    uint64_t total = editor_text_length(text);
    size_t kept = 0;
    bool moved = false;
    for (size_t i = 0; i < folds->count; ++i) {
        struct editor_fold_range range = folds->items[i];
        uint64_t start = folds->starts.offsets[i], end = folds->ends.offsets[i];
        editor_text_locate(text, start < total ? start : total, &range.start_line, NULL);
        editor_text_locate(text, end < total ? end : total, &range.end_line, NULL);
        moved |= range.start_line != folds->items[i].start_line || range.end_line != folds->items[i].end_line;
        if (range.end_line <= range.start_line) {
            free((char *)range.label);
            continue;
        }
        if (kept && (range.start_line <= folds->items[kept - 1].start_line ||
                     range.end_line <= folds->items[kept - 1].end_line)) folds->unsorted = true;
        folds->starts.offsets[kept] = start;
        folds->ends.offsets[kept] = end;
        folds->items[kept++] = range;
    }
    folds->count = folds->starts.count = folds->ends.count = folds->ends.stay = kept;
    if (moved) ++folds->revision;
}

/* Prepares the folds for a read. A set of folds always comes from the heap, so
 * a const pointer to it can become writable again. */
static const struct editor_folds *settled(const struct editor_folds *folds)
{
    if (!folds || !folds->count) return NULL;
    struct editor_folds *own = (struct editor_folds *)folds;
    follow_edits(own);
    editor_folds_normalize(own);
    return own->count ? own : NULL;
}

struct editor_folds *editor_folds_create(void)
{
    return calloc(1, sizeof(struct editor_folds));
}

void editor_folds_track(struct editor_folds *folds, struct editor_document *document)
{
    if (!folds) return;
    follow_edits(folds);
    editor_document_track(document, &folds->starts);
    editor_document_track(document, &folds->ends);
    mark_folds(folds);
}

void editor_folds_clear(struct editor_folds *folds)
{
    if (!folds)
        return;
    for (size_t i = 0; i < folds->count; i++)
        free((char *)folds->items[i].label);
    folds->count = 0;
    folds->unsorted = false;
    mark_folds(folds);
}

void editor_folds_destroy(struct editor_folds *folds)
{
    if (!folds)
        return;
    editor_folds_clear(folds);
    editor_folds_track(folds, NULL);
    free(folds->starts.offsets);
    free(folds->ends.offsets);
    free(folds->items);
    free(folds);
}

static bool grow_folds(struct editor_folds *folds)
{
    if (folds->capacity > SIZE_MAX / 2u / sizeof(*folds->items))
        return false;
    size_t capacity = folds->capacity ? folds->capacity * 2u : 16u;
    struct editor_fold_range *items = realloc(folds->items, capacity * sizeof(*items));
    if (!items)
        return false;
    folds->items = items;
    struct editor_marks *marks[] = {&folds->starts, &folds->ends};
    for (size_t i = 0; i < 2; ++i) {
        uint64_t *offsets = realloc(marks[i]->offsets, capacity * sizeof(*offsets));
        if (!offsets)
            return false;
        marks[i]->offsets = offsets;
    }
    folds->capacity = capacity;
    return true;
}

bool editor_folds_add(struct editor_folds *folds, uint32_t start_line,
                      uint32_t end_line, const char *label)
{
    if (!folds || start_line > end_line)
        return false;
    follow_edits(folds);
    if (folds->count == folds->capacity && !grow_folds(folds))
        return false;
    char *copy = string_copy(label);
    if (label && !copy)
        return false;
    if (folds->count) {
        const struct editor_fold_range *prev = &folds->items[folds->count - 1];
        if (start_line <= prev->start_line || end_line <= prev->end_line)
            folds->unsorted = true;
    } else {
        folds->text_revision = editor_text_revision(folds_text(folds));
    }
    ++folds->revision;
    folds->items[folds->count] = (struct editor_fold_range){
        .start_line = start_line,
        .end_line = end_line,
        .label = copy,
    };
    mark_fold(folds, folds->count++);
    folds->starts.count = folds->ends.count = folds->ends.stay = folds->count;
    return true;
}

size_t editor_folds_count(const struct editor_folds *folds)
{
    folds = settled(folds);
    return folds ? folds->count : 0;
}

uint64_t editor_folds_revision(const struct editor_folds *folds)
{
    folds = settled(folds);
    return folds ? folds->revision : 0;
}

bool editor_folds_get(const struct editor_folds *folds, size_t index,
                      struct editor_fold_range *range)
{
    folds = settled(folds);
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
    folds = settled(folds);
    if (!folds) return SIZE_MAX;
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
    return editor_folds_first_line(folds, line) != line;
}

uint32_t editor_folds_first_line(const struct editor_folds *folds, uint32_t line)
{
    if (!(folds = settled(folds))) return line;
    /* End lines increase with start lines, and folds can overlap. */
    for (size_t i = fold_lower_bound(folds, line); i-- && line <= folds->items[i].end_line;)
        line = folds->items[i].start_line;
    return line;
}

uint32_t editor_folds_last_line(const struct editor_folds *folds, uint32_t line)
{
    if (!(folds = settled(folds))) return line;
    size_t i = fold_lower_bound(folds, line);
    if (i && line <= folds->items[i - 1].end_line) line = folds->items[i - 1].end_line;
    for (; i < folds->count && folds->items[i].start_line <= line; ++i)
        if (folds->items[i].end_line > line) line = folds->items[i].end_line;
    return line;
}

uint32_t editor_folds_row(const struct editor_folds *folds, uint32_t line)
{
    if (!(folds = settled(folds))) return line;
    uint32_t hidden = 0, counted = 0;
    for (size_t i = 0; i < folds->count && (uint64_t)folds->items[i].start_line + 1u < line; ++i) {
        uint64_t start = (uint64_t)folds->items[i].start_line + 1u;
        uint64_t end = (uint64_t)folds->items[i].end_line + 1u;
        if (start < counted) start = counted;
        if (end > line) end = line;
        if (end <= start) continue;
        hidden += (uint32_t)(end - start);
        counted = (uint32_t)end;
    }
    return line - hidden;
}

uint32_t editor_folds_line_at(const struct editor_folds *folds, uint32_t row)
{
    if (!(folds = settled(folds))) return row;
    uint64_t line = row, counted = 0;
    for (size_t i = 0; i < folds->count; ++i) {
        uint64_t start = (uint64_t)folds->items[i].start_line + 1u;
        uint64_t end = (uint64_t)folds->items[i].end_line + 1u;
        if (start < counted) start = counted;
        if (start > line) break;
        if (end <= start) continue;
        line += end - start;
        if (line > UINT32_MAX) return UINT32_MAX;
        counted = end;
    }
    return (uint32_t)line;
}

uint32_t editor_folds_step(const struct editor_folds *folds, uint32_t line, int64_t delta,
                           uint32_t lines)
{
    if (!lines) return 0;
    uint32_t last = editor_folds_row(folds, editor_folds_first_line(folds, lines - 1));
    uint32_t cur = editor_folds_row(folds, editor_folds_first_line(folds, line));
    if (cur > last) cur = last;
    uint32_t target;
    if (delta < 0) {
        uint64_t back = UINT64_C(0) - (uint64_t)delta;
        target = back >= cur ? 0 : cur - (uint32_t)back;
    } else {
        uint64_t fwd = (uint64_t)delta;
        target = fwd >= last - cur ? last : cur + (uint32_t)fwd;
    }
    return editor_folds_line_at(folds, target);
}

bool editor_folds_leave(const struct editor_folds *folds, const struct editor_text *text,
                        bool forward, uint64_t *offset)
{
    uint32_t line;
    if (!text || !offset || !(folds = settled(folds)) || !editor_text_locate(text, *offset, &line, NULL))
        return false;
    uint32_t first = editor_folds_first_line(folds, line);
    struct editor_line edge;
    if (first == line ||
        !editor_text_line(text, forward ? editor_folds_last_line(folds, line) : first + 1, &edge)) return false;
    *offset = !forward ? edge.start : edge.end > edge.start + edge.length ? edge.end - 1 : edge.end;
    return true;
}

void editor_folds_swap(struct editor_folds *folds, uint32_t first, uint32_t middle, uint32_t last)
{
    if (!folds || !folds->count || first > middle || middle > last) return;
    if (last == UINT32_MAX && middle == 0) return;
    for (size_t i = 0; i < folds->count; ++i) {
        struct editor_fold_range *range = &folds->items[i];
        if (range->start_line < first || range->start_line > last) continue;
        uint32_t by = range->start_line < middle ? last - middle + 1 : first - middle;
        range->start_line += by;
        range->end_line += by;
    }
    ++folds->revision;
    folds->unsorted = true;
    mark_folds(folds);
    editor_folds_normalize(folds);
}

bool editor_folds_remove_start(struct editor_folds *folds, uint32_t line)
{
    size_t i = fold_at(folds, line);
    if (i == SIZE_MAX) return false;
    free((char *)folds->items[i].label);
    --folds->count;
    memmove(folds->items + i, folds->items + i + 1, (folds->count - i) * sizeof(*folds->items));
    ++folds->revision;
    mark_folds(folds);
    return true;
}

bool editor_folds_remove(struct editor_folds *folds, uint32_t first, uint32_t last,
                         bool contained_only)
{
    if (!settled(folds) || first > last) return false;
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
    mark_folds(folds);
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
    if (!folds) return;
    follow_edits(folds);
    if (!folds->unsorted) return;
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
    mark_folds(folds);
}
