#ifndef WSAP_UI_TERMINAL_LINKS_H
#define WSAP_UI_TERMINAL_LINKS_H

#include "ide/project.h"
#include "terminal/terminal.h"

typedef struct wsap_terminal_link {
    bool is_url;
    uint32_t line, col;
    /* Half-open byte range in a logical line, converted to cells by the view. */
    size_t start, end;
    char target[4096];
} wsap_terminal_link;

/* An OSC 8 destination is authoritative. Plain text is scanned at byte pos. */
bool wsap_terminal_link_parse(const struct wsap_term *term, const wsap_project *project,
                              const char *text, size_t pos, bool osc, wsap_terminal_link *out);

/* Scans a line of a file in directory. Tries a relative path there, in the
 * directories above it within the project, and in the project roots. */
bool wsap_editor_link_parse(const wsap_project *project, const char *directory, const char *text,
                            size_t pos, wsap_terminal_link *out);

#endif
