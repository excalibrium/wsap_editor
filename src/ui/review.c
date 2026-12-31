#define _POSIX_C_SOURCE 200809L

#include "ui/review.h"
#include "ui/modals.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { REVIEW_PAGE = 32 };

struct wsap_review {
    wsap_ide *ide;
    struct wsap_review_source source;
    struct wsap_diff_view *diff;
    wui_tk_widget *root, *list, *buttons[REVIEW_PAGE];
};

bool wsap_review_compare(struct wsap_diff_file *file, const char *path,
                         char *before, size_t before_size, char *after, size_t after_size)
{
    if (!before || !after || !path || !(file->paths[0] = strdup(path)) ||
        !(file->paths[1] = strdup(path))) {
        free(before);
        free(after);
        return false;
    }
    if (!wsap_diff_side_set(&file->sides[0], before, before_size)) {
        free(after);
        return false;
    }
    return wsap_diff_side_set(&file->sides[1], after, after_size) && wsap_diff_file_compare(file);
}

static bool preview(struct wsap_review *review, size_t index)
{
    struct wsap_diff diff = {.files = calloc(1, sizeof(*diff.files))};
    if (!diff.files) return false;
    diff.file_count = 1;
    bool ok = review->source.preview(review->source.data, index, diff.files);
    if (ok) {
        diff.deletions = diff.files->deletions;
        diff.additions = diff.files->additions;
        ok = wsap_diff_view_set_diff(review->diff, &diff);
    }
    wsap_diff_clear(&diff);
    return ok;
}

static void select_entry(wui_tk_button *button, void *ud)
{
    struct wsap_review *review = ud;
    size_t index = (size_t)(uintptr_t)wui_tk_button_widget(button)->userdata;
    wsap_review_move(review, (int)index - (int)review->source.selected, 0);
}

static void page_button(struct wsap_review *review, const char *text, size_t target)
{
    wui_tk_button *button = wui_tk_button_new(review->list, text);
    if (!button) return;
    wui_tk_widget *widget = wui_tk_button_widget(button);
    wui_tk_widget_set_class(widget, "ide-row ide-row-muted");
    widget->userdata = (void *)(uintptr_t)target;
    wui_tk_button_on_click(button, select_entry, review);
}

static void fill_list(struct wsap_review *review)
{
    wsap_ide *ide = review->ide;
    const struct wsap_review_source *source = &review->source;
    size_t start = source->selected / REVIEW_PAGE * REVIEW_PAGE;
    size_t end = start + REVIEW_PAGE;
    if (end > source->count) end = source->count;
    wsap_ui_clear_children(review->list);
    memset(review->buttons, 0, sizeof(review->buttons));
    if (start) page_button(review, "Previous page", start - 1);
    for (size_t i = start; i < end; ++i) {
        char label[PATH_MAX + 96];
        source->describe(source->data, i, label, sizeof(label));
        wui_tk_widget *slot = wui_tk_stack_new(review->list);
        if (!slot) continue;
        wui_tk_widget_set_class(slot, "ide-review-row");
        wui_tk_label *caption = NULL;
        wui_tk_button *button = wsap_icon_label_button(ide->icon_cache, slot, source->icon,
                                                       ide->theme->accent, label, label, &caption);
        if (!button) continue;
        wui_tk_widget *target = wui_tk_button_widget(button);
        wui_tk_widget_set_class(target, i == source->selected ? "ide-row active" : "ide-row");
        if (caption) wui_tk_widget_set_class(wui_tk_label_widget(caption), "ide-review-name");
        target->userdata = (void *)(uintptr_t)i;
        wui_tk_button_on_click(button, select_entry, review);
        review->buttons[i - start] = target;
    }
    if (end < source->count) page_button(review, "Next page", end);
}

void wsap_review_move(struct wsap_review *review, int delta, int edge)
{
    if (!review || !review->source.count) return;
    size_t old = review->source.selected, last = review->source.count - 1;
    int64_t next = (int64_t)old + delta;
    size_t index = edge < 0 ? 0 : edge > 0 ? last :
                   next < 0 ? 0 : (size_t)next > last ? last : (size_t)next;
    if (index == old) return;
    if (!preview(review, index)) {
        wsap_ide_show_toast(review->ide, "The preview could not be loaded. Reopen the review.", NULL);
        return;
    }
    review->source.selected = index;
    if (old / REVIEW_PAGE != index / REVIEW_PAGE) {
        fill_list(review);
    } else {
        if (review->buttons[old % REVIEW_PAGE])
            wui_tk_widget_set_class(review->buttons[old % REVIEW_PAGE], "ide-row");
        if (review->buttons[index % REVIEW_PAGE])
            wui_tk_widget_set_class(review->buttons[index % REVIEW_PAGE], "ide-row active");
    }
    if (review->buttons[index % REVIEW_PAGE])
        wui_tk_widget_scroll_into_view(review->buttons[index % REVIEW_PAGE]);
}

void wsap_review_detach(struct wsap_review *review)
{
    if (review && review->root && review->root->parent)
        wui_tk_widget_remove_child(review->root->parent, review->root);
}

void wsap_review_mount(struct wsap_review *review, wui_tk_widget *parent)
{
    wsap_diff_view_set_theme(review->diff, review->ide->theme);
    wui_tk_widget_add_child(parent, review->root);
}

void wsap_review_finish(struct wsap_review *review, bool apply)
{
    if (!review) return;
    wsap_review_detach(review);
    wsap_diff_view_destroy(review->diff);
    if (review->root) wui_tk_widget_destroy(review->root);
    if (apply && review->source.apply) review->source.apply(review->source.data, review->source.selected);
    if (review->source.destroy) review->source.destroy(review->source.data);
    free(review);
}

bool wsap_review_open(wsap_ide *ide, const char *title, const char *message,
                      const char *accept, struct wsap_review_source source)
{
    struct wsap_review *review = calloc(1, sizeof(*review));
    if (!review) {
        if (source.destroy) source.destroy(source.data);
        return false;
    }
    review->source = source;
    review->ide = ide;
    if (!ide || ide->modal_kind != WSAP_MODAL_NONE || !source.count ||
        source.selected >= source.count || source.count > INT_MAX) goto fail;
    review->root = wui_tk_row_new(NULL);
    if (!review->root) goto fail;
    wui_tk_widget_set_class(review->root, "ide-review-body");
    review->list = wui_tk_column_new(review->root);
    if (!review->list) goto fail;
    wui_tk_widget_set_class(review->list, "ide-scroll-list ide-review-list");
    fill_list(review);

    review->diff = wsap_diff_view_create(WSAP_DIFF_PREVIEW, false, &(struct wsap_diff_view_host){0},
        ide->theme, ide->fonts, ide->icon_cache, ide->settings.buffer_font_size);
    if (!review->diff || !wui_tk_widget_add_child(review->root, wsap_diff_view_widget(review->diff)))
        goto fail;
    for (int i = 0; i < 2; ++i)
        wsap_editor_view_set_font(wsap_diff_view_side(review->diff, i),
                                  ide->settings.buffer_font_family, ide->settings.buffer_font_size);
    if (!preview(review, source.selected)) goto fail;
    return wsap_modals_open_review(ide, title, message, accept, review);
fail:
    wsap_review_finish(review, false);
    return false;
}
