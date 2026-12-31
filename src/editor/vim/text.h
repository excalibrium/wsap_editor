#ifndef WSAP_EDITOR_VIM_TEXT_H
#define WSAP_EDITOR_VIM_TEXT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "editor/syntax.h"
#include "editor/text.h"

/* Motions and text objects of the Vim engine. All offsets are byte offsets of
 * whole UTF-8 characters. Nothing here changes the text or keeps state. */

struct vim_range {
    uint64_t start;
    uint64_t end; /* Exclusive. */
    bool linewise;
};

/* What a motion between symbols looks for. */
enum vim_symbols {
    VIM_SYMBOL_FUNCTION,
    VIM_SYMBOL_CLASS,
    VIM_SYMBOL_SECTION, /* Classes, or functions in a file without classes. */
};

/* Writes one character and returns its length. Returns 0 if cp is not valid. */
size_t vim_encode(uint32_t cp, char out[4]);
/* Returns the byte at off, or 0 past the end. */
unsigned char vim_byte(const struct editor_text *text, uint64_t off);
/* Return the start of the next character, up to limit, or the previous one. */
uint64_t vim_next(const struct editor_text *text, uint64_t off, uint64_t limit);
uint64_t vim_prev(const struct editor_text *text, uint64_t off);
/* Returns a NUL-terminated copy that the caller frees, or NULL. length can be
 * NULL. */
char *vim_copy(const struct editor_text *text, uint64_t start, uint64_t end, size_t *length);
bool vim_is_space(unsigned char c);
bool vim_is_word(unsigned char c);

/* Returns the line that holds off, clamped to the text. */
uint32_t vim_line_of(const struct editor_text *text, uint64_t off);
/* Returns a line, clamped to the text. */
struct editor_line vim_line(const struct editor_text *text, uint32_t line);
/* Returns off, moved from the end of its line to the last character. */
uint64_t vim_clamp(const struct editor_text *text, uint32_t line, uint64_t off);
uint64_t vim_first_non_blank(const struct editor_text *text, uint32_t line);
bool vim_line_is_blank(const struct editor_text *text, uint32_t line);
/* Returns whole lines, both ends included, with the last line break. */
struct vim_range vim_lines(const struct editor_text *text, uint32_t first, uint32_t last);

/* Word motions. A big word is anything between blanks. An empty line counts as
 * a word, except for the end motions. */
uint64_t vim_word_forward(const struct editor_text *text, uint64_t off, bool big);
uint64_t vim_word_back(const struct editor_text *text, uint64_t off, bool big);
/* Return the last character of the next or previous word. */
uint64_t vim_word_end(const struct editor_text *text, uint64_t off, bool big);
uint64_t vim_word_end_back(const struct editor_text *text, uint64_t off, bool big);
/* Returns the end of the run of word, punctuation, or blank characters at off. */
uint64_t vim_run_end(const struct editor_text *text, uint64_t off, bool big);

uint64_t vim_paragraph(const struct editor_text *text, uint64_t off, bool forward);
uint64_t vim_sentence(const struct editor_text *text, uint64_t off, bool forward);
/* Finds the count-th target on the line of off. A till motion stops one
 * character before it. */
bool vim_find_char(const struct editor_text *text, uint64_t off, char target, bool forward,
                   bool till, uint32_t count, uint64_t *out);
/* Finds the partner of the bracket at off or later on its line. */
bool vim_match_bracket(const struct editor_text *text, uint64_t off, uint64_t *out);
/* Finds the count-th enclosing bracket that has its partner on the other side
 * of off. bracket is one of (){}[]<>, and gives the direction. */
bool vim_unmatched(const struct editor_text *text, uint64_t off, char bracket, uint32_t count,
                   uint64_t *out);
/* Finds the next or previous line with less (-1), equal (0), or more (1)
 * indentation than line. Skips blank lines. */
bool vim_indent_line(const struct editor_text *text, uint32_t line, bool forward, int more,
                     uint32_t *out);
/* Writes the first or last character offset of the next or previous matching
 * symbol. Returns false if syntax is NULL or no symbol matches. */
bool vim_symbol(const struct editor_text *text, struct wsap_syntax *syntax, uint64_t off,
                enum vim_symbols kind, bool forward, bool end, uint64_t *out);
/* Writes the start of the next or previous comment, grouping consecutive
 * full-line comments. Requires syntax for text and can populate its cache.
 * Returns false if syntax is NULL or no comment matches. */
bool vim_comment(const struct editor_text *text, struct wsap_syntax *syntax, uint64_t off,
                 bool forward, uint64_t *out);

/* Finds the text object that kind names after i or a. syntax can be NULL,
 * which leaves out functions, classes, and comments. A comment is 'C'. */
bool vim_object(const struct editor_text *text, struct wsap_syntax *syntax, uint64_t off, char kind,
                bool around, uint32_t count, struct vim_range *out);
/* Finds the nearest pair of brackets (kind b) or quotes (kind q). */
bool vim_any_pair(const struct editor_text *text, uint64_t off, char kind, bool around,
                  struct vim_range *out);

/* Finds the number at off or later on its line, and writes its text after
 * adding delta. */
bool vim_add_to_number(const struct editor_text *text, uint64_t off, int64_t delta,
                       struct vim_range *range, char out[80]);
/* Returns a copy in lowercase (u), uppercase (U), or swapped case (~). */
char *vim_change_case(const char *bytes, size_t length, char mode, size_t *out_length);

#endif /* WSAP_EDITOR_VIM_TEXT_H */
