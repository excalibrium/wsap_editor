#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "ide/project.h"
#include "ide/settings.h"
#include "../test_support.h"

static bool exists(const char *path)
{
    struct stat st;
    return lstat(path, &st) == 0;
}

static void test_settings_roundtrip(const char *root)
{
    wsap_settings s;
    wsap_settings_init_defaults(&s);
    assert(s.dark_mode);
    assert(s.vsync);
    s.vsync = false;
    assert(!s.zed_shortcuts && !s.vim_mode);
    s.zed_shortcuts = true;
    assert(s.tab_size == 4u);
    assert(s.ui_font_size == 16 && s.buffer_font_size == 15 && s.terminal_font_size == 14);
    wsap_settings_zoom_ui(&s, -2);
    assert(s.ui_font_size == 14 && s.buffer_font_size == 15);
    wsap_settings_zoom_ui(&s, 0);
    assert(s.ui_font_size == 16);
    wsap_settings_zoom_buffer(&s, 2.0f);
    assert(s.buffer_font_size == 17.0f);
    wsap_settings_zoom_buffer(&s, 0.0f);
    assert(s.buffer_font_size == 15.0f && s.terminal_font_size == 14.0f);
    wsap_settings_zoom_terminal(&s, 100.0f);
    assert(s.terminal_font_size == 48 && s.buffer_font_size == 15);
    wsap_settings_zoom_terminal(&s, 0);
    wsap_settings_zoom_terminal(&s, 3);
    free(s.terminal_font_family);
    s.terminal_font_family = strdup("Terminal Mono");
    free(s.buffer_font_family);
    s.buffer_font_family = strdup("Buffer Mono");
    free(s.ui_font_family);
    s.ui_font_family = strdup("My Sans");
    wsap_settings_toggle_mode(&s);
    assert(!s.dark_mode);
    assert(wsap_settings_add_recent_project(&s, "/work/a"));
    assert(wsap_settings_add_recent_project(&s, "/work/b"));
    assert(wsap_settings_add_recent_project(&s, "/work/a"));
    assert(s.recent_project_count == 2u && strcmp(s.recent_projects[0], "/work/a") == 0);
    assert(wsap_settings_add_trusted_path(&s, "/work/a"));
    assert(wsap_settings_is_path_trusted(&s, "/work/a/sub"));
    assert(!wsap_settings_is_path_trusted(&s, "/work/ab"));

    assert(s.show_whitespaces == WSAP_SHOW_WHITESPACES_SELECTION);
    assert(s.indent_guides.enabled && s.indent_guides.line_width == 1u);
    s.show_whitespaces = WSAP_SHOW_WHITESPACES_TRAILING;
    s.indent_guides = (wsap_indent_guides){
        .line_width = 3u, .active_line_width = 10u, .coloring = WSAP_GUIDE_COLORING_FIXED,
        .background_coloring = WSAP_GUIDE_COLORING_INDENT_AWARE,
    };

    char expected_cfg[PATH_MAX];
    test_path_join(expected_cfg, sizeof(expected_cfg), root,
                   "config/wsap_editor/settings.json");
    char *cfg = wsap_settings_config_path();
    assert(cfg && strstr(cfg, expected_cfg) != NULL);
    assert(wsap_settings_save(&s));

    wsap_settings s2;
    wsap_settings_init_defaults(&s2);
    assert(wsap_settings_load(&s2));
    assert(!s2.dark_mode);
    assert(!s2.vsync);
    assert(s2.zed_shortcuts && !s2.vim_mode);
    assert(!strcmp(s2.ui_font_family, "My Sans"));
    assert(!strcmp(s2.buffer_font_family, "Buffer Mono"));
    assert(!strcmp(s2.terminal_font_family, "Terminal Mono"));
    assert(s2.terminal_font_size == 17 && s2.buffer_font_size == 15 && s2.ui_font_size == 16);
    assert(s2.recent_project_count == 2u);
    assert(wsap_settings_is_path_trusted(&s2, "/work/a"));
    assert(s2.show_whitespaces == WSAP_SHOW_WHITESPACES_TRAILING);
    assert(!s2.indent_guides.enabled && s2.indent_guides.line_width == 3u);
    assert(s2.indent_guides.active_line_width == 10u);
    assert(s2.indent_guides.coloring == WSAP_GUIDE_COLORING_FIXED);
    assert(s2.indent_guides.background_coloring == WSAP_GUIDE_COLORING_INDENT_AWARE);

    /* Values that are out of range or unknown leave a usable setting. */
    char odd[PATH_MAX];
    test_path_join(odd, sizeof(odd), root, "odd.json");
    test_write_string(odd, "{\"ui_font_size\":14,\"buffer_font_size\":14,\"terminal_font_size\":17}");
    assert(wsap_settings_load_file(&s2, odd));
    assert(s2.ui_font_size == 14 && s2.buffer_font_size == 14 && s2.terminal_font_size == 17);
    test_write_string(odd, "{ \"buffer_font_size\": 18 }");
    assert(wsap_settings_load_file(&s2, odd));
    assert(s2.terminal_font_size == 18);
    wsap_settings_zoom_buffer(&s2, 1);
    assert(s2.buffer_font_size == 19 && s2.terminal_font_size == 18);
    test_write_string(odd, "{ \"show_whitespaces\": \"some\", \"indent_guides\": {"
                           "\"enabled\": true, \"line_width\": 99, \"active_line_width\": 0,"
                           "\"coloring\": 7, \"background_coloring\": \"fixed\" } }");
    assert(wsap_settings_load_file(&s2, odd));
    assert(s2.show_whitespaces == WSAP_SHOW_WHITESPACES_TRAILING);
    assert(s2.indent_guides.enabled && s2.indent_guides.line_width == 10u);
    assert(s2.indent_guides.active_line_width == 1u);
    assert(s2.indent_guides.coloring == WSAP_GUIDE_COLORING_FIXED);
    assert(s2.indent_guides.background_coloring == WSAP_GUIDE_COLORING_INDENT_AWARE);

    /* Huge float/64-bit integer JSON fields must clamp cleanly without overflow or truncation. */
    test_write_string(odd, "{ \"bottom_dock_height\": 1e30, \"indent_guides\": { \"line_width\": 4294967296 } }");
    assert(wsap_settings_load_file(&s2, odd));
    assert(s2.bottom_dock_height <= 16384.0f && s2.bottom_dock_height >= 80.0f);
    assert(s2.indent_guides.line_width == 10u);

    wsap_settings_clear(&s);
    wsap_settings_clear(&s2);
    free(cfg);
}

static void test_project_tree_and_ops(const char *root)
{
    char root_dir[PATH_MAX];
    char root2_dir[PATH_MAX];
    char path[PATH_MAX];
    test_path_join(root_dir, sizeof(root_dir), root, "ws");
    test_path_join(root2_dir, sizeof(root2_dir), root, "ws2");
    test_path_join(path, sizeof(path), root_dir, "sub");
    test_mkdir_p(path);
    test_path_join(path, sizeof(path), root_dir, ".git");
    test_mkdir_p(path);
    test_mkdir_p(root2_dir);

    test_path_join(path, sizeof(path), root_dir, ".gitignore");
    test_write_string(path, "*.tmp\n");

    wsap_project *p = wsap_project_create();
    assert(p != NULL);
    assert(wsap_project_add_root(p, root_dir));
    assert(wsap_project_add_root(p, root2_dir));
    assert(wsap_project_root_count(p) == 2u);

    char f1[PATH_MAX];
    char f2[PATH_MAX];
    char f_ign[PATH_MAX];
    char f_ren[PATH_MAX];
    char sub_dir[PATH_MAX];
    char missing[PATH_MAX];
    test_path_join(f1, sizeof(f1), root_dir, "alpha.txt");
    test_path_join(f2, sizeof(f2), root_dir, "beta.txt");
    test_path_join(f_ign, sizeof(f_ign), root_dir, "skip.tmp");
    test_path_join(f_ren, sizeof(f_ren), root_dir, "alpha_renamed.txt");
    test_path_join(sub_dir, sizeof(sub_dir), root_dir, "sub");
    test_path_join(missing, sizeof(missing), root_dir, "does_not_exist");
    assert(wsap_project_new_file(p, f1));
    assert(wsap_project_new_file(p, f2));
    assert(wsap_project_new_file(p, f_ign));
    assert(exists(f1) && exists(f2));

    assert(wsap_project_expand_all(p));
    ptrdiff_t idx1 = wsap_project_find_entry(p, f1);
    ptrdiff_t idx2 = wsap_project_find_entry(p, f2);
    assert(idx1 >= 0 && idx2 >= 0);
    assert(wsap_project_toggle_mark(p, (size_t)idx1));
    assert(wsap_project_toggle_mark(p, (size_t)idx2));
    const char *cp1 = NULL;
    const char *cp2 = NULL;
    assert(wsap_project_get_compare_pair(p, &cp1, &cp2));
    assert(strcmp(cp1, f1) == 0 && strcmp(cp2, f2) == 0);

    assert(wsap_project_rename(p, f1, f_ren));
    assert(!exists(f1) && exists(f_ren));
    assert(wsap_project_can_undo(p));
    assert(wsap_project_undo(p));
    assert(exists(f1) && !exists(f_ren));
    assert(wsap_project_redo(p));
    assert(!exists(f1) && exists(f_ren));

    char *dup = NULL;
    assert(wsap_project_duplicate(p, f_ren, &dup));
    assert(dup && exists(dup));
    assert(wsap_project_undo(p));
    assert(!exists(dup));
    assert(wsap_project_redo(p));
    assert(exists(dup));

    assert(wsap_project_clipboard_cut(p, dup));
    char *moved = NULL;
    assert(wsap_project_clipboard_paste(p, sub_dir, &moved));
    assert(moved && exists(moved) && !exists(dup));
    assert(wsap_project_undo(p));
    assert(exists(dup) && !exists(moved));
    free(moved);

    /* Pasting a directory into itself or a descendant must fail instead of recursing infinitely. */
    char sub_child[PATH_MAX];
    test_path_join(sub_child, sizeof(sub_child), sub_dir, "nested");
    test_mkdir_p(sub_child);
    assert(wsap_project_clipboard_copy(p, sub_dir));
    char *self_out = NULL;
    assert(!wsap_project_clipboard_paste(p, sub_dir, &self_out));
    assert(self_out == NULL);
    assert(!wsap_project_clipboard_paste(p, sub_child, &self_out));
    assert(self_out == NULL);

    assert(wsap_project_trash(p, dup));
    assert(!exists(dup));
    free(dup);

    char **files = NULL;
    size_t fcount = 0u;
    assert(wsap_project_list_files(p, false, 0u, &files, &fcount));
    bool saw_ign = false;
    for (size_t i = 0u; i < fcount; i++) {
        if (strstr(files[i], "skip.tmp")) {
            saw_ign = true;
        }
    }
    assert(!saw_ign);
    wsap_project_free_file_list(files, fcount);

    assert(wsap_project_delete_permanent(p, f_ign));
    assert(!exists(f_ign));

    assert(wsap_project_collapse_all(p));
    assert(wsap_project_entry_count(p) == 2u);
    assert(wsap_project_remove_root(p, 1u));
    assert(wsap_project_root_count(p) == 1u);
    assert(!wsap_project_open_with_system(missing));
    assert(!wsap_project_open_url(NULL) && !wsap_project_open_url("mailto:a"));
    assert(!wsap_project_open_url("-a Calculator") && !wsap_project_open_url("javascript:1"));
    assert(!wsap_project_reveal_in_file_manager(missing));

    wsap_project_destroy(p);
}

int main(void)
{
    char root[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "project");
    test_env_isolate(root);
    test_settings_roundtrip(root);
    test_project_tree_and_ops(root);
    test_temp_dir_remove(root);
    printf("project_test: PASS\n");
    return 0;
}
