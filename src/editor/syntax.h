#ifndef EDITOR_SYNTAX_H
#define EDITOR_SYNTAX_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Supported syntax highlighting languages. */
enum wsap_lang {
    WSAP_LANG_PLAIN = 0,
    WSAP_LANG_C,
    WSAP_LANG_CPP,
    WSAP_LANG_RUST,
    WSAP_LANG_PYTHON,
    WSAP_LANG_JS,
    WSAP_LANG_TS,
    WSAP_LANG_JSON,
    WSAP_LANG_TOML,
    WSAP_LANG_YAML,
    WSAP_LANG_SHELL,
    WSAP_LANG_HTML,
    WSAP_LANG_CSS,
    WSAP_LANG_GO,
    WSAP_LANG_ZIG,
    WSAP_LANG_SQL,
    WSAP_LANG_MAKEFILE,
    WSAP_LANG_DIFF,
    WSAP_LANG_LUA,
    WSAP_LANG_MARKDOWN,
    WSAP_LANG_QUERY,
    WSAP_LANG_VIMDOC,
    WSAP_LANG_COUNT,
};

/* Semantic token category used for syntax coloring. */
enum wsap_tok_kind {
    WSAP_TOK_DEFAULT = 0,
    WSAP_TOK_KEYWORD,
    WSAP_TOK_TYPE,
    WSAP_TOK_STRING,
    WSAP_TOK_COMMENT,
    WSAP_TOK_NUMBER,
    WSAP_TOK_FUNCTION,
    WSAP_TOK_CONSTANT,
    WSAP_TOK_OPERATOR,
    WSAP_TOK_PUNCTUATION,
    WSAP_TOK_PREPROC,
    WSAP_TOK_ATTRIBUTE,
    WSAP_TOK_HEADING,
    WSAP_TOK_EMPHASIS,
    WSAP_TOK_LINK,
    WSAP_TOK_VARIABLE,
    WSAP_TOK_FIELD,
    WSAP_TOK_PROPERTY,
    WSAP_TOK_TAG,
    WSAP_TOK_ERROR,
};

/* A single highlighted span relative to the start of a line. */
struct wsap_tok {
    /* Byte offset from the start of the line. */
    uint32_t start;
    /* Byte length of the token. */
    uint32_t len;
    /* Token kind from enum wsap_tok_kind. */
    uint8_t kind;
};

/* Category of a foldable line range. */
enum wsap_fold_kind {
    WSAP_FOLD_BLOCK = 0,
    WSAP_FOLD_COMMENT,
    WSAP_FOLD_PREPROC,
    WSAP_FOLD_REGION,
};

/* A foldable multi-line region with its nesting depth. */
struct wsap_syntax_fold {
    uint32_t start_line;
    uint32_t end_line;
    /* Zero-based nesting depth inside enclosing fold ranges. */
    uint32_t depth;
    /* Fold category from enum wsap_fold_kind. */
    uint8_t kind;
};

/* Structural category of an outline symbol. */
enum wsap_symbol_kind {
    WSAP_SYM_FUNCTION = 0,
    WSAP_SYM_METHOD,
    WSAP_SYM_STRUCT,
    WSAP_SYM_ENUM,
    WSAP_SYM_TYPE,
    WSAP_SYM_CLASS,
    WSAP_SYM_INTERFACE,
    WSAP_SYM_MODULE,
    WSAP_SYM_CONSTANT,
    WSAP_SYM_VARIABLE,
    WSAP_SYM_HEADING,
    WSAP_SYM_SECTION,
    WSAP_SYM_FIELD,
    WSAP_SYM_PROPERTY,
    WSAP_SYM_ENUM_MEMBER,
};

/* An outline symbol extracted from a parsed syntax tree or lexer scan. */
struct wsap_symbol {
    char name[128];
    uint8_t kind;
    uint32_t start_line;
    uint32_t end_line;
    uint32_t start_col;
    uint32_t depth;
};

/* Borrows fold ranges and symbols from a syntax engine. */
struct wsap_syntax_outline {
    const struct wsap_syntax_fold *folds;
    size_t fold_count;
    const struct wsap_symbol *symbols;
    size_t symbol_count;
};

/* Opaque syntax engine holding parser state, line states, folds, and symbols. */
struct wsap_syntax;
struct editor_text;

/* Detects a language from file path (filename and extension) and optional
 * first line (shebang or diff header). Returns WSAP_LANG_PLAIN when no rule
 * matches. */
enum wsap_lang wsap_lang_detect(const char *path, const char *first_line);

/* Returns the language for the len-byte identifier id, such as a Markdown code
 * fence tag or an LSP languageId ("py", "typescript"). Ignores ASCII case.
 * Returns WSAP_LANG_PLAIN when id is unknown. */
enum wsap_lang wsap_lang_from_id(const char *id, size_t len);

/* Returns the human-readable display name of lang. */
const char *wsap_lang_name(enum wsap_lang lang);

/* Returns the line-comment prefix of lang, or NULL when lang has none. */
const char *wsap_lang_comment_line(enum wsap_lang lang);

/* Writes the block-comment opening and closing delimiters of lang to open and
 * close when non-NULL. Returns false when lang does not define block comments. */
bool wsap_lang_comment_block(enum wsap_lang lang, const char **open,
                             const char **close);

/* Allocates a syntax engine configured for lang. Returns NULL on allocation
 * failure. */
struct wsap_syntax *wsap_syntax_create(enum wsap_lang lang);

/* Destroys syn and releases all parser and cached buffer allocations. */
void wsap_syntax_destroy(struct wsap_syntax *syn);

/* Estimates the bytes of disposable parse data, excluding the source.
 * Returns zero for NULL. */
uint64_t wsap_syntax_cache_size(const struct wsap_syntax *syn);

/* Releases parse data and preserves the language and source. The next
 * syntax query rebuilds the data on demand. Accepts NULL. */
void wsap_syntax_clear_cache(struct wsap_syntax *syn);

/* Changes the active language of syn and clears cached parse state. */
void wsap_syntax_set_lang(struct wsap_syntax *syn, enum wsap_lang lang);

/* Returns the active language of syn. */
enum wsap_lang wsap_syntax_lang(const struct wsap_syntax *syn);

/* Borrows text until the next bind, explicit parse, or destruction. Syntax
 * queries parse the current contents on demand, including subsequent edits.
 * Keep text alive and do not mutate it during a query. */
void wsap_syntax_bind(struct wsap_syntax *syn, const struct editor_text *text);

/* Enables on-demand lexer state for a view that borrows text. This mode
 * persists across cache resets and language changes. The view must poll
 * wsap_syntax_resume() after input pauses if wsap_syntax_pending() is true. */
void wsap_syntax_enable_interactive(struct wsap_syntax *syn);

/* Reports whether a view needs parser recovery. Returns false for NULL
 * and when the parser lacks progress callbacks. */
bool wsap_syntax_pending(const struct wsap_syntax *syn);

/* Starts or polls a worker on the view thread after an input pause. While
 * recovery is pending, syntax queries use the lexer. Returns true when the
 * tree replaces the lexer and the view must discard cached tokens and folds. */
bool wsap_syntax_resume(struct wsap_syntax *syn);

/* Parses len UTF-8 bytes from utf8, using tree-sitter when enabled for the
 * active language and falling back to the built-in lexer otherwise. The call
 * compares utf8 with the text parsed before and parses only the part that
 * changed. Returns false on allocation failure. */
bool wsap_syntax_parse(struct wsap_syntax *syn, const char *utf8, size_t len);

/* Lines before first retain their tokens and positions. The unchanged
 * suffix starts at old_after in the previous text and new_after now. */
struct wsap_syntax_change {
    uint32_t first;
    uint32_t old_after;
    uint32_t new_after;
};

/* Reports the text and token changes since revision for a bound text.
 * Returns false when the caller must discard the whole cache, including
 * after a language change. */
bool wsap_syntax_changed_lines(struct wsap_syntax *syn, uint64_t revision,
                               struct wsap_syntax_change *change);

/* Emits sorted syntax tokens for one line into out_toks (up to max_toks).
 * line_start is the byte offset of the line inside the parsed buffer; line_len
 * and utf8_line describe the line content without its terminator. Returns the
 * number of tokens written. */
size_t wsap_syntax_tokens_for_line(struct wsap_syntax *syn,
                                   uint32_t line_idx, uint32_t line_start,
                                   uint32_t line_len, const char *utf8_line,
                                   struct wsap_tok *out_toks, size_t max_toks);

/* Returns an outline covering [first, after), including enclosing scopes.
 * A cached outline or a lexer scan can include entries outside the interval.
 * Pass 0 and UINT32_MAX for the whole document. An empty interval or NULL
 * engine returns an empty outline. The next outline query, parse, cache
 * reset, or destruction invalidates the borrowed entries. */
struct wsap_syntax_outline wsap_syntax_outline_for_lines(struct wsap_syntax *syn,
                                                         uint32_t first, uint32_t after);

/* Returns folds and multiline symbols for the gutter and sticky headers.
 * The result can omit single-line symbols. While a reparse is pending,
 * the view can use the previous outline shifted to current line positions.
 * Use wsap_syntax_outline_for_lines() for navigation and folding commands. */
struct wsap_syntax_outline wsap_syntax_view_outline(struct wsap_syntax *syn,
                                                    uint32_t first, uint32_t after);

/* Copies up to max_folds fold ranges into out_folds. The first call after a
 * parse of a changed text collects the ranges and symbols. Returns the total
 * number of fold ranges available (caller compares against max_folds to detect
 * truncation). */
size_t wsap_syntax_folds(struct wsap_syntax *syn,
                         struct wsap_syntax_fold *out_folds, size_t max_folds);

/* Copies up to max_syms outline symbols into out_syms, which the first call
 * after a parse collects like wsap_syntax_folds(). Returns the total number of
 * symbols available. */
size_t wsap_syntax_symbols(struct wsap_syntax *syn,
                           struct wsap_symbol *out_syms, size_t max_syms);

/* Expands the byte range [start, end) to the smallest enclosing syntax node or
 * structural delimiter range strictly larger than [start, end). Returns false
 * when no strictly larger range exists. */
bool wsap_syntax_select_larger(struct wsap_syntax *syn, uint32_t start,
                               uint32_t end, uint32_t *out_s, uint32_t *out_e);

/* Shrinks the byte range [start, end) to the first child syntax node or inner
 * structural range strictly smaller than [start, end). Returns false when no
 * smaller range exists. */
bool wsap_syntax_select_smaller(struct wsap_syntax *syn, uint32_t start,
                                uint32_t end, uint32_t *out_s, uint32_t *out_e);

/* Moves the byte range [start, end) to the next sibling syntax node or
 * structural range. Returns false when no next sibling exists. */
bool wsap_syntax_select_next(struct wsap_syntax *syn, uint32_t start,
                             uint32_t end, uint32_t *out_s, uint32_t *out_e);

/* Moves the byte range [start, end) to the previous sibling syntax node or
 * structural range. Returns false when no previous sibling exists. */
bool wsap_syntax_select_prev(struct wsap_syntax *syn, uint32_t start,
                             uint32_t end, uint32_t *out_s, uint32_t *out_e);

/* Finds the byte range of the innermost symbol definition enclosing offset.
 * Returns false when offset does not fall inside any symbol. */
bool wsap_syntax_select_enclosing_symbol(struct wsap_syntax *syn,
                                         uint32_t offset, uint32_t *out_s,
                                         uint32_t *out_e);

#endif
