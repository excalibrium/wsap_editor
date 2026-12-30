#ifdef __linux__
#define _GNU_SOURCE
#else
#define _POSIX_C_SOURCE 200809L
#endif
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "editor/document.h"
#include "ui/dispatch.h"
#include "ui/workspace.h"
#include "../test_support.h"

/* Keys that stand for a command. A line break is the Enter key. */
#define NEWLINE "\x01"
#define BELOW "\x02"
#define ABOVE "\x03"
#define ESC "\x1b"

struct newline_case {
    const char *file;
    const char *text; /* A | marks each cursor. */
    const char *keys;
    const char *expected;
};

/* Each of these has to give the same result with Vim mode in Insert mode. */
static const struct newline_case typed[] = {
    { "a.py", "|", "def a():\nx", "def a():\n    x|" },
    { "a.py", "class A:\n    def a(self):|", "\nx", "class A:\n    def a(self):\n        x|" },
    { "a.py", "if x:  # why?|", "\ny", "if x:  # why?\n    y|" },
    { "a.py", "    # note:|", "\nx", "    # note:\n    x|" },
    { "a.py", "s = '#' if a else b:|", "\nx", "s = '#' if a else b:\n    x|" },
    { "a.py", "    x = 1|", "\ny", "    x = 1\n    y|" },
    { "a.py", "def a():| pass", "\n", "def a():\n    |pass" },
    { "a.py", "a = |", "[\n1", "a = [\n    1|\n]" },
    { "a.yaml", "key:|", "\na", "key:\n    a|" },
    { "a.c", "|", "int main() {\nx", "int main() {\n    x|\n}" },
    { "a.c", "int main() { | }", "\nx", "int main() {\n    x|\n}" },
    { "a.c", "int main() {|", "\nx", "int main() {\n    x|" },
    { "a.c", "int main() { // go|", "\nx", "int main() { // go\n    x|" },
    { "a.c", "// see f(|)", "\n", "// see f(\n|)" },
    { "a.c", "{\n    if (a) {\n    }|\n}", "\nx", "{\n    if (a) {\n    }\n    x|\n}" },
    { "a.c", "    f(a)|", "\nx", "    f(a)\n    x|" },
    { "a.c", "default:|", "\nx", "default:\nx|" },
    { "a.c", "  |  x", "\n", "  \n  |  x" },
    { "a.c", "a {|}\nb {|}", "\nx", "a {\n    x|\n}\nb {\n    x|\n}" },
    { "a.c", "a {|}\r\n", "\nx", "a {\r\n    x|\r\n}\r\n" },
    { "a.txt", "  note:|", "\nx", "  note:\n  x|" },
    /* The last line of a block in Python. */
    { "a.py", "def a():\n    if b:\n        return 1|", "\nx", "def a():\n    if b:\n        return 1\n    x|" },
    { "a.py", "def a():\n    return (|)", "1)\nx", "def a():\n    return (1)\nx|" },
    { "a.py", "def a():\n    return b(1,|", "\nx", "def a():\n    return b(1,\n    x|" },
    { "a.py", "def a():\n    return 1 + \\|", "\nx", "def a():\n    return 1 + \\\n    x|" },
    { "a.py", "def a():\n    return| 1", "\n", "def a():\n    return\n    |1" },
    { "a.py", "if a:\n    passed = 1|", "\nx", "if a:\n    passed = 1\n    x|" },
    { "a.py", "if a:\n  while b:\n    # c\n    break  # d|", "\nx", "if a:\n  while b:\n    # c\n    break  # d\n  x|" },
    { "a.py", "pass|", "\nx", "pass\nx|" },
    /* The next part of a block. */
    { "a.py", "if a:\n    b|", "\nelse:\nc", "if a:\n    b\nelse:\n    c|" },
    { "a.py", "def a():\n    if b:\n        return 1|", "\nelif c:", "def a():\n    if b:\n        return 1\n    elif c:|" },
    { "a.py", "if a:\n    if b:\n        c\n    else:\n        d|", "\nelse:",
      "if a:\n    if b:\n        c\n    else:\n        d\nelse:|" },
    { "a.py", "if a:\n    with b:\n        c|", "\nelse:", "if a:\n    with b:\n        c\nelse:|" },
    { "a.py", "try:\n    a|", "\nexcept B:\nc\nfinally:\nd", "try:\n    a\nexcept B:\n    c\nfinally:\n    d|" },
    { "a.py", "if a:\n    b|", "\nelse_value: int", "if a:\n    b\n    else_value: int|" },
    { "a.py", "if a:\n    \"\"\"b|", "\nelse:", "if a:\n    \"\"\"b\n    else:|" },
    { "a.py", "a\n    |", "else:", "a\n    else:|" },
    { "a.lua", "|", "if a then\nb\nelseif c then\nd\nelse\ne\nend\nf",
      "if a then\n    b\nelseif c then\n    d\nelse\n    e\nend\nf|" },
    { "a.lua", "|", "local function a(b, ...) -- c\nfor i = 1, 2 do\nb()\nend\nend",
      "local function a(b, ...) -- c\n    for i = 1, 2 do\n        b()\n    end\nend|" },
    { "a.lua", "|", "a.b = function()\nrepeat\nc()\nuntil d\nend", "a.b = function()\n    repeat\n        c()\n    until d\nend|" },
    { "a.lua", "|", "a(function()\nb()\nend", "a(function()\n    b()\nend|)" },
    { "a.lua", "do\n    |", "endpoint = 1", "do\n    endpoint = 1|" },
    { "a.lua", "do\n    |", "end_", "do\n    end_|" },
    { "a.lua", "do\n    |s", "end", "do\n    end|s" },
    { "a.lua", "f(function() return 1 end)|", "\na", "f(function() return 1 end)\na|" },
    { "a.sh", "|", "if [ $# -gt 1 ]; then\na\nelif b; then\nc\nelse\nd\nfi\ne",
      "if [ $# -gt 1 ]; then\n    a\nelif b; then\n    c\nelse\n    d\nfi\ne|" },
    { "a.sh", "|", "a | while read b; do\nfor c in d\ndo\ne\ndone\ndone",
      "a | while read b; do\n    for c in d\n    do\n        e\n    done\ndone|" },
    { "a.sh", "if a; then\n    |", "find b", "if a; then\n    find b|" },
    { "a.sh", "if a; then\n    |", "find b\nfi", "if a; then\n    find b\nfi|" },
    { "a.sh", "echo what to do|", "\na", "echo what to do\na|" },
    { "a.sh", "case a in|", "\nb)\nc\n;;\n*) d ;;\nesac",
      "case a in\n    b)\n        c\n        ;;\n    *) d ;;\nesac|" },
    { "a.sh", "a=(\n    b)|", "\nc", "a=(\n    b)\n    c|" },
    { "a.yaml", "a: b#c:|", "\nd", "a: b#c:\n    d|" },
    { "a.c", "if (a)\n    |", "else", "if (a)\n    else|" },
    { "a.txt", "if a:\n    |", "else:", "if a:\n    else:|" },
    /* The command does what the key does. */
    { "a.py", "def a():|", NEWLINE "x", "def a():\n    x|" },
    { "a.c", "int main() {|}", NEWLINE "x", "int main() {\n    x|\n}" },
    { "a.py", "def |a():\n", BELOW "x", "def a():\n    x|\n" },
    { "a.c", "ma|in() {\n}", BELOW "x", "main() {\n    x|\n}" },
    { "a.c", "a {\n|}", ABOVE "x", "a {\n    x|\n}" },
    { "a.py", "if a:\n    b|", ABOVE "x", "if a:\n    x|\n    b" },
};

/* These start in Normal mode, with tabs or with two spaces for a level. */
static const struct newline_case tabs[] = {
    { "a.c", "a {\n|b;\n\nc;", ">>", "a {\n\t|b;\n\nc;" },
    { "a.c", "a {\n\t|b;", "<<", "a {\n|b;" },
    { "a.c", "|a {", "ox", "a {\n\tx|" },
    { "a.lua", "do\n\tdo\n\t\t|a", "oend\nend", "do\n\tdo\n\t\ta\n\tend\nend|" },
};
static const struct newline_case narrow[] = {
    { "a.c", "a {\n|b;\n\nc;", ">3j", "a {\n  |b;\n\n  c;" },
    { "a.c", "a {\n    |b;", "<<", "a {\n  |b;" },
    { "a.py", "|if a:", "ox", "if a:\n  x|" },
};

/* These start in Normal mode. */
static const struct newline_case vim[] = {
    { "a.py", "d|ef a():\n    pass", "ox", "def a():\n    x|\n    pass" },
    { "a.py", "if a:\n    |b", "Ox", "if a:\n    x|\n    b" },
    { "a.py", "if a:\n    |b", "ox", "if a:\n    b\n    x|" },
    { "a.c", "|int main() {\n}", "ox", "int main() {\n    x|\n}" },
    { "a.c", "a {\n|}\n", "Ox", "a {\n    x|\n}\n" },
    { "a.c", "a {|\r\n}", "ox", "a {\r\n    x|\r\n}" },
    { "a.py", "|if a:\nif b:", "ox" ESC "jj.", "if a:\n    x\nif b:\n    |x" },
    { "a.py", "|if a:", "ox" ESC "u", "if a|:" },
    { "a.py", "if a:\n    if b:\n        |return", "ox", "if a:\n    if b:\n        return\n    x|" },
    { "a.py", "if a:\n    b\nel|se:\n    c", "Ox", "if a:\n    b\n    x|\nelse:\n    c" },
    { "a.lua", "if a then\n    b\ne|nd", "Ox", "if a then\n    b\n    x|\nend" },
    { "a.lua", "do\n    |a", "oend" ESC "u", "do\n    |a" },
};

static char *read_marked(const wsap_editor_view *ev)
{
    size_t length = 0, used = 0;
    char *text = editor_text_dup(editor_document_text(ev->doc), &length);
    char *out = malloc(length + ev->cursors.count + 1);
    assert(text && out);
    for (size_t i = 0; i <= length; ++i) {
        for (size_t c = 0; c < ev->cursors.count; ++c)
            if (ev->cursors.items[c].head == i) out[used++] = '|';
        if (i < length) out[used++] = text[i];
    }
    out[used] = '\0';
    free(text);
    return out;
}

static void press(wsap_ide *ide, wui_tk_surface *surface, char key)
{
    static const wsap_action_id actions[] = {
        [1] = WSAP_ACT_EDITOR_NEWLINE, [2] = WSAP_ACT_EDITOR_NEWLINE_BELOW, [3] = WSAP_ACT_EDITOR_NEWLINE_ABOVE,
    };
    wui_tk_ui_event event;
    if (key <= 3) {
        wsap_dispatch_action(ide, actions[(int)key], NULL);
        return;
    }
    if (key == '\n' || key == '\x1b')
        event = wui_tk_ui_event_key((wui_tk_key_event){ .key = key == '\n' ? WUI_TK_UI_KEY_ENTER : WUI_TK_UI_KEY_ESCAPE,
                                                        .pressed = true }, 0);
    else
        event = wui_tk_ui_event_text(&key, 1, 0);
    wui_tk_surface_dispatch(surface, &event);
}

/* Uses tabs if tab_size is 0. */
static int run(const char *root, const struct newline_case *test, bool vim_mode, const char *before,
               uint32_t tab_size)
{
    char path[PATH_MAX], plain[256];
    size_t used = 0, count = 0;
    uint64_t at[4];
    for (const char *c = test->text; *c; ++c) {
        if (*c == '|') at[count++] = used;
        else plain[used++] = *c;
    }
    test_path_join(path, sizeof(path), root, test->file);
    test_write_file(path, plain, used);
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;
    ide.settings.vim_mode = vim_mode;
    ide.settings.soft_tabs = tab_size != 0;
    if (tab_size) ide.settings.tab_size = tab_size;
    wsap_ide_build_ui(&ide);
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    assert(wui_tk_surface_set_root(&surface, ide.ui_root));
    wui_tk_surface_resize(&surface, (wui_tk_vec2i){ 1000, 600 });
    wsap_tab *tab = wsap_ide_open_file(&ide, path, 1, 1);
    assert(tab && tab->editor);
    for (const char *c = before; *c; ++c) press(&ide, &surface, *c);
    wsap_cursors_set(&tab->editor->cursors, at[0], at[0]);
    for (size_t i = 1; i < count; ++i)
        assert(wsap_cursors_add(&tab->editor->cursors, (struct wsap_cursor){ .anchor = at[i], .head = at[i] },
                                tab->editor->doc));
    for (const char *c = test->keys; *c; ++c) {
        press(&ide, &surface, *c);
        wsap_editor_view_reparse(tab->editor, false); /* A frame does this. */
    }
    char *result = read_marked(tab->editor);
    bool ok = !strcmp(result, test->expected);
    if (!ok) fprintf(stderr, "--- %s%s\n%s\n--- expected\n%s\n--- got\n%s\n", test->file, vim_mode ? " (vim)" : "",
                     test->text, test->expected, result);
    free(result);
    assert(wui_tk_surface_finish(&surface));
    wsap_ide_destroy(&ide);
    return !ok;
}

int main(void)
{
    char root[PATH_MAX];
    int failed = 0;
    test_temp_dir_create(root, sizeof(root), "newline");
    test_env_isolate(root);
    for (size_t i = 0; i < sizeof(typed) / sizeof(*typed); ++i) {
        failed += run(root, &typed[i], false, "", 4);
        failed += run(root, &typed[i], true, "i", 4);
    }
    for (size_t i = 0; i < sizeof(vim) / sizeof(*vim); ++i) failed += run(root, &vim[i], true, "", 4);
    for (size_t i = 0; i < sizeof(tabs) / sizeof(*tabs); ++i) failed += run(root, &tabs[i], true, "", 0);
    for (size_t i = 0; i < sizeof(narrow) / sizeof(*narrow); ++i) failed += run(root, &narrow[i], true, "", 2);
    test_temp_dir_remove(root);
    if (failed) fprintf(stderr, "%d failed\n", failed);
    return failed != 0;
}
