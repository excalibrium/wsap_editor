#define _GNU_SOURCE
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "editor/document.h"
#include "editor/file.h"

static void write_file(const char *path, const char *bytes, size_t length)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    assert(fd >= 0);
    assert(write(fd, bytes, length) == (ssize_t)length);
    assert(close(fd) == 0);
}

static void expect_file(const char *path, const char *expected)
{
    size_t length = 0;
    char *bytes = editor_file_read(path, &length);
    assert(bytes);
    assert(length == strlen(expected));
    assert(memcmp(bytes, expected, length) == 0);
    free(bytes);
}

/* Compares the file bytes with a range, so a NUL byte is no problem. */
static void expect_file_bytes(const char *path, const char *expected,
                              size_t expected_length)
{
    size_t length = 0;
    char *bytes = editor_file_read(path, &length);
    assert(bytes);
    assert(length == expected_length);
    assert(memcmp(bytes, expected, length) == 0);
    free(bytes);
}

static void expect_document(const struct editor_document *document,
                            const char *expected)
{
    const struct editor_text *text = editor_document_text(document);
    size_t length = strlen(expected);
    assert(editor_text_length(text) == length);
    char *copy = malloc(length + 1);
    assert(copy);
    assert(editor_text_copy(text, 0, length, copy) == length);
    assert(memcmp(copy, expected, length) == 0);
    free(copy);
}

static void test_save_and_reload(const char *directory)
{
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/save.txt", directory);
    struct editor_document *document = editor_document_create();
    assert(document);
    assert(editor_document_open(document, path));
    assert(editor_document_path(document));
    assert(strcmp(editor_document_path(document), path) == 0);
    assert(!editor_document_modified(document));
    assert(!editor_document_disk_changed(document));

    assert(editor_document_insert(document, 0, "one\ntwo\n", 8));
    assert(editor_document_modified(document));
    assert(editor_document_save(document));
    assert(!editor_document_modified(document));
    assert(!editor_document_disk_changed(document));
    expect_file(path, "one\ntwo\n");
    editor_document_destroy(document);

    document = editor_document_create();
    assert(editor_document_open(document, path));
    expect_document(document, "one\ntwo\n");
    assert(editor_text_line_count(editor_document_text(document)) == 3);
    assert(!editor_document_modified(document));
    assert(editor_document_reload(document));
    expect_document(document, "one\ntwo\n");
    editor_document_destroy(document);
    unlink(path);
}

static void test_crlf_round_trip(const char *directory)
{
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/crlf.txt", directory);
    write_file(path, "a\r\nb\r\n", 6);
    struct editor_document *document = editor_document_create();
    assert(document);
    assert(editor_document_open(document, path));
    const struct editor_text *text = editor_document_text(document);
    assert(editor_text_line_ending(text) == EDITOR_LINE_CRLF);
    assert(editor_text_crlf_count(text) == 2);
    assert(editor_text_line_count(text) == 3);
    assert(editor_document_save(document));
    expect_file(path, "a\r\nb\r\n");

    assert(editor_document_insert(document, 6, "x\n", 2));
    assert(editor_document_save(document));
    expect_file(path, "a\r\nb\r\nx\n");
    assert(editor_document_insert(document, 0, "\r\n", 2));
    assert(editor_document_save(document));
    expect_file(path, "\r\na\r\nb\r\nx\n");
    editor_document_destroy(document);
    unlink(path);
}

static void test_undo_groups(const char *directory)
{
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/undo.txt", directory);
    struct editor_document *document = editor_document_create();
    assert(document);
    assert(editor_document_open(document, path));
    assert(editor_document_insert(document, 0, "a", 1));
    assert(editor_document_insert(document, 1, "b", 1));
    assert(editor_document_insert(document, 2, "c", 1));
    expect_document(document, "abc");
    assert(editor_document_undo(document, NULL));
    expect_document(document, "");
    assert(editor_document_redo(document, NULL));
    expect_document(document, "abc");

    editor_document_break_undo(document);
    assert(editor_document_insert(document, 3, "d", 1));
    editor_document_break_undo(document);
    assert(editor_document_insert(document, 4, "e", 1));
    expect_document(document, "abcde");
    assert(editor_document_undo(document, NULL));
    expect_document(document, "abcd");
    assert(editor_document_undo(document, NULL));
    expect_document(document, "abc");
    assert(editor_document_undo(document, NULL));
    expect_document(document, "");
    assert(!editor_document_undo(document, NULL));
    editor_document_destroy(document);
    unlink(path);
}

/* A save closes the undo group. The next edit is a new change, so the
 * document reports that its text differs from the file. */
static void test_save_breaks_undo_group(const char *directory)
{
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/save-group.txt", directory);
    struct editor_document *document = editor_document_create();
    assert(document);
    assert(editor_document_open(document, path));
    assert(editor_document_insert(document, 0, "a", 1));
    assert(editor_document_save(document));
    assert(!editor_document_modified(document));

    /* The typing run continues at the end of the saved group. */
    assert(editor_document_insert(document, 1, "b", 1));
    expect_document(document, "ab");
    assert(editor_document_modified(document));
    assert(editor_document_save(document));
    editor_document_destroy(document);

    document = editor_document_create();
    assert(document);
    assert(editor_document_open(document, path));
    expect_document(document, "ab");
    editor_document_destroy(document);
    unlink(path);
}

static void test_external_change(const char *directory)
{
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/external.txt", directory);
    write_file(path, "one", 3);
    struct editor_document *document = editor_document_create();
    assert(document);
    assert(editor_document_open(document, path));
    assert(!editor_document_disk_changed(document));

    write_file(path, "one two", 7);
    assert(editor_document_disk_changed(document));
    assert(editor_document_reload(document));
    expect_document(document, "one two");
    assert(!editor_document_disk_changed(document));

    struct timespec times[2] = {
        { .tv_sec = time(NULL) + 10, .tv_nsec = 0 },
        { .tv_sec = time(NULL) + 10, .tv_nsec = 0 },
    };
    write_file(path, "other!!", 7);
    assert(utimensat(AT_FDCWD, path, times, 0) == 0);
    assert(editor_document_disk_changed(document));
    editor_document_destroy(document);
    unlink(path);
}

static void test_permissions(const char *directory)
{
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/mode.txt", directory);
    write_file(path, "x", 1);
    assert(chmod(path, 0640) == 0);
    struct editor_document *document = editor_document_create();
    assert(document);
    assert(editor_document_open(document, path));
    assert(editor_document_insert(document, 0, "y", 1));
    assert(editor_document_save(document));
    struct stat st;
    assert(stat(path, &st) == 0);
    assert((st.st_mode & 07777) == 0640);
    editor_document_destroy(document);
    unlink(path);
}

static void test_journal_restore(const char *directory)
{
    char path[PATH_MAX];
    char journal[PATH_MAX];
    snprintf(path, sizeof(path), "%s/restore.txt", directory);
    snprintf(journal, sizeof(journal), "%s/restore.journal", directory);
    write_file(path, "base\n", 5);

    struct editor_document *document = editor_document_create();
    assert(document);
    assert(editor_document_open(document, path));
    assert(editor_document_journal_attach(document, journal));
    assert(editor_document_journal_ok(document));
    assert(editor_document_insert(document, 0, "typed", 5));
    assert(editor_document_journal_cursor(document, 5, 2));
    expect_document(document, "typedbase\n");
    /* A crash keeps the journal and leaves the file alone. */
    editor_document_destroy(document);
    expect_file(path, "base\n");

    document = editor_document_create();
    uint64_t caret = 0;
    uint64_t anchor = 0;
    assert(editor_document_restore(document, journal, &caret, &anchor) ==
           EDITOR_JOURNAL_OK);
    assert(editor_document_path(document));
    assert(strcmp(editor_document_path(document), path) == 0);
    expect_document(document, "typedbase\n");
    assert(editor_document_modified(document));
    assert(caret == 5 && anchor == 2);
    assert(editor_document_save(document));
    expect_file(path, "typedbase\n");
    assert(!editor_document_modified(document));
    editor_document_destroy(document);
    assert(access(journal, F_OK) == 0);
    unlink(journal);
    unlink(path);
}

/* A delete keeps the journal on. A recovery after typing, a Backspace run,
 * a Delete run, and a range delete gives the live text. */
static void test_journal_restore_deletes(const char *directory)
{
    char path[PATH_MAX];
    char journal[PATH_MAX];
    snprintf(path, sizeof(path), "%s/deletes.txt", directory);
    snprintf(journal, sizeof(journal), "%s/deletes.journal", directory);
    write_file(path, "base\n", 5);

    struct editor_document *document = editor_document_create();
    assert(document);
    assert(editor_document_open(document, path));
    assert(editor_document_journal_attach(document, journal));
    assert(editor_document_insert(document, 0, "a", 1));
    assert(editor_document_insert(document, 1, "b", 1));
    assert(editor_document_insert(document, 2, "c", 1));
    assert(editor_document_insert(document, 3, "d", 1));
    expect_document(document, "abcdbase\n");
    /* A Backspace run at offset 4: d, then c. */
    assert(editor_document_delete(document, 3, 1));
    assert(editor_document_delete(document, 2, 1));
    /* A Delete run at offset 1: b, then a. */
    editor_document_break_undo(document);
    assert(editor_document_delete(document, 0, 1));
    assert(editor_document_delete(document, 0, 1));
    /* A range delete, as a cut of a selection does. */
    assert(editor_document_replace(document, 0, 2, NULL, 0));
    expect_document(document, "se\n");
    assert(editor_document_journal_ok(document));

    size_t live_length = 0;
    char *live = editor_text_dup(editor_document_text(document), &live_length);
    assert(live);
    editor_document_destroy(document);

    document = editor_document_create();
    assert(editor_document_restore(document, journal, NULL, NULL) ==
           EDITOR_JOURNAL_OK);
    const struct editor_text *text = editor_document_text(document);
    assert(editor_text_length(text) == live_length);
    char *restored = editor_text_dup(text, NULL);
    assert(restored);
    assert(memcmp(restored, live, live_length) == 0);
    free(restored);
    free(live);
    editor_document_destroy(document);
    expect_file(path, "base\n");
    unlink(journal);
    unlink(path);
}

/* A recovery decodes the base file as a load does. The recorded offsets are
 * document offsets, so a byte order mark must not move them. */
static void test_journal_restore_bom(const char *directory)
{
    char path[PATH_MAX];
    char journal[PATH_MAX];
    snprintf(path, sizeof(path), "%s/bom.txt", directory);
    snprintf(journal, sizeof(journal), "%s/bom.journal", directory);
    write_file(path, "\xEF\xBB\xBF" "abc\n", 7);

    struct editor_document *document = editor_document_create();
    assert(document);
    assert(editor_document_open(document, path));
    assert(editor_document_journal_attach(document, journal));
    /* The load removes the mark, so offset 0 is the first character. */
    assert(editor_document_insert(document, 0, "x", 1));
    expect_document(document, "xabc\n");
    editor_document_destroy(document);
    expect_file(path, "\xEF\xBB\xBF" "abc\n");

    document = editor_document_create();
    uint64_t caret = 0;
    uint64_t anchor = 0;
    assert(editor_document_restore(document, journal, &caret, &anchor) ==
           EDITOR_JOURNAL_OK);
    expect_document(document, "xabc\n");
    editor_document_destroy(document);
    unlink(journal);
    unlink(path);
}

/* A recovery rewrites no text, so the document is not modified. A byte order
 * mark changes the file bytes but not the text, so the mark must not show as
 * an edit. */
static void test_journal_restore_bom_clean(const char *directory)
{
    char path[PATH_MAX];
    char journal[PATH_MAX];
    snprintf(path, sizeof(path), "%s/bom-clean.txt", directory);
    snprintf(journal, sizeof(journal), "%s/bom-clean.journal", directory);
    write_file(path, "\xEF\xBB\xBF" "abc\n", 7);

    struct editor_document *document = editor_document_create();
    assert(document);
    assert(editor_document_open(document, path));
    assert(editor_document_journal_attach(document, journal));
    assert(!editor_document_modified(document));
    /* A crash keeps the journal and leaves the file alone. */
    editor_document_destroy(document);

    document = editor_document_create();
    uint64_t caret = 0;
    uint64_t anchor = 0;
    assert(editor_document_restore(document, journal, &caret, &anchor) ==
           EDITOR_JOURNAL_OK);
    expect_document(document, "abc\n");
    assert(!editor_document_modified(document));
    editor_document_destroy(document);
    unlink(journal);
    unlink(path);
}

/* A Latin-1 file becomes UTF-8 text. A record at a document offset must apply
 * to that text, not to the file bytes. */
static void test_journal_restore_latin1(const char *directory)
{
    char path[PATH_MAX];
    char journal[PATH_MAX];
    snprintf(path, sizeof(path), "%s/latin1.txt", directory);
    snprintf(journal, sizeof(journal), "%s/latin1.journal", directory);
    write_file(path, "caf\xE9\n", 5);

    struct editor_document *document = editor_document_create();
    assert(document);
    assert(editor_document_open(document, path));
    assert(editor_document_journal_attach(document, journal));
    assert(editor_document_insert(document, 5, "x", 1));
    expect_document(document, "caf\xC3\xA9x\n");
    editor_document_destroy(document);

    document = editor_document_create();
    uint64_t caret = 0;
    uint64_t anchor = 0;
    assert(editor_document_restore(document, journal, &caret, &anchor) ==
           EDITOR_JOURNAL_OK);
    expect_document(document, "caf\xC3\xA9x\n");
    editor_document_destroy(document);
    unlink(journal);
    unlink(path);
}

static void test_journal_after_save(const char *directory)
{
    char path[PATH_MAX];
    char journal[PATH_MAX];
    snprintf(path, sizeof(path), "%s/saved.txt", directory);
    snprintf(journal, sizeof(journal), "%s/saved.journal", directory);

    struct editor_document *document = editor_document_create();
    assert(document);
    assert(editor_document_open(document, path));
    assert(editor_document_journal_attach(document, journal));
    assert(editor_document_insert(document, 0, "x", 1));
    assert(editor_document_save(document));
    /* The journal now starts from the saved file, with no edit record. */
    struct editor_recovery recovery = {0};
    assert(editor_journal_replay(journal, &recovery) == EDITOR_JOURNAL_OK);
    assert(recovery.length == 1);
    assert(memcmp(recovery.text, "x", 1) == 0);
    assert(recovery.edits == 0);
    editor_recovery_destroy(&recovery);

    assert(editor_document_insert(document, 1, "y", 1));
    expect_document(document, "xy");
    editor_document_destroy(document);
    memset(&recovery, 0, sizeof(recovery));
    assert(editor_journal_replay(journal, &recovery) == EDITOR_JOURNAL_OK);
    assert(recovery.length == 2);
    assert(memcmp(recovery.text, "xy", 2) == 0);
    assert(recovery.edits == 1);
    editor_recovery_destroy(&recovery);
    expect_file(path, "x");
    unlink(journal);
    unlink(path);
}

/* A recovery must replay the text that the user sees, including an undo and
 * a redo. */
static void test_journal_after_undo(const char *directory)
{
    char path[PATH_MAX];
    char journal[PATH_MAX];
    snprintf(path, sizeof(path), "%s/undo-journal.txt", directory);
    snprintf(journal, sizeof(journal), "%s/undo-journal.journal", directory);
    write_file(path, "base\n", 5);

    struct editor_document *document = editor_document_create();
    assert(document);
    assert(editor_document_open(document, path));
    assert(editor_document_journal_attach(document, journal));
    assert(editor_document_insert(document, 0, "ab", 2));
    expect_document(document, "abbase\n");
    assert(editor_document_undo(document, NULL));
    expect_document(document, "base\n");

    struct editor_recovery recovery = {0};
    assert(editor_journal_replay(journal, &recovery) == EDITOR_JOURNAL_OK);
    assert(recovery.length == 5);
    assert(memcmp(recovery.text, "base\n", 5) == 0);
    editor_recovery_destroy(&recovery);

    assert(editor_document_redo(document, NULL));
    expect_document(document, "abbase\n");
    editor_document_destroy(document);
    memset(&recovery, 0, sizeof(recovery));
    assert(editor_journal_replay(journal, &recovery) == EDITOR_JOURNAL_OK);
    assert(recovery.length == 7);
    assert(memcmp(recovery.text, "abbase\n", 7) == 0);
    editor_recovery_destroy(&recovery);
    unlink(journal);
    unlink(path);
}

/* A recovery keeps the file encoding. A UTF-16LE file with a byte order mark
 * and a Latin-1 file must save in their own encoding, not in UTF-8. */
static void test_journal_restore_encoding(const char *directory)
{
    char path[PATH_MAX];
    char journal[PATH_MAX];
    /* "ab\n" in UTF-16LE with a byte order mark: FF FE 61 00 62 00 0A 00. */
    snprintf(path, sizeof(path), "%s/utf16.txt", directory);
    snprintf(journal, sizeof(journal), "%s/utf16.journal", directory);
    write_file(path, "\xFF\xFE" "a\0b\0\n\0", 8);

    struct editor_document *document = editor_document_create();
    assert(document);
    assert(editor_document_open(document, path));
    assert(editor_document_encoding(document).encoding ==
           EDITOR_ENCODING_UTF16_LE);
    assert(editor_document_encoding(document).bom);
    assert(editor_document_journal_attach(document, journal));
    assert(editor_document_insert(document, 2, "x", 1));
    editor_document_destroy(document);

    document = editor_document_create();
    uint64_t caret = 0;
    uint64_t anchor = 0;
    assert(editor_document_restore(document, journal, &caret, &anchor) ==
           EDITOR_JOURNAL_OK);
    expect_document(document, "abx\n");
    assert(editor_document_encoding(document).encoding ==
           EDITOR_ENCODING_UTF16_LE);
    assert(editor_document_encoding(document).bom);
    assert(editor_document_save(document));
    expect_file_bytes(path, "\xFF\xFE" "a\0b\0x\0\n\0", 10);
    editor_document_destroy(document);
    unlink(journal);
    unlink(path);

    snprintf(path, sizeof(path), "%s/latin1-enc.txt", directory);
    snprintf(journal, sizeof(journal), "%s/latin1-enc.journal", directory);
    write_file(path, "caf\xE9\n", 5);
    document = editor_document_create();
    assert(document);
    assert(editor_document_open(document, path));
    assert(editor_document_encoding(document).encoding == EDITOR_ENCODING_LATIN1);
    assert(editor_document_journal_attach(document, journal));
    /* The text is "caf\xC3\xA9\n": the insert goes after the e acute. */
    assert(editor_document_insert(document, 5, "!", 1));
    editor_document_destroy(document);

    document = editor_document_create();
    assert(editor_document_restore(document, journal, &caret, &anchor) ==
           EDITOR_JOURNAL_OK);
    expect_document(document, "caf\xC3\xA9!\n");
    assert(editor_document_encoding(document).encoding == EDITOR_ENCODING_LATIN1);
    assert(editor_document_save(document));
    expect_file(path, "caf\xE9!\n");
    editor_document_destroy(document);
    unlink(journal);
    unlink(path);
}

/* A UTF-8 mark that is followed by bytes that are not UTF-8 does not make
 * the file UTF-8. A save with no edit writes every byte back. */
static void test_bad_bom_keeps_bytes(const char *directory)
{
    static const char bytes[] = "\xEF\xBB\xBF" "a\xE9\n";
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/bad-bom.txt", directory);
    write_file(path, bytes, sizeof(bytes) - 1);

    struct editor_document *document = editor_document_create();
    assert(document);
    assert(editor_document_open(document, path));
    assert(!editor_document_lossy(document));
    assert(editor_document_save(document));
    expect_file_bytes(path, bytes, sizeof(bytes) - 1);
    editor_document_destroy(document);
    unlink(path);
}

/* A UTF-16 surrogate without a pair cannot come back from the text. A save
 * fails and writes nothing until the caller accepts the loss. Then the save
 * writes U+FFFD in its place. */
static void test_lossy_load_refuses_save(const char *directory)
{
    static const char bytes[] = "\xFF\xFE" "a\0\0\xD8\n\0";
    static const char replaced[] = "\xFF\xFE" "a\0\xFD\xFF\n\0";
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/lone-surrogate.txt", directory);
    write_file(path, bytes, sizeof(bytes) - 1);

    struct editor_document *document = editor_document_create();
    assert(document);
    assert(editor_document_open(document, path));
    assert(editor_document_lossy(document));
    errno = 0;
    assert(!editor_document_save(document));
    assert(errno == EILSEQ);
    expect_file_bytes(path, bytes, sizeof(bytes) - 1);

    editor_document_accept_loss(document);
    assert(editor_document_save(document));
    expect_file_bytes(path, replaced, sizeof(replaced) - 1);
    assert(!editor_document_lossy(document));
    editor_document_destroy(document);
    unlink(path);
}

int main(void)
{
    char directory[] = "/tmp/editor-document-XXXXXX";
    assert(mkdtemp(directory));
    test_save_and_reload(directory);
    test_crlf_round_trip(directory);
    test_save_breaks_undo_group(directory);
    test_undo_groups(directory);
    test_external_change(directory);
    test_permissions(directory);
    test_journal_restore(directory);
    test_journal_restore_deletes(directory);
    test_journal_restore_bom(directory);
    test_journal_restore_bom_clean(directory);
    test_journal_restore_latin1(directory);
    test_journal_restore_encoding(directory);
    test_journal_after_save(directory);
    test_journal_after_undo(directory);
    test_bad_bom_keeps_bytes(directory);
    test_lossy_load_refuses_save(directory);
    assert(rmdir(directory) == 0);
    printf("PASS: editor document tests\n");
    return 0;
}
