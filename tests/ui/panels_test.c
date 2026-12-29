#define _POSIX_C_SOURCE 200809L
#define _DEFAULT_SOURCE
#ifdef NDEBUG
#undef NDEBUG
#endif

#include <assert.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <wui_tk/font.h>
#include <wui_tk/view.h>
#include <wui_tk/widgets.h>

#include "editor/syntax.h"
#include "ui/dispatch.h"
#include "ui/dnd.h"
#include "ui/docking.h"
#include "ui/git_history.h"
#include "ui/modals.h"
#include "ui/panels.h"
#include "ui/workspace.h"
#include "../test_support.h"

static bool widget_text_contains(const wui_tk_widget *widget, const char *needle)
{
    wui_tk_str text = wui_tk_widget_text(widget);
    if (!text.data || !needle || !needle[0]) {
        return false;
    }
    size_t nlen = strlen(needle);
    if (nlen > text.len) {
        return false;
    }
    for (size_t i = 0u; i + nlen <= text.len; i++) {
        if (memcmp(text.data + i, needle, nlen) == 0) {
            return true;
        }
    }
    return false;
}

static wui_tk_widget *find_widget_containing(wui_tk_widget *root, const char *needle)
{
    if (!root) {
        return NULL;
    }
    if (widget_text_contains(root, needle)) {
        return root;
    }
    for (wui_tk_widget *child = root->first_child; child; child = child->next_sibling) {
        wui_tk_widget *hit = find_widget_containing(child, needle);
        if (hit) {
            return hit;
        }
    }
    return NULL;
}

static wui_tk_widget *find_widget_with_tooltip(wui_tk_widget *root, const char *tooltip)
{
    if (!root) {
        return NULL;
    }
    const char *text = wui_tk_widget_tooltip(root);
    if (text && strcmp(text, tooltip) == 0) {
        return root;
    }
    for (wui_tk_widget *child = root->first_child; child; child = child->next_sibling) {
        wui_tk_widget *hit = find_widget_with_tooltip(child, tooltip);
        if (hit) {
            return hit;
        }
    }
    return NULL;
}

static wui_tk_widget *find_toggle_by_id(wui_tk_widget *root, const char *builtin_class,
                                        uintptr_t id)
{
    if (!root) {
        return NULL;
    }
    if (root->ops && root->ops->name && strcmp(root->ops->name, "toggle") == 0 &&
        root->impl.builtin_class && strcmp(root->impl.builtin_class, builtin_class) == 0 &&
        (uintptr_t)root->userdata == id) {
        return root;
    }
    for (wui_tk_widget *child = root->first_child; child; child = child->next_sibling) {
        wui_tk_widget *hit = find_toggle_by_id(child, builtin_class, id);
        if (hit) {
            return hit;
        }
    }
    return NULL;
}

static wui_tk_widget *make_left_dock(wsap_ide *ide, wsap_dock_panel_id panel)
{
    ide->dock_left_body = wui_tk_column_new(NULL);
    assert(ide->dock_left_body != NULL);
    ide->settings.left_dock_open = true;
    ide->dock_active_panel[WSAP_DOCK_LEFT] = panel;
    wsap_panels_rebuild_left(ide);
    return ide->dock_left_body;
}

static void destroy_ide(wsap_ide *ide, wui_tk_widget *fake_dock)
{
    if (fake_dock) {
        wui_tk_widget_destroy(fake_dock);
        ide->dock_left_body = NULL;
        ide->dock_left_list = NULL;
    }
    wsap_panels_cleanup(ide);
    wsap_ide_destroy(ide);
}

static void test_search_list_direct_scroll(void)
{
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.project_hits = calloc(1, sizeof(*ide.project_hits));
    assert(ide.project_hits);
    ide.project_hits[0].path = strdup("file.c");
    ide.project_hit_count = 1;
    wui_tk_widget *body = make_left_dock(&ide, WSAP_PANEL_SEARCH);
    wui_tk_widget *list = ide.dock_left_list;
    assert(list);
    list->bounds = wui_tk_rect2i_make(0, 0, 160, 60);
    wui_tk_ui_event ev = wui_tk_ui_event_pointer((wui_tk_pointer_event){
        .kind = WUI_TK_POINTER_SCROLL, .pos = {5, 5}, .scroll_y = -0.5f,
    }, 1);
    assert(wui_tk_widget_event(list, &ev));
    assert(wui_tk_widget_scroll_offset(list).y == 0);
    assert(wui_tk_widget_event(list, &ev));
    assert(wui_tk_widget_scroll_offset(list).y == 1);
    ev.data.pointer.mods = WUI_TK_UI_MOD_SHIFT;
    ev.data.pointer.scroll_y = -4;
    assert(!wui_tk_widget_event(list, &ev));
    assert(wui_tk_widget_scroll_offset(list).y == 1);
    destroy_ide(&ide, body);
}

#ifdef WSAP_HAS_LIBGIT2
static void run_git(const char *cwd, const char *const *argv)
{
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        if (cwd) {
            assert(chdir(cwd) == 0);
        }
        execvp("git", (char *const *)argv);
        _exit(127);
    }
    int status = 0;
    assert(waitpid(pid, &status, 0) == pid);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}
#endif

static void test_floating_tools(void)
{
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    wsap_ide_build_ui(&ide);
    int home[WSAP_PANEL_COUNT];
    for (int p = 0; p < WSAP_PANEL_COUNT; p++) {
        home[p] = wsap_ide_dock_of_panel(&ide, p);
        assert(wsap_ide_toggle_float(&ide, p, false));
        int slot = wsap_ide_dock_of_panel(&ide, p);
        assert(wsap_is_float(slot) && ide.dock_panel_count[slot] == 1);
        wsap_floating_dock *f = &ide.floating[slot - WSAP_DOCK_COUNT];
        assert(f->home == home[p] && f->root && f->body && f->body->first_child);
        assert(find_widget_with_tooltip(f->body, "Dock Group in Previous Position"));
    }
    assert(!ide.settings.left_dock_open && !ide.settings.right_dock_open &&
           !ide.settings.bottom_dock_open && !ide.top_dock_open);
    for (int p = WSAP_PANEL_COUNT - 1; p >= 0; p--) {
        int slot = wsap_ide_dock_of_panel(&ide, p);
        assert(wsap_is_float(slot));
        /* The native close callback queues the return for the host service step. */
        ide.floating[slot - WSAP_DOCK_COUNT].close_requested = true;
        wsap_ide_service_floats(&ide);
        assert(wsap_ide_dock_of_panel(&ide, p) == home[p]);
        assert(!ide.floating[slot - WSAP_DOCK_COUNT].root);
    }
    assert(ide.dock_panels[WSAP_DOCK_LEFT][0] == WSAP_PANEL_FILES);
    assert(ide.dock_panels[WSAP_DOCK_BOTTOM][1] == WSAP_PANEL_TERMINAL);
    assert(ide.dock_panels[WSAP_DOCK_RIGHT][0] == WSAP_PANEL_DIAGNOSTICS);
    wsap_ide_destroy(&ide);
}

static void test_dock_tab_fade(void)
{
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    wsap_ide_build_ui(&ide);
    wsap_ide_activate_dock_panel(&ide, WSAP_PANEL_SEARCH);
    wui_tk_widget *body = ide.dock_left_body;
    wui_tk_widget *indicator = wui_tk_widget_child_at(body, 1);
    wui_tk_widget *content = body->last_child;
    assert(indicator && indicator->ops->tick && content != indicator);
    content->bounds = (wui_tk_rect2i){0, 62, 280, 670};
    content->style.opacity = 0.7f;
    content->style.has_flags |= WUI_TK_CSS_HAS_OPACITY;
    assert(indicator->ops->tick(indicator, 20));
    assert(indicator->ops->tick(indicator, 49));
    wui_tk_widget *host = ide.dock_anim_host;
    wui_tk_scene scene = {0};
    wui_tk_paint_context paint = { .scene = &scene, .size = {1200, 732} };
    host->ops->paint_px(host, &paint);
    assert(scene.op_count == 1);
    assert(scene.ops[0].color0.a > 0 && scene.ops[0].color0.a < 192);
    assert(wui_tk_rect2i_eq(scene.ops[0].bounds_px, content->bounds));
    assert(content->style.opacity == 0.7f);
    indicator->ops->tick(indicator, 300);
    host->ops->paint_px(host, &paint);
    assert(scene.op_count == 1 && content->style.opacity == 0.7f);
    wui_tk_scene_destroy(&scene);
    wsap_ide_destroy(&ide);
}

static void test_group_drag_and_guides(void)
{
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    wsap_ide_build_ui(&ide);
    ide.body->bounds = (wui_tk_rect2i){0, 32, 1200, 700};
    ide.center_area->bounds = (wui_tk_rect2i){280, 32, 920, 700};
    ide.dock_left->bounds = (wui_tk_rect2i){0, 32, 280, 700};
    ide.settings.left_dock_open = true;
    wui_tk_widget_set_hidden(ide.dock_left, false);
    wsap_ide_tick_dock_anims(&ide, 1);
    wui_tk_pointer_event press = {
        .pos = {225, 44}, .kind = WUI_TK_POINTER_PRESS, .button = WUI_TK_POINTER_BUTTON_PRIMARY,
    };
    wui_tk_widget *header = ide.dock_left_body->first_child;
    header->bounds = (wui_tk_rect2i){0, 32, 280, 28};
    wui_tk_ui_event event = wui_tk_ui_event_pointer(press, 10);
    assert(wui_tk_widget_event(header, &event));
    assert(wsap_dnd_active_payload(ide.dnd)->whole_group);
    for (int d = 0; d < WSAP_DOCK_COUNT; d++) {
        for (int outer = 0; outer <= 1; outer++) {
            wui_tk_rect2i tile = wsap_dnd_guide_rect(ide.body->bounds, d, outer, 1);
            wui_tk_vec2i point = {tile.x + tile.width/2, tile.y + tile.height/2};
            assert(wsap_dnd_pointer_move(ide.dnd, point, 20 + 2*d + outer));
            const wsap_dnd_target *target = wsap_dnd_active_target(ide.dnd);
            assert(target && target->kind == WSAP_DND_TARGET_DOCK_HEADER);
            assert(target->dst_dock == d && target->preview_rect.width > 0);
            assert(target->preview_rect.height > 0);
        }
    }
    wsap_dnd_cancel(ide.dnd, 30);
    assert(ide.dock_panel_count[WSAP_DOCK_LEFT] == 5);
    assert(wui_tk_widget_event(header, &event));
    wui_tk_vec2i outside = {1260, 310};
    assert(wsap_dnd_pointer_move(ide.dnd, outside, 50));
    assert(wsap_dnd_active_target(ide.dnd)->kind == WSAP_DND_TARGET_FLOAT);
    assert(wsap_dnd_pointer_release(ide.dnd, outside, 51));
    int slot = wsap_ide_dock_of_panel(&ide, WSAP_PANEL_FILES);
    assert(wsap_is_float(slot) && ide.dock_panel_count[slot] == 5);
    assert(!ide.settings.left_dock_open);
    ide.dock_left_body->style.opacity = 0.65f;
    ide.dock_left_body->style.has_flags |= WUI_TK_CSS_HAS_OPACITY;
    assert(wsap_ide_tick_dock_anims(&ide, 51));
    assert(wsap_ide_tick_dock_anims(&ide, 95));
    assert(ide.dock_anim_progress[WSAP_DOCK_LEFT] > 0 && ide.dock_anim_progress[WSAP_DOCK_LEFT] < 1);
    assert(ide.dock_left_body->style.opacity == 0.65f);
    wui_tk_scene fade = {0};
    wui_tk_paint_context paint = { .scene = &fade, .size = { 1200, 732 } };
    ide.dock_anim_host->ops->paint_px(ide.dock_anim_host, &paint);
    assert(fade.op_count == 1);
    assert(fade.ops[0].color0.a > 0 && fade.ops[0].color0.a < 255);
    assert(wui_tk_rect2i_eq(fade.ops[0].bounds_px, ide.dock_left->bounds));
    wui_tk_scene_destroy(&fade);
    assert(!wsap_ide_tick_dock_anims(&ide, 300));
    assert(ide.dock_left_body->style.opacity == 0.65f);
    assert(wui_tk_widget_is_hidden(ide.dock_left));
    header = wsap_dock_body_for(&ide, slot)->first_child;
    header->bounds = (wui_tk_rect2i){0, 32, 280, 28};
    assert(wui_tk_widget_event(header, &event));
    wui_tk_vec2i top = {620, 45};
    assert(wsap_dnd_pointer_move(ide.dnd, top, 320));
    assert(wsap_dnd_pointer_release(ide.dnd, top, 321));
    wsap_ide_service_floats(&ide);
    assert(ide.top_dock_open && ide.dock_panel_count[WSAP_DOCK_TOP] == 5);
    assert(wsap_ide_tick_dock_anims(&ide, 321));
    assert(wsap_ide_tick_dock_anims(&ide, 373));
    assert(ide.dock_anim_progress[WSAP_DOCK_TOP] > 0 && ide.dock_anim_progress[WSAP_DOCK_TOP] < 1);
    assert(!wsap_ide_tick_dock_anims(&ide, 540));
    assert(!wui_tk_widget_is_hidden(ide.dock_top));

    /* A double click on a tab tears off only that tool. Ctrl suppresses snapping. */
    press.clicks = 2;
    press.mods = WUI_TK_UI_MOD_CTRL;
    event = wui_tk_ui_event_pointer(press, 550);
    ide.dock_top_body->first_child->first_child->bounds = (wui_tk_rect2i){0, 32, 280, 28};
    assert(wui_tk_widget_event(ide.dock_top_body->first_child->first_child, &event));
    slot = wsap_ide_dock_of_panel(&ide, WSAP_PANEL_FILES);
    assert(wsap_is_float(slot) && ide.dock_panel_count[slot] == 1);
    wsap_dock_body_for(&ide, slot)->first_child->bounds = (wui_tk_rect2i){0, 32, 280, 28};
    assert(wui_tk_widget_event(wsap_dock_body_for(&ide, slot)->first_child, &event));
    assert(ide.dock_panel_count[WSAP_DOCK_TOP] == 5);
    press.clicks = 1;
    event = wui_tk_ui_event_pointer(press, 570);
    ide.dock_top_body->first_child->first_child->bounds = (wui_tk_rect2i){0, 32, 280, 28};
    assert(wui_tk_widget_event(ide.dock_top_body->first_child->first_child, &event));
    assert(wsap_dnd_pointer_move(ide.dnd, (wui_tk_vec2i){1195, 420}, 580));
    assert(wsap_dnd_active_target(ide.dnd)->kind == WSAP_DND_TARGET_FLOAT);
    wsap_dnd_cancel(ide.dnd, 590);
    wsap_ide_destroy(&ide);
}

static void test_dock_tabs_svg_icons_tooltips_and_dnd(void)
{
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    wui_tk_widget *body = make_left_dock(&ide, WSAP_PANEL_FILES);
    wui_tk_widget *hdr = wui_tk_widget_child_at(body, 0u);
    assert(hdr != NULL);
    assert(ide.dock_panel_count[WSAP_DOCK_LEFT] == 5u);

    for (size_t i = 0u; i < ide.dock_panel_count[WSAP_DOCK_LEFT]; i++) {
        wsap_dock_panel_id panel = ide.dock_panels[WSAP_DOCK_LEFT][i];
        const char *title = wsap_dock_panel_title(panel);
        wui_tk_widget *tab = wui_tk_widget_child_at(hdr, i);
        assert(tab != NULL);
        assert(wui_tk_widget_tooltip(tab) != NULL);
        assert(strcmp(wui_tk_widget_tooltip(tab), title) == 0);
        assert(strstr(tab->impl.style_class, "ide-dock-tab") != NULL);
        assert((strstr(tab->impl.style_class, "active") != NULL) == (i == 0u));

        assert(wui_tk_widget_child_count(tab) == 1u);
        wui_tk_widget *icon = wui_tk_widget_child_at(tab, 0u);
        assert(icon != NULL);
        assert(icon->ops && icon->ops->name && strcmp(icon->ops->name, "button") == 0);
        assert(icon->impl.pointer_transparent);
        assert(icon->impl.style_class != NULL);
        assert(strstr(icon->impl.style_class, "ide-dock-tab-icon") != NULL);
        assert((strstr(icon->impl.style_class, "active") != NULL) == (i == 0u));
        assert(wui_tk_widget_text(icon).data != NULL);
        assert(strcmp(wui_tk_widget_text(icon).data, title) == 0);
        assert(wui_tk_widget_tooltip(icon) != NULL);
        assert(strcmp(wui_tk_widget_tooltip(icon), title) == 0);
    }

    wui_tk_widget *bottom = wui_tk_column_new(NULL);
    assert(bottom != NULL);
    ide.dock_bottom_body = bottom;
    ide.settings.bottom_dock_open = true;
    ide.dock_active_panel[WSAP_DOCK_BOTTOM] = WSAP_PANEL_TERMINAL;
    wsap_panels_rebuild_bottom(&ide);
    wui_tk_widget *bottom_hdr = wui_tk_widget_child_at(bottom, 0u);
    assert(bottom_hdr != NULL);
    assert(ide.dock_panel_count[WSAP_DOCK_BOTTOM] == 4u);
    wui_tk_widget *debug_tab = wui_tk_widget_child_at(bottom_hdr, 2u);
    assert(debug_tab != NULL);
    assert(strcmp(wui_tk_widget_tooltip(debug_tab), "Debug") == 0);
    assert(wui_tk_widget_child_count(debug_tab) == 1u);
    wui_tk_widget *debug_icon = wui_tk_widget_child_at(debug_tab, 0u);
    assert(debug_icon != NULL && debug_icon->impl.pointer_transparent);
    assert(strstr(debug_icon->impl.style_class, "ide-dock-tab-icon") != NULL);
    assert(strstr(debug_icon->impl.style_class, "active") == NULL);
    wui_tk_widget *term_tab = wui_tk_widget_child_at(bottom_hdr, 1u);
    assert(term_tab != NULL && strstr(term_tab->impl.style_class, "active") != NULL);
    wui_tk_widget *term_icon = wui_tk_widget_child_at(term_tab, 0u);
    assert(term_icon != NULL && strstr(term_icon->impl.style_class, "active") != NULL);
    wui_tk_widget_destroy(bottom);
    ide.dock_bottom_body = NULL;

    wui_tk_widget *git_tab = wui_tk_widget_child_at(hdr, 2u);
    assert(git_tab != NULL);
    git_tab->bounds = wui_tk_rect2i_make(0, 0, 80, 27);
    wui_tk_pointer_event press = {
        .pos = wui_tk_vec2i_make(10, 10),
        .kind = WUI_TK_POINTER_PRESS,
        .button = WUI_TK_POINTER_BUTTON_PRIMARY,
    };
    wui_tk_ui_event ev = wui_tk_ui_event_pointer(press, 1u);
    assert(wui_tk_widget_event(git_tab, &ev));
    const wsap_dnd_payload *payload = wsap_dnd_active_payload(ide.dnd);
    assert(payload != NULL);
    assert(payload->kind == WSAP_DND_DOCK_PANEL);
    assert(payload->dock_panel_id == (int)WSAP_PANEL_GIT);
    assert(payload->src_dock == (int)WSAP_DOCK_LEFT);
    assert(strcmp(payload->label, "Git") == 0);

    press.kind = WUI_TK_POINTER_RELEASE;
    ev = wui_tk_ui_event_pointer(press, 2u);
    assert(wui_tk_widget_event(git_tab, &ev));
    assert(ide.dock_active_panel[WSAP_DOCK_LEFT] == WSAP_PANEL_GIT);
    assert(ide.left_panel == WSAP_LEFT_GIT);

    destroy_ide(&ide, body);
}

#ifdef WSAP_HAS_LIBGIT2
static void check_modified_project_tree(wsap_ide *ide, const char *repo)
{
    assert(wsap_project_add_root(ide->project, repo));
    assert(wsap_project_expand_all(ide->project));
    ide->dock_active_panel[WSAP_DOCK_LEFT] = WSAP_PANEL_FILES;
    wsap_panels_rebuild_left(ide);
    wui_tk_widget *list = ide->dock_left_list;
    wui_tk_widget *root = find_widget_containing(list, "git-repo");
    wui_tk_widget *dir = find_widget_containing(list, "services");
    wui_tk_widget *file = find_widget_containing(list, "sample.txt");
    wui_tk_widget *badge = find_widget_containing(list, "M");
    assert(root && dir && file && badge && file->parent == badge->parent);

    wui_tk_font_session *fonts = NULL;
    assert(wui_tk_font_new_session(&fonts) == WUI_TK_OK);
    wui_tk_css_sheet sheet = { 0 };
    assert(wsap_theme_build_css(ide->theme, "sans-serif", 14, &sheet));
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);
    wui_tk_surface_set_sheet(&surface, &sheet);
    wui_tk_widget_set_class(ide->dock_left_body, "ide-root");
    assert(wui_tk_surface_set_root(&surface, ide->dock_left_body));
    for (int scale = 1; scale <= 2; scale++) {
        wui_tk_font_begin_frame(fonts, scale);
        wui_tk_surface_set_scale(&surface, (wui_tk_css_scale_ctx){ .dpi_scale = scale });
        wui_tk_surface_resize(&surface, wui_tk_vec2i_make(268 * scale, 256 * scale));
        const wui_tk_widget *labels[] = { root, dir, file, badge };
        for (size_t i = 0; i < sizeof(labels) / sizeof(*labels); i++) {
            const wui_tk_css_style *style = wui_tk_widget_resolved_style(labels[i]);
            assert(style && wui_tk_color_eq(style->text_color, ide->theme->git_modified));
        }
        assert(wui_tk_widget_resolved_style(badge)->font_weight ==
               wui_tk_widget_resolved_style(file)->font_weight);
        assert(badge->bounds.width >= 14 * scale);
        assert(wui_tk_rect2i_end(file->bounds).x <= badge->bounds.x);
    }
    assert(wui_tk_surface_set_root(&surface, NULL));
    assert(wui_tk_surface_finish(&surface));
    wui_tk_css_sheet_destroy(&sheet);
    wui_tk_font_done_session(fonts);
}
#endif

static void test_git_panel_selected_entry_expand_collapse(const char *root)
{
#ifdef WSAP_HAS_LIBGIT2
    char repo[PATH_MAX];
    test_path_join(repo, sizeof(repo), root, "git-repo");
    test_mkdir_p(repo);
    run_git(repo, (const char *const[]){ "git", "init", "-b", "main", NULL });
    run_git(repo, (const char *const[]){ "git", "config", "user.name", "Test User", NULL });
    run_git(repo, (const char *const[]){ "git", "config", "user.email", "test@example.com", NULL });
    char dir[PATH_MAX], file[PATH_MAX];
    test_path_join(dir, sizeof(dir), repo, "services");
    test_mkdir_p(dir);
    test_path_join(file, sizeof(file), dir, "sample.txt");
    test_write_string(file, "one\n");
    run_git(repo, (const char *const[]){ "git", "add", "services/sample.txt", NULL });
    run_git(repo, (const char *const[]){ "git", "commit", "-m", "initial", NULL });
    test_write_string(file, "one\ntwo\n");

    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    assert(wsap_git_open(repo, &ide.git) == WSAP_GIT_OK);
    ide.git_tab = 0;
    ide.git_selected = 0u;
    wui_tk_widget *body = make_left_dock(&ide, WSAP_PANEL_GIT);
    assert(find_widget_containing(body, "Show Hunks") != NULL);
    assert(find_widget_containing(body, "Hide Hunks") == NULL);

    assert(wsap_dispatch_action(&ide, WSAP_ACT_GIT_PANEL_EXPAND_SELECTED_ENTRY, NULL));
    assert(find_widget_containing(body, "Hide Hunks") != NULL);
    assert(find_widget_containing(body, "Show Hunks") == NULL);

    assert(wsap_dispatch_action(&ide, WSAP_ACT_GIT_PANEL_COLLAPSE_SELECTED_ENTRY, NULL));
    assert(find_widget_containing(body, "Show Hunks") != NULL);
    assert(find_widget_containing(body, "Hide Hunks") == NULL);

    check_modified_project_tree(&ide, repo);
    destroy_ide(&ide, body);
#else
    (void)root;
    printf("panels_test: Git panel parity skipped (libgit2 disabled)\n");
#endif
}

#ifdef WSAP_HAS_LIBGIT2
static void git_click(wui_tk_surface *surface, wui_tk_widget *widget)
{
    assert(widget);
    wui_tk_surface_prepare(surface);
    wui_tk_rect2i r = widget->bounds;
    assert(r.width > 0 && r.height > 0);
    wui_tk_pointer_event p = {
        .kind = WUI_TK_POINTER_PRESS, .button = WUI_TK_POINTER_BUTTON_PRIMARY,
        .pos = { r.x + r.width / 2, r.y + r.height / 2 },
    };
    wui_tk_ui_event event = wui_tk_ui_event_pointer(p, 1);
    assert(wui_tk_surface_dispatch(surface, &event));
    p.kind = WUI_TK_POINTER_RELEASE;
    event = wui_tk_ui_event_pointer(p, 2);
    assert(wui_tk_surface_dispatch(surface, &event));
}

static void git_key(wui_tk_surface *surface, wui_tk_ui_key key)
{
    wui_tk_ui_event event = wui_tk_ui_event_key((wui_tk_key_event){
        .key = key, .pressed = true,
    }, 3);
    assert(wui_tk_surface_dispatch(surface, &event));
}

static wsap_tab *check_clean_diff(wsap_ide *ide, const char *expected)
{
    wsap_tab *tab = wsap_ide_active_tab(ide);
    assert(tab && tab->kind == WSAP_ITEM_DIFF && tab->editor && tab->editor->read_only);
    assert(!tab->shown_dirty && !editor_document_modified(tab->editor->doc));
    assert(!editor_document_can_undo(tab->editor->doc));
    char *text = editor_text_dup(editor_document_text(tab->editor->doc), NULL);
    assert(text && strstr(text, expected));
    free(text);
    return tab;
}

static void test_git_history_and_close(const char *root)
{
    char repo[PATH_MAX], file[PATH_MAX];
    test_path_join(repo, sizeof(repo), root, "history");
    test_mkdir_p(repo);
    run_git(repo, (const char *const[]){ "git", "init", "-b", "main", NULL });
    run_git(repo, (const char *const[]){ "git", "config", "user.name", "Test User", NULL });
    run_git(repo, (const char *const[]){ "git", "config", "user.email", "test@example.com", NULL });
    test_path_join(file, sizeof(file), repo, "example.txt");

    wsap_ide ide;
    assert(wsap_ide_init(&ide, false));
    ide.settings.lsp_enabled = false;
    ide.session_disabled = true;
    wsap_ide_build_ui(&ide);
    wui_tk_font_session *fonts = NULL;
    assert(wui_tk_font_new_session(&fonts) == WUI_TK_OK);
    wui_tk_font_begin_frame(fonts, 1.0f);
    wui_tk_css_sheet sheet = { 0 };
    assert(wsap_theme_build_css(ide.theme, "sans-serif", 14, &sheet));
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);
    wui_tk_surface_set_sheet(&surface, &sheet);
    assert(wui_tk_surface_set_root(&surface, ide.ui_root));
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(1152, 720));
    wsap_ide_open_folder(&ide, repo);
    assert(ide.git);
    char first[41], last[41], short_id[8];
    test_write_string(file, "one\n");
    assert(wsap_git_stage_file(ide.git, "example.txt") == WSAP_GIT_OK);
    assert(wsap_git_commit(ide.git, "First revision", false, first) == WSAP_GIT_OK);
    test_write_string(file, "one\ntwo\n");
    assert(wsap_git_stage_file(ide.git, "example.txt") == WSAP_GIT_OK);
    assert(wsap_git_commit(ide.git, "Second revision\n\nBody of message", false, last) == WSAP_GIT_OK);
    test_write_string(file, "one\ntwo\nworking copy\n");
    wsap_tab *file_tab = wsap_ide_open_file(&ide, file, 1, 1);
    assert(file_tab);
    wsap_pane *pane = ide.active_pane;
    size_t start_count = pane->tab_count;
    assert(wsap_dispatch_action(&ide, WSAP_ACT_GIT_DIFF, NULL));
    check_clean_diff(&ide, "+working copy");
    assert(!wsap_ide_has_dirty_tabs(&ide) && wsap_ide_save_all(&ide));
    wsap_ide_close_tab(&ide, pane, pane->active_index, false);
    assert(!ide.dirty_prompt_active && wsap_ide_active_tab(&ide) == file_tab);

    assert(wsap_git_stage_file(ide.git, "example.txt") == WSAP_GIT_OK);
    wsap_ide_focus_dock_panel(&ide, WSAP_PANEL_GIT);
    git_click(&surface, find_widget_containing(ide.dock_left_body, "example.txt"));
    wsap_tab *staged = check_clean_diff(&ide, "+working copy");
    assert(strstr(staged->title, "Staged"));
    wsap_ide_close_tab(&ide, pane, pane->active_index, false);
    assert(!ide.dirty_prompt_active && wsap_ide_active_tab(&ide) == file_tab);
    git_click(&surface, find_widget_containing(ide.dock_left_body, "History"));
    assert(ide.git_tab == 1 && wui_tk_widget_has_focus(ide.dock_git_commit));
    assert(!strcmp(ide.git_history_selected, last));
    wui_tk_widget *selected_row = ide.dock_git_commit;
    for (int i = 0; i < 2000 && wsap_history_pending(&ide); ++i) {
        /* Isolate the status update. A separate file watcher poll can
         * legitimately rebuild every row after staging the file above. */
        wsap_history_poll(&ide, &pane, 1);
        usleep(1000);
    }
    assert(!wsap_history_pending(&ide));
    assert(ide.dock_git_commit == selected_row && wui_tk_widget_has_focus(selected_row));
    assert(strstr(wui_tk_widget_tooltip(selected_row), "-0 +1"));
    wui_tk_surface_prepare(&surface);
    wui_tk_widget *subject = find_widget_containing(ide.dock_git_commit, "Second revision");
    wui_tk_widget *author = find_widget_containing(ide.dock_git_commit, "Test User");
    assert(subject && author && wui_tk_rect2i_end(subject->bounds).y <= author->bounds.y);
    wui_tk_widget *minus = find_widget_containing(subject->parent, "-0");
    wui_tk_widget *plus = find_widget_containing(subject->parent, "+1");
    assert(minus && plus && wui_tk_rect2i_end(subject->bounds).x <= minus->bounds.x);
    assert(wui_tk_rect2i_end(minus->bounds).x < plus->bounds.x);
    assert(wui_tk_rect2i_end(plus->bounds).x <= wui_tk_rect2i_end(selected_row->bounds).x);
    git_key(&surface, WUI_TK_UI_KEY_DOWN);
    assert(!strcmp(ide.git_history_selected, first));
    wsap_panels_rebuild_left(&ide);
    assert(wui_tk_widget_has_focus(ide.dock_git_commit));
    git_key(&surface, WUI_TK_UI_KEY_ENTER);
    wsap_tab *commit = check_clean_diff(&ide, "+one");
    assert(!strcmp(commit->commit_hash, first) && !wsap_ide_has_dirty_tabs(&ide));
    snprintf(short_id, sizeof(short_id), "%.7s", first);
    assert(wsap_ide_open_commit(&ide, short_id) == commit);
    assert(pane->tab_count == start_count + 1);
    wsap_ide_close_tab(&ide, pane, pane->active_index, false);
    assert(!ide.dirty_prompt_active && wsap_ide_active_tab(&ide) == file_tab);

    assert(editor_document_insert(file_tab->editor->doc, 0, "local", 5));
    git_click(&surface, find_widget_containing(ide.dock_left_body, "Second revision"));
    commit = check_clean_diff(&ide, "Body of message");
    assert(!strcmp(commit->commit_hash, last) && wsap_ide_has_dirty_tabs(&ide));
    git_click(&surface, find_widget_with_tooltip(ide.dock_left_body, "Open Commit Graph in Tab"));
    wsap_tab *graph = wsap_ide_active_tab(&ide);
    assert(graph && graph->graph_view && graph->graph_view->commit_count == 2);
    assert(!wsap_history_pending(&ide));
    for (size_t i = 0; i < 2; ++i) {
        wsap_git_shortstat stat = graph->graph_view->commits[i].shortstat;
        assert(stat.available && stat.deletions == 0 && stat.additions == 1);
    }
    wui_tk_surface_prepare(&surface);
    assert(graph->graph_view->widget.bounds.height == pane->content_host->bounds.height);
    assert(graph->graph_view->widget.bounds.height > 100);
    assert(wsap_dispatch_action(&ide, WSAP_ACT_GIT_PANEL_ACTIVATE_HISTORY_TAB, NULL));
    assert(wsap_ide_active_tab(&ide) == graph && pane->tab_count == start_count + 2);
    git_key(&surface, WUI_TK_UI_KEY_ENTER);
    assert(wsap_ide_active_tab(&ide) == commit && pane->tab_count == start_count + 2);
    wsap_ide_close_tab(&ide, pane, pane->active_index, false);
    assert(!ide.dirty_prompt_active && pane->tab_count == start_count + 1);
    assert(wsap_ide_active_tab(&ide) == graph);
    git_key(&surface, WUI_TK_UI_KEY_DOWN);
    git_key(&surface, WUI_TK_UI_KEY_ENTER);
    check_clean_diff(&ide, "First revision");
    assert(!strcmp(ide.git_history_selected, first));
    wsap_ide_open_git_graph(&ide);
    assert(wsap_ide_active_tab(&ide) == graph && graph->graph_view->selected == 1);

    /* Simulate a History refresh at a different HEAD before the first
     * graph batch has been applied. Neither view should lose its totals. */
    wsap_git_commit_info head = {0};
    assert(wsap_git_commit(ide.git, "Third revision", false, head.hash) == WSAP_GIT_OK);
    wsap_history_clear(&ide);
    wsap_git_commit_info *rows = graph->graph_view->commits;
    rows[0].shortstat = rows[1].shortstat = (wsap_git_shortstat){0};
    wsap_history_request(&ide, rows, 2);
    wsap_history_request(&ide, &head, 1);
    for (int i = 0; i < 2000 && wsap_history_pending(&ide); ++i) {
        wsap_history_poll(&ide, &pane, 1);
        usleep(1000);
    }
    assert(!wsap_history_pending(&ide));
    assert(rows[0].shortstat.available && rows[1].shortstat.available);
    wsap_history_request(&ide, &head, 1);
    assert(head.shortstat.available && head.shortstat.additions == 1);

    wsap_ide_close_tab(&ide, pane, 0, false);
    assert(ide.dirty_prompt_active && ide.pending_close_tab == file_tab);
    wsap_modals_close(&ide);
    assert(wui_tk_surface_finish(&surface));
    wsap_ide_destroy(&ide);
    wui_tk_css_sheet_destroy(&sheet);
    wui_tk_font_done_session(fonts);
}
#endif

static void test_outline_panel_selected_entry_expand_collapse(const char *root)
{
    char lua_path[PATH_MAX];
    test_path_join(lua_path, sizeof(lua_path), root, "outline.lua");
    test_write_string(lua_path,
                      "local function outer()\n"
                      "  local function inner()\n"
                      "    return 1\n"
                      "  end\n"
                      "  return inner()\n"
                      "end\n");

    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    assert(wsap_ide_open_file(&ide, lua_path, 1u, 1u) != NULL);
    wsap_editor_view *ev = wsap_ide_active_editor(&ide);
    assert(ev != NULL && ev->syntax != NULL);
    wsap_editor_view_reparse(ev, true);
    struct wsap_symbol syms[16];
    size_t ns = wsap_syntax_symbols(ev->syntax, syms, 16u);
    size_t parent_idx = SIZE_MAX;
    for (size_t i = 0u; i + 1u < ns; i++) {
        if (syms[i + 1u].depth > syms[i].depth) {
            parent_idx = i;
            break;
        }
    }
    assert(parent_idx != SIZE_MAX);
    const char *child_name = syms[parent_idx + 1u].name;
    assert(child_name[0] != '\0');

    ide.outline_selected = parent_idx;
    wui_tk_widget *body = make_left_dock(&ide, WSAP_PANEL_OUTLINE);
    assert(find_widget_containing(body, child_name) != NULL);

    assert(wsap_dispatch_action(&ide, WSAP_ACT_OUTLINE_PANEL_COLLAPSE_SELECTED_ENTRY, NULL));
    assert(find_widget_containing(body, child_name) == NULL);
    assert(find_widget_containing(body, syms[parent_idx].name) != NULL);

    assert(wsap_dispatch_action(&ide, WSAP_ACT_OUTLINE_PANEL_EXPAND_SELECTED_ENTRY, NULL));
    assert(find_widget_containing(body, child_name) != NULL);

    destroy_ide(&ide, body);
}

static void test_settings_nav_collapse_expand_and_state_cleanup(void)
{
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings_nav_index = 1u;
    assert(wsap_ide_open_special_tab(&ide, WSAP_ITEM_SETTINGS, "Settings", NULL) != NULL);
    wui_tk_widget *root = wsap_ide_active_tab(&ide)->custom_root;
    assert(root != NULL);
    assert(find_widget_containing(root, "Soft Wrap") != NULL);

    assert(wsap_dispatch_action(&ide, WSAP_ACT_SETTINGS_EDITOR_COLLAPSE_NAV_ENTRY, NULL));
    assert(find_widget_containing(root, "Soft Wrap") == NULL);
    assert(find_widget_containing(root, "Entry collapsed") != NULL);

    assert(wsap_dispatch_action(&ide, WSAP_ACT_SETTINGS_EDITOR_EXPAND_NAV_ENTRY, NULL));
    assert(find_widget_containing(root, "Soft Wrap") != NULL);
    assert(find_widget_containing(root, "Entry collapsed") == NULL);

    /* Collapse category 0, then verify cleanup releases the per-IDE panel state. */
    ide.settings_nav_index = 0u;
    assert(wsap_dispatch_action(&ide, WSAP_ACT_SETTINGS_EDITOR_COLLAPSE_NAV_ENTRY, NULL));
    assert(find_widget_containing(root, "Dark Mode") == NULL);
    wsap_panels_cleanup(&ide);
    assert(ide.panel_state == NULL);
    assert(find_widget_containing(root, "Dark Mode") == NULL);
    assert(wsap_panels_init(&ide));
    wui_tk_widget *fresh = wsap_panels_build_settings_view(&ide);
    assert(fresh != NULL);
    assert(find_widget_containing(fresh, "Dark Mode") != NULL);
    wui_tk_widget_destroy(fresh);

    wsap_panels_cleanup(&ide);
    wsap_ide_destroy(&ide);
}

static void test_status_icons_after_theme_change(void)
{
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    wui_tk_font_session *fonts = NULL;
    assert(wui_tk_font_new_session(&fonts) == WUI_TK_OK);
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);
    wui_tk_font_begin_frame(fonts, 1.0f);
    wsap_ide_build_ui(&ide);
    assert(wui_tk_surface_set_root(&surface, ide.ui_root));
    assert(wsap_ide_open_new_file(&ide));
    wsap_ide_apply_theme(&ide, "One Light");
    wui_tk_surface_resize(&surface, wui_tk_vec2i_make(620, 380));
    int height = ide.statusbar->bounds.height;
    assert(height > 0 && height <= 32);

    /* A long message in a narrow window must not wrap the branch vertically. */
    memset(ide.last_status_msg, 'a', sizeof(ide.last_status_msg) - 1);
    ide.last_status_msg[sizeof(ide.last_status_msg) - 1] = 0;
    wsap_ide_update_statusbar(&ide);
    wui_tk_surface_prepare(&surface);
    assert(ide.statusbar->bounds.height == height);
    assert(strstr(wui_tk_widget_tooltip(ide.status_left), ide.last_status_msg));
    assert(!strcmp(wui_tk_label_text(ide.status_errors), "0"));
    assert(!strcmp(wui_tk_label_text(ide.status_warnings), "0"));
    ide.settings.ui_font_size = 16.5f;
    wsap_ide_refresh_style(&ide);
    wui_tk_surface_prepare(&surface);
    assert(wui_tk_widget_resolved_style(ide.statusbar)->font_size.val == 16.5f);
    assert(wui_tk_surface_finish(&surface));
    wsap_ide_destroy(&ide);
    wui_tk_font_done_session(fonts);
}

static void test_settings_resize(void)
{
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    wui_tk_font_session *fonts = NULL;
    assert(wui_tk_font_new_session(&fonts) == WUI_TK_OK);
    wui_tk_css_sheet sheet = { 0 };
    assert(wsap_theme_build_css(ide.theme, "sans-serif", 14, &sheet));
    wui_tk_surface surface;
    wui_tk_surface_init(&surface, NULL, NULL);
    wui_tk_surface_set_fonts(&surface, fonts);
    wui_tk_surface_set_sheet(&surface, &sheet);
    static const int widths[] = { 1160, 544, 380, 1160 };
    static const float scales[] = { 1.0f, 1.25f, 2.0f };

    for (size_t cat = 0; cat < 5; cat++) {
        ide.settings_nav_index = cat;
        wui_tk_widget *root = wsap_panels_build_settings_view(&ide);
        assert(root && wui_tk_surface_set_root(&surface, root));
        wui_tk_widget *open = find_widget_containing(root, "Open settings.json");
        wui_tk_widget *save = find_widget_containing(root, "Save Settings");
        assert(open && save);
        wui_tk_widget *header = open->parent->parent;
        wui_tk_widget *title = header->first_child->first_child;
        wui_tk_widget *subtitle = title->next_sibling;
        wui_tk_widget *body = header->next_sibling;
        assert(subtitle && body);
        for (size_t s = 0; s < sizeof(scales) / sizeof(scales[0]); s++) {
            float scale = scales[s];
            wui_tk_font_begin_frame(fonts, scale);
            wui_tk_surface_set_scale(&surface, (wui_tk_css_scale_ctx){ .dpi_scale = scale });
            for (size_t i = 0; i < sizeof(widths) / sizeof(widths[0]); i++) {
                int width = (int)(widths[i] * scale);
                wui_tk_surface_resize(&surface, wui_tk_vec2i_make(width, (int)(720 * scale)));
                assert(title->bounds.height > 0 && title->bounds.height < 30 * scale);
                assert(wui_tk_rect2i_end(open->bounds).y <= body->bounds.y);
                assert(wui_tk_rect2i_end(save->bounds).y <= body->bounds.y);
                assert(wui_tk_rect2i_end(save->bounds).x <= width);
                assert(open->bounds.width > 0 && save->bounds.width > 0);
                if (widths[i] <= 544) {
                    assert(open->bounds.y >= wui_tk_rect2i_end(subtitle->bounds).y);
                    assert(title->bounds.width > 150 * scale);
                } else {
                    assert(open->bounds.x >= wui_tk_rect2i_end(title->bounds).x);
                    assert(open->bounds.y < wui_tk_rect2i_end(subtitle->bounds).y);
                }
            }
        }
        assert(wui_tk_surface_set_root(&surface, NULL));
        wui_tk_widget_destroy(root);
    }
    assert(wui_tk_surface_finish(&surface));
    wui_tk_css_sheet_destroy(&sheet);
    wui_tk_font_done_session(fonts);
    wsap_ide_destroy(&ide);
}

static void test_settings_switch_callback_without_action_handler(void)
{
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings.soft_wrap = false;
    ide.settings_nav_index = 1u;
    wui_tk_widget *root = wsap_panels_build_settings_view(&ide);
    assert(root != NULL);
    wui_tk_widget *toggle = find_toggle_by_id(root, "switch", 2u);
    assert(toggle != NULL);

    wui_tk_key_event key = {
        .key = WUI_TK_UI_KEY_ENTER,
        .action = WUI_TK_UI_KEY_PRESS,
    };
    wui_tk_ui_event ev = wui_tk_ui_event_key(key, 1u);
    assert(wui_tk_widget_event(toggle, &ev));
    key.action = WUI_TK_UI_KEY_RELEASE;
    ev = wui_tk_ui_event_key(key, 2u);
    assert(wui_tk_widget_event(toggle, &ev));
    assert(ide.settings.soft_wrap);

    wui_tk_widget_destroy(root);
    ide.settings_nav_index = 0u;
    root = wsap_panels_build_settings_view(&ide);
    assert(root != NULL);
    wui_tk_widget *decorations = find_toggle_by_id(root, "switch", 13u);
    assert(decorations != NULL);
    bool before = ide.settings.server_side_decorations;
    key.action = WUI_TK_UI_KEY_PRESS;
    ev = wui_tk_ui_event_key(key, 3u);
    assert(wui_tk_widget_event(decorations, &ev));
    key.action = WUI_TK_UI_KEY_RELEASE;
    ev = wui_tk_ui_event_key(key, 4u);
    assert(wui_tk_widget_event(decorations, &ev));
    assert(ide.settings.server_side_decorations == !before);

    wui_tk_widget_destroy(root);
    wsap_panels_cleanup(&ide);
    wsap_ide_destroy(&ide);
}

static void test_bottom_dock_height_stepper(void)
{
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    ide.settings_nav_index = 2;
    ide.settings.bottom_dock_height = 720;
    wui_tk_widget *settings = wsap_panels_build_settings_view(&ide);
    wui_tk_widget *label = find_widget_containing(settings, "Bottom Dock Height");
    assert(label);
    wui_tk_widget *increase = find_widget_with_tooltip(label->parent->parent, "Increase");
    assert(increase);
    wui_tk_ui_event key = wui_tk_ui_event_key((wui_tk_key_event){
        .key = WUI_TK_UI_KEY_ENTER, .action = WUI_TK_UI_KEY_PRESS,
    }, 1);
    assert(wui_tk_widget_event(increase, &key));
    key.data.key.action = WUI_TK_UI_KEY_RELEASE;
    assert(wui_tk_widget_event(increase, &key));
    assert(ide.settings.bottom_dock_height == 740);
    wui_tk_widget_destroy(settings);
    wsap_ide_destroy(&ide);
}

static void test_concurrent_ides_panel_state_isolation(void)
{
    enum { IDE_COUNT = 6 };
    wsap_ide ides[IDE_COUNT];
    memset(ides, 0xA5, sizeof(ides));

    assert(!wsap_panels_init(NULL));
    wsap_panels_cleanup(NULL);

    for (size_t i = 0u; i < IDE_COUNT; i++) {
        assert(wsap_ide_init(&ides[i], true));
        assert(ides[i].panel_state != NULL);
    }
    for (size_t i = 0u; i < IDE_COUNT; i++) {
        for (size_t j = i + 1u; j < IDE_COUNT; j++) {
            assert(ides[i].panel_state != ides[j].panel_state);
        }
    }

    for (size_t i = 0u; i < IDE_COUNT; i++) {
        ides[i].settings_nav_index = 1u;
        wsap_panels_settings_set_nav_collapsed(&ides[i], (i % 2u) == 1u);
    }
    for (size_t i = 0u; i < IDE_COUNT; i++) {
        wui_tk_widget *view = wsap_panels_build_settings_view(&ides[i]);
        assert(view != NULL);
        bool collapsed = (i % 2u) == 1u;
        assert((find_widget_containing(view, "Soft Wrap") == NULL) == collapsed);
        assert((find_widget_containing(view, "Entry collapsed") != NULL) == collapsed);
        wui_tk_widget_destroy(view);
    }

    /* Removing the Files panel leaves the dock lookup at -1 while its built button stays live. */
    wui_tk_widget *body = make_left_dock(&ides[0], WSAP_PANEL_FILES);
    wui_tk_widget *collapse_all = find_widget_with_tooltip(body, "Collapse Folders");
    assert(collapse_all != NULL);
    ides[0].dock_panels[WSAP_DOCK_LEFT][0] = WSAP_PANEL_SEARCH;
    assert(wsap_ide_dock_of_panel(&ides[0], WSAP_PANEL_FILES) == -1);
    wui_tk_key_event key = {
        .key = WUI_TK_UI_KEY_ENTER,
        .action = WUI_TK_UI_KEY_PRESS,
    };
    wui_tk_ui_event ev = wui_tk_ui_event_key(key, 1u);
    assert(wui_tk_widget_event(collapse_all, &ev));
    wui_tk_widget_destroy(body);
    ides[0].dock_left_body = NULL;
    ides[0].dock_left_list = NULL;

    for (size_t i = 0u; i < IDE_COUNT; i++) {
        wsap_panels_cleanup(&ides[i]);
        assert(ides[i].panel_state == NULL);
        wsap_panels_cleanup(&ides[i]);
        wsap_ide_destroy(&ides[i]);
    }
}

/* Presses the button of the row called label that contains text, or has it as a tooltip,
 * on a new settings page. */
static void press_setting(wsap_ide *ide, const char *label, const char *text)
{
    ide->settings_nav_index = 1u;
    wui_tk_widget *root = wsap_panels_build_settings_view(ide);
    wui_tk_widget *row = find_widget_containing(root, label);
    assert(row);
    row = row->parent->parent;
    wui_tk_widget *button = find_widget_with_tooltip(row, text);
    if (!button) button = find_widget_containing(row, text);
    assert(button);
    wui_tk_ui_event key = wui_tk_ui_event_key((wui_tk_key_event){
        .key = WUI_TK_UI_KEY_ENTER, .action = WUI_TK_UI_KEY_PRESS,
    }, 1);
    while (button != row && !wui_tk_widget_event(button, &key)) button = button->parent;
    assert(button != row);
    key.data.key.action = WUI_TK_UI_KEY_RELEASE;
    assert(wui_tk_widget_event(button, &key));
    wui_tk_widget_destroy(root);
}

static void test_guide_and_whitespace_settings(void)
{
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    const wsap_indent_guides *guides = &ide.settings.indent_guides;
    press_setting(&ide, "Show Whitespaces", "Trailing");
    assert(ide.settings.show_whitespaces == WSAP_SHOW_WHITESPACES_TRAILING);
    press_setting(&ide, "Show Whitespaces", "Selection");
    assert(ide.settings.show_whitespaces == WSAP_SHOW_WHITESPACES_SELECTION);
    press_setting(&ide, "Background Coloring", "Indent Aware");
    assert(guides->background_coloring == WSAP_GUIDE_COLORING_INDENT_AWARE);
    press_setting(&ide, "Line Numbers", "Relative");
    assert(ide.settings.line_numbers == 2u);

    press_setting(&ide, "Active Line Width", "Decrease");
    assert(guides->active_line_width == 1u);
    for (int i = 0; i < 12; i++) press_setting(&ide, "Active Line Width", "Increase");
    assert(guides->active_line_width == WSAP_GUIDE_MAX_WIDTH && guides->line_width == 1u);
    wsap_panels_cleanup(&ide);
    wsap_ide_destroy(&ide);
}

static void press_button(wui_tk_widget *button)
{
    assert(button);
    wui_tk_ui_event key = wui_tk_ui_event_key((wui_tk_key_event){
        .key = WUI_TK_UI_KEY_ENTER, .action = WUI_TK_UI_KEY_PRESS,
    }, 1);
    /* Enter activates on press and can synchronously rebuild the whole page. */
    assert(wui_tk_widget_event(button, &key));
}

static wui_tk_widget *font_controls(wsap_tab *settings, const char *title)
{
    wui_tk_widget *label = find_widget_containing(settings->custom_root, title);
    assert(label);
    return label->parent->next_sibling;
}

static void test_font_controls(void)
{
    wsap_ide ide;
    assert(wsap_ide_init(&ide, true));
    wui_tk_font_session *fonts = NULL;
    assert(wui_tk_font_new_session(&fonts) == WUI_TK_OK);
    ide.fonts = fonts;
    wsap_modals_build_overlays(&ide);
    wsap_tab *first = wsap_ide_open_new_file(&ide);
    wsap_tab *second = wsap_ide_open_new_file(&ide);
    wsap_tab *settings = wsap_ide_open_special_tab(&ide, WSAP_ITEM_SETTINGS, "Settings", NULL);
    assert(first && second && settings);

    /* Exercise the terminal grid and the scene fallback without spawning shells. */
    ide.dock_terms = calloc(1, sizeof(*ide.dock_terms));
    assert(ide.dock_terms);
    ide.dock_term_count = ide.dock_term_cap = 1;
    wsap_terminal_view *grid = ide.dock_terms->view = calloc(1, sizeof(*grid));
    wsap_terminal_view *split = ide.dock_terms->split_view = calloc(1, sizeof(*split));
    assert(grid && split);
    wsap_terminal_view_init(grid, NULL, ide.theme, fonts, 14);
    wsap_terminal_view_init(split, NULL, ide.theme, fonts, 14);
    grid->grid_enabled = true;
    wsap_terminal_view_sync_size(grid);

    press_button(find_widget_with_tooltip(font_controls(settings, "Terminal Font"), "Increase"));
    assert(grid->font_size_px == 15 && split->font_size_px == 15);
    assert(first->editor->font_size_px == 15 && ide.settings.ui_font_size == 16);
    press_button(find_widget_with_tooltip(font_controls(settings, "Buffer Font"), "Decrease"));
    assert(first->editor->font_size_px == 14 && second->editor->font_size_px == 14);
    assert(grid->font_size_px == 15 && split->font_size_px == 15);
    ide.dock_term_view = split;
    ide.focus_part = WSAP_FOCUS_TERMINAL;
    assert(wsap_dispatch_action(&ide, WSAP_ACT_ZED_INCREASE_BUFFER_FONT_SIZE, NULL));
    assert(grid->font_size_px == 16 && split->font_size_px == 16 && second->editor->font_size_px == 14);
    ide.focus_part = WSAP_FOCUS_EDITOR;
    press_button(find_widget_with_tooltip(font_controls(settings, "UI Font"), "Increase"));
    assert(ide.settings.ui_font_size == 17 && first->editor->font_size_px == 14);

    const char *titles[] = {"UI Font", "Buffer Font", "Terminal Font"};
    const wsap_modal_kind kinds[] = {WSAP_MODAL_UI_FONT, WSAP_MODAL_BUFFER_FONT, WSAP_MODAL_TERMINAL_FONT};
    for (size_t i = 0; i < 3; ++i) {
        press_button(font_controls(settings, titles[i])->first_child);
        assert(ide.modal_kind == kinds[i] && ide.picker_count);
        assert(!strcmp(ide.picker_items[0].payload, i ? "monospace" : "sans-serif"));
        if (ide.picker_count == 1) {
            /* A platform without font enumeration still offers its default. */
            wsap_modals_close(&ide);
            continue;
        }
        size_t index = 1;
        for (size_t j = 1; j < ide.picker_count; ++j) {
            if (strstr(ide.picker_items[j].label, i ? "Mono" : "Sans")) {
                index = j;
                break;
            }
        }
        char *name = strdup(ide.picker_items[index].label);
        assert(name);
        wui_tk_ui_event query = wui_tk_ui_event_text(name, strlen(name), 0);
        assert(wui_tk_widget_event(wui_tk_input_widget(ide.modal_input), &query));
        assert(!strcmp(ide.picker_items[0].label, name));
        assert(wsap_modals_confirm(&ide, false));
        assert(widget_text_contains(font_controls(settings, titles[i])->first_child, name));
        if (!i) {
            assert(!strcmp(ide.settings.ui_font_family, name));
            assert(ide.has_css_sheet && !first->editor->mono.family[0]);
        } else if (i == 1) {
            assert(!strcmp(first->editor->mono.family, name));
            assert(!strcmp(second->editor->mono.family, name));
            assert(!grid->mono.family[0] && !split->mono.family[0]);
        } else {
            assert(!strcmp(grid->mono.family, name) && !strcmp(split->mono.family, name));
            wui_tk_font_settings cfg;
            assert(wui_tk_font_get_settings(fonts, &cfg) == WUI_TK_OK);
            assert(!strcmp(cfg.cell_family, name));
            assert(grid->grid_font_epoch == grid->mono.font_epoch);
        }
        wsap_modals_open(&ide, kinds[i]);
        assert(!strcmp(ide.picker_items[0].payload, name));
        wsap_modals_close(&ide);
        free(name);
    }

    wsap_tab *fresh = wsap_ide_open_new_file(&ide);
    assert(fresh && !strcmp(fresh->editor->mono.family, first->editor->mono.family));
    assert(fresh->editor->font_size_px == 14);
    wsap_modals_open(&ide, WSAP_MODAL_BUFFER_FONT);
    if (strcmp(ide.settings.buffer_font_family, "monospace")) {
        assert(!strcmp(ide.picker_items[1].payload, "monospace"));
        wsap_modals_move_selection(&ide, 1, 0);
    }
    assert(wsap_modals_confirm(&ide, false));
    assert(!fresh->editor->mono.family[0] && !first->editor->mono.family[0]);
    assert(!strcmp(ide.settings.buffer_font_family, "monospace"));

    /* Settings files and profiles may specify fractional logical pixels. */
    ide.settings.ui_font_size = 16.5f;
    ide.settings.buffer_font_size = 15.75f;
    ide.settings.terminal_font_size = 14.5f;
    wsap_ide_sync_fonts(&ide);
    wsap_panels_refresh_settings(&ide);
    assert(find_widget_containing(font_controls(settings, "UI Font"), "16.5 px"));
    assert(find_widget_containing(font_controls(settings, "Buffer Font"), "15.75 px"));
    assert(find_widget_containing(font_controls(settings, "Terminal Font"), "14.5 px"));
    assert(first->editor->font_size_px == 15.75f && split->font_size_px == 14.5f);
    wsap_tab *opened = wsap_ide_open_new_file(&ide);
    assert(opened && opened->editor->font_size_px == 15.75f);
    wsap_ide_destroy(&ide);
    wui_tk_font_done_session(fonts);
}

int main(void)
{
    char root[512];
    test_temp_dir_create(root, sizeof(root), "panels");
    test_env_isolate(root);

    test_search_list_direct_scroll();
    test_dock_tabs_svg_icons_tooltips_and_dnd();
    test_floating_tools();
    test_group_drag_and_guides();
    test_dock_tab_fade();
    test_git_panel_selected_entry_expand_collapse(root);
#ifdef WSAP_HAS_LIBGIT2
    test_git_history_and_close(root);
#endif
    test_outline_panel_selected_entry_expand_collapse(root);
    test_settings_nav_collapse_expand_and_state_cleanup();
    test_status_icons_after_theme_change();
    test_settings_resize();
    test_font_controls();
    test_guide_and_whitespace_settings();
    test_settings_switch_callback_without_action_handler();
    test_bottom_dock_height_stepper();
    test_concurrent_ides_panel_state_isolation();

    test_temp_dir_remove(root);
    printf("ui_panels_test: PASS\n");
    return 0;
}
