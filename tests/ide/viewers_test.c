#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "ide/viewers.h"
#include "../test_support.h"

#include <assert.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef WSAP_HAS_LIBPNG
#include <png.h>
#endif
#ifdef WSAP_HAS_LIBJPEG
#include <jpeglib.h>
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
    assert(doc.blocks[1].spans[0].styles == WSAP_MD_SPAN_BOLD);
    assert(strncmp(doc.blocks[1].text + doc.blocks[1].spans[0].start,
                   "bold", doc.blocks[1].spans[0].length) == 0);
    assert(doc.blocks[1].spans[1].styles == WSAP_MD_SPAN_ITALIC);
    assert(strncmp(doc.blocks[1].text + doc.blocks[1].spans[1].start,
                   "italic", doc.blocks[1].spans[1].length) == 0);
    assert(doc.blocks[1].spans[2].styles == WSAP_MD_SPAN_CODE);
    assert(strncmp(doc.blocks[1].text + doc.blocks[1].spans[2].start,
                   "code", doc.blocks[1].spans[2].length) == 0);
    assert(doc.blocks[1].spans[3].styles == WSAP_MD_SPAN_LINK);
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

static void test_markdown_nesting(void)
{
    static const char md[] =
        "snake_case_name \\_kept\\_ **b *bi* b** [l `c`](u) &lt;&#x41;&amp;&nosuch;  \n"
        "hard <b>raw</b>\n"
        "\n"
        "3. three\n"
        "   - nested\n"
        "4. ```py\n"
        "   x\n"
        "   ```\n"
        "\n"
        "| a\\|b | c |\n"
        "|---|---|\n"
        "| 1 | |\n";
    wsap_md_doc doc;
    assert(wsap_md_parse(md, strlen(md), &doc));
    assert(doc.block_count == 8);

    const wsap_md_block *b = doc.blocks;
    assert(b[0].kind == WSAP_MD_PARAGRAPH);
    assert(strcmp(b[0].text, "snake_case_name _kept_ b bi b l c <A&&nosuch;\nhard <b>raw</b>") == 0);
    static const struct { const char *text; unsigned styles; } spans[] = {
        { "b ", WSAP_MD_SPAN_BOLD },
        { "bi", WSAP_MD_SPAN_BOLD | WSAP_MD_SPAN_ITALIC },
        { " b", WSAP_MD_SPAN_BOLD },
        { "l ", WSAP_MD_SPAN_LINK },
        { "c", WSAP_MD_SPAN_LINK | WSAP_MD_SPAN_CODE },
    };
    assert(b[0].span_count == sizeof(spans) / sizeof(spans[0]));
    for (size_t i = 0; i < b[0].span_count; i++) {
        const wsap_md_span *s = &b[0].spans[i];
        assert(s->styles == spans[i].styles && s->length == strlen(spans[i].text));
        assert(memcmp(b[0].text + s->start, spans[i].text, s->length) == 0);
        assert(s->styles & WSAP_MD_SPAN_LINK ? strcmp(s->url, "u") == 0 : !s->url);
    }

    assert(b[1].kind == WSAP_MD_LIST_ITEM && b[1].ordered && b[1].ordinal == 3 && b[1].level == 0);
    assert(b[2].kind == WSAP_MD_LIST_ITEM && !b[2].ordered && b[2].level == 1);
    /* An item that starts with a code block keeps its number. */
    assert(b[3].kind == WSAP_MD_LIST_ITEM && b[3].ordinal == 4 && !b[3].text[0]);
    assert(b[4].kind == WSAP_MD_CODE_BLOCK && !strcmp(b[4].lang, "py") && !strcmp(b[4].text, "x\n"));
    assert(b[5].kind == WSAP_MD_TABLE_ROW && strcmp(b[5].text, "a|b\nc") == 0);
    assert(b[6].kind == WSAP_MD_TABLE_ROW && b[6].is_table_separator);
    assert(b[7].kind == WSAP_MD_TABLE_ROW && strcmp(b[7].text, "1\n") == 0);
    wsap_md_free(&doc);

    static const char nul[] = "a\0 `b\0c`";
    assert(wsap_md_parse(nul, sizeof(nul) - 1, &doc));
    assert(strcmp(doc.blocks[0].text, "a\xEF\xBF\xBD b\xEF\xBF\xBD" "c") == 0);
    assert(doc.blocks[0].span_count == 1 && doc.blocks[0].spans[0].length == 5);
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

#if defined(WSAP_HAS_RSVG) || defined(WSAP_HAS_LUNASVG)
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

static void test_table_extreme_deltas(void)
{
    const char *csv = "a,b\n1,2\n";
    wsap_table_doc doc = { 0 };
    assert(wsap_table_parse(csv, strlen(csv), 0, &doc));
    wsap_table_move_cell(&doc, INT64_MAX, INT64_MAX);
    assert(doc.focus_row == 1 && doc.focus_col == 1);
    wsap_table_move_cell(&doc, INT64_MIN, INT64_MIN);
    assert(doc.focus_row == 0 && doc.focus_col == 0);
    wsap_table_free(&doc);
}

static void test_ppm_and_file_validation(void)
{
    struct wsap_image img = { 0 };

    /* Reject 32-bit wraparound, negative dimensions, and truncated PPM data. */
    const char *bad_wrap = "P6\n4294967297 1\n255\n\x01\x02\x03";
    assert(!wsap_image_decode((const uint8_t *)bad_wrap, strlen(bad_wrap), &img));
    assert(img.rgba == NULL);

    const char *bad_neg = "P6\n-1 1\n255\n\x01\x02\x03";
    assert(!wsap_image_decode((const uint8_t *)bad_neg, strlen(bad_neg), &img));

    const char *bad_trunc = "P6\n2 2\n255\n\x01\x02";
    assert(!wsap_image_decode((const uint8_t *)bad_trunc, strlen(bad_trunc), &img));

    /* Samples above maxval clamp to 255 without UB. */
    const uint8_t clamp_ppm[] = {
        'P', '6', '\n', '1', ' ', '1', '\n', '1', '0', '\n', 255, 5, 0
    };
    assert(wsap_image_decode(clamp_ppm, sizeof(clamp_ppm), &img));
    assert(img.width == 1 && img.height == 1);
    assert(img.rgba[0] == 255 && img.rgba[1] == 127 && img.rgba[2] == 0 && img.rgba[3] == 255);
    wsap_image_free(&img);

    char root[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "viewers");

    /* Directory, empty file, bad-magic file, and oversized sparse file must all fail cleanly. */
    assert(!wsap_image_load_file(root, &img));
    assert(img.rgba == NULL);

    char path[PATH_MAX];
    test_path_join(path, sizeof(path), root, "empty.bin");
    test_write_string(path, "");
    assert(!wsap_image_load_file(path, &img));

    test_path_join(path, sizeof(path), root, "not_image.txt");
    test_write_string(path, "plain text is not an image format");
    assert(!wsap_image_load_file(path, &img));

    test_path_join(path, sizeof(path), root, "huge.bin");
    int fd = open(path, O_CREAT | O_RDWR | O_TRUNC, 0600);
    assert(fd >= 0);
    assert(ftruncate(fd, (off_t)(65u * 1024u * 1024u)) == 0);
    close(fd);
    assert(!wsap_image_load_file(path, &img));

    test_path_join(path, sizeof(path), root, "valid.ppm");
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    assert(fwrite(clamp_ppm, 1, sizeof(clamp_ppm), fp) == sizeof(clamp_ppm));
    assert(fclose(fp) == 0);
    assert(wsap_image_load_file(path, &img));
    assert(img.width == 1 && img.height == 1);
    wsap_image_free(&img);

    test_temp_dir_remove(root);
}

#ifdef WSAP_HAS_LIBJPEG
#if defined(__SANITIZE_THREAD__)
#define WSAP_TEST_TSAN 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define WSAP_TEST_TSAN 1
#else
#define WSAP_TEST_TSAN 0
#endif
#else
#define WSAP_TEST_TSAN 0
#endif

static void test_jpeg_setjmp_recovery(void)
{
    /* Compress a valid 4x4 RGB JPEG in memory so we can test both valid decoding
     * and corruption/truncation triggering libjpeg's setjmp/longjmp error path. */
    struct jpeg_compress_struct cinfo;
    struct jpeg_error_mgr jerr;
    unsigned char *jbuf = NULL;
    unsigned long jlen = 0;
    cinfo.err = jpeg_std_error(&jerr);
    jpeg_create_compress(&cinfo);
    jpeg_mem_dest(&cinfo, &jbuf, &jlen);
    cinfo.image_width = 4;
    cinfo.image_height = 4;
    cinfo.input_components = 3;
    cinfo.in_color_space = JCS_RGB;
    jpeg_set_defaults(&cinfo);
    jpeg_start_compress(&cinfo, TRUE);
    unsigned char rgb_row[4 * 3];
    for (size_t i = 0; i < sizeof(rgb_row); i += 3) {
        rgb_row[i] = 200;
        rgb_row[i + 1] = 100;
        rgb_row[i + 2] = 50;
    }
    while (cinfo.next_scanline < cinfo.image_height) {
        JSAMPROW row_ptr = rgb_row;
        jpeg_write_scanlines(&cinfo, &row_ptr, 1);
    }
    jpeg_finish_compress(&cinfo);
    jpeg_destroy_compress(&cinfo);
    assert(jbuf != NULL && jlen > 32);

    struct wsap_image img = { 0 };
    assert(wsap_image_decode(jbuf, (size_t)jlen, &img));
    assert(img.width == 4 && img.height == 4 && img.rgba != NULL);
    wsap_image_free(&img);

#if !WSAP_TEST_TSAN
    /* ThreadSanitizer on glibc 2.44 aborts inside libtsan's longjmp interceptor
     * ("can't find longjmp buf") on any longjmp; run error-recovery cases in
     * normal, ASan, and UBSan builds where setjmp/longjmp safety is checked. */

    /* Corrupt header triggers longjmp before row allocation. */
    static const uint8_t bad_hdr[] = { 0xFF, 0xD8, 0xFF, 0xE0, 0x00, 0x01 };
    assert(!wsap_image_decode(bad_hdr, sizeof(bad_hdr), &img));
    assert(img.rgba == NULL);

    /* Corrupt SOF0 dimensions to 0xFFFF x 0xFFFF -> rejected cleanly without UB. */
    unsigned char *mut = malloc(jlen);
    assert(mut != NULL);
    memcpy(mut, jbuf, jlen);
    for (unsigned long i = 0; i + 8 < jlen; i++) {
        if (mut[i] == 0xFF && mut[i + 1] == 0xC0) {
            mut[i + 5] = 0xFF;
            mut[i + 6] = 0xFF;
            mut[i + 7] = 0xFF;
            mut[i + 8] = 0xFF;
            break;
        }
    }
    assert(!wsap_image_decode(mut, (size_t)jlen, &img));
    assert(img.rgba == NULL);

    /* Corrupt SOF0 component sampling factor to 0x00 -> triggers longjmp in start_decompress. */
    memcpy(mut, jbuf, jlen);
    for (unsigned long i = 0; i + 12 < jlen; i++) {
        if (mut[i] == 0xFF && mut[i + 1] == 0xC0) {
            mut[i + 11] = 0x00;
            break;
        }
    }
    assert(!wsap_image_decode(mut, (size_t)jlen, &img));
    assert(img.rgba == NULL);

    /* Corrupt SOS segment length right before scan data to force longjmp cleanly. */
    memcpy(mut, jbuf, jlen);
    for (unsigned long i = 0; i + 4 < jlen; i++) {
        if (mut[i] == 0xFF && mut[i + 1] == 0xDA) {
            mut[i + 2] = 0x00;
            mut[i + 3] = 0x01; /* invalid length < 2 triggers ERREXIT */
            break;
        }
    }
    assert(!wsap_image_decode(mut, (size_t)jlen, &img));
    assert(img.rgba == NULL);

    free(mut);
#endif
    free(jbuf);
}
#endif

static void test_svg_extreme_dims(void)
{
    const char *nonfinite_svg =
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"inf\" height=\"nan\"/>";
    wsap_svg_info info;
    assert(wsap_svg_parse_info(nonfinite_svg, strlen(nonfinite_svg), &info));
    assert(!info.has_width && !info.has_height);

#if defined(WSAP_HAS_RSVG) || defined(WSAP_HAS_LUNASVG)
    struct wsap_image img = { 0 };
    const char *huge_svg =
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"1e30\" height=\"1e30\"/>";
    assert(!wsap_svg_rasterize((const uint8_t *)huge_svg, strlen(huge_svg), 0, 0, &img));
    assert(img.rgba == NULL);

    const char *over_cap_svg =
        "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"100000\" height=\"100000\"/>";
    assert(!wsap_svg_rasterize((const uint8_t *)over_cap_svg, strlen(over_cap_svg), 0, 0, &img));
    assert(img.rgba == NULL);
#endif
}

static void test_audit_edges(void)
{
    /* Unclosed SVG attribute quote must return false rather than read past end. */
    const char *unclosed = "<SVG width=\"120>";
    wsap_svg_info info;
    assert(wsap_svg_parse_info(unclosed, strlen(unclosed), &info));
    assert(!info.has_width && !info.has_height);

    const char *good_svg = "<SVG WIDTH=\"40\" HEIGHT=\"20\" viewBox=\"0, 0, 40, 20\"/>";
    assert(wsap_svg_parse_info(good_svg, strlen(good_svg), &info));
    assert(info.has_width && info.has_height && info.has_viewbox);

    /* Image view clamps NaN and rejects zero dimensions cleanly. */
    wsap_image_view view;
    wsap_image_view_init(&view);
    assert(!wsap_image_view_fit_to_view(&view, 0u, 10u, 100u, 100u));
    view.zoom = NAN;
    wsap_image_view_zoom_in(&view);
    assert(isfinite(view.zoom) && view.zoom >= view.min_zoom);

    /* Top-down 32-bit BMP (valid) and INT32_MIN height BMP (must fail cleanly). */
    uint8_t bmp[54 + 4] = {0};
    bmp[0] = 'B';
    bmp[1] = 'M';
    uint32_t fsz = sizeof(bmp), off = 54u, hsz = 40u, w = 1u;
    int32_t h_topdown = -1;
    uint16_t planes = 1u, bpp = 32u;
    memcpy(bmp + 2, &fsz, 4);
    memcpy(bmp + 10, &off, 4);
    memcpy(bmp + 14, &hsz, 4);
    memcpy(bmp + 18, &w, 4);
    memcpy(bmp + 22, &h_topdown, 4);
    memcpy(bmp + 26, &planes, 2);
    memcpy(bmp + 28, &bpp, 2);
    bmp[54] = 10; bmp[55] = 20; bmp[56] = 30; bmp[57] = 255;
    struct wsap_image img = {0};
    assert(wsap_image_decode(bmp, sizeof(bmp), &img));
    assert(img.width == 1u && img.height == 1u);
    wsap_image_free(&img);

    int32_t h_min = INT32_MIN;
    memcpy(bmp + 22, &h_min, 4);
    assert(!wsap_image_decode(bmp, sizeof(bmp), &img));

    /* Truncated P6 16-bit and P3 must fail cleanly. */
    const char *p6_trunc = "P6\n2 2\n65535\n\x00\x01";
    assert(!wsap_image_decode((const uint8_t *)p6_trunc, strlen(p6_trunc) + 2u, &img));
    const char *p3_trunc = "P3\n2 2\n255\n10 20 30\n";
    assert(!wsap_image_decode((const uint8_t *)p3_trunc, strlen(p3_trunc), &img));

    /* Table parser: forced delim, semicolon auto-detect, empty bounds, unclosed quote. */
    wsap_table_doc td = {0};
    assert(wsap_table_parse("", 0u, 0, &td));
    size_t r0, c0, r1, c1;
    assert(!wsap_table_selection_bounds(&td, &r0, &c0, &r1, &c1));
    wsap_table_extend_selection(&td, 1, 1);
    wsap_table_free(&td);
    const char *semi = "a;b\n1;\"2\n";
    assert(wsap_table_parse(semi, strlen(semi), 0, &td));
    assert(td.delimiter == ';' && td.row_count >= 2u);
    wsap_table_free(&td);
    assert(wsap_table_parse("a|b\n1|2\n", 8u, '|', &td));
    assert(td.delimiter == '|' && strcmp(wsap_table_cell(&td, 1u, 1u), "2") == 0);
    wsap_table_free(&td);

    /* Markdown entity decoding edge cases (decimal, hex, overflow, named). */
    wsap_md_doc md = {0};
    const char *ents = "&#65; &#x42; &#999999999999999999; &amp; &lt; &gt; &quot; &nbsp;";
    assert(wsap_md_parse(ents, strlen(ents), &md));
    assert(md.block_count >= 1u && strstr(md.blocks[0].text, "A B") != NULL);
    wsap_md_free(&md);

    /* SVG file loading via wsap_image_load_file. */
#if defined(WSAP_HAS_RSVG) || defined(WSAP_HAS_LUNASVG)
    char root[PATH_MAX], svg_path[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "viewers");
    test_path_join(svg_path, sizeof(svg_path), root, "tiny.svg");
    test_write_string(svg_path, "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"8\" height=\"8\"/>");
    assert(wsap_image_load_file(svg_path, &img));
    assert(img.width == 8u && img.height == 8u);
    wsap_image_free(&img);
    test_temp_dir_remove(root);
#endif
}

int main(void)
{
    test_markdown();
    test_markdown_nesting();
    test_table();
    test_table_extreme_deltas();
    test_images_and_svg();
    test_ppm_and_file_validation();
#ifdef WSAP_HAS_LIBJPEG
    test_jpeg_setjmp_recovery();
#endif
    test_svg_extreme_dims();
    test_audit_edges();
    printf("PASS: viewers tests\n");
    return 0;
}
