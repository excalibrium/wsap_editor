#define _POSIX_C_SOURCE 200809L
#include "ide/process/framing.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static const char separator[] = "\r\n\r\n";
enum {
    HEADER_LIMIT = 65536,
    BODY_LIMIT = 64 * 1024 * 1024,
    SEPARATOR_SIZE = sizeof(separator) - 1,
    FRAME_LIMIT = HEADER_LIMIT + SEPARATOR_SIZE + BODY_LIMIT,
};

bool wsap_frame_append(struct wsap_capture *queue, const char *body, size_t length)
{
    char header[64];
    int n = snprintf(header, sizeof(header), "Content-Length: %zu\r\n\r\n", length);
    if (n <= 0 || (size_t)n >= sizeof(header) || length > SIZE_MAX - (size_t)n ||
        !wsap_capture_reserve(queue, (size_t)n + length, SIZE_MAX)) return false;
    memcpy(queue->data + queue->size, header, (size_t)n);
    queue->size += (size_t)n;
    if (length) memcpy(queue->data + queue->size, body, length);
    queue->size += length;
    queue->data[queue->size] = '\0';
    return true;
}

void wsap_frame_clear(struct wsap_frame_reader *reader)
{
    free(reader->input.data);
    *reader = (struct wsap_frame_reader){0};
}

int wsap_frame_receive(struct wsap_frame_reader *reader, wsap_pipe stream,
                       unsigned budget, bool socket)
{
    struct wsap_capture *buf = &reader->input;
    for (unsigned i = 0; i < budget && buf->size < FRAME_LIMIT; ++i) {
        if (!wsap_capture_reserve(buf, 1, FRAME_LIMIT)) return -1;
        size_t room = buf->capacity - buf->size - 1;
        if (room > FRAME_LIMIT - buf->size) room = FRAME_LIMIT - buf->size;
        if (room > 8192) room = 8192;
        ssize_t n = wsap_pipe_read(stream, buf->data + buf->size, room);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            return -1;
        }
        if (!n) return 0;
        if (socket) wsap_socket_acknowledge(stream);
        buf->size += (size_t)n;
        buf->data[buf->size] = '\0';
    }
    return 1;
}

static bool decimal_length(const char *p, const char *end, size_t *length)
{
    while (p < end && (*p == ' ' || *p == '\t')) ++p;
    if (p == end || *p < '0' || *p > '9') return false;
    size_t value = 0;
    do {
        unsigned digit = (unsigned)(*p++ - '0');
        if (value > (BODY_LIMIT - digit) / 10u) return false;
        value = value * 10 + digit;
    } while (p < end && *p >= '0' && *p <= '9');
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r')) ++p;
    if (p != end) return false;
    *length = value;
    return true;
}

static bool content_length(const char *p, size_t size, size_t *length)
{
    static const char field[] = "Content-Length:";
    size_t width = sizeof(field) - 1;
    const char *end = p + size;
    while (p < end) {
        const char *line = memchr(p, '\n', (size_t)(end - p));
        if (!line) line = end;
        if ((size_t)(line - p) > width && !strncasecmp(p, field, width) &&
            decimal_length(p + width, line, length)) return true;
        if (line == end) break;
        p = line + 1;
    }
    return false;
}

/* Stop at the first full or partial separator. Its bytes do not count
 * against the header limit, even if they arrive in separate polls. */
static size_t scan_header(const char *bytes, size_t size, size_t start)
{
    if (size > HEADER_LIMIT + SEPARATOR_SIZE) size = HEADER_LIMIT + SEPARATOR_SIZE;
    while (start < size) {
        const char *cr = memchr(bytes + start, '\r', size - start);
        if (!cr) return size;
        start = (size_t)(cr - bytes);
        size_t n = size - start;
        if (n > SEPARATOR_SIZE) n = SEPARATOR_SIZE;
        if (!memcmp(cr, separator, n)) break;
        ++start;
    }
    return start;
}

enum wsap_frame_result wsap_frame_next(struct wsap_frame_reader *reader,
                                       const char **body, size_t *length)
{
    struct wsap_capture *buf = &reader->input;
    while (reader->consumed < buf->size) {
        const char *bytes = buf->data + reader->consumed;
        size_t size = buf->size - reader->consumed;
        if (!reader->header) {
            size_t n = scan_header(bytes, size, reader->scan);
            if (n > HEADER_LIMIT) return WSAP_FRAME_HEADER_TOO_LARGE;
            if (size - n < SEPARATOR_SIZE) {
                reader->scan = n;
                break;
            }
            reader->scan = 0;
            if (!content_length(bytes, n, &reader->length)) {
                reader->consumed += n + SEPARATOR_SIZE;
                continue;
            }
            reader->header = n + SEPARATOR_SIZE;
        }
        if (size - reader->header < reader->length) break;
        *body = bytes + reader->header;
        *length = reader->length;
        reader->consumed += reader->header + reader->length;
        reader->header = 0;
        return WSAP_FRAME_READY;
    }

    /* Move only the incomplete tail, once per drain. */
    if (reader->consumed) {
        buf->size -= reader->consumed;
        if (!buf->size && buf->capacity > 1024 * 1024) {
            wsap_frame_clear(reader);
        } else {
            if (buf->size) memmove(buf->data, buf->data + reader->consumed, buf->size);
            buf->data[buf->size] = '\0';
            reader->consumed = 0;
        }
    }
    return WSAP_FRAME_WAIT;
}
