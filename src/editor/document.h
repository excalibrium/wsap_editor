#ifndef EDITOR_DOCUMENT_H
#define EDITOR_DOCUMENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "editor/encoding.h"
#include "editor/journal.h"
#include "editor/text.h"
#include "editor/undo.h"

struct editor_document;
struct wsap_snippets;

struct editor_document *editor_document_create(void);
/* Copies the contents of an in-memory view into a clean, pathless document
 * with no undo history. The caller retains the original buffer. */
struct editor_document *editor_document_create_snapshot(const char *text, size_t length);
void editor_document_destroy(struct editor_document *document);

/* Loads the file at `path`. A missing file gives an empty document. A NULL
 * path gives a new empty document with no file. */
bool editor_document_open(struct editor_document *document, const char *path);
/* Reloads an existing file. On failure, including deletion, keeps the buffer. */
bool editor_document_reload(struct editor_document *document);

const char *editor_document_path(const struct editor_document *document);
/* A count that changes with each change of the text: an edit, an undo, a
 * redo, a load, and a restore. A caller compares two reads to find a text
 * change. */
uint64_t editor_document_revision(const struct editor_document *document);
const struct editor_text *editor_document_text(const struct editor_document *document);

/* Binds `snippets` as the active snippet state of the document. Passing NULL
 * unbinds it. Each text edit shifts the tabstop ranges, and an undo, a redo,
 * a load, and a restore clear the state. The caller must unbind `snippets`
 * before it frees the state. */
void editor_document_set_snippets(struct editor_document *document,
                                  struct wsap_snippets *snippets);

/* How the file holds the text. The document text stays UTF-8, and a save
 * converts it back. A load sets it from the byte order mark or the bytes. */
struct editor_encoding_info editor_document_encoding(const struct editor_document *document);
void editor_document_set_encoding(struct editor_document *document,
                                 struct editor_encoding_info encoding);

/* Replaces `remove` bytes at `offset` with `insert_length` bytes from
 * `insert`. */
bool editor_document_replace(struct editor_document *document, uint64_t offset,
                             uint64_t remove, const char *insert,
                             size_t insert_length);
bool editor_document_insert(struct editor_document *document, uint64_t offset,
                            const char *bytes, size_t length);
/* Insert in ascending original byte-offset order with one revision and undo step. */
bool editor_document_insert_many(struct editor_document *document,
                                 const struct editor_insertion *items, size_t count);
bool editor_document_delete(struct editor_document *document, uint64_t offset,
                            uint64_t length);

/* Ends the current undo group. Call it before a command that is not typing. */
void editor_document_break_undo(struct editor_document *document);
bool editor_document_undo(struct editor_document *document,
                          struct editor_edit_range *range);
bool editor_document_redo(struct editor_document *document,
                          struct editor_edit_range *range);
bool editor_document_can_undo(const struct editor_document *document);
bool editor_document_can_redo(const struct editor_document *document);
/* True when the text differs from the last load or save. */
bool editor_document_modified(const struct editor_document *document);

/* True when the load could not keep every byte of the file. The text holds
 * U+FFFD in place of the bytes that it lost, so a save would change those
 * bytes. A save then fails with EILSEQ and writes nothing. */
bool editor_document_lossy(const struct editor_document *document);
/* True when the file starts with a UTF-8 byte order mark, but the bytes after
 * it are not UTF-8. The load then used a single-byte encoding, and the mark
 * is three characters of the text. A UTF-8 save re-encodes every non-ASCII
 * byte of the file, the mark too. */
bool editor_document_mark_ignored(const struct editor_document *document);
/* Clears the lossy flag. Call it when the user accepts the loss. The next
 * save then writes U+FFFD in the file encoding. */
void editor_document_accept_loss(struct editor_document *document);

/* Writes the text in place and flushes the file. A save fails with EILSEQ
 * before writing when the document is lossy or the file encoding cannot
 * hold a character. Returns false with ESTALE if the file changed on disk
 * since the last load or save. An I/O failure can leave a partial write. */
bool editor_document_save(struct editor_document *document);
/* Writes over the disk version the user approved. A subsequent change
 * causes another ESTALE instead of overwriting that newer version. */
bool editor_document_save_confirmed(struct editor_document *document,
                                    const struct editor_file_state *confirmed);
/* Writes the text to the file at `path`, as editor_document_save does, and
 * makes `path` the document path. On failure the document keeps its old
 * path, and errno holds the cause. */
bool editor_document_save_as(struct editor_document *document,
                             const char *path);
/* True when the file changed on disk since the last load or save. */
bool editor_document_disk_changed(const struct editor_document *document);

/* Writes a recovery journal for the document. The journal keeps the file until
 * `editor_document_journal_commit` removes it. */
bool editor_document_journal_attach(struct editor_document *document,
                                    const char *path);
/* Closes the journal. Its file stays for the next start. */
void editor_document_journal_detach(struct editor_document *document);
/* Closes the journal and removes its file. */
void editor_document_journal_commit(struct editor_document *document);
bool editor_document_journal_cursor(struct editor_document *document,
                                    uint64_t caret, uint64_t anchor);
/* False when the journal stopped writing because of an error. */
bool editor_document_journal_ok(const struct editor_document *document);

/* Restores the document from a journal. `caret` and `anchor` are optional.
 * The result is `EDITOR_JOURNAL_OK` when the document holds the text. */
enum editor_journal_result editor_document_restore(struct editor_document *document,
                                                   const char *path,
                                                   uint64_t *caret,
                                                   uint64_t *anchor);

#endif
