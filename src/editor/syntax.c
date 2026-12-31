#include "editor/syntax.h"
#include "editor/array.h"
#include "editor/text.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifdef WSAP_HAS_TREE_SITTER
#include <tree_sitter/api.h>
#ifdef WSAP_HAS_TS_PROGRESS
#include <pthread.h>
#include <stdatomic.h>
#endif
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
    /* Views lend their text. Callers with a string use an owned snapshot. */
    const struct editor_text *source;
    struct editor_text *owned;
    uint64_t revision, change_since;
    struct wsap_syntax_change change;
    bool incremental;
    bool consecutive;
    size_t len;
    size_t line_count;
    char *scratch;
    size_t scratch_cap;
    uint8_t *line_states;
    size_t state_cap;
    uint32_t state_count;
    bool parsed;
    bool no_braces;
    bool structure_valid;
    bool interactive;
    struct wsap_syntax_fold *folds;
    size_t fold_count;
    size_t fold_cap;
    struct wsap_symbol *symbols;
    size_t sym_count;
    size_t sym_cap;
#ifdef WSAP_HAS_TREE_SITTER
    TSParser *parser;
    TSTree *tree;
    TSTree *pending;
    struct ts_recovery *job;
    TSTree *function;
    uint32_t function_start;
    struct ts_role *roles;
    uint32_t role_count;
    uint32_t max_c_word;
#endif
};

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
    if (!wsap_array_grow((void **)&syn->folds, &syn->fold_cap, syn->fold_count + 1,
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
    if (!wsap_array_grow((void **)&syn->symbols, &syn->sym_cap, syn->sym_count + 1,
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

enum wsap_lang wsap_lang_from_id(const char *id, size_t len)
{
    static const struct {
        const char *id;
        enum wsap_lang lang;
    } ids[] = {
        { "c", WSAP_LANG_C },
        { "cpp", WSAP_LANG_CPP }, { "c++", WSAP_LANG_CPP },
        { "cc", WSAP_LANG_CPP }, { "cxx", WSAP_LANG_CPP },
        { "rust", WSAP_LANG_RUST },
        { "python", WSAP_LANG_PYTHON }, { "py", WSAP_LANG_PYTHON },
        { "javascript", WSAP_LANG_JS }, { "javascriptreact", WSAP_LANG_JS },
        { "js", WSAP_LANG_JS }, { "jsx", WSAP_LANG_JS },
        { "typescript", WSAP_LANG_TS }, { "typescriptreact", WSAP_LANG_TS },
        { "ts", WSAP_LANG_TS }, { "tsx", WSAP_LANG_TS },
        { "json", WSAP_LANG_JSON }, { "jsonc", WSAP_LANG_JSON },
        { "toml", WSAP_LANG_TOML },
        { "yaml", WSAP_LANG_YAML }, { "yml", WSAP_LANG_YAML },
        { "shellscript", WSAP_LANG_SHELL }, { "shell", WSAP_LANG_SHELL },
        { "sh", WSAP_LANG_SHELL }, { "bash", WSAP_LANG_SHELL },
        { "zsh", WSAP_LANG_SHELL },
        { "html", WSAP_LANG_HTML }, { "xml", WSAP_LANG_HTML },
        { "css", WSAP_LANG_CSS }, { "scss", WSAP_LANG_CSS },
        { "less", WSAP_LANG_CSS },
        { "go", WSAP_LANG_GO },
        { "zig", WSAP_LANG_ZIG },
        { "sql", WSAP_LANG_SQL },
        { "makefile", WSAP_LANG_MAKEFILE }, { "make", WSAP_LANG_MAKEFILE },
        { "diff", WSAP_LANG_DIFF }, { "patch", WSAP_LANG_DIFF },
        { "lua", WSAP_LANG_LUA },
        { "markdown", WSAP_LANG_MARKDOWN }, { "md", WSAP_LANG_MARKDOWN },
        { "query", WSAP_LANG_QUERY }, { "scheme", WSAP_LANG_QUERY },
        { "scm", WSAP_LANG_QUERY },
        { "vimdoc", WSAP_LANG_VIMDOC },
    };
    for (size_t i = 0; id && i < sizeof(ids) / sizeof(ids[0]); i++) {
        if (strlen(ids[i].id) == len && strncasecmp(ids[i].id, id, len) == 0)
            return ids[i].lang;
    }
    return WSAP_LANG_PLAIN;
}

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
    if (len == 0) {
        return false;
    }
    if (!case_insensitive) {
        char c0 = word[0];
        for (size_t i = 0; list[i] != NULL; i++) {
            const char *k = list[i];
            if (k[0] != c0) {
                continue;
            }
            size_t j = 1;
            while (j < len && k[j] == word[j]) {
                j++;
            }
            if (j == len && k[j] == '\0') {
                return true;
            }
        }
    } else {
        int c0 = tolower((unsigned char)word[0]);
        for (size_t i = 0; list[i] != NULL; i++) {
            const char *k = list[i];
            if (tolower((unsigned char)k[0]) != c0) {
                continue;
            }
            size_t j = 1;
            while (j < len && k[j] != '\0' &&
                   tolower((unsigned char)k[j]) ==
                       tolower((unsigned char)word[j])) {
                j++;
            }
            if (j == len && k[j] == '\0') {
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

static bool lang_has_variable_idents(enum wsap_lang lang)
{
    return lang == WSAP_LANG_C || lang == WSAP_LANG_CPP || lang == WSAP_LANG_RUST ||
           lang == WSAP_LANG_PYTHON || lang == WSAP_LANG_JS || lang == WSAP_LANG_TS ||
           lang == WSAP_LANG_GO || lang == WSAP_LANG_ZIG || lang == WSAP_LANG_LUA;
}

/* Returns true when the word before `start` in `line` equals `word`. */
static bool follows_word(const char *line, uint32_t start, const char *word)
{
    while (start && (line[start - 1] == ' ' || line[start - 1] == '\t')) start--;
    uint32_t end = start;
    while (start && is_ident_cont(line[start - 1])) start--;
    return end - start == strlen(word) && !memcmp(line + start, word, end - start);
}

/* Returns true when a call of the name creates an instance of a class. Python
 * has no keyword for it, so its naming convention decides. */
static bool is_class_call(enum wsap_lang lang, const char *line, uint32_t start, uint32_t end)
{
    if (lang == WSAP_LANG_PYTHON) {
        uint32_t first = start;
        while (first < end && line[first] == '_') first++;
        return end - first >= 2 && isupper((unsigned char)line[first]) &&
               !follows_word(line, start, "def");
    }
    if (lang != WSAP_LANG_JS && lang != WSAP_LANG_TS && lang != WSAP_LANG_CPP) return false;
    /* Step over the qualifier in `new a.B()` and `new a::B()`. */
    while (start && (is_ident_cont(line[start - 1]) || line[start - 1] == '.' ||
                     (lang == WSAP_LANG_CPP && line[start - 1] == ':'))) {
        start--;
    }
    return follows_word(line, start, "new");
}

static uint8_t classify_ident(enum wsap_lang lang, const char *line,
                              uint32_t start, uint32_t end, char next_nonspace)
{
    const char *s = line + start;
    size_t len = end - start;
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
        if (next_nonspace == '"' || next_nonspace == '\'') {
            static const char *const prefixes[] = {
                "r", "b", "u", "f", "t", "fr", "rf", "br", "rb", "rt", "tr", NULL
            };
            if (line[end] == next_nonspace && word_in_list(s, len, prefixes, true))
                return WSAP_TOK_STRING;
        }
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
        return is_class_call(lang, line, start, end) ? WSAP_TOK_TYPE : WSAP_TOK_FUNCTION;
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
    if (!lang_has_variable_idents(lang)) return WSAP_TOK_DEFAULT;
    while (start && (line[start - 1] == ' ' || line[start - 1] == '\t')) start--;
    if (start && line[start - 1] == '.') return WSAP_TOK_FIELD;
    if ((lang == WSAP_LANG_C || lang == WSAP_LANG_CPP) &&
        start >= 2 && line[start - 2] == '-' && line[start - 1] == '>') {
        return WSAP_TOK_FIELD;
    }
    return WSAP_TOK_VARIABLE;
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

static bool lang_has_multiline_state(enum wsap_lang lang)
{
    return lang_has_c_comments(lang) || lang == WSAP_LANG_PYTHON ||
           lang == WSAP_LANG_HTML || lang == WSAP_LANG_LUA;
}

static bool is_punct_char(char c)
{
    switch (c) {
    case '(': case ')': case '[': case ']': case '{': case '}':
    case ';': case ',': case '.':
        return true;
    default:
        return false;
    }
}

static bool is_op_char(char c)
{
    switch (c) {
    case '+': case '-': case '*': case '/': case '%': case '=':
    case '<': case '>': case '!': case '&': case '|': case '^':
    case '~': case '?': case ':':
        return true;
    default:
        return false;
    }
}

static uint32_t match_lua_long_open(const char *line, uint32_t len,
                                    uint32_t pos, uint8_t *out_eq)
{
    if (pos + 1 >= len || line[pos] != '[') {
        return 0;
    }
    uint32_t j = pos + 1;
    uint32_t eq = 0;
    while (j < len && line[j] == '=' && eq < 15) {
        j++;
        eq++;
    }
    if (j < len && line[j] == '[') {
        if (out_eq) {
            *out_eq = (uint8_t)eq;
        }
        return (j - pos) + 1;
    }
    return 0;
}

static bool scan_lua_long_close(const char *line, uint32_t len,
                                uint32_t *io_pos, uint8_t eq_count)
{
    uint32_t i = *io_pos;
    uint32_t need = (uint32_t)eq_count + 2u;
    while (len >= need && i <= len - need) {
        if (line[i] == ']') {
            uint32_t j = i + 1;
            uint32_t eq = 0;
            while (eq < eq_count && line[j] == '=') {
                j++;
                eq++;
            }
            if (eq == eq_count && line[j] == ']') {
                *io_pos = j + 1;
                return true;
            }
        }
        i++;
    }
    *io_pos = len;
    return false;
}

static uint32_t scan_rust_apostrophe(const char *line, uint32_t len,
                                     uint32_t start, bool *is_char)
{
    uint32_t i = start + 1;
    if (i < len && line[i] == '\\') {
        uint32_t j = i + 2;
        if (j < len && line[j] == '\'') {
            if (is_char) *is_char = true;
            return j + 1;
        }
        uint32_t limit = (start + 14 < len) ? start + 14 : len;
        while (j < limit && line[j] != '\'' && line[j] != '\n') {
            j++;
        }
        if (j < limit && line[j] == '\'') {
            if (is_char) *is_char = true;
            return j + 1;
        }
    }
    if (i + 1 < len && line[i] != '\'' && line[i + 1] == '\'') {
        if (is_char) *is_char = true;
        return i + 2;
    }
    if (i < len && (unsigned char)line[i] >= 0x80u) {
        uint32_t j = i + 1;
        while (j < len && j < i + 4 &&
               ((unsigned char)line[j] & 0xC0u) == 0x80u) {
            j++;
        }
        if (j < len && line[j] == '\'') {
            if (is_char) *is_char = true;
            return j + 1;
        }
    }
    while (i < len && is_ident_cont(line[i])) {
        i++;
    }
    if (is_char) *is_char = false;
    return i;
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
            if ((len >= 5 && !memcmp(line, "diff ", 5)) ||
                (len >= 6 && !memcmp(line, "index ", 6)) ||
                (len >= 4 && (!memcmp(line, "--- ", 4) || !memcmp(line, "+++ ", 4)))) {
                k = WSAP_TOK_HEADING;
            } else if (len >= 2 && memcmp(line, "@@", 2) == 0) {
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
            bool bt_esc = (lang != WSAP_LANG_GO);
            while (i < len) {
                if (bt_esc && line[i] == '\\' && i + 1 < len) {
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
            if (scan_lua_long_close(line, len, &i, depth)) {
                mode = LEX_NORMAL;
                depth = 0;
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
            uint8_t eq = 0;
            uint32_t open_len = match_lua_long_open(line, len, i + 2, &eq);
            if (open_len > 0) {
                i += 2 + open_len;
                if (!scan_lua_long_close(line, len, &i, eq)) {
                    mode = LEX_LUA_LONG_CMT;
                    depth = eq;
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
        if (lang == WSAP_LANG_LUA && c == '[') {
            uint8_t eq = 0;
            uint32_t open_len = match_lua_long_open(line, len, i, &eq);
            if (open_len > 0) {
                uint32_t s = i;
                i += open_len;
                if (!scan_lua_long_close(line, len, &i, eq)) {
                    mode = LEX_LUA_LONG_STR;
                    depth = eq;
                }
                emit_tok(out, max_out, &count, s, i - s, WSAP_TOK_STRING);
                line_first_nb = false;
                continue;
            }
        }

        /* Backtick template strings for JS/TS/Go. */
        if (c == '`' && (lang == WSAP_LANG_JS || lang == WSAP_LANG_TS ||
                         lang == WSAP_LANG_GO)) {
            uint32_t s = i++;
            bool bt_esc = (lang != WSAP_LANG_GO);
            mode = LEX_BACKTICK;
            while (i < len) {
                if (bt_esc && line[i] == '\\' && i + 1 < len) {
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
            uint32_t s = i;
            bool is_char = false;
            i = scan_rust_apostrophe(line, len, s, &is_char);
            emit_tok(out, max_out, &count, s, i - s,
                     is_char ? WSAP_TOK_STRING : WSAP_TOK_TYPE);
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
                k = classify_ident(lang, line, s, i, next_ns);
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
        if (is_punct_char(c)) {
            emit_tok(out, max_out, &count, i, 1, WSAP_TOK_PUNCTUATION);
        } else if (is_op_char(c)) {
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

/* Fast state-only line scanner for wsap_syntax_parse(): computes the multi-line
 * lexer exit state without tokenizing identifiers, keywords, or operators. */
static uint8_t lex_line_state_only(enum wsap_lang lang, const char *line,
                                   uint32_t len, uint8_t entry_state)
{
    uint32_t i = 0;
    enum lex_mode mode = state_mode(entry_state);
    uint8_t depth = state_depth(entry_state);

    if (mode != LEX_NORMAL) {
        if (mode == LEX_BLOCK_CMT) {
            bool nested = (lang == WSAP_LANG_RUST);
            if (!nested) {
                while (i < len) {
                    const char *star = memchr(line + i, '*', len - i);
                    if (!star) {
                        i = len;
                        break;
                    }
                    i = (uint32_t)(star - line) + 1;
                    if (i < len && line[i] == '/') {
                        i++;
                        mode = LEX_NORMAL;
                        depth = 0;
                        break;
                    }
                }
            } else {
                while (i < len) {
                    if (i + 1 < len && line[i] == '/' && line[i + 1] == '*') {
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
            }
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
        } else if (mode == LEX_BACKTICK) {
            bool bt_esc = (lang != WSAP_LANG_GO);
            while (i < len) {
                if (bt_esc && line[i] == '\\' && i + 1 < len) {
                    i += 2;
                } else if (line[i] == '`') {
                    i++;
                    mode = LEX_NORMAL;
                    break;
                } else {
                    i++;
                }
            }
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
        } else if (mode == LEX_LUA_LONG_CMT || mode == LEX_LUA_LONG_STR) {
            if (scan_lua_long_close(line, len, &i, depth)) {
                mode = LEX_NORMAL;
                depth = 0;
            }
        }
    }

    bool has_c_cmt = lang_has_c_comments(lang);
    bool has_sl = lang_has_slash_slash(lang);
    bool has_bt = (lang == WSAP_LANG_JS || lang == WSAP_LANG_TS ||
                   lang == WSAP_LANG_GO);
    bool bt_esc = (lang != WSAP_LANG_GO);

    while (i < len) {
        char c = line[i];
        if (c == '/') {
            if (i + 1 < len) {
                if (has_sl && line[i + 1] == '/') {
                    break;
                }
                if (has_c_cmt && line[i + 1] == '*') {
                    i += 2;
                    depth = 1;
                    bool nested = (lang == WSAP_LANG_RUST);
                    mode = LEX_BLOCK_CMT;
                    if (!nested) {
                        while (i < len) {
                            const char *star = memchr(line + i, '*', len - i);
                            if (!star) {
                                i = len;
                                break;
                            }
                            i = (uint32_t)(star - line) + 1;
                            if (i < len && line[i] == '/') {
                                i++;
                                mode = LEX_NORMAL;
                                depth = 0;
                                break;
                            }
                        }
                    } else {
                        while (i < len) {
                            if (i + 1 < len && line[i] == '/' &&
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
                    }
                    continue;
                }
            }
            i++;
            continue;
        }
        if (c == '#' && lang == WSAP_LANG_PYTHON) {
            break;
        }
        if (c == '-' && i + 1 < len && line[i + 1] == '-') {
            if (lang == WSAP_LANG_LUA) {
                uint8_t eq = 0;
                uint32_t open_len = match_lua_long_open(line, len, i + 2, &eq);
                if (open_len > 0) {
                    i += 2 + open_len;
                    if (!scan_lua_long_close(line, len, &i, eq)) {
                        mode = LEX_LUA_LONG_CMT;
                        depth = eq;
                    }
                    continue;
                }
                break;
            }
            if (lang == WSAP_LANG_SQL) {
                break;
            }
        }
        if (c == '<' && lang == WSAP_LANG_HTML && i + 3 < len &&
            line[i + 1] == '!' && line[i + 2] == '-' && line[i + 3] == '-') {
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
            continue;
        }
        if (c == '[' && lang == WSAP_LANG_LUA) {
            uint8_t eq = 0;
            uint32_t open_len = match_lua_long_open(line, len, i, &eq);
            if (open_len > 0) {
                i += open_len;
                if (!scan_lua_long_close(line, len, &i, eq)) {
                    mode = LEX_LUA_LONG_STR;
                    depth = eq;
                }
                continue;
            }
        }
        if (c == '`' && has_bt) {
            i++;
            mode = LEX_BACKTICK;
            while (i < len) {
                if (bt_esc && line[i] == '\\' && i + 1 < len) {
                    i += 2;
                } else if (line[i] == '`') {
                    i++;
                    mode = LEX_NORMAL;
                    break;
                } else {
                    i++;
                }
            }
            continue;
        }
        if (c == '"' || c == '\'') {
            if (lang == WSAP_LANG_PYTHON && i + 2 < len &&
                line[i + 1] == c && line[i + 2] == c) {
                i += 3;
                mode = (c == '"') ? LEX_TRIPLE_DQ : LEX_TRIPLE_SQ;
                while (i < len) {
                    if (line[i] == '\\' && i + 1 < len) {
                        i += 2;
                    } else if (i + 2 < len && line[i] == c &&
                               line[i + 1] == c && line[i + 2] == c) {
                        i += 3;
                        mode = LEX_NORMAL;
                        break;
                    } else {
                        i++;
                    }
                }
                continue;
            }
            if (c == '\'' && lang == WSAP_LANG_RUST) {
                i = scan_rust_apostrophe(line, len, i, NULL);
                continue;
            }
            i++;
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
            continue;
        }
        i++;
    }

    return make_state(mode, depth);
}

/* --- Source spans and fallback folds/symbols --- */

/* A line or identifier usually occupies one span. Only a range crossing a
 * piece boundary needs scratch space, valid until the next such read. */
static const char *syntax_bytes(struct wsap_syntax *syn, uint32_t start, size_t length)
{
    if (!length) return "";
    size_t n;
    const char *p = editor_text_span(syn->source, start, &n);
    if (n >= length) return p;
    if (!wsap_array_grow((void **)&syn->scratch, &syn->scratch_cap, length, 1))
        return NULL;
    if (editor_text_copy(syn->source, start, length, syn->scratch) != length)
        return NULL;
    return syn->scratch;
}

static const char *syntax_line(struct wsap_syntax *syn, size_t idx, uint32_t *length)
{
    struct editor_line line;
    if (!editor_text_line(syn->source, (uint32_t)idx, &line))
        return NULL;
    const char *p = syntax_bytes(syn, (uint32_t)line.start, line.length);
    *length = (uint32_t)line.length;
    /* The lexer also strips a lone CR on the last line. */
    if (p && *length && idx + 1 == syn->line_count && p[*length - 1] == '\r')
        --*length;
    return p;
}

static uint32_t syntax_line_start(const struct wsap_syntax *syn, uint32_t idx)
{
    struct editor_line line;
    return editor_text_line(syn->source, idx, &line) ? (uint32_t)line.start : (uint32_t)syn->len;
}

static bool has_open_brace(const struct editor_text *text, uint64_t start, uint64_t end)
{
    while (start < end) {
        size_t n;
        const char *p = editor_text_span(text, start, &n);
        if (n > end - start) n = (size_t)(end - start);
        if (!n || memchr(p, '{', n)) return true;
        start += n;
    }
    return false;
}

/* memcmp() skips equal blocks of this size, and a byte loop finds the
 * difference inside the next one. */
#define DIFF_BLOCK 4096u

/* Compares the parsed text with a new text. */
static struct editor_text_change find_change(const struct wsap_syntax *syn,
                                      const char *text, size_t len)
{
    const char *old = editor_text_original(syn->owned, NULL);
    size_t common = syn->len < len ? syn->len : len;
    size_t start = 0;
    while (common - start >= DIFF_BLOCK &&
           memcmp(old + start, text + start, DIFF_BLOCK) == 0) {
        start += DIFF_BLOCK;
    }
    while (start < common && old[start] == text[start]) {
        start++;
    }
    size_t old_end = syn->len;
    size_t new_end = len;
    if (start == old_end && start == new_end) {
        return (struct editor_text_change){start, old_end, new_end, 0};
    }
    size_t left = common - start;
    while (left >= DIFF_BLOCK &&
           memcmp(old + old_end - DIFF_BLOCK, text + new_end - DIFF_BLOCK,
                  DIFF_BLOCK) == 0) {
        old_end -= DIFF_BLOCK;
        new_end -= DIFF_BLOCK;
        left -= DIFF_BLOCK;
    }
    while (left > 0 && old[old_end - 1] == text[new_end - 1]) {
        old_end--;
        new_end--;
        left--;
    }
    size_t tail = old_end;
    while (tail > start && old[tail - 1] != '\n')
        --tail;
    return (struct editor_text_change){start, old_end, new_end, old_end - tail};
}

/* Extend both intervals equally to keep the suffix aligned. */
static void extend_change(struct wsap_syntax *syn, uint32_t after)
{
    if (after > syn->change.new_after) {
        syn->change.old_after += after - syn->change.new_after;
        syn->change.new_after = after;
    }
}

static bool next_line_state(struct wsap_syntax *syn, uint32_t li, uint8_t *state)
{
    uint32_t length;
    const char *line = syntax_line(syn, li, &length);
    if (!line) return false;
    *state = lex_line_state_only(syn->lang, line, length, *state);
    return true;
}

/* A viewport rarely needs the entire document. Retain
 * only the prefix of line starts the lexer has actually visited. */
static bool ensure_line_states(struct wsap_syntax *syn, uint32_t after)
{
    if (after <= syn->state_count || !lang_has_multiline_state(syn->lang)) return true;
    if (!wsap_array_grow((void **)&syn->line_states, &syn->state_cap, after,
                         sizeof(*syn->line_states))) return false;
    if (!syn->state_count) syn->line_states[syn->state_count++] = LEX_NORMAL;
    uint8_t state = syn->line_states[syn->state_count - 1];
    while (syn->state_count < after) {
        if (!next_line_state(syn, syn->state_count - 1, &state)) return false;
        syn->line_states[syn->state_count++] = state;
    }
    return true;
}

/* Continue until an unchanged line starts in its previous lexer state. */
static bool update_line_states(struct wsap_syntax *syn, struct wsap_syntax_change ch)
{
    if (!lang_has_multiline_state(syn->lang)) return true;
    uint32_t lines = (uint32_t)syn->line_count;
    if (ch.old_after >= syn->state_count) {
        if (syn->state_count > ch.first) syn->state_count = ch.first + 1;
        extend_change(syn, lines);
        return (syn->interactive && !syn->owned) || ensure_line_states(syn, lines);
    }
    uint32_t tail = syn->state_count - ch.old_after;
    uint32_t after = ch.new_after + tail;
    if (!wsap_array_grow((void **)&syn->line_states, &syn->state_cap, after,
                         sizeof(*syn->line_states))) return false;
    if (ch.new_after != ch.old_after)
        memmove(syn->line_states + ch.new_after, syn->line_states + ch.old_after, tail);
    syn->state_count = after;
    uint8_t state = syn->line_states[ch.first];
    for (uint32_t li = ch.first; li < after; ++li) {
        if (li >= ch.new_after && syn->line_states[li] == state) return true;
        extend_change(syn, li + 1);
        syn->line_states[li] = state;
        if (li + 1 < after && !next_line_state(syn, li, &state)) return false;
    }
    /* The state can propagate past the cached prefix. */
    extend_change(syn, lines);
    return true;
}

struct brace_entry {
    uint32_t line;
    uint32_t fold_depth;
    size_t sym_idx;
    uint8_t sym_kind;
};

static bool next_nonblank_starts_with_brace(const struct wsap_syntax *syn,
                                            size_t li)
{
    for (size_t k = li + 1; k < syn->line_count && k <= li + 4; k++) {
        /* Look ahead without overwriting the caller's current line. */
        struct editor_line line;
        if (!editor_text_line(syn->source, (uint32_t)k, &line)) break;
        for (uint64_t at = 0; at < line.length;) {
            size_t n;
            const char *p = editor_text_span(syn->source, line.start + at, &n);
            if (n > line.length - at) n = (size_t)(line.length - at);
            for (size_t j = 0; j < n; ++j) {
                if (p[j] != ' ' && p[j] != '\t') return p[j] == '{';
            }
            at += n;
        }
    }
    return false;
}

static bool skip_kw_ws(const char *s, uint32_t len, uint32_t *io_pos,
                       const char *kw, size_t kw_len)
{
    uint32_t p = *io_pos;
    if (len - p <= kw_len || memcmp(s + p, kw, kw_len) != 0) {
        return false;
    }
    char after = s[p + kw_len];
    if (after != ' ' && after != '\t') {
        return false;
    }
    p += (uint32_t)kw_len;
    while (p < len && (s[p] == ' ' || s[p] == '\t')) {
        p++;
    }
    *io_pos = p;
    return true;
}

static bool skip_rust_pub(const char *s, uint32_t len, uint32_t *io_pos)
{
    uint32_t p = *io_pos;
    if (len - p < 4 || memcmp(s + p, "pub", 3) != 0) {
        return false;
    }
    if (s[p + 3] == ' ' || s[p + 3] == '\t') {
        p += 3;
    } else if (s[p + 3] == '(') {
        uint32_t j = p + 4;
        while (j < len && s[j] != ')') {
            j++;
        }
        if (j >= len) {
            return false;
        }
        p = j + 1;
        if (p >= len || (s[p] != ' ' && s[p] != '\t')) {
            return false;
        }
    } else {
        return false;
    }
    while (p < len && (s[p] == ' ' || s[p] == '\t')) {
        p++;
    }
    *io_pos = p;
    return true;
}

static bool skip_extern_abi(const char *s, uint32_t len, uint32_t *io_pos)
{
    uint32_t p = *io_pos;
    if (!skip_kw_ws(s, len, &p, "extern", 6)) {
        return false;
    }
    if (p < len && s[p] == '"') {
        p++;
        while (p < len && s[p] != '"') {
            if (s[p] == '\\' && p + 1 < len) {
                p += 2;
            } else {
                p++;
            }
        }
        if (p < len) {
            p++;
        }
        while (p < len && (s[p] == ' ' || s[p] == '\t')) {
            p++;
        }
    }
    *io_pos = p;
    return true;
}

static uint32_t measure_indent(const char *line, uint32_t ll,
                               uint32_t *out_byte_pos)
{
    uint32_t col = 0;
    uint32_t p = 0;
    while (p < ll) {
        if (line[p] == ' ') {
            col++;
            p++;
        } else if (line[p] == '\t') {
            col = (col + 4u) & ~3u;
            p++;
        } else {
            break;
        }
    }
    if (out_byte_pos) {
        *out_byte_pos = p;
    }
    return col;
}

/* --- Lua fallback folds & symbols --- */

enum lua_blk_kind {
    LUA_BLK_FUNC = 0,
    LUA_BLK_IF,
    LUA_BLK_LOOP_HDR,
    LUA_BLK_DO,
    LUA_BLK_REPEAT,
    LUA_BLK_TABLE,
};

struct lua_blk {
    uint32_t start_line;
    uint32_t fold_depth;
    size_t sym_idx;
    uint8_t kind;
};

static void lua_pop_block(struct wsap_syntax *syn, struct lua_blk *stack,
                          size_t *lsp, uint32_t *sym_depth, size_t target_idx,
                          uint32_t end_line)
{
    while (*lsp > target_idx) {
        (*lsp)--;
        struct lua_blk *b = &stack[*lsp];
        if (b->sym_idx != SIZE_MAX) {
            if (*sym_depth > 0) {
                (*sym_depth)--;
            }
            if (b->sym_idx < syn->sym_count &&
                syn->symbols[b->sym_idx].end_line < end_line) {
                syn->symbols[b->sym_idx].end_line = end_line;
            }
        }
        if (*lsp == target_idx) {
            push_fold(syn, b->start_line, end_line, b->fold_depth,
                      WSAP_FOLD_BLOCK);
        }
    }
}

static void extract_lua_folds_and_symbols(struct wsap_syntax *syn)
{
    struct lua_blk stack[256];
    size_t lsp = 0;
    uint32_t sym_depth = 0;
    bool in_cmt = false;
    uint32_t cmt_start = 0;

    for (size_t li = 0; li < syn->line_count; li++) {
        uint32_t ll;
        const char *line = syntax_line(syn, li, &ll);
        if (!line) return;
        uint8_t entry = li < syn->state_count ? syn->line_states[li] : LEX_NORMAL;
        enum lex_mode mode = state_mode(entry);
        uint8_t depth = state_depth(entry);

        bool starts_in_cmt = (mode == LEX_LUA_LONG_CMT);
        if (starts_in_cmt && !in_cmt) {
            in_cmt = true;
            cmt_start = (li > 0) ? (uint32_t)(li - 1) : 0;
        } else if (!starts_in_cmt && in_cmt) {
            push_fold(syn, cmt_start, (uint32_t)(li - 1), (uint32_t)lsp,
                      WSAP_FOLD_COMMENT);
            in_cmt = false;
        }

        uint32_t i = 0;
        if (mode == LEX_LUA_LONG_CMT || mode == LEX_LUA_LONG_STR) {
            if (!scan_lua_long_close(line, ll, &i, depth)) {
                continue;
            }
            mode = LEX_NORMAL;
            depth = 0;
        }

        bool just_saw_local = false;
        uint32_t local_col = 0;
        char prev_ch = 0;

        while (i < ll) {
            char c = line[i];
            if (c == ' ' || c == '\t' || c == '\r') {
                i++;
                continue;
            }
            /* Line or long comments. */
            if (c == '-' && i + 1 < ll && line[i + 1] == '-') {
                uint8_t eq = 0;
                uint32_t open_len = match_lua_long_open(line, ll, i + 2, &eq);
                if (open_len > 0) {
                    i += 2 + open_len;
                    if (!scan_lua_long_close(line, ll, &i, eq)) {
                        break;
                    }
                    continue;
                }
                break;
            }
            /* Long strings. */
            if (c == '[') {
                uint8_t eq = 0;
                uint32_t open_len = match_lua_long_open(line, ll, i, &eq);
                if (open_len > 0) {
                    just_saw_local = false;
                    prev_ch = 0;
                    i += open_len;
                    if (!scan_lua_long_close(line, ll, &i, eq)) {
                        break;
                    }
                    continue;
                }
            }
            /* Short strings. */
            if (c == '"' || c == '\'') {
                just_saw_local = false;
                prev_ch = 0;
                char q = c;
                i++;
                while (i < ll) {
                    if (line[i] == '\\' && i + 1 < ll) {
                        i += 2;
                    } else if (line[i] == q) {
                        i++;
                        break;
                    } else {
                        i++;
                    }
                }
                continue;
            }
            /* Table constructors. */
            if (c == '{') {
                just_saw_local = false;
                prev_ch = c;
                if (lsp < 256) {
                    stack[lsp] = (struct lua_blk){
                        .start_line = (uint32_t)li,
                        .fold_depth = (uint32_t)lsp,
                        .sym_idx = SIZE_MAX,
                        .kind = LUA_BLK_TABLE,
                    };
                    lsp++;
                }
                i++;
                continue;
            }
            if (c == '}') {
                just_saw_local = false;
                prev_ch = c;
                if (lsp > 0 && stack[lsp - 1].kind == LUA_BLK_TABLE) {
                    lua_pop_block(syn, stack, &lsp, &sym_depth, lsp - 1,
                                  (uint32_t)li);
                }
                i++;
                continue;
            }
            /* Identifiers and keywords. */
            if (is_ident_start(c)) {
                uint32_t ws = i++;
                while (i < ll && is_ident_cont(line[i])) {
                    i++;
                }
                uint32_t wl = i - ws;
                const char *w = line + ws;
                bool member_access = (prev_ch == '.' || prev_ch == ':');
                prev_ch = 0;

                if (member_access) {
                    just_saw_local = false;
                    continue;
                }

                if (wl == 5 && memcmp(w, "local", 5) == 0) {
                    just_saw_local = true;
                    local_col = ws;
                    continue;
                }

                bool was_local = just_saw_local;
                just_saw_local = false;

                if (wl == 8 && memcmp(w, "function", 8) == 0) {
                    uint32_t start_col = was_local ? local_col : ws;
                    uint32_t look = i;
                    while (look < ll &&
                           (line[look] == ' ' || line[look] == '\t')) {
                        look++;
                    }
                    size_t sym_idx = SIZE_MAX;
                    if (look < ll && is_ident_start(line[look])) {
                        uint32_t ns = look;
                        look++;
                        while (look < ll &&
                               (is_ident_cont(line[look]) ||
                                line[look] == '.' || line[look] == ':')) {
                            look++;
                        }
                        while (look > ns &&
                               (line[look - 1] == '.' ||
                                line[look - 1] == ':')) {
                            look--;
                        }
                        size_t nl = look - ns;
                        if (nl > 0) {
                            bool is_method =
                                (memchr(line + ns, ':', nl) != NULL);
                            size_t idx = syn->sym_count;
                            push_symbol(syn, line + ns, nl,
                                        is_method ? WSAP_SYM_METHOD
                                                  : WSAP_SYM_FUNCTION,
                                        (uint32_t)li, (uint32_t)li, start_col,
                                        sym_depth);
                            if (syn->sym_count > idx) {
                                sym_idx = idx;
                            }
                        }
                        i = look;
                    }
                    if (lsp < 256) {
                        stack[lsp] = (struct lua_blk){
                            .start_line = (uint32_t)li,
                            .fold_depth = (uint32_t)lsp,
                            .sym_idx = sym_idx,
                            .kind = LUA_BLK_FUNC,
                        };
                        lsp++;
                        if (sym_idx != SIZE_MAX) {
                            sym_depth++;
                        }
                    }
                } else if (wl == 2 && memcmp(w, "if", 2) == 0) {
                    if (lsp < 256) {
                        stack[lsp] = (struct lua_blk){
                            .start_line = (uint32_t)li,
                            .fold_depth = (uint32_t)lsp,
                            .sym_idx = SIZE_MAX,
                            .kind = LUA_BLK_IF,
                        };
                        lsp++;
                    }
                } else if ((wl == 3 && memcmp(w, "for", 3) == 0) ||
                           (wl == 5 && memcmp(w, "while", 5) == 0)) {
                    if (lsp < 256) {
                        stack[lsp] = (struct lua_blk){
                            .start_line = (uint32_t)li,
                            .fold_depth = (uint32_t)lsp,
                            .sym_idx = SIZE_MAX,
                            .kind = LUA_BLK_LOOP_HDR,
                        };
                        lsp++;
                    }
                } else if (wl == 2 && memcmp(w, "do", 2) == 0) {
                    if (lsp > 0 && stack[lsp - 1].kind == LUA_BLK_LOOP_HDR) {
                        stack[lsp - 1].kind = LUA_BLK_DO;
                    } else if (lsp < 256) {
                        stack[lsp] = (struct lua_blk){
                            .start_line = (uint32_t)li,
                            .fold_depth = (uint32_t)lsp,
                            .sym_idx = SIZE_MAX,
                            .kind = LUA_BLK_DO,
                        };
                        lsp++;
                    }
                } else if (wl == 6 && memcmp(w, "repeat", 6) == 0) {
                    if (lsp < 256) {
                        stack[lsp] = (struct lua_blk){
                            .start_line = (uint32_t)li,
                            .fold_depth = (uint32_t)lsp,
                            .sym_idx = SIZE_MAX,
                            .kind = LUA_BLK_REPEAT,
                        };
                        lsp++;
                    }
                } else if (wl == 5 && memcmp(w, "until", 5) == 0) {
                    for (size_t k = lsp; k > 0; k--) {
                        uint8_t bk = stack[k - 1].kind;
                        if (bk == LUA_BLK_REPEAT) {
                            lua_pop_block(syn, stack, &lsp, &sym_depth, k - 1,
                                          (uint32_t)li);
                            break;
                        }
                        if (bk == LUA_BLK_FUNC) {
                            break;
                        }
                    }
                } else if (wl == 3 && memcmp(w, "end", 3) == 0) {
                    for (size_t k = lsp; k > 0; k--) {
                        uint8_t bk = stack[k - 1].kind;
                        if (bk != LUA_BLK_TABLE && bk != LUA_BLK_REPEAT) {
                            lua_pop_block(syn, stack, &lsp, &sym_depth, k - 1,
                                          (uint32_t)li);
                            break;
                        }
                    }
                }
                continue;
            }

            just_saw_local = false;
            prev_ch = c;
            i++;
        }
    }

    if (in_cmt && syn->line_count > 0) {
        push_fold(syn, cmt_start, (uint32_t)(syn->line_count - 1),
                  (uint32_t)lsp, WSAP_FOLD_COMMENT);
    }
}

/* --- Python / YAML O(N) indentation-based folds & symbols --- */

struct py_sym_frame {
    uint32_t indent;
    size_t sym_idx;
    uint8_t kind;
};

struct indent_fold_frame {
    uint32_t start_line;
    uint32_t indent;
    uint32_t fold_depth;
    size_t sym_idx;
};

static char scan_python_line_structure(const char *line, uint32_t ll,
                                       uint32_t start_pos,
                                       uint32_t *io_paren_depth)
{
    char last_sig = 0;
    uint32_t i = start_pos;
    while (i < ll) {
        char c = line[i];
        if (c == ' ' || c == '\t' || c == '\r') {
            i++;
            continue;
        }
        if (c == '#') {
            break;
        }
        if (c == '"' || c == '\'') {
            if (i + 2 < ll && line[i + 1] == c && line[i + 2] == c) {
                i += 3;
                while (i < ll) {
                    if (line[i] == '\\' && i + 1 < ll) {
                        i += 2;
                    } else if (i + 2 < ll && line[i] == c &&
                               line[i + 1] == c && line[i + 2] == c) {
                        i += 3;
                        break;
                    } else {
                        i++;
                    }
                }
                last_sig = c;
                continue;
            }
            char q = c;
            i++;
            while (i < ll) {
                if (line[i] == '\\' && i + 1 < ll) {
                    i += 2;
                } else if (line[i] == q) {
                    i++;
                    break;
                } else {
                    i++;
                }
            }
            last_sig = q;
            continue;
        }
        if (c == '(' || c == '[' || c == '{') {
            (*io_paren_depth)++;
        } else if ((c == ')' || c == ']' || c == '}') && *io_paren_depth > 0) {
            (*io_paren_depth)--;
        }
        last_sig = c;
        i++;
    }
    return last_sig;
}

static bool yaml_line_ends_colon(const char *line, uint32_t ll, uint32_t p)
{
    char last_sig = 0;
    char quote = 0;
    for (uint32_t i = p; i < ll; i++) {
        char c = line[i];
        if (quote) {
            if (c == '\\' && i + 1 < ll) {
                i++;
            } else if (c == quote) {
                quote = 0;
                last_sig = c;
            }
            continue;
        }
        if (c == '#' && (i == p || line[i - 1] == ' ' || line[i - 1] == '\t')) {
            break;
        }
        if (c == '"' || c == '\'') {
            quote = c;
            last_sig = c;
            continue;
        }
        if (c != ' ' && c != '\t' && c != '\r') {
            last_sig = c;
        }
    }
    return last_sig == ':';
}

/* A simple binding starts with a name followed by '=' or a type annotation.
 * Exclude comparisons, assignment expressions, and attribute assignments. */
static void extract_python_binding(struct wsap_syntax *syn, const char *line,
                                   uint32_t len, uint32_t start,
                                   uint32_t line_idx, uint32_t depth)
{
    if (!is_ident_start(line[start])) return;
    uint32_t end = start + 1;
    while (end < len && is_ident_cont(line[end])) end++;
    uint32_t op = end;
    while (op < len && (line[op] == ' ' || line[op] == '\t')) op++;
    if (op == len || (line[op] != '=' && line[op] != ':')) return;
    if (op + 1 < len && line[op + 1] == '=') return;
    if (line[op] == ':' && op + 1 == len) return;
    if (word_in_list(line + start, end - start, KW_PYTHON, false)) return;
    uint8_t kind = is_all_caps_ident(line + start, end - start)
        ? WSAP_SYM_CONSTANT : WSAP_SYM_VARIABLE;
    push_symbol(syn, line + start, end - start, kind, line_idx, line_idx, start, depth);
}

static void extract_indent_folds_and_symbols(struct wsap_syntax *syn)
{
    struct py_sym_frame sym_stack[128];
    size_t ssp = 0;
    struct indent_fold_frame fold_stack[128];
    size_t fsp = 0;
    bool is_python = (syn->lang == WSAP_LANG_PYTHON);
    uint32_t last_content_line = 0;
    uint32_t paren_depth = 0;
    uint32_t paren_open_line = 0;
    uint32_t paren_open_indent = 0;
    size_t paren_open_sym_idx = SIZE_MAX;

    for (size_t li = 0; li < syn->line_count; li++) {
        uint32_t ll;
        const char *line = syntax_line(syn, li, &ll);
        if (!line) return;
        uint8_t entry = li < syn->state_count ? syn->line_states[li] : LEX_NORMAL;
        enum lex_mode mode = state_mode(entry);

        if (mode != LEX_NORMAL) {
            last_content_line = (uint32_t)li;
            if (is_python &&
                (mode == LEX_TRIPLE_DQ || mode == LEX_TRIPLE_SQ)) {
                char q = (mode == LEX_TRIPLE_DQ) ? '"' : '\'';
                uint32_t i = 0;
                bool closed = false;
                while (i < ll) {
                    if (line[i] == '\\' && i + 1 < ll) {
                        i += 2;
                    } else if (i + 2 < ll && line[i] == q &&
                               line[i + 1] == q && line[i + 2] == q) {
                        i += 3;
                        closed = true;
                        break;
                    } else {
                        i++;
                    }
                }
                if (closed) {
                    (void)scan_python_line_structure(line, ll, i, &paren_depth);
                }
            }
            continue;
        }

        uint32_t p = 0;
        uint32_t ind = measure_indent(line, ll, &p);
        if (p == ll) {
            continue;
        }
        if (line[p] == '#') {
            if ((fsp > 0 && ind > fold_stack[fsp - 1].indent) ||
                (ssp > 0 && ind > sym_stack[ssp - 1].indent)) {
                last_content_line = (uint32_t)li;
            }
            continue;
        }

        uint32_t entry_paren = paren_depth;
        size_t line_sym_idx = SIZE_MAX;

        if (entry_paren == 0) {
            while (fsp > 0 && fold_stack[fsp - 1].indent >= ind) {
                fsp--;
                struct indent_fold_frame *f = &fold_stack[fsp];
                if (last_content_line > f->start_line) {
                    push_fold(syn, f->start_line, last_content_line,
                              f->fold_depth, WSAP_FOLD_BLOCK);
                    if (f->sym_idx != SIZE_MAX && f->sym_idx < syn->sym_count &&
                        syn->symbols[f->sym_idx].end_line < last_content_line) {
                        syn->symbols[f->sym_idx].end_line = last_content_line;
                    }
                }
            }
            while (ssp > 0 && sym_stack[ssp - 1].indent >= ind) {
                ssp--;
                size_t si = sym_stack[ssp].sym_idx;
                if (si < syn->sym_count &&
                    syn->symbols[si].end_line < last_content_line) {
                    syn->symbols[si].end_line = last_content_line;
                }
            }

            if (is_python) {
                uint32_t q = p;
                (void)skip_kw_ws(line, ll, &q, "async", 5);
                uint8_t sk = WSAP_SYM_FUNCTION;
                bool is_decl = false;
                if (skip_kw_ws(line, ll, &q, "def", 3)) {
                    is_decl = true;
                    sk = (ssp > 0 && sym_stack[ssp - 1].kind == WSAP_SYM_CLASS)
                             ? WSAP_SYM_METHOD
                             : WSAP_SYM_FUNCTION;
                } else if (skip_kw_ws(line, ll, &q, "class", 5)) {
                    is_decl = true;
                    sk = WSAP_SYM_CLASS;
                }
                if (is_decl && q < ll && is_ident_start(line[q])) {
                    uint32_t ns = q++;
                    while (q < ll && is_ident_cont(line[q])) {
                        q++;
                    }
                    size_t idx = syn->sym_count;
                    push_symbol(syn, line + ns, q - ns, sk, (uint32_t)li,
                                (uint32_t)li, p, (uint32_t)ssp);
                    if (syn->sym_count > idx) {
                        line_sym_idx = idx;
                        if (ssp < 128) {
                            sym_stack[ssp++] = (struct py_sym_frame){
                                .indent = ind,
                                .sym_idx = idx,
                                .kind = sk,
                            };
                        }
                    }
                } else if (!is_decl) {
                    bool class_body = ssp && fsp && sym_stack[ssp - 1].kind == WSAP_SYM_CLASS &&
                                      fold_stack[fsp - 1].sym_idx == sym_stack[ssp - 1].sym_idx;
                    if (ind == 0 || class_body) {
                        extract_python_binding(syn, line, ll, p, (uint32_t)li, (uint32_t)ssp);
                    }
                }
            }
        }

        bool opens_fold = false;
        uint32_t fold_start = (uint32_t)li;
        uint32_t fold_ind = ind;
        size_t fold_sym = line_sym_idx;

        if (is_python) {
            char last_sig =
                scan_python_line_structure(line, ll, p, &paren_depth);
            if (entry_paren == 0 && paren_depth > 0) {
                paren_open_line = (uint32_t)li;
                paren_open_indent = ind;
                paren_open_sym_idx = line_sym_idx;
            } else if (entry_paren > 0 && paren_depth == 0) {
                if (last_sig == ':') {
                    opens_fold = true;
                    fold_start = paren_open_line;
                    fold_ind = paren_open_indent;
                    fold_sym = paren_open_sym_idx;
                }
                paren_open_sym_idx = SIZE_MAX;
            } else if (entry_paren == 0 && paren_depth == 0 &&
                       last_sig == ':') {
                opens_fold = true;
            }
        } else {
            opens_fold = yaml_line_ends_colon(line, ll, p);
        }

        if (opens_fold && fsp < 128) {
            fold_stack[fsp] = (struct indent_fold_frame){
                .start_line = fold_start,
                .indent = fold_ind,
                .fold_depth = (uint32_t)fsp,
                .sym_idx = fold_sym,
            };
            fsp++;
        }

        last_content_line = (uint32_t)li;
    }

    while (fsp > 0) {
        fsp--;
        struct indent_fold_frame *f = &fold_stack[fsp];
        if (last_content_line > f->start_line) {
            push_fold(syn, f->start_line, last_content_line, f->fold_depth,
                      WSAP_FOLD_BLOCK);
            if (f->sym_idx != SIZE_MAX && f->sym_idx < syn->sym_count &&
                syn->symbols[f->sym_idx].end_line < last_content_line) {
                syn->symbols[f->sym_idx].end_line = last_content_line;
            }
        }
    }
    while (ssp > 0) {
        ssp--;
        size_t si = sym_stack[ssp].sym_idx;
        if (si < syn->sym_count &&
            syn->symbols[si].end_line < last_content_line) {
            syn->symbols[si].end_line = last_content_line;
        }
    }
}

/* --- Brace-delimited & line-oriented fallback folds & symbols --- */

static uint32_t find_c_code_len(const char *s, uint32_t len)
{
    char quote = 0;
    for (uint32_t i = 0; i < len; i++) {
        char c = s[i];
        if (quote) {
            if (c == '\\' && i + 1 < len) {
                i++;
            } else if (c == quote) {
                quote = 0;
            }
            continue;
        }
        if (c == '"' || c == '\'') {
            quote = c;
            continue;
        }
        if (c == '/' && i + 1 < len && s[i + 1] == '/') {
            return i;
        }
        if (c == '/' && i + 1 < len && s[i + 1] == '*') {
            return i;
        }
    }
    return len;
}

static bool extract_brace_line_symbol(struct wsap_syntax *syn, size_t li,
                                      const char *line, uint32_t ll, uint32_t p,
                                      size_t sp,
                                      const struct brace_entry *stack,
                                      uint32_t sym_depth, size_t *out_sym_idx,
                                      uint8_t *out_sym_kind,
                                      bool *out_expects_brace)
{
    const char *rest = line + p;
    uint32_t rlen = ll - p;
    if (rlen == 0) {
        return false;
    }

    enum wsap_lang lang = syn->lang;
    bool in_class_body =
        (sp > 0 && stack[sp - 1].sym_idx != SIZE_MAX &&
         (stack[sp - 1].sym_kind == WSAP_SYM_CLASS ||
          stack[sp - 1].sym_kind == WSAP_SYM_STRUCT));
    bool in_container_body =
        (sp > 0 && stack[sp - 1].sym_idx != SIZE_MAX &&
         (stack[sp - 1].sym_kind == WSAP_SYM_CLASS ||
          stack[sp - 1].sym_kind == WSAP_SYM_STRUCT ||
          stack[sp - 1].sym_kind == WSAP_SYM_INTERFACE ||
          stack[sp - 1].sym_kind == WSAP_SYM_MODULE));

    if (!is_ident_start(rest[0]) &&
        !(lang == WSAP_LANG_CPP && in_class_body && rest[0] == '~')) {
        return false;
    }

    const char *name = NULL;
    size_t name_len = 0;
    uint8_t kind = WSAP_SYM_FUNCTION;
    bool expects_brace = true;

    if (lang == WSAP_LANG_RUST) {
        uint32_t q = 0;
        for (int guard = 0; guard < 8; guard++) {
            uint32_t before = q;
            (void)skip_rust_pub(rest, rlen, &q);
            (void)skip_kw_ws(rest, rlen, &q, "default", 7);
            (void)skip_kw_ws(rest, rlen, &q, "async", 5);
            (void)skip_kw_ws(rest, rlen, &q, "unsafe", 6);
            (void)skip_kw_ws(rest, rlen, &q, "const", 5);
            (void)skip_extern_abi(rest, rlen, &q);
            if (q == before) {
                break;
            }
        }
        bool matched = false;
        if (skip_kw_ws(rest, rlen, &q, "fn", 2)) {
            kind = (sp > 0 && stack[sp - 1].sym_idx != SIZE_MAX &&
                    stack[sp - 1].sym_kind == WSAP_SYM_INTERFACE)
                       ? WSAP_SYM_METHOD
                       : WSAP_SYM_FUNCTION;
            matched = true;
        } else if (skip_kw_ws(rest, rlen, &q, "struct", 6)) {
            kind = WSAP_SYM_STRUCT;
            matched = true;
        } else if (skip_kw_ws(rest, rlen, &q, "enum", 4)) {
            kind = WSAP_SYM_ENUM;
            matched = true;
        } else if (skip_kw_ws(rest, rlen, &q, "trait", 5)) {
            kind = WSAP_SYM_INTERFACE;
            matched = true;
        } else if (skip_kw_ws(rest, rlen, &q, "mod", 3)) {
            kind = WSAP_SYM_MODULE;
            matched = true;
        } else if (skip_kw_ws(rest, rlen, &q, "type", 4)) {
            kind = WSAP_SYM_TYPE;
            expects_brace = false;
            matched = true;
        }
        if (matched && q < rlen && is_ident_start(rest[q])) {
            uint32_t ns = q++;
            while (q < rlen && is_ident_cont(rest[q])) {
                q++;
            }
            name = rest + ns;
            name_len = q - ns;
        }
    } else if (lang == WSAP_LANG_GO) {
        uint32_t q = 0;
        if (skip_kw_ws(rest, rlen, &q, "func", 4)) {
            if (q < rlen && rest[q] == '(') {
                int pdepth = 1;
                q++;
                while (q < rlen && pdepth > 0) {
                    if (rest[q] == '(') pdepth++;
                    else if (rest[q] == ')') pdepth--;
                    q++;
                }
                while (q < rlen && (rest[q] == ' ' || rest[q] == '\t')) {
                    q++;
                }
                kind = WSAP_SYM_METHOD;
            } else {
                kind = WSAP_SYM_FUNCTION;
            }
            if (q < rlen && is_ident_start(rest[q])) {
                uint32_t ns = q++;
                while (q < rlen && is_ident_cont(rest[q])) {
                    q++;
                }
                name = rest + ns;
                name_len = q - ns;
            }
        } else if (skip_kw_ws(rest, rlen, &q, "type", 4)) {
            if (q < rlen && is_ident_start(rest[q])) {
                uint32_t ns = q++;
                while (q < rlen && is_ident_cont(rest[q])) {
                    q++;
                }
                name = rest + ns;
                name_len = q - ns;
                while (q < rlen && (rest[q] == ' ' || rest[q] == '\t')) {
                    q++;
                }
                if (q < rlen && rest[q] == '[') {
                    int bdepth = 1;
                    q++;
                    while (q < rlen && bdepth > 0) {
                        if (rest[q] == '[') bdepth++;
                        else if (rest[q] == ']') bdepth--;
                        q++;
                    }
                    while (q < rlen && (rest[q] == ' ' || rest[q] == '\t')) {
                        q++;
                    }
                }
                if (rlen - q >= 6 && memcmp(rest + q, "struct", 6) == 0 &&
                    (q + 6 == rlen || !is_ident_cont(rest[q + 6]))) {
                    kind = WSAP_SYM_STRUCT;
                    expects_brace = true;
                } else if (rlen - q >= 9 &&
                           memcmp(rest + q, "interface", 9) == 0 &&
                           (q + 9 == rlen || !is_ident_cont(rest[q + 9]))) {
                    kind = WSAP_SYM_INTERFACE;
                    expects_brace = true;
                } else {
                    kind = WSAP_SYM_TYPE;
                    expects_brace = false;
                }
            }
        }
    } else if (lang == WSAP_LANG_ZIG) {
        uint32_t q = 0;
        for (int guard = 0; guard < 6; guard++) {
            uint32_t before = q;
            (void)skip_kw_ws(rest, rlen, &q, "pub", 3);
            (void)skip_kw_ws(rest, rlen, &q, "export", 6);
            (void)skip_extern_abi(rest, rlen, &q);
            (void)skip_kw_ws(rest, rlen, &q, "inline", 6);
            (void)skip_kw_ws(rest, rlen, &q, "noinline", 8);
            if (q == before) {
                break;
            }
        }
        if (skip_kw_ws(rest, rlen, &q, "fn", 2)) {
            if (q < rlen && is_ident_start(rest[q])) {
                uint32_t ns = q++;
                while (q < rlen && is_ident_cont(rest[q])) {
                    q++;
                }
                name = rest + ns;
                name_len = q - ns;
                kind = (sp > 0 && stack[sp - 1].sym_idx != SIZE_MAX &&
                        (stack[sp - 1].sym_kind == WSAP_SYM_STRUCT ||
                         stack[sp - 1].sym_kind == WSAP_SYM_ENUM))
                           ? WSAP_SYM_METHOD
                           : WSAP_SYM_FUNCTION;
            }
        } else if (skip_kw_ws(rest, rlen, &q, "const", 5)) {
            if (q < rlen && is_ident_start(rest[q])) {
                uint32_t ns = q++;
                while (q < rlen && is_ident_cont(rest[q])) {
                    q++;
                }
                uint32_t nl = q - ns;
                while (q < rlen && (rest[q] == ' ' || rest[q] == '\t')) {
                    q++;
                }
                if (q < rlen && rest[q] == '=') {
                    q++;
                    while (q < rlen && (rest[q] == ' ' || rest[q] == '\t')) {
                        q++;
                    }
                    (void)skip_kw_ws(rest, rlen, &q, "packed", 6);
                    (void)skip_kw_ws(rest, rlen, &q, "extern", 6);
                    if (rlen - q >= 6 && memcmp(rest + q, "struct", 6) == 0 &&
                        (q + 6 == rlen || !is_ident_cont(rest[q + 6]))) {
                        name = rest + ns;
                        name_len = nl;
                        kind = WSAP_SYM_STRUCT;
                    } else if (rlen - q >= 4 &&
                               memcmp(rest + q, "enum", 4) == 0 &&
                               (q + 4 == rlen || !is_ident_cont(rest[q + 4]))) {
                        name = rest + ns;
                        name_len = nl;
                        kind = WSAP_SYM_ENUM;
                    } else if (rlen - q >= 5 &&
                               memcmp(rest + q, "union", 5) == 0 &&
                               (q + 5 == rlen || !is_ident_cont(rest[q + 5]))) {
                        name = rest + ns;
                        name_len = nl;
                        kind = WSAP_SYM_STRUCT;
                    }
                }
            }
        }
    } else if (lang == WSAP_LANG_JS || lang == WSAP_LANG_TS) {
        uint32_t q = 0;
        for (int guard = 0; guard < 6; guard++) {
            uint32_t before = q;
            (void)skip_kw_ws(rest, rlen, &q, "export", 6);
            (void)skip_kw_ws(rest, rlen, &q, "default", 7);
            (void)skip_kw_ws(rest, rlen, &q, "declare", 7);
            (void)skip_kw_ws(rest, rlen, &q, "abstract", 8);
            (void)skip_kw_ws(rest, rlen, &q, "async", 5);
            if (q == before) {
                break;
            }
        }
        bool matched = false;
        if (rlen - q >= 9 && memcmp(rest + q, "function", 8) == 0 &&
            (rest[q + 8] == ' ' || rest[q + 8] == '\t' || rest[q + 8] == '*')) {
            q += 8;
            while (q < rlen &&
                   (rest[q] == ' ' || rest[q] == '\t' || rest[q] == '*')) {
                q++;
            }
            kind = WSAP_SYM_FUNCTION;
            matched = true;
        } else if (skip_kw_ws(rest, rlen, &q, "class", 5)) {
            kind = WSAP_SYM_CLASS;
            matched = true;
        } else if (lang == WSAP_LANG_TS &&
                   skip_kw_ws(rest, rlen, &q, "interface", 9)) {
            kind = WSAP_SYM_INTERFACE;
            matched = true;
        } else if (lang == WSAP_LANG_TS &&
                   skip_kw_ws(rest, rlen, &q, "enum", 4)) {
            kind = WSAP_SYM_ENUM;
            matched = true;
        } else if (lang == WSAP_LANG_TS &&
                   skip_kw_ws(rest, rlen, &q, "type", 4)) {
            kind = WSAP_SYM_TYPE;
            expects_brace = false;
            matched = true;
        } else if (lang == WSAP_LANG_TS &&
                   (skip_kw_ws(rest, rlen, &q, "namespace", 9) ||
                    skip_kw_ws(rest, rlen, &q, "module", 6))) {
            kind = WSAP_SYM_MODULE;
            matched = true;
        }
        if (matched && q < rlen && is_ident_start(rest[q])) {
            uint32_t ns = q++;
            while (q < rlen && is_ident_cont(rest[q])) {
                q++;
            }
            name = rest + ns;
            name_len = q - ns;
        } else if (!matched && in_class_body) {
            /* Class method heuristic inside JS/TS class bodies. */
            uint32_t mq = 0;
            for (int guard = 0; guard < 8; guard++) {
                uint32_t before = mq;
                (void)skip_kw_ws(rest, rlen, &mq, "public", 6);
                (void)skip_kw_ws(rest, rlen, &mq, "private", 7);
                (void)skip_kw_ws(rest, rlen, &mq, "protected", 9);
                (void)skip_kw_ws(rest, rlen, &mq, "static", 6);
                (void)skip_kw_ws(rest, rlen, &mq, "readonly", 8);
                (void)skip_kw_ws(rest, rlen, &mq, "override", 8);
                (void)skip_kw_ws(rest, rlen, &mq, "abstract", 8);
                (void)skip_kw_ws(rest, rlen, &mq, "async", 5);
                (void)skip_kw_ws(rest, rlen, &mq, "get", 3);
                (void)skip_kw_ws(rest, rlen, &mq, "set", 3);
                if (mq == before) {
                    break;
                }
            }
            if (mq < rlen && rest[mq] == '*') {
                mq++;
                while (mq < rlen && (rest[mq] == ' ' || rest[mq] == '\t')) {
                    mq++;
                }
            }
            if (mq < rlen && is_ident_start(rest[mq])) {
                uint32_t ns = mq++;
                while (mq < rlen && is_ident_cont(rest[mq])) {
                    mq++;
                }
                size_t nl = mq - ns;
                if (!word_in_list(rest + ns, nl, KW_JS, false) &&
                    !(lang == WSAP_LANG_TS &&
                      word_in_list(rest + ns, nl, KW_TS, false))) {
                    uint32_t look = mq;
                    while (look < rlen &&
                           (rest[look] == ' ' || rest[look] == '\t')) {
                        look++;
                    }
                    if (look < rlen && rest[look] == '<') {
                        int ad = 1;
                        look++;
                        while (look < rlen && ad > 0) {
                            if (rest[look] == '<') ad++;
                            else if (rest[look] == '>') ad--;
                            look++;
                        }
                        while (look < rlen &&
                               (rest[look] == ' ' || rest[look] == '\t')) {
                            look++;
                        }
                    }
                    if (look < rlen && rest[look] == '(') {
                        uint32_t clen = find_c_code_len(rest, rlen);
                        const char *lb =
                            (look < clen)
                                ? memchr(rest + look, '{', clen - look)
                                : NULL;
                        const char *sc =
                            (look < clen)
                                ? memchr(rest + look, ';', clen - look)
                                : NULL;
                        bool has_body = (lb != NULL && (!sc || lb < sc)) ||
                                        (!sc &&
                                         next_nonblank_starts_with_brace(syn,
                                                                         li));
                        if (has_body) {
                            name = rest + ns;
                            name_len = nl;
                            kind = WSAP_SYM_METHOD;
                        }
                    }
                }
            }
        }
    } else if (lang == WSAP_LANG_C || lang == WSAP_LANG_CPP) {
        uint32_t q = 0;
        (void)skip_kw_ws(rest, rlen, &q, "typedef", 7);
        bool matched_type = false;
        uint8_t tk = WSAP_SYM_STRUCT;
        if (lang == WSAP_LANG_CPP &&
            skip_kw_ws(rest, rlen, &q, "namespace", 9)) {
            tk = WSAP_SYM_MODULE;
            matched_type = true;
        } else if (skip_kw_ws(rest, rlen, &q, "struct", 6) ||
                   skip_kw_ws(rest, rlen, &q, "union", 5)) {
            tk = WSAP_SYM_STRUCT;
            matched_type = true;
        } else if (skip_kw_ws(rest, rlen, &q, "enum", 4)) {
            if (lang == WSAP_LANG_CPP) {
                if (!skip_kw_ws(rest, rlen, &q, "class", 5)) {
                    (void)skip_kw_ws(rest, rlen, &q, "struct", 6);
                }
            }
            tk = WSAP_SYM_ENUM;
            matched_type = true;
        } else if (lang == WSAP_LANG_CPP &&
                   skip_kw_ws(rest, rlen, &q, "class", 5)) {
            tk = WSAP_SYM_CLASS;
            matched_type = true;
        }

        if (matched_type && q < rlen && is_ident_start(rest[q])) {
            uint32_t ns = q++;
            while (q < rlen &&
                   (is_ident_cont(rest[q]) ||
                    (lang == WSAP_LANG_CPP && rest[q] == ':'))) {
                q++;
            }
            while (q > ns && rest[q - 1] == ':') {
                q--;
            }
            size_t nl = q - ns;
            uint32_t clen = find_c_code_len(rest, rlen);
            uint32_t after = q;
            while (after < clen &&
                   (rest[after] == ' ' || rest[after] == '\t')) {
                after++;
            }
            if (lang == WSAP_LANG_CPP && clen - after >= 5 &&
                memcmp(rest + after, "final", 5) == 0 &&
                (after + 5 == clen || !is_ident_cont(rest[after + 5]))) {
                after += 5;
                while (after < clen &&
                       (rest[after] == ' ' || rest[after] == '\t')) {
                    after++;
                }
            }
            bool is_def = false;
            if (after < clen && rest[after] == '{') {
                is_def = true;
            } else if (lang == WSAP_LANG_CPP && tk != WSAP_SYM_MODULE &&
                       after < clen && rest[after] == ':') {
                const char *sc = memchr(rest + after, ';', clen - after);
                const char *lb = memchr(rest + after, '{', clen - after);
                if ((lb && (!sc || lb < sc)) ||
                    (!sc && next_nonblank_starts_with_brace(syn, li))) {
                    is_def = true;
                }
            } else if (after == clen &&
                       next_nonblank_starts_with_brace(syn, li)) {
                is_def = true;
            }
            if (is_def && nl > 0) {
                name = rest + ns;
                name_len = nl;
                kind = tk;
            }
        }

        if (!name && (sp == 0 || (lang == WSAP_LANG_CPP && in_container_body))) {
            uint32_t clen = find_c_code_len(rest, rlen);
            const char *lp = memchr(rest, '(', clen);
            if (lp && lp > rest) {
                const char *lb = memchr(lp, '{', (size_t)(rest + clen - lp));
                const char *sc =
                    memchr(rest, ';', lb ? (size_t)(lb - rest) : clen);
                const char *eq = memchr(rest, '=', (size_t)(lp - rest));
                bool has_body = false;
                if (lb && !sc) {
                    has_body = true;
                } else if (!sc && !lb &&
                           next_nonblank_starts_with_brace(syn, li)) {
                    const char *rp =
                        memchr(lp, ')', (size_t)(rest + clen - lp));
                    if (rp) {
                        has_body = true;
                    }
                }
                if (has_body && !eq) {
                    const char *ne = lp;
                    while (ne > rest && isspace((unsigned char)ne[-1])) {
                        ne--;
                    }
                    const char *ns = ne;
                    while (ns > rest &&
                           (is_ident_cont(ns[-1]) || ns[-1] == ':' ||
                            (lang == WSAP_LANG_CPP && ns[-1] == '~'))) {
                        ns--;
                    }
                    size_t nl = (size_t)(ne - ns);
                    bool ok_pos =
                        (ns > rest) ||
                        (lang == WSAP_LANG_CPP && in_class_body) ||
                        (sp == 0 && !is_all_caps_ident(ns, nl));
                    if (nl > 0 && ok_pos &&
                        !word_in_list(ns, nl, KW_C, false) &&
                        !word_in_list(ns, nl, KW_CPP, false)) {
                        name = ns;
                        name_len = nl;
                        kind = (lang == WSAP_LANG_CPP && in_class_body)
                                   ? WSAP_SYM_METHOD
                                   : WSAP_SYM_FUNCTION;
                    }
                }
            }
        }
    }

    if (!name || name_len == 0) {
        return false;
    }

    size_t idx = syn->sym_count;
    push_symbol(syn, name, name_len, kind, (uint32_t)li, (uint32_t)li, p,
                sym_depth);
    if (syn->sym_count > idx) {
        *out_sym_idx = idx;
        *out_sym_kind = kind;
        *out_expects_brace = expects_brace;
        return true;
    }
    return false;
}

static bool lang_uses_brace_folding(enum wsap_lang lang)
{
    switch (lang) {
    case WSAP_LANG_C:
    case WSAP_LANG_CPP:
    case WSAP_LANG_RUST:
    case WSAP_LANG_JS:
    case WSAP_LANG_TS:
    case WSAP_LANG_GO:
    case WSAP_LANG_ZIG:
    case WSAP_LANG_JSON:
    case WSAP_LANG_CSS:
    case WSAP_LANG_SHELL:
    case WSAP_LANG_SQL:
    case WSAP_LANG_PLAIN:
        return true;
    default:
        return false;
    }
}

static bool lang_has_brace_symbols(enum wsap_lang lang)
{
    return lang == WSAP_LANG_C || lang == WSAP_LANG_CPP ||
           lang == WSAP_LANG_RUST || lang == WSAP_LANG_GO ||
           lang == WSAP_LANG_ZIG || lang == WSAP_LANG_JS ||
           lang == WSAP_LANG_TS;
}

static void extract_brace_folds_and_symbols(struct wsap_syntax *syn)
{
    struct brace_entry stack[128];
    size_t sp = 0;
    uint32_t sym_depth = 0;
    size_t pending_sym_idx = SIZE_MAX;
    uint8_t pending_sym_kind = WSAP_SYM_FUNCTION;
    uint32_t pending_sym_line = 0;
    bool in_cmt = false;
    uint32_t cmt_start = 0;
    bool in_md_fence = false;

    bool do_braces = lang_uses_brace_folding(syn->lang);
    bool do_brace_syms = lang_has_brace_symbols(syn->lang);
    bool has_c_cmt = lang_has_c_comments(syn->lang);
    bool has_sl = lang_has_slash_slash(syn->lang);
    bool has_hash = lang_has_hash_comment(syn->lang);
    bool has_bt = (syn->lang == WSAP_LANG_JS || syn->lang == WSAP_LANG_TS ||
                   syn->lang == WSAP_LANG_GO);
    bool bt_esc = (syn->lang != WSAP_LANG_GO);
    bool nested_cmt = (syn->lang == WSAP_LANG_RUST);

    for (size_t li = 0; li < syn->line_count; li++) {
        uint32_t ll;
        const char *line = syntax_line(syn, li, &ll);
        if (!line) return;
        uint8_t entry = li < syn->state_count ? syn->line_states[li] : LEX_NORMAL;
        enum lex_mode mode = state_mode(entry);
        uint8_t cdepth = state_depth(entry);

        bool starts_in_cmt =
            (mode == LEX_BLOCK_CMT || mode == LEX_HTML_CMT);
        if (starts_in_cmt && !in_cmt) {
            in_cmt = true;
            cmt_start = (li > 0) ? (uint32_t)(li - 1) : 0;
        } else if (!starts_in_cmt && in_cmt) {
            push_fold(syn, cmt_start, (uint32_t)(li - 1), (uint32_t)sp,
                      WSAP_FOLD_COMMENT);
            in_cmt = false;
        }

        if (mode == LEX_NORMAL) {
            uint32_t p = 0;
            while (p < ll && (line[p] == ' ' || line[p] == '\t')) {
                p++;
            }

            if (pending_sym_idx != SIZE_MAX && (uint32_t)li > pending_sym_line &&
                p < ll && line[p] != '{') {
                pending_sym_idx = SIZE_MAX;
            }

            if (syn->lang == WSAP_LANG_MARKDOWN) {
                if (p + 2 < ll && line[p] == '`' && line[p + 1] == '`' &&
                    line[p + 2] == '`') {
                    in_md_fence = !in_md_fence;
                } else if (!in_md_fence && p < ll && line[p] == '#') {
                    uint32_t lvl = 0;
                    while (p + lvl < ll && line[p + lvl] == '#') lvl++;
                    if (p + lvl < ll && line[p + lvl] == ' ') {
                        push_symbol(syn, line + p + lvl + 1,
                                    ll - (p + lvl + 1), WSAP_SYM_HEADING,
                                    (uint32_t)li, (uint32_t)li, p,
                                    lvl > 0 ? lvl - 1 : 0);
                    }
                }
                continue;
            } else if (syn->lang == WSAP_LANG_TOML) {
                if (p < ll && line[p] == '[') {
                    uint32_t s = p + 1;
                    if (s < ll && line[s] == '[') s++;
                    uint32_t end = s;
                    while (end < ll && line[end] != ']') end++;
                    if (end > s) {
                        push_symbol(syn, line + s, end - s, WSAP_SYM_SECTION,
                                    (uint32_t)li, (uint32_t)li, p, 0);
                    }
                }
                continue;
            } else if (syn->lang == WSAP_LANG_MAKEFILE) {
                if (p == 0 && ll > 0 && is_ident_start(line[0])) {
                    uint32_t e = 0;
                    while (e < ll && (is_ident_cont(line[e]) ||
                                      line[e] == '-' || line[e] == '.')) {
                        e++;
                    }
                    if (e < ll && line[e] == ':' &&
                        (e + 1 >= ll || line[e + 1] != '=')) {
                        push_symbol(syn, line, e, WSAP_SYM_FUNCTION,
                                    (uint32_t)li, (uint32_t)li, 0, 0);
                    }
                }
                continue;
            } else if (syn->lang == WSAP_LANG_DIFF) {
                if (ll >= 2 && line[0] == '@' && line[1] == '@') {
                    push_symbol(syn, line, ll, WSAP_SYM_SECTION, (uint32_t)li,
                                (uint32_t)li, 0, 0);
                }
                continue;
            } else if (do_brace_syms && p < ll) {
                size_t new_sym_idx = SIZE_MAX;
                uint8_t new_sym_kind = WSAP_SYM_FUNCTION;
                bool expects_brace = false;
                if (extract_brace_line_symbol(syn, li, line, ll, p, sp, stack,
                                              sym_depth, &new_sym_idx,
                                              &new_sym_kind, &expects_brace)) {
                    if (expects_brace) {
                        pending_sym_idx = new_sym_idx;
                        pending_sym_kind = new_sym_kind;
                        pending_sym_line = (uint32_t)li;
                    } else {
                        pending_sym_idx = SIZE_MAX;
                    }
                }
            }
        }

        if (!do_braces) {
            continue;
        }

        /* Track brace pairs for folding and symbol nesting (ignoring
         * strings, backticks, lifetimes, and line/block comments). */
        uint32_t j = 0;
        if (mode == LEX_BLOCK_CMT) {
            while (j < ll) {
                if (nested_cmt && j + 1 < ll && line[j] == '/' &&
                    line[j + 1] == '*') {
                    cdepth++;
                    j += 2;
                } else if (j + 1 < ll && line[j] == '*' && line[j + 1] == '/') {
                    j += 2;
                    if (cdepth <= 1) {
                        mode = LEX_NORMAL;
                        cdepth = 0;
                        break;
                    }
                    cdepth--;
                } else {
                    j++;
                }
            }
            if (mode != LEX_NORMAL) {
                continue;
            }
        } else if (mode == LEX_BACKTICK) {
            while (j < ll) {
                if (bt_esc && line[j] == '\\' && j + 1 < ll) {
                    j += 2;
                } else if (line[j] == '`') {
                    j++;
                    mode = LEX_NORMAL;
                    break;
                } else {
                    j++;
                }
            }
            if (mode != LEX_NORMAL) {
                continue;
            }
        } else if (mode != LEX_NORMAL) {
            continue;
        }

        while (j < ll) {
            char c = line[j];
            if (c == '/') {
                if (j + 1 < ll && has_sl && line[j + 1] == '/') {
                    break;
                }
                if (j + 1 < ll && has_c_cmt && line[j + 1] == '*') {
                    j += 2;
                    uint8_t d = 1;
                    while (j < ll) {
                        if (nested_cmt && j + 1 < ll && line[j] == '/' &&
                            line[j + 1] == '*') {
                            d++;
                            j += 2;
                        } else if (j + 1 < ll && line[j] == '*' &&
                                   line[j + 1] == '/') {
                            j += 2;
                            if (d <= 1) {
                                d = 0;
                                break;
                            }
                            d--;
                        } else {
                            j++;
                        }
                    }
                    if (d > 0) {
                        break;
                    }
                    continue;
                }
                j++;
                continue;
            }
            if (has_hash && c == '#') {
                break;
            }
            if (syn->lang == WSAP_LANG_SQL && c == '-' && j + 1 < ll &&
                line[j + 1] == '-') {
                break;
            }
            if (c == '`' && has_bt) {
                j++;
                while (j < ll) {
                    if (bt_esc && line[j] == '\\' && j + 1 < ll) {
                        j += 2;
                    } else if (line[j] == '`') {
                        j++;
                        break;
                    } else {
                        j++;
                    }
                }
                continue;
            }
            if (c == '\'' && syn->lang == WSAP_LANG_RUST) {
                j = scan_rust_apostrophe(line, ll, j, NULL);
                continue;
            }
            if (c == '"' || c == '\'') {
                char q = c;
                j++;
                while (j < ll) {
                    if (line[j] == '\\' && j + 1 < ll) {
                        j += 2;
                    } else if (line[j] == q) {
                        j++;
                        break;
                    } else {
                        j++;
                    }
                }
                continue;
            }
            if (c == ';') {
                if (pending_sym_idx != SIZE_MAX) {
                    pending_sym_idx = SIZE_MAX;
                }
                j++;
                continue;
            }
            if (c == '{') {
                size_t attached = SIZE_MAX;
                uint8_t attached_kind = WSAP_SYM_FUNCTION;
                if (pending_sym_idx != SIZE_MAX) {
                    attached = pending_sym_idx;
                    attached_kind = pending_sym_kind;
                    pending_sym_idx = SIZE_MAX;
                }
                if (sp < 128) {
                    stack[sp].line = (uint32_t)li;
                    stack[sp].fold_depth = (uint32_t)sp;
                    stack[sp].sym_idx = attached;
                    stack[sp].sym_kind = attached_kind;
                    sp++;
                    if (attached != SIZE_MAX) {
                        sym_depth++;
                    }
                }
                j++;
                continue;
            }
            if (c == '}' && sp > 0) {
                sp--;
                push_fold(syn, stack[sp].line, (uint32_t)li,
                          stack[sp].fold_depth, WSAP_FOLD_BLOCK);
                if (stack[sp].sym_idx != SIZE_MAX) {
                    if (sym_depth > 0) {
                        sym_depth--;
                    }
                    if (stack[sp].sym_idx < syn->sym_count &&
                        syn->symbols[stack[sp].sym_idx].end_line <
                            (uint32_t)li) {
                        syn->symbols[stack[sp].sym_idx].end_line = (uint32_t)li;
                    }
                }
                j++;
                continue;
            }
            j++;
        }
    }

    if (in_cmt && syn->line_count > 0) {
        push_fold(syn, cmt_start, (uint32_t)(syn->line_count - 1),
                  (uint32_t)sp, WSAP_FOLD_COMMENT);
    }
}

static void extract_lexer_folds_and_symbols(struct wsap_syntax *syn)
{
    if (syn->lang == WSAP_LANG_LUA) {
        extract_lua_folds_and_symbols(syn);
    } else if (syn->lang == WSAP_LANG_PYTHON || syn->lang == WSAP_LANG_YAML) {
        extract_indent_folds_and_symbols(syn);
    } else {
        extract_brace_folds_and_symbols(syn);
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

static uint8_t ts_classify_node(struct wsap_syntax *syn, TSNode node, TSNode parent,
                                const char *type, bool named)
{
    uint32_t ns = ts_node_start_byte(node);
    uint32_t ne = ts_node_end_byte(node);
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
        const char *text = syntax_bytes(syn, ns, tlen);
        if (text && is_all_caps_ident(text, tlen)) {
            return WSAP_TOK_CONSTANT;
        }
        return lang_has_variable_idents(syn->lang) ? WSAP_TOK_VARIABLE : WSAP_TOK_DEFAULT;
    }
    if (!named && tlen > 0) {
        const char *text = syntax_bytes(syn, ns, 1);
        if (!text) return WSAP_TOK_DEFAULT;
        if (text[0] == '#') {
            return WSAP_TOK_PREPROC;
        }
        if (isalpha((unsigned char)text[0]) || text[0] == '_') {
            return WSAP_TOK_KEYWORD;
        }
        if (text[0] != '\0' && strchr("()[]{};,.", text[0]) != NULL && tlen == 1) {
            return WSAP_TOK_PUNCTUATION;
        }
        if (text[0] != '\0' && strchr("+-*/%=<>!&|^~?:", text[0]) != NULL) {
            return WSAP_TOK_OPERATOR;
        }
    }
    return WSAP_TOK_DEFAULT;
}

/* All descendants share one cursor. Passing the parent avoids walking
 * from the root again to classify every identifier. */
static void ts_emit_line_tokens(struct wsap_syntax *syn, TSTreeCursor *cur,
                                TSNode node, TSNode parent,
                                uint32_t line_start, uint32_t line_end,
                                struct wsap_tok *out, size_t max_out,
                                size_t *count)
{
    uint32_t ns = ts_node_start_byte(node);
    uint32_t ne = ts_node_end_byte(node);
    if (ne <= line_start || ns >= line_end)
        return;
    const char *type = ts_node_type(node);
    bool named = ts_node_is_named(node);
    if (ts_node_child_count(node) == 0 || ts_type_is_atomic(syn->lang, type, named)) {
        uint8_t k = ts_classify_node(syn, node, parent, type, named);
        if (k != WSAP_TOK_DEFAULT) {
            uint32_t cs = ns > line_start ? ns : line_start;
            uint32_t ce = ne < line_end ? ne : line_end;
            emit_tok(out, max_out, count, cs - line_start, ce - cs, k);
        }
        return;
    }
    if (ts_tree_cursor_goto_first_child_for_byte(cur, line_start) >= 0) {
        do {
            TSNode ch = ts_tree_cursor_current_node(cur);
            if (ts_node_start_byte(ch) >= line_end)
                break;
            ts_emit_line_tokens(syn, cur, ch, node, line_start, line_end,
                                out, max_out, count);
        } while (*count < max_out && ts_tree_cursor_goto_next_sibling(cur));
        ts_tree_cursor_goto_parent(cur);
    }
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

struct ts_role {
    /* Zero marks a node without a fold or an outline entry. */
    uint8_t fold;
    uint8_t symbol;
};

static struct ts_role ts_role_for(enum wsap_lang lang, const char *type)
{
    struct ts_role role = {0};
    uint8_t fold;
    if (ts_is_fold_node(lang, type, &fold))
        role.fold = fold + 1;
    if (lang == WSAP_LANG_C) {
        if (!strcmp(type, "function_definition")) role.symbol = WSAP_SYM_FUNCTION + 1;
        else if (!strcmp(type, "struct_specifier") || !strcmp(type, "union_specifier"))
            role.symbol = WSAP_SYM_STRUCT + 1;
        else if (!strcmp(type, "enum_specifier")) role.symbol = WSAP_SYM_ENUM + 1;
        else if (!strcmp(type, "type_definition")) role.symbol = WSAP_SYM_TYPE + 1;
    } else if (lang == WSAP_LANG_LUA && !strcmp(type, "function_declaration")) {
        role.symbol = WSAP_SYM_FUNCTION + 1;
    } else if ((lang == WSAP_LANG_MARKDOWN && (!strcmp(type, "atx_heading") ||
                                                !strcmp(type, "setext_heading"))) ||
               (lang == WSAP_LANG_VIMDOC && (!strcmp(type, "h1") || !strcmp(type, "h2") ||
                                              !strcmp(type, "h3")))) {
        role.symbol = WSAP_SYM_HEADING + 1;
    }
    return role;
}

/* The identifier shortcut only accepts ASCII letters. Include the grammar's
 * named and anonymous symbols as well as the grouped primitive types. */
static void ts_note_c_word(struct wsap_syntax *syn, const char *word)
{
    size_t n = strspn(word, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ");
    if (!word[n] && n > syn->max_c_word)
        syn->max_c_word = (uint32_t)n;
}

/* Classify each grammar symbol once. Most nodes carry neither a fold nor
 * an outline entry, so a tree walk rarely needs positions or names. */
static void ts_init_roles(struct wsap_syntax *syn)
{
    if (syn->roles) return;
    const TSLanguage *lang = ts_parser_language(syn->parser);
    uint32_t count = ts_language_symbol_count(lang);
    syn->roles = calloc(count, sizeof(*syn->roles));
    if (!syn->roles) return;
    syn->role_count = count;
    for (uint32_t i = 0; i < count; ++i) {
        const char *type = ts_language_symbol_name(lang, (TSSymbol)i);
        if (!type) continue;
        syn->roles[i] = ts_role_for(syn->lang, type);
        if (syn->lang == WSAP_LANG_C) ts_note_c_word(syn, type);
    }
    if (syn->lang == WSAP_LANG_C) {
        for (size_t i = 0; TY_C[i]; ++i)
            ts_note_c_word(syn, TY_C[i]);
    }
}

static bool ts_add_symbol(struct wsap_syntax *syn, TSNode node, uint8_t kind, uint32_t depth)
{
    TSNode name = node;
    if (syn->lang == WSAP_LANG_C) {
        if (kind == WSAP_SYM_FUNCTION || kind == WSAP_SYM_TYPE) {
            name = ts_unwrap_c_declarator(ts_node_child_by_field_name(node, "declarator", 10));
        } else {
            if (ts_node_is_null(ts_node_child_by_field_name(node, "body", 4))) return false;
            name = ts_node_child_by_field_name(node, "name", 4);
        }
    } else if (syn->lang == WSAP_LANG_LUA) {
        name = ts_node_child_by_field_name(node, "name", 4);
    }
    if (ts_node_is_null(name) || (syn->pending && ts_node_has_changes(name))) return false;
    uint32_t start = ts_node_start_byte(name);
    uint32_t end = ts_node_end_byte(name);
    if (end > syn->len || end <= start) return false;
    size_t len = end - start;
    const char *bytes = syntax_bytes(syn, start, len);
    if (!bytes) return false;
    if (syn->lang == WSAP_LANG_LUA && memchr(bytes, ':', len)) {
        kind = WSAP_SYM_METHOD;
    } else if (syn->lang == WSAP_LANG_MARKDOWN) {
        while (len && *bytes == '#') { ++bytes; --len; }
        while (len && *bytes == ' ') { ++bytes; --len; }
    } else if (syn->lang == WSAP_LANG_VIMDOC) {
        const char *nl = memchr(bytes, '\n', len);
        if (nl) len = (size_t)(nl - bytes);
    }
    TSPoint pos = ts_node_start_point(node);
    push_symbol(syn, bytes, len, kind, pos.row, ts_node_end_point(node).row, pos.column, depth);
    return kind != WSAP_SYM_TYPE && kind != WSAP_SYM_HEADING;
}

static void ts_collect_folds_and_symbols(struct wsap_syntax *syn,
                                         TSTreeCursor *cur, TSNode node,
                                         uint32_t fold_depth, uint32_t sym_depth,
                                         uint32_t begin, uint32_t end, bool multiline_only)
{
    TSSymbol id = ts_node_symbol(node);
    struct ts_role role = id < syn->role_count ? syn->roles[id]
                                               : ts_role_for(syn->lang, ts_node_type(node));
    if (role.fold || multiline_only) {
        uint32_t start = ts_node_start_point(node).row;
        uint32_t last = ts_node_end_point(node).row;
        /* No descendant of a single-line node can span a fold or sticky header. */
        if (multiline_only && last == start) return;
        if (role.fold && last > start)
            push_fold(syn, start, last, fold_depth++, role.fold - 1);
    }
    if (role.symbol && ts_add_symbol(syn, node, role.symbol - 1, sym_depth))
        ++sym_depth;
    if (!ts_node_named_child_count(node)) return;
    if (begin && ts_node_start_byte(node) >= begin) begin = 0;
    if (end && ts_node_end_byte(node) < end) end = 0;
    if (begin ? ts_tree_cursor_goto_first_child_for_byte(cur, begin) < 0
              : !ts_tree_cursor_goto_first_child(cur))
        return;
    do {
        TSNode child = ts_tree_cursor_current_node(cur);
        if (end && ts_node_start_byte(child) >= end) break;
        if (ts_node_is_named(child))
            ts_collect_folds_and_symbols(syn, cur, child, fold_depth, sym_depth,
                                         begin, end, multiline_only);
    } while (ts_tree_cursor_goto_next_sibling(cur));
    ts_tree_cursor_goto_parent(cur);
}

struct ts_reader {
    const struct editor_text *source;
    char buffer[64];
};

static const char *ts_read_span(void *payload, uint32_t offset, TSPoint position,
                                uint32_t *bytes_read)
{
    (void)position;
    struct ts_reader *reader = payload;
    size_t length;
    const char *p = editor_text_span(reader->source, offset, &length);
    /* Tree-sitter retries an incomplete UTF-8 sequence at its first byte.
     * Supply up to four bytes there even when a piece splits the sequence. */
    if (length && length < 4) {
        length = editor_text_copy(reader->source, offset, sizeof(reader->buffer), reader->buffer);
        p = reader->buffer;
    }
    *bytes_read = (uint32_t)length;
    return p;
}

enum ts_edit_kind {
    TS_PARSE_EDIT,
    TS_SHIFT_CONTENT,
    TS_CHECK_IDENTIFIER,
};

/* The old leaf must contain the entire replacement. Between word
 * characters in a C comment or a string fragment another word cannot
 * open a delimiter, close one, or extend an escape. */
static enum ts_edit_kind ts_classify_edit(struct wsap_syntax *syn, const TSInputEdit *edit)
{
    if (syn->lang != WSAP_LANG_C || !edit->start_byte || edit->new_end_byte >= syn->len ||
        edit->start_point.row != edit->old_end_point.row ||
        edit->start_point.row != edit->new_end_point.row ||
        edit->new_end_byte - edit->start_byte > 256)
        return TS_PARSE_EDIT;
    TSNode node = ts_node_descendant_for_byte_range(ts_tree_root_node(syn->tree),
                                                     edit->start_byte - 1, edit->old_end_byte);
    if (ts_node_is_null(node) || ts_node_child_count(node)) return TS_PARSE_EDIT;
    const char *type = ts_node_type(node);
    bool identifier = !strcmp(type, "identifier");
    if (!identifier && (edit->old_end_byte >= ts_node_end_byte(node) ||
                        (strcmp(type, "comment") && strcmp(type, "string_content"))))
        return TS_PARSE_EDIT;
    size_t n = edit->new_end_byte - edit->start_byte + (identifier ? 1u : 2u);
    const char *bytes = syntax_bytes(syn, edit->start_byte - 1, n);
    if (!bytes) return TS_PARSE_EDIT;
    for (size_t i = 0; i < n; ++i)
        if ((unsigned char)bytes[i] >= 128 || !is_ident_cont(bytes[i])) return TS_PARSE_EDIT;
    return identifier ? TS_CHECK_IDENTIFIER : TS_SHIFT_CONTENT;
}

/* Compare every child, field, and byte range, including punctuation.
 * The local parse starts at byte zero. Tree-sitter has already shifted
 * the nodes in the document tree to their new positions. */
static bool ts_same_subtree(TSTreeCursor *old, TSTreeCursor *fresh, uint32_t base)
{
    for (;;) {
        TSNode a = ts_tree_cursor_current_node(old);
        TSNode b = ts_tree_cursor_current_node(fresh);
        if (ts_node_symbol(a) != ts_node_symbol(b) ||
            ts_node_is_missing(a) != ts_node_is_missing(b) ||
            ts_node_start_byte(a) - base != ts_node_start_byte(b) ||
            ts_node_end_byte(a) - base != ts_node_end_byte(b) ||
            ts_tree_cursor_current_field_id(old) != ts_tree_cursor_current_field_id(fresh) ||
            ts_node_child_count(a) != ts_node_child_count(b))
            return false;
        if (ts_tree_cursor_goto_first_child(old)) {
            if (!ts_tree_cursor_goto_first_child(fresh)) return false;
            continue;
        }
        while (!ts_tree_cursor_goto_next_sibling(old)) {
            if (!ts_tree_cursor_goto_parent(old)) return true;
            if (!ts_tree_cursor_goto_parent(fresh)) return false;
        }
        if (!ts_tree_cursor_goto_next_sibling(fresh)) return false;
    }
}

/* A function parse starts at (0, 0). Only the first line loses columns
 * when the function starts partway through a document line. */
static void ts_edit_function(TSTree *tree, TSNode node, TSInputEdit edit)
{
    uint32_t start = ts_node_start_byte(node);
    TSPoint origin = ts_node_start_point(node);
    edit.start_byte -= start;
    edit.old_end_byte -= start;
    edit.new_end_byte -= start;
    if (edit.start_point.row == origin.row) {
        edit.start_point.column -= origin.column;
        edit.old_end_point.column -= origin.column;
        edit.new_end_point.column -= origin.column;
    }
    edit.start_point.row -= origin.row;
    edit.old_end_point.row -= origin.row;
    edit.new_end_point.row -= origin.row;
    ts_tree_edit(tree, &edit);
}

/* A word made of ASCII letters between delimiters stays an identifier
 * unless it names a literal grammar token or a built-in type. Tree-sitter
 * groups the latter under primitive_type. A quote or a preprocessor marker
 * can combine with the word, so require a delimiter on each side. */
static bool ts_ordinary_c_name(struct wsap_syntax *syn, const TSInputEdit *edit, TSNode node)
{
    TSNode word = ts_node_descendant_for_byte_range(node, edit->start_byte - 1,
                                                   edit->new_end_byte);
    if (ts_node_is_null(word) || strcmp(ts_node_type(word), "identifier")) return false;
    if (ts_node_has_error(node)) {
        /* A bare name can still lack its terminating semicolon. */
        if (strcmp(ts_node_type(node), "expression_statement") || ts_node_child_count(node) != 2 ||
            !ts_node_eq(ts_node_child(node, 0), word) || !ts_node_is_missing(ts_node_child(node, 1)))
            return false;
    }
    uint32_t start = ts_node_start_byte(word), end = ts_node_end_byte(word);
    if (!start || start >= edit->start_byte || end < edit->new_end_byte ||
        end >= syn->len || end - start > 256) return false;
    uint32_t len = end - start;
    const char *bytes = syntax_bytes(syn, start - 1, len + 2);
    if (!bytes || !bytes[0] || !bytes[len + 1] ||
        !strchr(" \t\r\n(=,+-*/!&|;", bytes[0]) ||
        !strchr(" \t\r\n();,+-*/=&|", bytes[len + 1])) return false;
    ++bytes;
    for (uint32_t i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)bytes[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) return false;
    }
    if (syn->max_c_word && len > syn->max_c_word) return true;
    const TSLanguage *lang = ts_parser_language(syn->parser);
    return !word_in_list(bytes, len, TY_C, false) &&
           !ts_language_symbol_for_name(lang, bytes, len, false) &&
           !ts_language_symbol_for_name(lang, bytes, len, true);
}

static bool ts_check_context(struct wsap_syntax *syn, const TSInputEdit *edit,
                             const TSNode *siblings, uint32_t count, TSTree *previous)
{
    uint32_t start = ts_node_start_byte(siblings[0]);
    uint32_t end = ts_node_end_byte(siblings[count - 1]);
    uint32_t length = end - start;
    if (start >= edit->start_byte || edit->new_end_byte >= end ||
        length > 4096 || length > syn->len / 64)
        return false;
    bool function = count == 1;
    const char *bytes = syntax_bytes(syn, start, length);
    if (!bytes) return false;
    /* Incomplete statements need fresh error recovery. */
    if (function && previous && syn->function_start == start) {
        ts_edit_function(previous, siblings[0], *edit);
    } else {
        previous = NULL;
    }
    TSTree *local = ts_parser_parse_string(syn->parser, previous, bytes, length);
    if (!local) return false;
    TSNode unit = ts_tree_root_node(local);
    bool same = ts_node_child_count(unit) == count;
    for (uint32_t i = 0; same && i < count; ++i) {
        TSTreeCursor a = ts_tree_cursor_new(siblings[i]);
        TSTreeCursor b = ts_tree_cursor_new(ts_node_child(unit, i));
        same = ts_same_subtree(&a, &b, start);
        ts_tree_cursor_delete(&b);
        ts_tree_cursor_delete(&a);
    }
    if (same && function) {
        syn->function = local;
        syn->function_start = start;
    } else {
        ts_tree_delete(local);
    }
    return same;
}

/* A top-level statement can be incomplete while the user types it. Include
 * both neighbors when verifying ambiguous edits so the parser has
 * the same boundaries for error recovery. */
static bool ts_identifier_edit(struct wsap_syntax *syn, const TSInputEdit *edit,
                               bool had_structure, TSTree *previous)
{
    TSNode root = ts_tree_root_node(syn->tree);
    TSNode node = ts_node_first_child_for_byte(root, edit->start_byte - 1);
    if (ts_node_is_null(node)) return false;
    const char *kind = ts_node_type(node);
    bool function = !strcmp(kind, "function_definition");
    TSNode siblings[3];
    uint32_t count = 0;
    if (function) {
        if (ts_node_has_error(node)) return false;
        siblings[count++] = node;
    } else if (!strcmp(kind, "expression_statement") || !strcmp(kind, "declaration")) {
        TSNode before = ts_node_prev_sibling(node), after = ts_node_next_sibling(node);
        if (ts_node_is_null(before) || ts_node_has_error(before) ||
            ts_node_is_null(after) || ts_node_has_error(after)) return false;
        siblings[count++] = before;
        siblings[count++] = node;
        siblings[count++] = after;
    } else {
        return false;
    }
    if (!ts_ordinary_c_name(syn, edit, node) &&
        !ts_check_context(syn, edit, siblings, count, previous))
        return false;
    if (had_structure) {
        /* Names on the same line can change their text or starting column.
         * A body edit leaves the enclosing function's name intact. */
        TSPoint pos = ts_node_start_point(node);
        uint32_t last = ts_node_end_point(node).row;
        size_t lo = 0, hi = syn->sym_count;
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2;
            if (syn->symbols[mid].start_line < pos.row) lo = mid + 1;
            else hi = mid;
        }
        if (function && lo < syn->sym_count && syn->symbols[lo].kind == WSAP_SYM_FUNCTION &&
            syn->symbols[lo].start_line == pos.row && syn->symbols[lo].start_col == pos.column &&
            syn->symbols[lo].end_line == last) {
            TSNode body = ts_node_child_by_field_name(node, "body", 4);
            if (!ts_node_is_null(body) && ts_node_start_byte(body) < edit->start_byte) ++lo;
        }
        syn->structure_valid = lo == syn->sym_count || syn->symbols[lo].start_line > last;
    }
    return true;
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

static bool ensure_parsed(struct wsap_syntax *syn);

static void collect_outline(struct wsap_syntax *syn, uint32_t first, uint32_t after,
                            bool preview)
{
    syn->structure_valid = true;
    syn->fold_count = syn->sym_count = 0;
    if (syn->lang == WSAP_LANG_PLAIN) {
        if (syn->no_braces || !has_open_brace(syn->source, 0, syn->len)) {
            syn->no_braces = true;
            return;
        }
    }
#ifdef WSAP_HAS_TREE_SITTER
    TSTree *tree = preview && syn->pending ? syn->pending : syn->tree;
    if (tree) {
        ts_init_roles(syn);
        TSNode root = ts_tree_root_node(tree);
        TSTreeCursor cur = ts_tree_cursor_new(root);
        /* An end at column zero still covers that line. Seek to the
         * preceding newline to include its enclosing nodes. */
        uint32_t line_start = first ? syntax_line_start(syn, first) : 0;
        uint32_t begin = line_start ? line_start - 1 : 0;
        uint32_t end = after < syn->line_count ? syntax_line_start(syn, after) : 0;
        syn->structure_valid = !preview && !begin && !end && !syn->pending;
        ts_collect_folds_and_symbols(syn, &cur, root, 0, 0, begin, end, preview);
        ts_tree_cursor_delete(&cur);
        return;
    }
#else
    (void)first;
    (void)after;
    (void)preview;
#endif
    if (!ensure_line_states(syn, (uint32_t)syn->line_count)) {
        syn->structure_valid = false;
        return;
    }
    extract_lexer_folds_and_symbols(syn);
}

static struct wsap_syntax_outline query_outline(struct wsap_syntax *syn, uint32_t first,
                                                uint32_t after, bool preview)
{
    if (!syn || first >= after || !ensure_parsed(syn) || first >= syn->line_count)
        return (struct wsap_syntax_outline){0};
    if (!syn->structure_valid)
        collect_outline(syn, first, after, preview);
    return (struct wsap_syntax_outline){
        .folds = syn->folds, .fold_count = syn->fold_count,
        .symbols = syn->symbols, .symbol_count = syn->sym_count,
    };
}

struct wsap_syntax_outline wsap_syntax_outline_for_lines(struct wsap_syntax *syn,
                                                         uint32_t first, uint32_t after)
{
    return query_outline(syn, first, after, false);
}

struct wsap_syntax_outline wsap_syntax_view_outline(struct wsap_syntax *syn,
                                                    uint32_t first, uint32_t after)
{
    return query_outline(syn, first, after, true);
}

#ifdef WSAP_HAS_TREE_SITTER
#ifdef WSAP_HAS_TS_PROGRESS
/* Count parser checkpoints so ordinary edits need no clock reads. */
static bool ts_slice_done(TSParseState *state)
{
    unsigned *left = state->payload;
    return --*left == 0;
}
#endif

static TSTree *ts_parse_document(struct wsap_syntax *syn, TSTree *previous, bool limit)
{
    struct ts_reader reader;
    reader.source = syn->source;
    TSInput input = {.payload = &reader, .read = ts_read_span, .encoding = TSInputEncodingUTF8};
#ifdef WSAP_HAS_TS_PROGRESS
    if (limit && previous && syn->interactive) {
        /* Four checkpoints leave short incremental edits synchronous. The
         * callback frequency depends on the parser and the input. */
        unsigned checkpoints = 4;
        TSParseOptions opts = {.payload = &checkpoints, .progress_callback = ts_slice_done};
        TSTree *tree = ts_parser_parse_with_options(syn->parser, previous, input, opts);
        if (!tree) ts_parser_reset(syn->parser);
        return tree;
    }
#else
    (void)limit;
#endif
    return ts_parser_parse(syn->parser, previous, input);
}
#endif

#ifdef WSAP_HAS_TS_PROGRESS
/* Transfer the entire old tree to the worker. Even a shallow copy shares
 * nodes with the original. Only the UI thread touches the edit list, which
 * brings the returned tree up to date if input interrupts the worker. */
struct ts_recovery {
    pthread_t thread;
    atomic_bool cancel;
    atomic_bool done;
    const TSLanguage *lang;
    TSTree *tree;
    char *text;
    uint32_t len;
    uint32_t nodes;
    TSInputEdit *edits;
    size_t count, cap;
    bool restart;
};

static const char *ts_snapshot_read(void *payload, uint32_t offset, TSPoint pos, uint32_t *len)
{
    const struct ts_recovery *job = payload;
    (void)pos;
    *len = offset < job->len ? job->len - offset : 0;
    return *len ? job->text + offset : NULL;
}

static bool ts_cancel_recovery(TSParseState *state)
{
    struct ts_recovery *job = state->payload;
    return atomic_load_explicit(&job->cancel, memory_order_relaxed);
}

static void *ts_recover(void *arg)
{
    struct ts_recovery *job = arg;
    TSParser *parser = ts_parser_new();
    TSTree *result = NULL;
    if (parser && ts_parser_set_language(parser, job->lang)) {
        TSInput input = {.payload = job, .read = ts_snapshot_read, .encoding = TSInputEncodingUTF8};
        TSParseOptions opts = {.payload = job, .progress_callback = ts_cancel_recovery};
        result = ts_parser_parse_with_options(parser, job->tree, input, opts);
    }
    if (parser) ts_parser_delete(parser);
    if (result || !atomic_load_explicit(&job->cancel, memory_order_relaxed)) {
        ts_tree_delete(job->tree);
        job->tree = result;
    }
    free(job->text);
    atomic_store_explicit(&job->done, true, memory_order_release);
    return NULL;
}

static bool ts_start_recovery(struct wsap_syntax *syn)
{
    struct ts_recovery *job = calloc(1, sizeof(*job));
    if (!job) return false;
    atomic_init(&job->cancel, false);
    atomic_init(&job->done, false);
    job->len = (uint32_t)syn->len;
    job->lang = ts_parser_language(syn->parser);
    job->text = editor_text_dup(syn->source, NULL);
    job->tree = syn->pending;
    if (job->tree) job->nodes = ts_node_descendant_count(ts_tree_root_node(job->tree));
    if (!job->text || pthread_create(&job->thread, NULL, ts_recover, job) != 0) {
        free(job->text);
        free(job);
        return false;
    }
    syn->pending = NULL;
    syn->job = job;
    return true;
}

static void ts_interrupt(struct ts_recovery *job, TSInputEdit edit)
{
    atomic_store_explicit(&job->cancel, true, memory_order_relaxed);
    if (job->restart) return;
    if (wsap_array_grow((void **)&job->edits, &job->cap, job->count + 1, sizeof(edit)))
        job->edits[job->count++] = edit;
    else
        job->restart = true;
}

static bool ts_finish_recovery(struct wsap_syntax *syn, bool discard)
{
    struct ts_recovery *job = syn->job;
    if (discard) atomic_store_explicit(&job->cancel, true, memory_order_relaxed);
    pthread_join(job->thread, NULL);
    if (discard || job->restart) {
        ts_tree_delete(job->tree);
    } else if (job->tree) {
        for (size_t i = 0; i < job->count; ++i)
            ts_tree_edit(job->tree, job->edits + i);
        syn->pending = job->tree;
    }
    bool current = !atomic_load_explicit(&job->cancel, memory_order_relaxed);
    free(job->edits);
    free(job);
    syn->job = NULL;
    return current;
}
#endif

/* --- Public lifecycle and parse API --- */

struct wsap_syntax *wsap_syntax_create(enum wsap_lang lang)
{
    struct wsap_syntax *syn = calloc(1, sizeof(*syn));
    if (!syn) {
        return NULL;
    }
    syn->lang =
        ((int)lang >= 0 && lang < WSAP_LANG_COUNT) ? lang : WSAP_LANG_PLAIN;
    return syn;
}

uint64_t wsap_syntax_cache_size(const struct wsap_syntax *syn)
{
    if (!syn) return 0;
    uint64_t bytes = syn->scratch_cap + syn->state_cap +
        syn->fold_cap * sizeof(*syn->folds) + syn->sym_cap * sizeof(*syn->symbols);
#ifdef WSAP_HAS_TREE_SITTER
    /* Tree-sitter exposes node counts and keeps allocator sizes private.
     * A representative C tree consumes about 96 bytes per node. */
    TSTree *tree = syn->tree ? syn->tree : syn->pending;
    if (tree)
        bytes += UINT64_C(96) * ts_node_descendant_count(ts_tree_root_node(tree));
    if (syn->function)
        bytes += UINT64_C(96) * ts_node_descendant_count(ts_tree_root_node(syn->function));
    bytes += syn->role_count * sizeof(*syn->roles);
#ifdef WSAP_HAS_TS_PROGRESS
    if (syn->job) {
        const struct ts_recovery *job = syn->job;
        bytes += sizeof(*job) + job->cap * sizeof(*job->edits) + UINT64_C(96) * job->nodes;
        if (!atomic_load_explicit(&job->done, memory_order_acquire)) bytes += job->len;
    }
#endif
#endif
    return bytes;
}

void wsap_syntax_clear_cache(struct wsap_syntax *syn)
{
    if (!syn) return;
#ifdef WSAP_HAS_TREE_SITTER
#ifdef WSAP_HAS_TS_PROGRESS
    if (syn->job) ts_finish_recovery(syn, true);
#endif
    ts_tree_delete(syn->tree);
    ts_tree_delete(syn->pending);
    ts_tree_delete(syn->function);
    if (syn->parser) ts_parser_delete(syn->parser);
    free(syn->roles);
#endif
    free(syn->scratch);
    free(syn->line_states);
    free(syn->folds);
    free(syn->symbols);
    *syn = (struct wsap_syntax){
        .lang = syn->lang, .source = syn->source, .owned = syn->owned,
        .interactive = syn->interactive,
    };
}

void wsap_syntax_destroy(struct wsap_syntax *syn)
{
    if (!syn) return;
    wsap_syntax_clear_cache(syn);
    editor_text_destroy(syn->owned);
    free(syn);
}

void wsap_syntax_set_lang(struct wsap_syntax *syn, enum wsap_lang lang)
{
    if (!syn) return;
    wsap_syntax_clear_cache(syn);
    syn->lang = (int)lang >= 0 && lang < WSAP_LANG_COUNT ? lang : WSAP_LANG_PLAIN;
    if (syn->source == syn->owned) syn->source = NULL;
}

enum wsap_lang wsap_syntax_lang(const struct wsap_syntax *syn)
{
    return syn ? syn->lang : WSAP_LANG_PLAIN;
}

void wsap_syntax_bind(struct wsap_syntax *syn, const struct editor_text *text)
{
    if (!syn || syn->source == text) return;
    wsap_syntax_set_lang(syn, syn->lang);
    editor_text_destroy(syn->owned);
    syn->owned = NULL;
    syn->source = text;
}

void wsap_syntax_enable_interactive(struct wsap_syntax *syn)
{
    if (syn) syn->interactive = true;
}

bool wsap_syntax_pending(const struct wsap_syntax *syn)
{
#ifdef WSAP_HAS_TS_PROGRESS
    return syn && (syn->pending || syn->job);
#else
    (void)syn;
    return false;
#endif
}

bool wsap_syntax_resume(struct wsap_syntax *syn)
{
#ifdef WSAP_HAS_TS_PROGRESS
    if (!wsap_syntax_pending(syn) || syn->revision != editor_text_revision(syn->source))
        return false;
    bool current = false;
    if (syn->job) {
        if (!atomic_load_explicit(&syn->job->done, memory_order_acquire)) return false;
        current = ts_finish_recovery(syn, false);
    }
    if (!current) {
        if (ts_start_recovery(syn)) return false;
        /* If a worker cannot start, finish on the caller's idle tick. */
        syn->tree = ts_parse_document(syn, syn->pending, false);
        ts_tree_delete(syn->pending);
    } else {
        syn->tree = syn->pending;
    }
    syn->pending = NULL;
    if (!syn->tree) return false;
    syn->structure_valid = syn->incremental = false;
    syn->state_count = 0;
    return true;
#else
    (void)syn;
    return false;
#endif
}

/* Rows in the unchanged suffix shift by exactly the line count delta.
 * removed_tail supplies the old end column even after a multiline delete. */
static bool parse_source(struct wsap_syntax *syn, const struct editor_text_change *change)
{
    uint64_t length = editor_text_length(syn->source);
    if (length >= UINT32_MAX) return false;
    size_t old_count = syn->line_count;
    syn->line_count = editor_text_line_count(syn->source);
    syn->len = (size_t)length;
    uint64_t previous_revision = syn->revision;
    syn->revision = editor_text_revision(syn->source);
#ifdef WSAP_HAS_TREE_SITTER
    bool had_structure = syn->structure_valid;
#endif
    syn->structure_valid = false;
    syn->parsed = true;
    uint32_t first = 0, last = 0;
    uint64_t start_col = 0, end_col = 0;
    struct wsap_syntax_change lines = {0, (uint32_t)old_count, (uint32_t)syn->line_count};
    if (change) {
        editor_text_locate(syn->source, change->start, &first, &start_col);
        if (change->start == change->new_end) {
            last = first;
            end_col = start_col;
        } else {
            editor_text_locate(syn->source, change->new_end, &last, &end_col);
        }
        lines.first = first;
        lines.new_after = last + 1;
        lines.old_after = (uint32_t)(old_count - (syn->line_count - lines.new_after));
    } else {
        syn->state_count = 0;
    }

    /* Several input events can parse the same lines before the next paint.
     * Extend the revision range only when the last edit left the suffix in
     * place and the new edit covers every line it affected. The parser can
     * still widen the range below. Skipped revisions have no known tokens. */
    bool consecutive = syn->revision == previous_revision + 1;
    if (!consecutive || !syn->consecutive || !syn->incremental ||
        syn->change.old_after != syn->change.new_after ||
        lines.first > syn->change.first || lines.old_after < syn->change.new_after)
        syn->change_since = previous_revision;
    syn->consecutive = consecutive;
    syn->incremental = change && !syn->owned;
    syn->change = lines;
    if (syn->lang == WSAP_LANG_PLAIN) {
        syn->no_braces = change && syn->no_braces &&
            !has_open_brace(syn->source, change->start, change->new_end);
        return true;
    }

#ifdef WSAP_HAS_TREE_SITTER
    const TSLanguage *lang = ts_language_for(syn->lang);
    if (lang && !syn->parser)
        syn->parser = ts_parser_new();
    if (lang && syn->parser && (ts_parser_language(syn->parser) == lang ||
                               ts_parser_set_language(syn->parser, lang))) {
        TSTree *previous = syn->function;
        syn->function = NULL;
        bool shifted = false;
#ifdef WSAP_HAS_TS_PROGRESS
        if (syn->job && (!change || atomic_load_explicit(&syn->job->done, memory_order_acquire)))
            ts_finish_recovery(syn, !change);
#endif
        if (!change) {
            ts_tree_delete(syn->pending);
            syn->pending = NULL;
        }
        if (change && (syn->tree || wsap_syntax_pending(syn))) {
            uint64_t old_col = change->removed_tail;
            if (change->old_end - change->start == change->removed_tail)
                old_col += start_col;
            TSInputEdit edit = {
                .start_byte = (uint32_t)change->start,
                .old_end_byte = (uint32_t)change->old_end,
                .new_end_byte = (uint32_t)change->new_end,
                .start_point = {first, (uint32_t)start_col},
                .old_end_point = {(uint32_t)(lines.old_after - 1), (uint32_t)old_col},
                .new_end_point = {last, (uint32_t)end_col},
            };
#ifdef WSAP_HAS_TS_PROGRESS
            if (syn->job) {
                ts_interrupt(syn->job, edit);
                ts_tree_delete(previous);
                goto lexer;
            }
#endif
            if (syn->pending) {
                ts_tree_edit(syn->pending, &edit);
                ts_tree_delete(previous);
                goto lexer;
            }
            enum ts_edit_kind kind = ts_classify_edit(syn, &edit);
            ts_tree_edit(syn->tree, &edit);
            shifted = kind == TS_SHIFT_CONTENT ||
                (kind == TS_CHECK_IDENTIFIER && ts_identifier_edit(syn, &edit, had_structure, previous));
        }
        ts_tree_delete(previous);
        if (shifted) return true;
        TSTree *next = ts_parse_document(syn, change ? syn->tree : NULL, syn->incremental);
#ifdef WSAP_HAS_TS_PROGRESS
        if (!next && syn->incremental && syn->tree && syn->interactive) {
            syn->pending = syn->tree;
            syn->tree = NULL;
        }
#endif
        if (syn->incremental && syn->tree && next) {
            /* A changed parent can affect identifiers outside the edited
             * bytes. Keep the byte edit too, even for identical node types. */
            uint32_t count;
            TSRange *ranges = ts_tree_get_changed_ranges(syn->tree, next, &count);
            if (count) {
                uint32_t start = ranges[0].start_point.row;
                uint32_t end = ranges[count - 1].end_point.row + 1;
                if (start < syn->change.first) syn->change.first = start;
                extend_change(syn, end);
            }
            free(ranges);
        } else {
            syn->incremental = false;
        }
        ts_tree_delete(syn->tree);
        syn->tree = next;
        if (next) {
            syn->state_count = 0;
            return true;
        }
    }
lexer:
#else
    (void)end_col;
#endif
    if (!update_line_states(syn, lines)) {
        syn->parsed = false;
        syn->state_count = 0;
        return false;
    }
    return true;
}

static bool ensure_parsed(struct wsap_syntax *syn)
{
    if (!syn->source) return false;
    if (syn->parsed) {
        if (syn->revision == editor_text_revision(syn->source))
            return true;
        struct editor_text_change change;
        if (editor_text_change_since(syn->source, syn->revision, &change))
            return parse_source(syn, &change);
    }
    return parse_source(syn, NULL);
}

bool wsap_syntax_parse(struct wsap_syntax *syn, const char *utf8, size_t len)
{
    if (!syn || len >= UINT32_MAX || (!utf8 && len))
        return false;
    bool incremental = syn->owned && syn->source == syn->owned && syn->parsed;
    struct editor_text_change change;
    if (incremental) {
        change = find_change(syn, utf8 ? utf8 : "", len);
        if (change.start == change.old_end && change.start == change.new_end)
            return true;
    }
    if (!syn->owned)
        syn->owned = editor_text_create();
    if (!editor_text_set(syn->owned, utf8, len))
        return false;
    syn->source = syn->owned;
    return parse_source(syn, incremental ? &change : NULL);
}

bool wsap_syntax_changed_lines(struct wsap_syntax *syn, uint64_t revision,
                               struct wsap_syntax_change *change)
{
    if (!syn || !change || !ensure_parsed(syn) || !syn->incremental ||
        revision < syn->change_since || revision >= syn->revision ||
        (!syn->consecutive && revision != syn->change_since))
        return false;
    *change = syn->change;
    return true;
}

size_t wsap_syntax_tokens_for_line(struct wsap_syntax *syn,
                                   uint32_t line_idx, uint32_t line_start,
                                   uint32_t line_len, const char *utf8_line,
                                   struct wsap_tok *out_toks, size_t max_toks)
{
    if (!syn || syn->lang == WSAP_LANG_PLAIN || !out_toks || max_toks == 0 ||
        line_len == 0 || (syn->source && !ensure_parsed(syn))) {
        return 0;
    }
#ifdef WSAP_HAS_TREE_SITTER
    if (syn->tree && line_start < syn->len) {
        size_t count = 0;
        uint32_t rem = (uint32_t)syn->len - line_start;
        uint32_t line_end = line_start + (line_len < rem ? line_len : rem);
        TSNode root = ts_tree_root_node(syn->tree);
        TSTreeCursor cur = ts_tree_cursor_new(root);
        ts_emit_line_tokens(syn, &cur, root, (TSNode){0}, line_start,
                            line_end, out_toks, max_toks, &count);
        ts_tree_cursor_delete(&cur);
        return count;
    }
#else
    (void)line_start;
#endif
    if (!utf8_line) {
        return 0;
    }
    if (line_idx >= syn->state_count && line_idx < syn->line_count &&
        !ensure_line_states(syn, line_idx + 1)) return 0;
    uint8_t entry = line_idx < syn->state_count ? syn->line_states[line_idx] : LEX_NORMAL;
    size_t count = 0;
    lex_line_impl(syn->lang, utf8_line, line_len, entry, out_toks, max_toks,
                  &count);
    return count;
}

size_t wsap_syntax_folds(struct wsap_syntax *syn,
                         struct wsap_syntax_fold *out_folds, size_t max_folds)
{
    struct wsap_syntax_outline outline = wsap_syntax_outline_for_lines(syn, 0, UINT32_MAX);
    size_t n = outline.fold_count < max_folds ? outline.fold_count : max_folds;
    if (out_folds && n) memcpy(out_folds, outline.folds, n * sizeof(*out_folds));
    return outline.fold_count;
}

size_t wsap_syntax_symbols(struct wsap_syntax *syn,
                           struct wsap_symbol *out_syms, size_t max_syms)
{
    struct wsap_syntax_outline outline = wsap_syntax_outline_for_lines(syn, 0, UINT32_MAX);
    size_t n = outline.symbol_count < max_syms ? outline.symbol_count : max_syms;
    if (out_syms && n) memcpy(out_syms, outline.symbols, n * sizeof(*out_syms));
    return outline.symbol_count;
}

/* --- Structural selection --- */

static uint32_t sym_end_byte(const struct wsap_syntax *syn,
                             const struct wsap_symbol *sym)
{
    if (sym->end_line + 1 < syn->line_count) {
        return syntax_line_start(syn, sym->end_line + 1);
    }
    return (uint32_t)syn->len;
}

static bool fallback_enclosing_bracket(const struct wsap_syntax *syn,
                                       uint32_t start, uint32_t end,
                                       uint32_t *out_s, uint32_t *out_e)
{
    if (syn->len == 0) {
        return false;
    }
    uint32_t best_s = 0, best_e = 0;
    bool found = false;
    uint32_t stack[128];
    char closing[128];
    size_t sp = 0, left = 0;
    const char *p = NULL;
    for (uint32_t i = 0; i < syn->len; i++) {
        if (!left)
            p = editor_text_span(syn->source, i, &left);
        char c = *p++;
        left--;
        if (c == '(' || c == '[' || c == '{') {
            if (sp < 128) {
                closing[sp] = c == '(' ? ')' : c == '[' ? ']' : '}';
                stack[sp++] = i;
            }
        } else if ((c == ')' || c == ']' || c == '}') && sp > 0) {
            uint32_t op = stack[--sp];
            if (c != closing[sp]) {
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

bool wsap_syntax_select_larger(struct wsap_syntax *syn, uint32_t start,
                               uint32_t end, uint32_t *out_s, uint32_t *out_e)
{
    if (!syn || !out_s || !out_e || !ensure_parsed(syn) || syn->len == 0) {
        return false;
    }
    if (start > syn->len) start = (uint32_t)syn->len;
    if (end > syn->len) end = (uint32_t)syn->len;
    if (end < start) end = start;

#ifdef WSAP_HAS_TREE_SITTER
    if (syn->tree) {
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

bool wsap_syntax_select_smaller(struct wsap_syntax *syn, uint32_t start,
                                uint32_t end, uint32_t *out_s, uint32_t *out_e)
{
    if (!syn || !out_s || !out_e || end <= start || !ensure_parsed(syn) || start >= syn->len) {
        return false;
    }
    if (end > syn->len) end = (uint32_t)syn->len;

#ifdef WSAP_HAS_TREE_SITTER
    if (syn->tree) {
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
        char a, b;
        editor_text_copy(syn->source, start, 1, &a);
        editor_text_copy(syn->source, end - 1, 1, &b);
        if ((a == '(' && b == ')') || (a == '[' && b == ']') ||
            (a == '{' && b == '}')) {
            *out_s = start + 1;
            *out_e = end - 1;
            return true;
        }
    }
    return false;
}

static bool ts_step_sibling(struct wsap_syntax *syn, uint32_t start,
                            uint32_t end, bool forward, uint32_t *out_s,
                            uint32_t *out_e)
{
#ifdef WSAP_HAS_TREE_SITTER
    if (syn->tree) {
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
    struct wsap_syntax_outline outline = wsap_syntax_outline_for_lines(syn, 0, UINT32_MAX);
    for (size_t i = 0; i < outline.symbol_count; i++) {
        uint32_t ss = syntax_line_start(syn, outline.symbols[i].start_line);
        uint32_t se = sym_end_byte(syn, &outline.symbols[i]);
        if (forward && ss > start) {
            *out_s = ss;
            *out_e = se;
            return true;
        }
        if (!forward && i > 0 && ss >= start && se >= end) {
            *out_s = syntax_line_start(syn, outline.symbols[i - 1].start_line);
            *out_e = sym_end_byte(syn, &outline.symbols[i - 1]);
            return true;
        }
    }
    return false;
}

bool wsap_syntax_select_next(struct wsap_syntax *syn, uint32_t start,
                             uint32_t end, uint32_t *out_s, uint32_t *out_e)
{
    if (!syn || !out_s || !out_e || !ensure_parsed(syn)) {
        return false;
    }
    return ts_step_sibling(syn, start, end, true, out_s, out_e);
}

bool wsap_syntax_select_prev(struct wsap_syntax *syn, uint32_t start,
                             uint32_t end, uint32_t *out_s, uint32_t *out_e)
{
    if (!syn || !out_s || !out_e || !ensure_parsed(syn)) {
        return false;
    }
    return ts_step_sibling(syn, start, end, false, out_s, out_e);
}

bool wsap_syntax_select_enclosing_symbol(struct wsap_syntax *syn,
                                         uint32_t offset, uint32_t *out_s,
                                         uint32_t *out_e)
{
    if (!syn || !out_s || !out_e || !ensure_parsed(syn)) {
        return false;
    }
    if (offset > syn->len) {
        offset = (uint32_t)syn->len;
    }
#ifdef WSAP_HAS_TREE_SITTER
    if (syn->tree) {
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
    uint32_t line;
    editor_text_locate(syn->source, offset, &line, NULL);
    struct wsap_syntax_outline outline = wsap_syntax_outline_for_lines(syn, line, line + 1);
    bool found = false;
    uint32_t best_span = UINT32_MAX;
    for (size_t i = 0; i < outline.symbol_count; i++) {
        const struct wsap_symbol *s = &outline.symbols[i];
        if (line >= s->start_line && line <= s->end_line) {
            uint32_t span = s->end_line - s->start_line;
            if (!found || span < best_span) {
                *out_s = syntax_line_start(syn, s->start_line);
                *out_e = sym_end_byte(syn, s);
                best_span = span;
                found = true;
            }
        }
    }
    return found;
}
