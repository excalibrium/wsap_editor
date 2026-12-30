#ifndef EDITOR_EDIT_H
#define EDITOR_EDIT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* The bracket characters that the editor matches and closes. */
enum editor_bracket_kind {
    EDITOR_BRACKET_NONE = 0,
    EDITOR_BRACKET_PAREN,
    EDITOR_BRACKET_SQUARE,
    EDITOR_BRACKET_BRACE,
    EDITOR_BRACKET_ANGLE,
};

/* The comment tokens of a language. An empty token turns the feature off. */
struct editor_comment_style {
    /* The token that starts a comment at any place of a line, such as "//". */
    const char *line;
    /* The tokens that wrap a block comment. A C comment uses a slash-star
     * start and a star-slash end. */
    const char *block_start;
    const char *block_end;
};

/* The marks of a block in a language, apart from brackets. */
enum editor_blocks {
    EDITOR_BLOCKS_BRACKETS = 0, /* No other marks. */
    EDITOR_BLOCKS_COLON,        /* A colon at the end of a line, as in YAML. */
    EDITOR_BLOCKS_PYTHON,
    EDITOR_BLOCKS_SHELL,
    EDITOR_BLOCKS_LUA,
};

/* The language rules that the edit engine uses. */
struct editor_language {
    const char *name;
    struct editor_comment_style comments;
    /* The characters of a quote pair. An empty string turns the rule off. */
    const char *quotes;
    /* One level of indentation, as a byte string. */
    const char *indent;
    enum editor_blocks blocks;
};

/* A direction of a bracket match. */
enum editor_bracket_search {
    EDITOR_BRACKET_FORWARD = 0,
    EDITOR_BRACKET_BACKWARD,
};

/* The bracket kind of `c`, or `EDITOR_BRACKET_NONE`. */
enum editor_bracket_kind editor_bracket_kind(char c);
/* True when `c` closes a bracket of the kind. */
bool editor_bracket_closes(enum editor_bracket_kind kind, char c);
/* The character that closes a bracket of the kind. */
char editor_bracket_close(enum editor_bracket_kind kind);
/* The character that opens a bracket of the kind. */
char editor_bracket_open(enum editor_bracket_kind kind);

/* Either side of a bracket pair, or a symmetric quote, can surround text. */
bool editor_delimiter_pair(char typed, char *open, char *close);

/* Finds the bracket that pairs with the bracket at `offset`. The search skips a
 * bracket inside a quoted string when the language has quotes. It returns
 * false when the text holds no pair. */
bool editor_bracket_match(const char *text, size_t length,
                          const struct editor_language *language, size_t offset,
                          size_t *match);

/* What an inserted character does to the text. */
enum editor_auto_close_action {
    /* The character stays as typed. */
    EDITOR_AUTO_CLOSE_NONE = 0,
    /* The editor also inserts the closing character. */
    EDITOR_AUTO_CLOSE_PAIR,
    /* The character is the closing character that is already at the caret, so
     * the editor moves the caret and inserts nothing. */
    EDITOR_AUTO_CLOSE_SKIP,
};

struct editor_auto_close_result {
    enum editor_auto_close_action action;
    /* The bytes to insert after the typed character. */
    char close;
};

/* Decides what the editor does when `typed` arrives at `offset` of the text.
 * A closing character skips when it is already there. An opening character
 * pairs when the language holds its closing character in `quotes`. */
struct editor_auto_close_result editor_auto_close(const char *text, size_t length,
                                                  const struct editor_language *language,
                                                  size_t offset, char typed);

/* The level of the line after a line. */
enum editor_indent_step {
    EDITOR_INDENT_KEEP = 0,
    EDITOR_INDENT_MORE, /* The line starts a block. */
    EDITOR_INDENT_LESS, /* The line is the last one of its block, such as a return in Python. */
    /* The line can be a pattern, which starts a block inside the case of a shell only. */
    EDITOR_INDENT_PATTERN,
};

/* The functions below take one line. A comment at its end does not matter, and
 * neither do its line break and the blanks around it. */

/* A closing bracket already has the level of its block, so it changes nothing. */
enum editor_indent_step editor_indent_step(const char *line, size_t length,
                                           const struct editor_language *language);

/* False for a line that is blank or holds only a comment. */
bool editor_has_code(const char *line, size_t length, const struct editor_language *language);

/* True if the line starts with a word that ends a block or starts the next part
 * of one, such as `end` in Lua and `else` in Python. */
bool editor_ends_block(const char *line, size_t length, const struct editor_language *language);

/* True if the line starts the block that the first word of `end` ends. */
bool editor_starts_block(const char *line, size_t length, const char *end, size_t end_length,
                         const struct editor_language *language);

/* The state of a word that ends a block while it is being typed. */
enum editor_block_word {
    EDITOR_BLOCK_WORD_NONE = 0, /* The line does not start with such a word. */
    EDITOR_BLOCK_WORD_PART,     /* It can become one, or it was one before this character. */
    EDITOR_BLOCK_WORD_DONE,     /* The character before the caret completes it. */
};

/* The longest block keyword and one byte to distinguish a longer identifier. */
#define EDITOR_BLOCK_PREFIX 8

/* Returns true if the last input byte can complete a block keyword. With zero bytes,
 * checks whether the language supports block keywords. */
bool editor_can_end_block(const struct editor_language *language, const char *input, size_t length);

/* Classifies a line from its first EDITOR_BLOCK_PREFIX bytes after indentation,
 * or all remaining bytes if shorter. The caret offset excludes indentation.
 * Pass the byte before the caret as previous, or zero at the start. */
enum editor_block_word editor_block_word_prefix(const char *prefix, size_t length, uint64_t caret,
                                                char previous, const struct editor_language *language);

/* Classifies the first word at the given byte offset in a complete line.
 * In Python, the colon completes the word. */
enum editor_block_word editor_block_word(const char *line, size_t length, size_t caret,
                                         const struct editor_language *language);

/* The byte column of the first comment token of the line that holds `offset`,
 * or the line length when the line has none. A token inside a quoted string
 * does not count. In a shell and in YAML, neither does a token inside a word. */
size_t editor_comment_start(const char *text, size_t length,
                            const struct editor_language *language, size_t offset);

#endif
