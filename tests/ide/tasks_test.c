#define _POSIX_C_SOURCE 200809L
#ifdef NDEBUG
#undef NDEBUG
#endif

#include "ide/tasks.h"

#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void ensure_dir(const char *path)
{
    if (mkdir(path, 0755) != 0 && errno != EEXIST) {
        perror("mkdir");
        abort();
    }
}

static void write_file(const char *path, const char *content)
{
    FILE *fp = fopen(path, "wb");
    assert(fp != NULL);
    size_t len = strlen(content);
    assert(fwrite(content, 1, len, fp) == len);
    assert(fclose(fp) == 0);
}

static void test_tasks(const char *dir)
{
    char zed_dir[PATH_MAX + 32];
    snprintf(zed_dir, sizeof(zed_dir), "%s/.zed", dir);
    ensure_dir(zed_dir);

    char tasks_path[PATH_MAX + 64];
    snprintf(tasks_path, sizeof(tasks_path), "%s/tasks.json", zed_dir);
    write_file(tasks_path,
               "[\n"
               "  // Build task with trailing comma\n"
               "  {\n"
               "    \"label\": \"Greet\",\n"
               "    \"command\": \"echo\",\n"
               "    \"args\": [\"hello world\", \"it's ok\",], \n"
               "    \"cwd\": \"/tmp\",\n"
               "    \"env\": { \"FOO\": \"BAR\" },\n"
               "  },\n"
               "]\n");

    wsap_task_list list;
    wsap_tasks_init(&list);
    assert(wsap_tasks_last_index(&list) == SIZE_MAX);
    assert(wsap_tasks_load_file(&list, tasks_path));
    assert(list.count == 1);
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

    unlink(tasks_path);
    rmdir(zed_dir);
}

static void test_toolchains(void)
{
    wsap_toolchain_registry reg;
    wsap_toolchains_init(&reg);
    size_t found = wsap_toolchains_detect(&reg);
    assert(found > 0);
    assert(wsap_toolchains_find(&reg, "cc") != NULL ||
           wsap_toolchains_find(&reg, "python3") != NULL);
    assert(wsap_toolchains_add(&reg, "my-cc", "/usr/bin/cc", "c"));
    const wsap_toolchain *custom = wsap_toolchains_find(&reg, "my-cc");
    assert(custom != NULL && custom->user_defined);
    assert(strcmp(custom->language, "c") == 0);
    wsap_toolchains_free(&reg);
}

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
    int rc = wsap_notebook_run_cell(&nb, 1, "python3");
    assert(rc == 0);
    assert(nb.cells[1].execution_count == 1);
    assert(strcmp(nb.cells[1].outputs_text, "42\n") == 0);

    char ipynb[PATH_MAX + 32];
    snprintf(ipynb, sizeof(ipynb), "%s/sample.ipynb", dir);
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
    unlink(ipynb);
}

int main(void)
{
    const char *base_root = "/mnt/HDD/GitHub/guistuff/.scratch";
    const char *scratch = "/mnt/HDD/GitHub/guistuff/.scratch/wsap-editor-tests";
    ensure_dir(base_root);
    ensure_dir(scratch);

    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s/tasks-XXXXXX", scratch);
    assert(mkdtemp(dir) != NULL);

    test_tasks(dir);
    test_toolchains();
    test_notebook(dir);

    rmdir(dir);
    printf("PASS: tasks tests\n");
    return 0;
}
