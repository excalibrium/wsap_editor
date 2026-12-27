#define _POSIX_C_SOURCE 200809L
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "ide/viewers.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef WSAP_HAS_LIBPNG
#include <png.h>
#endif

static void test_markdown(void)
{
    const char *md =
        "# Heading One\n"
        "\n"
        "Hello **bold** and *italic* with `code` and [link](https://example.com).\n"
        "Wrapped line.\n"
        "\n"
        "```c\n"
        "int x = 1;\n"
        "```\n"
        "\n"
        "> Quoted text\n"
        "- item one\n"
        "1. ordered item\n"
        "---\n"
        "| a | b |\n"
        "| - | - |\n";

    wsap_md_doc doc = { 0 };
    assert(wsap_md_parse(md, strlen(md), &doc));
    assert(doc.block_count == 9);

    assert(doc.blocks[0].kind == WSAP_MD_HEADING);
    assert(doc.blocks[0].level == 1);
    assert(strcmp(doc.blocks[0].text, "Heading One") == 0);

    assert(doc.blocks[1].kind == WSAP_MD_PARAGRAPH);
    assert(strcmp(doc.blocks[1].text,
                  "Hello bold and italic with code and link. Wrapped line.") == 0);
    assert(doc.blocks[1].span_count == 4);
    assert(doc.blocks[1].spans[0].kind == WSAP_MD_SPAN_BOLD);
    assert(strncmp(doc.blocks[1].text + doc.blocks[1].spans[0].start,
                   "bold", doc.blocks[1].spans[0].length) == 0);
    assert(doc.blocks[1].spans[1].kind == WSAP_MD_SPAN_ITALIC);
    assert(strncmp(doc.blocks[1].text + doc.blocks[1].spans[1].start,
                   "italic", doc.blocks[1].spans[1].length) == 0);
    assert(doc.blocks[1].spans[2].kind == WSAP_MD_SPAN_CODE);
    assert(strncmp(doc.blocks[1].text + doc.blocks[1].spans[2].start,
                   "code", doc.blocks[1].spans[2].length) == 0);
    assert(doc.blocks[1].spans[3].kind == WSAP_MD_SPAN_LINK);
    assert(strncmp(doc.blocks[1].text + doc.blocks[1].spans[3].start,
                   "link", doc.blocks[1].spans[3].length) == 0);
    assert(strcmp(doc.blocks[1].spans[3].url, "https://example.com") == 0);

    assert(doc.blocks[2].kind == WSAP_MD_CODE_BLOCK);
    assert(strcmp(doc.blocks[2].lang, "c") == 0);
    assert(strcmp(doc.blocks[2].text, "int x = 1;\n") == 0);

    assert(doc.blocks[3].kind == WSAP_MD_QUOTE);
    assert(doc.blocks[4].kind == WSAP_MD_LIST_ITEM && !doc.blocks[4].ordered);
    assert(doc.blocks[5].kind == WSAP_MD_LIST_ITEM && doc.blocks[5].ordered);
    assert(doc.blocks[6].kind == WSAP_MD_RULE);
    assert(doc.blocks[7].kind == WSAP_MD_TABLE_ROW && !doc.blocks[7].is_table_separator);
    assert(doc.blocks[8].kind == WSAP_MD_TABLE_ROW && doc.blocks[8].is_table_separator);

    wsap_md_free(&doc);
}

static void test_table(void)
{
    const char *csv =
        "name,note,score\n"
        "\"Alice, A.\",\"he said \"\"hi\"\"\",10\n"
        "\"Bob\nJr.\",ok,20\n";

    wsap_table_doc doc = { 0 };
    assert(wsap_table_parse(csv, strlen(csv), 0, &doc));
    assert(doc.delimiter == ',');
    assert(doc.row_count == 3);
    assert(doc.col_count == 3);
    assert(strcmp(wsap_table_cell(&doc, 1, 0), "Alice, A.") == 0);
    assert(strcmp(wsap_table_cell(&doc, 1, 1), "he said \"hi\"") == 0);
    assert(strcmp(wsap_table_cell(&doc, 2, 0), "Bob\nJr.") == 0);
    assert(wsap_table_cell(&doc, 5, 0) == NULL);

    wsap_table_move_cell(&doc, 1, 1);
    assert(doc.focus_row == 1 && doc.focus_col == 1 && !doc.has_selection);
    wsap_table_extend_selection(&doc, 1, 1);
    assert(doc.has_selection);
    size_t r0, c0, r1, c1;
    assert(wsap_table_selection_bounds(&doc, &r0, &c0, &r1, &c1));
    assert(r0 == 1 && c0 == 1 && r1 == 2 && c1 == 2);
    wsap_table_clear_selection(&doc);
    assert(!doc.has_selection);
    wsap_table_free(&doc);

    const char *tsv = "a\tb\tc\n1\t2\t3\n";
    assert(wsap_table_parse(tsv, strlen(tsv), 0, &doc));
    assert(doc.delimiter == '\t');
    assert(strcmp(wsap_table_cell(&doc, 1, 2), "3") == 0);
    wsap_table_free(&doc);
}

static void put_u16le(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void put_u32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void test_images_and_svg(void)
{
    /* PPM P6 (2x1: red, green). */
    const uint8_t ppm6[] = {
        'P', '6', '\n', '#', ' ', 'c', '\n', '2', ' ', '1', '\n', '2', '5', '5', '\n',
        255, 0, 0, 0, 255, 0
    };
    struct wsap_image img = { 0 };
    assert(wsap_image_decode(ppm6, sizeof(ppm6), &img));
    assert(img.width == 2 && img.height == 1);
    assert(img.rgba[0] == 255 && img.rgba[1] == 0 && img.rgba[2] == 0 && img.rgba[3] == 255);
    assert(img.rgba[4] == 0 && img.rgba[5] == 255 && img.rgba[6] == 0 && img.rgba[7] == 255);
    wsap_image_free(&img);

    /* PPM P3 (1x1: blue). */
    const char *ppm3 = "P3 1 1 255 0 0 255";
    assert(wsap_image_decode((const uint8_t *)ppm3, strlen(ppm3), &img));
    assert(img.width == 1 && img.height == 1);
    assert(img.rgba[0] == 0 && img.rgba[1] == 0 && img.rgba[2] == 255 && img.rgba[3] == 255);
    wsap_image_free(&img);

    /* Uncompressed 24-bit bottom-up BMP (2x2). */
    uint8_t bmp[54 + 16];
    memset(bmp, 0, sizeof(bmp));
    bmp[0] = 'B';
    bmp[1] = 'M';
    put_u32le(bmp + 2, sizeof(bmp));
    put_u32le(bmp + 10, 54);
    put_u32le(bmp + 14, 40);
    put_u32le(bmp + 18, 2);
    put_u32le(bmp + 22, 2);
    put_u16le(bmp + 26, 1);
    put_u16le(bmp + 28, 24);
    /* Bottom row (y=1): red, blue. */
    bmp[54 + 0] = 0; bmp[54 + 1] = 0; bmp[54 + 2] = 255;
    bmp[54 + 3] = 255; bmp[54 + 4] = 0; bmp[54 + 5] = 0;
    /* Top row (y=0): green, white. */
    bmp[62 + 0] = 0; bmp[62 + 1] = 255; bmp[62 + 2] = 0;
    bmp[62 + 3] = 255; bmp[62 + 4] = 255; bmp[62 + 5] = 255;
    assert(wsap_image_decode(bmp, sizeof(bmp), &img));
    assert(img.width == 2 && img.height == 2);
    assert(img.rgba[0] == 0 && img.rgba[1] == 255 && img.rgba[2] == 0);
    assert(img.rgba[8] == 255 && img.rgba[9] == 0 && img.rgba[10] == 0);
    wsap_image_free(&img);

#ifdef WSAP_HAS_LIBPNG
    {
        uint8_t px[4] = { 12, 34, 56, 200 };
        png_image p;
        memset(&p, 0, sizeof(p));
        p.version = PNG_IMAGE_VERSION;
        p.width = 1;
        p.height = 1;
        p.format = PNG_FORMAT_RGBA;
        png_alloc_size_t sz = 0;
        assert(png_image_write_to_memory(&p, NULL, &sz, 0, px, 0, NULL));
        uint8_t *buf = malloc(sz);
        assert(buf != NULL);
        assert(png_image_write_to_memory(&p, buf, &sz, 0, px, 0, NULL));
        assert(wsap_image_decode(buf, sz, &img));
        assert(img.width == 1 && img.height == 1);
        assert(img.rgba[0] == 12 && img.rgba[1] == 34 && img.rgba[2] == 56 && img.rgba[3] == 200);
        wsap_image_free(&img);
        free(buf);
    }
#endif

    const char *svg =
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"32\" height=\"16\" viewBox=\"0 0 32 16\">"
        "<rect width=\"32\" height=\"16\" fill=\"#ff0000\"/></svg>";
    wsap_svg_info info;
    assert(wsap_svg_parse_info(svg, strlen(svg), &info));
    assert(info.has_width && info.width == 32.0);
    assert(info.has_height && info.height == 16.0);
    assert(info.has_viewbox && info.viewbox_w == 32.0 && info.viewbox_h == 16.0);

#ifdef WSAP_HAS_RSVG
    assert(wsap_svg_rasterize((const uint8_t *)svg, strlen(svg), 16, 8, &img));
    assert(img.width == 16 && img.height == 8);
    assert(img.rgba[0] == 255 && img.rgba[1] == 0 && img.rgba[2] == 0 && img.rgba[3] == 255);
    wsap_image_free(&img);
#endif

    wsap_image_view view;
    wsap_image_view_init(&view);
    assert(view.zoom == 1.0);
    wsap_image_view_zoom_in(&view);
    assert(view.zoom > 1.0);
    wsap_image_view_zoom_out(&view);
    assert(fabs(view.zoom - 1.0) < 1e-9);
    assert(wsap_image_view_fit_to_view(&view, 200, 100, 100, 100));
    assert(fabs(view.zoom - 0.5) < 1e-9);
    wsap_image_view_actual_size(&view);
    assert(view.zoom == 1.0);
    wsap_image_view_reset_zoom(&view);
    assert(view.zoom == 1.0);
}

int main(void)
{
    test_markdown();
    test_table();
    test_images_and_svg();
    printf("PASS: viewers tests\n");
    return 0;
}
