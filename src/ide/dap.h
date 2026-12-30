#ifndef WSAP_IDE_DAP_H
#define WSAP_IDE_DAP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Lifecycle state of a DAP debug session. */
typedef enum wsap_dap_state {
    WSAP_DAP_IDLE = 0,
    WSAP_DAP_STARTING,
    WSAP_DAP_RUNNING,
    WSAP_DAP_STOPPED,
    WSAP_DAP_EXITED,
} wsap_dap_state;

/* Launch or attach configuration loaded from JSON or added interactively. */
typedef struct wsap_dap_config {
    char *label;
    char *adapter;
    char **adapter_args;
    size_t adapter_arg_count;
    char *request;
    char *program;
    char **args;
    size_t arg_count;
    char *cwd;
    int attach_pid;
} wsap_dap_config;

/* Thread entry returned by the DAP threads request. */
typedef struct wsap_dap_thread {
    int64_t id;
    char *name;
} wsap_dap_thread;

/* Stack frame entry returned by the DAP stackTrace request. */
typedef struct wsap_dap_frame {
    int64_t id;
    char *name;
    char *source_path;
    uint32_t line;
    uint32_t column;
} wsap_dap_frame;

/* Scope entry returned by the DAP scopes request. */
typedef struct wsap_dap_scope {
    char *name;
    int64_t variables_ref;
    bool expensive;
} wsap_dap_scope;

/* Variable entry returned by the DAP variables request. */
typedef struct wsap_dap_variable {
    char *name;
    char *value;
    char *type;
    int64_t variables_ref;
} wsap_dap_variable;

/* Callback invoked when the DAP session state changes. */
typedef void (*wsap_dap_state_cb)(wsap_dap_state state, void *user_data);

/* Callback invoked when a DAP output event or evaluation result is appended. */
typedef void (*wsap_dap_output_cb)(const char *category, const char *text,
                                   void *user_data);

/* Callback invoked when an evaluate request completes. */
typedef void (*wsap_dap_evaluate_cb)(const char *expr, const char *result,
                                     bool failed, void *user_data);

/* Event callbacks attached to a DAP client. */
typedef struct wsap_dap_callbacks {
    wsap_dap_state_cb on_state_change;
    wsap_dap_output_cb on_output;
    wsap_dap_evaluate_cb on_evaluate;
    void *user_data;
} wsap_dap_callbacks;

/* Opaque handle for one DAP adapter subprocess and debug session. */
typedef struct wsap_dap_client wsap_dap_client;

/* Allocates and initializes a DAP client in WSAP_DAP_IDLE state. Release with
 * wsap_dap_destroy. Returns NULL on allocation failure. */
wsap_dap_client *wsap_dap_create(const wsap_dap_callbacks *callbacks);

/* Stops any active adapter subprocess, closes pipes, and releases client. Safe
 * to call with NULL. */
void wsap_dap_destroy(wsap_dap_client *client);

/* Loads launch configurations from <root_dir>/.wsap/debug.json or
 * <root_dir>/.zed/debug.json. Relative working directories resolve against
 * root_dir, which is also the default. Release *out_configs with wsap_dap_configs_free.
 * Returns true when a configuration file is parsed successfully. */
bool wsap_dap_load_configs(const char *root_dir, wsap_dap_config **out_configs,
                           size_t *out_count);

/* Releases an array of launch configurations returned by wsap_dap_load_configs. */
void wsap_dap_configs_free(wsap_dap_config *configs, size_t count);

/* Copies config into client's launch configuration list (for example from a new
 * process modal). Returns true on success. */
bool wsap_dap_add_config(wsap_dap_client *client,
                         const wsap_dap_config *config);

/* Removes registered launches without interrupting a running adapter. */
void wsap_dap_clear_configs(wsap_dap_client *client);

/* Starts the registered launch at index. Returns false if the index is invalid
 * or the adapter cannot start. Reruns require a matching registered launch. */
bool wsap_dap_start_config(wsap_dap_client *client, size_t index);

/* Returns the number of launch configurations registered on client. */
size_t wsap_dap_config_count(const wsap_dap_client *client);

/* Returns the borrowed launch configuration at index, or NULL out of bounds. */
const wsap_dap_config *wsap_dap_config_get(const wsap_dap_client *client,
                                           size_t index);

/* Returns the current lifecycle state of client. */
wsap_dap_state wsap_dap_get_state(const wsap_dap_client *client);

/* Returns the non-blocking adapter stdout descriptor for event-loop polling, or
 * -1 when no adapter process is running. */
int wsap_dap_poll_fd(const wsap_dap_client *client);

/* Returns true while client holds output that the adapter pipe did not take yet.
 * wsap_dap_poll() writes it. */
bool wsap_dap_has_queued_output(const wsap_dap_client *client);

/* Flushes queued writes, reads available adapter output, parses complete
 * Content-Length framed messages, and updates session state, console output,
 * threads, frames, scopes, and variables. Returns the number of messages
 * dispatched, or -1 on EOF or fatal read error. */
int wsap_dap_poll(wsap_dap_client *client);

/* Spawns adapter_cmd with optional adapter_args, sends initialize, and prepares
 * a launch (when attach_pid <= 0) or attach (when attach_pid > 0) request for
 * dispatch once the adapter emits its initialized event. Parameters are copied
 * so wsap_dap_rerun can replay the session. Returns true on spawn success. */
bool wsap_dap_start(wsap_dap_client *client, const char *adapter_cmd,
                    const char *const *adapter_args, size_t adapter_arg_count,
                    const char *program, const char *const *args,
                    size_t arg_count, const char *cwd, int attach_pid);

/* Sends setBreakpoints for file with count 1-based line numbers. */
bool wsap_dap_set_breakpoints(wsap_dap_client *client, const char *file,
                              const uint32_t *lines, size_t count);

/* Sends the continue request for the stopped thread. */
bool wsap_dap_continue(wsap_dap_client *client);

/* Sends the pause request for the active thread. */
bool wsap_dap_pause(wsap_dap_client *client);

/* Sends the next (step over) request for the stopped thread. */
bool wsap_dap_step_over(wsap_dap_client *client);

/* Sends the stepIn request for the stopped thread. */
bool wsap_dap_step_into(wsap_dap_client *client);

/* Sends the stepOut request for the stopped thread. */
bool wsap_dap_step_out(wsap_dap_client *client);

/* Sends disconnect and terminates the active adapter subprocess. */
bool wsap_dap_stop(wsap_dap_client *client);

/* Restarts the last launch. If its project configuration is no longer
 * available, returns false without stopping the current session. */
bool wsap_dap_rerun(wsap_dap_client *client);

/* Sends an evaluate request for expr in frame_id (pass -1 to omit frameId). */
bool wsap_dap_evaluate(wsap_dap_client *client, const char *expr,
                       int64_t frame_id);

/* Requests the adapter's active thread list. */
bool wsap_dap_request_threads(wsap_dap_client *client);

/* Requests stack frames for thread_id. */
bool wsap_dap_request_stack(wsap_dap_client *client, int64_t thread_id);

/* Requests variable scopes for frame_id. */
bool wsap_dap_request_scopes(wsap_dap_client *client, int64_t frame_id);

/* Requests child variables for variables_ref. */
bool wsap_dap_request_variables(wsap_dap_client *client, int64_t variables_ref);

/* Requests updating variable name under variables_ref to value. */
bool wsap_dap_set_variable(wsap_dap_client *client, int64_t variables_ref,
                           const char *name, const char *value);

/* Appends a watch expression to client's watch list. Returns false for NULL or
 * empty expr, or on allocation failure. */
bool wsap_dap_add_watch(wsap_dap_client *client, const char *expr);

/* Removes the watch expression at index. Returns false if out of bounds. */
bool wsap_dap_remove_watch(wsap_dap_client *client, size_t index);

/* Returns the number of watch expressions currently stored on client. */
size_t wsap_dap_watch_count(const wsap_dap_client *client);

/* Returns the borrowed watch expression at index, or NULL out of bounds. */
const char *wsap_dap_watch_get(const wsap_dap_client *client, size_t index);

/* Returns the number of lines retained in the console output ring buffer. */
size_t wsap_dap_console_count(const wsap_dap_client *client);

/* Returns the borrowed console entry at logical index (0 is oldest retained),
 * or NULL out of bounds. */
const char *wsap_dap_console_get(const wsap_dap_client *client, size_t index);

/* Returns the cached thread array populated by threads responses. */
const wsap_dap_thread *wsap_dap_threads(const wsap_dap_client *client,
                                        size_t *out_count);

/* Returns the cached stack frame array populated by stackTrace responses. */
const wsap_dap_frame *wsap_dap_frames(const wsap_dap_client *client,
                                      size_t *out_count);

/* Returns the cached scope array populated by scopes responses. */
const wsap_dap_scope *wsap_dap_scopes(const wsap_dap_client *client,
                                      size_t *out_count);

/* Returns the cached variable array populated by variables responses. */
const wsap_dap_variable *wsap_dap_variables(const wsap_dap_client *client,
                                            size_t *out_count);

/* Returns the thread ID from the most recent stopped event, or 0 if unset. */
int64_t wsap_dap_stopped_thread_id(const wsap_dap_client *client);

/* Returns the reason string from the most recent stopped event, or "". */
const char *wsap_dap_stop_reason(const wsap_dap_client *client);

/* Returns the exit code reported by the most recent exited event, or 0. */
int wsap_dap_exit_code(const wsap_dap_client *client);

#endif /* WSAP_IDE_DAP_H */
