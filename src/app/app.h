#ifndef WSAP_EDITOR_APP_H
#define WSAP_EDITOR_APP_H

#include <stdbool.h>
#include <math.h>
#include <stdint.h>

#include "editor_view/editor_view.h"
#include "paint/scene.h"
#include "ui/box.h"
#include "shell/split_view.h"
#include "shell/status_bar.h"
#include "ui/css.h"
#include "ui/surface.h"
#include "ui/widgets/input.h"
#include "ui/widgets/label.h"
#include "yasl/yasl.h"

struct debug_client;

struct app {
    struct yasl_loop *loop;
    yasl_surface *surface;
    struct ui_surface ui;
    /* The left pane. The status bar reports it when no pane has the focus. */
    struct ui_editor_view view;
    /* The right pane of the split. It holds its own document. */
    struct ui_editor_view alt_view;
    struct ui_box shell;
    struct ui_split_view split;
    struct ui_status_bar status;
    /* The Save As prompt: a label and a path entry. It takes the place of
     * the status bar while it is open. */
    struct ui_box prompt;
    struct ui_label prompt_label;
    struct ui_input prompt_input;
    /* The view that the open prompt saves, or NULL when it is closed. */
    struct ui_editor_view *prompt_view;
    /* An existing file that the prompt named. A second Enter replaces it. */
    char *prompt_replace;
    struct ui_scene scene;
    /* The app rules. They apply above the UI core rules. */
    struct css_sheet sheet;
    struct font_instance *font;
    struct css_scale_context scale;
    uint32_t *frame;
    int frame_width;
    int frame_height;
    char *path;
    const char *debug_path;
    int debug_fd;
    int debug_watch;
    struct debug_client *debug_clients;
    int width;
    int height;
    uint32_t line;
    uint32_t column;
    bool has_location;
    bool draw_pending;
    /* The user accepted a close of a modified untitled document. */
    bool quit_armed;
    /* The document whose last save failed because its file encoding cannot
     * hold a character. The next save request for it writes UTF-8. */
    struct editor_document *save_fallback;
    /* The armed fallback is for a file that changed on disk. The next save
     * request overwrites it. */
    bool save_overwrite;
    /* The window title. The app keeps it so that a test without a window
     * can read it. */
    char title[512];
    unsigned overlay_flags;
    const struct ui_widget *overlay_selected;
    bool has_pointer;
    struct vector2i pointer;
};

/* Converts a logical surface point to physical pixels. YASL reports pointer
 * and scroll positions in logical units. The UI lays out and paints in
 * pixels. */
static inline struct vector2i app_point_pixels(double x, double y,
                                               double dpi_scale)
{
    float scale = ui_dpi_scale((float)dpi_scale);
    return (struct vector2i){
        .x = (int)lroundf((float)x * scale),
        .y = (int)lroundf((float)y * scale),
    };
}

/* Returns the app, or NULL with `status` set to the exit status of the
 * process: 0 for --help and 2 for every startup failure. */
struct app *app_create(int argc, char **argv, int *status);
/* Creates the two panes, the split, the status bar, and the root widget, and
 * mounts them on the surface of `a`. The caller opens the documents after
 * this call. */
bool app_mount(struct app *a);
/* Destroys the widgets that app_mount created and the two views. */
void app_unmount(struct app *a);
/* Copies the state of the active view into the status bar. */
void app_sync_status(struct app *a);
int app_main(int argc, char **argv);
int app_run(struct app *a);
/* The display callback. It is public so that a test can send an event. */
void app_event(void *userdata, const yasl_event *event);
void app_destroy(struct app *a);
void app_draw(struct app *a);
void app_scroll(struct app *a, int lines);

bool app_request_quit(struct app *a, bool discard);
bool app_debug_start(struct app *a);
void app_debug_stop(struct app *a);

#endif
