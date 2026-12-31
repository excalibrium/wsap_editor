#ifndef WSAP_IDE_DAP_H
#define WSAP_IDE_DAP_H

#include <limits.h>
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

/* Environment variable of the debuggee. A NULL value removes an inherited variable. */
typedef struct wsap_dap_env {
    char *name;
    char *value;
} wsap_dap_env;

/* How the client starts an adapter and what the adapter expects in addition to the protocol. */
enum wsap_dap_kind {
    /* Uses its standard streams and has no special needs. */
    WSAP_DAP_PLAIN = 0,
    /* A Python interpreter that runs debugpy. */
    WSAP_DAP_DEBUGPY,
    /* Delve. Prints the address of a TCP port and speaks the protocol there. */
    WSAP_DAP_DELVE,
    /* Node.js that runs js-debug. Listens like Delve, and expects one more connection to the
     * same port for each process or page of the program. */
    WSAP_DAP_JS,
};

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
    /* Sent with the launch request. The adapter applies them. */
    wsap_dap_env *env;
    size_t env_count;
    char *cwd;
    int attach_pid;
    /* JSON object of keys that only the adapter knows, such as "module". Can be NULL. */
    char *options;
    /* Command that has to succeed before the launch, or the label of a task. The client
     * ignores it, so the caller has to run it first. */
    char **build;
    size_t build_count;
    bool build_is_task;
    /* Shown to the user: the file that contains the configuration, or a language. */
    char *source;
    enum wsap_dap_kind kind;
    /* Part of the client's configuration list. A rerun looks for the current version there. */
    bool registered;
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

/* Submits the current document breakpoints when the adapter accepts them. Runs for the
 * launched program and again for each process that the program starts. */
typedef void (*wsap_dap_configure_cb)(void *user_data);

/* Receives the selected frame when the client starts loading its scopes.
 * The frame remains valid for the duration of the call. */
typedef void (*wsap_dap_frame_cb)(const wsap_dap_frame *frame, void *user_data);

/* Event callbacks attached to a DAP client. */
typedef struct wsap_dap_callbacks {
    wsap_dap_configure_cb on_configure;
    wsap_dap_frame_cb on_frame;
    wsap_dap_state_cb on_state_change;
    wsap_dap_output_cb on_output;
    wsap_dap_evaluate_cb on_evaluate;
    void *user_data;
} wsap_dap_callbacks;

/* Opaque handle for one DAP adapter subprocess and the program that it debugs. If the
 * adapter reports processes that the program starts, the client attaches to them as well.
 * The state, threads, frames, and variables belong to one process at a time. A process
 * that stops while another one is shown waits until that one continues. */
typedef struct wsap_dap_client wsap_dap_client;

/* Allocates and initializes a DAP client in WSAP_DAP_IDLE state. Release with
 * wsap_dap_destroy. Returns NULL on allocation failure. */
wsap_dap_client *wsap_dap_create(const wsap_dap_callbacks *callbacks);

/* Stops any active adapter subprocess, closes pipes, and releases client. Safe
 * to call with NULL. */
void wsap_dap_destroy(wsap_dap_client *client);

/* Loads launch configurations from <root_dir>/.wsap/debug.json or
 * <root_dir>/.zed/debug.json. Relative working directories resolve against
 * root_dir, which is also the default. Replaces variables such as $ZED_WORKTREE_ROOT, and
 * $ZED_FILE if file is not NULL. Release *out_configs with wsap_dap_configs_free.
 * Returns true with no configurations when neither file exists. If a file is invalid,
 * returns false and writes a message with its name and line to error. */
bool wsap_dap_load_configs(const char *root_dir, const char *file, wsap_dap_config **out_configs,
                           size_t *out_count, char *error, size_t error_size);

/* Releases an array of launch configurations returned by wsap_dap_load_configs. */
void wsap_dap_configs_free(wsap_dap_config *configs, size_t count);

/* Copies all strings and lists of src to dst. Release dst with wsap_dap_config_clear. */
bool wsap_dap_config_copy(wsap_dap_config *dst, const wsap_dap_config *src);

/* Releases the contents of one configuration and resets it to zero. */
void wsap_dap_config_clear(wsap_dap_config *config);

/* Returns config as an indented entry for debug.json, or NULL on allocation failure.
 * Paths below root start with $ZED_WORKTREE_ROOT. The caller frees the result. */
char *wsap_dap_config_json(const wsap_dap_config *config, const char *root);

/* Copies config into client's launch configuration list (for example from a new
 * process modal). Returns true on success. */
bool wsap_dap_add_config(wsap_dap_client *client,
                         const wsap_dap_config *config);

/* Removes registered launches without interrupting a running adapter. */
void wsap_dap_clear_configs(wsap_dap_client *client);

/* Starts the registered launch at index. Returns false if the index is invalid
 * or the adapter cannot start. Reruns require a matching registered launch. */
bool wsap_dap_start_config(wsap_dap_client *client, size_t index);

/* Starts the adapter of config and launches the program or attaches to it. Copies config,
 * which can be part of client. Returns false if the adapter cannot start. */
bool wsap_dap_launch(wsap_dap_client *client, const wsap_dap_config *config);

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

/* Returns the adapter's diagnostic stream descriptor or -1 when closed. */
int wsap_dap_error_fd(const wsap_dap_client *client);

/* Largest number of descriptors that wsap_dap_child_fds() returns. */
#define WSAP_DAP_CHILD_FD_MAX 16u

/* Writes the descriptors of the connections to processes that the program started to fds
 * and returns their number. The set can change with each wsap_dap_poll() call. */
size_t wsap_dap_child_fds(const wsap_dap_client *client, int fds[WSAP_DAP_CHILD_FD_MAX]);

/* Returns true while client needs regular wsap_dap_poll() calls, because it holds output
 * that the adapter did not take yet, waits for a process to accept the debugger, or has more
 * connections than descriptors to report. */
bool wsap_dap_needs_poll(const wsap_dap_client *client);

/* Returns and clears the flag for changes to debugger controls and data.
 * Console output alone leaves the inspector untouched. */
bool wsap_dap_take_inspector_change(wsap_dap_client *client);

/* Flushes queued writes, reads available adapter output, parses complete
 * Content-Length framed messages, and updates session state, console output,
 * threads, frames, scopes, and variables. Returns the number of messages
 * dispatched, or -1 on EOF or fatal read error. */
int wsap_dap_poll(wsap_dap_client *client);

/* Spawns adapter_cmd with optional adapter_args, sends initialize, and prepares
 * a launch (when attach_pid <= 0) or attach (when attach_pid > 0) request for
 * dispatch on a successful initialize response. Parameters are copied
 * so wsap_dap_rerun can replay the session. Returns true on spawn success. */
bool wsap_dap_start(wsap_dap_client *client, const char *adapter_cmd,
                    const char *const *adapter_args, size_t adapter_arg_count,
                    const char *program, const char *const *args,
                    size_t arg_count, const char *cwd, int attach_pid);

/* Starts debugpy with the selected interpreter as both adapter and debuggee.
 * The caller must check project trust before starting or restarting Python. */
bool wsap_dap_start_python(wsap_dap_client *client, const char *interpreter,
                           const char *program, const char *cwd);

/* Returns the last launch if it did not use a registered configuration, or NULL. */
const wsap_dap_config *wsap_dap_direct_launch(const wsap_dap_client *client);

/* Returns the configuration that a rerun uses: the last direct launch, or the current version
 * of the last registered one. Returns NULL if there is none or if it was removed. */
const wsap_dap_config *wsap_dap_rerun_config(const wsap_dap_client *client);

/* Source breakpoints owned by an editor document. */
struct wsap_breakpoints;

/* Replaces the breakpoints for file with the enabled entries in all debugged processes.
 * Returns false until configuration starts or if queueing fails. */
bool wsap_dap_set_breakpoints(wsap_dap_client *client, const char *file,
                              const struct wsap_breakpoints *points);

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

/* Sends disconnect and terminates the active adapter subprocess. A program that the debugger
 * attached to continues; others end. */
bool wsap_dap_stop(wsap_dap_client *client);

/* Restarts the last launch. A project configuration that was edited since then is found
 * by its label. If it is no longer available, returns false without stopping the current
 * session. */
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

/* Returns the borrowed watch result for the selected frame, or NULL if pending. */
const char *wsap_dap_watch_result(const wsap_dap_client *client, size_t index);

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

/* Returns the current frame ID or -1 while no frame is selected. */
int64_t wsap_dap_frame_id(const wsap_dap_client *client);

/* Returns the reference for the displayed variables, or zero if unavailable. */
int64_t wsap_dap_variables_ref(const wsap_dap_client *client);

/* Returns the ID of the stopped thread, or -1 if it is unknown. */
int64_t wsap_dap_stopped_thread_id(const wsap_dap_client *client);

/* Returns the reason string from the most recent stopped event, or "". */
const char *wsap_dap_stop_reason(const wsap_dap_client *client);

/* The adapter did not report how the program ended. */
#define WSAP_DAP_EXIT_UNKNOWN INT_MIN

/* Returns the exit code of the program, -1 if it did not start, or WSAP_DAP_EXIT_UNKNOWN. */
int wsap_dap_exit_code(const wsap_dap_client *client);

#endif /* WSAP_IDE_DAP_H */
