#ifndef WSAP_IDE_PROCESS_FRAMING_H
#define WSAP_IDE_PROCESS_FRAMING_H

#include "ide/process/subprocess.h"

/* A zero-initialized reader for one LSP or DAP stream. Call wsap_frame_clear
 * before discarding the reader or connecting it to another stream. */
struct wsap_frame_reader {
    struct wsap_capture input;
    size_t consumed;
    /* Offsets from the first unconsumed byte survive buffer compaction. */
    size_t scan, header, length;
};

/* Result of requesting the next message from a stream. */
enum wsap_frame_result {
    WSAP_FRAME_WAIT,             /* More input is required. */
    WSAP_FRAME_READY,            /* The caller can dispatch one complete body. */
    WSAP_FRAME_HEADER_TOO_LARGE, /* The header exceeds 64 KiB. */
};

/* Reads up to budget chunks without blocking. Pass socket for an adapter's
 * loopback stream. Returns 1 while open, 0 at EOF, or -1 with errno on error.
 * Drain complete frames even after EOF. The caller retains the stream. */
int wsap_frame_receive(struct wsap_frame_reader *reader, wsap_pipe stream,
                       unsigned budget, bool socket);

/* Returns the next body as borrowed bytes valid until the next reader operation.
 * Skips malformed headers. Drain to WAIT before reading more. Close the stream
 * on HEADER_TOO_LARGE. */
enum wsap_frame_result wsap_frame_next(struct wsap_frame_reader *reader,
                                       const char **body, size_t *length);

/* Releases input storage and resets the reader to its initial state. */
void wsap_frame_clear(struct wsap_frame_reader *reader);

/* Queues a complete Content-Length message. The caller retains body.
 * Returns false without queuing a partial frame on failure. */
bool wsap_frame_append(struct wsap_capture *queue, const char *body, size_t length);

#endif
