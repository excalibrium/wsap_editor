#define _POSIX_C_SOURCE 200809L
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "ide/task/tasks.h"
#include "ide/task/launch.h"
#include "platform/program.h"

#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../test_support.h"

static void test_tasks(const char *dir)
{
    char zed_dir[PATH_MAX];
    char tasks_path[PATH_MAX];
    test_path_join(zed_dir, sizeof(zed_dir), dir, ".zed");
    test_mkdir_p(zed_dir);

    test_path_join(tasks_path, sizeof(tasks_path), zed_dir, "tasks.json");
    test_write_string(tasks_path,
                      "[\n"
                      "  // Build task with trailing comma\n"
                      "  {\n"
                      "    \"label\": \"Greet\",\n"
                      "    \"command\": \"echo\",\n"
                      "    \"args\": [\"hello world\", \"it's ok\",], \n"
                      "    \"cwd\": \"/work\",\n"
                      "    \"env\": { \"FOO\": \"BAR\" },\n"
                      "  },\n"
                      "]\n");

    wsap_task_list list;
    wsap_tasks_init(&list);
    assert(wsap_tasks_last_index(&list) == SIZE_MAX);
    assert(wsap_tasks_load_file(&list, tasks_path));
    assert(list.count == 1);
    assert(!list.items[0].report_problems);
    assert(strcmp(list.items[0].label, "Greet") == 0);
    assert(strcmp(list.items[0].command, "echo") == 0);
    assert(list.items[0].arg_count == 2);
    assert(strcmp(list.items[0].env[0].key, "FOO") == 0);
    assert(strcmp(list.items[0].env[0].value, "BAR") == 0);
    assert(wsap_tasks_set_last_index(&list, 0));
    assert(wsap_tasks_last_index(&list) == 0);
    assert(!wsap_tasks_set_last_index(&list, 5));

    char cmd[256];
    assert(wsap_tasks_build_cmdline(&list.items[0], cmd, sizeof(cmd)));
    assert(strcmp(cmd, "echo 'hello world' 'it'\\''s ok'") == 0);
    assert(!wsap_tasks_build_cmdline(&list.items[0], cmd, strlen(cmd)));
    assert(wsap_tasks_build_cmdline(&list.items[0], cmd, strlen(cmd) + 1));
    wsap_task bad_args = {.command = "echo", .args = NULL, .arg_count = 1};
    assert(wsap_tasks_build_cmdline(&bad_args, cmd, sizeof(cmd)) && !strcmp(cmd, "echo"));
    wsap_tasks_free(&list);

    wsap_tasks_init(&list);
    assert(wsap_tasks_load_root(&list, dir) && list.count == 1);
    assert(!wsap_tasks_load_root(&list, NULL));
    assert(wsap_tasks_load_workspace(&list, dir) && list.count == 2);
    wsap_tasks_free(&list);
}

static void test_toolchains(void)
{
    wsap_toolchain_registry reg;
    wsap_toolchains_init(&reg);
    size_t found = wsap_toolchains_detect(&reg);
    assert(found > 0);
    assert(wsap_toolchains_find(&reg, "cc") != NULL ||
           wsap_toolchains_find(&reg, WSAP_PYTHON_EXE) != NULL);
    assert(wsap_toolchains_add(&reg, "my-cc", "/usr/bin/cc", "c"));
    const wsap_toolchain *custom = wsap_toolchains_find(&reg, "my-cc");
    assert(custom != NULL && custom->user_defined);
    assert(strcmp(custom->language, "c") == 0);
    wsap_toolchains_free(&reg);
}

#ifdef _WIN32
struct interrupt_case {
    wsap_notebook *nb;
    const char *ready;
};

static DWORD WINAPI interrupt_cell(void *data)
{
    const struct interrupt_case *test = data;
    for (int i = 0; i < 500; ++i) {
        if (access(test->ready, F_OK) == 0)
            return wsap_notebook_kernel_interrupt(test->nb) ? 0 : 1;
        Sleep(10);
    }
    return 2;
}

static void test_interrupt(const char *dir)
{
    wsap_notebook nb;
    wsap_notebook_init(&nb);
    assert(!wsap_notebook_kernel_interrupt(&nb));
    assert(wsap_notebook_add_cell(&nb, WSAP_CELL_CODE, 0, "name = '世界'"));
    assert(wsap_notebook_run_cell(&nb, 0, NULL) == 0);
    char path[PATH_MAX], code[PATH_MAX + 256];
    test_path_join(path, sizeof(path), dir, "running");
    snprintf(code, sizeof(code),
             "import time\nlimit = time.monotonic() + 8\nopen(r'%s', 'w').close()\n"
             "while time.monotonic() < limit: time.sleep(0.01)\n", path);
    assert(wsap_notebook_set_cell_source(&nb, 0, code));
    struct interrupt_case test = { &nb, path };
    HANDLE thread = CreateThread(NULL, 0, interrupt_cell, &test, 0, NULL);
    assert(thread);
    int status = wsap_notebook_run_cell(&nb, 0, NULL);
    assert(WaitForSingleObject(thread, 6000) == WAIT_OBJECT_0);
    DWORD result;
    assert(GetExitCodeThread(thread, &result) && !result);
    CloseHandle(thread);
    assert(status == 130 && strstr(nb.cells[0].outputs_text, "KeyboardInterrupt"));
    assert(wsap_notebook_kernel_running(&nb));
    assert(wsap_notebook_set_cell_source(&nb, 0, "print(name)"));
    assert(wsap_notebook_run_cell(&nb, 0, NULL) == 0);
    assert(!strcmp(nb.cells[0].outputs_text, "世界\n"));
    wsap_notebook_free(&nb);
}
#endif

static void test_notebook(const char *dir)
{
    wsap_notebook nb;
    wsap_notebook_init(&nb);
    assert(!nb.command_mode);
    wsap_notebook_set_command_mode(&nb, true);
    assert(nb.command_mode);

    assert(wsap_notebook_add_cell(&nb, WSAP_CELL_MARKDOWN, 0, "# Title\n"));
    assert(wsap_notebook_add_cell(&nb, WSAP_CELL_CODE, 1, "print(6 * 7)\n"));
    assert(wsap_notebook_add_cell(&nb, WSAP_CELL_CODE, 2, "print('drop')\n"));
    assert(nb.cell_count == 3);

    assert(wsap_notebook_move_cell_up(&nb, 1));
    assert(nb.cells[0].kind == WSAP_CELL_CODE);
    assert(wsap_notebook_move_cell_down(&nb, 0));
    assert(nb.cells[1].kind == WSAP_CELL_CODE);
    assert(!wsap_notebook_move_cell_down(&nb, SIZE_MAX));
    assert(!wsap_notebook_move_cell_down(&nb, nb.cell_count - 1));
    assert(wsap_notebook_delete_cell(&nb, 2));
    assert(nb.cell_count == 2);

    assert(wsap_notebook_set_cell_source(&nb, 1, "print(6 * 7)\n"));
    int rc = wsap_notebook_run_cell(&nb, 1, WSAP_PYTHON_EXE);
    assert(rc == 0);
    assert(nb.cells[1].execution_count == 1);
    assert(strcmp(nb.cells[1].outputs_text, "42\n") == 0);

    char ipynb[PATH_MAX];
    test_path_join(ipynb, sizeof(ipynb), dir, "sample.ipynb");
    assert(wsap_notebook_save(&nb, ipynb));
    wsap_notebook_free(&nb);

    wsap_notebook loaded;
    wsap_notebook_init(&loaded);
    assert(wsap_notebook_load(&loaded, ipynb));
    assert(loaded.cell_count == 2);
    assert(loaded.cells[0].kind == WSAP_CELL_MARKDOWN);
    assert(strcmp(loaded.cells[0].source, "# Title\n") == 0);
    assert(loaded.cells[1].kind == WSAP_CELL_CODE);
    assert(loaded.cells[1].execution_count == 1);
    assert(strcmp(loaded.cells[1].outputs_text, "42\n") == 0);

    wsap_notebook_clear_outputs(&loaded);
    assert(loaded.cells[1].execution_count == -1);
    assert(strcmp(loaded.cells[1].outputs_text, "") == 0);
    wsap_notebook_free(&loaded);

    /* INT_MAX and > INT64_MAX execution_count values must clamp without wrapping or overflow. */
    char max_ipynb[PATH_MAX];
    test_path_join(max_ipynb, sizeof(max_ipynb), dir, "max_exec.ipynb");
    test_write_string(max_ipynb,
        "{\"nbformat\":4,\"nbformat_minor\":5,\"cells\":[{"
        "\"cell_type\":\"code\",\"execution_count\":2147483647,"
        "\"source\":[\"print(1)\\n\"],\"outputs\":[]},{"
        "\"cell_type\":\"code\",\"execution_count\":18446744073709551615,"
        "\"source\":[\"print(2)\\n\"],\"outputs\":[]}]}");
    wsap_notebook max_nb;
    wsap_notebook_init(&max_nb);
    assert(wsap_notebook_load(&max_nb, max_ipynb));
    assert(max_nb.cell_count == 2);
    assert(max_nb.cells[0].execution_count == INT_MAX);
    assert(max_nb.cells[1].execution_count == INT_MAX);
    assert(max_nb.next_exec_count == INT_MAX);
    assert(wsap_notebook_run_cell(&max_nb, 0, WSAP_PYTHON_EXE) == 0);
    assert(max_nb.next_exec_count == INT_MAX);
    assert(wsap_notebook_kernel_running(&max_nb));
    assert(wsap_notebook_kernel_restart(&max_nb));
    assert(wsap_notebook_kernel_running(&max_nb));
    wsap_notebook_free(&max_nb);

    /* Load execute_result, display_data, and error outputs; run a one-shot shell cell. */
    char out_ipynb[PATH_MAX];
    test_path_join(out_ipynb, sizeof(out_ipynb), dir, "outputs.ipynb");
    test_write_string(out_ipynb,
        "{\"nbformat\":4,\"nbformat_minor\":5,\"metadata\":{\"kernelspec\":{\"name\":\"sh\"},"
        "\"language_info\":{\"name\":\"sh\"}},\"cells\":[{\"cell_type\":\"code\","
        "\"execution_count\":2,\"source\":\"echo hi\\n\",\"outputs\":["
        "{\"output_type\":\"execute_result\",\"data\":{\"text/plain\":[\"res\\n\"]}},"
        "{\"output_type\":\"display_data\",\"data\":{\"text/plain\":\"disp\\n\"}},"
        "{\"output_type\":\"error\",\"ename\":\"Boom\",\"evalue\":\"bad\"}]}]}");
    wsap_notebook sh_nb;
    wsap_notebook_init(&sh_nb);
    assert(wsap_notebook_load(&sh_nb, out_ipynb));
    assert(sh_nb.cell_count == 1 && !strcmp(sh_nb.language, "sh"));
    assert(!strcmp(sh_nb.cells[0].outputs_text, "res\ndisp\nBoom: bad\n"));
#ifndef _WIN32
    assert(wsap_notebook_run_cell(&sh_nb, 0, NULL) == 0);
    assert(!strcmp(sh_nb.cells[0].outputs_text, "hi\n"));
#endif
    wsap_notebook_free(&sh_nb);
}

struct win_probe_ctx {
    const char *const *files;
    size_t count;
};

static bool win_probe_has_file(const char *path, void *ud)
{
    const struct win_probe_ctx *ctx = ud;
    for (size_t i = 0u; i < ctx->count; ++i) {
        if (strcasecmp(path, ctx->files[i]) == 0) return true;
    }
    return false;
}

static void test_task_env_and_argv(void)
{
    wsap_task empty = { .command = "echo" };
    char **env = (char **)0x1;
    const char *bad_key = "sentinel";
    assert(wsap_task_build_env(&empty, &env, &bad_key) == WSAP_TASK_ENV_OK);
    assert(env == NULL && bad_key == NULL);

    wsap_task_env good_pairs[] = {
        { "FOO", "1" },
        { "EMPTY", "" },
        { "Path", "/first" },
        { "PATH", "/second" },
        { "PATH_EXTRA", "/ignored" },
    };
    wsap_task good = {
        .command = "echo",
        .env = good_pairs,
        .env_count = sizeof(good_pairs) / sizeof(good_pairs[0]),
    };
    assert(wsap_task_build_env(&good, &env, &bad_key) == WSAP_TASK_ENV_OK);
    assert(env != NULL && bad_key == NULL);
    assert(strcmp(env[0], "FOO=1") == 0);
    assert(strcmp(env[1], "EMPTY=") == 0);
    assert(env[5] == NULL);
    assert(strcmp(wsap_task_env_value(env, "FOO", false), "1") == 0);
    assert(strcmp(wsap_task_env_value(env, "EMPTY", false), "") == 0);
    assert(strcmp(wsap_task_env_value(env, "PATH", false), "/second") == 0);
    assert(strcmp(wsap_task_env_value(env, "path", true), "/second") == 0);
    assert(wsap_task_env_value(env, "path", false) == NULL);
    assert(wsap_task_env_value(env, "MISSING", true) == NULL);
    wsap_task_free_env(env);

    wsap_task_env bad_eq[] = { { "OK", "1" }, { "BAD=NAME", "2" } };
    wsap_task invalid = { .command = "echo", .env = bad_eq, .env_count = 2u };
    assert(wsap_task_build_env(&invalid, &env, &bad_key) == WSAP_TASK_ENV_INVALID);
    assert(env == NULL && bad_key != NULL && strcmp(bad_key, "BAD=NAME") == 0);

    wsap_task_env bad_empty[] = { { "", "val" } };
    invalid.env = bad_empty;
    invalid.env_count = 1u;
    assert(wsap_task_build_env(&invalid, &env, &bad_key) == WSAP_TASK_ENV_INVALID);
    assert(env == NULL && bad_key == NULL);

    wsap_task_env bad_val[] = { { "NO_VAL", NULL } };
    invalid.env = bad_val;
    assert(wsap_task_build_env(&invalid, &env, &bad_key) == WSAP_TASK_ENV_INVALID);
    assert(env == NULL && bad_key != NULL && strcmp(bad_key, "NO_VAL") == 0);

    wsap_task null_env = { .command = "echo", .env = NULL, .env_count = 1u };
    assert(wsap_task_build_env(&null_env, &env, &bad_key) == WSAP_TASK_ENV_INVALID);
    assert(env == NULL && bad_key == NULL);

    char *args[] = { "one", "", NULL, "two" };
    wsap_task with_args = { .command = "tool", .args = args, .arg_count = 4u };
    const char **argv = wsap_task_build_argv(&with_args, "/bin/tool");
    assert(argv != NULL);
    assert(strcmp(argv[0], "/bin/tool") == 0);
    assert(strcmp(argv[1], "one") == 0);
    assert(strcmp(argv[2], "") == 0);
    assert(strcmp(argv[3], "two") == 0);
    assert(argv[4] == NULL);
    free(argv);

    assert(!wsap_task_command_valid(NULL));
    assert(!wsap_task_command_valid(""));
    assert(wsap_task_command_valid("echo"));
}

static void test_win_task_resolution_and_escaping(void)
{
    assert(wsap_task_win_ext_kind("C:\\app\\tool.exe") == WSAP_TASK_WIN_DIRECT);
    assert(wsap_task_win_ext_kind("C:\\app\\TOOL.COM") == WSAP_TASK_WIN_DIRECT);
    assert(wsap_task_win_ext_kind("C:\\app\\npm.cmd") == WSAP_TASK_WIN_SHELL);
    assert(wsap_task_win_ext_kind("C:\\app\\build.BAT") == WSAP_TASK_WIN_SHELL);
    assert(wsap_task_win_ext_kind("C:\\app\\script.ps1") == WSAP_TASK_WIN_NONE);
    assert(wsap_task_win_ext_kind("npm") == WSAP_TASK_WIN_NONE);

    assert(wsap_task_win_is_cmd_builtin("echo"));
    assert(wsap_task_win_is_cmd_builtin("DIR"));
    assert(!wsap_task_win_is_cmd_builtin("echo.exe"));
    assert(!wsap_task_win_is_cmd_builtin(".\\echo"));
    assert(!wsap_task_win_is_cmd_builtin("C:\\bin\\echo"));
    assert(!wsap_task_win_is_cmd_builtin("cmd"));

    assert(wsap_task_win_is_explicit_path("C:\\a\\b.exe"));
    assert(wsap_task_win_is_explicit_path("C:/a/b.cmd"));
    assert(wsap_task_win_is_explicit_path("C:tool.exe"));
    assert(wsap_task_win_is_explicit_path("\\\\server\\share\\tool.exe"));
    assert(wsap_task_win_is_explicit_path("\\tools\\run.cmd"));
    assert(wsap_task_win_is_explicit_path(".\\build.bat"));
    assert(!wsap_task_win_is_explicit_path("python"));
    assert(!wsap_task_win_is_explicit_path("my.tool"));

    static const char *const files[] = {
        "C:\\Tools\\echo.exe",
        "C:\\Tools\\order.com",
        "C:\\Tools\\order.exe",
        "C:\\Tools\\order.bat",
        "C:\\Tools\\order.cmd",
        "C:\\Program Files\\Nodejs\\npm",
        "C:\\Program Files\\Nodejs\\npm.cmd",
        "C:\\Users\\me\\proj.exe",
        "C:\\Users\\me\\proj\\scripts\\build.bat",
        "C:\\Users\\me\\proj\\bin\\local.exe",
        "C:\\Users\\me\\proj\\drive_rel.exe",
        "D:\\root_tools\\run.cmd",
        "\\\\server\\share\\remote.cmd",
    };
    struct win_probe_ctx ctx = { files, sizeof(files) / sizeof(files[0]) };
    const char *path_env = "\"C:\\Tools\";;\"C:\\Program Files\\Nodejs\\\";bin";
    char *program = NULL;
    wsap_task_win_kind kind = WSAP_TASK_WIN_NONE;
    bool builtin = false;

    /* Builtins take precedence over PATH, while explicit extension bypasses builtin. */
    assert(wsap_task_win_resolve_with_probe("ECHO", "C:/Users/me/proj", path_env, NULL,
                                            win_probe_has_file, NULL, &ctx,
                                            &program, &kind, &builtin));
    assert(strcmp(program, "ECHO") == 0 && kind == WSAP_TASK_WIN_SHELL && builtin);
    free(program);

    assert(wsap_task_win_resolve_with_probe("echo.exe", "C:/Users/me/proj", path_env, NULL,
                                            win_probe_has_file, NULL, &ctx,
                                            &program, &kind, &builtin));
    assert(strcmp(program, "C:\\Tools\\echo.exe") == 0 &&
           kind == WSAP_TASK_WIN_DIRECT && !builtin);
    free(program);

    /* Default PATHEXT order is .COM;.EXE;.BAT;.CMD; custom PATHEXT overrides it. */
    assert(wsap_task_win_resolve_with_probe("order", "C:/Users/me/proj", path_env, NULL,
                                            win_probe_has_file, NULL, &ctx,
                                            &program, &kind, &builtin));
    assert(strcmp(program, "C:\\Tools\\order.com") == 0 && kind == WSAP_TASK_WIN_DIRECT);
    free(program);

    assert(wsap_task_win_resolve_with_probe("order", "C:/Users/me/proj", path_env,
                                            ".CMD;.EXE", win_probe_has_file, NULL, &ctx,
                                            &program, &kind, &builtin));
    assert(strcmp(program, "C:\\Tools\\order.cmd") == 0 && kind == WSAP_TASK_WIN_SHELL);
    free(program);

    /* Extensionless Unix shim in quoted PATH is skipped in favor of npm.cmd. */
    assert(wsap_task_win_resolve_with_probe("npm", "C:/Users/me/proj", path_env, NULL,
                                            win_probe_has_file, NULL, &ctx,
                                            &program, &kind, &builtin));
    assert(strcmp(program, "C:\\Program Files\\Nodejs\\npm.cmd") == 0 &&
           kind == WSAP_TASK_WIN_SHELL && !builtin);
    free(program);

    /* Relative explicit path against forward-slashed cwd normalizes to backslashes. */
    assert(wsap_task_win_resolve_with_probe("./scripts/build", "C:/Users/me/proj",
                                            path_env, NULL, win_probe_has_file, NULL, &ctx,
                                            &program, &kind, &builtin));
    assert(strcmp(program, "C:\\Users\\me\\proj\\scripts\\build.bat") == 0 &&
           kind == WSAP_TASK_WIN_SHELL && !builtin);
    free(program);

    /* Relative PATH entry resolves against cwd. */
    assert(wsap_task_win_resolve_with_probe("local", "C:/Users/me/proj", path_env, NULL,
                                            win_probe_has_file, NULL, &ctx,
                                            &program, &kind, &builtin));
    assert(strcmp(program, "C:\\Users\\me\\proj\\bin\\local.exe") == 0 &&
           kind == WSAP_TASK_WIN_DIRECT && !builtin);
    free(program);

    /* Drive-relative, root-relative, and UNC explicit paths resolve cleanly. */
    assert(wsap_task_win_resolve_with_probe("C:drive_rel", "C:/Users/me/proj", path_env,
                                            NULL, win_probe_has_file, NULL, &ctx,
                                            &program, &kind, &builtin));
    assert(strcmp(program, "C:\\Users\\me\\proj\\drive_rel.exe") == 0);
    free(program);

    assert(wsap_task_win_resolve_with_probe("\\root_tools\\run", "D:/work", path_env,
                                            NULL, win_probe_has_file, NULL, &ctx,
                                            &program, &kind, &builtin));
    assert(strcmp(program, "D:\\root_tools\\run.cmd") == 0 && kind == WSAP_TASK_WIN_SHELL);
    free(program);

    assert(wsap_task_win_resolve_with_probe("//server/share/remote", "C:/Users/me/proj",
                                            path_env, NULL, win_probe_has_file, NULL, &ctx,
                                            &program, &kind, &builtin));
    assert(strcmp(program, "\\\\server\\share\\remote.cmd") == 0 &&
           kind == WSAP_TASK_WIN_SHELL);
    free(program);

    /* Trailing separators, bare drive prefixes, and dot leaves are rejected. */
    assert(!wsap_task_win_resolve_with_probe("C:\\Tools\\", "C:/Users/me/proj", path_env,
                                             NULL, win_probe_has_file, NULL, &ctx,
                                             &program, &kind, &builtin));
    assert(!wsap_task_win_resolve_with_probe("C:", "C:/Users/me/proj", path_env,
                                             NULL, win_probe_has_file, NULL, &ctx,
                                             &program, &kind, &builtin));
    assert(!wsap_task_win_resolve_with_probe("C:.", "C:/Users/me/proj", path_env,
                                             NULL, win_probe_has_file, NULL, &ctx,
                                             &program, &kind, &builtin));
    assert(!wsap_task_win_resolve_with_probe("./.", "C:/Users/me/proj", path_env,
                                             NULL, win_probe_has_file, NULL, &ctx,
                                             &program, &kind, &builtin));
    assert(!wsap_task_win_resolve_with_probe("scripts/..", "C:/Users/me/proj", path_env,
                                             NULL, win_probe_has_file, NULL, &ctx,
                                             &program, &kind, &builtin));

    /* cmd.exe escaping: builtins stay unquoted; batch paths are always quoted. */
    char *cmd_args[] = {
        "plain",
        "",
        "hello & %PATH% !VAR!",
        "a\"b",
        "a\\\"b",
        "dir\\",
        "%%",
    };
    wsap_task t = { .command = "ignored", .args = cmd_args, .arg_count = 7u };
    char *line = wsap_task_win_build_cmd_line("C:\\proj\\scripts\\build.bat", false, &t, 1024u);
    assert(line != NULL);
    assert(strcmp(line,
                  "\"C:\\proj\\scripts\\build.bat\" plain \"\" "
                  "\"hello & %%cd:~,%PATH%%cd:~,% !VAR!\" "
                  "\"a\"\"b\" \"a\\\\\"\"b\" \"dir\\\\\" "
                  "\"%%cd:~,%%%cd:~,%\"") == 0);
    free(line);

    char *echo_args[] = { "hello" };
    wsap_task bt = { .command = "echo", .args = echo_args, .arg_count = 1u };
    line = wsap_task_win_build_cmd_line("echo", true, &bt, 1024u);
    assert(line != NULL && strcmp(line, "echo hello") == 0);
    free(line);

    /* Batch paths starting with '@' or ':' are quoted so cmd.exe does not parse operators. */
    wsap_task no_args = { .command = "ignored" };
    line = wsap_task_win_build_cmd_line("@build.bat", false, &no_args, 1024u);
    assert(line != NULL && strcmp(line, "\"@build.bat\"") == 0);
    free(line);

    /* CR, LF, and invalid UTF-8 are rejected. */
    char *cr_args[] = { "a\rb" };
    wsap_task bad = { .command = "echo", .args = cr_args, .arg_count = 1u };
    assert(wsap_task_win_build_cmd_line("echo", true, &bad, 1024u) == NULL);
    char *lf_args[] = { "a\nb" };
    bad.args = lf_args;
    assert(wsap_task_win_build_cmd_line("echo", true, &bad, 1024u) == NULL);
    char *bad_utf8[] = { "\xFF\xFE" };
    bad.args = bad_utf8;
    assert(wsap_task_win_build_cmd_line("echo", true, &bad, 1024u) == NULL);

    /* Exact UTF-16 code-unit limit: BMP chars (3 UTF-8 bytes) count as 1 unit,
     * supplementary emoji (4 UTF-8 bytes) count as 2 units. */
    char cjk[301];
    for (size_t i = 0u; i < 100u; ++i) memcpy(cjk + i * 3u, "\xE4\xB8\x96", 3u);
    cjk[300] = '\0';
    char *cjk_args[] = { cjk };
    wsap_task u16 = { .command = "echo", .args = cjk_args, .arg_count = 1u };
    /* "echo " (5) + '"' (1) + 100 BMP chars (100) + '"' (1) = 107 UTF-16 units (307 UTF-8 bytes). */
    line = wsap_task_win_build_cmd_line("echo", true, &u16, 107u);
    assert(line != NULL);
    free(line);
    assert(wsap_task_win_build_cmd_line("echo", true, &u16, 106u) == NULL);

    char *emoji_args[] = { "\xF0\x9F\x98\x80" };
    u16.args = emoji_args;
    /* "echo " (5) + '"' (1) + U+1F600 (2 UTF-16 units) + '"' (1) = 9 UTF-16 units. */
    line = wsap_task_win_build_cmd_line("echo", true, &u16, 9u);
    assert(line != NULL);
    free(line);
    assert(wsap_task_win_build_cmd_line("echo", true, &u16, 8u) == NULL);
}

#ifndef _WIN32
static void make_exec_script(const char *path)
{
    test_write_string(path, "#!/bin/sh\necho ok\n");
    assert(chmod(path, 0755) == 0);
}

static void test_posix_task_resolution(const char *dir)
{
    char proj[PATH_MAX], bin[PATH_MAX], target[PATH_MAX], shim[PATH_MAX];
    char nonexec[PATH_MAX], subdir[PATH_MAX], rel_tool[PATH_MAX], broken[PATH_MAX];
    test_path_join(proj, sizeof(proj), dir, "task-proj");
    test_path_join(bin, sizeof(bin), proj, "bin");
    test_path_join(subdir, sizeof(subdir), bin, "same_name");
    test_mkdir_p(subdir);

    test_path_join(target, sizeof(target), bin, "real-tool");
    make_exec_script(target);
    test_path_join(shim, sizeof(shim), proj, "shim-tool");
    assert(symlink(target, shim) == 0);
    test_path_join(broken, sizeof(broken), proj, "broken-tool");
    assert(symlink("/nonexistent/wsap_target", broken) == 0);

    test_path_join(nonexec, sizeof(nonexec), bin, "noexec");
    test_write_string(nonexec, "#!/bin/sh\necho no\n");
    assert(chmod(nonexec, 0644) == 0);

    test_path_join(rel_tool, sizeof(rel_tool), proj, "cwd-tool");
    make_exec_script(rel_tool);

    char *program = NULL;
    bool shell = false;
    bool builtin = false;

    /* Relative explicit path resolves against cwd and preserves symlinks. */
    assert(wsap_task_resolve_program("./shim-tool", proj, NULL, &program, &shell, &builtin));
    assert(strcmp(program, shim) == 0 && !shell && !builtin);
    free(program);

    /* Relative PATH entry resolves against cwd, not the process working directory. */
    char *rel_path_env[] = { "PATH=./bin", NULL };
    assert(wsap_task_resolve_program("real-tool", proj, rel_path_env,
                                     &program, &shell, &builtin));
    assert(strcmp(program, target) == 0 && !shell && !builtin);
    free(program);

    /* Empty leading and trailing PATH segments resolve against cwd on POSIX. */
    char *lead_empty_env[] = { "PATH=:/nonexistent", NULL };
    assert(wsap_task_resolve_program("cwd-tool", proj, lead_empty_env,
                                     &program, &shell, &builtin));
    assert(strcmp(program, rel_tool) == 0);
    free(program);

    char *trail_empty_env[] = { "PATH=/nonexistent:", NULL };
    assert(wsap_task_resolve_program("cwd-tool", proj, trail_empty_env,
                                     &program, &shell, &builtin));
    assert(strcmp(program, rel_tool) == 0);
    free(program);

    /* Empty PATH="" override blocks PATH lookup instead of inheriting getenv("PATH"). */
    char *empty_path_env[] = { "PATH=", NULL };
    assert(!wsap_task_resolve_program("sh", proj, empty_path_env,
                                      &program, &shell, &builtin));

    /* Directories, non-executable files, and broken symlinks are rejected. */
    assert(!wsap_task_resolve_program("same_name", proj, rel_path_env,
                                      &program, &shell, &builtin));
    assert(!wsap_task_resolve_program("noexec", proj, rel_path_env,
                                      &program, &shell, &builtin));
    assert(!wsap_task_resolve_program("./broken-tool", proj, NULL,
                                      &program, &shell, &builtin));
}
#endif

int main(void)
{
    char root[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "tasks");
    test_env_isolate(root);
    test_tasks(root);
    test_task_env_and_argv();
    test_win_task_resolution_and_escaping();
#ifndef _WIN32
    test_posix_task_resolution(root);
#endif
    test_toolchains();
    test_notebook(root);
#ifdef _WIN32
    test_interrupt(root);
#endif
    test_temp_dir_remove(root);
    printf("PASS: tasks tests\n");
    return 0;
}
