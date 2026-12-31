#define _XOPEN_SOURCE 700
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <wui_tk/font.h>

#include "ui/terminal/view.h"
#include "../test_support.h"

typedef struct opened_link {
    unsigned urls, files;
    uint32_t line, col;
    char target[4096];
} opened_link;

static void open_url(void *ud, const char *url)
{
    opened_link *opened = ud;
    ++opened->urls;
    snprintf(opened->target, sizeof(opened->target), "%s", url);
}

static void open_file(void *ud, const char *path, uint32_t line, uint32_t col)
{
    opened_link *opened = ud;
    ++opened->files;
    opened->line = line;
    opened->col = col;
    snprintf(opened->target, sizeof(opened->target), "%s", path);
}

static void output(struct wsap_term *term, const char *s)
{
    const char *clear = "\033[2J\033[H";
    assert(wsap_vtcore_feed(term->core, clear, strlen(clear), 0));
    assert(wsap_vtcore_feed(term->core, s, strlen(s), 0));
    term->snapshot_dirty = true;
}

static void pointer(wsap_terminal_view *v, wui_tk_surface *s, int kind, int x, int y, unsigned mods)
{
    wui_tk_pointer_event p = {
        .kind = kind, .button = WUI_TK_POINTER_BUTTON_PRIMARY, .mods = mods,
        .pos = { v->pad_x + lroundf((x + .25f) * v->mono.advance),
                 v->pad_y + y * v->cell_h + v->cell_h / 2 },
    };
    wui_tk_ui_event ev = wui_tk_ui_event_pointer(p, v->last_click_ms + 600);
    wui_tk_surface_dispatch(s, &ev);
}

static void click(wsap_terminal_view *v, wui_tk_surface *s, int col, int row, unsigned mods)
{
    pointer(v, s, WUI_TK_POINTER_MOTION, col, row, mods);
    assert(v->hover_link_valid && wui_tk_widget_tooltip(&v->widget));
    pointer(v, s, WUI_TK_POINTER_PRESS, col, row, mods);
    pointer(v, s, WUI_TK_POINTER_RELEASE, col, row, mods);
}

static void check_links(const char *root, const char *child, const char *target, float scale)
{
    struct wsap_vtcore_options opt = { .scrollback = 100 };
    struct wsap_term term = { .core = wsap_vtcore_new(&opt),
        .snapshot = wsap_vtcore_snapshot_new(), .pty.master_fd = -1 };
    assert(term.core && term.snapshot);
    wui_tk_font_session *fonts = NULL;
    assert(wui_tk_font_new_session(&fonts) == WUI_TK_OK);
    wui_tk_font_begin_frame(fonts, scale);
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);
    wui_tk_surface_set_scale(&surface, (wui_tk_css_scale_ctx){ .dpi_scale = scale });
    wsap_terminal_view view;
    wsap_terminal_view_init(&view, &term, NULL, fonts, 14);
    opened_link opened = {0};
    view.cb_ud = &opened;
    view.on_open_url = open_url;
    wsap_terminal_view_set_open_file_cb(&view, open_file, &opened);
    wsap_project *project = wsap_project_create();
    assert(wsap_project_add_root(project, root));
    view.project = project;
    assert(wui_tk_surface_set_root(&surface, &view.widget));
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make((int)(340 * scale), (int)(200 * scale)));
    wui_tk_surface_prepare(&surface);
    assert(term.cols > 22 && term.cols < 55);
    char text[PATH_MAX + 160];

    const char *url = "https://example.org/wiki/part_(a)/long/path?q=x&mode=direct#info";
    snprintf(text, sizeof(text), "(%s).", url);
    output(&term, text);
    click(&view, &surface, 3, 1, 0);
    assert(opened.urls == 1 && !strcmp(url, opened.target));
    assert(view.hover_link.start == 1 && view.hover_link.end == strlen(url) + 1);
    click(&view, &surface, 9, 0, WUI_TK_UI_MOD_SUPER);
    assert(opened.urls == 2);

    /* A drag, Shift selection or rewritten output must never launch a link. */
    pointer(&view, &surface, WUI_TK_POINTER_PRESS, 1, 0, 0);
    pointer(&view, &surface, WUI_TK_POINTER_MOTION, 6, 0, 0);
    pointer(&view, &surface, WUI_TK_POINTER_RELEASE, 6, 0, 0);
    char *selection = wsap_term_copy_selection(&term);
    assert(selection && !strcmp(selection, "https"));
    free(selection);
    click(&view, &surface, 4, 0, WUI_TK_UI_MOD_SHIFT);
    pointer(&view, &surface, WUI_TK_POINTER_PRESS, 3, 0, 0);
    output(&term, "https://example.org/different");
    pointer(&view, &surface, WUI_TK_POINTER_RELEASE, 3, 0, 0);
    assert(opened.urls == 2);

    output(&term, "src/foo.c:42:7: error");
    click(&view, &surface, 10, 0, 0);
    assert(opened.files == 1 && !strcmp(opened.target, target));
    assert(opened.line == 42 && opened.col == 7);
    assert(view.hover_link.end == strlen("src/foo.c:42:7"));

    const char *prefix = child[0] == '/' ? "" : "/";
    snprintf(text, sizeof(text), "\033]7;file://localhost%s%s\007foo.c", prefix, child);
    output(&term, text);
    click(&view, &surface, 2, 0, WUI_TK_UI_MOD_CTRL);
    assert(opened.files == 2 && !strcmp(opened.target, target) && !opened.line);
    output(&term, "修正: `./foo.c#L8-L13`.");
    click(&view, &surface, 12, 0, 0);
    assert(opened.files == 3 && !strcmp(opened.target, target) && opened.line == 8);
    assert(view.hover_link.start == 7);
    output(&term, "changed 'café name.py:9:4'");
    click(&view, &surface, 15, 0, 0);
    assert(opened.files == 4 && strstr(opened.target, "café name.py") && opened.line == 9);
    assert(opened.col == 4);

    /* OSC 8 labels, even in TUIs that have requested mouse reporting. */
    snprintf(text, sizeof(text),
        "\033[?1000h\033]8;;file://%s%s/caf%%C3%%A9%%20name.py#L7C2\033\\see changes\033]8;;\033\\",
        prefix, child);
    output(&term, text);
    assert(wsap_term_mouse_reporting(&term));
    click(&view, &surface, 8, 0, WUI_TK_UI_MOD_SUPER);
    assert(opened.files == 5 && opened.line == 7 && opened.col == 2);
    assert(strstr(opened.target, "café name.py"));
    assert(view.hover_link.start == 0 && view.hover_link.end == 11);
    output(&term, "\033]8;;http://localhost:3000/\007preview\033]8;;\007");
    click(&view, &surface, 5, 0, 0);
    assert(opened.urls == 3 && !strcmp(opened.target, "http://localhost:3000/"));
    output(&term, "\033[?1000l\033]8;;javascript:alert(1)\007https://fake.invalid\033]8;;\007");
    pointer(&view, &surface, WUI_TK_POINTER_MOTION, 4, 0, 0);
    assert(!view.hover_link_valid && !wui_tk_widget_tooltip(&view.widget));

    snprintf(text, sizeof(text), "file://%s%s:88:2", prefix, target);
    output(&term, text);
    click(&view, &surface, 6, 0, 0);
    assert(opened.files == 6 && !strcmp(opened.target, target));
    assert(opened.line == 88 && opened.col == 2);
    wsap_terminal_link link;
    assert(!wsap_terminal_link_parse(&term, project, "file://remote/tmp/doc", 0, false, &link));
    assert(!wsap_terminal_link_parse(&term, project, "file:///dev/null", 0, true, &link));
    assert(!wsap_terminal_link_parse(&term, project, "foo.c:4294967297", 0, false, &link));
    assert(!wsap_terminal_link_parse(&term, project, "absent.c", 0, false, &link));
    assert(!wsap_terminal_link_parse(&term, project, "src", 0, false, &link));

    /* Contraction apostrophe must not swallow a following quoted path with spaces. */
    assert(wsap_terminal_link_parse(&term, project, "it's 'café name.py:5:2'", 10, false, &link));
    assert(strstr(link.target, "café name.py") && link.line == 5 && link.col == 2);
    /* Bracketed URLs keep balanced brackets and strip an outer closing bracket. */
    assert(wsap_terminal_link_parse(&term, project, "[https://example.org/a[1]]", 5, false, &link));
    assert(link.is_url && !strcmp(link.target, "https://example.org/a[1]"));
    /* Empty HOME must never resolve "~/etc/passwd" to "/etc/passwd". */
    const char *saved_home = getenv("HOME");
    char *home_copy = saved_home ? strdup(saved_home) : NULL;
    assert(setenv("HOME", "", 1) == 0);
    assert(!wsap_terminal_link_parse(&term, project, "~/etc/passwd", 2, false, &link));
    assert(setenv("HOME", root, 1) == 0);
    assert(wsap_terminal_link_parse(&term, project, "~/src/foo.c:3", 4, false, &link));
    assert(!strcmp(link.target, target) && link.line == 3);
    if (home_copy) {
        assert(setenv("HOME", home_copy, 1) == 0);
        free(home_copy);
    } else {
        unsetenv("HOME");
    }
    /* wsap_editor_link_parse walks upward within project root and rejects parents outside it. */
    assert(wsap_editor_link_parse(project, child, "src/foo.c:11", 4, &link));
    assert(!strcmp(link.target, target) && link.line == 11);
    assert(wsap_editor_link_parse(project, child, "foo.c:2", 1, &link));
    assert(!strcmp(link.target, target) && link.line == 2);
    char root_file[PATH_MAX];
    snprintf(root_file, sizeof(root_file), "%s/top.txt", root);
    test_write_string(root_file, "top");
    assert(!wsap_editor_link_parse(NULL, child, "top.txt", 1, &link));
    assert(wsap_editor_link_parse(project, child, "top.txt", 1, &link));
    assert(!strcmp(link.target, root_file));
    assert(!wsap_terminal_link_parse(&term, project, "http://example.org/\x07" "bad", 0, true, &link));
    assert(!wsap_terminal_link_parse(&term, project, "file://localhost/tmp/a%00b", 0, true, &link));
    /* Clean up root_file before the second scale pass. */
    (void)unlink(root_file);

    wui_tk_surface_destroy(&surface);
    wsap_terminal_view_destroy(&view);
    wsap_project_destroy(project);
    wsap_vtcore_snapshot_free(term.snapshot);
    wsap_vtcore_free(term.core);
    free(term.write_buf);
    wui_tk_font_done_session(fonts);
}

int main(void)
{
    char temp[PATH_MAX], root[PATH_MAX], child[PATH_MAX], target[PATH_MAX], other[PATH_MAX];
    test_temp_dir_create(temp, sizeof(temp), "terminal-links");
    assert(realpath(temp, root));
    test_env_isolate(root);
    test_path_join(child, sizeof(child), root, "src");
    assert(!mkdir(child, 0700));
    test_path_join(target, sizeof(target), child, "foo.c");
    test_write_string(target, "foo");
    test_path_join(other, sizeof(other), child, "café name.py");
    test_write_string(other, "café");
#if defined(__APPLE__) || defined(__linux__)
    /* Without OSC 7, use the actual foreground directory after a cd. */
    struct wsap_term *live = wsap_term_create(80, 24, root, "cd src && exec cat", NULL);
    assert(live);
    bool moved = false;
    for (int i = 0; !moved && i < 2000; ++i) {
        char *cwd = wsap_term_cwd(live);
        moved = cwd && !strcmp(cwd, child);
        free(cwd);
        if (!moved) nanosleep(&(struct timespec){0, 1000000L}, NULL);
    }
    assert(moved);
    wsap_terminal_link link;
    assert(wsap_terminal_link_parse(live, NULL, "foo.c:12", 1, false, &link));
    assert(!strcmp(link.target, target) && link.line == 12);
    wsap_term_destroy(live);
#endif
    check_links(root, child, target, 1);
    check_links(root, child, target, 2);
    test_temp_dir_remove(temp);
    puts("ui_terminal_links_test: PASS");
    return 0;
}
