#ifndef WSAP_IDE_LSP_H
#define WSAP_IDE_LSP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Default language server executable specification for one language ID. */
typedef struct wsap_lsp_server_spec {
    const char *language;
    const char *command;
    const char *const *args;
    size_t arg_count;
} wsap_lsp_server_spec;

/* Request discriminator identifying the parsed payload of an LSP response. */
typedef enum wsap_lsp_request_kind {
    WSAP_LSP_REQ_INITIALIZE = 1,
    WSAP_LSP_REQ_COMPLETION,
    WSAP_LSP_REQ_HOVER,
    WSAP_LSP_REQ_SIGNATURE_HELP,
    WSAP_LSP_REQ_DEFINITION,
    WSAP_LSP_REQ_DECLARATION,
    WSAP_LSP_REQ_TYPE_DEFINITION,
    WSAP_LSP_REQ_IMPLEMENTATION,
    WSAP_LSP_REQ_REFERENCES,
    WSAP_LSP_REQ_DOCUMENT_HIGHLIGHT,
    WSAP_LSP_REQ_PREPARE_RENAME,
    WSAP_LSP_REQ_RENAME,
    WSAP_LSP_REQ_CODE_ACTION,
    WSAP_LSP_REQ_FORMATTING,
    WSAP_LSP_REQ_RANGE_FORMATTING,
    WSAP_LSP_REQ_ORGANIZE_IMPORTS,
    WSAP_LSP_REQ_DOCUMENT_SYMBOL,
    WSAP_LSP_REQ_WORKSPACE_SYMBOL,
    WSAP_LSP_REQ_CALL_HIERARCHY_PREPARE,
    WSAP_LSP_REQ_CALL_HIERARCHY_INCOMING,
    WSAP_LSP_REQ_CALL_HIERARCHY_OUTGOING,
    WSAP_LSP_REQ_INLAY_HINT,
    WSAP_LSP_REQ_FOLDING_RANGE,
    WSAP_LSP_REQ_SHUTDOWN,
} wsap_lsp_request_kind;

/* Zero-based UTF-16 line and character offset used by LSP positions. */
typedef struct wsap_lsp_position {
    uint32_t line;
    uint32_t character;
} wsap_lsp_position;

/* Half-open LSP range spanning [start, end). */
typedef struct wsap_lsp_range {
    wsap_lsp_position start;
    wsap_lsp_position end;
} wsap_lsp_range;

/* One diagnostic emitted by textDocument/publishDiagnostics. */
typedef struct wsap_lsp_diagnostic {
    wsap_lsp_range range;
    int severity;
    char *code;
    char *code_url; /* Description of code, or NULL. */
    char *source;
    char *message;
} wsap_lsp_diagnostic;

/* One URI and range target returned by navigation requests. */
typedef struct wsap_lsp_location {
    char *uri;
    wsap_lsp_range range;
} wsap_lsp_location;

/* One replacement edit targeting a document range. */
typedef struct wsap_lsp_text_edit {
    wsap_lsp_range range;
    char *new_text;
} wsap_lsp_text_edit;

/* One completion candidate returned by textDocument/completion. */
typedef struct wsap_lsp_completion_item {
    char *label;
    char *detail;
    char *insert_text;
    int kind;
    char *filter_text;
    bool has_text_edit;
    wsap_lsp_text_edit text_edit;
    bool has_replace_range;
    wsap_lsp_range replace_range;
} wsap_lsp_completion_item;

/* Hover text and optional target range. Plain text and language-tagged strings
 * from the server arrive as Markdown code fences. */
typedef struct wsap_lsp_hover_info {
    char *markdown;
    bool has_range;
    wsap_lsp_range range;
} wsap_lsp_hover_info;

/* One function signature entry from textDocument/signatureHelp. label is plain
 * text. documentation is Markdown, or NULL. */
typedef struct wsap_lsp_signature_info {
    char *label;
    char *documentation;
} wsap_lsp_signature_info;

/* One textDocument/documentHighlight range. kind is 1 for text, 2 for read,
 * and 3 for write per LSP DocumentHighlightKind. */
typedef struct wsap_lsp_document_highlight_info {
    wsap_lsp_range range;
    int kind;
} wsap_lsp_document_highlight_info;

/* Parsed payload from textDocument/signatureHelp. */
typedef struct wsap_lsp_signature_help_info {
    wsap_lsp_signature_info *signatures;
    size_t signature_count;
    int active_signature;
    int active_parameter;
} wsap_lsp_signature_help_info;

/* Grouped replacement edits for one document URI. */
typedef struct wsap_lsp_workspace_edit_entry {
    char *uri;
    wsap_lsp_text_edit *edits;
    size_t edit_count;
} wsap_lsp_workspace_edit_entry;

/* Edits spanning one or more workspace documents. */
typedef struct wsap_lsp_workspace_edit {
    wsap_lsp_workspace_edit_entry *entries;
    size_t entry_count;
} wsap_lsp_workspace_edit;

/* One code action returned by textDocument/codeAction or organize imports. */
typedef struct wsap_lsp_code_action_info {
    char *title;
    char *kind;
    wsap_lsp_workspace_edit edit;
} wsap_lsp_code_action_info;

/* One document or workspace symbol entry. */
typedef struct wsap_lsp_symbol {
    char *name;
    char *detail;
    char *container_name;
    int kind;
    char *uri;
    wsap_lsp_range range;
    wsap_lsp_range selection_range;
} wsap_lsp_symbol;

/* One item returned by call hierarchy requests. Pass raw_json back to incoming
 * or outgoing call hierarchy requests while retaining a copy. */
typedef struct wsap_lsp_call_hierarchy_item {
    char *name;
    char *detail;
    int kind;
    char *uri;
    wsap_lsp_range range;
    wsap_lsp_range selection_range;
    char *raw_json;
} wsap_lsp_call_hierarchy_item;

/* One incoming or outgoing edge in a call hierarchy response. */
typedef struct wsap_lsp_call_hierarchy_call {
    wsap_lsp_call_hierarchy_item item;
    wsap_lsp_range *from_ranges;
    size_t from_range_count;
} wsap_lsp_call_hierarchy_call;

/* One inlay hint annotation. */
typedef struct wsap_lsp_inlay_hint_info {
    wsap_lsp_position position;
    char *label;
    int kind;
    bool padding_left;
    bool padding_right;
} wsap_lsp_inlay_hint_info;

/* One foldable line range. */
typedef struct wsap_lsp_folding_range_info {
    uint32_t start_line;
    uint32_t end_line;
    char *kind;
} wsap_lsp_folding_range_info;

/* Parsed LSP response delivered to request callbacks. All pointed-to memory is
 * owned by the dispatcher and invalidated as soon as the callback returns. */
typedef struct wsap_lsp_response {
    /* Request IDs are unique within a single server session. */
    uint64_t session_id;
    int64_t id;
    wsap_lsp_request_kind kind;
    bool has_error;
    int error_code;
    char *error_message;
    char *raw_result_json;

    wsap_lsp_location *locations;
    size_t location_count;

    wsap_lsp_document_highlight_info *highlights;
    size_t highlight_count;

    wsap_lsp_completion_item *completions;
    size_t completion_count;

    wsap_lsp_hover_info hover;
    wsap_lsp_signature_help_info signature_help;

    bool has_prepare_rename_range;
    wsap_lsp_range prepare_rename_range;
    char *prepare_rename_placeholder;

    wsap_lsp_workspace_edit workspace_edit;

    wsap_lsp_code_action_info *code_actions;
    size_t code_action_count;

    wsap_lsp_text_edit *edits;
    size_t edit_count;

    wsap_lsp_symbol *symbols;
    size_t symbol_count;

    wsap_lsp_call_hierarchy_item *call_items;
    size_t call_item_count;

    wsap_lsp_call_hierarchy_call *calls;
    size_t call_count;

    wsap_lsp_inlay_hint_info *inlay_hints;
    size_t inlay_hint_count;

    wsap_lsp_folding_range_info *folding_ranges;
    size_t folding_range_count;
} wsap_lsp_response;

/* Callback invoked when a correlated LSP response arrives. */
typedef void (*wsap_lsp_response_cb)(const wsap_lsp_response *response,
                                     void *user_data);

/* Callback invoked on textDocument/publishDiagnostics notifications. All
 * arrays and strings are valid only for the duration of the call. */
typedef void (*wsap_lsp_diagnostics_cb)(const char *uri,
                                        const wsap_lsp_diagnostic *diagnostics,
                                        size_t count, void *user_data);

/* Callback invoked on window/logMessage or window/showMessage notifications. */
typedef void (*wsap_lsp_message_cb)(int type, const char *message,
                                    void *user_data);

/* Notification and fallback response callbacks attached to an LSP client. */
typedef struct wsap_lsp_callbacks {
    wsap_lsp_diagnostics_cb on_diagnostics;
    wsap_lsp_message_cb on_message;
    wsap_lsp_response_cb on_response;
    void *user_data;
} wsap_lsp_callbacks;

/* Opaque handle for one running LSP server subprocess and JSON-RPC session. */
typedef struct wsap_lsp_client wsap_lsp_client;

/* Returns the built-in table of language server specifications and writes its
 * length to *out_count when non-NULL. */
const wsap_lsp_server_spec *wsap_lsp_servers(size_t *out_count);

/* Looks up the default server specification for lang and verifies that its
 * executable exists on PATH. Returns NULL when lang is unsupported or its
 * server binary is not installed. */
const wsap_lsp_server_spec *wsap_lsp_find_server(const char *lang);

/* Looks up the next installed server specification for lang whose command
 * differs from primary_cmd. Returns NULL when no secondary server is found on
 * PATH. */
const wsap_lsp_server_spec *wsap_lsp_find_secondary_server(
    const char *lang, const char *primary_cmd);

/* Converts an absolute filesystem path to a file:// URI. Returns a
 * heap-allocated string owned by the caller, or NULL on invalid input. */
char *wsap_lsp_path_to_uri(const char *path);

/* Converts a file:// URI to a filesystem path, decoding percent escapes.
 * Returns a heap-allocated string owned by the caller, or NULL if uri is not a
 * file:// URI. */
char *wsap_lsp_uri_to_path(const char *uri);

/* Spawns command with optional argv arguments (excluding argv[0]), connects
 * non-blocking stdio pipes, and stores the owned client handle in *out_client.
 * Release *out_client with wsap_lsp_destroy. Returns true on success. */
bool wsap_lsp_start(const char *command, const char *const *args,
                    size_t arg_count, const char *root_path,
                    const wsap_lsp_callbacks *callbacks,
                    wsap_lsp_client **out_client);

/* Spawns the server described by spec via wsap_lsp_start. Returns false when
 * spec is NULL or spawn fails. */
bool wsap_lsp_start_spec(const wsap_lsp_server_spec *spec, const char *root_dir,
                         const wsap_lsp_callbacks *cbs,
                         wsap_lsp_client **out_client);

/* Spawns spec, setting VIRTUAL_ENV and prepending <python_venv>/bin to PATH
 * in the child process when python_venv is non-empty and spec targets Python. */
bool wsap_lsp_start_spec_env(const wsap_lsp_server_spec *spec, const char *root_dir,
                             const char *python_venv,
                             const wsap_lsp_callbacks *cbs,
                             wsap_lsp_client **out_client);

/* Returns true when path looks like a valid Python virtualenv or conda prefix. */
bool wsap_python_venv_is_valid(const char *path);

/* Normalizes a venv directory or bin/python* interpreter path to the venv root
 * directory. Returns a heap-allocated path owned by the caller, or NULL. */
char *wsap_python_normalize_venv(const char *path);

/* Detects the Python venv to use: configured_venv first, then .venv/venv/.env/env
 * walking up from file_path through project_root and two parent directories,
 * then $VIRTUAL_ENV and $CONDA_PREFIX. Returns a heap-allocated path or NULL. */
char *wsap_python_detect_venv(const char *project_root, const char *file_path,
                              const char *configured_venv);

/* Enumerates unique discovered Python venvs near file_path/project_root, in the
 * environment, and under standard virtualenv/conda home directories. Release
 * with wsap_python_free_venvs(). */
size_t wsap_python_list_venvs(const char *project_root, const char *file_path,
                              char ***out_paths);

/* Frees the array returned by wsap_python_list_venvs(). Safe with NULL. */
void wsap_python_free_venvs(char **paths, size_t count);

/* Resolves the installed default server for lang via wsap_lsp_find_server and
 * spawns it with wsap_lsp_start_spec. Returns false when no server is found or
 * spawn fails. */
bool wsap_lsp_start_lang(const char *lang, const char *root_path,
                         const wsap_lsp_callbacks *callbacks,
                         wsap_lsp_client **out_client);

/* Stops the server and releases client. Accepts NULL. Calling from a client's
 * callback cancels subsequent callbacks and defers release until the callback
 * returns. Do not use client again after requesting destruction. */
void wsap_lsp_destroy(wsap_lsp_client *client);

/* Returns the non-blocking stdout file descriptor suitable for polling in an
 * event loop, or -1 when client is NULL or closed. */
int wsap_lsp_poll_fd(const wsap_lsp_client *client);

/* Returns true while client holds output that the server pipe did not take yet.
 * wsap_lsp_poll() writes it. */
bool wsap_lsp_has_queued_output(const wsap_lsp_client *client);

/* Returns true when client has a live server pipe and has not hit EOF. */
bool wsap_lsp_is_alive(const wsap_lsp_client *client);

/* Returns a process-unique session identifier that changes for every started
 * client, or 0 when client is NULL. Compare stored identifiers to detect a
 * replaced server. */
uint64_t wsap_lsp_client_session_id(const wsap_lsp_client *client);

/* Flushes pending output and dispatches complete messages without blocking.
 * Returns the number dispatched, 0 for a nested poll from a callback on the
 * same client, or -1 on a fatal read error or EOF without a final message. */
int wsap_lsp_poll(wsap_lsp_client *client);

/* Sends the LSP initialize request for client's root path. Returns the assigned
 * positive request ID, or -1 on failure. */
int64_t wsap_lsp_initialize(wsap_lsp_client *client, wsap_lsp_response_cb cb,
                            void *user_data);

/* Sends the LSP initialized notification after receiving the initialize
 * response. Returns true when queued. */
bool wsap_lsp_initialized(wsap_lsp_client *client);

struct editor_text;

/* Opens an editor buffer once per URI. Borrows text for this call and
 * retains no snapshot of its contents. Returns false on failure. */
bool wsap_lsp_did_open_text(wsap_lsp_client *client, const char *uri,
                            const char *language_id, const struct editor_text *text);

/* Queues the edited range or affected lines for an incremental server.
 * Sends the complete buffer when an edit range is unavailable, the source
 * changes, or the server requires full synchronization.
 * Borrows text for this call. Returns false on failure. */
bool wsap_lsp_did_change_text(wsap_lsp_client *client, const char *uri,
                              const struct editor_text *text);

/* Sends textDocument/didOpen once per open document. Revisiting an open URI
 * preserves the current version and incremental sync snapshot. */
bool wsap_lsp_did_open(wsap_lsp_client *client, const char *uri,
                       const char *language_id, const char *text);

/* Sends a textDocument/didChange notification for uri and bumps the tracked
 * version counter. Sends an incremental UTF-16 range edit when the server
 * advertised incremental sync and the client retained a snapshot for uri, and
 * a full-document update otherwise. */
bool wsap_lsp_did_change(wsap_lsp_client *client, const char *uri,
                         const char *text);

/* Sends textDocument/didSave for uri with optional full document text. */
bool wsap_lsp_did_save(wsap_lsp_client *client, const char *uri,
                       const char *text);

/* A change to a file or folder on disk, with the values of LSP FileChangeType. */
enum wsap_lsp_file_change {
    WSAP_LSP_FILE_CREATED = 1,
    WSAP_LSP_FILE_CHANGED = 2,
    WSAP_LSP_FILE_DELETED = 3,
};

typedef struct wsap_lsp_file_event {
    const char *path; /* Absolute and borrowed. */
    enum wsap_lsp_file_change change;
} wsap_lsp_file_event;

/* Sends workspace/didChangeWatchedFiles with the events that match a pattern
 * the server registered. Returns the number of events sent, which is 0 for a
 * server that registered none. */
size_t wsap_lsp_did_change_files(wsap_lsp_client *client, const wsap_lsp_file_event *events,
                                 size_t count);

/* Sends textDocument/didClose for uri and forgets its tracked version. */
bool wsap_lsp_did_close(wsap_lsp_client *client, const char *uri);

/* Sends textDocument/completion. Returns request ID or -1 on failure. */
int64_t wsap_lsp_completion(wsap_lsp_client *client, const char *uri,
                            wsap_lsp_position pos, wsap_lsp_response_cb cb,
                            void *user_data);

/* Sends textDocument/hover. Returns request ID or -1 on failure. */
int64_t wsap_lsp_hover(wsap_lsp_client *client, const char *uri,
                       wsap_lsp_position pos, wsap_lsp_response_cb cb,
                       void *user_data);

/* Sends textDocument/signatureHelp. Returns request ID or -1 on failure. */
int64_t wsap_lsp_signature_help(wsap_lsp_client *client, const char *uri,
                                wsap_lsp_position pos, wsap_lsp_response_cb cb,
                                void *user_data);

/* Sends textDocument/definition. Returns request ID or -1 on failure. */
int64_t wsap_lsp_definition(wsap_lsp_client *client, const char *uri,
                            wsap_lsp_position pos, wsap_lsp_response_cb cb,
                            void *user_data);

/* Sends textDocument/declaration. Returns request ID or -1 on failure. */
int64_t wsap_lsp_declaration(wsap_lsp_client *client, const char *uri,
                             wsap_lsp_position pos, wsap_lsp_response_cb cb,
                             void *user_data);

/* Sends textDocument/typeDefinition. Returns request ID or -1 on failure. */
int64_t wsap_lsp_type_definition(wsap_lsp_client *client, const char *uri,
                                 wsap_lsp_position pos,
                                 wsap_lsp_response_cb cb, void *user_data);

/* Sends textDocument/implementation. Returns request ID or -1 on failure. */
int64_t wsap_lsp_implementation(wsap_lsp_client *client, const char *uri,
                                wsap_lsp_position pos, wsap_lsp_response_cb cb,
                                void *user_data);

/* Sends textDocument/references. Returns request ID or -1 on failure. */
int64_t wsap_lsp_references(wsap_lsp_client *client, const char *uri,
                            wsap_lsp_position pos, bool include_declaration,
                            wsap_lsp_response_cb cb, void *user_data);

/* Returns true when the server advertised documentHighlightProvider in its
 * initialize response. Returns false when client is NULL or uninitialized. */
bool wsap_lsp_supports_document_highlight(const wsap_lsp_client *client);

/* Sends textDocument/documentHighlight. Returns request ID or -1 on failure. */
int64_t wsap_lsp_document_highlight(wsap_lsp_client *client, const char *uri,
                                    wsap_lsp_position pos,
                                    wsap_lsp_response_cb cb,
                                    void *user_data);

/* Returns true when the server advertised renameProvider.prepareProvider in its
 * initialize response. Returns false when client is NULL or uninitialized. */
bool wsap_lsp_supports_prepare_rename(const wsap_lsp_client *client);

/* Sends textDocument/prepareRename. Returns request ID or -1 on failure. */
int64_t wsap_lsp_prepare_rename(wsap_lsp_client *client, const char *uri,
                                wsap_lsp_position pos, wsap_lsp_response_cb cb,
                                void *user_data);

/* Sends textDocument/rename. Returns request ID or -1 on failure. */
int64_t wsap_lsp_rename(wsap_lsp_client *client, const char *uri,
                        wsap_lsp_position pos, const char *new_name,
                        wsap_lsp_response_cb cb, void *user_data);

/* Sends textDocument/codeAction for range, with the diagnostics that the server
 * published for it since the last change. Returns request ID or -1. */
int64_t wsap_lsp_code_action(wsap_lsp_client *client, const char *uri,
                             wsap_lsp_range range, wsap_lsp_response_cb cb,
                             void *user_data);

/* Sends textDocument/formatting. Returns request ID or -1 on failure. */
int64_t wsap_lsp_formatting(wsap_lsp_client *client, const char *uri,
                            uint32_t tab_size, bool insert_spaces,
                            wsap_lsp_response_cb cb, void *user_data);

/* Sends textDocument/rangeFormatting. Returns request ID or -1 on failure. */
int64_t wsap_lsp_range_formatting(wsap_lsp_client *client, const char *uri,
                                  wsap_lsp_range range, uint32_t tab_size,
                                  bool insert_spaces, wsap_lsp_response_cb cb,
                                  void *user_data);

/* Sends textDocument/codeAction requesting only source.organizeImports.
 * Returns request ID or -1 on failure. */
int64_t wsap_lsp_organize_imports(wsap_lsp_client *client, const char *uri,
                                  wsap_lsp_range range, wsap_lsp_response_cb cb,
                                  void *user_data);

/* Sends textDocument/documentSymbol. Returns request ID or -1 on failure. */
int64_t wsap_lsp_document_symbol(wsap_lsp_client *client, const char *uri,
                                 wsap_lsp_response_cb cb, void *user_data);

/* Sends workspace/symbol for query. Returns request ID or -1 on failure. */
int64_t wsap_lsp_workspace_symbol(wsap_lsp_client *client, const char *query,
                                  wsap_lsp_response_cb cb, void *user_data);

/* Sends textDocument/prepareCallHierarchy. Returns request ID or -1. */
int64_t wsap_lsp_call_hierarchy_prepare(wsap_lsp_client *client,
                                        const char *uri, wsap_lsp_position pos,
                                        wsap_lsp_response_cb cb,
                                        void *user_data);

/* Sends callHierarchy/incomingCalls for an item raw_json string captured from
 * a prior call hierarchy response. Returns request ID or -1 on failure. */
int64_t wsap_lsp_call_hierarchy_incoming(wsap_lsp_client *client,
                                         const char *item_json,
                                         wsap_lsp_response_cb cb,
                                         void *user_data);

/* Sends callHierarchy/outgoingCalls for an item raw_json string captured from
 * a prior call hierarchy response. Returns request ID or -1 on failure. */
int64_t wsap_lsp_call_hierarchy_outgoing(wsap_lsp_client *client,
                                         const char *item_json,
                                         wsap_lsp_response_cb cb,
                                         void *user_data);

/* Sends textDocument/inlayHint for range. Returns request ID or -1. */
int64_t wsap_lsp_inlay_hint(wsap_lsp_client *client, const char *uri,
                            wsap_lsp_range range, wsap_lsp_response_cb cb,
                            void *user_data);

/* Sends textDocument/foldingRange. Returns request ID or -1 on failure. */
int64_t wsap_lsp_folding_range(wsap_lsp_client *client, const char *uri,
                               wsap_lsp_response_cb cb, void *user_data);

/* Sends the LSP shutdown request. Returns request ID or -1 on failure. */
int64_t wsap_lsp_shutdown(wsap_lsp_client *client, wsap_lsp_response_cb cb,
                          void *user_data);

#endif /* WSAP_IDE_LSP_H */
