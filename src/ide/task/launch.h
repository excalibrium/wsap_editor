#ifndef WSAP_IDE_TASK_LAUNCH_H
#define WSAP_IDE_TASK_LAUNCH_H

#include "ide/task/tasks.h"

#include <stdbool.h>
#include <stddef.h>

/* Command-line limits enforced before starting a task process or shell. */
enum {
    WSAP_TASK_MAX_COMMAND = 32767,
    WSAP_TASK_MAX_SHELL_LINE = 8191,
};

/* Outcome of building KEY=VALUE environment entries for a task. */
typedef enum wsap_task_env_status {
    WSAP_TASK_ENV_OK = 0,
    WSAP_TASK_ENV_INVALID,
    WSAP_TASK_ENV_ERROR,
} wsap_task_env_status;

/* Launch classification for a Windows task executable or builtin. */
typedef enum wsap_task_win_kind {
    WSAP_TASK_WIN_NONE = 0,
    WSAP_TASK_WIN_DIRECT,
    WSAP_TASK_WIN_SHELL,
} wsap_task_win_kind;

/* Probes whether path names an existing non-directory file on Windows. */
typedef bool (*wsap_task_file_probe)(const char *path, void *ctx);

/* Normalizes a Windows path to an absolute backslash form without following
 * symlinks. Returns a caller-owned string, or NULL on failure. */
typedef char *(*wsap_task_path_normalize)(const char *path, void *ctx);

/* Returns true when command is non-empty and fits within WSAP_TASK_MAX_COMMAND
 * bytes. */
bool wsap_task_command_valid(const char *command);

/* Builds an owned NULL-terminated array of KEY=VALUE strings from task->env.
 * Sets *out_env to NULL and returns WSAP_TASK_ENV_OK when task has no overrides.
 * Returns WSAP_TASK_ENV_INVALID when an entry has a NULL, empty, or '='-bearing
 * key or a NULL value, writing the offending non-empty key to *out_bad_key when
 * non-NULL. Returns WSAP_TASK_ENV_ERROR on out_env == NULL or allocation
 * failure. Release non-NULL *out_env with wsap_task_free_env(). */
wsap_task_env_status wsap_task_build_env(const wsap_task *task, char ***out_env,
                                         const char **out_bad_key);

/* Releases a NULL-terminated environment array allocated by
 * wsap_task_build_env(). Passing NULL is safe. */
void wsap_task_free_env(char **env);

/* Returns a borrowed pointer to the value of the last entry matching key in a
 * NULL-terminated KEY=VALUE array, or NULL when absent. */
const char *wsap_task_env_value(char *const *env, const char *key,
                                bool case_insensitive);

/* Builds an owned NULL-terminated argv array with argv[0] set to program and
 * remaining entries borrowing non-NULL elements of task->args. The caller frees
 * the returned array with free(). Returns NULL on invalid inputs or allocation
 * failure. */
const char **wsap_task_build_argv(const wsap_task *task, const char *program);

/* Resolves command for the host platform using cwd and optional KEY=VALUE env
 * overrides (honoring PATH on all platforms and PATHEXT on Windows). Preserves
 * symlinks so tool shims and virtual environments keep their invoked argv[0].
 * On success, stores an owned executable path (or builtin name on Windows) in
 * *out_program, sets *out_shell to true when Windows must run via cmd.exe, sets
 * *out_builtin to true for a bare Windows cmd.exe builtin, and returns true. */
bool wsap_task_resolve_program(const char *command, const char *cwd,
                               char *const *env, char **out_program,
                               bool *out_shell, bool *out_builtin);

/* Returns the launch kind implied by path's extension (.exe and .com are
 * direct; .cmd and .bat require cmd.exe; all others return WSAP_TASK_WIN_NONE). */
wsap_task_win_kind wsap_task_win_ext_kind(const char *path);

/* Returns true when command matches a bare Windows cmd.exe builtin without path
 * separators. */
bool wsap_task_win_is_cmd_builtin(const char *command);

/* Returns true when a Windows command contains a path separator or drive prefix
 * and must not be searched across PATH. */
bool wsap_task_win_is_explicit_path(const char *command);

/* Resolves a Windows task command using caller-supplied file probe and optional
 * path normalizer callbacks. Checks explicit paths against cwd, bare builtins
 * before PATH, and PATH directories in PATHEXT order (defaulting to
 * .COM;.EXE;.BAT;.CMD when pathext_env is NULL or empty). Returns true and sets
 * caller-owned *out_program, *out_kind, and *out_builtin on success. */
bool wsap_task_win_resolve_with_probe(const char *command, const char *cwd,
                                      const char *path_env,
                                      const char *pathext_env,
                                      wsap_task_file_probe is_file,
                                      wsap_task_path_normalize normalize,
                                      void *ctx, char **out_program,
                                      wsap_task_win_kind *out_kind,
                                      bool *out_builtin);

/* Returns the maximum UTF-16 code-unit length available for the command string
 * passed to cmd.exe /D /E:ON /V:OFF /S /C on Windows, or 0 on error or
 * non-Windows platforms. */
size_t wsap_task_win_cmd_max_units(void);

/* Formats command and task->args into an owned UTF-8 command string for
 * cmd.exe /D /E:ON /V:OFF /S /C, escaping quotes, backslashes, and '%'
 * expansions while enforcing max_utf16_units in UTF-16 code units. Leaves bare
 * builtins unquoted when is_builtin is true and quotes resolved batch paths.
 * Rejects CR, LF, invalid UTF-8, and lines exceeding max_utf16_units. Returns
 * NULL on rejection or allocation failure. */
char *wsap_task_win_build_cmd_line(const char *command, bool is_builtin,
                                   const wsap_task *task,
                                   size_t max_utf16_units);

#ifdef _WIN32
/* Resolves a tool using cwd and env_count borrowed overrides for PATH and
 * PATHEXT. Returns an owned absolute executable or batch path, or NULL for
 * shell builtins, unsupported programs, and failures. On success, writes
 * whether the tool needs cmd.exe to batch if supplied. */
char *wsap_win_resolve_tool(const char *command, const char *cwd, const char *const *env,
                            size_t env_count, bool *batch);

/* Quotes an absolute batch path and count borrowed arguments for cmd.exe.
 * Returns an owned line or NULL for invalid input, excessive length, or
 * allocation failure. */
char *wsap_win_batch_line(const char *program, const char *const *args, size_t count);
#endif

#endif /* WSAP_IDE_TASK_LAUNCH_H */
