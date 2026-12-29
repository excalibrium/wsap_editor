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

/* The byte length of the indentation of the line that ends at `offset`. A
 * break at `offset` ends the line before it. */
static size_t line_indent(const char *text, size_t offset, size_t *start)
{
    size_t begin = offset;
    while (begin > 0 && (text[begin - 1] == '\n' || text[begin - 1] == '\r'))
        begin--;
    while (begin > 0 && text[begin - 1] != '\n')
        begin--;
    if (start)
        *start = begin;
    size_t indent = 0;
    while (begin + indent < offset) {
        char c = text[begin + indent];
        if (c != ' ' && c != '\t')
            break;
        indent++;
    }
    return indent;
}

size_t editor_smart_indent(const char *text, size_t length,
                           const struct editor_language *language, size_t offset,
                           char *indent, size_t capacity)
{
    if (!text || offset > length)
        return 0;
    size_t start = 0;
    size_t base = line_indent(text, offset, &start);
    /* The last byte of the line before the break selects the level. */
    size_t last = offset;
    while (last > start && (text[last - 1] == '\n' || text[last - 1] == '\r' ||
                            text[last - 1] == ' ' || text[last - 1] == '\t'))
        last--;
    char previous = last > start ? text[last - 1] : '\0';
    size_t unit = language && language->indent ? strlen(language->indent) : 0;
    /* An opening bracket adds one level. A closing bracket removes one level
     * from the line that it starts. */
    bool deeper = previous != '\0' && is_opening(previous) &&
                  editor_bracket_kind(previous) != EDITOR_BRACKET_ANGLE;
    bool shallower = previous != '\0' && !is_opening(previous) &&
                     editor_bracket_kind(previous) != EDITOR_BRACKET_NONE &&
                     base >= unit;
    size_t keep = shallower ? base - unit : base;
    size_t total = keep + (deeper ? unit : 0);
    if (!indent || capacity == 0)
        return total;
    size_t done = 0;
    for (size_t i = 0; i < keep && done < capacity; i++)
        indent[done++] = text[start + i];
    if (deeper) {
        for (size_t i = 0; i < unit && done < capacity; i++)
            indent[done++] = language->indent[i];
    }
    return done;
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
    char quote = '\0';
    bool escaped = false;
    for (size_t i = start; i + token_length <= end; i++) {
        if (quote == '\0' && memcmp(text + i, token, token_length) == 0)
            return i - start;
        if (quotes)
            quote_step(text[i], quotes, &quote, &escaped);
    }
    return end - start;
}
