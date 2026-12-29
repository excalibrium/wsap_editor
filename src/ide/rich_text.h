#ifndef WSAP_IDE_RICH_TEXT_H
#define WSAP_IDE_RICH_TEXT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Display attributes of a text run, combinable as bits. */
enum wsap_rich_style {
    WSAP_RICH_BOLD = 1u << 0,
    WSAP_RICH_ITALIC = 1u << 1,
    WSAP_RICH_CODE = 1u << 2,       /* Inline code. */
    WSAP_RICH_LINK = 1u << 3,
    WSAP_RICH_QUOTE = 1u << 4,
    WSAP_RICH_MARKER = 1u << 5,     /* List bullet or number and its space. */
    WSAP_RICH_CODE_BLOCK = 1u << 6, /* Colored by the token kind of the run. */
    WSAP_RICH_RULE = 1u << 7,       /* A whole line shown as a horizontal rule. */
};

/* Styled byte range [start, start + len). styles combines wsap_rich_style bits.
 * tok is an enum wsap_tok_kind value. url is the link target, or NULL without
 * WSAP_RICH_LINK. The text owns it. */
struct wsap_rich_run {
    size_t start;
    size_t len;
    char *url;
    unsigned styles;
    uint8_t tok;
};

/* Monospaced display text. runs are sorted and do not overlap; text outside every
 * run is unstyled. Initialize to zero. text is NULL until the first append and
 * NUL-terminated afterward. */
struct wsap_rich_text {
    char *text;
    size_t len;
    size_t cap;
    struct wsap_rich_run *runs;
    size_t run_count;
    size_t run_cap;
};

/* Appends len bytes of UTF-8 as literal text with the given styles. Replaces each
 * tab with four spaces and each no-break space with a space, and links http and
 * https URLs. Returns false on allocation failure, after which rt remains valid but
 * can hold part of the text. */
bool wsap_rich_text_append(struct wsap_rich_text *rt, const char *utf8, size_t len,
                           unsigned styles);

/* Appends len bytes of UTF-8 as a link to url, which the call copies. Failure
 * behaves as in wsap_rich_text_append(). */
bool wsap_rich_text_append_link(struct wsap_rich_text *rt, const char *utf8, size_t len,
                                const char *url);

/* Appends a horizontal rule on a line of its own. Failure behaves as in
 * wsap_rich_text_append(). */
bool wsap_rich_text_append_rule(struct wsap_rich_text *rt);

/* Appends rendered Markdown, starting on a new line. Highlights fenced code whose
 * language wsap_lang_from_id() recognizes. Failure behaves as in
 * wsap_rich_text_append(). */
bool wsap_rich_text_append_markdown(struct wsap_rich_text *rt, const char *md, size_t len);

/* Returns the run that contains byte offset off. If there is none, returns the
 * next run, or NULL after the last one. */
const struct wsap_rich_run *wsap_rich_text_run_at(const struct wsap_rich_text *rt, size_t off);

/* Releases the memory owned by rt and zeros it. Accepts NULL. */
void wsap_rich_text_free(struct wsap_rich_text *rt);

#endif
