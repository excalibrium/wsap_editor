#define _POSIX_C_SOURCE 200809L
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "ide/tasks.h"
#include "platform/program.h"

#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
    wsap_notebook_free(&max_nb);
}

int main(void)
{
    char root[PATH_MAX];
    test_temp_dir_create(root, sizeof(root), "tasks");
    test_env_isolate(root);
    test_tasks(root);
    test_toolchains();
    test_notebook(root);
#ifdef _WIN32
    test_interrupt(root);
#endif
    test_temp_dir_remove(root);
    printf("PASS: tasks tests\n");
    return 0;
}
