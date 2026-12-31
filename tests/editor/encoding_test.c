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
#include <unistd.h>

#include "platform/fd_io.h"
#include "editor/document.h"
#include "editor/encoding.h"
#include "../test_support.h"

static char *make_directory(void)
{
    static char path[PATH_MAX];
    return test_temp_dir_create(path, sizeof(path), "editor-encoding");
}

static char *read_file(const char *path, size_t *length)
{
    int fd = open(path, O_RDONLY);
    assert(fd >= 0);
    struct stat st;
    assert(fstat(fd, &st) == 0);
    char *bytes = malloc((size_t)st.st_size + 1);
    assert(bytes);
    size_t done = 0;
    while (done < (size_t)st.st_size) {
        ssize_t got = wsap_fd_read(fd, bytes + done, (size_t)st.st_size - done);
        assert(got > 0);
        done += (size_t)got;
    }
    bytes[done] = '\0';
    assert(close(fd) == 0);
    if (length)
        *length = done;
    return bytes;
}

static void test_utf8_bom(void)
{
    const char bytes[] = "\xEF\xBB\xBFhello\n";
    struct editor_encoding_info info = editor_encoding_detect(bytes, sizeof(bytes) - 1);
    assert(info.encoding == EDITOR_ENCODING_UTF8);
    assert(info.bom);
    size_t length = 0;
    char *text = editor_encoding_decode(bytes, sizeof(bytes) - 1, info, &length,
                                        NULL);
    assert(text);
    assert(length == 6);
    assert(memcmp(text, "hello\n", 6) == 0);
    free(text);
}

/* A UTF-16LE file with a byte order mark opens as UTF-8 and saves back to the
 * same bytes. */
static void test_utf16le_bom_round_trip(const char *directory)
{
    char path[PATH_MAX];
    test_path_join(path, sizeof(path), directory, "utf16le.txt");
    const char bytes[] = "\xFF\xFEh\0i\0\n\0\xAC\x20";
    test_write_file(path, bytes, sizeof(bytes) - 1);

    struct editor_document *document = editor_document_create();
    assert(document);
    assert(editor_document_open(document, path));
    struct editor_encoding_info info = editor_document_encoding(document);
    assert(info.encoding == EDITOR_ENCODING_UTF16_LE);
    assert(info.bom);

    const struct editor_text *text = editor_document_text(document);
    assert(editor_text_length(text) == 6);
    char buffer[8] = {0};
    assert(editor_text_copy(text, 0, 6, buffer) == 6);
    assert(memcmp(buffer, "hi\n\xE2\x82\xAC", 6) == 0);

    /* A change and a save keep the encoding and the mark. */
    assert(editor_document_insert(document, 1, "X", 1));
    assert(editor_document_save(document));
    size_t length = 0;
    char *saved = read_file(path, &length);
    const char expected[] = "\xFF\xFEh\0X\0i\0\n\0\xAC\x20";
    assert(length == sizeof(expected) - 1);
    assert(memcmp(saved, expected, length) == 0);
    free(saved);
    editor_document_destroy(document);
}

static void test_utf16be_bom(void)
{
    const char bytes[] = "\xFE\xFF\0h\0i";
    struct editor_encoding_info info = editor_encoding_detect(bytes, sizeof(bytes) - 1);
    assert(info.encoding == EDITOR_ENCODING_UTF16_BE);
    size_t length = 0;
    char *text = editor_encoding_decode(bytes, sizeof(bytes) - 1, info, &length,
                                        NULL);
    assert(text && length == 2 && memcmp(text, "hi", 2) == 0);
    free(text);

    size_t written = 0;
    char *encoded = editor_encoding_encode("hi", 2, info, &written);
    assert(encoded && written == sizeof(bytes) - 1);
    assert(memcmp(encoded, bytes, written) == 0);
    free(encoded);
}

/* 0x93 is a left double quote in Windows-1252. It is a control code in
 * Latin-1. */
static void test_windows_1252_byte(void)
{
    const char bytes[] = "a\x93q\x94 \x80";
    struct editor_encoding_info info = editor_encoding_detect(bytes, sizeof(bytes) - 1);
    assert(info.encoding == EDITOR_ENCODING_WINDOWS_1252);
    assert(!info.bom);
    size_t length = 0;
    char *text = editor_encoding_decode(bytes, sizeof(bytes) - 1, info, &length,
                                        NULL);
    assert(text);
    const char expected[] = "a\xE2\x80\x9Cq\xE2\x80\x9D \xE2\x82\xAC";
    assert(length == sizeof(expected) - 1);
    assert(memcmp(text, expected, length) == 0);
    free(text);
}

static void test_latin1_byte(void)
{
    const char bytes[] = "caf\xE9";
    struct editor_encoding_info info = editor_encoding_detect(bytes, sizeof(bytes) - 1);
    assert(info.encoding == EDITOR_ENCODING_LATIN1);
    size_t length = 0;
    char *text = editor_encoding_decode(bytes, sizeof(bytes) - 1, info, &length,
                                        NULL);
    assert(text);
    const char expected[] = "caf\xC3\xA9";
    assert(length == sizeof(expected) - 1);
    assert(memcmp(text, expected, length) == 0);
    free(text);
}

static void test_latin1_no_bom_on_save(const char *directory)
{
    char path[PATH_MAX];
    test_path_join(path, sizeof(path), directory, "latin1.txt");
    test_write_file(path, "caf\xE9\n", 5);
    struct editor_document *document = editor_document_create();
    assert(document);
    assert(editor_document_open(document, path));
    assert(editor_document_encoding(document).encoding == EDITOR_ENCODING_LATIN1);
    assert(editor_document_save(document));
    size_t length = 0;
    char *saved = read_file(path, &length);
    assert(length == 5);
    assert(memcmp(saved, "caf\xE9\n", 5) == 0);
    free(saved);
    editor_document_destroy(document);
}

/* A plain ASCII file stays UTF-8 and gains no mark. */
static void test_utf8_default(void)
{
    const char bytes[] = "plain\n";
    struct editor_encoding_info info = editor_encoding_detect(bytes, sizeof(bytes) - 1);
    assert(info.encoding == EDITOR_ENCODING_UTF8);
    assert(!info.bom);
    assert(strcmp(editor_encoding_name(info.encoding), "UTF-8") == 0);
}

/* A byte that is not ASCII or UTF-8 selects UTF-16 when the text has a NUL in
 * every other position. */
static void test_utf16le_without_bom(void)
{
    const char bytes[] = "h\0i\0";
    struct editor_encoding_info info = editor_encoding_detect(bytes, sizeof(bytes) - 1);
    assert(info.encoding == EDITOR_ENCODING_UTF16_LE);
    assert(!info.bom);
    size_t length = 0;
    char *text = editor_encoding_decode(bytes, sizeof(bytes) - 1, info, &length,
                                        NULL);
    assert(text && length == 2 && memcmp(text, "hi", 2) == 0);
    free(text);
}

/* A surrogate that has no pair becomes the replacement character, and the
 * decode reports the loss. */
static void test_utf16_lone_surrogate(void)
{
    const char bytes[] = "\xFF\xFE\0\xD8x\0";
    struct editor_encoding_info info = editor_encoding_detect(bytes, sizeof(bytes) - 1);
    size_t length = 0;
    bool lossy = false;
    char *text = editor_encoding_decode(bytes, sizeof(bytes) - 1, info, &length,
                                        &lossy);
    assert(text);
    assert(lossy);
    const char expected[] = "\xEF\xBF\xBDx";
    assert(length == sizeof(expected) - 1);
    assert(memcmp(text, expected, length) == 0);
    free(text);
}

/* A code point that Latin-1 cannot hold refuses the save. */
static void test_latin1_unencodable_fails(void)
{
    struct editor_encoding_info info = {EDITOR_ENCODING_LATIN1, false};
    size_t length = 0;
    errno = 0;
    char *encoded = editor_encoding_encode("\xE2\x82\xAC", 3, info, &length);
    assert(encoded == NULL);
    assert(errno == EILSEQ);
}

/* A Latin-1 document that gains a code point outside Latin-1 reports the
 * failed save and leaves the file alone. */
static void test_latin1_save_fails(const char *directory)
{
    char path[PATH_MAX];
    test_path_join(path, sizeof(path), directory, "latin1-fail.txt");
    test_write_file(path, "caf\xE9\n", 5);
    struct editor_document *document = editor_document_create();
    assert(document);
    assert(editor_document_open(document, path));
    assert(editor_document_insert(document, 4, "\xE2\x82\xAC", 3));
    errno = 0;
    assert(!editor_document_save(document));
    assert(errno == EILSEQ);
    size_t length = 0;
    char *saved = read_file(path, &length);
    assert(length == 5);
    assert(memcmp(saved, "caf\xE9\n", 5) == 0);
    free(saved);
    editor_document_destroy(document);
}

/* A code point that Windows-1252 cannot hold refuses the save. */
static void test_windows_1252_unencodable_fails(void)
{
    struct editor_encoding_info info = {EDITOR_ENCODING_WINDOWS_1252, false};
    size_t length = 0;
    errno = 0;
    char *encoded = editor_encoding_encode("\xE4\xB8\x96", 3, info, &length);
    assert(encoded == NULL);
    assert(errno == EILSEQ);
}

/* The bytes 0x80 and 0x81 stay on a Windows-1252 round trip. 0x81 has no
 * Windows-1252 character, and a save keeps the byte. */
static void test_windows_1252_undefined_byte_round_trip(void)
{
    const char bytes[] = "\x80\x81";
    struct editor_encoding_info info =
        editor_encoding_detect(bytes, sizeof(bytes) - 1);
    assert(info.encoding == EDITOR_ENCODING_WINDOWS_1252);
    size_t text_length = 0;
    char *text = editor_encoding_decode(bytes, sizeof(bytes) - 1, info,
                                        &text_length, NULL);
    assert(text);
    size_t length = 0;
    char *encoded = editor_encoding_encode(text, text_length, info, &length);
    assert(encoded);
    assert(length == sizeof(bytes) - 1);
    assert(memcmp(encoded, bytes, length) == 0);
    free(encoded);
    free(text);
}

/* A save with no edit keeps every Windows-1252 byte. */
static void test_windows_1252_save_keeps_byte(const char *directory)
{
    char path[PATH_MAX];
    test_path_join(path, sizeof(path), directory, "windows-1252.txt");
    test_write_file(path, "\x80\x81 x\n", 5);
    struct editor_document *document = editor_document_create();
    assert(document);
    assert(editor_document_open(document, path));
    assert(editor_document_encoding(document).encoding ==
           EDITOR_ENCODING_WINDOWS_1252);
    assert(editor_document_save(document));
    size_t length = 0;
    char *saved = read_file(path, &length);
    assert(length == 5);
    assert(memcmp(saved, "\x80\x81 x\n", 5) == 0);
    free(saved);
    editor_document_destroy(document);
}

static void test_utf16_detection(void)
{
    /* Exhaust both byte orders, the tie case, and an unpaired final byte. */
    char bytes[14];
    for (size_t n = 1; n <= sizeof(bytes); ++n) {
        for (unsigned mask = 0; mask < 1u << n; ++mask) {
            size_t odd = 0, even = 0;
            for (size_t i = 0; i < n; ++i)
                bytes[i] = mask & (1u << i) ? 'x' : 0;
            for (size_t i = 0; i + 1 < n; i += 2) {
                even += bytes[i] == 0;
                odd += bytes[i + 1] == 0;
            }
            enum editor_encoding expected = odd * 2 > n / 2 ? EDITOR_ENCODING_UTF16_LE :
                                            even * 2 > n / 2 ? EDITOR_ENCODING_UTF16_BE :
                                            EDITOR_ENCODING_UTF8;
            struct editor_encoding_info info = editor_encoding_detect(bytes, n);
            assert(info.encoding == expected && !info.bom);
        }
    }
}

static void test_utf8_validity(void)
{
    char bytes[194];
    memset(bytes, 'a', sizeof(bytes));
    for (size_t i = 1; i < sizeof(bytes) - 1; ++i) {
        bytes[i] = (char)0xc2;
        assert(!editor_encoding_utf8_valid(bytes + 1, sizeof(bytes) - 1));
        bytes[i + 1] = (char)0xa9;
        assert(editor_encoding_utf8_valid(bytes + 1, sizeof(bytes) - 1));
        bytes[i] = bytes[i + 1] = 'a';
    }
    assert(editor_encoding_utf8_valid("ok", 2));
    assert(editor_encoding_utf8_valid("\xE2\x82\xAC", 3));
    assert(!editor_encoding_utf8_valid("\xFF", 1));
    assert(!editor_encoding_utf8_valid("\xE2\x82", 2));
    assert(!editor_encoding_utf8_valid("\xC0\xAF", 2));
    assert(editor_encoding_utf8_valid(NULL, 0));
    assert(!editor_encoding_utf8_valid(NULL, 1));
}

static void test_names_and_errors(void)
{
    assert(!strcmp(editor_encoding_name(EDITOR_ENCODING_UTF8), "UTF-8"));
    assert(!strcmp(editor_encoding_name(EDITOR_ENCODING_UTF16_LE), "UTF-16LE"));
    assert(!strcmp(editor_encoding_name(EDITOR_ENCODING_UTF16_BE), "UTF-16BE"));
    assert(!strcmp(editor_encoding_name(EDITOR_ENCODING_LATIN1), "ISO-8859-1"));
    assert(!strcmp(editor_encoding_name(EDITOR_ENCODING_WINDOWS_1252), "Windows-1252"));

    struct editor_encoding_info utf16le = {EDITOR_ENCODING_UTF16_LE, true};
    struct editor_encoding_info utf16be = {EDITOR_ENCODING_UTF16_BE, true};
    struct editor_encoding_info utf8 = {EDITOR_ENCODING_UTF8, false};
    size_t len = 0;
    errno = 0;
    assert(!editor_encoding_decode(NULL, 1, utf8, &len, NULL) && errno == EINVAL);
    errno = 0;
    assert(!editor_encoding_encode(NULL, 1, utf8, &len) && errno == EINVAL);
    errno = 0;
    assert(!editor_encoding_decode("\xFF\xFE" "a", 3, utf16le, &len, NULL) && errno == EINVAL);

    /* Invalid UTF-8 bytes decode to U+FFFD with lossy reported. */
    bool lossy = false;
    char *decoded = editor_encoding_decode("a\xFF" "b", 3, utf8, &len, &lossy);
    assert(decoded && lossy && len == 5 && !memcmp(decoded, "a\xEF\xBF\xBD" "b", 5));
    free(decoded);

    /* Non-BMP surrogate pair round-trips in both UTF-16 byte orders. */
    const char emoji[] = "\xF0\x9F\x98\x80";
    char *le = editor_encoding_encode(emoji, 4, utf16le, &len);
    assert(le && len == 6);
    decoded = editor_encoding_decode(le, len, utf16le, &len, &lossy);
    assert(decoded && !lossy && len == 4 && !memcmp(decoded, emoji, 4));
    free(decoded);
    free(le);
    char *be = editor_encoding_encode(emoji, 4, utf16be, &len);
    assert(be && len == 6);
    decoded = editor_encoding_decode(be, len, utf16be, &len, &lossy);
    assert(decoded && !lossy && len == 4 && !memcmp(decoded, emoji, 4));
    free(decoded);
    free(be);
}

int main(void)
{
    char *directory = make_directory();
    test_utf8_bom();
    test_utf16le_bom_round_trip(directory);
    test_utf16be_bom();
    test_windows_1252_byte();
    test_latin1_byte();
    test_latin1_no_bom_on_save(directory);
    test_utf8_default();
    test_utf16le_without_bom();
    test_utf16_lone_surrogate();
    test_latin1_unencodable_fails();
    test_latin1_save_fails(directory);
    test_windows_1252_unencodable_fails();
    test_windows_1252_undefined_byte_round_trip();
    test_windows_1252_save_keeps_byte(directory);
    test_utf16_detection();
    test_utf8_validity();
    test_names_and_errors();
    test_temp_dir_remove(directory);
    printf("editor encoding tests passed\n");
    return 0;
}
