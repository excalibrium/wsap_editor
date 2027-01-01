#define _POSIX_C_SOURCE 200809L
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "ide/process/framing.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

static void expect_state(struct wsap_frame_reader *reader, enum wsap_frame_result result)
{
    const char *body;
    size_t length;
    assert(wsap_frame_next(reader, &body, &length) == result);
}

static void expect_frame(struct wsap_frame_reader *reader, const char *value, size_t size)
{
    const char *body;
    size_t length;
    assert(wsap_frame_next(reader, &body, &length) == WSAP_FRAME_READY);
    assert(length == size && !memcmp(body, value, size));
}

static void test_split_frames(void)
{
    static const char frame[] = "X-Type: test\r\ncONTENT-lENGTH:\t3 \r\n\r\na\0b";
    const size_t size = sizeof(frame) - 1;
    for (size_t split = 0; split < size; ++split) {
        struct wsap_frame_reader reader = {0};
        assert(wsap_frame_append(&reader.input, "one", 3));
        assert(wsap_frame_append(&reader.input, "", 0));
        assert(wsap_capture_append(&reader.input, frame, split));
        expect_frame(&reader, "one", 3);
        expect_frame(&reader, "", 0);
        expect_state(&reader, WSAP_FRAME_WAIT);
        assert(reader.input.size == split);
        assert(!memcmp(reader.input.data, frame, split));
        expect_state(&reader, WSAP_FRAME_WAIT);
        assert(wsap_capture_append(&reader.input, frame + split, size - split));
        expect_frame(&reader, "a\0b", 3);
        expect_state(&reader, WSAP_FRAME_WAIT);
        assert(!reader.input.size);
        wsap_frame_clear(&reader);
    }
}

static void test_header_limit(void)
{
    enum { limit = 65536 };
    static const char separator[] = "\r\n\r\n";
    char *header = malloc(limit + 1);
    assert(header);
    memset(header, ' ', limit + 1);
    memcpy(header, "Content-Length: 1", 17);
    struct wsap_frame_reader reader = {0};
    assert(wsap_capture_append(&reader.input, header, limit));
    for (size_t i = 0; i < 4; ++i) {
        expect_state(&reader, WSAP_FRAME_WAIT);
        assert(wsap_capture_append(&reader.input, &separator[i], 1));
    }
    expect_state(&reader, WSAP_FRAME_WAIT);
    assert(reader.header == limit + 4 && reader.length == 1);
    assert(wsap_capture_append(&reader.input, "x", 1));
    expect_frame(&reader, "x", 1);
    expect_state(&reader, WSAP_FRAME_WAIT);
    assert(wsap_capture_append(&reader.input, header, limit + 1));
    expect_state(&reader, WSAP_FRAME_HEADER_TOO_LARGE);
    wsap_frame_clear(&reader);
    assert(wsap_capture_append(&reader.input, header, limit + 1));
    assert(wsap_capture_append(&reader.input, "\r\n\r\nx", 5));
    expect_state(&reader, WSAP_FRAME_HEADER_TOO_LARGE);
    wsap_frame_clear(&reader);
    free(header);
}

static void test_body_limit(void)
{
    static const char stream[] =
        "Content-Length: 9abc\r\n\r\n"
        "Content-Length: 18446744073709551616\r\n\r\n"
        "Content-Length: 67108865\r\n\r\n"
        "Content-Length: 67108864\r\n\r\n";
    struct wsap_frame_reader reader = {0};
    for (size_t i = 0; i < sizeof(stream) - 1; ++i) {
        assert(wsap_capture_append(&reader.input, stream + i, 1));
        expect_state(&reader, WSAP_FRAME_WAIT);
    }
    assert(reader.header && reader.length == 64 * 1024 * 1024);
    assert(reader.input.size == reader.header);
    for (size_t i = 0; i < 100; ++i) {
        assert(wsap_capture_append(&reader.input, "a", 1));
        expect_state(&reader, WSAP_FRAME_WAIT);
        assert(reader.header && reader.length == 64 * 1024 * 1024);
    }
    wsap_frame_clear(&reader);
    assert(wsap_frame_append(&reader.input, "new", 3));
    expect_frame(&reader, "new", 3);
    wsap_frame_clear(&reader);
}

static void test_queue_limit(void)
{
    struct wsap_capture queue = {0};
    assert(wsap_frame_append(&queue, "abc", 3));
    size_t size = queue.size;
    assert(!wsap_frame_append(&queue, "x", SIZE_MAX));
    assert(!wsap_capture_reserve(&queue, 1, size) && errno == EFBIG);
    assert(!wsap_capture_append(&queue, "x", SIZE_MAX) && errno == EFBIG);
    assert(queue.size == size && !strcmp(queue.data, "Content-Length: 3\r\n\r\nabc"));
    free(queue.data);
}

int main(void)
{
    test_split_frames();
    test_header_limit();
    test_body_limit();
    test_queue_limit();
    return 0;
}
