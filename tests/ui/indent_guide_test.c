#ifdef NDEBUG
#undef NDEBUG
#endif

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <wui_tk/font.h>
#include <wui_tk/scene.h>

#include "ui/editor/view.h"

/* Widths that no other rectangle in the text area has. */
#define LINE_W 3
#define ACTIVE_W 5

struct fixture {
    wui_tk_surface surface;
    wui_tk_scene scene;
    wsap_editor_view view;
    float space_w;
};

static void set_text(struct fixture *f, const char *text)
{
    struct editor_document *doc = f->view.doc;
    assert(editor_document_replace(doc, 0u, editor_text_length(editor_document_text(doc)),
                                   text, strlen(text)));
}

static void set_caret(struct fixture *f, uint32_t line)
{
    struct editor_line li;
    assert(editor_text_line(editor_document_text(f->view.doc), line, &li));
    wsap_cursors_set(&f->view.cursors, li.start, li.start);
}

static void build(struct fixture *f)
{
    wui_tk_widget_invalidate_flags(&f->view.widget, WUI_TK_WIDGET_INVALIDATE_PAINT);
    assert(wui_tk_surface_build_scene(&f->surface, &f->scene) == WUI_TK_OK);
}

/* Returns the x position of column 0, taken from the text run of a line that starts
 * with "x". */
static int text_left(const struct fixture *f)
{
    for (uint32_t i = 0; i < f->scene.op_count; i++) {
        const wui_tk_scene_op *op = &f->scene.ops[i];
        if (op->kind != WUI_TK_OP_TEXT_RUN) continue;
        wui_tk_str run = wui_tk_scene_op_text(&f->scene, op);
        if (run.len > 0u && run.data[0] == 'x') return op->bounds_px.x;
    }
    assert(!"no line starts with x");
    return 0;
}

/* Writes each guide as "depth:first-last", with a "*" after the active one, sorted by
 * first line and depth. */
static void describe_guides(const struct fixture *f, char *out, size_t cap)
{
    int left = text_left(f), lh = f->view.line_h;
    out[0] = '\0';
    for (int first = 0; first < 32; first++) {
        for (int depth = 0; depth < 8; depth++) {
            int x = left + (int)((float)(depth * 4) * f->space_w + 0.5f);
            for (uint32_t i = 0; i < f->scene.op_count; i++) {
                const wui_tk_scene_op *op = &f->scene.ops[i];
                wui_tk_rect2i r = op->bounds_px;
                if (op->kind != WUI_TK_OP_RECT || abs(r.x - x) > 1 ||
                    (r.width != LINE_W && r.width != ACTIVE_W) ||
                    r.y != f->view.pad_y + first * lh) {
                    continue;
                }
                assert(r.height > 0 && r.height % lh == 0);
                size_t used = strlen(out);
                snprintf(out + used, cap - used, "%s%d:%d-%d%s", used ? " " : "", depth, first,
                         first + r.height / lh - 1, r.width == ACTIVE_W ? "*" : "");
            }
        }
    }
}

static void check_guides(struct fixture *f, const char *text, uint32_t caret, const char *expected)
{
    set_text(f, text);
    set_caret(f, caret);
    build(f);
    char got[256];
    describe_guides(f, got, sizeof(got));
    if (strcmp(got, expected) != 0) {
        fprintf(stderr, "--- text\n%s\n--- caret line %u\ngot      %s\nexpected %s\n",
                text, caret, got, expected);
        assert(0);
    }
}

static void test_spans(struct fixture *f)
{
    check_guides(f, "x\n    a\n    b\nx\n", 3u, "0:1-2");
    check_guides(f, "x\n    a\n        b\n    c\n        d\nx\n", 5u, "0:1-4 1:2-2 1:4-4");
    check_guides(f, "x\n\ta\n\t\tb\nx\n", 3u, "0:1-2 1:2-2");
    check_guides(f, "x\ny\n", 0u, "");

    /* A line beyond the guide limit closes all of its spans before a new
     * shallow block starts. The fixture describes the first eight depths. */
    char deep[160] = "x\n";
    memset(deep + 2, '\t', 140);
    strcpy(deep + 142, "a\nx\n    b\nx\n");
    check_guides(f, deep, 4u, "0:1-1 1:1-1 2:1-1 3:1-1 4:1-1 5:1-1 6:1-1 7:1-1 0:3-3");

    /* A blank line continues the block after it, and never extends the one before it. */
    check_guides(f, "x\n    a\n\n    b\nx\n", 4u, "0:1-3");
    check_guides(f, "x\n    a\n        b\n\n    c\n\nx\n", 6u, "0:1-4 1:2-2");
    check_guides(f, "x\n    a\n\t\n        b\nx\n", 4u, "0:1-3 1:2-3");
    check_guides(f, "x\n    a\n    \n            \n", 0u, "0:1-1*");

    /* Spaces that do not fill a level add no guide. */
    check_guides(f, "x\n    a\n     b\n   c\nx\n", 4u, "0:1-2");
}

static void test_active(struct fixture *f)
{
    static const char code[] =
        "x {\n    if {\n        a\n\n        b\n    }\n    c\n}\n\nx\n";
    static const struct {
        uint32_t caret;
        const char *expected;
    } cases[] = {
        { 0u, "0:1-6* 1:2-4" }, /* The line that opens a block counts as part of it. */
        { 1u, "0:1-6 1:2-4*" },
        { 2u, "0:1-6 1:2-4*" },
        { 3u, "0:1-6 1:2-4*" },
        { 5u, "0:1-6* 1:2-4" }, /* The line that closes it does not. */
        { 6u, "0:1-6* 1:2-4" },
        { 7u, "0:1-6 1:2-4" },
        { 9u, "0:1-6 1:2-4" },
    };
    for (size_t i = 0u; i < sizeof(cases) / sizeof(cases[0]); i++) {
        check_guides(f, code, cases[i].caret, cases[i].expected);
    }
    /* Only the block with the caret is active, not others at the same depth. */
    check_guides(f, "x\n    a\nx\n    b\nx\n", 3u, "0:1-1 0:3-3*");
    /* An odd indent belongs to the guide on its line. */
    check_guides(f, "x\n    a\n     b\n    c\nx\n", 2u, "0:1-3*");
    /* A deep indent belongs to the line that opens the block. */
    check_guides(f, "x\n        a\nx\n", 1u, "0:1-1* 1:1-1");
    check_guides(f, "    x\n    a\n", 1u, "");
}

static bool has_rect(const struct fixture *f, int width)
{
    for (uint32_t i = 0; i < f->scene.op_count; i++) {
        const wui_tk_scene_op *op = &f->scene.ops[i];
        if (op->kind == WUI_TK_OP_RECT && op->bounds_px.width == width) return true;
    }
    return false;
}

static void test_guide_settings(struct fixture *f)
{
    wsap_indent_guides *guides = &f->view.indent_guides;
    const wsap_indent_guides saved = *guides;
    static const char code[] = "x\n    a\nx\n    b\n";
    int indent_w = (int)(4.0f * f->space_w + 0.5f);

    guides->coloring = WSAP_GUIDE_COLORING_FIXED;
    check_guides(f, code, 1u, "0:1-1* 0:3-3");
    assert(!has_rect(f, indent_w - LINE_W));

    /* The background fills the rest of the level, or all of it without a line. */
    guides->background_coloring = WSAP_GUIDE_COLORING_INDENT_AWARE;
    check_guides(f, code, 1u, "0:1-1* 0:3-3");
    assert(has_rect(f, indent_w - LINE_W) && has_rect(f, indent_w - ACTIVE_W));
    guides->coloring = WSAP_GUIDE_COLORING_DISABLED;
    check_guides(f, code, 1u, "");
    assert(has_rect(f, indent_w));

    guides->enabled = false;
    check_guides(f, code, 1u, "");
    assert(!has_rect(f, indent_w));
    *guides = saved;
}

/* Compares the markers on the first line with expected, which has a "." below each
 * marked space and a ">" below each marked tab. */
static void check_markers(struct fixture *f, enum wsap_show_whitespaces mode, const char *text,
                          uint64_t sel_start, uint64_t sel_end, const char *expected)
{
    f->view.show_whitespaces = mode;
    set_text(f, text);
    wsap_cursors_set(&f->view.cursors, sel_start, sel_end);
    build(f);
    int left = text_left(f), mid = f->view.pad_y + f->view.line_h / 2;
    char got[64];
    size_t len = strcspn(text, "\n");
    memset(got, ' ', len);
    got[len] = '\0';
    for (uint32_t i = 0; i < f->scene.op_count; i++) {
        const wui_tk_scene_op *op = &f->scene.ops[i];
        wui_tk_rect2i r = op->bounds_px;
        if (abs(r.y - mid) > 1) continue;
        bool strip = false;
        if (op->kind == WUI_TK_OP_IMAGE) {
            const wui_tk_image_ref *img = wui_tk_scene_op_cpu_image(&f->scene, op);
            strip = img && img->pixels == f->view.ws_dot_pixels;
        }
        bool dot = op->kind == WUI_TK_OP_RECT && r.width == 2 && r.height == 2;
        bool arrow = op->kind == WUI_TK_OP_RECT && r.height == 1 && r.width > 2;
        if (!strip && !dot && !arrow) continue;
        int from = (int)((float)(r.x - left) / f->space_w);
        int to = (int)((float)(r.x + r.width - 1 - left) / f->space_w);
        /* Turn columns into bytes. */
        size_t byte = 0u;
        for (int col = 0; byte < len; byte++) {
            int next = text[byte] == '\t' ? col + 4 - col % 4 : col + 1;
            if (col <= to && next > from) got[byte] = arrow ? '>' : '.';
            col = next;
        }
    }
    if (strcmp(got, expected) != 0) {
        fprintf(stderr, "mode %d, text [%s]\ngot      [%s]\nexpected [%s]\n",
                (int)mode, text, got, expected);
        assert(0);
    }
}

static void test_whitespace(struct fixture *f)
{
    static const char line[] = "  a b  c\td  \nx\n";
    check_markers(f, WSAP_SHOW_WHITESPACES_SELECTION, line, 0u, 0u,  "            ");
    check_markers(f, WSAP_SHOW_WHITESPACES_SELECTION, line, 1u, 6u,  " . . .      ");
    check_markers(f, WSAP_SHOW_WHITESPACES_SELECTION, line, 9u, 7u,  "        >   ");
    check_markers(f, WSAP_SHOW_WHITESPACES_NONE,      line, 0u, 12u, "            ");
    check_markers(f, WSAP_SHOW_WHITESPACES_ALL,       line, 0u, 0u,  ".. . .. > ..");
    check_markers(f, WSAP_SHOW_WHITESPACES_ALL,       line, 0u, 12u, ".. . .. > ..");
    check_markers(f, WSAP_SHOW_WHITESPACES_BOUNDARY,  line, 0u, 0u,  "..   .. > ..");
    check_markers(f, WSAP_SHOW_WHITESPACES_BOUNDARY,  line, 3u, 5u,  ".. . .. > ..");
    check_markers(f, WSAP_SHOW_WHITESPACES_TRAILING,  line, 0u, 12u, "          ..");

    check_markers(f, WSAP_SHOW_WHITESPACES_BOUNDARY, " a b \nx\n", 0u, 0u, ".   .");
    check_markers(f, WSAP_SHOW_WHITESPACES_TRAILING, "a b\t \nx\n", 0u, 0u, "   >.");
    check_markers(f, WSAP_SHOW_WHITESPACES_TRAILING, "   \nx\n", 0u, 0u, "...");
    f->view.show_whitespaces = WSAP_SHOW_WHITESPACES_SELECTION;
}

int main(void)
{
    wui_tk_font_session *fonts = NULL;
    assert(wui_tk_font_new_session(&fonts) == WUI_TK_OK);
    wui_tk_font_begin_frame(fonts, 1.0f);
    struct fixture *f = calloc(1u, sizeof(*f));
    assert(f);
    wui_tk_surface_init(&f->surface, NULL, NULL);
    wui_tk_surface_set_fonts(&f->surface, fonts);
    assert(wsap_editor_view_init(&f->view, NULL, false, wsap_theme_at(0), fonts, 14));
    f->view.indent_guides.line_width = LINE_W;
    f->view.indent_guides.active_line_width = ACTIVE_W;
    assert(wui_tk_surface_set_root(&f->surface, &f->view.widget));
    wui_tk_surface_set_scale(&f->surface, (wui_tk_css_scale_ctx){ .dpi_scale = 1.0f });
    wui_tk_surface_resize(&f->surface, wui_tk_vec2i_make(900, 600));
    build(f);
    f->space_w = f->view.mono_ascii_adv_px[0];
    assert(f->space_w > 1.0f);

    test_spans(f);
    test_active(f);
    test_guide_settings(f);
    test_whitespace(f);

    wui_tk_scene_destroy(&f->scene);
    wui_tk_surface_destroy(&f->surface);
    wsap_editor_view_destroy(&f->view);
    free(f);
    wui_tk_font_done_session(fonts);
    return 0;
}
