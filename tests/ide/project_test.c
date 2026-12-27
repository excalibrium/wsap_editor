#define _POSIX_C_SOURCE 200809L

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "ide/project.h"
#include "ide/settings.h"

#define SCRATCH_ROOT "/mnt/HDD/GitHub/guistuff/.scratch/wsap-editor-tests/project"

static void mkdir_p(const char *path)
{
    char buf[1024];
    snprintf(buf, sizeof(buf), "%s", path);
    for (char *p = buf + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            (void)mkdir(buf, 0755);
            *p = '/';
        }
    }
    (void)mkdir(buf, 0755);
}

static bool exists(const char *path)
{
    struct stat st;
    return lstat(path, &st) == 0;
}

static void isolate_env(void)
{
    mkdir_p(SCRATCH_ROOT "/config");
    mkdir_p(SCRATCH_ROOT "/data");
    mkdir_p(SCRATCH_ROOT "/cache");
    mkdir_p(SCRATCH_ROOT "/home");
    assert(setenv("XDG_CONFIG_HOME", SCRATCH_ROOT "/config", 1) == 0);
    assert(setenv("XDG_DATA_HOME", SCRATCH_ROOT "/data", 1) == 0);
    assert(setenv("XDG_CACHE_HOME", SCRATCH_ROOT "/cache", 1) == 0);
    assert(setenv("HOME", SCRATCH_ROOT "/home", 1) == 0);
}

static void test_settings_roundtrip(void)
{
    wsap_settings s;
    wsap_settings_init_defaults(&s);
    assert(s.dark_mode);
    assert(s.tab_size == 4u);
    wsap_settings_zoom_buffer(&s, 2.0f);
    assert(s.buffer_font_size == 16.0f);
    wsap_settings_zoom_buffer(&s, 0.0f);
    assert(s.buffer_font_size == 14.0f);
    wsap_settings_toggle_mode(&s);
    assert(!s.dark_mode);
    assert(wsap_settings_add_recent_project(&s, "/work/a"));
    assert(wsap_settings_add_recent_project(&s, "/work/b"));
    assert(wsap_settings_add_recent_project(&s, "/work/a"));
    assert(s.recent_project_count == 2u && strcmp(s.recent_projects[0], "/work/a") == 0);
    assert(wsap_settings_add_trusted_path(&s, "/work/a"));
    assert(wsap_settings_is_path_trusted(&s, "/work/a/sub"));
    assert(!wsap_settings_is_path_trusted(&s, "/work/ab"));

    char *cfg = wsap_settings_config_path();
    assert(cfg && strstr(cfg, SCRATCH_ROOT "/config/wsap_editor/settings.json") != NULL);
    assert(wsap_settings_save(&s));

    wsap_settings s2;
    wsap_settings_init_defaults(&s2);
    assert(wsap_settings_load(&s2));
    assert(!s2.dark_mode);
    assert(s2.recent_project_count == 2u);
    assert(wsap_settings_is_path_trusted(&s2, "/work/a"));

    wsap_settings_clear(&s);
    wsap_settings_clear(&s2);
    free(cfg);
}

static void test_project_tree_and_ops(void)
{
    const char *root_dir = SCRATCH_ROOT "/ws";
    const char *root2_dir = SCRATCH_ROOT "/ws2";
    /* Remove leftover scratch workspace from earlier runs so repeated meson tests stay idempotent. */
    wsap_project *cleanup = wsap_project_create();
    if (cleanup) {
        wsap_project_delete_permanent(cleanup, root_dir);
        wsap_project_delete_permanent(cleanup, root2_dir);
        wsap_project_destroy(cleanup);
    }
    mkdir_p(SCRATCH_ROOT "/ws/sub");
    mkdir_p(SCRATCH_ROOT "/ws/.git");
    mkdir_p(SCRATCH_ROOT "/ws2");

    FILE *gi = fopen(SCRATCH_ROOT "/ws/.gitignore", "wb");
    assert(gi != NULL);
    fputs("*.tmp\n", gi);
    fclose(gi);

    wsap_project *p = wsap_project_create();
    assert(p != NULL);
    assert(wsap_project_add_root(p, root_dir));
    assert(wsap_project_add_root(p, root2_dir));
    assert(wsap_project_root_count(p) == 2u);

    const char *f1 = SCRATCH_ROOT "/ws/alpha.txt";
    const char *f2 = SCRATCH_ROOT "/ws/beta.txt";
    const char *f_ign = SCRATCH_ROOT "/ws/skip.tmp";
    const char *f_ren = SCRATCH_ROOT "/ws/alpha_renamed.txt";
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
    assert(wsap_project_clipboard_paste(p, SCRATCH_ROOT "/ws/sub", &moved));
    assert(moved && exists(moved) && !exists(dup));
    assert(wsap_project_undo(p));
    assert(exists(dup) && !exists(moved));
    free(moved);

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
    assert(!wsap_project_open_with_system(SCRATCH_ROOT "/ws/does_not_exist"));
    assert(!wsap_project_reveal_in_file_manager(SCRATCH_ROOT "/ws/does_not_exist"));

    wsap_project_destroy(p);
}

int main(void)
{
    isolate_env();
    test_settings_roundtrip();
    test_project_tree_and_ops();
    printf("project_test: PASS\n");
    return 0;
}
