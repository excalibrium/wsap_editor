#include "editor/syntax.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#ifdef WSAP_HAS_TREE_SITTER
#include <tree_sitter/api.h>
#ifdef WSAP_HAS_TS_C
#include <tree_sitter/tree-sitter-c.h>
#endif
#ifdef WSAP_HAS_TS_LUA
#include <tree_sitter/tree-sitter-lua.h>
#endif
#ifdef WSAP_HAS_TS_MARKDOWN
#include <tree_sitter/tree-sitter-markdown.h>
#endif
#ifdef WSAP_HAS_TS_QUERY
#include <tree_sitter/tree-sitter-query.h>
#endif
#ifdef WSAP_HAS_TS_VIMDOC
#include <tree_sitter/tree-sitter-vimdoc.h>
#endif
#endif

struct wsap_syntax {
    enum wsap_lang lang;
    char *buf;
    size_t len;
    size_t cap;
    uint32_t *line_starts;
    size_t line_count;
    size_t line_cap;
    uint8_t *line_states;
    size_t state_cap;
    struct wsap_syntax_fold *folds;
    size_t fold_count;
    size_t fold_cap;
    struct wsap_symbol *symbols;
    size_t sym_count;
    size_t sym_cap;
#ifdef WSAP_HAS_TREE_SITTER
    TSParser *parser;
    TSTree *tree;
    bool using_ts;
    bool tree_edited;
#endif
};

static bool grow_buf(void **ptr, size_t *cap, size_t needed, size_t elem_size)
{
    if (needed <= *cap) {
        return true;
    }
    size_t next = *cap ? *cap * 2 : 32;
    while (next < needed) {
        if (next > SIZE_MAX / 2) {
            next = needed;
            break;
        }
        next *= 2;
    }
    if (elem_size != 0 && next > SIZE_MAX / elem_size) {
        return false;
    }
    void *mem = realloc(*ptr, next * elem_size);
    if (!mem) {
        return false;
    }
    *ptr = mem;
    *cap = next;
    return true;
}

static bool str_ieq(const char *a, const char *b)
{
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
            return false;
        }
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static bool str_istartswith(const char *s, const char *prefix)
{
    while (*prefix) {
        if (tolower((unsigned char)*s) != tolower((unsigned char)*prefix)) {
            return false;
        }
        s++;
        prefix++;
    }
    return true;
}

static void copy_sym_name(char dst[128], const char *src, size_t len)
{
    while (len > 0 && isspace((unsigned char)*src)) {
        src++;
        len--;
    }
    while (len > 0 && isspace((unsigned char)src[len - 1])) {
        len--;
    }
    if (len >= 128) {
        len = 127;
    }
    if (len > 0) {
        memcpy(dst, src, len);
    }
    dst[len] = '\0';
}

static void push_fold(struct wsap_syntax *syn, uint32_t start_line,
                      uint32_t end_line, uint32_t depth, uint8_t kind)
{
    if (end_line <= start_line) {
        return;
    }
    if (!grow_buf((void **)&syn->folds, &syn->fold_cap, syn->fold_count + 1,
                  sizeof(*syn->folds))) {
        return;
    }
    syn->folds[syn->fold_count++] = (struct wsap_syntax_fold){
        .start_line = start_line,
        .end_line = end_line,
        .depth = depth,
        .kind = kind,
    };
}

static void push_symbol(struct wsap_syntax *syn, const char *name,
                        size_t name_len, uint8_t kind, uint32_t start_line,
                        uint32_t end_line, uint32_t start_col, uint32_t depth)
{
    if (name_len == 0) {
        return;
    }
    if (!grow_buf((void **)&syn->symbols, &syn->sym_cap, syn->sym_count + 1,
                  sizeof(*syn->symbols))) {
        return;
    }
    struct wsap_symbol *sym = &syn->symbols[syn->sym_count++];
    copy_sym_name(sym->name, name, name_len);
    sym->kind = kind;
    sym->start_line = start_line;
    sym->end_line = end_line;
    sym->start_col = start_col;
    sym->depth = depth;
}

static void emit_tok(struct wsap_tok *out, size_t max_out, size_t *count,
                     uint32_t start, uint32_t len, uint8_t kind)
{
    if (len == 0 || *count >= max_out) {
        return;
    }
    /* Merge consecutive identical tokens to keep line buffers compact. */
    if (*count > 0) {
        struct wsap_tok *prev = &out[*count - 1];
        if (prev->kind == kind && prev->start + prev->len == start) {
            prev->len += len;
            return;
        }
    }
    out[(*count)++] = (struct wsap_tok){
        .start = start,
        .len = len,
        .kind = kind,
    };
}

/* --- Language detection and metadata --- */

enum wsap_lang wsap_lang_detect(const char *path, const char *first_line)
{
    if (path && path[0] != '\0') {
        const char *slash = strrchr(path, '/');
        const char *bslash = strrchr(path, '\\');
        const char *base = path;
        if (slash && slash + 1 > base) {
            base = slash + 1;
        }
        if (bslash && bslash + 1 > base) {
            base = bslash + 1;
        }
        if (str_ieq(base, "makefile") || str_ieq(base, "gnumakefile") ||
            str_ieq(base, "cmakelists.txt")) {
            return WSAP_LANG_MAKEFILE;
        }
        if (str_ieq(base, ".bashrc") || str_ieq(base, ".zshrc") ||
            str_ieq(base, ".profile") || str_ieq(base, ".bash_profile") ||
            str_ieq(base, "dockerfile")) {
            return WSAP_LANG_SHELL;
        }
        const char *dot = strrchr(base, '.');
        if (dot && dot[1] != '\0') {
            const char *ext = dot + 1;
            if (str_ieq(ext, "c") || str_ieq(ext, "h")) {
                return WSAP_LANG_C;
            }
            if (str_ieq(ext, "cc") || str_ieq(ext, "cpp") ||
                str_ieq(ext, "cxx") || str_ieq(ext, "hh") ||
                str_ieq(ext, "hpp") || str_ieq(ext, "hxx") ||
                str_ieq(ext, "inl")) {
                return WSAP_LANG_CPP;
            }
            if (str_ieq(ext, "rs")) {
                return WSAP_LANG_RUST;
            }
            if (str_ieq(ext, "py") || str_ieq(ext, "pyi") ||
                str_ieq(ext, "pyw")) {
                return WSAP_LANG_PYTHON;
            }
            if (str_ieq(ext, "js") || str_ieq(ext, "mjs") ||
                str_ieq(ext, "cjs") || str_ieq(ext, "jsx")) {
                return WSAP_LANG_JS;
            }
            if (str_ieq(ext, "ts") || str_ieq(ext, "mts") ||
                str_ieq(ext, "cts") || str_ieq(ext, "tsx")) {
                return WSAP_LANG_TS;
            }
            if (str_ieq(ext, "json") || str_ieq(ext, "jsonc")) {
                return WSAP_LANG_JSON;
            }
            if (str_ieq(ext, "toml")) {
                return WSAP_LANG_TOML;
            }
            if (str_ieq(ext, "yml") || str_ieq(ext, "yaml")) {
                return WSAP_LANG_YAML;
            }
            if (str_ieq(ext, "sh") || str_ieq(ext, "bash") ||
                str_ieq(ext, "zsh") || str_ieq(ext, "fish") ||
                str_ieq(ext, "ksh")) {
                return WSAP_LANG_SHELL;
            }
            if (str_ieq(ext, "html") || str_ieq(ext, "htm") ||
                str_ieq(ext, "xml") || str_ieq(ext, "svg")) {
                return WSAP_LANG_HTML;
            }
            if (str_ieq(ext, "css") || str_ieq(ext, "scss") ||
                str_ieq(ext, "less")) {
                return WSAP_LANG_CSS;
            }
            if (str_ieq(ext, "go")) {
                return WSAP_LANG_GO;
            }
            if (str_ieq(ext, "zig")) {
                return WSAP_LANG_ZIG;
            }
            if (str_ieq(ext, "sql")) {
                return WSAP_LANG_SQL;
            }
            if (str_ieq(ext, "mk") || str_ieq(ext, "mak") ||
                str_ieq(ext, "cmake")) {
                return WSAP_LANG_MAKEFILE;
            }
            if (str_ieq(ext, "diff") || str_ieq(ext, "patch")) {
                return WSAP_LANG_DIFF;
            }
            if (str_ieq(ext, "lua")) {
                return WSAP_LANG_LUA;
            }
            if (str_ieq(ext, "md") || str_ieq(ext, "markdown") ||
                str_ieq(ext, "mdown")) {
                return WSAP_LANG_MARKDOWN;
            }
            if (str_ieq(ext, "scm")) {
                return WSAP_LANG_QUERY;
            }
            if (str_ieq(ext, "vimdoc")) {
                return WSAP_LANG_VIMDOC;
            }
        }
    }
    if (first_line && first_line[0] != '\0') {
        if (first_line[0] == '#' && first_line[1] == '!') {
            const char *p = first_line + 2;
            while (*p == ' ' || *p == '\t') {
                p++;
            }
            char interp[64];
            size_t il = 0;
            while (*p && !isspace((unsigned char)*p) && il + 1 < sizeof(interp)) {
                interp[il++] = *p++;
            }
            interp[il] = '\0';
            const char *name = strrchr(interp, '/');
            name = name ? name + 1 : interp;
            if (str_ieq(name, "env")) {
                while (*p == ' ' || *p == '\t') {
                    p++;
                }
                while (*p == '-') {
                    while (*p && !isspace((unsigned char)*p)) {
                        p++;
                    }
                    while (*p == ' ' || *p == '\t') {
                        p++;
                    }
                }
                il = 0;
                while (*p && !isspace((unsigned char)*p) && il + 1 < sizeof(interp)) {
                    interp[il++] = *p++;
                }
                interp[il] = '\0';
                name = interp;
            }
            if (str_istartswith(name, "python")) {
                return WSAP_LANG_PYTHON;
            }
            if (str_ieq(name, "node") || str_ieq(name, "nodejs") ||
                str_ieq(name, "deno") || str_ieq(name, "bun")) {
                return WSAP_LANG_JS;
            }
            if (str_ieq(name, "sh") || str_ieq(name, "bash") ||
                str_ieq(name, "zsh") || str_ieq(name, "dash") ||
                str_ieq(name, "ksh") || str_ieq(name, "fish")) {
                return WSAP_LANG_SHELL;
            }
            if (str_istartswith(name, "lua")) {
                return WSAP_LANG_LUA;
            }
            if (str_ieq(name, "make")) {
                return WSAP_LANG_MAKEFILE;
            }
        }
        if (strncmp(first_line, "diff --git ", 11) == 0 ||
            strncmp(first_line, "--- ", 4) == 0) {
            return WSAP_LANG_DIFF;
        }
        if (strstr(first_line, "ft=help") != NULL) {
            return WSAP_LANG_VIMDOC;
        }
    }
    return WSAP_LANG_PLAIN;
}

const char *wsap_lang_name(enum wsap_lang lang)
{
    static const char *const names[WSAP_LANG_COUNT] = {
        [WSAP_LANG_PLAIN] = "Plain",
        [WSAP_LANG_C] = "C",
        [WSAP_LANG_CPP] = "C++",
        [WSAP_LANG_RUST] = "Rust",
        [WSAP_LANG_PYTHON] = "Python",
        [WSAP_LANG_JS] = "JavaScript",
        [WSAP_LANG_TS] = "TypeScript",
        [WSAP_LANG_JSON] = "JSON",
        [WSAP_LANG_TOML] = "TOML",
        [WSAP_LANG_YAML] = "YAML",
        [WSAP_LANG_SHELL] = "Shell",
        [WSAP_LANG_HTML] = "HTML",
        [WSAP_LANG_CSS] = "CSS",
        [WSAP_LANG_GO] = "Go",
        [WSAP_LANG_ZIG] = "Zig",
        [WSAP_LANG_SQL] = "SQL",
        [WSAP_LANG_MAKEFILE] = "Makefile",
        [WSAP_LANG_DIFF] = "Diff",
        [WSAP_LANG_LUA] = "Lua",
        [WSAP_LANG_MARKDOWN] = "Markdown",
        [WSAP_LANG_QUERY] = "Query",
        [WSAP_LANG_VIMDOC] = "Vimdoc",
    };
    if ((int)lang < 0 || lang >= WSAP_LANG_COUNT) {
        return "Plain";
    }
    return names[lang];
}

const char *wsap_lang_comment_line(enum wsap_lang lang)
{
    switch (lang) {
    case WSAP_LANG_C:
    case WSAP_LANG_CPP:
    case WSAP_LANG_RUST:
    case WSAP_LANG_JS:
    case WSAP_LANG_TS:
    case WSAP_LANG_GO:
    case WSAP_LANG_ZIG:
        return "//";
    case WSAP_LANG_PYTHON:
    case WSAP_LANG_TOML:
    case WSAP_LANG_YAML:
    case WSAP_LANG_SHELL:
    case WSAP_LANG_MAKEFILE:
        return "#";
    case WSAP_LANG_SQL:
    case WSAP_LANG_LUA:
        return "--";
    case WSAP_LANG_QUERY:
        return ";";
    default:
        return NULL;
    }
}

bool wsap_lang_comment_block(enum wsap_lang lang, const char **open,
                             const char **close)
{
    const char *o = NULL;
    const char *c = NULL;
    switch (lang) {
    case WSAP_LANG_C:
    case WSAP_LANG_CPP:
    case WSAP_LANG_RUST:
    case WSAP_LANG_JS:
    case WSAP_LANG_TS:
    case WSAP_LANG_CSS:
    case WSAP_LANG_GO:
    case WSAP_LANG_SQL:
        o = "/*";
        c = "*/";
        break;
    case WSAP_LANG_HTML:
        o = "<!--";
        c = "-->";
        break;
    case WSAP_LANG_LUA:
        o = "--[[";
        c = "]]";
        break;
    case WSAP_LANG_PYTHON:
        o = "\"\"\"";
        c = "\"\"\"";
        break;
    default:
        break;
    }
    if (open) {
        *open = o;
    }
    if (close) {
        *close = c;
    }
    return o != NULL;
}

/* --- Keyword and type tables --- */

static bool word_in_list(const char *word, size_t len, const char *const *list,
                         bool case_insensitive)
{
    for (size_t i = 0; list[i] != NULL; i++) {
        const char *k = list[i];
        size_t kl = strlen(k);
        if (kl != len) {
            continue;
        }
        if (!case_insensitive) {
            if (memcmp(word, k, len) == 0) {
                return true;
            }
        } else {
            bool eq = true;
            for (size_t j = 0; j < len; j++) {
                if (tolower((unsigned char)word[j]) !=
                    tolower((unsigned char)k[j])) {
                    eq = false;
                    break;
                }
            }
            if (eq) {
                return true;
            }
        }
    }
    return false;
}

static const char *const KW_C[] = {
    "auto", "break", "case", "const", "constexpr", "continue", "default", "do",
    "else", "enum", "extern", "for", "goto", "if", "inline", "register",
    "restrict", "return", "sizeof", "static", "static_assert", "struct",
    "switch", "typedef", "typeof", "union", "volatile", "while", "_Alignas",
    "_Alignof", "_Atomic", "_Generic", "_Noreturn", "_Static_assert",
    "alignas", "alignof", NULL
};

static const char *const TY_C[] = {
    "bool", "char", "double", "float", "int", "long", "short", "signed",
    "unsigned", "void", "size_t", "ssize_t", "ptrdiff_t", "int8_t", "int16_t",
    "int32_t", "int64_t", "uint8_t", "uint16_t", "uint32_t", "uint64_t",
    "uintptr_t", "intptr_t", "FILE", "wchar_t", NULL
};

static const char *const KW_CPP[] = {
    "alignas", "alignof", "auto", "break", "case", "catch", "class", "const",
    "consteval", "constexpr", "constinit", "continue", "co_await", "co_return",
    "co_yield", "decltype", "default", "delete", "do", "else", "enum",
    "explicit", "export", "extern", "final", "for", "friend", "goto", "if",
    "inline", "mutable", "namespace", "new", "noexcept", "operator", "override",
    "private", "protected", "public", "return", "sizeof", "static",
    "static_assert", "static_cast", "dynamic_cast", "const_cast",
    "reinterpret_cast", "struct", "switch", "template", "this", "throw", "try",
    "typedef", "typename", "union", "using", "virtual", "volatile", "while",
    NULL
};

static const char *const KW_RUST[] = {
    "as", "async", "await", "break", "const", "continue", "crate", "dyn",
    "else", "enum", "extern", "fn", "for", "if", "impl", "in", "let", "loop",
    "match", "mod", "move", "mut", "pub", "ref", "return", "self", "Self",
    "static", "struct", "super", "trait", "type", "unsafe", "use", "where",
    "while", NULL
};

static const char *const TY_RUST[] = {
    "bool", "char", "str", "i8", "i16", "i32", "i64", "i128", "isize", "u8",
    "u16", "u32", "u64", "u128", "usize", "f32", "f64", "String", "Vec",
    "Option", "Result", "Box", "Rc", "Arc", "Some", "None", "Ok", "Err", NULL
};

static const char *const KW_PYTHON[] = {
    "and", "as", "assert", "async", "await", "break", "class", "continue",
    "def", "del", "elif", "else", "except", "finally", "for", "from", "global",
    "if", "import", "in", "is", "lambda", "match", "case", "nonlocal", "not",
    "or", "pass", "raise", "return", "try", "while", "with", "yield", NULL
};

static const char *const TY_PYTHON[] = {
    "int", "float", "str", "bool", "list", "dict", "set", "tuple", "bytes",
    "object", "type", "Any", "Optional", "Union", "List", "Dict", "Tuple",
    NULL
};

static const char *const KW_JS[] = {
    "async", "await", "break", "case", "catch", "class", "const", "continue",
    "debugger", "default", "delete", "do", "else", "export", "extends",
    "finally", "for", "from", "function", "get", "if", "import", "in",
    "instanceof", "let", "new", "of", "return", "set", "static", "super",
    "switch", "this", "throw", "try", "typeof", "var", "void", "while", "with",
    "yield", NULL
};

static const char *const KW_TS[] = {
    "abstract", "as", "async", "await", "break", "case", "catch", "class",
    "const", "continue", "declare", "default", "delete", "do", "else", "enum",
    "export", "extends", "finally", "for", "from", "function", "get", "if",
    "implements", "import", "in", "infer", "instanceof", "interface", "is",
    "keyof", "let", "module", "namespace", "new", "of", "private", "protected",
    "public", "readonly", "return", "satisfies", "set", "static", "super",
    "switch", "this", "throw", "try", "type", "typeof", "var", "void", "while",
    "yield", NULL
};

static const char *const TY_TS[] = {
    "any", "bigint", "boolean", "never", "number", "object", "string",
    "symbol", "unknown", "void", "Array", "Map", "Set", "Promise", "Record",
    NULL
};

static const char *const KW_GO[] = {
    "break", "case", "chan", "const", "continue", "default", "defer", "else",
    "fallthrough", "for", "func", "go", "goto", "if", "import", "interface",
    "map", "package", "range", "return", "select", "struct", "switch", "type",
    "var", NULL
};

static const char *const TY_GO[] = {
    "bool", "byte", "complex64", "complex128", "error", "float32", "float64",
    "int", "int8", "int16", "int32", "int64", "rune", "string", "uint",
    "uint8", "uint16", "uint32", "uint64", "uintptr", "any", NULL
};

static const char *const KW_ZIG[] = {
    "addrspace", "align", "allowzero", "and", "anyframe", "anytype", "asm",
    "async", "await", "break", "callconv", "catch", "comptime", "const",
    "continue", "defer", "else", "enum", "errdefer", "error", "export",
    "extern", "fn", "for", "if", "inline", "linksection", "noalias",
    "noinline", "nosuspend", "opaque", "or", "orelse", "packed", "pub",
    "resume", "return", "struct", "suspend", "switch", "test", "threadlocal",
    "try", "union", "unreachable", "usingnamespace", "var", "volatile", "while",
    NULL
};

static const char *const TY_ZIG[] = {
    "bool", "void", "noreturn", "type", "anyerror", "comptime_int",
    "comptime_float", "i8", "i16", "i32", "i64", "i128", "isize", "u8", "u16",
    "u32", "u64", "u128", "usize", "f16", "f32", "f64", "f80", "f128", NULL
};

static const char *const KW_SQL[] = {
    "select", "from", "where", "insert", "into", "values", "update", "set",
    "delete", "create", "drop", "alter", "table", "view", "index", "primary",
    "key", "foreign", "references", "unique", "not", "null", "default", "and",
    "or", "join", "inner", "left", "right", "full", "outer", "on", "group",
    "by", "having", "order", "asc", "desc", "limit", "offset", "as", "distinct",
    "union", "all", "exists", "in", "like", "between", "case", "when", "then",
    "else", "end", "begin", "commit", "rollback", "transaction", "function",
    "procedure", "returns", "trigger", "with", "if", NULL
};

static const char *const TY_SQL[] = {
    "int", "integer", "bigint", "smallint", "text", "varchar", "char", "blob",
    "boolean", "bool", "real", "float", "double", "numeric", "decimal", "date",
    "time", "timestamp", "uuid", "json", "jsonb", NULL
};

static const char *const KW_SHELL[] = {
    "if", "then", "elif", "else", "fi", "for", "in", "while", "until", "do",
    "done", "case", "esac", "function", "select", "return", "exit", "export",
    "local", "readonly", "unset", "source", "break", "continue", "shift",
    "eval", "exec", "trap", NULL
};

static const char *const KW_LUA[] = {
    "and", "break", "do", "else", "elseif", "end", "for", "function", "goto",
    "if", "in", "local", "not", "or", "repeat", "return", "then", "until",
    "while", NULL
};

static const char *const CONST_COMMON[] = {
    "true", "false", "null", "NULL", "nullptr", "None", "True", "False",
    "nil", "undefined", "NaN", "Infinity", NULL
};

static bool is_ident_start(char c)
{
    return isalpha((unsigned char)c) || c == '_';
}

static bool is_ident_cont(char c)
{
    return isalnum((unsigned char)c) || c == '_';
}

static bool is_all_caps_ident(const char *s, size_t len)
{
    if (len < 2) {
        return false;
    }
    bool has_alpha = false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        if (isalpha(c)) {
            if (!isupper(c)) {
                return false;
            }
            has_alpha = true;
        } else if (!isdigit(c) && c != '_') {
            return false;
        }
    }
    return has_alpha;
}

static uint8_t classify_ident(enum wsap_lang lang, const char *s, size_t len,
                              char next_nonspace)
{
    if (word_in_list(s, len, CONST_COMMON, false)) {
        return WSAP_TOK_CONSTANT;
    }
    switch (lang) {
    case WSAP_LANG_C:
        if (word_in_list(s, len, KW_C, false)) return WSAP_TOK_KEYWORD;
        if (word_in_list(s, len, TY_C, false)) return WSAP_TOK_TYPE;
        break;
    case WSAP_LANG_CPP:
        if (word_in_list(s, len, KW_CPP, false)) return WSAP_TOK_KEYWORD;
        if (word_in_list(s, len, TY_C, false)) return WSAP_TOK_TYPE;
        break;
    case WSAP_LANG_RUST:
        if (word_in_list(s, len, KW_RUST, false)) return WSAP_TOK_KEYWORD;
        if (word_in_list(s, len, TY_RUST, false)) return WSAP_TOK_TYPE;
        break;
    case WSAP_LANG_PYTHON:
        if (word_in_list(s, len, KW_PYTHON, false)) return WSAP_TOK_KEYWORD;
        if (word_in_list(s, len, TY_PYTHON, false)) return WSAP_TOK_TYPE;
        break;
    case WSAP_LANG_JS:
        if (word_in_list(s, len, KW_JS, false)) return WSAP_TOK_KEYWORD;
        break;
    case WSAP_LANG_TS:
        if (word_in_list(s, len, KW_TS, false)) return WSAP_TOK_KEYWORD;
        if (word_in_list(s, len, TY_TS, false)) return WSAP_TOK_TYPE;
        break;
    case WSAP_LANG_GO:
        if (word_in_list(s, len, KW_GO, false)) return WSAP_TOK_KEYWORD;
        if (word_in_list(s, len, TY_GO, false)) return WSAP_TOK_TYPE;
        break;
    case WSAP_LANG_ZIG:
        if (word_in_list(s, len, KW_ZIG, false)) return WSAP_TOK_KEYWORD;
        if (word_in_list(s, len, TY_ZIG, false)) return WSAP_TOK_TYPE;
        break;
    case WSAP_LANG_SQL:
        if (word_in_list(s, len, KW_SQL, true)) return WSAP_TOK_KEYWORD;
        if (word_in_list(s, len, TY_SQL, true)) return WSAP_TOK_TYPE;
        break;
    case WSAP_LANG_SHELL:
        if (word_in_list(s, len, KW_SHELL, false)) return WSAP_TOK_KEYWORD;
        break;
    case WSAP_LANG_LUA:
        if (word_in_list(s, len, KW_LUA, false)) return WSAP_TOK_KEYWORD;
        break;
    default:
        break;
    }
    if (next_nonspace == '(') {
        return WSAP_TOK_FUNCTION;
    }
    if (is_all_caps_ident(s, len)) {
        return WSAP_TOK_CONSTANT;
    }
    if (lang == WSAP_LANG_RUST || lang == WSAP_LANG_GO ||
        lang == WSAP_LANG_TS || lang == WSAP_LANG_CPP ||
        lang == WSAP_LANG_PYTHON) {
        if (len >= 2 && isupper((unsigned char)s[0])) {
            return WSAP_TOK_TYPE;
        }
    }
    return WSAP_TOK_DEFAULT;
}

/* --- Multi-line lexer state encoding --- */

enum lex_mode {
    LEX_NORMAL = 0,
    LEX_BLOCK_CMT = 1,
    LEX_TRIPLE_DQ = 2,
    LEX_TRIPLE_SQ = 3,
    LEX_BACKTICK = 4,
    LEX_HTML_CMT = 5,
    LEX_LUA_LONG_STR = 6,
    LEX_LUA_LONG_CMT = 7,
};

static uint8_t make_state(enum lex_mode mode, uint8_t depth)
{
    if (depth > 15) {
        depth = 15;
    }
    return (uint8_t)((depth << 4) | (uint8_t)(mode & 0x0Fu));
}

static enum lex_mode state_mode(uint8_t s)
{
    return (enum lex_mode)(s & 0x0Fu);
}

static uint8_t state_depth(uint8_t s)
{
    return (uint8_t)(s >> 4);
}

static bool lang_has_c_comments(enum wsap_lang lang)
{
    return lang == WSAP_LANG_C || lang == WSAP_LANG_CPP ||
           lang == WSAP_LANG_RUST || lang == WSAP_LANG_JS ||
           lang == WSAP_LANG_TS || lang == WSAP_LANG_GO ||
           lang == WSAP_LANG_CSS || lang == WSAP_LANG_SQL;
}

static bool lang_has_slash_slash(enum wsap_lang lang)
{
    return lang == WSAP_LANG_C || lang == WSAP_LANG_CPP ||
           lang == WSAP_LANG_RUST || lang == WSAP_LANG_JS ||
           lang == WSAP_LANG_TS || lang == WSAP_LANG_GO ||
           lang == WSAP_LANG_ZIG;
}

static bool lang_has_hash_comment(enum wsap_lang lang)
{
    return lang == WSAP_LANG_PYTHON || lang == WSAP_LANG_TOML ||
           lang == WSAP_LANG_YAML || lang == WSAP_LANG_SHELL ||
           lang == WSAP_LANG_MAKEFILE;
}

static uint8_t lex_line_impl(enum wsap_lang lang, const char *line,
                             uint32_t len, uint8_t entry_state,
                             struct wsap_tok *out, size_t max_out,
                             size_t *out_count)
{
    size_t count = 0;
    uint32_t i = 0;
    enum lex_mode mode = state_mode(entry_state);
    uint8_t depth = state_depth(entry_state);

    if (lang == WSAP_LANG_PLAIN) {
        if (out_count) *out_count = 0;
        return LEX_NORMAL;
    }

    if (lang == WSAP_LANG_DIFF) {
        uint8_t k = WSAP_TOK_DEFAULT;
        if (len > 0) {
            if (strncmp(line, "diff ", 5) == 0 ||
                strncmp(line, "index ", 6) == 0 ||
                strncmp(line, "---", 3) == 0 ||
                strncmp(line, "+++", 3) == 0) {
                k = WSAP_TOK_HEADING;
            } else if (strncmp(line, "@@", 2) == 0) {
                k = WSAP_TOK_PREPROC;
            } else if (line[0] == '+') {
                k = WSAP_TOK_STRING;
            } else if (line[0] == '-') {
                k = WSAP_TOK_ERROR;
            }
        }
        if (k != WSAP_TOK_DEFAULT) {
            emit_tok(out, max_out, &count, 0, len, k);
        }
        if (out_count) *out_count = count;
        return LEX_NORMAL;
    }

    if (lang == WSAP_LANG_MARKDOWN && mode == LEX_NORMAL) {
        uint32_t p = 0;
        while (p < len && (line[p] == ' ' || line[p] == '\t')) p++;
        if (p < len && line[p] == '#') {
            emit_tok(out, max_out, &count, p, len - p, WSAP_TOK_HEADING);
            if (out_count) *out_count = count;
            return LEX_NORMAL;
        }
        if (p + 2 < len && line[p] == '`' && line[p + 1] == '`' &&
            line[p + 2] == '`') {
            emit_tok(out, max_out, &count, p, len - p, WSAP_TOK_PREPROC);
            if (out_count) *out_count = count;
            return LEX_NORMAL;
        }
        if (p < len && line[p] == '>') {
            emit_tok(out, max_out, &count, p, len - p, WSAP_TOK_COMMENT);
            if (out_count) *out_count = count;
            return LEX_NORMAL;
        }
        while (i < len) {
            if (line[i] == '`') {
                uint32_t s = i++;
                while (i < len && line[i] != '`') i++;
                if (i < len) i++;
                emit_tok(out, max_out, &count, s, i - s, WSAP_TOK_STRING);
            } else if (line[i] == '[') {
                uint32_t s = i++;
                while (i < len && line[i] != ']') i++;
                if (i + 1 < len && line[i] == ']' && line[i + 1] == '(') {
                    i += 2;
                    while (i < len && line[i] != ')') i++;
                    if (i < len) i++;
                    emit_tok(out, max_out, &count, s, i - s, WSAP_TOK_LINK);
                }
            } else if (line[i] == '*' || line[i] == '_') {
                char mark = line[i];
                uint32_t s = i++;
                bool dbl = (i < len && line[i] == mark);
                if (dbl) i++;
                while (i < len && line[i] != mark) i++;
                if (i < len) {
                    i++;
                    if (dbl && i < len && line[i] == mark) i++;
                    emit_tok(out, max_out, &count, s, i - s, WSAP_TOK_EMPHASIS);
                }
            } else {
                i++;
            }
        }
        if (out_count) *out_count = count;
        return LEX_NORMAL;
    }

    if (lang == WSAP_LANG_VIMDOC && mode == LEX_NORMAL) {
        if (len >= 3 && (line[0] == '=' || line[0] == '-')) {
            emit_tok(out, max_out, &count, 0, len, WSAP_TOK_HEADING);
            if (out_count) *out_count = count;
            return LEX_NORMAL;
        }
        while (i < len) {
            if (line[i] == '*' || line[i] == '|') {
                char mark = line[i];
                uint32_t s = i++;
                while (i < len && line[i] != mark) i++;
                if (i < len) {
                    i++;
                    emit_tok(out, max_out, &count, s, i - s,
                             mark == '*' ? WSAP_TOK_TAG : WSAP_TOK_LINK);
                }
            } else if (line[i] == '`') {
                uint32_t s = i++;
                while (i < len && line[i] != '`') i++;
                if (i < len) i++;
                emit_tok(out, max_out, &count, s, i - s, WSAP_TOK_STRING);
            } else {
                i++;
            }
        }
        if (out_count) *out_count = count;
        return LEX_NORMAL;
    }

    /* Continue active multi-line constructs from the previous line. */
    if (mode != LEX_NORMAL) {
        uint32_t s = 0;
        if (mode == LEX_BLOCK_CMT) {
            bool nested = (lang == WSAP_LANG_RUST);
            while (i < len) {
                if (nested && i + 1 < len && line[i] == '/' &&
                    line[i + 1] == '*') {
                    depth++;
                    i += 2;
                } else if (i + 1 < len && line[i] == '*' &&
                           line[i + 1] == '/') {
                    i += 2;
                    if (depth <= 1) {
                        mode = LEX_NORMAL;
                        depth = 0;
                        break;
                    }
                    depth--;
                } else {
                    i++;
                }
            }
            emit_tok(out, max_out, &count, s, i - s, WSAP_TOK_COMMENT);
        } else if (mode == LEX_TRIPLE_DQ || mode == LEX_TRIPLE_SQ) {
            char q = (mode == LEX_TRIPLE_DQ) ? '"' : '\'';
            while (i < len) {
                if (line[i] == '\\' && i + 1 < len) {
                    i += 2;
                } else if (i + 2 < len && line[i] == q && line[i + 1] == q &&
                           line[i + 2] == q) {
                    i += 3;
                    mode = LEX_NORMAL;
                    break;
                } else {
                    i++;
                }
            }
            emit_tok(out, max_out, &count, s, i - s, WSAP_TOK_STRING);
        } else if (mode == LEX_BACKTICK) {
            while (i < len) {
                if (line[i] == '\\' && i + 1 < len) {
                    i += 2;
                } else if (line[i] == '`') {
                    i++;
                    mode = LEX_NORMAL;
                    break;
                } else {
                    i++;
                }
            }
            emit_tok(out, max_out, &count, s, i - s, WSAP_TOK_STRING);
        } else if (mode == LEX_HTML_CMT) {
            while (i < len) {
                if (i + 2 < len && line[i] == '-' && line[i + 1] == '-' &&
                    line[i + 2] == '>') {
                    i += 3;
                    mode = LEX_NORMAL;
                    break;
                }
                i++;
            }
            emit_tok(out, max_out, &count, s, i - s, WSAP_TOK_COMMENT);
        } else if (mode == LEX_LUA_LONG_CMT || mode == LEX_LUA_LONG_STR) {
            uint8_t k = (mode == LEX_LUA_LONG_CMT) ? WSAP_TOK_COMMENT
                                                   : WSAP_TOK_STRING;
            while (i < len) {
                if (i + 1 < len && line[i] == ']' && line[i + 1] == ']') {
                    i += 2;
                    mode = LEX_NORMAL;
                    break;
                }
                i++;
            }
            emit_tok(out, max_out, &count, s, i - s, k);
        }
    }

    bool line_first_nb = (i == 0);
    bool after_py_class = false;
    while (i < len) {
        char c = line[i];
        char n1 = (i + 1 < len) ? line[i + 1] : '\0';
        char n2 = (i + 2 < len) ? line[i + 2] : '\0';

        if (c == ' ' || c == '\t' || c == '\r') {
            i++;
            continue;
        }
        bool prev_py_class = after_py_class;
        after_py_class = false;

        /* Preprocessor lines for C/C++ and attributes for Rust/Python/TS. */
        if (line_first_nb && c == '#' &&
            (lang == WSAP_LANG_C || lang == WSAP_LANG_CPP)) {
            uint32_t s = i++;
            while (i < len && (line[i] == ' ' || line[i] == '\t')) i++;
            while (i < len && is_ident_cont(line[i])) i++;
            emit_tok(out, max_out, &count, s, i - s, WSAP_TOK_PREPROC);
            line_first_nb = false;
            continue;
        }
        if (c == '#' && lang == WSAP_LANG_RUST && (n1 == '[' || n1 == '!')) {
            uint32_t s = i++;
            while (i < len && line[i] != ']') i++;
            if (i < len) i++;
            emit_tok(out, max_out, &count, s, i - s, WSAP_TOK_ATTRIBUTE);
            line_first_nb = false;
            continue;
        }
        if (c == '@' && (lang == WSAP_LANG_PYTHON || lang == WSAP_LANG_JS ||
                         lang == WSAP_LANG_TS || lang == WSAP_LANG_QUERY)) {
            uint32_t s = i++;
            while (i < len && (is_ident_cont(line[i]) || line[i] == '.')) i++;
            emit_tok(out, max_out, &count, s, i - s,
                     lang == WSAP_LANG_QUERY ? WSAP_TOK_VARIABLE
                                             : WSAP_TOK_ATTRIBUTE);
            line_first_nb = false;
            continue;
        }

        /* TOML section header. */
        if (line_first_nb && lang == WSAP_LANG_TOML && c == '[') {
            uint32_t s = i++;
            while (i < len && line[i] != ']') i++;
            if (i < len) i++;
            emit_tok(out, max_out, &count, s, i - s, WSAP_TOK_HEADING);
            line_first_nb = false;
            continue;
        }

        /* Line and block comments. */
        if (lang_has_slash_slash(lang) && c == '/' && n1 == '/') {
            emit_tok(out, max_out, &count, i, len - i, WSAP_TOK_COMMENT);
            break;
        }
        if (lang_has_c_comments(lang) && c == '/' && n1 == '*') {
            uint32_t s = i;
            i += 2;
            depth = 1;
            bool nested = (lang == WSAP_LANG_RUST);
            mode = LEX_BLOCK_CMT;
            while (i < len) {
                if (nested && i + 1 < len && line[i] == '/' &&
                    line[i + 1] == '*') {
                    depth++;
                    i += 2;
                } else if (i + 1 < len && line[i] == '*' &&
                           line[i + 1] == '/') {
                    i += 2;
                    if (depth <= 1) {
                        mode = LEX_NORMAL;
                        depth = 0;
                        break;
                    }
                    depth--;
                } else {
                    i++;
                }
            }
            emit_tok(out, max_out, &count, s, i - s, WSAP_TOK_COMMENT);
            line_first_nb = false;
            continue;
        }
        if (lang_has_hash_comment(lang) && c == '#') {
            emit_tok(out, max_out, &count, i, len - i, WSAP_TOK_COMMENT);
            break;
        }
        if (lang == WSAP_LANG_QUERY && c == ';') {
            emit_tok(out, max_out, &count, i, len - i, WSAP_TOK_COMMENT);
            break;
        }
        if (lang == WSAP_LANG_LUA && c == '-' && n1 == '-') {
            uint32_t s = i;
            if (i + 3 < len && line[i + 2] == '[' && line[i + 3] == '[') {
                i += 4;
                mode = LEX_LUA_LONG_CMT;
                while (i < len) {
                    if (i + 1 < len && line[i] == ']' && line[i + 1] == ']') {
                        i += 2;
                        mode = LEX_NORMAL;
                        break;
                    }
                    i++;
                }
                emit_tok(out, max_out, &count, s, i - s, WSAP_TOK_COMMENT);
                line_first_nb = false;
                continue;
            }
            emit_tok(out, max_out, &count, s, len - s, WSAP_TOK_COMMENT);
            break;
        }
        if (lang == WSAP_LANG_SQL && c == '-' && n1 == '-') {
            emit_tok(out, max_out, &count, i, len - i, WSAP_TOK_COMMENT);
            break;
        }
        if (lang == WSAP_LANG_HTML && c == '<' && n1 == '!' && n2 == '-' &&
            i + 3 < len && line[i + 3] == '-') {
            uint32_t s = i;
            i += 4;
            mode = LEX_HTML_CMT;
            while (i < len) {
                if (i + 2 < len && line[i] == '-' && line[i + 1] == '-' &&
                    line[i + 2] == '>') {
                    i += 3;
                    mode = LEX_NORMAL;
                    break;
                }
                i++;
            }
            emit_tok(out, max_out, &count, s, i - s, WSAP_TOK_COMMENT);
            line_first_nb = false;
            continue;
        }
        if (lang == WSAP_LANG_HTML && c == '<') {
            uint32_t s = i++;
            if (i < len && line[i] == '/') i++;
            while (i < len && (is_ident_cont(line[i]) || line[i] == '-' ||
                               line[i] == ':')) {
                i++;
            }
            emit_tok(out, max_out, &count, s, i - s, WSAP_TOK_TAG);
            line_first_nb = false;
            continue;
        }
        if (lang == WSAP_LANG_HTML && c == '>') {
            emit_tok(out, max_out, &count, i, 1, WSAP_TOK_TAG);
            i++;
            line_first_nb = false;
            continue;
        }

        /* Python triple-quoted strings. */
        if (lang == WSAP_LANG_PYTHON && (c == '"' || c == '\'') &&
            n1 == c && n2 == c) {
            uint32_t s = i;
            i += 3;
            mode = (c == '"') ? LEX_TRIPLE_DQ : LEX_TRIPLE_SQ;
            while (i < len) {
                if (line[i] == '\\' && i + 1 < len) {
                    i += 2;
                } else if (i + 2 < len && line[i] == c && line[i + 1] == c &&
                           line[i + 2] == c) {
                    i += 3;
                    mode = LEX_NORMAL;
                    break;
                } else {
                    i++;
                }
            }
            emit_tok(out, max_out, &count, s, i - s, WSAP_TOK_STRING);
            line_first_nb = false;
            continue;
        }

        /* Lua long strings. */
        if (lang == WSAP_LANG_LUA && c == '[' && n1 == '[') {
            uint32_t s = i;
            i += 2;
            mode = LEX_LUA_LONG_STR;
            while (i < len) {
                if (i + 1 < len && line[i] == ']' && line[i + 1] == ']') {
                    i += 2;
                    mode = LEX_NORMAL;
                    break;
                }
                i++;
            }
            emit_tok(out, max_out, &count, s, i - s, WSAP_TOK_STRING);
            line_first_nb = false;
            continue;
        }

        /* Backtick template strings for JS/TS/Go. */
        if (c == '`' && (lang == WSAP_LANG_JS || lang == WSAP_LANG_TS ||
                         lang == WSAP_LANG_GO)) {
            uint32_t s = i++;
            mode = LEX_BACKTICK;
            while (i < len) {
                if (line[i] == '\\' && i + 1 < len) {
                    i += 2;
                } else if (line[i] == '`') {
                    i++;
                    mode = LEX_NORMAL;
                    break;
                } else {
                    i++;
                }
            }
            emit_tok(out, max_out, &count, s, i - s, WSAP_TOK_STRING);
            line_first_nb = false;
            continue;
        }

        /* C #include <header.h> angle-bracket strings. */
        if ((lang == WSAP_LANG_C || lang == WSAP_LANG_CPP) && c == '<' &&
            count > 0 && out[count - 1].kind == WSAP_TOK_PREPROC) {
            uint32_t s = i++;
            while (i < len && line[i] != '>') i++;
            if (i < len) i++;
            emit_tok(out, max_out, &count, s, i - s, WSAP_TOK_STRING);
            line_first_nb = false;
            continue;
        }

        /* Quoted strings and char literals (Rust lifetimes skip lone `'a`). */
        if (c == '"' || (c == '\'' && lang != WSAP_LANG_RUST)) {
            uint32_t s = i++;
            while (i < len) {
                if (line[i] == '\\' && i + 1 < len) {
                    i += 2;
                } else if (line[i] == c) {
                    i++;
                    break;
                } else {
                    i++;
                }
            }
            uint8_t k = WSAP_TOK_STRING;
            if (lang == WSAP_LANG_JSON && c == '"') {
                uint32_t look = i;
                while (look < len && (line[look] == ' ' || line[look] == '\t')) {
                    look++;
                }
                if (look < len && line[look] == ':') {
                    k = WSAP_TOK_PROPERTY;
                }
            }
            emit_tok(out, max_out, &count, s, i - s, k);
            line_first_nb = false;
            continue;
        }
        if (lang == WSAP_LANG_RUST && c == '\'') {
            uint32_t s = i++;
            if (i < len && line[i] == '\\' && i + 2 < len && line[i + 2] == '\'') {
                i += 3;
                emit_tok(out, max_out, &count, s, i - s, WSAP_TOK_STRING);
                line_first_nb = false;
                continue;
            }
            if (i + 1 < len && line[i + 1] == '\'') {
                i += 2;
                emit_tok(out, max_out, &count, s, i - s, WSAP_TOK_STRING);
                line_first_nb = false;
                continue;
            }
            while (i < len && is_ident_cont(line[i])) i++;
            emit_tok(out, max_out, &count, s, i - s, WSAP_TOK_TYPE);
            line_first_nb = false;
            continue;
        }

        /* Shell variables. */
        if ((lang == WSAP_LANG_SHELL || lang == WSAP_LANG_MAKEFILE) &&
            c == '$') {
            uint32_t s = i++;
            if (i < len && (line[i] == '{' || line[i] == '(')) {
                char close = line[i] == '{' ? '}' : ')';
                i++;
                while (i < len && line[i] != close) i++;
                if (i < len) i++;
            } else {
                while (i < len && is_ident_cont(line[i])) i++;
            }
            emit_tok(out, max_out, &count, s, i - s, WSAP_TOK_VARIABLE);
            line_first_nb = false;
            continue;
        }

        /* CSS hex colors. */
        if (lang == WSAP_LANG_CSS && c == '#' && isxdigit((unsigned char)n1)) {
            uint32_t s = i++;
            while (i < len && isxdigit((unsigned char)line[i])) i++;
            emit_tok(out, max_out, &count, s, i - s, WSAP_TOK_CONSTANT);
            line_first_nb = false;
            continue;
        }

        /* Numbers. */
        if (isdigit((unsigned char)c) ||
            (c == '.' && isdigit((unsigned char)n1))) {
            uint32_t s = i;
            if (c == '0' && (n1 == 'x' || n1 == 'X' || n1 == 'b' || n1 == 'B' ||
                             n1 == 'o' || n1 == 'O')) {
                i += 2;
                while (i < len && (isxdigit((unsigned char)line[i]) ||
                                   line[i] == '_')) {
                    i++;
                }
            } else {
                while (i < len && (isdigit((unsigned char)line[i]) ||
                                   line[i] == '.' || line[i] == '_')) {
                    i++;
                }
                if (i < len && (line[i] == 'e' || line[i] == 'E')) {
                    i++;
                    if (i < len && (line[i] == '+' || line[i] == '-')) i++;
                    while (i < len && isdigit((unsigned char)line[i])) i++;
                }
            }
            while (i < len && isalnum((unsigned char)line[i])) i++;
            emit_tok(out, max_out, &count, s, i - s, WSAP_TOK_NUMBER);
            line_first_nb = false;
            continue;
        }

        /* Identifiers, keywords, types, properties, and Makefile targets. */
        if (is_ident_start(c)) {
            uint32_t s = i++;
            while (i < len &&
                   (is_ident_cont(line[i]) ||
                    ((lang == WSAP_LANG_CSS || lang == WSAP_LANG_YAML ||
                      lang == WSAP_LANG_TOML) &&
                     line[i] == '-'))) {
                i++;
            }
            uint32_t look = i;
            while (look < len && (line[look] == ' ' || line[look] == '\t')) {
                look++;
            }
            char next_ns = (look < len) ? line[look] : '\0';
            uint8_t k = WSAP_TOK_DEFAULT;
            if (prev_py_class) {
                k = WSAP_TOK_TYPE;
            } else if (line_first_nb && lang == WSAP_LANG_MAKEFILE &&
                       next_ns == ':') {
                k = WSAP_TOK_FUNCTION;
            } else if ((lang == WSAP_LANG_YAML || lang == WSAP_LANG_TOML) &&
                       (next_ns == ':' || next_ns == '=')) {
                k = WSAP_TOK_PROPERTY;
            } else if (lang == WSAP_LANG_CSS && next_ns == ':') {
                k = WSAP_TOK_PROPERTY;
            } else {
                k = classify_ident(lang, line + s, i - s, next_ns);
                if (lang == WSAP_LANG_PYTHON && k == WSAP_TOK_KEYWORD &&
                    i - s == 5 && memcmp(line + s, "class", 5) == 0) {
                    after_py_class = true;
                }
            }
            emit_tok(out, max_out, &count, s, i - s, k);
            line_first_nb = false;
            continue;
        }

        /* Operators and punctuation. */
        if (strchr("()[]{};,.", c) != NULL) {
            emit_tok(out, max_out, &count, i, 1, WSAP_TOK_PUNCTUATION);
        } else if (strchr("+-*/%=<>!&|^~?:", c) != NULL) {
            emit_tok(out, max_out, &count, i, 1, WSAP_TOK_OPERATOR);
        }
        i++;
        line_first_nb = false;
    }

    if (out_count) {
        *out_count = count;
    }
    return make_state(mode, depth);
}

/* --- Line index and fallback folds/symbols --- */

static bool rebuild_line_index(struct wsap_syntax *syn)
{
    syn->line_count = 0;
    if (!grow_buf((void **)&syn->line_starts, &syn->line_cap, 1,
                  sizeof(*syn->line_starts))) {
        return false;
    }
    syn->line_starts[syn->line_count++] = 0;
    for (size_t i = 0; i < syn->len; i++) {
        if (syn->buf[i] == '\n') {
            if (!grow_buf((void **)&syn->line_starts, &syn->line_cap,
                          syn->line_count + 1, sizeof(*syn->line_starts))) {
                return false;
            }
            syn->line_starts[syn->line_count++] = (uint32_t)(i + 1);
        }
    }
    return true;
}

static uint32_t line_length_no_eol(const struct wsap_syntax *syn, size_t idx)
{
    if (idx >= syn->line_count) {
        return 0;
    }
    uint32_t start = syn->line_starts[idx];
    uint32_t end = (idx + 1 < syn->line_count) ? syn->line_starts[idx + 1]
                                               : (uint32_t)syn->len;
    if (end > start && syn->buf[end - 1] == '\n') {
        end--;
    }
    if (end > start && syn->buf[end - 1] == '\r') {
        end--;
    }
    return end - start;
}

static uint32_t byte_to_line(const struct wsap_syntax *syn, uint32_t offset)
{
    if (syn->line_count == 0) {
        return 0;
    }
    size_t lo = 0, hi = syn->line_count;
    while (lo + 1 < hi) {
        size_t mid = lo + (hi - lo) / 2;
        if (syn->line_starts[mid] <= offset) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    return (uint32_t)lo;
}

struct brace_entry {
    uint32_t line;
    uint32_t depth;
    size_t sym_idx;
};

static void extract_lexer_folds_and_symbols(struct wsap_syntax *syn)
{
    struct brace_entry stack[128];
    size_t sp = 0;
    bool in_cmt = false;
    uint32_t cmt_start = 0;

    for (size_t li = 0; li < syn->line_count; li++) {
        uint32_t ls = syn->line_starts[li];
        uint32_t ll = line_length_no_eol(syn, li);
        const char *line = syn->buf + ls;

        uint8_t entry = (li < syn->line_count) ? syn->line_states[li] : LEX_NORMAL;
        bool starts_in_cmt = (state_mode(entry) == LEX_BLOCK_CMT ||
                              state_mode(entry) == LEX_HTML_CMT ||
                              state_mode(entry) == LEX_LUA_LONG_CMT);
        if (starts_in_cmt && !in_cmt) {
            in_cmt = true;
            cmt_start = (li > 0) ? (uint32_t)(li - 1) : 0;
        } else if (!starts_in_cmt && in_cmt) {
            push_fold(syn, cmt_start, (uint32_t)(li - 1), (uint32_t)sp,
                      WSAP_FOLD_COMMENT);
            in_cmt = false;
        }

        if (state_mode(entry) == LEX_NORMAL) {
            uint32_t p = 0;
            while (p < ll && (line[p] == ' ' || line[p] == '\t')) p++;

            /* Extract common symbol declarations. */
            if (syn->lang == WSAP_LANG_MARKDOWN && p < ll && line[p] == '#') {
                uint32_t lvl = 0;
                while (p + lvl < ll && line[p + lvl] == '#') lvl++;
                if (p + lvl < ll && line[p + lvl] == ' ') {
                    push_symbol(syn, line + p + lvl + 1, ll - (p + lvl + 1),
                                WSAP_SYM_HEADING, (uint32_t)li, (uint32_t)li, p,
                                lvl > 0 ? lvl - 1 : 0);
                }
            } else if (syn->lang == WSAP_LANG_TOML && p < ll &&
                       line[p] == '[') {
                uint32_t end = p + 1;
                while (end < ll && line[end] != ']') end++;
                if (end > p + 1) {
                    push_symbol(syn, line + p + 1, end - (p + 1),
                                WSAP_SYM_SECTION, (uint32_t)li, (uint32_t)li, p,
                                0);
                }
            } else if (syn->lang == WSAP_LANG_PYTHON) {
                const char *kw = NULL;
                uint8_t sk = WSAP_SYM_FUNCTION;
                uint32_t q = p;
                if (ll - q >= 6 && strncmp(line + q, "async ", 6) == 0) q += 6;
                if (ll - q >= 4 && strncmp(line + q, "def ", 4) == 0) {
                    kw = line + q + 4;
                    sk = p > 0 ? WSAP_SYM_METHOD : WSAP_SYM_FUNCTION;
                } else if (ll - q >= 6 && strncmp(line + q, "class ", 6) == 0) {
                    kw = line + q + 6;
                    sk = WSAP_SYM_CLASS;
                }
                if (kw) {
                    size_t nl = 0;
                    const char *end = line + ll;
                    while (kw + nl < end && is_ident_cont(kw[nl])) nl++;
                    push_symbol(syn, kw, nl, sk, (uint32_t)li, (uint32_t)li, p,
                                p / 4);
                }
            } else if (syn->lang == WSAP_LANG_RUST || syn->lang == WSAP_LANG_GO ||
                       syn->lang == WSAP_LANG_ZIG || syn->lang == WSAP_LANG_JS ||
                       syn->lang == WSAP_LANG_TS || syn->lang == WSAP_LANG_LUA ||
                       syn->lang == WSAP_LANG_CPP || syn->lang == WSAP_LANG_C) {
                const char *rest = line + p;
                uint32_t rlen = ll - p;
                const char *prefixes[] = {
                    "pub fn ", "fn ", "export function ", "function ", "local function ",
                    "func ", "pub struct ", "struct ", "pub enum ", "enum ",
                    "export class ", "class ", "export interface ", "interface ",
                    "pub trait ", "trait ", "pub mod ", "mod ", "type ", NULL
                };
                uint8_t kinds[] = {
                    WSAP_SYM_FUNCTION, WSAP_SYM_FUNCTION, WSAP_SYM_FUNCTION,
                    WSAP_SYM_FUNCTION, WSAP_SYM_FUNCTION, WSAP_SYM_FUNCTION,
                    WSAP_SYM_STRUCT, WSAP_SYM_STRUCT, WSAP_SYM_ENUM,
                    WSAP_SYM_ENUM, WSAP_SYM_CLASS, WSAP_SYM_CLASS,
                    WSAP_SYM_INTERFACE, WSAP_SYM_INTERFACE, WSAP_SYM_INTERFACE,
                    WSAP_SYM_INTERFACE, WSAP_SYM_MODULE, WSAP_SYM_MODULE,
                    WSAP_SYM_TYPE
                };
                bool matched_prefix = false;
                for (size_t k = 0; prefixes[k] != NULL; k++) {
                    size_t pl = strlen(prefixes[k]);
                    if (rlen > pl && strncmp(rest, prefixes[k], pl) == 0) {
                        const char *ns = rest + pl;
                        size_t nl = 0;
                        while (pl + nl < rlen &&
                               (is_ident_cont(ns[nl]) || ns[nl] == '.' ||
                                ns[nl] == ':')) {
                            nl++;
                        }
                        if (nl > 0) {
                            push_symbol(syn, ns, nl, kinds[k], (uint32_t)li,
                                        (uint32_t)li, p, (uint32_t)sp);
                            matched_prefix = true;
                        }
                        break;
                    }
                }
                if (!matched_prefix &&
                    (syn->lang == WSAP_LANG_C || syn->lang == WSAP_LANG_CPP) &&
                    sp == 0) {
                    /* Heuristic for top-level C/C++ function definitions. */
                    const char *lp = memchr(rest, '(', rlen);
                    const char *lb = memchr(rest, '{', rlen);
                    if (lp && lb && lp > rest && lb > lp &&
                        memchr(rest, ';', (size_t)(lb - rest)) == NULL) {
                        const char *ne = lp;
                        while (ne > rest && isspace((unsigned char)ne[-1])) {
                            ne--;
                        }
                        const char *ns = ne;
                        while (ns > rest &&
                               (is_ident_cont(ns[-1]) || ns[-1] == ':')) {
                            ns--;
                        }
                        size_t nl = (size_t)(ne - ns);
                        if (nl > 0 && ns > rest &&
                            !word_in_list(ns, nl, KW_C, false) &&
                            !word_in_list(ns, nl, KW_CPP, false)) {
                            push_symbol(syn, ns, nl, WSAP_SYM_FUNCTION,
                                        (uint32_t)li, (uint32_t)li, p, 0);
                        }
                    }
                }
            } else if (syn->lang == WSAP_LANG_MAKEFILE && p == 0 && ll > 0 &&
                       is_ident_start(line[0])) {
                uint32_t e = 0;
                while (e < ll && (is_ident_cont(line[e]) || line[e] == '-' ||
                                  line[e] == '.')) {
                    e++;
                }
                if (e < ll && line[e] == ':' &&
                    (e + 1 >= ll || line[e + 1] != '=')) {
                    push_symbol(syn, line, e, WSAP_SYM_FUNCTION, (uint32_t)li,
                                (uint32_t)li, 0, 0);
                }
            } else if (syn->lang == WSAP_LANG_DIFF &&
                       strncmp(line, "@@", 2) == 0) {
                push_symbol(syn, line, ll, WSAP_SYM_SECTION, (uint32_t)li,
                            (uint32_t)li, 0, 0);
            }

            /* Track brace pairs for folding (ignoring strings/comments). */
            char quote = 0;
            for (uint32_t j = 0; j < ll; j++) {
                char c = line[j];
                char n1 = (j + 1 < ll) ? line[j + 1] : '\0';
                if (quote) {
                    if (c == '\\' && j + 1 < ll) j++;
                    else if (c == quote) quote = 0;
                    continue;
                }
                if (lang_has_slash_slash(syn->lang) && c == '/' && n1 == '/') {
                    break;
                }
                if (lang_has_hash_comment(syn->lang) && c == '#') {
                    break;
                }
                if (c == '"' || c == '\'') {
                    quote = c;
                    continue;
                }
                if (c == '{') {
                    if (sp < 128) {
                        size_t sym_idx = SIZE_MAX;
                        if (syn->sym_count > 0 &&
                            syn->symbols[syn->sym_count - 1].start_line ==
                                (uint32_t)li) {
                            sym_idx = syn->sym_count - 1;
                        }
                        stack[sp].line = (uint32_t)li;
                        stack[sp].depth = (uint32_t)sp;
                        stack[sp].sym_idx = sym_idx;
                        sp++;
                    }
                } else if (c == '}' && sp > 0) {
                    sp--;
                    push_fold(syn, stack[sp].line, (uint32_t)li,
                              stack[sp].depth, WSAP_FOLD_BLOCK);
                    if (stack[sp].sym_idx != SIZE_MAX &&
                        stack[sp].sym_idx < syn->sym_count &&
                        syn->symbols[stack[sp].sym_idx].end_line <
                            (uint32_t)li) {
                        syn->symbols[stack[sp].sym_idx].end_line = (uint32_t)li;
                    }
                }
            }
        }
    }

    /* Simple indentation-based folding for Python and YAML. */
    if (syn->lang == WSAP_LANG_PYTHON || syn->lang == WSAP_LANG_YAML) {
        for (size_t li = 0; li < syn->line_count; li++) {
            uint32_t ls = syn->line_starts[li];
            uint32_t ll = line_length_no_eol(syn, li);
            const char *line = syn->buf + ls;
            uint32_t ind = 0;
            while (ind < ll && (line[ind] == ' ' || line[ind] == '\t')) ind++;
            if (ind == ll || line[ind] == '#') {
                continue;
            }
            if (ll > 0 && line[ll - 1] == ':') {
                uint32_t end = (uint32_t)li;
                for (size_t k = li + 1; k < syn->line_count; k++) {
                    uint32_t kl = line_length_no_eol(syn, k);
                    const char *klp = syn->buf + syn->line_starts[k];
                    uint32_t kind = 0;
                    while (kind < kl && (klp[kind] == ' ' || klp[kind] == '\t')) {
                        kind++;
                    }
                    if (kind == kl) {
                        continue;
                    }
                    if (kind > ind) {
                        end = (uint32_t)k;
                    } else {
                        break;
                    }
                }
                if (end > li) {
                    push_fold(syn, (uint32_t)li, end, ind / 4, WSAP_FOLD_BLOCK);
                    for (size_t si = 0; si < syn->sym_count; si++) {
                        if (syn->symbols[si].start_line == (uint32_t)li &&
                            syn->symbols[si].end_line < end) {
                            syn->symbols[si].end_line = end;
                        }
                    }
                }
            }
        }
    }

    /* Keyword block folding for Lua when tree-sitter is unavailable. */
    if (syn->lang == WSAP_LANG_LUA) {
        size_t lsp = 0;
        for (size_t li = 0; li < syn->line_count; li++) {
            uint32_t ll = line_length_no_eol(syn, li);
            const char *line = syn->buf + syn->line_starts[li];
            uint32_t p = 0;
            while (p < ll && (line[p] == ' ' || line[p] == '\t')) p++;
            const char *rest = line + p;
            uint32_t rlen = ll - p;
            bool opens = (rlen >= 9 && strncmp(rest, "function ", 9) == 0) ||
                         (rlen >= 15 && strncmp(rest, "local function ", 15) == 0) ||
                         (rlen >= 3 && strncmp(rest, "if ", 3) == 0) ||
                         (rlen >= 4 && strncmp(rest, "for ", 4) == 0) ||
                         (rlen >= 6 && strncmp(rest, "while ", 6) == 0) ||
                         (rlen >= 2 && strncmp(rest, "do", 2) == 0 &&
                          (rlen == 2 || isspace((unsigned char)rest[2]))) ||
                         (rlen >= 6 && strncmp(rest, "repeat", 6) == 0 &&
                          (rlen == 6 || isspace((unsigned char)rest[6])));
            bool closes = (rlen >= 3 && strncmp(rest, "end", 3) == 0 &&
                           (rlen == 3 || !is_ident_cont(rest[3]))) ||
                          (rlen >= 5 && strncmp(rest, "until", 5) == 0 &&
                           (rlen == 5 || !is_ident_cont(rest[5])));
            if (opens && !closes && lsp < 128) {
                size_t sym_idx = SIZE_MAX;
                if (syn->sym_count > 0 &&
                    syn->symbols[syn->sym_count - 1].start_line == (uint32_t)li) {
                    sym_idx = syn->sym_count - 1;
                }
                stack[lsp].line = (uint32_t)li;
                stack[lsp].depth = (uint32_t)lsp;
                stack[lsp].sym_idx = sym_idx;
                lsp++;
            } else if (closes && !opens && lsp > 0) {
                lsp--;
                push_fold(syn, stack[lsp].line, (uint32_t)li, stack[lsp].depth,
                          WSAP_FOLD_BLOCK);
                if (stack[lsp].sym_idx != SIZE_MAX &&
                    stack[lsp].sym_idx < syn->sym_count &&
                    syn->symbols[stack[lsp].sym_idx].end_line < (uint32_t)li) {
                    syn->symbols[stack[lsp].sym_idx].end_line = (uint32_t)li;
                }
            }
        }
    }
}

/* --- Tree-sitter backend --- */

#ifdef WSAP_HAS_TREE_SITTER
static const TSLanguage *ts_language_for(enum wsap_lang lang)
{
    switch (lang) {
#ifdef WSAP_HAS_TS_C
    case WSAP_LANG_C:
        return tree_sitter_c();
#endif
#ifdef WSAP_HAS_TS_LUA
    case WSAP_LANG_LUA:
        return tree_sitter_lua();
#endif
#ifdef WSAP_HAS_TS_MARKDOWN
    case WSAP_LANG_MARKDOWN:
        return tree_sitter_markdown();
#endif
#ifdef WSAP_HAS_TS_QUERY
    case WSAP_LANG_QUERY:
        return tree_sitter_query();
#endif
#ifdef WSAP_HAS_TS_VIMDOC
    case WSAP_LANG_VIMDOC:
        return tree_sitter_vimdoc();
#endif
    default:
        return NULL;
    }
}

static bool ts_type_is_atomic(enum wsap_lang lang, const char *type, bool named)
{
    if (!named) {
        return true;
    }
    if (strcmp(type, "comment") == 0 ||
        strcmp(type, "line_comment") == 0 ||
        strcmp(type, "block_comment") == 0 ||
        strcmp(type, "string_literal") == 0 ||
        strcmp(type, "char_literal") == 0 ||
        strcmp(type, "system_lib_string") == 0 ||
        strcmp(type, "number_literal") == 0 ||
        strcmp(type, "primitive_type") == 0 ||
        strcmp(type, "type_identifier") == 0 ||
        strcmp(type, "field_identifier") == 0 ||
        strcmp(type, "statement_identifier") == 0 ||
        strcmp(type, "true") == 0 ||
        strcmp(type, "false") == 0 ||
        strcmp(type, "null") == 0 ||
        strcmp(type, "nil") == 0 ||
        strcmp(type, "capture") == 0 ||
        strcmp(type, "escape_sequence") == 0 ||
        strcmp(type, "ERROR") == 0) {
        return true;
    }
    if (lang == WSAP_LANG_LUA &&
        (strcmp(type, "string") == 0 || strcmp(type, "number") == 0)) {
        return true;
    }
    if (lang == WSAP_LANG_MARKDOWN &&
        (strcmp(type, "atx_heading") == 0 ||
         strcmp(type, "setext_heading") == 0 ||
         strcmp(type, "emphasis") == 0 ||
         strcmp(type, "strong_emphasis") == 0 ||
         strcmp(type, "code_span") == 0 ||
         strcmp(type, "uri_autolink") == 0 ||
         strcmp(type, "link") == 0 ||
         strcmp(type, "inline_link") == 0 ||
         strcmp(type, "fenced_code_block_delimiter") == 0 ||
         strcmp(type, "info_string") == 0)) {
        return true;
    }
    if (lang == WSAP_LANG_QUERY &&
        (strcmp(type, "string") == 0 || strcmp(type, "anonymous_node") == 0 ||
         strcmp(type, "predicate_type") == 0)) {
        return true;
    }
    if (lang == WSAP_LANG_VIMDOC &&
        (strcmp(type, "h1") == 0 || strcmp(type, "h2") == 0 ||
         strcmp(type, "h3") == 0 || strcmp(type, "tag") == 0 ||
         strcmp(type, "taglink") == 0 || strcmp(type, "url") == 0 ||
         strcmp(type, "optionlink") == 0 || strcmp(type, "codespan") == 0)) {
        return true;
    }
    return false;
}

static uint8_t ts_classify_node(const struct wsap_syntax *syn, TSNode node,
                                const char *type, bool named)
{
    uint32_t ns = ts_node_start_byte(node);
    uint32_t ne = ts_node_end_byte(node);
    const char *text = (ns < syn->len) ? syn->buf + ns : "";
    size_t tlen = (ne <= syn->len && ne > ns) ? (size_t)(ne - ns) : 0;

    if (strcmp(type, "ERROR") == 0 || ts_node_is_missing(node)) {
        return WSAP_TOK_ERROR;
    }
    if (strcmp(type, "comment") == 0 || strcmp(type, "line_comment") == 0 ||
        strcmp(type, "block_comment") == 0) {
        return WSAP_TOK_COMMENT;
    }
    if (strcmp(type, "string_literal") == 0 ||
        strcmp(type, "char_literal") == 0 ||
        strcmp(type, "system_lib_string") == 0 ||
        strcmp(type, "string") == 0 ||
        strcmp(type, "escape_sequence") == 0 ||
        strcmp(type, "anonymous_node") == 0 ||
        strcmp(type, "code_span") == 0 ||
        strcmp(type, "codespan") == 0) {
        return WSAP_TOK_STRING;
    }
    if (strcmp(type, "number_literal") == 0 || strcmp(type, "number") == 0) {
        return WSAP_TOK_NUMBER;
    }
    if (strcmp(type, "primitive_type") == 0 ||
        strcmp(type, "type_identifier") == 0 ||
        strcmp(type, "sized_type_specifier") == 0) {
        return WSAP_TOK_TYPE;
    }
    if (strcmp(type, "field_identifier") == 0) {
        return WSAP_TOK_FIELD;
    }
    if (strcmp(type, "true") == 0 || strcmp(type, "false") == 0 ||
        strcmp(type, "null") == 0 || strcmp(type, "nil") == 0) {
        return WSAP_TOK_CONSTANT;
    }
    if (strcmp(type, "atx_heading") == 0 ||
        strcmp(type, "setext_heading") == 0 || strcmp(type, "h1") == 0 ||
        strcmp(type, "h2") == 0 || strcmp(type, "h3") == 0) {
        return WSAP_TOK_HEADING;
    }
    if (strcmp(type, "emphasis") == 0 || strcmp(type, "strong_emphasis") == 0) {
        return WSAP_TOK_EMPHASIS;
    }
    if (strcmp(type, "link") == 0 || strcmp(type, "inline_link") == 0 ||
        strcmp(type, "uri_autolink") == 0 || strcmp(type, "taglink") == 0 ||
        strcmp(type, "url") == 0) {
        return WSAP_TOK_LINK;
    }
    if (strcmp(type, "tag") == 0) {
        return WSAP_TOK_TAG;
    }
    if (strcmp(type, "optionlink") == 0) {
        return WSAP_TOK_PROPERTY;
    }
    if (strcmp(type, "capture") == 0) {
        return WSAP_TOK_VARIABLE;
    }
    if (strcmp(type, "fenced_code_block_delimiter") == 0 ||
        strcmp(type, "info_string") == 0) {
        return WSAP_TOK_PREPROC;
    }
    if (strcmp(type, "identifier") == 0) {
        TSNode parent = ts_node_parent(node);
        if (!ts_node_is_null(parent)) {
            const char *pt = ts_node_type(parent);
            if (strcmp(pt, "call_expression") == 0 ||
                strcmp(pt, "function_call") == 0 ||
                strcmp(pt, "function_declarator") == 0 ||
                strcmp(pt, "function_declaration") == 0 ||
                strcmp(pt, "preproc_function_def") == 0) {
                TSNode fn = ts_node_child_by_field_name(parent, "function", 8);
                if (ts_node_is_null(fn)) {
                    fn = ts_node_child_by_field_name(parent, "declarator", 10);
                }
                if (ts_node_is_null(fn)) {
                    fn = ts_node_child_by_field_name(parent, "name", 4);
                }
                if (!ts_node_is_null(fn) && ts_node_eq(fn, node)) {
                    return WSAP_TOK_FUNCTION;
                }
            }
            if (strcmp(pt, "preproc_def") == 0 &&
                ts_node_eq(ts_node_child_by_field_name(parent, "name", 4),
                           node)) {
                return WSAP_TOK_CONSTANT;
            }
            if (syn->lang == WSAP_LANG_QUERY &&
                (strcmp(pt, "named_node") == 0 || strcmp(pt, "predicate") == 0)) {
                return strcmp(pt, "predicate") == 0 ? WSAP_TOK_FUNCTION
                                                    : WSAP_TOK_TAG;
            }
        }
        if (is_all_caps_ident(text, tlen)) {
            return WSAP_TOK_CONSTANT;
        }
        return WSAP_TOK_DEFAULT;
    }
    if (!named && tlen > 0) {
        if (text[0] == '#') {
            return WSAP_TOK_PREPROC;
        }
        if (isalpha((unsigned char)text[0]) || text[0] == '_') {
            return WSAP_TOK_KEYWORD;
        }
        if (strchr("()[]{};,.", text[0]) != NULL && tlen == 1) {
            return WSAP_TOK_PUNCTUATION;
        }
        if (strchr("+-*/%=<>!&|^~?:", text[0]) != NULL) {
            return WSAP_TOK_OPERATOR;
        }
    }
    return WSAP_TOK_DEFAULT;
}

static void ts_emit_line_tokens(const struct wsap_syntax *syn, TSNode node,
                                uint32_t line_start, uint32_t line_end,
                                struct wsap_tok *out, size_t max_out,
                                size_t *count)
{
    if (*count >= max_out || ts_node_is_null(node)) {
        return;
    }
    uint32_t ns = ts_node_start_byte(node);
    uint32_t ne = ts_node_end_byte(node);
    if (ne <= line_start || ns >= line_end) {
        return;
    }
    const char *type = ts_node_type(node);
    bool named = ts_node_is_named(node);
    uint32_t cc = ts_node_child_count(node);
    if (cc == 0 || ts_type_is_atomic(syn->lang, type, named)) {
        uint8_t k = ts_classify_node(syn, node, type, named);
        if (k != WSAP_TOK_DEFAULT) {
            uint32_t cs = ns > line_start ? ns : line_start;
            uint32_t ce = ne < line_end ? ne : line_end;
            emit_tok(out, max_out, count, cs - line_start, ce - cs, k);
        }
        return;
    }
    TSTreeCursor cur = ts_tree_cursor_new(node);
    if (ts_tree_cursor_goto_first_child_for_byte(&cur, line_start) >= 0) {
        do {
            TSNode ch = ts_tree_cursor_current_node(&cur);
            if (ts_node_start_byte(ch) >= line_end) {
                break;
            }
            ts_emit_line_tokens(syn, ch, line_start, line_end, out, max_out,
                                count);
        } while (*count < max_out && ts_tree_cursor_goto_next_sibling(&cur));
    }
    ts_tree_cursor_delete(&cur);
}

static bool ts_is_fold_node(enum wsap_lang lang, const char *type,
                            uint8_t *out_kind)
{
    if (strcmp(type, "comment") == 0 || strcmp(type, "block_comment") == 0) {
        *out_kind = WSAP_FOLD_COMMENT;
        return true;
    }
    if (lang == WSAP_LANG_C) {
        if (strcmp(type, "compound_statement") == 0 ||
            strcmp(type, "field_declaration_list") == 0 ||
            strcmp(type, "enumerator_list") == 0 ||
            strcmp(type, "initializer_list") == 0) {
            *out_kind = WSAP_FOLD_BLOCK;
            return true;
        }
        if (strcmp(type, "preproc_if") == 0 ||
            strcmp(type, "preproc_ifdef") == 0) {
            *out_kind = WSAP_FOLD_PREPROC;
            return true;
        }
    } else if (lang == WSAP_LANG_LUA) {
        if (strcmp(type, "function_declaration") == 0 ||
            strcmp(type, "function_definition") == 0 ||
            strcmp(type, "if_statement") == 0 ||
            strcmp(type, "for_statement") == 0 ||
            strcmp(type, "while_statement") == 0 ||
            strcmp(type, "repeat_statement") == 0 ||
            strcmp(type, "table_constructor") == 0 ||
            strcmp(type, "do_statement") == 0) {
            *out_kind = WSAP_FOLD_BLOCK;
            return true;
        }
    } else if (lang == WSAP_LANG_MARKDOWN) {
        if (strcmp(type, "section") == 0 ||
            strcmp(type, "fenced_code_block") == 0 ||
            strcmp(type, "list") == 0) {
            *out_kind = WSAP_FOLD_REGION;
            return true;
        }
    } else if (lang == WSAP_LANG_QUERY) {
        if (strcmp(type, "list") == 0 || strcmp(type, "named_node") == 0 ||
            strcmp(type, "grouping") == 0) {
            *out_kind = WSAP_FOLD_BLOCK;
            return true;
        }
    } else if (lang == WSAP_LANG_VIMDOC) {
        if (strcmp(type, "h1") == 0 || strcmp(type, "h2") == 0 ||
            strcmp(type, "h3") == 0 || strcmp(type, "codeblock") == 0) {
            *out_kind = WSAP_FOLD_REGION;
            return true;
        }
    }
    return false;
}

static TSNode ts_unwrap_c_declarator(TSNode node)
{
    for (int guard = 0; guard < 16 && !ts_node_is_null(node); guard++) {
        const char *t = ts_node_type(node);
        if (strcmp(t, "identifier") == 0 ||
            strcmp(t, "type_identifier") == 0) {
            return node;
        }
        TSNode inner = ts_node_child_by_field_name(node, "declarator", 10);
        if (ts_node_is_null(inner)) {
            break;
        }
        node = inner;
    }
    return node;
}

static void ts_collect_folds_and_symbols(struct wsap_syntax *syn, TSNode node,
                                         uint32_t fold_depth,
                                         uint32_t sym_depth)
{
    if (ts_node_is_null(node)) {
        return;
    }
    const char *type = ts_node_type(node);
    TSPoint sp = ts_node_start_point(node);
    TSPoint ep = ts_node_end_point(node);

    uint8_t fk = WSAP_FOLD_BLOCK;
    uint32_t next_fold_depth = fold_depth;
    if (ep.row > sp.row && ts_is_fold_node(syn->lang, type, &fk)) {
        push_fold(syn, sp.row, ep.row, fold_depth, fk);
        next_fold_depth++;
    }

    uint32_t next_sym_depth = sym_depth;
    if (syn->lang == WSAP_LANG_C) {
        if (strcmp(type, "function_definition") == 0) {
            TSNode decl = ts_node_child_by_field_name(node, "declarator", 10);
            TSNode id = ts_unwrap_c_declarator(decl);
            if (!ts_node_is_null(id)) {
                uint32_t bs = ts_node_start_byte(id);
                uint32_t be = ts_node_end_byte(id);
                if (be <= syn->len && be > bs) {
                    push_symbol(syn, syn->buf + bs, be - bs, WSAP_SYM_FUNCTION,
                                sp.row, ep.row, sp.column, sym_depth);
                    next_sym_depth++;
                }
            }
        } else if ((strcmp(type, "struct_specifier") == 0 ||
                    strcmp(type, "union_specifier") == 0 ||
                    strcmp(type, "enum_specifier") == 0) &&
                   !ts_node_is_null(
                       ts_node_child_by_field_name(node, "body", 4))) {
            TSNode id = ts_node_child_by_field_name(node, "name", 4);
            if (!ts_node_is_null(id)) {
                uint32_t bs = ts_node_start_byte(id);
                uint32_t be = ts_node_end_byte(id);
                uint8_t sk = strcmp(type, "enum_specifier") == 0
                                 ? WSAP_SYM_ENUM
                                 : WSAP_SYM_STRUCT;
                if (be <= syn->len && be > bs) {
                    push_symbol(syn, syn->buf + bs, be - bs, sk, sp.row,
                                ep.row, sp.column, sym_depth);
                    next_sym_depth++;
                }
            }
        } else if (strcmp(type, "type_definition") == 0) {
            TSNode decl = ts_node_child_by_field_name(node, "declarator", 10);
            TSNode id = ts_unwrap_c_declarator(decl);
            if (!ts_node_is_null(id)) {
                uint32_t bs = ts_node_start_byte(id);
                uint32_t be = ts_node_end_byte(id);
                if (be <= syn->len && be > bs) {
                    push_symbol(syn, syn->buf + bs, be - bs, WSAP_SYM_TYPE,
                                sp.row, ep.row, sp.column, sym_depth);
                }
            }
        }
    } else if (syn->lang == WSAP_LANG_LUA) {
        if (strcmp(type, "function_declaration") == 0) {
            TSNode name = ts_node_child_by_field_name(node, "name", 4);
            if (!ts_node_is_null(name)) {
                uint32_t bs = ts_node_start_byte(name);
                uint32_t be = ts_node_end_byte(name);
                if (be <= syn->len && be > bs) {
                    bool is_method = memchr(syn->buf + bs, ':', be - bs) != NULL;
                    push_symbol(syn, syn->buf + bs, be - bs,
                                is_method ? WSAP_SYM_METHOD : WSAP_SYM_FUNCTION,
                                sp.row, ep.row, sp.column, sym_depth);
                    next_sym_depth++;
                }
            }
        }
    } else if (syn->lang == WSAP_LANG_MARKDOWN) {
        if (strcmp(type, "atx_heading") == 0 ||
            strcmp(type, "setext_heading") == 0) {
            uint32_t bs = ts_node_start_byte(node);
            uint32_t be = ts_node_end_byte(node);
            if (be <= syn->len && be > bs) {
                const char *h = syn->buf + bs;
                size_t hl = be - bs;
                uint32_t lvl = 0;
                while (lvl < hl && h[lvl] == '#') lvl++;
                while (lvl < hl && h[lvl] == ' ') lvl++;
                push_symbol(syn, h + lvl, hl - lvl, WSAP_SYM_HEADING, sp.row,
                            ep.row, sp.column, sym_depth);
            }
        }
    } else if (syn->lang == WSAP_LANG_VIMDOC) {
        if (strcmp(type, "h1") == 0 || strcmp(type, "h2") == 0 ||
            strcmp(type, "h3") == 0) {
            uint32_t bs = ts_node_start_byte(node);
            uint32_t be = ts_node_end_byte(node);
            if (be <= syn->len && be > bs) {
                const char *line_end = memchr(syn->buf + bs, '\n', be - bs);
                size_t hl = line_end ? (size_t)(line_end - (syn->buf + bs))
                                     : (size_t)(be - bs);
                push_symbol(syn, syn->buf + bs, hl, WSAP_SYM_HEADING, sp.row,
                            ep.row, sp.column, sym_depth);
            }
        }
    }

    uint32_t nc = ts_node_named_child_count(node);
    for (uint32_t i = 0; i < nc; i++) {
        ts_collect_folds_and_symbols(syn, ts_node_named_child(node, i),
                                     next_fold_depth, next_sym_depth);
    }
}

static bool ts_node_is_symbol_node(enum wsap_lang lang, TSNode node)
{
    const char *t = ts_node_type(node);
    if (lang == WSAP_LANG_C) {
        return strcmp(t, "function_definition") == 0 ||
               strcmp(t, "struct_specifier") == 0 ||
               strcmp(t, "union_specifier") == 0 ||
               strcmp(t, "enum_specifier") == 0 ||
               strcmp(t, "type_definition") == 0;
    }
    if (lang == WSAP_LANG_LUA) {
        return strcmp(t, "function_declaration") == 0 ||
               strcmp(t, "function_definition") == 0;
    }
    if (lang == WSAP_LANG_MARKDOWN) {
        return strcmp(t, "section") == 0 || strcmp(t, "atx_heading") == 0;
    }
    if (lang == WSAP_LANG_VIMDOC) {
        return strcmp(t, "h1") == 0 || strcmp(t, "h2") == 0 ||
               strcmp(t, "h3") == 0;
    }
    return false;
}
#endif

/* --- Public lifecycle and parse API --- */

struct wsap_syntax *wsap_syntax_create(enum wsap_lang lang)
{
    struct wsap_syntax *syn = calloc(1, sizeof(*syn));
    if (!syn) {
        return NULL;
    }
    syn->lang = (lang >= 0 && lang < WSAP_LANG_COUNT) ? lang : WSAP_LANG_PLAIN;
#ifdef WSAP_HAS_TREE_SITTER
    const TSLanguage *tsl = ts_language_for(syn->lang);
    if (tsl) {
        syn->parser = ts_parser_new();
        if (syn->parser && ts_parser_set_language(syn->parser, tsl)) {
            syn->using_ts = true;
        }
    }
#endif
    return syn;
}

void wsap_syntax_destroy(struct wsap_syntax *syn)
{
    if (!syn) {
        return;
    }
#ifdef WSAP_HAS_TREE_SITTER
    if (syn->tree) {
        ts_tree_delete(syn->tree);
    }
    if (syn->parser) {
        ts_parser_delete(syn->parser);
    }
#endif
    free(syn->buf);
    free(syn->line_starts);
    free(syn->line_states);
    free(syn->folds);
    free(syn->symbols);
    free(syn);
}

void wsap_syntax_set_lang(struct wsap_syntax *syn, enum wsap_lang lang)
{
    if (!syn) {
        return;
    }
    syn->lang = (lang >= 0 && lang < WSAP_LANG_COUNT) ? lang : WSAP_LANG_PLAIN;
    syn->fold_count = 0;
    syn->sym_count = 0;
#ifdef WSAP_HAS_TREE_SITTER
    if (syn->tree) {
        ts_tree_delete(syn->tree);
        syn->tree = NULL;
    }
    syn->tree_edited = false;
    syn->using_ts = false;
    const TSLanguage *tsl = ts_language_for(syn->lang);
    if (tsl) {
        if (!syn->parser) {
            syn->parser = ts_parser_new();
        }
        if (syn->parser && ts_parser_set_language(syn->parser, tsl)) {
            syn->using_ts = true;
        }
    }
#endif
}

enum wsap_lang wsap_syntax_lang(const struct wsap_syntax *syn)
{
    return syn ? syn->lang : WSAP_LANG_PLAIN;
}

bool wsap_syntax_parse(struct wsap_syntax *syn, const char *utf8, size_t len)
{
    if (!syn) {
        return false;
    }
    if (!utf8 && len > 0) {
        return false;
    }
    if (!grow_buf((void **)&syn->buf, &syn->cap, len + 1, 1)) {
        return false;
    }
    if (len > 0) {
        memcpy(syn->buf, utf8, len);
    }
    syn->buf[len] = '\0';
    syn->len = len;
    syn->fold_count = 0;
    syn->sym_count = 0;

    if (!rebuild_line_index(syn)) {
        return false;
    }
    if (!grow_buf((void **)&syn->line_states, &syn->state_cap, syn->line_count,
                  sizeof(*syn->line_states))) {
        return false;
    }
    uint8_t state = LEX_NORMAL;
    for (size_t li = 0; li < syn->line_count; li++) {
        syn->line_states[li] = state;
        uint32_t ll = line_length_no_eol(syn, li);
        state = lex_line_impl(syn->lang, syn->buf + syn->line_starts[li], ll,
                              state, NULL, 0, NULL);
    }

#ifdef WSAP_HAS_TREE_SITTER
    if (syn->using_ts && syn->parser && syn->len <= UINT32_MAX) {
        TSTree *old_tree = syn->tree_edited ? syn->tree : NULL;
        TSTree *next_tree = ts_parser_parse_string(syn->parser, old_tree,
                                                   syn->buf, (uint32_t)syn->len);
        if (syn->tree) {
            ts_tree_delete(syn->tree);
        }
        syn->tree = next_tree;
        syn->tree_edited = false;
        if (syn->tree) {
            ts_collect_folds_and_symbols(syn, ts_tree_root_node(syn->tree), 0,
                                         0);
            return true;
        }
    }
#endif
    extract_lexer_folds_and_symbols(syn);
    return true;
}

void wsap_syntax_edit(struct wsap_syntax *syn, uint32_t start_byte,
                      uint32_t old_end_byte, uint32_t new_end_byte,
                      uint32_t start_row, uint32_t start_col,
                      uint32_t old_end_row, uint32_t old_end_col,
                      uint32_t new_end_row, uint32_t new_end_col)
{
#ifdef WSAP_HAS_TREE_SITTER
    if (!syn || !syn->using_ts || !syn->tree) {
        return;
    }
    TSInputEdit edit = {
        .start_byte = start_byte,
        .old_end_byte = old_end_byte,
        .new_end_byte = new_end_byte,
        .start_point = {start_row, start_col},
        .old_end_point = {old_end_row, old_end_col},
        .new_end_point = {new_end_row, new_end_col},
    };
    ts_tree_edit(syn->tree, &edit);
    syn->tree_edited = true;
#else
    (void)syn;
    (void)start_byte;
    (void)old_end_byte;
    (void)new_end_byte;
    (void)start_row;
    (void)start_col;
    (void)old_end_row;
    (void)old_end_col;
    (void)new_end_row;
    (void)new_end_col;
#endif
}

size_t wsap_syntax_tokens_for_line(const struct wsap_syntax *syn,
                                   uint32_t line_idx, uint32_t line_start,
                                   uint32_t line_len, const char *utf8_line,
                                   struct wsap_tok *out_toks, size_t max_toks)
{
    if (!syn || !out_toks || max_toks == 0 || line_len == 0) {
        return 0;
    }
#ifdef WSAP_HAS_TREE_SITTER
    if (syn->using_ts && syn->tree && line_start < syn->len) {
        size_t count = 0;
        uint32_t line_end = line_start + line_len;
        if (line_end > syn->len) {
            line_end = (uint32_t)syn->len;
        }
        ts_emit_line_tokens(syn, ts_tree_root_node(syn->tree), line_start,
                            line_end, out_toks, max_toks, &count);
        return count;
    }
#else
    (void)line_start;
#endif
    if (!utf8_line) {
        return 0;
    }
    uint8_t entry = (line_idx < syn->line_count && syn->line_states)
                        ? syn->line_states[line_idx]
                        : LEX_NORMAL;
    size_t count = 0;
    lex_line_impl(syn->lang, utf8_line, line_len, entry, out_toks, max_toks,
                  &count);
    return count;
}

size_t wsap_syntax_folds(const struct wsap_syntax *syn,
                         struct wsap_syntax_fold *out_folds, size_t max_folds)
{
    if (!syn) {
        return 0;
    }
    if (out_folds && max_folds > 0) {
        size_t n = syn->fold_count < max_folds ? syn->fold_count : max_folds;
        if (n > 0) {
            memcpy(out_folds, syn->folds, n * sizeof(*out_folds));
        }
    }
    return syn->fold_count;
}

size_t wsap_syntax_symbols(const struct wsap_syntax *syn,
                           struct wsap_symbol *out_syms, size_t max_syms)
{
    if (!syn) {
        return 0;
    }
    if (out_syms && max_syms > 0) {
        size_t n = syn->sym_count < max_syms ? syn->sym_count : max_syms;
        if (n > 0) {
            memcpy(out_syms, syn->symbols, n * sizeof(*out_syms));
        }
    }
    return syn->sym_count;
}

/* --- Structural selection --- */

static uint32_t sym_end_byte(const struct wsap_syntax *syn,
                             const struct wsap_symbol *sym)
{
    if (sym->end_line + 1 < syn->line_count) {
        return syn->line_starts[sym->end_line + 1];
    }
    return (uint32_t)syn->len;
}

static bool fallback_enclosing_bracket(const struct wsap_syntax *syn,
                                       uint32_t start, uint32_t end,
                                       uint32_t *out_s, uint32_t *out_e)
{
    if (!syn->buf || syn->len == 0) {
        return false;
    }
    uint32_t best_s = 0, best_e = 0;
    bool found = false;
    uint32_t stack[128];
    size_t sp = 0;
    for (uint32_t i = 0; i < syn->len; i++) {
        char c = syn->buf[i];
        if (c == '(' || c == '[' || c == '{') {
            if (sp < 128) stack[sp++] = i;
        } else if ((c == ')' || c == ']' || c == '}') && sp > 0) {
            uint32_t op = stack[--sp];
            char expected = syn->buf[op] == '(' ? ')' :
                            syn->buf[op] == '[' ? ']' : '}';
            if (c != expected) {
                continue;
            }
            if (op <= start && i + 1 >= end && (op < start || i + 1 > end)) {
                if (!found || (i + 1 - op) < (best_e - best_s)) {
                    /* Prefer inner content when strictly larger than selection. */
                    if (op + 1 <= start && i >= end &&
                        (op + 1 < start || i > end)) {
                        best_s = op + 1;
                        best_e = i;
                    } else {
                        best_s = op;
                        best_e = i + 1;
                    }
                    found = true;
                }
            }
        }
    }
    if (!found) {
        return false;
    }
    *out_s = best_s;
    *out_e = best_e;
    return true;
}

bool wsap_syntax_select_larger(const struct wsap_syntax *syn, uint32_t start,
                               uint32_t end, uint32_t *out_s, uint32_t *out_e)
{
    if (!syn || !out_s || !out_e || syn->len == 0) {
        return false;
    }
    if (start > syn->len) start = (uint32_t)syn->len;
    if (end > syn->len) end = (uint32_t)syn->len;
    if (end < start) end = start;

#ifdef WSAP_HAS_TREE_SITTER
    if (syn->using_ts && syn->tree) {
        TSNode root = ts_tree_root_node(syn->tree);
        TSNode node = ts_node_descendant_for_byte_range(root, start, end);
        while (!ts_node_is_null(node)) {
            uint32_t ns = ts_node_start_byte(node);
            uint32_t ne = ts_node_end_byte(node);
            if (ns < start || ne > end) {
                *out_s = ns;
                *out_e = ne;
                return true;
            }
            node = ts_node_parent(node);
        }
        return false;
    }
#endif
    if (fallback_enclosing_bracket(syn, start, end, out_s, out_e)) {
        return true;
    }
    if (start > 0 || end < syn->len) {
        *out_s = 0;
        *out_e = (uint32_t)syn->len;
        return true;
    }
    return false;
}

bool wsap_syntax_select_smaller(const struct wsap_syntax *syn, uint32_t start,
                                uint32_t end, uint32_t *out_s, uint32_t *out_e)
{
    if (!syn || !out_s || !out_e || end <= start || !syn->buf) {
        return false;
    }
    if (end > syn->len) end = (uint32_t)syn->len;

#ifdef WSAP_HAS_TREE_SITTER
    if (syn->using_ts && syn->tree) {
        TSNode root = ts_tree_root_node(syn->tree);
        TSNode node = ts_node_named_descendant_for_byte_range(root, start, end);
        if (ts_node_is_null(node) ||
            ts_node_start_byte(node) != start ||
            ts_node_end_byte(node) != end) {
            node = ts_node_descendant_for_byte_range(root, start, end);
        }
        uint32_t nc = ts_node_named_child_count(node);
        for (uint32_t i = 0; i < nc; i++) {
            TSNode ch = ts_node_named_child(node, i);
            uint32_t cs = ts_node_start_byte(ch);
            uint32_t ce = ts_node_end_byte(ch);
            if (cs >= start && ce <= end && (cs > start || ce < end)) {
                *out_s = cs;
                *out_e = ce;
                return true;
            }
        }
        uint32_t cc = ts_node_child_count(node);
        for (uint32_t i = 0; i < cc; i++) {
            TSNode ch = ts_node_child(node, i);
            uint32_t cs = ts_node_start_byte(ch);
            uint32_t ce = ts_node_end_byte(ch);
            if (cs >= start && ce <= end && (cs > start || ce < end)) {
                *out_s = cs;
                *out_e = ce;
                return true;
            }
        }
        return false;
    }
#endif
    if (end - start >= 2) {
        char a = syn->buf[start];
        char b = syn->buf[end - 1];
        if ((a == '(' && b == ')') || (a == '[' && b == ']') ||
            (a == '{' && b == '}')) {
            *out_s = start + 1;
            *out_e = end - 1;
            return true;
        }
    }
    return false;
}

static bool ts_step_sibling(const struct wsap_syntax *syn, uint32_t start,
                            uint32_t end, bool forward, uint32_t *out_s,
                            uint32_t *out_e)
{
#ifdef WSAP_HAS_TREE_SITTER
    if (syn->using_ts && syn->tree) {
        TSNode root = ts_tree_root_node(syn->tree);
        TSNode node = ts_node_named_descendant_for_byte_range(root, start, end);
        if (ts_node_is_null(node)) {
            node = ts_node_descendant_for_byte_range(root, start, end);
        }
        while (!ts_node_is_null(node)) {
            TSNode sib = forward ? ts_node_next_named_sibling(node)
                                 : ts_node_prev_named_sibling(node);
            if (ts_node_is_null(sib)) {
                sib = forward ? ts_node_next_sibling(node)
                              : ts_node_prev_sibling(node);
            }
            if (!ts_node_is_null(sib)) {
                *out_s = ts_node_start_byte(sib);
                *out_e = ts_node_end_byte(sib);
                return true;
            }
            node = ts_node_parent(node);
        }
        return false;
    }
#endif
    for (size_t i = 0; i < syn->sym_count; i++) {
        uint32_t ss = syn->line_starts[syn->symbols[i].start_line];
        uint32_t se = sym_end_byte(syn, &syn->symbols[i]);
        if (forward && ss > start) {
            *out_s = ss;
            *out_e = se;
            return true;
        }
        if (!forward && i > 0 && ss >= start && se >= end) {
            *out_s = syn->line_starts[syn->symbols[i - 1].start_line];
            *out_e = sym_end_byte(syn, &syn->symbols[i - 1]);
            return true;
        }
    }
    return false;
}

bool wsap_syntax_select_next(const struct wsap_syntax *syn, uint32_t start,
                             uint32_t end, uint32_t *out_s, uint32_t *out_e)
{
    if (!syn || !out_s || !out_e) {
        return false;
    }
    return ts_step_sibling(syn, start, end, true, out_s, out_e);
}

bool wsap_syntax_select_prev(const struct wsap_syntax *syn, uint32_t start,
                             uint32_t end, uint32_t *out_s, uint32_t *out_e)
{
    if (!syn || !out_s || !out_e) {
        return false;
    }
    return ts_step_sibling(syn, start, end, false, out_s, out_e);
}

bool wsap_syntax_select_enclosing_symbol(const struct wsap_syntax *syn,
                                         uint32_t offset, uint32_t *out_s,
                                         uint32_t *out_e)
{
    if (!syn || !out_s || !out_e) {
        return false;
    }
    if (offset > syn->len) {
        offset = (uint32_t)syn->len;
    }
#ifdef WSAP_HAS_TREE_SITTER
    if (syn->using_ts && syn->tree) {
        TSNode root = ts_tree_root_node(syn->tree);
        TSNode node = ts_node_descendant_for_byte_range(root, offset, offset);
        while (!ts_node_is_null(node)) {
            if (ts_node_is_symbol_node(syn->lang, node)) {
                *out_s = ts_node_start_byte(node);
                *out_e = ts_node_end_byte(node);
                return true;
            }
            node = ts_node_parent(node);
        }
    }
#endif
    uint32_t line = byte_to_line(syn, offset);
    bool found = false;
    uint32_t best_span = UINT32_MAX;
    for (size_t i = 0; i < syn->sym_count; i++) {
        const struct wsap_symbol *s = &syn->symbols[i];
        if (line >= s->start_line && line <= s->end_line) {
            uint32_t span = s->end_line - s->start_line;
            if (!found || span < best_span) {
                *out_s = syn->line_starts[s->start_line];
                *out_e = sym_end_byte(syn, s);
                best_span = span;
                found = true;
            }
        }
    }
    return found;
}
