#define _XOPEN_SOURCE 700
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "ui/workspace.h"
#include "../test_support.h"

#include <assert.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

static void sleep_ms(int ms)
{
    struct timespec req = {
        .tv_sec = ms / 1000,
        .tv_nsec = (long)(ms % 1000) * 1000000L,
    };
    nanosleep(&req, NULL);
}

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static bool snapshot_contains(const struct wsap_vtcore_snapshot *snap, const char *needle)
{
    if (!snap || !needle) return false;
    const struct wsap_vtcore_view *view = wsap_vtcore_snapshot_view(snap);
    if (!view || view->size.x <= 0 || view->size.y <= 0) return false;
    char *line = malloc((size_t)view->size.x + 1u);
    assert(line != NULL);
    bool found = false;
    for (int y = 0; y < view->size.y && !found; ++y) {
        const struct wsap_vtcore_cell *row = wsap_vtcore_snapshot_row(snap, y);
        assert(row != NULL);
        for (int x = 0; x < view->size.x; ++x) {
            uint32_t cp = row[x].text;
            line[x] = (cp == 0 || (cp & WSAP_VTCORE_TEXT_CLUSTER) || cp > 0x7Fu)
                          ? ' ' : (char)cp;
        }
        line[view->size.x] = '\0';
        if (strstr(line, needle)) found = true;
    }
    free(line);
    return found;
}

static bool wait_for_term_text(struct wsap_term *term, const char *needle, int timeout_ms)
{
    int64_t deadline = now_ms() + timeout_ms;
    while (now_ms() < deadline) {
        (void)wsap_term_pump(term);
        if (snapshot_contains(wsap_term_snapshot(term), needle)) return true;
        sleep_ms(10);
    }
    return false;
}

static void write_json_escaped(FILE *fp, const char *s)
{
    fputc('"', fp);
    for (const char *p = s; *p; ++p) {
        if (*p == '\\' || *p == '"') fputc('\\', fp);
        fputc(*p, fp);
    }
    fputc('"', fp);
}

int main(int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "--task-probe") == 0) {
        const char *env_val = getenv("WSAP_TASK_ENV");
        const char *slash = strrchr(argv[0], '/');
        const char *tail = argv[0];
        if (slash && slash > argv[0]) {
            const char *prev = slash - 1;
            while (prev > argv[0] && *prev != '/') --prev;
            tail = prev;
        }
        printf("ABS=%d\n", argv[0][0] == '/' ? 1 : 0);
        printf("TAIL=%s\n", tail);
        printf("ENV=%s\n", env_val ? env_val : "(unset)");
        printf("ARGC=%d\n", argc - 2);
        for (int i = 2; i < argc; ++i) {
            size_t len = strlen(argv[i]);
            printf("ARG%d_LEN=%zu\n", i - 2, len);
            if (len <= 64u) {
                printf("ARG%d=[%s](%zu)\n", i - 2, argv[i], len);
            } else {
                bool all_z = true;
                for (size_t j = 0u; j < len; ++j) {
                    if (argv[i][j] != 'z') {
                        all_z = false;
                        break;
                    }
                }
                printf("ARG%d_ALLZ=%d\n", i - 2, all_z ? 1 : 0);
            }
        }
        fflush(stdout);
        sleep_ms(100);
        return 0;
    }

    char root[PATH_MAX], proj[PATH_MAX], zed[PATH_MAX], tasks_path[PATH_MAX], exe[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "ui-tasks");
    test_env_isolate(root);
    assert(realpath(argv[0], exe) != NULL);

    test_path_join(proj, sizeof(proj), root, "proj");
    test_path_join(zed, sizeof(zed), proj, ".zed");
    test_mkdir_p(zed);

    char long_arg[601];
    memset(long_arg, 'z', sizeof(long_arg) - 1u);
    long_arg[sizeof(long_arg) - 1u] = '\0';

#ifdef _WIN32
    char scripts_dir[PATH_MAX], bat_path[PATH_MAX];
    test_path_join(scripts_dir, sizeof(scripts_dir), proj, "scripts");
    test_mkdir_p(scripts_dir);
    test_path_join(bat_path, sizeof(bat_path), scripts_dir, "probe.bat");
    test_write_string(bat_path,
                      "@echo off\r\n"
                      "echo BAT_ENV=%WSAP_TASK_ENV%\r\n"
                      "echo BAT_ARG1=%1\r\n");
#else
    char bin_dir[PATH_MAX], shim_dir[PATH_MAX], shim_link[PATH_MAX], path_bin[PATH_MAX];
    test_path_join(bin_dir, sizeof(bin_dir), proj, "custom-bin");
    test_path_join(shim_dir, sizeof(shim_dir), proj, "venv");
    test_mkdir_p(bin_dir);
    test_mkdir_p(shim_dir);
    test_path_join(shim_link, sizeof(shim_link), shim_dir, "probe-link");
    assert(symlink(exe, shim_link) == 0);
    test_path_join(path_bin, sizeof(path_bin), bin_dir, "custom-probe");
    assert(symlink(exe, path_bin) == 0);
#endif

    test_path_join(tasks_path, sizeof(tasks_path), zed, "tasks.json");
    FILE *fp = fopen(tasks_path, "wb");
    assert(fp != NULL);
    fputs("[\n", fp);
    /* Task 0: Direct launch with shell metacharacters, empty arg, >512B arg, and env. */
    fputs("  {\"label\":\"Direct\",\"command\":", fp);
    write_json_escaped(fp, exe);
    fputs(",\"args\":[\"--task-probe\",\"hello & $HOME $(x) 'q' \\\"dq\\\"\",\"\",", fp);
    write_json_escaped(fp, long_arg);
    fputs("],\"env\":{\"WSAP_TASK_ENV\":\"from-task\"}},\n", fp);

    /* Task 1: Invalid environment variable name containing '='. */
    fputs("  {\"label\":\"BadEnvEq\",\"command\":", fp);
    write_json_escaped(fp, exe);
    fputs(",\"env\":{\"BAD=KEY\":\"1\"}},\n", fp);

    /* Task 2: Empty environment variable name. */
    fputs("  {\"label\":\"BadEnvEmpty\",\"command\":", fp);
    write_json_escaped(fp, exe);
    fputs(",\"env\":{\"\":\"1\"}},\n", fp);

    /* Task 3: Missing executable. */
    fputs("  {\"label\":\"MissingProg\",\"command\":\"wsap-definitely-missing-prog-9999\"},\n", fp);

    /* Task 4: Missing working directory. */
    fputs("  {\"label\":\"MissingCwd\",\"command\":", fp);
    write_json_escaped(fp, exe);
    fputs(",\"cwd\":\"does-not-exist-dir\"},\n", fp);

#ifdef _WIN32
    /* Task 5: Relative forward-slashed .bat task with env and cmd metacharacters. */
    fputs("  {\"label\":\"WinBat\",\"command\":\"./scripts/probe.bat\","
          "\"args\":[\"a & %WSAP_TASK_ENV% !BANG!\"],"
          "\"env\":{\"WSAP_TASK_ENV\":\"win-bat\"}},\n", fp);

    /* Task 6: Bare cmd.exe builtin. */
    fputs("  {\"label\":\"WinBuiltin\",\"command\":\"echo\",\"args\":[\"BUILTIN_OK\"]},\n", fp);
#else
    /* Task 5: Relative symlink command resolved against project cwd preserves argv[0]. */
    fputs("  {\"label\":\"Symlink\",\"command\":\"./venv/probe-link\",\"args\":[\"--task-probe\"]},\n", fp);

    /* Task 6: Bare command resolved via relative PATH override in task env. */
    fputs("  {\"label\":\"PathOverride\",\"command\":\"custom-probe\",\"args\":[\"--task-probe\"],"
          "\"env\":{\"PATH\":\"./custom-bin\",\"WSAP_TASK_ENV\":\"via-path\"}},\n", fp);
#endif
    fputs("]\n", fp);
    assert(fclose(fp) == 0);

    wsap_ide ide;
    assert(wsap_ide_init(&ide, false));
    ide.settings.lsp_enabled = false;
    ide.settings.trust_all_worktrees = true;
    wsap_ide_build_ui(&ide);
    wsap_ide_open_folder(&ide, proj);

    /* Task 0: direct launch preserves args and forwards task env. */
    assert(wsap_ide_run_task(&ide, 0u));
    assert(wsap_tasks_last_index(&ide.tasks) == 0u);
    wsap_tab *tab0 = wsap_ide_active_tab(&ide);
    assert(tab0 && tab0->term && !tab0->term->last_command);
    assert(wait_for_term_text(tab0->term, "ENV=from-task", 6000));
    assert(wait_for_term_text(tab0->term, "ARGC=3", 6000));
    assert(wait_for_term_text(tab0->term, "ARG0=[hello & $HOME $(x) 'q' \"dq\"](27)", 6000));
    assert(wait_for_term_text(tab0->term, "ARG1=[](0)", 6000));
    assert(wait_for_term_text(tab0->term, "ARG2_LEN=600", 6000));
    assert(wait_for_term_text(tab0->term, "ARG2_ALLZ=1", 6000));

    /* Task 1: invalid env key with '=' reports the key name and leaves last_index untouched. */
    size_t tabs_before = ide.active_pane->tab_count;
    assert(!wsap_ide_run_task(&ide, 1u));
    assert(strstr(ide.toast_text, "Invalid task environment variable \"BAD=KEY\"") != NULL);
    assert(ide.active_pane->tab_count == tabs_before);
    assert(wsap_tasks_last_index(&ide.tasks) == 0u);

    /* Task 2: empty env key reports invalid variable name. */
    assert(!wsap_ide_run_task(&ide, 2u));
    assert(strcmp(ide.toast_text, "Invalid task environment variable name") == 0);
    assert(ide.active_pane->tab_count == tabs_before);

    /* Task 3: missing program reports not found. */
    assert(!wsap_ide_run_task(&ide, 3u));
    assert(strstr(ide.toast_text, "Task program \"wsap-definitely-missing-prog-9999\" not found") != NULL);
    assert(ide.active_pane->tab_count == tabs_before);

    /* Task 4: missing cwd fails cleanly without launching. */
    assert(!wsap_ide_run_task(&ide, 4u));
    assert(strcmp(ide.toast_text, "Could not start the task") == 0);
    assert(ide.active_pane->tab_count == tabs_before);

#ifdef _WIN32
    /* Task 5: relative .bat resolves with backslashes, passes env, and escapes metacharacters. */
    assert(wsap_ide_run_task(&ide, 5u));
    wsap_tab *tab5 = wsap_ide_active_tab(&ide);
    assert(tab5 && tab5->term);
    assert(wait_for_term_text(tab5->term, "BAT_ENV=win-bat", 6000));
    assert(wait_for_term_text(tab5->term, "BAT_ARG1=\"a & %WSAP_TASK_ENV% !BANG!\"", 6000));

    /* Task 6: bare cmd.exe builtin runs cleanly. */
    assert(wsap_ide_run_task(&ide, 6u));
    wsap_tab *tab6 = wsap_ide_active_tab(&ide);
    assert(tab6 && tab6->term);
    assert(wait_for_term_text(tab6->term, "BUILTIN_OK", 6000));
#else
    /* Task 5: symlink path is preserved in argv[0]. */
    assert(wsap_ide_run_task(&ide, 5u));
    wsap_tab *tab5 = wsap_ide_active_tab(&ide);
    assert(tab5 && tab5->term);
    assert(wait_for_term_text(tab5->term, "ABS=1", 6000));
    assert(wait_for_term_text(tab5->term, "TAIL=/venv/probe-link", 6000));

    /* Task 6: bare command resolved through relative PATH override in task env. */
    assert(wsap_ide_run_task(&ide, 6u));
    wsap_tab *tab6 = wsap_ide_active_tab(&ide);
    assert(tab6 && tab6->term);
    assert(wait_for_term_text(tab6->term, "ABS=1", 6000));
    assert(wait_for_term_text(tab6->term, "ENV=via-path", 6000));
    assert(wait_for_term_text(tab6->term, "TAIL=/custom-bin/custom-probe", 6000));
#endif

    wsap_ide_destroy(&ide);
    test_temp_dir_remove(root);
    puts("PASS: ui tasks");
    return 0;
}
