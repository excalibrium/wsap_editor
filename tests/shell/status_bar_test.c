#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "shell/status_bar.h"
#include "ui/css.h"
#include "paint/scene.h"
#include "ui/surface.h"

/* The tests of the status bar widget. They set the fields through the public
 * API and read the status line. */

struct fixture {
    struct ui_surface surface;
    struct ui_status_bar bar;
    struct css_sheet sheet;
};

static void init(struct fixture *f, const char *css)
{
    *f = (struct fixture){0};
    const struct ui_surface_host host = {0};
    ui_surface_init(&f->surface, &host, f);
    ui_surface_set_scale(&f->surface, (struct css_scale_context){
        .dpi_scale = 1, .cell_w = 8, .cell_h = 16,
    });
    if (css) {
        assert(css_parse(&f->sheet, css));
        ui_surface_set_sheet(&f->surface, &f->sheet);
    }
    ui_status_bar_init(&f->bar);
    assert(ui_surface_set_root(&f->surface, ui_status_bar_widget(&f->bar)));
    ui_surface_resize(&f->surface, (struct vector2i){ .x = 800, .y = 24 });
}

static void destroy(struct fixture *f)
{
    ui_status_bar_clear(&f->bar);
    ui_surface_destroy(&f->surface);
    css_sheet_clear(&f->sheet);
}

static const char *text(struct fixture *f)
{
    static char out[UI_STATUS_BAR_TEXT_MAX];
    ui_status_bar_text(&f->bar, out, sizeof(out));
    return out;
}

/* The line shows the base name, the caret from one, the encoding, and the
 * line ending. */
static void test_fields(void)
{
    struct fixture f;
    init(&f, NULL);
    assert(!strcmp(text(&f), "Untitled  Ln 1, Col 1  UTF-8  LF"));
    ui_status_bar_set_name(&f.bar, "/tmp/notes.txt");
    assert(!strcmp(text(&f), "notes.txt  Ln 1, Col 1  UTF-8  LF"));
    ui_status_bar_set_caret(&f.bar, 11, 4);
    assert(!strcmp(text(&f), "notes.txt  Ln 12, Col 5  UTF-8  LF"));
    ui_status_bar_set_encoding(&f.bar, "UTF-16LE");
    ui_status_bar_set_line_ending(&f.bar, "CRLF");
    assert(!strcmp(text(&f), "notes.txt  Ln 12, Col 5  UTF-16LE  CRLF"));
    destroy(&f);
    puts("ok fields");
}

/* The modified flag is a star after the name. A save clears it. */
static void test_modified_flag(void)
{
    struct fixture f;
    init(&f, NULL);
    ui_status_bar_set_name(&f.bar, "notes.txt");
    ui_status_bar_set_modified(&f.bar, true);
    assert(!strcmp(text(&f), "notes.txt*  Ln 1, Col 1  UTF-8  LF"));
    ui_status_bar_set_modified(&f.bar, false);
    assert(!strcmp(text(&f), "notes.txt  Ln 1, Col 1  UTF-8  LF"));
    destroy(&f);
    puts("ok modified flag");
}

/* The height rule of the sheet wins over the fallback. */
static void test_height(void)
{
    struct fixture f;
    init(&f, ".status-bar { height: 24px; }");
    assert(ui_status_bar_height(&f.bar) == 24);
    destroy(&f);

    init(&f, NULL);
    assert(ui_status_bar_height(&f.bar) == 32);
    destroy(&f);
    puts("ok height");
}

/* A path longer than the text buffer is cut. The widget measures and paints
 * the short text, so it reads no byte past its buffer. */
static void test_long_path(void)
{
    struct fixture f;
    init(&f, NULL);
    char path[900];
    memset(path, 'a', sizeof(path) - 1);
    path[sizeof(path) - 1] = '\0';
    /* Keep one separator, so the cut text starts with a short name. */
    path[sizeof(path) - 2] = '/';
    ui_status_bar_set_name(&f.bar, path);
    static char out[UI_STATUS_BAR_TEXT_MAX];
    size_t length = ui_status_bar_text(&f.bar, out, sizeof(out));
    assert(length < sizeof(out));
    assert(strlen(out) == length);
    /* The measure and the paint of the widget use the same short text. */
    ui_surface_prepare(&f.surface);
    struct ui_scene scene = {0};
    assert(ui_surface_build_scene(&f.surface, &scene));
    ui_scene_destroy(&scene);
    destroy(&f);
    puts("ok long path");
}

/* True when `text` holds only whole UTF-8 sequences. */
static bool whole_utf8(const char *text, size_t length)
{
    size_t i = 0;
    while (i < length) {
        unsigned char lead = (unsigned char)text[i];
        size_t count = lead < 0x80 ? 1 : (lead & 0xE0) == 0xC0 ? 2
                     : (lead & 0xF0) == 0xE0 ? 3 : (lead & 0xF8) == 0xF0 ? 4
                                                                         : 0;
        if (!count || i + count > length)
            return false;
        for (size_t k = 1; k < count; k++)
            if (((unsigned char)text[i + k] & 0xC0) != 0x80)
                return false;
        i += count;
    }
    return true;
}

/* A name that does not fit is cut, and the fixed fields stay. The cut does
 * not split a UTF-8 sequence. */
static void test_long_name_keeps_fields(void)
{
    struct fixture f;
    init(&f, NULL);
    /* Two ASCII bytes, then two-byte characters. A byte cut at an odd
     * offset splits a character. */
    static char name[5001];
    name[0] = 'a';
    name[1] = 'a';
    for (size_t i = 2; i + 1 < sizeof(name); i += 2) {
        name[i] = (char)0xC3;
        name[i + 1] = (char)0xA9;
    }
    name[sizeof(name) - 1] = '\0';
    ui_status_bar_set_name(&f.bar, name);
    ui_status_bar_set_modified(&f.bar, true);
    static char out[UI_STATUS_BAR_TEXT_MAX];
    size_t length = ui_status_bar_text(&f.bar, out, sizeof(out));
    assert(length < sizeof(out));
    assert(strlen(out) == length);
    assert(whole_utf8(out, length));
    const char tail[] = "*  Ln 1, Col 1  UTF-8  LF";
    assert(length > sizeof(tail) - 1);
    assert(!strcmp(out + length - (sizeof(tail) - 1), tail));
    assert(!strncmp(out, "aa\xC3\xA9", 4));
    destroy(&f);
    puts("ok long name keeps fields");
}

/* A short name that ends inside a UTF-8 sequence loses that sequence. The
 * line holds only whole code points. */
static void test_name_ends_inside_sequence(void)
{
    struct fixture f;
    init(&f, NULL);
    ui_status_bar_set_name(&f.bar, "abc\xE6\x97");
    assert(!strcmp(text(&f), "abc  Ln 1, Col 1  UTF-8  LF"));
    ui_status_bar_set_name(&f.bar, "\xF0\x9F\x98");
    assert(!strcmp(text(&f), "  Ln 1, Col 1  UTF-8  LF"));
    ui_status_bar_set_name(&f.bar, "x\xC3\xA9");
    assert(!strcmp(text(&f), "x\xC3\xA9  Ln 1, Col 1  UTF-8  LF"));
    destroy(&f);
    puts("ok name ends inside sequence");
}

int main(void)
{
    test_fields();
    test_modified_flag();
    test_height();
    test_long_path();
    test_long_name_keeps_fields();
    test_name_ends_inside_sequence();
    ui_widget_shutdown();
    puts("status-bar-test: all tests passed");
    return 0;
}
