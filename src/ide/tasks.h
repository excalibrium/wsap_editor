#ifndef WSAP_IDE_TASKS_H
#define WSAP_IDE_TASKS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Environment variable override attached to one task definition. */
typedef struct wsap_task_env {
    char *key;
    char *value;
} wsap_task_env;

/* Single runnable task definition loaded from tasks.json. */
typedef struct wsap_task {
    char *label;
    char *command;
    char **args;
    size_t arg_count;
    char *cwd;
    wsap_task_env *env;
    size_t env_count;
    bool report_problems; /* Parse file, line and column records when the user runs this task. */
} wsap_task;

/* Collection of loaded tasks and the index of the most recently run task. */
typedef struct wsap_task_list {
    wsap_task *items;
    size_t count;
    size_t cap;
    size_t last_index;
} wsap_task_list;

/* Detected or user-registered language toolchain entry. */
typedef struct wsap_toolchain {
    char *name;
    char *path;
    char *language;
    bool user_defined;
} wsap_toolchain;

/* Registry of installed and custom toolchains. */
typedef struct wsap_toolchain_registry {
    wsap_toolchain *items;
    size_t count;
    size_t cap;
} wsap_toolchain_registry;

/* Cell content kind in a Jupyter nbformat v4 notebook. */
typedef enum wsap_cell_kind {
    WSAP_CELL_CODE = 0,
    WSAP_CELL_MARKDOWN,
} wsap_cell_kind;

/* One cell inside a Jupyter notebook model. */
typedef struct wsap_notebook_cell {
    wsap_cell_kind kind;
    char *source;
    char *outputs_text;
    int execution_count;
} wsap_notebook_cell;

/* Opaque handle for a persistent notebook kernel subprocess. */
typedef struct wsap_notebook_kernel wsap_notebook_kernel;

/* In-memory Jupyter nbformat v4 notebook model. */
typedef struct wsap_notebook {
    wsap_notebook_cell *cells;
    size_t cell_count;
    size_t cell_cap;
    size_t active_cell;
    bool command_mode;
    int nbformat;
    int nbformat_minor;
    int next_exec_count;
    char *kernel_name;
    char *language;
    wsap_notebook_kernel *kernel;
} wsap_notebook;

/* Initializes an empty task list with last_index set to SIZE_MAX. */
void wsap_tasks_init(wsap_task_list *list);

/* Releases all memory owned by list and resets it to empty. */
void wsap_tasks_free(wsap_task_list *list);

/* Parses tasks.json from path (accepting JSON comments and trailing commas)
 * and appends parsed tasks to list. Returns true on success. */
bool wsap_tasks_load_file(wsap_task_list *list, const char *path);

/* Appends .zed/tasks.json from a trusted root. Resolves relative working
 * directories against the root. Returns false if the file cannot be loaded. */
bool wsap_tasks_load_root(wsap_task_list *list, const char *root);

/* Loads tasks from <workspace_root>/.zed/tasks.json and
 * $XDG_CONFIG_HOME/wsap_editor/tasks.json (falling back to
 * $HOME/.config/wsap_editor/tasks.json). Pass NULL for user tasks only.
 * Returns true if at least one file loaded without parse errors. */
bool wsap_tasks_load_workspace(wsap_task_list *list,
                               const char *workspace_root);

/* Returns the index of the most recently recorded task run, or SIZE_MAX when
 * no task has been recorded. */
size_t wsap_tasks_last_index(const wsap_task_list *list);

/* Records index as the last executed task when index is smaller than
 * list->count. Returns true on success. */
bool wsap_tasks_set_last_index(wsap_task_list *list, size_t index);

/* Formats task's command and arguments into a POSIX shell-quoted command line
 * inside buf (capacity cap bytes). Returns true when the formatted line fits in
 * buf without truncation. */
bool wsap_tasks_build_cmdline(const wsap_task *task, char *buf, size_t cap);

/* Initializes an empty toolchain registry. */
void wsap_toolchains_init(wsap_toolchain_registry *reg);

/* Releases all memory owned by reg and resets it to empty. */
void wsap_toolchains_free(wsap_toolchain_registry *reg);

/* Probes PATH for default toolchains (python3, cc, clang, rustc, cargo, go,
 * node, lua, zig) and appends any executable found to reg. Returns the number
 * of toolchains added. */
size_t wsap_toolchains_detect(wsap_toolchain_registry *reg);

/* Registers a user-defined toolchain with name, executable path, and optional
 * language tag. Rejects NULL or empty name or path. Returns true on success. */
bool wsap_toolchains_add(wsap_toolchain_registry *reg, const char *name,
                         const char *path, const char *language);

/* Returns the first toolchain matching name, or NULL when absent. */
const wsap_toolchain *wsap_toolchains_find(const wsap_toolchain_registry *reg,
                                           const char *name);

/* Initializes an empty nbformat v4 notebook model with command_mode set to
 * false and next_exec_count set to 1. */
void wsap_notebook_init(wsap_notebook *nb);

/* Releases all memory owned by nb and resets it to empty. */
void wsap_notebook_free(wsap_notebook *nb);

/* Loads a Jupyter nbformat v4 .ipynb file from path into nb, replacing any
 * prior cells. Returns true on success. */
bool wsap_notebook_load(wsap_notebook *nb, const char *path);

/* Saves nb as valid Jupyter nbformat v4 JSON to path. Returns true on success. */
bool wsap_notebook_save(const wsap_notebook *nb, const char *path);

/* Inserts a cell of kind with optional source at index (clamped to append when
 * index >= nb->cell_count) and sets active_cell to the new index. Returns true
 * on success. */
bool wsap_notebook_add_cell(wsap_notebook *nb, wsap_cell_kind kind,
                            size_t index, const char *source);

/* Deletes the cell at index and adjusts active_cell. Returns false when index
 * is out of bounds. */
bool wsap_notebook_delete_cell(wsap_notebook *nb, size_t index);

/* Swaps the cell at index with the preceding cell and updates active_cell.
 * Returns false when index is 0 or out of bounds. */
bool wsap_notebook_move_cell_up(wsap_notebook *nb, size_t index);

/* Swaps the cell at index with the following cell and updates active_cell.
 * Returns false when index is the last cell or out of bounds. */
bool wsap_notebook_move_cell_down(wsap_notebook *nb, size_t index);

/* Replaces the source text of the cell at index. Returns false when index is
 * out of bounds or allocation fails. */
bool wsap_notebook_set_cell_source(wsap_notebook *nb, size_t index,
                                   const char *source);

/* Clears outputs_text and resets execution_count to -1 on all cells. */
void wsap_notebook_clear_outputs(wsap_notebook *nb);

/* Sets whether nb is in command mode (true) or edit mode (false). */
void wsap_notebook_set_command_mode(wsap_notebook *nb, bool command_mode);

/* Executes a code cell using interpreter (or python3/sh when NULL depending on
 * nb->language). Python interpreters run inside a persistent subprocess kernel
 * that preserves globals across cells and supports interrupts and restarts. Other
 * interpreters run per-cell via pipe without invoking a shell command string.
 * Captures combined stdout and stderr into outputs_text and assigns the next
 * execution_count. Returns the execution status (130 on interrupt), or -1 on
 * error or non-code cell. */
int wsap_notebook_run_cell(wsap_notebook *nb, size_t index,
                           const char *interpreter);

/* Requests KeyboardInterrupt through a Windows event or POSIX SIGINT.
 * Returns false if there is no running kernel or the request fails. */
bool wsap_notebook_kernel_interrupt(struct wsap_notebook *nb);

/* Stops any active persistent kernel process and spawns a fresh one using the
 * previous interpreter (or python3 when none was started). Returns true on
 * spawn success. */
bool wsap_notebook_kernel_restart(struct wsap_notebook *nb);

/* Returns true when nb owns an active persistent kernel process. */
bool wsap_notebook_kernel_running(const struct wsap_notebook *nb);

#endif /* WSAP_IDE_TASKS_H */
