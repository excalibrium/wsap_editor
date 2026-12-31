#define _GNU_SOURCE

#include "editor/document.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "editor/encoding.h"
#include "editor/file.h"
#include "editor/multicursor.h"
#include "editor/undo.h"

struct editor_document {
    struct editor_text *text;
    struct editor_undo *undo;
    char *path;
    /* The file state and the base text hash at the last load or save. */
    struct editor_file_state base;
    uint64_t base_hash;
    /* Plain UTF-8 retains the exact file bytes in the original text buffer.
     * Only a recovery journal needs their checksum. */
    bool base_hash_pending;
    /* The byte length of the base text after decode. The journal replay
     * starts from that text, not from the file bytes. */
    uint64_t base_length;
    struct editor_journal *journal;
    char *journal_path;
    bool journal_ok;
    /* How the file holds the text. The document text stays UTF-8. */
    struct editor_encoding_info encoding;
    struct editor_encoding_info saved_encoding;
    /* Unedited bytes at both ends since the last UTF-8 validation. */
    size_t utf8_prefix;
    size_t utf8_suffix;
    /* The load lost bytes of the file, and no save wrote the text yet. */
    bool lossy;
    /* The file starts with a UTF-8 byte order mark, but it is not UTF-8. */
    bool mark_ignored;
    bool read_only;
    /* The active snippet state that follows text changes. */
    struct wsap_snippets *snippets;
    struct editor_marks *marks;
    /* The count of text changes. */
    uint64_t revision;
};

static void snippets_clear(struct editor_document *document)
{
    if (document->snippets)
        wsap_snippets_clear(document->snippets);
}

/* True when `bytes` start with a UTF-8 byte order mark, but `encoding` is not
 * UTF-8. The detection then ignored the mark. */
static bool ignores_mark(const char *bytes, size_t length,
                         struct editor_encoding_info encoding)
{
    return bytes && length >= 3 && memcmp(bytes, "\xEF\xBB\xBF", 3) == 0 &&
           encoding.encoding != EDITOR_ENCODING_UTF8;
}

static void journal_close(struct editor_document *document, bool remove)
{
    editor_journal_destroy(document->journal, remove);
    document->journal = NULL;
    document->journal_ok = false;
}

/* Starts a journal for the current base and text. */
static bool journal_start(struct editor_document *document, const char *path)
{
    if (document->base_hash_pending) {
        size_t length;
        const char *original = editor_text_original(document->text, &length);
        document->base_hash = editor_file_hash(original, length);
        document->base_hash_pending = false;
    }
    journal_close(document, true);
    free(document->journal_path);
    document->journal_path = NULL;
    struct editor_session session = {
        .path = document->path,
        .base = document->base,
        .base_hash = document->base_hash,
    };
    document->journal = editor_journal_create(path, &session);
    if (!document->journal)
        return false;
    document->journal_path = strdup(path);
    if (!document->journal_path) {
        journal_close(document, true);
        return false;
    }
    document->journal_ok = true;
    if (!editor_undo_modified(document->undo))
        return true;
    /* The text differs from the base text. One record makes the current text
     * recoverable. */
    size_t length = 0;
    char *text = editor_text_dup(document->text, &length);
    if (!text) {
        document->journal_ok = false;
        return false;
    }
    bool ok = editor_journal_edit(document->journal, 0, document->base_length,
                                  text, length);
    free(text);
    if (!ok)
        document->journal_ok = false;
    return ok;
}

static void journal_restart(struct editor_document *document)
{
    if (!document->journal_path) return;
    char *path = strdup(document->journal_path);
    if (path) {
        journal_start(document, path);
        free(path);
    } else {
        document->journal_ok = false;
    }
}

struct editor_document *editor_document_create(void)
{
    struct editor_document *document = calloc(1, sizeof(*document));
    if (!document)
        return NULL;
    document->text = editor_text_create();
    document->undo = editor_undo_create();
    if (!document->text || !document->undo) {
        editor_document_destroy(document);
        return NULL;
    }
    document->base_hash = editor_file_hash("", 0);
    return document;
}

struct editor_document *editor_document_create_snapshot(const char *text, size_t length)
{
    if (!text && length)
        return NULL;
    struct editor_document *document = editor_document_create();
    if (!document || !length)
        return document;
    if (!editor_text_set(document->text, text, length)) {
        editor_document_destroy(document);
        return NULL;
    }
    document->base_hash_pending = true;
    document->base_length = length;
    document->revision++;
    return document;
}

void editor_document_destroy(struct editor_document *document)
{
    if (!document)
        return;
    journal_close(document, false);
    while (document->marks) editor_document_track(NULL, document->marks);
    free(document->journal_path);
    editor_text_destroy(document->text);
    editor_undo_destroy(document->undo);
    free(document->path);
    free(document);
}

static bool open_document(struct editor_document *document, const char *path, bool allow_missing)
{
    if (!document)
        return false;
    if (!path) {
        /* A NULL path gives a new document with no file behind it. */
        if (!editor_text_set(document->text, "", 0))
            return false;
        snippets_clear(document);
        document->encoding = document->saved_encoding = (struct editor_encoding_info){0};
        document->lossy = false;
        document->mark_ignored = false;
        document->revision++;
        free(document->path);
        document->path = NULL;
        document->base = (struct editor_file_state){0};
        document->base_hash = editor_file_hash("", 0);
        document->base_hash_pending = false;
        document->base_length = 0;
        document->utf8_prefix = document->utf8_suffix = 0;
        editor_undo_clear(document->undo);
        journal_close(document, false);
        free(document->journal_path);
        document->journal_path = NULL;
        return true;
    }
    size_t length = 0;
    struct editor_file_state base = {0};
    char *bytes = editor_file_read_state(path, &length, &base);
    if (!bytes && (!allow_missing || errno != ENOENT))
        return false;
    struct editor_encoding_info encoding =
        editor_encoding_detect(bytes ? bytes : "", bytes ? length : 0);
    bool plain = encoding.encoding == EDITOR_ENCODING_UTF8 && !encoding.bom;
    bool ignored = ignores_mark(bytes, length, encoding);
    uint64_t hash = plain ? 0 : editor_file_hash(bytes, length);
    size_t text_length = length;
    bool lossy = false;
    if (encoding.encoding != EDITOR_ENCODING_UTF8) {
        char *decoded = editor_encoding_decode(bytes, length, encoding, &text_length, &lossy);
        free(bytes);
        if (!decoded) return false;
        bytes = decoded;
    } else if (encoding.bom) {
        text_length -= 3;
        memmove(bytes, bytes + 3, text_length + 1);
    }
    char *new_path = strdup(path);
    if (!new_path || !editor_text_take(document->text, bytes, text_length)) {
        free(new_path);
        free(bytes);
        return false;
    }
    snippets_clear(document);
    document->revision++;
    document->encoding = document->saved_encoding = encoding;
    document->lossy = lossy;
    document->mark_ignored = ignored;
    free(document->path);
    document->path = new_path;
    document->base = base;
    document->base_hash_pending = plain;
    document->base_hash = hash;
    document->base_length = text_length;
    document->utf8_prefix = document->utf8_suffix = text_length;
    editor_undo_clear(document->undo);
    journal_restart(document);
    return true;
}

bool editor_document_open(struct editor_document *document, const char *path)
{
    return open_document(document, path, true);
}

bool editor_document_reload(struct editor_document *document)
{
    return document && document->path && open_document(document, document->path, false);
}

bool editor_document_moved(struct editor_document *document, const char *new_path)
{
    if (!document || !document->path || !new_path || !*new_path) return false;
    char *copy = strdup(new_path);
    if (!copy) return false;
    free(document->path);
    document->path = copy;
    journal_restart(document);
    return true;
}

uint64_t editor_document_revision(const struct editor_document *document)
{
    return document ? document->revision : 0;
}

const char *editor_document_path(const struct editor_document *document)
{
    return document ? document->path : NULL;
}

const struct editor_text *editor_document_text(const struct editor_document *document)
{
    return document ? document->text : NULL;
}

void editor_document_track(struct editor_document *document, struct editor_marks *marks)
{
    if (!marks || marks->document == document) return;
    if (marks->document) {
        struct editor_marks **link = &marks->document->marks;
        while (*link != marks) link = &(*link)->next;
        *link = marks->next;
    }
    marks->document = document;
    marks->next = document ? document->marks : NULL;
    if (document) document->marks = marks;
}

static void move_marks(struct editor_document *document, uint64_t offset, uint64_t remove,
                       uint64_t insert)
{
    for (struct editor_marks *marks = document->marks; marks; marks = marks->next) {
        for (size_t i = 0; i < marks->count; ++i) {
            uint64_t *mark = &marks->offsets[i];
            if (!remove && *mark == offset && i < marks->stay) continue;
            if (*mark >= offset + remove) *mark = *mark - remove + insert;
            else if (*mark > offset) *mark = offset;
        }
    }
}

/* Edits at one offset collapse into a single group. Only its last edit can
 * remove bytes; the others are inserts at the same offset. `append` is the
 * last edit's insert length when it removes bytes, and `anchor` is the final
 * offset of a staying mark that collapses at this offset. */
struct mark_group {
    uint64_t offset, inserts, remove, append;
    uint64_t inserted_before, removed_before;
    uint64_t anchor;
};

static size_t build_mark_groups(const struct editor_replacement *items, size_t count,
                                struct mark_group *groups)
{
    size_t group_count = 0;
    uint64_t inserted = 0, removed = 0;
    for (size_t i = 0; i < count;) {
        uint64_t offset = items[i].offset;
        uint64_t inserts = 0;
        while (i < count && items[i].offset == offset) {
            if (!items[i].remove) inserts += items[i].length;
            ++i;
        }
        const struct editor_replacement *last = &items[i - 1];
        struct mark_group *group = &groups[group_count];
        uint64_t remove = last->remove;
        uint64_t append = remove ? last->length : 0;
        group->offset = offset;
        group->inserts = inserts;
        group->remove = remove;
        group->append = append;
        group->inserted_before = inserted;
        group->removed_before = removed;
        if (group_count && groups[group_count - 1].remove &&
            !groups[group_count - 1].append &&
            offset == groups[group_count - 1].offset + groups[group_count - 1].remove)
            group->anchor = groups[group_count - 1].anchor;
        else
            group->anchor = (offset - removed) + inserted;
        inserted += inserts + append;
        removed += remove;
        ++group_count;
    }
    return group_count;
}

/* Replays every replacement on each marks list at once. Each distinct edit
 * offset is one group; a binary search finds the last group before a mark and
 * the prefix sums of the inserted and removed bytes give the same result as
 * replaying the replacements in descending order with move_marks. */
static void move_marks_many(struct editor_document *document,
                            const struct editor_replacement *items, size_t count)
{
    if (!document->marks || !count) return;
    enum { local_groups = 16 };
    struct mark_group local[local_groups];
    struct mark_group *groups = local;
    bool heap = count > local_groups;
    if (heap) {
        if (count > SIZE_MAX / sizeof(*groups)) {
            for (size_t i = count; i > 0; --i)
                move_marks(document, items[i - 1].offset, items[i - 1].remove,
                           items[i - 1].length);
            return;
        }
        groups = malloc(count * sizeof(*groups));
        if (!groups) {
            for (size_t i = count; i > 0; --i)
                move_marks(document, items[i - 1].offset, items[i - 1].remove,
                           items[i - 1].length);
            return;
        }
    }
    size_t group_count = build_mark_groups(items, count, groups);
    for (struct editor_marks *marks = document->marks; marks; marks = marks->next) {
        for (size_t i = 0; i < marks->count; ++i) {
            uint64_t *mark = &marks->offsets[i];
            uint64_t offset = *mark;
            bool stay = i < marks->stay;
            size_t lo = 0, hi = group_count;
            while (lo < hi) {
                size_t mid = lo + (hi - lo) / 2;
                if (groups[mid].offset < offset)
                    lo = mid + 1;
                else
                    hi = mid;
            }
            uint64_t moved = offset;
            if (!stay && lo < group_count && groups[lo].offset == offset)
                moved = offset + groups[lo].inserts;
            if (!lo) {
                *mark = moved;
                continue;
            }
            const struct mark_group *group = &groups[lo - 1];
            uint64_t end = group->offset + group->remove;
            bool collapse = false;
            if (group->remove) {
                if (stay)
                    collapse = group->append ? moved < end : moved <= end;
                else
                    collapse = moved < end;
            }
            if (collapse) {
                if (stay)
                    *mark = group->anchor;
                else
                    *mark = (group->offset - group->removed_before) +
                            group->inserted_before + group->inserts;
            } else {
                uint64_t inserted = group->inserted_before + group->inserts + group->append;
                uint64_t removed = group->removed_before + group->remove;
                *mark = (moved - removed) + inserted;
            }
        }
    }
    if (heap) free(groups);
}

/* Follows an undo or a redo change by change, so that a mark between two changes
 * stays at its text. */
static void move_marks_after(struct editor_document *document, bool redo)
{
    struct editor_undo_change change;
    for (size_t i = 0; document->marks && editor_undo_applied(document->undo, redo, i, &change); ++i)
        move_marks(document, change.offset, change.remove, change.insert);
}

void editor_document_set_snippets(struct editor_document *document,
                                  struct wsap_snippets *snippets)
{
    if (document)
        document->snippets = snippets;
}

struct editor_encoding_info editor_document_encoding(const struct editor_document *document)
{
    if (!document)
        return (struct editor_encoding_info){0};
    return document->encoding;
}

static bool same_encoding(struct editor_encoding_info a, struct editor_encoding_info b)
{
    return a.encoding == b.encoding && a.bom == b.bom;
}

void editor_document_set_encoding(struct editor_document *document,
                                 struct editor_encoding_info encoding)
{
    if (!document)
        return;
    if ((unsigned)encoding.encoding > EDITOR_ENCODING_WINDOWS_1252)
        return;
    if (encoding.encoding == EDITOR_ENCODING_LATIN1 || encoding.encoding == EDITOR_ENCODING_WINDOWS_1252)
        encoding.bom = false;
    if (!same_encoding(document->encoding, encoding)) {
        document->encoding = encoding;
        document->revision++;
    }
}

static void note_edit(struct editor_document *document, uint64_t total, uint64_t offset,
                      uint64_t remove, const char *insert, size_t insert_length,
                      bool update_marks)
{
    uint64_t after = total - offset - remove;
    if (offset < document->utf8_prefix)
        document->utf8_prefix = (size_t)offset;
    if (after < document->utf8_suffix)
        document->utf8_suffix = (size_t)after;
    if (document->snippets)
        wsap_snippets_adjust_edit(document->snippets, offset, remove, insert_length);
    if (update_marks)
        move_marks(document, offset, remove, insert_length);
    if (document->journal && document->journal_ok &&
        !editor_journal_edit(document->journal, offset, remove, insert, insert_length))
        document->journal_ok = false;
}

void editor_document_set_read_only(struct editor_document *document, bool read_only)
{
    if (document) document->read_only = read_only;
}

bool editor_document_read_only(const struct editor_document *document)
{
    return document && document->read_only;
}

bool editor_document_replace(struct editor_document *document, uint64_t offset,
                             uint64_t remove, const char *insert,
                             size_t insert_length)
{
    if (!document || document->read_only)
        return false;
    uint64_t total = editor_text_length(document->text);
    if (offset > total || remove > total - offset)
        return false;
    if (!editor_undo_replace(document->undo, document->text, EDITOR_EDIT_TYPING,
                             offset, remove, insert, insert_length))
        return false;
    note_edit(document, total, offset, remove, insert, insert_length, true);
    document->revision++;
    return true;
}

bool editor_document_insert(struct editor_document *document, uint64_t offset,
                            const char *bytes, size_t length)
{
    return editor_document_replace(document, offset, 0, bytes, length);
}

bool editor_document_replace_many(struct editor_document *document,
                                 const struct editor_replacement *items, size_t count)
{
    if (!document || document->read_only) return false;
    uint64_t total = editor_text_length(document->text);
    if (!editor_undo_replace_many(document->undo, document->text, items, count)) return false;
    /* Replay the same descending offsets for snippets and journal recovery. */
    for (size_t i = count; i > 0; --i) {
        const struct editor_replacement *item = &items[i - 1];
        note_edit(document, total, item->offset, item->remove, item->bytes, item->length,
                  false);
        total = total - item->remove + item->length;
    }
    move_marks_many(document, items, count);
    document->revision++;
    return true;
}

bool editor_document_delete(struct editor_document *document, uint64_t offset,
                            uint64_t length)
{
    if (!document || document->read_only)
        return false;
    uint64_t total = editor_text_length(document->text);
    if (offset > total || length > total - offset)
        return false;
    if (!editor_undo_replace(document->undo, document->text, EDITOR_EDIT_DELETE,
                             offset, length, NULL, 0))
        return false;
    note_edit(document, total, offset, length, NULL, 0, true);
    document->revision++;
    return true;
}

/* Journals the whole text as one edit. An undo and a redo change text that
 * the journal already holds, so one record per operation keeps the replay in
 * step with the document. */
static void journal_whole_text(struct editor_document *document,
                               uint64_t old_length)
{
    if (!document->journal || !document->journal_ok)
        return;
    size_t length = 0;
    char *text = editor_text_dup(document->text, &length);
    if (!text ||
        !editor_journal_edit(document->journal, 0, old_length, text, length))
        document->journal_ok = false;
    free(text);
}

void editor_document_break_undo(struct editor_document *document)
{
    if (document)
        editor_undo_break(document->undo);
}

size_t editor_document_mark_undo(struct editor_document *document)
{
    return document ? editor_undo_mark(document->undo) : 0u;
}

void editor_document_join_undo(struct editor_document *document, size_t mark)
{
    if (document) editor_undo_join(document->undo, mark);
}

bool editor_document_undo(struct editor_document *document,
                          struct editor_edit_range *range)
{
    if (!document || document->read_only)
        return false;
    uint64_t old_length = editor_text_length(document->text);
    struct editor_edit_range changed;
    if (!editor_undo_undo(document->undo, document->text, &changed))
        return false;
    if (range) *range = changed;
    move_marks_after(document, false);
    document->utf8_prefix = document->utf8_suffix = 0;
    snippets_clear(document);
    document->revision++;
    journal_whole_text(document, old_length);
    return true;
}

bool editor_document_redo(struct editor_document *document,
                          struct editor_edit_range *range)
{
    if (!document || document->read_only)
        return false;
    uint64_t old_length = editor_text_length(document->text);
    struct editor_edit_range changed;
    if (!editor_undo_redo(document->undo, document->text, &changed))
        return false;
    if (range) *range = changed;
    move_marks_after(document, true);
    document->utf8_prefix = document->utf8_suffix = 0;
    snippets_clear(document);
    document->revision++;
    journal_whole_text(document, old_length);
    return true;
}

bool editor_document_can_undo(const struct editor_document *document)
{
    return document && editor_undo_can_undo(document->undo);
}

bool editor_document_can_redo(const struct editor_document *document)
{
    return document && editor_undo_can_redo(document->undo);
}

bool editor_document_modified(const struct editor_document *document)
{
    return document && (editor_undo_modified(document->undo) ||
                        !same_encoding(document->encoding, document->saved_encoding));
}

bool editor_document_lossy(const struct editor_document *document)
{
    return document && document->lossy;
}

bool editor_document_mark_ignored(const struct editor_document *document)
{
    return document && document->mark_ignored;
}

void editor_document_accept_loss(struct editor_document *document)
{
    if (document)
        document->lossy = false;
}

static bool valid_utf8(const struct editor_document *document, const char *text, size_t length)
{
    size_t start = document->utf8_prefix < length ? document->utf8_prefix : length;
    size_t end = document->utf8_suffix <= length ? length - document->utf8_suffix : 0;
    if (start == length && !end)
        return true;
    /* Byte edits may split a character. Include the last character of the
     * prefix and any continuation bytes at the start of the suffix. */
    if (start) {
        start--;
        while (start && ((unsigned char)text[start] & 0xc0u) == 0x80u)
            start--;
    }
    while (end < length && ((unsigned char)text[end] & 0xc0u) == 0x80u)
        end++;
    if (end <= start)
        return true;
    return editor_encoding_utf8_valid(text + start, end - start);
}

static bool save_document(struct editor_document *document,
                          const struct editor_file_state *expected)
{
    if (!document || !document->path)
        return false;
    if (document->lossy) {
        errno = EILSEQ;
        return false;
    }
    size_t length = 0;
    char *text = editor_text_dup(document->text, &length);
    if (!text)
        return false;
    size_t file_length = length;
    char *file_bytes = text;
    bool direct = document->encoding.encoding == EDITOR_ENCODING_UTF8 &&
                  !document->encoding.bom && valid_utf8(document, text, length);
    if (!direct) {
        file_bytes = editor_encoding_encode(text, length, document->encoding, &file_length);
        free(text);
        if (!file_bytes)
            return false;
    }
    struct editor_file_state state;
    bool ok = editor_file_save_checked(document->path, file_bytes, file_length, expected, &state);
    int error = errno;
    if (ok) {
        document->mark_ignored = ignores_mark(file_bytes, file_length,
                                              document->encoding);
        document->base = state;
        document->saved_encoding = document->encoding;
        document->base_hash_pending = direct;
        if (direct) {
            editor_text_rebase(document->text, file_bytes);
            file_bytes = NULL;
            document->utf8_prefix = document->utf8_suffix = length;
        } else {
            document->base_hash = editor_file_hash(file_bytes, file_length);
        }
        document->base_length = length;
        editor_undo_mark_saved(document->undo);
        /* The saved group ends here. An edit after the save is a new change
         * that the modified flag reports. */
        editor_undo_break(document->undo);
        journal_restart(document);
    }
    free(file_bytes);
    if (!ok) errno = error;
    return ok;
}

bool editor_document_save(struct editor_document *document)
{
    return document && save_document(document, &document->base);
}

bool editor_document_save_confirmed(struct editor_document *document,
                                    const struct editor_file_state *confirmed)
{
    return confirmed && save_document(document, confirmed);
}

static bool save_as(struct editor_document *document, const char *path,
                    const struct editor_file_state *expected)
{
    if (!document || !path || !*path) {
        errno = EINVAL;
        return false;
    }
    char *copy = strdup(path);
    if (!copy) {
        errno = ENOMEM;
        return false;
    }
    char *old = document->path;
    document->path = copy;
    if (save_document(document, expected)) {
        free(old);
        return true;
    }
    int error = errno;
    free(copy);
    document->path = old;
    errno = error;
    return false;
}

bool editor_document_save_as(struct editor_document *document, const char *path)
{
    return save_as(document, path, NULL);
}

bool editor_document_save_as_checked(struct editor_document *document,
                                     const char *path,
                                     const struct editor_file_state *expected)
{
    if (!expected) {
        errno = EINVAL;
        return false;
    }
    return save_as(document, path, expected);
}

bool editor_document_disk_changed(const struct editor_document *document)
{
    if (!document || !document->path)
        return false;
    return editor_file_check(&document->base, document->path) !=
           EDITOR_FILE_UNCHANGED;
}

bool editor_document_journal_attach(struct editor_document *document,
                                    const char *path)
{
    if (!document || !path)
        return false;
    return journal_start(document, path);
}

void editor_document_journal_detach(struct editor_document *document)
{
    if (!document)
        return;
    journal_close(document, false);
    free(document->journal_path);
    document->journal_path = NULL;
}

void editor_document_journal_commit(struct editor_document *document)
{
    if (!document)
        return;
    journal_close(document, true);
    free(document->journal_path);
    document->journal_path = NULL;
}

bool editor_document_journal_cursor(struct editor_document *document,
                                    uint64_t caret, uint64_t anchor)
{
    if (!document || !document->journal || !document->journal_ok)
        return false;
    if (!editor_journal_cursor(document->journal, caret, anchor)) {
        document->journal_ok = false;
        return false;
    }
    return true;
}

bool editor_document_journal_ok(const struct editor_document *document)
{
    return document && (!document->journal || document->journal_ok);
}

enum editor_journal_result editor_document_restore(struct editor_document *document,
                                                   const char *path,
                                                   uint64_t *caret,
                                                   uint64_t *anchor)
{
    if (!document || !path)
        return EDITOR_JOURNAL_ERROR;
    struct editor_recovery recovery = {0};
    enum editor_journal_result result = editor_journal_replay(path, &recovery);
    if (result != EDITOR_JOURNAL_OK) {
        editor_recovery_destroy(&recovery);
        return result;
    }
    if (!editor_text_take(document->text, recovery.text, recovery.length)) {
        editor_recovery_destroy(&recovery);
        return EDITOR_JOURNAL_ERROR;
    }
    recovery.text = NULL;
    document->revision++;
    document->utf8_prefix = document->utf8_suffix = 0;
    snippets_clear(document);
    free(document->path);
    document->path = recovery.path;
    recovery.path = NULL;
    document->base = (struct editor_file_state){0};
    if (document->path)
        editor_file_state_get(document->path, &document->base);
    /* Keep the encoding of the file, so a save writes the same bytes. */
    document->encoding = document->saved_encoding = recovery.encoding;
    document->lossy = recovery.lossy;
    document->mark_ignored = recovery.mark_ignored;
    document->base_hash = recovery.base_hash;
    document->base_hash_pending = false;
    document->base_length = recovery.base_length;
    editor_undo_clear(document->undo);
    /* Compare the recovered text with the base text. The base file hash
     * covers the file bytes, and a byte order mark or an encoding change
     * makes those bytes differ from the text. */
    if (editor_file_hash(editor_text_original(document->text, NULL), recovery.length) !=
        recovery.base_text_hash)
        editor_undo_mark_modified(document->undo);
    if (caret)
        *caret = recovery.caret;
    if (anchor)
        *anchor = recovery.anchor;
    journal_restart(document);
    editor_recovery_destroy(&recovery);
    return EDITOR_JOURNAL_OK;
}
