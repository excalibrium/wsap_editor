#ifndef WSAP_TEST_FRAME_H
#define WSAP_TEST_FRAME_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* Reads one Content-Length message into an owned string. Returns false on
 * EOF or failure. The byte length excludes the terminating NUL. */
static inline bool read_frame(FILE *in, char **out_body, size_t *out_len)
{
    size_t content_len = 0u;
    char line[512];
    for (;;) {
        if (!fgets(line, sizeof(line), in)) return false;
        if (strcmp(line, "\r\n") == 0 || strcmp(line, "\n") == 0) break;
        if (strncasecmp(line, "Content-Length:", 15) == 0) {
            content_len = (size_t)strtoul(line + 15, NULL, 10);
        }
    }
    if (!content_len || content_len == SIZE_MAX) return false;
    char *body = malloc(content_len + 1u);
    if (!body) return false;
    size_t got = fread(body, 1u, content_len, in);
    if (got != content_len) {
        free(body);
        return false;
    }
    body[got] = '\0';
    *out_body = body;
    if (out_len) *out_len = got;
    return true;
}

/* Writes and flushes one Content-Length message to the test client. */
static inline void write_frame(FILE *out, const char *body)
{
    size_t len = strlen(body);
    fprintf(out, "Content-Length: %zu\r\n\r\n", len);
    fwrite(body, 1u, len, out);
    fflush(out);
}

#endif
