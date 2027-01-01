#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#ifdef __APPLE__
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE
#endif
#endif
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <assert.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <wui_tk/css.h>
#include <wui_tk/dpi.h>
#include <wui_tk/font.h>
#include <wui_tk/scene.h>

#include "ide/project.h"
#include "ide/search.h"
#include "ui/modals.h"
#include "ui/review.h"
#include "ui/symbol_picker.h"
#include "ui/theme/theme.h"
#include "ui/workspace.h"
#include "../test_support.h"

static double now_ms(void)
{
    struct timespec ts;
    assert(clock_gettime(CLOCK_MONOTONIC, &ts) == 0);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static void populate_synthetic_files(wsap_ide *ide, size_t n)
{
    for (size_t i = 0u; i < ide->picker_count; i++) {
        free(ide->picker_items[i].label);
        free(ide->picker_items[i].detail);
        free(ide->picker_items[i].payload);
    }
    free(ide->picker_items);

    wsap_picker_entry *items = calloc(n, sizeof(*items));
    assert(items != NULL);

    static const char *const DIRS[] = {
        "src/ui", "src/editor", "src/ide", "src/terminal",
        "pkg/net", "pkg/render", "pkg/audio", "pkg/storage",
        "lib/core", "lib/math", "tests/ui", "tests/ide",
    };
    static const char *const STEMS[] = {
        "handler", "buffer", "window", "layout", "parser", "widget",
        "render", "shader", "socket", "stream", "cursor", "keymap",
        "search", "config", "logger", "worker", "module", "model",
    };
    static const char *const EXTS[] = { ".c", ".h", ".rs", ".py", ".ts", ".json" };

    for (size_t i = 0u; i < n; i++) {
        char label[128];
        char detail[256];
        char payload[320];
        if (i == 0u) {
            snprintf(label, sizeof(label), "modals.c");
            snprintf(detail, sizeof(detail), "src/ui/modals.c");
            snprintf(payload, sizeof(payload), "/repo/src/ui/modals.c");
        } else if (i == 1u) {
            snprintf(label, sizeof(label), "modals.h");
            snprintf(detail, sizeof(detail), "src/ui/modals.h");
            snprintf(payload, sizeof(payload), "/repo/src/ui/modals.h");
        } else if (i == 2u) {
            snprintf(label, sizeof(label), "modals_test.c");
            snprintf(detail, sizeof(detail), "tests/ui/modals_test.c");
            snprintf(payload, sizeof(payload), "/repo/tests/ui/modals_test.c");
        } else {
            const char *dir = DIRS[i % (sizeof(DIRS) / sizeof(DIRS[0]))];
            const char *stem = STEMS[(i / 12u) % (sizeof(STEMS) / sizeof(STEMS[0]))];
            const char *ext = EXTS[(i / 7u) % (sizeof(EXTS) / sizeof(EXTS[0]))];
            snprintf(label, sizeof(label), "%s_%05zu%s", stem, i, ext);
            snprintf(detail, sizeof(detail), "%s/sub_%02zu/%s", dir, (i / 64u) % 32u, label);
            snprintf(payload, sizeof(payload), "/repo/%s", detail);
        }
        items[i].label = strdup(label);
        items[i].detail = strdup(detail);
        items[i].payload = strdup(payload);
        items[i].score = 0;
        items[i].index = (int)i;
        assert(items[i].label && items[i].detail && items[i].payload);
    }

    ide->picker_items = items;
    ide->picker_count = n;
    ide->picker_selected = 0u;
}

static wui_tk_widget *picker_list_at(wsap_ide *ide, size_t results_index)
{
    wui_tk_widget *results = wui_tk_widget_child_at(ide->modal_list, results_index);
    assert(results);
    wui_tk_widget *list = wui_tk_widget_child_at(results, 0);
    assert(list && list->ops && strcmp(list->ops->name, "wsap_picker_list") == 0);
    return list;
}

static void assert_picker_scrim(const wsap_ide *ide, const wui_tk_scene *scene)
{
    wui_tk_rect2i box = ide->modal_backdrop->bounds;
    uint8_t alpha = ide->theme->dark ? 148 : 88;
    for (uint32_t i = 0; i < scene->op_count; i++) {
        const wui_tk_scene_op *op = &scene->ops[i];
        if (op->kind == WUI_TK_OP_RECT && op->bounds_px.width == box.width &&
            op->bounds_px.height == box.height && wui_tk_color_to_argb32(op->color0) ==
            wui_tk_color_to_argb32(wui_tk_rgba(0, 0, 0, alpha))) return;
    }
    assert(0 && "Picker background must dim the whole workspace");
}

static const wui_tk_scene_op *scene_text(const wui_tk_scene *scene, const char *needle)
{
    size_t nlen = strlen(needle);
    for (uint32_t i = 0u; i < scene->op_count; i++) {
        const wui_tk_scene_op *op = &scene->ops[i];
        if (op->kind != WUI_TK_OP_TEXT_RUN) continue;
        wui_tk_str s = wui_tk_scene_op_text(scene, op);
        if (s.len == nlen && memcmp(s.data, needle, nlen) == 0) {
            return op;
        }
    }
    return NULL;
}

static bool scene_has_text(const wui_tk_scene *scene, const char *needle)
{
    return scene_text(scene, needle) != NULL;
}

/* File rows show the name and its folder on one line. Other rows show the
 * detail below the label. */
static void assert_picker_match(const wsap_ide *ide, const wui_tk_scene *scene,
                                bool detail_match)
{
    const wsap_picker_entry *item = &ide->picker_items[ide->picker_selected];
    bool file = wsap_modal_lists_files(ide->modal_kind);
    char text[PATH_MAX];
    snprintf(text, sizeof(text), "%.*s",
             (int)(strlen(item->detail) - (file ? strlen(item->label) : 0)), item->detail);
    const wui_tk_scene_op *label = scene_text(scene, item->label);
    const wui_tk_scene_op *detail = scene_text(scene, text);
    assert(label && detail);
    if (file) {
        assert(label->bounds_px.x < detail->bounds_px.x && label->bounds_px.y == detail->bounds_px.y);
    } else {
        assert(label->bounds_px.x == detail->bounds_px.x && label->bounds_px.y < detail->bounds_px.y);
    }
    const wui_tk_scene_op *target = detail_match ? detail : label;
    wui_tk_color bg = wui_tk_color_opacity(wui_tk_color_lerp(
        ide->theme->tok[WSAP_TOK_KEYWORD], ide->theme->fg, 0.32f), 0.34f);
    for (const wui_tk_scene_op *op = scene->ops; op < target; op++) {
        if (op->kind == WUI_TK_OP_RECT && op->bounds_px.x >= target->bounds_px.x &&
            op->bounds_px.y <= target->bounds_px.y &&
            op->bounds_px.y + op->bounds_px.height > target->bounds_px.y &&
            wui_tk_color_to_argb32(op->color0) == wui_tk_color_to_argb32(bg)) return;
    }
    assert(0 && "Match background must appear under the corresponding text");
}

static size_t count_visible_matches(const wsap_ide *ide)
{
    size_t n = 0u;
    for (size_t i = 0u; i < ide->picker_count; i++) {
        if (ide->picker_items[i].score >= 0) n++;
    }
    return n;
}

typedef struct ref_entry {
    const char *label;
    const char *detail;
    int score;
    int index;
} ref_entry;

static int ref_cmp(const void *a, const void *b)
{
    const ref_entry *ea = a;
    const ref_entry *eb = b;
    if (ea->score != eb->score) return ea->score > eb->score ? -1 : 1;
    if (ea->index != eb->index) return ea->index < eb->index ? -1 : 1;
    return 0;
}

static void assert_matches_reference(const wsap_ide *ide, const char *query,
                                     const ref_entry *orig, size_t n)
{
    ref_entry *ref = calloc(n, sizeof(*ref));
    assert(ref != NULL);
    size_t ref_matched = 0u;
    for (size_t i = 0u; i < n; i++) {
        ref[i] = orig[i];
        if (!query || !query[0]) {
            ref[i].score = 0;
            ref_matched++;
        } else {
            ref[i].score = wsap_file_match_score(query, ref[i].detail,
                strlen(ref[i].detail) - strlen(ref[i].label), NULL, 0u, NULL);
            if (ref[i].score >= 0) ref_matched++;
        }
    }
    qsort(ref, n, sizeof(*ref), ref_cmp);

    size_t got_matched = count_visible_matches(ide);
    assert(got_matched == ref_matched);
    for (size_t i = 0u; i < ref_matched; i++) {
        assert(ide->picker_items[i].index == ref[i].index);
        assert(ide->picker_items[i].score == ref[i].score);
    }
    for (size_t i = ref_matched; i < n; i++) {
        assert(ide->picker_items[i].score < 0);
    }
    free(ref);
}

/* 1. Verify O(visible_rows) scene ops with 16,384 items, zero widget churn on
 *    keystroke extensions/backspacing/arrows, exact top results, and scrolling. */
static void test_virtualized_16k_picker_and_zero_churn(wui_tk_font_session *fonts)
{
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.fonts = fonts;
    ide.settings.ui_font_size = 13.0f;
    wsap_modals_build_overlays(&ide);

    wui_tk_css_sheet sheet = { 0 };
    assert(wsap_theme_build_css(ide.theme, "sans-serif", 13, &sheet));

    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);
    wui_tk_surface_set_sheet(&surface, &sheet);
    assert(wui_tk_surface_set_root(&surface, ide.modal_backdrop));
    wui_tk_font_begin_frame(fonts, 1.0f);
    wui_tk_surface_set_scale(&surface, (wui_tk_css_scale_ctx){ .dpi_scale = 1.0f });
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(1280, 800));

    wsap_modals_open(&ide, WSAP_MODAL_FILE_FINDER);
    const size_t N = 16384u;
    populate_synthetic_files(&ide, N);
    wsap_modals_refresh(&ide);

    /* Capture exact child widget pointer identity in ide.modal_list. */
    assert(ide.modal_list != NULL);
    size_t child_count = wui_tk_widget_child_count(ide.modal_list);
    assert(child_count == 3u);
    wui_tk_widget *modes = ide.modal_list->first_child;
    assert(wui_tk_widget_child_count(modes) == 5u);
    wui_tk_widget *footer = ide.modal_list->last_child;
    wui_tk_widget *list_w = picker_list_at(&ide, 1);
    assert(footer);

    /* Build scene for 16,384 items: op count must be O(visible_rows), tiny and bounded. */
    wui_tk_scene scene = { 0 };
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(scene.op_count > 10u);
    assert(scene.op_count < 250u);
    assert(scene_has_text(&scene, "modals.c"));
    assert(!scene_has_text(&scene, "handler_05000.c"));
    wui_tk_scene_destroy(&scene);

    /* Snapshot original entries for exactness check on smaller subset queries. */
    ref_entry *orig = calloc(N, sizeof(*orig));
    assert(orig != NULL);
    for (size_t i = 0u; i < N; i++) {
        orig[i].label = strdup(ide.picker_items[i].label);
        orig[i].detail = strdup(ide.picker_items[i].detail);
        orig[i].index = ide.picker_items[i].index;
    }

    /* Typing incremental query extensions: "m" -> "mo" -> "mod" -> "modals" */
    const char *queries[] = { "m", "mo", "mod", "modals", "mo", "", "ui/mod", "zzzz_none_999", "" };
    for (size_t q = 0u; q < sizeof(queries) / sizeof(queries[0]); q++) {
        snprintf(ide.modal_query, sizeof(ide.modal_query), "%s", queries[q]);
        ide.picker_selected = 0u;
        wsap_modals_refresh(&ide);

        /* Zero child widget churn! Exact same pointers every time. */
        assert(wui_tk_widget_child_count(ide.modal_list) == child_count);
        assert(ide.modal_list->first_child == modes && ide.modal_list->last_child == footer);
        assert(picker_list_at(&ide, 1) == list_w);

        if (strcmp(queries[q], "modals") == 0) {
            assert(count_visible_matches(&ide) == 3u);
            assert(strcmp(ide.picker_items[0].label, "modals.c") == 0);
            assert(strcmp(ide.picker_items[1].label, "modals.h") == 0);
            assert(strcmp(ide.picker_items[2].label, "modals_test.c") == 0);
        } else if (strcmp(queries[q], "ui/mod") == 0) {
            assert(count_visible_matches(&ide) >= 3u);
            assert(strcmp(ide.picker_items[0].label, "modals.c") == 0);
        } else if (strcmp(queries[q], "zzzz_none_999") == 0) {
            assert(count_visible_matches(&ide) == 0u);
            assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
            assert(scene_has_text(&scene, "No matching items"));
            wui_tk_scene_destroy(&scene);
        } else if (queries[q][0] == '\0') {
            assert(count_visible_matches(&ide) == N);
            assert(ide.picker_items[0].index == 0);
            assert(ide.picker_items[1].index == 1);
            assert(ide.picker_items[N - 1u].index == (int)(N - 1u));
        }

        assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
        assert(scene.op_count < 250u);
        if (!strcmp(queries[q], "modals")) assert_picker_match(&ide, &scene, false);
        if (!strcmp(queries[q], "ui/mod")) assert_picker_match(&ide, &scene, true);
        wui_tk_scene_destroy(&scene);
    }

    /* Arrow navigation past 100 rows and to the very end (row 16,383): zero widget churn & scroll-into-view. */
    for (int step = 0; step < 150; step++) {
        wsap_modals_move_selection(&ide, 1, 0);
    }
    assert(ide.picker_selected == 150u);
    assert(wui_tk_widget_child_count(ide.modal_list) == child_count);
    assert(ide.modal_list->first_child == modes && ide.modal_list->last_child == footer);
    assert(picker_list_at(&ide, 1) == list_w);

    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(scene.op_count < 250u);
    assert(scene_has_text(&scene, ide.picker_items[150].label));
    assert(!scene_has_text(&scene, "modals.c"));
    wui_tk_scene_destroy(&scene);

    /* Jump to very last item (16,383) — proves no 100-row cap! */
    wsap_modals_move_selection(&ide, 0, 1);
    assert(ide.picker_selected == N - 1u);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(scene.op_count < 250u);
    assert(scene_has_text(&scene, ide.picker_items[N - 1u].label));
    wui_tk_scene_destroy(&scene);

    /* Jump back to first item. */
    wsap_modals_move_selection(&ide, 0, -1);
    assert(ide.picker_selected == 0u);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(scene_has_text(&scene, "modals.c"));
    wui_tk_scene_destroy(&scene);

    /* Exact equivalence check against brute-force reference on 2,048 items. */
    const size_t REF_N = 2048u;
    populate_synthetic_files(&ide, REF_N);
    ref_entry *ref_orig = calloc(REF_N, sizeof(*ref_orig));
    assert(ref_orig != NULL);
    for (size_t i = 0u; i < REF_N; i++) {
        ref_orig[i].label = strdup(ide.picker_items[i].label);
        ref_orig[i].detail = strdup(ide.picker_items[i].detail);
        ref_orig[i].index = ide.picker_items[i].index;
    }
    const char *ref_queries[] = { "", "m", "mo", "mod", "modu", "mo", "ui/mod", "hdr", "ui", "ui ", "ui h", "ui ha", "ha ui", "" };
    for (size_t q = 0u; q < sizeof(ref_queries) / sizeof(ref_queries[0]); q++) {
        snprintf(ide.modal_query, sizeof(ide.modal_query), "%s", ref_queries[q]);
        wsap_modals_refresh(&ide);
        assert_matches_reference(&ide, ref_queries[q], ref_orig, REF_N);
    }
    for (size_t i = 0u; i < REF_N; i++) {
        free((void *)ref_orig[i].label);
        free((void *)ref_orig[i].detail);
    }
    free(ref_orig);

    for (size_t i = 0u; i < N; i++) {
        free((void *)orig[i].label);
        free((void *)orig[i].detail);
    }
    free(orig);

    assert(wui_tk_surface_finish(&surface));
    wsap_ide_destroy(&ide);
    wui_tk_css_sheet_destroy(&sheet);
}

static void enter_size(wui_tk_surface *surface, const char *value)
{
    wui_tk_input *input = wui_tk_input_of(wui_tk_surface_focused(surface));
    assert(input);
    wui_tk_input_select_all(input);
    wui_tk_ui_event edit = wui_tk_ui_event_text(value, strlen(value), 1);
    assert(wui_tk_surface_dispatch(surface, &edit));
}

static uint64_t check_pixel_samples(wui_tk_surface *surface, wui_tk_font_session *fonts,
                                    float scale, const char *action)
{
    wui_tk_font_begin_frame(fonts, scale);
    wui_tk_surface_set_scale(surface, (wui_tk_css_scale_ctx){ .dpi_scale = scale });
    wui_tk_scene scene = {0};
    assert(wui_tk_surface_build_scene(surface, &scene) == WUI_TK_OK);
    unsigned count = 0;
    int zoom = 0;
    uint64_t generation = 0;
    for (uint32_t i = 0; i < scene.op_count; ++i) {
        const wui_tk_scene_op *op = &scene.ops[i];
        const wui_tk_image_ref *image = wui_tk_scene_op_cpu_image(&scene, op);
        if (!image) continue;
        assert((op->flags & WUI_TK_OP_FLAG_IMAGE_LINEAR) == 0);
        assert(op->uv_px.width > 0 && op->uv_px.height > 0);
        if (!count) {
            generation = image->gen;
            zoom = op->bounds_px.width / op->uv_px.width;
        }
        assert(zoom > 1 && op->bounds_px.width == zoom * op->uv_px.width);
        assert(op->bounds_px.height == zoom * op->uv_px.height);
        bool ink = false;
        for (int y = op->uv_px.y; y < op->uv_px.y + op->uv_px.height; ++y)
            for (int x = op->uv_px.x; x < op->uv_px.x + op->uv_px.width; ++x)
                if (image->pixels[y * image->size.x + x] != image->pixels[0]) ink = true;
        assert(ink);
        ++count;
    }
    assert(count == (action ? 2u : 0u));
    if (action) {
        assert(scene_has_text(&scene, action));
        const wui_tk_scene_op *apply = scene_text(&scene, "Apply");
        assert(apply && apply->bounds_px.y + apply->bounds_px.height <= wui_tk_surface_viewport(surface).y);
    }
    wui_tk_scene_destroy(&scene);
    return generation;
}

static void press_key(wui_tk_surface *surface, wui_tk_ui_key code)
{
    wui_tk_ui_event key = wui_tk_ui_event_key((wui_tk_key_event){ .key = code, .pressed = true }, 0);
    assert(wui_tk_surface_dispatch(surface, &key));
}

static void test_font_pixels(wui_tk_font_session *fonts)
{
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.fonts = fonts;
    wsap_modals_build_overlays(&ide);
    wui_tk_css_sheet sheet = {0};
    assert(wsap_theme_build_css(ide.theme, "sans-serif", 14, &sheet));
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);
    wui_tk_surface_set_sheet(&surface, &sheet);
    assert(wui_tk_surface_set_root(&surface, ide.modal_backdrop));
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(1200, 960));
    wsap_modals_open(&ide, WSAP_MODAL_BUFFER_FONT);
    press_key(&surface, WUI_TK_UI_KEY_TAB);
    enter_size(&surface, "10 pt");
    assert(wsap_modals_font_sample_size(&ide) == 40.0f / 3.0f);
    check_pixel_samples(&surface, fonts, 1, "Use 9.75 pt");
    check_pixel_samples(&surface, fonts, 1.5f, NULL);
    check_pixel_samples(&surface, fonts, 2, "Use 10.125 pt");
    press_key(&surface, WUI_TK_UI_KEY_TAB);
    press_key(&surface, WUI_TK_UI_KEY_ENTER);
    assert(wsap_modals_font_sample_size(&ide) == 13.5f);
    check_pixel_samples(&surface, fonts, 2, NULL);
    enter_size(&surface, "10.25 px");
    assert(wsap_modals_font_sample_size(&ide) == 10.25f);
    assert(ide.settings.buffer_font_size == WSAP_DEFAULT_BUFFER_FONT_SIZE);
    uint64_t first = check_pixel_samples(&surface, fonts, 1, "Use 10 px");
    assert(first && check_pixel_samples(&surface, fonts, 1, "Use 10 px") == first);
    assert(check_pixel_samples(&surface, fonts, 2, "Use 10.5 px") != first);
    press_key(&surface, WUI_TK_UI_KEY_TAB);
    press_key(&surface, WUI_TK_UI_KEY_ENTER);
    assert(ide.modal_kind == WSAP_MODAL_BUFFER_FONT && wsap_modals_font_sample_size(&ide) == 10.5f);
    check_pixel_samples(&surface, fonts, 2, NULL);
    check_pixel_samples(&surface, fonts, 1, "Use 11 px");

    /* A repeating decimal still denotes a whole pixel after applying the
     * suggestion and parsing the rounded label. */
    check_pixel_samples(&surface, fonts, 1.75f, "Use 10.28571 px");
    press_key(&surface, WUI_TK_UI_KEY_TAB);
    press_key(&surface, WUI_TK_UI_KEY_ENTER);
    assert(wsap_modals_font_sample_size(&ide) == 18 / 1.75f);
    enter_size(&surface, "10.28571");
    check_pixel_samples(&surface, fonts, 1.75f, NULL);
    wui_tk_scene scene = {0};
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(scene_has_text(&scene, "18 device px at 175%"));
    wui_tk_scene_destroy(&scene);

    enter_size(&surface, "10");
    check_pixel_samples(&surface, fonts, 1.25f, "Use 10.4 px");
    check_pixel_samples(&surface, fonts, 1.5f, NULL);
    /* Without a suggestion, Tab reaches the other unit and Enter restores
     * focus to the converted value. */
    const char *labels[] = { "7.5", "10" };
    for (size_t i = 0; i < 2; ++i) {
        press_key(&surface, WUI_TK_UI_KEY_TAB);
        press_key(&surface, WUI_TK_UI_KEY_ENTER);
        wui_tk_input *field = wui_tk_input_of(wui_tk_surface_focused(&surface));
        assert(field && !strcmp(wui_tk_input_text(field), labels[i]));
        assert(wsap_modals_font_sample_size(&ide) == 10);
        check_pixel_samples(&surface, fonts, 1.5f, NULL);
    }
    enter_size(&surface, "10.4");
    check_pixel_samples(&surface, fonts, 1.25f, NULL);
    enter_size(&surface, "9.45");
    check_pixel_samples(&surface, fonts, 2, "Use 9.5 px");
    enter_size(&surface, "8");
    check_pixel_samples(&surface, fonts, 1.28f, "Use 8.59375 px");
    enter_size(&surface, "48");
    check_pixel_samples(&surface, fonts, 1.2f, "Use 47.5 px");
    enter_size(&surface, "50");
    check_pixel_samples(&surface, fonts, 2, NULL);
    enter_size(&surface, "40 pt");
    check_pixel_samples(&surface, fonts, 2, NULL);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(scene_has_text(&scene, "Enter 6 to 36 pt"));
    wui_tk_scene_destroy(&scene);
    assert(!wsap_modals_confirm(&ide, false));
    press_key(&surface, WUI_TK_UI_KEY_TAB);
    press_key(&surface, WUI_TK_UI_KEY_ENTER);
    assert(wsap_modals_font_sample_size(&ide) == 40);

    /* Inserting a whole value at once can shrink the list in the same frame. */
    enter_size(&surface, "12");
    check_pixel_samples(&surface, fonts, 1, NULL);
    wsap_modals_move_selection(&ide, 0, 1);
    enter_size(&surface, "10.25");
    check_pixel_samples(&surface, fonts, 1, "Use 10 px");
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    const char *selected = ide.picker_items[ide.picker_selected].label;
    assert(scene_has_text(&scene, selected));
    wui_tk_scene_destroy(&scene);

    /* At 200% the preview collapses. Moving back to 100% reopens it
     * without a size edit or a selection event. */
    enter_size(&surface, "10.5");
    check_pixel_samples(&surface, fonts, 2, NULL);
    check_pixel_samples(&surface, fonts, 1, "Use 11 px");
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(scene_has_text(&scene, selected));
    wui_tk_scene_destroy(&scene);
    wsap_modals_move_selection(&ide, 0, -1);
    enter_size(&surface, "47.75");
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(274, 245));
    check_pixel_samples(&surface, fonts, 1, "Use 48 px");
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    const wui_tk_scene_op *number = scene_text(&scene, "47.75");
    wui_tk_widget *input = wui_tk_surface_focused(&surface);
    assert(input && wui_tk_input_of(input));
    assert(number && number->bounds_px.x >= input->bounds.x + 8);
    wui_tk_scene_destroy(&scene);
    press_key(&surface, WUI_TK_UI_KEY_ESCAPE);
    assert(ide.modal_kind == WSAP_MODAL_NONE && ide.settings.buffer_font_size == WSAP_DEFAULT_BUFFER_FONT_SIZE);
    assert(wui_tk_surface_finish(&surface));
    wsap_ide_destroy(&ide);
    wui_tk_css_sheet_destroy(&sheet);
}

/* 2. Verify mouse wheel scrolling, hover cursor/leave, and primary click across HiDPI scales. */
static void test_mouse_scroll_and_click_hidpi(wui_tk_font_session *fonts)
{
    const float scales[] = { 1.0f, 1.25f, 1.375f, 2.0f };
    for (size_t si = 0u; si < sizeof(scales) / sizeof(scales[0]); si++) {
        float scale = scales[si];
        wsap_ide ide;
        assert(wsap_ide_init(&ide, true));
        ide.fonts = fonts;
        ide.settings.ui_font_size = 13.0f;
        wsap_modals_build_overlays(&ide);

        wui_tk_css_sheet sheet = { 0 };
        assert(wsap_theme_build_css(ide.theme, "sans-serif", 13, &sheet));

        wui_tk_surface surface;
        wui_tk_surface_init(&surface, NULL, NULL);
        wui_tk_surface_set_fonts(&surface, fonts);
        wui_tk_surface_set_sheet(&surface, &sheet);
        assert(wui_tk_surface_set_root(&surface, ide.modal_backdrop));
        wui_tk_font_begin_frame(fonts, scale);
        wui_tk_surface_set_scale(&surface, (wui_tk_css_scale_ctx){ .dpi_scale = scale });
        wui_tk_surface_resize(&surface, wui_tk_vec2i_make(wui_tk_snap_px(scale, 1280.0f),
                                                          wui_tk_snap_px(scale, 800.0f)));

        /* Use Languages picker (50+ languages, clicking confirms and updates active editor!). */
        wsap_tab *tab = wsap_ide_open_new_file(&ide);
        assert(tab && tab->editor);
        wsap_modals_open(&ide, WSAP_MODAL_LANGUAGES);
        assert(ide.picker_count >= 20u);

        wui_tk_scene scene = { 0 };
        assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
        wui_tk_widget *list_w = picker_list_at(&ide, 0);
        assert(list_w != NULL && list_w->bounds.width > 0 && list_w->bounds.height > 0);
        wui_tk_scene_destroy(&scene);

        /* Record item labels at rows 0 and 5. */
        char item0_label[128];
        char item5_label[128];
        snprintf(item0_label, sizeof(item0_label), "%s", ide.picker_items[0].label);
        snprintf(item5_label, sizeof(item5_label), "%s", ide.picker_items[5].label);

        /* Hover over row 2 -> hand cursor; leave -> clears hover cleanly. */
        int32_t row_h_px = wui_tk_snap_px(scale, wsap_picker_row_height(&ide));
        wui_tk_vec2i pt_row2 = {
            list_w->bounds.x + wui_tk_snap_px(scale, 40.0f),
            list_w->bounds.y + row_h_px * 2 + row_h_px / 2,
        };
        wui_tk_ui_event motion = wui_tk_ui_event_pointer((wui_tk_pointer_event){
            .kind = WUI_TK_POINTER_MOTION, .pos = pt_row2,
        }, 1u);
        assert(wui_tk_surface_dispatch(&surface, &motion));
        assert(wui_tk_surface_cursor(&surface) == WUI_TK_CURSOR_HAND);

        wui_tk_ui_event leave = wui_tk_ui_event_pointer((wui_tk_pointer_event){
            .kind = WUI_TK_POINTER_LEAVE,
        }, 1u);
        (void)wui_tk_surface_dispatch(&surface, &leave);
        assert(wui_tk_surface_dispatch(&surface, &motion));
        assert(wui_tk_surface_cursor(&surface) == WUI_TK_CURSOR_HAND);

        wui_tk_ui_event horizontal = wui_tk_ui_event_pointer((wui_tk_pointer_event){
            .kind = WUI_TK_POINTER_SCROLL, .pos = pt_row2, .scroll_x = 1, .notches = true,
        }, 2u);
        assert(!wui_tk_widget_event(list_w, &horizontal));
        horizontal.data.pointer.scroll_x = 0;
        horizontal.data.pointer.scroll_y = -1;
        horizontal.data.pointer.mods = WUI_TK_UI_MOD_SHIFT;
        assert(!wui_tk_widget_event(list_w, &horizontal));

        /* Wheel scroll down by 3 rows using scroll_lines = -3. */
        wui_tk_ui_event scroll = wui_tk_ui_event_pointer((wui_tk_pointer_event){
            .kind = WUI_TK_POINTER_SCROLL, .pos = pt_row2, .scroll_lines = -3,
        }, 2u);
        assert(wui_tk_surface_dispatch(&surface, &scroll));

        /* Rebuild scene: row 0 scrolled off top, row 5 is now at visible slot 2! */
        assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
        assert(!scene_has_text(&scene, item0_label));
        assert(scene_has_text(&scene, item5_label));
        wui_tk_scene_destroy(&scene);

        /* Clicking visible slot 2 (row 2 + scroll 3 = item index 5) confirms item 5! */
        wui_tk_ui_event click = wui_tk_ui_event_pointer((wui_tk_pointer_event){
            .kind = WUI_TK_POINTER_PRESS,
            .button = WUI_TK_POINTER_BUTTON_PRIMARY,
            .pos = pt_row2,
        }, 3u);
        assert(wui_tk_surface_dispatch(&surface, &click));
        assert(ide.modal_kind == WSAP_MODAL_NONE);
        char expected_toast[160];
        snprintf(expected_toast, sizeof(expected_toast), "Language: %s", item5_label);
        assert(strcmp(ide.toast_text, expected_toast) == 0);

        /* Also test distance-based trackpad scrolling at this scale. */
        wsap_modals_open(&ide, WSAP_MODAL_LANGUAGES);
        assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
        list_w = picker_list_at(&ide, 0);
        assert(list_w != NULL);
        wui_tk_scene_destroy(&scene);

        wui_tk_vec2i pt_row0 = {
            list_w->bounds.x + wui_tk_snap_px(scale, 40.0f),
            list_w->bounds.y + row_h_px / 2,
        };
        /* Scroll down exactly two rows in device pixels. */
        wui_tk_ui_event trackpad = wui_tk_ui_event_pointer((wui_tk_pointer_event){
            .kind = WUI_TK_POINTER_SCROLL,
            .pos = pt_row0,
            .scroll_y = -2 * wsap_picker_row_height(&ide) * scale,
        }, 4u);
        assert(wui_tk_surface_dispatch(&surface, &trackpad));
        char item2_label[128];
        snprintf(item2_label, sizeof(item2_label), "%s", ide.picker_items[2].label);
        /* Click top slot (0 + 2 = item 2). */
        wui_tk_ui_event click2 = wui_tk_ui_event_pointer((wui_tk_pointer_event){
            .kind = WUI_TK_POINTER_PRESS,
            .button = WUI_TK_POINTER_BUTTON_PRIMARY,
            .pos = pt_row0,
        }, 5u);
        assert(wui_tk_surface_dispatch(&surface, &click2));
        assert(ide.modal_kind == WSAP_MODAL_NONE);
        snprintf(expected_toast, sizeof(expected_toast), "Language: %s", item2_label);
        assert(strcmp(ide.toast_text, expected_toast) == 0);

        /* The command palette shares the search layout and can match the
         * underlying command name displayed below its human-readable title. */
        wsap_modals_open(&ide, WSAP_MODAL_COMMAND_PALETTE);
        snprintf(ide.modal_query, sizeof(ide.modal_query), "editor::");
        wsap_modals_refresh(&ide);
        assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
        assert(ide.modal_overlay->bounds.width == wui_tk_snap_px(scale, 546));
        assert_picker_scrim(&ide, &scene);
        assert_picker_match(&ide, &scene, true);
        wui_tk_scene_destroy(&scene);

        assert(wui_tk_surface_finish(&surface));
        wsap_ide_destroy(&ide);
        wui_tk_css_sheet_destroy(&sheet);
    }
}

/* 3. Verify File Finder cache hit across reopen and invalidation on file create/delete. */
static void test_file_finder_cache_freshness(const char *root)
{
    char proj_dir[PATH_MAX];
    test_path_join(proj_dir, sizeof(proj_dir), root, "ff-proj");
    test_mkdir_p(proj_dir);
    char f1[PATH_MAX], f2[PATH_MAX], f3[PATH_MAX];
    test_path_join(f1, sizeof(f1), proj_dir, "alpha.c");
    test_path_join(f2, sizeof(f2), proj_dir, "beta.c");
    test_path_join(f3, sizeof(f3), proj_dir, "aardvark.c");
    test_write_string(f2, "int b;\n");
    test_write_string(f1, "int a;\n");

    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;
    wsap_ide_open_folder(&ide, proj_dir);
    assert(wsap_project_root_count(ide.project) == 1);

    for (int pass = 0; pass < 2; ++pass) {
        wsap_modals_open(&ide, WSAP_MODAL_FILE_FINDER);
        assert(ide.picker_count == 2u);
        assert(!strcmp(ide.picker_items[0].payload, f1));
        assert(!strcmp(ide.picker_items[1].payload, f2));
        wsap_modals_close(&ide);
    }

    test_write_string(f3, "int c;\n");
    wsap_modals_open(&ide, WSAP_MODAL_FILE_FINDER);
    assert(ide.picker_count == 3u);
    assert(!strcmp(ide.picker_items[0].payload, f3));
    assert(!strcmp(ide.picker_items[1].payload, f1));
    assert(!strcmp(ide.picker_items[2].payload, f2));
    wsap_modals_close(&ide);

    assert(unlink(f1) == 0);
    wsap_modals_open(&ide, WSAP_MODAL_FILE_FINDER);
    assert(ide.picker_count == 2u);
    assert(!strcmp(ide.picker_items[0].payload, f3));
    assert(!strcmp(ide.picker_items[1].payload, f2));
    wsap_modals_close(&ide);
    wsap_ide_destroy(&ide);
}

static void type_query(wsap_ide *ide, const char *text)
{
    wui_tk_ui_event event = wui_tk_ui_event_text(text, (uint32_t)strlen(text), 0);
    assert(wui_tk_widget_event(wui_tk_input_widget(ide->modal_input), &event));
}

static void open_finder(wsap_ide *ide, const char *query)
{
    wsap_modals_open(ide, WSAP_MODAL_FILE_FINDER);
    if (*query) type_query(ide, query);
}

static const char *row_detail(const wsap_ide *ide, size_t row)
{
    assert(row < ide->picker_count && ide->picker_items[row].score >= 0);
    return ide->picker_items[row].create ? "+" : ide->picker_items[row].detail;
}

static bool offers_file(const wsap_ide *ide)
{
    size_t rows = count_visible_matches(ide);
    for (size_t i = 0; i + 1 < rows; ++i) assert(!ide->picker_items[i].create);
    return rows && ide->picker_items[rows - 1].create;
}

static uint32_t caret_line(const wsap_ide *ide)
{
    uint32_t line = 0;
    const wsap_editor_view *view = wsap_ide_active_editor(ide);
    assert(view && editor_text_locate(editor_document_text(view->doc), wsap_editor_view_caret_offset(view), &line, NULL));
    return line + 1;
}

static void test_file_finder_queries(wui_tk_font_session *fonts, const char *root)
{
    static const char *const names[] = {
        "README.md", "backend/core/log_handlers.py", "backend/core/tasks.py", "backend/user/models.py",
        "backend/user/tasks.py", "backend/user/views.py", "backend/utils/swagger/swagger_hooks.py",
        "web/user/TaskList.tsx",
    };
    enum { COUNT = sizeof(names) / sizeof(names[0]), MODELS = 3, TASKS = 4, VIEWS = 5 };
    char dir[PATH_MAX], other[PATH_MAX], path[COUNT][PATH_MAX], text[4096] = "";
    test_path_join(dir, sizeof(dir), root, "query-proj");
    test_path_join(other, sizeof(other), root, "second-proj");
    for (int i = 1; i <= 90; ++i) snprintf(text + strlen(text), sizeof(text) - strlen(text), "line%d = %d\n", i, i);
    for (size_t i = 0; i < COUNT; ++i) {
        char folder[PATH_MAX];
        test_path_join(path[i], sizeof(path[i]), dir, names[i]);
        const char *slash = strrchr(path[i], '/');
        assert(slash != NULL);
        size_t dir_len = (size_t)(slash - path[i]);
        assert(dir_len < sizeof(folder));
        memcpy(folder, path[i], dir_len);
        folder[dir_len] = '\0';
        test_mkdir_p(folder);
        test_write_string(path[i], text);
    }

    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;
    ide.fonts = fonts;
    wsap_modals_build_overlays(&ide);
    wsap_ide_open_folder(&ide, dir);
    wui_tk_css_sheet sheet = {0};
    assert(wsap_theme_build_css(ide.theme, "sans-serif", 14, &sheet));
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);
    wui_tk_surface_set_sheet(&surface, &sheet);
    assert(wui_tk_surface_set_root(&surface, ide.modal_backdrop));
    wui_tk_font_begin_frame(fonts, 1);
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(1280, 800));
    wui_tk_scene scene = {0};

    /* Every key keeps rows on screen, and the dialog keeps its size. */
    open_finder(&ide, "");
    assert(ide.picker_count == COUNT && !offers_file(&ide) && !strcmp(row_detail(&ide, 0), names[0]));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    wui_tk_rect2i box = ide.modal_overlay->bounds;
    wui_tk_scene_destroy(&scene);
    for (const char *key = "user tasks"; *key; ++key) {
        type_query(&ide, (char[]){*key, '\0'});
        assert(offers_file(&ide) && count_visible_matches(&ide) > 2);
        assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
        assert(wui_tk_rect2i_eq(box, ide.modal_overlay->bounds));
        assert(!scene_has_text(&scene, "No matching items"));
        wui_tk_scene_destroy(&scene);
    }
    assert(count_visible_matches(&ide) == 4 && !strcmp(row_detail(&ide, 0), names[TASKS]));
    assert(!strcmp(row_detail(&ide, 1), "web/user/TaskList.tsx"));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(scene_has_text(&scene, "tasks.py") && scene_has_text(&scene, "backend/user/"));
    assert(scene_has_text(&scene, "Create File: user tasks") && scene_has_text(&scene, "File Finder  (3)"));
    assert_picker_match(&ide, &scene, false);
    assert_picker_match(&ide, &scene, true);
    wui_tk_scene_destroy(&scene);
    assert(wsap_modals_confirm(&ide, false) && !strcmp(wsap_ide_active_tab(&ide)->path, path[TASKS]));

    /* Recent files come first, but Enter does not reopen the active file. */
    assert(wsap_ide_open_file(&ide, path[MODELS], 0, 0) && wsap_ide_open_file(&ide, path[VIEWS], 0, 0));
    wsap_ide_close_tab(&ide, ide.active_pane, 0, false);
    open_finder(&ide, "");
    assert(ide.picker_count == COUNT);
    assert(!strcmp(row_detail(&ide, 0), names[MODELS]) && !strcmp(row_detail(&ide, 1), names[TASKS]));
    assert(!strcmp(row_detail(&ide, 2), names[0]));
    assert(ide.picker_items[0].recent && ide.picker_items[1].recent && !ide.picker_items[2].recent);
    type_query(&ide, "tasks");
    assert(!strcmp(row_detail(&ide, 0), names[TASKS]) && !strcmp(row_detail(&ide, 1), "backend/core/tasks.py"));
    wsap_modals_close(&ide);
    open_finder(&ide, "");
    assert(wsap_modals_confirm(&ide, false) && !strcmp(wsap_ide_active_tab(&ide)->path, path[MODELS]));

    /* A line number moves the caret and the preview. */
    ide.settings.finder_preview = true;
    open_finder(&ide, "tasks user:70");
    assert(!strcmp(row_detail(&ide, 0), names[TASKS]));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(scene_has_text(&scene, "70") && !scene_has_text(&scene, "58") && !scene_has_text(&scene, "82"));
    wui_tk_scene_destroy(&scene);

    /* The preview keeps its scroll position while the same file is selected. */
    wui_tk_widget *preview = wui_tk_widget_child_at(wui_tk_widget_child_at(ide.modal_list, 1), 1);
    wui_tk_ui_event wheel = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_SCROLL, .notches = true, .scroll_y = -2,
        .pos = {preview->bounds.x + 50, preview->bounds.y + 50},
    }, 1);
    assert(wui_tk_surface_dispatch(&surface, &wheel));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    bool top = scene_has_text(&scene, "58"), bottom = scene_has_text(&scene, "82");
    assert(top != bottom);
    wui_tk_scene_destroy(&scene);
    type_query(&ide, " ");
    assert(!strcmp(row_detail(&ide, 0), names[TASKS]));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(scene_has_text(&scene, "58") == top && scene_has_text(&scene, "82") == bottom);
    wui_tk_scene_destroy(&scene);
    assert(wsap_modals_confirm(&ide, false));
    assert(!strcmp(wsap_ide_active_tab(&ide)->path, path[TASKS]) && caret_line(&ide) == 70);
    open_finder(&ide, "views.py:3:4:");
    assert(wsap_modals_confirm(&ide, false) && caret_line(&ide) == 3);
    assert(wsap_editor_view_caret_offset(wsap_ide_active_editor(&ide)) == 2 * strlen("line1 = 1\n") + 3);
    ide.settings.finder_preview = false;

    /* The last row creates the file, unless the query already names one. */
    open_finder(&ide, "README.m");
    assert(offers_file(&ide));
    type_query(&ide, "d");
    assert(!offers_file(&ide) && count_visible_matches(&ide) == 1);
    type_query(&ide, "x");
    assert(offers_file(&ide) && count_visible_matches(&ide) == 1);
    static const char *const refused[] = { "web/", "../a.py", "web/../a.py", "web//a.py", "/tmp/a.py", " ", "./a.py" };
    for (size_t i = 0; i < sizeof(refused) / sizeof(refused[0]); ++i) {
        wsap_modals_close(&ide);
        open_finder(&ide, refused[i]);
        assert(!offers_file(&ide));
    }
    wsap_modals_close(&ide);
    open_finder(&ide, "web/");
    type_query(&ide, "u");
    assert(offers_file(&ide) && !strcmp(row_detail(&ide, 0), "web/user/TaskList.tsx"));
    wsap_modals_close(&ide);
    open_finder(&ide, " web/new/deep/page.ts:4 ");
    assert(offers_file(&ide) && !strcmp(ide.picker_items[0].label, "Create File: web/new/deep/page.ts"));
    char created[PATH_MAX];
    struct stat st;
    test_path_join(created, sizeof(created), dir, "web/new/deep/page.ts");
    assert(stat(created, &st) != 0 && wsap_modals_confirm(&ide, false));
    assert(stat(created, &st) == 0 && !st.st_size && !strcmp(wsap_ide_active_tab(&ide)->path, created));
    open_finder(&ide, "page deep");
    assert(!strcmp(row_detail(&ide, 0), "web/new/deep/page.ts"));
    wsap_modals_close(&ide);

    /* A file that appeared after the scan is opened and keeps its text. */
    open_finder(&ide, "late.py");
    assert(count_visible_matches(&ide) == 1 && offers_file(&ide));
    test_path_join(created, sizeof(created), dir, "late.py");
    test_write_string(created, "a = 1\n");
    assert(wsap_modals_confirm(&ide, false) && !strcmp(wsap_ide_active_tab(&ide)->path, created));
    assert(editor_text_length(editor_document_text(wsap_ide_active_editor(&ide)->doc)) == 6);

    /* With several roots, the folder starts with the name of the root, and a
     * new file belongs to the root of the active file. */
    test_mkdir_p(other);
    test_path_join(created, sizeof(created), other, "README.md");
    test_write_string(created, "b\n");
    assert(wsap_project_add_root(ide.project, other));
    assert(wsap_ide_open_file(&ide, created, 0, 0));
    open_finder(&ide, "second readme");
    assert(!strcmp(row_detail(&ide, 0), "second-proj/README.md"));
    wsap_modals_close(&ide);
    open_finder(&ide, "query readme");
    assert(!strcmp(row_detail(&ide, 0), "query-proj/README.md"));
    wsap_modals_close(&ide);
    open_finder(&ide, "zz.py");
    assert(!strcmp(ide.picker_items[0].label, "Create File: second-proj/zz.py"));

    assert(wui_tk_surface_finish(&surface));
    wsap_ide_destroy(&ide);
    wui_tk_css_sheet_destroy(&sheet);
}

/* 4. Verify transitions between picker modals and non-picker modals (Confirm, Extensions, Go-to-Line). */
static void dummy_action_cb(void *ud) { (*(int *)ud)++; }

static void test_picker_and_non_picker_transitions(wui_tk_font_session *fonts)
{
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.fonts = fonts;
    wsap_modals_build_overlays(&ide);

    /* A pin is a separate icon and must not change the searchable title. */
    wsap_tab *tab = wsap_ide_open_new_file(&ide);
    assert(tab && tab->title);
    tab->pinned = true;
    wsap_modals_open(&ide, WSAP_MODAL_TAB_SWITCHER);
    assert(ide.picker_count == 1 && ide.picker_items[0].pinned);
    assert(!strcmp(ide.picker_items[0].label, tab->title));
    wsap_modals_close(&ide);

    /* Open picker -> switch to New Process -> switch tabs with zero tab-row churn -> switch to Confirm -> back to picker. */
    wsap_modals_open(&ide, WSAP_MODAL_COMMAND_PALETTE);
    assert(wui_tk_widget_child_count(ide.modal_list) == 3u);

    wsap_modals_open(&ide, WSAP_MODAL_NEW_PROCESS);
    assert(wui_tk_widget_child_count(ide.modal_list) == 3u); /* tabs + results + footer */
    wui_tk_widget *tabs_w = wui_tk_widget_child_at(ide.modal_list, 0u);
    wui_tk_widget *np_list_w = picker_list_at(&ide, 1);
    ide.new_process_tab = 2;
    wsap_modals_refresh(&ide);
    assert(wui_tk_widget_child_at(ide.modal_list, 0u) == tabs_w);
    assert(picker_list_at(&ide, 1) == np_list_w);

    /* Switch to Confirm dialog (non-picker). */
    int confirmed = 0;
    wsap_modals_confirm_action(&ide, "Delete?", "Really delete?", "Delete", dummy_action_cb, &confirmed);
    assert(ide.modal_kind == WSAP_MODAL_PROMPT);
    assert(wsap_modals_confirm(&ide, false));
    assert(confirmed == 1);
    assert(ide.modal_kind == WSAP_MODAL_NONE);

    /* Extensions & Tooling modal. */
    wsap_modals_open_extensions(&ide);
    assert(ide.modal_kind == WSAP_MODAL_PROMPT);
    assert(wui_tk_widget_child_count(ide.modal_list) > 3u);
    wsap_modals_close(&ide);

    /* Go-to-Line modal. */
    wsap_modals_open(&ide, WSAP_MODAL_GO_TO_LINE);
    assert(ide.modal_kind == WSAP_MODAL_GO_TO_LINE);
    wsap_modals_close(&ide);

    /* LSP Commands modal: arrow moves & Tab focus toggle keep zero widget churn. */
    wsap_modals_open(&ide, WSAP_MODAL_LSP_COMMANDS);
    assert(wui_tk_widget_child_count(ide.modal_list) == 4u); /* hint + args + results + footer */
    wui_tk_widget *lsp_footer = wui_tk_widget_child_at(ide.modal_list, 3u);
    wui_tk_widget *lsp_hint = wui_tk_widget_child_at(ide.modal_list, 0u);
    wui_tk_widget *lsp_args = wui_tk_widget_child_at(ide.modal_list, 1u);
    wui_tk_widget *lsp_list = picker_list_at(&ide, 2);
    assert(lsp_args->impl.hidden); /* Format takes no args */
    wsap_modals_move_selection(&ide, 2, 0); /* Rename */
    assert(!lsp_args->impl.hidden);
    assert(wsap_modals_toggle_lsp_arguments_focus(&ide));
    assert(ide.lsp_args_focused);
    assert(wui_tk_widget_child_count(ide.modal_list) == 4u);
    assert(wui_tk_widget_child_at(ide.modal_list, 3u) == lsp_footer);
    assert(wui_tk_widget_child_at(ide.modal_list, 0u) == lsp_hint);
    assert(wui_tk_widget_child_at(ide.modal_list, 1u) == lsp_args);
    assert(picker_list_at(&ide, 2) == lsp_list);
    wsap_modals_move_selection(&ide, -2, 0); /* Back to Format */
    assert(lsp_args->impl.hidden);
    assert(!ide.lsp_args_focused);
    wsap_modals_close(&ide);

    /* Reopen Command Palette picker cleanly. */
    wsap_modals_open(&ide, WSAP_MODAL_COMMAND_PALETTE);
    assert(wui_tk_widget_child_count(ide.modal_list) == 3u);
    assert(picker_list_at(&ide, 1));
    wsap_modals_close(&ide);

    wsap_ide_destroy(&ide);
}

/* 5. Benchmark 16,384-item filtering, keystroke extension, arrow navigation, and scene build. */
static void bench_16k_picker(wui_tk_font_session *fonts)
{
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.fonts = fonts;
    ide.settings.ui_font_size = 13.0f;
    wsap_modals_build_overlays(&ide);

    wui_tk_css_sheet sheet = { 0 };
    assert(wsap_theme_build_css(ide.theme, "sans-serif", 13, &sheet));

    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);
    wui_tk_surface_set_sheet(&surface, &sheet);
    assert(wui_tk_surface_set_root(&surface, ide.modal_backdrop));
    wui_tk_font_begin_frame(fonts, 2.0f);
    wui_tk_surface_set_scale(&surface, (wui_tk_css_scale_ctx){ .dpi_scale = 2.0f });
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(2560, 1600));

    wsap_modals_open(&ide, WSAP_MODAL_FILE_FINDER);
    populate_synthetic_files(&ide, 16384u);

    /* 1) Initial open refresh (mask build + empty query) + first scene build */
    double t0 = now_ms();
    wsap_modals_refresh(&ide);
    double t_open_refresh = now_ms() - t0;

    wui_tk_scene scene = { 0 };
    t0 = now_ms();
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    double t_first_scene = now_ms() - t0;
    uint32_t ops_16k = scene.op_count;
    wui_tk_scene_destroy(&scene);

    /* 2) First keystroke "m" (full 16k bitmask + subseq + fuzzy + partition + sort) */
    snprintf(ide.modal_query, sizeof(ide.modal_query), "m");
    t0 = now_ms();
    wsap_modals_refresh(&ide);
    double t_key_m = now_ms() - t0;
    size_t matches_m = count_visible_matches(&ide);

    /* 3) Incremental extension "mo" (scans only matches_m) */
    snprintf(ide.modal_query, sizeof(ide.modal_query), "mo");
    t0 = now_ms();
    wsap_modals_refresh(&ide);
    double t_key_mo = now_ms() - t0;
    size_t matches_mo = count_visible_matches(&ide);

    /* 4) Incremental extension "mod" (scans only matches_mo) + scene build */
    snprintf(ide.modal_query, sizeof(ide.modal_query), "mod");
    t0 = now_ms();
    wsap_modals_refresh(&ide);
    double t_key_mod = now_ms() - t0;
    size_t matches_mod = count_visible_matches(&ide);

    t0 = now_ms();
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    double t_mod_scene = now_ms() - t0;
    uint32_t ops_mod = scene.op_count;
    wui_tk_scene_destroy(&scene);

    /* 5) 100 arrow-key selection moves + 100 scene builds */
    t0 = now_ms();
    for (int i = 0; i < 100; i++) {
        wsap_modals_move_selection(&ide, 1, 0);
    }
    double t_100_arrows = now_ms() - t0;

    t0 = now_ms();
    for (int i = 0; i < 100; i++) {
        wsap_modals_move_selection(&ide, 1, 0);
        assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
        wui_tk_scene_destroy(&scene);
    }
    double t_100_arrow_frames = now_ms() - t0;

    printf("bench_16k_picker (16384 items @ 2.0x HiDPI):\n");
    printf("  initial refresh (masks+empty): %.3f ms, first scene: %.3f ms (%u ops)\n",
           t_open_refresh, t_first_scene, ops_16k);
    printf("  keystroke 'm'   (%5zu hits):  %.3f ms\n", matches_m, t_key_m);
    printf("  keystroke 'mo'  (%5zu hits):  %.3f ms\n", matches_mo, t_key_mo);
    printf("  keystroke 'mod' (%5zu hits):  %.3f ms, scene: %.3f ms (%u ops)\n",
           matches_mod, t_key_mod, t_mod_scene, ops_mod);
    printf("  100x arrow move only:          %.3f ms (%.4f ms/move)\n",
           t_100_arrows, t_100_arrows / 100.0);
    printf("  100x arrow move + build_scene: %.3f ms (%.4f ms/frame)\n",
           t_100_arrow_frames, t_100_arrow_frames / 100.0);

    assert(wui_tk_surface_finish(&surface));
    wsap_ide_destroy(&ide);
    wui_tk_css_sheet_destroy(&sheet);
}

static void wait_for_symbols(wsap_ide *ide)
{
    double deadline = now_ms() + 5000;
    while (ide->sym_scanning && now_ms() < deadline) {
        if (!wsap_modals_poll_async(ide))
            nanosleep(&(struct timespec){.tv_nsec = 1000000}, NULL);
    }
    assert(!ide->sym_scanning);
}

static void test_project_symbols(wui_tk_font_session *fonts, const char *root)
{
    char dir[PATH_MAX], path[PATH_MAX], other[PATH_MAX];
    test_path_join(dir, sizeof(dir), root, "symbols");
    test_mkdir_p(dir);
    test_path_join(path, sizeof(path), dir, "provider.py");
    test_path_join(other, sizeof(other), dir, "extract.py");
    test_write_string(path, "");
    test_write_string(other, "# module\ndef extract_providers():\n    return registry\n");

    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;
    ide.settings.buffer_font_size = 14;
    ide.fonts = fonts;
    wsap_modals_build_overlays(&ide);
    assert(wsap_project_add_root(ide.project, dir));
    wsap_tab *tab = wsap_ide_open_file(&ide, path, 1, 1);
    assert(tab && tab->editor);
    const char src[] = "class XProvider:\n    expiration = 30\n    def login(self): pass\n";
    assert(editor_document_replace(tab->editor->doc, 0, 0, src, strlen(src)));

    wui_tk_css_sheet sheet = {0};
    assert(wsap_theme_build_css(ide.theme, "sans-serif", 14, &sheet));
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);
    wui_tk_surface_set_sheet(&surface, &sheet);
    assert(wui_tk_surface_set_root(&surface, ide.modal_backdrop));
    wui_tk_font_begin_frame(fonts, 1);
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(720, 520));

    wsap_modals_open(&ide, WSAP_MODAL_PROJECT_SYMBOLS);
    wait_for_symbols(&ide);
    /* The rows of the previous query stay until the worker answers. */
    wui_tk_ui_event text = wui_tk_ui_event_text("x", 1, 0);
    size_t before = ide.picker_count;
    const wsap_picker_entry *rows = ide.picker_items;
    assert(before > 3 && wui_tk_widget_event(wui_tk_input_widget(ide.modal_input), &text));
    assert(ide.sym_scanning && ide.picker_count == before && ide.picker_items == rows);
    wait_for_symbols(&ide);
    text = wui_tk_ui_event_text("  pr o", 6, 0);
    assert(wui_tk_widget_event(wui_tk_input_widget(ide.modal_input), &text));
    assert(ide.picker_count);
    wait_for_symbols(&ide);
    assert(ide.picker_count == 3);
    assert(!strcmp(ide.picker_items[0].label, "XProvider"));
    assert(!strcmp(ide.picker_items[0].detail, "provider.py"));
    assert(ide.picker_items[0].symbol_kind == WSAP_SYM_CLASS);
    assert(ide.picker_items[1].symbol_lang == WSAP_LANG_PYTHON);
    assert(!strcmp(ide.picker_items[1].label, "extract_providers"));
    assert(ide.picker_items[1].line == 2 && ide.picker_items[1].col == 1);
    assert(ide.picker_items[2].symbol_kind == WSAP_SYM_VARIABLE);
    assert(ide.picker_items[2].line == 2 && ide.picker_items[2].col == 5);

    wui_tk_scene scene = {0};
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert_picker_scrim(&ide, &scene);
    assert(!scene_has_text(&scene, "Project Symbols"));
    assert(scene_has_text(&scene, "class ") && scene_has_text(&scene, "def "));
    assert(scene_has_text(&scene, "extract.py") && scene_has_text(&scene, ":2"));
    assert(scene_has_text(&scene, "expiration"));
    assert(!scene_has_text(&scene, "login"));
    bool colored = false, highlighted = false;
    for (uint32_t i = 0; i < scene.op_count; i++) {
        const wui_tk_scene_op *op = &scene.ops[i];
        if (op->kind == WUI_TK_OP_RECT && op->bounds_px.height == 22 &&
            op->bounds_px.width > 20 && op->bounds_px.width < 50) highlighted = true;
        if (op->kind != WUI_TK_OP_TEXT_RUN) continue;
        wui_tk_str s = wui_tk_scene_op_text(&scene, op);
        if (s.len == 9 && !memcmp(s.data, "XProvider", 9))
            colored = wui_tk_color_to_argb32(op->color0) ==
                      wui_tk_color_to_argb32(ide.theme->tok[WSAP_TOK_TYPE]);
    }
    assert(colored && highlighted);
    wui_tk_scene_destroy(&scene);

    wui_tk_key_event toggle = {.pressed = 1, .text = 'p', .key = WUI_TK_UI_KEY_CHAR};
#ifdef __APPLE__
    toggle.mods = WUI_TK_UI_MOD_SUPER | WUI_TK_UI_MOD_ALT;
#else
    toggle.mods = WUI_TK_UI_MOD_CTRL | WUI_TK_UI_MOD_ALT;
#endif
    wui_tk_ui_event key = wui_tk_ui_event_key(toggle, 1);
    assert(wui_tk_surface_dispatch(&surface, &key));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(scene_has_text(&scene, "login")); /* Unsaved source. */
    wui_tk_widget *results = wui_tk_widget_child_at(ide.modal_list, 1);
    wui_tk_widget *preview = wui_tk_widget_child_at(results, 1);
    assert(preview && !preview->impl.hidden && preview->bounds.width > 300);
    assert(ide.modal_overlay->bounds.width <= 720);
    wui_tk_scene_destroy(&scene);

    key = wui_tk_ui_event_key((wui_tk_key_event){.key = WUI_TK_UI_KEY_DOWN, .pressed = 1}, 2);
    assert(wui_tk_surface_dispatch(&surface, &key));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(!scene_has_text(&scene, "login") && scene_has_text(&scene, "registry"));
    assert(ide.picker_selected == 1 && !strcmp(ide.modal_query, "x  pr o"));
    assert(ide.active_pane->tab_count == 1 && wsap_ide_active_tab(&ide) == tab);
    assert(wsap_cursors_primary(&tab->editor->cursors)->head == 0);
    wui_tk_scene_destroy(&scene);

    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(480, 320));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    wui_tk_widget *footer = ide.modal_list->last_child;
    wui_tk_widget *button = wui_tk_widget_child_at(footer, 0);
    assert(preview->bounds.y + preview->bounds.height <= button->bounds.y);
    assert(button->bounds.y + button->bounds.height <= 320);
    assert(scene_has_text(&scene, "registry"));
    wui_tk_scene_destroy(&scene);

    wui_tk_ui_event click = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_PRESS, .button = WUI_TK_POINTER_BUTTON_PRIMARY,
        .pos = {button->bounds.x + 12, button->bounds.y + 12},
    }, 3);
    assert(wui_tk_surface_dispatch(&surface, &click));
    click.data.pointer.kind = WUI_TK_POINTER_RELEASE;
    assert(wui_tk_surface_dispatch(&surface, &click));
    assert(preview->impl.hidden && !ide.settings.finder_preview);

    /* Enter waits for the rows of the last query. */
    text = wui_tk_ui_event_text("q", 1, 3);
    assert(wui_tk_widget_event(wui_tk_input_widget(ide.modal_input), &text));
    wait_for_symbols(&ide);
    assert(!ide.picker_count);
    wui_tk_input_set_text(ide.modal_input, "");
    snprintf(ide.modal_query, sizeof(ide.modal_query), "%s", "");
    text = wui_tk_ui_event_text("login", 5, 3);
    assert(wui_tk_widget_event(wui_tk_input_widget(ide.modal_input), &text));
    wait_for_symbols(&ide);
    assert(!strcmp(ide.picker_items[0].label, "login"));
    wui_tk_input_set_text(ide.modal_input, "");
    text = wui_tk_ui_event_text("extract_providers", 17, 3);
    assert(wui_tk_widget_event(wui_tk_input_widget(ide.modal_input), &text));
    assert(!strcmp(ide.picker_items[0].label, "login"));
    key = wui_tk_ui_event_key((wui_tk_key_event){.key = WUI_TK_UI_KEY_ENTER, .pressed = 1}, 4);
    assert(wui_tk_surface_dispatch(&surface, &key));
    assert(ide.modal_kind == WSAP_MODAL_PROJECT_SYMBOLS);
    wait_for_symbols(&ide);
    assert(ide.modal_kind == WSAP_MODAL_NONE);
    assert(!strcmp(wsap_ide_active_tab(&ide)->path, other));
    assert(wsap_cursors_primary(&wsap_ide_active_editor(&ide)->cursors)->head == strlen("# module\n"));

    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(720, 520));
    wsap_modals_open(&ide, WSAP_MODAL_OUTLINE);
    assert(ide.picker_count && ide.picker_items[0].line == 2 && ide.picker_items[0].col == 1);
    key = wui_tk_ui_event_key(toggle, 5);
    assert(wui_tk_surface_dispatch(&surface, &key));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(scene_has_text(&scene, "registry"));
    wui_tk_scene_destroy(&scene);
    assert(wsap_modals_confirm(&ide, false));
    assert(wsap_cursors_primary(&wsap_ide_active_editor(&ide)->cursors)->head == strlen("# module\n"));

    wsap_ide_split_pane(&ide, WSAP_SPLIT_HORIZONTAL, false);
    wsap_tab *untitled = wsap_ide_active_tab(&ide);
    assert(untitled && !untitled->path && wsap_ide_find_open_document(&ide, path) == tab->editor->doc);
    /* The preview stays open for the next dialog until it is closed. */
    wsap_modals_open(&ide, WSAP_MODAL_FILE_FINDER);
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(ide.modal_overlay->bounds.width == 704 && scene_has_text(&scene, "registry"));
    wui_tk_scene_destroy(&scene);
    key = wui_tk_ui_event_key(toggle, 5);
    assert(wui_tk_surface_dispatch(&surface, &key));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(ide.modal_overlay->bounds.width == 546);
    assert_picker_scrim(&ide, &scene);
    assert(scene_has_text(&scene, "extract.py"));
    assert(scene_has_text(&scene, "Modified"));
    assert(ide.modal_overlay->bounds.height < 260);
    assert(scene_has_text(&scene, "Preview") && scene_has_text(&scene, "Open to Side"));
#ifdef __APPLE__
    assert(scene_has_text(&scene, "Cmd+Enter"));
#else
    assert(scene_has_text(&scene, "Ctrl+Enter"));
#endif
    int top = ide.modal_overlay->bounds.y;
    wui_tk_scene_destroy(&scene);

    /* The source is unsaved in the other pane. Filtering must neither switch
     * tabs nor leave old code visible when the query stops matching. */
    key = wui_tk_ui_event_key(toggle, 6);
    assert(wui_tk_surface_dispatch(&surface, &key));
    text = wui_tk_ui_event_text("provider", 8, 6);
    assert(wui_tk_widget_event(wui_tk_input_widget(ide.modal_input), &text));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(scene_has_text(&scene, "login"));
    assert(ide.modal_overlay->bounds.y == top);
    assert(!wsap_modals_confirm(&ide, true));
    assert(ide.modal_kind == WSAP_MODAL_FILE_FINDER && wsap_ide_active_tab(&ide) == untitled);
    wui_tk_scene_destroy(&scene);
    text = wui_tk_ui_event_text("zzzz", 4, 7);
    assert(wui_tk_widget_event(wui_tk_input_widget(ide.modal_input), &text));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(scene_has_text(&scene, "Create File: providerzzzz") && scene_has_text(&scene, "File Finder  (0)"));
    assert(!scene_has_text(&scene, "login") && !scene_has_text(&scene, "Preview unavailable"));
    assert(wsap_ide_active_tab(&ide) == untitled);
    wui_tk_scene_destroy(&scene);

    wsap_lsp_location ref = {.uri = wsap_lsp_path_to_uri(other), .range.start.line = 1};
    assert(ref.uri);
    wsap_modals_open_references(&ide, &ref, 1);
    free(ref.uri);
    assert(ide.picker_count == 1 && !strcmp(ide.picker_items[0].label, "extract.py:2:1"));
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    assert(scene_has_text(&scene, "registry"));
    assert(wsap_ide_active_tab(&ide) == untitled);
    wui_tk_scene_destroy(&scene);
    assert(wsap_modals_confirm(&ide, false));
    assert(!strcmp(wsap_ide_active_tab(&ide)->path, other));
    assert(wsap_cursors_primary(&wsap_ide_active_editor(&ide)->cursors)->head == strlen("# module\n"));

    wsap_pane *original_pane = ide.active_pane;
    wsap_modals_open(&ide, WSAP_MODAL_FILE_FINDER);
    text = wui_tk_ui_event_text("provider", 8, 9);
    assert(wui_tk_widget_event(wui_tk_input_widget(ide.modal_input), &text));
    assert(wsap_modals_confirm(&ide, false));
    assert(ide.active_pane != original_pane && wsap_ide_active_tab(&ide) == tab);
    wsap_pane *live = ide.active_pane;
    wsap_modals_open(&ide, WSAP_MODAL_RECENT_FILES);
    text = wui_tk_ui_event_text("extract", 7, 10);
    assert(wui_tk_widget_event(wui_tk_input_widget(ide.modal_input), &text));
    key = wui_tk_ui_event_key((wui_tk_key_event){
        .key = WUI_TK_UI_KEY_ENTER, .pressed = true, .mods = WUI_TK_UI_MOD_CTRL
    }, 11);
    assert(wui_tk_surface_dispatch(&surface, &key));
    assert(ide.modal_kind == WSAP_MODAL_NONE && ide.active_pane != live && ide.active_pane != original_pane);
    assert(!strcmp(wsap_ide_active_tab(&ide)->path, other));
    assert(wui_tk_surface_finish(&surface));
    wsap_ide_destroy(&ide);
    wui_tk_css_sheet_destroy(&sheet);
}

static void test_modal_input_and_rename_regressions(const char *root)
{
    char dir[PATH_MAX], old_file[PATH_MAX], new_file[PATH_MAX];
    test_path_join(dir, sizeof(dir), root, "rename_proj");
    test_mkdir_p(dir);
    test_path_join(old_file, sizeof(old_file), dir, "alpha.txt");
    test_path_join(new_file, sizeof(new_file), dir, "beta.txt");
    test_write_string(old_file, "first line\nsecond line\nthird line\n");

    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;
    wsap_ide_open_folder(&ide, dir);
    wsap_tab *tab_a = wsap_ide_open_file(&ide, old_file, 1u, 1u);
    assert(tab_a != NULL);

    /* Go-to-line rejects negative/overflow lines and columns, and accepts valid line:col. */
    wsap_modals_open(&ide, WSAP_MODAL_GO_TO_LINE);
    snprintf(ide.modal_query, sizeof(ide.modal_query), "-1");
    assert(!wsap_modals_confirm(&ide, false));
    snprintf(ide.modal_query, sizeof(ide.modal_query), "999999999999");
    assert(!wsap_modals_confirm(&ide, false));
    snprintf(ide.modal_query, sizeof(ide.modal_query), "1:-5");
    assert(!wsap_modals_confirm(&ide, false));
    snprintf(ide.modal_query, sizeof(ide.modal_query), "1:999999999999");
    assert(!wsap_modals_confirm(&ide, false));
    snprintf(ide.modal_query, sizeof(ide.modal_query), "2:3");
    assert(wsap_modals_confirm(&ide, false));
    wsap_editor_view *ev = wsap_ide_active_editor(&ide);
    assert(ev && wsap_cursors_primary_const(&ev->cursors)->head == strlen("first line\n") + 2u);

    /* New-process attach rejects negative and >INT_MAX PIDs. */
    wsap_modals_open(&ide, WSAP_MODAL_NEW_PROCESS);
    ide.new_process_tab = 1;
    snprintf(ide.modal_query, sizeof(ide.modal_query), "-42");
    assert(!wsap_modals_confirm(&ide, false));
    wsap_modals_open(&ide, WSAP_MODAL_NEW_PROCESS);
    ide.new_process_tab = 1;
    snprintf(ide.modal_query, sizeof(ide.modal_query), "9999999999999");
    assert(!wsap_modals_confirm(&ide, false));

    /* Selecting __custom__ in Python Venv and Icon Pack modals must not leak payload. */
    wsap_modals_open(&ide, WSAP_MODAL_PYTHON_VENVS);
    for (size_t i = 0u; i < ide.picker_count; i++) {
        if (ide.picker_items[i].payload && strcmp(ide.picker_items[i].payload, "__custom__") == 0) {
            ide.picker_selected = i;
            assert(wsap_modals_confirm(&ide, false));
            assert(ide.modal_kind == WSAP_MODAL_PROMPT);
            wsap_modals_close(&ide);
            break;
        }
    }
    wsap_modals_open(&ide, WSAP_MODAL_ICON_PACKS);
    for (size_t i = 0u; i < ide.picker_count; i++) {
        if (ide.picker_items[i].payload && strcmp(ide.picker_items[i].payload, "__custom__") == 0) {
            ide.picker_selected = i;
            assert(wsap_modals_confirm(&ide, false));
            assert(ide.modal_kind == WSAP_MODAL_PROMPT);
            wsap_modals_close(&ide);
            break;
        }
    }

    /* Renaming a file via prompt updates tabs across ALL panes and their document paths. */
    wsap_ide_split_pane(&ide, WSAP_SPLIT_HORIZONTAL, false);
    wsap_tab *tab_b = wsap_ide_open_file(&ide, old_file, 1u, 1u);
    assert(tab_b != NULL && tab_b != tab_a);
    ide.project_selected = SIZE_MAX;
    wsap_modals_open_prompt(&ide, WSAP_PROMPT_RENAME_FILE, "Rename", "beta.txt");
    snprintf(ide.modal_query, sizeof(ide.modal_query), "beta.txt");
    assert(wsap_modals_confirm(&ide, false));
    assert(strcmp(tab_a->path, new_file) == 0);
    assert(strcmp(tab_b->path, new_file) == 0);
    assert(strcmp(editor_document_path(tab_a->editor->doc), new_file) == 0);
    assert(strcmp(editor_document_path(tab_b->editor->doc), new_file) == 0);

    wsap_ide_destroy(&ide);
}

struct review_log {
    size_t preview, applied;
    int destroyed;
};

static void describe_entry(void *data, size_t index, char *label, size_t capacity)
{
    (void)data;
    snprintf(label, capacity, "entry%zu.py", index);
}

static bool preview_entry(void *data, size_t index, struct wsap_diff_file *file)
{
    if (index == 17) return false;
    ((struct review_log *)data)->preview = index;
    return wsap_review_compare(file, "entry.py", strdup("one\n"), 4, strdup("two\n"), 4);
}

static void apply_entry(void *data, size_t index)
{
    ((struct review_log *)data)->applied = index;
}

static void destroy_review(void *data)
{
    ++((struct review_log *)data)->destroyed;
}

static void test_review(wui_tk_font_session *fonts)
{
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.fonts = fonts;
    wsap_modals_build_overlays(&ide);
    struct review_log log = {0};
    struct wsap_review_source source = {
        .data = &log, .count = 240, .selected = 14, .icon = WSAP_ICON_HISTORY,
        .describe = describe_entry, .preview = preview_entry, .apply = apply_entry,
        .destroy = destroy_review,
    };
    assert(wsap_review_open(&ide, "Review", "Choose a file", "Apply", source));
    assert(log.preview == 14);
    wsap_modals_move_selection(&ide, 3, 0);
    assert(log.preview == 14);
    wsap_modals_move_selection(&ide, 1, 0);
    assert(log.preview == 15);
    wsap_modals_refresh(&ide);
    wsap_modals_move_selection(&ide, 0, 1);
    assert(log.preview == 239 && !log.destroyed);
    wsap_modals_close(&ide);
    assert(log.destroyed == 1 && !log.applied);

    assert(wsap_review_open(&ide, "Review", "Choose a file", "Apply", source));
    wsap_modals_move_selection(&ide, 20, 0);
    assert(wsap_modals_confirm(&ide, false));
    assert(log.destroyed == 2 && log.applied == 34 && ide.modal_kind == WSAP_MODAL_NONE);
    source.selected = 17;
    assert(!wsap_review_open(&ide, "Review", "Choose a file", "Apply", source));
    assert(log.destroyed == 3 && ide.modal_kind == WSAP_MODAL_NONE);
    source.selected = 0;
    assert(wsap_review_open(&ide, "Review", "Choose a file", "Apply", source));
    wsap_ide_destroy(&ide);
    assert(log.destroyed == 4 && log.applied == 34);
}

struct prompt_capture {
    int calls;
    char value[128];
};

static void capture_prompt(const char *text, void *ud)
{
    struct prompt_capture *cap = ud;
    cap->calls++;
    snprintf(cap->value, sizeof(cap->value), "%s", text ? text : "");
}

static void test_modal_flows_and_bounds(wui_tk_font_session *fonts, const char *root)
{
    char dir[PATH_MAX], file[PATH_MAX];
    test_path_join(dir, sizeof(dir), root, "flows");
    test_mkdir_p(dir);
    test_path_join(file, sizeof(file), dir, "sample.txt");
    test_write_string(file, "alpha\n");

    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.lsp_enabled = false;
    ide.fonts = fonts;
    wsap_modals_build_overlays(&ide);
    wsap_ide_open_folder(&ide, dir);
    wsap_tab *tab = wsap_ide_open_file(&ide, file, 1u, 1u);
    assert(tab && tab->editor);

    wui_tk_css_sheet sheet = { 0 };
    assert(wsap_theme_build_css(ide.theme, "sans-serif", 14, &sheet));
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);
    wui_tk_surface_set_sheet(&surface, &sheet);
    assert(wui_tk_surface_set_root(&surface, ide.modal_backdrop));
    wui_tk_font_begin_frame(fonts, 1.0f);
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(1024, 720));

    /* Generic text prompt invokes callback on submit and skips it on close. */
    struct prompt_capture cap = { 0 };
    wsap_modals_prompt_text(&ide, "Tag Name", "v1.0", "init", capture_prompt, &cap);
    assert(ide.modal_kind == WSAP_MODAL_PROMPT);
    assert(wui_tk_input_set_text(ide.modal_input, "release-1") == WUI_TK_OK);
    assert(wsap_modals_confirm(&ide, false));
    assert(cap.calls == 1 && strcmp(cap.value, "release-1") == 0);
    wsap_modals_prompt_text(&ide, "Tag Name", NULL, "ignored", capture_prompt, &cap);
    wsap_modals_close(&ide);
    assert(cap.calls == 1);

    /* Character palette filters and inserts a UTF-8 glyph into the active editor. */
    wsap_modals_open_char_palette(&ide);
    assert(ide.modal_kind == WSAP_MODAL_PROMPT && ide.picker_count > 10u);
    assert(wui_tk_input_set_text(ide.modal_input, "ellipsis") == WUI_TK_OK);
    snprintf(ide.modal_query, sizeof(ide.modal_query), "ellipsis");
    wsap_modals_refresh(&ide);
    assert(wsap_modals_confirm(&ide, false));
    char *edited = editor_text_dup(editor_document_text(tab->editor->doc), NULL);
    assert(edited && strstr(edited, "…") != NULL);
    free(edited);

    /* Extensions modal mounts and closes cleanly. */
    wsap_modals_open_extensions(&ide);
    wui_tk_scene scene = { 0 };
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    wui_tk_scene_destroy(&scene);
    wsap_modals_close(&ide);

    /* UINT32_MAX line/col from LSP saturates instead of wrapping to 0. */
    wsap_lsp_location max_ref = {
        .uri = wsap_lsp_path_to_uri(file),
        .range.start = { .line = UINT32_MAX, .character = UINT32_MAX },
    };
    assert(max_ref.uri);
    wsap_modals_open_references(&ide, &max_ref, 1);
    free(max_ref.uri);
    assert(ide.picker_count == 1u);
    assert(ide.picker_items[0].line == UINT32_MAX && ide.picker_items[0].col == UINT32_MAX);
    wsap_modals_close(&ide);

    /* Painting a pinned row without icon_cache or theme does not dereference NULL. */
    wsap_modals_open(&ide, WSAP_MODAL_FILE_FINDER);
    assert(ide.picker_count > 0u);
    ide.picker_items[0].pinned = true;
    const wsap_theme *saved_theme = ide.theme;
    wsap_icon_cache *saved_icons = ide.icon_cache;
    ide.theme = NULL;
    ide.icon_cache = NULL;
    assert(wui_tk_surface_build_scene(&surface, &scene) == WUI_TK_OK);
    wui_tk_scene_destroy(&scene);
    ide.theme = saved_theme;
    ide.icon_cache = saved_icons;
    wsap_modals_close(&ide);

    /* Which-key and toast action overlays build cleanly. */
    ide.which_key_visible = true;
    ide.pending_hint_count = 1u;
    ide.pending_hints[0] = (wsap_key_hint){
        .label = "Format",
        .action_name = "editor::Format",
    };
    wsap_modals_refresh_which_key(&ide);
    ide.which_key_visible = false;
    wsap_modals_refresh_which_key(&ide);
    snprintf(ide.toast_text, sizeof(ide.toast_text), "Saved");
    snprintf(ide.toast_action_name, sizeof(ide.toast_action_name), "editor::Format");
    wsap_modals_refresh_toast(&ide);
    ide.toast_text[0] = '\0';
    wsap_modals_refresh_toast(&ide);

    assert(wui_tk_surface_finish(&surface));
    wsap_ide_destroy(&ide);
    wui_tk_css_sheet_destroy(&sheet);
}

int main(void)
{
    char root[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "modals");
    test_env_isolate(root);

    wui_tk_font_session *fonts = NULL;
    assert(wui_tk_font_new_session(&fonts) == WUI_TK_OK);

    test_virtualized_16k_picker_and_zero_churn(fonts);
    test_mouse_scroll_and_click_hidpi(fonts);
    test_font_pixels(fonts);
    test_file_finder_cache_freshness(root);
    test_file_finder_queries(fonts, root);
    test_picker_and_non_picker_transitions(fonts);
    test_review(fonts);
    test_project_symbols(fonts, root);
    test_modal_input_and_rename_regressions(root);
    test_modal_flows_and_bounds(fonts, root);
    bench_16k_picker(fonts);

    wui_tk_font_done_session(fonts);
    test_temp_dir_remove(root);
    printf("ui_modals_test: PASS\n");
    return 0;
}
