#define _POSIX_C_SOURCE 200809L

#include "app/app.h"

#include "editor/position.h"
#include "editor/text.h"
#include "font/font.h"
#include "render/render.h"
#include "render/scene_paint.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void app_usage(FILE *out)
{
    fprintf(out,
            "usage: wsap_editor [OPTIONS] [FILE[:LINE[:COL]]]...\n"
            "\n"
            "  --debug-socket PATH  listen for wsap-debug commands on PATH\n"
            "  --width N            window width in pixels (default 1100)\n"
            "  --height N           window height in pixels (default 760)\n"
            "  --help               show this text\n");
}

static bool all_digits(const char *s)
{
    if (!s || !*s)
        return false;
    for (; *s; s++)
        if (*s < '0' || *s > '9')
            return false;
    return true;
}

/* Splits FILE:LINE:COL. The file name keeps both colons when the two fields
 * after the last colon are not numbers. */
static char *parse_location(const char *arg, struct app *a)
{
    char *copy = strdup(arg);
    if (!copy)
        return NULL;
    char *last = strrchr(copy, ':');
    if (!last || !all_digits(last + 1))
        return copy;
    *last = '\0';
    char *prev = strrchr(copy, ':');
    if (prev && all_digits(prev + 1)) {
        a->line = (uint32_t)strtoul(prev + 1, NULL, 10);
        a->column = (uint32_t)strtoul(last + 1, NULL, 10);
        a->has_location = true;
        *prev = '\0';
        return copy;
    }
    a->line = (uint32_t)strtoul(last + 1, NULL, 10);
    a->column = 1;
    a->has_location = true;
    return copy;
}

static void on_event(void *userdata, const yasl_event *event)
{
    struct app *a = userdata;
    switch (event->type) {
    case YASL_EVENT_CLOSE:
    case YASL_EVENT_QUIT:
        yasl_loop_quit(a->loop);
        break;
    case YASL_EVENT_REFRESH:
    case YASL_EVENT_WINDOW:
        app_draw(a);
        break;
    case YASL_EVENT_SCROLL: {
        int lines = (int)event->scroll.lines_y;
        if (lines == 0 && event->scroll.pixels_y != 0)
            lines = event->scroll.pixels_y > 0 ? 3 : -3;
        app_scroll(a, lines);
        break;
    }
    case YASL_EVENT_KEY:
        if (event->action == YASL_KEY_RELEASE)
            break;
        if ((event->mods & YASL_MOD_CTRL) && event->key.key == YASL_KEY_Q)
            yasl_loop_quit(a->loop);
        else if (event->key.key == YASL_KEY_PAGE_DOWN)
            app_scroll(a, 20);
        else if (event->key.key == YASL_KEY_PAGE_UP)
            app_scroll(a, -20);
        else if (event->key.key == YASL_KEY_DOWN)
            app_scroll(a, 1);
        else if (event->key.key == YASL_KEY_UP)
            app_scroll(a, -1);
        else if (event->key.key == YASL_KEY_HOME) {
            ui_editor_view_scroll_to_line(&a->view, 0);
            app_draw(a);
        } else if (event->key.key == YASL_KEY_END) {
            const struct editor_text *text =
                editor_document_text(ui_editor_view_document(&a->view));
            if (text && editor_text_line_count(text) > 0) {
                ui_editor_view_scroll_to_line(&a->view,
                                              editor_text_line_count(text) - 1);
                app_draw(a);
            }
        }
        break;
    default:
        break;
    }
}

struct app *app_create(int argc, char **argv)
{
    struct app *a = calloc(1, sizeof(*a));
    if (!a)
        return NULL;
    a->debug_fd = -1;
    a->debug_watch = -1;
    a->width = 1100;
    a->height = 760;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--help")) {
            app_usage(stdout);
            free(a);
            return NULL;
        } else if (!strcmp(argv[i], "--debug-socket") && i + 1 < argc) {
            a->debug_path = argv[++i];
        } else if (!strcmp(argv[i], "--width") && i + 1 < argc) {
            a->width = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--height") && i + 1 < argc) {
            a->height = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--")) {
            for (i++; i < argc; i++) {
                if (a->path)
                    fprintf(stderr, "wsap_editor: open only %s; ignore %s\n",
                            a->path, argv[i]);
                else
                    a->path = parse_location(argv[i], a);
            }
        } else if (argv[i][0] == '-' && argv[i][1] != '\0') {
            fprintf(stderr, "wsap_editor: unknown option %s\n", argv[i]);
            app_usage(stderr);
            free(a);
            return NULL;
        } else {
            if (a->path) {
                fprintf(stderr, "wsap_editor: open only %s; ignore %s\n",
                        a->path, argv[i]);
                continue;
            }
            a->path = parse_location(argv[i], a);
        }
    }
    if (a->width < 64 || a->height < 64) {
        fprintf(stderr, "wsap_editor: window size is too small\n");
        free(a);
        return NULL;
    }

    struct font_settings settings = {
        .family = NULL,
        .size_pt = 13,
    };
    font_apply_settings(NULL, &settings);
    if (!render_init()) {
        fprintf(stderr, "wsap_editor: cannot start the font system\n");
        free(a);
        return NULL;
    }
    a->font = font_instance_default();
    if (!a->font) {
        fprintf(stderr, "wsap_editor: no font instance\n");
        render_shutdown();
        free(a);
        return NULL;
    }
    font_bind_thread(a->font);
    const struct font_metrics *metrics = font_instance_metrics(a->font);
    a->scale = (struct css_scale_context){
        .dpi_scale = 1.0f,
        .cell_w = (float)metrics->cell_w,
        .cell_h = (float)metrics->cell_h,
    };

    a->loop = yasl_loop_create();
    if (!a->loop) {
        fprintf(stderr, "wsap_editor: cannot create the event loop\n");
        app_destroy(a);
        return NULL;
    }
    struct yasl_options options = {
        .app_id = "org.wsap.editor",
        .loop = a->loop,
        .on_event = on_event,
        .userdata = a,
    };
    if (yasl_init(&options) != 0) {
        fprintf(stderr, "wsap_editor: cannot start the window system\n");
        app_destroy(a);
        return NULL;
    }
    struct yasl_surface_options surface_options = {
        .title = a->path ? a->path : "wsap_editor",
        .width = a->width,
        .height = a->height,
        .type = YASL_SURFACE_CPU,
    };
    a->surface = yasl_surface_create(&surface_options);
    if (!a->surface) {
        fprintf(stderr, "wsap_editor: cannot create the window\n");
        app_destroy(a);
        return NULL;
    }

    struct ui_surface_host host = {
        .request_frame = NULL,
        .double_click_interval_ms = NULL,
    };
    ui_surface_init(&a->ui, &host, a);
    ui_surface_set_sheet(&a->ui, css_default_sheet());
    ui_surface_set_scale(&a->ui, a->scale);
    ui_surface_resize(&a->ui, (struct vector2i){.x = a->width, .y = a->height});

    ui_editor_view_init(&a->view);
    ui_editor_view_set_gutter(&a->view, true);
    if (!ui_editor_view_open(&a->view, a->path ? a->path : "")) {
        fprintf(stderr, "wsap_editor: cannot open %s\n", a->path ? a->path : "");
        app_destroy(a);
        return NULL;
    }
    if (a->has_location) {
        struct editor_position pos = {
            .line = a->line > 0 ? a->line - 1 : 0,
            .character = a->column > 0 ? a->column - 1 : 0,
        };
        ui_editor_view_set_caret(&a->view, pos);
        ui_editor_view_scroll_to_line(&a->view, pos.line);
    }
    struct ui_widget *root = ui_editor_view_widget(&a->view);
    if (!root || !ui_surface_set_root(&a->ui, root)) {
        fprintf(stderr, "wsap_editor: cannot mount the editor view\n");
        app_destroy(a);
        return NULL;
    }
    ui_surface_set_default_focus(&a->ui, root);

    if (a->debug_path && !app_debug_start(a)) {
        fprintf(stderr, "wsap_editor: cannot listen on %s\n", a->debug_path);
        app_destroy(a);
        return NULL;
    }
    app_draw(a);
    return a;
}

int app_run(struct app *a)
{
    if (!a || !a->loop)
        return 1;
    return yasl_loop_run(a->loop);
}

void app_scroll(struct app *a, int lines)
{
    if (!a || lines == 0)
        return;
    ui_editor_view_scroll_lines(&a->view, lines);
    app_draw(a);
}

void app_draw(struct app *a)
{
    if (!a || !a->surface)
        return;
    struct yasl_surface_info info = yasl_surface_get_info(a->surface);
    if (info.pixel_width <= 0 || info.pixel_height <= 0)
        return;
    int pw = 0, ph = 0;
    uint32_t *pixels = yasl_cpu_pixels(a->surface, &pw, &ph);
    if (!pixels || pw <= 0 || ph <= 0)
        return;

    struct ui_widget *root = ui_editor_view_widget(&a->view);
    ui_widget_set_fixed_size(root, (struct vector2i){.x = pw, .y = ph});
    ui_surface_resize(&a->ui, (struct vector2i){.x = pw, .y = ph});
    ui_surface_prepare(&a->ui);

    ui_scene_destroy(&a->scene);
    if (!ui_surface_build_scene(&a->ui, &a->scene))
        return;

    for (int i = 0; i < pw * ph; i++)
        pixels[i] = 0xFF1E1E1E;
    ui_scene_paint(a->font, pixels, pw, ph, &a->scene);

    if (a->frame_width != pw || a->frame_height != ph) {
        uint32_t *grown = realloc(a->frame, (size_t)pw * (size_t)ph * sizeof(uint32_t));
        if (grown) {
            a->frame = grown;
            a->frame_width = pw;
            a->frame_height = ph;
        }
    }
    if (a->frame && a->frame_width == pw && a->frame_height == ph)
        memcpy(a->frame, pixels, (size_t)pw * (size_t)ph * sizeof(uint32_t));
    yasl_cpu_present(a->surface);
}

void app_destroy(struct app *a)
{
    if (!a)
        return;
    app_debug_stop(a);
    ui_surface_set_root(&a->ui, NULL);
    ui_editor_view_clear(&a->view);
    ui_surface_destroy(&a->ui);
    ui_scene_destroy(&a->scene);
    if (a->surface)
        yasl_surface_destroy(a->surface);
    if (a->loop) {
        yasl_shutdown();
        yasl_loop_destroy(a->loop);
    }
    render_shutdown();
    free(a->frame);
    free(a);
}
