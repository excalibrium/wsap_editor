#define _XOPEN_SOURCE 700

#include "ui/debug.h"
#include "editor/multicursor.h"
#include "ide/config_file.h"
#include "ide/debug/config.h"
#include "ide/debug/js.h"
#include "platform/path.h"
#include "platform/program.h"
#include "ui/modals.h"
#include "ui/panels.h"
#include "ui/python/python.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

/* A launch that waits for the download or for the command in term. */
struct wsap_pending_launch {
    wsap_dap_config config;
    struct wsap_install *download;
    struct wsap_term *term;
};

enum { MAX_SUGGESTION_TEXT = 4 * 1024 * 1024 };

/* --- Suggestions --- */

static void clear_suggestions(wsap_ide *ide)
{
    wsap_dap_configs_free(ide->debug_suggestions, ide->debug_suggestion_count);
    ide->debug_suggestions = NULL;
    ide->debug_suggestion_count = 0;
}

static bool configured(const wsap_ide *ide, const wsap_dap_config *suggestion)
{
    if (!suggestion->label) return false;
    for (size_t i = 0; i < wsap_dap_config_count(ide->dap); i++) {
        const wsap_dap_config *config = wsap_dap_config_get(ide->dap, i);
        if (config->label && !strcmp(config->label, suggestion->label)) return true;
    }
    return false;
}

/* Moves the suggestions that debug.json does not contain yet to the list of ide. */
static void add_suggestions(wsap_ide *ide, wsap_dap_config *configs, size_t count)
{
    bool fits = count > 0 && count <= SIZE_MAX - ide->debug_suggestion_count &&
                ide->debug_suggestion_count + count <= SIZE_MAX / sizeof(*ide->debug_suggestions);
    wsap_dap_config *all = fits
        ? realloc(ide->debug_suggestions, (ide->debug_suggestion_count + count) * sizeof(*all))
        : NULL;
    if (all) ide->debug_suggestions = all;
    for (size_t i = 0; i < count; i++) {
        if (!all || configured(ide, &configs[i])) wsap_dap_config_clear(&configs[i]);
        else all[ide->debug_suggestion_count++] = configs[i];
    }
    free(configs);
}

void wsap_debug_refresh_suggestions(wsap_ide *ide)
{
    clear_suggestions(ide);
    struct wsap_debug_context context = {0};
    wsap_tab *tab = wsap_ide_active_tab(ide);
    char *file = NULL, *text = NULL, *folder = NULL;
    if (tab && tab->kind == WSAP_ITEM_EDITOR && tab->editor && tab->path && *tab->path)
        file = realpath(tab->path, NULL);
    const char *root = file ? wsap_project_root_for_path(ide->project, file) : NULL;
    if (file) {
        const struct editor_text *source = editor_document_text(tab->editor->doc);
        if (editor_text_length(source) < MAX_SUGGESTION_TEXT) text = editor_text_dup(source, NULL);
        folder = root ? strdup(root) : wsap_ide_source_root(ide, file);
        context = (struct wsap_debug_context){
            .root = folder, .file = file, .text = text, .line = wsap_editor_view_cursor_line(tab->editor),
            .lang = tab->editor->syntax ? wsap_syntax_lang(tab->editor->syntax) : WSAP_LANG_PLAIN,
            .project = root != NULL,
        };
    }
    wsap_dap_config *configs;
    size_t count;
    if (folder && wsap_debug_suggest(&context, &configs, &count)) add_suggestions(ide, configs, count);
    for (size_t i = 0; i < wsap_project_root_count(ide->project); i++) {
        const char *other = wsap_project_root_path(ide->project, i);
        if (root && !strcmp(root, other)) continue;
        if (wsap_debug_suggest(&(struct wsap_debug_context){.root = other, .project = true}, &configs, &count))
            add_suggestions(ide, configs, count);
    }
    free(folder);
    free(text);
    free(file);
}

const wsap_dap_config *wsap_debug_item(const wsap_ide *ide, size_t index)
{
    size_t count = wsap_dap_config_count(ide->dap);
    if (index < count) return wsap_dap_config_get(ide->dap, index);
    index -= count;
    return index < ide->debug_suggestion_count ? &ide->debug_suggestions[index] : NULL;
}

/* --- Launch --- */

static bool launch(wsap_ide *ide, const wsap_dap_config *config)
{
    /* The debugger reports a failure through its state. */
    if (!wsap_dap_launch(ide->dap, config)) return false;
    wsap_ide_activate_dock_panel(ide, WSAP_PANEL_DEBUG);
    wsap_panels_rebuild_for(ide, WSAP_PANEL_DEBUG);
    return true;
}

static size_t terminal_index(const wsap_ide *ide, const struct wsap_term *term)
{
    size_t i = 0;
    while (i < ide->dock_term_count && ide->dock_terms[i].term != term) i++;
    return i;
}

static void forget_launch(wsap_ide *ide)
{
    if (!ide->pending_launch) return;
    wsap_install_free(ide->pending_launch->download);
    wsap_dap_config_clear(&ide->pending_launch->config);
    free(ide->pending_launch);
    ide->pending_launch = NULL;
}

/* Returns the owned path of a program. A relative path starts at cwd. */
static char *program_path(const char *program, const char *cwd)
{
    char *path = wsap_has_path_sep(program) && cwd ? wsap_project_resolve_path(cwd, program) : NULL;
    char *found = wsap_find_program(path ? path : program, NULL);
    free(path);
    return found;
}

static struct wsap_term *start_command(wsap_ide *ide, const char *cwd, const char *title, char *const *command,
                                       size_t count, const wsap_task *task)
{
    char *program = program_path(command[0], cwd);
    if (!program) {
        char message[256];
        snprintf(message, sizeof(message), "Build program \"%.160s\" not found", command[0]);
        wsap_ide_show_toast(ide, message, NULL);
        return NULL;
    }
    size_t env_count = task ? task->env_count : 0;
    if (count == SIZE_MAX || env_count == SIZE_MAX) {
        free(program);
        wsap_ide_show_toast(ide, "Could not start the build", NULL);
        return NULL;
    }
    const char **args = calloc(count + 1, sizeof(*args));
    char **env = calloc(env_count + 1, sizeof(*env));
    bool ready = args && env;
    for (size_t i = 0; ready && i < count; i++) args[i] = i ? command[i] : program;
    for (size_t i = 0; ready && i < env_count; i++) {
        const char *k = task->env[i].key;
        const char *v = task->env[i].value;
        if (!k || !v) {
            ready = false;
            break;
        }
        size_t klen = strlen(k), vlen = strlen(v);
        if (klen > SIZE_MAX - 2u || vlen > SIZE_MAX - 2u - klen) {
            ready = false;
            break;
        }
        size_t size = klen + vlen + 2u;
        ready = (env[i] = malloc(size)) != NULL;
        if (ready) snprintf(env[i], size, "%s=%s", k, v);
    }
    struct wsap_term *term = ready ? wsap_ide_start_program(ide, cwd, title, args, (const char *const *)env) : NULL;
    if (!term) wsap_ide_show_toast(ide, "Could not start the build", NULL);
    for (size_t i = 0; env && i < env_count; i++) free(env[i]);
    free(env);
    free(args);
    free(program);
    return term;
}

/* Runs the build step without a shell. Takes the contents of config. */
static bool start_build(wsap_ide *ide, wsap_dap_config *config)
{
    char *const *command = config->build;
    char **words = NULL;
    size_t count = config->build_count;
    const char *cwd = config->cwd;
    const wsap_task *task = NULL;
    if (config->build_is_task) {
        for (size_t i = 0; !task && i < ide->tasks.count; i++)
            if (ide->tasks.items[i].label && !strcmp(ide->tasks.items[i].label, *command)) task = &ide->tasks.items[i];
        if (!task || !task->command) {
            char message[256];
            snprintf(message, sizeof(message), "Task \"%.200s\" not found", *command);
            wsap_ide_show_toast(ide, message, NULL);
            return false;
        }
        if (task->arg_count == SIZE_MAX || task->arg_count + 1 > SIZE_MAX / sizeof(*words)) return false;
        count = task->arg_count + 1;
        words = malloc(count * sizeof(*words));
        if (!words) return false;
        words[0] = task->command;
        for (size_t i = 1; i < count; i++) words[i] = task->args[i - 1];
        command = words;
        if (task->cwd) cwd = task->cwd;
    }
    for (size_t i = 0; i < ide->dock_term_count; i++) {
        const wsap_dock_terminal *old = &ide->dock_terms[i];
        if (!old->debug_build || old->split_term || !old->term || !old->term->exited) continue;
        wsap_ide_close_dock_terminal(ide, i);
        break;
    }
    /* A running program can keep its file from being replaced. */
    if (wsap_dap_poll_fd(ide->dap) >= 0) wsap_dap_stop(ide->dap);
    char title[64];
    snprintf(title, sizeof(title), "Build  %.50s", config->label ? config->label : command[0]);
    struct wsap_pending_launch *pending = calloc(1, sizeof(*pending));
    struct wsap_term *term = pending ? start_command(ide, cwd, title, command, count, task) : NULL;
    free(words);
    if (!term) {
        free(pending);
        return false;
    }
    size_t idx = terminal_index(ide, term);
    if (idx < ide->dock_term_count) ide->dock_terms[idx].debug_build = true;
    *pending = (struct wsap_pending_launch){.config = *config, .term = term};
    *config = (wsap_dap_config){0};
    ide->pending_launch = pending;
    return true;
}

/* Downloads the debugger for JavaScript. Takes the contents of config. */
static bool start_download(wsap_ide *ide, wsap_dap_config *config)
{
    struct wsap_pending_launch *pending = calloc(1, sizeof(*pending));
    struct wsap_install *download = pending ? wsap_js_debug_install() : NULL;
    if (!download) {
        free(pending);
        wsap_ide_show_toast(ide, "Could not start curl to download the JavaScript debugger", NULL);
        return false;
    }
    *pending = (struct wsap_pending_launch){.config = *config, .download = download};
    *config = (wsap_dap_config){0};
    ide->pending_launch = pending;
    wsap_ide_activate_dock_panel(ide, WSAP_PANEL_DEBUG);
    wsap_panels_rebuild_for(ide, WSAP_PANEL_DEBUG);
    return true;
}

/* Starts the build step or the debugger. Takes the contents of config for a build step. */
static bool start_installed(wsap_ide *ide, wsap_dap_config *config, const char *python)
{
    return wsap_debug_resolve(config, python) && (config->build_count ? start_build(ide, config) : launch(ide, config));
}

static bool start_javascript(wsap_ide *ide, wsap_dap_config *config)
{
    char *node = wsap_node_program(), *server = wsap_js_debug_server();
    bool started = false;
    if (!node) wsap_ide_show_toast(ide, "Node.js not found. The JavaScript debugger needs it.", NULL);
    else started = server ? start_installed(ide, config, NULL) : start_download(ide, config);
    free(server);
    free(node);
    return started;
}

bool wsap_debug_start(wsap_ide *ide, const wsap_dap_config *config)
{
    wsap_dap_config copy;
    if (!config || !wsap_dap_config_copy(&copy, config)) return false;
    wsap_debug_cancel_launch(ide);
    char *python = NULL;
    bool ready = true, javascript = !copy.adapter_arg_count && !strcasecmp(copy.adapter, "JavaScript");
    if (!copy.adapter_arg_count && !strcasecmp(copy.adapter, "Debugpy")) {
        const char *root = wsap_project_root_for_path(ide->project, copy.cwd);
        char probe[PATH_MAX];
        snprintf(probe, sizeof(probe), "%s/program.py", copy.cwd ? copy.cwd : ".");
        python = wsap_ide_python_interpreter(ide, root ? root : copy.cwd, probe, NULL);
        ready = python != NULL;
        if (!ready) wsap_ide_show_toast(ide, "Python not found. Select a Python interpreter.", NULL);
    }
    bool started = ready && (javascript ? start_javascript(ide, &copy) : start_installed(ide, &copy, python));
    wsap_dap_config_clear(&copy);
    free(python);
    return started;
}

bool wsap_debug_cancel_launch(wsap_ide *ide)
{
    if (!ide->pending_launch) return false;
    size_t i = terminal_index(ide, ide->pending_launch->term);
    forget_launch(ide);
    if (i < ide->dock_term_count) wsap_ide_close_dock_terminal(ide, i);
    wsap_panels_rebuild_for(ide, WSAP_PANEL_DEBUG);
    return true;
}

bool wsap_debug_downloading(const wsap_ide *ide)
{
    return ide->pending_launch && ide->pending_launch->download;
}

bool wsap_debug_needs_poll(const wsap_ide *ide)
{
    const struct wsap_pending_launch *pending = ide->pending_launch;
    return pending && (pending->download || terminal_index(ide, pending->term) == ide->dock_term_count ||
                       pending->term->exited);
}

/* Continues the download. Returns true after its end. */
static bool poll_download(wsap_ide *ide, struct wsap_pending_launch *pending)
{
    const char *error = NULL;
    enum wsap_install_state state = wsap_install_poll(pending->download, &error);
    if (state == WSAP_INSTALL_RUNNING) return false;
    char *server = wsap_js_debug_server(), message[256];
    if (state == WSAP_INSTALL_DONE && !server) error = "Its server is missing.";
    snprintf(message, sizeof(message), "Could not install the JavaScript debugger. %s", error ? error : "");
    ide->pending_launch = NULL;
    if (error) wsap_ide_show_toast(ide, message, NULL);
    else start_installed(ide, &pending->config, NULL);
    free(server);
    wsap_install_free(pending->download);
    wsap_dap_config_clear(&pending->config);
    free(pending);
    wsap_panels_rebuild_for(ide, WSAP_PANEL_DEBUG);
    return true;
}

bool wsap_debug_poll_launch(wsap_ide *ide)
{
    if (!wsap_debug_needs_poll(ide)) return false;
    struct wsap_pending_launch *pending = ide->pending_launch;
    if (pending->download) return poll_download(ide, pending);
    /* Closing the terminal cancels the launch. */
    size_t i = terminal_index(ide, pending->term);
    bool built = i < ide->dock_term_count && !pending->term->exit_status;
    if (i < ide->dock_term_count && !built) wsap_ide_show_toast(ide, "Build failed", NULL);
    ide->pending_launch = NULL;
    if (built) {
        if (!ide->dock_terms[i].split_term) wsap_ide_close_dock_terminal(ide, i);
        launch(ide, &pending->config);
    }
    wsap_dap_config_clear(&pending->config);
    free(pending);
    return true;
}

/* Saves the active file if it belongs to the project of config. */
static bool save_active_source(wsap_ide *ide, const wsap_dap_config *config)
{
    wsap_tab *tab = wsap_ide_active_tab(ide);
    if (!tab || tab->kind != WSAP_ITEM_EDITOR || !tab->editor || !tab->path || !*tab->path) return true;
    const char *root = wsap_project_root_for_path(ide->project, tab->path);
    const char *other = wsap_project_root_for_path(ide->project, config->cwd);
    bool same = root && other ? !strcmp(root, other) : root == other;
    return !same || wsap_ide_save_source(ide, tab);
}

/* --- Trust --- */

struct trust_request {
    wsap_ide *ide;
    wsap_dap_config config;
    char *root;
};

static bool start_suggestion(wsap_ide *ide, const wsap_dap_config *config)
{
    return save_active_source(ide, config) && wsap_debug_start(ide, config);
}

static void confirm_trust(enum wsap_dirty_choice choice, void *data)
{
    struct trust_request *request = data;
    wsap_ide *ide = request->ide;
    if (choice == WSAP_DIRTY_SAVE && wsap_settings_add_trusted_path(&ide->settings, request->root)) {
        wsap_ide_reload_project_configs(ide);
        if (!wsap_ide_save_settings(ide))
            wsap_ide_show_toast(ide, "This folder is trusted for the current session", NULL);
        start_suggestion(ide, &request->config);
    }
    wsap_dap_config_clear(&request->config);
    free(request->root);
    free(request);
}

bool wsap_debug_start_item(wsap_ide *ide, size_t index)
{
    const wsap_dap_config *config = wsap_debug_item(ide, index);
    if (!config) return false;
    if (config->registered) return wsap_debug_start(ide, config);
    const char *root = wsap_project_root_for_path(ide->project, config->cwd);
    if (!root) root = config->cwd;
    if (!root) return false;
    if (wsap_settings_is_path_trusted(&ide->settings, root)) return start_suggestion(ide, config);
    struct trust_request *request = calloc(1, sizeof(*request));
    if (!request || !(request->root = strdup(root)) || !wsap_dap_config_copy(&request->config, config)) {
        if (request) free(request->root);
        free(request);
        return false;
    }
    request->ide = ide;
    char message[PATH_MAX + 128];
    snprintf(message, sizeof(message), "Allow code execution, tasks, and debug configurations in %s?", root);
    wsap_modals_confirm_overwrite(ide, "Trust this folder?", message, "Trust and Run", confirm_trust, request);
    return true;
}

bool wsap_debug_rerun(wsap_ide *ide)
{
    const wsap_dap_config *config = wsap_dap_rerun_config(ide->dap);
    if (!config) return false;
    if (!config->registered && config->cwd && config->attach_pid <= 0) {
        if (!wsap_settings_is_path_trusted(&ide->settings, config->cwd)) {
            wsap_ide_show_toast(ide, "Trust the project before restarting the debugger", NULL);
            return false;
        }
        wsap_pane *pane;
        size_t index;
        if (*config->program && wsap_ide_last_file_tab(ide, config->program, &pane, &index) &&
            !wsap_ide_save_source(ide, pane->tabs[index])) return false;
        if (!save_active_source(ide, config)) return false;
    }
    if (wsap_dap_poll_fd(ide->dap) >= 0) wsap_dap_stop(ide->dap);
    return wsap_debug_start(ide, config);
}

/* --- debug.json --- */

/* Returns the one-based line of label in text, or 0. */
static uint32_t line_of_label(const char *text, const char *label)
{
    size_t length = strlen(label);
    for (const char *at = text; (at = strstr(at, label)); at++) {
        if (at == text || at[-1] != '"' || at[length] != '"') continue;
        const char *after = at + length + 1;
        while (*after == ' ' || *after == '\t') after++;
        /* Skip object keys so a label such as "program" jumps to its value. */
        if (*after == ':') continue;
        uint32_t line = 1;
        for (const char *p = text; p < at; p++) line += *p == '\n';
        return line;
    }
    return 0;
}

static bool open_configured(wsap_ide *ide, const wsap_dap_config *config)
{
    for (size_t i = 0; config->source && i < wsap_project_root_count(ide->project); i++) {
        char *path = wsap_project_resolve_path(wsap_project_root_path(ide->project, i), config->source);
        struct stat st;
        wsap_tab *tab = path && !stat(path, &st) ? wsap_ide_open_file(ide, path, 0, 0) : NULL;
        char *text = tab && tab->editor ? editor_text_dup(editor_document_text(tab->editor->doc), NULL) : NULL;
        uint32_t line = text && config->label ? line_of_label(text, config->label) : 0;
        if (line) wsap_ide_open_file(ide, path, line, 1);
        free(text);
        free(path);
        if (line) return true;
    }
    return false;
}

bool wsap_debug_edit_item(wsap_ide *ide, size_t index)
{
    const wsap_dap_config *config = wsap_debug_item(ide, index);
    if (!config) return false;
    if (config->registered) return open_configured(ide, config);
    const char *root = wsap_project_root_for_path(ide->project, config->cwd);
    if (!root) root = config->cwd;
    if (!root) return false;
    char path[PATH_MAX];
    struct stat st;
    int pn = snprintf(path, sizeof(path), "%s/.wsap/debug.json", root);
    if (pn < 0 || (size_t)pn >= sizeof(path)) {
        wsap_ide_show_toast(ide, "Could not create debug.json", NULL);
        return false;
    }
    if (stat(path, &st)) {
        pn = snprintf(path, sizeof(path), "%s/.zed", root);
        if (pn < 0 || (size_t)pn >= sizeof(path)) {
            wsap_ide_show_toast(ide, "Could not create debug.json", NULL);
            return false;
        }
        bool zed = !stat(path, &st) && S_ISDIR(st.st_mode);
        pn = snprintf(path, sizeof(path), "%s/%s/debug.json", root, zed ? ".zed" : ".wsap");
        if (pn < 0 || (size_t)pn >= sizeof(path)) {
            wsap_ide_show_toast(ide, "Could not create debug.json", NULL);
            return false;
        }
        if (stat(path, &st)) {
            FILE *file = wsap_config_prepare_path(path) ? fopen(path, "wb") : NULL;
            bool written = file && fputs("[]\n", file) >= 0;
            if (file && fclose(file)) written = false;
            if (!written) {
                wsap_ide_show_toast(ide, "Could not create debug.json", NULL);
                return false;
            }
        }
    }
    char *json = wsap_dap_config_json(config, root);
    char *label = config->label ? strdup(config->label) : NULL;
    wsap_tab *tab = json && label ? wsap_ide_open_file(ide, path, 0, 0) : NULL;
    char *text = tab && tab->editor ? editor_text_dup(editor_document_text(tab->editor->doc), NULL) : NULL;
    size_t offset;
    char *entry = text && !tab->editor->read_only ? wsap_debug_list_entry(text, json, &offset) : NULL;
    if (entry) {
        bool modified = editor_document_modified(tab->editor->doc);
        wsap_cursors_set(&tab->editor->cursors, offset, offset);
        wsap_editor_view_insert_text(tab->editor, entry, strlen(entry));
        if (!modified) wsap_ide_save_tab(ide, tab, false);
        free(text);
        text = editor_text_dup(editor_document_text(tab->editor->doc), NULL);
        uint32_t line = text ? line_of_label(text, label) : 0;
        if (line) wsap_ide_open_file(ide, path, line, 1);
    } else if (tab && tab->editor && tab->editor->read_only) {
        wsap_ide_show_toast(ide, "debug.json is read-only", NULL);
    } else if (tab) {
        wsap_ide_show_toast(ide, "debug.json: expected a list of configurations", NULL);
    }
    bool added = entry != NULL;
    free(entry);
    free(text);
    free(label);
    free(json);
    return added;
}

void wsap_debug_free(wsap_ide *ide)
{
    clear_suggestions(ide);
    forget_launch(ide);
}
