#define _GNU_SOURCE

#include "editor/edit.h"

#include <string.h>

enum editor_bracket_kind editor_bracket_kind(char c)
{
    switch (c) {
    case '(':
    case ')':
        return EDITOR_BRACKET_PAREN;
    case '[':
    case ']':
        return EDITOR_BRACKET_SQUARE;
    case '{':
    case '}':
        return EDITOR_BRACKET_BRACE;
    case '<':
    case '>':
        return EDITOR_BRACKET_ANGLE;
    default:
        break;
    }
    return EDITOR_BRACKET_NONE;
}

char editor_bracket_open(enum editor_bracket_kind kind)
{
    switch (kind) {
    case EDITOR_BRACKET_PAREN:
        return '(';
    case EDITOR_BRACKET_SQUARE:
        return '[';
    case EDITOR_BRACKET_BRACE:
        return '{';
    case EDITOR_BRACKET_ANGLE:
        return '<';
    case EDITOR_BRACKET_NONE:
        break;
    }
    return '\0';
}

char editor_bracket_close(enum editor_bracket_kind kind)
{
    switch (kind) {
    case EDITOR_BRACKET_PAREN:
        return ')';
    case EDITOR_BRACKET_SQUARE:
        return ']';
    case EDITOR_BRACKET_BRACE:
        return '}';
    case EDITOR_BRACKET_ANGLE:
        return '>';
    case EDITOR_BRACKET_NONE:
        break;
    }
    return '\0';
}

bool editor_bracket_closes(enum editor_bracket_kind kind, char c)
{
    return kind != EDITOR_BRACKET_NONE && editor_bracket_close(kind) == c;
}

bool editor_delimiter_pair(char typed, char *open, char *close)
{
    if (!open || !close) return false;
    if (typed == '"' || typed == '\'' || typed == '`') {
        *open = *close = typed;
        return true;
    }
    enum editor_bracket_kind kind = editor_bracket_kind(typed);
    if (kind == EDITOR_BRACKET_NONE) return false;
    *open = editor_bracket_open(kind);
    *close = editor_bracket_close(kind);
    return true;
}

static bool is_opening(char c)
{
    return c == '(' || c == '[' || c == '{' || c == '<';
}

static void quote_step(char c, const char *quotes, char *quote, bool *escaped)
{
    if (c == '\n') {
        *quote = '\0';
        *escaped = false;
        return;
    }
    if (*quote != '\0') {
        if (*escaped) {
            *escaped = false;
        } else if (c == '\\') {
            *escaped = true;
        } else if (c == *quote) {
            *quote = '\0';
        }
        return;
    }
    if (quotes && c != '\0' && strchr(quotes, c) != NULL)
        *quote = c;
}

bool editor_bracket_match(const char *text, size_t length,
                          const struct editor_language *language, size_t offset,
                          size_t *match)
{
    if (!text || offset >= length)
        return false;
    char target = text[offset];
    enum editor_bracket_kind kind = editor_bracket_kind(target);
    if (kind == EDITOR_BRACKET_NONE)
        return false;
    const char *quotes = (language && language->quotes && language->quotes[0] != '\0')
        ? language->quotes : NULL;
    bool forward = is_opening(target);
    char want = forward ? editor_bracket_close(kind) : editor_bracket_open(kind);
    char skip = forward ? editor_bracket_open(kind) : editor_bracket_close(kind);

    if (forward) {
        size_t line_start = offset;
        while (line_start > 0 && text[line_start - 1] != '\n')
            line_start--;
        char quote = '\0';
        bool escaped = false;
        if (quotes) {
            for (size_t k = line_start; k <= offset; k++)
                quote_step(text[k], quotes, &quote, &escaped);
        }
        size_t depth = 0;
        for (size_t i = offset + 1; i < length; i++) {
            char c = text[i];
            if (quote == '\0') {
                if (c == skip) {
                    depth++;
                } else if (c == want) {
                    if (depth == 0) {
                        if (match)
                            *match = i;
                        return true;
                    }
                    depth--;
                }
            }
            if (quotes)
                quote_step(c, quotes, &quote, &escaped);
        }
        return false;
    }

    /* Scan backward line by line so quote state is computed forward once per
     * line instead of rescanning from line start for every byte. */
    int64_t depth = 0;
    size_t scan_end = offset;
    while (scan_end > 0) {
        size_t line_start = scan_end;
        while (line_start > 0 && text[line_start - 1] != '\n')
            line_start--;
        char quote = '\0';
        bool escaped = false;
        int64_t bal = 0;
        bool has_want = false;
        int64_t max_want_bal = 0;
        for (size_t k = line_start; k < scan_end; k++) {
            char c = text[k];
            if (quote == '\0') {
                if (c == skip) {
                    bal++;
                } else if (c == want) {
                    if (!has_want || bal > max_want_bal) {
                        max_want_bal = bal;
                        has_want = true;
                    }
                    bal--;
                }
            }
            if (quotes)
                quote_step(c, quotes, &quote, &escaped);
        }
        int64_t total_bal = bal;
        int64_t target_bal = depth + total_bal + 1;
        if (has_want && max_want_bal >= target_bal) {
            quote = '\0';
            escaped = false;
            bal = 0;
            size_t found = 0;
            bool hit = false;
            for (size_t k = line_start; k < scan_end; k++) {
                char c = text[k];
                if (quote == '\0') {
                    if (c == skip) {
                        bal++;
                    } else if (c == want) {
                        if (bal == target_bal) {
                            found = k;
                            hit = true;
                        }
                        bal--;
                    }
                }
                if (quotes)
                    quote_step(c, quotes, &quote, &escaped);
            }
            if (hit) {
                if (match)
                    *match = found;
                return true;
            }
        }
        depth += total_bal;
        if (line_start == 0)
            break;
        scan_end = line_start - 1;
    }
    return false;
}

static bool quotes_hold(const struct editor_language *language, char close)
{
    if (!language || !language->quotes || close == '\0')
        return false;
    return strchr(language->quotes, close) != NULL;
}

struct editor_auto_close_result editor_auto_close(const char *text, size_t length,
                                                  const struct editor_language *language,
                                                  size_t offset, char typed)
{
    struct editor_auto_close_result result = {EDITOR_AUTO_CLOSE_NONE, '\0'};
    if (!text || offset > length)
        return result;
    if (quotes_hold(language, typed)) {
        /* The quote that is already at the caret moves the caret. */
        if (offset < length && text[offset] == typed) {
            result.action = EDITOR_AUTO_CLOSE_SKIP;
            return result;
        }
        result.action = EDITOR_AUTO_CLOSE_PAIR;
        result.close = typed;
        return result;
    }
    enum editor_bracket_kind kind = editor_bracket_kind(typed);
    if (kind == EDITOR_BRACKET_NONE)
        return result;
    if (!is_opening(typed)) {
        if (offset < length && text[offset] == typed)
            result.action = EDITOR_AUTO_CLOSE_SKIP;
        return result;
    }
    result.action = EDITOR_AUTO_CLOSE_PAIR;
    result.close = editor_bracket_close(kind);
    return result;
}

struct span {
    const char *text;
    size_t length;
};

static bool is_space(char c)
{
    return c != '\0' && strchr(" \t\r\n", c) != NULL;
}

static bool is_word(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' ||
           (unsigned char)c >= 0x80;
}

static enum editor_blocks blocks_of(const struct editor_language *language)
{
    return language ? language->blocks : EDITOR_BLOCKS_BRACKETS;
}

/* The line without its comment and the blanks around it. */
static struct span code_of(const char *line, size_t length, const struct editor_language *language)
{
    size_t start = 0, end = line ? editor_comment_start(line, length, language, 0) : 0;
    while (start < end && is_space(line[start]))
        start++;
    while (end > start && is_space(line[end - 1]))
        end--;
    return (struct span){line + start, end - start};
}

static struct span first_word(struct span code)
{
    size_t length = 0;
    while (length < code.length && is_word(code.text[length]))
        length++;
    return (struct span){code.text, length};
}

/* Finds a word in a list with a space between the words. */
static bool is_one_of(struct span word, const char *list)
{
    while (word.length && *list) {
        size_t length = strcspn(list, " ");
        if (length == word.length && !memcmp(list, word.text, length))
            return true;
        list += length;
        list += *list == ' ';
    }
    return false;
}

/* True for a line that ends with the parameters of a function in Lua. */
static bool is_function_header(struct span code)
{
    static const char keyword[] = "function";
    const size_t size = sizeof(keyword) - 1;
    size_t after = 0;
    for (size_t i = 0; i + size <= code.length; i++) {
        if (!memcmp(code.text + i, keyword, size) && (!i || !is_word(code.text[i - 1])) &&
            (i + size == code.length || !is_word(code.text[i + size])))
            after = i + size;
    }
    if (!after)
        return false;
    while (after < code.length &&
           (is_word(code.text[after]) || (code.text[after] != '\0' && strchr(" \t.:", code.text[after]))))
        after++;
    if (after == code.length || code.text[after] != '(')
        return false;
    const char *end = memchr(code.text + after, ')', code.length - after);
    return end == code.text + code.length - 1;
}

/* The word that tells which block a line starts, or an empty one. Python has it
 * at the start of the line, and the others at the end. */
static struct span block_keyword(struct span code, enum editor_blocks blocks)
{
    static const struct span none = {"", 0};
    size_t start = code.length;
    while (start && is_word(code.text[start - 1]))
        start--;
    struct span last = {code.text + start, code.length - start};
    switch (blocks) {
    case EDITOR_BLOCKS_PYTHON:
        return first_word(code);
    case EDITOR_BLOCKS_SHELL:
        if (is_one_of(last, "in"))
            return is_one_of(first_word(code), "case") ? last : none;
        while (start && is_space(code.text[start - 1]))
            start--;
        /* These are plain arguments in any other place. */
        return (!start || (code.text[start - 1] != '\0' && strchr(";)}", code.text[start - 1]))) &&
               is_one_of(last, "then do else") ? last : none;
    case EDITOR_BLOCKS_LUA:
        if (is_function_header(code))
            return (struct span){"function", 8};
        return is_one_of(last, "then do else repeat") ? last : none;
    default:
        return none;
    }
}

static const struct {
    enum editor_blocks blocks;
    char word[EDITOR_BLOCK_PREFIX];
    const char *starts; /* The keywords of the blocks that it ends. */
} block_ends[] = {
    {EDITOR_BLOCKS_PYTHON, "elif", "if elif"},
    {EDITOR_BLOCKS_PYTHON, "else", "if elif for while except"},
    {EDITOR_BLOCKS_PYTHON, "except", "try except"},
    {EDITOR_BLOCKS_PYTHON, "finally", "try except else"},
    {EDITOR_BLOCKS_SHELL, "elif", "then"},
    {EDITOR_BLOCKS_SHELL, "else", "then"},
    {EDITOR_BLOCKS_SHELL, "fi", "then else"},
    {EDITOR_BLOCKS_SHELL, "done", "do"},
    {EDITOR_BLOCKS_SHELL, "esac", "in"},
    {EDITOR_BLOCKS_LUA, "elseif", "then"},
    {EDITOR_BLOCKS_LUA, "else", "then"},
    {EDITOR_BLOCKS_LUA, "end", "then do else function"},
    {EDITOR_BLOCKS_LUA, "until", "repeat"},
};

/* The keywords of the blocks that a word ends, or NULL if it ends none. */
static const char *ended_by(struct span word, enum editor_blocks blocks)
{
    for (size_t i = 0; i < sizeof(block_ends) / sizeof(*block_ends); i++) {
        if (block_ends[i].blocks == blocks && is_one_of(word, block_ends[i].word))
            return block_ends[i].starts;
    }
    return NULL;
}

/* The number of brackets that the code leaves open, which is negative if it
 * closes more than it opens. `quoted` tells if a string goes on after it. */
static int open_brackets(struct span code, const struct editor_language *language, bool *quoted)
{
    int open = 0;
    char quote = '\0';
    bool escaped = false;
    for (size_t i = 0; i < code.length; i++) {
        if (quote == '\0' && code.text[i] != '\0' && strchr("([{", code.text[i]))
            open++;
        else if (quote == '\0' && code.text[i] != '\0' && strchr(")]}", code.text[i]))
            open--;
        quote_step(code.text[i], language ? language->quotes : NULL, &quote, &escaped);
    }
    *quoted = quote != '\0';
    return open;
}

enum editor_indent_step editor_indent_step(const char *line, size_t length,
                                           const struct editor_language *language)
{
    struct span code = code_of(line, length, language);
    if (!code.length)
        return EDITOR_INDENT_KEEP;
    enum editor_blocks blocks = blocks_of(language);
    char last = code.text[code.length - 1];
    if (is_opening(last) && editor_bracket_kind(last) != EDITOR_BRACKET_ANGLE)
        return EDITOR_INDENT_MORE;
    if (last == ':' && (blocks == EDITOR_BLOCKS_COLON || blocks == EDITOR_BLOCKS_PYTHON))
        return EDITOR_INDENT_MORE;
    if (blocks == EDITOR_BLOCKS_BRACKETS || blocks == EDITOR_BLOCKS_COLON)
        return EDITOR_INDENT_KEEP;
    if (blocks != EDITOR_BLOCKS_PYTHON && block_keyword(code, blocks).length)
        return EDITOR_INDENT_MORE;
    if (blocks == EDITOR_BLOCKS_LUA)
        return EDITOR_INDENT_KEEP;
    bool quoted;
    int open = open_brackets(code, language, &quoted);
    if (quoted)
        return EDITOR_INDENT_KEEP;
    if (blocks == EDITOR_BLOCKS_PYTHON && !open && last != '\\' &&
        is_one_of(first_word(code), "return pass break continue raise"))
        return EDITOR_INDENT_LESS;
    if (blocks == EDITOR_BLOCKS_SHELL && open < 0 && last == ')')
        return EDITOR_INDENT_PATTERN;
    /* A pattern with its commands on the same line has no block to leave. */
    if (blocks == EDITOR_BLOCKS_SHELL && open >= 0 && code.length > 1 && last == ';' &&
        code.text[code.length - 2] == ';')
        return EDITOR_INDENT_LESS;
    return EDITOR_INDENT_KEEP;
}

bool editor_has_code(const char *line, size_t length, const struct editor_language *language)
{
    return code_of(line, length, language).length > 0;
}

bool editor_ends_block(const char *line, size_t length, const struct editor_language *language)
{
    return ended_by(first_word(code_of(line, length, language)), blocks_of(language)) != NULL;
}

bool editor_starts_block(const char *line, size_t length, const char *end, size_t end_length,
                         const struct editor_language *language)
{
    enum editor_blocks blocks = blocks_of(language);
    const char *starts = ended_by(first_word(code_of(end, end_length, language)), blocks);
    return starts && is_one_of(block_keyword(code_of(line, length, language), blocks), starts);
}

bool editor_can_end_block(const struct editor_language *language, const char *input, size_t length)
{
    enum editor_blocks blocks = blocks_of(language);
    if (blocks == EDITOR_BLOCKS_BRACKETS || blocks == EDITOR_BLOCKS_COLON) return false;
    if (!length) return true;
    if (!input) return false;
    char last = input[length - 1];
    if (blocks == EDITOR_BLOCKS_PYTHON) return last == ':';
    for (size_t i = 0; i < sizeof(block_ends) / sizeof(*block_ends); i++) {
        const char *word = block_ends[i].word;
        if (block_ends[i].blocks == blocks && last == word[strlen(word) - 1]) return true;
    }
    return false;
}

enum editor_block_word editor_block_word(const char *line, size_t length, size_t caret,
                                         const struct editor_language *language)
{
    if (!line || caret > length) return EDITOR_BLOCK_WORD_NONE;
    return editor_block_word_prefix(line, length, caret, caret ? line[caret - 1] : 0, language);
}

enum editor_block_word editor_block_word_prefix(const char *line, size_t length, uint64_t caret,
                                                char previous, const struct editor_language *language)
{
    if (!line || !length) return EDITOR_BLOCK_WORD_NONE;
    enum editor_blocks blocks = blocks_of(language);
    struct span word = first_word(code_of(line, length, language));
    if (!word.length) return EDITOR_BLOCK_WORD_NONE;
    size_t end = (size_t)(word.text - line) + word.length;
    if (ended_by(word, blocks)) {
        bool done = blocks == EDITOR_BLOCKS_PYTHON ? caret > end && previous == ':' : caret == end;
        return done ? EDITOR_BLOCK_WORD_DONE : EDITOR_BLOCK_WORD_PART;
    }
    for (size_t i = 0; i < sizeof(block_ends) / sizeof(*block_ends); i++) {
        if (block_ends[i].blocks == blocks && !strncmp(block_ends[i].word, word.text, word.length))
            return EDITOR_BLOCK_WORD_PART;
    }
    return EDITOR_BLOCK_WORD_NONE;
}

size_t editor_comment_start(const char *text, size_t length,
                            const struct editor_language *language, size_t offset)
{
    if (!text || offset > length)
        return 0;
    size_t start = offset;
    while (start > 0 && text[start - 1] != '\n')
        start--;
    size_t end = start;
    while (end < length && text[end] != '\n')
        end++;
    const char *token = language && language->comments.line ? language->comments.line : NULL;
    size_t token_length = token ? strlen(token) : 0;
    if (token_length == 0)
        return end - start;
    const char *quotes = (language && language->quotes && language->quotes[0] != '\0')
        ? language->quotes : NULL;
    enum editor_blocks blocks = blocks_of(language);
    bool apart = blocks == EDITOR_BLOCKS_SHELL || blocks == EDITOR_BLOCKS_COLON;
    char quote = '\0';
    bool escaped = false;
    for (size_t i = start; i + token_length <= end; i++) {
        if (quote == '\0' && memcmp(text + i, token, token_length) == 0 &&
            (!apart || i == start || (text[i - 1] != '\0' && strchr(" \t;", text[i - 1]))))
            return i - start;
        if (quotes)
            quote_step(text[i], quotes, &quote, &escaped);
    }
    return end - start;
}
